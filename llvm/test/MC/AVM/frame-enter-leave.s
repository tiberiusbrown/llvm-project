# RUN: split-file %s %t
# RUN: llvm-mc -triple=avm -show-encoding %t/valid.s | FileCheck %s
# RUN: llvm-mc -triple=avm --disassemble -show-encoding < %t/bytes.txt | FileCheck %s
# RUN: not llvm-mc -triple=avm %t/invalid.s 2>&1 | FileCheck %s --check-prefix=ERR
# RUN: not llvm-mc -triple=avm --disassemble < %t/truncated.txt 2>&1 | FileCheck %s --check-prefix=TRUNC

# CHECK: enter 0{{.*}}encoding: [0xf0,0x6e,0x00]
# CHECK-NEXT: leave 254{{.*}}encoding: [0xf0,0x6f,0xfe]
# CHECK-NEXT: enter 255{{.*}}encoding: [0xf0,0x6e,0xff]
# CHECK-NEXT: leave 0{{.*}}encoding: [0xf0,0x6f,0x00]
# CHECK-NEXT: ret{{.*}}encoding: [0xef]

# ERR-COUNT-2: error: immediate is out of unsigned 8-bit range
# ERR: error: immediate expression must be fully resolvable
# ERR: error: unexpected token after AVM instruction
# TRUNC-COUNT-2: warning: invalid instruction encoding

#--- valid.s
enter 0
LEAVE (255-1)
enter 255
leave 0
ret

#--- bytes.txt
0xf0 0x6e 0x00 0xf0 0x6f 0xfe 0xf0 0x6e 0xff 0xf0 0x6f 0x00 0xef

#--- invalid.s
enter -1
leave 256
enter symbol
leave 1, 2

#--- truncated.txt
[0xf0 0x6e]
[0xf0 0x6f]
