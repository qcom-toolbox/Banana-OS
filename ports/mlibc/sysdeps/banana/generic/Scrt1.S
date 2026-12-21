# The start of a dynamically linked program (docs/ABI.md, step 3): ld.so
# (PT_INTERP) loaded it and libc.so, then jumps here with the stack the
# kernel made - argc, argv, envp, the auxiliary vector - and nothing that
# counts in the registers. Only a kernel that knows ABI 2 starts these, so
# there is no older start to tell apart (crt1.S has one).
.section .text
.global _start
.type _start, @function
_start:
	xor %ebp, %ebp
	mov %rsp, %rdi                  # the System V stack
	lea main(%rip), %rsi
	and $-16, %rsp
	call __mlibc_banana_start@PLT
	ud2
.size _start, . - _start

.section .data
.global __dso_handle
.hidden __dso_handle
.balign 8
__dso_handle:
	.quad __dso_handle

# the abi note: calls by number, the System V start (ABI 2)
.section .note.banana,"a",@note
.balign 4
.long 7
.long 4
.long 1
.asciz "Banana"
.balign 4
.long 2

.section .note.GNU-stack,"",%progbits
