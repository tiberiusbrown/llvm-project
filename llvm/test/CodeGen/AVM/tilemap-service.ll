; RUN: llc -mtriple=avm-unknown-arduboyfx -O0 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s
; RUN: llc -mtriple=avm-unknown-arduboyfx -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s --check-prefixes=CHECK,O2
; RUN: llc -mtriple=avm-unknown-arduboyfx -O2 -verify-machineinstrs \
; RUN:   -filetype=obj < %s -o %t.o
; RUN: llc -mtriple=avm-unknown-arduboyfx -O2 \
; RUN:   -stop-after=avm-system-service-regions < %s -o - \
; RUN:   | FileCheck %s --check-prefix=MIR

@__avm_current_sprite = external global [5 x i8], align 1
@__avm_framebuffer = external global [1024 x i8], align 1
@map = external global [64 x i8], align 1

declare void @llvm.avm.draw.tilemap(i16, i16, ptr, i16, i16, i16, ptr, ptr)

; x, y, map, rows << 8 | cols, stride and flags take r4, r5, r6, r7, r2 and r0.
define void @constant_arguments() {
; CHECK-LABEL: constant_arguments:
; O2-DAG:    ldi8 r4, 1{{$}}
; O2-DAG:    ldi8 r5, 2{{$}}
; O2-DAG:    ldi16 r6, map{{$}}
; O2-DAG:    ldi16 r7, 1289{{$}}
; O2-DAG:    ldi8 r2, 11{{$}}
; O2-DAG:    ldi16 r0, 512{{$}}
; CHECK:     sys draw_tilemap
  call void @llvm.avm.draw.tilemap(
      i16 1, i16 2, ptr @map, i16 1289, i16 11, i16 512,
      ptr @__avm_current_sprite, ptr @__avm_framebuffer)
  ret void
}

; Every input stays live across the call, which preserves all registers.
define i16 @preserved_inputs(i16 %x, i16 %y, ptr %m, i16 %dims, i16 %stride,
                             i16 %flags) {
; CHECK-LABEL: preserved_inputs:
; CHECK:     sys draw_tilemap
; CHECK:     sys draw_tilemap
  call void @llvm.avm.draw.tilemap(
      i16 %x, i16 %y, ptr %m, i16 %dims, i16 %stride, i16 %flags,
      ptr @__avm_current_sprite, ptr @__avm_framebuffer)
  call void @llvm.avm.draw.tilemap(
      i16 %stride, i16 %flags, ptr %m, i16 %x, i16 %y, i16 %dims,
      ptr @__avm_current_sprite, ptr @__avm_framebuffer)
  %a = ptrtoint ptr %m to i16
  %b = xor i16 %x, %y
  %c = add i16 %b, %dims
  %d = xor i16 %c, %stride
  %e = add i16 %d, %flags
  %f = xor i16 %e, %a
  ret i16 %f
}

; More live values than the fixed inputs leave free.
define i16 @register_pressure(ptr %p0, ptr %p1, ptr %p2, ptr %p3, ptr %p4,
                              ptr %p5) {
; CHECK-LABEL: register_pressure:
; CHECK-COUNT-3: sys draw_tilemap
  %v0 = load volatile i16, ptr %p0
  %v1 = load volatile i16, ptr %p1
  %v2 = load volatile i16, ptr %p2
  %v3 = load volatile i16, ptr %p3
  %v4 = load volatile i16, ptr %p4
  %v5 = load volatile i16, ptr %p5
  call void @llvm.avm.draw.tilemap(
      i16 %v0, i16 %v1, ptr %p0, i16 %v2, i16 %v3, i16 %v4,
      ptr @__avm_current_sprite, ptr @__avm_framebuffer)
  call void @llvm.avm.draw.tilemap(
      i16 %v5, i16 %v4, ptr %p1, i16 %v3, i16 %v2, i16 %v1,
      ptr @__avm_current_sprite, ptr @__avm_framebuffer)
  call void @llvm.avm.draw.tilemap(
      i16 %v1, i16 %v0, ptr %p2, i16 %v5, i16 %v0, i16 %v2,
      ptr @__avm_current_sprite, ptr @__avm_framebuffer)
  %a = add i16 %v0, %v1
  %b = add i16 %v2, %v3
  %c = add i16 %v4, %v5
  %d = xor i16 %a, %b
  %e = xor i16 %d, %c
  ret i16 %e
}

; MIR-LABEL: name: constant_arguments
; MIR:       SYS_DRAW_TILEMAP_PSEUDO {{.*}} :: (load unknown-size from @map, align 1), (load (s40) from @__avm_current_sprite, align 1), (load (s8192) from @__avm_framebuffer, align 1), (store (s8192) into @__avm_framebuffer, align 1), (load unknown-size, align 1, addrspace 1)
