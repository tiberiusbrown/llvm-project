//===- AVMIntegerCombine.cpp - Prepare AVM integer operations -------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVM.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"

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

class AVMIntegerCombine final : public FunctionPass {
public:
  static char ID;
  AVMIntegerCombine() : FunctionPass(ID) {}

  void getAnalysisUsage(AnalysisUsage &AU) const override {
    AU.setPreservesCFG();
  }

  bool runOnFunction(Function &F) override {
    if (skipFunction(F))
      return false;
    SmallVector<TruncInst *, 8> Truncs;
    for (Instruction &I : instructions(F))
      if (auto *T = dyn_cast<TruncInst>(&I))
        Truncs.push_back(T);
    bool Changed = false;
    for (TruncInst *T : Truncs)
      Changed |= narrowShiftedClamp(*T);
    return Changed;
  }
};
} // namespace

char AVMIntegerCombine::ID = 0;
INITIALIZE_PASS(AVMIntegerCombine, DEBUG_TYPE, "AVM integer combines", false,
                false)
FunctionPass *llvm::createAVMIntegerCombinePass() {
  return new AVMIntegerCombine();
}
