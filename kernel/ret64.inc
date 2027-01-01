; SPDX-License-Identifier: GPL-3.0-or-later
; kernel/ret64.inc - the way back to a program: iretq, after what this
; processor needs first (kernel/spec.h: VERW; kernel/kpti.h: its own page
; tables). A processor that needs nothing tests one byte.

extern g_exit_work
extern exit_iret

; the frame iretq takes is at rsp, every register is the program's
%macro IRET 0
    test byte [rsp + 8], 3          ; to the kernel's own code: as it is
    jz %%plain
    cmp byte [rel g_exit_work], 0
    jne exit_iret
%%plain:
    iretq
%endmacro
