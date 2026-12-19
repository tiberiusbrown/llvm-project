//===- AVMCallLowering.cpp - AVM calling convention lowering --------------===//

#include "AVMISelLowering.h"
#include "AVMMachineFunctionInfo.h"
#include "AVMRegisterInfo.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/AVM.h"
#include "llvm/CodeGen/CallingConvLower.h"
#include "llvm/CodeGen/MachineFrameInfo.h"
#include "llvm/CodeGen/MachineFunction.h"
#include "llvm/CodeGen/MachineRegisterInfo.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/CodeGen/TargetRegisterInfo.h"
#include "llvm/CodeGen/TargetSubtargetInfo.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"
#include <optional>

using namespace llvm;

namespace {
constexpr MCPhysReg AVMArgUnits[] = {AVM::R4, AVM::R5, AVM::R6, AVM::R7};
constexpr MCPhysReg AVMArgPairs[] = {AVM::R4R5, AVM::R6R7};

static bool isProgramPointer(const ISD::ArgFlagsTy &Flags) {
  return Flags.isPointer() && Flags.getPointerAddrSpace() == 1;
}

// Classify the whole argument before assigning its legalized parts. Its
// register container and the bytes stored on the stack have different sizes.
struct ArgumentLayout {
  uint64_t Bits;
  unsigned Units;
  unsigned StackBytes;

  template <typename ArgT>
  explicit ArgumentLayout(const ArgT &Arg)
      : Bits(isProgramPointer(Arg.Flags) ? AVM::ProgramAddressBits
                                         : Arg.ArgVT.getFixedSizeInBits()),
        Units(Bits <= 16   ? 1
              : Bits <= 32 ? 2
                           : 4),
        StackBytes(divideCeil(Bits, uint64_t(8))) {
    if (Bits > 64)
      report_fatal_error("unsupported AVM scalar argument size");
  }

  MVT stackPartType(MVT ValVT, unsigned Offset) const {
    assert(Offset < StackBytes && "argument part exceeds its stack slot");
    unsigned Remaining = StackBytes - Offset;
    if (Remaining < ValVT.getStoreSize())
      return MVT::getIntegerVT(Remaining * 8);
    return ValVT;
  }
};

static MCPhysReg getAVMArgRegister(unsigned Unit, MVT VT) {
  if (VT == MVT::i32 || VT == MVT::f32) {
    assert(Unit % 2 == 0 && Unit < 4 && "unaligned AVM pair argument");
    return AVMArgPairs[Unit / 2];
  }
  assert((VT == MVT::i8 || VT == MVT::i16) && Unit < 4 &&
         "unsupported legalized AVM argument part");
  return AVMArgUnits[Unit];
}

template <typename ArgT>
static void analyzeAVMArguments(const SmallVectorImpl<ArgT> &Args,
                                CCState &State, bool AllStack = false) {
  unsigned UnitCursor = 0;
  // Allocate each source argument as a unit. A stack assignment closes
  // the register window for every subsequent argument, including parts
  // that could otherwise fit in skipped registers.
  bool RegistersClosed = AllStack;

  for (unsigned I = 0, E = Args.size(); I != E;) {
    unsigned J = I + 1;
    while (J != E && Args[J].OrigArgIndex == Args[I].OrigArgIndex)
      ++J;

    const ArgumentLayout Layout(Args[I]);
    unsigned Units = Layout.Units;
    unsigned UnitAlign = Units == 1 ? 1 : 2;
    unsigned FirstUnit = alignTo(UnitCursor, UnitAlign);
    bool UseRegisters = !RegistersClosed && FirstUnit + Units <= 4 &&
                        (Units != 4 || FirstUnit == 0);

    int64_t StackBase = 0;
    if (UseRegisters) {
      UnitCursor = FirstUnit + Units;
    } else {
      RegistersClosed = true;
      StackBase = State.AllocateStack(Layout.StackBytes, Align(1));
    }

    for (unsigned Part = I; Part != J; ++Part) {
      MVT ValVT = Args[Part].VT;
      if (UseRegisters) {
        unsigned Unit = FirstUnit + Args[Part].PartOffset / 2;
        MVT LocVT = ValVT == MVT::i8 ? MVT::i16 : ValVT;
        CCValAssign::LocInfo LocInfo = CCValAssign::Full;
        if (LocVT == MVT::i16 && Layout.Bits < 16)
          LocInfo =
              Args[Part].Flags.isSExt() ? CCValAssign::SExt : CCValAssign::ZExt;
        MCPhysReg Reg = State.AllocateReg(getAVMArgRegister(Unit, LocVT));
        assert(Reg && "AVM argument register was allocated twice");
        State.addLoc(CCValAssign::getReg(Part, ValVT, Reg, LocVT, LocInfo));
        continue;
      }

      unsigned PartOffset = Args[Part].PartOffset;
      MVT LocVT = Layout.stackPartType(ValVT, PartOffset);
      CCValAssign::LocInfo LocInfo =
          LocVT == ValVT ? CCValAssign::Full : CCValAssign::Trunc;
      State.addLoc(CCValAssign::getMem(Part, ValVT, StackBase + PartOffset,
                                       LocVT, LocInfo));
    }
    I = J;
  }
}

template <typename ArgT>
static bool analyzeAVMReturns(const SmallVectorImpl<ArgT> &Args,
                              CCState &State) {
  unsigned Unit = 0;
  for (unsigned I = 0; I != Args.size(); ++I) {
    MVT ValVT = Args[I].VT;
    uint64_t ABIBits = isProgramPointer(Args[I].Flags)
                           ? 32
                           : Args[I].ArgVT.getSizeInBits().getFixedValue();
    MVT LocVT = ABIBits <= 16 ? MVT::i16 : ValVT;
    if ((ValVT != MVT::i8 && ValVT != MVT::i16 && ValVT != MVT::i32 &&
         ValVT != MVT::f32) ||
        (LocVT != MVT::i16 && LocVT != MVT::i32 && LocVT != MVT::f32) ||
        Unit + (LocVT.getStoreSize() / 2) > 4)
      return false;
    CCValAssign::LocInfo LocInfo =
        ValVT == LocVT ? CCValAssign::Full : CCValAssign::Trunc;
    MCPhysReg Reg = getAVMArgRegister(Unit, LocVT);
    State.addLoc(CCValAssign::getReg(I, ValVT, Reg, LocVT, LocInfo));
    Unit += LocVT.getStoreSize() / 2;
  }
  return true;
}
} // namespace

EVT AVMTargetLowering::getTypeForExtReturn(LLVMContext &, EVT VT,
                                           ISD::NodeType) const {
  return VT;
}

Register AVMTargetLowering::getExceptionPointerRegister(
    ExceptionHandling EH, const Constant *PersonalityFn) const {
  return AVM::R4;
}

Register AVMTargetLowering::getExceptionSelectorRegister(
    ExceptionHandling EH, const Constant *PersonalityFn) const {
  return AVM::R5;
}

SDValue AVMTargetLowering::LowerFormalArguments(
    SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
    const SmallVectorImpl<ISD::InputArg> &Ins, const SDLoc &DL,
    SelectionDAG &DAG, SmallVectorImpl<SDValue> &InVals) const {
  if (CallConv != CallingConv::C && CallConv != CallingConv::PreserveNone)
    report_fatal_error("unsupported AVM calling convention");

  MachineFunction &MF = DAG.getMachineFunction();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  SmallVector<CCValAssign, 8> ArgLocs;
  CCState CCInfo(CallConv, IsVarArg, DAG.getMachineFunction(), ArgLocs,
                 *DAG.getContext());
  analyzeAVMArguments(Ins, CCInfo, IsVarArg);

  MachineRegisterInfo &MRI = MF.getRegInfo();
  SmallVector<SDValue, 4> LoadChains;
  for (const CCValAssign &VA : ArgLocs) {
    unsigned I = VA.getValNo();
    if (VA.isRegLoc()) {
      const TargetRegisterClass *RC =
          VA.getLocVT() == MVT::i32 || VA.getLocVT() == MVT::f32
              ? &AVM::GPR32RegClass
              : &AVM::GPR16RegClass;
      Register VReg = MRI.createVirtualRegister(RC);
      MRI.addLiveIn(VA.getLocReg(), VReg);
      SDValue Value = DAG.getCopyFromReg(Chain, DL, VReg, VA.getLocVT());
      if (VA.isExtInLoc()) {
        unsigned AssertOp = VA.getLocInfo() == CCValAssign::SExt
                                ? ISD::AssertSext
                                : ISD::AssertZext;
        Value = DAG.getNode(AssertOp, DL, VA.getLocVT(), Value,
                            DAG.getValueType(Ins[I].ArgVT));
      }
      if (VA.getValVT() != VA.getLocVT())
        Value = DAG.getNode(ISD::TRUNCATE, DL, VA.getValVT(), Value);
      InVals.push_back(Value);
      continue;
    }

    assert(VA.isMemLoc() && "invalid AVM formal-argument location");
    unsigned Size = VA.getLocVT().getStoreSize();
    int FI = MFI.CreateFixedObject(
        Size, VA.getLocMemOffset() + AVM::ReturnAddressSize, true);
    SDValue FIN = DAG.getFrameIndex(FI, MVT::i16);
    MachinePointerInfo PtrInfo = MachinePointerInfo::getFixedStack(MF, FI);
    SDValue Load;
    if (VA.getLocVT() == VA.getValVT()) {
      Load = DAG.getLoad(VA.getValVT(), DL, Chain, FIN, PtrInfo, Align(1));
    } else {
      ISD::LoadExtType Ext =
          Ins[I].Flags.isSExt() ? ISD::SEXTLOAD : ISD::ZEXTLOAD;
      Load = DAG.getExtLoad(Ext, DL, VA.getValVT(), Chain, FIN, PtrInfo,
                            VA.getLocVT(), Align(1));
    }
    InVals.push_back(Load);
    LoadChains.push_back(Load.getValue(1));
  }
  if (!LoadChains.empty()) {
    LoadChains.push_back(Chain);
    Chain = DAG.getNode(ISD::TokenFactor, DL, MVT::Other, LoadChains);
  }

  AVMMachineFunctionInfo *Info = MF.getInfo<AVMMachineFunctionInfo>();
  for (unsigned I = 0; I != Ins.size(); ++I) {
    if (!Ins[I].Flags.isSRet())
      continue;
    Register Reg = Info->getSRetReturnReg();
    if (!Reg) {
      Reg = MRI.createVirtualRegister(&AVM::GPR16RegClass);
      Info->setSRetReturnReg(Reg);
    }
    SDValue Copy = DAG.getCopyToReg(DAG.getEntryNode(), DL, Reg, InVals[I]);
    Chain = DAG.getNode(ISD::TokenFactor, DL, MVT::Other, Copy, Chain);
  }
  if (IsVarArg) {
    int FI = MFI.CreateFixedObject(
        1, CCInfo.getStackSize() + AVM::ReturnAddressSize, true);
    Info->setVarArgsFrameIndex(FI);
  }
  return Chain;
}

SDValue AVMTargetLowering::LowerVASTART(SDValue Op, SelectionDAG &DAG) const {
  MachineFunction &MF = DAG.getMachineFunction();
  const auto *Info = MF.getInfo<AVMMachineFunctionInfo>();
  SDValue FrameIndex =
      DAG.getFrameIndex(Info->getVarArgsFrameIndex(), MVT::i16);
  const Value *Source = cast<SrcValueSDNode>(Op.getOperand(2))->getValue();
  return DAG.getStore(Op.getOperand(0), SDLoc(Op), FrameIndex, Op.getOperand(1),
                      MachinePointerInfo(Source), Align(1));
}

SDValue AVMTargetLowering::LowerCall(CallLoweringInfo &CLI,
                                     SmallVectorImpl<SDValue> &InVals) const {
  SelectionDAG &DAG = CLI.DAG;
  const SDLoc &DL = CLI.DL;
  if (CLI.CallConv != CallingConv::C &&
      CLI.CallConv != CallingConv::PreserveNone)
    report_fatal_error("unsupported AVM calling convention");

  MachineFunction &MF = DAG.getMachineFunction();
  MachineFrameInfo &MFI = MF.getFrameInfo();
  const Function &Caller = MF.getFunction();
  SDValue Chain = CLI.Chain;
  SmallVector<CCValAssign, 8> ArgLocs;
  CCState CCInfo(CLI.CallConv, CLI.IsVarArg, MF, ArgLocs, *DAG.getContext());
  analyzeAVMArguments(CLI.Outs, CCInfo, CLI.IsVarArg);
  unsigned NumBytes = CCInfo.getStackSize();
  if (NumBytes > UINT16_MAX)
    report_fatal_error(
        "AVM outgoing stack arguments exceed the 16-bit ABI limit");

  // SelectionDAGBuilder has already checked tail position and return
  // attributes. Restrict sibling calls to the scalar C ABI and compare its
  // actual return locations, including legalized narrow/pointer results.
  CLI.IsTailCall &= Caller.getCallingConv() == CallingConv::C &&
                    CLI.CallConv == CallingConv::C && !CLI.IsVarArg &&
                    !Caller.isVarArg() && NumBytes == 0 &&
                    !Caller.hasStructRetAttr() && CLI.RetTy &&
                    Caller.getReturnType() == CLI.RetTy &&
                    (CLI.RetTy->isVoidTy() || CLI.RetTy->isSingleValueType());
  for (const auto &Out : CLI.Outs)
    if (Out.Flags.isByVal() || Out.Flags.isSRet() || Out.Flags.isInAlloca() ||
        Out.Flags.isPreallocated())
      CLI.IsTailCall = false;
  for (const auto &VA : ArgLocs)
    if (!VA.isRegLoc() || VA.getLocInfo() == CCValAssign::Indirect)
      CLI.IsTailCall = false;

  if (CLI.IsTailCall) {
    SmallVector<ISD::OutputArg, 4> CallerOuts;
    GetReturnInfo(Caller.getCallingConv(), Caller.getReturnType(),
                  Caller.getAttributes(), CallerOuts, *this,
                  DAG.getDataLayout());
    SmallVector<CCValAssign, 4> CallerLocs, CalleeLocs;
    CCState CallerInfo(CallingConv::C, false, MF, CallerLocs,
                       *DAG.getContext());
    CCState CalleeInfo(CallingConv::C, false, MF, CalleeLocs,
                       *DAG.getContext());
    CLI.IsTailCall = analyzeAVMReturns(CallerOuts, CallerInfo) &&
                     analyzeAVMReturns(CLI.Ins, CalleeInfo) &&
                     CallerLocs.size() == CalleeLocs.size();
    if (CLI.IsTailCall)
      for (unsigned I = 0; I != CallerLocs.size(); ++I) {
        const auto &A = CallerLocs[I];
        const auto &B = CalleeLocs[I];
        if (A.getLocReg() != B.getLocReg() || A.getLocVT() != B.getLocVT() ||
            A.getValVT() != B.getValVT() || A.getLocInfo() != B.getLocInfo())
          CLI.IsTailCall = false;
      }
  }

  MCPhysReg TailTargetReg = 0;
  const TargetRegisterInfo *TRI = MF.getSubtarget().getRegisterInfo();
  bool IsDirect = isa<GlobalAddressSDNode>(CLI.Callee) ||
                  isa<ExternalSymbolSDNode>(CLI.Callee);
  if (CLI.IsTailCall && !IsDirect) {
    // A fixed physical copy, glued to the argument copies and transfer,
    // guarantees the target survives both allocation and callee-save pops.
    for (MCPhysReg Pair : AVMArgPairs)
      if (llvm::none_of(ArgLocs, [&](const CCValAssign &VA) {
            return TRI->regsOverlap(Pair, VA.getLocReg());
          })) {
        TailTargetReg = Pair;
        break;
      }
    if (!TailTargetReg)
      CLI.IsTailCall = false;
  }
  if (!CLI.IsTailCall && CLI.CB && CLI.CB->isMustTailCall())
    report_fatal_error("failed to perform AVM tail call elimination on a "
                       "call site marked musttail");

  SmallVector<SDValue, 8> OutVals(CLI.OutVals.begin(), CLI.OutVals.end());
  for (unsigned I = 0; I != CLI.Outs.size(); ++I) {
    const ISD::ArgFlagsTy &Flags = CLI.Outs[I].Flags;
    if (!Flags.isByVal() || !Flags.getByValSize())
      continue;
    int FI = MFI.CreateStackObject(Flags.getByValSize(), Align(1), false);
    SDValue Copy = DAG.getFrameIndex(FI, MVT::i16);
    SDValue Size = DAG.getConstant(Flags.getByValSize(), DL, MVT::i16);
    Chain = DAG.getMemcpy(Chain, DL, Copy, OutVals[I], Size, Align(1), Align(1),
                          /*IsVolatile=*/false, /*AlwaysInline=*/false,
                          /*CI=*/nullptr, std::nullopt, MachinePointerInfo(),
                          MachinePointerInfo());
    OutVals[I] = Copy;
  }

  if (!CLI.IsTailCall)
    Chain = DAG.getCALLSEQ_START(Chain, NumBytes, 0, DL);
  SmallVector<std::pair<MCPhysReg, SDValue>, 4> RegsToPass;
  SmallVector<SDValue, 4> StoreChains;

  for (const CCValAssign &VA : ArgLocs) {
    unsigned I = VA.getValNo();
    SDValue Arg = OutVals[I];
    if (VA.isRegLoc()) {
      if (VA.isExtInLoc()) {
        EVT NarrowVT = CLI.Outs[I].ArgVT;
        Arg = DAG.getAnyExtOrTrunc(Arg, DL, VA.getLocVT());
        if (VA.getLocInfo() == CCValAssign::SExt)
          Arg = DAG.getNode(ISD::SIGN_EXTEND_INREG, DL, VA.getLocVT(), Arg,
                            DAG.getValueType(NarrowVT));
        else
          Arg = DAG.getZeroExtendInReg(Arg, DL, NarrowVT);
      }
      if (isProgramPointer(CLI.Outs[I].Flags))
        Arg = DAG.getNode(AVMISD::NORMALIZE_PROGPTR, DL, MVT::i32, Arg);
      RegsToPass.emplace_back(VA.getLocReg(), Arg);
      continue;
    }

    assert(VA.isMemLoc() && "invalid AVM call-argument location");
    SDValue Ptr =
        DAG.getNode(ISD::ADD, DL, MVT::i16, DAG.getRegister(AVM::SP, MVT::i16),
                    DAG.getConstant(VA.getLocMemOffset(), DL, MVT::i16));
    MachinePointerInfo PtrInfo = MachinePointerInfo::getStack(
        DAG.getMachineFunction(), VA.getLocMemOffset());
    SDValue Store;
    if (VA.getLocVT() == VA.getValVT())
      Store = DAG.getStore(Chain, DL, Arg, Ptr, PtrInfo, Align(1));
    else
      Store = DAG.getTruncStore(Chain, DL, Arg, Ptr, PtrInfo, VA.getLocVT(),
                                Align(1));
    StoreChains.push_back(Store);
  }
  if (!StoreChains.empty()) {
    StoreChains.push_back(Chain);
    Chain = DAG.getNode(ISD::TokenFactor, DL, MVT::Other, StoreChains);
  }

  SDValue Glue;
  for (const auto &[Reg, Value] : RegsToPass) {
    Chain = DAG.getCopyToReg(Chain, DL, Reg, Value, Glue);
    Glue = Chain.getValue(1);
  }

  SDValue Callee = CLI.Callee;
  if (const auto *G = dyn_cast<GlobalAddressSDNode>(Callee))
    Callee = DAG.getTargetGlobalAddress(G->getGlobal(), DL, MVT::i32);
  else if (const auto *E = dyn_cast<ExternalSymbolSDNode>(Callee))
    Callee = DAG.getTargetExternalSymbol(E->getSymbol(), MVT::i32);
  else {
    if (Callee.getValueType() != MVT::i32)
      Callee = DAG.getZExtOrTrunc(Callee, DL, MVT::i32);
    if (TailTargetReg) {
      Chain = DAG.getCopyToReg(Chain, DL, TailTargetReg, Callee, Glue);
      Glue = Chain.getValue(1);
      Callee = DAG.getRegister(TailTargetReg, MVT::i32);
    }
  }

  // Keep the exact callsite size on the machine call through register
  // allocation, frame lowering and machine block duplication.
  SmallVector<SDValue, 10> Ops = {
      Chain, Callee, DAG.getTargetConstant(NumBytes, DL, MVT::i16),
      DAG.getTargetConstant(
          MF.getInfo<AVMMachineFunctionInfo>()->addStackTargets(CLI.CB), DL,
          MVT::i32)};
  for (const auto &[Reg, Value] : RegsToPass)
    Ops.push_back(DAG.getRegister(Reg, Value.getValueType()));
  const uint32_t *Mask =
      TRI->getCallPreservedMask(DAG.getMachineFunction(), CLI.CallConv);
  assert(Mask && "missing AVM call-preserved mask");
  Ops.push_back(DAG.getRegisterMask(Mask));
  if (Glue)
    Ops.push_back(Glue);

  Chain = DAG.getNode(CLI.IsTailCall ? AVMISD::TAIL_CALL : AVMISD::CALL, DL,
                      DAG.getVTList(MVT::Other, MVT::Glue), Ops);
  if (CLI.IsTailCall) {
    MFI.setHasTailCall();
    return Chain;
  }
  Glue = Chain.getValue(1);
  Chain = DAG.getCALLSEQ_END(Chain, NumBytes, 0, Glue, DL);
  Glue = Chain.getValue(1);

  SmallVector<CCValAssign, 4> RVLocs;
  CCState RVInfo(CLI.CallConv, CLI.IsVarArg, DAG.getMachineFunction(), RVLocs,
                 *DAG.getContext());
  if (!analyzeAVMReturns(CLI.Ins, RVInfo))
    report_fatal_error("unsupported AVM call return type");
  for (const CCValAssign &VA : RVLocs) {
    SDValue Copy =
        DAG.getCopyFromReg(Chain, DL, VA.getLocReg(), VA.getLocVT(), Glue);
    InVals.push_back(Copy);
    Chain = Copy.getValue(1);
    Glue = Copy.getValue(2);
  }
  return Chain;
}

bool AVMTargetLowering::CanLowerReturn(
    CallingConv::ID CallConv, MachineFunction &MF, bool IsVarArg,
    const SmallVectorImpl<ISD::OutputArg> &Outs, LLVMContext &Context,
    const Type *) const {
  if (CallConv != CallingConv::C && CallConv != CallingConv::PreserveNone)
    return false;
  SmallVector<CCValAssign, 2> RVLocs;
  CCState CCInfo(CallConv, IsVarArg, MF, RVLocs, Context);
  return analyzeAVMReturns(Outs, CCInfo);
}

SDValue
AVMTargetLowering::LowerReturn(SDValue Chain, CallingConv::ID CallConv,
                               bool IsVarArg,
                               const SmallVectorImpl<ISD::OutputArg> &Outs,
                               const SmallVectorImpl<SDValue> &OutVals,
                               const SDLoc &DL, SelectionDAG &DAG) const {
  if (CallConv != CallingConv::C && CallConv != CallingConv::PreserveNone)
    report_fatal_error("unsupported AVM return calling convention");

  SmallVector<CCValAssign, 2> RVLocs;
  CCState CCInfo(CallConv, IsVarArg, DAG.getMachineFunction(), RVLocs,
                 *DAG.getContext());
  if (!analyzeAVMReturns(Outs, CCInfo))
    report_fatal_error("unsupported AVM return type");

  SDValue Glue;
  SmallVector<SDValue, 4> RetOps(1, Chain);
  for (unsigned I = 0; I != RVLocs.size(); ++I) {
    const CCValAssign &VA = RVLocs[I];
    assert(VA.isRegLoc() && "AVM returns must use registers");
    SDValue Value = OutVals[VA.getValNo()];
    if (VA.getLocInfo() == CCValAssign::Trunc)
      Value = DAG.getNode(ISD::TRUNCATE, DL, VA.getLocVT(), Value);
    else
      assert(VA.getLocInfo() == CCValAssign::Full &&
             "unsupported AVM return conversion");
    unsigned ValueIndex = VA.getValNo();
    if (isProgramPointer(Outs[ValueIndex].Flags))
      Value = DAG.getNode(AVMISD::NORMALIZE_PROGPTR, DL, MVT::i32, Value);
    Chain = DAG.getCopyToReg(Chain, DL, VA.getLocReg(), Value, Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(VA.getLocReg(), VA.getLocVT()));
  }

  MachineFunction &MF = DAG.getMachineFunction();
  if (MF.getFunction().hasStructRetAttr()) {
    const auto *Info = MF.getInfo<AVMMachineFunctionInfo>();
    Register Reg = Info->getSRetReturnReg();
    assert(Reg && "missing AVM sret return register");
    SDValue Value = DAG.getCopyFromReg(Chain, DL, Reg, MVT::i16);
    Chain = DAG.getCopyToReg(Chain, DL, AVM::R4, Value, Glue);
    Glue = Chain.getValue(1);
    RetOps.push_back(DAG.getRegister(AVM::R4, MVT::i16));
  }

  RetOps[0] = Chain;
  if (Glue)
    RetOps.push_back(Glue);
  return DAG.getNode(AVMISD::RET_GLUE, DL, MVT::Other, RetOps);
}
