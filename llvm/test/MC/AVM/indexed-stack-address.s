# RUN: split-file %s %t
# RUN: llvm-mc -triple=avm -show-encoding %t/valid.s | FileCheck %s
# RUN: llvm-mc -triple=avm --disassemble -show-encoding < %t/bytes.txt | FileCheck %s
# RUN: not llvm-mc -triple=avm %t/invalid.s 2>&1 | FileCheck %s --check-prefix=ERR
# RUN: not llvm-mc -triple=avm --disassemble < %t/truncated.txt 2>&1 | FileCheck %s --check-prefix=TRUNC

# CHECK: lea.sp r0, r0, 0{{.*}}encoding: [0xed,0x01,0x00]
# CHECK-NEXT: lea.sp r4, r1, 32{{.*}}encoding: [0xed,0x83,0x20]
# CHECK-NEXT: lea.sp r2, r5, 128{{.*}}encoding: [0xed,0x4b,0x80]
# CHECK-NEXT: lea.sp r7, r7, 255{{.*}}encoding: [0xed,0xef,0xff]
# CHECK-NEXT: leasp r0, 32{{.*}}encoding: [0xf0,0x10,0x20]
# CHECK-NEXT: ld8u r4, [r1+32]{{.*}}encoding: [0xed,0x82,0x40]
# CHECK-NEXT: ld16 r7, [r7-32]{{.*}}encoding: [0xed,0xfe,0x00]

# ERR-COUNT-2: error: expected full register r0-r7
# ERR-COUNT-2: error: immediate is out of unsigned 8-bit range
# ERR: error: immediate expression must be fully resolvable
# TRUNC-COUNT-2: warning: invalid instruction encoding

#--- valid.s
lea.sp r0, r0, 0
LEA.SP c0, R1, (16+16)
lea.sp r2, r5, 128
lea.sp r7, r7, 255
leasp r0, 32
ld8u r4, [r1+32]
ld16 r7, [r7-32]

#--- bytes.txt
0xed 0x01 0x00 0xed 0x83 0x20 0xed 0x4b 0x80 0xed 0xef 0xff
0xf0 0x10 0x20 0xed 0x82 0x40 0xed 0xfe 0x00

#--- invalid.s
lea.sp sp, r0, 0
lea.sp r0, q0, 0
lea.sp r0, r0, -1
lea.sp r7, r7, 256
lea.sp r1, r2, symbol

#--- truncated.txt
[0xed 0x01]
[0xed 0xed]
