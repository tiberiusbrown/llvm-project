//===- AVMLateCompare.cpp - Post-allocation comparison reuse --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVMInstrInfo.h"
#include "AVMLatePeephole.h"
#include "MCTargetDesc/AVMConditionOpcodes.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include <cstdint>
#include <iterator>
#include <optional>

using namespace llvm;

namespace {

struct Compare {
  MachineInstr *Def;
  unsigned Opcode;
  Register Left, Right;
  int64_t Immediate = 0;
};

static bool isPhysicalUse(const MachineOperand &MO) {
  return MO.isReg() && MO.isUse() && MO.getReg().isPhysical() &&
         !MO.getSubReg() && !MO.isUndef();
}

static std::optional<Compare> getCompare(MachineInstr &MI) {
  unsigned Opcode = MI.getOpcode();
  if (Opcode == AVM::CMP_RR)
    Opcode = AVM::CMP;
  if (Opcode == AVM::COLDCMPIS8)
    Opcode = AVM::CMPIS8;
  if (Opcode != AVM::CMP && Opcode != AVM::CMP32 && Opcode != AVM::CMPIS8)
    return std::nullopt;
  if (MI.getNumOperands() != 3 || !isPhysicalUse(MI.getOperand(0)))
    return std::nullopt;
  const MachineOperand &Def = MI.getOperand(2);
  if (!Def.isReg() || !Def.isImplicit() || !Def.isDef() ||
      Def.getReg() != AVM::CC)
    return std::nullopt;

  Register Left = MI.getOperand(0).getReg();
  const MachineOperand &Right = MI.getOperand(1);
  if (Opcode == AVM::CMPIS8 && Right.isImm())
    return Compare{&MI, Opcode, Left, Register(), Right.getImm()};
  if (Opcode != AVM::CMPIS8 && isPhysicalUse(Right))
    return Compare{&MI, Opcode, Left, Right.getReg()};
  return std::nullopt;
}

static bool hasUnknownEffects(const MachineInstr &MI) {
  if (MI.isBundled() || MI.isInlineAsm() || MI.isCall() ||
      MI.hasUnmodeledSideEffects())
    return true;
  return MI.isBranch() && ((!AVM::isConditionalBranch(MI.getOpcode()) &&
                            !AVM::isDirectJump(MI.getOpcode())) ||
                           !MI.getOperand(0).isMBB());
}

static bool modifiesOperands(const MachineInstr &MI, const Compare &Cmp,
                             const AVMRegisterInfo &TRI) {
  return MI.modifiesRegister(Cmp.Left, &TRI) ||
         (Cmp.Right && MI.modifiesRegister(Cmp.Right, &TRI));
}

static std::optional<Compare> getIncomingCompare(MachineBasicBlock &MBB,
                                                 const AVMRegisterInfo &TRI) {
  if (!MBB.getParent()->getRegInfo().tracksLiveness() || MBB.pred_size() != 1 ||
      MBB.isEntryBlock() || MBB.isEHPad() || MBB.hasAddressTaken())
    return std::nullopt;
  MachineBasicBlock &Pred = **MBB.pred_begin();
  if (&Pred == &MBB)
    return std::nullopt;

  for (auto I = Pred.end(); I != Pred.begin();) {
    MachineInstr &MI = *--I;
    if (hasUnknownEffects(MI))
      return std::nullopt;
    if (!MI.modifiesRegister(AVM::CC, &TRI))
      continue;
    auto Cmp = getCompare(MI);
    if (Cmp && llvm::none_of(make_range(std::next(I), Pred.end()),
                             [&](const MachineInstr &After) {
                               return modifiesOperands(After, *Cmp, TRI);
                             }))
      return Cmp;
    return std::nullopt;
  }
  return std::nullopt;
}

static bool isEqualityReader(unsigned Opcode) {
  for (AVMCC::CondCode CC : {AVMCC::EQ, AVMCC::NE}) {
    const AVM::ConditionOpcodes &Ops = AVM::Conditions[CC];
    if (Opcode == Ops.CSet || Opcode == Ops.CMov || Opcode == Ops.RelaxBranch ||
        Opcode == Ops.Branch8 || Opcode == Ops.Branch16)
      return true;
  }
  return false;
}

static bool compareFlagsLiveOut(const MachineBasicBlock &MBB,
                                const AVMRegisterInfo &TRI) {
  // CC is reserved. Its live-in list entry can be absent even when the flags
  // reach a reader, so follow CFG paths to the next definition.
  SmallVector<const MachineBasicBlock *, 8> Worklist(MBB.succ_begin(),
                                                     MBB.succ_end());
  SmallPtrSet<const MachineBasicBlock *, 8> Visited;
  while (!Worklist.empty()) {
    const MachineBasicBlock &Block = *Worklist.pop_back_val();
    if (!Visited.insert(&Block).second)
      continue;
    if (Block.getParent()->getRegInfo().tracksLiveness() &&
        Block.isLiveIn(AVM::CC))
      return true;

    auto I = Block.begin();
    for (; I != Block.end(); ++I) {
      if (hasUnknownEffects(*I))
        return true;
      if (I->isMetaInstruction())
        continue;
      if (I->readsRegister(AVM::CC, &TRI))
        return true;
      if (I->definesRegister(AVM::CC, &TRI))
        break;
    }
    if (I == Block.end())
      Worklist.append(Block.succ_begin(), Block.succ_end());
  }
  return false;
}

static bool clearsWord(const MachineInstr &MI, Register Word) {
  if (!MI.getNumOperands() || !MI.getOperand(0).isReg() ||
      MI.getOperand(0).getReg() != Word)
    return false;
  switch (MI.getOpcode()) {
  case AVM::LDI8:
  case AVM::COLDLDI8:
  case AVM::LDI16:
  case AVM::COLDLDI16:
    return MI.getOperand(1).isImm() && MI.getOperand(1).getImm() == 0;
  case AVM::SUB:
  case AVM::SUB_RR:
  case AVM::XOR:
  case AVM::XOR_RR:
    // Each operand names the same hardware register even if marked undef.
    return MI.getOperand(1).getReg() == Word &&
           MI.getOperand(2).getReg() == Word;
  default:
    return false;
  }
}

static bool isZeroPairAt(const MachineInstr &Compare, Register Pair,
                         const AVMRegisterInfo &TRI) {
  Register Words[] = {TRI.getSubReg(Pair, AVM::sub_lo16),
                      TRI.getSubReg(Pair, AVM::sub_hi16)};
  const MachineBasicBlock &MBB = *Compare.getParent();
  for (auto It = Compare.getIterator(); It != MBB.instr_begin();) {
    const MachineInstr &MI = *--It;
    if (MI.isDebugInstr())
      continue;
    if (hasUnknownEffects(MI) || MI.isTerminator())
      return false;
    for (Register &Word : Words) {
      if (!Word || !MI.modifiesRegister(Word, &TRI))
        continue;
      if (!clearsWord(MI, Word))
        return false;
      Word = Register();
    }
    if (!Words[0] && !Words[1])
      return true;
  }
  return false;
}

static bool hasOnlySignReaders(const MachineInstr &Compare,
                               const AVMRegisterInfo &TRI) {
  const MachineBasicBlock &MBB = *Compare.getParent();
  bool ReadsSign = false;
  for (auto It = std::next(Compare.getIterator()); It != MBB.instr_end();
       ++It) {
    if (It->isDebugInstr())
      continue;
    if (hasUnknownEffects(*It))
      return false;
    if (It->readsRegister(AVM::CC, &TRI)) {
      const auto *Condition = AVM::findBranchCondition(It->getOpcode());
      if (!Condition)
        Condition =
            AVM::findCondition(It->getOpcode(), &AVM::ConditionOpcodes::CSet);
      if (!Condition)
        Condition =
            AVM::findCondition(It->getOpcode(), &AVM::ConditionOpcodes::CMov);
      if (!Condition ||
          (Condition->Code != AVMCC::SLT && Condition->Code != AVMCC::SGE))
        return false;
      ReadsSign = true;
    }
    if (!It->isMetaInstruction() && It->modifiesRegister(AVM::CC, &TRI))
      return ReadsSign;
  }
  return ReadsSign && !compareFlagsLiveOut(MBB, TRI);
}

// Comparing a signed pair against zero exposes its sign in the high word.
// Keep the comparison at its original position and let machine DCE discard
// materializations of zero whose results are now unused.
static bool narrowSignTests(MachineBasicBlock &MBB, const AVMInstrInfo &TII) {
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  bool Changed = false;
  for (MachineInstr &MI : MBB) {
    if (MI.getOpcode() != AVM::CMP32 || MI.isBundled())
      continue;
    MachineOperand &LHS = MI.getOperand(0);
    MachineOperand &RHS = MI.getOperand(1);
    if (LHS.isUndef() || RHS.isUndef() ||
        !AVM::GPR32RegClass.contains(LHS.getReg(), RHS.getReg()) ||
        !isZeroPairAt(MI, RHS.getReg(), TRI) || !hasOnlySignReaders(MI, TRI))
      continue;

    Register Hi = TRI.getSubReg(LHS.getReg(), AVM::sub_hi16);
    // A killed pair also kills its high word. Retain the kill on that use
    // and preserve the existing implicit definition of CC.
    LHS.setReg(Hi);
    if (AVM::UpperGPR16RegClass.contains(Hi)) {
      MI.setDesc(TII.get(AVM::CMPIS8));
      RHS.ChangeToImmediate(0);
    } else {
      // TST16 is faster than the cold compare-immediate encoding.
      MI.setDesc(TII.get(AVM::TST16));
      MI.removeOperand(1);
    }
    Changed = true;
  }
  return Changed;
}

static bool reuseReversedCompare(const Compare &Current,
                                 const AVMInstrInfo &TII) {
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  MachineBasicBlock &MBB = *Current.Def->getParent();
  MachineInstr *Select = nullptr;
  unsigned SelectOpcode = 0;
  bool First = true;
  auto I = std::next(MachineBasicBlock::iterator(Current.Def->getIterator()));
  for (; I != MBB.end(); ++I) {
    if (hasUnknownEffects(*I))
      return false;
    if (I->isMetaInstruction())
      continue;
    if (I->readsRegister(AVM::CC, &TRI)) {
      if (Select)
        return false;
      if (!isEqualityReader(I->getOpcode())) {
        // In the adjacent min/max idiom, the move chooses between the two
        // compared words. Inverting the condition also changes the choice on
        // equality, where the two words have the same value.
        const auto *Condition =
            AVM::findCondition(I->getOpcode(), &AVM::ConditionOpcodes::CMov);
        if (!First || Current.Opcode != AVM::CMP || !Condition ||
            I->getOperand(0).getReg() != Current.Right ||
            I->getOperand(2).getReg() != Current.Left)
          return false;
        Select = &*I;
        SelectOpcode = AVM::Conditions[AVMCC::inverse(Condition->Code)].CMov;
      }
    }
    if (I->definesRegister(AVM::CC, &TRI))
      break;
    First = false;
  }
  if (I == MBB.end() && compareFlagsLiveOut(MBB, TRI))
    return false;
  if (Select)
    Select->setDesc(TII.get(SelectOpcode));
  return true;
}

static bool reuseCompareFlags(MachineBasicBlock &MBB, const AVMInstrInfo &TII) {
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  std::optional<Compare> Available = getIncomingCompare(MBB, TRI);
  SmallVector<MachineInstr *, 4> Kills;
  bool Changed = false;
  for (auto I = MBB.begin(); I != MBB.end();) {
    MachineInstr &MI = *I++;
    if (hasUnknownEffects(MI)) {
      Available.reset();
      Kills.clear();
      continue;
    }
    auto Current = getCompare(MI);
    if (Available && Current && Available->Opcode == Current->Opcode &&
        Available->Immediate == Current->Immediate) {
      bool Identical = Available->Left == Current->Left &&
                       Available->Right == Current->Right;
      bool Reversed = Available->Left == Current->Right &&
                      Available->Right == Current->Left;
      if (Identical || (Reversed && reuseReversedCompare(*Current, TII))) {
        MachineInstr &Def = *Available->Def;
        Def.getOperand(2).setIsDead(false);
        if (!Changed && Def.getParent() != &MBB) {
          MachineBasicBlock &Pred = *Def.getParent();
          for (auto J =
                   std::next(MachineBasicBlock::iterator(Def.getIterator()));
               J != Pred.end(); ++J)
            J->clearRegisterKills(AVM::CC, &TRI);
          if (!MBB.isLiveIn(AVM::CC)) {
            MBB.addLiveIn(AVM::CC);
            MBB.sortUniqueLiveIns();
          }
        }
        for (MachineInstr *Kill : Kills)
          Kill->clearRegisterKills(AVM::CC, &TRI);
        Kills.clear();
        MI.eraseFromParent();
        Changed = true;
        continue;
      }
    }
    // A write to either word invalidates a comparison of its entire pair.
    if (MI.modifiesRegister(AVM::CC, &TRI) ||
        (Available && modifiesOperands(MI, *Available, TRI))) {
      Available = Current;
      Kills.clear();
    } else if (Available && MI.killsRegister(AVM::CC, &TRI)) {
      Kills.push_back(&MI);
    }
  }
  return Changed;
}

} // namespace

bool llvm::AVM::optimizeLateComparisons(MachineFunction &MF,
                                        const AVMInstrInfo &TII) {
  // Narrow first, while each comparison still has its own consumers.
  bool Changed = false;
  for (MachineBasicBlock &MBB : MF)
    Changed |= narrowSignTests(MBB, TII);
  for (MachineBasicBlock &MBB : MF)
    Changed |= reuseCompareFlags(MBB, TII);
  return Changed;
}
