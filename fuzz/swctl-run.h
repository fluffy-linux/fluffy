/*
 * swctl-run.h: swctl.c included whole, its main renamed swctl_main, and
 * run(ARGC, ARGV), one swctl run to its end, as many in one process as
 * the fuzzer gives: each starts from swctl's state as a new process has
 * it (its globals, its open files).  For the harnesses that run swctl on
 * a root of their own (args, upgrade); include it after harness.h.
 *
 * Stubbed or stopped, so that nothing mounts, snapshots or runs:
 *   - fl_system_fstab, which install calls just before change(): the
 *     new selection is written (ROOT/etc/sw/fstab.new) and loaded again,
 *     as swctl's next run would read it (a selection that doesn't read
 *     again aborts, saying so), then the run ends there; change (the
 *     snapshot, the images, swmount, the commit, going live) never runs;
 *   - fl_run: no program runs (swctl's one, nitroctl list after a
 *     change gone live, is past where a run stops anyway);
 *   - exit (fatal's), and atexit: the run ends, on_exit's files removed,
 *     and the next starts.  undo and apply refuse a FLUFFY root before
 *     they do anything.
 */
#include <dirent.h>
#include <dlfcn.h>
#include <setjmp.h>
#include <stdlib.h>

static jmp_buf run_end;
static _Noreturn void harness_exit(int rc)
{
    (void)rc;
    longjmp(run_end, 1);
}
#define exit(rc) harness_exit(rc)
#define atexit(f) ((void)(f))
#define main swctl_main
#include "../swctl.c"
#undef main
#undef atexit
#undef exit

int fl_run(char *const argv[], const char *input, char **out, int both)
{
    (void)input, (void)out, (void)both;
    return fl_fail("%s: no programs run here", argv[0]);
}

int fl_system_fstab(const char *file, struct fl_groups *g, char *const *names, struct libmnt_fs *const *lines,
                    size_t n)
{
    int (*real)(const char *, struct fl_groups *, char *const *, struct libmnt_fs *const *, size_t) =
        (int (*)(const char *, struct fl_groups *, char *const *, struct libmnt_fs *const *, size_t))dlsym(
            RTLD_NEXT, "fl_system_fstab");
    if (real(file, g, names, lines, n) == 0) {
        struct libmnt_table *t = fl_table_load(file);
        struct fl_groups sg = { 0 };
        struct fl_map sn = { 0 };
        if (!t || fl_groups_of(t, &sg) < 0 || fl_table_names(t, &sn) < 0) {
            fprintf(stderr, "swctl-run: the selection written does not read again: %s\n", fl_error());
            abort();
        }
        mnt_unref_table(t);
    }
    longjmp(run_end, 1);
}

/* A run's start: swctl's globals as a new process has them. */
static void reset(void)
{
    root = "", self = NULL, new_fstab = NULL, change_how = "", change_snap = NULL;
    change_rc = change_open = change_live = change_removed = child_proc = 0;
    memset(&exit_rm, 0, sizeof(exit_rm));
    memset(&before, 0, sizeof(before)), memset(&after, 0, sizeof(after));
    memset(&kept_installed, 0, sizeof(kept_installed));
    reasons = NULL, reasons_n = 0;
    memset(&tree_added, 0, sizeof(tree_added));
    world_table = NULL, world_header = NULL, installed_table = NULL;
    memset(&w_fs, 0, sizeof(w_fs)), memset(&w_src, 0, sizeof(w_src));
    memset(&groups, 0, sizeof(groups)), memset(&installed, 0, sizeof(installed));
}

/* open_fds: into OPEN, the descriptors open now (the listing's own
 * aside); with CLOSE, each not in OPEN already closed instead. */
static void open_fds(char *open, int close_new)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *e;
    while ((e = readdir(d))) {
        int fd = atoi(e->d_name);
        if (*e->d_name == '.' || fd == dirfd(d) || fd >= 1024)
            continue;
        if (!close_new)
            open[fd] = 1;
        else if (!open[fd])
            close(fd);
    }
    closedir(d);
}

/* run: one swctl ARGV, to its end (main's return, an exit or the
 * change), then what it left open closed (lock's flock above all), as an
 * exit closes them; the files open before the first run stay. */
static void run(int argc, char **argv)
{
    static char before[1024];
    static int first = 1;
    if (first)
        open_fds(before, 0);
    first = 0;
    reset();
    if (setjmp(run_end) == 0)
        swctl_main(argc, argv);
    else
        on_exit_rm();
    open_fds(before, 1);
}
