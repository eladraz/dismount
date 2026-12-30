; Directed cases of div and idiv with 64 bit operands (the 128 bit dividend rdx:rax) for the semantics tests
; (dismount IR vs. the interpreter). Same format as baseline64.asm: the states (registers) are drawn by the
; harness; "; @state: reg=.. reg=.." adds a state with those registers. A line without a state gets random states.
; @file-feature: i386
bits 64

; --- div r/m64, unsigned: small dividends, the quotient at the top of 64 bits, the remainder
div rcx  ; @state: rdx=0 rax=64 rcx=7 @state: rdx=0 rax=ffffffffffffffff rcx=3 @state: rdx=0 rax=1 rcx=ffffffffffffffff @state: rdx=0 rax=0 rcx=1
div rcx  ; @state: rdx=2 rax=ffffffffffffffff rcx=3 @state: rdx=1 rax=0 rcx=8000000000000000 @state: rdx=7fffffffffffffff rax=ffffffffffffffff rcx=ffffffffffffffff
div rbx  ; @state: rdx=0 rax=123456789abcdef rbx=fedcba987654321 @state: rdx=1 rax=0 rbx=3 @state: rdx=0 rax=ffffffffffffffff rbx=ffffffffffffffff
div r9   ; @state: rdx=0 rax=ffffffffffffffff r9=10 @state: rdx=12345 rax=6789 r9=fedcb

; --- div r/m64, unsigned: the quotient at the overflow boundary (#DE when it doesn't fit 64 bits)
div rcx  ; @state: rdx=fffffffffffffffe rax=ffffffffffffffff rcx=ffffffffffffffff @state: rdx=ffffffffffffffff rax=0 rcx=ffffffffffffffff @state: rdx=3 rax=0 rcx=3 @state: rdx=5 rax=0 rcx=5
div rcx  ; @state: rdx=fffffffffffffffe rax=ffffffffffffffff rcx=fffffffffffffffe @state: rdx=2 rax=ffffffffffffffff rcx=3 @state: rdx=4 rax=0 rcx=5

; --- div r/m64, unsigned: a zero divisor (#DE)
div rcx  ; @state: rdx=0 rax=5 rcx=0 @state: rdx=1 rax=0 rcx=0
div rsi  ; @state: rdx=0 rax=5 rsi=0

; --- div r/m64, unsigned: the memory form (random divisors and dividends)
div qword [rsi]
div qword [rsi]

; --- idiv r/m64, signed: small positive operands
idiv rcx  ; @state: rdx=0 rax=64 rcx=7 @state: rdx=0 rax=7fffffffffffffff rcx=2 @state: rdx=0 rax=1 rcx=1
idiv rbx  ; @state: rdx=0 rax=7 rbx=fffffffffffffffe @state: rdx=0 rax=8000000000000000 rbx=ffffffffffffffff

; --- idiv r/m64, signed: negative dividends and divisors (the remainder has the dividend's sign)
idiv rcx  ; @state: rdx=ffffffffffffffff rax=fffffffffffffff9 rcx=2 @state: rdx=ffffffffffffffff rax=fffffffffffffff9 rcx=fffffffffffffffe @state: rdx=0 rax=7 rcx=fffffffffffffffe
idiv r10  ; @state: rdx=ffffffffffffffff rax=ffffffffffffff00 r10=ff @state: rdx=ffffffffffffffff rax=ffffffffffffff00 r10=fffffffffffffff1

; --- idiv r/m64, signed: INT64_MIN / -1 (#DE) and the quotient at the signed boundary
idiv rcx  ; @state: rdx=ffffffffffffffff rax=8000000000000000 rcx=ffffffffffffffff @state: rdx=0 rax=8000000000000000 rcx=ffffffffffffffff @state: rdx=0 rax=7fffffffffffffff rcx=ffffffffffffffff
idiv rcx  ; @state: rdx=ffffffffffffffff rax=8000000000000000 rcx=1 @state: rdx=ffffffffffffffff rax=8000000000000000 rcx=2 @state: rdx=ffffffffffffffff rax=8000000000000000 rcx=ffffffffffffffff
idiv rcx  ; @state: rdx=8000000000000000 rax=0 rcx=ffffffffffffffff @state: rdx=8000000000000000 rax=0 rcx=2 @state: rdx=7fffffffffffffff rax=ffffffffffffffff rcx=ffffffffffffffff

; --- idiv r/m64, signed: a zero divisor (#DE)
idiv rcx  ; @state: rdx=0 rax=5 rcx=0 @state: rdx=ffffffffffffffff rax=fffffffffffffffb rcx=0

; --- idiv r/m64, signed: the memory form (random operands)
idiv qword [rsi]
idiv qword [rsi]

; --- random states (no annotations): dividends and divisors drawn by the harness
div rcx
div r11
idiv rcx
idiv r12
