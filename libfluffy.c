/*
 * libfluffy.c: the rules Fluffy's tools share (libfluffy.h says which,
 * and how a failure is handed back) that read and write fstabs by
 * libmount, or hash and verify by libcrypto; the rest is
 * libfluffy-core.c's.  Built as libfluffy.so: swctl links
 * it; common.sh calls it through ctypes.sh for swbuild, bootstrap.sh and
 * the tests.  It holds no state of its own between calls but the
 * registry's (registry_use) and the last failure's message.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <regex.h>
#include <sched.h>
#include <search.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <openssl/evp.h>
#include <curl/curl.h>
#include "libfluffy.h"
#include "libfluffy-private.h"

static char *read_all(int fd, size_t *len);

extern char **environ;

/* child_exit: a forked child's end, _exit (never the parent's atexit
 * handlers).  A coverage build (-DFLUFFY_GCOV, with --coverage) writes the
 * child's line counts first, which _exit would skip; and before an exec. */
#ifdef FLUFFY_GCOV
extern void __gcov_dump(void);
#define child_exit(rc) (__gcov_dump(), _exit(rc))
#define before_exec() __gcov_dump()
#else
#define child_exit(rc) _exit(rc)
#define before_exec() ((void)0)
#endif

/* ---- fstabs ------------------------------------------------------------------ */

/* (libmount's parser callback: a line it can't parse is a failure, not
 * skipped, as ci/fluffyci/fstab.py's.) */
static int table_errcb(struct libmnt_table *t, const char *file, int line)
{
    (void)t;
    fl_log("%s: line %d: libmount cannot parse it", file, line);
    return -EINVAL;
}

struct libmnt_table *fl_table_new(void)
{
    struct libmnt_table *t = need(mnt_new_table());
    mnt_table_set_parser_errcb(t, table_errcb);
    mnt_table_enable_comments(t, 1);
    return t;
}

struct libmnt_table *fl_table_load(const char *file)
{
    struct libmnt_table *t = fl_table_new();
    int rc = mnt_table_parse_fstab(t, file);
    if (rc != 0) {
        mnt_unref_table(t);
        fl_fail("mnt_table_parse_fstab failed: %s (%s)", strerror(rc < 0 ? -rc : EINVAL), file);
        return NULL;
    }
    return t;
}

static int mkdir_p(const char *dir)
{
    char *d = sdup(dir);
    for (char *p = d + 1; *p; p++)
        if (*p == '/') {
            *p = '\0';
            mkdir(d, 0755);
            *p = '/';
        }
    int rc = mkdir(d, 0755) < 0 && errno != EEXIST ? fl_fail("mkdir: cannot create directory '%s': %s", d, strerror(errno)) : 0;
    free(d);
    return rc;
}

int fl_table_save(struct libmnt_table *t, const char *file)
{
    char *dir = sdup(file), *slash = strrchr(dir, '/');
    int rc = 0;
    if (slash && slash != dir) {
        *slash = '\0';
        rc = mkdir_p(dir);
    }
    free(dir);
    if (rc == 0 && (rc = mnt_table_replace_file(t, file)) != 0)
        rc = fl_fail("mnt_table_replace_file failed: %s (%s)", strerror(rc < 0 ? -rc : EINVAL), file);
    return rc;
}

const char *fl_str(const char *v)
{
    return v ? v : "";
}

char *fl_fs_opt(struct libmnt_fs *fs, const char *key, int *failed)
{
    char *val = NULL;
    size_t len = 0;
    int rc = mnt_fs_get_option(fs, key, &val, &len);
    if (failed)
        *failed = 0;
    if (rc == 1)
        return NULL;
    if (rc != 0) {
        fl_fail("libmount could not read the option %s of a line (%d)", key, rc);
        if (failed)
            *failed = 1;
        return NULL;
    }
    char *v = len ? need(strndup(val, len)) : sdup("");
    size_t n = strlen(v);
    /* (A value quoted because it holds commas: "a,b".) */
    if (n >= 2 && v[0] == '"' && v[n - 1] == '"') {
        memmove(v, v + 1, n - 2);
        v[n - 2] = '\0';
    }
    return v;
}

int fl_fs_needs(struct libmnt_fs *fs, int final, struct fl_strv *l)
{
    int failed;
    char *v = fl_fs_opt(fs, "X-fluffy.needs", &failed);
    if (!v)
        return failed ? -1 : 0;
    /* (Most lines NEED no -passN: theirs are read as they are.) */
    int map = final && strstr(v, "-pass");
    size_t len = strlen(v);
    /* (bash's read -a drops a last empty field: "a," is a.) */
    if (len && v[len - 1] == ',')
        v[len - 1] = '\0';
    struct fl_strv parts = { 0 };
    if (*v || len)
        fl_strv_split(&parts, v, ',');
    /* (fl_strv_split drops a trailing empty field too, but keeps a first
     * or a middle one, as read -a does: ",a" is "" and a.) */
    if (len && v[0] == ',' && parts.n == 0)
        fl_strv_add(&parts, "");
    for (size_t i = 0; i < parts.n; i++) {
        char *name = map ? fl_mount_name(parts.v[i]) : sdup(parts.v[i]);
        fl_strv_add(l, name);
        free(name);
    }
    fl_strv_free(&parts);
    free(v);
    return 0;
}

char *fl_fs_needs_text(struct libmnt_fs *fs, int final)
{
    struct fl_strv l = { 0 };
    if (fl_fs_needs(fs, final, &l) < 0)
        return NULL;
    char *j = fl_strv_join(&l, "\n");
    fl_strv_free(&l);
    return j;
}

int fl_fs_is_group(struct libmnt_fs *fs)
{
    return fl_is_group_target(fl_str(mnt_fs_get_target(fs)));
}

int fl_fs_set_opt(struct libmnt_fs *fs, const char *key, const char *value)
{
    char *opts = sdup(fl_str(mnt_fs_get_options(fs)));
    int rc = 0;
    if (mnt_optstr_set_option(&opts, key, value) != 0 || mnt_fs_set_options(fs, opts) != 0)
        rc = fl_fail("mnt_optstr_set_option failed (%s=%s)", key, value);
    free(opts);
    return rc;
}

char *fl_table_source(struct libmnt_table *t, const char *target)
{
    struct libmnt_fs *fs = mnt_table_find_target(t, target, MNT_ITER_FORWARD);
    return sdup(fs ? fl_str(mnt_fs_get_source(fs)) : "");
}

char *fl_fstab_source(const char *file, const char *target)
{
    struct libmnt_table *t = fl_table_load(file);
    if (!t)
        return NULL;
    char *s = fl_table_source(t, target);
    mnt_unref_table(t);
    return s;
}

/* Each line of a table, in order: FOR_EACH_FS(table, fs) { ... }. */
#define FOR_EACH_FS(t, fs)                                                                       \
    for (struct libmnt_iter *it_ = mnt_new_iter(MNT_ITER_FORWARD); it_; mnt_free_iter(it_), it_ = NULL) \
        for (struct libmnt_fs *fs; mnt_table_next_fs((t), it_, &fs) == 0;)

int fl_table_names(struct libmnt_table *t, struct fl_map *m)
{
    FOR_EACH_FS(t, fs) {
        const char *src = fl_str(mnt_fs_get_source(fs));
        char *pkg;
        /* (A group's line is none, whatever its source: the selection
         * would have it twice, as a group's and as a package's.) */
        if (fl_fs_is_group(fs) || fl_image_parts(src, &pkg, NULL, NULL) < 0)
            continue;
        struct libmnt_fs *other = fl_map_get(m, pkg);
        if (other) {
            fl_fail("two lines of %s: %s and %s", pkg, fl_str(mnt_fs_get_source(other)), src);
            free(pkg);
            return -1;
        }
        fl_map_put(m, pkg, fs);
        free(pkg);
    }
    return 0;
}

char *fl_table_names_text(struct libmnt_table *t)
{
    struct fl_map m = { 0 };
    struct fl_strv keys = { 0 };
    if (fl_table_names(t, &m) < 0)
        return NULL;
    fl_map_keys(&m, &keys);
    size_t len = 1;
    for (size_t i = 0; i < keys.n; i++)
        len += strlen(keys.v[i]) + 24;
    char *s = need(malloc(len)), *p = s;
    *p = '\0';
    for (size_t i = 0; i < keys.n; i++)
        p += sprintf(p, "%s %p\n", keys.v[i], fl_map_get(&m, keys.v[i]));
    fl_strv_free(&keys);
    return s;
}

/* ---- groups, the world's header ------------------------------------------------ */

struct fl_group *fl_group_get(struct fl_groups *g, const char *name)
{
    for (size_t i = 0; i < g->n; i++)
        if (!g->v[i].gone && !strcmp(g->v[i].name, name))
            return &g->v[i];
    return NULL;
}

struct fl_group *fl_group_add(struct fl_groups *g, const char *name)
{
    g->v = need(realloc(g->v, (g->n + 1) * sizeof(*g->v)));
    memset(&g->v[g->n], 0, sizeof(*g->v));
    g->v[g->n].name = sdup(name);
    return &g->v[g->n++];
}

/* A group's line names a group (default, system), the user's: it mounts
 * nothing and has no image, and its members are its NEEDS.  A keep mark
 * (X-fluffy.keep), which the groups replaced, is a loud error. */
int fl_groups_of(struct libmnt_table *t, struct fl_groups *g)
{
    FOR_EACH_FS(t, fs) {
        const char *tgt = fl_str(mnt_fs_get_target(fs));
        int failed;
        char *keep = fl_fs_opt(fs, "X-fluffy.keep", &failed);
        if (failed)
            return -1;
        if (keep)
            return fl_fail("the line of %s has a keep mark (X-fluffy.keep=%s): groups replaced keep marks", tgt, keep);
        if (!fl_fs_is_group(fs))
            continue;
        if (!fl_plain_name(tgt))
            return fl_fail("a group's name is no plain name: %s", tgt);
        if (fl_group_get(g, tgt))
            return fl_fail("two lines of the group %s", tgt);
        struct fl_group *grp = fl_group_add(g, tgt);
        struct fl_strv needs = { 0 };
        if (fl_fs_needs(fs, 0, &needs) < 0)
            return -1;
        /* (bash kept them space-joined and split them again, which drops
         * an empty one.) */
        for (size_t i = 0; i < needs.n; i++)
            if (*needs.v[i])
                fl_strv_add(&grp->members, needs.v[i]);
        fl_strv_free(&needs);
    }
    return 0;
}

char *fl_groups_text(struct libmnt_table *t)
{
    struct fl_groups g = { 0 };
    if (fl_groups_of(t, &g) < 0)
        return NULL;
    size_t len = 1;
    for (size_t i = 0; i < g.n; i++) {
        char *m = fl_strv_join(&g.v[i].members, " ");
        len += strlen(g.v[i].name) + strlen(m) + 2;
        free(m);
    }
    char *s = need(malloc(len)), *p = s;
    *p = '\0';
    for (size_t i = 0; i < g.n; i++) {
        char *m = fl_strv_join(&g.v[i].members, " ");
        p += sprintf(p, "%s%s%s\n", g.v[i].name, *m ? " " : "", m);
        free(m);
    }
    return s;
}

/* A world manifest's header is libmount's intro comment: its first line
 * "# fluffy-world N", N its format (ci/fluffyci/world.py writes it), then
 * "# KEY VALUE" lines, a commit (SHA-1), a creation time (UTC), a branch
 * and a mode (cross or native), as world.py's verify checks them.
 * format_of: the format of the intro comment IC; -1 without one. */
static int format_of(const char *ic)
{
    int n, end = 0;
    if (!ic || sscanf(ic, "# fluffy-world %d%n", &n, &end) != 1 || (ic[end] && ic[end] != '\n') || n < 1)
        return -1;
    return n;
}

int fl_world_format(struct libmnt_table *t)
{
    return format_of(mnt_table_get_intro_comment(t));
}

int fl_world_format_current(void)
{
    return FL_WORLD_FORMAT;
}

static char *header_of(const char *ic)
{
    if (!ic)
        return NULL;
    char *text = sdup(ic), *line, *save = NULL;
    struct fl_strv kv = { 0 };
    int first = 1;
    regex_t key, created;
    regcomp(&key, "^# ([a-z0-9-]+) (.*)$", REG_EXTENDED);
    regcomp(&created, "^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$", REG_EXTENDED | REG_NOSUB);
    for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        regmatch_t m[3];
        if (first) {
            if (format_of(ic) != FL_WORLD_FORMAT)
                break;
            first = 0;
            continue;
        }
        if (regexec(&key, line, 3, m, 0) == 0) {
            char *e = fmt("%.*s %s", (int)(m[1].rm_eo - m[1].rm_so), line + m[1].rm_so, line + m[2].rm_so);
            fl_strv_add(&kv, e);
            free(e);
        }
    }
    char *header = first ? NULL : fl_strv_join(&kv, "\n");
    free(text);
    fl_strv_free(&kv);
    if (header) {
        char *commit = fl_header_get(header, "commit"), *when = fl_header_get(header, "created");
        char *mode = fl_header_get(header, "mode"), *branch = fl_header_get(header, "branch");
        int ok = commit && strlen(commit) == 40 && strspn(commit, "0123456789abcdef") == 40 &&
                 when && !regexec(&created, when, 0, NULL, 0) && mode &&
                 (!strcmp(mode, "cross") || !strcmp(mode, "native")) && branch && *branch;
        free(commit);
        free(when);
        free(mode);
        free(branch);
        if (!ok) {
            free(header);
            header = NULL;
        }
    }
    regfree(&key);
    regfree(&created);
    return header;
}

char *fl_world_header(struct libmnt_table *t)
{
    return header_of(mnt_table_get_intro_comment(t));
}

char *fl_world_header_file(const char *file)
{
    FILE *f = fopen(file, "re");
    if (!f)
        return NULL;
    char *line = NULL, *ic = sdup("");
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0 && line[0] == '#') {
        char *more = fmt("%s%s", ic, line);
        free(ic);
        ic = more;
    }
    fclose(f);
    free(line);
    char *h = header_of(ic);
    free(ic);
    return h;
}

/* (A key given twice: the last, as bash's associative array keeps.) */
char *fl_header_get(const char *header, const char *key)
{
    size_t k = strlen(key);
    char *found = NULL;
    for (const char *p = header; p && *p;) {
        const char *e = strchrnul(p, '\n');
        if ((size_t)(e - p) > k && !strncmp(p, key, k) && p[k] == ' ') {
            free(found);
            found = need(strndup(p + k + 1, (size_t)(e - p) - k - 1));
        }
        p = *e ? e + 1 : e;
    }
    return found;
}

/* ---- the NEEDS walk -------------------------------------------------------------- */

/* The one walk of NEEDS: what a build mounts (swbuild's mount_pkgs), what
 * goes on a disk (swbuild deploy) and what a system installs (swctl's
 * install_set).  Depth first, each node after what it leads to; a node's
 * state 1 while on the path, 2 once done.  Its path is a stack of its own,
 * on the heap, not the C stack: a chain of NEEDS as deep as memory holds
 * (the user, 2026-12-17: "Walk that doesn't recurse"; recursing, 100,000
 * deep overflowed 8 MiB).  Each node on the path has a frame: what it
 * NEEDS, and how many of those are walked; its name is the stack's. */
struct frame {
    struct fl_strv deps;
    size_t next;
};
struct walk {
    fl_line_of line_of;
    void *ctx;
    int final;
    struct fl_map state, by;
    struct fl_strv stack, *out;
    struct frame *frames;
    size_t cap;
};

/* walk_enter: NODE onto the path (its state 1, its NEEDS read, its frame
 * pushed): 1; or passed over, done already or (with FINAL) a cycle's
 * edge back: 0; -1 on a cycle without FINAL, or a NODE with no line. */
static int walk_enter(struct walk *w, const char *node)
{
    intptr_t st = (intptr_t)fl_map_get(&w->state, node);
    if (st == 2)
        return 0;
    if (st == 1) {
        if (w->final)
            return 0; /* (-f: a cycle's edge back passed over) */
        char *path = fl_strv_join(&w->stack, " ");
        fl_fail("circular dependency detected: %s -> %s", path, node);
        free(path);
        return -1;
    }
    struct libmnt_fs *fs = w->line_of(node, w->ctx);
    if (!fs) {
        const char *by = fl_map_get(&w->by, node);
        return by ? fl_fail("no line of %s, which %s NEEDS", node, by) : fl_fail("no line of %s", node);
    }
    struct fl_strv deps = { 0 };
    if (fl_fs_needs(fs, w->final, &deps) < 0)
        return -1;
    for (size_t i = 0; i < deps.n; i++)
        if (!fl_map_get(&w->by, deps.v[i]))
            fl_map_put(&w->by, deps.v[i], sdup(node));
    fl_map_put(&w->state, node, (void *)1);
    if (w->stack.n == w->cap) {
        w->cap = w->cap ? 2 * w->cap : 16;
        w->frames = need(realloc(w->frames, w->cap * sizeof(*w->frames)));
    }
    w->frames[w->stack.n] = (struct frame){ deps, 0 };
    fl_strv_add(&w->stack, node);
    return 1;
}

/* walk_from: ROOT and all it leads to, each into OUT once what it NEEDS
 * is. */
static int walk_from(struct walk *w, const char *root)
{
    if (walk_enter(w, root) < 0)
        return -1;
    while (w->stack.n > 0) {
        struct frame *f = &w->frames[w->stack.n - 1];
        if (f->next < f->deps.n) {
            const char *d = f->deps.v[f->next++];
            if ((intptr_t)fl_map_get(&w->state, d) != 2 && walk_enter(w, d) < 0)
                return -1;
            continue;
        }
        char *node = w->stack.v[--w->stack.n];
        fl_map_put(&w->state, node, (void *)2);
        fl_strv_add(w->out, node);
        free(node);
        fl_strv_free(&f->deps);
    }
    return 0;
}

int fl_needs_closure(fl_line_of line_of, void *ctx, int final, char *const *roots, size_t n,
                     struct fl_strv *out)
{
    struct walk w = { line_of, ctx, final, { 0 }, { 0 }, { 0 }, out, NULL, 0 };
    int rc = 0;
    for (size_t i = 0; rc == 0 && i < n; i++)
        rc = walk_from(&w, roots[i]);
    free(w.frames);
    return rc;
}

static struct libmnt_fs *line_by_name(const char *name, void *ctx)
{
    return fl_map_get(ctx, name);
}

char *fl_closure_text(struct libmnt_table *t, int final, const char *roots)
{
    struct fl_map names = { 0 };
    struct fl_strv r = { 0 }, out = { 0 };
    if (fl_table_names(t, &names) < 0)
        return NULL;
    fl_strv_split(&r, roots, '\n');
    if (fl_needs_closure(line_by_name, &names, final, r.v, r.n, &out) < 0)
        return NULL;
    size_t len = 1;
    for (size_t i = 0; i < out.n; i++)
        len += strlen(out.v[i]) + 24;
    char *s = need(malloc(len)), *p = s;
    *p = '\0';
    for (size_t i = 0; i < out.n; i++)
        p += sprintf(p, "%s %p\n", out.v[i], fl_map_get(&names, out.v[i]));
    fl_strv_free(&r);
    fl_strv_free(&out);
    return s;
}

/* ---- a system's selection ------------------------------------------------------------ */

/* The selection's one writer, swctl's install and swbuild deploy alike,
 * so that one selection is one text whoever wrote it. */
int fl_system_fstab(const char *file, struct fl_groups *g, char *const *names,
                    struct libmnt_fs *const *lines, size_t n)
{
    struct libmnt_table *t = fl_table_new();
    struct fl_strv gnames = { 0 };
    struct fl_map by = { 0 };
    int rc = 0;
    mnt_table_set_intro_comment(t, "# generated by swctl - do not edit\n");
    for (size_t i = 0; i < g->n; i++)
        if (!g->v[i].gone)
            fl_strv_add(&gnames, g->v[i].name);
    fl_strv_sort(&gnames);
    for (size_t i = 0; rc == 0 && i < gnames.n; i++) {
        struct fl_group *grp = fl_group_get(g, gnames.v[i]);
        /* (A group with no members has no line.) */
        if (grp->members.n == 0)
            continue;
        struct libmnt_fs *fs = need(mnt_new_fs());
        char *joined = fl_strv_join(&grp->members, ","), *quoted = fmt("\"%s\"", joined);
        mnt_table_add_fs(t, fs);
        mnt_fs_set_source(fs, "none");
        mnt_fs_set_target(fs, gnames.v[i]);
        mnt_fs_set_fstype(fs, "none");
        rc = fl_fs_set_opt(fs, "X-fluffy.needs", quoted);
        mnt_unref_fs(fs);
        free(joined);
        free(quoted);
    }
    struct fl_strv sorted = { 0 };
    for (size_t i = 0; i < n; i++) {
        fl_map_put(&by, names[i], lines[i]);
        fl_strv_add(&sorted, names[i]);
    }
    fl_strv_sort(&sorted);
    for (size_t i = 0; rc == 0 && i < sorted.n; i++) {
        struct libmnt_fs *orig = fl_map_get(&by, sorted.v[i]);
        struct libmnt_fs *fs = need(mnt_copy_fs(NULL, orig));
        struct fl_strv needs = { 0 };
        mnt_fs_set_comment(fs, NULL);
        mnt_table_add_fs(t, fs);
        mnt_unref_fs(fs);
        rc = fl_fs_needs(orig, 1, &needs);
        if (rc == 0 && needs.n > 0) {
            char *joined = fl_strv_join(&needs, ","), *quoted = fmt("\"%s\"", joined);
            rc = fl_fs_set_opt(fs, "X-fluffy.needs", quoted);
            free(joined);
            free(quoted);
        }
        char *src = fmt("/var/sw/%s", fl_base_name(fl_str(mnt_fs_get_source(orig))));
        mnt_fs_set_source(fs, src);
        free(src);
        fl_strv_free(&needs);
    }
    if (rc == 0)
        rc = fl_table_save(t, file);
    mnt_unref_table(t);
    fl_strv_free(&gnames);
    fl_strv_free(&sorted);
    return rc;
}

int fl_system_fstab_text(const char *file, const char *groups, const char *lines)
{
    struct fl_groups g = { 0 };
    struct fl_strv gl = { 0 }, ll = { 0 }, names = { 0 };
    fl_strv_split(&gl, groups, '\n');
    for (size_t i = 0; i < gl.n; i++) {
        struct fl_strv f = { 0 };
        fl_strv_split(&f, gl.v[i], ' ');
        if (f.n == 0)
            continue;
        struct fl_group *grp = fl_group_add(&g, f.v[0]);
        for (size_t j = 1; j < f.n; j++)
            if (*f.v[j])
                fl_strv_add(&grp->members, f.v[j]);
        fl_strv_free(&f);
    }
    fl_strv_split(&ll, lines, '\n');
    struct libmnt_fs **fs = need(calloc(ll.n + 1, sizeof(*fs)));
    size_t n = 0;
    for (size_t i = 0; i < ll.n; i++) {
        char *sp = strchr(ll.v[i], ' ');
        if (!sp)
            continue;
        *sp = '\0';
        fl_strv_add(&names, ll.v[i]);
        fs[n++] = (struct libmnt_fs *)(uintptr_t)strtoull(sp + 1, NULL, 0);
    }
    int rc = fl_system_fstab(file, &g, names.v, fs, n);
    free(fs);
    fl_strv_free(&gl);
    fl_strv_free(&ll);
    fl_strv_free(&names);
    return rc;
}

/* ---- sha256s -------------------------------------------------------------------------------- */

int fl_sha256_file(const char *file, char *hex)
{
    static EVP_MD *md;
    static unsigned char buf[1 << 20];
    unsigned char sum[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    ssize_t r;
    int ok;
    if (!md)
        md = EVP_MD_fetch(NULL, "SHA256", NULL);
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    if (!md || fd < 0) {
        if (fd >= 0)
            close(fd);
        return fl_fail("sha256: %s: %s", file, md ? strerror(errno) : "no SHA256 in libcrypto");
    }
    EVP_MD_CTX *ctx = need(EVP_MD_CTX_new());
    ok = EVP_DigestInit_ex2(ctx, md, NULL);
    while (ok && (r = read(fd, buf, sizeof(buf))) > 0)
        ok = EVP_DigestUpdate(ctx, buf, (size_t)r);
    if (ok && r < 0)
        ok = 0;
    ok = ok && EVP_DigestFinal_ex(ctx, sum, &len) && len == 32;
    int err = errno;
    EVP_MD_CTX_free(ctx);
    close(fd);
    if (!ok)
        return fl_fail("sha256: %s: %s", file, strerror(err));
    for (unsigned int i = 0; i < len; i++)
        sprintf(hex + 2 * i, "%02x", sum[i]);
    return 0;
}

/* The xattr is never stale: files are renamed in, not rewritten. */
void fl_sha256_keep(const char *file, const char *sum)
{
    setxattr(file, FL_SHA256_XATTR, sum, strlen(sum), 0);
}

int fl_sha256_hash(const char *file, char *hex)
{
    if (fl_sha256_file(file, hex) < 0)
        return -1;
    fl_sha256_keep(file, hex);
    return 0;
}

int fl_sha256_of(const char *file, char *hex)
{
    ssize_t n = getxattr(file, FL_SHA256_XATTR, hex, 64);
    if (n == 64 && is_hex64(hex, 64)) {
        hex[64] = '\0';
        return 0;
    }
    return fl_sha256_hash(file, hex);
}

int fl_check_sha256(const char *file, const char *sum)
{
    struct stat st;
    char hex[65];
    return stat(file, &st) == 0 && S_ISREG(st.st_mode) && fl_sha256_of(file, hex) == 0 && !strcmp(hex, sum);
}

/* signify's files, exactly as signify writes them, and nothing else (the
 * user, 2026-12-17): "untrusted comment: " and a comment of 1 to
 * COMMENT_MAX bytes, a newline, LEN bytes in base64 as signify's b64_ntop
 * writes them (one line, padded), a newline, and nothing after; no CR, no
 * blank in the base64, no NUL.  The LEN bytes, the first two "Ed" (its
 * pkalg), into OUT. */
#define COMMENT_HDR "untrusted comment: "
#define COMMENT_MAX 1023 /* a comment's bytes at most: signify's COMMENTMAXLEN, with its NUL, is 1024 */
static int signify_file(const char *file, unsigned char *out, int len)
{
    size_t n, hl = strlen(COMMENT_HDR), bl = ((size_t)len + 2) / 3 * 4;
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return fl_fail("%s: %s", file, strerror(errno));
    char *text = read_all(fd, &n), *nl = memchr(text, '\n', n);
    close(fd);
    size_t cl = nl ? (size_t)(nl - text) : 0;
    unsigned char *buf = need(malloc(bl / 4 * 3));
    char *b64 = need(malloc(bl + 1));
    int rc = 0;
    if (!nl || cl <= hl || cl - hl > COMMENT_MAX || strncmp(text, COMMENT_HDR, hl) || memchr(text, '\0', cl) ||
        memchr(text, '\r', cl))
        rc = fl_fail("%s: no signify comment line (\"%s\", 1 to %d bytes, a newline)", file, COMMENT_HDR, COMMENT_MAX);
    /* (Decoded, then encoded again, the line must come back as it was:
     * only b64_ntop's own line does.) */
    else if (n != cl + 1 + bl + 1 || text[n - 1] != '\n' || EVP_DecodeBlock(buf, (unsigned char *)nl + 1, (int)bl) < 0 ||
             EVP_EncodeBlock((unsigned char *)b64, buf, len) != (int)bl || memcmp(b64, nl + 1, bl) ||
             memcmp(buf, "Ed", 2))
        rc = fl_fail("%s: not signify's %d bytes of an Ed25519 %s, one line of base64 and a newline", file, len,
                     len == 42 ? "key" : "signature");
    else
        memcpy(out, buf, (size_t)len);
    free(buf);
    free(b64);
    free(text);
    return rc;
}

int fl_signify_verify(const char *pub, const char *msg, const char *sig)
{
    unsigned char k[42], s[74];
    if (signify_file(pub, k, 42) < 0 || signify_file(sig, s, 74) < 0)
        return 0;
    if (memcmp(k + 2, s + 2, 8))
        return fl_fail("%s: signed by another key than %s", sig, pub), 0;
    int fd = open(msg, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return fl_fail("%s: %s", msg, strerror(errno)), 0;
    size_t mlen;
    char *m = read_all(fd, &mlen);
    close(fd);
    EVP_PKEY *key = EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519, NULL, k + 10, 32);
    EVP_MD_CTX *ctx = need(EVP_MD_CTX_new());
    int ok = key && EVP_DigestVerifyInit_ex(ctx, NULL, NULL, NULL, NULL, key, NULL) == 1 &&
             EVP_DigestVerify(ctx, s + 10, 64, (unsigned char *)m, mlen) == 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);
    free(m);
    if (!ok)
        fl_fail("%s: not a good signature of %s by %s", sig, msg, pub);
    return ok;
}

/* ---- processes ------------------------------------------------------------------------------- */

/* read_all: FD's bytes to its end, NUL-ended, malloc'd; how many into *LEN
 * if LEN. */
static char *read_all(int fd, size_t *len)
{
    size_t cap = 4096, n = 0;
    char *b = need(malloc(cap));
    ssize_t r;
    while ((r = read(fd, b + n, cap - n - 1)) != 0) {
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        n += (size_t)r;
        if (n + 1 == cap)
            b = need(realloc(b, cap *= 2));
    }
    b[n] = '\0';
    if (len)
        *len = n;
    return b;
}

/* chld_block: SIGCHLD blocked until chld_restore puts OLD back, from
 * before a child is made until it is waited for.  A caller that catches
 * SIGCHLD and reaps whatever child it is told of, as bash does (common.sh
 * calls libfluffy from bash, through ctypes.sh), would otherwise reap a
 * child that exits before its waitpid: the waitpid then fails (ECHILD),
 * the child's status lost (CI build 345's "swmount did not mount the
 * packages" after swmount had said it mounted them all).  Blocked, the
 * signal waits until the child is reaped here, and the caller's handler
 * finds nothing of ours.  The child gets OLD back. */
static void chld_block(sigset_t *old)
{
    sigset_t chld;
    sigemptyset(&chld);
    sigaddset(&chld, SIGCHLD);
    sigprocmask(SIG_BLOCK, &chld, old);
}
static void chld_restore(const sigset_t *old)
{
    sigprocmask(SIG_SETMASK, old, NULL);
}

int fl_run(char *const argv[], const char *input, char **out, int both)
{
    int in[2] = { -1, -1 }, op[2] = { -1, -1 }, status = -1;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    sigset_t old;
    pid_t pid;
    if ((input && pipe2(in, O_CLOEXEC) < 0) || (out && pipe2(op, O_CLOEXEC) < 0))
        return fl_fail("pipe: %s", strerror(errno));
    chld_block(&old);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setsigmask(&attr, &old);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK);
    posix_spawn_file_actions_init(&fa);
    if (input)
        posix_spawn_file_actions_adddup2(&fa, in[0], 0);
    else
        posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (out) {
        posix_spawn_file_actions_adddup2(&fa, op[1], 1);
        if (both)
            posix_spawn_file_actions_adddup2(&fa, op[1], 2);
    }
    fflush(stderr);
    int err = posix_spawnp(&pid, argv[0], &fa, &attr, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&attr);
    if (input)
        close(in[0]);
    if (out)
        close(op[1]);
    if (err) {
        if (input)
            close(in[1]);
        if (out)
            close(op[0]);
        chld_restore(&old);
        return fl_fail("%s: %s", argv[0], strerror(err));
    }
    if (input) {
        size_t len = strlen(input), done = 0;
        while (done < len) {
            ssize_t w = write(in[1], input + done, len - done);
            if (w <= 0)
                break;
            done += (size_t)w;
        }
        close(in[1]);
    }
    if (out) {
        *out = read_all(op[0], NULL);
        close(op[0]);
    }
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) {
            int e = errno;
            chld_restore(&old);
            return fl_fail("waitpid: %s", strerror(e));
        }
    chld_restore(&old);
    return status;
}

/* ---- mounting --------------------------------------------------------------------------------- */

int fl_mount_image(const char *src, const char *tgt)
{
    if (mount(src, tgt, "erofs", MS_RDONLY | MS_NODEV | MS_NOSUID, FL_IMAGE_MOUNT_OPTIONS) < 0)
        return fl_fail("mount %s on %s: %s", src, tgt, strerror(errno));
    return 0;
}

static int sys_fail(const char *what, const char *args)
{
    return fl_fail("%s failed: %s (%s)", what, strerror(errno), args);
}

int fl_swmount_lines(const char *swmount, struct libmnt_table *t)
{
    const char *dirs[] = { "/run/etc", "/run/etc/sw", "/run/work" };
    if (mount("tmpfs", "/run", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") < 0)
        return sys_fail("mount", "tmpfs /run");
    for (size_t i = 0; i < 3; i++)
        if (mkdir(dirs[i], 0755) < 0)
            return sys_fail("mkdir", dirs[i]);
    if (mnt_table_replace_file(t, "/run/etc/sw/fstab") != 0)
        return fl_fail("mnt_table_replace_file failed (/run/etc/sw/fstab)");
    if (mount("overlay", "/etc", "overlay", 0, "lowerdir=/etc,upperdir=/run/etc,workdir=/run/work") < 0)
        return sys_fail("mount", "overlay /etc");
    /* (swmount's lines said only when it fails: a tree that mounts says
     * nothing, the user's, 2026-12-18.) */
    char *argv[] = { (char *)swmount, NULL }, *out = NULL;
    int status = fl_run(argv, NULL, &out, 1);
    if (status < 0)
        return free(out), -1;
    if (status != 0) {
        size_t n = out ? strlen(out) : 0;
        while (n > 0 && out[n - 1] == '\n')
            out[--n] = '\0';
        if (n)
            fl_log("%s", out);
        free(out);
        return fl_fail("%s did not mount the packages (above; wait status %d)", swmount, status);
    }
    free(out);
    if (umount2("/etc", 0) < 0)
        return sys_fail("umount2", "/etc");
    if (umount2("/run", 0) < 0)
        return sys_fail("umount2", "/run");
    return 0;
}

static int same_bytes(const char *a, const char *b)
{
    int fa = open(a, O_RDONLY | O_CLOEXEC), fb = open(b, O_RDONLY | O_CLOEXEC);
    char *x = fa >= 0 ? read_all(fa, NULL) : NULL, *y = fb >= 0 ? read_all(fb, NULL) : NULL;
    struct stat sa, sb;
    int same = x && y && fstat(fa, &sa) == 0 && fstat(fb, &sb) == 0 && sa.st_size == sb.st_size &&
               !memcmp(x, y, (size_t)sa.st_size);
    if (fa >= 0)
        close(fa);
    if (fb >= 0)
        close(fb);
    free(x);
    free(y);
    return same;
}

static int copy_file(const char *src, const char *dst)
{
    char buf[65536];
    ssize_t r = 0;
    int in = open(src, O_RDONLY | O_CLOEXEC), out = -1;
    if (in >= 0)
        out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (in >= 0 && out >= 0)
        while ((r = read(in, buf, sizeof(buf))) > 0)
            if (write(out, buf, (size_t)r) != r) {
                r = -1;
                break;
            }
    if (in >= 0)
        close(in);
    if (out >= 0 && close(out) < 0)
        r = -1;
    return (in < 0 || out < 0 || r < 0) ? -1 : 0;
}

/* /swmount is grub's init=/swmount: it runs before anything is mounted,
 * so it is a file on the root itself, copied out of its package's image,
 * which is mounted in a child's own mount namespace (forked: the mount
 * must not reach the caller's). */
int fl_install_swmount(const char *root, const char *image)
{
    char tmp[] = "/tmp/tmp.XXXXXXXXXX";
    char *new = fmt("%s/swmount.new", root), *cur = fmt("%s/swmount", root);
    int rc = 0, status;
    sigset_t old;
    if (!mkdtemp(tmp))
        return fl_fail("mktemp: %s", strerror(errno));
    fflush(stderr);
    chld_block(&old);
    pid_t pid = fork();
    if (pid < 0) {
        chld_restore(&old);
        return fl_fail("fork: %s", strerror(errno));
    }
    if (pid == 0) {
        chld_restore(&old);
        char *bin = fmt("%s/bin/swmount", tmp);
        if (unshare(CLONE_NEWNS) < 0 || mount("none", "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0)
            fl_log("unshare failed: %s", strerror(errno));
        else if (fl_mount_image(image, tmp) < 0)
            fl_log("%s", fl_error());
        else if (copy_file(bin, new) < 0)
            fl_log("cp: %s: %s", bin, strerror(errno));
        else
            child_exit(0);
        child_exit(1);
    }
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) {
            int e = errno;
            chld_restore(&old);
            return fl_fail("waitpid: %s", strerror(e));
        }
    chld_restore(&old);
    rmdir(tmp);
    if (status != 0) {
        unlink(new);
        rc = fl_fail("no bin/swmount from %s: %s left as it is", image, cur);
    } else if (access(cur, F_OK) == 0 && same_bytes(new, cur)) {
        unlink(new);
    } else if (chmod(new, 0755) < 0 || rename(new, cur) < 0) {
        rc = fl_fail("%s not put in place: %s", cur, strerror(errno));
    } else {
        fl_log("%s replaced by %s's bin/swmount", cur, fl_base_name(image));
    }
    free(new);
    free(cur);
    return rc;
}

/* ---- grub.cfg, snapshots ---------------------------------------------------------------------- */

static void sorted_glob(const char *pattern, struct fl_strv *out)
{
    glob_t g;
    if (glob(pattern, 0, NULL, &g) == 0)
        for (size_t i = 0; i < g.gl_pathc; i++)
            fl_strv_add(out, g.gl_pathv[i]);
    globfree(&g);
}

/* A snapshot of swctl's is <UTC time>.swctl-WHAT, -N after it for the Nth
 * taken in one second. */
void fl_snapshots_of(const char *root, struct fl_strv *out)
{
    char *pat = fmt("%s" FL_SNAPSHOTS "/*.swctl-*", root);
    sorted_glob(pat, out);
    free(pat);
}

/* udev_tag: DEV's tag KIND (uuid, partuuid) as udev names its links,
 * /dev/disk/by-KIND/TAG, malloc'd; NULL without one.  As findmnt reads
 * them, udev's first: probing the device itself (libmount's cache, by
 * libblkid) needs the right to read it. */
static char *udev_tag(const char *dev, const char *kind)
{
    char *pat = fmt("/dev/disk/by-%s/*", kind), *real = realpath(dev, NULL), *tag = NULL;
    glob_t g;
    if (real && glob(pat, 0, NULL, &g) == 0) {
        for (size_t i = 0; !tag && i < g.gl_pathc; i++) {
            char *to = realpath(g.gl_pathv[i], NULL);
            if (to && !strcmp(to, real))
                tag = sdup(fl_base_name(g.gl_pathv[i]));
            free(to);
        }
        globfree(&g);
    }
    free(pat);
    free(real);
    return tag;
}

/* root_of: the btrfs file system DIR shows (findmnt --target DIR -f -d
 * backward: the topmost mount there), its UUID, PARTUUID and subvolume;
 * -1 unless it is btrfs. */
static int root_of(const char *dir, char **uuid, char **partuuid, char **subvol)
{
    char *mp = mnt_get_mountpoint(dir);
    struct libmnt_table *t = need(mnt_new_table());
    struct libmnt_fs *fs = NULL;
    if (mp && mnt_table_parse_mtab(t, NULL) == 0)
        fs = mnt_table_find_target(t, mp, MNT_ITER_BACKWARD);
    free(mp);
    if (!fs || strcmp(fl_str(mnt_fs_get_fstype(fs)), "btrfs")) {
        mnt_unref_table(t);
        return -1;
    }
    struct libmnt_cache *cache = need(mnt_new_cache());
    const char *dev = fl_str(mnt_fs_get_srcpath(fs)), *r = fl_str(mnt_fs_get_root(fs));
    *uuid = udev_tag(dev, "uuid");
    if (!*uuid)
        *uuid = sdup(mnt_cache_find_tag_value(cache, dev, "UUID"));
    *partuuid = udev_tag(dev, "partuuid");
    if (!*partuuid)
        *partuuid = sdup(mnt_cache_find_tag_value(cache, dev, "PARTUUID"));
    *subvol = sdup(*r == '/' ? r + 1 : r);
    mnt_unref_cache(cache);
    mnt_unref_table(t);
    return 0;
}

/* A menu entry booting the kernel straight from the linux image IMAGE,
 * by grub's loopback and erofs (the linux package's image alone is made
 * uncompressed, which is all grub's erofs reads: swbuild's
 * package_image), / the partition PARTUUID's subvolume SUBVOL,
 * init=/swmount. */
static int grub_entry(FILE *f, const char *title, const char *image, const char *partuuid,
                      const char *subvol, const char *opts)
{
    char *ver;
    if (fl_image_parts(image, NULL, &ver, NULL) < 0)
        return fl_fail("grub: %s is no image named by its sha256", image);
    fprintf(f, "menuentry \"%s\" {\n    insmod loopback\n    insmod erofs\n    loopback loop0 %s\n"
               "    linux (loop0)/boot/vmlinuz-%s root=PARTUUID=%s%s%s init=/swmount rw%s%s\n}\n\n",
            title, image, ver, partuuid, *subvol ? " rootflags=subvol=" : "", subvol, *opts ? " " : "", opts);
    free(ver);
    return 0;
}

/* "before swctl WHAT at TIME (N)", a snapshot's NAME said. */
static char *snapshot_title(const char *name)
{
    char when[64];
    const char *what = strstr(name, ".swctl-");
    snprintf(when, sizeof(when), "%.4s-%.2s-%.2s %.2s:%.2s:%.2s UTC", name, name + 4, name + 6, name + 9,
             name + 11, name + 13);
    what = what ? what + 7 : "";
    const char *end = what + strlen(what), *d = end;
    while (d > what && isdigit((unsigned char)d[-1]))
        d--;
    if (d < end && d > what && d[-1] == '-')
        return fmt("before swctl %.*s at %s (%s)", (int)(d - 1 - what), what, when, d);
    return fmt("before swctl %s at %s", what, when);
}

static char *slurp(const char *file)
{
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return NULL;
    char *b = read_all(fd, NULL);
    close(fd);
    return b;
}

static int is_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* What grub boots is always what the root's /etc/sw/fstab mounts:
 * swctl's after every change, bootstrap.sh's for a new root.  The user's
 * own pieces: /etc/sw/grub.head (required), cmdline (options for every
 * entry), grub.entries (NAME OPTIONS, more entries) and grub.tail. */
int fl_write_grub(const char *root)
{
    char *top_dir = fmt("%s/", root), *cfg = fmt("%s/boot/grub/grub.cfg", root);
    char *uuid, *partuuid, *subvol;
    /* A root that grub doesn't boot, none installed on it (no
     * /boot/grub/i386-pc, x86_64-efi or arm64-efi, grub-install's): left
     * alone, nothing said, as a CI build root or Unkernel's, whose kernel
     * the page boots.  (The boot test writes it again once it has
     * installed grub.) */
    const char *platforms[] = { "i386-pc", "x86_64-efi", "arm64-efi" };
    int installed = 0;
    for (size_t i = 0; i < 3; i++) {
        char *d = fmt("%s/boot/grub/%s", root, platforms[i]);
        struct stat st;
        installed |= stat(d, &st) == 0 && S_ISDIR(st.st_mode);
        free(d);
    }
    if (!installed)
        return 0;
    if (root_of(top_dir, &uuid, &partuuid, &subvol) < 0) {
        fl_log("grub: %s is no btrfs file system: %s left as it is", top_dir, cfg);
        return 0;
    }
    if (!*partuuid || !*uuid) {
        fl_log("grub: %s has no partition UUID or file system UUID: %s left as it is", top_dir, cfg);
        return 0;
    }
    char *top = *subvol ? fmt("/%s", subvol) : sdup("");
    char *fstab = fmt("%s/etc/sw/fstab", root), *linux_img = fl_fstab_source(fstab, "/sw/linux");
    if (!linux_img)
        return -1;
    if (!*linux_img) {
        fl_log("grub: no /sw/linux in %s: %s left as it is", fstab, cfg);
        return 0;
    }
    char *head = fmt("%s/etc/sw/grub.head", root), *cmdline = fmt("%s/etc/sw/cmdline", root);
    char *tail = fmt("%s/etc/sw/grub.tail", root), *entries = fmt("%s/etc/sw/grub.entries", root);
    if (!is_file(head))
        return fl_fail("grub: no %s (bootstrap.sh gives a root boot/grub/grub.head): %s left as it is", head, cfg);
    char *opts = is_file(cmdline) ? slurp(cmdline) : sdup("");
    size_t ol = strlen(opts);
    while (ol > 0 && opts[ol - 1] == '\n')
        opts[--ol] = '\0';
    struct fl_strv snaps = { 0 };
    fl_snapshots_of(root, &snaps);
    char *grub_dir = fmt("%s/boot/grub", root);
    if (mkdir_p(grub_dir) < 0)
        return -1;
    char *tmp = fmt("%s.new", cfg), *ver;
    if (fl_image_parts(linux_img, NULL, &ver, NULL) < 0)
        return fl_fail("grub: %s's /sw/linux, %s, is no image named by its sha256", fstab, linux_img);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return fl_fail("%s: %s", tmp, strerror(errno));
    char *h = slurp(head);
    fputs("# generated from /etc/sw/fstab (write_grub): edit /etc/sw/grub.head, /etc/sw/cmdline, "
          "/etc/sw/grub.entries and /etc/sw/grub.tail, not this\n", f);
    fputs(h ? h : "", f);
    fprintf(f, "\ninsmod btrfs\ninsmod part_gpt\nsearch --no-floppy --fs-uuid --set=root %s\n\n", uuid);
    char *title = fmt("Fluffy Linux %s", ver), *img = fmt("%s%s", top, linux_img);
    int rc = grub_entry(f, title, img, partuuid, subvol, opts);
    /* (Each NAME OPTIONS line as bash's read -r name more: an unended last
     * line is not read; a name starting # is a comment.) */
    char *e = is_file(entries) ? slurp(entries) : NULL;
    for (char *line = e, *nl; rc == 0 && line && (nl = strchr(line, '\n')); line = nl + 1) {
        *nl = '\0';
        char *name = line + strspn(line, " \t");
        char *more = name + strcspn(name, " \t");
        if (*more)
            *more++ = '\0';
        more += strspn(more, " \t");
        for (char *m = more + strlen(more); m > more && (m[-1] == ' ' || m[-1] == '\t');)
            *--m = '\0';
        if (*name && *name != '#') {
            char *t = fmt("Fluffy Linux %s (%s)", ver, name), *o = fmt("%s%s%s", opts, *opts ? " " : "", more);
            rc = grub_entry(f, t, img, partuuid, subvol, o);
            free(t);
            free(o);
        }
    }
    /* The newest five snapshots, newest first, each its own kernel from
     * its own /var/sw and its own subvolume, fluffy_snapshot=1 (swmount
     * boots it over a tmpfs). */
    for (size_t s = snaps.n; rc == 0 && s-- > 0 && s + FL_SNAPSHOTS_KEPT >= snaps.n;) {
        const char *snap = fl_base_name(snaps.v[s]);
        char *sf = fmt("%s/etc/sw/fstab", snaps.v[s]), *src = fl_fstab_source(sf, "/sw/linux");
        if (!src)
            rc = -1;
        else if (*src) {
            char *what = snapshot_title(snap), *t = fmt("Fluffy Linux, as %s", what);
            char *si = fmt("%s" FL_SNAPSHOTS "/%s%s", top, snap, src);
            char *sv = fmt("%s" FL_SNAPSHOTS "/%s", subvol, snap);
            char *o = fmt("%s%sfluffy_snapshot=1", opts, *opts ? " " : "");
            rc = grub_entry(f, t, si, partuuid, sv, o);
            free(what), free(t), free(si), free(sv), free(o);
        }
        free(sf);
        free(src);
    }
    char *tl = is_file(tail) ? slurp(tail) : NULL;
    fputs(tl ? tl : "", f);
    if (fclose(f) != 0 && rc == 0)
        rc = fl_fail("%s: %s", tmp, strerror(errno));
    if (rc == 0 && rename(tmp, cfg) < 0)
        rc = fl_fail("mv: %s: %s", tmp, strerror(errno));
    fl_strv_free(&snaps);
    return rc;
}

/* ---- the registry ------------------------------------------------------------------------------- */

/* The OCI registry images and worlds come from, HOST/REPOSITORY, read
 * anonymously or as a token file's user, by libcurl (the user, 2026-12-16:
 * "I'm pretty sure libcurl allows parallel downloads so we should be using
 * that if we can.  Especially if it has progress call backs"): its multi
 * interface, every transfer at once (up to XFER_MAX; HTTP/2 multiplexes
 * them on one connection where the registry speaks it).  The policy, the
 * curl program's that it replaces: a connection gets 30 s, a transfer that
 * moves nothing for a minute is cut, redirects followed; a token never on
 * a command line or in the environment.  A request is tried HTTP_TRIES
 * times in all on any error and on HTTP 408, 429 and 5xx (curl's --retry
 * 5 --retry-all-errors, waiting 1 s, then 2, 4...): the requests whose
 * body is kept whole here; a blob's tries are reg_fetch's, each resuming
 * where the last left off.  CURL_CA_BUNDLE, as the curl program reads it,
 * names the certificates to trust instead of the system's (a test's). */
#define HTTP_TRIES 6  /* tries of a request in all, as ci/fluffyci/registry.py's TRIES */
#define XFER_MAX 300  /* transfers at once, as the curl program's --parallel-max allowed */
static char *reg_name, *reg_host, *reg_repo, *reg_token_file, *reg_bearer;

int fl_registry_use(const char *name, const char *token_file)
{
    const char *slash = strchr(name, '/');
    free(reg_name), free(reg_host), free(reg_repo), free(reg_token_file), free(reg_bearer);
    reg_name = sdup(name);
    reg_host = slash ? need(strndup(name, (size_t)(slash - name))) : sdup(name);
    reg_repo = sdup(slash ? slash + 1 : name);
    reg_token_file = sdup(token_file);
    reg_bearer = NULL;
    return 0;
}

/* A transfer: URL into FILE (or, without one, into memory), as a blob
 * (only a 2xx's body kept, resumed where FILE ends; SIZE, its line's
 * X-fluffy.size, the meter's) or not; its outcome as the curl program's
 * --write-out said it: the HTTP status (0: none), curl's code, the bytes
 * read. */
struct xfer {
    const char *url, *file, *userpwd;
    struct curl_slist *headers;
    int blob, tries_left;
    FILE *out;
    char *mem;
    size_t mlen;
    CURL *e;
    long code;
    int rc;
    long long bytes;
    char err[CURL_ERROR_SIZE];
    curl_off_t from, now, size;
    long long due;
    int active, done;
};

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static size_t to_mem(char *p, size_t size, size_t n, void *arg)
{
    struct xfer *x = arg;
    x->mem = need(realloc(x->mem, x->mlen + size * n + 1));
    memcpy(x->mem + x->mlen, p, size * n);
    x->mlen += size * n;
    x->mem[x->mlen] = '\0';
    return size * n;
}

static int on_progress(void *arg, curl_off_t dltotal, curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
    struct xfer *x = arg;
    (void)dltotal, (void)ultotal, (void)ulnow;
    x->now = dlnow;
    return 0;
}

/* The download meter: one bar for all of a fetch's bytes, drawn on stderr
 * only when it is a terminal (and TERM no "dumb"), at most ten times a
 * second, then erased, so what follows reads as it would without (the
 * user, 2026-12-16: "Just one progress bar, cumulative of all bytes";
 * uv's, the model).  The total is exact from the first frame: the sum
 * of the images' sizes, which their lines give (X-fluffy.size: the user,
 * 2026-12-17, "Ok size goes in the fstab then"), as a world's manifest
 * gives its layers'.  Unicode's blocks where the locale is UTF-8, else
 * ASCII. */
struct meter {
    int on, utf8;
    long long start, last;
};

/* on_unkernel: whether the running kernel is Unkernel's (its release ends
 * -unkernel, or -unkernel+: CONFIG_LOCALVERSION in sw/unkernel's
 * configuration). */
static int on_unkernel(void)
{
    struct utsname u;
    uname(&u);
    size_t rl = strlen(u.release);
    return (rl >= 9 && !strcmp(u.release + rl - 9, "-unkernel")) ||
           (rl >= 10 && !strcmp(u.release + rl - 10, "-unkernel+"));
}

/* The relay's notice: on Unkernel, the browser's network goes through a
 * relay that may take seconds to wake, so on a terminal (the meter's
 * test) the first request of a process says so first, with no newline
 * (the user, 2026-12-18: "On unkernel only can swctl print 'starting
 * relay (~6 sec)...' which is overwritten by the progress bar when the
 * connection hits"); erased, \r and ESC[K, once a connection is up, a
 * request ends or fails, or the meter draws over it. */
static int relay_shown;
static void relay_say(void)
{
    static int said;
    const char *term = getenv("TERM");
    if (said)
        return;
    said = 1;
    if (on_unkernel() && isatty(2) && term && *term && strcmp(term, "dumb")) {
        fputs("starting relay (~6 s)... (browser only)", stderr);
        fflush(stderr);
        relay_shown = 1;
    }
}
static void relay_clear(void)
{
    if (relay_shown) {
        fputs("\r\033[K", stderr);
        fflush(stderr);
        relay_shown = 0;
    }
}

static void meter_start(struct meter *m)
{
    const char *term = getenv("TERM"), *lc = getenv("LC_ALL");
    if (!lc || !*lc)
        lc = getenv("LC_CTYPE");
    if (!lc || !*lc)
        lc = getenv("LANG");
    m->on = isatty(2) && term && *term && strcmp(term, "dumb");
    m->utf8 = lc && (strcasestr(lc, "utf-8") || strcasestr(lc, "utf8"));
    m->start = now_ms();
    m->last = 0;
}

static void meter_draw(struct meter *m, struct xfer *x, size_t n, int force)
{
    long long t = now_ms();
    if (!m->on || (!force && t - m->last < 100))
        return;
    m->last = t;
    double got = 0, total = 0, fresh = 0;
    size_t done = 0;
    for (size_t i = 0; i < n; i++) {
        got += (double)(x[i].from + x[i].now);
        fresh += (double)x[i].now;
        total += (double)x[i].size;
        done += x[i].done && x[i].rc == 0;
    }
    char g[32], tt[32], r[32], bar[3 * 30 + 1] = "";
    double secs = (double)(t - m->start) / 1000;
    fl_human(g, sizeof(g), got);
    fl_human(tt, sizeof(tt), total);
    fl_human(r, sizeof(r), secs > 0 ? fresh / secs : 0);
    char tail[160];
    int tl = snprintf(tail, sizeof(tail), " %s / %s  %s/s  %zu/%zu", g, tt, r, done, n);
    /* (The line fits the terminal, a column spare, the bar narrowed or
     * left out: a line that wraps is erased only in part, its first row
     * left behind.) */
    struct winsize ws;
    int cols = ioctl(2, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 ? ws.ws_col : 80;
    int width = cols - 1 - tl < 30 ? cols - 1 - tl : 30;
    if (width < 5)
        width = 0;
    int w = total > 0 ? (int)(width * (got < total ? got : total) / total) : 0;
    /* (U+2588 FULL BLOCK and U+2591 LIGHT SHADE, in UTF-8.) */
    for (int i = 0; i < width; i++)
        strcat(bar, i < w ? (m->utf8 ? "\xe2\x96\x88" : "#") : (m->utf8 ? "\xe2\x96\x91" : "-"));
    relay_shown = 0;
    fprintf(stderr, "\r\033[K%s%.*s", bar, cols - 1 - width, width ? tail : tail + 1);
    fflush(stderr);
}

static void meter_end(struct meter *m)
{
    if (m->on) {
        fputs("\r\033[K", stderr);
        fflush(stderr);
    }
}

/* curl_multi: the one multi handle every transfer is run by, libcurl's
 * global setup and the handle made the first time.  One, so that its
 * connections, TLS sessions and the CA store it parsed serve every
 * request after the first: a token, a manifest, the world's blobs, each
 * its own connection and TLS handshake when each call had a handle of
 * its own (in the browser's guest, 30 to 600 ms a handshake). */
static CURLM *curl_multi(void)
{
    static CURLM *m;
    if (!m) {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        m = need(curl_multi_init());
    }
    return m;
}

/* start: transfer X's next try handed to the multi handle M: its file
 * opened (a blob's for appending, resumed from its end; another's
 * anew), the policy and the progress callback set. */
static void start(CURLM *m, struct xfer *x)
{
    CURL *e = x->e ? x->e : (x->e = need(curl_easy_init()));
    curl_easy_reset(e);
    x->from = x->now = 0;
    x->code = 0;
    x->rc = 0;
    x->err[0] = '\0';
    free(x->mem);
    x->mem = NULL;
    x->mlen = 0;
    if (x->file) {
        x->out = fopen(x->file, x->blob ? "ab" : "wb");
        if (x->out && x->blob) {
            fseeko(x->out, 0, SEEK_END);
            x->from = ftello(x->out);
        }
    }
    curl_easy_setopt(e, CURLOPT_URL, x->url);
    curl_easy_setopt(e, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(e, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(e, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, x->err);
    /* (Each waits to share a connection the registry multiplexes, as the
     * curl program's --parallel does, rather than open its own: the 38
     * images of a system took 2.8 s the other way, 1.6 s this way.) */
    curl_easy_setopt(e, CURLOPT_PIPEWAIT, 1L);
    const char *ca = getenv("CURL_CA_BUNDLE");
    if (ca && *ca)
        curl_easy_setopt(e, CURLOPT_CAINFO, ca);
    if (x->headers)
        curl_easy_setopt(e, CURLOPT_HTTPHEADER, x->headers);
    if (x->userpwd)
        curl_easy_setopt(e, CURLOPT_USERPWD, x->userpwd);
    if (x->out) {
        curl_easy_setopt(e, CURLOPT_WRITEDATA, x->out);
    } else {
        curl_easy_setopt(e, CURLOPT_WRITEFUNCTION, to_mem);
        curl_easy_setopt(e, CURLOPT_WRITEDATA, x);
    }
    if (x->blob) {
        curl_easy_setopt(e, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(e, CURLOPT_RESUME_FROM_LARGE, x->from);
    }
    curl_easy_setopt(e, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(e, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(e, CURLOPT_XFERINFODATA, x);
    curl_easy_setopt(e, CURLOPT_PRIVATE, x);
    curl_multi_add_handle(m, e);
    x->active = 1;
}

/* transfers: the N transfers X, at most XFER_MAX at once, each tried as
 * its tries_left allow (curl's --retry: an error, or 408, 429, 5xx); with
 * METER, the download meter drawn.  Each one's outcome in it; curl's
 * error said, as the curl program said it, for each that failed. */
static void transfers(struct xfer *x, size_t n, int meter)
{
    CURLM *m = curl_multi();
    struct meter mt;
    size_t left = n, active = 0, next = 0;
    relay_say();
    meter_start(&mt);
    if (!meter)
        mt.on = 0;
    for (size_t i = 0; i < n; i++)
        x[i].due = 0, x[i].done = 0, x[i].active = 0, x[i].e = NULL;
    while (left > 0) {
        long long t = now_ms();
        /* (Retries due first, then transfers not started, up to the cap.) */
        for (size_t i = 0; i < n && active < XFER_MAX; i++)
            if (!x[i].done && !x[i].active && x[i].due && x[i].due <= t) {
                x[i].due = 0;
                start(m, &x[i]);
                active++;
            }
        while (next < n && active < XFER_MAX) {
            start(m, &x[next++]);
            active++;
        }
        int running;
        curl_multi_perform(m, &running);
        CURLMsg *msg;
        int q;
        while ((msg = curl_multi_info_read(m, &q))) {
            if (msg->msg != CURLMSG_DONE)
                continue;
            struct xfer *xi;
            curl_easy_getinfo(msg->easy_handle, CURLINFO_PRIVATE, (char **)&xi);
            curl_off_t got = 0;
            xi->rc = (int)msg->data.result;
            curl_easy_getinfo(msg->easy_handle, CURLINFO_RESPONSE_CODE, &xi->code);
            curl_easy_getinfo(msg->easy_handle, CURLINFO_SIZE_DOWNLOAD_T, &got);
            xi->bytes = got;
            curl_multi_remove_handle(m, msg->easy_handle);
            xi->active = 0;
            active--;
            if (xi->out) {
                fclose(xi->out);
                xi->out = NULL;
            }
            int transient = xi->code == 408 || xi->code == 429 || (xi->code >= 500 && xi->code < 600);
            if ((xi->rc != 0 || transient) && xi->tries_left > 0) {
                int tries = HTTP_TRIES - xi->tries_left;
                xi->tries_left--;
                xi->due = now_ms() + 1000LL * (1 << (tries - 1 < 0 ? 0 : tries - 1));
                continue;
            }
            relay_clear();
            if (xi->rc != 0) {
                meter_end(&mt);
                fl_log("curl: (%d) %s", xi->rc, xi->err[0] ? xi->err : curl_easy_strerror((CURLcode)xi->rc));
                mt.last = 0;
            }
            xi->done = 1;
            left--;
        }
        /* (A connection up: the relay is awake.) */
        for (size_t i = 0; relay_shown && i < n; i++) {
            curl_off_t up = 0;
            if (x[i].active && curl_easy_getinfo(x[i].e, CURLINFO_CONNECT_TIME_T, &up) == CURLE_OK && up > 0)
                relay_clear();
        }
        meter_draw(&mt, x, n, 0);
        if (left > 0)
            curl_multi_poll(m, NULL, 0, 100, NULL);
    }
    relay_clear();
    meter_end(&mt);
    for (size_t i = 0; i < n; i++)
        if (x[i].e)
            curl_easy_cleanup(x[i].e);
}

int fl_http_get(const char *url, const char *file, const char *protocols)
{
    struct xfer x = { 0 };
    x.url = url;
    x.file = file;
    x.tries_left = HTTP_TRIES - 1;
    /* (--fail and --proto: only a 2xx's body, only these protocols, on a
     * redirect too.) */
    char *protos = sdup(protocols[0] == '=' ? protocols + 1 : protocols);
    /* (One transfer: the policy start() sets, and these.) */
    CURLM *m = curl_multi();
    start(m, &x);
    /* (Now and then a connection to GitHub crawls for its whole life:
     * GCC's source took a runner 1341 s once, 26 s any other time.  So a
     * first try below 1 MB/s for a minute is given up for a new
     * connection, and the others go on as slowly as the line does.) */
    curl_easy_setopt(x.e, CURLOPT_LOW_SPEED_LIMIT, 1000000L);
    curl_easy_setopt(x.e, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(x.e, CURLOPT_PROTOCOLS_STR, protos);
    curl_easy_setopt(x.e, CURLOPT_REDIR_PROTOCOLS_STR, protos);
    int rc;
    for (;;) {
        int running;
        do {
            curl_multi_perform(m, &running);
            if (running)
                curl_multi_poll(m, NULL, 0, 100, NULL);
        } while (running);
        CURLMsg *msg;
        int q;
        rc = 0;
        while ((msg = curl_multi_info_read(m, &q)))
            if (msg->msg == CURLMSG_DONE)
                rc = (int)msg->data.result;
        curl_easy_getinfo(x.e, CURLINFO_RESPONSE_CODE, &x.code);
        curl_multi_remove_handle(m, x.e);
        if (x.out) {
            fclose(x.out);
            x.out = NULL;
        }
        int transient = x.code == 408 || x.code == 429 || (x.code >= 500 && x.code < 600);
        if ((rc == 0 && !transient) || x.tries_left == 0)
            break;
        sleep(1u << (HTTP_TRIES - 1 - x.tries_left));
        x.tries_left--;
        start(m, &x);
        curl_easy_setopt(x.e, CURLOPT_FAILONERROR, 1L);
        curl_easy_setopt(x.e, CURLOPT_PROTOCOLS_STR, protos);
        curl_easy_setopt(x.e, CURLOPT_REDIR_PROTOCOLS_STR, protos);
    }
    if (rc != 0)
        fl_log("curl: (%d) %s", rc, x.err[0] ? x.err : curl_easy_strerror((CURLcode)rc));
    curl_easy_cleanup(x.e);
    free(protos);
    return rc;
}

/* reg_auth: a bearer token for pulling, once, as the token file's user or
 * anonymously; -1 without one, said. */
static int reg_auth(void)
{
    if (reg_bearer)
        return 0;
    struct xfer x = { 0 };
    char *user = NULL;
    if (*reg_token_file && access(reg_token_file, R_OK) == 0) {
        char *tok = slurp(reg_token_file);
        size_t n = strlen(tok);
        while (n > 0 && tok[n - 1] == '\n')
            tok[--n] = '\0';
        user = fmt("fluffy:%s", tok);
        free(tok);
    }
    char *url = fmt("https://%s/token?scope=repository:%s:pull&service=%s", reg_host, reg_repo, reg_host);
    x.url = url;
    x.userpwd = user;
    x.tries_left = HTTP_TRIES - 1;
    transfers(&x, 1, 0);
    free(url);
    free(user);
    if (x.code != 200) {
        char code[8];
        snprintf(code, sizeof(code), "%03ld", x.rc == 0 || x.code ? x.code : 0L);
        fl_log("registry: no token from %s (HTTP %s)", reg_host, code);
        free(x.mem);
        return -1;
    }
    /* The token goes into a request's Authorization header, a line of its
     * own, so it is a bearer token's characters alone (RFC 6750's
     * b64token): libcurl sends a header as it is given, and a CR or LF
     * from the registry would end that line there and make the rest
     * header lines of the registry's own. */
    char *t = x.mem ? strstr(x.mem, "\"token\":\"") : NULL;
    size_t len = t ? strcspn(t + 9, "\"") : 0;
    if (t && strspn(t + 9, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~+/=") == len)
        reg_bearer = need(strndup(t + 9, len));
    else if (t)
        fl_log("registry: %s's token is no bearer token: refused", reg_host);
    free(x.mem);
    return reg_bearer && *reg_bearer ? 0 : -1;
}

/* reg_fetch: each of the N REFS of KIND (manifests: a tag or a digest;
 * blobs: sha256:SUM, of SIZES[i] bytes) into FILES[i], every transfer at
 * once, with the
 * bearer token, got again once if the registry answers 401; into CODES[i]
 * the HTTP status, "000" for none.  A manifest is each answer's body,
 * whatever its status.  A blob is kept only whole, tried here, each try
 * resuming where FILES[i] ends (curl's 33, a server that won't resume,
 * starts it again); blobs show the download meter.  -1 without a token. */
static int reg_fetch(const char *kind, char *const *refs, char *const *files, const long long *sizes, size_t n,
                     char (*codes)[4])
{
    int blobs = !strcmp(kind, "blobs"), tries = 0, renewed = 0;
    char *todo = need(calloc(n ? n : 1, 1));
    size_t left = n;
    memset(todo, 1, n);
    while (left > 0) {
        if (reg_auth() < 0) {
            free(todo);
            return -1;
        }
        tries++;
        struct xfer *x = need(calloc(left, sizeof(*x)));
        size_t *which = need(calloc(left, sizeof(*which))), m = 0;
        char *bearer = fmt("Authorization: Bearer %s", reg_bearer);
        struct curl_slist *h = curl_slist_append(NULL, bearer);
        if (!blobs)
            h = curl_slist_append(h, "Accept: application/vnd.oci.image.manifest.v1+json, application/vnd.oci.image.index.v1+json");
        for (size_t i = 0; i < n; i++)
            if (todo[i]) {
                x[m].url = fmt("https://%s/v2/%s/%s/%s", reg_host, reg_repo, kind, refs[i]);
                x[m].file = files[i];
                x[m].headers = h;
                x[m].blob = blobs;
                x[m].size = blobs ? sizes[i] : 0;
                x[m].tries_left = blobs ? 0 : HTTP_TRIES - 1;
                which[m++] = i;
            }
        transfers(x, m, blobs);
        int renew = 0, wait = 0;
        for (size_t k = 0; k < m; k++) {
            size_t i = which[k];
            char code[8];
            snprintf(code, sizeof(code), "%03ld", x[k].code);
            /* (An answer whose body curl didn't take whole is none.) */
            if (x[k].rc != 0 && x[k].code < 400)
                strcpy(code, "000");
            snprintf(codes[i], 4, "%.3s", code);
            int retry = !strcmp(code, "000") || !strcmp(code, "408") || !strcmp(code, "429") || code[0] == '5';
            if (!strcmp(code, "401") && !renewed) {
                renew = 1;
            } else if (blobs && tries < HTTP_TRIES && retry) {
                struct stat st;
                if (x[k].rc == 33)
                    unlink(files[i]);
                fl_log("registry: GET %s/%s: curl %d, HTTP %s: again in %d s, from byte %lld", kind, refs[i], x[k].rc,
                       code, 1 << tries, stat(files[i], &st) == 0 ? (long long)st.st_size : 0LL);
                wait = 1;
            } else {
                todo[i] = 0;
                left--;
            }
            free((char *)x[k].url);
            free(x[k].mem);
        }
        curl_slist_free_all(h);
        free(bearer);
        free(x);
        free(which);
        if (renew) {
            free(reg_bearer);
            reg_bearer = NULL;
            renewed = 1;
        }
        if (wait)
            sleep((unsigned)(1 << tries));
    }
    free(todo);
    return 0;
}

int fl_reg_get(char *const *files, char *const *sums, const long long *sizes, size_t n)
{
    struct fl_strv want = { 0 }, wsum = { 0 }, refs = { 0 };
    long long *wsize = need(calloc(n ? n : 1, sizeof(*wsize)));
    for (size_t i = 0; i < n; i++)
        if (!fl_check_sha256(files[i], sums[i])) {
            char *tmp = fmt("%s.new", files[i]), *ref = fmt("sha256:%s", sums[i]);
            unlink(tmp);
            wsize[want.n] = sizes[i];
            fl_strv_add(&want, tmp);
            fl_strv_add(&wsum, sums[i]);
            fl_strv_add(&refs, ref);
            free(tmp);
            free(ref);
        }
    if (want.n == 0)
        return free(wsize), 0;
    char (*codes)[4] = need(calloc(want.n, sizeof(*codes)));
    if (reg_fetch("blobs", refs.v, want.v, wsize, want.n, codes) < 0)
        return fl_fail("registry: no registry token");
    /* Each checked, then on disk (syncfs) before it is trusted, its sum
     * in its xattr and its name its own: a power cut must not leave a
     * short image marked as checked. */
    struct fl_strv bad = { 0 };
    char *good = need(calloc(want.n, 1));
    for (size_t i = 0; i < want.n; i++) {
        char hex[65];
        struct stat st;
        good[i] = is_file(want.v[i]) && fl_sha256_file(want.v[i], hex) == 0 && !strcmp(hex, wsum.v[i]);
        /* (Its image, but not the size its line gives: the line is
         * wrong, and the meter was.) */
        if (good[i] && stat(want.v[i], &st) == 0 && (long long)st.st_size != wsize[i]) {
            fl_log("registry: %.*s is %lld bytes, not the %lld its line gives", (int)strlen(want.v[i]) - 4, want.v[i],
                   (long long)st.st_size, wsize[i]);
            good[i] = 0;
        }
    }
    for (size_t i = 0; i < want.n; i++) {
        if (!good[i])
            continue;
        int fd = open(want.v[i], O_RDONLY | O_CLOEXEC);
        if (fd < 0 || syncfs(fd) < 0)
            return fl_fail("sync: %s: %s", want.v[i], strerror(errno));
        close(fd);
    }
    for (size_t i = 0; i < want.n; i++) {
        char *final = need(strndup(want.v[i], strlen(want.v[i]) - 4));
        if (good[i]) {
            fl_sha256_keep(want.v[i], wsum.v[i]);
            if (rename(want.v[i], final) < 0)
                return fl_fail("mv: %s: %s", want.v[i], strerror(errno));
        } else {
            unlink(want.v[i]);
            fl_strv_add(&bad, final);
        }
        free(final);
    }
    free(good);
    free(codes);
    free(wsize);
    if (bad.n) {
        fl_strv_sort(&bad);
        char *list = fl_strv_join(&bad, " ");
        return fl_fail("registry: could not fetch %s from %s", list, reg_name);
    }
    fl_strv_free(&want), fl_strv_free(&wsum), fl_strv_free(&refs);
    return 0;
}

int fl_size_of(const char *s, long long *size)
{
    char *end;
    errno = 0;
    long long v = strtoll(s ? s : "", &end, 10);
    if (!s || !*s || *end || errno || v < 0 || strspn(s, "0123456789") != strlen(s))
        return -1;
    *size = v;
    return 0;
}

int fl_fs_size(struct libmnt_fs *fs, long long *size)
{
    int failed = 0;
    char *v = fl_fs_opt(fs, "X-fluffy.size", &failed);
    if (failed)
        return -1;
    const char *target = fl_str(mnt_fs_get_target(fs));
    if (!v)
        return fl_fail("the line of %s has no X-fluffy.size", target);
    int rc = fl_size_of(v, size);
    if (rc < 0)
        fl_fail("the line of %s: X-fluffy.size is no byte count: %s", target, v);
    free(v);
    return rc;
}

int fl_reg_get_text(const char *lines)
{
    struct fl_strv l = { 0 }, files = { 0 }, sums = { 0 };
    fl_strv_split(&l, lines, '\n');
    long long *sizes = need(calloc(l.n ? l.n : 1, sizeof(*sizes)));
    int rc = 0;
    for (size_t i = 0; rc == 0 && i < l.n; i++) {
        if (!*l.v[i])
            continue;
        char *sz = strrchr(l.v[i], ' ');
        if (sz)
            *sz++ = '\0';
        char *sum = strrchr(l.v[i], ' ');
        if (!sum || fl_size_of(sz, &sizes[files.n]) < 0) {
            rc = fl_fail("reg_get: not FILE SUM SIZE: %s", l.v[i]);
            break;
        }
        *sum++ = '\0';
        fl_strv_add(&files, l.v[i]);
        fl_strv_add(&sums, sum);
    }
    if (rc == 0)
        rc = fl_reg_get(files.v, sums.v, sizes, files.n);
    free(sizes);
    fl_strv_free(&l), fl_strv_free(&files), fl_strv_free(&sums);
    return rc;
}

/* (An ERE match of RE in S: group 1 malloc'd into *M if M, else
 * whether it matched.) */
static int re_find(const char *re, const char *s, char **m)
{
    regex_t r;
    regmatch_t g[2];
    if (regcomp(&r, re, REG_EXTENDED) != 0)
        return 0;
    int found = regexec(&r, s, 2, g, 0) == 0;
    if (found && m)
        *m = need(strndup(s + g[1].rm_so, (size_t)(g[1].rm_eo - g[1].rm_so)));
    regfree(&r);
    return found;
}

/* One index entry, a JSON object of objects (its platform), within its
 * array: its end, or NULL (bash's ^[[:space:],]*(\{([^{}]|\{[^{}]*\})*\})). */
static const char *index_entry(const char *p, const char **start)
{
    p += strspn(p, " \t\r\n\f\v,");
    if (*p != '{')
        return NULL;
    *start = p++;
    for (int depth = 0; *p; p++) {
        if (*p == '{') {
            if (++depth > 1)
                return NULL;
        } else if (*p == '}') {
            if (depth == 0)
                return p + 1;
            depth--;
        }
    }
    return NULL;
}

/* A tag naming an OCI image index (a world joined for every platform CI
 * builds) gives the manifest of this system's platform's world, fetched by
 * its digest.  The kernel decides (the user, 2026-12-15: "Kernel deciding
 * sounds nice"): on Unkernel's kernel (its release ends -unkernel, or
 * -unkernel+), linux/arm64 with the variant unkernel; else the machine's,
 * linux/amd64 for x86_64, linux/arm64 with no variant for aarch64.  A
 * program compiled to WebAssembly, which that kernel tells that the
 * machine is wasm64, takes linux/wasm. */
int fl_reg_manifest(const char *tag, char **out)
{
    char tmpl[] = "/tmp/tmp.XXXXXXXXXX", code[1][4] = { "000" };
    int fd = mkstemp(tmpl);
    if (fd < 0)
        return fl_log("registry: mktemp: %s", strerror(errno)), 2;
    close(fd);
    char *refs[] = { (char *)tag }, *files[] = { tmpl };
    if (reg_fetch("manifests", refs, files, NULL, 1, code) < 0) {
        unlink(tmpl);
        fl_log("registry: no registry token");
        return 2;
    }
    char *m = slurp(tmpl);
    unlink(tmpl);
    if (!m)
        m = sdup("");
    size_t n = strlen(m);
    while (n > 0 && m[n - 1] == '\n')
        m[--n] = '\0';
    if (!strcmp(code[0], "404"))
        return free(m), 1;
    if (strcmp(code[0], "200")) {
        fl_log("registry: GET manifest %s: HTTP %s", tag, code[0]);
        return free(m), 2;
    }
    if (!re_find("\"mediaType\"[[:space:]]*:[[:space:]]*\"application/vnd\\.oci\\.image\\.index\\.v1\\+json\"", m, NULL)) {
        *out = m;
        return 0;
    }
    if (!strncmp(tag, "sha256:", 7)) {
        fl_log("registry: %s is an index, not a world's manifest", tag);
        return free(m), 2;
    }
    struct utsname u;
    uname(&u);
    const char *platform = !strcmp(u.machine, "x86_64") ? "amd64" : !strcmp(u.machine, "aarch64") ? "arm64" :
        !strcmp(u.machine, "wasm64") ? "wasm" : NULL;
    if (!platform) {
        fl_log("registry: no world is built for %s", u.machine);
        return free(m), 1;
    }
    const char *variant = on_unkernel() && !strcmp(platform, "arm64") ? "unkernel" : "";
    char *digest = NULL;
    const char *rest = strstr(m, "\"manifests\"");
    rest = rest ? strchr(rest, '[') : NULL;
    if (rest)
        rest++;
    for (const char *start, *end; rest && !digest && (end = index_entry(rest, &start)); rest = end) {
        char *entry = need(strndup(start, (size_t)(end - start))), *var = NULL, *arch_re, *dg = NULL;
        arch_re = fmt("\"architecture\"[[:space:]]*:[[:space:]]*\"%s\"", platform);
        int has_var = re_find("\"variant\"[[:space:]]*:[[:space:]]*\"([^\"]*)\"", entry, &var);
        if (re_find(arch_re, entry, NULL) && re_find("\"os\"[[:space:]]*:[[:space:]]*\"linux\"", entry, NULL) &&
            (has_var ? !strcmp(var, variant) : !*variant) &&
            re_find("\"digest\"[[:space:]]*:[[:space:]]*\"(sha256:[0-9a-f]{64})\"", entry, &dg))
            digest = dg;
        free(entry), free(var), free(arch_re);
    }
    free(m);
    if (!digest) {
        fl_log("registry: %s names no world of linux/%s%s%s (kernel %s)", tag, platform, *variant ? "/" : "", variant,
               u.release);
        return 1;
    }
    int rc = fl_reg_manifest(digest, out);
    free(digest);
    return rc;
}

/* layer_size: the size MANIFEST gives its layer SUM (OCI's descriptor,
 * as oras writes it: its digest, then its size) into SIZE; -1 without. */
static int layer_size(const char *manifest, const char *sum, long long *size)
{
    char *re = fmt("\"digest\":\"sha256:%s\",\"size\":([0-9]+)", sum), *got = NULL;
    int rc = re_find(re, manifest, &got) && fl_size_of(got, size) == 0 ? 0 : -1;
    free(re), free(got);
    return rc;
}

int fl_reg_layer(const char *manifest, const char *mediatype, char *sum, long long *size)
{
    char *esc = need(malloc(2 * strlen(mediatype) + 1)), *p = esc, *got = NULL;
    for (const char *s = mediatype; *s; s++) {
        if (*s == '.' || *s == '+')
            *p++ = '\\';
        *p++ = *s;
    }
    *p = '\0';
    char *re = fmt("\"mediaType\":\"%s\",\"digest\":\"sha256:([0-9a-f]{64})\"", esc);
    int found = re_find(re, manifest, &got);
    free(esc), free(re);
    if (!found)
        return -1;
    snprintf(sum, 65, "%s", got);
    free(got);
    return layer_size(manifest, sum, size);
}

char *fl_reg_image_digests(const char *dir, const char *tags)
{
    struct fl_strv t = { 0 }, files = { 0 }, lines = { 0 };
    fl_strv_split(&t, tags, '\n');
    for (size_t i = 0; i < t.n; i++) {
        char *f = fmt("%s/%zu", dir, i);
        fl_strv_add(&files, f);
        free(f);
    }
    char (*codes)[4] = need(calloc(t.n ? t.n : 1, sizeof(*codes)));
    if (reg_fetch("manifests", t.v, files.v, NULL, t.n, codes) < 0) {
        fl_fail("registry: no registry token");
        return NULL;
    }
    for (size_t i = 0; i < t.n; i++) {
        if (!strcmp(codes[i], "200")) {
            char *m = slurp(files.v[i]), *l = m ? strstr(m, "\"layers\"") : NULL, *sum = NULL;
            long long size;
            if (!l || !re_find("\"digest\":\"sha256:([0-9a-f]{64})\"", l, &sum)) {
                fl_fail("registry: %s has no layer", t.v[i]);
                return NULL;
            }
            if (layer_size(l, sum, &size) < 0) {
                fl_fail("registry: %s gives its layer no size", t.v[i]);
                return NULL;
            }
            char *line = fmt("%s %s %lld", t.v[i], sum, size);
            fl_strv_add(&lines, line);
            free(line), free(sum), free(m);
        } else if (strcmp(codes[i], "404")) {
            fl_fail("registry: GET manifest %s: HTTP %s", t.v[i], codes[i]);
            return NULL;
        }
        unlink(files.v[i]);
    }
    char *s = fl_strv_join(&lines, "\n"), *r = fmt("%s%s", s, lines.n ? "\n" : "");
    free(s);
    free(codes);
    fl_strv_free(&t), fl_strv_free(&files), fl_strv_free(&lines);
    return r;
}
