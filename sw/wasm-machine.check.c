/* wasm-machine.check.c: does to files what its arguments say, one after the
   other.  Compiled for this PC and for the world: whoever does it, the files
   have to come out the same (sw/wasm-machine, CHECK).  FD is a number of one
   digit.
     cFD=FILE oFD=FILE aFD=FILE	open it: made or emptied; as it is; to append
     dFD=FD	the same open file by another number, the first
     wFD=TEXT pFD=OFFSET:TEXT	write, pwrite
     sFD=OFFSET eFD=OFFSET	go there, from the beginning or the end
     tFD=SIZE	cut it off, or make it longer
     AFD BFD	all writes go to its end from now on; no longer
     fFD	how large it is, to standard output
     l	the numbers of all our open files, to standard output
     rFD=COUNT	so many bytes of it, to standard output
     |	a pipe, which 3 reads and 4 writes, if they are free
     z =SECONDS	nothing, for so long
     x PROGRAM ARG... ;	another program does this, with our open files
     kCOUNT PROGRAM ARG... ;	so many do, one after the other, each killed some
				moments after its start, from none to 10 ms
   The world has no C library yet, so it is system calls alone.  */
#ifdef __wasm__
extern long linux_syscall (long nr, long a, long b, long c, long d, long e, long f)
	__attribute__ ((import_module ("linux"), import_name ("syscall")));
# define syscall(nr, a, b, c, d) \
	linux_syscall (nr, (long) (a), (long) (b), (long) (c), (long) (d), 0, 0)
/* (arm64's numbers.)  */
enum {
	SYS_dup3 = 24, SYS_fcntl = 25, SYS_ftruncate = 46, SYS_openat = 56,
	SYS_close = 57, SYS_pipe2 = 59, SYS_lseek = 62, SYS_read = 63, SYS_write = 64,
	SYS_pwrite64 = 68, SYS_fstat = 80, SYS_exit_group = 94, SYS_nanosleep = 101,
	SYS_kill = 129, SYS_clone = 220, SYS_execve = 221, SYS_wait4 = 260
};
enum { SIZE_AT = 48 };	/* st_size in struct stat */
#else
# include <sys/syscall.h>
# include <unistd.h>
enum { SIZE_AT = 48 };
#endif
enum {
	RDWR = 2, CREAT = 0100, TRUNC = 01000, APPEND = 02000, GETFD = 1, SETFL = 4,
	HERE = -100, SIGKILL_ = 9, SIGCHLD_ = 17
};

static long number (const char **s)
{
	long n = 0, minus = **s == '-';
	for (*s += minus; **s >= '0' && **s <= '9'; ++*s)
		n = 10 * n + **s - '0';
	return minus ? -n : n;
}

static long length (const char *s)
{
	long n = 0;
	while (s[n])
		n++;
	return n;
}

static void say_number (long n)
{
	char bytes[32], *digit = bytes + 32;

	*--digit = '\n';
	do
		*--digit = '0' + n % 10;
	while (n /= 10);
	syscall (SYS_write, 1, digit, bytes + 32 - digit, 0);
}

/* What fails says so by its argument, and the rest is done all the same.  */
static void act (const char *what)
{
	char bytes[256];
	int fd = what[1] - '0';
	const char *s = what + 3;
	long r = 0, n;

	switch (what[0]) {
	case 'c': case 'o': case 'a':
		n = RDWR | (*what == 'c' ? CREAT | TRUNC : *what == 'a' ? APPEND : 0);
		r = syscall (SYS_openat, HERE, s, n, 0644);
		if (r >= 0 && r != fd) {
			n = r;
			r = syscall (SYS_dup3, n, fd, 0, 0);
			syscall (SYS_close, n, 0, 0, 0);
		}
		break;
	case 'd': r = syscall (SYS_dup3, number (&s), fd, 0, 0); break;
	case '|': r = syscall (SYS_pipe2, bytes, 0, 0, 0); break;
	case 'z': r = syscall (SYS_nanosleep, &(long[2]) { number (&s) }, 0, 0, 0); break;
	case 'w': r = syscall (SYS_write, fd, s, length (s), 0); break;
	case 'p': n = number (&s); r = syscall (SYS_pwrite64, fd, s + 1, length (s + 1), n); break;
	case 's': r = syscall (SYS_lseek, fd, number (&s), 0, 0); break;
	case 'e': r = syscall (SYS_lseek, fd, number (&s), 2, 0); break;
	case 't': r = syscall (SYS_ftruncate, fd, number (&s), 0, 0); break;
	case 'A': r = syscall (SYS_fcntl, fd, SETFL, RDWR | APPEND, 0); break;
	case 'B': r = syscall (SYS_fcntl, fd, SETFL, RDWR, 0); break;
	case 'f':
		r = syscall (SYS_fstat, fd, bytes, 0, 0);
		say_number (*(long *) (bytes + SIZE_AT));
		break;
	case 'l':
		for (n = 0; n < 1024; n++)
			if (syscall (SYS_fcntl, n, GETFD, 0, 0) >= 0)
				say_number (n);
		break;
	case 'r':
		n = number (&s);
		r = syscall (SYS_read, fd, bytes, n < 256 ? n : 256, 0);
		syscall (SYS_write, 1, bytes, r > 0 ? r : 0, 0);
	}
	if (r < 0) {
		syscall (SYS_write, 1, "failed: ", 8, 0);
		syscall (SYS_write, 1, what, length (what), 0);
		syscall (SYS_write, 1, "\n", 1, 0);
	}
}

static int act_all (int n, char **what)
{
	char *none = 0;

	for (int i = 1; i < n; i++) {
		if (what[i][0] != 'k' && (what[i][0] != 'x' || what[i][1])) {
			act (what[i]);
			continue;
		}
		const char *s = what[i] + 1;
		long kills = number (&s);
		char **program = what + i + 1;
		while (what[i][0] != ';')
			i++;
		what[i] = 0;
		for (long k = 0; k < kills || !k; k++) {
#ifdef __wasm__
			long pid = syscall (SYS_clone, SIGCHLD_, 0, 0, 0);
#else
			long pid = fork ();
#endif
			if (!pid) {
				syscall (SYS_execve, program[0], program, &none, 0);
				syscall (SYS_exit_group, 127, 0, 0, 0);
			}
			if (kills) {
				syscall (SYS_nanosleep, &((long[2]) { 0, 10000000 / kills * k }), 0, 0, 0);
				syscall (SYS_kill, pid, SIGKILL_, 0, 0);
			}
			syscall (SYS_wait4, pid, 0, 0, 0);
		}
	}
	return 0;
}

#ifdef __wasm__
void _start (long *stack)
{
	syscall (SYS_exit_group, act_all (stack[0], (char **) stack + 1), 0, 0, 0);
}
#else
int main (int argc, char **argv)
{
	return act_all (argc, argv);
}
#endif
