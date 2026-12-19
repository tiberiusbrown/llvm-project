; RUN: llc -mtriple=avm -O2 -print-after=avm-integer-combine -o /dev/null %s 2>&1 | FileCheck %s --check-prefix=IR
; RUN: llc -mtriple=avm -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ASM

target datalayout = "e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-n8:16-S8-P1"

declare i32 @llvm.smax.i32(i32, i32)

; Both saturation boundaries are aligned to the high word of the input.
; Preserve the low word of the shifted value when it is in range.
define i16 @shift8(i32 %x) {
; ASM-LABEL: shift8:
; ASM-NOT: cmp32
; IR-LABEL: define i16 @shift8(
; IR: [[FROZEN:%.*]] = freeze i32 %x
; IR: [[HI_BITS:%.*]] = lshr i32 [[FROZEN]], 16
; IR: [[HI:%.*]] = trunc i32 [[HI_BITS]] to i16
; IR: [[ABOVE:%.*]] = icmp sgt i16 [[HI]], 127
; IR: br i1 [[ABOVE]], label %exit, label %clamp_low
; IR-DAG: [[BELOW:%.*]] = icmp slt i16 [[HI]], -128
; IR-DAG: [[SHIFT:%.*]] = lshr i32 [[FROZEN]], 8
; IR-DAG: [[WORD:%.*]] = trunc i32 [[SHIFT]] to i16
; IR: [[CLAMPED:%.*]] = select i1 [[BELOW]], i16 -32768, i16 [[WORD]]
; IR: %result = phi i16 [ [[CLAMPED]], %clamp_low ], [ 32767, %entry ]
entry:
  %shifted = ashr i32 %x, 8
  %above = icmp sgt i32 %shifted, 32767
  br i1 %above, label %exit, label %clamp_low
clamp_low:
  %clamped = tail call addrspace(1) i32 @llvm.smax.i32(i32 range(i32 -8388608, 8388608) %shifted, i32 -32768)
  %word = trunc nsw i32 %clamped to i16
  br label %exit
exit:
  %result = phi i16 [ %word, %clamp_low ], [ 32767, %entry ]
  ret i16 %result
}

define i16 @shift1(i32 %x) {
; ASM-LABEL: shift1:
; ASM-NOT: cmp32
; IR-LABEL: define i16 @shift1(
; IR: [[FROZEN:%.*]] = freeze i32 %x
; IR: [[HI_BITS:%.*]] = lshr i32 [[FROZEN]], 16
; IR: [[HI:%.*]] = trunc i32 [[HI_BITS]] to i16
; IR: icmp sgt i16 [[HI]], 0
; IR: icmp slt i16 [[HI]], -1
entry:
  %shifted = ashr i32 %x, 1
  %above = icmp sgt i32 %shifted, 32767
  br i1 %above, label %exit, label %clamp_low
clamp_low:
  %clamped = call addrspace(1) i32 @llvm.smax.i32(i32 %shifted, i32 -32768)
  %word = trunc i32 %clamped to i16
  br label %exit
exit:
  %result = phi i16 [ %word, %clamp_low ], [ 32767, %entry ]
  ret i16 %result
}

define i16 @shift15(i32 %x) {
; ASM-LABEL: shift15:
; ASM-NOT: cmp32
; IR-LABEL: define i16 @shift15(
; IR: [[FROZEN:%.*]] = freeze i32 %x
; IR: [[HI_BITS:%.*]] = lshr i32 [[FROZEN]], 16
; IR: [[HI:%.*]] = trunc i32 [[HI_BITS]] to i16
; IR: icmp sgt i16 [[HI]], 16383
; IR: icmp slt i16 [[HI]], -16384
entry:
  %shifted = ashr i32 %x, 15
  %above = icmp sgt i32 %shifted, 32767
  br i1 %above, label %exit, label %clamp_low
clamp_low:
  %clamped = call addrspace(1) i32 @llvm.smax.i32(i32 %shifted, i32 -32768)
  %word = trunc i32 %clamped to i16
  br label %exit
exit:
  %result = phi i16 [ %word, %clamp_low ], [ 32767, %entry ]
  ret i16 %result
}

; Moving either boundary one step makes it depend on the input's low word.
define i16 @unaligned_upper(i32 %x) {
; ASM-LABEL: unaligned_upper:
; IR-LABEL: define i16 @unaligned_upper(
; IR: [[SHIFT:%.*]] = ashr i32 %x, 8
; IR: icmp sgt i32 [[SHIFT]], 32766
; IR: @llvm.smax.i32(i32 [[SHIFT]], i32 -32768)
entry:
  %shifted = ashr i32 %x, 8
  %above = icmp sgt i32 %shifted, 32766
  br i1 %above, label %exit, label %clamp_low
clamp_low:
  %clamped = call addrspace(1) i32 @llvm.smax.i32(i32 %shifted, i32 -32768)
  %word = trunc i32 %clamped to i16
  br label %exit
exit:
  %result = phi i16 [ %word, %clamp_low ], [ 32766, %entry ]
  ret i16 %result
}

define i16 @unaligned_lower(i32 %x) {
; IR-LABEL: define i16 @unaligned_lower(
; IR: [[SHIFT:%.*]] = ashr i32 %x, 8
; IR: icmp sgt i32 [[SHIFT]], 32767
; IR: @llvm.smax.i32(i32 [[SHIFT]], i32 -32767)
entry:
  %shifted = ashr i32 %x, 8
  %above = icmp sgt i32 %shifted, 32767
  br i1 %above, label %exit, label %clamp_low
clamp_low:
  %clamped = call addrspace(1) i32 @llvm.smax.i32(i32 %shifted, i32 -32767)
  %word = trunc i32 %clamped to i16
  br label %exit
exit:
  %result = phi i16 [ %word, %clamp_low ], [ 32767, %entry ]
  ret i16 %result
}

; A full-width consumer also needs the sign bits of the shifted value.
define i16 @extra_shift_use(i32 %x, ptr %out) {
; IR-LABEL: define i16 @extra_shift_use(
; IR: [[SHIFT:%.*]] = ashr i32 %x, 8
; IR: store volatile i32 [[SHIFT]], ptr %out
; IR: icmp sgt i32 [[SHIFT]], 32767
; IR: @llvm.smax.i32(i32 [[SHIFT]], i32 -32768)
entry:
  %shifted = ashr i32 %x, 8
  store volatile i32 %shifted, ptr %out, align 1
  %above = icmp sgt i32 %shifted, 32767
  br i1 %above, label %exit, label %clamp_low
clamp_low:
  %clamped = call addrspace(1) i32 @llvm.smax.i32(i32 %shifted, i32 -32768)
  %word = trunc i32 %clamped to i16
  br label %exit
exit:
  %result = phi i16 [ %word, %clamp_low ], [ 32767, %entry ]
  ret i16 %result
}
