# RUN: llvm-mc -triple=avm --disassemble -show-encoding < %S/Inputs/f1-unary-sp.txt | FileCheck %s

# CHECK: zext8 r0
# CHECK: zext8 r1
# CHECK: zext8 r2
# CHECK: zext8 r3
# CHECK: zext8 r4{{.*}}encoding: [0xf1,0x74]
# CHECK: zext8 r5{{.*}}encoding: [0xf1,0x75]
# CHECK: zext8 r6{{.*}}encoding: [0xf1,0x76]
# CHECK: zext8 r7{{.*}}encoding: [0xf1,0x77]
# CHECK: swap8 r0
# CHECK: swap8 r1
# CHECK: swap8 r2
# CHECK: swap8 r3
# CHECK: swap8 r4
# CHECK: swap8 r5
# CHECK: swap8 r6
# CHECK: swap8 r7
# CHECK: getsp r0
# CHECK: getsp r1
# CHECK: getsp r2
# CHECK: getsp r3
# CHECK: getsp r4
# CHECK: getsp r5
# CHECK: getsp r6
# CHECK: getsp r7
# CHECK: setsp r0
# CHECK: setsp r1
# CHECK: setsp r2
# CHECK: setsp r3
# CHECK: setsp r4
# CHECK: setsp r5
# CHECK: setsp r6
# CHECK: setsp r7
