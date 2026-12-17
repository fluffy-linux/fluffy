/*
 * signify: fl_signify_verify on a public key, a signature and a message,
 * as swctl's world_check calls it on a world it has just fetched: the
 * trust boundary of an upgrade.  The input is PUB, SIG and MSG, SEP
 * between them.  The seeds are signify's own files (a key made for the
 * seeds, its signatures; and the world signing key's), so the verify
 * itself runs, not only the parsing in front of it.
 *
 * Nothing stubbed: it reads three files and calls libcrypto.
 */
#include "harness.h"
#include "libfluffy.h"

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
    }
    return 0;
}
