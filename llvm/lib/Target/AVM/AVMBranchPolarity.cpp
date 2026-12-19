//===- AVMBranchPolarity.cpp - Choose AVM branch polarity -----------------===//

#include "AVM.h"
#include "AVMCostModel.h"
#include "AVMInstrInfo.h"
#include "AVMSubtarget.h"
#include "MCTargetDesc/AVMConditionOpcodes.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/InitializePasses.h"

using namespace llvm;

#define DEBUG_TYPE "avm-branch-polarity"
#define PASS_NAME "AVM measured branch polarity"

namespace {
static unsigned estimatedSize(const MachineInstr &MI, const AVMInstrInfo &TII) {
  if (MI.getOpcode() == AVM::BR_CC_PSEUDO)
    return AVM::Encoding::RelaxCondSize;
  if (MI.getOpcode() == AVM::JMP_PSEUDO)
    return AVM::Encoding::FarSize;
  return TII.getInstSizeInBytes(MI);
}

// An entry guard can jump over its own shared epilogue, forcing the normal
// path to jump back to it. Place the epilogue after the first returning
// fallthrough path instead. No CFG edges, stack operations or CFI rows are
// duplicated. AVMFinalControlFlow restores frame state after the moved return.
static bool placeSharedReturn(MachineFunction &MF, const AVMInstrInfo &TII,
                              const MachineBranchProbabilityInfo &MBPI) {
  if (MF.empty() || MF.getFunction().hasOptNone())
    return false;
  MachineBasicBlock &Entry = MF.front();
  MachineBasicBlock *Exit = Entry.getNextNode();
  if (!Exit || !Exit->succ_empty() || Exit->pred_size() < 3 ||
      Exit->isEHPad() || Exit->hasAddressTaken() ||
      Exit->hasLabelMustBeEmitted() || Exit->getAlignment() > Align(1) ||
      !Exit->sameSection(&Entry))
    return false;
  MachineBasicBlock *Body = Exit->getNextNode();
  auto Guard = Entry.getLastNonDebugInstr();
  if (!Body || Entry.succ_size() != 2 || !Entry.isSuccessor(Exit) ||
      !Entry.isSuccessor(Body) || Guard == Entry.end() ||
      Guard != Entry.getFirstTerminator() || Guard->isBundled() ||
      Guard->getOpcode() != AVM::BR_CC_PSEUDO ||
      !Guard->getOperand(0).isMBB() || Guard->getOperand(0).getMBB() != Body ||
      MBPI.getEdgeProbability(&Entry, Body) <
          MBPI.getEdgeProbability(&Entry, Exit))
    return false;

  auto Ret = Exit->getLastNonDebugInstr();
  if (Ret == Exit->end() || Ret->getOpcode() != AVM::RET_PSEUDO)
    return false;
  for (const MachineInstr &MI : *Exit)
    if (MI.isBundled() || (!MI.isDebugInstr() && &MI != &*Ret &&
                           !MI.getFlag(MachineInstr::FrameDestroy)))
      return false;

  // Keep the guard in short-branch range even before relaxation.
  unsigned Span = 0;
  for (MachineBasicBlock *B = Body; B; B = B->getNextNode()) {
    if (B->isEHPad() || B->getAlignment() > Align(1) || !B->sameSection(Exit))
      return false;
    auto Jump = B->getLastNonDebugInstr();
    for (MachineInstr &MI : *B) {
      if (MI.isInlineAsm() || MI.isCFIInstruction())
        return false;
      Span += estimatedSize(MI, TII);
      if (Span > 127)
        return false;
    }
    if (Jump != B->end() && Jump->isBarrier()) {
      if (B->succ_size() != 1 || !B->isSuccessor(Exit) || Jump->isBundled() ||
          Jump->getOpcode() != AVM::JMP_PSEUDO ||
          !Jump->getOperand(0).isMBB() || Jump->getOperand(0).getMBB() != Exit)
        return false;
      Guard->getOperand(0).setMBB(Exit);
      MachineOperand &Cond = Guard->getOperand(1);
      Cond.setImm(AVMCC::inverse(Cond.getImm()));
      Exit->moveAfter(B);
      Jump->eraseFromParent();
      return true;
    }
    if (!B->getNextNode() || !B->isSuccessor(B->getNextNode()))
      return false;
  }
  return false;
}

class AVMBranchPolarity final : public MachineFunctionPass {
public:
  static char ID;
  AVMBranchPolarity() : MachineFunctionPass(ID) {}

  StringRef getPassName() const override { return PASS_NAME; }

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<MachineBranchProbabilityInfoWrapperPass>();
    MachineFunctionPass::getAnalysisUsage(AU);
  }

  bool runOnMachineFunction(MachineFunction &MF) override {
    const AVMInstrInfo &TII = *MF.getSubtarget<AVMSubtarget>().getInstrInfo();
    const MachineBranchProbabilityInfo &MBPI =
        getAnalysis<MachineBranchProbabilityInfoWrapperPass>().getMBPI();

    bool Changed = placeSharedReturn(MF, TII, MBPI);
    for (MachineBasicBlock &MBB : MF) {
      if (MBB.succ_size() != 2)
        continue;

      MachineBasicBlock *TBB = nullptr;
      MachineBasicBlock *FBB = nullptr;
      SmallVector<MachineOperand, 1> Cond;
      if (TII.analyzeBranch(MBB, TBB, FBB, Cond) || !TBB || Cond.empty())
        continue;
      bool HasExplicitFalseBranch = FBB != nullptr;
      MachineBasicBlock *LayoutSuccessor = nullptr;
      if (std::next(MBB.getIterator()) != MF.end())
        LayoutSuccessor = &*std::next(MBB.getIterator());

      if (HasExplicitFalseBranch && TBB == LayoutSuccessor && FBB != TBB) {
        DebugLoc DL;
        if (MachineBasicBlock::iterator I = MBB.getLastNonDebugInstr();
            I != MBB.end())
          DL = I->getDebugLoc();
        TII.removeBranch(MBB);
        if (TII.reverseBranchCondition(Cond))
          llvm_unreachable("AVM branch condition stopped being reversible");
        TII.insertBranch(MBB, FBB, nullptr, Cond, DL);
        Changed = true;
        continue;
      }

      if (HasExplicitFalseBranch)
        continue;
      for (MachineBasicBlock *Succ : MBB.successors())
        if (Succ != TBB) {
          FBB = Succ;
          break;
        }
      MachineBasicBlock *ForwardBlock = FBB;
      if (!ForwardBlock || ForwardBlock != LayoutSuccessor ||
          ForwardBlock->pred_size() != 1 ||
          std::next(ForwardBlock->getIterator()) == MF.end() ||
          &*std::next(ForwardBlock->getIterator()) != TBB)
        continue;

      MachineInstr *OnlyInstr = nullptr;
      bool MultipleInstrs = false;
      for (MachineInstr &MI : *ForwardBlock) {
        if (MI.isDebugInstr())
          continue;
        if (OnlyInstr) {
          MultipleInstrs = true;
          break;
        }
        OnlyInstr = &MI;
      }
      if (!OnlyInstr || MultipleInstrs || !OnlyInstr->isUnconditionalBranch())
        continue;

      MachineBasicBlock *JumpTBB = nullptr;
      MachineBasicBlock *JumpFBB = nullptr;
      SmallVector<MachineOperand, 1> JumpCond;
      if (TII.analyzeBranch(*ForwardBlock, JumpTBB, JumpFBB, JumpCond) ||
          !JumpTBB || JumpFBB || !JumpCond.empty() || JumpTBB == ForwardBlock ||
          JumpTBB == TBB)
        continue;

      BranchProbability TrueProbability = MBPI.getEdgeProbability(&MBB, TBB);
      BranchProbability FalseProbability =
          MBPI.getEdgeProbability(&MBB, ForwardBlock);
      DebugLoc DL;
      if (MachineBasicBlock::iterator I = MBB.getLastNonDebugInstr();
          I != MBB.end())
        DL = I->getDebugLoc();
      TII.removeBranch(MBB);
      if (TII.reverseBranchCondition(Cond))
        llvm_unreachable("AVM branch condition stopped being reversible");
      TII.insertBranch(MBB, JumpTBB, nullptr, Cond, DL);
      TII.removeBranch(*ForwardBlock);
      MBB.replaceSuccessor(TBB, JumpTBB);
      ForwardBlock->replaceSuccessor(JumpTBB, TBB);
      for (auto I = MBB.succ_begin(), E = MBB.succ_end(); I != E; ++I) {
        if (*I == ForwardBlock)
          MBB.setSuccProbability(I, TrueProbability);
        else if (*I == JumpTBB)
          MBB.setSuccProbability(I, FalseProbability);
      }
      Changed = true;
    }

    DenseMap<const MachineBasicBlock *, uint64_t> BlockOffsets;
    uint64_t Offset = 0;
    for (const MachineBasicBlock &MBB : MF) {
      BlockOffsets[&MBB] = Offset;
      for (const MachineInstr &MI : MBB)
        Offset += estimatedSize(MI, TII);
    }

    auto IsRel8 = [&](const MachineBasicBlock &MBB,
                      const MachineBasicBlock &Target) {
      uint64_t BranchOffset = BlockOffsets.lookup(&MBB);
      for (const MachineInstr &MI : MBB) {
        if (MI.getOpcode() == AVM::BR_CC_PSEUDO ||
            AVM::findCondition(MI.getOpcode(),
                               &AVM::ConditionOpcodes::RelaxBranch))
          break;
        BranchOffset += TII.getInstSizeInBytes(MI);
      }
      int64_t Distance = static_cast<int64_t>(BlockOffsets.lookup(&Target)) -
                         static_cast<int64_t>(BranchOffset);
      return isInt<8>(Distance);
    };

    auto ExpectedCycles = [&](const MachineBasicBlock &MBB,
                              const MachineBasicBlock &Target,
                              BranchProbability TakenProbability) {
      AVM::AVMCostKind Kind = IsRel8(MBB, Target) ? AVM::AVMCostKind::BrEq8
                                                  : AVM::AVMCostKind::BrEq16;
      return AVM::getExpectedBranchCycles(Kind, TakenProbability);
    };

    for (MachineBasicBlock &MBB : MF) {
      if (MBB.succ_size() != 2)
        continue;

      MachineBasicBlock *TBB = nullptr;
      MachineBasicBlock *FBB = nullptr;
      SmallVector<MachineOperand, 1> Cond;
      if (TII.analyzeBranch(MBB, TBB, FBB, Cond) || !TBB || Cond.empty())
        continue;
      bool HasExplicitFalseBranch = FBB != nullptr;
      MachineBasicBlock *LayoutSuccessor = nullptr;
      if (std::next(MBB.getIterator()) != MF.end())
        LayoutSuccessor = &*std::next(MBB.getIterator());

      if (!FBB) {
        for (MachineBasicBlock *Succ : MBB.successors())
          if (Succ != TBB) {
            FBB = Succ;
            break;
          }
      }
      if (!FBB || FBB == TBB)
        continue;

      // Do not turn an already canonical conditional branch with an implicit
      // layout fallthrough into the explicit two-branch form handled above.
      if (!HasExplicitFalseBranch && FBB == LayoutSuccessor)
        continue;

      BranchProbability TrueProbability = MBPI.getEdgeProbability(&MBB, TBB);
      BranchProbability FalseProbability = MBPI.getEdgeProbability(&MBB, FBB);
      if (TrueProbability == FalseProbability ||
          FalseProbability > TrueProbability)
        continue;

      unsigned CurrentCost = ExpectedCycles(MBB, *TBB, TrueProbability);
      unsigned ReversedCost = ExpectedCycles(MBB, *FBB, FalseProbability);
      if (ReversedCost >= CurrentCost)
        continue;

      DebugLoc DL;
      if (MachineBasicBlock::iterator I = MBB.getLastNonDebugInstr();
          I != MBB.end())
        DL = I->getDebugLoc();
      TII.removeBranch(MBB);
      if (TII.reverseBranchCondition(Cond))
        llvm_unreachable("AVM branch condition stopped being reversible");

      MachineBasicBlock *NewFalse = TBB == LayoutSuccessor ? nullptr : TBB;
      TII.insertBranch(MBB, FBB, NewFalse, Cond, DL);
      Changed = true;
    }
    return Changed;
  }
};
} // namespace

char AVMBranchPolarity::ID = 0;

INITIALIZE_PASS_BEGIN(AVMBranchPolarity, DEBUG_TYPE, PASS_NAME, false, false)
INITIALIZE_PASS_DEPENDENCY(MachineBranchProbabilityInfoWrapperPass)
INITIALIZE_PASS_END(AVMBranchPolarity, DEBUG_TYPE, PASS_NAME, false, false)

FunctionPass *llvm::createAVMBranchPolarityPass() {
  return new AVMBranchPolarity();
}
