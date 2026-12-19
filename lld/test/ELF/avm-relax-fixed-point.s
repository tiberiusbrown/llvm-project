# RUN: split-file %s %t
# RUN: llvm-mc -triple=avm -filetype=obj %t/short-cascade.s -o %t/short-cascade.o
# RUN: ld.lld -Ttext=0x10000 %t/short-cascade.o -o %t/short-cascade.out
# RUN: llvm-readobj --sections %t/short-cascade.out | FileCheck %s --check-prefix=SHORT-SIZE
# RUN: llvm-objdump -s -j .text %t/short-cascade.out | FileCheck %s --check-prefix=SHORT-BYTES
# RUN: llvm-mc -triple=avm -filetype=obj %t/cond-staged.s -o %t/cond-staged.o
# RUN: ld.lld -Ttext=0x10000 %t/cond-staged.o -o %t/cond-staged.out
# RUN: llvm-readobj --sections %t/cond-staged.out | FileCheck %s --check-prefix=COND-SIZE
# RUN: llvm-objdump -s -j .text %t/cond-staged.out | FileCheck %s --check-prefix=COND-BYTES
# RUN: llvm-mc -triple=avm -filetype=obj %t/chain.s -o %t/chain.o
# RUN: ld.lld -Ttext=0x10000 %t/chain.o -o %t/chain.out
# RUN: llvm-readobj --sections %t/chain.out | FileCheck %s --check-prefix=CHAIN-SIZE
# RUN: llvm-objdump -s -j .text %t/chain.out | FileCheck %s --check-prefix=CHAIN-BYTES
# RUN: llvm-mc -triple=avm -filetype=obj %t/oscillating.s -o %t/oscillating.o
# RUN: ld.lld -Ttext=0x10000 %t/oscillating.o -o %t/oscillating.out
# RUN: llvm-objdump -d %t/oscillating.out | FileCheck %s --check-prefix=OSCILLATING

# A forward jump is initially one byte beyond the direct range after accounting
# for its own shrink. A later direct jump removes two more bytes, making it fit.
# SHORT-SIZE: Name: .text
# SHORT-SIZE: Size: 129
# SHORT-BYTES: 10000 d47ed47c

# This conditional is initially 5 bytes; the following direct jump makes its
# two-byte form fit in the next layout iteration.
# COND-SIZE: Name: .text
# COND-SIZE: Size: 130
# COND-BYTES: 10000 d07fd47d

# The first site depends on both later sites. The final fixed point has three
# direct jumps and no oversized displacement.
# CHAIN-SIZE: Name: .text
# CHAIN-SIZE: Size: 130
# CHAIN-BYTES: 10000 d47fd47d d47b

# The first jump can only use two bytes while the second jump is also short.
# Shrinking the first jump moves the second jump out of its short range.
# Retain the first jump's three-byte form and the second's two-byte form.
# OSCILLATING: 10000: e0 7f 00{{.*}}jmp16{{.*}}<first>
# OSCILLATING-NEXT: 10003: d4 7f{{.*}}jmp8{{.*}}<second>
# OSCILLATING: 00010082 <first>:
# OSCILLATING: 00010084 <second>:

#--- short-cascade.s
.text
jmp target
jmp target
.zero 124
target:
.byte 0

#--- cond-staged.s
.text
breq target
jmp target
.zero 125
target:
.byte 0

#--- chain.s
.text
jmp target
jmp target
jmp target
.zero 123
target:
.byte 0

#--- oscillating.s
.text
jmp first
jmp second
.zero 124
.p2align 1
first:
nop
.p2align 2
second:
ret
