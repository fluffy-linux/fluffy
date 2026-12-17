/*
 * registry: what libfluffy reads from an OCI registry, which is untrusted
 * (a world is trusted by its signature and an image by its sha256, never
 * by where they came from).  libfluffy speaks HTTP through libcurl's multi
 * interface; here libcurl is a stub, its functions interposed (libfluffy.so
 * calls them through its PLT, as the library swctl links does), and the
 * input is every answer the registry gives:
 *
 *   SETUP, then one answer per request, in the order libfluffy makes them
 *   (the token's first); SEP between parts.  An answer is "STATUS CODE"
 *   (the HTTP status, 0 for none, and libcurl's result: 7 a connection
 *   refused, 28 a timeout...), a newline, and the body.  Answers run out
 *   as connections refused ("0 7").
 *
 *   SETUP is "MODE MACHINE RELEASE ARG...", the kernel uname() gives:
 *     manifest TAG      fl_reg_manifest (an index: the platform's world
 *                       by the kernel), then fl_reg_layer of both layers
 *     digests TAG...    fl_reg_image_digests
 *     get SUM,SIZE...   fl_reg_get of images img0, img1... here, each
 *                       of its sha256 and its size (X-fluffy.size's)
 *
 * The stub (fuzz/curl-stub.h) answers as libcurl does, and aborts on a
 * request whose URL or header lines hold a CR or an LF: what the
 * registry sent (its token, in Authorization) adding header lines of its
 * own.
 *
 * Stubbed: libcurl and the clock (curl-stub.h); syncfs (harness.h);
 * uname (from SETUP); mkstemp (in the working directory, fuzz/jail's: not
 * /tmp).  Nothing leaves the process but files in the working directory.
 */
#include "harness.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include "curl-stub.h"
#include "libfluffy.h"

static struct parts P;
static int next_part;
static char machine[65], release[65];

/* stub_answer: each request answered by the input's next part, "STATUS
 * CODE", a newline, the body; once they run out, a connection refused. */
static void stub_answer(const struct easy *e, long *status, int *rc, const char **body, size_t *blen)
{
    (void)e;
    const char *a = next_part < MAX_PARTS && P.p[next_part][0] ? P.p[next_part] : "0 7\n";
    size_t alen = next_part < MAX_PARTS && P.p[next_part][0] ? P.n[next_part] : 4;
    next_part++;
    const char *nl = memchr(a, '\n', alen);
    *body = nl ? nl + 1 : a + alen;
    *blen = (size_t)(a + alen - *body);
    sscanf(a, "%ld %d", status, rc);
}

/* ---- the kernel, the temporary files ---- */

int uname(struct utsname *u)
{
    memset(u, 0, sizeof(*u));
    snprintf(u->sysname, sizeof(u->sysname), "Linux");
    snprintf(u->machine, sizeof(u->machine), "%s", machine);
    snprintf(u->release, sizeof(u->release), "%s", release);
    return 0;
}

/* (libfluffy's templates are /tmp/tmp.XXXXXXXXXX: here, tmp.XXXXXXXXXX in
 * the working directory, which fits the same buffer.) */
int mkstemp(char *t)
{
    static unsigned long seq;
    if (strncmp(t, "/tmp/", 5))
        abort();
    snprintf(t, strlen(t) + 1, "tmp.%06lu", seq++ % 1000000);
    return open(t, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
}

/* plain: whether S is all of SET's characters, and not empty: a
 * caller's tag or sum, as swctl and swbuild check theirs before. */
static int plain(const char *s, const char *set)
{
    return *s && strspn(s, set) == strlen(s);
}
#define TAG_CHARS "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-"
/* Tags or images a run asks for, at most: thousands, each tried six
 * times, took seconds an input, which afl-fuzz took for hangs. */
#define MANY 32

int main(void)
{
    mkdir("dl", 0755);
    while (__AFL_LOOP(1000)) {
        cut(__AFL_FUZZ_TESTCASE_BUF, __AFL_FUZZ_TESTCASE_LEN, &P, MAX_PARTS);
        next_part = 1;
        struct fl_strv setup = { 0 };
        fl_strv_split(&setup, P.p[0], ' ');
        if (setup.n < 3) {
            fl_strv_free(&setup);
            continue;
        }
        snprintf(machine, sizeof(machine), "%s", setup.v[1]);
        snprintf(release, sizeof(release), "%s", setup.v[2]);
        fl_registry_use("ghcr.io/fluffy-linux/sw", "");
        const char *mode = setup.v[0];
        if (!strcmp(mode, "manifest") && setup.n == 4 &&
            (plain(setup.v[3], TAG_CHARS) ||
             (!strncmp(setup.v[3], "sha256:", 7) && plain(setup.v[3] + 7, "0123456789abcdef")))) {
            char *m = NULL, sum[65];
            long long size;
            if (fl_reg_manifest(setup.v[3], &m) == 0) {
                fl_reg_layer(m, "application/vnd.fluffy.fstab", sum, &size);
                fl_reg_layer(m, "application/vnd.fluffy.signify", sum, &size);
            }
            free(m);
        } else if (!strcmp(mode, "digests")) {
            struct fl_strv tags = { 0 };
            for (size_t i = 3; i < setup.n && tags.n < MANY; i++)
                if (plain(setup.v[i], TAG_CHARS))
                    fl_strv_add(&tags, setup.v[i]);
            char *t = fl_strv_join(&tags, "\n");
            free(fl_reg_image_digests("dl", t));
            free(t);
            fl_strv_free(&tags);
        } else if (!strcmp(mode, "get")) {
            size_t n = setup.n - 3 < MANY ? setup.n - 3 : MANY;
            struct fl_strv sums = { 0 };
            long long *sizes = calloc(n + 1, sizeof(*sizes));
            for (size_t i = 3; i < 3 + n; i++) {
                char *comma = strchr(setup.v[i], ',');
                if (comma)
                    *comma = '\0';
                if (!comma || strlen(setup.v[i]) != 64 || !plain(setup.v[i], "0123456789abcdef") ||
                    fl_size_of(comma + 1, &sizes[sums.n]) < 0)
                    n = 0;
                fl_strv_add(&sums, setup.v[i]);
            }
            struct fl_strv files = { 0 };
            for (size_t i = 0; i < n; i++) {
                char f[32];
                snprintf(f, sizeof(f), "img%zu", i);
                fl_strv_add(&files, f);
            }
            fl_reg_get(files.v, sums.v, sizes, files.n);
            for (size_t i = 0; i < files.n; i++)
                unlink(files.v[i]);
            fl_strv_free(&files);
            fl_strv_free(&sums);
            free(sizes);
        }
        fl_strv_free(&setup);
    }
    return 0;
}
