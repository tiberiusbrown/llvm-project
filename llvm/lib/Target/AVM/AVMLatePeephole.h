//===-- AVMLatePeephole.h - AVM post-allocation cleanups ---------*- C++
//-*-===//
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

namespace AVM {

inline bool isWordStackStore(const MachineInstr &MI) {
  return MI.getOpcode() == STSP16_COMPACT || MI.getOpcode() == STSP16;
}

inline bool isWordStackLoad(const MachineInstr &MI) {
  return MI.getOpcode() == LDSP16_COMPACT || MI.getOpcode() == LDSP16;
}

// Indexed by AVMCC::CondCode. Adjacent entries are complementary conditions.
inline constexpr unsigned CSetOpcodes[] = {CSET_EQ,  CSET_NE,  CSET_ULT,
                                           CSET_UGE, CSET_SLT, CSET_SGE};
inline constexpr unsigned CMovOpcodes[] = {CMOV_EQ,  CMOV_NE,  CMOV_ULT,
                                           CMOV_UGE, CMOV_SLT, CMOV_SGE};
inline constexpr unsigned BranchOpcodes[] = {RELAX_BR_EQ,  RELAX_BR_NE,
                                             RELAX_BR_ULT, RELAX_BR_UGE,
                                             RELAX_BR_SLT, RELAX_BR_SGE};

bool cleanRegisterAndStackValues(MachineBasicBlock &MBB,
                                 const AVMInstrInfo &TII,
                                 const AVMRegisterRange &Ranges);

/// Split one select into two return paths. The caller repairs CFG liveness.
bool branchAroundExpensiveSelect(MachineBasicBlock &MBB,
                                 const AVMInstrInfo &TII);

} // namespace AVM
} // namespace llvm

#endif
