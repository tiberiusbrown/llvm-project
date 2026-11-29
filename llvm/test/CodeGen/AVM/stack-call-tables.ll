; RUN: llc -mtriple=avm -O0 -verify-machineinstrs %s -o - | FileCheck %s
; RUN: llc -mtriple=avm -O2 -verify-machineinstrs %s -o - | FileCheck %s
; RUN: llc -mtriple=avm -O0 -avm-stack-target-limit=4 %s -o - \
; RUN:   | FileCheck %s --check-prefixes=CHECK,LIMIT

target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"

; A load at a variable offset from a constant function table may call any entry.
; The table counts as one value against the target limit, so its size is not
; bounded by it. Forty entries are more than the default limit of 32.
@table = internal addrspace(1) constant [40 x ptr addrspace(1)] [
  ptr addrspace(1) @h00, ptr addrspace(1) @h01, ptr addrspace(1) @h02, ptr addrspace(1) @h03,
  ptr addrspace(1) @h04, ptr addrspace(1) @h05, ptr addrspace(1) @h06, ptr addrspace(1) @h07,
  ptr addrspace(1) @h08, ptr addrspace(1) @h09, ptr addrspace(1) @h10, ptr addrspace(1) @h11,
  ptr addrspace(1) @h12, ptr addrspace(1) @h13, ptr addrspace(1) @h14, ptr addrspace(1) @h15,
  ptr addrspace(1) @h16, ptr addrspace(1) @h17, ptr addrspace(1) @h18, ptr addrspace(1) @h19,
  ptr addrspace(1) @h20, ptr addrspace(1) @h21, ptr addrspace(1) @h22, ptr addrspace(1) @h23,
  ptr addrspace(1) @h24, ptr addrspace(1) @h25, ptr addrspace(1) @h26, ptr addrspace(1) @h27,
  ptr addrspace(1) @h28, ptr addrspace(1) @h29, ptr addrspace(1) @h30, ptr addrspace(1) @h31,
  ptr addrspace(1) @h32, ptr addrspace(1) @h33, ptr addrspace(1) @h34, ptr addrspace(1) @h35,
  ptr addrspace(1) @h36, ptr addrspace(1) @h37, ptr addrspace(1) @h38, ptr addrspace(1) @h39]

; CHECK-LABEL: indexed:
; CHECK: .section .avm.stackcalls
; CHECK-COUNT-40: .3byte h{{[0-9][0-9]}}
; CHECK-NOT: .3byte h
define void @indexed(i16 %index) addrspace(1) {
  %entry = getelementptr [40 x ptr addrspace(1)], ptr addrspace(1) @table, i16 0, i16 %index
  %target = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  tail call addrspace(1) void %target()
  ret void
}

; A pointer that a loop advances by whole entries still reads whole entries.
; CHECK-LABEL: walked:
; CHECK: .section .avm.stackcalls
; CHECK-COUNT-40: .3byte h{{[0-9][0-9]}}
; CHECK-NOT: .3byte h
define void @walked(i16 %count) addrspace(1) {
start:
  br label %loop
loop:
  %i = phi i16 [ 0, %start ], [ %next, %loop ]
  %cursor = phi ptr addrspace(1) [ @table, %start ], [ %advanced, %loop ]
  %target = load ptr addrspace(1), ptr addrspace(1) %cursor, align 1
  call addrspace(1) void %target()
  %advanced = getelementptr ptr addrspace(1), ptr addrspace(1) %cursor, i16 1
  %next = add i16 %i, 1
  %more = icmp ult i16 %next, %count
  br i1 %more, label %loop, label %done
done:
  ret void
}

; A loaded entry keeps naming the table across calls.
define void @passed(i16 %index) addrspace(1) {
  %entry = getelementptr [40 x ptr addrspace(1)], ptr addrspace(1) @table, i16 0, i16 %index
  %target = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  call addrspace(1) void @apply(ptr addrspace(1) %target)
  ret void
}
; CHECK-LABEL: apply:
; CHECK: .section .avm.stackcalls
; CHECK-COUNT-40: .3byte h{{[0-9][0-9]}}
; CHECK-NOT: .3byte h
define internal void @apply(ptr addrspace(1) %target) addrspace(1) noinline {
  call addrspace(1) void %target()
  ret void
}

; Every pointer in a table of records is a function or null, so a load of either
; field may call any of them.
@records = internal addrspace(1) constant [20 x { ptr addrspace(1), ptr addrspace(1) }] [{ ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h00, ptr addrspace(1) null }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h02, ptr addrspace(1) @h03 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h04, ptr addrspace(1) @h05 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h06, ptr addrspace(1) @h07 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h08, ptr addrspace(1) @h09 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h10, ptr addrspace(1) @h11 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h12, ptr addrspace(1) @h13 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h14, ptr addrspace(1) @h15 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h16, ptr addrspace(1) @h17 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h18, ptr addrspace(1) @h19 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h20, ptr addrspace(1) @h21 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h22, ptr addrspace(1) @h23 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h24, ptr addrspace(1) @h25 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h26, ptr addrspace(1) @h27 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h28, ptr addrspace(1) @h29 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h30, ptr addrspace(1) @h31 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h32, ptr addrspace(1) @h33 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h34, ptr addrspace(1) @h35 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h36, ptr addrspace(1) @h37 }, { ptr addrspace(1), ptr addrspace(1) } { ptr addrspace(1) @h38, ptr addrspace(1) @h39 }]
; CHECK-LABEL: record_field:
; CHECK: .section .avm.stackcalls
; CHECK-COUNT-39: .3byte h{{[0-9][0-9]}}
; CHECK-NOT: .3byte h
define void @record_field(i16 %index) addrspace(1) {
  %entry = getelementptr [20 x { ptr addrspace(1), ptr addrspace(1) }], ptr addrspace(1) @records, i16 0, i16 %index, i32 1
  %target = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  tail call addrspace(1) void %target()
  ret void
}

; A cursor that steps by less than an entry may read across two of them, which
; leaves the call unresolved (gap reason 1, unknown pointer flow).
; CHECK-LABEL: walked_bytes:
; CHECK: .section .avm.stackcalls
; CHECK: .short 1
; CHECK-NEXT: .byte 0
; CHECK-NEXT: .short 0
; CHECK-NEXT: .byte 1
define void @walked_bytes(i16 %count) addrspace(1) {
start:
  br label %loop
loop:
  %i = phi i16 [ 0, %start ], [ %next, %loop ]
  %cursor = phi ptr addrspace(1) [ @table, %start ], [ %advanced, %loop ]
  %target = load ptr addrspace(1), ptr addrspace(1) %cursor, align 1
  call addrspace(1) void %target()
  %advanced = getelementptr i8, ptr addrspace(1) %cursor, i16 1
  %next = add i16 %i, 1
  %more = icmp ult i16 %next, %count
  br i1 %more, label %loop, label %done
done:
  ret void
}

; A writable table is not a table of known entries.
@writable = internal global [40 x ptr addrspace(1)] [
  ptr addrspace(1) @h00, ptr addrspace(1) @h01, ptr addrspace(1) @h02, ptr addrspace(1) @h03,
  ptr addrspace(1) @h04, ptr addrspace(1) @h05, ptr addrspace(1) @h06, ptr addrspace(1) @h07,
  ptr addrspace(1) @h08, ptr addrspace(1) @h09, ptr addrspace(1) @h10, ptr addrspace(1) @h11,
  ptr addrspace(1) @h12, ptr addrspace(1) @h13, ptr addrspace(1) @h14, ptr addrspace(1) @h15,
  ptr addrspace(1) @h16, ptr addrspace(1) @h17, ptr addrspace(1) @h18, ptr addrspace(1) @h19,
  ptr addrspace(1) @h20, ptr addrspace(1) @h21, ptr addrspace(1) @h22, ptr addrspace(1) @h23,
  ptr addrspace(1) @h24, ptr addrspace(1) @h25, ptr addrspace(1) @h26, ptr addrspace(1) @h27,
  ptr addrspace(1) @h28, ptr addrspace(1) @h29, ptr addrspace(1) @h30, ptr addrspace(1) @h31,
  ptr addrspace(1) @h32, ptr addrspace(1) @h33, ptr addrspace(1) @h34, ptr addrspace(1) @h35,
  ptr addrspace(1) @h36, ptr addrspace(1) @h37, ptr addrspace(1) @h38, ptr addrspace(1) @h39]
; CHECK-LABEL: mutable_table:
; CHECK: .section .avm.stackcalls
; CHECK: .short 1
; CHECK-NEXT: .byte 0
; CHECK-NEXT: .short 0
; CHECK-NEXT: .byte 3
define void @mutable_table(i16 %index) addrspace(1) {
  %entry = getelementptr [40 x ptr addrspace(1)], ptr @writable, i16 0, i16 %index
  %target = load ptr addrspace(1), ptr %entry, align 1
  tail call addrspace(1) void %target()
  ret void
}

; A table that also holds a data pointer is enumerated entry by entry, and forty
; functions are more than the limit (gap reason 2).
@object = internal addrspace(1) constant i8 0
@mixed = internal addrspace(1) constant [41 x ptr addrspace(1)] [
  ptr addrspace(1) @h00, ptr addrspace(1) @h01, ptr addrspace(1) @h02, ptr addrspace(1) @h03,
  ptr addrspace(1) @h04, ptr addrspace(1) @h05, ptr addrspace(1) @h06, ptr addrspace(1) @h07,
  ptr addrspace(1) @h08, ptr addrspace(1) @h09, ptr addrspace(1) @h10, ptr addrspace(1) @h11,
  ptr addrspace(1) @h12, ptr addrspace(1) @h13, ptr addrspace(1) @h14, ptr addrspace(1) @h15,
  ptr addrspace(1) @h16, ptr addrspace(1) @h17, ptr addrspace(1) @h18, ptr addrspace(1) @h19,
  ptr addrspace(1) @h20, ptr addrspace(1) @h21, ptr addrspace(1) @h22, ptr addrspace(1) @h23,
  ptr addrspace(1) @h24, ptr addrspace(1) @h25, ptr addrspace(1) @h26, ptr addrspace(1) @h27,
  ptr addrspace(1) @h28, ptr addrspace(1) @h29, ptr addrspace(1) @h30, ptr addrspace(1) @h31,
  ptr addrspace(1) @h32, ptr addrspace(1) @h33, ptr addrspace(1) @h34, ptr addrspace(1) @h35,
  ptr addrspace(1) @h36, ptr addrspace(1) @h37, ptr addrspace(1) @h38, ptr addrspace(1) @h39,
  ptr addrspace(1) @object]
; CHECK-LABEL: mixed_table:
; CHECK: .section .avm.stackcalls
; CHECK: .short 2
; CHECK-NEXT: .byte 0
; CHECK-NEXT: .short 0
; CHECK-NEXT: .byte 3
define void @mixed_table(i16 %index) addrspace(1) {
  %entry = getelementptr [41 x ptr addrspace(1)], ptr addrspace(1) @mixed, i16 0, i16 %index
  %target = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  tail call addrspace(1) void %target()
  ret void
}

; The limit bounds how many tables one value may name.
@one0 = internal addrspace(1) constant [1 x ptr addrspace(1)] [ptr addrspace(1) @h00]
@one1 = internal addrspace(1) constant [1 x ptr addrspace(1)] [ptr addrspace(1) @h01]
@one2 = internal addrspace(1) constant [1 x ptr addrspace(1)] [ptr addrspace(1) @h02]
@one3 = internal addrspace(1) constant [1 x ptr addrspace(1)] [ptr addrspace(1) @h03]
@one4 = internal addrspace(1) constant [1 x ptr addrspace(1)] [ptr addrspace(1) @h04]
; CHECK-LABEL: five_tables:
; CHECK: .section .avm.stackcalls
; LIMIT: .short 2
; LIMIT-NEXT: .byte 0
; LIMIT-NEXT: .short 0
; LIMIT-NEXT: .byte 3
define void @five_tables(i16 %index, i1 %w, i1 %x, i1 %y, i1 %z) addrspace(1) {
  %e0 = getelementptr [1 x ptr addrspace(1)], ptr addrspace(1) @one0, i16 0, i16 %index
  %f0 = load ptr addrspace(1), ptr addrspace(1) %e0, align 1
  %e1 = getelementptr [1 x ptr addrspace(1)], ptr addrspace(1) @one1, i16 0, i16 %index
  %f1 = load ptr addrspace(1), ptr addrspace(1) %e1, align 1
  %e2 = getelementptr [1 x ptr addrspace(1)], ptr addrspace(1) @one2, i16 0, i16 %index
  %f2 = load ptr addrspace(1), ptr addrspace(1) %e2, align 1
  %e3 = getelementptr [1 x ptr addrspace(1)], ptr addrspace(1) @one3, i16 0, i16 %index
  %f3 = load ptr addrspace(1), ptr addrspace(1) %e3, align 1
  %e4 = getelementptr [1 x ptr addrspace(1)], ptr addrspace(1) @one4, i16 0, i16 %index
  %f4 = load ptr addrspace(1), ptr addrspace(1) %e4, align 1
  %a = select i1 %w, ptr addrspace(1) %f0, ptr addrspace(1) %f1
  %b = select i1 %x, ptr addrspace(1) %f2, ptr addrspace(1) %a
  %c = select i1 %y, ptr addrspace(1) %f3, ptr addrspace(1) %b
  %d = select i1 %z, ptr addrspace(1) %f4, ptr addrspace(1) %c
  tail call addrspace(1) void %d()
  ret void
}

declare void @h00() addrspace(1)
declare void @h01() addrspace(1)
declare void @h02() addrspace(1)
declare void @h03() addrspace(1)
declare void @h04() addrspace(1)
declare void @h05() addrspace(1)
declare void @h06() addrspace(1)
declare void @h07() addrspace(1)
declare void @h08() addrspace(1)
declare void @h09() addrspace(1)
declare void @h10() addrspace(1)
declare void @h11() addrspace(1)
declare void @h12() addrspace(1)
declare void @h13() addrspace(1)
declare void @h14() addrspace(1)
declare void @h15() addrspace(1)
declare void @h16() addrspace(1)
declare void @h17() addrspace(1)
declare void @h18() addrspace(1)
declare void @h19() addrspace(1)
declare void @h20() addrspace(1)
declare void @h21() addrspace(1)
declare void @h22() addrspace(1)
declare void @h23() addrspace(1)
declare void @h24() addrspace(1)
declare void @h25() addrspace(1)
declare void @h26() addrspace(1)
declare void @h27() addrspace(1)
declare void @h28() addrspace(1)
declare void @h29() addrspace(1)
declare void @h30() addrspace(1)
declare void @h31() addrspace(1)
declare void @h32() addrspace(1)
declare void @h33() addrspace(1)
declare void @h34() addrspace(1)
declare void @h35() addrspace(1)
declare void @h36() addrspace(1)
declare void @h37() addrspace(1)
declare void @h38() addrspace(1)
declare void @h39() addrspace(1)
