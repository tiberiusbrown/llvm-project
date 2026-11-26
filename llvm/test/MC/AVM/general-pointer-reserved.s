# RUN: sed -n '/^0x/s/.*/[&]/p' %S/Inputs/general-pointer-reserved.txt | not llvm-mc -triple=avm --disassemble 2>&1 | FileCheck %s

# F0 6e-7f are reserved.
# CHECK-COUNT-18: warning: invalid instruction encoding
# CHECK-NOT: warning: invalid instruction encoding
