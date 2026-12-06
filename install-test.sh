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
# the world's own swctl (a package the system keeps): swctl add world
# and swctl remove world, each
# taking effect at once (a new /sw tree, systemd re-executed from it), the
# system still running, and its /etc/sw/fstab what it was; a read-only
# snapshot of / before each change, five kept; swctl status naming the
# services started before a change until they restart; the snapshot's
# own images kept; undo and redo.  Then the image booted from the
# grub.cfg swctl wrote, grub's default the newest snapshot: its own
# kernel and init, on an overlay of it.  Last, swctl upgrade again, to
# the same world, on the image: the images no line names (world's)
# deleted, every line's kept.
#
# Usage: sudo ./install-test.sh [--out DIR] TAG
#
# Outputs, in DIR (default ./install-test): a directory per boot,
# 1-upgrade, 2-add-world, 3-remove-world, 4-live and 5-snapshot, each
# boot-test.sh's (4-live's guest.log the guest's own checks), each step's
# /etc/sw/fstab (N-STEP.fstab) and its /var/sw's images
# (N-STEP.fstab.images), the guest's script (4-guest.sh), and the image,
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
# (fstabs read and written by libmount: common.sh.)
source "$REPO/common.sh"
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

# on_image FILE [--grub-ci] [ARG...]: swctl ARGs run on the image's root,
# then bootstrap.sh there (for /init, if the root now mounts another init
# image); without ARGs, neither; then the root's /etc/sw/fstab written as
# FILE (by libmount), and its /var/sw's images named in FILE.images.
# With --grub-ci, first the boot test's terminal and console
# (grub-ci.cfg's) made the root's /etc/sw/grub.head and /etc/sw/cmdline,
# for the grub.cfg swctl writes on the running system.  In a mount
# namespace of their own, so nothing they mount reaches any other.
on_image() {
    unshare -m --propagation private bash -s "$REPO" "$IMG" "$@" << "EOF"
set -euo pipefail
repo="$1" img="$2" out="$3" grub_ci=""
shift 3
source "$repo/common.sh"
test "${1:-}" != --grub-ci || { grub_ci=1; shift; }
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
if test -n "$grub_ci"
then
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
table_load t "$mnt/etc/sw/fstab"
table_save "$t" "$out"
images=("$mnt"/var/sw/*.squashfs)
test -e "${images[0]}" || images=()
printf '%s\n' "${images[@]##*/}" > "$out.images"
EOF
}

# kept_as FSTAB NAME HOW: whether FSTAB's line of /sw/NAME is kept HOW
# (X-fluffy.keep: system or user).
kept_as() {
    local t fs how=""
    table_load t "$1"
    dlcall -r pointer -n fs mnt_table_find_target "$t" "string:/sw/$2" int:0
    test "$fs" == "$NULL" || get_fs_opt "$fs" X-fluffy.keep how || true
    dlcall mnt_free_table "$t"
    test "$how" == "$3"
}
# lines_of FSTAB: how many lines FSTAB has.
count_line() { n=$(( n + 1 )); }
lines_of() {
    local t n=0
    table_load t "$1"
    table_each "$t" count_line
    dlcall mnt_free_table "$t"
    echo "$n"
}

say "1: swctl upgrade to $TAG, on a bare image"
"$REPO/boot-test.sh" --install "$TAG" --keep --out "$OUT/1-upgrade"
on_image "$OUT/1-upgrade.fstab"

say "2: swctl add vim, then swctl add world"
on_image "$OUT/2-add-vim.fstab" add vim
kept_as "$OUT/2-add-vim.fstab" vim user || die "vim isn't kept after swctl add vim"
on_image "$OUT/2-add-world.fstab" add world
kept_as "$OUT/2-add-world.fstab" world user || die "world isn't kept after swctl add world"
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/2-add-world"

say "3: swctl remove world"
on_image "$OUT/3-remove-world.fstab" remove world
# "swctl add world followed by swctl remove world needs to be safe": the
# system's lines what they were before, vim kept by hand still.
cmp -s "$OUT/2-add-vim.fstab" "$OUT/3-remove-world.fstab" ||
    die "/etc/sw/fstab after swctl remove world is not what it was before swctl add world (2-add-vim.fstab, 3-remove-world.fstab)"
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/3-remove-world"

say "4: on the running system, swctl add world, then swctl remove world"
# The image keeps the world's swctl (keep=system) and all it needs;
# world's images are in its /var/sw since step 2.  Its lines now:
on_image "$OUT/4-before.fstab" --grub-ci
kept_as "$OUT/4-before.fstab" swctl system || die "the image keeps no swctl package"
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
swctl=/sw/swctl/bin/swctl
# (fstabs read by libmount: the swctl package's common.sh, fstab_source.)
source /sw/swctl/bin/common.sh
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
# source_of FSTAB MOUNTPOINT: the image FSTAB's line of MOUNTPOINT names
# (fstab_source); 1 without one.
source_of() {
    local src
    fstab_source src "$1" "$2"
    test -n "$src" && echo "$src"
}
snaps=(/.snapshots/*.swctl-*)
test "${#snaps[@]}" = 2 || fail "${#snaps[@]} snapshots after add world and remove world: ${snaps[*]}"
[[ "${snaps[0]}" == *.swctl-add && "${snaps[1]}" == *.swctl-remove ]] || fail "snapshots ${snaps[*]}"
source_of "${snaps[0]}/etc/sw/fstab" /sw/world > /dev/null && fail "${snaps[0]}, before add world, has world"
source_of "${snaps[1]}/etc/sw/fstab" /sw/world > /dev/null || fail "${snaps[1]}, before remove world, has no world"
{ : > "${snaps[1]}/etc/sw/written"; } 2> /dev/null && fail "${snaps[1]} is writable"
# The snapshot keeps its own images: world's, in the one before remove
# world (an upgrade deletes /var/sw's; undo copies them back from it).
test -f "${snaps[1]}$(source_of "${snaps[1]}/etc/sw/fstab" /sw/gcc)" ||
    fail "${snaps[1]} has no gcc image of its own"
# swctl undo to the snapshot before remove world: world back at once;
# then undo again (the newest snapshot, the one undo took): world gone
# again.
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
echo "PASS: $before packages, $added with world, $before again; PID 1 re-executed from each new tree; services started before keep theirs, after get the new; a read-only snapshot before each change, 5 kept; undo and redo; running"
EOF
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/4-live" --guest "$OUT/4-guest.sh"
on_image "$OUT/4-after.fstab"
cmp -s "$OUT/4-before.fstab" "$OUT/4-after.fstab" ||
    die "/etc/sw/fstab after swctl add world and swctl remove world on the running system is not what it was before (4-before.fstab)"

say "5: boot the newest snapshot from the grub.cfg swctl wrote"
# grub's default its first snapshot entry (phase 4's last step): the
# snapshot's own kernel, root and init, which makes / an overlay of it.
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/5-snapshot"
grep -aq '^init: booting a snapshot' "$OUT/5-snapshot/serial.log" ||
    die "the boot from grub's default entry was not a snapshot's on an overlay (5-snapshot/serial.log)"
say "6: swctl upgrade again (the same world): the images no line names deleted"
# On the image (the guest has no network to fetch a world by): world's
# images, in its /var/sw since step 2, named by no line now, deleted;
# every line's image kept, the lines as before.
on_image "$OUT/6-upgrade.fstab" upgrade
cmp -s "$OUT/4-before.fstab" "$OUT/6-upgrade.fstab" ||
    die "/etc/sw/fstab after swctl upgrade to the same world is not what it was (4-before.fstab, 6-upgrade.fstab)"
grep -qx 'gcc-.*\.squashfs' "$OUT/4-after.fstab.images" || die "world's images weren't in /var/sw before the upgrade"
! grep -qx 'gcc-.*\.squashfs' "$OUT/6-upgrade.fstab.images" || die "gcc's image, named by no line, is in /var/sw after swctl upgrade"
image_named() {
    local src
    fs_str "$1" source src
    grep -qxF "${src##*/}" "$OUT/6-upgrade.fstab.images" || die "swctl upgrade deleted $src, which /etc/sw/fstab names"
}
table_load t "$OUT/6-upgrade.fstab"
table_each "$t" image_named
dlcall mnt_free_table "$t"
test "$(wc -l < "$OUT/6-upgrade.fstab.images")" = "$(lines_of "$OUT/6-upgrade.fstab")" ||
    die "$(wc -l < "$OUT/6-upgrade.fstab.images") images after swctl upgrade, for $(lines_of "$OUT/6-upgrade.fstab") lines"

say "PASS: upgrade ($(lines_of "$OUT/1-upgrade.fstab") packages), add vim ($(lines_of "$OUT/2-add-vim.fstab")), add world ($(lines_of "$OUT/2-add-world.fstab")), remove world (vim kept), each booted; add world and remove world on the running system with its own swctl ($(lines_of "$OUT/4-before.fstab") packages); the newest snapshot booted from swctl's grub.cfg; upgrade again, the images no line names deleted ($(wc -l < "$OUT/6-upgrade.fstab.images") kept)"
