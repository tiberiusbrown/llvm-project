; RUN: llc -mtriple=avm -O2 -verify-machineinstrs %s -o - | FileCheck %s

; Values that live across calls are spilled as 32-bit pairs, but are often used
; one word at a time. Each function below needed a different part of the
; spill handling to compile: register allocation failed or the spill code
; read a word that was never defined. They are kept separate because each
; one exercises a different path.

target datalayout = "e-m:e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-f16:8-f32:8-n8:16-S8-P1-G0-A0"
target triple = "avm-unknown-arduboyfx"

declare i16 @src_i16() addrspace(1)
declare i16 @take_bytes(i24, i8 zeroext, i8 zeroext, i16, i32, i32) addrspace(1) nounwind
declare i64 @src_i64() addrspace(1)
declare i32 @take_float(float, i16, i16, i8 zeroext) addrspace(1)
declare i24 @take_word(i16) addrspace(1) nounwind memory(none)
declare i24 @take_wide(i64, i32, i32, float, i32) addrspace(1) nounwind memory(none)
declare i24 @src_i24() addrspace(1)
declare void @take_tile(i24) addrspace(1)
declare float @scale(i16, float) addrspace(1)
declare float @src_float() addrspace(1)
declare i16 @pick() addrspace(1) nounwind memory(none)
declare void @take_words(i16, i16) addrspace(1) nounwind memory(none)

; A split product of the spilled sum is only read as one word, which must be
; zero-extended. That word needs an upper register, but both upper pairs are
; busy with call arguments, so the product must not need a whole pair.
; CHECK-LABEL: lane_only_split_product:
; CHECK:         zext8 r6
; CHECK-NEXT:    mov r7, r6
; CHECK-NEXT:    call take_bytes
; CHECK:         ret
define i1 @lane_only_split_product() addrspace(1) noinline nounwind {
entry:
  %word = call addrspace(1) i16 @src_i16()
  %wide0 = sext i16 %word to i32
  %wide1 = sext i16 %word to i32
  %sum = add i32 %wide0, %wide1
  %biased = add i32 %sum, 85
  %shifted = lshr i32 %sum, 8
  %mid = trunc i32 %shifted to i24
  %upper0 = lshr i32 %sum, 16
  %byte0 = trunc i32 %upper0 to i8
  %upper1 = lshr i32 %sum, 16
  %byte1 = trunc i32 %upper1 to i8
  %result = call addrspace(1) i16 @take_bytes(i24 %mid, i8 zeroext %byte0, i8 zeroext %byte1, i16 0, i32 0, i32 %biased)
  %mix = xor i32 %sum, %biased
  %widened = zext i16 %result to i32
  %final = xor i32 %mix, %widened
  %ok = icmp ne i32 %final, 0
  ret i1 %ok
}

; A word of a spilled 64-bit value is copied into a word of another pair, and
; both upper pairs are busy. The reload loads only the word it needs.
; CHECK-LABEL: lane_into_pair_lane:
; CHECK:         ldsp16 r7, {{.*}} 2-byte Folded Reload
; CHECK-NEXT:    call take_float
; CHECK-NEXT:    adjsp 1
; CHECK-NEXT:    ldsp16 r4, {{.*}} 2-byte Folded Reload
; CHECK-NEXT:    call take_word
; CHECK:         ret
define i1 @lane_into_pair_lane() addrspace(1) noinline nounwind {
entry:
  %wide = call addrspace(1) i64 @src_i64()
  br label %head
head:
  %i = phi i16 [ 0, %entry ], [ %next, %body ]
  %more = icmp ult i16 %i, 7
  br i1 %more, label %body, label %exit
body:
  %top0 = lshr i64 %wide, 32
  %word0 = trunc i64 %top0 to i16
  %r0 = call addrspace(1) i32 @take_float(float 0.0, i16 0, i16 %word0, i8 zeroext 0)
  %top1 = lshr i64 %wide, 32
  %word1 = trunc i64 %top1 to i16
  %r1 = call addrspace(1) i24 @take_word(i16 %word1)
  %next = add i16 %i, 1
  br label %head
exit:
  %r2 = call addrspace(1) i24 @take_wide(i64 0, i32 0, i32 0, float 0.0, i32 0)
  %mid = lshr i64 %wide, 8
  %low = trunc i64 %mid to i32
  %r2w = zext i24 %r2 to i32
  %mix = xor i32 %low, %r2w
  %ok = icmp ne i32 %mix, 0
  ret i1 %ok
}

; The high word of the pair is dead after a def of the low word, so the spill
; stores only the low word.
; CHECK-LABEL: spill_after_read_undef_word_def:
; CHECK:         2-byte Folded Spill
; CHECK:         {{ret|leave}}
define i1 @spill_after_read_undef_word_def() addrspace(1) noinline nounwind {
entry:
  %wide = call addrspace(1) i64 @src_i64()
  %tile = call addrspace(1) i24 @src_i24()
  %top = lshr i64 %wide, 32
  %seed = trunc i64 %top to i32
  br label %head
head:
  %i = phi i24 [ 0, %entry ], [ %next, %body ]
  %acc = phi i32 [ %seed, %entry ], [ 0, %body ]
  %more = icmp ult i24 %i, 5
  br i1 %more, label %body, label %exit
body:
  %shifted = lshr i32 %acc, 24
  %byte = trunc i32 %shifted to i8
  %tile_shift0 = lshr i24 %tile, 8
  %column = trunc i24 %tile_shift0 to i16
  call addrspace(1) void @take_bytes(i16 0, i8 zeroext %byte, i16 %column, i64 0)
  %next = add i24 %i, 1
  br label %head
exit:
  %rest = lshr i64 %wide, 16
  %rest24 = trunc i64 %rest to i24
  call addrspace(1) void @take_tile(i24 %rest24)
  %tile_shift1 = lshr i24 %tile, 8
  %column1 = trunc i24 %tile_shift1 to i16
  %scaled = call addrspace(1) float @scale(i16 %column1, float 0.0)
  %hi = lshr i64 %wide, 24
  %hi32 = trunc i64 %hi to i32
  %mix = xor i32 %hi32, %acc
  %bits = bitcast float %scaled to i32
  %final = xor i32 %mix, %bits
  %ok = icmp ne i32 %final, 0
  ret i1 %ok
}

; Every def of the spilled pair writes its low word, so its high word is never
; stored.
; CHECK-LABEL: spill_single_word_defs:
; CHECK:         2-byte Folded Spill
; CHECK:         ret
define i1 @spill_single_word_defs() addrspace(1) noinline nounwind {
entry:
  %wide = call addrspace(1) i64 @src_i64()
  %scale = call addrspace(1) float @src_float()
  %bits = bitcast float %scale to i32
  %shifted = lshr i32 %bits, 8
  %word = trunc i32 %shifted to i16
  %biased = add i16 %word, 36
  %nonzero = icmp ne i16 %biased, 0
  br i1 %nonzero, label %then, label %else
then:
  %picked = call addrspace(1) i16 @pick()
  br label %merge
else:
  br label %loop
loop:
  %i = phi i32 [ 0, %else ], [ %next, %loop_body ]
  %more = icmp ult i32 %i, 3
  br i1 %more, label %loop_body, label %done
loop_body:
  %next = add i32 %i, 1
  br label %loop
done:
  %upper = lshr i64 %wide, 16
  %upper16 = trunc i64 %upper to i16
  call addrspace(1) void @take_words(i16 %upper16, i16 0)
  br label %merge
merge:
  %rest = lshr i64 %wide, 24
  %rest32 = trunc i64 %rest to i32
  %biased32 = sext i16 %biased to i32
  %mix = xor i32 %rest32, %biased32
  %ok = icmp ne i32 %mix, 0
  ret i1 %ok
}
