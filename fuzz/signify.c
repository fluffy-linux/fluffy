/*
 * signify: fl_signify_verify on a public key, a signature and a message,
 * as swctl's world_check calls it on a world it has just fetched: the
 * trust boundary of an upgrade.  The input is PUB, SIG and MSG, SEP
 * between them.  The seeds are signify's own files (a key made for the
 * seeds, its signatures; and the world signing key's), so the verify
 * itself runs, not only the parsing in front of it.
 *
 * Beyond the sanitizers: a good verdict only for files in the one form
 * signify writes (form(), written here apart from libfluffy's reader):
 * "untrusted comment: ", a comment of 1 to 1023 bytes with no CR or NUL,
 * a newline, one line of base64 of the key's 42 bytes or the
 * signature's 74, a newline, nothing after.
 *
 * Nothing stubbed: it reads three files and calls libcrypto.
 */
#include "harness.h"
#include "libfluffy.h"

/* form: whether the N bytes at P are a signify file of LEN bytes, in the
 * form signify writes. */
static int form(const char *p, size_t n, size_t len)
{
    const char *hdr = "untrusted comment: ", *nl = memchr(p, '\n', n);
    size_t cl = nl ? (size_t)(nl - p) : 0, bl = (len + 2) / 3 * 4;
    if (!nl || cl <= strlen(hdr) || cl - strlen(hdr) > 1023 || strncmp(p, hdr, strlen(hdr)) ||
        memchr(p, '\r', cl) || memchr(p, '\0', cl) || n != cl + 1 + bl + 1 || p[n - 1] != '\n')
        return 0;
    for (size_t i = 0; i < bl; i++)
        if (!strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=", nl[1 + i]) || !nl[1 + i])
            return 0;
    return 1;
}

int main(void)
{
    while (__AFL_LOOP(10000)) {
        struct parts P;
        cut(__AFL_FUZZ_TESTCASE_BUF, __AFL_FUZZ_TESTCASE_LEN, &P, 3);
        const char *pub = file_of(0, P.p[0], P.n[0]), *sig = file_of(1, P.p[1], P.n[1]);
        const char *msg = file_of(2, P.p[2], P.n[2]);
        int ok = fl_signify_verify(pub, msg, sig);
        if (ok != 0 && ok != 1)
            abort();
        if (ok && (!form(P.p[0], P.n[0], 42) || !form(P.p[1], P.n[1], 74))) {
            fprintf(stderr, "signify: a good verdict on files not in signify's form\n");
            abort();
        }
    }
    return 0;
}
