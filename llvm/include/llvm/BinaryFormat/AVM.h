//===- AVM.h - AVM binary format and stack ABI ------------------*- C++ -*-===//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#ifndef LLVM_BINARYFORMAT_AVM_H
#define LLVM_BINARYFORMAT_AVM_H

#include <cstdint>

namespace llvm::ELF {
// The primary opcode matrix introduced in AVM runtime version 7.
inline constexpr uint32_t EF_AVM_ABI_V4 = 0x00000004;
} // namespace llvm::ELF

namespace llvm::AVM {
inline constexpr uint8_t RuntimeVersion = 7;

// A register pair holds a program address, but the upper byte is padding.
inline constexpr unsigned ProgramAddressBits = 24;
inline constexpr unsigned ProgramAddressSize = ProgramAddressBits / 8;
inline constexpr uint32_t ProgramAddressMask =
    (uint32_t{1} << ProgramAddressBits) - 1;

constexpr bool isProgramAddress(uint64_t Address) {
  return Address <= ProgramAddressMask;
}

constexpr bool isPagedSRAMAddress(uint64_t Address) {
  return Address >= 0x0100 && Address < 0x0500;
}

constexpr uint8_t pagedSRAMPage(uint64_t Address) { return (Address >> 8) - 1; }

constexpr uint8_t pagedSRAMSecondary(unsigned Kind, unsigned Reg,
                                     uint64_t Address) {
  return 0x80 | (Kind << 5) | (Reg << 2) | pagedSRAMPage(Address);
}

inline constexpr uint64_t StackLimit = 256;
inline constexpr uint64_t StackTop = 0xA00;
inline constexpr uint64_t ReturnAddressSize = ProgramAddressSize;

// .avm.stackcalls consists of 9-byte records, with no padding:
// caller (3-byte relocated text address), callee (3-byte relocated text address
// or zero for an indirect call), outgoing bytes (uint16 LE), flags (uint8).
// Addresses are ELF section offsets, not packed interpreter program pointers.
// R_AVM_DEBUG24 relocations permit ordinary ELF symbol resolution. Each section
// has SHF_LINK_ORDER and the same COMDAT group as its associated text section.
inline constexpr unsigned StackCallRecordSize = 9;
inline constexpr unsigned StackCallIndirect = 1;
inline constexpr unsigned StackCallTail = 2;
// A function marker, not a call: dynamic allocation or opaque inline assembly
// prevents a complete bound. Caller is relocated; the remaining fields are 0.
inline constexpr unsigned StackCallIncomplete = 4;
// A function marker certifying that its machine calls have been recorded.
// Even leaf functions need this to distinguish legacy .stack_sizes-only
// objects from a complete callsite list. May be combined with Incomplete.
inline constexpr unsigned StackCallFunction = 8;
// Runtime dispatch contracts. Init/fini and registry dispatches are indirect.
// GuardedWeak certifies that an undefined weak callee is skipped at runtime.
inline constexpr unsigned StackCallInitArray = 16;
inline constexpr unsigned StackCallFiniArray = 32;
inline constexpr unsigned StackCallLocalDtors = 64;
inline constexpr unsigned StackCallGuardedWeak = 128;
// Indirect callee field diagnostic codes (no relocation).
inline constexpr unsigned StackGapPointerFlow = 1;
inline constexpr unsigned StackGapIterationLimit = 3;
} // namespace llvm::AVM

#endif // LLVM_BINARYFORMAT_AVM_H
