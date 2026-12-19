// RUN: %clang_cc1 -triple avm -ffreestanding -Wformat=2 -fsyntax-only -verify %s
// RUN: %clang_cc1 -triple avm -ffreestanding -Wformat=2 -fsyntax-only -x c++ -verify %s

typedef const char __attribute__((address_space(1))) *flash;
void formats(char *buf, const char *s, flash fs, void (*fn)(void), int *n) {
  __avm_snprintf(buf, 32, "%% %S %s %P %P %p %n", fs, s, fs, fn, s, n);
  __avm_debug_printf("%*.*lld %#w32x %wf8B %lc %ls %Lf", 4, 2, 1LL, 1UL, 1, 65,
                     (const unsigned char *)s, 2.0L);
  __avm_draw_textf(0, 0, "%+08.3f %zu", 1.0, 1U);
  __avm_snprintf(buf, 32, "%S %d", s, 42); // expected-warning {{format specifies type}}
  __avm_snprintf(buf, 32, "%P %u"); // expected-warning {{more '%' conversions than data arguments}}
  __avm_debug_printf("%s", fs); // expected-warning {{format specifies type}}
  __avm_debug_printf("%llu", 1UL); // expected-warning {{format specifies type}}
  __avm_debug_printf("%hn", fs); // expected-warning {{format specifies type}}
  __avm_debug_printf("%*s", 1L, s); // expected-warning {{format specifies type}}
  __avm_debug_printf("%w12d", 1); // expected-warning {{invalid conversion specifier}}
  __avm_debug_printf("%d", 1, 2); // expected-warning {{data argument not used}}
  __avm_debug_printf_P(__builtin_avm_flash_string("%P"), s); // expected-warning {{format specifies type}}
}
