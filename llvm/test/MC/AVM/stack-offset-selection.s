# RUN: llvm-mc -triple=avm -show-encoding %s | FileCheck %s
# RUN: llvm-mc -triple=avm -filetype=obj %s -o %t.o
# RUN: llvm-objdump -d --no-show-raw-insn %t.o | sed -n '/^[[:space:]]*[0-9a-f][0-9a-f]*:/s/.*:[[:space:]]*//p' > %t.s
# RUN: llvm-mc -triple=avm -filetype=obj %t.s -o %t.reassembled.o
# RUN: llvm-objdump -s --section=.text %t.o | sed -n '/^Contents of section /,$p' > %t.text
# RUN: llvm-objdump -s --section=.text %t.reassembled.o | sed -n '/^Contents of section /,$p' > %t.reassembled.text
# RUN: diff -u %t.text %t.reassembled.text

ldsp8u r4, [sp+15]
ldsp8u R5, [SP+(8+8)]
ldsp8u r6, [sp+255]
stsp8 [sp+15], r5
stsp8 [sp+16], r6
stsp8 [sp+255], r7
ldsp16 r6, [sp+15]
ldsp16 r4, [sp+16]
ldsp16 r7, [sp+255]
stsp16 [sp+15], r7
stsp16 [sp+16], r5
stsp16 [sp+20], r6
stsp16 [sp+255], r4

# CHECK: ldsp8u r4, [sp+15] ; encoding: [0xf3,0x7c]
# CHECK: ldsp8u r5, [sp+16] ; encoding: [0xf0,0x1d,0x10]
# CHECK: ldsp8u r6, [sp+255] ; encoding: [0xf0,0x1e,0xff]
# CHECK: stsp8 [sp+15], r5 ; encoding: [0xf1,0x6d]
# CHECK: stsp8 [sp+16], r6 ; encoding: [0xf0,0x2e,0x10]
# CHECK: stsp8 [sp+255], r7 ; encoding: [0xf0,0x2f,0xff]
# CHECK: ldsp16 r6, [sp+15] ; encoding: [0xf4,0x3e]
# CHECK: ldsp16 r4, [sp+16] ; encoding: [0xf0,0x34,0x10]
# CHECK: ldsp16 r7, [sp+255] ; encoding: [0xf0,0x37,0xff]
# CHECK: stsp16 [sp+15], r7 ; encoding: [0xf4,0x7f]
# CHECK: stsp16 [sp+16], r5 ; encoding: [0xf0,0x3d,0x10]
# CHECK: stsp16 [sp+20], r6 ; encoding: [0xf0,0x3e,0x14]
# CHECK: stsp16 [sp+255], r4 ; encoding: [0xf0,0x3c,0xff]
