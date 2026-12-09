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
#include <sched.h>
#include <linux/loop.h>

#define FLUFFY_FSTAB "/etc/sw/fstab"
/* The packages' tree. */
#define SW_DIR "/sw"
/* The world installed (swctl's: every package's line, installed or not)
 * and its kernel meta-package's mount point: kernel is never installed,
 * its NEEDS draw the line around the kernel unit (kernel_unit). */
#define WORLD_FSTAB "/var/sw/fstab"
#define KERNEL_DIR "/sw/kernel"
/* PID 1's end is nitro (static: it keeps running whatever happens to
 * /sw), given its services' directories as a search list: every
 * package's, then /etc's (Fluffy's nitro, glibc's GLOB_PATHS: GLOB.md
 * 3.2).  A service in a later directory overrides one of the same name
 * in an earlier one, the whole directory: so an /etc/nitro/NAME holding
 * only a file "down" masks a package's NAME (nitro leaves it down).
 * nitro looks a service up there each time it starts it, and again at
 * a rescan: so after nitro moves into a new generation (generation),
 * the new tree's. */
#define NITRO_PATH "/sw/nitro/bin/nitro"
#define NITRO_DIRS "/sw/*/etc/nitro:/etc/nitro"
/* nitro's control program, which asks nitro to move into a new
 * generation (generation). */
#define NITROCTL_PATH "/sw/nitro/bin/nitroctl"
/* How long nitroctl waits for the new nitro's answer, in seconds. */
#define REEXEC_TIMEOUT "60"
#define EMERGENCY_SHELL "/sw/bash/bin/bash"
/* The booted kernel's modules, in the boot's linux package, and where
 * they are for the life of the boot (bind_modules): kmod's module
 * directory (sw/kmod's moduledir). */
#define BOOT_MODULES "/sw/linux/lib/modules"
#define MODULES_DIR "/run/kernel/modules"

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
        fprintf(stderr, "init: mount %s on %s failed: %s\n", loop_dev, target_dir, strerror(errno));
        close(loop_fd);
        return -1;
    }

    close(loop_fd);
    return 0;
}

/* A line of an fstab, as getmntent read it: its mount point (/sw/NAME,
 * checked when it is mounted: mount_line), its image, its type, what it
 * NEEDS (X-fluffy.needs, a list as the line has it, "" without one), its
 * image opened (fd, or -1 and errno: open_images), and whether it is in
 * the kernel unit (kernel_unit).  A table: an fstab's lines, in its
 * order. */
struct line {
    char *dir;
    char *image;
    char *type;
    char *needs;
    int fd;
    int errno_open;
    int kernel;
};
struct table {
    struct line *lines;
    int n;
};

/* needs_of: the line ENT's X-fluffy.needs, quoted ("a,b", as libmount
 * writes a list) or not, as a string of its own; "" without one. */
static char *needs_of(struct mntent *ent)
{
    const char *key = "X-fluffy.needs=";
    char *o = hasmntopt(ent, "X-fluffy.needs");
    if (!o || strncmp(o, key, strlen(key)) != 0)
        return strdup("");
    o += strlen(key);
    if (*o == '"') {
        o++;
        return strndup(o, strcspn(o, "\""));
    }
    return strndup(o, strcspn(o, ","));
}

/* read_table: the fstab PATH's lines into T; -1, said, if there is none
 * (or no memory for it). */
static int read_table(const char *path, struct table *t)
{
    FILE *fp = setmntent(path, "r");
    struct mntent *ent;
    t->lines = NULL;
    t->n = 0;
    if (!fp) {
        fprintf(stderr, "init: error: %s not found\n", path);
        return -1;
    }
    while ((ent = getmntent(fp)) != NULL) {
        struct line *more = realloc(t->lines, (t->n + 1) * sizeof(*more));
        if (!more) {
            fprintf(stderr, "init: no memory for %s\n", path);
            endmntent(fp);
            return -1;
        }
        t->lines = more;
        struct line *l = &t->lines[t->n++];
        l->dir = strdup(ent->mnt_dir);
        l->image = strdup(ent->mnt_fsname);
        l->type = strdup(ent->mnt_type);
        l->needs = needs_of(ent);
        l->fd = -1;
        l->errno_open = ENOENT;
        l->kernel = 0;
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

/* kernel_unit: each of T's lines marked that is in the kernel unit: a
 * package the kernel meta-package NEEDS, directly (each NEED read as the
 * package it is mounted as: a -passN as its final), as the world
 * installed (WORLD_FSTAB) has its line.  The user's line: anything
 * kernel NEEDS changes only at boot (linux, its modules, which kmod reads
 * only from /sw/linux; later a driver's modules and the libraries tied
 * to them), anything outside it goes live; what those NEED (glibc) is
 * outside it.  -1, said, without a world or a kernel line in it (a world
 * from before kernel): no line to draw. */
static int kernel_unit(struct table *t)
{
    struct table world;
    struct line *k = NULL;
    char needs[4096], *save, *need;
    if (read_table(WORLD_FSTAB, &world) < 0)
        return -1;
    for (int i = 0; i < world.n && !k; i++)
        if (!strcmp(world.lines[i].dir, KERNEL_DIR))
            k = &world.lines[i];
    if (!k) {
        fprintf(stderr, "init: the world installed (%s) has no line of %s, whose NEEDS are the kernel unit\n",
                WORLD_FSTAB, KERNEL_DIR);
        return -1;
    }
    snprintf(needs, sizeof(needs), "%s", k->needs);
    for (need = strtok_r(needs, ",", &save); need; need = strtok_r(NULL, ",", &save)) {
        char *pass = strstr(need, "-pass");
        if (pass && pass[5] && strspn(pass + 5, "0123456789") == strlen(pass + 5))
            *pass = '\0';
        for (int i = 0; i < t->n; i++)
            if (!strcmp(pkg_name(&t->lines[i]), need))
                t->lines[i].kernel = 1;
    }
    return 0;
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
        fprintf(stderr, "init: not mounted: %s on %s, which is no %s/NAME\n",
                l->image, l->dir, SW_DIR);
        return -1;
    }
    /* A package's line, as libmount wrote it: a squashfs.  (getmntent
     * skips no line: one it can't use fails here, by name.) */
    if (strcmp(l->type, "squashfs") != 0) {
        fprintf(stderr, "init: not mounted: %s on %s, of type '%s', not squashfs\n",
                l->image, l->dir, l->type);
        return -1;
    }
    if (l->fd < 0) {
        fprintf(stderr, "init: open %s failed: %s\n", l->image, strerror(l->errno_open));
        fprintf(stderr, "init: not mounted: %s on %s\n", l->image, l->dir);
        return -1;
    }
    snprintf(target, sizeof(target), "%s/%s", tree, name);
    if ((mkdir(target, 0755) == 0 || errno == EEXIST) &&
        loop_mount_squashfs(l->fd, l->image, target) == 0)
        return 0;
    fprintf(stderr, "init: not mounted: %s on %s\n", l->image, l->dir);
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

/* mount_tree: /sw, a tmpfs of its own on whatever is there (in a
 * generation, the anchor: generation), holding the packages of the
 * fstab T, each line's on /sw/NAME, each named when it isn't mounted,
 * then made read-only.  With CARRY (a generation's): CARRY[i], for T's
 * line i, a clone of the running tree's mount of it (open_tree), is put
 * on /sw/NAME as it is, its loop device shared with the running tree;
 * where it is -1, a package of the kernel unit (kernel_unit) is not
 * mounted until the next boot (the running tree hasn't it), any other
 * is mounted from its image.  How many weren't mounted (-1: no /sw made).
 * Nothing is written to the root, as PID 1 and in a chroot alike; the
 * root's /sw lies beneath, as it is. */
static int mount_tree(struct table *t, const int *carry)
{
    const unsigned long tree_flags = MS_NODEV | MS_NOSUID | MS_NOEXEC;
    int mounted = 0, carried = 0, failed = 0;
    if (mount("tmpfs", SW_DIR, "tmpfs", tree_flags, "mode=0755") < 0) {
        fprintf(stderr, "init: no tmpfs on %s: %s\n", SW_DIR, strerror(errno));
        return -1;
    }
    for (int i = 0; i < t->n; i++) {
        struct line *l = &t->lines[i];
        char target[4096];
        if (carry && carry[i] >= 0) {
            snprintf(target, sizeof(target), "%s/%s", SW_DIR, pkg_name(l));
            if ((mkdir(target, 0755) < 0 && errno != EEXIST) ||
                move_mount(carry[i], "", AT_FDCWD, target, MOVE_MOUNT_F_EMPTY_PATH) < 0) {
                fprintf(stderr, "init: %s not carried over: %s\n", l->dir, strerror(errno));
                failed++;
            } else {
                carried++;
            }
        } else if (carry && l->kernel) {
            fprintf(stderr, "init: kernel unit: %s, which the running tree hasn't, mounted at the next boot\n",
                    l->dir);
        } else if (mount_line(SW_DIR, l) == 0) {
            mounted++;
        } else {
            failed++;
        }
    }
    if (mount(NULL, SW_DIR, NULL, MS_REMOUNT | MS_BIND | MS_RDONLY | tree_flags, NULL) < 0) {
        fprintf(stderr, "init: %s not made read-only: %s\n", SW_DIR, strerror(errno));
        return -1;
    }
    if (carry)
        fprintf(stderr, "init: mounted %d fluffy squashfs packages, carried %d over\n", mounted, carried);
    else
        fprintf(stderr, "init: mounted %d fluffy squashfs packages\n", mounted);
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

/* make_anchor: as PID 1, once every mount is shared, an empty tmpfs on
 * /sw, read-only and private, for the boot's tree to go on: the anchor.
 * A generation's copy of it is private too, so the tree mounted on it
 * there reaches no other namespace (a mount on a shared one would reach
 * them all), while every other mount stays shared both ways; a mount
 * on the root's /sw directory itself would be on the shared root.
 * (generation) */
static void make_anchor(void)
{
    if (mount("sw-anchor", SW_DIR, "tmpfs", MS_RDONLY | MS_NODEV | MS_NOSUID | MS_NOEXEC,
              "mode=0755,size=4k") < 0 ||
        mount(NULL, SW_DIR, NULL, MS_PRIVATE, NULL) < 0)
        fprintf(stderr, "init: no private anchor on %s: %s\n", SW_DIR, strerror(errno));
}

/* bind_modules: as PID 1, once the boot's tree is on /sw, its
 * /sw/linux/lib/modules bound read-only at MODULES_DIR, where modprobe
 * and udev's kmod builtin look (sw/kmod's moduledir): modprobe must load
 * modules built for the running kernel, whatever /sw holds now.  linux
 * changes like any package: a new generation mounts a new /sw/linux,
 * whose kernel boots next (grub.cfg) and whose modules come into use only
 * then.  /run is shared, so every namespace and every generation sees
 * this one mount; and the bind is a mount of its own of the boot's linux
 * image, so it keeps that image's squashfs (and its loop device and
 * file) alive after the trees that had it are gone. */
static void bind_modules(void)
{
    mkdir("/run/kernel", 0755);
    mkdir(MODULES_DIR, 0755);
    if (mount(BOOT_MODULES, MODULES_DIR, NULL, MS_BIND, NULL) < 0 ||
        mount(NULL, MODULES_DIR, NULL, MS_REMOUNT | MS_BIND | MS_RDONLY, NULL) < 0)
        fprintf(stderr, "init: %s not bound at %s: %s\n", BOOT_MODULES, MODULES_DIR, strerror(errno));
}

/* generation: "init --generation", swctl's last step on the running
 * system: a new generation, nitro moved into it whole, keeping every
 * service (NOTES, "Applying installs to a running system:
 * generations").  In a copy of PID 1's mount namespace (joined, then
 * unshared: init is static and single-threaded, as setns needs), a new
 * tree is made by one rule, line by line of the fstab: carry over what
 * is unchanged, mount what is new, keep the kernel unit.  A package the
 * running tree has mounted from the image the fstab names is unchanged:
 * its mount is cloned (open_tree) and carried over, sharing its loop
 * device with the running tree, so that a change costs only what it
 * changes.  A package of the kernel unit (kernel_unit: what kernel
 * NEEDS) is carried over whatever the fstab names, said where it names
 * another image: it changes only at boot (the running kernel's modules
 * stay its own, the image held open by its loop device); one the running
 * tree hasn't is not mounted until then.  Every other package is new,
 * mounted from its image; one the fstab no longer has is not in the
 * tree, though the processes that started on an older one keep it.
 * Without a kernel line in the world installed, no line can be drawn:
 * no new generation, the change taking effect at the next boot.  The
 * clones taken, the running tree is detached from /sw, uncovering the
 * anchor (make_anchor), and the new one mounted there (mount_tree),
 * every package or none.  Then nitroctl, from the new tree, asks nitro to
 * re-execute as the new tree's nitro in this namespace, both named by
 * paths through this process (/proc/PID/...: it stays this process when
 * it execs nitroctl), and waits for nitro's answer.  nitro, in the
 * namespace it leaves, opens both first, then enters it and execs at
 * once; each running service stays in the namespace it started in, on
 * its tree, until it is restarted.  If anything fails before nitro has
 * moved, this namespace ends with this process, its mounts with it (the
 * loop devices of those that were new too): nothing has changed. */
static int generation(void)
{
    struct table t;
    struct stat sw, root, st;
    char bin[64], ns[64], dir[4096], was[4096];
    int fd = open("/proc/1/ns/mnt", O_RDONLY | O_CLOEXEC);
    if (fd < 0 || setns(fd, CLONE_NEWNS) < 0 || unshare(CLONE_NEWNS) < 0) {
        fprintf(stderr, "init: no copy of PID 1's mount namespace: %s\n", strerror(errno));
        return 1;
    }
    close(fd);
    if (read_table(FLUFFY_FSTAB, &t) < 0)
        return 1;
    open_images(&t);
    if (kernel_unit(&t) < 0) {
        fprintf(stderr, "init: no new generation: the change takes effect at the next boot\n");
        return 1;
    }
    int *carry = calloc(t.n ? (size_t)t.n : 1, sizeof(*carry));
    if (!carry || stat(SW_DIR, &sw) < 0) {
        fprintf(stderr, "init: no %s: %s\n", SW_DIR, strerror(errno));
        return 1;
    }
    for (int i = 0; i < t.n; i++) {
        struct line *l = &t.lines[i];
        carry[i] = -1;
        /* What the running tree has on /sw/NAME: a package's mount (a
         * device of its own), and its image; or nothing. */
        snprintf(dir, sizeof(dir), "%s/%s", SW_DIR, pkg_name(l));
        if (stat(dir, &st) < 0 || st.st_dev == sw.st_dev)
            continue;
        image_of(dir, was, sizeof(was));
        if (strcmp(was, l->image) != 0 && !l->kernel)
            continue;
        carry[i] = open_tree(AT_FDCWD, dir, OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC);
        if (carry[i] < 0) {
            fprintf(stderr, "init: %s not cloned: %s\n", dir, strerror(errno));
            return 1;
        }
        if (strcmp(was, l->image) != 0)
            fprintf(stderr, "init: kernel unit: %s %s → %s at the next boot\n", pkg_name(l), was, l->image);
    }
    if (umount2(SW_DIR, MNT_DETACH) < 0 || stat(SW_DIR, &sw) < 0 || stat("/", &root) < 0) {
        fprintf(stderr, "init: the old tree not detached from %s: %s\n", SW_DIR, strerror(errno));
        return 1;
    }
    if (sw.st_dev == root.st_dev) {
        fprintf(stderr, "init: no anchor beneath PID 1's %s (an init from before generations booted): no new generation\n",
                SW_DIR);
        return 1;
    }
    int failed = mount_tree(&t, carry);
    if (failed) {
        if (failed > 0)
            fprintf(stderr, "init: %d packages not mounted: no new generation\n", failed);
        return 1;
    }
    snprintf(bin, sizeof(bin), "/proc/%d/root%s", (int)getpid(), NITRO_PATH);
    snprintf(ns, sizeof(ns), "/proc/%d/ns/mnt", (int)getpid());
    execl(NITROCTL_PATH, NITROCTL_PATH, "-t", REEXEC_TIMEOUT, "Reexec", bin, ns, (char *)NULL);
    fprintf(stderr, "init: exec %s failed: %s\n", NITROCTL_PATH, strerror(errno));
    return 1;
}

/*
 * As PID 1, under the kernel: the pseudo file systems, every mount
 * shared, the anchor on /sw (make_anchor), the packages of
 * /etc/sw/fstab on it, the boot's generation, the booted kernel's
 * modules at /run/kernel/modules (bind_modules), then nitro (the kernel's
 * arguments for init are not passed on).  With fluffy.snapshot on the
 * kernel's command line, on an overlay of the read-only root first
 * (overlay_root).
 *
 * "init --generation", on the running system: a new generation
 * (generation).
 *
 * Anywhere else, "init COMMAND [ARG...]" (in a root, say through chroot,
 * whose / is a mount of its own): the same in a mount namespace of its
 * own, with / private, so none of it reaches any other, and then COMMAND,
 * found in PATH.  Not the console: COMMAND keeps the caller's stdin,
 * stdout and stderr.  A package that isn't mounted is fatal there
 * (named, and COMMAND not run), where as PID 1 the boot goes on without
 * it: so "/init true" checks an fstab before the next boot uses it
 * (swctl).  Every mount goes when the namespace does, its last process
 * gone, and with them the packages' loop devices (LO_FLAGS_AUTOCLEAR).
 */
int main(int argc, char *argv[])
{
    int pid1 = getpid() == 1;
    struct table t;

    if (!pid1 && argc == 2 && !strcmp(argv[1], "--generation"))
        return generation();

    if (!pid1) {
        if (argc < 2) {
            fprintf(stderr, "usage: init COMMAND [ARG...] | init --generation (when not PID 1)\n");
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

    /* 2. As PID 1, every mount shared (the kernel makes them private): a
     * copy of PID 1's namespace (a generation's, or a login's) gets the
     * system's mounts, and its own reach it; but /sw's anchor private,
     * the tree on it too (make_anchor).  The fstab's images opened first
     * (open_images): the anchor covers the root's /sw. */
    int failed = -1;
    if (read_table(FLUFFY_FSTAB, &t) == 0) {
        open_images(&t);
        failed = 0;
    }
    if (pid1) {
        if (mount(NULL, "/", NULL, MS_REC | MS_SHARED, NULL) < 0)
            fprintf(stderr, "init: / not made shared: %s\n", strerror(errno));
        make_anchor();
    }

    /* 3. Mount fluffy squashfs packages from /etc/sw/fstab (swctl's, or
     * bootstrap.sh's in a build root) in a tree of their own on /sw
     * (mount_tree), the root as the kernel mounted it, read-only.
     * /etc/fstab's line for / is SYS/setup's, which remounts it
     * read-write. */
    if (failed == 0)
        failed = mount_tree(&t, NULL);

    /* 3b. As PID 1, the booted kernel's modules at /run/kernel/modules for
     * the life of the boot (bind_modules).  Not in a root (init COMMAND):
     * nothing run there loads a module (a build, grub-install, swctl's
     * check), and its /sw/linux, if it has one, is not the running
     * kernel's. */
    if (pid1)
        bind_modules();

    /* 4. Prepare the environment for nitro.  What this PATH reaches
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
    log_msg("executing nitro...");
    setenv("TERM", "linux", 0);
    run_nitro();
}
