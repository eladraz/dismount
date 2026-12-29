/*
 * RV64EmitterVectors.h
 *
 * The vector tables of the typed RV64 emitter. A vector is one call of an
 * RV64Emitter method (a captureless function that gets the emitter) and the
 * text, in LLVM syntax, of the instruction(s) it must produce: the text is
 * assembled by the in-tree text assembler (RiscvAssemblerStream) and the words
 * must be identical, and the emitted words are decoded by the stream
 * disassembler, which must print the same text again. The tables live in the
 * group files RV64EmitterVectors<Group>.inc, one per source file of the
 * emitter, and are shared by TestRV64Emitter.cpp, dismount_cli (rv64emit) and
 * tests/riscv/tools/rv64_golden.py (which feeds the text to llvm-mc).
 *
 * The emitter given to a vector has every feature, so the vectors of the
 * extensions the test machine lacks (Zbs, Zicond, Zacas, Zabha) are checked
 * here and by llvm-mc only.
 *
 * Author: Elad Raz <e@eladraz.com>
 */
#ifndef __TBA_DISMOUNT_TESTS_RISCV_RV64EMITTERVECTORS_H
#define __TBA_DISMOUNT_TESTS_RISCV_RV64EMITTERVECTORS_H

#include "xStl/types.h"
#include "dismount/assembler/proc/riscv/RV64Emitter.h"

struct RV64Vector {
    // The name of the RV64Emitter method the vector covers (RV64Emitter::<name>)
    const char* m_method;
    // The instruction(s) in LLVM syntax, one per line separated by '\n'. It
    // is the input of the text assembler and of llvm-mc. Branch and jump
    // targets are relative numbers (the emitter's labels are bound inside the row)
    const char* m_text;
    // What the stream disassembler prints for the emitted words, lines
    // separated by '\n'; NULL when it is the same as m_text (an alias such as
    // 'mv a0, a1' is printed by the decoder in its own form)
    const char* m_decoded;
    // Emits the instruction(s); labels it binds are resolved by finish()
    void (*m_emit)(rv64::RV64Emitter& emitter);
};

// A vector whose decoded text is its text
#define RV64V(method, text, ...) \
    { method, text, NULL, [](rv64::RV64Emitter& e) { __VA_ARGS__; } }
// A vector whose decoded text differs
#define RV64VD(method, text, decoded, ...) \
    { method, text, decoded, [](rv64::RV64Emitter& e) { __VA_ARGS__; } }

#endif // __TBA_DISMOUNT_TESTS_RISCV_RV64EMITTERVECTORS_H
