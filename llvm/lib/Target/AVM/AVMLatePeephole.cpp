//===- AVMLatePeephole.cpp - Physical-register AVM cleanups ---------------===//

#include "AVMLatePeephole.h"
#include "AVM.h"
#include "AVMCostModel.h"
#include "AVMInstrInfo.h"
#include "AVMRegisterRange.h"
#include "AVMSubtarget.h"
#include "AVMTargetObjectFile.h"
#include "MCTargetDesc/AVMConditionOpcodes.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/LiveRegUnits.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunctionPass.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/InitializePasses.h"
#include "llvm/Support/MathExtras.h"
#include <initializer_list>
#include <iterator>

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

static bool sameStackOffset(const MachineInstr &Store,
                            const MachineInstr &Other, bool IsLoad) {
  unsigned OtherOffset = IsLoad ? 1 : 0;
  return Store.getOperand(0).isImm() && Other.getOperand(OtherOffset).isImm() &&
         Store.getOperand(0).getImm() == Other.getOperand(OtherOffset).getImm();
}

static bool removeRedundantStackReloads(MachineBasicBlock &MBB,
                                        const AVMRegisterInfo &TRI) {
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end();) {
    auto Store = It++;
    if (!AVM::isWordStackStore(*Store) || Store->hasOrderedMemoryRef())
      continue;
    auto Load = It;
    while (Load != MBB.end() && Load->isDebugInstr())
      ++Load;
    if (Load == MBB.end() || !AVM::isWordStackLoad(*Load) ||
        Load->hasOrderedMemoryRef() || !sameStackOffset(*Store, *Load, true) ||
        Store->getOperand(1).getReg() != Load->getOperand(0).getReg())
      continue;

    // The reload recreates the same register value. The first store is also
    // dead if another store replaces it before any operation can observe it.
    bool Overwritten = false;
    for (auto Scan = std::next(Load); Scan != MBB.end(); ++Scan) {
      if (Scan->isDebugInstr())
        continue;
      if (AVM::isWordStackStore(*Scan) && !Scan->hasOrderedMemoryRef() &&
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
      // Keep the saved value for other readers, but extend its register
      // lifetime past the store if register allocation marked that use as a
      // kill.
      Store->getOperand(1).setIsKill(false);
    Changed = true;
  }
  return Changed;
}

// A compact XOR beats NOT16 when its mask is already available. Fold only
// when the mask materialization can disappear. Waiting until after allocation
// also preserves the allocator's freedom to commute the two-address XOR.
static bool foldWordComplements(MachineBasicBlock &MBB,
                                const AVMInstrInfo &TII) {
  if (!MBB.getParent()->getRegInfo().tracksLiveness())
    return false;
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  LivePhysRegs Live(TRI);
  Live.addLiveOuts(MBB);
  bool Changed = false;
  for (auto It = MBB.end(); It != MBB.begin();) {
    MachineInstr &MI = *--It;
    if (It != MBB.begin() &&
        (MI.getOpcode() == AVM::XOR || MI.getOpcode() == AVM::XOR_RR) &&
        !MI.isBundled() && MI.getNumOperands() == 3 &&
        !MI.getOperand(1).isUndef() && !MI.getOperand(2).isUndef()) {
      MachineInstr &Mask = *std::prev(It);
      Register Dest = MI.getOperand(0).getReg();
      Register Src = MI.getOperand(2).getReg();
      if ((Mask.getOpcode() == AVM::LDI16 ||
           Mask.getOpcode() == AVM::COLDLDI16) &&
          !Mask.isBundled() && !Mask.peekDebugInstrNum() &&
          Mask.getNumOperands() == 2 && Mask.getOperand(1).isImm() &&
          uint16_t(Mask.getOperand(1).getImm()) == UINT16_MAX && Dest != Src &&
          Dest == MI.getOperand(1).getReg()) {
        Register Reg = Mask.getOperand(0).getReg();
        if (Reg == Dest || (Reg == Src && !Live.contains(Src))) {
          if (Reg == Dest) {
            // The XOR consumed the mask in its tied operand. Copy the input
            // there instead, leaving the original source available.
            Mask.setDesc(TII.get(AVM::UpperGPR16RegClass.contains(Dest, Src)
                                     ? AVM::MOV
                                     : AVM::MOV_RR));
            Mask.getOperand(1).ChangeToRegister(Src, false);
            Mask.getOperand(1).setIsKill(MI.getOperand(2).isKill());
          }
          // Machine DCE removes the unused immediate in the other case.
          MI.removeOperand(2);
          MI.setDesc(TII.get(AVM::NOT16));
          Changed = true;
        }
      }
    }
    Live.stepBackward(MI);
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
        Valid = Def.getNumOperands() == 3 && Def.getOperand(1).isReg() &&
                Def.getOperand(2).isReg() &&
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
         MI.getNumOperands() == 2 && !MI.isBundled() &&
         !MI.getOperand(1).isUndef();
}

static bool isAddressOffset(const MachineInstr &MI, Register Dest) {
  return (MI.getOpcode() == AVM::ADDIS8 || MI.getOpcode() == AVM::COLDADDIS8) &&
         !MI.isBundled() && MI.getNumOperands() == 3 &&
         MI.getOperand(0).getReg() == Dest &&
         MI.getOperand(1).getReg() == Dest && !MI.getOperand(1).isUndef() &&
         MI.getOperand(2).isImm();
}

// A fallthrough block can repeat a copy or a base plus offset already
// computed on its only incoming edge. Stop at joins, cycles, calls and every
// overlapping def. The intervening memory accesses stay in their original
// order.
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
    bool RemoveOffset = false;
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
        if (isPlainPhysicalCopy(MI) && ((MI.getOperand(0).getReg() == Dest &&
                                         MI.getOperand(1).getReg() == Source) ||
                                        (MI.getOperand(0).getReg() == Source &&
                                         MI.getOperand(1).getReg() == Dest))) {
          Proven = true;
          break;
        }
        // For an offset address the earlier copy must have the same direction.
        // A reversed copy would have updated the base instead.
        if (Scan != Block->begin() && It != MBB.end() &&
            isAddressOffset(MI, Dest) && isAddressOffset(*It, Dest) &&
            MI.getOperand(2).getImm() == It->getOperand(2).getImm()) {
          MachineInstr &Base = *std::prev(Scan);
          if (isPlainPhysicalCopy(Base) &&
              Base.getOperand(0).getReg() == Dest &&
              Base.getOperand(1).getReg() == Source) {
            Instructions.push_back(&Base);
            RemoveOffset = Proven = true;
            break;
          }
        }
        // modifiesRegister also checks aliases and register-mask clobbers.
        if (MI.modifiesRegister(Dest, &TRI) ||
            MI.modifiesRegister(Source, &TRI)) {
          Clobbered = true;
          break;
        }
      }
      if (Proven || Clobbered || !Budget || Block->isEntryBlock() ||
          Block->pred_size() != 1 || Block->hasAddressTaken() ||
          Block->isEHPad())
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
    if (RemoveOffset)
      It = MBB.erase(It);
    Copy.eraseFromParent();
    Changed = true;
  }
  return Changed;
}

// AS0 includes a flash window, where a displaced load can be faster than
// postincrement. Only use the SRAM timings for objects with known storage.
static bool isSRAMLoad(const MachineInstr &MI) {
  if (!MI.hasOneMemOperand() || MI.hasOrderedMemoryRef())
    return false;
  const MachineMemOperand *MMO = *MI.memoperands_begin();
  return MMO->getValue() && AVMTargetObjectFile::isKnownSRAM(MMO->getValue());
}

// A sliding byte window reads B through B+N-1, then advances B by one.
// Walk it using N-1 postincrements and a final plain load. Each displaced
// SRAM load replaced this way saves five cycles and one byte. The final
// load recovers the compact encoding of the original first load.
static bool foldByteWindows(MachineBasicBlock &MBB, const AVMInstrInfo &TII) {
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end();) {
    MachineInstr &First = *It++;
    if (First.getOpcode() != AVM::LD8U || First.isBundled() ||
        First.getNumOperands() != 2 || First.getOperand(1).isUndef())
      continue;
    Register Base = First.getOperand(1).getReg();
    if (First.getOperand(0).getReg() == Base || !isSRAMLoad(First))
      continue;

    SmallVector<MachineInstr *, 16> Loads{&First};
    auto End = It;
    for (; End != MBB.end(); ++End) {
      if (End->isBundled() || End->isCall() || End->isInlineAsm() ||
          End->isTerminator() || End->hasUnmodeledSideEffects())
        break;
      if (End->modifiesRegister(Base, &TRI))
        break;
      if (!End->readsRegister(Base, &TRI))
        continue;
      if (End->getOpcode() != AVM::DPLD8U || End->getNumOperands() != 3 ||
          End->getOperand(1).getReg() != Base ||
          !AVM::UpperGPR16RegClass.contains(End->getOperand(0).getReg()) ||
          !End->getOperand(2).isImm() ||
          End->getOperand(2).getImm() != int64_t(Loads.size()) ||
          !isSRAMLoad(*End))
        break;
      Loads.push_back(&*End);
    }
    int64_t Adjustment = 2 - int64_t(Loads.size());
    if (Loads.size() < 2 || !isInt<8>(Adjustment) || End == MBB.end() ||
        End->isBundled() || End->getOpcode() != AVM::INC16 ||
        End->getNumOperands() != 2 || End->getOperand(0).getReg() != Base ||
        End->getOperand(1).getReg() != Base || End->getOperand(1).isUndef())
      continue;

    // Keep each load at its original position, including its memory metadata.
    for (MachineInstr *Load : Loads) {
      bool Last = Load == Loads.back();
      auto MIB = BuildMI(MBB, Load, Load->getDebugLoc(),
                         TII.get(Last ? AVM::LD8U : AVM::F7LD8U_POST));
      MIB.add(Load->getOperand(0));
      if (!Last) {
        MIB->getOperand(0).setIsEarlyClobber();
        MIB.addDef(Base);
      }
      MIB.addReg(Base).cloneMemRefs(*Load).setMIFlags(Load->getFlags());
      Load->eraseFromParent();
    }
    if (Adjustment) {
      End->setDesc(TII.get(AVM::ADDIS8));
      End->addOperand(MachineOperand::CreateImm(Adjustment));
      It = std::next(End);
    } else {
      It = MBB.erase(End);
    }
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
    while (End != MBB.end() && Count != 3 && End->getOpcode() == AVM::LSL16_1 &&
           !End->isBundled() && End->getOperand(0).getReg() == Dest &&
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
static bool
materializeBitwiseConstantsInUpperRegisters(MachineBasicBlock &MBB,
                                            const AVMInstrInfo &TII) {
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
    if (User == MBB.end() || User->isBundled() || User->getNumOperands() != 3)
      continue;
    unsigned Compact;
    switch (User->getOpcode()) {
    case AVM::AND_RR:
      Compact = AVM::AND;
      break;
    case AVM::OR_RR:
      Compact = AVM::OR;
      break;
    case AVM::XOR_RR:
      Compact = AVM::XOR;
      break;
    default:
      continue;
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
    It->setDesc(
        TII.get(It->getOpcode() == AVM::COLDLDI8 ? AVM::LDI8 : AVM::LDI16));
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
        if (Copy == MI.getIterator() || Copy->isBundled() ||
            (Copy->getOpcode() != AVM::MOV &&
             Copy->getOpcode() != AVM::MOV_RR) ||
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

static bool isWordUse(const MachineOperand &MO) {
  return MO.isReg() && !MO.isUndef() && !MO.getSubReg() &&
         AVM::GPR16RegClass.contains(MO.getReg());
}

static bool canReplaceLateInstruction(const MachineInstr &MI) {
  return !MI.isBundled() && !MI.isNotDuplicable() && !MI.peekDebugInstrNum() &&
         !MI.getFlag(MachineInstr::NoMerge) &&
         !MI.getFlag(MachineInstr::FrameSetup) &&
         !MI.getFlag(MachineInstr::FrameDestroy);
}

// Match the flag-only use after allocation. The compact upper byte sequence
// can be faster than TESTAND8, while the full-register AND generally loses.
static bool foldMaskTest(MachineBasicBlock &MBB,
                         MachineBasicBlock::iterator Test,
                         const AVMInstrInfo &TII, const LiveRegUnits &Live) {
  const auto &TRI = TII.getRegisterInfo();
  bool Byte =
      Test->getOpcode() == AVM::TST8 || Test->getOpcode() == AVM::TST8_SHORT;
  if ((!Byte && Test->getOpcode() != AVM::TST16) ||
      !canReplaceLateInstruction(*Test) || Test->getNumOperands() != 2 ||
      !isWordUse(Test->getOperand(0)))
    return false;

  Register Dest = Test->getOperand(0).getReg();
  if (!Live.available(Dest))
    return false;

  bool CanSetFlagsEarly = true;
  auto And = Test;
  while (And != MBB.begin()) {
    --And;
    if (And->isBundled() || And->isPosition() || And->isTerminator() ||
        And->isCall() || And->isInlineAsm() || And->hasUnmodeledSideEffects())
      return false;
    if (And->modifiesRegister(Dest, &TRI))
      break;
    if (And->readsRegister(Dest, &TRI))
      return false;
    CanSetFlagsEarly &= !And->readsRegister(AVM::CC, &TRI) &&
                        !And->modifiesRegister(AVM::CC, &TRI) &&
                        !And->modifiesRegister(AVM::SP, &TRI);
  }

  if ((And->getOpcode() != AVM::AND && And->getOpcode() != AVM::AND_RR) ||
      !canReplaceLateInstruction(*And) || And->getNumOperands() != 3 ||
      And->getOperand(0).getReg() != Dest || !isWordUse(And->getOperand(1)) ||
      And->getOperand(1).getReg() != Dest || !isWordUse(And->getOperand(2)))
    return false;

  auto ClobberedBeforeTest = [&](Register Reg) {
    return llvm::any_of(
        make_range(std::next(And), Test),
        [&](const MachineInstr &MI) { return MI.modifiesRegister(Reg, &TRI); });
  };
  Register Left = Dest;
  Register Right = And->getOperand(2).getReg();
  bool SetFlagsEarly = ClobberedBeforeTest(Right);
  if (SetFlagsEarly && !CanSetFlagsEarly)
    return false;

  // Allocation may first copy one operand into the destructive AND's
  // destination. Forward that operand if we can remove the copy as well.
  auto Copy = And;
  while (Copy != MBB.begin()) {
    --Copy;
    if (!Copy->isDebugInstr() || Copy->readsRegister(Dest, &TRI))
      break;
  }
  bool DropCopy =
      (Copy->getOpcode() == AVM::MOV || Copy->getOpcode() == AVM::MOV_RR) &&
      canReplaceLateInstruction(*Copy) && Copy->getNumOperands() == 2 &&
      Copy->getOperand(0).getReg() == Dest && isWordUse(Copy->getOperand(1));
  if (DropCopy) {
    Register Donor = Copy->getOperand(1).getReg();
    bool DonorClobbered = ClobberedBeforeTest(Donor);
    DropCopy = !DonorClobbered || CanSetFlagsEarly;
    if (DropCopy) {
      Left = Donor;
      if (Right == Dest)
        Right = Donor;
      SetFlagsEarly |= DonorClobbered;
    }
  }

  unsigned Opcode = Byte ? AVM::TESTAND8 : AVM::TESTAND16;
  AVM::AVMCostKind Cost = AVM::AVMCostKind::TestAnd;
  if (Left == Right) {
    if (Byte && AVM::UpperGPR16RegClass.contains(Left)) {
      Opcode = AVM::TST8_SHORT;
      Cost = AVM::AVMCostKind::Tst8Upper;
    } else {
      Opcode = Byte ? AVM::TST8 : AVM::TST16;
      Cost = Byte ? AVM::AVMCostKind::Tst8 : AVM::AVMCostKind::Tst16;
    }
  }
  unsigned OldCycles =
      TII.getInstrLatency(nullptr, *And) + TII.getInstrLatency(nullptr, *Test);
  if (DropCopy)
    OldCycles += TII.getInstrLatency(nullptr, *Copy);
  // Each replacement is at most two bytes, and removes at least two
  // instructions. Keep the original whenever it executes faster.
  if (AVM::getFixedCycles(Cost) > OldCycles)
    return false;

  auto NewTest = BuildMI(MBB, SetFlagsEarly ? And : Test, Test->getDebugLoc(),
                         TII.get(Opcode))
                     .addReg(Left)
                     .setMIFlags(Test->getFlags());
  if (Left != Right)
    NewTest.addReg(Right);
  if (DropCopy)
    MBB.erase(Copy);
  MBB.erase(And);
  MBB.erase(Test);
  return true;
}

static bool foldMaskTests(MachineBasicBlock &MBB, const AVMInstrInfo &TII) {
  if (!MBB.getParent()->getRegInfo().tracksLiveness())
    return false;
  LiveRegUnits Live(TII.getRegisterInfo());
  Live.addLiveOuts(MBB);
  bool Changed = false;
  for (auto End = MBB.end(); End != MBB.begin();) {
    auto It = std::prev(End);
    if (foldMaskTest(MBB, It, TII, Live)) {
      Changed = true;
      continue; // Walk the rewritten range with the same live-out set.
    }
    if (It->isDebugInstr()) {
      for (const MachineOperand &MO : It->operands())
        if (MO.isReg() && MO.getReg().isPhysical())
          Live.addReg(MO.getReg());
    } else {
      Live.stepBackward(*It);
    }
    End = It;
  }
  if (Changed)
    recomputeLivenessFlags(MBB);
  return Changed;
}

static unsigned booleanFlagsConsumer(unsigned Opcode,
                                     AVMCC::CondCode Condition) {
  for (auto Field :
       {&AVM::ConditionOpcodes::CMov, &AVM::ConditionOpcodes::RelaxBranch,
        &AVM::ConditionOpcodes::CSet}) {
    if (Opcode == AVM::Conditions[AVMCC::EQ].*Field)
      return AVM::Conditions[AVMCC::inverse(Condition)].*Field;
    if (Opcode == AVM::Conditions[AVMCC::NE].*Field)
      return AVM::Conditions[Condition].*Field;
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
    const AVM::ConditionOpcodes *Condition = nullptr;
    while (Set != MBB.begin()) {
      --Set;
      if (Set->isMetaInstruction())
        continue;
      if (Set->isCall() || Set->isInlineAsm() ||
          Set->hasUnmodeledSideEffects() ||
          Set->modifiesRegister(AVM::CC, &TRI))
        break;
      if (Set->modifiesRegister(Bool, &TRI)) {
        if (Set->getOperand(0).isReg() && Set->getOperand(0).getReg() == Bool)
          Condition = AVM::findCondition(Set->getOpcode(),
                                         &AVM::ConditionOpcodes::CSet);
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
        unsigned Opcode =
            booleanFlagsConsumer(End->getOpcode(), Condition->Code);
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
    BuildMI(
        MBB, Move, DL,
        TII.get(AVM::UpperGPR16RegClass.contains(Src) ? AVM::AND : AVM::AND_RR),
        Dest)
        .addReg(Dest)
        .addReg(Src);
    BuildMI(MBB, Move, DL, TII.get(AVM::TST8)).addReg(Dest);
    BuildMI(MBB, Move, DL, TII.get(AVM::XOR), Dest).addReg(Dest).addReg(Dest);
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

static bool isFoldableWordAdd(const MachineInstr &MI) {
  return (MI.getOpcode() == AVM::ADD || MI.getOpcode() == AVM::ADD_RR) &&
         canReplaceLateInstruction(MI) && MI.getNumOperands() == 3 &&
         isWordUse(MI.getOperand(1)) && isWordUse(MI.getOperand(2)) &&
         MI.getOperand(0).getReg() == MI.getOperand(1).getReg();
}

static bool isProfitableWordFold(const AVMInstrInfo &TII, unsigned Opcode,
                                 AVM::AVMCostKind Cost,
                                 const MachineInstr &First,
                                 const MachineInstr &Second) {
  return TII.get(Opcode).getSize() <
             TII.getInstSizeInBytes(First) + TII.getInstSizeInBytes(Second) &&
         AVM::getFixedCycles(Cost) < TII.getInstrLatency(nullptr, First) +
                                         TII.getInstrLatency(nullptr, Second);
}

static bool foldThreeRegisterAdds(MachineBasicBlock &MBB,
                                  const AVMInstrInfo &TII) {
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end();) {
    auto Copy = It++;
    if (Copy->getOpcode() != AVM::MOV_RR || !canReplaceLateInstruction(*Copy) ||
        Copy->getNumOperands() != 2 || !isWordUse(Copy->getOperand(1)) ||
        It == MBB.end() || !isFoldableWordAdd(*It))
      continue;
    Register Dest = Copy->getOperand(0).getReg();
    Register Left = Copy->getOperand(1).getReg();
    Register Right = It->getOperand(2).getReg();
    const auto &Upper = AVM::UpperGPR16RegClass;
    if (It->getOperand(0).getReg() != Dest || !Upper.contains(Dest) ||
        Upper.contains(Left) || Upper.contains(Right) ||
        !isProfitableWordFold(TII, AVM::ADD3, AVM::AVMCostKind::Add3, *Copy,
                              *It))
      continue;

    // The copy feeds the tied destination. Both lower inputs and CC retain
    // their values, and no instruction can observe the copied intermediate.
    BuildMI(MBB, Copy, MIMetadata(*It), TII.get(AVM::ADD3))
        .add(It->getOperand(0))
        .addReg(Left)
        .addReg(Right)
        .setMIFlags(It->getFlags());
    It = MBB.erase(Copy, std::next(It));
    Changed = true;
  }
  return Changed;
}

static MachineInstr *tryFoldIndexedStackAddress(MachineBasicBlock &MBB,
                                                MachineBasicBlock::iterator Add,
                                                const AVMInstrInfo &TII,
                                                const LivePhysRegs &Live) {
  if (Add == MBB.begin() || !isFoldableWordAdd(*Add))
    return nullptr;
  auto Lea = std::prev(Add);
  if (Lea->getOpcode() != AVM::LEASP || !canReplaceLateInstruction(*Lea) ||
      Lea->getNumOperands() != 3 || !Lea->getOperand(1).isImm() ||
      !isUInt<8>(Lea->getOperand(1).getImm()) ||
      !isProfitableWordFold(TII, AVM::LEASP_INDEX, AVM::AVMCostKind::LeaSPIndex,
                            *Lea, *Add))
    return nullptr;

  Register Base = Lea->getOperand(0).getReg();
  Register Dest = Add->getOperand(0).getReg();
  Register Other = Add->getOperand(2).getReg();
  Register Index = Other;
  if (Base == Dest) {
    // Adding the base to itself uses the computed SP address twice.
    if (Base == Other)
      return nullptr;
  } else {
    // ADD may have kept the old index in its tied destination. Removing LEASP
    // then requires the separate base to be dead, including aliasing uses.
    const auto &MRI = MBB.getParent()->getRegInfo();
    if (Base != Other || !Live.available(MRI, Base))
      return nullptr;
    const auto &TRI = TII.getRegisterInfo();
    for (MCRegAliasIterator Alias(Base, &TRI, true); Alias.isValid(); ++Alias)
      if (any_of(MRI.use_operands(*Alias), [](const MachineOperand &MO) {
            return MO.getParent()->isDebugInstr();
          }))
        return nullptr;
    Index = Dest;
  }

  MachineInstr *Indexed =
      BuildMI(MBB, Lea, MIMetadata(*Add), TII.get(AVM::LEASP_INDEX))
          .add(Add->getOperand(0))
          .addReg(Index)
          .addImm(Lea->getOperand(1).getImm())
          .setMIFlags(Add->getFlags());
  MBB.erase(Lea, std::next(Add));
  return Indexed;
}

static bool foldIndexedStackAddresses(MachineBasicBlock &MBB,
                                      const AVMInstrInfo &TII) {
  if (!MBB.getParent()->getRegInfo().tracksLiveness())
    return false;
  LivePhysRegs Live(TII.getRegisterInfo());
  Live.addLiveOuts(MBB);
  bool Changed = false;
  for (auto It = MBB.end(); It != MBB.begin();) {
    --It;
    if (MachineInstr *Indexed =
            tryFoldIndexedStackAddress(MBB, It, TII, Live)) {
      It = Indexed->getIterator();
      Changed = true;
    }
    Live.stepBackward(*It);
  }
  return Changed;
}

// A duplicated epilogue can extend physical register lifetimes across the
// split. Rebuild live-ins once, after the final CFG change.
static bool optimizeReturnSelect(MachineFunction &MF, const AVMInstrInfo &TII) {
  for (MachineBasicBlock &MBB : MF) {
    if (!AVM::branchAroundExpensiveSelect(MBB, TII))
      continue;
    for (MachineBasicBlock &Block : MF)
      for (MachineInstr &MI : Block)
        for (MachineOperand &MO : MI.operands())
          if (MO.isReg() && MO.isUse())
            MO.setIsKill(false);
    recomputeCanonicalLiveIns(MF, TII.getRegisterInfo());
    // Bound code growth and the number of copied unwind states to one split.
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
      if (!MF.getFunction().hasOptSize())
        Changed |= selectByBitOne(MBB, TII);
      Changed |= reuseBooleanCompareFlags(MBB, TII);
    }
    // Removing copies across edges changes which values reach each block.
    // Repair live-ins before computing ranges and deleting local copies.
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
      Changed |= AVM::cleanRegisterAndStackValues(MBB, TII, Ranges);
      Changed |= forwardCompareCopies(MBB, TII);
      Changed |= foldWordComplements(MBB, TII);
      Changed |= retargetImmediateCopies(MBB, TII);
      Changed |= materializeBitwiseConstantsInUpperRegisters(MBB, TII);
      Changed |= foldByteWindows(MBB, TII);
      Changed |= foldThreeRegisterAdds(MBB, TII);
      Changed |= foldIndexedStackAddresses(MBB, TII);
    }
    // The range analysis is valid only for the original CFG.
    Changed |= optimizeReturnSelect(MF, TII);

    // Give expensive selects the chance to move their test ahead of the
    // operation before folding it into an AND that might sit across it.
    for (MachineBasicBlock &MBB : MF)
      Changed |= foldMaskTests(MBB, TII);

    // No later peephole may change a live range or split a control-flow edge
    // after comparison flags have been shared across blocks.
    Changed |= AVM::optimizeLateComparisons(MF, TII);
    return Changed;
  }
};

} // namespace

char AVMLatePeephole::ID = 0;

INITIALIZE_PASS(AVMLatePeephole, DEBUG_TYPE, PASS_NAME, false, false)

FunctionPass *llvm::createAVMLatePeepholePass() {
  return new AVMLatePeephole();
}
