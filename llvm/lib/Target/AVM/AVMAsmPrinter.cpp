//===- AVMAsmPrinter.cpp - AVM assembly and object emission ---------------===//

#include "AVM.h"
#include "AVMInlineAsmStack.h"
#include "AVMMCInstLower.h"
#include "AVMMachineFunctionInfo.h"
#include "AVMTargetMachine.h"
#include "MCTargetDesc/AVMInstPrinter.h"
#include "MCTargetDesc/AVMMCExpr.h"
#include "MCTargetDesc/AVMMCTargetDesc.h"
#include "TargetInfo/AVMTargetInfo.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/CodeGen/MachineModuleInfo.h"
#include "llvm/CodeGen/TargetLoweringObjectFileImpl.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/DerivedTypes.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCELFObjectWriter.h"
#include "llvm/MC/MCELFStreamer.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCSectionELF.h"
#include "llvm/MC/MCStreamer.h"
#include "llvm/MC/MCSymbolELF.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/SourceMgr.h"

using namespace llvm;

#define DEBUG_TYPE "avm-asm-printer"

namespace {
class AVMAsmPrinter final : public AsmPrinter {
  unsigned OutgoingBytes = 0;
  unsigned TargetSet = 0;
  bool PendingStackCall = false;
  bool HasOpaqueInlineAsm = false;
  mutable unsigned InlineAsmBuffer = 0;
  struct StackCall {
    MCInst Call;
    unsigned Bytes;
    bool Tail;
    unsigned Targets;
  };
  SmallVector<StackCall, 0> StackCalls;
  // The return label and outgoing argument bytes of each call in a function
  // with landing pads. The unwinder releases exactly those bytes when it
  // resumes a handler, so every call needs its own count.
  struct EHCall {
    MCSymbol *ReturnLabel;
    unsigned Bytes;
  };
  SmallVector<EHCall, 0> EHCalls;
  bool HasLandingPads = false;

  MCSection *getStackCallsSection(StringRef Name = ".avm.stackcalls") {
    const auto &Text = static_cast<const MCSectionELF &>(*MF->getSection());
    unsigned Flags = ELF::SHF_LINK_ORDER;
    StringRef Group;
    if (const MCSymbol *G = Text.getGroup()) {
      Group = G->getName();
      Flags |= ELF::SHF_GROUP;
    }
    return OutContext.getELFSection(
        Name, ELF::SHT_PROGBITS, Flags, 0, Group, true, Text.getUniqueID(),
        static_cast<const MCSymbolELF *>(Text.getBeginSymbol()));
  }

  void emitStackCall(const MCInst &Call, unsigned Bytes, bool Tail,
                     unsigned Targets) {
    // !callees is a complete, proven set, not profiling information. Emit one
    // alternative edge per target, using the existing packed 24-bit format.
    // The linker takes the maximum across these edges, including recursion.
    const auto *Info = MF->getInfo<AVMMachineFunctionInfo>();
    unsigned Flags = Info->getStackFlags(Targets);
    const MDNode *Callees = Info->getStackTargets(Targets);
    if ((Call.getOpcode() == AVM::CALLP || Call.getOpcode() == AVM::JMPP) &&
        Callees && !Flags) {
      for (const MDOperand &Op : Callees->operands()) {
        const auto *Target =
            cast<Function>(cast<ValueAsMetadata>(Op)->getValue());
        MCInst Direct;
        Direct.setOpcode(AVM::RELAX_CALL);
        Direct.addOperand(MCOperand::createExpr(
            MCSymbolRefExpr::create(getSymbol(Target), OutContext)));
        emitStackCall(Direct, Bytes, Tail, 0);
      }
      return;
    }
    OutStreamer->pushSection();
    OutStreamer->switchSection(getStackCallsSection());
    OutStreamer->emitSymbolValue(getFunctionBegin(), AVM::ProgramAddressSize);
    bool Indirect =
        Call.getOpcode() == AVM::CALLP || Call.getOpcode() == AVM::JMPP;
    if (Indirect)
      OutStreamer->emitIntValue(Info->getStackGap(Targets),
                                AVM::ProgramAddressSize);
    else if (Call.getOperand(0).isExpr())
      OutStreamer->emitValue(Call.getOperand(0).getExpr(),
                             AVM::ProgramAddressSize);
    else
      OutStreamer->emitIntValue(Call.getOperand(0).getImm(),
                                AVM::ProgramAddressSize);
    OutStreamer->emitIntValue(Bytes, 2);
    OutStreamer->emitIntValue((Indirect ? AVM::StackCallIndirect : 0) |
                                  (Tail ? AVM::StackCallTail : 0) | Flags,
                              1);
    OutStreamer->popSection();
  }

  static bool typeContainsProgramPointer(Type *Ty) {
    if (const auto *PtrTy = dyn_cast<PointerType>(Ty))
      return PtrTy->getAddressSpace() == 1;
    if (const auto *ArrayTy = dyn_cast<ArrayType>(Ty))
      return typeContainsProgramPointer(ArrayTy->getElementType());
    if (const auto *StructTy = dyn_cast<StructType>(Ty))
      return llvm::any_of(StructTy->elements(), typeContainsProgramPointer);
    return false;
  }

  static bool constantContainsProgramPointer(const Constant *C) {
    if (typeContainsProgramPointer(C->getType()))
      return true;
    // A reference emits the symbol, not its initializer. Initializers can
    // refer back to this global, directly or through another definition.
    if (isa<GlobalValue>(C))
      return false;
    for (const Use &Operand : C->operands())
      if (constantContainsProgramPointer(cast<Constant>(Operand)))
        return true;
    return false;
  }

  // Lowers the typeid alias of a program-space object,
  // inttoptr(trunc(add(ptrtoint(P), bias))), to the symbol plus the bias. The
  // 16-bit value is the AS0 address of the object, because the window bias is
  // part of the bias. Returns null for any other constant.
  const MCExpr *lowerTypeInfoAlias(const Constant *C) {
    const auto *IntToPtr = dyn_cast<ConstantExpr>(C);
    if (!IntToPtr || IntToPtr->getOpcode() != Instruction::IntToPtr)
      return nullptr;
    const auto *Trunc = dyn_cast<ConstantExpr>(IntToPtr->getOperand(0));
    if (!Trunc || Trunc->getOpcode() != Instruction::Trunc)
      return nullptr;
    const auto *Sum = dyn_cast<ConstantExpr>(Trunc->getOperand(0));
    if (!Sum || Sum->getOpcode() != Instruction::Add)
      return nullptr;
    const auto *Bias = dyn_cast<ConstantInt>(Sum->getOperand(1));
    const auto *ToInt = dyn_cast<ConstantExpr>(Sum->getOperand(0));
    if (!Bias || !ToInt || ToInt->getOpcode() != Instruction::PtrToInt)
      return nullptr;
    const auto *Program = cast<Constant>(ToInt->getOperand(0));
    if (!Program->getType()->isPointerTy() ||
        Program->getType()->getPointerAddressSpace() != 1)
      return nullptr;
    return MCBinaryExpr::createAdd(
        lowerConstant(Program),
        MCConstantExpr::create(Bias->getZExtValue(), OutContext), OutContext);
  }

  void emitAVMConstant(const DataLayout &DL, const Constant *C) {
    Type *Ty = C->getType();
    if (const auto *CE = dyn_cast<ConstantExpr>(C);
        CE && CE->getOpcode() == Instruction::PtrToInt &&
        Ty->isIntegerTy(AVM::ProgramAddressBits) &&
        CE->getOperand(0)->getType()->isPointerTy() &&
        CE->getOperand(0)->getType()->getPointerAddressSpace() == 1) {
      // Member-function pointers store a program address in an i24 field.
      emitAVMConstant(DL, cast<Constant>(CE->getOperand(0)));
      return;
    }
    if (const auto *PtrTy = dyn_cast<PointerType>(Ty);
        PtrTy && PtrTy->getAddressSpace() == 1) {
      if (isa<ConstantPointerNull, UndefValue>(C)) {
        OutStreamer->emitIntValue(0, AVM::ProgramAddressSize);
        return;
      }
      if (const auto *CE = dyn_cast<ConstantExpr>(C)) {
        if (CE->getOpcode() == Instruction::AddrSpaceCast &&
            CE->getOperand(0)->getType()->getPointerAddressSpace() == 0) {
          // An RTTI data pointer occupies the low two bytes of the slot.
          OutStreamer->emitValue(lowerConstant(CE->getOperand(0)), 2);
          OutStreamer->emitIntValue(0, 1);
          return;
        }
        if (CE->getOpcode() == Instruction::IntToPtr)
          if (const auto *CI = dyn_cast<ConstantInt>(CE->getOperand(0))) {
            // Offset components use the low 24 bits in two's-complement form.
            OutStreamer->emitIntValue(CI->getZExtValue() &
                                          AVM::ProgramAddressMask,
                                      AVM::ProgramAddressSize);
            return;
          }
      }
      const MCExpr *Expr = MCSpecifierExpr::create(
          lowerConstant(C), AVM::VK_AVM_PROG24, OutContext);
      MCInst ProgPtr;
      ProgPtr.setOpcode(AVM::PROGPTR);
      ProgPtr.addOperand(MCOperand::createExpr(Expr));
      OutStreamer->emitInstruction(ProgPtr, TM.getMCSubtargetInfo());
      return;
    }

    if (isa<ConstantAggregateZero, UndefValue>(C)) {
      OutStreamer->emitZeros(DL.getTypeAllocSize(Ty));
      return;
    }
    if (const auto *Array = dyn_cast<ConstantArray>(C)) {
      for (const Use &Element : Array->operands())
        emitAVMConstant(DL, cast<Constant>(Element));
      return;
    }
    if (const auto *Struct = dyn_cast<ConstantStruct>(C)) {
      const StructLayout *Layout = DL.getStructLayout(Struct->getType());
      uint64_t Offset = 0;
      for (unsigned I = 0; I != Struct->getNumOperands(); ++I) {
        uint64_t FieldOffset = Layout->getElementOffset(I);
        OutStreamer->emitZeros(FieldOffset - Offset);
        const Constant *Field = Struct->getOperand(I);
        emitAVMConstant(DL, Field);
        Offset = FieldOffset + DL.getTypeAllocSize(Field->getType());
      }
      OutStreamer->emitZeros(Layout->getSizeInBytes() - Offset);
      return;
    }
    if (const MCExpr *Alias = lowerTypeInfoAlias(C)) {
      OutStreamer->emitValue(Alias, 2);
      return;
    }
    emitGlobalConstant(DL, C);
  }

public:
  AVMAsmPrinter(TargetMachine &TM, std::unique_ptr<MCStreamer> Streamer)
      : AsmPrinter(TM, std::move(Streamer), ID) {}

  void emitStartOfAsmFile(Module &M) override {
    Metadata *Flag = M.getModuleFlag("avm.abi");
    if (!Flag)
      return;
    auto *Version = mdconst::dyn_extract<ConstantInt>(Flag);
    if (Version && Version->getValue() == ELF::EF_AVM_ABI_V3)
      return;
    // Preserve the ABI of archived bitcode in object output. A later link
    // will diagnose it just like any other V2 input. Text assembly has no
    // version directive and would silently acquire the assembler's ABI.
    if (Version && Version->getValue() == ELF::EF_AVM_ABI_V2 &&
        OutStreamer->getAssemblerPtr()) {
      static_cast<MCELFStreamer &>(*OutStreamer)
          .getWriter()
          .setELFHeaderEFlags(ELF::EF_AVM_ABI_V2);
      return;
    }
    OutContext.reportError(SMLoc(),
                           "incompatible AVM bitcode ABI, recompile the input");
  }

  void emitFunctionBodyStart() override {
    OutgoingBytes = 0;
    TargetSet = 0;
    PendingStackCall = false;
    StackCalls.clear();
    EHCalls.clear();
    HasLandingPads = !MF->getLandingPads().empty();
    HasOpaqueInlineAsm = false;
  }

  // Emits one record per function with landing pads: its start, the call count,
  // then each call's return PC and outgoing argument bytes. The function end is
  // not yet defined here, so the packer takes it from the function's unwind
  // entry. The unwinder matches a frame's saved return PC exactly.
  void emitEHCallRecords() {
    if (EHCalls.empty())
      return;
    OutStreamer->pushSection();
    OutStreamer->switchSection(getStackCallsSection(".avm.eh_calls"));
    OutStreamer->emitSymbolValue(getFunctionBegin(), AVM::ProgramAddressSize);
    OutStreamer->emitIntValue(EHCalls.size(), 2);
    for (const EHCall &C : EHCalls) {
      OutStreamer->emitSymbolValue(C.ReturnLabel, AVM::ProgramAddressSize);
      OutStreamer->emitIntValue(C.Bytes, 2);
    }
    OutStreamer->popSection();
  }

  void emitFunctionBodyEnd() override {
    for (const StackCall &C : StackCalls)
      emitStackCall(C.Call, C.Bytes, C.Tail, C.Targets);
    emitEHCallRecords();
    const MachineFrameInfo &Frame = MF->getFrameInfo();
    // The raw CRT entry runs at StackTop, without a caller return record. Its
    // finalized frame provides a phase word without any extra static RAM or a
    // global pointer to stack storage. Ordinary frame metadata counts it.
    for (int FI = Frame.getObjectIndexBegin(); FI < Frame.getObjectIndexEnd();
         ++FI) {
      if (Frame.isDeadObjectIndex(FI))
        continue;
      const AllocaInst *AI = Frame.getObjectAllocation(FI);
      if (!AI || !AI->getMetadata("avm.termination.phase"))
        continue;
      assert(MF->getName() == "_start" &&
             "termination context outside raw entry");
      MCSymbol *Phase =
          OutContext.getOrCreateSymbol("__avm_crt_termination_phase");
      OutStreamer->emitSymbolAttribute(Phase, MCSA_Global);
      OutStreamer->emitSymbolAttribute(Phase, MCSA_Hidden);
      OutStreamer->emitAssignment(
          Phase, MCConstantExpr::create(
                     AVM::StackTop + Frame.getObjectOffset(FI), OutContext));
    }
    OutStreamer->pushSection();
    // One group per registration: header (2), candidates (0), or unknown (1).
    // Link-order metadata follows the registering code through GC and -r.
    if (const MDNode *Registrations =
            MF->getFunction().getMetadata("avm.stack.registrations")) {
      OutStreamer->switchSection(getStackCallsSection(".avm.stackdtors"));
      auto record = [&](const Function *Target, unsigned Kind) {
        OutStreamer->emitSymbolValue(getFunctionBegin(),
                                     AVM::ProgramAddressSize);
        if (Target)
          OutStreamer->emitSymbolValue(getSymbol(Target),
                                       AVM::ProgramAddressSize);
        else
          OutStreamer->emitIntValue(0, AVM::ProgramAddressSize);
        OutStreamer->emitIntValue(Kind, 1);
      };
      for (const MDOperand &Op : Registrations->operands()) {
        record(nullptr, 2);
        const auto *Set = cast<MDNode>(Op);
        for (const MDOperand &Target : Set->operands()) {
          const auto *V = dyn_cast<ValueAsMetadata>(Target);
          const auto *F = V ? dyn_cast<Function>(V->getValue()) : nullptr;
          record(F, F ? 0 : 1);
        }
      }
    }
    if (Frame.hasVarSizedObjects()) {
      // Generic .stack_sizes intentionally skips dynamic allocations. The
      // finalized fixed part is nevertheless a valid provable lower bound.
      OutStreamer->switchSection(
          getObjFileLowering().getStackSizesSection(*MF->getSection()));
      OutStreamer->emitSymbolValue(getFunctionBegin(), AVM::ProgramAddressSize);
      OutStreamer->emitULEB128IntValue(Frame.getStackSize());
    }
    OutStreamer->switchSection(getStackCallsSection());
    OutStreamer->emitSymbolValue(getFunctionBegin(), AVM::ProgramAddressSize);
    OutStreamer->emitIntValue(0, AVM::ProgramAddressSize);
    OutStreamer->emitIntValue(0, 2);
    unsigned Flags = AVM::StackCallFunction;
    if (Frame.hasVarSizedObjects() || HasOpaqueInlineAsm)
      Flags |= AVM::StackCallIncomplete;
    OutStreamer->emitIntValue(Flags, 1);
    OutStreamer->popSection();
  }

  void emitXXStructor(const DataLayout &DL, const Constant *CV) override {
    // Function pointers in init/fini arrays use the same packed program
    // address and R_AVM_PROG24 relocation as other AS1 initializers.
    emitAVMConstant(DL, CV);
  }

  StringRef getPassName() const override { return "AVM Assembly Printer"; }

  void emitInlineAsmStart() const override {
    // The generic printer has already substituted operands and added this
    // buffer before invoking the hook. Save its ID before includes add buffers.
    const SourceMgr *Sources = MMI->getContext().getInlineSourceManager();
    InlineAsmBuffer = Sources ? Sources->getNumBuffers() : 0;
  }

  void emitInlineAsmEnd(const MCSubtargetInfo &StartInfo,
                        const MCSubtargetInfo *EndInfo,
                        const MachineInstr *MI) override {
    if (!MI)
      return; // Module assembly has no enclosing function to certify.
    const SourceMgr *Sources = MMI->getContext().getInlineSourceManager();
    if (!EndInfo || !Sources || !InlineAsmBuffer ||
        !isAVMInlineAsmStackSafe(
            Sources->getMemoryBuffer(InlineAsmBuffer)->getBuffer(), TM,
            StartInfo, OutContext))
      HasOpaqueInlineAsm = true;
  }

  bool PrintAsmOperand(const MachineInstr *MI, unsigned OpNo,
                       const char *ExtraCode, raw_ostream &OS) override {
    if (ExtraCode && ExtraCode[0])
      return true;
    const MachineOperand &MO = MI->getOperand(OpNo);
    if (MO.isReg()) {
      OS << AVMInstPrinter::getRegisterName(MO.getReg());
      return false;
    }
    if (MO.isImm()) {
      OS << MO.getImm();
      return false;
    }
    return AsmPrinter::PrintAsmOperand(MI, OpNo, ExtraCode, OS);
  }

  bool PrintAsmMemoryOperand(const MachineInstr *MI, unsigned OpNo,
                             const char *ExtraCode, raw_ostream &OS) override {
    if (ExtraCode && ExtraCode[0])
      return true;
    OS << '[';
    if (PrintAsmOperand(MI, OpNo, nullptr, OS))
      return true;
    OS << ']';
    return false;
  }

  void emitGlobalVariable(const GlobalVariable *GV) override {
    if (!GV->hasInitializer() ||
        !constantContainsProgramPointer(GV->getInitializer())) {
      AsmPrinter::emitGlobalVariable(GV);
      return;
    }
    if (emitSpecialLLVMGlobal(GV))
      return;

    MCSymbol *Symbol = getSymbol(GV);
    emitVisibility(Symbol, GV->getVisibility(), true);
    Symbol->redefineIfPossible();
    if (MAI.hasDotTypeDotSizeDirective())
      OutStreamer->emitSymbolAttribute(Symbol, MCSA_ELF_TypeObject);

    SectionKind Kind = TargetLoweringObjectFile::getKindForGlobal(GV, TM);
    MCSection *Section = getObjFileLowering().SectionForGlobal(GV, Kind, TM);
    const DataLayout &DL = GV->getDataLayout();
    uint64_t Size = DL.getTypeAllocSize(GV->getValueType());
    OutStreamer->switchSection(Section);
    emitLinkage(GV, Symbol);
    emitAlignment(getGVAlignment(GV, DL), GV);
    OutStreamer->emitLabel(Symbol);
    MCSymbol *LocalAlias = getSymbolPreferLocal(*GV);
    if (LocalAlias != Symbol)
      OutStreamer->emitLabel(LocalAlias);
    emitAVMConstant(DL, GV->getInitializer());
    if (MAI.hasDotTypeDotSizeDirective())
      OutStreamer->emitELFSize(Symbol,
                               MCConstantExpr::create(Size, OutContext));
    OutStreamer->addBlankLine();
  }

  void emitInstruction(const MachineInstr *MI) override {
    if (MI->getOpcode() == AVM::STACKCALL) {
      OutgoingBytes = MI->getOperand(0).getImm();
      TargetSet = MI->getOperand(1).getImm();
      PendingStackCall = true;
      return;
    }
    AVM_MC::verifyInstructionPredicates(MI->getOpcode(),
                                        getSubtargetInfo().getFeatureBits());
    AVMMCInstLower Lowering(OutContext, *this);
    MCInst OutMI;
    Lowering.lower(MI, OutMI);
    AVM_MC::canonicalizeMemoryInstruction(OutMI);
    // A frameless CALL followed by RET can become a tail JMP. The zero-size
    // stack marker follows the transfer through final control-flow cleanup.
    bool Tail = PendingStackCall && (MI->getOpcode() == AVM::RELAX_JMP ||
                                     MI->getOpcode() == AVM::JMPP);
    unsigned const Bytes = OutgoingBytes;
    if (MI->isCall() || Tail) {
      StackCalls.push_back({OutMI, OutgoingBytes, Tail, TargetSet});
      OutgoingBytes = 0;
      TargetSet = 0;
      PendingStackCall = false;
    }
    EmitToStreamer(*OutStreamer, OutMI);
    // A call that returns here resumes at the label. A tail transfer never
    // returns, so only ordinary calls in functions with landing pads need one.
    if (MI->isCall() && !Tail && HasLandingPads) {
      MCSymbol *ReturnLabel = OutContext.createTempSymbol("eh_call");
      OutStreamer->emitLabel(ReturnLabel);
      EHCalls.push_back({ReturnLabel, Bytes});
    }
  }

  static char ID;
};
} // namespace

char AVMAsmPrinter::ID = 0;

INITIALIZE_PASS(AVMAsmPrinter, DEBUG_TYPE, "AVM Assembly Printer", false, false)

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeAVMAsmPrinter() {
  RegisterAsmPrinter<AVMAsmPrinter> X(getTheAVMTarget());
}
