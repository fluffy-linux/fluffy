#!/usr/bin/env bash
set -euo pipefail

# Usage: sudo FLUFFY=ROOT ./bootstrap.sh: the Fluffy root ROOT made
# ready, doing only what is not done yet.  FLUFFY has no default: unset,
# swbuild and ci/ mean the running system's own /sw, not some root.

DIR="$(dirname "$(realpath "$0")")"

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
        echo "UUID=$root_uuid / $root_fstype $root_opts 0 0" > "$FLUFFY/etc/fstab"
    fi
fi

# The lines the system mounts: the build's fstab without -passN builds,
# -passN dropped from the rest, and over them /etc/swbuild/fstab's, swbuild
# deploy's, one line per mount point: a deployed line takes its mount
# point's place, or comes after the rest (NOTES, "swbuild deploy").
# Removing /etc/swbuild/fstab and running this again undoes a deploy.
# A build root's alone: in a root swctl installs (no build fstab, no
# deployed lines), /etc/sw/fstab is swctl's, and this leaves it alone
# (NOTES, "The installer").  Interim, as are swbuild fetch's copy of this
# filter and ci/gc.py's reading of rows.
if test -f "$FLUFFY/sw/.build/fstab" || test -f "$FLUFFY/etc/swbuild/fstab"
then
    mkdir -pv "$FLUFFY/etc/sw"
    system_lines() {
        test ! -f "$1" ||
            sed -E '/^#/d; /^\/sw\/[^ ]*-pass[0-9]+-[^ ]*\.squashfs[[:space:]]/d; s/-pass[0-9]+//g' "$1"
    }
    system_lines "$FLUFFY/etc/swbuild/fstab" > "$FLUFFY/etc/sw/fstab.deployed"
    system_lines "$FLUFFY/sw/.build/fstab" |
        awk -v deployed="$FLUFFY/etc/sw/fstab.deployed" '
            BEGIN {
                while ((getline l < deployed) > 0) {
                    split(l, f, " ")
                    if (l != "") { line[f[2]] = l; mp[++n] = f[2] }
                }
            }
            NF { if ($2 in line) { print line[$2]; done[$2] = 1 } else print }
            END { for (i = 1; i <= n; i++) if (!(mp[i] in done)) print line[mp[i]] }' > "$FLUFFY/etc/sw/fstab"
    rm -f "$FLUFFY/etc/sw/fstab.deployed"
    # Their mount points, on the root: /init makes /sw a tree of its own
    # (sw/init.c), but an /init before it mounted the packages on the
    # read-only root's.
    while read -r _ mp _
    do
        test -z "$mp" || mkdir -p "$FLUFFY$mp"
    done < "$FLUFFY/etc/sw/fstab"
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
init_img="$(awk '$2 == "/sw/init" { print $1; exit }' "$FLUFFY/etc/sw/fstab" 2>/dev/null || true)"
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
if test "${BUILDKITE:-}" != true &&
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
