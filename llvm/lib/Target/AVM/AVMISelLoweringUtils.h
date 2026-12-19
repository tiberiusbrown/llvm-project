//===-- AVMISelLoweringUtils.h - AVM DAG lowering helpers ----*- C++ -*-===//

#ifndef LLVM_LIB_TARGET_AVM_AVMISELLOWERINGUTILS_H
#define LLVM_LIB_TARGET_AVM_AVMISELLOWERINGUTILS_H

namespace llvm {
class SDLoc;
class SDValue;
class SelectionDAG;

namespace AVM {
SDValue getI32Word(SDValue Value, unsigned Index, const SDLoc &DL,
                   SelectionDAG &DAG);
} // namespace AVM
} // namespace llvm

#endif
