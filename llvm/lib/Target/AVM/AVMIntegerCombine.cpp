//===- AVMIntegerCombine.cpp - Prepare AVM integer operations -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVM.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Analysis/LoopInfo.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Support/MathExtras.h"
#include "llvm/Transforms/Utils/BasicBlockUtils.h"

using namespace llvm;
using namespace llvm::PatternMatch;

#define DEBUG_TYPE "avm-integer-combine"

namespace {

// For a signed X shifted right by K, the result fits in a signed word iff
// -2^(K-1) <= signed_high_word(X) < 2^(K-1). Both clamp tests therefore
// need just the high word. Construct the truncated result where it is used,
// avoiding a shifted pair live across the upper-bound branch.
static bool narrowShiftedClamp(TruncInst &Trunc) {
  if (!Trunc.getType()->isIntegerTy(16))
    return false;
  auto *Max = dyn_cast<IntrinsicInst>(Trunc.getOperand(0));
  if (!Max || Max->getIntrinsicID() != Intrinsic::smax ||
      !Max->getType()->isIntegerTy(32) || !Max->hasOneUse() ||
      !match(Max->getArgOperand(1), m_SpecificInt(0xffff8000)))
    return false;

  auto *Shift = dyn_cast<BinaryOperator>(Max->getArgOperand(0));
  if (!Shift || Shift->getOpcode() != Instruction::AShr || !Shift->hasNUses(2))
    return false;
  auto *Count = dyn_cast<ConstantInt>(Shift->getOperand(1));
  if (!Count || Count->isZero() || Count->uge(16))
    return false;
  ICmpInst *Upper = nullptr;
  for (User *U : Shift->users())
    if (U != Max)
      Upper = dyn_cast<ICmpInst>(U);
  if (!Upper || Upper->getPredicate() != ICmpInst::ICMP_SGT ||
      !match(Upper->getOperand(1), m_SpecificInt(32767)))
    return false;

  IRBuilder<> B(Shift);
  // Splitting the lower clamp into a test and a value duplicates a use of X.
  // Keep a single choice of any undef bits in the two pieces.
  Value *X = B.CreateFreeze(Shift->getOperand(0));
  Value *Hi = B.CreateTrunc(B.CreateLShr(X, 16), B.getInt16Ty());
  int Limit = 1 << (Count->getZExtValue() - 1);
  B.SetInsertPoint(Upper);
  Upper->replaceAllUsesWith(B.CreateICmpSGT(Hi, B.getInt16(Limit - 1)));
  B.SetInsertPoint(&Trunc);
  Value *Low = B.CreateTrunc(B.CreateLShr(X, Count), B.getInt16Ty());
  Value *Underflow = B.CreateICmpSLT(Hi, B.getInt16(-Limit));
  Trunc.replaceAllUsesWith(B.CreateSelect(Underflow, B.getInt16(-32768), Low));
  Trunc.eraseFromParent();
  Max->eraseFromParent();
  Upper->eraseFromParent();
  Shift->eraseFromParent();
  return true;
}

// InstCombine shares the quotient and reconstructs the remainder using a
// multiply. For D = 2^K + 1, Q + (X - Q*D) = X - (Q << K). A native shift
// replaces both a multiply and its constant register. Require the entire
// reconstruction to disappear and retain the original (possibly frozen) X.
static bool foldDivRemSum(BinaryOperator &Quotient) {
  auto *Divisor = dyn_cast<ConstantInt>(Quotient.getOperand(1));
  if (!Divisor || !Quotient.hasNUses(2))
    return false;
  unsigned D = Divisor->getZExtValue();
  if (D < 3 || !isPowerOf2_32(D - 1))
    return false;

  Value *X = Quotient.getOperand(0);
  BinaryOperator *Sum = nullptr, *Product = nullptr;
  for (User *U : Quotient.users()) {
    if (auto *Op = dyn_cast<BinaryOperator>(U)) {
      if (Op->getOpcode() == Instruction::Add)
        Sum = Op;
      if (Op->getOpcode() == Instruction::Mul)
        Product = Op;
    }
  }
  if (!Sum || !Product || !Product->hasOneUse())
    return false;
  auto *Rem = dyn_cast<BinaryOperator>(*Product->user_begin());
  if (!Rem || !Rem->hasOneUse() ||
      !match(Sum, m_c_Add(m_Specific(&Quotient), m_Specific(Rem))))
    return false;

  if (match(Rem, m_Sub(m_Specific(X), m_Specific(Product)))) {
    if (!match(Product, m_c_Mul(m_Specific(&Quotient), m_SpecificInt(D))))
      return false;
  } else if (!match(Rem, m_c_Add(m_Specific(X), m_Specific(Product))) ||
             !match(Product, m_c_Mul(m_Specific(&Quotient),
                                     m_SpecificInt(uint16_t(-D))))) {
    return false;
  }

  IRBuilder<> B(Sum);
  Value *Scaled = B.CreateShl(&Quotient, Log2_32(D - 1));
  Sum->replaceAllUsesWith(B.CreateSub(X, Scaled));
  Sum->eraseFromParent();
  Rem->eraseFromParent();
  Product->eraseFromParent();
  return true;
}

// Program pointers occupy three bytes. For an inbounds lookup from the
// start of a known flash object, the byte offset is at most its size (one
// past the end). Scale in a word and retain the full address for the add,
// including any carry across a 64 KiB boundary.
static bool narrowFlashIndex(GetElementPtrInst &GEP) {
  if (!GEP.isInBounds() || GEP.getAddressSpace() != 1 ||
      !GEP.getType()->isPointerTy())
    return false;
  auto *Table = dyn_cast<GlobalVariable>(GEP.getPointerOperand());
  if (!Table || !Table->isConstant() || !Table->hasDefinitiveInitializer())
    return false;
  if (GEP.getNumIndices() != 1 &&
      !(GEP.getNumIndices() == 2 && GEP.getSourceElementType()->isArrayTy() &&
        match(GEP.getOperand(1), m_Zero())))
    return false;
  auto *Index = dyn_cast<ZExtInst>(GEP.getOperand(GEP.getNumIndices()));
  if (!Index || !Index->getType()->isIntegerTy(24) ||
      !Index->getSrcTy()->isIntegerTy(16))
    return false;
  const DataLayout &DL = GEP.getDataLayout();
  if (DL.getIndexTypeSizeInBits(GEP.getType()) != 24 ||
      GEP.getResultElementType()->isScalableTy() ||
      DL.getTypeAllocSize(GEP.getResultElementType()) != 3 ||
      DL.getTypeAllocSize(Table->getValueType()) > UINT16_MAX)
    return false;

  IRBuilder<> B(&GEP);
  Value *Offset = B.CreateMul(Index->getOperand(0), B.getInt16(3));
  Value *Addr = B.CreateInBoundsGEP(B.getInt8Ty(), Table,
                                    B.CreateZExt(Offset, Index->getType()));
  GEP.replaceAllUsesWith(Addr);
  GEP.eraseFromParent();
  if (Index->use_empty())
    Index->eraseFromParent();
  return true;
}

// Inlined table readers can leave a switch on a loop-invariant index whose
// only effect is to choose a row of a flash object. Recover the row stride
// from the actual offsets, including the default, and select its base once.
// Do not speculate the load: some iterations can skip the table altogether.
static bool hoistFlashRow(SwitchInst &Switch, Loop &L,
                          SmallVectorImpl<BasicBlock *> &Dead) {
  unsigned N = Switch.getNumCases();
  BasicBlock *Preheader = L.getLoopPreheader();
  if (!Preheader || N < 3 || N > 255)
    return false;
  Value *Key = Switch.getCondition();
  if (auto *Ext = dyn_cast<ZExtInst>(Key))
    Key = Ext->getOperand(0);
  if (!L.isLoopInvariant(Key) || Key->getType()->getIntegerBitWidth() > 16)
    return false;

  // Recognize only a direct edge to the merge or an empty branch to it.
  BasicBlock *From = Switch.getParent();
  BasicBlock *Merge = nullptr;
  SmallVector<BasicBlock *, 8> Arms;
  SmallVector<BasicBlock *, 8> Incoming(N + 1);
  auto Collect = [&](BasicBlock *Dest, unsigned Index) {
    BasicBlock *Pred = From;
    if (Dest->size() == 1 && isa<UncondBrInst>(Dest->front())) {
      if (Dest->hasAddressTaken() || Dest->getSinglePredecessor() != From ||
          Dest->isEHPad())
        return false;
      Pred = Dest;
      Arms.push_back(Dest);
      Dest = Dest->getSingleSuccessor();
    }
    if (!Merge)
      Merge = Dest;
    Incoming[Index] = Pred;
    return Dest && Dest == Merge;
  };
  if (!Collect(Switch.getDefaultDest(), N))
    return false;
  for (auto C : Switch.cases()) {
    uint64_t Index = C.getCaseValue()->getValue().getLimitedValue();
    if (Index >= N || !Collect(C.getCaseSuccessor(), Index))
      return false;
  }
  if (!L.contains(Merge) || Merge == From || Merge == L.getHeader() ||
      !hasSingleElement(Merge->phis()))
    return false;
  PHINode &Row = *Merge->phis().begin();
  if (!Row.getType()->isPointerTy() ||
      Row.getType()->getPointerAddressSpace() != 1 ||
      Row.getNumIncomingValues() != N + 1)
    return false;

  const DataLayout &DL = From->getDataLayout();
  if (DL.getIndexTypeSizeInBits(Row.getType()) != 24)
    return false;
  Value *First = Row.getIncomingValueForBlock(Incoming[0]);
  auto RowAddress = [&](Value *Ptr, int64_t &Offset) -> GlobalVariable * {
    Offset = 0;
    if (auto *GEP = dyn_cast<GEPOperator>(Ptr)) {
      APInt Bytes(DL.getIndexTypeSizeInBits(Ptr->getType()), 0);
      if (!isa<Constant>(Ptr) || !GEP->accumulateConstantOffset(DL, Bytes))
        return nullptr;
      Offset = Bytes.getSExtValue();
      Ptr = GEP->getPointerOperand();
    }
    return dyn_cast<GlobalVariable>(Ptr);
  };
  int64_t Start;
  GlobalVariable *Table = RowAddress(First, Start);
  if (!Table)
    return false;
  int64_t Stride = 0;
  for (unsigned I = 1; I <= N; ++I) {
    Value *Ptr = Row.getIncomingValueForBlock(Incoming[I]);
    int64_t Offset;
    if (RowAddress(Ptr, Offset) != Table)
      return false;
    if (I == 1) {
      Stride = Offset - Start;
      if (Stride <= 0 || Stride > UINT16_MAX / N)
        return false;
    }
    if (Offset - Start != Stride * I)
      return false;
  }

  IRBuilder<> B(Preheader->getTerminator());
  Value *Index = B.CreateZExtOrTrunc(Key, B.getInt16Ty());
  Value *Limit = B.getInt16(N);
  Index = B.CreateSelect(B.CreateICmpULT(Index, Limit), Index, Limit);
  Value *Offset = B.CreateMul(Index, B.getInt16(Stride));
  // The first arm may have stricter GEP flags than the selected arm.
  // Rebuild its constant offset without making those promises unconditionally.
  Type *IndexTy = DL.getIndexType(Row.getType());
  First =
      B.CreateGEP(B.getInt8Ty(), Table, ConstantInt::getSigned(IndexTy, Start));
  Value *Base = B.CreateGEP(B.getInt8Ty(), First, B.CreateZExt(Offset, IndexTy),
                            "avm.flash.row");
  Row.replaceAllUsesWith(Base);
  Row.eraseFromParent();
  UncondBrInst::Create(Merge, Switch.getIterator())
      ->setDebugLoc(Switch.getDebugLoc());
  Switch.eraseFromParent();
  append_range(Dead, Arms);
  return true;
}

class AVMIntegerCombine final : public FunctionPass {
public:
  static char ID;
  AVMIntegerCombine() : FunctionPass(ID) {}

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.addRequired<LoopInfoWrapperPass>();
  }

  bool runOnFunction(Function &F) override {
    if (skipFunction(F))
      return false;
    SmallVector<TruncInst *, 8> Truncs;
    SmallVector<BinaryOperator *, 4> Quotients;
    SmallVector<GetElementPtrInst *, 4> FlashIndices;
    for (Instruction &I : instructions(F))
      if (auto *T = dyn_cast<TruncInst>(&I))
        Truncs.push_back(T);
      else if (auto *GEP = dyn_cast<GetElementPtrInst>(&I);
               GEP && GEP->getAddressSpace() == 1)
        FlashIndices.push_back(GEP);
      else if (I.getOpcode() == Instruction::UDiv &&
               I.getType()->isIntegerTy(16))
        Quotients.push_back(cast<BinaryOperator>(&I));
    bool Changed = false;
    for (TruncInst *T : Truncs)
      Changed |= narrowShiftedClamp(*T);
    for (BinaryOperator *Q : Quotients)
      Changed |= foldDivRemSum(*Q);
    for (GetElementPtrInst *GEP : FlashIndices)
      Changed |= narrowFlashIndex(*GEP);
    LoopInfo &LI = getAnalysis<LoopInfoWrapperPass>().getLoopInfo();
    SmallVector<BasicBlock *, 8> Dead;
    for (BasicBlock &BB : F)
      if (auto *SI = dyn_cast<SwitchInst>(BB.getTerminator()))
        if (Loop *L = LI.getLoopFor(&BB))
          Changed |= hoistFlashRow(*SI, *L, Dead);
    DeleteDeadBlocks(Dead);
    return Changed;
  }
};
} // namespace

char AVMIntegerCombine::ID = 0;
INITIALIZE_PASS_BEGIN(AVMIntegerCombine, DEBUG_TYPE, "AVM integer combines",
                      false, false)
INITIALIZE_PASS_DEPENDENCY(LoopInfoWrapperPass)
INITIALIZE_PASS_END(AVMIntegerCombine, DEBUG_TYPE, "AVM integer combines",
                    false, false)
FunctionPass *llvm::createAVMIntegerCombinePass() {
  return new AVMIntegerCombine();
}
