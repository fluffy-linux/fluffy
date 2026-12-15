#!/usr/bin/env bash
set -euo pipefail

# Usage: sudo FLUFFY=ROOT ./bootstrap.sh: the Fluffy root ROOT made
# ready, doing only what is not done yet.  FLUFFY has no default:
# bootstrap.sh never works on the running system.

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

mkdir -pv "$FLUFFY/sw" "$FLUFFY/var/sw"
mkdir -pv "$FLUFFY/etc"
mkdir -pv "$FLUFFY/root"
chmod 0750 "$FLUFFY/root"
mkdir -pv "$FLUFFY/tmp"
chmod 1777 "$FLUFFY/tmp"
mkdir -pv "$FLUFFY/var/log"

# Mount points for the virtual kernel file systems, as LFS makes them
# ("Preparing Virtual Kernel File Systems").  The root has to bring them:
# the kernel's devtmpfs automount needs /dev, and a snapshot booted from
# grub is read-only under its overlay, where nitro (/run) and
# core-services' SYS/setup (/proc, /sys) mount too.
mkdir -pv "$FLUFFY"/{dev,proc,sys,run}

# No machine-id: core-services' SYS/setup makes it, its one place, at the
# root's first boot (the user, 2026-12-15: "there should be one place for
# it and setup makes the most sense"), so that a root copied before it
# boots (Unkernel's seed, in every browser) gives each machine its own.

# No /etc/fstab: the kernel mounts / read-write, by grub's root= and
# rootflags= (write_grub), and swmount mounts the packages from
# /etc/sw/fstab.  A new root's /etc/sw/fstab and the images in /var/sw
# are swctl's (an install) or swbuild deploy's (the boot test's image);
# a build root has none.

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

# /swmount, grub's init: the bin/swmount of the image /etc/sw/fstab
# mounts at /sw/swmount (common.sh's install_swmount), when they differ.
swmount_img=""
if test -f "$FLUFFY/etc/sw/fstab"
then
    fstab_source swmount_img "$FLUFFY/etc/sw/fstab" /sw/swmount
fi
if test -n "$swmount_img"
then
    install_swmount "$FLUFFY" "$FLUFFY$swmount_img"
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
# root's own /swmount, which mounts its packages (sw/swmount.c), under
# unshare: swmount mounts in its caller's mount namespace, which would be
# the host's; the host's /dev bound there first (swmount's loop devices,
# passwd's terminal), as swmount mounts none.
if ! grep -q '^root:' "$FLUFFY/etc/shadow"
then
    echo "root:!:20000:0:99999:7:::" >> "$FLUFFY/etc/shadow"
fi
if ! test -v BUILDKITE && test -x "$FLUFFY/swmount" &&
    ! awk -F: '$1 == "root" && $2 != "" && $2 != "!" && $2 != "*" { found=1 } END { exit !found }' "$FLUFFY/etc/shadow"
then
    echo "bootstrap: root has no password; set one with: sudo unshare -m sh -c 'mount --rbind /dev $FLUFFY/dev && chroot $FLUFFY /swmount passwd root'" >&2
fi

# /boot/grub/grub.cfg: write_grub's (common.sh), as swctl writes it after
# every change: the user's "swctl and our bootstrap share that".  Its
# settings are the root's own /etc/sw/grub.head, cmdline, grub.entries
# and grub.tail; a root without them is given the checkout's
# boot/grub/grub.head and grub.entries (the user's machine's: a 4K
# console, a libvirt entry).  Only for a root that boots, one with grub
# installed (its /boot/grub/i386-pc, x86_64-efi or arm64-efi,
# grub-install's): the boot test runs this again once it has installed
# grub.  (write_grub
# itself leaves a root alone that isn't btrfs on a GPT partition: a CI
# build root.)
mkdir -p "$FLUFFY/etc/sw"
for f in grub.head grub.entries
do
    if ! test -e "$FLUFFY/etc/sw/$f"
    then
        cp -v "$DIR/boot/grub/$f" "$FLUFFY/etc/sw/$f"
    fi
done
if test -d "$FLUFFY/boot/grub/i386-pc" || test -d "$FLUFFY/boot/grub/x86_64-efi" || test -d "$FLUFFY/boot/grub/arm64-efi"
then
    write_grub "$FLUFFY"
fi
