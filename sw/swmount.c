#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <mntent.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/types.h>
#include "libfluffy-core.h"

/* The one file swmount reads: the root's fstab, which swctl writes. */
#define FLUFFY_FSTAB "/etc/sw/fstab"
/* The tree swmount builds, one package on each /sw/NAME. */
#define SW_DIR "/sw"
/* What PID 1 becomes: nitro, given its search list of service
 * directories, every package's and then the administrator's. */
#define NITRO_PATH "/sw/nitro/bin/nitro"
#define NITRO_DIRS "/sw/*/etc/nitro:/etc/nitro"
/* Where PID 1 binds the booted kernel's modules for the life of the
 * boot (kmod's moduledir), whatever /sw/linux later holds. */
#define MODULES_SRC "/sw/linux/lib/modules"
#define MODULES_DIR "/run/kernel/modules"
/* The kernel argument that boots a snapshot (common.sh's write_grub).
 * The kernel passes an argument it doesn't know to init in its
 * environment, so swmount reads it there, before /proc is mounted. */
#define SNAPSHOT_ENV "fluffy_snapshot"

static void log_msg(const char *msg)
{
    fprintf(stderr, "swmount: %s\n", msg);
}

/* is_mount: whether PATH is the root of a mount (statx, Linux 5.8). */
static int is_mount(const char *path)
{
    struct statx stx;
    return statx(AT_FDCWD, path, 0, STATX_BASIC_STATS, &stx) == 0 &&
           (stx.stx_attributes & STATX_ATTR_MOUNT_ROOT);
}

/* A line of the fstab: its mount point and its image's absolute path.
 * A table: the fstab's lines, in its order. */
struct line {
    char *dir;
    char *image;
};
struct table {
    struct line *lines;
    int n;
};

/* read_table: the fstab PATH's lines into T; -1, said, if there is none.
 * Nothing in the lines is checked: swctl wrote them, and a line that
 * can't be mounted fails when it is. */
static int read_table(const char *path, struct table *t)
{
    FILE *fp = setmntent(path, "r");
    struct mntent *ent;
    t->lines = NULL;
    t->n = 0;
    if (!fp) {
        fprintf(stderr, "swmount: error: %s not found\n", path);
        return -1;
    }
    while ((ent = getmntent(fp)) != NULL) {
        /* A group's line (a name, not a path: libfluffy's rule, the
         * user's, swctl's) mounts nothing: skipped, when it is as swctl
         * writes one, "none NAME none".  Any other line that isn't
         * /sw/NAME is still refused, loudly (mount_tree). */
        if (fl_is_group_target(ent->mnt_dir) && strcmp(ent->mnt_fsname, "none") == 0
            && strcmp(ent->mnt_type, "none") == 0)
            continue;
        struct line *more = realloc(t->lines, (t->n + 1) * sizeof(*more));
        if (!more) {
            fprintf(stderr, "swmount: no memory for %s\n", path);
            endmntent(fp);
            return -1;
        }
        t->lines = more;
        t->lines[t->n].dir = strdup(ent->mnt_dir);
        t->lines[t->n].image = strdup(ent->mnt_fsname);
        t->n++;
    }
    endmntent(fp);
    return 0;
}

/* mount_line: the image of line L mounted read-only on its mount point
 * (made if missing), straight from its file (erofs's file-backed mounts:
 * no loop device), with libfluffy's options; -1, said, if not.  Out of kernel memory (ENOMEM), it
 * says nothing but puts what failed in OOM, for mount_tree to stop at. */
static int mount_line(const struct line *l, char *oom, size_t oom_len)
{
    if (mkdir(l->dir, 0755) < 0 && errno != EEXIST) {
        fprintf(stderr, "swmount: mkdir %s failed: %s\n", l->dir, strerror(errno));
        return -1;
    }
    if (mount(l->image, l->dir, "erofs", MS_RDONLY, FL_IMAGE_MOUNT_OPTIONS) == 0)
        return 0;
    if (errno == ENOMEM) {
        snprintf(oom, oom_len, "mount %s: %s", l->dir, strerror(ENOMEM));
        return -1;
    }
    fprintf(stderr, "swmount: mount %s on %s failed: %s\n", l->image, l->dir, strerror(errno));
    return -1;
}

/* carry_over: for each line of T, a clone (open_tree) of the running
 * tree's mount on its mount point when that mount is of the line's
 * image, else -1.  A clone shares the running tree's mount, so a new
 * tree costs only what changed.  The image a mount is of is its source
 * in this process's mountinfo, the image's path as it was mounted;
 * images are compared by file name: each image is named by its sha256,
 * so equal names are equal images wherever the file was when it was
 * mounted.  The clones, in T's order; NULL, said, on failure. */
static int *carry_over(struct table *t)
{
    struct fl_map sources = { 0 };
    int *carry = calloc(t->n ? (size_t)t->n : 1, sizeof(*carry));
    if (!carry) {
        fprintf(stderr, "swmount: no memory for %d lines\n", t->n);
        return NULL;
    }
    /* (No mountinfo, no /proc: PID 1 at boot, where nothing is mounted
     * yet to carry over.) */
    fl_mount_sources("/proc/self/mountinfo", &sources);
    for (int i = 0; i < t->n; i++) {
        struct line *l = &t->lines[i];
        carry[i] = -1;
        char *was = fl_mounted_image(&sources, l->dir);
        int same = was && fl_same_image(was, l->image);
        free(was);
        if (!same)
            continue;
        carry[i] = open_tree(AT_FDCWD, l->dir, OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC);
        if (carry[i] < 0) {
            fprintf(stderr, "swmount: %s not cloned: %s\n", l->dir, strerror(errno));
            return NULL;
        }
    }
    return carry;
}

/* replace_tree: the clones of what T keeps (carry_over), then the tree on
 * /sw detached and an empty anchor under the next one; the clones, or
 * NULL, said, on failure.
 *
 * The anchor is a read-only, private tmpfs on /sw.  On a running system
 * it is already there, under the tree; elsewhere (at boot, in a chroot,
 * in a build's sandbox) swmount makes it.  It is private so that the
 * tree mounted on it reaches no other mount namespace, even where every
 * other mount is shared, as on a running system. */
static int *replace_tree(struct table *t)
{
    int *carry = carry_over(t);
    if (!carry)
        return NULL;
    if (is_mount(SW_DIR) && umount2(SW_DIR, MNT_DETACH) < 0) {
        fprintf(stderr, "swmount: the tree on %s not detached: %s\n", SW_DIR, strerror(errno));
        return NULL;
    }
    if (!is_mount(SW_DIR) &&
        (mount("sw-anchor", SW_DIR, "tmpfs", MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC,
               "mode=0755,size=4k") < 0 ||
         mount(NULL, SW_DIR, NULL, MS_PRIVATE, NULL) < 0)) {
        fprintf(stderr, "swmount: no private anchor on %s: %s\n", SW_DIR, strerror(errno));
        return NULL;
    }
    return carry;
}

/* mount_tree: a tmpfs on /sw holding each line of T on its mount point,
 * the clone CARRY[i] where there is one and the image otherwise, then
 * made read-only.  Returns how many lines weren't mounted, each said, or
 * -1 when there is no tree.  Out of kernel memory, it stops: that said
 * once, and the lines not tried counted as not mounted.  Nothing is
 * written to the root. */
static int mount_tree(struct table *t, const int *carry)
{
    const unsigned long tree_flags = MS_NODEV | MS_NOSUID | MS_NOEXEC;
    int mounted = 0, carried = 0, failed = 0;
    char oom[512] = "";
    if (mount("tmpfs", SW_DIR, "tmpfs", tree_flags, "mode=0755") < 0) {
        fprintf(stderr, "swmount: no tmpfs on %s: %s\n", SW_DIR, strerror(errno));
        return -1;
    }
    for (int i = 0; i < t->n; i++) {
        struct line *l = &t->lines[i];
        if (carry[i] >= 0) {
            if ((mkdir(l->dir, 0755) < 0 && errno != EEXIST) ||
                move_mount(carry[i], "", AT_FDCWD, l->dir, MOVE_MOUNT_F_EMPTY_PATH) < 0) {
                fprintf(stderr, "swmount: %s not carried over: %s\n", l->dir, strerror(errno));
                failed++;
            } else {
                carried++;
            }
        } else if (mount_line(l, oom, sizeof(oom)) == 0) {
            mounted++;
        } else if (*oom) {
            /* (Out of kernel memory, every mount after would fail the
             * same way, each said, the kernel's own lines with it: once,
             * here, and none tried.) */
            fprintf(stderr, "swmount: out of kernel memory after %d of %d mounts (%s)\n", mounted + carried, t->n, oom);
            failed += t->n - i;
            break;
        } else {
            failed++;
        }
    }
    if (mount(NULL, SW_DIR, NULL, MS_REMOUNT | MS_BIND | MS_RDONLY | tree_flags, NULL) < 0) {
        fprintf(stderr, "swmount: %s not made read-only: %s\n", SW_DIR, strerror(errno));
        return -1;
    }
    fprintf(stderr, "swmount: mounted %d fluffy packages, carried %d over\n", mounted, carried);
    return failed;
}

/* overlay_root: the root, a read-only snapshot, made writable for this
 * boot alone; 0, or -1, said.  The overlay's upper layer is a tmpfs on
 * the root's /sw, which is empty at boot.  The kernel's /dev, the only
 * mount there is yet, moves into the overlay, and the overlay becomes the
 * root as switch_root makes one: moved onto /, then chroot.  What is
 * written goes at the next boot; the snapshot stays as it was.  The
 * snapshot's own /var/sw is bound over the overlay's: erofs refuses to
 * mount an image file that is on a stacked file system, the overlay
 * ("file-backed mounts cannot be applied to stacked fses": install-test
 * 7, every package), and the images, named by their sha256s, never
 * change, so they are read from the snapshot as they are.  (This boot
 * can't write a new image: the snapshot is read-only.  It is a rescue
 * boot; a change is made after booting the system again.) */
#define OVERLAY_DIR "/sw" /* where the overlay is built */
static int overlay_root(void)
{
    if (mount("tmpfs", OVERLAY_DIR, "tmpfs", MS_NODEV | MS_NOSUID, "mode=0755") < 0) {
        fprintf(stderr, "swmount: no tmpfs for the snapshot's overlay: %s\n", strerror(errno));
        return -1;
    }
    mkdir(OVERLAY_DIR "/upper", 0755);
    mkdir(OVERLAY_DIR "/work", 0755);
    mkdir(OVERLAY_DIR "/root", 0755);
    if (mount("overlay", OVERLAY_DIR "/root", "overlay", 0,
              "lowerdir=/,upperdir=" OVERLAY_DIR "/upper,workdir=" OVERLAY_DIR "/work") < 0) {
        fprintf(stderr, "swmount: no overlay of the snapshot: %s\n", strerror(errno));
        return -1;
    }
    if (mount("/var/sw", OVERLAY_DIR "/root/var/sw", NULL, MS_BIND, NULL) < 0) {
        fprintf(stderr, "swmount: the snapshot's /var/sw not bound into the overlay: %s\n", strerror(errno));
        return -1;
    }
    if (mount("/dev", OVERLAY_DIR "/root/dev", NULL, MS_MOVE, NULL) < 0) {
        fprintf(stderr, "swmount: /dev not moved into the overlay: %s\n", strerror(errno));
        return -1;
    }
    if (chdir(OVERLAY_DIR "/root") < 0 || mount(".", "/", NULL, MS_MOVE, NULL) < 0 ||
        chroot(".") < 0 || chdir("/") < 0) {
        fprintf(stderr, "swmount: the overlay not made the root: %s\n", strerror(errno));
        return -1;
    }
    log_msg("booting a snapshot: / is an overlay of it, its changes gone at the next boot");
    return 0;
}

/* bind_modules: the booted kernel's modules bound at MODULES_DIR, on a
 * tmpfs that swmount mounts on /run (nitro then leaves /run as it is).
 * The bind keeps the boot's linux image mounted after later generations
 * replace /sw, and /run is shared, so every namespace sees it.  0, or
 * -1, said; nothing to bind without a linux package. */
static int bind_modules(void)
{
    struct stat st;
    if (stat(MODULES_SRC, &st) < 0)
        return 0;
    if (mount("run", "/run", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755") < 0 ||
        mkdir("/run/kernel", 0755) < 0 || mkdir(MODULES_DIR, 0755) < 0 ||
        mount(MODULES_SRC, MODULES_DIR, NULL, MS_BIND, NULL) < 0) {
        fprintf(stderr, "swmount: %s not bound at %s: %s\n", MODULES_SRC, MODULES_DIR, strerror(errno));
        return -1;
    }
    return 0;
}

/* kmsg: MSG, as "swmount: MSG", in the kernel's log, which outlives the
 * console's scrollback. */
static void kmsg(const char *msg)
{
    char line[512];
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    int n = snprintf(line, sizeof(line), "swmount: %s\n", msg);
    if (n >= (int)sizeof(line))
        n = sizeof(line) - 1;
    if (fd >= 0) {
        if (write(fd, line, (size_t)n) < 0)
            fprintf(stderr, "swmount: (not in the kernel's log: %s)\n", strerror(errno));
        close(fd);
    }
}

/* halt: PID 1 says WHY the system can't start and how to get back an
 * earlier whole system, on the console and in the kernel's log, then
 * halts the machine.  PID 1 must never exit (the kernel would panic), so
 * if the halt fails it waits for ever. */
static _Noreturn void halt(const char *why)
{
    const char *way = "this system can't start: boot an earlier snapshot from grub's menu (\"Fluffy Linux, as before swctl ...\"); halting";
    fprintf(stderr, "swmount: %s\nswmount: %s\n", why, way);
    kmsg(why);
    kmsg(way);
    reboot(RB_HALT_SYSTEM);
    for (;;)
        pause();
}

/*
 * "swmount [COMMAND [ARG...]]" replaces the tree on /sw with the one
 * /etc/sw/fstab names, in the caller's mount namespace, and then runs
 * COMMAND (found in PATH), if any.  A line that doesn't mount is fatal:
 * COMMAND doesn't run, and swmount exits 1.
 *
 * The caller chooses the namespace.  swctl checks a change in a private
 * throwaway one, and makes a change live in a copy of PID 1's, where
 * COMMAND is nitroctl Reexec.  swbuild mounts each phase's packages in
 * the namespace of its sandbox.  swmount makes no namespace, mounts no
 * pseudo file system and changes no propagation but the anchor's.  Every
 * mount goes with the namespace.
 *
 * As PID 1 (grub's init=/swmount), swmount first puts / on an overlay
 * when it boots a snapshot, then makes every mount shared, so that a
 * copy of PID 1's namespace shares them, and mounts the tree, which is
 * private (replace_tree), and binds the booted kernel's modules
 * (bind_modules).  Then it execs nitro.  If any of it fails, it halts.
 */
int main(int argc, char *argv[])
{
    int pid1 = getpid() == 1;
    struct table t;
    int *carry = NULL;

    if (pid1 && getenv(SNAPSHOT_ENV) && overlay_root() < 0)
        halt("the snapshot's overlay was not made (above)");

    if (pid1 && mount(NULL, "/", NULL, MS_REC | MS_SHARED, NULL) < 0)
        fprintf(stderr, "swmount: / not made shared: %s\n", strerror(errno));

    int failed = -1;
    if (read_table(FLUFFY_FSTAB, &t) == 0 && (carry = replace_tree(&t)))
        failed = mount_tree(&t, carry);

    /* Fluffy's glibc and bash expand the * in this PATH themselves, for
     * COMMAND and for nitro's services, which inherit it. */
    setenv("PATH", "/sw/*/bin", 1);
    if (!pid1) {
        if (failed) {
            if (failed > 0)
                fprintf(stderr, "swmount: %d packages not mounted", failed);
            else
                fprintf(stderr, "swmount: no tree");
            if (argc > 1)
                fprintf(stderr, ": not running %s", argv[1]);
            fprintf(stderr, "\n");
            return 1;
        }
        if (argc < 2)
            return 0;
        execvp(argv[1], argv + 1);
        fprintf(stderr, "swmount: exec %s failed: %s\n", argv[1], strerror(errno));
        return 127;
    }
    if (failed) {
        char why[128];
        if (failed > 0)
            snprintf(why, sizeof(why), "%d packages not mounted (above)", failed);
        else
            snprintf(why, sizeof(why), "no tree on %s (above)", SW_DIR);
        halt(why);
    }
    if (bind_modules() < 0)
        halt("the booted kernel's modules were not bound (above)");
    log_msg("executing nitro...");
    setenv("TERM", "linux", 0);
    char *nitro_argv[] = { (char *)NITRO_PATH, (char *)NITRO_DIRS, NULL };
    execv(NITRO_PATH, nitro_argv);
    char why[256];
    snprintf(why, sizeof(why), "exec %s failed: %s", NITRO_PATH, strerror(errno));
    halt(why);
}
