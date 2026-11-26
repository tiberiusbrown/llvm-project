//===-- AVMISelDAGToDAG.cpp - AVM DAG instruction selector ---------------===//

#include "AVM.h"
#include "AVMCostModel.h"
#include "AVMSystemServiceInfo.h"
#include "AVMTargetMachine.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/CodeGen/FunctionLoweringInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/SelectionDAGISel.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/IntrinsicsAVM.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/KnownBits.h"
#include "llvm/Support/MathExtras.h"

using namespace llvm;

#define DEBUG_TYPE "avm-isel"
#define PASS_NAME "AVM DAG->DAG Pattern Instruction Selection"

namespace {
class AVMDAGToDAGISel final : public SelectionDAGISel {
public:
  AVMDAGToDAGISel(AVMTargetMachine &TM, CodeGenOptLevel OptLevel)
      : SelectionDAGISel(TM, OptLevel) {}

  bool SelectInlineAsmMemoryOperand(const SDValue &Op,
                                    InlineAsm::ConstraintCode ConstraintID,
                                    std::vector<SDValue> &OutOps) override {
    if (ConstraintID != InlineAsm::ConstraintCode::m &&
        ConstraintID != InlineAsm::ConstraintCode::o)
      return true;
    if (Op.getValueType() != MVT::i16)
      return true;
    OutOps.push_back(Op);
    return false;
  }

private:
  SmallDenseSet<Register, 16> UnsignedByteInputs;

  void formAffineStoreValues() {
    if (OptLevel == CodeGenOptLevel::None)
      return;
    struct StoreValue {
      StoreSDNode *Store;
      SDValue Base;
      uint16_t Offset;
    };
    SmallVector<SmallVector<StoreValue, 8>, 4> Groups;
    for (SDNode &Node : CurDAG->allnodes()) {
      auto *Store = dyn_cast<StoreSDNode>(&Node);
      if (!Store || !Store->isSimple() || !Store->isUnindexed() ||
          (Store->getMemoryVT() != MVT::i8 &&
           Store->getMemoryVT() != MVT::i16))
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
            AddCycles(Delta) <=
                AddCycles(int16_t(S.Offset)) +
                    AVM::getFixedCycles(AVMCostKind::MovUpper)) {
          SDLoc DL(S.Store);
          unsigned Opcode = Delta == 1     ? AVM::INC16_PSEUDO
                            : Delta == -1 ? AVM::DEC16_PSEUDO
                                          : AVM::ADDIS8_PSEUDO;
          SmallVector<SDValue, 3> Ops{Previous};
          if (Opcode == AVM::ADDIS8_PSEUDO)
            Ops.push_back(CurDAG->getSignedTargetConstant(Delta, DL, MVT::i16));
          // Consume the preceding value before updating it. This dependency
          // lets the two-address operations share a register without keeping
          // multiple partial sums live. Select here so DAG reassociation cannot
          // turn the recurrence back into independent seed + constant nodes.
          Ops.push_back(SDValue(PreviousStore, 0));
          SDValue Next(CurDAG->getMachineNode(Opcode, DL, MVT::i16, Ops), 0);
          CurDAG->ReplaceAllUsesOfValueWith(Value, Next);
          Value = Next;
          Changed = true;
        }
        Previous = Value;
        PreviousStore = S.Store;
        PreviousOffset = S.Offset;
      }
    }
    if (Changed)
      CurDAG->RemoveDeadNodes();
  }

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
          Parts.Symbol =
              dyn_cast<GlobalAddressSDNode>(Right.getOperand(0));
          if (!Parts.Symbol)
            return {};
          Parts.Offset += Parts.Symbol->getOffset();
          Address = Left;
          continue;
        }
      } else if (Address.getOpcode() == ISD::SUB) {
        if (const auto *C =
                dyn_cast<ConstantSDNode>(Address.getOperand(1))) {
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

  void formSharedDataBases() {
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
      if (!Memory->isUnindexed() ||
          (Memory->getMemoryVT() != MVT::i8 &&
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
    const int BaseCycles = Cycles(AVMCostKind::Ldi16Upper) +
                           Cycles(AVMCostKind::AddUpper);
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
              ? Cycles(AVMCostKind::StSp16Cold) +
                    Cycles(AVMCostKind::LdSp16Cold)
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
          AVMCostKind Direct = A.IsLoad ? AVMCostKind::Ld8UUpper
                                       : AVMCostKind::St8Upper;
          AVMCostKind Displaced = A.IsLoad ? AVMCostKind::Ld8UDisplaced
                                          : AVMCostKind::St8Displaced;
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

  static SDValue stripProgramPointerNormalization(SDValue Value) {
    for (;;) {
      if (Value.getOpcode() == AVMISD::NORMALIZE_PROGPTR) {
        Value = Value.getOperand(0);
        continue;
      }
      if (Value.getOpcode() == ISD::ZERO_EXTEND &&
          Value.getOperand(0).getOpcode() == ISD::TRUNCATE &&
          Value.getOperand(0).getValueType() == MVT::i24) {
        Value = Value.getOperand(0).getOperand(0);
        continue;
      }
      if (Value.getOpcode() != ISD::AND || Value.getValueType() != MVT::i32)
        return Value;
      SDValue Candidate = Value.getOperand(0);
      const auto *Mask = dyn_cast<ConstantSDNode>(Value.getOperand(1));
      if (!Mask) {
        Mask = dyn_cast<ConstantSDNode>(Candidate);
        Candidate = Value.getOperand(1);
      }
      if (!Mask || Mask->getZExtValue() != 0xffffff)
        return Value;
      Value = Candidate;
    }
  }

  SDValue normalizeProgramServicePointer(SDValue Value, const SDLoc &DL) {
    Value = stripProgramPointerNormalization(Value);
    return SDValue(
        CurDAG->getMachineNode(AVM::PROG_CANON_PSEUDO, DL, MVT::i32, Value), 0);
  }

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
      if (isa<ConstantSDNode>(Left) ||
          Left.getOpcode() == AVMISD::PROG_WRAPPER)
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

  // Generic DAG reassociation distributes a shared symbol+index across field
  // displacements. Reconstruct adjacent program loads here, after combining,
  // using the first load's native writeback instead of another symbol+index
  // calculation. In particular, packed 24-bit pointer fields need only one
  // record address, leaving a register pair free for the loaded pointer.
  bool formAdjacentProgramLoadPair() {
    SmallVector<LoadSDNode *, 8> Loads;
    for (SDNode &N : CurDAG->allnodes())
      if (auto *Load = dyn_cast<LoadSDNode>(&N);
          Load && Load->getAddressSpace() == 1 && Load->isSimple() &&
          Load->isUnindexed() &&
          Load->getBasePtr().getValueType() == MVT::i32) {
        EVT VT = Load->getMemoryVT();
        if (VT == MVT::i8 || VT == MVT::i16 || VT == MVT::i24 ||
            VT == MVT::i32 || VT == MVT::f32)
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
        SDValue Indexed = CurDAG->getIndexedLoad(
            SDValue(First, 0), DL, First->getBasePtr(),
            CurDAG->getConstant(Width, DL, MVT::i32), ISD::POST_INC);
        CurDAG->ReplaceAllUsesOfValueWith(SDValue(First, 0), Indexed);
        CurDAG->ReplaceAllUsesOfValueWith(SDValue(First, 1),
                                        Indexed.getValue(2));
        SmallVector<SDValue, 4> Ops(Second->op_begin(), Second->op_end());
        Ops[1] = Indexed.getValue(1);
        SDNode *Updated = CurDAG->UpdateNodeOperands(Second, Ops);
        if (Updated != Second)
          CurDAG->ReplaceAllUsesWith(Second, Updated);
        CurDAG->RemoveDeadNodes();
        return true;
      }
    }
    return false;
  }

  void PreprocessISelDAG() override {
    formAffineStoreValues();
    formSharedDataBases();
    if (OptLevel != CodeGenOptLevel::None)
      while (formAdjacentProgramLoadPair())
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

#include "AVMGenDAGISel.inc"

  enum class ByteExtension { None, Unsigned, Signed };

  bool hasUnsignedByteRange(SDValue Value) const {
    return Value.getOpcode() == ISD::CopyFromReg &&
           Value.getValueType() == MVT::i16 &&
           UnsignedByteInputs.contains(
               cast<RegisterSDNode>(Value.getOperand(1))->getReg());
  }

  ByteExtension classifyByteValue(SDValue Value, SDValue &ByteValue) const {
    if (hasUnsignedByteRange(Value)) {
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
      return Load->getExtensionType() == ISD::SEXTLOAD
                 ? ByteExtension::Signed
                 : ByteExtension::Unsigned;
    }
    if (Value.getValueType() == MVT::i16) {
      KnownBits Known = CurDAG->computeKnownBits(Value);
      APInt HighMask = APInt::getHighBitsSet(16, 8);
      if ((Known.Zero & HighMask) == HighMask) {
        ByteValue = Value;
        return ByteExtension::Unsigned;
      }
      if (CurDAG->ComputeNumSignBits(Value) >= 9) {
        ByteValue = Value;
        return ByteExtension::Signed;
      }
    }
    ByteValue = Value;
    return ByteExtension::None;
  }

  bool getKnownShiftCount(SDValue CountValue, unsigned &Count) const {
    if (const auto *C = dyn_cast<ConstantSDNode>(CountValue)) {
      Count = C->getZExtValue();
      return true;
    }
    KnownBits Known = CurDAG->computeKnownBits(CountValue);
    if (!Known.isConstant())
      return false;
    Count = Known.getConstant().getZExtValue();
    return true;
  }

  bool selectAVMCompare(SDNode *Node) {
    unsigned Opcode;
    switch (Node->getOpcode()) {
    case AVMISD::CMP:
      Opcode = Node->getOperand(0).getValueType() == MVT::i32
                   ? AVM::CMP32_PSEUDO
                   : AVM::CMP16_PSEUDO;
      break;
    case AVMISD::CMPI:
      Opcode = AVM::CMPIS8_PSEUDO;
      break;
    case AVMISD::TST8:
      Opcode = AVM::TST8_PSEUDO;
      break;
    case AVMISD::TST16:
      Opcode = AVM::TST16_PSEUDO;
      break;
    default:
      return false;
    }
    SmallVector<SDValue, 2> Ops(Node->op_begin(), Node->op_end());
    if (Opcode == AVM::CMP32_PSEUDO) {
      for (SDValue &Op : Ops) {
        SDValue Relaxed = stripProgramPointerNormalization(Op);
        if (Relaxed == Op)
          continue;
        Op = SDValue(CurDAG->getMachineNode(AVM::PROG_CANON_PSEUDO, SDLoc(Node),
                                            MVT::i32, Relaxed),
                     0);
      }
    }
    CurDAG->SelectNodeTo(Node, Opcode, MVT::Glue, Ops);
    return true;
  }

  bool selectAVMBranchCC(SDNode *Node) {
    if (Node->getOpcode() != AVMISD::BR_CC)
      return false;
    SDValue Ops[] = {Node->getOperand(1), Node->getOperand(2),
                     Node->getOperand(0), Node->getOperand(3)};
    CurDAG->SelectNodeTo(Node, AVM::BR_CC_PSEUDO, MVT::Other, Ops);
    return true;
  }

  bool selectAVMCSet(SDNode *Node) {
    if (Node->getOpcode() != AVMISD::CSET)
      return false;
    SDValue Ops[] = {Node->getOperand(0), Node->getOperand(1)};
    CurDAG->SelectNodeTo(Node, AVM::CSET_PSEUDO, Node->getValueType(0), Ops);
    return true;
  }

  bool selectAVMCMov(SDNode *Node) {
    if (Node->getOpcode() != AVMISD::CMOV)
      return false;
    unsigned Opcode =
        Node->getValueType(0) == MVT::i32 || Node->getValueType(0) == MVT::f32
            ? AVM::CMOV32_PSEUDO
            : AVM::CMOV16_PSEUDO;
    SDValue Ops[] = {Node->getOperand(0), Node->getOperand(1),
                     Node->getOperand(2), Node->getOperand(3)};
    CurDAG->SelectNodeTo(Node, Opcode, Node->getValueType(0), Ops);
    return true;
  }

  bool selectUnconditionalBranch(SDNode *Node) {
    if (Node->getOpcode() != ISD::BR)
      return false;
    SDValue Ops[] = {Node->getOperand(1), Node->getOperand(0)};
    CurDAG->SelectNodeTo(Node, AVM::JMP_PSEUDO, MVT::Other, Ops);
    return true;
  }

  bool isProgramPointer(SDValue Value) const {
    if (Value.getOpcode() == AVMISD::NORMALIZE_PROGPTR ||
        Value.getOpcode() == AVMISD::PROG_WRAPPER)
      return true;
    if (Value->isMachineOpcode())
      return Value->getMachineOpcode() == AVM::PROG_ADD_PSEUDO ||
             Value->getMachineOpcode() == AVM::PROG_ADDR_PSEUDO;
    if (Value.getOpcode() == ISD::ADD)
      return isProgramPointer(Value.getOperand(0)) ||
             isProgramPointer(Value.getOperand(1));
    return false;
  }

  bool selectI32Binary(SDNode *Node) {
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
    case ISD::AND:
      if (isProgramPointer(Node->getOperand(0))) {
        const auto *Mask = dyn_cast<ConstantSDNode>(Node->getOperand(1));
        if (Mask && Mask->getZExtValue() == 0xffffff) {
          ReplaceUses(SDValue(Node, 0), Node->getOperand(0));
          CurDAG->RemoveDeadNode(Node);
          return true;
        }
      }
      Opcode = AVM::AND32_PSEUDO;
      break;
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

  bool selectI32Constant(SDNode *Node) {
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

  bool selectFloatOperation(SDNode *Node) {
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

  bool selectFloatUtility(SDNode *Node) {
    unsigned Opcode = AVM::FCMP_PSEUDO;
    SmallVector<SDValue, 2> Ops(Node->op_begin(), Node->op_end());
    CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Ops);
    return true;
  }

  bool selectAddSub(SDNode *Node) {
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

  SDValue getMultiplyByteOperand(SDValue Value, SDNode *Multiply) {
    auto *Load = dyn_cast<LoadSDNode>(Value);
    if (!Load || Value.getResNo() != 0 || Load->getMemoryVT() != MVT::i8 ||
        Load->getExtensionType() != ISD::SEXTLOAD)
      return Value;
    for (const SDUse &Use : Load->uses())
      if (Use.getResNo() == 0 && Use.getUser() != Multiply)
        return Value;

    // A widening byte multiply consumes only the low byte. Undo a folded
    // sign extension when it has no other value users, preserving the memory
    // operation (including volatile/indexed loads) and all its chain users.
    // Shared loads retain their extension for users that need the full word.
    SDLoc DL(Load);
    SDValue Byte = CurDAG->getExtLoad(
        ISD::ZEXTLOAD, DL, Value.getValueType(), Load->getChain(),
        Load->getBasePtr(), MVT::i8, Load->getMemOperand());
    if (!Load->isUnindexed())
      Byte = CurDAG->getIndexedLoad(Byte, DL, Load->getBasePtr(),
                                    Load->getOffset(), Load->getAddressingMode());
    ReplaceUses(Load, Byte.getNode());
    HandleSDNode SelectedByte(Byte);
    Select(Byte.getNode());
    return SelectedByte.getValue();
  }

  bool selectMultiply(SDNode *Node) {
    if (Node->getOpcode() != ISD::MUL || Node->getValueType(0) != MVT::i16)
      return false;

    SDValue LeftByte;
    SDValue RightByte;
    ByteExtension Left = classifyByteValue(Node->getOperand(0), LeftByte);
    ByteExtension Right = classifyByteValue(Node->getOperand(1), RightByte);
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
      if ((hasUnsignedByteRange(LHS) || hasUnsignedByteRange(RHS)) &&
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
    } else if (Left == ByteExtension::Signed &&
               Right == ByteExtension::Signed) {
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
      bool SameByte = LHS == RHS;
      LHS = getMultiplyByteOperand(LHS, Node);
      RHS = SameByte ? LHS : getMultiplyByteOperand(RHS, Node);
    }

    SDValue Ops[] = {LHS, RHS};
    CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Ops);
    return true;
  }

  bool selectDivision(SDNode *Node) {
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

  bool selectShift(SDNode *Node) {
    if (Node->getValueType(0) != MVT::i16)
      return false;
    unsigned ShiftOpcode = Node->getOpcode();
    if (ShiftOpcode != ISD::SHL && ShiftOpcode != ISD::SRL &&
        ShiftOpcode != ISD::SRA)
      return false;

    SDValue Value = Node->getOperand(0);
    SDValue CountValue = Node->getOperand(1);
    unsigned Count;
    if (getKnownShiftCount(CountValue, Count)) {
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
        Opcode = OptSize ? AVM::LSL16I_PSEUDO
                         : (Count <= 3 ? AVM::SHL16_SMALL_PSEUDO
                                       : AVM::LSL16I_PSEUDO);
      else if (ShiftOpcode == ISD::SRL)
        Opcode =
            !OptSize && Count == 1 ? AVM::LSR16_1_PSEUDO : AVM::LSR16I_PSEUDO;
      else
        Opcode =
            !OptSize && Count == 1 ? AVM::ASR16_1_PSEUDO : AVM::ASR16I_PSEUDO;

      if (Opcode == AVM::LSR16_1_PSEUDO || Opcode == AVM::ASR16_1_PSEUDO) {
        CurDAG->SelectNodeTo(Node, Opcode, MVT::i16, Value);
      } else {
        SDValue Ops[] = {
            Value, CurDAG->getTargetConstant(Count, SDLoc(Node), MVT::i16)};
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

  bool matchFrameAddress(SDValue Address, int &FrameIndex,
                         int64_t &Offset) const {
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

  bool matchAbsoluteDataAddress(SDValue Address, SDValue &Operand) {
    if (const auto *Imm = dyn_cast<ConstantSDNode>(Address)) {
      if (!AVM::isPagedSRAMAddress(Imm->getZExtValue()))
        return false;
      Operand = CurDAG->getTargetConstant(Imm->getZExtValue(), SDLoc(Address),
                                          MVT::i16);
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
    Operand = CurDAG->getTargetGlobalAddress(
        GA->getGlobal(), SDLoc(Address), MVT::i16,
        GA->getOffset() + ExtraOffset, GA->getTargetFlags());
    return true;
  }

  bool matchDisplacedDataAddress(SDValue Address, SDValue &Base,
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

  SDValue selectSignExtend8(SDValue Value, const SDLoc &DL) {
    SDNode *Sext =
        CurDAG->getMachineNode(AVM::SEXT8_PSEUDO, DL, MVT::i16, Value);
    return SDValue(Sext, 0);
  }

  SDValue extend16To32(SDValue Value, bool IsSigned, const SDLoc &DL) {
    unsigned Opcode = IsSigned ? AVM::SEXT16_32_PSEUDO : AVM::ZEXT16_32_PSEUDO;
    return SDValue(CurDAG->getMachineNode(Opcode, DL, MVT::i32, Value), 0);
  }

  bool selectSignExtend1(SDNode *Node) {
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
                                            MVT::i16, Value, SubReg), 0);
    }

    SDValue Extended;
    if (IsZeroExtended) {
      Extended = SDValue(CurDAG->getMachineNode(AVM::NEG16, DL, MVT::i16,
                                                Value), 0);
    } else {
      SDValue One = SDValue(CurDAG->getMachineNode(
                               AVM::LDI8_PSEUDO, DL, MVT::i16,
                               CurDAG->getTargetConstant(1, DL, MVT::i16)),
                           0);
      SDValue Masked = SDValue(CurDAG->getMachineNode(
                                   AVM::AND16_PSEUDO, DL, MVT::i16, Value,
                                   One), 0);
      Extended = SDValue(CurDAG->getMachineNode(AVM::NEG16, DL, MVT::i16,
                                                Masked), 0);
    }

    if (Node->getValueType(0) == MVT::i32)
      CurDAG->SelectNodeTo(Node, AVM::SEXT16_32_PSEUDO, MVT::i32, Extended);
    else
      ReplaceNode(Node, Extended.getNode());
    return true;
  }

  bool selectExtendOrTruncate32(SDNode *Node) {
    if (Node->getOpcode() == ISD::BUILD_PAIR &&
        Node->getValueType(0) == MVT::i32) {
      SDValue Ops[] = {Node->getOperand(0), Node->getOperand(1)};
      CurDAG->SelectNodeTo(Node, AVM::BUILD_PAIR_PSEUDO, MVT::i32, Ops);
      return true;
    }
    if (Node->getOpcode() == ISD::EXTRACT_ELEMENT &&
        Node->getValueType(0) == MVT::i16 &&
        Node->getOperand(0).getValueType() == MVT::i32) {
      SDValue Ops[] = {
          Node->getOperand(0),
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
      SDNode *Lo =
          CurDAG->getMachineNode(TargetOpcode::EXTRACT_SUBREG, DL, MVT::i16,
                                 Node->getOperand(0), SubReg);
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
      SDNode *Lo =
          CurDAG->getMachineNode(TargetOpcode::EXTRACT_SUBREG, DL, MVT::i16,
                                 Node->getOperand(0), SubReg);
      CurDAG->SelectNodeTo(Node, AVM::SEXT16_32_PSEUDO, MVT::i32,
                           SDValue(Lo, 0));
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
      SDValue Ops[] = {
          Input, CurDAG->getTargetConstant(SubReg, SDLoc(Node), MVT::i32)};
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

  bool selectDataLoad(SDNode *Node) {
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
        matchAbsoluteDataAddress(Address, Symbol)) {
      Opcode = IsByte ? AVM::ABS_LOAD8U_PSEUDO : AVM::ABS_LOAD16_PSEUDO;
      ResultVTs = {MVT::i16, MVT::Other};
      Ops = {Symbol, Load->getChain()};
    } else if (!IsPair && Load->getAddressingMode() == ISD::UNINDEXED &&
               matchDisplacedDataAddress(Address, Base, Displacement)) {
      Opcode = IsByte ? AVM::LOAD8U_DISP_PSEUDO : AVM::LOAD16_DISP_PSEUDO;
      ResultVTs = {MVT::i16, MVT::Other};
      Ops = {
          Base,
          CurDAG->getSignedTargetConstant(Displacement, SDLoc(Node), MVT::i16),
          Load->getChain()};
    } else if (IsIndexed && !IsPair) {
      const auto *Increment = dyn_cast<ConstantSDNode>(Load->getOffset());
      int64_t ExpectedOffset = (IsByte ? 1 : 2) * (IsPreDec ? -1 : 1);
      if (!Increment || Increment->getSExtValue() != ExpectedOffset)
        return false;
      Opcode =
          IsPreDec
              ? (IsByte ? AVM::LOAD8U_PRE_PSEUDO : AVM::LOAD16_PRE_PSEUDO)
              : (IsByte ? AVM::LOAD8U_POST_PSEUDO : AVM::LOAD16_POST_PSEUDO);
      ResultVTs = {MVT::i16, MVT::i16, MVT::Other};
      Ops = {Address, Load->getChain()};
    } else if (Load->getAddressingMode() == ISD::UNINDEXED) {
      Opcode = IsPointer ? AVM::LOAD24_PSEUDO
               : IsPair  ? AVM::LOAD32_PSEUDO
                         : (IsByte ? AVM::LOAD8U_PSEUDO : AVM::LOAD16_PSEUDO);
      ResultVTs = IsPointer
                      ? SmallVector<EVT, 3>{MVT::i32, MVT::i16, MVT::Other}
                      : SmallVector<EVT, 3>{IsPair ? MemoryVT : EVT(MVT::i16),
                                            MVT::Other};
      Ops = {Address, Load->getChain()};
    } else {
      return false;
    }

    SDNode *Result =
        CurDAG->getMachineNode(Opcode, SDLoc(Node), ResultVTs, Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result),
                           {Load->getMemOperand()});
    SDValue Value(Result, 0);
    if (IsSigned)
      Value = selectSignExtend8(Value, SDLoc(Node));
    if (!IsPair && Load->getValueType(0) == MVT::i32)
      Value = extend16To32(Value, Load->getExtensionType() == ISD::SEXTLOAD,
                           SDLoc(Node));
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

  bool selectProgramLoad(SDNode *Node) {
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
    SDNode *Result =
        CurDAG->getMachineNode(Opcode, SDLoc(Node), ResultVTs, Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result),
                           {Load->getMemOperand()});
    SDValue Value(Result, 0);
    if (IsSigned && IsPostInc)
      Value = selectSignExtend8(Value, SDLoc(Node));
    if (!IsPair && Load->getValueType(0) == MVT::i32)
      Value = extend16To32(Value, Load->getExtensionType() == ISD::SEXTLOAD,
                           SDLoc(Node));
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

  bool selectDataStore(SDNode *Node) {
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
        matchAbsoluteDataAddress(Address, Symbol)) {
      Opcode = IsByte ? AVM::ABS_STORE8_PSEUDO : AVM::ABS_STORE16_PSEUDO;
      ResultVTs = {MVT::Other};
      Ops = {Symbol, StoredValue, Store->getChain()};
    } else if (!IsPair && Store->getAddressingMode() == ISD::UNINDEXED &&
               matchDisplacedDataAddress(Address, Base, Displacement)) {
      Opcode = IsByte ? AVM::STORE8_DISP_PSEUDO : AVM::STORE16_DISP_PSEUDO;
      ResultVTs = {MVT::Other};
      Ops = {
          Base,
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

    SDNode *Result =
        CurDAG->getMachineNode(Opcode, SDLoc(Node), ResultVTs, Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result),
                           {Store->getMemOperand()});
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

  bool selectDataAddress(SDNode *Node) {
    if (Node->getOpcode() != AVMISD::WRAPPER)
      return false;
    CurDAG->SelectNodeTo(Node, AVM::DATA_ADDR_PSEUDO, MVT::i16,
                         Node->getOperand(0));
    return true;
  }

  bool selectProgramAddress(SDNode *Node) {
    if (Node->getOpcode() != AVMISD::PROG_WRAPPER)
      return false;
    CurDAG->SelectNodeTo(Node, AVM::PROG_ADDR_PSEUDO, MVT::i32,
                         Node->getOperand(0));
    return true;
  }

  bool selectProgramPointer(SDNode *Node) {
    if (Node->getOpcode() != AVMISD::NORMALIZE_PROGPTR)
      return false;
    CurDAG->SelectNodeTo(Node, AVM::PROG_CANON_PSEUDO, MVT::i32,
                         stripProgramPointerNormalization(Node->getOperand(0)));
    return true;
  }

  void attachSystemServiceMemoryRefs(SDNode *Node,
                                     const AVMSystemServiceInfo &Info,
                                     ArrayRef<SDValue> LogicalOps) {
    MachineFunction &MF = CurDAG->getMachineFunction();
    SmallVector<MachineMemOperand *, 3> MMOs;
    auto GetPointerInfo = [&](SDValue Value,
                              unsigned AddressSpace) -> MachinePointerInfo {
      SmallPtrSet<SDNode *, 8> Visited;
      while (Value && Visited.insert(Value.getNode()).second) {
        if (const auto *GA = dyn_cast<GlobalAddressSDNode>(Value))
          return MachinePointerInfo(GA->getGlobal(), GA->getOffset());
        if (Value->isMachineOpcode() &&
            (Value->getMachineOpcode() == AVM::DATA_ADDR_PSEUDO ||
             Value->getMachineOpcode() == AVM::PROG_ADDR_PSEUDO)) {
          Value = Value.getOperand(0);
          continue;
        }
        switch (Value.getOpcode()) {
        case AVMISD::WRAPPER:
        case AVMISD::PROG_WRAPPER:
        case AVMISD::NORMALIZE_PROGPTR:
        case ISD::BITCAST:
        case ISD::ADDRSPACECAST:
          Value = Value.getOperand(0);
          continue;
        case ISD::CopyFromReg: {
          const auto *RegNode = dyn_cast<RegisterSDNode>(Value.getOperand(1));
          if (!RegNode || !RegNode->getReg().isVirtual())
            return MachinePointerInfo(AddressSpace);

          SDValue Source;
          for (SDNode &Candidate : CurDAG->allnodes()) {
            if (Candidate.getOpcode() != ISD::CopyToReg)
              continue;
            const auto *CandidateReg =
                dyn_cast<RegisterSDNode>(Candidate.getOperand(1));
            if (!CandidateReg || CandidateReg->getReg() != RegNode->getReg())
              continue;
            if (Source)
              return MachinePointerInfo(AddressSpace);
            Source = Candidate.getOperand(2);
          }
          if (!Source)
            return MachinePointerInfo(AddressSpace);
          Value = Source;
          continue;
        }
        default:
          return MachinePointerInfo(AddressSpace);
        }
      }
      return MachinePointerInfo(AddressSpace);
    };

    for (const AVMServiceMemoryAccessInfo &Access : Info.MemoryAccesses) {
      MachinePointerInfo PtrInfo(Access.AddressSpace);
      switch (Access.BaseKind) {
      case AVMServiceMemoryBaseKind::LogicalArgument:
        if (Access.LogicalArgumentIndex < LogicalOps.size())
          PtrInfo = GetPointerInfo(LogicalOps[Access.LogicalArgumentIndex],
                                   Access.AddressSpace);
        if (!PtrInfo.V && !Access.FixedGlobalName.empty())
          if (const GlobalVariable *Framebuffer =
                  MF.getFunction().getParent()->getNamedGlobal(
                      Access.FixedGlobalName))
            // Some IntrArgMemOnly values are already hidden behind virtual
            // registers at O0. The descriptor's fallback keeps their known
            // fixed-global identity without changing the logical base.
            PtrInfo = MachinePointerInfo(Framebuffer);
        break;
      case AVMServiceMemoryBaseKind::FixedGlobal:
        if (const GlobalVariable *GV =
                MF.getFunction().getParent()->getNamedGlobal(
                    Access.FixedGlobalName))
          PtrInfo = MachinePointerInfo(GV);
        break;
      case AVMServiceMemoryBaseKind::UnknownAddressSpace:
        break;
      }

      LocationSize Size = LocationSize::afterPointer();
      switch (Access.SizeKind) {
      case AVMServiceMemorySizeKind::Constant:
        Size = LocationSize::precise(Access.ConstantSize);
        break;
      case AVMServiceMemorySizeKind::LogicalArgument:
        assert(Access.SizeLogicalArgumentIndex < LogicalOps.size() &&
               "invalid service memory-size argument");
        if (const auto *C = dyn_cast<ConstantSDNode>(
                LogicalOps[Access.SizeLogicalArgumentIndex]))
          Size = LocationSize::precise(C->getZExtValue());
        break;
      case AVMServiceMemorySizeKind::AfterPointer:
        break;
      case AVMServiceMemorySizeKind::BeforeOrAfterPointer:
        Size = LocationSize::beforeOrAfterPointer();
        break;
      }
      MMOs.push_back(
          MF.getMachineMemOperand(PtrInfo, Access.Flags, Size, Align(1)));
    }
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Node), MMOs);
  }

  bool selectAVMIntrinsic(SDNode *Node) {
    if (Node->getOpcode() == ISD::INTRINSIC_WO_CHAIN &&
        cast<ConstantSDNode>(Node->getOperand(0))->getZExtValue() == Intrinsic::avm_rempio2) {
      SmallVector<SDValue, 1> Ops{Node->getOperand(1)};
      CurDAG->SelectNodeTo(Node, AVM::FREMPIO2_PSEUDO, Node->getVTList(), Ops);
      return true;
    }

    unsigned IDOperand = Node->getOpcode() == ISD::INTRINSIC_WO_CHAIN ? 0 : 1;
    const auto *IDNode = dyn_cast<ConstantSDNode>(Node->getOperand(IDOperand));
    if (!IDNode)
      return false;
    unsigned ID = IDNode->getZExtValue();

    unsigned Opcode = 0;
    switch (ID) {
#define AVM_SYS_PSEUDO(Pseudo, ID) AVM::Pseudo
#define AVM_NO_PSEUDO(Pseudo, ID) 0
#define AVM_SYS_INTRINSIC(IntrinsicName, Pseudo)                               \
  case Intrinsic::IntrinsicName:                                               \
    if (Pseudo) {                                                              \
      Opcode = Pseudo;                                                         \
      break;                                                                   \
    }                                                                          \
    return false;
#define AVM_NO_INTRINSIC(IntrinsicName, Pseudo)
#define AVM_SYS_DEF(ID, AsmName, PseudoKind, Pseudo, IntrinsicKind,            \
                    IntrinsicName, CostKind, Cost)                             \
  IntrinsicKind(IntrinsicName, PseudoKind(Pseudo, ID))
#include "AVMSystemCalls.inc"
#undef AVM_SYS_PSEUDO
#undef AVM_NO_PSEUDO
#undef AVM_SYS_INTRINSIC
#undef AVM_NO_INTRINSIC
    default:
      return false;
    }

    const AVMSystemServiceInfo &Info = getRequiredAVMSystemServiceInfo(Opcode);
    const bool HasChain = Node->getOpcode() != ISD::INTRINSIC_WO_CHAIN;
    SmallVector<SDValue, 5> LogicalOps;
    if (HasChain)
      LogicalOps.append(Node->op_begin() + 2, Node->op_end());
    else
      LogicalOps.append(Node->op_begin() + 1, Node->op_end());

    SmallVector<SDValue, 5> Ops;
    unsigned PreviousLogicalIndex = 0;
    bool FirstInput = true;
    for (const AVMServiceInputInfo &Input : Info.Inputs) {
      assert(
          (FirstInput || Input.LogicalArgumentIndex >= PreviousLogicalIndex) &&
          "service inputs must be in logical argument order");
      FirstInput = false;
      PreviousLogicalIndex = Input.LogicalArgumentIndex;
      if (!Input.PassToMachine &&
          Input.LogicalArgumentIndex >= LogicalOps.size())
        continue;
      assert(Input.LogicalArgumentIndex < LogicalOps.size() &&
             "intrinsic and service descriptor disagree");
      SDValue Value = LogicalOps[Input.LogicalArgumentIndex];
      switch (Input.PointerPolicy) {
      case AVMServicePointerPolicy::None:
        break;
      case AVMServicePointerPolicy::IgnorePadding:
        Value = stripProgramPointerNormalization(Value);
        break;
      case AVMServicePointerPolicy::RequireNormalized:
        Value = normalizeProgramServicePointer(Value, SDLoc(Node));
        break;
      }
      if (!Input.PassToMachine)
        continue;
      if (Input.Kind == AVMServiceValueKind::I16 &&
          Value.getValueType() != MVT::i16)
        Value = CurDAG->getNode(ISD::ZERO_EXTEND, SDLoc(Node), MVT::i16, Value);
      Ops.push_back(Value);
    }
    if (HasChain)
      Ops.push_back(Node->getOperand(0));

    SDNode *Selected =
        CurDAG->SelectNodeTo(Node, Opcode, Node->getVTList(), Ops);
    attachSystemServiceMemoryRefs(Selected, Info, LogicalOps);
    return true;
  }

  bool selectBSwap32(SDNode *Node) {
    if (Node->getOpcode() != ISD::BSWAP || Node->getValueType(0) != MVT::i32)
      return false;
    CurDAG->SelectNodeTo(Node, AVM::BSWAP32_PSEUDO, MVT::i32,
                         Node->getOperand(0));
    return true;
  }

  bool selectZeroExtend8(SDNode *Node) {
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

  bool selectCall(SDNode *Node) {
    SDValue Callee = Node->getOperand(1);
    bool IsDirect = Callee.getOpcode() == ISD::TargetGlobalAddress ||
                    Callee.getOpcode() == ISD::TargetExternalSymbol;
    unsigned Opcode =
        IsDirect ? AVM::CALL_DIRECT_PSEUDO : AVM::CALL_INDIRECT_PSEUDO;
    if (Node->getOpcode() == AVMISD::TAIL_CALL)
      Opcode = IsDirect ? AVM::TAILCALL_DIRECT_PSEUDO
                        : AVM::TAILCALL_INDIRECT_PSEUDO;
    if (!IsDirect)
      Callee = stripProgramPointerNormalization(Callee);

    unsigned Last = Node->getNumOperands() - 1;
    bool HasGlue = Node->getOperand(Last).getValueType() == MVT::Glue;
    if (HasGlue)
      --Last;

    SmallVector<SDValue, 10> Ops;
    Ops.push_back(Callee);
    for (unsigned I = 2; I <= Last; ++I)
      Ops.push_back(Node->getOperand(I));
    Ops.push_back(Node->getOperand(0));
    if (HasGlue)
      Ops.push_back(Node->getOperand(Node->getNumOperands() - 1));

    SDNode *Call =
        CurDAG->getMachineNode(Opcode, SDLoc(Node), MVT::Other, MVT::Glue, Ops);
    ReplaceUses(SDValue(Node, 0), SDValue(Call, 0));
    ReplaceUses(SDValue(Node, 1), SDValue(Call, 1));
    CurDAG->RemoveDeadNode(Node);
    return true;
  }

  bool selectLoad24(SDNode *Node) {
    const auto *FI = dyn_cast<FrameIndexSDNode>(Node->getOperand(1));
    if (!FI)
      return false;
    SDValue Ops[] = {CurDAG->getTargetFrameIndex(FI->getIndex(), MVT::i16),
                     CurDAG->getTargetConstant(0, SDLoc(Node), MVT::i16),
                     Node->getOperand(0)};
    SDNode *Result = CurDAG->getMachineNode(
        AVM::STACK_LOAD24_PSEUDO, SDLoc(Node), MVT::i32, MVT::Other, Ops);
    ReplaceUses(SDValue(Node, 0), SDValue(Result, 0));
    ReplaceUses(SDValue(Node, 1), SDValue(Result, 1));
    CurDAG->RemoveDeadNode(Node);
    return true;
  }

  bool selectStore24(SDNode *Node) {
    SDValue Ops[] = {
        CurDAG->getTargetConstant(
            cast<ConstantSDNode>(Node->getOperand(2))->getZExtValue(),
            SDLoc(Node), MVT::i16),
        stripProgramPointerNormalization(Node->getOperand(1)),
        Node->getOperand(0)};
    SDNode *Result = CurDAG->getMachineNode(AVM::OUT_STORE24_PSEUDO,
                                            SDLoc(Node), MVT::Other, Ops);
    ReplaceUses(SDValue(Node, 0), SDValue(Result, 0));
    CurDAG->RemoveDeadNode(Node);
    return true;
  }

  bool selectStackLoad(SDNode *Node) {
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
        NeedsI32Extend ? EVT(MVT::i16) : Load->getValueType(0), MVT::Other,
        Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result),
                           {Load->getMemOperand()});
    SDValue Value(Result, 0);
    if (NeedsI32Extend)
      Value = extend16To32(Value, Load->getExtensionType() == ISD::SEXTLOAD,
                           SDLoc(Node));
    ReplaceUses(SDValue(Node, 0), Value);
    ReplaceUses(SDValue(Node, 1), SDValue(Result, 1));
    CurDAG->RemoveDeadNode(Node);
    return true;
  }

  bool selectStackStore(SDNode *Node) {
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
    else if (Store->getMemoryVT() == MVT::i32 ||
             Store->getMemoryVT() == MVT::f32)
      Opcode = AVM::STACK_STORE32_PSEUDO;
    else
      return false;

    SDValue Ops[] = {
        CurDAG->getTargetFrameIndex(FrameIndex, MVT::i16),
        CurDAG->getSignedTargetConstant(Offset, SDLoc(Node), MVT::i16),
        Store->getValue(), Store->getChain()};
    SDNode *Result =
        CurDAG->getMachineNode(Opcode, SDLoc(Node), MVT::Other, Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result),
                           {Store->getMemOperand()});
    ReplaceUses(SDValue(Node, 0), SDValue(Result, 0));
    CurDAG->RemoveDeadNode(Node);
    return true;
  }

  bool selectOutgoingStore(SDNode *Node) {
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
    else if (Store->getMemoryVT() == MVT::i32 ||
             Store->getMemoryVT() == MVT::f32)
      Opcode = AVM::OUT_STORE32_PSEUDO;
    else
      return false;

    SDValue Ops[] = {CurDAG->getTargetConstant(Offset, SDLoc(Node), MVT::i16),
                     Store->getValue(), Store->getChain()};
    SDNode *Result =
        CurDAG->getMachineNode(Opcode, SDLoc(Node), MVT::Other, Ops);
    CurDAG->setNodeMemRefs(cast<MachineSDNode>(Result),
                           {Store->getMemOperand()});
    ReplaceUses(SDValue(Node, 0), SDValue(Result, 0));
    CurDAG->RemoveDeadNode(Node);
    return true;
  }

  bool selectFrameIndex(SDNode *Node) {
    const auto *FI = cast<FrameIndexSDNode>(Node);
    SDValue TFI =
        CurDAG->getTargetFrameIndex(FI->getIndex(), Node->getValueType(0));
    CurDAG->SelectNodeTo(Node, AVM::FRAMEADDR_PSEUDO, Node->getValueType(0),
                         TFI,
                         CurDAG->getTargetConstant(0, SDLoc(Node), MVT::i16));
    return true;
  }

  bool selectFrameAddress(SDNode *Node) {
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

  void Select(SDNode *Node) override {
    if (Node->isMachineOpcode()) {
      Node->setNodeId(-1);
      return;
    }
    switch (Node->getOpcode()) {
    case AVMISD::BR_CC:
      selectAVMBranchCC(Node);
      return;
    case AVMISD::CALL:
    case AVMISD::TAIL_CALL:
      selectCall(Node);
      return;
    case AVMISD::FCMP:
      selectFloatUtility(Node);
      return;
    case AVMISD::CMOV:
      selectAVMCMov(Node);
      return;
    case AVMISD::CMP:
    case AVMISD::CMPI:
    case AVMISD::TST8:
    case AVMISD::TST16:
      selectAVMCompare(Node);
      return;
    case AVMISD::BOOL:
      CurDAG->SelectNodeTo(Node, AVM::BOOL16_PSEUDO, MVT::i16,
                           Node->getOperand(0));
      return;
    case AVMISD::CSET:
      selectAVMCSet(Node);
      return;
    case AVMISD::NORMALIZE_PROGPTR:
      selectProgramPointer(Node);
      return;
    case AVMISD::PROG_WRAPPER:
      selectProgramAddress(Node);
      return;
    case AVMISD::LOAD24:
      if (selectLoad24(Node))
        return;
      break;
    case AVMISD::STORE24:
      selectStore24(Node);
      return;
    case ISD::INTRINSIC_VOID:
    case ISD::INTRINSIC_W_CHAIN:
    case ISD::INTRINSIC_WO_CHAIN:
      if (selectAVMIntrinsic(Node))
        return;
      break;
    case ISD::LOAD:
      if (selectStackLoad(Node) || selectProgramLoad(Node) ||
          selectDataLoad(Node))
        return;
      break;
    case ISD::STORE:
      if (selectStackStore(Node) || selectOutgoingStore(Node) ||
          selectDataStore(Node))
        return;
      break;
    case ISD::AND:
      if (selectI32Binary(Node))
        return;
      if (selectZeroExtend8(Node))
        return;
      break;
    case ISD::OR:
    case ISD::XOR:
      if (selectI32Binary(Node))
        return;
      break;
    case ISD::ADD:
      if (selectFrameAddress(Node))
        return;
      if (selectI32Binary(Node))
        return;
      if (selectAddSub(Node))
        return;
      break;
    case ISD::SUB:
      if (selectI32Binary(Node))
        return;
      if (selectAddSub(Node))
        return;
      break;
    case ISD::BITCAST:
      // Float kernels inspect and construct IEEE words. Both types use the
      // same register pairs. Use a coalescible class copy so inspecting IEEE
      // fields does not introduce moves or constrain register allocation.
      if ((Node->getValueType(0) == MVT::f32 &&
           Node->getOperand(0).getValueType() == MVT::i32) ||
          (Node->getValueType(0) == MVT::i32 &&
           Node->getOperand(0).getValueType() == MVT::f32)) {
        SDValue RC = CurDAG->getTargetConstant(AVM::GPR32RegClassID, SDLoc(Node),
                                             MVT::i16);
        CurDAG->SelectNodeTo(Node, TargetOpcode::COPY_TO_REGCLASS,
                            Node->getValueType(0), Node->getOperand(0), RC);
        return;
      }
      break;
    case ISD::BSWAP:
      if (selectBSwap32(Node))
        return;
      break;
    case ISD::Constant:
    case ISD::ConstantFP:
      if (selectI32Constant(Node))
        return;
      break;
    case ISD::ZERO_EXTEND:
    case ISD::BUILD_PAIR:
    case ISD::EXTRACT_ELEMENT:
    case ISD::ANY_EXTEND:
    case ISD::SIGN_EXTEND:
    case ISD::SIGN_EXTEND_INREG:
    case ISD::TRUNCATE:
      if (selectSignExtend1(Node))
        return;
      if (selectExtendOrTruncate32(Node))
        return;
      break;
    case ISD::FADD:
    case ISD::FSUB:
    case ISD::FMUL:
    case ISD::FDIV:
    case ISD::FMINNUM:
    case ISD::FMAXNUM:
    case ISD::FNEG:
    case ISD::FABS:
    case ISD::FTRUNC:
    case ISD::FFLOOR:
    case ISD::FCEIL:
    case ISD::FROUND:
    case ISD::FREM:
    case ISD::FMA:
    case ISD::FSQRT:
    case ISD::SINT_TO_FP:
    case ISD::UINT_TO_FP:
    case ISD::FP_TO_SINT:
    case ISD::FP_TO_UINT:
      if (selectFloatOperation(Node))
        return;
      break;
    case ISD::MUL:
      if (selectMultiply(Node))
        return;
      break;
    case ISD::UDIV:
    case ISD::UREM:
    case ISD::SDIV:
    case ISD::SREM:
      if (selectDivision(Node))
        return;
      break;
    case ISD::SHL:
    case ISD::SRL:
    case ISD::SRA:
      if (selectShift(Node))
        return;
      break;
    case ISD::BR:
      selectUnconditionalBranch(Node);
      return;
    case ISD::FrameIndex:
      selectFrameIndex(Node);
      return;
    case AVMISD::WRAPPER:
      selectDataAddress(Node);
      return;
    default:
      break;
    }
    SelectCode(Node);
  }
};

class AVMDAGToDAGISelLegacy final : public SelectionDAGISelLegacy {
public:
  static char ID;
  AVMDAGToDAGISelLegacy(AVMTargetMachine &TM, CodeGenOptLevel OptLevel)
      : SelectionDAGISelLegacy(
            ID, std::make_unique<AVMDAGToDAGISel>(TM, OptLevel)) {}
};
} // namespace

char AVMDAGToDAGISelLegacy::ID = 0;

INITIALIZE_PASS(AVMDAGToDAGISelLegacy, DEBUG_TYPE, PASS_NAME, false, false)

FunctionPass *llvm::createAVMISelDag(AVMTargetMachine &TM,
                                     CodeGenOptLevel OptLevel) {
  return new AVMDAGToDAGISelLegacy(TM, OptLevel);
}
