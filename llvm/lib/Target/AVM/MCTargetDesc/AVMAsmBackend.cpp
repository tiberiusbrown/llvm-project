#include "AVMFixupKinds.h"
#include "AVMMCExpr.h"
#include "AVMMCTargetDesc.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/MC/MCAsmBackend.h"
#include "llvm/MC/MCAssembler.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCELFObjectWriter.h"
#include "llvm/MC/MCObjectWriter.h"
#include "llvm/MC/MCSectionELF.h"
#include "llvm/MC/MCSymbol.h"
#include "llvm/MC/MCTargetOptions.h"
#include "llvm/MC/MCValue.h"
#include "llvm/Support/MathExtras.h"
#include <cassert>
#include <memory>

using namespace llvm;

namespace {

static unsigned getNarrowDataReloc(MCFixupKind Kind, const MCValue &Target) {
  if (Target.getSubSym())
    return ELF::R_AVM_NONE;
  auto Spec = Target.getSpecifier();
  if (Kind == FK_Data_1 && Spec == AVM::VK_AVM_HI8)
    return ELF::R_AVM_PROG_HI8;
  if (Kind == FK_Data_2 && Spec == AVM::VK_AVM_LO16)
    return ELF::R_AVM_PROG_LO16;
  if (Kind == FK_Data_2 && !Spec)
    return ELF::R_AVM_DATA16;
  return ELF::R_AVM_NONE;
}

// Bits 0-4 encode the alignment exponent, bits 5-6 the fill-width exponent,
// and bits 7-31 the maximum number of padding bytes.
static uint32_t encodeAlignment(Align Alignment, unsigned FillSize,
                                uint64_t MaxBytes) {
  return Log2(Alignment) | (Log2_32(FillSize) << 5) |
         (std::min(MaxBytes, uint64_t{0x1ffffff}) << 7);
}

class AVMELFObjectWriter final : public MCELFObjectTargetWriter {
public:
  explicit AVMELFObjectWriter(uint8_t OSABI)
      : MCELFObjectTargetWriter(false, OSABI, ELF::EM_AVM,
                                /*HasRelocationAddend=*/true) {}

  unsigned getRelocType(const MCFixup &Fixup, const MCValue &Target, bool) const override {
    if (Fixup.getKind() == FK_Data_1 || Fixup.getKind() == FK_Data_2)
      return getNarrowDataReloc(Fixup.getKind(), Target);
    if (Fixup.getKind() == FK_Data_3)
      return ELF::R_AVM_DEBUG24;
    if (Fixup.getKind() == FK_Data_4 ||
        Fixup.getKind() == FK_SecRel_4)
      return ELF::R_AVM_32;
    switch (Fixup.getKind()) {
    case AVM::fixup_avm_pcrel8:
      return ELF::R_AVM_PCREL8;
    case AVM::fixup_avm_pcrel16:
      return ELF::R_AVM_PCREL16;
    case AVM::fixup_avm_far24:
      return ELF::R_AVM_FAR24;
    case AVM::fixup_avm_data16:
      return ELF::R_AVM_DATA16;
    case AVM::fixup_avm_prog24:
      return ELF::R_AVM_PROG24;
    case AVM::fixup_avm_prog_lo16:
      return ELF::R_AVM_PROG_LO16;
    case AVM::fixup_avm_prog_hi8:
      return ELF::R_AVM_PROG_HI8;
    case AVM::fixup_avm_relax:
      return ELF::R_AVM_RELAX;
    case AVM::fixup_avm_relax_data16:
      return ELF::R_AVM_RELAX_DATA16;
    default:
      llvm_unreachable("unsupported AVM fixup kind");
    }
  }
};

class AVMAsmBackend final : public MCAsmBackend {
  uint8_t OSABI;

public:
  explicit AVMAsmBackend(uint8_t OSABI)
      : MCAsmBackend(endianness::little), OSABI(OSABI) {}

  std::unique_ptr<MCObjectTargetWriter>
  createObjectTargetWriter() const override {
    return createAVMELFObjectWriter(OSABI);
  }

  MCFixupKindInfo getFixupKindInfo(MCFixupKind Kind) const override {
    static const MCFixupKindInfo Infos[AVM::NumTargetFixupKinds] = {
        {"fixup_avm_pcrel8", 0, 8, 0},
        {"fixup_avm_pcrel16", 0, 16, 0},
        {"fixup_avm_far24", 0, 24, 0},
        {"fixup_avm_data16", 0, 16, 0},
        {"fixup_avm_prog24", 0, 24, 0},
        {"fixup_avm_prog_lo16", 0, 16, 0},
        {"fixup_avm_prog_hi8", 0, 8, 0},
        {"fixup_avm_relax", 0, 0, 0},
        {"fixup_avm_relax_data16", 16, 16, 0},
    };
    if (Kind < FirstTargetFixupKind)
      return MCAsmBackend::getFixupKindInfo(Kind);
    unsigned Index = Kind - FirstTargetFixupKind;
    assert(Index < AVM::NumTargetFixupKinds && "invalid AVM fixup kind");
    return Infos[Index];
  }

  void applyFixup(const MCFragment &F, const MCFixup &Fixup,
                  const MCValue &Target, uint8_t *Data, uint64_t Value,
                  bool IsResolved) override {
    auto Error = [&](const Twine &Message) {
      getContext().reportError(Fixup.getLoc(), Message);
    };
    const MCFixupKind Kind = Fixup.getKind();
    // Logical program addresses are assigned after MC writes its input object.
    if (IsResolved && Kind == AVM::fixup_avm_far24)
      IsResolved = false;
    // Link-time relaxation can remove bytes between a symbolic branch and
    // its target, even if MC already knows the distance within this section.
    if (IsResolved && (Fixup.getKind() == AVM::fixup_avm_pcrel8 ||
                       Fixup.getKind() == AVM::fixup_avm_pcrel16 ||
                       Fixup.getKind() == AVM::fixup_avm_data16 ||
                       Fixup.getKind() == AVM::fixup_avm_relax_data16 ||
                       Fixup.getKind() == AVM::fixup_avm_prog24 ||
                       Fixup.getKind() == AVM::fixup_avm_prog_lo16 ||
                       Fixup.getKind() == AVM::fixup_avm_prog_hi8 ||
                       Fixup.getKind() == FK_Data_1 || Fixup.getKind() == FK_Data_2 ||
                       Fixup.getKind() == FK_Data_3 || Fixup.getKind() == FK_Data_4 ||
                       Fixup.getKind() == FK_SecRel_4) && !Target.isAbsolute())
      IsResolved = false;
    if (IsResolved && Kind == AVM::fixup_avm_relax)
      IsResolved = false;
    if (!IsResolved) {
      if ((Kind == FK_Data_1 || Kind == FK_Data_2) &&
          getNarrowDataReloc(Kind, Target) == ELF::R_AVM_NONE) {
        Error("unsupported AVM symbolic data expression");
        return;
      }
      maybeAddReloc(F, Fixup, Target, Value, IsResolved);
      return;
    }

    switch (Kind) {
    case AVM::fixup_avm_pcrel8: {
      // MC's PC-relative value is based on the operand byte at P + 1;
      // AVM rel8 is defined from the two-byte instruction's next PC.
      int64_t Signed = static_cast<int64_t>(Value) - 1;
      if (!isInt<8>(Signed))
        Error("AVM relative displacement is out of signed 8-bit range");
      Data[0] = static_cast<uint8_t>(Signed);
      return;
    }
    case AVM::fixup_avm_pcrel16: {
      // MC's PC-relative value is based on the rel16 field at P + 1;
      // AVM rel16 is defined from this three-byte instruction's next PC.
      int64_t Signed = static_cast<int64_t>(Value) - 2;
      if (!isInt<16>(Signed))
        Error("AVM relative displacement is out of signed 16-bit range");
      Data[0] = static_cast<uint8_t>(Signed);
      Data[1] = static_cast<uint8_t>(Signed >> 8);
      return;
    }
    case AVM::fixup_avm_far24:
      if (!isUInt<24>(Value))
        Error("AVM far target is out of 24-bit range");
      Data[0] = static_cast<uint8_t>(Value);
      Data[1] = static_cast<uint8_t>(Value >> 8);
      Data[2] = static_cast<uint8_t>(Value >> 16);
      return;
    case AVM::fixup_avm_relax_data16:
      Data += 2;
      [[fallthrough]];
    case AVM::fixup_avm_data16:
      if (!isUInt<16>(Value))
        Error("AVM absolute data address is out of unsigned 16-bit range");
      Data[0] = static_cast<uint8_t>(Value);
      Data[1] = static_cast<uint8_t>(Value >> 8);
      return;
    case AVM::fixup_avm_prog24:
      if (!isUInt<24>(Value)) Error("AVM program address is out of 24-bit range");
      Data[0] = static_cast<uint8_t>(Value); Data[1] = static_cast<uint8_t>(Value >> 8);
      Data[2] = static_cast<uint8_t>(Value >> 16); return;
    case AVM::fixup_avm_prog_lo16:
      if (!isUInt<24>(Value)) Error("AVM program address is out of 24-bit range");
      Data[0] = static_cast<uint8_t>(Value); Data[1] = static_cast<uint8_t>(Value >> 8); return;
    case AVM::fixup_avm_prog_hi8:
      // The absolute %hi8 expression has already extracted the high byte.
      Data[0] = static_cast<uint8_t>(Value);
      return;
    case AVM::fixup_avm_relax:
      return;
    case FK_Data_1:
    case FK_Data_2: {
      const unsigned Bytes = Kind == FK_Data_1 ? 1 : 2;
      const unsigned Bits = 8 * Bytes;
      if (!isIntN(Bits, static_cast<int64_t>(Value)) && !isUIntN(Bits, Value)) {
        Error(Twine("value is out of range for an AVM ") + Twine(Bits) +
              "-bit data field");
        return;
      }
      for (unsigned I = 0; I != Bytes; ++I)
        Data[I] = static_cast<uint8_t>(Value >> (8 * I));
      return;
    }
    case FK_Data_4:
    case FK_SecRel_4:
      Data[0] = static_cast<uint8_t>(Value);
      Data[1] = static_cast<uint8_t>(Value >> 8);
      Data[2] = static_cast<uint8_t>(Value >> 16);
      Data[3] = static_cast<uint8_t>(Value >> 24);
      return;
    case FK_Data_3:
      if (!isUInt<24>(Value))
        Error("AVM DWARF address is out of 24-bit range");
      Data[0] = static_cast<uint8_t>(Value);
      Data[1] = static_cast<uint8_t>(Value >> 8);
      Data[2] = static_cast<uint8_t>(Value >> 16);
      return;
    default:
      llvm_unreachable("unknown AVM fixup");
    }
  }

  bool finishLayout() const override {
    for (MCSection &Section : *Asm) {
      const unsigned Flags = static_cast<MCSectionELF &>(Section).getFlags();
      if (!(Flags & ELF::SHF_ALLOC) || Section.isBssSection())
        continue;

      MCContext &Ctx = getContext();
      const Align SectionAlign = Section.getAlign();
      if ((Flags & ELF::SHF_EXECINSTR) && SectionAlign > Align(1) &&
          Asm->getSectionAddressSize(Section) != 0) {
        // A partial link can merge this entry with earlier relaxable code.
        // Symbol zero denotes an alignment with no original padding.
        const uint32_t Addend =
            encodeAlignment(SectionAlign, 1, SectionAlign.value() - 1);
        const auto *Expr = MCConstantExpr::create(Addend, Ctx);
        (*Section.begin()).insertRelocFixups({MCFixup::create(
            0, Expr, FirstLiteralRelocationKind + ELF::R_AVM_ALIGN)});
      }

      bool CanShrink = false;
      for (MCFragment &Fragment : Section) {
        auto IsRelaxable = [](const MCFixup &Fixup) {
          return Fixup.getKind() == AVM::fixup_avm_relax ||
                 Fixup.getKind() == AVM::fixup_avm_relax_data16;
        };
        CanShrink |= llvm::any_of(Fragment.getFixups(), IsRelaxable) ||
                     llvm::any_of(Fragment.getVarFixups(), IsRelaxable);
        if (!CanShrink)
          continue;

        Align Alignment;
        unsigned FillSize = 1;
        uint64_t MaxBytes;
        uint64_t Fill;
        switch (Fragment.getKind()) {
        case MCFragment::FT_Align:
          Alignment = Fragment.getAlignment();
          FillSize = Fragment.getAlignFillLen();
          MaxBytes = Fragment.getAlignMaxBytesToEmit();
          Fill = Fragment.getAlignFill();
          break;
        case MCFragment::FT_PrefAlign:
          Alignment = Fragment.getPrefAlignComputed();
          MaxBytes = Alignment.value() - 1;
          Fill = Fragment.getPrefAlignFill();
          break;
        default:
          continue;
        }
        if (Alignment == Align(1))
          continue;
        if (FillSize > 4) {
          Ctx.reportError(SMLoc(), "unsupported AVM alignment fill width");
          continue;
        }

        // Keep the assembler's padding. The end symbol gives LLD the exact
        // original length, including zero, after a relocatable link.
        MCSymbol *End = Ctx.createTempSymbol("avm_align", true);
        End->setFragment(&Fragment);
        End->setOffset(Fragment.getSize());
        Asm->registerSymbol(*End);
        const MCExpr *EndRef = MCSymbolRefExpr::create(End, Ctx);
        const uint32_t Addend = encodeAlignment(Alignment, FillSize, MaxBytes);
        const auto *AlignExpr = MCBinaryExpr::createAdd(
            EndRef, MCConstantExpr::create(Addend, Ctx), Ctx);
        SmallVector<MCFixup, 2> Fixups;
        Fixups.push_back(MCFixup::create(
            0, AlignExpr, FirstLiteralRelocationKind + ELF::R_AVM_ALIGN));

        Fill &= (uint64_t{1} << (8 * FillSize)) - 1;
        if (Fill != 0) {
          const auto *FillExpr = MCBinaryExpr::createAdd(
              EndRef, MCConstantExpr::create(Fill, Ctx), Ctx);
          Fixups.push_back(MCFixup::create(
              0, FillExpr, FirstLiteralRelocationKind + ELF::R_AVM_ALIGN_FILL));
        }
        Fragment.setVarFixups(Fixups);
      }
    }
    return false;
  }

  bool writeNopData(raw_ostream &OS, uint64_t Count,
                    const MCSubtargetInfo *) const override {
    // There is no retained NOP encoding before the opcode-map implementation.
    OS.write_zeros(Count);
    return true;
  }
};

} // namespace

std::unique_ptr<MCObjectTargetWriter>
llvm::createAVMELFObjectWriter(uint8_t OSABI) {
  return std::make_unique<AVMELFObjectWriter>(OSABI);
}

MCAsmBackend *llvm::createAVMAsmBackend(const Target &, const MCSubtargetInfo &,
                                        const MCRegisterInfo &,
                                        const MCTargetOptions &) {
  return new AVMAsmBackend(ELF::ELFOSABI_NONE);
}
