; RUN: split-file %s %t
; RUN: llvm-as %t/crt.ll -o %t/crt.o
; RUN: llvm-as %t/app.ll -o %t/app.o
; RUN: sed 's/define /define preserve_nonecc /' %t/app.ll | llvm-as -o %t/preserve.o
; RUN: llvm-mc -triple=avm -filetype=obj %t/opaque.s -o %t/opaque.o
; RUN: ld.lld --lto-O0 --save-temps -e _start %t/crt.o %t/app.o %t/opaque.o -o %t/c
; RUN: llvm-dis %t/c.0.0.preopt.bc -o - | FileCheck %s --check-prefix=MERGED
; RUN: llvm-dis %t/c.0.4.opt.bc -o - | FileCheck %s --check-prefix=C
; RUN: ld.lld --lto-O0 --save-temps -e _start %t/crt.o %t/preserve.o %t/opaque.o -o %t/p
; RUN: llvm-dis %t/p.0.4.opt.bc -o - | FileCheck %s --check-prefix=PRESERVE
; RUN: ld.lld --lto-O2 --save-temps -mllvm -lto-embed-bitcode=post-merge-pre-opt -e _start %t/crt.o %t/app.o %t/opaque.o -o %t/inlined
; RUN: llvm-objcopy --dump-section=.llvmbc=%t/before.bc %t/inlined.lto.o
; RUN: llvm-dis %t/before.bc -o - | FileCheck %s --check-prefixes=C,BEFORE
; RUN: llvm-dis %t/inlined.0.4.opt.bc -o - | FileCheck %s --check-prefix=INLINED
; RUN: llvm-mc -triple=avm -filetype=obj %t/native.s -o %t/native.o
; RUN: ld.lld --lto-O0 --save-temps -e _start %t/crt.o %t/native.o %t/opaque.o -o %t/mixed
; RUN: llvm-dis %t/mixed.0.4.opt.bc -o - | FileCheck %s --check-prefix=MERGED
; RUN: sed 's/, !avm.termination.phase !0//' %t/crt.ll | llvm-as -o %t/custom.o
; RUN: ld.lld --lto-O0 --save-temps -e _start %t/custom.o %t/app.o %t/opaque.o -o %t/custom
; RUN: llvm-dis %t/custom.0.4.opt.bc -o - | FileCheck %s --check-prefix=MERGED
; RUN: sed 's/ section ".text._start"//' %t/crt.ll | llvm-as -o %t/wrong-section.o
; RUN: ld.lld --lto-O0 --save-temps -e _start %t/wrong-section.o %t/app.o %t/opaque.o -o %t/wrong-section
; RUN: llvm-dis %t/wrong-section.0.4.opt.bc -o - | FileCheck %s --check-prefix=MERGED
; RUN: sed 's/define void @setup/define fastcc void @setup/' %t/app.ll | llvm-as -o %t/wrong-cc.o
; RUN: not ld.lld -e _start %t/crt.o %t/wrong-cc.o %t/opaque.o -o %t/bad 2>&1 | FileCheck %s --check-prefix=BAD-CC
; RUN: sed 's/void @setup()/void @setup(i16 %arg)/' %t/app.ll | llvm-as -o %t/wrong-type.o
; RUN: not ld.lld -e _start %t/crt.o %t/wrong-type.o %t/opaque.o -o %t/bad 2>&1 | FileCheck %s --check-prefix=BAD-TYPE
; The CRT calls main without arguments. A main with parameters, which it sets
; itself, receives placeholders so that it can still be inlined.
; RUN: sed 's/@main() addrspace(1) {/@main(i16 %argc, ptr %argv) addrspace(1) {/' %t/app.ll | llvm-as -o %t/with-args.o
; RUN: ld.lld --lto-O0 --save-temps -e _start %t/crt.o %t/with-args.o %t/opaque.o -o %t/with-args
; RUN: llvm-dis %t/with-args.0.4.opt.bc -o - | FileCheck %s --check-prefix=ARGS
; RUN: ld.lld --lto-O2 --save-temps -e _start %t/crt.o %t/with-args.o %t/opaque.o -o %t/with-args-inlined
; RUN: llvm-dis %t/with-args-inlined.0.4.opt.bc -o - | FileCheck %s --check-prefix=ARGS-INLINED
; ARGS-LABEL: define {{.*}} @_start(
; ARGS: call addrspace(1) i16 @main(i16 0, ptr null)
; ARGS-INLINED-LABEL: define {{.*}} @_start(
; ARGS-INLINED: @escape(ptr addrspace(1) {{[^@]*}}@main)
; ARGS-INLINED-NEXT: store volatile i8 42, ptr @sink

; RUN: llvm-as %t/noreturn.ll -o %t/noreturn.o
; RUN: ld.lld --lto-O2 --save-temps -e _start %t/noreturn.o %t/opaque.o -o %t/noreturn
; RUN: llvm-dis %t/noreturn.0.4.opt.bc -o - | FileCheck %s --check-prefix=NORETURN
; RUN: sed 's/, !avm.termination.phase !0//' %t/noreturn.ll | llvm-as -o %t/noreturn-custom.o
; RUN: ld.lld --lto-O2 --save-temps -e _start %t/noreturn-custom.o %t/opaque.o -o %t/noreturn-custom
; RUN: llvm-dis %t/noreturn-custom.0.4.opt.bc -o - | FileCheck %s --check-prefix=NORETURN-RETAINED
; RUN: sed 's/@loop() addrspace(1) noreturn/@loop() addrspace(1) noinline noreturn/' %t/noreturn.ll | llvm-as -o %t/noreturn-noinline.o
; RUN: ld.lld --lto-O2 --save-temps -e _start %t/noreturn-noinline.o %t/opaque.o -o %t/noreturn-noinline
; RUN: llvm-dis %t/noreturn-noinline.0.4.opt.bc -o - | FileCheck %s --check-prefix=NORETURN-RETAINED

; The ordinary preopt save hook runs before the backend repairs the calls.
; MERGED-LABEL: define {{.*}} @_start(
; MERGED: call preserve_nonecc addrspace(1) i16 @main()
; MERGED: call preserve_nonecc addrspace(1) void @setup()
; MERGED: call preserve_nonecc addrspace(1) i16 @avm_test_main()
; MERGED: call addrspace(1) void @loop()

; C-LABEL: define {{.*}} @_start(
; C: call addrspace(1) i16 @main()
; C: call addrspace(1) void @setup()
; C: call addrspace(1) i16 @avm_test_main()
; C: call addrspace(1) void @loop()
; BEFORE-LABEL: define {{.*}} @outside(
; BEFORE: call preserve_nonecc addrspace(1) void @loop()
; BEFORE: define internal void @loop()

; PRESERVE-LABEL: define {{.*}} @_start(
; PRESERVE: call preserve_nonecc addrspace(1) i16 @main()
; PRESERVE: call preserve_nonecc addrspace(1) void @setup()
; PRESERVE: call preserve_nonecc addrspace(1) i16 @avm_test_main()
; PRESERVE: call preserve_nonecc addrspace(1) void @loop()
; PRESERVE: define internal preserve_nonecc void @loop()

; main is callable through the address passed to native code, and its body is
; also inlined into _start. Calls to the noinline entries remain.
; INLINED-LABEL: define {{.*}} @_start(
; INLINED: @escape(ptr addrspace(1) {{[^@]*}}@main)
; INLINED-NEXT: store volatile i8 42, ptr @sink
; INLINED: call addrspace(1) void @setup()
; INLINED: call addrspace(1) void @avm_test_main()
; INLINED: call addrspace(1) void @loop()
; INLINED: define internal {{.*}} @main()
; BAD-CC: error: {{.*}}AVM CRT entry point 'setup' uses unsupported calling convention
; BAD-TYPE: error: {{.*}}AVM CRT entry point 'setup' has an incompatible function signature

; A sole nonreturning call in the raw CRT gets the ordinary cost calculation,
; even when the call's continuation is unreachable.
; NORETURN-LABEL: define {{.*}} @_start(
; NORETURN-NOT: call {{.*}} @loop()
; NORETURN: call addrspace(1) void @escape(ptr addrspace(1) null)
; NORETURN-NEXT: call addrspace(1) void @escape(ptr addrspace(1) null)
; NORETURN-NOT: define {{.*}} @loop(
; NORETURN-RETAINED-LABEL: define {{.*}} @_start(
; NORETURN-RETAINED: call addrspace(1) void @loop()
; NORETURN-RETAINED-NEXT: unreachable

;--- crt.ll
target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"
target triple = "avm-unknown-arduboyfx"

declare preserve_nonecc i16 @main() addrspace(1)
declare preserve_nonecc void @setup() addrspace(1)
declare void @loop() addrspace(1)
declare preserve_nonecc i16 @avm_test_main() addrspace(1)
declare void @escape(ptr addrspace(1)) addrspace(1)

define void @_start() addrspace(1) noreturn section ".text._start" {
  %phase = alloca i16, align 1, !avm.termination.phase !0
  store volatile i16 0, ptr %phase, align 1
  call addrspace(1) void @escape(ptr addrspace(1) @main)
  call preserve_nonecc addrspace(1) i16 @main()
  call preserve_nonecc addrspace(1) void @setup()
  call preserve_nonecc addrspace(1) i16 @avm_test_main()
  br label %repeat
repeat:
  call addrspace(1) void @loop()
  br label %repeat
}

define void @outside() addrspace(1) {
  call preserve_nonecc addrspace(1) void @loop()
  ret void
}
!0 = !{}

;--- app.ll
target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"
target triple = "avm-unknown-arduboyfx"

@sink = global i8 0, align 1
define i16 @main() addrspace(1) {
  store volatile i8 42, ptr @sink
  ret i16 0
}
define void @setup() addrspace(1) noinline {
  store volatile i8 1, ptr @sink
  ret void
}
define void @loop() addrspace(1) noinline {
  store volatile i8 2, ptr @sink
  ret void
}
define i16 @avm_test_main() addrspace(1) noinline {
  store volatile i8 3, ptr @sink
  ret i16 0
}

;--- opaque.s
.text
.globl escape
escape:
  ret

;--- native.s
.text
.globl main
.globl setup
.globl loop
.globl avm_test_main
main:
setup:
loop:
avm_test_main:
  ret

;--- noreturn.ll
target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"
target triple = "avm-unknown-arduboyfx"

declare void @escape(ptr addrspace(1)) addrspace(1)

define void @_start() addrspace(1) noreturn section ".text._start" {
  %phase = alloca i16, align 1, !avm.termination.phase !0
  store volatile i16 0, ptr %phase, align 1
  call addrspace(1) void @loop()
  unreachable
}

define internal void @loop() addrspace(1) noreturn {
  call addrspace(1) void @escape(ptr addrspace(1) null)
  call addrspace(1) void @escape(ptr addrspace(1) null)
  br label %repeat
repeat:
  br label %repeat
}
!0 = !{}
