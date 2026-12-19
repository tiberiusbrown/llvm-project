; RUN: llc -mtriple=avm -O2 -verify-machineinstrs -print-after=avm-integer-combine %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=IR

target datalayout = "e-p:16:8-p1:24:8-i8:8-i16:8-i32:8-i64:8-n8:16-S8-P1"

@table = internal addrspace(1) constant [4080 x ptr addrspace(1)] zeroinitializer, align 1
@large = internal addrspace(1) constant [21847 x ptr addrspace(1)] zeroinitializer, align 1
@external = external addrspace(1) constant [4080 x ptr addrspace(1)], align 1

define ptr addrspace(1) @packed_index(i16 %index) {
; IR-LABEL: define ptr addrspace(1) @packed_index(
; IR:       [[OFFSET:%.*]] = mul{{( nuw)?}} i16 %index, 3
; IR-NEXT:  [[WIDE:%.*]] = zext{{( nneg)?}} i16 [[OFFSET]] to i24
; IR-NEXT:  [[ADDR:%.*]] = getelementptr{{.*}} i8, ptr addrspace(1) @table, i24 [[WIDE]]
; IR-NEXT:  [[VALUE:%.*]] = load volatile ptr addrspace(1), ptr addrspace(1) [[ADDR]], align 1
; IR-NEXT:  ret ptr addrspace(1) [[VALUE]]
  %idx = zext i16 %index to i24
  %addr = getelementptr inbounds nuw [3 x i8], ptr addrspace(1) @table, i24 %idx
  %value = load volatile ptr addrspace(1), ptr addrspace(1) %addr, align 1
  ret ptr addrspace(1) %value
}

define ptr addrspace(1) @large_table(i16 %index) {
; IR-LABEL: define ptr addrspace(1) @large_table(
; IR:       %idx = zext i16 %index to i24
; IR-NEXT:  %addr = getelementptr inbounds nuw [3 x i8], ptr addrspace(1) @large, i24 %idx
  %idx = zext i16 %index to i24
  %addr = getelementptr inbounds nuw [3 x i8], ptr addrspace(1) @large, i24 %idx
  %value = load volatile ptr addrspace(1), ptr addrspace(1) %addr, align 1
  ret ptr addrspace(1) %value
}

define ptr addrspace(1) @unchecked_index(i16 %index) {
; IR-LABEL: define ptr addrspace(1) @unchecked_index(
; IR:       %idx = zext i16 %index to i24
; IR-NEXT:  %addr = getelementptr nuw [3 x i8], ptr addrspace(1) @table, i24 %idx
  %idx = zext i16 %index to i24
  %addr = getelementptr nuw [3 x i8], ptr addrspace(1) @table, i24 %idx
  %value = load volatile ptr addrspace(1), ptr addrspace(1) %addr, align 1
  ret ptr addrspace(1) %value
}

define ptr addrspace(1) @external_table(i16 %index) {
; IR-LABEL: define ptr addrspace(1) @external_table(
; IR:       %idx = zext i16 %index to i24
; IR-NEXT:  %addr = getelementptr inbounds nuw [3 x i8], ptr addrspace(1) @external, i24 %idx
  %idx = zext i16 %index to i24
  %addr = getelementptr inbounds nuw [3 x i8], ptr addrspace(1) @external, i24 %idx
  %value = load volatile ptr addrspace(1), ptr addrspace(1) %addr, align 1
  ret ptr addrspace(1) %value
}
