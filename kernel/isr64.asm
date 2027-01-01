; SPDX-License-Identifier: GPL-3.0-or-later
; kernel/isr64.asm - interrupt entry points of the x86_64 kernel
;
; Same scheme as isr.asm: each stub pushes (error_code, int_no) - a dummy
; 0 error code where the CPU pushes none - and jumps to a common handler
; that saves the general registers and calls the C side with a
; registers_t* (see kernel/idt.c). The kernel is built without SSE, so
; there is no FPU/SSE state to save. In long mode the CPU aligns the
; stack to 16 bytes before pushing its frame, so after the 2 + 15 pushes
; here rsp is 16-byte aligned again for the call.

bits 64

%include "kernel/ret64.inc"

%macro ISR_NOERR 1
global isr%1
isr%1:
    push qword 0
    push qword %1
    jmp isr_common_stub
%endmacro

%macro ISR_ERR 1
global isr%1
isr%1:
    push qword %1
    jmp isr_common_stub
%endmacro

ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_NOERR 29
ISR_ERR   30
ISR_NOERR 31

%macro IRQ 1
global irq%1
irq%1:
    push qword 0
    push qword (32 + %1)
    jmp irq_common_stub
%endmacro

IRQ 0
IRQ 1
IRQ 2
IRQ 3
IRQ 4
IRQ 5
IRQ 6
IRQ 7
IRQ 8
IRQ 9
IRQ 10
IRQ 11
IRQ 12
IRQ 13
IRQ 14
IRQ 15

; push order chosen so that registers_t (idt.c) reads r15 first
%macro PUSH_ALL 0
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
%endmacro

%macro POP_ALL 0
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
%endmacro

extern isr_handler
extern irq_handler

; AC off (kernel/uaccess.h): what was interrupted may have it on - a program,
; which can set it, or the kernel copying a program's memory - and iretq gives
; it back. (The flags are saved already: the compare may change them.)
extern g_smap
%macro USER_SHUT 0
    cmp byte [rel g_smap], 0
    je %%no_smap
    clac
%%no_smap:
%endmacro

; (the common parts: kernel/kpti64.asm enters there too, the frame already
; where it belongs)
global isr_common_stub
global irq_common_stub
global ipi_common_stub
global msi_common_stub
global syscall_common_stub
global syscall_on_stack

section .text
isr_common_stub:
    PUSH_ALL
    cld
    USER_SHUT
    mov rdi, rsp                    ; registers_t*
    call isr_handler
    POP_ALL
    add rsp, 16                     ; int_no + error code
    IRET

irq_common_stub:
    PUSH_ALL
    cld
    USER_SHUT
    mov rdi, rsp
    call irq_handler
    POP_ALL
    add rsp, 16
    IRET

; ── local-APIC interrupts (kernel/smp.c) ──────────────────────────────
; ipi_stub: SMP_VEC_KICK, another core asking this one to look at its
; work; stray_stub: any other vector that should not arrive (the I/O APIC
; is masked) - acknowledged and ignored; spurious_stub: the local APIC's
; spurious vector, which must not be acknowledged at all.
global ipi_stub
global stray_stub
global spurious_stub
global lapic_timer_stub
extern ipi_handler

ipi_stub:
    push qword 0
    push qword 0xF0
    jmp ipi_common_stub

lapic_timer_stub:                   ; the boot core's local APIC timer (kernel/smp.c)
    push qword 0
    push qword 0xF1
    jmp ipi_common_stub

stray_stub:
    push qword 0
    push qword 0x30
    jmp ipi_common_stub

spurious_stub:
    iretq

ipi_common_stub:
    PUSH_ALL
    cld
    USER_SHUT
    mov rdi, rsp
    call ipi_handler
    POP_ALL
    add rsp, 16
    IRET

; ── MSI (drivers/msi.c): vectors 0x50-0x6F, any core ───────────────────
%macro MSI 1
global msi%1
msi%1:
    push qword 0
    push qword (0x50 + %1)
    jmp msi_common_stub
%endmacro

MSI 0
MSI 1
MSI 2
MSI 3
MSI 4
MSI 5
MSI 6
MSI 7
MSI 8
MSI 9
MSI 10
MSI 11
MSI 12
MSI 13
MSI 14
MSI 15
MSI 16
MSI 17
MSI 18
MSI 19
MSI 20
MSI 21
MSI 22
MSI 23
MSI 24
MSI 25
MSI 26
MSI 27
MSI 28
MSI 29
MSI 30
MSI 31

extern msi_irq_handler
msi_common_stub:
    PUSH_ALL
    cld
    USER_SHUT
    mov rdi, rsp
    call msi_irq_handler
    POP_ALL
    add rsp, 16
    IRET

; ── system calls from apps (ring 3): int 0x80 ─────────────────────────
; The app's call table points at stubs "mov eax, slot; int 0x80; ret"
; (kernel/app.c): rax is the slot, the arguments are where the System V
; ABI puts them (rdi, rsi, rdx, rcx, r8, r9, then the app's stack). The
; CPU switched to the task's kernel stack (TSS rsp0); app_syscall() gets
; the saved registers and leaves its result in their rax.
global syscall_stub
extern app_syscall

syscall_stub:
    push qword 0
    push qword 0x80
syscall_common_stub:
    PUSH_ALL
    cld
    USER_SHUT                       ; (syscall_entry: the processor did it, FMASK)
    mov rdi, rsp
    call app_syscall
    POP_ALL
    add rsp, 16
    IRET

; ── system calls from apps (ring 3): the syscall instruction ──────────
; The stubs are "mov r10, rcx; mov eax, slot; syscall; ret": syscall
; keeps the return address in rcx (so the 4th argument travels in r10) and
; the flags in r11, and leaves the stack alone. GS (swapgs) reaches this
; core's per-core area (kernel/idt.c): the task's kernel stack, and a place
; for the app's stack pointer. From here on it is the same frame as
; int 0x80's - app_syscall() cannot tell them apart. The way back is
; sysret, unless app_syscall() marked the frame for iretq (int_no changed:
; a signal handler's return restores every register, rcx and r11 too) or
; the return address is not in the app's (lower) half of the addresses -
; sysret to a non-canonical one faults in ring 0 on the app's stack.
global syscall_entry
extern exit_sysret
extern g_user_ss
extern g_user_cs

syscall_entry:
    swapgs
    mov [gs:8], rsp                 ; the app's stack
    mov rsp, [gs:0]                 ; this task's kernel stack (the TSS's rsp0)
syscall_on_stack:
    push qword [rel g_user_ss]      ; the frame int 0x80 would have: ss, rsp, rflags, cs, rip
    push qword [gs:8]
    swapgs                          ; (GS as the app had it again: the kernel does not use it)
    push r11
    push qword [rel g_user_cs]
    push rcx
    push qword 0
    push qword 0x80
    mov rcx, r10                    ; the 4th argument where int 0x80's frame has it
    PUSH_ALL
    cld
    mov rdi, rsp
    call app_syscall
    cli                             ; (a wait begun on another core and woken on this one comes back with them
                                    ; on - and between "the app's stack" and sysret an interrupt would put
                                    ; its frame on the app's stack: into its data, or, with SMAP, a full stop)
    mov rax, [rsp + 17 * 8]         ; where it returns to (rax comes back from the frame)
    sar rax, 47
    jz .app_half
    mov qword [rsp + 15 * 8], 0x81  ; not in the app's half of the addresses: iretq
.app_half:
    POP_ALL
    add rsp, 16
    cmp qword [rsp - 16], 0x80      ; int_no: still a plain call?
    jne .iret
    mov rcx, [rsp]                  ; rip
    mov r11, [rsp + 16]             ; rflags
    cmp byte [rel g_exit_work], 0   ; (kernel/ret64.inc)
    jne exit_sysret
    mov rsp, [rsp + 24]             ; the app's stack (interrupts are off)
    o64 sysret
.iret:
    IRET
