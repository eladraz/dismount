/*
 * LoweringCasesCarry.h
 *
 * The backend-free cases of the add-with-carry rows: the A64 words of adc, adcs,
 * sbc and sbcs in 32 and 64 bits (ngc and ngcs are sbc and sbcs with the zero
 * register as the first source), and the edge pairs of their two sources with
 * the carry. Shared by the AMD64 test (TestSemanticLoweringInteger.cpp) and the
 * A64 test (TestA64LoweringCarry.cpp), so both run the same words and the same
 * cases. A case is an index: 2 * EDGE_COUNT * EDGE_COUNT edge cases, then the
 * random cases (drawn by the test).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_LOWERINGCASESCARRY_H
#define __TBA_DISMOUNT_TESTS_LOWERINGCASESCARRY_H

#include "xStl/types.h"

namespace carrycases {

// The A64 word of a row and its text (a literal, for the messages)
struct CarryRow {
    uint32 m_word;
    const char* m_name;
};

// The rows: the twelve words of the carry forms, with the count of the table
const CarryRow* getRows(uint& count);

// The edge values of the sources (the carry is 0 or 1 in each edge case)
const uint EDGE_COUNT = 10;
extern const uint64 EDGES[EDGE_COUNT];

// The edge cases of a row: every pair of edge values, with the carry 0 and 1
const uint EDGE_CASES = 2 * EDGE_COUNT * EDGE_COUNT;

// The random cases of a row, after the edge cases
const uint RANDOM_CASES = 16;

// The cases of a row (the edge cases and the random cases)
const uint CASES_PER_ROW = EDGE_CASES + RANDOM_CASES;

// The first source, the second source and the carry of an edge case (index <
// EDGE_CASES). The first source is the outer loop, the second the inner one, and
// the carry is the innermost (0, then 1)
void edgeCase(uint index, uint64& x1, uint64& x2, uint& carry);

} // namespace carrycases

#endif // __TBA_DISMOUNT_TESTS_LOWERINGCASESCARRY_H
