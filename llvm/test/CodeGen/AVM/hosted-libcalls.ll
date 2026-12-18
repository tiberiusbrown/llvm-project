; RUN: llc -mtriple=avm -verify-machineinstrs < %s | FileCheck %s
; RUN: opt -mtriple=avm -passes=instcombine -S < %s | FileCheck %s --check-prefix=IR

; Hosted compilation turns <math.h> calls into intrinsics, which must lower to
; functions the runtime defines.

declare float @llvm.acos.f32(float)
declare float @llvm.asin.f32(float)
declare float @llvm.atan.f32(float)
declare float @llvm.sinh.f32(float)
declare float @llvm.cosh.f32(float)
declare float @llvm.tanh.f32(float)
declare float @llvm.exp2.f32(float)
declare float @llvm.exp10.f32(float)
declare float @llvm.rint.f32(float)
declare float @llvm.nearbyint.f32(float)
declare float @llvm.roundeven.f32(float)
declare float @llvm.ldexp.f32.i16(float, i16)
declare float @llvm.powi.f32.i16(float, i16)
declare i32 @llvm.lrint.i32.f32(float)
declare i64 @llvm.llrint.i64.f32(float)
declare i32 @llvm.lround.i32.f32(float)
declare i64 @llvm.llround.i64.f32(float)

; CHECK-LABEL: math:
; CHECK: acosf
; CHECK: asinf
; CHECK: atanf
; CHECK: sinhf
; CHECK: coshf
; CHECK: tanhf
; CHECK: exp2f
; CHECK: exp10f
; CHECK: rintf
; CHECK: nearbyintf
; CHECK: roundevenf
; CHECK: ldexpf
; CHECK: __powisf2
define void @math(ptr %p, i16 %n) addrspace(1) {
  %x0 = load volatile float, ptr %p
  %y0 = call addrspace(1) float @llvm.acos.f32(float %x0)
  store volatile float %y0, ptr %p
  %x1 = load volatile float, ptr %p
  %y1 = call addrspace(1) float @llvm.asin.f32(float %x1)
  store volatile float %y1, ptr %p
  %x2 = load volatile float, ptr %p
  %y2 = call addrspace(1) float @llvm.atan.f32(float %x2)
  store volatile float %y2, ptr %p
  %x3 = load volatile float, ptr %p
  %y3 = call addrspace(1) float @llvm.sinh.f32(float %x3)
  store volatile float %y3, ptr %p
  %x4 = load volatile float, ptr %p
  %y4 = call addrspace(1) float @llvm.cosh.f32(float %x4)
  store volatile float %y4, ptr %p
  %x5 = load volatile float, ptr %p
  %y5 = call addrspace(1) float @llvm.tanh.f32(float %x5)
  store volatile float %y5, ptr %p
  %x6 = load volatile float, ptr %p
  %y6 = call addrspace(1) float @llvm.exp2.f32(float %x6)
  store volatile float %y6, ptr %p
  %x7 = load volatile float, ptr %p
  %y7 = call addrspace(1) float @llvm.exp10.f32(float %x7)
  store volatile float %y7, ptr %p
  %x8 = load volatile float, ptr %p
  %y8 = call addrspace(1) float @llvm.rint.f32(float %x8)
  store volatile float %y8, ptr %p
  %x9 = load volatile float, ptr %p
  %y9 = call addrspace(1) float @llvm.nearbyint.f32(float %x9)
  store volatile float %y9, ptr %p
  %x10 = load volatile float, ptr %p
  %y10 = call addrspace(1) float @llvm.roundeven.f32(float %x10)
  store volatile float %y10, ptr %p
  %x11 = load volatile float, ptr %p
  %y11 = call addrspace(1) float @llvm.ldexp.f32.i16(float %x11, i16 %n)
  store volatile float %y11, ptr %p
  %x12 = load volatile float, ptr %p
  %y12 = call addrspace(1) float @llvm.powi.f32.i16(float %x12, i16 %n)
  store volatile float %y12, ptr %p
  ret void
}

; CHECK-LABEL: integer_results:
; CHECK: lrintf
; CHECK: llrintf
; CHECK: lroundf
; CHECK: llroundf
define void @integer_results(ptr %p, ptr %q, ptr %r) addrspace(1) {
  %x = load volatile float, ptr %p
  %a = call addrspace(1) i32 @llvm.lrint.i32.f32(float %x)
  store volatile i32 %a, ptr %q
  %b = call addrspace(1) i64 @llvm.llrint.i64.f32(float %x)
  store volatile i64 %b, ptr %r
  %c = call addrspace(1) i32 @llvm.lround.i32.f32(float %x)
  store volatile i32 %c, ptr %q
  %d = call addrspace(1) i64 @llvm.llround.i64.f32(float %x)
  store volatile i64 %d, ptr %r
  ret void
}

; The runtime has no stpcpy, so sprintf must not be rewritten into one.
@percent_s = private constant [3 x i8] c"%s\00"
declare i16 @sprintf(ptr, ptr, ...)

; IR-LABEL: @format_string(
; IR-NOT: @stpcpy
; IR: @strlen
; IR: @llvm.memcpy
define i16 @format_string(ptr %d, ptr %s) addrspace(1) {
  %n = call addrspace(1) i16 (ptr, ptr, ...) @sprintf(ptr %d, ptr @percent_s, ptr %s)
  ret i16 %n
}
