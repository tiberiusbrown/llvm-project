; RUN: llc -mtriple=avm -O2 -verify-machineinstrs %s -o - | FileCheck %s

; A tile loaded after an indirect call supplies a scalar argument to a later
; call. The adopted upper pair ties the scalar to an even register. Both
; upper even registers are occupied by earlier arguments when r7 is set up,
; so the spill must reload the needed word directly into r7.

target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"
target triple = "avm-unknown-arduboyfx"

@marker_callback = external addrspace(1) constant ptr addrspace(1)

declare range(i24 395010, 2103299) i24 @closest_house_exit(i24) addrspace(1)
declare void @consume_word(i32) addrspace(1)
declare i24 @project_arrow(i16, i16, i16, i16, i8 zeroext) addrspace(1) nounwind memory(none)

define i1 @draw_quest_arrow() addrspace(1) noinline nounwind {
; CHECK-LABEL: draw_quest_arrow:
; CHECK: callp
; CHECK: call closest_house_exit
; CHECK: ldsp16 r7, {{.*}} 2-byte Folded Reload
; CHECK-NEXT: call project_arrow
; CHECK: ret
entry:
  %objective = alloca [3 x i8], align 1
  %lookup = load ptr addrspace(1), ptr addrspace(1) @marker_callback, align 1
  %found = call addrspace(1) i1 %lookup(i8 zeroext 0, ptr nonnull align 1 dereferenceable(3) %objective)
  %tile = load i24, ptr %objective, align 1
  %exit = call addrspace(1) i24 @closest_house_exit(i24 %tile)
  %y_bits = lshr i24 %tile, 16
  %y_byte = trunc nuw i24 %y_bits to i8
  %y = zext i8 %y_byte to i16
  %world_y = shl nuw nsw i16 %y, 4
  %arrow = call addrspace(1) i24 @project_arrow(i16 0, i16 0, i16 0, i16 %world_y, i8 zeroext 2)
  %ok = icmp ne i24 %arrow, 0
  ret i1 %ok
}

; An ordinary i32 input imposes the same register constraints.
define i1 @draw_from_word() addrspace(1) noinline nounwind {
; CHECK-LABEL: draw_from_word:
; CHECK: callp
; CHECK: call consume_word
; CHECK: ldsp16 r7, {{.*}} 2-byte Folded Reload
; CHECK-NEXT: call project_arrow
; CHECK: ret
entry:
  %objective = alloca [4 x i8], align 1
  %lookup = load ptr addrspace(1), ptr addrspace(1) @marker_callback, align 1
  %found = call addrspace(1) i1 %lookup(i8 zeroext 0, ptr nonnull align 1 dereferenceable(4) %objective)
  %tile = load i32, ptr %objective, align 1
  call addrspace(1) void @consume_word(i32 %tile)
  %y_bits = lshr i32 %tile, 16
  %y = trunc i32 %y_bits to i16
  %world_y = shl i16 %y, 4
  %arrow = call addrspace(1) i24 @project_arrow(i16 0, i16 0, i16 0, i16 %world_y, i8 zeroext 2)
  %ok = icmp ne i24 %arrow, 0
  ret i1 %ok
}

; The low word is reloaded the same way.
define i1 @draw_from_low_word() addrspace(1) noinline nounwind {
; CHECK-LABEL: draw_from_low_word:
; CHECK: callp
; CHECK: call consume_word
; CHECK: ldsp16 r7, {{.*}} 2-byte Folded Reload
; CHECK-NEXT: call project_arrow
; CHECK: ret
entry:
  %objective = alloca [4 x i8], align 1
  %lookup = load ptr addrspace(1), ptr addrspace(1) @marker_callback, align 1
  %found = call addrspace(1) i1 %lookup(i8 zeroext 0, ptr nonnull align 1 dereferenceable(4) %objective)
  %tile = load i32, ptr %objective, align 1
  call addrspace(1) void @consume_word(i32 %tile)
  %x = trunc i32 %tile to i16
  %world_x = shl i16 %x, 4
  %arrow = call addrspace(1) i24 @project_arrow(i16 0, i16 0, i16 0, i16 %world_x, i8 zeroext 2)
  %ok = icmp ne i24 %arrow, 0
  ret i1 %ok
}
