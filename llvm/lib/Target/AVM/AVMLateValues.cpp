//===- AVMLateValues.cpp - Physical-register and stack values -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVMCostModel.h"
#include "AVMInstrInfo.h"
#include "AVMLatePeephole.h"
#include "AVMRegisterFacts.h"
#include "AVMRegisterRange.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/CodeGen/LivePhysRegs.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineInstrBuilder.h"
#include "llvm/CodeGen/MachineMemOperand.h"
#include "llvm/CodeGen/PseudoSourceValue.h"
#include "llvm/Support/Casting.h"
#include "llvm/Support/MathExtras.h"
#include <array>
#include <cstdint>
#include <iterator>
#include <optional>
#include <utility>

using namespace llvm;

namespace {

// Facts are local to a basic block. Identities follow values through copies,
// and known bits describe the complete 16-bit word.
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

struct InstructionValues {
  SmallVector<std::pair<unsigned, WordValue>, 2> Words;
  bool Redundant = false;
};

struct OperandRewrite {
  unsigned Operand;
  Register Original;
  unsigned Copy;
};

struct InstructionRewrites {
  unsigned Bytes, Cycles;
  SmallVector<OperandRewrite, 2> Operands;
};

bool isWordCopy(const MachineInstr &MI) {
  return MI.getOpcode() == AVM::MOV || MI.getOpcode() == AVM::MOV_RR;
}

unsigned getWordDestination(const MachineInstr &MI) {
  return MI.getNumOperands() && MI.getOperand(0).isReg()
             ? AVM::getWordIndex(MI.getOperand(0).getReg())
             : AVM::InvalidWordIndex;
}

unsigned getCompactOpcode(unsigned Opcode) {
  switch (Opcode) {
  case AVM::MOV_RR:
    return AVM::MOV;
  case AVM::ADD_RR:
    return AVM::ADD;
  case AVM::SUB_RR:
    return AVM::SUB;
  case AVM::CMP_RR:
    return AVM::CMP;
  case AVM::AND_RR:
    return AVM::AND;
  case AVM::OR_RR:
    return AVM::OR;
  case AVM::XOR_RR:
    return AVM::XOR;
  default:
    return 0;
  }
}

bool compactStackAccess(MachineInstr &MI, const AVMInstrInfo &TII) {
  bool Load = MI.getOpcode() == AVM::LDSP16;
  if (!Load && MI.getOpcode() != AVM::STSP16)
    return false;

  const MachineOperand &Offset = MI.getOperand(Load ? 1 : 0);
  Register Reg = MI.getOperand(Load ? 0 : 1).getReg();
  if (!Offset.isImm() || !isUInt<4>(Offset.getImm()) ||
      !AVM::UpperGPR16RegClass.contains(Reg))
    return false;

  MI.setDesc(TII.get(Load ? AVM::LDSP16_COMPACT : AVM::STSP16_COMPACT));
  return true;
}

class BlockValueCleanup {
public:
  BlockValueCleanup(MachineBasicBlock &MBB, const AVMInstrInfo &TII)
      : MBB(MBB), TII(TII), TRI(TII.getRegisterInfo()) {
    for (WordValue &V : Values)
      V = fresh();
  }

  bool run(const AVMRegisterRange &Ranges);

private:
  MachineBasicBlock &MBB;
  const AVMInstrInfo &TII;
  const AVMRegisterInfo &TRI;

  unsigned NextIdentity = 0;
  std::array<WordValue, AVM::NumWordRegs> Values;
  DenseMap<int64_t, WordValue> Stack;

  // Prefer the original holder over copies, then prefer older copies. A
  // clobber resets both the value and its copy order.
  std::array<unsigned, AVM::NumWordRegs> CopyOrder = {};
  unsigned NextCopy = 0;
  DenseMap<MachineInstr *, unsigned> CopyNumbers;
  DenseMap<MachineInstr *, InstructionRewrites> Rewrites;

  unsigned ChangedRegisters = 0;
  bool Changed = false;

  WordValue fresh() { return WordValue{++NextIdentity}; }
  WordValue readWord(const MachineOperand &MO, unsigned Index) {
    return MO.isUndef() ? fresh() : Values[Index];
  }
  void forgetRegisterDefs(const MachineInstr &MI, bool All = false);
  void analyzePairCopy(const MachineInstr &MI, InstructionValues &Result);
  WordValue evaluateBinaryWord(const MachineInstr &MI, unsigned L, unsigned R);
  void analyzeRegisterValues(const MachineInstr &MI, unsigned Dest,
                             bool ByteInput, InstructionValues &Result);
  bool canRemovePureInstruction(const MachineInstr &MI) const;

  void dropStackStorePairUses(MachineInstr &MI);
  bool replaceStackLoad(MachineInstr &MI, unsigned Dest, const WordValue &V);
  bool analyzeStackAccess(MachineInstr &MI, unsigned Dest,
                          InstructionValues &Result);

  void forwardOperands(MachineInstr &MI);
  void rewriteBlock(const AVMRegisterRange &Ranges);
  DenseSet<unsigned> removeDeadCopies();
  void restoreUnprofitableOperands(const DenseSet<unsigned> &RemovedCopies);

  void noteRegisterChange(Register Reg);
  void eraseInstruction(MachineInstr &MI);
  void repairLivenessFlags();
};

void BlockValueCleanup::forgetRegisterDefs(const MachineInstr &MI, bool All) {
  for (unsigned I = 0; I != AVM::NumWordRegs; ++I)
    if (All || MI.modifiesRegister(AVM::WordRegs[I], &TRI)) {
      Values[I] = fresh();
      CopyOrder[I] = 0;
    }
}

void BlockValueCleanup::analyzePairCopy(const MachineInstr &MI,
                                        InstructionValues &Result) {
  Register Dest = MI.getOperand(0).getReg();
  Register Source = MI.getOperand(1).getReg();
  unsigned DL = AVM::getWordIndex(TRI.getSubReg(Dest, AVM::sub_lo16));
  unsigned DH = AVM::getWordIndex(TRI.getSubReg(Dest, AVM::sub_hi16));
  unsigned SL = AVM::getWordIndex(TRI.getSubReg(Source, AVM::sub_lo16));
  unsigned SH = AVM::getWordIndex(TRI.getSubReg(Source, AVM::sub_hi16));
  if (DL == AVM::InvalidWordIndex || DH == AVM::InvalidWordIndex ||
      SL == AVM::InvalidWordIndex || SH == AVM::InvalidWordIndex ||
      MI.getOperand(1).isUndef())
    return;
  Result.Redundant =
      Values[DL].equals(Values[SL]) && Values[DH].equals(Values[SH]);
  Result.Words.emplace_back(DL, Values[SL]);
  Result.Words.emplace_back(DH, Values[SH]);
}

WordValue BlockValueCleanup::evaluateBinaryWord(const MachineInstr &MI,
                                                unsigned L, unsigned R) {
  WordValue A = readWord(MI.getOperand(1), L);
  WordValue B = readWord(MI.getOperand(2), R);
  WordValue V = fresh();
  switch (MI.getOpcode()) {
  case AVM::XOR:
  case AVM::XOR_RR:
    if (L == R || A.equals(B))
      return WordValue::constant(0);
    V.Zero = (A.Zero & B.Zero) | (A.One & B.One);
    V.One = (A.Zero & B.One) | (A.One & B.Zero);
    return V;
  case AVM::AND:
  case AVM::AND_RR:
    if (A.equals(B))
      return A;
    V.Zero = A.Zero | B.Zero;
    V.One = A.One & B.One;
    return V;
  case AVM::OR:
  case AVM::OR_RR:
    if (A.equals(B))
      return A;
    V.Zero = A.Zero & B.Zero;
    V.One = A.One | B.One;
    return V;
  case AVM::SUB:
  case AVM::SUB_RR:
    return L == R || A.equals(B) ? WordValue::constant(0) : V;
  default:
    llvm_unreachable("expected a supported word operation");
  }
}

void BlockValueCleanup::analyzeRegisterValues(const MachineInstr &MI,
                                              unsigned Dest, bool ByteInput,
                                              InstructionValues &Result) {
  unsigned Opcode = MI.getOpcode();
  if (Opcode == AVM::MOV32 || Opcode == AVM::MOV32_F2) {
    analyzePairCopy(MI, Result);
    return;
  }
  if (Opcode == AVM::LDP24 || Opcode == AVM::LDP24_POST) {
    unsigned Hi = AVM::getWordIndex(
        TRI.getSubReg(MI.getOperand(0).getReg(), AVM::sub_hi16));
    if (Hi != AVM::InvalidWordIndex) {
      WordValue V = fresh();
      V.Zero = 0xff00;
      Result.Words.emplace_back(Hi, V);
    }
    return;
  }
  if (Dest == AVM::InvalidWordIndex)
    return;

  switch (Opcode) {
  case AVM::MOV:
  case AVM::MOV_RR: {
    const MachineOperand &Source = MI.getOperand(1);
    unsigned Src = AVM::getWordIndex(Source.getReg());
    if (Src != AVM::InvalidWordIndex) {
      Result.Redundant = !Source.isUndef() && Values[Dest].equals(Values[Src]);
      Result.Words.emplace_back(Dest, readWord(Source, Src));
    }
    return;
  }
  case AVM::LDI8:
  case AVM::COLDLDI8:
  case AVM::LDI16:
  case AVM::COLDLDI16: {
    if (!MI.getOperand(1).isImm())
      break;
    uint16_t Imm = MI.getOperand(1).getImm();
    if (Opcode == AVM::LDI8 || Opcode == AVM::COLDLDI8)
      Imm &= 255;
    WordValue V = WordValue::constant(Imm);
    Result.Redundant = Values[Dest].equals(V);
    Result.Words.emplace_back(Dest, V);
    return;
  }
  case AVM::ZEXT8: {
    const MachineOperand &Source = MI.getOperand(1);
    unsigned Src = AVM::getWordIndex(Source.getReg());
    if (Src != AVM::InvalidWordIndex) {
      WordValue V = readWord(Source, Src);
      if (ByteInput)
        V.Zero |= 0xff00;
      if ((V.Zero & 0xff00) == 0xff00) {
        Result.Redundant = Values[Dest].equals(V);
      } else {
        V.Identity = ++NextIdentity;
        V.Zero |= 0xff00;
        V.One &= 0xff;
      }
      Result.Words.emplace_back(Dest, V);
    }
    return;
  }
  case AVM::XOR:
  case AVM::XOR_RR:
  case AVM::SUB:
  case AVM::SUB_RR:
  case AVM::AND:
  case AVM::AND_RR:
  case AVM::OR:
  case AVM::OR_RR: {
    unsigned L = AVM::getWordIndex(MI.getOperand(1).getReg());
    unsigned R = AVM::getWordIndex(MI.getOperand(2).getReg());
    if (L != AVM::InvalidWordIndex && R != AVM::InvalidWordIndex) {
      WordValue V = evaluateBinaryWord(MI, L, R);
      Result.Redundant = Values[Dest].equals(V);
      Result.Words.emplace_back(Dest, V);
    }
    return;
  }
  }

  if (AVM::producesZeroExtendedByte(Opcode)) {
    WordValue V = fresh();
    V.Zero = 0xff00;
    Result.Words.emplace_back(Dest, V);
  }
}

bool BlockValueCleanup::canRemovePureInstruction(const MachineInstr &MI) const {
  if (MI.mayLoadOrStore() || MI.hasUnmodeledSideEffects())
    return false;
  return llvm::none_of(MI.operands(), [&](const MachineOperand &MO) {
    return MO.isRegMask() ||
           (MO.isReg() && MO.isDef() && MO.getReg() &&
            !TRI.regsOverlap(MO.getReg(), MI.getOperand(0).getReg()));
  });
}

void BlockValueCleanup::dropStackStorePairUses(MachineInstr &MI) {
  // Wide stack-store expansion can leave a whole-pair liveness use on each
  // word store. Each store reads its own explicit source word.
  Register Source = MI.getOperand(1).getReg();
  for (unsigned Op = MI.getNumOperands(); Op-- > MI.getNumExplicitOperands();) {
    const MachineOperand &MO = MI.getOperand(Op);
    if (MO.isReg() && MO.isUse() && MO.isImplicit() &&
        AVM::GPR32RegClass.contains(MO.getReg()) &&
        TRI.regsOverlap(MO.getReg(), Source)) {
      noteRegisterChange(MO.getReg());
      MI.removeOperand(Op);
      Changed = true;
    }
  }
}

bool BlockValueCleanup::replaceStackLoad(MachineInstr &MI, unsigned Dest,
                                         const WordValue &V) {
  // A full move costs fewer cycles than a word stack load and fits in its
  // encoding size. Prefer upper donors for the compact move.
  for (unsigned I : {4u, 5u, 6u, 7u, 0u, 1u, 2u, 3u}) {
    if (!Values[I].equals(V))
      continue;
    unsigned Move = Dest >= 4 && I >= 4 ? AVM::MOV : AVM::MOV_RR;
    BuildMI(MBB, MI, MI.getDebugLoc(), TII.get(Move))
        .add(MI.getOperand(0))
        .addReg(AVM::WordRegs[I]);
    noteRegisterChange(AVM::WordRegs[I]);
    // This value has no copy origin in the forward scan.
    CopyOrder[Dest] = 0;
    return true;
  }
  return false;
}

bool BlockValueCleanup::analyzeStackAccess(MachineInstr &MI, unsigned Dest,
                                           InstructionValues &Result) {
  bool Load = AVM::isWordStackLoad(MI);
  if ((!Load && !AVM::isWordStackStore(MI)) || MI.hasOrderedMemoryRef())
    return false;

  unsigned Reg = Load ? Dest : AVM::getWordIndex(MI.getOperand(1).getReg());
  const MachineOperand &Offset = MI.getOperand(Load ? 1 : 0);
  if (Reg == AVM::InvalidWordIndex || !Offset.isImm() || Offset.getImm() < 0 ||
      Offset.getImm() >= UINT16_MAX)
    return false;

  int64_t At = Offset.getImm();
  auto Found = Stack.find(At);
  if (Load) {
    WordValue V = Found == Stack.end() ? fresh() : Found->second;
    Stack[At] = V;
    Result.Redundant = Values[Reg].equals(V) || replaceStackLoad(MI, Reg, V);
    Result.Words.emplace_back(Reg, V);
  } else {
    WordValue V = readWord(MI.getOperand(1), Reg);
    Result.Redundant = Found != Stack.end() && Found->second.equals(V);
    // Invalidate the tracked words that share either byte with this store.
    for (int64_t Overlap = At - 1; Overlap <= At + 1; ++Overlap)
      Stack.erase(Overlap);
    Stack[At] = V;
  }
  return true;
}

void BlockValueCleanup::forwardOperands(MachineInstr &MI) {
  // Service pseudos can have fixed interpreter ABI operands even when their
  // descriptors use general register classes.
  if (MI.isPseudo() || MI.isCall() || MI.isInlineAsm() ||
      MI.hasUnmodeledSideEffects())
    return;

  for (unsigned Op = 0; Op != MI.getNumExplicitOperands(); ++Op) {
    MachineOperand &MO = MI.getOperand(Op);
    if (!MO.isReg() || !MO.isUse() || MO.isImplicit() || MO.isUndef() ||
        MO.getSubReg() || MO.isTied())
      continue;
    unsigned From = AVM::getWordIndex(MO.getReg());
    if (From == AVM::InvalidWordIndex || !CopyOrder[From])
      continue;
    const TargetRegisterClass *RC = TII.getRegClass(MI.getDesc(), Op);
    if (!RC)
      continue;
    unsigned Best = From;
    for (unsigned I = 0; I != AVM::NumWordRegs; ++I)
      if (CopyOrder[I] < CopyOrder[Best] && Values[From].equals(Values[I]) &&
          RC->contains(AVM::WordRegs[I]) &&
          llvm::none_of(
              MI.operands(),
              [&](const MachineOperand &Def) {
                return Def.isReg() && Def.isDef() && Def.isEarlyClobber() &&
                       TRI.regsOverlap(Def.getReg(), AVM::WordRegs[I]);
              }))
        Best = I;
    if (Best == From)
      continue;

    unsigned Bytes = TII.getInstSizeInBytes(MI);
    unsigned Cycles = TII.getInstrLatency(nullptr, MI);
    unsigned OldOpcode = MI.getOpcode();
    MO.setReg(AVM::WordRegs[Best]);
    // Full F1/F2/F5 encodings require at least one lower register. With all
    // upper operands, use the compact opcode for these and full bitwise ops.
    unsigned Compact = getCompactOpcode(OldOpcode);
    if (Compact &&
        llvm::all_of(MI.explicit_operands(), [](const MachineOperand &O) {
          return !O.isReg() || AVM::UpperGPR16RegClass.contains(O.getReg());
        }))
      MI.setDesc(TII.get(Compact));
    else
      compactStackAccess(MI, TII);
    if (TII.getInstSizeInBytes(MI) > Bytes ||
        TII.getInstrLatency(nullptr, MI) > Cycles) {
      MO.setReg(AVM::WordRegs[From]);
      MI.setDesc(TII.get(OldOpcode));
      continue;
    }
    auto [Entry, Inserted] = Rewrites.try_emplace(&MI);
    if (Inserted) {
      Entry->second.Bytes = Bytes;
      Entry->second.Cycles = Cycles;
    }
    Entry->second.Operands.push_back(
        {Op, AVM::WordRegs[From], CopyOrder[From]});
    noteRegisterChange(AVM::WordRegs[From]);
    noteRegisterChange(AVM::WordRegs[Best]);
    Changed = true;
  }
}

void BlockValueCleanup::rewriteBlock(const AVMRegisterRange &Ranges) {
  auto RangeState = Ranges.getEntry(MBB);
  for (auto It = MBB.begin(); It != MBB.end();) {
    MachineInstr &MI = *It++;
    bool ByteInput =
        MI.getOpcode() == AVM::ZEXT8 && !MI.getOperand(1).isUndef() &&
        Ranges.get(RangeState, MI.getOperand(1).getReg()).Hi <= 255;
    Ranges.step(RangeState, MI);
    // The call following a STACKCALL annotation carries its clobbers.
    if (MI.isDebugInstr() || MI.getOpcode() == AVM::STACKCALL)
      continue;
    // IMPLICIT_DEF and other metadata can end a physical value's lifetime.
    if (MI.isMetaInstruction()) {
      forgetRegisterDefs(MI);
      if (MI.modifiesRegister(AVM::SP, &TRI) || MI.mayStore() ||
          MI.hasUnmodeledSideEffects())
        Stack.clear();
      continue;
    }
    if (MI.isBundled()) {
      Stack.clear();
      forgetRegisterDefs(MI, /*All=*/true);
      continue;
    }

    // Prefer the shorter form before considering a store's alternate sources.
    Changed |= compactStackAccess(MI, TII);
    if (AVM::isWordStackStore(MI))
      dropStackStorePairUses(MI);
    bool WordCopy = isWordCopy(MI);
    forwardOperands(MI);

    InstructionValues Result;
    unsigned Dest = getWordDestination(MI);
    analyzeRegisterValues(MI, Dest, ByteInput, Result);
    bool HandledStack = analyzeStackAccess(MI, Dest, Result);
    bool Remove =
        Result.Redundant && (HandledStack || canRemovePureInstruction(MI));

    if ((!HandledStack &&
         (MI.mayStore() || MI.isCall() || MI.hasUnmodeledSideEffects() ||
          MI.hasOrderedMemoryRef())) ||
        MI.modifiesRegister(AVM::SP, &TRI))
      Stack.clear();
    if (!Remove) {
      bool UnknownClobbers =
          MI.hasUnmodeledSideEffects() &&
          llvm::none_of(MI.operands(), [](const MachineOperand &MO) {
            return MO.isRegMask();
          });
      forgetRegisterDefs(MI, UnknownClobbers);
    }
    for (const auto &[I, V] : Result.Words) {
      Values[I] = V;
      if (!Remove) {
        CopyOrder[I] = WordCopy ? ++NextCopy : 0;
        if (WordCopy)
          CopyNumbers[&MI] = CopyOrder[I];
      }
    }
    if (Remove)
      eraseInstruction(MI);
  }
}

DenseSet<unsigned> BlockValueCleanup::removeDeadCopies() {
  // LivePhysRegs accounts for pair aliases, implicit uses, regmasks and
  // successor live-ins. Without tracked liveness, require a local overwrite.
  LivePhysRegs Live(TRI);
  Live.addLiveOuts(MBB);
  unsigned Overwritten = 0;
  bool TracksLiveness = MBB.getParent()->getProperties().hasProperty(
      MachineFunctionProperties::Property::TracksLiveness);
  DenseSet<unsigned> RemovedCopies;
  for (auto It = MBB.end(); It != MBB.begin();) {
    MachineInstr &MI = *--It;
    if (MI.isDebugInstr())
      continue;
    bool Barrier = MI.isBundled() || MI.hasUnmodeledSideEffects();
    unsigned Dest = getWordDestination(MI);
    if (!Barrier && Dest != AVM::InvalidWordIndex && MI.getNumOperands() == 2 &&
        isWordCopy(MI) && !Live.contains(AVM::WordRegs[Dest]) &&
        (TracksLiveness || (Overwritten & (1u << Dest)))) {
      auto Copy = CopyNumbers.find(&MI);
      if (Copy != CopyNumbers.end())
        RemovedCopies.insert(Copy->second);
      // Leave It pointing after the erased instruction for the next --It.
      It = std::next(MI.getIterator());
      eraseInstruction(MI);
      continue;
    }
    Live.stepBackward(MI);
    if (Barrier) {
      Overwritten = 0;
      for (MCPhysReg Reg : AVM::WordRegs)
        Live.addReg(Reg);
    } else {
      for (unsigned I = 0; I != AVM::NumWordRegs; ++I)
        if (MI.modifiesRegister(AVM::WordRegs[I], &TRI))
          Overwritten |= 1u << I;
    }
  }
  return RemovedCopies;
}

void BlockValueCleanup::restoreUnprofitableOperands(
    const DenseSet<unsigned> &RemovedCopies) {
  // Keep forwarding when the user becomes smaller or faster, or when its
  // original copy can be removed.
  for (auto &[MI, Edits] : Rewrites) {
    if (TII.getInstSizeInBytes(*MI) < Edits.Bytes ||
        TII.getInstrLatency(nullptr, *MI) < Edits.Cycles)
      continue;
    for (const OperandRewrite &Edit : llvm::reverse(Edits.Operands))
      if (!RemovedCopies.contains(Edit.Copy))
        MI->getOperand(Edit.Operand).setReg(Edit.Original);
  }
}

void BlockValueCleanup::noteRegisterChange(Register Reg) {
  for (unsigned I = 0; I != AVM::NumWordRegs; ++I)
    if (TRI.regsOverlap(Reg, AVM::WordRegs[I]))
      ChangedRegisters |= 1u << I;
}

void BlockValueCleanup::eraseInstruction(MachineInstr &MI) {
  for (const MachineOperand &MO : MI.operands())
    if (MO.isReg() && MO.getReg())
      noteRegisterChange(MO.getReg());
  Rewrites.erase(&MI);
  MI.eraseFromParent();
  Changed = true;
}

void BlockValueCleanup::repairLivenessFlags() {
  // Reusing a physical value can extend a lifetime past a kill or dead marker.
  // Allocation is finished, so clear those flags on affected registers.
  if (!ChangedRegisters)
    return;
  for (MachineInstr &MI : MBB)
    for (MachineOperand &MO : MI.operands()) {
      if (!MO.isReg() || !MO.getReg())
        continue;
      for (unsigned I = 0; I != AVM::NumWordRegs; ++I) {
        if (!(ChangedRegisters & (1u << I)) ||
            !TRI.regsOverlap(MO.getReg(), AVM::WordRegs[I]))
          continue;
        if (MO.isUse())
          MO.setIsKill(false);
        else if (MO.isDef())
          MO.setIsDead(false);
        break;
      }
    }
}

struct PrivateStackWord {
  const MachineOperand &Value;
  const MachineMemOperand &Mem;
  int64_t StackOffset;
  int64_t FrameOffset;
  bool IsLoad;
};

static std::optional<PrivateStackWord>
getPrivateStackWord(const MachineInstr &MI, const MachineFrameInfo &Frame) {
  const bool IsLoad = AVM::isWordStackLoad(MI);
  if ((!IsLoad && !AVM::isWordStackStore(MI)) || MI.isBundled() ||
      !MI.hasOneMemOperand() || MI.peekDebugInstrNum() ||
      MI.getPreInstrSymbol() || MI.getPostInstrSymbol() || MI.getPCSections() ||
      MI.getHeapAllocMarker() || MI.getMMRAMetadata() ||
      MI.getAsmPrinterFlags() || MI.getFlag(MachineInstr::NoMerge) ||
      MI.getFlag(MachineInstr::FrameSetup) ||
      MI.getFlag(MachineInstr::FrameDestroy) || MI.getNumOperands() != 3)
    return std::nullopt;

  const MachineOperand &Value = MI.getOperand(IsLoad ? 0 : 1);
  const MachineOperand &Offset = MI.getOperand(IsLoad ? 1 : 0);
  const MachineOperand &SP = MI.getOperand(2);
  if (!Value.isReg() || !AVM::GPR16RegClass.contains(Value.getReg()) ||
      Value.getSubReg() || Value.isUndef() || Value.isImplicit() ||
      Value.isDef() != IsLoad || !Offset.isImm() ||
      !isUInt<8>(Offset.getImm()) || !SP.isReg() || SP.getReg() != AVM::SP ||
      SP.isDef() || !SP.isImplicit() || SP.isUndef())
    return std::nullopt;

  const MachineMemOperand &Mem = **MI.memoperands_begin();
  const auto *Stack =
      dyn_cast_or_null<FixedStackPseudoSourceValue>(Mem.getPseudoValue());
  const LocationSize Size = Mem.getSize();
  if (!Stack || Mem.isVolatile() || Mem.isAtomic() || Mem.isLoad() != IsLoad ||
      Mem.isStore() == IsLoad ||
      (Size != LocationSize::precise(2) && Size != LocationSize::precise(4)))
    return std::nullopt;
  const int FI = Stack->getFrameIndex();
  if (FI < Frame.getObjectIndexBegin() || FI >= Frame.getObjectIndexEnd() ||
      !Frame.isSpillSlotObjectIndex(FI) || Frame.isDeadObjectIndex(FI) ||
      Stack->isAliased(&Frame))
    return std::nullopt;

  const int64_t SizeBytes = Size.getValue().getFixedValue();
  const int64_t ObjectSize = Frame.getObjectSize(FI);
  int64_t FrameOffset;
  if (ObjectSize < SizeBytes || Mem.getOffset() < 0 ||
      Mem.getOffset() > ObjectSize - SizeBytes ||
      AddOverflow(Frame.getObjectOffset(FI), Mem.getOffset(), FrameOffset))
    return std::nullopt;
  return PrivateStackWord{Value, Mem, Offset.getImm(), FrameOffset, IsLoad};
}

static bool foldPrivateStackPairs(MachineBasicBlock &MBB,
                                  const AVMInstrInfo &TII) {
  const MachineFrameInfo &Frame = MBB.getParent()->getFrameInfo();
  const AVMRegisterInfo &TRI = TII.getRegisterInfo();
  bool Changed = false;
  for (auto It = MBB.begin(); It != MBB.end();) {
    MachineInstr &Low = *It++;
    const auto LowWord = getPrivateStackWord(Low, Frame);
    if (!LowWord || It == MBB.end())
      continue;
    MachineInstr &High = *It;
    const auto HighWord = getPrivateStackWord(High, Frame);
    if (!HighWord || LowWord->IsLoad != HighWord->IsLoad ||
        HighWord->StackOffset != LowWord->StackOffset + 2 ||
        Low.getFlags() != High.getFlags())
      continue;

    Register Pair = TRI.getMatchingSuperReg(LowWord->Value.getReg(),
                                            AVM::sub_lo16, &AVM::GPR32RegClass);
    if (!Pair || HighWord->Value.getReg() != TRI.getSubReg(Pair, AVM::sub_hi16))
      continue;

    // Frame-index elimination can attach the full four-byte reference to
    // both word instructions. Otherwise the references must name each of
    // the two adjacent words within their respective private spill objects.
    if (LowWord->Mem.getSize() == LocationSize::precise(4)) {
      if (LowWord->Mem != HighWord->Mem)
        continue;
    } else {
      int64_t HighFrameOffset;
      if (HighWord->Mem.getSize() != LocationSize::precise(2) ||
          AddOverflow(LowWord->FrameOffset, int64_t(2), HighFrameOffset) ||
          HighWord->FrameOffset != HighFrameOffset)
        continue;
    }

    const bool IsLoad = LowWord->IsLoad;
    const unsigned Opcode = IsLoad ? AVM::LDSP32 : AVM::STSP32;
    const unsigned Bytes =
        TII.getInstSizeInBytes(Low) + TII.getInstSizeInBytes(High);
    const unsigned Cycles =
        TII.getInstrLatency(nullptr, Low) + TII.getInstrLatency(nullptr, High);
    const unsigned PairBytes = TII.get(Opcode).getSize();
    const unsigned PairCycles = AVM::getFixedCycles(
        IsLoad ? AVM::AVMCostKind::LdSp32 : AVM::AVMCostKind::StSp32);
    if (PairBytes > Bytes || PairCycles > Cycles ||
        (PairBytes == Bytes && PairCycles == Cycles))
      continue;

    DebugLoc DL =
        DebugLoc::getMergedLocation(Low.getDebugLoc(), High.getDebugLoc());
    MachineInstrBuilder MIB = BuildMI(MBB, Low, DL, TII.get(Opcode));
    if (IsLoad) {
      const bool PairDead = LowWord->Value.isDead() && HighWord->Value.isDead();
      MIB.addReg(Pair, RegState::Define | getDeadRegState(PairDead));
    }
    MIB.addImm(LowWord->StackOffset);
    if (!IsLoad) {
      const bool PairKilled = LowWord->Value.isKill() && HighWord->Value.isKill();
      MIB.addReg(Pair, getKillRegState(PairKilled));
    }
    MIB.setMIFlags(Low.getFlags()).cloneMergedMemRefs({&Low, &High});

    ++It;
    Low.eraseFromParent();
    High.eraseFromParent();
    Changed = true;
  }
  return Changed;
}

bool BlockValueCleanup::run(const AVMRegisterRange &Ranges) {
  rewriteBlock(Ranges);
  DenseSet<unsigned> RemovedCopies = removeDeadCopies();
  restoreUnprofitableOperands(RemovedCopies);
  repairLivenessFlags();
  Changed |= foldPrivateStackPairs(MBB, TII);
  return Changed;
}

} // namespace

bool llvm::AVM::cleanRegisterAndStackValues(MachineBasicBlock &MBB,
                                            const AVMInstrInfo &TII,
                                            const AVMRegisterRange &Ranges) {
  return BlockValueCleanup(MBB, TII).run(Ranges);
}
