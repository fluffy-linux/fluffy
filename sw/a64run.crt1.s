// A program's entry, as sysdeps/wasm/start.c: x0 points to the argument count, x1 is what to call at exit.
	.text
	.globl	_start
	.type	_start, %function
_start:
	mov	x5, x1
	mov	x6, x0
	ldr	w1, [x0]
	add	x2, x0, 8
	mov	x3, 0
	mov	x4, 0
	adrp	x0, :got:main
	ldr	x0, [x0, :got_lo12:main]
	b	__libc_start_main
	.section .note.GNU-stack, "", %progbits
