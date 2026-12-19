; RUN: llc -mtriple=avm -O2 -verify-machineinstrs < %s | FileCheck %s --check-prefix=ASM
; RUN: llc -mtriple=avm -O2 -disable-lsr -print-after=avm-unit-stride-loops -o /dev/null < %s 2>&1 | FileCheck %s

; The second store may alias the first stream. Keep the final reload in its
; original position and use its value in the loop-carried sum.
define i16 @overlap(ptr %left, ptr %right) {
; ASM-LABEL: overlap:
; ASM: ld8u {{r[0-7], \[}}[[L:r[0-7]+]]{{\]}}
; ASM: ld8u {{r[0-7], \[}}[[R:r[0-7]+]]{{\]}}
; ASM: st8 {{\[}}[[L]]{{\]}},
; ASM: st8 {{\[}}[[R]]+],
; ASM: ld8u {{r[0-7], \[}}[[L]]+]
; ASM: cmp [[L]],
; ASM: brne
; CHECK-LABEL: define i16 @overlap(
; CHECK: [[END:%[^ ]+]] = getelementptr i8, ptr %left, i16 64
; CHECK: loop:
; CHECK-NEXT: %sum = phi i16 [ 0, %entry ], [ %total, %loop ]
; CHECK-NEXT: [[LEFT:%[^ ]+]] = phi ptr [ %left, %entry ], [ [[LEFT_NEXT:%[^ ]+]], %loop ]
; CHECK-NEXT: [[RIGHT:%[^ ]+]] = phi ptr [ %right, %entry ], [ [[RIGHT_NEXT:%[^ ]+]], %loop ]
; CHECK-NEXT: %a = load i8, ptr [[LEFT]], align 1
; CHECK-NEXT: %b = load i8, ptr [[RIGHT]], align 1
; CHECK-NEXT: %c = add i8
; CHECK-NEXT: store i8 %c, ptr [[LEFT]], align 1
; CHECK-NEXT: %d = xor i8
; CHECK-NEXT: store i8 %d, ptr [[RIGHT]], align 1
; CHECK-NEXT: %reloaded = load i8, ptr [[LEFT]], align 1
; CHECK-NEXT: %w0 = zext i8 %reloaded to i16
; CHECK: %total = add i16 %s, %w0
; CHECK: [[LEFT_NEXT]] = getelementptr i8, ptr [[LEFT]], i16 1
; CHECK-NEXT: [[RIGHT_NEXT]] = getelementptr i8, ptr [[RIGHT]], i16 1
; CHECK-NEXT: [[DONE:%[^ ]+]] = icmp eq ptr [[LEFT_NEXT]], [[END]]
; CHECK-NEXT: br i1 [[DONE]], label %exit, label %loop
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ 0, %entry ], [ %total, %loop ]
  %lp = getelementptr i8, ptr %left, i16 %i
  %a = load i8, ptr %lp, align 1
  %rp = getelementptr i8, ptr %right, i16 %i
  %b = load i8, ptr %rp, align 1
  %c = add i8 %b, %a
  store i8 %c, ptr %lp, align 1
  %d = xor i8 %c, %b
  store i8 %d, ptr %rp, align 1
  %reloaded = load i8, ptr %lp, align 1
  %w0 = zext i8 %reloaded to i16
  %w1 = zext i8 %d to i16
  %s = add i16 %sum, %w1
  %total = add i16 %s, %w0
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 64
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %total
}

; A two-byte stride advances both pointers by two and scales the end offset.
define i16 @stride_two(ptr %left, ptr %right) {
; CHECK-LABEL: define i16 @stride_two(
; CHECK: [[END:%[^ ]+]] = getelementptr i8, ptr %left, i16 64
; CHECK: loop:
; CHECK-NEXT: %sum = phi i16
; CHECK-NEXT: [[LEFT:%[^ ]+]] = phi ptr [ %left, %entry ], [ [[LEFT_NEXT:%[^ ]+]], %loop ]
; CHECK-NEXT: [[RIGHT:%[^ ]+]] = phi ptr [ %right, %entry ], [ [[RIGHT_NEXT:%[^ ]+]], %loop ]
; CHECK-NEXT: %a = load i16, ptr [[LEFT]], align 1
; CHECK-NEXT: %b = load i16, ptr [[RIGHT]], align 1
; CHECK-NEXT: store i16 %b, ptr [[LEFT]], align 1
; CHECK-NEXT: store i16 %a, ptr [[RIGHT]], align 1
; CHECK: [[LEFT_NEXT]] = getelementptr i8, ptr [[LEFT]], i16 2
; CHECK-NEXT: [[RIGHT_NEXT]] = getelementptr i8, ptr [[RIGHT]], i16 2
; CHECK-NEXT: [[DONE:%[^ ]+]] = icmp eq ptr [[LEFT_NEXT]], [[END]]
; CHECK-NEXT: br i1 [[DONE]], label %exit, label %loop
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ 0, %entry ], [ %total, %loop ]
  %offset = shl i16 %i, 1
  %lp = getelementptr i8, ptr %left, i16 %offset
  %a = load i16, ptr %lp, align 1
  %rp = getelementptr i8, ptr %right, i16 %offset
  %b = load i16, ptr %rp, align 1
  store i16 %b, ptr %lp, align 1
  store i16 %a, ptr %rp, align 1
  %total = add i16 %sum, %a
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 32
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %total
}

; A third stream exceeds the pass's two-stream limit.
define i16 @three_streams(ptr %left, ptr %right, ptr %third) {
; CHECK-LABEL: define i16 @three_streams(
; CHECK: loop:
; CHECK-NEXT: %i = phi i16
; CHECK-NOT: phi ptr
; CHECK: %next = add nuw nsw i16 %i, 1
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ 0, %entry ], [ %total, %loop ]
  %offset = shl i16 %i, 1
  %lp = getelementptr i8, ptr %left, i16 %offset
  %a = load i16, ptr %lp, align 1
  %rp = getelementptr i8, ptr %right, i16 %offset
  %b = load i16, ptr %rp, align 1
  %tp = getelementptr i8, ptr %third, i16 %offset
  %c = load i16, ptr %tp, align 1
  store i16 %c, ptr %lp, align 1
  store i16 %a, ptr %rp, align 1
  store i16 %b, ptr %tp, align 1
  %total = add i16 %sum, %c
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 32
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %total
}

; The repeated byte and word accesses have different strides.
define i16 @different_strides(ptr %left, ptr %right) {
; CHECK-LABEL: define i16 @different_strides(
; CHECK: loop:
; CHECK-NEXT: %i = phi i16
; CHECK-NOT: phi ptr
; CHECK: %next = add nuw nsw i16 %i, 1
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ 0, %entry ], [ %total, %loop ]
  %offset = shl i16 %i, 1
  %lp = getelementptr i8, ptr %left, i16 %i
  %a = load i8, ptr %lp, align 1
  %rp = getelementptr i8, ptr %right, i16 %offset
  %b = load i16, ptr %rp, align 1
  %low = trunc i16 %b to i8
  store i8 %low, ptr %lp, align 1
  %wide = zext i8 %a to i16
  store i16 %wide, ptr %rp, align 1
  %total = add i16 %sum, %b
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 32
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %total
}

; The second stream needs at least two accesses to justify another pointer.
define i16 @single_access_in_second_stream(ptr %left, ptr %right) {
; CHECK-LABEL: define i16 @single_access_in_second_stream(
; CHECK: loop:
; CHECK-NEXT: %i = phi i16
; CHECK-NOT: phi ptr
; CHECK: %next = add nuw nsw i16 %i, 1
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ 0, %entry ], [ %total, %loop ]
  %lp = getelementptr i8, ptr %left, i16 %i
  %a = load i8, ptr %lp, align 1
  %rp = getelementptr i8, ptr %right, i16 %i
  %b = load i8, ptr %rp, align 1
  store i8 %b, ptr %lp, align 1
  %wide = zext i8 %a to i16
  %total = add i16 %sum, %wide
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 32
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %total
}

; Computing the result also requires the integer induction variable.
define i16 @live_two_stream_counter(ptr %left, ptr %right) {
; CHECK-LABEL: define i16 @live_two_stream_counter(
; CHECK: loop:
; CHECK-NEXT: %i = phi i16
; CHECK-NOT: phi ptr
; CHECK: %next = add nuw nsw i16 %i, 1
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ 0, %entry ], [ %total, %loop ]
  %offset = shl i16 %i, 1
  %lp = getelementptr i8, ptr %left, i16 %offset
  %a = load i16, ptr %lp, align 1
  %rp = getelementptr i8, ptr %right, i16 %offset
  %b = load i16, ptr %rp, align 1
  store i16 %b, ptr %lp, align 1
  store i16 %a, ptr %rp, align 1
  %s = add i16 %sum, %a
  %total = add i16 %s, %i
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 32
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %total
}

; An additional accumulator increases loop-carried register pressure.
define i16 @extra_accumulator(ptr %left, ptr %right) {
; CHECK-LABEL: define i16 @extra_accumulator(
; CHECK: loop:
; CHECK-NEXT: %i = phi i16
; CHECK-NEXT: %sum = phi i16
; CHECK-NEXT: %bits = phi i16
; CHECK-NOT: phi ptr
; CHECK: %next = add nuw nsw i16 %i, 1
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ 0, %entry ], [ %total, %loop ]
  %bits = phi i16 [ 0, %entry ], [ %parity, %loop ]
  %offset = shl i16 %i, 1
  %lp = getelementptr i8, ptr %left, i16 %offset
  %a = load i16, ptr %lp, align 1
  %rp = getelementptr i8, ptr %right, i16 %offset
  %b = load i16, ptr %rp, align 1
  store i16 %b, ptr %lp, align 1
  store i16 %a, ptr %rp, align 1
  %total = add i16 %sum, %a
  %parity = xor i16 %bits, %b
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 32
  br i1 %done, label %exit, label %loop
exit:
  %result = xor i16 %total, %parity
  ret i16 %result
}
