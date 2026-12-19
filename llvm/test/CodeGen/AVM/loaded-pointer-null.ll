; RUN: llc -mtriple=avm-unknown-arduboyfx -mcpu=avm1 \
; RUN:   -mtune=avm-interpreter-32u4-v1 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s

target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"

@table = internal addrspace(1) constant [2 x ptr addrspace(1)]
    [ptr addrspace(1) null, ptr addrspace(1) @handler], align 1

declare void @handler() addrspace(1)

define void @dispatch_if_loaded(i16 %index) addrspace(1) {
; CHECK-LABEL: dispatch_if_loaded:
; CHECK:       ldp24 q[[#TARGET:]],
; CHECK-NOT:   cmp32
; CHECK:       mov r[[#SCRATCH:]], r[[#mul(TARGET, 2)]]
; CHECK-NEXT:  or r[[#SCRATCH]], r[[#mul(TARGET, 2) + 1]]
; CHECK-NEXT:  tst16 r[[#SCRATCH]]
; CHECK-NEXT:  breq
; CHECK:       callp q[[#TARGET]]
  %entry = getelementptr inbounds [2 x ptr addrspace(1)], ptr addrspace(1) @table, i16 0, i16 %index
  %callee = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  %present = icmp ne ptr addrspace(1) %callee, null
  br i1 %present, label %call, label %done
call:
  notail call addrspace(1) void %callee()
  br label %done
done:
  ret void
}

define i1 @loaded_ptr_eq_null(ptr addrspace(1) %address) addrspace(1) {
; CHECK-LABEL: loaded_ptr_eq_null:
; CHECK:       ldp24
; CHECK-NOT:   cmp32
; CHECK:       or [[TEST:r[0-7]]],
; CHECK-NEXT:  tst16 [[TEST]]
; CHECK-NEXT:  cset.eq
  %pointer = load ptr addrspace(1), ptr addrspace(1) %address, align 1
  %null = icmp eq ptr addrspace(1) %pointer, null
  ret i1 %null
}

define i1 @loaded_ptr_eq_nonzero(ptr addrspace(1) %address) addrspace(1) {
; CHECK-LABEL: loaded_ptr_eq_nonzero:
; CHECK:       ldp24
; CHECK:       cmp32
  %pointer = load ptr addrspace(1), ptr addrspace(1) %address, align 1
  %equal = icmp eq ptr addrspace(1) %pointer, inttoptr (i24 65536 to ptr addrspace(1))
  ret i1 %equal
}

define i1 @loaded_ptr_ordered(ptr addrspace(1) %address) addrspace(1) {
; CHECK-LABEL: loaded_ptr_ordered:
; CHECK:       ldp24
; CHECK:       cmp32
  %pointer = load ptr addrspace(1), ptr addrspace(1) %address, align 1
  %positive = icmp sgt ptr addrspace(1) %pointer, null
  ret i1 %positive
}

define i1 @loaded_i32_eq_zero(ptr addrspace(1) %address) addrspace(1) {
; CHECK-LABEL: loaded_i32_eq_zero:
; CHECK:       ldp32
; CHECK:       cmp32
  %word = load i32, ptr addrspace(1) %address, align 1
  %zero = icmp eq i32 %word, 0
  ret i1 %zero
}

define i1 @phi_ptr_eq_null(ptr addrspace(1) %address, ptr addrspace(1) %fallback, i1 %load) addrspace(1) {
; CHECK-LABEL: phi_ptr_eq_null:
; CHECK:       cmp32
entry:
  br i1 %load, label %read, label %join
read:
  %pointer = load volatile ptr addrspace(1), ptr addrspace(1) %address, align 1
  br label %join
join:
  %result = phi ptr addrspace(1) [ %pointer, %read ], [ %fallback, %entry ]
  %null = icmp eq ptr addrspace(1) %result, null
  ret i1 %null
}
