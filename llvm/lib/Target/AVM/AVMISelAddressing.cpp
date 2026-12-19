//===-- AVMISelAddressing.cpp - AVM address preprocessing and selection ---===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVMCostModel.h"
#include "AVMISelDAGToDAG.h"
#include "AVMISelLowering.h"
#include "AVMSelectionDAGInfo.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/FunctionLoweringInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/IR/Instruction.h"
#include "llvm/Support/MathExtras.h"
#include <cstdint>
#include <iterator>
#include <utility>

using namespace llvm;

namespace {
struct DataAddress {
  SDValue Index;
  const GlobalAddressSDNode *Symbol = nullptr;
  uint16_t Offset = 0;

  bool hasSameBase(const DataAddress &Other) const {
    return Index == Other.Index &&
           ((!Symbol && !Other.Symbol) ||
            (Symbol && Other.Symbol &&
             Symbol->getGlobal() == Other.Symbol->getGlobal() &&
             Symbol->getTargetFlags() == Other.Symbol->getTargetFlags()));
  }
};

struct ProgramAddress {
  SDValue Index;
  const GlobalAddressSDNode *Symbol = nullptr;
  uint32_t Offset = 0;

  bool hasSameBase(const ProgramAddress &Other) const {
    return Index == Other.Index &&
           ((!Symbol && !Other.Symbol) ||
            (Symbol && Other.Symbol &&
             Symbol->getGlobal() == Other.Symbol->getGlobal() &&
             Symbol->getTargetFlags() == Other.Symbol->getTargetFlags()));
  }
};
} // namespace

// Separate the relocation's addend from the dynamic part. DAG combining
// normally distributes a shared (symbol + index) across constant offsets,
// leaving (symbol + offset) + index at each unrolled access.
static DataAddress splitDataAddress(SDValue Address) {
  DataAddress Parts;
  for (;;) {
    if (Address.getOpcode() == ISD::ADD) {
      SDValue Left = Address.getOperand(0), Right = Address.getOperand(1);
      if (isa<ConstantSDNode>(Left) || Left.getOpcode() == AVMISD::WRAPPER)
        std::swap(Left, Right);
      if (const auto *C = dyn_cast<ConstantSDNode>(Right)) {
        Parts.Offset += C->getZExtValue();
        Address = Left;
        continue;
      }
      if (!Parts.Symbol && Right.getOpcode() == AVMISD::WRAPPER) {
        Parts.Symbol = dyn_cast<GlobalAddressSDNode>(Right.getOperand(0));
        if (!Parts.Symbol)
          return {};
        Parts.Offset += Parts.Symbol->getOffset();
        Address = Left;
        continue;
      }
    } else if (Address.getOpcode() == ISD::SUB) {
      if (const auto *C = dyn_cast<ConstantSDNode>(Address.getOperand(1))) {
        Parts.Offset -= C->getZExtValue();
        Address = Address.getOperand(0);
        continue;
      }
    }
    // Absolute and frame addresses already have dedicated instructions.
    if (Address.getOpcode() == AVMISD::WRAPPER ||
        isa<ConstantSDNode, FrameIndexSDNode>(Address))
      return {};
    Parts.Index = Address;
    return Parts;
  }
}

static ProgramAddress splitProgramAddress(SDValue Address) {
  ProgramAddress Parts;
  for (;;) {
    Address = stripProgramPointerNormalization(Address);
    if (Address.getOpcode() != ISD::ADD) {
      if (Address.getOpcode() != AVMISD::PROG_WRAPPER)
        Parts.Index = Address;
      return Parts;
    }
    SDValue Left = Address.getOperand(0), Right = Address.getOperand(1);
    if (isa<ConstantSDNode>(Left) || Left.getOpcode() == AVMISD::PROG_WRAPPER)
      std::swap(Left, Right);
    if (const auto *C = dyn_cast<ConstantSDNode>(Right)) {
      Parts.Offset += C->getZExtValue();
      Address = Left;
      continue;
    }
    if (!Parts.Symbol && Right.getOpcode() == AVMISD::PROG_WRAPPER) {
      Parts.Symbol = dyn_cast<GlobalAddressSDNode>(Right.getOperand(0));
      if (!Parts.Symbol)
        return {};
      Parts.Offset += Parts.Symbol->getOffset();
      Address = Left;
      continue;
    }
    Parts.Index = Address;
    return Parts;
  }
}

static void formAffineStoreValues(SelectionDAG &DAG, CodeGenOptLevel OptLevel) {
  if (OptLevel == CodeGenOptLevel::None)
    return;
  struct StoreValue {
    StoreSDNode *Store;
    SDValue Base;
    uint16_t Offset;
  };
  SmallVector<SmallVector<StoreValue, 8>, 4> Groups;
  for (SDNode &Node : DAG.allnodes()) {
    auto *Store = dyn_cast<StoreSDNode>(&Node);
    if (!Store || !Store->isSimple() || !Store->isUnindexed() ||
        (Store->getMemoryVT() != MVT::i8 && Store->getMemoryVT() != MVT::i16))
      continue;
    // Argument stores are scheduled together with fixed-register arguments.
    // Serializing them can lengthen those live ranges and introduce spills.
    if (const auto *PSV = Store->getMemOperand()->getPseudoValue();
        PSV && PSV->isStack())
      continue;
    SDValue Value = Store->getValue();
    if (Value.getValueType() != MVT::i16 || !Value.hasOneUse() ||
        (Value.getOpcode() != ISD::ADD && Value.getOpcode() != ISD::SUB))
      continue;
    const auto *C = dyn_cast<ConstantSDNode>(Value.getOperand(1));
    if (!C)
      continue;
    SDValue Base = Value.getOperand(0);
    uint16_t Offset = C->getZExtValue();
    if (Value.getOpcode() == ISD::SUB)
      Offset = -Offset;
    auto Group = llvm::find_if(Groups, [&](const auto &G) {
      return G.front().Base == Base &&
             G.front().Store->getMemoryVT() == Store->getMemoryVT() &&
             G.front().Store->getChain() == Store->getChain();
    });
    if (Group == Groups.end()) {
      Groups.emplace_back();
      Group = std::prev(Groups.end());
    }
    Group->push_back({Store, Base, Offset});
  }

  using AVM::AVMCostKind;
  auto AddCycles = [](int Offset) {
    if (Offset == 1 || Offset == -1)
      return AVM::getFixedCycles(AVMCostKind::Inc16);
    if (isInt<8>(Offset))
      return AVM::getFixedCycles(AVMCostKind::AddIS8Upper);
    return AVM::getFixedCycles(AVMCostKind::Ldi16Upper) +
           AVM::getFixedCycles(AVMCostKind::AddUpper);
  };
  bool Changed = false;
  for (auto &Group : Groups) {
    if (Group.size() < 2)
      continue;
    // These stores have the same input chain, so they can execute in either
    // order. Follow the reverse IR order used by bottom-up scheduling.
    llvm::stable_sort(Group, [](const auto &A, const auto &B) {
      return A.Store->getIROrder() > B.Store->getIROrder();
    });
    SDValue Previous = Group.front().Store->getValue();
    StoreSDNode *PreviousStore = Group.front().Store;
    unsigned PreviousOffset = Group.front().Offset;
    for (const StoreValue &S : ArrayRef(Group).drop_front()) {
      int Delta = int16_t(uint16_t(S.Offset - PreviousOffset));
      if (S.Store->getMemoryVT() == MVT::i8)
        Delta = int8_t(uint8_t(Delta));
      SDValue Value = S.Store->getValue();
      // Only the store observes this value. For byte stores, the arithmetic
      // is modulo 256 even though legalization promoted it to a word.
      // Require a cheap immediate update and leave allocation headroom by
      // counting only the cheapest possible eliminated register copy.
      if (Delta && isInt<8>(Delta) &&
          AddCycles(Delta) <= AddCycles(int16_t(S.Offset)) +
                                  AVM::getFixedCycles(AVMCostKind::MovUpper)) {
        SDLoc DL(S.Store);
        unsigned Opcode = Delta == 1    ? AVM::INC16_PSEUDO
                          : Delta == -1 ? AVM::DEC16_PSEUDO
                                        : AVM::ADDIS8_PSEUDO;
        SmallVector<SDValue, 3> Ops{Previous};
        if (Opcode == AVM::ADDIS8_PSEUDO)
          Ops.push_back(DAG.getSignedTargetConstant(Delta, DL, MVT::i16));
        // Consume the preceding value before updating it. This dependency
        // lets the two-address operations share a register without keeping
        // multiple partial sums live. Select here so DAG reassociation cannot
        // turn the recurrence back into independent seed + constant nodes.
        Ops.push_back(SDValue(PreviousStore, 0));
        SDValue Next(DAG.getMachineNode(Opcode, DL, MVT::i16, Ops), 0);
        DAG.ReplaceAllUsesOfValueWith(Value, Next);
        Value = Next;
        Changed = true;
      }
      Previous = Value;
      PreviousStore = S.Store;
      PreviousOffset = S.Offset;
    }
  }
  if (Changed)
    DAG.RemoveDeadNodes();
}

// Generic DAG reassociation distributes a shared symbol+index across field
// displacements. Reconstruct adjacent program loads here, after combining,
// using the first load's native writeback instead of another symbol+index
// calculation. In particular, packed 24-bit pointer fields need only one
// record address, leaving a register pair free for the loaded pointer.
static bool formAdjacentProgramLoadPair(SelectionDAG &DAG) {
  SmallVector<LoadSDNode *, 8> Loads;
  for (SDNode &N : DAG.allnodes())
    if (auto *Load = dyn_cast<LoadSDNode>(&N);
        Load && Load->getAddressSpace() == 1 && Load->isSimple() &&
        Load->isUnindexed() && Load->getBasePtr().getValueType() == MVT::i32) {
      EVT VT = Load->getMemoryVT();
      if (VT == MVT::i8 || VT == MVT::i16 || VT == MVT::i24 || VT == MVT::i32 ||
          VT == MVT::f32)
        Loads.push_back(Load);
    }
  for (LoadSDNode *First : Loads) {
    ProgramAddress A = splitProgramAddress(First->getBasePtr());
    if (!A.Index)
      continue;
    unsigned Width = First->getMemoryVT().getStoreSize();
    for (LoadSDNode *Second : Loads) {
      if (First == Second)
        continue;
      ProgramAddress B = splitProgramAddress(Second->getBasePtr());
      if (!A.hasSameBase(B) || uint32_t(B.Offset - A.Offset) != Width ||
          Second->isPredecessorOf(First))
        continue;
      SDLoc DL(First);
      SDValue Indexed = DAG.getIndexedLoad(
          SDValue(First, 0), DL, First->getBasePtr(),
          DAG.getConstant(Width, DL, MVT::i32), ISD::POST_INC);
      DAG.ReplaceAllUsesOfValueWith(SDValue(First, 0), Indexed);
      DAG.ReplaceAllUsesOfValueWith(SDValue(First, 1), Indexed.getValue(2));
      SmallVector<SDValue, 4> Ops(Second->op_begin(), Second->op_end());
      Ops[1] = Indexed.getValue(1);
      SDNode *Updated = DAG.UpdateNodeOperands(Second, Ops);
      if (Updated != Second)
        DAG.ReplaceAllUsesWith(Second, Updated);
      DAG.RemoveDeadNodes();
      return true;
    }
  }
  return false;
}

void AVMDAGToDAGISel::formSharedDataBases() {
  if (OptLevel == CodeGenOptLevel::None)
    return;
  struct Access {
    SDNode *Memory;
    SDValue Address;
    DataAddress Parts;
    bool IsLoad, IsByte;
    int RemovableCycles = 0;
  };
  SmallVector<SmallVector<Access, 4>, 4> Groups;
  SmallVector<DataAddress, 4> Unfoldable;
  for (SDNode &Node : CurDAG->allnodes()) {
    auto *Memory = dyn_cast<LSBaseSDNode>(&Node);
    if (!Memory || Memory->getAddressSpace() != 0)
      continue;
    SDValue Address = Memory->getBasePtr();
    if (Address.getValueType() != MVT::i16)
      continue;
    DataAddress Parts = splitDataAddress(Address);
    if (!Parts.Index)
      continue;
    if (!Memory->isUnindexed() || (Memory->getMemoryVT() != MVT::i8 &&
                                   Memory->getMemoryVT() != MVT::i16)) {
      Unfoldable.push_back(Parts);
      continue;
    }
    SDValue ExistingBase;
    int64_t ExistingOffset;
    if (matchDisplacedDataAddress(Address, ExistingBase, ExistingOffset))
      continue;
    auto SameBase = [&](const auto &Group) {
      return Parts.hasSameBase(Group.front().Parts);
    };
    auto Group = llvm::find_if(Groups, SameBase);
    if (Group == Groups.end()) {
      Groups.emplace_back();
      Group = std::prev(Groups.end());
    }
    Group->push_back({&Node, Address, Parts, isa<LoadSDNode>(Memory),
                      Memory->getMemoryVT() == MVT::i8});
  }

  using AVM::AVMCostKind;
  auto Cycles = AVM::getFixedCycles;
  const int BaseCycles =
      Cycles(AVMCostKind::Ldi16Upper) + Cycles(AVMCostKind::AddUpper);
  bool HasPairInput = llvm::any_of(CurDAG->allnodes(), [](const SDNode &N) {
    return N.getOpcode() == ISD::CopyFromReg && N.getValueType(0) == MVT::i32;
  });
  auto AddressCycles = [&](const Access &A) -> int {
    if (A.Parts.Symbol)
      return BaseCycles;
    int Offset = int16_t(A.Parts.Offset);
    if (!Offset)
      return 0;
    if (Offset == 1 || Offset == -1)
      return Cycles(AVMCostKind::Inc16);
    return isInt<8>(Offset) ? Cycles(AVMCostKind::AddIS8Upper) : BaseCycles;
  };
  bool Changed = false;
  for (auto &Group : Groups) {
    if (Group.size() < 2)
      continue;
    // Pair and updating accesses cannot use the displaced forms. Keeping
    // their original pointer alongside a new narrow-field base increases
    // pressure precisely where pair values already need extra registers.
    if (llvm::any_of(Unfoldable, [&](const DataAddress &A) {
          return A.hasSameBase(Group.front().Parts);
        }))
      continue;
    SmallPtrSet<SDNode *, 16> Memories;
    for (const Access &A : Group)
      Memories.insert(A.Memory);
    for (Access &A : Group) {
      bool Exclusive = llvm::all_of(A.Address->uses(), [&](const SDUse &U) {
        return Memories.contains(U.getUser()) &&
               U.getOperandNo() == (isa<LoadSDNode>(U.getUser()) ? 1u : 2u);
      });
      if (Exclusive)
        A.RemovableCycles = AddressCycles(A);
    }
    // Choose an existing address as the anchor. Count only address nodes
    // used exclusively by this group; other users still need their original
    // calculation. Ignore copy savings to leave some allocation headroom.
    // Three load results, a live-in pair, the index and the shared address
    // can leave only one of the eight word registers for arithmetic. Budget
    // a cold spill/reload in that case. Small groups still have headroom;
    // larger groups can amortize this allowance over more address savings.
    unsigned LoadResults =
        llvm::count_if(Group, [](const Access &A) { return A.IsLoad; });
    int PressureCycles =
        HasPairInput && LoadResults >= 3
            ? Cycles(AVMCostKind::StSp16Cold) + Cycles(AVMCostKind::LdSp16Cold)
            : 0;
    int BestSaving = 0;
    const Access *Best = nullptr;
    for (const Access &Anchor : Group) {
      int Saving = -AddressCycles(Anchor) - PressureCycles;
      SmallPtrSet<SDNode *, 16> Counted;
      for (const Access &A : Group) {
        int Offset = int16_t(uint16_t(A.Parts.Offset - Anchor.Parts.Offset));
        if (Offset < -32 || Offset > 223)
          continue;
        if (Counted.insert(A.Address.getNode()).second)
          Saving += A.RemovableCycles;
        if (!Offset)
          continue;
        AVMCostKind Direct =
            A.IsLoad ? AVMCostKind::Ld8UUpper : AVMCostKind::St8Upper;
        AVMCostKind Displaced =
            A.IsLoad ? AVMCostKind::Ld8UDisplaced : AVMCostKind::St8Displaced;
        if (!A.IsByte) {
          Direct = A.IsLoad ? AVMCostKind::Ld16Upper : AVMCostKind::St16Upper;
          Displaced = A.IsLoad ? AVMCostKind::Ld16Displaced
                               : AVMCostKind::St16Displaced;
        }
        Saving -= Cycles(Displaced) - Cycles(Direct);
      }
      if (Saving > BestSaving) {
        BestSaving = Saving;
        Best = &Anchor;
      }
    }
    if (!Best)
      continue;
    SDValue Base = Best->Address;
    for (const Access &A : Group) {
      int Offset = int16_t(uint16_t(A.Parts.Offset - Best->Parts.Offset));
      if (Offset < -32 || Offset > 223 || A.Address == Base)
        continue;
      // This is the final addressing-mode choice, after DAG combining and
      // before scheduling/allocation. Keep the shared base as an actual DAG
      // operand so liveness and register pressure include it normally.
      SDValue Address = CurDAG->getNode(
          ISD::ADD, SDLoc(A.Memory), MVT::i16, Base,
          CurDAG->getSignedConstant(Offset, SDLoc(A.Memory), MVT::i16));
      SmallVector<SDValue, 4> Ops(A.Memory->op_begin(), A.Memory->op_end());
      Ops[A.IsLoad ? 1 : 2] = Address;
      SDNode *Updated = CurDAG->UpdateNodeOperands(A.Memory, Ops);
      if (Updated != A.Memory)
        CurDAG->ReplaceAllUsesWith(A.Memory, Updated);
      Changed = true;
    }
  }
  if (Changed)
    CurDAG->RemoveDeadNodes();
}

void AVMDAGToDAGISel::PreprocessISelDAG() {
  formAffineStoreValues(*CurDAG, OptLevel);
  formSharedDataBases();
  if (OptLevel != CodeGenOptLevel::None)
    while (formAdjacentProgramLoadPair(*CurDAG))
      ;
  UnsignedByteInputs.clear();
  for (const auto &[Value, Reg] : FuncInfo->ValueMap)
    if (const auto *I = dyn_cast<Instruction>(Value);
        I && I->getType()->isIntegerTy(16) &&
        I->getMetadata("avm.unsigned-byte"))
      UnsignedByteInputs.insert(Reg);

  SmallDenseSet<Register, 4> ProgramPointerInputs;
  for (SDNode &Node : CurDAG->allnodes()) {
    if (Node.getOpcode() != ISD::INLINEASM &&
        Node.getOpcode() != ISD::INLINEASM_BR)
      continue;
    unsigned End = Node.getNumOperands();
    if (Node.getOperand(End - 1).getValueType() == MVT::Glue)
      --End;
    for (unsigned I = InlineAsm::Op_FirstOperand; I < End;) {
      InlineAsm::Flag Flag(Node.getOperand(I)->getAsZExtVal());
      unsigned RC;
      if (Flag.isRegUseKind() && Flag.hasRegClassConstraint(RC) &&
          RC == AVM::ProgPtrGPR32RegClassID) {
        for (unsigned J = 0; J != Flag.getNumOperandRegisters(); ++J) {
          const auto *Reg =
              dyn_cast<RegisterSDNode>(Node.getOperand(I + 1 + J));
          if (Reg)
            ProgramPointerInputs.insert(Reg->getReg());
        }
      }
      I += Flag.getNumOperandRegisters() + 1;
    }
  }

  if (ProgramPointerInputs.empty())
    return;
  SmallVector<SDNode *, 4> Copies;
  for (SDNode &Node : CurDAG->allnodes())
    if (Node.getOpcode() == ISD::CopyToReg &&
        ProgramPointerInputs.contains(
            cast<RegisterSDNode>(Node.getOperand(1))->getReg()))
      Copies.push_back(&Node);
  for (SDNode *Copy : Copies) {
    SmallVector<SDValue, 4> Ops(Copy->op_begin(), Copy->op_end());
    Ops[2] = stripProgramPointerNormalization(Ops[2]);
    CurDAG->UpdateNodeOperands(Copy, Ops);
  }
}

bool AVMDAGToDAGISel::selectDataAddress(SDNode *Node) {
  if (Node->getOpcode() != AVMISD::WRAPPER)
    return false;
  CurDAG->SelectNodeTo(Node, AVM::DATA_ADDR_PSEUDO, MVT::i16,
                       Node->getOperand(0));
  return true;
}

bool AVMDAGToDAGISel::selectProgramAddress(SDNode *Node) {
  if (Node->getOpcode() != AVMISD::PROG_WRAPPER)
    return false;
  CurDAG->SelectNodeTo(Node, AVM::PROG_ADDR_PSEUDO, MVT::i32,
                       Node->getOperand(0));
  return true;
}

bool AVMDAGToDAGISel::selectProgramPointer(SDNode *Node) {
  if (Node->getOpcode() != AVMISD::NORMALIZE_PROGPTR)
    return false;
  CurDAG->SelectNodeTo(Node, AVM::PROG_CANON_PSEUDO, MVT::i32,
                       stripProgramPointerNormalization(Node->getOperand(0)));
  return true;
}
