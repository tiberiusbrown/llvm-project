//===- AVMStackTargets.cpp - Conservative call targets --------------------===//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

#include "AVM.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/Analysis/SimplifyQuery.h"
#include "llvm/Analysis/ValueLatticeUtils.h"
#include "llvm/Analysis/ValueTracking.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/IR/ConstantRange.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/Dominators.h"
#include "llvm/IR/GlobalAlias.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Operator.h"
#include "llvm/Pass.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Transforms/IPO/CalledValuePropagation.h"
#include <optional>

using namespace llvm;

static cl::opt<unsigned> OffsetLimit(
    "avm-stack-offset-limit", cl::Hidden, cl::init(8),
    cl::desc("Offsets within one object that an AVM pointer value may keep"));
static cl::opt<unsigned> IterationLimit(
    "avm-stack-analysis-iterations", cl::Hidden, cl::init(256),
    cl::desc("Maximum fixed-point iterations for AVM pointer analysis"));

namespace {
bool isRegistration(const Function *F) {
  return F && (F->getName() == "__avm_register_local_dtor" ||
               F->getName() == "atexit");
}
// A constant that no program can write, so its initializer is its contents.
bool isConstantData(const Value *V) {
  auto *G = dyn_cast<GlobalVariable>(V);
  return G && G->isConstant() && G->hasDefinitiveInitializer();
}
// Flow-insensitive, field-sensitive may-points-to analysis. A location is an
// allocation/global and a byte offset. Unknown offsets conservatively taint
// the whole object. Unknown addresses can alias escaped objects, but cannot
// alias an alloca whose address never escaped. No executable IR is changed.
using Location = std::pair<const Value *, int64_t>;
constexpr int64_t AnyOffset = INT64_MIN;
struct Pointers {
  bool Unknown = false;
  SmallVector<Function *, 4> Functions;
  SmallVector<Location, 4> Locations;
  // Constant function tables that the value may hold any entry of. A table
  // stands for its entries, however many it has, which keeps large dispatch
  // tables cheap to carry.
  SmallVector<const GlobalVariable *, 1> Tables;

  static Pointers unknown() {
    Pointers P;
    P.Unknown = true;
    return P;
  }
  void forgetOffsets() {
    SmallVector<Location, 4> Objects;
    for (Location L : Locations) {
      L.second = AnyOffset;
      if (!is_contained(Objects, L))
        Objects.push_back(L);
    }
    Locations = std::move(Objects);
  }
  void forgetOffsets(const Value *Object) {
    erase_if(Locations, [&](Location L) { return L.first == Object; });
    Locations.emplace_back(Object, AnyOffset);
  }
  // Nothing else is bounded: a program has only so many functions, tables and
  // objects, so those sets stop growing on their own.
  bool merge(const Pointers &Other) {
    bool Changed = false;
    if (Other.Unknown && !Unknown) {
      Unknown = Changed = true;
      // Retain location provenance even at top so escapes cannot hide an
      // alias to a previously protected alloca. Top values never prove calls.
      forgetOffsets();
    }
    for (Function *F : Other.Functions)
      if (!Unknown && !is_contained(Functions, F)) {
        Functions.push_back(F);
        Changed = true;
      }
    for (const GlobalVariable *T : Other.Tables)
      if (!Unknown && !is_contained(Tables, T)) {
        Tables.push_back(T);
        Changed = true;
      }
    for (Location L : Other.Locations) {
      if (Unknown)
        L.second = AnyOffset;
      // A forgotten offset covers every offset within its object.
      if (is_contained(Locations, Location(L.first, AnyOffset)) ||
          is_contained(Locations, L))
        continue;
      Locations.push_back(L);
      Changed = true;
      // A pointer induction variable, such as a loop's pointer into an array,
      // gains an offset in every pass of the analysis. Forgetting the offsets
      // of that object ends its growth and still names it.
      if (L.second != AnyOffset && count_if(Locations, [&](Location Held) {
                                     return Held.first == L.first;
                                   }) > OffsetLimit)
        forgetOffsets(L.first);
    }
    return Changed;
  }
};
struct Cell {
  Pointers Value;
  uint64_t Size;
};

class PointerAnalysis {
  Module &M;
  const DataLayout &DL;
  DenseMap<const Value *, Pointers> Values, Returns;
  DenseMap<Location, Cell> Memory;
  SmallPtrSet<const Value *, 32> Escaped, Tainted;
  SmallVector<Instruction *, 0> Instructions;
  // The entries of each constant examined as a function table, or null for a
  // constant that holds some other pointer.
  using FunctionTable = SmallSetVector<Function *, 8>;
  DenseMap<const GlobalVariable *, std::unique_ptr<FunctionTable>>
      FunctionTables;
  // The globals whose initial pointers are recorded as memory cells.
  SmallPtrSet<const GlobalVariable *, 32> Initialized;
  bool Changed = false;

  void merge(const Value *V, const Pointers &P) {
    Changed |= Values[V].merge(P);
  }
  void taint(const Value *Object) {
    if (auto *G = dyn_cast<GlobalVariable>(Object); G && G->isConstant())
      return; // Writing immutable storage is undefined behavior.
    Changed |= Tainted.insert(Object).second;
  }
  void escape(const Pointers &P) {
    for (Location L : P.Locations)
      Changed |= Escaped.insert(L.first).second;
  }
  void taintEscaped() {
    for (const Value *V : Escaped)
      taint(V);
  }
  Pointers offset(Pointers P, const GEPOperator &G) {
    APInt N(DL.getIndexSizeInBits(G.getPointerAddressSpace()), 0);
    bool Constant = G.accumulateConstantOffset(DL, N);
    int64_t Delta = Constant ? N.getSExtValue() : AnyOffset;
    // Functions and table entries denote exact entry points. Only object
    // locations below can represent a displacement from their base.
    if (Delta != 0 && (!P.Functions.empty() || !P.Tables.empty()))
      P.merge(Pointers::unknown());
    for (Location &L : P.Locations) {
      if (L.second == AnyOffset || Delta == AnyOffset ||
          (Delta > 0 && L.second > INT64_MAX - Delta) ||
          (Delta < 0 && L.second < INT64_MIN - Delta))
        L.second = AnyOffset;
      else
        L.second += Delta;
    }
    return P;
  }
  Pointers value(const Value *V) {
    if (isa<InlineAsm>(V))
      return Pointers::unknown();
    if (auto *F = dyn_cast<Function>(V)) {
      Pointers P;
      P.Functions.push_back(const_cast<Function *>(F));
      return P;
    }
    if (isa<GlobalVariable>(V) || isa<AllocaInst>(V)) {
      Pointers P;
      P.Locations.emplace_back(V, 0);
      return P;
    }
    if (auto *A = dyn_cast<GlobalAlias>(V))
      return A->getAliasee() ? value(A->getAliasee()) : Pointers::unknown();
    if (isa<ConstantPointerNull>(V) || isa<UndefValue>(V) ||
        isa<PoisonValue>(V))
      return {}; // Calling null, undef, or poison is undefined behavior.
    if (auto *C = dyn_cast<ConstantExpr>(V)) {
      if (auto *G = dyn_cast<GEPOperator>(C))
        return offset(value(G->getPointerOperand()), *G);
      if (C->isCast() && C->getOperand(0)->getType()->isPointerTy() &&
          C->getType()->isPointerTy())
        return value(C->getOperand(0));
      return Pointers::unknown();
    }
    if (isa<Constant>(V))
      return Pointers::unknown();
    return Values.lookup(V);
  }
  Cell &cell(Location L, uint64_t Size) {
    auto [It, New] = Memory.try_emplace(L, Cell{{}, Size});
    Changed |= New;
    Cell &C = It->second;
    if (C.Size != Size || L.second == AnyOffset || Tainted.contains(L.first))
      Changed |= C.Value.merge(Pointers::unknown());
    if (auto *G = dyn_cast<GlobalVariable>(L.first)) {
      if (!G->hasDefinitiveInitializer() ||
          (!G->isConstant() && !G->hasLocalLinkage()) ||
          (New && !G->getInitializer()->isNullValue()))
        Changed |= C.Value.merge(Pointers::unknown());
    }
    return C;
  }
  void initialize(const Value *Object, Constant *C, uint64_t Offset) {
    Type *T = C->getType();
    if (T->isPointerTy()) {
      // Initialize directly, before an on-demand load can conservatively
      // classify an unrecognized representation as unknown.
      Memory[{Object, int64_t(Offset)}] = {
          value(C), DL.getTypeStoreSize(T).getFixedValue()};
      if (Escaped.contains(Object) &&
          !cast<GlobalVariable>(Object)->isConstant())
        Memory[{Object, int64_t(Offset)}].Value = Pointers::unknown();
      return;
    }
    if (auto *ST = dyn_cast<StructType>(T)) {
      const StructLayout *Layout = DL.getStructLayout(ST);
      for (unsigned I = 0; I < ST->getNumElements(); ++I)
        if (Constant *Elt = C->getAggregateElement(I))
          initialize(Object, Elt, Offset + Layout->getElementOffset(I));
    } else if (auto *AT = dyn_cast<ArrayType>(T)) {
      uint64_t Size = DL.getTypeAllocSize(AT->getElementType()).getFixedValue();
      for (unsigned I = 0; I < AT->getNumElements(); ++I)
        if (Constant *Elt = C->getAggregateElement(I))
          initialize(Object, Elt, Offset + I * Size);
    }
  }
  void initializeGlobal(const GlobalVariable *G) {
    if (G->hasInitializer() && Initialized.insert(G).second)
      initialize(G, const_cast<Constant *>(G->getInitializer()), 0);
  }
  // Recognize whole-element addressing, including InstCombine's byte-array
  // GEPs. Merely knowing the underlying object is insufficient: byte offsets
  // and wrapped index multiplications could load across pointer cells. A
  // pointer that a loop advances is aligned if every way into the loop is
  // aligned and every step adds whole elements, so a PHI already being examined
  // is assumed to be. Any failure fails the whole query.
  bool elementOffsets(const Value *V, uint64_t Size,
                      SmallPtrSetImpl<const PHINode *> &Phis,
                      unsigned Depth = 0) {
    if (Depth > 16)
      return false;
    if (isa<GlobalVariable>(V))
      return true;
    // An address read from memory, such as a table listed in another table, is
    // aligned if all that it may hold starts an element. This is checked in
    // each pass: a pointer found later can only add an unknown result.
    if (isa<LoadInst>(V)) {
      Pointers P = value(V);
      return !P.Unknown && P.Functions.empty() && P.Tables.empty() &&
             all_of(P.Locations, [&](Location L) {
               return L.second != AnyOffset && L.second % int64_t(Size) == 0;
             });
    }
    if (auto *G = dyn_cast<GEPOperator>(V)) {
      unsigned Bits = DL.getIndexSizeInBits(G->getPointerAddressSpace());
      if (Bits > 64)
        return false;
      SmallMapVector<Value *, APInt, 4> Terms;
      APInt Constant(Bits, 0);
      if (!G->collectOffset(DL, Bits, Terms, Constant) ||
          Constant.srem(APInt(Bits, Size)) != 0)
        return false;
      APInt Min = Constant.sext(128), Max = Min;
      for (auto &[Index, Scale] : Terms) {
        if (Index->getType()->getIntegerBitWidth() > Bits ||
            Scale.srem(APInt(Bits, Size)) != 0)
          return false;
        ConstantRange Range =
            computeConstantRange(Index, true, SimplifyQuery(DL));
        APInt Lo = Range.getSignedMin().sextOrTrunc(Bits).sext(128);
        APInt Hi = Range.getSignedMax().sextOrTrunc(Bits).sext(128);
        APInt Factor = Scale.sext(128);
        APInt A = Lo * Factor, B = Hi * Factor;
        bool Overflow;
        Min = Min.sadd_ov(A.slt(B) ? A : B, Overflow);
        if (Overflow)
          return false;
        Max = Max.sadd_ov(A.sgt(B) ? A : B, Overflow);
        if (Overflow)
          return false;
      }
      if (!Min.isSignedIntN(Bits) || !Max.isSignedIntN(Bits))
        return false;
      return elementOffsets(G->getPointerOperand(), Size, Phis, Depth + 1);
    }
    if (auto *P = dyn_cast<PHINode>(V)) {
      if (!Phis.insert(P).second)
        return true;
      for (Value *Incoming : P->incoming_values())
        if (!elementOffsets(Incoming, Size, Phis, Depth + 1))
          return false;
      return true;
    }
    if (auto *S = dyn_cast<SelectInst>(V))
      return elementOffsets(S->getTrueValue(), Size, Phis, Depth + 1) &&
             elementOffsets(S->getFalseValue(), Size, Phis, Depth + 1);
    if (auto *C = dyn_cast<CastInst>(V))
      if (C->getOperand(0)->getType()->isPointerTy())
        return elementOffsets(C->getOperand(0), Size, Phis, Depth + 1);
    return false;
  }
  bool pointerElements(Type *T, uint64_t Size) {
    if (T->isPointerTy())
      return DL.getTypeAllocSize(T) == Size;
    if (auto *A = dyn_cast<ArrayType>(T))
      return pointerElements(A->getElementType(), Size);
    if (auto *S = dyn_cast<StructType>(T)) {
      const StructLayout *Layout = DL.getStructLayout(S);
      if (Layout->hasPadding())
        return false;
      for (Type *Element : S->elements())
        if (!pointerElements(Element, Size))
          return false;
      return true;
    }
    return false;
  }
  // Adds the functions that a constant's pointers name, or fails if one of them
  // is anything but a function or null.
  bool tableEntries(const Constant *C, FunctionTable &Entries) {
    Type *T = C->getType();
    if (T->isPointerTy()) {
      Pointers P = value(C);
      if (P.Unknown || !P.Locations.empty())
        return false;
      Entries.insert(P.Functions.begin(), P.Functions.end());
      return true;
    }
    uint64_t Count;
    if (auto *A = dyn_cast<ArrayType>(T))
      Count = A->getNumElements();
    else if (auto *S = dyn_cast<StructType>(T))
      Count = S->getNumElements();
    else
      return false;
    for (uint64_t I = 0; I < Count; ++I) {
      const Constant *Element = C->getAggregateElement(I);
      if (!Element || !tableEntries(Element, Entries))
        return false;
    }
    return true;
  }
  const FunctionTable *functionTable(const GlobalVariable *G) {
    auto [It, New] = FunctionTables.try_emplace(G);
    if (New) {
      auto Entries = std::make_unique<FunctionTable>();
      if (tableEntries(G->getInitializer(), *Entries))
        It->second = std::move(Entries);
    }
    return It->second.get();
  }
  // Whether a load reaches past a constant, which is undefined. The analysis
  // does not know where a loop stops, so a pointer that walks a constant table
  // gains offsets beyond its end.
  bool outsideConstant(Location L, uint64_t Size) {
    if (!isConstantData(L.first))
      return false;
    uint64_t Bytes =
        DL.getTypeAllocSize(cast<GlobalVariable>(L.first)->getValueType())
            .getFixedValue();
    return L.second < 0 || uint64_t(L.second) > Bytes ||
           Size > Bytes - uint64_t(L.second);
  }
  Pointers load(const Pointers &Address, uint64_t Size, const Value *Source) {
    Pointers Result;
    if (Address.Unknown || !Address.Functions.empty() ||
        !Address.Tables.empty())
      Result = Pointers::unknown();
    std::optional<bool> Aligned;
    for (Location L : Address.Locations) {
      auto *G = dyn_cast<GlobalVariable>(L.first);
      if (G)
        initializeGlobal(G);
      if (L.second == AnyOffset) {
        if (!Aligned) {
          SmallPtrSet<const PHINode *, 4> Phis;
          Aligned = elementOffsets(Source, Size, Phis);
        }
        if (!G || !G->isConstant() || !G->hasDefinitiveInitializer() ||
            !pointerElements(G->getValueType(), Size) || !*Aligned) {
          Result.merge(Pointers::unknown());
        } else if (functionTable(G)) {
          Pointers Entry;
          Entry.Tables.push_back(G);
          Result.merge(Entry);
        } else {
          for (auto &[Location, C] : Memory)
            if (Location.first == G)
              Result.merge(C.Value);
        }
      } else if (!outsideConstant(L, Size))
        Result.merge(cell(L, Size).Value);
    }
    return Result;
  }
  // Byte writes/copies must overlap complete pointer cells. Partial writes or
  // differently sized pointers become unknown instead of inventing a target.
  static bool overlaps(int64_t A, uint64_t AS, int64_t B, uint64_t BS) {
    return A == AnyOffset || B == AnyOffset ||
           (A < B ? uint64_t(B) - uint64_t(A) < AS
                  : uint64_t(A) - uint64_t(B) < BS);
  }
  void write(const Pointers &Address, const Pointers *P, uint64_t Size) {
    if (Address.Unknown) {
      if (P)
        escape(*P);
      taintEscaped();
    }
    for (Location L : Address.Locations) {
      if (L.second == AnyOffset) {
        taint(L.first);
        if (P)
          escape(*P);
        continue;
      }
      if (P) {
        Changed |= cell(L, Size).Value.merge(*P);
        if (Escaped.contains(L.first))
          escape(*P);
      }
      for (auto &[Other, C] : Memory)
        if (Other.first == L.first &&
            overlaps(L.second, Size, Other.second, C.Size) &&
            (!P || L.second != Other.second || Size != C.Size))
          Changed |= C.Value.merge(Pointers::unknown());
    }
  }
  void copy(MemTransferInst &I) {
    Pointers Dst = value(I.getDest()), Src = value(I.getSource());
    auto *N = dyn_cast<ConstantInt>(I.getLength());
    if (!N || N->getValue().getActiveBits() > 63 || I.isVolatile()) {
      write(Dst, nullptr, UINT64_MAX);
      return;
    }
    uint64_t Size = N->getZExtValue();
    if (!Size)
      return;
    if (Dst.Unknown) {
      escape(Src);
      taintEscaped();
    }
    // Snapshot keys: on-demand source/destination cells can rehash Memory.
    SmallVector<std::pair<Location, uint64_t>, 0> Cells;
    for (auto &[L, C] : Memory)
      Cells.emplace_back(L, C.Size);
    for (Location D : Dst.Locations) {
      if (D.second == AnyOffset || Src.Unknown || !Src.Functions.empty() ||
          !Src.Tables.empty()) {
        taint(D.first);
        continue;
      }
      for (Location S : Src.Locations) {
        if (S.second == AnyOffset) {
          taint(D.first);
          continue;
        }
        // Both directions matter: a destination load can expose a previously
        // unseen source cell, while a source initializer can expose a dest
        // cell.
        for (auto [L, Width] : Cells) {
          bool FromSource = L.first == S.first;
          if (!FromSource && L.first != D.first)
            continue;
          int64_t Begin = FromSource ? S.second : D.second;
          if (!overlaps(Begin, Size, L.second, Width))
            continue;
          if (L.second < Begin || uint64_t(L.second - Begin) > Size ||
              Width > Size - uint64_t(L.second - Begin)) {
            taint(D.first);
            continue;
          }
          int64_t Delta = L.second - Begin;
          Pointers P = cell({S.first, S.second + Delta}, Width).Value;
          Pointers Address;
          Address.Locations.emplace_back(D.first, D.second + Delta);
          write(Address, &P, Width);
        }
      }
    }
  }
  void call(CallBase &CB) {
    if (auto *MT = dyn_cast<MemTransferInst>(&CB)) {
      copy(*MT);
      return;
    }
    if (auto *MS = dyn_cast<MemSetInst>(&CB)) {
      auto *N = dyn_cast<ConstantInt>(MS->getLength());
      write(value(MS->getDest()), nullptr,
            N ? N->getLimitedValue() : UINT64_MAX);
      return;
    }
    if (auto *II = dyn_cast<IntrinsicInst>(&CB)) {
      if (II->getIntrinsicID() == Intrinsic::lifetime_start ||
          II->getIntrinsicID() == Intrinsic::lifetime_end ||
          II->getIntrinsicID() == Intrinsic::assume ||
          isa<DbgInfoIntrinsic>(II))
        return;
    }
    Pointers Callees = value(CB.getCalledOperand());
    bool Unknown = Callees.Unknown || !Callees.Locations.empty();
    Pointers Result;
    SmallVector<Function *, 8> Candidates(Callees.Functions.begin(),
                                          Callees.Functions.end());
    for (const GlobalVariable *T : Callees.Tables)
      append_range(Candidates, *functionTable(T));
    for (Function *F : Candidates) {
      if (F->isDeclaration() || !F->hasExactDefinition()) {
        Unknown = true;
        continue;
      }
      unsigned Count = std::min<unsigned>(CB.arg_size(), F->arg_size());
      for (unsigned A = 0; A < Count; ++A)
        if (F->getArg(A)->getType()->isPointerTy()) {
          if (CB.getArgOperand(A)->getType()->isPointerTy())
            merge(F->getArg(A), value(CB.getArgOperand(A)));
          else
            merge(F->getArg(A), Pointers::unknown());
        }
      if (CB.getType()->isPointerTy())
        Result.merge(Returns.lookup(F));
    }
    if (Unknown) {
      Result.merge(Pointers::unknown());
      for (Value *Arg : CB.args())
        if (Arg->getType()->isPointerTy()) {
          Pointers P = value(Arg);
          escape(P);
          if (!CB.onlyReadsMemory())
            for (Location L : P.Locations)
              taint(L.first);
        }
      if (!CB.onlyReadsMemory())
        taintEscaped();
      if (CB.isInlineAsm() && !CB.onlyReadsMemory() &&
          !cast<InlineAsm>(CB.getCalledOperand())->getAsmString().empty()) {
        // Assembly with arbitrary memory effects may name private globals or
        // access SP directly without an IR pointer operand.
        for (GlobalVariable &G : M.globals())
          taint(&G);
        for (Instruction *I : Instructions)
          if (isa<AllocaInst>(I)) {
            Changed |= Escaped.insert(I).second;
            taint(I);
          }
      }
    }
    if (CB.getType()->isPointerTy())
      merge(&CB, Result);
  }
  void instruction(Instruction &I) {
    if (auto *CB = dyn_cast<CallBase>(&I)) {
      call(*CB);
    } else if (auto *S = dyn_cast<StoreInst>(&I)) {
      Pointers Address = value(S->getPointerOperand());
      Pointers P;
      bool IsPointer = S->getValueOperand()->getType()->isPointerTy();
      if (IsPointer) {
        P = value(S->getValueOperand());
        if (S->isVolatile() || S->isAtomic())
          P.merge(Pointers::unknown());
      }
      write(
          Address, IsPointer ? &P : nullptr,
          DL.getTypeStoreSize(S->getValueOperand()->getType()).getFixedValue());
    } else if (auto *R = dyn_cast<ReturnInst>(&I)) {
      if (R->getReturnValue() &&
          R->getReturnValue()->getType()->isPointerTy()) {
        Pointers P = value(R->getReturnValue());
        Changed |= Returns[R->getFunction()].merge(P);
        if (!R->getFunction()->hasLocalLinkage())
          escape(P);
      }
    } else if (isa<PtrToIntInst>(&I)) {
      escape(value(I.getOperand(0)));
    } else if (isa<AtomicRMWInst, AtomicCmpXchgInst>(&I)) {
      write(value(I.getOperand(0)), nullptr, UINT64_MAX);
      for (Value *Op : I.operands())
        if (Op->getType()->isPointerTy())
          escape(value(Op));
    } else if (I.getType()->isPointerTy()) {
      Pointers P;
      if (auto *G = dyn_cast<GetElementPtrInst>(&I)) {
        P = offset(value(G->getPointerOperand()), *cast<GEPOperator>(G));
      } else if (auto *L = dyn_cast<LoadInst>(&I)) {
        P = load(value(L->getPointerOperand()),
                 DL.getTypeStoreSize(L->getType()).getFixedValue(),
                 L->getPointerOperand());
        if (L->isVolatile() || L->isAtomic())
          P.merge(Pointers::unknown());
      } else if (auto *Phi = dyn_cast<PHINode>(&I)) {
        for (Value *V : Phi->incoming_values())
          P.merge(value(V));
      } else if (auto *S = dyn_cast<SelectInst>(&I)) {
        P = value(S->getTrueValue());
        P.merge(value(S->getFalseValue()));
      } else if (isa<BitCastInst, AddrSpaceCastInst>(&I)) {
        P = value(I.getOperand(0));
      } else if (isa<AllocaInst>(&I)) {
        return;
      } else {
        P = Pointers::unknown();
      }
      merge(&I, P);
    } else {
      // Pointer-bearing aggregates and unsupported operations can transport
      // addresses outside the modeled pointer SSA graph.
      for (Value *Op : I.operands())
        if (Op->getType()->isPointerTy() &&
            !isa<ICmpInst, CondBrInst, UncondBrInst>(&I))
          escape(value(Op));
    }
  }

public:
  explicit PointerAnalysis(Module &M) : M(M), DL(M.getDataLayout()) {}
  bool run() {
    for (GlobalAlias &A : M.aliases())
      if (!A.hasLocalLinkage() && A.getAliasee())
        escape(value(A.getAliasee()));
    for (GlobalVariable &G : M.globals()) {
      if (!G.hasLocalLinkage() && !G.isConstant())
        Escaped.insert(&G);
      initializeGlobal(&G);
    }
    for (Function &F : M) {
      if (!canTrackArgumentsInterprocedurally(&F))
        for (Argument &A : F.args())
          if (A.getType()->isPointerTy())
            Values[&A] = Pointers::unknown();
      for (Instruction &I : instructions(F))
        Instructions.push_back(&I);
    }
    for (unsigned Iteration = 0; Iteration < IterationLimit; ++Iteration) {
      Changed = false;
      // An escaped object's stored pointers can expose further objects. A
      // tainted object can receive arbitrary new pointers from outside IR.
      for (auto &[L, C] : Memory) {
        if (Escaped.contains(L.first))
          escape(C.Value);
        if (Tainted.contains(L.first))
          Changed |= C.Value.merge(Pointers::unknown());
      }
      for (Instruction *I : Instructions)
        instruction(*I);
      if (!Changed)
        return true;
    }
    return false; // No partial fixed point may be used as a complete proof.
  }
  // Answers every query from constant data alone, if it can: a query's value
  // must come from constants through loads, address arithmetic, casts, selects
  // and PHIs, with every load reading a constant. Those instructions are
  // evaluated by the same rules as in run(), and nothing else is examined, so
  // writes elsewhere in the program need no tracing. Returns false if any query
  // needs the whole-program analysis, which a new analysis must then run.
  bool resolveFromConstants(ArrayRef<const Value *> Queries) {
    SmallVector<Instruction *, 0> Slice;
    SmallPtrSet<const Value *, 32> Seen;
    SmallVector<const Value *, 32> Work(Queries.begin(), Queries.end());
    while (!Work.empty()) {
      const Value *V = Work.pop_back_val();
      if (isa<Constant>(V) || !Seen.insert(V).second)
        continue;
      auto *I = dyn_cast<Instruction>(V);
      if (!I || !I->getType()->isPointerTy())
        return false; // An argument, for instance, depends on the callers.
      if (auto *L = dyn_cast<LoadInst>(I)) {
        if (L->isVolatile() || L->isAtomic())
          return false;
        Work.push_back(L->getPointerOperand());
      } else if (auto *G = dyn_cast<GetElementPtrInst>(I)) {
        Work.push_back(G->getPointerOperand());
      } else if (auto *S = dyn_cast<SelectInst>(I)) {
        Work.append({S->getTrueValue(), S->getFalseValue()});
      } else if (auto *P = dyn_cast<PHINode>(I)) {
        Work.append(P->op_begin(), P->op_end());
      } else if (isa<BitCastInst, AddrSpaceCastInst>(I)) {
        Work.push_back(I->getOperand(0));
      } else {
        return false;
      }
      Slice.push_back(const_cast<Instruction *>(I));
    }
    bool Converged = false;
    for (unsigned Iteration = 0; Iteration < IterationLimit && !Converged;
         ++Iteration) {
      Changed = false;
      // Operands were reached after their users.
      for (Instruction *I : reverse(Slice))
        instruction(*I);
      Converged = !Changed;
    }
    if (!Converged)
      return false;
    // Only now is every address known.
    for (Instruction *I : Slice)
      if (auto *L = dyn_cast<LoadInst>(I)) {
        Pointers Address = value(L->getPointerOperand());
        if (Address.Unknown || !all_of(Address.Locations, [](Location A) {
              return isConstantData(A.first);
            }))
          return false;
      }
    return all_of(Queries, [&](const Value *Query) {
      Pointers P = targets(Query);
      return !P.Unknown && P.Locations.empty() && !P.Functions.empty();
    });
  }
  // The value, with each table that it names expanded into the table's entries.
  Pointers targets(const Value *V) {
    Pointers P = value(V);
    FunctionTable All(P.Functions.begin(), P.Functions.end());
    for (const GlobalVariable *T : P.Tables)
      All.insert_range(*functionTable(T));
    P.Functions.assign(All.begin(), All.end());
    P.Tables.clear();
    return P;
  }
};

// Collects the values that annotating the module will ask the pointer analysis
// about: the targets of indirect calls without a proven set, and the functions
// that registrations register. Returns false if some question cannot be listed
// before it is answered.
bool annotationQueries(Module &M, SmallVectorImpl<const Value *> &Queries) {
  for (Function &F : M)
    for (Instruction &I : instructions(F)) {
      auto *CB = dyn_cast<CallBase>(&I);
      if (!CB)
        continue;
      Value *Callee = CB->getCalledOperand();
      if (auto *Direct =
              dyn_cast<Function>(Callee->stripPointerCastsAndAliases())) {
        if (isRegistration(Direct) && CB->arg_size())
          Queries.push_back(CB->getArgOperand(0));
      } else if (CB->isIndirectCall() &&
                 !CB->getMetadata("avm.stack.dispatch")) {
        MDNode *Proven = CB->getMetadata(LLVMContext::MD_callees);
        if (!Proven)
          Queries.push_back(Callee);
        else
          for (const MDOperand &Target : Proven->operands())
            if (isRegistration(mdconst::extract_or_null<Function>(Target)))
              return false;
      }
    }
  return true;
}

class AVMStackTargets final : public ModulePass {
public:
  static char ID;
  AVMStackTargets() : ModulePass(ID) {}
  bool runOnModule(Module &M) override {
    ModuleAnalysisManager AM;
    CalledValuePropagationPass().run(M, AM);
    // Constant data alone usually answers every question, as it does when each
    // indirect call loads from a constant table. Tracing every pointer in the
    // program costs far more, so it runs only for a module that needs it.
    std::optional<PointerAnalysis> Analysis(std::in_place, M);
    SmallVector<const Value *, 32> Queries;
    bool Converged =
        annotationQueries(M, Queries) &&
        Analysis->resolveFromConstants(Queries) &&
        // A call that can only register needs its argument asked about too.
        none_of(Queries, [&](const Value *Query) {
          Pointers P = Analysis->targets(Query);
          return P.Functions.size() == 1 && isRegistration(P.Functions.front());
        });
    if (!Converged) {
      Analysis.emplace(M);
      Converged = Analysis->run();
    }
    LLVMContext &C = M.getContext();
    auto number = [&](unsigned N) {
      return MDNode::get(
          C, ConstantAsMetadata::get(ConstantInt::get(Type::getInt32Ty(C), N)));
    };
    for (Function &F : M) {
      if (F.isDeclaration())
        continue;
      DominatorTree DT(F);
      SmallVector<Metadata *, 4> Registrations;
      for (Instruction &I : instructions(F)) {
        auto *CB = dyn_cast<CallBase>(&I);
        if (!CB)
          continue;
        auto *Direct = dyn_cast<Function>(
            CB->getCalledOperand()->stripPointerCastsAndAliases());
        if (Direct && Direct->hasExternalWeakLinkage() &&
            !CB->getMetadata("avm.stack.dispatch")) {
          // Only a proven non-null control-flow edge permits skipping a weak
          // reference. An unguarded undefined weak call stays a gap.
          for (BasicBlock &B : F) {
            auto *Br = dyn_cast<CondBrInst>(B.getTerminator());
            if (!Br)
              continue;
            auto *Cmp = dyn_cast<ICmpInst>(Br->getCondition());
            if (!Cmp || !Cmp->isEquality())
              continue;
            Value *L = Cmp->getOperand(0), *R = Cmp->getOperand(1);
            if (isa<ConstantPointerNull>(L))
              std::swap(L, R);
            if (L->stripPointerCasts() != Direct ||
                !isa<ConstantPointerNull>(R))
              continue;
            unsigned NonNull = Cmp->getPredicate() == ICmpInst::ICMP_NE ? 0 : 1;
            if (DT.dominates(BasicBlockEdge(&B, Br->getSuccessor(NonNull)),
                             CB->getParent())) {
              CB->setMetadata("avm.stack.dispatch",
                              number(AVM::StackCallGuardedWeak));
              break;
            }
          }
        }
        Function *Registration = Direct;
        if (!Registration && Converged) {
          Pointers Callees = Analysis->targets(CB->getCalledOperand());
          if (!Callees.Unknown && Callees.Locations.empty() &&
              Callees.Functions.size() == 1)
            Registration = Callees.Functions.front();
        }
        if (isRegistration(Registration)) {
          Pointers P = Converged && CB->arg_size()
                           ? Analysis->targets(CB->getArgOperand(0))
                           : Pointers::unknown();
          SmallVector<Metadata *, 4> Set;
          if (P.Unknown || !P.Locations.empty())
            Set.push_back(ConstantAsMetadata::get(
                ConstantInt::get(Type::getInt32Ty(C), 1)));
          else {
            llvm::sort(P.Functions, [](Function *A, Function *B) {
              return A->getName() < B->getName();
            });
            for (Function *Target : P.Functions)
              Set.push_back(ValueAsMetadata::get(Target));
          }
          Registrations.push_back(MDNode::get(C, Set));
        }
        if (!CB->isIndirectCall() || CB->getMetadata(LLVMContext::MD_callees) ||
            CB->getMetadata("avm.stack.dispatch"))
          continue;
        Pointers P = Analysis->targets(CB->getCalledOperand());
        if (Converged && !P.Unknown && P.Locations.empty() &&
            !P.Functions.empty()) {
          llvm::sort(P.Functions, [](Function *A, Function *B) {
            return A->getName() < B->getName();
          });
          CB->setMetadata(LLVMContext::MD_callees,
                          MDBuilder(C).createCallees(P.Functions));
        } else {
          CB->setMetadata("avm.stack.gap",
                          number(!Converged ? AVM::StackGapIterationLimit
                                            : AVM::StackGapPointerFlow));
        }
      }
      F.setMetadata("avm.stack.registrations",
                    Registrations.empty() ? nullptr
                                          : MDNode::get(C, Registrations));
    }
    return true;
  }
  StringRef getPassName() const override { return "AVM stack call targets"; }
};
char AVMStackTargets::ID = 0;
} // namespace

ModulePass *llvm::createAVMStackTargetsPass() { return new AVMStackTargets(); }
