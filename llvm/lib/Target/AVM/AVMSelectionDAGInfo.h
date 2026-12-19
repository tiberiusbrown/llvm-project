//===- AVMSelectionDAGInfo.h - AVM memory intrinsic lowering ----*- C++ -*-===//

#ifndef LLVM_LIB_TARGET_AVM_AVMSELECTIONDAGINFO_H
#define LLVM_LIB_TARGET_AVM_AVMSELECTIONDAGINFO_H

#include "llvm/CodeGen/SelectionDAGTargetInfo.h"

namespace llvm {

/// Peel DAG operations that clear padding above the 24-bit program address.
/// Use this when the consumer ignores the padding or reapplies normalization.
SDValue stripProgramPointerNormalization(SDValue Value);

class AVMSelectionDAGInfo final : public SelectionDAGTargetInfo {
public:
  SDValue EmitTargetCodeForMemcpyWithAA(
      SelectionDAG &DAG, const SDLoc &DL, SDValue Chain, SDValue Dst,
      SDValue Src, SDValue Size, Align DstAlign, Align SrcAlign,
      bool IsVolatile, bool AlwaysInline, MachinePointerInfo DstPtrInfo,
      MachinePointerInfo SrcPtrInfo, const AAMDNodes &AAInfo) const override;

  SDValue EmitTargetCodeForMemmoveWithAA(
      SelectionDAG &DAG, const SDLoc &DL, SDValue Chain, SDValue Dst,
      SDValue Src, SDValue Size, Align DstAlign, Align SrcAlign,
      bool IsVolatile, MachinePointerInfo DstPtrInfo,
      MachinePointerInfo SrcPtrInfo, const AAMDNodes &AAInfo) const override;

  SDValue EmitTargetCodeForMemsetWithAA(SelectionDAG &DAG, const SDLoc &DL,
                                        SDValue Chain, SDValue Dst,
                                        SDValue Value, SDValue Size,
                                        Align Alignment, bool IsVolatile,
                                        bool AlwaysInline,
                                        MachinePointerInfo DstPtrInfo,
                                        const AAMDNodes &AAInfo) const override;
};
} // namespace llvm

#endif // LLVM_LIB_TARGET_AVM_AVMSELECTIONDAGINFO_H
