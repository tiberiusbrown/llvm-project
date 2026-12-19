# RUN: split-file %s %t.src
# RUN: llvm-mc -triple=avm -filetype=obj %t.src/internal.s -o %t.o
# RUN: ld.lld %t.o -o %t
# RUN: llvm-objdump -s -j .text %t | FileCheck %s
# RUN: ld.lld --no-relax %t.o -o %t.long
# RUN: llvm-objdump -s -j .text %t.long | FileCheck %s --check-prefix=LONG
# RUN: ld.lld --emit-relocs %t.o -o %t.emit
# RUN: llvm-objdump -s -j .text %t.emit | FileCheck %s --check-prefix=LONG
# RUN: llvm-readobj -r %t.emit | FileCheck %s --check-prefix=RELOCS
# RUN: ld.lld -r %t.o -o %t.partial
# RUN: ld.lld %t.partial -o %t.relinked
# RUN: llvm-objdump -s -j .text %t.relinked | FileCheck %s
# RUN: llvm-mc -triple=avm -filetype=obj %t.src/first.s -o %t.first.o
# RUN: llvm-mc -triple=avm -filetype=obj %t.src/last.s -o %t.last.o
# RUN: ld.lld -r %t.first.o %t.last.o -o %t.partial
# RUN: ld.lld --gc-sections %t.partial -o %t.relinked
# RUN: llvm-objdump -d -j .text %t.relinked | FileCheck %s --check-prefix=PARTIAL
# RUN: llvm-mc -triple=avm -filetype=obj %t.src/preferred.s -o %t.pref.o
# RUN: ld.lld %t.pref.o -o %t.pref
# RUN: llvm-objdump -d -j .text %t.pref | FileCheck %s --check-prefix=PARTIAL

# The first call shrinks and needs more fill. The first .p2align 2 has no
# padding in the object, but needs two bytes in the relaxed section. The
# maximum skip suppresses the second .p2align 2 after its jump shrinks.
# The third .p2align 2 needs less fill after relaxation.
# CHECK: Contents of section .text:
# CHECK-NEXT: 0100 d50e3131 31313131 31313131 31313131
# CHECK-NEXT: 0110 d4022222 d400ef44 ef
# LONG: Contents of section .text:
# LONG-NEXT: 0100 e3100100 31313131 31313131 31313131
# LONG-NEXT: 0110 e2140100 e2180100 ef444444 ef
# RELOCS: R_AVM_ALIGN
# RELOCS: R_AVM_ALIGN_FILL
# PARTIAL: 100: d4 0e{{.*}}jmp8
# PARTIAL: 00000110 <aligned>:
# PARTIAL-NOT: <dead>:

#--- internal.s
.text
.globl _start
_start:
  call .Laligned
.p2align 4, 0x31
.Laligned:
  jmp .Lzero
.p2align 2, 0x22
.Lzero:
  jmp .Llimited
.p2align 2, 0x33, 1
.Llimited:
  ret
.p2align 2, 0x44
  ret

#--- first.s
.text
.globl _start
_start:
  jmp aligned

#--- last.s
.text
.p2align 4
.globl aligned
aligned:
  ret
.section .dead,"ax",@progbits
.p2align 4
dead:
  ret

#--- preferred.s
.text
.globl _start
_start:
  jmp aligned
.prefalign 4, .Lend, nop
aligned:
  .zero 16
.Lend:
  ret
