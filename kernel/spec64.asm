; SPDX-License-Identifier: GPL-3.0-or-later
; kernel/spec64.asm - speculative execution (kernel/spec.h): the thunks the
; kernel's indirect jumps and calls go through, and what C cannot say.
;
; The compiler (-mindirect-branch=thunk-extern) turns "jmp *%rax" into
; "jmp __x86_indirect_thunk_rax", and a call likewise. The thunk puts the
; address on the stack and returns to it: the processor guesses a return's
; target from its own record of the calls - the pause loop here - and not
; from what other code's jumps taught it. A processor that keeps the kernel's
; jumps apart by itself does not need that: spec_boot writes a plain jump over
; each thunk, before there is another core.

bits 64

section .text

%macro THUNK 1
align 32
global __x86_indirect_thunk_%1
__x86_indirect_thunk_%1:
    call %%go
%%wait:
    pause
    lfence
    jmp %%wait
%%go:
    mov [rsp], %1
    ret
%endmacro

align 32
global spec_thunks
global spec_thunks_end
spec_thunks:
    THUNK rax
    THUNK rcx
    THUNK rdx
    THUNK rbx
    align 32                        ; (number 4, rsp: no jump goes through it)
    ud2
    THUNK rbp
    THUNK rsi
    THUNK rdi
    THUNK r8
    THUNK r9
    THUNK r10
    THUNK r11
    THUNK r12
    THUNK r13
    THUNK r14
    THUNK r15
align 32
spec_thunks_end:

; void spec_fill_returns(void): the processor's record of calls filled with 32
; that lead nowhere: a return after it does not go, even for a moment, where
; another program's calls came from
%macro CALL_OVER 0
    call %%over
    pause
    lfence
    int3
%%over:
%endmacro

global spec_fill_returns
spec_fill_returns:
%rep 32
    CALL_OVER
%endrep
    add rsp, 32 * 8
    ret

; int spec_rdmsr(uint32_t msr, uint64_t* v); int spec_wrmsr(uint32_t msr, uint64_t v)
; 0, or -1 if the processor has no such register: the #GP goes on at .none
; (spec_msr_fault)
global spec_rdmsr
global spec_wrmsr
global spec_rd_at
global spec_wr_at
global spec_msr_none
spec_rdmsr:
    mov ecx, edi
spec_rd_at:
    rdmsr
    shl rdx, 32
    mov eax, eax
    or rax, rdx
    mov [rsi], rax
    xor eax, eax
    ret
spec_wrmsr:
    mov ecx, edi
    mov eax, esi
    mov rdx, rsi
    shr rdx, 32
spec_wr_at:
    wrmsr
    xor eax, eax
    ret
spec_msr_none:
    mov eax, -1
    ret
