//===- AVMTargetMachine.cpp - AVM target machine --------------------------===//

#include "AVMTargetMachine.h"
#include "AVM.h"
#include "AVMMachineFunctionInfo.h"
#include "AVMTargetObjectFile.h"
#include "AVMTargetTransformInfo.h"
#include "TargetInfo/AVMTargetInfo.h"
#include "llvm/Analysis/TargetTransformInfo.h"
#include "llvm/CodeGen/GlobalMerge.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/Passes.h"
#include "llvm/CodeGen/TargetPassConfig.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Module.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Pass.h"
#include "llvm/Support/Compiler.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Transforms/InstCombine/InstCombine.h"

using namespace llvm;

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void LLVMInitializeAVMTarget() {
  RegisterTargetMachine<AVMTargetMachine> X(getTheAVMTarget());
  PassRegistry &PR = *PassRegistry::getPassRegistry();
  initializeAVMAsmPrinterPass(PR);
  initializeAVMTailDuplicationPass(PR);
  registerAVMTailDuplicationOptions();
  initializeAVMBranchPolarityPass(PR);
  initializeAVMCanonicalizeBooleansPass(PR);
  initializeAVMBytePHIsPass(PR);
  initializeAVMIntegerCombinePass(PR);
  initializeAVMLoopStrengthReducePass(PR);
  initializeAVMUnitStrideLoopsPass(PR);
  initializeAVMExitValuesPass(PR);
  initializeAVMConstantInitializersPass(PR);
  initializeAVMConstantWidthsPass(PR);
  initializeAVMAggregateReturnsPass(PR);
  initializeAVMAggregateArgumentsPass(PR);
  initializeAVMDAGToDAGISelLegacyPass(PR);
  initializeAVMExpandPseudoPass(PR);
  initializeAVMFixedFloatRegsPass(PR);
  initializeAVMFinalControlFlowPass(PR);
  initializeAVMLatePeepholePass(PR);
  initializeAVMAddressReusePass(PR);
  initializeAVMPrivateSpillCleanupPass(PR);
  initializeAVMProgramMemoryWideningPass(PR);
  initializeAVMWidenOddIntegersPass(PR);
  initializeAVMAtomicLibcallsPass(PR);
  initializeAVMStackObjectAlignmentPass(PR);
  initializeAVMSystemServiceRegionsPass(PR);
  initializeAVMExpandSystemServicesPass(PR);
}

AVMTargetMachine::AVMTargetMachine(const Target &T, const Triple &TT,
                                   StringRef CPU, StringRef FS,
                                   const TargetOptions &Options,
                                   std::optional<Reloc::Model>,
                                   std::optional<CodeModel::Model>,
                                   CodeGenOptLevel OL, bool)
    : CodeGenTargetMachineImpl(T, TT, CPU, FS, Options, Reloc::Static,
                               CodeModel::Large, OL),
      TLOF(std::make_unique<AVMTargetObjectFile>()) {
  // Safety metadata is part of the AVM ABI, including LTO code generation.
  this->Options.EmitStackSizeSection = true;
  setSupportsExceptionModel(ExceptionHandling::DwarfCFI);
  initAsmInfo();
}

AVMTargetMachine::~AVMTargetMachine() = default;

TargetTransformInfo
AVMTargetMachine::getTargetTransformInfo(const Function &F) const {
  return TargetTransformInfo(std::make_unique<AVMTTIImpl>(this, F));
}

const AVMSubtarget *
AVMTargetMachine::getSubtargetImpl(const Function &F) const {
  Attribute CPUAttr = F.getFnAttribute("target-cpu");
  Attribute TuneAttr = F.getFnAttribute("tune-cpu");
  Attribute FSAttr = F.getFnAttribute("target-features");

  std::string CPU =
      CPUAttr.isValid() ? CPUAttr.getValueAsString().str() : TargetCPU;
  if (CPU.empty())
    CPU = "avm1";
  std::string TuneCPU = TuneAttr.isValid() ? TuneAttr.getValueAsString().str()
                                           : "avm-interpreter-32u4-v1";
  if (TuneCPU.empty())
    TuneCPU = "avm-interpreter-32u4-v1";
  std::string FS =
      FSAttr.isValid() ? FSAttr.getValueAsString().str() : TargetFS;

  if (TuneCPU != "avm-interpreter-32u4-v1")
    report_fatal_error(Twine("unknown AVM tune CPU '") + TuneCPU + "'");

  auto &ST = SubtargetMap[CPU + "\n" + TuneCPU + "\n" + FS];
  if (!ST) {
    ST = std::make_unique<AVMSubtarget>(TargetTriple, CPU, TuneCPU, FS, *this);
  }
  return ST.get();
}

namespace {
// Run global merging after generic loop strength reduction, so induction
// variable selection sees the original globals and instruction selection sees
// their shared layout. The legacy GlobalMerge FunctionPass merges globals in
// doInitialization(), which runs before loop strength reduction.
class AVMGlobalMerge : public ModulePass {
  const AVMTargetMachine &TM;

public:
  static char ID;
  explicit AVMGlobalMerge(const AVMTargetMachine &TM)
      : ModulePass(ID), TM(TM) {}

  bool runOnModule(Module &M) override {
    GlobalMergeOptions Options;
    Options.MaxOffset = 224;
    Options.MergeExternal = false;
    ModuleAnalysisManager MAM;
    return !GlobalMergePass(&TM, Options).run(M, MAM).areAllPreserved();
  }

  StringRef getPassName() const override { return "AVM late global merging"; }
};
char AVMGlobalMerge::ID;

// The legacy DeadMachineInstructionElim pass requires IsSSA. After allocation
// there are no virtual registers, so elimination uses physical-register
// liveness. Set IsSSA only while running that pass.
class AVMDeclareSSA final : public MachineFunctionPass {
  bool SSA;

public:
  static char ID;
  explicit AVMDeclareSSA(bool SSA) : MachineFunctionPass(ID), SSA(SSA) {}

  bool runOnMachineFunction(MachineFunction &MF) override {
    if (SSA)
      MF.getProperties().setIsSSA();
    else
      MF.getProperties().resetIsSSA();
    return false;
  }

  StringRef getPassName() const override {
    return SSA ? "AVM begin post-RA SSA scope" : "AVM end post-RA SSA scope";
  }
};
char AVMDeclareSSA::ID;

class AVMPassConfig final : public TargetPassConfig {
public:
  AVMPassConfig(AVMTargetMachine &TM, PassManagerBase &PM)
      : TargetPassConfig(TM, PM) {}

  void addIRPasses() override {
    TargetPassConfig::addIRPasses();

    if (getOptLevel() != CodeGenOptLevel::None) {
      // Specialize local aggregate calls before SelectionDAG lowers byval
      // arguments to outgoing copies.
      addPass(createAVMAggregateReturnsPass());
      addPass(createAVMAggregateArgumentsPass());
      addPass(createAVMProgramMemoryWideningPass());
      addPass(createAVMConstantWidthsPass());
      addPass(createInstructionCombiningPass());
      addPass(createAVMConstantInitializersPass());
    }

    // Back over-aligned objects with byte-aligned storage and align their
    // addresses explicitly because the incoming stack can be byte-aligned.
    addPass(createAVMStackObjectAlignmentPass());
    // Select the sized helpers for byte-aligned eight-byte atomics before
    // AtomicExpand can introduce generic calls or retry loops. Those expansions
    // can require large frames at -O0.
    addPass(createAVMAtomicLibcallsPass());
    addPass(createAtomicExpandLegacyPass());
    // Widen odd-width operations that SelectionDAG cannot reliably legalize,
    // including _BitInt shifts at -O0.
    addPass(createAVMWidenOddIntegersPass());
    addPass(createAVMStackTargetsPass());
  }

  bool addInstSelector() override {
    addPass(createAVMISelDag(getTM<AVMTargetMachine>(), getOptLevel()));
    return false;
  }

  bool addPreISel() override {
    if (getOptLevel() != CodeGenOptLevel::None) {
      // Keep merged local objects within reach of one base address and leave
      // external symbols alone.
      addPass(new AVMGlobalMerge(getTM<AVMTargetMachine>()));
      // With a shared base, the pointer can replace the loop index in both
      // address calculations and the exit test.
      addPass(createAVMUnitStrideLoopsPass());
    }
    return false;
  }

  void addCodeGenPrepare() override {
    TargetPassConfig::addCodeGenPrepare();
    // Match integer operations across blocks before SelectionDAG splits
    // their producers and consumers into separate DAGs.
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(createAVMIntegerCombinePass());
    // After CodeGenPrepare, express PHI webs of zero-extended bytes as native
    // i16 values before SelectionDAG legalization.
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(createAVMBytePHIsPass());
    // Keep loop pointer increments next to their loads for DAG postincrement
    // matching, and expose byte operand ranges to instruction selection.
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(createAVMLoopStrengthReducePass());
  }

  void addPreRegAlloc() override {
    // Localize fixed floating-point operands before service regions introduce
    // their own values constrained to singleton register classes.
    addPass(createAVMFixedFloatRegsPass());
    // Prove boolean recurrences while machine SSA still exposes the PHI webs.
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(createAVMCanonicalizeBooleansPass());
    addPass(createAVMSystemServiceRegionsPass());
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(createAVMExitValuesPass());
  }

  void addPreSched2() override {
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(&IfConverterID);
  }

  bool addRegAssignAndRewriteOptimized() override {
    bool Rewritten = TargetPassConfig::addRegAssignAndRewriteOptimized();
    // Allocation introduces the spill stores and reloads. Optimize them while
    // private slots still have distinct identities, before coloring.
    if (Rewritten)
      addPass(createAVMPrivateSpillCleanupPass());
    return Rewritten;
  }

  void addPreEmitPass() override {
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(createAVMTailDuplicationPass(getOptLevel()));
    // Choose branch polarity for the CFG after any tail duplication.
    addPass(createAVMBranchPolarityPass());
    // Resolve service register moves using physical liveness. The general
    // pseudo expander can then emit services whose operands are already in ABI
    // registers.
    addPass(createAVMExpandSystemServicesPass());
    addPass(createAVMExpandPseudoPass());
    // Address reuse and the peepholes match expanded instructions. Run dead
    // instruction elimination afterward to remove unused address setup.
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(createAVMAddressReusePass());
    if (getOptLevel() != CodeGenOptLevel::None)
      addPass(createAVMLatePeepholePass());
    addPass(new AVMDeclareSSA(true));
    addPass(&DeadMachineInstructionElimID);
    addPass(new AVMDeclareSSA(false));
    // Fold transfers and repair CFI once dead code has been removed.
    addPass(createAVMFinalControlFlowPass());
  }
};
} // namespace

TargetPassConfig *AVMTargetMachine::createPassConfig(PassManagerBase &PM) {
  return new AVMPassConfig(*this, PM);
}

MachineFunctionInfo *AVMTargetMachine::createMachineFunctionInfo(
    BumpPtrAllocator &Allocator, const Function &F,
    const TargetSubtargetInfo *STI) const {
  return AVMMachineFunctionInfo::create<AVMMachineFunctionInfo>(Allocator, F,
                                                                STI);
}
