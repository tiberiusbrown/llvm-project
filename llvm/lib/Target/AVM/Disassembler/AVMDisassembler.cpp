//===- AVMDisassembler.cpp - AVM instruction decoder ----------------------===//

#include "MCTargetDesc/AVMConditionOpcodes.h"
#include "MCTargetDesc/AVMMCTargetDesc.h"
#include "TargetInfo/AVMTargetInfo.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCDisassembler/MCDisassembler.h"
#include "llvm/MC/MCDisassembler/MCSymbolizer.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/MC/TargetRegistry.h"
#include "llvm/Support/Compiler.h"
#include <optional>

using namespace llvm;

namespace {

namespace Encoding = AVM::Encoding;

struct ProgramLoadEncoding {
  unsigned Opcode;
  bool IsPair;
  bool IsPostIncrement;
};

std::optional<ProgramLoadEncoding> decodeProgramLoad(unsigned Secondary) {
  switch (Secondary) {
#define AVM_PROGRAM_LOAD(Opcode, Byte, IsPair, IsPostIncrement)                \
  case Byte:                                                                   \
    return ProgramLoadEncoding{AVM::Opcode, IsPair, IsPostIncrement};
#include "MCTargetDesc/AVMOpcodeEncodings.def"
  default:
    return std::nullopt;
  }
}

bool isKnownSystemService(unsigned Service) {
  switch (Service) {
#define AVM_SYS_DEF(ID, AsmName, PseudoKind, Pseudo, IntrinsicKind, Intrinsic, \
                    CostKind, Cost)                                            \
  case ID:                                                                     \
    return true;
#include "../AVMSystemCalls.inc"
  default:
    return false;
  }
}

class AVMSymbolizer final : public MCSymbolizer {
  SectionSymbolsTy *Symbols;

public:
  AVMSymbolizer(MCContext &Ctx, std::unique_ptr<MCRelocationInfo> &&RelInfo,
                void *DisInfo)
      : MCSymbolizer(Ctx, std::move(RelInfo)),
        Symbols(static_cast<SectionSymbolsTy *>(DisInfo)) {}

  bool tryAddingSymbolicOperand(MCInst &Inst, raw_ostream &, int64_t Value,
                                uint64_t, bool IsBranch, uint64_t, uint64_t,
                                uint64_t) override {
    if (!IsBranch || !Symbols || Value < 0)
      return false;

    const uint64_t Target = static_cast<uint64_t>(Value);
    auto It = llvm::partition_point(*Symbols, [=](const SymbolInfoTy &Symbol) {
      return Symbol.Addr <= Target;
    });
    while (It != Symbols->begin()) {
      --It;
      if (It->IsMappingSymbol)
        continue;
      // Keep unresolved targets numeric so MCInstrAnalysis can discover local
      // branch labels. A preceding function symbol plus an offset would hide
      // that target from llvm-objdump's label collection pass.
      if (It->Addr != Target)
        return false;
      auto *Symbol = Ctx.getOrCreateSymbol(It->Name);
      const MCExpr *Expr = MCSymbolRefExpr::create(Symbol, Ctx);
      Inst.addOperand(MCOperand::createExpr(Expr));
      return true;
    }
    return false;
  }

  void tryAddingPcLoadReferenceComment(raw_ostream &, int64_t,
                                       uint64_t) override {}
};

static MCSymbolizer *
createAVMSymbolizer(const Triple &, LLVMOpInfoCallback,
                    LLVMSymbolLookupCallback, void *DisInfo, MCContext *Ctx,
                    std::unique_ptr<MCRelocationInfo> &&RelInfo) {
  return new AVMSymbolizer(*Ctx, std::move(RelInfo), DisInfo);
}

class AVMDisassembler final : public MCDisassembler {
  void addDirectControlTarget(MCInst &MI, int64_t EncodedOperand,
                              uint64_t Address, uint64_t InstructionSize,
                              uint64_t OperandSize, bool IsRelative) const {
    int64_t Target = EncodedOperand;
    if (IsRelative) {
      if (!AVM::isProgramAddress(Address)) {
        MI.addOperand(MCOperand::createImm(EncodedOperand));
        return;
      }
      Target += static_cast<int64_t>(Address) + InstructionSize;
    }

    if (AVM::isProgramAddress(Target) &&
        tryAddingSymbolicOperand(MI, Target, Address, /*IsBranch=*/true,
                                 /*Offset=*/1, OperandSize, InstructionSize))
      return;

    MI.addOperand(MCOperand::createImm(EncodedOperand));
  }

  static MCRegister compactRegister(unsigned Index) {
    switch (Index) {
    case 0:
      return AVM::R4;
    case 1:
      return AVM::R5;
    case 2:
      return AVM::R6;
    default:
      return AVM::R7;
    }
  }

  static bool decodeCompactDiagonal(MCInst &MI, unsigned Family,
                                    MCRegister Reg) {
    switch (Family) {
#define AVM_COMPACT_DIAGONAL_UNARY(Opcode, Base)                               \
  case Base:                                                                   \
    MI.setOpcode(AVM::Opcode);                                                 \
    MI.addOperand(MCOperand::createReg(Reg));                                  \
    return true;
#define AVM_COMPACT_DIAGONAL_STACK(Opcode, BaseZero, BaseTwo, IsStore)         \
  case BaseZero:                                                               \
  case BaseTwo: {                                                              \
    MI.setOpcode(AVM::Opcode);                                                 \
    const MCOperand Register = MCOperand::createReg(Reg);                      \
    const MCOperand Offset = MCOperand::createImm(Family == BaseZero ? 0 : 2); \
    MI.addOperand(IsStore ? Offset : Register);                                \
    MI.addOperand(IsStore ? Register : Offset);                                \
    return true;                                                               \
  }
#include "MCTargetDesc/AVMOpcodeEncodings.def"
    default:
      return false;
    }
  }

  static MCRegister generalPointerRegister(unsigned Index) {
    switch (Index) {
    case 0:
      return AVM::R0;
    case 1:
      return AVM::R1;
    case 2:
      return AVM::R2;
    case 3:
      return AVM::R3;
    case 4:
      return AVM::R4;
    case 5:
      return AVM::R5;
    case 6:
      return AVM::R6;
    default:
      return AVM::R7;
    }
  }

  static MCRegister programPairRegister(unsigned Index) {
    switch (Index) {
    case 0:
      return AVM::R0R1;
    case 1:
      return AVM::R2R3;
    case 2:
      return AVM::R4R5;
    default:
      return AVM::R6R7;
    }
  }

  static bool decodeFullUnary(MCInst &MI, uint8_t Prefix, uint8_t Secondary) {
    switch ((unsigned(Prefix) << 8) | (Secondary & 0xf8)) {
#define AVM_FULL_UNARY(Opcode, Page, Base)                                     \
  case (Page << 8) | Base:                                                     \
    MI.setOpcode(AVM::Opcode);                                                 \
    break;
#include "MCTargetDesc/AVMOpcodeEncodings.def"
    default:
      return false;
    }
    MI.addOperand(MCOperand::createReg(generalPointerRegister(Secondary & 7)));
    return true;
  }

  static bool decodeQPair12(unsigned Encoded, unsigned &D, unsigned &S) {
    if (Encoded >= 12)
      return false;
    if (Encoded < 8) {
      D = Encoded / 4;
      S = Encoded & 3;
    } else {
      D = 2 + (Encoded - 8) / 2;
      S = (Encoded - 8) & 1;
    }
    return true;
  }

  static bool decodePair48(unsigned Secondary, unsigned &Left,
                           unsigned &Right) {
    if (Secondary > 0x2f)
      return false;
    Left = Secondary < 0x20 ? Secondary / 8 : 4 + (Secondary - 0x20) / 4;
    Right = Secondary < 0x20 ? Secondary & 7 : (Secondary - 0x20) & 3;
    return true;
  }

  static std::optional<MCRegister> scalarRegisterFromPSPEC(unsigned Code) {
    switch (Code) {
    case 0x0:
      return AVM::R0;
    case 0x2:
      return AVM::R1;
    case 0x4:
      return AVM::R2;
    case 0x6:
      return AVM::R3;
    case 0x8:
      return AVM::R4;
    case 0xa:
      return AVM::R5;
    case 0xc:
      return AVM::R6;
    case 0xe:
      return AVM::R7;
    default:
      return std::nullopt;
    }
  }

  static std::optional<MCRegister> pairRegisterFromPSPEC(unsigned Code) {
    switch (Code) {
    case 0x0:
      return AVM::R0R1;
    case 0x4:
      return AVM::R2R3;
    case 0x8:
      return AVM::R4R5;
    case 0xc:
      return AVM::R6R7;
    default:
      return std::nullopt;
    }
  }

public:
  AVMDisassembler(const MCSubtargetInfo &STI, MCContext &Ctx)
      : MCDisassembler(STI, Ctx) {}

  DecodeStatus getInstruction(MCInst &MI, uint64_t &Size,
                              ArrayRef<uint8_t> Bytes, uint64_t Address,
                              raw_ostream &CStream) const override {
    CommentStream = &CStream;
    if (Bytes.empty())
      return Fail;

    if (Bytes[0] == Encoding::DataPage) {
      if (Bytes.size() < 2)
        return Fail;
      const uint8_t Secondary = Bytes[1];
      if (const auto Load = decodeProgramLoad(Secondary)) {
        if (Bytes.size() < 3)
          return Fail;
        const uint8_t PSPEC = Bytes[2];
        const auto Destination = Load->IsPair
                                     ? pairRegisterFromPSPEC(PSPEC >> 4)
                                     : scalarRegisterFromPSPEC(PSPEC >> 4);
        const auto Address = pairRegisterFromPSPEC(PSPEC & 0xf);
        if (!Destination || !Address) {
          Size = 1;
          return Fail;
        }
        // A postincrement program load requires the destination and address
        // pair to use separate registers.
        if (Load->IsPostIncrement &&
            (Load->IsPair ? *Destination == *Address
                          : (PSPEC >> 6) == (PSPEC & 0xf) / 4)) {
          Size = 1;
          return Fail;
        }
        MI.setOpcode(Load->Opcode);
        MI.addOperand(MCOperand::createReg(*Destination));
        MI.addOperand(MCOperand::createReg(*Address));
        Size = 3;
        return Success;
      }
      if (Secondary >= 0x69 && Secondary <= 0x6b) {
        if (Bytes.size() < 3)
          return Fail;
        const uint8_t RRSPEC = Bytes[2];
        const auto High = pairRegisterFromPSPEC(RRSPEC >> 4);
        const auto Low = Secondary == 0x69
                             ? pairRegisterFromPSPEC(RRSPEC & 0xf)
                             : scalarRegisterFromPSPEC(RRSPEC & 0xf);
        if (!High || !Low) {
          Size = 1;
          return Fail;
        }
        if (Secondary == 0x69) {
          MI.setOpcode(AVM::CMP32);
          MI.addOperand(MCOperand::createReg(*High));
          MI.addOperand(MCOperand::createReg(*Low));
        } else if (Secondary == 0x6a) {
          MI.setOpcode(AVM::LD32);
          MI.addOperand(MCOperand::createReg(*High));
          MI.addOperand(MCOperand::createReg(*Low));
        } else {
          MI.setOpcode(AVM::ST32);
          MI.addOperand(MCOperand::createReg(*Low));
          MI.addOperand(MCOperand::createReg(*High));
        }
        Size = 3;
        return Success;
      }
      if (Secondary == 0x6c || Secondary == 0x6d) {
        if (Bytes.size() < 3)
          return Fail;
        const uint8_t Spec = Bytes[2];
        if ((Spec & 1) == 0) {
          Size = 1;
          return Fail;
        }
        const unsigned DataIndex = Spec >> 5;
        const unsigned AddressIndex = (Spec >> 1) & 7;
        const bool IsWord = Spec & 0x10;
        if (Secondary == 0x6c && DataIndex == AddressIndex) {
          Size = 1;
          return Fail;
        }
        if (Secondary == 0x6c) {
          if (IsWord)
            MI.setOpcode(AVM::GPLD16_POST);
          else
            MI.setOpcode(AVM::GPLD8U_POST);
        } else {
          if (IsWord)
            MI.setOpcode(AVM::GPST16_POST);
          else
            MI.setOpcode(AVM::GPST8_POST);
        }
        const MCRegister Data = generalPointerRegister(DataIndex);
        const MCRegister Address = generalPointerRegister(AddressIndex);
        if (Secondary == 0x6d)
          MI.addOperand(MCOperand::createReg(Address));
        MI.addOperand(MCOperand::createReg(Data));
        if (Secondary == 0x6c)
          MI.addOperand(MCOperand::createReg(Address));
        Size = 3;
        return Success;
      }
      if (Secondary == 0x6e || Secondary == 0x6f) {
        if (Bytes.size() < 3)
          return Fail;
        MI.setOpcode(Secondary == 0x6e ? AVM::ENTER : AVM::LEAVE);
        MI.addOperand(MCOperand::createImm(Bytes[2]));
        Size = 3;
        return Success;
      }
      if (Secondary >= 0x78 && Secondary <= 0x7f) {
        if (Bytes.size() < 3)
          return Fail;
        const bool IsStore = Secondary >= 0x7c;
        MI.setOpcode(IsStore ? AVM::STSP32 : AVM::LDSP32);
        const MCOperand Pair =
            MCOperand::createReg(programPairRegister(Secondary & 3));
        const MCOperand Offset = MCOperand::createImm(Bytes[2]);
        MI.addOperand(IsStore ? Offset : Pair);
        MI.addOperand(IsStore ? Pair : Offset);
        Size = 3;
        return Success;
      }
      const bool Paged = Secondary >= 0x80;
      if (Paged || Encoding::isAbsoluteData(Secondary)) {
        const unsigned Length =
            Paged ? Encoding::PagedDataSize : Encoding::AbsoluteDataSize;
        if (Bytes.size() < Length)
          return Fail;
        // Both encodings index these rows in the same order: byte load, byte
        // store, word load, word store.
        static constexpr struct {
          unsigned Opcode;
          unsigned PagedOpcode;
          bool IsStore;
        } Accesses[] = {
#define AVM_ABSOLUTE_DATA(Opcode, PagedOpcode, Base, IsStore)                  \
  {AVM::Opcode, AVM::PagedOpcode, IsStore},
#include "MCTargetDesc/AVMOpcodeEncodings.def"
        };
        const unsigned Kind = Paged ? (Secondary >> 5) & 3
                                    : Encoding::absoluteDataKind(Secondary);
        const auto &Access = Accesses[Kind];
        MI.setOpcode(Paged ? Access.PagedOpcode : Access.Opcode);
        const unsigned RegIndex = (Secondary >> (Paged ? 2 : 0)) & 7;
        const MCRegister Reg = static_cast<MCRegister>(AVM::R0 + RegIndex);
        const unsigned Page = Paged ? (Secondary & 3) + 1 : Bytes[3];
        const int64_t Address = Bytes[2] | (Page << 8);
        if (Access.IsStore) {
          MI.addOperand(MCOperand::createImm(Address));
          MI.addOperand(MCOperand::createReg(Reg));
        } else {
          MI.addOperand(MCOperand::createReg(Reg));
          MI.addOperand(MCOperand::createImm(Address));
        }
        Size = Length;
        return Success;
      }
      if (Secondary > 0x3f) {
        Size = 1;
        return Fail;
      }
      const bool IsLDI16 = Secondary >= 0x04 && Secondary <= 0x07;
      if (Bytes.size() < (IsLDI16 ? 4 : 3))
        return Fail;
      if (Secondary <= 0x03)
        MI.setOpcode(AVM::COLDLDI8);
      else if (Secondary <= 0x07)
        MI.setOpcode(AVM::COLDLDI16);
      else if (Secondary <= 0x0b)
        MI.setOpcode(AVM::COLDADDIS8);
      else if (Secondary <= 0x0f)
        MI.setOpcode(AVM::COLDCMPIS8);
      else if (Secondary <= 0x17)
        MI.setOpcode(AVM::LEASP);
      else if (Secondary <= 0x1f)
        MI.setOpcode(AVM::LDSP8U);
      else if (Secondary <= 0x27)
        MI.setOpcode(AVM::LDSP8S);
      else if (Secondary <= 0x2f)
        MI.setOpcode(AVM::STSP8);
      else if (Secondary <= 0x37)
        MI.setOpcode(AVM::LDSP16);
      else
        MI.setOpcode(AVM::STSP16);
      const unsigned RegIndex = Secondary & (Secondary < 0x10 ? 3 : 7);
      const MCRegister Reg = static_cast<MCRegister>(AVM::R0 + RegIndex);
      const int64_t Value =
          IsLDI16 ? Bytes[2] | (uint16_t(Bytes[3]) << 8)
                  : ((Secondary >= 0x08 && Secondary <= 0x0f && Bytes[2] & 0x80)
                         ? int64_t(Bytes[2]) - 256
                         : Bytes[2]);
      const bool IsStore =
          (Secondary >= 0x28 && Secondary <= 0x2f) || Secondary >= 0x38;
      if (IsStore)
        MI.addOperand(MCOperand::createImm(Value));
      MI.addOperand(MCOperand::createReg(Reg));
      if (!IsStore)
        MI.addOperand(MCOperand::createImm(Value));
      Size = IsLDI16 ? 4 : 3;
      return Success;
    }

    if (Bytes[0] == 0xf1) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      if (Secondary >= 0x30 && Secondary <= 0x6f) {
        MI.setOpcode(AVM::STSP8_COMPACT);
        MI.addOperand(MCOperand::createImm((Secondary - 0x30) / 4));
        MI.addOperand(MCOperand::createReg(
            static_cast<MCRegister>(AVM::R4 + ((Secondary - 0x30) & 3))));
        Size = 2;
        return Success;
      }
      if (decodeFullUnary(MI, Bytes[0], Secondary)) {
        Size = 2;
        return Success;
      }
      if (Secondary > 0x2f) {
        Size = 1;
        return Fail;
      }
      unsigned D, S;
      decodePair48(Secondary, D, S);
      MI.setOpcode(AVM::MOV_RR);
      MI.addOperand(MCOperand::createReg(static_cast<MCRegister>(AVM::R0 + D)));
      MI.addOperand(MCOperand::createReg(static_cast<MCRegister>(AVM::R0 + S)));
      Size = 2;
      return Success;
    }

    if (Bytes[0] == 0xf2) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      if (Secondary >= 0x60 && Secondary < 0x6c) {
        unsigned D, S;
        if (!decodeQPair12(Secondary - 0x60, D, S)) {
          Size = 1;
          return Fail;
        }
        MI.setOpcode(AVM::MOV32_F2);
        MI.addOperand(MCOperand::createReg(programPairRegister(D)));
        MI.addOperand(MCOperand::createReg(programPairRegister(S)));
        Size = 2;
        return Success;
      }
      if (Secondary > 0x5f) {
        Size = 1;
        return Fail;
      }
      const bool IsSub = Secondary >= 0x30;
      const unsigned Pair = IsSub ? Secondary - 0x30 : Secondary;
      unsigned D, S;
      decodePair48(Pair, D, S);
      MI.setOpcode(IsSub ? AVM::SUB_RR : AVM::ADD_RR);
      MI.addOperand(MCOperand::createReg(static_cast<MCRegister>(AVM::R0 + D)));
      MI.addOperand(MCOperand::createReg(static_cast<MCRegister>(AVM::R0 + S)));
      Size = 2;
      return Success;
    }

    if (Bytes[0] == 0xff) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      if (Secondary == 0x15) {
        if (Bytes.size() < 3 || !Bytes[2]) {
          Size = Bytes.size() < 3 ? 2 : 3;
          return Fail;
        }
        const unsigned Count = Bytes[2];
        Size = 3 + 4 * Count;
        if (Bytes.size() < Size) {
          Size = Bytes.size();
          return Fail;
        }
        MI.setOpcode(AVM::FPOLY);
        MI.addOperand(MCOperand::createImm(Count));
        for (unsigned I = 0; I < Count; ++I) {
          const unsigned Offset = 3 + 4 * I;
          uint32_t Bits = 0;
          for (unsigned J = 0; J < 4; ++J)
            Bits |= uint32_t(Bytes[Offset + J]) << (8 * J);
          MI.addOperand(MCOperand::createImm(Bits));
        }
        return Success;
      }
      Size = 2;
      if (Secondary >= 4 && Secondary < 12) {
        MI.setOpcode(Secondary < 8 ? AVM::FNEG : AVM::FABS);
        MI.addOperand(MCOperand::createReg(programPairRegister(Secondary & 3)));
        return Success;
      }
      switch (Secondary) {
#define AVM_FIXED_FLOAT(Opcode, Byte)                                          \
  case Byte:                                                                   \
    MI.setOpcode(AVM::Opcode);                                                 \
    return Success;
#include "MCTargetDesc/AVMOpcodeEncodings.def"
      default:
        return Fail;
      }
    }

    if (Bytes[0] == 0xf9) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      const unsigned First = Secondary >> 5;
      const unsigned Second = (Secondary >> 2) & 7;
      switch (Secondary & 3) {
      case 0:
        MI.setOpcode(AVM::AND_RR);
        break;
      case 1:
        MI.setOpcode(AVM::OR_RR);
        break;
      case 2:
        MI.setOpcode(AVM::XOR_RR);
        break;
      case 3:
        MI.setOpcode(First < Second ? AVM::TESTAND8 : AVM::TESTAND16);
        break;
      }
      MI.addOperand(MCOperand::createReg(generalPointerRegister(First)));
      MI.addOperand(MCOperand::createReg(generalPointerRegister(Second)));
      Size = 2;
      return Success;
    }

    if (Bytes[0] == 0xfa) {
      if (Bytes.size() < 2)
        return Fail;
      const uint8_t Secondary = Bytes[1];
      if (Secondary >= 0xf0) {
        Size = 1;
        return Fail;
      }
      if (Secondary < 0x10) {
        MI.setOpcode(AVM::SHL16V);
        MI.addOperand(MCOperand::createReg(compactRegister(Secondary >> 2)));
        MI.addOperand(MCOperand::createReg(compactRegister(Secondary & 3)));
      } else if (Secondary < 0x20) {
        MI.setOpcode(AVM::LSR16V);
        MI.addOperand(
            MCOperand::createReg(compactRegister((Secondary - 0x10) >> 2)));
        MI.addOperand(MCOperand::createReg(compactRegister(Secondary & 3)));
      } else if (Secondary < 0x30) {
        MI.setOpcode(AVM::ASR16V);
        MI.addOperand(
            MCOperand::createReg(compactRegister((Secondary - 0x20) >> 2)));
        MI.addOperand(MCOperand::createReg(compactRegister(Secondary & 3)));
      } else {
        const unsigned Base = Secondary < 0x70   ? 0x30
                              : Secondary < 0xb0 ? 0x70
                                                 : 0xb0;
        MI.setOpcode(Base == 0x30   ? AVM::LSL16I
                     : Base == 0x70 ? AVM::LSR16I
                                    : AVM::ASR16I);
        MI.addOperand(
            MCOperand::createReg(compactRegister((Secondary - Base) >> 4)));
        MI.addOperand(MCOperand::createImm(Secondary & 0xf));
      }
      Size = 2;
      return Success;
    }

    if (Bytes[0] == 0xf5) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      if (Secondary >= 0x30 && Secondary <= 0x3f) {
        MI.setOpcode(AVM::F5LD8U);
        MI.addOperand(MCOperand::createReg(
            static_cast<MCRegister>(AVM::R0 + (Secondary & 3))));
        MI.addOperand(
            MCOperand::createReg(compactRegister((Secondary - 0x30) / 4)));
        Size = 2;
        return Success;
      }
      if (Secondary >= 0x40 && Secondary <= 0x4f) {
        MI.setOpcode(AVM::F5LD16);
        MI.addOperand(MCOperand::createReg(
            static_cast<MCRegister>(AVM::R0 + (Secondary & 3))));
        MI.addOperand(
            MCOperand::createReg(compactRegister((Secondary - 0x40) / 4)));
        Size = 2;
        return Success;
      }
      if (Secondary >= 0x50 && Secondary <= 0x5f) {
        MI.setOpcode(AVM::F5ST16);
        MI.addOperand(
            MCOperand::createReg(compactRegister((Secondary - 0x50) / 4)));
        MI.addOperand(MCOperand::createReg(
            static_cast<MCRegister>(AVM::R0 + (Secondary & 3))));
        Size = 2;
        return Success;
      }
      if (Secondary > 0x2f) {
        Size = 1;
        return Fail;
      }
      unsigned L, R;
      decodePair48(Secondary, L, R);
      MI.setOpcode(AVM::CMP_RR);
      MI.addOperand(MCOperand::createReg(static_cast<MCRegister>(AVM::R0 + L)));
      MI.addOperand(MCOperand::createReg(static_cast<MCRegister>(AVM::R0 + R)));
      Size = 2;
      return Success;
    }

    if (Bytes[0] == 0xf6) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      if (decodeFullUnary(MI, Bytes[0], Secondary)) {
        Size = 2;
        return Success;
      }
      if (Secondary < 0x20) {
        MI.setOpcode(AVM::F6ST8_POST);
        MI.addOperand(MCOperand::createReg(compactRegister(Secondary / 8)));
        MI.addOperand(
            MCOperand::createReg(generalPointerRegister(Secondary & 7)));
      } else if (Secondary >= 0x30 && Secondary < 0x40) {
        MI.setOpcode(AVM::MUL8);
        MI.addOperand(
            MCOperand::createReg(compactRegister((Secondary & 0xf) / 4)));
        MI.addOperand(MCOperand::createReg(compactRegister(Secondary & 3)));
      } else {
        Size = 1;
        return Fail;
      }
      Size = 2;
      return Success;
    }

    if (Bytes[0] == 0xf7) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      if (Secondary >= 0x60 && Secondary < 0x70) {
        MI.setOpcode(AVM::ADD32);
        MI.addOperand(
            MCOperand::createReg(programPairRegister((Secondary - 0x60) / 4)));
        MI.addOperand(
            MCOperand::createReg(programPairRegister((Secondary - 0x60) & 3)));
        Size = 2;
        return Success;
      } else if (Secondary >= 0x70 && Secondary < 0x80) {
        MI.setOpcode(AVM::SUB32);
        MI.addOperand(
            MCOperand::createReg(programPairRegister((Secondary - 0x70) / 4)));
        MI.addOperand(
            MCOperand::createReg(programPairRegister((Secondary - 0x70) & 3)));
        Size = 2;
        return Success;
      } else if (Secondary >= 0x80 && Secondary < 0x84) {
        MI.setOpcode(AVM::LSR32_1);
        MI.addOperand(
            MCOperand::createReg(programPairRegister(Secondary - 0x80)));
        Size = 2;
        return Success;
      } else if (Secondary >= 0x84 && Secondary < 0x88) {
        MI.setOpcode(AVM::ASR32_1);
        MI.addOperand(
            MCOperand::createReg(programPairRegister(Secondary - 0x84)));
        Size = 2;
        return Success;
      } else if (Secondary >= 0x88 && Secondary < 0x90) {
        MI.setOpcode(AVM::BOOL);
        MI.addOperand(
            MCOperand::createReg(generalPointerRegister(Secondary - 0x88)));
        Size = 2;
        return Success;
      } else if (Secondary > 0x5f) {
        Size = 1;
        return Fail;
      } else {
        const unsigned PointerIndex = (Secondary & 0x1f) / 8;
        const unsigned DataIndex = Secondary & 7;
        if (Secondary < 0x20 || (Secondary >= 0x20 && Secondary < 0x40)) {
          if (DataIndex == 4 + PointerIndex) {
            Size = 1;
            return Fail;
          }
          MI.setOpcode(Secondary < 0x20 ? AVM::F7LD8U_POST : AVM::F7LD16_POST);
          MI.addOperand(MCOperand::createReg(
              static_cast<MCRegister>(AVM::R0 + DataIndex)));
          MI.addOperand(MCOperand::createReg(compactRegister(PointerIndex)));
        } else {
          MI.setOpcode(AVM::F7ST16_POST);
          MI.addOperand(MCOperand::createReg(compactRegister(PointerIndex)));
          MI.addOperand(MCOperand::createReg(
              static_cast<MCRegister>(AVM::R0 + DataIndex)));
        }
        Size = 2;
        return Success;
      }
    }

    if (Bytes[0] == Encoding::CSetPage) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      const auto Conditions = ArrayRef(AVMCC::Encodings);
      const auto It = llvm::find_if(Conditions, [Secondary](const auto &Entry) {
        return Entry.CSetBase == (Secondary & 0xf8);
      });
      if (It == Conditions.end()) {
        Size = 1;
        return Fail;
      }
      MI.setOpcode(AVM::Conditions[It->Code].CSet);
      MI.addOperand(
          MCOperand::createReg(generalPointerRegister(Secondary & 7)));
      Size = 2;
      return Success;
    }

    if (Bytes[0] >= AVMCC::Encodings[AVMCC::EQ].CMovPage &&
        Bytes[0] <= AVMCC::Encodings[AVMCC::SGE].CMovPage) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Prefix = Bytes[0];
      const uint8_t Secondary = Bytes[1];
      const auto Conditions = ArrayRef(AVMCC::Encodings);
      const auto It = llvm::find_if(Conditions, [=](const auto &Entry) {
        return Entry.CMovPage == Prefix && Entry.CMovBase == (Secondary & 0xc0);
      });
      if (It == Conditions.end()) {
        Size = 1;
        return Fail;
      }
      MI.setOpcode(AVM::Conditions[It->Code].CMov);
      MI.addOperand(
          MCOperand::createReg(generalPointerRegister((Secondary >> 3) & 7)));
      MI.addOperand(
          MCOperand::createReg(generalPointerRegister(Secondary & 7)));
      Size = 2;
      return Success;
    }

    if (Bytes[0] == 0xfe) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      if (Secondary >= 0x40) {
        Size = 1;
        return Fail;
      }
      const unsigned D = Secondary >> 3;
      const unsigned S = Secondary & 7;
      MI.setOpcode(AVM::MUL16);
      MI.addOperand(MCOperand::createReg(static_cast<MCRegister>(AVM::R0 + D)));
      MI.addOperand(MCOperand::createReg(static_cast<MCRegister>(AVM::R0 + S)));
      Size = 2;
      return Success;
    }

    if (Bytes[0] == 0xf3) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      if (Secondary > 0x7f) {
        Size = 1;
        return Fail;
      }
      if (Secondary < 0x10) {
        MI.setOpcode(AVM::F3ST8);
        MI.addOperand(MCOperand::createReg(compactRegister(Secondary / 4)));
        MI.addOperand(MCOperand::createReg(
            static_cast<MCRegister>(AVM::R0 + (Secondary & 3))));
      } else {
        if (Secondary >= 0x40) {
          MI.setOpcode(AVM::LDSP8U_COMPACT);
          MI.addOperand(
              MCOperand::createReg(compactRegister((Secondary - 0x40) & 3)));
          MI.addOperand(MCOperand::createImm((Secondary - 0x40) / 4));
          Size = 2;
          return Success;
        }
        const unsigned Family = Secondary & 0x30;
        MI.setOpcode(Family == 0x10   ? AVM::MULU8W
                     : Family == 0x20 ? AVM::MULS8W
                                      : AVM::MULSU8W);
        const unsigned Matrix = Secondary & 0x0f;
        MI.addOperand(MCOperand::createReg(compactRegister(Matrix / 4)));
        MI.addOperand(MCOperand::createReg(compactRegister(Matrix & 3)));
      }
      Size = 2;
      return Success;
    }

    if (Bytes[0] == 0xf4) {
      if (Bytes.size() < 2) {
        Size = 1;
        return Fail;
      }
      const uint8_t Secondary = Bytes[1];
      if (decodeFullUnary(MI, Bytes[0], Secondary)) {
        Size = 2;
        return Success;
      }
      if (Secondary >= 0xc0) {
        MI.setOpcode(AVM::ADD3);
        MI.addOperand(
            MCOperand::createReg(compactRegister((Secondary >> 4) & 3)));
        MI.addOperand(
            MCOperand::createReg(generalPointerRegister((Secondary >> 2) & 3)));
        MI.addOperand(
            MCOperand::createReg(generalPointerRegister(Secondary & 3)));
        Size = 2;
        return Success;
      }
      if (Secondary >= 0x80) {
        Size = 1;
        return Fail;
      }
      const unsigned CompactIndex = Secondary & 3;
      const unsigned Offset = (Secondary & 0x3f) / 4;
      if (Secondary < 0x40) {
        MI.setOpcode(AVM::LDSP16_COMPACT);
        MI.addOperand(MCOperand::createReg(compactRegister(CompactIndex)));
        MI.addOperand(MCOperand::createImm(Offset));
      } else {
        MI.setOpcode(AVM::STSP16_COMPACT);
        MI.addOperand(MCOperand::createImm(Offset));
        MI.addOperand(MCOperand::createReg(compactRegister(CompactIndex)));
      }
      Size = 2;
      return Success;
    }

    if (Bytes[0] >= 0xb0 && Bytes[0] <= 0xbf) {
      MI.setOpcode(Bytes[0] < 0xb8 ? AVM::PUSH16 : AVM::POP16);
      MI.addOperand(MCOperand::createReg(
          static_cast<MCRegister>(AVM::R0 + (Bytes[0] & 7))));
      Size = 1;
      return Success;
    }

    if (Bytes[0] <= 0xaf) {
      const unsigned Family = Bytes[0] & 0xf0;
      const MCRegister First = compactRegister((Bytes[0] >> 2) & 3);
      const MCRegister Second = compactRegister(Bytes[0] & 3);
      Size = 1;
      if (First == Second && decodeCompactDiagonal(MI, Family, First))
        return Success;

      switch (Family) {
#define AVM_COMPACT_MATRIX(Opcode, Base)                                       \
  case Base:                                                                   \
    MI.setOpcode(AVM::Opcode);                                                 \
    break;
#include "MCTargetDesc/AVMOpcodeEncodings.def"
      default:
        llvm_unreachable("invalid compact register matrix opcode");
      }
      MI.addOperand(MCOperand::createReg(First));
      MI.addOperand(MCOperand::createReg(Second));
      return Success;
    }

    if (Bytes[0] >= 0xc0 && Bytes[0] <= 0xcf) {
      const uint8_t Opcode = Bytes[0];
      const bool IsLDI16 = Opcode >= 0xc4 && Opcode <= 0xc7;
      if (Bytes.size() < (IsLDI16 ? 3 : 2))
        return Fail;
      if (Opcode <= 0xc3)
        MI.setOpcode(AVM::LDI8);
      else if (IsLDI16)
        MI.setOpcode(AVM::LDI16);
      else if (Opcode <= 0xcb)
        MI.setOpcode(AVM::ADDIS8);
      else
        MI.setOpcode(AVM::CMPIS8);
      MI.addOperand(MCOperand::createReg(compactRegister(Opcode & 3)));
      const int64_t Immediate =
          IsLDI16 ? Bytes[1] | (uint16_t(Bytes[2]) << 8)
                  : (Opcode >= 0xc8 && Bytes[1] & 0x80 ? int64_t(Bytes[1]) - 256
                                                       : Bytes[1]);
      MI.addOperand(MCOperand::createImm(Immediate));
      Size = IsLDI16 ? 3 : 2;
      return Success;
    }

    const uint8_t Opcode = Bytes[0];
    if (const auto *Cond = AVMCC::decodeBranch8(Opcode);
        Cond || Opcode == Encoding::Jump8 || Opcode == Encoding::Call8 ||
        Opcode == Encoding::AdjustSP || Opcode == Encoding::System) {
      if (Bytes.size() < Encoding::ShortSize)
        return Fail;
      const int64_t Displacement =
          int64_t(Bytes[1]) - ((Bytes[1] & 0x80) ? 256 : 0);
      if (Opcode == Encoding::AdjustSP) {
        MI.setOpcode(AVM::ADJSP);
        MI.addOperand(MCOperand::createImm(Displacement));
      } else if (Opcode == Encoding::System) {
        if (!isKnownSystemService(Bytes[1])) {
          Size = 1;
          return Fail;
        }
        MI.setOpcode(AVM::SYS);
        MI.addOperand(MCOperand::createImm(Bytes[1]));
      } else {
        if (Cond)
          MI.setOpcode(AVM::Conditions[Cond->Code].Branch8);
        else
          MI.setOpcode(Opcode == Encoding::Jump8 ? AVM::JMP8 : AVM::CALL8);
        addDirectControlTarget(MI, Displacement, Address, Encoding::ShortSize,
                               /*OperandSize=*/1, /*IsRelative=*/true);
      }
      Size = Encoding::ShortSize;
      return Success;
    }

    if (const auto *Cond = AVMCC::decodeBranch16(Opcode);
        Cond || Opcode == Encoding::Jump16 || Opcode == Encoding::Call16) {
      if (Bytes.size() < Encoding::LongSize)
        return Fail;
      if (Cond)
        MI.setOpcode(AVM::Conditions[Cond->Code].Branch16);
      else
        MI.setOpcode(Opcode == Encoding::Jump16 ? AVM::JMP16 : AVM::CALL16);
      addDirectControlTarget(
          MI,
          int64_t(uint16_t(Bytes[1]) | (uint16_t(Bytes[2]) << 8)) -
              ((Bytes[2] & 0x80) ? 65536 : 0),
          Address, Encoding::LongSize, /*OperandSize=*/2,
          /*IsRelative=*/true);
      Size = Encoding::LongSize;
      return Success;
    }

    if (Opcode == Encoding::JumpFar || Opcode == Encoding::CallFar) {
      if (Bytes.size() < Encoding::FarSize)
        return Fail;
      MI.setOpcode(Opcode == Encoding::JumpFar ? AVM::JMPF : AVM::CALLF);
      addDirectControlTarget(
          MI, Bytes[1] | uint32_t(Bytes[2]) << 8 | uint32_t(Bytes[3]) << 16,
          Address, Encoding::FarSize, AVM::ProgramAddressSize,
          /*IsRelative=*/false);
      Size = Encoding::FarSize;
      return Success;
    }

    if (Opcode >= Encoding::JumpPair && Opcode < Encoding::CallPair + 4) {
      MI.setOpcode(Opcode < Encoding::CallPair ? AVM::JMPP : AVM::CALLP);
      MI.addOperand(MCOperand::createReg(programPairRegister(Opcode & 3)));
      Size = 1;
      return Success;
    }

    if (Bytes[0] == 0xec) {
      if (Bytes.size() < 2)
        return Fail;
      const uint8_t Secondary = Bytes[1];
      static constexpr unsigned Opcodes[4] = {AVM::UDIV16, AVM::UREM16,
                                              AVM::SDIV16, AVM::SREM16};
      MI.setOpcode(Opcodes[Secondary >> 6]);
      MI.addOperand(MCOperand::createReg(
          static_cast<MCRegister>(AVM::R0 + ((Secondary >> 3) & 7))));
      MI.addOperand(MCOperand::createReg(
          static_cast<MCRegister>(AVM::R0 + (Secondary & 7))));
      Size = 2;
      return Success;
    }

    if (Bytes[0] == 0xed || Bytes[0] == 0xee) {
      if (Bytes.size() < 3)
        return Fail;
      const uint8_t Spec = Bytes[1];
      const unsigned DataIndex = Spec >> 5;
      const bool IsWord = Spec & 0x10;
      const unsigned AddressIndex = (Spec >> 1) & 7;
      const bool IsStore = Bytes[0] == 0xee;
      if (Spec & 1) {
        if (IsStore || IsWord) {
          Size = 1;
          return Fail;
        }
        MI.setOpcode(AVM::LEASP_INDEX);
        MI.addOperand(MCOperand::createReg(generalPointerRegister(DataIndex)));
        MI.addOperand(
            MCOperand::createReg(generalPointerRegister(AddressIndex)));
        MI.addOperand(MCOperand::createImm(Bytes[2]));
        Size = 3;
        return Success;
      }
      if (IsStore)
        MI.setOpcode(IsWord ? AVM::DPST16 : AVM::DPST8);
      else
        MI.setOpcode(IsWord ? AVM::DPLD16 : AVM::DPLD8U);
      const MCRegister Data = generalPointerRegister(DataIndex);
      const MCRegister Address = generalPointerRegister(AddressIndex);
      const int64_t Displacement = int64_t(Bytes[2]) - 32;
      if (IsStore) {
        MI.addOperand(MCOperand::createReg(Address));
        MI.addOperand(MCOperand::createImm(Displacement));
        MI.addOperand(MCOperand::createReg(Data));
      } else {
        MI.addOperand(MCOperand::createReg(Data));
        MI.addOperand(MCOperand::createReg(Address));
        MI.addOperand(MCOperand::createImm(Displacement));
      }
      Size = 3;
      return Success;
    }

    if (Opcode == Encoding::Return) {
      MI.setOpcode(AVM::RET);
      Size = 1;
      return Success;
    }

    {
      Size = 1;
      return Fail;
    }
  }
};

} // namespace

static MCDisassembler *createAVMDisassembler(const Target &,
                                             const MCSubtargetInfo &STI,
                                             MCContext &Ctx) {
  return new AVMDisassembler(STI, Ctx);
}

extern "C" LLVM_ABI LLVM_EXTERNAL_VISIBILITY void
LLVMInitializeAVMDisassembler() {
  TargetRegistry::RegisterMCDisassembler(getTheAVMTarget(),
                                         createAVMDisassembler);
  TargetRegistry::RegisterMCSymbolizer(getTheAVMTarget(), createAVMSymbolizer);
}
