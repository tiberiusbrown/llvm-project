# RUN: llvm-mc -triple=avm-unknown-arduboyfx -filetype=obj %s -o %t.o
# RUN: llvm-readobj --relocations %t.o | FileCheck %s

.text
.globl symbol
ldm8u r0, [symbol]
ldm8u r1, [symbol+1]
ldm8u r2, [symbol-1]
stm8 [symbol], r3
stm8 [symbol+1], r4
stm8 [symbol-1], r5
ldm16 r6, [symbol]
ldm16 r7, [symbol+1]
ldm16 r0, [symbol-1]
stm16 [symbol], r1
stm16 [symbol+1], r2
stm16 [symbol-1], r3
local_symbol:
ldm8u r4, [local_symbol]
.globl global_symbol
global_symbol:
stm8 [global_symbol], r5

# CHECK: 0x0 R_AVM_RELAX_DATA16 symbol 0x0
# CHECK: 0x4 R_AVM_RELAX_DATA16 symbol 0x1
# CHECK: 0x8 R_AVM_RELAX_DATA16 symbol 0xFFFFFFFF
# CHECK: 0xC R_AVM_RELAX_DATA16 symbol 0x0
# CHECK: 0x10 R_AVM_RELAX_DATA16 symbol 0x1
# CHECK: 0x14 R_AVM_RELAX_DATA16 symbol 0xFFFFFFFF
# CHECK: 0x18 R_AVM_RELAX_DATA16 symbol 0x0
# CHECK: 0x1C R_AVM_RELAX_DATA16 symbol 0x1
# CHECK: 0x20 R_AVM_RELAX_DATA16 symbol 0xFFFFFFFF
# CHECK: 0x24 R_AVM_RELAX_DATA16 symbol 0x0
# CHECK: 0x28 R_AVM_RELAX_DATA16 symbol 0x1
# CHECK: 0x2C R_AVM_RELAX_DATA16 symbol 0xFFFFFFFF
# CHECK: 0x30 R_AVM_RELAX_DATA16 .text 0x30
# CHECK: 0x34 R_AVM_RELAX_DATA16 global_symbol 0x0
