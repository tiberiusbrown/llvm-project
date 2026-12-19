; RUN: llc -mtriple=avm -O0 -verify-machineinstrs %s -o - | FileCheck %s
; RUN: llc -mtriple=avm -O2 -verify-machineinstrs %s -o - | FileCheck %s
; RUN: llc -mtriple=avm -O0 -verify-machineinstrs -stop-after=prolog-epilog %s -o - | FileCheck %s --check-prefix=MIR

define i16 @frame_two(i16 %x) uwtable {
; CHECK-LABEL: frame_two:
; CHECK:       enter 2
; CHECK-NEXT:  .cfi_def_cfa_offset 13
; CHECK-NEXT:  .cfi_offset {{[Rr]?3}}, -5
; CHECK-NEXT:  .cfi_offset {{[Rr]?2}}, -7
; CHECK-NEXT:  .cfi_offset {{[Rr]?1}}, -9
; CHECK-NEXT:  .cfi_offset {{[Rr]?0}}, -11
; CHECK:       leave 2
; CHECK-NOT:   ret
; MIR-LABEL:   name: frame_two
; MIR:         frame-setup ENTER 2
; MIR:         frame-destroy LEAVE 2, {{.*}}implicit killed $r4
  %slot = alloca i16, align 1
  call void asm sideeffect "nop", "~{r0},~{r1},~{r2},~{r3}"()
  store volatile i16 %x, ptr %slot, align 1
  %value = load volatile i16, ptr %slot, align 1
  ret i16 %value
}

define void @frame_zero() nounwind {
; CHECK-LABEL: frame_zero:
; CHECK:       enter 0
; CHECK:       leave 0
  call void asm sideeffect "nop", "~{r0},~{r1},~{r2},~{r3}"()
  ret void
}

define void @frame_split() nounwind {
; CHECK-LABEL: frame_split:
; CHECK:       enter 128
; CHECK-NOT:   adjsp
; CHECK:       leave 128
  %slot = alloca [128 x i8], align 1
  %last = getelementptr [128 x i8], ptr %slot, i16 0, i16 127
  call void asm sideeffect "nop", "~{r0},~{r1},~{r2},~{r3}"()
  store volatile i8 42, ptr %last, align 1
  ret void
}

define void @frame_partial() nounwind {
; CHECK-LABEL: frame_partial:
; CHECK-NOT:   enter
; CHECK:       push16 r1
; CHECK-NEXT:  push16 r0
; CHECK:       pop16 r0
; CHECK-NEXT:  pop16 r1
; CHECK-NEXT:  ret
  call void asm sideeffect "nop", "~{r0},~{r1}"()
  ret void
}

declare void @take(ptr)

define void @frame_dynamic(i16 %n) nounwind {
; CHECK-LABEL: frame_dynamic:
; CHECK-NOT:   enter
; CHECK:       push16 r3
; CHECK:       getsp r3
; CHECK:       setsp r3
; CHECK:       pop16 r0
; CHECK:       pop16 r3
; CHECK-NEXT:  ret
  %area = alloca i8, i16 %n, align 1
  call void asm sideeffect "nop", "~{r0},~{r1},~{r2}"()
  call void @take(ptr %area)
  ret void
}

declare i16 @target(i16)

define i16 @frame_tail(i16 %x) nounwind {
; CHECK-LABEL: frame_tail:
; CHECK:       enter 0
; CHECK:       pop16 r0
; CHECK:       pop16 r3
; CHECK-NEXT:  jmp target
  call void asm sideeffect "nop", "~{r0},~{r1},~{r2},~{r3}"()
  %value = musttail call i16 @target(i16 %x)
  ret i16 %value
}
