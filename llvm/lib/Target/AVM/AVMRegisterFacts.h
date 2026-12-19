//===- AVMRegisterFacts.h - AVM word register facts -------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_AVM_AVMREGISTERFACTS_H
#define LLVM_LIB_TARGET_AVM_AVMREGISTERFACTS_H

#include "MCTargetDesc/AVMConditionOpcodes.h"
#include "MCTargetDesc/AVMMCTargetDesc.h"
#include "llvm/CodeGen/Register.h"
#include "llvm/MC/MCRegister.h"
#include <iterator>

namespace llvm::AVM {

inline constexpr MCPhysReg WordRegs[] = {R0, R1, R2, R3, R4, R5, R6, R7};
inline constexpr unsigned NumWordRegs = std::size(WordRegs);
// Spill-slot indices in the range analysis start at NumWordRegs.
inline constexpr unsigned InvalidWordIndex = -1u;

constexpr unsigned getWordIndex(Register Reg) {
  for (unsigned I = 0; I != NumWordRegs; ++I)
    if (Reg == WordRegs[I])
      return I;
  return InvalidWordIndex;
}

/// Return whether the instruction's explicit word result has a zero high byte.
constexpr bool producesZeroExtendedByte(unsigned Opcode) {
  switch (Opcode) {
  case LDI8:
  case COLDLDI8:
  case LD8U:
  case F5LD8U:
  case DPLD8U:
  case LDM8U:
  case LDM8U_PAGED:
  case LDSP8U:
  case LDSP8U_COMPACT:
  case LDP8U:
  case LDP8U_POST:
  case F7LD8U_POST:
  case GPLD8U_POST:
  case ZEXT8:
  case MUL8:
  case BOOL:
    return true;
  default:
    return findCondition(Opcode, &ConditionOpcodes::CSet) != nullptr;
  }
}

} // namespace llvm::AVM

#endif // LLVM_LIB_TARGET_AVM_AVMREGISTERFACTS_H
