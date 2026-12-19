//===- AVMEncoding.h - AVM instruction encodings ----------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_BINARYFORMAT_AVMENCODING_H
#define LLVM_BINARYFORMAT_AVMENCODING_H

#include "llvm/BinaryFormat/AVM.h"
#include <cstdint>
#include <iterator>

// Only encoded bytes belong here. LLD interprets these without depending on
// the target's TableGen-generated instruction numbers.
namespace llvm::AVM::Encoding {
inline constexpr uint8_t Jump8 = 0xd4;
inline constexpr uint8_t Call8 = 0xd5;
inline constexpr uint8_t AdjustSP = 0xd6;
inline constexpr uint8_t System = 0xd7;
inline constexpr uint8_t Jump16 = 0xe0;
inline constexpr uint8_t Call16 = 0xe1;
inline constexpr uint8_t JumpFar = 0xe2;
inline constexpr uint8_t CallFar = 0xe3;
inline constexpr uint8_t JumpPair = 0xe4;
inline constexpr uint8_t CallPair = 0xe8;
inline constexpr uint8_t Return = 0xef;
inline constexpr uint8_t CSetPage = 0xf8;

inline constexpr unsigned ShortSize = 2;
inline constexpr unsigned LongSize = 3;
inline constexpr unsigned FarSize = 1 + ProgramAddressSize;
// An inverted short branch skips the far jump in the maximal sequence.
inline constexpr unsigned RelaxCondSize = ShortSize + FarSize;

inline constexpr uint8_t DataPage = 0xf0;
inline constexpr uint8_t LoadByte = 0x40;
inline constexpr uint8_t StoreByte = 0x48;
inline constexpr uint8_t LoadWord = 0x50;
inline constexpr uint8_t StoreWord = 0x58;
inline constexpr unsigned AbsoluteDataSize = 4;
inline constexpr unsigned PagedDataSize = 3;

constexpr bool isAbsoluteData(uint8_t Secondary) {
  return Secondary >= LoadByte && Secondary <= (StoreWord | 7);
}

constexpr unsigned absoluteDataKind(uint8_t Secondary) {
  return (Secondary - LoadByte) >> 3;
}
} // namespace llvm::AVM::Encoding

namespace llvm::AVMCC {
enum CondCode : unsigned {
#define AVM_CONDITION(Name, ...) Name,
#include "llvm/BinaryFormat/AVMConditions.def"
};

struct ConditionEncoding {
  CondCode Code;
  CondCode Inverse;
  uint8_t Branch8;
  uint8_t Branch16;
  uint8_t CSetBase;
  uint8_t CMovPage;
  uint8_t CMovBase;
};

inline constexpr ConditionEncoding Encodings[] = {
#define AVM_CONDITION(Name, Inverse, Short, Long, Set, Page, Move)             \
  {Name, Inverse, Short, Long, Set, Page, Move},
#include "llvm/BinaryFormat/AVMConditions.def"
};
inline constexpr unsigned NumConditions = std::size(Encodings);

constexpr CondCode inverse(unsigned CC) { return Encodings[CC].Inverse; }

constexpr const ConditionEncoding *decodeBranch8(uint8_t Byte) {
  for (const auto &Entry : Encodings)
    if (Entry.Branch8 == Byte)
      return &Entry;
  return nullptr;
}

constexpr const ConditionEncoding *decodeBranch16(uint8_t Byte) {
  for (const auto &Entry : Encodings)
    if (Entry.Branch16 == Byte)
      return &Entry;
  return nullptr;
}

// Preserve complementary pairs in MIR and verify that both branch encodings
// round-trip to their unique condition.
static_assert([] {
  for (unsigned I = 0; I != NumConditions; ++I) {
    const auto &Entry = Encodings[I];
    if (Entry.Code != I || Entry.Inverse != (I ^ 1) ||
        decodeBranch8(Entry.Branch8) != &Entry ||
        decodeBranch16(Entry.Branch16) != &Entry)
      return false;
  }
  return true;
}());
} // namespace llvm::AVMCC

#endif // LLVM_BINARYFORMAT_AVMENCODING_H
