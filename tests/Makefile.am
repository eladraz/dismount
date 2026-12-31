INCLUDES = -I ../Include -I $(XSTL_PATH)/Include -I $(PELIB_PATH)/Include

if DEBUG
DBGFLAGS = -ggdb -DDEBUG
else
DBGFLAGS = -g
endif

if PELIB
LIBFLAGS = -L$(PELIB_PATH)/out/lib -lpe
PETESTS = testFlowMap.cpp
else
LIBFLAGS =
PETESTS =
endif

bin_PROGRAMS = test_dismount

test_dismount_SOURCES = TestIA32AssemblerDisassembler.cpp TestAMD64Disassembler.cpp TestAMD64Assembler.cpp TestArm64Disassembler.cpp TestA64Emitter.cpp TestRiscvDisassembler.cpp TestRiscvVector.cpp TestArm64Simd.cpp TestArm64Sve.cpp TestArm64Sme.cpp TestArmAArch32Disassembler.cpp TestSemantics.cpp TestAMD64Semantics.cpp TestSemanticFloat.cpp TestArmArchitecture.cpp TestRiscvArchitecture.cpp TestSemanticFloatRiscv.cpp TestArm64Semantics.cpp TestArmAArch32Semantics.cpp TestArm64SemanticsSve.cpp TestArm64SemanticsSimd.cpp TestArm64SemanticsSme.cpp TestSemanticFloatArm.cpp TestRiscvSemantics.cpp TestRiscvModuleRelative.cpp TestRiscvSemanticsVector.cpp TestSemanticPrinter.cpp TestSemanticLowering.cpp TestSemanticLoweringSupport.cpp TestSemanticLegalizerArm64.cpp TestSemanticLegalizerIA32SubRegisters.cpp TestSemanticLegalizerIA32Flags.cpp TestSemanticLegalizerWiden.cpp TestSemanticLoweringFloat.cpp TestSemanticLoweringX87.cpp TestSemanticLoweringWide.cpp TestSemanticLoweringInteger.cpp TestSemanticLoweringArm64.cpp TestSemanticLoweringRiscv.cpp TestSemanticLoweringGolden.cpp TestA64EmitterCore.cpp TestA64EmitterMemory.cpp TestA64EmitterAtomic.cpp TestA64EmitterBits.cpp TestA64EmitterInteger.cpp TestA64EmitterFloat.cpp TestA64EmitterSimd.cpp TestA64Lowering.cpp TestA64LoweringCore.cpp TestA64LoweringMemory.cpp TestA64LoweringAtomic.cpp TestA64LoweringX87.cpp TestA64LoweringAlloc.cpp TestA64LoweringModule.cpp TestA64LoweringArm64.cpp TestA64LoweringRiscv.cpp LoweringDifferential.cpp TestA64LoweringAlu.cpp TestA64LoweringWide.cpp TestSemanticLegalizerTso.cpp TestA64LoweringInteger.cpp LoweringRowsArm64.cpp LoweringRowsRiscv.cpp TestA64LoweringFloat.cpp TestA64LoweringFloatRules.cpp LoweringCasesInteger.cpp LoweringCasesCarry.cpp LoweringCasesWide.cpp TestA64LoweringCarry.cpp TestA64LoweringSynthetic.cpp TestA64LoweringSyntheticWide.cpp TestA64LoweringConvert.cpp TestA64LoweringVector.cpp LoweringCasesFloat.cpp TestA64LoweringSyntheticFloat.cpp TestA64LoweringLitmus.cpp TestAMD64LoweringLitmus.cpp TestA64LoweringAtomicsRiscv.cpp TestA64LoweringFloatEnv.cpp TestA64LoweringX86.cpp TestA64LoweringPic.cpp TestIA32SemanticsModule.cpp TestRV64Emitter.cpp TestRV64EmitterFixups.cpp TestRV64EmitterFloatErrors.cpp TestRV64EmitterBits.cpp TestRV64Lowering.cpp TestRV64EmitterAtomic.cpp TestRV64EmitterConstants.cpp TestRV64LoweringDriver.cpp LoweringLiftBack.cpp LoweringBackendRv64.cpp TestRV64LoweringRiscv.cpp TestRV64LoweringArm64.cpp TestRV64LoweringHarness.cpp TestRV64LoweringCore.cpp TestRV64LoweringMemory.cpp TestRV64LoweringFloat.cpp TestRV64LoweringConvert.cpp TestRV64LoweringShift.cpp TestRV64LoweringModule.cpp TestRV64LoweringAlu.cpp TestRV64LoweringSynthetic.cpp TestRV64LoweringCarry.cpp TestRV64LoweringBits.cpp TestRV64LoweringFloatRules.cpp TestRV64LoweringInteger.cpp TestRV64LoweringWide.cpp TestRV64LoweringAtomic.cpp TestRV64LoweringSyntheticFloat.cpp TestRV64LoweringLanes.cpp TestRV64LoweringLitmus.cpp TestRV64LoweringVector.cpp TestRV64LoweringX86.cpp TestRV64LoweringGolden.cpp $(XSTL_PATH)/tests/tests.cpp $(PETESTS)

test_dismount_CFLAGS = $(CFLAGS_DISMOUNT_COMMON) $(DBGFLAGS) $(AM_CFLAGS)
test_dismount_CPPFLAGS = $(CFLAGS_DISMOUNT_COMMON) $(DBGFLAGS) $(AM_CFLAGS)

if UNICODE
test_dismount_CFLAGS+= -DXSTL_UNICODE -D_UNICODE
test_dismount_CPPFLAGS+= -DXSTL_UNICODE -D_UNICODE
endif

# With --as-needed (the default of gcc on Ubuntu) the linker keeps a library
# only if an object or a library before it uses it. So libdismount comes
# first, and every xStl library follows a library that uses it: libxstl is
# used by the xStl libraries only.
test_dismount_LDADD = -L$(top_srcdir) -ldismount \
                      -L$(XSTL_PATH)/out/lib -lxstl_parser \
                      -L$(XSTL_PATH)/out/lib -lxstl_data \
                      -L$(XSTL_PATH)/out/lib -lxstl_except \
                      -L$(XSTL_PATH)/out/lib -lxstl_stream \
                      -L$(XSTL_PATH)/out/lib -lxstl_os \
                      -L$(XSTL_PATH)/out/lib -lxstl_unix \
                      -L$(XSTL_PATH)/out/lib -lxstl \
                      -L$(XSTL_PATH)/out/lib -lxstl_enc \
                      -L$(XSTL_PATH)/out/lib -lxstl_utils \
                      -L$(XSTL_PATH)/out/lib -lxstl_random \
                      -L$(XSTL_PATH)/out/lib -lxstl_digest \
                      -L$(XSTL_PATH)/out/lib -lxstl_encryptions \
                      $(LIBFLAGS)
