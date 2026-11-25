// RUN: %clang --target=avm-unknown-arduboyfx -nostdlibinc -I%S/../../../../../runtime/include -ffreestanding -O2 -S -emit-llvm \
// RUN:   %s -o - | FileCheck %s
// RUN: %clang --target=avm-unknown-arduboyfx -nostdlibinc -I%S/../../../../../runtime/include -ffreestanding -O2 -S -emit-llvm \
// RUN:   -x c++ %s -o - | FileCheck %s

// The dimensions are rows << 8 | cols and the flags are the mode in the low
// byte, 0x100 for 16-bit entries and 0x200 for skipping all-ones entries.

#include <avm.h>

#ifdef __cplusplus
extern "C" {
#endif

void ram_forms(int16_t x, int16_t y, const uint16_t *wide,
               const uint8_t *narrow) {
  avm_draw_tilemap_overwrite(x, y, wide, 9, 5, 11);
  avm_draw_tilemap_u8_overwrite_skip(x, y, narrow, 9, 5, 11);
  avm_draw_tilemap_plus_mask_skip(x, y, wide, 2, 3, -2);
  avm_draw_tilemap_u8_self_masked(x, y, narrow, 4, 1, 4);
  avm_draw_tilemap_erase(x, y, wide, 1, 1, 1);
  avm_draw_tilemap_ex(x, y, narrow, 9, 5, 11, AVM_DRAW_MODE_PLUS_MASK, false,
                      true);
}

// CHECK-LABEL: define{{.*}} void @ram_forms(
// CHECK: @llvm.avm.draw.tilemap(i16 {{[^,]*}}, i16 {{[^,]*}}, ptr {{[^,]*}}, i16 1289, i16 11, i16 256,
// CHECK: @llvm.avm.draw.tilemap(i16 {{[^,]*}}, i16 {{[^,]*}}, ptr {{[^,]*}}, i16 1289, i16 11, i16 512,
// CHECK: @llvm.avm.draw.tilemap(i16 {{[^,]*}}, i16 {{[^,]*}}, ptr {{[^,]*}}, i16 770, i16 -2, i16 769,
// CHECK: @llvm.avm.draw.tilemap(i16 {{[^,]*}}, i16 {{[^,]*}}, ptr {{[^,]*}}, i16 260, i16 4, i16 2,
// CHECK: @llvm.avm.draw.tilemap(i16 {{[^,]*}}, i16 {{[^,]*}}, ptr {{[^,]*}}, i16 257, i16 1, i16 259,
// CHECK: @llvm.avm.draw.tilemap(i16 {{[^,]*}}, i16 {{[^,]*}}, ptr {{[^,]*}}, i16 1289, i16 11, i16 513,

#ifdef __cplusplus
}
#endif
