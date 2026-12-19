; RUN: llc -mtriple=avm -O2 -stop-after=avm-byte-phis %s -o - | FileCheck %s --check-prefix=IR
; RUN: llc -mtriple=avm -O2 -verify-machineinstrs %s -o - | FileCheck %s --check-prefix=ASM

; Keep the shifted mask in a native word across iterations so the byte
; logical shift needs no mask to clear bits shifted in from the upper byte.
define void @shift_mask(i8 zeroext %seed, ptr %out) {
; IR-LABEL: define void @shift_mask(
; IR: [[SEED:%[^ ]+]] = zext i8 %seed to i16
; IR: [[MASK:%[^ ]+]] = phi i16 [ [[SEED]], %entry ], [ [[NEXT:%[^ ]+]], %latch ]
; IR: [[BYTE:%[^ ]+]] = trunc i16 [[MASK]] to i8
; IR: and i8 [[BYTE]], 1
; IR: [[NEXT]] = lshr i16 [[MASK]], 1
; IR: [[SHIFTED:%[^ ]+]] = trunc i16 [[NEXT]] to i8
; IR: icmp eq i8 [[SHIFTED]], 0
; ASM-LABEL: shift_mask:
; ASM-NOT: ldi{{[0-9]+}} {{.*}}, 127{{$}}
; ASM: lsr16.1
; ASM-NOT: ldi{{[0-9]+}} {{.*}}, 127{{$}}
; ASM: ret
entry:
  br label %loop

loop:
  %mask = phi i8 [%seed, %entry], [%next, %latch]
  %bit = and i8 %mask, 1
  %set = icmp ne i8 %bit, 0
  br i1 %set, label %write, label %latch

write:
  store volatile i8 1, ptr %out
  br label %latch

latch:
  %next = lshr i8 %mask, 1
  %done = icmp eq i8 %next, 0
  br i1 %done, label %exit, label %loop

exit:
  ret void
}

; Clear the high byte once when the mask comes from a wider value whose high
; byte is nonzero. Shifting the original word would corrupt the low byte.
define void @shift_truncated_mask(i16 range(i16 256, 512) %word, ptr %out) {
; IR-LABEL: define void @shift_truncated_mask(
; IR: [[BYTE:%[^ ]+]] = trunc i16 %word to i8
; IR: [[SEED:%[^ ]+]] = zext i8 [[BYTE]] to i16
; IR: [[MASK:%[^ ]+]] = phi i16 [ [[SEED]], %entry ], [ [[NEXT:%[^ ]+]], %loop ]
; IR: [[NEXT]] = lshr i16 [[MASK]], 1
; ASM-LABEL: shift_truncated_mask:
; ASM: zext8
; ASM: lsr16.1
entry:
  %seed = trunc i16 %word to i8
  br label %loop

loop:
  %mask = phi i8 [%seed, %entry], [%next, %loop]
  %bit = and i8 %mask, 1
  store volatile i8 %bit, ptr %out
  %next = lshr i8 %mask, 1
  %done = icmp eq i8 %next, 0
  br i1 %done, label %exit, label %loop

exit:
  ret void
}

; Two live masks contributing to one exit test should stay byte recurrences.
define i8 @joint_exit(i8 %a, i8 %b) {
; IR-LABEL: define i8 @joint_exit(
; IR: %x = phi i8
; IR: %y = phi i8
; IR: %x.next = lshr i8 %x, 1
; IR: %y.next = lshr i8 %y, 1
entry:
  br label %loop

loop:
  %x = phi i8 [%a, %entry], [%x.next, %loop]
  %y = phi i8 [%b, %entry], [%y.next, %loop]
  %x.next = lshr i8 %x, 1
  %y.next = lshr i8 %y, 1
  %both = or i8 %x.next, %y.next
  %done = icmp eq i8 %both, 0
  br i1 %done, label %exit, label %loop

exit:
  ret i8 %x
}

; A variable shift count stays in range, but the recurrence is outside the
; constant-shift optimization.
define void @variable_shift_mask(i8 zeroext %seed, i8 range(i8 1, 8) %count, ptr %out) {
; IR-LABEL: define void @variable_shift_mask(
; IR: %mask = phi i8 [ %seed, %entry ], [ %next, %loop ]
; IR: %next = lshr i8 %mask, %count
entry:
  br label %loop

loop:
  %mask = phi i8 [%seed, %entry], [%next, %loop]
  %bit = and i8 %mask, 1
  store volatile i8 %bit, ptr %out
  %next = lshr i8 %mask, %count
  %done = icmp eq i8 %next, 0
  br i1 %done, label %exit, label %loop

exit:
  ret void
}
