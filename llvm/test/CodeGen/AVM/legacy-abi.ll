; RUN: llvm-as %s -o %t.bc
; RUN: llvm-dis %t.bc -o - | FileCheck %s --check-prefix=UPGRADE
; RUN: llc -filetype=obj %t.bc -o %t.o
; RUN: llvm-readobj --file-headers %t.o | FileCheck %s --check-prefix=OBJECT
; RUN: not llc %t.bc -o /dev/null 2>&1 | FileCheck %s --check-prefix=REJECT
;
; Older Clang bitcode carried the wchar_size flag but no AVM ABI version.
; Make the incompatibility explicit for module merging and native emission.
; UPGRADE: !{i32 1, !"avm.abi", i32 2}
; OBJECT: Flags [ (0x2)
; REJECT: incompatible AVM bitcode ABI
target triple = "avm-unknown-arduboyfx"

define void @old() addrspace(1) {
  ret void
}

!llvm.module.flags = !{!0}
!0 = !{i32 1, !"wchar_size", i32 1}
