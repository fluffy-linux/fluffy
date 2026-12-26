/* wasm-machine.init.c: the first program of the machine that runs programs of the world beside a build or a test (wasm-machine.host.c is its other half, on the PC).
     1. It makes the machine see what the sandbox sees: the sandbox's own files as the root, over 9P; but at /sw the packages of the world that the phase links with, from their images, and /proc, /sys, /dev and /dev/shm of its own.
     2. It starts each program that the host sends (struct run), and says how it ended.
   No C library: the toolchain, which this is a part of, is there before the world's glibc.  Numbers and structures are Linux's (its generic ones), also where only a name stands here.  */
#include <asm-generic/unistd.h>
#include <linux/mount.h>
#include "wasm-machine.h"

extern long call6 (long nr, long a, long b, long c, long d, long e, long f) __attribute__ ((import_module ("linux"), import_name ("syscall")));
#define CALL(nr, a, b, c, d, e, f, ...) call6 (__NR_##nr, (long) (a), (long) (b), (long) (c), (long) (d), (long) (e), (long) (f))
#define call(nr, ...) CALL (nr, __VA_ARGS__ __VA_OPT__ (,) 0, 0, 0, 0, 0, 0, 0)

enum { SIGKILL = 9, SIGCHLD = 17, SIG_BLOCK = 0, SIG_SETMASK = 2, WNOHANG = 1, SEEK_SET = 0, SEEK_CUR = 1, O_WRONLY = 1, O_ACCMODE = 3, O_APPEND = 02000, O_CLOEXEC = 02000000, F_SETFD = 2, FD_CLOEXEC = 1, F_DUPFD_CLOEXEC = 1030, POLLIN = 1,
	AF_INET = 2, AF_VSOCK = 40, SOCK_STREAM = 1, SOCK_DGRAM = 2, SOCK_CLOEXEC = O_CLOEXEC, SIOCSIFFLAGS = 0x8914, IFF_UP = 1, HOST = 2, PROT_READ_WRITE = 3, MAP_PRIVATE_ANONYMOUS = 0x22, AT_FDCWD = -100,
	POWER_OFF = 0x4321fedc, PROGRAMS = 1024 };

/* ---- What a C library would have ---- */

void *memcpy (void *to, const void *from, unsigned long n)
{
	for (unsigned long i = 0; i < n; i++)
		((volatile char *) to)[i] = ((const char *) from)[i];
	return to;
}

void *memset (void *to, int c, unsigned long n)
{
	for (unsigned long i = 0; i < n; i++)
		((volatile char *) to)[i] = c;
	return to;
}

static long length (const char *s)
{
	long n = 0;
	while (s[n])
		n++;
	return n;
}

/* FORMAT into BUF, each % a number or, as $, a string.  */
static char *text (char *buf, const char *format, const long *what)
{
	char *to = buf, digits[24];
	for (; *format; format++)
		if (*format == '$')
			for (const char *s = (const char *) *what++; *s; s++)
				*to++ = *s;
		else if (*format == '%') {
			unsigned long v = *what++;
			int n = 0;
			do
				digits[n++] = '0' + v % 10;
			while (v /= 10);
			while (n)
				*to++ = digits[--n];
		} else
			*to++ = *format;
	*to = 0;
	return buf;
}
#define TEXT(buf, format, ...) text (buf, format, (const long[]) { __VA_ARGS__ })

static void say (const char *format, long a, long b)
{
	char line[5000];
	text (line, format, (const long[]) { a, b });
	call (write, 2, line, length (line));
}

/* What must work, or there is no machine.  */
static long must (long result, const char *what)
{
	if (result < 0) {
		say ("machine: $: error %\n", (long) what, -result);
		call (reboot, 0xfee1dead, 672274793, POWER_OFF);
	}
	return result;
}

static void read_all (int fd, void *to, unsigned long n)
{
	while (n) {
		long k = must (call (read, fd, to, n) ?: -32, "the host is gone");
		to = (char *) to + k;
		n -= k;
	}
}

/* ---- The machine ---- */

static int call_host (int port)
{
	struct { unsigned short family, zero; unsigned port, cid, more; } a = { AF_VSOCK, 0, port, HOST, 0 };
	int s = must (call (socket, AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0), "vsock");
	must (call (connect, s, &a, sizeof a), "no host");
	return s;
}

static void mount_at (const char *what, const char *where, const char *type, long flags, const char *options)
{
	call (mkdirat, AT_FDCWD, where, 0755);
	must (call (mount, what, where, type, flags, options), where);
}

/* The packages: each line of TABLE names an image, and where it belongs (swmount does the same on a system).  */
static void mount_packages (const char *table)
{
	static char lines[1 << 20];
	char from[4200], to[4200], *field[2];
	long n = 0, k, fd = call (openat, AT_FDCWD, table, 0);

	while (fd >= 0 && (k = call (read, fd, lines + n, sizeof lines - 1 - n)) > 0)
		n += k;
	call (close, fd);
	for (char *s = lines; *s; s++) {
		for (int i = 0; i < 2; i++) {
			field[i] = s;
			while (*s && *s != ' ' && *s != '\t' && *s != '\n')
				s++;
			if (*s && *s != '\n')
				*s++ = 0;
		}
		while (*s && *s != '\n')
			s++;
		if (*field[0] == '/')
			mount_at (TEXT (from, "/root$", (long) field[0]), TEXT (to, "/root$", (long) field[1]), "erofs", MS_RDONLY, "directio");
		if (!*s)
			break;
	}
}

static void make_machine (const char *more)
{
	const long quiet = MS_NOSUID | MS_NODEV;
	char options[200];
	int files = call_host (PORT_FILES), s;

	mount_at ("host", "/root", "9p", 0, TEXT (options, "trans=fd,rfdno=%,wfdno=%,version=9p2000.L,cache=none,msize=131072,remotefifo,$", files, files, (long) more));
	/* A build installs into /sw/.build (DESTDIR), and runs programs from there.  */
	long build = call (open_tree, AT_FDCWD, "/root/sw/.build", 1 /* a copy of the mount */);
	mount_at ("tmpfs", "/root/sw", "tmpfs", quiet, "mode=0755");
	mount_packages ("/root/var/sw/sysroot");
	if (build >= 0) {
		call (mkdirat, AT_FDCWD, "/root/sw/.build", 0755);
		must (call (move_mount, build, "", AT_FDCWD, "/root/sw/.build", 4 /* the first path is empty */), "/sw/.build");
	}
	mount_at (0, "/root/sw", 0, MS_REMOUNT | MS_BIND | MS_RDONLY | quiet, 0);
	mount_at ("proc", "/root/proc", "proc", quiet, 0);
	mount_at ("sysfs", "/root/sys", "sysfs", quiet, 0);
	mount_at ("devtmpfs", "/root/dev", "devtmpfs", 0, 0);
	mount_at ("devpts", "/root/dev/pts", "devpts", 0, "mode=0620,ptmxmode=0666");
	mount_at ("tmpfs", "/root/dev/shm", "tmpfs", quiet, "mode=1777");
	/* (It becomes the root as switch_root does it.)  */
	must (call (chdir, "/root"), "/root");
	must (call (mount, ".", "/", 0, MS_MOVE, 0), "the root");
	must (call (chroot, "."), "the root");
	call (chdir, "/");
	call (sethostname, "localhost", 9);
	struct { char name[16]; short flags; char rest[22]; } lo = { "lo", IFF_UP, "" };
	s = call (socket, AF_INET, SOCK_DGRAM, 0);
	call (ioctl, s, SIOCSIFFLAGS, &lo);
	call (close, s);
}

/* ---- Programs ---- */

/* Those that run: the host's number, ours, and the open files whose position it wants to know at the end.  */
static struct program { uint32_t id; int pid, file[FILES]; } program[PROGRAMS];

/* In the child: the program instead of us.  */
static void become (struct run *r, int *file)
{
	const char *cwd = r->strings, *path = cwd + length (cwd) + 1, *s = path + length (path) + 1;
	const char **words = (const char **) call (mmap, 0, (r->arguments + r->variables + 2) * sizeof *words, PROT_READ_WRITE, MAP_PRIVATE_ANONYMOUS, -1, 0), **environment = words + r->arguments + 1;
	struct { void *handler; unsigned long flags; void *restorer; uint64_t mask; } ignore = { (void *) 1, 0, 0, 0 };
	long e;

	for (uint32_t i = 0; i < r->arguments; i++, s += length (s) + 1)
		words[i] = s;
	for (uint32_t i = 0; i < r->variables; i++, s += length (s) + 1)
		environment[i] = s;
	/* (First out of the way, then each to its number.)  */
	for (uint32_t i = 0; i < r->files; i++)
		file[i] = call (fcntl, file[i], F_DUPFD_CLOEXEC, NUMBERS);
	for (uint32_t i = 0; i < r->files; i++)
		call (dup3, file[i], r->file[i].number, 0);
	call (umask, r->umask);
	e = call (chdir, cwd);
	if (e < 0) {
		say ("machine: $: no such directory there (error %)\n", (long) cwd, -e);
		call (exit_group, 126);
	}
	for (int i = 1; i < 32; i++)
		if (r->ignored >> (i - 1) & 1)
			call (rt_sigaction, i, &ignore, 0, 8);
	call (setgroups, 0, 0);
	call (setresgid, r->gid, r->gid, r->gid);
	call (setresuid, r->uid, r->uid, r->uid);
	call (rt_sigprocmask, SIG_SETMASK, &r->blocked, 0, 8);
	e = call (execve, path, words, environment);
	say ("machine: $ cannot be run (error %)\n", (long) path, -e);
	call (exit_group, 126);
}

static void tell_end (int control, uint32_t id, int status, struct program *p)
{
	struct ended e = { id, status, { 0 } };
	for (int i = 0; i < FILES; i++) {
		e.position[i] = -1;
		if (p && p->file[i] >= 0) {
			e.position[i] = call (lseek, p->file[i], 0, SEEK_CUR);
			call (close, p->file[i]);
		}
	}
	must (call (write, control, &e, sizeof e), "the host is gone");
}

static void start (int control, struct run *r)
{
	struct program *p = program;
	char name[100];
	int file[FILES];

	while (p < program + PROGRAMS && p->pid)
		p++;
	if (p == program + PROGRAMS) {
		say ("machine: more than % programs at once\n", PROGRAMS, 0);
		tell_end (control, r->id, 126 << 8, 0);
		return;
	}
	for (uint32_t i = 0; i < r->files; i++) {
		if (r->file[i].same >= 0) {
			file[i] = file[r->file[i].same];
			continue;
		}
		file[i] = call (openat, AT_FDCWD, TEXT (name, "/fd:%:%", r->id, i), r->file[i].flags & (O_ACCMODE | O_APPEND) | O_CLOEXEC);
		if (r->file[i].position > 0)
			call (lseek, file[i], r->file[i].position, SEEK_SET);
	}
	long pid = call (clone, SIGCHLD, 0, 0, 0, 0);
	if (!pid)
		become (r, file);
	if (pid < 0)
		say ("machine: no new process (error %)\n", -pid, 0);
	p->id = r->id;
	p->pid = pid;
	for (uint32_t i = 0; i < FILES; i++) {
		p->file[i] = -1;
		if (i >= r->files || r->file[i].same >= 0)
			continue;
		/* A file that has a position we keep until the end.  Of a pipe nothing may be left with us.  */
		if (r->file[i].position >= 0 && pid > 0)
			p->file[i] = file[i];
		else
			call (close, file[i]);
	}
	if (pid < 0) {
		p->pid = 0;
		tell_end (control, r->id, 126 << 8, 0);
	}
}

/* On the stack: how many arguments there are, and the arguments.  The first is more options for mounting the sandbox's files.  */
void _start (long *stack)
{
	uint64_t child = 1 << (SIGCHLD - 1);
	struct { int fd; short events, revents; } wait[2];
	char ignored[128];
	int control, status;
	long pid;

	/* (The console is ours alone.)  */
	for (int i = 0; i < 3; i++)
		call (fcntl, i, F_SETFD, FD_CLOEXEC);
	make_machine (stack[0] > 1 ? (const char *) stack[2] : "access=any");
	call (rt_sigprocmask, SIG_BLOCK, &child, 0, 8);
	wait[1].fd = call (signalfd4, -1, &child, 8, O_CLOEXEC);
	wait[0].fd = control = call_host (PORT_CONTROL);
	wait[0].events = wait[1].events = POLLIN;
	tell_end (control, 0, 0, 0);
	for (;;) {
		call (ppoll, wait, 2, 0, 0, 8);
		if (wait[1].revents) {
			call (read, wait[1].fd, ignored, sizeof ignored);
			while ((pid = call (wait4, -1, &status, WNOHANG, 0)) > 0)
				for (struct program *p = program; p < program + PROGRAMS; p++)
					if (p->pid == pid) {
						tell_end (control, p->id, status, p);
						p->pid = 0;
						break;
					}
		}
		if (!wait[0].revents)
			continue;
		struct tell t;
		read_all (control, &t, sizeof t);
		if (t.size == sizeof t) {
			for (struct program *p = program; p < program + PROGRAMS; p++)
				if (p->pid && p->id == t.id)
					call (kill, p->pid, t.signal);
			continue;
		}
		struct run *r = (void *) must (call (mmap, 0, t.size, PROT_READ_WRITE, MAP_PRIVATE_ANONYMOUS, -1, 0), "memory");
		memcpy (r, &t, sizeof t);
		read_all (control, (char *) r + sizeof t, t.size - sizeof t);
		start (control, r);
		call (munmap, r, t.size);
	}
}
