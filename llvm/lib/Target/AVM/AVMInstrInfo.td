//===-- AVMInstrInfo.td - AVM MC instruction definitions ---*- tablegen -*-===//

// The current opcode map is introduced in a later change.  These are the
// already-verified, direct far transfers whose encodings match docs/arch.md.
def AVMImm24 : Operand<i32>;
def AVMImm8 : Operand<i32>;
def AVMImm4 : Operand<i32>;
def AVMImm16 : Operand<i32>;
def AVMSImm8 : Operand<i32>;
def AVMService8 : Operand<i32>;
def AVMBranchTarget : Operand<OtherVT>;

def SDT_AVMCall : SDTypeProfile<0, -1, [SDTCisVT<0, i32>]>;
def SDT_AVMLoad24 : SDTypeProfile<1, 1, [SDTCisVT<0, i32>,
                                         SDTCisVT<1, i16>]>;
def SDT_AVMStore24 : SDTypeProfile<0, 2, [SDTCisVT<0, i32>,
                                           SDTCisVT<1, i16>]>;
def SDT_AVMCallSeqStart : SDCallSeqStart<[SDTCisVT<0, i16>,
                                          SDTCisVT<1, i16>]>;
def SDT_AVMCallSeqEnd : SDCallSeqEnd<[SDTCisVT<0, i16>,
                                      SDTCisVT<1, i16>]>;
def SDT_AVMUnaryI32
    : SDTypeProfile<1, 1, [SDTCisVT<0, i32>, SDTCisVT<1, i32>]>;
def SDT_AVMBuildHi16
    : SDTypeProfile<1, 1, [SDTCisVT<0, i32>, SDTCisVT<1, i16>]>;

def AVMretglue : SDNode<"AVMISD::RET_GLUE", SDTNone,
                        [SDNPHasChain, SDNPOptInGlue, SDNPVariadic]>;
def AVMcall : SDNode<"AVMISD::CALL", SDT_AVMCall,
                     [SDNPHasChain, SDNPOutGlue, SDNPOptInGlue,
                      SDNPVariadic]>;
def AVMload24 : SDNode<"AVMISD::LOAD24", SDT_AVMLoad24,
                       [SDNPHasChain]>;
def AVMstore24 : SDNode<"AVMISD::STORE24", SDT_AVMStore24,
                        [SDNPHasChain]>;
def AVMcallseq_start : SDNode<"ISD::CALLSEQ_START", SDT_AVMCallSeqStart,
                              [SDNPHasChain, SDNPOutGlue]>;
def AVMcallseq_end : SDNode<"ISD::CALLSEQ_END", SDT_AVMCallSeqEnd,
                            [SDNPHasChain, SDNPOptInGlue, SDNPOutGlue]>;
def AVMbuild_hi16 : SDNode<"AVMISD::BUILD_HI16", SDT_AVMBuildHi16>;
def AVMlsr32_1 : SDNode<"AVMISD::LSR32_1", SDT_AVMUnaryI32>;
def AVMsra32_1 : SDNode<"AVMISD::SRA32_1", SDT_AVMUnaryI32>;
def AVMshl32_16 : SDNode<"AVMISD::SHL32_16", SDT_AVMUnaryI32>;
def AVMsrl32_16 : SDNode<"AVMISD::SRL32_16", SDT_AVMUnaryI32>;
def AVMsra32_16 : SDNode<"AVMISD::SRA32_16", SDT_AVMUnaryI32>;

def AVMImmZExt8 : PatLeaf<(i16 imm), [{
  return isUInt<8>(N->getZExtValue());
}]>;

def AVMCompactDest : RegisterOperand<AVMCompactReg, "printCompactReg">;
def AVMCompactSource : RegisterOperand<AVMCompactReg, "printCompactReg">;
def AVMCompactCompareLeft
    : RegisterOperand<AVMCompactReg, "printCompactReg">;
def AVMCompactCompareRight
    : RegisterOperand<AVMCompactReg, "printCompactReg">;
def AVMCompactDataPointer
    : RegisterOperand<AVMCompactReg, "printCompactReg">;
def AVMColdReg : RegisterOperand<AVMColdRegClass, "printFullReg">;
def AVMStackReg : RegisterOperand<AVMGeneralReg, "printFullReg">;
def AVMProgramPair : RegisterOperand<AVMProgramPairReg, "printFullReg">;
def AVMDataAddr16 : Operand<i32>;
def AVMAbsoluteDataReg : RegisterOperand<AVMGeneralReg, "printFullReg">;
def AVMProgramLoadScalarReg : RegisterOperand<AVMGeneralReg, "printFullReg">;
def AVMProgramLoadPairReg : RegisterOperand<AVMProgramPairReg, "printFullReg">;
def AVMColdPair : RegisterOperand<AVMProgramPairReg, "printFullReg">;
def AVMColdDataPointer : RegisterOperand<AVMGeneralReg, "printFullReg">;
def AVMDataDisp8 : Operand<i32>;

class AVMInst<string Asm, int Bytes, dag Operands = (ins)> : Instruction {
  let Namespace = "AVM";
  let OutOperandList = (outs);
  let InOperandList = Operands;
  let AsmString = Asm;
  let Size = Bytes;
  let isCodeGenOnly = 0;
  let hasSideEffects = 0;
}

class AVMCompactMoveInst<string Asm, bits<4> Family>
    : AVMInst<Asm, 1, (ins AVMCompactSource:$src)> {
  let OutOperandList = (outs AVMCompactDest:$dst);
  bits<4> CompactFamily = Family;
}
class AVMCompactTwoAddrInst<string Asm, bits<4> Family>
    : AVMInst<Asm, 1, (ins AVMCompactDest:$src1,
                           AVMCompactSource:$src2)> {
  let OutOperandList = (outs AVMCompactDest:$dst);
  let Constraints = "$dst = $src1";
  bits<4> CompactFamily = Family;
}
class AVMCompactCompareInst<string Asm, bits<4> Family>
    : AVMInst<Asm, 1, (ins AVMCompactCompareLeft:$left,
                           AVMCompactCompareRight:$right)> {
  let Defs = [CC];
  bits<4> CompactFamily = Family;
}
class AVMCompactLoadInst<string Asm, bits<4> Family>
    : AVMInst<Asm, 1, (ins AVMCompactDataPointer:$addr)> {
  let OutOperandList = (outs AVMCompactDest:$dst);
  let mayLoad = 1;
  bits<4> CompactFamily = Family;
}
class AVMCompactStoreInst<string Asm, bits<4> Family>
    : AVMInst<Asm, 1, (ins AVMCompactDataPointer:$addr,
                           AVMCompactSource:$src)> {
  let mayStore = 1;
  bits<4> CompactFamily = Family;
}

// FA compact variable shifts are MC-only.  The destination is an explicit
// tied read/write operand; the count is read-only, including when both
// operands name the same compact register.
class AVMCompactVariableShiftInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDest:$src1,
                           AVMCompactSource:$count)> {
  let OutOperandList = (outs AVMCompactDest:$dst);
  let Constraints = "$dst = $src1";
}

// FA compact immediate shifts are MC-only.  The destination is an explicit
// tied read/write operand; the immediate is an absolute unsigned four-bit
// count and has no relocation semantics.
class AVMCompactImmediateShiftInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDest:$src1, AVMImm4:$count)> {
  let OutOperandList = (outs AVMCompactDest:$dst);
  let Constraints = "$dst = $src1";
}

class AVMF3StoreInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDataPointer:$addr,
                           AVMGeneralReg:$src)> { let mayStore = 1; }

class AVMF6PostStoreInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDataPointer:$addr_in,
                           AVMGeneralReg:$src)> {
  let OutOperandList = (outs AVMCompactDataPointer:$addr);
  let Constraints = "$addr = $addr_in";
  let mayStore = 1;
}

class AVMF5LoadInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDataPointer:$addr)> {
  let OutOperandList = (outs AVMLowRegClass:$dst);
  let mayLoad = 1;
}

class AVMF5StoreInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDataPointer:$addr,
                           AVMLowRegClass:$src)> { let mayStore = 1; }

// F7 compact-pointer postincrement memory is MC-only. The pointer is an
// explicit tied read/write operand, while load destinations are define-only.
class AVMF7LoadInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDataPointer:$addr_in)> {
  let OutOperandList = (outs AVMGeneralReg:$dst,
                             AVMCompactDataPointer:$addr);
  let Constraints = "@earlyclobber $dst, $addr = $addr_in";
  let mayLoad = 1;
}

class AVMF7StoreInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDataPointer:$addr_in,
                           AVMGeneralReg:$src)> {
  let OutOperandList = (outs AVMCompactDataPointer:$addr);
  let Constraints = "$addr = $addr_in";
  let mayStore = 1;
}

class AVMF7PairArithmeticInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMProgramPairReg:$src1,
                           AVMProgramPairReg:$src2)> {
  let OutOperandList = (outs AVMProgramPairReg:$dst);
  let Constraints = "$dst = $src1";
}

class AVMF7PairUnaryInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMProgramPairReg:$src)> {
  let OutOperandList = (outs AVMProgramPairReg:$dst);
  let Constraints = "$dst = $src";
}

// Floating-point forms are MC-only.  The binary and unary forms are
// two-address operations; conversions use the explicit architectural operand
// order and deliberately have no condition-code operands.
class AVMMov32Inst<string Asm> : AVMInst<Asm, 2, (ins AVMProgramPair:$src)> {
  let OutOperandList = (outs AVMProgramPair:$dst);
}
// Fixed operands are explicit machine uses/defs, so allocation sees partial
// aliases before physical assignment. MC syntax omits all fixed operands.
class AVMFFBinaryInst<string Asm>
    : AVMInst<Asm, 2, (ins Q2Only:$src1, Q3Only:$src2)> {
  let OutOperandList = (outs Q2Only:$dst);
  let Constraints = "$dst = $src1";
}
class AVMFFUnaryInst<string Asm> : AVMInst<Asm, 2, (ins AVMProgramPair:$src)> {
  let OutOperandList = (outs AVMProgramPair:$dst);
  let Constraints = "$dst = $src";
}
class AVMFFFixedInst<string Asm, dag Outs, dag Ins>
    : AVMInst<Asm, 2, Ins> {
  let OutOperandList = Outs;
}

class AVMF7BoolInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src)> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Constraints = "$dst = $src";
}

class AVMF3WideningMultiplyInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDest:$src1, AVMCompactSource:$src2)> {
  let OutOperandList = (outs AVMCompactDest:$dst);
  let Constraints = "$dst = $src1";
}

// F1 full-register moves use the architectural PAIR48 index. This is an
// MC-only family: the encoder supplies explicit ISA register indices and no
// code-generation or scheduling metadata is attached.
class AVMFullMoveInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src)> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
}

// F5 full-register compare is MC-only. Both operands are read-only and the
// architectural condition-code register is replaced; there is no tied
// destination or implicit CC use.
class AVMFullCompareInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$left, AVMGeneralReg:$right)> {
  let Defs = [CC];
}

// F2 full-register arithmetic is MC-only.  The first input is tied to the
// explicit destination so the MC metadata records the two-address read/write
// operand without introducing any code-generation semantics.
class AVMFullArithmeticInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src1, AVMGeneralReg:$src2)> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Constraints = "$dst = $src1";
}

// F9 full-register bitwise operations are MC-only. The explicit destination
// is tied to its original value, while the source is read-only. These forms
// intentionally have no implicit condition-code operands.
class AVMFullBitwiseInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src1, AVMGeneralReg:$src2)> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Constraints = "$dst = $src1";
}

// FE MUL16 is MC-only. The destination is an explicit tied read/write
// operand, the source is read-only, and CC is preserved without an implicit
// use or definition.
class AVMFullMultiply16Inst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src1, AVMGeneralReg:$src2)> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Constraints = "$dst = $src1";
}

// EC division and remainder are MC-only. The destination is both the original
// dividend use and the result definition, while the divisor is read-only.
// CC is preserved, so it deliberately has no implicit use or definition.
class AVMFullDivide16Inst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src1, AVMGeneralReg:$src2)> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Constraints = "$dst = $src1";
}

// F1 unary and SP forms are MC-only.  The unary forms are two-address
// operations; GETSP has an explicit definition and SETSP an explicit use.
class AVMUnaryFullRegInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src)> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Constraints = "$dst = $src";
}
class AVMF4UnaryFullRegInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src)> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Constraints = "$dst = $src";
}
class AVMF4TestFullRegInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$reg)> {
    let Defs = [CC];
}
class AVMF6UnaryFullRegInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src)> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Constraints = "$dst = $src";
}
class AVMF6TestFullRegInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$reg)> {
  let Defs = [CC];
}
// F8 condition materialization is MC-only.  The destination is a complete
// define-only register, and CC is an implicit read that remains preserved.
class AVMCSetInst<string Asm> : AVMInst<Asm, 2> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Uses = [CC];
}

// FB-FD conditional moves are MC-only. The destination is a tied read/write
// operand because the false path preserves its original value; the source is
// read-only and CC is implicitly read and preserved.
class AVMConditionalMoveInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src1, AVMGeneralReg:$src2)> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Constraints = "$dst = $src1";
  let Uses = [CC];
}
class AVMF6MultiplyInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDest:$src1, AVMCompactSource:$src2)> {
  let OutOperandList = (outs AVMCompactDest:$dst);
  let Constraints = "$dst = $src1";
}
class AVMGetSPInst<string Asm>
    : AVMInst<Asm, 2> {
  let OutOperandList = (outs AVMGeneralReg:$dst);
  let Uses = [SP];
}
class AVMSetSPInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMGeneralReg:$src)> { let Defs = [SP]; }

// Stack-register operations are MC-only and encode the explicit architectural
// register number in the low three bits of their one-byte opcode.
class AVMStackRegInst<string Asm, bits<8> Family>
    : AVMInst<Asm, 1, (ins AVMStackReg:$reg)> {
  bits<8> StackFamily = Family;
}
class AVMPush16Inst<string Asm, bits<8> Family>
    : AVMStackRegInst<Asm, Family> {
  let Uses = [SP];
  let Defs = [SP];
  let mayStore = 1;
}
class AVMPop16Inst<string Asm, bits<8> Family>
    : AVMInst<Asm, 1> {
  let OutOperandList = (outs AVMStackReg:$reg);
  let Uses = [SP];
  let Defs = [SP];
  let mayLoad = 1;
  bits<8> StackFamily = Family;
}

class AVMCompactRegU8Inst<string Asm>
    : AVMInst<Asm, 2, (ins AVMImm8:$imm)> {
  let OutOperandList = (outs AVMCompactDest:$reg);
}
class AVMCompactRegU16Inst<string Asm>
    : AVMInst<Asm, 3, (ins AVMImm16:$imm)> {
  let OutOperandList = (outs AVMCompactDest:$reg);
}
class AVMCompactRegS8TwoAddrInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDest:$src, AVMSImm8:$imm)> {
  let OutOperandList = (outs AVMCompactDest:$dst);
  let Constraints = "$dst = $src";
}
class AVMCompactCompareIS8Inst<string Asm>
    : AVMInst<Asm, 2, (ins AVMCompactDest:$reg, AVMSImm8:$imm)> {
  let Defs = [CC];
}

// Cold-page operands are MC-only.  The encoder supplies an explicit ISA
// register index in the secondary byte; these definitions do not imply any
// code-generation pattern or physical-register enum layout.
class AVMColdRegImm8Inst<string Asm>
    : AVMInst<Asm, 3, (ins AVMImm8:$imm)> {
  let OutOperandList = (outs AVMColdReg:$reg);
}
class AVMColdRegImm16Inst<string Asm>
    : AVMInst<Asm, 4, (ins AVMImm16:$imm)> {
  let OutOperandList = (outs AVMColdReg:$reg);
}
class AVMColdRegS8TwoAddrInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMColdReg:$src, AVMSImm8:$imm)> {
  let OutOperandList = (outs AVMColdReg:$dst);
  let Constraints = "$dst = $src";
}
class AVMColdCompareIS8Inst<string Asm>
    : AVMInst<Asm, 3, (ins AVMColdReg:$reg, AVMSImm8:$imm)> {
  let Defs = [CC];
}
class AVMStackRegU8Inst<string Asm>
    : AVMInst<Asm, 3, (ins AVMImm8:$imm)> {
  let OutOperandList = (outs AVMStackReg:$reg);
}
class AVMStackLoadInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMImm8:$offset)> {
  let OutOperandList = (outs AVMStackReg:$reg);
  let mayLoad = 1;
  let Uses = [SP];
}
class AVMStackStoreInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMImm8:$offset, AVMStackReg:$reg)> {
  let mayStore = 1;
  let Uses = [SP];
}
class AVMCompactStackStoreInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMImm4:$offset, AVMCompactSource:$reg)> {
  let mayStore = 1;
  let Uses = [SP];
}
class AVMCompactStackLoadInst<string Asm>
    : AVMInst<Asm, 2, (ins AVMImm4:$offset)> {
  let OutOperandList = (outs AVMCompactDest:$dst);
  let mayLoad = 1;
  let Uses = [SP];
}

// Symbolic absolute addresses use the full form until link-time relaxation.
class AVMAbsoluteDataLoadInst<string Asm, int Size = 4>
    : AVMInst<Asm, Size, (ins AVMDataAddr16:$addr)> {
  let OutOperandList = (outs AVMAbsoluteDataReg:$reg);
  let mayLoad = 1;
}
class AVMAbsoluteDataStoreInst<string Asm, int Size = 4>
    : AVMInst<Asm, Size, (ins AVMDataAddr16:$addr, AVMAbsoluteDataReg:$reg)> {
  let mayStore = 1;
}

// Program-space load forms are used by both MC and codegen pseudo expansion.
// Their memory operands are canonical program-pointer pairs parsed as a
// separate address register; the encoder supplies the PSPEC register codes
// explicitly.
class AVMProgramLoadScalarInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMProgramLoadPairReg:$addr)> {
  let OutOperandList = (outs AVMProgramLoadScalarReg:$dst);
  let mayLoad = 1;
}
class AVMProgramLoadPairInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMProgramLoadPairReg:$addr)> {
  let OutOperandList = (outs AVMProgramLoadPairReg:$dst);
  let mayLoad = 1;
}
class AVMProgramPostLoadScalarInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMProgramLoadPairReg:$addr_in)> {
  let OutOperandList = (outs AVMProgramLoadScalarReg:$dst,
                             AVMProgramLoadPairReg:$addr);
  let Constraints = "@earlyclobber $dst, $addr = $addr_in";
  let mayLoad = 1;
}
class AVMProgramPostLoadPairInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMProgramLoadPairReg:$addr_in)> {
  let OutOperandList = (outs AVMProgramLoadPairReg:$dst,
                             AVMProgramLoadPairReg:$addr);
  let Constraints = "@earlyclobber $dst, $addr = $addr_in";
  let mayLoad = 1;
}

// Cold 32-bit forms are MC-only.  Their RRSPEC32 byte is encoded explicitly
// from the architectural q/r mappings; it is not derived from register enums.
class AVMColdPairPairInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMColdPair:$left, AVMColdPair:$right)>;
class AVMColdPairLoadInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMColdDataPointer:$addr)> {
  let OutOperandList = (outs AVMColdPair:$dst);
  let mayLoad = 1;
}
class AVMColdPairStoreInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMColdDataPointer:$addr, AVMColdPair:$src)> {
  let mayStore = 1;
}

// General-pointer postincrement and displaced forms encode explicit
// architectural r0-r7 indices, independent of LLVM physical register enums.
def AVMGeneralPointerDataReg
    : RegisterOperand<AVMGeneralReg, "printFullReg">;
def AVMGeneralPointerAddressReg
    : RegisterOperand<AVMGeneralReg, "printFullReg">;
// Displaced data-memory forms encode the signed architectural displacement as
// an unsigned byte biased by 32.  It has no relocation semantics, and these
// records intentionally have no patterns.
class AVMDisplacedDataLoadInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMGeneralPointerAddressReg:$addr,
                           AVMDataDisp8:$disp)> {
  let OutOperandList = (outs AVMGeneralPointerDataReg:$dst);
  let mayLoad = 1;
}
class AVMDisplacedDataStoreInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMGeneralPointerAddressReg:$addr,
                           AVMDataDisp8:$disp,
                           AVMGeneralPointerDataReg:$src)> {
  let mayStore = 1;
}

class AVMGeneralPointerPostLoadInst<string Asm>
    : AVMInst<Asm, 3, (ins AVMGeneralPointerAddressReg:$addr_in)> {
  let OutOperandList = (outs AVMGeneralPointerDataReg:$dst,
                             AVMGeneralPointerAddressReg:$addr);
  let Constraints = "@earlyclobber $dst, $addr = $addr_in";
  let mayLoad = 1;
}

class AVMGeneralPointerPostStoreInst<string Asm>
    : AVMInst<Asm, 3,
              (ins AVMGeneralPointerAddressReg:$addr_in,
                   AVMGeneralPointerDataReg:$src)> {
  let OutOperandList = (outs AVMGeneralPointerAddressReg:$addr);
  let Constraints = "$addr = $addr_in";
  let mayStore = 1;
}

// These direct forms are MC-only.  In particular, no code-generation
// patterns or scheduling state is attached to the short control instructions.
class AVMRel8ControlInst<string Asm> : AVMInst<Asm, 2, (ins AVMSImm8:$rel)>;
class AVMRel16ControlInst<string Asm> : AVMInst<Asm, 3, (ins AVMImm16:$rel)>;
class AVMConditionalRel8ControlInst<string Asm>
    : AVMRel8ControlInst<Asm> {
  let isBranch = 1;
  let isTerminator = 1;
}
class AVMConditionalRel16ControlInst<string Asm>
    : AVMRel16ControlInst<Asm> {
  let isBranch = 1;
  let isTerminator = 1;
}
class AVMRelaxableTransferPseudo<string Asm, int Bytes>
    : AVMInst<Asm, Bytes, (ins AVMBranchTarget:$target)> {
  let isPseudo = 1;
  let hasNoSchedulingInfo = 1;
}
// This assembly-only pseudo is the implementation vehicle for .progptr; it
// emits data, not an architectural instruction.
def AVMProgPtr : Operand<i32>;
class AVMProgPtrPseudo : AVMInst<"", 3, (ins AVMProgPtr:$value)> {
  let isPseudo = 1;
  let hasNoSchedulingInfo = 1;
}
class AVMProgramPairControlInst<string Asm> : AVMInst<Asm, 1,
                                                   (ins AVMProgramPair:$pair)>;
class AVMOperandlessInst<string Asm> : AVMInst<Asm, 1>;
class AVMSImm8Inst<string Asm> : AVMInst<Asm, 2, (ins AVMSImm8:$imm)>;
class AVMService8Inst<string Asm> : AVMInst<Asm, 2, (ins AVMService8:$service)>;

class AVMCodeGenPseudo<dag Outs, dag Ins, list<dag> Pat = []>
    : Instruction {
  let Namespace = "AVM";
  let OutOperandList = Outs;
  let InOperandList = Ins;
  let AsmString = "";
  let Pattern = Pat;
  let Size = 0;
  let isPseudo = 1;
  let isCodeGenOnly = 1;
  let hasNoSchedulingInfo = 1;
}

// Pseudos whose complete effects are represented by their explicit operands,
// implicit Defs/Uses, and other instruction properties.  Keeping this separate
// from AVMCodeGenPseudo leaves calls, returns, control flow, and miscellaneous
// special pseudos conservative by default.
class AVMPureCodeGenPseudo<dag Outs, dag Ins, list<dag> Pat = []>
    : AVMCodeGenPseudo<Outs, Ins, Pat> {
  let hasSideEffects = 0;
  let mayLoad = 0;
  let mayStore = 0;
}

// Cheap pure pseudos whose values may be recomputed at a use instead of kept
// live or spilled.  Rematerializability is intentionally separate from purity:
// expensive arithmetic and other pure operations should not inherit it.
class AVMRematCodeGenPseudo<dag Outs, dag Ins, list<dag> Pat = []>
    : AVMPureCodeGenPseudo<Outs, Ins, Pat> {
  let isReMaterializable = 1;
}

// Memory pseudos have modeled load/store effects and no additional unmodeled
// side effects.  Derived classes specify mayLoad and/or mayStore as needed.
class AVMMemoryCodeGenPseudo<dag Outs, dag Ins, list<dag> Pat = []>
    : AVMCodeGenPseudo<Outs, Ins, Pat> {
  let hasSideEffects = 0;
  let mayLoad = 0;
  let mayStore = 0;
}

class AVMBinary16Pseudo<SDPatternOperator Op>
    : AVMPureCodeGenPseudo<(outs GPR16:$dst),
                       (ins GPR16:$lhs, GPR16:$rhs),
                       [(set GPR16:$dst, (Op GPR16:$lhs, GPR16:$rhs))]> {
  let Constraints = "$dst = $lhs";
}

class AVMTwoAddr16Pseudo
    : AVMPureCodeGenPseudo<(outs GPR16:$dst),
                       (ins GPR16:$src1, GPR16:$src2)> {
  let Constraints = "$dst = $src1";
}

class AVMUpperTwoAddr16Pseudo
    : AVMPureCodeGenPseudo<(outs UpperGPR16:$dst),
                       (ins UpperGPR16:$src1, UpperGPR16:$src2)> {
  let Constraints = "$dst = $src1";
}

class AVMUnary16Pseudo
    : AVMPureCodeGenPseudo<(outs GPR16:$dst), (ins GPR16:$src)> {
  let Constraints = "$dst = $src";
}

class AVMBinary32Pseudo
    : AVMPureCodeGenPseudo<(outs GPR32:$dst),
                       (ins GPR32:$lhs, GPR32:$rhs)> {
  let Constraints = "$dst = $lhs";
}

class AVMUnary32Pseudo
    : AVMPureCodeGenPseudo<(outs GPR32:$dst), (ins GPR32:$src)> {
  let Constraints = "$dst = $src";
}

class AVMUpperUnary16ImmPseudo
    : AVMPureCodeGenPseudo<(outs UpperGPR16:$dst),
                       (ins UpperGPR16:$src, i16imm:$count)> {
  let Constraints = "$dst = $src";
}

def COPY16_PSEUDO
    : AVMPureCodeGenPseudo<(outs GPR16:$dst), (ins GPR16:$src)>;
def COPY32_PSEUDO
    : AVMPureCodeGenPseudo<(outs GPR32:$dst), (ins GPR32:$src)>;
def SEXT8_PSEUDO
    : AVMPureCodeGenPseudo<(outs GPR16:$dst), (ins GPR16:$src),
                       [(set GPR16:$dst,
                             (sext_inreg GPR16:$src, i8))]> {
  let Constraints = "$dst = $src";
}
def LDI8_PSEUDO
    : AVMRematCodeGenPseudo<(outs GPR16:$dst), (ins i16imm:$imm),
                            [(set GPR16:$dst, AVMImmZExt8:$imm)]>;
def LDI16_PSEUDO
    : AVMRematCodeGenPseudo<(outs GPR16:$dst), (ins i16imm:$imm),
                            [(set GPR16:$dst, (i16 imm:$imm))]>;
def LDI32_PSEUDO
    : AVMRematCodeGenPseudo<(outs GPR32:$dst),
                            (ins i16imm:$lo, i16imm:$hi)>;
def ZEXT16_32_PSEUDO
    : AVMPureCodeGenPseudo<(outs GPR32:$dst), (ins GPR16:$src)>;
def SEXT16_32_PSEUDO
    : AVMPureCodeGenPseudo<(outs UpperGPR32:$dst), (ins GPR16:$src)>;
def BUILD_HI16_PSEUDO
    : AVMPureCodeGenPseudo<
          (outs GPR32:$dst),
          (ins GPR16:$src),
          [(set GPR32:$dst, (AVMbuild_hi16 GPR16:$src))]>;

// Keep independently computed words in general registers until the pair is
// needed. REG_SEQUENCE would constrain their entire live ranges to its halves.
def BUILD_PAIR_PSEUDO
    : AVMPureCodeGenPseudo<(outs GPR32:$dst),
                          (ins GPR16:$lo, GPR16:$hi)>;

def LSR32_1_PSEUDO
    : AVMPureCodeGenPseudo<
          (outs GPR32:$dst),
          (ins GPR32:$src),
          [(set GPR32:$dst, (AVMlsr32_1 GPR32:$src))]> {
  let Constraints = "$dst = $src";
}
def SRA32_1_PSEUDO
    : AVMPureCodeGenPseudo<
          (outs GPR32:$dst),
          (ins GPR32:$src),
          [(set GPR32:$dst, (AVMsra32_1 GPR32:$src))]> {
  let Constraints = "$dst = $src";
}
def SHL32_16_PSEUDO
    : AVMPureCodeGenPseudo<
          (outs GPR32:$dst),
          (ins GPR32:$src),
          [(set GPR32:$dst, (AVMshl32_16 GPR32:$src))]>;
def SRL32_16_PSEUDO
    : AVMPureCodeGenPseudo<
          (outs GPR32:$dst),
          (ins GPR32:$src),
          [(set GPR32:$dst, (AVMsrl32_16 GPR32:$src))]>;
// The expansion arithmetic-shifts the high word with the compact ASR16I, so the
// result pair must be upper, as for SEXT16_32_PSEUDO.
def SRA32_16_PSEUDO
    : AVMPureCodeGenPseudo<
          (outs UpperGPR32:$dst),
          (ins GPR32:$src),
          [(set UpperGPR32:$dst, (AVMsra32_16 GPR32:$src))]>;
def SEXT24_32_PSEUDO : AVMUnary32Pseudo;
def PROG_ADDR_PSEUDO
    : AVMRematCodeGenPseudo<(outs GPR32:$dst), (ins AVMImm24:$addr)>;
def PROG_CANON_PSEUDO : AVMUnary32Pseudo;
def ADD16_PSEUDO : AVMBinary16Pseudo<add> { let isCommutable = 1; }
// A short service-result carrier must remain the read-only RHS. Commuting it
// into the tied destination would extend a singleton ABI register interval.
def ADD16_FIXED_RHS_PSEUDO : AVMTwoAddr16Pseudo;
def SUB16_PSEUDO : AVMBinary16Pseudo<sub>;
def AND16_PSEUDO : AVMBinary16Pseudo<and> { let isCommutable = 1; }
def OR16_PSEUDO : AVMBinary16Pseudo<or> { let isCommutable = 1; }
def XOR16_PSEUDO : AVMBinary16Pseudo<xor> { let isCommutable = 1; }
def ADD32_PSEUDO : AVMBinary32Pseudo { let isCommutable = 1; }
// Preserve a consumed load as the tied destination of a wide accumulation.
def ADD32_FIXED_RHS_PSEUDO : AVMBinary32Pseudo;
def SUB32_PSEUDO : AVMBinary32Pseudo;
def AND32_PSEUDO : AVMBinary32Pseudo { let isCommutable = 1; }
def OR32_PSEUDO : AVMBinary32Pseudo { let isCommutable = 1; }
def XOR32_PSEUDO : AVMBinary32Pseudo { let isCommutable = 1; }
// Pointer addition uses the same full pair addition as integer arithmetic.
// Allow the two-address pass to overwrite a dead offset instead of copying a
// live base, so loop-invariant program addresses can stay in registers.
def PROG_ADD_PSEUDO : AVMBinary32Pseudo { let isCommutable = 1; }
def BSWAP32_PSEUDO : AVMUnary32Pseudo;

def FADD_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst),
    (ins Q2Only:$src1, Q3Only:$src2)> {
  let Constraints = "$dst = $src1";
  let isCommutable = 1;
}
def FSUB_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst),
    (ins Q2Only:$src1, Q3Only:$src2)> {
  let Constraints = "$dst = $src1";
}
def FMUL_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst),
    (ins Q2Only:$src1, Q3Only:$src2)> {
  let Constraints = "$dst = $src1";
  let isCommutable = 1;
}
def FDIV_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst),
    (ins Q2Only:$src1, Q3Only:$src2)> {
  let Constraints = "$dst = $src1";
}
def FMIN_PSEUDO : AVMBinary32Pseudo;
def FMAX_PSEUDO : AVMBinary32Pseudo;
def FNEG_PSEUDO : AVMUnary32Pseudo;
def FABS_PSEUDO : AVMUnary32Pseudo;
class AVMFFUnaryPseudo : AVMPureCodeGenPseudo<(outs Q2Only:$dst), (ins Q2Only:$src)> {
  let Constraints = "$dst = $src";
}
def FSQRT_PSEUDO : AVMFFUnaryPseudo;
def FTRUNC_PSEUDO : AVMFFUnaryPseudo;
def FFLOOR_PSEUDO : AVMFFUnaryPseudo;
def FCEIL_PSEUDO : AVMFFUnaryPseudo;
def FROUND_PSEUDO : AVMFFUnaryPseudo;
def FMOD_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst), (ins Q2Only:$src1, Q3Only:$src2)> { let Constraints = "$dst = $src1"; }
def FREMPIO2_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst, R6Only:$quadrant), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FMA_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst), (ins Q2Only:$a, Q3Only:$b, Q0Only:$c)> { let Constraints = "$dst = $a"; }
def S16TOF_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst), (ins R4Only:$src)>;
def U16TOF_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst), (ins R4Only:$src)>;
def S32TOF_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def U32TOF_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FTOS16_PSEUDO : AVMPureCodeGenPseudo<(outs R4Only:$dst), (ins Q2Only:$src)>;
def FTOU16_PSEUDO : AVMPureCodeGenPseudo<(outs R4Only:$dst), (ins Q2Only:$src)>;
def FTOS32_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FTOU32_PSEUDO : AVMPureCodeGenPseudo<(outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FCMP_PSEUDO : AVMPureCodeGenPseudo<(outs R6Only:$dst), (ins Q2Only:$left, Q3Only:$right)>;

// Typed semantic system-service pseudos.  AVMMCInstLower maps these to the
// corresponding SYS encoding only after physical allocation.  Memory pseudos
// intentionally carry only their precise load/store effects and are not calls.
class AVMSystemServicePseudo<dag Outs, dag Ins>
    : AVMCodeGenPseudo<Outs, Ins> {
  let Size = 2;
  let hasSideEffects = 0;
}

let hasSideEffects = 1 in {
def SYS_DEBUG_PUTC_PSEUDO
    : AVMSystemServicePseudo<(outs), (ins GPR16:$value)>;
def SYS_DEBUG_BREAK_PSEUDO
    : AVMSystemServicePseudo<(outs), (ins)>;
def SYS_MILLIS_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result), (ins)>;
def SYS_MILLIS32_PSEUDO
    : AVMSystemServicePseudo<(outs GPR32:$result), (ins)>;
def SYS_BUTTONS_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result), (ins)>;
def SYS_IDLE_PSEUDO
    : AVMSystemServicePseudo<(outs), (ins)>;
def SYS_GENERATE_RANDOM_SEED_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result), (ins)>;
def SYS_SAVE_PSEUDO
    : AVMSystemServicePseudo<(outs), (ins GPR16:$buffer, GPR16:$size)> {
  let mayLoad = 1;
}
def SYS_LOAD_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins GPR16:$buffer, GPR16:$size)> {
  let Constraints = "$result = $buffer";
  let mayStore = 1;
}
def SYS_SAVE_EXISTS_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result), (ins GPR16:$size)> {
  let Constraints = "$result = $size";
}
def SYS_DISPLAY_PSEUDO
    : AVMSystemServicePseudo<(outs), (ins GPR16:$clear)> {
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_SEND_DISPLAY_COMMAND_PSEUDO
    : AVMSystemServicePseudo<(outs), (ins GPR16:$cmd, GPR16:$size)> {
  let mayLoad = 1;
  let mayStore = 0;
}
}

let mayLoad = 0, mayStore = 0 in {
def SYS_GET_SYSTEM_WIDTH_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result), (ins)>;
def SYS_GET_SYSTEM_HEIGHT_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result), (ins)>;
def SYS_GET_SYSTEM_DISPLAY_TYPE_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result), (ins)>;
}

class AVMSpriteServicePseudo
    : AVMSystemServicePseudo<
          (outs),
          (ins GPR16:$x, GPR16:$y, ProgPtrGPR32:$sprite, GPR16:$frame)> {
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_DRAW_SPRITE_OVERWRITE_PSEUDO : AVMSpriteServicePseudo;
def SYS_DRAW_SPRITE_PLUS_MASK_PSEUDO : AVMSpriteServicePseudo;
def SYS_DRAW_SPRITE_SELF_MASKED_PSEUDO : AVMSpriteServicePseudo;
def SYS_DRAW_SPRITE_ERASE_PSEUDO : AVMSpriteServicePseudo;

class AVMSetSpriteServicePseudo
    : AVMSystemServicePseudo<
          (outs),
          (ins ProgPtrGPR32:$sprite)> {
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}
def SYS_SET_SPRITE_PSEUDO : AVMSetSpriteServicePseudo;

class AVMSpriteNoPtrServicePseudo
    : AVMSystemServicePseudo<
          (outs),
          (ins GPR16:$x, GPR16:$y, GPR16:$frame)> {
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_DRAW_OVERWRITE_PSEUDO : AVMSpriteNoPtrServicePseudo;
def SYS_DRAW_PLUS_MASK_PSEUDO : AVMSpriteNoPtrServicePseudo;
def SYS_DRAW_SELF_MASKED_PSEUDO : AVMSpriteNoPtrServicePseudo;
def SYS_DRAW_ERASE_PSEUDO : AVMSpriteNoPtrServicePseudo;

def SYS_DRAW_TILEMAP_PSEUDO
    : AVMSystemServicePseudo<
          (outs),
          (ins GPR16:$x, GPR16:$y, GPR16:$map, GPR16:$dims, GPR16:$stride,
               GPR16:$flags)> {
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

class AVMFilledRectServicePseudo
    : AVMSystemServicePseudo<
          (outs),
          (ins GPR16:$x, GPR16:$y, GPR16:$width, GPR16:$height)> {
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_DRAW_FILLED_RECT_WHITE_PSEUDO : AVMFilledRectServicePseudo;
def SYS_DRAW_FILLED_RECT_BLACK_PSEUDO : AVMFilledRectServicePseudo;

class AVMUnaryMathServicePseudo
    : AVMSystemServicePseudo<(outs GPR32:$result), (ins GPR32:$operand)> {
  let Constraints = "$result = $operand";
}
class AVMBinaryMathServicePseudo
    : AVMSystemServicePseudo<(outs GPR32:$result),
                             (ins GPR32:$operand0, GPR32:$operand1)> {
  let Constraints = "$result = $operand0";
}

def SYS_SINF_PSEUDO : AVMUnaryMathServicePseudo;
def SYS_COSF_PSEUDO : AVMUnaryMathServicePseudo;
def SYS_ATAN2F_PSEUDO : AVMBinaryMathServicePseudo;
def SYS_TANF_PSEUDO : AVMUnaryMathServicePseudo;
def SYS_EXPF_PSEUDO : AVMUnaryMathServicePseudo;
def SYS_LOGF_PSEUDO : AVMUnaryMathServicePseudo;
def SYS_LOG2F_PSEUDO : AVMUnaryMathServicePseudo;
def SYS_LOG10F_PSEUDO : AVMUnaryMathServicePseudo;
def SYS_POWF_PSEUDO : AVMBinaryMathServicePseudo;
def SYS_HYPOTF_PSEUDO : AVMBinaryMathServicePseudo;
def SYS_FMODF_PSEUDO : AVMBinaryMathServicePseudo;

def SYS_MEMCPY_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$dst),
                             (ins GPR16:$dst_in, GPR16:$src,
                                  GPR16:$size)> {
  let Constraints = "$dst = $dst_in";
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_MEMCPY_P_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$dst),
                             (ins GPR16:$dst_in, ProgPtrGPR32:$src,
                                  GPR16:$size)> {
  let Constraints = "$dst = $dst_in";
  let mayLoad = 1;
  let mayStore = 1;
}

// Keep constant setup out of register allocation. The register mask models
// service scratch registers; this is a memory operation, not a function call.
// Expand the address and length directly into physical registers after RA.
def CONST_COPY_P_PSEUDO
    : AVMCodeGenPseudo<(outs),
                       (ins R4Only:$dst, i32imm:$source, i16imm:$size,
                            variable_ops)> {
  let hasSideEffects = 0;
  let mayLoad = 1;
  let mayStore = 1;
  let Defs = [CC];
}

def SYS_MEMSET_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$dst),
                             (ins GPR16:$dst_in, GPR16:$value,
                                  GPR16:$size)> {
  let Constraints = "$dst = $dst_in";
  let mayStore = 1;
}

def SYS_MEMMOVE_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$dst),
                             (ins GPR16:$dst_in, GPR16:$src,
                                  GPR16:$size)> {
  let Constraints = "$dst = $dst_in";
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_MEMCMP_P_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins GPR16:$lhs, ProgPtrGPR32:$rhs,
                                  GPR16:$size)> {
  let Constraints = "$result = $lhs";
  let mayLoad = 1;
}

def SYS_STRCMP_P_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins GPR16:$lhs, ProgPtrGPR32:$rhs)> {
  let Constraints = "$result = $lhs";
  let mayLoad = 1;
}

def SYS_STRLEN_P_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins ProgPtrGPR32:$src)> {
  let mayLoad = 1;
}

def SYS_STRNCPY_P_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$dst),
                             (ins GPR16:$dst_in, ProgPtrGPR32:$src,
                                  GPR16:$size)> {
  let Constraints = "$dst = $dst_in";
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_STRNCAT_P_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$dst),
                             (ins GPR16:$dst_in, ProgPtrGPR32:$src,
                                  GPR16:$size)> {
  let Constraints = "$dst = $dst_in";
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_MEMCMP_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins GPR16:$lhs, GPR16:$rhs,
                                  GPR16:$size)> {
  let Constraints = "$result = $lhs";
  let mayLoad = 1;
}

def SYS_STRCMP_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins GPR16:$lhs, GPR16:$rhs)> {
  let Constraints = "$result = $lhs";
  let mayLoad = 1;
}

def SYS_STRLEN_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins GPR16:$src)> {
  let Constraints = "$result = $src";
  let mayLoad = 1;
}

def SYS_STRNCPY_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$dst),
                             (ins GPR16:$dst_in, GPR16:$src,
                                  GPR16:$size)> {
  let Constraints = "$dst = $dst_in";
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_STRNCAT_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$dst),
                             (ins GPR16:$dst_in, GPR16:$src,
                                  GPR16:$size)> {
  let Constraints = "$dst = $dst_in";
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_VSNPRINTF_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins GPR16:$dst, GPR16:$size,
                                  GPR16:$format, GPR16:$ap)> {
  let Constraints = "$result = $dst";
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_VSNPRINTF_P_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins GPR16:$dst, GPR16:$size,
                                  ProgPtrGPR32:$format, GPR16:$ap)> {
  let Constraints = "$result = $dst";
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_DEBUG_PRINTFV_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins GPR16:$format, GPR16:$ap)> {
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_DEBUG_PRINTFV_P_PSEUDO
    : AVMSystemServicePseudo<(outs GPR16:$result),
                             (ins ProgPtrGPR32:$format, GPR16:$ap)> {
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_SET_TEXT_FONT_PSEUDO
    : AVMSystemServicePseudo<(outs), (ins ProgPtrGPR32:$font)> {
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_SET_TEXT_MODE_PSEUDO
    : AVMSystemServicePseudo<(outs), (ins GPR16:$mode)> {
  let hasSideEffects = 1;
  let mayStore = 1;
}

class AVMDrawTextServicePseudo<dag Ins>
    : AVMSystemServicePseudo<(outs GPR32:$cursor), Ins> {
  let hasSideEffects = 1;
  let mayLoad = 1;
  let mayStore = 1;
}

def SYS_DRAW_TEXT_PSEUDO
    : AVMDrawTextServicePseudo<
          (ins GPR16:$x, GPR16:$y, GPR16:$string)>;

def SYS_DRAW_TEXT_P_PSEUDO
    : AVMDrawTextServicePseudo<
          (ins GPR16:$x, GPR16:$y, ProgPtrGPR32:$string)>;

def SYS_DRAW_TEXTFV_PSEUDO
    : AVMDrawTextServicePseudo<
          (ins GPR16:$x, GPR16:$y, GPR16:$format, GPR16:$ap)>;

def SYS_DRAW_TEXTFV_P_PSEUDO
    : AVMDrawTextServicePseudo<
          (ins GPR16:$x, GPR16:$y, ProgPtrGPR32:$format, GPR16:$ap)>;

def INC16_PSEUDO : AVMUnary16Pseudo;
def DEC16_PSEUDO : AVMUnary16Pseudo;
def ADDIS8_PSEUDO
    : AVMRematCodeGenPseudo<(outs GPR16:$dst),
                            (ins GPR16:$src, i16imm:$imm)> {
  let Constraints = "$dst = $src";
}

def MUL8_PSEUDO : AVMUpperTwoAddr16Pseudo;
def MULU8W_PSEUDO : AVMUpperTwoAddr16Pseudo;
// Full-word operands proven to fit in unsigned bytes may use MUL16 when
// register allocation chooses a register outside the compact upper bank.
def MULU8W_FLEX_PSEUDO : AVMTwoAddr16Pseudo;
def MULS8W_PSEUDO : AVMUpperTwoAddr16Pseudo;
def MULSU8W_PSEUDO : AVMUpperTwoAddr16Pseudo;
def MUL16_PSEUDO : AVMTwoAddr16Pseudo;
def UDIV16_PSEUDO : AVMTwoAddr16Pseudo;
def UREM16_PSEUDO : AVMTwoAddr16Pseudo;
def SDIV16_PSEUDO : AVMTwoAddr16Pseudo;
def SREM16_PSEUDO : AVMTwoAddr16Pseudo;

def SHL16_SMALL_PSEUDO
    : AVMPureCodeGenPseudo<(outs GPR16:$dst),
                       (ins GPR16:$src, i16imm:$count)> {
  let Constraints = "$dst = $src";
}
def LSR16_1_PSEUDO : AVMUnary16Pseudo;
def ASR16_1_PSEUDO : AVMUnary16Pseudo;
def BOOL16_PSEUDO : AVMUnary16Pseudo;
def LSL16I_PSEUDO : AVMUpperUnary16ImmPseudo;
def LSR16I_PSEUDO : AVMUpperUnary16ImmPseudo;
def ASR16I_PSEUDO : AVMUpperUnary16ImmPseudo;
def SHL16V_PSEUDO : AVMUpperTwoAddr16Pseudo;
def LSR16V_PSEUDO : AVMUpperTwoAddr16Pseudo;
def ASR16V_PSEUDO : AVMUpperTwoAddr16Pseudo;

class AVMCCProducerPseudo<dag Ins> : AVMPureCodeGenPseudo<(outs), Ins> {
  let Defs = [CC];
}

def CMP16_PSEUDO
    : AVMCCProducerPseudo<(ins GPR16:$left, GPR16:$right)>;
def CMP32_PSEUDO
    : AVMCCProducerPseudo<(ins GPR32:$left, GPR32:$right)>;
def CMPIS8_PSEUDO
    : AVMCCProducerPseudo<(ins GPR16:$left, i16imm:$right)>;
def TST8_PSEUDO : AVMCCProducerPseudo<(ins GPR16:$value)>;
def TST16_PSEUDO : AVMCCProducerPseudo<(ins GPR16:$value)>;

def CSET_PSEUDO
    : AVMPureCodeGenPseudo<(outs GPR16:$dst), (ins i16imm:$cond)> {
  let Uses = [CC];
}

def CMOV16_PSEUDO
    : AVMPureCodeGenPseudo<(outs GPR16:$dst),
                       (ins GPR16:$true_value, GPR16:$false_value,
                            i16imm:$cond)> {
  let Constraints = "$dst = $false_value";
  let Uses = [CC];
  let isSelect = 1;
}

def CMOV32_PSEUDO
    : AVMPureCodeGenPseudo<(outs GPR32:$dst),
                       (ins GPR32:$true_value, GPR32:$false_value,
                            i16imm:$cond)> {
  let Constraints = "$dst = $false_value";
  let Uses = [CC];
  let isSelect = 1;
}

def BR_CC_PSEUDO
    : AVMCodeGenPseudo<(outs),
                       (ins AVMBranchTarget:$target, i16imm:$cond)> {
  let Uses = [CC];
  let isBranch = 1;
  let isTerminator = 1;
}

def JMP_PSEUDO
    : AVMCodeGenPseudo<(outs), (ins AVMBranchTarget:$target)> {
  let isBranch = 1;
  let isTerminator = 1;
  let isBarrier = 1;
}
def RET_PSEUDO : AVMCodeGenPseudo<(outs), (ins), [(AVMretglue)]> {
  let isReturn = 1;
  let isTerminator = 1;
  let isBarrier = 1;
  let Uses = [SP];
  let Defs = [SP];
  let mayLoad = 1;
}

let Defs = [SP], Uses = [SP] in {
def ADJCALLSTACKDOWN
    : AVMCodeGenPseudo<(outs), (ins i16imm:$amt, i16imm:$amt2),
                       [(AVMcallseq_start timm:$amt, timm:$amt2)]>;
def ADJCALLSTACKUP
    : AVMCodeGenPseudo<(outs), (ins i16imm:$amt, i16imm:$amt2),
                       [(AVMcallseq_end timm:$amt, timm:$amt2)]>;
}

class AVMCallPseudo<dag Ins> : AVMCodeGenPseudo<(outs), Ins> {
  let isCall = 1;
  let Uses = [SP];
  let Defs = [SP, CC];
  let mayStore = 1;
}

def CALL_DIRECT_PSEUDO
    : AVMCallPseudo<(ins AVMImm24:$target, i16imm:$stackbytes,
                        i32imm:$stacktargets, variable_ops)>;
def CALL_INDIRECT_PSEUDO
    : AVMCallPseudo<(ins GPR32:$target, i16imm:$stackbytes,
                        i32imm:$stacktargets, variable_ops)>;

// Keep these return-like through PEI so the ordinary epilogue precedes the
// transfer. The indirect target is explicitly copied to a free upper pair.
class AVMTailCallPseudo<dag Ins> : AVMCodeGenPseudo<(outs), Ins> {
  let isCall = 1;
  let isReturn = 1;
  let isTerminator = 1;
  let isBarrier = 1;
  let Uses = [SP];
}
def TAILCALL_DIRECT_PSEUDO
    : AVMTailCallPseudo<(ins AVMImm24:$target, i16imm:$stackbytes,
                            i32imm:$stacktargets, variable_ops)>;
def TAILCALL_INDIRECT_PSEUDO
    : AVMTailCallPseudo<(ins UpperGPR32:$target, i16imm:$stackbytes,
                            i32imm:$stacktargets, variable_ops)>;

// Zero-size, post-RA metadata. It must survive dead-instruction elimination.
def STACKCALL : AVMCodeGenPseudo<(outs), (ins i16imm:$stackbytes,
                                           i32imm:$stacktargets)> {
  let hasSideEffects = 1;
  let Size = 0;
}

// Fixed-object addresses do not depend on the current SP value: frame-index
// elimination accounts for call adjustments and chooses FP for dynamic frames.
// LEASP is cheap enough to keep CSE conservative across branches. The target
// LICM hook permits sharing a loop base when register pressure allows it.
def FRAMEADDR_PSEUDO
    : AVMPureCodeGenPseudo<(outs PTR16:$dst),
                           (ins i16imm:$fi, i16imm:$offset)> {
  let Size = 3;
  let isAsCheapAsAMove = 1;
}

def DATA_ADDR_PSEUDO
    : AVMRematCodeGenPseudo<(outs PTR16:$dst), (ins AVMDataAddr16:$addr)>;

class AVMIndirectLoadPseudo
    : AVMMemoryCodeGenPseudo<(outs GPR16:$dst), (ins PTR16:$addr)> {
  let mayLoad = 1;
}
class AVMIndirectStorePseudo
    : AVMMemoryCodeGenPseudo<(outs), (ins PTR16:$addr, GPR16:$src)> {
  let mayStore = 1;
}
class AVMIndirectPairLoadPseudo
    : AVMMemoryCodeGenPseudo<(outs GPR32:$dst), (ins PTR16:$addr)> {
  let mayLoad = 1;
}
class AVMIndirectPairStorePseudo
    : AVMMemoryCodeGenPseudo<(outs), (ins PTR16:$addr, GPR32:$src)> {
  let mayStore = 1;
}
class AVMPostIncLoadPseudo
    : AVMMemoryCodeGenPseudo<(outs GPR16:$dst, PTR16:$addr),
                       (ins PTR16:$addr_in)> {
  let Constraints = "@earlyclobber $dst, $addr = $addr_in";
  let mayLoad = 1;
}
class AVMPostIncStorePseudo
    : AVMMemoryCodeGenPseudo<(outs PTR16:$addr),
                       (ins PTR16:$addr_in, GPR16:$src)> {
  let Constraints = "$addr = $addr_in";
  let mayStore = 1;
}
class AVMPreDecLoadPseudo
    : AVMMemoryCodeGenPseudo<(outs GPR16:$dst, PTR16:$addr),
                       (ins PTR16:$addr_in)> {
  let Constraints = "@earlyclobber $dst, $addr = $addr_in";
  let mayLoad = 1;
}
class AVMPreDecStorePseudo
    : AVMMemoryCodeGenPseudo<(outs PTR16:$addr),
                       (ins PTR16:$addr_in, GPR16:$src)> {
  let Constraints = "$addr = $addr_in";
  let mayStore = 1;
}
class AVMAbsoluteLoadPseudo
    : AVMMemoryCodeGenPseudo<(outs GPR16:$dst), (ins AVMDataAddr16:$addr)> {
  let mayLoad = 1;
}
class AVMAbsoluteStorePseudo
    : AVMMemoryCodeGenPseudo<(outs), (ins AVMDataAddr16:$addr, GPR16:$src)> {
  let mayStore = 1;
}
class AVMDisplacedLoadPseudo
    : AVMMemoryCodeGenPseudo<(outs GPR16:$dst),
                       (ins PTR16:$addr, i16imm:$disp)> {
  let mayLoad = 1;
}
class AVMDisplacedStorePseudo
    : AVMMemoryCodeGenPseudo<(outs),
                       (ins PTR16:$addr, i16imm:$disp, GPR16:$src)> {
  let mayStore = 1;
}

def LOAD8U_PSEUDO : AVMIndirectLoadPseudo;
def LOAD16_PSEUDO : AVMIndirectLoadPseudo;
def STORE8_PSEUDO : AVMIndirectStorePseudo;
def STORE16_PSEUDO : AVMIndirectStorePseudo;
def LOAD8U_DISP_PSEUDO : AVMDisplacedLoadPseudo;
def LOAD16_DISP_PSEUDO : AVMDisplacedLoadPseudo;
def STORE8_DISP_PSEUDO : AVMDisplacedStorePseudo;
def STORE16_DISP_PSEUDO : AVMDisplacedStorePseudo;
def LOAD32_PSEUDO : AVMIndirectPairLoadPseudo;
def STORE32_PSEUDO : AVMIndirectPairStorePseudo;
def LOAD24_PSEUDO
    : AVMMemoryCodeGenPseudo<(outs GPR32:$dst, PTR16:$addr),
                       (ins PTR16:$addr_in)> {
  let Constraints = "@earlyclobber $dst, $addr = $addr_in";
  let mayLoad = 1;
}
def STORE24_PSEUDO
    : AVMMemoryCodeGenPseudo<(outs PTR16:$addr),
                       (ins PTR16:$addr_in, GPR32:$src)> {
  let Constraints = "$addr = $addr_in";
  let mayStore = 1;
}
def LOAD8U_POST_PSEUDO : AVMPostIncLoadPseudo;
def LOAD16_POST_PSEUDO : AVMPostIncLoadPseudo;
def STORE8_POST_PSEUDO : AVMPostIncStorePseudo;
def STORE16_POST_PSEUDO : AVMPostIncStorePseudo;
def LOAD8U_PRE_PSEUDO : AVMPreDecLoadPseudo;
def LOAD16_PRE_PSEUDO : AVMPreDecLoadPseudo;
def STORE8_PRE_PSEUDO : AVMPreDecStorePseudo;
def STORE16_PRE_PSEUDO : AVMPreDecStorePseudo;
def ABS_LOAD8U_PSEUDO : AVMAbsoluteLoadPseudo;
def ABS_LOAD16_PSEUDO : AVMAbsoluteLoadPseudo;
def ABS_STORE8_PSEUDO : AVMAbsoluteStorePseudo;
def ABS_STORE16_PSEUDO : AVMAbsoluteStorePseudo;

class AVMProgramLoadScalarPseudo
    : AVMMemoryCodeGenPseudo<(outs GPR16:$dst), (ins GPR32:$addr)> {
  let mayLoad = 1;
}
class AVMProgramLoadPairPseudo
    : AVMMemoryCodeGenPseudo<(outs GPR32:$dst), (ins GPR32:$addr)> {
  let mayLoad = 1;
}
class AVMProgramPostLoadScalarPseudo
    : AVMMemoryCodeGenPseudo<(outs GPR16:$dst, GPR32:$addr),
                       (ins GPR32:$addr_in)> {
  let Constraints = "@earlyclobber $dst, $addr = $addr_in";
  let mayLoad = 1;
}
class AVMProgramPostLoadPairPseudo
    : AVMMemoryCodeGenPseudo<(outs GPR32:$dst, GPR32:$addr),
                       (ins GPR32:$addr_in)> {
  let Constraints = "@earlyclobber $dst, $addr = $addr_in";
  let mayLoad = 1;
}

def PLOAD8U_PSEUDO : AVMProgramLoadScalarPseudo;
def PLOAD8S_PSEUDO : AVMProgramLoadScalarPseudo;
def PLOAD16_PSEUDO : AVMProgramLoadScalarPseudo;
def PLOAD24_PSEUDO : AVMProgramLoadPairPseudo;
def PLOAD32_PSEUDO : AVMProgramLoadPairPseudo;
def PLOAD8U_POST_PSEUDO : AVMProgramPostLoadScalarPseudo;
def PLOAD16_POST_PSEUDO : AVMProgramPostLoadScalarPseudo;
def PLOAD24_POST_PSEUDO : AVMProgramPostLoadPairPseudo;
def PLOAD32_POST_PSEUDO : AVMProgramPostLoadPairPseudo;

def ZEXT8_PSEUDO
    : AVMPureCodeGenPseudo<(outs GPR16:$dst), (ins GPR16:$src)> {
  let Constraints = "$dst = $src";
}

class AVMStackLoadPseudo<RegisterClass RC>
    : AVMMemoryCodeGenPseudo<(outs RC:$dst),
                       (ins i16imm:$fi, i16imm:$offset)> {
  let Uses = [SP];
  let mayLoad = 1;
}
class AVMStackStorePseudo<RegisterClass RC>
    : AVMMemoryCodeGenPseudo<(outs),
                       (ins i16imm:$fi, i16imm:$offset, RC:$src)> {
  let Uses = [SP];
  let mayStore = 1;
}

def STACK_LOAD8U_PSEUDO : AVMStackLoadPseudo<GPR16>;
def STACK_LOAD8S_PSEUDO : AVMStackLoadPseudo<GPR16>;
def STACK_LOAD16_PSEUDO : AVMStackLoadPseudo<GPR16>;
def STACK_LOAD24_PSEUDO : AVMStackLoadPseudo<GPR32>;
def STACK_LOAD32_PSEUDO : AVMStackLoadPseudo<GPR32>;
def STACK_STORE8_PSEUDO : AVMStackStorePseudo<GPR16>;
def STACK_STORE16_PSEUDO : AVMStackStorePseudo<GPR16>;
def STACK_STORE24_PSEUDO : AVMStackStorePseudo<GPR32>;
def STACK_STORE32_PSEUDO : AVMStackStorePseudo<GPR32>;

class AVMOutgoingStorePseudo<RegisterClass RC>
    : AVMMemoryCodeGenPseudo<(outs), (ins i16imm:$offset, RC:$src)> {
  let Uses = [SP];
  let mayStore = 1;
}

def OUT_STORE8_PSEUDO : AVMOutgoingStorePseudo<GPR16>;
def OUT_STORE16_PSEUDO : AVMOutgoingStorePseudo<GPR16>;
def OUT_STORE24_PSEUDO : AVMOutgoingStorePseudo<GPR32>;
def OUT_STORE32_PSEUDO : AVMOutgoingStorePseudo<GPR32>;

def MOV : AVMCompactMoveInst<"mov $dst, $src", 0x0>;
def MOV_RR : AVMFullMoveInst<"mov $dst, $src">;
def CMP_RR : AVMFullCompareInst<"cmp $left, $right">;
def ADD_RR : AVMFullArithmeticInst<"add $src1, $src2">;
def SUB_RR : AVMFullArithmeticInst<"sub $src1, $src2">;
def AND_RR : AVMFullBitwiseInst<"and $src1, $src2">;
def OR_RR : AVMFullBitwiseInst<"or $src1, $src2">;
def XOR_RR : AVMFullBitwiseInst<"xor $src1, $src2">;
def MUL16 : AVMFullMultiply16Inst<"mul16 $src1, $src2">;
def UDIV16 : AVMFullDivide16Inst<"udiv16 $src1, $src2">;
def UREM16 : AVMFullDivide16Inst<"urem16 $src1, $src2">;
def SDIV16 : AVMFullDivide16Inst<"sdiv16 $src1, $src2">;
def SREM16 : AVMFullDivide16Inst<"srem16 $src1, $src2">;
def ZEXT8 : AVMUnaryFullRegInst<"zext8 $dst">;
def SWAP8 : AVMUnaryFullRegInst<"swap8 $dst">;
def GETSP : AVMGetSPInst<"getsp $dst">;
def SETSP : AVMSetSPInst<"setsp $src">;
def ADD : AVMCompactTwoAddrInst<"add $dst, $src", 0x1>;
def SUB : AVMCompactTwoAddrInst<"sub $dst, $src", 0x2>;
def CMP : AVMCompactCompareInst<"cmp $left, $right", 0x3>;
def LD8U : AVMCompactLoadInst<"ld8u $dst, [$addr]", 0x4>;
def ST8 : AVMCompactStoreInst<"st8 [$addr], $src", 0x5>;
def F3ST8 : AVMF3StoreInst<"st8 [$addr], $src">;
def F6ST8_POST : AVMF6PostStoreInst<"st8 [$addr_in+], $src">;
def F5LD8U : AVMF5LoadInst<"ld8u $dst, [$addr]">;
def F5LD16 : AVMF5LoadInst<"ld16 $dst, [$addr]">;
def F5ST16 : AVMF5StoreInst<"st16 [$addr], $src">;
def F7LD8U_POST : AVMF7LoadInst<"ld8u $dst, [$addr+]">;
def F7LD16_POST : AVMF7LoadInst<"ld16 $dst, [$addr+]">;
def F7ST16_POST : AVMF7StoreInst<"st16 [$addr+], $src">;
def ADD32 : AVMF7PairArithmeticInst<"add32 $dst, $src2">;
def SUB32 : AVMF7PairArithmeticInst<"sub32 $dst, $src2">;
def LSR32_1 : AVMF7PairUnaryInst<"lsr32.1 $dst">;
def ASR32_1 : AVMF7PairUnaryInst<"asr32.1 $dst">;
def BOOL : AVMF7BoolInst<"bool $dst">;
def MOV32 : AVMMov32Inst<"mov32 $dst, $src"> {
  let isPseudo = 1;
  let hasNoSchedulingInfo = 1;
}
def MOV32_F2 : AVMMov32Inst<"mov32 $dst, $src">;
def FADD : AVMFFBinaryInst<"fadd">;
def FSUB : AVMFFBinaryInst<"fsub">;
def FMUL : AVMFFBinaryInst<"fmul">;
def FDIV : AVMFFBinaryInst<"fdiv">;
def FSQRT : AVMFFFixedInst<"fsqrt", (outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FTRUNC : AVMFFFixedInst<"ftrunc", (outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FFLOOR : AVMFFFixedInst<"ffloor", (outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FCEIL : AVMFFFixedInst<"fceil", (outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FROUND : AVMFFFixedInst<"fround", (outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FMOD : AVMFFBinaryInst<"fmod"> { }
def FREMPIO2 : AVMFFFixedInst<"frempio2", (outs Q2Only:$dst, R6Only:$quadrant), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FMA : AVMFFFixedInst<"fma", (outs Q2Only:$dst), (ins Q2Only:$a, Q3Only:$b, Q0Only:$c)> { let Constraints = "$dst = $a"; }
def FNEG : AVMFFUnaryInst<"fneg $dst">;
def FABS : AVMFFUnaryInst<"fabs $dst">;
def S16TOF : AVMFFFixedInst<"s16tof", (outs Q2Only:$dst), (ins R4Only:$src)>;
def U16TOF : AVMFFFixedInst<"u16tof", (outs Q2Only:$dst), (ins R4Only:$src)>;
def FTOS16 : AVMFFFixedInst<"ftos16", (outs R4Only:$dst), (ins Q2Only:$src)>;
def FTOU16 : AVMFFFixedInst<"ftou16", (outs R4Only:$dst), (ins Q2Only:$src)>;
def S32TOF : AVMFFFixedInst<"s32tof", (outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def U32TOF : AVMFFFixedInst<"u32tof", (outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FTOS32 : AVMFFFixedInst<"ftos32", (outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FTOU32 : AVMFFFixedInst<"ftou32", (outs Q2Only:$dst), (ins Q2Only:$src)> { let Constraints = "$dst = $src"; }
def FCMP : AVMFFFixedInst<"fcmp", (outs R6Only:$dst), (ins Q2Only:$left, Q3Only:$right)>;

// The MC view has no encoded operands. Implicit physical uses/defs let
// scheduling and analysis tools model the fixed ABI, including partial aliases.
// Machine instructions retain explicit singleton operands through allocation.
class AVMFFMCInst<string Asm, list<Register> Inputs, list<Register> Outputs>
    : AVMInst<Asm, 2> {
  let Uses = Inputs;
  let Defs = Outputs;
}
def FADD_MC : AVMFFMCInst<"fadd", [R4R5, R6R7], [R4R5]>;
def FSUB_MC : AVMFFMCInst<"fsub", [R4R5, R6R7], [R4R5]>;
def FMUL_MC : AVMFFMCInst<"fmul", [R4R5, R6R7], [R4R5]>;
def FDIV_MC : AVMFFMCInst<"fdiv", [R4R5, R6R7], [R4R5]>;
def FSQRT_MC : AVMFFMCInst<"fsqrt", [R4R5], [R4R5]> { }
def FTRUNC_MC : AVMFFMCInst<"ftrunc", [R4R5], [R4R5]> { }
def FFLOOR_MC : AVMFFMCInst<"ffloor", [R4R5], [R4R5]> { }
def FCEIL_MC : AVMFFMCInst<"fceil", [R4R5], [R4R5]> { }
def FROUND_MC : AVMFFMCInst<"fround", [R4R5], [R4R5]> { }
def FMOD_MC : AVMFFMCInst<"fmod", [R4R5, R6R7], [R4R5]> { }
def FREMPIO2_MC : AVMFFMCInst<"frempio2", [R4R5], [R4R5, R6]> { }
def FMA_MC : AVMFFMCInst<"fma", [R4R5, R6R7, R0R1], [R4R5]> { }
def S16TOF_MC : AVMFFMCInst<"s16tof", [R4], [R4R5]>;
def U16TOF_MC : AVMFFMCInst<"u16tof", [R4], [R4R5]>;
def FTOS16_MC : AVMFFMCInst<"ftos16", [R4R5], [R4]>;
def FTOU16_MC : AVMFFMCInst<"ftou16", [R4R5], [R4]>;
def S32TOF_MC : AVMFFMCInst<"s32tof", [R4R5], [R4R5]>;
def U32TOF_MC : AVMFFMCInst<"u32tof", [R4R5], [R4R5]>;
def FTOS32_MC : AVMFFMCInst<"ftos32", [R4R5], [R4R5]>;
def FTOU32_MC : AVMFFMCInst<"ftou32", [R4R5], [R4R5]>;
def FCMP_MC : AVMFFMCInst<"fcmp", [R4R5, R6R7], [R6]>;

// The count header can be followed by .float/.long data. The disassembler
// includes those coefficients as variadic operands for lossless round trips.
def FPOLY : AVMInst<"fpoly $count", 3, (ins AVMImm8:$count, variable_ops)> {
  let Uses = [R4R5];
  let Defs = [R4R5];
  let hasNoSchedulingInfo = 1; // Variable count and data-dependent FP helpers.
}
def MULU8W : AVMF3WideningMultiplyInst<"mulu8.w $dst, $src2">;
def MULS8W : AVMF3WideningMultiplyInst<"muls8.w $dst, $src2">;
def MULSU8W : AVMF3WideningMultiplyInst<"mulsu8.w $dst, $src2">;
def LD16 : AVMCompactLoadInst<"ld16 $dst, [$addr]", 0x6>;
def ST16 : AVMCompactStoreInst<"st16 [$addr], $src", 0x7>;
def AND : AVMCompactTwoAddrInst<"and $dst, $src", 0x8>;
def OR : AVMCompactTwoAddrInst<"or $dst, $src", 0x9>;
def XOR : AVMCompactTwoAddrInst<"xor $dst, $src", 0xa>;

def PUSH16 : AVMPush16Inst<"push16 $reg", 0xb0>;
def POP16 : AVMPop16Inst<"pop16 $reg", 0xb8>;

def LDI8 : AVMCompactRegU8Inst<"ldi8 $reg, $imm">;
def LDI16 : AVMCompactRegU16Inst<"ldi16 $reg, $imm">;
def ADDIS8 : AVMCompactRegS8TwoAddrInst<"addi.s8 $dst, $imm">;
def CMPIS8 : AVMCompactCompareIS8Inst<"cmpi.s8 $reg, $imm">;

def COLDLDI8 : AVMColdRegImm8Inst<"ldi8 $reg, $imm">;
def COLDLDI16 : AVMColdRegImm16Inst<"ldi16 $reg, $imm">;
def COLDADDIS8 : AVMColdRegS8TwoAddrInst<"addi.s8 $dst, $imm">;
def COLDCMPIS8 : AVMColdCompareIS8Inst<"cmpi.s8 $reg, $imm">;
def LEASP : AVMStackRegU8Inst<"leasp $reg, $imm"> { let Uses = [SP]; }
def LDSP8U : AVMStackLoadInst<"ldsp8u $reg, [sp+$offset]">;
def LDSP8U_COMPACT : AVMCompactStackLoadInst<"ldsp8u $dst, [sp+$offset]">;
def LDSP8S : AVMStackLoadInst<"ldsp8s $reg, [sp+$offset]">;
def STSP8 : AVMStackStoreInst<"stsp8 [sp+$offset], $reg">;
def STSP8_COMPACT : AVMCompactStackStoreInst<"stsp8 [sp+$offset], $reg">;
def LDSP16 : AVMStackLoadInst<"ldsp16 $reg, [sp+$offset]">;
def STSP16 : AVMStackStoreInst<"stsp16 [sp+$offset], $reg">;
def LDSP16_COMPACT : AVMCompactStackLoadInst<"ldsp16 $dst, [sp+$offset]">;
def STSP16_COMPACT : AVMCompactStackStoreInst<"stsp16 [sp+$offset], $reg">;
def LSL16_1 : AVMF4UnaryFullRegInst<"lsl16.1 $dst">;
def LSR16_1 : AVMF4UnaryFullRegInst<"lsr16.1 $dst">;
def ASR16_1 : AVMF4UnaryFullRegInst<"asr16.1 $dst">;
def NOT16 : AVMF4UnaryFullRegInst<"not16 $dst">;
def TST8 : AVMF4TestFullRegInst<"tst8 $reg">;
def INC16 : AVMF4UnaryFullRegInst<"inc16 $dst">;
def DEC16 : AVMF4UnaryFullRegInst<"dec16 $dst">;
def BSWAP16 : AVMF6UnaryFullRegInst<"bswap16 $dst">;
def TST16 : AVMF6TestFullRegInst<"tst16 $reg">;
def MUL8 : AVMF6MultiplyInst<"mul8 $dst, $src2">;
def SEXT8 : AVMF6UnaryFullRegInst<"sext8 $dst">;
def NEG16 : AVMF6UnaryFullRegInst<"neg16 $dst">;

def CSET_EQ : AVMCSetInst<"cset.eq $dst">;
def CSET_NE : AVMCSetInst<"cset.ne $dst">;
def CSET_ULT : AVMCSetInst<"cset.ult $dst">;
def CSET_UGE : AVMCSetInst<"cset.uge $dst">;
def CSET_SLT : AVMCSetInst<"cset.slt $dst">;
def CSET_SGE : AVMCSetInst<"cset.sge $dst">;

def CMOV_EQ : AVMConditionalMoveInst<"cmov.eq $dst, $src2">;
def CMOV_NE : AVMConditionalMoveInst<"cmov.ne $dst, $src2">;
def CMOV_ULT : AVMConditionalMoveInst<"cmov.ult $dst, $src2">;
def CMOV_UGE : AVMConditionalMoveInst<"cmov.uge $dst, $src2">;
def CMOV_SLT : AVMConditionalMoveInst<"cmov.slt $dst, $src2">;
def CMOV_SGE : AVMConditionalMoveInst<"cmov.sge $dst, $src2">;

def SHL16V : AVMCompactVariableShiftInst<"shl16v $dst, $count">;
def LSR16V : AVMCompactVariableShiftInst<"lsr16v $dst, $count">;
def ASR16V : AVMCompactVariableShiftInst<"asr16v $dst, $count">;
def LSL16I : AVMCompactImmediateShiftInst<"lsl16i $dst, $count">;
def LSR16I : AVMCompactImmediateShiftInst<"lsr16i $dst, $count">;
def ASR16I : AVMCompactImmediateShiftInst<"asr16i $dst, $count">;

def LDM8U : AVMAbsoluteDataLoadInst<"ldm8u $reg, [$addr]">;
def STM8 : AVMAbsoluteDataStoreInst<"stm8 [$addr], $reg">;
def LDM16 : AVMAbsoluteDataLoadInst<"ldm16 $reg, [$addr]">;
def STM16 : AVMAbsoluteDataStoreInst<"stm16 [$addr], $reg">;
def LDM8U_PAGED : AVMAbsoluteDataLoadInst<"ldm8u $reg, [$addr]", 3>;
def STM8_PAGED : AVMAbsoluteDataStoreInst<"stm8 [$addr], $reg", 3>;
def LDM16_PAGED : AVMAbsoluteDataLoadInst<"ldm16 $reg, [$addr]", 3>;
def STM16_PAGED : AVMAbsoluteDataStoreInst<"stm16 [$addr], $reg", 3>;

def LDP8U : AVMProgramLoadScalarInst<"ldp8u $dst, [$addr]">;
def LDP8S : AVMProgramLoadScalarInst<"ldp8s $dst, [$addr]">;
def LDP16 : AVMProgramLoadScalarInst<"ldp16 $dst, [$addr]">;
def LDP24 : AVMProgramLoadPairInst<"ldp24 $dst, [$addr]">;
def LDP32 : AVMProgramLoadPairInst<"ldp32 $dst, [$addr]">;
def LDP8U_POST : AVMProgramPostLoadScalarInst<"ldp8u $dst, [$addr+]">;
def LDP16_POST : AVMProgramPostLoadScalarInst<"ldp16 $dst, [$addr+]">;
def LDP24_POST : AVMProgramPostLoadPairInst<"ldp24 $dst, [$addr+]">;
def LDP32_POST : AVMProgramPostLoadPairInst<"ldp32 $dst, [$addr+]">;

def CMP32 : AVMColdPairPairInst<"cmp32 $left, $right"> {
  let Defs = [CC];
}
def LD32 : AVMColdPairLoadInst<"ld32 $dst, [$addr]">;
def ST32 : AVMColdPairStoreInst<"st32 [$addr], $src">;

def GPLD8U_POST : AVMGeneralPointerPostLoadInst<"ld8u $dst, [$addr_in+]">;
def GPLD16_POST : AVMGeneralPointerPostLoadInst<"ld16 $dst, [$addr_in+]">;
def GPST8_POST : AVMGeneralPointerPostStoreInst<"st8 [$addr_in+], $src">;
def GPST16_POST : AVMGeneralPointerPostStoreInst<"st16 [$addr_in+], $src">;

def DPLD8U : AVMDisplacedDataLoadInst<"ld8u $dst, [$addr+$disp]">;
def DPLD16 : AVMDisplacedDataLoadInst<"ld16 $dst, [$addr+$disp]">;
def DPST8 : AVMDisplacedDataStoreInst<"st8 [$addr+$disp], $src">;
def DPST16 : AVMDisplacedDataStoreInst<"st16 [$addr+$disp], $src">;

def BREQ8 : AVMConditionalRel8ControlInst<"breq8 $rel"> { let Uses = [CC]; }
def BRNE8 : AVMConditionalRel8ControlInst<"brne8 $rel"> { let Uses = [CC]; }
def BRULT8 : AVMConditionalRel8ControlInst<"brult8 $rel"> { let Uses = [CC]; }
def BRSLT8 : AVMConditionalRel8ControlInst<"brslt8 $rel"> { let Uses = [CC]; }
def BRUGE8 : AVMConditionalRel8ControlInst<"bruge8 $rel"> { let Uses = [CC]; }
def BRSGE8 : AVMConditionalRel8ControlInst<"brsge8 $rel"> { let Uses = [CC]; }
def BREQ16 : AVMConditionalRel16ControlInst<"breq16 $rel"> { let Uses = [CC]; }
def BRNE16 : AVMConditionalRel16ControlInst<"brne16 $rel"> { let Uses = [CC]; }
def BRULT16 : AVMConditionalRel16ControlInst<"brult16 $rel"> { let Uses = [CC]; }
def BRUGE16 : AVMConditionalRel16ControlInst<"bruge16 $rel"> { let Uses = [CC]; }
def BRSLT16 : AVMConditionalRel16ControlInst<"brslt16 $rel"> { let Uses = [CC]; }
def BRSGE16 : AVMConditionalRel16ControlInst<"brsge16 $rel"> { let Uses = [CC]; }
def JMP8 : AVMRel8ControlInst<"jmp8 $rel"> {
  let isBranch = 1;
  let isTerminator = 1;
  let isBarrier = 1;
}
def CALL8 : AVMRel8ControlInst<"call8 $rel"> {
  let isCall = 1;
  let Uses = [SP];
  let Defs = [SP, CC];
  let mayStore = 1;
}
def ADJSP : AVMSImm8Inst<"adjsp $imm"> { let Defs = [SP]; let Uses = [SP]; }
def SYS : AVMService8Inst<"sys $service"> { let hasSideEffects = 1; }

def JMPF : AVMInst<"jmpf $target", 4, (ins AVMImm24:$target)> {
  let isBranch = 1;
  let isTerminator = 1;
  let isBarrier = 1;
}

def CALLF : AVMInst<"callf $target", 4, (ins AVMImm24:$target)> {
  let isCall = 1;
  let Uses = [SP];
  let Defs = [SP, CC];
  let mayStore = 1;
}

def JMP16 : AVMRel16ControlInst<"jmp16 $rel"> {
  let isBranch = 1;
  let isTerminator = 1;
  let isBarrier = 1;
}
def CALL16 : AVMRel16ControlInst<"call16 $rel"> {
  let isCall = 1;
  let Uses = [SP];
  let Defs = [SP, CC];
  let mayStore = 1;
}
def JMPP : AVMProgramPairControlInst<"jmpp $pair"> {
  let isBranch = 1;
  let isTerminator = 1;
  let isBarrier = 1;
}
def CALLP : AVMProgramPairControlInst<"callp $pair"> {
  let isCall = 1;
  let Uses = [SP];
  let Defs = [SP, CC];
  let mayStore = 1;
}
def RET : AVMOperandlessInst<"ret"> {
  let isReturn = 1;
  let isTerminator = 1;
  let isBarrier = 1;
  let Uses = [SP];
  let Defs = [SP];
  let mayLoad = 1;
}
def PROGPTR : AVMProgPtrPseudo;

// These are assembly-only pseudos.  The MC code emitter expands each to its
// maximal encoding and emits the R_AVM_RELAX marker alongside R_AVM_FAR24.
def RELAX_JMP : AVMRelaxableTransferPseudo<"jmp $target", 4> {
  let isBranch = 1;
  let isTerminator = 1;
  let isBarrier = 1;
}
def RELAX_CALL : AVMRelaxableTransferPseudo<"call $target", 4> {
  let isCall = 1;
  let Uses = [SP];
  let Defs = [SP, CC];
  let mayStore = 1;
}
def RELAX_BR_EQ : AVMRelaxableTransferPseudo<"breq $target", 6> {
  let Uses = [CC];
  let isBranch = 1;
  let isTerminator = 1;
}
def RELAX_BR_NE : AVMRelaxableTransferPseudo<"brne $target", 6> {
  let Uses = [CC];
  let isBranch = 1;
  let isTerminator = 1;
}
def RELAX_BR_ULT : AVMRelaxableTransferPseudo<"brult $target", 6> {
  let Uses = [CC];
  let isBranch = 1;
  let isTerminator = 1;
}
def RELAX_BR_UGE : AVMRelaxableTransferPseudo<"bruge $target", 6> {
  let Uses = [CC];
  let isBranch = 1;
  let isTerminator = 1;
}
def RELAX_BR_SLT : AVMRelaxableTransferPseudo<"brslt $target", 6> {
  let Uses = [CC];
  let isBranch = 1;
  let isTerminator = 1;
}
def RELAX_BR_SGE : AVMRelaxableTransferPseudo<"brsge $target", 6> {
  let Uses = [CC];
  let isBranch = 1;
  let isTerminator = 1;
}
