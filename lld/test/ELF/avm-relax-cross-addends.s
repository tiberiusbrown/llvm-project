# RUN: llvm-mc -triple=avm -filetype=obj %s -o %t.o
# RUN: ld.lld %t.o -o %t
# RUN: llvm-objdump -s -j .text -j .rodata -j .debug_addr %t | FileCheck %s

# CHECK: Contents of section .text:
# CHECK-NEXT: 0100 d500d401 efefd400 d4fb
# CHECK: Contents of section .rodata:
# CHECK-NEXT: 010a 02010004 01000501 00080100 050100
# CHECK: Contents of section .debug_addr:
# CHECK-NEXT: 0000 10000000 05000300 02010004 01000501
# CHECK-NEXT: 0010 00080100

.text
.globl _start
_start:
  call .Ltarget
.Ltarget:
  jmp8 .Lthere
.Lhere:
  ret
.Lthere:
  ret

.section .text.other,"ax",@progbits
  jmp .Lother
.Lother:
  jmp8 .Lthere

.section .rodata.refs,"a",@progbits
  .progptr .Ltarget
  .progptr .Lhere
  .progptr .Lthere
  .progptr .Lother
  .progptr _start + 7

.section .debug_addr,"",@progbits
  .long 16
  .short 5
  .byte 3, 0
  .3byte .Ltarget
  .3byte .Lhere
  .3byte .Lthere
  .3byte .Lother
