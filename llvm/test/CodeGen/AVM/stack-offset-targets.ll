; RUN: llc -mtriple=avm -O0 -verify-machineinstrs %s -o - | FileCheck %s
; RUN: llc -mtriple=avm -O2 -verify-machineinstrs %s -o - | FileCheck %s

; A code pointer plus a byte offset need not still name its base function.
; Record the indirect tail edge as incomplete (pointer flow, flags 1 | 2).
declare void @base() addrspace(1)
declare void @other() addrspace(1)

; CHECK-LABEL: variable:
; CHECK: jmpp
; CHECK: .section .avm.stackcalls
; CHECK: .short 1
; CHECK-NEXT: .byte 0
; CHECK-NEXT: .short 0
; CHECK-NEXT: .byte 3
define void @variable(i24 %offset) addrspace(1) {
  %target = getelementptr i8, ptr addrspace(1) @base, i24 %offset
  tail call addrspace(1) void %target()
  ret void
}

@table = internal addrspace(1) constant [2 x ptr addrspace(1)] [ptr addrspace(1) @base, ptr addrspace(1) @other]

; CHECK-LABEL: table_offset:
; CHECK: jmpp
; CHECK: .section .avm.stackcalls
; CHECK: .short 1
; CHECK-NEXT: .byte 0
; CHECK-NEXT: .short 0
; CHECK-NEXT: .byte 3
define void @table_offset(i16 %index) addrspace(1) {
  %slot = getelementptr [2 x ptr addrspace(1)], ptr addrspace(1) @table, i16 0, i16 %index
  %entry = load ptr addrspace(1), ptr addrspace(1) %slot
  %target = getelementptr i8, ptr addrspace(1) %entry, i24 3
  tail call addrspace(1) void %target()
  ret void
}

; CHECK-LABEL: zero_offset:
; CHECK: .section .avm.stackcalls
; CHECK: .3byte base
; CHECK-NEXT: .short 0
; CHECK-NEXT: .byte 2
define void @zero_offset() addrspace(1) {
  %target = getelementptr i8, ptr addrspace(1) @base, i24 0
  tail call addrspace(1) void %target()
  ret void
}
