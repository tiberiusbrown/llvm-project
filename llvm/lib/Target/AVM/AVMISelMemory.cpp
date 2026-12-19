//===- AVMISelMemory.cpp - AVM memory instruction selection ---------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVMISelDAGToDAG.h"
#include "AVMISelLowering.h"
#include "AVMSelectionDAGInfo.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <cstdint>

using namespace llvm;

static bool matchFrameAddress(SDValue Address, int &FrameIndex,
                              int64_t &Offset) {
  if (const auto *FI = dyn_cast<FrameIndexSDNode>(Address)) {
    FrameIndex = FI->getIndex();
    Offset = 0;
    return true;
  }
  if (Address.getOpcode() != ISD::ADD)
    return false;
  const auto *FI = dyn_cast<FrameIndexSDNode>(Address.getOperand(0));
  const auto *Imm = dyn_cast<ConstantSDNode>(Address.getOperand(1));
  if (!FI || !Imm)
    return false;
  FrameIndex = FI->getIndex();
  Offset = Imm->getSExtValue();
  return true;
}

static bool matchAbsoluteDataAddress(SelectionDAG &DAG, SDValue Address,
                                     SDValue &Operand) {
  if (const auto *Imm = dyn_cast<ConstantSDNode>(Address)) {
    if (!AVM::isPagedSRAMAddress(Imm->getZExtValue()))
      return false;
    Operand =
        DAG.getTargetConstant(Imm->getZExtValue(), SDLoc(Address), MVT::i16);
    return true;
  }
  int64_t ExtraOffset = 0;
  if (Address.getOpcode() == ISD::ADD) {
    const auto *Offset = dyn_cast<ConstantSDNode>(Address.getOperand(1));
    if (!Offset)
      return false;
    ExtraOffset = Offset->getSExtValue();
    Address = Address.getOperand(0);
  }
  if (Address.getOpcode() != AVMISD::WRAPPER)
    return false;
  const auto *GA = dyn_cast<GlobalAddressSDNode>(Address.getOperand(0));
  if (!GA)
    return false;
  Operand = DAG.getTargetGlobalAddress(GA->getGlobal(), SDLoc(Address),
                                       MVT::i16, GA->getOffset() + ExtraOffset,
                                       GA->getTargetFlags());
  return true;
}

static SDValue extend16To32(SelectionDAG &DAG, SDValue Value, bool IsSigned,
                            const SDLoc &DL) {
  unsigned Opcode = IsSigned ? AVM::SEXT16_32_PSEUDO : AVM::ZEXT16_32_PSEUDO;
  return SDValue(DAG.getMachineNode(Opcode, DL, MVT::i32, Value), 0);
}

bool AVMDAGToDAGISel::matchDisplacedDataAddress(SDValue Address, SDValue &Base,
                                                int64_t &Displacement) {
  const auto MatchAdd = [&](SDValue CandidateBase, SDValue CandidateOffset) {
    const auto *Offset = dyn_cast<ConstantSDNode>(CandidateOffset);
    if (!Offset)
      return false;
    Base = CandidateBase;
    Displacement = Offset->getSExtValue();
    return true;
  };

  if (Address.getOpcode() == ISD::ADD) {
    if (!MatchAdd(Address.getOperand(0), Address.getOperand(1)) &&
        !MatchAdd(Address.getOperand(1), Address.getOperand(0)))
      return false;
  } else if (Address.getOpcode() == ISD::SUB) {
    const auto *Offset = dyn_cast<ConstantSDNode>(Address.getOperand(1));
    if (!Offset)
      return false;
    Base = Address.getOperand(0);
    Displacement = -int64_t(Offset->getSExtValue());
  } else {
    return false;
  }
  return Displacement >= -32 && Displacement <= 223;
}

bool AVMDAGToDAGISel::SelectInlineAsmMemoryOperand(
    const SDValue &Op, InlineAsm::ConstraintCode ConstraintID,
    std::vector<SDValue> &OutOps) {
  if (ConstraintID != InlineAsm::ConstraintCode::m &&
      ConstraintID != InlineAsm::ConstraintCode::o)
    return true;
  if (Op.getValueType() != MVT::i16)
    return true;
  OutOps.push_back(Op);
  return false;
}

bool AVMDAGToDAGISel::selectDataLoad(SDNode *Node) {
  const auto *Load = cast<LoadSDNode>(Node);
  if (Load->getAddressSpace() != 0)
    return false;

  EVT MemoryVT = Load->getMemoryVT();
  if (MemoryVT != MVT::i8 && MemoryVT != MVT::i16 && MemoryVT != MVT::i24 &&
      MemoryVT != MVT::i32 && MemoryVT != MVT::f32)
    return false;
  bool IsByte = MemoryVT == MVT::i8;
  bool IsPointer = MemoryVT == MVT::i24;
  bool IsPair = IsPointer || MemoryVT == MVT::i32 || MemoryVT == MVT::f32;
  EVT ResultVT = Load->getValueType(0);
  if ((IsPointer && ResultVT != MVT::i32) ||
      (IsPair && !IsPointer && ResultVT != MemoryVT) ||
      (!IsPair && ResultVT != MVT::i16 && ResultVT != MVT::i32))
    return false;
  bool IsSigned = IsByte && Load->getExtensionType() == ISD::SEXTLOAD;
  bool IsPostInc = Load->getAddressingMode() == ISD::POST_INC;
  bool IsPreDec = Load->getAddressingMode() == ISD::PRE_DEC;
  bool IsIndexed = IsPostInc || IsPreDec;

  SDValue Address = Load->getBasePtr();
  unsigned Opcode;
  SmallVector<EVT, 3> ResultVTs;
  SmallVector<SDValue, 3> Ops;
  SDValue Symbol;
  SDValue Base;
  int64_t Displacement;

  if (!IsPair && Load->getAddressingMode() == ISD::UNINDEXED &&
      matchAbsoluteDataAddress(*CurDAG, Address, Symbol)) {
    Opcode = IsByte ? AVM::ABS_LOAD8U_PSEUDO : AVM::ABS_LOAD16_PSEUDO;
    ResultVTs = {MVT::i16, MVT::Other};
    Ops = {Symbol, Load->getChain()};
  } else if (!IsPair && Load->getAddressingMode() == ISD::UNINDEXED &&
             matchDisplacedDataAddress(Address, Base, Displacement)) {
    Opcode = IsByte ? AVM::LOAD8U_DISP_PSEUDO : AVM::LOAD16_DISP_PSEUDO;
    ResultVTs = {MVT::i16, MVT::Other};
    Ops = {Base,
           CurDAG->getSignedTargetConstant(Displacement, SDLoc(Node), MVT::i16),
           Load->getChain()};
  } else if (IsIndexed && !IsPair) {
    const auto *Increment = dyn_cast<ConstantSDNode>(Load->getOffset());
    int64_t ExpectedOffset = (IsByte ? 1 : 2) * (IsPreDec ? -1 : 1);
    if (!Increment || Increment->getSExtValue() != ExpectedOffset)
      return false;
    Opcode = IsPreDec
                 ? (IsByte ? AVM::LOAD8U_PRE_PSEUDO : AVM::LOAD16_PRE_PSEUDO)
                 : (IsByte ? AVM::LOAD8U_POST_PSEUDO : AVM::LOAD16_POST_PSEUDO);
    ResultVTs = {MVT::i16, MVT::i16, MVT::Other};
    Ops = {Address, Load->getChain()};
  } else if (Load->getAddressingMode() == ISD::UNINDEXED) {
    Opcode = IsPointer ? AVM::LOAD24_PSEUDO
             : IsPair  ? AVM::LOAD32_PSEUDO
                       : (IsByte ? AVM::LOAD8U_PSEUDO : AVM::LOAD16_PSEUDO);
    ResultVTs = IsPointer ? SmallVector<EVT, 3>{MVT::i32, MVT::i16, MVT::Other}
                          : SmallVector<EVT, 3>{
                                IsPair ? MemoryVT : EVT(MVT::i16), MVT::Other};
    Ops = {Address, Load->getChain()};
  } else {
    return false;
  }

  SDNode *Result = CurDAG->getMachineNode(Opcode, SDLoc(Node), ResultVTs, Ops);
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result), {Load->getMemOperand()});
  SDValue Value(Result, 0);
  if (IsSigned)
    Value = selectSignExtend8(Value, SDLoc(Node));
  if (!IsPair && Load->getValueType(0) == MVT::i32)
    Value = extend16To32(
        *CurDAG, Value, Load->getExtensionType() == ISD::SEXTLOAD, SDLoc(Node));
  ReplaceUses(SDValue(Node, 0), Value);
  if (IsIndexed) {
    ReplaceUses(SDValue(Node, 1), SDValue(Result, 1));
    ReplaceUses(SDValue(Node, 2), SDValue(Result, 2));
  } else if (IsPointer) {
    ReplaceUses(SDValue(Node, 1), SDValue(Result, 2));
  } else {
    ReplaceUses(SDValue(Node, 1), SDValue(Result, 1));
  }
  CurDAG->RemoveDeadNode(Node);
  return true;
}

bool AVMDAGToDAGISel::selectProgramLoad(SDNode *Node) {
  const auto *Load = cast<LoadSDNode>(Node);
  if (Load->getAddressSpace() != 1)
    return false;

  EVT MemoryVT = Load->getMemoryVT();
  bool IsByte = MemoryVT == MVT::i8;
  bool IsWord = MemoryVT == MVT::i16;
  bool IsPointer = MemoryVT == MVT::i24;
  bool IsDWord = MemoryVT == MVT::i32 || MemoryVT == MVT::f32;
  if (!IsByte && !IsWord && !IsPointer && !IsDWord)
    return false;
  bool IsPair = IsPointer || IsDWord;
  EVT ValueVT = IsPair ? Load->getValueType(0) : EVT(MVT::i16);
  if ((!IsPair && Load->getValueType(0) != MVT::i16 &&
       Load->getValueType(0) != MVT::i32) ||
      (IsPair && Load->getValueType(0) != MVT::i32 &&
       Load->getValueType(0) != MVT::f32))
    return false;

  bool IsSigned = IsByte && Load->getExtensionType() == ISD::SEXTLOAD;
  bool IsPostInc = Load->getAddressingMode() == ISD::POST_INC;
  unsigned Opcode;
  if (IsPostInc) {
    const auto *Increment = dyn_cast<ConstantSDNode>(Load->getOffset());
    if (!Increment || Increment->getZExtValue() != MemoryVT.getStoreSize())
      return false;
    Opcode = IsByte      ? AVM::PLOAD8U_POST_PSEUDO
             : IsWord    ? AVM::PLOAD16_POST_PSEUDO
             : IsPointer ? AVM::PLOAD24_POST_PSEUDO
                         : AVM::PLOAD32_POST_PSEUDO;
  } else if (Load->getAddressingMode() == ISD::UNINDEXED) {
    Opcode = IsByte   ? (IsSigned ? AVM::PLOAD8S_PSEUDO : AVM::PLOAD8U_PSEUDO)
             : IsWord ? AVM::PLOAD16_PSEUDO
             : IsPointer ? AVM::PLOAD24_PSEUDO
                         : AVM::PLOAD32_PSEUDO;
  } else {
    return false;
  }

  SmallVector<EVT, 3> ResultVTs;
  SmallVector<SDValue, 2> Ops;
  if (IsPostInc) {
    ResultVTs = {ValueVT, MVT::i32, MVT::Other};
    Ops = {stripProgramPointerNormalization(Load->getBasePtr()),
           Load->getChain()};
  } else {
    ResultVTs = {ValueVT, MVT::Other};
    Ops = {stripProgramPointerNormalization(Load->getBasePtr()),
           Load->getChain()};
  }
  SDNode *Result = CurDAG->getMachineNode(Opcode, SDLoc(Node), ResultVTs, Ops);
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result), {Load->getMemOperand()});
  SDValue Value(Result, 0);
  if (IsSigned && IsPostInc)
    Value = selectSignExtend8(Value, SDLoc(Node));
  if (!IsPair && Load->getValueType(0) == MVT::i32)
    Value = extend16To32(
        *CurDAG, Value, Load->getExtensionType() == ISD::SEXTLOAD, SDLoc(Node));
  ReplaceUses(SDValue(Node, 0), Value);
  if (IsPostInc) {
    ReplaceUses(SDValue(Node, 1), SDValue(Result, 1));
    ReplaceUses(SDValue(Node, 2), SDValue(Result, 2));
  } else {
    ReplaceUses(SDValue(Node, 1), SDValue(Result, 1));
  }
  CurDAG->RemoveDeadNode(Node);
  return true;
}

bool AVMDAGToDAGISel::selectDataStore(SDNode *Node) {
  const auto *Store = cast<StoreSDNode>(Node);
  if (Store->getAddressSpace() == 1)
    report_fatal_error("AVM address space 1 is read-only");
  if (Store->getAddressSpace() != 0)
    return false;

  EVT MemoryVT = Store->getMemoryVT();
  if (MemoryVT != MVT::i8 && MemoryVT != MVT::i16 && MemoryVT != MVT::i24 &&
      MemoryVT != MVT::i32 && MemoryVT != MVT::f32)
    return false;
  bool IsByte = MemoryVT == MVT::i8;
  bool IsPointer = MemoryVT == MVT::i24;
  bool IsPair = IsPointer || MemoryVT == MVT::i32 || MemoryVT == MVT::f32;
  bool IsPostInc = Store->getAddressingMode() == ISD::POST_INC;
  bool IsPreDec = Store->getAddressingMode() == ISD::PRE_DEC;
  bool IsIndexed = IsPostInc || IsPreDec;

  SDValue Address = Store->getBasePtr();
  SDValue StoredValue = Store->getValue();
  if (IsPointer)
    StoredValue = stripProgramPointerNormalization(StoredValue);
  unsigned Opcode;
  SmallVector<EVT, 2> ResultVTs;
  SmallVector<SDValue, 4> Ops;
  SDValue Symbol;
  SDValue Base;
  int64_t Displacement;
  if (!IsPair && Store->getAddressingMode() == ISD::UNINDEXED &&
      matchAbsoluteDataAddress(*CurDAG, Address, Symbol)) {
    Opcode = IsByte ? AVM::ABS_STORE8_PSEUDO : AVM::ABS_STORE16_PSEUDO;
    ResultVTs = {MVT::Other};
    Ops = {Symbol, StoredValue, Store->getChain()};
  } else if (!IsPair && Store->getAddressingMode() == ISD::UNINDEXED &&
             matchDisplacedDataAddress(Address, Base, Displacement)) {
    Opcode = IsByte ? AVM::STORE8_DISP_PSEUDO : AVM::STORE16_DISP_PSEUDO;
    ResultVTs = {MVT::Other};
    Ops = {Base,
           CurDAG->getSignedTargetConstant(Displacement, SDLoc(Node), MVT::i16),
           StoredValue, Store->getChain()};
  } else if (IsIndexed && !IsPair) {
    const auto *Increment = dyn_cast<ConstantSDNode>(Store->getOffset());
    int64_t ExpectedOffset = (IsByte ? 1 : 2) * (IsPreDec ? -1 : 1);
    if (!Increment || Increment->getSExtValue() != ExpectedOffset)
      return false;
    Opcode =
        IsPreDec
            ? (IsByte ? AVM::STORE8_PRE_PSEUDO : AVM::STORE16_PRE_PSEUDO)
            : (IsByte ? AVM::STORE8_POST_PSEUDO : AVM::STORE16_POST_PSEUDO);
    ResultVTs = {MVT::i16, MVT::Other};
    Ops = {Address, StoredValue, Store->getChain()};
  } else if (Store->getAddressingMode() == ISD::UNINDEXED) {
    Opcode = IsPointer ? AVM::STORE24_PSEUDO
             : IsPair  ? AVM::STORE32_PSEUDO
                       : (IsByte ? AVM::STORE8_PSEUDO : AVM::STORE16_PSEUDO);
    ResultVTs = IsPointer ? SmallVector<EVT, 2>{MVT::i16, MVT::Other}
                          : SmallVector<EVT, 2>{MVT::Other};
    Ops = {Address, StoredValue, Store->getChain()};
  } else {
    return false;
  }

  SDNode *Result = CurDAG->getMachineNode(Opcode, SDLoc(Node), ResultVTs, Ops);
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result), {Store->getMemOperand()});
  if (IsIndexed) {
    ReplaceUses(SDValue(Node, 0), SDValue(Result, 0));
    ReplaceUses(SDValue(Node, 1), SDValue(Result, 1));
  } else if (IsPointer) {
    ReplaceUses(SDValue(Node, 0), SDValue(Result, 1));
  } else {
    ReplaceUses(SDValue(Node, 0), SDValue(Result, 0));
  }
  CurDAG->RemoveDeadNode(Node);
  return true;
}

bool AVMDAGToDAGISel::selectStackLoad(SDNode *Node) {
  const auto *Load = cast<LoadSDNode>(Node);
  int FrameIndex;
  int64_t Offset;
  if (!matchFrameAddress(Load->getBasePtr(), FrameIndex, Offset) ||
      Load->getAddressingMode() != ISD::UNINDEXED)
    return false;

  unsigned Opcode;
  bool NeedsI32Extend =
      Load->getValueType(0) == MVT::i32 &&
      (Load->getMemoryVT() == MVT::i8 || Load->getMemoryVT() == MVT::i16);
  if (Load->getMemoryVT() == MVT::i8 &&
      (Load->getValueType(0) == MVT::i16 || NeedsI32Extend)) {
    Opcode = Load->getExtensionType() == ISD::SEXTLOAD
                 ? AVM::STACK_LOAD8S_PSEUDO
                 : AVM::STACK_LOAD8U_PSEUDO;
  } else if (Load->getMemoryVT() == MVT::i16 &&
             (Load->getValueType(0) == MVT::i16 || NeedsI32Extend)) {
    Opcode = AVM::STACK_LOAD16_PSEUDO;
  } else if ((Load->getMemoryVT() == MVT::i32 ||
              Load->getMemoryVT() == MVT::f32) &&
             Load->getValueType(0) == Load->getMemoryVT()) {
    Opcode = AVM::STACK_LOAD32_PSEUDO;
  } else if (Load->getMemoryVT() == MVT::i24 &&
             Load->getValueType(0) == MVT::i32) {
    Opcode = AVM::STACK_LOAD24_PSEUDO;
  } else {
    return false;
  }

  SDValue TFI = CurDAG->getTargetFrameIndex(FrameIndex, MVT::i16);
  SDValue Ops[] = {
      TFI, CurDAG->getSignedTargetConstant(Offset, SDLoc(Node), MVT::i16),
      Load->getChain()};
  SDNode *Result = CurDAG->getMachineNode(
      Opcode, SDLoc(Node),
      NeedsI32Extend ? EVT(MVT::i16) : Load->getValueType(0), MVT::Other, Ops);
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result), {Load->getMemOperand()});
  SDValue Value(Result, 0);
  bool Signed = Load->getExtensionType() == ISD::SEXTLOAD;
  if (NeedsI32Extend)
    Value = extend16To32(*CurDAG, Value, Signed, SDLoc(Node));
  else if (Opcode == AVM::STACK_LOAD24_PSEUDO && Signed)
    Value = SDValue(CurDAG->getMachineNode(AVM::SEXT24_32_PSEUDO, SDLoc(Node),
                                           MVT::i32, Value),
                    0);
  ReplaceUses(SDValue(Node, 0), Value);
  ReplaceUses(SDValue(Node, 1), SDValue(Result, 1));
  CurDAG->RemoveDeadNode(Node);
  return true;
}

bool AVMDAGToDAGISel::selectStackStore(SDNode *Node) {
  const auto *Store = cast<StoreSDNode>(Node);
  int FrameIndex;
  int64_t Offset;
  if (!matchFrameAddress(Store->getBasePtr(), FrameIndex, Offset) ||
      Store->getAddressingMode() != ISD::UNINDEXED)
    return false;

  unsigned Opcode;
  if (Store->getMemoryVT() == MVT::i8)
    Opcode = AVM::STACK_STORE8_PSEUDO;
  else if (Store->getMemoryVT() == MVT::i16)
    Opcode = AVM::STACK_STORE16_PSEUDO;
  else if (Store->getMemoryVT() == MVT::i24)
    Opcode = AVM::STACK_STORE24_PSEUDO;
  else if (Store->getMemoryVT() == MVT::i32 || Store->getMemoryVT() == MVT::f32)
    Opcode = AVM::STACK_STORE32_PSEUDO;
  else
    return false;

  SDValue Value = Store->getValue();
  if (Opcode == AVM::STACK_STORE24_PSEUDO)
    Value = stripProgramPointerNormalization(Value);
  SDValue Ops[] = {
      CurDAG->getTargetFrameIndex(FrameIndex, MVT::i16),
      CurDAG->getSignedTargetConstant(Offset, SDLoc(Node), MVT::i16), Value,
      Store->getChain()};
  SDNode *Result = CurDAG->getMachineNode(Opcode, SDLoc(Node), MVT::Other, Ops);
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result), {Store->getMemOperand()});
  ReplaceUses(SDValue(Node, 0), SDValue(Result, 0));
  CurDAG->RemoveDeadNode(Node);
  return true;
}

bool AVMDAGToDAGISel::selectOutgoingStore(SDNode *Node) {
  const auto *Store = cast<StoreSDNode>(Node);
  SDValue Base = Store->getBasePtr();
  int64_t Offset = 0;

  if (const auto *Reg = dyn_cast<RegisterSDNode>(Base)) {
    if (Reg->getReg() != AVM::SP)
      return false;
  } else if (Base.getOpcode() == ISD::ADD) {
    const auto *Reg = dyn_cast<RegisterSDNode>(Base.getOperand(0));
    const auto *Imm = dyn_cast<ConstantSDNode>(Base.getOperand(1));
    if (!Reg || Reg->getReg() != AVM::SP || !Imm)
      return false;
    Offset = Imm->getSExtValue();
  } else {
    return false;
  }

  if (!isUInt<8>(Offset))
    report_fatal_error("AVM outgoing stack argument offset exceeds u8");
  unsigned Opcode;
  if (Store->getMemoryVT() == MVT::i8)
    Opcode = AVM::OUT_STORE8_PSEUDO;
  else if (Store->getMemoryVT() == MVT::i16)
    Opcode = AVM::OUT_STORE16_PSEUDO;
  else if (Store->getMemoryVT() == MVT::i24)
    Opcode = AVM::OUT_STORE24_PSEUDO;
  else if (Store->getMemoryVT() == MVT::i32 || Store->getMemoryVT() == MVT::f32)
    Opcode = AVM::OUT_STORE32_PSEUDO;
  else
    return false;

  SDValue Value = Store->getValue();
  if (Opcode == AVM::OUT_STORE24_PSEUDO)
    Value = stripProgramPointerNormalization(Value);
  SDValue Ops[] = {CurDAG->getTargetConstant(Offset, SDLoc(Node), MVT::i16),
                   Value, Store->getChain()};
  SDNode *Result = CurDAG->getMachineNode(Opcode, SDLoc(Node), MVT::Other, Ops);
  CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result), {Store->getMemOperand()});
  ReplaceUses(SDValue(Node, 0), SDValue(Result, 0));
  CurDAG->RemoveDeadNode(Node);
  return true;
}

bool AVMDAGToDAGISel::selectFrameIndex(SDNode *Node) {
  const auto *FI = cast<FrameIndexSDNode>(Node);
  SDValue TFI =
      CurDAG->getTargetFrameIndex(FI->getIndex(), Node->getValueType(0));
  CurDAG->SelectNodeTo(Node, AVM::FRAMEADDR_PSEUDO, Node->getValueType(0), TFI,
                       CurDAG->getTargetConstant(0, SDLoc(Node), MVT::i16));
  return true;
}

bool AVMDAGToDAGISel::selectFrameAddress(SDNode *Node) {
  int FrameIndex;
  int64_t Offset;
  if (!matchFrameAddress(SDValue(Node, 0), FrameIndex, Offset))
    return false;
  // A converted stack address is also an ordinary i16 integer. Keep
  // subtraction in register arithmetic: a negative constant is not a
  // nonnegative displacement within the eventual stack frame. In particular,
  // range checks can fold ptrtoint(local) - C into this ADD. Materializing
  // the frame address first preserves i16 wrapping and lets normal selection
  // use DEC/ADDI.S8 or LDI16+ADD instead of rejecting a frame displacement.
  if (Offset < 0)
    return false;
  SDValue TFI = CurDAG->getTargetFrameIndex(FrameIndex, MVT::i16);
  CurDAG->SelectNodeTo(
      Node, AVM::FRAMEADDR_PSEUDO, Node->getValueType(0), TFI,
      CurDAG->getTargetConstant(Offset, SDLoc(Node), MVT::i16));
  return true;
}
