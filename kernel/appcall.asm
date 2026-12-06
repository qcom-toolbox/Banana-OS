; SPDX-License-Identifier: GPL-3.0-or-later
; kernel/appcall.asm
;
; int  app_enter(int (*fn)(void*), void* arg, void* stack_top, uint32_t* saved_sp);
; void app_leave(uint32_t saved_sp, int code);
;
; 32-bit version of appcall64.asm: fn(arg) runs on the app's own stack;
; app_leave() (an app's exit()) returns from app_enter() with `code`.

global app_enter
global app_leave
global app_enter_user

section .text
app_enter:
    push ebp
    push ebx
    push esi
    push edi
    mov eax, [esp + 20]     ; fn
    mov ecx, [esp + 24]     ; arg
    mov edx, [esp + 28]     ; stack_top
    mov esi, [esp + 32]     ; saved_sp
    mov [esi], esp
    mov esp, edx
    sub esp, 12             ; keep the call 16-byte aligned
    push ecx
    call eax
    mov esp, [esi]          ; esi is callee-saved
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret

app_leave:
    mov ecx, [esp + 4]      ; saved_sp
    mov eax, [esp + 8]      ; code
    mov esp, ecx
    pop edi
    pop esi
    pop ebx
    pop ebp
    ret

; int  kjmp_set(kjmp_buf_t* b);       0 now, `val` again after kjmp_jump(b, val)
; void kjmp_jump(kjmp_buf_t* b, int val);
; (kernel/task.h: a task's way back after a CPU exception in its code)
global kjmp_set
global kjmp_jump

kjmp_set:
    mov eax, [esp + 4]
    mov [eax], ebx
    mov [eax + 4], esi
    mov [eax + 8], edi
    mov [eax + 12], ebp
    lea ecx, [esp + 4]      ; the stack once kjmp_set has returned
    mov [eax + 16], ecx
    mov ecx, [esp]          ; where it returns to
    mov [eax + 20], ecx
    xor eax, eax
    ret

kjmp_jump:
    mov edx, [esp + 4]
    mov eax, [esp + 8]
    mov ebx, [edx]
    mov esi, [edx + 4]
    mov edi, [edx + 8]
    mov ebp, [edx + 12]
    mov esp, [edx + 16]
    jmp [edx + 20]

; int app_enter_user(uintptr_t ip, uintptr_t user_sp, uint32_t* saved_sp);
;
; Like app_enter, but the app runs in ring 3 (kernel/app.c): the
; callee-saved registers are saved here and the stack pointer stored
; through saved_sp, then iret starts ip in user mode on user_sp - where
; its return address (a system call that ends it) and arguments are
; already stored. It comes back here only through app_leave(). The
; task's kernel stack for interrupts and system calls is in the TSS
; already (task_set_user, kernel/task.c).
app_enter_user:
    push ebp
    push ebx
    push esi
    push edi
    mov eax, [esp + 20]     ; ip
    mov edx, [esp + 24]     ; user_sp
    mov ecx, [esp + 28]     ; saved_sp
    mov [ecx], esp
    push dword 0x23         ; ss: data, ring 3 (kernel/idt.c)
    push edx
    push dword 0x202        ; interrupts on, nothing else
    push dword 0x1B         ; cs: code, ring 3
    push eax
    mov ax, 0x23
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    xor eax, eax            ; nothing of the kernel's goes to the app
    xor ebx, ebx
    xor ecx, ecx
    xor edx, edx
    xor esi, esi
    xor edi, edi
    xor ebp, ebp
    iret
