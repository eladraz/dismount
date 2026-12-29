/*
 * RV64EmitterVectors.inc
 *
 * Defines g_rv64Vectors, the NULL terminated table of every RV64Emitter vector.
 * Include RV64EmitterVectors.h first.
 */
static const RV64Vector g_rv64Vectors[] = {
#include "RV64EmitterVectorsCore.inc"
#include "RV64EmitterVectorsInteger.inc"
#include "RV64EmitterVectorsBits.inc"
#include "RV64EmitterVectorsAtomic.inc"
#include "RV64EmitterVectorsFloat.inc"
    { NULL, NULL, NULL, NULL }
};
