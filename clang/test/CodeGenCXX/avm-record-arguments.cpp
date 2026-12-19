// RUN: %clang_cc1 -triple avm -std=c++20 -emit-llvm -o - %s | FileCheck %s

template<unsigned Padding> struct Record {
  Record(const Record &) : self(this), padding{} {}
  ~Record();

  const Record *self;
  char padding[Padding];
};

using Small = Record<2>;
using Large = Record<3>;
static_assert(sizeof(Small) == 4 && sizeof(Large) == 5);

// CHECK-LABEL: define {{.*}} @check_small(ptr {{[^)]*}}dereferenceable(4) %arg)
// CHECK-NOT: byval
extern "C" bool check_small(Small arg) { return arg.self == &arg; }

// CHECK-LABEL: define {{.*}} @check_large(ptr {{[^)]*}}dereferenceable(5) %arg)
// CHECK-NOT: byval
extern "C" bool check_large(Large arg) { return arg.self == &arg; }

// CHECK-LABEL: define {{.*}} @call_checks(
// CHECK: [[SMALL:%.*]] = alloca %struct.Record, align 1
// CHECK: [[LARGE:%.*]] = alloca %struct.Record.0, align 1
// CHECK: call addrspace(1) void @_ZN6RecordILj2EEC1ERKS0_({{.*}} [[SMALL]],
// CHECK: call addrspace(1) {{.*}} @check_small(ptr {{.*}} [[SMALL]])
// CHECK: call addrspace(1) void @_ZN6RecordILj3EEC1ERKS0_({{.*}} [[LARGE]],
// CHECK: call addrspace(1) {{.*}} @check_large(ptr {{.*}} [[LARGE]])
extern "C" bool call_checks(const Small &small, const Large &large) {
  return check_small(small) && check_large(large);
}

struct alignas(8) Aligned {
  char bytes[8];
};

// CHECK-LABEL: define {{.*}} @read_aligned_vararg(
// CHECK: call addrspace(1) void @llvm.memcpy{{.*}}(ptr align 8 {{.*}}, ptr align 1 {{.*}}, i16 8,
extern "C" int read_aligned_vararg(int count, ...) {
  __builtin_va_list args;
  __builtin_va_start(args, count);
  Aligned value = __builtin_va_arg(args, Aligned);
  __builtin_va_end(args);
  return value.bytes[0];
}
