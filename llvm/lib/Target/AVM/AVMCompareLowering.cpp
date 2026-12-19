//===- AVMCompareLowering.cpp - AVM comparisons and selects ---------------===//

#include "AVMISelLowering.h"
#include "AVMISelLoweringUtils.h"
#include "AVMSelectionDAGInfo.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/MathExtras.h"
#include <tuple>
#include <utility>

using namespace llvm;

static AVMCC::CondCode canonicalizeCondCode(ISD::CondCode CC, SDValue &LHS,
                                            SDValue &RHS) {
  switch (CC) {
  case ISD::SETEQ:
    return AVMCC::EQ;
  case ISD::SETNE:
    return AVMCC::NE;
  case ISD::SETULT:
    return AVMCC::ULT;
  case ISD::SETUGE:
    return AVMCC::UGE;
  case ISD::SETLT:
    return AVMCC::SLT;
  case ISD::SETGE:
    return AVMCC::SGE;
  case ISD::SETULE:
    std::swap(LHS, RHS);
    return AVMCC::UGE;
  case ISD::SETUGT:
    std::swap(LHS, RHS);
    return AVMCC::ULT;
  case ISD::SETLE:
    std::swap(LHS, RHS);
    return AVMCC::SGE;
  case ISD::SETGT:
    std::swap(LHS, RHS);
    return AVMCC::SLT;
  default:
    report_fatal_error("unsupported AVM integer condition code");
  }
}

static bool stripByteValue(SDValue Value, SDValue &ByteValue) {
  if (Value.getOpcode() == ISD::AssertZext &&
      cast<VTSDNode>(Value.getOperand(1))->getVT() == MVT::i8) {
    ByteValue = Value.getOperand(0);
    return true;
  }
  if (Value.getOpcode() == ISD::SIGN_EXTEND_INREG &&
      cast<VTSDNode>(Value.getOperand(1))->getVT() == MVT::i8) {
    ByteValue = Value.getOperand(0);
    return true;
  }

  if (Value.getOpcode() == ISD::AND) {
    if (const auto *Mask = dyn_cast<ConstantSDNode>(Value.getOperand(1));
        Mask && Mask->getZExtValue() == 0xff) {
      ByteValue = Value.getOperand(0);
      return true;
    }
  }

  if (const auto *Load = dyn_cast<LoadSDNode>(Value);
      Load && Load->getMemoryVT() == MVT::i8) {
    ByteValue = Value;
    return true;
  }

  return false;
}

static SDValue getCompareWord(SDValue Value, const SDLoc &DL,
                              SelectionDAG &DAG) {
  // Comparison lowering runs after the generic trunc-of-binop combine.
  // Push the demanded word through a mask here so instruction selection can
  // use ZEXT8 instead of forming both words of a masked i32 value.
  if (ISD::isBitwiseLogicOp(Value.getOpcode())) {
    SDValue LHS = DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, Value.getOperand(0));
    SDValue RHS = DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, Value.getOperand(1));
    return DAG.getNode(Value.getOpcode(), DL, MVT::i16, LHS, RHS);
  }
  return DAG.getNode(ISD::TRUNCATE, DL, MVT::i16, Value);
}

static bool isLoadedProgramPointer(SDValue Value) {
  Value = stripProgramPointerNormalization(Value);
  const auto *Load = dyn_cast<LoadSDNode>(Value);
  return Load && Value.getResNo() == 0 && Load->getMemoryVT() == MVT::i24 &&
         Load->getAddressSpace() == 1;
}

// Keep classification word narrowing tied to binary32 representations. In
// particular, changing the comparison shape of i64 helper words can increase
// branch/register costs even when an isolated word comparison is cheaper.
static bool isFloatRepresentation(SDValue V, unsigned Depth = 0) {
  if (V.getOpcode() == ISD::BITCAST &&
      V.getOperand(0).getValueType() == MVT::f32)
    return true;
  if (Depth == 6)
    return false;
  if (ISD::isBitwiseLogicOp(V.getOpcode()) || V.getOpcode() == ISD::SHL ||
      V.getOpcode() == ISD::SRL || V.getOpcode() == ISD::SRA ||
      V.getOpcode() == ISD::ZERO_EXTEND || V.getOpcode() == ISD::ANY_EXTEND ||
      V.getOpcode() == ISD::TRUNCATE || V.getOpcode() == ISD::EXTRACT_ELEMENT)
    for (SDValue Input : V->ops())
      if (isFloatRepresentation(Input, Depth + 1))
        return true;
  return false;
}

static std::pair<SDValue, SDValue> getAVMCompare(SDValue LHS, SDValue RHS,
                                                 ISD::CondCode CC,
                                                 const SDLoc &DL,
                                                 SelectionDAG &DAG) {
  AVMCC::CondCode TargetCond = canonicalizeCondCode(CC, LHS, RHS);

  // Classification predicates are already native compares. A branch/select
  // needs their flags, not a materialized CSET followed by another TST. Peel
  // the promoted i1 mask as well, but only when the old glue user will die.
  SDValue Bool = LHS;
  if (Bool.getOpcode() == ISD::AND && isa<ConstantSDNode>(Bool.getOperand(1)) &&
      Bool.getConstantOperandVal(1) == 1)
    Bool = Bool.getOperand(0);
  if (Bool.getOpcode() == AVMISD::CSET &&
      (LHS.use_empty() || LHS.hasOneUse()) &&
      (Bool.use_empty() || Bool.hasOneUse()) && isa<ConstantSDNode>(RHS) &&
      cast<ConstantSDNode>(RHS)->isZero() &&
      (TargetCond == AVMCC::EQ || TargetCond == AVMCC::NE)) {
    unsigned Predicate = Bool.getConstantOperandVal(0);
    if (TargetCond == AVMCC::EQ)
      Predicate = AVMCC::inverse(Predicate);
    return {DAG.getTargetConstant(Predicate, DL, MVT::i16), Bool.getOperand(1)};
  }

  if (LHS.getValueType() == MVT::i32) {
    if (ISD::isIntEqualitySetCC(CC) && isNullConstant(RHS) &&
        isLoadedProgramPointer(LHS)) {
      // A loaded program pointer is null exactly when both words are zero.
      SDValue Low = AVM::getI32Word(LHS, 0, DL, DAG);
      SDValue High = AVM::getI32Word(LHS, 1, DL, DAG);
      SDValue AnyBit = DAG.getNode(ISD::OR, DL, MVT::i16, Low, High);
      return getAVMCompare(AnyBit, DAG.getConstant(0, DL, MVT::i16), CC, DL,
                           DAG);
    }

    // Sign tests introduced by high-word extraction (for example sqrtf's
    // negative-input guard) depend only on the high word, even when the low
    // word is unknown. Do not materialize a pair or issue CMP32 for them.
    bool FloatRepresentation =
        isFloatRepresentation(LHS) || isFloatRepresentation(RHS);
    SDValue SignValue;
    bool Negative = false;
    const auto *LC = dyn_cast<ConstantSDNode>(LHS);
    const auto *RC = dyn_cast<ConstantSDNode>(RHS);
    if ((TargetCond == AVMCC::SLT || TargetCond == AVMCC::SGE) && RC &&
        RC->isZero()) {
      SignValue = LHS;
      Negative = TargetCond == AVMCC::SLT;
    } else if ((TargetCond == AVMCC::SLT || TargetCond == AVMCC::SGE) && LC &&
               LC->getSExtValue() == -1) {
      // Branch polarity/canonicalization also produces -1 < X or -1 >= X.
      SignValue = RHS;
      Negative = TargetCond == AVMCC::SGE;
    } else if ((TargetCond == AVMCC::ULT || TargetCond == AVMCC::UGE) && RC &&
               RC->getZExtValue() == 0x80000000) {
      SignValue = LHS;
      Negative = TargetCond == AVMCC::UGE;
    } else if ((TargetCond == AVMCC::ULT || TargetCond == AVMCC::UGE) && LC &&
               LC->getZExtValue() == 0x7fffffff) {
      SignValue = RHS;
      Negative = TargetCond == AVMCC::ULT;
    }
    if (FloatRepresentation && SignValue)
      return getAVMCompare(AVM::getI32Word(SignValue, 1, DL, DAG),
                           DAG.getConstant(0, DL, MVT::i16),
                           Negative ? ISD::SETLT : ISD::SETGE, DL, DAG);
    // InstCombine widens high-word inequalities to aligned i32 boundaries.
    // X < K:0000 and K:ffff < X depend only on the high word, as do their
    // complementary >= predicates. This also covers signed word boundaries.
    bool Ordered = TargetCond != AVMCC::EQ && TargetCond != AVMCC::NE;
    if (FloatRepresentation && Ordered &&
        ((RC && !(RC->getZExtValue() & 0xffff)) ||
         (LC && (LC->getZExtValue() & 0xffff) == 0xffff))) {
      ISD::CondCode WordCC = TargetCond == AVMCC::SLT   ? ISD::SETLT
                             : TargetCond == AVMCC::SGE ? ISD::SETGE
                             : TargetCond == AVMCC::ULT ? ISD::SETULT
                                                        : ISD::SETUGE;
      return getAVMCompare(AVM::getI32Word(LHS, 1, DL, DAG),
                           AVM::getI32Word(RHS, 1, DL, DAG), WordCC, DL, DAG);
    }
    // Aggregate fields can retain their promoted i32 type after masking.
    // Discard a common constant high word, or redundant sign extension,
    // before choosing the native word compare and its immediate form.
    KnownBits Left = DAG.computeKnownBits(LHS);
    KnownBits Right = DAG.computeKnownBits(RHS);
    APInt HighMask = APInt::getHighBitsSet(32, 16);
    APInt CommonBits = (Left.Zero & Right.Zero) | (Left.One & Right.One);
    APInt LowMask = APInt::getLowBitsSet(32, 16);
    if (FloatRepresentation && (CommonBits & LowMask) == LowMask) {
      LHS = AVM::getI32Word(LHS, 1, DL, DAG);
      RHS = AVM::getI32Word(RHS, 1, DL, DAG);
      SDValue Glue = DAG.getNode(AVMISD::CMP, DL, MVT::Glue, LHS, RHS);
      return {DAG.getTargetConstant(TargetCond, DL, MVT::i16), Glue};
    }
    bool SameHighWord = (CommonBits & HighMask) == HighMask;
    bool SignExtended =
        DAG.ComputeNumSignBits(LHS) >= 17 && DAG.ComputeNumSignBits(RHS) >= 17;
    if (SameHighWord || SignExtended) {
      // With equal high words, ordering depends on the unsigned low words.
      // Retain signed ordering only when both operands fit in signed i16.
      if (!SignExtended) {
        if (TargetCond == AVMCC::SLT)
          TargetCond = AVMCC::ULT;
        else if (TargetCond == AVMCC::SGE)
          TargetCond = AVMCC::UGE;
      }
      LHS = getCompareWord(LHS, DL, DAG);
      RHS = getCompareWord(RHS, DL, DAG);
    }
  }

  if (const auto *C = dyn_cast<ConstantSDNode>(LHS);
      C && LHS.getValueType() == MVT::i16 && !isa<ConstantSDNode>(RHS)) {
    bool Swap = false;
    int64_t Immediate = 0;
    switch (TargetCond) {
    case AVMCC::EQ:
    case AVMCC::NE:
      Immediate = C->getSExtValue();
      Swap = isInt<8>(Immediate);
      break;
    case AVMCC::ULT:
    case AVMCC::UGE: {
      uint64_t Value = C->getZExtValue();
      if (Value != UINT16_MAX && isInt<8>(Value + 1)) {
        Immediate = Value + 1;
        TargetCond = TargetCond == AVMCC::ULT ? AVMCC::UGE : AVMCC::ULT;
        Swap = true;
      }
      break;
    }
    case AVMCC::SLT:
    case AVMCC::SGE: {
      int64_t Value = C->getSExtValue();
      if (Value != INT16_MAX && isInt<8>(Value + 1)) {
        Immediate = Value + 1;
        TargetCond = TargetCond == AVMCC::SLT ? AVMCC::SGE : AVMCC::SLT;
        Swap = true;
      }
      break;
    }
    }
    if (Swap) {
      LHS = RHS;
      RHS = DAG.getSignedConstant(Immediate, DL, MVT::i16);
    }
  }

  SDValue TargetCC = DAG.getTargetConstant(TargetCond, DL, MVT::i16);

  if (LHS.getValueType() == MVT::i32) {
    SDValue Glue = DAG.getNode(AVMISD::CMP, DL, MVT::Glue, LHS, RHS);
    return {TargetCC, Glue};
  }

  if (const auto *C = dyn_cast<ConstantSDNode>(RHS); C && C->isZero()) {
    SDValue ByteValue;
    SDValue Glue;
    if (stripByteValue(LHS, ByteValue)) {
      Glue = DAG.getNode(AVMISD::TST8, DL, MVT::Glue, ByteValue);
    } else {
      bool HighByteKnownZero = false;
      if (TargetCond == AVMCC::EQ || TargetCond == AVMCC::NE) {
        KnownBits Known = DAG.computeKnownBits(LHS);
        APInt HighMask = APInt::getHighBitsSet(16, 8);
        HighByteKnownZero = (Known.Zero & HighMask) == HighMask;
      }
      Glue = DAG.getNode(HighByteKnownZero ? AVMISD::TST8 : AVMISD::TST16, DL,
                         MVT::Glue, LHS);
    }
    return {TargetCC, Glue};
  }

  if (const auto *C = dyn_cast<ConstantSDNode>(RHS);
      C && isInt<8>(C->getSExtValue())) {
    SDValue Imm = DAG.getSignedTargetConstant(C->getSExtValue(), DL, MVT::i16);
    SDValue Glue = DAG.getNode(AVMISD::CMPI, DL, MVT::Glue, LHS, Imm);
    return {TargetCC, Glue};
  }

  SDValue Glue = DAG.getNode(AVMISD::CMP, DL, MVT::Glue, LHS, RHS);
  return {TargetCC, Glue};
}

static SDValue getAVMCSet(SDValue LHS, SDValue RHS, ISD::CondCode CC,
                          const SDLoc &DL, SelectionDAG &DAG) {
  auto [TargetCC, Glue] = getAVMCompare(LHS, RHS, CC, DL, DAG);
  return DAG.getNode(AVMISD::CSET, DL, MVT::i16, TargetCC, Glue);
}

static SDValue lowerFPClass(SDValue Value, unsigned Mask, const SDLoc &DL,
                            SelectionDAG &DAG) {
  Mask &= 0x3ff;
  auto C = [&](unsigned V) { return DAG.getConstant(V, DL, MVT::i16); };
  if (!Mask || Mask == 0x3ff)
    return C(Mask != 0);

  SDValue Bits = DAG.getNode(ISD::BITCAST, DL, MVT::i32, Value);
  SDValue Hi = AVM::getI32Word(Bits, 1, DL, DAG);
  auto Bin = [&](unsigned Opcode, SDValue A, SDValue B) {
    return DAG.getNode(Opcode, DL, MVT::i16, A, B);
  };
  auto And = [&](SDValue A, SDValue B) { return Bin(ISD::AND, A, B); };
  auto Or = [&](SDValue A, SDValue B) { return Bin(ISD::OR, A, B); };
  auto Test = [&](SDValue A, unsigned B, ISD::CondCode CC) {
    // Target compares keep DAGCombine from recognizing these integer tests as
    // floating classification again. All arithmetic below is native i16.
    return getAVMCSet(A, C(B), CC, DL, DAG);
  };
  auto Not = [&](SDValue P) {
    if (P.getOpcode() == AVMISD::CSET && P.use_empty())
      return DAG.getNode(
          AVMISD::CSET, DL, MVT::i16,
          DAG.getTargetConstant(AVMCC::inverse(P.getConstantOperandVal(0)), DL,
                                MVT::i16),
          P.getOperand(1));
    return Bin(ISD::XOR, P, C(1));
  };
  SDValue Exp = And(Hi, C(0x7f80));
  if (Mask == 0x1f8 || Mask == 0x207)
    return Test(Exp, 0x7f80, Mask == 0x1f8 ? ISD::SETNE : ISD::SETEQ);
  auto Normal = [&] {
    // One unsigned interval excludes both exponent endpoints.
    return Test(Bin(ISD::SUB, Exp, C(0x80)), 0x7f00, ISD::SETULT);
  };
  if (Mask == 0x108)
    return Normal();
  if (Mask == 0x2f7)
    return Not(Normal());
  if (Mask == 0xf0)
    return Test(Exp, 0, ISD::SETEQ);
  if (Mask == 0x30 || Mask == 0xc0)
    return Test(And(Hi, C(0xff80)), Mask == 0x30 ? 0x8000 : 0, ISD::SETEQ);
  if (llvm::popcount(Mask) > 5)
    return Not(lowerFPClass(Value, Mask ^ 0x3ff, DL, DAG));

  // Share sign-independent category tests, adding a sign test only when the
  // mask selects one sign. Low-word extraction is lazy: finite, normal, and
  // quiet-NaN tests never reference it. A taken native branch costs 132
  // cycles. An eager low-word OR costs 17; even NaN's low-word test plus
  // merge costs only 55 with native BOOL, so branching around it is slower.
  SDValue ShiftedHigh;
  auto AbsHigh = [&] {
    if (!ShiftedHigh)
      // Drop the sign with native doubling, cheaper than materializing
      // 0x7fff and ANDing it. The low bit is now free.
      ShiftedHigh = Bin(ISD::SHL, Hi, C(1));
    return ShiftedHigh;
  };
  auto Lo = [&] { return AVM::getI32Word(Bits, 0, DL, DAG); };
  auto Nonzero = [&](SDValue V) {
    KnownBits Known = DAG.computeKnownBits(V);
    if (Known.Zero.isAllOnes())
      return C(0);
    if (!Known.One.isZero())
      return C(1);
    // Existing native BOOL costs 38 cycles, versus 80 for TST16 + CSET.
    return DAG.getNode(AVMISD::BOOL, DL, MVT::i16, V);
  };
  SDValue Result = C(0);
  auto Add = [&](SDValue P) { Result = Or(Result, P); };
  if (Mask & 3) {
    SDValue P;
    if ((Mask & 3) == 2) {
      // The quiet bit itself proves a nonzero fraction.
      P = Test(And(Hi, C(0x7fc0)), 0x7fc0, ISD::SETEQ);
    } else {
      // Fold all low fraction bits into the vacant low bit of the shifted
      // high word, then compare unsigned against infinity. Normal values need
      // no separate exponent predicate and no fraction-mask temporary.
      P = Test(Or(AbsHigh(), Nonzero(Lo())), 0xff00, ISD::SETUGT);
      if ((Mask & 3) == 1)
        P = And(P, Test(And(Hi, C(0x40)), 0, ISD::SETEQ));
    }
    Add(P);
  }
  if (Mask & 0x204) {
    unsigned Signs = Mask & 0x204;
    SDValue H = Signs == 0x204 ? AbsHigh() : Hi;
    unsigned Limit = Signs == 0x204 ? 0xff00 : Signs == 4 ? 0xff80 : 0x7f80;
    // One zero test, including the sign directly for a single infinity.
    Add(Test(Or(Bin(ISD::XOR, H, C(Limit)), Lo()), 0, ISD::SETEQ));
  }
  if (Mask & 0x108) {
    unsigned Signs = Mask & 0x108;
    if (Signs == 0x108)
      Add(Normal());
    else
      // Normal high words occupy a contiguous interval for each sign. The
      // interval includes every fraction, so no fraction or sign test is
      // needed.
      Add(Test(Bin(ISD::SUB, Hi, C(Signs == 8 ? 0x8080 : 0x80)), 0x7f00,
               ISD::SETULT));
  }
  if (Mask & 0x090) {
    unsigned Signs = Mask & 0x090;
    SDValue H = Signs == 0x90 ? AbsHigh() : Hi;
    if (Signs == 0x10)
      H = Bin(ISD::XOR, H, C(0x8000));
    Add(And(Test(H, Signs == 0x90 ? 0x100 : 0x80, ISD::SETULT),
            Nonzero(Or(AbsHigh(), Lo()))));
  }
  if (Mask & 0x060) {
    unsigned Signs = Mask & 0x60;
    SDValue H = Signs == 0x60 ? AbsHigh() : Hi;
    if (Signs == 0x20)
      H = Bin(ISD::XOR, H, C(0x8000));
    Add(Test(Or(H, Lo()), 0, ISD::SETEQ));
  }
  return Result;
}

static SDValue lowerClassCompare(SDValue LHS, SDValue RHS, ISD::CondCode CC,
                                 const SDLoc &DL, SelectionDAG &DAG) {
  if (isa<ConstantFPSDNode>(LHS)) {
    std::swap(LHS, RHS);
    CC = ISD::getSetCCSwappedOperands(CC);
  }
  const auto *C = dyn_cast<ConstantFPSDNode>(RHS);
  bool Self = LHS == RHS;
  if (!Self && (!C || C->getValueAPF().isNaN()))
    return SDValue();
  if (CC == ISD::SETUO || CC == ISD::SETO)
    return lowerFPClass(LHS, CC == ISD::SETUO ? 3 : 1020, DL, DAG);
  unsigned EqualMask;
  if (Self)
    EqualMask = 1020;
  else if (C->isZero())
    EqualMask = 96;
  else if (C->getValueAPF().isInfinity())
    EqualMask = C->isNegative() ? 4 : 512;
  else
    return SDValue();
  unsigned Mask;
  switch (CC) {
  case ISD::SETEQ:
  case ISD::SETOEQ:
    Mask = EqualMask;
    break;
  case ISD::SETUEQ:
    Mask = EqualMask | 3;
    break;
  case ISD::SETNE:
  case ISD::SETUNE:
    Mask = 1023 ^ EqualMask;
    break;
  case ISD::SETONE:
    Mask = 1020 ^ EqualMask;
    break;
  default:
    return SDValue();
  }
  return lowerFPClass(LHS, Mask, DL, DAG);
}

static bool getAVMDirectFloatCompare(SDValue LHS, SDValue RHS, ISD::CondCode CC,
                                     const SDLoc &DL, SelectionDAG &DAG,
                                     SDValue &TargetCC, SDValue &Glue) {
  if (SDValue P = lowerClassCompare(LHS, RHS, CC, DL, DAG)) {
    std::tie(TargetCC, Glue) =
        getAVMCompare(P, DAG.getConstant(0, DL, MVT::i16), ISD::SETNE, DL, DAG);
    return true;
  }
  int16_t Value;
  ISD::CondCode IntCC;

  switch (CC) {
  case ISD::SETOEQ:
  case ISD::SETEQ:
    Value = 0;
    IntCC = ISD::SETEQ;
    break;
  case ISD::SETOGT:
  case ISD::SETGT:
    Value = 1;
    IntCC = ISD::SETEQ;
    break;
  case ISD::SETOGE:
  case ISD::SETGE:
    Value = 2;
    IntCC = ISD::SETULT;
    break;
  case ISD::SETOLT:
  case ISD::SETLT:
    Value = -1;
    IntCC = ISD::SETEQ;
    break;
  case ISD::SETOLE:
  case ISD::SETLE:
    Value = 0;
    IntCC = ISD::SETLE;
    break;
  case ISD::SETO:
    Value = 2;
    IntCC = ISD::SETNE;
    break;
  case ISD::SETUO:
    Value = 2;
    IntCC = ISD::SETEQ;
    break;
  case ISD::SETUGT:
    Value = 0;
    IntCC = ISD::SETGT;
    break;
  case ISD::SETUGE:
    Value = -1;
    IntCC = ISD::SETNE;
    break;
  case ISD::SETULT:
    Value = 2;
    IntCC = ISD::SETUGE;
    break;
  case ISD::SETULE:
    Value = 1;
    IntCC = ISD::SETNE;
    break;
  case ISD::SETUNE:
  case ISD::SETNE:
    Value = 0;
    IntCC = ISD::SETNE;
    break;
  default:
    return false;
  }

  SDValue Result = DAG.getNode(AVMISD::FCMP, DL, MVT::i16, LHS, RHS);
  std::tie(TargetCC, Glue) = getAVMCompare(
      Result, DAG.getConstant(static_cast<uint16_t>(Value), DL, MVT::i16),
      IntCC, DL, DAG);
  return true;
}

static SDValue getAVMFloatSetCC(SDValue LHS, SDValue RHS, ISD::CondCode CC,
                                const SDLoc &DL, SelectionDAG &DAG) {
  if (SDValue P = lowerClassCompare(LHS, RHS, CC, DL, DAG))
    return P;
  SDValue Result = DAG.getNode(AVMISD::FCMP, DL, MVT::i16, LHS, RHS);
  auto Compare = [&](int16_t Value, ISD::CondCode IntCC) {
    return getAVMCSet(
        Result, DAG.getConstant(static_cast<uint16_t>(Value), DL, MVT::i16),
        IntCC, DL, DAG);
  };
  auto Equal = [&](int16_t Value) { return Compare(Value, ISD::SETEQ); };
  auto NotEqual = [&](int16_t Value) { return Compare(Value, ISD::SETNE); };
  auto And = [&](SDValue A, SDValue B) {
    return DAG.getNode(ISD::AND, DL, MVT::i16, A, B);
  };
  auto Or = [&](SDValue A, SDValue B) {
    return DAG.getNode(ISD::OR, DL, MVT::i16, A, B);
  };

  switch (CC) {
  case ISD::SETOEQ:
  case ISD::SETEQ:
    return Equal(0);
  case ISD::SETOGT:
  case ISD::SETGT:
    return Equal(1);
  case ISD::SETOGE:
  case ISD::SETGE:
    return Compare(2, ISD::SETULT);
  case ISD::SETOLT:
  case ISD::SETLT:
    return Equal(-1);
  case ISD::SETOLE:
  case ISD::SETLE:
    return Compare(0, ISD::SETLE);
  case ISD::SETONE:
    return And(NotEqual(0), NotEqual(2));
  case ISD::SETO:
    return NotEqual(2);
  case ISD::SETUO:
    return Equal(2);
  case ISD::SETUEQ:
    return Or(Equal(0), Equal(2));
  case ISD::SETUGT:
    return Or(Equal(1), Equal(2));
  case ISD::SETUGE:
    return NotEqual(-1);
  case ISD::SETULT:
    return Or(Equal(-1), Equal(2));
  case ISD::SETULE:
    return NotEqual(1);
  case ISD::SETUNE:
  case ISD::SETNE:
    return NotEqual(0);
  case ISD::SETFALSE:
  case ISD::SETFALSE2:
    return DAG.getConstant(0, DL, MVT::i16);
  case ISD::SETTRUE:
  case ISD::SETTRUE2:
    return DAG.getConstant(1, DL, MVT::i16);
  default:
    report_fatal_error("unsupported AVM floating condition code");
  }
}

static SDValue getAVMSelect(SDValue True, SDValue False, SDValue CC,
                            SDValue Glue, const SDLoc &DL, SelectionDAG &DAG) {
  EVT VT = True.getValueType();
  if (VT == MVT::i32 || VT == MVT::f32) {
    auto GetBits = [](SDValue Value, uint32_t &Bits) {
      // FP immediate legalization can wrap an integer constant in a bitcast
      // before the select is lowered. Inspect its exact bits in that form too.
      while (Value.getOpcode() == ISD::BITCAST)
        Value = Value.getOperand(0);
      if (const auto *C = dyn_cast<ConstantSDNode>(Value)) {
        Bits = C->getZExtValue();
        return true;
      }
      if (const auto *C = dyn_cast<ConstantFPSDNode>(Value)) {
        Bits = C->getValueAPF().bitcastToAPInt().getZExtValue();
        return true;
      }
      return false;
    };
    uint32_t TrueBits, FalseBits;
    if (GetBits(True, TrueBits) && GetBits(False, FalseBits) &&
        ((TrueBits & 0xffff) == (FalseBits & 0xffff) ||
         (TrueBits >> 16) == (FalseBits >> 16))) {
      // A wide CMOV keeps two complete register pairs live and selects both
      // words. Share an identical word and select only the differing word.
      // Use the exact representation for f32, including signed zeros and NaNs.
      SDValue Words[2];
      for (unsigned I = 0; I != 2; ++I) {
        SDValue T =
            DAG.getConstant((TrueBits >> (16 * I)) & 0xffff, DL, MVT::i16);
        SDValue F =
            DAG.getConstant((FalseBits >> (16 * I)) & 0xffff, DL, MVT::i16);
        Words[I] =
            T == F ? T
                   : DAG.getNode(AVMISD::CMOV, DL, MVT::i16, T, F, CC, Glue);
      }
      SDValue Pair = DAG.getNode(ISD::BUILD_PAIR, DL, MVT::i32, Words);
      return VT == MVT::f32 ? DAG.getNode(ISD::BITCAST, DL, VT, Pair) : Pair;
    }
  }
  return DAG.getNode(AVMISD::CMOV, DL, VT, True, False, CC, Glue);
}

SDValue AVMTargetLowering::LowerBRCC(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(1))->get();
  if (Op.getOperand(2).getValueType() == MVT::f32) {
    SDValue TargetCC;
    SDValue Glue;
    if (getAVMDirectFloatCompare(Op.getOperand(2), Op.getOperand(3), CC, DL,
                                 DAG, TargetCC, Glue))
      return DAG.getNode(AVMISD::BR_CC, DL, MVT::Other, Op.getOperand(0),
                         Op.getOperand(4), TargetCC, Glue);
    SDValue Bool =
        getAVMFloatSetCC(Op.getOperand(2), Op.getOperand(3), CC, DL, DAG);
    std::tie(TargetCC, Glue) = getAVMCompare(
        Bool, DAG.getConstant(0, DL, MVT::i16), ISD::SETNE, DL, DAG);
    return DAG.getNode(AVMISD::BR_CC, DL, MVT::Other, Op.getOperand(0),
                       Op.getOperand(4), TargetCC, Glue);
  }
  auto [TargetCC, Glue] =
      getAVMCompare(Op.getOperand(2), Op.getOperand(3), CC, DL, DAG);
  return DAG.getNode(AVMISD::BR_CC, DL, MVT::Other, Op.getOperand(0),
                     Op.getOperand(4), TargetCC, Glue);
}

SDValue AVMTargetLowering::LowerBRCOND(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue Cond = Op.getOperand(1);
  auto [TargetCC, Glue] = getAVMCompare(
      Cond, DAG.getConstant(0, DL, Cond.getValueType()), ISD::SETNE, DL, DAG);
  return DAG.getNode(AVMISD::BR_CC, DL, MVT::Other, Op.getOperand(0),
                     Op.getOperand(2), TargetCC, Glue);
}

SDValue AVMTargetLowering::LowerSetCC(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(2))->get();
  if (Op.getOperand(0).getValueType() == MVT::f32)
    return getAVMFloatSetCC(Op.getOperand(0), Op.getOperand(1), CC, DL, DAG);
  auto [TargetCC, Glue] =
      getAVMCompare(Op.getOperand(0), Op.getOperand(1), CC, DL, DAG);
  return DAG.getNode(AVMISD::CSET, DL, Op.getValueType(), TargetCC, Glue);
}

SDValue AVMTargetLowering::LowerSelectCC(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  ISD::CondCode CC = cast<CondCodeSDNode>(Op.getOperand(4))->get();
  SDValue CompareLHS = Op.getOperand(0);
  SDValue CompareRHS = Op.getOperand(1);
  if (CompareLHS.getValueType() == MVT::f32) {
    SDValue TargetCC;
    SDValue Glue;
    if (getAVMDirectFloatCompare(CompareLHS, CompareRHS, CC, DL, DAG, TargetCC,
                                 Glue))
      return getAVMSelect(Op.getOperand(2), Op.getOperand(3), TargetCC, Glue,
                          DL, DAG);
    CompareLHS = getAVMFloatSetCC(CompareLHS, CompareRHS, CC, DL, DAG);
    CompareRHS = DAG.getConstant(0, DL, MVT::i16);
    CC = ISD::SETNE;
  }
  auto [TargetCC, Glue] = getAVMCompare(CompareLHS, CompareRHS, CC, DL, DAG);
  return getAVMSelect(Op.getOperand(2), Op.getOperand(3), TargetCC, Glue, DL,
                      DAG);
}

SDValue AVMTargetLowering::LowerSelect(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue Cond = Op.getOperand(0);
  SDValue TargetCC;
  SDValue Glue;
  if (Cond.getOpcode() == ISD::SETCC) {
    ISD::CondCode CC = cast<CondCodeSDNode>(Cond.getOperand(2))->get();
    if (Cond.getOperand(0).getValueType() == MVT::f32) {
      if (!getAVMDirectFloatCompare(Cond.getOperand(0), Cond.getOperand(1), CC,
                                    DL, DAG, TargetCC, Glue)) {
        SDValue Bool = getAVMFloatSetCC(Cond.getOperand(0), Cond.getOperand(1),
                                        CC, DL, DAG);
        std::tie(TargetCC, Glue) = getAVMCompare(
            Bool, DAG.getConstant(0, DL, MVT::i16), ISD::SETNE, DL, DAG);
      }
    } else {
      std::tie(TargetCC, Glue) =
          getAVMCompare(Cond.getOperand(0), Cond.getOperand(1), CC, DL, DAG);
    }
  } else {
    std::tie(TargetCC, Glue) = getAVMCompare(
        Cond, DAG.getConstant(0, DL, Cond.getValueType()), ISD::SETNE, DL, DAG);
  }
  return getAVMSelect(Op.getOperand(1), Op.getOperand(2), TargetCC, Glue, DL,
                      DAG);
}

SDValue AVMTargetLowering::LowerISFPClass(SDValue Op, SelectionDAG &DAG) const {
  return lowerFPClass(Op.getOperand(0), Op.getConstantOperandVal(1), SDLoc(Op),
                      DAG);
}

SDValue AVMTargetLowering::LowerUADDSAT(SDValue Op, SelectionDAG &DAG) const {
  SDLoc DL(Op);
  SDValue LHS = Op.getOperand(0), RHS = Op.getOperand(1);
  // Unsigned overflow is exactly (LHS + RHS) mod 2^16 < LHS. Keep
  // the comparison as glue so no intermediate boolean is materialized.
  SDValue Sum = DAG.getNode(ISD::ADD, DL, MVT::i16, LHS, RHS);
  auto [TargetCC, Glue] = getAVMCompare(Sum, LHS, ISD::SETUGE, DL, DAG);
  return DAG.getNode(AVMISD::CMOV, DL, MVT::i16, Sum,
                     DAG.getAllOnesConstant(DL, MVT::i16), TargetCC, Glue);
}
