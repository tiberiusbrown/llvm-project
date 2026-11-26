//===-- AVMLatePeephole.cpp - Physical-register AVM cleanups ------------===//

#include "AVM.h"
#include "AVMCostModel.h"
#include "AVMInstrInfo.h"
#include "AVMRegisterRange.h"
#include "AVMSubtarget.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/LiveRegUnits.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/InitializePasses.h"
#include "llvm/MC/MCDwarf.h"
#include <array>
#include <iterator>
#include <optional>

using namespace llvm;

#define DEBUG_TYPE "avm-late-peephole"
#define PASS_NAME "AVM late peephole"

namespace {

// Use one canonical representation for live words. A pair and its two words
// describe the same physical state, but LivePhysRegs can alternate between
// those representations around a cycle when aliases are partially defined.
// Register-unit transfer and canonical pair packing give a monotone finite
// dataflow problem, including loops with mixed word/pair operations.
static void recomputeCanonicalLiveIns(MachineFunction &MF,
                                      const AVMRegisterInfo &TRI) {
  const MachineRegisterInfo &MRI = MF.getRegInfo();
  const MachineFrameInfo &MFI = MF.getFrameInfo();
  for (MachineBasicBlock &MBB : MF)
    MBB.clearLiveIns();
  bool Changed;
  do {
    Changed = false;
    for (MachineBasicBlock &MBB : llvm::reverse(MF)) {
      LiveRegUnits Live(TRI);
      for (const MachineBasicBlock *Succ : MBB.successors())
        for (const auto &LI : Succ->liveins())
          Live.addRegMasked(LI.PhysReg, LI.LaneMask);
      if (MBB.isReturnBlock() && MFI.isCalleeSavedInfoValid())
        for (const CalleeSavedInfo &Info : MFI.getCalleeSavedInfo())
          if (Info.isRestored())
            Live.addReg(Info.getReg());
      for (const MachineInstr &MI : llvm::reverse(MBB))
        Live.stepBackward(MI);

      std::vector<MachineBasicBlock::RegisterMaskPair> Old;
      MBB.clearLiveIns(Old);
      for (MCPhysReg Pair : {AVM::R0R1, AVM::R2R3, AVM::R4R5, AVM::R6R7}) {
        MCPhysReg Lo = TRI.getSubReg(Pair, AVM::sub_lo16);
        MCPhysReg Hi = TRI.getSubReg(Pair, AVM::sub_hi16);
        bool LoLive = !MRI.isReserved(Lo) && !Live.available(Lo);
        bool HiLive = !MRI.isReserved(Hi) && !Live.available(Hi);
        if (LoLive && HiLive && !MRI.isReserved(Pair))
          MBB.addLiveIn(Pair);
        else {
          if (LoLive)
            MBB.addLiveIn(Lo);
          if (HiLive)
            MBB.addLiveIn(Hi);
        }
      }
      MBB.sortUniqueLiveIns();
      Changed |= Old != MBB.getLiveIns();
    }
  } while (Changed);
}

static bool isWordStackStore(const MachineInstr &MI) {
  return MI.getOpcode() == AVM::STSP16_COMPACT ||
         MI.getOpcode() == AVM::STSP16;
}

static bool isWordStackLoad(const MachineInstr &MI) {
  return MI.getOpcode() == AVM::LDSP16_COMPACT ||
         MI.getOpcode() == AVM::LDSP16;
}

static bool sameStackOffset(const MachineInstr &Store,
                            const MachineInstr &Other, bool IsLoad) {
  unsigned OtherOffset = IsLoad ? 1 : 0;
  return Store.getOperand(0).isImm() &&
         Other.getOperand(OtherOffset).isImm() &&
         Store.getOperand(0).getImm() ==
             Other.getOperand(OtherOffset).getImm();
}

static bool removeRedundantStackReloads(MachineBasicBlock &MBB,
                                        const AVMRegisterInfo &TRI) {
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end();) {
    auto Store = It++;
    if (!isWordStackStore(*Store) || Store->hasOrderedMemoryRef())
      continue;
    auto Load = It;
    while (Load != MBB.end() && Load->isDebugInstr())
      ++Load;
    if (Load == MBB.end() || !isWordStackLoad(*Load) ||
        Load->hasOrderedMemoryRef() || !sameStackOffset(*Store, *Load, true) ||
        Store->getOperand(1).getReg() != Load->getOperand(0).getReg())
      continue;

    // The reload recreates the same register value. The first store is also
    // dead if another store replaces it before any operation can observe it.
    bool Overwritten = false;
    for (auto Scan = std::next(Load); Scan != MBB.end(); ++Scan) {
      if (Scan->isDebugInstr())
        continue;
      if (isWordStackStore(*Scan) && !Scan->hasOrderedMemoryRef() &&
          sameStackOffset(*Store, *Scan, false)) {
        Overwritten = true;
        break;
      }
      if (Scan->mayLoadOrStore() || Scan->isCall() || Scan->isTerminator() ||
          Scan->hasUnmodeledSideEffects() ||
          Scan->modifiesRegister(AVM::SP, &TRI))
        break;
    }
    It = std::next(Load);
    MBB.erase(Load);
    if (Overwritten)
      MBB.erase(Store);
    else
      // The reload no longer defines the register used by later instructions.
      // Keep the saved value for other readers, but extend its register lifetime
      // past the store if register allocation marked that use as a kill.
      Store->getOperand(1).setIsKill(false);
    Changed = true;
  }
  return Changed;
}

// When a constant's original register dies at the following copy, define
// the copied register directly. This remains cheaper even if that changes an
// upper immediate into its cold encoding, and does not introduce a scratch.
static bool retargetImmediateCopies(MachineBasicBlock &MBB,
                                    const AVMInstrInfo &TII) {
  MachineFunction &MF = *MBB.getParent();
  if (!MF.getProperties().hasProperty(
          MachineFunctionProperties::Property::TracksLiveness))
    return false;
  const auto &TRI = TII.getRegisterInfo();
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end(); ++It) {
    unsigned Opcode = It->getOpcode();
    bool Byte = Opcode == AVM::LDI8 || Opcode == AVM::COLDLDI8;
    bool Immediate = Byte || Opcode == AVM::LDI16 || Opcode == AVM::COLDLDI16;
    bool Zero = (Opcode == AVM::SUB || Opcode == AVM::SUB_RR ||
                 Opcode == AVM::XOR || Opcode == AVM::XOR_RR) &&
                It->getNumOperands() == 3 && It->getOperand(0).isReg() &&
                It->getOperand(1).isReg() && It->getOperand(2).isReg() &&
                It->getOperand(0).getReg() == It->getOperand(1).getReg() &&
                It->getOperand(0).getReg() == It->getOperand(2).getReg();
    if ((!Immediate && !Zero) || It->isBundled() ||
        (Immediate && It->getNumOperands() != 2))
      continue;
    auto Copy = std::next(It);
    if (Copy == MBB.end() || Copy->isBundled() ||
        (Copy->getOpcode() != AVM::MOV && Copy->getOpcode() != AVM::MOV_RR) ||
        Copy->getNumOperands() != 2 || Copy->getOperand(1).isUndef())
      continue;
    Register Source = It->getOperand(0).getReg();
    Register Dest = Copy->getOperand(0).getReg();
    if (!AVM::GPR16RegClass.contains(Source, Dest) ||
        Copy->getOperand(1).getReg() != Source || TRI.regsOverlap(Source, Dest))
      continue;
    // Keep debug-only locations in the original register. Numbered copy
    // definitions can also be referenced without a register DBG_VALUE use.
    if (It->peekDebugInstrNum() || Copy->peekDebugInstrNum())
      continue;
    bool DebugUse = false;
    for (MCRegAliasIterator Alias(Source, &TRI, true); Alias.isValid(); ++Alias)
      for (const MachineOperand &Use : MF.getRegInfo().use_operands(*Alias))
        DebugUse |= Use.getParent()->isDebugInstr();
    if (DebugUse)
      continue;
    LivePhysRegs Live(TRI);
    Live.addLiveOuts(MBB);
    for (auto Scan = MBB.end(), End = std::next(Copy); Scan != End;)
      Live.stepBackward(*--Scan);
    if (Live.contains(Source))
      continue;
    bool Upper = AVM::UpperGPR16RegClass.contains(Dest);
    if (Zero) {
      // A cold self-subtract is cheaper than the cold XOR encoding. Neither
      // operation changes the architectural condition byte.
      It->setDesc(TII.get(Upper ? AVM::XOR : AVM::SUB_RR));
      for (unsigned I = 1; I != 3; ++I) {
        It->getOperand(I).setReg(Dest);
        It->getOperand(I).setIsUndef(true);
        It->getOperand(I).setIsKill(false);
      }
    } else {
      It->setDesc(TII.get(Byte ? (Upper ? AVM::LDI8 : AVM::COLDLDI8)
                               : (Upper ? AVM::LDI16 : AVM::COLDLDI16)));
    }
    It->getOperand(0).setReg(Dest);
    It->getOperand(0).setIsDead(Copy->getOperand(0).isDead());
    Copy->eraseFromParent();
    Changed = true;
  }
  return Changed;
}

// Both copies of a constant must remain available, but its first definition
// need not be in the colder register pair. Materialize into upper registers
// and copy back when that gives the same final state with cheaper encodings.
static bool materializePairConstantsInUpperRegisters(MachineBasicBlock &MBB,
                                                     const AVMInstrInfo &TII) {
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  bool Changed = false;
  for (MachineInstr &Copy : MBB) {
    if (Copy.getOpcode() != AVM::MOV32_F2 || Copy.getNumOperands() != 2 ||
        Copy.getOperand(1).isUndef())
      continue;
    Register Dest = Copy.getOperand(0).getReg();
    Register Source = Copy.getOperand(1).getReg();
    if (!AVM::UpperGPR32RegClass.contains(Dest) ||
        AVM::UpperGPR32RegClass.contains(Source) ||
        !AVM::GPR32RegClass.contains(Source) || TRI.regsOverlap(Dest, Source))
      continue;

    auto Last = Copy.getIterator();
    if (Last == MBB.begin())
      continue;
    --Last;
    if (Last == MBB.begin())
      continue;
    auto First = std::prev(Last);
    Register SourceWords[] = {TRI.getSubReg(Source, AVM::sub_lo16),
                              TRI.getSubReg(Source, AVM::sub_hi16)};
    Register DestWords[] = {TRI.getSubReg(Dest, AVM::sub_lo16),
                            TRI.getSubReg(Dest, AVM::sub_hi16)};
    unsigned Opcodes[2], Indices[2];
    MachineInstr *Definitions[] = {&*First, &*Last};
    bool Valid = true;
    for (unsigned I = 0; I != 2; ++I) {
      MachineInstr &Def = *Definitions[I];
      if (!Def.getNumOperands() || !Def.getOperand(0).isReg()) {
        Valid = false;
        break;
      }
      Register Word = Def.getOperand(0).getReg();
      if (Word != SourceWords[0] && Word != SourceWords[1]) {
        Valid = false;
        break;
      }
      Indices[I] = Word == SourceWords[1];
      switch (Def.getOpcode()) {
      case AVM::COLDLDI8:
      case AVM::COLDLDI16:
        Valid = Def.getNumOperands() == 2 && Def.getOperand(1).isImm();
        Opcodes[I] = Def.getOpcode() == AVM::COLDLDI8 ? AVM::LDI8 : AVM::LDI16;
        break;
      case AVM::SUB_RR:
      case AVM::XOR_RR:
        Valid = Def.getNumOperands() == 3 &&
                Def.getOperand(1).isReg() && Def.getOperand(2).isReg() &&
                Def.getOperand(1).getReg() == Word &&
                Def.getOperand(2).getReg() == Word;
        Opcodes[I] = Def.getOpcode() == AVM::SUB_RR ? AVM::SUB : AVM::XOR;
        break;
      default:
        Valid = false;
        break;
      }
      if (!Valid)
        break;
    }
    if (!Valid || Indices[0] == Indices[1])
      continue;

    for (unsigned I = 0; I != 2; ++I) {
      MachineInstr &Def = *Definitions[I];
      Def.setDesc(TII.get(Opcodes[I]));
      for (MachineOperand &MO : Def.operands()) {
        if (!MO.isReg())
          continue;
        MO.setReg(DestWords[Indices[I]]);
        if (MO.isDef())
          MO.setIsDead(false);
        else {
          // A self-subtract/xor does not read its old destination value.
          MO.setIsUndef(true);
          MO.setIsKill(false);
        }
      }
    }
    Copy.getOperand(0).setReg(Source);
    Copy.getOperand(0).setIsDead(false);
    Copy.getOperand(1).setReg(Dest);
    Copy.getOperand(1).setIsKill(false);
    // SUB and XOR preserve architectural CC, as do loads and copies.
    Changed = true;
  }
  return Changed;
}

static bool isPlainPhysicalCopy(const MachineInstr &MI) {
  return (MI.getOpcode() == AVM::MOV || MI.getOpcode() == AVM::MOV_RR ||
          MI.getOpcode() == AVM::MOV32 || MI.getOpcode() == AVM::MOV32_F2) &&
         MI.getNumOperands() == 2 && !MI.getOperand(1).isUndef();
}

// A fallthrough block can repeat a copy already made on its only incoming
// edge. Prove equality backwards rather than assuming allocation kept either
// register unchanged. Stop at joins, cycles, calls and every overlapping def.
static bool removeCopiesFromSinglePredecessors(MachineBasicBlock &MBB,
                                               const AVMRegisterInfo &TRI) {
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end();) {
    MachineInstr &Copy = *It++;
    if (!isPlainPhysicalCopy(Copy))
      continue;
    Register Dest = Copy.getOperand(0).getReg();
    Register Source = Copy.getOperand(1).getReg();
    if ((!AVM::GPR16RegClass.contains(Dest, Source) &&
         !AVM::GPR32RegClass.contains(Dest, Source)) ||
        TRI.regsOverlap(Dest, Source))
      continue;

    MachineBasicBlock *Block = &MBB;
    MachineBasicBlock::iterator Scan = Copy.getIterator();
    SmallPtrSet<MachineBasicBlock *, 8> Visited;
    Visited.insert(Block);
    SmallVector<MachineInstr *, 32> Instructions;
    bool Proven = false;
    unsigned Budget = 64;
    while (Budget && !Proven) {
      bool Clobbered = false;
      while (Scan != Block->begin() && Budget) {
        --Budget;
        MachineInstr &MI = *--Scan;
        Instructions.push_back(&MI);
        if (MI.isCall() || MI.isInlineAsm() || MI.isBundled()) {
          Clobbered = true;
          break;
        }
        if (isPlainPhysicalCopy(MI) &&
            ((MI.getOperand(0).getReg() == Dest &&
              MI.getOperand(1).getReg() == Source) ||
             (MI.getOperand(0).getReg() == Source &&
              MI.getOperand(1).getReg() == Dest))) {
          Proven = true;
          break;
        }
        // modifiesRegister also checks aliases and register-mask clobbers.
        if (MI.modifiesRegister(Dest, &TRI) ||
            MI.modifiesRegister(Source, &TRI)) {
          Clobbered = true;
          break;
        }
      }
      if (Proven || Clobbered || !Budget || Block->pred_size() != 1 ||
          Block->hasAddressTaken() || Block->isEHPad())
        break;
      Block = *Block->pred_begin();
      if (!Visited.insert(Block).second)
        break;
      Scan = Block->end();
    }
    if (!Proven)
      continue;
    // The earlier destination can now be live across the block boundary.
    for (MachineInstr *MI : Instructions)
      for (MachineOperand &MO : MI->operands())
        if (MO.isReg() && MO.getReg().isPhysical() &&
            (TRI.regsOverlap(MO.getReg(), Dest) ||
             TRI.regsOverlap(MO.getReg(), Source))) {
          if (MO.isDef())
            MO.setIsDead(false);
          else
            MO.setIsKill(false);
        }
    Copy.eraseFromParent();
    Changed = true;
  }
  return Changed;
}

// Upper-register shifts by three use three cheap ADDs, but the same cold
// sequence costs three full encodings. When a dead upper scratch is available,
// a multiply by eight computes the same wrapping word in fewer cycles.
static bool combineColdLeftShifts(MachineBasicBlock &MBB,
                                   const AVMInstrInfo &TII) {
  MachineFunction &MF = *MBB.getParent();
  if (!MF.getProperties().hasProperty(
          MachineFunctionProperties::Property::TracksLiveness))
    return false;
  const auto &TRI = TII.getRegisterInfo();
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end();) {
    auto First = It++;
    if (First->getOpcode() != AVM::LSL16_1 || First->isBundled())
      continue;
    Register Dest = First->getOperand(0).getReg();
    if (!AVM::GPR16RegClass.contains(Dest) ||
        AVM::UpperGPR16RegClass.contains(Dest))
      continue;
    auto End = First;
    unsigned Count = 0;
    while (End != MBB.end() && Count != 3 &&
           End->getOpcode() == AVM::LSL16_1 && !End->isBundled() &&
           End->getOperand(0).getReg() == Dest &&
           End->getOperand(1).getReg() == Dest) {
      ++Count;
      ++End;
    }
    if (Count != 3)
      continue;
    LivePhysRegs Live(TRI);
    Live.addLiveOuts(MBB);
    for (auto Scan = MBB.end(); Scan != End;)
      Live.stepBackward(*--Scan);
    Register Scratch;
    for (MCPhysReg Candidate : {AVM::R4, AVM::R5, AVM::R6, AVM::R7})
      if (Live.available(MF.getRegInfo(), Candidate)) {
        Scratch = Candidate;
        break;
      }
    if (!Scratch)
      continue;
    DebugLoc DL = First->getDebugLoc();
    BuildMI(MBB, First, DL, TII.get(AVM::LDI8), Scratch).addImm(8);
    BuildMI(MBB, First, DL, TII.get(AVM::MUL16), Dest)
        .addReg(Dest)
        .addReg(Scratch, RegState::Kill);
    It = MBB.erase(First, End);
    Changed = true;
  }
  return Changed;
}

// A cold constant immediately used by an upper-register bitwise operation
// pays for both the cold load and the full operation. Use a dead upper scratch
// for the constant and compact operation, retaining the original cold value
// for any later users. The extra copy costs less than these two encoding gains.
static bool materializeBitwiseConstantsInUpperRegisters(
    MachineBasicBlock &MBB, const AVMInstrInfo &TII) {
  MachineFunction &MF = *MBB.getParent();
  if (!MF.getProperties().hasProperty(
          MachineFunctionProperties::Property::TracksLiveness))
    return false;
  const auto &TRI = TII.getRegisterInfo();
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end(); ++It) {
    if ((It->getOpcode() != AVM::COLDLDI8 &&
         It->getOpcode() != AVM::COLDLDI16) ||
        It->isBundled() || It->getNumOperands() != 2)
      continue;
    auto User = std::next(It);
    if (User == MBB.end() || User->isBundled() ||
        User->getNumOperands() != 3)
      continue;
    unsigned Compact;
    switch (User->getOpcode()) {
    case AVM::AND_RR: Compact = AVM::AND; break;
    case AVM::OR_RR: Compact = AVM::OR; break;
    case AVM::XOR_RR: Compact = AVM::XOR; break;
    default: continue;
    }
    Register Constant = It->getOperand(0).getReg();
    Register Dest = User->getOperand(0).getReg();
    if (!AVM::GPR16RegClass.contains(Constant) ||
        AVM::UpperGPR16RegClass.contains(Constant) ||
        !AVM::UpperGPR16RegClass.contains(Dest) ||
        User->getOperand(1).getReg() != Dest ||
        User->getOperand(2).getReg() != Constant)
      continue;
    LivePhysRegs Live(TRI);
    Live.addLiveOuts(MBB);
    for (auto Scan = MBB.end(), End = std::next(User); Scan != End;)
      Live.stepBackward(*--Scan);
    Register Scratch;
    for (MCPhysReg Candidate : {AVM::R4, AVM::R5, AVM::R6, AVM::R7})
      if (Candidate != Dest && Live.available(MF.getRegInfo(), Candidate)) {
        Scratch = Candidate;
        break;
      }
    if (!Scratch)
      continue;
    It->setDesc(TII.get(It->getOpcode() == AVM::COLDLDI8 ? AVM::LDI8
                                                       : AVM::LDI16));
    It->getOperand(0).setReg(Scratch);
    It->getOperand(0).setIsDead(false);
    BuildMI(MBB, User, It->getDebugLoc(), TII.get(AVM::MOV_RR), Constant)
        .addReg(Scratch);
    User->setDesc(TII.get(Compact));
    User->getOperand(2).setReg(Scratch);
    User->getOperand(2).setIsKill(true);
    Changed = true;
  }
  return Changed;
}

static bool isWordCompare(const MachineInstr &MI) {
  return MI.getOpcode() == AVM::CMP || MI.getOpcode() == AVM::CMP_RR;
}

static bool producesZeroExtendedByte(const MachineInstr &MI) {
  switch (MI.getOpcode()) {
  case AVM::LDI8:
  case AVM::COLDLDI8:
  case AVM::LD8U:
  case AVM::F5LD8U:
  case AVM::DPLD8U:
  case AVM::LDM8U:
  case AVM::LDM8U_PAGED:
  case AVM::LDSP8U:
  case AVM::LDSP8U_COMPACT:
  case AVM::LDP8U:
  case AVM::LDP8U_POST:
  case AVM::F7LD8U_POST:
  case AVM::GPLD8U_POST:
  case AVM::ZEXT8:
  case AVM::MUL8:
  case AVM::BOOL:
  case AVM::CSET_EQ:
  case AVM::CSET_NE:
  case AVM::CSET_ULT:
  case AVM::CSET_UGE:
  case AVM::CSET_SLT:
  case AVM::CSET_SGE:
    return true;
  default:
    return false;
  }
}

// Facts are local to a basic block. Identities describe values rather than
// mutable registers, and known bits describe the complete 16-bit word.
struct WordValue {
  unsigned Identity = 0;
  uint16_t Zero = 0, One = 0;

  bool isConstant() const { return uint16_t(Zero | One) == UINT16_MAX; }
  bool equals(const WordValue &Other) const {
    return (Identity && Identity == Other.Identity) ||
           (isConstant() && Other.isConstant() && One == Other.One);
  }
  static WordValue constant(uint16_t V) { return {0, uint16_t(~V), V}; }
};

static bool cleanRegisterAndStackValues(MachineBasicBlock &MBB,
                                        const AVMInstrInfo &TII,
                                        const AVMRegisterRange &Ranges) {
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  constexpr MCPhysReg Words[] = {AVM::R0, AVM::R1, AVM::R2, AVM::R3,
                                 AVM::R4, AVM::R5, AVM::R6, AVM::R7};
  auto Index = [&](Register R) {
    for (unsigned I = 0; I != 8; ++I)
      if (R == Words[I])
        return I;
    return 8u;
  };
  unsigned NextIdentity = 0;
  auto Fresh = [&]() { return WordValue{++NextIdentity}; };
  std::array<WordValue, 8> Values;
  for (WordValue &V : Values)
    V = Fresh();
  // Prefer the original holder over copies, without oscillating between
  // equivalent registers. A clobber resets both the value and its copy order.
  std::array<unsigned, 8> CopyOrder = {};
  unsigned NextCopy = 0;
  struct OperandRewrite {
    unsigned Operand;
    Register Original;
    unsigned Copy;
  };
  struct InstructionRewrites {
    unsigned Bytes, Cycles;
    SmallVector<OperandRewrite, 2> Operands;
  };
  DenseMap<MachineInstr *, InstructionRewrites> Rewrites;
  DenseMap<MachineInstr *, unsigned> CopyNumbers;
  DenseSet<unsigned> RemovedCopies;
  DenseMap<int64_t, WordValue> Stack;
  unsigned ChangedRegisters = 0;
  auto ChangedReg = [&](Register R) {
    for (unsigned I = 0; I != 8; ++I)
      if (TRI.regsOverlap(R, Words[I]))
        ChangedRegisters |= 1u << I;
  };
  bool Changed = false;
  auto RangeState = Ranges.getEntry(MBB);
  for (auto It = MBB.begin(); It != MBB.end();) {
    MachineInstr &MI = *It++;
    bool ByteInput = MI.getOpcode() == AVM::ZEXT8 &&
                     !MI.getOperand(1).isUndef() &&
                     Ranges.get(RangeState, MI.getOperand(1).getReg()).Hi <= 255;
    Ranges.step(RangeState, MI);
    // STACKCALL is a zero-size annotation consumed by the assembly printer.
    // The following call, rather than its annotation, carries the clobbers.
    if (MI.isDebugInstr() || MI.getOpcode() == AVM::STACKCALL)
      continue;
    // IMPLICIT_DEF and other metadata can end a physical value's lifetime.
    // They emit no code, but must still invalidate facts about their defs.
    if (MI.isMetaInstruction()) {
      for (unsigned I = 0; I != 8; ++I)
        if (MI.modifiesRegister(Words[I], &TRI)) {
          Values[I] = Fresh();
          CopyOrder[I] = 0;
        }
      if (MI.modifiesRegister(AVM::SP, &TRI) || MI.mayStore() ||
          MI.hasUnmodeledSideEffects())
        Stack.clear();
      continue;
    }
    if (MI.isBundled()) {
      Stack.clear();
      for (WordValue &V : Values)
        V = Fresh();
      CopyOrder.fill(0);
      continue;
    }
    // Wide stack-store expansion can leave a whole-pair liveness use on
    // each word store. The encoding reads only its explicit source word.
    // Drop these extra aliases so forwarding that word can kill its copy;
    // the other word store still carries its own explicit source use.
    if (isWordStackStore(MI)) {
      Register Source = MI.getOperand(1).getReg();
      for (unsigned Op = MI.getNumOperands(); Op-- > MI.getNumExplicitOperands();) {
        const MachineOperand &MO = MI.getOperand(Op);
        if (MO.isReg() && MO.isUse() && MO.isImplicit() &&
            AVM::GPR32RegClass.contains(MO.getReg()) &&
            TRI.regsOverlap(MO.getReg(), Source)) {
          ChangedReg(MO.getReg());
          MI.removeOperand(Op);
          Changed = true;
        }
      }
    }
    // Respect encoding constraints: compact instructions exclude lower registers
    // from compact instructions, and tied/implicit operands cannot move.
    // Even an encodable substitution must not increase interpreter latency.
    bool WordCopy = MI.getOpcode() == AVM::MOV || MI.getOpcode() == AVM::MOV_RR;
    // Service pseudos still have fixed interpreter ABI operands even when
    // their descriptor uses general register classes. Leave those untouched.
    if (!MI.isPseudo() && !MI.isCall() && !MI.isInlineAsm() &&
        !MI.hasUnmodeledSideEffects()) {
      for (unsigned Op = 0; Op != MI.getNumExplicitOperands(); ++Op) {
        MachineOperand &MO = MI.getOperand(Op);
        if (!MO.isReg() || !MO.isUse() || MO.isImplicit() || MO.isUndef() ||
            MO.getSubReg() || MO.isTied())
          continue;
        unsigned From = Index(MO.getReg());
        if (From == 8 || !CopyOrder[From])
          continue;
        const TargetRegisterClass *RC = TII.getRegClass(MI.getDesc(), Op);
        if (!RC)
          continue;
        unsigned Best = From;
        for (unsigned I = 0; I != 8; ++I)
          if (CopyOrder[I] < CopyOrder[Best] && Values[From].equals(Values[I]) &&
              RC->contains(Words[I]) &&
              llvm::none_of(MI.operands(), [&](const MachineOperand &Def) {
                return Def.isReg() && Def.isDef() && Def.isEarlyClobber() &&
                       TRI.regsOverlap(Def.getReg(), Words[I]);
              }))
            Best = I;
        if (Best == From)
          continue;
        unsigned Bytes = TII.getInstSizeInBytes(MI);
        unsigned Cycles = TII.getInstrLatency(nullptr, MI);
        unsigned OldOpcode = MI.getOpcode();
        MO.setReg(Words[Best]);
        // The F1/F2/F5 pair encodings require at least one lower register.
        // If forwarding makes both operands upper, use the compact opcode.
        // Do the same for full bitwise operations when they become compact.
        bool Upper = llvm::all_of(
            MI.explicit_operands(), [](const MachineOperand &O) {
              return !O.isReg() || AVM::UpperGPR16RegClass.contains(O.getReg());
            });
        if (Upper) {
          unsigned Compact = 0;
          switch (OldOpcode) {
          case AVM::MOV_RR: Compact = AVM::MOV; break;
          case AVM::ADD_RR: Compact = AVM::ADD; break;
          case AVM::SUB_RR: Compact = AVM::SUB; break;
          case AVM::CMP_RR: Compact = AVM::CMP; break;
          case AVM::AND_RR: Compact = AVM::AND; break;
          case AVM::OR_RR: Compact = AVM::OR; break;
          case AVM::XOR_RR: Compact = AVM::XOR; break;
          default: break;
          }
          if (Compact)
            MI.setDesc(TII.get(Compact));
        }
        if (TII.getInstSizeInBytes(MI) > Bytes ||
            TII.getInstrLatency(nullptr, MI) > Cycles) {
          MO.setReg(Words[From]);
          MI.setDesc(TII.get(OldOpcode));
          continue;
        }
        auto [Entry, Inserted] = Rewrites.try_emplace(&MI);
        if (Inserted) {
          Entry->second.Bytes = Bytes;
          Entry->second.Cycles = Cycles;
        }
        Entry->second.Operands.push_back({Op, Words[From], CopyOrder[From]});
        ChangedReg(Words[From]);
        ChangedReg(Words[Best]);
        Changed = true;
      }
    }
    SmallVector<std::pair<unsigned, WordValue>, 2> Results;
    bool Remove = false;
    bool HandledStack = false;
    unsigned Dest = MI.getNumOperands() && MI.getOperand(0).isReg()
                        ? Index(MI.getOperand(0).getReg())
                        : 8;
    unsigned Opcode = MI.getOpcode();
    if ((Opcode == AVM::MOV || Opcode == AVM::MOV_RR) && Dest != 8) {
      unsigned Src = Index(MI.getOperand(1).getReg());
      if (Src != 8) {
        Remove = Values[Dest].equals(Values[Src]);
        Results.emplace_back(Dest, MI.getOperand(1).isUndef() ? Fresh()
                                                              : Values[Src]);
        if (MI.getOperand(1).isUndef())
          Remove = false;
      }
    } else if (Opcode == AVM::MOV32 || Opcode == AVM::MOV32_F2) {
      Register D = MI.getOperand(0).getReg(), S = MI.getOperand(1).getReg();
      unsigned DL = Index(TRI.getSubReg(D, AVM::sub_lo16));
      unsigned DH = Index(TRI.getSubReg(D, AVM::sub_hi16));
      unsigned SL = Index(TRI.getSubReg(S, AVM::sub_lo16));
      unsigned SH = Index(TRI.getSubReg(S, AVM::sub_hi16));
      if (DL != 8 && DH != 8 && SL != 8 && SH != 8 &&
          !MI.getOperand(1).isUndef()) {
        Remove = Values[DL].equals(Values[SL]) && Values[DH].equals(Values[SH]);
        Results.emplace_back(DL, Values[SL]);
        Results.emplace_back(DH, Values[SH]);
      }
    } else if (Dest != 8 &&
               (Opcode == AVM::LDI8 || Opcode == AVM::COLDLDI8 ||
                Opcode == AVM::LDI16 || Opcode == AVM::COLDLDI16) &&
               MI.getOperand(1).isImm()) {
      uint16_t V = MI.getOperand(1).getImm();
      if (Opcode == AVM::LDI8 || Opcode == AVM::COLDLDI8)
        V &= 255;
      Results.emplace_back(Dest, WordValue::constant(V));
      Remove = Values[Dest].equals(Results.back().second);
    } else if (Dest != 8 && Opcode == AVM::ZEXT8) {
      unsigned Src = Index(MI.getOperand(1).getReg());
      if (Src != 8) {
        WordValue V = MI.getOperand(1).isUndef() ? Fresh() : Values[Src];
        if (ByteInput)
          V.Zero |= 0xff00;
        if ((V.Zero & 0xff00) == 0xff00) {
          Remove = Values[Dest].equals(V);
          Results.emplace_back(Dest, V);
        } else {
          V.Identity = ++NextIdentity;
          V.Zero |= 0xff00;
          V.One &= 0xff;
          Results.emplace_back(Dest, V);
        }
      }
    } else if (Dest != 8 && (Opcode == AVM::XOR || Opcode == AVM::XOR_RR ||
                             Opcode == AVM::SUB || Opcode == AVM::SUB_RR ||
                             Opcode == AVM::AND || Opcode == AVM::AND_RR ||
                             Opcode == AVM::OR || Opcode == AVM::OR_RR)) {
      unsigned L = Index(MI.getOperand(1).getReg());
      unsigned R = Index(MI.getOperand(2).getReg());
      if (L != 8 && R != 8) {
        WordValue A = MI.getOperand(1).isUndef() ? Fresh() : Values[L];
        WordValue B = MI.getOperand(2).isUndef() ? Fresh() : Values[R];
        WordValue V = Fresh();
        if (Opcode == AVM::XOR || Opcode == AVM::XOR_RR) {
          V.Zero = (A.Zero & B.Zero) | (A.One & B.One);
          V.One = (A.Zero & B.One) | (A.One & B.Zero);
          if (L == R || A.equals(B))
            V = WordValue::constant(0);
        } else if (Opcode == AVM::AND || Opcode == AVM::AND_RR) {
          V.Zero = A.Zero | B.Zero;
          V.One = A.One & B.One;
          if (A.equals(B))
            V = A;
        } else if (Opcode == AVM::OR || Opcode == AVM::OR_RR) {
          V.Zero = A.Zero & B.Zero;
          V.One = A.One | B.One;
          if (A.equals(B))
            V = A;
        } else if (L == R || A.equals(B)) {
          V = WordValue::constant(0);
        }
        Remove = Values[Dest].equals(V);
        Results.emplace_back(Dest, V);
      }
    } else if (Dest != 8 && producesZeroExtendedByte(MI)) {
      WordValue V = Fresh();
      V.Zero = 0xff00;
      Results.emplace_back(Dest, V);
    } else if (Opcode == AVM::LDP24 || Opcode == AVM::LDP24_POST) {
      unsigned Hi =
          Index(TRI.getSubReg(MI.getOperand(0).getReg(), AVM::sub_hi16));
      if (Hi != 8) {
        WordValue V = Fresh();
        V.Zero = 0xff00;
        Results.emplace_back(Hi, V);
      }
    }

    if ((isWordStackLoad(MI) || isWordStackStore(MI)) &&
        !MI.hasOrderedMemoryRef()) {
      bool Load = isWordStackLoad(MI);
      unsigned OffsetOperand = Load ? 1 : 0;
      unsigned Reg = Load ? Dest : Index(MI.getOperand(1).getReg());
      const MachineOperand &Offset = MI.getOperand(OffsetOperand);
      if (Reg != 8 && Offset.isImm() && Offset.getImm() >= 0 &&
          Offset.getImm() < UINT16_MAX) {
        int64_t At = Offset.getImm();
        HandledStack = true;
        auto Found = Stack.find(At);
        if (Load) {
          WordValue V = Found == Stack.end() ? Fresh() : Found->second;
          Stack[At] = V;
          Remove = Values[Reg].equals(V);
          if (!Remove) {
            // A full-register MOV costs 37 cycles, versus at least 38 for a
            // word stack load, and never uses more bytes. Prefer upper donors.
            for (unsigned I : {4u, 5u, 6u, 7u, 0u, 1u, 2u, 3u}) {
              if (!Values[I].equals(V))
                continue;
              unsigned Move = Reg >= 4 && I >= 4 ? AVM::MOV : AVM::MOV_RR;
              BuildMI(MBB, MI, MI.getDebugLoc(), TII.get(Move))
                  .add(MI.getOperand(0))
                  .addReg(Words[I]);
              ChangedReg(Words[I]);
              // This new value is not derived from an older copy to Reg.
              CopyOrder[Reg] = 0;
              Remove = true;
              break;
            }
          }
          Results.emplace_back(Reg, V);
        } else {
          WordValue V = MI.getOperand(1).isUndef() ? Fresh() : Values[Reg];
          Remove = Found != Stack.end() && Found->second.equals(V);
          // Forget every word that overlaps this store. Erasing invalidates
          // iterators, so erase by key rather than while iterating.
          for (int64_t Overlap = At - 1; Overlap <= At + 1; ++Overlap)
            Stack.erase(Overlap);
          Stack[At] = V;
        }
      }
    }
    // A pure operation may be removed only if it has no additional defs or
    // unmodeled effects. Ordered memory operations were excluded above.
    if (Remove && !HandledStack) {
      if (MI.mayLoadOrStore() || MI.hasUnmodeledSideEffects())
        Remove = false;
      for (const MachineOperand &MO : MI.operands())
        if (MO.isRegMask() ||
            (MO.isReg() && MO.isDef() && MO.getReg() &&
             !TRI.regsOverlap(MO.getReg(), MI.getOperand(0).getReg())))
          Remove = false;
    }
    if (!HandledStack &&
        (MI.mayStore() || MI.isCall() || MI.hasUnmodeledSideEffects() ||
         MI.hasOrderedMemoryRef()))
      Stack.clear();
    if (MI.modifiesRegister(AVM::SP, &TRI))
      Stack.clear();
    if (!Remove) {
      bool UnknownClobbers =
          MI.hasUnmodeledSideEffects() &&
          llvm::none_of(MI.operands(), [](const MachineOperand &MO) {
            return MO.isRegMask();
          });
      for (unsigned I = 0; I != 8; ++I)
        if (UnknownClobbers || MI.modifiesRegister(Words[I], &TRI)) {
          Values[I] = Fresh();
          CopyOrder[I] = 0;
        }
    }
    for (const auto &[I, V] : Results) {
      Values[I] = V;
      if (!Remove) {
        CopyOrder[I] = WordCopy ? ++NextCopy : 0;
        if (WordCopy)
          CopyNumbers[&MI] = CopyOrder[I];
      }
    }
    if (Remove) {
      for (const MachineOperand &MO : MI.operands())
        if (MO.isReg() && MO.getReg())
          ChangedReg(MO.getReg());
      Rewrites.erase(&MI);
      MI.eraseFromParent();
      Changed = true;
    }
  }
  // Delete only plain word copies. LivePhysRegs accounts for pair aliases,
  // implicit uses, regmasks and successor live-ins. Without tracked liveness,
  // require an actual overwrite in this block rather than assuming dead exits.
  LivePhysRegs Live(TRI);
  Live.addLiveOuts(MBB);
  unsigned Overwritten = 0;
  bool TracksLiveness = MBB.getParent()->getProperties().hasProperty(
      MachineFunctionProperties::Property::TracksLiveness);
  for (auto It = MBB.end(); It != MBB.begin();) {
    MachineInstr &MI = *--It;
    if (MI.isDebugInstr())
      continue;
    bool Barrier = MI.isBundled() || MI.hasUnmodeledSideEffects();
    unsigned D = MI.getNumOperands() && MI.getOperand(0).isReg()
                     ? Index(MI.getOperand(0).getReg()) : 8;
    if (!Barrier && D != 8 && MI.getNumOperands() == 2 &&
        (MI.getOpcode() == AVM::MOV || MI.getOpcode() == AVM::MOV_RR) &&
        !Live.contains(Words[D]) &&
        (TracksLiveness || (Overwritten & (1u << D)))) {
      ChangedReg(Words[D]);
      ChangedReg(MI.getOperand(1).getReg());
      auto Copy = CopyNumbers.find(&MI);
      if (Copy != CopyNumbers.end())
        RemovedCopies.insert(Copy->second);
      Rewrites.erase(&MI);
      auto Erase = MI.getIterator();
      // Leave It pointing after the erased instruction for the next --It.
      It = std::next(Erase);
      MI.eraseFromParent();
      Changed = true;
      continue;
    }
    Live.stepBackward(MI);
    if (Barrier) {
      Overwritten = 0;
      for (MCPhysReg R : Words)
        Live.addReg(R);
    } else {
      for (unsigned I = 0; I != 8; ++I)
        if (MI.modifiesRegister(Words[I], &TRI))
          Overwritten |= 1u << I;
    }
  }
  // Equivalent operands alone save nothing if their copy must remain (for
  // example, for a later tied or implicit pair use). Retain such rewrites only
  // when the instruction becomes smaller/faster or the originating copy dies.
  for (auto &[MI, Edits] : Rewrites) {
    if (TII.getInstSizeInBytes(*MI) < Edits.Bytes ||
        TII.getInstrLatency(nullptr, *MI) < Edits.Cycles)
      continue;
    for (const OperandRewrite &Edit : llvm::reverse(Edits.Operands))
      if (!RemovedCopies.contains(Edit.Copy))
        MI->getOperand(Edit.Operand).setReg(Edit.Original);
  }
  // Reusing a physical value can extend a lifetime past an old kill or dead
  // marker. Allocation is finished; clear only flags for affected registers.
  if (ChangedRegisters)
    for (MachineInstr &MI : MBB)
      for (MachineOperand &MO : MI.operands()) {
        if (!MO.isReg() || !MO.getReg())
          continue;
        for (unsigned I = 0; I != 8; ++I) {
          if (!(ChangedRegisters & (1u << I)) ||
              !TRI.regsOverlap(MO.getReg(), Words[I]))
            continue;
          if (MO.isUse())
            MO.setIsKill(false);
          else if (MO.isDef())
            MO.setIsDead(false);
          break;
        }
      }
  return Changed;
}

// A proven redundant normalization can leave a copy used only by a compare.
// Forward that use after allocation, accounting for a slower compare when its
// donor is a lower register. No register assignment or spill decision changes.
static bool forwardCompareCopies(MachineBasicBlock &MBB,
                                  const AVMInstrInfo &TII) {
  const auto &TRI = TII.getRegisterInfo();
  LivePhysRegs Live(TRI);
  Live.addLiveOuts(MBB);
  bool Changed = false;
  for (auto It = MBB.end(); It != MBB.begin();) {
    MachineInstr &MI = *--It;
    unsigned Opcode = MI.getOpcode();
    bool Immediate = Opcode == AVM::CMPIS8 || Opcode == AVM::COLDCMPIS8;
    bool Binary = Opcode == AVM::CMP || Opcode == AVM::CMP_RR;
    bool Test = Opcode == AVM::TST8 || Opcode == AVM::TST16;
    if (!MI.isBundled() && (Immediate || Binary || Test)) {
      for (;;) {
        auto Copy = MI.getIterator();
        while (Copy != MBB.begin()) {
          --Copy;
          if (!Copy->isDebugInstr())
            break;
        }
        if (Copy == MI.getIterator() ||
            Copy->isBundled() ||
            (Copy->getOpcode() != AVM::MOV && Copy->getOpcode() != AVM::MOV_RR) ||
            Copy->getOperand(1).isUndef())
          break;
        Register D = Copy->getOperand(0).getReg();
        Register S = Copy->getOperand(1).getReg();
        if (D == S || Live.contains(D))
          break;
        unsigned Count = Binary ? 2 : 1;
        bool Reads = false;
        bool Upper = true;
        for (unsigned I = 0; I != Count; ++I) {
          Register R = MI.getOperand(I).getReg();
          Reads |= R == D;
          Upper &= AVM::UpperGPR16RegClass.contains(R == D ? S : R);
        }
        if (!Reads)
          break;
        // The maximum compare penalty is 21 cycles. A full-register copy
        // costs 37; an upper-register copy leaves the compare compact.
        for (unsigned I = 0; I != Count; ++I)
          if (MI.getOperand(I).getReg() == D) {
            MI.getOperand(I).setReg(S);
            MI.getOperand(I).setIsKill(false);
          }
        if (Immediate)
          MI.setDesc(TII.get(Upper ? AVM::CMPIS8 : AVM::COLDCMPIS8));
        else if (Binary)
          MI.setDesc(TII.get(Upper ? AVM::CMP : AVM::CMP_RR));
        MBB.erase(Copy);
        Changed = true;
      }
    }
    Live.stepBackward(MI);
  }
  if (Changed)
    for (MachineInstr &MI : MBB)
      for (MachineOperand &MO : MI.operands())
        if (MO.isReg() && MO.isUse())
          MO.setIsKill(false);
  return Changed;
}

// Adjacent entries are complementary conditions. Keep these tables separate
// from the instruction encoding: opcode numbering is not a condition code.
static constexpr unsigned CSetOpcodes[] = {
    AVM::CSET_EQ, AVM::CSET_NE, AVM::CSET_ULT,
    AVM::CSET_UGE, AVM::CSET_SLT, AVM::CSET_SGE};
static constexpr unsigned CMovOpcodes[] = {
    AVM::CMOV_EQ, AVM::CMOV_NE, AVM::CMOV_ULT,
    AVM::CMOV_UGE, AVM::CMOV_SLT, AVM::CMOV_SGE};
static constexpr unsigned BranchOpcodes[] = {
    AVM::RELAX_BR_EQ, AVM::RELAX_BR_NE, AVM::RELAX_BR_ULT,
    AVM::RELAX_BR_UGE, AVM::RELAX_BR_SLT, AVM::RELAX_BR_SGE};

static std::optional<unsigned> csetCondition(unsigned Opcode) {
  for (unsigned I = 0; I != 6; ++I)
    if (Opcode == CSetOpcodes[I])
      return I;
  return std::nullopt;
}

static unsigned booleanFlagsConsumer(unsigned Opcode, unsigned Condition) {
  for (const unsigned *Opcodes : {CMovOpcodes, BranchOpcodes, CSetOpcodes}) {
    if (Opcode == Opcodes[0])
      return Opcodes[Condition ^ 1]; // Boolean == 0.
    if (Opcode == Opcodes[1])
      return Opcodes[Condition]; // Boolean != 0.
  }
  return 0;
}

// CSET preserves CC, as do ordinary arithmetic and logical instructions. A
// zero test of its unmodified Boolean can therefore use the original flags,
// provided every reader of the test's flags can be translated as well.
static bool reuseBooleanCompareFlags(MachineBasicBlock &MBB,
                                     const AVMInstrInfo &TII) {
  if (!MBB.getParent()->getProperties().hasProperty(
          MachineFunctionProperties::Property::TracksLiveness))
    return false;
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  LivePhysRegs LiveOut(TRI);
  LiveOut.addLiveOuts(MBB);
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end();) {
    auto Test = It++;
    if (Test->getOpcode() != AVM::TST8 && Test->getOpcode() != AVM::TST16)
      continue;
    Register Bool = Test->getOperand(0).getReg();
    auto Set = Test;
    std::optional<unsigned> Condition;
    while (Set != MBB.begin()) {
      --Set;
      if (Set->isMetaInstruction())
        continue;
      if (Set->isCall() || Set->isInlineAsm() ||
          Set->hasUnmodeledSideEffects() || Set->modifiesRegister(AVM::CC, &TRI))
        break;
      if (Set->modifiesRegister(Bool, &TRI)) {
        if (Set->getOperand(0).isReg() && Set->getOperand(0).getReg() == Bool)
          Condition = csetCondition(Set->getOpcode());
        break;
      }
    }
    if (!Condition)
      continue;

    SmallVector<std::pair<MachineInstr *, unsigned>, 4> Consumers;
    auto End = It;
    bool Safe = true;
    for (; End != MBB.end(); ++End) {
      if (End->isMetaInstruction())
        continue;
      if (End->isInlineAsm() || End->hasUnmodeledSideEffects()) {
        Safe = false;
        break;
      }
      if (End->readsRegister(AVM::CC, &TRI)) {
        unsigned Opcode = booleanFlagsConsumer(End->getOpcode(), *Condition);
        if (!Opcode) {
          Safe = false;
          break;
        }
        Consumers.emplace_back(&*End, Opcode);
      }
      if (End->modifiesRegister(AVM::CC, &TRI) || End->isCall())
        break;
    }
    if (!Safe || Consumers.empty() ||
        (End == MBB.end() && LiveOut.contains(AVM::CC)))
      continue;

    for (auto [Consumer, Opcode] : Consumers)
      Consumer->setDesc(TII.get(Opcode));
    // The original flags now live through CSET and any intervening readers.
    // Leave CSET itself for machine DCE, which keeps it if the Boolean also
    // escapes as a data value (including through a register-pair alias).
    for (auto Scan = Set; Scan != End; ++Scan)
      Scan->clearRegisterKills(AVM::CC, &TRI);
    MBB.erase(Test);
    Changed = true;
  }
  return Changed;
}

static unsigned reversedCompareCMov(unsigned Opcode) {
  switch (Opcode) {
  case AVM::CMOV_EQ:
  case AVM::CMOV_NE:
    return Opcode;
  case AVM::CMOV_ULT:
    return AVM::CMOV_UGE;
  case AVM::CMOV_UGE:
    return AVM::CMOV_ULT;
  case AVM::CMOV_SLT:
    return AVM::CMOV_SGE;
  case AVM::CMOV_SGE:
    return AVM::CMOV_SLT;
  default:
    return 0;
  }
}

static bool reuseReversedCompare(MachineBasicBlock &MBB,
                                 const AVMInstrInfo &TII) {
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  MachineInstr *Previous = nullptr;
  Register LHS, RHS;
  bool Changed = false;

  for (auto It = MBB.begin(); It != MBB.end();) {
    auto Current = It++;
    MachineInstr &MI = *Current;
    if (MI.isDebugInstr() || MI.isMetaInstruction())
      continue;
    if (isWordCompare(MI)) {
      Register NewLHS = MI.getOperand(0).getReg();
      Register NewRHS = MI.getOperand(1).getReg();
      if (Previous && Previous->getOpcode() == MI.getOpcode() &&
          NewLHS == RHS && NewRHS == LHS) {
        auto Next = It;
        while (Next != MBB.end() && Next->isDebugInstr())
          ++Next;
        if (Next != MBB.end()) {
          unsigned Inverse = reversedCompareCMov(Next->getOpcode());
          if (Inverse &&
              (Inverse == Next->getOpcode() ||
               (Next->getOperand(0).getReg() == LHS &&
                Next->getOperand(2).getReg() == RHS))) {
            Next->setDesc(TII.get(Inverse));
            MBB.erase(Current);
            Changed = true;
            continue;
          }
        }
      }
      Previous = &MI;
      LHS = NewLHS;
      RHS = NewRHS;
      continue;
    }
    if (Previous &&
        (MI.modifiesRegister(AVM::CC, &TRI) ||
         MI.modifiesRegister(LHS, &TRI) ||
         MI.modifiesRegister(RHS, &TRI) || MI.isCall() ||
         MI.hasUnmodeledSideEffects()))
      Previous = nullptr;
  }
  return Changed;
}

// A mask built from bit 1 as (x << 14) >>s 15 selects either all of x or
// zero. Testing bit 1 and using a conditional move is cheaper than the two
// long immediate shifts, provided that the new test cannot change live CC.
static bool selectByBitOne(MachineBasicBlock &MBB, const AVMInstrInfo &TII) {
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end();) {
    auto Move = It++;
    if (Move->getOpcode() != AVM::MOV && Move->getOpcode() != AVM::MOV_RR)
      continue;
    Register Dest = Move->getOperand(0).getReg();
    Register Src = Move->getOperand(1).getReg();
    if (Dest == Src || !AVM::UpperGPR16RegClass.contains(Dest))
      continue;

    auto ShiftLeft = It;
    auto ShiftRight = ShiftLeft == MBB.end() ? MBB.end() : std::next(ShiftLeft);
    auto And = ShiftRight == MBB.end() ? MBB.end() : std::next(ShiftRight);
    if (And == MBB.end() || ShiftLeft->getOpcode() != AVM::LSL16I ||
        ShiftRight->getOpcode() != AVM::ASR16I ||
        (And->getOpcode() != AVM::AND && And->getOpcode() != AVM::AND_RR) ||
        ShiftLeft->getOperand(0).getReg() != Dest ||
        ShiftLeft->getOperand(1).getReg() != Dest ||
        ShiftLeft->getOperand(2).getImm() != 14 ||
        ShiftRight->getOperand(0).getReg() != Dest ||
        ShiftRight->getOperand(1).getReg() != Dest ||
        ShiftRight->getOperand(2).getImm() != 15 ||
        And->getOperand(0).getReg() != Dest ||
        And->getOperand(1).getReg() != Dest ||
        And->getOperand(2).getReg() != Src)
      continue;

    bool CCLive = false;
    bool CCOverwritten = false;
    for (auto Scan = std::next(And); Scan != MBB.end(); ++Scan) {
      if (Scan->readsRegister(AVM::CC, &TRI)) {
        CCLive = true;
        break;
      }
      if (Scan->modifiesRegister(AVM::CC, &TRI)) {
        CCOverwritten = true;
        break;
      }
    }
    if (CCLive || (!CCOverwritten && !MBB.succ_empty()))
      continue;

    DebugLoc DL = Move->getDebugLoc();
    BuildMI(MBB, Move, DL, TII.get(AVM::LDI8), Dest).addImm(2);
    BuildMI(MBB, Move, DL,
            TII.get(AVM::UpperGPR16RegClass.contains(Src) ? AVM::AND
                                                          : AVM::AND_RR),
            Dest)
        .addReg(Dest)
        .addReg(Src);
    BuildMI(MBB, Move, DL, TII.get(AVM::TST8)).addReg(Dest);
    BuildMI(MBB, Move, DL, TII.get(AVM::XOR), Dest)
        .addReg(Dest)
        .addReg(Dest);
    BuildMI(MBB, Move, DL, TII.get(AVM::CMOV_NE), Dest)
        .addReg(Dest)
        .addReg(Src);
    It = std::next(And);
    MBB.erase(And);
    MBB.erase(ShiftRight);
    MBB.erase(ShiftLeft);
    MBB.erase(Move);
    Changed = true;
  }
  return Changed;
}

// Recover a conditional expensive calculation without changing allocation.
// Both outcomes must pay less than the original CMOV sequence. In particular,
// duplicate a bounded return tail rather than adding a merge jump to either
// outcome. The cheap CMOV and its register assignment otherwise stay intact.
static bool branchAroundExpensiveSelect(MachineBasicBlock &MBB,
                                        const AVMInstrInfo &TII) {
  MachineFunction &MF = *MBB.getParent();
  if (MF.getFunction().hasOptSize() ||
      MF.getFunction().hasFnAttribute(Attribute::StrictFP))
    return false;
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  using AVM::AVMCostKind;
  unsigned BranchTaken = AVM::getBranchCycles(AVMCostKind::BrEq16, true);
  unsigned BranchNotTaken = AVM::getBranchCycles(AVMCostKind::BrEq16, false);
  unsigned CopyCycles = AVM::getFixedCycles(AVMCostKind::Mov32Full);
  unsigned CMovTaken = 2 * AVM::getBranchCycles(AVMCostKind::CmovEq, true);
  unsigned CMovNotTaken = 2 * AVM::getBranchCycles(AVMCostKind::CmovEq, false);

  // Appending a return tail cannot lengthen any existing branch. Bound the
  // new branch to the long encoding, whose costs are used above.
  unsigned FunctionBytes = 0;
  for (const MachineBasicBlock &BB : MF)
    for (const MachineInstr &MI : BB)
      FunctionBytes += TII.getInstSizeInBytes(MI);
  if (FunctionBytes + 32 >= INT16_MAX || BranchNotTaken >= CMovNotTaken)
    return false;

  for (auto Op = MBB.begin(); Op != MBB.end(); ++Op) {
    AVM::AVMCycleRange Cycles;
    switch (Op->getOpcode()) {
    case AVM::FADD:
      Cycles = AVM::getCycleRange(AVMCostKind::FAdd);
      break;
    case AVM::FSUB:
      Cycles = AVM::getCycleRange(AVMCostKind::FSub);
      break;
    case AVM::FMUL:
      Cycles = AVM::getCycleRange(AVMCostKind::FMul);
      break;
    case AVM::FDIV:
      Cycles = AVM::getCycleRange(AVMCostKind::FDiv);
      break;
    default:
      continue; // Other operations need a validated minimum-cycle estimate.
    }
    // Use the instruction timing model, not an IR opcode or source-function
    // name. Currently FDIV is the only native pair operation above this bound.
    if (Op->isMetaInstruction() || Op->isDebugInstr() ||
        Op->getNumExplicitDefs() != 1 || Op->mayLoadOrStore() ||
        Op->isCall() || Op->isTerminator() || Op->isInlineAsm() ||
        Op->hasUnmodeledSideEffects() || Op->modifiesRegister(AVM::CC, &TRI) ||
        Cycles.Typical <= 2 * BranchTaken + CopyCycles)
      continue;
    Register NativeDest = Op->getOperand(0).getReg();
    Register Dest = NativeDest;
    if (!AVM::GPR32RegClass.contains(Dest))
      continue;
    if (BranchTaken + CopyCycles >= Cycles.Minimum + CMovTaken)
      continue;

    auto Test = std::next(Op);
    // Fixed q2 results may be copied to the selected value's allocated pair
    // before a condition reload reuses q2. Keep that copy on the divide path.
    if (Test != MBB.end() && Test->getOpcode() == AVM::MOV32_F2 &&
        Test->getOperand(1).getReg() == NativeDest &&
        AVM::GPR32RegClass.contains(Test->getOperand(0).getReg())) {
      Dest = Test->getOperand(0).getReg();
      ++Test;
    }
    MachineInstr *ConditionLoad = nullptr;
    if (Test != MBB.end() && isWordStackLoad(*Test)) {
      ConditionLoad = &*Test;
      ++Test;
    }
    if (Test == MBB.end() ||
        (Test->getOpcode() != AVM::TST8 && Test->getOpcode() != AVM::TST16) ||
        Test->readsRegister(Dest, &TRI))
      continue;
    auto Low = std::next(Test);
    auto High = Low == MBB.end() ? MBB.end() : std::next(Low);
    if (High == MBB.end())
      continue;
    unsigned Condition = 0;
    while (Condition < 6 && Low->getOpcode() != CMovOpcodes[Condition])
      ++Condition;
    if (Condition == 6 || High->getOpcode() != Low->getOpcode() ||
        Low->getOperand(0).getReg() != TRI.getSubReg(Dest, AVM::sub_lo16) ||
        High->getOperand(0).getReg() != TRI.getSubReg(Dest, AVM::sub_hi16) ||
        Low->getOperand(1).getReg() != Low->getOperand(0).getReg() ||
        High->getOperand(1).getReg() != High->getOperand(0).getReg())
      continue;
    Register Source = TRI.getMatchingSuperReg(Low->getOperand(2).getReg(),
                                               AVM::sub_lo16,
                                               &AVM::GPR32RegClass);
    if (!Source || High->getOperand(2).getReg() !=
                       TRI.getSubReg(Source, AVM::sub_hi16) ||
        TRI.regsOverlap(Source, Dest))
      continue;

    MachineInstr *OperandCopy = nullptr;
    bool BypassKeepsInput = false;
    Register ConditionReg;
    if (ConditionLoad) {
      Register Loaded = ConditionLoad->getOperand(0).getReg();
      if (TRI.regsOverlap(Source, Loaded) ||
          Test->getOperand(0).getReg() != Loaded ||
          ConditionLoad->hasOrderedMemoryRef())
        continue;
      if (Op->readsRegister(Loaded, &TRI) ||
          Op->modifiesRegister(Loaded, &TRI)) {
        // A stacked condition may reuse the divisor register after FDIV.
        // Reuse the result's low word before its existing operand copy instead.
        // This needs no scratch register or spill, and the cost check includes
        // the more expensive full-register load encoding when necessary.
        if (Op == MBB.begin() || FunctionBytes + 32 >= 128)
          continue;
        auto Copy = std::prev(Op);
        if (Copy->getOpcode() != AVM::MOV32_F2)
          continue;
        bool Setup = Copy->getOperand(0).getReg() == NativeDest &&
                     Copy->getOperand(1).getReg() == Source;
        // Fixed FF allocation preserves a live q2 input by copying it OUT
        // before the operation. Its saved pair can hold the condition until
        // the test, then the existing copy restores that pair before branching.
        // Keep the copy on both paths: later selects may still read it. The
        // bypass retains the original input in q2 without clobbering operands.
        BypassKeepsInput = Copy->getOperand(0).getReg() == Source &&
                           Copy->getOperand(1).getReg() == NativeDest;
        if (!Setup && !BypassKeepsInput)
          continue;
        unsigned LoadPenalty = AVM::getFixedCycles(AVMCostKind::LdSp16Cold) -
                               TII.getInstrLatency(nullptr, *ConditionLoad);
        if (AVM::getBranchCycles(AVMCostKind::BrEq8, false) + LoadPenalty >=
            CMovNotTaken)
          continue;
        OperandCopy = &*Copy;
        ConditionReg = TRI.getSubReg(BypassKeepsInput ? Source : NativeDest,
                                      AVM::sub_lo16);
      }
    }

    SmallVector<const MachineInstr *, 8> Tail;
    MachineBasicBlock *BB = &MBB;
    auto It = std::next(High);
    unsigned Bytes = 0;
    unsigned Instructions = 0;
    bool HasReturn = false;
    for (unsigned Blocks = 0; Blocks != 2 && !HasReturn; ++Blocks) {
      for (; It != BB->end(); ++It) {
        if (It->isDebugInstr())
          continue;
        if (It->isCFIInstruction()) {
          auto Kind = MF.getFrameInstructions()[It->getOperand(0).getCFIIndex()]
                          .getOperation();
          if (Kind == MCCFIInstruction::OpRememberState ||
              Kind == MCCFIInstruction::OpRestoreState)
            break;
          Tail.push_back(&*It);
          continue;
        }
        if (It->isMetaInstruction() || It->isCall() || It->isBranch() ||
            It->isInlineAsm() || It->isNotDuplicable())
          break;
        Bytes += TII.getInstSizeInBytes(*It);
        // A fixed q2/q3 operand copy expands into two compact word MOVs.
        // Count that pair as one copy for the existing bounded return tail;
        // the byte bound still applies to every emitted instruction.
        bool SecondHalf = false;
        if (It->getOpcode() == AVM::MOV && !Tail.empty() &&
            Tail.back()->getOpcode() == AVM::MOV) {
          const MachineInstr &Lo = *Tail.back();
          Register D = TRI.getMatchingSuperReg(Lo.getOperand(0).getReg(),
                                               AVM::sub_lo16, &AVM::GPR32RegClass);
          Register S = TRI.getMatchingSuperReg(Lo.getOperand(1).getReg(),
                                               AVM::sub_lo16, &AVM::GPR32RegClass);
          SecondHalf = D && S &&
              It->getOperand(0).getReg() == TRI.getSubReg(D, AVM::sub_hi16) &&
              It->getOperand(1).getReg() == TRI.getSubReg(S, AVM::sub_hi16);
        }
        Instructions += !SecondHalf;
        Tail.push_back(&*It);
        HasReturn = It->isReturn();
        if (HasReturn || Bytes > 16 || Instructions > 8)
          break;
      }
      if (HasReturn || It != BB->end() || BB->succ_size() != 1 ||
          BB->getNextNode() != *BB->succ_begin())
        break;
      BB = *BB->succ_begin();
      It = BB->begin();
    }
    if (!HasReturn || Bytes > 16 || Instructions > 8)
      continue;

    DebugLoc DL = Op->getDebugLoc();
    auto *Divide = MF.CreateMachineBasicBlock(MBB.getBasicBlock());
    auto *Bypass = MF.CreateMachineBasicBlock(MBB.getBasicBlock());
    MF.insert(std::next(MBB.getIterator()), Divide);
    MF.push_back(Bypass);
    // The copied epilogue starts with the unwind state from before the
    // original epilogue, rather than the state after its final register pop.
    if (llvm::any_of(Tail, [](const MachineInstr *MI) {
          return MI->isCFIInstruction();
        })) {
      auto *First = const_cast<MachineInstr *>(Tail.front());
      unsigned Remember = MF.addFrameInst(
          MCCFIInstruction::createRememberState(nullptr));
      unsigned Restore = MF.addFrameInst(
          MCCFIInstruction::createRestoreState(nullptr));
      BuildMI(*First->getParent(), First, DL, TII.get(TargetOpcode::CFI_INSTRUCTION))
          .addCFIIndex(Remember);
      BuildMI(*Bypass, Bypass->end(), DL, TII.get(TargetOpcode::CFI_INSTRUCTION))
          .addCFIIndex(Restore);
    }
    // Pseudo expansion has already run. q2 <-> q3 needs two compact word
    // moves; the native MOV32 encoding requires at least one of q0/q1.
    Register BypassSource = BypassKeepsInput ? NativeDest : Source;
    if (Dest == BypassSource) {
      // q2 still holds the complete original input.
    } else if (AVM::UpperGPR32RegClass.contains(Dest, BypassSource)) {
      BuildMI(*Bypass, Bypass->end(), DL, TII.get(AVM::MOV),
              TRI.getSubReg(Dest, AVM::sub_lo16))
          .addReg(TRI.getSubReg(BypassSource, AVM::sub_lo16));
      BuildMI(*Bypass, Bypass->end(), DL, TII.get(AVM::MOV),
              TRI.getSubReg(Dest, AVM::sub_hi16))
          .addReg(TRI.getSubReg(BypassSource, AVM::sub_hi16));
    } else {
      BuildMI(*Bypass, Bypass->end(), DL, TII.get(AVM::MOV32_F2), Dest)
          .addReg(BypassSource);
    }
    for (const MachineInstr *MI : Tail)
      Bypass->insert(Bypass->end(), MF.CloneMachineInstr(MI));
    auto Setup = OperandCopy ? OperandCopy->getIterator() : Op;
    auto Split = BypassKeepsInput ? Op : Setup;
    if (ConditionLoad) {
      if (ConditionReg) {
        ConditionLoad->setDesc(TII.get(AVM::LDSP16));
        ConditionLoad->getOperand(0).setReg(ConditionReg);
        Test->getOperand(0).setReg(ConditionReg);
      }
      MBB.splice(Setup, &MBB, ConditionLoad->getIterator());
    }
    MBB.splice(Setup, &MBB, Test);
    Divide->splice(Divide->end(), &MBB, Split, MBB.end());
    Low->eraseFromParent();
    High->eraseFromParent();
    Divide->transferSuccessorsAndUpdatePHIs(&MBB);
    MBB.addSuccessor(Divide);
    MBB.addSuccessor(Bypass);
    BuildMI(MBB, MBB.end(), DL, TII.get(BranchOpcodes[Condition]))
        .addMBB(Bypass);
    return true;
  }
  return false;
}

class AVMLatePeephole final : public MachineFunctionPass {
public:
  static char ID;
  AVMLatePeephole() : MachineFunctionPass(ID) {}

  StringRef getPassName() const override { return PASS_NAME; }

  bool runOnMachineFunction(MachineFunction &MF) override {
    const AVMInstrInfo &TII = *MF.getSubtarget<AVMSubtarget>().getInstrInfo();
    bool Changed = false;
    for (MachineBasicBlock &MBB : MF) {
      Changed |= materializePairConstantsInUpperRegisters(MBB, TII);
      Changed |= combineColdLeftShifts(MBB, TII);
      Changed |= removeRedundantStackReloads(MBB, TII.getRegisterInfo());
      Changed |= reuseReversedCompare(MBB, TII);
      if (!MF.getFunction().hasOptSize())
        Changed |= selectByBitOne(MBB, TII);
      Changed |= reuseBooleanCompareFlags(MBB, TII);
    }
    bool ChangedCopies = false;
    for (MachineBasicBlock &MBB : MF)
      ChangedCopies |=
          removeCopiesFromSinglePredecessors(MBB, TII.getRegisterInfo());
    if (ChangedCopies) {
      recomputeCanonicalLiveIns(MF, TII.getRegisterInfo());
      Changed = true;
    }
    AVMRegisterRange Ranges(MF, TII);
    for (MachineBasicBlock &MBB : MF) {
      Changed |= cleanRegisterAndStackValues(MBB, TII, Ranges);
      Changed |= forwardCompareCopies(MBB, TII);
      Changed |= retargetImmediateCopies(MBB, TII);
      Changed |= materializeBitwiseConstantsInUpperRegisters(MBB, TII);
    }
    SmallVector<MachineBasicBlock *, 16> Blocks;
    for (MachineBasicBlock &MBB : MF)
      Blocks.push_back(&MBB);
    bool ChangedCFG = false;
    for (MachineBasicBlock *MBB : Blocks)
      if (branchAroundExpensiveSelect(*MBB, TII)) {
        ChangedCFG = true;
        break; // Bound code growth and the number of copied unwind states.
      }
    if (ChangedCFG) {
      Blocks.clear();
      for (MachineBasicBlock &MBB : MF) {
        Blocks.push_back(&MBB);
        for (MachineInstr &MI : MBB)
          for (MachineOperand &MO : MI.operands())
            if (MO.isReg() && MO.isUse())
              MO.setIsKill(false);
      }
      recomputeCanonicalLiveIns(MF, TII.getRegisterInfo());
    }
    Changed |= ChangedCFG;
    return Changed;
  }
};

} // namespace

char AVMLatePeephole::ID = 0;

INITIALIZE_PASS(AVMLatePeephole, DEBUG_TYPE, PASS_NAME, false, false)

FunctionPass *llvm::createAVMLatePeepholePass() {
  return new AVMLatePeephole();
}
