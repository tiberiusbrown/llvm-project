//===- AVM.cpp ------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "InputFiles.h"
#include "InputSection.h"
#include "OutputSections.h"
#include "SymbolTable.h"
#include "Symbols.h"
#include "Target.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Alignment.h"
#include "llvm/Support/Endian.h"
#include <optional>

using namespace llvm;
using namespace llvm::ELF;
using namespace llvm::object;
using namespace llvm::support::endian;
using namespace lld;
using namespace lld::elf;

namespace {
enum AVMRelaxKind : uint8_t {
  AVMRelaxNone,
  AVMRelaxJmp,
  AVMRelaxCall,
  AVMRelaxCond,
  AVMRelaxData,
  AVMRelaxAlign,
};

struct AVMEdit {
  uint64_t offset;
  uint64_t originalSize;
  uint64_t newOffset;
  uint64_t newSize;
  unsigned targetIndex;
  AVMRelaxKind kind;
  uint8_t nextSize = 0;
  uint8_t previousSize = 0;
  uint8_t widenedForms = 0;
  uint8_t minimumSize = 0;
  uint32_t alignment = 1;
  uint32_t maxPadding = 0;
  uint32_t fill = 0;
  uint8_t fillSize = 1;

  uint64_t end() const { return offset + originalSize; }
  uint64_t newEnd() const { return newOffset + newSize; }

  uint64_t paddingAt(uint64_t adjustedOffset) const {
    const uint64_t padding = offsetToAlignment(adjustedOffset, Align(alignment));
    return padding <= maxPadding ? padding : 0;
  }
};

struct AVMSymbolAnchor {
  Defined *sym;
  uint64_t offset;
  uint64_t size;
};

struct AVMRelaxation {
  uint64_t originalSize;
  SmallVector<AVMEdit, 0> edits;
  SmallVector<unsigned, 0> alignIndices;
  SmallVector<AVMSymbolAnchor, 0> anchors;

  uint64_t translate(uint64_t offset, bool beforeInsertion = false) const;
  uint64_t predictOffset(uint64_t offset, unsigned editIndex,
                         uint64_t candidateSize) const;
};

// A run of consecutively laid-out input sections ends at a script command
// that can assign the location counter or at the next output section.
struct AVMInputLayout {
  struct Placement {
    unsigned run;
    unsigned index;
    unsigned pastAligned;
  };

  struct AlignedSection {
    uint64_t previousEnd;
    uint64_t address;
    uint32_t alignment;
  };

  DenseMap<const InputSection *, Placement> placements;
  SmallVector<AlignedSection, 0> aligned;

  explicit AVMInputLayout(Ctx &ctx);
  int64_t predictShift(const InputSection &source, const InputSection &target,
                       int64_t sourceSizeChange) const;
};

class AVMTarget final : public TargetInfo {
  mutable DenseMap<InputSection *, AVMRelaxation> relaxations;
  mutable DenseMap<const Defined *, uint64_t> originalSymbolOffsets;

  void initRelaxation() const;
  std::optional<uint64_t>
  getOriginalTargetOffset(const Defined &sym, int64_t addend,
                          const AVMRelaxation &state) const;
  int64_t translateAddend(const Symbol &sym, int64_t addend,
                          bool beforeInsertion) const;
  uint8_t chooseForm(const InputSection &sec, const AVMRelaxation &state,
                     unsigned index, const AVMInputLayout &layout) const;
  void avoidRepeatedWidening(const InputSection &sec, AVMRelaxation &state,
                             AVMEdit &edit) const;

public:
  explicit AVMTarget(Ctx &Ctx) : TargetInfo(Ctx) {
    defaultMaxPageSize = 0x100;
    defaultCommonPageSize = 0x100;
  }

  uint32_t calcEFlags() const override {
    assert(!ctx.objectFiles.empty());
    for (InputFile *file : ctx.objectFiles) {
      if (file->ekind != ELF32LEKind) {
        ErrAlways(ctx) << file << ": AVM objects must be ELF32 little-endian";
        continue;
      }
      uint32_t flags =
          cast<ObjFile<ELF32LE>>(file)->getObj().getHeader().e_flags;
      // V2 uses incompatible C++ member pointers and record arguments.
      if (flags != EF_AVM_ABI_V3)
        ErrAlways(ctx) << file << ": incompatible AVM ABI flags: 0x"
                       << utohexstr(flags);
    }
    return EF_AVM_ABI_V3;
  }

  unsigned getRelocSize(RelType type) const override {
    switch (type) {
    case R_AVM_NONE:
    case R_AVM_RELAX:
    case R_AVM_ALIGN:
    case R_AVM_ALIGN_FILL:
      return 0;
    case R_AVM_PROG_HI8:
    case R_AVM_PCREL8:
      return 1;
    case R_AVM_DATA16:
    case R_AVM_PAGED_SRAM:
    case R_AVM_PROG_LO16:
    case R_AVM_PCREL16:
      return 2;
    case R_AVM_PROG24:
    case R_AVM_FAR24:
    case R_AVM_DEBUG24:
      return 3;
    case R_AVM_32:
    case R_AVM_RELAX_DATA16:
      return 4;
    default:
      return 0;
    }
  }

  bool relaxOnce(int pass) const override;
  void finalizeRelax(int passes) const override;
  int64_t adjustRelocAddend(const Symbol &sym, int64_t addend) const override {
    return translateAddend(sym, addend, /*beforeInsertion=*/false);
  }
  void adjustDebugFrameRange(const Symbol &sym, int64_t originalBegin,
                             uint8_t *range) const override {
    if (originalBegin < 0)
      return;
    uint32_t originalLength = uint32_t(range[0]) |
                              uint32_t(range[1]) << 8 |
                              uint32_t(range[2]) << 16;
    if (originalLength == 0)
      return;
    int64_t finalBegin = adjustRelocAddend(sym, originalBegin);
    int64_t finalEnd = translateAddend(sym, originalBegin + originalLength,
                                      /*beforeInsertion=*/true);
    if (finalEnd < finalBegin || finalEnd - finalBegin > 0xffffff) {
      Err(ctx) << "invalid AVM .debug_frame range after relaxation";
      return;
    }
    uint32_t finalLength = static_cast<uint32_t>(finalEnd - finalBegin);
    range[0] = finalLength;
    range[1] = finalLength >> 8;
    range[2] = finalLength >> 16;
  }

  // Clang names each typeid target with a weak marker,
  // __avm_rtti_alias.<symbol> (see CodeGenModule::GetAddrOfAVMTypeInfoAlias).
  // A 16-bit data reference to a program-space object with a marker is the AS0
  // alias that typeid returns. The linker checks that object's window placement
  // after layout, so the reference needs no other check. Other program-space
  // references stay invalid.
  bool isTypeidAliasTarget(const Symbol &sym) const {
    Symbol *marker = ctx.symtab->find(
        (Twine("__avm_rtti_alias.") + sym.getName()).str());
    return marker && marker->isUndefined();
  }

  void checkAddressSpace(RelType type, const Symbol &sym) const {
    const Defined *defined = dyn_cast<Defined>(&sym);
    if (!defined || !defined->section)
      return;

    const bool isData = type == R_AVM_DATA16 || type == R_AVM_RELAX_DATA16 ||
                        type == R_AVM_PAGED_SRAM;
    uint64_t required = isData ? SHF_AVM_DATASPACE : SHF_AVM_PROGSPACE;
    uint64_t flags = defined->section->flags;
    if ((flags & (SHF_AVM_PROGSPACE | SHF_AVM_DATASPACE)) == 0 ||
        flags & required)
      return;
    if (isData && (flags & SHF_AVM_PROGSPACE) &&
        isTypeidAliasTarget(sym))
      return;
    Err(ctx) << "AVM relocation " << type << " against symbol '" << &sym
             << "' requires a " << (isData ? "data" : "program")
             << "-space symbol";
  }

  RelExpr getRelExpr(RelType Type, const Symbol &S,
                     const uint8_t *) const override {
    switch (Type) {
    case R_AVM_NONE:
      return R_NONE;
    case R_AVM_RELAX:
    case R_AVM_ALIGN:
    case R_AVM_ALIGN_FILL:
      // Keep marker relocations in InputSection::relocations so the
      // relaxation pass can validate and consume them.
      return R_RELAX_HINT;
    case R_AVM_DATA16:
    case R_AVM_RELAX_DATA16:
    case R_AVM_PAGED_SRAM:
    case R_AVM_PROG24:
    case R_AVM_PROG_LO16:
    case R_AVM_PROG_HI8:
    case R_AVM_FAR24:
      checkAddressSpace(Type, S);
      return R_ABS;
    case R_AVM_32:
    case R_AVM_DEBUG24:
      return R_ABS;
    case R_AVM_PCREL8:
    case R_AVM_PCREL16:
      checkAddressSpace(Type, S);
      return R_PC;
    default:
      Err(ctx) << "unknown AVM relocation (" << Type << ')';
      return R_NONE;
    }
  }

  void relocate(uint8_t *Loc, const Relocation &Rel,
                uint64_t Val) const override {
    switch (Rel.type) {
    case R_AVM_NONE:
    case R_AVM_RELAX:
    case R_AVM_ALIGN:
    case R_AVM_ALIGN_FILL:
      return;
    case R_AVM_RELAX_DATA16:
      Loc += 2;
      [[fallthrough]];
    case R_AVM_DATA16:
      checkUInt(ctx, Loc, Val, 16, Rel);
      write16le(Loc, Val);
      return;
    case R_AVM_PAGED_SRAM:
      if (!llvm::AVM::isPagedSRAMAddress(Val)) {
        Err(ctx) << getErrorLoc(ctx, Loc)
                 << "AVM paged SRAM address is outside 0x0100-0x04ff";
        return;
      }
      Loc[0] = (Loc[0] & 0xfc) | llvm::AVM::pagedSRAMPage(Val);
      Loc[1] = Val & 0xff;
      return;
    case R_AVM_PROG24:
    case R_AVM_DEBUG24:
      checkUInt(ctx, Loc, Val, 24, Rel);
      Loc[0] = Val;
      Loc[1] = Val >> 8;
      Loc[2] = Val >> 16;
      return;
    case R_AVM_PROG_LO16:
      checkUInt(ctx, Loc, Val, 24, Rel);
      write16le(Loc, Val & 0xffff);
      return;
    case R_AVM_PROG_HI8:
      checkUInt(ctx, Loc, Val, 24, Rel);
      Loc[0] = Val >> 16;
      return;
    case R_AVM_FAR24:
      checkUInt(ctx, Loc, Val, 24, Rel);
      Loc[0] = Val;
      Loc[1] = Val >> 8;
      Loc[2] = Val >> 16;
      return;
    case R_AVM_32:
      checkUInt(ctx, Loc, Val, 32, Rel);
      write32le(Loc, Val);
      return;
    case R_AVM_PCREL8:
      // R_PC is based on the relocated operand at P + 1. AVM defines P as
      // the primary opcode address and the next PC as P + 2.
      Val -= 1;
      checkInt(ctx, Loc, Val, 8, Rel);
      Loc[0] = Val;
      return;
    case R_AVM_PCREL16:
      // The rel16 operand is also at P + 1, while its next PC is P + 3.
      Val -= 2;
      checkInt(ctx, Loc, Val, 16, Rel);
      write16le(Loc, Val);
      return;
    default:
      llvm_unreachable("unknown AVM relocation");
    }
  }
};

static bool isRelaxCandidate(const Relocation &rel) {
  return rel.type == R_AVM_RELAX || rel.type == R_AVM_RELAX_DATA16;
}

static AVMRelaxKind getRelaxKind(ArrayRef<uint8_t> content,
                                 const Relocation &rel,
                                 uint64_t &size) {
  const uint64_t offset = rel.offset;
  if (offset >= content.size())
    return AVMRelaxNone;
  if (rel.type == R_AVM_RELAX_DATA16) {
    size = 4;
    if (content[offset] == 0xf0 && offset + 1 < content.size() &&
        content[offset + 1] >= 0x40 && content[offset + 1] <= 0x5f)
      return AVMRelaxData;
    return AVMRelaxNone;
  }
  switch (content[offset]) {
  case 0xe2:
    size = 4;
    return AVMRelaxJmp;
  case 0xe3:
    size = 4;
    return AVMRelaxCall;
  case 0xd0:
  case 0xd1:
  case 0xd2:
  case 0xd3:
  case 0xd8:
  case 0xd9:
    size = 6;
    return AVMRelaxCond;
  default:
    return AVMRelaxNone;
  }
}

static uint8_t directCondition(uint8_t inverse) {
  switch (inverse) {
  case 0xd1:
    return 0xd0; // brne -> breq8
  case 0xd0:
    return 0xd1; // breq -> brne8
  case 0xd8:
    return 0xd2; // bruge -> brult8
  case 0xd2:
    return 0xd8; // brult -> bruge8
  case 0xd9:
    return 0xd3; // brsge -> brslt8
  case 0xd3:
    return 0xd9; // brslt -> brsge8
  default:
    llvm_unreachable("invalid AVM inverse branch");
  }
}

static uint8_t directCondition16(uint8_t inverse) {
  switch (directCondition(inverse)) {
  case 0xd0: return 0xda;
  case 0xd1: return 0xdb;
  case 0xd2: return 0xdc;
  case 0xd8: return 0xdd;
  case 0xd3: return 0xde;
  case 0xd9: return 0xdf;
  default:
    llvm_unreachable("invalid AVM direct branch");
  }
}

uint64_t AVMRelaxation::translate(uint64_t offset, bool beforeInsertion) const {
  // An end-of-symbol anchor at a zero-length alignment stays before inserted
  // padding. An instruction, relocation, or label at that offset follows it.
  if (beforeInsertion) {
    auto it = llvm::lower_bound(edits, offset, [](const AVMEdit &edit, uint64_t p) {
      return edit.offset < p;
    });
    if (it != edits.end() && it->offset == offset && it->originalSize == 0)
      return it->newOffset;
  }
  auto it = llvm::upper_bound(edits, offset, [](uint64_t p, const AVMEdit &edit) {
    return p < edit.offset;
  });
  if (it == edits.begin())
    return offset;

  const AVMEdit &edit = *std::prev(it);
  if (offset < edit.end())
    return edit.newOffset + std::min(offset - edit.offset, edit.newSize);
  return edit.newEnd() + offset - edit.end();
}

uint64_t AVMRelaxation::predictOffset(uint64_t offset, unsigned editIndex,
                                      uint64_t candidateSize) const {
  const AVMEdit &site = edits[editIndex];
  if (offset < site.offset || candidateSize == site.newSize)
    return translate(offset);
  if (offset < site.end())
    return site.newOffset + std::min(offset - site.offset, candidateSize);

  // A change in size shifts later offsets unless alignment absorbs some or
  // all of it. Only alignments between the branch and its target can affect
  // the difference.
  int64_t shift = static_cast<int64_t>(candidateSize) - site.newSize;
  for (auto it = llvm::upper_bound(alignIndices, editIndex);
       shift && it != alignIndices.end(); ++it) {
    const AVMEdit &align = edits[*it];
    if (align.offset > offset)
      break;
    const uint64_t start = align.newOffset + shift;
    const uint64_t padding = align.paddingAt(start);
    if (offset < align.end())
      return start + std::min(offset - align.offset, padding);
    shift += static_cast<int64_t>(padding) - align.newSize;
  }
  return translate(offset) + shift;
}

AVMInputLayout::AVMInputLayout(Ctx &ctx) {
  unsigned run = 0;
  unsigned index = 0;
  for (OutputSection *osec : ctx.outputSections) {
    ++run;
    uint64_t previousEnd = 0;
    for (SectionCommand *cmd : osec->commands) {
      auto *isd = dyn_cast<InputSectionDescription>(cmd);
      if (!isd) {
        ++run;
        previousEnd = 0;
        continue;
      }
      for (InputSection *sec : isd->sections) {
        if (isa<PotentialSpillSection>(sec))
          continue;
        const uint64_t address = sec->getVA();
        if (previousEnd && sec->addralign > 1)
          aligned.push_back({previousEnd, address, sec->addralign});
        placements.try_emplace(
            sec, Placement{run, index++, unsigned(aligned.size())});
        previousEnd = address + sec->getSize();
      }
    }
  }
}

int64_t AVMInputLayout::predictShift(const InputSection &source,
                                     const InputSection &target,
                                     int64_t sourceSizeChange) const {
  if (!sourceSizeChange)
    return 0;
  auto src = placements.find(&source);
  auto dst = placements.find(&target);
  if (src == placements.end() || dst == placements.end())
    return 0;
  const auto [srcRun, srcIndex, srcAligned] = src->second;
  const auto [dstRun, dstIndex, dstAligned] = dst->second;
  if (srcRun != dstRun || srcIndex >= dstIndex)
    return 0;

  int64_t shift = sourceSizeChange;
  for (unsigned i = srcAligned; shift && i != dstAligned; ++i) {
    const auto &[previousEnd, address, alignment] = aligned[i];
    const uint64_t newAddress = alignToPowerOf2(previousEnd + shift, alignment);
    shift = static_cast<int64_t>(newAddress) - address;
  }
  return shift;
}

static std::optional<AVMRelaxation> collectAVMEdits(Ctx &ctx,
                                                    InputSection &sec) {
  ArrayRef<Relocation> relocs = sec.relocs();
  if (!llvm::any_of(relocs, isRelaxCandidate))
    return std::nullopt;

  // The scanner omits references to undefined symbols after reporting them.
  // A missing R_AVM_FAR24 in that case is already diagnosed.
  if (llvm::any_of(ctx.undefErrs, [&](const UndefinedDiag &undef) {
        return !undef.isWarning && llvm::any_of(undef.locs, [&](const auto &loc) {
                 return loc.sec == &sec;
               });
      }))
    return std::nullopt;

  ArrayRef<uint8_t> content = sec.content();
  AVMRelaxation state;
  state.originalSize = content.size();
  DenseMap<Symbol *, const Relocation *> fills;
  bool valid = true;
  for (const Relocation &r : relocs) {
    if (r.type == R_AVM_ALIGN_FILL && !fills.try_emplace(r.sym, &r).second) {
      Err(ctx) << sec.getLocation(r.offset)
               << ": duplicate R_AVM_ALIGN_FILL relocation";
      valid = false;
    }
  }

  for (auto [i, marker] : llvm::enumerate(relocs)) {
    const auto offset = marker.offset;
    if (marker.type == R_AVM_ALIGN) {
      const Defined *end = dyn_cast<Defined>(marker.sym);
      // Symbol zero is used for an input section entry. It records a
      // zero-length alignment boundary if a partial link merges the section.
      const bool sectionEntry = marker.sym->getName().empty();
      if (offset > content.size() ||
          (!sectionEntry && (!end || end->section != &sec || !end->isLocal() ||
                             end->isSection() || end->value < offset ||
                             end->value > content.size()))) {
        Err(ctx) << sec.getLocation(offset)
                 << ": invalid R_AVM_ALIGN padding end symbol";
        valid = false;
        continue;
      }
      const uint64_t size = sectionEntry ? 0 : end->value - offset;
      AVMEdit edit{offset, size, offset, size, unsigned(i), AVMRelaxAlign};
      const uint32_t encoding = marker.addend;
      edit.alignment = 1u << (encoding & 31);
      edit.fillSize = 1u << ((encoding >> 5) & 3);
      edit.maxPadding = encoding >> 7;
      auto fill = fills.find(marker.sym);
      if (fill != fills.end()) {
        if (sectionEntry || fill->second->offset != offset) {
          Err(ctx) << sec.getLocation(offset)
                   << ": R_AVM_ALIGN_FILL is at the wrong padding offset";
          valid = false;
        }
        edit.fill = fill->second->addend;
        fills.erase(fill);
      }
      if (edit.alignment < 2 || edit.fillSize > 4 ||
          edit.paddingAt(offset) != size) {
        Err(ctx) << sec.getLocation(offset) << ": invalid R_AVM_ALIGN padding";
        valid = false;
      }
      state.edits.push_back(edit);
      continue;
    }

    if (!isRelaxCandidate(marker))
      continue;
    if (marker.type == R_AVM_RELAX &&
        (!marker.sym->getName().empty() || marker.addend != 0)) {
      Err(ctx) << sec.getLocation(offset)
               << ": R_AVM_RELAX must use symbol zero and addend zero";
      valid = false;
      continue;
    }
    uint64_t size = 0;
    AVMRelaxKind kind = getRelaxKind(content, marker, size);
    if (kind == AVMRelaxNone) {
      Err(ctx) << sec.getLocation(offset) << ": " << marker.type
               << " is not attached to a supported AVM sequence";
      valid = false;
      continue;
    }
    if (offset + size > content.size()) {
      Err(ctx) << sec.getLocation(offset)
               << ": truncated AVM relaxation sequence";
      valid = false;
      continue;
    }
    AVMEdit edit{offset, size, offset, size, unsigned(i), kind};
    if (kind == AVMRelaxData) {
      state.edits.push_back(edit);
      continue;
    }

    const uint64_t farOffset = offset + (kind == AVMRelaxCond ? 3 : 1);
    if (kind == AVMRelaxCond &&
        (content[offset + 1] != 4 || content[offset + 2] != 0xe2)) {
      Err(ctx) << sec.getLocation(offset)
               << ": malformed conditional AVM relaxation sequence";
      valid = false;
      continue;
    }
    unsigned farCount = 0;
    auto first = llvm::lower_bound(relocs, offset,
                                  [](const Relocation &r, uint64_t p) {
                                    return r.offset < p;
                                  });
    for (auto it = first; it != relocs.end() && it->offset < offset + size;
         ++it) {
      if (it->type != R_AVM_FAR24)
        continue;
      if (it->offset != farOffset) {
        Err(ctx) << sec.getLocation(it->offset)
                 << ": R_AVM_FAR24 is at the wrong AVM relaxation field";
        valid = false;
        continue;
      }
      ++farCount;
      edit.targetIndex = it - relocs.begin();
    }
    if (farCount != 1) {
      Err(ctx) << sec.getLocation(offset)
               << ": R_AVM_RELAX is not paired with exactly one R_AVM_FAR24";
      valid = false;
      continue;
    }
    state.edits.push_back(edit);
  }
  for (const auto &entry : fills) {
    Err(ctx) << sec.getLocation(entry.second->offset)
             << ": R_AVM_ALIGN_FILL is missing its R_AVM_ALIGN relocation";
    valid = false;
  }

  // Zero-length alignment directives precede the bytes at the same offset.
  // Keep their relative order when multiple directives use the same offset.
  llvm::stable_sort(state.edits, [](const AVMEdit &a, const AVMEdit &b) {
    return std::tie(a.offset, a.originalSize) <
           std::tie(b.offset, b.originalSize);
  });
  uint64_t previousEnd = 0;
  for (auto [i, edit] : llvm::enumerate(state.edits)) {
    if (edit.offset < previousEnd) {
      Err(ctx) << sec.getLocation(edit.offset)
               << ": overlapping AVM relaxation sequences";
      valid = false;
    }
    if (edit.kind == AVMRelaxAlign)
      state.alignIndices.push_back(i);
    previousEnd = std::max(previousEnd, edit.end());
  }
  if (!valid)
    return std::nullopt;
  return state;
}

void AVMTarget::initRelaxation() const {
  SmallVector<InputSection *, 0> storage;
  for (OutputSection *osec : ctx.outputSections)
    for (InputSection *sec : getInputSections(*osec, storage))
      if (auto state = collectAVMEdits(ctx, *sec))
        relaxations.try_emplace(sec, std::move(*state));
  if (relaxations.empty())
    return;

  for (InputFile *file : ctx.objectFiles) {
    for (Symbol *sym : file->getSymbols()) {
      auto *d = dyn_cast<Defined>(sym);
      if (!d || d->file != file || d->scriptDefined || d->isSection())
        continue;
      auto it = relaxations.find(dyn_cast_or_null<InputSection>(d->section));
      if (it != relaxations.end() &&
          originalSymbolOffsets.try_emplace(d, d->value).second)
        it->second.anchors.push_back({d, d->value, d->size});
    }
  }
}

std::optional<uint64_t> AVMTarget::getOriginalTargetOffset(
    const Defined &sym, int64_t addend, const AVMRelaxation &state) const {
  uint64_t original = sym.value;
  if (!sym.isSection()) {
    auto it = originalSymbolOffsets.find(&sym);
    if (it == originalSymbolOffsets.end())
      return std::nullopt;
    original = it->second;
  }
  // An addend outside the section can be an arithmetic bias relative to the
  // symbol. Only addresses in the original section have an offset mapping.
  const uint64_t offset = original + addend;
  if (offset > state.originalSize)
    return std::nullopt;
  return offset;
}

int64_t AVMTarget::translateAddend(const Symbol &sym, int64_t addend,
                                  bool beforeInsertion) const {
  const auto *d = dyn_cast<Defined>(&sym);
  if (!d || (!addend && !d->isSection()))
    return addend;
  auto it = relaxations.find(dyn_cast_or_null<InputSection>(d->section));
  if (it == relaxations.end())
    return addend;
  if (auto offset = getOriginalTargetOffset(*d, addend, it->second))
    return static_cast<int64_t>(it->second.translate(*offset, beforeInsertion)) -
           static_cast<int64_t>(d->value);
  return addend;
}

uint8_t AVMTarget::chooseForm(const InputSection &sec,
                              const AVMRelaxation &state, unsigned index,
                              const AVMInputLayout &layout) const {
  const AVMEdit &edit = state.edits[index];
  const Relocation &target = sec.relocs()[edit.targetIndex];
  const uint64_t address = sec.getVA() + edit.newOffset;
  const auto *d = dyn_cast<Defined>(target.sym);
  auto *targetSec = d ? dyn_cast_or_null<InputSection>(d->section) : nullptr;
  auto stateIt = relaxations.find(targetSec);
  std::optional<uint64_t> targetOffset;
  if (stateIt != relaxations.end())
    targetOffset = getOriginalTargetOffset(*d, target.addend, stateIt->second);
  const uint64_t targetVA =
      targetOffset ? targetSec->getVA(stateIt->second.translate(*targetOffset))
                   : target.sym->getVA(ctx, target.addend);
  if (edit.kind == AVMRelaxData)
    return edit.minimumSize <= 3 && llvm::AVM::isPagedSRAMAddress(targetVA) ? 3
                                                                        : 4;

  auto displacement = [&](uint64_t size) {
    uint64_t dest = targetVA;
    if (targetSec == &sec && targetOffset) {
      dest = sec.getVA(state.predictOffset(*targetOffset, index, size));
    } else if (targetSec && targetSec != &sec && size != edit.newSize) {
      const uint64_t end = state.predictOffset(state.originalSize, index, size);
      dest += layout.predictShift(sec, *targetSec,
                                  static_cast<int64_t>(end) -
                                      static_cast<int64_t>(sec.getSize()));
    }
    return static_cast<int64_t>(dest) - static_cast<int64_t>(address + size);
  };
  if (edit.minimumSize <= 2 && isInt<8>(displacement(2)))
    return 2;
  if (edit.minimumSize <= 3 && isInt<16>(displacement(3)))
    return 3;
  return edit.originalSize;
}

void AVMTarget::avoidRepeatedWidening(const InputSection &sec,
                                     AVMRelaxation &state, AVMEdit &edit) const {
  if (edit.nextSize <= edit.newSize || edit.newSize < edit.minimumSize)
    return;
  const uint8_t form = 1u << edit.newSize;
  const bool repeated = edit.widenedForms & form;
  edit.widenedForms |= form;
  if (!repeated)
    return;

  // Changes in padding can make one branch's contraction repeatedly force
  // another branch to grow. When restoring a contraction from the previous
  // layout makes the displacement fit again, retain the larger form at that
  // site so the affected branch can stay short.
  const Relocation &r = sec.relocs()[edit.targetIndex];
  const Defined *target = dyn_cast<Defined>(r.sym);
  if (edit.kind != AVMRelaxData && target && target->section == &sec) {
    if (auto offset = getOriginalTargetOffset(*target, r.addend, state)) {
      for (auto [i, other] : llvm::enumerate(state.edits)) {
        if (other.kind == AVMRelaxAlign || other.previousSize <= other.newSize ||
            other.previousSize <= other.minimumSize)
          continue;
        const uint64_t from =
            state.predictOffset(edit.offset, i, other.previousSize) + edit.newSize;
        const uint64_t to = state.predictOffset(*offset, i, other.previousSize);
        const int64_t disp = static_cast<int64_t>(to) - static_cast<int64_t>(from);
        if (isIntN(edit.newSize == 2 ? 8 : 16, disp)) {
          other.minimumSize = other.previousSize;
          other.nextSize = std::max(other.nextSize, other.minimumSize);
          return;
        }
      }
    }
  }

  // No single contraction in this section explains the invalidation. Exclude
  // the repeatedly invalid form from future passes while still testing any
  // intermediate encoding.
  edit.minimumSize = edit.newSize + 1;
}

bool AVMTarget::relaxOnce(int pass) const {
  // --emit-relocs copies input relocations, so leave the original layout in
  // place. Relocatable links likewise keep the original sequences and padding.
  if (!ctx.arg.relax || ctx.arg.emitRelocs)
    return false;
  if (pass == 0)
    initRelaxation();
  if (relaxations.empty())
    return false;

  const AVMInputLayout layout(ctx);
  for (auto &[sec, state] : relaxations)
    for (auto [i, edit] : llvm::enumerate(state.edits))
      if (edit.kind != AVMRelaxAlign)
        edit.nextSize = chooseForm(*sec, state, i, layout);

  bool changed = false;
  for (auto &[sec, state] : relaxations) {
    for (AVMEdit &edit : state.edits)
      if (edit.kind != AVMRelaxAlign)
        avoidRepeatedWidening(*sec, state, edit);
    uint64_t removed = 0;
    for (AVMEdit &edit : state.edits) {
      const uint64_t newOffset = edit.offset - removed;
      const uint64_t newSize = edit.kind == AVMRelaxAlign
                                   ? edit.paddingAt(newOffset)
                                   : edit.nextSize;
      changed |= edit.newOffset != newOffset || edit.newSize != newSize;
      if (edit.kind != AVMRelaxAlign)
        edit.previousSize = edit.newSize;
      edit.newOffset = newOffset;
      edit.newSize = newSize;
      removed += edit.originalSize - newSize;
    }
    sec->bytesDropped = removed;
    for (const AVMSymbolAnchor &anchor : state.anchors) {
      anchor.sym->value = state.translate(anchor.offset);
      if (anchor.size)
        anchor.sym->size = state.translate(anchor.offset + anchor.size,
                                           /*beforeInsertion=*/true) -
                           anchor.sym->value;
    }
  }
  return changed;
}

static void rewriteInstruction(uint8_t *out, const uint8_t *in,
                               const AVMEdit &edit) {
  if (edit.newSize == edit.originalSize) {
    memcpy(out, in, edit.originalSize);
    return;
  }
  std::fill_n(out, edit.newSize, 0);
  switch (edit.kind) {
  case AVMRelaxData: {
    const uint8_t secondary = in[1];
    out[0] = 0xf0;
    out[1] = llvm::AVM::pagedSRAMSecondary((secondary - 0x40) >> 3,
                                           secondary & 7, 0x0100);
    break;
  }
  case AVMRelaxJmp:
    out[0] = edit.newSize == 2 ? 0xd4 : 0xe0;
    break;
  case AVMRelaxCall:
    out[0] = edit.newSize == 2 ? 0xd5 : 0xe1;
    break;
  case AVMRelaxCond:
    out[0] = edit.newSize == 2 ? directCondition(in[0])
                              : directCondition16(in[0]);
    break;
  default:
    llvm_unreachable("invalid AVM relaxation kind");
  }
}

void AVMTarget::finalizeRelax(int) const {
  for (auto &[sec, state] : relaxations) {
    const ArrayRef<uint8_t> old = sec->content();
    const uint64_t newSize = sec->getSize();
    auto *out = ctx.bAlloc.Allocate<uint8_t>(newSize);
    uint64_t originalOffset = 0;
    uint64_t newOffset = 0;
    MutableArrayRef<Relocation> relocs = sec->relocs();
    for (Relocation &r : relocs)
      r.offset = state.translate(r.offset);
    for (const AVMEdit &edit : state.edits) {
      memcpy(out + newOffset, old.data() + originalOffset,
             edit.offset - originalOffset);
      uint8_t *p = out + edit.newOffset;
      if (edit.kind == AVMRelaxAlign) {
        if (edit.fill == 0) {
          memset(p, 0, edit.newSize);
        } else {
          for (uint64_t i = 0; i != edit.newSize; ++i)
            p[i] = edit.fill >> (8 * (i % edit.fillSize));
        }
      } else {
        rewriteInstruction(p, old.data() + edit.offset, edit);
        Relocation &r = relocs[edit.targetIndex];
        if (edit.kind == AVMRelaxData) {
          if (edit.newSize == 3) {
            r.type = R_AVM_PAGED_SRAM;
            r.offset = edit.newOffset + 1;
          }
        } else if (edit.newSize != edit.originalSize) {
          r.type = edit.newSize == 2 ? R_AVM_PCREL8 : R_AVM_PCREL16;
          r.expr = R_PC;
          r.offset = edit.newOffset + 1;
        }
      }
      originalOffset = edit.end();
      newOffset = edit.newEnd();
    }
    memcpy(out + newOffset, old.data() + originalOffset,
           old.size() - originalOffset);
    sec->content_ = out;
    sec->size = newSize;
    sec->bytesDropped = 0;
  }

  // Use the target section's stabilized map, even when the relocation is in
  // a different input section. Non-allocated sections are relocated directly
  // from the ELF records and use the same map in relocateNonAlloc.
  if (relaxations.empty())
    return;
  SmallVector<InputSection *, 0> storage;
  for (OutputSection *osec : ctx.outputSections)
    for (InputSection *sec : getInputSections(*osec, storage))
      if (sec->flags & SHF_ALLOC)
        for (Relocation &r : sec->relocs())
          if (r.expr != R_RELAX_HINT)
            r.addend = adjustRelocAddend(*r.sym, r.addend);
}
} // namespace

void elf::setAVMTargetInfo(Ctx &Ctx) { Ctx.target.reset(new AVMTarget(Ctx)); }
