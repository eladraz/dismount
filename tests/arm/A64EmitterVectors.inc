/*
 * A64EmitterVectors.inc
 *
 * Defines g_a64Vectors, the NULL terminated table of every A64Emitter vector.
 * Include A64EmitterVectors.h first.
 */
static const A64Vector g_a64Vectors[] = {
#include "A64EmitterVectorsCore.inc"
#include "A64EmitterVectorsInteger.inc"
#include "A64EmitterVectorsBits.inc"
#include "A64EmitterVectorsMemory.inc"
#include "A64EmitterVectorsAtomic.inc"
#include "A64EmitterVectorsFloat.inc"
#include "A64EmitterVectorsSimd.inc"
    { NULL, NULL, NULL, NULL }
};
