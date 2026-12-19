//===- AVMFrameLowering.cpp - AVM frame lowering --------------------------===//

#include "AVMFrameLowering.h"
#include "AVM.h"
#include "AVMInstrInfo.h"
#include "AVMSubtarget.h"
#include "llvm/ADT/STLExtras.h"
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
#include "llvm/Target/TargetMachine.h"

#include <algorithm>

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
  // The prologue pushes the callee-saved registers in reverse order, so the
  // k-th push leaves its slot at CFA - (3 + 2k).
  int64_t PushedOffset = AVM::ReturnAddressSize;
  for (const CalleeSavedInfo &Info : llvm::reverse(MFI.getCalleeSavedInfo())) {
    PushedOffset += 2;
    emitCFI(
        MBB, MI, DebugLoc(), TII,
        MCCFIInstruction::createOffset(
            nullptr, MRI->getDwarfRegNum(Info.getReg(), true), -PushedOffset),
        MachineInstr::NoFlags);
  }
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

  uint64_t CalleeSavedSize = getCalleeSavedSize(MFI);
  assert(MFI.getStackSize() >= CalleeSavedSize &&
         "invalid AVM callee-save frame size");
  uint64_t FixedSize = MFI.getStackSize() - CalleeSavedSize;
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
  MachineBasicBlock::iterator MI = MBB.getFirstTerminator();
  while (MI != MBB.begin()) {
    MachineBasicBlock::iterator Prev = std::prev(MI);
    if (Prev->getOpcode() != AVM::POP16 ||
        !Prev->getFlag(MachineInstr::FrameDestroy))
      break;
    MI = Prev;
  }
  DebugLoc DL = MI == MBB.end() ? DebugLoc() : MI->getDebugLoc();
  auto FirstPop = MI;

  if (hasFP(MF))
    BuildMI(MBB, MI, DL, TII.get(AVM::SETSP))
        .addReg(AVM::R3)
        .setMIFlag(MachineInstr::FrameDestroy);

  uint64_t CalleeSavedSize = getCalleeSavedSize(MFI);
  assert(MFI.getStackSize() >= CalleeSavedSize &&
         "invalid AVM callee-save frame size");
  int64_t CFAOffset = getCFAOffset(MFI.getStackSize());
  emitSPAdjustment(MBB, MI, DL, TII,
                   static_cast<int64_t>(MFI.getStackSize() - CalleeSavedSize),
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
  if (LocalSize <= 16)
    return;

  const auto &TRI = *MF.getSubtarget<AVMSubtarget>().getRegisterInfo();
  MachineBranchProbabilityInfo MBPI;
  MachineCycleInfo MCI;
  MCI.compute(const_cast<MachineFunction &>(MF));
  MachineBlockFrequencyInfo MBFI(MF, MBPI, MCI);
  SmallVector<double, 16> Uses(MFI.getObjectIndexEnd(), 0);
  for (const MachineBasicBlock &MBB : MF) {
    // For size, each static access contributes once. For speed, compact stack
    // encodings are most valuable on the frequently executed paths.
    double Frequency = MF.getFunction().hasOptSize()
                           ? 1.0
                           : MBFI.getBlockFreqRelativeToEntryBlock(&MBB);
    for (const MachineInstr &MI : MBB) {
      bool IsLoad;
      bool IsPair = false;
      switch (MI.getOpcode()) {
      case AVM::STACK_LOAD8U_PSEUDO:
      case AVM::STACK_LOAD16_PSEUDO:
        IsLoad = true;
        break;
      case AVM::STACK_STORE8_PSEUDO:
      case AVM::STACK_STORE16_PSEUDO:
        IsLoad = false;
        break;
      case AVM::STACK_LOAD24_PSEUDO:
      case AVM::STACK_LOAD32_PSEUDO:
        IsLoad = true;
        IsPair = true;
        break;
      case AVM::STACK_STORE24_PSEUDO:
      case AVM::STACK_STORE32_PSEUDO:
        IsLoad = false;
        IsPair = true;
        break;
      case AVM::STACK_LOAD8S_PSEUDO:
        // The short byte load needs an extra SEXT8, so moving it into the
        // compact range would not save either bytes or interpreter cycles.
        continue;
      default:
        continue;
      }
      int FI = MI.getOperand(IsLoad ? 1 : 0).getIndex();
      int64_t Displacement = MI.getOperand(IsLoad ? 2 : 1).getImm();
      if (FI < 0 || Displacement < 0 || Displacement > 15)
        continue;
      Register Reg = MI.getOperand(IsLoad ? 0 : 2).getReg();
      if (IsPair) {
        Uses[FI] += Frequency * (AVM::UpperGPR16RegClass.contains(
                                     TRI.getSubReg(Reg, AVM::sub_lo16)) +
                                 (Displacement <= 13 &&
                                  AVM::UpperGPR16RegClass.contains(
                                      TRI.getSubReg(Reg, AVM::sub_hi16))));
      } else if (AVM::UpperGPR16RegClass.contains(Reg)) {
        Uses[FI] += Frequency;
      }
    }
  }

  // PEI allocates downward from the incoming SP, so the last objects end up
  // closest to the final SP. Favor accesses that can use the two-byte r4-r7
  // encodings, rather than cold-register accesses or address materialization.
  // Fixed objects, callee saves, protected objects and scavenging slots are
  // excluded from this list by PEI; it also handles alignment and overlap.
  llvm::stable_sort(ObjectsToAllocate, [&](int A, int B) {
    uint64_t SizeA = std::max<int64_t>(MFI.getObjectSize(A), 1);
    uint64_t SizeB = std::max<int64_t>(MFI.getObjectSize(B), 1);
    return Uses[A] * SizeB < Uses[B] * SizeA;
  });
}

bool AVMFrameLowering::needsFrameIndexResolution(
    const MachineFunction &MF) const {
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  return MFI.hasStackObjects() || MFI.adjustsStack();
}
