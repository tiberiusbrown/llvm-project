# RUN: llvm-mc -triple=avm -filetype=obj %s -o %t.o
# RUN: llvm-readobj -r %t.o | FileCheck %s

jmp16 forward
.byte 0
forward:
back:
.byte 0
call16 back
.zero 32760
jmp16 far_forward
.zero 32767
far_forward:
low:
.zero 32765
call16 low

# Symbolic targets remain relocatable when an intervening instruction shrinks.
# CHECK: 0x1 R_AVM_PCREL16 .text 0x4
# CHECK-NEXT: 0x6 R_AVM_PCREL16 .text 0x4
# CHECK-NEXT: 0x8001 R_AVM_PCREL16 .text 0x10002
# CHECK-NEXT: 0x18000 R_AVM_PCREL16 .text 0x10002
