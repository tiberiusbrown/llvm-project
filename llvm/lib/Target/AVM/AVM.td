//===- AVM.td - Top-level AVM target definition ------------*- tablegen -*-===//

include "llvm/Target/Target.td"
include "AVMRegisterInfo.td"
include "AVMInstrInfo.td"
include "AVMCallingConv.td"

// Use AVMGeneralReg for generic MachineInstr pseudos' ptr_rc operands, which
// represent 16-bit data pointers on AVM.
defm : RemapAllTargetPseudoPointerOperands<AVMGeneralReg>;

def FeatureV1 : SubtargetFeature<"v1", "IsV1", "true",
                                  "AVM Version 1 ISA">;
include "AVMSchedule.td"
def : Processor<"avm1", NoItineraries, [FeatureV1]>;
def : Processor<"generic", NoItineraries, [FeatureV1]>;

def AVMInstrInfo : InstrInfo;
def AVM : Target {
  let InstructionSet = AVMInstrInfo;
}
