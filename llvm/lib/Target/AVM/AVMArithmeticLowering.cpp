//===- AVMArithmeticLowering.cpp - AVM arithmetic lowering ----------------===//

#include "AVMISelLowering.h"

#include "AVMCostModel.h"
#include "AVMISelLoweringUtils.h"
#include "AVMMachineFunctionInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/IR/IntrinsicsAVM.h"
#include "llvm/IR/RuntimeLibcalls.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/MathExtras.h"
#include <algorithm>
#include <iterator>
#include <utility>

using namespace llvm;

// Keep word construction visible to legalization. Rebuilding a pair with wide
// extensions and ORs hides zero halves and forces register-pair temporaries for
// byte packing, masks, and constant shifts.
SDValue AVM::getI32Word(SDValue Value, unsigned Index, const SDLoc &DL,
                        SelectionDAG &DAG) {
  assert(Value.getValueType() == MVT::i32 && Index < 2 && "expected i32 word");
  if (Value.getOpcode() == ISD::AssertZext ||
      Value.getOpcode() == ISD::AssertSext) {
    unsigned Bits =
        cast<VTSDNode>(Value.getOperand(1))->getVT().getSizeInBits();
    if (Bits <= 16 * Index) {
      if (Value.getOpcode() == ISD::AssertZext)
        return DAG.getConstant(0, DL, MVT::i16);
      return DAG.getNode(ISD::SRA, DL, MVT::i16,
                         getI32Word(Value.getOperand(0), 0, DL, DAG),
                         DAG.getConstant(15, DL, MVT::i16));
    }
    SDValue Word = getI32Word(Value.getOperand(0), Index, DL, DAG);
    if (Bits >= 16 * (Index + 1))
      return Word;
    EVT NarrowVT = EVT::getIntegerVT(*DAG.getContext(), Bits - 16 * Index);
    return DAG.getNode(Value.getOpcode(), DL, MVT::i16, Word,
                       DAG.getValueType(NarrowVT));
  }
  if (Value.getOpcode() == ISD::BUILD_PAIR)
    return Value.getOperand(Index);
  if (Value.getOpcode() == AVMISD::BUILD_HI16)
    return Index ? Value.getOperand(0) : DAG.getConstant(0, DL, MVT::i16);
  if (Value.getOpcode() == ISD::SIGN_EXTEND_INREG) {
    unsigned Bits =
        cast<VTSDNode>(Value.getOperand(1))->getVT().getSizeInBits();
    if (Bits <= 16 * Index)
      return DAG.getNode(ISD::SRA, DL, MVT::i16, getI32Word(Value, 0, DL, DAG),
                         DAG.getConstant(15, DL, MVT::i16));
    SDValue Word = getI32Word(Value.getOperand(0), Index, DL, DAG);
    if (Bits >= 16 * (Index + 1))
      return Word;
    EVT NarrowVT = EVT::getIntegerVT(*DAG.getContext(), Bits - 16 * Index);
    return DAG.getNode(ISD::SIGN_EXTEND_INREG, DL, MVT::i16, Word,
                       DAG.getValueType(NarrowVT));
  }
  if (ISD::isBitwiseLogicOp(Value.getOpcode()) && Value.hasOneUse())
    return DAG.getNode(Value.getOpcode(), DL, MVT::i16,
                       getI32Word(Value.getOperand(0), Index, DL, DAG),
                       getI32Word(Value.getOperand(1), Index, DL, DAG));
  if (const auto *C = dyn_cast<ConstantSDNode>(Value))
    return DAG.getConstant((C->getZExtValue() >> (16 * Index)) & 0xffff, DL,
                           MVT::i16);

  if ((Value.getOpcode() == ISD::ZERO_EXTEND ||
       Value.getOpcode() == ISD::SIGN_EXTEND ||
       Value.getOpcode() == ISD::ANY_EXTEND) &&
      Value.getOperand(0).getValueSizeInBits() <= 16) {
    SDValue Low =
        DAG.getNode(Value.getOpcode(), DL, MVT::i16, Value.getOperand(0));
    if (!Index)
      return Low;
    return Value.getOpcode() == ISD::SIGN_EXTEND
               ? DAG.getNode(ISD::SRA, DL, MVT::i16, Low,
                             DAG.getConstant(15, DL, MVT::i16))
               : DAG.getConstant(0, DL, MVT::i16);
  }

  KnownBits Known = DAG.computeKnownBits(Value).extractBits(16, 16 * Index);
  if (Known.isConstant())
    return DAG.getConstant(Known.getConstant(), DL, MVT::i16);
  return DAG.getNode(ISD::EXTRACT_ELEMENT, DL, MVT::i16, Value,
                     DAG.getConstant(Index, DL, MVT::i16));
}

static std::pair<SDValue, SDValue> getI32Words(SDValue Value, const SDLoc &DL,
                                               SelectionDAG &DAG) {
  return {AVM::getI32Word(Value, 0, DL, DAG),
          AVM::getI32Word(Value, 1, DL, DAG)};
}

SDValue AVMTargetLowering::BuildI32FromWords(SDValue Low, SDValue High,
                                             const SDLoc &DL,
                                             SelectionDAG &DAG) const {
  assert(Low.getValueType() == MVT::i16 && High.getValueType() == MVT::i16 &&
         "expected i16 words");

  if (isNullConstant(Low))
    return DAG.getNode(AVMISD::BUILD_HI16, DL, MVT::i32, High);
  if (isNullConstant(High))
    return DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i32, Low);
  if (High.getOpcode() == ISD::SRA && High.getOperand(0) == Low)
    if (const auto *Count = dyn_cast<ConstantSDNode>(High.getOperand(1));
        Count && Count->getZExtValue() == 15)
      return DAG.getNode(ISD::SIGN_EXTEND, DL, MVT::i32, Low);
  return DAG.getNode(ISD::BUILD_PAIR, DL, MVT::i32, Low, High);
}

SDValue AVMTargetLowering::LowerI32Bitwise(SDValue Op,
                                           SelectionDAG &DAG) const {
  SDLoc DL(Op);
  // A full-width bitwise operation is already two native operations tied to
  // one pair. Splitting is useful when packing exposes an identity operation
  // in at least one word; otherwise it needlessly separates the live ranges.
  if (Op.getOpcode() == ISD::AND) {
    KnownBits Known = DAG.computeKnownBits(Op);
    if (!Known.Zero.getLoBits(16).isAllOnes() &&
        !Known.Zero.getHiBits(16).isAllOnes())
      return Op;
  }
  auto [LeftLow, LeftHigh] = getI32Words(Op.getOperand(0), DL, DAG);
  auto [RightLow, RightHigh] = getI32Words(Op.getOperand(1), DL, DAG);
  if (Op.getOpcode() == ISD::OR && !isNullConstant(LeftLow) &&
      !isNullConstant(LeftHigh) && !isNullConstant(RightLow) &&
      !isNullConstant(RightHigh))
    return Op;
  SDValue Low = DAG.getNode(Op.getOpcode(), DL, MVT::i16, LeftLow, RightLow);
  SDValue High = DAG.getNode(Op.getOpcode(), DL, MVT::i16, LeftHigh, RightHigh);
  return BuildI32FromWords(Low, High, DL, DAG);
}

SDValue AVMTargetLowering::LowerI32Rotate(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue Value = Op.getOperand(0);
  SDValue Count = Op.getOperand(1);
  bool IsLeft = Op.getOpcode() == ISD::ROTL;
  if (const auto *C = dyn_cast<ConstantSDNode>(Count)) {
    // Keep constant rotations in native code through the constant-shift
    // lowering, including a pure word exchange for a rotation by 16.
    unsigned Amount = C->getZExtValue() & 31;
    if (!Amount)
      return Value;
    if (!IsLeft)
      Amount = 32 - Amount;
    SDValue Left = DAG.getNode(ISD::SHL, DL, MVT::i32, Value,
                               DAG.getConstant(Amount, DL, MVT::i16));
    SDValue Right = DAG.getNode(ISD::SRL, DL, MVT::i32, Value,
                                DAG.getConstant(32 - Amount, DL, MVT::i16));
    return DAG.getNode(ISD::OR, DL, MVT::i32, Left, Right);
  }

  // Rotation only depends on the low five count bits. The target helpers
  // accept a native word count and normalize it modulo 32 themselves.
  Count = DAG.getZExtOrTrunc(Count, DL, MVT::i16);
  ArgListTy Args;
  for (SDValue Arg : {Value, Count}) {
    ArgListEntry Entry(Arg,
                       Arg.getValueType().getTypeForEVT(*DAG.getContext()));
    Entry.IsZExt = true;
    Args.push_back(Entry);
  }
  SDValue Callee =
      DAG.getExternalSymbol(IsLeft ? "__avm_rotlsi3" : "__avm_rotrsi3",
                            getPointerTy(DAG.getDataLayout()));
  CallLoweringInfo CLI(DAG);
  CLI.setDebugLoc(DL)
      .setChain(DAG.getEntryNode())
      .setLibCallee(CallingConv::C, Type::getInt32Ty(*DAG.getContext()), Callee,
                    std::move(Args))
      .setZExtResult(true);
  return LowerCallTo(CLI).first;
}

SDValue AVMTargetLowering::LowerI32Shift(SDValue Op, SelectionDAG &DAG) const {
  assert(Op.getValueType() == MVT::i32 && "expected i32 shift");

  SDLoc DL(Op);
  SDValue Value = Op.getOperand(0);
  const auto *CountNode = dyn_cast<ConstantSDNode>(Op.getOperand(1));
  auto EmitLibCall = [&]() {
    RTLIB::Libcall LC = Op.getOpcode() == ISD::SHL   ? RTLIB::SHL_I32
                        : Op.getOpcode() == ISD::SRL ? RTLIB::SRL_I32
                                                     : RTLIB::SRA_I32;
    MakeLibCallOptions CallOptions;
    // DAG shift counts use the target's preferred shift type, which need not
    // match the runtime ABI. The i32 helpers take a full uint32_t count.
    SDValue Count = DAG.getZExtOrTrunc(Op.getOperand(1), DL, MVT::i32);
    SDValue Ops[] = {Value, Count};
    return makeLibCall(DAG, LC, MVT::i32, Ops, CallOptions, DL).first;
  };

  if (!CountNode) {
    KnownBits KnownCount = DAG.computeKnownBits(Op.getOperand(1));
    // An ordinary LLVM shift by 32 or more is poison. Bit 4 selects the
    // source word and bits 0-3 select the shift within it, so higher bits
    // cannot affect a defined result. Keep the original full count on
    // the helper path, including for shifts introduced by legalization.
    if (!KnownCount.getMaxValue().ult(32)) {
      MachineFunction &MF = DAG.getMachineFunction();
      if (DAG.getOptLevel() == CodeGenOptLevel::None ||
          MF.getFunction().hasOptSize() ||
          !MF.getInfo<AVMMachineFunctionInfo>()->shouldInlineVariableShifts(
              MF.getFunction()))
        return EmitLibCall();
    }
    bool SmallOnly = KnownCount.getMaxValue().ult(16);
    bool LargeOnly = KnownCount.getMinValue().uge(16);
    SDValue Count = DAG.getZExtOrTrunc(Op.getOperand(1), DL, MVT::i16);
    SDValue WordCount = SmallOnly
                            ? Count
                            : DAG.getNode(ISD::AND, DL, MVT::i16, Count,
                                          DAG.getConstant(15, DL, MVT::i16));
    auto [Low, High] = getI32Words(Value, DL, DAG);
    SDValue Zero = DAG.getConstant(0, DL, MVT::i16);
    bool IsLeft = Op.getOpcode() == ISD::SHL;
    bool IsArithmetic = Op.getOpcode() == ISD::SRA;
    SDValue Sign = IsArithmetic ? DAG.getNode(ISD::SRA, DL, MVT::i16, High,
                                              DAG.getConstant(15, DL, MVT::i16))
                                : Zero;
    SDValue WordBit;
    if (!SmallOnly && !LargeOnly)
      WordBit = DAG.getNode(ISD::AND, DL, MVT::i16, Count,
                            DAG.getConstant(16, DL, MVT::i16));
    if (IsArithmetic && DAG.ComputeNumSignBits(Value) >= 17) {
      // A sign-extended word needs no cross-word carry. Counts >= 16 leave
      // only its sign, while smaller counts use one native arithmetic shift.
      SDValue Word = LargeOnly
                         ? Sign
                         : DAG.getNode(ISD::SRA, DL, MVT::i16, Low, WordCount);
      if (!SmallOnly && !LargeOnly)
        Word = DAG.getSelectCC(DL, WordBit, Zero, Sign, Word, ISD::SETNE);
      return DAG.getNode(ISD::SIGN_EXTEND, DL, MVT::i32, Word);
    }
    // The word which survives a count >= 16 is also one of the words needed
    // for a count < 16, so a range crossing 16 shares this shift.
    SDValue Shifted = DAG.getNode(IsLeft         ? ISD::SHL
                                  : IsArithmetic ? ISD::SRA
                                                 : ISD::SRL,
                                  DL, MVT::i16, IsLeft ? Low : High, WordCount);
    SDValue LargeLow = IsLeft ? Zero : Shifted;
    SDValue LargeHigh = IsLeft ? Shifted : Sign;
    if (LargeOnly)
      return BuildI32FromWords(LargeLow, LargeHigh, DL, DAG);

    unsigned CarryOpcode = IsLeft ? ISD::SRL : ISD::SHL;
    SDValue CarryInput = IsLeft ? Low : High;
    SDValue CarryCount;
    if (DAG.isKnownNeverZero(WordCount)) {
      CarryCount = DAG.getNode(ISD::SUB, DL, MVT::i16,
                               DAG.getConstant(16, DL, MVT::i16), WordCount);
    } else {
      // LLVM i16 shifts cannot express a count of 16, and AVM masks counts
      // modulo 16. Split off one bit to make a zero count produce zero carry:
      // (low >> 1) >> (15-n), or (high << 1) << (15-n) for right shifts.
      CarryInput = DAG.getNode(CarryOpcode, DL, MVT::i16, CarryInput,
                               DAG.getConstant(1, DL, MVT::i16));
      CarryCount = DAG.getNode(ISD::XOR, DL, MVT::i16, WordCount,
                               DAG.getConstant(15, DL, MVT::i16));
    }
    SDValue Carry =
        DAG.getNode(CarryOpcode, DL, MVT::i16, CarryInput, CarryCount);
    SDValue Other = DAG.getNode(IsLeft ? ISD::SHL : ISD::SRL, DL, MVT::i16,
                                IsLeft ? High : Low, WordCount);
    Other = DAG.getNode(ISD::OR, DL, MVT::i16, Other, Carry);
    SDValue SmallLow = IsLeft ? Shifted : Other;
    SDValue SmallHigh = IsLeft ? Other : Shifted;
    if (SmallOnly)
      return BuildI32FromWords(SmallLow, SmallHigh, DL, DAG);

    SDValue NewLow =
        DAG.getSelectCC(DL, WordBit, Zero, LargeLow, SmallLow, ISD::SETNE);
    SDValue NewHigh =
        DAG.getSelectCC(DL, WordBit, Zero, LargeHigh, SmallHigh, ISD::SETNE);
    return BuildI32FromWords(NewLow, NewHigh, DL, DAG);
  }

  uint64_t Count = CountNode->getZExtValue();
  if (Count >= 32)
    return EmitLibCall();
  if (Count == 0)
    return Value;
  if (Op.getOpcode() == ISD::SHL && Count == 1)
    return DAG.getNode(ISD::ADD, DL, MVT::i32, Value, Value);
  if (Op.getOpcode() == ISD::SRL && Count == 1)
    return DAG.getNode(AVMISD::LSR32_1, DL, MVT::i32, Value);
  if (Op.getOpcode() == ISD::SRA && Count == 1)
    return DAG.getNode(AVMISD::SRA32_1, DL, MVT::i32, Value);

  auto [Low, High] = getI32Words(Value, DL, DAG);
  if (Value.getOpcode() != ISD::BUILD_PAIR &&
      Value.getOpcode() != AVMISD::BUILD_HI16 &&
      Value.getOpcode() != ISD::ZERO_EXTEND &&
      Value.getOpcode() != ISD::SIGN_EXTEND &&
      Value.getOpcode() != ISD::ANY_EXTEND) {
    // An opaque full-width input benefits from the native pair carrier. Keep
    // exposed or known-zero words scalar, as needed for aggregate packing.
    KnownBits Known = DAG.computeKnownBits(Value);
    if (!Known.Zero.getLoBits(16).isAllOnes() &&
        !Known.Zero.getHiBits(16).isAllOnes()) {
      if (Count == 16 && Op.getOpcode() == ISD::SRA)
        return DAG.getNode(AVMISD::SRA32_16, DL, MVT::i32, Value);
      High = DAG.getNode(ISD::TRUNCATE, DL, MVT::i16,
                         DAG.getNode(AVMISD::SRL32_16, DL, MVT::i32, Value));
    }
  }

  auto ShiftCount = [&](uint64_t Amount) {
    return DAG.getConstant(Amount, DL, MVT::i16);
  };

  if (Count < 16) {
    SDValue NewLow;
    SDValue NewHigh;
    if (Op.getOpcode() == ISD::SHL) {
      NewLow = DAG.getNode(ISD::SHL, DL, MVT::i16, Low, ShiftCount(Count));
      SDValue Carry =
          DAG.getNode(ISD::SRL, DL, MVT::i16, Low, ShiftCount(16 - Count));
      SDValue Shifted =
          DAG.getNode(ISD::SHL, DL, MVT::i16, High, ShiftCount(Count));
      NewHigh = DAG.getNode(ISD::OR, DL, MVT::i16, Shifted, Carry);
    } else {
      SDValue ShiftedLow =
          DAG.getNode(ISD::SRL, DL, MVT::i16, Low, ShiftCount(Count));
      SDValue Carry =
          DAG.getNode(ISD::SHL, DL, MVT::i16, High, ShiftCount(16 - Count));
      NewLow = DAG.getNode(ISD::OR, DL, MVT::i16, ShiftedLow, Carry);
      NewHigh = DAG.getNode(Op.getOpcode() == ISD::SRL ? ISD::SRL : ISD::SRA,
                            DL, MVT::i16, High, ShiftCount(Count));
    }
    return BuildI32FromWords(NewLow, NewHigh, DL, DAG);
  }

  if (Count == 16) {
    SDValue Zero = DAG.getConstant(0, DL, MVT::i16);
    if (Op.getOpcode() == ISD::SHL)
      return BuildI32FromWords(Zero, Low, DL, DAG);
    SDValue Sign =
        Op.getOpcode() == ISD::SRA
            ? DAG.getNode(ISD::SRA, DL, MVT::i16, High, ShiftCount(15))
            : Zero;
    return BuildI32FromWords(High, Sign, DL, DAG);
  }

  uint64_t WordCount = Count - 16;
  if (Op.getOpcode() == ISD::SHL) {
    SDValue NewHigh =
        DAG.getNode(ISD::SHL, DL, MVT::i16, Low, ShiftCount(WordCount));
    return BuildI32FromWords(DAG.getConstant(0, DL, MVT::i16), NewHigh, DL,
                             DAG);
  }
  if (Op.getOpcode() == ISD::SRL) {
    SDValue NewLow =
        DAG.getNode(ISD::SRL, DL, MVT::i16, High, ShiftCount(WordCount));
    return BuildI32FromWords(NewLow, DAG.getConstant(0, DL, MVT::i16), DL, DAG);
  }

  SDValue NewLow =
      DAG.getNode(ISD::SRA, DL, MVT::i16, High, ShiftCount(WordCount));
  SDValue Sign = DAG.getNode(ISD::SRA, DL, MVT::i16, High, ShiftCount(15));
  return BuildI32FromWords(NewLow, Sign, DL, DAG);
}

bool AVMTargetLowering::decomposeMulByConstant(LLVMContext &, EVT VT,
                                               SDValue C) const {
  if (VT != MVT::i16)
    return false;
  const auto *Constant = dyn_cast<ConstantSDNode>(C);
  if (!Constant)
    return false;

  // The generic DAG combiner can turn 2^N +/- 1 into a shift and an add/sub.
  // Count the extra copy needed to retain the original operand, as well as the
  // immediate materialization that a MUL16 would require. A small margin
  // accounts for the extra live value introduced by the decomposition.
  uint64_t Multiplier = Constant->getZExtValue();
  if (Multiplier < 3 || Multiplier == 5 || Multiplier > INT16_MAX)
    return false;
  bool IsAdd = isPowerOf2_64(Multiplier - 1);
  if (!IsAdd && !isPowerOf2_64(Multiplier + 1))
    return false;
  unsigned Shift = Log2_64(IsAdd ? Multiplier - 1 : Multiplier + 1);
  if (Shift >= 16)
    return false;

  using AVM::AVMCostKind;
  unsigned MultiplyCycles =
      AVM::getFixedCycles(Multiplier <= UINT8_MAX ? AVMCostKind::Ldi8Upper
                                                  : AVMCostKind::Ldi16Upper) +
      AVM::getFixedCycles(AVMCostKind::Mul16);
  unsigned ShiftCycles =
      Shift <= 3 ? Shift * AVM::getFixedCycles(AVMCostKind::AddUpper)
                 : AVM::getShiftCycles(AVMCostKind::Lsl16I, Shift);
  unsigned DecomposedCycles =
      AVM::getFixedCycles(AVMCostKind::MovUpper) + ShiftCycles +
      AVM::getFixedCycles(IsAdd ? AVMCostKind::AddUpper
                                : AVMCostKind::SubUpper);
  return DecomposedCycles + 10 <= MultiplyCycles;
}

static SDValue lowerI32ConstantMultiply(SDValue Op, SelectionDAG &DAG) {
  SDValue Value = Op.getOperand(0);
  const auto *Constant = dyn_cast<ConstantSDNode>(Op.getOperand(1));
  if (!Constant) {
    Constant = dyn_cast<ConstantSDNode>(Value);
    Value = Op.getOperand(1);
  }
  if (!Constant)
    return SDValue();

  // Work modulo 2^32, including negative constants and INT32_MIN. Preserve
  // native narrow products in the DAG combine; this is the fallback before
  // choosing either of the full-product runtime helpers.
  int64_t Signed = Constant->getSExtValue();
  uint64_t Magnitude = Signed < 0 ? -Signed : Signed;
  if (!Magnitude)
    return DAG.getConstant(0, SDLoc(Op), MVT::i32);
  bool IsPower = isPowerOf2_64(Magnitude);
  bool IsAdd = !IsPower && isPowerOf2_64(Magnitude - 1);
  if (!IsPower && !IsAdd && !isPowerOf2_64(Magnitude + 1))
    return SDValue();
  unsigned Shift = Log2_64(IsPower ? Magnitude
                           : IsAdd ? Magnitude - 1
                                   : Magnitude + 1);
  if (Shift >= 32)
    return SDValue();

  using AVM::AVMCostKind;
  auto Cost = AVM::getFixedCycles;
  bool OptSize = DAG.getMachineFunction().getFunction().hasOptSize();
  auto WordShiftCost = [&](unsigned Count) {
    if (!Count)
      return 0U;
    return !OptSize && Count <= 3
               ? Count * Cost(AVMCostKind::AddUpper)
               : AVM::getShiftCycles(AVMCostKind::Lsl16I, Count);
  };
  // Match LowerI32Shift's word shifts, carry merge, and word transfers.
  // Charge copies conservatively, since allocation may place words outside
  // the upper registers. Repeated ADD32s often win for small shift counts.
  unsigned NativeShiftCost = 0;
  if (Shift && Shift < 16)
    NativeShiftCost = 2 * WordShiftCost(Shift) +
                      AVM::getShiftCycles(AVMCostKind::Lsr16I, 16 - Shift) +
                      Cost(AVMCostKind::OrFull) +
                      2 * Cost(AVMCostKind::MovFull);
  else if (Shift >= 16)
    NativeShiftCost = WordShiftCost(Shift - 16) +
                      2 * Cost(AVMCostKind::MovFull) +
                      Cost(AVMCostKind::ClrUpper);
  unsigned DoubleCost = Shift * Cost(AVMCostKind::Add32);
  bool UseDoubles = DoubleCost <= NativeShiftCost;
  unsigned Cycles = std::min(DoubleCost, NativeShiftCost);
  if (!IsPower)
    Cycles += Cost(AVMCostKind::Mov32Full) +
              Cost(IsAdd ? AVMCostKind::Add32 : AVMCostKind::Sub32);
  // -(2^N - 1) is x - (x << N); the other negative forms need a negation.
  bool Negate = Signed < 0 && (IsPower || IsAdd);
  if (Negate)
    Cycles += 2 * Cost(AVMCostKind::ClrUpper) + Cost(AVMCostKind::Sub32);

  // Use only the call/return overhead as a budget, excluding the helper body
  // and argument setup. This deliberately limits code growth and live ranges.
  if (Cycles > Cost(AVMCostKind::Call8) + Cost(AVMCostKind::Ret))
    return SDValue();

  SDLoc DL(Op);
  SDValue Scaled = Value;
  if (UseDoubles) {
    for (unsigned I = 0; I != Shift; ++I)
      Scaled = DAG.getNode(ISD::ADD, DL, MVT::i32, Scaled, Scaled);
  } else {
    Scaled = DAG.getNode(ISD::SHL, DL, MVT::i32, Value,
                         DAG.getConstant(Shift, DL, MVT::i16));
  }
  if (!IsPower) {
    if (IsAdd)
      Scaled = DAG.getNode(ISD::ADD, DL, MVT::i32, Scaled, Value);
    else if (Signed < 0)
      Scaled = DAG.getNode(ISD::SUB, DL, MVT::i32, Value, Scaled);
    else
      Scaled = DAG.getNode(ISD::SUB, DL, MVT::i32, Scaled, Value);
  }
  return Negate ? DAG.getNode(ISD::SUB, DL, MVT::i32,
                              DAG.getConstant(0, DL, MVT::i32), Scaled)
                : Scaled;
}

SDValue AVMTargetLowering::LowerI32Multiply(SDValue Op,
                                            SelectionDAG &DAG) const {
  if (SDValue Scaled = lowerI32ConstantMultiply(Op, DAG))
    return Scaled;

  SDLoc DL(Op);
  SDValue LHS = Op.getOperand(0), RHS = Op.getOperand(1);
  // Select by the operands' value ranges, including masks and extending
  // loads. The full product can exceed a word even though both inputs fit.
  bool IsUnsigned = DAG.computeKnownBits(LHS).getMaxValue().ule(UINT16_MAX) &&
                    DAG.computeKnownBits(RHS).getMaxValue().ule(UINT16_MAX);
  bool IsSigned =
      DAG.ComputeNumSignBits(LHS) >= 17 && DAG.ComputeNumSignBits(RHS) >= 17;
  if (IsUnsigned || IsSigned)
    return LowerI16FullMultiply(AVM::getI32Word(LHS, 0, DL, DAG),
                                AVM::getI32Word(RHS, 0, DL, DAG), !IsUnsigned,
                                DL, DAG);

  MakeLibCallOptions CallOptions;
  SDValue Ops[] = {LHS, RHS};
  return makeLibCall(DAG, RTLIB::MUL_I32, MVT::i32, Ops, CallOptions, DL).first;
}

SDValue AVMTargetLowering::LowerI16FullMultiply(SDValue LHS, SDValue RHS,
                                                bool IsSigned, const SDLoc &DL,
                                                SelectionDAG &DAG) const {
  assert(LHS.getValueType() == MVT::i16 && RHS.getValueType() == MVT::i16 &&
         "expected i16 multiply operands");

  ArgListTy Args;
  for (SDValue Arg : {LHS, RHS}) {
    ArgListEntry Entry(Arg, Type::getInt16Ty(*DAG.getContext()));
    Entry.IsSExt = IsSigned;
    Entry.IsZExt = !IsSigned;
    Args.push_back(Entry);
  }
  SDValue Callee =
      DAG.getExternalSymbol(IsSigned ? "__avm_mulhisi3" : "__avm_umulhisi3",
                            getPointerTy(DAG.getDataLayout()));
  CallLoweringInfo CLI(DAG);
  CLI.setDebugLoc(DL)
      .setChain(DAG.getEntryNode())
      .setLibCallee(CallingConv::C, Type::getInt32Ty(*DAG.getContext()), Callee,
                    std::move(Args));
  return LowerCallTo(CLI).first;
}

SDValue AVMTargetLowering::LowerMULH(SDValue Op, SelectionDAG &DAG) const {
  assert((Op.getOpcode() == ISD::MULHU || Op.getOpcode() == ISD::MULHS) &&
         Op.getValueType() == MVT::i16 &&
         "unexpected AVM multiply-high operation");

  SDLoc DL(Op);
  bool IsSigned = Op.getOpcode() == ISD::MULHS;

  SDValue Product = LowerI16FullMultiply(Op.getOperand(0), Op.getOperand(1),
                                         IsSigned, DL, DAG);

  SDValue High = DAG.getNode(AVMISD::SRL32_16, DL, MVT::i32, Product);

  return DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, High);
}

SDValue AVMTargetLowering::LowerMUL_LOHI(SDValue Op, SelectionDAG &DAG) const {
  assert(
      (Op.getOpcode() == ISD::UMUL_LOHI || Op.getOpcode() == ISD::SMUL_LOHI) &&
      Op.getValueType() == MVT::i16 &&
      "unexpected AVM multiply low/high operation");

  SDLoc DL(Op);
  bool IsSigned = Op.getOpcode() == ISD::SMUL_LOHI;

  SDValue Product = LowerI16FullMultiply(Op.getOperand(0), Op.getOperand(1),
                                         IsSigned, DL, DAG);

  SDValue Low = DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, Product);

  SDValue ShiftedHigh = DAG.getNode(AVMISD::SRL32_16, DL, MVT::i32, Product);
  SDValue High = DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, ShiftedHigh);

  return DAG.getMergeValues({Low, High}, DL);
}

SDValue AVMTargetLowering::LowerCTTZ(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  if (Op.getValueType() == MVT::i16) {
    // U16TOF is exact for every unsigned word. Isolate the lowest set bit
    // and read its binary32 exponent instead of expanding a population count
    // into several dozen integer instructions. No rounding mode can affect
    // these exact powers of two, and AVM FP operations have no exceptions.
    SDValue Value = Op.getOperand(0);
    SDValue Lowest = DAG.getNode(ISD::AND, DL, MVT::i16, Value,
                                 DAG.getNegative(Value, DL, MVT::i16));
    SDValue Float = DAG.getNode(ISD::UINT_TO_FP, DL, MVT::f32, Lowest);
    SDValue Bits = DAG.getNode(ISD::BITCAST, DL, MVT::i32, Float);
    SDValue Exponent =
        DAG.getNode(ISD::SRL, DL, MVT::i16, AVM::getI32Word(Bits, 1, DL, DAG),
                    DAG.getConstant(7, DL, MVT::i16));
    SDValue Count = DAG.getNode(ISD::SUB, DL, MVT::i16, Exponent,
                                DAG.getConstant(127, DL, MVT::i16));
    if (Op.getOpcode() == ISD::CTTZ_ZERO_POISON || DAG.isKnownNeverZero(Value))
      return Count;
    SDValue IsZero = DAG.getSetCC(DL, MVT::i1, Value,
                                  DAG.getConstant(0, DL, MVT::i16), ISD::SETEQ);
    return DAG.getSelect(DL, MVT::i16, IsZero,
                         DAG.getConstant(16, DL, MVT::i16), Count);
  }
  SDValue Low = AVM::getI32Word(Op.getOperand(0), 0, DL, DAG);
  SDValue High = AVM::getI32Word(Op.getOperand(0), 1, DL, DAG);
  // The low-word count is ignored when that word is zero.
  SDValue LowCount = DAG.getNode(ISD::CTTZ_ZERO_POISON, DL, MVT::i16, Low);
  SDValue HighCount = DAG.getNode(Op.getOpcode(), DL, MVT::i16, High);
  SDValue HighCountPlusWord = DAG.getNode(ISD::ADD, DL, MVT::i16, HighCount,
                                          DAG.getConstant(16, DL, MVT::i16));
  SDValue LowIsZero = DAG.getSetCC(
      DL, MVT::i1, Low, DAG.getConstant(0, DL, MVT::i16), ISD::SETEQ);
  SDValue Count = DAG.getNode(ISD::SELECT, DL, MVT::i16, LowIsZero,
                              HighCountPlusWord, LowCount);
  return DAG.getNode(ISD::ZERO_EXTEND, DL, Op.getValueType(), Count);
}

SDValue AVMTargetLowering::LowerCTLZ(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  if (Op.getValueType() == MVT::i16) {
    // All unsigned words are exactly representable in binary32, so its
    // exponent gives the highest set bit without integer bit propagation.
    SDValue Value = Op.getOperand(0);
    SDValue Float = DAG.getNode(ISD::UINT_TO_FP, DL, MVT::f32, Value);
    SDValue Bits = DAG.getNode(ISD::BITCAST, DL, MVT::i32, Float);
    SDValue Exponent =
        DAG.getNode(ISD::SRL, DL, MVT::i16, AVM::getI32Word(Bits, 1, DL, DAG),
                    DAG.getConstant(7, DL, MVT::i16));
    SDValue Count = DAG.getNode(ISD::SUB, DL, MVT::i16,
                                DAG.getConstant(142, DL, MVT::i16), Exponent);
    if (Op.getOpcode() == ISD::CTLZ_ZERO_POISON || DAG.isKnownNeverZero(Value))
      return Count;
    SDValue IsZero = DAG.getSetCC(DL, MVT::i1, Value,
                                  DAG.getConstant(0, DL, MVT::i16), ISD::SETEQ);
    return DAG.getSelect(DL, MVT::i16, IsZero,
                         DAG.getConstant(16, DL, MVT::i16), Count);
  }
  SDValue Low = AVM::getI32Word(Op.getOperand(0), 0, DL, DAG);
  SDValue High = AVM::getI32Word(Op.getOperand(0), 1, DL, DAG);
  SDValue LowCount = DAG.getNode(Op.getOpcode(), DL, MVT::i16, Low);
  // The high-word count is ignored when that word is zero.
  SDValue HighCount = DAG.getNode(ISD::CTLZ_ZERO_POISON, DL, MVT::i16, High);
  SDValue LowCountPlusWord = DAG.getNode(ISD::ADD, DL, MVT::i16, LowCount,
                                         DAG.getConstant(16, DL, MVT::i16));
  SDValue HighIsZero = DAG.getSetCC(
      DL, MVT::i1, High, DAG.getConstant(0, DL, MVT::i16), ISD::SETEQ);
  SDValue Count = DAG.getNode(ISD::SELECT, DL, MVT::i16, HighIsZero,
                              LowCountPlusWord, HighCount);
  return DAG.getNode(ISD::ZERO_EXTEND, DL, Op.getValueType(), Count);
}

SDValue AVMTargetLowering::LowerStrictFP(SDValue Op, SelectionDAG &DAG) const {
  // AVM supports only nearest-even rounding and no observable exceptions.
  // Dynamic rounding is therefore nearest-even too. Preserve the incoming
  // chain while using the same instructions as ordinary FP operations.
  unsigned Opcode;
  switch (Op.getOpcode()) {
  case ISD::STRICT_FADD:
    Opcode = ISD::FADD;
    break;
  case ISD::STRICT_FSUB:
    Opcode = ISD::FSUB;
    break;
  case ISD::STRICT_FMUL:
    Opcode = ISD::FMUL;
    break;
  case ISD::STRICT_FDIV:
    Opcode = ISD::FDIV;
    break;
  case ISD::STRICT_FSQRT:
    Opcode = ISD::FSQRT;
    break;
  case ISD::STRICT_SINT_TO_FP:
    Opcode = ISD::SINT_TO_FP;
    break;
  case ISD::STRICT_UINT_TO_FP:
    Opcode = ISD::UINT_TO_FP;
    break;
  case ISD::STRICT_FP_TO_SINT:
    Opcode = ISD::FP_TO_SINT;
    break;
  case ISD::STRICT_FP_TO_UINT:
    Opcode = ISD::FP_TO_UINT;
    break;
  default:
    Opcode = ISD::SETCC;
    break;
  }
  SmallVector<SDValue, 3> Operands;
  for (unsigned I = 1; I < Op.getNumOperands(); ++I)
    Operands.push_back(Op.getOperand(I));
  SDValue Result = DAG.getNode(Opcode, SDLoc(Op), Op.getValueType(), Operands);
  return DAG.getMergeValues({Result, Op.getOperand(0)}, SDLoc(Op));
}

SDValue AVMTargetLowering::LowerMathIntrinsic(SDValue Op,
                                              SelectionDAG &DAG) const {
  const char *Name;
  switch (cast<ConstantSDNode>(Op.getOperand(0))->getZExtValue()) {
  case Intrinsic::avm_sinf:
    Name = "sinf";
    break;
  case Intrinsic::avm_cosf:
    Name = "cosf";
    break;
  case Intrinsic::avm_atan2f:
    Name = "atan2f";
    break;
  case Intrinsic::avm_tanf:
    Name = "tanf";
    break;
  case Intrinsic::avm_expf:
    Name = "expf";
    break;
  case Intrinsic::avm_logf:
    Name = "logf";
    break;
  case Intrinsic::avm_log2f:
    Name = "log2f";
    break;
  case Intrinsic::avm_log10f:
    Name = "log10f";
    break;
  case Intrinsic::avm_powf:
    Name = "powf";
    break;
  case Intrinsic::avm_hypotf:
    Name = "hypotf";
    break;
  case Intrinsic::avm_fmodf:
    return DAG.getNode(ISD::FREM, SDLoc(Op), MVT::f32, Op.getOperand(1),
                       Op.getOperand(2));
  default:
    return Op;
  }
  ArgListTy Args;
  for (unsigned I = 1; I != Op.getNumOperands(); ++I)
    Args.emplace_back(Op.getOperand(I), Type::getFloatTy(*DAG.getContext()));
  SDValue Callee =
      DAG.getExternalSymbol(Name, getPointerTy(DAG.getDataLayout()));
  CallLoweringInfo CLI(DAG);
  CLI.setDebugLoc(SDLoc(Op))
      .setChain(DAG.getEntryNode())
      .setLibCallee(CallingConv::C, Type::getFloatTy(*DAG.getContext()), Callee,
                    std::move(Args));
  return LowerCallTo(CLI).first;
}

void AVMTargetLowering::ReplaceNodeResults(SDNode *N,
                                           SmallVectorImpl<SDValue> &Results,
                                           SelectionDAG &DAG) const {
  if (N->getOpcode() == ISD::CTTZ || N->getOpcode() == ISD::CTTZ_ZERO_POISON ||
      N->getOpcode() == ISD::CTLZ || N->getOpcode() == ISD::CTLZ_ZERO_POISON) {
    SDLoc DL(N);
    bool IsTrailing =
        N->getOpcode() == ISD::CTTZ || N->getOpcode() == ISD::CTTZ_ZERO_POISON;
    SDValue Value = N->getOperand(0);
    SDValue Low = DAG.getNode(ISD::EXTRACT_ELEMENT, DL, MVT::i32, Value,
                              DAG.getConstant(0, DL, MVT::i32));
    SDValue High = DAG.getNode(ISD::EXTRACT_ELEMENT, DL, MVT::i32, Value,
                               DAG.getConstant(1, DL, MVT::i32));
    // A zero primary word selects the other word's count, so its zero count
    // need not be defined. Preserve the requested zero semantics in the other
    // word, which supplies the result when the entire input is zero.
    unsigned PrimaryOpcode =
        IsTrailing ? ISD::CTTZ_ZERO_POISON : ISD::CTLZ_ZERO_POISON;
    SDValue LowCount = DAG.getNode(IsTrailing ? PrimaryOpcode : N->getOpcode(),
                                   DL, MVT::i32, Low);
    SDValue HighCount = DAG.getNode(IsTrailing ? N->getOpcode() : PrimaryOpcode,
                                    DL, MVT::i32, High);
    SDValue HighIsZero = DAG.getSetCC(
        DL, MVT::i1, High, DAG.getConstant(0, DL, MVT::i32), ISD::SETEQ);
    SDValue LowIsZero = DAG.getSetCC(
        DL, MVT::i1, Low, DAG.getConstant(0, DL, MVT::i32), ISD::SETEQ);
    SDValue AddWord = IsTrailing ? HighCount : LowCount;
    SDValue CountWithWord = DAG.getNode(ISD::ADD, DL, MVT::i32, AddWord,
                                        DAG.getConstant(32, DL, MVT::i32));
    SDValue UseOtherWord = IsTrailing ? LowIsZero : HighIsZero;
    SDValue PrimaryCount = IsTrailing ? LowCount : HighCount;
    SDValue Count = DAG.getNode(ISD::SELECT, DL, MVT::i32, UseOtherWord,
                                CountWithWord, PrimaryCount);
    Results.push_back(DAG.getZExtOrTrunc(Count, DL, MVT::i64));
    return;
  }

  assert((N->getOpcode() == ISD::UDIVREM || N->getOpcode() == ISD::SDIVREM) &&
         N->getValueType(0) == MVT::i64 && "unexpected custom legalization");
  bool IsSigned = N->getOpcode() == ISD::SDIVREM;
  bool HasQuotient = N->hasAnyUseOfValue(0);
  bool HasRemainder = N->hasAnyUseOfValue(1);
  SDLoc DL(N);
  MakeLibCallOptions CallOptions;
  CallOptions.setIsSigned(IsSigned);
  SmallVector<SDValue, 3> Ops(N->op_values());

  // Type legalization also routes standalone i64 DIV/REM through DIVREM.
  // Keep their existing helpers and avoid an unused stack output argument.
  if (!HasQuotient || !HasRemainder) {
    RTLIB::Libcall LC = HasQuotient
                            ? (IsSigned ? RTLIB::SDIV_I64 : RTLIB::UDIV_I64)
                            : (IsSigned ? RTLIB::SREM_I64 : RTLIB::UREM_I64);
    SDValue Value = makeLibCall(DAG, LC, MVT::i64, Ops, CallOptions, DL).first;
    Results.push_back(HasQuotient ? Value : DAG.getUNDEF(MVT::i64));
    Results.push_back(HasRemainder ? Value : DAG.getUNDEF(MVT::i64));
    return;
  }

  SDValue RemainderPtr = DAG.CreateStackTemporary(MVT::i64);
  Ops.push_back(RemainderPtr);
  // Preserve the pointer's ABI type instead of treating it as an integer.
  Type *IntTy = Type::getInt64Ty(*DAG.getContext());
  Type *ArgTypes[] = {IntTy, IntTy, PointerType::getUnqual(*DAG.getContext())};
  CallOptions.setOpsTypeOverrides(ArgTypes);
  RTLIB::Libcall LC = IsSigned ? RTLIB::SDIVREM_I64 : RTLIB::UDIVREM_I64;
  auto [Quotient, Chain] = makeLibCall(DAG, LC, MVT::i64, Ops, CallOptions, DL);
  int FI = cast<FrameIndexSDNode>(RemainderPtr)->getIndex();
  SDValue Remainder = DAG.getLoad(
      MVT::i64, DL, Chain, RemainderPtr,
      MachinePointerInfo::getFixedStack(DAG.getMachineFunction(), FI));
  Results.push_back(Quotient);
  Results.push_back(Remainder);
}

void AVMTargetLowering::computeKnownBitsForTargetNode(SDValue Op,
                                                      KnownBits &Known,
                                                      const APInt &DemandedElts,
                                                      const SelectionDAG &DAG,
                                                      unsigned Depth) const {
  KnownBits Count = KnownBits::makeConstant(APInt(32, 16));
  switch (Op.getOpcode()) {
  case AVMISD::BOOL:
    Known.resetAll();
    Known.Zero.setBitsFrom(1);
    return;
  case AVMISD::BUILD_HI16:
    Known = DAG.computeKnownBits(Op.getOperand(0), Depth + 1).zext(32);
    Known = KnownBits::shl(Known, Count);
    return;
  case AVMISD::SHL32_16:
    Known = KnownBits::shl(DAG.computeKnownBits(Op.getOperand(0), Depth + 1),
                           Count);
    return;
  case AVMISD::SRL32_16:
    Known = KnownBits::lshr(DAG.computeKnownBits(Op.getOperand(0), Depth + 1),
                            Count);
    return;
  case AVMISD::SRA32_16:
    Known = KnownBits::ashr(DAG.computeKnownBits(Op.getOperand(0), Depth + 1),
                            Count);
    return;
  default:
    TargetLowering::computeKnownBitsForTargetNode(Op, Known, DemandedElts, DAG,
                                                  Depth);
  }
}

SDValue AVMTargetLowering::PerformDAGCombine(SDNode *N,
                                             DAGCombinerInfo &DCI) const {
  if (N->getOpcode() == AVMISD::BR_CC || N->getOpcode() == AVMISD::CMOV ||
      N->getOpcode() == AVMISD::CSET) {
    // Operand legalization can expose classification's CSET only after the
    // branch/select was lowered. Recover its native flags here as well.
    unsigned GlueIndex = N->getNumOperands() - 1, CCIndex = GlueIndex - 1;
    SDValue Glue = N->getOperand(GlueIndex);
    unsigned CC = N->getConstantOperandVal(CCIndex);
    if ((CC == AVMCC::EQ || CC == AVMCC::NE) && Glue.hasOneUse() &&
        (Glue.getOpcode() == AVMISD::TST8 ||
         Glue.getOpcode() == AVMISD::TST16)) {
      SDValue Bool = Glue.getOperand(0), Masked = Bool;
      if (Bool.getOpcode() == ISD::AND &&
          isa<ConstantSDNode>(Bool.getOperand(1)) &&
          Bool.getConstantOperandVal(1) == 1)
        Bool = Bool.getOperand(0);
      if (Bool.getOpcode() == AVMISD::CSET && Bool.hasOneUse() &&
          Masked.hasOneUse()) {
        unsigned Predicate = Bool.getConstantOperandVal(0);
        if (CC == AVMCC::EQ)
          Predicate = AVMCC::inverse(Predicate);
        SmallVector<SDValue, 5> Ops(N->op_begin(), N->op_end());
        Ops[CCIndex] = DCI.DAG.getTargetConstant(Predicate, SDLoc(N), MVT::i16);
        Ops[GlueIndex] = Bool.getOperand(1);
        return DCI.DAG.getNode(N->getOpcode(), SDLoc(N), N->getVTList(), Ops);
      }
    }
  }
  if (N->getOpcode() == ISD::UMIN && N->getValueType(0) == MVT::i32) {
    SDValue Sum = N->getOperand(0), Limit = N->getOperand(1);
    if (isa<ConstantSDNode>(Sum))
      std::swap(Sum, Limit);
    const auto *Max = dyn_cast<ConstantSDNode>(Limit);
    if (Max && Max->getZExtValue() == UINT16_MAX &&
        Sum.getOpcode() == ISD::ADD && Sum.hasOneUse()) {
      SelectionDAG &DAG = DCI.DAG;
      SDValue LHS = Sum.getOperand(0), RHS = Sum.getOperand(1);
      // Recognize a clamped widening add before min/max expansion hides it
      // behind a wide compare and select. Ranges, rather than just explicit
      // extensions, also cover masked operands and zero-extending loads.
      // Two unsigned words cannot overflow i32, so this preserves all bits
      // even when callers retain the clamped result as an i32 value.
      if (DAG.computeKnownBits(LHS).getMaxValue().ule(UINT16_MAX) &&
          DAG.computeKnownBits(RHS).getMaxValue().ule(UINT16_MAX)) {
        SDLoc DL(N);
        SDValue Sat =
            DAG.getNode(ISD::UADDSAT, DL, MVT::i16,
                        DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, LHS),
                        DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, RHS));
        return DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i32, Sat);
      }
    }
    return SDValue();
  }
  if (N->getOpcode() == ISD::BUILD_PAIR && N->getValueType(0) == MVT::i32) {
    SDValue Pair = BuildI32FromWords(N->getOperand(0), N->getOperand(1),
                                     SDLoc(N), DCI.DAG);
    return Pair == SDValue(N, 0) ? SDValue() : Pair;
  }
  if (N->getOpcode() == ISD::EXTRACT_ELEMENT &&
      N->getValueType(0) == MVT::i16 &&
      N->getOperand(0).getValueType() == MVT::i32) {
    SDValue Word = AVM::getI32Word(
        N->getOperand(0), N->getConstantOperandVal(1), SDLoc(N), DCI.DAG);
    return Word == SDValue(N, 0) ? SDValue() : Word;
  }
  if (N->getOpcode() == ISD::TRUNCATE && N->getValueType(0) == MVT::i16 &&
      N->getOperand(0).getValueType() == MVT::i32) {
    SDValue Word = AVM::getI32Word(N->getOperand(0), 0, SDLoc(N), DCI.DAG);
    // Keep the generic truncation available for demanded-bits and memory
    // combines unless this actually exposes a native word or constant.
    if (Word.getOpcode() == ISD::EXTRACT_ELEMENT &&
        Word.getOperand(0) == N->getOperand(0))
      return SDValue();
    return Word == SDValue(N, 0) ? SDValue() : Word;
  }

  if (auto *Load = dyn_cast<LoadSDNode>(N)) {
    // Every unsigned byte load zeroes the rest of its destination word. Make
    // that choice explicit before instruction selection so all users (including
    // outgoing ABI extensions) can use the known upper bits. EXTLOAD alone
    // leaves those bits unspecified, hiding the instruction's actual semantics.
    if (Load->getMemoryVT() == MVT::i8 && Load->getValueType(0) == MVT::i16 &&
        Load->getExtensionType() == ISD::EXTLOAD &&
        (Load->getAddressSpace() == 0 || Load->getAddressSpace() == 1)) {
      SDValue Result = DCI.DAG.getExtLoad(ISD::ZEXTLOAD, SDLoc(N), MVT::i16,
                                          Load->getChain(), Load->getBasePtr(),
                                          MVT::i8, Load->getMemOperand());
      if (!Load->isUnindexed())
        Result = DCI.DAG.getIndexedLoad(Result, SDLoc(N), Load->getBasePtr(),
                                        Load->getOffset(),
                                        Load->getAddressingMode());
      return Result;
    }
    return SDValue();
  }

  if (N->getOpcode() == ISD::MUL && N->getValueType(0) == MVT::i32) {
    // Program-pointer indexing uses i32 offsets even for byte indices. Keep
    // the multiplication native when the entire unsigned product fits in a
    // word, then restore the wide offset with a zero high word. Compute the
    // bound in 64 bits so it cannot wrap for unrestricted i32 operands.
    SelectionDAG &DAG = DCI.DAG;
    SDLoc DL(N);
    SDValue LHS = N->getOperand(0), RHS = N->getOperand(1);
    KnownBits Left = DAG.computeKnownBits(LHS);
    KnownBits Right = DAG.computeKnownBits(RHS);
    uint64_t MaxLHS = Left.getMaxValue().getZExtValue();
    uint64_t MaxRHS = Right.getMaxValue().getZExtValue();
    auto LowProduct = [&]() {
      return DAG.getNode(ISD::MUL, DL, MVT::i16,
                         DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, LHS),
                         DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, RHS));
    };
    if (MaxLHS * MaxRHS <= UINT16_MAX) {
      return DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i32, LowProduct());
    }

    // KnownBits alone cannot express that unknown high bits are copies of
    // the sign bit. Intersect its bounds with ComputeNumSignBits so signed
    // extensions and sign-extended loads retain their narrow value ranges.
    auto SignedBounds = [&](SDValue Value, const KnownBits &Known) {
      int64_t Magnitude = int64_t(1) << (32 - DAG.ComputeNumSignBits(Value));
      return std::pair(
          std::max(-Magnitude, Known.getSignedMinValue().getSExtValue()),
          std::min(Magnitude - 1, Known.getSignedMaxValue().getSExtValue()));
    };
    auto [MinLeft, MaxLeft] = SignedBounds(LHS, Left);
    auto [MinRight, MaxRight] = SignedBounds(RHS, Right);
    // All four signed i32 endpoint products fit in int64_t.
    int64_t Products[] = {MinLeft * MinRight, MinLeft * MaxRight,
                          MaxLeft * MinRight, MaxLeft * MaxRight};
    auto [MinProduct, MaxProduct] =
        std::minmax_element(std::begin(Products), std::end(Products));
    if (*MinProduct >= INT16_MIN && *MaxProduct <= INT16_MAX)
      return DAG.getNode(ISD::SIGN_EXTEND, DL, MVT::i32, LowProduct());

    // A product in [-65536, 65535] has only a sign in its high word, even
    // when its low word overflows signed i16 (e.g. -128 * 257 = -32896).
    // A strictly positive factor preserves the other operand's sign. Zero
    // must be excluded: negative * zero needs a zero high word as well.
    if (*MinProduct >= -65536 && *MaxProduct <= UINT16_MAX &&
        (MinLeft > 0 || MinRight > 0)) {
      SDValue Signed = MinRight > 0 ? LHS : RHS;
      int64_t MinSigned = MinRight > 0 ? MinLeft : MinRight;
      int64_t MaxSigned = MinRight > 0 ? MaxLeft : MaxRight;
      unsigned SignWord =
          MinSigned >= INT16_MIN && MaxSigned <= INT16_MAX ? 0 : 1;
      SDValue High = DAG.getNode(ISD::SRA, DL, MVT::i16,
                                 AVM::getI32Word(Signed, SignWord, DL, DAG),
                                 DAG.getConstant(15, DL, MVT::i16));
      return BuildI32FromWords(LowProduct(), High, DL, DAG);
    }
    return SDValue();
  }

  if (N->getValueType(0) != MVT::i16)
    return SDValue();

  if (N->getOpcode() == ISD::MUL) {
    SDValue Value = N->getOperand(0);
    const auto *Constant = dyn_cast<ConstantSDNode>(N->getOperand(1));
    if (!Constant) {
      Constant = dyn_cast<ConstantSDNode>(Value);
      Value = N->getOperand(1);
    }
    if (Constant && Constant->getZExtValue() == 5) {
      // MULU8W/MULS8W can beat the shift-and-add sequence for a byte value.
      // The generic constant-multiply hook has no access to this operand.
      KnownBits Known = DCI.DAG.computeKnownBits(Value);
      bool UnsignedByte = (Known.Zero & APInt(16, 0xff00)) == APInt(16, 0xff00);
      bool SignedByte = DCI.DAG.ComputeNumSignBits(Value) >= 9;
      if (!UnsignedByte && !SignedByte) {
        SDValue Shift =
            DCI.DAG.getNode(ISD::SHL, SDLoc(N), MVT::i16, Value,
                            DCI.DAG.getConstant(2, SDLoc(N), MVT::i16));
        return DCI.DAG.getNode(ISD::ADD, SDLoc(N), MVT::i16, Shift, Value);
      }
    }
  }

  SDValue Product = SDValue(N, 0);
  SDValue Dividend;
  if (N->getOpcode() == ISD::SUB) {
    Dividend = N->getOperand(0);
    Product = N->getOperand(1);
    if (Product.getOpcode() != ISD::MUL || !Product.getNode()->hasOneUse())
      return SDValue();
  } else if (N->getOpcode() != ISD::MUL) {
    return SDValue();
  }

  for (unsigned DivOperand = 0; DivOperand != 2; ++DivOperand) {
    SDValue Div = Product.getOperand(DivOperand);
    if ((Div.getOpcode() != ISD::UDIV && Div.getOpcode() != ISD::SDIV) ||
        !Div.getNode()->hasOneUse() ||
        Product.getOperand(1 - DivOperand) != Div.getOperand(1))
      continue;

    SDValue DivDividend = Div.getOperand(0);
    if (Dividend && Dividend != DivDividend)
      continue;

    unsigned RemOpcode = Div.getOpcode() == ISD::UDIV ? ISD::UREM : ISD::SREM;
    SDValue Rem = DCI.DAG.getNode(RemOpcode, SDLoc(N), MVT::i16, DivDividend,
                                  Div.getOperand(1));
    if (Dividend)
      return Rem;

    // Preserve the product's value while exposing a native remainder to the
    // surrounding subtraction. This also handles legalized narrow remainders
    // whose later reassociation obscures the original SUB dividend.
    return DCI.DAG.getNode(ISD::SUB, SDLoc(N), MVT::i16, DivDividend, Rem);
  }
  return SDValue();
}
