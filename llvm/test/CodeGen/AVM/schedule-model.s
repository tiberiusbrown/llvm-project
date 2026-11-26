# RUN: llvm-mca -mtriple=avm -mcpu=avm1 -mattr=+v1 -iterations=1 \
# RUN:   -all-views=0 -summary-view -instruction-info < %s | FileCheck %s

# The AVM interpreter executes on one serial resource. This sequence covers
# compact, full, dense, displaced, program-memory, branch, divide, floating,
# CSET, and system-service schedule classes. Its measured costs sum to 1457 cycles.

add r4, r5
add r0, r1
mov32 q0, q1
cset.eq r0
cset.ne r1
cset.ult r2
cset.uge r3
cset.slt r4
cset.sge r5
ld16 r4, [r5]
ld16 r0, [r5]
ld16 r4, [r0]
st16 [r0], r4
ldp8u r4, [q2]
ldm8u r0, [256]
stm8 [257], r1
ldm16 r3, [1023]
stm16 [1024], r7
breq8 0
udiv16 r4, r5
fadd
sys debug_putc

# CHECK:      Instructions:      22
# CHECK:      Block RThroughput: 1457.0
# CHECK:      Instruction Info:
# CHECK:      1      17    17.00                       add r4, r5
# CHECK-NEXT: 1      36    36.00                       add r0, r1
# CHECK-NEXT: 1      36    36.00                       mov32 q0, q1
# CHECK-NEXT: 1      41    41.00                       cset.eq r0
# CHECK-NEXT: 1      41    41.00                       cset.ne r1
# CHECK-NEXT: 1      41    41.00                       cset.ult r2
# CHECK-NEXT: 1      41    41.00                       cset.uge r3
# CHECK-NEXT: 1      41    41.00                       cset.slt r4
# CHECK-NEXT: 1      41    41.00                       cset.sge r5
# CHECK-NEXT: 1      21    21.00   *                   ld16 r4, [r5]
# CHECK-NEXT: 1      44    44.00   *                   ld16 r0, [r5]
# CHECK-NEXT: 1      57    57.00   *                   ld16 r4, [r0+0]
# CHECK-NEXT: 1      55    55.00          *            st16 [r0+0], r4
# CHECK-NEXT: 1      281   281.00  *                   ldp8u r4, [q2]
# CHECK-NEXT: 1      54    54.00   *                   ldm8u r0, [256]
# CHECK-NEXT: 1      55    55.00        *              stm8 [257], r1
# CHECK-NEXT: 1      55    55.00   *                   ldm16 r3, [1023]
# CHECK-NEXT: 1      57    57.00        *              stm16 [1024], r7
# CHECK-NEXT: 1      34    34.00                       breq8 0
# CHECK-NEXT: 1      218   218.00                      udiv16 r4, r5
# CHECK-NEXT: 1      156   156.00                      fadd
# CHECK-NEXT: 1      35    35.00                 U     sys debug_putc
