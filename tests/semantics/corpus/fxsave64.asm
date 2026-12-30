; The fxsave / fxrstor 512 byte image (Intel SDM vol. 2, FXSAVE): the x87 environment, the
; abridged tag, ST(0..7) and MM(0..7) in 16 byte slots, MXCSR, MXCSR_MASK and XMM0..15.
; Each row is one instruction; the memory window is random in every case, so fxrstor reads
; random images (a reserved MXCSR bit is a #GP) and fxsave writes the whole area back.
; The alignment of the area (16 bytes) is a #GP check: the misaligned rows test it.
bits 64

fxsave [0x2000]
fxsave64 [0x2000]
fxsave [0x2010] ; @state: mxcsr=1f80 xmm0=0123456789abcdef0123456789abcdef xmm15=ffeeddccbbaa99887766554433221100
fxsave [0x2010] ; @state: mxcsr=1fbf xmm8=8000000000000000ffffffffffffffff
fxsave [0x2008]
fxsave [rdi] ; @state: rdi=2000
fxsave [rsi+0x20] ; @state: rsi=1fe0
fxrstor [0x2000]
fxrstor64 [0x2000]
fxrstor [0x2010] ; @state: mxcsr=1f80 xmm0=0123456789abcdef0123456789abcdef
fxrstor [0x2010] ; @state: mxcsr=10000 xmm1=7fffffffffffffff8000000000000000
fxrstor [0x2010] ; @state: mxcsr=1fbf xmm1=7fffffffffffffff8000000000000000
fxrstor [0x2008]
fxrstor [rdi] ; @state: rdi=2000
fxrstor [rsi+0x20] ; @state: rsi=1fe0
