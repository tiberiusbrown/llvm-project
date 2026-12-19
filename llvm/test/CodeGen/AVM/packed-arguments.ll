; RUN: llc -mtriple=avm -O0 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=avm -O2 -verify-machineinstrs < %s | FileCheck %s
; RUN: llc -mtriple=avm -O0 -verify-machineinstrs -stop-after=finalize-isel < %s | FileCheck %s --check-prefix=LOAD
; RUN: llc -mtriple=avm -O2 -verify-machineinstrs -stop-after=finalize-isel < %s | FileCheck %s --check-prefix=LOAD

; The last stack argument ends immediately before the caller's return record.
declare void @consume17(i64, i17)

define void @call_stack17(i17 %value) {
; CHECK-LABEL: call_stack17:
; CHECK:       adjsp -3
; CHECK-DAG:   stsp16 [sp+0]
; CHECK-DAG:   stsp8 [sp+2]
; CHECK:       call consume17
; CHECK-NEXT:  adjsp 3
  call void @consume17(i64 0, i17 %value)
  ret void
}

define i17 @read_stack17(i64 %registers, i17 %value) {
; CHECK-LABEL: read_stack17:
; CHECK-DAG:   ldsp16 {{.*}}, [sp+3]
; CHECK-DAG:   ldsp8u {{.*}}, [sp+5]
; CHECK:       ret
  ret i17 %value
}

; A split i33, i41, or i49 occupies four bytes for the first part and one,
; two, or three bytes for the second part, respectively.
declare void @consume_wide(i64, i33, i41, i49, i8 zeroext)

define void @call_stack_wide() {
; CHECK-LABEL: call_stack_wide:
; CHECK:       adjsp -19
; CHECK-DAG:   stsp16 [sp+0]
; CHECK-DAG:   stsp16 [sp+2]
; CHECK-DAG:   stsp8 [sp+4]
; CHECK-DAG:   stsp16 [sp+5]
; CHECK-DAG:   stsp16 [sp+7]
; CHECK-DAG:   stsp16 [sp+9]
; CHECK-DAG:   stsp16 [sp+11]
; CHECK-DAG:   stsp16 [sp+13]
; CHECK-DAG:   stsp16 [sp+15]
; CHECK-DAG:   stsp8 [sp+17]
; CHECK-DAG:   stsp8 [sp+18]
; CHECK:       call consume_wide
; CHECK-NEXT:  adjsp 19
  call void @consume_wide(i64 0, i33 7177367061, i41 137468399451,
                          i49 310650974285862, i8 zeroext 105)
  ret void
}

define i64 @read_stack33(i64 %registers, i33 %value) {
; LOAD-LABEL: name: read_stack33
; LOAD-DAG:     id: [[HI:[0-9]+]], type: default, offset: 7, size: 1,
; LOAD-DAG:     id: [[LO:[0-9]+]], type: default, offset: 3, size: 4,
; LOAD-DAG:   STACK_LOAD8U_PSEUDO %fixed-stack.[[HI]], 0
; LOAD-DAG:   STACK_LOAD32_PSEUDO %fixed-stack.[[LO]], 0
; LOAD:       RET_PSEUDO
  %extended = zext i33 %value to i64
  ret i64 %extended
}

define i64 @read_stack41(i64 %registers, i41 %value) {
; LOAD-LABEL: name: read_stack41
; LOAD-DAG:     id: [[HI:[0-9]+]], type: default, offset: 7, size: 2,
; LOAD-DAG:     id: [[LO:[0-9]+]], type: default, offset: 3, size: 4,
; LOAD-DAG:   STACK_LOAD16_PSEUDO %fixed-stack.[[HI]], 0
; LOAD-DAG:   STACK_LOAD32_PSEUDO %fixed-stack.[[LO]], 0
; LOAD:       RET_PSEUDO
  %extended = sext i41 %value to i64
  ret i64 %extended
}

define i64 @read_stack49(i64 %registers, i49 %value) {
; LOAD-LABEL: name: read_stack49
; LOAD-DAG:     id: [[HI:[0-9]+]], type: default, offset: 7, size: 3,
; LOAD-DAG:     id: [[LO:[0-9]+]], type: default, offset: 3, size: 4,
; LOAD-DAG:   STACK_LOAD24_PSEUDO %fixed-stack.[[HI]], 0
; LOAD-DAG:   STACK_LOAD32_PSEUDO %fixed-stack.[[LO]], 0
; LOAD:       RET_PSEUDO
  %extended = zext i49 %value to i64
  ret i64 %extended
}
