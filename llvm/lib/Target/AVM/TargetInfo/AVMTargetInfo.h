//===- AVMTargetInfo.h - AVM target registry entry --------------*- C++ -*-===//

#ifndef LLVM_LIB_TARGET_AVM_TARGETINFO_AVMTARGETINFO_H
#define LLVM_LIB_TARGET_AVM_TARGETINFO_AVMTARGETINFO_H

namespace llvm {
class Target;
Target &getTheAVMTarget();
} // namespace llvm

#endif // LLVM_LIB_TARGET_AVM_TARGETINFO_AVMTARGETINFO_H
