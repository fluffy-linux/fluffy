// ld: GNU ld for what gcc makes here, with a step before it and one behind it.
//   Before: a library of this world is a WebAssembly module whose first section is an ELF file for aarch64, with all names
// and no code.  GNU ld gets that.
//   Behind: what GNU ld made, a program or a shared library, becomes such a file too.  Its aarch64 code stays in the ELF
// file, as data.  Each function that somebody may call through a pointer or by name (the entry, the dynamic symbols, the
// relocations say which) gets a doorway: number k in the file's part of the table, "address" 4 GiB + k.  The doorways are
// WebAssembly functions made before (door.N, a64run's recipe).  ld.so and the kernel then see nothing special.
#include <elf.h>
#include <fcntl.h>
#include <glob.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#define HERE "/sw/a64run/"
#define LD "/sw/binutils-core/bin/ld"
#define FUNCTIONS (1ul << 32)
#define ELF_AT 24 // where the ELF file begins in a module
#define MODULE 0x2000 // where a64_module is in each file, as the doorways know
typedef unsigned long u64;
static char *dirs[1024], *extra[1024]; static int ndirs, nextra; static char temp[] = "/tmp/ldXXXXXX"; static int made;
static void die(const char *a, const char *b) { fprintf(stderr, "ld: %s%s\n", a, b); exit(1); }
static void gone(void) { char s[64]; for (int i = 0; i < made; i++) snprintf(s, 64, "%s/%d", temp, i), unlink(s); for (int i = 0; i < nextra; i++) unlink(extra[i]); if (made) rmdir(temp); }
// (A library without a name of its own is needed by the one that ld was given.  So the file's name here is as long as that
// one, and finish puts that one in its place.)
static struct { char *here, *name; } given[1024]; static int ngiven;
static char *place(void) { char *s; if (!made && !mkdtemp(temp)) die("no temporary directory in /tmp", ""); if (asprintf(&s, "%s/%d", temp, made++) < 0) die("no memory", ""); return s; }
static char *whole(const char *path, size_t *n) {
	FILE *f = fopen(path, "r"); if (!f) return 0;
	fseek(f, 0, SEEK_END); *n = ftell(f); rewind(f); char *b = malloc(*n + 1); if (!b || fread(b, 1, *n, f) != *n) die("can't read ", path); fclose(f); b[*n] = 0; return b;
}
static size_t elf_end(const unsigned char *b, size_t n) { // of a module's ELF file; 0: it has none
	if (n < 64 || memcmp(b, "\0asm", 4) || b[8] || memcmp(b + 14, "\11linux.elf\177ELF", 14)) return 0;
	size_t len = 0; for (int i = 0; i < 5; i++) len |= (size_t)(b[9 + i] & 127) << 7 * i;
	return 14 + len;
}
static char *elf(const char *path, const char *name) { // the ELF file in a module, as a file of its own; or 0
	unsigned char head[64]; int fd = open(path, O_RDONLY); if (fd < 0) return 0; ssize_t k = read(fd, head, 64); close(fd);
	if (k != 64 || !elf_end(head, 64)) return 0;
	size_t n; char *b = whole(path, &n), *to = place(); size_t end = elf_end((void *)b, n); FILE *f = fopen(to, "w");
	if (!f || fwrite(b + ELF_AT, 1, end - ELF_AT, f) != end - ELF_AT || fclose(f)) die("can't write ", to);
	free(b);
	if (strlen(to) < strlen(name)) { char *l = malloc(strlen(name) + 1); strcpy(l, to); memset(l + strlen(to), 'x', strlen(name) - strlen(to)); l[strlen(name)] = 0; if (symlink(to, l)) die("can't write ", l); extra[nextra++] = to = l; }
	if (ngiven == 1024) die("too many libraries", "");
	given[ngiven].here = to; given[ngiven++].name = strdup(name); return to;
}
static char *library(const char *name) { // -lNAME
	char *p, *r; struct stat st;
	for (int i = 0; i < ndirs; i++) {
		if (asprintf(&p, !strcmp(name, "c") ? "%s/libc.so.6" : *name == ':' ? "%s/%s" : "%s/lib%s.so", dirs[i], name + (*name == ':')) < 0) die("no memory", ""); // (libc.so is a list)
		if (!stat(p, &st)) { r = elf(p, strrchr(p, '/') + 1); free(p); return r; }
		free(p); if (*name == ':') continue;
		if (asprintf(&p, "%s/lib%s.a", dirs[i], name) < 0) die("no memory", "");
		int a = !stat(p, &st); free(p); if (a) return 0;
	}
	return 0;
}

// The step behind.
static char *b; static size_t size; static Elf64_Ehdr *eh; static Elf64_Phdr *ph;
static unsigned *target; static u64 count, room;
static int by_target(const void *a, const void *c) { unsigned x = *(unsigned *)a, y = *(unsigned *)c; return (x > y) - (x < y); }
static int is_code(u64 a) { for (int i = 0; i < eh->e_phnum; i++) if (ph[i].p_type == PT_LOAD && ph[i].p_flags & PF_X && a - ph[i].p_vaddr < ph[i].p_memsz) return 1; return 0; }
static void want(u64 a) { if (count == room) { target = realloc(target, (room = room * 2 + 256) * sizeof *target); if (!target) die("no memory", ""); } target[count++] = a; }
static u64 number(u64 a, u64 first) { unsigned k = a; unsigned *t = bsearch(&k, target, count, sizeof *target, by_target); return FUNCTIONS + first + (t - target); }
static void *at(u64 a) { // an address's place in the file
	for (int i = 0; i < eh->e_phnum; i++) if (ph[i].p_type == PT_LOAD && a - ph[i].p_vaddr < ph[i].p_filesz) return b + ph[i].p_offset + (a - ph[i].p_vaddr);
	die("a damaged file", ""); return 0;
}
static int by_address(const void *a, const void *c) { // (PT_PHDR and PT_INTERP come before what is loaded)
	const Elf64_Phdr *p = a, *q = c; int x = p->p_type == PT_PHDR ? 0 : p->p_type == PT_INTERP ? 1 : p->p_type == PT_LOAD ? 2 : 3, y = q->p_type == PT_PHDR ? 0 : q->p_type == PT_INTERP ? 1 : q->p_type == PT_LOAD ? 2 : 3;
	return x != y ? x - y : (p->p_vaddr > q->p_vaddr) - (p->p_vaddr < q->p_vaddr);
}
static void finish(const char *in, const char *out) {
	b = whole(in, &size); eh = (void *)b; ph = (void *)(b + eh->e_phoff);
	Elf64_Dyn *dyn = 0; Elf64_Phdr *stack = 0, *relro = 0; u64 top = 0;
	for (int i = 0; i < eh->e_phnum; i++) switch (ph[i].p_type) {
		case PT_DYNAMIC: dyn = (void *)(b + ph[i].p_offset); break;
		case PT_PHDR: ph[i].p_vaddr = ph[i].p_paddr = eh->e_phoff; break; // (the file's first page is at 0: there the kernel says it is)
		case PT_GNU_STACK: stack = &ph[i]; break;
		case PT_GNU_RELRO: relro = &ph[i]; break;
		case PT_LOAD: if (ph[i].p_vaddr + ph[i].p_memsz > top) top = ph[i].p_vaddr + ph[i].p_memsz; break;
		case PT_TLS: if (eh->e_entry && ph[i].p_align > 16) die("thread-local data can't be aligned to more than 16 bytes here", "");
	}
	if (!dyn || !stack || !relro) die("a file without what a64run needs", "");
	Elf64_Sym *sym = 0; u64 nsym = 0; struct { Elf64_Rela *r; u64 n; } rela[2] = {0};
	for (Elf64_Dyn *d = dyn; d->d_tag; d++) switch (d->d_tag) {
		case DT_SYMTAB: sym = at(d->d_un.d_ptr); break;
		case DT_RELA: rela[0].r = at(d->d_un.d_ptr); break; case DT_RELASZ: rela[0].n = d->d_un.d_val / sizeof(Elf64_Rela); break;
		case DT_JMPREL: rela[1].r = at(d->d_un.d_ptr); break; case DT_PLTRELSZ: rela[1].n = d->d_un.d_val / sizeof(Elf64_Rela); break;
		case DT_RELACOUNT: d->d_tag = 0x6ffffdf0 /* (nobody's) */; d->d_un.d_val = 0; break; // (ld.so would take those relocations for data)
	}
	const char *str = 0; for (Elf64_Dyn *d = dyn; d->d_tag; d++) if (d->d_tag == DT_STRTAB) str = at(d->d_un.d_ptr);
	for (Elf64_Dyn *d = dyn; d->d_tag; d++) if (d->d_tag == DT_NEEDED) for (int i = 0; i < ngiven; i++) if (!strcmp(str + d->d_un.d_val, given[i].here)) strcpy((char *)str + d->d_un.d_val, given[i].name);
	Elf64_Shdr *sh = (void *)(b + eh->e_shoff);
	for (int i = 0; i < eh->e_shnum; i++) if (sh[i].sh_type == SHT_DYNSYM) nsym = sh[i].sh_size / sizeof(Elf64_Sym);
	// Who wants a doorway?
	if (eh->e_entry) want(eh->e_entry);
	for (u64 i = 1; i < nsym; i++) if (sym[i].st_shndx != SHN_UNDEF && sym[i].st_shndx != SHN_ABS && ELF64_ST_TYPE(sym[i].st_info) != STT_TLS && is_code(sym[i].st_value)) want(sym[i].st_value);
	for (int k = 0; k < 2; k++) for (u64 i = 0; i < rela[k].n; i++) {
		int t = ELF64_R_TYPE(rela[k].r[i].r_info);
		if (t == R_AARCH64_RELATIVE && is_code(rela[k].r[i].r_addend)) want(rela[k].r[i].r_addend);
		if (t == R_AARCH64_IRELATIVE || t == R_AARCH64_COPY || t == R_AARCH64_TLSDESC) die("a kind of relocation that this world doesn't have (compile with -fPIC, and without ifunc)", "");
	}
	qsort(target, count, sizeof *target, by_target);
	u64 n = 0; for (u64 i = 0; i < count; i++) if (!n || target[n - 1] != target[i]) target[n++] = target[i];
	count = n;
	// The doorways that are enough.  Their names say how many there are, and which is the first.
	glob_t g; const char *door = 0; u64 doors = 0, first = 0;
	if (!glob(HERE "lib/door.*", 0, 0, &g)) for (size_t i = 0; i < g.gl_pathc; i++) { u64 x, y; if (sscanf(strrchr(g.gl_pathv[i], '/'), "/door.%lu.%lu", &x, &y) == 2 && x >= count && (!door || x < doors)) door = g.gl_pathv[i], doors = x, first = y; }
	if (!door) die("too many functions whose address is wanted, for one file", "");
	for (u64 i = 1; i < nsym; i++) if (sym[i].st_shndx != SHN_UNDEF && sym[i].st_shndx != SHN_ABS && ELF64_ST_TYPE(sym[i].st_info) != STT_TLS && is_code(sym[i].st_value)) sym[i].st_value = number(sym[i].st_value, first), sym[i].st_size = 1;
	top = (top + 15) & -16;
	for (int k = 0; k < 2; k++) for (u64 i = 0; i < rela[k].n; i++) {
		Elf64_Rela *r = &rela[k].r[i]; int t = ELF64_R_TYPE(r->r_info);
		if (t == R_AARCH64_NONE) r->r_info = ELF64_R_INFO(0, R_AARCH64_RELATIVE), r->r_offset = r->r_addend = 0; // (ld leaves some; this one writes where nothing is)
		else if (r->r_offset == MODULE) r->r_addend = FUNCTIONS + first;
		else if (r->r_offset == MODULE + 16) r->r_addend = top;
		else if (r->r_offset == MODULE + 24) r->r_addend = 0;
		else if (t == R_AARCH64_RELATIVE && is_code(r->r_addend)) r->r_addend = number(r->r_addend, first);
		else if (t == R_AARCH64_TLS_TPREL) r->r_addend += 16; // (cpu.c: tpidr_el0)
	}
	*(u64 *)at(MODULE + 8) = count;
	if (eh->e_entry) eh->e_entry = number(eh->e_entry, first);
	// The targets go behind it all, and two segments that say nothing here say where they and the functions are.
	size_t end = (size + 15) & -16; b = realloc(b, end + count * sizeof *target); if (!b) die("no memory", ""); memset(b + size, 0, end - size); memcpy(b + end, target, count * sizeof *target);
	stack = (void *)((char *)stack - (char *)eh + b); relro = (void *)((char *)relro - (char *)eh + b); eh = (void *)b; ph = (void *)(b + eh->e_phoff);
	*stack = (Elf64_Phdr){PT_LOAD, PF_R, end, top, top, count * sizeof *target, count * sizeof *target, 16};
	*relro = (Elf64_Phdr){PT_LOAD, PF_R | PF_X, end, FUNCTIONS, FUNCTIONS, 0, first + doors, 16};
	qsort(ph, eh->e_phnum, sizeof *ph, by_address);
	size = end + count * sizeof *target;
	size_t m; unsigned char *w = (void *)whole(door, &m); size_t skip = w ? elf_end(w, m) : 0; if (!skip) die("no doorways in ", door);
	unsigned char head[ELF_AT] = "\0asm\1\0\0\0"; size_t len = size + ELF_AT - 14; for (int i = 0; i < 5; i++) head[9 + i] = (len >> 7 * i & 127) | (i < 4 ? 128 : 0);
	memcpy(head + 14, "\11linux.elf", 10);
	unlink(out); int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0777); FILE *f = fd < 0 ? 0 : fdopen(fd, "w");
	if (!f || fwrite(head, 1, ELF_AT, f) != ELF_AT || fwrite(b, 1, size, f) != size || fwrite(w + skip, 1, m - skip, f) != m - skip || fclose(f)) die("can't write ", out);
}

int main(int argc, char **argv) {
	extern char **environ; const char *out = "a.out"; int plain = 0, shared = 0, n = 0; char *to = 0, *r; glob_t g; char **args = calloc(argc + 32, sizeof *args);
	atexit(gone);
	for (int i = 1; i < argc; i++) {
		if (!strncmp(argv[i], "-L", 2)) dirs[ndirs++] = argv[i][2] ? argv[i] + 2 : argv[i + 1] ? argv[i + 1] : ".";
		if (!strcmp(argv[i], "-r") || !strcmp(argv[i], "-v") || !strcmp(argv[i], "-V") || !strcmp(argv[i], "--version") || !strcmp(argv[i], "--help")) plain = 1;
		if (!strcmp(argv[i], "-shared") || !strcmp(argv[i], "--shared")) shared = 1;
		if (!strcmp(argv[i], "-static") || !strcmp(argv[i], "-static-pie")) die("a program can't be static here: its libraries are WebAssembly", "");
		if (ndirs > 900) die("too many -L", "");
	}
	if (!glob("/sw/*/lib", 0, 0, &g)) for (size_t i = 0; i < g.gl_pathc && ndirs < 1024; i++) dirs[ndirs++] = g.gl_pathv[i];
	args[n++] = (char *)"ld";
	if (!plain) {
		// (is_code goes by segments; the rest is where a64_module is; -z relro and the stack's: finish)
		static const char *const more[] = {"-zseparate-code", "-zmax-page-size=8192", "-znoexecstack", "--eh-frame-hdr", "-zrelro", "-znow" /* (all names are bound at once here) */, "--allow-shlib-undefined", "--section-start=.a64module=0x2000", "-Ttext-segment=0x4000"};
		for (size_t i = 0; i < sizeof more / sizeof *more; i++) args[n++] = (char *)more[i];
		if (!shared) args[n++] = (char *)"-pie";
		args[n++] = (char *)(shared ? HERE "lib/a64S.o" : HERE "lib/a64.o"); // (what every module begins with: common.s)
	}
	for (int i = 1; i < argc; i++) {
		if (plain) args[n++] = argv[i];
		else if (!strcmp(argv[i], "-o") && argv[i + 1]) out = argv[++i];
		else if (!strcmp(argv[i], "-dynamic-linker") && argv[i + 1]) args[n++] = argv[i++], args[n++] = (char *)"/sw/glibc/lib/ld-linux-wasm64.so.1";
		else if (!strcmp(argv[i], "-latomic_asneeded")) continue; // (gcc names it always, if only as needed; there is none)
		else if (!strcmp(argv[i], "-no-pie")) continue;
		else if (!strncmp(argv[i], "-l", 2) && argv[i][2] && (r = library(argv[i] + 2))) args[n++] = r;
		else if (argv[i][0] != '-' && strcmp(argv[i - 1], "-plugin") && (r = elf(argv[i], argv[i]))) args[n++] = r;
		else args[n++] = argv[i];
	}
	if (!plain) { if (!(r = elf(HERE "lib/liba64run.so", "liba64run.so"))) die("no " HERE "lib/liba64run.so", ""); args[n++] = (char *)"--no-as-needed"; args[n++] = r; args[n++] = (char *)"-o"; args[n++] = to = place(); }
	pid_t pid; int st; if (posix_spawn(&pid, LD, 0, 0, args, environ)) die("can't start ", LD);
	waitpid(pid, &st, 0); if (st || plain) exit(WIFEXITED(st) ? WEXITSTATUS(st) : 1);
	finish(to, out); return 0;
}
