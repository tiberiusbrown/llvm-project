# RUN: llvm-mc -triple=avm -filetype=obj %s -o %t.o
# RUN: llvm-objdump -s -j .text -j .rodata %t.o | FileCheck %s

# CHECK: Contents of section .text:
# CHECK-NEXT: 0000 c012f000 abc45634
# CHECK: Contents of section .rodata:
# CHECK-NEXT: 0000 12563456 3412

.text
ldi8 r4, %hi8(0x123456)
ldi8 r0, %hi8(0xabcdef)
ldi16 r4, %lo16(0x123456)

.section .rodata,"a",@progbits
.byte %hi8(0x123456)
.short %lo16(0x123456)
.progptr %prog24(0x123456)
