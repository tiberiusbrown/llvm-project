//===- AVMConstantWidths.cpp - Specialize packed bit readers --------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVM.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/Module.h"
#include "llvm/InitializePasses.h"
#include "llvm/Pass.h"
#include "llvm/Transforms/Utils/Cloning.h"

using namespace llvm;

#define DEBUG_TYPE "avm-constant-widths"

namespace {
// A width that selects between masks and also participates in the reader's
// arithmetic can keep both the width and the selected mask live across the
// fast path. Expose constants to InstCombine before register allocation.
static ConstantInt *getMaskWidth(Argument &Arg) {
  if ((!Arg.getType()->isIntegerTy(8) && !Arg.getType()->isIntegerTy(16)) ||
      !Arg.hasNUsesOrMore(2))
    return nullptr;
  for (User *U : Arg.users()) {
    auto *Cmp = dyn_cast<ICmpInst>(U);
    if (!Cmp || !Cmp->isEquality() || !Cmp->hasOneUse())
      continue;
    auto *Sel = dyn_cast<SelectInst>(*Cmp->user_begin());
    if (!Sel || !Sel->getType()->isIntegerTy(16))
      continue;
    auto *A = dyn_cast<ConstantInt>(Sel->getTrueValue());
    auto *B = dyn_cast<ConstantInt>(Sel->getFalseValue());
    if (A && B && A != B && A->getValue().isMask() && B->getValue().isMask())
      return dyn_cast<ConstantInt>(Cmp->getOperand(1));
  }
  return nullptr;
}

static bool specialize(Function &F) {
  // Limit code growth to one extra copy of a small local leaf. Reject
  // indirect users and block addresses so every entry has a known width.
  if (F.isVarArg() || !F.getReturnType()->isIntegerTy() || F.hasOptSize() ||
      F.hasFnAttribute(Attribute::OptimizeNone) ||
      F.hasFnAttribute(Attribute::NoDuplicate) ||
      F.hasFnAttribute(Attribute::NoIPA) || F.hasFnAttribute(Attribute::Cold) ||
      !F.hasNUsesOrMore(2) || F.hasAddressTaken() ||
      F.getInstructionCount() > 96)
    return false;
  for (BasicBlock &BB : F) {
    if (BB.hasAddressTaken())
      return false;
    for (Instruction &I : BB)
      if (isa<CallBase>(I) || I.mayHaveSideEffects())
        return false;
  }

  for (Argument &Arg : F.args()) {
    ConstantInt *First = getMaskWidth(Arg);
    if (!First)
      continue;
    SmallVector<CallInst *, 4> OtherCalls;
    ConstantInt *Second = nullptr;
    for (User *U : F.users()) {
      auto *Call = dyn_cast<CallInst>(U);
      if (!Call || Call->getCalledFunction() != &F || Call->isMustTailCall())
        return false;
      auto *Width = dyn_cast<ConstantInt>(Call->getArgOperand(Arg.getArgNo()));
      if (!Width || (Width != First && Second && Width != Second))
        return false;
      if (Width != First) {
        Second = Width;
        OtherCalls.push_back(Call);
      }
    }
    if (!Second || F.hasNUses(OtherCalls.size()))
      return false;

    // Preserve signatures and call-site attributes, including the AVM
    // argument extensions. No generic fallback or dispatch is needed.
    ValueToValueMapTy Map;
    Function *Clone = CloneFunction(&F, Map);
    Clone->setName(F.getName() + ".width");
    Clone->setMetadata(LLVMContext::MD_guid, nullptr);
    Clone->getArg(Arg.getArgNo())->replaceAllUsesWith(Second);
    Arg.replaceAllUsesWith(First);
    for (CallInst *Call : OtherCalls)
      Call->setCalledFunction(Clone);
    return true;
  }
  return false;
}

class AVMConstantWidths final : public ModulePass {
public:
  static char ID;
  AVMConstantWidths() : ModulePass(ID) {}

  bool runOnModule(Module &M) override {
    // Only visit the original functions, even for multi-width readers.
    SmallVector<Function *, 16> Candidates;
    for (Function &F : M)
      if (F.hasLocalLinkage() && !F.isDeclaration())
        Candidates.push_back(&F);
    bool Changed = false;
    for (Function *F : Candidates)
      Changed |= specialize(*F);
    return Changed;
  }
};
} // namespace

char AVMConstantWidths::ID = 0;
INITIALIZE_PASS(AVMConstantWidths, DEBUG_TYPE, "AVM constant bit widths", false,
                false)
ModulePass *llvm::createAVMConstantWidthsPass() {
  return new AVMConstantWidths();
}
