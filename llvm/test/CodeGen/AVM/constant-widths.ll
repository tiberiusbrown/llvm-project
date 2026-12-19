; RUN: llc -mtriple=avm -O2 -verify-machineinstrs -print-after=avm-constant-widths %s -o %t 2>&1 \
; RUN:   | FileCheck %s --implicit-check-not=@runtime_width.width --implicit-check-not=@external_width.width \
; RUN:       --implicit-check-not=@address_taken.width --implicit-check-not=@size_width.width
; RUN: FileCheck %s --check-prefix=ASM < %t

target datalayout = "e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-n8:16-S8-P1"

@escaped = global ptr addrspace(1) @address_taken

; Specialize both the mask selection and the independent arithmetic use of
; the width. The function can still read from its pointer argument.
define internal i16 @row_window(ptr %base, i8 zeroext %width) noinline {
; CHECK-LABEL: define internal i16 @row_window(ptr %base, i8 zeroext %width)
; CHECK: icmp eq i8 13, 13
; CHECK: zext i8 13 to i16
; ASM-LABEL: row_window:
; ASM: addi.s8 {{r[0-9]+}}, 13
; ASM: ldi16 {{r[0-9]+}}, 8191
  %is_short = icmp eq i8 %width, 13
  %mask = select i1 %is_short, i16 8191, i16 32767
  %bits = load i16, ptr %base, align 1
  %wide = zext i8 %width to i16
  %sum = add i16 %bits, %wide
  %result = and i16 %sum, %mask
  ret i16 %result
}

define i16 @call_windows(ptr %left, ptr %right) {
; CHECK-LABEL: define i16 @call_windows(
; CHECK: call addrspace(1) i16 @row_window(ptr %left, i8 zeroext 13)
; CHECK: call addrspace(1) i16 @row_window.width(ptr %right, i8 zeroext 15)
  %a = call i16 @row_window(ptr %left, i8 zeroext 13)
  %b = call i16 @row_window(ptr %right, i8 zeroext 15)
  %sum = add i16 %a, %b
  ret i16 %sum
}

; A dynamic call prevents specializing the original body even with two known
; widths elsewhere. External visibility, an escaped address, and optsize also
; rule out specialization.
define internal i16 @runtime_width(i16 %bits, i8 %width) noinline {
; CHECK-LABEL: define internal i16 @runtime_width(
; CHECK: icmp eq i8 %width, 13
  %is_short = icmp eq i8 %width, 13
  %mask = select i1 %is_short, i16 8191, i16 32767
  %wide = zext i8 %width to i16
  %sum = add i16 %bits, %wide
  %result = and i16 %sum, %mask
  ret i16 %result
}

define i16 @external_width(i16 %bits, i8 %width) noinline {
; CHECK-LABEL: define i16 @external_width(
; CHECK: icmp eq i8 %width, 13
  %is_short = icmp eq i8 %width, 13
  %mask = select i1 %is_short, i16 8191, i16 32767
  %wide = zext i8 %width to i16
  %sum = add i16 %bits, %wide
  %result = and i16 %sum, %mask
  ret i16 %result
}

define internal i16 @address_taken(i16 %bits, i8 %width) noinline {
; CHECK-LABEL: define internal i16 @address_taken(
; CHECK: icmp eq i8 %width, 13
  %is_short = icmp eq i8 %width, 13
  %mask = select i1 %is_short, i16 8191, i16 32767
  %wide = zext i8 %width to i16
  %sum = add i16 %bits, %wide
  %result = and i16 %sum, %mask
  ret i16 %result
}

define internal i16 @size_width(i16 %bits, i8 %width) noinline optsize {
; CHECK-LABEL: define internal i16 @size_width(
; CHECK: icmp eq i8 %width, 13
  %is_short = icmp eq i8 %width, 13
  %mask = select i1 %is_short, i16 8191, i16 32767
  %wide = zext i8 %width to i16
  %sum = add i16 %bits, %wide
  %result = and i16 %sum, %mask
  ret i16 %result
}

define i16 @call_other(i16 %bits, i8 %dynamic) {
  %a = call i16 @runtime_width(i16 %bits, i8 13)
  %b = call i16 @runtime_width(i16 %bits, i8 15)
  %c = call i16 @runtime_width(i16 %bits, i8 %dynamic)
  %d = call i16 @external_width(i16 %bits, i8 13)
  %e = call i16 @external_width(i16 %bits, i8 15)
  %f = call i16 @address_taken(i16 %bits, i8 13)
  %g = call i16 @address_taken(i16 %bits, i8 15)
  %h = call i16 @size_width(i16 %bits, i8 13)
  %i = call i16 @size_width(i16 %bits, i8 15)
  %ab = add i16 %a, %b
  %cd = add i16 %c, %d
  %ef = add i16 %e, %f
  %gh = add i16 %g, %h
  %abcd = add i16 %ab, %cd
  %efgh = add i16 %ef, %gh
  %sum = add i16 %abcd, %efgh
  %result = add i16 %sum, %i
  ret i16 %result
}

; CHECK-LABEL: define internal i16 @row_window.width(ptr %base, i8 zeroext %width)
; CHECK: icmp eq i8 15, 13
; CHECK: zext i8 15 to i16
; ASM-LABEL: row_window.width:
; ASM: addi.s8 {{r[0-9]+}}, 15
; ASM: ldi16 {{r[0-9]+}}, 32767
