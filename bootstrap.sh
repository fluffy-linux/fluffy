#!/usr/bin/env bash
set -euo pipefail

# Usage: sudo FLUFFY=ROOT ./bootstrap.sh: the Fluffy root ROOT made
# ready, doing only what is not done yet.  FLUFFY has no default: unset,
# swbuild and ci/ mean the running system's own /sw, not some root.

DIR="$(dirname "$(realpath "$0")")"
# (Its fstabs read and written by libmount: common.sh.)
source "$DIR/common.sh"

if test $# -ne 0 || test -z "${FLUFFY:-}"
then
    echo "Usage: FLUFFY=ROOT $0" >&2
    exit 2
fi

if ! mountpoint -q "$FLUFFY"
then
    mount "$FLUFFY"
fi

mkdir -pv "$FLUFFY/sw/.build"
mkdir -pv "$FLUFFY/etc"
mkdir -pv "$FLUFFY/root"
chmod 0750 "$FLUFFY/root"
mkdir -pv "$FLUFFY/tmp"
chmod 1777 "$FLUFFY/tmp"
mkdir -pv "$FLUFFY/var/log"

# Mount points for the virtual kernel file systems, as LFS makes them
# ("Preparing Virtual Kernel File Systems").  The root has to bring them:
# the kernel mounts it read-only, its devtmpfs automount needs /dev, and
# /init mounts devtmpfs, proc, sysfs and /run on it as it is (systemd
# remounts it read-write later), so it cannot make them itself.
mkdir -pv "$FLUFFY"/{dev,proc,sys,run}

if test ! -f "$FLUFFY/etc/machine-id"
then
    tr -d '-' < /proc/sys/kernel/random/uuid > "$FLUFFY/etc/machine-id"
fi

if ! compgen -G "$FLUFFY/etc/systemd/network/*.network" >/dev/null
then
    mkdir -pv "$FLUFFY/etc/systemd/network"
    cat << "NET_EOF" > "$FLUFFY/etc/systemd/network/10-eth-dhcp.network"
[Match]
Name=en* eth*

[Network]
DHCP=yes

[DHCPv4]
UseDomains=true
NET_EOF
fi

# root_mnt FIELD: FIELD of the file system mounted on $FLUFFY, one line: the
# topmost mount there, the one $FLUFFY shows.  findmnt can list more than
# one: under a shared bind mount of a directory on itself (CI's /mnt/ci),
# a mount below it is listed twice, and an over-mounted $FLUFFY lists the
# hidden file system first.
root_mnt() {
    findmnt -f -d backward -M "$FLUFFY" -no "$1" 2>/dev/null || true
}

root_uuid="$(root_mnt UUID)"
root_fstype="$(root_mnt FSTYPE)"
root_fsroot="$(root_mnt FSROOT)"
root_src="$(root_mnt SOURCE)"
root_dev="${root_src%%\[*}"
if test -z "$root_uuid" && test -n "$root_dev" && test -b "$root_dev"
then
    root_uuid="$(blkid -s UUID -o value "$root_dev" 2>/dev/null || true)"
fi

if test ! -f "$FLUFFY/etc/fstab"
then
    if test -n "$root_uuid" && test -n "$root_fstype"
    then
        if test "$root_fstype" = "btrfs" && test -n "$root_fsroot" && test "$root_fsroot" != "/"
        then
            root_opts="subvol=${root_fsroot#/},defaults"
        else
            root_opts="defaults"
        fi
        table_new t "$FLUFFY/etc/fstab"
        call -n fs -r pointer mnt_new_fs
        call mnt_fs_set_source "$fs" "string:UUID=$root_uuid"
        call mnt_fs_set_target "$fs" string:/
        call mnt_fs_set_fstype "$fs" "string:$root_fstype"
        call mnt_fs_set_options "$fs" "string:$root_opts"
        call mnt_table_add_fs "$t" "$fs"
        dlcall mnt_unref_fs "$fs"
        table_save "$t" "$FLUFFY/etc/fstab"
        dlcall mnt_free_table "$t"
    fi
fi

# The lines the system mounts (system_fstab ROOT): the build's fstab
# without -passN builds, -passN dropped from the rest, and over them
# /etc/swbuild/fstab's, swbuild deploy's, one line per mount point: a
# deployed line takes its mount point's place, or comes after the rest
# (NOTES, "swbuild deploy").  Removing /etc/swbuild/fstab and running this
# again undoes a deploy.  A build root's alone: in a root swctl installs
# (no build fstab, no deployed lines), /etc/sw/fstab is swctl's, and this
# leaves it alone (NOTES, "The installer").  Interim, as is ci/gc.py's
# reading of rows.
system_fstab() {
    local t sys_t tgt sys_root="$1"
    local -a dep_order=()
    local -A dep_fs=() dep_done=()
    # sys_add FS: a copy of FS into sys_t, as a system mounts it: no
    # comment, -passN dropped from its options (its NEEDS).
    sys_add() {
        local fs opts
        call -n fs -r pointer mnt_copy_fs "$NULL" "$1"
        dlcall mnt_fs_set_comment "$fs" "$NULL"
        fs_str "$1" options opts
        call mnt_fs_set_options "$fs" "string:${opts//-pass+([0-9])/}"
        call mnt_table_add_fs "$sys_t" "$fs"
        dlcall mnt_unref_fs "$fs"
    }
    # sys_pass FS: whether FS is a -passN build's, which no system mounts.
    sys_pass() {
        local src
        fs_str "$1" source src
        [[ "${src##*/}" == *-pass+([0-9])-*.squashfs ]]
    }
    deployed_line() {
        ! sys_pass "$1" || return 0
        fs_str "$1" target tgt
        dep_fs["$tgt"]="$1"
        dep_order+=("$tgt")
    }
    build_line() {
        ! sys_pass "$1" || return 0
        fs_str "$1" target tgt
        if test -n "${dep_fs[$tgt]:-}"
        then
            sys_add "${dep_fs[$tgt]}"
            dep_done["$tgt"]=1
        else
            sys_add "$1"
        fi
    }
    mount_point() {
        fs_str "$1" target tgt
        mkdir -p "$sys_root$tgt"
    }
    table_new sys_t "$1/etc/sw/fstab"
    table_load t "$1/etc/swbuild/fstab"
    table_each "$t" deployed_line
    local t2
    table_load t2 "$1/sw/.build/fstab"
    table_each "$t2" build_line
    for tgt in "${dep_order[@]}"
    do
        test -n "${dep_done[$tgt]:-}" || sys_add "${dep_fs[$tgt]}"
    done
    table_save "$sys_t" "$1/etc/sw/fstab"
    # Their mount points, on the root: /init makes /sw a tree of its own
    # (sw/init.c), but an /init before it mounted the packages on the
    # read-only root's.
    table_each "$sys_t" mount_point
    dlcall mnt_free_table "$t"
    dlcall mnt_free_table "$t2"
    dlcall mnt_free_table "$sys_t"
}
if test -f "$FLUFFY/sw/.build/fstab" || test -f "$FLUFFY/etc/swbuild/fstab"
then
    system_fstab "$FLUFFY"
fi

# Its earlier place, /etc/fluffy/fstab, gone (no init reads it).
rm -f "$FLUFFY/etc/fluffy/fstab"
rmdir "$FLUFFY/etc/fluffy" 2> /dev/null || true

# Trust, the user's choice: the sources whose worlds swctl installs, each
# its key (/etc/sw/<source>.fstab.pub) and where its newest world is
# (/etc/sw/<source>.fstab.image).  Fluffy's, from the checkout, unless
# the root trusts a source already: bootstrap writes them, never a
# package (NOTES, "The installer").
if ! compgen -G "$FLUFFY/etc/sw/*.fstab.pub" > /dev/null
then
    mkdir -pv "$FLUFFY/etc/sw"
    cp -v "$DIR"/etc/sw/*.fstab.pub "$DIR"/etc/sw/*.fstab.image "$FLUFFY/etc/sw/"
fi

# /init: bin/init of the image the system mounts at /sw/init (an earlier
# build's init image may be beside it), installed only when it differs
# (CI runs this before every step that uses the root).
fstab_source init_img "$FLUFFY/etc/sw/fstab" /sw/init
if test -n "$init_img" && test -f "$FLUFFY$init_img"
then
    unsquashfs -cat "$FLUFFY$init_img" bin/init > "$FLUFFY/init.new"
    if cmp -s "$FLUFFY/init.new" "$FLUFFY/init"
    then
        rm -f "$FLUFFY/init.new"
    else
        chmod 0755 "$FLUFFY/init.new"
        mv -fv "$FLUFFY/init.new" "$FLUFFY/init"
    fi
fi

if test ! -f "$FLUFFY/etc/shadow"
then
    install -m 0600 /dev/null "$FLUFFY/etc/shadow"
else
    chmod 0600 "$FLUFFY/etc/shadow"
fi

# root is locked until a person sets its password; bootstrap never asks
# (a terminal on stdin does not mean a person is there: Buildkite runs
# commands in a pseudo-terminal), it only says how.  Run through the
# root's own /init, which mounts its packages (sw/init.c), under unshare:
# an /init older than its own mount namespace would mount in the host's.
if ! grep -q '^root:' "$FLUFFY/etc/shadow"
then
    echo "root:!:20000:0:99999:7:::" >> "$FLUFFY/etc/shadow"
fi
if ! test -v BUILDKITE &&
    ! awk -F: '$1 == "root" && $2 != "" && $2 != "!" && $2 != "*" { found=1 } END { exit !found }' "$FLUFFY/etc/shadow"
then
    echo "bootstrap: root has no password; once shadow is built, set one with: sudo unshare -m chroot $FLUFFY /init passwd root" >&2
fi

# /boot/grub/grub.cfg: the repository's, for the user's machine (its own
# UUIDs, PARTUUID and 4K console).  The boot test uses its own,
# boot/grub/grub-ci.cfg.  The grub.cfg it replaces is kept, as
# grub.cfg.old.  Not one swctl wrote (its first line says so): swctl
# writes it after every change from what it installed, the user's own
# settings in /etc/sw/grub.head and /etc/sw/cmdline.
if test -f "$DIR/boot/grub/grub.cfg" && ! cmp -s "$DIR/boot/grub/grub.cfg" "$FLUFFY/boot/grub/grub.cfg" &&
    ! head -n 1 "$FLUFFY/boot/grub/grub.cfg" 2> /dev/null | grep -q '^# generated by swctl'
then
    mkdir -pv "$FLUFFY/boot/grub"
    if test -f "$FLUFFY/boot/grub/grub.cfg"
    then
        cp -fv "$FLUFFY/boot/grub/grub.cfg" "$FLUFFY/boot/grub/grub.cfg.old"
    fi
    cp -fv "$DIR/boot/grub/grub.cfg" "$FLUFFY/boot/grub/grub.cfg"
fi
