// RUN: %clang -### --target=avm -c %s 2>&1 | FileCheck %s --check-prefix=DEFAULT
// RUN: %clang -### --target=avm -mcpu=avm1 -c %s 2>&1 | FileCheck %s --check-prefix=MCpu
// Hosted by default, so main has its standard meaning.
// RUN: %clang -### --target=avm -c %s 2>&1 | FileCheck %s --check-prefix=HOSTED
// HOSTED-NOT: "-ffreestanding"
// RUN: %clang -### --target=avm -ffreestanding -c %s 2>&1 | FileCheck %s --check-prefix=FREESTANDING
// FREESTANDING: "-ffreestanding"
// RUN: %clang -### --target=avm -mtune=avm-interpreter-32u4-v1 -c %s 2>&1 | FileCheck %s --check-prefix=MTune
// RUN: %clang -### --target=avm %s 2>&1 | FileCheck %s --check-prefix=LINK
// RUN: not %clang --target=avm -mtune=unknown-avm-tune -c %s -o %t.o 2>&1 | FileCheck %s --check-prefix=INVALID
// RUN: %clang -### --target=avm -g -c %s 2>&1 | FileCheck %s --check-prefix=DEBUG
// RUN: %clang -### --target=avm -g -gdwarf-5 -c %s 2>&1 | FileCheck %s --check-prefix=DWARF5
// RUN: %clang -### --target=avm -flto=full -c %s 2>&1 | FileCheck %s --check-prefix=FULL-LTO
// RUN: %clang -### --target=avm -flto=full -c %s 2>&1 | FileCheck %s --check-prefix=VTABLES
// RUN: %clang -### --target=avm -flto=full -fno-whole-program-vtables -c %s 2>&1 | FileCheck %s --check-prefix=NO-VTABLES
// RUN: %clang -### --target=avm -c %s 2>&1 | FileCheck %s --check-prefix=NO-VTABLES
// RUN: %clang -### --target=avm -flto=thin -c %s 2>&1 | FileCheck %s --check-prefix=NO-VTABLES
//
// RUN: mkdir -p %t.sysroot/lib
// RUN: touch %t.sysroot/lib/crt0.o %t.sysroot/lib/crt0.lto.o
// RUN: touch %t.sysroot/lib/crt0_sketch.o %t.sysroot/lib/crt0_sketch.lto.o
// RUN: touch %t.sysroot/lib/crt0_test.o %t.sysroot/lib/crt0_test.lto.o
// RUN: touch %t.o
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o 2>&1 | FileCheck %s --check-prefixes=CRT,NATIVE
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto 2>&1 | FileCheck %s --check-prefixes=CRT,FULL
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto=full 2>&1 | FileCheck %s --check-prefixes=CRT,FULL
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto=thin 2>&1 | FileCheck %s --check-prefixes=CRT,NATIVE
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto=full -fno-lto 2>&1 | FileCheck %s --check-prefixes=CRT,NATIVE
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -fno-lto -flto=full 2>&1 | FileCheck %s --check-prefixes=CRT,FULL
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto=full -flto=thin 2>&1 | FileCheck %s --check-prefixes=CRT,NATIVE
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto=thin -flto=full 2>&1 | FileCheck %s --check-prefixes=CRT,FULL
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto --avm-startup=crt0.o 2>&1 | FileCheck %s --check-prefixes=CRT,FULL
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto --avm-startup=crt0_sketch.o 2>&1 | FileCheck %s --check-prefixes=CRT,SKETCH
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto --avm-startup=crt0_test.o 2>&1 | FileCheck %s --check-prefixes=CRT,TEST
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto=thin --avm-startup=crt0_sketch.o 2>&1 | FileCheck %s --check-prefixes=CRT,NATIVE-SKETCH
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o --avm-startup=crt0_test.o 2>&1 | FileCheck %s --check-prefixes=CRT,NATIVE-TEST
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o --avm-startup=crt0.lto.o 2>&1 | FileCheck %s --check-prefixes=CRT,FULL
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto=thin --avm-startup=crt0_sketch.lto.o 2>&1 | FileCheck %s --check-prefixes=CRT,SKETCH
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -fno-lto --avm-startup=crt0_test.lto.o 2>&1 | FileCheck %s --check-prefixes=CRT,TEST
// RUN: %clang -### --target=avm %t.o -flto --avm-startup=/custom/crt0.o 2>&1 | FileCheck %s --check-prefixes=CRT,PATH
// RUN: %clang -### --target=avm %t.o -flto --avm-startup=custom_startup.o 2>&1 | FileCheck %s --check-prefixes=CRT,CUSTOM
// RUN: %clang -### --target=avm %t.o -flto --avm-startup=none 2>&1 | FileCheck %s --check-prefixes=CRT,LIBS --implicit-check-not=crt0
// RUN: %clang -### --target=avm %t.o -flto -nostartfiles 2>&1 | FileCheck %s --check-prefixes=CRT,LIBS --implicit-check-not=crt0
// RUN: %clang -### --target=avm %t.o -flto -nostdlib --avm-no-image --avm-entry=other -Wl,--lto-O0 2>&1 | FileCheck %s --check-prefix=NOSTDLIB --implicit-check-not=crt0 --implicit-check-not=-lavm --implicit-check-not=avm-image
// RUN: %clang -### --target=avm --sysroot=%t.sysroot %t.o -flto -nodefaultlibs 2>&1 | FileCheck %s --check-prefixes=CRT,FULL --implicit-check-not=-lavm
// RUN: mkdir -p %t.missing/lib
// RUN: touch %t.missing/lib/crt0.o
// RUN: %clang -### --target=avm --sysroot=%t.missing %t.o -flto 2>&1 | FileCheck %s --check-prefixes=CRT,MISSING

// DEFAULT: "-target-cpu" "avm1"
// DEFAULT: "-tune-cpu" "avm-interpreter-32u4-v1"
// MCpu: "-target-cpu" "avm1"
// MCpu: "-tune-cpu" "avm-interpreter-32u4-v1"
// MTune: "-target-cpu" "avm1"
// MTune: "-tune-cpu" "avm-interpreter-32u4-v1"
// LINK: avm-ld
// LINK: avm-image
// INVALID: error: unknown target CPU 'unknown-avm-tune'
// DEBUG: "-debug-info-kind=constructor" "-dwarf-version=4"
// DWARF5: "-debug-info-kind=constructor" "-dwarf-version=5"
// FULL-LTO: "-emit-llvm-bc" "-flto=full"
// VTABLES: "-fwhole-program-vtables"
// NO-VTABLES-NOT: "-fwhole-program-vtables"

// Check the startup argument immediately after the output filename and the
// application object immediately after it, followed by options or libraries.
// CRT: avm-ld{{[^"]*}}" "-flavor" "gnu" "--entry=_start" "--gc-sections" "-o" "{{[^"]+}}"
// NATIVE-SAME: {{^}} "{{[^"]+}}.sysroot{{[/\\]+}}lib{{[/\\]+}}crt0.o" "{{[^"]+}}.o"
// FULL-SAME: {{^}} "{{[^"]+}}.sysroot{{[/\\]+}}lib{{[/\\]+}}crt0.lto.o" "{{[^"]+}}.o"
// SKETCH-SAME: {{^}} "{{[^"]+}}.sysroot{{[/\\]+}}lib{{[/\\]+}}crt0_sketch.lto.o" "{{[^"]+}}.o"
// TEST-SAME: {{^}} "{{[^"]+}}.sysroot{{[/\\]+}}lib{{[/\\]+}}crt0_test.lto.o" "{{[^"]+}}.o"
// NATIVE-SKETCH-SAME: {{^}} "{{[^"]+}}.sysroot{{[/\\]+}}lib{{[/\\]+}}crt0_sketch.o" "{{[^"]+}}.o"
// NATIVE-TEST-SAME: {{^}} "{{[^"]+}}.sysroot{{[/\\]+}}lib{{[/\\]+}}crt0_test.o" "{{[^"]+}}.o"
// PATH-SAME: {{^}} "/custom/crt0.o" "{{[^"]+}}.o"
// CUSTOM-SAME: {{^}} "custom_startup.o" "{{[^"]+}}.o"
// MISSING-SAME: {{^}} "{{[^"]+}}.missing{{[/\\]+}}lib{{[/\\]+}}crt0.lto.o" "{{[^"]+}}.o"
// LIBS-SAME: {{^}} "{{[^"]+}}.o" {{.*}}"-lavm" "-lavm-builtins"
// CRT-NOT: {{crt0(_sketch|_test)?(\.lto)?\.o"}}
// NOSTDLIB: avm-ld{{[^"]*}}" "-flavor" "gnu" "--entry=other" "--gc-sections"
// NOSTDLIB-SAME: "--lto-O0"
