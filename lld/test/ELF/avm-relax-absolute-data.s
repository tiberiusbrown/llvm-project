# RUN: llvm-mc -triple=avm -filetype=obj %s -o %t.o
# RUN: ld.lld %t.o -o %t
# RUN: llvm-objdump -d %t | FileCheck %s --check-prefix=RELAXED
# RUN: ld.lld --no-relax %t.o -o %t.long
# RUN: llvm-objdump -d %t.long | FileCheck %s --check-prefix=FULL
# RUN: ld.lld --emit-relocs %t.o -o %t.emit
# RUN: llvm-objdump -d %t.emit | FileCheck %s --check-prefix=FULL
# RUN: llvm-readobj -r %t.emit | FileCheck %s --check-prefix=RELOC
# RUN: ld.lld -r %t.o -o %t.partial
# RUN: ld.lld %t.partial -o %t.relinked
# RUN: llvm-objdump -d %t.relinked | FileCheck %s --check-prefix=RELAXED

# RELAXED: d4 0a
# RELAXED-NEXT: f0 90 00{{.*}}ldm8u
# RELAXED-NEXT: f0 a1 00{{.*}}stm8
# RELAXED-NEXT: f0 ce ff{{.*}}ldm16
# RELAXED-NEXT: 00{{.*}}nop
# RELAXED-NEXT: f0 ff ff{{.*}}stm16
# RELAXED-NEXT: f0 40 ff 00{{.*}}ldm8u
# RELAXED-NEXT: f0 49 00 05{{.*}}stm8
# RELAXED-NEXT: f0 52 00 0b{{.*}}ldm16

# FULL: d4 0d
# FULL-NEXT: f0 44 00 01{{.*}}ldm8u
# FULL-NEXT: f0 48 00 02{{.*}}stm8
# FULL-NEXT: f0 53 ff 03{{.*}}ldm16
# FULL-NEXT: 00{{.*}}nop
# FULL-NEXT: f0 5f ff 04{{.*}}stm16
# FULL-NEXT: f0 40 ff 00{{.*}}ldm8u
# FULL-NEXT: f0 49 00 05{{.*}}stm8
# FULL-NEXT: f0 52 00 0b{{.*}}ldm16

# RELOC: R_AVM_PCREL8
# RELOC: R_AVM_RELAX_DATA16

.text
.globl _start
_start:
  jmp8 .Lafter
  ldm8u r4, [value]
  stm8 [value+0x100], r0
  ldm16 r3, [value+0x2ff]
  nop
.Lafter:
  stm16 [value+0x3ff], r7
  ldm8u r0, [value-1]
  stm8 [value+0x400], r1
  ldm16 r2, [immutable]
  ret

.data
value:
  .byte 0

.section .flash,"a"
immutable:
  .short 0xa55a
