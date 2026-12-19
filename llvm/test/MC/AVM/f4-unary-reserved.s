# RUN: sed -n '/^0x/s/.*/[&]/p' %S/Inputs/f4-unary-reserved.txt | not llvm-mc -triple=avm --disassemble 2>&1 | FileCheck %s

# CHECK-COUNT-8: invalid instruction encoding
# CHECK-NOT: warning: invalid instruction encoding
