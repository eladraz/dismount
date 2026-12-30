/*
 * A64EmitterVectors.h
 *
 * The vector tables of the typed AArch64 emitter. A vector is one call of an
 * A64Emitter method (a captureless function that gets the emitter) and the
 * text, in LLVM syntax, of the instruction(s) it must produce: the text is
 * assembled by the in-tree text assembler (ArmAssemblerStream) and the words
 * must be identical, and the emitted words are decoded by the stream
 * disassembler, which must print the same text again. The tables live in the
 * group files A64EmitterVectors<Group>.inc, one per source file of the emitter,
 * and are shared by TestA64Emitter.cpp, dismount_cli (a64emit) and
 * tests/arm/tools/a64_golden.py (which feeds the text to llvm-mc).
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_ARM_A64EMITTERVECTORS_H
#define __TBA_DISMOUNT_TESTS_ARM_A64EMITTERVECTORS_H

#include "xStl/types.h"
#include "dismount/assembler/proc/arm/A64Emitter.h"

struct A64Vector {
    // The name of the A64Emitter method the vector covers (A64Emitter::<name>)
    const char* m_method;
    // The instruction(s) in LLVM syntax, one per line separated by '\n'. It
    // is the input of the text assembler and of llvm-mc
    const char* m_text;
    // What the stream disassembler prints for the emitted words, lines
    // separated by '\n'; NULL when it is the same as m_text (an alias such as
    // 'mov x0, x1' is printed by the decoder in its own form)
    const char* m_decoded;
    // Emits the instruction(s); labels it binds are resolved by finish()
    void (*m_emit)(a64::A64Emitter& emitter);
};

// A vector whose decoded text is its text
#define A64V(method, text, ...) \
    { method, text, NULL, [](a64::A64Emitter& e) { __VA_ARGS__; } }
// A vector whose decoded text differs
#define A64VD(method, text, decoded, ...) \
    { method, text, decoded, [](a64::A64Emitter& e) { __VA_ARGS__; } }

#endif // __TBA_DISMOUNT_TESTS_ARM_A64EMITTERVECTORS_H
