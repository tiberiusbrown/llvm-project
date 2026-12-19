// RUN: %clang_cc1 -triple avm -std=c23 -Werror=atomic-alignment -emit-llvm -o - %s | FileCheck %s

typedef void (*Callback)(void);
typedef const int __attribute__((address_space(1))) *ProgramPointer;

struct Record {
  char prefix;
  _Atomic(int) half;
  _Atomic(long) word;
  _Atomic(Callback) code;
  _Atomic(ProgramPointer) program;
  char suffix;
} record;

// CHECK: %struct.Record = type { i8, i16, i32, ptr addrspace(1), ptr addrspace(1), i8 }
// CHECK: @record = {{.*}}global %struct.Record zeroinitializer, align 1

// CHECK-LABEL: define {{.*}} @record_size(
// CHECK: ret i16 14
unsigned record_size(void) { return sizeof(record); }

// CHECK-LABEL: define {{.*}} @load_half(
// CHECK: load atomic i16, ptr {{.*}} seq_cst, align 1
int load_half(_Atomic(int) *p) { return __c11_atomic_load(p, __ATOMIC_SEQ_CST); }

// CHECK-LABEL: define {{.*}} @exchange_word(
// CHECK: atomicrmw xchg ptr {{.*}}, i32 {{.*}} acq_rel, align 1
long exchange_word(_Atomic(long) *p, long value) {
  return __c11_atomic_exchange(p, value, __ATOMIC_ACQ_REL);
}

// CHECK-LABEL: define {{.*}} @load_code(
// CHECK: call addrspace(1) void @__atomic_load(i16 noundef 3,
Callback load_code(_Atomic(Callback) *p) { return *p; }

// CHECK-LABEL: define {{.*}} @store_code(
// CHECK: call addrspace(1) void @__atomic_store(i16 noundef 3,
void store_code(_Atomic(Callback) *p, Callback desired) { *p = desired; }

// CHECK-LABEL: define {{.*}} @exchange_program(
// CHECK: call addrspace(1) void @__atomic_exchange(i16 noundef 3,
ProgramPointer exchange_program(_Atomic(ProgramPointer) *p,
                                ProgramPointer desired) {
  return __c11_atomic_exchange(p, desired, __ATOMIC_SEQ_CST);
}

// CHECK-LABEL: define {{.*}} @cmpxchg_program(
// CHECK: call addrspace(1) i1 @__atomic_compare_exchange(i16 noundef 3, {{.*}}, i16 noundef 5, i16 noundef 0)
_Bool cmpxchg_program(_Atomic(ProgramPointer) *p, ProgramPointer *expected,
                     ProgramPointer desired) {
  return __c11_atomic_compare_exchange_strong(p, expected, desired,
                                              __ATOMIC_SEQ_CST, __ATOMIC_RELAXED);
}

// CHECK-LABEL: define {{.*}} @fetch_add_program(
// CHECK: sext i16 {{.*}} to i24
// CHECK: mul i24 {{.*}}, 2
// CHECK: call addrspace(1) void @__atomic_load(i16 noundef 3,
// CHECK: getelementptr i8, ptr addrspace(1)
// CHECK: call addrspace(1) i1 @__atomic_compare_exchange(i16 noundef 3, {{.*}}, i16 noundef 0, i16 noundef 0)
ProgramPointer fetch_add_program(_Atomic(ProgramPointer) *p, int offset) {
  return __c11_atomic_fetch_add(p, offset, __ATOMIC_RELAXED);
}

// CHECK-LABEL: define {{.*}} @sub_fetch_program_bytes(
// CHECK: call addrspace(1) void @__atomic_load(i16 noundef 3, {{.*}}, i16 noundef 2)
// CHECK: getelementptr i8, ptr addrspace(1)
// CHECK: call addrspace(1) i1 @__atomic_compare_exchange(i16 noundef 3, {{.*}}, i16 noundef 4, i16 noundef 2)
ProgramPointer sub_fetch_program_bytes(ProgramPointer *p, int bytes) {
  return __atomic_sub_fetch(p, bytes, __ATOMIC_ACQ_REL);
}

// CHECK-LABEL: define {{.*}} @fetch_add_code(
// CHECK: call addrspace(1) void @__atomic_load(i16 noundef 3,
// CHECK: call addrspace(1) i1 @__atomic_compare_exchange(i16 noundef 3,
Callback fetch_add_code(_Atomic(Callback) *p, int offset) {
  return __c11_atomic_fetch_add(p, offset, __ATOMIC_RELAXED);
}
