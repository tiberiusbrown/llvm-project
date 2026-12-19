//===- AVMISelLoweringUtils.h - AVM DAG word extraction ---------*- C++ -*-===//

#ifndef LLVM_LIB_TARGET_AVM_AVMISELLOWERINGUTILS_H
#define LLVM_LIB_TARGET_AVM_AVMISELLOWERINGUTILS_H

namespace llvm {
class SDLoc;
class SDValue;
class SelectionDAG;

namespace AVM {
/// Extract word 0 (low) or 1 (high) while preserving known sign and zero bits.
SDValue getI32Word(SDValue Value, unsigned Index, const SDLoc &DL,
                   SelectionDAG &DAG);
} // namespace AVM
} // namespace llvm

#endif // LLVM_LIB_TARGET_AVM_AVMISELLOWERINGUTILS_H
