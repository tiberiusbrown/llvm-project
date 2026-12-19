add_llvm_component_group(AVM)

# The selector and MC sublibraries share the generated AVM descriptions.
include_directories(BEFORE
  ${CMAKE_CURRENT_BINARY_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR})

set(LLVM_TARGET_DEFINITIONS AVM.td)
llvm_tablegen(AVMGenRegisterInfo.inc -gen-register-info)
llvm_tablegen(AVMGenInstrInfo.inc -gen-instr-info)
llvm_tablegen(AVMGenSubtargetInfo.inc -gen-subtarget)
llvm_tablegen(AVMGenCallingConv.inc -gen-callingconv)
llvm_tablegen(AVMGenDAGISel.inc -gen-dag-isel)
add_public_tablegen_target(AVMCommonTableGen)

add_llvm_target(AVMCodeGen
  AVMAddressReuse.cpp
  AVMAggregateArguments.cpp
  AVMAggregateReturns.cpp
  AVMArithmeticLowering.cpp
  AVMAsmPrinter.cpp
  AVMAtomicLibcalls.cpp
  AVMBranchPolarity.cpp
  AVMBytePHIs.cpp
  AVMCallLowering.cpp
  AVMCanonicalizeBooleans.cpp
  AVMCompareLowering.cpp
  AVMConstantInitializers.cpp
  AVMConstantWidths.cpp
  AVMCostModel.cpp
  AVMExitValues.cpp
  AVMExpandPseudoInsts.cpp
  AVMExpandSystemServices.cpp
  AVMFinalControlFlow.cpp
  AVMFixedFloatRegs.cpp
  AVMFrameLowering.cpp
  AVMISelAddressing.cpp
  AVMISelArithmetic.cpp
  AVMISelDAGToDAG.cpp
  AVMISelLowering.cpp
  AVMISelMemory.cpp
  AVMISelServices.cpp
  AVMInlineAsmStack.cpp
  AVMInstrInfo.cpp
  AVMIntegerCombine.cpp
  AVMLateCompare.cpp
  AVMLatePeephole.cpp
  AVMLateSelect.cpp
  AVMLateValues.cpp
  AVMLoopStrengthReduce.cpp
  AVMMCInstLower.cpp
  AVMMachineFunctionInfo.cpp
  AVMPrivateSpillCleanup.cpp
  AVMProgramMemoryWidening.cpp
  AVMRegisterInfo.cpp
  AVMRegisterRange.cpp
  AVMSelectionDAGInfo.cpp
  AVMStackObjectAlignment.cpp
  AVMStackTargets.cpp
  AVMSubtarget.cpp
  AVMSystemServiceInfo.cpp
  AVMSystemServiceRegions.cpp
  AVMTailDuplication.cpp
  AVMTargetMachine.cpp
  AVMTargetObjectFile.cpp
  AVMTargetTransformInfo.cpp
  AVMWidenOddIntegers.cpp

  DEPENDS
  AVMCommonTableGen

  LINK_COMPONENTS
  Analysis
  AsmPrinter
  AVMDesc
  AVMInfo
  CodeGen
  CodeGenTypes
  Core
  InstCombine
  IPO
  MC
  MCParser
  SelectionDAG
  Support
  Target
  TargetParser
  TransformUtils

  ADD_TO_COMPONENT
  AVM
)

add_subdirectory(AsmParser)
add_subdirectory(Disassembler)
add_subdirectory(MCTargetDesc)
add_subdirectory(TargetInfo)
