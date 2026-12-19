//===- AVMStackObjectAlignment.cpp - Aligned automatic storage ------------===//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
// AVM frames can start at any byte address. Give an over-aligned object a
// byte-aligned backing allocation and round up its address inside that space.
// This keeps the alignment promised to IR users without allowing SelectionDAG
// to assume that the frame index or SP itself has zero low bits.
//
//===----------------------------------------------------------------------===//

#include "AVM.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/Pass.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

#define DEBUG_TYPE "avm-stack-object-alignment"
#define PASS_NAME "AVM byte-aligned stack objects"

namespace {

static void alignObject(AllocaInst &AI, const DataLayout &DL) {
  IRBuilder<> B(&AI);
  auto *IntTy = B.getIntPtrTy(DL, AI.getAddressSpace());
  const uint64_t Padding = AI.getAlign().value() - 1;
  auto Size = AI.getAllocationSize(DL);
  if (Padding > UINT16_MAX ||
      (Size && Size->getFixedValue() > UINT16_MAX - Padding) ||
      (!Size && isa<ConstantInt>(AI.getArraySize())))
    report_fatal_error(
        "aligned AVM stack object exceeds the 16-bit address space");

  Value *Bytes;
  if (Size) {
    Bytes = ConstantInt::get(IntTy, Size->getFixedValue() + Padding);
  } else {
    Value *Count = B.CreateZExtOrTrunc(AI.getArraySize(), IntTy);
    uint64_t ElementSize = AI.getAllocationBaseSize(DL).getFixedValue();
    Bytes = B.CreateMul(Count, ConstantInt::get(IntTy, ElementSize));
    Bytes = B.CreateAdd(Bytes, ConstantInt::get(IntTy, Padding));
  }
  AllocaInst *Storage = B.CreateAlloca(B.getInt8Ty(), AI.getAddressSpace(),
                                       Bytes, AI.getName() + ".storage");
  Storage->setAlignment(Align(1));
  Value *Addr = B.CreatePtrToInt(Storage, IntTy);
  Addr = B.CreateAdd(Addr, ConstantInt::get(IntTy, Padding));
  Addr = B.CreateAnd(Addr, ConstantInt::get(IntTy, ~Padding));
  Value *Aligned = B.CreateIntToPtr(Addr, AI.getType());
  Aligned->takeName(&AI);

  // Lifetime markers must refer directly to the backing alloca.
  for (User *U : make_early_inc_range(AI.users()))
    if (auto *Lifetime = dyn_cast<LifetimeIntrinsic>(U))
      Lifetime->setArgOperand(0, Storage);
  AI.replaceAllUsesWith(Aligned);
  AI.eraseFromParent();
}

class AVMStackObjectAlignment final : public FunctionPass {
public:
  static char ID;

  AVMStackObjectAlignment() : FunctionPass(ID) {
    initializeAVMStackObjectAlignmentPass(*PassRegistry::getPassRegistry());
  }

  bool runOnFunction(Function &F) override {
    SmallVector<AllocaInst *, 4> Work;
    for (Instruction &I : instructions(F))
      if (auto *AI = dyn_cast<AllocaInst>(&I); AI && AI->getAlign() > Align(1))
        Work.push_back(AI);
    for (AllocaInst *AI : Work)
      alignObject(*AI, F.getDataLayout());
    return !Work.empty();
  }
};

} // namespace

char AVMStackObjectAlignment::ID = 0;

INITIALIZE_PASS(AVMStackObjectAlignment, DEBUG_TYPE, PASS_NAME, false, false)

FunctionPass *llvm::createAVMStackObjectAlignmentPass() {
  return new AVMStackObjectAlignment();
}
