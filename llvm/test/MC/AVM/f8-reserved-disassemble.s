# RUN: sed -n '/^0x/s/.*/[&]/p' %S/Inputs/f8-reserved.txt | not llvm-mc -triple=avm --disassemble 2>&1 | FileCheck %s
# CHECK-COUNT-208: warning: invalid instruction encoding
# CHECK-NOT: cset.
# CHECK-NOT: warning: invalid instruction encoding
