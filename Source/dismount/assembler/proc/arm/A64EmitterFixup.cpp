/*
 * A64EmitterFixup.cpp
 *
 * The fields of the fixups of the typed A64 emitter: A64Emitter::patch().
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "dismount/dismount.h"
#include "xStl/types.h"
#include "xStl/data/array.h"
#include "xStl/data/char.h"
#include "xStl/data/sarray.h"
#include "xStl/data/list.h"
#include "xStl/data/string.h"
#include "xStl/exceptions.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"

namespace a64 {

namespace {

// The bits a fixup fills in its word (they are zero in the emitted word)
uint32 fixupMask(FixupKind kind)
{
    switch (kind)
    {
    case FIXUP_BRANCH26:    return 0x03FFFFFF;
    case FIXUP_BRANCH19:    return 0x00FFFFE0;               // imm19 at bit 5
    case FIXUP_BRANCH14:    return 0x0007FFE0;               // imm14 at bit 5
    case FIXUP_ADR21:
    case FIXUP_ADRP21:      return (0x3u << 29) | (0x7FFFFu << 5);   // immlo at 29, immhi at 5
    case FIXUP_ADD_LO12:
    case FIXUP_LDST64_LO12: return 0xFFFu << 10;             // imm12 at bit 10
    }
    return 0;
}

// Throw when a signed distance is not in [-limit, limit), or (aligned) is not a multiple of 4
void checkDistance(int64 distance, int64 limit, bool aligned, const character* message)
{
    if (aligned && (distance & 3) != 0)
        XSTL_THROW(cException, XSTL_STRING("patch: branch target is not 4 byte aligned"));
    if (distance < -limit || distance >= limit)
        XSTL_THROW(cException, message);
}

// The field of a fixup for the word at place, with its target. Branches and ADR use target - place,
// ADRP the page distance, the LO12 kinds the low bits of the target
uint32 fixupField(FixupKind kind, uint64 place, uint64 target)
{
    const int64 distance = (int64)target - (int64)place;
    const int64 pages = (int64)(target >> 12) - (int64)(place >> 12);
    const uint64 bytes = (uint64)distance;
    const uint64 pageBits = (uint64)pages;
    switch (kind)
    {
    case FIXUP_BRANCH26:
        checkDistance(distance, (int64)1 << 27, true, XSTL_STRING("patch: B or BL target is out of the +-128 MiB range"));
        return (uint32)(((uint64)(distance / 4)) & 0x3FFFFFF);
    case FIXUP_BRANCH19:
        checkDistance(distance, (int64)1 << 20, true, XSTL_STRING("patch: branch target is out of the +-1 MiB range"));
        return (uint32)((((uint64)(distance / 4)) & 0x7FFFF) << 5);
    case FIXUP_BRANCH14:
        checkDistance(distance, (int64)1 << 15, true, XSTL_STRING("patch: TBZ or TBNZ target is out of the +-32 KiB range"));
        return (uint32)((((uint64)(distance / 4)) & 0x3FFF) << 5);
    case FIXUP_ADR21:
        checkDistance(distance, (int64)1 << 20, false, XSTL_STRING("patch: ADR target is out of the +-1 MiB range"));
        return (uint32)(((bytes & 3) << 29) | (((bytes >> 2) & 0x7FFFF) << 5));
    case FIXUP_ADRP21:
        checkDistance(pages, (int64)1 << 20, false, XSTL_STRING("patch: ADRP target is out of the +-4 GiB range"));
        return (uint32)(((pageBits & 3) << 29) | (((pageBits >> 2) & 0x7FFFF) << 5));
    case FIXUP_ADD_LO12:
        return (uint32)((target & 0xFFF) << 10);
    case FIXUP_LDST64_LO12:
        if ((target & 7) != 0)
            XSTL_THROW(cException, XSTL_STRING("patch: LDR or STR (64 bit) target is not 8 byte aligned"));
        return (uint32)(((target & 0xFFF) >> 3) << 10);
    }
    XSTL_THROW(cException, XSTL_STRING("patch: unknown fixup kind"));
}

} // anonymous namespace

void A64Emitter::patch(cBuffer& code, uint offset, FixupKind kind, uint64 placeAddress, uint64 targetAddress)
{
    if (offset > code.getSize() || code.getSize() - offset < 4)
        fail(XSTL_STRING("patch: the offset is outside the code"));
    if ((offset & 3) != 0)
        fail(XSTL_STRING("patch: the offset is not a word"));
    uint8* p = code.getBuffer() + offset;
    const uint32 word = (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
    const uint32 field = fixupField(kind, placeAddress, targetAddress);
    if ((word & fixupMask(kind)) != 0)
        fail(XSTL_STRING("patch: the field of the word is not zero"));
    for (uint i = 0; i < 4; i++)
        p[i] = (uint8)((word | field) >> (8 * i));
}

} // namespace a64
