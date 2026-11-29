; RUN: llc -mtriple=avm -O0 -verify-machineinstrs %s -o - | FileCheck %s
; RUN: llc -mtriple=avm -O2 -verify-machineinstrs %s -o - | FileCheck %s
; RUN: llc -mtriple=avm -O0 -avm-stack-offset-limit=4 %s -o - \
; RUN:   | FileCheck %s --check-prefix=LIMIT

target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"

; Forty tables of two functions each, and a table that lists them. The analysis
; keeps every function, table and object that a value may name.
@t00 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a00, ptr addrspace(1) @b00]
@t01 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a01, ptr addrspace(1) @b01]
@t02 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a02, ptr addrspace(1) @b02]
@t03 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a03, ptr addrspace(1) @b03]
@t04 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a04, ptr addrspace(1) @b04]
@t05 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a05, ptr addrspace(1) @b05]
@t06 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a06, ptr addrspace(1) @b06]
@t07 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a07, ptr addrspace(1) @b07]
@t08 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a08, ptr addrspace(1) @b08]
@t09 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a09, ptr addrspace(1) @b09]
@t10 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a10, ptr addrspace(1) @b10]
@t11 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a11, ptr addrspace(1) @b11]
@t12 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a12, ptr addrspace(1) @b12]
@t13 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a13, ptr addrspace(1) @b13]
@t14 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a14, ptr addrspace(1) @b14]
@t15 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a15, ptr addrspace(1) @b15]
@t16 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a16, ptr addrspace(1) @b16]
@t17 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a17, ptr addrspace(1) @b17]
@t18 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a18, ptr addrspace(1) @b18]
@t19 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a19, ptr addrspace(1) @b19]
@t20 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a20, ptr addrspace(1) @b20]
@t21 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a21, ptr addrspace(1) @b21]
@t22 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a22, ptr addrspace(1) @b22]
@t23 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a23, ptr addrspace(1) @b23]
@t24 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a24, ptr addrspace(1) @b24]
@t25 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a25, ptr addrspace(1) @b25]
@t26 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a26, ptr addrspace(1) @b26]
@t27 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a27, ptr addrspace(1) @b27]
@t28 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a28, ptr addrspace(1) @b28]
@t29 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a29, ptr addrspace(1) @b29]
@t30 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a30, ptr addrspace(1) @b30]
@t31 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a31, ptr addrspace(1) @b31]
@t32 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a32, ptr addrspace(1) @b32]
@t33 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a33, ptr addrspace(1) @b33]
@t34 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a34, ptr addrspace(1) @b34]
@t35 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a35, ptr addrspace(1) @b35]
@t36 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a36, ptr addrspace(1) @b36]
@t37 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a37, ptr addrspace(1) @b37]
@t38 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a38, ptr addrspace(1) @b38]
@t39 = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) @a39, ptr addrspace(1) @b39]
@tables = internal addrspace(1) constant [40 x ptr addrspace(1)] [
  ptr addrspace(1) @t00, ptr addrspace(1) @t01, ptr addrspace(1) @t02, ptr addrspace(1) @t03,
  ptr addrspace(1) @t04, ptr addrspace(1) @t05, ptr addrspace(1) @t06, ptr addrspace(1) @t07,
  ptr addrspace(1) @t08, ptr addrspace(1) @t09, ptr addrspace(1) @t10, ptr addrspace(1) @t11,
  ptr addrspace(1) @t12, ptr addrspace(1) @t13, ptr addrspace(1) @t14, ptr addrspace(1) @t15,
  ptr addrspace(1) @t16, ptr addrspace(1) @t17, ptr addrspace(1) @t18, ptr addrspace(1) @t19,
  ptr addrspace(1) @t20, ptr addrspace(1) @t21, ptr addrspace(1) @t22, ptr addrspace(1) @t23,
  ptr addrspace(1) @t24, ptr addrspace(1) @t25, ptr addrspace(1) @t26, ptr addrspace(1) @t27,
  ptr addrspace(1) @t28, ptr addrspace(1) @t29, ptr addrspace(1) @t30, ptr addrspace(1) @t31,
  ptr addrspace(1) @t32, ptr addrspace(1) @t33, ptr addrspace(1) @t34, ptr addrspace(1) @t35,
  ptr addrspace(1) @t36, ptr addrspace(1) @t37, ptr addrspace(1) @t38, ptr addrspace(1) @t39]

; An address read from a table here names the start of a table, so a variable
; index into that table reads one of its entries.
; CHECK-LABEL: nested:
; CHECK: .section .avm.stackcalls
; CHECK-COUNT-80: .3byte {{[ab][0-9][0-9]}}
; CHECK-NOT: .3byte {{[ab][0-9]}}
define void @nested(i16 %i, i16 %j) addrspace(1) {
  %outer = getelementptr [40 x ptr addrspace(1)], ptr addrspace(1) @tables, i16 0, i16 %i
  %table = load ptr addrspace(1), ptr addrspace(1) %outer, align 1
  %entry = getelementptr [2 x ptr addrspace(1)], ptr addrspace(1) %table, i16 0, i16 %j
  %target = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  tail call addrspace(1) void %target()
  ret void
}

; A fixed field of a structure that a table lists is that field of each one.
; CHECK-LABEL: second_field:
; CHECK: .section .avm.stackcalls
; CHECK-COUNT-40: .3byte b{{[0-9][0-9]}}
; CHECK-NOT: .3byte {{[ab][0-9]}}
define void @second_field(i16 %i) addrspace(1) {
  %outer = getelementptr [40 x ptr addrspace(1)], ptr addrspace(1) @tables, i16 0, i16 %i
  %record = load ptr addrspace(1), ptr addrspace(1) %outer, align 1
  %field = getelementptr [2 x ptr addrspace(1)], ptr addrspace(1) %record, i16 0, i16 1
  %target = load ptr addrspace(1), ptr addrspace(1) %field, align 1
  tail call addrspace(1) void %target()
  ret void
}

; A table chosen at run time and kept in writable memory.
@current = internal global ptr addrspace(1) null
define void @choose(i1 %which) addrspace(1) {
  %table = select i1 %which, ptr addrspace(1) @t00, ptr addrspace(1) @t01
  store ptr addrspace(1) %table, ptr @current, align 1
  ret void
}
; CHECK-LABEL: kept:
; CHECK: .section .avm.stackcalls
; CHECK-COUNT-4: .3byte {{[ab]0[01]}}
; CHECK-NOT: .3byte {{[ab][0-9]}}
define void @kept(i16 %j) addrspace(1) {
  %table = load ptr addrspace(1), ptr @current, align 1
  %entry = getelementptr [2 x ptr addrspace(1)], ptr addrspace(1) %table, i16 0, i16 %j
  %target = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  tail call addrspace(1) void %target()
  ret void
}

; An address in the middle of an entry may read across two of them, which leaves
; the call unresolved (gap reason 1, unknown pointer flow).
@skewed = internal addrspace(1) constant [2 x ptr addrspace(1)] [
  ptr addrspace(1) getelementptr (i8, ptr addrspace(1) @t00, i16 1), ptr addrspace(1) @t01]
; CHECK-LABEL: misaligned:
; CHECK: .section .avm.stackcalls
; CHECK: .short 1
; CHECK-NEXT: .byte 0
; CHECK-NEXT: .short 0
; CHECK-NEXT: .byte 3
define void @misaligned(i16 %i, i16 %j) addrspace(1) {
  %outer = getelementptr [2 x ptr addrspace(1)], ptr addrspace(1) @skewed, i16 0, i16 %i
  %table = load ptr addrspace(1), ptr addrspace(1) %outer, align 1
  %entry = getelementptr [2 x ptr addrspace(1)], ptr addrspace(1) %table, i16 0, i16 %j
  %target = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  tail call addrspace(1) void %target()
  ret void
}

; A pointer that walks a table shorter than the offset limit passes its end
; before the limit stops it. A load outside a constant is undefined, so the
; walk still reads only the table's entries, from either of its ends.
@short = internal addrspace(1) constant [3 x ptr addrspace(1)] [ptr addrspace(1) @a00, ptr addrspace(1) @a01, ptr addrspace(1) @a02]
; CHECK-LABEL: walked_short:
; CHECK: .section .avm.stackcalls
; CHECK: .3byte a00
; CHECK: .3byte a01
; CHECK: .3byte a02
; CHECK: .3byte a00
; CHECK: .3byte a01
; CHECK: .3byte a02
define void @walked_short(i16 %count) addrspace(1) {
start:
  br label %loop
loop:
  %i = phi i16 [ 0, %start ], [ %next, %loop ]
  %up = phi ptr addrspace(1) [ @short, %start ], [ %after, %loop ]
  %down = phi ptr addrspace(1) [ getelementptr ([3 x ptr addrspace(1)], ptr addrspace(1) @short, i16 0, i16 2), %start ], [ %before, %loop ]
  %first = load ptr addrspace(1), ptr addrspace(1) %up, align 1
  call addrspace(1) void %first()
  %second = load ptr addrspace(1), ptr addrspace(1) %down, align 1
  call addrspace(1) void %second()
  %after = getelementptr ptr addrspace(1), ptr addrspace(1) %up, i16 1
  %before = getelementptr ptr addrspace(1), ptr addrspace(1) %down, i16 -1
  %next = add i16 %i, 1
  %more = icmp ult i16 %next, %count
  br i1 %more, label %loop, label %done
done:
  ret void
}

; A pointer that may hold more offsets within one object than the limit keeps
; only the object, whose fields are then unknown if it is writable.
@slots = internal global [5 x ptr addrspace(1)] zeroinitializer
define void @fill() addrspace(1) {
  store ptr addrspace(1) @a00, ptr getelementptr ([5 x ptr addrspace(1)], ptr @slots, i16 0, i16 0), align 1
  store ptr addrspace(1) @a01, ptr getelementptr ([5 x ptr addrspace(1)], ptr @slots, i16 0, i16 1), align 1
  store ptr addrspace(1) @a02, ptr getelementptr ([5 x ptr addrspace(1)], ptr @slots, i16 0, i16 2), align 1
  store ptr addrspace(1) @a03, ptr getelementptr ([5 x ptr addrspace(1)], ptr @slots, i16 0, i16 3), align 1
  store ptr addrspace(1) @a04, ptr getelementptr ([5 x ptr addrspace(1)], ptr @slots, i16 0, i16 4), align 1
  ret void
}
; CHECK-LABEL: five_offsets:
; CHECK: .section .avm.stackcalls
; CHECK-COUNT-5: .3byte a0{{[0-4]}}
; LIMIT-LABEL: five_offsets:
; LIMIT: .section .avm.stackcalls
; LIMIT: .short 1
; LIMIT-NEXT: .byte 0
; LIMIT-NEXT: .short 0
; LIMIT-NEXT: .byte 3
define void @five_offsets(i1 %w, i1 %x, i1 %y, i1 %z) addrspace(1) {
  %a = select i1 %w, ptr getelementptr ([5 x ptr addrspace(1)], ptr @slots, i16 0, i16 0), ptr getelementptr ([5 x ptr addrspace(1)], ptr @slots, i16 0, i16 1)
  %b = select i1 %x, ptr %a, ptr getelementptr ([5 x ptr addrspace(1)], ptr @slots, i16 0, i16 2)
  %c = select i1 %y, ptr %b, ptr getelementptr ([5 x ptr addrspace(1)], ptr @slots, i16 0, i16 3)
  %d = select i1 %z, ptr %c, ptr getelementptr ([5 x ptr addrspace(1)], ptr @slots, i16 0, i16 4)
  %target = load ptr addrspace(1), ptr %d, align 1
  tail call addrspace(1) void %target()
  ret void
}

declare void @a00() addrspace(1)
declare void @b00() addrspace(1)
declare void @a01() addrspace(1)
declare void @b01() addrspace(1)
declare void @a02() addrspace(1)
declare void @b02() addrspace(1)
declare void @a03() addrspace(1)
declare void @b03() addrspace(1)
declare void @a04() addrspace(1)
declare void @b04() addrspace(1)
declare void @a05() addrspace(1)
declare void @b05() addrspace(1)
declare void @a06() addrspace(1)
declare void @b06() addrspace(1)
declare void @a07() addrspace(1)
declare void @b07() addrspace(1)
declare void @a08() addrspace(1)
declare void @b08() addrspace(1)
declare void @a09() addrspace(1)
declare void @b09() addrspace(1)
declare void @a10() addrspace(1)
declare void @b10() addrspace(1)
declare void @a11() addrspace(1)
declare void @b11() addrspace(1)
declare void @a12() addrspace(1)
declare void @b12() addrspace(1)
declare void @a13() addrspace(1)
declare void @b13() addrspace(1)
declare void @a14() addrspace(1)
declare void @b14() addrspace(1)
declare void @a15() addrspace(1)
declare void @b15() addrspace(1)
declare void @a16() addrspace(1)
declare void @b16() addrspace(1)
declare void @a17() addrspace(1)
declare void @b17() addrspace(1)
declare void @a18() addrspace(1)
declare void @b18() addrspace(1)
declare void @a19() addrspace(1)
declare void @b19() addrspace(1)
declare void @a20() addrspace(1)
declare void @b20() addrspace(1)
declare void @a21() addrspace(1)
declare void @b21() addrspace(1)
declare void @a22() addrspace(1)
declare void @b22() addrspace(1)
declare void @a23() addrspace(1)
declare void @b23() addrspace(1)
declare void @a24() addrspace(1)
declare void @b24() addrspace(1)
declare void @a25() addrspace(1)
declare void @b25() addrspace(1)
declare void @a26() addrspace(1)
declare void @b26() addrspace(1)
declare void @a27() addrspace(1)
declare void @b27() addrspace(1)
declare void @a28() addrspace(1)
declare void @b28() addrspace(1)
declare void @a29() addrspace(1)
declare void @b29() addrspace(1)
declare void @a30() addrspace(1)
declare void @b30() addrspace(1)
declare void @a31() addrspace(1)
declare void @b31() addrspace(1)
declare void @a32() addrspace(1)
declare void @b32() addrspace(1)
declare void @a33() addrspace(1)
declare void @b33() addrspace(1)
declare void @a34() addrspace(1)
declare void @b34() addrspace(1)
declare void @a35() addrspace(1)
declare void @b35() addrspace(1)
declare void @a36() addrspace(1)
declare void @b36() addrspace(1)
declare void @a37() addrspace(1)
declare void @b37() addrspace(1)
declare void @a38() addrspace(1)
declare void @b38() addrspace(1)
declare void @a39() addrspace(1)
declare void @b39() addrspace(1)
