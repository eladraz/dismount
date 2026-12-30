; The fs and gs base instructions (64 bit code): the register and the base are
; moved in both directions, the 32 bit form writes the low half of the register
; and zeroes the rest.
rdfsbase rax ; @state: fs_base=0123456789abcdef @state: fs_base=0 rax=ffffffffffffffff
rdfsbase ecx ; @state: fs_base=fedcba9876543210 rcx=ffffffffffffffff
rdgsbase rdx ; @state: gs_base=0123456789abcdef
rdgsbase r9 ; @state: gs_base=fedcba9876543210 r9=1
wrfsbase rdx ; @state: rdx=0123456789abcdef
wrfsbase ecx ; @state: rcx=fedcba9876543210
wrgsbase r15 ; @state: r15=0123456789abcdef
wrgsbase rbx ; @state: rbx=00000000ffffffff
rdfsbase rsi
wrgsbase rdi
