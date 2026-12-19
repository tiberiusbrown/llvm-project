//===- AVMPrivateSpillCleanup.cpp - Private spill cleanup -----------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVM.h"
#include "AVMInstrInfo.h"
#include "AVMSubtarget.h"
#include "AVMSystemServiceInfo.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/LiveStacks.h"
#include "llvm/CodeGen/MachineDominators.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/CodeGen/SlotIndexes.h"
#include "llvm/InitializePasses.h"
#include <optional>

using namespace llvm;

namespace {
struct StackAccess {
  int FI;
  uint64_t Offset;
  unsigned Size;
};

static std::optional<StackAccess> stackAccess(const MachineInstr &MI) {
  unsigned Size;
  switch (MI.getOpcode()) {
  case AVM::STACK_LOAD8U_PSEUDO:
  case AVM::STACK_LOAD8S_PSEUDO:
  case AVM::STACK_STORE8_PSEUDO:
    Size = 1;
    break;
  case AVM::STACK_LOAD16_PSEUDO:
  case AVM::STACK_STORE16_PSEUDO:
    Size = 2;
    break;
  case AVM::STACK_LOAD24_PSEUDO:
  case AVM::STACK_STORE24_PSEUDO:
    Size = 3;
    break;
  case AVM::STACK_LOAD32_PSEUDO:
  case AVM::STACK_STORE32_PSEUDO:
    Size = 4;
    break;
  default:
    return std::nullopt;
  }
  unsigned FIOp = MI.mayLoad() ? 1 : 0;
  if (!MI.getOperand(FIOp).isFI() || !MI.getOperand(FIOp + 1).isImm() ||
      MI.getOperand(FIOp + 1).getImm() < 0)
    return std::nullopt;
  return StackAccess{MI.getOperand(FIOp).getIndex(),
                     uint64_t(MI.getOperand(FIOp + 1).getImm()), Size};
}

// ABI calls and ordinary IR memory accesses cannot observe private spills.
// Unannotated memory operations and opaque assembly do not supply that proof.
static bool isBarrier(const MachineInstr &MI) {
  if (MI.isBundled())
    return true;
  return !MI.isCall() && !MI.isReturn() &&
         !isAVMSystemService(MI.getOpcode()) && !MI.isMetaInstruction() &&
         ((MI.hasUnmodeledSideEffects() && !MI.isTerminator()) ||
          (MI.mayLoadOrStore() &&
           (MI.memoperands_empty() ||
            any_of(MI.memoperands(), [](const MachineMemOperand *MMO) {
              return !MMO->getValue() && !MMO->getPseudoValue();
            }))));
}

static DenseMap<int, const MachineInstr *>
uniqueSpillStores(const MachineFunction &MF, const DenseSet<int> &Slots) {
  DenseMap<int, const MachineInstr *> Stores;
  for (const MachineBasicBlock &MBB : MF)
    for (const MachineInstr &MI : MBB.instrs()) {
      if (auto Access = stackAccess(MI); Access && Slots.contains(Access->FI)) {
        if (MI.mayStore()) {
          auto [It, Inserted] = Stores.try_emplace(Access->FI, &MI);
          if (!Inserted)
            It->second = nullptr;
        }
      } else if (isBarrier(MI)) {
        return {};
      }
    }
  return Stores;
}

static bool
foldSpilledComplement(MachineInstr &Load, const StackAccess &Access,
                      const MachineInstr &Store, const AVMInstrInfo &TII,
                      std::optional<MachineDominatorTree> &DomTree) {
  if (Load.getOpcode() != AVM::STACK_LOAD16_PSEUDO || Access.Offset != 0 ||
      Store.getOpcode() != AVM::STACK_STORE16_PSEUDO ||
      Store.getOperand(1).getImm() != 0 || Store.getOperand(2).isUndef())
    return false;

  const MachineInstr *Imm = Store.getPrevNode();
  if (!Imm || Imm->getOpcode() != AVM::LDI16_PSEUDO ||
      !Imm->getOperand(1).isImm() ||
      uint16_t(Imm->getOperand(1).getImm()) != UINT16_MAX ||
      Imm->getOperand(0).getReg() != Store.getOperand(2).getReg())
    return false;

  MachineInstr *Xor = Load.getNextNode();
  if (!Xor || Xor->getOpcode() != AVM::XOR16_PSEUDO || Xor->isBundled() ||
      Xor->getNumOperands() != 3)
    return false;
  Register Mask = Load.getOperand(0).getReg();
  Register Dst = Xor->getOperand(0).getReg();
  const MachineOperand &RHS = Xor->getOperand(2);
  if (RHS.getReg() != Mask || !RHS.isKill() || RHS.isUndef() || Mask == Dst ||
      Xor->getOperand(1).getReg() != Dst || Xor->getOperand(1).isUndef())
    return false;

  // The sole full-word write must execute before the reload on every path.
  if (!DomTree)
    DomTree.emplace(*Load.getMF());
  if (!DomTree->isReachableFromEntry(Load.getParent()) ||
      !DomTree->dominates(&Store, &Load))
    return false;

  Xor->removeOperand(2);
  Xor->setDesc(TII.get(AVM::NOT16));
  return true;
}

// Prove the relation Reg == Slot rather than a single reaching value. Two
// arms of a diamond can store different words and still agree on the register
// holding the current contents of the slot at the join.
static bool forwardIncomingWord(MachineInstr &Load, const StackAccess &Slot,
                                const AVMRegisterInfo &TRI) {
  if (Load.getOpcode() != AVM::STACK_LOAD16_PSEUDO ||
      !Load.getMF()->getRegInfo().tracksLiveness() ||
      Load.peekDebugInstrNum() || Load.getNumOperands() != 4 ||
      Load.getOperand(0).getSubReg())
    return false;
  Register Reg = Load.getOperand(0).getReg();
  if (!AVM::GPR16RegClass.contains(Reg))
    return false;

  SmallVector<MachineBasicBlock *, 8> Worklist{Load.getParent()};
  SmallPtrSet<MachineBasicBlock *, 8> Visited;
  SmallVector<MachineBasicBlock *, 8> LiveIn;
  unsigned Budget = 96;
  bool FoundStore = false;
  while (!Worklist.empty()) {
    MachineBasicBlock *MBB = Worklist.pop_back_val();
    if (!Visited.insert(MBB).second)
      continue;
    // Reject backedges into the load block so its own reload cannot serve as
    // proof.
    auto I = MBB == Load.getParent() ? Load.getIterator() : MBB->instr_end();
    bool Defined = false;
    while (I != MBB->instr_begin()) {
      MachineInstr &MI = *--I;
      if (!Budget-- || MI.isCall() || MI.isInlineAsm() ||
          MI.modifiesRegister(Reg, &TRI) ||
          MI.modifiesRegister(AVM::SP, &TRI) || isBarrier(MI))
        return false;
      if (!MI.mayStore())
        continue;
      auto Store = stackAccess(MI);
      if (!Store || Store->FI != Slot.FI)
        continue;
      if (MI.getOpcode() != AVM::STACK_STORE16_PSEUDO ||
          Store->Offset != Slot.Offset || MI.getOperand(2).getReg() != Reg ||
          MI.getOperand(2).isUndef() || MI.getOperand(2).getSubReg())
        return false;
      Defined = FoundStore = true;
      break;
    }
    if (Defined)
      continue;
    if (MBB->isEntryBlock() || MBB->pred_empty() || MBB->isEHPad() ||
        MBB->hasAddressTaken() || MBB->pred_size() > Budget)
      return false;
    LiveIn.push_back(MBB);
    Budget -= MBB->pred_size();
    for (MachineBasicBlock *Pred : MBB->predecessors()) {
      if (Pred == Load.getParent())
        return false;
      Worklist.push_back(Pred);
    }
  }
  if (!FoundStore)
    return false;
  for (MachineBasicBlock *MBB : LiveIn)
    if (!MBB->isLiveIn(Reg)) {
      MBB->addLiveIn(Reg);
      MBB->sortUniqueLiveIns();
    }
  return true;
}

class AVMPrivateSpillCleanup final : public MachineFunctionPass {
public:
  static char ID;
  AVMPrivateSpillCleanup() : MachineFunctionPass(ID) {}

  StringRef getPassName() const override { return "AVM private spill cleanup"; }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
    AU.addPreserved<SlotIndexesWrapperPass>();
    // Removing accesses only shortens stack lifetimes. The existing intervals
    // remain conservative for coloring, which ignores removed frame objects.
    AU.addPreserved<LiveStacksWrapperLegacy>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    MachineFrameInfo &MFI = MF.getFrameInfo();
    const auto &TII = *MF.getSubtarget<AVMSubtarget>().getInstrInfo();
    const auto &TRI = TII.getRegisterInfo();
    auto *Wrapper = getAnalysisIfAvailable<SlotIndexesWrapperPass>();
    SlotIndexes *Indexes = Wrapper ? &Wrapper->getSI() : nullptr;

    DenseSet<int> Slots, DebugSlots;
    for (int FI = 0, E = MFI.getObjectIndexEnd(); FI != E; ++FI)
      if (MFI.isSpillSlotObjectIndex(FI) && !MFI.isDeadObjectIndex(FI))
        Slots.insert(FI);
    // Exclude escaping addresses, ordered accesses and malformed ranges before
    // using the fact that different spill objects cannot alias one another.
    for (MachineBasicBlock &MBB : MF)
      for (MachineInstr &MI : MBB.instrs()) {
        // A debug location does not expose an address to the program. Its
        // contents must remain valid, but a redundant reload can disappear.
        if (MI.isDebugInstr()) {
          for (const MachineOperand &MO : MI.operands())
            if (MO.isFI())
              DebugSlots.insert(MO.getIndex());
          continue;
        }
        auto Access = stackAccess(MI);
        for (const MachineOperand &MO : MI.operands())
          if (MO.isFI() && Slots.contains(MO.getIndex()) &&
              (!Access || MI.isBundled() || Access->FI != MO.getIndex() ||
               MI.hasOrderedMemoryRef() ||
               uint64_t(Access->Offset) + Access->Size >
                   uint64_t(MFI.getObjectSize(Access->FI))))
            Slots.erase(MO.getIndex());
        for (const MachineMemOperand *MMO : MI.memoperands())
          if (const auto *PSV = dyn_cast_or_null<FixedStackPseudoSourceValue>(
                  MMO->getPseudoValue()))
            if (!Access || MI.isBundled() ||
                PSV->getFrameIndex() != Access->FI ||
                uint64_t(MMO->getOffset()) != Access->Offset ||
                MMO->getSize() != LocationSize::precise(Access->Size) ||
                MI.hasOrderedMemoryRef())
              Slots.erase(PSV->getFrameIndex());
      }
    if (Slots.empty())
      return false;

    // Check for private, single-definition all-ones words before forwarding
    // can change their reloads. Byte liveness below removes any dead stores.
    DenseMap<int, const MachineInstr *> Stores;
    if (MF.getRegInfo().tracksLiveness())
      Stores = uniqueSpillStores(MF, Slots);
    std::optional<MachineDominatorTree> DomTree;
    auto Erase = [&](MachineInstr &MI) {
      if (Indexes)
        Indexes->removeMachineInstrFromMaps(MI);
      MI.eraseFromParent();
    };
    bool Changed = false;
    DenseSet<MCRegister> Extended;
    for (MachineBasicBlock &MBB : MF) {
      struct SavedValue {
        uint64_t Offset;
        unsigned Size;
        unsigned Value;
      };
      DenseMap<int, SavedValue> Available;
      // Value identities retain all copies of a saved value, including copies
      // made before the store. Overwriting one carrier must not hide another.
      DenseMap<Register, unsigned> Values;
      unsigned NextValue = 0;
      for (MCPhysReg Reg : AVM::GPR16RegClass)
        Values[Reg] = ++NextValue;
      for (MCPhysReg Reg : AVM::GPR32RegClass)
        Values[Reg] = ++NextValue;
      for (MachineInstr &Original : make_early_inc_range(MBB)) {
        if (Original.isDebugInstr())
          continue;
        MachineInstr *MI = &Original;
        auto Access = stackAccess(*MI);
        bool Private = Access && Slots.contains(Access->FI);
        if (Private && MI->mayLoad())
          if (const MachineInstr *Store = Stores.lookup(Access->FI);
              Store &&
              foldSpilledComplement(*MI, *Access, *Store, TII, DomTree)) {
            Erase(*MI);
            Changed = true;
            continue;
          }
        if (!Private && isBarrier(*MI))
          Available.clear();

        SmallVector<std::pair<Register, unsigned>, 3> Results;
        if (Private && MI->mayLoad() &&
            (Access->Size == 2 || Access->Size == 4)) {
          auto It = Available.find(Access->FI);
          bool Known = It != Available.end() &&
                       It->second.Offset == Access->Offset &&
                       It->second.Size == Access->Size;
          Register Dst = MI->getOperand(0).getReg(), Src;
          unsigned Value = Known ? It->second.Value : ++NextValue;
          const auto &RC =
              Access->Size == 2 ? AVM::GPR16RegClass : AVM::GPR32RegClass;
          if (Values.lookup(Dst) == Value)
            Src = Dst;
          else if (Known)
            for (MCPhysReg Reg : RC)
              if (Values.lookup(Reg) == Value) {
                Src = Reg;
                break;
              }
          if (!Src && !Known && forwardIncomingWord(*MI, *Access, TRI))
            Src = Dst;
          if (Src) {
            // Forwarding extends this physical register's use past any earlier
            // kill flags, including uses of its overlapping register pair.
            for (MCRegAliasIterator Alias(Src, &TRI, true); Alias.isValid();
                 ++Alias)
              Extended.insert(*Alias);
            if (Src == Dst) {
              Erase(*MI);
              Changed = true;
              continue;
            }
            auto Copy = BuildMI(MBB, *MI, MI->getDebugLoc(),
                                TII.get(TargetOpcode::COPY), Dst)
                            .addReg(Src);
            if (Indexes)
              Indexes->replaceMachineInstrInMaps(*MI, *Copy);
            MI->eraseFromParent();
            MI = Copy;
            Changed = true;
          } else {
            Results.emplace_back(Dst, Value);
            Available[Access->FI] = {Access->Offset, Access->Size, Value};
          }
        }

        if ((MI->isCopy() || MI->getOpcode() == AVM::COPY16_PSEUDO ||
             MI->getOpcode() == AVM::COPY32_PSEUDO) &&
            !MI->getOperand(1).isUndef() && !MI->getOperand(0).getSubReg() &&
            !MI->getOperand(1).getSubReg()) {
          Register Dst = MI->getOperand(0).getReg();
          Register Src = MI->getOperand(1).getReg();
          if (Values.count(Dst) && Values.count(Src)) {
            Results.emplace_back(Dst, Values.lookup(Src));
            if (AVM::GPR32RegClass.contains(Dst, Src))
              for (unsigned Sub : {AVM::sub_lo16, AVM::sub_hi16})
                Results.emplace_back(TRI.getSubReg(Dst, Sub),
                                     Values.lookup(TRI.getSubReg(Src, Sub)));
          }
        }
        if (Private && MI->mayStore()) {
          Available.erase(Access->FI);
          if ((Access->Size == 2 || Access->Size == 4) &&
              !MI->getOperand(2).isUndef())
            Available[Access->FI] = {Access->Offset, Access->Size,
                                     Values.lookup(MI->getOperand(2).getReg())};
        }
        bool UnknownClobbers =
            MI->isBundled() ||
            (MI->isCall() && !isAVMSystemService(MI->getOpcode()) &&
             none_of(MI->operands(),
                     [](const MachineOperand &MO) { return MO.isRegMask(); }));
        for (auto &Entry : Values)
          if (UnknownClobbers || MI->modifiesRegister(Entry.first, &TRI))
            Entry.second = ++NextValue;
        for (auto [Reg, Value] : Results)
          Values[Reg] = Value;
      }
    }

    for (MCRegister Reg : Extended)
      MF.getRegInfo().clearKillFlags(Reg);

    // Keep all stores that back debug locations, even without a machine use.
    for (int FI : DebugSlots)
      Slots.erase(FI);
    if (Slots.empty())
      return Changed;

    // Forwarding may remove the last reader of a saved value. Compute byte
    // liveness over the CFG, independently of physical register liveness, so
    // partial overlaps, successor reads and loop-carried spills are respected.
    DenseMap<int, unsigned> SlotStart;
    unsigned NumBytes = 0;
    for (int FI : Slots) {
      SlotStart[FI] = NumBytes;
      NumBytes += MFI.getObjectSize(FI);
    }
    struct BlockLiveness {
      SmallBitVector Use, Def, In;
    };
    DenseMap<const MachineBasicBlock *, BlockLiveness> Liveness;
    for (MachineBasicBlock &MBB : MF) {
      SmallBitVector Use(NumBytes), Def(NumBytes);
      for (MachineInstr &MI : MBB) {
        if (MI.isDebugInstr())
          continue;
        auto Access = stackAccess(MI);
        if (Access && Slots.contains(Access->FI)) {
          unsigned Start = SlotStart.lookup(Access->FI) + Access->Offset;
          for (unsigned I = Start, E = Start + Access->Size; I != E; ++I)
            if (MI.mayStore())
              Def.set(I);
            else if (!Def.test(I))
              Use.set(I);
        } else if (isBarrier(MI)) {
          SmallBitVector Unwritten = Def;
          Unwritten.flip();
          Use |= Unwritten;
        }
      }
      Liveness[&MBB] = {std::move(Use), std::move(Def),
                        SmallBitVector(NumBytes)};
    }
    bool Again;
    do {
      Again = false;
      for (MachineBasicBlock &MBB : reverse(MF)) {
        auto &Live = Liveness[&MBB];
        SmallBitVector In(NumBytes);
        for (const MachineBasicBlock *Succ : MBB.successors())
          In |= Liveness[Succ].In;
        In.reset(Live.Def);
        In |= Live.Use;
        if (In != Live.In) {
          Live.In = std::move(In);
          Again = true;
        }
      }
    } while (Again);

    for (MachineBasicBlock &MBB : MF) {
      SmallBitVector Live(NumBytes);
      for (const MachineBasicBlock *Succ : MBB.successors())
        Live |= Liveness[Succ].In;
      SmallVector<std::pair<MachineInstr *, unsigned>, 2> NarrowStores;
      for (MachineInstr &MI : make_early_inc_range(reverse(MBB))) {
        if (MI.isDebugInstr())
          continue;
        auto Access = stackAccess(MI);
        if (!Access || !Slots.contains(Access->FI)) {
          if (isBarrier(MI))
            Live.set();
          continue;
        }
        unsigned Start = SlotStart.lookup(Access->FI) + Access->Offset;
        unsigned End = Start + Access->Size;
        if (MI.mayLoad()) {
          Live.set(Start, End);
          continue;
        }
        if (!Live.test_any(Start, End)) {
          Erase(MI);
          Changed = true;
          continue;
        }
        if (MI.getOpcode() == AVM::STACK_STORE32_PSEUDO &&
            MI.hasOneMemOperand() && !MFI.isAliasedObjectIndex(Access->FI)) {
          bool NeedLow = Live.test_any(Start, Start + 2);
          bool NeedHigh = Live.test_any(Start + 2, End);
          const MachineOperand &Src = MI.getOperand(2);
          const MachineMemOperand *MMO = *MI.memoperands_begin();
          const auto *PSV = dyn_cast_or_null<FixedStackPseudoSourceValue>(
              MMO->getPseudoValue());
          if (NeedLow != NeedHigh && Src.isReg() && !Src.getSubReg() &&
              AVM::GPR32RegClass.contains(Src.getReg()) && MMO->isStore() &&
              !MMO->isLoad() && !MMO->isAtomic() && !MMO->isVolatile() && PSV &&
              PSV->getFrameIndex() == Access->FI &&
              uint64_t(MMO->getOffset()) == Access->Offset &&
              MMO->getSize() == LocationSize::precise(4))
            NarrowStores.emplace_back(&MI, NeedHigh ? 2 : 0);
        }
        Live.reset(Start, End);
      }
      if (NarrowStores.empty())
        continue;

      // A wide use can read a partially defined pair. Check that the retained
      // word can be used on its own before replacing that use.
      const bool TracksLiveness = MF.getRegInfo().tracksLiveness();
      LivePhysRegs LiveRegs(TRI);
      if (TracksLiveness)
        LiveRegs.addLiveInsNoPristines(MBB);
      SmallVector<std::pair<MCPhysReg, const MachineOperand *>, 8> Clobbers;
      for (MachineInstr &MI : MBB) {
        if (&MI == NarrowStores.back().first) {
          unsigned WordOffset = NarrowStores.pop_back_val().second;
          MachineOperand &Src = MI.getOperand(2);
          Register Word = TRI.getSubReg(
              Src.getReg(), WordOffset ? AVM::sub_hi16 : AVM::sub_lo16);
          if (!TracksLiveness || Src.isUndef() || LiveRegs.contains(Word)) {
            const MachineMemOperand *MMO = *MI.memoperands_begin();
            MachinePointerInfo Ptr =
                MMO->getPointerInfo().getWithOffset(WordOffset);
            // Rewrite in place to keep the instruction's slot index.
            MI.setDesc(TII.get(AVM::STACK_STORE16_PSEUDO));
            MI.getOperand(1).setImm(MI.getOperand(1).getImm() + WordOffset);
            Src.setReg(Word);
            Src.setIsKill(false);
            Src.setIsRenamable(false);
            MI.setMemRefs(MF,
                          {MF.getMachineMemOperand(MMO, Ptr, LLT::scalar(16))});
            Changed = true;
          }
          if (NarrowStores.empty())
            break;
        }
        if (TracksLiveness && !MI.isDebugInstr()) {
          LiveRegs.removeDefs(MI);
          Clobbers.clear();
          LiveRegs.stepForward(MI, Clobbers);
        }
      }
    }

    // Retain objects referenced by instructions or debug information.
    for (MachineBasicBlock &MBB : MF)
      for (MachineInstr &MI : MBB.instrs())
        for (const MachineOperand &MO : MI.operands())
          if (MO.isFI())
            Slots.erase(MO.getIndex());
    for (int FI : Slots) {
      MFI.RemoveStackObject(FI);
      Changed = true;
    }
    return Changed;
  }
};
} // namespace

char AVMPrivateSpillCleanup::ID = 0;
INITIALIZE_PASS(AVMPrivateSpillCleanup, "avm-private-spill-cleanup",
                "AVM private spill cleanup", false, false)

FunctionPass *llvm::createAVMPrivateSpillCleanupPass() {
  return new AVMPrivateSpillCleanup();
}
