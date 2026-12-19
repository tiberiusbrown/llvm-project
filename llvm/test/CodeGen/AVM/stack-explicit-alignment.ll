; RUN: llc -mtriple=avm -O2 -verify-machineinstrs -print-after=avm-stack-object-alignment -o /dev/null %s 2>&1 | FileCheck %s
; The frame is byte aligned. Reserve padding for each object and align the
; actual address independently of the stack pointer.
declare void @observe(ptr, ptr)
declare void @llvm.lifetime.start.p0(ptr captures(none))
declare void @llvm.lifetime.end.p0(ptr captures(none))

; CHECK-LABEL: @aligned(
; CHECK: [[STORAGE:%.*]] = alloca i8, i16 31, align 1
; CHECK: and i16 {{.*}}, -16
; CHECK: alloca i8, i16 {{.*}}, align 1
; CHECK: and i16 {{.*}}, -8
; CHECK: @llvm.lifetime.start.p0(ptr {{(nonnull )?}}[[STORAGE]])
; CHECK: call addrspace(1) void @observe(
; CHECK: @llvm.lifetime.end.p0(ptr {{(nonnull )?}}[[STORAGE]])
define void @aligned(i16 %n) {
  %fixed = alloca [16 x i8], align 16
  %vla = alloca i16, i16 %n, align 8
  call void @llvm.lifetime.start.p0(ptr %fixed)
  call void @observe(ptr %fixed, ptr %vla)
  call void @llvm.lifetime.end.p0(ptr %fixed)
  ret void
}
