/*
 * harness.h: what every harness shares.  A harness is a persistent-mode
 * AFL++ program, built by afl-gcc-fast, which defines __AFL_LOOP and the
 * __AFL_FUZZ_ macros: one process runs input after input, from shared
 * memory (or once, from stdin, without afl-fuzz), each through the
 * functions it fuzzes, called as their callers call them.  fuzz/run
 * builds each twice: with ASan and UBSan, which abort on the first
 * fault, and with cmplog's instrumentation, for afl-fuzz -c.
 *
 * Several inputs in one: a harness that needs more than one text (a key,
 * a signature and a message) cuts its input at each SEP line; a missing
 * part is empty.  The functions read files: each part is written into a
 * memfd of its own, named by /proc/self/fd/N, so an input costs no disk
 * (fuzz/jail lets a process open its own memfds: they are reachable from
 * no path).
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>

__AFL_FUZZ_INIT();

/* No core files: this host's kernel hands every core to apport (its
 * core_pattern a pipe), RLIMIT_CORE 0 or not, which takes a second a
 * fault and makes each look like a hang to afl-fuzz.  A process that is
 * not dumpable dumps none. */
__attribute__((constructor)) static void no_core_dumps(void)
{
    prctl(PR_SET_DUMPABLE, 0);
}

/* No flushes to disk (libmount's fsync when it replaces an fstab,
 * fl_reg_get's syncfs): an input needs no durability, and a flush per
 * input, syncfs's of the whole file system above all, would be most of
 * the time, and every other build's I/O too. */
int fsync(int fd)
{
    (void)fd;
    return 0;
}
int fdatasync(int fd)
{
    (void)fd;
    return 0;
}
int syncfs(int fd)
{
    (void)fd;
    return 0;
}

#define SEP "\n%%\n"
#define MAX_PARTS 16

struct parts {
    const char *p[MAX_PARTS];
    size_t n[MAX_PARTS];
};

/* cut: BUF's LEN bytes cut at each SEP into P (each part NUL-ended, in a
 * copy that lives until the next cut); NPARTS parts at most, the last
 * holding the rest. */
__attribute__((unused)) static void cut(const unsigned char *buf, size_t len, struct parts *P, int nparts)
{
    static char *copy;
    free(copy);
    copy = malloc(len + 1);
    if (!copy)
        abort();
    memcpy(copy, buf, len);
    copy[len] = '\0';
    char *s = copy, *end = copy + len;
    for (int i = 0; i < MAX_PARTS; i++) {
        P->p[i] = "";
        P->n[i] = 0;
    }
    for (int i = 0; i < nparts && s <= end; i++) {
        char *e = i + 1 < nparts ? memmem(s, (size_t)(end - s), SEP, strlen(SEP)) : NULL;
        if (!e)
            e = end;
        *e = '\0';
        P->p[i] = s;
        P->n[i] = (size_t)(e - s);
        s = e + strlen(SEP);
    }
}

/* file_of: N bytes of P as the file of SLOT (a memfd, made once), its
 * name, /proc/self/fd/FD, in a buffer of the slot's own. */
__attribute__((unused)) static const char *file_of(int slot, const void *p, size_t n)
{
    static int fd[MAX_PARTS];
    static char name[MAX_PARTS][32];
    if (!fd[slot]) {
        fd[slot] = memfd_create("fuzz", MFD_CLOEXEC);
        if (fd[slot] < 0)
            abort();
        snprintf(name[slot], sizeof(name[slot]), "/proc/self/fd/%d", fd[slot]);
    }
    if (ftruncate(fd[slot], 0) < 0 || pwrite(fd[slot], p, n, 0) != (ssize_t)n)
        abort();
    return name[slot];
}
