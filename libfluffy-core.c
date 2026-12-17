/*
 * libfluffy-core.c: the part of libfluffy's rules that needs neither
 * libmount nor libcrypto (libfluffy-core.h): failures and logging, lists
 * and maps, what a package's image is called, a group's line, the image a
 * package's mount is of.  Its own object in libfluffy.a, so that swmount,
 * static, links it alone.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <search.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "libfluffy-core.h"
#include "libfluffy-private.h"

/* ---- failures, logging ---------------------------------------------- */

static char fl_err[4096];

const char *fl_error(void)
{
    return fl_err;
}

int fl_fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(fl_err, sizeof(fl_err), fmt, ap);
    va_end(ap);
    return -1;
}

void fl_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

void fl_free(void *p)
{
    free(p);
}

/* ---- lists and maps ---------------------------------------------------- */

void fl_strv_add(struct fl_strv *l, const char *s)
{
    if (l->n == l->cap) {
        l->cap = l->cap ? 2 * l->cap : 16;
        l->v = need(realloc(l->v, l->cap * sizeof(*l->v)));
    }
    l->v[l->n++] = sdup(s);
}

int fl_strv_has(const struct fl_strv *l, const char *s)
{
    for (size_t i = 0; i < l->n; i++)
        if (!strcmp(l->v[i], s))
            return 1;
    return 0;
}

static int by_bytes(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

void fl_strv_sort(struct fl_strv *l)
{
    if (l->n)
        qsort(l->v, l->n, sizeof(*l->v), by_bytes);
}

char *fl_strv_join(const struct fl_strv *l, const char *sep)
{
    size_t len = 1;
    for (size_t i = 0; i < l->n; i++)
        len += strlen(l->v[i]) + strlen(sep);
    char *s = need(malloc(len)), *p = s;
    *p = '\0';
    for (size_t i = 0; i < l->n; i++)
        p = stpcpy(stpcpy(p, i ? sep : ""), l->v[i]);
    return s;
}

void fl_strv_free(struct fl_strv *l)
{
    for (size_t i = 0; i < l->n; i++)
        free(l->v[i]);
    free(l->v);
    memset(l, 0, sizeof(*l));
}

void fl_strv_split(struct fl_strv *l, const char *text, int sep)
{
    const char *p = text ? text : "";
    while (*p) {
        const char *e = strchrnul(p, sep);
        char *item = need(strndup(p, (size_t)(e - p)));
        fl_strv_add(l, item);
        free(item);
        p = *e ? e + 1 : e;
    }
}

/* A map's entry: tsearch keeps pointers to these, ordered by name. */
struct kv {
    char *key;
    void *val;
};
static int kv_cmp(const void *a, const void *b)
{
    return strcmp(((const struct kv *)a)->key, ((const struct kv *)b)->key);
}

void *fl_map_get(const struct fl_map *m, const char *key)
{
    struct kv probe = { (char *)key, NULL };
    void **found = tfind(&probe, &m->root, kv_cmp);
    return found ? (*(struct kv **)found)->val : NULL;
}

void fl_map_put(struct fl_map *m, const char *key, void *val)
{
    struct kv probe = { (char *)key, NULL };
    struct kv **found = need(tsearch(&probe, &m->root, kv_cmp));
    if (*found == &probe) {
        *found = need(malloc(sizeof(**found)));
        (*found)->key = sdup(key);
        m->n++;
    }
    (*found)->val = val;
}

/* (twalk_r's in-order visit: the names, sorted.) */
static void keys_visit(const void *node, VISIT v, void *closure)
{
    const struct kv *e = *(struct kv *const *)node;
    if ((v == postorder || v == leaf) && e->val)
        fl_strv_add(closure, e->key);
}

void fl_map_keys(const struct fl_map *m, struct fl_strv *keys)
{
    twalk_r(m->root, keys_visit, keys);
}

/* ---- names --------------------------------------------------------------- */

int fl_plain_name(const char *s)
{
    if (!isalnum((unsigned char)*s))
        return 0;
    for (s++; *s; s++)
        if (!isalnum((unsigned char)*s) && !strchr("._+-", *s))
            return 0;
    return 1;
}


const char *fl_pass_suffix(const char *s)
{
    size_t n = strlen(s), d = n;
    while (d > 0 && isdigit((unsigned char)s[d - 1]))
        d--;
    if (d == n || d < 5 || strncmp(s + d - 5, "-pass", 5))
        return NULL;
    return s + d - 5;
}

char *fl_mount_name(const char *pkg)
{
    const char *p = fl_pass_suffix(pkg);
    return p ? need(strndup(pkg, (size_t)(p - pkg))) : sdup(pkg);
}

const char *fl_base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

void fl_human(char *buf, size_t len, double b)
{
    if (b >= 1 << 30)
        snprintf(buf, len, "%.1f GiB", b / (1 << 30));
    else if (b >= 1 << 20)
        snprintf(buf, len, "%.1f MiB", b / (1 << 20));
    else
        snprintf(buf, len, "%.0f KiB", b / (1 << 10));
}

/* A package's image is PKG-VERSION.SHA256.erofs (its sha256 in its
 * name: two builds of one version never share a file), VERSION after the
 * last -: PKG-2x-1.0.SUM.erofs is PKG-2x's. */
#define IMAGE_EXT ".erofs"
int fl_image_parts(const char *image, char **pkg, char **ver, char **sum)
{
    const char *b = fl_base_name(image);
    size_t n = strlen(b), e = strlen(IMAGE_EXT);
    if (n < e || strcmp(b + n - e, IMAGE_EXT))
        return -1;
    n -= e;
    const char *dot = memrchr(b, '.', n);
    if (!dot || !is_hex64(dot + 1, (size_t)(b + n - dot - 1)))
        return -1;
    size_t rest = (size_t)(dot - b);
    const char *dash = memrchr(b, '-', rest);
    if (!dash || dash == b || (size_t)(dash - b) + 1 == rest)
        return -1;
    if (pkg)
        *pkg = need(strndup(b, (size_t)(dash - b)));
    if (ver)
        *ver = need(strndup(dash + 1, rest - (size_t)(dash - b) - 1));
    if (sum)
        *sum = need(strndup(dot + 1, 64));
    return 0;
}

/* Images are in /var/sw everywhere: a system's (swctl's) and swbuild's
 * store, which swbuild binds there; /sw is only ever the mounted tree. */
char *fl_image_path(const char *pkg, const char *ver, const char *sum)
{
    return fmt("/var/sw/%s-%s.%s" IMAGE_EXT, pkg, ver, sum);
}

char *fl_image_parts_text(const char *image)
{
    char *pkg, *ver, *sum, *s;
    if (fl_image_parts(image, &pkg, &ver, &sum) < 0)
        return NULL;
    s = fmt("%s %s %s", pkg, ver, sum);
    free(pkg);
    free(ver);
    free(sum);
    return s;
}

/* ---- a group's line, a package's mount ----------------------------------------- */

int fl_is_group_target(const char *target)
{
    return target[0] != '/';
}

/* unescape: S as mountinfo writes it, a space, tab, newline or backslash
 * as \ and three octal digits, decoded in place. */
static void unescape(char *s)
{
    char *o = s;
    for (; *s; s++, o++) {
        if (s[0] == '\\' && s[1] >= '0' && s[1] <= '3' && s[2] >= '0' && s[2] <= '7' && s[3] >= '0' &&
            s[3] <= '7') {
            *o = (char)((s[1] - '0') << 6 | (s[2] - '0') << 3 | (s[3] - '0'));
            s += 3;
        } else {
            *o = *s;
        }
    }
    *o = '\0';
}

int fl_mount_sources(const char *mountinfo, struct fl_map *sources)
{
    FILE *f = fopen(mountinfo, "re");
    char *line = NULL;
    size_t cap = 0;
    if (!f)
        return fl_fail("%s: %s", mountinfo, strerror(errno));
    /* "ID PARENT MAJ:MIN ROOT MOUNTPOINT OPTIONS [OPTIONAL...] - TYPE
     * SOURCE SUPEROPTIONS" (proc(5)): the source is the second field
     * after the lone "-". */
    while (getline(&line, &cap, f) > 0) {
        char *save, *id = strtok_r(line, " \n", &save), *field;
        while ((field = strtok_r(NULL, " \n", &save)) && strcmp(field, "-"))
            ;
        if (!id || !field || !strtok_r(NULL, " \n", &save) || !(field = strtok_r(NULL, " \n", &save)))
            continue;
        unescape(field);
        fl_map_put(sources, id, sdup(field));
    }
    free(line);
    fclose(f);
    return 0;
}

char *fl_mounted_image(const struct fl_map *sources, const char *dir)
{
    struct statx stx;
    char id[32];
    if (statx(AT_FDCWD, dir, 0, STATX_MNT_ID, &stx) < 0 || !(stx.stx_mask & STATX_MNT_ID) ||
        !(stx.stx_attributes & STATX_ATTR_MOUNT_ROOT))
        return NULL;
    snprintf(id, sizeof(id), "%llu", (unsigned long long)stx.stx_mnt_id);
    const char *src = fl_map_get(sources, id);
    return src ? sdup(src) : NULL;
}

int fl_same_image(const char *a, const char *b)
{
    return !strcmp(fl_base_name(a), fl_base_name(b));
}
