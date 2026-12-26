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
        What can't be done at once waits in a list, never the thread, on which
        the machine itself runs.
   All of it on Node's one thread.  wasm-machine.mjs only carries bytes: its
   functions "files" and "control" take what the machine sends, and answer
   through the two that "attach" was given.  */
#define _GNU_SOURCE
#define NAPI_VERSION 8
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/timerfd.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <sys/xattr.h>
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
	Tunlinkat = 76, Tlseek = 80, Tversion = 100, Tattach = 104, Tflush = 108,
	Twalk = 110, Tread = 116, Twrite = 118, Tclunk = 120
};

/* ---- What there is ---- */

/* A program that was started, until it has ended.  */
struct start {
	struct start *next;
	int socket;			/* its starter's */
	struct run *run;		/* what it sent, HAVE bytes of it */
	size_t have;
	bool told;			/* the machine knows it */
	int fds, fd[FILES];		/* its open files, -1: given away */
	/* Where one stands, by what was written there without a jump.  */
	int64_t next_byte[FILES];
};
static struct start *starts;
static uint32_t last_id;

/* What the machine's kernel has a number for (a fid): a file, by its place and,
   once opened, by its open file.  */
struct file {
	int path, io;			/* O_PATH; -1 */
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
	struct later *next;
	int fd;				/* a number of its own for the open file; -1: a FIFO that has no reader yet */
	uint16_t tag;
	uint8_t type;
	uint32_t file, count, done;
	int flags;
	uint8_t data[];
};
static struct later *laters;

static int epoll, listener, timer;	/* one list of all that we wait for */
static bool ready;			/* the machine takes programs */

static napi_env env;
static napi_async_context context;
static napi_ref send_files, send_control;

static void send_to (napi_ref to, const void *data, size_t size)
{
	napi_handle_scope scope;
	napi_value f, global, buffer;

	napi_open_handle_scope (env, &scope);
	napi_get_reference_value (env, to, &f);
	napi_get_global (env, &global);
	napi_create_buffer_copy (env, size, data, NULL, &buffer);
	napi_make_callback (env, context, global, f, 1, &buffer, NULL);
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
   several.  */
static uint64_t number (dev_t dev, ino_t ino)
{
	static dev_t seen[1000];
	static uint64_t n;
	uint64_t i = 0;

	while (i < n && seen[i] != dev)
		i++;
	if (i == n && n < 999)
		seen[n++] = dev;
	return ino ^ i << 48;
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

static void forget (uint32_t n)
{
	struct file *f = file (n);
	if (!f)
		return;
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
	f->io = -1;
	return f;
}

static struct start *start_of (uint32_t id)
{
	struct start *s = starts;
	while (s && !(s->told && s->run->id == id))
		s = s->next;
	return s;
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
		n = writing ? write (fd, data, count) : read (fd, data, count);
	}
	return n < 0 ? -errno : n;
}

/* ---- Requests that wait ---- */

/* event () hears of EVENTS at FD, as WHOSE.  */
static void watch (int fd, uint32_t events, void *whose)
{
	struct epoll_event e = { events, { .ptr = whose } };
	epoll_ctl (epoll, EPOLL_CTL_ADD, fd, &e);
}

/* Does what L asks for, if that is possible by now: its answer at OUT, and 0 or
   the error; else LATER.  */
static int attempt (struct later *l)
{
	ssize_t n;

	if (l->type == Tlopen) {
		struct file *f = file (l->file);
		struct stat s;
		if (!f)
			return -EBADF;
		f->io = open (by_number (f->path), l->flags);
		if (f->io < 0)
			return errno == ENXIO ? LATER : -errno;
		fstat (f->io, &s);
		put_qid (&s);
		put (0, 4);
		return 0;
	}
	if (l->type == Tread) {
		n = move (l->fd, out + 4, l->count, false);
		if (n < 0)
			return n == -EAGAIN ? LATER : n;
		put (n, 4);
		out += n;
		return 0;
	}
	while (l->done < l->count) {
		n = move (l->fd, l->data + l->done, l->count - l->done, true);
		if (n == -EAGAIN)
			return LATER;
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
static void look (struct later *l)
{
	static uint8_t reply[MSIZE];
	int e;

	out = reply + 7;
	e = attempt (l);
	if (e == LATER)
		return;
	finish (reply, l->type, l->tag, e);
	leave (l);
	send_to (send_files, reply, out - reply);
}

/* A request for the FIFO that is number N, open as FD or to be opened with
   FLAGS: done at once, or it waits.  */
static int fifo (uint8_t type, uint16_t tag, uint32_t n, int fd, int flags,
		 const uint8_t *data, uint32_t count)
{
	struct later *l = calloc (1, sizeof *l + (data ? count : 0));
	int e;

	*l = (struct later) { .fd = fd, .tag = tag, .type = type, .file = n,
			      .count = count, .flags = flags };
	if (data)
		memcpy (l->data, data, count);
	e = attempt (l);
	if (e != LATER) {
		free (l);
		return e;
	}
	l->next = laters;
	laters = l;
	if (fd < 0) {
		/* Nothing tells when a FIFO gets its reader: we ask again after
		   10 ms each time.  */
		struct itimerspec t = { { 0, 10000000 }, { 0, 10000000 } };
		timerfd_settime (timer, 0, &t, NULL);
	} else {
		l->fd = dup (fd);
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
		if (s && *index < s->run->files && s->fd[*index] >= 0)
			return open (by_number (s->fd[*index]), O_PATH | O_CLOEXEC);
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
		return fifo (Tlopen, tag, n, -1, flags | O_NONBLOCK, NULL, 0);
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
	if (lseek (f->io, offset, SEEK_SET) < 0)
		return -errno;
	long n = syscall (SYS_getdents64, f->io, buf, room < sizeof buf ? room : sizeof buf);
	if (n < 0)
		return -errno;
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

/* Where the next data, or the next hole, begins.  (Our own question: with it a
   program steps over a hole that it would read for hours.  Asked by an open
   file of its own, as F's may be the program's starter's, too.)  */
static int seek (struct file *f)
{
	off_t offset = get (8);
	int whence = get (4), fd = open (by_number (f->path), O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return -EOPNOTSUPP;
	offset = lseek (fd, offset, whence);
	int e = offset < 0 ? -errno : 0;
	close (fd);
	put (offset, 8);
	return e;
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

static int write_file (uint8_t type, uint16_t tag, uint32_t n, struct file *f)
{
	off_t offset = get (8);
	uint32_t count = get (4);
	struct start *s;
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
	s = f->start ? start_of (f->start) : NULL;
	if (s && (s->next_byte[f->index] == offset || s->run->file[f->index].flags & O_APPEND)) {
		/* It writes on where it stands: so where the open file stands,
		   which other programs may have, too (make -j's output).  */
		k = write (f->io, in, count);
		if (k > 0)
			s->next_byte[f->index] = offset + k;
	} else
		k = pwrite (f->io, in, count, offset);
	if (k < 0)
		return -errno;
	put (k, 4);
	return 0;
}

static int read_file (uint8_t type, uint16_t tag, uint32_t n, struct file *f)
{
	uint64_t offset = get (8);
	uint32_t count = get (4);
	ssize_t k;

	if (count > MSIZE - 11)
		count = MSIZE - 11;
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
			send_to (send_files, part, sizeof part);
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
	case Tlseek:
		return seek (f);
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
			send_to (send_files, replies, reply - replies);
			reply = replies;
		}
	}
	if (reply > replies)
		send_to (send_files, replies, reply - replies);
}

/* ---- Programs ---- */

static void tell (struct start *s)
{
	s->told = true;
	s->run->id = ++last_id;
	for (int i = 0; i < s->fds; i++) {
		s->next_byte[i] = s->run->file[i].position;
		/* (The same open file as an earlier one: once is enough, and
		   twice would keep a pipe open.)  */
		if (s->run->file[i].same >= 0) {
			close (s->fd[i]);
			s->fd[i] = -1;
		}
	}
	send_to (send_control, s->run, s->run->size);
}

static void end_start (struct start *s)
{
	struct start **p = &starts;
	while (*p != s)
		p = &(*p)->next;
	*p = s->next;
	for (int i = 0; i < s->fds; i++)
		if (s->fd[i] >= 0)
			close (s->fd[i]);
	close (s->socket);
	free (s->run);
	free (s);
}

/* S's starter has sent something, or is gone.  */
static void hear (struct start *s)
{
	union { struct cmsghdr h; char room[CMSG_SPACE (FILES * sizeof (int))]; } c;
	uint32_t signal;
	ssize_t n;

	if (s->told) {
		n = read (s->socket, &signal, sizeof signal);
		/* It was killed: so is the program.  (What that has started
		   goes on, as anywhere.)  */
		struct tell t = { sizeof t, s->run->id, n == sizeof signal ? signal : SIGKILL };
		send_to (send_control, &t, sizeof t);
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
	if (s->have >= sizeof *s->run && s->have == s->run->size && ready)
		tell (s);
}

static void greet (void)
{
	int fd = accept4 (listener, NULL, NULL, SOCK_CLOEXEC);
	if (fd < 0)
		return;
	struct start *s = calloc (1, sizeof *s);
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
			ready = true;
			for (s = starts; s; s = next) {
				next = s->next;
				if (!s->told && s->have >= sizeof *s->run && s->have == s->run->size)
					tell (s);
			}
		} else if (s) {
			for (int i = 0; i < s->fds; i++)
				/* Where the program has left a file that it
				   read, or in which it went to and fro.  */
				if (s->fd[i] >= 0 && held.e.position[i] >= 0 && held.e.position[i] != s->next_byte[i])
					lseek (s->fd[i], held.e.position[i], SEEK_SET);
			if (write (s->socket, &held.e.status, sizeof held.e.status)) {}
			end_start (s);
		}
	}
}

/* ---- Node ---- */

/* Something has happened at one of our files.  (One a turn: what is done about
   it may take others from the list.)  */
static void event (uv_poll_t *p, int status, int events)
{
	struct epoll_event e;
	struct later *l, *next;
	uint64_t times;

	(void) p, (void) status, (void) events;
	if (epoll_wait (epoll, &e, 1, 0) < 1)
		return;
	if (e.data.ptr == &listener)
		greet ();
	else if (e.data.ptr == &timer) {
		bool any = false;
		if (read (timer, &times, sizeof times) < 0)
			return;
		for (l = laters; l; l = next) {
			next = l->next;
			if (l->fd < 0) {
				any = true;
				look (l);
			}
		}
		if (!any)
			timerfd_settime (timer, 0, &(struct itimerspec) { 0 }, NULL);
	} else {
		for (l = laters; l && l != e.data.ptr; l = l->next)
			;
		if (l)
			look (l);
		else
			hear (e.data.ptr);
	}
}

/* files (bytes), control (bytes): what the machine sent on either connection.
   */
static napi_value take (napi_env env, napi_callback_info info)
{
	napi_value v;
	size_t n = 1, size;
	void *data, *to;

	napi_get_cb_info (env, info, &n, &v, NULL, &to);
	napi_get_typedarray_info (env, v, NULL, &size, &data, NULL, NULL);
	((void (*) (const uint8_t *, size_t)) to) (data, size);
	return NULL;
}

/* attach (SOCKET, FILES, CONTROL): the socket on which starters call; the
   functions that send to the machine on either connection.  */
static napi_value attach (napi_env e, napi_callback_info info)
{
	static uv_poll_t p;
	napi_value v[3], name;
	uv_loop_t *loop;
	size_t n = 3;

	env = e;
	napi_get_cb_info (env, info, &n, v, NULL, NULL);
	napi_get_value_int32 (env, v[0], &listener);
	napi_create_reference (env, v[1], 1, &send_files);
	napi_create_reference (env, v[2], 1, &send_control);
	napi_create_string_utf8 (env, "machine", NAPI_AUTO_LENGTH, &name);
	napi_async_init (env, NULL, name, &context);
	umask (0);
	fcntl (listener, F_SETFL, O_NONBLOCK);
	epoll = epoll_create1 (EPOLL_CLOEXEC);
	timer = timerfd_create (CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	watch (listener, EPOLLIN, &listener);
	watch (timer, EPOLLIN, &timer);
	napi_get_uv_event_loop (env, &loop);
	uv_poll_init (loop, &p, epoll);
	uv_poll_start (&p, UV_READABLE, event);
	return NULL;
}

NAPI_MODULE_INIT ()
{
	napi_property_descriptor all[] = {
		{ "attach", NULL, attach, NULL, NULL, NULL, napi_default, NULL },
		{ "files", NULL, take, NULL, NULL, NULL, napi_default, take_files },
		{ "control", NULL, take, NULL, NULL, NULL, napi_default, take_control },
	};
	napi_define_properties (env, exports, 3, all);
	return exports;
}
