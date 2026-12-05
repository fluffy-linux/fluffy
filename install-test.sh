#!/usr/bin/env bash
# install-test.sh: swctl's MVP on a VM, from the world TAG of the
# registry: a bare image given what an installed system starts as (swctl
# upgrade: the world's kept packages and all they need) boots; a package
# kept by hand (swctl add vim), and with world added (swctl add world) it
# boots; with world removed again (swctl remove world) it boots, its
# /etc/sw/fstab what it was before world was added, vim still kept: add
# then remove is a no-op, what the user kept before kept still.  Each
# boot is boot-test.sh's: login: and systemd running.  Changes take effect
# at the next boot (the MVP): each step is made on the image, from here,
# and the image booted again.
#
# Usage: sudo ./install-test.sh [--out DIR] TAG
#
# Outputs, in DIR (default ./install-test): a directory per boot,
# 1-upgrade, 2-add-world and 3-remove-world, each boot-test.sh's, and
# the image, 1-upgrade/disk.img, kept after a failure.
#
# Environment: SIZE (the image's size, default 16G: world's images too),
# and boot-test.sh's (TIMEOUT, MEM, SMP...).
set -euo pipefail

die() { echo "install-test: $*" >&2; exit 1; }
say() { echo "install-test: $*" >&2; }
usage() { sed -n '/^# Usage:/,/^# Outputs/{/^# Outputs/q; s/^# \{0,1\}//; p}' "$0" >&2; exit 2; }

OUT="$PWD/install-test"
while test $# -gt 0
do
    case "$1" in
        --out) OUT="${2:?}"; shift 2 ;;
        -h|--help) usage ;;
        -*) usage ;;
        *) break ;;
    esac
done
test $# -eq 1 || usage
TAG="$1"
test "$(id -u)" = 0 || die "must run as root (sudo)"
REPO="$(dirname "$(realpath "$0")")"
OUT="$(realpath -m "$OUT")"
export SIZE="${SIZE:-16G}"
mkdir -p "$OUT"
IMG="$OUT/1-upgrade/disk.img"

# on_image [ARG...]: swctl ARGs run on the image's root, then bootstrap.sh
# there (for /init, if the root now mounts another init image); without
# ARGs, neither; then the root's /etc/sw/fstab printed.  In a mount
# namespace of their own, so nothing they mount reaches any other.
on_image() {
    unshare -m --propagation private bash -s "$REPO" "$IMG" "$@" << "EOF"
set -euo pipefail
repo="$1" img="$2"
shift 2
loop="$(losetup -f --show -P "$img")"
mnt="$(mktemp -d)"
trap 'mountpoint -q "$mnt" && umount "$mnt"; rmdir "$mnt"; losetup -d "$loop"' EXIT
udevadm settle 2> /dev/null || true
for _ in $(seq 50)
do
    test -b "${loop}p2" && break
    sleep 0.1
done
mount -o subvol=@ "${loop}p2" "$mnt"
if test $# -gt 0
then
    FLUFFY="$mnt" bash "$repo/swctl" "$@"
    # bootstrap.sh installs the checkout's grub.cfg, the user's machine's:
    # the test's own (boot-test.sh's) is kept.  (grub.cfg on an installed
    # system is swctl's, later: NOTES, "The road ahead".)
    cp "$mnt/boot/grub/grub.cfg" "$mnt/boot/grub/grub.cfg.test"
    (cd "$repo" && FLUFFY="$mnt" ./bootstrap.sh) > /dev/null
    mv -f "$mnt/boot/grub/grub.cfg.test" "$mnt/boot/grub/grub.cfg"
    rm -f "$mnt/boot/grub/grub.cfg.old"
fi
cat "$mnt/etc/sw/fstab"
EOF
}

say "1: swctl upgrade to $TAG, on a bare image"
"$REPO/boot-test.sh" --install "$TAG" --keep --out "$OUT/1-upgrade"
on_image > "$OUT/1-upgrade.fstab"

say "2: swctl add vim, then swctl add world"
on_image add vim > "$OUT/2-add-vim.fstab"
grep -q ' /sw/vim squashfs .*X-fluffy\.keep=user' "$OUT/2-add-vim.fstab" || die "vim isn't kept after swctl add vim"
on_image add world > "$OUT/2-add-world.fstab"
grep -q ' /sw/world squashfs .*X-fluffy\.keep=user' "$OUT/2-add-world.fstab" || die "world isn't kept after swctl add world"
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/2-add-world"

say "3: swctl remove world"
on_image remove world > "$OUT/3-remove-world.fstab"
# "swctl add world followed by swctl remove world needs to be safe": the
# system's lines what they were before, vim kept by hand still.
cmp -s "$OUT/2-add-vim.fstab" "$OUT/3-remove-world.fstab" ||
    die "/etc/sw/fstab after swctl remove world is not what it was before swctl add world (2-add-vim.fstab, 3-remove-world.fstab)"
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/3-remove-world"
say "PASS: upgrade ($(grep -vc '^#' "$OUT/1-upgrade.fstab") packages), add vim ($(grep -vc '^#' "$OUT/2-add-vim.fstab")), add world ($(grep -vc '^#' "$OUT/2-add-world.fstab")), remove world (vim kept), each booted"
