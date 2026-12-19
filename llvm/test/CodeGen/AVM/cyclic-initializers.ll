; RUN: llc -mtriple=avm -filetype=obj %s -o %t
; RUN: llvm-readobj --relocations %t | FileCheck %s

; Check references as symbols. The initializer graph may contain cycles.
@head = global { ptr } { ptr @head }
@first = global { ptr } { ptr @second }
@second = global { ptr } { ptr @first }
@mixed = global { ptr, ptr addrspace(1) } { ptr @head, ptr addrspace(1) @f }
declare void @f() addrspace(1)

; CHECK: R_AVM_DATA16 head
; CHECK: R_AVM_DATA16 second
; CHECK: R_AVM_DATA16 first
; CHECK: R_AVM_DATA16 head
; CHECK: R_AVM_PROG24 f
