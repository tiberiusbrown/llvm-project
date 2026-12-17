// RUN: %clang_cc1 -triple avm -emit-llvm -O0 -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple avm -O0 -S -o - %s | FileCheck %s --check-prefix=ASM
// RUN: %clang_cc1 -triple avm -O2 -S -o - %s | FileCheck %s --check-prefix=ASM

extern unsigned char __avm_buttons(void);
extern void __avm_idle(void);
extern unsigned int __avm_generate_random_seed(void);
extern void __avm_save(const void *, __SIZE_TYPE__);
extern _Bool __avm_load(void *, __SIZE_TYPE__);
extern _Bool __avm_save_exists(__SIZE_TYPE__);

unsigned char platform_buttons(void) {
  return __avm_buttons();
}

void platform_idle(void) {
  __avm_idle();
}

unsigned int platform_random_seed(void) {
  return __avm_generate_random_seed();
}

void persistence_save(const void *buffer, __SIZE_TYPE__ size) {
  __avm_save(buffer, size);
}

_Bool persistence_load(void *buffer, __SIZE_TYPE__ size) {
  return __avm_load(buffer, size);
}

_Bool persistence_save_exists(__SIZE_TYPE__ size) {
  return __avm_save_exists(size);
}

unsigned int repeated_buttons(void) {
  return (unsigned int)__avm_buttons() + (unsigned int)__avm_buttons();
}

void persistence_sequence(void *buffer, __SIZE_TYPE__ size) {
  __avm_save(buffer, size);
  (void)__avm_load(buffer, size);
  (void)__avm_save_exists(size);
}

// CHECK-LABEL: define{{.*}} i8 @platform_buttons
// CHECK: [[BUTTONS:%.*]] = call addrspace(1) i16 @llvm.avm.buttons()
// CHECK: trunc i16 [[BUTTONS]] to i8
// CHECK-LABEL: define{{.*}} void @platform_idle
// CHECK: call addrspace(1) void @llvm.avm.idle()
// CHECK-LABEL: define{{.*}} i16 @platform_random_seed
// CHECK: call addrspace(1) i16 @llvm.avm.generate.random.seed()
// CHECK-LABEL: define{{.*}} void @persistence_save
// CHECK: call addrspace(1) void @llvm.avm.save(ptr {{.*}}, i16 {{.*}})
// CHECK-LABEL: define{{.*}} i1 @persistence_load
// CHECK: [[LOAD:%.*]] = call addrspace(1) i16 @llvm.avm.load(ptr {{.*}}, i16 {{.*}})
// CHECK: icmp ne i16 [[LOAD]], 0
// CHECK-LABEL: define{{.*}} i1 @persistence_save_exists
// CHECK: [[EXISTS:%.*]] = call addrspace(1) i16 @llvm.avm.save.exists(i16 {{.*}})
// CHECK: icmp ne i16 [[EXISTS]], 0
// CHECK-LABEL: define{{.*}} i16 @repeated_buttons
// CHECK: call addrspace(1) i16 @llvm.avm.buttons()
// CHECK: call addrspace(1) i16 @llvm.avm.buttons()
// CHECK-LABEL: define{{.*}} void @persistence_sequence
// CHECK: call addrspace(1) void @llvm.avm.save(ptr {{.*}}, i16 {{.*}})
// CHECK: call addrspace(1) i16 @llvm.avm.load(ptr {{.*}}, i16 {{.*}})
// CHECK: call addrspace(1) i16 @llvm.avm.save.exists(i16 {{.*}})

// ASM-LABEL: platform_buttons:
// ASM: sys buttons
// ASM-LABEL: platform_idle:
// ASM: sys idle
// ASM-LABEL: platform_random_seed:
// ASM: sys generate_random_seed
// ASM-LABEL: persistence_save:
// ASM: sys save
// ASM-LABEL: persistence_load:
// ASM: sys load
// ASM-LABEL: persistence_save_exists:
// ASM: sys save_exists
// ASM-LABEL: repeated_buttons:
// ASM: sys buttons
// ASM: sys buttons
// ASM-LABEL: persistence_sequence:
// ASM: sys save
// ASM: sys load
// ASM: sys save_exists
