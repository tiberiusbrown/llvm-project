//===- AVM.h - Top-level AVM backend interface ------------------*- C++ -*-===//

#ifndef LLVM_LIB_TARGET_AVM_AVM_H
#define LLVM_LIB_TARGET_AVM_AVM_H

#include "MCTargetDesc/AVMMCTargetDesc.h"
#include "llvm/BinaryFormat/AVMEncoding.h"
#include "llvm/Target/TargetMachine.h"

namespace llvm {
class AVMTargetMachine;
class FunctionPass;
class ModulePass;
class PassRegistry;

FunctionPass *createAVMISelDag(AVMTargetMachine &TM, CodeGenOptLevel OptLevel);
ModulePass *createAVMStackTargetsPass();
ModulePass *createAVMConstantInitializersPass();
ModulePass *createAVMConstantWidthsPass();
ModulePass *createAVMAggregateReturnsPass();
ModulePass *createAVMAggregateArgumentsPass();
FunctionPass *createAVMTailDuplicationPass(
    CodeGenOptLevel OptLevel = CodeGenOptLevel::Default);
FunctionPass *createAVMBranchPolarityPass();
FunctionPass *createAVMCanonicalizeBooleansPass();
FunctionPass *createAVMBytePHIsPass();
FunctionPass *createAVMIntegerCombinePass();
FunctionPass *createAVMLoopStrengthReducePass();
FunctionPass *createAVMUnitStrideLoopsPass();
FunctionPass *createAVMExitValuesPass();
FunctionPass *createAVMExpandPseudoPass();
FunctionPass *createAVMFixedFloatRegsPass();
FunctionPass *createAVMFinalControlFlowPass();
FunctionPass *createAVMLatePeepholePass();
FunctionPass *createAVMAddressReusePass();
FunctionPass *createAVMPrivateSpillCleanupPass();
FunctionPass *createAVMProgramMemoryWideningPass();
FunctionPass *createAVMWidenOddIntegersPass();
FunctionPass *createAVMAtomicLibcallsPass();
FunctionPass *createAVMStackObjectAlignmentPass();
FunctionPass *createAVMSystemServiceRegionsPass();
FunctionPass *createAVMExpandSystemServicesPass();

void initializeAVMAsmPrinterPass(PassRegistry &);
void initializeAVMConstantInitializersPass(PassRegistry &);
void initializeAVMConstantWidthsPass(PassRegistry &);
void initializeAVMAggregateReturnsPass(PassRegistry &);
void initializeAVMAggregateArgumentsPass(PassRegistry &);
void initializeAVMTailDuplicationPass(PassRegistry &);
void registerAVMTailDuplicationOptions();
void initializeAVMBranchPolarityPass(PassRegistry &);
void initializeAVMCanonicalizeBooleansPass(PassRegistry &);
void initializeAVMBytePHIsPass(PassRegistry &);
void initializeAVMIntegerCombinePass(PassRegistry &);
void initializeAVMLoopStrengthReducePass(PassRegistry &);
void initializeAVMUnitStrideLoopsPass(PassRegistry &);
void initializeAVMExitValuesPass(PassRegistry &);
void initializeAVMDAGToDAGISelLegacyPass(PassRegistry &);
void initializeAVMExpandPseudoPass(PassRegistry &);
void initializeAVMFixedFloatRegsPass(PassRegistry &);
void initializeAVMFinalControlFlowPass(PassRegistry &);
void initializeAVMLatePeepholePass(PassRegistry &);
void initializeAVMAddressReusePass(PassRegistry &);
void initializeAVMPrivateSpillCleanupPass(PassRegistry &);
void initializeAVMProgramMemoryWideningPass(PassRegistry &);
void initializeAVMWidenOddIntegersPass(PassRegistry &);
void initializeAVMAtomicLibcallsPass(PassRegistry &);
void initializeAVMStackObjectAlignmentPass(PassRegistry &);
void initializeAVMSystemServiceRegionsPass(PassRegistry &);
void initializeAVMExpandSystemServicesPass(PassRegistry &);
} // namespace llvm

#endif // LLVM_LIB_TARGET_AVM_AVM_H
