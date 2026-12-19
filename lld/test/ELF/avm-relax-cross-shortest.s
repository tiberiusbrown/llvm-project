# RUN: split-file %s %t
# RUN: llvm-mc -triple=avm -filetype=obj %t/adjacent.s -o %t.o
# RUN: ld.lld %t.o -o %t.out
# RUN: llvm-objdump -d %t.out | FileCheck %s --check-prefix=ADJACENT
# RUN: llvm-mc -triple=avm -filetype=obj %t/aligned.s -o %t.o
# RUN: ld.lld %t.o -o %t.out
# RUN: llvm-objdump -d %t.out | FileCheck %s --check-prefix=ALIGNED

# ADJACENT: 100: d4 7f{{.*}}jmp8
# ADJACENT: 00000181 <target>:
# ADJACENT: 182: e0 ff 7f{{.*}}jmp16
# ADJACENT: 00008184 <target16>:

# The inter-section alignment absorbs the candidate's shrinkage here.
# ALIGNED: 100: e0 81 00{{.*}}jmp16
# ALIGNED: 00000184 <target>:

#--- adjacent.s
.section .text.start,"ax",@progbits
.globl _start
_start:
  jmp target
  .zero 127
.section .text.target,"ax",@progbits
target:
  ret
.section .text.source16,"ax",@progbits
  jmp target16
  .zero 32767
.section .text.target16,"ax",@progbits
target16:
  ret

#--- aligned.s
.section .text.start,"ax",@progbits
.globl _start
_start:
  jmp target
  .zero 127
.section .text.target,"ax",@progbits
.p2align 2
target:
  ret
