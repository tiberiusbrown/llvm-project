//===- AVMFrameLowering.cpp - AVM frame lowering --------------------------===//

#include "AVMFrameLowering.h"
#include "AVM.h"
#include "AVMCostModel.h"
#include "AVMInstrInfo.h"
#include "AVMSubtarget.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallBitVector.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/CodeGen/MachineBlockFrequencyInfo.h"
#include "llvm/CodeGen/MachineBranchProbabilityInfo.h"
#include "llvm/CodeGen/MachineCycleAnalysis.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineModuleInfo.h"
#include "llvm/CodeGen/RegisterScavenging.h"
#include "llvm/IR/DiagnosticInfo.h"
#include "llvm/IR/Function.h"
#include "llvm/MC/MCDwarf.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Target/TargetMachine.h"

#include <algorithm>
#include <array>

using namespace llvm;

AVMFrameLowering::AVMFrameLowering()
    : TargetFrameLowering(StackGrowsDown, Align(1), 0, Align(1)) {}

namespace {

// The CFA is the caller's SP before CALL saved the return PC.
int64_t getCFAOffset(uint64_t FrameBytes) {
  return static_cast<int64_t>(FrameBytes + AVM::ReturnAddressSize);
}

void emitCFI(MachineBasicBlock &MBB, MachineBasicBlock::iterator At,
             const DebugLoc &DL, const AVMInstrInfo &TII,
             const MCCFIInstruction &Instruction, MachineInstr::MIFlag Flag) {
  unsigned Index = MBB.getParent()->addFrameInst(Instruction);
  BuildMI(MBB, At, DL, TII.get(TargetOpcode::CFI_INSTRUCTION))
      .addCFIIndex(Index)
      .setMIFlag(Flag);
}

void emitSPAdjustment(MachineBasicBlock &MBB, MachineBasicBlock::iterator MI,
                      const DebugLoc &DL, const AVMInstrInfo &TII,
                      int64_t Amount, MachineInstr::MIFlag Flag,
                      int64_t *CFAOffset = nullptr) {
  while (Amount) {
    int64_t Chunk = std::clamp<int64_t>(Amount, -128, 127);
    BuildMI(MBB, MI, DL, TII.get(AVM::ADJSP)).addImm(Chunk).setMIFlag(Flag);
    if (CFAOffset) {
      *CFAOffset -= Chunk;
      emitCFI(MBB, MI, DL, TII,
              MCCFIInstruction::cfiDefCfaOffset(nullptr, *CFAOffset), Flag);
    }
    Amount -= Chunk;
  }
}

uint64_t getCalleeSavedSize(const MachineFrameInfo &MFI) {
  return MFI.getCalleeSavedInfo().size() * 2;
}

constexpr MCPhysReg CompactFrameRegisters[] = {AVM::R0, AVM::R1, AVM::R2,
                                               AVM::R3};

bool canUseCompactFrame(const MachineFrameInfo &MFI, uint64_t FixedSize) {
  // ENTER takes 66 cycles against 76 for four pushes alone. LEAVE takes 160
  // cycles against 182 for four pops and RET, even without an adjustment.
  return isUInt<8>(FixedSize) &&
         llvm::equal(MFI.getCalleeSavedInfo(), CompactFrameRegisters,
                     [](const CalleeSavedInfo &Saved, MCPhysReg Reg) {
                       return Saved.getReg() == Reg && !Saved.isSpilledToReg();
                     });
}

template <typename Registers>
MachineBasicBlock::iterator
skipFrameRegisters(MachineBasicBlock::iterator MI,
                   MachineBasicBlock::iterator End, unsigned Opcode,
                   MachineInstr::MIFlag Flag, const Registers &Regs) {
  for (MCPhysReg Reg : Regs) {
    if (MI == End || MI->getOpcode() != Opcode || !MI->getFlag(Flag) ||
        MI->isBundled() || MI->getOperand(0).getReg() != Reg)
      return End;
    ++MI;
  }
  return MI;
}

void emitCalleeSavedCFI(MachineBasicBlock &MBB, MachineBasicBlock::iterator MI,
                        const AVMInstrInfo &TII, const MCRegisterInfo &MRI,
                        MachineInstr::MIFlag Flag) {
  // The prologue saves the callee-saved registers in reverse order, so the
  // k-th save leaves its slot at CFA - (3 + 2k).
  int64_t PushedOffset = AVM::ReturnAddressSize;
  for (const CalleeSavedInfo &Info :
       llvm::reverse(MBB.getParent()->getFrameInfo().getCalleeSavedInfo())) {
    PushedOffset += 2;
    emitCFI(
        MBB, MI, DebugLoc(), TII,
        MCCFIInstruction::createOffset(
            nullptr, MRI.getDwarfRegNum(Info.getReg(), true), -PushedOffset),
        Flag);
  }
}

struct StackSlotSavings {
  std::array<double, 16> Compact{};
  std::array<double, 3> Short{};
};

struct StackLayoutSavings {
  double Total = 0;
  double Short = 0;
};

void promoteShortStackSlots(const MachineFrameInfo &MFI,
                            ArrayRef<StackSlotSavings> Savings,
                            SmallVectorImpl<int> &Objects) {
  auto Score = [&](ArrayRef<int> Order) {
    StackLayoutSavings Result;
    unsigned Offset = 0;
    for (int FI : llvm::reverse(Order)) {
      const auto &Slot = Savings[FI];
      if (Offset >= Slot.Compact.size())
        break;
      Result.Total += Slot.Compact[Offset];
      if (Offset < Slot.Short.size())
        Result.Short += Slot.Short[Offset];
      Offset += MFI.getObjectSize(FI);
    }
    Result.Total += Result.Short;
    return Result;
  };

  // Try at most two promotions for the two short word offsets. A promotion
  // leaves the intervening objects in order and must pay for any displacement
  // of their compact accesses. Keep the original layout on ties.
  StackLayoutSavings Current = Score(Objects);
  for (unsigned Attempt = 0; Attempt < 2; ++Attempt) {
    SmallVector<int, 8> Trial(Objects.begin(), Objects.end());
    StackLayoutSavings Best = Current;
    unsigned From = 0;
    unsigned To = 0;
    for (const auto &[I, FI] : enumerate(Objects)) {
      const auto &Short = Savings[FI].Short;
      if (llvm::none_of(Short, [](double Saving) { return Saving > 0; }))
        continue;
      unsigned Offset = 0;
      for (unsigned J = Objects.size() - 1; J > I && Offset < Short.size();
           --J) {
        if (Short[Offset] > 0) {
          auto First = Trial.begin() + I;
          auto End = Trial.begin() + J + 1;
          std::rotate(First, First + 1, End);
          StackLayoutSavings Candidate = Score(Trial);
          std::rotate(First, End - 1, End);
          if (Candidate.Short > Current.Short && Candidate.Total > Best.Total) {
            Best = Candidate;
            From = I;
            To = J;
          }
        }
        Offset += MFI.getObjectSize(Objects[J]);
      }
    }
    if (From == To)
      break;
    std::rotate(Objects.begin() + From, Objects.begin() + From + 1,
                Objects.begin() + To + 1);
    Current = Best;
  }
}
} // namespace

bool AVMFrameLowering::changesFrameState(const MachineFunction &MF) const {
  return hasFP(MF) || MF.getFrameInfo().getStackSize() != 0;
}

void AVMFrameLowering::emitBodyFrameState(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator MI) const {
  MachineFunction &MF = *MBB.getParent();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const AVMInstrInfo &TII = *MF.getSubtarget<AVMSubtarget>().getInstrInfo();
  const MCRegisterInfo *MRI = MF.getContext().getRegisterInfo();
  int64_t CFAOffset = getCFAOffset(MFI.getStackSize());
  if (hasFP(MF))
    emitCFI(MBB, MI, DebugLoc(), TII,
            MCCFIInstruction::cfiDefCfa(
                nullptr, MRI->getDwarfRegNum(AVM::R3, true), CFAOffset),
            MachineInstr::NoFlags);
  else
    emitCFI(MBB, MI, DebugLoc(), TII,
            MCCFIInstruction::cfiDefCfaOffset(nullptr, CFAOffset),
            MachineInstr::NoFlags);
  emitCalleeSavedCFI(MBB, MI, TII, *MRI, MachineInstr::NoFlags);
}

void AVMFrameLowering::emitReturnFrameState(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator MI) const {
  MachineFunction &MF = *MBB.getParent();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const AVMInstrInfo &TII = *MF.getSubtarget<AVMSubtarget>().getInstrInfo();
  const MCRegisterInfo *MRI = MF.getContext().getRegisterInfo();
  emitCFI(MBB, MI, DebugLoc(), TII,
          MCCFIInstruction::cfiDefCfa(nullptr,
                                      MRI->getDwarfRegNum(AVM::SP, true),
                                      AVM::ReturnAddressSize),
          MachineInstr::NoFlags);
  for (const CalleeSavedInfo &Info : MFI.getCalleeSavedInfo())
    emitCFI(MBB, MI, DebugLoc(), TII,
            MCCFIInstruction::createRestore(
                nullptr, MRI->getDwarfRegNum(Info.getReg(), true)),
            MachineInstr::NoFlags);
}

bool AVMFrameLowering::hasFPImpl(const MachineFunction &MF) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  return MF.disableFramePointerElim() || MFI.isFrameAddressTaken() ||
         MFI.hasVarSizedObjects();
}

void AVMFrameLowering::emitPrologue(MachineFunction &MF,
                                    MachineBasicBlock &MBB) const {
  assert(&MF.front() == &MBB && "AVM shrink wrapping is not implemented");
  MachineFrameInfo &MFI = MF.getFrameInfo();
  uint64_t StackSize = MFI.getStackSize();
  // This local check does not include callers, call arguments or return
  // records. LLD checks concrete whole-program paths after code generation.
  if (StackSize > AVM::StackLimit) {
    MF.getFunction().getContext().diagnose(
        DiagnosticInfoResourceLimit(MF.getFunction(), "AVM stack frame size",
                                    StackSize, AVM::StackLimit, DS_Error));
  }
  const AVMInstrInfo &TII = *MF.getSubtarget<AVMSubtarget>().getInstrInfo();
  const MCRegisterInfo *MRI = MF.getContext().getRegisterInfo();

  MachineBasicBlock::iterator MI = MBB.begin();
  uint64_t CalleeSavedSize = getCalleeSavedSize(MFI);
  assert(StackSize >= CalleeSavedSize && "invalid AVM callee-save frame size");
  uint64_t FixedSize = StackSize - CalleeSavedSize;
  if (!hasFP(MF) && canUseCompactFrame(MFI, FixedSize)) {
    auto Body =
        skipFrameRegisters(MI, MBB.end(), AVM::PUSH16, MachineInstr::FrameSetup,
                           llvm::reverse(CompactFrameRegisters));
    if (Body != MBB.end() && !Body->getFlag(MachineInstr::FrameSetup)) {
      MBB.erase(MI, Body);
      BuildMI(MBB, Body, Body->getDebugLoc(), TII.get(AVM::ENTER))
          .addImm(FixedSize)
          .setMIFlag(MachineInstr::FrameSetup);
      // The first boundary after ENTER has the complete body frame.
      emitCFI(
          MBB, Body, DebugLoc(), TII,
          MCCFIInstruction::cfiDefCfaOffset(nullptr, getCFAOffset(StackSize)),
          MachineInstr::FrameSetup);
      emitCalleeSavedCFI(MBB, Body, TII, *MRI, MachineInstr::FrameSetup);
      return;
    }
  }
  int64_t CFAOffset = AVM::ReturnAddressSize;
  while (MI != MBB.end() && MI->getOpcode() == AVM::PUSH16 &&
         MI->getFlag(MachineInstr::FrameSetup)) {
    Register Saved = MI->getOperand(0).getReg();
    ++MI;
    CFAOffset += 2;
    emitCFI(MBB, MI, DebugLoc(), TII,
            MCCFIInstruction::cfiDefCfaOffset(nullptr, CFAOffset),
            MachineInstr::FrameSetup);
    emitCFI(MBB, MI, DebugLoc(), TII,
            MCCFIInstruction::createOffset(
                nullptr, MRI->getDwarfRegNum(Saved, true), -CFAOffset),
            MachineInstr::FrameSetup);
  }
  DebugLoc DL = MI == MBB.end() ? DebugLoc() : MI->getDebugLoc();

  emitSPAdjustment(MBB, MI, DL, TII, -static_cast<int64_t>(FixedSize),
                   MachineInstr::FrameSetup, &CFAOffset);

  if (hasFP(MF)) {
    BuildMI(MBB, MI, DL, TII.get(AVM::GETSP), AVM::R3)
        .setMIFlag(MachineInstr::FrameSetup);
    emitCFI(MBB, MI, DL, TII,
            MCCFIInstruction::createDefCfaRegister(
                nullptr, MRI->getDwarfRegNum(AVM::R3, true)),
            MachineInstr::FrameSetup);
    for (MachineBasicBlock &Block : llvm::drop_begin(MF))
      Block.addLiveIn(AVM::R3);
  }
}

void AVMFrameLowering::emitEpilogue(MachineFunction &MF,
                                    MachineBasicBlock &MBB) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  const AVMInstrInfo &TII = *MF.getSubtarget<AVMSubtarget>().getInstrInfo();
  const MCRegisterInfo *MRI = MF.getContext().getRegisterInfo();
  auto Ret = MBB.getFirstTerminator();
  auto MI = Ret;
  while (MI != MBB.begin()) {
    MachineBasicBlock::iterator Prev = std::prev(MI);
    if (Prev->getOpcode() != AVM::POP16 ||
        !Prev->getFlag(MachineInstr::FrameDestroy))
      break;
    MI = Prev;
  }
  DebugLoc DL = MI == MBB.end() ? DebugLoc() : MI->getDebugLoc();
  auto FirstPop = MI;

  uint64_t CalleeSavedSize = getCalleeSavedSize(MFI);
  assert(MFI.getStackSize() >= CalleeSavedSize &&
         "invalid AVM callee-save frame size");
  uint64_t FixedSize = MFI.getStackSize() - CalleeSavedSize;
  if (!hasFP(MF) && MBB.succ_empty() && !MBB.hasAddressTaken() &&
      !MBB.isEHPad() && Ret != MBB.end() &&
      Ret->getOpcode() == AVM::RET_PSEUDO && !Ret->isBundled() &&
      canUseCompactFrame(MFI, FixedSize) &&
      skipFrameRegisters(FirstPop, MBB.end(), AVM::POP16,
                         MachineInstr::FrameDestroy,
                         CompactFrameRegisters) == Ret &&
      llvm::none_of(CompactFrameRegisters, [&](MCPhysReg Reg) {
        return Ret->readsRegister(Reg, &TII.getRegisterInfo());
      })) {
    MBB.erase(FirstPop, Ret);
    auto Leave = BuildMI(MBB, Ret, Ret->getDebugLoc(), TII.get(AVM::LEAVE))
                     .addImm(FixedSize)
                     .setMIFlags(Ret->getFlags())
                     .setMIFlag(MachineInstr::FrameDestroy);
    for (const MachineOperand &MO : Ret->implicit_operands())
      if (!MO.isReg() || MO.getReg() != AVM::SP)
        Leave.add(MO);
    // The caller resumes immediately. There is no boundary in this function
    // at which the registers are restored but the return record is still live.
    MBB.erase(Ret);
    return;
  }

  if (hasFP(MF))
    BuildMI(MBB, MI, DL, TII.get(AVM::SETSP))
        .addReg(AVM::R3)
        .setMIFlag(MachineInstr::FrameDestroy);

  int64_t CFAOffset = getCFAOffset(MFI.getStackSize());
  emitSPAdjustment(MBB, MI, DL, TII, static_cast<int64_t>(FixedSize),
                   MachineInstr::FrameDestroy,
                   hasFP(MF) ? nullptr : &CFAOffset);
  if (hasFP(MF)) {
    CFAOffset = getCFAOffset(CalleeSavedSize);
    emitCFI(MBB, MI, DL, TII,
            MCCFIInstruction::cfiDefCfa(
                nullptr, MRI->getDwarfRegNum(AVM::SP, true), CFAOffset),
            MachineInstr::FrameDestroy);
  }
  for (auto Pop = FirstPop; Pop != MBB.end() &&
                            Pop->getOpcode() == AVM::POP16 &&
                            Pop->getFlag(MachineInstr::FrameDestroy);) {
    Register Restored = Pop->getOperand(0).getReg();
    ++Pop;
    CFAOffset -= 2;
    emitCFI(MBB, Pop, DL, TII,
            MCCFIInstruction::cfiDefCfaOffset(nullptr, CFAOffset),
            MachineInstr::FrameDestroy);
    emitCFI(MBB, Pop, DL, TII,
            MCCFIInstruction::createRestore(
                nullptr, MRI->getDwarfRegNum(Restored, true)),
            MachineInstr::FrameDestroy);
  }
}

bool AVMFrameLowering::spillCalleeSavedRegisters(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator MI,
    ArrayRef<CalleeSavedInfo> CSI, const TargetRegisterInfo *) const {
  if (CSI.empty())
    return false;
  const AVMInstrInfo &TII =
      *MBB.getParent()->getSubtarget<AVMSubtarget>().getInstrInfo();
  DebugLoc DL = MI == MBB.end() ? DebugLoc() : MI->getDebugLoc();
  for (const CalleeSavedInfo &Info : llvm::reverse(CSI)) {
    MBB.addLiveIn(Info.getReg());
    BuildMI(MBB, MI, DL, TII.get(AVM::PUSH16))
        .addReg(Info.getReg(), RegState::Kill)
        .setMIFlag(MachineInstr::FrameSetup);
  }
  return true;
}

bool AVMFrameLowering::restoreCalleeSavedRegisters(
    MachineBasicBlock &MBB, MachineBasicBlock::iterator MI,
    MutableArrayRef<CalleeSavedInfo> CSI, const TargetRegisterInfo *) const {
  if (CSI.empty())
    return false;
  const AVMInstrInfo &TII =
      *MBB.getParent()->getSubtarget<AVMSubtarget>().getInstrInfo();
  DebugLoc DL = MI == MBB.end() ? DebugLoc() : MI->getDebugLoc();
  for (const CalleeSavedInfo &Info : CSI)
    BuildMI(MBB, MI, DL, TII.get(AVM::POP16), Info.getReg())
        .setMIFlag(MachineInstr::FrameDestroy);
  return true;
}

void AVMFrameLowering::determineCalleeSaves(MachineFunction &MF,
                                            BitVector &SavedRegs,
                                            RegScavenger *RS) const {
  TargetFrameLowering::determineCalleeSaves(MF, SavedRegs, RS);
  // Saving the caller's frame pointer is only for restoring it on return. A
  // function with no registers to preserve never returns to its caller.
  if (hasFP(MF) && getMustPreserveRegisters(MF))
    SavedRegs.set(AVM::R3);
}

MachineBasicBlock::iterator AVMFrameLowering::eliminateCallFramePseudoInstr(
    MachineFunction &MF, MachineBasicBlock &MBB,
    MachineBasicBlock::iterator MI) const {
  const AVMInstrInfo &TII = *MF.getSubtarget<AVMSubtarget>().getInstrInfo();
  int64_t Amount = TII.getFrameSize(*MI);
  if (MI->getOpcode() == TII.getCallFrameSetupOpcode())
    Amount = -Amount;
  else {
    assert(MI->getOpcode() == TII.getCallFrameDestroyOpcode() &&
           "invalid AVM call-frame pseudo");
  }
  int64_t CFAOffset = getCFAOffset(MF.getFrameInfo().getStackSize());
  if (Amount > 0)
    CFAOffset += Amount;
  // Without a frame pointer, the CFI row after this adjustment describes the
  // stack in this block. Tail merging must not share the adjustment: a
  // predecessor would then enter the shared block with arguments allocated.
  // Frame-pointer CFA rows do not depend on SP, so those stay mergeable.
  MachineInstr::MIFlag Flag =
      hasFP(MF) ? MachineInstr::NoFlags : MachineInstr::NoMerge;
  emitSPAdjustment(MBB, MI, MI->getDebugLoc(), TII, Amount, Flag,
                   hasFP(MF) ? nullptr : &CFAOffset);
  return MBB.erase(MI);
}

void AVMFrameLowering::processFunctionBeforeFrameFinalized(
    MachineFunction &MF, RegScavenger *RS) const {
  assert(RS && "AVM requires register scavenging");
  MachineFrameInfo &MFI = MF.getFrameInfo();
  if (hasFP(MF) || MFI.estimateStackSize(MF) > AVM::StackLimit - 1)
    RS->addScavengingFrameIndex(MFI.CreateSpillStackObject(2, Align(1)));
}

void AVMFrameLowering::orderFrameObjects(
    const MachineFunction &MF, SmallVectorImpl<int> &ObjectsToAllocate) const {
  if (hasFP(MF) || ObjectsToAllocate.size() < 2)
    return;

  const MachineFrameInfo &MFI = MF.getFrameInfo();
  uint64_t LocalSize = 0;
  for (int FI : ObjectsToAllocate)
    LocalSize += MFI.getObjectSize(FI);
  // Byte-aligned AVM frames have no padding or reserved call area below
  // these objects. The emergency scavenging slot is only needed for a
  // frame that requires a frame pointer or exceeds 255 bytes.
  bool CanPromote = MFI.getMaxAlign() == Align(1) &&
                    MFI.estimateStackSize(MF) < AVM::StackLimit;
  if (LocalSize <= 16 && !CanPromote)
    return;

  const auto &TII = *MF.getSubtarget<AVMSubtarget>().getInstrInfo();
  const auto &TRI = TII.getRegisterInfo();
  const bool ForSize = MF.getFunction().hasOptSize();
  using Cost = AVM::AVMCostKind;
  auto CompactSaving = [&](Cost Before, Cost After) -> int {
    return ForSize ? 1
                   : int(AVM::getFixedCycles(Before)) -
                         int(AVM::getFixedCycles(After));
  };
  const int LoadByte = CompactSaving(Cost::LdSp8UCold, Cost::LdSp8UShort);
  const int StoreByte = CompactSaving(Cost::StSp8Cold, Cost::StSp8Short);
  const int LoadWord = CompactSaving(Cost::LdSp16Cold, Cost::LdSp16Short);
  const int StoreWord = CompactSaving(Cost::StSp16Cold, Cost::StSp16Short);
  const int ShortLoad = CompactSaving(Cost::LdSp16Short, Cost::LdSp16Tiny);
  const int ShortStore = CompactSaving(Cost::StSp16Short, Cost::StSp16Tiny);
  const int SignedLoad = ForSize
                             ? -1
                             : int(AVM::getFixedCycles(Cost::LdSp8SCold)) -
                                   int(AVM::getFixedCycles(Cost::LdSp8UShort)) -
                                   int(AVM::getFixedCycles(Cost::SExt8));
  MachineBranchProbabilityInfo MBPI;
  MachineCycleInfo MCI;
  MCI.compute(const_cast<MachineFunction &>(MF));
  MachineBlockFrequencyInfo MBFI(MF, MBPI, MCI);
  SmallVector<double, 16> Uses(MFI.getObjectIndexEnd(), 0);
  SmallBitVector Ordered(MFI.getObjectIndexEnd());
  for (int FI : ObjectsToAllocate)
    Ordered.set(FI);
  SmallVector<StackSlotSavings, 8> Savings(CanPromote ? Ordered.size() : 0);
  auto CanOrder = [&](int FI) { return FI >= 0 && Ordered.test(FI); };

  enum class Access { Byte, SignedByte, Word, Pointer, Pair };
  for (const MachineBasicBlock &MBB : MF) {
    // For size, each static access contributes once. For speed, compact stack
    // encodings are most valuable on the frequently executed paths.
    double Frequency =
        ForSize ? 1.0 : MBFI.getBlockFreqRelativeToEntryBlock(&MBB);
    // Match PEI's backward scan when an access is inside an outgoing call
    // frame. The SP adjustment can move an access out of the short range.
    int64_t SPAdjust =
        MBB.succ_empty()
            ? 0
            : alignSPAdjust((*MBB.succ_begin())->getCallFrameSize());
    for (const MachineInstr &MI : llvm::reverse(MBB)) {
      if (TII.isFrameInstr(MI)) {
        SPAdjust -= TII.getSPAdjust(MI);
        continue;
      }
      auto CheckReach = [&](int FI, int64_t Displacement, unsigned Extra) {
        // Every reordered reference must still fit its unsigned displacement.
        // The farthest the object's base can move is behind all other objects.
        int64_t Offset = Displacement + SPAdjust;
        CanPromote &=
            isUInt<8>(Offset) &&
            isUInt<8>(Offset + Extra + LocalSize - MFI.getObjectSize(FI));
      };
      Access Kind;
      switch (MI.getOpcode()) {
      case AVM::STACK_LOAD8U_PSEUDO:
      case AVM::STACK_STORE8_PSEUDO:
        Kind = Access::Byte;
        break;
      case AVM::STACK_LOAD8S_PSEUDO:
        Kind = Access::SignedByte;
        break;
      case AVM::STACK_LOAD16_PSEUDO:
      case AVM::STACK_STORE16_PSEUDO:
        Kind = Access::Word;
        break;
      case AVM::STACK_LOAD24_PSEUDO:
      case AVM::STACK_STORE24_PSEUDO:
        Kind = Access::Pointer;
        break;
      case AVM::STACK_LOAD32_PSEUDO:
      case AVM::STACK_STORE32_PSEUDO:
        Kind = Access::Pair;
        break;
      case AVM::FRAMEADDR_PSEUDO:
        if (CanPromote && CanOrder(MI.getOperand(1).getIndex()))
          CheckReach(MI.getOperand(1).getIndex(), MI.getOperand(2).getImm(), 0);
        continue;
      default:
        if (CanPromote && !MI.isDebugInstr() &&
            any_of(MI.operands(), [&](const MachineOperand &MO) {
              return MO.isFI() && CanOrder(MO.getIndex());
            }))
          CanPromote = false;
        continue;
      }
      bool IsLoad = MI.mayLoad();
      int FI = MI.getOperand(IsLoad ? 1 : 0).getIndex();
      if (!CanOrder(FI))
        continue;
      int64_t Displacement = MI.getOperand(IsLoad ? 2 : 1).getImm();
      Register Reg = MI.getOperand(IsLoad ? 0 : 2).getReg();
      bool IsPair = Kind == Access::Pointer || Kind == Access::Pair;
      if (CanPromote)
        CheckReach(FI, Displacement, IsPair ? 2 : 0);

      auto Record = [&](Register WordReg, int64_t Disp, Access Lane) {
        if (!AVM::UpperGPR16RegClass.contains(WordReg))
          return;
        if (Lane != Access::SignedByte && isUInt<4>(Displacement) &&
            isUInt<4>(Disp))
          Uses[FI] += Frequency;
        if (!CanPromote)
          return;
        unsigned Offset = static_cast<unsigned>(Disp + SPAdjust);
        const bool Word = Lane == Access::Word;
        int Compact = IsLoad ? LoadByte : StoreByte;
        if (Word)
          Compact = IsLoad ? LoadWord : StoreWord;
        else if (Lane == Access::SignedByte)
          Compact = SignedLoad;
        auto &Slot = Savings[FI];
        for (unsigned Base = 0; Base + Offset < Slot.Compact.size(); ++Base)
          Slot.Compact[Base] += Frequency * Compact;
        if (Word)
          for (unsigned Short : {0u, 2u})
            if (Offset <= Short)
              Slot.Short[Short - Offset] +=
                  Frequency * (IsLoad ? ShortLoad : ShortStore);
      };
      if (IsPair) {
        Record(TRI.getSubReg(Reg, AVM::sub_lo16), Displacement, Access::Word);
        Record(TRI.getSubReg(Reg, AVM::sub_hi16), Displacement + 2,
               Kind == Access::Pointer ? Access::Byte : Access::Word);
      } else {
        Record(Reg, Displacement, Kind);
      }
    }
  }

  // PEI allocates downward from the incoming SP, so the last objects end up
  // closest to the final SP. Favor accesses that can use the two-byte r4-r7
  // encodings when some objects extend past that range.
  // Fixed objects, callee saves, protected objects and scavenging slots are
  // excluded from this list by PEI; it also handles alignment and overlap.
  if (LocalSize > 16)
    llvm::stable_sort(ObjectsToAllocate, [&](int A, int B) {
      uint64_t SizeA = std::max<int64_t>(MFI.getObjectSize(A), 1);
      uint64_t SizeB = std::max<int64_t>(MFI.getObjectSize(B), 1);
      return Uses[A] * SizeB < Uses[B] * SizeA;
    });
  if (CanPromote)
    promoteShortStackSlots(MFI, Savings, ObjectsToAllocate);
}

bool AVMFrameLowering::needsFrameIndexResolution(
    const MachineFunction &MF) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  return MFI.hasStackObjects() || MFI.adjustsStack();
}
