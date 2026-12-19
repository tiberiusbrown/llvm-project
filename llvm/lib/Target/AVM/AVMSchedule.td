//===- AVMSchedule.td - AVM interpreter schedule -----------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

def AVMInterpreterModel : SchedMachineModel {
  let IssueWidth = 1;
  let CompleteModel = true;
}

let SchedModel = AVMInterpreterModel in {
  def AVMInterpreter : ProcResource<1> { let BufferSize = 1; }

  class AVMWrite<int Cycles> : SchedWriteRes<[AVMInterpreter]> {
    let Latency = Cycles;
    let ReleaseAtCycles = [Cycles];
  }

// Generated from the checked-in instruction calibration; see AVMCycleCosts.def.
  def AVMW17 : AVMWrite<17>;
  def AVMW18 : AVMWrite<18>;
  def AVMW19 : AVMWrite<19>;
  def AVMW20 : AVMWrite<20>;
  def AVMW21 : AVMWrite<21>;
  def AVMW34 : AVMWrite<34>;
  def AVMW35 : AVMWrite<35>;
  def AVMW36 : AVMWrite<36>;
  def AVMW37 : AVMWrite<37>;
  def AVMW38 : AVMWrite<38>;
  def AVMW39 : AVMWrite<39>;
  def AVMW40 : AVMWrite<40>;
  def AVMW41 : AVMWrite<41>;
  def AVMW42 : AVMWrite<42>;
  def AVMW43 : AVMWrite<43>;
  def AVMW44 : AVMWrite<44>;
  def AVMW46 : AVMWrite<46>;
  def AVMW47 : AVMWrite<47>;
  def AVMW48 : AVMWrite<48>;
  def AVMW49 : AVMWrite<49>;
  def AVMW50 : AVMWrite<50>;
  def AVMW51 : AVMWrite<51>;
  def AVMW53 : AVMWrite<53>;
  def AVMW54 : AVMWrite<54>;
  def AVMW55 : AVMWrite<55>;
  def AVMW56 : AVMWrite<56>;
  def AVMW57 : AVMWrite<57>;
  def AVMW58 : AVMWrite<58>;
  def AVMW60 : AVMWrite<60>;
  def AVMW62 : AVMWrite<62>;
  def AVMW64 : AVMWrite<64>;
  def AVMW66 : AVMWrite<66>;
  def AVMW67 : AVMWrite<67>;
  def AVMW71 : AVMWrite<71>;
  def AVMW72 : AVMWrite<72>;
  def AVMW73 : AVMWrite<73>;
  def AVMW74 : AVMWrite<74>;
  def AVMW78 : AVMWrite<78>;
  def AVMW79 : AVMWrite<79>;
  def AVMW80 : AVMWrite<80>;
  def AVMW82 : AVMWrite<82>;
  def AVMW83 : AVMWrite<83>;
  def AVMW102 : AVMWrite<102>;
  def AVMW105 : AVMWrite<105>;
  def AVMW110 : AVMWrite<110>;
  def AVMW112 : AVMWrite<112>;
  def AVMW115 : AVMWrite<115>;
  def AVMW118 : AVMWrite<118>;
  def AVMW119 : AVMWrite<119>;
  def AVMW122 : AVMWrite<122>;
  def AVMW123 : AVMWrite<123>;
  def AVMW125 : AVMWrite<125>;
  def AVMW127 : AVMWrite<127>;
  def AVMW135 : AVMWrite<135>;
  def AVMW136 : AVMWrite<136>;
  def AVMW149 : AVMWrite<149>;
  def AVMW156 : AVMWrite<156>;
  def AVMW160 : AVMWrite<160>;
  def AVMW189 : AVMWrite<189>;
  def AVMW192 : AVMWrite<192>;
  def AVMW218 : AVMWrite<218>;
  def AVMW225 : AVMWrite<225>;
  def AVMW228 : AVMWrite<228>;
  def AVMW281 : AVMWrite<281>;
  def AVMW283 : AVMWrite<283>;
  def AVMW297 : AVMWrite<297>;
  def AVMW298 : AVMWrite<298>;
  def AVMW314 : AVMWrite<314>;
  def AVMW317 : AVMWrite<317>;
  def AVMW331 : AVMWrite<331>;
  def AVMW334 : AVMWrite<334>;
  def AVMW348 : AVMWrite<348>;
  def AVMW377 : AVMWrite<377>;
  def AVMW382 : AVMWrite<382>;
  def AVMW383 : AVMWrite<383>;
  def AVMW390 : AVMWrite<390>;
  def AVMW464 : AVMWrite<464>;
  def AVMW529 : AVMWrite<529>;
  def AVMW629 : AVMWrite<629>;

  // Branches use not-taken costs; variable shifts use count zero,
  // immediate shifts count one. Operand-sensitive forms use their
  // existing representative encoding; AVMInstrInfo refines actual operands.
  def : InstRW<[AVMW17], (instrs MOV, ADD, SUB, AND, OR, XOR, COPY, ZEXT8_SHORT)>;
  def : InstRW<[AVMW18], (instrs CMP, ST8, ST16, POP16, TST8_SHORT,
                                 LDSP16_SHORT, STSP16_SHORT)>;
  def : InstRW<[AVMW19], (instrs PUSH16)>;
  def : InstRW<[AVMW20], (instrs LD8U)>;
  def : InstRW<[AVMW21], (instrs LD16)>;
  def : InstRW<[AVMW34], (instrs BREQ8, BRNE8, BRULT8, BRUGE8, BRSLT8, BRSGE8,
                                 LDI8)>;
  def : InstRW<[AVMW35], (instrs ADJSP, SYS, MOV_RR, ZEXT8, STSP8_COMPACT,
                                 ADDIS8, CMPIS8)>;
  def : InstRW<[AVMW36], (instrs CMOV_EQ, CMOV_NE, CMOV_ULT, CMOV_UGE,
                                 CMOV_SLT, CMOV_SGE, ADD_RR, SUB_RR, INC16,
                                 DEC16, LSL16_1, LSR16_1, ASR16_1, NOT16, TST8,
                                 LDSP16_COMPACT, STSP16_COMPACT, MOV32_F2)>;
  def : InstRW<[AVMW37], (instrs BSWAP16, SEXT8, NEG16, F3ST8, MULU8W, MULS8W,
                                 MULSU8W)>;
  def : InstRW<[AVMW38], (instrs ADD32, SUB32, LSR32_1, MUL8, F6ST8_POST, FNEG,
                                 FABS, CMP_RR, TST16)>;
  def : InstRW<[AVMW39], (instrs F5ST16)>;
  def : InstRW<[AVMW40], (instrs F7ST16_POST)>;
  def : InstRW<[AVMW41], (instrs CSET_EQ, CSET_NE, CSET_ULT, CSET_UGE,
                                 CSET_SLT, CSET_SGE)>;
  def : InstRW<[AVMW42], (instrs SHL16V, LSR16V, ASR16V)>;
  def : InstRW<[AVMW43], (instrs F5LD8U, F7LD8U_POST)>;
  def : InstRW<[AVMW44], (instrs F5LD16)>;
  def : InstRW<[AVMW46], (instrs MUL16, F7LD16_POST)>;
  def : InstRW<[AVMW47], (instrs LSL16I, LSR16I, ASR16I)>;
  def : InstRW<[AVMW48], (instrs SWAP8, GETSP)>;
  def : InstRW<[AVMW49], (instrs AND_RR)>;
  def : InstRW<[AVMW50], (instrs OR_RR)>;
  def : InstRW<[AVMW51], (instrs BREQ16, BRNE16, BRULT16, BRUGE16, BRSLT16,
                                 BRSGE16, LDI16, XOR_RR)>;
  def : InstRW<[AVMW53], (instrs COLDLDI8)>;
  def : InstRW<[AVMW54], (instrs DPST8, COLDADDIS8, LDM8U_PAGED, LDSP16,
                                 STSP16, TESTAND8, TESTAND16, LEASP_INDEX)>;
  def : InstRW<[AVMW55], (instrs SETSP, DPST16, COLDCMPIS8, STM8_PAGED,
                                 LDM16_PAGED, ADD3)>;
  def : InstRW<[AVMW56], (instrs DPLD8U)>;
  def : InstRW<[AVMW57], (instrs DPLD16, STM16_PAGED)>;
  def : InstRW<[AVMW58], (instrs BOOL)>;
  def : InstRW<[AVMW60], (instrs LDSP8U_COMPACT, LEASP, STSP8)>;
  def : InstRW<[AVMW62], (instrs LDSP8U)>;
  def : InstRW<[AVMW64], (instrs LDSP8S)>;
  def : InstRW<[AVMW66], (instrs ASR32_1, ENTER, LDSP32)>;
  def : InstRW<[AVMW67], (instrs STSP32)>;
  def : InstRW<[AVMW71], (instrs COLDLDI16)>;
  def : InstRW<[AVMW72], (instrs STM8, STM16, LDM8U)>;
  def : InstRW<[AVMW73], (instrs GPST8_POST, LDM16)>;
  def : InstRW<[AVMW74], (instrs GPST16_POST)>;
  def : InstRW<[AVMW78], (instrs GPLD8U_POST)>;
  def : InstRW<[AVMW79], (instrs GPLD16_POST)>;
  def : InstRW<[AVMW80], (instrs ST32)>;
  def : InstRW<[AVMW82], (instrs CMP32)>;
  def : InstRW<[AVMW83], (instrs LD32, FCMP, FCMP_MC)>;
  def : InstRW<[AVMW102], (instrs FTOU16, FTOU16_MC)>;
  def : InstRW<[AVMW105], (instrs FTOU32, FTOU32_MC)>;
  def : InstRW<[AVMW110], (instrs JMPP, RET)>;
  def : InstRW<[AVMW112], (instrs FTOS16, FTOS16_MC)>;
  def : InstRW<[AVMW115], (instrs FTOS32, FTOS32_MC)>;
  def : InstRW<[AVMW118], (instrs JMP8)>;
  def : InstRW<[AVMW119], (instrs CALLP)>;
  def : InstRW<[AVMW122], (instrs S32TOF, S32TOF_MC, U32TOF, U32TOF_MC)>;
  def : InstRW<[AVMW123], (instrs U16TOF, U16TOF_MC)>;
  def : InstRW<[AVMW125], (instrs S16TOF, S16TOF_MC)>;
  def : InstRW<[AVMW127], (instrs CALL8)>;
  def : InstRW<[AVMW135], (instrs JMP16)>;
  def : InstRW<[AVMW136], (instrs CALL16)>;
  def : InstRW<[AVMW149], (instrs JMPF, CALLF)>;
  def : InstRW<[AVMW156], (instrs FADD, FADD_MC, FSUB, FSUB_MC)>;
  def : InstRW<[AVMW160], (instrs LEAVE)>;
  def : InstRW<[AVMW189], (instrs FMOD, FMOD_MC)>;
  def : InstRW<[AVMW192], (instrs FMUL, FMUL_MC)>;
  def : InstRW<[AVMW218], (instrs UDIV16, UREM16)>;
  def : InstRW<[AVMW225], (instrs FREMPIO2, FREMPIO2_MC)>;
  def : InstRW<[AVMW228], (instrs SDIV16, SREM16)>;
  def : InstRW<[AVMW281], (instrs LDP8U)>;
  def : InstRW<[AVMW283], (instrs LDP8S)>;
  def : InstRW<[AVMW297], (instrs LDP16)>;
  def : InstRW<[AVMW298], (instrs LDP8U_POST)>;
  def : InstRW<[AVMW314], (instrs LDP16_POST)>;
  def : InstRW<[AVMW317], (instrs LDP24)>;
  def : InstRW<[AVMW331], (instrs LDP32)>;
  def : InstRW<[AVMW334], (instrs LDP24_POST)>;
  def : InstRW<[AVMW348], (instrs LDP32_POST)>;
  def : InstRW<[AVMW377], (instrs FTRUNC, FTRUNC_MC)>;
  def : InstRW<[AVMW382], (instrs FFLOOR, FFLOOR_MC)>;
  def : InstRW<[AVMW383], (instrs FCEIL, FCEIL_MC)>;
  def : InstRW<[AVMW390], (instrs FROUND, FROUND_MC)>;
  def : InstRW<[AVMW464], (instrs FMA, FMA_MC)>;
  def : InstRW<[AVMW529], (instrs FDIV, FDIV_MC)>;
  def : InstRW<[AVMW629], (instrs FSQRT, FSQRT_MC)>;

}

def : ProcessorModel<"avm-interpreter-32u4-v1", AVMInterpreterModel,
                     [FeatureV1]>;
