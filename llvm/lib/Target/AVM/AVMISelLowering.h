//===- AVMISelLowering.h - AVM DAG lowering interface -----------*- C++ -*-===//

#ifndef LLVM_LIB_TARGET_AVM_AVMISELLOWERING_H
#define LLVM_LIB_TARGET_AVM_AVMISELLOWERING_H

#include "AVM.h"
#include "llvm/CodeGen/TargetLowering.h"

namespace llvm {
class AVMSubtarget;

namespace AVMISD {
enum NodeType : unsigned {
  FIRST_NUMBER = ISD::BUILTIN_OP_END,
  BR_CC,
  CALL,
  TAIL_CALL,
  CMOV,
  CMP,
  CMPI,
  CSET,
  BOOL,
  FCMP,
  NORMALIZE_PROGPTR,
  PROG_WRAPPER,
  TST8,
  TST16,
  WRAPPER,
  BUILD_HI16,
  LSR32_1,
  SRA32_1,
  SHL32_16,
  SRL32_16,
  SRA32_16,
  RET_GLUE
};
} // namespace AVMISD

class AVMTargetLowering final : public TargetLowering {
public:
  AVMTargetLowering(const TargetMachine &TM, const AVMSubtarget &STI);

  FPImmAction getFPImmAction(const APFloat &Imm, EVT VT,
                             bool ForCodeSize = false) const override;
  void configureLibcallLoweringInfo(LibcallLoweringInfo &Info) const;

  MVT getPointerTy(const DataLayout &DL, uint32_t AS = 0) const override;
  EVT getTypeForExtReturn(LLVMContext &Context, EVT VT,
                          ISD::NodeType ExtendKind) const override;
  bool areJTsAllowed(const Function *) const override { return false; }
  const char *getTargetNodeName(unsigned Opcode) const override;
  bool allowsMisalignedMemoryAccesses(
      EVT VT, unsigned AddrSpace = 0, Align Alignment = Align(1),
      MachineMemOperand::Flags Flags = MachineMemOperand::MONone,
      unsigned *Fast = nullptr) const override;
  bool getPostIndexedAddressParts(SDNode *N, SDNode *Op, SDValue &Base,
                                  SDValue &Offset, ISD::MemIndexedMode &AM,
                                  SelectionDAG &DAG) const override;
  bool getPreIndexedAddressParts(SDNode *N, SDValue &Base, SDValue &Offset,
                                 ISD::MemIndexedMode &AM,
                                 SelectionDAG &DAG) const override;
  EVT getOptimalMemOpType(LLVMContext &Context, const MemOp &Op,
                          const AttributeList &FuncAttributes) const override;
  EVT getAsmOperandValueType(const DataLayout &DL, Type *Ty,
                             bool AllowUnknown = false) const override {
    EVT VT = TargetLowering::getAsmOperandValueType(DL, Ty, AllowUnknown);
    return VT == MVT::i8 ? EVT(MVT::i16) : VT;
  }

  ConstraintType getConstraintType(StringRef Constraint) const override;
  std::pair<unsigned, const TargetRegisterClass *>
  getRegForInlineAsmConstraint(const TargetRegisterInfo *TRI,
                               StringRef Constraint, MVT VT) const override;
  ConstraintWeight
  getSingleConstraintMatchWeight(AsmOperandInfo &Info,
                                 const char *Constraint) const override;
  void LowerAsmOperandForConstraint(SDValue Op, StringRef Constraint,
                                    std::vector<SDValue> &Ops,
                                    SelectionDAG &DAG) const override;

  AtomicExpansionKind shouldExpandAtomicLoadInIR(LoadInst *LI) const override;
  AtomicExpansionKind shouldExpandAtomicStoreInIR(StoreInst *SI) const override;
  AtomicExpansionKind
  shouldExpandAtomicCmpXchgInIR(const AtomicCmpXchgInst *CI) const override;
  AtomicExpansionKind
  shouldExpandAtomicRMWInIR(const AtomicRMWInst *AI) const override;

  bool isIntDivCheap(EVT VT, AttributeList) const override {
    return VT == MVT::i16;
  }

  bool decomposeMulByConstant(LLVMContext &Context, EVT VT,
                              SDValue C) const override;

  SDValue PerformDAGCombine(SDNode *N, DAGCombinerInfo &DCI) const override;
  void computeKnownBitsForTargetNode(SDValue Op, KnownBits &Known,
                                     const APInt &DemandedElts,
                                     const SelectionDAG &DAG,
                                     unsigned Depth = 0) const override;

  // Landing pads receive the exception object in r4 and the catch selector in
  // r5. Both are 16-bit registers; the selector is zero-extended to i32.
  Register
  getExceptionPointerRegister(ExceptionHandling EH,
                              const Constant *PersonalityFn) const override;
  Register
  getExceptionSelectorRegister(ExceptionHandling EH,
                               const Constant *PersonalityFn) const override;

private:
  SDValue BuildI32FromWords(SDValue Low, SDValue High, const SDLoc &DL,
                            SelectionDAG &DAG) const;
  SDValue LowerOperation(SDValue Op, SelectionDAG &DAG) const override;
  void ReplaceNodeResults(SDNode *N, SmallVectorImpl<SDValue> &Results,
                          SelectionDAG &DAG) const override;
  SDValue LowerBRCC(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerBRCOND(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerCTLZ(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerCTTZ(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerGlobalAddress(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerI32Multiply(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerI16FullMultiply(SDValue LHS, SDValue RHS, bool IsSigned,
                               const SDLoc &DL, SelectionDAG &DAG) const;
  SDValue LowerI32Shift(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerI32Rotate(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerI32Bitwise(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerISFPClass(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerMULH(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerMUL_LOHI(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerMathIntrinsic(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerSelect(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerSelectCC(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerSetCC(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerStrictFP(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerUADDSAT(SDValue Op, SelectionDAG &DAG) const;
  SDValue LowerVASTART(SDValue Op, SelectionDAG &DAG) const;

  SDValue LowerCall(CallLoweringInfo &CLI,
                    SmallVectorImpl<SDValue> &InVals) const override;

  SDValue LowerFormalArguments(SDValue Chain, CallingConv::ID CallConv,
                               bool IsVarArg,
                               const SmallVectorImpl<ISD::InputArg> &Ins,
                               const SDLoc &DL, SelectionDAG &DAG,
                               SmallVectorImpl<SDValue> &InVals) const override;

  bool CanLowerReturn(CallingConv::ID CallConv, MachineFunction &MF,
                      bool IsVarArg,
                      const SmallVectorImpl<ISD::OutputArg> &Outs,
                      LLVMContext &Context, const Type *RetTy) const override;

  SDValue LowerReturn(SDValue Chain, CallingConv::ID CallConv, bool IsVarArg,
                      const SmallVectorImpl<ISD::OutputArg> &Outs,
                      const SmallVectorImpl<SDValue> &OutVals, const SDLoc &DL,
                      SelectionDAG &DAG) const override;
};
} // namespace llvm

#endif // LLVM_LIB_TARGET_AVM_AVMISELLOWERING_H
