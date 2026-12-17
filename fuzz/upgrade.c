/*
 * upgrade: swctl upgrade on a bare root of the harness's own, the world
 * the input: the registry (libcurl stubbed, fuzz/curl-stub.h) serves it as
 * a world signed by the root's trusted key, a key the harness makes and
 * signs each input with, so that swctl verifies it (world_check), checks
 * its lines (world_check_lines), and installs it: the group system, the
 * package system and all it NEEDS (install_set), the selection written
 * and read again; then the run stops before the change (swctl-run.h says
 * what is stubbed or stopped).
 *
 * The registry: the token; ghcr.io/fluffy-linux/sw:main's manifest, its
 * layers the world (application/vnd.fluffy.fstab) and its signature, each
 * by its sha256 and size; their blobs; anything else 404.  Stubbed too:
 * mkstemp (in the working directory, fuzz/jail's: not /tmp).
 */
#include "harness.h"
#include <fcntl.h>
#include <openssl/evp.h>
#include "curl-stub.h"
#include "swctl-run.h"

static EVP_PKEY *key;
static unsigned char keynum[8] = "fuzzfuzz";
static char *world, *sig, *manifest, wsum[65], ssum[65];
static size_t wlen, slen;

/* signify: "untrusted comment: COMMENT", then the base64 of "Ed", the
 * keynum and BYTES (N), as signify writes a key or a signature;
 * malloc'd. */
static char *signify(const char *comment, const unsigned char *bytes, size_t n)
{
    unsigned char raw[74], b64[101];
    memcpy(raw, "Ed", 2);
    memcpy(raw + 2, keynum, 8);
    memcpy(raw + 10, bytes, n);
    EVP_EncodeBlock(b64, raw, (int)(10 + n));
    return xasprintf("untrusted comment: %s\n%s\n", comment, b64);
}

static void sha256(const void *p, size_t n, char *hex)
{
    unsigned char md[32];
    unsigned int len;
    EVP_Digest(p, n, md, &len, EVP_sha256(), NULL);
    for (int i = 0; i < 32; i++)
        sprintf(hex + 2 * i, "%02x", md[i]);
}

static void stub_answer(const struct easy *e, long *status, int *rc, const char **body, size_t *blen)
{
    const char *u = e->url;
    char *w = xasprintf("/blobs/sha256:%s", wsum), *s = xasprintf("/blobs/sha256:%s", ssum);
    *rc = 0;
    *status = 200;
    if (strstr(u, "/token?")) {
        *body = "{\"token\":\"T1\"}";
    } else if (strstr(u, "/v2/fluffy-linux/sw/manifests/main")) {
        *body = manifest;
    } else if (strstr(u, w)) {
        *body = world;
        *blen = wlen;
    } else if (strstr(u, s)) {
        *body = sig;
        *blen = slen;
    } else {
        *status = 404;
        *body = "{}";
    }
    if (*body != world && *body != sig)
        *blen = strlen(*body);
    free(w), free(s);
}

/* (swctl's templates are /tmp/tmp.XXXXXXXXXX: here, tmp.XXXXXXXXXX in the
 * working directory, which fits the same buffer.) */
int mkstemp(char *t)
{
    static unsigned long seq;
    if (strncmp(t, "/tmp/", 5))
        abort();
    snprintf(t, strlen(t) + 1, "tmp.%06lu", seq++ % 1000000);
    return open(t, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
}

int main(void)
{
    char cwd[4096];
    unsigned char pub[32];
    size_t publen = sizeof(pub);
    key = EVP_PKEY_Q_keygen(NULL, NULL, "ED25519");
    if (!key || EVP_PKEY_get_raw_public_key(key, pub, &publen) != 1)
        abort();
    mkdir("root", 0755), mkdir("root/etc", 0755), mkdir("root/etc/sw", 0755);
    mkdir("root/var", 0755), mkdir("root/var/sw", 0755);
    FILE *p = fopen("root/etc/sw/test.fstab.pub", "w"), *i = fopen("root/etc/sw/test.fstab.image", "w");
    char *pubtext = signify("fuzz key public key", pub, 32);
    if (!p || !i)
        abort();
    fputs(pubtext, p);
    fputs("ghcr.io/fluffy-linux/sw:main\n", i);
    fclose(p), fclose(i), free(pubtext);
    if (!getcwd(cwd, sizeof(cwd) - 8))
        abort();
    setenv("FLUFFY", strcat(cwd, "/root"), 1);
    while (__AFL_LOOP(1000)) {
        unsigned char *buf = __AFL_FUZZ_TESTCASE_BUF, s[64];
        size_t slen64 = sizeof(s);
        wlen = __AFL_FUZZ_TESTCASE_LEN;
        world = malloc(wlen + 1);
        memcpy(world, buf, wlen);
        world[wlen] = '\0';
        EVP_MD_CTX *ctx = EVP_MD_CTX_new();
        if (EVP_DigestSignInit_ex(ctx, NULL, NULL, NULL, NULL, key, NULL) != 1 ||
            EVP_DigestSign(ctx, s, &slen64, (unsigned char *)world, wlen) != 1)
            abort();
        EVP_MD_CTX_free(ctx);
        sig = signify("verify with test.fstab.pub", s, 64);
        slen = strlen(sig);
        sha256(world, wlen, wsum);
        sha256(sig, slen, ssum);
        manifest = xasprintf("{\"schemaVersion\":2,\"mediaType\":\"application/vnd.oci.image.manifest.v1+json\",\"layers\":["
                             "{\"mediaType\":\"application/vnd.fluffy.fstab\",\"digest\":\"sha256:%s\",\"size\":%zu},"
                             "{\"mediaType\":\"application/vnd.fluffy.signify\",\"digest\":\"sha256:%s\",\"size\":%zu}]}",
                             wsum, wlen, ssum, slen);
        /* (A bare root, each time: no world installed, no selection.) */
        unlink("root/var/sw/fstab"), unlink("root/var/sw/fstab.sig"), unlink("root/etc/sw/fstab");
        char *argv[] = { "swctl", "upgrade", NULL };
        run(2, argv);
        free(world), free(sig), free(manifest);
    }
    return 0;
}
