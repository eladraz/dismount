cmake_minimum_required (VERSION 2.6...3.5)
project (dismount)
set (dismount_VERSION_MAJOR 1)
set (dismount_VERSION_MINOR 0)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -fPIC  -Wno-write-strings")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -fPIC  -Wno-write-strings")

set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/out/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/out/lib)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_SOURCE_DIR}/out/bin)

if(NOT CMAKE_BUILD_TYPE)
	message(WARNING "cmake was execute without specify build type, run cmake -DCMAKE_BUILD_TYPE=Release for release build")
	set(CMAKE_BUILD_TYPE Debug)
endif()

if(CMAKE_BUILD_TYPE MATCHES Debug)
	set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -ggdb -DDEBUG")
	set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -ggdb -DDEBUG")
endif()

if(CMAKE_BUILD_TYPE MATCHES RelWithDebInfo)
	set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -g")
	set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g")
endif()

include_directories($ENV{XSTL_PATH}/Include)
include_directories(Include)

add_definitions(-DXSTL_UNICODE)
add_definitions(-D_UNICODE)

list(APPEND DISMOUNT_LIB_FILES
	Source/dismount/DefaultOpcodeDataFormatter.cpp
	Source/dismount/InvalidOpcodeByte.cpp
	Source/dismount/OpcodeSubsystems.cpp
	Source/dismount/dismount.cpp
	Source/dismount/InvalidOpcodeFormatter.cpp
	Source/dismount/ProcessorAddress.cpp
	Source/dismount/FlowMapper.cpp
	Source/dismount/OpcodeFormatter.cpp
	Source/dismount/StreamDisassemblerFactory.cpp
	Source/dismount/FlowMapperException.cpp
	Source/dismount/SectionMemoryInterface.cpp
	Source/dismount/assembler/AssemblingFactory.cpp
	Source/dismount/assembler/MangledNames.cpp
	Source/dismount/assembler/StackInterface.cpp
	Source/dismount/assembler/BinaryDependencies.cpp
	Source/dismount/assembler/SecondPassBinary.cpp
	Source/dismount/assembler/FirstPassBinary.cpp
	Source/dismount/assembler/SecondPassInfoAndDebug.cpp
	Source/dismount/assembler/DependencyException.cpp
	Source/dismount/assembler/proc/ia32/IA32Assembler.cpp
	Source/dismount/proc/ia32/IA32IntelNotation.cpp
	Source/dismount/proc/ia32/IA32StreamDisassembler.cpp
	Source/dismount/proc/ia32/IA32Opcode.cpp
	Source/dismount/proc/ia32/opcodeTable.cpp
	Source/dismount/proc/ia32/opcodeTableAMD64.cpp
	Source/dismount/proc/ia32/opcodeTableVex.cpp
	Source/dismount/proc/ia32/IA32StreamDisassemblerVex.cpp
	Source/dismount/proc/ia32/IA32SemanticTableVex.cpp
	Source/dismount/semantics/SemanticType.cpp
	Source/dismount/semantics/SemanticOperation.cpp
	Source/dismount/semantics/SemanticOperand.cpp
	Source/dismount/semantics/SemanticInstruction.cpp
	Source/dismount/semantics/SemanticBlock.cpp
	Source/dismount/semantics/OpcodeClassification.cpp
	Source/dismount/semantics/ArchitectureDescription.cpp
	Source/dismount/semantics/SemanticFloat.cpp
	Source/dismount/semantics/SemanticFloatEnvironment.cpp
	Source/dismount/semantics/SemanticInterpreter.cpp
	Source/dismount/semantics/SemanticLifter.cpp
	Source/dismount/semantics/SemanticLegalizer.cpp
	Source/dismount/semantics/SemanticLegalizerFlags.cpp
	Source/dismount/semantics/SemanticLegalizerWiden.cpp
	Source/dismount/semantics/SemanticLegalizerSubRegisters.cpp
	Source/dismount/semantics/SemanticPrinter.cpp
	Source/dismount/semantics/SemanticLowering.cpp
	Source/dismount/semantics/SemanticLoweredBlock.cpp
	Source/dismount/semantics/SemanticLoweringSupport.cpp
	Source/dismount/proc/ia32/AMD64Lowering.cpp
	Source/dismount/proc/ia32/AMD64LoweringWide.cpp
	Source/dismount/proc/ia32/AMD64LoweringInteger.cpp
	Source/dismount/proc/ia32/AMD64LoweringAtomic.cpp
	Source/dismount/proc/ia32/AMD64LoweringFloat.cpp
	Source/dismount/proc/ia32/AMD64LoweringX87.cpp
	Source/dismount/proc/ia32/IA32Architecture.cpp
	Source/dismount/proc/ia32/AMD64Architecture.cpp
	Source/dismount/proc/ia32/IA32OperandDecoder.cpp
	Source/dismount/proc/ia32/IA32Semantics.cpp
	Source/dismount/proc/ia32/IA32SemanticTable.cpp
	Source/dismount/proc/ia32/IA32SemanticTableSegments.cpp
	Source/dismount/proc/ia32/IA32SemanticTableAMD64.cpp
	Source/dismount/proc/ia32/IA32SemanticTableX87.cpp
	Source/dismount/proc/ia32/IA32SemanticTableSimd.cpp
	# ARM: the architecture descriptions of the semantic layer
	Source/dismount/proc/arm/ArmArchitecture.cpp
	Source/dismount/proc/arm/Arm64Architecture.cpp
	Source/dismount/proc/arm/A64Lowering.cpp
	Source/dismount/proc/arm/A64BlockLowering.cpp
	Source/dismount/proc/arm/A64LoweringCore.cpp
	Source/dismount/proc/arm/A64TargetArchitecture.cpp
	Source/dismount/proc/arm/A64LoweringModule.cpp
	Source/dismount/proc/arm/A64LoweringMemory.cpp
	Source/dismount/proc/arm/A64LoweringAlu.cpp
	Source/dismount/proc/arm/A64LoweringShift.cpp
	Source/dismount/proc/arm/A64LoweringConvertInteger.cpp
	Source/dismount/proc/arm/A64LoweringAtomicLoops.cpp
	Source/dismount/proc/arm/A64LoweringInteger.cpp
	Source/dismount/proc/arm/A64LoweringSaturate.cpp
	Source/dismount/proc/arm/A64LoweringFloat.cpp
	Source/dismount/proc/arm/A64LoweringFloatNan.cpp
	Source/dismount/proc/arm/A64LoweringConvert.cpp
	Source/dismount/proc/arm/A64LoweringConvertNearest.cpp
	Source/dismount/proc/arm/A64LoweringFloatRules.cpp
	Source/dismount/proc/arm/A64LoweringWide.cpp
	Source/dismount/proc/arm/A64LoweringWideDivide.cpp
	Source/dismount/proc/arm/A64LoweringWideLanes.cpp
	Source/dismount/proc/arm/A64LoweringPacked.cpp
	Source/dismount/proc/arm/A64LoweringPackedLanes.cpp
	Source/dismount/proc/arm/A64LoweringPackedSsse.cpp
	Source/dismount/proc/arm/A64LoweringPackedConvert.cpp
	Source/dismount/proc/arm/A64LoweringFloatPacked.cpp
	Source/dismount/proc/arm/A64LoweringTemporaries.cpp
	Source/dismount/proc/arm/A64LoweringVector.cpp
	Source/dismount/proc/arm/A64LoweringVectorLanes.cpp
	Source/dismount/proc/arm/A64LoweringAtomic.cpp
	Source/dismount/proc/arm/A64LoweringX87.cpp
	Source/dismount/proc/arm/A64LoweringX87Coverage.cpp
	Source/dismount/proc/arm/ArmSemantics.cpp
	Source/dismount/proc/arm/ArmSemanticTable.cpp
	Source/dismount/proc/arm/ArmSemanticLift32.cpp
	Source/dismount/proc/arm/ArmSemanticLift32Memory.cpp
	Source/dismount/proc/arm/ArmSemanticLiftVfp.cpp
	Source/dismount/proc/arm/ArmSemanticLiftNeon.cpp
	Source/dismount/proc/arm/ArmSemanticLiftNeonMemory.cpp
	Source/dismount/proc/arm/ArmSemanticLiftCrypto.cpp
	Source/dismount/proc/arm/ArmSemanticTableSimd.cpp
	Source/dismount/proc/arm/Arm64SemanticTable.cpp
	Source/dismount/proc/arm/Arm64SemanticLift.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftMemory.cpp
	Source/dismount/proc/arm/Arm64SemanticSveHelpers.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSve.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSvePredicate.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSveMemory.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSveFloat.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSve2.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSve2Wide.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSveFloat2.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSveQuad.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSveCrypto.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSveMisc.cpp
	Source/dismount/proc/arm/Arm64SemanticTableSve.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSimd.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSimdInteger.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftFloat.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSimdMemory.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftCrypto.cpp
	Source/dismount/proc/arm/Arm64SemanticTableSimd.cpp
	Source/dismount/proc/arm/Arm64SemanticTableSme.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSme.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSmeOuter.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSmeArray.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSmeVector.cpp
	Source/dismount/proc/arm/Arm64SemanticLiftSmeConvert.cpp
	Source/dismount/assembler/proc/arm/ArmAssembler.cpp
	Source/dismount/assembler/proc/arm/ArmAssemblerA32.cpp
	Source/dismount/assembler/proc/arm/A64Emitter.cpp
	Source/dismount/assembler/proc/arm/A64EmitterMemory.cpp
	Source/dismount/assembler/proc/arm/A64EmitterAtomic.cpp
	Source/dismount/assembler/proc/arm/A64EmitterBits.cpp
	Source/dismount/assembler/proc/arm/A64EmitterBitfield.cpp
	Source/dismount/assembler/proc/arm/A64EmitterFixup.cpp
	Source/dismount/assembler/proc/arm/A64EmitterInteger.cpp
	Source/dismount/assembler/proc/arm/A64EmitterFloat.cpp
	Source/dismount/assembler/proc/arm/A64EmitterSimd.cpp
	Source/dismount/assembler/proc/arm/A64EmitterSimdMove.cpp
	Source/dismount/proc/arm/ArmInstructionSet.cpp
	# RISC-V: the architecture description and the semantic layer
	Source/dismount/proc/riscv/RiscvArchitecture.cpp
	Source/dismount/proc/riscv/RiscvSemantics.cpp
	Source/dismount/proc/riscv/RiscvSemanticTable.cpp
	Source/dismount/proc/riscv/RiscvSemanticTableVector.cpp
	Source/dismount/proc/riscv/RiscvSemanticVector.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftVectorConfig.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftVectorMemory.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftVectorInteger.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftVectorFixed.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftVectorFloat.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftVectorBits.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftVectorCrypto.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftVectorMask.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftVectorPermute.cpp
	Source/dismount/proc/riscv/RiscvSemanticTablePrivileged.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftCommon.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftInteger.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftFloat.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftAtomic.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftSystem.cpp
	Source/dismount/proc/riscv/RiscvSemanticLiftCrypto.cpp
	Source/dismount/proc/riscv/RiscvHelpers.cpp
	Source/dismount/proc/arm/ArmFeatures.cpp
	Source/dismount/proc/arm/ArmOpcode.cpp
	Source/dismount/proc/arm/ArmOperandCodec.cpp
	Source/dismount/proc/arm/ArmOperandCodecA32.cpp
	Source/dismount/proc/arm/ArmOperandCodecA32Memory.cpp
	Source/dismount/proc/arm/ArmOperandCodecA32Thumb.cpp
	Source/dismount/proc/arm/ArmOperandCodecA32Simd.cpp
	Source/dismount/proc/arm/ArmNotationA32.cpp
	Source/dismount/proc/arm/ArmNotationA32Simd.cpp
	Source/dismount/proc/arm/ArmOperandCodecA64.cpp
	Source/dismount/proc/arm/ArmOperandCodecSve.cpp
	Source/dismount/proc/arm/ArmOperandCodecSme.cpp
	Source/dismount/proc/arm/ArmOperandCodecSimd.cpp
	Source/dismount/proc/arm/ArmOperandNames.cpp
	Source/dismount/proc/arm/Arm64Names.cpp
	Source/dismount/proc/arm/ArmNotation.cpp
	Source/dismount/proc/arm/ArmStreamDisassembler.cpp
	Source/dismount/proc/arm/Arm64EncodingTable.cpp
	Source/dismount/proc/arm/Arm64EncodingTableSimd.cpp
	Source/dismount/proc/arm/Arm64EncodingTableSve.cpp
	Source/dismount/proc/arm/Arm64EncodingTableSme.cpp
	Source/dismount/proc/arm/ArmEncodingTableA32.cpp
	Source/dismount/proc/arm/ArmEncodingTableA32Simd.cpp
	Source/dismount/proc/arm/ArmEncodingTableT16.cpp
	Source/dismount/proc/arm/ArmEncodingTableT32.cpp
	Source/dismount/proc/riscv/RiscvInstructionSet.cpp
	Source/dismount/proc/riscv/RiscvFeatures.cpp
	Source/dismount/proc/riscv/RiscvCsrNames.cpp
	Source/dismount/proc/riscv/RiscvOperandCodec.cpp
	Source/dismount/proc/riscv/RiscvOperandCodecCompressed.cpp
	Source/dismount/proc/riscv/RiscvOperandCodecVector.cpp
	Source/dismount/proc/riscv/RiscvEncodingTable.cpp
	Source/dismount/proc/riscv/RiscvEncodingTableCompressed.cpp
	Source/dismount/proc/riscv/RiscvEncodingTablePrivileged.cpp
	Source/dismount/proc/riscv/RiscvEncodingTableVector.cpp
	Source/dismount/proc/riscv/RiscvEncodingTableVectorMemory.cpp
	Source/dismount/proc/riscv/RiscvEncodingTableVectorExtension.cpp
	Source/dismount/proc/riscv/RiscvOpcode.cpp
	Source/dismount/proc/riscv/RiscvNotation.cpp
	Source/dismount/proc/riscv/RiscvStreamDisassembler.cpp
	Source/dismount/assembler/proc/riscv/RiscvAssembler.cpp
	Source/dismount/assembler/proc/riscv/RiscvAssemblerPseudo.cpp
	Source/dismount/assembler/proc/riscv/RV64Emitter.cpp
	Source/dismount/assembler/proc/riscv/RV64EmitterBits.cpp
	Source/dismount/assembler/proc/riscv/RV64EmitterAtomic.cpp
	Source/dismount/assembler/proc/riscv/RV64EmitterFloat.cpp
	Source/dismount/proc/riscv/RV64Lowering.cpp
	Source/dismount/proc/riscv/RV64LoweringCore.cpp
	Source/dismount/proc/riscv/RV64LoweringMemory.cpp
	Source/dismount/proc/riscv/RV64LoweringModule.cpp
	Source/dismount/proc/riscv/RV64LoweringFloat.cpp
	Source/dismount/proc/riscv/RV64LoweringFloatRules.cpp
	Source/dismount/proc/riscv/RV64LoweringConvert.cpp
	Source/dismount/proc/riscv/RV64LoweringShift.cpp
	Source/dismount/proc/riscv/RV64LoweringAlu.cpp
	Source/dismount/proc/riscv/RV64LoweringBits.cpp
	Source/dismount/proc/riscv/RV64LoweringInteger.cpp
	Source/dismount/proc/riscv/RV64LoweringWide.cpp
	Source/dismount/proc/riscv/RV64LoweringLanes.cpp
	Source/dismount/proc/riscv/RV64LoweringSimd.cpp
	Source/dismount/proc/riscv/RV64LoweringVector.cpp
	Source/dismount/proc/riscv/RV64LoweringAtomic.cpp
	Source/dismount/proc/riscv/RV64TargetArchitecture.cpp
	Source/dismount/assembler/proc/riscv/RV64EmitterInteger.cpp
	Source/dismount/assembler/proc/riscv/RV64EmitterConstants.cpp
)

add_library(dismount_static STATIC ${DISMOUNT_LIB_FILES})
add_library(dismount SHARED ${DISMOUNT_LIB_FILES})

# Try to find CMake single library
	find_library(LIBXSTLCM xStlcm HINTS $ENV{XSTL_PATH}/out/lib)
	target_link_libraries(dismount ${LIBXSTLCM})
if(NOT LIBXSTLCM)
# Compatibility mode with autotools (Only linux) isn't fully tested.
	find_library(LIBXSTL xstl HINTS $ENV{XSTL_PATH}/out/lib)
	find_library(LIBXSTL_DATA xstl_data HINTS $ENV{XSTL_PATH}/out/lib)
	find_library(LIBXSTL_EXCEPT xstl_except HINTS $ENV{XSTL_PATH}/out/lib)
	find_library(LIBXSTL_OS xstl_os HINTS $ENV{XSTL_PATH}/out/lib)
	find_library(LIBXSTL_PARSER xstl_parser HINTS $ENV{XSTL_PATH}/out/lib)
	find_library(LIBXSTL_STREAM xstl_stream HINTS $ENV{XSTL_PATH}/out/lib)
	find_library(LIBXSTL_UNIX xstl_unix HINTS $ENV{XSTL_PATH}/out/lib)

	target_link_libraries(dismount ${LIBXSTL} ${LIBXSTL_DATA} ${LIBXSTL_EXCEPT}
	                               ${LIBXSTL_OS} ${LIBXSTL_PARSER} ${LIBXSTL_STREAM}
	                               ${LIBXSTL_UNIX})
endif()
if (UNIX)
	set(CMAKE_MACOSX_RPATH 1)
	add_definitions(-DLINUX)
endif()
if (WIN32)
	add_definitions(-DWIN32)
endif()

# Test programs: `dismount_cli` (tests/ia32, used by run_compat.py) and
# `test_dismount` (the xStl harness unit test). Off by default.
option(DISMOUNT_BUILD_TESTS "Build dismount_cli and test_dismount" OFF)
if(DISMOUNT_BUILD_TESTS)
	find_package(Threads)
	if(NOT LIBXSTLCM)
		message(FATAL_ERROR "DISMOUNT_BUILD_TESTS needs the CMake xStl library (libxStlcm)")
	endif()
	set(DISMOUNT_TEST_LIBS dismount_static ${LIBXSTLCM} ${CMAKE_THREAD_LIBS_INIT})

	add_executable(dismount_cli tests/ia32/dismount_cli.cpp)
	target_link_libraries(dismount_cli ${DISMOUNT_TEST_LIBS})

	add_executable(test_dismount
		tests/TestIA32AssemblerDisassembler.cpp
		tests/TestAMD64Disassembler.cpp
		tests/TestAMD64Assembler.cpp
		tests/TestArm64Disassembler.cpp
		tests/TestA64Emitter.cpp
		tests/TestA64EmitterCore.cpp
		tests/TestA64EmitterMemory.cpp
		tests/TestA64EmitterAtomic.cpp
		tests/TestA64EmitterBits.cpp
		tests/TestA64EmitterInteger.cpp
		tests/TestA64EmitterFloat.cpp
		tests/TestA64EmitterSimd.cpp
		tests/TestRV64Emitter.cpp
		tests/TestRV64EmitterBits.cpp
		tests/TestRV64EmitterFixups.cpp
		tests/TestRV64EmitterFloatErrors.cpp
		tests/TestRV64Lowering.cpp
		tests/TestRV64LoweringDriver.cpp
		tests/TestRV64LoweringCore.cpp
		tests/TestRV64LoweringMemory.cpp
		tests/TestRV64LoweringModule.cpp
		tests/TestRV64LoweringFloat.cpp
		tests/TestRV64LoweringFloatRules.cpp
		tests/TestRV64LoweringConvert.cpp
		tests/TestRV64LoweringShift.cpp
		tests/TestRV64LoweringAlu.cpp
		tests/TestRV64LoweringSynthetic.cpp
		tests/TestRV64LoweringSyntheticFloat.cpp
		tests/TestRV64LoweringCarry.cpp
		tests/TestRV64LoweringBits.cpp
		tests/TestRV64LoweringInteger.cpp
		tests/TestRV64LoweringWide.cpp
		tests/TestRV64LoweringLanes.cpp
		tests/TestRV64LoweringAtomic.cpp
		tests/TestRV64LoweringLitmus.cpp
		tests/TestRV64LoweringVector.cpp
		tests/TestRV64LoweringX86.cpp
		tests/TestRV64LoweringGolden.cpp
		tests/TestRV64EmitterAtomic.cpp
		tests/TestRV64EmitterConstants.cpp
		tests/TestRiscvDisassembler.cpp
		tests/TestRiscvVector.cpp
		tests/TestArm64Sve.cpp
		tests/TestArm64Sme.cpp
		tests/TestArm64Simd.cpp
		tests/TestArmAArch32Disassembler.cpp
		tests/TestSemantics.cpp
		tests/TestAMD64Semantics.cpp
		tests/TestIA32SemanticsModule.cpp
		tests/TestSemanticFloat.cpp
		tests/TestArmArchitecture.cpp
		tests/TestRiscvArchitecture.cpp
		tests/TestRiscvSemantics.cpp
		tests/TestRiscvModuleRelative.cpp
		tests/TestRiscvSemanticsVector.cpp
		tests/TestSemanticPrinter.cpp
		tests/TestSemanticLowering.cpp
		tests/TestSemanticLoweringSupport.cpp
		tests/TestSemanticLegalizerArm64.cpp
		tests/TestSemanticLegalizerIA32SubRegisters.cpp
		tests/TestSemanticLoweringFloat.cpp
		tests/TestSemanticLoweringX87.cpp
		tests/TestSemanticLoweringWide.cpp
		tests/TestSemanticLoweringInteger.cpp
		tests/TestSemanticLoweringArm64.cpp
		tests/TestSemanticLoweringRiscv.cpp
		tests/TestSemanticLoweringGolden.cpp
		tests/TestA64Lowering.cpp
		tests/LoweringDifferential.cpp
		tests/LoweringRowsArm64.cpp
		tests/LoweringRowsRiscv.cpp
		tests/LoweringCasesInteger.cpp
		tests/LoweringCasesCarry.cpp
		tests/LoweringCasesWide.cpp
		tests/LoweringCasesFloat.cpp
		tests/TestA64LoweringCore.cpp
		tests/TestA64LoweringMemory.cpp
		tests/TestA64LoweringAtomic.cpp
		tests/TestA64LoweringX87.cpp
		tests/TestA64LoweringAlloc.cpp
		tests/TestA64LoweringLitmus.cpp
		tests/TestAMD64LoweringLitmus.cpp
		tests/TestA64LoweringAtomicsRiscv.cpp
		tests/TestA64LoweringAlu.cpp
		tests/TestA64LoweringConvert.cpp
		tests/TestA64LoweringFloat.cpp
		tests/TestA64LoweringFloatRules.cpp
		tests/TestA64LoweringWide.cpp
		tests/TestA64LoweringVector.cpp
		tests/TestA64LoweringInteger.cpp
		tests/TestA64LoweringModule.cpp
		tests/TestA64LoweringArm64.cpp
		tests/TestA64LoweringX86.cpp
		tests/TestA64LoweringPic.cpp
		tests/TestA64LoweringRiscv.cpp
		tests/LoweringLiftBack.cpp
		tests/LoweringBackendRv64.cpp
		tests/TestRV64LoweringRiscv.cpp
		tests/TestRV64LoweringArm64.cpp
		tests/TestRV64LoweringHarness.cpp
		tests/TestA64LoweringCarry.cpp
		tests/TestA64LoweringSynthetic.cpp
		tests/TestA64LoweringSyntheticWide.cpp
		tests/TestA64LoweringSyntheticFloat.cpp
		tests/TestSemanticFloatRiscv.cpp
		tests/TestArm64Semantics.cpp
		tests/TestArm64SemanticsSve.cpp
		tests/TestArm64SemanticsSimd.cpp
		tests/TestArm64SemanticsSme.cpp
		tests/TestSemanticFloatArm.cpp
		tests/TestArmAArch32Semantics.cpp
		tests/TestSemanticLegalizerIA32Flags.cpp
		tests/TestSemanticLegalizerWiden.cpp
		tests/TestSemanticLegalizerTso.cpp
		tests/TestA64LoweringFloatEnv.cpp
		$ENV{XSTL_PATH}/tests/tests.cpp)
	target_link_libraries(test_dismount ${DISMOUNT_TEST_LIBS})
endif()
