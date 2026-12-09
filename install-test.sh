#!/usr/bin/env bash
# install-test.sh: swctl's MVP on a VM, from the world TAG of the
# registry: a bare image given what an installed system starts as (swctl
# upgrade: the world's kept packages and all they need) boots; a package
# kept by hand (swctl add vim), and with world added (swctl add world) it
# boots.  Each boot is boot-test.sh's: login: and the system running
# (nitro's services settled, none failed).  These steps are made on the
# image, from here, and the image booted again, taking effect at the
# boot.  Then on the running system (boot-test.sh --guest), with the
# world's own swctl (a package the system keeps): swctl remove world,
# undo (world back) and undo again (redo), each taking effect at once
# as a new generation (nitro, PID 1, re-executed into a new mount
# namespace with the new tree, every running service kept as it is on
# its tree, those a change installs started and those it removes
# stopped, logins and services after on the new tree), the images no
# line names deleted after each change and copied back from the
# snapshot by undo, a change costing what it changes (swctl add which:
# one loop device more, every unchanged mount carried over), the system
# still running, and its /etc/sw/fstab at the end what it was before
# world was added, vim still kept: add then remove is a no-op; a change
# whose tree won't mount rolled back to its own snapshot; a change cut
# short (killed) put back by the next swctl, which waits for it naming
# its PID; a read-only snapshot of / before each change, five kept;
# swctl status naming what is behind until restarted; linux changed
# like any package, a new generation mounting the new /sw/linux, while
# the running kernel's modules stay the boot's, at /run/kernel/modules,
# where modprobe finds them, and swctl status names the next boot's
# linux.  Then the image booted from the grub.cfg swctl wrote, grub's
# default the newest snapshot: its own kernel and swmount, on an overlay
# of it.  Last, swctl upgrade again, to the same world, on the image: every
# line's image kept, no other.
#
#
# With --from FROM (CI's: the branch's last native world, the build's
# native-1), the bare image is upgraded to the world FROM instead, vim
# kept by hand with its own swctl, and then upgraded to TAG by its own
# swctl (FROM's), as an installed system is: every line then names the
# image TAG's world has for it, the images no line names deleted, vim
# kept still, and it boots.
#
# Usage: sudo ./install-test.sh [--out DIR] [--from FROM] TAG
#
# Outputs, in DIR (default ./install-test): a directory per boot,
# 1-install (and with --from, 1-upgrade), 2-add-world, 3-live and
# 4-snapshot, each boot-test.sh's (3-live's guest.log the guest's own
# checks), each step's /etc/sw/fstab (N-STEP.fstab), its /var/sw's
# images (N-STEP.fstab.images) and the world installed
# (N-STEP.fstab.world), the guest's script (3-guest.sh), and the image,
# 1-install/disk.img, kept after a failure.
#
# Environment: SIZE (the image's size, default 16G: world's images too),
# and boot-test.sh's (MEM, SMP...).
set -euo pipefail

die() { echo "install-test: $*" >&2; exit 1; }
say() { echo "install-test: $*" >&2; }
usage() { sed -n '/^# Usage:/,/^# Outputs/{/^# Outputs/q; s/^# \{0,1\}//; p}' "$0" >&2; exit 2; }

OUT="$PWD/install-test"
FROM=""
while test $# -gt 0
do
    case "$1" in
        --out) OUT="${2:?}"; shift 2 ;;
        --from) FROM="${2:?}"; shift 2 ;;
        -h|--help) usage ;;
        -*) usage ;;
        *) break ;;
    esac
done
if test $# -ne 1
then
    usage
fi
TAG="$1"
if test "$(id -u)" != "0"
then
    die "must run as root (sudo)"
fi
REPO="$(dirname "$(realpath "$0")")"
# (fstabs read and written by libmount: common.sh.)
source "$REPO/common.sh"
OUT="$(realpath -m "$OUT")"
export SIZE="${SIZE:-16G}"
mkdir -p "$OUT"
IMG="$OUT/1-install/disk.img"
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

# on_image [--own] [--to TAG] FILE [ARG...]: swctl ARGs run on the
# image's root (which writes its grub.cfg, by the boot test's settings,
# and its /swmount): this checkout's swctl, or with --own the image's own
# (its /sw/swctl line's image, mounted: what the installed system runs);
# with --to, its one source (/etc/sw/*.fstab.image) pointed first at the
# world TAG of the same registry.  Then the root's /etc/sw/fstab written
# as FILE (by libmount), its /var/sw's images named in FILE.images, and
# the world it installed (/var/sw/fstab, its bytes) copied to FILE.world.
# In a mount namespace of their own, so nothing they mount reaches any
# other.
on_image() {
    local own="" to=""
    while true
    do
        case "$1" in
            --own) own=1; shift ;;
            --to) to="${2:?}"; shift 2 ;;
            *) break ;;
        esac
    done
    unshare -m --propagation private bash -s "$REPO" "$IMG" "$own" "$to" "$@" << "EOF"
set -euo pipefail
repo="$1" img="$2" own="$3" to="$4" out="$5"
shift 5
source "$repo/common.sh"
loop="" mnt="$(mktemp -d)" sw="$(mktemp -d)"
cleanup() {
    local d
    for d in "$sw" "$mnt"
    do
        if mountpoint -q "$d"
        then
            umount "$d"
        fi
    done
    rmdir "$sw" "$mnt"
    if test -n "$loop"
    then
        losetup -d "$loop"
    fi
}
trap cleanup EXIT
attach_image loop "$img"
mount -o subvol=@ "${loop}p2" "$mnt"
if test -n "$to"
then
    source_point "$mnt" "$to"
fi
swctl="$repo/swctl"
if test -n "$own"
then
    fstab_source src "$mnt/etc/sw/fstab" /sw/swctl
    if test -z "$src"
    then
        fatal "install-test: the image mounts no /sw/swctl"
    fi
    mount_squashfs "$mnt$src" "$sw" ro
    swctl="$sw/bin/swctl"
fi
if test $# -gt 0
then
    FLUFFY="$mnt" bash "$swctl" "$@"
fi
table_load t "$mnt/etc/sw/fstab"
table_save "$t" "$out"
images=("$mnt"/var/sw/*.squashfs)
if ! test -e "${images[0]}"
then
    images=()
fi
printf '%s\n' "${images[@]##*/}" > "$out.images"
cp "$mnt/var/sw/fstab" "$out.world"
EOF
}

# kept_as FSTAB NAME HOW: whether FSTAB's line of /sw/NAME is kept HOW
# (X-fluffy.keep, as the line has it: system, user or system,user).
kept_as() {
    local t fs how=""
    table_load t "$1"
    dlcall -r pointer -n fs mnt_table_find_target "$t" "string:/sw/$2" int:0
    if test "$fs" != "$NULL"
    then
        get_fs_opt "$fs" X-fluffy.keep how || true
    fi
    dlcall mnt_free_table "$t"
    test "$how" == "$3"
}
# lines_of FSTAB: how many lines FSTAB has.
lines_of() {
    local t n=0
    count_line() {
        n=$(( n + 1 ))
    }
    table_load t "$1"
    table_each "$t" count_line
    dlcall mnt_free_table "$t"
    echo "$n"
}

# world_has FS: whether the line FS names the image the world installed
# (the global world, a file) has for its mount point; dies if not.
world_has() {
    local tgt src want
    fs_str "$1" target tgt
    fs_str "$1" source src
    fstab_source want "$world" "$tgt"
    if test "${src##*/}" != "${want##*/}"
    then
        die "$tgt mounts ${src##*/}; the world has ${want:-no line for it}"
    fi
}

if test -z "$FROM"
then
    say "1: swctl upgrade to $TAG, on a bare image"
    "$REPO/boot-test.sh" --install "$TAG" --keep --out "$OUT/1-install"
    on_image "$OUT/1-upgrade.fstab"
else
    say "1: swctl upgrade to $FROM, on a bare image; vim kept, by its own swctl; then its own swctl upgrades it to $TAG"
    "$REPO/boot-test.sh" --install "$FROM" --keep --out "$OUT/1-install"
    on_image --own "$OUT/1-install.fstab" add vim
    if ! kept_as "$OUT/1-install.fstab" vim user
    then
        die "vim isn't kept after $FROM's swctl add vim"
    fi
    on_image --own --to "$TAG" "$OUT/1-upgrade.fstab" upgrade
    if ! kept_as "$OUT/1-upgrade.fstab" vim user
    then
        die "vim, kept by hand, isn't kept after the upgrade from $FROM"
    fi
    world="$OUT/1-upgrade.fstab.world"
    table_load t "$OUT/1-upgrade.fstab"
    table_each "$t" world_has
    dlcall mnt_free_table "$t"
    if test "$(wc -l < "$OUT/1-upgrade.fstab.images")" != "$(lines_of "$OUT/1-upgrade.fstab")"
    then
        die "$(wc -l < "$OUT/1-upgrade.fstab.images") images after the upgrade from $FROM, for $(lines_of "$OUT/1-upgrade.fstab") lines"
    fi
    "$REPO/boot-test.sh" --image "$IMG" --out "$OUT/1-upgrade"
fi

say "2: swctl add vim, then swctl add world"
on_image "$OUT/2-add-vim.fstab" add vim
if ! kept_as "$OUT/2-add-vim.fstab" vim user
then
    die "vim isn't kept after swctl add vim"
fi
on_image "$OUT/2-add-world.fstab" add world
if ! kept_as "$OUT/2-add-world.fstab" world user
then
    die "world isn't kept after swctl add world"
fi
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/2-add-world"

say "3: on the running system, swctl remove world, then undo and redo"
# The image keeps the world's swctl (keep=system) and all it needs; world
# is installed since step 2.  Its lines now:
on_image "$OUT/3-before.fstab"
if ! kept_as "$OUT/3-before.fstab" swctl system
then
    die "the image keeps no swctl package"
fi
# The guest's script (boot-test.sh --guest; itself a nitro one-shot, which
# a new generation keeps running in the namespace it started in, as every
# service): each change takes effect at once as a new generation
# (swctl's generation): nitro, PID 1, the same process,
# re-executed in a new mount namespace that has the new tree, its
# services kept as they are, each on the tree it started on, while a
# service started after (a one-shot of its own, new_sees, or one the
# change installs: dbus's, world's) and a login (nsenter into PID 1's
# namespace, as the getty's login program) get the new one; a process
# started before outside nitro keeps its tree too; swctl status names
# what is behind; the system running.  Builtins, coreutils, util-linux's
# tools, kmod's modprobe and nitroctl alone (what the kept set has).
cat > "$OUT/3-guest.sh" << "EOF"
#!/sw/bash/bin/bash
set -u
swctl=/sw/swctl/bin/swctl
# (fstabs read and written by libmount: the swctl package's common.sh.)
source /sw/swctl/bin/common.sh
sw=/proc/1/root/sw
fail() { echo "FAIL: $*"; exit 1; }
packages() { local d=("$sw"/*); echo "${#d[@]}"; }
# PID 1, nitro, the same process throughout: its start time (the 22nd
# field of /proc/1/stat, after its name in parentheses), as at first.
pid1_start() { local f; read -r -a f <<< "$(< /proc/1/stat)"; echo "${f[21]}"; }
pid1_was="$(pid1_start)"
pid1_same() { test "$(pid1_start)" == "$pid1_was"; }
# ns PID: PID's mount namespace.
ns() { readlink "/proc/$1/ns/mnt"; }
# dev PATH: the device PATH is on (a package's: its loop device).
dev() { stat -L -c %d "$1"; }
# image_of PATH: the image the package mounted on PATH is from (its loop
# device's backing file).
image_of() { local d; d="$(stat -L -c %Hd:%Ld "$1")"; cat "/sys/dev/block/$d/loop/backing_file"; }
# modprobe_finds [COMMAND...]: whether modprobe (run by COMMAND, an
# nsenter, if given) would load a module of the running kernel from
# /run/kernel/modules, where the boot put them: one not loaded (the first
# of its modules.order that /proc/modules hasn't), the file modprobe
# -n (load nothing) -v names.  Said.
modprobe_finds() {
    local ko="" name="" out rel
    local -A loaded=()
    rel="$(uname -r)"
    while read -r name _
    do
        loaded["$name"]=1
    done < /proc/modules
    while read -r ko
    do
        name="${ko##*/}"
        name="${name%%.ko*}"
        name="${name//-/_}"
        if test -z "${loaded[$name]:-}"
        then
            break
        fi
    done < "/run/kernel/modules/$rel/modules.order"
    out="$("$@" modprobe -n -v "$name" 2>&1)"
    echo "modprobe -n -v $name: ${out//$'\n'/; }"
    [[ "$out" == *"insmod /run/kernel/modules/$rel/$ko"* ]]
}
# source_of FSTAB MOUNTPOINT: the image FSTAB's line of MOUNTPOINT names
# (fstab_source); 1 without one.
source_of() {
    local src
    fstab_source src "$1" "$2"
    if test -z "$src"
    then
        return 1
    fi
    echo "$src"
}
# running WHEN: the system settled and nothing failed (boot-test.sh's
# /etc/boot-test-settle; this script's service, boot-test-guest, not
# waited for).
running() {
    local s
    s="$(/etc/boot-test-settle)"
    if test "${s%%$'\n'*}" != "running"
    then
        fail "the system is ${s//$'\n'/; } $1"
    fi
}
# services VAR: into the associative array VAR, each service nitro has
# up, its PID, by name (nitroctl list's "UP NAME (pid PID)"; one being
# stopped, SHUTDOWN, not).
services() {
    local -n out="$1"
    local state name rest
    out=()
    while read -r state name rest
    do
        if test "$state" == UP && [[ "$rest" =~ ^\(pid\ ([0-9]+)\) ]]
        then
            out["$name"]="${BASH_REMATCH[1]}"
        fi
    done < <(nitroctl list)
}
# up NAME: whether nitro runs NAME, within 10 s; down NAME: whether it
# no longer has it at all (stopped, then forgotten), within 10 s.
up() {
    for _ in $(seq 100)
    do
        if [[ $'\n'"$(nitroctl list)" == *$'\n'"UP $1 "* ]]
        then
            return 0
        fi
        sleep 0.1
    done
    return 1
}
down() {
    for _ in $(seq 100)
    do
        if ! [[ "$(nitroctl list)" == *" $1 "* ]]
        then
            return 0
        fi
        sleep 0.1
    done
    return 1
}
# new_sees PATH: whether a service started now sees PATH: a one-shot
# nitro service of its own, a new one each time (/etc/nitro, cleared at
# the end), its answer in /run.
probes=0
new_sees() {
    local d r=""
    probes=$(( probes + 1 ))
    d="/etc/nitro/install-test-probe$probes"
    mkdir -p "$d"
    printf '#!/sw/bash/bin/bash\nif test -e %q\nthen\n    echo yes\nelse\n    echo no\nfi > /run/install-test-probe%s\n' "$1" "$probes" > "$d/setup"
    chmod 755 "$d/setup"
    nitroctl up "install-test-probe$probes"
    for _ in $(seq 100)
    do
        if test -s "/run/install-test-probe$probes"
        then
            read -r r < "/run/install-test-probe$probes"
            break
        fi
        sleep 0.1
    done
    test "$r" == yes
}
# login_sees PATH: whether a login made now sees PATH: the getty's login
# program, nsenter into PID 1's mount namespace (core-services' getty@), from
# this script's (an old generation's).
login_sees() {
    /sw/util-linux/bin/nsenter --mount=/proc/1/ns/mnt -- /sw/bash/bin/bash -c "test -e $1"
}
# generation: a new generation from /etc/sw/fstab as it is now, made as
# swctl's is (swctl's generation, which this script reaches no other way:
# swctl makes one only after a change of its own), by util-linux's tools:
# PID 1's namespace entered (nsenter), a copy of it made, its mounts'
# propagation as it is (unshare --propagation unchanged), the root's
# /swmount replacing the copied tree there, and nitroctl, from the new
# tree, having nitro move into that copy, named through the shell that
# execs it ($$).
generation() {
    /sw/util-linux/bin/nsenter --mount=/proc/1/ns/mnt -- \
        /sw/util-linux/bin/unshare -m --propagation unchanged -- /sw/bash/bin/bash -c \
        '/swmount && exec /sw/nitro/bin/nitroctl -t 60 Reexec "/proc/$$/root/sw/nitro/bin/nitro" "/proc/$$/ns/mnt"'
}
# live CHANGE...: swctl CHANGE run, its output saved; fails unless it
# succeeded as a new generation: PID 1 the same process, in a namespace
# other than before, running the new tree's nitro (its program on the
# new tree's /sw/nitro), and every service it ran before still running
# as the same process, in the namespace it was in.
live() {
    local was out name
    local -A before=() after=() before_ns=()
    was="$(ns 1)"
    services before
    for name in "${!before[@]}"
    do
        before_ns["$name"]="$(ns "${before[$name]}")"
    done
    if ! out="$("$swctl" "$@" 2>&1)"
    then
        printf '%s\n' "$out"
        fail "swctl $* failed"
    fi
    if ! [[ "$out" == *"live now, a new generation"* ]]
    then
        printf '%s\n' "$out"
        fail "swctl $* made no new generation"
    fi
    if ! pid1_same
    then
        fail "PID 1 is not the nitro that booted after swctl $*"
    fi
    if test "$(ns 1)" == "$was"
    then
        fail "PID 1 is in the namespace it was in before swctl $*"
    fi
    if test "$(dev /proc/1/exe)" != "$(dev "$sw/nitro/bin/nitro")"
    then
        fail "PID 1 doesn't run the new tree's nitro after swctl $*"
    fi
    services after
    for name in "${!before[@]}"
    do
        if test -n "${after[$name]:-}" && test "${after[$name]}" != "${before[$name]}"
        then
            fail "$name was restarted by swctl $*: ${before[$name]}, now ${after[$name]}"
        fi
        if test -n "${after[$name]:-}" && test "$(ns "${after[$name]}")" != "${before_ns[$name]}"
        then
            fail "$name left the namespace it was in at swctl $*"
        fi
    done
}

# With world, as step 2 left it: its services running since boot (dbus).
before="$(packages)"
if ! test -d "$sw/gcc/bin"
then
    fail "PID 1 sees no /sw/gcc/bin at boot, world installed"
fi
if ! up dbus
then
    fail "dbus, which world installs, isn't running at boot"
fi
# Started before any change, outside nitro: a process of its own session
# (setsid), and a login's stand-in, in PID 1's namespace then (nsenter,
# as the getty's login program).
setsid sleep 1000 &
outside=$!
/sw/util-linux/bin/nsenter --mount=/proc/1/ns/mnt -- sleep 1000 &
session=$!
sleep 0.5
if test "$(ns "$session")" != "$(ns 1)"
then
    fail "the login's stand-in is not in PID 1's namespace"
fi
declare -A boot=()
services boot
linux_dev="$(dev "$sw/linux")"
# The running kernel's modules: the boot's /sw/linux's, bound at
# /run/kernel/modules (core-services' SYS/setup), where modprobe finds
# them.
if test "$(dev /run/kernel/modules)" != "$linux_dev" || ! modprobe_finds
then
    fail "/run/kernel/modules isn't the boot's /sw/linux, or modprobe doesn't find the running kernel's modules there"
fi
gcc_img="$(source_of /etc/sw/fstab /sw/gcc)"

live remove world
removed="$(packages)"
if test -e "$sw/gcc"
then
    fail "PID 1 sees /sw/gcc after swctl remove world"
fi
if new_sees /sw/gcc
then
    fail "a service started after swctl remove world sees /sw/gcc"
fi
if login_sees /sw/gcc
then
    fail "a login after swctl remove world sees /sw/gcc"
fi
# Running services, and the processes outside nitro, keep the tree they
# started on: world's.  (dhcpcd's, chrooted for privilege separation,
# has no /sw.)
for name in "${!boot[@]}"
do
    if test -n "$(nitroctl pidof "$name" 2> /dev/null)" && test -d "/proc/${boot[$name]}/root/sw" &&
        ! test -d "/proc/${boot[$name]}/root/sw/gcc/bin"
    then
        fail "$name, started before swctl remove world, lost /sw/gcc"
    fi
done
for p in "$outside" "$session" $$
do
    if ! test -d "/proc/$p/root/sw/gcc/bin"
    then
        fail "$p, started before swctl remove world outside nitro, lost /sw/gcc"
    fi
done
# uninstall = stop: dbus's service, gone with world
if ! down dbus
then
    fail "dbus, uninstalled by swctl remove world, still runs"
fi
# The images no line names deleted once the change is done (gcc's), the
# snapshot before it keeping its own.
snaps=(/.snapshots/*.swctl-*)
if test -e "$gcc_img" || ! test -f "${snaps[-1]}$gcc_img"
then
    fail "gcc's image not deleted from /var/sw after swctl remove world, or not in ${snaps[-1]}"
fi
# linux carried over: the mount the system booted with
if test "$(dev "$sw/linux")" != "$linux_dev"
then
    fail "PID 1's /sw/linux is not the boot's mount after swctl remove world"
fi
running "after swctl remove world"
# swctl status names what is behind: the services started at boot (LOG,
# udevd, the getty) and the processes outside nitro (?).
if behind="$("$swctl" status)"
then
    fail "swctl status says nothing is behind after swctl remove world"
fi
echo "swctl status after remove world: ${behind//$'\n'/, }"
if ! [[ "$behind" == *udevd:* && "$behind" == *LOG:* && "$behind" == *"?:"* ]]
then
    fail "swctl status doesn't name udevd, LOG and ?: $behind"
fi
udevd="$(nitroctl pidof udevd)"
nitroctl restart udevd
for _ in $(seq 50)
do
    if test "$(nitroctl pidof udevd)" != "$udevd"
    then
        break
    fi
    sleep 0.1
done
if test "$(ns "$(nitroctl pidof udevd)")" != "$(ns 1)"
then
    fail "udevd, restarted, isn't in the newest generation"
fi
behind="$("$swctl" status)"
if [[ "$behind" == *udevd:* ]]
then
    fail "swctl status names udevd after its restart: $behind"
fi

# swctl undo, to the snapshot before remove world: world back at once,
# gcc's image copied back from the snapshot (restore_from).
live undo
if ! test -d "$sw/gcc/bin" || ! test -f "$gcc_img"
then
    fail "no /sw/gcc/bin, or no gcc image in /var/sw, after swctl undo"
fi
if ! new_sees /sw/gcc/bin
then
    fail "a service started after swctl undo sees no /sw/gcc/bin"
fi
if ! login_sees /sw/gcc/bin
then
    fail "a login after swctl undo sees no /sw/gcc/bin"
fi
if test "$(packages)" != "$before" || ! test -e "$sw/world"
then
    fail "$(packages) packages after swctl undo, or world not mounted; $before at boot, with world"
fi
# install = start: dbus's service, which world installs, started in the
# new generation
if ! up dbus
then
    fail "dbus, installed by swctl undo, isn't running"
fi
if test "$(ns "$(nitroctl pidof dbus)")" != "$(ns 1)"
then
    fail "dbus didn't start in the newest generation"
fi
if [[ "$("$swctl" status)" == *"at the next boot"* ]]
then
    "$swctl" status
    fail "swctl status names something for the next boot after swctl undo"
fi
running "after swctl undo"
# swctl undo again, to the snapshot undo took: redo, world gone again.
live undo
if test "$(packages)" != "$removed" || test -e "$sw/gcc" || test -e "$gcc_img"
then
    fail "$(packages) packages after swctl undo again ($removed without world), or gcc still there"
fi
if ! down dbus
then
    fail "dbus still runs after swctl undo again"
fi
running "after swctl undo again"

# A change whose tree won't mount is refused, the old generation kept:
# vim's image spoiled (its first 4 KiB, the squashfs superblock; its
# sha256 xattr kept, as swctl trusts it), swctl undo (to world) fails at
# its check (/swmount, as at boot), is rolled back to its own snapshot
# (restore_from), PID 1 where it was; then the image mended.
vim_img="$(source_of /etc/sw/fstab /sw/vim)"
cp /etc/sw/fstab /run/install-test-fstab
was="$(ns 1)"
snaps_before=(/.snapshots/*.swctl-*)
dd if="$vim_img" of=/run/install-test-superblock bs=4096 count=1 status=none
dd if=/dev/zero of="$vim_img" bs=4096 count=1 conv=notrunc status=none
if out="$("$swctl" undo 2>&1)"
then
    fail "swctl undo, vim's image spoiled, succeeded"
fi
dd if=/run/install-test-superblock of="$vim_img" bs=4096 count=1 conv=notrunc status=none
if ! [[ "$out" == *"doesn't mount"* && "$out" == *"put back"* ]]
then
    printf '%s\n' "$out"
    fail "swctl undo, vim's image spoiled, failed otherwise than at its check"
fi
snaps_after=(/.snapshots/*.swctl-*)
if test "$(< /etc/sw/fstab)" != "$(< /run/install-test-fstab)" || test "$(ns 1)" != "$was" ||
    test "${snaps_after[*]}" != "${snaps_before[*]}"
then
    fail "swctl undo, refused, changed /etc/sw/fstab, the generation or the snapshots"
fi
running "after a refused swctl undo"

# A change cut short is put back by the next swctl.  swctl undo
# stopped in its midst, its fstab written, its snapshot and journal
# there: held in write_grub, at its cat of /etc/sw/grub.tail, a link
# made to /proc/kmsg for this (a regular file, as write_grub asks, whose
# reader waits for the kernel's next message: forever), swctl started in
# a session of its own so that it and its cat are killed together; then
# a second swctl started (add vim), which waits for the lock, naming the
# first's PID; then the link removed and the first killed, cat and all.
# The second, taking the lock, removes the files a swctl cut short
# leaves (*.new, *.put, two put there for this) and puts back what the
# journal's snapshot has: /etc/sw/fstab as before, no world, the
# snapshot and journal gone, and a generation, what runs being what is
# installed again.
snaps_before=(/.snapshots/*.swctl-*)
ln -s /proc/kmsg /etc/sw/grub.tail
true > /var/sw/install-test.new
true > /var/sw/install-test.put
setsid "$swctl" undo > /run/install-test-cut.log 2>&1 &
cut=$!
# held: whether the first swctl's cat (its process group's) is running.
held() {
    local p stat
    local -a f
    for p in /proc/[0-9]*
    do
        if { stat="$(< "$p/stat")"; } 2> /dev/null && [[ "$stat" == *" (cat) "* ]]
        then
            read -r -a f <<< "${stat##*) }"
            if test "${f[2]}" == "$cut"
            then
                return 0
            fi
        fi
    done
    return 1
}
for _ in $(seq 300)
do
    if held
    then
        break
    fi
    sleep 0.1
done
if ! held || ! test -f /var/sw/change || ! source_of /etc/sw/fstab /sw/world > /dev/null
then
    cat /run/install-test-cut.log
    fail "swctl undo wasn't held in its midst, its fstab written and its journal there"
fi
if test "$(< /var/sw/swctl.lock)" != "$cut"
then
    fail "the lock names $(< /var/sw/swctl.lock), not swctl undo's PID $cut"
fi
"$swctl" add vim > /run/install-test-next.log 2>&1 &
next=$!
for _ in $(seq 100)
do
    if [[ "$(< /run/install-test-next.log)" == *"waiting for swctl PID $cut"* ]]
    then
        break
    fi
    sleep 0.1
done
rm /etc/sw/grub.tail
kill -KILL -- -"$cut"
wait "$cut"
if ! wait "$next"
then
    cat /run/install-test-next.log
    fail "the swctl after the one cut short failed"
fi
cat /run/install-test-next.log
next_log="$(< /run/install-test-next.log)"
if ! [[ "$next_log" == *"waiting for swctl PID $cut"* && "$next_log" == *"swctl undo did not finish"* ]]
then
    fail "the next swctl didn't wait for PID $cut, or didn't find its change cut short"
fi
if source_of /etc/sw/fstab /sw/world > /dev/null || test -e /var/sw/change
then
    fail "the change cut short wasn't put back"
fi
if test -e /var/sw/install-test.new || test -e /var/sw/install-test.put
then
    fail "the files a swctl cut short leaves weren't removed"
fi
snaps_after=(/.snapshots/*.swctl-*)
if test "${#snaps_after[@]}" != "$(( ${#snaps_before[@]} + 1 ))"
then
    fail "${#snaps_after[@]} snapshots after the change cut short and add vim, ${#snaps_before[@]} before"
fi
if test -e "$sw/gcc"
then
    fail "PID 1 sees /sw/gcc after the change cut short was put back"
fi
running "after a change cut short"

# A read-only snapshot of / before each change done (the image's root is
# the btrfs subvolume @): remove world, undo, undo again, add vim; the
# one before remove world has world and its own images, the one before
# the first undo hasn't.
snaps=(/.snapshots/*.swctl-*)
if test "${#snaps[@]}" != "4"
then
    fail "${#snaps[@]} snapshots after remove world, two undos and add vim: ${snaps[*]}"
fi
if ! [[ "${snaps[0]}" == *.swctl-remove && "${snaps[1]}" == *.swctl-undo && "${snaps[2]}" == *.swctl-undo && "${snaps[3]}" == *.swctl-add ]]
then
    fail "snapshots ${snaps[*]}"
fi
if ! source_of "${snaps[0]}/etc/sw/fstab" /sw/world > /dev/null || ! test -f "${snaps[0]}$gcc_img"
then
    fail "${snaps[0]}, before remove world, has no world, or no gcc image of its own"
fi
if source_of "${snaps[1]}/etc/sw/fstab" /sw/world > /dev/null
then
    fail "${snaps[1]}, before the first undo, has world"
fi
if { true > "${snaps[0]}/etc/sw/written"; } 2> /dev/null
then
    fail "${snaps[0]} is writable"
fi
# A change costs what it changes: swctl add which (which NEEDS glibc
# alone, installed) makes a generation with one loop device more, every
# other package's mount carried over from the running tree (the same
# loop device, shared); swctl remove which, the generation that had it
# left by every process, frees that one again.  (which's image put back
# in /var/sw from the snapshot before remove world, as a download would
# have left it: the guest has no network.)
# loops: how many loop devices are in use (have a backing file).
loops() {
    local f n=0
    for f in /sys/block/loop*/loop/backing_file
    do
        if test -e "$f"
        then
            n=$(( n + 1 ))
        fi
    done
    echo "$n"
}
which_img="$(source_of "${snaps[0]}/etc/sw/fstab" /sw/which)"
cp --reflink=auto "${snaps[0]}$which_img" "$which_img"
loops_before="$(loops)"
glibc_dev="$(dev "$sw/glibc")"
live add which
if ! test -x "$sw/which/bin/which" || test "$(loops)" != "$(( loops_before + 1 ))" ||
    test "$(dev "$sw/glibc")" != "$glibc_dev"
then
    fail "swctl add which: $(loops) loop devices, $loops_before before; glibc's mount carried over: $(dev "$sw/glibc"), was $glibc_dev"
fi
live remove which
for _ in $(seq 50)
do
    if test "$(loops)" == "$loops_before"
    then
        break
    fi
    sleep 0.1
done
if test -e "$sw/which" || test "$(loops)" != "$loops_before"
then
    fail "swctl remove which: $(loops) loop devices, $loops_before before swctl add which"
fi
echo "loop devices: $loops_before, $(( loops_before + 1 )) with which, $(loops) without"
running "after swctl add which and remove which"

# Five snapshots kept: more changes (vim, kept already, added again) make
# more, the oldest deleted; none of them mounts anything new, so none
# makes a generation.
for _ in 1 2 3 4
do
    if ! "$swctl" add vim > /dev/null 2>&1
    then
        fail "swctl add vim failed"
    fi
done
kept=(/.snapshots/*.swctl-*)
if test "${#kept[@]}" != "5"
then
    fail "${#kept[@]} snapshots after ten changes, not 5: ${kept[*]}"
fi
if test -e "${snaps[0]}"
then
    fail "the oldest snapshot, ${snaps[0]}, is still there"
fi
running "after ten changes"

# linux changes like any package, but the kernel that runs is the one
# booted: /etc/sw/fstab's /sw/linux made another path to the same image
# (a link in /var/sw/next: what boots next is not what runs, as after an
# upgrade with a new kernel), and a generation made from it (generation,
# as swctl's): /sw/linux mounted anew, from the fstab's
# image, the rest (unchanged) carried over; /run/kernel/modules still
# the boot's, where the new generation's modprobe finds the running
# kernel's modules; swctl status naming the next boot's linux.  Then put
# back, by a generation too, and nothing named for the next boot.
cp /etc/sw/fstab /run/install-test-fstab
linux_img="$(source_of /etc/sw/fstab /sw/linux)"
next_img="/var/sw/next/${linux_img##*/}"
mkdir -p /var/sw/next
ln -f "$linux_img" "$next_img"
table_load t /etc/sw/fstab
dlcall -r pointer -n fs mnt_table_find_target "$t" string:/sw/linux int:0
call mnt_fs_set_source "$fs" "string:$next_img"
table_save "$t" /etc/sw/fstab
bash_dev="$(dev "$sw/bash")"
if ! generation
then
    fail "no generation with a new linux"
fi
if test "$(dev "$sw/linux")" == "$linux_dev" || test "$(image_of "$sw/linux")" != "$next_img" ||
    test "$(dev "$sw/bash")" != "$bash_dev"
then
    fail "the generation didn't mount the new linux ($(image_of "$sw/linux")), or didn't carry bash over"
fi
if test "$(dev /run/kernel/modules)" != "$linux_dev" ||
    ! modprobe_finds /sw/util-linux/bin/nsenter --mount=/proc/1/ns/mnt --
then
    fail "/run/kernel/modules isn't the boot's linux after a new one was mounted, or the new generation's modprobe doesn't find the running kernel's modules there"
fi
next="linux $linux_img → $next_img at the next boot"
if ! [[ "$("$swctl" status)" == *"$next"* ]]
then
    "$swctl" status
    fail "swctl status doesn't say: $next"
fi
echo "swctl status with a new linux: $next"
cp /run/install-test-fstab /etc/sw/fstab
if ! generation
then
    fail "no generation with linux put back"
fi
rm -r /var/sw/next
if test "$(image_of "$sw/linux")" != "$linux_img" || [[ "$("$swctl" status)" == *"at the next boot"* ]]
then
    "$swctl" status
    fail "/sw/linux isn't $linux_img again, or swctl status names something for the next boot, linux put back"
fi
running "after a new linux"
kill "$outside" "$session"

# Each change made live, by swctl's lines in the kernel's log (dmesg):
# remove world, undo, undo again, the put back of the change cut short,
# add which and remove which, six (adding vim, kept already, mounts
# nothing new; the refused undo none).
gens=0
while IFS= read -r line
do
    case "$line" in
    *"swctl: a new generation, nitro in it"*)
        gens=$(( gens + 1 ))
        ;;
    esac
done < <(dmesg)
if test "$gens" != "6"
then
    fail "swctl made $gens generations, not 6"
fi
findmnt --task 1 -o TARGET,SOURCE,FSTYPE,OPTIONS,PROPAGATION /sw
# PID 1's mounts, after six generations as at boot (core-services'
# SYS/setup): every one shared but /sw, the anchor and the tree on it,
# private, so that a tree mounted in a copy reaches no other namespace.
while read -r target prop
do
    case "$target" in
    /sw|/sw/*)
        want=private
        ;;
    *)
        want=shared
        ;;
    esac
    if test "$prop" != "$want"
    then
        fail "PID 1's $target is $prop, not $want"
    fi
done < <(findmnt --task 1 -rn -o TARGET,PROPAGATION)
# For the next boot, from a snapshot (phase 4): this script's own service
# gone (and the probes, new_sees'), grub's default the first snapshot's
# entry (grub.head is the user's), and one more change (vim again), so
# the newest snapshot has neither this script nor its service, and
# swctl writes grub.cfg with it.
rm -rf /etc/nitro/boot-test-guest /etc/nitro/install-test-probe* /etc/boot-test-guest
head="$(< /etc/sw/grub.head)"
printf '%s\n' "${head//set default=0/set default=1}" > /etc/sw/grub.head
if ! "$swctl" add vim > /dev/null 2>&1
then
    fail "the last swctl add vim failed"
fi
cfg="$(< /boot/grub/grub.cfg)"
if ! [[ "$cfg" == *"set default=1"* && "$cfg" == *fluffy_snapshot=1* ]]
then
    fail "grub.cfg has no snapshot entry made the default"
fi
echo "PASS: $before packages with world, $removed without; 6 generations live, unchanged mounts carried over (one loop device for which), PID 1 the same nitro re-executed into each, every running service kept as it was on its tree, services and logins after on the new one, dbus stopped without world and started with it; images deleted after each change, copied back by undo; a refused change rolled back to its own snapshot; a change cut short put back by the next swctl; a new linux mounted, the running kernel's modules the boot's at /run/kernel/modules, modprobe finding them, swctl status naming the next boot's linux; a read-only snapshot before each change, 5 kept; undo and redo; running"
EOF
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/3-live" --guest "$OUT/3-guest.sh"
on_image "$OUT/3-after.fstab"
# "swctl add world followed by swctl remove world needs to be safe": the
# system's lines what they were before world was added, vim kept by hand
# still; world's images deleted.
if ! cmp -s "$OUT/2-add-vim.fstab" "$OUT/3-after.fstab"
then
    die "/etc/sw/fstab after swctl remove world (and undo, redo) on the running system is not what it was before swctl add world (2-add-vim.fstab, 3-after.fstab)"
fi
if ! grep -qx 'gcc-.*\.squashfs' "$OUT/3-before.fstab.images" || grep -qx 'gcc-.*\.squashfs' "$OUT/3-after.fstab.images"
then
    die "world's images weren't in /var/sw with world, or are without it (3-before.fstab.images, 3-after.fstab.images)"
fi

say "4: boot the newest snapshot from the grub.cfg swctl wrote"
# grub's default its first snapshot entry (phase 3's last step): the
# snapshot's own kernel, root and swmount, which makes / an overlay of it.
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/4-snapshot"
if ! grep -aq '^swmount: booting a snapshot' "$OUT/4-snapshot/serial.log"
then
    die "the boot from grub's default entry was not a snapshot's on an overlay (4-snapshot/serial.log)"
fi
say "5: swctl upgrade again (the same world): every line's image kept"
# On the image (the guest has no network to fetch a world by): the lines
# as before, each line's image kept, no other.
on_image "$OUT/5-upgrade.fstab" upgrade
if ! cmp -s "$OUT/3-after.fstab" "$OUT/5-upgrade.fstab"
then
    die "/etc/sw/fstab after swctl upgrade to the same world is not what it was (3-after.fstab, 5-upgrade.fstab)"
fi
image_named() {
    local src
    fs_str "$1" source src
    if ! grep -qxF "${src##*/}" "$OUT/5-upgrade.fstab.images"
    then
        die "swctl upgrade deleted $src, which /etc/sw/fstab names"
    fi
}
table_load t "$OUT/5-upgrade.fstab"
table_each "$t" image_named
dlcall mnt_free_table "$t"
if test "$(wc -l < "$OUT/5-upgrade.fstab.images")" != "$(lines_of "$OUT/5-upgrade.fstab")"
then
    die "$(wc -l < "$OUT/5-upgrade.fstab.images") images after swctl upgrade, for $(lines_of "$OUT/5-upgrade.fstab") lines"
fi

say "PASS: upgrade${FROM:+ from $FROM by its own swctl, vim kept} ($(lines_of "$OUT/1-upgrade.fstab") packages), add vim ($(lines_of "$OUT/2-add-vim.fstab")), add world ($(lines_of "$OUT/2-add-world.fstab")), booted; remove world, undo and redo on the running system with its own swctl ($(lines_of "$OUT/3-before.fstab") packages), vim kept; the newest snapshot booted from swctl's grub.cfg; upgrade again, every line's image kept ($(wc -l < "$OUT/5-upgrade.fstab.images"))"
