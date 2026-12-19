// RUN: %clang_cc1 -triple avm -std=c23 -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple avm -x c++ -std=c++20 -fsyntax-only -verify %s

typedef void (*Function)(void);
typedef void *Data;
typedef void __attribute__((address_space(0))) *ExplicitData;
typedef int (*OtherFunction)(int);

void f(void);

void invalid(Function fn, Data data, ExplicitData explicit_data, int *object) {
  (void)(Data)fn; // expected-error {{converts between mismatching address spaces}}
  (void)(Function)data; // expected-error {{converts between mismatching address spaces}}
  (void)(ExplicitData)fn; // expected-error {{converts between mismatching address spaces}}
  (void)(Function)explicit_data; // expected-error {{converts between mismatching address spaces}}
  (void)(int *)f; // expected-error {{converts between mismatching address spaces}}
  (void)(Function)object; // expected-error {{converts between mismatching address spaces}}
#ifdef __cplusplus
  (void)reinterpret_cast<Data>(f); // expected-error {{converts between mismatching address spaces}}
  (void)reinterpret_cast<Function>(data); // expected-error {{converts between mismatching address spaces}}
  (void)Data(fn); // expected-error {{converts between mismatching address spaces}}
#else
  data = fn; // expected-error {{changes address space of pointer}}
  fn = data; // expected-error {{changes address space of pointer}}
  (void)(fn ? fn : data); // expected-error {{non-overlapping address spaces}}
#endif
  (void)(fn == data); // expected-error {{non-overlapping address spaces}}
}

OtherFunction valid(Function fn) { return (OtherFunction)fn; }
Function null_function(void) { return (Function)nullptr; }
#ifndef __cplusplus
Function explicit_null_function(void) { return (Function)(void *)0; }
#endif
