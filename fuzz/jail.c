/*
 * jail DIR COMMAND [ARG...]: COMMAND run with no network and a read-only
 * view of the system, DIR the one place it may write.  fuzz/run puts
 * every fuzzer and every replay of a finding in one ("sandboxes to
 * prevent runaway": the user, 2026-12-16), inside a capped systemd scope.
 *
 * No namespaces: this host refuses unprivileged user namespaces
 * (Ubuntu's kernel.apparmor_restrict_unprivileged_userns: bwrap can't
 * write its uid map, or can't bring up loopback in a new network
 * namespace), and a user manager's PrivateNetwork= and ProtectSystem=
 * are silently not applied.  What an unprivileged process can still do
 * to itself, for good, inherited by all it starts:
 *
 *   - Landlock (Linux 6.12's ABI 6 or later): every file reachable from
 *     / readable and executable only; DIR anything; /dev/null writable
 *     (afl-fuzz's children write there).  TCP binds and connects are
 *     refused, signals reach no process outside the jail, abstract unix
 *     sockets neither.
 *   - seccomp: socket() fails, every family (EACCES), and io_uring, which
 *     could make one, is not there (ENOSYS).  Network twice over, so a
 *     hole in one is not a hole.
 *
 * Built with the host's cc by fuzz/run, uninstrumented.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/landlock.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

static int fail(const char *what)
{
    fprintf(stderr, "jail: %s: %s\n", what, strerror(errno));
    return 125;
}

/* (The ruleset as ABI 6 has it, its scopes after the network: the host's
 * linux/landlock.h may be older than the kernel.) */
struct ruleset_attr {
    uint64_t handled_access_fs, handled_access_net, scoped;
};
#define FS_ALL ((1ULL << 16) - 1)          /* ABI 6's file rights: EXECUTE..IOCTL_DEV */
#define FS_READ (LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR)
#define NET_TCP (1ULL << 0 | 1ULL << 1)     /* BIND_TCP, CONNECT_TCP */
#define SCOPES (1ULL << 0 | 1ULL << 1)      /* ABSTRACT_UNIX_SOCKET, SIGNAL */

/* allow: PATH's hierarchy given ACCESS in the ruleset FD. */
static int allow(int fd, const char *path, uint64_t access)
{
    struct landlock_path_beneath_attr pb = { .allowed_access = access };
    pb.parent_fd = open(path, O_PATH | O_CLOEXEC);
    if (pb.parent_fd < 0)
        return -1;
    int rc = (int)syscall(SYS_landlock_add_rule, fd, LANDLOCK_RULE_PATH_BENEATH, &pb, 0);
    close(pb.parent_fd);
    return rc;
}

static int landlock(const char *dir)
{
    long abi = syscall(SYS_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (abi < 6) {
        fprintf(stderr, "jail: Landlock ABI %ld; 6 or later needed (Linux 6.12): not run unconfined\n", abi);
        return -1;
    }
    struct ruleset_attr attr = { FS_ALL, NET_TCP, SCOPES };
    int fd = (int)syscall(SYS_landlock_create_ruleset, &attr, sizeof(attr), 0);
    if (fd < 0)
        return fail("landlock_create_ruleset"), -1;
    /* (A file's rights only: no directory rights on /dev/null.) */
    if (allow(fd, "/", FS_READ) < 0 || allow(fd, dir, FS_ALL) < 0 ||
        allow(fd, "/dev/null", LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE |
                                   LANDLOCK_ACCESS_FS_TRUNCATE) < 0)
        return fail("landlock_add_rule"), -1;
    if (syscall(SYS_landlock_restrict_self, fd, 0) < 0)
        return fail("landlock_restrict_self"), -1;
    close(fd);
    return 0;
}

#if defined(__x86_64__)
#define ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define ARCH AUDIT_ARCH_AARCH64
#endif

/* seccomp: socket() EACCES and io_uring_setup() ENOSYS; another
 * architecture's calls (x86_64's x32 too) kill the process. */
static int seccomp(void)
{
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, ARCH, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
#ifdef __x86_64__
        BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
#endif
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_socket, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_io_uring_setup, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    };
    struct sock_fprog prog = { sizeof(f) / sizeof(*f), f };
    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) < 0)
        return fail("seccomp"), -1;
    return 0;
}

int main(int argc, char *argv[])
{
    if (argc < 3) {
        fprintf(stderr, "Usage: jail DIR COMMAND [ARG...]\n");
        return 2;
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
        return fail("no_new_privs");
    if (landlock(argv[1]) < 0 || seccomp() < 0)
        return 125;
    if (chdir(argv[1]) < 0)
        return fail(argv[1]);
    execvp(argv[2], argv + 2);
    return fail(argv[2]);
}
