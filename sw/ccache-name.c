/* ccache-name REAL ARG...: ccache's prefix command (CCACHE_PREFIX) in
 * swbuild's compile cache (swbuild's ccache_links, ccache_env): REAL, a
 * compiler where the cache puts it, /sw/.build/ccache/PKG/NAME, run with
 * ARGs as /sw/PKG/bin/NAME, its path in a phase without the cache, where
 * ccache is now: gcc finds its programs and headers relative to the name
 * it is run by, and records their paths (debug information's headers).
 * Anything else is run as it is. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    static const char pre[] = "/sw/.build/ccache/";
    static char name[4096];
    if (argc < 2) {
        fputs("usage: ccache-name COMPILER [ARG...]\n", stderr);
        return 127;
    }
    const char *real = argv[1], *rest = real + sizeof pre - 1, *slash;
    if (!strncmp(real, pre, sizeof pre - 1) && (slash = strchr(rest, '/'))
        && snprintf(name, sizeof name, "/sw/%.*s/bin%s", (int)(slash - rest), rest, slash) < (int)sizeof name)
        argv[1] = name;
    execv(real, argv + 1);
    perror(real);
    return 127;
}
