; RUN: llc -mtriple=avm-unknown-arduboyfx -mcpu=avm1 \
; RUN:   -mtune=avm-interpreter-32u4-v1 -O2 -verify-machineinstrs < %s \
; RUN:   | FileCheck %s

; A function that can neither return nor unwind has no caller to restore
; registers for, so it saves none of r0-r3, even when it keeps four values
; alive across calls. Its caller's registers cannot be observed after the call.

declare void @sink(i16)
declare ptr @opaque(ptr)

; CHECK-LABEL: never_returns:
; CHECK-NOT:     {{push16|enter}}
; CHECK:         call sink
define void @never_returns(i16 %a, i16 %b, i16 %c, i16 %d) noreturn nounwind {
entry:
  br label %loop
loop:
  call void @sink(i16 %a)
  call void @sink(i16 %b)
  call void @sink(i16 %c)
  call void @sink(i16 %d)
  br label %loop
}

; Unwind tables describe where registers are saved. They do not make a
; function that cannot unwind restore them. The runtime builds its entry points
; this way.
; CHECK-LABEL: never_returns_with_unwind_tables:
; CHECK-NOT:     {{push16|enter}}
; CHECK:         call sink
define void @never_returns_with_unwind_tables(i16 %a, i16 %b, i16 %c, i16 %d) noreturn nounwind uwtable {
entry:
  br label %loop
loop:
  call void @sink(i16 %a)
  call void @sink(i16 %b)
  call void @sink(i16 %c)
  call void @sink(i16 %d)
  br label %loop
}

; The frame pointer is saved so that it can be restored on return. Without a
; return there is nothing to restore.
; CHECK-LABEL: never_returns_with_frame_pointer:
; CHECK-NOT:     {{push16|enter}}
; CHECK:         call opaque
define void @never_returns_with_frame_pointer(i16 %n) noreturn nounwind {
entry:
  br label %loop
loop:
  %buffer = alloca i8, i16 %n, align 1
  %p = call ptr @opaque(ptr %buffer)
  call void @sink(i16 %n)
  br label %loop
}

; The same body in a function that returns must preserve r0-r3 as usual.
; CHECK-LABEL: returns:
; CHECK:         enter 0
; CHECK:         call sink
define void @returns(i16 %a, i16 %b, i16 %c, i16 %d, i1 %again) nounwind {
entry:
  br i1 %again, label %loop, label %exit
loop:
  call void @sink(i16 %a)
  call void @sink(i16 %b)
  call void @sink(i16 %c)
  call void @sink(i16 %d)
  br label %exit
exit:
  call void @sink(i16 %a)
  call void @sink(i16 %b)
  call void @sink(i16 %c)
  call void @sink(i16 %d)
  ret void
}

; A function that cannot return normally can still unwind to a handler in its
; caller, which expects r0-r3 as they were before the call.
; CHECK-LABEL: never_returns_but_may_throw:
; CHECK:         enter 0
; CHECK:         call sink
define void @never_returns_but_may_throw(i16 %a, i16 %b, i16 %c, i16 %d) noreturn {
entry:
  br label %loop
loop:
  call void @sink(i16 %a)
  call void @sink(i16 %b)
  call void @sink(i16 %c)
  call void @sink(i16 %d)
  br label %loop
}
