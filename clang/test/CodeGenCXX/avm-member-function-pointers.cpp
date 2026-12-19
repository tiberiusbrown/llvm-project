// RUN: %clang_cc1 -triple avm -std=c++20 -emit-llvm -o - %s | FileCheck %s

struct Base {
  int nonvirtual();
  virtual int first();
  virtual int second();
  virtual int third();
};
struct First {
  virtual int first();
};
struct Derived : First, Base {
  int extra;
};

static_assert(sizeof(int (Base::*)()) == 5);
static_assert(sizeof(int Base::*) == 2);

// CHECK: @nonvirtual = {{.*}}global { i24, i16 } { i24 ptrtoint (ptr addrspace(1) @_ZN4Base10nonvirtualEv to i24), i16 0 }
int (Base::*nonvirtual)() = &Base::nonvirtual;

// CHECK: @first_member = {{.*}}global { i24, i16 } { i24 1, i16 0 }
// CHECK: @second_member = {{.*}}global { i24, i16 } { i24 3, i16 0 }
// CHECK: @third_member = {{.*}}global { i24, i16 } { i24 5, i16 0 }
int (Base::*first_member)() = &Base::first;
int (Base::*second_member)() = &Base::second;
int (Base::*third_member)() = &Base::third;

// CHECK: @adjusted_member = {{.*}}global { i24, i16 } { i24 3, i16 3 }
int (Derived::*adjusted_member)() = &Base::second;

// CHECK: @null_member = {{.*}}global { i24, i16 } zeroinitializer
int (Base::*null_member)() = nullptr;

int invoke(Base *object, int (Base::*member)()) {
  // CHECK-LABEL: define {{.*}} @_Z6invokeP4BaseMS_FivE(
  // CHECK: %memptr.adj = extractvalue { i24, i16 } {{.*}}, 1
  // CHECK: getelementptr inbounds i8, ptr {{.*}}, i16 %memptr.adj
  // CHECK: %memptr.ptr = extractvalue { i24, i16 } {{.*}}, 0
  // CHECK: and i24 %memptr.ptr, 1
  // CHECK: [[INDEX:%.*]] = lshr i24 %memptr.ptr, 1
  // CHECK: [[OFFSET:%.*]] = mul i24 [[INDEX]], 3
  // CHECK: getelementptr i8, ptr addrspace(1) {{.*}}, i24 [[OFFSET]]
  // CHECK: %memptr.nonvirtualfn = inttoptr i24 %memptr.ptr to ptr addrspace(1)
  return (object->*member)();
}

int (Derived::*convert(int (Base::*member)()))() {
  // CHECK-LABEL: define {{.*}} @_Z7convertM4BaseFivE(
  // CHECK: [[ADJ:%.*]] = extractvalue { i24, i16 } {{.*}}, 1
  // CHECK: [[NEW_ADJ:%.*]] = add nsw i16 [[ADJ]], 3
  // CHECK: insertvalue { i24, i16 } {{.*}}, i16 [[NEW_ADJ]], 1
  return member;
}
