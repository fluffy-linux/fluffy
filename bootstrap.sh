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

# /etc/fstab: the root's own line, the file system FLUFFY shows (root_of:
# btrfs, its subvolume), for systemd to remount it read-write.  A root on
# another file system (a build root on a CI runner's disk) never boots,
# and gets none.
declare -A r=()
if test ! -f "$FLUFFY/etc/fstab" && root_of r "$FLUFFY" && test -n "${r[uuid]}"
then
    table_new t
    table_add fs "$t"
    call mnt_fs_set_source "$fs" "string:UUID=${r[uuid]}"
    call mnt_fs_set_target "$fs" string:/
    call mnt_fs_set_fstype "$fs" string:btrfs
    call mnt_fs_set_options "$fs" "string:${r[subvol]:+subvol=${r[subvol]},}defaults"
    table_save "$t" "$FLUFFY/etc/fstab"
    dlcall mnt_free_table "$t"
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
    local t sys_t tgt fs
    local -a dep_order=()
    local -A dep_fs=() dep_done=()
    # (No -passN build's line: fs_is_pass; each as a system mounts it:
    # table_add_system.)
    deployed_line() {
        if fs_is_pass "$1"
        then
            return 0
        fi
        fs_str "$1" target tgt
        dep_fs["$tgt"]="$1"
        dep_order+=("$tgt")
    }
    build_line() {
        local fs
        if fs_is_pass "$1"
        then
            return 0
        fi
        fs_str "$1" target tgt
        if test -n "${dep_fs[$tgt]:-}"
        then
            table_add_system fs "$sys_t" "${dep_fs[$tgt]}"
            dep_done["$tgt"]=1
        else
            table_add_system fs "$sys_t" "$1"
        fi
    }
    table_new sys_t
    # (Either fstab may be missing: no deploy, or nothing built here.)
    if test -f "$1/etc/swbuild/fstab"
    then
        table_load t "$1/etc/swbuild/fstab"
    else
        table_new t
    fi
    table_each "$t" deployed_line
    local t2
    if test -f "$1/sw/.build/fstab"
    then
        table_load t2 "$1/sw/.build/fstab"
    else
        table_new t2
    fi
    table_each "$t2" build_line
    for tgt in "${dep_order[@]}"
    do
        if test -z "${dep_done[$tgt]:-}"
        then
            table_add_system fs "$sys_t" "${dep_fs[$tgt]}"
        fi
    done
    table_save "$sys_t" "$1/etc/sw/fstab"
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
init_img=""
if test -f "$FLUFFY/etc/sw/fstab"
then
    fstab_source init_img "$FLUFFY/etc/sw/fstab" /sw/init
fi
if test -n "$init_img" && test -f "$FLUFFY$init_img"
then
    install_init "$FLUFFY" "$FLUFFY$init_img"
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

# /boot/grub/grub.cfg: write_grub's (common.sh), as swctl writes it after
# every change, run inside the root with the root's own copy (its swctl
# package's), through its /init (above): the user's "swctl and our
# bootstrap share that".  Its settings are the root's own
# /etc/sw/grub.head, cmdline, grub.entries and grub.tail; a root without
# them is given the checkout's boot/grub/grub.head and grub.entries (the
# user's machine's: a 4K console, a libvirt entry).  Only for a root that
# boots, one with grub installed (its /boot/grub/i386-pc or x86_64-efi,
# grub-install's) and swctl: a CI step's build root never boots, and is
# bootstrapped before its step fetches the images its fstab names, which
# its /init would refuse (build 257); the boot test writes its image's
# after installing grub.
mkdir -p "$FLUFFY/etc/sw"
for f in grub.head grub.entries
do
    if ! test -e "$FLUFFY/etc/sw/$f"
    then
        cp -v "$DIR/boot/grub/$f" "$FLUFFY/etc/sw/$f"
    fi
done
swctl_img=""
if test -f "$FLUFFY/etc/sw/fstab"
then
    fstab_source swctl_img "$FLUFFY/etc/sw/fstab" /sw/swctl
fi
if test -n "$swctl_img" && { test -d "$FLUFFY/boot/grub/i386-pc" || test -d "$FLUFFY/boot/grub/x86_64-efi"; }
then
    unshare -m chroot "$FLUFFY" /init /sw/bash/bin/bash -c \
        'source /sw/swctl/bin/common.sh && write_grub ""'
fi
