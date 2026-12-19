//===- AVMMachineFunctionInfo.cpp - AVM machine function info -------------===//

#include "AVMMachineFunctionInfo.h"
#include "llvm/IR/InstIterator.h"

using namespace llvm;

void AVMMachineFunctionInfo::anchor() {}

bool AVMMachineFunctionInfo::shouldInlineVariableShifts(const Function &F) {
  if (InlineVariableShifts)
    return *InlineVariableShifts;

  // Budget for a pair of shifts, as in a rotate. Duplicating the full
  // carry and word-selection sequences at more sites bloats branch-heavy
  // conversion code. Count once, independently of DAG visitation order.
  unsigned Sites = 0;
  for (const Instruction &I : instructions(F))
    if (I.isShift() && I.getType()->isIntegerTy(32) &&
        !isa<ConstantInt>(I.getOperand(1)) && ++Sites > 2)
      break;
  InlineVariableShifts = Sites <= 2;
  return *InlineVariableShifts;
}

MachineFunctionInfo *AVMMachineFunctionInfo::clone(
    BumpPtrAllocator &, MachineFunction &DestMF,
    const DenseMap<MachineBasicBlock *, MachineBasicBlock *> &) const {
  return DestMF.cloneInfo<AVMMachineFunctionInfo>(*this);
}
