#!/usr/bin/env bash
# install-test.sh: swctl's MVP on a VM, from the world TAG of the
# registry: a bare image given what an installed system starts as (swctl
# upgrade: the world's kept packages and all they need) boots; a package
# kept by hand (swctl add vim), and with world added (swctl add world) it
# boots; with world removed again (swctl remove world) it boots, its
# /etc/sw/fstab what it was before world was added, vim still kept: add
# then remove is a no-op, what the user kept before kept still.  Each
# boot is boot-test.sh's: login: and systemd running.  These steps are
# made on the image, from here, and the image booted again, taking effect
# at the boot.  Then on the running system (boot-test.sh --guest), with
# swctl's own tools kept: swctl add world and swctl remove world, each
# taking effect at once (a new /sw tree, systemd re-executed from it), the
# system still running, and its /etc/sw/fstab what it was; a read-only
# snapshot of / before each change, five kept; swctl status naming the
# services started before a change until they restart; then swctl
# clean, world's images deleted and every line's kept, the snapshot's
# own kept; undo and redo.  Last, the image booted from the grub.cfg swctl
# wrote, grub's default the newest snapshot: its own kernel and init, on
# an overlay of it.
#
# Usage: sudo ./install-test.sh [--out DIR] TAG
#
# Outputs, in DIR (default ./install-test): a directory per boot,
# 1-upgrade, 2-add-world, 3-remove-world and 4-live, each boot-test.sh's
# (4-live's guest.log the guest's own checks), each step's /etc/sw/fstab
# (N-STEP.fstab), the guest's script (4-guest.sh), and the image,
# 1-upgrade/disk.img, kept after a failure.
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
# The output belongs to whoever ran sudo, however this ends (on CI, the
# agent, which uploads it and must be able to clean its checkout: root's
# files left there fail the next job's checkout on that agent).
give_back() {
    if test -n "${SUDO_UID:-}" && test -n "${SUDO_GID:-}"
    then
        chown -R "$SUDO_UID:$SUDO_GID" "$OUT" 2> /dev/null || true
    fi
}
trap give_back EXIT

# on_image [--copy-swctl] [ARG...]: swctl ARGs run on the image's root,
# then bootstrap.sh there (for /init, if the root now mounts another init
# image); without ARGs, neither; then the root's /etc/sw/fstab printed.
# With --copy-swctl, first the checkout's swctl and common.sh copied into
# the root's /var/lib/install-test, for the guest to run (swctl is no
# package yet), and the boot test's terminal and console (grub-ci.cfg's)
# made the root's /etc/sw/grub.head and /etc/sw/cmdline, for the
# grub.cfg swctl writes on the running system.  In a mount namespace of
# their own, so nothing they mount reaches any other.
on_image() {
    unshare -m --propagation private bash -s "$REPO" "$IMG" "$@" << "EOF"
set -euo pipefail
repo="$1" img="$2" copy=""
shift 2
test "${1:-}" != --copy-swctl || { copy=1; shift; }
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
if test -n "$copy"
then
    mkdir -p "$mnt/var/lib/install-test"
    install -m 0755 "$repo/swctl" "$mnt/var/lib/install-test/swctl"
    install -m 0644 "$repo/common.sh" "$mnt/var/lib/install-test/common.sh"
    grep -E '^(set |serial |terminal_)' "$repo/boot/grub/grub-ci.cfg" > "$mnt/etc/sw/grub.head"
    sed -n 's/.* init=\/init ro //p' "$repo/boot/grub/grub-ci.cfg" > "$mnt/etc/sw/cmdline"
fi
if test $# -gt 0
then
    # The test's own grub.cfg (boot-test.sh's, its serial console) kept
    # across both: swctl writes the root's from its /etc/sw/grub.head and
    # cmdline, which phase 4 gives it only for the running system, and
    # bootstrap.sh installs the checkout's, the user's machine's.  Kept
    # from before swctl, which writes it.
    cp "$mnt/boot/grub/grub.cfg" "$mnt/boot/grub/grub.cfg.test"
    FLUFFY="$mnt" bash "$repo/swctl" "$@"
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

say "4: on the running system, swctl add world, then swctl remove world"
# swctl's own tools kept, as swctl's package will NEED them once it is
# one (the least set has no coreutils, curl or ctypes.sh), and swctl in
# the image; world's images are in its /var/sw since step 2.
on_image --copy-swctl add coreutils ctypes-sh curl findutils gawk signify > "$OUT/4-tools.fstab"
# The guest's script (boot-test.sh --guest; itself a service, so in a
# namespace of its own): each change takes effect at once (swctl's
# sw_switch) in PID 1's /sw (read through /proc/1/root), and for a
# service started after it (systemd-run), while journald, started at
# boot, keeps the tree it found (sw/init's drop-ins); PID 1 re-executed
# from the new tree; the system running.  Builtins, coreutils, findmnt
# and systemd's tools alone (what the kept set has).
cat > "$OUT/4-guest.sh" << "EOF"
#!/sw/bash/bin/bash
set -u
swctl=/var/lib/install-test/swctl
sw=/proc/1/root/sw
fail() { echo "FAIL: $*"; exit 1; }
packages() { local d=("$sw"/*); echo "${#d[@]}"; }
# PID 1 on an attached tree: a detached tree's paths show relative to it.
pid1_new() { test "$(readlink /proc/1/exe)" = /sw/systemd/lib/systemd/systemd; }
own_ns() { ! [[ /proc/$1/ns/mnt -ef /proc/1/ns/mnt ]]; }
running() { local s; s="$(systemctl is-system-running)"; test "$s" = running || fail "the system is $s $1"; }
# new_sees PATH: whether a service started now sees PATH.
new_sees() { systemd-run --quiet --wait --collect /sw/bash/bin/bash -c "test -e $1"; }
journald="$(systemctl show -p MainPID --value systemd-journald.service)"
own_ns "$journald" || fail "journald (a service) is in PID 1's namespace"
own_ns "$(systemctl show -p MainPID --value serial-getty@ttyS0.service)" && fail "the getty is not in PID 1's namespace"
# A login as the getty makes one (sw-login, its login program), from PID
# 1's namespace, its login a stand-in found first in PATH: a shell that
# runs what it is sent.  Its namespace its own, a plain copy: mounts both
# ways, before and after a switch; its /sw the tree it logged in on.
mkdir -p /run/install-test /mnt/session-1 /mnt/system-1 /mnt/session-2 /mnt/system-2
mkfifo /run/install-test/session
printf '#!/sw/bash/bin/bash\nexec 3<> /run/install-test/session\nwhile read -r c <&3; do eval "$c"; done\n' > /run/install-test/login
chmod 755 /run/install-test/login
nsenter -t 1 -m env PATH="/run/install-test:/sw/*/bin" /sw/init/bin/sw-login -- root &
session=$!
sleep 1
in_session() { echo "$1" > /run/install-test/session; sleep 0.5; }
mounted_in() { local mp; while read -r _ _ _ _ mp _; do test "$mp" != "$2" || return 0; done < "/proc/$1/mountinfo"; return 1; }
own_ns "$session" || fail "the login is in PID 1's namespace"
in_session "mount -t tmpfs session-1 /mnt/session-1"
mounted_in 1 /mnt/session-1 || fail "the login's mount didn't reach PID 1"
nsenter -t 1 -m mount -t tmpfs system-1 /mnt/system-1
mounted_in "$session" /mnt/system-1 || fail "PID 1's mount didn't reach the login"
before="$(packages)"
test ! -e "$sw/gcc" || fail "gcc is installed before swctl add world"
"$swctl" add world || fail "swctl add world: status $?"
added="$(packages)"
test -d "$sw/gcc/bin" || fail "PID 1 sees no /sw/gcc/bin after swctl add world ($added packages)"
new_sees /sw/gcc/bin || fail "a service started after swctl add world sees no /sw/gcc/bin"
test ! -e "/proc/$journald/root/sw/gcc" || fail "journald, started before swctl add world, sees /sw/gcc"
pid1_new || fail "PID 1 runs $(readlink /proc/1/exe) after swctl add world"
running "after swctl add world"
# swctl status names the units behind: journald among them, until it is
# restarted.
behind="$("$swctl" status)" && fail "swctl status says nothing is behind after swctl add world"
echo "swctl status after add world: ${behind//$'\n'/, }"
[[ "$behind" == *systemd-journald.service:* ]] || fail "swctl status doesn't name journald: $behind"
# The login, from before the switch: its tree kept, and mounts both
# ways still.
test ! -e "/proc/$session/root/sw/gcc" || fail "the login sees /sw/gcc after the switch: not kept on its tree"
in_session "mount -t tmpfs session-2 /mnt/session-2"
mounted_in 1 /mnt/session-2 || fail "after the switch, the login's mount didn't reach PID 1"
nsenter -t 1 -m mount -t tmpfs system-2 /mnt/system-2
mounted_in "$session" /mnt/system-2 || fail "after the switch, PID 1's mount didn't reach the login"
in_session exit
nsenter -t 1 -m umount /mnt/session-1 /mnt/session-2 /mnt/system-1 /mnt/system-2 2> /dev/null || true
systemctl restart systemd-journald.service
journald="$(systemctl show -p MainPID --value systemd-journald.service)"
behind="$("$swctl" status)"
[[ "$behind" != *systemd-journald.service:* ]] || fail "swctl status names journald after its restart: $behind"
"$swctl" remove world || fail "swctl remove world: status $?"
test ! -e "$sw/gcc" || fail "PID 1 sees /sw/gcc after swctl remove world"
new_sees /sw/gcc && fail "a service started after swctl remove world sees /sw/gcc"
test "$(packages)" = "$before" || fail "$(packages) packages after swctl remove world, $before before swctl add world"
pid1_new || fail "PID 1 runs $(readlink /proc/1/exe) after swctl remove world"
running "after swctl remove world"
# A read-only snapshot of / before each change (the image's root is the
# btrfs subvolume @): the one before add world has no world line, the
# one before remove world has it.
# source_of FSTAB MOUNTPOINT: the image FSTAB's line of MOUNTPOINT names.
source_of() {
    local src mp
    while read -r src mp _
    do
        test "$mp" != "$2" || { echo "$src"; return 0; }
    done < "$1"
    return 1
}
snaps=(/.snapshots/*.swctl-*)
test "${#snaps[@]}" = 2 || fail "${#snaps[@]} snapshots after add world and remove world: ${snaps[*]}"
[[ "${snaps[0]}" == *.swctl-add && "${snaps[1]}" == *.swctl-remove ]] || fail "snapshots ${snaps[*]}"
source_of "${snaps[0]}/etc/sw/fstab" /sw/world > /dev/null && fail "${snaps[0]}, before add world, has world"
source_of "${snaps[1]}/etc/sw/fstab" /sw/world > /dev/null || fail "${snaps[1]}, before remove world, has no world"
{ : > "${snaps[1]}/etc/sw/written"; } 2> /dev/null && fail "${snaps[1]} is writable"
# world's images, named by no line now, deleted on the running system:
# every line's image still there, the system still running.
images() { local i=(/var/sw/*.squashfs); echo "${#i[@]}"; }
held="$(images)"
"$swctl" clean || fail "swctl clean: status $?"
while read -r src _
do
    case "$src" in \#*|"") continue ;; esac
    test -f "$src" || fail "swctl clean deleted $src, which /etc/sw/fstab names"
done < /etc/sw/fstab
test "$(images)" = "$before" || fail "$(images) images after swctl clean, for $before packages"
cleaned="$(images)"
running "after swctl clean"
# The snapshot keeps its own: world's images, deleted from /var/sw, are
# still in the one before remove world.
test -f "${snaps[1]}$(source_of "${snaps[1]}/etc/sw/fstab" /sw/gcc)" ||
    fail "${snaps[1]} lost gcc's image to swctl clean"
# swctl undo to the snapshot before remove world: world back at once, its
# images copied from the snapshot (swctl clean deleted /var/sw's); then
# undo again (the newest snapshot, the one undo took): world gone again.
"$swctl" undo "${snaps[1]##*/}" || fail "swctl undo ${snaps[1]##*/}: status $?"
test "$(packages)" = "$added" || fail "$(packages) packages after swctl undo, $added with world"
new_sees /sw/gcc/bin || fail "a service started after swctl undo sees no /sw/gcc/bin"
source_of /etc/sw/fstab /sw/world > /dev/null || fail "/etc/sw/fstab has no world after swctl undo"
pid1_new || fail "PID 1 runs $(readlink /proc/1/exe) after swctl undo"
running "after swctl undo"
"$swctl" undo || fail "swctl undo (redo): status $?"
test "$(packages)" = "$before" || fail "$(packages) packages after swctl undo again, $before before"
test ! -e "$sw/gcc" || fail "PID 1 sees /sw/gcc after swctl undo again"
running "after swctl undo again"
# Five snapshots kept: more changes (vim, kept already, added again) make
# more, the oldest deleted.
for _ in 1 2 3 4
do
    "$swctl" add vim > /dev/null 2>&1 || fail "swctl add vim: status $?"
done
kept=(/.snapshots/*.swctl-*)
test "${#kept[@]}" = 5 || fail "${#kept[@]} snapshots after eight changes, not 5: ${kept[*]}"
test ! -e "${snaps[0]}" || fail "the oldest snapshot, ${snaps[0]}, is still there"
running "after eight changes"
findmnt --task 1 -o TARGET,SOURCE,FSTYPE,OPTIONS,PROPAGATION /sw
# For the next boot, from a snapshot (phase 5): this script's own unit
# gone, grub's default the first snapshot's entry (grub.head is the
# user's), and one more change (vim again), so the newest snapshot has
# neither this script nor its unit, and swctl writes grub.cfg with it.
rm -f /etc/systemd/system/multi-user.target.wants/boot-test-guest.service \
    /etc/systemd/system/boot-test-guest.service /etc/boot-test-guest /etc/boot-test-guest-run
head="$(< /etc/sw/grub.head)"
printf '%s\n' "${head//set default=0/set default=1}" > /etc/sw/grub.head
"$swctl" add vim > /dev/null 2>&1 || fail "swctl add vim, the last: status $?"
cfg="$(< /boot/grub/grub.cfg)"
[[ "$cfg" == *"set default=1"* && "$cfg" == *fluffy.snapshot* ]] || fail "grub.cfg has no snapshot entry made the default"
echo "PASS: $before packages, $added with world, $before again; PID 1 re-executed from each new tree; services started before keep theirs, after get the new; a read-only snapshot before each change, 5 kept; undo and redo; $held images, $cleaned after swctl clean; running"
EOF
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/4-live" --guest "$OUT/4-guest.sh"
cmp -s "$OUT/4-tools.fstab" <(on_image) ||
    die "/etc/sw/fstab after swctl add world and swctl remove world on the running system is not what it was before (4-tools.fstab)"

say "5: boot the newest snapshot from the grub.cfg swctl wrote"
# grub's default its first snapshot entry (phase 4's last step): the
# snapshot's own kernel, root and init, which makes / an overlay of it.
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/5-snapshot"
grep -aq '^init: booting a snapshot' "$OUT/5-snapshot/serial.log" ||
    die "the boot from grub's default entry was not a snapshot's on an overlay (5-snapshot/serial.log)"
say "PASS: upgrade ($(grep -vc '^#' "$OUT/1-upgrade.fstab") packages), add vim ($(grep -vc '^#' "$OUT/2-add-vim.fstab")), add world ($(grep -vc '^#' "$OUT/2-add-world.fstab")), remove world (vim kept), each booted; add world and remove world on the running system ($(grep -vc '^#' "$OUT/4-tools.fstab") packages, swctl's tools kept); the newest snapshot booted from swctl's grub.cfg"
