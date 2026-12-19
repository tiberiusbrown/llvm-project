# RUN: split-file %s %t
# RUN: llvm-mc -triple=avm -filetype=obj %t/branches.s -o %t.o
# RUN: not ld.lld -T %t/layout.ld %t.o -o %t.out 2>&1 | FileCheck %s

# CHECK-DAG: AVM relocation R_AVM_PCREL8 against symbol '{{.*}}' requires a program-space symbol
# CHECK-DAG: AVM relocation R_AVM_PCREL16 against symbol '{{.*}}' requires a program-space symbol

#--- branches.s
.text
.globl _start
_start:
  jmp8 data
  jmp16 data
.data
.globl data
data:
  .byte 0x48

#--- layout.ld
SECTIONS {
  .text 0x110 : { *(.text) }
  .data 0x100 : { *(.data) }
}
