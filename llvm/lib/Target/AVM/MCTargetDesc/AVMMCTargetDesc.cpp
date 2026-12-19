//===- AVMMCTargetDesc.cpp - AVM MC target registration -------------------===//

#include "AVMMCTargetDesc.h"
#include "AVMInstPrinter.h"
#include "AVMMCExpr.h"
#include "TargetInfo/AVMTargetInfo.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/MC/MCAsmInfo.h"
#include "llvm/MC/MCAsmInfoELF.h"
#include "llvm/MC/MCDisassembler/MCRelocationInfo.h"
#include "llvm/MC/MCDwarf.h"
#include "llvm/MC/MCELFObjectWriter.h"
#include "llvm/MC/MCELFStreamer.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/MCInstrAnalysis.h"
#include "llvm/MC/MCInstrInfo.h"
#include "llvm/MC/MCRegisterInfo.h"
#include "llvm/MC/MCSubtargetInfo.h"
#include "llvm/MC/MCValue.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Compiler.h"

using namespace llvm;

static bool isUpperRegister(MCRegister Reg) {
  return Reg == AVM::R4 || Reg == AVM::R5 || Reg == AVM::R6 || Reg == AVM::R7;
}

static void canonicalizeMemoryInstruction(MCInst &Inst) {
  // An explicit zero displacement need not pay for the displaced encoding.
  auto IsLow = [](unsigned Reg) {
    return Reg == AVM::R0 || Reg == AVM::R1 || Reg == AVM::R2 || Reg == AVM::R3;
  };

  unsigned Opcode = Inst.getOpcode();
  bool IsLoad = Opcode == AVM::DPLD8U || Opcode == AVM::DPLD16;
  bool IsStore = Opcode == AVM::DPST8 || Opcode == AVM::DPST16;
  if (IsLoad || IsStore) {
    unsigned AddrIndex = IsLoad ? 1 : 0;
    unsigned DispIndex = IsLoad ? 2 : 1;
    unsigned DataIndex = IsLoad ? 0 : 2;
    if (Inst.getNumOperands() != 3 || !Inst.getOperand(AddrIndex).isReg() ||
        !Inst.getOperand(DataIndex).isReg() ||
        !Inst.getOperand(DispIndex).isImm() ||
        Inst.getOperand(DispIndex).getImm() != 0 ||
        !isUpperRegister(Inst.getOperand(AddrIndex).getReg()))
      return;

    unsigned DataReg = Inst.getOperand(DataIndex).getReg();
    if (!isUpperRegister(DataReg) && !IsLow(DataReg))
      return;
    // The compact self-store slots now encode stack word accesses.
    if (IsStore && DataReg == Inst.getOperand(AddrIndex).getReg())
      return;
    switch (Opcode) {
    case AVM::DPLD8U:
      Inst.setOpcode(isUpperRegister(DataReg) ? AVM::LD8U : AVM::F5LD8U);
      break;
    case AVM::DPLD16:
      Inst.setOpcode(isUpperRegister(DataReg) ? AVM::LD16 : AVM::F5LD16);
      break;
    case AVM::DPST8:
      Inst.setOpcode(isUpperRegister(DataReg) ? AVM::ST8 : AVM::F3ST8);
      break;
    case AVM::DPST16:
      Inst.setOpcode(isUpperRegister(DataReg) ? AVM::ST16 : AVM::F5ST16);
      break;
    }
    Inst.erase(Inst.begin() + DispIndex);
    return;
  }

  bool IsPostLoad = Opcode == AVM::GPLD8U_POST || Opcode == AVM::GPLD16_POST;
  bool IsPostStore = Opcode == AVM::GPST8_POST || Opcode == AVM::GPST16_POST;
  if ((IsPostLoad || IsPostStore) && Inst.getNumOperands() == 2 &&
      Inst.getOperand(IsPostLoad ? 1 : 0).isReg() &&
      isUpperRegister(Inst.getOperand(IsPostLoad ? 1 : 0).getReg())) {
    switch (Opcode) {
    case AVM::GPLD8U_POST:
      Inst.setOpcode(AVM::F7LD8U_POST);
      break;
    case AVM::GPLD16_POST:
      Inst.setOpcode(AVM::F7LD16_POST);
      break;
    case AVM::GPST8_POST:
      Inst.setOpcode(AVM::F6ST8_POST);
      break;
    case AVM::GPST16_POST:
      Inst.setOpcode(AVM::F7ST16_POST);
      break;
    }
  }
}

bool llvm::AVM_MC::canonicalizeMatrixDiagonal(MCInst &Inst) {
  if (Inst.getNumOperands() != 2 || !Inst.getOperand(0).isReg() ||
      !Inst.getOperand(1).isReg() ||
      Inst.getOperand(0).getReg() != Inst.getOperand(1).getReg() ||
      !isUpperRegister(Inst.getOperand(0).getReg()))
    return false;

  switch (Inst.getOpcode()) {
  case AVM::SUB:
    Inst.setOpcode(AVM::XOR);
    return true;
  case AVM::CMP:
    // A self compare sets the same CC bits for any register value.
    Inst.setOpcode(AVM::CMP_RR);
    Inst.getOperand(0).setReg(AVM::R0);
    Inst.getOperand(1).setReg(AVM::R0);
    return true;
  case AVM::AND:
  case AVM::OR:
    Inst.setOpcode(AVM::MOV);
    Inst.getOperand(0).setReg(AVM::R4);
    Inst.getOperand(1).setReg(AVM::R4);
    return true;
  case AVM::ST8:
  case AVM::ST16:
    Inst.setOpcode(Inst.getOpcode() == AVM::ST8 ? AVM::DPST8 : AVM::DPST16);
    Inst.insert(Inst.begin() + 1, MCOperand::createImm(0));
    return true;
  default:
    return false;
  }
}

void llvm::AVM_MC::canonicalizeInstruction(MCInst &Inst) {
  canonicalizeMemoryInstruction(Inst);
  if (canonicalizeMatrixDiagonal(Inst))
    return;

  const unsigned Opcode = Inst.getOpcode();
  switch (Opcode) {
  case AVM::TESTAND8:
    if (Inst.getNumOperands() == 2 && Inst.getOperand(0).isReg() &&
        Inst.getOperand(1).isReg() &&
        Inst.getOperand(0).getReg() == Inst.getOperand(1).getReg()) {
      Inst.setOpcode(isUpperRegister(Inst.getOperand(0).getReg())
                         ? AVM::TST8_SHORT
                         : AVM::TST8);
      Inst.erase(Inst.begin() + 1);
    }
    return;
  case AVM::TST8:
  case AVM::ZEXT8:
    if (Inst.getNumOperands() == 1 && Inst.getOperand(0).isReg() &&
        isUpperRegister(Inst.getOperand(0).getReg()))
      Inst.setOpcode(Opcode == AVM::TST8 ? AVM::TST8_SHORT : AVM::ZEXT8_SHORT);
    return;
  case AVM::LDSP16:
  case AVM::LDSP16_COMPACT:
  case AVM::STSP16:
  case AVM::STSP16_COMPACT: {
    if (Inst.getNumOperands() != 2)
      return;
    const bool IsStore = Opcode == AVM::STSP16 || Opcode == AVM::STSP16_COMPACT;
    const MCOperand &Reg = Inst.getOperand(IsStore ? 1 : 0);
    const MCOperand &Offset = Inst.getOperand(IsStore ? 0 : 1);
    if (Reg.isReg() && isUpperRegister(Reg.getReg()) && Offset.isImm() &&
        (Offset.getImm() == 0 || Offset.getImm() == 2))
      Inst.setOpcode(IsStore ? AVM::STSP16_SHORT : AVM::LDSP16_SHORT);
    return;
  }
  default:
    return;
  }
}

#define GET_INSTRINFO_MC_DESC
#define GET_INSTRINFO_MC_HELPERS
#define ENABLE_INSTR_PREDICATE_VERIFIER
#include "AVMGenInstrInfo.inc"
#define GET_REGINFO_MC_DESC
#include "AVMGenRegisterInfo.inc"
#define GET_SUBTARGETINFO_MC_DESC
#include "AVMGenSubtargetInfo.inc"

namespace {

class AVMObjectTargetStreamer final : public MCTargetStreamer {
public:
  explicit AVMObjectTargetStreamer(MCStreamer &S) : MCTargetStreamer(S) {
    static_cast<MCELFStreamer &>(S).getWriter().setELFHeaderEFlags(
        ELF::EF_AVM_ABI_V4);
  }
};

class AVMMCAsmInfo final : public MCAsmInfoELF {
public:
  AVMMCAsmInfo(const Triple &, const MCTargetOptions &Options)
      : MCAsmInfoELF(Options) {
    CommentString = ";";
    SeparatorString = "\n";
    WeakRefDirective = "\t.weak\t";
    CodePointerSize = AVM::ProgramAddressSize;
    // CFI offsets must describe the packed three-byte return address as well
    // as two-byte saved registers, so the data-alignment factor is one byte.
    CalleeSaveStackSlotSize = 1;
    MaxInstLength = 3 + 4 * 255; // FPOLY includes its inline coefficients.
    MinInstAlignment = 1;
    SupportsDebugInformation = true;
    UsesCFIWithoutEH = true;
    UnwindTablesUseDebugFrame = true;
  }

  void printSpecifierExpr(raw_ostream &OS,
                          const MCSpecifierExpr &Expr) const override {
    StringRef Name;
    switch (Expr.getSpecifier()) {
    case AVM::VK_AVM_LO16:
      Name = "lo16";
      break;
    case AVM::VK_AVM_HI8:
      Name = "hi8";
      break;
    case AVM::VK_AVM_PROG24:
      Name = "prog24";
      break;
    default:
      llvm_unreachable("unknown AVM expression modifier");
    }
    OS << '%' << Name << '(';
    printExpr(OS, *Expr.getSubExpr());
    OS << ')';
  }

  bool evaluateAsRelocatableImpl(const MCSpecifierExpr &Expr, MCValue &Res,
                                 const MCAssembler *Asm) const override {
    if (!Expr.getSubExpr()->evaluateAsRelocatable(Res, Asm))
      return false;
    if (!AVM::isAVMExprKind(Expr.getSpecifier()))
      return false;
    if (!Res.isAbsolute()) {
      Res.setSpecifier(Expr.getSpecifier());
      return !Res.getSubSym();
    }
    const int64_t Value = Res.getConstant();
    if (!AVM::isProgramAddress(Value))
      return false;
    switch (Expr.getSpecifier()) {
    case AVM::VK_AVM_LO16:
      Res.setConstant(Value & 0xffff);
      break;
    case AVM::VK_AVM_HI8:
      Res.setConstant((Value >> 16) & 0xff);
      break;
    case AVM::VK_AVM_PROG24:
      break;
    default:
      llvm_unreachable("unknown AVM expression modifier");
    }
    return true;
  }
};

static MCAsmInfo *createAVMMCAsmInfo(const MCRegisterInfo &MRI,
                                     const Triple &TT,
                                     const MCTargetOptions &Options) {
  auto *MAI = new AVMMCAsmInfo(TT, Options);
  // CALL pushes a packed three-byte return address.  CFA denotes the caller's
  // SP before that push; it is therefore SP+3 at callee entry.
  MAI->addInitialFrameState(MCCFIInstruction::cfiDefCfa(
      nullptr, MRI.getDwarfRegNum(AVM::SP, true), AVM::ReturnAddressSize));
  MAI->addInitialFrameState(MCCFIInstruction::createOffset(
      nullptr, MRI.getDwarfRegNum(AVM::PC, true),
      -static_cast<int>(AVM::ReturnAddressSize)));
  return MAI;
}

static MCInstrInfo *createAVMMCInstrInfo() {
  auto *Info = new MCInstrInfo();
  InitAVMMCInstrInfo(Info);
  return Info;
}

static MCRegisterInfo *createAVMMCRegisterInfo(const Triple &) {
  auto *Info = new MCRegisterInfo();
  InitAVMMCRegisterInfo(Info, AVM::PC);
  return Info;
}

static MCSubtargetInfo *createAVMMCSubtargetInfo(const Triple &TT,
                                                 StringRef CPU, StringRef FS) {
  StringRef EffectiveCPU = CPU.empty() ? "avm1" : CPU;
  return createAVMMCSubtargetInfoImpl(TT, EffectiveCPU,
                                      "avm-interpreter-32u4-v1", FS);
}

class AVMMCInstrAnalysis final : public MCInstrAnalysis {
public:
  explicit AVMMCInstrAnalysis(const MCInstrInfo *Info)
      : MCInstrAnalysis(Info) {}

  bool evaluateBranch(const MCInst &Inst, uint64_t Addr, uint64_t Size,
                      uint64_t &Target) const override {
    if ((!isBranch(Inst) && !isCall(Inst)) || Inst.getNumOperands() != 1 ||
        !Inst.getOperand(0).isImm() || !AVM::isProgramAddress(Addr))
      return false;

    int64_t Value = Inst.getOperand(0).getImm();
    // Relative control transfers are based on the end of the instruction.
    // Far transfers carry an absolute, packed 24-bit program address.
    if (Inst.getOpcode() != AVM::JMPF && Inst.getOpcode() != AVM::CALLF)
      Value += static_cast<int64_t>(Addr) + Size;
    if (!AVM::isProgramAddress(Value))
      return false;
    Target = Value;
    return true;
  }
};

static MCInstrAnalysis *createAVMMCInstrAnalysis(const MCInstrInfo *Info) {
  return new AVMMCInstrAnalysis(Info);
}

static MCInstPrinter *createAVMMCInstPrinter(const Triple &, unsigned Variant,
                                             const MCAsmInfo &MAI,
                                             const MCInstrInfo &MII,
                                             const MCRegisterInfo &MRI) {
  if (Variant != 0)
    return nullptr;
  return new AVMInstPrinter(MAI, MII, MRI);
}

static MCTargetStreamer *
createAVMObjectTargetStreamer(MCStreamer &S, const MCSubtargetInfo &) {
  return new AVMObjectTargetStreamer(S);
}

static MCTargetStreamer *createAVMNullTargetStreamer(MCStreamer &S) {
  return new MCTargetStreamer(S);
}

static MCRelocationInfo *createAVMMCRelocationInfo(const Triple &TT,
                                                   MCContext &Ctx) {
  return llvm::createMCRelocationInfo(TT, Ctx);
}

} // namespace

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void LLVMInitializeAVMTargetMC() {
  Target &T = getTheAVMTarget();
  TargetRegistry::RegisterMCAsmInfo(T, createAVMMCAsmInfo);
  TargetRegistry::RegisterMCInstrInfo(T, createAVMMCInstrInfo);
  TargetRegistry::RegisterMCInstrAnalysis(T, createAVMMCInstrAnalysis);
  TargetRegistry::RegisterMCRegInfo(T, createAVMMCRegisterInfo);
  TargetRegistry::RegisterMCSubtargetInfo(T, createAVMMCSubtargetInfo);
  TargetRegistry::RegisterMCInstPrinter(T, createAVMMCInstPrinter);
  TargetRegistry::RegisterMCCodeEmitter(T, createAVMMCCodeEmitter);
  TargetRegistry::RegisterMCAsmBackend(T, createAVMAsmBackend);
  TargetRegistry::RegisterMCRelocationInfo(T, createAVMMCRelocationInfo);
  TargetRegistry::RegisterObjectTargetStreamer(T,
                                               createAVMObjectTargetStreamer);
  TargetRegistry::RegisterNullTargetStreamer(T, createAVMNullTargetStreamer);
}
