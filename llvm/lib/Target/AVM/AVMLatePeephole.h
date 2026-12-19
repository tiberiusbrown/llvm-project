//===- AVMLatePeephole.h - Post-allocation cleanups -------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_AVM_AVMLATEPEEPHOLE_H
#define LLVM_LIB_TARGET_AVM_AVMLATEPEEPHOLE_H

#include "MCTargetDesc/AVMMCTargetDesc.h"
#include "llvm/CodeGen/MachineInstr.h"

namespace llvm {
class AVMInstrInfo;
class AVMRegisterRange;
class MachineBasicBlock;
class MachineFunction;

namespace AVM {

inline bool isWordStackStore(const MachineInstr &MI) {
  return MI.getOpcode() == STSP16_COMPACT || MI.getOpcode() == STSP16;
}

inline bool isWordStackLoad(const MachineInstr &MI) {
  return MI.getOpcode() == LDSP16_COMPACT || MI.getOpcode() == LDSP16;
}

bool cleanRegisterAndStackValues(MachineBasicBlock &MBB,
                                 const AVMInstrInfo &TII,
                                 const AVMRegisterRange &Ranges);

/// Narrow sign tests before reusing condition codes across block boundaries.
bool optimizeLateComparisons(MachineFunction &MF, const AVMInstrInfo &TII);

/// Split one select into two return paths. The caller repairs CFG liveness.
bool branchAroundExpensiveSelect(MachineBasicBlock &MBB,
                                 const AVMInstrInfo &TII);

} // namespace AVM
} // namespace llvm

#endif // LLVM_LIB_TARGET_AVM_AVMLATEPEEPHOLE_H
