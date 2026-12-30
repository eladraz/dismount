; cmpxchg16b with and without lock (64 bit code). The directed states put 16 bytes
; at rdi: low 0123456789abcdef, high fedcba9876543210 (the bytes are in memory order).
; rdi=100 is 16 byte aligned: equal (both halves), not equal, only the low half
; equal, and only the high half equal. rdi=108 is misaligned: #GP. The line
; without an annotation gets random states.
lock cmpxchg16b [rdi] ; @state: rdi=100 mem=100:efcdab89674523011032547698badcfe rax=0123456789abcdef rdx=fedcba9876543210 rbx=1111111111111111 rcx=2222222222222222 @state: rdi=100 mem=100:efcdab89674523011032547698badcfe rax=1 rdx=2 rbx=1111111111111111 rcx=2222222222222222 @state: rdi=100 mem=100:efcdab89674523011032547698badcfe rax=0123456789abcdef rdx=0 rbx=1 rcx=2 @state: rdi=100 mem=100:efcdab89674523011032547698badcfe rax=0 rdx=fedcba9876543210 rbx=1 rcx=2 @state: rdi=108 mem=108:efcdab89674523011032547698badcfe rax=0123456789abcdef rdx=fedcba9876543210 rbx=1 rcx=2
cmpxchg16b [rdi] ; @state: rdi=100 mem=100:efcdab89674523011032547698badcfe rax=0123456789abcdef rdx=fedcba9876543210 rbx=1111111111111111 rcx=2222222222222222 @state: rdi=100 mem=100:efcdab89674523011032547698badcfe rax=1 rdx=2 rbx=1111111111111111 rcx=2222222222222222 @state: rdi=108 mem=108:efcdab89674523011032547698badcfe rax=0123456789abcdef rdx=fedcba9876543210 rbx=1 rcx=2
cmpxchg16b [rdi]
lock cmpxchg16b [rdi]
