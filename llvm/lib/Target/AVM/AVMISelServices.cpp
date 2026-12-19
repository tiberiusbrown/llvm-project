//===- AVMISelServices.cpp - AVM service instruction selection ------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#include "AVMISelDAGToDAG.h"
#include "AVMISelLowering.h"
#include "AVMSelectionDAGInfo.h"
#include "AVMSystemServiceInfo.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/IntrinsicsAVM.h"
#include "llvm/IR/Module.h"

using namespace llvm;

static SDValue normalizeProgramServicePointer(SelectionDAG &DAG, SDValue Value,
                                              const SDLoc &DL) {
  Value = stripProgramPointerNormalization(Value);
  return SDValue(
      DAG.getMachineNode(AVM::PROG_CANON_PSEUDO, DL, MVT::i32, Value), 0);
}

static void attachSystemServiceMemoryRefs(SelectionDAG &DAG, SDNode *Node,
                                          const AVMSystemServiceInfo &Info,
                                          ArrayRef<SDValue> LogicalOps) {
  MachineFunction &MF = DAG.getMachineFunction();
  SmallVector<MachineMemOperand *, 3> MMOs;
  auto GetPointerInfo = [&](SDValue Value,
                            unsigned AddressSpace) -> MachinePointerInfo {
    SmallPtrSet<SDNode *, 8> Visited;
    while (Value && Visited.insert(Value.getNode()).second) {
      if (const auto *GA = dyn_cast<GlobalAddressSDNode>(Value))
        return MachinePointerInfo(GA->getGlobal(), GA->getOffset());
      if (Value->isMachineOpcode() &&
          (Value->getMachineOpcode() == AVM::DATA_ADDR_PSEUDO ||
           Value->getMachineOpcode() == AVM::PROG_ADDR_PSEUDO)) {
        Value = Value.getOperand(0);
        continue;
      }
      switch (Value.getOpcode()) {
      case AVMISD::WRAPPER:
      case AVMISD::PROG_WRAPPER:
      case AVMISD::NORMALIZE_PROGPTR:
      case ISD::BITCAST:
      case ISD::ADDRSPACECAST:
        Value = Value.getOperand(0);
        continue;
      case ISD::CopyFromReg: {
        const auto *RegNode = dyn_cast<RegisterSDNode>(Value.getOperand(1));
        if (!RegNode || !RegNode->getReg().isVirtual())
          return MachinePointerInfo(AddressSpace);

        SDValue Source;
        for (SDNode &Candidate : DAG.allnodes()) {
          if (Candidate.getOpcode() != ISD::CopyToReg)
            continue;
          const auto *CandidateReg =
              dyn_cast<RegisterSDNode>(Candidate.getOperand(1));
          if (!CandidateReg || CandidateReg->getReg() != RegNode->getReg())
            continue;
          if (Source)
            return MachinePointerInfo(AddressSpace);
          Source = Candidate.getOperand(2);
        }
        if (!Source)
          return MachinePointerInfo(AddressSpace);
        Value = Source;
        continue;
      }
      default:
        return MachinePointerInfo(AddressSpace);
      }
    }
    return MachinePointerInfo(AddressSpace);
  };

  for (const AVMServiceMemoryAccessInfo &Access : Info.MemoryAccesses) {
    MachinePointerInfo PtrInfo(Access.AddressSpace);
    switch (Access.BaseKind) {
    case AVMServiceMemoryBaseKind::LogicalArgument:
      if (Access.LogicalArgumentIndex < LogicalOps.size())
        PtrInfo = GetPointerInfo(LogicalOps[Access.LogicalArgumentIndex],
                                 Access.AddressSpace);
      if (!PtrInfo.V && !Access.FixedGlobalName.empty())
        if (const GlobalVariable *Framebuffer =
                MF.getFunction().getParent()->getNamedGlobal(
                    Access.FixedGlobalName))
          // Some IntrArgMemOnly values are already hidden behind virtual
          // registers at O0. The descriptor's fallback keeps their known
          // fixed-global identity without changing the logical base.
          PtrInfo = MachinePointerInfo(Framebuffer);
      break;
    case AVMServiceMemoryBaseKind::FixedGlobal:
      if (const GlobalVariable *GV =
              MF.getFunction().getParent()->getNamedGlobal(
                  Access.FixedGlobalName))
        PtrInfo = MachinePointerInfo(GV);
      break;
    case AVMServiceMemoryBaseKind::UnknownAddressSpace:
      break;
    }

    LocationSize Size = LocationSize::afterPointer();
    switch (Access.SizeKind) {
    case AVMServiceMemorySizeKind::Constant:
      Size = LocationSize::precise(Access.ConstantSize);
      break;
    case AVMServiceMemorySizeKind::LogicalArgument:
      assert(Access.SizeLogicalArgumentIndex < LogicalOps.size() &&
             "invalid service memory-size argument");
      if (const auto *C = dyn_cast<ConstantSDNode>(
              LogicalOps[Access.SizeLogicalArgumentIndex]))
        Size = LocationSize::precise(C->getZExtValue());
      break;
    case AVMServiceMemorySizeKind::AfterPointer:
      break;
    case AVMServiceMemorySizeKind::BeforeOrAfterPointer:
      Size = LocationSize::beforeOrAfterPointer();
      break;
    }
    MMOs.push_back(
        MF.getMachineMemOperand(PtrInfo, Access.Flags, Size, Align(1)));
  }
  DAG.setNodeMemRefs(cast<MachineSDNode>(Node), MMOs);
}

bool AVMDAGToDAGISel::selectAVMIntrinsic(SDNode *Node) {
  if (Node->getOpcode() == ISD::INTRINSIC_WO_CHAIN &&
      cast<ConstantSDNode>(Node->getOperand(0))->getZExtValue() ==
          Intrinsic::avm_rempio2) {
    SmallVector<SDValue, 1> Ops{Node->getOperand(1)};
    CurDAG->SelectNodeTo(Node, AVM::FREMPIO2_PSEUDO, Node->getVTList(), Ops);
    return true;
  }

  unsigned IDOperand = Node->getOpcode() == ISD::INTRINSIC_WO_CHAIN ? 0 : 1;
  const auto *IDNode = dyn_cast<ConstantSDNode>(Node->getOperand(IDOperand));
  if (!IDNode)
    return false;
  unsigned ID = IDNode->getZExtValue();

  unsigned Opcode = 0;
  switch (ID) {
#define AVM_SYS_PSEUDO(Pseudo, ID) AVM::Pseudo
#define AVM_NO_PSEUDO(Pseudo, ID) 0
#define AVM_SYS_INTRINSIC(IntrinsicName, Pseudo)                               \
  case Intrinsic::IntrinsicName:                                               \
    Opcode = Pseudo;                                                           \
    break;
#define AVM_NO_INTRINSIC(IntrinsicName, Pseudo)
#define AVM_SYS_DEF(ID, AsmName, PseudoKind, Pseudo, IntrinsicKind,            \
                    IntrinsicName, CostKind, Cost)                             \
  IntrinsicKind(IntrinsicName, PseudoKind(Pseudo, ID))
#include "AVMSystemCalls.inc"
#undef AVM_SYS_PSEUDO
#undef AVM_NO_PSEUDO
#undef AVM_SYS_INTRINSIC
#undef AVM_NO_INTRINSIC
  default:
    return false;
  }

  if (!Opcode)
    return false;

  const AVMSystemServiceInfo &Info = getRequiredAVMSystemServiceInfo(Opcode);
  const bool HasChain = Node->getOpcode() != ISD::INTRINSIC_WO_CHAIN;
  SmallVector<SDValue, 5> LogicalOps;
  if (HasChain)
    LogicalOps.append(Node->op_begin() + 2, Node->op_end());
  else
    LogicalOps.append(Node->op_begin() + 1, Node->op_end());

  SmallVector<SDValue, 5> Ops;
  assert(llvm::is_sorted(Info.Inputs,
                         [](const auto &L, const auto &R) {
                           return L.LogicalArgumentIndex <
                                  R.LogicalArgumentIndex;
                         }) &&
         "service inputs must be in logical argument order");
  for (const AVMServiceInputInfo &Input : Info.Inputs) {
    if (!Input.PassToMachine && Input.LogicalArgumentIndex >= LogicalOps.size())
      continue;
    assert(Input.LogicalArgumentIndex < LogicalOps.size() &&
           "intrinsic and service descriptor disagree");
    SDValue Value = LogicalOps[Input.LogicalArgumentIndex];
    switch (Input.PointerPolicy) {
    case AVMServicePointerPolicy::None:
      break;
    case AVMServicePointerPolicy::IgnorePadding:
      Value = stripProgramPointerNormalization(Value);
      break;
    case AVMServicePointerPolicy::RequireNormalized:
      Value = normalizeProgramServicePointer(*CurDAG, Value, SDLoc(Node));
      break;
    }
    if (!Input.PassToMachine)
      continue;
    if (Input.Kind == AVMServiceValueKind::I16 &&
        Value.getValueType() != MVT::i16)
      Value = CurDAG->getNode(ISD::ZERO_EXTEND, SDLoc(Node), MVT::i16, Value);
    Ops.push_back(Value);
  }
  if (HasChain)
    Ops.push_back(Node->getOperand(0));

  SDNode *Selected = CurDAG->SelectNodeTo(Node, Opcode, Node->getVTList(), Ops);
  attachSystemServiceMemoryRefs(*CurDAG, Selected, Info, LogicalOps);
  return true;
}
