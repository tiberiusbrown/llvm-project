//===- AVMInstrInfo.cpp - AVM instruction information ---------------------===//

#include "AVMInstrInfo.h"
#include "AVM.h"
#include "AVMCostModel.h"
#include "AVMSubtarget.h"
#include "MCTargetDesc/AVMConditionOpcodes.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/CodeGen/MachineCycleAnalysis.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineLoopInfo.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/Support/ErrorHandling.h"

#include <limits>

using namespace llvm;

#define GET_INSTRINFO_CTOR_DTOR
#include "AVMGenInstrInfo.inc"

AVMInstrInfo::AVMInstrInfo(const AVMSubtarget &STI)
    : AVMGenInstrInfo(STI, RI, AVM::ADJCALLSTACKDOWN, AVM::ADJCALLSTACKUP),
      RI() {}

bool AVMInstrInfo::isSafeToSink(MachineInstr &MI,
                                MachineBasicBlock *SuccToSinkTo,
                                MachineCycleInfo *CI) const {
  if (!CI)
    return true;
  CycleRef Cycle = CI->getCycle(MI.getParent());
  if (!Cycle)
    return true;

  // Sinking a two-address update of a loop-carried value keeps its input
  // alive across the source block instead of its fresh result. In AVM's
  // eight-register file that constraint can spill the recurrence even when
  // aggregate pressure is unchanged. Keep the update by its header PHI.
  const MachineRegisterInfo &MRI = MI.getMF()->getRegInfo();
  for (unsigned I = 0, E = MI.getNumOperands(); I != E; ++I) {
    const MachineOperand &MO = MI.getOperand(I);
    if (!MO.isReg() || !MO.isUse() || !MO.getReg().isVirtual() ||
        !MI.isRegTiedToDefOperand(I))
      continue;
    MachineInstr *Def = MRI.getVRegDef(MO.getReg());
    if (Def && Def->isPHI() && CI->getCycle(Def->getParent()) == Cycle &&
        CI->isReducible(Cycle) && CI->getHeader(Cycle) == Def->getParent())
      return false;
  }
  return true;
}

Register AVMInstrInfo::isLoadFromStackSlot(const MachineInstr &MI,
                                           int &FrameIndex) const {
  // Only full-word and full-pair transfers preserve the entire register.
  // Extending byte loads and 24-bit pointer loads are not spill reloads.
  if ((MI.getOpcode() == AVM::STACK_LOAD16_PSEUDO ||
       MI.getOpcode() == AVM::STACK_LOAD32_PSEUDO) &&
      MI.getOperand(1).isFI() && MI.getOperand(2).getImm() == 0 &&
      !MI.getOperand(0).getSubReg() && !MI.hasOrderedMemoryRef()) {
    FrameIndex = MI.getOperand(1).getIndex();
    return MI.getOperand(0).getReg();
  }
  return 0;
}

Register AVMInstrInfo::isStoreToStackSlot(const MachineInstr &MI,
                                          int &FrameIndex) const {
  if ((MI.getOpcode() == AVM::STACK_STORE16_PSEUDO ||
       MI.getOpcode() == AVM::STACK_STORE32_PSEUDO) &&
      MI.getOperand(0).isFI() && MI.getOperand(1).getImm() == 0 &&
      !MI.getOperand(2).getSubReg() && !MI.hasOrderedMemoryRef()) {
    FrameIndex = MI.getOperand(0).getIndex();
    return MI.getOperand(2).getReg();
  }
  return 0;
}

Register AVMInstrInfo::isLoadFromStackSlot(const MachineInstr &MI,
                                           int &FrameIndex,
                                           TypeSize &MemBytes) const {
  Register Reg = isLoadFromStackSlot(MI, FrameIndex);
  MemBytes =
      TypeSize::getFixed(!Reg                                         ? 0
                         : MI.getOpcode() == AVM::STACK_LOAD16_PSEUDO ? 2
                                                                      : 4);
  return Reg;
}

Register AVMInstrInfo::isStoreToStackSlot(const MachineInstr &MI,
                                          int &FrameIndex,
                                          TypeSize &MemBytes) const {
  Register Reg = isStoreToStackSlot(MI, FrameIndex);
  MemBytes =
      TypeSize::getFixed(!Reg                                          ? 0
                         : MI.getOpcode() == AVM::STACK_STORE16_PSEUDO ? 2
                                                                       : 4);
  return Reg;
}

bool AVMInstrInfo::isReMaterializableImpl(const MachineInstr &MI) const {
  if ((MI.getOpcode() == AVM::LDI8_PSEUDO ||
       MI.getOpcode() == AVM::LDI16_PSEUDO ||
       MI.getOpcode() == AVM::LDI32_PSEUDO) &&
      !MI.getFlag(MachineInstr::NoMerge))
    return false;
  return TargetInstrInfo::isReMaterializableImpl(MI);
}

bool AVMInstrInfo::isSafeToMove(const MachineInstr &MI,
                                const MachineBasicBlock *MBB,
                                const MachineFunction &MF) const {
  // An ADJSP followed by its CFI row sets the frame state of its own block.
  // Hoisting it alone would leave the row in a successor and misdescribe the
  // predecessor, which is where the stack is actually adjusted.
  if (MI.getOpcode() == AVM::ADJSP) {
    const MachineInstr *Next = MI.getNextNode();
    while (Next && Next->isDebugInstr())
      Next = Next->getNextNode();
    if (Next && Next->isCFIInstruction())
      return false;
  }
  return TargetInstrInfo::isSafeToMove(MI, MBB, MF);
}

bool AVMInstrInfo::shouldHoistCheapInst(const MachineInstr &MI) const {
  if (MI.getOpcode() != AVM::FRAMEADDR_PSEUDO)
    return false;
  // Indexed accesses can reuse a base for both reads and writes. A frame
  // address only copied into call arguments can instead cost an extra spill
  // across each call. Keep the ordinary cheap-instruction policy for those.
  const MachineRegisterInfo &MRI = MI.getMF()->getRegInfo();
  return any_of(MRI.use_nodbg_instructions(MI.getOperand(0).getReg()),
                [](const MachineInstr &Use) {
                  return Use.getOpcode() == AVM::ADD16_PSEUDO;
                });
}

bool AVMInstrInfo::shouldHoist(const MachineInstr &MI,
                               const MachineLoop *L) const {
  if (MI.getOpcode() != AVM::FRAMEADDR_PSEUDO)
    return true;
  // A new base live across calls competes for just four preserved registers.
  // Retain local materialization in those loops; CSE can still reuse a base
  // that is already live through the loop without increasing pressure.
  for (const MachineBasicBlock *MBB : L->blocks())
    if (any_of(*MBB, [](const MachineInstr &I) { return I.isCall(); }))
      return false;
  return true;
}

bool AVMInstrInfo::isProfitableToFoldRedundantCopy(
    const MachineInstr &PrevCopy, const MachineInstr &Copy,
    const MachineRegisterInfo &MRI) const {
  assert(PrevCopy.isCopy() && Copy.isCopy() && "expected COPY instructions");

  const MachineOperand &Src = Copy.getOperand(1);
  Register SrcReg = Src.getReg();
  Register PrevDstReg = PrevCopy.getOperand(0).getReg();
  Register DstReg = Copy.getOperand(0).getReg();

  if (!SrcReg.isVirtual() || Src.getSubReg() || !PrevDstReg.isVirtual() ||
      !DstReg.isVirtual())
    return true;

  // Folding a later GPR16-to-UpperGPR16 copy into an earlier one can resurrect
  // an already-consumed four-register-class value and keep it live across
  // intervening operations. Let the register coalescer reconsider these copies
  // later, when live intervals are available.
  if (MRI.getRegClass(SrcReg) != &AVM::GPR16RegClass ||
      MRI.getRegClass(PrevDstReg) != &AVM::UpperGPR16RegClass ||
      MRI.getRegClass(DstReg) != &AVM::UpperGPR16RegClass ||
      !MRI.hasOneNonDBGUse(PrevDstReg) || !MRI.hasOneNonDBGUse(DstReg) ||
      PrevCopy.getParent() != Copy.getParent())
    return true;

  auto I = PrevCopy.getIterator();
  const auto E = Copy.getIterator();
  for (++I; I != E; ++I) {
    if (!I->isDebugInstr() && I->readsRegister(PrevDstReg, &RI))
      return false;
  }

  return true;
}

void AVMInstrInfo::copyPhysReg(MachineBasicBlock &MBB,
                               MachineBasicBlock::iterator MI,
                               const DebugLoc &DL, Register DestReg,
                               Register SrcReg, bool KillSrc, bool,
                               bool) const {
  if (AVM::GPR16RegClass.contains(DestReg, SrcReg)) {
    BuildMI(MBB, MI, DL, get(AVM::COPY16_PSEUDO), DestReg)
        .addReg(SrcReg, getKillRegState(KillSrc));
    return;
  }
  if (AVM::GPR16RegClass.contains(DestReg) &&
      AVM::GPR32RegClass.contains(SrcReg)) {
    Register SrcLo = RI.getSubReg(SrcReg, AVM::sub_lo16);
    BuildMI(MBB, MI, DL, get(AVM::COPY16_PSEUDO), DestReg)
        .addReg(SrcLo, getKillRegState(KillSrc));
    return;
  }
  if (AVM::GPR32RegClass.contains(DestReg, SrcReg)) {
    BuildMI(MBB, MI, DL, get(AVM::COPY32_PSEUDO), DestReg)
        .addReg(SrcReg, getKillRegState(KillSrc));
    return;
  }
  if (SrcReg == AVM::SP && AVM::GPR16RegClass.contains(DestReg)) {
    BuildMI(MBB, MI, DL, get(AVM::GETSP), DestReg);
    return;
  }
  if (DestReg == AVM::SP && AVM::GPR16RegClass.contains(SrcReg)) {
    BuildMI(MBB, MI, DL, get(AVM::SETSP))
        .addReg(SrcReg, getKillRegState(KillSrc));
    return;
  }
  report_fatal_error(Twine("unsupported AVM physical-register copy: ") +
                     RI.getName(SrcReg) + " -> " + RI.getName(DestReg));
}

void AVMInstrInfo::storeRegToStackSlot(MachineBasicBlock &MBB,
                                       MachineBasicBlock::iterator MI,
                                       Register SrcReg, bool IsKill,
                                       int FrameIndex,
                                       const TargetRegisterClass *RC, Register,
                                       MachineInstr::MIFlag Flags) const {
  MachineFunction &MF = *MBB.getParent();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  unsigned SubReg = 0;
  unsigned Offset = 0;
  if (SrcReg.isVirtual() && AVM::GPR32RegClass.hasSubClassEq(RC)) {
    // Splitting a live interval can leave only one word defined. A full-pair
    // spill would overwrite the other word of the original spill slot with
    // an unrelated physical-register value. Preserve that word in memory.
    //
    // First, the other word is never defined when every def writes the same
    // word, however many defs there are, for example a split copy followed by
    // a two-address update of that word.
    for (const MachineOperand &MO : MF.getRegInfo().def_operands(SrcReg)) {
      unsigned DefSubReg = MO.getSubReg();
      if ((DefSubReg != AVM::sub_lo16 && DefSubReg != AVM::sub_hi16) ||
          (SubReg && SubReg != DefSubReg)) {
        SubReg = 0;
        break;
      }
      SubReg = DefSubReg;
    }
    // Otherwise, find the words defined at the spill. A def of a word that
    // is read-undef ends the liveness of the other word, and a def of the
    // whole pair defines both, so the nearest of either ends the search.
    // Reaching the block start leaves both words live.
    if (!SubReg) {
      unsigned Lanes = 0; // Bit 0 is the low word, bit 1 the high word.
      for (MachineBasicBlock::iterator It = MI; It != MBB.begin();) {
        const MachineInstr &Prev = *--It;
        if (Prev.isDebugInstr())
          continue;
        bool Ends = false;
        for (const MachineOperand &MO : Prev.all_defs()) {
          if (MO.getReg() != SrcReg)
            continue;
          unsigned DefSubReg = MO.getSubReg();
          if (DefSubReg == AVM::sub_lo16 || DefSubReg == AVM::sub_hi16) {
            Lanes |= DefSubReg == AVM::sub_lo16 ? 1 : 2;
            Ends |= MO.isUndef();
          } else {
            Lanes = 3;
            Ends = true;
          }
        }
        if (Ends) {
          if (Lanes == 1)
            SubReg = AVM::sub_lo16;
          else if (Lanes == 2)
            SubReg = AVM::sub_hi16;
          break;
        }
      }
    }
    Offset = SubReg == AVM::sub_hi16 ? 2 : 0;
  }
  MachineMemOperand *MMO = MF.getMachineMemOperand(
      MachinePointerInfo::getFixedStack(MF, FrameIndex, Offset),
      MachineMemOperand::MOStore, SubReg ? 2 : MFI.getObjectSize(FrameIndex),
      Align(1));
  unsigned Opcode;
  if (SubReg || AVM::GPR16RegClass.hasSubClassEq(RC))
    Opcode = AVM::STACK_STORE16_PSEUDO;
  else if (AVM::GPR32RegClass.hasSubClassEq(RC))
    Opcode = AVM::STACK_STORE32_PSEUDO;
  else
    report_fatal_error("unsupported AVM spill register class");
  DebugLoc DL = MI == MBB.end() ? DebugLoc() : MI->getDebugLoc();
  BuildMI(MBB, MI, DL, get(Opcode))
      .addFrameIndex(FrameIndex)
      .addImm(Offset)
      .addReg(SrcReg, getKillRegState(IsKill), SubReg)
      .addMemOperand(MMO)
      .setMIFlag(Flags);
}

void AVMInstrInfo::loadRegFromStackSlot(MachineBasicBlock &MBB,
                                        MachineBasicBlock::iterator MI,
                                        Register DestReg, int FrameIndex,
                                        const TargetRegisterClass *RC, Register,
                                        unsigned SubReg,
                                        MachineInstr::MIFlag Flags) const {
  if (SubReg)
    report_fatal_error("AVM subregister reloads are not supported");
  MachineFunction &MF = *MBB.getParent();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  MachineMemOperand *MMO = MF.getMachineMemOperand(
      MachinePointerInfo::getFixedStack(MF, FrameIndex),
      MachineMemOperand::MOLoad, MFI.getObjectSize(FrameIndex), Align(1));
  unsigned Opcode;
  if (AVM::GPR16RegClass.hasSubClassEq(RC))
    Opcode = AVM::STACK_LOAD16_PSEUDO;
  else if (AVM::GPR32RegClass.hasSubClassEq(RC))
    Opcode = AVM::STACK_LOAD32_PSEUDO;
  else
    report_fatal_error("unsupported AVM reload register class");
  DebugLoc DL = MI == MBB.end() ? DebugLoc() : MI->getDebugLoc();
  BuildMI(MBB, MI, DL, get(Opcode), DestReg)
      .addFrameIndex(FrameIndex)
      .addImm(0)
      .addMemOperand(MMO)
      .setMIFlag(Flags);
}

MachineInstr *AVMInstrInfo::foldMemoryOperandImpl(
    MachineFunction &MF, MachineInstr &MI, ArrayRef<unsigned> Ops,
    int FrameIndex, MachineInstr *&, LiveIntervals *, VirtRegMap *) const {
  if (!MI.isCopy() || MI.getNumOperands() != 2 || Ops.size() != 1 ||
      Ops.front() != 1)
    return nullptr;

  const MachineOperand &Src = MI.getOperand(1);
  if (!Src.getReg().isVirtual() || Src.isUndef() ||
      (Src.getSubReg() != AVM::sub_lo16 && Src.getSubReg() != AVM::sub_hi16))
    return nullptr;

  // The destination takes one word: a word register, or a word of another
  // pair, such as the copy a live range split leaves behind.
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  const MachineOperand &DstOp = MI.getOperand(0);
  Register Dst = DstOp.getReg();
  if (DstOp.getSubReg()) {
    if (!Dst.isVirtual() ||
        (DstOp.getSubReg() != AVM::sub_lo16 &&
         DstOp.getSubReg() != AVM::sub_hi16) ||
        !AVM::GPR32RegClass.hasSubClassEq(MRI.getRegClass(Dst)))
      return nullptr;
  } else if (Dst.isPhysical()
                 ? !AVM::GPR16RegClass.contains(Dst)
                 : !AVM::GPR16RegClass.hasSubClassEq(MRI.getRegClass(Dst))) {
    return nullptr;
  }

  unsigned Size, Offset;
  if (!getStackSlotRange(MRI.getRegClass(Src.getReg()), Src.getSubReg(), Size,
                         Offset, MF) ||
      MF.getFrameInfo().getObjectSize(FrameIndex) < Offset + Size)
    return nullptr;

  // Reload the requested lane directly into the COPY destination. Requiring
  // an aligned pair at the use can exhaust the available registers even when
  // the scalar destination is free, for example during call argument setup.
  return BuildMI(*MI.getParent(), MI, MI.getDebugLoc(),
                 get(AVM::STACK_LOAD16_PSEUDO))
      .add(MI.getOperand(0))
      .addFrameIndex(FrameIndex)
      .addImm(Offset);
}

namespace {
MachineOperand getConditionOperand(const MachineInstr &MI) {
  if (MI.getOpcode() == AVM::BR_CC_PSEUDO)
    return MI.getOperand(1);
  const auto *Entry = AVM::findBranchCondition(MI.getOpcode());
  assert(Entry && "expected an AVM conditional branch");
  return MachineOperand::CreateImm(Entry->Code);
}

unsigned getSemanticBranchSize(const MachineInstr &MI) {
  if (MI.getOpcode() == AVM::BR_CC_PSEUDO)
    return AVM::Encoding::RelaxCondSize;
  if (MI.getOpcode() == AVM::JMP_PSEUDO)
    return AVM::Encoding::FarSize;
  return MI.getDesc().getSize();
}

unsigned countPredicableCopies(MachineBasicBlock &MBB) {
  unsigned Count = 0;
  for (MachineInstr &MI : MBB) {
    if (MI.isDebugInstr() || MI.isBranch())
      continue;
    if (MI.getOpcode() == AVM::COPY16_PSEUDO)
      ++Count;
    else if (MI.getOpcode() == AVM::COPY32_PSEUDO)
      Count += 2;
    else
      return std::numeric_limits<unsigned>::max();
    if (Count > 2)
      return Count;
  }
  return Count;
}
} // namespace

bool AVMInstrInfo::analyzeBranch(MachineBasicBlock &MBB,
                                 MachineBasicBlock *&TBB,
                                 MachineBasicBlock *&FBB,
                                 SmallVectorImpl<MachineOperand> &Cond,
                                 bool) const {
  TBB = FBB = nullptr;
  Cond.clear();

  SmallVector<MachineInstr *, 2> Branches;
  for (MachineInstr &MI : llvm::reverse(MBB)) {
    if (MI.isDebugInstr())
      continue;
    if (!MI.isTerminator())
      break;
    if (!AVM::isConditionalBranch(MI.getOpcode()) &&
        !AVM::isDirectJump(MI.getOpcode()))
      return true;
    Branches.push_back(&MI);
    if (Branches.size() == 2)
      break;
  }
  if (Branches.empty())
    return false;

  MachineInstr *Last = Branches[0];
  if (AVM::isConditionalBranch(Last->getOpcode())) {
    if (!Last->getOperand(0).isMBB())
      return true;
    TBB = Last->getOperand(0).getMBB();
    Cond.push_back(getConditionOperand(*Last));
    return false;
  }

  if (!Last->getOperand(0).isMBB())
    return true;
  if (Branches.size() == 1) {
    TBB = Last->getOperand(0).getMBB();
    return false;
  }

  MachineInstr *First = Branches[1];
  if (!AVM::isConditionalBranch(First->getOpcode()) ||
      !First->getOperand(0).isMBB())
    return true;
  TBB = First->getOperand(0).getMBB();
  FBB = Last->getOperand(0).getMBB();
  Cond.push_back(getConditionOperand(*First));
  return false;
}

unsigned AVMInstrInfo::removeBranch(MachineBasicBlock &MBB,
                                    int *BytesRemoved) const {
  unsigned Removed = 0;
  int Bytes = 0;
  while (!MBB.empty() && Removed != 2) {
    MachineBasicBlock::iterator I = MBB.getLastNonDebugInstr();
    if (I == MBB.end() || (!AVM::isConditionalBranch(I->getOpcode()) &&
                           !AVM::isDirectJump(I->getOpcode())))
      break;
    Bytes += getSemanticBranchSize(*I);
    I->eraseFromParent();
    ++Removed;
  }
  if (BytesRemoved)
    *BytesRemoved = Bytes;
  return Removed;
}

unsigned AVMInstrInfo::insertBranch(MachineBasicBlock &MBB,
                                    MachineBasicBlock *TBB,
                                    MachineBasicBlock *FBB,
                                    ArrayRef<MachineOperand> Cond,
                                    const DebugLoc &DL, int *BytesAdded) const {
  assert(TBB && "AVM branch target is required");
  assert((Cond.empty() || Cond.size() == 1) && "invalid AVM branch condition");
  unsigned Added = 0;
  int Bytes = 0;
  if (Cond.empty()) {
    BuildMI(&MBB, DL, get(AVM::JMP_PSEUDO)).addMBB(TBB);
    Added = 1;
    Bytes = AVM::Encoding::FarSize;
  } else {
    assert(Cond[0].isImm() && "AVM condition must be an immediate");
    BuildMI(&MBB, DL, get(AVM::BR_CC_PSEUDO))
        .addMBB(TBB)
        .addImm(Cond[0].getImm());
    Added = 1;
    Bytes = AVM::Encoding::RelaxCondSize;
    if (FBB) {
      BuildMI(&MBB, DL, get(AVM::JMP_PSEUDO)).addMBB(FBB);
      ++Added;
      Bytes += AVM::Encoding::FarSize;
    }
  }
  if (BytesAdded)
    *BytesAdded = Bytes;
  return Added;
}

bool AVMInstrInfo::reverseBranchCondition(
    SmallVectorImpl<MachineOperand> &Cond) const {
  if (Cond.size() != 1 || !Cond[0].isImm())
    return true;
  int64_t CC = Cond[0].getImm();
  if (CC < 0 || CC >= AVMCC::NumConditions)
    return true;
  Cond[0].setImm(AVMCC::inverse(CC));
  return false;
}

bool AVMInstrInfo::isPredicated(const MachineInstr &MI) const {
  unsigned Opcode = MI.getOpcode();
  return Opcode == AVM::CMOV16_PSEUDO || Opcode == AVM::CMOV32_PSEUDO ||
         AVM::findCondition(Opcode, &AVM::ConditionOpcodes::CMov);
}

bool AVMInstrInfo::isPredicable(const MachineInstr &MI) const {
  return MI.getOpcode() == AVM::COPY16_PSEUDO ||
         MI.getOpcode() == AVM::COPY32_PSEUDO;
}

bool AVMInstrInfo::PredicateInstruction(MachineInstr &MI,
                                        ArrayRef<MachineOperand> Pred) const {
  if (Pred.size() != 1 || !Pred[0].isImm() || !isPredicable(MI))
    return false;
  Register Dest = MI.getOperand(0).getReg();
  MI.setDesc(get(MI.getOpcode() == AVM::COPY32_PSEUDO ? AVM::CMOV32_PSEUDO
                                                      : AVM::CMOV16_PSEUDO));
  MI.addOperand(MachineOperand::CreateReg(Dest, false));
  MI.addOperand(MachineOperand::CreateImm(Pred[0].getImm()));
  MI.addOperand(MachineOperand::CreateReg(AVM::CC, false, true));
  return true;
}

bool AVMInstrInfo::ClobbersPredicate(MachineInstr &MI,
                                     std::vector<MachineOperand> &,
                                     bool) const {
  return MI.modifiesRegister(AVM::CC, &RI);
}

bool AVMInstrInfo::isProfitableToIfCvt(MachineBasicBlock &MBB, unsigned,
                                       unsigned, BranchProbability) const {
  if (MBB.getParent()->getFunction().hasOptSize())
    return false;
  unsigned Copies = countPredicableCopies(MBB);
  return Copies >= 1 && Copies <= 2;
}

bool AVMInstrInfo::isProfitableToIfCvt(MachineBasicBlock &TMBB, unsigned,
                                       unsigned, MachineBasicBlock &FMBB,
                                       unsigned, unsigned,
                                       BranchProbability) const {
  if (TMBB.getParent()->getFunction().hasOptSize())
    return false;
  unsigned TrueCopies = countPredicableCopies(TMBB);
  unsigned FalseCopies = countPredicableCopies(FMBB);
  return TrueCopies != std::numeric_limits<unsigned>::max() &&
         FalseCopies != std::numeric_limits<unsigned>::max() &&
         TrueCopies + FalseCopies >= 1 && TrueCopies + FalseCopies <= 2;
}

// Keep the machine-level size and cost in sync with final MC selection.
// The stack offset and physical register are both needed to pick a slot.
static bool isShortStackWord(const MachineInstr &MI, unsigned RegIndex) {
  const MachineOperand &R = MI.getOperand(RegIndex);
  const MachineOperand &Offset = MI.getOperand(1 - RegIndex);
  return R.isReg() && R.getReg().isPhysical() &&
         AVM::UpperGPR16RegClass.contains(R.getReg()) && Offset.isImm() &&
         (Offset.getImm() == 0 || Offset.getImm() == 2);
}

unsigned AVMInstrInfo::getInstSizeInBytes(const MachineInstr &MI) const {
  auto IsUpperReg = [](Register Reg) {
    return Reg.isPhysical() && AVM::UpperGPR16RegClass.contains(Reg);
  };
  auto IsUpper = [&](const MachineOperand &MO) {
    return MO.isReg() && IsUpperReg(MO.getReg());
  };
  auto ImmediateSize = [&](Register Reg, uint16_t Value) {
    if (Value == 0 && IsUpperReg(Reg))
      return get(AVM::XOR).getSize();
    bool IsByte = Value <= 0xff;
    unsigned Opcode = IsUpperReg(Reg)
                          ? (IsByte ? AVM::LDI8 : AVM::LDI16)
                          : (IsByte ? AVM::COLDLDI8 : AVM::COLDLDI16);
    return get(Opcode).getSize();
  };
  auto MoveSize = [&](Register Dest, Register Src) {
    if (Dest == Src)
      return 0U;
    unsigned Opcode =
        IsUpperReg(Dest) && IsUpperReg(Src) ? AVM::MOV : AVM::MOV_RR;
    return get(Opcode).getSize();
  };
  auto CompactBinary = [&]() {
    return IsUpper(MI.getOperand(0)) && IsUpper(MI.getOperand(1)) &&
                   IsUpper(MI.getOperand(2))
               ? 1U
               : 2U;
  };

  switch (MI.getOpcode()) {
  case AVM::COPY16_PSEUDO:
    return MoveSize(MI.getOperand(0).getReg(), MI.getOperand(1).getReg());
  case AVM::COPY32_PSEUDO:
    return MI.getOperand(0).getReg() == MI.getOperand(1).getReg() ? 0 : 2;
  case AVM::LDI8_PSEUDO:
    return ImmediateSize(MI.getOperand(0).getReg(),
                         static_cast<uint8_t>(MI.getOperand(1).getImm()));
  case AVM::LDI16_PSEUDO:
    return ImmediateSize(MI.getOperand(0).getReg(),
                         static_cast<uint16_t>(MI.getOperand(1).getImm()));
  case AVM::DATA_ADDR_PSEUDO:
    return IsUpper(MI.getOperand(0)) ? get(AVM::LDI16).getSize()
                                     : get(AVM::COLDLDI16).getSize();
  case AVM::LDI32_PSEUDO: {
    const AVMRegisterInfo &TRI = getRegisterInfo();
    Register Dest = MI.getOperand(0).getReg();
    Register Lo = TRI.getSubReg(Dest, AVM::sub_lo16);
    Register Hi = TRI.getSubReg(Dest, AVM::sub_hi16);
    return ImmediateSize(Lo, static_cast<uint16_t>(MI.getOperand(1).getImm())) +
           ImmediateSize(Hi, static_cast<uint16_t>(MI.getOperand(2).getImm()));
  }
  case AVM::PROG_ADDR_PSEUDO:
    return get(AVM::LDI16).getSize() + get(AVM::LDI8).getSize();
  case AVM::PROG_CANON_PSEUDO:
    return get(AVM::ZEXT8).getSize();
  case AVM::ZEXT16_32_PSEUDO: {
    const AVMRegisterInfo &TRI = getRegisterInfo();
    Register Dest = MI.getOperand(0).getReg();
    Register Src = MI.getOperand(1).getReg();
    Register Lo = TRI.getSubReg(Dest, AVM::sub_lo16);
    Register Hi = TRI.getSubReg(Dest, AVM::sub_hi16);
    return MoveSize(Lo, Src) + ImmediateSize(Hi, 0);
  }
  case AVM::BUILD_PAIR_PSEUDO: {
    const AVMRegisterInfo &TRI = getRegisterInfo();
    Register Dest = MI.getOperand(0).getReg();
    Register Lo = TRI.getSubReg(Dest, AVM::sub_lo16);
    Register Hi = TRI.getSubReg(Dest, AVM::sub_hi16);
    Register SrcLo = MI.getOperand(1).getReg();
    Register SrcHi = MI.getOperand(2).getReg();
    if (Lo == SrcHi && Hi == SrcLo)
      return 3 * get(IsUpperReg(Lo) ? AVM::XOR : AVM::XOR_RR).getSize();
    return MoveSize(Lo, SrcLo) + MoveSize(Hi, SrcHi);
  }
  case AVM::SEXT16_32_PSEUDO: {
    const AVMRegisterInfo &TRI = getRegisterInfo();
    Register Dest = MI.getOperand(0).getReg();
    Register Src = MI.getOperand(1).getReg();
    Register Lo = TRI.getSubReg(Dest, AVM::sub_lo16);
    Register Hi = TRI.getSubReg(Dest, AVM::sub_hi16);
    return MoveSize(Lo, Src) + MoveSize(Hi, Src) + get(AVM::ASR16I).getSize();
  }
  case AVM::SHL32_16_PSEUDO:
  case AVM::SRL32_16_PSEUDO:
  case AVM::SRA32_16_PSEUDO: {
    const AVMRegisterInfo &TRI = getRegisterInfo();
    Register Dest = MI.getOperand(0).getReg();
    Register Src = MI.getOperand(1).getReg();
    Register DestLo = TRI.getSubReg(Dest, AVM::sub_lo16);
    Register DestHi = TRI.getSubReg(Dest, AVM::sub_hi16);
    Register SrcLo = TRI.getSubReg(Src, AVM::sub_lo16);
    Register SrcHi = TRI.getSubReg(Src, AVM::sub_hi16);
    if (MI.getOpcode() == AVM::SHL32_16_PSEUDO)
      return MoveSize(DestHi, SrcLo) + ImmediateSize(DestLo, 0);
    if (MI.getOpcode() == AVM::SRL32_16_PSEUDO)
      return MoveSize(DestLo, SrcHi) + ImmediateSize(DestHi, 0);
    return MoveSize(DestLo, SrcHi) + MoveSize(DestHi, SrcHi) +
           get(AVM::ASR16I).getSize();
  }
  case AVM::ADD16_PSEUDO:
  case AVM::ADD16_FIXED_RHS_PSEUDO:
  case AVM::SUB16_PSEUDO:
  case AVM::AND16_PSEUDO:
  case AVM::OR16_PSEUDO:
  case AVM::XOR16_PSEUDO:
    return CompactBinary();
  case AVM::BOOL16_PSEUDO:
    return get(AVM::BOOL).getSize();
  case AVM::ST8:
  case AVM::ST16:
    return MI.getOperand(0).getReg() == MI.getOperand(1).getReg() ? 3 : 1;
  case AVM::CMP:
    return MI.getOperand(0).getReg() == MI.getOperand(1).getReg() ? 2 : 1;
  case AVM::LDSP16:
  case AVM::LDSP16_COMPACT:
    return isShortStackWord(MI, 0) ? 1 : MI.getDesc().getSize();
  case AVM::STSP16:
  case AVM::STSP16_COMPACT:
    return isShortStackWord(MI, 1) ? 1 : MI.getDesc().getSize();
  case AVM::ZEXT8:
  case AVM::TST8:
  case AVM::TST8_PSEUDO:
  case AVM::ZEXT8_PSEUDO:
    return IsUpper(MI.getOperand(0)) ? 1 : 2;
  case AVM::SEXT8_PSEUDO:
  case AVM::INC16_PSEUDO:
  case AVM::DEC16_PSEUDO:
  case AVM::MUL8_PSEUDO:
  case AVM::MULU8W_PSEUDO:
  case AVM::MULU8W_FLEX_PSEUDO:
  case AVM::MULS8W_PSEUDO:
  case AVM::MULSU8W_PSEUDO:
  case AVM::MUL16_PSEUDO:
  case AVM::UDIV16_PSEUDO:
  case AVM::UREM16_PSEUDO:
  case AVM::SDIV16_PSEUDO:
  case AVM::SREM16_PSEUDO:
  case AVM::TST16_PSEUDO:
  case AVM::CSET_PSEUDO:
  case AVM::CMOV16_PSEUDO:
  case AVM::LSR16_1_PSEUDO:
  case AVM::ASR16_1_PSEUDO:
  case AVM::LSL16I_PSEUDO:
  case AVM::LSR16I_PSEUDO:
  case AVM::ASR16I_PSEUDO:
  case AVM::SHL16V_PSEUDO:
  case AVM::LSR16V_PSEUDO:
  case AVM::ASR16V_PSEUDO:
    return 2;
  case AVM::ADDIS8_PSEUDO:
  case AVM::CMPIS8_PSEUDO:
    return IsUpper(MI.getOperand(0)) ? 2 : 3;
  case AVM::CMP16_PSEUDO:
    return IsUpper(MI.getOperand(0)) && IsUpper(MI.getOperand(1)) ? 1 : 2;
  case AVM::ADD32_PSEUDO:
  case AVM::ADD32_FIXED_RHS_PSEUDO:
  case AVM::SUB32_PSEUDO:
  case AVM::PROG_ADD_PSEUDO:
    return get(AVM::ADD32).getSize() + (MI.getOpcode() == AVM::PROG_ADD_PSEUDO
                                            ? get(AVM::ZEXT8).getSize()
                                            : 0);
  case AVM::AND32_PSEUDO:
  case AVM::OR32_PSEUDO:
  case AVM::XOR32_PSEUDO:
    return 2 * get(AVM::XOR_RR).getSize();
  case AVM::BSWAP32_PSEUDO:
    return 2 * get(AVM::BSWAP16).getSize() + 3 * get(AVM::XOR_RR).getSize();
  case AVM::CMP32_PSEUDO:
    return get(AVM::CMP32).getSize();
  case AVM::LOAD24_PSEUDO: {
    Register Dest = MI.getOperand(0).getReg();
    if (!IsUpper(MI.getOperand(1)) || !Dest.isPhysical())
      return get(AVM::GPLD16_POST).getSize() + get(AVM::DPLD8U).getSize();
    Register Hi = getRegisterInfo().getSubReg(Dest, AVM::sub_hi16);
    return get(AVM::F7LD16_POST).getSize() +
           get(IsUpperReg(Hi) ? AVM::LD8U : AVM::F5LD8U).getSize();
  }
  case AVM::STORE24_PSEUDO:
    return get(AVM::GPST16_POST).getSize() + get(AVM::DPST8).getSize();
  case AVM::PLOAD8U_PSEUDO:
  case AVM::PLOAD8S_PSEUDO:
    return get(AVM::LDP8U).getSize();
  case AVM::PLOAD16_PSEUDO:
    return get(AVM::LDP16).getSize();
  case AVM::PLOAD24_PSEUDO:
    return get(AVM::LDP24).getSize();
  case AVM::PLOAD32_PSEUDO:
    return get(AVM::LDP32).getSize();
  case AVM::PLOAD8U_POST_PSEUDO:
    return get(AVM::LDP8U_POST).getSize();
  case AVM::PLOAD16_POST_PSEUDO:
    return get(AVM::LDP16_POST).getSize();
  case AVM::PLOAD24_POST_PSEUDO:
    return get(AVM::LDP24_POST).getSize();
  case AVM::PLOAD32_POST_PSEUDO:
    return get(AVM::LDP32_POST).getSize();
  case AVM::FADD_PSEUDO:
  case AVM::FSUB_PSEUDO:
  case AVM::FMUL_PSEUDO:
  case AVM::FDIV_PSEUDO:
  case AVM::FMIN_PSEUDO:
  case AVM::FMAX_PSEUDO:
  case AVM::FNEG_PSEUDO:
  case AVM::FABS_PSEUDO:
  case AVM::FTRUNC_PSEUDO:
  case AVM::FFLOOR_PSEUDO:
  case AVM::FCEIL_PSEUDO:
  case AVM::FROUND_PSEUDO:
  case AVM::FMOD_PSEUDO:
  case AVM::FREMPIO2_PSEUDO:
  case AVM::FMA_PSEUDO:
  case AVM::FSQRT_PSEUDO:
  case AVM::S16TOF_PSEUDO:
  case AVM::U16TOF_PSEUDO:
  case AVM::S32TOF_PSEUDO:
  case AVM::U32TOF_PSEUDO:
  case AVM::FTOS16_PSEUDO:
  case AVM::FTOU16_PSEUDO:
  case AVM::FTOS32_PSEUDO:
  case AVM::FTOU32_PSEUDO:
  case AVM::FCMP_PSEUDO:
    return 2;
  case AVM::CMOV32_PSEUDO:
    return 4;
  case AVM::SHL16_SMALL_PSEUDO: {
    unsigned Count = MI.getOperand(2).getImm();
    return Count * (IsUpper(MI.getOperand(0)) ? 1U : 2U);
  }
  case AVM::BR_CC_PSEUDO:
    return 6;
  case AVM::JMP_PSEUDO:
    return 4;
  default:
    return MI.getDesc().getSize();
  }
}

unsigned AVMInstrInfo::getInstrLatency(const InstrItineraryData *ItinData,
                                       const MachineInstr &MI,
                                       unsigned *PredCost) const {
  using AVM::AVMCostKind;
  auto Fixed = [](AVMCostKind Kind) { return AVM::getFixedCycles(Kind); };
  auto Typical = [](AVMCostKind Kind) {
    return AVM::getCycleRange(Kind).Typical;
  };
  auto NotTaken = [](AVMCostKind Kind) {
    return AVM::getBranchCycles(Kind, false);
  };
  auto IsUpper = [](Register Reg) {
    return Reg.isPhysical() && AVM::UpperGPR16RegClass.contains(Reg);
  };
  auto GetPhysicalSubReg = [&](Register Reg, unsigned SubReg) -> Register {
    // Before register allocation, the physical subregister is unknown.
    if (Reg.isPhysical())
      return getRegisterInfo().getSubReg(Reg, SubReg);
    return Register();
  };
  auto ImmediateLatency = [&](Register Reg, uint16_t Value) {
    if (Value == 0 && IsUpper(Reg))
      return Fixed(AVMCostKind::ClrUpper);
    if (Value <= 0xff)
      return Fixed(IsUpper(Reg) ? AVMCostKind::Ldi8Upper
                                : AVMCostKind::Ldi8Lower);
    return Fixed(IsUpper(Reg) ? AVMCostKind::Ldi16Upper
                              : AVMCostKind::Ldi16Lower);
  };
  auto MoveLatency = [&](Register Dest, Register Src) {
    if (Dest.isValid() && Dest == Src)
      return 0U;
    return Fixed(IsUpper(Dest) && IsUpper(Src) ? AVMCostKind::MovUpper
                                               : AVMCostKind::MovFull);
  };

  switch (MI.getOpcode()) {
  case AVM::BOOL16_PSEUDO:
    return Fixed(AVMCostKind::Bool);
  case AVM::COPY16_PSEUDO:
    return MoveLatency(MI.getOperand(0).getReg(), MI.getOperand(1).getReg());
  case AVM::COPY32_PSEUDO: {
    Register Dest = MI.getOperand(0).getReg();
    Register Src = MI.getOperand(1).getReg();
    if (Dest == Src)
      return 0;
    if (AVM::UpperGPR32RegClass.contains(Dest, Src))
      return 2 * Fixed(AVMCostKind::MovUpper);
    return Fixed(AVMCostKind::Mov32Full);
  }
  case AVM::LDI8_PSEUDO:
    return ImmediateLatency(MI.getOperand(0).getReg(),
                            static_cast<uint8_t>(MI.getOperand(1).getImm()));
  case AVM::LDI16_PSEUDO:
    return ImmediateLatency(MI.getOperand(0).getReg(),
                            static_cast<uint16_t>(MI.getOperand(1).getImm()));
  case AVM::LDI32_PSEUDO: {
    Register Dest = MI.getOperand(0).getReg();
    Register Lo = GetPhysicalSubReg(Dest, AVM::sub_lo16);
    Register Hi = GetPhysicalSubReg(Dest, AVM::sub_hi16);
    return ImmediateLatency(Lo,
                            static_cast<uint16_t>(MI.getOperand(1).getImm())) +
           ImmediateLatency(Hi,
                            static_cast<uint16_t>(MI.getOperand(2).getImm()));
  }
  case AVM::PROG_ADDR_PSEUDO:
    return Fixed(AVMCostKind::Ldi16Upper) + Fixed(AVMCostKind::Ldi8Upper);
  case AVM::PROG_CANON_PSEUDO:
    return Fixed(AVMCostKind::ZExt8);
  case AVM::ZEXT16_32_PSEUDO: {
    Register Dest = MI.getOperand(0).getReg();
    Register Src = MI.getOperand(1).getReg();
    Register Lo = GetPhysicalSubReg(Dest, AVM::sub_lo16);
    Register Hi = GetPhysicalSubReg(Dest, AVM::sub_hi16);
    return MoveLatency(Lo, Src) + ImmediateLatency(Hi, 0);
  }
  case AVM::BUILD_PAIR_PSEUDO: {
    Register Dest = MI.getOperand(0).getReg();
    Register Lo = GetPhysicalSubReg(Dest, AVM::sub_lo16);
    Register Hi = GetPhysicalSubReg(Dest, AVM::sub_hi16);
    Register SrcLo = MI.getOperand(1).getReg();
    Register SrcHi = MI.getOperand(2).getReg();
    if (Dest.isPhysical() && Lo == SrcHi && Hi == SrcLo)
      return 3 *
             Fixed(IsUpper(Lo) ? AVMCostKind::XorUpper : AVMCostKind::XorFull);
    return MoveLatency(Lo, SrcLo) + MoveLatency(Hi, SrcHi);
  }
  case AVM::SEXT16_32_PSEUDO: {
    Register Dest = MI.getOperand(0).getReg();
    Register Src = MI.getOperand(1).getReg();
    Register Lo = GetPhysicalSubReg(Dest, AVM::sub_lo16);
    Register Hi = GetPhysicalSubReg(Dest, AVM::sub_hi16);
    return MoveLatency(Lo, Src) + MoveLatency(Hi, Src) +
           AVM::getShiftCycles(AVMCostKind::Asr16I, 15);
  }
  case AVM::SHL32_16_PSEUDO:
  case AVM::SRL32_16_PSEUDO:
  case AVM::SRA32_16_PSEUDO: {
    Register Dest = MI.getOperand(0).getReg();
    Register Src = MI.getOperand(1).getReg();
    Register DestLo = GetPhysicalSubReg(Dest, AVM::sub_lo16);
    Register DestHi = GetPhysicalSubReg(Dest, AVM::sub_hi16);
    Register SrcLo = GetPhysicalSubReg(Src, AVM::sub_lo16);
    Register SrcHi = GetPhysicalSubReg(Src, AVM::sub_hi16);
    if (MI.getOpcode() == AVM::SHL32_16_PSEUDO)
      return MoveLatency(DestHi, SrcLo) + ImmediateLatency(DestLo, 0);
    if (MI.getOpcode() == AVM::SRL32_16_PSEUDO)
      return MoveLatency(DestLo, SrcHi) + ImmediateLatency(DestHi, 0);
    return MoveLatency(DestLo, SrcHi) + MoveLatency(DestHi, SrcHi) +
           AVM::getShiftCycles(AVMCostKind::Asr16I, 15);
  }
  case AVM::ADD32_PSEUDO:
  case AVM::ADD32_FIXED_RHS_PSEUDO:
    return Fixed(AVMCostKind::Add32);
  case AVM::SUB32_PSEUDO:
    return Fixed(AVMCostKind::Sub32);
  case AVM::AND32_PSEUDO:
    return 2 * Fixed(AVMCostKind::AndUpper);
  case AVM::OR32_PSEUDO:
    return 2 * Fixed(AVMCostKind::OrUpper);
  case AVM::XOR32_PSEUDO:
    return 2 * Fixed(AVMCostKind::XorUpper);
  case AVM::PROG_ADD_PSEUDO:
    return Fixed(AVMCostKind::Add32) + Fixed(AVMCostKind::ZExt8);
  case AVM::BSWAP32_PSEUDO:
    return 2 * Fixed(AVMCostKind::BSwap16) + 3 * Fixed(AVMCostKind::XorUpper);
  case AVM::CMP32_PSEUDO:
    return Fixed(AVMCostKind::Cmp32);
  case AVM::LOAD24_PSEUDO: {
    Register Dest = MI.getOperand(0).getReg();
    if (!IsUpper(MI.getOperand(1).getReg()) || !Dest.isPhysical())
      return Fixed(AVMCostKind::Ld16PostIncGeneral) +
             Fixed(AVMCostKind::Ld8UDisplaced);
    Register Hi = getRegisterInfo().getSubReg(Dest, AVM::sub_hi16);
    return Fixed(AVMCostKind::Ld16PostIncDense) +
           Fixed(IsUpper(Hi) ? AVMCostKind::Ld8UUpper : AVMCostKind::Ld8UDense);
  }
  case AVM::STORE24_PSEUDO:
    return Fixed(AVMCostKind::St16PostIncGeneral) +
           Fixed(AVMCostKind::St8Displaced);
  case AVM::PLOAD8U_PSEUDO:
    return Fixed(AVMCostKind::Ldp8U);
  case AVM::PLOAD8S_PSEUDO:
    return Fixed(AVMCostKind::Ldp8S);
  case AVM::PLOAD16_PSEUDO:
    return Fixed(AVMCostKind::Ldp16);
  case AVM::PLOAD24_PSEUDO:
    return Fixed(AVMCostKind::Ldp24);
  case AVM::PLOAD32_PSEUDO:
    return Fixed(AVMCostKind::Ldp32);
  case AVM::PLOAD8U_POST_PSEUDO:
    return Fixed(AVMCostKind::Ldp8UPostInc);
  case AVM::PLOAD16_POST_PSEUDO:
    return Fixed(AVMCostKind::Ldp16PostInc);
  case AVM::PLOAD24_POST_PSEUDO:
    return Fixed(AVMCostKind::Ldp24PostInc);
  case AVM::PLOAD32_POST_PSEUDO:
    return Fixed(AVMCostKind::Ldp32PostInc);
  case AVM::FSQRT:
    return Typical(AVMCostKind::FSqrt);
  case AVM::FTRUNC_PSEUDO:
  case AVM::FTRUNC:
    return Typical(AVMCostKind::FTrunc);
  case AVM::FFLOOR_PSEUDO:
  case AVM::FFLOOR:
    return Typical(AVMCostKind::FFloor);
  case AVM::FCEIL_PSEUDO:
  case AVM::FCEIL:
    return Typical(AVMCostKind::FCeil);
  case AVM::FROUND_PSEUDO:
  case AVM::FROUND:
    return Typical(AVMCostKind::FRound);
  case AVM::FMOD_PSEUDO:
  case AVM::FMOD:
    return Typical(AVMCostKind::FMod);
  case AVM::FREMPIO2_PSEUDO:
  case AVM::FREMPIO2:
    return Typical(AVMCostKind::FRemPio2);
  case AVM::FMA_PSEUDO:
  case AVM::FMA:
    return Typical(AVMCostKind::FMA);
  case AVM::FADD_PSEUDO:
    return Typical(AVMCostKind::FAdd);
  case AVM::FSUB_PSEUDO:
    return Typical(AVMCostKind::FSub);
  case AVM::FMUL_PSEUDO:
    return Typical(AVMCostKind::FMul);
  case AVM::FDIV_PSEUDO:
    return Typical(AVMCostKind::FDiv);
  case AVM::FMIN_PSEUDO:
    return Typical(AVMCostKind::FMin);
  case AVM::FMAX_PSEUDO:
    return Typical(AVMCostKind::FMax);
  case AVM::FSQRT_PSEUDO:
    return Typical(AVMCostKind::FSqrt);
  case AVM::FNEG_PSEUDO:
    return Fixed(AVMCostKind::FNeg);
  case AVM::FABS_PSEUDO:
    return Fixed(AVMCostKind::FAbs);
  case AVM::S16TOF_PSEUDO:
    return Typical(AVMCostKind::S16ToF);
  case AVM::U16TOF_PSEUDO:
    return Typical(AVMCostKind::U16ToF);
  case AVM::FTOS16_PSEUDO:
    return Typical(AVMCostKind::FToS16);
  case AVM::FTOU16_PSEUDO:
    return Typical(AVMCostKind::FToU16);
  case AVM::S32TOF_PSEUDO:
    return Typical(AVMCostKind::S32ToF);
  case AVM::U32TOF_PSEUDO:
    return Typical(AVMCostKind::U32ToF);
  case AVM::FTOS32_PSEUDO:
    return Typical(AVMCostKind::FToS32);
  case AVM::FTOU32_PSEUDO:
    return Typical(AVMCostKind::FToU32);
  case AVM::FCMP_PSEUDO:
    return Typical(AVMCostKind::FCmp);
  case AVM::MOV:
    return Fixed(AVMCostKind::MovUpper);
  case AVM::MOV_RR:
    return Fixed(AVMCostKind::MovFull);
  case AVM::MOV32_F2:
    return Fixed(AVMCostKind::Mov32Full);
  case AVM::LDI8:
    return Fixed(AVMCostKind::Ldi8Upper);
  case AVM::COLDLDI8:
    return Fixed(AVMCostKind::Ldi8Lower);
  case AVM::LDI16:
    return Fixed(AVMCostKind::Ldi16Upper);
  case AVM::COLDLDI16:
    return Fixed(AVMCostKind::Ldi16Lower);
  case AVM::ZEXT8_SHORT:
    return Fixed(AVMCostKind::ZExt8Upper);
  case AVM::ZEXT8:
    return Fixed(IsUpper(MI.getOperand(0).getReg()) ? AVMCostKind::ZExt8Upper
                                                   : AVMCostKind::ZExt8);
  case AVM::SEXT8:
    return Fixed(AVMCostKind::SExt8);
  case AVM::SWAP8:
    return Fixed(AVMCostKind::Swap8);
  case AVM::BSWAP16:
    return Fixed(AVMCostKind::BSwap16);
  case AVM::BOOL:
    return Fixed(AVMCostKind::Bool);
  case AVM::TESTAND8:
  case AVM::TESTAND16:
    return Fixed(AVMCostKind::TestAnd);
  case AVM::LDSP32:
    return Fixed(AVMCostKind::LdSp32);
  case AVM::STSP32:
    return Fixed(AVMCostKind::StSp32);
  case AVM::ADD3:
    return Fixed(AVMCostKind::Add3);
  case AVM::LEASP_INDEX:
    return Fixed(AVMCostKind::LeaSPIndex);
  case AVM::ENTER:
    return Fixed(AVMCostKind::Enter);
  case AVM::LEAVE:
    return Fixed(AVMCostKind::Leave);
  case AVM::PUSH16:
    return Fixed(AVMCostKind::Push16);
  case AVM::POP16:
    return Fixed(AVMCostKind::Pop16);
  case AVM::ADJSP:
    return Fixed(AVMCostKind::AdjSP);
  case AVM::GETSP:
    return Fixed(AVMCostKind::GetSP);
  case AVM::SETSP:
    return Fixed(AVMCostKind::SetSP);
  case AVM::FRAMEADDR_PSEUDO:
  case AVM::LEASP:
    return Fixed(AVMCostKind::LeaSP);
  case AVM::ADD:
    return Fixed(AVMCostKind::AddUpper);
  case AVM::ADD_RR:
    return Fixed(AVMCostKind::AddFull);
  case AVM::SUB:
    return Fixed(AVMCostKind::SubUpper);
  case AVM::SUB_RR:
    return Fixed(AVMCostKind::SubFull);
  case AVM::ADDIS8:
    return Fixed(AVMCostKind::AddIS8Upper);
  case AVM::COLDADDIS8:
    return Fixed(AVMCostKind::AddIS8Lower);
  case AVM::INC16:
    return Fixed(AVMCostKind::Inc16);
  case AVM::DEC16:
    return Fixed(AVMCostKind::Dec16);
  case AVM::NEG16:
    return Fixed(AVMCostKind::Neg16);
  case AVM::ADD32:
    return Fixed(AVMCostKind::Add32);
  case AVM::SUB32:
    return Fixed(AVMCostKind::Sub32);
  case AVM::AND:
    return Fixed(AVMCostKind::AndUpper);
  case AVM::AND_RR:
    return Fixed(AVMCostKind::AndFull);
  case AVM::OR:
    return Fixed(AVMCostKind::OrUpper);
  case AVM::OR_RR:
    return Fixed(AVMCostKind::OrFull);
  case AVM::XOR:
    return Fixed(AVMCostKind::XorUpper);
  case AVM::XOR_RR:
    return Fixed(AVMCostKind::XorFull);
  case AVM::NOT16:
    return Fixed(AVMCostKind::Not16);
  case AVM::LSL16_1:
    return Fixed(AVMCostKind::Lsl16One);
  case AVM::LSR16_1:
    return Fixed(AVMCostKind::Lsr16One);
  case AVM::ASR16_1:
    return Fixed(AVMCostKind::Asr16One);
  case AVM::LSR16_1_PSEUDO:
    return Fixed(AVMCostKind::Lsr16One);
  case AVM::ASR16_1_PSEUDO:
    return Fixed(AVMCostKind::Asr16One);
  case AVM::LSR32_1:
    return Fixed(AVMCostKind::Lsr32One);
  case AVM::ASR32_1:
    return Fixed(AVMCostKind::Asr32One);
  case AVM::MUL8:
    return Fixed(AVMCostKind::Mul8);
  case AVM::MULU8W:
    return Fixed(AVMCostKind::MulU8W);
  case AVM::MULS8W:
    return Fixed(AVMCostKind::MulS8W);
  case AVM::MULSU8W:
    return Fixed(AVMCostKind::MulSU8W);
  case AVM::MUL16:
    return Fixed(AVMCostKind::Mul16);
  case AVM::FNEG:
    return Fixed(AVMCostKind::FNeg);
  case AVM::FABS:
    return Fixed(AVMCostKind::FAbs);
  case AVM::CMP:
    return Fixed(AVMCostKind::CmpUpper);
  case AVM::CMP_RR:
    return Fixed(AVMCostKind::CmpFull);
  case AVM::CMP32:
    return Fixed(AVMCostKind::Cmp32);
  case AVM::CMPIS8:
    return Fixed(AVMCostKind::CmpIS8Upper);
  case AVM::COLDCMPIS8:
    return Fixed(AVMCostKind::CmpIS8Lower);
  case AVM::TST8_SHORT:
    return Fixed(AVMCostKind::Tst8Upper);
  case AVM::TST8:
    return Fixed(IsUpper(MI.getOperand(0).getReg()) ? AVMCostKind::Tst8Upper
                                                   : AVMCostKind::Tst8);
  case AVM::TST16:
    return Fixed(AVMCostKind::Tst16);
  case AVM::CSET_EQ:
    return Fixed(AVMCostKind::CSetEq);
  case AVM::CSET_NE:
    return Fixed(AVMCostKind::CSetNe);
  case AVM::CSET_ULT:
    return Fixed(AVMCostKind::CSetUlt);
  case AVM::CSET_UGE:
    return Fixed(AVMCostKind::CSetUge);
  case AVM::CSET_SLT:
    return Fixed(AVMCostKind::CSetSlt);
  case AVM::CSET_SGE:
    return Fixed(AVMCostKind::CSetSge);
  case AVM::LD8U:
    return Fixed(AVMCostKind::Ld8UUpper);
  case AVM::ST8:
    return Fixed(AVMCostKind::St8Upper);
  case AVM::LD16:
    return Fixed(AVMCostKind::Ld16Upper);
  case AVM::ST16:
    return Fixed(AVMCostKind::St16Upper);
  case AVM::F3ST8:
    return Fixed(AVMCostKind::St8Dense);
  case AVM::F5LD8U:
    return Fixed(AVMCostKind::Ld8UDense);
  case AVM::F5LD16:
    return Fixed(AVMCostKind::Ld16Dense);
  case AVM::F5ST16:
    return Fixed(AVMCostKind::St16Dense);
  case AVM::F7LD8U_POST:
    return Fixed(AVMCostKind::Ld8UPostIncDense);
  case AVM::F7LD16_POST:
    return Fixed(AVMCostKind::Ld16PostIncDense);
  case AVM::F6ST8_POST:
    return Fixed(AVMCostKind::St8PostIncDense);
  case AVM::F7ST16_POST:
    return Fixed(AVMCostKind::St16PostIncDense);
  case AVM::DPLD8U:
    return Fixed(AVMCostKind::Ld8UDisplaced);
  case AVM::DPLD16:
    return Fixed(AVMCostKind::Ld16Displaced);
  case AVM::DPST8:
    return Fixed(AVMCostKind::St8Displaced);
  case AVM::DPST16:
    return Fixed(AVMCostKind::St16Displaced);
  case AVM::GPLD8U_POST:
    return Fixed(AVMCostKind::Ld8UPostIncGeneral);
  case AVM::GPLD16_POST:
    return Fixed(AVMCostKind::Ld16PostIncGeneral);
  case AVM::GPST8_POST:
    return Fixed(AVMCostKind::St8PostIncGeneral);
  case AVM::GPST16_POST:
    return Fixed(AVMCostKind::St16PostIncGeneral);
  case AVM::LDSP8U_COMPACT:
    return Fixed(AVMCostKind::LdSp8UShort);
  case AVM::STSP8_COMPACT:
    return Fixed(AVMCostKind::StSp8Short);
  case AVM::LDSP16_SHORT:
    return Fixed(AVMCostKind::LdSp16Tiny);
  case AVM::LDSP16_COMPACT:
    return Fixed(isShortStackWord(MI, 0) ? AVMCostKind::LdSp16Tiny
                                         : AVMCostKind::LdSp16Short);
  case AVM::STSP16_SHORT:
    return Fixed(AVMCostKind::StSp16Tiny);
  case AVM::STSP16_COMPACT:
    return Fixed(isShortStackWord(MI, 1) ? AVMCostKind::StSp16Tiny
                                         : AVMCostKind::StSp16Short);
  case AVM::LDSP8U:
    return Fixed(AVMCostKind::LdSp8UCold);
  case AVM::LDSP8S:
    return Fixed(AVMCostKind::LdSp8SCold);
  case AVM::STSP8:
    return Fixed(AVMCostKind::StSp8Cold);
  case AVM::LDSP16:
    return Fixed(isShortStackWord(MI, 0) ? AVMCostKind::LdSp16Tiny
                                         : AVMCostKind::LdSp16Cold);
  case AVM::STSP16:
    return Fixed(isShortStackWord(MI, 1) ? AVMCostKind::StSp16Tiny
                                         : AVMCostKind::StSp16Cold);
  case AVM::ABS_LOAD8U_PSEUDO:
    if (MI.getOperand(1).isImm())
      return Fixed(AVMCostKind::Ldm8UPaged);
    [[fallthrough]];
  case AVM::LDM8U:
    return Fixed(AVMCostKind::Ldm8U);
  case AVM::LDM8U_PAGED:
    return Fixed(AVMCostKind::Ldm8UPaged);
  case AVM::ABS_STORE8_PSEUDO:
    if (MI.getOperand(0).isImm())
      return Fixed(AVMCostKind::Stm8Paged);
    [[fallthrough]];
  case AVM::STM8:
    return Fixed(AVMCostKind::Stm8);
  case AVM::STM8_PAGED:
    return Fixed(AVMCostKind::Stm8Paged);
  case AVM::ABS_LOAD16_PSEUDO:
    if (MI.getOperand(1).isImm())
      return Fixed(AVMCostKind::Ldm16Paged);
    [[fallthrough]];
  case AVM::LDM16:
    return Fixed(AVMCostKind::Ldm16);
  case AVM::LDM16_PAGED:
    return Fixed(AVMCostKind::Ldm16Paged);
  case AVM::ABS_STORE16_PSEUDO:
    if (MI.getOperand(0).isImm())
      return Fixed(AVMCostKind::Stm16Paged);
    [[fallthrough]];
  case AVM::STM16:
    return Fixed(AVMCostKind::Stm16);
  case AVM::STM16_PAGED:
    return Fixed(AVMCostKind::Stm16Paged);
  case AVM::LD32:
    return Fixed(AVMCostKind::Ld32);
  case AVM::ST32:
    return Fixed(AVMCostKind::St32);
  case AVM::LDP8U:
    return Fixed(AVMCostKind::Ldp8U);
  case AVM::LDP8S:
    return Fixed(AVMCostKind::Ldp8S);
  case AVM::LDP16:
    return Fixed(AVMCostKind::Ldp16);
  case AVM::LDP24:
    return Fixed(AVMCostKind::Ldp24);
  case AVM::LDP32:
    return Fixed(AVMCostKind::Ldp32);
  case AVM::LDP8U_POST:
    return Fixed(AVMCostKind::Ldp8UPostInc);
  case AVM::LDP16_POST:
    return Fixed(AVMCostKind::Ldp16PostInc);
  case AVM::LDP24_POST:
    return Fixed(AVMCostKind::Ldp24PostInc);
  case AVM::LDP32_POST:
    return Fixed(AVMCostKind::Ldp32PostInc);
  case AVM::JMP8:
    return Fixed(AVMCostKind::Jmp8);
  case AVM::CALL8:
    return Fixed(AVMCostKind::Call8);
  case AVM::JMP16:
    return Fixed(AVMCostKind::Jmp16);
  case AVM::CALL16:
    return Fixed(AVMCostKind::Call16);
  case AVM::JMPF:
    return Fixed(AVMCostKind::JmpFar);
  case AVM::CALLF:
    return Fixed(AVMCostKind::CallFar);
  case AVM::JMPP:
    return Fixed(AVMCostKind::JmpPtr);
  case AVM::CALLP:
    return Fixed(AVMCostKind::CallPtr);
  case AVM::RET:
    return Fixed(AVMCostKind::Ret);
  case AVM::UDIV16:
    return Typical(AVMCostKind::UDiv16);
  case AVM::UREM16:
    return Typical(AVMCostKind::URem16);
  case AVM::SDIV16:
    return Typical(AVMCostKind::SDiv16);
  case AVM::SREM16:
    return Typical(AVMCostKind::SRem16);
  case AVM::UDIV16_PSEUDO:
    return Typical(AVMCostKind::UDiv16);
  case AVM::UREM16_PSEUDO:
    return Typical(AVMCostKind::URem16);
  case AVM::SDIV16_PSEUDO:
    return Typical(AVMCostKind::SDiv16);
  case AVM::SREM16_PSEUDO:
    return Typical(AVMCostKind::SRem16);
  case AVM::SHL16V:
  case AVM::LSR16V:
  case AVM::ASR16V:
  case AVM::SHL16V_PSEUDO:
  case AVM::LSR16V_PSEUDO:
  case AVM::ASR16V_PSEUDO:
    return 60;
  case AVM::LSL16I:
  case AVM::LSL16I_PSEUDO:
    return AVM::getShiftCycles(AVMCostKind::Lsl16I, MI.getOperand(2).getImm());
  case AVM::LSR16I:
  case AVM::LSR16I_PSEUDO:
    return AVM::getShiftCycles(AVMCostKind::Lsr16I, MI.getOperand(2).getImm());
  case AVM::ASR16I:
  case AVM::ASR16I_PSEUDO:
    return AVM::getShiftCycles(AVMCostKind::Asr16I, MI.getOperand(2).getImm());
  case AVM::FADD:
    return Typical(AVMCostKind::FAdd);
  case AVM::FSUB:
    return Typical(AVMCostKind::FSub);
  case AVM::FMUL:
    return Typical(AVMCostKind::FMul);
  case AVM::FDIV:
    return Typical(AVMCostKind::FDiv);
  case AVM::S16TOF:
    return Typical(AVMCostKind::S16ToF);
  case AVM::U16TOF:
    return Typical(AVMCostKind::U16ToF);
  case AVM::FTOS16:
    return Typical(AVMCostKind::FToS16);
  case AVM::FTOU16:
    return Typical(AVMCostKind::FToU16);
  case AVM::S32TOF:
    return Typical(AVMCostKind::S32ToF);
  case AVM::U32TOF:
    return Typical(AVMCostKind::U32ToF);
  case AVM::FTOS32:
    return Typical(AVMCostKind::FToS32);
  case AVM::FTOU32:
    return Typical(AVMCostKind::FToU32);
  case AVM::FCMP:
    return Typical(AVMCostKind::FCmp);
  case AVM::CMOV_EQ:
    return NotTaken(AVMCostKind::CmovEq);
  case AVM::CMOV_NE:
    return NotTaken(AVMCostKind::CmovNe);
  case AVM::CMOV_ULT:
    return NotTaken(AVMCostKind::CmovUlt);
  case AVM::CMOV_UGE:
    return NotTaken(AVMCostKind::CmovUge);
  case AVM::CMOV_SLT:
    return NotTaken(AVMCostKind::CmovSlt);
  case AVM::CMOV_SGE:
    return NotTaken(AVMCostKind::CmovSge);
  case AVM::BREQ8:
    return NotTaken(AVMCostKind::BrEq8);
  case AVM::BRNE8:
    return NotTaken(AVMCostKind::BrNe8);
  case AVM::BRULT8:
    return NotTaken(AVMCostKind::BrUlt8);
  case AVM::BRUGE8:
    return NotTaken(AVMCostKind::BrUge8);
  case AVM::BRSLT8:
    return NotTaken(AVMCostKind::BrSlt8);
  case AVM::BRSGE8:
    return NotTaken(AVMCostKind::BrSge8);
  case AVM::BREQ16:
    return NotTaken(AVMCostKind::BrEq16);
  case AVM::BRNE16:
    return NotTaken(AVMCostKind::BrNe16);
  case AVM::BRULT16:
    return NotTaken(AVMCostKind::BrUlt16);
  case AVM::BRUGE16:
    return NotTaken(AVMCostKind::BrUge16);
  case AVM::BRSLT16:
    return NotTaken(AVMCostKind::BrSlt16);
  case AVM::BRSGE16:
    return NotTaken(AVMCostKind::BrSge16);
  case AVM::SYS:
    if (!MI.getOperand(0).isImm())
      break;
    switch (MI.getOperand(0).getImm()) {
    case 0:
      return Fixed(AVMCostKind::SysDebugPutc);
    case 1:
      return Fixed(AVMCostKind::SysDebugBreak);
    case 2:
      return Fixed(AVMCostKind::SysMillis);
    case 3:
      return Fixed(AVMCostKind::SysMillis32);
    case 4:
      return Typical(AVMCostKind::SysSinf);
    case 5:
      return Typical(AVMCostKind::SysCosf);
    case 6:
      return Typical(AVMCostKind::SysAtan2f);
    case 7:
      return Typical(AVMCostKind::SysTanf);
    case 8:
      return Typical(AVMCostKind::SysExpf);
    case 9:
      return Typical(AVMCostKind::SysLogf);
    case 10:
      return Typical(AVMCostKind::SysLog2f);
    case 11:
      return Typical(AVMCostKind::SysLog10f);
    case 12:
      return Typical(AVMCostKind::SysPowf);
    case 13:
      return Typical(AVMCostKind::SysHypotf);
    case 14:
      return Typical(AVMCostKind::SysFmodf);
    }
    break;
  default:
    break;
  }

  // Shift latency is count-dependent and will be wired up with shift lowering.
  return AVMGenInstrInfo::getInstrLatency(ItinData, MI, PredCost);
}
