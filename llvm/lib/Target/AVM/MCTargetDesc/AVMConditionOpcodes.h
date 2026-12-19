//===- AVMConditionOpcodes.h - Condition to opcode mapping ------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_AVM_MCTARGETDESC_AVMCONDITIONOPCODES_H
#define LLVM_LIB_TARGET_AVM_MCTARGETDESC_AVMCONDITIONOPCODES_H

#include "AVMMCTargetDesc.h"
#include "llvm/BinaryFormat/AVMEncoding.h"

namespace llvm::AVM {
struct ConditionOpcodes {
  AVMCC::CondCode Code;
  unsigned Branch8;
  unsigned Branch16;
  unsigned RelaxBranch;
  unsigned CSet;
  unsigned CMov;
};

// The same semantic condition indexes this table of machine opcodes and the
// wire encodings used by the assembler, disassembler and linker.
inline constexpr ConditionOpcodes Conditions[] = {
#define AVM_CONDITION(Name, ...)                                               \
  {AVMCC::Name,     BR##Name##8, BR##Name##16,                                 \
   RELAX_BR_##Name, CSET_##Name, CMOV_##Name},
#include "llvm/BinaryFormat/AVMConditions.def"
};
static_assert(std::size(Conditions) == AVMCC::NumConditions);

constexpr const ConditionOpcodes *
findCondition(unsigned Opcode, unsigned ConditionOpcodes::*Field) {
  for (const auto &Entry : Conditions)
    if (Entry.*Field == Opcode)
      return &Entry;
  return nullptr;
}

constexpr const ConditionOpcodes *findBranchCondition(unsigned Opcode) {
  for (const auto &Entry : Conditions)
    if (Entry.RelaxBranch == Opcode || Entry.Branch8 == Opcode ||
        Entry.Branch16 == Opcode)
      return &Entry;
  return nullptr;
}

constexpr bool isConditionalBranch(unsigned Opcode) {
  return Opcode == BR_CC_PSEUDO || findBranchCondition(Opcode);
}

constexpr bool isDirectJump(unsigned Opcode) {
  return Opcode == JMP_PSEUDO || Opcode == RELAX_JMP || Opcode == JMP8 ||
         Opcode == JMP16 || Opcode == JMPF;
}
} // namespace llvm::AVM

#endif // LLVM_LIB_TARGET_AVM_MCTARGETDESC_AVMCONDITIONOPCODES_H
