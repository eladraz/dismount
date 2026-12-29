/*
 * RV64Emitter.cpp
 *
 * Implementation file. The buffer, the feature set and the immediate
 * predicate of the typed RV64 emitter (see RV64Emitter.h). The instruction
 * methods are added by the groups of RV64Emitter*.cpp.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/array.h"
#include "xStl/data/list.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"

namespace rv64 {

RV64Emitter::RV64Emitter(const RiscvFeatureSet& features) :
    m_features(features),
    m_reserved(0),
    m_reservedFp(0),
    m_finished(false)
{
    // The base of the emitter: RV64IMAFD with Zicsr and Zifencei. Always emitted, so always in the set
    m_features.add(RiscvFeatures::FEAT_I);
    m_features.add(RiscvFeatures::FEAT_M);
    m_features.add(RiscvFeatures::FEAT_ZMMUL);
    m_features.add(RiscvFeatures::FEAT_ZALRSC);
    m_features.add(RiscvFeatures::FEAT_ZAAMO);
    m_features.add(RiscvFeatures::FEAT_F);
    m_features.add(RiscvFeatures::FEAT_D);
    m_features.add(RiscvFeatures::FEAT_ZICSR);
    m_features.add(RiscvFeatures::FEAT_ZIFENCEI);
}

uint RV64Emitter::getOffset() const
{
    return (uint)m_code.getSize();
}

const cBuffer& RV64Emitter::getCode() const
{
    return m_code;
}

void RV64Emitter::emit(uint32 word)
{
    if (m_finished)
        XSTL_THROW(cException, XSTL_STRING("emit: called after finish()"));
    for (uint i = 0; i < 4; i++)
        m_code.append((uint8)(word >> (8 * i)));
}

bool RV64Emitter::hasFeature(RiscvFeatures::Feature feature) const
{
    return m_features.has(feature);
}

void RV64Emitter::setReservedRegisters(uint32 mask)
{
    m_reserved = mask;
}

void RV64Emitter::setReservedFpRegisters(uint32 mask)
{
    m_reservedFp = mask;
}

void RV64Emitter::checkFReg(FReg reg) const
{
    if (reg > F31)
        XSTL_THROW(cException, XSTL_STRING("register: the floating point register number is above 31"));
    if (m_reservedFp & (1u << (uint)reg))
        XSTL_THROW(cException, XSTL_STRING("register: a reserved floating point register is used"));
}

bool RV64Emitter::fitsImm12(int64 value)
{
    return value >= -2048 && value <= 2047;
}

} // namespace rv64
