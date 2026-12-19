; RUN: llc -mtriple=avm -O2 -verify-machineinstrs %s -o - | FileCheck %s

declare void @clear()
declare void @set()

define void @test_word(i16 %a, i16 %b) {
; CHECK-LABEL: test_word:
; CHECK: testand16 {{r[0-7]}}, {{r[0-7]}}
; CHECK-NEXT: br{{eq|ne}}
  %masked = and i16 %a, %b
  %zero = icmp eq i16 %masked, 0
  br i1 %zero, label %clear, label %set

clear:
  tail call void @clear()
  ret void

set:
  tail call void @set()
  ret void
}
