# RUN: sed -n '/^0x/s/.*/[&]/p' %S/Inputs/f2-reserved.txt | not llvm-mc -triple=avm --disassemble 2>&1 | FileCheck %s

# CHECK-COUNT-148: invalid instruction encoding
# CHECK-NOT: warning: invalid instruction encoding
