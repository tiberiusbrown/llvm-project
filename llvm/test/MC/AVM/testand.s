# RUN: split-file %s %t
# RUN: llvm-mc -triple=avm -show-encoding %t/valid.s | FileCheck %s --check-prefix=ASM
# RUN: llvm-mc -triple=avm --disassemble -show-encoding < %t/bytes.txt | FileCheck %s --check-prefix=DIS
# RUN: not llvm-mc -triple=avm %t/invalid.s 2>&1 | FileCheck %s --check-prefix=ERR

# ASM: testand8 r1, r2{{.*}}encoding: [0xf9,0x2b]
# ASM-NEXT: testand8 r2, r1{{.*}}encoding: [0xf9,0x2b]
# ASM-NEXT: testand16 r1, r2{{.*}}encoding: [0xf9,0x47]
# ASM-NEXT: testand16 r2, r1{{.*}}encoding: [0xf9,0x47]
# ASM-NEXT: testand8 r7, r0{{.*}}encoding: [0xf9,0x1f]
# ASM-NEXT: testand16 r0, r7{{.*}}encoding: [0xf9,0xe3]
# ASM-NEXT: testand16 r7, r7{{.*}}encoding: [0xf9,0xff]
# ASM-NEXT: tst8 r2{{.*}}encoding: [0xf4,0xa2]
# ASM-NEXT: tst8 r7{{.*}}encoding: [0x8f]

# DIS: testand8 r1, r2{{.*}}encoding: [0xf9,0x2b]
# DIS-NEXT: testand16 r2, r1{{.*}}encoding: [0xf9,0x47]
# DIS-NEXT: testand8 r0, r7{{.*}}encoding: [0xf9,0x1f]
# DIS-NEXT: testand16 r7, r0{{.*}}encoding: [0xf9,0xe3]
# DIS-NEXT: testand16 r7, r7{{.*}}encoding: [0xf9,0xff]
# DIS-NEXT: testand16 r0, r0{{.*}}encoding: [0xf9,0x03]
# DIS-NEXT: nop{{.*}}encoding: [0x00]

# ERR-COUNT-3: error: expected full register r0-r7
# ERR: error: unexpected token after AVM instruction

#--- valid.s
testand8 r1, r2
testand8 r2, r1
testand16 r1, r2
TestAnd16 r2, r1
testand8 r7, r0
testand16 r0, r7
testand16 c3, r7
testand8 r2, r2
testand8 c3, r7

#--- bytes.txt
0xf9 0x2b 0xf9 0x47 0xf9 0x1f 0xf9 0xe3 0xf9 0xff 0xf9 0x03 0x00

#--- invalid.s
testand8 q0, r1
testand16 r1, sp
testand8 cc, r7
testand16 r0, r1, r2
