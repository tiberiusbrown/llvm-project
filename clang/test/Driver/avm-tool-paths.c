// The linker and image packer are found beside the driver without PATH.
// UNSUPPORTED: system-windows

// RUN: rm -rf %t && mkdir -p %t/bin
// RUN: touch %t/input.o %t/bin/avm-ld %t/bin/avm-image
// RUN: chmod +x %t/bin/avm-ld %t/bin/avm-image
// RUN: env PATH= %clang -### --target=avm -ccc-install-dir %t/bin %t/input.o 2>&1 \
// RUN:   | FileCheck %s -DBIN=%t/bin

// CHECK: "[[BIN]]/avm-ld"
// CHECK: "[[BIN]]/avm-image"
