; RUN: llc -mtriple=avm -O2 -verify-machineinstrs %s -o - \
; RUN:   | FileCheck %s --check-prefix=ASM

define i16 @complement(i16 %value) {
; ASM-LABEL:  complement:
; ASM:        ; %bb.0:
; ASM-NEXT:   not16 r4
; ASM-NEXT:   ret
  %result = xor i16 %value, -1
  ret i16 %result
}

define i16 @complement_live_source(i16 %value, ptr %out) {
; ASM-LABEL:  complement_live_source:
; ASM:        mov [[COMPLEMENT:r[0-35-7]]], r4
; ASM:        not16 [[COMPLEMENT]]
; ASM:        st16 [r5], [[COMPLEMENT]]
; ASM-NEXT:   ret
  %result = xor i16 %value, -1
  store volatile i16 %result, ptr %out, align 1
  ret i16 %value
}

define void @complement_loop(ptr %data, i16 %count) {
; ASM-LABEL:  complement_loop:
; Retain the one-byte XOR when the mask is already available.
; ASM:        ldi16 [[MASK:r[4-7]]], 65535
; ASM:        %loop
; ASM:        ld16 [[WORD:r[0-7]]], [{{r[0-7]}}]
; ASM:        xor [[WORD]], [[MASK]]
; ASM:        st16 [{{r[0-7][+]?}}], [[WORD]]
; ASM:        ret
entry:
  br label %loop

loop:
  %address = phi ptr [ %data, %entry ], [ %address.next, %loop ]
  %remaining = phi i16 [ %count, %entry ], [ %remaining.next, %loop ]
  %value = load volatile i16, ptr %address, align 1
  %result = xor i16 %value, -1
  store volatile i16 %result, ptr %address, align 1
  %address.next = getelementptr i16, ptr %address, i16 1
  %remaining.next = sub i16 %remaining, 1
  %done = icmp eq i16 %remaining.next, 0
  br i1 %done, label %exit, label %loop

exit:
  ret void
}

; The high byte of the result is live and must remain unchanged.
define i16 @xor_low_byte_mask(i16 %value) {
; ASM-LABEL:  xor_low_byte_mask:
; ASM-NOT:    not16
; ASM:        ret
  %result = xor i16 %value, 255
  ret i16 %result
}

define i16 @xor_all_but_low_bit(i16 %value) {
; ASM-LABEL:  xor_all_but_low_bit:
; ASM-NOT:    not16
; ASM:        ret
  %result = xor i16 %value, -2
  ret i16 %result
}
