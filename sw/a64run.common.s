// In every module that gcc links: its word to the CPU, and what libc has only as code to link in.
	.macro	fn name
	.globl	\name
	.hidden	\name
	.type	\name, %function
\name:
	.endm
	.text
a64_anchor:
	fn	a64_begins			// the first constructor, and the last destructor
	adrp	x0, a64_module
	add	x0, x0, :lo12:a64_module
	b	a64_register
	.ifdef	SHARED
	fn	a64_ends
	adrp	x0, a64_module
	add	x0, x0, :lo12:a64_module
	b	a64_unregister
	fn	a64_finalize
	adrp	x0, __dso_handle
	add	x0, x0, :lo12:__dso_handle
	b	__cxa_finalize
	.endif
	fn	atexit
	mov	x1, 0
	adrp	x2, __dso_handle
	add	x2, x2, :lo12:__dso_handle
	b	__cxa_atexit
	fn	at_quick_exit
	adrp	x1, __dso_handle
	add	x1, x1, :lo12:__dso_handle
	b	__cxa_at_quick_exit
	fn	pthread_atfork
	adrp	x3, __dso_handle
	add	x3, x3, :lo12:__dso_handle
	b	__register_atfork
	fn	setjmp
	fn	_setjmp
	mov	w8, 1
	movk	w8, 0xa640, lsl 16
	svc	0
	fn	longjmp
	fn	_longjmp
	fn	siglongjmp
	fn	__longjmp_chk
	mov	w8, 2
	movk	w8, 0xa640, lsl 16
	svc	0
	fn	__sigjmp_save
	mov	w8, 3
	movk	w8, 0xa640, lsl 16
	svc	0
	.section .init_array.00000, "aw", %init_array
	.xword	a64_begins
	.ifdef	SHARED
	.section .fini_array.00000, "aw", %fini_array
	.xword	a64_ends, a64_finalize
	.endif
	.section .a64module, "aw"
	.globl	a64_module
	.hidden	a64_module
a64_module:	// (ld.c writes the addresses: first, target, base)
	.xword	a64_anchor, 0, a64_anchor, a64_anchor, a64_enter, 0, 0, 0
	.data
	.balign	8
	.globl	__dso_handle
	.hidden	__dso_handle
__dso_handle:
	.ifdef	SHARED
	.xword	__dso_handle
	.else
	.xword	0
	.endif
	// (What -fstack-protector compares with.)
	.balign	8
	.globl	__stack_chk_guard
	.hidden	__stack_chk_guard
	.type	__stack_chk_guard, %object
	.size	__stack_chk_guard, 8
__stack_chk_guard:
	.xword	0x5bd1e995a7f30100
	.section .note.GNU-stack, "", %progbits
