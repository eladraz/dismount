/*
 * LoweringCasesCarry.cpp
 *
 * The words and the edge cases of the add-with-carry rows (see
 * LoweringCasesCarry.h).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#include "LoweringCasesCarry.h"

namespace carrycases {

// The A64 words of adc, adcs, sbc and sbcs (x0, x1, x2 and w0, w1, w2 forms),
// and of ngc and ngcs (the sbc forms with the zero register as the first source)
static const CarryRow ROWS[] = {
    { 0x9a020020, "adc x0, x1, x2" },
    { 0x1a020020, "adc w0, w1, w2" },
    { 0xba020020, "adcs x0, x1, x2" },
    { 0x3a020020, "adcs w0, w1, w2" },
    { 0xda020020, "sbc x0, x1, x2" },
    { 0x5a020020, "sbc w0, w1, w2" },
    { 0xfa020020, "sbcs x0, x1, x2" },
    { 0x7a020020, "sbcs w0, w1, w2" },
    { 0xda0203e0, "ngc x0, x2" },
    { 0x5a0203e0, "ngc w0, w2" },
    { 0xfa0203e0, "ngcs x0, x2" },
    { 0x7a0203e0, "ngcs w0, w2" }
};

const uint64 EDGES[EDGE_COUNT] = {
    0, 1, 2, ~(uint64)0, 0x8000000000000000ULL, 0x7FFFFFFFFFFFFFFFULL,
    0x80000000ULL, 0x7FFFFFFFULL, 0xFFFFFFFFULL, 0x100000000ULL
};

const CarryRow* getRows(uint& count)
{
    count = sizeof(ROWS) / sizeof(ROWS[0]);
    return ROWS;
}

void edgeCase(uint index, uint64& x1, uint64& x2, uint& carry)
{
    x1 = EDGES[index / (2 * EDGE_COUNT)];
    x2 = EDGES[(index / 2) % EDGE_COUNT];
    carry = index % 2;
}

} // namespace carrycases
