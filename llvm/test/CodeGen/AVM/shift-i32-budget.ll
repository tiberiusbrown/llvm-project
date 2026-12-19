; RUN: llc -mtriple=avm -O2 -verify-machineinstrs < %s | FileCheck %s

; Two unbounded shifts can share a word count and the test of bit four.
define i32 @two_shifts(i32 %x, i32 %n) {
; CHECK-LABEL: two_shifts:
; CHECK-NOT: __avm_
; CHECK-DAG: shl16v
; CHECK-DAG: lsr16v
; CHECK-NOT: __avm_
; CHECK: ret
  %l = shl i32 %x, %n
  %r = lshr i32 %x, %n
  %v = xor i32 %l, %r
  ret i32 %v
}

; Keep conversion-style sequences compact. Even in a larger function, a
; shift with a known small count can still use the native word operations.
define i32 @many_shifts(i32 %x, i32 %n) {
; CHECK-LABEL: many_shifts:
; CHECK: call __avm_ashlsi3
; CHECK: call __avm_lshrsi3
; CHECK: call __avm_ashrsi3
; CHECK: shl16v
; CHECK: ret
  %a = shl i32 %x, %n
  %mixed = add i32 %a, 7
  %b = lshr i32 %mixed, %n
  %c = ashr i32 %b, %n
  %small = and i32 %n, 15
  %d = shl i32 %c, %small
  ret i32 %d
}
