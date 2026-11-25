; RUN: opt -passes=gvn -S %s | FileCheck %s

target triple = "avm-unknown-arduboyfx"

@offx = global i16 3, align 1
@__avm_framebuffer = external global [1024 x i8], align 1
@sprite = external addrspace(1) global [8 x i8], align 1

declare void @llvm.avm.draw.sprite.overwrite(
    i16, i16, ptr addrspace(1), i16, ptr)
declare void @llvm.avm.draw.tilemap(
    i16, i16, ptr, i16, i16, i16, ptr, ptr)

@map = global [16 x i8] zeroinitializer, align 1
@__avm_current_sprite = external global [5 x i8], align 1

define i16 @reuse_unrelated_global() {
; CHECK-LABEL: define i16 @reuse_unrelated_global(
; CHECK:         [[OFFX:%.*]] = load i16, ptr @offx
; CHECK-NEXT:    call{{.*}} void @llvm.avm.draw.sprite.overwrite
; CHECK-NOT:     load i16, ptr @offx
; CHECK:         [[SUM:%.*]] = add i16 [[OFFX]], [[OFFX]]
; CHECK:         ret i16 [[SUM]]
  %before = load i16, ptr @offx, align 1
  call void @llvm.avm.draw.sprite.overwrite(
      i16 1, i16 2, ptr addrspace(1) @sprite, i16 0,
      ptr @__avm_framebuffer)
  %after = load i16, ptr @offx, align 1
  %sum = add i16 %before, %after
  ret i16 %sum
}

define i8 @framebuffer_ordering() {
; CHECK-LABEL: define i8 @framebuffer_ordering(
; CHECK:         store i8 7, ptr @__avm_framebuffer
; CHECK-NEXT:    call{{.*}} void @llvm.avm.draw.sprite.overwrite
; CHECK-NEXT:    [[PIXEL:%.*]] = load i8, ptr @__avm_framebuffer
; CHECK:         ret i8 [[PIXEL]]
  store i8 7, ptr @__avm_framebuffer, align 1
  call void @llvm.avm.draw.sprite.overwrite(
      i16 1, i16 2, ptr addrspace(1) @sprite, i16 0,
      ptr @__avm_framebuffer)
  %pixel = load i8, ptr @__avm_framebuffer, align 1
  ret i8 %pixel
}

; The tile map call reads the map but cannot write it, so a map load is reused.
define i8 @tilemap_reads_map() {
; CHECK-LABEL: define i8 @tilemap_reads_map(
; CHECK:         [[BEFORE:%.*]] = load i8, ptr @map
; CHECK-NEXT:    call{{.*}} void @llvm.avm.draw.tilemap
; CHECK-NOT:     load i8, ptr @map
; CHECK:         [[SUM:%.*]] = add i8 [[BEFORE]], [[BEFORE]]
; CHECK:         ret i8 [[SUM]]
  %before = load i8, ptr @map, align 1
  call void @llvm.avm.draw.tilemap(
      i16 0, i16 0, ptr @map, i16 260, i16 4, i16 0,
      ptr @__avm_current_sprite, ptr @__avm_framebuffer)
  %after = load i8, ptr @map, align 1
  %sum = add i8 %before, %after
  ret i8 %sum
}

; A map store before the call stays visible to it, and the framebuffer it writes
; is reloaded.
define i8 @tilemap_ordering() {
; CHECK-LABEL: define i8 @tilemap_ordering(
; CHECK:         store i8 3, ptr @map
; CHECK-NEXT:    store i8 7, ptr @__avm_framebuffer
; CHECK-NEXT:    call{{.*}} void @llvm.avm.draw.tilemap
; CHECK-NEXT:    [[PIXEL:%.*]] = load i8, ptr @__avm_framebuffer
; CHECK:         ret i8 [[PIXEL]]
  store i8 3, ptr @map, align 1
  store i8 7, ptr @__avm_framebuffer, align 1
  call void @llvm.avm.draw.tilemap(
      i16 0, i16 0, ptr @map, i16 260, i16 4, i16 0,
      ptr @__avm_current_sprite, ptr @__avm_framebuffer)
  %pixel = load i8, ptr @__avm_framebuffer, align 1
  ret i8 %pixel
}
