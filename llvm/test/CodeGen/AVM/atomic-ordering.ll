; RUN: llc -mtriple=avm -O0 -print-after=avm-atomic-libcalls -o /dev/null %s 2>&1 | FileCheck %s
; RUN: llc -mtriple=avm -O2 -print-after=avm-atomic-libcalls -o /dev/null %s 2>&1 | FileCheck %s

; The sized runtime helpers take C ABI memory orders in 16-bit ints.
; CHECK-LABEL: @orders(
; CHECK: @__atomic_load_8(ptr %p, i16 5)
; CHECK: @__atomic_store_8(ptr %p, i64 {{.*}}, i16 3)
; CHECK: @__atomic_fetch_add_8(ptr %p, i64 1, i16 2)
; CHECK: @__atomic_compare_exchange_8(ptr %p, ptr {{.*}}, i64 %desired, i16 4, i16 0)
define i1 @orders(ptr %p, i64 %desired) {
  %old = load atomic i64, ptr %p seq_cst, align 1
  store atomic i64 %old, ptr %p release, align 1
  %prev = atomicrmw add ptr %p, i64 1 acquire, align 1
  %result = cmpxchg ptr %p, i64 %prev, i64 %desired acq_rel monotonic, align 1
  %ok = extractvalue { i64, i1 } %result, 1
  ret i1 %ok
}
