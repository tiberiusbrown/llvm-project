; RUN: llc -mtriple=avm -O2 -verify-machineinstrs -print-after=avm-integer-combine %s -o %t 2>&1 | FileCheck %s --check-prefix=IR
; RUN: FileCheck %s --check-prefix=ASM --input-file=%t

define i16 @div3_add(i16 %x) {
; IR-LABEL: define i16 @div3_add(
; IR:       %dividend = freeze i16 %x
; IR-NEXT:  %q = udiv i16 %dividend, 3
; IR-NEXT:  [[SHIFT:%.*]] = shl i16 %q, 1
; IR-NEXT:  [[RESULT:%.*]] = sub i16 %dividend, [[SHIFT]]
; IR-NEXT:  ret i16 [[RESULT]]
; ASM-LABEL: div3_add:
; ASM:       udiv16 [[Q:r[0-9]+]],
; ASM-NEXT:  add [[Q]], [[Q]]
; ASM-NEXT:  sub {{r[0-9]+}}, [[Q]]
; ASM-NEXT:  ret
  %dividend = freeze i16 %x
  %q = udiv i16 %dividend, 3
  %product = mul i16 %q, -3
  %r = add i16 %product, %dividend
  %result = add nuw nsw i16 %q, %r
  ret i16 %result
}

define i16 @div5_add_commuted(i16 %x) {
; IR-LABEL: define i16 @div5_add_commuted(
; IR:       %dividend = freeze i16 %x
; IR-NEXT:  %q = udiv i16 %dividend, 5
; IR-NEXT:  [[SHIFT:%.*]] = shl i16 %q, 2
; IR-NEXT:  [[RESULT:%.*]] = sub i16 %dividend, [[SHIFT]]
; IR-NEXT:  ret i16 [[RESULT]]
; ASM-LABEL: div5_add_commuted:
; ASM:       udiv16 [[Q:r[0-9]+]],
; ASM-NEXT:  add [[Q]], [[Q]]
; ASM-NEXT:  add [[Q]], [[Q]]
; ASM-NEXT:  sub {{r[0-9]+}}, [[Q]]
; ASM-NEXT:  ret
  %dividend = freeze i16 %x
  %q = udiv i16 %dividend, 5
  %product = mul i16 %q, -5
  %r = add i16 %dividend, %product
  %result = add nuw nsw i16 %r, %q
  ret i16 %result
}

define i16 @div5_sub(i16 %x) {
; IR-LABEL: define i16 @div5_sub(
; IR:       %q = udiv i16 %x, 5
; IR-NEXT:  [[SHIFT:%.*]] = shl i16 %q, 2
; IR-NEXT:  [[RESULT:%.*]] = sub i16 %x, [[SHIFT]]
; IR-NEXT:  ret i16 [[RESULT]]
  %q = udiv i16 %x, 5
  %product = mul i16 5, %q
  %r = sub i16 %x, %product
  %result = add i16 %q, %r
  ret i16 %result
}

define i16 @div10_add(i16 %x) {
; IR-LABEL: define i16 @div10_add(
; IR:       %q = udiv i16 %x, 10
; IR-NEXT:  %product = mul i16 %q, -10
; IR-NEXT:  %r = add i16 %product, %x
; IR-NEXT:  %result = add i16 %q, %r
; IR-NEXT:  ret i16 %result
  %q = udiv i16 %x, 10
  %product = mul i16 %q, -10
  %r = add i16 %product, %x
  %result = add i16 %q, %r
  ret i16 %result
}

define i16 @different_dividend(i16 %x, i16 %y) {
; IR-LABEL: define i16 @different_dividend(
; IR:       %q = udiv i16 %x, 3
; IR-NEXT:  %product = mul i16 %q, -3
; IR-NEXT:  %r = add i16 %product, %y
; IR-NEXT:  %result = add i16 %q, %r
; IR-NEXT:  ret i16 %result
  %q = udiv i16 %x, 3
  %product = mul i16 %q, -3
  %r = add i16 %product, %y
  %result = add i16 %q, %r
  ret i16 %result
}

define i16 @different_multiplier(i16 %x) {
; IR-LABEL: define i16 @different_multiplier(
; IR:       %q = udiv i16 %x, 3
; IR-NEXT:  %product = mul i16 %q, -5
; IR-NEXT:  %r = add i16 %product, %x
; IR-NEXT:  %result = add i16 %q, %r
; IR-NEXT:  ret i16 %result
  %q = udiv i16 %x, 3
  %product = mul i16 %q, -5
  %r = add i16 %product, %x
  %result = add i16 %q, %r
  ret i16 %result
}

define i16 @extra_quotient_use(i16 %x, ptr %out) {
; IR-LABEL: define i16 @extra_quotient_use(
; IR:       %q = udiv i16 %x, 3
; IR-NEXT:  store volatile i16 %q, ptr %out
; IR-NEXT:  %product = mul i16 %q, -3
; IR-NEXT:  %r = add i16 %product, %x
; IR-NEXT:  %result = add i16 %q, %r
; IR-NEXT:  ret i16 %result
  %q = udiv i16 %x, 3
  store volatile i16 %q, ptr %out, align 1
  %product = mul i16 %q, -3
  %r = add i16 %product, %x
  %result = add i16 %q, %r
  ret i16 %result
}

define i16 @extra_product_use(i16 %x, ptr %out) {
; IR-LABEL: define i16 @extra_product_use(
; IR:       %q = udiv i16 %x, 3
; IR-NEXT:  %product = mul i16 %q, -3
; IR-NEXT:  store volatile i16 %product, ptr %out
; IR-NEXT:  %r = add i16 %product, %x
; IR-NEXT:  %result = add i16 %q, %r
; IR-NEXT:  ret i16 %result
  %q = udiv i16 %x, 3
  %product = mul i16 %q, -3
  store volatile i16 %product, ptr %out, align 1
  %r = add i16 %product, %x
  %result = add i16 %q, %r
  ret i16 %result
}

define i16 @extra_remainder_use(i16 %x, ptr %out) {
; IR-LABEL: define i16 @extra_remainder_use(
; IR:       %q = udiv i16 %x, 3
; IR-NEXT:  %product = mul i16 %q, -3
; IR-NEXT:  %r = add i16 %product, %x
; IR-NEXT:  store volatile i16 %r, ptr %out
; IR-NEXT:  %result = add i16 %q, %r
; IR-NEXT:  ret i16 %result
  %q = udiv i16 %x, 3
  %product = mul i16 %q, -3
  %r = add i16 %product, %x
  store volatile i16 %r, ptr %out, align 1
  %result = add i16 %q, %r
  ret i16 %result
}
