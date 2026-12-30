#include "dismount/dismount.h"
/*
 * IA32StreamDisassemblerVex.cpp
 *
 * The VEX prefix of the 64 bit mode, see the Intel SDM, Vol. 2, 2.3.5 (the
 * two bytes C5 and the three bytes C4 prefixes):
 *
 *   C5: [~R vvvv L pp]                  map 0F, W = 0, X and B not extended
 *   C4: [~R ~X ~B mmmmm] [W vvvv L pp]
 *
 * The R, X and B bits and vvvv are inverted (~); W, L and pp are not. The
 * opcode byte follows the prefix and is read by the caller. In 32 bit mode
 * C4 and C5 are LES and LDS, and they are not decoded here.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "xStl/types.h"
#include "xStl/except/trace.h"
#include "xStl/except/assert.h"
#include "xStl/stream/basicIO.h"
#include "dismount/proc/ia32/IA32Opcode.h"
#include "dismount/proc/ia32/IA32StreamDisassembler.h"
#include "dismount/proc/ia32/opcodeTable.h"

namespace {

// The VEX.pp field (bits 1..0) as the legacy mandatory prefix
uint8 vexMandatoryPrefix(uint8 pp)
{
    switch (pp & 3)
    {
    case 1:
        return ia32dis::MANDATORY_66;
    case 2:
        return ia32dis::MANDATORY_F3;
    case 3:
        return ia32dis::MANDATORY_F2;
    default:
        return ia32dis::MANDATORY_NONE;
    }
}

// The opcode table of a VEX.mmmmm map, NULL for the maps which are not
// decoded (0F 3A, and the reserved maps)
const ia32dis::OpcodeEntry* vexOpcodeTable(uint8 map)
{
    switch (map)
    {
    case 1:
        return ia32dis::gAmd64VexTwoBytesOpcodeTable;
    case 2:
        return ia32dis::gAmd64VexThreeBytes38OpcodeTable;
    default:
        return NULL;
    }
}

} // namespace

const ia32dis::OpcodeEntry* IA32StreamDisassembler::readVexPrefix(
                                    uint8 lead,
                                    IA32OpcodeDatastruct::VEX& vex,
                                    IA32OpcodeDatastruct::REX& rex)
{
    CHECK((lead == 0xC4) || (lead == 0xC5));
    uint8 first;
    uint8 last;
    // The inverted R, X and B of the prefix (C5 has R only)
    uint8 invertedR;
    uint8 invertedX = 1;
    uint8 invertedB = 1;
    uint8 wide = 0;
    testEOS();
    m_stream->streamReadUint8(first);
    appendByte(first);
    if (lead == 0xC5)
    {
        vex.m_length = 2;
        invertedR = (first >> 7) & 1;
        vex.m_map = 1;
        last = first;
    } else
    {
        vex.m_length = 3;
        invertedR = (first >> 7) & 1;
        invertedX = (first >> 6) & 1;
        invertedB = (first >> 5) & 1;
        vex.m_map = first & 0x1F;
        testEOS();
        m_stream->streamReadUint8(last);
        appendByte(last);
        wide = (last >> 7) & 1;
    }

    // The fields of the last byte: vvvv (inverted), L and pp
    vex.m_isVex = true;
    vex.m_vvvv = (uint8)(((last >> 3) & 0xF) ^ 0xF);
    vex.m_isLong = ((last >> 2) & 1) != 0;
    vex.m_pp = vexMandatoryPrefix(last);
    vex.m_isWide = (wide != 0);

    // The REX bits of the same meaning (the operand decoding reads them)
    rex.m_packed = 0;
    rex.m_bits.m_prefix = 4;
    rex.m_bits.r = (invertedR ^ 1) & 1;
    rex.m_bits.x = (invertedX ^ 1) & 1;
    rex.m_bits.b = (invertedB ^ 1) & 1;
    rex.m_bits.w = wide;

    // Only the maps 0F and 0F 38 are decoded
    const ia32dis::OpcodeEntry* table = vexOpcodeTable(vex.m_map);
    if (table == NULL)
        CHECK_FAIL();
    return table;
}
