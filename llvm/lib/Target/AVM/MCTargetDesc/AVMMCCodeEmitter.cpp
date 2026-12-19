//===- AVMMCCodeEmitter.cpp - AVM instruction encoder ---------------------===//

#include "AVMConditionOpcodes.h"
#include "AVMFixupKinds.h"
#include "AVMMCExpr.h"
#include "AVMMCTargetDesc.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/MC/MCCodeEmitter.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCFixup.h"
#include "llvm/MC/MCInst.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/MathExtras.h"
#include <optional>
#include <utility>

using namespace llvm;

namespace {

namespace Encoding = AVM::Encoding;

class AVMMCCodeEmitter final : public MCCodeEmitter {
  MCContext &Ctx;

  void error(const MCInst &MI, const Twine &Message) const {
    Ctx.reportError(MI.getLoc(), Message);
  }

  static void emit8(SmallVectorImpl<char> &Out, uint64_t Value) {
    Out.push_back(static_cast<char>(Value));
  }

  static void emit24(SmallVectorImpl<char> &Out, uint64_t Value) {
    emit8(Out, Value);
    emit8(Out, Value >> 8);
    emit8(Out, Value >> 16);
  }

  static void emit16(SmallVectorImpl<char> &Out, uint64_t Value) {
    emit8(Out, Value);
    emit8(Out, Value >> 8);
  }

  void emitFarTarget(const MCInst &MI, SmallVectorImpl<char> &Out,
                     SmallVectorImpl<MCFixup> &Fixups,
                     unsigned FixupOffset = 1) const {
    const MCOperand &Operand = MI.getOperand(0);
    if (Operand.isImm()) {
      if (!isUInt<24>(Operand.getImm()))
        error(MI, "far target is out of 24-bit range");
      emit24(Out, Operand.getImm());
      return;
    }
    if (!Operand.isExpr()) {
      error(MI, "expected far target expression");
      emit24(Out, 0);
      return;
    }
    Fixups.push_back(
        MCFixup::create(FixupOffset, Operand.getExpr(), AVM::fixup_avm_far24));
    emit24(Out, 0);
  }

  AVM::Fixups getImmediateFixup(const MCExpr *Expr, unsigned Bits) const {
    if (const auto *Spec = dyn_cast<MCSpecifierExpr>(Expr)) {
      if (Bits == 16 && Spec->getSpecifier() == AVM::VK_AVM_LO16)
        return AVM::fixup_avm_prog_lo16;
      if (Bits == 8 && Spec->getSpecifier() == AVM::VK_AVM_HI8)
        return AVM::fixup_avm_prog_hi8;
    }
    return AVM::fixup_avm_data16;
  }

  void emitLoadableImmediate(const MCInst &MI, SmallVectorImpl<char> &Out,
                             SmallVectorImpl<MCFixup> &Fixups, unsigned Family,
                             unsigned Bits, bool Cold) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isExpr()) {
      error(MI, "expected register and loadable expression");
      return;
    }

    const auto Reg = Cold ? coldRegIndex(MI.getOperand(0).getReg())
                          : compactRegIndex(MI.getOperand(0).getReg());

    if (!Reg) {
      error(MI, Cold ? "expected register r0-r3"
                     : "expected compact register r4-r7");
      return;
    }

    if (Cold)
      emit8(Out, Encoding::DataPage);
    emit8(Out, Family | *Reg);

    // The data-page prefix moves the immediate field one byte later.
    const unsigned Offset = Cold ? 2 : 1;
    Fixups.push_back(
        MCFixup::create(Offset, MI.getOperand(1).getExpr(),
                        getImmediateFixup(MI.getOperand(1).getExpr(), Bits)));

    if (Bits == 16)
      emit16(Out, 0);
    else
      emit8(Out, 0);
  }

  void emitProgPtr(const MCInst &MI, SmallVectorImpl<char> &Out,
                   SmallVectorImpl<MCFixup> &Fixups) const {
    if (MI.getNumOperands() != 1) {
      error(MI, "expected one .progptr expression");
      return;
    }
    const MCOperand &Operand = MI.getOperand(0);
    if (Operand.isImm()) {
      emit24(Out, Operand.getImm());
      return;
    }
    if (!Operand.isExpr()) {
      error(MI, "expected .progptr expression");
      return;
    }
    Fixups.push_back(
        MCFixup::create(0, Operand.getExpr(), AVM::fixup_avm_prog24));
    emit24(Out, 0);
  }

  void emitRelaxMarker(SmallVectorImpl<MCFixup> &Fixups) const {
    Fixups.push_back(MCFixup::create(0, MCConstantExpr::create(0, Ctx),
                                     AVM::fixup_avm_relax));
  }

  void emitRelaxableTransfer(const MCInst &MI, SmallVectorImpl<char> &Out,
                             SmallVectorImpl<MCFixup> &Fixups,
                             unsigned InverseOpcode = 0) const {
    if (MI.getNumOperands() != 1 || !MI.getOperand(0).isExpr()) {
      error(MI, "relaxable transfer requires one symbolic target expression");
      return;
    }
    emitRelaxMarker(Fixups);
    if (InverseOpcode) {
      emit8(Out, InverseOpcode);
      emit8(Out, Encoding::FarSize);
      emit8(Out, Encoding::JumpFar);
      emitFarTarget(MI, Out, Fixups, Encoding::ShortSize + 1);
      return;
    }
    emit8(Out, MI.getOpcode() == AVM::RELAX_CALL ? Encoding::CallFar
                                                 : Encoding::JumpFar);
    emitFarTarget(MI, Out, Fixups);
  }

  void emitRel8(const MCInst &MI, SmallVectorImpl<char> &Out,
                SmallVectorImpl<MCFixup> &Fixups, unsigned Opcode) const {
    if (MI.getNumOperands() != 1) {
      error(MI, "expected one relative displacement operand");
      return;
    }
    emit8(Out, Opcode);
    const MCOperand &Operand = MI.getOperand(0);
    if (Operand.isImm()) {
      if (!isInt<8>(Operand.getImm()))
        error(MI, "relative displacement is out of signed 8-bit range");
      emit8(Out, Operand.getImm());
      return;
    }
    if (!Operand.isExpr()) {
      error(MI, "expected relative displacement expression");
      emit8(Out, 0);
      return;
    }
    Fixups.push_back(
        MCFixup::create(1, Operand.getExpr(), AVM::fixup_avm_pcrel8, true));
    emit8(Out, 0);
  }

  void emitRel16(const MCInst &MI, SmallVectorImpl<char> &Out,
                 SmallVectorImpl<MCFixup> &Fixups, unsigned Opcode) const {
    if (MI.getNumOperands() != 1) {
      error(MI, "expected one relative displacement operand");
      return;
    }
    emit8(Out, Opcode);
    const MCOperand &Operand = MI.getOperand(0);
    if (Operand.isImm()) {
      if (!isInt<16>(Operand.getImm()))
        error(MI, "relative displacement is out of signed 16-bit range");
      emit8(Out, Operand.getImm());
      emit8(Out, Operand.getImm() >> 8);
      return;
    }
    if (!Operand.isExpr()) {
      error(MI, "expected relative displacement expression");
      emit8(Out, 0);
      emit8(Out, 0);
      return;
    }
    Fixups.push_back(
        MCFixup::create(1, Operand.getExpr(), AVM::fixup_avm_pcrel16, true));
    emit8(Out, 0);
    emit8(Out, 0);
  }

  void emitSigned8(const MCInst &MI, SmallVectorImpl<char> &Out,
                   unsigned Opcode) const {
    if (MI.getNumOperands() != 1 || !MI.getOperand(0).isImm()) {
      error(MI, "expected one signed 8-bit immediate operand");
      return;
    }
    const int64_t Value = MI.getOperand(0).getImm();
    if (!isInt<8>(Value)) {
      error(MI, "immediate is out of signed 8-bit range");
      return;
    }
    emit8(Out, Opcode);
    emit8(Out, Value);
  }

  void emitService(const MCInst &MI, SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 1 || !MI.getOperand(0).isImm() ||
        MI.getOperand(0).getImm() < 0 || MI.getOperand(0).getImm() > 255) {
      error(MI, "invalid AVM version 1 service identifier");
      return;
    }
    emit8(Out, Encoding::System);
    emit8(Out, MI.getOperand(0).getImm());
  }

  static std::optional<unsigned> compactRegIndex(MCRegister Reg) {
    switch (Reg.id()) {
    case AVM::R4:
      return 0;
    case AVM::R5:
      return 1;
    case AVM::R6:
      return 2;
    case AVM::R7:
      return 3;
    default:
      return std::nullopt;
    }
  }

  static std::optional<unsigned> stackRegIndex(MCRegister Reg) {
    switch (Reg.id()) {
    case AVM::R0:
      return 0;
    case AVM::R1:
      return 1;
    case AVM::R2:
      return 2;
    case AVM::R3:
      return 3;
    case AVM::R4:
      return 4;
    case AVM::R5:
      return 5;
    case AVM::R6:
      return 6;
    case AVM::R7:
      return 7;
    default:
      return std::nullopt;
    }
  }

  static std::optional<unsigned> pair48Index(MCRegister Left,
                                             MCRegister Right) {
    const auto L = stackRegIndex(Left);
    const auto R = stackRegIndex(Right);
    if (!L || !R || (*L >= 4 && *R >= 4))
      return std::nullopt;
    return *L < 4 ? 8 * *L + *R : 0x20 + 4 * (*L - 4) + *R;
  }

  void emitFullMove(const MCInst &MI, SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two full register operands");
      return;
    }
    const auto Pair =
        pair48Index(MI.getOperand(0).getReg(), MI.getOperand(1).getReg());
    if (!Pair) {
      error(MI, "full-register MOV pairing is not encodable");
      return;
    }
    emit8(Out, 0xf1);
    emit8(Out, *Pair);
  }

  void emitFullArithmetic(const MCInst &MI, SmallVectorImpl<char> &Out,
                          unsigned SecondaryBase) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two full register operands");
      return;
    }
    const auto Pair =
        pair48Index(MI.getOperand(0).getReg(), MI.getOperand(1).getReg());
    if (!Pair) {
      error(MI, "full-register arithmetic pairing is not encodable");
      return;
    }
    emit8(Out, 0xf2);
    emit8(Out, SecondaryBase + *Pair);
  }

  void emitFullBitwise(const MCInst &MI, SmallVectorImpl<char> &Out,
                       unsigned Operation) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two full register operands");
      return;
    }
    auto D = stackRegIndex(MI.getOperand(0).getReg());
    auto S = stackRegIndex(MI.getOperand(1).getReg());
    if (!D || !S) {
      error(MI, "expected full registers r0-r7");
      return;
    }
    // F9 test-and uses increasing register order for bytes and decreasing
    // order for words. Equal registers encode a word test.
    if ((MI.getOpcode() == AVM::TESTAND8 && *D > *S) ||
        (MI.getOpcode() == AVM::TESTAND16 && *D < *S))
      std::swap(*D, *S);
    emit8(Out, 0xf9);
    emit8(Out, (*D << 5) | (*S << 2) | Operation);
  }

  void emitAdd3(const MCInst &MI, SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 3 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg() || !MI.getOperand(2).isReg())
      return error(MI, "expected three register operands");
    const auto Destination = compactRegIndex(MI.getOperand(0).getReg());
    const auto Left = coldRegIndex(MI.getOperand(1).getReg());
    const auto Right = coldRegIndex(MI.getOperand(2).getReg());
    if (!Destination || !Left || !Right)
      return error(MI, "expected r4-r7 destination and r0-r3 sources");
    emit8(Out, 0xf4);
    emit8(Out, 0xc0 | (*Destination << 4) | (*Left << 2) | *Right);
  }

  void emitFullMultiply16(const MCInst &MI, SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two full register operands");
      return;
    }
    const auto D = stackRegIndex(MI.getOperand(0).getReg());
    const auto S = stackRegIndex(MI.getOperand(1).getReg());
    if (!D || !S) {
      error(MI, "expected full registers r0-r7");
      return;
    }
    emit8(Out, 0xfe);
    emit8(Out, (*D << 3) | *S);
  }

  void emitFullDivide16(const MCInst &MI, SmallVectorImpl<char> &Out,
                        unsigned Operation) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two full register operands");
      return;
    }
    const auto D = stackRegIndex(MI.getOperand(0).getReg());
    const auto S = stackRegIndex(MI.getOperand(1).getReg());
    if (!D || !S) {
      error(MI, "expected full registers r0-r7");
      return;
    }
    emit8(Out, 0xec);
    emit8(Out, Operation | (*D << 3) | *S);
  }

  void emitFullCompare(const MCInst &MI, SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two full register operands");
      return;
    }
    const auto Pair =
        pair48Index(MI.getOperand(0).getReg(), MI.getOperand(1).getReg());
    if (!Pair) {
      error(MI, "cmp register pairing is not encodable");
      return;
    }
    emit8(Out, 0xf5);
    emit8(Out, *Pair);
  }

  // The dddWaaaP encoding uses the architectural r0-r7 numbers.
  static std::optional<unsigned> generalPointerRegIndex(MCRegister Reg) {
    switch (Reg.id()) {
    case AVM::R0:
      return 0;
    case AVM::R1:
      return 1;
    case AVM::R2:
      return 2;
    case AVM::R3:
      return 3;
    case AVM::R4:
      return 4;
    case AVM::R5:
      return 5;
    case AVM::R6:
      return 6;
    case AVM::R7:
      return 7;
    default:
      return std::nullopt;
    }
  }

  static std::optional<unsigned> coldRegIndex(MCRegister Reg) {
    switch (Reg.id()) {
    case AVM::R0:
      return 0;
    case AVM::R1:
      return 1;
    case AVM::R2:
      return 2;
    case AVM::R3:
      return 3;
    default:
      return std::nullopt;
    }
  }

  static std::optional<unsigned> programPairIndex(MCRegister Reg) {
    switch (Reg.id()) {
    case AVM::R0R1:
      return 0;
    case AVM::R2R3:
      return 1;
    case AVM::R4R5:
      return 2;
    case AVM::R6R7:
      return 3;
    default:
      return std::nullopt;
    }
  }

  void emitCold32(const MCInst &MI, SmallVectorImpl<char> &Out,
                  unsigned Secondary, bool IsCompare, bool IsStore) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two register operands");
      return;
    }
    const MCRegister HighReg = MI.getOperand(IsStore ? 1 : 0).getReg();
    const MCRegister LowReg = MI.getOperand(IsStore ? 0 : 1).getReg();
    const auto High = programPairIndex(HighReg);
    const auto Low =
        IsCompare ? programPairIndex(LowReg) : stackRegIndex(LowReg);
    if (!High || !Low) {
      error(MI, IsCompare ? "expected pair operands q0-q3"
                          : "expected pair and address operands");
      return;
    }
    emit8(Out, Encoding::DataPage);
    emit8(Out, Secondary);
    emit8(Out, (*High * 4) << 4 | (*Low * (IsCompare ? 4 : 2)));
  }

  void emitProgramLoad(const MCInst &MI, SmallVectorImpl<char> &Out,
                       unsigned Secondary, bool IsPair) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected program-load destination and address pair operands");
      return;
    }
    const std::optional<unsigned> Address =
        programPairIndex(MI.getOperand(1).getReg());
    const std::optional<unsigned> Destination =
        IsPair ? programPairIndex(MI.getOperand(0).getReg())
               : stackRegIndex(MI.getOperand(0).getReg());
    if (!Destination || !Address) {
      error(MI, "invalid program-load register operands");
      return;
    }
    emit8(Out, Encoding::DataPage);
    emit8(Out, Secondary);
    emit8(Out,
          (IsPair ? 4 * *Destination : 2 * *Destination) << 4 | 4 * *Address);
  }

  void emitGeneralPointerPost(const MCInst &MI, SmallVectorImpl<char> &Out,
                              unsigned Secondary, bool IsWord,
                              bool IsStore) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected general-pointer register memory operands");
      return;
    }
    const MCRegister Data = MI.getOperand(IsStore ? 1 : 0).getReg();
    const MCRegister Address = MI.getOperand(IsStore ? 0 : 1).getReg();
    const auto DataIndex = generalPointerRegIndex(Data);
    const auto AddressIndex = generalPointerRegIndex(Address);
    if (!DataIndex || !AddressIndex) {
      error(MI, "expected full register r0-r7 operands");
      return;
    }
    if (!IsStore && *DataIndex == *AddressIndex) {
      error(MI, "postincrement destination must not overlap address register");
      return;
    }
    emit8(Out, Encoding::DataPage);
    emit8(Out, Secondary);
    emit8(Out, (*DataIndex << 5) | (unsigned(IsWord) << 4) |
                   (*AddressIndex << 1) | 1);
  }

  void emitDisplacedData(const MCInst &MI, SmallVectorImpl<char> &Out,
                         bool IsWord, bool IsStore) const {
    if (MI.getNumOperands() != 3 || !MI.getOperand(IsStore ? 2 : 0).isReg() ||
        !MI.getOperand(IsStore ? 0 : 1).isReg() ||
        !MI.getOperand(IsStore ? 1 : 2).isImm()) {
      error(MI,
            "expected displaced data-memory register and immediate operands");
      return;
    }
    const MCRegister Data = MI.getOperand(IsStore ? 2 : 0).getReg();
    const MCRegister Address = MI.getOperand(IsStore ? 0 : 1).getReg();
    const int64_t Displacement = MI.getOperand(IsStore ? 1 : 2).getImm();
    const auto DataIndex = generalPointerRegIndex(Data);
    const auto AddressIndex = generalPointerRegIndex(Address);
    if (!DataIndex || !AddressIndex) {
      error(MI, "expected full register r0-r7 operands");
      return;
    }
    if (Displacement < -32 || Displacement > 223) {
      error(MI, "displacement is out of range; expected -32 through 223");
      return;
    }
    emit8(Out, IsStore ? 0xee : 0xed);
    emit8(Out,
          (*DataIndex << 5) | (unsigned(IsWord) << 4) | (*AddressIndex << 1));
    emit8(Out, Displacement + 32);
  }

  void emitIndexedStackAddress(const MCInst &MI,
                               SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 3 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg() || !MI.getOperand(2).isImm())
      return error(MI, "expected two registers and an unsigned 8-bit offset");
    const auto Destination = stackRegIndex(MI.getOperand(0).getReg());
    const auto Index = stackRegIndex(MI.getOperand(1).getReg());
    const int64_t Offset = MI.getOperand(2).getImm();
    if (!Destination || !Index || !isUInt<8>(Offset))
      return error(MI, "expected registers r0-r7 and an unsigned 8-bit offset");
    emit8(Out, 0xed);
    emit8(Out, (*Destination << 5) | (*Index << 1) | 1);
    emit8(Out, Offset);
  }

  void emitF7Memory(const MCInst &MI, SmallVectorImpl<char> &Out, unsigned Base,
                    bool IsStore) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected compact-pointer postincrement register operands");
      return;
    }
    const MCRegister Data = MI.getOperand(IsStore ? 1 : 0).getReg();
    const MCRegister Address = MI.getOperand(IsStore ? 0 : 1).getReg();
    const auto DataIndex = stackRegIndex(Data);
    const auto AddressIndex = compactRegIndex(Address);
    if (!DataIndex || !AddressIndex) {
      error(MI, IsStore
                    ? "expected compact pointer r4-r7 and source r0-r7"
                    : "expected compact pointer r4-r7 and destination r0-r7");
      return;
    }
    if (!IsStore && *DataIndex == 4 + *AddressIndex) {
      error(MI, "postincrement destination must not overlap address register");
      return;
    }
    emit8(Out, 0xf7);
    emit8(Out, Base + 8 * *AddressIndex + *DataIndex);
  }

  void emitProgramPair(const MCInst &MI, SmallVectorImpl<char> &Out,
                       unsigned Family) const {
    if (MI.getNumOperands() != 1 || !MI.getOperand(0).isReg()) {
      error(MI, "expected one program pair q0-q3");
      return;
    }
    const std::optional<unsigned> Index =
        programPairIndex(MI.getOperand(0).getReg());
    if (!Index) {
      error(MI, "expected program pair q0-q3");
      return;
    }
    emit8(Out, Family | *Index);
  }

  void emitF7PairArithmetic(const MCInst &MI, SmallVectorImpl<char> &Out,
                            unsigned Base) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two pair operands q0-q3");
      return;
    }
    const auto D = programPairIndex(MI.getOperand(0).getReg());
    const auto S = programPairIndex(MI.getOperand(1).getReg());
    if (!D || !S) {
      error(MI, "expected pair operands q0-q3");
      return;
    }
    emit8(Out, 0xf7);
    emit8(Out, Base + 4 * *D + *S);
  }

  void emitF7PairUnary(const MCInst &MI, SmallVectorImpl<char> &Out,
                       unsigned Base) const {
    if (MI.getNumOperands() != 1 || !MI.getOperand(0).isReg()) {
      error(MI, "expected one pair operand q0-q3");
      return;
    }
    const auto D = programPairIndex(MI.getOperand(0).getReg());
    if (!D) {
      error(MI, "expected pair operand q0-q3");
      return;
    }
    emit8(Out, 0xf7);
    emit8(Out, Base + *D);
  }

  void emitF7Bool(const MCInst &MI, SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 1 || !MI.getOperand(0).isReg()) {
      error(MI, "expected one full register operand r0-r7");
      return;
    }
    const auto D = generalPointerRegIndex(MI.getOperand(0).getReg());
    if (!D) {
      error(MI, "expected full register operand r0-r7");
      return;
    }
    emit8(Out, 0xf7);
    emit8(Out, 0x88 + *D);
  }

  static std::optional<unsigned> qpair12(unsigned D, unsigned S) {
    if (D >= 4 || S >= 4 || (D >= 2 && S >= 2))
      return std::nullopt;
    return D < 2 ? 4 * D + S : 8 + 2 * (D - 2) + S;
  }

  static std::optional<MCRegister> pairScalarRegister(unsigned Pair,
                                                      bool High) {
    static constexpr MCRegister Low[] = {AVM::R0, AVM::R2, AVM::R4, AVM::R6};
    static constexpr MCRegister HighRegs[] = {AVM::R1, AVM::R3, AVM::R5,
                                              AVM::R7};
    if (Pair >= 4)
      return std::nullopt;
    return High ? HighRegs[Pair] : Low[Pair];
  }

  void emitMOV32(const MCInst &MI, SmallVectorImpl<char> &Out,
                 bool NativeOnly) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg())
      return error(MI, "expected two pair operands q0-q3");
    const auto D = programPairIndex(MI.getOperand(0).getReg());
    const auto S = programPairIndex(MI.getOperand(1).getReg());
    if (!D || !S)
      return error(MI, "expected pair operands q0-q3");
    if (const auto Pair = qpair12(*D, *S)) {
      emit8(Out, 0xf2);
      emit8(Out, 0x60 + *Pair);
      return;
    }
    if (NativeOnly)
      return error(MI, "MOV32_F2 requires q0 or q1");
    const auto DL = pairScalarRegister(*D, false);
    const auto DH = pairScalarRegister(*D, true);
    const auto SL = pairScalarRegister(*S, false);
    const auto SH = pairScalarRegister(*S, true);
    const auto DLI = compactRegIndex(*DL);
    const auto DHI = compactRegIndex(*DH);
    const auto SLI = compactRegIndex(*SL);
    const auto SHI = compactRegIndex(*SH);
    if (!DLI || !DHI || !SLI || !SHI)
      return error(MI, "MOV32 compact expansion requires q2 or q3");
    emit8(Out, (*DLI << 2) | *SLI);
    emit8(Out, (*DHI << 2) | *SHI);
  }

  void emitFFPairUnary(const MCInst &MI, SmallVectorImpl<char> &Out,
                       unsigned Base) const {
    if (MI.getNumOperands() != 1 || !MI.getOperand(0).isReg())
      return error(MI, "expected one pair operand q0-q3");
    const auto D = programPairIndex(MI.getOperand(0).getReg());
    if (!D)
      return error(MI, "expected pair operand q0-q3");
    emit8(Out, 0xff);
    emit8(Out, Base | *D);
  }

  void emitStackReg(const MCInst &MI, SmallVectorImpl<char> &Out,
                    unsigned Family) const {
    if (MI.getNumOperands() != 1 || !MI.getOperand(0).isReg()) {
      error(MI, "expected one full register operand");
      return;
    }
    const std::optional<unsigned> Index =
        stackRegIndex(MI.getOperand(0).getReg());
    if (!Index) {
      error(MI, "expected full register r0-r7");
      return;
    }
    emit8(Out, Family | *Index);
  }

  void emitCompactMatrix(const MCInst &MI, SmallVectorImpl<char> &Out,
                         SmallVectorImpl<MCFixup> &Fixups,
                         const MCSubtargetInfo &STI, unsigned Family) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two compact register operands");
      return;
    }
    const std::optional<unsigned> First =
        compactRegIndex(MI.getOperand(0).getReg());
    const std::optional<unsigned> Second =
        compactRegIndex(MI.getOperand(1).getReg());
    if (!First || !Second) {
      error(MI, "expected compact register r4-r7");
      return;
    }
    if (*First == *Second) {
      MCInst Canonical = MI;
      if (AVM_MC::canonicalizeMatrixDiagonal(Canonical))
        return encodeInstruction(Canonical, Out, Fixups, STI);
    }
    emit8(Out, Family | (*First << 2) | *Second);
  }

  void emitCompactDiagonalUnary(const MCInst &MI, SmallVectorImpl<char> &Out,
                                unsigned Base) const {
    if (MI.getNumOperands() != 1 || !MI.getOperand(0).isReg())
      return error(MI, "expected one compact register operand");
    const auto Reg = compactRegIndex(MI.getOperand(0).getReg());
    if (!Reg)
      return error(MI, "expected compact register r4-r7");
    emit8(Out, Base + 5 * *Reg);
  }

  void emitCompactDiagonalStack(const MCInst &MI, SmallVectorImpl<char> &Out,
                                unsigned BaseZero, unsigned BaseTwo,
                                bool IsStore) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(IsStore ? 1 : 0).isReg() ||
        !MI.getOperand(IsStore ? 0 : 1).isImm())
      return error(MI, "expected compact register and stack offset");
    const auto Reg = compactRegIndex(MI.getOperand(IsStore ? 1 : 0).getReg());
    const int64_t Offset = MI.getOperand(IsStore ? 0 : 1).getImm();
    if (!Reg || (Offset != 0 && Offset != 2))
      return error(MI, "expected compact register r4-r7 and stack offset 0 or 2");
    emit8(Out, (Offset == 0 ? BaseZero : BaseTwo) + 5 * *Reg);
  }

  void emitF3Store(const MCInst &MI, SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected compact pointer and r0-r3 source operands");
      return;
    }
    const auto Address = compactRegIndex(MI.getOperand(0).getReg());
    const auto Source = stackRegIndex(MI.getOperand(1).getReg());
    if (!Address || !Source || *Source > 3) {
      error(MI, "expected compact pointer r4-r7 and source r0-r3");
      return;
    }
    emit8(Out, 0xf3);
    emit8(Out, 4 * *Address + *Source);
  }

  void emitF6PostStore(const MCInst &MI, SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected compact pointer and r0-r7 source operands");
      return;
    }
    const auto Address = compactRegIndex(MI.getOperand(0).getReg());
    const auto Source = stackRegIndex(MI.getOperand(1).getReg());
    if (!Address || !Source) {
      error(MI, "expected compact pointer r4-r7 and source r0-r7");
      return;
    }
    emit8(Out, 0xf6);
    emit8(Out, 8 * *Address + *Source);
  }

  void emitF5Memory(const MCInst &MI, SmallVectorImpl<char> &Out, unsigned Base,
                    bool IsStore) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI,
            IsStore
                ? "expected compact pointer and r0-r3 source operands"
                : "expected r0-r3 destination and compact pointer operands");
      return;
    }
    const MCRegister AddressReg =
        IsStore ? MI.getOperand(0).getReg() : MI.getOperand(1).getReg();
    const MCRegister DataReg =
        IsStore ? MI.getOperand(1).getReg() : MI.getOperand(0).getReg();
    const auto Address = compactRegIndex(AddressReg);
    const auto Data = stackRegIndex(DataReg);
    if (!Address || !Data || *Data > 3) {
      error(MI, IsStore ? "expected compact pointer r4-r7 and source r0-r3"
                        : "expected destination register r0-r3 and compact "
                          "pointer r4-r7");
      return;
    }
    emit8(Out, 0xf5);
    emit8(Out, Base + 4 * *Address + *Data);
  }

  void emitF3Multiply(const MCInst &MI, SmallVectorImpl<char> &Out,
                      unsigned Family) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two compact register operands");
      return;
    }
    const auto Destination = compactRegIndex(MI.getOperand(0).getReg());
    const auto Source = compactRegIndex(MI.getOperand(1).getReg());
    if (!Destination || !Source) {
      error(MI, "expected compact register r4-r7");
      return;
    }
    emit8(Out, 0xf3);
    emit8(Out, Family + 4 * *Destination + *Source);
  }

  void emitCompactImmediate(const MCInst &MI, SmallVectorImpl<char> &Out,
                            unsigned Family, unsigned Bits,
                            bool IsSigned) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isImm()) {
      error(MI, "expected compact register and immediate operands");
      return;
    }
    const std::optional<unsigned> Reg =
        compactRegIndex(MI.getOperand(0).getReg());
    if (!Reg) {
      error(MI, "expected compact register r4-r7");
      return;
    }
    const int64_t Value = MI.getOperand(1).getImm();
    const int64_t Min = IsSigned ? -(int64_t(1) << (Bits - 1)) : 0;
    const int64_t Max =
        IsSigned ? (int64_t(1) << (Bits - 1)) - 1 : (int64_t(1) << Bits) - 1;
    if (Value < Min || Value > Max) {
      error(MI, "immediate is out of range");
      return;
    }
    emit8(Out, Family | *Reg);
    emit8(Out, Value);
    if (Bits == 16)
      emit8(Out, Value >> 8);
  }

  void emitColdImmediate(const MCInst &MI, SmallVectorImpl<char> &Out,
                         unsigned Family, unsigned Bits, bool IsSigned) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isImm()) {
      error(MI, "expected cold register and immediate operands");
      return;
    }
    const std::optional<unsigned> Reg = coldRegIndex(MI.getOperand(0).getReg());
    if (!Reg) {
      error(MI, "expected cold register r0-r3");
      return;
    }
    const int64_t Value = MI.getOperand(1).getImm();
    const int64_t Min = IsSigned ? -(int64_t(1) << (Bits - 1)) : 0;
    const int64_t Max =
        IsSigned ? (int64_t(1) << (Bits - 1)) - 1 : (int64_t(1) << Bits) - 1;
    if (Value < Min || Value > Max) {
      error(MI, "immediate is out of range");
      return;
    }
    emit8(Out, Encoding::DataPage);
    emit8(Out, Family | *Reg);
    emit8(Out, Value);
    if (Bits == 16)
      emit8(Out, Value >> 8);
  }

  void emitStackU8(const MCInst &MI, SmallVectorImpl<char> &Out,
                   unsigned Family, bool IsStore = false) const {
    if (MI.getNumOperands() != 2) {
      error(MI, "expected stack register and unsigned 8-bit operand");
      return;
    }
    const MCOperand &RegOperand = MI.getOperand(IsStore ? 1 : 0);
    const MCOperand &ValueOperand = MI.getOperand(IsStore ? 0 : 1);
    if (!RegOperand.isReg() || !ValueOperand.isImm()) {
      error(MI, "expected stack register and unsigned 8-bit operand");
      return;
    }
    const bool IsPair = MI.getOpcode() == AVM::LDSP32 ||
                        MI.getOpcode() == AVM::STSP32;
    const auto Reg = IsPair ? programPairIndex(RegOperand.getReg())
                            : stackRegIndex(RegOperand.getReg());
    const int64_t Value = ValueOperand.getImm();
    if (!Reg || Value < 0 || Value > 255) {
      error(MI, IsPair ? "expected register pair q0-q3 and unsigned 8-bit offset"
                       : "expected full register r0-r7 and unsigned 8-bit operand");
      return;
    }
    emit8(Out, Encoding::DataPage);
    emit8(Out, Family | *Reg);
    emit8(Out, Value);
  }

  void emitCompactStackStore(const MCInst &MI,
                             SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isImm() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected unsigned 4-bit stack offset and compact register");
      return;
    }
    const auto Reg = compactRegIndex(MI.getOperand(1).getReg());
    const int64_t Offset = MI.getOperand(0).getImm();
    if (!Reg || Offset < 0 || Offset > 15) {
      error(MI, "expected compact register r4-r7 and unsigned 4-bit offset");
      return;
    }
    emit8(Out, 0xf1);
    emit8(Out, 0x30 + 4 * unsigned(Offset) + *Reg);
  }

  void emitCompactStackLoad(const MCInst &MI,
                            SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isImm()) {
      error(MI, "expected compact register and unsigned 4-bit stack offset");
      return;
    }
    const auto Reg = compactRegIndex(MI.getOperand(0).getReg());
    const int64_t Offset = MI.getOperand(1).getImm();
    if (!Reg || Offset < 0 || Offset > 15) {
      error(MI, "expected compact register r4-r7 and unsigned 4-bit offset");
      return;
    }
    emit8(Out, 0xf3);
    emit8(Out, 0x40 + 4 * unsigned(Offset) + *Reg);
  }

  void emitCompactStackWord(const MCInst &MI, SmallVectorImpl<char> &Out,
                            bool IsStore) const {
    if (MI.getNumOperands() != 2)
      return error(MI,
                   "expected compact register and unsigned 4-bit stack offset");
    const MCOperand &RegOperand = MI.getOperand(IsStore ? 1 : 0);
    const MCOperand &ValueOperand = MI.getOperand(IsStore ? 0 : 1);
    if (!RegOperand.isReg() || !ValueOperand.isImm())
      return error(MI,
                   "expected compact register and unsigned 4-bit stack offset");
    const auto Reg = compactRegIndex(RegOperand.getReg());
    const int64_t Offset = ValueOperand.getImm();
    if (!Reg || Offset < 0 || Offset > 15)
      return error(MI,
                   "expected compact register r4-r7 and unsigned 4-bit offset");
    emit8(Out, 0xf4);
    emit8(Out, (IsStore ? 0x40 : 0) + 4 * unsigned(Offset) + *Reg);
  }

  void emitFullUnary(const MCInst &MI, SmallVectorImpl<char> &Out,
                     unsigned Prefix, unsigned SecondaryBase) const {
    if (MI.getNumOperands() != 1 || !MI.getOperand(0).isReg()) {
      error(MI, "expected one full register operand");
      return;
    }
    const auto Reg = stackRegIndex(MI.getOperand(0).getReg());
    if (!Reg) {
      error(MI, "expected full register r0-r7");
      return;
    }
    emit8(Out, Prefix);
    emit8(Out, SecondaryBase + *Reg);
  }

  void emitConditionalMove(const MCInst &MI, SmallVectorImpl<char> &Out,
                           unsigned Prefix, unsigned SecondaryBase) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two full register operands");
      return;
    }
    const auto D = stackRegIndex(MI.getOperand(0).getReg());
    const auto S = stackRegIndex(MI.getOperand(1).getReg());
    if (!D || !S) {
      error(MI, "expected full register r0-r7");
      return;
    }
    emit8(Out, Prefix);
    emit8(Out, SecondaryBase + (*D << 3) + *S);
  }

  void emitF6Multiply(const MCInst &MI, SmallVectorImpl<char> &Out) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected compact register operands");
      return;
    }
    const auto D = compactRegIndex(MI.getOperand(0).getReg());
    const auto S = compactRegIndex(MI.getOperand(1).getReg());
    if (!D || !S) {
      error(MI, "expected compact register r4-r7");
      return;
    }
    emit8(Out, 0xf6);
    emit8(Out, 0x30 + 4 * *D + *S);
  }

  void emitCompactVariableShift(const MCInst &MI, SmallVectorImpl<char> &Out,
                                unsigned SecondaryBase) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isReg()) {
      error(MI, "expected two compact register operands");
      return;
    }
    const auto D = compactRegIndex(MI.getOperand(0).getReg());
    const auto C = compactRegIndex(MI.getOperand(1).getReg());
    if (!D || !C) {
      error(MI, "expected compact register r4-r7");
      return;
    }
    emit8(Out, 0xfa);
    emit8(Out, SecondaryBase + 4 * *D + *C);
  }

  void emitCompactImmediateShift(const MCInst &MI, SmallVectorImpl<char> &Out,
                                 unsigned SecondaryBase) const {
    if (MI.getNumOperands() != 2 || !MI.getOperand(0).isReg() ||
        !MI.getOperand(1).isImm()) {
      error(MI, "expected compact register and immediate operands");
      return;
    }
    const auto D = compactRegIndex(MI.getOperand(0).getReg());
    const int64_t I = MI.getOperand(1).getImm();
    if (!D) {
      error(MI, "expected compact register r4-r7");
      return;
    }
    if (!isUInt<4>(I)) {
      error(MI, "immediate is out of range");
      return;
    }
    emit8(Out, 0xfa);
    emit8(Out, SecondaryBase + 16 * *D + I);
  }

  void emitAbsoluteData(const MCInst &MI, SmallVectorImpl<char> &Out,
                        SmallVectorImpl<MCFixup> &Fixups, unsigned Family,
                        bool IsStore, bool IsPaged = false) const {
    if (MI.getNumOperands() != 2) {
      error(MI, "expected absolute data address and full register operands");
      return;
    }
    const MCOperand &Address = MI.getOperand(IsStore ? 0 : 1);
    const MCOperand &Register = MI.getOperand(IsStore ? 1 : 0);
    if (!Register.isReg() || (!Address.isImm() && !Address.isExpr())) {
      error(MI, "expected absolute data address and full register operands");
      return;
    }
    const std::optional<unsigned> Reg = stackRegIndex(Register.getReg());
    if (!Reg) {
      error(MI, "expected full register r0-r7");
      return;
    }
    if (IsPaged) {
      if (!Address.isImm() || !AVM::isPagedSRAMAddress(Address.getImm())) {
        error(MI, "paged absolute address must be in 0x0100–0x04ff");
        return;
      }
      emit8(Out, Encoding::DataPage);
      emit8(Out, AVM::pagedSRAMSecondary(Encoding::absoluteDataKind(Family),
                                         *Reg, Address.getImm()));
      emit8(Out, Address.getImm() & 0xff);
      return;
    }
    emit8(Out, Encoding::DataPage);
    emit8(Out, Family | *Reg);
    if (Address.isImm()) {
      if (!isUInt<16>(Address.getImm()))
        error(MI, "absolute address is out of unsigned 16-bit range");
      emit16(Out, Address.getImm());
      return;
    }
    // Anchor the fixup at the prefix so the linker can find and shorten the
    // instruction to its paged form.
    Fixups.push_back(
        MCFixup::create(0, Address.getExpr(), AVM::fixup_avm_relax_data16));
    emit16(Out, 0);
  }

public:
  explicit AVMMCCodeEmitter(MCContext &Ctx) : Ctx(Ctx) {}

  void encodeInstruction(const MCInst &MI, SmallVectorImpl<char> &Out,
                         SmallVectorImpl<MCFixup> &Fixups,
                         const MCSubtargetInfo &STI) const override {
    switch (MI.getOpcode()) {
#define AVM_CONDITION(Name, Inverse, Short, Long, Set, Page, Move)             \
  case AVM::Conditions[AVMCC::Name].Branch8:                                   \
    emitRel8(MI, Out, Fixups, Short);                                          \
    return;                                                                    \
  case AVM::Conditions[AVMCC::Name].Branch16:                                  \
    emitRel16(MI, Out, Fixups, Long);                                          \
    return;                                                                    \
  case AVM::Conditions[AVMCC::Name].RelaxBranch:                               \
    emitRelaxableTransfer(MI, Out, Fixups,                                     \
                          AVMCC::Encodings[AVMCC::Inverse].Branch8);           \
    return;                                                                    \
  case AVM::Conditions[AVMCC::Name].CSet:                                      \
    emitFullUnary(MI, Out, Encoding::CSetPage, Set);                           \
    return;                                                                    \
  case AVM::Conditions[AVMCC::Name].CMov:                                      \
    emitConditionalMove(MI, Out, Page, Move);                                  \
    return;
#include "llvm/BinaryFormat/AVMConditions.def"

#define AVM_FIXED_FLOAT(Opcode, Secondary)                                     \
  case AVM::Opcode:                                                            \
    emit8(Out, 0xff);                                                          \
    emit8(Out, Secondary);                                                     \
    return;
#define AVM_PROGRAM_LOAD(Opcode, Secondary, IsPair, IsPostIncrement)           \
  case AVM::Opcode:                                                            \
    emitProgramLoad(MI, Out, Secondary, IsPair);                               \
    return;
#define AVM_ABSOLUTE_DATA(Opcode, PagedOpcode, Base, IsStore)                  \
  case AVM::Opcode:                                                            \
    emitAbsoluteData(MI, Out, Fixups, Base, IsStore);                          \
    return;                                                                    \
  case AVM::PagedOpcode:                                                       \
    emitAbsoluteData(MI, Out, Fixups, Base, IsStore, /*IsPaged=*/true);        \
    return;
#define AVM_COMPACT_MATRIX(Opcode, Base)                                       \
  case AVM::Opcode:                                                            \
    emitCompactMatrix(MI, Out, Fixups, STI, Base);                              \
    return;
#define AVM_COMPACT_DIAGONAL_UNARY(Opcode, Base)                                \
  case AVM::Opcode:                                                            \
    emitCompactDiagonalUnary(MI, Out, Base);                                    \
    return;
#define AVM_COMPACT_DIAGONAL_STACK(Opcode, BaseZero, BaseTwo, IsStore)          \
  case AVM::Opcode:                                                            \
    emitCompactDiagonalStack(MI, Out, BaseZero, BaseTwo, IsStore);               \
    return;
#define AVM_FULL_UNARY(Opcode, Prefix, Base)                                   \
  case AVM::Opcode:                                                            \
    emitFullUnary(MI, Out, Prefix, Base);                                      \
    return;
#include "AVMOpcodeEncodings.def"

    case AVM::MOV32:
      emitMOV32(MI, Out, false);
      return;
    case AVM::MOV32_F2:
      emitMOV32(MI, Out, true);
      return;
    case AVM::FPOLY: {
      const int64_t Count = MI.getOperand(0).getImm();
      if (Count < 1 || Count > 255 ||
          (MI.getNumOperands() != 1 && MI.getNumOperands() != Count + 1))
        return error(MI, "invalid fpoly coefficient count");
      emit8(Out, 0xff);
      emit8(Out, 0x15);
      emit8(Out, Count);
      for (unsigned I = 1; I < MI.getNumOperands(); ++I) {
        const int64_t Bits = MI.getOperand(I).getImm();
        if (!isUInt<32>(Bits) && !isInt<32>(Bits))
          return error(MI, "fpoly coefficient bits must fit 32 bits");
        emit16(Out, Bits);
        emit16(Out, uint64_t(Bits) >> 16);
      }
      return;
    }
    case AVM::FNEG:
      emitFFPairUnary(MI, Out, 0x04);
      return;
    case AVM::FABS:
      emitFFPairUnary(MI, Out, 0x08);
      return;
    case AVM::MOV_RR:
      emitFullMove(MI, Out);
      return;
    case AVM::CMP_RR:
      emitFullCompare(MI, Out);
      return;
    case AVM::ADD_RR:
      emitFullArithmetic(MI, Out, 0x00);
      return;
    case AVM::ADD3:
      emitAdd3(MI, Out);
      return;
    case AVM::SUB_RR:
      emitFullArithmetic(MI, Out, 0x30);
      return;
    case AVM::AND_RR:
      emitFullBitwise(MI, Out, 0);
      return;
    case AVM::OR_RR:
      emitFullBitwise(MI, Out, 1);
      return;
    case AVM::XOR_RR:
      emitFullBitwise(MI, Out, 2);
      return;
    case AVM::TESTAND8: {
      MCInst Canonical = MI;
      AVM_MC::canonicalizeInstruction(Canonical);
      if (Canonical.getOpcode() != AVM::TESTAND8)
        return encodeInstruction(Canonical, Out, Fixups, STI);
      emitFullBitwise(MI, Out, 3);
      return;
    }
    case AVM::TESTAND16:
      emitFullBitwise(MI, Out, 3);
      return;
    case AVM::MUL16:
      emitFullMultiply16(MI, Out);
      return;
    case AVM::UDIV16:
      emitFullDivide16(MI, Out, 0x00);
      return;
    case AVM::UREM16:
      emitFullDivide16(MI, Out, 0x40);
      return;
    case AVM::SDIV16:
      emitFullDivide16(MI, Out, 0x80);
      return;
    case AVM::SREM16:
      emitFullDivide16(MI, Out, 0xc0);
      return;
    case AVM::MUL8:
      emitF6Multiply(MI, Out);
      return;
    case AVM::SHL16V:
      emitCompactVariableShift(MI, Out, 0x00);
      return;
    case AVM::LSR16V:
      emitCompactVariableShift(MI, Out, 0x10);
      return;
    case AVM::ASR16V:
      emitCompactVariableShift(MI, Out, 0x20);
      return;
    case AVM::LSL16I:
      emitCompactImmediateShift(MI, Out, 0x30);
      return;
    case AVM::LSR16I:
      emitCompactImmediateShift(MI, Out, 0x70);
      return;
    case AVM::ASR16I:
      emitCompactImmediateShift(MI, Out, 0xb0);
      return;
    case AVM::STSP8_COMPACT:
      emitCompactStackStore(MI, Out);
      return;
    case AVM::LDSP8U_COMPACT:
      emitCompactStackLoad(MI, Out);
      return;
    case AVM::F3ST8:
      emitF3Store(MI, Out);
      return;
    case AVM::F6ST8_POST:
      emitF6PostStore(MI, Out);
      return;
    case AVM::F5LD8U:
      emitF5Memory(MI, Out, 0x30, false);
      return;
    case AVM::F5LD16:
      emitF5Memory(MI, Out, 0x40, false);
      return;
    case AVM::F5ST16:
      emitF5Memory(MI, Out, 0x50, true);
      return;
    case AVM::F7LD8U_POST:
      emitF7Memory(MI, Out, 0x00, false);
      return;
    case AVM::F7LD16_POST:
      emitF7Memory(MI, Out, 0x20, false);
      return;
    case AVM::F7ST16_POST:
      emitF7Memory(MI, Out, 0x40, true);
      return;
    case AVM::ADD32:
      emitF7PairArithmetic(MI, Out, 0x60);
      return;
    case AVM::SUB32:
      emitF7PairArithmetic(MI, Out, 0x70);
      return;
    case AVM::LSR32_1:
      emitF7PairUnary(MI, Out, 0x80);
      return;
    case AVM::ASR32_1:
      emitF7PairUnary(MI, Out, 0x84);
      return;
    case AVM::BOOL:
      emitF7Bool(MI, Out);
      return;
    case AVM::MULU8W:
      emitF3Multiply(MI, Out, 0x10);
      return;
    case AVM::MULS8W:
      emitF3Multiply(MI, Out, 0x20);
      return;
    case AVM::MULSU8W:
      emitF3Multiply(MI, Out, 0x30);
      return;
    case AVM::PUSH16:
      emitStackReg(MI, Out, 0xb0);
      return;
    case AVM::POP16:
      emitStackReg(MI, Out, 0xb8);
      return;
    case AVM::LDI8:
      if (MI.getOperand(1).isExpr())
        emitLoadableImmediate(MI, Out, Fixups, 0xc0, 8, false);
      else
        emitCompactImmediate(MI, Out, 0xc0, 8, false);
      return;
    case AVM::LDI16:
      if (MI.getOperand(1).isExpr())
        emitLoadableImmediate(MI, Out, Fixups, 0xc4, 16, false);
      else
        emitCompactImmediate(MI, Out, 0xc4, 16, false);
      return;
    case AVM::ADDIS8:
      emitCompactImmediate(MI, Out, 0xc8, 8, true);
      return;
    case AVM::CMPIS8:
      emitCompactImmediate(MI, Out, 0xcc, 8, true);
      return;
    case AVM::COLDLDI8:
      if (MI.getOperand(1).isExpr())
        emitLoadableImmediate(MI, Out, Fixups, 0x00, 8, true);
      else
        emitColdImmediate(MI, Out, 0x00, 8, false);
      return;
    case AVM::COLDLDI16:
      if (MI.getOperand(1).isExpr())
        emitLoadableImmediate(MI, Out, Fixups, 0x04, 16, true);
      else
        emitColdImmediate(MI, Out, 0x04, 16, false);
      return;
    case AVM::COLDADDIS8:
      emitColdImmediate(MI, Out, 0x08, 8, true);
      return;
    case AVM::COLDCMPIS8:
      emitColdImmediate(MI, Out, 0x0c, 8, true);
      return;
    case AVM::LEASP:
      emitStackU8(MI, Out, 0x10);
      return;
    case AVM::LEASP_INDEX:
      emitIndexedStackAddress(MI, Out);
      return;
    case AVM::LDSP8U:
      emitStackU8(MI, Out, 0x18);
      return;
    case AVM::LDSP8S:
      emitStackU8(MI, Out, 0x20);
      return;
    case AVM::STSP8:
      emitStackU8(MI, Out, 0x28, true);
      return;
    case AVM::LDSP16:
      emitStackU8(MI, Out, 0x30);
      return;
    case AVM::STSP16:
      emitStackU8(MI, Out, 0x38, true);
      return;
    case AVM::LDSP32:
      emitStackU8(MI, Out, 0x78);
      return;
    case AVM::STSP32:
      emitStackU8(MI, Out, 0x7c, true);
      return;
    case AVM::LDSP16_COMPACT:
      emitCompactStackWord(MI, Out, false);
      return;
    case AVM::STSP16_COMPACT:
      emitCompactStackWord(MI, Out, true);
      return;
    case AVM::PROGPTR:
      emitProgPtr(MI, Out, Fixups);
      return;
    case AVM::CMP32:
      emitCold32(MI, Out, 0x69, true, false);
      return;
    case AVM::LD32:
      emitCold32(MI, Out, 0x6a, false, false);
      return;
    case AVM::ST32:
      emitCold32(MI, Out, 0x6b, false, true);
      return;
    case AVM::GPLD8U_POST:
      emitGeneralPointerPost(MI, Out, 0x6c, false, false);
      return;
    case AVM::GPLD16_POST:
      emitGeneralPointerPost(MI, Out, 0x6c, true, false);
      return;
    case AVM::GPST8_POST:
      emitGeneralPointerPost(MI, Out, 0x6d, false, true);
      return;
    case AVM::GPST16_POST:
      emitGeneralPointerPost(MI, Out, 0x6d, true, true);
      return;
    case AVM::DPLD8U:
      emitDisplacedData(MI, Out, false, false);
      return;
    case AVM::DPLD16:
      emitDisplacedData(MI, Out, true, false);
      return;
    case AVM::DPST8:
      emitDisplacedData(MI, Out, false, true);
      return;
    case AVM::DPST16:
      emitDisplacedData(MI, Out, true, true);
      return;
    case AVM::JMP8:
      emitRel8(MI, Out, Fixups, Encoding::Jump8);
      return;
    case AVM::CALL8:
      emitRel8(MI, Out, Fixups, Encoding::Call8);
      return;
    case AVM::ADJSP:
      emitSigned8(MI, Out, Encoding::AdjustSP);
      return;
    case AVM::SYS:
      emitService(MI, Out);
      return;
    case AVM::JMP16:
      emitRel16(MI, Out, Fixups, Encoding::Jump16);
      return;
    case AVM::CALL16:
      emitRel16(MI, Out, Fixups, Encoding::Call16);
      return;
    case AVM::JMPF:
      emit8(Out, Encoding::JumpFar);
      emitFarTarget(MI, Out, Fixups);
      return;
    case AVM::CALLF:
      emit8(Out, Encoding::CallFar);
      emitFarTarget(MI, Out, Fixups);
      return;
    case AVM::RELAX_JMP:
    case AVM::RELAX_CALL:
      emitRelaxableTransfer(MI, Out, Fixups);
      return;
    case AVM::JMPP:
      emitProgramPair(MI, Out, Encoding::JumpPair);
      return;
    case AVM::CALLP:
      emitProgramPair(MI, Out, Encoding::CallPair);
      return;
    case AVM::RET:
      emit8(Out, Encoding::Return);
      return;
    case AVM::ENTER:
    case AVM::LEAVE:
      if (MI.getNumOperands() != 1 || !MI.getOperand(0).isImm() ||
          !isUInt<8>(MI.getOperand(0).getImm()))
        return error(MI, "expected an unsigned 8-bit frame size");
      emit8(Out, Encoding::DataPage);
      emit8(Out, MI.getOpcode() == AVM::ENTER ? 0x6e : 0x6f);
      emit8(Out, MI.getOperand(0).getImm());
      return;
    default:
      error(MI, "unsupported AVM MC opcode");
      return;
    }
  }
};

} // namespace

MCCodeEmitter *llvm::createAVMMCCodeEmitter(const MCInstrInfo &,
                                            MCContext &Ctx) {
  return new AVMMCCodeEmitter(Ctx);
}
