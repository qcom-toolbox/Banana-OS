# Banana OS calls _banana_start(api, argc, argv) (the SDK's -e _banana_start)
.section .text
.global _banana_start
.type _banana_start, @function
_banana_start:
	and $-16, %rsp
	lea main(%rip), %rcx
	call __mlibc_banana_entry
	ud2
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
# (abi/syscalls.list) - a system that knows the note gives it no table
# (_banana_start's api is NULL) and answers -ENOSYS to a number it has not
.section .note.banana,"a",@note
.balign 4
.long 7          # name size ("Banana" and its NUL)
.long 4          # description size
.long 1          # type: the ABI
.asciz "Banana"
.balign 4
.long 1          # ABI 1

.section .note.GNU-stack,"",%progbits
