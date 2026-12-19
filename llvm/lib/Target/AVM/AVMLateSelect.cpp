//===- AVMLateSelect.cpp - AVM late select optimization -------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVMCostModel.h"
#include "AVMInstrInfo.h"
#include "AVMLatePeephole.h"
#include "MCTargetDesc/AVMConditionOpcodes.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/IR/Attributes.h"
#include "llvm/IR/Function.h"
#include "llvm/MC/MCDwarf.h"
#include <cstdint>
#include <iterator>
#include <optional>

namespace llvm::AVM {
namespace {

constexpr unsigned BranchSizeAllowance = 32;

struct SelectCosts {
  unsigned BranchTaken = getBranchCycles(AVMCostKind::BrEq16, true);
  unsigned BranchNotTaken = getBranchCycles(AVMCostKind::BrEq16, false);
  unsigned Copy = getFixedCycles(AVMCostKind::Mov32Full);
  unsigned CMovTaken = 2 * getBranchCycles(AVMCostKind::CmovEq, true);
  unsigned CMovNotTaken = 2 * getBranchCycles(AVMCostKind::CmovEq, false);
};

struct SelectMatch {
  MachineInstr &Op;
  MachineInstr *ConditionLoad;
  MachineInstr &Test;
  MachineInstr &Low;
  MachineInstr &High;
  Register Dest;
  Register Source;
  unsigned BranchOpcode;
};

struct ConditionSetup {
  MachineInstr &InsertBefore;
  MachineInstr &DivideStart;
  Register BypassSource;
  Register ConditionReg;
};

static bool isProfitablePairOperation(const MachineInstr &Op,
                                      const AVMRegisterInfo &TRI,
                                      const SelectCosts &Costs) {
  AVMCycleRange Cycles;
  switch (Op.getOpcode()) {
  case FADD:
    Cycles = getCycleRange(AVMCostKind::FAdd);
    break;
  case FSUB:
    Cycles = getCycleRange(AVMCostKind::FSub);
    break;
  case FMUL:
    Cycles = getCycleRange(AVMCostKind::FMul);
    break;
  case FDIV:
    Cycles = getCycleRange(AVMCostKind::FDiv);
    break;
  default:
    return false; // Other operations need a validated minimum-cycle estimate.
  }
  // FDIV currently has the only native pair timing above this bound.
  if (Op.isMetaInstruction() || Op.isDebugInstr() ||
      Op.getNumExplicitDefs() != 1 || Op.mayLoadOrStore() || Op.isCall() ||
      Op.isTerminator() || Op.isInlineAsm() || Op.hasUnmodeledSideEffects() ||
      Op.modifiesRegister(CC, &TRI) ||
      Cycles.Typical <= 2 * Costs.BranchTaken + Costs.Copy ||
      !GPR32RegClass.contains(Op.getOperand(0).getReg()))
    return false;
  return Costs.BranchTaken + Costs.Copy < Cycles.Minimum + Costs.CMovTaken;
}

static std::optional<SelectMatch> matchSelect(MachineBasicBlock &MBB,
                                              MachineBasicBlock::iterator Op,
                                              const AVMRegisterInfo &TRI) {
  Register NativeDest = Op->getOperand(0).getReg();
  Register Dest = NativeDest;
  auto Test = std::next(Op);
  // A fixed q2 result may be copied before a condition reload reuses q2.
  // The result copy belongs on the calculation path.
  if (Test != MBB.end() && Test->getOpcode() == MOV32_F2 &&
      Test->getOperand(1).getReg() == NativeDest &&
      GPR32RegClass.contains(Test->getOperand(0).getReg())) {
    Dest = Test->getOperand(0).getReg();
    ++Test;
  }
  MachineInstr *ConditionLoad = nullptr;
  if (Test != MBB.end() && isWordStackLoad(*Test)) {
    ConditionLoad = &*Test;
    ++Test;
  }
  if (Test == MBB.end() ||
      (Test->getOpcode() != TST8 && Test->getOpcode() != TST16) ||
      Test->readsRegister(Dest, &TRI))
    return std::nullopt;

  auto Low = std::next(Test);
  if (Low == MBB.end())
    return std::nullopt;
  auto High = std::next(Low);
  if (High == MBB.end())
    return std::nullopt;

  const ConditionOpcodes *Condition =
      findCondition(Low->getOpcode(), &ConditionOpcodes::CMov);
  if (!Condition || High->getOpcode() != Low->getOpcode() ||
      Low->getOperand(0).getReg() != TRI.getSubReg(Dest, sub_lo16) ||
      High->getOperand(0).getReg() != TRI.getSubReg(Dest, sub_hi16) ||
      Low->getOperand(1).getReg() != Low->getOperand(0).getReg() ||
      High->getOperand(1).getReg() != High->getOperand(0).getReg())
    return std::nullopt;

  Register Source = TRI.getMatchingSuperReg(Low->getOperand(2).getReg(),
                                            sub_lo16, &GPR32RegClass);
  if (!Source ||
      High->getOperand(2).getReg() != TRI.getSubReg(Source, sub_hi16) ||
      TRI.regsOverlap(Source, Dest))
    return std::nullopt;

  unsigned BranchOpcode = Condition->RelaxBranch;
  return SelectMatch{*Op,   ConditionLoad, *Test,  *Low,
                     *High, Dest,          Source, BranchOpcode};
}

static std::optional<ConditionSetup>
planConditionSetup(const SelectMatch &Select, unsigned FunctionBytes,
                   const SelectCosts &Costs, const AVMInstrInfo &TII) {
  MachineInstr &Op = Select.Op;
  ConditionSetup Setup{Op, Op, Select.Source, {}};
  if (!Select.ConditionLoad)
    return Setup;

  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  const MachineInstr &Load = *Select.ConditionLoad;
  Register Loaded = Load.getOperand(0).getReg();
  if (TRI.regsOverlap(Select.Source, Loaded) ||
      Select.Test.getOperand(0).getReg() != Loaded ||
      Load.hasOrderedMemoryRef())
    return std::nullopt;
  if (!Op.readsRegister(Loaded, &TRI) && !Op.modifiesRegister(Loaded, &TRI))
    return Setup;

  // When a stacked condition reuses the divisor register, test it in the low
  // word clobbered by the operand copy. Budget for the full-register load.
  if (&Op == &Op.getParent()->front() ||
      FunctionBytes + BranchSizeAllowance >= 128)
    return std::nullopt;
  MachineInstr &Copy = *std::prev(MachineBasicBlock::iterator(Op));
  if (Copy.getOpcode() != MOV32_F2)
    return std::nullopt;

  Register NativeDest = Op.getOperand(0).getReg();
  Register CopyDest = Copy.getOperand(0).getReg();
  Register CopySource = Copy.getOperand(1).getReg();
  bool CopiesInput = CopyDest == NativeDest && CopySource == Select.Source;
  // Keep the copy of a live q2 input on both paths. Later selects may use
  // its saved pair, and the bypass value is still available in q2.
  bool BypassKeepsInput = CopyDest == Select.Source && CopySource == NativeDest;
  if (!CopiesInput && !BypassKeepsInput)
    return std::nullopt;

  unsigned LoadPenalty = getFixedCycles(AVMCostKind::LdSp16Cold) -
                         TII.getInstrLatency(nullptr, Load);
  if (getBranchCycles(AVMCostKind::BrEq8, false) + LoadPenalty >=
      Costs.CMovNotTaken)
    return std::nullopt;

  Register ConditionPair = BypassKeepsInput ? Select.Source : NativeDest;
  return ConditionSetup{Copy, BypassKeepsInput ? Op : Copy,
                        BypassKeepsInput ? NativeDest : Select.Source,
                        TRI.getSubReg(ConditionPair, sub_lo16)};
}

static bool isSecondHalfOfPairMove(const MachineInstr &Low,
                                   const MachineInstr &High,
                                   const AVMRegisterInfo &TRI) {
  if (Low.getOpcode() != MOV || High.getOpcode() != MOV)
    return false;
  Register Dest = TRI.getMatchingSuperReg(Low.getOperand(0).getReg(), sub_lo16,
                                          &GPR32RegClass);
  Register Source = TRI.getMatchingSuperReg(Low.getOperand(1).getReg(),
                                            sub_lo16, &GPR32RegClass);
  return Dest && Source &&
         High.getOperand(0).getReg() == TRI.getSubReg(Dest, sub_hi16) &&
         High.getOperand(1).getReg() == TRI.getSubReg(Source, sub_hi16);
}

static std::optional<SmallVector<MachineInstr *, 8>>
collectReturnTail(MachineInstr &High, const AVMInstrInfo &TII) {
  SmallVector<MachineInstr *, 8> Tail;
  MachineBasicBlock *BB = High.getParent();
  const MachineFunction &MF = *BB->getParent();
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  auto It = std::next(MachineBasicBlock::iterator(High));
  unsigned Bytes = 0;
  unsigned Instructions = 0;
  for (unsigned Blocks = 0; Blocks != 2; ++Blocks) {
    for (; It != BB->end(); ++It) {
      if (It->isDebugInstr())
        continue;
      if (It->isCFIInstruction()) {
        auto Kind = MF.getFrameInstructions()[It->getOperand(0).getCFIIndex()]
                        .getOperation();
        if (Kind == MCCFIInstruction::OpRememberState ||
            Kind == MCCFIInstruction::OpRestoreState)
          return std::nullopt;
        Tail.push_back(&*It);
        continue;
      }
      if (It->isMetaInstruction() || It->isCall() || It->isBranch() ||
          It->isInlineAsm() || It->isNotDuplicable())
        return std::nullopt;

      // A fixed q2/q3 copy expands to two word MOVs. Count the pair once for
      // the instruction limit and include both moves in the byte total.
      Bytes += TII.getInstSizeInBytes(*It);
      if (Tail.empty() || !isSecondHalfOfPairMove(*Tail.back(), *It, TRI))
        ++Instructions;
      Tail.push_back(&*It);
      if (Bytes > 16 || Instructions > 8)
        return std::nullopt;
      if (It->isReturn())
        return Tail;
    }
    if (BB->succ_size() != 1 || BB->getNextNode() != *BB->succ_begin())
      break;
    BB = *BB->succ_begin();
    It = BB->begin();
  }
  return std::nullopt;
}

static void copyBypassValue(MachineBasicBlock &Bypass, const DebugLoc &DL,
                            const AVMInstrInfo &TII, Register Dest,
                            Register Source) {
  if (Dest == Source)
    return;

  // Pseudo expansion has already run. q2 and q3 need two compact word moves
  // because MOV32 requires at least one of q0/q1.
  if (UpperGPR32RegClass.contains(Dest, Source)) {
    const AVMRegisterInfo &TRI = TII.getRegisterInfo();
    BuildMI(Bypass, Bypass.end(), DL, TII.get(MOV),
            TRI.getSubReg(Dest, sub_lo16))
        .addReg(TRI.getSubReg(Source, sub_lo16));
    BuildMI(Bypass, Bypass.end(), DL, TII.get(MOV),
            TRI.getSubReg(Dest, sub_hi16))
        .addReg(TRI.getSubReg(Source, sub_hi16));
    return;
  }
  BuildMI(Bypass, Bypass.end(), DL, TII.get(MOV32_F2), Dest).addReg(Source);
}

static void rewriteSelect(const SelectMatch &Select,
                          const ConditionSetup &Setup,
                          ArrayRef<MachineInstr *> Tail,
                          const AVMInstrInfo &TII) {
  MachineBasicBlock &MBB = *Select.Op.getParent();
  MachineFunction &MF = *MBB.getParent();
  DebugLoc DL = Select.Op.getDebugLoc();
  auto *Divide = MF.CreateMachineBasicBlock(MBB.getBasicBlock());
  auto *Bypass = MF.CreateMachineBasicBlock(MBB.getBasicBlock());
  MF.insert(std::next(MBB.getIterator()), Divide);
  MF.push_back(Bypass);

  // The copied epilogue starts with the unwind state before the original
  // epilogue's register pops.
  if (llvm::any_of(Tail, [](const MachineInstr *MI) {
        return MI->isCFIInstruction();
      })) {
    MachineInstr *First = Tail.front();
    unsigned Remember =
        MF.addFrameInst(MCCFIInstruction::createRememberState(nullptr));
    unsigned Restore =
        MF.addFrameInst(MCCFIInstruction::createRestoreState(nullptr));
    BuildMI(*First->getParent(), First, DL,
            TII.get(TargetOpcode::CFI_INSTRUCTION))
        .addCFIIndex(Remember);
    BuildMI(*Bypass, Bypass->end(), DL, TII.get(TargetOpcode::CFI_INSTRUCTION))
        .addCFIIndex(Restore);
  }
  copyBypassValue(*Bypass, DL, TII, Select.Dest, Setup.BypassSource);
  for (const MachineInstr *MI : Tail)
    Bypass->insert(Bypass->end(), MF.CloneMachineInstr(MI));

  auto InsertBefore = Setup.InsertBefore.getIterator();
  if (MachineInstr *Load = Select.ConditionLoad) {
    if (Setup.ConditionReg) {
      Load->setDesc(TII.get(LDSP16));
      Load->getOperand(0).setReg(Setup.ConditionReg);
      Select.Test.getOperand(0).setReg(Setup.ConditionReg);
    }
    MBB.splice(InsertBefore, &MBB, Load->getIterator());
  }
  MBB.splice(InsertBefore, &MBB, Select.Test.getIterator());
  Divide->splice(Divide->end(), &MBB, Setup.DivideStart.getIterator(),
                 MBB.end());
  Select.Low.eraseFromParent();
  Select.High.eraseFromParent();
  Divide->transferSuccessorsAndUpdatePHIs(&MBB);
  MBB.addSuccessor(Divide);
  MBB.addSuccessor(Bypass);
  BuildMI(MBB, MBB.end(), DL, TII.get(Select.BranchOpcode)).addMBB(Bypass);
}

} // namespace

// Recover a conditional expensive calculation without changing allocation.
// Both outcomes must cost less than the original CMOV sequence. Duplicating
// a bounded return tail keeps a merge jump off both paths.
bool branchAroundExpensiveSelect(MachineBasicBlock &MBB,
                                 const AVMInstrInfo &TII) {
  const MachineFunction &MF = *MBB.getParent();
  if (MF.getFunction().hasOptSize() ||
      MF.getFunction().hasFnAttribute(Attribute::StrictFP))
    return false;

  // Appending the duplicated tail leaves existing branches in range. Bound
  // the new branch to the long encoding used by the cost model.
  const SelectCosts Costs;
  unsigned FunctionBytes = 0;
  for (const MachineBasicBlock &BB : MF)
    for (const MachineInstr &MI : BB)
      FunctionBytes += TII.getInstSizeInBytes(MI);
  if (FunctionBytes + BranchSizeAllowance >= INT16_MAX ||
      Costs.BranchNotTaken >= Costs.CMovNotTaken)
    return false;

  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  for (auto Op = MBB.begin(); Op != MBB.end(); ++Op) {
    if (!isProfitablePairOperation(*Op, TRI, Costs))
      continue;
    auto Select = matchSelect(MBB, Op, TRI);
    if (!Select)
      continue;
    auto Setup = planConditionSetup(*Select, FunctionBytes, Costs, TII);
    if (!Setup)
      continue;
    auto Tail = collectReturnTail(Select->High, TII);
    if (!Tail)
      continue;
    rewriteSelect(*Select, *Setup, *Tail, TII);
    return true;
  }
  return false;
}

} // namespace llvm::AVM
