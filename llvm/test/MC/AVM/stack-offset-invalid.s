# RUN: not llvm-mc -triple=avm %s 2>&1 | FileCheck %s --implicit-check-not=error:

# CHECK: :[[#@LINE+1]]:{{[0-9]+}}: error: immediate is out of unsigned 8-bit range
ldsp8u r4, [sp+256]
# CHECK: :[[#@LINE+1]]:{{[0-9]+}}: error: immediate is out of unsigned 8-bit range
stsp8 [sp+256], r5
# CHECK: :[[#@LINE+1]]:{{[0-9]+}}: error: immediate is out of unsigned 8-bit range
ldsp16 r6, [sp+256]
# CHECK: :[[#@LINE+1]]:{{[0-9]+}}: error: immediate is out of unsigned 8-bit range
stsp16 [sp+256], r7

# CHECK: :[[#@LINE+1]]:1: error: compact stack offset is out of unsigned 4-bit range
ldsp8u c0, [sp+16]
# CHECK: :[[#@LINE+1]]:1: error: compact stack offset is out of unsigned 4-bit range
stsp8 [sp+16], c1
# CHECK: :[[#@LINE+1]]:1: error: compact stack offset is out of unsigned 4-bit range
ldsp16 c2, [sp+16]
# CHECK: :[[#@LINE+1]]:1: error: compact stack offset is out of unsigned 4-bit range
stsp16 [sp+16], C3
