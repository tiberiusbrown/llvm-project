# RUN: split-file %s %t
# RUN: llvm-mc -triple=avm -show-encoding %t/valid.s | FileCheck %s
# RUN: llvm-mc -triple=avm --disassemble -show-encoding < %t/bytes.txt | FileCheck %s
# RUN: not llvm-mc -triple=avm %t/invalid.s 2>&1 | FileCheck %s --check-prefix=ERR
# RUN: not llvm-mc -triple=avm --disassemble < %t/truncated.txt 2>&1 | FileCheck %s --check-prefix=TRUNC

# CHECK: ldsp32 q0, [sp+0]{{.*}}encoding: [0xf0,0x78,0x00]
# CHECK-NEXT: ldsp32 q1, [sp+1]{{.*}}encoding: [0xf0,0x79,0x01]
# CHECK-NEXT: ldsp32 q2, [sp+32]{{.*}}encoding: [0xf0,0x7a,0x20]
# CHECK-NEXT: ldsp32 q3, [sp+255]{{.*}}encoding: [0xf0,0x7b,0xff]
# CHECK-NEXT: stsp32 [sp+255], q0{{.*}}encoding: [0xf0,0x7c,0xff]
# CHECK-NEXT: stsp32 [sp+32], q1{{.*}}encoding: [0xf0,0x7d,0x20]
# CHECK-NEXT: stsp32 [sp+1], q2{{.*}}encoding: [0xf0,0x7e,0x01]
# CHECK-NEXT: stsp32 [sp+0], q3{{.*}}encoding: [0xf0,0x7f,0x00]
# CHECK-NEXT: nop{{.*}}encoding: [0x00]

# ERR-COUNT-2: error: expected program pair q0-q3
# ERR-COUNT-2: error: immediate is out of unsigned 8-bit range
# ERR: error: immediate expression must be fully resolvable
# TRUNC-COUNT-2: warning: invalid instruction encoding

#--- valid.s
ldsp32 q0, [sp+0]
LDSP32 Q1, [SP+1]
ldsp32 q2, [sp+0x20]
ldsp32 q3, [sp+255]
stsp32 [sp+255], q0
stsp32 [sp+(16+16)], q1
stsp32 [sp+1], q2
stsp32 [sp+0], q3
nop

#--- bytes.txt
0xf0 0x78 0x00 0xf0 0x79 0x01 0xf0 0x7a 0x20 0xf0 0x7b 0xff
0xf0 0x7c 0xff 0xf0 0x7d 0x20 0xf0 0x7e 0x01 0xf0 0x7f 0x00 0x00

#--- invalid.s
ldsp32 r4, [sp+0]
stsp32 [sp+0], q4
ldsp32 q0, [sp+(-1)]
stsp32 [sp+256], q1
ldsp32 q2, [sp+symbol]

#--- truncated.txt
[0xf0 0x78]
[0xf0 0x7f]
