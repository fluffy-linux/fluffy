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
 * The stub answers as libcurl does: a body to the write callback, or to
 * the FILE* it was given; with FAILONERROR, a status of 400 or more is
 * error 22 and no body; a resumed transfer answered 200 is error 33; one
 * cut short (CODE not 0) hands over the body it got first.
 *
 * The oracle beyond the sanitizers: every request's URL and header lines
 * are printable, no CR or LF in any, which would let what the registry
 * sent (its token, in Authorization) add header lines to a request of its
 * own.  A violation aborts, saying which.
 *
 * Stubbed: libcurl; the clock (CLOCK_MONOTONIC, curl_multi_poll and
 * sleep move it on, so retries' waits take no time); syncfs (harness.h);
 * uname (from SETUP); mkstemp (in the working directory, fuzz/jail's: not
 * /tmp).  Nothing leaves the process but files in the working directory.
 */
#include "harness.h"
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <time.h>
#define CURL_DISABLE_TYPECHECK
#include <curl/curl.h>
#include "libfluffy.h"

static struct parts P;
static int next_part;
static char machine[65], release[65];
static long long fake_ms = 1000000;

/* ---- the stub libcurl ---- */

struct easy {
    const char *url, *userpwd;
    struct curl_slist *headers;
    curl_write_callback write;
    void *data, *priv;
    curl_xferinfo_callback progress;
    void *progress_data;
    curl_off_t resume;
    long fail, code;
    CURLcode result;
    curl_off_t size;
};

struct multi {
    struct easy **h;
    size_t n;
    CURLMsg *msgs;
    size_t nmsgs, next;
};

CURLcode curl_global_init(long flags)
{
    (void)flags;
    return CURLE_OK;
}

CURL *curl_easy_init(void)
{
    return calloc(1, sizeof(struct easy));
}

void curl_easy_reset(CURL *e)
{
    memset(e, 0, sizeof(struct easy));
}

void curl_easy_cleanup(CURL *e)
{
    free(e);
}

const char *curl_easy_strerror(CURLcode rc)
{
    (void)rc;
    return "stub libcurl";
}

CURLcode curl_easy_setopt(CURL *h, CURLoption opt, ...)
{
    struct easy *e = h;
    va_list ap;
    va_start(ap, opt);
    switch (opt) {
    case CURLOPT_URL: e->url = va_arg(ap, const char *); break;
    case CURLOPT_USERPWD: e->userpwd = va_arg(ap, const char *); break;
    case CURLOPT_HTTPHEADER: e->headers = va_arg(ap, struct curl_slist *); break;
    case CURLOPT_WRITEFUNCTION: e->write = va_arg(ap, curl_write_callback); break;
    case CURLOPT_WRITEDATA: e->data = va_arg(ap, void *); break;
    case CURLOPT_PRIVATE: e->priv = va_arg(ap, void *); break;
    case CURLOPT_XFERINFOFUNCTION: e->progress = va_arg(ap, curl_xferinfo_callback); break;
    case CURLOPT_XFERINFODATA: e->progress_data = va_arg(ap, void *); break;
    case CURLOPT_RESUME_FROM_LARGE: e->resume = va_arg(ap, curl_off_t); break;
    case CURLOPT_FAILONERROR: e->fail = va_arg(ap, long); break;
    default: break;
    }
    va_end(ap);
    return CURLE_OK;
}

CURLcode curl_easy_getinfo(CURL *h, CURLINFO info, ...)
{
    struct easy *e = h;
    va_list ap;
    CURLcode rc = CURLE_OK;
    va_start(ap, info);
    if (info == CURLINFO_PRIVATE)
        *va_arg(ap, char **) = e->priv;
    else if (info == CURLINFO_RESPONSE_CODE)
        *va_arg(ap, long *) = e->code;
    else if (info == CURLINFO_SIZE_DOWNLOAD_T)
        *va_arg(ap, curl_off_t *) = e->size;
    else
        rc = CURLE_UNKNOWN_OPTION;
    va_end(ap);
    return rc;
}

CURLM *curl_multi_init(void)
{
    return calloc(1, sizeof(struct multi));
}

CURLMcode curl_multi_cleanup(CURLM *h)
{
    struct multi *m = h;
    free(m->h);
    free(m->msgs);
    free(m);
    return CURLM_OK;
}

CURLMcode curl_multi_add_handle(CURLM *h, CURL *e)
{
    struct multi *m = h;
    m->h = realloc(m->h, (m->n + 1) * sizeof(*m->h));
    m->h[m->n++] = e;
    return CURLM_OK;
}

CURLMcode curl_multi_remove_handle(CURLM *h, CURL *e)
{
    struct multi *m = h;
    for (size_t i = 0; i < m->n; i++)
        if (m->h[i] == e) {
            m->h[i] = m->h[--m->n];
            break;
        }
    return CURLM_OK;
}

/* printable: abort unless S is printable ASCII, no CR, no LF. */
static void printable(const char *what, const char *s)
{
    for (const char *p = s; *p; p++)
        if ((unsigned char)*p < 0x20 || (unsigned char)*p >= 0x7f) {
            fprintf(stderr, "registry: a request's %s holds byte 0x%02x: %s\n", what, (unsigned char)*p, s);
            abort();
        }
}

/* answer: the request E answered by the input's next part, as libcurl
 * would hand it over. */
static void answer(struct easy *e)
{
    printable("URL", e->url ? e->url : "");
    for (struct curl_slist *l = e->headers; l; l = l->next)
        printable("header", l->data);
    const char *a = next_part < MAX_PARTS && P.p[next_part][0] ? P.p[next_part] : "0 7\n";
    size_t alen = next_part < MAX_PARTS && P.p[next_part][0] ? P.n[next_part] : 4;
    next_part++;
    long status = 0;
    int rc = 0;
    const char *nl = memchr(a, '\n', alen);
    const char *body = nl ? nl + 1 : a + alen;
    size_t blen = (size_t)(a + alen - body);
    sscanf(a, "%ld %d", &status, &rc);
    e->code = status;
    e->size = 0;
    e->result = (CURLcode)rc;
    if (e->fail && status >= 400) {
        e->result = CURLE_HTTP_RETURNED_ERROR;
        return;
    }
    if (e->resume > 0 && status == 200) {
        e->result = CURLE_RANGE_ERROR;
        return;
    }
    /* (A transfer cut short, CODE not 0, hands over what came before.) */
    size_t took = e->write ? e->write((char *)body, 1, blen, e->data) : fwrite(body, 1, blen, (FILE *)e->data);
    if (took != blen && rc == 0)
        e->result = CURLE_WRITE_ERROR;
    e->size = (curl_off_t)took;
    if (e->progress && e->progress(e->progress_data, (curl_off_t)blen, (curl_off_t)took, 0, 0))
        e->result = CURLE_ABORTED_BY_CALLBACK;
}

CURLMcode curl_multi_perform(CURLM *h, int *running)
{
    struct multi *m = h;
    for (size_t i = 0; i < m->n; i++) {
        int queued = 0;
        for (size_t k = m->next; k < m->nmsgs; k++)
            queued |= m->msgs[k].easy_handle == m->h[i];
        if (queued)
            continue;
        answer(m->h[i]);
        m->msgs = realloc(m->msgs, (m->nmsgs + 1) * sizeof(*m->msgs));
        m->msgs[m->nmsgs].msg = CURLMSG_DONE;
        m->msgs[m->nmsgs].easy_handle = m->h[i];
        m->msgs[m->nmsgs].data.result = m->h[i]->result;
        m->nmsgs++;
    }
    *running = 0;
    return CURLM_OK;
}

CURLMsg *curl_multi_info_read(CURLM *h, int *queued)
{
    struct multi *m = h;
    *queued = (int)(m->nmsgs - m->next);
    if (m->next == m->nmsgs)
        return NULL;
    (*queued)--;
    return &m->msgs[m->next++];
}

CURLMcode curl_multi_poll(CURLM *h, struct curl_waitfd extra[], unsigned int n, int timeout_ms, int *numfds)
{
    (void)h, (void)extra, (void)n;
    fake_ms += timeout_ms;
    if (numfds)
        *numfds = 0;
    return CURLM_OK;
}

/* ---- the clock, the kernel, the temporary files ---- */

int clock_gettime(clockid_t clk, struct timespec *ts)
{
    if (clk != CLOCK_MONOTONIC)
        return (int)syscall(SYS_clock_gettime, clk, ts);
    ts->tv_sec = fake_ms / 1000;
    ts->tv_nsec = fake_ms % 1000 * 1000000;
    return 0;
}

unsigned int sleep(unsigned int s)
{
    fake_ms += 1000LL * s;
    return 0;
}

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
            for (size_t i = 3; i < setup.n; i++)
                if (plain(setup.v[i], TAG_CHARS))
                    fl_strv_add(&tags, setup.v[i]);
            char *t = fl_strv_join(&tags, "\n");
            free(fl_reg_image_digests("dl", t));
            free(t);
            fl_strv_free(&tags);
        } else if (!strcmp(mode, "get")) {
            size_t n = setup.n - 3;
            struct fl_strv sums = { 0 };
            long long *sizes = calloc(n + 1, sizeof(*sizes));
            for (size_t i = 3; i < setup.n; i++) {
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
