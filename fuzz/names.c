/*
 * names: the rules for names, each line of the input given to each:
 * fl_plain_name, fl_pass_suffix, fl_mount_name, fl_image_parts (and
 * _text), fl_image_path, fl_size_of, and fl_header_get on the whole
 * input as a header, a key each of its first 16 lines.  Beyond the
 * sanitizers, what the rules promise one another:
 *
 *   - a plain name is one path component: no '/', not . or ..;
 *   - fl_mount_name(S) is S less its -passN, which fl_pass_suffix finds;
 *   - an image's parts give its name back: PKG-VER.SUM.squashfs is the
 *     base name, and fl_image_path puts that in /var/sw;
 *   - a byte count (fl_size_of, X-fluffy.size's) is decimal digits and
 *     nothing else, its value theirs: none negative, none past what a
 *     long long holds.
 *
 * Nothing stubbed: they are pure.
 */
#include "harness.h"
#include "libfluffy.h"

static void check(int ok, const char *what, const char *s)
{
    if (!ok) {
        fprintf(stderr, "names: %s: %s\n", what, s);
        abort();
    }
}

static void one(const char *s)
{
    if (fl_plain_name(s))
        check(!strchr(s, '/') && strcmp(s, ".") && strcmp(s, ".."), "a plain name that is no one component", s);
    const char *suf = fl_pass_suffix(s);
    char *m = fl_mount_name(s);
    check(suf ? strlen(m) == (size_t)(suf - s) && !strncmp(m, s, strlen(m)) : !strcmp(m, s),
          "fl_mount_name is not the name less its -passN", s);
    free(m);
    long long size;
    if (fl_size_of(s, &size) == 0) {
        char back[32];
        snprintf(back, sizeof(back), "%lld", size);
        const char *digits = s + strspn(s, "0");
        check(size >= 0 && !strcmp(back, *digits ? digits : "0"), "a byte count is not its digits", s);
    } else {
        check(!*s || strspn(s, "0123456789") != strlen(s) || strlen(s + strspn(s, "0")) >= 19,
              "decimal digits that are no byte count", s);
    }
    char *pkg, *ver, *sum;
    if (fl_image_parts(s, &pkg, &ver, &sum) == 0) {
        const char *b = strrchr(s, '/') ? strrchr(s, '/') + 1 : s;
        char *path = fl_image_path(pkg, ver, sum), *text = fl_image_parts_text(s);
        check(!strcmp(path + strlen("/var/sw/"), b), "an image's parts do not give its name back", s);
        check(text != NULL, "fl_image_parts_text fails where fl_image_parts does not", s);
        free(path);
        free(text);
        free(pkg);
        free(ver);
        free(sum);
    } else {
        check(fl_image_parts_text(s) == NULL, "fl_image_parts_text names what fl_image_parts does not", s);
    }
}

int main(void)
{
    while (__AFL_LOOP(10000)) {
        struct parts P;
        cut(__AFL_FUZZ_TESTCASE_BUF, __AFL_FUZZ_TESTCASE_LEN, &P, 1);
        struct fl_strv l = { 0 };
        fl_strv_split(&l, P.p[0], '\n');
        for (size_t i = 0; i < l.n; i++) {
            one(l.v[i]);
            /* (A header is a few keys: each key's lookup reads the whole
             * input, so the first few lines only, or the harness is
             * quadratic.) */
            if (i < 16)
                free(fl_header_get(P.p[0], l.v[i]));
        }
        fl_strv_free(&l);
    }
    return 0;
}
