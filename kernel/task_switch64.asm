; SPDX-License-Identifier: GPL-3.0-or-later
; kernel/task_switch64.asm
;
; void task_switch(uintptr_t** old_sp_store, uintptr_t* new_sp);
;
; x86_64 version of task_switch.asm: saves the callee-saved registers of
; the System V AMD64 ABI (rbp, rbx, r12-r15) on the outgoing task's stack,
; stores rsp through old_sp_store (rdi), switches to new_sp (rsi) and
; restores the incoming task's registers - returning into it, or for a new
; task into task_trampoline via the frame task_create() built.
;
; The AC flag goes with the task (kernel/uaccess.h): a system call copying a
; program's memory may have to wait in the middle - for a page from the
; disk - and the task that runs meanwhile must not have that memory open.

bits 64
global task_switch
extern g_smap

section .text
task_switch:
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    pushfq

    mov [rdi], rsp
    mov rsp, rsi

    pop rax
    cmp byte [rel g_smap], 0
    je .flags_done
    test eax, 1 << 18
    jz .shut
    stac
    jmp .flags_done
.shut:
    clac
.flags_done:
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret
