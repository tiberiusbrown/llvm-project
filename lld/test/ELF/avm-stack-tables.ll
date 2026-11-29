; RUN: split-file %s %t
; RUN: llc -mtriple=avm -O0 -filetype=obj %t/safe.ll -o %t/safe.o
; RUN: ld.lld --avm-print-stack-usage --avm-print-stack-gaps %t/safe.o -o %t/safe 2>&1 \
; RUN:   | FileCheck %s --check-prefix=SAFE
; RUN: llc -mtriple=avm -O0 -filetype=obj %t/over.ll -o %t/over.o
; RUN: not ld.lld %t/over.o -o %t/over 2>&1 | FileCheck %s --check-prefix=OVER

; A call through a constant table with more entries than the analysis keeps for
; one value is bounded by the largest of them.

; SAFE: complete bound: yes
; SAFE: _start: frame
; SAFE: deep: frame 100
; SAFE: AVM stack analysis gaps: 0
; OVER: error: AVM maximum provable stack usage is {{[0-9]+}} bytes; limit is 256 bytes
; OVER: huge: frame 254

;--- safe.ll
target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"

@table = internal addrspace(1) constant [40 x ptr addrspace(1)] [
  ptr addrspace(1) @h00, ptr addrspace(1) @h01, ptr addrspace(1) @h02, ptr addrspace(1) @h03,
  ptr addrspace(1) @h04, ptr addrspace(1) @h05, ptr addrspace(1) @h06, ptr addrspace(1) @h07,
  ptr addrspace(1) @h08, ptr addrspace(1) @h09, ptr addrspace(1) @h10, ptr addrspace(1) @h11,
  ptr addrspace(1) @h12, ptr addrspace(1) @h13, ptr addrspace(1) @h14, ptr addrspace(1) @h15,
  ptr addrspace(1) @h16, ptr addrspace(1) @h17, ptr addrspace(1) @h18, ptr addrspace(1) @h19,
  ptr addrspace(1) @deep, ptr addrspace(1) @h21, ptr addrspace(1) @h22, ptr addrspace(1) @h23,
  ptr addrspace(1) @h24, ptr addrspace(1) @h25, ptr addrspace(1) @h26, ptr addrspace(1) @h27,
  ptr addrspace(1) @h28, ptr addrspace(1) @h29, ptr addrspace(1) @h30, ptr addrspace(1) @h31,
  ptr addrspace(1) @h32, ptr addrspace(1) @h33, ptr addrspace(1) @h34, ptr addrspace(1) @h35,
  ptr addrspace(1) @h36, ptr addrspace(1) @h37, ptr addrspace(1) @h38, ptr addrspace(1) @h39]

define void @_start(i16 %index) addrspace(1) {
  %buf = alloca [10 x i8], align 1
  store volatile i8 1, ptr %buf
  %entry = getelementptr [40 x ptr addrspace(1)], ptr addrspace(1) @table, i16 0, i16 %index
  %target = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  call addrspace(1) void %target()
  store volatile i8 2, ptr %buf
  ret void
}
define internal void @h00() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h01() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h02() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h03() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h04() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h05() addrspace(1) noinline {
  %buf = alloca [6 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h06() addrspace(1) noinline {
  %buf = alloca [7 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h07() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h08() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h09() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h10() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h11() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h12() addrspace(1) noinline {
  %buf = alloca [6 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h13() addrspace(1) noinline {
  %buf = alloca [7 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h14() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h15() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h16() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h17() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h18() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h19() addrspace(1) noinline {
  %buf = alloca [6 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @deep() addrspace(1) noinline {
  %buf = alloca [100 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h21() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h22() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h23() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h24() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h25() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h26() addrspace(1) noinline {
  %buf = alloca [6 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h27() addrspace(1) noinline {
  %buf = alloca [7 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h28() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h29() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h30() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h31() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h32() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h33() addrspace(1) noinline {
  %buf = alloca [6 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h34() addrspace(1) noinline {
  %buf = alloca [7 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h35() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h36() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h37() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h38() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h39() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
;--- over.ll
target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"

@table = internal addrspace(1) constant [40 x ptr addrspace(1)] [
  ptr addrspace(1) @h00, ptr addrspace(1) @h01, ptr addrspace(1) @h02, ptr addrspace(1) @h03,
  ptr addrspace(1) @h04, ptr addrspace(1) @h05, ptr addrspace(1) @h06, ptr addrspace(1) @h07,
  ptr addrspace(1) @h08, ptr addrspace(1) @h09, ptr addrspace(1) @h10, ptr addrspace(1) @h11,
  ptr addrspace(1) @h12, ptr addrspace(1) @h13, ptr addrspace(1) @h14, ptr addrspace(1) @h15,
  ptr addrspace(1) @h16, ptr addrspace(1) @h17, ptr addrspace(1) @h18, ptr addrspace(1) @h19,
  ptr addrspace(1) @huge, ptr addrspace(1) @h21, ptr addrspace(1) @h22, ptr addrspace(1) @h23,
  ptr addrspace(1) @h24, ptr addrspace(1) @h25, ptr addrspace(1) @h26, ptr addrspace(1) @h27,
  ptr addrspace(1) @h28, ptr addrspace(1) @h29, ptr addrspace(1) @h30, ptr addrspace(1) @h31,
  ptr addrspace(1) @h32, ptr addrspace(1) @h33, ptr addrspace(1) @h34, ptr addrspace(1) @h35,
  ptr addrspace(1) @h36, ptr addrspace(1) @h37, ptr addrspace(1) @h38, ptr addrspace(1) @h39]

define void @_start(i16 %index) addrspace(1) {
  %buf = alloca [10 x i8], align 1
  store volatile i8 1, ptr %buf
  %entry = getelementptr [40 x ptr addrspace(1)], ptr addrspace(1) @table, i16 0, i16 %index
  %target = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  call addrspace(1) void %target()
  store volatile i8 2, ptr %buf
  ret void
}
define internal void @h00() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h01() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h02() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h03() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h04() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h05() addrspace(1) noinline {
  %buf = alloca [6 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h06() addrspace(1) noinline {
  %buf = alloca [7 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h07() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h08() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h09() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h10() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h11() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h12() addrspace(1) noinline {
  %buf = alloca [6 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h13() addrspace(1) noinline {
  %buf = alloca [7 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h14() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h15() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h16() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h17() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h18() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h19() addrspace(1) noinline {
  %buf = alloca [6 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @huge() addrspace(1) noinline {
  %buf = alloca [254 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h21() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h22() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h23() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h24() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h25() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h26() addrspace(1) noinline {
  %buf = alloca [6 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h27() addrspace(1) noinline {
  %buf = alloca [7 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h28() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h29() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h30() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h31() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h32() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h33() addrspace(1) noinline {
  %buf = alloca [6 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h34() addrspace(1) noinline {
  %buf = alloca [7 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h35() addrspace(1) noinline {
  %buf = alloca [1 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h36() addrspace(1) noinline {
  %buf = alloca [2 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h37() addrspace(1) noinline {
  %buf = alloca [3 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h38() addrspace(1) noinline {
  %buf = alloca [4 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
define internal void @h39() addrspace(1) noinline {
  %buf = alloca [5 x i8], align 1
  store volatile i8 1, ptr %buf
  ret void
}
