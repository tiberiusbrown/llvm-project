//===- AVM.cpp - Lower AVM builtins to LLVM IR ----------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// AVM intrinsics can have extra pointer operands to model the fixed memory
// locations read and written by interpreter services.
//
//===----------------------------------------------------------------------===//

#include "CGBuiltin.h"
#include "CGCall.h"
#include "clang/Basic/TargetBuiltins.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/IntrinsicsAVM.h"

using namespace clang;
using namespace CodeGen;
using namespace llvm;

namespace {
struct AVMAnchor {
  StringRef Name;
  unsigned Size;
};
} // namespace

static constexpr AVMAnchor CurrentSprite{"__avm_current_sprite", 5};
static constexpr AVMAnchor TextState{"__avm_text_state", 7};
static constexpr AVMAnchor Framebuffer{"__avm_framebuffer", 1024};

static Value *getAVMCompilerOnlyAnchor(CodeGenFunction &CGF,
                                       const AVMAnchor &Storage) {
  llvm::Module &M = CGF.CGM.getModule();
  llvm::ArrayType *AnchorTy = llvm::ArrayType::get(CGF.Int8Ty, Storage.Size);
  GlobalVariable *Anchor =
      M.getGlobalVariable(Storage.Name, /*AllowInternal=*/true);
  if (!Anchor)
    Anchor = new GlobalVariable(
        M, AnchorTy, /*isConstant=*/false, GlobalValue::ExternalLinkage,
        /*Initializer=*/nullptr, Storage.Name, /*InsertBefore=*/nullptr,
        GlobalVariable::NotThreadLocal, /*AddressSpace=*/0);
  Anchor->setAlignment(Align(1));

  std::string GlobalDirective = (Twine(".globl ") + Storage.Name).str();
  auto HasInlineAsm = [&](StringRef Text) {
    for (const llvm::Module::GlobalAsmFragment &Fragment :
         M.getModuleInlineAsm())
      if (StringRef(Fragment.Asm).contains(Text))
        return true;
    return false;
  };
  if (!HasInlineAsm(GlobalDirective))
    M.appendModuleInlineAsm(llvm::Module::GlobalAsmFragment(GlobalDirective));

  return CGF.Builder.CreateConstInBoundsGEP2_32(AnchorTy, Anchor, 0, 0);
}

static Value *emitAVMIntrinsicCall(CodeGenFunction &CGF, Intrinsic::ID ID,
                                   SmallVectorImpl<Value *> &Args,
                                   ArrayRef<AVMAnchor> Anchors) {
  for (const AVMAnchor &Anchor : Anchors)
    Args.push_back(getAVMCompilerOnlyAnchor(CGF, Anchor));
  return CGF.Builder.CreateCall(CGF.CGM.getIntrinsic(ID), Args);
}

static Value *emitAVMIntrinsic(CodeGenFunction &CGF, const CallExpr *E,
                               Intrinsic::ID ID,
                               ArrayRef<AVMAnchor> Anchors = {}) {
  SmallVector<Value *, 5> Args;
  for (const Expr *Arg : E->arguments())
    Args.push_back(CGF.EmitScalarExpr(Arg));
  if (ID == Intrinsic::avm_display)
    Args[0] = CGF.Builder.CreateZExt(Args[0], CGF.Int16Ty);
  return emitAVMIntrinsicCall(CGF, ID, Args, Anchors);
}

/// Emit an AVM true-variadic formatting builtin by constructing the packed
/// unnamed-argument sequence consumed by the corresponding va_list service.
///
/// Sema restricts these arguments to promoted scalar values and pointers. AVM
/// gives every variadic slot one-byte alignment, so concatenating each value's
/// memory representation exactly matches va_arg: promoted int is two bytes,
/// long and floating values are four bytes, data pointers are two bytes, and
/// address-space-1 pointers are three bytes.
static Value *
emitAVMVariadicFormattingBuiltin(CodeGenFunction &CGF, const CallExpr *E,
                                 Intrinsic::ID ID, unsigned FixedArgCount,
                                 ArrayRef<AVMAnchor> Anchors = {}) {
  assert(E->getNumArgs() >= FixedArgCount &&
         "AVM variadic builtin is missing a fixed argument");

  SmallVector<Value *, 6> Args;
  for (unsigned I = 0; I != FixedArgCount; ++I)
    Args.push_back(CGF.EmitScalarExpr(E->getArg(I)));

  ASTContext &Context = CGF.getContext();
  uint64_t PackedSize = 0;
  for (unsigned I = FixedArgCount; I != E->getNumArgs(); ++I)
    PackedSize +=
        Context.getTypeSizeInChars(E->getArg(I)->getType()).getQuantity();

  AllocaInst *PackedAlloca = nullptr;
  Value *PackedPointer;
  if (PackedSize == 0) {
    // Reading an absent argument is already undefined behavior. Avoid a dummy
    // stack byte for formats that consume no unnamed arguments.
    PackedPointer = ConstantPointerNull::get(CGF.VoidPtrTy);
  } else {
    llvm::ArrayType *PackedTy = llvm::ArrayType::get(CGF.Int8Ty, PackedSize);
    PackedAlloca = CGF.CreateTempAlloca(PackedTy, "avm.varargs");
    PackedAlloca->setAlignment(Align(1));
    CGF.EmitLifetimeStart(PackedAlloca);
    PackedPointer =
        CGF.Builder.CreateConstInBoundsGEP2_32(PackedTy, PackedAlloca, 0, 0);

    uint64_t Offset = 0;
    for (unsigned I = FixedArgCount; I != E->getNumArgs(); ++I) {
      const Expr *Arg = E->getArg(I);
      QualType Ty = Arg->getType();
      uint64_t ArgSize = Context.getTypeSizeInChars(Ty).getQuantity();
      Value *ArgValue = CGF.EmitScalarExpr(Arg);
      assert(CGF.CGM.getDataLayout()
                     .getTypeStoreSize(ArgValue->getType())
                     .getFixedValue() == ArgSize &&
             "AVM scalar memory size disagrees with LLVM data layout");
      Value *Slot = CGF.Builder.CreateConstInBoundsGEP1_32(
          CGF.Int8Ty, PackedPointer, static_cast<unsigned>(Offset));
      CGF.Builder.CreateStore(
          ArgValue, Address(Slot, ArgValue->getType(), CharUnits::One()));
      Offset += ArgSize;
    }
    assert(Offset == PackedSize && "incorrect AVM variadic frame size");
  }

  Args.push_back(PackedPointer);
  Value *Result = emitAVMIntrinsicCall(CGF, ID, Args, Anchors);
  if (PackedAlloca)
    CGF.EmitLifetimeEnd(PackedAlloca);
  return Result;
}

static Value *emitAVMStackDispatch(CodeGenFunction &CGF, const CallExpr *E) {
  Value *Fn = CGF.EmitScalarExpr(E->getArg(0));
  Expr::EvalResult Result;
  E->getArg(1)->EvaluateAsInt(Result, CGF.getContext());
  unsigned Kind = Result.Val.getInt().getZExtValue();
  llvm::BasicBlock *Continue = nullptr;
  if (Kind == 3) {
    auto *Run = CGF.createBasicBlock("avm.weak.hook");
    Continue = CGF.createBasicBlock("avm.weak.end");
    CGF.Builder.CreateCondBr(CGF.Builder.CreateIsNotNull(Fn), Run, Continue);
    CGF.EmitBlock(Run);
  }
  auto *Call =
      CGF.Builder.CreateCall(llvm::FunctionType::get(CGF.VoidTy, false), Fn);
  Call->setDoesNotThrow();
  Call->setMetadata(
      "avm.stack.dispatch",
      llvm::MDNode::get(CGF.getLLVMContext(),
                        llvm::ConstantAsMetadata::get(
                            llvm::ConstantInt::get(CGF.Int32Ty, 16u << Kind))));
  if (Continue)
    CGF.EmitBlock(Continue);
  return Call;
}

static Value *emitAVMFlashMemcpy(CodeGenFunction &CGF, const CallExpr *E) {
  CallArgList Args;
  const FunctionDecl *Callee = E->getDirectCallee();
  const auto *FPT = Callee->getType()->castAs<FunctionProtoType>();
  CGF.EmitCallArgs(Args, FPT, E->arguments(), Callee);
  Value *Dst = Args[0].getRValue(CGF).getScalarVal();
  Value *Src = Args[1].getRValue(CGF).getScalarVal();
  Value *Size = Args[2].getRValue(CGF).getScalarVal();
  CharUnits One = CharUnits::One();
  CGF.Builder.CreateMemCpy(Address(Dst, CGF.Int8Ty, One),
                           Address(Src, CGF.Int8Ty, One), Size,
                           /*IsVolatile=*/false);
  return Dst;
}

Value *CodeGenFunction::EmitAVMBuiltinExpr(unsigned BuiltinID,
                                           const CallExpr *E) {
  switch (BuiltinID) {
  default:
    return nullptr;
  case AVM::BI__builtin_avm_rempio2: {
    Value *X = EmitScalarExpr(E->getArg(0));
    Address Q = EmitPointerWithAlignment(E->getArg(1));
    auto *Fn = CGM.getIntrinsic(Intrinsic::avm_rempio2);
    Value *Pair = Builder.CreateCall(Fn, {X});
    Builder.CreateStore(Builder.CreateExtractValue(Pair, 1), Q);
    return Builder.CreateExtractValue(Pair, 0);
  }
  case AVM::BI__builtin_avm_termination_context: {
    auto *Phase = CreateTempAlloca(Int16Ty, "avm.termination.phase");
    Phase->setAlignment(llvm::Align(1));
    Phase->setMetadata("avm.termination.phase",
                       llvm::MDNode::get(getLLVMContext(), {}));
    // Volatile initialization preserves the frame object through LTO. Do not
    // end its lifetime: the optional registry accesses it until shutdown.
    return Builder.CreateStore(llvm::ConstantInt::get(Int16Ty, 0),
                               Address(Phase, Int16Ty, CharUnits::One()), true);
  }
  case AVM::BI__builtin_avm_stack_dispatch:
    return emitAVMStackDispatch(*this, E);
  case AVM::BI__builtin_avm_flash_string: {
    const auto *Literal =
        cast<clang::StringLiteral>(E->getArg(0)->IgnoreParenImpCasts());
    return CGM.GetAddrOfAVMFlashString(Literal).getPointer();
  }

  case AVM::BI__builtin_avm_debug_printf:
  case AVM::BI__avm_debug_printf:
    return emitAVMVariadicFormattingBuiltin(*this, E,
                                            Intrinsic::avm_debug_printfv, 1);
  case AVM::BI__builtin_avm_debug_printf_p:
  case AVM::BI__avm_debug_printf_P:
    return emitAVMVariadicFormattingBuiltin(*this, E,
                                            Intrinsic::avm_debug_printfv_p, 1);
  case AVM::BI__builtin_avm_snprintf:
  case AVM::BI__avm_snprintf:
    return emitAVMVariadicFormattingBuiltin(*this, E, Intrinsic::avm_vsnprintf,
                                            3);
  case AVM::BI__builtin_avm_snprintf_p:
  case AVM::BI__avm_snprintf_P:
    return emitAVMVariadicFormattingBuiltin(*this, E,
                                            Intrinsic::avm_vsnprintf_p, 3);
  case AVM::BI__builtin_avm_draw_textf:
  case AVM::BI__avm_draw_textf:
    return emitAVMVariadicFormattingBuiltin(
        *this, E, Intrinsic::avm_draw_textfv, 3, {TextState, Framebuffer});
  case AVM::BI__builtin_avm_draw_textf_p:
  case AVM::BI__avm_draw_textf_P:
    return emitAVMVariadicFormattingBuiltin(
        *this, E, Intrinsic::avm_draw_textfv_p, 3, {TextState, Framebuffer});

  case AVM::BI__builtin_avm_memcpy_p:
  case AVM::BI__avm_memcpy_P:
    return emitAVMFlashMemcpy(*this, E);

  case AVM::BI__avm_sqrtf:
    return emitBuiltinWithOneOverloadedType<1>(*this, E, Intrinsic::sqrt);

  case AVM::BI__avm_debug_putc:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_debug_putc);
  case AVM::BI__avm_debug_break:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_debug_break);
  case AVM::BI__avm_millis:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_millis);
  case AVM::BI__avm_millis32:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_millis32);
  case AVM::BI__avm_buttons:
    return Builder.CreateTrunc(
        emitAVMIntrinsic(*this, E, Intrinsic::avm_buttons), Int8Ty);
  case AVM::BI__avm_idle:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_idle);
  case AVM::BI__avm_generate_random_seed:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_generate_random_seed);
  case AVM::BI__avm_save:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_save);
  case AVM::BI__avm_load:
    return Builder.CreateIsNotNull(
        emitAVMIntrinsic(*this, E, Intrinsic::avm_load));
  case AVM::BI__avm_save_exists:
    return Builder.CreateIsNotNull(
        emitAVMIntrinsic(*this, E, Intrinsic::avm_save_exists));
  case AVM::BI__avm_display:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_display);
  case AVM::BI__avm_send_display_command:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_send_display_command);
  case AVM::BI__avm_get_system_width:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_get_system_width);
  case AVM::BI__avm_get_system_height:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_get_system_height);
  case AVM::BI__avm_get_system_display_type:
    return Builder.CreateTrunc(
        emitAVMIntrinsic(*this, E, Intrinsic::avm_get_system_display_type),
        Int8Ty);
  case AVM::BI__avm_draw_sprite_overwrite:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_sprite_overwrite,
                            {Framebuffer});
  case AVM::BI__avm_draw_sprite_plus_mask:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_sprite_plus_mask,
                            {Framebuffer});
  case AVM::BI__avm_draw_sprite_self_masked:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_sprite_self_masked,
                            {Framebuffer});
  case AVM::BI__avm_draw_sprite_erase:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_sprite_erase,
                            {Framebuffer});
  case AVM::BI__avm_set_sprite:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_set_sprite,
                            {CurrentSprite});
  case AVM::BI__avm_draw_overwrite:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_overwrite,
                            {CurrentSprite, Framebuffer});
  case AVM::BI__avm_draw_plus_mask:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_plus_mask,
                            {CurrentSprite, Framebuffer});
  case AVM::BI__avm_draw_self_masked:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_self_masked,
                            {CurrentSprite, Framebuffer});
  case AVM::BI__avm_draw_erase:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_erase,
                            {CurrentSprite, Framebuffer});
  case AVM::BI__avm_draw_tilemap:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_tilemap,
                            {CurrentSprite, Framebuffer});
  case AVM::BI__avm_draw_filled_rect_white:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_filled_rect_white,
                            {Framebuffer});
  case AVM::BI__avm_draw_filled_rect_black:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_filled_rect_black,
                            {Framebuffer});
  case AVM::BI__avm_sinf:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_sinf);
  case AVM::BI__avm_cosf:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_cosf);
  case AVM::BI__avm_atan2f:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_atan2f);
  case AVM::BI__avm_tanf:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_tanf);
  case AVM::BI__avm_expf:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_expf);
  case AVM::BI__avm_logf:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_logf);
  case AVM::BI__avm_log2f:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_log2f);
  case AVM::BI__avm_log10f:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_log10f);
  case AVM::BI__avm_powf:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_powf);
  case AVM::BI__avm_hypotf:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_hypotf);
  case AVM::BI__avm_fmodf:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_fmodf);
  case AVM::BI__avm_memcpy:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_memcpy);
  case AVM::BI__avm_memset:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_memset);
  case AVM::BI__avm_memmove:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_memmove);
  case AVM::BI__builtin_avm_memcmp_p:
  case AVM::BI__avm_memcmp_P:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_memcmp_p);
  case AVM::BI__builtin_avm_strcmp_p:
  case AVM::BI__avm_strcmp_P:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_strcmp_p);
  case AVM::BI__builtin_avm_strlen_p:
  case AVM::BI__avm_strlen_P:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_strlen_p);
  case AVM::BI__builtin_avm_strncpy_p:
  case AVM::BI__avm_strncpy_P:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_strncpy_p);
  case AVM::BI__builtin_avm_strncat_p:
  case AVM::BI__avm_strncat_P:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_strncat_p);
  case AVM::BI__avm_memcmp:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_memcmp);
  case AVM::BI__avm_strcmp:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_strcmp);
  case AVM::BI__avm_strlen:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_strlen);
  case AVM::BI__avm_strncpy:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_strncpy);
  case AVM::BI__avm_strncat:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_strncat);
  case AVM::BI__builtin_avm_vsnprintf:
  case AVM::BI__avm_vsnprintf:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_vsnprintf);
  case AVM::BI__builtin_avm_vsnprintf_p:
  case AVM::BI__avm_vsnprintf_P:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_vsnprintf_p);
  case AVM::BI__builtin_avm_debug_printfv:
  case AVM::BI__avm_debug_printfv:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_debug_printfv);
  case AVM::BI__builtin_avm_debug_printfv_p:
  case AVM::BI__avm_debug_printfv_P:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_debug_printfv_p);
  case AVM::BI__avm_set_text_font:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_set_text_font,
                            {TextState});
  case AVM::BI__avm_set_text_mode:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_set_text_mode,
                            {TextState});
  case AVM::BI__avm_draw_text:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_text,
                            {TextState, Framebuffer});
  case AVM::BI__avm_draw_text_P:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_text_p,
                            {TextState, Framebuffer});
  case AVM::BI__avm_draw_textfv:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_textfv,
                            {TextState, Framebuffer});
  case AVM::BI__avm_draw_textfv_P:
    return emitAVMIntrinsic(*this, E, Intrinsic::avm_draw_textfv_p,
                            {TextState, Framebuffer});
  }
}
