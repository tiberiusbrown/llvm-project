# RUN: sed -n '/^0x/s/.*/[&]/p' %S/Inputs/f3-ldsp8u-reserved.txt | not llvm-mc -triple=avm --disassemble 2>&1 | FileCheck %s
# CHECK-COUNT-128: warning: invalid instruction encoding
# CHECK-NOT: warning: invalid instruction encoding
