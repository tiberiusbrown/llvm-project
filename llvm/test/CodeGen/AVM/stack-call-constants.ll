; RUN: split-file %s %t

; Constant data answers every call in the first module, so the pass does not
; trace the program's pointers: the loop over writable memory, which the
; whole-program analysis would need more than eight passes to follow, does not
; matter.
; RUN: llc -mtriple=avm -O0 -verify-machineinstrs \
; RUN:   -avm-stack-analysis-iterations=8 %t/constant.ll -o - \
; RUN:   | FileCheck %s --check-prefix=CONSTANT
; RUN: llc -mtriple=avm -O2 -verify-machineinstrs \
; RUN:   -avm-stack-analysis-iterations=8 %t/constant.ll -o - \
; RUN:   | FileCheck %s --check-prefix=CONSTANT

; One call through writable memory makes the whole-program analysis run, and it
; answers every call. Eight passes are then too few, even for the table.
; RUN: llc -mtriple=avm -O0 -verify-machineinstrs %t/writable.ll -o - \
; RUN:   | FileCheck %s --check-prefix=TRACED
; RUN: llc -mtriple=avm -O0 -avm-stack-analysis-iterations=8 \
; RUN:   %t/writable.ll -o - | FileCheck %s --check-prefix=LIMITED

; A call that can only register a destructor also needs the analysis, to find
; what it registers.
; RUN: llc -mtriple=avm -O0 -avm-stack-analysis-iterations=8 \
; RUN:   %t/register.ll -o - | FileCheck %s --check-prefix=REGISTER

;--- constant.ll
target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"

@buffer = internal global [64 x i8] zeroinitializer
@first = internal addrspace(1) constant [2 x ptr addrspace(1)] [ptr addrspace(1) @a, ptr addrspace(1) @b]
@second = internal addrspace(1) constant [2 x ptr addrspace(1)] [ptr addrspace(1) @c, ptr addrspace(1) @d]
@record = internal addrspace(1) constant { i8, ptr addrspace(1), ptr addrspace(1) } { i8 1, ptr addrspace(1) @a, ptr addrspace(1) @b }

define void @clear() addrspace(1) {
start:
  br label %loop
loop:
  %p = phi ptr [ @buffer, %start ], [ %next, %loop ]
  store volatile i8 0, ptr %p
  %next = getelementptr i8, ptr %p, i16 1
  %done = icmp eq ptr %next, getelementptr (i8, ptr @buffer, i16 64)
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; CONSTANT-LABEL: indexed:
; CONSTANT: .section .avm.stackcalls
; CONSTANT: .3byte a
; CONSTANT: .3byte b
; CONSTANT-NOT: .3byte {{[cd]$}}
define void @indexed(i16 %i) addrspace(1) {
  %entry = getelementptr [2 x ptr addrspace(1)], ptr addrspace(1) @first, i16 0, i16 %i
  %f = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  tail call addrspace(1) void %f()
  ret void
}

; A field at a constant offset is that field alone.
; CONSTANT-LABEL: field:
; CONSTANT: .section .avm.stackcalls
; CONSTANT-NOT: .3byte a
; CONSTANT: .3byte b
define void @field() addrspace(1) {
  %entry = getelementptr { i8, ptr addrspace(1), ptr addrspace(1) }, ptr addrspace(1) @record, i16 0, i32 2
  %f = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  tail call addrspace(1) void %f()
  ret void
}

; Either of two constant tables.
; CONSTANT-LABEL: chosen:
; CONSTANT: .section .avm.stackcalls
; CONSTANT: .3byte a
; CONSTANT: .3byte b
; CONSTANT: .3byte c
; CONSTANT: .3byte d
define void @chosen(i1 %which, i16 %i) addrspace(1) {
  %table = select i1 %which, ptr addrspace(1) @first, ptr addrspace(1) @second
  %entry = getelementptr [2 x ptr addrspace(1)], ptr addrspace(1) %table, i16 0, i16 %i
  %f = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  tail call addrspace(1) void %f()
  ret void
}

declare void @a() addrspace(1)
declare void @b() addrspace(1)
declare void @c() addrspace(1)
declare void @d() addrspace(1)

;--- writable.ll
target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"

@buffer = internal global [64 x i8] zeroinitializer
@state = internal global { i8, ptr addrspace(1) } zeroinitializer
@first = internal addrspace(1) constant [2 x ptr addrspace(1)] [ptr addrspace(1) @a, ptr addrspace(1) @b]

define void @clear() addrspace(1) {
start:
  br label %loop
loop:
  %p = phi ptr [ @buffer, %start ], [ %next, %loop ]
  store volatile i8 0, ptr %p
  %next = getelementptr i8, ptr %p, i16 1
  %done = icmp eq ptr %next, getelementptr (i8, ptr @buffer, i16 64)
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; TRACED-LABEL: indexed:
; TRACED: .section .avm.stackcalls
; TRACED: .3byte a
; TRACED: .3byte b
; LIMITED-LABEL: indexed:
; LIMITED: .section .avm.stackcalls
; LIMITED: .short 3
define void @indexed(i16 %i) addrspace(1) {
  %entry = getelementptr [2 x ptr addrspace(1)], ptr addrspace(1) @first, i16 0, i16 %i
  %f = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  tail call addrspace(1) void %f()
  ret void
}

define void @set() addrspace(1) {
  %field = getelementptr { i8, ptr addrspace(1) }, ptr @state, i16 0, i32 1
  store ptr addrspace(1) @c, ptr %field, align 1
  ret void
}

; TRACED-LABEL: stored:
; TRACED: .section .avm.stackcalls
; TRACED: .3byte c
; LIMITED-LABEL: stored:
; LIMITED: .section .avm.stackcalls
; LIMITED: .short 3
define void @stored() addrspace(1) {
  %field = getelementptr { i8, ptr addrspace(1) }, ptr @state, i16 0, i32 1
  %f = load ptr addrspace(1), ptr %field, align 1
  tail call addrspace(1) void %f()
  ret void
}

declare void @a() addrspace(1)
declare void @b() addrspace(1)
declare void @c() addrspace(1)

;--- register.ll
target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"

@buffer = internal global [64 x i8] zeroinitializer
@registry = internal addrspace(1) constant [1 x ptr addrspace(1)] [ptr addrspace(1) @atexit]

define void @clear() addrspace(1) {
start:
  br label %loop
loop:
  %p = phi ptr [ @buffer, %start ], [ %next, %loop ]
  store volatile i8 0, ptr %p
  %next = getelementptr i8, ptr %p, i16 1
  %done = icmp eq ptr %next, getelementptr (i8, ptr @buffer, i16 64)
  br i1 %done, label %exit, label %loop
exit:
  ret void
}

; REGISTER-LABEL: through_table:
; REGISTER: .section .avm.stackcalls
; REGISTER: .short 3
define void @through_table(i16 %i, ptr addrspace(1) %handler) addrspace(1) {
  %entry = getelementptr [1 x ptr addrspace(1)], ptr addrspace(1) @registry, i16 0, i16 %i
  %f = load ptr addrspace(1), ptr addrspace(1) %entry, align 1
  call addrspace(1) void %f(ptr addrspace(1) %handler)
  ret void
}

declare void @atexit(ptr addrspace(1)) addrspace(1)
