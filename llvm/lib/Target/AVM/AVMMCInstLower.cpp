//===- AVMMCInstLower.cpp - Lower AVM MachineInstr to MCInst --------------===//

#include "AVMMCInstLower.h"
#include "AVM.h"
#include "AVMInstrInfo.h"
#include "AVMSystemServiceInfo.h"
#include "MCTargetDesc/AVMMCExpr.h"
#include "llvm/CodeGen/AsmPrinter.h"
#include "llvm/CodeGen/MachineBasicBlock.h"
#include "llvm/CodeGen/MachineInstr.h"
#include "llvm/MC/MCContext.h"
#include "llvm/MC/MCExpr.h"
#include "llvm/MC/MCInst.h"
#include "llvm/Support/ErrorHandling.h"

using namespace llvm;

void AVMMCInstLower::lower(const MachineInstr *MI, MCInst &OutMI) const {
  int Service = getAVMSystemServiceID(MI->getOpcode());
  if (Service >= 0) {
    OutMI.setOpcode(AVM::SYS);
    OutMI.addOperand(MCOperand::createImm(Service));
    return;
  }

  OutMI.setOpcode(MI->getOpcode());
  switch (MI->getOpcode()) {
  case AVM::FSQRT:
    OutMI.setOpcode(AVM::FSQRT_MC);
    return;
  case AVM::FTRUNC:
    OutMI.setOpcode(AVM::FTRUNC_MC);
    return;
  case AVM::FFLOOR:
    OutMI.setOpcode(AVM::FFLOOR_MC);
    return;
  case AVM::FCEIL:
    OutMI.setOpcode(AVM::FCEIL_MC);
    return;
  case AVM::FROUND:
    OutMI.setOpcode(AVM::FROUND_MC);
    return;
  case AVM::FMOD:
    OutMI.setOpcode(AVM::FMOD_MC);
    return;
  case AVM::FREMPIO2:
    OutMI.setOpcode(AVM::FREMPIO2_MC);
    return;
  case AVM::FMA:
    OutMI.setOpcode(AVM::FMA_MC);
    return;
  case AVM::FADD:
    OutMI.setOpcode(AVM::FADD_MC);
    return;
  case AVM::FSUB:
    OutMI.setOpcode(AVM::FSUB_MC);
    return;
  case AVM::FMUL:
    OutMI.setOpcode(AVM::FMUL_MC);
    return;
  case AVM::FDIV:
    OutMI.setOpcode(AVM::FDIV_MC);
    return;
  case AVM::S16TOF:
    OutMI.setOpcode(AVM::S16TOF_MC);
    return;
  case AVM::U16TOF:
    OutMI.setOpcode(AVM::U16TOF_MC);
    return;
  case AVM::FTOS16:
    OutMI.setOpcode(AVM::FTOS16_MC);
    return;
  case AVM::FTOU16:
    OutMI.setOpcode(AVM::FTOU16_MC);
    return;
  case AVM::S32TOF:
    OutMI.setOpcode(AVM::S32TOF_MC);
    return;
  case AVM::U32TOF:
    OutMI.setOpcode(AVM::U32TOF_MC);
    return;
  case AVM::FTOS32:
    OutMI.setOpcode(AVM::FTOS32_MC);
    return;
  case AVM::FTOU32:
    OutMI.setOpcode(AVM::FTOU32_MC);
    return;
  case AVM::FCMP:
    OutMI.setOpcode(AVM::FCMP_MC);
    return;
  default:
    break;
  }

  for (unsigned I = 0; I != MI->getNumOperands(); ++I) {
    const MachineOperand &MO = MI->getOperand(I);
    if ((MO.isReg() && MO.isImplicit()) || MO.isRegMask())
      continue;
    if (I < MI->getDesc().getNumOperands() &&
        MI->getDesc().getOperandConstraint(I, MCOI::TIED_TO) >= 0)
      continue;

    switch (MO.getType()) {
    case MachineOperand::MO_Register:
      OutMI.addOperand(MCOperand::createReg(MO.getReg()));
      break;
    case MachineOperand::MO_Immediate:
      OutMI.addOperand(MCOperand::createImm(MO.getImm()));
      break;
    case MachineOperand::MO_MachineBasicBlock:
      OutMI.addOperand(MCOperand::createExpr(
          MCSymbolRefExpr::create(MO.getMBB()->getSymbol(), Ctx)));
      break;
    case MachineOperand::MO_GlobalAddress: {
      const MCExpr *Expr =
          MCSymbolRefExpr::create(Printer.getSymbol(MO.getGlobal()), Ctx);
      if (MO.getOffset())
        Expr = MCBinaryExpr::createAdd(
            Expr, MCConstantExpr::create(MO.getOffset(), Ctx), Ctx);
      switch (MO.getTargetFlags()) {
      case AVMII::MO_NONE:
        break;
      case AVMII::MO_LO16:
        Expr = MCSpecifierExpr::create(Expr, AVM::VK_AVM_LO16, Ctx);
        break;
      case AVMII::MO_HI8:
        Expr = MCSpecifierExpr::create(Expr, AVM::VK_AVM_HI8, Ctx);
        break;
      default:
        llvm_unreachable("unsupported AVM target operand flag");
      }
      OutMI.addOperand(MCOperand::createExpr(Expr));
    } break;
    case MachineOperand::MO_ExternalSymbol:
      OutMI.addOperand(MCOperand::createExpr(MCSymbolRefExpr::create(
          Printer.GetExternalSymbolSymbol(MO.getSymbolName()), Ctx)));
      break;
    default:
      MI->print(errs());
      llvm_unreachable("unsupported AVM machine operand");
    }
  }
}
