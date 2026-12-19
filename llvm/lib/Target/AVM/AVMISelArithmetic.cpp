//===-- AVMISelArithmetic.cpp - AVM arithmetic instruction selection ------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVMISelDAGToDAG.h"
#include "AVMISelLowering.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/IR/Function.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/MathExtras.h"
#include <cstdint>

using namespace llvm;

namespace {
enum class ByteExtension { None, Unsigned, Signed };
} // namespace

static bool
hasUnsignedByteRange(SDValue Value,
                     const SmallDenseSet<Register, 16> &UnsignedByteInputs) {
  return Value.getOpcode() == ISD::CopyFromReg &&
         Value.getValueType() == MVT::i16 &&
         UnsignedByteInputs.contains(
             cast<RegisterSDNode>(Value.getOperand(1))->getReg());
}

static ByteExtension
classifyByteValue(const SelectionDAG &DAG,
                  const SmallDenseSet<Register, 16> &UnsignedByteInputs,
                  SDValue Value, SDValue &ByteValue) {
  if (hasUnsignedByteRange(Value, UnsignedByteInputs)) {
    ByteValue = Value;
    return ByteExtension::Unsigned;
  }
  if (Value.getOpcode() == ISD::AssertZext &&
      cast<VTSDNode>(Value.getOperand(1))->getVT().getSizeInBits() <= 8) {
    ByteValue = Value.getOperand(0);
    return ByteExtension::Unsigned;
  }
  if ((Value.getOpcode() == ISD::SIGN_EXTEND_INREG &&
       cast<VTSDNode>(Value.getOperand(1))->getVT() == MVT::i8) ||
      (Value.getOpcode() == ISD::AssertSext &&
       cast<VTSDNode>(Value.getOperand(1))->getVT().getSizeInBits() <= 8)) {
    // Exported byte values arrive through assertions on CopyFromReg, also
    // when register allocation will later spill the word-sized carrier.
    ByteValue = Value.getOperand(0);
    return ByteExtension::Signed;
  }
  if (Value.getOpcode() == ISD::AND) {
    if (const auto *Mask = dyn_cast<ConstantSDNode>(Value.getOperand(1));
        Mask && Mask->getZExtValue() == 0xff) {
      ByteValue = Value.getOperand(0);
      return ByteExtension::Unsigned;
    }
  }
  if (const auto *Load = dyn_cast<LoadSDNode>(Value);
      Load && Value.getResNo() == 0 && Load->getMemoryVT() == MVT::i8) {
    ByteValue = Value;
    return Load->getExtensionType() == ISD::SEXTLOAD ? ByteExtension::Signed
                                                     : ByteExtension::Unsigned;
  }
  if (Value.getValueType() == MVT::i16) {
    KnownBits Known = DAG.computeKnownBits(Value);
    APInt HighMask = APInt::getHighBitsSet(16, 8);
    if ((Known.Zero & HighMask) == HighMask) {
      ByteValue = Value;
      return ByteExtension::Unsigned;
    }
    if (DAG.ComputeNumSignBits(Value) >= 9) {
      ByteValue = Value;
      return ByteExtension::Signed;
    }
  }
  ByteValue = Value;
  return ByteExtension::None;
}

static bool getKnownShiftCount(const SelectionDAG &DAG, SDValue CountValue,
                               unsigned &Count) {
  if (const auto *C = dyn_cast<ConstantSDNode>(CountValue)) {
    Count = C->getZExtValue();
    return true;
  }
  KnownBits Known = DAG.computeKnownBits(CountValue);
  if (!Known.isConstant())
    return false;
  Count = Known.getConstant().getZExtValue();
  return true;
}

static bool isCanonicalProgramPointer(SDValue Value) {
  if (Value.getOpcode() == AVMISD::NORMALIZE_PROGPTR ||
      Value.getOpcode() == AVMISD::PROG_WRAPPER)
    return true;
  return Value->isMachineOpcode() &&
         (Value->getMachineOpcode() == AVM::PROG_ADDR_PSEUDO ||
          Value->getMachineOpcode() == AVM::PROG_CANON_PSEUDO);
}

static bool isProgramPointer(SDValue Value) {
  if (isCanonicalProgramPointer(Value))
    return true;
  if (Value->isMachineOpcode())
    return Value->getMachineOpcode() == AVM::PROG_ADD_PSEUDO;
  if (Value.getOpcode() == ISD::ADD)
    return isProgramPointer(Value.getOperand(0)) ||
           isProgramPointer(Value.getOperand(1));
  return false;
}

bool AVMDAGToDAGISel::selectI32Binary(SDNode *Node) {
  if (Node->getValueType(0) != MVT::i32)
    return false;
  unsigned Opcode;
  switch (Node->getOpcode()) {
  case ISD::ADD:
    if (isProgramPointer(Node->getOperand(0)))
      Opcode = AVM::PROG_ADD_PSEUDO;
    else if (isProgramPointer(Node->getOperand(1))) {
      Opcode = AVM::PROG_ADD_PSEUDO;
      SDValue Ops[] = {Node->getOperand(1), Node->getOperand(0)};
      CurDAG->SelectNodeTo(Node, Opcode, MVT::i32, Ops);
      return true;
    } else
      Opcode = AVM::ADD32_PSEUDO;
    break;
  case ISD::SUB:
    Opcode = AVM::SUB32_PSEUDO;
    break;
  case ISD::AND: {
    SDValue Value = Node->getOperand(0);
    const auto *Mask = dyn_cast<ConstantSDNode>(Node->getOperand(1));
    if (Mask && Mask->getZExtValue() == AVM::ProgramAddressMask &&
        isProgramPointer(Value)) {
      // Program-address arithmetic uses an ordinary 32-bit addition. A
      // remaining mask may have a user which observes the high byte.
      if (isCanonicalProgramPointer(Value)) {
        ReplaceUses(SDValue(Node, 0), Value);
        CurDAG->RemoveDeadNode(Node);
      } else {
        CurDAG->SelectNodeTo(Node, AVM::PROG_CANON_PSEUDO, MVT::i32, Value);
      }
      return true;
    }
    Opcode = AVM::AND32_PSEUDO;
    break;
  }
  case ISD::OR:
    Opcode = AVM::OR32_PSEUDO;
    break;
  case ISD::XOR:
    Opcode = AVM::XOR32_PSEUDO;
    break;
  default:
    return false;
  }
  SDValue Ops[] = {Node->getOperand(0), Node->getOperand(1)};
  CurDAG->SelectNodeTo(Node, Opcode, MVT::i32, Ops);
  return true;
}

bool AVMDAGToDAGISel::selectI32Constant(SDNode *Node) {
  uint32_t Bits;
  EVT VT = Node->getValueType(0);
  if (Node->getOpcode() == ISD::Constant && VT == MVT::i32) {
    Bits = cast<ConstantSDNode>(Node)->getZExtValue();
  } else if (Node->getOpcode() == ISD::ConstantFP && VT == MVT::f32) {
    Bits = cast<ConstantFPSDNode>(Node)
               ->getValueAPF()
               .bitcastToAPInt()
               .getZExtValue();
  } else {
    return false;
  }
  SDLoc DL(Node);
  SDValue Ops[] = {CurDAG->getTargetConstant(Bits & 0xffff, DL, MVT::i16),
                   CurDAG->getTargetConstant(Bits >> 16, DL, MVT::i16)};
  CurDAG->SelectNodeTo(Node, AVM::LDI32_PSEUDO, VT, Ops);
  return true;
}

bool AVMDAGToDAGISel::selectFloatOperation(SDNode *Node) {
  unsigned Opcode;
  switch (Node->getOpcode()) {
  case ISD::FADD:
    Opcode = AVM::FADD_PSEUDO;
    break;
  case ISD::FSUB:
    Opcode = AVM::FSUB_PSEUDO;
    break;
  case ISD::FMUL:
    Opcode = AVM::FMUL_PSEUDO;
    break;
  case ISD::FDIV:
    Opcode = AVM::FDIV_PSEUDO;
    break;
  case ISD::FMINNUM:
    Opcode = AVM::FMIN_PSEUDO;
    break;
  case ISD::FMAXNUM:
    Opcode = AVM::FMAX_PSEUDO;
    break;
  case ISD::FNEG:
    Opcode = AVM::FNEG_PSEUDO;
    break;
  case ISD::FABS:
    Opcode = AVM::FABS_PSEUDO;
    break;
  case ISD::FTRUNC:
    Opcode = AVM::FTRUNC_PSEUDO;
    break;
  case ISD::FFLOOR:
    Opcode = AVM::FFLOOR_PSEUDO;
    break;
  case ISD::FCEIL:
    Opcode = AVM::FCEIL_PSEUDO;
    break;
  case ISD::FROUND:
    Opcode = AVM::FROUND_PSEUDO;
    break;
  case ISD::FREM:
    Opcode = AVM::FMOD_PSEUDO;
    break;
  case ISD::FMA:
    Opcode = AVM::FMA_PSEUDO;
    break;
  case ISD::FSQRT:
    Opcode = AVM::FSQRT_PSEUDO;
    break;
  case ISD::SINT_TO_FP:
    Opcode = Node->getOperand(0).getValueType() == MVT::i16
                 ? AVM::S16TOF_PSEUDO
                 : AVM::S32TOF_PSEUDO;
    break;
  case ISD::UINT_TO_FP:
    Opcode = Node->getOperand(0).getValueType() == MVT::i16
                 ? AVM::U16TOF_PSEUDO
                 : AVM::U32TOF_PSEUDO;
    break;
  case ISD::FP_TO_SINT:
    Opcode = Node->getValueType(0) == MVT::i16 ? AVM::FTOS16_PSEUDO
                                               : AVM::FTOS32_PSEUDO;
    break;
  case ISD::FP_TO_UINT:
    Opcode = Node->getValueType(0) == MVT::i16 ? AVM::FTOU16_PSEUDO
                                               : AVM::FTOU32_PSEUDO;
    break;
  default:
    return false;
  }
  SmallVector<SDValue, 2> Ops(Node->op_begin(), Node->op_end());
  CurDAG->SelectNodeTo(Node, Opcode, Node->getValueType(0), Ops);
  return true;
}

bool AVMDAGToDAGISel::selectFloatUtility(SDNode *Node) {
  unsigned Opcode = AVM::FCMP_PSEUDO;
  SmallVector<SDValue, 2> Ops(Node->op_begin(), Node->op_end());
  CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Ops);
  return true;
}

bool AVMDAGToDAGISel::selectAddSub(SDNode *Node) {
  if (Node->getValueType(0) != MVT::i16)
    return false;
  bool IsAdd = Node->getOpcode() == ISD::ADD;
  bool IsSub = Node->getOpcode() == ISD::SUB;
  if (!IsAdd && !IsSub)
    return false;

  SDValue Value = Node->getOperand(0);
  const auto *C = dyn_cast<ConstantSDNode>(Node->getOperand(1));
  if (IsAdd && !C) {
    C = dyn_cast<ConstantSDNode>(Value);
    if (C)
      Value = Node->getOperand(1);
  }
  if (!C)
    return false;

  int64_t Imm = C->getSExtValue();
  unsigned Opcode = 0;
  if ((IsAdd && Imm == 1))
    Opcode = AVM::INC16_PSEUDO;
  else if ((IsAdd && Imm == -1) || (IsSub && Imm == 1))
    Opcode = AVM::DEC16_PSEUDO;
  else if (IsAdd && isInt<8>(Imm))
    Opcode = AVM::ADDIS8_PSEUDO;
  else
    return false;

  if (Opcode == AVM::ADDIS8_PSEUDO) {
    SDValue Ops[] = {
        Value, CurDAG->getSignedTargetConstant(Imm, SDLoc(Node), MVT::i16)};
    CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Ops);
  } else {
    CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Value);
  }
  return true;
}

bool AVMDAGToDAGISel::selectMultiply(SDNode *Node) {
  if (Node->getOpcode() != ISD::MUL || Node->getValueType(0) != MVT::i16)
    return false;

  SDValue LeftByte;
  SDValue RightByte;
  ByteExtension Left = classifyByteValue(*CurDAG, UnsignedByteInputs,
                                         Node->getOperand(0), LeftByte);
  ByteExtension Right = classifyByteValue(*CurDAG, UnsignedByteInputs,
                                          Node->getOperand(1), RightByte);
  if (Left == ByteExtension::None && Right == ByteExtension::None &&
      Node->getOperand(0) == Node->getOperand(1) &&
      Node->getFlags().hasNoUnsignedWrap()) {
    // An unsigned i16 self-product can only avoid overflow when its operand
    // fits in eight bits. This recovers promoted narrow induction values
    // after cross-block CopyFromReg nodes have hidden their KnownBits.
    LeftByte = Node->getOperand(0);
    RightByte = Node->getOperand(1);
    Left = ByteExtension::Unsigned;
    Right = ByteExtension::Unsigned;
  }
  unsigned Opcode = AVM::MUL16_PSEUDO;
  SDValue LHS = Node->getOperand(0);
  SDValue RHS = Node->getOperand(1);

  if (Left == ByteExtension::Unsigned && Right == ByteExtension::Unsigned) {
    auto IsFullWordByte = [](SDValue Value, SDValue Byte) {
      return Value == Byte || Value.getOpcode() == ISD::AssertZext;
    };
    if ((hasUnsignedByteRange(LHS, UnsignedByteInputs) ||
         hasUnsignedByteRange(RHS, UnsignedByteInputs)) &&
        IsFullWordByte(LHS, LeftByte) && IsFullWordByte(RHS, RightByte)) {
      // Both full words fit in a byte, so MUL16 is an equivalent fallback.
      // Do not constrain live induction values to four upper registers just
      // to save eight interpreter cycles on a multiply.
      Opcode = AVM::MULU8W_FLEX_PSEUDO;
    } else {
      Opcode = AVM::MULU8W_PSEUDO;
      LHS = LeftByte;
      RHS = RightByte;
    }
  } else if (Left == ByteExtension::Signed && Right == ByteExtension::Signed) {
    Opcode = AVM::MULS8W_PSEUDO;
    LHS = LeftByte;
    RHS = RightByte;
  } else if (Left == ByteExtension::Signed &&
             Right == ByteExtension::Unsigned) {
    Opcode = AVM::MULSU8W_PSEUDO;
    LHS = LeftByte;
    RHS = RightByte;
  } else if (Left == ByteExtension::Unsigned &&
             Right == ByteExtension::Signed) {
    Opcode = AVM::MULSU8W_PSEUDO;
    LHS = RightByte;
    RHS = LeftByte;
  }

  if (Opcode == AVM::MULU8W_PSEUDO || Opcode == AVM::MULS8W_PSEUDO ||
      Opcode == AVM::MULSU8W_PSEUDO) {
    auto GetByteOperand = [&](SDValue Value) -> SDValue {
      auto *Load = dyn_cast<LoadSDNode>(Value);
      if (!Load || Value.getResNo() != 0 || Load->getMemoryVT() != MVT::i8 ||
          Load->getExtensionType() != ISD::SEXTLOAD)
        return Value;
      for (const SDUse &Use : Load->uses())
        if (Use.getResNo() == 0 && Use.getUser() != Node)
          return Value;

      // A widening byte multiply consumes only the low byte. Undo a folded
      // sign extension when it has no other value users, preserving the memory
      // operation (including volatile/indexed loads) and all its chain users.
      // Shared loads retain their extension for users that need the full word.
      SDLoc DL(Load);
      SDValue Byte = CurDAG->getExtLoad(ISD::ZEXTLOAD, DL, Value.getValueType(),
                                        Load->getChain(), Load->getBasePtr(),
                                        MVT::i8, Load->getMemOperand());
      if (!Load->isUnindexed())
        Byte = CurDAG->getIndexedLoad(Byte, DL, Load->getBasePtr(),
                                      Load->getOffset(),
                                      Load->getAddressingMode());
      ReplaceUses(Load, Byte.getNode());
      HandleSDNode SelectedByte(Byte);
      Select(Byte.getNode());
      return SelectedByte.getValue();
    };
    bool SameByte = LHS == RHS;
    LHS = GetByteOperand(LHS);
    RHS = SameByte ? LHS : GetByteOperand(RHS);
  }

  SDValue Ops[] = {LHS, RHS};
  CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Ops);
  return true;
}

bool AVMDAGToDAGISel::selectDivision(SDNode *Node) {
  if (Node->getValueType(0) != MVT::i16)
    return false;
  unsigned Opcode;
  switch (Node->getOpcode()) {
  case ISD::UDIV:
    Opcode = AVM::UDIV16_PSEUDO;
    break;
  case ISD::UREM:
    Opcode = AVM::UREM16_PSEUDO;
    break;
  case ISD::SDIV:
    Opcode = AVM::SDIV16_PSEUDO;
    break;
  case ISD::SREM:
    Opcode = AVM::SREM16_PSEUDO;
    break;
  default:
    return false;
  }
  SDValue Ops[] = {Node->getOperand(0), Node->getOperand(1)};
  CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Ops);
  return true;
}

bool AVMDAGToDAGISel::selectShift(SDNode *Node) {
  if (Node->getValueType(0) != MVT::i16)
    return false;
  unsigned ShiftOpcode = Node->getOpcode();
  if (ShiftOpcode != ISD::SHL && ShiftOpcode != ISD::SRL &&
      ShiftOpcode != ISD::SRA)
    return false;

  SDValue Value = Node->getOperand(0);
  SDValue CountValue = Node->getOperand(1);
  unsigned Count;
  if (getKnownShiftCount(*CurDAG, CountValue, Count)) {
    if (Count > 15)
      return false;
    if (Count == 0) {
      ReplaceUses(SDValue(Node, 0), Value);
      CurDAG->RemoveDeadNode(Node);
      return true;
    }

    bool OptSize = CurDAG->getMachineFunction().getFunction().hasOptSize();
    unsigned Opcode;
    if (ShiftOpcode == ISD::SHL)
      Opcode =
          OptSize ? AVM::LSL16I_PSEUDO
                  : (Count <= 3 ? AVM::SHL16_SMALL_PSEUDO : AVM::LSL16I_PSEUDO);
    else if (ShiftOpcode == ISD::SRL)
      Opcode =
          !OptSize && Count == 1 ? AVM::LSR16_1_PSEUDO : AVM::LSR16I_PSEUDO;
    else
      Opcode =
          !OptSize && Count == 1 ? AVM::ASR16_1_PSEUDO : AVM::ASR16I_PSEUDO;

    if (Opcode == AVM::LSR16_1_PSEUDO || Opcode == AVM::ASR16_1_PSEUDO) {
      CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Value);
    } else {
      SDValue Ops[] = {Value,
                       CurDAG->getTargetConstant(Count, SDLoc(Node), MVT::i16)};
      CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Ops);
    }
    return true;
  }

  unsigned Opcode = ShiftOpcode == ISD::SHL   ? AVM::SHL16V_PSEUDO
                    : ShiftOpcode == ISD::SRL ? AVM::LSR16V_PSEUDO
                                              : AVM::ASR16V_PSEUDO;
  SDValue Ops[] = {Value, CountValue};
  CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Ops);
  return true;
}

SDValue AVMDAGToDAGISel::selectSignExtend8(SDValue Value, const SDLoc &DL) {
  SDNode *Sext = CurDAG->getMachineNode(AVM::SEXT8_PSEUDO, DL, MVT::i16, Value);
  return SDValue(Sext, 0);
}

bool AVMDAGToDAGISel::selectSignExtend1(SDNode *Node) {
  if (Node->getOpcode() != ISD::SIGN_EXTEND_INREG ||
      (Node->getValueType(0) != MVT::i16 &&
       Node->getValueType(0) != MVT::i32) ||
      cast<VTSDNode>(Node->getOperand(1))->getVT() != MVT::i1)
    return false;

  SDLoc DL(Node);
  SDValue Value = Node->getOperand(0);
  KnownBits Known = CurDAG->computeKnownBits(Value);
  // Only the low half is used, even for an i32 source. NEG16 is valid only
  // when bits 1..15 of that half are known zero.
  APInt HighBits = APInt::getBitsSet(Known.getBitWidth(), 1, 16);
  bool IsZeroExtended = (Known.Zero & HighBits) == HighBits;
  if (Node->getValueType(0) == MVT::i32) {
    SDValue SubReg = CurDAG->getTargetConstant(AVM::sub_lo16, DL, MVT::i32);
    Value = SDValue(CurDAG->getMachineNode(TargetOpcode::EXTRACT_SUBREG, DL,
                                           MVT::i16, Value, SubReg),
                    0);
  }

  SDValue Extended;
  if (IsZeroExtended) {
    Extended =
        SDValue(CurDAG->getMachineNode(AVM::NEG16, DL, MVT::i16, Value), 0);
  } else {
    SDValue One = SDValue(
        CurDAG->getMachineNode(AVM::LDI8_PSEUDO, DL, MVT::i16,
                               CurDAG->getTargetConstant(1, DL, MVT::i16)),
        0);
    SDValue Masked = SDValue(
        CurDAG->getMachineNode(AVM::AND16_PSEUDO, DL, MVT::i16, Value, One), 0);
    Extended =
        SDValue(CurDAG->getMachineNode(AVM::NEG16, DL, MVT::i16, Masked), 0);
  }

  if (Node->getValueType(0) == MVT::i32)
    CurDAG->SelectNodeTo(Node, AVM::SEXT16_32_PSEUDO, MVT::i32, Extended);
  else
    ReplaceNode(Node, Extended.getNode());
  return true;
}

bool AVMDAGToDAGISel::selectExtendOrTruncate32(SDNode *Node) {
  if (Node->getOpcode() == ISD::BUILD_PAIR &&
      Node->getValueType(0) == MVT::i32) {
    SDValue Ops[] = {Node->getOperand(0), Node->getOperand(1)};
    CurDAG->SelectNodeTo(Node, AVM::BUILD_PAIR_PSEUDO, MVT::i32, Ops);
    return true;
  }
  if (Node->getOpcode() == ISD::EXTRACT_ELEMENT &&
      Node->getValueType(0) == MVT::i16 &&
      Node->getOperand(0).getValueType() == MVT::i32) {
    SDValue Ops[] = {Node->getOperand(0),
                     CurDAG->getTargetConstant(Node->getConstantOperandVal(1)
                                                   ? AVM::sub_hi16
                                                   : AVM::sub_lo16,
                                               SDLoc(Node), MVT::i32)};
    CurDAG->SelectNodeTo(Node, TargetOpcode::EXTRACT_SUBREG, MVT::i16, Ops);
    return true;
  }
  if (Node->getOpcode() == ISD::SIGN_EXTEND_INREG &&
      Node->getValueType(0) == MVT::i32 &&
      cast<VTSDNode>(Node->getOperand(1))->getVT() == MVT::i8) {
    SDLoc DL(Node);
    SDValue SubReg = CurDAG->getTargetConstant(AVM::sub_lo16, DL, MVT::i32);
    SDNode *Lo = CurDAG->getMachineNode(TargetOpcode::EXTRACT_SUBREG, DL,
                                        MVT::i16, Node->getOperand(0), SubReg);
    SDValue Extended8 = selectSignExtend8(SDValue(Lo, 0), DL);
    CurDAG->SelectNodeTo(Node, AVM::SEXT16_32_PSEUDO, MVT::i32, Extended8);
    return true;
  }
  if (Node->getOpcode() == ISD::SIGN_EXTEND_INREG &&
      Node->getValueType(0) == MVT::i32 &&
      cast<VTSDNode>(Node->getOperand(1))->getVT() == MVT::i24) {
    CurDAG->SelectNodeTo(Node, AVM::SEXT24_32_PSEUDO, MVT::i32,
                         Node->getOperand(0));
    return true;
  }
  if (Node->getOpcode() == ISD::SIGN_EXTEND_INREG &&
      Node->getValueType(0) == MVT::i32 &&
      cast<VTSDNode>(Node->getOperand(1))->getVT() == MVT::i16) {
    SDLoc DL(Node);
    SDValue SubReg = CurDAG->getTargetConstant(AVM::sub_lo16, DL, MVT::i32);
    SDNode *Lo = CurDAG->getMachineNode(TargetOpcode::EXTRACT_SUBREG, DL,
                                        MVT::i16, Node->getOperand(0), SubReg);
    CurDAG->SelectNodeTo(Node, AVM::SEXT16_32_PSEUDO, MVT::i32, SDValue(Lo, 0));
    return true;
  }
  if (Node->getOpcode() == ISD::TRUNCATE &&
      Node->getOperand(0).getValueType() == MVT::i32 &&
      Node->getValueType(0) == MVT::i16) {
    SDValue Input = Node->getOperand(0);
    unsigned SubReg = AVM::sub_lo16;
    // Extract program-load words directly, avoiding a pair temporary in
    // byte/word reductions. Keep ordinary pair carriers independent: their
    // other words may remain live across more arithmetic or calls.
    bool IsWordShift = Input.getOpcode() == AVMISD::SRL32_16 ||
                       Input.getOpcode() == AVMISD::SRA32_16 ||
                       (Input.isMachineOpcode() &&
                        (Input.getMachineOpcode() == AVM::SRL32_16_PSEUDO ||
                         Input.getMachineOpcode() == AVM::SRA32_16_PSEUDO));
    SDValue Source = IsWordShift ? Input.getOperand(0) : SDValue();
    const auto *Load = Source ? dyn_cast<LoadSDNode>(Source) : nullptr;
    bool IsProgramLoad =
        (Load && Load->getAddressSpace() == 1 &&
         Load->getMemoryVT() == MVT::i32) ||
        (Source && Source.isMachineOpcode() &&
         (Source.getMachineOpcode() == AVM::PLOAD32_PSEUDO ||
          Source.getMachineOpcode() == AVM::PLOAD32_POST_PSEUDO));
    if (IsWordShift && IsProgramLoad) {
      Input = Source;
      SubReg = AVM::sub_hi16;
    }
    SDValue Ops[] = {Input,
                     CurDAG->getTargetConstant(SubReg, SDLoc(Node), MVT::i32)};
    CurDAG->SelectNodeTo(Node, TargetOpcode::EXTRACT_SUBREG, MVT::i16, Ops);
    return true;
  }
  if ((Node->getOpcode() != ISD::ZERO_EXTEND &&
       Node->getOpcode() != ISD::ANY_EXTEND &&
       Node->getOpcode() != ISD::SIGN_EXTEND) ||
      Node->getOperand(0).getValueType() != MVT::i16 ||
      Node->getValueType(0) != MVT::i32)
    return false;
  unsigned Opcode = Node->getOpcode() == ISD::SIGN_EXTEND
                        ? AVM::SEXT16_32_PSEUDO
                        : AVM::ZEXT16_32_PSEUDO;
  CurDAG->SelectNodeTo(Node, Opcode, MVT::i32, Node->getOperand(0));
  return true;
}

bool AVMDAGToDAGISel::selectBSwap32(SDNode *Node) {
  if (Node->getOpcode() != ISD::BSWAP || Node->getValueType(0) != MVT::i32)
    return false;
  CurDAG->SelectNodeTo(Node, AVM::BSWAP32_PSEUDO, MVT::i32,
                       Node->getOperand(0));
  return true;
}

bool AVMDAGToDAGISel::selectZeroExtend8(SDNode *Node) {
  if (Node->getOpcode() != ISD::AND || Node->getValueType(0) != MVT::i16)
    return false;
  SDValue Value = Node->getOperand(0);
  const auto *Mask = dyn_cast<ConstantSDNode>(Node->getOperand(1));
  if (!Mask) {
    Mask = dyn_cast<ConstantSDNode>(Value);
    Value = Node->getOperand(1);
  }
  if (!Mask || Mask->getZExtValue() != 0xff)
    return false;

  if (Value.getOpcode() == ISD::MUL) {
    SDValue Ops[] = {Value.getOperand(0), Value.getOperand(1)};
    CurDAG->SelectNodeTo(Node, AVM::MUL8_PSEUDO, MVT::i16, Ops);
    return true;
  }

  CurDAG->SelectNodeTo(Node, AVM::ZEXT8_PSEUDO, MVT::i16, Value);
  return true;
}
