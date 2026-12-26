/* A system call as Zig's own functions make it, by the C library: its
 * result, or -errno (wland-relay.zig-c.py). */
#include <errno.h>
#include <stdint.h>
#include <unistd.h>

uintptr_t zig_syscall(uintptr_t n, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d, uintptr_t e, uintptr_t f)
{
    int old = errno;
    long r = syscall(n, a, b, c, d, e, f);
    if (r == -1) {
        r = -errno;
        errno = old;
    }
    return r;
}
