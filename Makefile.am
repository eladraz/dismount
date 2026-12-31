INCLUDES = -I $(top_srcdir)/Include -I $(XSTL_PATH)/Include -I $(PELIB_PATH)/Include

if DEBUG
DBGFLAGS = -ggdb -DDEBUG
else
DBGFLAGS = -g
endif

lib_LTLIBRARIES = libdismount.la

libdismount_la_SOURCES = Source/dismount/DefaultOpcodeDataFormatter.cpp         \
                         Source/dismount/InvalidOpcodeByte.cpp                  \
                         Source/dismount/OpcodeSubsystems.cpp                   \
                         Source/dismount/dismount.cpp                           \
                         Source/dismount/InvalidOpcodeFormatter.cpp             \
                         Source/dismount/ProcessorAddress.cpp                   \
                         Source/dismount/FlowMapper.cpp                         \
                         Source/dismount/OpcodeFormatter.cpp                    \
                         Source/dismount/StreamDisassemblerFactory.cpp          \
                         Source/dismount/FlowMapperException.cpp                \
                         Source/dismount/SectionMemoryInterface.cpp             \
                         Source/dismount/assembler/AssemblingFactory.cpp        \
                         Source/dismount/assembler/MangledNames.cpp             \
                         Source/dismount/assembler/StackInterface.cpp           \
                         Source/dismount/assembler/BinaryDependencies.cpp       \
                         Source/dismount/assembler/SecondPassBinary.cpp         \
                         Source/dismount/assembler/FirstPassBinary.cpp          \
                         Source/dismount/assembler/SecondPassInfoAndDebug.cpp   \
                         Source/dismount/assembler/DependencyException.cpp      \
                         Source/dismount/assembler/proc/ia32/IA32Assembler.cpp  \
                         Source/dismount/proc/ia32/IA32IntelNotation.cpp        \
                         Source/dismount/proc/ia32/IA32StreamDisassembler.cpp   \
                         Source/dismount/proc/ia32/IA32Opcode.cpp               \
                         Source/dismount/proc/ia32/opcodeTable.cpp              \
                         Source/dismount/proc/ia32/opcodeTableAMD64.cpp         \
                         Source/dismount/proc/ia32/opcodeTableVex.cpp           \
                         Source/dismount/proc/ia32/IA32StreamDisassemblerVex.cpp \
                         Source/dismount/proc/ia32/IA32SemanticTableVex.cpp      \
                         Source/dismount/semantics/SemanticType.cpp             \
                         Source/dismount/semantics/SemanticOperation.cpp        \
                         Source/dismount/semantics/SemanticOperand.cpp          \
                         Source/dismount/semantics/SemanticInstruction.cpp      \
                         Source/dismount/semantics/SemanticBlock.cpp            \
                         Source/dismount/semantics/OpcodeClassification.cpp     \
                         Source/dismount/semantics/ArchitectureDescription.cpp  \
                         Source/dismount/semantics/SemanticFloat.cpp            \
                         Source/dismount/semantics/SemanticFloatEnvironment.cpp \
                         Source/dismount/semantics/SemanticInterpreter.cpp      \
                         Source/dismount/semantics/SemanticLifter.cpp           \
                         Source/dismount/semantics/SemanticLegalizer.cpp        \
                         Source/dismount/semantics/SemanticLegalizerFlags.cpp \
                         Source/dismount/semantics/SemanticLegalizerWiden.cpp \
                         Source/dismount/semantics/SemanticLegalizerSubRegisters.cpp \
                         Source/dismount/semantics/SemanticPrinter.cpp          \
                         Source/dismount/semantics/SemanticLowering.cpp         \
                         Source/dismount/semantics/SemanticLoweredBlock.cpp     \
                         Source/dismount/semantics/SemanticLoweringSupport.cpp  \
                         Source/dismount/proc/ia32/AMD64Lowering.cpp            \
                         Source/dismount/proc/ia32/AMD64LoweringWide.cpp        \
                         Source/dismount/proc/ia32/AMD64LoweringInteger.cpp     \
                         Source/dismount/proc/ia32/AMD64LoweringAtomic.cpp      \
                         Source/dismount/proc/ia32/AMD64LoweringFloat.cpp       \
                         Source/dismount/proc/ia32/AMD64LoweringX87.cpp         \
                         Source/dismount/proc/ia32/IA32Architecture.cpp         \
                         Source/dismount/proc/ia32/AMD64Architecture.cpp        \
                         Source/dismount/proc/ia32/IA32OperandDecoder.cpp       \
                         Source/dismount/proc/ia32/IA32Semantics.cpp            \
                         Source/dismount/proc/ia32/IA32SemanticTable.cpp        \
                         Source/dismount/proc/ia32/IA32SemanticTableSegments.cpp \
                         Source/dismount/proc/ia32/IA32SemanticTableAMD64.cpp   \
                         Source/dismount/proc/ia32/IA32SemanticTableX87.cpp     \
                         Source/dismount/proc/ia32/IA32SemanticTableSimd.cpp \
                         Source/dismount/proc/arm/ArmArchitecture.cpp           \
                         Source/dismount/proc/arm/Arm64Architecture.cpp \
                         Source/dismount/proc/arm/A64Lowering.cpp \
                         Source/dismount/proc/arm/A64BlockLowering.cpp \
                         Source/dismount/proc/arm/A64LoweringCore.cpp \
                         Source/dismount/proc/arm/A64LoweringTemporaries.cpp \
                         Source/dismount/proc/arm/A64TargetArchitecture.cpp \
                         Source/dismount/proc/arm/A64LoweringModule.cpp \
                         Source/dismount/proc/arm/A64LoweringMemory.cpp \
                         Source/dismount/proc/arm/A64LoweringAlu.cpp \
                         Source/dismount/proc/arm/A64LoweringShift.cpp \
                         Source/dismount/proc/arm/A64LoweringConvertInteger.cpp \
                         Source/dismount/proc/arm/A64LoweringAtomicLoops.cpp \
                         Source/dismount/proc/arm/A64LoweringInteger.cpp \
                         Source/dismount/proc/arm/A64LoweringSaturate.cpp \
                         Source/dismount/proc/arm/A64LoweringFloat.cpp \
                         Source/dismount/proc/arm/A64LoweringFloatNan.cpp \
                         Source/dismount/proc/arm/A64LoweringConvert.cpp \
                         Source/dismount/proc/arm/A64LoweringConvertNearest.cpp \
                         Source/dismount/proc/arm/A64LoweringFloatRules.cpp \
                         Source/dismount/proc/arm/A64LoweringWide.cpp \
                         Source/dismount/proc/arm/A64LoweringWideDivide.cpp \
                         Source/dismount/proc/arm/A64LoweringWideLanes.cpp \
                         Source/dismount/proc/arm/A64LoweringPacked.cpp \
                         Source/dismount/proc/arm/A64LoweringPackedLanes.cpp \
                         Source/dismount/proc/arm/A64LoweringPackedSsse.cpp \
                         Source/dismount/proc/arm/A64LoweringPackedConvert.cpp \
                         Source/dismount/proc/arm/A64LoweringFloatPacked.cpp \
                         Source/dismount/proc/arm/A64LoweringVector.cpp \
                         Source/dismount/proc/arm/A64LoweringVectorLanes.cpp \
                         Source/dismount/proc/arm/A64LoweringAtomic.cpp \
                         Source/dismount/proc/arm/A64LoweringX87.cpp \
                         Source/dismount/proc/arm/A64LoweringX87Coverage.cpp \
                         Source/dismount/proc/riscv/RiscvArchitecture.cpp \
                         Source/dismount/proc/riscv/RiscvSemantics.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticTable.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticTableVector.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticVector.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftVectorConfig.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftVectorMemory.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftVectorInteger.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftVectorFixed.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftVectorFloat.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftVectorBits.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftVectorCrypto.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftVectorMask.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftVectorPermute.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticTablePrivileged.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftCommon.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftInteger.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftFloat.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftAtomic.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftSystem.cpp \
                         Source/dismount/proc/riscv/RiscvSemanticLiftCrypto.cpp \
                         Source/dismount/proc/riscv/RiscvHelpers.cpp \
                         Source/dismount/proc/arm/ArmSemantics.cpp \
                         Source/dismount/proc/arm/ArmSemanticTable.cpp \
                         Source/dismount/proc/arm/ArmSemanticLift32.cpp \
                         Source/dismount/proc/arm/ArmSemanticLift32Memory.cpp \
                         Source/dismount/proc/arm/ArmSemanticLiftVfp.cpp \
                         Source/dismount/proc/arm/ArmSemanticLiftNeon.cpp \
                         Source/dismount/proc/arm/ArmSemanticLiftNeonMemory.cpp \
                         Source/dismount/proc/arm/ArmSemanticLiftCrypto.cpp \
                         Source/dismount/proc/arm/ArmSemanticTableSimd.cpp \
                         Source/dismount/proc/arm/Arm64SemanticTable.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLift.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftMemory.cpp \
                         Source/dismount/proc/arm/Arm64SemanticSveHelpers.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSve.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSvePredicate.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSveMemory.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSveFloat.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSve2.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSve2Wide.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSveFloat2.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSveQuad.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSveCrypto.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSveMisc.cpp \
                         Source/dismount/proc/arm/Arm64SemanticTableSve.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSimd.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSimdInteger.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftFloat.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSimdMemory.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftCrypto.cpp \
                         Source/dismount/proc/arm/Arm64SemanticTableSimd.cpp \
                         Source/dismount/proc/arm/Arm64SemanticTableSme.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSme.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSmeOuter.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSmeArray.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSmeVector.cpp \
                         Source/dismount/proc/arm/Arm64SemanticLiftSmeConvert.cpp \
                         Source/dismount/assembler/proc/arm/ArmAssembler.cpp \
                         Source/dismount/assembler/proc/arm/ArmAssemblerA32.cpp \
                         Source/dismount/assembler/proc/arm/A64Emitter.cpp \
                         Source/dismount/assembler/proc/arm/A64EmitterMemory.cpp \
                         Source/dismount/assembler/proc/arm/A64EmitterAtomic.cpp \
                         Source/dismount/assembler/proc/arm/A64EmitterBits.cpp \
                         Source/dismount/assembler/proc/arm/A64EmitterBitfield.cpp \
                         Source/dismount/assembler/proc/arm/A64EmitterFixup.cpp \
                         Source/dismount/assembler/proc/arm/A64EmitterInteger.cpp \
                         Source/dismount/assembler/proc/arm/A64EmitterFloat.cpp \
                         Source/dismount/assembler/proc/arm/A64EmitterSimd.cpp \
                         Source/dismount/assembler/proc/arm/A64EmitterSimdMove.cpp \
                         Source/dismount/proc/arm/ArmInstructionSet.cpp \
                         Source/dismount/proc/arm/ArmFeatures.cpp \
                         Source/dismount/proc/arm/ArmOpcode.cpp \
                         Source/dismount/proc/arm/ArmOperandCodec.cpp \
                         Source/dismount/proc/arm/ArmOperandCodecA32.cpp \
                         Source/dismount/proc/arm/ArmOperandCodecA32Memory.cpp \
                         Source/dismount/proc/arm/ArmOperandCodecA32Thumb.cpp \
                         Source/dismount/proc/arm/ArmOperandCodecA32Simd.cpp \
                         Source/dismount/proc/arm/ArmNotationA32.cpp \
                         Source/dismount/proc/arm/ArmNotationA32Simd.cpp \
                         Source/dismount/proc/arm/ArmOperandCodecA64.cpp \
                         Source/dismount/proc/arm/ArmOperandCodecSve.cpp \
                         Source/dismount/proc/arm/ArmOperandCodecSme.cpp \
                         Source/dismount/proc/arm/ArmOperandCodecSimd.cpp \
                         Source/dismount/proc/arm/ArmOperandNames.cpp \
                         Source/dismount/proc/arm/Arm64Names.cpp \
                         Source/dismount/proc/arm/ArmNotation.cpp \
                         Source/dismount/proc/arm/ArmStreamDisassembler.cpp \
                         Source/dismount/proc/arm/Arm64EncodingTable.cpp \
                         Source/dismount/proc/arm/Arm64EncodingTableSimd.cpp \
                         Source/dismount/proc/arm/Arm64EncodingTableSve.cpp \
                         Source/dismount/proc/arm/Arm64EncodingTableSme.cpp \
                         Source/dismount/proc/arm/ArmEncodingTableA32.cpp \
                         Source/dismount/proc/arm/ArmEncodingTableA32Simd.cpp \
                         Source/dismount/proc/arm/ArmEncodingTableT16.cpp \
                         Source/dismount/proc/arm/ArmEncodingTableT32.cpp \
                         Source/dismount/proc/riscv/RiscvInstructionSet.cpp \
                         Source/dismount/proc/riscv/RiscvFeatures.cpp \
                         Source/dismount/proc/riscv/RiscvCsrNames.cpp \
                         Source/dismount/proc/riscv/RiscvOperandCodec.cpp \
                         Source/dismount/proc/riscv/RiscvOperandCodecCompressed.cpp \
                         Source/dismount/proc/riscv/RiscvOperandCodecVector.cpp \
                         Source/dismount/proc/riscv/RiscvEncodingTable.cpp \
                         Source/dismount/proc/riscv/RiscvEncodingTableCompressed.cpp \
                         Source/dismount/proc/riscv/RiscvEncodingTablePrivileged.cpp \
                         Source/dismount/proc/riscv/RiscvEncodingTableVector.cpp \
                         Source/dismount/proc/riscv/RiscvEncodingTableVectorMemory.cpp \
                         Source/dismount/proc/riscv/RiscvEncodingTableVectorExtension.cpp \
                         Source/dismount/proc/riscv/RiscvOpcode.cpp \
                         Source/dismount/proc/riscv/RiscvNotation.cpp \
                         Source/dismount/proc/riscv/RiscvStreamDisassembler.cpp \
                         Source/dismount/assembler/proc/riscv/RiscvAssembler.cpp \
                         Source/dismount/assembler/proc/riscv/RiscvAssemblerPseudo.cpp \
                         Source/dismount/assembler/proc/riscv/RV64Emitter.cpp \
                         Source/dismount/assembler/proc/riscv/RV64EmitterBits.cpp \
                         Source/dismount/assembler/proc/riscv/RV64EmitterFloat.cpp \
                         Source/dismount/proc/riscv/RV64Lowering.cpp \
                         Source/dismount/proc/riscv/RV64LoweringCore.cpp \
                         Source/dismount/proc/riscv/RV64LoweringMemory.cpp \
                         Source/dismount/proc/riscv/RV64LoweringFloat.cpp \
                         Source/dismount/proc/riscv/RV64LoweringFloatRules.cpp \
                         Source/dismount/proc/riscv/RV64LoweringConvert.cpp \
                         Source/dismount/proc/riscv/RV64LoweringShift.cpp \
                         Source/dismount/proc/riscv/RV64LoweringModule.cpp \
                         Source/dismount/proc/riscv/RV64LoweringAlu.cpp \
                         Source/dismount/proc/riscv/RV64LoweringBits.cpp \
                         Source/dismount/proc/riscv/RV64LoweringInteger.cpp \
                         Source/dismount/proc/riscv/RV64LoweringWide.cpp \
                         Source/dismount/proc/riscv/RV64LoweringLanes.cpp \
                         Source/dismount/proc/riscv/RV64LoweringSimd.cpp \
                         Source/dismount/proc/riscv/RV64LoweringVector.cpp \
                         Source/dismount/proc/riscv/RV64LoweringAtomic.cpp \
                         Source/dismount/proc/riscv/RV64TargetArchitecture.cpp \
                         Source/dismount/assembler/proc/riscv/RV64EmitterAtomic.cpp \
                         Source/dismount/assembler/proc/riscv/RV64EmitterInteger.cpp \
                         Source/dismount/assembler/proc/riscv/RV64EmitterConstants.cpp



libdismount_la_CFLAGS = $(CFLAGS_DISMOUNT_COMMON) $(DBGFLAGS) $(AM_CFLAGS)
libdismount_la_CPPFLAGS = $(CFLAGS_DISMOUNT_COMMON) $(DBGFLAGS) $(AM_CFLAGS)

if UNICODE
libdismount_la_CFLAGS+= -DXSTL_UNICODE -D_UNICODE
libdismount_la_CPPFLAGS+= -DXSTL_UNICODE -D_UNICODE
endif

if TESTS
SUBDIRS = . tests
endif

DIST_SUBDIRS = ${SUBDIRS}

