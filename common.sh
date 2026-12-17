# common.sh: what the bash swbuild, bootstrap.sh and the tests source: logging,
# calls through ctypes.sh, fstabs through libmount, a walk (dfs) and the
# glue to libfluffy (libfluffy.h), which holds the rules swctl shares with
# them, once: what an image is called, the NEEDS walk (needs_closure), a
# system's /etc/sw/fstab, sha256s, mounting a tree by swmount, a root's
# /swmount and grub.cfg, and the registry.  Each tool's package carries
# its own copy, beside the tool, with its libfluffy.so (see NOTES, "swctl
# and swbuild as packages"); in the checkout, the tools and scripts source
# this one, which compiles the checkout's libfluffy.c for itself.  For
# scripts under set -euo pipefail.  It sets extglob, which its own
# patterns need, and loads ctypes.sh from PATH, so it is sourced before
# sourcepath is turned off.

shopt -s extglob
source ctypes.sh
dlopen libmount.so.1

# libmount
MNT_ITER_FORWARD=0 # walk a table first line to last

# Linux
CLONE_NEWNS=0x00020000 # unshare: a mount namespace of our own
MS_RDONLY=0x00000001 # mount: read-only
MS_NOSUID=0x00000002 # mount: setuid/setgid bits ignored
MS_NODEV=0x00000004 # mount: device files can't be opened
MS_NOEXEC=0x00000008 # mount: nothing on it runs
MS_REMOUNT=0x00000020 # mount: change an existing mount's flags
MS_BIND=0x00001000 # mount: a tree seen again at a second place
MS_REC=0x00004000 # mount: with BIND or PRIVATE, every mount below too
MS_PRIVATE=0x00040000 # mount: mounts and unmounts don't propagate
MNT_DETACH=2 # umount2: unmount now, free once no longer in use

log() {
    echo "$@" >&2
}

fatal() {
    if test -v BUILDKITE
    then
        log "^^^ +++" # Buildkite: open the section the failure is in
    fi
    log "$@"
    exit 1
}

# require_plain_name NAME MESSAGE: fatal MESSAGE unless NAME is one path
# component, not starting with . or -.
require_plain_name() {
    if ! [[ "$1" =~ ^[a-zA-Z0-9][a-zA-Z0-9._+-]*$ ]]
    then
        fatal "$2"
    fi
}

# errno's address, this thread's (call reads it).
dlcall -r pointer -n errno_ptr __errno_location

# call [-n VAR] [-r TYPE] FUNCTION ARG...: dlcall's, its result (of TYPE,
# int by default) into VAR; fatal on a failure, naming it: a NULL pointer
# or libc's -1 (errno), or libmount's -errno.  errno goes through two
# arrays made once, call_errno_zero and call_errno, not one made per call:
# call is the busiest function here, and each statement of it counts.
call_errno_zero=(int:0) # what errno is set to just before the call
call_errno=(int:0) # errno read just after it
call() {
    local __ret __var=__ret __type=int __e
    while true
    do
        case "$1" in
            -n) __var="$2"; shift 2 ;;
            -r) __type="$2"; shift 2 ;;
            *) break ;;
        esac
    done
    # (errno zeroed just before and read at once: a failure that sets none
    # reads 0, not an earlier call's; bash's own expansions reset it.)
    pack "$errno_ptr" call_errno_zero
    dlcall -n "$__var" -r "$__type" "$@"
    unpack "$errno_ptr" call_errno
    case "${!__var}" in
        "$NULL"|int:-1) __e="${call_errno[0]#int:}" ;;
        int:-*) __e="${!__var#int:-}" ;;
        *) return 0 ;;
    esac
    if test "$__e" == "0"
    then
        __e="unknown error"
    else
        dlcall -r string -n __e strerror "int:$__e"
        __e="${__e#string:}"
    fi
    fatal "$1 failed: $__e (${*:2})"
}

# checkout_work DIR: the checkout DIR's work directory made, if missing, as
# sudo's caller's when root runs this through sudo, as if they had made
# it: swbuild's build_swmount compiles into it as them.  Root's first
# (ci/step's bootstrap.sh, a "sudo ./swbuild" in a fresh checkout, both
# compiling libfluffy.so there first) would leave it root's, and the
# build's swmount refused (CI build 345: "cannot open output file
# .../work/swmount.new: Permission denied").
checkout_work() {
    if test -d "$1/work"
    then
        return 0
    fi
    if (( EUID == 0 )) && test -n "${SUDO_UID:-}" && test -n "${SUDO_GID:-}"
    then
        install -d -o "$SUDO_UID" -g "$SUDO_GID" "$1/work"
    else
        mkdir -p "$1/work"
    fi
}

# libfluffy.so: the libfluffy package's, loaded as libmount is (a
# package's common.sh, beside swbuild); in the checkout, beside its
# libfluffy.c, the checkout's, compiled with the host's cc into work/ when
# missing or older than its sources, as swbuild's build_swmount compiles
# swmount: against the host's libmount and libcrypto.
libfluffy_load() {
    local dir so f stale=""
    dir="$(cd "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
    if ! test -e "$dir/libfluffy.c"
    then
        dlopen libfluffy.so > /dev/null
        return 0
    fi
    so="$dir/work/libfluffy.so"
    for f in libfluffy.c libfluffy.h libfluffy-core.c libfluffy-core.h libfluffy-private.h
    do
        if ! test -e "$so" || test "$dir/$f" -nt "$so"
        then
            stale=1
        fi
    done
    if test -n "$stale"
    then
        checkout_work "$dir"
        cc -O2 -Wall -Wextra -Werror -fPIC -shared -Wl,-soname,libfluffy.so "$dir/libfluffy-core.c" "$dir/libfluffy.c" \
            -lmount -lcrypto -lcurl -o "$so.$$"
        mv -f -- "$so.$$" "$so"
    fi
    dlopen "$so" > /dev/null
}
libfluffy_load

# fl_fail: fatal, with libfluffy's message for its last failure.
fl_fail() {
    local e
    dlcall -r string -n e fl_error
    fatal "${e#string:}"
}

# fl_ok FUNCTION ARG...: libfluffy's FUNCTION, an int; fatal (fl_fail) if
# it fails (less than 0).
fl_ok() {
    local r
    dlcall -r int -n r "$@"
    if [[ "$r" == int:-* ]]
    then
        fl_fail
    fi
}

# fl_text VAR FUNCTION ARG...: libfluffy's FUNCTION's string (malloc'd)
# into VAR, and freed; 1 if it gives none (NULL).  Read through strstr,
# which hands back its first argument as a string.
fl_text() {
    local -n __ft="$1"
    local __ft_p
    dlcall -r pointer -n __ft_p "$2" "${@:3}"
    if test "$__ft_p" == "$NULL"
    then
        return 1
    fi
    dlcall -r string -n __ft strstr "$__ft_p" string:
    __ft="${__ft#string:}"
    dlcall fl_free "$__ft_p"
}

# mount_squashfs SRC TGT OPTIONS: SRC mounted on TGT by libmount with
# OPTIONS, fstab's (ro, nodev, X-mount.mkdir to make TGT, ...); with no
# mount command (a phase's /sw may have none; a minimal system has none).
mount_squashfs() {
    fl_ok fl_mount_squashfs "string:$1" "string:$2" "string:$3"
}

# sha256_keep FILE SHA256: SHA256, just worked out from FILE, into its
# xattr; sha256_hash FILE VAR: FILE hashed into VAR, and kept; sha256_of
# FILE VAR: FILE's sha256 into VAR, from the xattr if it has one;
# check_sha256 FILE SHA256: whether FILE exists and has that checksum.
# libfluffy's, by libcrypto.
call -n sha256_buf -r pointer calloc ulong:1 ulong:65
sha256_keep() {
    dlcall fl_sha256_keep "string:$1" "string:$2"
}
sha256_hash() {
    local -n __sh_out="$2"
    fl_ok fl_sha256_hash "string:$1" "$sha256_buf"
    dlcall -r string -n __sh_out strstr "$sha256_buf" string:
    __sh_out="${__sh_out#string:}"
}
sha256_of() {
    local -n __so_out="$2"
    fl_ok fl_sha256_of "string:$1" "$sha256_buf"
    dlcall -r string -n __so_out strstr "$sha256_buf" string:
    __so_out="${__so_out#string:}"
}
check_sha256() {
    local r
    dlcall -r int -n r fl_check_sha256 "string:$1" "string:$2"
    test "$r" == int:1
}

# table_new VAR: into VAR, a new libmount table, empty, comments kept, a
# line libmount can't parse a failure (libfluffy's); table_load VAR FILE:
# FILE's lines in one; fatal if there is no FILE.
table_new() {
    local -n __tn="$1"
    dlcall -r pointer -n __tn fl_table_new
}
table_load() {
    local -n __tl="$1"
    dlcall -r pointer -n __tl fl_table_load "string:$2"
    if test "$__tl" == "$NULL"
    then
        fl_fail
    fi
}

# table_save TABLE FILE: TABLE's lines written as FILE, at once (a
# rename: libmount's, mode 0644), its directory made if missing.
table_save() {
    mkdir -p "$(dirname -- "$2")"
    call mnt_table_replace_file "$1" "string:$2"
}

# table_add VAR TABLE [FS]: into VAR, a line added to TABLE (which holds
# it): a copy of the line FS, its comment left out, or without FS a new
# one; the caller sets what differs.
table_add() {
    local -n __ta="$1"
    if test $# -ge 3
    then
        call -n __ta -r pointer mnt_copy_fs "$NULL" "$3"
        dlcall mnt_fs_set_comment "$__ta" "$NULL"
    else
        call -n __ta -r pointer mnt_new_fs
    fi
    call mnt_table_add_fs "$2" "$__ta"
    dlcall mnt_unref_fs "$__ta"
}

# table_each TABLE FUNCTION [FROM]: FUNCTION FS for each line FS of TABLE,
# in order (from the line FROM on, with FROM), until FUNCTION returns
# non-zero.
table_each() {
    local __te_itr __te_p __te_ret
    local -a __te_val=(pointer:0)
    call -n __te_itr -r pointer mnt_new_iter "int:$MNT_ITER_FORWARD"
    if test -n "${3:-}"
    then
        call mnt_table_set_iter "$1" "$__te_itr" "$3"
    fi
    call -n __te_p -r pointer malloc "ulong:8"
    pack "$__te_p" __te_val
    while dlcall -r int -n __te_ret mnt_table_next_fs "$1" "$__te_itr" "$__te_p" && test "$__te_ret" == "int:0"
    do
        unpack "$__te_p" __te_val
        if ! "$2" "${__te_val[0]}"
        then
            break
        fi
    done
    dlcall free "$__te_p"
    dlcall mnt_free_iter "$__te_itr"
}

# fs_str FS FIELD VAR: into VAR, the line FS's FIELD (source, target,
# fstype, options...) as a string, by libmount's mnt_fs_get_FIELD; empty
# if it is not set (libmount's NULL, which ctypes.sh reads as "(null)").
fs_str() {
    local -n __fs_out="$3"
    dlcall -r string -n __fs_out "mnt_fs_get_$2" "$1"
    __fs_out="${__fs_out#string:}"
    if test "$__fs_out" == "(null)"
    then
        __fs_out=""
    fi
}

# get_fs_opt FS KEY VAR: into VAR, the line FS's option KEY, unquoted (by
# libmount: libfluffy's fl_fs_opt); 1 without it.
get_fs_opt() {
    local -n __opt_out="$3"
    fl_text __opt_out fl_fs_opt "$1" "string:$2" "$NULL"
}

# table_names VAR TABLE: into the associative array VAR, by package, the
# line of TABLE whose image is the package's, of any VERSION; fatal on a
# second line of one package (libfluffy's fl_table_names).
table_names() {
    local -n __tn="$1"
    local __tn_s __tn_n __tn_p
    __tn=()
    if ! fl_text __tn_s fl_table_names_text "$2"
    then
        fl_fail
    fi
    while read -r __tn_n __tn_p
    do
        if test -n "$__tn_n"
        then
            __tn["$__tn_n"]="pointer:$__tn_p"
        fi
    done <<< "$__tn_s"
}

# dfs [-s] VAR STEP NODE...: into VAR, NODEs and all they lead to, depth
# first, each after what it leads to; STEP NODE sets step_deps.  A cycle is
# fatal; with -s, its edge back is skipped.
dfs() {
    local __dfs_skip=""
    if test "$1" == "-s"
    then
        __dfs_skip=1
        shift
    fi
    local -n __dfs_out="$1"
    local __dfs_step="$2"
    shift 2
    local -A __dfs_state=()
    local -a __dfs_stack=()
    __dfs_out=()

    dfs_visit() {
        local __dfs_node="$1" __dfs_dep
        case "${__dfs_state[$__dfs_node]:-0}" in
            2) return 0 ;;
            1)
                if test -z "$__dfs_skip"
                then
                    fatal "circular dependency detected: ${__dfs_stack[*]} -> $__dfs_node"
                fi
                return 0
                ;;
        esac
        local -a step_deps=()
        "$__dfs_step" "$__dfs_node"
        __dfs_state["$__dfs_node"]=1
        __dfs_stack+=("$__dfs_node")
        for __dfs_dep in "${step_deps[@]}"
        do
            # (A node done is passed over here, not in a call: most are.)
            if test "${__dfs_state[$__dfs_dep]:-0}" != 2
            then
                dfs_visit "$__dfs_dep"
            fi
        done
        unset '__dfs_stack[-1]'
        __dfs_state["$__dfs_node"]=2
        __dfs_out+=("$__dfs_node")
    }

    local __dfs_node
    for __dfs_node in "$@"
    do
        dfs_visit "$__dfs_node"
    done
}

# table_source VAR TABLE TARGET: into VAR, the source of TABLE's line
# mounted at TARGET; empty without one.
table_source() {
    local -n __ts="$1"
    local __f
    __ts=""
    dlcall -r pointer -n __f mnt_table_find_target "$2" "string:$3" int:0
    if test "$__f" != "$NULL"
    then
        fs_str "$__f" source __ts
    fi
}

# fstab_source VAR FILE TARGET: into VAR, the source of the fstab FILE's
# line mounted at TARGET; empty without one.
fstab_source() {
    local -n __fsrc="$1"
    if ! fl_text __fsrc fl_fstab_source "string:$2" "string:$3"
    then
        fl_fail
    fi
}

# fs_needs VAR FS [-f]: into the array VAR, the line FS's NEEDS
# (X-fluffy.needs), as named; with -f, as a system mounts them, each
# -passN NEED read as its final.
fs_needs() {
    local -n __fn="$1"
    local __fn_s
    __fn=()
    if ! fl_text __fn_s fl_fs_needs_text "$2" "int:$(test "${3:-}" == -f && echo 1 || echo 0)"
    then
        fl_fail
    fi
    if test -n "$__fn_s"
    then
        mapfile -t __fn <<< "$__fn_s"
    fi
}

# fs_is_group FS: whether the line FS is a group's: its target a name, not
# a path (a group's line mounts nothing; its members are its NEEDS).
fs_is_group() {
    local r
    dlcall -r int -n r fl_fs_is_group "$1"
    test "$r" == int:1
}

# groups_of VAR TABLE: into the associative array VAR, each of TABLE's
# groups by name, its members space-separated; fatal on a group named
# other than plainly, on two lines of one group, and on a keep mark.
groups_of() {
    local -n __go="$1"
    local __go_s __go_n __go_m
    __go=()
    if ! fl_text __go_s fl_groups_text "$2"
    then
        fl_fail
    fi
    while read -r __go_n __go_m
    do
        if test -n "$__go_n"
        then
            __go["$__go_n"]="$__go_m"
        fi
    done <<< "$__go_s"
}

# needs_closure VAR LINES TABLE [-f] ROOT...: into VAR, ROOTs and all they
# NEED, transitively, by TABLE's lines by package (table_names), each after
# what it NEEDS, and into the associative array LINES, by name, each one's
# line: libfluffy's one walk of NEEDS (fl_needs_closure), what a build
# mounts (swbuild's mount_pkgs), what goes on a disk (swbuild deploy) and
# what a system installs (swctl).  Without -f, NEEDS as their lines name
# them, a cycle fatal: a cross build's mounts, whose -passN images stand in
# for finals not built yet.  With -f, as a system mounts them: a -passN
# NEED read as its final, the cycles that makes passed over.  Fatal on a
# name without a line, naming what NEEDS it.
needs_closure() {
    local -n __nc="$1" __nc_lines="$2"
    local __nc_t="$3" __nc_final=0 __nc_s __nc_n __nc_p __nc_roots
    shift 3
    if test "${1:-}" == "-f"
    then
        __nc_final=1
        shift
    fi
    __nc=() __nc_lines=()
    # (No ROOT, no walk: printf with no argument still prints its format
    # once, a line the walk would read as a root named "".  A build that
    # mounts nothing, as the bootstrap's first ones, has none.)
    if (( $# == 0 ))
    then
        return 0
    fi
    printf -v __nc_roots '%s\n' "$@"
    if ! fl_text __nc_s fl_closure_text "$__nc_t" "int:$__nc_final" "string:$__nc_roots"
    then
        fl_fail
    fi
    while read -r __nc_n __nc_p
    do
        if test -n "$__nc_n"
        then
            __nc+=("$__nc_n")
            __nc_lines["$__nc_n"]="pointer:$__nc_p"
        fi
    done <<< "$__nc_s"
}

# attach_image VAR IMAGE: into VAR, a loop device of the disk image
# IMAGE, its partitions scanned; fatal unless its root partition (p2)
# appears within five seconds.
attach_image() {
    local -n __ai="$1"
    if ! __ai="$(losetup -f --show -P "$2")"
    then
        fatal "$2: no loop device"
    fi
    udevadm settle 2> /dev/null || true
    for _ in $(seq 50)
    do
        if test -b "${__ai}p2"
        then
            return 0
        fi
        sleep 0.1
    done
    fatal "${__ai}p2 did not appear ($2)"
}

# install_swmount ROOT IMAGE: ROOT's /swmount replaced by IMAGE's
# bin/swmount in one rename, when they differ (libfluffy's): swctl's for a
# change, bootstrap.sh's for a new root.
install_swmount() {
    fl_ok fl_install_swmount "string:$1" "string:$2"
}

# swmount_lines SWMOUNT TABLE: TABLE's lines mounted by the swmount binary
# SWMOUNT, in this process's mount namespace, which the caller has made its
# own (libfluffy's fl_swmount_lines): swctl's check of a change's tree and
# each of swbuild's builds (mount_pkgs).
swmount_lines() {
    fl_ok fl_swmount_lines "string:$1" "$2"
}

# build_swctl OUT: the checkout's swctl (swctl.c, with libfluffy.c, beside
# this file) compiled with the host's cc as OUT, with its recipe's
# warnings, for what runs swctl on a root from the checkout
# (boot-test.sh, install-test.sh, ci/unkernel-*), as swbuild's
# build_swmount compiles swmount: against the host's libmount and
# libcrypto, and their headers.
build_swctl() {
    local dir
    dir="$(dirname -- "${BASH_SOURCE[0]}")"
    cc -O2 -Wall -Wextra -Werror "$dir/swctl.c" "$dir/libfluffy-core.c" "$dir/libfluffy.c" -lmount -lcrypto -lcurl -o "$1.new"
    mv -f -- "$1.new" "$1"
}

# in_root ROOT COMMAND...: COMMAND run in the Fluffy root ROOT through its
# own /swmount, which mounts its packages (sw/swmount.c) and runs it, in
# a mount namespace of its own (swmount mounts in its caller's): the
# host's /dev (swmount's loop devices, a command's disks), /proc and /sys
# in the root first, which swmount mounts none of (a system's own are
# core-services').  boot-test.sh's grub-install, ci/unkernel-boot-test's
# node.
in_root() {
    unshare -m --propagation private bash -c 'mount --rbind /dev "$1/dev" && mount -t proc proc "$1/proc" &&
        mount -t sysfs sysfs "$1/sys" && exec chroot "$1" /swmount "${@:2}"' bash "$@"
}

# image_path VAR PKG VERSION SHA256: into VAR, the image's path,
# /var/sw/PKG-VERSION.SHA256.squashfs (its sha256 in its name); mount_name
# VAR PKG: into VAR, where PKG mounts, /sw/NAME's NAME, PKG less any
# -passN (a pass's image stands in for the package it comes before);
# image_parts IMAGE PKGVAR VERVAR [SUMVAR]: IMAGE's package, version and
# sha256, image_path's inverse, in any directory; 1 if IMAGE is not so
# named; image_sum VAR IMAGE: into VAR, its sha256 alone; fs_sum VAR FS:
# the sha256 of the line FS's image.  libfluffy's rules.
image_path() {
    local -n __ipa="$1"
    fl_text __ipa fl_image_path "string:$2" "string:$3" "string:$4"
}
mount_name() {
    local -n __mn="$1"
    fl_text __mn fl_mount_name "string:$2"
}
image_parts() {
    local -n __ip_pkg="$2" __ip_ver="$3"
    local __ip_s __ip_sum
    if ! fl_text __ip_s fl_image_parts_text "string:$1"
    then
        return 1
    fi
    read -r __ip_pkg __ip_ver __ip_sum <<< "$__ip_s"
    if test -n "${4:-}"
    then
        local -n __ip_sumvar="$4"
        __ip_sumvar="$__ip_sum"
    fi
}
image_sum() {
    local __is_p __is_v
    image_parts "$2" __is_p __is_v "$1"
}
fs_sum() {
    local __fsum_src
    fs_str "$2" source __fsum_src
    image_sum "$1" "$__fsum_src"
}

# system_fstab FILE GROUPS LINES: FILE written as a system's /etc/sw/fstab,
# the selection (NOTES, "The installer"), by libfluffy, its one writer,
# swctl's and swbuild deploy's alike (GROUPS, an associative array, each
# group's members by its name; LINES, each package's line by its name).
system_fstab() {
    local -n groups_in="$2" lines_in="$3"
    local name g="" l=""
    for name in "${!groups_in[@]}"
    do
        g+="$name ${groups_in[$name]}"$'\n'
    done
    for name in "${!lines_in[@]}"
    do
        l+="$name ${lines_in[$name]#pointer:}"$'\n'
    done
    fl_ok fl_system_fstab_text "string:$1" "string:$g" "string:$l"
}

# write_grub ROOT: ROOT's /boot/grub/grub.cfg written anew for what its
# /etc/sw/fstab mounts (libfluffy's): swctl's after every change (the
# user, 2026-12-06: "it writes grub after every change, with the ability
# to boot prior snapshots up to five back"), and bootstrap.sh's (the user:
# "swctl and our bootstrap share that").
write_grub() {
    fl_ok fl_write_grub "string:$1"
}

# world_header TABLE VAR: into the associative array VAR, the header of
# the world manifest TABLE ("# KEY VALUE" lines); 1 unless it is one of
# this format (libfluffy's).
world_header() {
    local -n __wh="$2"
    local __wh_s __wh_k __wh_v
    __wh=()
    if ! fl_text __wh_s fl_world_header "$1"
    then
        return 1
    fi
    while read -r __wh_k __wh_v
    do
        __wh["$__wh_k"]="$__wh_v"
    done <<< "$__wh_s"
}

# source_file ROOT VAR: into VAR, ROOT's one source's file,
# /etc/sw/<source>.fstab.image, which names where its newest world is
# (REGISTRY:TAG); fatal on none, or more than one (several sources are an
# open question: NOTES).
source_file() {
    local -n __sf="$2"
    local -a found=("$1"/etc/sw/*.fstab.image)
    if ! test -e "${found[0]}"
    then
        fatal "no source ($1/etc/sw/*.fstab.image)"
    fi
    if (( ${#found[@]} != 1 ))
    then
        fatal "more than one source (${found[*]}): not yet"
    fi
    __sf="${found[0]}"
}

# source_point ROOT TAG: ROOT's one source (source_file) pointed at the
# world TAG of the same registry (the boot and install tests', to install
# a given world).
source_point() {
    local f ref
    source_file "$1" f
    ref="$(< "$f")"
    printf '%s:%s\n' "${ref%:*}" "$2" > "$f"
}

# The OCI registry images and worlds come from, HOST/REPOSITORY, read
# anonymously or, given a file holding a token, as its user, by
# libfluffy's client (curl, as everywhere): registry_use NAME [TOKEN-FILE];
# reg_get FILE SHA256 SIZE...: each FILE, unless here, fetched by its
# SHA256, checked and given its xattr, fatal on any that fails, SIZE (its
# line's X-fluffy.size) the meter's; reg_image_digests VAR SIZES DIR
# TAG...: into VAR and SIZES, by tag, the image each TAG names and its
# size, the tags not there left out; http_get URL FILE PROTOCOLS: URL
# fetched into FILE with the registry's HTTP policy, curl's status.
registry_use() {
    fl_ok fl_registry_use "string:$1" "string:${2:-}"
}
reg_get() {
    local lines=""
    while (( $# > 0 ))
    do
        lines+="$1 $2 $3"$'\n'
        shift 3
    done
    fl_ok fl_reg_get_text "string:$lines"
}
reg_image_digests() {
    local -n __rid="$1" __ris="$2"
    local tags s t d z
    # (No TAG, no question: an empty printf would ask for the tag "".)
    if (( $# < 4 ))
    then
        return 0
    fi
    printf -v tags '%s\n' "${@:4}"
    if ! fl_text s fl_reg_image_digests "string:$3" "string:$tags"
    then
        fl_fail
    fi
    while read -r t d z
    do
        if test -n "$t"
        then
            __rid["$t"]="$d" __ris["$t"]="$z"
        fi
    done <<< "$s"
}
http_get() {
    local rc
    dlcall -r int -n rc fl_http_get "string:$1" "string:$2" "string:$3"
    test "$rc" == int:0
}
