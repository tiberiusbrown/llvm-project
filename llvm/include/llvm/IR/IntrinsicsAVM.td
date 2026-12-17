//===- IntrinsicsAVM.td - AVM intrinsics ------------------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

def llvm_avm_progptr_ty : LLVMQualPointerType<1>;

let TargetPrefix = "avm" in {
  def int_avm_rempio2 : Intrinsic<[llvm_float_ty, llvm_i16_ty], [llvm_float_ty],
      [IntrNoMem, IntrSpeculatable, IntrWillReturn]>;
  def int_avm_debug_putc : Intrinsic<[], [llvm_i8_ty],
      [IntrNoMem, IntrHasSideEffects, IntrWillReturn, IntrNoCallback,
       IntrNoFree]>;
  def int_avm_debug_break : Intrinsic<[], [],
      [IntrNoMem, IntrHasSideEffects, IntrWillReturn, IntrNoCallback,
       IntrNoFree]>;

  // The timer values are evolving implementation state.  IntrHasSideEffects
  // deliberately prevents CSE, speculation, duplication, and motion.
  def int_avm_millis : Intrinsic<[llvm_i16_ty], [],
      [IntrNoMem, IntrHasSideEffects, IntrWillReturn, IntrNoCallback,
       IntrNoFree]>;
  def int_avm_millis32 : Intrinsic<[llvm_i32_ty], [],
      [IntrNoMem, IntrHasSideEffects, IntrWillReturn, IntrNoCallback,
       IntrNoFree]>;

  // Platform state is externally observable or evolving.  Keep all six
  // operations chained so they cannot be removed, speculated, duplicated, or
  // reordered across one another.  The persistence byte count is read by the
  // runtime from the image header, so save/load conservatively model unknown-
  // size address-space-zero memory effects.
  //
  // AVM SelectionDAG has legal scalar integer register values at i16 and i32.  Services
  // that architecturally define the complete r4 therefore expose an i16 IR
  // container here.  Clang narrows buttons to i8 and canonicalizes load/save-
  // exists to _Bool at the builtin boundary.
  def int_avm_buttons : Intrinsic<[llvm_i16_ty], [],
      [IntrNoMem, IntrHasSideEffects, IntrWillReturn, IntrNoCallback,
       IntrNoFree]>;
  def int_avm_idle : Intrinsic<[], [],
      [IntrNoMem, IntrHasSideEffects, IntrWillReturn, IntrNoCallback,
       IntrNoFree]>;
  def int_avm_generate_random_seed : Intrinsic<[llvm_i16_ty], [],
      [IntrNoMem, IntrHasSideEffects, IntrWillReturn, IntrNoCallback,
       IntrNoFree]>;
  def int_avm_save : Intrinsic<[], [llvm_ptr_ty, llvm_i16_ty],
      [IntrInaccessibleMemOrArgMemOnly, IntrHasSideEffects, IntrWillReturn,
       IntrNoCallback, IntrNoFree, NoCapture<ArgIndex<0>>,
       ReadOnly<ArgIndex<0>>]>;
  def int_avm_load : Intrinsic<[llvm_i16_ty], [llvm_ptr_ty, llvm_i16_ty],
      [IntrInaccessibleMemOrArgMemOnly, IntrHasSideEffects, IntrWillReturn,
       IntrNoCallback, IntrNoFree, NoCapture<ArgIndex<0>>,
       WriteOnly<ArgIndex<0>>]>;
  def int_avm_save_exists : Intrinsic<[llvm_i16_ty], [llvm_i16_ty],
      [IntrInaccessibleMemOnly, IntrHasSideEffects, IntrWillReturn,
       IntrNoCallback, IntrNoFree]>;

  def int_avm_display : Intrinsic<[], [llvm_i16_ty],
      [IntrHasSideEffects, IntrWillReturn, IntrNoCallback,
       IntrNoFree]>;

  def int_avm_send_display_command :
      Intrinsic<[], [llvm_ptr_ty, llvm_i16_ty],
                // RAM is read-only, but controller I/O writes inaccessible
                // state. IntrReadMem alone would permit IR dead-call removal
                // even with IntrHasSideEffects (which also informs ISel).
                [IntrInaccessibleMemOrArgMemOnly,
                 IntrWrite<[InaccessibleMem]>, IntrHasSideEffects,
                 IntrWillReturn, IntrNoCallback, IntrNoFree,
                 NoCapture<ArgIndex<0>>, ReadOnly<ArgIndex<0>>]>;

  // These describe immutable interpreter configuration, not evolving state.
  def int_avm_get_system_width : Intrinsic<[llvm_i16_ty], [],
      [IntrNoMem, IntrSpeculatable, IntrWillReturn, IntrNoCallback, IntrNoFree]>;
  def int_avm_get_system_height : Intrinsic<[llvm_i16_ty], [],
      [IntrNoMem, IntrSpeculatable, IntrWillReturn, IntrNoCallback, IntrNoFree]>;
  // Use the complete architectural r4 container; Clang narrows this to i8.
  def int_avm_get_system_display_type : Intrinsic<[llvm_i16_ty], [],
      [IntrNoMem, IntrSpeculatable, IntrWillReturn, IntrNoCallback, IntrNoFree]>;

  class AVMSpriteIntrinsic
      : Intrinsic<[],
                  [llvm_i16_ty, llvm_i16_ty, llvm_avm_progptr_ty, llvm_i16_ty,
                   llvm_ptr_ty],
                  [IntrArgMemOnly, IntrHasSideEffects, IntrWillReturn,
                   IntrNoCallback,
                   IntrNoFree, NoCapture<ArgIndex<2>>,
                   ReadOnly<ArgIndex<2>>, NoCapture<ArgIndex<4>>]>;
  def int_avm_draw_sprite_overwrite : AVMSpriteIntrinsic;
  def int_avm_draw_sprite_plus_mask : AVMSpriteIntrinsic;
  def int_avm_draw_sprite_self_masked : AVMSpriteIntrinsic;
  def int_avm_draw_sprite_erase : AVMSpriteIntrinsic;

  class AVMSetSpriteIntrinsic
      : Intrinsic<[],
                  [llvm_avm_progptr_ty, llvm_ptr_ty],
                  [IntrArgMemOnly, IntrHasSideEffects, IntrWillReturn,
                   IntrNoCallback, IntrNoFree,
                   ReadOnly<ArgIndex<0>>,
                   NoCapture<ArgIndex<1>>,
                   WriteOnly<ArgIndex<1>>]>;
  def int_avm_set_sprite : AVMSetSpriteIntrinsic;

  class AVMSpriteNoPtrIntrinsic
      : Intrinsic<[],
                  [llvm_i16_ty, llvm_i16_ty, llvm_i16_ty,
                  llvm_ptr_ty, llvm_ptr_ty],
                  [IntrArgMemOnly, IntrHasSideEffects, IntrWillReturn,
                  IntrNoCallback, IntrNoFree,
                  NoCapture<ArgIndex<3>>,
                  ReadOnly<ArgIndex<3>>,
                  NoCapture<ArgIndex<4>>]>;
  def int_avm_draw_overwrite : AVMSpriteNoPtrIntrinsic;
  def int_avm_draw_plus_mask : AVMSpriteNoPtrIntrinsic;
  def int_avm_draw_self_masked : AVMSpriteNoPtrIntrinsic;
  def int_avm_draw_erase : AVMSpriteNoPtrIntrinsic;

  // x, y, map, rows << 8 | cols, stride, flags, then the compiler-only
  // selected-sprite and framebuffer anchors.  The map is read from address
  // space zero, which includes the flash window.
  def int_avm_draw_tilemap
      : Intrinsic<[],
                  [llvm_i16_ty, llvm_i16_ty, llvm_ptr_ty, llvm_i16_ty,
                   llvm_i16_ty, llvm_i16_ty, llvm_ptr_ty, llvm_ptr_ty],
                  [IntrArgMemOnly, IntrHasSideEffects, IntrWillReturn,
                   IntrNoCallback, IntrNoFree,
                   NoCapture<ArgIndex<2>>, ReadOnly<ArgIndex<2>>,
                   NoCapture<ArgIndex<6>>, ReadOnly<ArgIndex<6>>,
                   NoCapture<ArgIndex<7>>]>;

  class AVMFilledRectIntrinsic
      : Intrinsic<[],
                  [llvm_i16_ty, llvm_i16_ty, llvm_i8_ty, llvm_i8_ty,
                   llvm_ptr_ty],
                  [IntrArgMemOnly, IntrHasSideEffects, IntrWillReturn,
                   IntrNoCallback, IntrNoFree,
                   NoCapture<ArgIndex<4>>]>;
  def int_avm_draw_filled_rect_white : AVMFilledRectIntrinsic;
  def int_avm_draw_filled_rect_black : AVMFilledRectIntrinsic;

  class AVMUnaryMathIntrinsic
      : Intrinsic<[llvm_float_ty], [llvm_float_ty],
                  [IntrNoMem, IntrSpeculatable, IntrWillReturn, IntrNoCallback,
                   IntrNoFree]>;
  class AVMBinaryMathIntrinsic
      : Intrinsic<[llvm_float_ty], [llvm_float_ty, llvm_float_ty],
                  [IntrNoMem, IntrSpeculatable, IntrWillReturn, IntrNoCallback,
                   IntrNoFree]>;

  def int_avm_sinf : AVMUnaryMathIntrinsic;
  def int_avm_cosf : AVMUnaryMathIntrinsic;
  def int_avm_atan2f : AVMBinaryMathIntrinsic;
  def int_avm_tanf : AVMUnaryMathIntrinsic;
  def int_avm_expf : AVMUnaryMathIntrinsic;
  def int_avm_logf : AVMUnaryMathIntrinsic;
  def int_avm_log2f : AVMUnaryMathIntrinsic;
  def int_avm_log10f : AVMUnaryMathIntrinsic;
  def int_avm_powf : AVMBinaryMathIntrinsic;
  def int_avm_hypotf : AVMBinaryMathIntrinsic;
  def int_avm_fmodf : AVMBinaryMathIntrinsic;

  def int_avm_memcpy : Intrinsic<[llvm_ptr_ty],
      [llvm_ptr_ty, llvm_ptr_ty, llvm_i16_ty],
      [IntrArgMemOnly, IntrWillReturn, IntrNoFree, IntrNoCallback,
       NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
       NoAlias<ArgIndex<0>>, NoAlias<ArgIndex<1>>,
       WriteOnly<ArgIndex<0>>, ReadOnly<ArgIndex<1>>,
       Returned<ArgIndex<0>>]>;

  def int_avm_memset : Intrinsic<[llvm_ptr_ty],
      [llvm_ptr_ty, llvm_i16_ty, llvm_i16_ty],
      [IntrWriteMem, IntrArgMemOnly, IntrWillReturn, IntrNoFree, IntrNoCallback,
       NoCapture<ArgIndex<0>>, WriteOnly<ArgIndex<0>>,
       Returned<ArgIndex<0>>]>;

  def int_avm_memmove : Intrinsic<[llvm_ptr_ty],
      [llvm_ptr_ty, llvm_ptr_ty, llvm_i16_ty],
      [IntrArgMemOnly, IntrWillReturn, IntrNoFree, IntrNoCallback,
       NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
       WriteOnly<ArgIndex<0>>, ReadOnly<ArgIndex<1>>,
       Returned<ArgIndex<0>>]>;

  def int_avm_memcmp_p :
      Intrinsic<[llvm_i16_ty],
                [llvm_ptr_ty, llvm_avm_progptr_ty, llvm_i16_ty],
                [IntrReadMem, IntrArgMemOnly, IntrWillReturn,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
                 ReadOnly<ArgIndex<0>>, ReadOnly<ArgIndex<1>>]>;

  def int_avm_strcmp_p :
      Intrinsic<[llvm_i16_ty], [llvm_ptr_ty, llvm_avm_progptr_ty],
                [IntrReadMem, IntrArgMemOnly, IntrWillReturn,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
                 ReadOnly<ArgIndex<0>>, ReadOnly<ArgIndex<1>>]>;

  def int_avm_strlen_p :
      Intrinsic<[llvm_i16_ty], [llvm_avm_progptr_ty],
                [IntrReadMem, IntrArgMemOnly, IntrWillReturn,
                 NoCapture<ArgIndex<0>>, ReadOnly<ArgIndex<0>>]>;

  def int_avm_memcmp :
      Intrinsic<[llvm_i16_ty], [llvm_ptr_ty, llvm_ptr_ty, llvm_i16_ty],
                [IntrReadMem, IntrArgMemOnly, IntrWillReturn,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
                 ReadOnly<ArgIndex<0>>, ReadOnly<ArgIndex<1>>]>;

  def int_avm_strcmp :
      Intrinsic<[llvm_i16_ty], [llvm_ptr_ty, llvm_ptr_ty],
                [IntrReadMem, IntrArgMemOnly, IntrWillReturn,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
                 ReadOnly<ArgIndex<0>>, ReadOnly<ArgIndex<1>>]>;

  def int_avm_strlen :
      Intrinsic<[llvm_i16_ty], [llvm_ptr_ty],
                [IntrReadMem, IntrArgMemOnly, IntrWillReturn,
                 NoCapture<ArgIndex<0>>, ReadOnly<ArgIndex<0>>]>;

  def int_avm_strncpy_p :
      Intrinsic<[llvm_ptr_ty],
                [llvm_ptr_ty, llvm_avm_progptr_ty, llvm_i16_ty],
                [IntrArgMemOnly, IntrWillReturn,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
                 NoAlias<ArgIndex<0>>, NoAlias<ArgIndex<1>>,
                 Returned<ArgIndex<0>>, WriteOnly<ArgIndex<0>>,
                 ReadOnly<ArgIndex<1>>]>;

  def int_avm_strncpy :
      Intrinsic<[llvm_ptr_ty], [llvm_ptr_ty, llvm_ptr_ty, llvm_i16_ty],
                [IntrArgMemOnly, IntrWillReturn,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
                 NoAlias<ArgIndex<0>>, NoAlias<ArgIndex<1>>,
                 Returned<ArgIndex<0>>, WriteOnly<ArgIndex<0>>,
                 ReadOnly<ArgIndex<1>>]>;

  def int_avm_strncat_p :
      Intrinsic<[llvm_ptr_ty],
                [llvm_ptr_ty, llvm_avm_progptr_ty, llvm_i16_ty],
                [IntrArgMemOnly, IntrWillReturn,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
                 NoAlias<ArgIndex<0>>, NoAlias<ArgIndex<1>>,
                 Returned<ArgIndex<0>>, ReadOnly<ArgIndex<1>>]>;

  def int_avm_strncat :
      Intrinsic<[llvm_ptr_ty], [llvm_ptr_ty, llvm_ptr_ty, llvm_i16_ty],
                [IntrArgMemOnly, IntrWillReturn,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
                 NoAlias<ArgIndex<0>>, NoAlias<ArgIndex<1>>,
                 Returned<ArgIndex<0>>, ReadOnly<ArgIndex<1>>]>;

  // The variadic list can contain data- and program-space pointers whose
  // pointees are not explicit intrinsic operands.  Leave the overall memory
  // effect conservative while retaining precise non-capture and per-argument
  // access attributes for the direct pointers.
  def int_avm_vsnprintf :
      Intrinsic<[llvm_i16_ty],
                [llvm_ptr_ty, llvm_i16_ty, llvm_ptr_ty, llvm_ptr_ty],
                [IntrHasSideEffects, IntrWillReturn, IntrNoCallback, IntrNoFree,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<2>>,
                 NoCapture<ArgIndex<3>>, WriteOnly<ArgIndex<0>>,
                 ReadOnly<ArgIndex<2>>, ReadOnly<ArgIndex<3>>]>;

  def int_avm_vsnprintf_p :
      Intrinsic<[llvm_i16_ty],
                [llvm_ptr_ty, llvm_i16_ty, llvm_avm_progptr_ty, llvm_ptr_ty],
                [IntrHasSideEffects, IntrWillReturn, IntrNoCallback, IntrNoFree,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<2>>,
                 NoCapture<ArgIndex<3>>, WriteOnly<ArgIndex<0>>,
                 ReadOnly<ArgIndex<2>>, ReadOnly<ArgIndex<3>>]>;

  // Like the other formatted-output services, the packed va_list can contain
  // pointers to AS0 and AS1 strings that are not explicit intrinsic operands.
  def int_avm_debug_printfv :
      Intrinsic<[llvm_i16_ty], [llvm_ptr_ty, llvm_ptr_ty],
                [IntrHasSideEffects, IntrWillReturn, IntrNoCallback, IntrNoFree,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
                 ReadOnly<ArgIndex<0>>, ReadOnly<ArgIndex<1>>]>;

  def int_avm_debug_printfv_p :
      Intrinsic<[llvm_i16_ty], [llvm_avm_progptr_ty, llvm_ptr_ty],
                [IntrHasSideEffects, IntrWillReturn, IntrNoCallback, IntrNoFree,
                 NoCapture<ArgIndex<0>>, NoCapture<ArgIndex<1>>,
                 ReadOnly<ArgIndex<0>>, ReadOnly<ArgIndex<1>>]>;

  // Text-state anchors model the interpreter-private selected font and mode.
  // Drawing intrinsics also carry the fixed framebuffer as a hidden operand.
  // The selected font's program-space data is reached indirectly through text
  // state, so drawing remains conservatively memory-effecting rather than
  // claiming IntrArgMemOnly.
  def int_avm_set_text_font :
      Intrinsic<[], [llvm_avm_progptr_ty, llvm_ptr_ty],
                [IntrArgMemOnly, IntrHasSideEffects, IntrWillReturn,
                 IntrNoCallback, IntrNoFree, NoCapture<ArgIndex<0>>,
                 NoCapture<ArgIndex<1>>, ReadOnly<ArgIndex<0>>,
                 WriteOnly<ArgIndex<1>>]>;

  def int_avm_set_text_mode :
      Intrinsic<[], [llvm_i8_ty, llvm_ptr_ty],
                [IntrArgMemOnly, IntrHasSideEffects, IntrWillReturn,
                 IntrNoCallback, IntrNoFree, NoCapture<ArgIndex<1>>,
                 WriteOnly<ArgIndex<1>>]>;

  def int_avm_draw_text :
      Intrinsic<[llvm_i32_ty],
                [llvm_i16_ty, llvm_i16_ty, llvm_ptr_ty, llvm_ptr_ty,
                 llvm_ptr_ty],
                [IntrHasSideEffects, IntrWillReturn, IntrNoCallback, IntrNoFree,
                 NoCapture<ArgIndex<2>>, NoCapture<ArgIndex<3>>,
                 NoCapture<ArgIndex<4>>, ReadOnly<ArgIndex<2>>,
                 ReadOnly<ArgIndex<3>>]>;

  def int_avm_draw_text_p :
      Intrinsic<[llvm_i32_ty],
                [llvm_i16_ty, llvm_i16_ty, llvm_avm_progptr_ty, llvm_ptr_ty,
                 llvm_ptr_ty],
                [IntrHasSideEffects, IntrWillReturn, IntrNoCallback, IntrNoFree,
                 NoCapture<ArgIndex<2>>, NoCapture<ArgIndex<3>>,
                 NoCapture<ArgIndex<4>>, ReadOnly<ArgIndex<2>>,
                 ReadOnly<ArgIndex<3>>]>;

  // Like vsnprintf, formatted text may read AS0 and AS1 pointees indirectly
  // through the packed variadic list.
  def int_avm_draw_textfv :
      Intrinsic<[llvm_i32_ty],
                [llvm_i16_ty, llvm_i16_ty, llvm_ptr_ty, llvm_ptr_ty,
                 llvm_ptr_ty, llvm_ptr_ty],
                [IntrHasSideEffects, IntrWillReturn, IntrNoCallback, IntrNoFree,
                 NoCapture<ArgIndex<2>>, NoCapture<ArgIndex<3>>,
                 NoCapture<ArgIndex<4>>, NoCapture<ArgIndex<5>>,
                 ReadOnly<ArgIndex<2>>, ReadOnly<ArgIndex<3>>,
                 ReadOnly<ArgIndex<4>>]>;

  def int_avm_draw_textfv_p :
      Intrinsic<[llvm_i32_ty],
                [llvm_i16_ty, llvm_i16_ty, llvm_avm_progptr_ty, llvm_ptr_ty,
                 llvm_ptr_ty, llvm_ptr_ty],
                [IntrHasSideEffects, IntrWillReturn, IntrNoCallback, IntrNoFree,
                 NoCapture<ArgIndex<2>>, NoCapture<ArgIndex<3>>,
                 NoCapture<ArgIndex<4>>, NoCapture<ArgIndex<5>>,
                 ReadOnly<ArgIndex<2>>, ReadOnly<ArgIndex<3>>,
                 ReadOnly<ArgIndex<4>>]>;
}
