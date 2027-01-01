/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Banana OS 0.5 linker script - x86_64 kernel (identity mapped, at 1 MiB
 * like the 32-bit one; boot64.asm maps the first 4 GiB 1:1) */
OUTPUT_FORMAT(elf64-x86-64)
ENTRY(_start)

SECTIONS {
    . = 0x100000;

    .text BLOCK(4K) : ALIGN(4K) {
        *(.multiboot2)
        /* preemptible kernel code (kernel/task.h, task_kpreempt): compute
         * that only touches what its caller hands it */
        __kpreempt_start = .;
        third_party/stb/stb_image_impl.o64(.text .text.*)
        __kpreempt_end = .;
        *(.text .text.*)
        /* the code in and out of a program whose page tables do not have
         * the kernel (kernel/kpti.h): they have these pages, whole */
        . = ALIGN(4K);
        __entry_text = .;
        *(.entry.text)
        . = ALIGN(4K);
        __entry_text_end = .;
        __ktext_end = .;   /* (kernel/paging.c: what follows is not runnable) */
    }

    .rodata BLOCK(4K) : ALIGN(4K) {
        *(.rodata .rodata.*)
        *(.eh_frame*)
        *(.ksyms)          /* (the symbol table, last: prof - the second link pass) */
    }

    .data BLOCK(4K) : ALIGN(4K) {
        __kdata_start = .;     /* (kernel/paging.c: what is before is not written) */
        *(.data .data.*)
    }

    .bss BLOCK(4K) : ALIGN(4K) {
        __entry_bss = .;       /* (and these: the IDT, the TSSs, each core's entry stack) */
        *(.bss.entry)
        . = ALIGN(4K);
        __entry_bss_end = .;
        *(COMMON)
        *(.bss .bss.*)
    }

    /* First free byte after the image: the kernel heap starts here
     * (kernel/kheap.c). */
    _kernel_end = .;

    /DISCARD/ : {
        *(.note*)
        *(.comment)
    }
}
