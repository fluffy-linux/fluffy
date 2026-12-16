# common.sh: the bash swbuild, swctl, bootstrap.sh and the tests source:
# logging, calls through ctypes.sh, sha256s, fstabs through libmount and
# the NEEDS walk on them (dfs, needs_closure), mounting images, /swmount, and
# the registry.  Each tool's package carries its own copy, beside the tool
# (see NOTES, "swctl and swbuild as packages"); in the checkout, the tools
# and scripts source this one.  For scripts under set -euo pipefail.  It
# sets extglob, which its own patterns need, and loads ctypes.sh from
# PATH, so it is sourced before sourcepath is turned off.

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

# mount_squashfs SRC TGT OPTIONS: SRC mounted on TGT by libmount
# with OPTIONS, fstab's (ro, nodev, X-mount.mkdir to make TGT, ...); with
# no mount command (a phase's /sw may have none; a minimal system has none).
mount_squashfs() {
    local cxt rc errno
    call -n cxt -r pointer mnt_new_context
    call mnt_context_set_source "$cxt" "string:$1"
    call mnt_context_set_target "$cxt" "string:$2"
    call mnt_context_set_fstype "$cxt" "string:squashfs"
    call mnt_context_set_options "$cxt" "string:$3"
    dlcall -r int -n rc mnt_context_mount "$cxt"
    if test "$rc" != "int:0"
    then
        dlcall -r int -n errno mnt_context_get_syscall_errno "$cxt"
        fatal "mount $1 on $2: libmount rc=${rc#int:} errno=${errno#int:}"
    fi
    dlcall mnt_free_context "$cxt"
}

sha256_xattr=user.fluffy.sha256 # a file's sha256, hashed once (never stale: files are renamed in, not rewritten)

# sha256_keep FILE SHA256: SHA256, just worked out from FILE, into its xattr.
sha256_keep() {
    local ret
    dlcall -r int -n ret setxattr "string:$1" "string:$sha256_xattr" "string:$2" ulong:${#2} int:0
}

# sha256_hash FILE VAR: FILE hashed into VAR, and into its xattr.
sha256_hash() {
    local -n __sh_out="$2"
    local __sh_sum
    __sh_sum="$(sha256sum "$1")"
    __sh_out="${__sh_sum%% *}"
    sha256_keep "$1" "$__sh_out"
}

# sha256_of FILE VAR: FILE's sha256 into VAR, from the xattr if it has one
# (its 64 hex digits, read into sha256_buf, 65 bytes made once, zeroed,
# its last byte never written: a string's end).
call -n sha256_buf -r pointer calloc ulong:1 ulong:65
sha256_of() {
    local -n __so_out="$2"
    local __so_len __so_val=""
    dlcall -r long -n __so_len getxattr "string:$1" "string:$sha256_xattr" "$sha256_buf" ulong:64
    if test "$__so_len" == "long:64"
    then
        dlcall -r string -n __so_val strstr "$sha256_buf" string:
        __so_val="${__so_val#string:}"
    fi
    if [[ "$__so_val" =~ ^[0-9a-f]{64}$ ]]
    then
        __so_out="$__so_val"
    else
        sha256_hash "$1" __so_out
    fi
}

# check_sha256 FILE SHA256: whether FILE exists and has that checksum.
check_sha256() {
    local actual
    if ! test -f "$1"
    then
        return 1
    fi
    sha256_of "$1" actual
    test "$actual" == "$2"
}

# table_errcb RET TABLE FILE LINE: libmount's parser error callback; a line
# it cannot parse is fatal (as ci/fluffyci/fstab.py's), not skipped.
table_errcb() {
    local -a __te_rc=(int:-22)
    log "${3#string:}: line ${4#int:}: libmount cannot parse it"
    pack "$1" __te_rc
}
callback -n table_errcb_ptr table_errcb int pointer string int

# table_new VAR: into VAR, a new libmount table, empty, comments kept.
table_new() {
    local -n __tn="$1"
    call -n __tn -r pointer mnt_new_table
    call mnt_table_set_parser_errcb "$__tn" "$table_errcb_ptr"
    dlcall mnt_table_enable_comments "$__tn" "int:1"
}

# table_load VAR FILE: into VAR, a new table of FILE's lines (table_new);
# fatal if there is no FILE.
table_load() {
    local -n __tl="$1"
    table_new __tl
    call mnt_table_parse_fstab "$__tl" "string:$2"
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

# get_fs_opt FS KEY VAR: into VAR, the line FS's option KEY, unquoted, by
# libmount (mnt_fs_get_option, as ci/fluffyci/fstab.py reads it); 1 without
# it.  libmount gives the value as its start in the options and its length,
# into get_fs_opt_out, a char * and a size_t side by side, made once (each
# call through ctypes.sh counts: this is called for line after line).
call -n get_fs_opt_out -r pointer malloc "ulong:16"
printf -v get_fs_opt_len 'pointer:0x%x' $(( ${get_fs_opt_out#pointer:} + 8 ))
get_fs_opt() {
    local -n __opt_out="$3"
    local __rc
    local -a __v=(pointer ulong) __s=(string)
    __opt_out=""
    dlcall -r int -n __rc mnt_fs_get_option "$1" "string:$2" "$get_fs_opt_out" "$get_fs_opt_len"
    if test "$__rc" == "int:0"
    then
        unpack "$get_fs_opt_out" __v
        # (A value of no length may have no pointer: it isn't read.)
        if test "${__v[1]}" != "ulong:0"
        then
            unpack "$get_fs_opt_out" __s
            __opt_out="${__s[0]#string:}"
            __opt_out="${__opt_out:0:${__v[1]#ulong:}}"
        fi
        if [[ "$__opt_out" == \"*\" ]]
        then
            __opt_out="${__opt_out:1:-1}"
        fi
    fi
    case "$__rc" in
        int:0) return 0 ;;
        int:1) return 1 ;;
        *) fatal "libmount could not read the option $2 of a line (${__rc#int:})" ;;
    esac
}

# table_names VAR TABLE: into the associative array VAR, by package, the
# line of TABLE whose image is the package's, of any VERSION; fatal on a
# second line of one package (as ci/fluffyci/fstab.py's by_package): which
# would be taken is no choice to make.
table_names() {
    local -n __tn="$1"
    __tn=()
    table_names_line() {
        local src pkg ver other
        fs_str "$1" source src
        if ! image_parts "$src" pkg ver
        then
            return 0
        fi
        if test -n "${__tn[$pkg]+x}"
        then
            fs_str "${__tn[$pkg]}" source other
            fatal "two lines of $pkg: $other and $src"
        fi
        __tn["$pkg"]="$1"
    }
    table_each "$2" table_names_line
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
# line mounted at TARGET (table_source); empty without one.
fstab_source() {
    local __t
    table_load __t "$2"
    table_source "$1" "$__t" "$3"
    dlcall mnt_free_table "$__t"
}

# fs_needs VAR FS [-f]: into the array VAR, the line FS's NEEDS
# (X-fluffy.needs), as named; with -f, as a system mounts them, each
# -passN NEED read as its final (mount_name).
fs_needs() {
    local -n __fn="$1"
    local __fn_v __fn_i
    __fn=()
    if ! get_fs_opt "$2" X-fluffy.needs __fn_v
    then
        return 0
    fi
    IFS=, read -ra __fn <<< "$__fn_v"
    # (Most lines NEED no -passN: theirs are read as they are.)
    if test "${3:-}" != "-f" || [[ "$__fn_v" != *-pass* ]]
    then
        return 0
    fi
    for __fn_i in "${!__fn[@]}"
    do
        mount_name "__fn[$__fn_i]" "${__fn[__fn_i]}"
    done
}

# fs_is_group FS: whether the line FS is a group's: its target a name, not
# a path.  A line that mounts /sw/NAME is a package's, ours, its image
# built from its recipe; a group (default, system) is the user's: it
# mounts nothing and has no image, and its members are its NEEDS
# (X-fluffy.needs).  The same fstab, two namespaces, so that "the users
# names can never step on ours or vice versa" (the user, 2026-12-12: the
# groups replaced keep marks).
fs_is_group() {
    local __fig_t
    fs_str "$1" target __fig_t
    [[ "$__fig_t" != /* ]]
}

# groups_of VAR TABLE: into the associative array VAR, each of TABLE's
# groups (fs_is_group) by name, its members (its NEEDS as named, space-
# separated).  The members of every group are the roots of what a system
# installs.  Fatal on a group named other than plainly, on two lines of
# one group, and on a line with a keep mark (X-fluffy.keep), which the
# groups replaced: an old fstab is a loud error, not a fallback.
groups_of() {
    local -n __go="$1"
    __go=()
    group_line() {
        local __gl_t __gl_v
        local -a __gl_n=()
        fs_str "$1" target __gl_t
        if get_fs_opt "$1" X-fluffy.keep __gl_v
        then
            fatal "the line of $__gl_t has a keep mark (X-fluffy.keep=$__gl_v): groups replaced keep marks"
        fi
        if ! fs_is_group "$1"
        then
            return 0
        fi
        require_plain_name "$__gl_t" "a group's name is no plain name: $__gl_t"
        if test -v "__go[$__gl_t]"
        then
            fatal "two lines of the group $__gl_t"
        fi
        fs_needs __gl_n "$1"
        __go["$__gl_t"]="${__gl_n[*]}"
    }
    table_each "$2" group_line
}

# table_add_group TABLE NAME MEMBER...: the line of the group NAME added
# to TABLE: "none NAME none", mounting nothing, its MEMBERs its NEEDS (a
# group with none has no line).
table_add_group() {
    local fs members
    if test $# -lt 3
    then
        return 0
    fi
    members="${*:3}"
    table_add fs "$1"
    call mnt_fs_set_source "$fs" "string:none"
    call mnt_fs_set_target "$fs" "string:$2"
    call mnt_fs_set_fstype "$fs" "string:none"
    fs_set_opt "$fs" X-fluffy.needs "\"${members// /,}\""
}

# needs_closure VAR LINES LINE_OF [-f] ROOT...: into VAR, ROOTs and all
# they NEED, transitively, by their lines (X-fluffy.needs), each after
# what it NEEDS, and into the associative array LINES, by name, each
# one's line.  LINE_OF NAME VAR, a function, puts NAME's line into VAR,
# or nothing: the walk asks for the lines it needs alone, so that a
# caller can look them up as it likes (swbuild, in table_names's array
# of a table's lines; swctl, in the world by libmount, a line at a time,
# not all of the world's).  The one
# walk of NEEDS: what a build mounts (swbuild's mount_pkgs), what goes on
# a disk (swbuild deploy) and what a system installs (swctl install_set).
# Without -f, NEEDS as their lines name them, a cycle fatal: a cross
# build's mounts, whose -passN images stand in for finals not built yet.
# With -f, as a system mounts them: a -passN NEED read as its final
# (libgcc NEEDS glibc-pass1, which is glibc there), and the cycles that
# makes passed over (glibc NEEDS libgcc).  Fatal on a name without a
# line, naming what NEEDS it.
needs_closure() {
    local -n __nc="$1" __nc_lines="$2"
    local __line_of="$3"
    shift 3
    local __final=""
    if test "${1:-}" == "-f"
    then
        __final=1
        shift
    fi
    local -A __by=()
    __nc_lines=()
    needs_step() {
        local __ns_fs="" __ns_d
        "$__line_of" "$1" __ns_fs
        if test -z "$__ns_fs"
        then
            fatal "no line of $1${__by[$1]:+, which ${__by[$1]} NEEDS}"
        fi
        __nc_lines["$1"]="$__ns_fs"
        fs_needs step_deps "$__ns_fs" ${__final:+-f}
        for __ns_d in "${step_deps[@]}"
        do
            if test -z "${__by[$__ns_d]:-}"
            then
                __by["$__ns_d"]="$1"
            fi
        done
    }
    if test -n "$__final"
    then
        dfs -s __nc needs_step "$@"
    else
        dfs __nc needs_step "$@"
    fi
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

# mount_fields VAR DIR FIELD...: into the associative array VAR, by name,
# findmnt's FIELDs (UUID, FSROOT...) of the file system DIR shows: the
# topmost mount there.  findmnt can list more than one: an over-mounted
# DIR lists the hidden file system first, and under a shared bind mount
# of a directory on itself (CI's /mnt/ci) a mount below it is listed
# twice.  Each empty without one.  One findmnt for every FIELD, as
# KEY="VALUE" pairs (-P): a process is dear under emulation.
mount_fields() {
    local -n __mf="$1"
    local __mf_cols __mf_out __mf_f
    __mf=()
    for __mf_f in "${@:3}"
    do
        __mf["$__mf_f"]=""
    done
    printf -v __mf_cols '%s,' "${@:3}"
    __mf_out="$(findmnt -f -d backward -n -P -o "${__mf_cols%,}" --target "$2" 2> /dev/null)" || __mf_out=""
    while [[ "$__mf_out" =~ ^\ *([A-Z_-]+)=\"([^\"]*)\"(.*)$ ]]
    do
        __mf["${BASH_REMATCH[1]}"]="${BASH_REMATCH[2]}"
        __mf_out="${BASH_REMATCH[3]}"
    done
}

# install_swmount ROOT IMAGE: ROOT's /swmount replaced by IMAGE's
# bin/swmount in one rename, when they differ.  /swmount is grub's
# init=/swmount: it runs before anything is mounted, so it must be a file
# on the root itself.  swctl calls this for a change, bootstrap.sh for a
# new root.  IMAGE is mounted in a mount namespace of a subshell's own.
install_swmount() {
    local tmp new="$1/swmount.new"
    tmp="$(mktemp -d)"
    if ! (
        call unshare "int:$(( CLONE_NEWNS ))"
        call mount string:none string:/ "$NULL" "ulong:$(( MS_REC | MS_PRIVATE ))" "$NULL"
        mount_squashfs "$2" "$tmp" ro
        cp "$tmp/bin/swmount" "$new"
    )
    then
        rmdir "$tmp"
        rm -f "$new"
        fatal "no bin/swmount from $2: $1/swmount left as it is"
    fi
    rmdir "$tmp"
    # (Compared by sha256sum, coreutils', which swctl NEEDS: cmp is
    # diffutils', which no package the system keeps needs.)
    if test -f "$1/swmount" && test "$(sha256sum < "$new")" == "$(sha256sum < "$1/swmount")"
    then
        rm -f "$new"
        return 0
    fi
    chmod 0755 "$new"
    mv -f "$new" "$1/swmount"
    log "$1/swmount replaced by ${2##*/}'s bin/swmount"
}

# swmount_lines SWMOUNT TABLE: TABLE's lines mounted by the swmount
# binary SWMOUNT (sw/swmount.c), with the boot's own mounting code, in
# this process's mount namespace, which the caller has made its own:
# swctl's check of a change's tree and each of swbuild's builds
# (mount_pkgs).  swmount reads /etc/sw/fstab and nothing else, so TABLE
# becomes that file in this namespace alone: an overlay on /etc whose
# upper layer is a tmpfs on /run, both taken away once swmount has
# mounted the tree.  Nothing is written to the root or the host.  Through
# the C library alone (a build's /sw may hold no mkdir); fatal unless
# swmount mounts them all.
swmount_lines() {
    local d
    call mount string:tmpfs string:/run string:tmpfs "ulong:$(( MS_NOSUID | MS_NODEV ))" string:mode=0755
    for d in /run/etc /run/etc/sw /run/work
    do
        call mkdir "string:$d" "int:$(( 8#755 ))"
    done
    call mnt_table_replace_file "$2" string:/run/etc/sw/fstab
    call mount string:overlay string:/etc string:overlay ulong:0 string:lowerdir=/etc,upperdir=/run/etc,workdir=/run/work
    if ! "$1"
    then
        fatal "$1 did not mount the packages (above)"
    fi
    call umount2 string:/etc int:0
    call umount2 string:/run int:0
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
    cc -O2 -Wall -Wextra -Werror "$dir/swctl.c" "$dir/libfluffy.c" -l:libmount.so.1 -lcrypto -o "$1.new"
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

# A package's image is /var/sw/PKG-VERSION.SHA256.squashfs, its sha256
# in its name (the user: "squashfs's contain their sha256sum in the
# filename": two builds of a version never share a file, and no line
# carries the sum apart from its file), made by image_path VAR PKG
# VERSION SHA256; mounted at /sw/NAME, NAME being PKG less any -passN
# (mount_name VAR PKG): a pass's image stands in for the package it
# comes before.  Images are in /var/sw everywhere: a system's (swctl's)
# and swbuild's store, which swbuild binds there.  /sw is only ever the
# mounted tree.
image_path() {
    printf -v "$1" '/var/sw/%s-%s.%s.squashfs' "$2" "$3" "$4"
}
mount_name() {
    printf -v "$1" '%s' "${2%-pass+([0-9])}"
}

# image_parts IMAGE PKGVAR VERVAR [SUMVAR]: IMAGE's package, version and
# sha256, image_path's inverse, in any directory: PKG-VERSION.SHA256.squashfs,
# VERSION after the last - (PKG-2x-1.0.<sum>.squashfs is PKG-2x's); 1
# if IMAGE is not so named.  image_sum VAR IMAGE: into VAR, its sha256 alone.
image_parts() {
    local -n __ip_pkg="$2" __ip_ver="$3"
    local __ip_base="${1##*/}" __ip_rest __ip_s
    # (By expansions, not a regular expression: this is called for every
    # line of every table read, and the expansions are three times faster.)
    __ip_rest="${__ip_base%.squashfs}"
    __ip_s="${__ip_rest##*.}"
    __ip_rest="${__ip_rest%.*}"
    if test "$__ip_rest.$__ip_s.squashfs" != "$__ip_base" ||
        test "${#__ip_s}" != 64 || [[ "$__ip_s" == *[!0-9a-f]* ]] ||
        ! [[ "$__ip_rest" == ?*-+([!-]) ]]
    then
        return 1
    fi
    __ip_pkg="${__ip_rest%-*}"
    __ip_ver="${__ip_rest##*-}"
    if test -n "${4:-}"
    then
        local -n __ip_sum="$4"
        __ip_sum="$__ip_s"
    fi
}
image_sum() {
    local __is_p __is_v
    image_parts "$2" __is_p __is_v "$1"
}

# fs_sum VAR FS: into VAR, the sha256 of the line FS's image (image_sum of
# its source); 1 if its source is no image so named.
fs_sum() {
    local __fsum_src
    fs_str "$2" source __fsum_src
    image_sum "$1" "$__fsum_src"
}

# fs_is_pass FS: whether the line FS is a -passN build's, its image
# PKG-passN-VERSION.SHA256.squashfs: a stage of the bootstrap, which no
# system mounts.
fs_is_pass() {
    local src pkg ver
    fs_str "$1" source src
    image_parts "$src" pkg ver && [[ "$pkg" == *-pass+([0-9]) ]]
}

# fs_set_opt FS KEY VALUE: the line FS's option KEY set to VALUE, as it is
# (quoted by the caller when it holds a comma), or added at the end if FS
# has none: libmount's own option setter, mnt_optstr_set_option, which
# takes the options as a char **, malloc'd: fs_set_opt_cell, made once.
call -n fs_set_opt_cell -r pointer malloc ulong:8
fs_set_opt() {
    local __fso_o __fso_str
    local -a __fso_at=()
    fs_str "$1" options __fso_o
    call -n __fso_str -r pointer strdup "string:$__fso_o"
    __fso_at=("$__fso_str")
    pack "$fs_set_opt_cell" __fso_at
    call mnt_optstr_set_option "$fs_set_opt_cell" "string:$2" "string:$3"
    unpack "$fs_set_opt_cell" __fso_at
    call mnt_fs_set_options "$1" "${__fso_at[0]}"
    dlcall free "${__fso_at[0]}"
}

# table_add_system VAR TABLE FS: into VAR, a copy of the line FS added to
# TABLE (table_add) as a system mounts it: each -passN NEED read as its
# final (mount_name: libgcc NEEDS glibc-pass1, which is glibc there), by
# libmount's own option setter.
table_add_system() {
    local -n __tas="$1"
    local __tas_v
    local -a __tas_needs=()
    table_add __tas "$2" "$3"
    fs_needs __tas_needs "$3" -f
    if ! (( ${#__tas_needs[@]} > 0 ))
    then
        return 0
    fi
    printf -v __tas_v '%s,' "${__tas_needs[@]}"
    fs_set_opt "$__tas" X-fluffy.needs "\"${__tas_v%,}\""
}

# system_fstab FILE GROUPS LINES: FILE written (table_save) as a
# system's /etc/sw/fstab, the selection (NOTES, "The installer"), by its
# one writer, swctl's install and swbuild deploy alike: headed
# system_header, then the groups' lines (table_add_group; GROUPS, an
# associative array, each group's members by its name), then the
# packages' (LINES, an associative array, each one's line by its name),
# each as a system mounts it (table_add_system), naming its image's file
# in /var/sw; groups and packages each by name.  So one selection is one
# text whoever wrote it, and swctl's check for a change that changes
# nothing (same_text) sees none on a root deploy made.
system_header="# generated by swctl - do not edit" # swctl alone changes it
system_fstab() {
    local -n groups_in="$2" lines_in="$3"
    local t name fs src
    table_new t
    call mnt_table_set_intro_comment "$t" "string:$system_header
"
    for name in $(printf '%s\n' "${!groups_in[@]}" | LC_ALL=C sort)
    do
        table_add_group "$t" "$name" ${groups_in[$name]}
    done
    for name in $(printf '%s\n' "${!lines_in[@]}" | LC_ALL=C sort)
    do
        table_add_system fs "$t" "${lines_in[$name]}"
        fs_str "${lines_in[$name]}" source src
        call mnt_fs_set_source "$fs" "string:/var/sw/${src##*/}"
    done
    table_save "$t" "$1"
    dlcall mnt_free_table "$t"
}

# root_of VAR DIR: into the associative array VAR, the root file system
# DIR shows (mount_fields): its uuid (from blkid when findmnt has none),
# partuuid, and subvol (its btrfs subvolume, empty at the top); 1 unless
# it is btrfs (the user: "fluffy ... is experimenting with the root volume
# always being btrfs"), as a build root on another file system is, which
# never boots.
root_of() {
    local -n __ro="$1"
    local __ro_src
    local -A __ro_f=()
    __ro=()
    mount_fields __ro_f "$2" FSTYPE UUID SOURCE PARTUUID FSROOT
    if test "${__ro_f[FSTYPE]}" != "btrfs"
    then
        return 1
    fi
    __ro[uuid]="${__ro_f[UUID]}"
    __ro_src="${__ro_f[SOURCE]%%\[*}"
    if test -z "${__ro[uuid]}" && test -b "$__ro_src"
    then
        __ro[uuid]="$(blkid -s UUID -o value "$__ro_src" 2> /dev/null || true)"
    fi
    __ro[partuuid]="${__ro_f[PARTUUID]}"
    __ro[subvol]="${__ro_f[FSROOT]#/}"
}

# grub.cfg's, the user's own: grub_head, put at its top as it is (video
# mode, fonts, a serial terminal, the default and the timeout; bootstrap.sh
# gives a root the checkout's), grub_cmdline, kernel
# options added to every entry (a serial console), and grub_tail, put at
# its end as it is (the user's own entries: another OS), and
# grub_entries, more entries for the system as it is, each line NAME
# OPTIONS (libvirt root=/dev/sda1: the kernel's last root= is the one it
# takes), after the first; each optional but the head.  Where swctl's snapshots are
# (snapshots), each booted by an entry of its own.
grub_head=/etc/sw/grub.head
grub_cmdline=/etc/sw/cmdline
grub_tail=/etc/sw/grub.tail
grub_entries=/etc/sw/grub.entries
snapshots=/.snapshots
# How many of swctl's snapshots are kept (swctl prunes the rest once a
# change is done) and offered in grub, newest first (NOTES: "the last
# five are offered in grub").
snapshots_kept=5

# A snapshot of swctl's is $snapshots/<UTC time>.swctl-WHAT, -N after it
# for the Nth taken in one second: snapshots_of VAR ROOT, into VAR, ROOT's,
# oldest first; snapshot_name VAR ROOT WHAT, into VAR, a new one's name,
# taken now; snapshot_title VAR NAME, into VAR, NAME said: "before swctl
# WHAT at TIME (N)", as a grub entry names it.
snapshots_of() {
    local -n __so="$1"
    __so=("$2$snapshots"/*.swctl-*)
    if ! test -e "${__so[0]}"
    then
        __so=()
    fi
}
snapshot_name() {
    local -n __sn="$1"
    local __sn_n
    __sn="$(date -u +%Y%m%dT%H%M%SZ).swctl-$3"
    for (( __sn_n = 2; ; __sn_n++ ))
    do
        if ! test -e "$2$snapshots/$__sn"
        then
            break
        fi
        __sn="${__sn%-[0-9]*}-$__sn_n"
    done
}
snapshot_title() {
    local -n __st="$1"
    local __st_when __st_what __st_n
    __st_when="${2%%.*}"
    __st_when="${__st_when:0:4}-${__st_when:4:2}-${__st_when:6:2} ${__st_when:9:2}:${__st_when:11:2}:${__st_when:13:2} UTC"
    __st_what="${2#*.swctl-}"
    __st_n="${__st_what##"${__st_what%-+([0-9])}"}"
    __st="before swctl ${__st_what%-+([0-9])} at $__st_when${__st_n:+ (${__st_n#-})}"
}

# grub_entry TITLE IMAGE PARTUUID SUBVOL OPTIONS: a menu entry booting the
# kernel straight from the linux image IMAGE (its path from the file
# system's top), by grub's loopback and squash4, with / the partition
# PARTUUID's subvolume SUBVOL (none: its top), mounted read-write by the
# kernel, init=/swmount (the root's: install_swmount), and OPTIONS.
# Nothing else mounts /: there is no /etc/fstab.
grub_entry() {
    local pkg ver
    if ! image_parts "$2" pkg ver
    then
        fatal "grub: $2 is no image named by its sha256"
    fi
    printf 'menuentry "%s" {\n    insmod loopback\n    insmod squash4\n    loopback loop0 %s\n    linux (loop0)/boot/vmlinuz-%s root=PARTUUID=%s%s init=/swmount rw%s\n}\n\n' \
        "$1" "$2" "$ver" "$3" "${4:+ rootflags=subvol=$4}" "${5:+ $5}"
}

# write_grub ROOT: ROOT's /boot/grub/grub.cfg written anew (a rename), so
# what grub boots is always what ROOT's /etc/sw/fstab mounts: swctl's
# after every change (user, 2026-12-06: "it writes grub after every
# change, with the ability to boot prior snapshots up to five back"), and
# bootstrap.sh's, through the root's own copy of this file (user: "swctl
# and our bootstrap share that").  grub_head; the root's file system found by
# its UUID; the first entry the root's subvolume with the kernel of
# /etc/sw/fstab's /sw/linux line, then one per snapshot of swctl's,
# newest first, each its own kernel from its own /var/sw and its own
# subvolume, with fluffy_snapshot=1 (swmount boots it over a tmpfs: it is
# read-only; the kernel hands an argument it doesn't know, a name=value
# with no dot, to init in its environment); grub_tail.  The root
# partition by its PARTUUID (the kernel boots with no initramfs, so no
# root=UUID=); a root without one (not GPT), or without a /sw/linux line,
# keeps the grub.cfg it has, said so.
write_grub() {
    local root="$1" top linux cfg="$1/boot/grub/grub.cfg" opts="" snap s src what pkg name more
    local -a snaps=()
    local -A r=()
    if ! root_of r "$root/"
    then
        log "grub: $root/ is no btrfs file system: $cfg left as it is"
        return 0
    fi
    if test -z "${r[partuuid]}" || test -z "${r[uuid]}"
    then
        log "grub: $root/ has no partition UUID or file system UUID: $cfg left as it is"
        return 0
    fi
    top="${r[subvol]:+/${r[subvol]}}"
    fstab_source linux "$root/etc/sw/fstab" /sw/linux
    if test -z "$linux"
    then
        log "grub: no /sw/linux in $root/etc/sw/fstab: $cfg left as it is"
        return 0
    fi
    # (The head's one source is bootstrap.sh's copy of the checkout's
    # boot/grub/grub.head: none is a loud error, before any image goes.)
    if ! test -f "$root$grub_head"
    then
        fatal "grub: no $root$grub_head (bootstrap.sh gives a root boot/grub/grub.head): $cfg left as it is"
    fi
    if test -f "$root$grub_cmdline"
    then
        opts="$(< "$root$grub_cmdline")"
    fi
    snapshots_of snaps "$root"
    mkdir -p "$root/boot/grub"
    {
        echo "# generated from /etc/sw/fstab (write_grub): edit $grub_head, $grub_cmdline, $grub_entries and $grub_tail, not this"
        cat "$root$grub_head"
        printf '\ninsmod btrfs\ninsmod part_gpt\nsearch --no-floppy --fs-uuid --set=root %s\n\n' "${r[uuid]}"
        if ! image_parts "$linux" pkg s
        then
            fatal "grub: $root/etc/sw/fstab's /sw/linux, $linux, is no image named by its sha256"
        fi
        grub_entry "Fluffy Linux $s" "$top$linux" "${r[partuuid]}" "${r[subvol]}" "$opts"
        if test -f "$root$grub_entries"
        then
            while read -r name more
            do
                if test -n "$name" && [[ "$name" != \#* ]]
                then
                    grub_entry "Fluffy Linux $s ($name)" "$top$linux" "${r[partuuid]}" "${r[subvol]}" "$opts${opts:+ }$more"
                fi
            done < "$root$grub_entries"
        fi
        # (The newest snapshots_kept alone: a change's own snapshot can be a
        # sixth, whose oldest the change then prunes.)
        for (( s = ${#snaps[@]} - 1; s >= 0 && s >= ${#snaps[@]} - snapshots_kept; s-- ))
        do
            snap="${snaps[s]##*/}"
            fstab_source src "${snaps[s]}/etc/sw/fstab" /sw/linux
            if test -z "$src"
            then
                continue
            fi
            snapshot_title what "$snap"
            grub_entry "Fluffy Linux, as $what" "$top${snapshots}/$snap$src" "${r[partuuid]}" \
                "${r[subvol]}${snapshots}/$snap" "${opts:+$opts }fluffy_snapshot=1"
        done
        if test -f "$root$grub_tail"
        then
            cat "$root$grub_tail"
        fi
    } > "$cfg.new"
    mv -f "$cfg.new" "$cfg"
}

# A world manifest's first line (ci/fluffyci/world.py writes it).
world_format="# fluffy-world 2"

# world_header TABLE VAR: into the associative array VAR, the header of
# the world manifest TABLE, libmount's intro comment ("# KEY VALUE" lines
# after its first), as ci/fluffyci/world.py reads it; 1 unless it is one
# of this format: a commit (SHA-1), a creation time (ISO 8601, UTC), a
# branch and a mode (cross or native), as world.py's verify checks it:
# swctl's, and ci/unkernel-seed's for its world's commit.
world_header() {
    local -n __wh="$2"
    local p ic line
    __wh=()
    dlcall -r pointer -n p mnt_table_get_intro_comment "$1"
    if test "$p" == "$NULL"
    then
        return 1
    fi
    dlcall -r string -n ic mnt_table_get_intro_comment "$1"
    {
        if ! IFS= read -r line || test "$line" != "$world_format"
        then
            return 1
        fi
        while IFS= read -r line
        do
            if ! [[ "$line" =~ ^\#\ ([a-z0-9-]+)\ (.*)$ ]]
            then
                continue
            fi
            __wh["${BASH_REMATCH[1]}"]="${BASH_REMATCH[2]}"
        done
    } <<< "${ic#string:}"
    [[ "${__wh[commit]:-}" =~ ^[0-9a-f]{40}$ ]] &&
        [[ "${__wh[created]:-}" =~ ^[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z$ ]] &&
        [[ "${__wh[mode]:-}" == @(cross|native) ]] &&
        test -n "${__wh[branch]:-}"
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

# The OCI registry images and worlds are fetched from, as HOST/REPOSITORY
# (ghcr.io/fluffy-linux/sw), read anonymously or, given a file holding a
# token, as its user: registry_use NAME [TOKEN-FILE].
reg_name="" reg_host="" reg_repo="" reg_v2="" reg_token_file="" reg_bearer=""
registry_use() {
    reg_name="$1" reg_token_file="${2:-}" reg_bearer=""
    reg_host="${1%%/*}" reg_repo="${1#*/}"
    reg_v2="https://$reg_host/v2/$reg_repo"
}

# The registry's HTTP is curl's, as ci/'s is (ci/fluffyci/registry.py's
# request: NOTES, "HTTP: curl, everywhere"), its policy written once:
# http_curl CONFIG ARG..., curl with ARGs and CONFIG, its config, read
# from stdin, where every header goes, a token among them, never on a
# command line (/proc) or in the environment.  A connection gets 30 s,
# and a transfer that moves nothing for a minute is cut (--speed-limit 1
# --speed-time 60): a stalled download never hangs an upgrade or a build.
# A request is tried http_tries times in all on any error but an HTTP
# answer (a connection refused, lost or stalled, a body cut short) and on
# HTTP 408, 429 and 5xx; any other answer, a 404, at once.  curl's own
# --retry tries the requests whose body is kept whole (http_retry); a
# blob's tries are reg_fetch's, each resuming where the last left off.
http_tries=6 # tries of a request in all, as ci/fluffyci/registry.py's TRIES
http_retry=(--retry "$(( http_tries - 1 ))" --retry-all-errors) # curl's tries of a request
http_curl() {
    printf '%s' "$1" | curl --config - --silent --show-error --location \
        --connect-timeout 30 --speed-limit 1 --speed-time 60 "${@:2}"
}

# reg_auth: a bearer token for pulling from the registry, once, as the
# token file's user or anonymously; 1 without one.
reg_auth() {
    if test -n "$reg_bearer"
    then
        return 0
    fi
    local out code
    local auth=""
    if test -n "$reg_token_file" && test -r "$reg_token_file"
    then
        auth="user = \"fluffy:$(< "$reg_token_file")\""$'\n'
    fi
    out="$(http_curl "$auth" "${http_retry[@]}" --write-out '\n%{http_code}' \
        --url "https://$reg_host/token?scope=repository:$reg_repo:pull&service=$reg_host")" || true
    code="${out##*$'\n'}"
    if test "$code" != 200
    then
        log "registry: no token from $reg_host (HTTP ${code:-000})"
        return 1
    fi
    if ! [[ "$out" =~ \"token\":\"([^\"]+)\" ]]
    then
        return 1
    fi
    reg_bearer="${BASH_REMATCH[1]}"
}

# reg_fetch VAR KIND REF FILE...: each REF of the registry's repository,
# of KIND, manifests (a tag or a digest) or blobs (sha256:SUM), fetched
# into its FILE, every transfer started at once (curl's parallel
# transfers, up to 300: one big image is the wait, and must not queue
# behind small ones), with the bearer token (reg_auth), got again once if
# the registry answers 401 (it has expired); into the associative array
# VAR, by FILE, the HTTP status of each, 000 for none (curl failed every
# try), and into reg_bytes the bytes read.  A manifest, an image's or an
# index's, is each answer's body, whatever its status, tried by curl
# (http_retry).  A blob is kept only whole (--fail: no body but a 2xx's)
# and tried here, each try resuming where FILE ends (--continue-at -;
# curl's 33, a server that won't, starts it again), so that a big image
# cut short is not fetched again from its first byte.  1 without a token.
reg_bytes=0
reg_manifest_types="application/vnd.oci.image.manifest.v1+json, application/vnd.oci.image.index.v1+json" # a manifest is either
reg_fetch() {
    local -n codes_out="$1"
    local kind="$2" tries=0 renewed="" renew wait code rc bytes file get config n
    local -A todo=()
    local -a how=("${http_retry[@]}")
    case "$kind" in
        manifests) how+=(--header "Accept: $reg_manifest_types") ;;
        blobs) how=(--fail --continue-at -) ;;
        *) fatal "reg_fetch: no such kind: $kind" ;;
    esac
    shift 2
    while (( $# > 0 ))
    do
        todo["$2"]="$1"
        shift 2
    done
    codes_out=() reg_bytes=0
    while (( ${#todo[@]} > 0 ))
    do
        if ! reg_auth
        then
            return 1
        fi
        tries=$(( tries + 1 ))
        config="header = \"Authorization: Bearer $reg_bearer\""$'\n'
        for file in "${!todo[@]}"
        do
            printf -v get 'url = "%s/%s/%s"\noutput = "%s"\n' "$reg_v2" "$kind" "${todo[$file]}" "$file"
            config+="$get"
        done
        n="${#todo[@]}"
        if (( n > 300 ))
        then
            n=300
        fi
        renew="" wait=""
        while read -r code rc bytes file
        do
            reg_bytes=$(( reg_bytes + bytes ))
            # (An answer whose body curl didn't take whole is none.)
            if test "$rc" != 0 && (( 10#$code < 400 ))
            then
                code=000
            fi
            codes_out["$file"]="$code"
            if test "$code" == 401 && test -z "$renewed"
            then
                renew=1
            elif test "$kind" == blobs && (( tries < http_tries )) && [[ "$code" == @(000|408|429|5??) ]]
            then
                if test "$rc" == 33
                then
                    rm -f -- "$file"
                fi
                log "registry: GET $kind/${todo[$file]}: curl $rc, HTTP $code: again in $(( 1 << tries )) s, from byte $(stat -c %s -- "$file" 2> /dev/null || echo 0)"
                wait=1
            else
                unset 'todo[$file]'
            fi
        done < <(http_curl "$config" "${how[@]}" --parallel --parallel-max "$n" \
            --write-out '%{http_code} %{exitcode} %{size_download} %{filename_effective}\n')
        if test -n "$renew"
        then
            reg_bearer="" renewed=1
        fi
        if test -n "$wait"
        then
            sleep "$(( 1 << tries ))"
        fi
    done
}

# reg_manifest TAG VAR: into VAR, the tag's manifest; 0 found, 1 not
# there, 2 on failure.  A tag naming an OCI image index (a world joined
# for every platform CI builds, as a multi-architecture container image
# is: ci/promote.py --join) gives the manifest of this system's platform's
# world, the one its entry's platform names, fetched by its digest; 1 when
# the index names none.  The kernel decides (the user, 2026-12-15:
# "Kernel deciding sounds nice"): on Unkernel's kernel, whose release
# names it (uname -r ending -unkernel, or -unkernel+: sw/config-7.3.8-
# unkernel), Unkernel's world, linux/arm64 with the variant unkernel;
# else the machine's, linux/amd64 for HOSTTYPE x86_64 and linux/arm64,
# with no variant, for aarch64.  So swctl working on a root (FLUFFY) takes
# the platform of the kernel it runs on, not the root's: a root made for
# another (ci/unkernel-seed's) names its platform's own tag.  The index is
# read entry by entry, each a JSON object of objects (its platform)
# within its array; the world chosen is signed (swctl checks it), the
# index isn't.
reg_manifest() {
    local out file code rest entry platform variant="" release digest=""
    local -n __manifest_out="$2"
    local -A codes=()
    file="$(mktemp)"
    if ! reg_fetch codes manifests "$1" "$file"
    then
        rm -f -- "$file"
        log "registry: no registry token"
        return 2
    fi
    out="$(< "$file")"
    rm -f -- "$file"
    code="${codes[$file]}"
    case "$code" in
        200) ;;
        404) return 1 ;;
        *) log "registry: GET manifest $1: HTTP $code"; return 2 ;;
    esac
    if ! [[ "$out" =~ \"mediaType\"[[:space:]]*:[[:space:]]*\"application/vnd\.oci\.image\.index\.v1\+json\" ]]
    then
        __manifest_out="$out"
        return 0
    fi
    # (By its digest, the manifest is one: an index naming an index isn't
    # a world's.)
    if [[ "$1" == sha256:* ]]
    then
        log "registry: $1 is an index, not a world's manifest"
        return 2
    fi
    case "$HOSTTYPE" in
        x86_64) platform=amd64 ;;
        aarch64) platform=arm64 ;;
        *) log "registry: no world is built for $HOSTTYPE"; return 1 ;;
    esac
    release="$(uname -r)"
    if [[ "$release" == *-unkernel?(+) ]]
    then
        variant=unkernel
    fi
    rest="${out#*\"manifests\"*\[}"
    while [[ "$rest" =~ ^[[:space:],]*(\{([^{}]|\{[^{}]*\})*\}) ]]
    do
        entry="${BASH_REMATCH[1]}"
        rest="${rest#*"$entry"}"
        if [[ "$entry" =~ \"architecture\"[[:space:]]*:[[:space:]]*\"$platform\" ]] &&
            [[ "$entry" =~ \"os\"[[:space:]]*:[[:space:]]*\"linux\" ]] &&
            entry_variant "$entry" "$variant" &&
            [[ "$entry" =~ \"digest\"[[:space:]]*:[[:space:]]*\"(sha256:[0-9a-f]{64})\" ]]
        then
            digest="${BASH_REMATCH[1]}"
            break
        fi
    done
    if test -z "$digest"
    then
        log "registry: $1 names no world of linux/$platform${variant:+/$variant} (kernel $release)"
        return 1
    fi
    reg_manifest "$digest" "$2"
}

# entry_variant ENTRY VARIANT: 0 when the index entry ENTRY's platform
# has the variant VARIANT, or, VARIANT empty, none.
entry_variant() {
    if [[ "$1" =~ \"variant\"[[:space:]]*:[[:space:]]*\"([^\"]*)\" ]]
    then
        test "${BASH_REMATCH[1]}" == "$2"
    else
        test -z "$2"
    fi
}

# reg_image_digests VAR DIR TAG...: into the associative array VAR, by
# tag, the image each TAG names (its manifest's one layer), the tags not
# there left out, all looked up at once (reg_fetch, their manifests
# written into DIR, an empty directory, and removed); fatal on any other
# answer.
reg_image_digests() {
    local -n __rid="$1"
    local dir="$2" tag file m n=0
    local -a tags=() get=()
    local -A codes=()
    shift 2
    for tag
    do
        get+=("$tag" "$dir/$n")
        tags[n]="$tag" n=$(( n + 1 ))
    done
    if ! reg_fetch codes manifests "${get[@]}"
    then
        fatal "registry: no registry token"
    fi
    for (( n = 0; n < ${#tags[@]}; n++ ))
    do
        tag="${tags[n]}" file="$dir/$n"
        case "${codes[$file]}" in
            200)
                m="$(< "$file")"
                m="${m#*\"layers\"}"
                if ! [[ "$m" =~ \"digest\":\"sha256:([0-9a-f]{64})\" ]]
                then
                    fatal "registry: $tag has no layer"
                fi
                __rid["$tag"]="${BASH_REMATCH[1]}"
                ;;
            404) ;;
            *) fatal "registry: GET manifest $tag: HTTP ${codes[$file]}" ;;
        esac
        rm -f -- "$file"
    done
}

# reg_layer MANIFEST MEDIATYPE VAR: into VAR, the checksum of MANIFEST's
# (reg_manifest's text) layer of MEDIATYPE (a world manifest's fstab or
# signature); 1 without one.
reg_layer() {
    local -n __layer_out="$3"
    if ! [[ "$1" =~ \"mediaType\":\"${2//./\\.}\",\"digest\":\"sha256:([0-9a-f]{64})\" ]]
    then
        return 1
    fi
    __layer_out="${BASH_REMATCH[1]}"
}

# reg_get FILE SHA256...: each FILE, unless here, fetched by its SHA256
# (reg_fetch's blobs, all at once), each checked and given its xattr;
# fatal on any that fails or isn't its image.
reg_get() {
    local -A want=() codes=()
    local -a get=()
    while (( $# > 0 ))
    do
        if ! check_sha256 "$1" "$2"
        then
            want["$1.new"]="$2"
            get+=("sha256:$2" "$1.new")
            rm -f -- "$1.new"
        fi
        shift 2
    done
    if ! (( ${#want[@]} > 0 ))
    then
        return 0
    fi
    local file start="${EPOCHREALTIME/./}"
    if ! reg_fetch codes blobs "${get[@]}"
    then
        fatal "registry: no registry token"
    fi
    log "registry: ${#want[@]} images, $(( reg_bytes >> 20 )) MiB, in $(( (${EPOCHREALTIME/./} - start) / 1000 )) ms"
    local sum
    local -a good=()
    while read -r sum file
    do
        if test "$sum" == "${want[$file]:-}"
        then
            good+=("$file")
        fi
    done < <(for file in "${!want[@]}"
        do
            if test -f "$file"
            then
                printf '%s\0' "$file"
            fi
        done | xargs -0 -r -n 1 -P "$(nproc)" sha256sum)
    # On disk (syncfs) before each is trusted, its sum in its xattr and
    # its name its own: a power cut must not leave a short image marked
    # as checked.
    if (( ${#good[@]} > 0 ))
    then
        sync -f -- "${good[@]}"
    fi
    for file in "${good[@]}"
    do
        sha256_keep "$file" "${want[$file]}"
        mv -f "$file" "${file%.new}"
        unset 'want[$file]'
    done
    local -a bad=("${!want[@]}")
    if (( ${#bad[@]} > 0 ))
    then
        rm -f "${bad[@]}"
        fatal "registry: could not fetch ${bad[*]%.new} from $reg_name"
    fi
}
