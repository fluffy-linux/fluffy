/* wasm-machine.host.c: this PC's half of the machine that runs programs of the
   world beside a build or a test (wasm-machine.mjs loads it into Node; a
   program's start is wasm-machine.start.c's, the machine's half
   wasm-machine.init.c).
     1. It serves the files that this process sees, the sandbox's, to the
        machine: 9P2000.L, as Linux's client speaks it (Linux, net/9p and
        fs/9p).  Each request is a system call or two on the real file: no
        cache, no rules of its own.
     2. It takes programs from their starters, and their open files with them.
        The machine finds those as /fd:ID:I.  A pipe, a terminal or a socket is
        a FIFO there, of which each read () and write () comes here (the option
        remotefifo): so nobody reads more than the program does, and what is
        written stands in the right order.
     3. It starts the programs of this PC that the world's programs start.
   What can't be done at once waits in a list, never the thread, on which the
   machine itself runs.
   All of it on Node's one thread.  wasm-machine.mjs only carries bytes: to our
   function take () what the machine sends, and from us what we give to the one
   that attach () was given.  */
#define _GNU_SOURCE
#define NAPI_VERSION 8
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/timerfd.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>
#include <node_api.h>
#include <uv.h>
#include "wasm-machine.h"

#define MSIZE (128 * 1024)	/* the largest message */
#define LATER -1000		/* no answer yet */

/* The requests' types; an answer's is one more.  */
enum {
	Rlerror = 7, Tstatfs = 8, Tlopen = 12, Tlcreate = 14, Tsymlink = 16,
	Tmknod = 18, Treadlink = 22, Tgetattr = 24, Tsetattr = 26,
	Txattrwalk = 30, Txattrcreate = 32, Treaddir = 40, Tfsync = 50,
	Tlock = 52, Tgetlock = 54, Tlink = 70, Tmkdir = 72, Trenameat = 74,
	Tunlinkat = 76, Tversion = 100, Tattach = 104, Tflush = 108,
	Twalk = 110, Tread = 116, Twrite = 118, Tclunk = 120
};

/* ---- What there is ---- */

/* Whatever we wait for begins with what is to be done when it is ready.  */
typedef void ready (void *whose);

/* A program that was started, until it has ended.  */
struct start {
	ready *ready;
	struct start *next;
	int socket;			/* its starter's */
	struct run *run;		/* what it sent, HAVE bytes of it */
	size_t have;
	bool told, ended;		/* the machine knows it; its program */
	int users;			/* so many files here are its */
	int fds, fd[FILES];		/* its open files, -1: given away; */
	int path[FILES];		/* their places, O_PATH */
	int64_t next_byte[FILES];	/* next_byte (), below */
};
static struct start *starts;
static uint32_t last_id;

/* What the machine's kernel has a number for (a fid): a file, by its place and,
   once opened, by its open file.  */
struct file {
	int path, io;			/* O_PATH; -1 */
	int64_t next_byte;		/* next_byte (), below; where a directory stands */
	int64_t told;			/* how large it is, if the machine has just asked; or -1 */
	bool fifo;			/* others are at its other end */
	uint32_t start, index;		/* START's file INDEX (0: none) */
	/* Or an extended attribute's value, SIZE bytes: read, or to be written
	   as NAME with FLAGS.  */
	char *attribute, *name;
	size_t size;
	int flags;
};
static struct file **files;
static uint32_t files_room;

/* A request that waits: for a pipe to have something, or room, or somebody at
   its other end.  */
struct later {
	ready *ready;
	struct later *next;
	int fd;				/* a number of its own for the open file; -1: a FIFO that has no reader yet */
	uint16_t tag;
	uint8_t type;
	uint32_t file, count, done;
	int flags;
	uint8_t data[];
};
static struct later *laters;

static int epoll;			/* one list of all that we wait for */
static ready greet, look_again;
static struct { ready *ready; int fd; }
	starters = { greet, -1 },	/* the socket on which they call */
	moments = { look_again, -1 };	/* some milliseconds */
static bool there;			/* the machine is, and takes programs */
static int unwanted;			/* so many pipes of the machine a program of this PC's has, that nobody has read from yet: want () */
static void want (int fd), look_for_readers (void);

static napi_env env;
static napi_async_context context;
static napi_ref sender;

/* DATA to the machine, on the connection TO: one of the two that there are
   once, or that of a program of this PC's.  */
enum { TO_FILES, TO_CONTROL, TO_BACK };
static void send_to (uint32_t to, const void *data, size_t size)
{
	napi_handle_scope scope;
	napi_value f, global, a[2];

	napi_open_handle_scope (env, &scope);
	napi_get_reference_value (env, sender, &f);
	napi_get_global (env, &global);
	napi_create_uint32 (env, to, &a[0]);
	napi_create_buffer_copy (env, size, data, NULL, &a[1]);
	napi_call_function (env, global, f, 2, a, NULL);
	napi_close_handle_scope (env, scope);
}

/* ---- Messages ---- */

static const uint8_t *in, *in_end;	/* the request that is read */
static uint8_t *out;			/* the answer that is written */

static uint64_t get (int bytes)
{
	uint64_t v = 0;
	if (in + bytes <= in_end)
		memcpy (&v, in, bytes);
	in += bytes;
	return v;
}

static void put (uint64_t v, int bytes)
{
	memcpy (out, &v, bytes);
	out += bytes;
}

/* A string into BUF.  */
static char *get_string (char buf[PATH_MAX])
{
	size_t n = get (2);
	if (n >= PATH_MAX || in + n > in_end)
		n = 0;
	memcpy (buf, in, n);
	buf[n] = 0;
	in += n;
	return buf;
}

static void put_string (const char *s, size_t n)
{
	put (n, 2);
	memcpy (out, s, n);
	out += n;
}

/* A file's number for the machine, which sees one file system where here are
   several.  In the one of our directory, the build's, it is there what it is
   here.  (Linux's client adds 2.)  */
static uint64_t number (dev_t dev, ino_t ino)
{
	static dev_t seen[1000];
	static uint64_t n;
	uint64_t i = 0;
	struct stat s;

	if (!n && !stat (".", &s))
		seen[n++] = s.st_dev;
	while (i < n && seen[i] != dev)
		i++;
	if (i == n && n < 999)
		seen[n++] = dev;
	return (ino ^ i << 48) - 2;
}

static void put_qid (const struct stat *s)
{
	put (S_ISDIR (s->st_mode) ? 0x80 : S_ISLNK (s->st_mode) ? 2 : 0, 1);
	put ((s->st_ctim.tv_sec * 1000000000ull + s->st_ctim.tv_nsec) ^ s->st_size << 20 | 1, 4);
	put (number (s->st_dev, s->st_ino), 8);
}

/* ---- Files ---- */

/* The name by which the kernel lets us open FD's file once more, or change it
   by what takes only names.  */
static const char *by_number (int fd)
{
	static char name[2][40];
	static int turn;
	turn ^= 1;
	snprintf (name[turn], sizeof name[0], "/proc/self/fd/%d", fd);
	return name[turn];
}

static struct file *file (uint32_t n)
{
	return n < files_room ? files[n] : NULL;
}

static struct start *start_of (uint32_t id)
{
	struct start *s = starts;
	while (s && !(s->told && s->run->id == id))
		s = s->next;
	return s;
}

/* S is no more, once its program has ended and nobody has a file of its: what
   that has started may go on, with the same files, and the machine looks them
   up by their names.  */
static void drop_start (struct start *s)
{
	struct start **p = &starts;

	if (!s->ended || s->users)
		return;
	while (*p != s)
		p = &(*p)->next;
	*p = s->next;
	for (int i = 0; s->told && i < s->fds; i++)
		close (s->path[i]);
	free (s->run);
	free (s);
}

static void forget (uint32_t n)
{
	struct file *f = file (n);
	struct start *s = f && f->start ? start_of (f->start) : NULL;
	if (!f)
		return;
	if (s) {
		s->users--;
		drop_start (s);
	}
	close (f->path);
	if (f->io >= 0)
		close (f->io);
	free (f->attribute);
	free (f->name);
	free (f);
	files[n] = NULL;
}

/* The file at PATH (ours now) gets the number N.  */
static struct file *remember (uint32_t n, int path)
{
	if (n >= files_room) {
		uint32_t room = n + 1000;
		files = realloc (files, room * sizeof *files);
		memset (files + files_room, 0, (room - files_room) * sizeof *files);
		files_room = room;
	}
	forget (n);
	struct file *f = files[n] = calloc (1, sizeof *f);
	f->path = path;
	f->io = f->told = -1;
	return f;
}

/* At the other end of F, with the attributes S, is somebody else, who may keep
   us waiting: a FIFO; or, of the files that a program was given, also a socket
   or a terminal.  (/dev/null and its like the machine has itself.)  */
static bool is_fifo (const struct file *f, const struct stat *s)
{
	if (f->start && S_ISCHR (s->st_mode))
		return major (s->st_rdev) != 1;
	return S_ISFIFO (s->st_mode) || (f->start && S_ISSOCK (s->st_mode));
}

/* Reading and writing a FIFO: what is possible now, or -EAGAIN.  (Its open file
   is also others': so no O_NONBLOCK for it.)  */
static ssize_t move (int fd, void *data, size_t count, bool writing)
{
	struct iovec v = { data, count };
	ssize_t n;

	if (writing)
		n = pwritev2 (fd, &v, 1, -1, RWF_NOWAIT);
	else
		n = preadv2 (fd, &v, 1, -1, RWF_NOWAIT);
	if (n < 0 && errno == EOPNOTSUPP) {
		struct pollfd p = { fd, writing ? POLLOUT : POLLIN };
		if (poll (&p, 1, 0) < 1)
			return -EAGAIN;
		/* (A pipe that has room has it for 4096 bytes.  A write of more
		   would wait, and the whole machine with it, and whoever is to
		   read there.)  */
		if (writing && count > 4096)
			count = 4096;
		n = writing ? write (fd, data, count) : read (fd, data, count);
	}
	return n < 0 ? -errno : n;
}

/* ---- Requests that wait ---- */

/* When one of EVENTS is at FD, WHOSE is ready.  */
static void watch (int fd, uint32_t events, void *whose)
{
	struct epoll_event e = { events, { .ptr = whose } };
	epoll_ctl (epoll, EPOLL_CTL_ADD, fd, &e);
}

/* Does what L asks for, if that is possible by now: its answer at OUT, and 0 or
   the error; else LATER.  */
static int attempt (struct later *l)
{
	struct file *f = file (l->file);
	int wait = l->flags & O_NONBLOCK ? -EAGAIN : LATER;
	struct pollfd p = { l->fd, POLLIN };
	ssize_t n;

	if (!f)
		return -EBADF;
	if (l->type == Tlopen) {
		struct stat s;
		f->io = open (by_number (f->path), l->flags | O_NONBLOCK);
		if (f->io < 0)
			return errno == ENXIO && wait == LATER ? LATER : -errno;
		fcntl (f->io, F_SETFL, l->flags);
		fstat (f->io, &s);
		put_qid (&s);
		put (0, 4);
		return 0;
	}
	if (l->type == Tread) {
		n = move (l->fd, out + 4, l->count, false);
		/* (At the end; or nobody has come yet to write in this FIFO of
		   the tree, for whom its open () would have waited.)  */
		if (n == 0 && wait == LATER && !f->start && !poll (&p, 1, 0))
			return LATER;
		if (n < 0)
			return n == -EAGAIN ? wait : n;
		put (n, 4);
		out += n;
		return 0;
	}
	while (l->done < l->count) {
		n = move (l->fd, l->data + l->done, l->count - l->done, true);
		if (n == -EAGAIN && (wait == LATER || !l->done))
			return wait;
		if (n < 0 && !l->done)
			return n;
		if (n <= 0)
			break;
		l->done += n;
	}
	put (l->done, 4);
	return 0;
}

/* The answer to a request, which begins at FROM: what stands from there + 7 to
   OUT, or the error.  */
static void finish (uint8_t *from, uint8_t type, uint16_t tag, int error)
{
	if (error) {
		type = Rlerror - 1;
		out = from + 7;
		put (-error, 4);
	}
	uint32_t size = out - from;
	memcpy (from, &size, 4);
	from[4] = type + 1;
	memcpy (from + 5, &tag, 2);
}

/* L waits no longer.  */
static void leave (struct later *l)
{
	struct later **p = &laters;
	while (*p != l)
		p = &(*p)->next;
	*p = l->next;
	if (l->fd >= 0) {
		epoll_ctl (epoll, EPOLL_CTL_DEL, l->fd, NULL);
		close (l->fd);
	}
	free (l);
}

/* A look at a request that waits: its file is ready, or some time has passed.
   */
static void look (void *whose)
{
	struct later *l = whose;
	static uint8_t reply[MSIZE];
	int e;

	out = reply + 7;
	e = attempt (l);
	if (e == LATER)
		return;
	finish (reply, l->type, l->tag, e);
	leave (l);
	send_to (TO_FILES, reply, out - reply);
}

/* For what nothing tells us we look every five milliseconds.  */
static void soon (void)
{
	struct itimerspec t = { { 0, 5000000 }, { 0, 5000000 } };
	timerfd_settime (moments.fd, 0, &t, NULL);
}

/* Some time has passed: the FIFOs that had no reader, the pipes that nobody has
   read from.  */
static void look_again (void *whose)
{
	struct later *l, *next;
	uint64_t times;
	bool any = false;

	(void) whose;
	if (read (moments.fd, &times, sizeof times) < 0)
		return;
	for (l = laters; l; l = next) {
		next = l->next;
		if (l->fd < 0) {
			any = true;
			look (l);
		}
	}
	if (unwanted)
		look_for_readers ();
	if (!any && !unwanted)
		timerfd_settime (moments.fd, 0, &(struct itimerspec) { 0 }, NULL);
}

/* A request for the FIFO that is number N, open as FD or to be opened with
   FLAGS: done at once, or it waits, if the program does.  */
static int fifo (uint8_t type, uint16_t tag, uint32_t n, int fd, int flags,
		 const uint8_t *data, uint32_t count)
{
	struct later *l = calloc (1, sizeof *l + (data ? count : 0));
	int e;

	*l = (struct later) { .ready = look, .fd = fd, .tag = tag, .type = type,
			      .file = n, .count = count,
			      .flags = fd < 0 ? flags : fcntl (fd, F_GETFL) };
	if (data)
		memcpy (l->data, data, count);
	e = attempt (l);
	if (e != LATER) {
		free (l);
		return e;
	}
	l->next = laters;
	laters = l;
	if (fd < 0)
		soon ();	/* (Nothing tells when a FIFO gets its reader.)  */
	else {
		if (unwanted && type == Tread)
			want (fd);
		l->fd = fcntl (fd, F_DUPFD_CLOEXEC, 0);
		watch (l->fd, type == Tread ? EPOLLIN : EPOLLOUT, l);
	}
	return LATER;
}

/* ---- 9P ---- */

/* The file FD (ours now) becomes number N, and its qid the answer.  */
static int found (uint32_t n, int fd)
{
	struct stat s;
	if (fd < 0)
		return -errno;
	remember (n, fd);
	fstat (fd, &s);
	put_qid (&s);
	return 0;
}

/* The place of NAME in the directory AT, O_PATH; or, in the root, a program's
   open file by its name there.  */
static int walk_one (int at, const char *name, uint32_t *id, uint32_t *index)
{
	int end = 0;

	if (sscanf (name, FILE_NAME "%n", id, index, &end) == 2 && !name[end]) {
		struct start *s = start_of (*id);
		if (s && *index < s->run->files)
			return fcntl (s->path[*index], F_DUPFD_CLOEXEC, 0);
	}
	*id = 0;
	return openat (at, name, O_PATH | O_NOFOLLOW | O_CLOEXEC);
}

static int walk (void)
{
	struct file *f = file (get (4));
	uint32_t n = get (4), names = get (2), id = 0, index = 0;
	uint8_t *count = out;
	char name[PATH_MAX];
	struct stat s;

	if (!f)
		return -EBADF;
	id = f->start;
	index = f->index;
	int at = fcntl (f->path, F_DUPFD_CLOEXEC, 0);
	put (0, 2);
	for (uint32_t i = 0; i < names; i++) {
		int next = walk_one (at, get_string (name), &id, &index);
		if (next < 0) {
			next = errno;
			close (at);
			return i ? 0 : -next;
		}
		close (at);
		at = next;
		fstat (at, &s);
		put_qid (&s);
		count[0] = i + 1;
	}
	/* (In this order: N may be the last file of this start.)  */
	struct start *given = id ? start_of (id) : NULL;
	if (given)
		given->users++;
	f = remember (n, at);
	f->start = id;
	f->index = index;
	return 0;
}

static int open_file (uint32_t n, uint16_t tag)
{
	struct file *f = file (n);
	int flags = get (4) & ~(O_CREAT | O_EXCL | O_NOFOLLOW | O_DIRECT) | O_CLOEXEC | O_NOCTTY;
	struct start *given;
	struct stat s;

	if (!f)
		return -EBADF;
	fstat (f->path, &s);
	f->fifo = is_fifo (f, &s);
	given = f->start ? start_of (f->start) : NULL;
	if (given && given->fd[f->index] >= 0) {
		/* The very open file that the starter had: with its position,
		   and a pipe's end that nobody else holds from now on.  (An
		   ordinary file's we keep, for the position at the end.)  */
		f->io = f->fifo ? given->fd[f->index] : fcntl (given->fd[f->index], F_DUPFD_CLOEXEC, 0);
		if (f->fifo)
			given->fd[f->index] = -1;
	} else if (S_ISFIFO (s.st_mode))
		return fifo (Tlopen, tag, n, -1, flags, NULL, 0);
	else
		f->io = open (by_number (f->path), flags);
	if (f->io < 0)
		return -errno;
	fstat (f->io, &s);
	put_qid (&s);
	put (0, 4);
	return 0;
}

static int create (uint32_t n)
{
	struct file *f = file (n);
	char name[PATH_MAX];
	struct stat s;

	if (!f)
		return -EBADF;
	get_string (name);
	int flags = get (4) & ~O_DIRECT | O_CREAT | O_NOFOLLOW | O_CLOEXEC;
	int io = openat (f->path, name, flags, get (4) & 07777);
	if (io < 0)
		return -errno;
	f = remember (n, open (by_number (io), O_PATH | O_CLOEXEC));
	f->io = io;
	fstat (io, &s);
	put_qid (&s);
	put (0, 4);
	return 0;
}

static int get_attributes (struct file *f)
{
	struct stat s;

	fstat (f->path, &s);
	f->told = s.st_size;
	put (0x7ff, 8);
	put_qid (&s);
	put (is_fifo (f, &s) ? S_IFIFO | (s.st_mode & 07777) : s.st_mode, 4);
	put (s.st_uid, 4);
	put (s.st_gid, 4);
	put (s.st_nlink, 8);
	put (s.st_rdev, 8);
	put (s.st_size, 8);
	put (s.st_blksize, 8);
	put (s.st_blocks, 8);
	put (s.st_atim.tv_sec, 8);
	put (s.st_atim.tv_nsec, 8);
	put (s.st_mtim.tv_sec, 8);
	put (s.st_mtim.tv_nsec, 8);
	put (s.st_ctim.tv_sec, 8);
	put (s.st_ctim.tv_nsec, 8);
	memset (out, 0, 32);
	out += 32;
	return 0;
}

static int set_attributes (struct file *f)
{
	uint32_t valid = get (4), mode = get (4), uid = get (4), gid = get (4);
	uint64_t size = get (8);
	struct timespec t[2];

	for (int i = 0; i < 2; i++) {
		t[i].tv_sec = get (8);
		t[i].tv_nsec = get (8);
		if (!(valid & 16 << i))
			t[i].tv_nsec = UTIME_OMIT;
		else if (!(valid & 128 << i))
			t[i].tv_nsec = UTIME_NOW;
	}
	if (valid & 8 && (f->io < 0 || ftruncate (f->io, size))
	    && truncate (by_number (f->path), size))
		return -errno;
	if (!(valid & 2))
		uid = -1;
	if (!(valid & 4))
		gid = -1;
	if (valid & 6 && fchownat (f->path, "", uid, gid, AT_EMPTY_PATH))
		return -errno;
	if (valid & 1 && chmod (by_number (f->path), mode & 07777))
		return -errno;
	if (valid & 48 && utimensat (f->path, "", t, AT_EMPTY_PATH))
		return -errno;
	return 0;
}

static int read_directory (struct file *f)
{
	struct { uint64_t ino, off; uint16_t size; uint8_t type; char name[]; } *e;
	char buf[32768] __attribute__ ((aligned (8)));
	off_t offset = get (8);
	uint32_t room = get (4);
	uint8_t *count = out, *from = out += 4;
	struct stat s;

	fstat (f->path, &s);
	/* (Only if it isn't there: ext4 can't go to the end of a directory that
	   has been removed, but says that there is no more.)  */
	if (f->next_byte != offset && lseek (f->io, offset, SEEK_SET) < 0)
		return -errno;
	f->next_byte = offset;
	long n = syscall (SYS_getdents64, f->io, buf, room < sizeof buf ? room : sizeof buf);
	if (n < 0)
		return -errno;
	for (long at = 0; at < n; at += e->size)
		f->next_byte = (e = (void *) (buf + at))->off;
	for (long at = 0; at < n; at += e->size) {
		e = (void *) (buf + at);
		size_t length = strlen (e->name);
		if (out - from + 24 + length > room)
			break;
		put (e->type == DT_DIR ? 0x80 : e->type == DT_LNK ? 2 : 0, 1);
		put (0, 4);
		put (number (s.st_dev, e->ino), 8);
		put (e->off, 8);
		put (e->type, 1);
		put_string (e->name, length);
	}
	memcpy (count, &(uint32_t) { out - from }, 4);
	return 0;
}

/* NAME's value, or without a name the list of all names, becomes the file
   number N, to be read.  */
static int read_attribute (struct file *f)
{
	uint32_t n = get (4);
	char name[PATH_MAX], *value = malloc (65536);
	const char *path = by_number (f->path);
	ssize_t size;

	get_string (name);
	size = *name ? getxattr (path, name, value, 65536) : listxattr (path, value, 65536);
	if (size < 0) {
		size = -errno;
		free (value);
		return size;
	}
	f = remember (n, fcntl (f->path, F_DUPFD_CLOEXEC, 0));
	f->attribute = value;
	f->size = size;
	put (size, 8);
	return 0;
}

/* Where the next write to F begins for the machine if it only goes on.  Then it
   goes to where the open file here stands: which others may have, too, and write
   to in turn (make -j's output; what a program and those that it starts say).  */
static int64_t *next_byte (struct file *f)
{
	struct start *s = f->start ? start_of (f->start) : NULL;
	return s ? &s->next_byte[f->index] : &f->next_byte;
}

static int write_file (uint8_t type, uint16_t tag, uint32_t n, struct file *f)
{
	off_t offset = get (8);
	uint32_t count = get (4);
	ssize_t k;

	if (in + count > in_end)
		return -EINVAL;
	if (f->name) {
		if (offset + count > f->size)
			return -ENOSPC;
		memcpy (f->attribute + offset, in, count);
		put (count, 4);
		return 0;
	}
	if (f->io < 0)
		return -EBADF;
	if (f->fifo)
		return fifo (type, tag, n, f->io, 0, in, count);
	if (*next_byte (f) == offset || offset == f->told || fcntl (f->io, F_GETFL) & O_APPEND) {
		/* (Where the file ends, as the machine has just heard: with
		   O_APPEND its kernel asks before each write.  Somebody may have
		   written since: to the end it is then as well.)  */
		if (*next_byte (f) != offset)
			lseek (f->io, 0, SEEK_END);
		k = write (f->io, in, count);
		if (k > 0)
			*next_byte (f) = offset + k;
	} else
		k = pwrite (f->io, in, count, offset);
	f->told = -1;
	if (k < 0)
		return -errno;
	put (k, 4);
	return 0;
}

static int read_file (uint8_t type, uint16_t tag, uint32_t n, struct file *f)
{
	uint64_t offset = get (8);
	uint32_t count = get (4);
	struct pollfd p = { f->io, offset ? POLLOUT : POLLIN };
	ssize_t k;

	if (count > MSIZE - 11)
		count = MSIZE - 11;
	if (f->fifo && !count) {
		/* For poll (): would a read wait, or at offset 1 a write?  */
		if (unwanted && !offset)
			want (f->io);
		poll (&p, 1, 0);
		put (0, 4);
		return p.revents & POLLERR ? -EPIPE : p.revents & p.events ? 0 : p.revents ? -EPIPE : -EAGAIN;
	}
	if (f->attribute) {
		k = offset < f->size ? f->size - offset : 0;
		k = k < count ? k : count;
		memcpy (out + 4, f->attribute + offset, k);
	} else if (f->io < 0)
		return -EBADF;
	else if (f->fifo)
		return fifo (type, tag, n, f->io, 0, NULL, count);
	else if ((k = pread (f->io, out + 4, count, offset)) < 0)
		return -errno;
	put (k, 4);
	out += k;
	return 0;
}

/* One request: its answer at OUT, and 0, or the error, or LATER.  */
static int serve (uint8_t type, uint16_t tag)
{
	char name[PATH_MAX], other[PATH_MAX];
	uint32_t n, m;
	struct file *f, *g;
	struct statfs v;
	int e = 0;

	if (type == Tversion) {
		for (n = 0; n < files_room; n++)
			forget (n);
		n = get (4);
		put (n < MSIZE ? n : MSIZE, 4);
		put_string ("9P2000.L", 8);
		return 0;
	}
	if (type == Tflush) {
		uint16_t old = get (2);
		struct later *l = laters;
		while (l && l->tag != old)
			l = l->next;
		if (l && l->type == Twrite && l->done) {
			/* What was written is written: its own answer first.
			   */
			uint8_t part[11], *here = out;
			out = part + 7;
			put (l->done, 4);
			finish (part, Twrite, old, 0);
			out = here;
			send_to (TO_FILES, part, sizeof part);
		}
		if (l)
			leave (l);
		return 0;
	}
	if (type == Twalk)
		return walk ();
	n = get (4);
	if (type == Tattach)
		return found (n, open ("/", O_PATH | O_CLOEXEC));
	if (type == Tlopen)
		return open_file (n, tag);
	if (type == Tlcreate)
		return create (n);
	f = file (n);
	if (!f)
		return -EBADF;
	switch (type) {
	case Tgetattr:
		return get_attributes (f);
	case Tsetattr:
		return set_attributes (f);
	case Treaddir:
		return f->io < 0 ? -EBADF : read_directory (f);
	case Tread:
		return read_file (type, tag, n, f);
	case Twrite:
		return write_file (type, tag, n, f);
	case Tclunk:
		/* (Linux's client says so that an attribute shall go.)  */
		if (f->name && !f->size && f->flags == XATTR_REPLACE)
			e = removexattr (by_number (f->path), f->name);
		else if (f->name)
			e = setxattr (by_number (f->path), f->name, f->attribute,
				      f->size, f->flags);
		if (e)
			e = -errno;
		forget (n);
		return e;
	case Treadlink:
		e = readlinkat (f->path, "", name, sizeof name);
		if (e < 0)
			return -errno;
		put_string (name, e);
		return 0;
	case Tsymlink:
		get_string (name);
		if (symlinkat (get_string (other), f->path, name))
			return -errno;
		break;
	case Tmknod:
		get_string (name);
		m = get (4);
		e = get (4);
		if (mknodat (f->path, name, m, makedev (e, get (4))))
			return -errno;
		break;
	case Tmkdir:
		get_string (name);
		if (mkdirat (f->path, name, get (4) & 07777))
			return -errno;
		break;
	case Tlink:
		g = file (get (4));
		if (!g)
			return -EBADF;
		get_string (name);
		return linkat (AT_FDCWD, by_number (g->path), f->path, name,
			       AT_SYMLINK_FOLLOW) ? -errno : 0;
	case Trenameat:
		get_string (name);
		g = file (get (4));
		if (!g)
			return -EBADF;
		return renameat (f->path, name, g->path, get_string (other)) ? -errno : 0;
	case Tunlinkat:
		get_string (name);
		return unlinkat (f->path, name, get (4) & AT_REMOVEDIR) ? -errno : 0;
	case Tstatfs:
		if (fstatfs (f->path, &v))
			return -errno;
		put (v.f_type, 4);
		put (v.f_bsize, 4);
		put (v.f_blocks, 8);
		put (v.f_bfree, 8);
		put (v.f_bavail, 8);
		put (v.f_files, 8);
		put (v.f_ffree, 8);
		put (0, 8);
		put (v.f_namelen, 4);
		return 0;
	case Tfsync:
		/* It is written: the kernel here has it.  */
		return 0;
	case Tlock:
		/* The machine's own kernel has said yes; what a program here
		   has locked it doesn't see.  */
		put (0, 1);
		return 0;
	case Tgetlock:
		put (F_UNLCK, 1);
		get (1);
		put (get (8), 8);
		put (get (8), 8);
		put (get (4), 4);
		get_string (name);
		put_string (name, strlen (name));
		return 0;
	case Txattrwalk:
		return read_attribute (f);
	case Txattrcreate:
		f->name = strdup (get_string (name));
		f->size = get (8);
		f->flags = get (4);
		f->attribute = calloc (1, f->size + 1);
		return 0;
	default:
		return -EOPNOTSUPP;
	}
	/* What was made: its qid.  */
	struct stat s;
	if (fstatat (f->path, name, &s, AT_SYMLINK_NOFOLLOW))
		return -errno;
	put_qid (&s);
	return 0;
}

/* What the machine's kernel sends: requests, cut anywhere.  */
static void take_files (const uint8_t *data, size_t size)
{
	static uint8_t held[MSIZE], replies[8 * MSIZE];
	static size_t have;
	uint8_t *reply = replies;

	while (size) {
		uint32_t whole = 4, part;
		if (have >= 4)
			memcpy (&whole, held, 4);
		if (whole < 4 || whole > MSIZE) {
			fprintf (stderr, "machine: a request of %u bytes\n", whole);
			abort ();
		}
		part = whole - have < size ? whole - have : size;
		memcpy (held + have, data, part);
		have += part;
		data += part;
		size -= part;
		if (have < 7 || have < *(uint32_t *) held)
			continue;
		in = held + 7;
		in_end = held + have;
		have = 0;
		out = reply + 7;
		int e = serve (held[4], held[5] | held[6] << 8);
		if (e != LATER) {
			finish (reply, held[4], held[5] | held[6] << 8, e);
			reply = out;
		}
		if (reply - replies > 7 * MSIZE) {
			send_to (TO_FILES, replies, reply - replies);
			reply = replies;
		}
	}
	if (reply > replies)
		send_to (TO_FILES, replies, reply - replies);
}

/* ---- Programs ---- */

static void tell (struct start *s)
{
	s->told = true;
	s->run->id = ++last_id;
	for (int i = 0; i < s->fds; i++) {
		s->next_byte[i] = s->run->file[i].position;
		s->path[i] = open (by_number (s->fd[i]), O_PATH | O_CLOEXEC);
		/* (The same open file as an earlier one: once is enough, and
		   twice would keep a pipe open.)  */
		if (s->run->file[i].same >= 0) {
			close (s->fd[i]);
			s->fd[i] = -1;
		}
	}
	send_to (TO_CONTROL, s->run, s->run->size);
}

static void end_start (struct start *s)
{
	for (int i = 0; i < s->fds; i++) {
		if (s->fd[i] >= 0)
			close (s->fd[i]);
		s->fd[i] = -1;
	}
	close (s->socket);
	s->ended = true;
	drop_start (s);
}

/* S's starter has sent something, or is gone.  */
static void hear (void *whose)
{
	struct start *s = whose;
	union { struct cmsghdr h; char room[CMSG_SPACE (FILES * sizeof (int))]; } c;
	uint32_t signal;
	ssize_t n;

	if (s->told) {
		n = read (s->socket, &signal, sizeof signal);
		/* It was killed: so is the program.  (What that has started
		   goes on, as anywhere.)  */
		struct tell t = { sizeof t, s->run->id, n == sizeof signal ? signal : SIGKILL };
		send_to (TO_CONTROL, &t, sizeof t);
		if (n != sizeof signal)
			epoll_ctl (epoll, EPOLL_CTL_DEL, s->socket, NULL);
		return;
	}
	size_t want = s->have < sizeof *s->run ? sizeof *s->run : s->run->size;
	struct iovec v = { (char *) s->run + s->have, want - s->have };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1,
			    .msg_control = &c, .msg_controllen = sizeof c };
	n = recvmsg (s->socket, &m, MSG_CMSG_CLOEXEC);
	if (n <= 0) {
		end_start (s);
		return;
	}
	struct cmsghdr *h = CMSG_FIRSTHDR (&m);
	if (h) {
		s->fds = (h->cmsg_len - CMSG_LEN (0)) / sizeof (int);
		memcpy (s->fd, CMSG_DATA (h), s->fds * sizeof (int));
	}
	s->have += n;
	if (s->have == sizeof *s->run && s->run->size > s->have)
		s->run = realloc (s->run, s->run->size);
	if (s->have >= sizeof *s->run && s->have == s->run->size && there)
		tell (s);
}

/* A starter calls.  */
static void greet (void *whose)
{
	int fd = accept4 (starters.fd, NULL, NULL, SOCK_CLOEXEC);
	(void) whose;
	if (fd < 0)
		return;
	struct start *s = calloc (1, sizeof *s);
	s->ready = hear;
	s->socket = fd;
	s->run = calloc (1, sizeof *s->run);
	s->next = starts;
	starts = s;
	watch (fd, EPOLLIN, s);
}

/* What the machine's first program sends: who has ended; first of all, that it
   is there, as number 0.  */
static void take_control (const uint8_t *data, size_t size)
{
	static union { struct ended e; uint8_t bytes[sizeof (struct ended)]; } held;
	static size_t have;

	for (; size; data++, size--) {
		held.bytes[have++] = *data;
		if (have < sizeof held)
			continue;
		have = 0;
		struct start *s = start_of (held.e.id), *next;
		if (!held.e.id) {
			there = true;
			for (s = starts; s; s = next) {
				next = s->next;
				if (!s->told && s->have >= sizeof *s->run && s->have == s->run->size)
					tell (s);
			}
		} else if (s) {
			for (int i = 0; i < s->fds; i++) {
				/* Where the program has left a file that it
				   read, or in which it went to and fro; and
				   that all goes to its end no longer.  */
				if (s->fd[i] >= 0 && held.e.position[i] >= 0 && held.e.position[i] != s->next_byte[i])
					lseek (s->fd[i], held.e.position[i], SEEK_SET);
				if (s->fd[i] >= 0 && (fcntl (s->fd[i], F_GETFL) ^ s->run->file[i].flags) & O_APPEND)
					fcntl (s->fd[i], F_SETFL, s->run->file[i].flags);
			}
			if (write (s->socket, &held.e.status, sizeof held.e.status)) {}
			end_start (s);
		}
	}
}

/* ---- Programs of this PC that one of the world's starts ---- */

/* What the machine's kernel can't start comes back to us: a shell mostly, or a
   tool that a shell calls (wasm-machine.init.c, bring_back ()).  */
struct back {
	ready *ready;			/* the program has ended */
	struct back *next;
	uint32_t to;			/* its connection */
	struct run *run;		/* what came first, HAVE bytes of it */
	size_t have;
	uint8_t frame[sizeof (struct frame) + WINDOW];	/* what came last, GOT bytes of it */
	size_t got;
	int pid, pidfd, status;
	time_t begun;
	bool ended, told;		/* told: the machine knows */
	int file[FILES];		/* those of the sandbox's that it has, or -1 */
	struct carry *carry[2 * FILES];
};
static struct back *backs;

/* A stream of a file that the machine alone has, and our end of the pipe that
   the program has instead.  */
struct carry {
	ready *ready;
	struct back *back;
	uint32_t i;			/* odd: the program writes */
	int fd;
	uint32_t size, done;		/* of DATA, for the program to read */
	ino_t pipe;			/* it reads from this one, and */
	bool wanted;			/* somebody has: want () */
	bool kept;			/* the program's starter has it, too */
	bool waits;			/* for the machine to take what the program wrote */
	bool drained;			/* of what it had written when it ended */
	uint8_t data[WINDOW];
};

static void send_frame (struct back *b, uint32_t what, uint32_t i, const void *data, uint32_t size)
{
	static uint8_t all[sizeof (struct frame) + WINDOW];
	memcpy (all, &(struct frame) { what, i, size }, sizeof (struct frame));
	if (size)
		memcpy (all + sizeof (struct frame), data, size);
	send_to (b->to, all, sizeof (struct frame) + size);
}

/* B's program has ended: the machine is told when it has all that this wrote.
   (What its children go on to write comes after.)  */
static void say_ended (struct back *b)
{
	struct ended e = { 0, b->status, { 0 } };

	for (int i = 0; i < FILES; i++)
		if (b->carry[2 * i + 1] && !b->carry[2 * i + 1]->drained)
			return;
	if (b->told)
		return;
	b->told = true;
	/* (Where it has read to.  What it has written the machine needs not to
	   know: next_byte ().)  */
	for (int i = 0; i < FILES; i++) {
		int flags = fcntl (b->file[i], F_GETFL);
		e.position[i] = (flags & O_ACCMODE) == O_RDONLY ? lseek (b->file[i], 0, SEEK_CUR) : -1;
		if (b->file[i] >= 0)
			close (b->file[i]);
		b->file[i] = -1;
	}
	send_frame (b, ENDED, 0, &e, sizeof e);
}

/* C's end of the pipe is watched for EVENTS, and always for its other end's
   closing; or not at all (-1).  */
static void await (struct carry *c, int events)
{
	epoll_ctl (epoll, EPOLL_CTL_DEL, c->fd, NULL);
	if (events >= 0)
		watch (c->fd, events, c);
}

static void drop (struct carry *c)
{
	unwanted -= c->i % 2 == 0 && !c->wanted;
	await (c, -1);
	/* (For a socket, whose other stream may go on.  A pipe takes no notice
	   of it.)  */
	shutdown (c->fd, c->i % 2 ? SHUT_RD : SHUT_WR);
	close (c->fd);
	c->back->carry[c->i] = NULL;
	free (c);
}

/* C's pipe has something, or room.  */
static void carry (void *whose)
{
	struct carry *c = whose;
	struct back *b = c->back;
	ssize_t n = 0;

	if (c->i % 2) {
		n = read (c->fd, c->data, WINDOW);
		c->drained = b->ended;
		if (n > 0) {
			c->waits = true;
			c->drained = false;
			await (c, -1);
			send_frame (b, DATA, c->i, c->data, n);
		} else if (n == 0)
			errno = 0;
	} else if (c->done == c->size) {
		/* There was nothing to wait for but this: nobody reads it any
		   more.  */
		errno = EPIPE;
	} else {
		n = write (c->fd, c->data + c->done, c->size - c->done);
		if (n > 0)
			c->done += n;
		if (n > 0 && c->done == c->size)
			send_frame (b, TAKEN, c->i, NULL, 0);
		if (n > 0 || errno == EAGAIN)
			await (c, c->done < c->size ? EPOLLOUT : 0);
	}
	if (n <= 0 && errno != EAGAIN) {
		send_frame (b, OVER, c->i, NULL, 0);
		drop (c);
	}
	if (b->ended)
		say_ended (b);
}

/* What the machine has in a pipe we bring to a program here only when somebody
   waits for it.  For many have it only from who has started them, and don't
   read: `while read x; do date; done`, where date's input is the loop's, and
   what we had brought would be lost for it.  Then the machine sends all it has,
   piece by piece (TAKEN), as we can't know how much a program will ask for.  */
static void want_pipe (ino_t pipe)
{
	for (struct back *b = backs; b; b = b->next)
		for (int i = 0; i < 2 * FILES; i += 2) {
			struct carry *c = b->carry[i];
			if (!c || c->wanted || c->pipe != pipe)
				continue;
			c->wanted = true;
			unwanted--;
			send_frame (b, TAKEN, i, NULL, 0);
		}
}

/* A program of the world waits for something from FD.  */
static void want (int fd)
{
	struct stat s;
	if (!fstat (fd, &s))
		want_pipe (s.st_ino);
}

/* The file of /proc that FORMAT names, into TEXT.  */
static void __attribute__ ((format (printf, 2, 3))) read_proc (char text[500], const char *format, ...)
{
	char name[100];
	va_list v;
	va_start (v, format);
	vsnprintf (name, sizeof name, format, v);
	va_end (v);
	int fd = open (name, O_RDONLY | O_CLOEXEC);
	ssize_t n = fd < 0 ? 0 : read (fd, text, 499);
	text[n > 0 ? n : 0] = 0;
	close (fd);
}

/* Has PID the pipe PIPE as its file NUMBER, or (-1) as any?  */
static bool has_pipe (int pid, long number, ino_t pipe)
{
	char name[100];
	struct stat s;
	for (long i = number < 0 ? 0 : number; i <= (number < 0 ? NUMBERS : number); i++) {
		snprintf (name, sizeof name, "/proc/%d/fd/%ld", pid, i);
		if (!stat (name, &s) && s.st_ino == pipe && !S_ISREG (s.st_mode))
			return true;
	}
	return false;
}

/* Does PID, or a program that it has started, wait for something from PIPE?
   (/proc says in which system call each thread is, with its first arguments.)
   */
static bool waits_for (int pid, ino_t pipe)
{
	char name[100], text[500], *at;
	bool yes = false;
	struct dirent *e;

	snprintf (name, sizeof name, "/proc/%d/task", pid);
	DIR *threads = opendir (name);
	while (threads && !yes && (e = readdir (threads))) {
		long call = -1, first = -1, second = -1, child;
		int n;
		if (*e->d_name == '.')
			continue;
		read_proc (text, "/proc/%d/task/%s/syscall", pid, e->d_name);
		sscanf (text, "%ld %lx %lx", &call, &first, &second);
		switch (call) {
		case SYS_read: case SYS_readv: case SYS_recvfrom: case SYS_recvmsg:
		case SYS_splice: case SYS_copy_file_range:
			yes = has_pipe (pid, first, pipe);
			break;
		case SYS_sendfile:
			yes = has_pipe (pid, second, pipe);
			break;
		case SYS_poll: case SYS_ppoll: case SYS_select: case SYS_pselect6:
		case SYS_epoll_wait: case SYS_epoll_pwait: case SYS_epoll_pwait2:
			yes = has_pipe (pid, -1, pipe);
			break;
		}
		read_proc (text, "/proc/%d/task/%s/children", pid, e->d_name);
		for (at = text; !yes && sscanf (at, "%ld%n", &child, &n) == 1; at += n)
			yes = waits_for (child, pipe);
	}
	if (threads)
		closedir (threads);
	return yes;
}

/* (After a second it counts as asked for: there may be ways to wait that are not
   among those above.  But not what the program's starter has kept, who may read
   it himself: git starts several hooks at once, and each has the pipes of those
   before it.)  */
static void look_for_readers (void)
{
	for (struct back *b = backs; b; b = b->next)
		for (int i = 0; i < 2 * FILES; i += 2) {
			struct carry *c = b->carry[i];
			if (c && !c->wanted
			    && (!c->kept && time (NULL) > b->begun + 1 || waits_for (b->pid, c->pipe)))
				want_pipe (c->pipe);
		}
}

static void back_ended (void *whose)
{
	struct back *b = whose;

	if (b->pid > 0 && waitpid (b->pid, &b->status, WNOHANG) != b->pid)
		return;
	epoll_ctl (epoll, EPOLL_CTL_DEL, b->pidfd, NULL);
	b->ended = true;
	for (int i = 0; i < 2 * FILES; i++) {
		struct carry *c = b->carry[i];
		if (c && i % 2 == 0)
			drop (c);
		else if (c && !c->waits)
			carry (c);
	}
	say_ended (b);
}

/* The program's end of a pipe for the carried file I, which it has open with
   FLAGS; of a socket, if it reads and writes there.  */
static int new_carry (struct back *b, uint32_t i, int flags)
{
	int p[2], mode = flags & O_ACCMODE, ours = mode == O_RDONLY;
	struct stat s;

	if (mode == O_RDWR ? socketpair (AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, p) : pipe2 (p, O_CLOEXEC))
		return -1;
	for (int writes = 0; writes < 2; writes++) {
		if (mode == (writes ? O_RDONLY : O_WRONLY))
			continue;
		struct carry *c = calloc (1, sizeof *c);
		c->ready = carry;
		c->back = b;
		c->i = 2 * i + writes;
		c->fd = fcntl (p[ours], F_DUPFD_CLOEXEC, 0);
		fcntl (c->fd, F_SETFL, O_NONBLOCK);
		fstat (p[!ours], &s);
		c->pipe = s.st_ino;
		c->kept = b->run->file[i].kept;
		unwanted += !writes;
		b->carry[c->i] = c;
		await (c, writes ? EPOLLIN : 0);
	}
	close (p[ours]);
	return p[!ours];
}

/* The sandbox's file WHICH, as the machine has it open with FLAGS and stands
   there at POSITION, for a program that has the open files HAS already, N of
   them, and is to get no two for one.  Of several best one that stands there
   here, too.  A device, which the machine opens without us, is opened here.  */
static int sandbox_file (uint64_t which, int flags, int64_t position, uint32_t *has, uint32_t n)
{
	uint32_t found = files_room;
	struct stat s;

	for (uint32_t k = 0; k < files_room; k++) {
		struct file *f = files[k];
		bool taken = !f || fstat (f->path, &s) || number (s.st_dev, s.st_ino) != which;
		for (uint32_t i = 0; i < n; i++)
			taken |= has[i] == k;
		if (taken)
			continue;
		if (S_ISCHR (s.st_mode) && f->io < 0)
			return open (by_number (f->path), flags & O_ACCMODE | O_CLOEXEC);
		if (f->io < 0 || (fcntl (f->io, F_GETFL) ^ flags) & O_ACCMODE)
			continue;
		if (found == files_room || *next_byte (f) == position)
			found = k;
	}
	if (found == files_room)
		return -1;
	struct file *f = files[found];
	has[n] = found;
	/* (A program may have said since that all writes go to the end: make
	   does, for all who have its output.)  */
	int now = fcntl (f->io, F_GETFL);
	if ((now ^ flags) & O_APPEND)
		fcntl (f->io, F_SETFL, now ^ O_APPEND);
	if (position >= 0 && position != *next_byte (f))
		*next_byte (f) = lseek (f->io, position, SEEK_SET);
	return fcntl (f->io, F_DUPFD_CLOEXEC, 0);
}

/* In the child, which still has our memory: system calls, and little else.
   (setresuid () itself would change all our threads.)  */
static void become (struct run *r, const int *file, char **words, char **variables)
{
	const char *cwd = r->strings, *path = cwd + strlen (cwd) + 1;
	int high[FILES];
	sigset_t blocked;

	for (uint32_t i = 0; i < r->files; i++)
		high[i] = fcntl (file[i], F_DUPFD_CLOEXEC, NUMBERS);
	for (int i = 0; i < 3; i++)
		close (i);
	for (uint32_t i = 0; i < r->files; i++)
		dup2 (high[i], r->file[i].number);
	umask (r->umask);
	prctl (PR_SET_PDEATHSIG, SIGKILL);
	sigemptyset (&blocked);
	for (int i = 1; i < 65; i++) {
		if (i < 32)
			signal (i, r->ignored >> (i - 1) & 1 ? SIG_IGN : SIG_DFL);
		if (r->blocked >> (i - 1) & 1)
			sigaddset (&blocked, i);
	}
	sigprocmask (SIG_SETMASK, &blocked, NULL);
	if (!chdir (cwd)
	    && (r->gid == getegid () || !syscall (SYS_setresgid, r->gid, r->gid, r->gid))
	    && (r->uid == geteuid () || !syscall (SYS_setresuid, r->uid, r->uid, r->uid)))
		execve (path, words, variables);
	dprintf (2, "machine: %s: %s\n", path, strerror (errno));
	_exit (126);
}

/* Is V, of these VARIABLES, for programs of the world alone?  (LD_NAME, where
   WASM_LD_NAME stands too: wasm-machine.start.c.)  */
static bool world_only (char **variables, const char *v)
{
	size_t n = strcspn (v, "=");
	while (*variables && (strncmp (*variables, "WASM_", 5) || strncmp (*variables + 5, v, n + 1)))
		variables++;
	return *variables && !strncmp (v, "LD_", 3);
}

static void start_back (struct back *b)
{
	struct run *r = b->run;
	char **words = calloc (r->arguments + r->variables + 2, sizeof *words);
	char **variables = words + r->arguments + 1, **to = variables;
	char *s = r->strings + strlen (r->strings) + 1;
	int file[FILES];
	uint32_t has[FILES];
	sigset_t all, old;

	s += strlen (s) + 1;
	for (uint32_t i = 0; i < r->arguments; i++, s += strlen (s) + 1)
		words[i] = s;
	for (uint32_t i = 0; i < r->variables; i++, s += strlen (s) + 1)
		variables[i] = s;
	for (char **v = variables; *v; v++)
		if (!world_only (variables, *v))
			*to++ = *v;
	*to = NULL;
	for (uint32_t i = 0; i < r->files; i++) {
		int flags = r->file[i].flags;
		has[i] = UINT32_MAX;
		if (r->file[i].same >= 0)
			file[i] = file[r->file[i].same];
		else if (r->file[i].which == CARRIED)
			file[i] = new_carry (b, i, flags);
		else
			file[i] = b->file[i] = sandbox_file (r->file[i].which, flags, r->file[i].position, has, i);
		if (file[i] < 0)
			fprintf (stderr, "machine: %s: no open file %d\n", words[0], r->file[i].number);
	}
	sigfillset (&all);
	sigprocmask (SIG_SETMASK, &all, &old);
	b->pid = vfork ();
	if (!b->pid)
		become (r, file, words, variables);
	sigprocmask (SIG_SETMASK, &old, NULL);
	for (uint32_t i = 0; i < r->files; i++)
		if (r->file[i].same < 0 && r->file[i].which == CARRIED)
			close (file[i]);
	free (words);
	b->begun = time (NULL);
	if (unwanted)
		soon ();
	b->ready = back_ended;
	b->pidfd = b->pid < 0 ? -1 : syscall (SYS_pidfd_open, b->pid, 0);
	if (b->pidfd >= 0) {
		watch (b->pidfd, EPOLLIN, b);
		return;
	}
	fprintf (stderr, "machine: no new process: %s\n", strerror (errno));
	b->status = 126 << 8;
	back_ended (b);
}

static void take_frame (struct back *b, const struct frame *f, const uint8_t *data)
{
	struct carry *c = f->i < 2 * FILES ? b->carry[f->i] : NULL;

	if (f->what == SIGNAL) {
		if (!b->ended)
			kill (b->pid, f->i);
	} else if (!c) {
		/* It was over with us before the machine heard of it.  */
	} else if (f->what == DATA) {
		memcpy (c->data, data, f->size);
		c->size = f->size;
		c->done = 0;
		carry (c);
	} else if (f->what == TAKEN) {
		c->waits = false;
		await (c, EPOLLIN);
		if (b->ended)
			carry (c);
	} else if (f->what == OVER)
		drop (c);
}

/* What brought B's program back is gone, and the program with it.  */
static void end_back (struct back *b)
{
	struct back **p = &backs;

	while (*p != b)
		p = &(*p)->next;
	*p = b->next;
	if (b->pid && !b->ended) {
		epoll_ctl (epoll, EPOLL_CTL_DEL, b->pidfd, NULL);
		kill (b->pid, SIGKILL);
		waitpid (b->pid, NULL, 0);
	}
	if (b->pid > 0)
		close (b->pidfd);
	for (int i = 0; i < 2 * FILES; i++) {
		if (b->carry[i])
			drop (b->carry[i]);
		if (i < FILES && b->file[i] >= 0)
			close (b->file[i]);
	}
	free (b->run);
	free (b);
}

/* The parent of the process PID, by system calls alone.  */
static int parent (int pid)
{
	char text[400], *s;
	int fd;

	snprintf (text, sizeof text, "/proc/%d/stat", pid);
	if ((fd = open (text, O_RDONLY | O_CLOEXEC)) < 0)
		return 0;
	ssize_t n = read (fd, text, sizeof text - 1);
	close (fd);
	text[n > 0 ? n : 0] = 0;
	/* (Its number, its name in parentheses, a letter for its state.)  */
	return (s = strrchr (text, ')')) ? atoi (s + 4) : 0;
}

/* A signal for us comes mostly from a program that we have started for one of
   the machine's: it takes us for its parent, and says kill $PPID.  So who has
   sent it is looked up at once, with its parents: a moment later it may be
   gone.  */
struct sent { int signal, from[8]; };
static struct { ready *ready; int in, out; } sent;

static void take_note (int signal, siginfo_t *i, void *context)
{
	struct sent s = { signal, { i->si_pid } };
	int saved = errno;

	(void) context;
	for (int k = 1; k < 8 && s.from[k - 1] > 1; k++)
		s.from[k] = parent (s.from[k - 1]);
	if (write (sent.in, &s, sizeof s)) {}
	errno = saved;
}

/* And here it goes to the one in the machine that started that program.  From
   anybody else it is for us.  */
static void hand_on (void *whose)
{
	struct sent s;

	(void) whose;
	if (read (sent.out, &s, sizeof s) != sizeof s)
		return;
	for (struct back *b = backs; b; b = b->next)
		for (int k = 0; k < 8; k++)
			if (b->pid > 0 && !b->ended && s.from[k] == b->pid) {
				send_frame (b, SIGNAL, s.signal, NULL, 0);
				return;
			}
	signal (s.signal, SIG_DFL);
	raise (s.signal);
}

static void listen_to_signals (void)
{
	const int signals[] = { SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGALRM, SIGUSR1, SIGUSR2 };
	struct sigaction a = { .sa_sigaction = take_note, .sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK };
	int p[2];

	if (pipe2 (p, O_CLOEXEC | O_NONBLOCK))
		return;
	sent.ready = hand_on;
	sent.out = p[0];
	sent.in = p[1];
	watch (sent.out, EPOLLIN, &sent);
	for (size_t i = 0; i < sizeof signals / sizeof *signals; i++)
		sigaction (signals[i], &a, NULL);
}

/* What the machine sends on the connection TO; nothing: it is closed.  */
static void take_back (uint32_t to, const uint8_t *data, size_t size)
{
	struct back *b = backs;

	while (b && b->to != to)
		b = b->next;
	if (!b) {
		b = calloc (1, sizeof *b);
		b->to = to;
		b->run = calloc (1, sizeof *b->run);
		memset (b->file, -1, sizeof b->file);
		b->next = backs;
		backs = b;
	}
	if (!size)
		end_back (b);
	while (size) {
		struct frame *f = (struct frame *) b->frame;
		size_t *have = b->pid ? &b->got : &b->have, head, whole, part;

		head = b->pid ? sizeof *f : sizeof *b->run;
		whole = *have < head ? head : b->pid ? head + f->size : b->run->size;
		part = whole - *have < size ? whole - *have : size;
		memcpy ((b->pid ? b->frame : (uint8_t *) b->run) + *have, data, part);
		*have += part;
		data += part;
		size -= part;
		if (*have < head)
			continue;
		if (!b->pid) {
			if (*have == head)
				b->run = realloc (b->run, b->run->size);
			if (*have == b->run->size)
				start_back (b);
		} else if (*have == head + f->size) {
			*have = 0;
			take_frame (b, f, b->frame + head);
		}
	}
}

/* ---- Node ---- */

/* Something is ready.  (One a turn: what is done about it may make away with
   others.  And what JavaScript has to do about what we send it does when we are
   done, at the end of the scope: that may call take ().)  */
static void event (uv_poll_t *p, int status, int events)
{
	struct epoll_event e;
	napi_handle_scope handles;
	napi_callback_scope scope;
	napi_value nothing;

	(void) p, (void) status, (void) events;
	if (epoll_wait (epoll, &e, 1, 0) < 1)
		return;
	napi_open_handle_scope (env, &handles);
	napi_get_global (env, &nothing);
	napi_open_callback_scope (env, nothing, context, &scope);
	(*(ready **) e.data.ptr) (e.data.ptr);
	napi_close_callback_scope (env, scope);
	napi_close_handle_scope (env, handles);
}

/* take (FROM, BYTES): what the machine sent on one of its connections.  */
static napi_value take (napi_env env, napi_callback_info info)
{
	napi_value v[2];
	size_t n = 2, size;
	uint32_t from;
	void *data;

	napi_get_cb_info (env, info, &n, v, NULL, NULL);
	napi_get_value_uint32 (env, v[0], &from);
	napi_get_typedarray_info (env, v[1], NULL, &size, &data, NULL, NULL);
	if (from == TO_FILES)
		take_files (data, size);
	else if (from == TO_CONTROL)
		take_control (data, size);
	else
		take_back (from, data, size);
	return NULL;
}

/* attach (SOCKET, SEND): the socket on which starters call; send (TO, BYTES)
   sends to the machine on one of its connections.  */
static napi_value attach (napi_env e, napi_callback_info info)
{
	static uv_poll_t p;
	napi_value v[2], name;
	uv_loop_t *loop;
	size_t n = 2;

	env = e;
	napi_get_cb_info (env, info, &n, v, NULL, NULL);
	napi_get_value_int32 (env, v[0], &starters.fd);
	napi_create_reference (env, v[1], 1, &sender);
	napi_create_string_utf8 (env, "machine", NAPI_AUTO_LENGTH, &name);
	napi_async_init (env, NULL, name, &context);
	umask (0);
	fcntl (starters.fd, F_SETFL, O_NONBLOCK);
	epoll = epoll_create1 (EPOLL_CLOEXEC);
	moments.fd = timerfd_create (CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	watch (starters.fd, EPOLLIN, &starters);
	watch (moments.fd, EPOLLIN, &moments);
	listen_to_signals ();
	napi_get_uv_event_loop (env, &loop);
	uv_poll_init (loop, &p, epoll);
	uv_poll_start (&p, UV_READABLE, event);
	return NULL;
}

NAPI_MODULE_INIT ()
{
	napi_property_descriptor all[] = {
		{ "attach", NULL, attach, NULL, NULL, NULL, napi_default, NULL },
		{ "take", NULL, take, NULL, NULL, NULL, napi_default, NULL },
	};
	napi_define_properties (env, exports, 2, all);
	return exports;
}
