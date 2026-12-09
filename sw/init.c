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
#include <sys/ioctl.h>
#include <sched.h>
#include <linux/loop.h>

#define FLUFFY_FSTAB "/etc/sw/fstab"
/* The packages' tree, and where init makes it before moving it there. */
#define SW_DIR "/sw"
#define SW_STAGING "/run/sw.boot"
/* PID 1's end is nitro (static: it keeps running whatever happens to
 * /sw), given its services' directories as a search list: every
 * package's, then /etc's (Fluffy's nitro, glibc's GLOB_PATHS: GLOB.md
 * 3.2).  A service in a later directory overrides one of the same name
 * in an earlier one, the whole directory: so an /etc/nitro/NAME holding
 * only a file "down" masks a package's NAME (nitro leaves it down).
 * nitro looks a service up there each time it starts it, and again at
 * a rescan: so after a switch of /sw, the new tree's. */
#define NITRO_PATH "/sw/nitro/bin/nitro"
#define NITRO_DIRS "/sw/*/etc/nitro:/etc/nitro"
/* What nitro execs instead of shutting down (its SYS/reincarnate, a link
 * to this one): swctl's link to /init when nitro is to re-execute. */
#define NITRO_REINCARNATE "/run/nitro/reincarnate"
/* Where swctl leaves the next tree for PID 1 to switch to as nitro
 * re-executes (sw_reexec): in a tmpfs of swctl's own, private. */
#define SW_NEXT "/run/swctl/stage/sw"
#ifndef MOVE_MOUNT_BENEATH
#define MOVE_MOUNT_BENEATH 0x00000200
#endif
#define EMERGENCY_SHELL "/sw/bash/bin/bash"

static void log_msg(const char *msg)
{
    fprintf(stderr, "init: %s\n", msg);
}

static void setup_console(void)
{
    int fd = open("/dev/console", O_RDWR);
    if (fd >= 0) {
        if (dup2(fd, 0) < 0 || dup2(fd, 1) < 0 || dup2(fd, 2) < 0) {
            /* ignore */
        }
        if (fd > 2)
            close(fd);
    }
}

static void mount_pseudo(const char *source, const char *target, const char *fstype,
                         unsigned long flags, const char *data)
{
    /* One level below a directory there is: /dev, /proc, /sys and /run are
     * the root's (bootstrap.sh), /dev/pts and /dev/shm in the devtmpfs. */
    mkdir(target, 0755);
    if (mount(source, target, fstype, flags, data) < 0 && errno != EBUSY)
        fprintf(stderr, "init: failed to mount %s on %s (%s): %s\n",
               source, target, fstype, strerror(errno));
}

/* configure_loop: the loop device loop_fd backed by file_fd, read-only,
 * cleared on its last close, in one LOOP_CONFIGURE (Linux 5.8; every
 * kernel that runs /init has it).  -1, errno set, if not. */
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
 * file_fd; its fd, or -1.  Another process (not PID 1, init shares the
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
            fprintf(stderr, "init: open /dev/loop-control failed: %s\n", strerror(errno));
            return -1;
        }

        int devnr = ioctl(ctrl_fd, LOOP_CTL_GET_FREE);
        close(ctrl_fd);
        if (devnr < 0) {
            fprintf(stderr, "init: LOOP_CTL_GET_FREE failed: %s\n", strerror(errno));
            return -1;
        }
        snprintf(loop_dev, len, "/dev/loop%d", devnr);

        int loop_fd = open(loop_dev, O_RDWR | O_CLOEXEC);
        if (loop_fd < 0)
            loop_fd = open(loop_dev, O_RDONLY | O_CLOEXEC);
        if (loop_fd < 0) {
            fprintf(stderr, "init: open %s failed: %s\n", loop_dev, strerror(errno));
            return -1;
        }

        if (configure_loop(loop_fd, file_fd, image_path) == 0)
            return loop_fd;
        int err = errno;
        close(loop_fd);
        if (err != EBUSY) {
            fprintf(stderr, "init: setting up %s for %s failed: %s\n", loop_dev, image_path, strerror(err));
            return -1;
        }
        fprintf(stderr, "init: %s was taken before %s got it (try %d of %d)\n",
                loop_dev, image_path, try, LOOP_TRIES);
    }
    fprintf(stderr, "init: no loop device for %s in %d tries\n", image_path, LOOP_TRIES);
    return -1;
}

static int loop_mount_squashfs(const char *image_path, const char *target_dir)
{
    int file_fd = open(image_path, O_RDONLY | O_CLOEXEC);
    if (file_fd < 0) {
        fprintf(stderr, "init: open %s failed: %s\n", image_path, strerror(errno));
        return -1;
    }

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
        fprintf(stderr, "init: mount %s on %s failed: %s\n", loop_dev, target_dir, strerror(errno));
        close(loop_fd);
        return -1;
    }

    close(loop_fd);
    return 0;
}

/* mount_fluffy_packages: /sw, a tmpfs of its own holding the packages of
 * the fstab, each line's on /sw/NAME, each named when it isn't mounted;
 * how many weren't (-1: no fstab, or no /sw made).  The tree is made
 * aside (SW_STAGING), its mount points its own, made read-only, then
 * moved onto the root's /sw whole: the boot's generation, which swctl
 * can replace whole on a running system (NOTES, "Applying installs to a
 * running system").  Nothing is written to the root, as PID 1 and in a
 * chroot alike; the root's /sw lies beneath, as it is. */
static int mount_fluffy_packages(const char *fluffy_fstab_path)
{
    FILE *fp = setmntent(fluffy_fstab_path, "r");
    if (!fp) {
        fprintf(stderr, "init: error: %s not found\n", fluffy_fstab_path);
        return -1;
    }

    const unsigned long tree_flags = MS_NODEV | MS_NOSUID | MS_NOEXEC;
    if (mkdir(SW_STAGING, 0755) < 0 ||
        mount("tmpfs", SW_STAGING, "tmpfs", tree_flags, "mode=0755") < 0) {
        fprintf(stderr, "init: no tmpfs on %s: %s\n", SW_STAGING, strerror(errno));
        endmntent(fp);
        return -1;
    }

    struct mntent *ent;
    int count = 0, failed = 0;
    while ((ent = getmntent(fp)) != NULL) {
        /* NAME: one component, not . or .. */
        const char *name = ent->mnt_dir + strlen(SW_DIR "/");
        char target[4096];
        if (strncmp(ent->mnt_dir, SW_DIR "/", strlen(SW_DIR "/")) != 0 || !*name ||
            strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")) {
            fprintf(stderr, "init: not mounted: %s on %s, which is no %s/NAME\n",
                    ent->mnt_fsname, ent->mnt_dir, SW_DIR);
            failed++;
            continue;
        }
        /* A package's line, as libmount wrote it: a squashfs.  (getmntent
         * skips no line: one it can't use fails here, by name.) */
        if (strcmp(ent->mnt_type, "squashfs") != 0) {
            fprintf(stderr, "init: not mounted: %s on %s, of type '%s', not squashfs\n",
                    ent->mnt_fsname, ent->mnt_dir, ent->mnt_type);
            failed++;
            continue;
        }
        snprintf(target, sizeof(target), "%s/%s", SW_STAGING, name);
        if ((mkdir(target, 0755) == 0 || errno == EEXIST) &&
            loop_mount_squashfs(ent->mnt_fsname, target) == 0) {
            count++;
        } else {
            fprintf(stderr, "init: not mounted: %s on %s\n", ent->mnt_fsname, ent->mnt_dir);
            failed++;
        }
    }
    endmntent(fp);

    if (mount(NULL, SW_STAGING, NULL, MS_REMOUNT | MS_BIND | MS_RDONLY | tree_flags, NULL) < 0 ||
        mount(SW_STAGING, SW_DIR, NULL, MS_MOVE, NULL) < 0) {
        fprintf(stderr, "init: %s not made from %s: %s\n", SW_DIR, SW_STAGING, strerror(errno));
        return -1;
    }
    rmdir(SW_STAGING);
    fprintf(stderr, "init: mounted %d fluffy squashfs packages\n", count);
    return failed;
}

/* snapshot_requested: whether the kernel's command line has
 * fluffy.snapshot, which grub's entries for swctl's snapshots give
 * (common.sh's write_grub): the root is a read-only btrfs snapshot. */
static int snapshot_requested(void)
{
    char buf[4096];
    int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return 0;
    buf[n] = '\0';
    for (char *t = strtok(buf, " \n"); t; t = strtok(NULL, " \n"))
        if (!strcmp(t, "fluffy.snapshot"))
            return 1;
    return 0;
}

/* overlay_root: the root, a read-only snapshot, made writable for this
 * boot alone: an overlay of it, its changes in a tmpfs (made on the
 * root's /sw, which is empty until the packages' tree goes on the new
 * root's), the pseudo file systems moved into it, and it made the root
 * (as switch_root does: moved onto /, then chroot).  It is read-write
 * already, so SYS/setup leaves it be (/etc/fstab's options for / name the
 * btrfs subvolume, not an overlay).  Everything written is gone at the
 * next boot; the
 * snapshot is as it was.  0, or -1 (the boot goes on on the read-only
 * root). */
#define OVERLAY_DIR "/sw"
static int overlay_root(void)
{
    static const char *const moved[] = { "/dev", "/proc", "/sys", "/run" };
    char target[64];
    if (mount("tmpfs", OVERLAY_DIR, "tmpfs", MS_NODEV | MS_NOSUID, "mode=0755") < 0) {
        fprintf(stderr, "init: no tmpfs for the snapshot's overlay: %s\n", strerror(errno));
        return -1;
    }
    mkdir(OVERLAY_DIR "/upper", 0755);
    mkdir(OVERLAY_DIR "/work", 0755);
    mkdir(OVERLAY_DIR "/root", 0755);
    if (mount("overlay", OVERLAY_DIR "/root", "overlay", 0,
              "lowerdir=/,upperdir=" OVERLAY_DIR "/upper,workdir=" OVERLAY_DIR "/work") < 0) {
        fprintf(stderr, "init: no overlay of the snapshot: %s\n", strerror(errno));
        umount(OVERLAY_DIR);
        return -1;
    }
    for (size_t i = 0; i < sizeof(moved) / sizeof(moved[0]); i++) {
        snprintf(target, sizeof(target), "%s/root%s", OVERLAY_DIR, moved[i]);
        if (mount(moved[i], target, NULL, MS_MOVE, NULL) < 0)
            fprintf(stderr, "init: %s not moved into the overlay: %s\n", moved[i], strerror(errno));
    }
    if (chdir(OVERLAY_DIR "/root") < 0 || mount(".", "/", NULL, MS_MOVE, NULL) < 0 ||
        chroot(".") < 0 || chdir("/") < 0) {
        fprintf(stderr, "init: the overlay not made the root: %s\n", strerror(errno));
        return -1;
    }
    log_msg("booting a snapshot: / is an overlay of it, its changes gone at the next boot");
    return 0;
}

/* kmsg: MSG, as "init: MSG", in the kernel's log (dmesg), which outlives
 * the console's scrollback and is where swctl's tests look; cut to the
 * line's buffer (snprintf gives the length it would have written). */
static void kmsg(const char *msg)
{
    char line[512];
    int fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    int n = snprintf(line, sizeof(line), "init: %s\n", msg);
    if (n >= (int)sizeof(line))
        n = sizeof(line) - 1;
    if (fd < 0 || write(fd, line, (size_t)n) < 0)
        fprintf(stderr, "init: %s", line + strlen("init: "));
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

/* sw_reexec: PID 1, as nitro's SYS/reincarnate (a link to
 * NITRO_REINCARNATE, which swctl made a link to /init): nitro, every
 * process but PID 1 gone, executing this instead of shutting down.  The
 * link removed (the next shutdown is one), the tree swctl left (SW_NEXT),
 * if it left one, put beneath /sw and the old one detached, then nitro
 * afresh, from the tree on /sw, new or old: PID 1 must never end.  swctl
 * tells which by /sw. */
static _Noreturn void sw_reexec(void)
{
    char msg[512];
    struct stat st;
    unlink(NITRO_REINCARNATE);
    if (stat(SW_NEXT, &st) < 0) {
        kmsg("no tree staged: nitro re-executed on /sw as it is");
    } else if (move_mount(AT_FDCWD, SW_NEXT, AT_FDCWD, SW_DIR, MOVE_MOUNT_BENEATH) < 0) {
        snprintf(msg, sizeof(msg), "%s not put beneath %s, nitro re-executed on the old tree: %s",
                 SW_NEXT, SW_DIR, strerror(errno));
        kmsg(msg);
    } else if (umount2(SW_DIR, MNT_DETACH) < 0) {
        snprintf(msg, sizeof(msg), "the old tree not detached from %s, nitro re-executed on it: %s",
                 SW_DIR, strerror(errno));
        kmsg(msg);
    } else {
        kmsg("/sw switched as nitro re-executed");
    }
    run_nitro();
}

/*
 * As PID 1 by the name reincarnate (nitro's SYS/reincarnate, swctl's
 * re-execution): sw_reexec.
 *
 * As PID 1, under the kernel: the pseudo file systems, the packages of
 * /etc/sw/fstab, every mount shared, then nitro (the kernel's arguments
 * for init are not passed on).  With
 * fluffy.snapshot on the kernel's command line, on an overlay of the
 * read-only root first (overlay_root).
 *
 * Anywhere else, "init COMMAND [ARG...]" (in a root, say through chroot,
 * whose / is a mount of its own): the same in a mount namespace of its
 * own, with / private, so none of it reaches any other, and then COMMAND,
 * found in PATH.  Not the console: COMMAND keeps the caller's stdin,
 * stdout and stderr.  A package that
 * isn't mounted is fatal there (named, and COMMAND not run), where as PID
 * 1 the boot goes on without it.  Every mount goes when the namespace
 * does, its last process gone, and with them the packages' loop devices
 * (LO_FLAGS_AUTOCLEAR).
 */
int main(int argc, char *argv[])
{
    const char *name = strrchr(argv[0], '/');
    int pid1 = getpid() == 1;
    if (pid1 && !strcmp(name ? name + 1 : argv[0], "reincarnate"))
        sw_reexec();

    if (!pid1) {
        if (argc < 2) {
            fprintf(stderr, "usage: init COMMAND [ARG...] (when not PID 1)\n");
            return 2;
        }
        if (unshare(CLONE_NEWNS) < 0 || mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0) {
            fprintf(stderr, "init: no mount namespace of its own with / private (is / a mount?): %s\n",
                    strerror(errno));
            return 1;
        }
    }

    log_msg("starting fluffy init...");

    /* 1. Early pseudo filesystems */
    mount_pseudo("devtmpfs", "/dev", "devtmpfs", MS_NOSUID, "mode=0755");
    if (pid1)
        setup_console();

    mount_pseudo("proc", "/proc", "proc", MS_NODEV | MS_NOEXEC | MS_NOSUID, NULL);
    mount_pseudo("sysfs", "/sys", "sysfs", MS_NODEV | MS_NOEXEC | MS_NOSUID, NULL);
    mount_pseudo("tmpfs", "/run", "tmpfs", MS_NODEV | MS_NOSUID, "mode=0755");
    mount_pseudo("devpts", "/dev/pts", "devpts", MS_NOSUID | MS_NOEXEC, "mode=0620,gid=5");
    mount_pseudo("tmpfs", "/dev/shm", "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777");

    /* 1b. A snapshot booted from grub: on an overlay of it. */
    if (pid1 && snapshot_requested())
        overlay_root();

    /* 2. Mount fluffy squashfs packages from /etc/sw/fstab (swctl's, or
     * bootstrap.sh's in a build root) in a tree of their own on /sw
     * (mount_fluffy_packages), the root as the kernel mounted it,
     * read-only.  /etc/fstab's line for / is SYS/setup's, which remounts
     * it read-write. */
    int failed = mount_fluffy_packages(FLUFFY_FSTAB);

    /* 3. Prepare the environment for nitro.  What this PATH reaches
     * (execvp below; nitro's services, which inherit it; the emergency
     * shell) walks its * itself: glibc's execvp and bash.  (nitro runs
     * its services' scripts by path: it looks nothing up in PATH.) */
    setenv("PATH", "/sw/*/bin", 1);
    if (!pid1) {
        if (failed) {
            if (failed > 0)
                fprintf(stderr, "init: %d packages not mounted: not running %s\n", failed, argv[1]);
            else
                fprintf(stderr, "init: no packages: not running %s\n", argv[1]);
            return 1;
        }
        execvp(argv[1], argv + 1);
        fprintf(stderr, "init: exec %s failed: %s\n", argv[1], strerror(errno));
        return 127;
    }
    /* Every mount shared (the kernel makes them private): a login's
     * copy of PID 1's namespace (the getty's login program, unshare:
     * sw/init's getty@) gets the system's mounts, and its own reach it. */
    if (mount(NULL, "/", NULL, MS_REC | MS_SHARED, NULL) < 0)
        fprintf(stderr, "init: / not made shared: %s\n", strerror(errno));
    log_msg("executing nitro...");
    setenv("TERM", "linux", 0);
    run_nitro();
}
