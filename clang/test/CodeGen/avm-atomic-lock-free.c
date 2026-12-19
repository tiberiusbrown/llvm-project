// RUN: %clang_cc1 -triple avm -std=c11 -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple avm -std=c11 -fexperimental-new-constant-interpreter -emit-llvm -o - %s | FileCheck %s

static char bytes[5];

_Static_assert(__atomic_always_lock_free(1, bytes), "");
_Static_assert(__atomic_always_lock_free(2, bytes + 1), "");
_Static_assert(__atomic_always_lock_free(4, (void *)1), "");
_Static_assert(__atomic_is_lock_free(2, bytes + 1), "");
_Static_assert(__atomic_is_lock_free(4, (void *)1), "");
_Static_assert(__c11_atomic_is_lock_free(4), "");
_Static_assert(!__atomic_always_lock_free(0, 0), "");
_Static_assert(!__atomic_always_lock_free(3, 0), "");
_Static_assert(!__atomic_always_lock_free(8, 0), "");

// CHECK-LABEL: define {{.*}} @always_lock_free(
// CHECK: ret i1 true
_Bool always_lock_free(const char *p) { return __atomic_always_lock_free(2, p); }

// CHECK-LABEL: define {{.*}} @is_lock_free(
// CHECK: ret i1 true
_Bool is_lock_free(const char *p) { return __atomic_is_lock_free(4, p); }

extern char *get_pointer(void);

// CHECK-LABEL: define {{.*}} @query_with_pointer_call(
// CHECK: call addrspace(1) ptr @get_pointer()
_Bool query_with_pointer_call(void) {
  return __atomic_is_lock_free(4, get_pointer());
}
