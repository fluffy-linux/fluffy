/*
 * curl-stub.h: libcurl, as much of it as libfluffy's registry client uses
 * (the easy and multi interfaces), stubbed: a harness that includes it
 * interposes these functions (libfluffy.so calls them through its PLT),
 * and no request leaves the process.  The harness says what each request
 * is answered with, stub_answer(E, &STATUS, &CODE, &BODY, &LEN): the HTTP
 * status (0 for none), libcurl's result (7 a connection refused, 28 a
 * timeout...) and the body.  The stub hands it over as libcurl would: to
 * the write callback, or to the FILE * it was given; with FAILONERROR, a
 * status of 400 or more is error 22 and no body; a resumed transfer
 * answered 200 is error 33; one cut short (CODE not 0) hands over the
 * body it got first.
 *
 * The oracle beyond the sanitizers: every request's URL and header lines
 * are printable, no CR or LF in any, which would let what a registry
 * sent (its token, in Authorization) add header lines to a request of its
 * own.  A violation aborts, saying which.
 *
 * The clock is the stub's too: CLOCK_MONOTONIC, which curl_multi_poll and
 * sleep move on, so that retries' waits take no time.
 */
#include <stdarg.h>
#include <sys/syscall.h>
#include <time.h>
#define CURL_DISABLE_TYPECHECK
#include <curl/curl.h>

static long long fake_ms = 1000000;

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
            fprintf(stderr, "curl stub: a request's %s holds byte 0x%02x: %s\n", what, (unsigned char)*p, s);
            abort();
        }
}

static void stub_answer(const struct easy *e, long *status, int *rc, const char **body, size_t *blen);

/* answer: the request E answered as the harness says (stub_answer), as
 * libcurl would hand it over. */
static void answer(struct easy *e)
{
    printable("URL", e->url ? e->url : "");
    for (struct curl_slist *l = e->headers; l; l = l->next)
        printable("header", l->data);
    long status = 0;
    int rc = 0;
    const char *body = "";
    size_t blen = 0;
    stub_answer(e, &status, &rc, &body, &blen);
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

/* ---- the clock ---- */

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

