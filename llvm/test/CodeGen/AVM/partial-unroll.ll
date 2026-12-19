; RUN: opt -mtriple=avm -passes=loop-unroll -S < %s | FileCheck %s

@source = internal global [32 x i8] zeroinitializer
@flash = private constant [32 x i8] c"abcdefghijklmnopqrstuvwxyz012345"

; A byte reduction over a local RAM table can unroll four times without a
; remainder loop.
define i16 @ram_sum(i16 %seed) {
; CHECK-LABEL: define i16 @ram_sum(
; CHECK: loop:
; CHECK: %i = phi i16 [ 0, %entry ], [ [[NEXT:%[^ ]+]], %loop ]
; CHECK-COUNT-4: load i8
; CHECK-NOT: load i8
; CHECK: [[NEXT]] = add nuw nsw i16 %i, 4
; CHECK-NEXT: [[DONE:%[^ ]+]] = icmp eq i16 [[NEXT]], 256
; CHECK-NEXT: br i1 [[DONE]], label %exit, label %loop
; CHECK: exit:
; CHECK-NOT: br
; CHECK: ret i16
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ %seed, %entry ], [ %sum.next, %loop ]
  %index = and i16 %i, 31
  %p = getelementptr inbounds i8, ptr @source, i16 %index
  %byte = load i8, ptr %p, align 1
  %value = zext i8 %byte to i16
  %sum.next = add i16 %sum, %value
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 256
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %sum.next
}

define i32 @wide_sum(i32 %seed) {
; CHECK-LABEL: define i32 @wide_sum(
; CHECK: %byte = load i8
; CHECK-NOT: load
; CHECK: br i1 %done, label %exit, label %loop
; CHECK: ret i32
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i32 [ %seed, %entry ], [ %sum.next, %loop ]
  %index = and i16 %i, 31
  %p = getelementptr inbounds i8, ptr @source, i16 %index
  %byte = load i8, ptr %p, align 1
  %value = zext i8 %byte to i32
  %sum.next = add i32 %sum, %value
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 256
  br i1 %done, label %exit, label %loop
exit:
  ret i32 %sum.next
}

define i16 @unknown_sum(ptr %source, i16 %seed) {
; CHECK-LABEL: define i16 @unknown_sum(
; CHECK: %byte = load i8
; CHECK-NOT: load
; CHECK: br i1 %done, label %exit, label %loop
; CHECK: ret i16
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ %seed, %entry ], [ %sum.next, %loop ]
  %index = and i16 %i, 31
  %p = getelementptr inbounds i8, ptr %source, i16 %index
  %byte = load i8, ptr %p, align 1
  %value = zext i8 %byte to i16
  %sum.next = add i16 %sum, %value
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 256
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %sum.next
}

define i16 @flash_sum(i16 %seed) {
; CHECK-LABEL: define i16 @flash_sum(
; CHECK: %byte = load i8
; CHECK-NOT: load
; CHECK: br i1 %done, label %exit, label %loop
; CHECK: ret i16
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ %seed, %entry ], [ %sum.next, %loop ]
  %index = and i16 %i, 31
  %p = getelementptr inbounds i8, ptr @flash, i16 %index
  %byte = load i8, ptr %p, align 1
  %value = zext i8 %byte to i16
  %sum.next = add i16 %sum, %value
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 256
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %sum.next
}

define i16 @trip_not_divisible_by_four(i16 %seed) {
; CHECK-LABEL: define i16 @trip_not_divisible_by_four(
; CHECK: %byte = load i8
; CHECK-NOT: load
; CHECK: br i1 %done, label %exit, label %loop
; CHECK: ret i16
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %loop ]
  %sum = phi i16 [ %seed, %entry ], [ %sum.next, %loop ]
  %index = and i16 %i, 31
  %p = getelementptr inbounds i8, ptr @source, i16 %index
  %byte = load i8, ptr %p, align 1
  %value = zext i8 %byte to i16
  %sum.next = add i16 %sum, %value
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 258
  br i1 %done, label %exit, label %loop
exit:
  ret i16 %sum.next
}
