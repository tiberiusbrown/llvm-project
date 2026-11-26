# RUN: sed -n '/^0x/s/.*/[&]/p' %S/Inputs/f7-reserved.txt | not llvm-mc -triple=avm --disassemble 2>&1 | FileCheck %s
# CHECK-COUNT-112: invalid instruction encoding
# CHECK-NOT: warning: invalid instruction encoding
