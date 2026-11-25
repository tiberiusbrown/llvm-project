// RUN: %clang_cc1 -triple avm -emit-llvm -O0 -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple avm -O0 -S -o - %s | FileCheck %s --check-prefix=ASM
// RUN: %clang_cc1 -triple avm -O2 -S -o - %s | FileCheck %s --check-prefix=ASM

void tilemap_service(int x, int y, const void *map, unsigned dims,
                     unsigned stride, unsigned flags) {
  __avm_draw_tilemap(x, y, map, dims, stride, flags);
}

// CHECK-DAG: ".globl __avm_current_sprite"
// CHECK-DAG: ".globl __avm_framebuffer"
// CHECK-DAG: @__avm_current_sprite = external global [5 x i8], align 1
// CHECK-DAG: @__avm_framebuffer = external global [1024 x i8], align 1
//
// CHECK-LABEL: define{{.*}} void @tilemap_service
// CHECK: call{{.*}} void @llvm.avm.draw.tilemap(
// CHECK-SAME: i16 {{[^,]*}},
// CHECK-SAME: i16 {{[^,]*}},
// CHECK-SAME: ptr {{[^,]*}},
// CHECK-SAME: i16 {{[^,]*}},
// CHECK-SAME: i16 {{[^,]*}},
// CHECK-SAME: i16 {{[^,]*}},
// CHECK-SAME: ptr @__avm_current_sprite,
// CHECK-SAME: ptr @__avm_framebuffer)
//
// ASM-LABEL: tilemap_service:
// ASM: sys draw_tilemap
