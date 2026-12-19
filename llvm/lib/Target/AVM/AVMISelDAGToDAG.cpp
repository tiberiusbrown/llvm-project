//===- AVMISelDAGToDAG.cpp - AVM DAG instruction selector -----------------===//

#include "AVMISelDAGToDAG.h"
#include "AVM.h"
#include "AVMISelLowering.h"
#include "AVMSelectionDAGInfo.h"
#include "AVMTargetMachine.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"
#include <memory>

using namespace llvm;

#define DEBUG_TYPE "avm-isel"
#define PASS_NAME "AVM DAG->DAG Pattern Instruction Selection"

#define GET_DAGISEL_BODY AVMDAGToDAGISel
#include "AVMGenDAGISel.inc"

AVMDAGToDAGISel::AVMDAGToDAGISel(AVMTargetMachine &TM, CodeGenOptLevel OptLevel)
    : SelectionDAGISel(TM, OptLevel) {}

bool AVMDAGToDAGISel::selectAVMCompare(SDNode *Node) {
  unsigned Opcode;
  switch (Node->getOpcode()) {
  case AVMISD::CMP:
    Opcode = Node->getOperand(0).getValueType() == MVT::i32 ? AVM::CMP32_PSEUDO
                                                            : AVM::CMP16_PSEUDO;
    break;
  case AVMISD::CMPI:
    Opcode = AVM::CMPIS8_PSEUDO;
    break;
  case AVMISD::TST8:
    Opcode = AVM::TST8_PSEUDO;
    break;
  case AVMISD::TST16:
    Opcode = AVM::TST16_PSEUDO;
    break;
  default:
    return false;
  }
  SmallVector<SDValue, 2> Ops(Node->op_begin(), Node->op_end());
  // CMP32 reads all four bytes. Preserve explicit normalization at the
  // compare even when a program load could ignore the high byte.
  if (Opcode == AVM::CMP32_PSEUDO) {
    for (SDValue &Op : Ops) {
      SDValue Relaxed = stripProgramPointerNormalization(Op);
      if (Relaxed == Op)
        continue;
      Op = SDValue(CurDAG->getMachineNode(AVM::PROG_CANON_PSEUDO, SDLoc(Node),
                                          MVT::i32, Relaxed),
                   0);
    }
  }
  CurDAG->SelectNodeTo(Node, Opcode, MVT::Glue, Ops);
  return true;
}

bool AVMDAGToDAGISel::selectAVMBranchCC(SDNode *Node) {
  if (Node->getOpcode() != AVMISD::BR_CC)
    return false;
  SDValue Ops[] = {Node->getOperand(1), Node->getOperand(2),
                   Node->getOperand(0), Node->getOperand(3)};
  CurDAG->SelectNodeTo(Node, AVM::BR_CC_PSEUDO, MVT::Other, Ops);
  return true;
}

bool AVMDAGToDAGISel::selectAVMCSet(SDNode *Node) {
  if (Node->getOpcode() != AVMISD::CSET)
    return false;
  SDValue Ops[] = {Node->getOperand(0), Node->getOperand(1)};
  CurDAG->SelectNodeTo(Node, AVM::CSET_PSEUDO, Node->getValueType(0), Ops);
  return true;
}

bool AVMDAGToDAGISel::selectAVMCMov(SDNode *Node) {
  if (Node->getOpcode() != AVMISD::CMOV)
    return false;
  unsigned Opcode =
      Node->getValueType(0) == MVT::i32 || Node->getValueType(0) == MVT::f32
          ? AVM::CMOV32_PSEUDO
          : AVM::CMOV16_PSEUDO;
  SDValue Ops[] = {Node->getOperand(0), Node->getOperand(1),
                   Node->getOperand(2), Node->getOperand(3)};
  CurDAG->SelectNodeTo(Node, Opcode, Node->getValueType(0), Ops);
  return true;
}

bool AVMDAGToDAGISel::selectUnconditionalBranch(SDNode *Node) {
  if (Node->getOpcode() != ISD::BR)
    return false;
  SDValue Ops[] = {Node->getOperand(1), Node->getOperand(0)};
  CurDAG->SelectNodeTo(Node, AVM::JMP_PSEUDO, MVT::Other, Ops);
  return true;
}

bool AVMDAGToDAGISel::selectCall(SDNode *Node) {
  SDValue Callee = Node->getOperand(1);
  bool IsDirect = Callee.getOpcode() == ISD::TargetGlobalAddress ||
                  Callee.getOpcode() == ISD::TargetExternalSymbol;
  unsigned Opcode =
      IsDirect ? AVM::CALL_DIRECT_PSEUDO : AVM::CALL_INDIRECT_PSEUDO;
  if (Node->getOpcode() == AVMISD::TAIL_CALL)
    Opcode =
        IsDirect ? AVM::TAILCALL_DIRECT_PSEUDO : AVM::TAILCALL_INDIRECT_PSEUDO;
  if (!IsDirect)
    Callee = stripProgramPointerNormalization(Callee);

  unsigned Last = Node->getNumOperands() - 1;
  bool HasGlue = Node->getOperand(Last).getValueType() == MVT::Glue;
  if (HasGlue)
    --Last;

  SmallVector<SDValue, 10> Ops;
  Ops.push_back(Callee);
  for (unsigned I = 2; I <= Last; ++I)
    Ops.push_back(Node->getOperand(I));
  Ops.push_back(Node->getOperand(0));
  if (HasGlue)
    Ops.push_back(Node->getOperand(Node->getNumOperands() - 1));

  SDNode *Call =
      CurDAG->getMachineNode(Opcode, SDLoc(Node), MVT::Other, MVT::Glue, Ops);
  ReplaceUses(SDValue(Node, 0), SDValue(Call, 0));
  ReplaceUses(SDValue(Node, 1), SDValue(Call, 1));
  CurDAG->RemoveDeadNode(Node);
  return true;
}

void AVMDAGToDAGISel::Select(SDNode *Node) {
  if (Node->isMachineOpcode()) {
    Node->setNodeId(-1);
    return;
  }
  switch (Node->getOpcode()) {
  case AVMISD::BR_CC:
    selectAVMBranchCC(Node);
    return;
  case AVMISD::CALL:
  case AVMISD::TAIL_CALL:
    selectCall(Node);
    return;
  case AVMISD::FCMP:
    selectFloatUtility(Node);
    return;
  case AVMISD::CMOV:
    selectAVMCMov(Node);
    return;
  case AVMISD::CMP:
  case AVMISD::CMPI:
  case AVMISD::TST8:
  case AVMISD::TST16:
    selectAVMCompare(Node);
    return;
  case AVMISD::BOOL:
    CurDAG->SelectNodeTo(Node, AVM::BOOL16_PSEUDO, MVT::i16,
                         Node->getOperand(0));
    return;
  case AVMISD::CSET:
    selectAVMCSet(Node);
    return;
  case AVMISD::NORMALIZE_PROGPTR:
    selectProgramPointer(Node);
    return;
  case AVMISD::PROG_WRAPPER:
    selectProgramAddress(Node);
    return;
  case ISD::INTRINSIC_VOID:
  case ISD::INTRINSIC_W_CHAIN:
  case ISD::INTRINSIC_WO_CHAIN:
    if (selectAVMIntrinsic(Node))
      return;
    break;
  case ISD::LOAD:
    if (selectStackLoad(Node) || selectProgramLoad(Node) ||
        selectDataLoad(Node))
      return;
    break;
  case ISD::STORE:
    if (selectStackStore(Node) || selectOutgoingStore(Node) ||
        selectDataStore(Node))
      return;
    break;
  case ISD::AND:
    if (selectI32Binary(Node))
      return;
    if (selectZeroExtend8(Node))
      return;
    break;
  case ISD::OR:
  case ISD::XOR:
    if (selectI32Binary(Node))
      return;
    break;
  case ISD::ADD:
    if (selectFrameAddress(Node))
      return;
    if (selectI32Binary(Node))
      return;
    if (selectAddSub(Node))
      return;
    break;
  case ISD::SUB:
    if (selectI32Binary(Node))
      return;
    if (selectAddSub(Node))
      return;
    break;
  case ISD::BITCAST:
    // Float kernels inspect and construct IEEE words. Both types use the
    // same register pairs. Use a coalescible class copy so inspecting IEEE
    // fields does not introduce moves or constrain register allocation.
    if ((Node->getValueType(0) == MVT::f32 &&
         Node->getOperand(0).getValueType() == MVT::i32) ||
        (Node->getValueType(0) == MVT::i32 &&
         Node->getOperand(0).getValueType() == MVT::f32)) {
      SDValue RC = CurDAG->getTargetConstant(AVM::GPR32RegClassID, SDLoc(Node),
                                             MVT::i16);
      CurDAG->SelectNodeTo(Node, TargetOpcode::COPY_TO_REGCLASS,
                           Node->getValueType(0), Node->getOperand(0), RC);
      return;
    }
    break;
  case ISD::BSWAP:
    if (selectBSwap32(Node))
      return;
    break;
  case ISD::Constant:
  case ISD::ConstantFP:
    if (selectI32Constant(Node))
      return;
    break;
  case ISD::ZERO_EXTEND:
  case ISD::BUILD_PAIR:
  case ISD::EXTRACT_ELEMENT:
  case ISD::ANY_EXTEND:
  case ISD::SIGN_EXTEND:
  case ISD::SIGN_EXTEND_INREG:
  case ISD::TRUNCATE:
    if (selectSignExtend1(Node))
      return;
    if (selectExtendOrTruncate32(Node))
      return;
    break;
  case ISD::FADD:
  case ISD::FSUB:
  case ISD::FMUL:
  case ISD::FDIV:
  case ISD::FMINNUM:
  case ISD::FMAXNUM:
  case ISD::FNEG:
  case ISD::FABS:
  case ISD::FTRUNC:
  case ISD::FFLOOR:
  case ISD::FCEIL:
  case ISD::FROUND:
  case ISD::FREM:
  case ISD::FMA:
  case ISD::FSQRT:
  case ISD::SINT_TO_FP:
  case ISD::UINT_TO_FP:
  case ISD::FP_TO_SINT:
  case ISD::FP_TO_UINT:
    if (selectFloatOperation(Node))
      return;
    break;
  case ISD::MUL:
    if (selectMultiply(Node))
      return;
    break;
  case ISD::UDIV:
  case ISD::UREM:
  case ISD::SDIV:
  case ISD::SREM:
    if (selectDivision(Node))
      return;
    break;
  case ISD::SHL:
  case ISD::SRL:
  case ISD::SRA:
    if (selectShift(Node))
      return;
    break;
  case ISD::BR:
    selectUnconditionalBranch(Node);
    return;
  case ISD::FrameIndex:
    selectFrameIndex(Node);
    return;
  case AVMISD::WRAPPER:
    selectDataAddress(Node);
    return;
  default:
    break;
  }
  SelectCode(Node);
}

namespace {
class AVMDAGToDAGISelLegacy final : public SelectionDAGISelLegacy {
public:
  static char ID;
  AVMDAGToDAGISelLegacy(AVMTargetMachine &TM, CodeGenOptLevel OptLevel)
      : SelectionDAGISelLegacy(
            ID, std::make_unique<AVMDAGToDAGISel>(TM, OptLevel)) {}
};
} // namespace

char AVMDAGToDAGISelLegacy::ID = 0;

INITIALIZE_PASS(AVMDAGToDAGISelLegacy, DEBUG_TYPE, PASS_NAME, false, false)

FunctionPass *llvm::createAVMISelDag(AVMTargetMachine &TM,
                                     CodeGenOptLevel OptLevel) {
  return new AVMDAGToDAGISelLegacy(TM, OptLevel);
}
