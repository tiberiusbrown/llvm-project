//===- AVMISelLowering.cpp - AVM DAG lowering -----------------------------===//

#include "AVMISelLowering.h"
#include "AVMISelLoweringUtils.h"
#include "AVMSubtarget.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/CodeGen/SelectionDAG.h"
#include "llvm/IR/IntrinsicsAVM.h"
#include "llvm/IR/RuntimeLibcalls.h"
#include "llvm/Support/ErrorHandling.h"
#include "llvm/Support/MathExtras.h"

using namespace llvm;

template <typename SetLibcallImpl>
static void configureAVMLibcalls(SetLibcallImpl SetImpl) {
  SetImpl(RTLIB::MUL_I32, RTLIB::impl___avm_mulsi3);
  SetImpl(RTLIB::UDIV_I32, RTLIB::impl___avm_udivsi3);
  SetImpl(RTLIB::UREM_I32, RTLIB::impl___avm_umodsi3);
  SetImpl(RTLIB::SDIV_I32, RTLIB::impl___avm_divsi3);
  SetImpl(RTLIB::SREM_I32, RTLIB::impl___avm_modsi3);
  SetImpl(RTLIB::UDIVREM_I32, RTLIB::impl___avm_udivmodsi4);
  SetImpl(RTLIB::SDIVREM_I32, RTLIB::impl___avm_divmodsi4);
  SetImpl(RTLIB::SHL_I32, RTLIB::impl___avm_ashlsi3);
  SetImpl(RTLIB::SRL_I32, RTLIB::impl___avm_lshrsi3);
  SetImpl(RTLIB::SRA_I32, RTLIB::impl___avm_ashrsi3);
  SetImpl(RTLIB::MUL_I64, RTLIB::impl___avm_muldi3);
  SetImpl(RTLIB::UDIV_I64, RTLIB::impl___avm_udivdi3);
  SetImpl(RTLIB::UREM_I64, RTLIB::impl___avm_umoddi3);
  SetImpl(RTLIB::SDIV_I64, RTLIB::impl___avm_divdi3);
  SetImpl(RTLIB::SREM_I64, RTLIB::impl___avm_moddi3);
  SetImpl(RTLIB::UDIVREM_I64, RTLIB::impl___avm_udivmoddi4);
  SetImpl(RTLIB::SDIVREM_I64, RTLIB::impl___avm_divmoddi4);
  SetImpl(RTLIB::SHL_I64, RTLIB::impl___avm_ashldi3);
  SetImpl(RTLIB::SRL_I64, RTLIB::impl___avm_lshrdi3);
  SetImpl(RTLIB::SRA_I64, RTLIB::impl___avm_ashrdi3);
  SetImpl(RTLIB::ADD_F32, RTLIB::impl___addsf3);
  SetImpl(RTLIB::SUB_F32, RTLIB::impl___subsf3);
  SetImpl(RTLIB::MUL_F32, RTLIB::impl___mulsf3);
  SetImpl(RTLIB::DIV_F32, RTLIB::impl___divsf3);
  SetImpl(RTLIB::SQRT_F32, RTLIB::impl_sqrtf);
  SetImpl(RTLIB::SIN_F32, RTLIB::impl_sinf);
  SetImpl(RTLIB::COS_F32, RTLIB::impl_cosf);
  SetImpl(RTLIB::TAN_F32, RTLIB::impl_tanf);
  SetImpl(RTLIB::ATAN2_F32, RTLIB::impl_atan2f);
  SetImpl(RTLIB::EXP_F32, RTLIB::impl_expf);
  SetImpl(RTLIB::LOG_F32, RTLIB::impl_logf);
  SetImpl(RTLIB::LOG2_F32, RTLIB::impl_log2f);
  SetImpl(RTLIB::LOG10_F32, RTLIB::impl_log10f);
  SetImpl(RTLIB::POW_F32, RTLIB::impl_powf);
  SetImpl(RTLIB::REM_F32, RTLIB::impl_fmodf);
  SetImpl(RTLIB::TRUNC_F32, RTLIB::impl_truncf);
  SetImpl(RTLIB::FLOOR_F32, RTLIB::impl_floorf);
  SetImpl(RTLIB::CEIL_F32, RTLIB::impl_ceilf);
  SetImpl(RTLIB::ROUND_F32, RTLIB::impl_roundf);
  SetImpl(RTLIB::FMIN_F32, RTLIB::impl_fminf);
  SetImpl(RTLIB::FMAX_F32, RTLIB::impl_fmaxf);
  // Hosted compilation turns calls to <math.h> into intrinsics, which have to
  // find their way back to the runtime.
  SetImpl(RTLIB::ACOS_F32, RTLIB::impl_acosf);
  SetImpl(RTLIB::ASIN_F32, RTLIB::impl_asinf);
  SetImpl(RTLIB::ATAN_F32, RTLIB::impl_atanf);
  SetImpl(RTLIB::SINH_F32, RTLIB::impl_sinhf);
  SetImpl(RTLIB::COSH_F32, RTLIB::impl_coshf);
  SetImpl(RTLIB::TANH_F32, RTLIB::impl_tanhf);
  SetImpl(RTLIB::EXP2_F32, RTLIB::impl_exp2f);
  SetImpl(RTLIB::EXP10_F32, RTLIB::impl_exp10f);
  SetImpl(RTLIB::LDEXP_F32, RTLIB::impl_ldexpf);
  SetImpl(RTLIB::FREXP_F32, RTLIB::impl_frexpf);
  SetImpl(RTLIB::MODF_F32, RTLIB::impl_modff);
  SetImpl(RTLIB::POWI_F32, RTLIB::impl___powisf2);
  SetImpl(RTLIB::RINT_F32, RTLIB::impl_rintf);
  SetImpl(RTLIB::NEARBYINT_F32, RTLIB::impl_nearbyintf);
  SetImpl(RTLIB::ROUNDEVEN_F32, RTLIB::impl_roundevenf);
  SetImpl(RTLIB::LRINT_F32, RTLIB::impl_lrintf);
  SetImpl(RTLIB::LLRINT_F32, RTLIB::impl_llrintf);
  SetImpl(RTLIB::LROUND_F32, RTLIB::impl_lroundf);
  SetImpl(RTLIB::LLROUND_F32, RTLIB::impl_llroundf);
  SetImpl(RTLIB::FMINIMUM_F32, RTLIB::impl_fminimumf);
  SetImpl(RTLIB::FMAXIMUM_F32, RTLIB::impl_fmaximumf);
  SetImpl(RTLIB::FMINIMUM_NUM_F32, RTLIB::impl_fminimum_numf);
  SetImpl(RTLIB::FMAXIMUM_NUM_F32, RTLIB::impl_fmaximum_numf);
  SetImpl(RTLIB::FPTOSINT_F32_I32, RTLIB::impl___fixsfsi);
  SetImpl(RTLIB::FPTOUINT_F32_I32, RTLIB::impl___fixunssfsi);
  SetImpl(RTLIB::SINTTOFP_I32_F32, RTLIB::impl___floatsisf);
  SetImpl(RTLIB::UINTTOFP_I32_F32, RTLIB::impl___floatunsisf);
  SetImpl(RTLIB::SINTTOFP_I64_F32, RTLIB::impl___floatdisf);
  SetImpl(RTLIB::UINTTOFP_I64_F32, RTLIB::impl___floatundisf);
  SetImpl(RTLIB::FPTOSINT_F32_I64, RTLIB::impl___fixsfdi);
  SetImpl(RTLIB::FPTOUINT_F32_I64, RTLIB::impl___fixunssfdi);
  SetImpl(RTLIB::MEMCPY, RTLIB::impl_memcpy);
  SetImpl(RTLIB::MEMSET, RTLIB::impl_memset);
  SetImpl(RTLIB::MEMMOVE, RTLIB::impl_memmove);
  SetImpl(RTLIB::ATOMIC_LOAD, RTLIB::impl___atomic_load);
  SetImpl(RTLIB::ATOMIC_LOAD_8, RTLIB::impl___atomic_load_8);
  SetImpl(RTLIB::ATOMIC_STORE, RTLIB::impl___atomic_store);
  SetImpl(RTLIB::ATOMIC_STORE_8, RTLIB::impl___atomic_store_8);
  SetImpl(RTLIB::ATOMIC_EXCHANGE, RTLIB::impl___atomic_exchange);
  SetImpl(RTLIB::ATOMIC_EXCHANGE_8, RTLIB::impl___atomic_exchange_8);
  SetImpl(RTLIB::ATOMIC_COMPARE_EXCHANGE,
          RTLIB::impl___atomic_compare_exchange);
  SetImpl(RTLIB::ATOMIC_COMPARE_EXCHANGE_8,
          RTLIB::impl___atomic_compare_exchange_8);
  SetImpl(RTLIB::ATOMIC_FETCH_ADD_8, RTLIB::impl___atomic_fetch_add_8);
  SetImpl(RTLIB::ATOMIC_FETCH_SUB_8, RTLIB::impl___atomic_fetch_sub_8);
  SetImpl(RTLIB::ATOMIC_FETCH_AND_8, RTLIB::impl___atomic_fetch_and_8);
  SetImpl(RTLIB::ATOMIC_FETCH_OR_8, RTLIB::impl___atomic_fetch_or_8);
  SetImpl(RTLIB::ATOMIC_FETCH_XOR_8, RTLIB::impl___atomic_fetch_xor_8);
  SetImpl(RTLIB::ATOMIC_FETCH_NAND_8, RTLIB::impl___atomic_fetch_nand_8);
  SetImpl(RTLIB::UNWIND_RESUME, RTLIB::impl__Unwind_Resume);
}

AVMTargetLowering::AVMTargetLowering(const TargetMachine &TM,
                                     const AVMSubtarget &STI)
    : TargetLowering(TM, STI) {
  IsStrictFPEnabled = true;
  addRegisterClass(MVT::i16, &AVM::GPR16RegClass);
  addRegisterClass(MVT::i32, &AVM::GPR32RegClass);
  addRegisterClass(MVT::f32, &AVM::GPR32RegClass);

  setStackPointerRegisterToSaveRestore(AVM::SP);
  setBooleanContents(ZeroOrOneBooleanContent);
  setMinFunctionAlignment(Align(1));
  setPrefFunctionAlignment(Align(1));

  setOperationAction(ISD::BR_JT, MVT::Other, Expand);
  setOperationAction(ISD::BRCOND, MVT::Other, Custom);
  setOperationAction(ISD::BR_CC, MVT::i16, Custom);
  setOperationAction(ISD::BR_CC, MVT::i32, Custom);
  setOperationAction(ISD::BR_CC, MVT::f32, Custom);
  setOperationAction(ISD::GlobalAddress, MVT::i16, Custom);
  setOperationAction(ISD::GlobalAddress, MVT::i32, Custom);
  setOperationAction(ISD::SETCC, MVT::i16, Custom);
  setOperationAction(ISD::SETCC, MVT::i32, Custom);
  setOperationAction(ISD::SETCC, MVT::f32, Custom);
  setOperationAction(ISD::UADDSAT, MVT::i16, Custom);
  if (TM.getOptLevel() == CodeGenOptLevel::None) {
    setOperationAction(ISD::SELECT, MVT::i16, Custom);
    setOperationAction(ISD::SELECT, MVT::i32, Custom);
    setOperationAction(ISD::SELECT, MVT::f32, Custom);
    setOperationAction(ISD::SELECT_CC, MVT::i16, Expand);
    setOperationAction(ISD::SELECT_CC, MVT::i32, Expand);
    setOperationAction(ISD::SELECT_CC, MVT::f32, Expand);
  } else {
    setOperationAction(ISD::SELECT, MVT::i16, Custom);
    setOperationAction(ISD::SELECT, MVT::i32, Custom);
    setOperationAction(ISD::SELECT, MVT::f32, Custom);
    setOperationAction(ISD::SELECT_CC, MVT::i16, Custom);
    setOperationAction(ISD::SELECT_CC, MVT::i32, Custom);
    setOperationAction(ISD::SELECT_CC, MVT::f32, Custom);
  }
  for (unsigned Opcode : {ISD::ADD, ISD::SUB, ISD::XOR, ISD::BSWAP})
    setOperationAction(Opcode, MVT::i32, Legal);
  setOperationAction(ISD::AND, MVT::i32, Custom);
  setOperationAction(ISD::OR, MVT::i32, Custom);
  setOperationAction(ISD::BUILD_PAIR, MVT::i32, Legal);
  // EXTRACT_ELEMENT defaults to expansion even when marked Legal. Keep native
  // word projections for instruction selection, simplifying them as operands
  // are legalized into pairs.
  setOperationAction(ISD::EXTRACT_ELEMENT, MVT::i16, Custom);
  setOperationAction(ISD::SIGN_EXTEND_INREG, MVT::i32, Legal);
  setOperationAction(ISD::MUL, MVT::i32, Custom);
  for (unsigned Opcode : {ISD::UDIV, ISD::UREM, ISD::SDIV, ISD::SREM})
    setOperationAction(Opcode, MVT::i32, LibCall);
  for (unsigned Opcode : {ISD::SHL, ISD::SRL, ISD::SRA})
    setOperationAction(Opcode, MVT::i32, Custom);
  setTargetDAGCombine({ISD::LOAD, ISD::MUL, ISD::SUB, ISD::BUILD_PAIR,
                       ISD::EXTRACT_ELEMENT, ISD::TRUNCATE, ISD::UMIN});
  for (unsigned Opcode : {ISD::ROTL, ISD::ROTR}) {
    setOperationAction(Opcode, MVT::i16, Expand);
    setOperationAction(Opcode, MVT::i32, Custom);
  }
  for (unsigned Opcode :
       {ISD::MULHU, ISD::MULHS, ISD::UMUL_LOHI, ISD::SMUL_LOHI})
    setOperationAction(Opcode, MVT::i16, Custom);
  for (unsigned Opcode :
       {ISD::MULHU, ISD::MULHS, ISD::UMUL_LOHI, ISD::SMUL_LOHI, ISD::SHL_PARTS,
        ISD::SRL_PARTS, ISD::SRA_PARTS})
    setOperationAction(Opcode, MVT::i32, Expand);
  for (unsigned Opcode : {ISD::MUL, ISD::UDIV, ISD::UREM, ISD::SDIV, ISD::SREM,
                          ISD::SHL, ISD::SRL, ISD::SRA})
    setOperationAction(Opcode, MVT::i64, LibCall);
  // i32 pairs use the generic pointer-output divmod libcall expansion. i64
  // needs custom type legalization because it is not a legal register type.
  for (unsigned Opcode : {ISD::UDIVREM, ISD::SDIVREM}) {
    setOperationAction(Opcode, MVT::i32, Expand);
    setOperationAction(Opcode, MVT::i64, Custom);
  }

  configureAVMLibcalls([this](RTLIB::Libcall Call, RTLIB::LibcallImpl Impl) {
    setLibcallImpl(Call, Impl);
  });

  for (unsigned Opcode : {ISD::FADD, ISD::FSUB, ISD::FMUL, ISD::FDIV, ISD::FNEG,
                          ISD::FABS, ISD::FSQRT, ISD::FTRUNC, ISD::FFLOOR,
                          ISD::FCEIL, ISD::FROUND, ISD::FREM, ISD::FMA})
    setOperationAction(Opcode, MVT::f32, Legal);
  for (unsigned Opcode :
       {ISD::FSIN, ISD::FCOS, ISD::FATAN2, ISD::FTAN, ISD::FEXP, ISD::FLOG,
        ISD::FLOG2, ISD::FLOG10, ISD::FPOW, ISD::FMINNUM, ISD::FMAXNUM})
    setOperationAction(Opcode, MVT::f32, LibCall);
  setOperationAction(ISD::INTRINSIC_WO_CHAIN, MVT::Other, Custom);
  setOperationAction(ISD::FCOPYSIGN, MVT::f32, Expand);
  for (unsigned Opcode : {ISD::STRICT_FADD, ISD::STRICT_FSUB, ISD::STRICT_FMUL,
                          ISD::STRICT_FDIV, ISD::STRICT_FSQRT})
    setOperationAction(Opcode, MVT::f32, Custom);
  for (MVT VT : {MVT::i16, MVT::i32}) {
    setOperationAction(ISD::SINT_TO_FP, VT, Legal);
    setOperationAction(ISD::UINT_TO_FP, VT, Legal);
    setOperationAction(ISD::STRICT_SINT_TO_FP, VT, Custom);
    setOperationAction(ISD::STRICT_UINT_TO_FP, VT, Custom);
    setOperationAction(ISD::FP_TO_SINT, VT, Legal);
    setOperationAction(ISD::FP_TO_UINT, VT, Legal);
    setOperationAction(ISD::STRICT_FP_TO_SINT, VT, Custom);
    setOperationAction(ISD::STRICT_FP_TO_UINT, VT, Custom);
  }
  setOperationAction(ISD::SINT_TO_FP, MVT::i64, LibCall);
  setOperationAction(ISD::UINT_TO_FP, MVT::i64, LibCall);
  setOperationAction(ISD::STRICT_FSETCC, MVT::f32, Custom);
  setOperationAction(ISD::STRICT_FSETCCS, MVT::f32, Custom);
  setOperationAction(ISD::IS_FPCLASS, MVT::f32, Custom);
  setOperationAction(ISD::ADDRSPACECAST, MVT::i16, Custom);
  setOperationAction(ISD::ADDRSPACECAST, MVT::i32, Custom);
  // The generic expansion reads SP, subtracts the runtime size, and writes SP
  // back. AVM's GETSP/SETSP copies provide exactly these operations.
  setOperationAction(ISD::DYNAMIC_STACKALLOC, MVT::i16, Expand);
  setOperationAction(ISD::STACKSAVE, MVT::Other, Expand);
  setOperationAction(ISD::STACKRESTORE, MVT::Other, Expand);
  setOperationAction(ISD::CTPOP, MVT::i16, Expand);
  for (unsigned Opcode :
       {ISD::CTLZ, ISD::CTLZ_ZERO_POISON, ISD::CTTZ, ISD::CTTZ_ZERO_POISON})
    setOperationAction(Opcode, MVT::i16, Custom);
  // i32 is also a legal register type without native bit-count instructions.
  // The generic CTLZ expansion introduces CTPOP, so expand that as well.
  for (unsigned Opcode : {ISD::CTPOP})
    setOperationAction(Opcode, MVT::i32, Expand);
  setOperationAction(ISD::CTLZ, MVT::i32, Custom);
  setOperationAction(ISD::CTLZ_ZERO_POISON, MVT::i32, Custom);
  setOperationAction(ISD::CTTZ, MVT::i32, Custom);
  setOperationAction(ISD::CTTZ_ZERO_POISON, MVT::i32, Custom);
  setOperationAction(ISD::CTTZ, MVT::i64, Custom);
  setOperationAction(ISD::CTTZ_ZERO_POISON, MVT::i64, Custom);
  setOperationAction(ISD::CTLZ, MVT::i64, Custom);
  setOperationAction(ISD::CTLZ_ZERO_POISON, MVT::i64, Custom);
  setOperationAction(ISD::VASTART, MVT::Other, Custom);
  setOperationAction(ISD::VAARG, MVT::Other, Expand);
  setOperationAction(ISD::VACOPY, MVT::Other, Expand);
  setOperationAction(ISD::VAEND, MVT::Other, Expand);
  setOperationAction(ISD::ATOMIC_FENCE, MVT::Other, Custom);
  setOperationAction(ISD::INTRINSIC_VOID, MVT::i8, Custom);
  setMaxAtomicSizeInBitsSupported(32);
  // AVM's single-threaded atomics use ordinary byte-aligned memory accesses.
  setSupportsUnalignedAtomics(true);

  setLoadExtAction({ISD::EXTLOAD, ISD::ZEXTLOAD, ISD::SEXTLOAD}, MVT::i16,
                   MVT::i1, Promote);
  setLoadExtAction({ISD::EXTLOAD, ISD::ZEXTLOAD, ISD::SEXTLOAD}, MVT::i16,
                   MVT::i8, Legal);
  setLoadExtAction({ISD::EXTLOAD, ISD::ZEXTLOAD}, MVT::i32, MVT::i24, Legal);
  setTruncStoreAction(MVT::i16, MVT::i8, Legal);
  setTruncStoreAction(MVT::i32, MVT::i24, Legal);
  setIndexedLoadAction(ISD::POST_INC, MVT::i8, Legal);
  setIndexedLoadAction(ISD::POST_INC, MVT::i16, Legal);
  setIndexedLoadAction(ISD::POST_INC, MVT::i32, Legal);
  setIndexedStoreAction(ISD::POST_INC, MVT::i8, Legal);
  setIndexedStoreAction(ISD::POST_INC, MVT::i16, Legal);
  setIndexedLoadAction(ISD::PRE_DEC, MVT::i8, Legal);
  setIndexedLoadAction(ISD::PRE_DEC, MVT::i16, Legal);
  setIndexedStoreAction(ISD::PRE_DEC, MVT::i8, Legal);
  setIndexedStoreAction(ISD::PRE_DEC, MVT::i16, Legal);

  computeRegisterProperties(STI.getRegisterInfo());

  MaxStoresPerMemset = MaxStoresPerMemcpy = MaxStoresPerMemmove = 8;
  MaxStoresPerMemsetOptSize = MaxStoresPerMemcpyOptSize =
      MaxStoresPerMemmoveOptSize = 4;
}

TargetLowering::FPImmAction
AVMTargetLowering::getFPImmAction(const APFloat &, EVT VT, bool) const {
  // AVM float registers hold the IEEE bits in an integer register pair, and
  // the selector can materialize those bits with LDI32_PSEUDO. Avoid creating
  // constant-pool addresses for f32 values, which AVM cannot select.
  return VT == MVT::f32 ? FPImmAction::Bitcast : FPImmAction::ConstantPool;
}

void AVMTargetLowering::configureLibcallLoweringInfo(
    LibcallLoweringInfo &Info) const {
  configureAVMLibcalls([&Info](RTLIB::Libcall Call, RTLIB::LibcallImpl Impl) {
    Info.setLibcallImpl(Call, Impl);
  });
}

static TargetLowering::AtomicExpansionKind getAVMAtomicExpansionKind(Type *Ty) {
  return Ty->getPrimitiveSizeInBits().getFixedValue() <= 32
             ? TargetLowering::AtomicExpansionKind::NotAtomic
             : TargetLowering::AtomicExpansionKind::None;
}

TargetLowering::AtomicExpansionKind
AVMTargetLowering::shouldExpandAtomicLoadInIR(LoadInst *LI) const {
  return getAVMAtomicExpansionKind(LI->getType());
}

TargetLowering::AtomicExpansionKind
AVMTargetLowering::shouldExpandAtomicStoreInIR(StoreInst *SI) const {
  return getAVMAtomicExpansionKind(SI->getValueOperand()->getType());
}

TargetLowering::AtomicExpansionKind
AVMTargetLowering::shouldExpandAtomicCmpXchgInIR(
    const AtomicCmpXchgInst *CI) const {
  return getAVMAtomicExpansionKind(CI->getCompareOperand()->getType());
}

TargetLowering::AtomicExpansionKind
AVMTargetLowering::shouldExpandAtomicRMWInIR(const AtomicRMWInst *AI) const {
  return getAVMAtomicExpansionKind(AI->getValOperand()->getType());
}

MVT AVMTargetLowering::getPointerTy(const DataLayout &DL, uint32_t AS) const {
  if (AS == 1)
    return MVT::i32;
  return TargetLowering::getPointerTy(DL, AS);
}

const char *AVMTargetLowering::getTargetNodeName(unsigned Opcode) const {
  if (Opcode == AVMISD::BR_CC)
    return "AVMISD::BR_CC";
  if (Opcode == AVMISD::CALL)
    return "AVMISD::CALL";
  if (Opcode == AVMISD::TAIL_CALL)
    return "AVMISD::TAIL_CALL";
  if (Opcode == AVMISD::CMOV)
    return "AVMISD::CMOV";
  if (Opcode == AVMISD::CMP)
    return "AVMISD::CMP";
  if (Opcode == AVMISD::CMPI)
    return "AVMISD::CMPI";
  if (Opcode == AVMISD::CSET)
    return "AVMISD::CSET";
  if (Opcode == AVMISD::BOOL)
    return "AVMISD::BOOL";
  if (Opcode == AVMISD::FCMP)
    return "AVMISD::FCMP";
  if (Opcode == AVMISD::NORMALIZE_PROGPTR)
    return "AVMISD::NORMALIZE_PROGPTR";
  if (Opcode == AVMISD::PROG_WRAPPER)
    return "AVMISD::PROG_WRAPPER";
  if (Opcode == AVMISD::TST8)
    return "AVMISD::TST8";
  if (Opcode == AVMISD::TST16)
    return "AVMISD::TST16";
  if (Opcode == AVMISD::WRAPPER)
    return "AVMISD::WRAPPER";
  if (Opcode == AVMISD::BUILD_HI16)
    return "AVMISD::BUILD_HI16";
  if (Opcode == AVMISD::LSR32_1)
    return "AVMISD::LSR32_1";
  if (Opcode == AVMISD::SRA32_1)
    return "AVMISD::SRA32_1";
  if (Opcode == AVMISD::SHL32_16)
    return "AVMISD::SHL32_16";
  if (Opcode == AVMISD::SRL32_16)
    return "AVMISD::SRL32_16";
  if (Opcode == AVMISD::SRA32_16)
    return "AVMISD::SRA32_16";
  if (Opcode == AVMISD::RET_GLUE)
    return "AVMISD::RET_GLUE";
  return nullptr;
}

bool AVMTargetLowering::allowsMisalignedMemoryAccesses(EVT VT,
                                                       unsigned AddrSpace,
                                                       Align,
                                                       MachineMemOperand::Flags,
                                                       unsigned *Fast) const {
  if (AddrSpace == 0) {
    if (VT != MVT::i8 && VT != MVT::i16 && VT.getSizeInBits() != 24 &&
        VT != MVT::i32 && VT != MVT::f32)
      return false;
  } else if (AddrSpace == 1) {
    if (VT != MVT::i8 && VT != MVT::i16 && VT.getSizeInBits() != 24 &&
        VT != MVT::i32 && VT != MVT::f32)
      return false;
  } else {
    return false;
  }
  if (Fast)
    *Fast = 1;
  return true;
}

bool AVMTargetLowering::getPostIndexedAddressParts(SDNode *N, SDNode *Op,
                                                   SDValue &Base,
                                                   SDValue &Offset,
                                                   ISD::MemIndexedMode &AM,
                                                   SelectionDAG &DAG) const {
  EVT MemoryVT;
  SDValue Pointer;
  unsigned AddressSpace;
  if (const auto *Load = dyn_cast<LoadSDNode>(N)) {
    MemoryVT = Load->getMemoryVT();
    Pointer = Load->getBasePtr();
    AddressSpace = Load->getAddressSpace();
  } else if (const auto *Store = dyn_cast<StoreSDNode>(N)) {
    MemoryVT = Store->getMemoryVT();
    Pointer = Store->getBasePtr();
    AddressSpace = Store->getAddressSpace();
  } else {
    return false;
  }
  if (Op->getOpcode() != ISD::ADD)
    return false;
  if (AddressSpace == 0 && MemoryVT != MVT::i8 && MemoryVT != MVT::i16)
    return false;
  if (AddressSpace == 1 && MemoryVT != MVT::i8 && MemoryVT != MVT::i16 &&
      MemoryVT.getSizeInBits() != 24 && MemoryVT != MVT::i32 &&
      MemoryVT != MVT::f32)
    return false;
  if (AddressSpace != 0 && AddressSpace != 1)
    return false;
  const auto *Increment = dyn_cast<ConstantSDNode>(Op->getOperand(1));
  int64_t Width = MemoryVT.getStoreSize();
  if (!Increment || Increment->getSExtValue() != Width ||
      Pointer != Op->getOperand(0))
    return false;
  // A conditional result retaining the original RAM address prevents the
  // postincrement from consuming it. A separate increment can follow that
  // select, whereas a tied indexed load needs copies before and after it.
  if (AddressSpace == 0 && llvm::any_of(Pointer->uses(), [&](const SDUse &Use) {
        return Use.get() == Pointer &&
               Use.getUser()->getOpcode() == AVMISD::CMOV;
      }))
    return false;
  Base = Pointer;
  Offset = DAG.getConstant(Width, SDLoc(N), Pointer.getValueType());
  AM = ISD::POST_INC;
  return true;
}

bool AVMTargetLowering::getPreIndexedAddressParts(SDNode *N, SDValue &Base,
                                                  SDValue &Offset,
                                                  ISD::MemIndexedMode &AM,
                                                  SelectionDAG &DAG) const {
  EVT MemoryVT;
  SDValue Pointer;
  unsigned AddressSpace;
  if (const auto *Load = dyn_cast<LoadSDNode>(N)) {
    MemoryVT = Load->getMemoryVT();
    Pointer = Load->getBasePtr();
    AddressSpace = Load->getAddressSpace();
  } else if (const auto *Store = dyn_cast<StoreSDNode>(N)) {
    MemoryVT = Store->getMemoryVT();
    Pointer = Store->getBasePtr();
    AddressSpace = Store->getAddressSpace();
  } else {
    return false;
  }

  if (AddressSpace != 0 || (MemoryVT != MVT::i8 && MemoryVT != MVT::i16) ||
      Pointer.getOpcode() != ISD::ADD)
    return false;

  int64_t Width = MemoryVT.getStoreSize();
  const auto *Decrement = dyn_cast<ConstantSDNode>(Pointer.getOperand(1));
  if (!Decrement || Decrement->getSExtValue() != -Width)
    return false;

  Base = Pointer.getOperand(0);
  Offset = DAG.getSignedConstant(-Width, SDLoc(N), Base.getValueType());
  AM = ISD::PRE_DEC;
  return true;
}

EVT AVMTargetLowering::getOptimalMemOpType(LLVMContext &, const MemOp &,
                                           const AttributeList &) const {
  // Byte stores preserve memset's value without constructing an i16/i32 splat,
  // and make overlap-safe memmove expansion independent of word alignment.
  return MVT::i8;
}

TargetLowering::ConstraintType
AVMTargetLowering::getConstraintType(StringRef Constraint) const {
  if (Constraint.size() == 1) {
    switch (Constraint[0]) {
    case 'r':
    case 'c':
    case 'b':
    case 'B':
    case 'p':
    case 'P':
    case 'q':
    case 'Q':
    case 't':
      return C_RegisterClass;
    case 'I':
    case 'J':
    case 'K':
    case 'L':
    case 'M':
    case 'N':
    case 'O':
      return C_Immediate;
    case 'm':
    case 'o':
      return C_Memory;
    default:
      break;
    }
  }
  return TargetLowering::getConstraintType(Constraint);
}

std::pair<unsigned, const TargetRegisterClass *>
AVMTargetLowering::getRegForInlineAsmConstraint(const TargetRegisterInfo *TRI,
                                                StringRef Constraint,
                                                MVT VT) const {
  unsigned FixedReg = StringSwitch<unsigned>(Constraint)
                          .Case("{r0}", AVM::R0)
                          .Case("{r1}", AVM::R1)
                          .Case("{r2}", AVM::R2)
                          .Case("{r3}", AVM::R3)
                          .Case("{r4}", AVM::R4)
                          .Case("{r5}", AVM::R5)
                          .Case("{r6}", AVM::R6)
                          .Case("{r7}", AVM::R7)
                          .Case("{q0}", AVM::R0R1)
                          .Case("{q1}", AVM::R2R3)
                          .Case("{q2}", AVM::R4R5)
                          .Case("{q3}", AVM::R6R7)
                          .Default(0);
  if (FixedReg)
    return {FixedReg, AVM::GPR32RegClass.contains(FixedReg)
                          ? &AVM::GPR32RegClass
                          : &AVM::GPR16RegClass};

  if (Constraint.size() == 1) {
    switch (Constraint[0]) {
    case 'r':
      return {0U, &AVM::GPR16RegClass};
    case 'c':
      return {0U, &AVM::UpperGPR16RegClass};
    case 'b':
      return {0U, &AVM::GPR8RegClass};
    case 'B':
      return {0U, &AVM::UpperGPR8RegClass};
    case 'p':
      return {0U, &AVM::PTR16RegClass};
    case 'P':
      return {0U, &AVM::UpperPTR16RegClass};
    case 'q':
      return {0U, &AVM::GPR32RegClass};
    case 't':
      return {0U, &AVM::ProgPtrGPR32RegClass};
    case 'Q':
      return {0U, &AVM::UpperGPR32RegClass};
    default:
      break;
    }
  }
  return TargetLowering::getRegForInlineAsmConstraint(TRI, Constraint, VT);
}

TargetLowering::ConstraintWeight
AVMTargetLowering::getSingleConstraintMatchWeight(
    AsmOperandInfo &Info, const char *Constraint) const {
  if (*Constraint == 't') {
    auto *Ty = Info.CallOperandVal ? Info.CallOperandVal->getType() : nullptr;
    return Ty && Ty->isPointerTy() &&
                   cast<PointerType>(Ty)->getAddressSpace() == 1
               ? CW_Register
               : CW_Invalid;
  }
  if (StringRef("IJKLMNO").contains(*Constraint))
    return isa_and_nonnull<ConstantInt>(Info.CallOperandVal) ? CW_Constant
                                                             : CW_Invalid;
  return TargetLowering::getSingleConstraintMatchWeight(Info, Constraint);
}

void AVMTargetLowering::LowerAsmOperandForConstraint(SDValue Op,
                                                     StringRef Constraint,
                                                     std::vector<SDValue> &Ops,
                                                     SelectionDAG &DAG) const {
  if (Constraint.size() != 1)
    return TargetLowering::LowerAsmOperandForConstraint(Op, Constraint, Ops,
                                                        DAG);
  const auto *Constant = dyn_cast<ConstantSDNode>(Op);
  if (!StringRef("IJKLMNO").contains(Constraint[0]) || !Constant)
    return TargetLowering::LowerAsmOperandForConstraint(Op, Constraint, Ops,
                                                        DAG);

  int64_t Signed = Constant->getSExtValue();
  uint64_t Unsigned = Constant->getZExtValue();
  bool Matches = false;
  switch (Constraint[0]) {
  case 'I':
    Matches = isInt<8>(Signed);
    break;
  case 'J':
    Matches = isUInt<8>(Unsigned);
    break;
  case 'K':
  case 'N':
    Matches = isUInt<4>(Unsigned);
    break;
  case 'L':
    Matches = isInt<16>(Signed);
    break;
  case 'M':
    Matches = isUInt<16>(Unsigned);
    break;
  case 'O':
    Matches = Unsigned == 0;
    break;
  default:
    llvm_unreachable("invalid AVM immediate constraint");
  }
  if (!Matches)
    return;
  if (Constraint[0] == 'I' || Constraint[0] == 'L')
    Ops.push_back(
        DAG.getSignedTargetConstant(Signed, SDLoc(Op), Op.getValueType()));
  else
    Ops.push_back(DAG.getTargetConstant(Unsigned, SDLoc(Op), MVT::i32));
}

SDValue AVMTargetLowering::LowerGlobalAddress(SDValue Op,
                                              SelectionDAG &DAG) const {
  const auto *GA = cast<GlobalAddressSDNode>(Op);
  SDLoc DL(Op);
  if (GA->getGlobal()->getAddressSpace() == 1) {
    SDValue Target = DAG.getTargetGlobalAddress(
        GA->getGlobal(), DL, MVT::i32, GA->getOffset(), GA->getTargetFlags());
    return DAG.getNode(AVMISD::PROG_WRAPPER, DL, MVT::i32, Target);
  }
  SDValue Target = DAG.getTargetGlobalAddress(
      GA->getGlobal(), DL, MVT::i16, GA->getOffset(), GA->getTargetFlags());
  return DAG.getNode(AVMISD::WRAPPER, DL, MVT::i16, Target);
}

static SDValue lowerVoidIntrinsic(SDValue Op, SelectionDAG &DAG) {
  const auto *ID = cast<ConstantSDNode>(Op.getOperand(1));
  SDLoc DL(Op);

  SmallVector<SDValue, 8> Ops(Op->op_begin(), Op->op_end());

  auto PromoteUnsignedByte = [&](unsigned OperandIndex) {
    assert(Ops[OperandIndex].getValueType() == MVT::i8 &&
           "expected an i8 intrinsic operand");
    Ops[OperandIndex] =
        DAG.getNode(ISD::ZERO_EXTEND, DL, MVT::i16, Ops[OperandIndex]);
  };

  switch (ID->getZExtValue()) {
  case Intrinsic::avm_debug_putc:
  case Intrinsic::avm_draw_filled_rect_white:
  case Intrinsic::avm_draw_filled_rect_black:
  case Intrinsic::avm_set_text_mode:
    for (unsigned I = 2; I != Ops.size(); ++I)
      if (Ops[I].getValueType() == MVT::i8)
        PromoteUnsignedByte(I);
    break;
  default:
    report_fatal_error("unexpected AVM intrinsic with an i8 operand");
  }

  return DAG.getNode(ISD::INTRINSIC_VOID, DL, MVT::Other, Ops);
}

SDValue AVMTargetLowering::LowerOperation(SDValue Op, SelectionDAG &DAG) const {
  switch (Op.getOpcode()) {
  case ISD::STRICT_FADD:
  case ISD::STRICT_FSUB:
  case ISD::STRICT_FMUL:
  case ISD::STRICT_FDIV:
  case ISD::STRICT_FSQRT:
  case ISD::STRICT_SINT_TO_FP:
  case ISD::STRICT_UINT_TO_FP:
  case ISD::STRICT_FP_TO_SINT:
  case ISD::STRICT_FP_TO_UINT:
  case ISD::STRICT_FSETCC:
  case ISD::STRICT_FSETCCS:
    return LowerStrictFP(Op, DAG);
  case ISD::UADDSAT:
    return LowerUADDSAT(Op, DAG);
  case ISD::EXTRACT_ELEMENT:
    return AVM::getI32Word(Op.getOperand(0), Op.getConstantOperandVal(1),
                           SDLoc(Op), DAG);
  case ISD::CTTZ:
  case ISD::CTTZ_ZERO_POISON:
    return LowerCTTZ(Op, DAG);
  case ISD::CTLZ:
  case ISD::CTLZ_ZERO_POISON:
    return LowerCTLZ(Op, DAG);
  case ISD::INTRINSIC_VOID:
    return lowerVoidIntrinsic(Op, DAG);
  case ISD::BR_CC:
    return LowerBRCC(Op, DAG);
  case ISD::BRCOND:
    return LowerBRCOND(Op, DAG);
  case ISD::GlobalAddress:
    return LowerGlobalAddress(Op, DAG);
  case ISD::IS_FPCLASS:
    return LowerISFPClass(Op, DAG);
  case ISD::VASTART:
    return LowerVASTART(Op, DAG);
  case ISD::MUL:
    return LowerI32Multiply(Op, DAG);
  case ISD::MULHU:
  case ISD::MULHS:
    return LowerMULH(Op, DAG);
  case ISD::UMUL_LOHI:
  case ISD::SMUL_LOHI:
    return LowerMUL_LOHI(Op, DAG);
  case ISD::ATOMIC_FENCE:
    return Op.getOperand(0);
  case ISD::ADDRSPACECAST:
    report_fatal_error(
        "AVM does not support casts between address spaces 0 and 1");
  case ISD::SHL:
  case ISD::SRL:
  case ISD::SRA:
    return LowerI32Shift(Op, DAG);
  case ISD::ROTL:
  case ISD::ROTR:
    return LowerI32Rotate(Op, DAG);
  case ISD::AND:
  case ISD::OR:
    return LowerI32Bitwise(Op, DAG);
  case ISD::SELECT:
    return LowerSelect(Op, DAG);
  case ISD::SELECT_CC:
    return LowerSelectCC(Op, DAG);
  case ISD::SETCC:
    return LowerSetCC(Op, DAG);
  case ISD::INTRINSIC_WO_CHAIN:
    return LowerMathIntrinsic(Op, DAG);
  default:
    break;
  }
  llvm_unreachable("unexpected AVM custom-lowered operation");
}
