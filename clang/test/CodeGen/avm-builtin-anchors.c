// RUN: %clang_cc1 -triple avm-unknown-arduboyfx -ffreestanding -O0 \
// RUN:   -emit-llvm -o %t %s
// RUN: FileCheck %s < %t
// RUN: FileCheck %s --check-prefix=COUNT < %t

typedef const void __attribute__((address_space(1))) *progmem_ptr;

// CHECK-DAG: ".globl __avm_current_sprite"
// CHECK-DAG: ".globl __avm_text_state"
// CHECK-DAG: ".globl __avm_framebuffer"
// CHECK-DAG: @__avm_current_sprite = external global [5 x i8], align 1
// CHECK-DAG: @__avm_text_state = external global [7 x i8], align 1
// CHECK-DAG: @__avm_framebuffer = external global [1024 x i8], align 1

// COUNT-COUNT-3: ".globl __avm_
// COUNT-NOT: ".globl __avm_
// COUNT-COUNT-3: {{^}}@__avm_{{[^ ]*}} = external global
// COUNT-NOT: {{^}}@__avm_{{[^ ]*}} = external global

void mixed_builtins(progmem_ptr sprite, const char *format, char *buffer) {
  // CHECK-LABEL: define{{.*}} void @mixed_builtins(
  // CHECK: call addrspace(1) void @llvm.avm.set.sprite(
  // CHECK-SAME: ptr addrspace(1) {{[^,]*}}, ptr @__avm_current_sprite)
  __avm_set_sprite(sprite);
  // CHECK: call addrspace(1) i32 @llvm.avm.draw.textfv(
  // CHECK-SAME: i16 1, i16 2, ptr {{[^,]*}}, ptr {{[^,]*}},
  // CHECK-SAME: ptr @__avm_text_state, ptr @__avm_framebuffer)
  __avm_draw_textf(1, 2, format, 3);
  // CHECK: call addrspace(1) void @llvm.avm.set.text.mode(
  // CHECK-SAME: i8 1, ptr @__avm_text_state)
  __avm_set_text_mode(1);
  // CHECK: call addrspace(1) i32 @llvm.avm.draw.text(
  // CHECK-SAME: i16 4, i16 5, ptr {{[^,]*}},
  // CHECK-SAME: ptr @__avm_text_state, ptr @__avm_framebuffer)
  __avm_draw_text(4, 5, buffer);
  // CHECK: call addrspace(1) void @llvm.avm.draw.sprite.overwrite(
  // CHECK-SAME: i16 6, i16 7, ptr addrspace(1) {{[^,]*}}, i16 0,
  // CHECK-SAME: ptr @__avm_framebuffer)
  __avm_draw_sprite_overwrite(6, 7, sprite, 0);
  // CHECK: call addrspace(1) void @llvm.avm.draw.overwrite(
  // CHECK-SAME: i16 8, i16 9, i16 1,
  // CHECK-SAME: ptr @__avm_current_sprite, ptr @__avm_framebuffer)
  __avm_draw_overwrite(8, 9, 1);
  // CHECK: call addrspace(1) i16 @llvm.avm.vsnprintf(
  // CHECK-SAME: ptr {{[^,]*}}, i16 16, ptr {{[^,]*}}, ptr {{[^,]*}})
  __avm_snprintf(buffer, 16, format, 4);
  // CHECK: call addrspace(1) void @llvm.avm.draw.overwrite(
  // CHECK-SAME: i16 10, i16 11, i16 2,
  // CHECK-SAME: ptr @__avm_current_sprite, ptr @__avm_framebuffer)
  __avm_draw_overwrite(10, 11, 2);
}
