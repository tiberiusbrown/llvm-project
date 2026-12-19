# RUN: split-file %s %t
# RUN: llvm-mc -triple=avm -filetype=obj %t/difference.s -o %t/difference.o
# RUN: llvm-objdump -s -j .rodata %t/difference.o | FileCheck %s --check-prefix=BYTES
# RUN: not llvm-mc -triple=avm -filetype=obj %t/overflow.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=OVERFLOW
# RUN: not llvm-mc -triple=avm -filetype=obj %t/unsupported.s -o /dev/null 2>&1 | FileCheck %s --check-prefix=SYMBOL

# BYTES: Contents of section .rodata:
# BYTES-NEXT: 0000 10f01001 f0fe0000
# BYTES-NEXT: 0010 7e

# OVERFLOW: error: {{.*}}out of range{{.*}}8-bit
# OVERFLOW: error: {{.*}}out of range{{.*}}16-bit

# SYMBOL-COUNT-4: error: unsupported AVM symbolic data expression

#--- difference.s
.section .rodata,"a",@progbits
.Lbase:
.byte .Lend - .Lbase
.byte .Lbase - .Lend
.short .Lend - .Lbase + 0x100
.short .Lbase - .Lend - 0x100
.p2align 4
.Lend:
.byte 0x7e

#--- overflow.s
.text
.Lbase:
.byte .Lend - .Lbase + 0x100
.short .Lend - .Lbase + 0x10000
.p2align 4
.Lend:
ret

#--- unsupported.s
.text
.byte external
.byte %lo16(external)
.short %hi8(external)
.short external - .
