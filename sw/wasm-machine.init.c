/* wasm-machine.init.c: the first program of the machine that runs programs of
   the world beside a build or a test (wasm-machine.host.c is its other half, on
   the PC).
     1. It makes the machine see what the sandbox sees: the sandbox's own files
        as the root, over 9P; but at /sw the packages of the world that the
        phase links with, from their images (and those of the PC where the world
        has none), and /proc, /sys, /dev and /dev/shm of its own.
     2. It starts each program that the host sends (struct run), and says how it
        ended.
     3. It is also what this machine's kernel runs, once for each, in place of
        the PC's programs, which it can't: they run on the PC (bring_back ()).
   No C library, and no header of Linux's: the toolchain, which this is a part
   of, is there before the world's glibc and linux-headers.  So the kernel's
   numbers stand here, those that it has for every new architecture.  */
#include <stdbool.h>
#include "wasm-machine.h"

/* A system call: the kernel's function, and call (NAME, up to six numbers or
   pointers).  */
extern long linux_syscall (long nr, long a, long b, long c, long d, long e, long f)
	__attribute__ ((import_module ("linux"), import_name ("syscall")));
#define L(x) (long) (x)
#define CALL(name, a, b, c, d, e, f, ...) \
	linux_syscall (SYS_##name, L (a), L (b), L (c), L (d), L (e), L (f))
#define call(name, ...) \
	CALL (name, __VA_ARGS__ __VA_OPT__ (,) 0, 0, 0, 0, 0, 0, 0)

enum {
	SYS_getcwd = 17, SYS_dup3 = 24, SYS_fcntl = 25, SYS_ioctl = 29,
	SYS_mkdirat = 34, SYS_symlinkat = 36, SYS_mount = 40, SYS_faccessat = 48, SYS_chdir = 49,
	SYS_chroot = 51, SYS_openat = 56, SYS_close = 57, SYS_lseek = 62,
	SYS_read = 63, SYS_write = 64, SYS_pread64 = 67, SYS_pwrite64 = 68,
	SYS_ppoll = 73, SYS_signalfd4 = 74, SYS_exit_group = 94,
	SYS_kill = 129, SYS_rt_sigaction = 134, SYS_rt_sigprocmask = 135,
	SYS_reboot = 142, SYS_setresuid = 147, SYS_setresgid = 149,
	SYS_setsid = 157, SYS_setgroups = 159,
	SYS_umask = 166, SYS_getpid = 172, SYS_getppid = 173, SYS_geteuid = 175,
	SYS_getegid = 177, SYS_socket = 198, SYS_connect = 203,
	SYS_shutdown = 210, SYS_clone = 220, SYS_execve = 221, SYS_mmap = 222,
	SYS_wait4 = 260, SYS_prlimit64 = 261, SYS_kcmp = 272, SYS_statx = 291,
	SYS_open_tree = 428, SYS_move_mount = 429
};

enum {
	SIGPIPE = 13, SIGCHLD = 17, SIG_BLOCK = 0, SIG_SETMASK = 2,
	WNOHANG = 1, POLLIN = 1, POLLOUT = 4, SEEK_SET = 0, SEEK_CUR = 1,
	O_RDONLY = 0, O_WRONLY = 1, O_RDWR = 2, O_ACCMODE = 3,
	O_APPEND = 02000, O_CLOEXEC = 02000000, F_SETFD = 2, F_GETFL = 3,
	FD_CLOEXEC = 1, F_DUPFD_CLOEXEC = 1030, AT_FDCWD = -100,
	AT_EMPTY_PATH = 0x1000, KCMP_FILE = 0, RLIMIT_STACK = 3, RLIMIT_NOFILE = 7,
	RLIMIT_AS = 9,
	SHUT_RD = 0, SHUT_WR = 1, OPEN_TREE_CLONE = 1, MOVE_MOUNT_F_EMPTY_PATH = 4, MS_RDONLY = 1,
	MS_NOSUID = 2, MS_NODEV = 4, MS_REMOUNT = 32, MS_BIND = 4096,
	MS_MOVE = 8192, PROT_READ_WRITE = 3, MAP_PRIVATE_ANONYMOUS = 0x22,
	AF_INET = 2, AF_VSOCK = 40, VMADDR_CID_HOST = 2, SOCK_STREAM = 1,
	SOCK_DGRAM = 2, SOCK_CLOEXEC = O_CLOEXEC, SIOCSIFFLAGS = 0x8914,
	IFF_UP = 1, LINUX_REBOOT_CMD_POWER_OFF = 0x4321fedc
};

#define PROGRAMS 1024		/* so many run at once, at most */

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

/* What must work, or there is no machine, or no program.  */
static long must (long result, const char *what)
{
	if (result < 0) {
		say ("machine: $: error %\n", (long) what, -result);
		call (exit_group, 126);
	}
	return result;
}

static void *room (unsigned long size)
{
	return (void *) must (call (mmap, 0, size, PROT_READ_WRITE,
				    MAP_PRIVATE_ANONYMOUS, -1, 0), "memory");
}

static void read_all (int fd, void *to, unsigned long n)
{
	while (n) {
		long k = must (call (read, fd, to, n) ?: -32, "the host is gone");
		to = (char *) to + k;
		n -= k;
	}
}

static void write_all (int fd, const void *from, unsigned long n)
{
	while (n) {
		long k = must (call (write, fd, from, n), "the host is gone");
		from = (const char *) from + k;
		n -= k;
	}
}

/* ---- The machine ---- */

static int call_host (int port)
{
	struct { unsigned short family, zero; unsigned port, cid, more; }
		a = { AF_VSOCK, 0, port, VMADDR_CID_HOST, 0 };
	int s = must (call (socket, AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0), "vsock");
	must (call (connect, s, &a, sizeof a), "no host");
	return s;
}

static void mount_at (const char *what, const char *where, const char *type,
		      long flags, const char *options)
{
	call (mkdirat, AT_FDCWD, where, 0755);
	must (call (mount, what, where, type, flags, options), where);
}

/* The packages: each line of TABLE names an image, and where it belongs
   (swmount does the same on a system).  Not where one is already; and of the
   PC's only those that the sandbox has, whose /sw is HAS.  */
static void mount_packages (const char *table, int has)
{
	static char lines[1 << 20];
	char from[4200], to[4200], *field[2];
	long n = 0, k, fd = call (openat, AT_FDCWD, table, 0);

	while (fd >= 0 && (k = call (read, fd, lines + n, sizeof lines - 1 - n)) > 0)
		n += k;
	call (close, fd);
	lines[n] = 0;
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
		if (*field[0] == '/' && (has < 0 || !call (faccessat, has, field[1] + 4, 0))
		    && !call (mkdirat, AT_FDCWD, TEXT (to, "/root$", L (field[1])), 0755))
			mount_at (TEXT (from, "/root$", L (field[0])), to,
				  "erofs", MS_RDONLY, "directio");
		if (!*s)
			break;
	}
}

/* Says which process number was the last one given: so the next one's is N + 1,
   if that is free.  Returns what it was.  */
static long number_last (long n)
{
	static int fd = -1;
	char was[20] = "", now[20];
	long last = 0;

	if (fd < 0)
		fd = must (call (openat, AT_FDCWD, "/proc/sys/kernel/ns_last_pid", O_RDWR | O_CLOEXEC),
			   "process numbers");
	call (pread64, fd, was, sizeof was, 0);
	for (const char *s = was; *s >= '0' && *s <= '9'; s++)
		last = last * 10 + *s - '0';
	TEXT (now, "%", n);
	must (call (pwrite64, fd, now, length (now), 0), "process numbers");
	return last;
}

static void make_machine (void)
{
	const long quiet = MS_NOSUID | MS_NODEV;
	const char elf[] = ":pc:M::\177ELF::/init:PF";
	char options[200];
	int files = call_host (PORT_FILES), s;

	/* Every ELF program is the PC's.  (P: we are told its first argument; F:
	   /init is found now, before there is another root.)  */
	mount_at ("binfmt_misc", "/programs", "binfmt_misc", 0, 0);
	s = must (call (openat, AT_FDCWD, "/programs/register", O_WRONLY), "binfmt_misc");
	must (call (write, s, elf, sizeof elf - 1), "binfmt_misc");
	call (close, s);

	TEXT (options, "trans=fd,rfdno=%,wfdno=%,version=9p2000.L,cache=none,"
	      "msize=131072,remotefifo,access=client,posixacl", files, files);
	mount_at ("host", "/root", "9p", 0, options);
	/* A build installs into /sw/.build (DESTDIR), and runs programs from
	   there.  */
	long build = call (open_tree, AT_FDCWD, "/root/sw/.build", OPEN_TREE_CLONE);
	int sw = call (openat, AT_FDCWD, "/root/sw", O_CLOEXEC);
	mount_at ("tmpfs", "/root/sw", "tmpfs", quiet, "mode=0755");
	mount_packages ("/root/var/sw/sysroot", -1);
	mount_packages ("/root/var/sw/inputs", sw);
	call (close, sw);
	if (build >= 0) {
		call (mkdirat, AT_FDCWD, "/root/sw/.build", 0755);
		must (call (move_mount, build, "", AT_FDCWD, "/root/sw/.build",
			    MOVE_MOUNT_F_EMPTY_PATH), "/sw/.build");
		call (close, build);
	}
	mount_at (0, "/root/sw", 0, MS_REMOUNT | MS_BIND | MS_RDONLY | quiet, 0);
	mount_at ("proc", "/root/proc", "proc", quiet, 0);
	mount_at ("sysfs", "/root/sys", "sysfs", quiet, 0);
	mount_at ("devtmpfs", "/root/dev", "devtmpfs", 0, 0);
	call (symlinkat, "/proc/self/fd", AT_FDCWD, "/root/dev/fd");
	call (symlinkat, "/proc/self/fd/0", AT_FDCWD, "/root/dev/stdin");
	call (symlinkat, "/proc/self/fd/1", AT_FDCWD, "/root/dev/stdout");
	call (symlinkat, "/proc/self/fd/2", AT_FDCWD, "/root/dev/stderr");
	mount_at ("devpts", "/root/dev/pts", "devpts", 0, "mode=0620,ptmxmode=0666");
	mount_at ("tmpfs", "/root/dev/shm", "tmpfs", quiet, "mode=1777");
	/* (It becomes the root as switch_root does it.)  */
	must (call (chdir, "/root"), "/root");
	must (call (mount, ".", "/", 0, MS_MOVE, 0), "the root");
	must (call (chroot, "."), "the root");
	call (chdir, "/");
	/* Process numbers are as on a PC, and those that programs here give to
	   what they start itself are not ones that the PC is likely to have: a
	   test that ends a process by its number may do so on the wrong side.  */
	s = must (call (openat, AT_FDCWD, "/proc/sys/kernel/pid_max", O_WRONLY), "process numbers");
	must (call (write, s, "4194304", 7), "process numbers");
	call (close, s);
	number_last (3000000);
	struct { char name[16]; short flags; char rest[22]; } lo = { "lo", IFF_UP, "" };
	s = call (socket, AF_INET, SOCK_DGRAM, 0);
	call (ioctl, s, SIOCSIFFLAGS, &lo);
	call (close, s);
}

/* ---- Programs ---- */

/* Those that run: the host's number, ours, and the open files whose position it
   wants to know at the end.  */
static struct program { uint32_t id; int pid, file[FILES]; } program[PROGRAMS];

/* In the child: the program instead of us.  */
static void become (struct run *r, int *file)
{
	const char *cwd = r->strings, *path = cwd + length (cwd) + 1;
	const char *s = path + length (path) + 1;
	const char **words = room ((r->arguments + r->variables + 2) * sizeof *words);
	const char **environment = words + r->arguments + 1;
	const struct { long handler, flags, restorer, mask; } ignore = { 1, 0, 0, 0 };
	const long stack[2] = { 8 << 20, -1 }, memory[2] = { 3l << 30, -1 };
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
	/* Arguments may have a quarter of the stack's limit, two megabytes as on
	   a PC: our own limit is a tenth of its.  */
	call (prlimit64, 0, RLIMIT_STACK, stack, 0);
	/* Of the four gigabytes that all have together a program gets three, if
	   it doesn't raise its limit: some tests ask until there is no more, and
	   when another program needs some just then, one of the two is killed.  */
	call (prlimit64, 0, RLIMIT_AS, memory, 0);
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
	write_all (control, &e, sizeof e);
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
		file[i] = call (openat, AT_FDCWD, TEXT (name, "/fd:%:%", r->id, i),
				r->file[i].flags & (O_ACCMODE | O_APPEND) | O_CLOEXEC);
		if (file[i] < 0)
			say ("machine: no open file % (error %)\n", r->file[i].number, -file[i]);
		if (r->file[i].position > 0)
			call (lseek, file[i], r->file[i].position, SEEK_SET);
	}
	/* It has its starter's number, by which the test knows it.  */
	long last = number_last (r->pid - 1), pid = call (clone, SIGCHLD, 0, 0, 0, 0);
	if (!pid)
		become (r, file);
	number_last (last);
	if (pid < 0)
		say ("machine: no new process (error %)\n", -pid, 0);
	p->id = r->id;
	p->pid = pid;
	for (uint32_t i = 0; i < FILES; i++) {
		p->file[i] = -1;
		if (i >= r->files || r->file[i].same >= 0)
			continue;
		/* A file that has a position we keep until the end.  Of a pipe
		   nothing may be left with us.  */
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

/* ---- A program of the PC's ---- */

/* What a program inherits, for the host.  COUNT strings begin at FIRST: its path
   and its arguments, and behind them VARIABLES, its environment, all one behind
   another as the kernel has laid them.  */
static struct run *inherited (const char *first, uint32_t count, const char **variables)
{
	static struct run r;
	static char cwd[4096];
	struct {
		uint32_t some[7];
		uint16_t mode, zero;
		uint64_t inode, more[11];
		uint32_t is[2], on[2];	/* a device; its file system's */
		uint64_t rest[14];
	} root, s;
	struct { long handler, flags, restorer, mask; } old;
	const uint64_t all = -1;
	const char *end = first;
	long pid = call (getpid), parent = call (getppid), flags;

	must (call (getcwd, cwd, sizeof cwd), "its directory");
	r.uid = call (geteuid);
	r.gid = call (getegid);
	call (umask, r.umask = call (umask, 0));
	call (rt_sigprocmask, SIG_SETMASK, &all, &r.blocked, 8);
	for (int i = 1; i < 32; i++)
		if (!call (rt_sigaction, i, 0, &old, 8) && old.handler == 1)
			r.ignored |= 1ul << (i - 1);
	call (statx, AT_FDCWD, "/", 0, 0x7ff, &root);
	for (int fd = 0; fd < NUMBERS && r.files < FILES; fd++) {
		uint32_t n = r.files;
		if ((flags = call (fcntl, fd, F_GETFL)) < 0)
			continue;
		r.file[n].number = fd;
		r.file[n].same = -1;
		for (uint32_t i = 0; i < n && r.file[n].same < 0; i++)
			if (!call (kcmp, pid, pid, KCMP_FILE, r.file[i].number, fd))
				r.file[n].same = i;
		r.file[n].kept = !call (kcmp, pid, parent, KCMP_FILE, fd, fd);
		r.file[n].flags = flags;
		r.file[n].position = call (lseek, fd, 0, SEEK_CUR);
		must (call (statx, fd, "", AT_EMPTY_PATH, 0x7ff, &s), "its open file");
		/* (Linux's 9P client has added 2 to the host's number.)  */
		r.file[n].which = s.on[0] == root.on[0] && s.on[1] == root.on[1] ? s.inode - 2 : CARRIED;
		r.files++;
	}
	r.arguments = count - 1;
	while (variables[r.variables])
		r.variables++;
	for (uint32_t i = 0; i < count + r.variables; i++)
		end += length (end) + 1;
	r.size = sizeof r + length (cwd) + 1 + (end - first);
	struct run *whole = room (r.size);
	memcpy (whole, &r, sizeof r);
	memcpy (whole->strings, cwd, length (cwd) + 1);
	memcpy (whole->strings + length (cwd) + 1, first, end - first);
	return whole;
}

/* One of the two streams of a carried file (struct frame), at our end.  */
struct stream {
	int fd;			/* -1: there is none, or it is over */
	bool waits;		/* even: for the host, to want something or to take what we have read */
	uint32_t size, done;	/* odd: of DATA, to be written */
	char *data;
};

static void send_frame (int host, uint32_t what, uint32_t i, const void *data, uint32_t size)
{
	write_all (host, &(struct frame) { what, i, size }, sizeof (struct frame));
	write_all (host, data, size);
}

/* Stream I is over; with the other one of its file, R's program has closed that,
   under all its numbers.  (Of a socket, only one half, as long as the other goes
   on.)  */
static void end_stream (struct run *r, struct stream *streams, uint32_t i)
{
	if (streams[i].fd < 0)
		return;
	call (shutdown, streams[i].fd, i % 2 ? SHUT_WR : SHUT_RD);
	streams[i].fd = -1;
	for (uint32_t n = 0; n < r->files && streams[i ^ 1].fd < 0; n++)
		if (n == i / 2 || r->file[n].same == (int) i / 2)
			call (close, r->file[n].number);
}

/* Stream I can be read, or written; or it is broken.  */
static void carry (int host, struct run *r, struct stream *streams, uint32_t i)
{
	struct stream *s = &streams[i];
	long n;

	if (i % 2 == 0) {
		n = call (read, s->fd, s->data, WINDOW);
		if (n > 0)
			send_frame (host, DATA, i, s->data, n);
		s->waits = true;
	} else {
		/* (A pipe that has room has it for 4096 bytes: this does not
		   wait.  With nothing to write, nobody reads any more.)  */
		n = s->size - s->done < 4096 ? s->size - s->done : 4096;
		n = n ? call (write, s->fd, s->data + s->done, n) : 0;
		if (n > 0 && (s->done += n) == s->size)
			send_frame (host, TAKEN, i, 0, 0);
	}
	if (n <= 0) {
		send_frame (host, OVER, i, 0, 0);
		end_stream (r, streams, i);
	}
}

/* R's program has ended, and so do we.  But if what it has started still writes
   in a carried file, a child of ours stays for that (the only one to return).
   */
static void end_as (struct run *r, struct stream *streams, const struct ended *e)
{
	const struct { long handler, flags, restorer, mask; } as_ever = { 0 };
	int signal = e->status & 127;
	uint64_t others = signal ? ~(1ul << (signal - 1)) : 0;
	bool more = false;

	for (uint32_t n = 0; n < r->files; n++) {
		int fd = r->file[n].number;
		more |= streams[2 * n + 1].fd >= 0;
		/* (What it has read.  But others here have the open file, too,
		   and may have read on.)  */
		if (e->position[n] >= 0 && call (lseek, fd, 0, SEEK_CUR) == r->file[n].position)
			call (lseek, fd, e->position[n], SEEK_SET);
	}
	if (more && !call (clone, SIGCHLD, 0, 0, 0, 0)) {
		for (uint32_t n = 0; n < r->files; n++) {
			end_stream (r, streams, 2 * n);
			if (r->file[n].which != CARRIED)
				call (close, r->file[n].number);
		}
		return;
	}
	if (signal) {
		call (rt_sigaction, signal, &as_ever, 0, 8);
		call (rt_sigprocmask, SIG_SETMASK, &others, 0, 8);
		call (kill, call (getpid), signal);
	}
	call (exit_group, e->status >> 8);
}

/* The program that the kernel would have started runs on the PC, and we are here
   in its place: we pass on the signals that come to us, carry what it reads and
   writes in those files that the machine alone has, and end as it ends.  */
static void bring_back (const char *first, uint32_t count, const char **variables)
{
	const struct { long handler, flags, restorer, mask; } ignore = { 1, 0, 0, 0 };
	const uint64_t all = -1;
	struct run *r = inherited (first, count, variables);
	struct stream *streams = room (2 * FILES * sizeof *streams);
	struct { int fd; short events, revents; } wait[2 * FILES + 2], *last = wait + 2 * FILES;
	struct { uint32_t signal, more[31]; } sent;
	struct frame f;
	struct ended e;
	long limit[2];
	bool ended = false;

	/* (We need some open files, too, when the program has none left.)  */
	call (prlimit64, 0, RLIMIT_NOFILE, 0, limit);
	limit[0] = limit[1];
	call (prlimit64, 0, RLIMIT_NOFILE, limit, 0);
	/* (That nobody reads what we carry the program learns from its own pipe,
	   not by a signal to us.)  */
	call (rt_sigaction, SIGPIPE, &ignore, 0, 8);
	for (uint32_t i = 0; i < 2 * FILES; i++) {
		uint32_t n = i / 2;
		streams[i].fd = -1;
		if (n >= r->files || r->file[n].same >= 0 || r->file[n].which != CARRIED
		    || (r->file[n].flags & O_ACCMODE) == (i % 2 ? O_RDONLY : O_WRONLY))
			continue;
		streams[i].fd = r->file[n].number;
		streams[i].waits = i % 2 == 0;
		streams[i].data = room (WINDOW);
	}
	last[0].fd = call_host (PORT_BACK);
	last[1].fd = call (signalfd4, -1, &all, 8, O_CLOEXEC);
	last[0].events = last[1].events = POLLIN;
	write_all (last[0].fd, r, r->size);
	for (;;) {
		bool any = false;
		for (uint32_t i = 0; i < 2 * FILES; i++) {
			struct stream *s = &streams[i];
			wait[i].fd = s->waits ? -1 : s->fd;
			wait[i].events = i % 2 == 0 ? POLLIN : s->done < s->size ? POLLOUT : 0;
			any |= s->fd >= 0;
		}
		if (ended && !any)
			call (exit_group, 0);
		must (call (ppoll, wait, 2 * FILES + 2, 0, 0, 8), "waiting");
		for (uint32_t i = 0; i < 2 * FILES; i++)
			if (wait[i].fd >= 0 && wait[i].revents)
				carry (last[0].fd, r, streams, i);
		if (last[1].revents) {
			call (read, last[1].fd, &sent, sizeof sent);
			send_frame (last[0].fd, SIGNAL, sent.signal, 0, 0);
		}
		if (!last[0].revents)
			continue;
		read_all (last[0].fd, &f, sizeof f);
		struct stream *s = &streams[f.i];
		if (f.what == DATA) {
			read_all (last[0].fd, s->data, f.size);
			s->size = f.size;
			s->done = 0;
		} else if (f.what == TAKEN)
			s->waits = false;
		else if (f.what == OVER)
			end_stream (r, streams, f.i);
		else if (f.what == SIGNAL)
			call (kill, call (getppid), f.i);
		else if (f.what == ENDED) {
			read_all (last[0].fd, &e, sizeof e);
			end_as (r, streams, &e);
			ended = true;
		}
	}
}

/* On the stack: how many arguments there are, and the arguments.  In a program's
   place we have its path, and its own; the machine's first program has none but
   its name.  */
void _start (long *stack)
{
	const uint64_t child = 1 << (SIGCHLD - 1), all = -1;
	struct { int fd; short events, revents; } wait[2];
	char ignored[128];
	int control, status;
	long pid, size = 0;
	struct run *r;

	if (stack[0] > 1)
		bring_back ((const char *) stack[2], stack[0] - 1,
			    (const char **) stack + stack[0] + 2);
	/* (The console is ours alone.)  */
	for (int i = 0; i < 3; i++)
		call (fcntl, i, F_SETFD, FD_CLOEXEC);
	make_machine ();
	/* Number 1 only waits, for all whose parents have ended.  The programs'
	   parent is another: some end when they find 1 there, as if theirs were
	   gone (curl's test servers).  */
	pid = must (call (clone, SIGCHLD, 0, 0, 0, 0), "a second process");
	if (pid) {
		while (call (wait4, -1, 0, 0, 0) != pid)
			;
		call (reboot, 0xfee1dead, 672274793, LINUX_REBOOT_CMD_POWER_OFF);
	}
	call (setsid);
	call (rt_sigprocmask, SIG_BLOCK, &all, 0, 8);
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
		/* (One place for all: a memory of WebAssembly never shrinks, and
		   each program begins with a copy of ours.)  */
		if (t.size > size)
			r = room (size = 2 * t.size);
		memcpy (r, &t, sizeof t);
		read_all (control, (char *) r + sizeof t, t.size - sizeof t);
		start (control, r);
	}
}
