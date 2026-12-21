# The start (docs/ABI.md, step 2). A kernel that reads the abi note below
# (ABI 2) starts the program here as an ELF program starts everywhere:
# nothing in the registers, the stack holding argc, argv, envp and the
# auxiliary vector. An older one calls _banana_start(api, argc, argv) - the
# same address (the SDK links with -e _banana_start) - with its table in
# rdi, never NULL: then the program starts the old way, through the table.
.section .text
.global _start
.global _banana_start
.type _start, @function
.type _banana_start, @function
_start:
_banana_start:
	xor %ebp, %ebp
	test %rdi, %rdi
	jnz 1f
	mov %rsp, %rdi                  # the System V stack
	lea main(%rip), %rsi
	and $-16, %rsp
	call __mlibc_banana_start
	ud2
1:	and $-16, %rsp                  # an older kernel: (api, argc, argv)
	lea main(%rip), %rcx
	call __mlibc_banana_entry
	ud2
.size _start, . - _start
.size _banana_start, . - _banana_start

# what atexit() and C++ destructors know this program's objects by (gcc's
# crtbegin has it; the SDK links without that)
.section .data
.global __dso_handle
.hidden __dso_handle
.balign 8
__dso_handle:
	.quad __dso_handle

# the abi note (docs/ABI.md): this program makes its calls by number
# (abi/syscalls.list) and starts as System V programs do (ABI 2) - a
# system that knows the note gives it no table, starts it at _start with
# the System V stack and answers -ENOSYS to a number it has not
.section .note.banana,"a",@note
.balign 4
.long 7          # name size ("Banana" and its NUL)
.long 4          # description size
.long 1          # type: the ABI
.asciz "Banana"
.balign 4
.long 2          # ABI 2

.section .note.GNU-stack,"",%progbits
