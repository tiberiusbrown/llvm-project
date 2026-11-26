# RUN: llvm-mc -triple=avm -filetype=obj %s -o %t.o
# RUN: llvm-readobj -r %t.o | FileCheck %s

.text
breq8 forward
.byte 0
forward:
jmp8 backward
.byte 0
backward:
brne8 forward

# Symbolic targets remain relocatable when an intervening instruction shrinks.
# CHECK: 0x1 R_AVM_PCREL8 .text 0x3
# CHECK-NEXT: 0x4 R_AVM_PCREL8 .text 0x6
# CHECK-NEXT: 0x7 R_AVM_PCREL8 .text 0x3
