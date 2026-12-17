/*
 * libfluffy-private.h: helpers of libfluffy's own sources (libfluffy.c,
 * libfluffy-core.c), not part of its interface.
 */
#ifndef LIBFLUFFY_PRIVATE_H
#define LIBFLUFFY_PRIVATE_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Out of memory is the one failure no caller can do better with: said,
 * and the process ends. */
static inline void *need(void *p)
{
    if (!p) {
        fputs("libfluffy: out of memory\n", stderr);
        abort();
    }
    return p;
}
static inline char *sdup(const char *s)
{
    return need(strdup(s ? s : ""));
}
static inline char *fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
static inline char *fmt(const char *f, ...)
{
    va_list ap;
    char *s;
    va_start(ap, f);
    if (vasprintf(&s, f, ap) < 0)
        s = NULL;
    va_end(ap);
    return need(s);
}



/* is_hex64: whether S's N bytes are 64 lowercase hex digits. */
static inline int is_hex64(const char *s, size_t n)
{
    return n == 64 && strspn(s, "0123456789abcdef") >= 64;
}

#endif
