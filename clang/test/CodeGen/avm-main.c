// RUN: %clang_cc1 -triple avm -emit-llvm -O0 -disable-llvm-passes %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple avm -ffreestanding -emit-llvm -O0 -disable-llvm-passes %s -o - | FileCheck %s --check-prefix=FREESTANDING

// The AVM startup code passes main no arguments, so main sets its own.
// CHECK: @__avm_empty_argv = linkonce_odr {{.*}}global ptr null
// FREESTANDING-NOT: __avm_empty_argv

// CHECK-LABEL: define {{.*}}i16 @main(i16 noundef %argc, ptr noundef %argv)
// CHECK: store i16 %argc, ptr %[[ARGC:.*]], align 1
// CHECK: store ptr %argv, ptr %[[ARGV:.*]], align 1
// CHECK: store i16 0, ptr %[[ARGC]]
// CHECK: store ptr @__avm_empty_argv, ptr %[[ARGV]]
int main(int argc, char **argv) { return argc + (argv[0] == 0); }
