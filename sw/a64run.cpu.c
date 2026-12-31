// liba64run.so: the CPU for what gcc makes here.  aarch64 code runs in the WebAssembly process that has loaded it, on the
// process's own memory: an address is itself.  A function's address is its place in the process's table, for both
// kinds of code.  A jump to such a small number is a call into the other world, by sixteen numbers, which our gcc's calling
// convention gives as they are: x0 to x7, then the stack.
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "a64run.h"
#include "kw_emu.h"
typedef u64 (*any)(u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64);
#define FUNCTIONS (2ul << 20) // below: a place in the table (the memory there is the first C stack's, never code)
#define BACK 0x7ffffff00000ul // where a function that was entered returns to: no memory
#define STACK (8ul << 20)
#define THREAD_STACK (2ul << 20)
#define LEVELS 4

struct frame { // an entered function that hasn't returned
	struct kw_regs regs;
	jmp_buf here; // for a longjmp to it from beyond the other world's functions
	struct frame *outer;
	u64 id;
	int level;
};
struct hart { // a thread's
	struct kw_cpu *cpu[LEVELS]; // more than one only if a signal comes while the CPU runs, and its handler is aarch64's
	int level, running;
	u64 *pages, stack, size;
	struct frame *now;
};
static __thread struct hart *hart;
static pthread_key_t key;
static struct a64_module *modules;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static u64 ids;

__asm__(".globaltype __thread_pointer, i64");
static u64 thread(void) { u64 p; __asm__("global.get __thread_pointer\n\tlocal.set %0" : "=r"(p)); return p; } // (glibc's thread_pointer.h)

static void die(const char *what, u64 at) { fprintf(stderr, "a64run: %s (%#lx)\n", what, at); abort(); }
static void *memory(size_t n) {
	void *p = mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED) die("no memory", n);
	return p;
}
static void map(struct hart *h, u64 at, int code) {
	u64 *t = h->pages;
	for (int l = 3; l > 0; l--) {
		u64 *e = &t[at >> (12 + 9 * l) & 511];
		if (!*e) *e = (u64)memory(4096) >> 12 << 10 | 1;
		t = (u64 *)(*e >> 10 << 12);
	}
	t[at >> 12 & 511] = at >> 12 << 10 | (code ? 0xdf : 0xd7);
}
static void gone(void *p) { // with its thread
	struct hart *h = p;
	for (int i = 0; i < LEVELS; i++) if (h->cpu[i]) munmap(h->cpu[i], KW_CPU_SIZE);
	for (int i = 0; i < 512; i++) if (h->pages[i]) {
		u64 *a = (u64 *)(h->pages[i] >> 10 << 12);
		for (int j = 0; j < 512; j++) if (a[j]) {
			u64 *b = (u64 *)(a[j] >> 10 << 12);
			for (int k = 0; k < 512; k++) if (b[k]) munmap((void *)(b[k] >> 10 << 12), 4096);
			munmap(b, 4096);
		}
		munmap(a, 4096);
	}
	munmap(h->pages, 4096); munmap((void *)h->stack, h->size); free(h); hart = 0;
}
static struct hart *new_hart(void) {
	static pthread_once_t once = PTHREAD_ONCE_INIT; extern void a64_key(void); pthread_once(&once, a64_key);
	struct hart *h = calloc(1, sizeof *h); if (!h) die("no memory", sizeof *h);
	h->pages = memory(4096); h->size = getpid() == gettid() ? STACK : THREAD_STACK; h->stack = (u64)memory(h->size);
	pthread_setspecific(key, h); return hart = h;
}
__attribute__((visibility("hidden"))) void a64_key(void) { pthread_key_create(&key, gone); }

void a64_register(struct a64_module *m) { pthread_mutex_lock(&lock); m->next = modules; __atomic_store_n(&modules, m, __ATOMIC_RELEASE); pthread_mutex_unlock(&lock); }
void a64_unregister(struct a64_module *m) {
	pthread_mutex_lock(&lock);
	for (struct a64_module **p = &modules; *p; p = &(*p)->next) if (*p == m) { __atomic_store_n(p, m->next, __ATOMIC_RELEASE); break; }
	pthread_mutex_unlock(&lock);
}

// What aarch64 code can't do by a call: setjmp and longjmp, which are about its registers (common.s).  The environment is our
// own, 23 words, as many as jmp_buf has: x19 to x30, sp, d8 to d15; the frame, and whether the signal mask is saved; the mask.
enum { SETJMP = 0xa6400001, LONGJMP, SAVEMASK };
static void set_jump(struct frame *f, u64 *env) {
	memcpy(env, &f->regs.x[19], 96); env[12] = f->regs.sp; for (int i = 0; i < 8; i++) env[13 + i] = f->regs.v[8 + i][0];
	env[21] = f->id << 1; f->regs.x[0] = 0; f->regs.pc = f->regs.x[30];
}
static void land(struct frame *f, u64 *env, u64 value) {
	memcpy(&f->regs.x[19], env, 96); f->regs.sp = env[12]; for (int i = 0; i < 8; i++) f->regs.v[8 + i][0] = env[13 + i], f->regs.v[8 + i][1] = 0;
	f->regs.x[0] = value; f->regs.pc = f->regs.x[30];
}
static void long_jump(struct frame *f, u64 *env, int value) {
	struct frame *to = f; while (to && to->id != env[21] >> 1) to = to->outer;
	if (!to) die("longjmp to a function that has returned", (u64)env);
	if (env[21] & 1) { sigset_t s; sigemptyset(&s); memcpy(&s, &env[22], 8); sigprocmask(SIG_SETMASK, &s, 0); }
	land(to, env, (unsigned)(value ? value : 1));
	if (to != f) longjmp(to->here, 1); // (past functions of the other world)
}

static void fault(int number) { // (a handler may leave by longjmp; if it returns, that was all)
	raise(number); signal(number, SIG_DFL); raise(number); abort();
}

static u64 run(u64 pc, const u64 *args) {
	struct hart *h = hart; if (!h) h = new_hart();
	_Alignas(16) struct frame f; memset(&f.regs, 0, sizeof f.regs);
	int level = f.level = h->level + (h->running ? 1 : 0); f.outer = h->now; f.id = __atomic_add_fetch(&ids, 1, __ATOMIC_RELAXED);
	if (level == LEVELS) die("too many signals within one another", pc);
	struct kw_cpu *cpu = h->cpu[level];
	if (!cpu) { cpu = h->cpu[level] = memory(KW_CPU_SIZE); kw_cpu_init(cpu, KW_CPU_SIZE); cpu->phys_base = 0; kw_set_pgd(cpu, (u64)h->pages); }
	u64 sp = h->now ? (h->now->regs.sp - 1024) & -16 : h->stack + h->size - 256;
	memcpy(f.regs.x, args, 64); memcpy((void *)(sp - 64), args + 8, 64); f.regs.sp = sp - 64; f.regs.x[30] = BACK; f.regs.pc = pc;
	f.regs.tpidr_el0 = thread() - 16; // (our thread-local data begins there, aarch64's 16 bytes behind)
	h->now = &f; h->level = level; int was = h->running; h->running = 0;
	_setjmp(f.here); // (longjmp has set the registers)
	h = hart; cpu = h->cpu[f.level]; h->now = &f; h->level = f.level; h->running = 0;
	for (;;) {
		cpu->budget = 1ul << 40; h->running = 1;
		u64 kind = kw_run(cpu, &f.regs);
		h->running = 0; pc = f.regs.pc; u64 at = cpu->ev.addr, *x = f.regs.x;
		if (pc == BACK) break;
		if ((kind == KW_EV_FAULT && cpu->ev.access == KW_ACCESS_EXEC) || (kind == KW_EV_MISALIGNED && at == pc)) {
			if (pc >= FUNCTIONS) { if (kind == KW_EV_MISALIGNED || pc >= __builtin_wasm_memory_size(0) << 16) fault(SIGSEGV); map(h, pc, 1); continue; }
			if (!pc) fault(SIGSEGV);
			struct a64_module *m = __atomic_load_n(&modules, __ATOMIC_ACQUIRE); while (m && pc - m->first >= m->count) m = m->next;
			if (m) { f.regs.pc = (u64)m->base + m->target[pc - m->first]; continue; } // (aarch64 to aarch64: no doorway)
			u64 *t = (u64 *)f.regs.sp, last = x[9] == 0xa640c0de00000010 ? (u64)&t[7] : t[7]; // (more than sixteen numbers: gcc says so)
			x[0] = ((any)pc)(x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7], t[0], t[1], t[2], t[3], t[4], t[5], t[6], last);
			f.regs.pc = x[30];
		} else if (kind == KW_EV_FAULT) {
			if (at < 4096 || at >= __builtin_wasm_memory_size(0) << 16 || at - h->stack < 4096) fault(SIGSEGV);
			map(h, at, 0);
		} else if (kind == KW_EV_SYSCALL) switch (x[8]) {
			case SETJMP: set_jump(&f, (u64 *)x[0]); break;
			case LONGJMP: long_jump(&f, (u64 *)x[0], (int)x[1]); break;
			case SAVEMASK: { u64 *env = (u64 *)x[0]; if ((int)x[1]) { sigset_t s; sigprocmask(SIG_BLOCK, 0, &s); memcpy(&env[22], &s, 8); env[21] |= 1; } x[0] = 0; f.regs.pc = x[30]; break; }
			default: { int e = errno; long r = syscall(x[8], x[0], x[1], x[2], x[3], x[4], x[5]); x[0] = r == -1 ? (u64)-errno : (u64)r; errno = e; }
		}
		else if (kind != KW_EV_BUDGET) fault(kind == KW_EV_ILLEGAL ? SIGILL : kind == KW_EV_BREAKPOINT ? SIGTRAP : SIGBUS);
	}
	h->now = f.outer; h->level = f.outer ? f.outer->level : 0; h->running = was;
	return f.regs.x[0];
}
u64 a64_enter(const struct a64_module *m, u64 k, const u64 *args) {
	if (k >= m->count) die("a doorway to nowhere", k);
	return run((u64)m->base + m->target[k], args);
}
