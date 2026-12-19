; RUN: llc -mtriple=avm -O2 -verify-machineinstrs -print-after=avm-program-memory-widening -o /dev/null %s 2>&1 | FileCheck %s
; Each merge erases two loads. Subsequent worklist entries must stay valid
; across both the byte and word widening passes, including under ASan.
; CHECK-LABEL: @four_bytes(
; CHECK: load i32, ptr addrspace(1) %p, align 1
; CHECK-NOT: load i
; CHECK: ret i8
define i8 @four_bytes(ptr addrspace(1) %p) {
  %a = load i8, ptr addrspace(1) %p
  %p1 = getelementptr i8, ptr addrspace(1) %p, i24 1
  %b = load i8, ptr addrspace(1) %p1
  %p2 = getelementptr i8, ptr addrspace(1) %p, i24 2
  %c = load i8, ptr addrspace(1) %p2
  %p3 = getelementptr i8, ptr addrspace(1) %p, i24 3
  %d = load i8, ptr addrspace(1) %p3
  %lo = add i8 %a, %b
  %hi = add i8 %c, %d
  %sum = add i8 %lo, %hi
  ret i8 %sum
}
