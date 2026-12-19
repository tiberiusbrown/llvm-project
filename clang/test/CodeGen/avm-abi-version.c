// RUN: split-file %s %t
// RUN: %clang --target=avm -ffreestanding -flto=full -c %t/current.c -o %t/current-c.o
// RUN: %clang --target=avm -ffreestanding -flto=full -x c++ -c %t/current.c -o %t/current-cxx.o
// RUN: llvm-dis -o - %t/current-c.o | FileCheck %s --check-prefix=FLAG
// RUN: llvm-dis -o - %t/current-cxx.o | FileCheck %s --check-prefix=FLAG
// RUN: llvm-as %t/previous.ll -o %t/previous.o
// RUN: not ld.lld -e _start %t/current-cxx.o %t/previous.o -o %t/out 2>&1 | FileCheck %s --check-prefix=MISMATCH
// RUN: not llc -filetype=obj %t/previous.o -o %t/previous-native.o 2>&1 | FileCheck %s --check-prefix=REJECT

// FLAG: !{{[0-9]+}} = !{i32 1, !"avm.abi", i32 4}
// MISMATCH: linking module flags 'avm.abi': IDs have conflicting values
// REJECT: incompatible AVM bitcode ABI, recompile the input

//--- current.c
#ifdef __cplusplus
extern "C" {
#endif
void previous(void);
void _start(void) { previous(); }
#ifdef __cplusplus
}
#endif

//--- previous.ll
target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"
target triple = "avm"

define void @previous() addrspace(1) {
  ret void
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"avm.abi", i32 3}
