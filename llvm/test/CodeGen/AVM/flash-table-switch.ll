; RUN: llc -mtriple=avm -O2 -verify-machineinstrs -print-after=avm-integer-combine %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=IR

target datalayout = "e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-n8:16-S8-P1"

@masks = external addrspace(1) constant [7 x [13 x i16]], align 1
@wide_rows = external addrspace(1) constant [384 x i8], align 1

; The dungeon light masks use six explicit rows and a seventh for all other
; levels. Hoist the row pointer while keeping the load under the column guard.
define void @guarded_mask_rows(ptr %out, i8 noundef %level, i16 %limit) {
; IR-LABEL: define void @guarded_mask_rows(
; IR:       entry:
; IR-NEXT:  [[KEY:%.*]] = zext{{( nneg)?}} i8 %level to i16
; IR-NEXT:  [[IN_RANGE:%.*]] = icmp ult i16 [[KEY]], 6
; IR-NEXT:  [[ROW:%.*]] = select i1 [[IN_RANGE]], i16 [[KEY]], i16 6
; IR-NEXT:  [[OFFSET:%.*]] = mul{{( nuw)?}} i16 [[ROW]], 26
; IR-NEXT:  [[WIDE:%.*]] = zext{{( nneg)?}} i16 [[OFFSET]] to i24
; IR-NEXT:  [[BASE:%.*]] = getelementptr{{.*}} i8, ptr addrspace(1) @masks, i24 [[WIDE]]
; IR-NEXT:  br label %loop
; IR:       loop:
; IR-NOT:   load i16, ptr addrspace(1)
; IR:       br i1 %guard, label %dispatch, label %latch
; IR:       dispatch:
; IR-NOT:   switch i16
; IR-NOT:   load i16, ptr addrspace(1)
; IR:       br label %merge
; IR:       merge:
; IR-NOT:   phi ptr addrspace(1)
; IR:       [[ADDR:%.*]] = getelementptr{{.*}} [2 x i8], ptr addrspace(1) [[BASE]], i24 %column
; IR-NEXT:  %value = load i16, ptr addrspace(1) [[ADDR]], align 1
entry:
  br label %loop

loop:
  %dst = phi ptr [ %out, %entry ], [ %dst.next, %latch ]
  %i = phi i16 [ 0, %entry ], [ %next, %latch ]
  %guard = icmp ult i16 %i, %limit
  br i1 %guard, label %dispatch, label %latch

dispatch:
  %column = zext i16 %i to i24
  %key = zext i8 %level to i16
  switch i16 %key, label %last [
    i16 0, label %merge
    i16 1, label %one
    i16 2, label %two
    i16 3, label %three
    i16 4, label %four
    i16 5, label %five
  ]

one:
  br label %merge
two:
  br label %merge
three:
  br label %merge
four:
  br label %merge
five:
  br label %merge
last:
  br label %merge

merge:
  %base = phi ptr addrspace(1) [ @masks, %dispatch ],
      [ getelementptr inbounds nuw (i8, ptr addrspace(1) @masks, i24 26), %one ],
      [ getelementptr inbounds nuw (i8, ptr addrspace(1) @masks, i24 52), %two ],
      [ getelementptr inbounds nuw (i8, ptr addrspace(1) @masks, i24 78), %three ],
      [ getelementptr inbounds nuw (i8, ptr addrspace(1) @masks, i24 104), %four ],
      [ getelementptr inbounds nuw (i8, ptr addrspace(1) @masks, i24 130), %five ],
      [ getelementptr inbounds nuw (i8, ptr addrspace(1) @masks, i24 156), %last ]
  %addr = getelementptr inbounds nuw [2 x i8], ptr addrspace(1) %base, i24 %column
  %value = load i16, ptr addrspace(1) %addr, align 1
  br label %latch

latch:
  %result = phi i16 [ 0, %loop ], [ %value, %merge ]
  store i16 %result, ptr %dst, align 1
  %dst.next = getelementptr i16, ptr %dst, i16 1
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 13
  br i1 %done, label %exit, label %loop

exit:
  ret void
}

; Compare the full i16 key and keep the row offsets relative to the first
; row, even when it starts inside the table and the stride product exceeds 255.
define void @wide_key(i16 noundef %key) {
; IR-LABEL: define void @wide_key(
; IR:       entry:
; IR-NEXT:  [[IN_RANGE:%.*]] = icmp ult i16 %key, 3
; IR-NEXT:  [[ROW:%.*]] = select i1 [[IN_RANGE]], i16 %key, i16 3
; IR-NEXT:  [[OFFSET:%.*]] = mul{{( nuw)?}} i16 [[ROW]], 96
; IR-NEXT:  [[WIDE:%.*]] = zext{{( nneg)?}} i16 [[OFFSET]] to i24
; IR-NEXT:  [[BASE:%.*]] = getelementptr{{.*}} i8, ptr addrspace(1) getelementptr{{.*}} (i8, ptr addrspace(1) @wide_rows, i24 2), i24 [[WIDE]]
; IR-NEXT:  br label %loop
; IR:       loop:
; IR-NOT:   switch i16
; IR:       merge:
; IR-NOT:   phi ptr addrspace(1)
; IR:       load volatile i8, ptr addrspace(1) [[BASE]], align 1
entry:
  br label %loop

loop:
  %i = phi i16 [ 0, %entry ], [ %next, %merge ]
  switch i16 %key, label %last [
    i16 0, label %merge
    i16 1, label %one
    i16 2, label %two
  ]
one:
  br label %merge
two:
  br label %merge
last:
  br label %merge
merge:
  %base = phi ptr addrspace(1) [ getelementptr (i8, ptr addrspace(1) @wide_rows, i24 2), %loop ],
      [ getelementptr (i8, ptr addrspace(1) @wide_rows, i24 98), %one ],
      [ getelementptr (i8, ptr addrspace(1) @wide_rows, i24 194), %two ],
      [ getelementptr (i8, ptr addrspace(1) @wide_rows, i24 290), %last ]
  %value = load volatile i8, ptr addrspace(1) %base, align 1
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 13
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; The first pointer is poison, but all other rows can legally be read.
define void @flagged_first_row(i16 noundef %key) {
; IR-LABEL: define void @flagged_first_row(
; IR:       %avm.flash.row = getelementptr i8, ptr addrspace(1) getelementptr (i8, ptr addrspace(1) @wide_rows, i24 -2), i24 %
entry:
  br label %loop

loop:
  %i = phi i16 [ 0, %entry ], [ %next, %merge ]
  switch i16 %key, label %last [
    i16 0, label %merge
    i16 1, label %one
    i16 2, label %two
  ]
one:
  br label %merge
two:
  br label %merge
last:
  br label %merge
merge:
  %base = phi ptr addrspace(1) [ getelementptr inbounds (i8, ptr addrspace(1) @wide_rows, i24 -2), %loop ],
      [ getelementptr (i8, ptr addrspace(1) @wide_rows, i24 94), %one ],
      [ getelementptr (i8, ptr addrspace(1) @wide_rows, i24 190), %two ],
      [ getelementptr (i8, ptr addrspace(1) @wide_rows, i24 286), %last ]
  %value = load volatile i8, ptr addrspace(1) %base, align 1
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 13
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

define void @varying_key() {
; IR-LABEL: define void @varying_key(
; IR:       switch i16 %i, label %last
; IR:       %base = phi ptr addrspace(1)
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %merge ]
  switch i16 %i, label %last [
    i16 0, label %merge
    i16 1, label %one
    i16 2, label %two
  ]
one:
  br label %merge
two:
  br label %merge
last:
  br label %merge
merge:
  %base = phi ptr addrspace(1) [ @masks, %loop ],
      [ getelementptr (i8, ptr addrspace(1) @masks, i24 26), %one ],
      [ getelementptr (i8, ptr addrspace(1) @masks, i24 52), %two ],
      [ getelementptr (i8, ptr addrspace(1) @masks, i24 78), %last ]
  %value = load volatile i8, ptr addrspace(1) %base, align 1
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 13
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

define void @irregular_default(i16 noundef %key) {
; IR-LABEL: define void @irregular_default(
; IR:       switch i16 %key, label %last
; IR:       %base = phi ptr addrspace(1) {{.*}} i24 77)
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %merge ]
  switch i16 %key, label %last [
    i16 0, label %merge
    i16 1, label %one
    i16 2, label %two
  ]
one:
  br label %merge
two:
  br label %merge
last:
  br label %merge
merge:
  %base = phi ptr addrspace(1) [ @masks, %loop ],
      [ getelementptr (i8, ptr addrspace(1) @masks, i24 26), %one ],
      [ getelementptr (i8, ptr addrspace(1) @masks, i24 52), %two ],
      [ getelementptr (i8, ptr addrspace(1) @masks, i24 77), %last ]
  %value = load volatile i8, ptr addrspace(1) %base, align 1
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 13
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

define void @side_effect_in_case(i16 noundef %key, ptr %out) {
; IR-LABEL: define void @side_effect_in_case(
; IR:       switch i16 %key, label %last
; IR:       two:
; IR-NEXT:  store volatile i8 1, ptr %out, align 1
; IR:       %base = phi ptr addrspace(1)
entry:
  br label %loop
loop:
  %i = phi i16 [ 0, %entry ], [ %next, %merge ]
  switch i16 %key, label %last [
    i16 0, label %merge
    i16 1, label %one
    i16 2, label %two
  ]
one:
  br label %merge
two:
  store volatile i8 1, ptr %out, align 1
  br label %merge
last:
  br label %merge
merge:
  %base = phi ptr addrspace(1) [ @masks, %loop ],
      [ getelementptr (i8, ptr addrspace(1) @masks, i24 26), %one ],
      [ getelementptr (i8, ptr addrspace(1) @masks, i24 52), %two ],
      [ getelementptr (i8, ptr addrspace(1) @masks, i24 78), %last ]
  %value = load volatile i8, ptr addrspace(1) %base, align 1
  %next = add nuw nsw i16 %i, 1
  %done = icmp eq i16 %next, 13
  br i1 %done, label %exit, label %loop
exit:
  ret void
}
