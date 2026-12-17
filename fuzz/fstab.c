/*
 * fstab: a table's round trip, as swctl makes a selection.  The input is
 * an fstab's bytes (a world manifest, or a system's /etc/sw/fstab):
 * loaded by fl_table_load; its world header (fl_world_header) and
 * format (fl_world_format), each line's image size (fl_fs_size,
 * X-fluffy.size), groups
 * (fl_groups_of, fl_groups_text) and lines by package (fl_table_names,
 * fl_table_names_text) read; the NEEDS walk (fl_needs_closure, as named
 * and as a system mounts them: fl_closure_text both ways) from every
 * group's members; that closure written as a system's selection
 * (fl_system_fstab, sel.fstab here), and the selection loaded again.
 *
 * Beyond the sanitizers: a table libmount can't read, a cycle, a NEED
 * with no line fail (-1 and a message), never crash; and a selection
 * fl_system_fstab says it wrote loads again, its groups and lines by
 * package readable, every package line's image in /var/sw.  Anything
 * else aborts, saying which.  libmount's own parser is upstream's.
 *
 * Stubbed: fsync (harness.h says why).  sel.fstab is in the working
 * directory (fuzz/jail's).
 */
#include "harness.h"
#include "libfluffy.h"

/* Each line of T: FOR_LINES(T, FS) { ... }. */
#define FOR_LINES(t, fs)                                                                         \
    for (struct libmnt_iter *it_ = mnt_new_iter(MNT_ITER_FORWARD); it_; mnt_free_iter(it_), it_ = NULL) \
        for (struct libmnt_fs *fs; mnt_table_next_fs((t), it_, &fs) == 0;)

static struct libmnt_fs *line_by_name(const char *name, void *ctx)
{
    return fl_map_get(ctx, name);
}

static void check(int ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "fstab: %s (%s)\n", what, fl_error());
        abort();
    }
}

/* selection: T's groups' members (a world, with no groups: every
 * package) and all they NEED (final), written as sel.fstab, as swctl's
 * install_set and install do; loaded again. */
static void selection(struct libmnt_table *t, struct fl_groups *g)
{
    struct fl_map names = { 0 }, member = { 0 };
    struct fl_strv roots = { 0 }, all = { 0 };
    if (fl_table_names(t, &names) < 0)
        return;
    for (size_t i = 0; i < g->n; i++)
        for (size_t j = 0; j < g->v[i].members.n; j++)
            fl_map_put(&member, g->v[i].members.v[j], (void *)1);
    fl_map_keys(member.n ? &member : &names, &roots);
    if (fl_needs_closure(line_by_name, &names, 1, roots.v, roots.n, &all) < 0)
        return;
    struct libmnt_fs **lines = calloc(all.n + 1, sizeof(*lines));
    for (size_t i = 0; i < all.n; i++)
        check((lines[i] = fl_map_get(&names, all.v[i])) != NULL, "a closure's name has no line");
    unlink("sel.fstab");
    if (fl_system_fstab("sel.fstab", g, all.v, lines, all.n) == 0) {
        struct libmnt_table *s = fl_table_load("sel.fstab");
        check(s != NULL, "the selection written does not load");
        struct fl_groups sg = { 0 };
        struct fl_map sn = { 0 };
        check(fl_groups_of(s, &sg) == 0, "the selection's groups do not read");
        check(fl_table_names(s, &sn) == 0, "the selection's lines by package do not read");
        check(sn.n == all.n, "the selection lost or gained a package line");
        FOR_LINES(s, fs) {
            const char *src = fl_str(mnt_fs_get_source(fs));
            check(fl_fs_is_group(fs) || !strncmp(src, "/var/sw/", 8), "a package line's image is not in /var/sw");
        }
        mnt_unref_table(s);
    }
    free(lines);
    fl_strv_free(&roots);
    fl_strv_free(&all);
}

int main(void)
{
    while (__AFL_LOOP(1000)) {
        const char *f = file_of(0, __AFL_FUZZ_TESTCASE_BUF, __AFL_FUZZ_TESTCASE_LEN);
        struct libmnt_table *t = fl_table_load(f);
        if (!t)
            continue;
        free(fl_world_header(t));
        (void)fl_world_format(t);
        free(fl_groups_text(t));
        free(fl_table_names_text(t));
        FOR_LINES(t, fs) {
            long long size;
            fl_fs_size(fs, &size);
        }
        struct fl_groups g = { 0 };
        if (fl_groups_of(t, &g) == 0) {
            struct fl_strv roots = { 0 };
            for (size_t i = 0; i < g.n; i++)
                for (size_t j = 0; j < g.v[i].members.n; j++)
                    fl_strv_add(&roots, g.v[i].members.v[j]);
            struct fl_map names = { 0 };
            if (roots.n == 0 && fl_table_names(t, &names) == 0)
                fl_map_keys(&names, &roots);
            char *r = fl_strv_join(&roots, "\n");
            free(fl_closure_text(t, 0, r));
            free(fl_closure_text(t, 1, r));
            free(r);
            fl_strv_free(&roots);
            selection(t, &g);
        }
        mnt_unref_table(t);
    }
    return 0;
}
