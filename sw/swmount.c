#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <mntent.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/sysmacros.h>
#include <sys/ioctl.h>
#include <linux/loop.h>

/* The one table swmount reads: the packages the root mounts (swctl's,
 * or bootstrap.sh's in a build root, or swbuild's own in a build's
 * sandbox). */
#define FLUFFY_FSTAB "/etc/sw/fstab"
/* The packages' tree. */
#define SW_DIR "/sw"
/* PID 1's end is nitro (static: it keeps running whatever happens to
 * /sw), given its services' directories as a search list: every
 * package's, then /etc's (Fluffy's nitro, glibc's GLOB_PATHS: GLOB.md
 * 3.2).  A service in a later directory overrides one of the same name
 * in an earlier one, the whole directory: so an /etc/nitro/NAME holding
 * only a file "down" masks a package's NAME (nitro leaves it down).
 * nitro looks a service up there each time it starts it, and again at
 * a rescan: so after nitro moves into a new generation (swctl's), the
 * new tree's. */
#define NITRO_PATH "/sw/nitro/bin/nitro"
#define NITRO_DIRS "/sw/*/etc/nitro:/etc/nitro"
#define EMERGENCY_SHELL "/sw/bash/bin/bash"
/* The kernel argument that boots a snapshot (grub's entries for swctl's
 * snapshots: common.sh's write_grub).  A name=value with no dot, which
 * the kernel does not know, it passes to init in its environment: so
 * swmount reads it there, with no /proc mounted yet. */
#define SNAPSHOT_ENV "fluffy_snapshot"

static void log_msg(const char *msg)
{
    fprintf(stderr, "swmount: %s\n", msg);
}

/* is_mount: whether PATH is the root of a mount, as statx says
 * (STATX_ATTR_MOUNT_ROOT, Linux 5.8, as LOOP_CONFIGURE). */
static int is_mount(const char *path)
{
    struct statx stx;
    return statx(AT_FDCWD, path, 0, STATX_BASIC_STATS, &stx) == 0 &&
           (stx.stx_attributes & STATX_ATTR_MOUNT_ROOT);
}

/* configure_loop: the loop device loop_fd backed by file_fd, read-only,
 * cleared on its last close, in one LOOP_CONFIGURE (Linux 5.8; every
 * kernel that runs swmount has it).  -1, errno set, if not. */
static int configure_loop(int loop_fd, int file_fd, const char *image_path)
{
    struct loop_config config;
    memset(&config, 0, sizeof(config));
    config.fd = file_fd;
    config.info.lo_flags = LO_FLAGS_AUTOCLEAR | LO_FLAGS_READ_ONLY;
    snprintf((char *)config.info.lo_file_name, LO_NAME_SIZE, "%s", image_path);
    return ioctl(loop_fd, LOOP_CONFIGURE, &config);
}

/* attach_loop: a free loop device, its path in loop_dev, configured for
 * file_fd; its fd, or -1.  Another process (not PID 1, swmount shares the
 * loop devices with the host) can take the device LOOP_CTL_GET_FREE named
 * before it is configured (EBUSY): then another, up to LOOP_TRIES times,
 * after 1 to 4 ms (by its pid and the try, so that racers part). */
#define LOOP_TRIES 100
static int attach_loop(int file_fd, const char *image_path, char *loop_dev, size_t len)
{
    unsigned int seed = (unsigned int)getpid();
    for (int try = 1; try <= LOOP_TRIES; try++) {
        if (try > 1)
            usleep(1000 + (unsigned int)rand_r(&seed) % 3000);
        int ctrl_fd = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
        if (ctrl_fd < 0) {
            fprintf(stderr, "swmount: open /dev/loop-control failed: %s\n", strerror(errno));
            return -1;
        }

        int devnr = ioctl(ctrl_fd, LOOP_CTL_GET_FREE);
        close(ctrl_fd);
        if (devnr < 0) {
            fprintf(stderr, "swmount: LOOP_CTL_GET_FREE failed: %s\n", strerror(errno));
            return -1;
        }
        snprintf(loop_dev, len, "/dev/loop%d", devnr);

        int loop_fd = open(loop_dev, O_RDWR | O_CLOEXEC);
        if (loop_fd < 0)
            loop_fd = open(loop_dev, O_RDONLY | O_CLOEXEC);
        if (loop_fd < 0) {
            fprintf(stderr, "swmount: open %s failed: %s\n", loop_dev, strerror(errno));
            return -1;
        }

        if (configure_loop(loop_fd, file_fd, image_path) == 0)
            return loop_fd;
        int err = errno;
        close(loop_fd);
        if (err != EBUSY) {
            fprintf(stderr, "swmount: setting up %s for %s failed: %s\n", loop_dev, image_path, strerror(err));
            return -1;
        }
        fprintf(stderr, "swmount: %s was taken before %s got it (try %d of %d)\n",
                loop_dev, image_path, try, LOOP_TRIES);
    }
    fprintf(stderr, "swmount: no loop device for %s in %d tries\n", image_path, LOOP_TRIES);
    return -1;
}

/* loop_mount_squashfs: the image FILE_FD (opened from IMAGE_PATH, which
 * names it) mounted on TARGET_DIR, read-only, through a loop device of
 * its own; FILE_FD closed.  -1, said, if not. */
static int loop_mount_squashfs(int file_fd, const char *image_path, const char *target_dir)
{
    char loop_dev[64];
    int loop_fd = attach_loop(file_fd, image_path, loop_dev, sizeof(loop_dev));
    if (loop_fd < 0) {
        close(file_fd);
        return -1;
    }

    close(file_fd);

    /* Keep loop_fd open across mount() so LO_FLAGS_AUTOCLEAR does not detach
     * the loop device before the filesystem opens it. */
    if (mount(loop_dev, target_dir, "squashfs", MS_RDONLY, NULL) < 0) {
        fprintf(stderr, "swmount: mount %s on %s failed: %s\n", loop_dev, target_dir, strerror(errno));
        close(loop_fd);
        return -1;
    }

    close(loop_fd);
    return 0;
}

/* A line of an fstab, as getmntent read it: its mount point (/sw/NAME,
 * checked when it is mounted: mount_line), its image, its type, and its
 * image opened (fd, or -1 and errno: open_images).  A table: an fstab's
 * lines, in its order. */
struct line {
    char *dir;
    char *image;
    char *type;
    int fd;
    int errno_open;
};
struct table {
    struct line *lines;
    int n;
};

/* read_table: the fstab PATH's lines into T; -1, said, if there is none
 * (or no memory for it), or if two of its lines mount on one mount point:
 * one would hide the other, the image the fstab names not the one seen,
 * so the table is wrong, whoever wrote it, and none of it is mounted. */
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
        struct line *more = realloc(t->lines, (t->n + 1) * sizeof(*more));
        if (!more) {
            fprintf(stderr, "swmount: no memory for %s\n", path);
            endmntent(fp);
            return -1;
        }
        t->lines = more;
        struct line *l = &t->lines[t->n++];
        l->dir = strdup(ent->mnt_dir);
        l->image = strdup(ent->mnt_fsname);
        l->type = strdup(ent->mnt_type);
        l->fd = -1;
        l->errno_open = ENOENT;
        for (int i = 0; i < t->n - 1; i++)
            if (!strcmp(t->lines[i].dir, l->dir)) {
                fprintf(stderr, "swmount: %s: two lines mount on %s (%s and %s): none mounted\n",
                        path, l->dir, t->lines[i].image, l->image);
                endmntent(fp);
                return -1;
            }
    }
    endmntent(fp);
    return 0;
}

/* open_images: each of T's images opened, before anything covers /sw:
 * a root that swbuild deploy made (a boot test's, a build root) keeps
 * its images in its own /sw, which the anchor and the tree hide. */
static void open_images(struct table *t)
{
    for (int i = 0; i < t->n; i++) {
        t->lines[i].fd = open(t->lines[i].image, O_RDONLY | O_CLOEXEC);
        t->lines[i].errno_open = errno;
    }
}

/* pkg_name: the package a line mounts, its mount point's last part. */
static const char *pkg_name(const struct line *l)
{
    const char *slash = strrchr(l->dir, '/');
    return slash ? slash + 1 : l->dir;
}

/* mount_line: the line L's package, its image opened (open_images),
 * mounted on TREE/NAME; -1, said, if it isn't. */
static int mount_line(const char *tree, const struct line *l)
{
    /* NAME: one component, not . or .. */
    const char *name = l->dir + strlen(SW_DIR "/");
    char target[4096];
    if (strncmp(l->dir, SW_DIR "/", strlen(SW_DIR "/")) != 0 || !*name ||
        strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) {
        fprintf(stderr, "swmount: not mounted: %s on %s, which is no %s/NAME\n",
                l->image, l->dir, SW_DIR);
        return -1;
    }
    /* A package's line, as libmount wrote it: a squashfs.  (getmntent
     * skips no line: one it can't use fails here, by name.) */
    if (strcmp(l->type, "squashfs") != 0) {
        fprintf(stderr, "swmount: not mounted: %s on %s, of type '%s', not squashfs\n",
                l->image, l->dir, l->type);
        return -1;
    }
    if (l->fd < 0) {
        fprintf(stderr, "swmount: open %s failed: %s\n", l->image, strerror(l->errno_open));
        fprintf(stderr, "swmount: not mounted: %s on %s\n", l->image, l->dir);
        return -1;
    }
    snprintf(target, sizeof(target), "%s/%s", tree, name);
    if ((mkdir(target, 0755) == 0 || errno == EEXIST) &&
        loop_mount_squashfs(l->fd, l->image, target) == 0)
        return 0;
    fprintf(stderr, "swmount: not mounted: %s on %s\n", l->image, l->dir);
    return -1;
}

/* image_of: into BUF, the image the package mounted on DIR is from (its
 * loop device's backing file, as sysfs names it, less the " (deleted)"
 * it gets once an upgrade has deleted the file); "" if none is. */
static void image_of(const char *dir, char *buf, size_t len)
{
    char path[128];
    struct stat st;
    ssize_t n = -1;
    int fd = -1;
    if (stat(dir, &st) == 0) {
        snprintf(path, sizeof(path), "/sys/dev/block/%u:%u/loop/backing_file",
                 major(st.st_dev), minor(st.st_dev));
        fd = open(path, O_RDONLY | O_CLOEXEC);
    }
    if (fd >= 0) {
        n = read(fd, buf, len - 1);
        close(fd);
    }
    if (n < 0)
        n = 0;
    while (n > 0 && buf[n - 1] == '\n')
        n--;
    buf[n] = '\0';
    if (n > 10 && !strcmp(buf + n - 10, " (deleted)"))
        buf[n - 10] = '\0';
}

/* carry_over: for each of T's lines, the running tree's mount of it,
 * cloned (open_tree), where /sw/NAME is a package's mount (a device of
 * its own) from the image the line names: a clone shares the running
 * tree's loop device, so a new tree costs only what it changes.
 * -1 where there is none (a package mounted from its image by
 * mount_tree).  The clones, T's lines' in order; NULL, said, if not. */
static int *carry_over(struct table *t)
{
    struct stat sw, st;
    char dir[4096], was[4096];
    int *carry = calloc(t->n ? (size_t)t->n : 1, sizeof(*carry));
    if (!carry || stat(SW_DIR, &sw) < 0) {
        fprintf(stderr, "swmount: no %s: %s\n", SW_DIR, strerror(errno));
        return NULL;
    }
    for (int i = 0; i < t->n; i++) {
        struct line *l = &t->lines[i];
        carry[i] = -1;
        /* What the running tree has on /sw/NAME: a package's mount (a
         * device of its own), and its image; or nothing. */
        snprintf(dir, sizeof(dir), "%s/%s", SW_DIR, pkg_name(l));
        if (stat(dir, &st) < 0 || st.st_dev == sw.st_dev)
            continue;
        image_of(dir, was, sizeof(was));
        if (strcmp(was, l->image) != 0)
            continue;
        carry[i] = open_tree(AT_FDCWD, dir, OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC);
        if (carry[i] < 0) {
            fprintf(stderr, "swmount: %s not cloned: %s\n", dir, strerror(errno));
            return NULL;
        }
    }
    return carry;
}

/* replace_tree: the tree on /sw to be replaced by the fstab T's, by the
 * rule every generation follows: what is unchanged carried over
 * (carry_over), what is new mounted from its image (mount_tree).
 *
 * The clones taken, a mount on /sw (a running system's tree, a sandbox's
 * bind of swbuild's store) is detached, so that it is not left pinned
 * beneath the new tree.  The images were opened before (open_images),
 * while a sandbox's bind still shows them; one the detached tree hid (a
 * root that keeps its images in its own /sw, a tree mounted on it) is
 * opened again from what the detach uncovered.
 *
 * The new tree goes on the anchor: an empty tmpfs on /sw, read-only and
 * private.  A running system's is there already, beneath its tree (the
 * boot's: as PID 1, /sw is the root's directory); where /sw is no mount
 * once the old tree is off it (at boot, a chroot's /sw, a sandbox's), one
 * is made.  Private, so that the tree mounted on it reaches no other
 * namespace even where the rest is shared (as PID 1, swmount makes every
 * mount shared first: main; a copy of PID 1's namespace, a generation's,
 * copies them so): a tree mounted on the root's /sw directory itself
 * would be on a shared mount, and reach every namespace.  It also hides the root's own /sw, where a build root keeps
 * its images (opened before).  The clones; NULL, said, if not. */
static int *replace_tree(struct table *t)
{
    int *carry = carry_over(t);
    if (!carry)
        return NULL;
    if (is_mount(SW_DIR)) {
        if (umount2(SW_DIR, MNT_DETACH) < 0) {
            fprintf(stderr, "swmount: the tree on %s not detached: %s\n", SW_DIR, strerror(errno));
            return NULL;
        }
        for (int i = 0; i < t->n; i++) {
            struct line *l = &t->lines[i];
            if (l->fd < 0 && carry[i] < 0) {
                l->fd = open(l->image, O_RDONLY | O_CLOEXEC);
                l->errno_open = errno;
            }
        }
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

/* mount_tree: /sw, a tmpfs of its own on the anchor (replace_tree),
 * holding the packages of the fstab T, each line's on /sw/NAME, each
 * named when it isn't mounted, then made read-only.  CARRY[i], for T's
 * line i, a clone of the running tree's mount of it (carry_over), is put
 * on /sw/NAME as it is, its loop device shared with the running tree;
 * where it is -1, the package is mounted from its image.  How many
 * weren't mounted (-1: no /sw made).  Nothing is written to the root, as
 * PID 1 and in a chroot alike; the root's /sw lies beneath, as it is. */
static int mount_tree(struct table *t, const int *carry)
{
    const unsigned long tree_flags = MS_NODEV | MS_NOSUID | MS_NOEXEC;
    int mounted = 0, carried = 0, failed = 0;
    if (mount("tmpfs", SW_DIR, "tmpfs", tree_flags, "mode=0755") < 0) {
        fprintf(stderr, "swmount: no tmpfs on %s: %s\n", SW_DIR, strerror(errno));
        return -1;
    }
    for (int i = 0; i < t->n; i++) {
        struct line *l = &t->lines[i];
        char target[4096];
        if (carry[i] >= 0) {
            snprintf(target, sizeof(target), "%s/%s", SW_DIR, pkg_name(l));
            if ((mkdir(target, 0755) < 0 && errno != EEXIST) ||
                move_mount(carry[i], "", AT_FDCWD, target, MOVE_MOUNT_F_EMPTY_PATH) < 0) {
                fprintf(stderr, "swmount: %s not carried over: %s\n", l->dir, strerror(errno));
                failed++;
            } else {
                carried++;
            }
        } else if (mount_line(SW_DIR, l) == 0) {
            mounted++;
        } else {
            failed++;
        }
    }
    if (mount(NULL, SW_DIR, NULL, MS_REMOUNT | MS_BIND | MS_RDONLY | tree_flags, NULL) < 0) {
        fprintf(stderr, "swmount: %s not made read-only: %s\n", SW_DIR, strerror(errno));
        return -1;
    }
    fprintf(stderr, "swmount: mounted %d fluffy squashfs packages, carried %d over\n", mounted, carried);
    return failed;
}

/* overlay_root: the root, a read-only snapshot, made writable for this
 * boot alone: an overlay of it, its changes in a tmpfs (made on the
 * root's /sw, which is empty until the packages' tree goes on the new
 * root's), the kernel's /dev moved into it (the one mount there is yet:
 * CONFIG_DEVTMPFS_MOUNT; core-services' SYS/setup mounts the rest), and
 * it made the root (as switch_root does: moved onto /, then chroot).  It
 * is read-write already, so SYS/setup leaves it be (/etc/fstab's options
 * for / name the btrfs subvolume, not an overlay).  Everything written is
 * gone at the next boot; the snapshot is as it was.  0, or -1 (the boot
 * goes on on the read-only root). */
#define OVERLAY_DIR "/sw"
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
        umount(OVERLAY_DIR);
        return -1;
    }
    if (mount("/dev", OVERLAY_DIR "/root/dev", NULL, MS_MOVE, NULL) < 0)
        fprintf(stderr, "swmount: /dev not moved into the overlay: %s\n", strerror(errno));
    if (chdir(OVERLAY_DIR "/root") < 0 || mount(".", "/", NULL, MS_MOVE, NULL) < 0 ||
        chroot(".") < 0 || chdir("/") < 0) {
        fprintf(stderr, "swmount: the overlay not made the root: %s\n", strerror(errno));
        return -1;
    }
    log_msg("booting a snapshot: / is an overlay of it, its changes gone at the next boot");
    return 0;
}

/* kmsg: MSG, as "swmount: MSG", in the kernel's log (dmesg), which outlives
 * the console's scrollback and is where swctl's tests look; cut to the
 * line's buffer (snprintf gives the length it would have written). */
static void kmsg(const char *msg)
{
    char line[512];
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    int n = snprintf(line, sizeof(line), "swmount: %s\n", msg);
    if (n >= (int)sizeof(line))
        n = sizeof(line) - 1;
    if (fd < 0 || write(fd, line, (size_t)n) < 0)
        fprintf(stderr, "swmount: %s", line + strlen("swmount: "));
    if (fd >= 0)
        close(fd);
}

/* run_nitro: PID 1's end, nitro, given NITRO_DIRS; if it
 * can't run, the emergency shell; if that can't either, a hang: PID 1
 * must never end.  Its failures logged by kmsg, which reaches the
 * console too. */
static _Noreturn void run_nitro(void)
{
    char msg[512];
    char *argv[] = { (char *)NITRO_PATH, (char *)NITRO_DIRS, NULL };
    execv(NITRO_PATH, argv);
    snprintf(msg, sizeof(msg), "exec %s failed: %s; the emergency shell, %s", NITRO_PATH, strerror(errno),
             EMERGENCY_SHELL);
    kmsg(msg);
    execl(EMERGENCY_SHELL, EMERGENCY_SHELL, (char *)NULL);
    snprintf(msg, sizeof(msg), "exec %s failed: %s", EMERGENCY_SHELL, strerror(errno));
    kmsg(msg);
    for (;;)
        pause();
}

/*
 * "swmount [COMMAND [ARG...]]": whatever tree is on /sw replaced by
 * /etc/sw/fstab's (replace_tree, mount_tree), then COMMAND, if any,
 * found in PATH; without one, swmount ends there, 0 if every package is
 * mounted.  The tree is mounted in the caller's mount namespace, as it
 * is: swmount makes none, changes no mount's propagation and mounts no
 * pseudo file system, since only the caller knows what it needs (in a
 * chroot, the caller binds the host's /dev, where the loop devices are).  swctl's check and bootstrap.sh run it
 * under "unshare -m" (a private copy of theirs, gone with it); a
 * generation, swctl's, in a copy of PID 1's, which nitro then moves into;
 * swbuild's sandbox in the one it has made, which keeps the tree swmount
 * leaves there.  Not the console: COMMAND keeps the caller's stdin,
 * stdout and stderr.  A package that isn't mounted is fatal (named, and
 * COMMAND not run, the rest left mounted for the caller's namespace to
 * take away): so swmount checks an fstab before the next boot uses it
 * (swctl's check: in a private copy, the running tree detached first, so
 * that nothing is carried over, as at boot).  Every mount goes when the namespace does, its
 * last process gone, and with them the packages' loop devices
 * (LO_FLAGS_AUTOCLEAR).
 *
 * As PID 1 (init=/swmount, under the kernel, which has mounted /dev):
 * with fluffy_snapshot in its environment, on an overlay of the
 * read-only root first (overlay_root); the boot's tree, the same way;
 * then nitro, even if a package isn't mounted (the boot goes on without
 * it), every mount shared but /sw's.  nitro takes the console and
 * mounts /run; its first service, core-services' SYS/setup, the rest
 * (/proc, /sys, /dev/pts, /dev/shm) and the booted kernel's modules at
 * /run/kernel/modules.  (The kernel's arguments for init are not passed
 * on.)
 */
int main(int argc, char *argv[])
{
    int pid1 = getpid() == 1;
    struct table t;
    int *carry = NULL;

    if (pid1 && getenv(SNAPSHOT_ENV))
        overlay_root();

    /* As PID 1, every mount there is shared (the kernel makes them
     * private), so that a copy of PID 1's namespace (a generation's, or a
     * login's) gets the system's mounts and its own reach it; then the
     * anchor, private, and the tree on it go on /sw (replace_tree), so
     * /sw is private by construction, while the mounts made later under
     * a shared parent (nitro's /run, SYS/setup's) come out shared.  Off
     * PID 1 nothing changes: the caller's namespace stays the caller's. */
    if (pid1 && mount(NULL, "/", NULL, MS_REC | MS_SHARED, NULL) < 0)
        fprintf(stderr, "swmount: / not made shared: %s\n", strerror(errno));

    /* The fstab's images opened first (open_images): the anchor covers
     * the root's /sw, where a build root keeps them. */
    int failed = -1;
    if (read_table(FLUFFY_FSTAB, &t) == 0) {
        open_images(&t);
        failed = 0;
    }
    if (failed == 0 && !(carry = replace_tree(&t)))
        failed = -1;
    if (failed == 0)
        failed = mount_tree(&t, carry);

    /* What this PATH reaches (COMMAND, by execvp; nitro's services, which
     * inherit it; the emergency shell) walks its * itself: Fluffy's
     * glibc's execvp and bash.  (A swmount built with another libc, a
     * cross build's, finds nothing by it: swbuild runs it with no
     * COMMAND.  nitro runs its services' scripts by path.) */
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
    log_msg("executing nitro...");
    setenv("TERM", "linux", 0);
    run_nitro();
}
