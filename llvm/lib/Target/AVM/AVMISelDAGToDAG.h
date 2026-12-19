//===-- AVMISelDAGToDAG.h - AVM DAG instruction selector --------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLVM_LIB_TARGET_AVM_AVMISELDAGTODAG_H
#define LLVM_LIB_TARGET_AVM_AVMISELDAGTODAG_H

#include "llvm/ADT/DenseSet.h"
#include "llvm/CodeGen/Register.h"
#include "llvm/CodeGen/SelectionDAGISel.h"
#include "llvm/IR/InlineAsm.h"
#include <cstdint>
#include <vector>

namespace llvm {
class AVMTargetMachine;

class AVMDAGToDAGISel final : public SelectionDAGISel {
public:
  AVMDAGToDAGISel(AVMTargetMachine &TM, CodeGenOptLevel OptLevel);

  bool SelectInlineAsmMemoryOperand(const SDValue &Op,
                                    InlineAsm::ConstraintCode ConstraintID,
                                    std::vector<SDValue> &OutOps) override;

private:
  SmallDenseSet<Register, 16> UnsignedByteInputs;

  void Select(SDNode *Node) override;
  void PreprocessISelDAG() override;

  bool selectAVMCompare(SDNode *Node);
  bool selectAVMBranchCC(SDNode *Node);
  bool selectAVMCSet(SDNode *Node);
  bool selectAVMCMov(SDNode *Node);
  bool selectUnconditionalBranch(SDNode *Node);
  bool selectCall(SDNode *Node);

  bool selectI32Binary(SDNode *Node);
  bool selectI32Constant(SDNode *Node);
  bool selectFloatOperation(SDNode *Node);
  bool selectFloatUtility(SDNode *Node);
  bool selectAddSub(SDNode *Node);
  bool selectMultiply(SDNode *Node);
  bool selectDivision(SDNode *Node);
  bool selectShift(SDNode *Node);
  SDValue selectSignExtend8(SDValue Value, const SDLoc &DL);
  bool selectSignExtend1(SDNode *Node);
  bool selectExtendOrTruncate32(SDNode *Node);
  bool selectBSwap32(SDNode *Node);
  bool selectZeroExtend8(SDNode *Node);

  static bool matchDisplacedDataAddress(SDValue Address, SDValue &Base,
                                        int64_t &Displacement);
  bool selectDataLoad(SDNode *Node);
  bool selectProgramLoad(SDNode *Node);
  bool selectDataStore(SDNode *Node);
  bool selectStackLoad(SDNode *Node);
  bool selectStackStore(SDNode *Node);
  bool selectOutgoingStore(SDNode *Node);
  bool selectFrameIndex(SDNode *Node);
  bool selectFrameAddress(SDNode *Node);

  void formSharedDataBases();
  bool selectDataAddress(SDNode *Node);
  bool selectProgramAddress(SDNode *Node);
  bool selectProgramPointer(SDNode *Node);

  bool selectAVMIntrinsic(SDNode *Node);

#define GET_DAGISEL_DECL
#include "AVMGenDAGISel.inc"
};

} // namespace llvm

#endif // LLVM_LIB_TARGET_AVM_AVMISELDAGTODAG_H
