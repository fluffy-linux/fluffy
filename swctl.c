/*
 * swctl - Fluffy's package manager: what a system mounts, from the worlds
 * it trusts (see NOTES, "The installer" and "Applying installs to a
 * running system: generations").
 *
 *   swctl upgrade        the newest world of the system's source installed
 *   swctl add [--group G] PKG...     PKGs added to the group G (default),
 *                        and all they need installed
 *   swctl remove [--group G] PKG...  PKGs taken out of the group G
 *                        (default), and what no group needs then no
 *                        longer installed
 *   swctl undo [SNAP]    the packages as they were at a snapshot (the
 *                        newest: the last change undone)
 *   swctl apply          the running system's tree made the selection's,
 *                        after a change that didn't go live
 *   swctl status         the processes that need a restart, and linux if
 *                        the next boot boots another
 *   swctl list installed the installed packages, their versions, and the
 *                        group members that keep each
 *   swctl list available the installed world's packages, their versions,
 *                        the installed ones marked
 *   swctl why PKG        the chains of NEEDS from each such member to PKG
 *
 * The system's state (FLUFFY=ROOT: a root's, not the running system's):
 *   /etc/sw/<source>.fstab.pub    the key a source's worlds are signed with
 *   /etc/sw/<source>.fstab.image  where its newest world is: REGISTRY:TAG
 *   /etc/sw/fstab                 the selection: the lines the system
 *                                 mounts, each naming its image in /var/sw
 *   /var/sw/fstab, fstab.sig      the world installed from, as signed
 *   /var/sw/ *.erofs              the images, named by their sha256
 *   /swmount                      the swmount package's binary, grub's init
 * A line of /etc/sw/fstab is a package's (/sw/NAME, its image in /var/sw,
 * its line the world's) or a group's (a name, mounting nothing): the
 * user's, its members its NEEDS.  swctl add and remove change the groups'
 * members, and nothing else does; an upgrade changes only what is under
 * them (the user, 2026-12-12: groups replaced keep marks).  A system
 * starts with the group system holding the package system, the base it
 * boots, so a plain swctl remove system (from default) can't take that
 * away.  The selection is every group's members and all they NEED.
 *
 * A change commits by one rename of /etc/sw/fstab (change).  On the
 * running system it then goes live as a new generation, which nitro
 * moves into, keeping its services (go_live).  On a root (FLUFFY) it takes
 * effect at that root's next boot.
 *
 * The rules it shares with swbuild and bootstrap.sh (the closure, the
 * selection's text, grub.cfg, /swmount, sha256s, the registry) are
 * libfluffy's (libfluffy.h).  Built with -DSWCTL_TIMES, each step's wall
 * time goes to stderr as "T NAME MS" (measurements only).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <regex.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/wait.h>
#include "libfluffy.h"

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

/* ---- failing, timing ---------------------------------------------------- */

#define say fl_log

/* fatal: the message (on Buildkite, a section opener first, so the
 * failure's section is open), then exit 1, which runs on_exit; in a
 * child of swctl's, _exit 1: on_exit is swctl's alone. */
static int child_proc;
static _Noreturn void fatal(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static _Noreturn void fatal(const char *fmt, ...)
{
    va_list ap;
    if (getenv("BUILDKITE"))
        say("^^^ +++");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    if (child_proc)
        child_exit(1);
    exit(1);
}
/* TRY: a libfluffy call that fails is fatal, with its message. */
#define TRY(x) do { if ((x) < 0) fatal("%s", fl_error()); } while (0)

static long long now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
#ifdef SWCTL_TIMES
#define TIMED(name, stmt) do { long long t_0 = now_us(); stmt; say("T %s %lld", name, (now_us() - t_0) / 1000); } while (0)
#else
#define TIMED(name, stmt) do { stmt; } while (0)
#endif

static char *xasprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static char *xasprintf(const char *fmt, ...)
{
    va_list ap;
    char *s;
    va_start(ap, fmt);
    if (vasprintf(&s, fmt, ap) < 0)
        fatal("swctl: out of memory");
    va_end(ap);
    return s;
}
static char *xstrdup(const char *s)
{
    char *d = strdup(s ? s : "");
    if (!d)
        fatal("swctl: out of memory");
    return d;
}

/* ---- files ------------------------------------------------------------------ */

/* slurp: FILE's bytes, NUL-ended (its length into LEN); NULL if it can't
 * be read.  slurp_text: as bash's "$(< FILE)", its last newlines gone. */
static char *slurp(const char *file, size_t *len)
{
    FILE *f = fopen(file, "re");
    char *b = NULL;
    size_t n = 0;
    if (!f)
        return NULL;
    ssize_t r = getdelim(&b, &n, '\0', f);
    /* (getdelim stops at a NUL: a file of text has none.) */
    fclose(f);
    if (r < 0) {
        free(b);
        b = xstrdup("");
        r = 0;
    }
    if (len)
        *len = (size_t)r;
    return b;
}
static char *slurp_text(const char *file)
{
    size_t n;
    char *b = slurp(file, &n);
    while (b && n > 0 && b[n - 1] == '\n')
        b[--n] = '\0';
    return b;
}
static int is_file(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}
static int is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}
static int exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}
static void mkdir_p(const char *dir)
{
    char *d = xstrdup(dir);
    for (char *p = d + 1; *p; p++)
        if (*p == '/') {
            *p = '\0';
            mkdir(d, 0755);
            *p = '/';
        }
    if (mkdir(d, 0755) < 0 && errno != EEXIST)
        fatal("mkdir: cannot create directory '%s': %s", d, strerror(errno));
    free(d);
}
static void sorted_glob(const char *pattern, struct fl_strv *out)
{
    glob_t g;
    if (glob(pattern, 0, NULL, &g) == 0)
        for (size_t i = 0; i < g.gl_pathc; i++)
            fl_strv_add(out, g.gl_pathv[i]);
    globfree(&g);
}
#define FICLONE 0x40049409 /* _IOW(0x94, 9, int): a file's extents shared (linux/fs.h) */

/* copy_reflink: SRC's bytes into a new DST, shared on disk where the file
 * system can (FICLONE: cp --reflink=auto), copied otherwise; with KEEP,
 * its mode and times kept as well (cp -a). */
static void copy_reflink(const char *src, const char *dst, int keep)
{
    struct stat st;
    char buf[1 << 16];
    ssize_t r = 0;
    int in = open(src, O_RDONLY | O_CLOEXEC), out = -1;
    if (in < 0 || fstat(in, &st) < 0)
        fatal("cp: cannot stat '%s': %s", src, strerror(errno));
    out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, keep ? st.st_mode & 07777 : 0644);
    if (out < 0)
        fatal("cp: cannot create '%s': %s", dst, strerror(errno));
    if (ioctl(out, FICLONE, in) < 0)
        while ((r = read(in, buf, sizeof(buf))) > 0)
            if (write(out, buf, (size_t)r) != r) {
                r = -1;
                break;
            }
    if (keep) {
        struct timespec times[2] = { st.st_atim, st.st_mtim };
        fchmod(out, st.st_mode & 07777);
        futimens(out, times);
    }
    if (r < 0 || close(out) < 0)
        fatal("cp: error writing '%s': %s", dst, strerror(errno));
    close(in);
}

/* ---- the state swctl reads ------------------------------------------------------ */

static const char *root = "";            /* FLUFFY's root, or "" */
static const char *self;                 /* $0, for usage */
static char *new_fstab;                  /* the new selection, aside until the commit */
static struct fl_strv exit_rm;           /* removed at exit */
static const char *change_how = "";
static int change_rc, change_open, change_live;
static char *change_snap;                /* the change's snapshot, once taken */

/* The world's lines, by package (the name of their mount point, /sw/NAME,
 * its image's package), each read the first time it is needed
 * (world_line): w_fs, the line, and w_src, the image's file, as the world
 * names it, its sha256 in its name.  A cross world's -passN builds, the
 * bootstrap's stages mounted where their final is, are no package to
 * install (NOTES: they are never distributed): their lines are passed
 * over, and a NEED of one is read as the final there. */
static struct libmnt_table *world_table;
static char *world_header;               /* KEY VALUE lines */
static struct fl_map w_fs, w_src;

/* The root's /etc/sw/fstab (installed_read): its groups, in order of
 * their lines, and installed, each package's line there by its name. */
static struct fl_groups groups;
static struct libmnt_table *installed_table;
static struct fl_map installed;

/* world_load: the world manifest FILE's lines into world_table (by
 * libmount, once) and its header; fatal unless it is one, of this
 * format (a world of another is refused by its number: no older world
 * is read, NOTES principle 0). */
static void world_load(const char *file)
{
    if (world_table)
        mnt_unref_table(world_table);
    TRY((world_table = fl_table_load(file)) ? 0 : -1);
    int n = fl_world_format(world_table);
    if (n > 0 && n != FL_WORLD_FORMAT)
        fatal("swctl: %s is a world of format %d; this swctl reads format %d", file, n, FL_WORLD_FORMAT);
    free(world_header);
    world_header = fl_world_header(world_table);
    if (!world_header)
        fatal("swctl: %s is no world manifest", file);
}
static char *header(const char *key)
{
    char *v = fl_header_get(world_header, key);
    return v ? v : xstrdup("");
}

/* world_check FILE: FILE.sig a good signature of FILE by a trusted key,
 * the root's /etc/sw/ *.fstab.pub (the trust store bootstrap fills), then
 * FILE loaded; fatal otherwise.  Only for a world swctl upgrade has just
 * fetched, the trust boundary of an upgrade over the internet; once
 * installed, a world is trusted as it is (the user: "verify should only
 * happen after upgrade pulls a new manifest and never again"). */
static void world_check(const char *file)
{
    struct fl_strv keys = { 0 };
    char *pat = xasprintf("%s/etc/sw/*.fstab.pub", root), *sig = xasprintf("%s.sig", file);
    sorted_glob(pat, &keys);
    if (keys.n == 0)
        fatal("swctl: no trusted keys (%s)", pat);
    for (size_t i = 0; i < keys.n; i++)
        if (fl_signify_verify(keys.v[i], file, sig) == 1) {
            world_load(file);
            return;
        }
    fatal("swctl: %s is not signed by a trusted key (%s)", file, fl_strv_join(&keys, " "));
}

/* world_check_lines: every line of the world checked, in one pass, where
 * a world comes in (swctl upgrade): each a -passN build's or a package's,
 * mounted on /sw/NAME, NAME plain, once, its image NAME's and named by its
 * sha256.  add and remove read only the lines they need (world_line). */
static void world_check_lines(void)
{
    struct fl_map seen = { 0 };
    struct libmnt_iter *it = mnt_new_iter(MNT_ITER_FORWARD);
    struct libmnt_fs *fs;
    while (mnt_table_next_fs(world_table, it, &fs) == 0) {
        const char *src = fl_str(mnt_fs_get_source(fs)), *tgt = fl_str(mnt_fs_get_target(fs));
        char *pkg = NULL;
        int named = fl_image_parts(src, &pkg, NULL, NULL) == 0;
        if (named && fl_pass_suffix(pkg))
            continue;
        const char *name = fl_base_name(tgt);
        if (strncmp(tgt, "/sw/", 4) || strcmp(tgt + 4, name) || !fl_plain_name(name))
            fatal("swctl: a world's line mounts no /sw/NAME: %s", tgt);
        if (fl_map_get(&seen, name))
            fatal("swctl: two lines of %s in the world", name);
        if (!named)
            fatal("swctl: the world's line of %s names no image by its sha256", name);
        if (strcmp(pkg, name))
            fatal("swctl: the world's line of %s names another package's image: %s", name, src);
        fl_map_put(&seen, name, (void *)1);
        free(pkg);
    }
    mnt_free_iter(it);
}

/* world_line NAME: the world's line of the package NAME, looked up by
 * libmount the first time (w_fs, w_src); NULL if the world has none.  Its
 * line is the one mounted on /sw/NAME that is no -passN build's: in a
 * native world the only one there; in a cross world a pass's may come
 * first, and the lines after it are read until the final's. */
static struct libmnt_fs *world_line(const char *name)
{
    struct libmnt_fs *fs = fl_map_get(&w_fs, name), *found = NULL;
    if (fs)
        return fs;
    char *tgt = xasprintf("/sw/%s", name), *pkg = NULL;
    struct libmnt_fs *first = mnt_table_find_target(world_table, tgt, MNT_ITER_FORWARD);
    const char *src = "";
    if (first) {
        struct libmnt_iter *it = mnt_new_iter(MNT_ITER_FORWARD);
        mnt_table_set_iter(world_table, it, first);
        while (!found && mnt_table_next_fs(world_table, it, &fs) == 0) {
            if (strcmp(fl_str(mnt_fs_get_target(fs)), tgt))
                continue;
            src = fl_str(mnt_fs_get_source(fs));
            char *p = NULL;
            int pass = fl_image_parts(src, &p, NULL, NULL) == 0 && fl_pass_suffix(p);
            free(p);
            if (!pass)
                found = fs;
        }
        mnt_free_iter(it);
    }
    free(tgt);
    if (!found)
        return NULL;
    if (fl_image_parts(src, &pkg, NULL, NULL) < 0 || strcmp(pkg, name))
        fatal("swctl: the world's line of %s names no image of %s by its sha256: %s", name, name, src);
    free(pkg);
    fl_map_put(&w_fs, name, found);
    fl_map_put(&w_src, name, xstrdup(src));
    return found;
}

/* source_ref: where the root's one source's newest world is, REGISTRY:TAG
 * (its /etc/sw/<source>.fstab.image; several sources are an open
 * question), malloc'd. */
static char *source_ref(void)
{
    struct fl_strv found = { 0 };
    char *pat = xasprintf("%s/etc/sw/*.fstab.image", root);
    sorted_glob(pat, &found);
    if (found.n == 0)
        fatal("no source (%s)", pat);
    if (found.n > 1)
        fatal("more than one source (%s): not yet", fl_strv_join(&found, " "));
    char *ref = slurp_text(found.v[0]);
    regex_t re;
    regcomp(&re, "^[a-z0-9.-]+(:[0-9]+)?/[a-z0-9._/-]+:[A-Za-z0-9._-]+$", REG_EXTENDED | REG_NOSUB);
    if (!ref || regexec(&re, ref, 0, NULL, 0))
        fatal("swctl: %s names no REGISTRY:TAG: %s", found.v[0], ref ? ref : "");
    regfree(&re);
    return ref;
}
/* registry_of: REF's registry used (REF less its :TAG). */
static void registry_of(const char *ref)
{
    char *name = xstrdup(ref);
    *strrchr(name, ':') = '\0';
    fl_registry_use(name, "");
    free(name);
}

/* installed_world: the root's installed world (/var/sw/fstab) loaded
 * (checked once, when upgrade fetched it), and its source's registry used
 * for images; fatal without one. */
static void installed_world(void)
{
    char *f = xasprintf("%s/var/sw/fstab", root);
    if (!is_file(f))
        fatal("swctl: no world installed (%s): swctl upgrade first", f);
    TIMED("world_load", world_load(f));
    registry_of(source_ref());
}

/* installed_read: the root's /etc/sw/fstab's groups and its packages'
 * lines by name; a bare root, its first upgrade, has neither. */
static void installed_read(void)
{
    char *f = xasprintf("%s/etc/sw/fstab", root);
    if (!is_file(f))
        return;
    TRY((installed_table = fl_table_load(f)) ? 0 : -1);
    TRY(fl_groups_of(installed_table, &groups));
    TRY(fl_table_names(installed_table, &installed));
}

/* install_set: into SET (by name: "world", or "installed" for a line kept
 * as it was), every group's members and all they NEED, by the world's
 * lines, or the installed line of a package the world no longer has ("if
 * a package is needed, it and it's transitive dependencies stay": the
 * user, 2026-12-12), said.  Fatal on a NEED in neither. */
static struct fl_strv kept_installed;   /* (upgrade says them) */
static struct libmnt_fs *install_line(const char *name, void *ctx)
{
    (void)ctx;
    struct libmnt_fs *fs = world_line(name);
    return fs ? fs : fl_map_get(&installed, name);
}
static void install_set(struct fl_map *set)
{
    struct fl_map member = { 0 };
    struct fl_strv roots = { 0 }, all = { 0 };
    for (size_t g = 0; g < groups.n; g++)
        for (size_t i = 0; !groups.v[g].gone && i < groups.v[g].members.n; i++)
            fl_map_put(&member, groups.v[g].members.v[i], (void *)1);
    fl_map_keys(&member, &roots);
    TRY(fl_needs_closure(install_line, NULL, 1, roots.v, roots.n, &all));
    memset(set, 0, sizeof(*set));
    fl_strv_free(&kept_installed);
    for (size_t i = 0; i < all.n; i++) {
        if (fl_map_get(&w_fs, all.v[i])) {
            fl_map_put(set, all.v[i], "world");
        } else {
            fl_map_put(set, all.v[i], "installed");
            fl_strv_add(&kept_installed, all.v[i]);
        }
    }
}

/* ---- images ------------------------------------------------------------------------- */

/* fetch_images: the image of each package of SET put in /var/sw: fetched
 * aside, its sha256 checked, synced, then renamed into place (reg_get),
 * the meter's total the sizes the world's lines give (X-fluffy.size: a
 * line without is refused); one there already is kept, and one kept as
 * installed has its image. */
static void fetch_images(void *arg)
{
    struct fl_map *set = arg;
    struct fl_strv names = { 0 }, files = { 0 }, sums = { 0 };
    char *dir = xasprintf("%s/var/sw", root);
    mkdir_p(dir);
    fl_map_keys(set, &names);
    long long *sizes = calloc(names.n + 1, sizeof(*sizes));
    if (!sizes)
        fatal("swctl: out of memory");
    for (size_t i = 0; i < names.n; i++) {
        if (!strcmp(fl_map_get(set, names.v[i]), "installed"))
            continue;
        char *file = xasprintf("%s/var/sw/%s", root, fl_base_name(fl_map_get(&w_src, names.v[i]))), *sum = NULL;
        fl_image_parts(file, NULL, NULL, &sum);
        if (fl_fs_size(fl_map_get(&w_fs, names.v[i]), &sizes[files.n]) < 0)
            fatal("swctl: %s", fl_error());
        fl_strv_add(&files, file);
        fl_strv_add(&sums, sum);
    }
    TIMED("reg_get", TRY(fl_reg_get(files.v, sums.v, sizes, files.n)));
}

/* restore_images: (undo's) each image the new fstab names that /var/sw
 * lacks copied back from the snapshot SNAP (reflinked), its sha256
 * checked, synced, then renamed into place. */
static void restore_images(void *arg)
{
    const char *snap = arg;
    struct libmnt_table *t;
    TRY((t = fl_table_load(new_fstab)) ? 0 : -1);
    struct libmnt_iter *it = mnt_new_iter(MNT_ITER_FORWARD);
    struct libmnt_fs *fs;
    while (mnt_table_next_fs(t, it, &fs) == 0) {
        if (fl_fs_is_group(fs))
            continue;
        const char *src = fl_str(mnt_fs_get_source(fs));
        char *sum = NULL, got[65];
        if (fl_image_parts(src, NULL, NULL, &sum) < 0)
            fatal("swctl: %s/etc/sw/fstab names no image by its sha256: %s", snap, src);
        if (fl_check_sha256(src, sum))
            continue;
        char *from = xasprintf("%s%s", snap, src), *tmp = xasprintf("%s.new", src);
        if (!is_file(from))
            fatal("swctl: %s is neither in /var/sw nor in %s", src, snap);
        copy_reflink(from, tmp, 0);
        TRY(fl_sha256_hash(tmp, got));
        if (strcmp(got, sum)) {
            unlink(tmp);
            fatal("swctl: %s is not its image", from);
        }
        int fd = open(tmp, O_RDONLY | O_CLOEXEC);
        if (fd < 0 || fsync(fd) < 0)
            fatal("sync: error syncing '%s': %s", tmp, strerror(errno));
        close(fd);
        if (rename(tmp, src) < 0)
            fatal("mv: %s: %s", tmp, strerror(errno));
        free(from), free(tmp), free(sum);
    }
    mnt_free_iter(it);
    mnt_unref_table(t);
}

/* ---- the change ---------------------------------------------------------------------- */

/* in_child: FN(ARG) in a child process (bash's subshell), for what
 * changes the process's own mount namespace; whether it exited 0. */
static int in_child(int (*fn)(void *), void *arg)
{
    int status;
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0)
        fatal("swctl: fork: %s", strerror(errno));
    if (pid == 0) {
        child_proc = 1;
        int rc = fn(arg);
        fflush(stderr);
        child_exit(rc);
    }
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            fatal("swctl: waitpid: %s", strerror(errno));
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
static int child_fail(const char *what, const char *arg)
{
    fprintf(stderr, "%s failed: %s (%s)\n", what, strerror(errno), arg);
    return 1;
}

/* swmount_to_root: the one package that reaches the root: if the new
 * fstab has swmount, its bin/swmount replaces /swmount, grub's init, in
 * one rename.  The snapshot of / covers it like the rest of a change. */
static void swmount_to_root(void)
{
    char *src = fl_fstab_source(new_fstab, "/sw/swmount");
    TRY(src ? 0 : -1);
    if (*src) {
        char *image = xasprintf("%s%s", root, src);
        TRY(fl_install_swmount(root, image));
        free(image);
    }
    free(src);
}

/* check_tree: the new fstab's tree mounted once by the new /swmount,
 * before anything commits, in a private throwaway mount namespace of a
 * child's own, the running tree detached there first, so every image is
 * mounted from its file, as at boot. */
static int check_tree_child(void *arg)
{
    if (unshare(CLONE_NEWNS) < 0)
        return child_fail("unshare", "CLONE_NEWNS");
    if (mount("none", "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0)
        return child_fail("mount", "/ private");
    if (umount2("/sw", MNT_DETACH) < 0)
        return child_fail("umount2", "/sw");
    if (fl_swmount_lines("/swmount", arg) < 0) {
        fprintf(stderr, "%s\n", fl_error());
        return 1;
    }
    return 0;
}
static void check_tree(void)
{
    struct libmnt_table *t;
    TRY((t = fl_table_load(new_fstab)) ? 0 : -1);
    if (!in_child(check_tree_child, t))
        fatal("swctl: the new tree doesn't mount (above): nothing changed");
    mnt_unref_table(t);
}

/* sync_root: the root's file system's writes on disk now (syncfs). */
static void sync_root(void)
{
    char *dir = xasprintf("%s/", root);
    int fd = open(dir, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || syncfs(fd) < 0)
        fatal("syncfs failed: %s (%s)", strerror(errno), dir);
    close(fd);
    free(dir);
}

/* commit: everything written before it on disk (sync_root), the new
 * fstab renamed over /etc/sw/fstab, and its directory synced, so the
 * rename is on disk too. */
static void commit(void)
{
    char *cur = xasprintf("%s/etc/sw/fstab", root), *dir = xasprintf("%s/etc/sw", root);
    TIMED("sync_root", sync_root());
    if (rename(new_fstab, cur) < 0)
        fatal("mv: %s: %s", new_fstab, strerror(errno));
    int fd = open(dir, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fsync(fd) < 0)
        fatal("sync: error syncing '%s': %s", dir, strerror(errno));
    close(fd);
}

/* put_file: DST replaced by a copy of SRC (cp -a) in one rename. */
static void put_file(const char *src, const char *dst)
{
    char *tmp = xasprintf("%s.put", dst);
    fl_strv_add(&exit_rm, tmp);
    copy_reflink(src, tmp, 1);
    if (rename(tmp, dst) < 0)
        fatal("mv: %s: %s", tmp, strerror(errno));
}

/* btrfs's ioctls (linux/btrfs.h): _IOW(0x94, 14, struct
 * btrfs_ioctl_vol_args) SUBVOL_CREATE and 15 SNAP_DESTROY, the struct an
 * fd and the name at 8; _IOW(0x94, 23, struct btrfs_ioctl_vol_args_v2)
 * SNAP_CREATE_V2, an fd, transid, flags, 32 bytes of union, the name at
 * 56; each 4096 bytes.  (linux/btrfs.h itself pulls in linux/fs.h's
 * mount API, which clashes with glibc's sys/mount.h.) */
struct btrfs_vol_args {
    int64_t fd;
    char name[4088];
};
struct btrfs_vol_args_v2 {
    int64_t fd;
    uint64_t transid, flags, unused[4];
    char name[4040];
};
#define BTRFS_IOC_SUBVOL_CREATE 0x5000940eUL  /* a subvolume made */
#define BTRFS_IOC_SNAP_DESTROY 0x5000940fUL   /* a subvolume deleted */
#define BTRFS_IOC_SNAP_CREATE_V2 0x50009417UL /* a snapshot taken */
#define BTRFS_SUBVOL_RDONLY 2                 /* SNAP_CREATE_V2's flags: read-only */
#define BTRFS_MAGIC 0x9123683e                /* statfs's f_type */

/* btrfs_ioctl: REQUEST on DIR with NAME (and, for SNAP_CREATE_V2, FD and
 * FLAGS); fatal, naming errno, on failure. */
static void btrfs_ioctl(const char *dir, unsigned long request, const char *name, int fd, uint64_t flags)
{
    int d = open(dir, O_RDONLY | O_CLOEXEC), rc;
    if (d < 0)
        fatal("open failed: %s (%s)", strerror(errno), dir);
    if (request == BTRFS_IOC_SNAP_CREATE_V2) {
        struct btrfs_vol_args_v2 a;
        memset(&a, 0, sizeof(a));
        a.fd = fd;
        a.flags = flags;
        snprintf(a.name, sizeof(a.name), "%s", name);
        rc = ioctl(d, request, &a);
    } else {
        struct btrfs_vol_args a;
        memset(&a, 0, sizeof(a));
        snprintf(a.name, sizeof(a.name), "%s", name);
        rc = ioctl(d, request, &a);
    }
    if (rc < 0)
        fatal("ioctl failed: %s (%s %#lx %s)", strerror(errno), dir, request, name);
    close(d);
}
static ino_t ino_of(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? st.st_ino : 0;
}

/* snapshot_take WHAT: on the running system, / snapshotted read-only into
 * /.snapshots before swctl WHAT changes it, as <UTC time>.swctl-WHAT (-N
 * for the Nth in one second).  / must be a btrfs subvolume, as Fluffy's
 * root always is; /.snapshots is made, a subvolume, the first time, so
 * that a snapshot of / leaves it out.  A root (FLUFFY) gets none. */
static void snapshot_take(const char *what)
{
    struct statfs sf;
    change_snap = NULL;
    if (*root)
        return;
    if (statfs("/", &sf) < 0 || sf.f_type != BTRFS_MAGIC || ino_of("/") != 256)
        fatal("swctl: / is no btrfs subvolume, as Fluffy's root always is: no snapshot, nothing changed");
    if (!exists(FL_SNAPSHOTS))
        btrfs_ioctl("/", BTRFS_IOC_SUBVOL_CREATE, &FL_SNAPSHOTS[1], 0, 0);
    if (ino_of(FL_SNAPSHOTS) != 256)
        fatal("swctl: %s is no btrfs subvolume: no snapshot taken, nothing changed", FL_SNAPSHOTS);
    char stamp[32], name[256];
    time_t now = time(NULL);
    strftime(stamp, sizeof(stamp), "%Y%m%dT%H%M%SZ", gmtime(&now));
    snprintf(name, sizeof(name), "%s.swctl-%s", stamp, what);
    for (int n = 2;; n++) {
        char *path = xasprintf(FL_SNAPSHOTS "/%s", name);
        int there = exists(path);
        free(path);
        if (!there)
            break;
        /* (A -N already there replaced: from the last - before a digit.) */
        for (char *p = name + strlen(name); p > name; p--)
            if (p[-1] == '-' && isdigit((unsigned char)p[0])) {
                p[-1] = '\0';
                break;
            }
        size_t len = strlen(name);
        snprintf(name + len, sizeof(name) - len, "-%d", n);
    }
    int src = open("/", O_RDONLY | O_CLOEXEC);
    btrfs_ioctl(FL_SNAPSHOTS, BTRFS_IOC_SNAP_CREATE_V2, name, src, BTRFS_SUBVOL_RDONLY);
    close(src);
    change_snap = xasprintf(FL_SNAPSHOTS "/%s", name);
}

/* snapshots_prune: swctl's snapshots but the newest five deleted, once a
 * change that took one is committed. */
static void snapshots_prune(void)
{
    struct fl_strv mine = { 0 };
    if (!change_snap)
        return;
    fl_snapshots_of("", &mine);
    for (size_t s = 0; s + FL_SNAPSHOTS_KEPT < mine.n; s++)
        btrfs_ioctl(FL_SNAPSHOTS, BTRFS_IOC_SNAP_DESTROY, fl_base_name(mine.v[s]), 0, 0);
}

/* ---- the running tree ----------------------------------------------------------------------- */

/* tree_change FSTAB: how PID 1's tree differs from FSTAB's lines, each
 * package by its mount point and its image's file name (its sha256):
 * "same" (the same lines, each once, as the tree's mounts), "adds" (every
 * mount of the tree a line of FSTAB, and FSTAB more: their mount points
 * into tree_added), or "other".  The running system is the record of what
 * is live. */
static struct fl_strv tree_added;
static const char *tree_change(const char *fstab)
{
    struct fl_map have = { 0 }, seen = { 0 };
    struct fl_strv dirs = { 0 };
    size_t matched = 0;
    int dup = 0;
    struct fl_map sources = { 0 };
    fl_strv_free(&tree_added);
    TRY(fl_mount_sources("/proc/1/mountinfo", &sources));
    sorted_glob("/proc/1/root/sw/*", &dirs);
    for (size_t i = 0; i < dirs.n; i++) {
        char *file = fl_mounted_image(&sources, dirs.v[i]);
        if (!file)
            continue;
        char *key = xasprintf("%s /sw/%s", fl_base_name(file), fl_base_name(dirs.v[i]));
        fl_map_put(&have, key, (void *)1);
        free(key), free(file);
    }
    struct libmnt_table *t;
    TRY((t = fl_table_load(fstab)) ? 0 : -1);
    struct libmnt_iter *it = mnt_new_iter(MNT_ITER_FORWARD);
    struct libmnt_fs *fs;
    while (mnt_table_next_fs(t, it, &fs) == 0) {
        if (fl_fs_is_group(fs))
            continue;
        const char *tgt = fl_str(mnt_fs_get_target(fs));
        char *key = xasprintf("%s %s", fl_base_name(fl_str(mnt_fs_get_source(fs))), tgt);
        if (fl_map_get(&seen, key))
            dup = 1;
        else if (fl_map_get(&have, key))
            matched++;
        else
            fl_strv_add(&tree_added, tgt);
        fl_map_put(&seen, key, (void *)1);
        free(key);
    }
    mnt_free_iter(it);
    mnt_unref_table(t);
    if (!dup && matched == have.n)
        return tree_added.n ? "adds" : "same";
    return "other";
}

/* kmsg: MSG, "swctl: " first, in the kernel's log (not on stderr: the
 * user reads the change's summary there). */
static void kmsg(const char *msg)
{
    char *line = xasprintf("swctl: %s\n", msg);
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (fd < 0 || write(fd, line, strlen(line)) < 0)
        say("swctl: (not in the kernel's log)");
    if (fd >= 0)
        close(fd);
    free(line);
}

/* linux_next: "linux OLD → NEW at the next boot" when the image the
 * running kernel booted from (the source of /run/kernel/modules, which
 * swmount bound at boot) is not the one /etc/sw/fstab's /sw/linux names,
 * which grub boots next; else NULL. */
static char *linux_next(void)
{
    struct fl_map sources = { 0 };
    TRY(fl_mount_sources("/proc/self/mountinfo", &sources));
    char *want = fl_fstab_source("/etc/sw/fstab", "/sw/linux"), *have = fl_mounted_image(&sources, "/run/kernel/modules");
    TRY(want ? 0 : -1);
    if (have && *have && strcmp(have, want))
        return xasprintf("linux %s → %s at the next boot", have, *want ? want : "none");
    return NULL;
}

/* go_live: the running system moved into a new generation of the
 * selection.  In a copy of PID 1's mount namespace (setns, then unshare,
 * propagation unchanged: its mounts stay shared with the system's, while
 * /sw is private), /swmount builds the tree from /etc/sw/fstab, carrying
 * over each unchanged mount, and runs nitroctl, which asks nitro to
 * re-execute as the new tree's nitro in that namespace; both named
 * through the child's own /proc entry, which stays the same through
 * swmount and nitroctl: neither forks.  Whether nitro moved is read from
 * PID 1's namespace, not from nitroctl, which may time out after nitro
 * moved.  If it didn't, the change is committed but not live (change_rc
 * 1): swctl apply makes it live, unless the new nitro refused the old
 * one's state and went back (NITRO_REEXEC_FAILED in PID 1's environment),
 * when only a reboot can run it.  Each outcome goes in the kernel's log. */
static char *ns_of(const char *path)
{
    char buf[128];
    ssize_t n = readlink(path, buf, sizeof(buf) - 1);
    buf[n < 0 ? 0 : n] = '\0';
    return xstrdup(buf);
}
static void go_live(void)
{
    char *was = ns_of("/proc/1/ns/mnt");
    long long t0 = now_us();
    int pipefd[2], status;
    if (pipe2(pipefd, O_CLOEXEC) < 0)
        fatal("swctl: pipe: %s", strerror(errno));
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0)
        fatal("swctl: fork: %s", strerror(errno));
    if (pid == 0) {
        child_proc = 1;
        int one = open("/proc/1/ns/mnt", O_RDONLY | O_CLOEXEC);
        dup2(pipefd[1], 1);
        dup2(pipefd[1], 2);
        if (one < 0 || setns(one, CLONE_NEWNS) < 0 || unshare(CLONE_NEWNS) < 0)
            child_exit(child_fail("setns/unshare", "/proc/1/ns/mnt"));
        char nitro[64], ns[64];
        snprintf(nitro, sizeof(nitro), "/proc/%d/root/sw/nitro/bin/nitro", getpid());
        snprintf(ns, sizeof(ns), "/proc/%d/ns/mnt", getpid());
        char *argv[] = { "/swmount", "/sw/nitro/bin/nitroctl", "-t", "60", "Reexec", nitro, ns, NULL };
        before_exec();
        execv(argv[0], argv);
        child_exit(child_fail("exec", argv[0]));
    }
    close(pipefd[1]);
    FILE *f = fdopen(pipefd[0], "r");
    char *out = NULL;
    size_t cap = 0;
    ssize_t n = f ? getdelim(&out, &cap, '\0', f) : -1;
    if (f)
        fclose(f);
    if (n < 0) {
        free(out);
        out = xstrdup("");
        n = 0;
    }
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            fatal("swctl: waitpid: %s", strerror(errno));
    while (n > 0 && out[n - 1] == '\n')
        out[--n] = '\0';
    /* (swmount's and nitroctl's lines said only when no new generation
     * came of them.) */
    if (strcmp(ns_of("/proc/1/ns/mnt"), was)) {
        char msg[128];
        snprintf(msg, sizeof(msg), "a new generation, nitro in it, in %lld ms", (now_us() - t0) / 1000);
        kmsg(msg);
        change_live = 1;
        change_how = linux_next();
        return;
    }
    if (n)
        say("%s", out);
    change_rc = 1;
    size_t en;
    char *env = slurp("/proc/1/environ", &en);
    int failed = 0;
    for (size_t i = 0; env && i < en; i += strlen(env + i) + 1)
        if (!strcmp(env + i, "NITRO_REEXEC_FAILED=1"))
            failed = 1;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 1 && strstr(out, "did not re-execute") && failed) {
        kmsg("no new generation: the new nitro can't take the running one's state, and went back");
        change_how = "committed, not live: the new nitro can't take over from the running one: reboot to run it";
    } else {
        kmsg("no new generation: the running system keeps its own");
        change_how = "committed, not live: swctl apply makes it live";
    }
}

/* root_peer: the peer group (shared:N) the / of PID's mount namespace is
 * in, by libmount's reading of its mountinfo, malloc'd; NULL in none. */
static char *root_peer(const char *pid)
{
    char *file = xasprintf("/proc/%s/mountinfo", pid), *peer = NULL;
    struct libmnt_table *t = mnt_new_table();
    if (t && mnt_table_parse_file(t, file) == 0) {
        struct libmnt_fs *fs = mnt_table_find_target(t, "/", MNT_ITER_BACKWARD);
        const char *f = fs ? mnt_fs_get_optional_fields(fs) : NULL;
        for (const char *s = f; s && (s = strstr(s, "shared:")); s++) {
            size_t len = strspn(s + 7, "0123456789");
            if ((s == f || s[-1] == ' ') && len && (s[7 + len] == ' ' || s[7 + len] == '\0')) {
                peer = strndup(s, 7 + len);
                break;
            }
        }
    }
    mnt_unref_table(t);
    free(file);
    return peer;
}

/* generation_add: (in a child) tree_added mounted in the generation of
 * PROC (/proc/PID): each a clone of PID 1's mount (open_tree: the mount
 * shared, nothing mounted anew) made in PID 1's namespace and
 * moved into PROC's, on a new directory of the tree's tmpfs, made
 * writable for the moment (swmount's flags); one there already kept. */
static int generation_add(void *arg)
{
    const char *proc = arg;
    const unsigned long tree_flags = MS_NODEV | MS_NOSUID | MS_NOEXEC;
    char *ns = xasprintf("%s/ns/mnt", proc);
    int one = open("/proc/1/ns/mnt", O_RDONLY | O_CLOEXEC), there = open(ns, O_RDONLY | O_CLOEXEC);
    if (one < 0 || there < 0)
        return child_fail("open", ns);
    for (size_t i = 0; i < tree_added.n; i++) {
        const char *d = tree_added.v[i];
        if (setns(one, CLONE_NEWNS) < 0)
            return child_fail("setns", "/proc/1/ns/mnt");
        int clone = open_tree(AT_FDCWD, d, OPEN_TREE_CLONE | O_CLOEXEC);
        if (clone < 0)
            return child_fail("open_tree", d);
        if (setns(there, CLONE_NEWNS) < 0)
            return child_fail("setns", ns);
        if (exists(d)) {
            close(clone);
            continue;
        }
        if (mount(NULL, "/sw", NULL, MS_REMOUNT | MS_BIND | tree_flags, NULL) < 0)
            return child_fail("mount", "/sw rw");
        if (mkdir(d, 0755) < 0)
            return child_fail("mkdir", d);
        if (mount(NULL, "/sw", NULL, MS_REMOUNT | MS_BIND | MS_RDONLY | tree_flags, NULL) < 0)
            return child_fail("mount", "/sw ro");
        if (move_mount(clone, "", AT_FDCWD, d, MOVE_MOUNT_F_EMPTY_PATH) < 0)
            return child_fail("move_mount", d);
        close(clone);
    }
    return 0;
}

/* extend_generations: after go_live made live a change that only adds
 * packages, each added package mounted in every older generation still in
 * use too, so that a session started before swctl add runs what it added
 * (the user, 2026-12-16: "if I install vim, I shouldn't have to log out to
 * use it").  An older generation is the mount namespace of a running
 * process (not a kernel thread) other than PID 1's whose / is in the peer
 * group of PID 1's (a build's namespace or swctl's check, private, is
 * none).  Nothing commits here: a failure leaves that generation as it
 * was, or with some of the packages, and is said. */
static void extend_generations(void)
{
    char *peer = root_peer("1");
    struct fl_strv procs = { 0 }, gens = { 0 };
    struct stat one, st, g;
    stat("/proc/1/ns/mnt", &one);
    sorted_glob("/proc/[0-9]*", &procs);
    fl_strv_sort(&procs);
    for (size_t i = 0; i < procs.n; i++) {
        char *exe = xasprintf("%s/exe", procs.v[i]), *ns = xasprintf("%s/ns/mnt", procs.v[i]);
        int skip = !exists(exe) || stat(ns, &st) < 0 || (st.st_dev == one.st_dev && st.st_ino == one.st_ino);
        for (size_t j = 0; !skip && j < gens.n; j++) {
            char *gns = xasprintf("%s/ns/mnt", gens.v[j]);
            if (stat(gns, &g) == 0 && g.st_dev == st.st_dev && g.st_ino == st.st_ino)
                skip = 1;
            free(gns);
        }
        if (!skip) {
            char *p = root_peer(procs.v[i] + 6);
            if (p && peer && !strcmp(p, peer))
                fl_strv_add(&gens, procs.v[i]);
            free(p);
        }
        free(exe), free(ns);
    }
    char *added = fl_strv_join(&tree_added, " ");
    for (size_t j = 0; j < gens.n; j++)
        if (!in_child(generation_add, gens.v[j]))
            say("swctl: the generation of %s's processes not given %s (above)", gens.v[j] + 6, added);
}

/* clean_images: every image in /var/sw that no line of /etc/sw/fstab
 * names deleted.  A mounted image stays readable while a generation mounts
 * it (its mount holds the file open); a snapshot keeps its own /var/sw for
 * undo. */
static void clean_images(void)
{
    char *f = xasprintf("%s/etc/sw/fstab", root), *pat = xasprintf("%s/var/sw/*.erofs", root);
    struct libmnt_table *t;
    struct fl_map named = { 0 };
    struct fl_strv files = { 0 };
    TRY((t = fl_table_load(f)) ? 0 : -1);
    struct libmnt_iter *it = mnt_new_iter(MNT_ITER_FORWARD);
    struct libmnt_fs *fs;
    while (mnt_table_next_fs(t, it, &fs) == 0)
        fl_map_put(&named, fl_str(mnt_fs_get_source(fs)), (void *)1);
    mnt_free_iter(it);
    mnt_unref_table(t);
    sorted_glob(pat, &files);
    for (size_t i = 0; i < files.n; i++) {
        struct stat st;
        if (stat(files.v[i], &st) < 0 || !S_ISREG(st.st_mode) || fl_map_get(&named, files.v[i] + strlen(root)))
            continue;
        if (unlink(files.v[i]) < 0)
            fatal("rm: cannot remove '%s': %s", files.v[i], strerror(errno));
    }
}

/* same_text: whether the files A and B both exist and hold the same text
 * (bash's "$(< A)" == "$(< B)": their last newlines aside). */
static int same_text(const char *a, const char *b)
{
    if (!is_file(a) || !is_file(b))
        return 0;
    char *x = slurp_text(a), *y = slurp_text(b);
    int same = x && y && !strcmp(x, y);
    free(x), free(y);
    return same;
}

static void restarts(struct fl_map *count);

/* ---- what a change did, said ------------------------------------------------------------- */

/* A change says what it did and nothing else (the user's votes on swctl's
 * lines, 2026-12-18: snapshots, downloads, mounts, generations, cleanup
 * unsaid): one line a kind of change that happened, in the order added,
 * removed, upgraded (an image changed, whether its version did or not),
 * the packages comma-separated; then the change's net effect on the
 * installed images, the new images' bytes less the old ones', on a line
 * of its own (the user: "Let's put the kb on its own line in all
 * cases"):
 *     foo added
 *     bar, baz removed
 *     qux upgraded
 *     1.4 MiB freed
 * ("N used" when it grew, or is 0).  Then, when
 * a change that removed or upgraded went live while services still run
 * the tree before (swctl status's count), one line saying so; and the
 * outcome of a change committed but not live, or a kernel the next boot
 * boots, as before.  Errors and refusals are as they were.
 *
 * The packages before and after a change: each one's image (its line's
 * source, in /var/sw) and its file's size, by name. */
struct pkgs {
    struct fl_map src, size;
};
static struct pkgs before, after;
static void pkgs_put(struct pkgs *p, const char *name, const char *src, const char *file)
{
    struct stat st;
    long long *z = malloc(sizeof(*z));
    if (!z)
        fatal("swctl: out of memory");
    *z = stat(file, &st) == 0 ? (long long)st.st_size : 0;
    fl_map_put(&p->src, name, xstrdup(src));
    fl_map_put(&p->size, name, z);
}
/* pkgs_of_fstab: FILE's packages (a selection's lines). */
static void pkgs_of_fstab(const char *file, struct pkgs *p)
{
    struct libmnt_table *t;
    struct fl_map names = { 0 };
    struct fl_strv keys = { 0 };
    memset(p, 0, sizeof(*p));
    TRY((t = fl_table_load(file)) ? 0 : -1);
    TRY(fl_table_names(t, &names));
    fl_map_keys(&names, &keys);
    for (size_t i = 0; i < keys.n; i++) {
        const char *src = fl_str(mnt_fs_get_source(fl_map_get(&names, keys.v[i])));
        char *file_of = xasprintf("%s%s", root, src);
        pkgs_put(p, keys.v[i], src, file_of);
        free(file_of);
    }
}
/* pkgs_of_tree: the packages PID 1's tree mounts (apply's before), each
 * image as its mount's source in PID 1's mountinfo names it. */
static void pkgs_of_tree(struct pkgs *p)
{
    struct fl_strv dirs = { 0 };
    struct fl_map sources = { 0 };
    memset(p, 0, sizeof(*p));
    TRY(fl_mount_sources("/proc/1/mountinfo", &sources));
    sorted_glob("/proc/1/root/sw/*", &dirs);
    for (size_t i = 0; i < dirs.n; i++) {
        char *file = fl_mounted_image(&sources, dirs.v[i]);
        if (!file)
            continue;
        char *src = xasprintf("/var/sw/%s", fl_base_name(file));
        pkgs_put(p, fl_base_name(dirs.v[i]), src, file);
        free(src), free(file);
    }
}
static long long pkg_size(const struct pkgs *p, const char *name)
{
    long long *z = fl_map_get(&p->size, name);
    return z ? *z : 0;
}

/* said_changes: the lines of what the change did, before to after; 0
 * when it changed no package (the command says its no-op). */
static int change_removed;
static int said_changes(void)
{
    struct fl_strv bn = { 0 }, an = { 0 }, added = { 0 }, removed = { 0 }, upgraded = { 0 };
    long long net = 0;
    char h[32];
    fl_map_keys(&before.src, &bn);
    fl_map_keys(&after.src, &an);
    for (size_t i = 0; i < an.n; i++) {
        const char *was = fl_map_get(&before.src, an.v[i]);
        if (!was) {
            fl_strv_add(&added, an.v[i]);
            net += pkg_size(&after, an.v[i]);
        } else if (strcmp(fl_base_name(was), fl_base_name(fl_map_get(&after.src, an.v[i])))) {
            fl_strv_add(&upgraded, an.v[i]);
            net += pkg_size(&after, an.v[i]) - pkg_size(&before, an.v[i]);
        }
    }
    for (size_t i = 0; i < bn.n; i++)
        if (!fl_map_get(&after.src, bn.v[i])) {
            fl_strv_add(&removed, bn.v[i]);
            net -= pkg_size(&before, bn.v[i]);
        }
    if (!added.n && !removed.n && !upgraded.n)
        return 0;
    if (added.n)
        say("%s added", fl_strv_join(&added, ", "));
    if (removed.n)
        say("%s removed", fl_strv_join(&removed, ", "));
    if (upgraded.n)
        say("%s upgraded", fl_strv_join(&upgraded, ", "));
    fl_human(h, sizeof(h), (double)(net < 0 ? -net : net));
    say("%s %s", h, net < 0 ? "freed" : "used");
    change_removed = removed.n || upgraded.n;
    return 1;
}

/* said_after: the services still on the tree before, after a change that
 * removed or upgraded went live (swctl status's count, logins aside);
 * then the outcome a change's go_live left (not live; linux next). */
static void said_after(void)
{
    if (change_live && change_removed) {
        struct fl_map count = { 0 };
        size_t n = 0;
        restarts(&count);
        n = count.n - (fl_map_get(&count, "?") ? 1 : 0);
        if (n == 1)
            say("1 service still runs the old packages until restarted: swctl status");
        else if (n > 1)
            say("%zu services still run the old packages until restarted: swctl status", n);
    }
    if (change_how && *change_how)
        say("%s", change_how);
}

/* change WHAT WORLD IMAGES ARG: the change WHAT, from the selection to the
 * new fstab, with WORLD (and WORLD.sig) the world it installs from, or
 * none; IMAGES(ARG) puts the images the new fstab names in /var/sw.  The
 * steps:
 *   1. a running system's / snapshotted;
 *   2. the images put in /var/sw, which no current line can lose;
 *   3. the world renamed into place;
 *   4. /swmount renamed into place;
 *   5. on a running system, the new tree mounted once (check_tree);
 *   6. the commit: one rename of /etc/sw/fstab;
 *   7. grub.cfg rewritten, and synced, so it names the images the new
 *      fstab names before any is deleted;
 *   8. on a running system, the change made live (go_live), unless PID
 *      1's tree mounts the new fstab already; a change that only adds
 *      packages mounts them in the older generations too;
 *   9. the images no line names deleted, and synced.
 * A failure before the commit leaves the selection as it was and drops
 * the snapshot (on_exit); the images it fetched go at the next change.  A
 * change that changes nothing (the same fstab and world) does nothing,
 * and takes no snapshot. */
static void change(const char *what, const char *world, void (*images)(void *), void *arg)
{
    char *cur = xasprintf("%s/etc/sw/fstab", root), *cur_world = xasprintf("%s/var/sw/fstab", root);
    if (same_text(new_fstab, cur) && (!world || same_text(world, cur_world))) {
        unlink(new_fstab);
        return;
    }
    if (is_file(cur))
        pkgs_of_fstab(cur, &before);
    /* (How PID 1's tree differs from the new fstab, read first: nothing
     * changes that tree before go_live, and the check's mounts leave the
     * kernel and udev work that slows whatever follows.) */
    const char *how = "";
    if (!*root)
        TIMED("tree_change", how = tree_change(new_fstab));
    change_open = 1;
    TIMED("snapshot_take", snapshot_take(what));
    TIMED("images", images(arg));
    if (world) {
        char *sig = xasprintf("%s.sig", world), *cur_sig = xasprintf("%s/var/sw/fstab.sig", root);
        put_file(sig, cur_sig);
        put_file(world, cur_world);
    }
    TIMED("swmount_to_root", swmount_to_root());
    if (!*root)
        TIMED("check_tree", check_tree());
    TIMED("commit", commit());
    change_open = 0;
    pkgs_of_fstab(cur, &after);
    TIMED("write_grub", TRY(fl_write_grub(root)));
    TIMED("sync_root", sync_root());
    TIMED("snapshots_prune", snapshots_prune());
    if (!*root && strcmp(how, "same")) {
        TIMED("go_live", go_live());
        if (!strcmp(how, "adds"))
            TIMED("extend_generations", extend_generations());
    }
    TIMED("clean_images", clean_images());
    TIMED("sync_root", sync_root());
}

/* install SET WHAT [WORLD]: the change WHAT to the selection SET, with
 * WORLD the world installed from (upgrade's).  The new fstab has the
 * groups' lines, as add or remove left them, then each package's in SET:
 * the world's, naming its image in /var/sw, or the installed line of one
 * the world no longer has. */
static void install(struct fl_map *set, const char *what, const char *world)
{
    struct fl_strv names = { 0 };
    char *dir = xasprintf("%s/etc/sw", root);
    fl_map_keys(set, &names);
    struct libmnt_fs **lines = calloc(names.n + 1, sizeof(*lines));
    if (!lines)
        fatal("swctl: out of memory");
    for (size_t i = 0; i < names.n; i++)
        lines[i] = fl_map_get(!strcmp(fl_map_get(set, names.v[i]), "installed") ? &installed : &w_fs, names.v[i]);
    mkdir_p(dir);
    fl_strv_add(&exit_rm, new_fstab);
    TIMED("system_fstab", TRY(fl_system_fstab(new_fstab, &groups, names.v, lines, names.n)));
    TIMED("change", change(what, world, fetch_images, set));
}

/* lock: this swctl the only one changing the root, by an exclusive flock
 * on /var/sw/swctl.lock, held until swctl exits.  A second swctl waits,
 * naming the first's PID, which the lock file holds for that message
 * alone.  Then the files a swctl cut short left aside (a new fstab,
 * downloads, copies) are removed: none was ever used. */
static void lock(void)
{
    char *dir = xasprintf("%s/var/sw", root), *file = xasprintf("%s/var/sw/swctl.lock", root);
    mkdir_p(dir);
    int fd = open(file, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0)
        fatal("swctl: %s: %s", file, strerror(errno));
    if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        char *holder = slurp_text(file);
        say("swctl: waiting for swctl PID %s to finish (%s)", holder && *holder ? holder : "?", file);
        if (flock(fd, LOCK_EX) < 0)
            fatal("flock failed: %s", strerror(errno));
    }
    FILE *f = fopen(file, "we");
    if (f) {
        fprintf(f, "%d\n", getpid());
        fclose(f);
    }
    struct fl_strv left = { 0 };
    char *p1 = xasprintf("%s/var/sw/*.new", root), *p2 = xasprintf("%s/var/sw/*.put", root);
    char *sm = xasprintf("%s/swmount.new", root);
    fl_strv_add(&left, new_fstab);
    sorted_glob(p1, &left);
    sorted_glob(p2, &left);
    fl_strv_add(&left, sm);
    for (size_t i = 0; i < left.n; i++)
        if (exists(left.v[i])) {
            unlink(left.v[i]);
            say("swctl: %s, left by a swctl cut short, removed", left.v[i]);
        }
}

/* on_exit: the files exit_rm names removed; after a change that failed
 * before its commit, its snapshot deleted, since nothing changed. */
static void on_exit_rm(void)
{
    for (size_t i = 0; i < exit_rm.n; i++)
        unlink(exit_rm.v[i]);
    if (change_open && change_snap) {
        change_open = 0;
        btrfs_ioctl(FL_SNAPSHOTS, BTRFS_IOC_SNAP_DESTROY, fl_base_name(change_snap), 0, 0);
        say("swctl: failed before its commit: nothing changed; %s deleted", change_snap);
    }
}

/* ---- the commands -------------------------------------------------------------------------- */

/* swctl upgrade: the newest world of the root's source fetched and
 * checked, unless it is the one installed (its manifest names the
 * installed world's sha256: nothing to upgrade); refused if it is older
 * than the one installed (a registry serving an old signed world); then
 * installed: its images fetched, the
 * world kept as /var/sw/fstab, and /etc/sw/fstab the groups as they are
 * and the lines of all their members need. */
static void cmd_upgrade(int argc, char **argv)
{
    (void)argv;
    if (argc != 0)
        fatal("Usage: %s upgrade", self);
    lock();
    char *ref = source_ref(), *m = NULL, fstab[65], sig[65];
    long long sizes[2];
    char *new = xasprintf("%s/var/sw/fstab.new", root), *new_sig = xasprintf("%s.sig", new);
    char *cur = xasprintf("%s/var/sw/fstab", root), *old_created = NULL;
    struct fl_map set;
    registry_of(ref);
    /* (The tag moves: its manifest read once, both layers from that one.) */
    if (fl_reg_manifest(strrchr(ref, ':') + 1, &m) != 0)
        fatal("swctl: no world %s", ref);
    if (fl_reg_layer(m, "application/vnd.fluffy.fstab", fstab, &sizes[0]) < 0)
        fatal("swctl: %s has no fstab layer", ref);
    if (fl_reg_layer(m, "application/vnd.fluffy.signify", sig, &sizes[1]) < 0)
        fatal("swctl: no signature of the world %s", ref);
    /* The world installed already, its very bytes (the manifest names its
     * sha256): nothing to fetch, verify or install (the user, 2026-12-18:
     * its bytes were checked when they were installed). */
    char *sel = xasprintf("%s/etc/sw/fstab", root);
    if (is_file(sel) && fl_check_sha256(cur, fstab)) {
        say("nothing to upgrade");
        return;
    }
    mkdir_p(strndup(cur, strlen(cur) - 6));
    unlink(new), unlink(new_sig);
    /* (A world refused, or one installed, leaves nothing behind: on_exit.) */
    fl_strv_add(&exit_rm, new);
    fl_strv_add(&exit_rm, new_sig);
    char *files[] = { new, new_sig }, *sums[] = { fstab, sig };
    TRY(fl_reg_get(files, sums, sizes, 2));
    /* (The installed world's date alone, from its first lines: its rows
     * aren't read.) */
    if (is_file(cur)) {
        char *h = fl_world_header_file(cur);
        if (!h) {
            /* (world_load says why when it is another format's.) */
            world_load(cur);
            fatal("swctl: %s is no world manifest", cur);
        }
        old_created = fl_header_get(h, "created");
    }
    world_check(new);
    char *created = header("created");
    if (old_created && *old_created && strcmp(created, old_created) < 0)
        fatal("swctl: %s is older (%s) than the world installed (%s)", ref, created, old_created);
    world_check_lines();
    installed_read();
    /* A bare root's first upgrade, an install: its groups start as system,
     * holding the package system, the base it boots (the user, 2026-12-12:
     * "During bootstrap for normal tests, we add 'system' to the 'system'
     * group"), so that a plain swctl remove system can't take it away.
     * Here, not in bootstrap.sh, which also readies build roots, where no
     * system is installed. */
    if (!is_file(sel)) {
        fl_strv_add(&fl_group_add(&groups, "system")->members, "system");
    }
    install_set(&set);
    install(&set, "upgrade", new);
    if (!said_changes())
        say("nothing to upgrade");
    for (size_t i = 0; i < kept_installed.n; i++)
        say("%s stays as installed: the world has it no longer, and a group needs it", kept_installed.v[i]);
    said_after();
}

/* group_arg: the group an add or remove names (--group G, first), or
 * default; the packages after it. */
static const char *group_arg(int *argc, char ***argv)
{
    const char *g = "default";
    if (*argc > 0 && !strcmp((*argv)[0], "--group")) {
        if (*argc < 2)
            fatal("swctl: --group needs a group's name");
        g = (*argv)[1];
        *argc -= 2;
        *argv += 2;
    }
    if (!fl_plain_name(g))
        fatal("swctl: a group's name is a plain name: %s", g);
    return g;
}

/* swctl add [--group G] PKG...: PKGs added to the group G (default), and
 * all they need installed from the installed world.  A package in G
 * already is said so, and one wanted elsewhere too is fine. */
static void cmd_add(int argc, char **argv)
{
    const char *gname = group_arg(&argc, &argv);
    if (argc < 1)
        fatal("Usage: %s add [--group G] <package>...", self);
    TIMED("lock", lock());
    TIMED("installed_world", installed_world());
    TIMED("installed_read", installed_read());
    struct fl_group *g = fl_group_get(&groups, gname);
    struct fl_strv members = { 0 };
    for (size_t i = 0; g && i < g->members.n; i++)
        fl_strv_add(&members, g->members.v[i]);
    for (int i = 0; i < argc; i++) {
        if (!world_line(argv[i]))
            fatal("swctl: the installed world has no package %s", argv[i]);
        if (!fl_strv_has(&members, argv[i]))
            fl_strv_add(&members, argv[i]);
    }
    fl_strv_sort(&members);
    if (!g)
        g = fl_group_add(&groups, gname);
    g->members = members;
    struct fl_map set;
    TIMED("install_set", install_set(&set));
    install(&set, "add", NULL);
    if (!said_changes()) {
        struct fl_strv named = { 0 };
        for (int i = 0; i < argc; i++)
            if (!fl_strv_has(&named, argv[i]))
                fl_strv_add(&named, argv[i]);
        say("%s %s already installed", fl_strv_join(&named, ", "), named.n == 1 ? "is" : "are");
    }
    said_after();
}

/* swctl remove [--group G] PKG...: PKGs taken out of the group G
 * (default), and what no group needs then no longer installed; a package
 * something still needs stays, and is said so.  One not in G is refused,
 * naming the groups it is in, or what needs it if it is in none.  A group
 * left with no members has no line. */
static void cmd_remove(int argc, char **argv)
{
    const char *gname = group_arg(&argc, &argv);
    if (argc < 1)
        fatal("Usage: %s remove [--group G] <package>...", self);
    TIMED("lock", lock());
    TIMED("installed_world", installed_world());
    TIMED("installed_read", installed_read());
    struct fl_group *g = fl_group_get(&groups, gname);
    struct fl_strv empty = { 0 }, gone = { 0 }, kept = { 0 };
    struct fl_strv *members = g ? &g->members : &empty;
    for (int i = 0; i < argc; i++) {
        const char *name = argv[i];
        if (fl_strv_has(members, name)) {
            if (!fl_strv_has(&gone, name))
                fl_strv_add(&gone, name);
            continue;
        }
        struct fl_strv in = { 0 };
        for (size_t j = 0; j < groups.n; j++)
            if (!groups.v[j].gone && fl_strv_has(&groups.v[j].members, name))
                fl_strv_add(&in, groups.v[j].name);
        fl_strv_sort(&in);
        if (in.n)
            fatal("swctl: %s is not in the group %s but in: %s (swctl remove --group GROUP %s)", name, gname,
                  fl_strv_join(&in, " "), name);
        struct fl_map now;
        struct fl_strv pkgs = { 0 }, by = { 0 };
        install_set(&now);
        fl_map_keys(&now, &pkgs);
        for (size_t j = 0; j < pkgs.n; j++) {
            struct libmnt_fs *fs = fl_map_get(&w_fs, pkgs.v[j]);
            struct fl_strv needs = { 0 };
            if (fs)
                TRY(fl_fs_needs(fs, 1, &needs));
            for (size_t k = 0; k < needs.n; k++)
                if (!strcmp(needs.v[k], name))
                    fl_strv_add(&by, pkgs.v[j]);
        }
        /* (bash's message ends "...needed by A B " with a blank.) */
        if (by.n)
            fatal("swctl: %s is in no group; it is needed by %s ", name, fl_strv_join(&by, " "));
        fatal("swctl: %s is in no group", name);
    }
    for (size_t i = 0; i < members->n; i++)
        if (!fl_strv_has(&gone, members->v[i]))
            fl_strv_add(&kept, members->v[i]);
    if (g) {
        if (kept.n)
            g->members = kept;
        else
            g->gone = 1;
    }
    struct fl_map set;
    TIMED("install_set", install_set(&set));
    fl_strv_sort(&gone);
    install(&set, "remove", NULL);
    said_changes();
    for (size_t i = 0; i < gone.n; i++)
        if (fl_map_get(&set, gone.v[i]))
            say("%s stays: another group, or what one needs, needs it", gone.v[i]);
    said_after();
}

/* swctl undo [SNAPSHOT]: the selection, the world and /swmount put back
 * as SNAPSHOT has them (one of /.snapshots' that swctl took, by name; the
 * newest by default), as a change like any other.  It takes a snapshot
 * first, so a second undo is a redo.  The images SNAPSHOT names that
 * /var/sw lacks are copied back from it.  Only the packages go back;
 * booting the snapshot from grub's menu goes back to all of it. */
static void cmd_undo(int argc, char **argv)
{
    if (argc > 1)
        fatal("Usage: %s undo [snapshot]", self);
    if (*root)
        fatal("swctl: undo is the running system's (no FLUFFY)");
    lock();
    struct fl_strv snaps = { 0 };
    fl_snapshots_of("", &snaps);
    if (snaps.n == 0)
        fatal("swctl: no snapshot of swctl's in %s", FL_SNAPSHOTS);
    char *snap = snaps.v[snaps.n - 1];
    if (argc == 1) {
        snap = xasprintf(FL_SNAPSHOTS "/%s", fl_base_name(argv[0]));
        if (!is_dir(snap))
            fatal("swctl: no snapshot %s (ls %s)", argv[0], FL_SNAPSHOTS);
    }
    char *sel = xasprintf("%s/etc/sw/fstab", snap), *world = xasprintf("%s/var/sw/fstab", snap);
    if (!is_file(sel) || !is_file(world))
        fatal("swctl: %s has no /etc/sw/fstab or /var/sw/fstab: nothing to put back", snap);
    world_load(world);
    fl_strv_add(&exit_rm, new_fstab);
    copy_reflink(sel, new_fstab, 0);
    change("undo", world, restore_images, snap);
    if (!said_changes())
        say("nothing to undo");
    said_after();
}

/* swctl apply: the running system made live on the selection, when PID
 * 1's tree isn't /etc/sw/fstab's: after a change whose go_live failed. */
static void cmd_apply(int argc, char **argv)
{
    (void)argv;
    if (argc != 0)
        fatal("Usage: %s apply", self);
    if (*root)
        fatal("swctl: apply is the running system's (no FLUFFY)");
    lock();
    const char *how = tree_change("/etc/sw/fstab");
    if (!strcmp(how, "same")) {
        say("nothing to apply");
        return;
    }
    pkgs_of_tree(&before);
    go_live();
    if (!strcmp(how, "adds"))
        extend_generations();
    pkgs_of_fstab("/etc/sw/fstab", &after);
    said_changes();
    said_after();
}

/* swctl status: the processes that need a restart to run on the current
 * /sw, by nitro service: those whose /sw is not PID 1's, the tree they
 * started on before a later change.  Each line is "NAME: N processes
 * (needs restart)"; "?" is processes in no service (a login, say), which
 * need a new login.  nitro starts each service in a session of its own,
 * so a process's session names its service.  Then "linux OLD → NEW at the
 * next boot" if the next boot boots another kernel.  Status 0 when nothing
 * needs a restart and the running kernel is the fstab's, 1 otherwise. */
static void restarts(struct fl_map *count)
{
    struct fl_map service = { 0 };
    struct fl_strv procs = { 0 };
    struct stat one, st;
    char *out = NULL, *argvl[] = { "nitroctl", "list", NULL };
    /* Each service's first process, by its PID: nitroctl list's "STATE
     * NAME (pid PID) ...". */
    if (fl_run(argvl, NULL, &out, 0) >= 0 && out)
        for (char *line = strtok(out, "\n"); line; line = strtok(NULL, "\n")) {
            char state[64], svc[256];
            long pid;
            if (sscanf(line, "%63s %255s (pid %ld)", state, svc, &pid) == 3) {
                char key[32];
                snprintf(key, sizeof(key), "%ld", pid);
                fl_map_put(&service, key, xstrdup(svc));
            }
        }
    int have_one = stat("/proc/1/root/sw", &one) == 0;
    sorted_glob("/proc/[0-9]*", &procs);
    for (size_t i = 0; i < procs.n; i++) {
        char exe[16], *e = xasprintf("%s/exe", procs.v[i]), *sw = xasprintf("%s/root/sw", procs.v[i]);
        char *statf = xasprintf("%s/stat", procs.v[i]);
        /* (A process gone meanwhile, or a kernel thread, has no program.) */
        int skip = readlink(e, exe, sizeof(exe)) < 0 || stat(sw, &st) < 0 ||
                   (have_one && st.st_dev == one.st_dev && st.st_ino == one.st_ino);
        char *s = skip ? NULL : slurp_text(statf);
        /* The session: the sixth field of /proc/PID/stat, after the
         * program's name in parentheses (which may hold blanks). */
        char *rp = s ? strrchr(s, ')') : NULL;
        char state[8];
        long ppid, pgrp, sid;
        if (rp && sscanf(rp + 1, " %7s %ld %ld %ld", state, &ppid, &pgrp, &sid) == 4) {
            char key[32];
            snprintf(key, sizeof(key), "%ld", sid);
            const char *name = fl_map_get(&service, key);
            name = name ? name : "?";
            fl_map_put(count, name, (void *)((intptr_t)fl_map_get(count, name) + 1));
        }
        free(e), free(sw), free(statf), free(s);
    }
}
static int cmd_status(int argc, char **argv)
{
    (void)argv;
    if (argc != 0)
        fatal("Usage: %s status", self);
    if (*root)
        fatal("swctl: status is the running system's (no FLUFFY)");
    struct fl_map count = { 0 };
    struct fl_strv names = { 0 }, lines = { 0 };
    restarts(&count);
    char *next = linux_next();
    if (count.n == 0 && !next) {
        say("swctl: every process runs on the current /sw, and the running kernel is the fstab's");
        return 0;
    }
    fl_map_keys(&count, &names);
    for (size_t i = 0; i < names.n; i++) {
        intptr_t c = (intptr_t)fl_map_get(&count, names.v[i]);
        char *l = c == 1 ? xasprintf("%s: 1 process (needs restart)", names.v[i])
                         : xasprintf("%s: %ld processes (needs restart)", names.v[i], (long)c);
        fl_strv_add(&lines, l);
        free(l);
    }
    fl_strv_sort(&lines);
    for (size_t i = 0; i < lines.n; i++)
        printf("%s\n", lines.v[i]);
    if (next)
        printf("%s\n", next);
    return 1;
}

/* ---- the listings ---------------------------------------------------------------------------- */

/* swctl list installed|available and swctl why read the root's state and
 * change nothing: no lock (a change commits by one rename, so a reader
 * sees the selection before it or after it, whole), no snapshot.  They
 * print to stdout, one line a package, apart from the change messages
 * (stderr), and aligned in columns (the user, 2026-12-16; NOTES,
 * "Listing"). */

/* selection_read: the root's selection (installed_read); fatal without
 * one, a bare root's. */
static void selection_read(void)
{
    installed_read();
    if (!installed_table)
        fatal("swctl: nothing installed (%s/etc/sw/fstab): swctl upgrade first", root);
}
/* The walk by the selection's own lines: what the system mounts, its
 * NEEDS finals. */
static struct libmnt_fs *selection_line(const char *name, void *ctx)
{
    (void)ctx;
    return fl_map_get(&installed, name);
}

/* version_of: the version FS's image's name carries, malloc'd ("" for
 * none). */
static char *version_of(struct libmnt_fs *fs)
{
    char *ver = NULL;
    if (!fs || fl_image_parts(fl_str(mnt_fs_get_source(fs)), NULL, &ver, NULL) < 0)
        return xstrdup("");
    return ver;
}

/* reasons: the selection's groups that have members, the default group
 * first, the others by name; and each member's closure (the NEEDS walk
 * install_set makes, by the selection's lines), by group and member in
 * that order: what keeps a package installed is each member whose
 * closure has it. */
struct reason {
    const char *group, *member;
    struct fl_map closure;
};
static struct reason *reasons;
static size_t reasons_n;
static void reasons_read(void)
{
    struct fl_strv names = { 0 }, order = { 0 };
    for (size_t g = 0; g < groups.n; g++)
        if (!groups.v[g].gone && groups.v[g].members.n)
            fl_strv_add(&names, groups.v[g].name);
    fl_strv_sort(&names);
    if (fl_strv_has(&names, "default"))
        fl_strv_add(&order, "default");
    for (size_t i = 0; i < names.n; i++)
        if (strcmp(names.v[i], "default"))
            fl_strv_add(&order, names.v[i]);
    for (size_t i = 0; i < order.n; i++) {
        struct fl_strv members = { 0 };
        struct fl_group *g = fl_group_get(&groups, order.v[i]);
        for (size_t j = 0; j < g->members.n; j++)
            fl_strv_add(&members, g->members.v[j]);
        fl_strv_sort(&members);
        for (size_t j = 0; j < members.n; j++) {
            struct fl_strv all = { 0 };
            reasons = realloc(reasons, (reasons_n + 1) * sizeof(*reasons));
            if (!reasons)
                fatal("swctl: out of memory");
            struct reason *r = &reasons[reasons_n++];
            r->group = g->name;
            r->member = members.v[j];
            memset(&r->closure, 0, sizeof(r->closure));
            TRY(fl_needs_closure(selection_line, NULL, 1, &members.v[j], 1, &all));
            for (size_t k = 0; k < all.n; k++)
                fl_map_put(&r->closure, all.v[k], (void *)1);
        }
    }
}

/* columns: the rows (A[i], B[i], C[i]) printed, A and B padded to their
 * widest, two blanks between; no blank at a line's end. */
static void columns(const struct fl_strv *a, const struct fl_strv *b, const struct fl_strv *c)
{
    int wa = 0, wb = 0;
    for (size_t i = 0; i < a->n; i++) {
        if ((int)strlen(a->v[i]) > wa)
            wa = (int)strlen(a->v[i]);
        if ((int)strlen(b->v[i]) > wb)
            wb = (int)strlen(b->v[i]);
    }
    for (size_t i = 0; i < a->n; i++)
        if (*c->v[i])
            printf("%-*s  %-*s  %s\n", wa, a->v[i], wb, b->v[i], c->v[i]);
        else if (*b->v[i])
            printf("%-*s  %s\n", wa, a->v[i], b->v[i]);
        else
            printf("%s\n", a->v[i]);
}

/* swctl list installed: each installed package, its version, and why it
 * stays: (via REASONS), each a member of a group whose closure has it,
 * the package itself when it was added directly; the default group's
 * first and unnamed, every other group's after a ";" as "GROUP: member,
 * member".  swctl list available: each package of the installed world,
 * its version, and "installed" for one installed (with the installed
 * version where it differs). */
static void list_installed(void)
{
    struct fl_strv names = { 0 }, vers = { 0 }, why = { 0 };
    selection_read();
    reasons_read();
    fl_map_keys(&installed, &names);
    for (size_t i = 0; i < names.n; i++) {
        fl_strv_add(&vers, version_of(fl_map_get(&installed, names.v[i])));
        char *via = xstrdup("");
        for (size_t r = 0; r < reasons_n;) {
            const char *group = reasons[r].group;
            char *part = xstrdup("");
            for (; r < reasons_n && reasons[r].group == group; r++)
                if (fl_map_get(&reasons[r].closure, names.v[i])) {
                    char *p = xasprintf("%s%s%s", part, *part ? ", " : "", reasons[r].member);
                    free(part);
                    part = p;
                }
            if (*part) {
                char *v = xasprintf("%s%s%s%s%s", via, *via ? "; " : "", strcmp(group, "default") ? group : "",
                                    strcmp(group, "default") ? ": " : "", part);
                free(via);
                via = v;
            }
            free(part);
        }
        fl_strv_add(&why, *via ? xasprintf("(via %s)", via) : "");
        free(via);
    }
    columns(&names, &vers, &why);
}
static void list_available(void)
{
    struct fl_strv names = { 0 }, vers = { 0 }, mark = { 0 };
    struct fl_map seen = { 0 };
    char *f = xasprintf("%s/var/sw/fstab", root);
    if (!is_file(f))
        fatal("swctl: no world installed (%s): swctl upgrade first", f);
    world_load(f);
    installed_read();
    struct libmnt_iter *it = mnt_new_iter(MNT_ITER_FORWARD);
    struct libmnt_fs *fs;
    while (mnt_table_next_fs(world_table, it, &fs) == 0) {
        const char *name = fl_base_name(fl_str(mnt_fs_get_target(fs)));
        if (fl_plain_name(name) && world_line(name))
            fl_map_put(&seen, name, (void *)1);
    }
    mnt_free_iter(it);
    fl_map_keys(&seen, &names);
    for (size_t i = 0; i < names.n; i++) {
        char *ver = version_of(world_line(names.v[i]));
        struct libmnt_fs *had = fl_map_get(&installed, names.v[i]);
        char *was = had ? version_of(had) : NULL;
        fl_strv_add(&vers, ver);
        fl_strv_add(&mark, !had ? "" : strcmp(was, ver) ? xasprintf("installed %s", was) : "installed");
    }
    columns(&names, &vers, &mark);
}
static void cmd_list(int argc, char **argv)
{
    if (argc == 1 && !strcmp(argv[0], "installed"))
        list_installed();
    else if (argc == 1 && !strcmp(argv[0], "available"))
        list_available();
    else
        fatal("Usage: %s list installed|available", self);
}

/* swctl why PKG: the installed package PKG, its version, then one chain
 * a reason (as list installed gives them, in its order), member to PKG,
 * "a > b > PKG", each step a NEED (the first, in its line's order, whose
 * closure has PKG; PKG itself when it is one); PKG alone when it was
 * added directly.  Another group's chain after "GROUP: ". */
static void cmd_why(int argc, char **argv)
{
    if (argc != 1)
        fatal("Usage: %s why <package>", self);
    const char *pkg = argv[0];
    selection_read();
    struct libmnt_fs *line = fl_map_get(&installed, pkg);
    if (!line)
        fatal("swctl: %s is not installed", pkg);
    reasons_read();
    char *ver = version_of(line);
    printf("%s%s%s\n", pkg, *ver ? " " : "", ver);
    for (size_t r = 0; r < reasons_n; r++) {
        if (!fl_map_get(&reasons[r].closure, pkg))
            continue;
        struct fl_map on = { 0 };
        const char *at = reasons[r].member;
        char *chain = xstrdup(at);
        fl_map_put(&on, at, (void *)1);
        while (strcmp(at, pkg)) {
            struct fl_strv needs = { 0 };
            const char *next = NULL;
            TRY(fl_fs_needs(selection_line(at, NULL), 1, &needs));
            if (fl_strv_has(&needs, pkg))
                next = pkg;
            for (size_t k = 0; !next && k < needs.n; k++) {
                struct fl_strv all = { 0 };
                if (fl_map_get(&on, needs.v[k]))
                    continue;
                TRY(fl_needs_closure(selection_line, NULL, 1, &needs.v[k], 1, &all));
                if (fl_strv_has(&all, pkg))
                    next = needs.v[k];
            }
            if (!next)
                fatal("swctl: no chain from %s to %s", reasons[r].member, pkg);
            char *c = xasprintf("%s > %s", chain, next);
            free(chain);
            chain = c;
            fl_map_put(&on, next, (void *)1);
            at = next;
        }
        if (strcmp(reasons[r].group, "default"))
            printf("  %s: %s\n", reasons[r].group, chain);
        else
            printf("  %s\n", chain);
        free(chain);
    }
}

int main(int argc, char *argv[])
{
#ifdef SWCTL_TIMES
    long long t0 = now_us();
#endif
    const char *fluffy = getenv("FLUFFY");
    /* (Usage names swctl as bash's $0 did: the path it ran from.) */
    self = strchr(argv[0], '/') ? argv[0] : realpath("/proc/self/exe", NULL);
    if (!self)
        self = argv[0];
    if (fluffy) {
        char *r = xstrdup(fluffy);
        size_t n = strlen(r);
        if (n > 0 && r[n - 1] == '/')
            r[n - 1] = '\0';
        root = r;
    }
    new_fstab = xasprintf("%s/etc/sw/fstab.new", root);
    atexit(on_exit_rm);
    if (argc < 2)
        fatal("Usage: %s upgrade|add|remove|undo|apply|status|list|why ...", self);
    const char *cmd = argv[1];
    int rc = 0;
    if (!strcmp(cmd, "upgrade"))
        TIMED("cmd_upgrade", cmd_upgrade(argc - 2, argv + 2));
    else if (!strcmp(cmd, "add"))
        TIMED("cmd_add", cmd_add(argc - 2, argv + 2));
    else if (!strcmp(cmd, "remove"))
        TIMED("cmd_remove", cmd_remove(argc - 2, argv + 2));
    else if (!strcmp(cmd, "undo"))
        TIMED("cmd_undo", cmd_undo(argc - 2, argv + 2));
    else if (!strcmp(cmd, "apply"))
        TIMED("cmd_apply", cmd_apply(argc - 2, argv + 2));
    else if (!strcmp(cmd, "status"))
        rc = cmd_status(argc - 2, argv + 2);
    else if (!strcmp(cmd, "list"))
        cmd_list(argc - 2, argv + 2);
    else if (!strcmp(cmd, "why"))
        cmd_why(argc - 2, argv + 2);
    else
        fatal("unknown command: %s", cmd);
#ifdef SWCTL_TIMES
    say("T total %lld", (now_us() - t0) / 1000);
#endif
    fflush(stdout);
    /* (1 after a change committed but not live: go_live; or status's.) */
    return rc ? rc : change_rc;
}
