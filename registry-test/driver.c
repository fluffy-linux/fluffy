/*
 * registry-test/driver.c: libfluffy's registry client, and the entry
 * points common.sh calls, each case checked against what it must give:
 * "PASS what" or "FAIL what: got ..., wanted ..." a line, and status 1 if
 * any failed.  Run by registry-test.sh as "driver PORT DIR", against
 * server.mjs on 127.0.0.1:PORT, with the contents contents.sh made in DIR
 * (the current directory), and curl trusting its certificate
 * (CURL_CA_BUNDLE).
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "libfluffy.h"

static int failed;

/* check WHAT GOT WANT: GOT (NULL: the failure's message) holds WANT. */
static void check(const char *what, const char *got, const char *want)
{
    const char *g = got ? got : fl_error();
    if (strstr(g, want)) {
        printf("PASS %s\n", what);
    } else {
        printf("FAIL %s: got \"%s\", wanted \"%s\"\n", what, g, want);
        failed = 1;
    }
}
/* check_int WHAT GOT WANT. */
static void check_int(const char *what, int got, int want)
{
    char g[32], w[32];
    snprintf(g, sizeof(g), "=%d=", got);
    snprintf(w, sizeof(w), "=%d=", want);
    check(what, g, w);
}

/* line: FILE's first line, malloc'd ("" if none). */
static char *line(const char *file)
{
    FILE *f = fopen(file, "r");
    char *l = NULL;
    size_t n = 0;
    if (!f || getline(&l, &n, f) < 0) {
        free(l);
        l = strdup("");
    }
    if (f)
        fclose(f);
    l[strcspn(l, "\n")] = '\0';
    return l;
}

/* put: TEXT written as FILE. */
static void put(const char *file, const char *text)
{
    FILE *f = fopen(file, "w");
    fputs(text, f);
    fclose(f);
}

/* use: the server's repository REPO, with TOKEN_FILE ("" for none). */
static const char *port;
static void use(const char *repo, const char *token_file)
{
    char reg[128];
    snprintf(reg, sizeof(reg), "127.0.0.1:%s/%s", port, repo);
    fl_registry_use(reg, token_file);
}

int main(int argc, char **argv)
{
    char sum[65], *m = NULL, f[256], pairs[1 << 16], l[512];
    if (argc != 3)
        return 2;
    port = argv[1];
    if (chdir(argv[2]) < 0)
        return 2;
    mkdir("out", 0755);
    char zeros[65], zs[80];
    snprintf(zeros, sizeof(zeros), "%064d", 5);
    /* (A tag's line: its layer's sum and size.) */
    snprintf(zs, sizeof(zs), "has %s 1234\n", zeros);

    /* A token refused once (the registry's first, as an expired one is),
     * renewed; asked for as a token file's user. */
    put("token", "secret\n");
    use("renew", "token");
    check("a token refused renewed", fl_reg_image_digests("out", "has\n"), zs);

    /* reg_image_digests: a tag there and one not; a manifest without
     * layers; a layer without its size; a registry's 500. */
    use("lib", "/nonexistent");
    check("image digests: one there, one not", fl_reg_image_digests("out", "has\nmissing\n"), zs);
    check("image digests: no layers", fl_reg_image_digests("out", "nolayers\n"), "has no layer");
    check("image digests: a layer without its size", fl_reg_image_digests("out", "nosize\n"), "nosize gives its layer no size");
    check("image digests: HTTP 500", fl_reg_image_digests("out", "broken\n"), "HTTP 500");

    /* No token at all (the registry's token endpoint fails). */
    use("noauth", "");
    char *nf[] = { "out/x" }, *ns[] = { zeros };
    long long nz[] = { 1 };
    check_int("reg_get without a token", fl_reg_get(nf, ns, nz, 1), -1);
    check("reg_get without a token: why", NULL, "no registry token");
    check("image digests without a token", fl_reg_image_digests("out", "has\n"), "no registry token");
    check_int("manifest without a token", fl_reg_manifest("w-good", &m), 2);

    /* A token that would end its header line (a CR, an LF): refused, as
     * no token, never sent. */
    use("crlftoken", "");
    check_int("manifest with a token holding CR LF", fl_reg_manifest("w-good", &m), 2);
    check("image digests with a token holding CR LF", fl_reg_image_digests("out", "has\n"), "no registry token");

    /* Manifests: an index, its platform's entry taken; nested too deep;
     * another platform's alone; a 500; none; a plain one; the index by its
     * digest, which is no world's. */
    use("fluffy/test", "");
    char good[65] = "";
    long long size = 0;
    struct stat st;
    check_int("manifest w-good", fl_reg_manifest("w-good", &m), 0);
    fl_reg_layer(m, "application/vnd.fluffy.fstab", good, &size);
    check_int("w-good's fstab layer: its size", stat("w.fstab", &st) == 0 && st.st_size == size, 1);
    check_int("manifest w-index", fl_reg_manifest("w-index", &m), 0);
    check("manifest w-index is the good world's", fl_reg_layer(m, "application/vnd.fluffy.fstab", sum, &size) == 0 ? sum : "", good);
    check_int("manifest w-nolayersize", fl_reg_manifest("w-nolayersize", &m), 0);
    check_int("a layer without its size", fl_reg_layer(m, "application/vnd.fluffy.fstab", sum, &size), -1);
    check_int("manifest w-deep", fl_reg_manifest("w-deep", &m), 1);
    check_int("manifest w-otherarch", fl_reg_manifest("w-otherarch", &m), 1);
    check_int("manifest w-err", fl_reg_manifest("w-err", &m), 2);
    check_int("manifest w-missing", fl_reg_manifest("w-missing", &m), 1);
    char *idx = line("index.sum"), byidx[80];
    snprintf(byidx, sizeof(byidx), "sha256:%s", idx);
    check_int("manifest of an index by its digest", fl_reg_manifest(byidx, &m), 2);
    check_int("a layer not there", fl_reg_layer("{}", "x", sum, &size), -1);

    /* Blobs, all at once: 503 then whole; cut then resumed (206); cut,
     * then a server that won't resume (curl's 33), fetched again; bytes
     * that aren't their sum; none.  The first three come whole and
     * checked, the last two fail, named. */
    pairs[0] = '\0';
    const char *kinds[] = { "flaky", "cut", "norange", "bad" };
    for (size_t i = 0; i < 4; i++) {
        snprintf(f, sizeof(f), "%s.sum", kinds[i]);
        snprintf(l, sizeof(l), "out/%s %s %d\n", kinds[i], line(f), i < 3 ? 70000 : 9);
        strcat(pairs, l);
    }
    snprintf(l, sizeof(l), "out/missing %064d 1\n", 9);
    strcat(pairs, l);
    check_int("blobs with faults", fl_reg_get_text(pairs), -1);
    check("blobs with faults: the bad and the missing named", NULL, "could not fetch out/bad out/missing");
    for (size_t i = 0; i < 3; i++) {
        snprintf(f, sizeof(f), "%s.sum", kinds[i]);
        snprintf(l, sizeof(l), "out/%s", kinds[i]);
        snprintf(pairs, sizeof(pairs), "blob %s fetched whole", kinds[i]);
        check_int(pairs, fl_check_sha256(l, line(f)), 1);
    }
    /* More than 300 at once; then all there already. */
    pairs[0] = '\0';
    FILE *ms = fopen("many.sums", "r");
    char *s = NULL;
    size_t n = 0;
    for (int i = 0; getline(&s, &n, ms) > 0; i++) {
        s[strcspn(s, "\n")] = '\0';
        snprintf(l, sizeof(l), "out/m%d %s\n", i, s);
        strcat(pairs, l);
    }
    fclose(ms);
    check_int("305 blobs at once", fl_reg_get_text(pairs), 0);
    check_int("305 blobs there already", fl_reg_get_text(pairs), 0);
    /* Always 500: given up on after six tries. */
    snprintf(l, sizeof(l), "out/a500 %s 70000\n", line("always500.sum"));
    check_int("a blob always 500", fl_reg_get_text(l), -1);
    /* Its image, but not the size its line gives: refused, not kept. */
    char *one = line("many.sums");
    one[strcspn(one, " ")] = '\0';
    snprintf(l, sizeof(l), "out/wrongsize %s 5\n", one);
    check_int("a blob not its line's size", fl_reg_get_text(l), -1);
    check("a blob not its line's size: why", NULL, "could not fetch out/wrongsize");
    check_int("a blob not its line's size: not kept", access("out/wrongsize", F_OK) < 0 && access("out/wrongsize.new", F_OK) < 0, 1);
    /* Lines reg_get_text refuses: without a size, a size no byte count. */
    snprintf(l, sizeof(l), "out/nosize %s\n", one);
    check_int("reg_get without a size", fl_reg_get_text(l), -1);
    check("reg_get without a size: why", NULL, "not FILE SUM SIZE");
    snprintf(l, sizeof(l), "out/nosize %s 1x\n", one);
    check_int("reg_get, a size no byte count", fl_reg_get_text(l), -1);
    check_int("size_of", fl_size_of("0", &size) == 0 && size == 0 && fl_size_of("", &size) < 0 &&
              fl_size_of("-1", &size) < 0 && fl_size_of(" 1", &size) < 0 &&
              fl_size_of("99999999999999999999", &size) < 0, 1);
    /* http_get: an answer but a 2xx is curl's 22; a file:// URL. */
    snprintf(l, sizeof(l), "https://127.0.0.1:%s/v2/fluffy/test/blobs/sha256:%064d", port, 1);
    check_int("http_get, HTTP 401", fl_http_get(l, "out/http", "=https"), 22);
    char *cwd = getcwd(NULL, 0);
    snprintf(l, sizeof(l), "file://%s/w.fstab", cwd);
    check_int("http_get, file://", fl_http_get(l, "out/http", "=https,file"), 0);

    /* The entry points common.sh calls, on the cross world. */
    struct libmnt_table *t = fl_table_load("cross.fstab");
    char *h = fl_world_header(t);
    check("world header", h ? fl_header_get(h, "created") : NULL, "2026-12-16T12:00:00Z");
    check("table_names", fl_table_names_text(t), "bar-pass1 0x");
    check("closure -f", fl_closure_text(t, 1, "system\n"), "bar ");
    check("closure as named", fl_closure_text(t, 0, "system\n"), "bar-pass1 ");
    check("closure of a name without a line", fl_closure_text(t, 1, "nosuch\n"), "no line of nosuch");
    struct libmnt_fs *foo = mnt_table_find_target(t, "/sw/foo", MNT_ITER_FORWARD);
    check("NEEDS -f", fl_fs_needs_text(foo, 1), "bar");
    check("NEEDS as named", fl_fs_needs_text(foo, 0), "bar-pass1");
    check_int("a line's size", fl_fs_size(foo, &size) == 0 && size == 17, 1);
    check("image_parts", fl_image_parts_text(mnt_fs_get_source(foo)), "foo 2.1 ");
    check("image_parts of no image", fl_image_parts_text("/x/nodash.0000000000000000000000000000000000000000000000000000000000000000.erofs") ? "?" : "NULL", "NULL");
    check("image_path", fl_image_path("a", "1", "s"), "/var/sw/a-1.s.erofs");
    check("mount_name", fl_mount_name("gcc-pass2"), "gcc");
    check_int("plain names", fl_plain_name("a.b") * 10 + fl_plain_name("a/b"), 10);
    snprintf(l, sizeof(l), "system %p\nfoo %p\n", (void *)mnt_table_find_target(t, "/sw/system", MNT_ITER_FORWARD), (void *)foo);
    check_int("system_fstab", fl_system_fstab_text("out/sel.fstab", "default foo bar\nempty\nsystem system\n", l), 0);
    check("groups (an empty one has no line)", fl_groups_text(fl_table_load("out/sel.fstab")), "default foo bar\nsystem system\n");
    check("a table not there", fl_table_load("out/nosuch") ? "?" : NULL, "No such file");
    /* Tables that break the rules: a cycle as named, two lines of one
     * package, a header without its mode, NEEDS with empty fields. */
    char z[65];
    snprintf(z, sizeof(z), "%064d", 3);
    snprintf(pairs, sizeof(pairs), "/var/sw/a-1.%s.erofs /sw/a erofs X-fluffy.needs=b 0 0\n/var/sw/b-1.%s.erofs /sw/b erofs X-fluffy.needs=a 0 0\n", z, z);
    put("out/cycle.fstab", pairs);
    check("a cycle as named", fl_closure_text(fl_table_load("out/cycle.fstab"), 0, "a\n"), "circular dependency detected: a b -> a");
    snprintf(pairs, sizeof(pairs), "/var/sw/a-1.%s.erofs /sw/a erofs defaults 0 0\n/var/sw/a-2.%s.erofs /sw/a2 erofs defaults 0 0\n", z, z);
    put("out/two.fstab", pairs);
    check("two lines of one package", fl_table_names_text(fl_table_load("out/two.fstab")), "two lines of a");
    snprintf(pairs, sizeof(pairs), "# fluffy-world 3\n# commit %040d\n# created 2026-12-16T12:00:00Z\n# branch main\n/var/sw/a-1.%s.erofs /sw/a erofs defaults 0 0\n", 1, z);
    put("out/header.fstab", pairs);
    check("a header without its mode", fl_world_header(fl_table_load("out/header.fstab")) ? "?" : "NULL", "NULL");
    check_int("a world's format", fl_world_format(fl_table_load("out/header.fstab")), FL_WORLD_FORMAT);
    snprintf(pairs, sizeof(pairs), "# fluffy-world 2\n# commit %040d\n# created 2026-12-16T12:00:00Z\n# branch main\n# mode native\n/var/sw/a-1.%s.erofs /sw/a erofs defaults 0 0\n", 1, z);
    put("out/format2.fstab", pairs);
    check_int("the format before", fl_world_format(fl_table_load("out/format2.fstab")), 2);
    check("a whole header of the format before", fl_world_header(fl_table_load("out/format2.fstab")) ? "?" : "NULL", "NULL");
    snprintf(pairs, sizeof(pairs), "# fluffy-world 3x\n/var/sw/a-1.%s.erofs /sw/a erofs defaults 0 0\n", z);
    put("out/format3x.fstab", pairs);
    check_int("no format", fl_world_format(fl_table_load("out/format3x.fstab")), -1);
    snprintf(pairs, sizeof(pairs), "/var/sw/a-1.%s.erofs /sw/a erofs X-fluffy.needs=\",b-pass1,\" 0 0\n", z);
    put("out/fields.fstab", pairs);
    check("NEEDS with empty fields", fl_closure_text(fl_table_load("out/fields.fstab"), 1, "a\n"), "no line of , which a NEEDS");
    /* A line's size: none; no byte count. */
    snprintf(pairs, sizeof(pairs), "/var/sw/a-1.%s.erofs /sw/a erofs defaults 0 0\n/var/sw/b-1.%s.erofs /sw/b erofs X-fluffy.size=1k 0 0\n", z, z);
    put("out/size.fstab", pairs);
    struct libmnt_table *zt = fl_table_load("out/size.fstab");
    check_int("a line without its size", fl_fs_size(mnt_table_find_target(zt, "/sw/a", MNT_ITER_FORWARD), &size), -1);
    check("a line without its size: why", NULL, "the line of /sw/a has no X-fluffy.size");
    check_int("a line's size no byte count", fl_fs_size(mnt_table_find_target(zt, "/sw/b", MNT_ITER_FORWARD), &size), -1);
    check("a line's size no byte count: why", NULL, "X-fluffy.size is no byte count: 1k");
    return failed;
}
