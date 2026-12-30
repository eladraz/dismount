#include "dismount/dismount.h"
/*
 * opcodeTableVex.cpp
 *
 * The VEX encoded opcodes of 64 bit mode and the ymm register names. The
 * entries are selected by the opcode map (VEX.mmmmm), the opcode byte, the
 * implied mandatory prefix (VEX.pp, the same values as the legacy mandatory
 * prefix: 0, 0x66, 0xF3, 0xF2) and the modrm filter. The second source is
 * the VEX.vvvv register (OPND_VEX_SIMD_VVVV, OPND_SIMD_VVVV).
 *
 * The packed operands are xmm, or ymm with VEX.L (OPND_VEX_SIMD_*); the
 * scalar operands are always xmm (VEX.LIG). See IA32StreamDisassemblerVex.cpp.
 *
 * The encodings are from the Intel SDM, Vol. 2, chapter 5 (VEX) and the
 * opcode map of the instructions (Appendix B).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "dismount/proc/ia32/opcodeTable.h"
#include "dismount/Opcode.h"

namespace ia32dis {

RegisterDescription gAmd64YMMRegisters[AMD64_NUMBER_OF_REGISTERS] = {
    {"ymm0"},  {"ymm1"},  {"ymm2"},  {"ymm3"},
    {"ymm4"},  {"ymm5"},  {"ymm6"},  {"ymm7"},
    {"ymm8"},  {"ymm9"},  {"ymm10"}, {"ymm11"},
    {"ymm12"}, {"ymm13"}, {"ymm14"}, {"ymm15"}
};

// VEX map 0F (VEX.mmmmm = 1)
const OpcodeEntry gAmd64VexTwoBytesOpcodeTable[] = {
    // Name         PREFIX  MASK   FIRST-OPERAND            SECONDS-OPERAND          THIRD-OPERAND        MODRM-FILTER                      UNSIGNED  ALTERING                 MANDATORY
    // The arithmetic of the three operands: vop xmm1, xmm2 (vvvv), xmm3/m
    {"vaddps",     0x58,   0xFF,  OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_NONE},
    {"vaddpd",     0x58,   0xFF,  OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_66},
    {"vaddss",     0x58,   0xFF,  OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_F3},
    {"vaddsd",     0x58,   0xFF,  OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_F2},
    {"vmulps",     0x59,   0xFF,  OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_NONE},
    {"vmulpd",     0x59,   0xFF,  OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_66},
    {"vmulss",     0x59,   0xFF,  OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_F3},
    {"vmulsd",     0x59,   0xFF,  OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_F2},
    {"vsubps",     0x5C,   0xFF,  OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_NONE},
    {"vsubpd",     0x5C,   0xFF,  OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_66},
    {"vsubss",     0x5C,   0xFF,  OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_F3},
    {"vsubsd",     0x5C,   0xFF,  OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_F2},
    {"vdivps",     0x5E,   0xFF,  OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_NONE},
    {"vdivpd",     0x5E,   0xFF,  OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_66},
    {"vdivss",     0x5E,   0xFF,  OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_F3},
    {"vdivsd",     0x5E,   0xFF,  OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER,                 true,     Opcode::FLOW_NO_ALTER,   MANDATORY_F2},

    // End marker
    {OPCODEEOT, 0,0, OPND_NO_OPERAND,OPND_NO_OPERAND,OPND_NO_OPERAND, 0, false, Opcode::FLOW_NO_ALTER}
};

// VEX map 0F 38 (VEX.mmmmm = 2): the fused multiply-add family
const OpcodeEntry gAmd64VexThreeBytes38OpcodeTable[] = {
    // Fused multiply-add, VEX.66.0F38 (FMA3). The order 132, 213 and 231 is
    // the operand order: 132: dest = dest * src3 + src2; 213: dest = src2 *
    // dest + src3; 231: dest = src2 * src3 + dest. The packed forms are W0
    // (ps) and W1 (pd), the scalar forms W0 (ss) and W1 (sd)
    {"vfmadd132ps", 0x98, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmadd132pd", 0x98, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfmadd132ss", 0x99, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmadd132sd", 0x99, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfmadd213ps", 0xA8, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmadd213pd", 0xA8, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfmadd213ss", 0xA9, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmadd213sd", 0xA9, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfmadd231ps", 0xB8, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmadd231pd", 0xB8, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfmadd231ss", 0xB9, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmadd231sd", 0xB9, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},

    {"vfmsub132ps", 0x9A, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmsub132pd", 0x9A, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfmsub132ss", 0x9B, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmsub132sd", 0x9B, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfmsub213ps", 0xAA, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmsub213pd", 0xAA, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfmsub213ss", 0xAB, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmsub213sd", 0xAB, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfmsub231ps", 0xBA, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmsub231pd", 0xBA, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfmsub231ss", 0xBB, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfmsub231sd", 0xBB, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},

    {"vfnmadd132ps", 0x9C, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmadd132pd", 0x9C, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfnmadd132ss", 0x9D, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmadd132sd", 0x9D, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfnmadd213ps", 0xAC, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmadd213pd", 0xAC, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfnmadd213ss", 0xAD, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmadd213sd", 0xAD, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfnmadd231ps", 0xBC, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmadd231pd", 0xBC, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfnmadd231ss", 0xBD, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmadd231sd", 0xBD, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},

    {"vfnmsub132ps", 0x9E, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmsub132pd", 0x9E, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfnmsub132ss", 0x9F, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmsub132sd", 0x9F, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfnmsub213ps", 0xAE, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmsub213pd", 0xAE, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfnmsub213ss", 0xAF, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmsub213sd", 0xAF, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfnmsub231ps", 0xBE, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmsub231pd", 0xBE, 0xFF, OPND_VEX_SIMD_MODRM,     OPND_VEX_SIMD_VVVV,      OPND_VEX_SIMD_RM,    MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},
    {"vfnmsub231ss", 0xBF, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_DWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_0},
    {"vfnmsub231sd", 0xBF, 0xFF, OPND_SIMD_MODRM,         OPND_SIMD_VVVV,          OPND_SIMD_RM_QWORD,  MODRM_ALL_FILTER, true, Opcode::FLOW_NO_ALTER, MANDATORY_66, MODE64_LEGACY, VEX_W_1},

    // End marker
    {OPCODEEOT, 0,0, OPND_NO_OPERAND,OPND_NO_OPERAND,OPND_NO_OPERAND, 0, false, Opcode::FLOW_NO_ALTER}
};

} // namespace ia32dis
