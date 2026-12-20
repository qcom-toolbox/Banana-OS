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

.section .note.GNU-stack,"",%progbits
