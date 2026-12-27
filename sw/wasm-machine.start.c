/* wasm-machine.start.c: hands a program of the world, which this PC can't run,
   to the machine that runs beside (wasm-machine.mjs), and ends as it ends.  Two
   names:
     wasm-binfmt PATH ARGV0 [ARG...]
	So the kernel calls it for each such program (binfmt_misc, flag P).
     wasm-wait COMMAND [ARG...]
	Waits until the first one is started, and then becomes COMMAND, the
	machine: most builds start none.  An empty line on its standard output
	says that it waits.  The socket is COMMAND's file 3.
   A static program: what a test sets for the world's libraries
   (LD_LIBRARY_PATH) is not for this one.  But this PC's programs that the test
   runs, its shell first, look at it as well.  Where they find what they can't
   load, the test says it to the world's programs alone, as
   WASM_LD_LIBRARY_PATH or WASM_LD_PRELOAD.  */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <linux/kcmp.h>
#include "wasm-machine.h"

/* (An abstract name: it belongs to the sandbox's network namespace, and there
   is no file to clean up.)  */
static const struct sockaddr_un place = { AF_UNIX, "\0fluffy-machine" };

static void die (const char *what)
{
	fprintf (stderr, "wasm-binfmt: %s: %s\n", what, strerror (errno));
	exit (126);
}

static int wait_and_become (char **command)
{
	int s = socket (AF_UNIX, SOCK_STREAM, 0);
	struct pollfd p = { s, POLLIN };

	/* The phase's shell ends, and the machine with it.  */
	prctl (PR_SET_PDEATHSIG, SIGKILL);
	if (bind (s, (struct sockaddr *) &place, sizeof place) || listen (s, 1000))
		die ("no socket");
	puts ("");	/* (Who has read this line may start programs.)  */
	fflush (stdout);
	while (poll (&p, 1, -1) < 1)
		;
	dup2 (s, 3);
	execv (command[0], command);
	die (command[0]);
	return 126;
}

/* All of BUF through S, the first byte with the open files.  */
static void send_all (int s, const char *buf, size_t size, const int *files, int n)
{
	size_t length = n * sizeof (int);
	union {
		struct cmsghdr h;
		char room[CMSG_SPACE (FILES * sizeof (int))];
	} c = { .h = { CMSG_LEN (length), SOL_SOCKET, SCM_RIGHTS } };
	struct iovec v = { (char *) buf, size };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1,
			    .msg_control = n ? &c : NULL,
			    .msg_controllen = n ? CMSG_SPACE (length) : 0 };

	memcpy (CMSG_DATA (&c.h), files, length);
	while (v.iov_len) {
		ssize_t k = sendmsg (s, &m, MSG_NOSIGNAL);
		/* (Open files that all of this user's programs have on their way
		   count against our limit: `ulimit -n 7'.  They arrive soon.)  */
		if (k < 0 && errno == ETOOMANYREFS && poll (NULL, 0, 1) == 0)
			continue;
		if (k < 0)
			die ("the machine does not listen");
		v.iov_base = (char *) v.iov_base + k;
		v.iov_len -= k;
		m.msg_control = NULL;
		m.msg_controllen = 0;
	}
}

int main (int argc, char **argv)
{
	if (strstr (argv[0], "wasm-wait"))
		return wait_and_become (argv + 1);
	if (argc < 3)
		return 126;

	/* What the program inherits.  */
	struct run *r = calloc (1, sizeof *r);
	int files[FILES], s = socket (AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	char *cwd = getcwd (NULL, 0), *end;
	size_t size = sizeof *r;

	if (!cwd)
		die ("its directory is gone");
	r->pid = getpid ();
	r->uid = geteuid ();
	r->gid = getegid ();
	umask (r->umask = umask (0));
	for (int i = 1; i < 32; i++) {
		struct sigaction a;
		if (!sigaction (i, NULL, &a) && a.sa_handler == SIG_IGN)
			r->ignored |= 1ull << (i - 1);
	}
	sigset_t all, blocked;
	sigfillset (&all);
	sigprocmask (SIG_SETMASK, &all, &blocked);
	for (int i = 1; i < 65; i++)
		if (sigismember (&blocked, i) == 1)
			r->blocked |= 1ull << (i - 1);
	for (int fd = 0; fd < NUMBERS && r->files < FILES; fd++) {
		int flags = fcntl (fd, F_GETFL), n = r->files, same = -1;
		if (flags == -1 || fd == s)
			continue;
		for (int i = 0; i < n && same < 0; i++)
			if (syscall (SYS_kcmp, getpid (), getpid (), KCMP_FILE, files[i], fd) == 0)
				same = i;
		files[n] = fd;
		r->file[n].number = fd;
		r->file[n].same = same;
		r->file[n].flags = flags;
		r->file[n].position = lseek (fd, 0, SEEK_CUR);
		r->files++;
	}

	/* Its strings.  (LD_NAME is what WASM_LD_NAME says.  That stays beside
	   it: so wasm-machine.host.c knows that LD_NAME is not for a program of
	   this PC's which this one starts.)  */
	for (int i = 0; environ[i]; i++) {
		char name[100], *value = strchr (environ[i], '=');
		if (strncmp (environ[i], "WASM_LD_", 8) || !value || value - environ[i] >= 100)
			continue;
		snprintf (name, value - environ[i] - 4, "%s", environ[i] + 5);
		setenv (name, value + 1, 1);
	}
	r->arguments = argc - 2;
	while (environ[r->variables])
		r->variables++;
	size += strlen (cwd) + 1 + strlen (argv[1]) + 1;
	for (int i = 2; i < argc; i++)
		size += strlen (argv[i]) + 1;
	for (char **e = environ; *e; e++)
		size += strlen (*e) + 1;
	r = realloc (r, size);
	r->size = size;
	end = stpcpy (stpcpy (r->strings, cwd) + 1, argv[1]) + 1;
	for (int i = 2; i < argc; i++)
		end = stpcpy (end, argv[i]) + 1;
	for (char **e = environ; *e; e++)
		end = stpcpy (end, *e) + 1;

	if (connect (s, (struct sockaddr *) &place, sizeof place))
		die ("no machine");
	send_all (s, (char *) r, size, files, r->files);
	/* The files are the program's now: a pipe ends when it closes it, not
	   when we end.  */
	for (unsigned i = 0; i < r->files; i++)
		close (files[i]);

	/* Signals go to it, until it has ended.  */
	int signals = signalfd (-1, &all, SFD_CLOEXEC), status;
	struct pollfd p[] = { { s, POLLIN }, { signals, POLLIN } };
	for (;;) {
		struct signalfd_siginfo i;
		poll (p, 2, -1);
		if (p[0].revents) {
			if (read (s, &status, sizeof status) != sizeof status)
				return 126;	/* the machine is gone: it has said why */
			break;
		}
		if (read (signals, &i, sizeof i) == sizeof i
		    && write (s, &i.ssi_signo, sizeof (uint32_t)) < 0)
			return 126;
	}
	if (WIFSIGNALED (status)) {
		setrlimit (RLIMIT_CORE, &(struct rlimit) { 0, 0 });
		signal (WTERMSIG (status), SIG_DFL);
		sigdelset (&all, WTERMSIG (status));
		sigprocmask (SIG_SETMASK, &all, NULL);
		raise (WTERMSIG (status));
	}
	return WEXITSTATUS (status);
}
