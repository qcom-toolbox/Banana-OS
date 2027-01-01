; SPDX-License-Identifier: GPL-3.0-or-later
; kernel/kpti64.asm - in and out of the kernel where a program's page tables
; do not have it (kernel/kpti.h), and the last steps before any program runs
; on (kernel/ret64.inc).
;
; .entry.text is mapped in both views. It touches nothing but the core's
; percpu_t and kpti_core_t until the kernel's view is loaded.

bits 64

%define KSTACK 0
%define USTACK 8
%define KCR3   16
%define UCR3   24
%define KEEP   32
%define TMP0   40
%define TMP1   48
%define ESTACK 56
%define CORE_SIZE 1024              ; kpti_core_t
%define CORE_FAULT 960
%define CORES  64                   ; SMP_MAX_CPUS (kernel/kpti.c checks)

extern g_exit_work
extern g_verw_sel
extern g_kpti_kcr3
extern g_kpti_core
extern isr_common_stub
extern irq_common_stub
extern ipi_common_stub
extern msi_common_stub
extern syscall_common_stub
extern syscall_on_stack

section .entry.text progbits alloc exec nowrite align=16

; ── in ────────────────────────────────────────────────────────────────
; The IDT's gates with PTI: vector n's pushes what its stub of isr64.asm does
; (an error code where the processor pushed none, the number), then kpti_in
; loads the kernel's view, moves the frame to the task's kernel stack - where
; the processor would have put it - and goes on in isr64.asm.
align 16
global kpti_gates
kpti_gates:
%assign n 0
%rep 256
align 16
  %if n = 8 || (n >= 10 && n <= 14) || n = 17 || n = 21 || n = 30
  %else
    push qword 0
  %endif
  %if n >= 32 && n < 48
    push qword n
  %elif n < 32 || (n >= 0x50 && n < 0x70) || n = 0x80 || n = 0xF0 || n = 0xF1
    push qword n
  %else
    push qword 0x30                 ; (one that should not arrive: stray_stub's)
  %endif
  %if n = 2 || n = 8 || n = 18
    jmp kpti_fatal
  %elif n = 0xFF
    jmp kpti_spurious
  %else
    jmp kpti_in
  %endif
%assign n n+1
%endrep

align 16
kpti_spurious:                      ; (not acknowledged, nothing done)
    add rsp, 16
    iretq

align 16
kpti_in:
    test byte [rsp + 24], 3
    jnz .program
    ; from the kernel: its view is loaded - unless the iretq below faulted,
    ; on the entry stack, with the program's view
    push rax
    lea rax, [rel g_kpti_core]
    neg rax
    add rax, rsp
    cmp rax, CORES * CORE_SIZE
    pop rax
    jae .go
.program:
    swapgs
    mov [gs:TMP0], rax
    mov [gs:TMP1], rcx
    mov rax, [gs:KCR3]
    mov cr3, rax
    mov rcx, [gs:KSTACK]
%assign i 6
%rep 7
    mov rax, [rsp + i * 8]
    mov [rcx - (7 - i) * 8], rax
%assign i i-1
%endrep
    lea rsp, [rcx - 7 * 8]
    mov rax, [gs:TMP0]
    mov rcx, [gs:TMP1]
    swapgs
.go:
    cmp dword [rsp], 32
    jb isr_common_stub
    cmp dword [rsp], 48
    jb irq_common_stub
    cmp dword [rsp], 0x80
    je syscall_common_stub
    cmp dword [rsp], 0x50
    jb ipi_common_stub
    cmp dword [rsp], 0x70
    jb msi_common_stub
    jmp ipi_common_stub

; NMI, double fault, machine check: on the small stack of their own (IST 1),
; from anywhere, with any view loaded. The system stops with them: the
; kernel's tables, the core's fault stack, and no way back.
align 16
kpti_fatal:
    push rax
    push rcx
    mov rax, [rel g_kpti_kcr3]
    mov cr3, rax
    lea rcx, [rsp]
    and rcx, -CORE_SIZE
    mov rcx, [rcx + CORE_FAULT]     ; the real stack
%assign i 8
%rep 9
    mov rax, [rsp + i * 8]
    mov [rcx - (9 - i) * 8], rax
%assign i i-1
%endrep
    lea rsp, [rcx - 9 * 8]
    pop rcx
    pop rax
    jmp isr_common_stub

; the syscall instruction (syscall_entry, isr64.asm, goes on once the frame
; can be pushed; GS is the core's already)
align 16
global kpti_syscall
kpti_syscall:
    swapgs
    mov [gs:USTACK], rsp
    mov rsp, [gs:KCR3]
    mov cr3, rsp
    mov rsp, [gs:KSTACK]
    jmp syscall_on_stack

; ── out ───────────────────────────────────────────────────────────────
; the program's view, then its registers as they are. (ucr3's bit 63: what the
; TLB has of that view is kept - from the next time on, if it was not now.)
%macro PROGRAM_VIEW 0
    mov [gs:TMP0], rax
    mov [gs:TMP1], rcx
    mov rcx, [gs:KEEP]
    mov rax, [gs:UCR3]
    or [gs:UCR3], rcx
    mov cr3, rax
    mov rax, [gs:TMP0]
    mov rcx, [gs:TMP1]
    test byte [rel g_exit_work], 1
    jz %%kept
    verw [rel g_verw_sel]
%%kept:
    swapgs
%endmacro

align 16
kpti_iret:                          ; the frame is on the entry stack
    PROGRAM_VIEW
    iretq

align 16
kpti_sysret:                        ; rsp, rcx, r11 are the program's already
    PROGRAM_VIEW
    o64 sysret

section .text

; IRET (ret64.inc): a frame to a program at rsp, something to do first
align 16
global exit_iret
exit_iret:
    cli                             ; (a fault's handler may have let interrupts in)
    test byte [rel g_exit_work], 2
    jnz .pti
    verw [rel g_verw_sel]
    iretq
.pti:
    swapgs
    mov [gs:TMP0], rax
    mov [gs:TMP1], rcx
    mov rcx, [gs:ESTACK]
%assign i 4
%rep 5
    mov rax, [rsp + i * 8]
    mov [rcx - (5 - i) * 8], rax
%assign i i-1
%endrep
    lea rsp, [rcx - 5 * 8]
    mov rax, [gs:TMP0]
    mov rcx, [gs:TMP1]
    jmp kpti_iret

; the same before a sysret: rsp -> the iretq frame, rcx and r11 loaded
align 16
global exit_sysret
exit_sysret:
    test byte [rel g_exit_work], 2
    mov rsp, [rsp + 24]             ; the program's stack (interrupts are off)
    jnz .pti
    verw [rel g_verw_sel]
    o64 sysret
.pti:
    swapgs
    jmp kpti_sysret
