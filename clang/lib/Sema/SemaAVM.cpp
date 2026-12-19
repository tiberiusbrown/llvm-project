//===- SemaAVM.cpp - AVM builtin diagnostics ------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "clang/AST/Expr.h"
#include "clang/Basic/DiagnosticSema.h"
#include "clang/Basic/TargetBuiltins.h"
#include "clang/Sema/Sema.h"
#include "llvm/ADT/StringExtras.h"

using namespace clang;

// The interpreter reads a byte-packed argument stream. AVM %S and %P read
// three bytes, so applying the host printf checker could miss a mismatch
// that also shifts every subsequent argument.
namespace {
enum class FormatArg {
  Integer,
  Float,
  String,
  WideString,
  ProgramString,
  DataPointer,
  ProgramPointer,
  Count
};

static bool matchesFormatArg(ASTContext &Ctx, QualType Ty, FormatArg Kind,
                             unsigned Bits) {
  if (Kind == FormatArg::Integer)
    return Ty->isIntegralOrEnumerationType() && !Ty->isIncompleteType() &&
           Ctx.getTypeSize(Ty) == std::max(Bits, 16u);
  if (Kind == FormatArg::Float)
    return Ty->isRealFloatingType();
  if (Ty->isNullPtrType())
    return Kind == FormatArg::DataPointer;
  const auto *Ptr = Ty->getAs<PointerType>();
  if (!Ptr)
    return false;
  QualType Base = Ptr->getPointeeType();
  bool Program = Base->isFunctionType() ||
                 Ctx.getTargetAddressSpace(Base.getAddressSpace()) == 1;
  if (Program !=
      (Kind == FormatArg::ProgramString || Kind == FormatArg::ProgramPointer))
    return false;
  switch (Kind) {
  case FormatArg::String:
  case FormatArg::ProgramString:
    return Base->isCharType();
  case FormatArg::WideString:
    return Base->isWideCharType() ||
           Base->isSpecificBuiltinType(BuiltinType::UChar);
  case FormatArg::Count:
    return !Base.isConstQualified() && Base->isIntegerType() &&
           !Base->isIncompleteType() && Ctx.getTypeSize(Base) == Bits;
  case FormatArg::DataPointer:
  case FormatArg::ProgramPointer:
    return true;
  default:
    llvm_unreachable("non-pointer AVM format argument");
  }
}

static void checkAVMFormat(Sema &S, const CallExpr *Call, unsigned First) {
  const Expr *Fmt = Call->getArg(First - 1)->IgnoreParenImpCasts();
  if (const auto *Flash = dyn_cast<CallExpr>(Fmt);
      Flash && Flash->getBuiltinCallee() == AVM::BI__builtin_avm_flash_string)
    Fmt = Flash->getArg(0)->IgnoreParenImpCasts();
  const auto *Literal = dyn_cast<StringLiteral>(Fmt);
  if (!Literal || !Literal->isOrdinary() || Call->isTypeDependent() ||
      Call->containsUnexpandedParameterPack())
    return;

  unsigned Next = First;
  auto Consume = [&](FormatArg Kind, unsigned Bits, StringRef Expected) {
    if (Next == Call->getNumArgs()) {
      S.Diag(Fmt->getExprLoc(), diag::warn_printf_insufficient_data_args);
      return false;
    }
    const Expr *Arg = Call->getArg(Next++);
    if (!Arg->isTypeDependent() &&
        !matchesFormatArg(S.Context, Arg->getType(), Kind, Bits))
      S.Diag(Arg->getExprLoc(),
             diag::warn_format_conversion_argument_type_mismatch)
          << Expected << Arg->getType() << false << Arg->getSourceRange();
    return true;
  };

  StringRef Str = Literal->getString().split('\0').first;
  while (Str.contains('%')) {
    Str = Str.drop_front(Str.find('%'));
    StringRef Start = Str;
    Str = Str.drop_front();
    if (Str.consume_front('%'))
      continue;

    Str = Str.ltrim("-+ #0");
    auto Field = [&]() {
      if (Str.consume_front('*'))
        return Consume(FormatArg::Integer, 16, "int");
      Str = Str.ltrim("0123456789");
      return true;
    };
    if (!Field())
      return;
    bool Precision = Str.consume_front('.');
    if (Precision && !Field())
      return;
    bool HasField = Start.size() - Str.size() != 1;

    StringRef BeforeLength = Str;
    unsigned Bits = 16;
    if (Str.consume_front("hh"))
      Bits = 8;
    else if (Str.consume_front("ll") || Str.consume_front('j'))
      Bits = 64;
    else if (Str.consume_front('l'))
      Bits = 32;
    else if (Str.consume_front('w')) {
      Str.consume_front('f');
      StringRef Width = Str.take_while(llvm::isDigit);
      Str = Str.drop_front(Width.size());
      if (Width.empty() || Width.front() == '0' ||
          Width.getAsInteger(10, Bits) ||
          (Bits != 8 && Bits != 16 && Bits != 32 && Bits != 64))
        Bits = 0;
    } else if (!Str.empty() && StringRef("hztL").contains(Str.front()))
      Str = Str.drop_front();
    StringRef Length = BeforeLength.drop_back(Str.size());
    if (Str.empty()) {
      S.Diag(Fmt->getExprLoc(), diag::warn_printf_incomplete_specifier);
      return;
    }
    char Spec = Str.front();
    Str = Str.drop_front();
    FormatArg Kind;
    StringRef Expected;
    if (StringRef("diuoxXbB").contains(Spec) && Bits && Length != "L") {
      Kind = FormatArg::Integer;
      Expected = Bits == 64   ? "64-bit integer"
                 : Bits == 32 ? "32-bit integer"
                              : "16-bit integer";
    } else if (StringRef("fFeEgGaA").contains(Spec) &&
               (Length.empty() || Length == "l" || Length == "L")) {
      Kind = FormatArg::Float;
      Expected = "floating point";
    } else if (Spec == 'c' && !Precision && (Length.empty() || Length == "l")) {
      Kind = FormatArg::Integer;
      Bits = 16;
      Expected = "int";
    } else if (Spec == 's' && (Length.empty() || Length == "l")) {
      Kind = Length.empty() ? FormatArg::String : FormatArg::WideString;
      Expected = Length.empty() ? "char *" : "wchar_t *";
    } else if (Spec == 'S' && Length.empty()) {
      Kind = FormatArg::ProgramString;
      Expected = "program-space char *";
    } else if ((Spec == 'p' || Spec == 'P') && Length.empty()) {
      Kind = Spec == 'P' ? FormatArg::ProgramPointer : FormatArg::DataPointer;
      Expected = Spec == 'P' ? "program pointer" : "data pointer";
    } else if (Spec == 'n' && !HasField && Bits && Length != "L") {
      Kind = FormatArg::Count;
      Expected = "writable integer pointer of the specified width";
    } else {
      S.Diag(Fmt->getExprLoc(), diag::warn_format_invalid_conversion)
          << Start.drop_back(Str.size());
      return;
    }
    if (!Consume(Kind, Bits, Expected))
      return;
  }
  if (Next < Call->getNumArgs())
    S.Diag(Call->getArg(Next)->getExprLoc(),
           diag::warn_printf_data_arg_not_used);
}
} // namespace

bool Sema::CheckAVMBuiltinFunctionCall(unsigned BuiltinID, CallExpr *TheCall) {
  unsigned DataSourceArg;
  switch (BuiltinID) {
  default:
    return false;
  case AVM::BI__builtin_avm_termination_context: {
    const auto *FD = getCurFunctionDecl();
    if (!FD || !FD->getIdentifier() || FD->getName() != "_start") {
      Diag(TheCall->getExprLoc(), diag::err_avm_termination_context);
      return true;
    }
    return false;
  }
  case AVM::BI__builtin_avm_stack_dispatch: {
    if (checkArgCount(TheCall, 2))
      return true;
    Expr *Arg = TheCall->getArg(0);
    auto Converted = DefaultFunctionArrayLvalueConversion(Arg);
    if (Converted.isInvalid())
      return true;
    Arg = Converted.get();
    TheCall->setArg(0, Arg);
    const auto *PT = Arg->getType()->getAs<PointerType>();
    const auto *FT =
        PT ? PT->getPointeeType()->getAs<FunctionProtoType>() : nullptr;
    Expr::EvalResult Kind;
    if (!FT || !FT->getReturnType()->isVoidType() || FT->getNumParams() ||
        FT->isVariadic() || !TheCall->getArg(1)->EvaluateAsInt(Kind, Context) ||
        Kind.Val.getInt().isNegative() || Kind.Val.getInt().ugt(3)) {
      Diag(TheCall->getExprLoc(), diag::err_avm_stack_dispatch);
      return true;
    }
    return false;
  }
  case AVM::BI__builtin_avm_flash_string: {
    if (checkArgCount(TheCall, 1))
      return true;

    Expr *Arg = TheCall->getArg(0)->IgnoreParenImpCasts();
    // Function-name identifiers carry their spelling as a StringLiteral.
    // Normalize them here so flash storage and constant evaluation use the
    // same path as explicit literals, without first emitting a RAM array.
    if (auto *Name = dyn_cast<PredefinedExpr>(Arg)) {
      if (Name->isTypeDependent())
        return false;
      if (auto *Literal = Name->getFunctionName();
          Literal && Literal->getKind() == StringLiteralKind::Ordinary) {
        auto Converted = DefaultFunctionArrayLvalueConversion(Literal);
        if (Converted.isInvalid())
          return true;
        TheCall->setArg(0, Converted.get());
        return false;
      }
    }
    if (const auto *Literal = dyn_cast<StringLiteral>(Arg);
        Literal && Literal->getKind() == StringLiteralKind::Ordinary)
      return false;

    Diag(Arg->getExprLoc(), diag::err_avm_flash_string_literal)
        << Arg->getSourceRange();
    return true;
  }

  case AVM::BI__builtin_avm_debug_printf:
  case AVM::BI__avm_debug_printf:
  case AVM::BI__builtin_avm_debug_printf_p:
  case AVM::BI__avm_debug_printf_P:
  case AVM::BI__builtin_avm_snprintf:
  case AVM::BI__avm_snprintf:
  case AVM::BI__builtin_avm_snprintf_p:
  case AVM::BI__avm_snprintf_P:
  case AVM::BI__builtin_avm_draw_textf:
  case AVM::BI__avm_draw_textf:
  case AVM::BI__builtin_avm_draw_textf_p:
  case AVM::BI__avm_draw_textf_P: {
    bool Invalid = false;
    unsigned FirstVariadicArg = 3;
    if (BuiltinID == AVM::BI__builtin_avm_debug_printf ||
        BuiltinID == AVM::BI__avm_debug_printf ||
        BuiltinID == AVM::BI__builtin_avm_debug_printf_p ||
        BuiltinID == AVM::BI__avm_debug_printf_P)
      FirstVariadicArg = 1;

    if (TheCall->getNumArgs() < FirstVariadicArg)
      return true;
    for (unsigned I = FirstVariadicArg; I != TheCall->getNumArgs(); ++I) {
      Expr *Arg = TheCall->getArg(I);
      if (Arg->isTypeDependent())
        continue;
      QualType Ty = Arg->getType();
      if (Ty->isIntegerType() || Ty->isEnumeralType() ||
          Ty->isRealFloatingType() || Ty->isPointerType() ||
          Ty->isNullPtrType())
        continue;
      Diag(Arg->getExprLoc(), diag::err_avm_variadic_builtin_arg)
          << I + 1 << Ty << Arg->getSourceRange();
      Invalid = true;
    }
    if (!Invalid)
      checkAVMFormat(*this, TheCall, FirstVariadicArg);
    if (!Invalid && (BuiltinID == AVM::BI__builtin_avm_debug_printf ||
                     BuiltinID == AVM::BI__avm_debug_printf)) {
      DataSourceArg = 0;
      break;
    }
    return Invalid;
  }

  case AVM::BI__builtin_avm_debug_printfv:
  case AVM::BI__avm_debug_printfv:
    DataSourceArg = 0;
    break;
  case AVM::BI__avm_memcmp:
  case AVM::BI__avm_strcmp:
  case AVM::BI__avm_strncpy:
  case AVM::BI__avm_strncat:
    DataSourceArg = 1;
    break;
  case AVM::BI__avm_strlen:
    DataSourceArg = 0;
    break;
  }

  if (TheCall->getNumArgs() <= DataSourceArg)
    return false;

  Expr *Arg = TheCall->getArg(DataSourceArg)->IgnoreParenImpCasts();
  QualType ArgType = Arg->getType();
  const auto *ArgPointer = ArgType->getAs<PointerType>();
  if (!ArgPointer ||
      ArgPointer->getPointeeType().getAddressSpace() == LangAS::Default)
    return false;

  const FunctionDecl *Callee = TheCall->getDirectCallee();
  assert(Callee && Callee->getNumParams() > DataSourceArg &&
         "AVM builtin must have a direct declaration");
  QualType ParamType = Callee->getParamDecl(DataSourceArg)->getType();
  Diag(Arg->getExprLoc(), diag::err_typecheck_incompatible_address_space)
      << ArgType << ParamType << AssignmentAction::Passing
      << Arg->getSourceRange();
  return true;
}
