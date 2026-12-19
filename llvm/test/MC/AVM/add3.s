# RUN: split-file %s %t
# RUN: llvm-mc -triple=avm -show-encoding %t/valid.s | FileCheck %s
# RUN: llvm-mc -triple=avm --disassemble -show-encoding < %t/bytes.txt | FileCheck %s
# RUN: not llvm-mc -triple=avm %t/invalid.s 2>&1 | FileCheck %s --check-prefix=ERR

# CHECK: add3 r4, r0, r0{{.*}}encoding: [0xf4,0xc0]
# CHECK-NEXT: add3 r5, r1, r2{{.*}}encoding: [0xf4,0xd6]
# CHECK-NEXT: add3 r6, r2, r1{{.*}}encoding: [0xf4,0xe9]
# CHECK-NEXT: add3 r7, r3, r3{{.*}}encoding: [0xf4,0xff]
# CHECK-NEXT: dec16 r7{{.*}}encoding: [0xf4,0xb7]

# ERR: error: expected compact register r4-r7
# ERR-COUNT-3: error: expected cold register r0-r3
# ERR: error: unexpected token after AVM instruction

#--- valid.s
add3 c0, r0, r0
add3 r5, r1, r2
ADD3 R6, r2, R1
add3 r7, r3, r3
dec16 r7

#--- bytes.txt
0xf4 0xc0 0xf4 0xd6 0xf4 0xe9 0xf4 0xff 0xf4 0xb7

#--- invalid.s
add3 r0, r0, r1
add3 r4, r4, r0
add3 r4, r0, r7
add3 r4, q0, r3
add3 r4, r0, r1, r2
