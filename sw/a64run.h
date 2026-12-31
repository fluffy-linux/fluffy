// What an aarch64 module and the CPU know of each other.  A module is a file of this world like any other: a WebAssembly
// module, whose first section is an ELF file.  But that has aarch64 code in it, as data, and the WebAssembly functions
// are doorways alone (a64run.door): number k calls a64_enter with k and its sixteen arguments.
typedef unsigned long u64;
struct a64_module { // at address 0x2000 of each (ld.c fills it in)
	u64 first; // doorway 0's place in the table
	u64 count; // so many lead somewhere
	const unsigned *target; // k's code, from base on
	char *base;
	u64 (*enter)(const struct a64_module *, u64 k, const u64 *args);
	struct a64_module *next;
	u64 spare[2];
};
u64 a64_enter(const struct a64_module *, u64 k, const u64 *args);
void a64_register(struct a64_module *);
void a64_unregister(struct a64_module *);
