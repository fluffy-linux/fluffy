#!/usr/bin/env bash
# install-test.sh: swctl on a VM, from the world TAG of the registry.
#
#   1. A bare image given what an installed system starts as (swctl
#      upgrade: the package system, its group's, and all it needs) boots.
#   2. swctl add vim, then add world, on the image; it boots.
#   3. On the running system, with the world's own swctl: remove
#      world, add it again and remove it, each live as a new generation
#      (nitro, PID 1, re-executed into a new mount namespace, every
#      running service readopted, unchanged mounts carried over); a
#      refused change and a no-op change, neither leaving a snapshot; a
#      second swctl waiting for the first's lock; a change killed after
#      its commit made live by the next swctl; one mount more for which,
#      the older generations' sessions given it too, kept by them after
#      it is removed; five snapshots kept; a new linux mounted, its
#      kernel the next boot's; the kernel's own module
#      requests (CONFIG_MODPROBE_PATH);
#      every mount of PID 1 shared but /sw's.  journald, through every
#      generation, the same process taking a service's stream, its lines
#      labelled by the service's cgroup; journald killed (kill -9),
#      every line kept; /var/log/journal without copy-on-write; a
#      service's child kept in its cgroup through the generations and
#      killed when the service stops.
#   4. swctl add which killed just before the rename of /etc/sw/fstab;
#      the guest stopped at once.
#   5. Booted again: the old selection, whole.  Then swctl add which
#      killed just after the rename; the guest stopped at once.
#   6. Booted again: the new selection, whole.  Then which removed, and
#      grub's default made the newest snapshot.
#   7. The newest snapshot booted from swctl's grub.cfg, on an overlay.
#   8. swctl upgrade to the same world, on the image: nothing changes.
#   9. An image /etc/sw/fstab names spoiled: swmount, as PID 1, halts,
#      saying to boot a snapshot.
#
# "Whole" means /etc/sw/fstab, PID 1's /sw tree, the images it names,
# /swmount and grub.cfg's linux agree, and every image /etc/sw/fstab
# names is in /var/sw.
#
# With --from FROM (CI's: the branch's last native world, the build's
# native-1), the bare image is upgraded to the world FROM instead, vim
# added by hand with its own swctl, and then upgraded to TAG by its own
# swctl (FROM's), as an installed system is, each in the image, booted
# (its swctl is built for it, not for the host): every line then names
# the image TAG's world has for it, the images no line names deleted, vim
# kept still, and it boots.  The guest's scripts carry the checkout's
# common.sh, which needs libfluffy in the world under test.
#
# With --light (the light lane's test, of a light world: NOTES, "Light: a
# small browser world first, the full world behind it"; the user,
# 2026-12-20: "Light mode should do a boot, add, remove"), only: the bare
# image upgraded to TAG and booted; vim added by the image's own swctl,
# booted, and booted again; vim removed by its own swctl, booted, and
# booted again: vim in the group default and its image in /var/sw after
# the add, neither after the remove.
#
# Usage: sudo ./install-test.sh [--out DIR] [--from FROM | --light] TAG
#
# Outputs, in DIR (default ./install-test): a directory per boot,
# boot-test.sh's (a guest.log of the guest's own checks in 3 to 6), each
# step's /etc/sw/fstab (N-STEP.fstab), its /var/sw's images
# (N-STEP.fstab.images) and the world installed (N-STEP.fstab.world),
# the guest's scripts (N-guest.sh, each guest-lib.sh first), and the
# image, 1-install/disk.img, kept after a failure.
#
# Environment: SIZE (the image's size, default 16G: world's images too),
# and boot-test.sh's (MEM, SMP...; GUEST_WAIT is 1800 s here unless
# given: a guard against a hung guest script alone, which under KVM
# takes well under a minute, and emulated, on a host without KVM,
# minutes).
set -euo pipefail
export GUEST_WAIT="${GUEST_WAIT:-1800}"

die() { echo "install-test: $*" >&2; exit 1; }
say() { echo "install-test: $*" >&2; }
usage() { sed -n '/^# Usage:/,/^# Outputs/{/^# Outputs/q; s/^# \{0,1\}//; p}' "$0" >&2; exit 2; }

OUT="$PWD/install-test"
FROM="" LIGHT=""
while test $# -gt 0
do
    case "$1" in
        --out) OUT="${2:?}"; shift 2 ;;
        --from) FROM="${2:?}"; shift 2 ;;
        --light) LIGHT=1; shift ;;
        -h|--help) usage ;;
        -*) usage ;;
        *) break ;;
    esac
done
if test $# -ne 1 || { test -n "$FROM" && test -n "$LIGHT"; }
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

# on_image [--to TAG] FILE [ARG...]: swctl ARGs run on the image's root
# (which writes its grub.cfg, by the boot test's settings, and its
# /swmount): this checkout's swctl, compiled; with --to, its one source
# (/etc/sw/*.fstab.image) pointed first at the world TAG of the same
# registry.  (The image's own swctl runs in the image, booted: own.)  Then the root's /etc/sw/fstab written
# as FILE (by libmount), its /var/sw's images named in FILE.images, and
# the world it installed (/var/sw/fstab, its bytes) copied to FILE.world.
# In a mount namespace of their own, so nothing they mount reaches any
# other.
on_image() {
    local to=""
    while true
    do
        case "$1" in
            --to) to="${2:?}"; shift 2 ;;
            *) break ;;
        esac
    done
    unshare -m --propagation private bash -s "$REPO" "$IMG" "$to" "$@" << "EOF"
set -euo pipefail
repo="$1" img="$2" to="$3" out="$4"
shift 4
source "$repo/common.sh"
loop="" mnt="$(mktemp -d)"
cleanup() {
    if mountpoint -q "$mnt"
    then
        umount "$mnt"
    fi
    rmdir "$mnt"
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
if test $# -gt 0
then
    swctl="$out.swctl"
    build_swctl "$swctl"
    FLUFFY="$mnt" "$swctl" "$@"
    rm -f "$swctl"
fi
table_load t "$mnt/etc/sw/fstab"
table_save "$t" "$out"
images=("$mnt"/var/sw/*.erofs)
if ! test -e "${images[0]}"
then
    images=()
fi
printf '%s\n' "${images[@]##*/}" > "$out.images"
cp "$mnt/var/sw/fstab" "$out.world"
EOF
}

# in_group FSTAB GROUP NAME: whether FSTAB's group GROUP has the package
# NAME (common.sh's groups_of: the groups replaced keep marks).
in_group() {
    local t m
    local -A g=()
    table_load t "$1"
    groups_of g "$t"
    dlcall mnt_free_table "$t"
    for m in ${g[$2]:-}
    do
        if test "$m" == "$3"
        then
            return 0
        fi
    done
    return 1
}
# lines_of FSTAB: how many packages' lines FSTAB has (a group's line has
# no image).
lines_of() {
    local t n=0
    count_line() {
        if ! fs_is_group "$1"
        then
            n=$(( n + 1 ))
        fi
    }
    table_load t "$1"
    table_each "$t" count_line
    dlcall mnt_free_table "$t"
    echo "$n"
}

# world_has FS: whether the line FS names the image the world installed
# (the global world, a file) has for its mount point; dies if not.  A
# group's line names none.
world_has() {
    local tgt src want
    if fs_is_group "$1"
    then
        return 0
    fi
    fs_str "$1" target tgt
    fs_str "$1" source src
    fstab_source want "$world" "$tgt"
    if test "${src##*/}" != "${want##*/}"
    then
        die "$tgt mounts ${src##*/}; the world has ${want:-no line for it}"
    fi
}

# own DIR ARG...: the image booted (boot-test.sh, its network on), and
# its own swctl, as the installed system runs it, run with ARGs there by
# the guest's script, which fails the boot test unless it succeeds; the
# boot's logs in DIR.
own() {
    local script="$1.sh"
    mkdir -p "$1"
    printf '#!/sw/bash/bin/bash\nset -eu\n/sw/swctl/bin/swctl%s\n' "$(printf ' %q' "${@:2}")" > "$script"
    "$REPO/boot-test.sh" --image "$IMG" --net --out "$1" --guest "$script"
}

# on_root SCRIPT: the bash SCRIPT run with the image's root mounted, its
# path as $1 (and the checkout's as $2, for its common.sh), in a mount
# namespace of its own.
on_root() {
    unshare -m --propagation private bash -s "$REPO" "$IMG" "$1" << "EOF"
set -euo pipefail
repo="$1" img="$2" script="$3"
source "$repo/common.sh"
loop="" mnt="$(mktemp -d)"
cleanup() {
    if mountpoint -q "$mnt"
    then
        umount "$mnt"
    fi
    rmdir "$mnt"
    if test -n "$loop"
    then
        losetup -d "$loop"
    fi
}
trap cleanup EXIT
attach_image loop "$img"
mount -o subvol=@ "${loop}p2" "$mnt"
bash -c "$script" bash "$mnt" "$repo"
EOF
}

# vim_image VAR FSTAB: into VAR, the image FSTAB's line of vim-core (vim's
# program; vim itself is empty) names, when FSTAB.images (on_image's) has
# it.
vim_image() {
    local -n img="$1"
    local src=""
    fstab_source src "$2" /sw/vim-core
    img="${src##*/}"
    test -n "$img" && grep -qxF -- "$img" "$2.images"
}

if test -n "$LIGHT"
then
    say "1: swctl upgrade to $TAG, on a bare image; it boots"
    "$REPO/boot-test.sh" --install "$TAG" --keep --out "$OUT/1-install"
    on_image "$OUT/1-install.fstab"
    say "2: its own swctl adds vim, booted; it boots"
    own "$OUT/2-own-add-vim" add vim
    on_image "$OUT/2-add-vim.fstab"
    vim=""
    if ! in_group "$OUT/2-add-vim.fstab" default vim || ! vim_image vim "$OUT/2-add-vim.fstab"
    then
        die "vim isn't in the group default, or its image isn't in /var/sw, after swctl add vim"
    fi
    "$REPO/boot-test.sh" --image "$IMG" --out "$OUT/2-add-vim"
    say "3: its own swctl removes vim, booted; it boots"
    own "$OUT/3-own-remove-vim" remove vim
    on_image "$OUT/3-remove-vim.fstab"
    if in_group "$OUT/3-remove-vim.fstab" default vim || grep -qxF -- "$vim" "$OUT/3-remove-vim.fstab.images"
    then
        die "vim is in the group default, or its image ($vim) in /var/sw, after swctl remove vim"
    fi
    "$REPO/boot-test.sh" --image "$IMG" --out "$OUT/3-remove-vim"
    say "PASS: $TAG installed ($(lines_of "$OUT/1-install.fstab") packages), vim added ($(lines_of "$OUT/2-add-vim.fstab")) and removed ($(lines_of "$OUT/3-remove-vim.fstab")) by its own swctl, booted each time"
    exit 0
fi

if test -z "$FROM"
then
    say "1: swctl upgrade to $TAG, on a bare image"
    "$REPO/boot-test.sh" --install "$TAG" --keep --out "$OUT/1-install"
    on_image "$OUT/1-upgrade.fstab"
else
    say "1: swctl upgrade to $FROM, on a bare image; vim kept, by its own swctl; then its own swctl upgrades it to $TAG"
    "$REPO/boot-test.sh" --install "$FROM" --keep --out "$OUT/1-install"
    own "$OUT/1-own-add-vim" add vim
    on_image "$OUT/1-install.fstab"
    if ! in_group "$OUT/1-install.fstab" default vim
    then
        die "vim isn't in the group default after $FROM's swctl add vim"
    fi
    on_image --to "$TAG" "$OUT/1-point.fstab"
    own "$OUT/1-own-upgrade" upgrade
    on_image "$OUT/1-upgrade.fstab"
    if ! in_group "$OUT/1-upgrade.fstab" default vim
    then
        die "vim, added by hand, isn't in the group default after the upgrade from $FROM"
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
    # Its own swctl's two changes on the running system left a snapshot
    # each, add's then upgrade's; step 3 counts its own changes'
    # snapshots from none, so these go once seen.
    if ! on_root 's=("$1"/.snapshots/*.swctl-*)
        test "${#s[@]}" == 2 && [[ "${s[0]}" == *.swctl-add && "${s[1]}" == *.swctl-upgrade ]] &&
            btrfs -q subvolume delete "${s[@]}"'
    then
        die "not the two snapshots of its own swctl add vim and upgrade, or they weren't deleted"
    fi
fi
# No /etc/fstab: the kernel mounts / read-write from grub's line.
if ! on_root 'test ! -e "$1/etc/fstab" && grep -q "init=/swmount rw" "$1/boot/grub/grub.cfg"'
then
    die "the image has an /etc/fstab, or its grub.cfg doesn't boot init=/swmount rw"
fi

say "2: swctl add vim, then swctl add world"
# (And ctypes-sh, which the guest's scripts read fstabs with: no system has
# it by itself.)
on_image "$OUT/2-add-vim.fstab" add vim ctypes-sh
if ! in_group "$OUT/2-add-vim.fstab" default vim
then
    die "vim isn't in the group default after swctl add vim"
fi
on_image "$OUT/2-add-world.fstab" add world
if ! in_group "$OUT/2-add-world.fstab" default world
then
    die "world isn't in the group default after swctl add world"
fi
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/2-add-world"

say "3: on the running system: remove world, add and remove it again, refused and no-op changes, one cut short, a new linux"
on_image "$OUT/3-before.fstab"
if ! in_group "$OUT/3-before.fstab" system system
then
    die "the image's group system holds no package system"
fi
# The guest scripts' helpers, the start of each (N-guest.sh).  Builtins,
# coreutils, util-linux's tools, kmod's, iproute2's ip and nitroctl alone
# (what the kept set has).
cat > "$OUT/guest-lib.sh" << "EOF"
#!/sw/bash/bin/bash
set -u
swctl=/sw/swctl/bin/swctl
# (fstabs read and written by libmount and libfluffy, through ctypes.sh,
# as the image has them (step 2 adds ctypes-sh, swctl NEEDS libfluffy): the
# checkout's common.sh, put here in its place, below.)
# @common.sh@
sw=/proc/1/root/sw
fail() { echo "FAIL: $*"; exit 1; }
# journalctl's pager off: the guest has no terminal to page on.
export SYSTEMD_PAGER=cat
packages() { local d=("$sw"/*); echo "${#d[@]}"; }
# PID 1, nitro, the same process throughout: its start time (the 22nd
# field of /proc/1/stat, after its name in parentheses), as at first.
pid1_start() { local f; read -r -a f <<< "$(< /proc/1/stat)"; echo "${f[21]}"; }
pid1_was="$(pid1_start)"
pid1_same() { test "$(pid1_start)" == "$pid1_was"; }
# ns PID: PID's mount namespace.
ns() { readlink "/proc/$1/ns/mnt"; }
# dev PATH: the device PATH is on (a package's: its erofs superblock's,
# one for each mount of an image made anew, which a clone of the mount
# and a namespace's copy of it share).
dev() { stat -L -c %d "$1"; }
# erofs_mounts MOUNTINFO...: each erofs mount the mountinfo files list,
# as "MAJ:MIN SOURCE" (proc(5): the type and source follow the "-").
erofs_mounts() {
    local -a f
    local i
    cat -- "$@" 2> /dev/null | while read -r -a f
    do
        for (( i = 6; i + 2 < ${#f[@]}; i++ ))
        do
            if test "${f[i]}" == -
            then
                if test "${f[i+1]}" == erofs
                then
                    echo "${f[2]} ${f[i+2]}"
                fi
                break
            fi
        done
    done
}
# sbs: how many erofs superblocks there are, each /sys/fs/erofs/MAJ:MIN:
# one for each mount of an image made anew.
sbs() {
    local -a s=(/sys/fs/erofs/*:*)
    if test -e "${s[0]}"
    then
        echo "${#s[@]}"
    else
        echo 0
    fi
}
# sbs_of NAME: how many erofs superblocks are of the image file NAME, by
# the mounts of every mount namespace a process is in; one no process
# mounts counted too (it may be NAME's).
sbs_of() {
    local p m src f n=0
    local -A spaces=() named=() first=()
    for p in /proc/[0-9]*
    do
        # Each namespace's mounts through its lowest-PID process with a
        # program (not a kernel thread, whose mountinfo is empty), the
        # longest-lived: the last one seen was mostly a kernel thread
        # (/proc's names in text order: 99 after 1908), and the boot
        # generation's mounts then counted as no one's (build 358: every
        # image of world, "274 erofs superblocks").
        if test -e "$p/exe" && m="$(readlink "$p/ns/mnt" 2> /dev/null)"
        then
            if test -z "${spaces[$m]:-}" || (( ${p#/proc/} < ${first[$m]} ))
            then
                spaces["$m"]="$p/mountinfo"
                first["$m"]="${p#/proc/}"
            fi
        fi
    done
    while read -r m src
    do
        named["$m"]="${src##*/}"
    done < <(erofs_mounts "${spaces[@]}")
    for f in /sys/fs/erofs/*:*
    do
        if test -e "$f" && test "${named[${f##*/}]:-$1}" == "$1"
        then
            n=$(( n + 1 ))
        fi
    done
    echo "$n"
}
# unnamed_holders: what holds the erofs superblocks no process's mount
# namespace mounts (sbs_of counts them as maybe NAME's): every mapping
# (/proc/PID/maps: its device is the superblock's MAJ:MIN, in hex) and
# every open file of one, and every mount namespace a process holds
# open but isn't in (a file descriptor on /proc/PID/ns/mnt or the like).
# A failure's evidence only: a superblock with no mount is held by one
# of these, or by the kernel.
unnamed_holders() {
    local p m src f l dev rest hex n=0
    local -A spaces=() named=() unnamed=() in_ns=() first=()
    for p in /proc/[0-9]*
    do
        if test -e "$p/exe" && m="$(readlink "$p/ns/mnt" 2> /dev/null)"
        then
            if test -z "${spaces[$m]:-}" || (( ${p#/proc/} < ${first[$m]} ))
            then
                spaces["$m"]="$p/mountinfo"
                first["$m"]="${p#/proc/}"
            fi
            in_ns["$m"]=1
        fi
    done
    while read -r m src
    do
        named["$m"]=1
    done < <(erofs_mounts "${spaces[@]}")
    for f in /sys/fs/erofs/*:*
    do
        f="${f##*/}"
        if test -z "${named[$f]:-}"
        then
            printf -v hex '%02x:%02x' "${f%%:*}" "${f#*:}"
            unnamed["$hex"]="$f"
            n=$(( n + 1 ))
        fi
    done
    echo "unnamed erofs superblocks: $n of $(sbs); mount namespaces with a process: ${#spaces[@]}"
    for m in "${!spaces[@]}"
    do
        echo "namespace $m read through ${spaces[$m]}: $(erofs_mounts "${spaces[$m]}" | wc -l) erofs mounts, $(wc -l < "${spaces[$m]}" 2> /dev/null) lines"
    done
    for f in "${!unnamed[@]}"
    do
        f="${unnamed[$f]}"
        echo "one unnamed, $f: in the mountinfo of $(grep -l " $f " /proc/[0-9]*/mountinfo 2> /dev/null | wc -l) processes, e.g. $(grep -l " $f " /proc/[0-9]*/mountinfo 2> /dev/null | head -n 3 | tr '\n' ' ')"
        grep -h " $f " /proc/[0-9]*/mountinfo 2> /dev/null | head -n 2
        break
    done
    for p in /proc/[0-9]*
    do
        while read -r _ _ _ dev _ rest
        do
            if test -n "${unnamed[$dev]:-}"
            then
                echo "maps: ${p#/proc/} $(< "$p/comm") ${unnamed[$dev]} $rest"
            fi
        done < "$p/maps" 2> /dev/null | sort -u | head -n 5
        for f in "$p"/fd/*
        do
            l="$(readlink "$f" 2> /dev/null)" || continue
            case "$l" in
                mnt:\[*\])
                    if test -z "${in_ns[$l]:-}"
                    then
                        echo "fd: ${p#/proc/} $(< "$p/comm") ${f##*/} -> $l (no process in it)"
                    fi ;;
                /*)
                    dev="$(stat -L -c '%Hd:%Ld' "$f" 2> /dev/null)" || continue
                    printf -v hex '%02x:%02x' "${dev%%:*}" "${dev#*:}"
                    if test -n "${unnamed[$hex]:-}"
                    then
                        echo "fd: ${p#/proc/} $(< "$p/comm") ${f##*/} -> $l (${unnamed[$hex]})"
                    fi ;;
            esac
        done
    done 2> /dev/null | head -n 200
    echo "threads in another mount namespace than their process: $(for p in /proc/[0-9]*; do m="$(readlink "$p/ns/mnt" 2> /dev/null)"; for t in "$p"/task/*; do test "$(readlink "$t/ns/mnt" 2> /dev/null)" != "$m" && echo "${t#/proc/}"; done; done 2> /dev/null | head -n 20 | tr '\n' ' ')"
    echo "nsfs mounts: $(cat /proc/[0-9]*/mountinfo 2> /dev/null | grep -c ' - nsfs ')"
    /sw/util-linux-core/bin/lsns -t mnt 2> /dev/null | head -n 20
    sleep 30
    echo "unnamed erofs superblocks 30 s later: $(sbs_of /none) of $(sbs)"
}
# image_name PATH: the file name of the image the package mounted on PATH
# (in PID 1's mount namespace, or one it shares) is from: its mount's
# source, the image's path as swmount mounted it.
image_name() {
    local d m src name=""
    d="$(stat -L -c %Hd:%Ld "$1")"
    # Every line read, none left: the guest's script runs with SIGPIPE
    # ignored (nitro gives every service that, as systemd does), so an
    # early return here made erofs_mounts' echo fail loudly on each line
    # still to come ("echo: write error: Broken pipe", thousands of them
    # with world).
    while read -r m src
    do
        if test "$m" == "$d" && test -z "$name"
        then
            name="${src##*/}"
        fi
    done < <(erofs_mounts /proc/1/mountinfo)
    if test -n "$name"
    then
        echo "$name"
    fi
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
# snapshots: how many snapshots swctl has.
snapshots() {
    local s=(/.snapshots/*.swctl-*)
    if test -e "${s[0]}"
    then
        echo "${#s[@]}"
    else
        echo 0
    fi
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
# up, its PID, by name (nitroctl list's "UP NAME (pid PID)").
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
# program, nsenter into PID 1's mount namespace, from this script's (an
# old generation's).
login_sees() {
    /sw/util-linux-shell/bin/nsenter --mount=/proc/1/ns/mnt -- /sw/bash/bin/bash -c "test -e $1"
}
# live CHANGE...: swctl CHANGE run; fails unless it succeeded as a new
# generation: PID 1 the same process, in a namespace other than before,
# running the new tree's nitro, and every service it ran before and still
# runs the same process, in the namespace it was in.  What swctl said is
# left in said.
said=""
live() {
    local was name up
    local -A before=() after=() before_ns=()
    was="$(ns 1)"
    services before
    for name in "${!before[@]}"
    do
        before_ns["$name"]="$(ns "${before[$name]}")"
    done
    # (When each change starts and ends, by the guest's clock: on an
    # emulated machine they take far longer.)
    read -r up _ < /proc/uptime
    echo "swctl $*: at ${up} s"
    if ! said="$("$swctl" "$@" 2>&1)"
    then
        printf '%s\n' "$said"
        fail "swctl $* failed"
    fi
    # (A change says what it did, no more since 2026-12-18: whether it
    # went live is PID 1's namespace's to say, below; only a change
    # committed but not live says so.)
    if [[ "$said" == *"committed, not live"* ]]
    then
        printf '%s\n' "$said"
        fail "swctl $* made no new generation"
    fi
    read -r up _ < /proc/uptime
    echo "swctl $*: ${said//$'\n'/; } (done at ${up} s)"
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
# tree: PID 1's tree, each package's mount point and image name, sorted;
# fstab_tree FSTAB: FSTAB's lines the same way.
tree() {
    local m src d dev
    local -A name=()
    # PID 1's mounts read once, into a table by device, the first mount
    # of each (image_name's for one path): image_name for each package
    # would read them all again, 320 times with world, which took 22 s,
    # not 0.08, and minutes in an emulated guest (build 362's step 3).
    while read -r m src
    do
        if test -z "${name[$m]:-}"
        then
            name["$m"]="${src##*/}"
        fi
    done < <(erofs_mounts /proc/1/mountinfo)
    while read -r d dev
    do
        echo "/sw/${d##*/} ${name[$dev]:-}"
    done < <(stat -L -c '%n %Hd:%Ld' "$sw"/*) | LC_ALL=C sort
}
fstab_tree() {
    local t
    tree_line() {
        local src tgt
        if fs_is_group "$1"
        then
            return 0
        fi
        fs_str "$1" source src
        fs_str "$1" target tgt
        echo "$tgt ${src##*/}"
    }
    table_load t "$1"
    table_each "$t" tree_line | LC_ALL=C sort
    dlcall mnt_free_table "$t"
}
# image_has IMAGE PATH FILE: whether FILE is the image IMAGE's PATH, the
# same bytes (sha256sum: no answer is no), IMAGE mounted to look.
image_has() {
    local d sum r=1
    d="$(mktemp -d)"
    mount -t erofs -o ro "$1" "$d"
    if sum="$(sha256sum < "$3")" && test "$(sha256sum < "$d/$2")" == "$sum"
    then
        r=0
    fi
    umount "$d"
    rmdir "$d"
    return "$r"
}
# whole: the system agrees with its selection: PID 1's tree is
# /etc/sw/fstab's, every image /etc/sw/fstab names is in /var/sw,
# /swmount is its swmount image's bin/swmount, the running kernel's
# modules are its linux image's, and grub.cfg's entry boots that image;
# / is read-write with no /etc/fstab.
whole() {
    local swmount linux src t missing=0
    if test "$(tree)" != "$(fstab_tree /etc/sw/fstab)"
    then
        echo "PID 1's tree:"
        tree
        echo "/etc/sw/fstab:"
        fstab_tree /etc/sw/fstab
        fail "PID 1's tree is not /etc/sw/fstab's"
    fi
    image_there() {
        if fs_is_group "$1"
        then
            return 0
        fi
        fs_str "$1" source src
        if ! test -f "$src"
        then
            echo "missing: $src"
            missing=$(( missing + 1 ))
        fi
    }
    table_load t /etc/sw/fstab
    table_each "$t" image_there
    dlcall mnt_free_table "$t"
    if (( missing > 0 ))
    then
        fail "$missing images /etc/sw/fstab names are not in /var/sw"
    fi
    swmount="$(source_of /etc/sw/fstab /sw/swmount)"
    linux="$(source_of /etc/sw/fstab /sw/linux)"
    if ! test -f /swmount || test -L /swmount || ! image_has "$swmount" bin/swmount /swmount
    then
        fail "/swmount is not a file, its swmount image's bin/swmount"
    fi
    if test "$(image_name /run/kernel/modules)" != "${linux##*/}"
    then
        fail "the running kernel's modules are $(image_name /run/kernel/modules)'s, not ${linux##*/}'s"
    fi
    if ! [[ "$(< /boot/grub/grub.cfg)" == *"loopback loop0 /@$linux"* ]]
    then
        fail "grub.cfg's entry doesn't boot $linux"
    fi
    if test -e /etc/fstab || ! [[ "$(findmnt -n -o OPTIONS /)" == rw,* ]]
    then
        fail "there is an /etc/fstab, or / isn't read-write"
    fi
    echo "whole: /etc/sw/fstab ($(fstab_tree /etc/sw/fstab | wc -l) lines), PID 1's tree, the images in /var/sw, /swmount, the running kernel and grub agree"
}
# held CUT: whether the swctl CUT, started in a session of its own, is
# held: reading /etc/sw/grub.tail (a link to /proc/kmsg, whose reader
# waits for the kernel's next message: write_grub's, right after the
# commit), a process of its process group with /proc/kmsg open (swctl
# itself, which reads the file as it writes grub.cfg).
held() {
    local p stat fd
    local -a f
    for p in /proc/[0-9]*
    do
        if ! { stat="$(< "$p/stat")"; } 2> /dev/null
        then
            continue
        fi
        read -r -a f <<< "${stat##*) }"
        if test "${f[2]}" != "$1"
        then
            continue
        fi
        for fd in "$p"/fd/*
        do
            if test "$(readlink "$fd" 2> /dev/null)" == /proc/kmsg
            then
                return 0
            fi
        done
    done
    return 1
}
# hold_after_commit LOG CHANGE...: swctl CHANGE started in a session of
# its own (setsid: its PID is its process group's, killed whole), its
# output in LOG, and held right after its commit (held), its PID in cut;
# fails unless held within 60 s.
hold_after_commit() {
    local log="$1"
    shift
    ln -sfn /proc/kmsg /etc/sw/grub.tail
    setsid "$swctl" "$@" > "$log" 2>&1 &
    cut=$!
    for _ in $(seq 600)
    do
        if held "$cut"
        then
            return 0
        fi
        sleep 0.1
    done
    cat "$log"
    fail "swctl $* wasn't held after its commit"
}
# checking PID: whether swctl (PID) waits for a child (the kernel's
# do_wait): its check of the change's tree, the one child swctl add makes
# before its commit (it says nothing since 2026-12-18).
checking() {
    local w=""
    { read -r w < "/proc/$1/wchan"; } 2> /dev/null
    test "$w" == do_wait
}
# kill_before_commit LOG CHANGE...: swctl CHANGE started in a session of
# its own, killed (SIGKILL, its process group) the moment its check has
# mounted the new tree (its check's child come and gone), which is just before
# the commit's sync and rename.  A writer keeps / busy, so that the sync
# takes long and the kill lands in it.  Fails if swctl ends first.
kill_before_commit() {
    local log="$1" writer seen="" rc=0
    shift
    setsid /sw/bash/bin/bash -c 'while true
        do
            dd if=/dev/zero of=/root/install-test-dirty bs=1M count=200 conv=notrunc status=none
        done' &
    writer=$!
    sleep 1
    true > "$log"
    setsid "$swctl" "$@" > "$log" 2>&1 &
    cut=$!
    while test -e "/proc/$cut"
    do
        if checking "$cut"
        then
            seen=1
        elif test -n "$seen"
        then
            break
        fi
    done
    kill -KILL -- -"$cut" 2> /dev/null
    wait "$cut" || rc=$?
    kill -- -"$writer"
    wait "$writer"
    rm -f /root/install-test-dirty
    if test "$rc" == 0
    then
        cat "$log"
        fail "swctl $* finished before it was killed"
    fi
}
EOF
# (The checkout's common.sh in its place: the guest's scripts carry it.)
sed -i -e "/^# @common.sh@$/{r $REPO/common.sh" -e 'd}' "$OUT/guest-lib.sh"
cat "$OUT/guest-lib.sh" - > "$OUT/3-guest.sh" << "EOF"
# With world, as step 2 left it: its services running since boot
# (dbus's).
whole
before="$(packages)"
if ! test -d "$sw/gcc-core/bin" || ! up dbus
then
    fail "no /sw/gcc-core/bin, or dbus not running, at boot with world"
fi
if test "$(snapshots)" != 0
then
    fail "$(snapshots) snapshots before any change on the running system"
fi

# The kernel's own module requests (CONFIG_MODPROBE_PATH): a sit tunnel
# made with ip has the kernel ask for its module (request_module), which
# it loads with /sw/kmod-core/bin/modprobe.  (The tunnel has its own ends:
# sit, loaded, makes sit0, which has none.)
if test "$(< /proc/sys/kernel/modprobe)" != /sw/kmod-core/bin/modprobe
then
    fail "the kernel's modprobe is $(< /proc/sys/kernel/modprobe)"
fi
if lsmod | grep -q '^sit '
then
    fail "sit is loaded before any sit tunnel"
fi
echo "lsmod before: $(lsmod | grep -c .) lines, no sit"
if ! ip link add name t0 type sit local 192.0.2.1 remote 192.0.2.2
then
    fail "ip link add name t0 type sit failed"
fi
echo "lsmod after: $(lsmod | grep -E '^(sit|tunnel4|ip_tunnel) ' | tr -s ' ' | tr '\n' ';')"
if ! lsmod | grep -q '^sit '
then
    fail "the kernel's request for sit loaded nothing"
fi
ip link del t0
echo "kernel module request: /proc/sys/kernel/modprobe is /sw/kmod-core/bin/modprobe; sit loaded for ip link add type sit"

# The journal on disk, made without copy-on-write (lsattr's C).
if ! [[ "$(lsattr -d /var/log/journal)" == *C*" /var/log/journal" ]]
then
    fail "/var/log/journal is copy-on-write: $(lsattr -d /var/log/journal)"
fi
# Two services of this test's, started before any change: a ticker,
# writing a numbered line every 0.2 s (its count in /run), and one whose
# run leaves a child in its cgroup.  Both must keep running through every
# generation, readopted like any service; journald too, the same
# process, still taking the ticker's stream.
mkdir -p /etc/nitro/install-test-ticker /etc/nitro/install-test-child
cat > /etc/nitro/install-test-ticker/run << "E2"
#!/sw/bash/bin/bash
i=0
while true
do
    i=$(( i + 1 ))
    echo "tick $i"
    echo "$i" > /run/install-test-ticker
    /sw/coreutils/bin/sleep 0.2
done
E2
cat > /etc/nitro/install-test-child/run << "E2"
#!/sw/bash/bin/bash
/sw/coreutils/bin/sleep infinity &
echo $! > /run/install-test-child
exec /sw/coreutils/bin/sleep infinity
E2
chmod 755 /etc/nitro/install-test-ticker/run /etc/nitro/install-test-child/run
nitroctl rescan
nitroctl start install-test-ticker
nitroctl start install-test-child
for _ in $(seq 50)
do
    if test -s /run/install-test-child
    then
        break
    fi
    sleep 0.1
done
journald="$(nitroctl pidof journald)" ticker="$(nitroctl pidof install-test-ticker)"
child_run="$(nitroctl pidof install-test-child)" child="$(< /run/install-test-child)"
child_cg=/sys/fs/cgroup/system.slice/install-test-child.service
if test "$(< "/proc/$child/cgroup")" != "0::/system.slice/install-test-child.service"
then
    fail "install-test-child's child $child is in $(< "/proc/$child/cgroup"), not its service's cgroup"
fi
echo "before the generations: journald $journald, the ticker $ticker, install-test-child $child_run and its child $child in its cgroup"

# Started before any change, outside nitro: a process of its own session
# (setsid), and a login's stand-in, in PID 1's namespace then.
setsid sleep 1000 &
outside=$!
/sw/util-linux-shell/bin/nsenter --mount=/proc/1/ns/mnt -- sleep 1000 &
session=$!
# Until both are sleep (nsenter in PID 1's namespace by then), up to
# 120 s: emulated, an exec takes long, and one landing after remove
# world would be in its generation.
for _ in $(seq 1200)
do
    a="" b=""
    read -r a < "/proc/$outside/comm" 2> /dev/null
    read -r b < "/proc/$session/comm" 2> /dev/null
    if test "$a" == sleep && test "$b" == sleep
    then
        break
    fi
    sleep 0.1
done
declare -A boot=()
services boot
linux_dev="$(dev "$sw/linux")"
gcc_img="$(source_of /etc/sw/fstab /sw/gcc-core)"

live remove world
removed="$(packages)"
if test -e "$sw/gcc-core" || new_sees /sw/gcc-core || login_sees /sw/gcc-core
then
    fail "PID 1, a new service or a new login sees /sw/gcc-core after swctl remove world"
fi
# Running services, and the processes outside nitro, keep the tree they
# started on: world's.  (dhcpcd's, chrooted, has no /sw.)
for name in "${!boot[@]}"
do
    if test -n "$(nitroctl pidof "$name" 2> /dev/null)" && test -d "/proc/${boot[$name]}/root/sw" &&
        ! test -d "/proc/${boot[$name]}/root/sw/gcc-core/bin"
    then
        fail "$name, started before swctl remove world, lost /sw/gcc-core"
    fi
done
for p in "$outside" "$session" $$
do
    if ! test -d "/proc/$p/root/sw/gcc-core/bin"
    then
        fail "$p, started before swctl remove world outside nitro, lost /sw/gcc-core"
    fi
done
if ! down dbus
then
    fail "dbus, uninstalled by swctl remove world, still runs"
fi
if test -e "$gcc_img"
then
    fail "gcc's image not deleted from /var/sw after swctl remove world"
fi
if test "$(dev "$sw/linux")" != "$linux_dev"
then
    fail "PID 1's /sw/linux is not the boot's mount after swctl remove world"
fi
whole
running "after swctl remove world"
# The services started at boot (journald, udevd, the getty) still run
# on world's tree: nitro marks them pending a restart (nitroctl list's
# "(pending restart)"), and swctl's last line counts them and names the
# fix.  (Not compared with nitroctl list's count now: dbus, removed, may
# have been stopping still when swctl counted.)
pending() {
    [[ "$(nitroctl list "$1")" == *" (pending restart)" ]]
}
said_pending="${said##*$'\n'}"
if ! [[ "$said_pending" =~ ^([0-9]+)\ services\ pending\ restart:\ \'nitroctl\ list\'\ to\ list,\ \'nitroctl\ restart-pending\'\ to\ restart$ ]] ||
    test "${BASH_REMATCH[1]}" -lt 2
then
    fail "swctl remove world's last line doesn't count the services pending restart: $said"
fi
if ! pending udevd || ! pending journald
then
    nitroctl list
    fail "nitroctl list doesn't mark udevd and journald pending restart after swctl remove world"
fi
echo "after remove world: \"$said_pending\"; udevd and journald marked: $(nitroctl list udevd); $(nitroctl list journald)"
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
if test "$(ns "$(nitroctl pidof udevd)")" != "$(ns 1)" || pending udevd
then
    fail "udevd, restarted, isn't in the newest generation, or is still marked pending restart: $(nitroctl list udevd)"
fi

# World added again, live at once: its images put back in /var/sw as a
# download would leave them, each with its sha256 in its xattr, from the
# snapshot before remove world.  (The guest has no network.)
snaps=(/.snapshots/*.swctl-remove)
cp -a --update=none --reflink=always "${snaps[0]}"/var/sw/*.erofs /var/sw/
live add world
if ! test -d "$sw/gcc-core/bin" || ! test -f "$gcc_img" || ! new_sees /sw/gcc-core/bin || ! login_sees /sw/gcc-core/bin
then
    fail "no /sw/gcc-core/bin for PID 1, a new service or a login, or no gcc image in /var/sw, after swctl add world"
fi
if ! up dbus || test "$(ns "$(nitroctl pidof dbus)")" != "$(ns 1)"
then
    fail "dbus, installed by swctl add world, isn't running in the newest generation"
fi
whole
running "after swctl add world"
live remove world
if test "$(packages)" != "$removed" || test -e "$sw/gcc-core" || test -e "$gcc_img" || ! down dbus
then
    fail "$(packages) packages after swctl remove world again ($removed without world), or gcc or dbus still there"
fi
whole
running "after swctl remove world again"

# A read-only snapshot of / before each change: remove world, add world,
# remove world; the one before the first has world and its own images, the
# one before the second hasn't.
snaps=(/.snapshots/*.swctl-*)
if ! [[ "${#snaps[@]}" == 3 && "${snaps[0]}" == *.swctl-remove && "${snaps[1]}" == *.swctl-add && "${snaps[2]}" == *.swctl-remove ]]
then
    fail "snapshots after remove, add and remove world: ${snaps[*]}"
fi
if ! source_of "${snaps[0]}/etc/sw/fstab" /sw/world > /dev/null || ! test -f "${snaps[0]}$gcc_img" ||
    source_of "${snaps[1]}/etc/sw/fstab" /sw/world > /dev/null
then
    fail "${snaps[0]} has no world or gcc image of its own, or ${snaps[1]} has world"
fi
if { true > "${snaps[0]}/etc/sw/written"; } 2> /dev/null
then
    fail "${snaps[0]} is writable"
fi
# which's image kept for the changes after, outside /var/sw (which swctl
# keeps as its fstab says), as a download would leave it (cp -a).
which_img="$(source_of "${snaps[0]}/etc/sw/fstab" /sw/which)"
cp -a "${snaps[0]}$which_img" /root/install-test-which
echo "$which_img" > /root/install-test-which.path

# A change whose tree won't mount is refused before its commit, and
# leaves no snapshot: which's image spoiled (its first 4 KiB, the
# erofs superblock among them), swctl add which fails at its check.
cp -a /root/install-test-which "$which_img"
dd if=/dev/zero of="$which_img" bs=4096 count=1 conv=notrunc status=none
fstab_was="$(< /etc/sw/fstab)" was="$(ns 1)" n="$(snapshots)"
if out="$("$swctl" add which 2>&1)"
then
    fail "swctl add which, its image spoiled, succeeded"
fi
if ! [[ "$out" == *"the new tree doesn't mount"* ]]
then
    printf '%s\n' "$out"
    fail "swctl add which, its image spoiled, failed otherwise than at its check"
fi
if test "$(< /etc/sw/fstab)" != "$fstab_was" || test "$(ns 1)" != "$was" || test -e "$sw/which" ||
    test "$(snapshots)" != "$n" || test -e /etc/sw/fstab.new
then
    fail "swctl add which, refused, changed /etc/sw/fstab, the generation or the tree, left a snapshot ($(snapshots), $n before) or its new fstab"
fi
echo "refused, no snapshot left: ${out##*$'\n'}"
running "after a refused swctl add which"

# A change that changes nothing takes no snapshot, and makes no new
# generation: vim is in the group default already.
noop() {
    n="$(snapshots)" was="$(ns 1)"
    if ! out="$("$swctl" add vim 2>&1)" || test "$out" != "vim is already installed" ||
        test "$(snapshots)" != "$n" || test "$(ns 1)" != "$was"
    then
        printf '%s\n' "$out"
        fail "swctl add vim, in default already, changed something, took a snapshot or made a generation"
    fi
    echo "no-op, no snapshot, no generation: ${out##*$'\n'}"
}
noop

# The base is the group system's: a plain swctl remove system, aimed at
# the group default, is refused, naming the group it is in, and changes
# nothing (the user, 2026-12-12: "This prevents swctl remove system unless
# they say swctl remove --group system system").
if out="$("$swctl" remove system 2>&1)" || ! [[ "$out" == *"not in the group default but in: system"* ]] ||
    test "$(snapshots)" != "$n" || test "$(< /etc/sw/fstab)" != "$fstab_was"
then
    printf '%s\n' "$out"
    fail "swctl remove system wasn't refused naming its group, or changed something"
fi
echo "refused, the base in its group: ${out##*$'\n'}"

# A change committed but not made live, made live by the next swctl: swctl
# add which (its image as downloaded) held right after its commit, a
# second swctl waiting for its lock, naming its PID; the first killed, so
# its change is committed and not live; the second, which has nothing to
# change itself, then makes it live.
cp -a /root/install-test-which "$which_img"
hold_after_commit /run/install-test-cut.log add which
if ! source_of /etc/sw/fstab /sw/which > /dev/null || test -e "$sw/which"
then
    fail "swctl add which, held after its commit, has no which in /etc/sw/fstab, or which is live"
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
was="$(ns 1)"
rm /etc/sw/grub.tail
kill -KILL -- -"$cut"
wait "$cut"
if ! wait "$next" || ! [[ "$(< /run/install-test-next.log)" == *"waiting for swctl PID $cut"* ]]
then
    cat /run/install-test-next.log
    fail "the next swctl didn't wait for PID $cut, or failed"
fi
if ! [[ "$(< /run/install-test-next.log)" == *$'\nwhich added\n'* ]] ||
    test "$(ns 1)" == "$was" || ! test -x "$sw/which/bin/which"
then
    cat /run/install-test-next.log
    fail "the next swctl didn't make the committed change live"
fi
echo "committed, not live, then: $(tail -n 1 /run/install-test-next.log)"
noop
whole
running "after a change cut short"

# A change costs what it changes: swctl add which (which NEEDS glibc
# alone) takes one mount more, every other package's mount carried over
# (glibc's the same superblock), and the older generations given which
# share it; it is freed once no generation has which.  (The count of all
# erofs superblocks changes as older generations end: an add that brings
# world back gives world to udevd's, below.)
live remove which
cp -a /root/install-test-which "$which_img"
# A login's stand-in started on the tree without which, in PID 1's
# namespace then, until it is sleep (as above).
/sw/util-linux-shell/bin/nsenter --mount=/proc/1/ns/mnt -- sleep 1000 &
early=$!
for _ in $(seq 1200)
do
    b=""
    read -r b < "/proc/$early/comm" 2> /dev/null
    if test "$b" == sleep
    then
        break
    fi
    sleep 0.1
done
sbs_before="$(sbs)"
glibc_dev="$(dev "$sw/glibc")"
live add which
if ! test -x "$sw/which/bin/which" || test "$(sbs)" != "$(( sbs_before + 1 ))" ||
    test "$(dev "$sw/glibc")" != "$glibc_dev"
then
    fail "swctl add which: $(sbs) erofs superblocks, $sbs_before before; glibc's mount carried over: $(dev "$sw/glibc"), was $glibc_dev"
fi
# An add is safe for the sessions already running (the user, 2026-12-16:
# "if I install vim, I shouldn't have to log out to use it"): the one
# started without which runs it at once, still on its own generation,
# its which PID 1's mount (the same superblock, counted above).
if test "$(ns "$early")" == "$(ns 1)" ||
    ! /sw/util-linux-shell/bin/nsenter --mount="/proc/$early/ns/mnt" -- /sw/which/bin/which bash > /dev/null ||
    test "$(dev "/proc/$early/root/sw/which")" != "$(dev "$sw/which")"
then
    fail "a session started before swctl add which, in an older generation, doesn't run which, or not PID 1's mount of it"
fi
echo "swctl add which: a session started before it runs which, in its own generation"
live remove which
# A remove isn't: that session keeps which, on the tree it started on,
# and so its superblock, as does udevd's generation (restarted after
# remove world, on a tree without which, given it too), until both end:
# the session killed, udevd restarted into the newest.  Then which's
# image has the superblocks the generations still have on /sw/which
# alone: the boot's, world's which.
if ! test -x "/proc/$early/root/sw/which/bin/which"
then
    fail "a session started before swctl remove which lost which"
fi
echo "swctl remove which: a session started before it keeps which"
kill "$early"
wait "$early"
# Both generations end before the count: a restart returns before the old
# udevd exits (build 371: the loop below saw the counts agree, 2 and 2,
# with udevd's old generation still up, then the check counted again as
# it ended, its which's superblock unmounted but not yet freed: 2 and 1).
udevd_ns="$(ns "$(nitroctl pidof udevd)")"
nitroctl restart udevd
for _ in $(seq 100)
do
    left=""
    for p in /proc/[0-9]*
    do
        if test "$(readlink "$p/ns/mnt" 2> /dev/null)" == "$udevd_ns"
        then
            left="${p#/proc/}"
            break
        fi
    done
    if test -z "$left"
    then
        break
    fi
    sleep 0.1
done
if test -n "$left"
then
    fail "udevd restarted, but its old generation still has a process after 10 s: $left $(< "/proc/$left/comm")"
fi
# which_held: how many superblocks the processes' trees have on /sw/which
# (the boot's generation has world's which, the same image).
which_held() {
    local p
    local -A devs=()
    for p in /proc/[0-9]*
    do
        if test -e "$p/root/sw/which"
        then
            devs["$(dev "$p/root/sw/which")"]=1
        fi
    done 2> /dev/null
    echo "${#devs[@]}"
}
# Counted once a round, and checked as counted: the freeing of the ended
# generations' superblocks is the kernel's, and lags.
for _ in $(seq 50)
do
    which_sbs="$(sbs_of "${which_img##*/}")"
    held="$(which_held)"
    if test "$which_sbs" == "$held"
    then
        break
    fi
    sleep 0.1
done
if test -e "$sw/which" || test "$which_sbs" != "$held"
then
    for p in /proc/[0-9]*
    do
        if test -e "$p/root/sw/which"
        then
            echo "has which: ${p#/proc/} $(< "$p/comm") $(ns "${p#/proc/}") $(dev "$p/root/sw/which")"
        fi
    done
    unnamed_holders
    fail "swctl remove which: $which_sbs erofs superblocks of which's image, $held held by a generation"
fi
echo "erofs superblocks: $sbs_before, $(( sbs_before + 1 )) with which (one for every generation), then which's only those a generation has: $held"
# Five snapshots kept, the oldest deleted: remove world's is gone.
kept=(/.snapshots/*.swctl-*)
if test "${#kept[@]}" != 5 || test -e "${snaps[0]}"
then
    fail "${#kept[@]} snapshots, not 5, or the oldest, ${snaps[0]}, is still there: ${kept[*]}"
fi
whole
running "after the changes"

# linux changes like any package, but the kernel that runs is the one
# booted: the installed world's linux made another image (the same with a
# block more at its end, by its own sha256), by hand, as only a test does
# and an upgrade with a new kernel would leave it.  The next change takes
# it: /sw/linux mounted anew, the rest carried over; /run/kernel/modules
# still the boot's; swctl's line naming it "linux (next boot)".  Then put
# back, its image too, deleted meanwhile: the booted linux again, a plain
# "linux upgraded".
cp -a /var/sw/fstab /run/install-test-world
linux_img="$(source_of /etc/sw/fstab /sw/linux)"
cp -a --reflink=always "$linux_img" /root/install-test-linux
image_parts "$linux_img" pkg ver
cp --reflink=always "$linux_img" /var/sw/install-test-next
head -c 4096 /dev/zero >> /var/sw/install-test-next
if ! next_img="$(sha256sum < /var/sw/install-test-next)"
then
    fail "no sha256sum"
fi
next_img="/var/sw/linux-$ver.${next_img%% *}.erofs"
mv /var/sw/install-test-next "$next_img"
world="$(< /var/sw/fstab)"
printf '%s\n' "${world/"${linux_img##*/}"/"${next_img##*/}"}" > /var/sw/fstab
bash_dev="$(dev "$sw/bash")"
live add vim
if test "$(dev "$sw/linux")" == "$linux_dev" || test "$(image_name "$sw/linux")" != "${next_img##*/}" ||
    test "$(dev "$sw/bash")" != "$bash_dev" || test "$(dev /run/kernel/modules)" != "$linux_dev"
then
    fail "swctl didn't mount the new linux ($(image_name "$sw/linux")), didn't carry bash over, or moved /run/kernel/modules"
fi
if ! [[ $'\n'"$said"$'\n' == *$'\n'"linux (next boot) upgraded"$'\n'* ]]
then
    printf '%s\n' "$said"
    fail "swctl, given a new linux, doesn't say: linux (next boot) upgraded"
fi
echo "swctl with a new linux: linux (next boot) upgraded"
cp -a --reflink=always /root/install-test-linux "$linux_img"
cp -a /run/install-test-world /var/sw/fstab
live add vim
if test "$(image_name "$sw/linux")" != "${linux_img##*/}" ||
    ! [[ $'\n'"$said"$'\n' == *$'\n'"linux upgraded"$'\n'* ]] || [[ "$said" == *"next boot"* ]]
then
    printf '%s\n' "$said"
    fail "/sw/linux isn't ${linux_img##*/} again, or swctl doesn't say a plain linux upgraded"
fi
running "after a new linux"
kill "$outside" "$session"

# Each change made live, by swctl's lines in the kernel's log: remove
# world, add world, remove world, add which (cut short), remove which, add
# which, remove which, and the two of the new linux: nine.
gens="$(dmesg | grep -c 'swctl: a new generation, nitro in it')"
if test "$gens" != 9
then
    fail "swctl made $gens generations, not 9"
fi
# journald the same process through every generation, the ticker's
# stream still taken, every tick in the journal, labelled by its cgroup
# (_SYSTEMD_UNIT) and its PID.
ticks() {
    journalctl _SYSTEMD_UNIT=install-test-ticker.service _PID="$ticker" -o cat
}
if test "$(nitroctl pidof journald)" != "$journald" || test "$(nitroctl pidof install-test-ticker)" != "$ticker"
then
    fail "journald ($journald, now $(nitroctl pidof journald)) or the ticker ($ticker, now $(nitroctl pidof install-test-ticker)) restarted by the generations"
fi
n="$(ticks | wc -l)"
# A tick more in the journal, waited for up to 120 s (emulated, journald
# and journalctl are slow).
for _ in $(seq 120)
do
    sleep 1
    if test "$(ticks | wc -l)" -gt "$n"
    then
        break
    fi
done
if ! test "$(ticks | wc -l)" -gt "$n"
then
    fail "the ticker's stream is not taken any more after the generations"
fi
echo "journald $journald through the generations, still taking the ticker's stream ($(ticks | wc -l) ticks)"
# journald killed (SIGKILL): nitro keeps its streams (its fd store) and
# starts it again; not one tick lost.  A tick may come twice: journald
# (the systemd fork's) leaves a stream's lines in its socket until they
# are in the journal (MSG_PEEK), so the batch it had written and not yet
# taken off the socket when it was killed is written again.
# Each wait is for its condition, up to 120 s: emulated, the new
# journald takes seconds to start and to take the stream back (Buildkite
# #291: a fixed 1.5 s found no tick after the kill).
killed_at="$(< /run/install-test-ticker)"
kill -KILL "$journald"
for _ in $(seq 1200)
do
    if test -n "$(nitroctl pidof journald)" && test "$(nitroctl pidof journald)" != "$journald" &&
        test -S /run/systemd/journal/stdout
    then
        break
    fi
    sleep 0.1
done
if test "$(nitroctl pidof journald)" == "$journald" || test "$(nitroctl pidof install-test-ticker)" != "$ticker"
then
    fail "journald not started again after kill -9, or the ticker died with it"
fi
for _ in $(seq 120)
do
    mapfile -t got < <(ticks)
    if (( ${#got[@]} > 0 )) && (( ${got[-1]#tick } > killed_at ))
    then
        break
    fi
    sleep 1
done
# Every tick in order, each at most one past the highest before it.
max=0 again=0
for l in "${got[@]}"
do
    k="${l#tick }"
    if ! [[ "$l" == "tick $k" && "$k" =~ ^[0-9]+$ ]]
    then
        fail "not a tick in the journal: $l"
    elif (( k > max + 1 ))
    then
        fail "tick $(( max + 1 )) missing from the journal after journald's kill -9 at tick $killed_at: $l"
    elif (( k <= max ))
    then
        again=$(( again + 1 ))
    else
        max="$k"
    fi
done
if ! test "$max" -gt "$killed_at"
then
    fail "no tick in the journal after journald's kill -9 at tick $killed_at"
fi
echo "journald killed at tick $killed_at, started again as $(nitroctl pidof journald): ticks 1 to $max in the journal, none lost, $again twice"
# A service started now, on the newest generation, labelled (-u); the
# boot's kernel messages (-b -k) have every generation swctl made.
mkdir -p /etc/nitro/install-test-after
printf '#!/sw/bash/bin/bash\necho "after the generations, in $(readlink /proc/self/ns/mnt)"\nexec /sw/coreutils/bin/sleep infinity\n' > /etc/nitro/install-test-after/run
chmod 755 /etc/nitro/install-test-after/run
nitroctl rescan
nitroctl start install-test-after
# Its line in the journal, waited for up to 120 s (emulated, slow).
for _ in $(seq 1200)
do
    if test -n "$(journalctl -u install-test-after -o cat)"
    then
        break
    fi
    sleep 0.1
done
if test "$(journalctl -u install-test-after -o cat)" != "after the generations, in $(ns 1)"
then
    journalctl -u install-test-after -o export
    fail "journalctl -u install-test-after: not its line, or not on the newest generation"
fi
# (journald takes a kmsg line's "swctl: " as its identifier.)
if test "$(journalctl -b -k -t swctl -o cat | grep -c '^a new generation, nitro in it')" != 9
then
    journalctl -b -k -t swctl -o cat
    fail "journalctl -b -k -t swctl has not the 9 generations"
fi
echo "journalctl -u install-test-after: $(journalctl -u install-test-after -o cat); journalctl -b -k: 9 generations"
# install-test-child's child kept in its cgroup through the generations;
# killed (cgroup.kill) when its service stops, the cgroup removed.
if test "$(nitroctl pidof install-test-child)" != "$child_run" || ! test -e "/proc/$child" ||
    test "$(< "/proc/$child/cgroup")" != "0::/system.slice/install-test-child.service"
then
    fail "install-test-child ($child_run) or its child ($child) stopped, or moved out of its cgroup, by a generation"
fi
nitroctl stop install-test-child
for _ in $(seq 20)
do
    if ! test -e "/proc/$child"
    then
        break
    fi
    sleep 0.1
done
if test -e "/proc/$child" || test -d "$child_cg"
then
    fail "install-test-child's child $child alive, or its cgroup kept, after it stopped"
fi
echo "install-test-child's child $child kept through the generations; killed with its cgroup when it stopped"
nitroctl down install-test-ticker
nitroctl down install-test-after
rm -rf /etc/nitro/install-test-ticker /etc/nitro/install-test-child /etc/nitro/install-test-after
nitroctl rescan

# nitroctl restart-pending, the services started at boot still pending
# after every generation: from inside the getty's cgroup, as a console
# login runs it, it restarts every other pending one and not the getty,
# which would end the login, and says so; then from this script's
# service (never pending: a setup), the getty too; then nothing is
# pending.  Which others are pending is read, not assumed: journald,
# killed above (kill -9) and started again by nitro on the newest tree,
# is not (build 358); udevd, started at boot, is.
getty="$(nitroctl list | sed -n 's/^UP \(getty@[^ ]*\) .* (pending restart)$/\1/p' | head -n 1)"
if test -z "$getty" || ! pending udevd
then
    nitroctl list
    fail "no getty or udevd pending restart after the generations"
fi
getty_pid="$(nitroctl pidof "$getty")"
declare -A was_pid=()
for name in $(nitroctl list | sed -n 's/^UP \([^ ]*\) .* (pending restart)$/\1/p')
do
    if test "$name" != "$getty"
    then
        was_pid["$name"]="$(nitroctl pidof "$name")"
    fi
done
if ! out="$(/sw/bash/bin/bash -c 'echo $$ > "$1/cgroup.procs" && exec nitroctl restart-pending' - \
    "/sys/fs/cgroup/system.slice/$getty.service" 2>&1)" ||
    test "$out" != "changes pending for this session: 'logout' to upgrade"
then
    fail "nitroctl restart-pending in $getty's cgroup: $out"
fi
if test "$(nitroctl pidof "$getty")" != "$getty_pid" || ! pending "$getty"
then
    fail "nitroctl restart-pending in $getty's cgroup restarted it"
fi
for name in "${!was_pid[@]}"
do
    pid="$(nitroctl pidof "$name")"
    if test "$pid" == "${was_pid[$name]}" || test "$(ns "$pid")" != "$(ns 1)" || pending "$name"
    then
        fail "$name not restarted into the newest generation by nitroctl restart-pending: $(nitroctl list "$name")"
    fi
done
echo "nitroctl restart-pending in $getty's cgroup: \"$out\"; ${!was_pid[*]} restarted, $getty not"
if ! out="$(nitroctl restart-pending 2>&1)" || test -n "$out" || test "$(nitroctl pidof "$getty")" == "$getty_pid" ||
    [[ "$(nitroctl list)" == *"(pending restart)"* ]]
then
    nitroctl list
    fail "nitroctl restart-pending: \"$out\", $getty not restarted, or something still pending"
fi
echo "nitroctl restart-pending: $getty restarted; nothing pending"

# PID 1's mounts: every one shared but /sw, the anchor and the tree on
# it, private.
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
whole
rm -rf /etc/nitro/install-test-probe*
# On disk before the boot test stops the machine at once.
sync
echo "PASS: $before packages with world, $removed without; 9 generations, unchanged mounts carried over, every running service readopted; world removed, added and removed again; a refused and a no-op change leaving no snapshot; a change cut short made live by the next swctl after waiting for the lock; a new linux mounted, the running kernel's modules kept; sit loaded by the kernel's request; journald the same through the generations, no line lost to its kill -9; a service's child kept through the generations, killed with its service; every mount shared but /sw's"
EOF
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/3-live" --guest "$OUT/3-guest.sh"
on_image "$OUT/3-after.fstab"
# "swctl add world followed by swctl remove world needs to be safe": the
# lines as before world was added, vim kept by hand still.
if ! cmp -s "$OUT/2-add-vim.fstab" "$OUT/3-after.fstab"
then
    die "/etc/sw/fstab after phase 3 is not what it was before swctl add world (2-add-vim.fstab, 3-after.fstab)"
fi

say "4: on the running system, swctl add which killed just before the rename of /etc/sw/fstab"
cat "$OUT/guest-lib.sh" - > "$OUT/4-guest.sh" << "EOF"
# Killed just before its commit's rename: swctl add which, its image in
# /var/sw as a download would leave it, killed (kill_before_commit) once
# its check mounted the new tree, in the commit's sync.  /etc/sw/fstab as
# it was, the new one beside it (/etc/sw/fstab.new), PID 1 where it was.
# Then synced (sync) and the machine stopped at once by the boot test
# (QEMU killed): phase 5 boots what /etc/sw/fstab is.
whole
which_img="$(< /root/install-test-which.path)"
cp -a /root/install-test-which "$which_img"
fstab_was="$(< /etc/sw/fstab)" was="$(ns 1)"
kill_before_commit /run/install-test-cut.log add which
cat /run/install-test-cut.log
if test "$(< /etc/sw/fstab)" != "$fstab_was" || test "$(ns 1)" != "$was" || test -e "$sw/which" ||
    ! source_of /etc/sw/fstab.new /sw/which > /dev/null || ! test -f "$which_img"
then
    fail "swctl add which, killed before its rename: /etc/sw/fstab changed, PID 1 moved, or no new fstab or image beside it"
fi
echo "killed before the rename: /etc/sw/fstab as it was; /etc/sw/fstab.new and which's image beside it"
sync
echo "PASS: killed before the rename; synced, for the reboot"
EOF
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/4-crash-before" --guest "$OUT/4-guest.sh"

say "5: booted after the kill before the rename: the old selection, whole; then swctl add which killed just after the rename"
cat "$OUT/guest-lib.sh" - > "$OUT/5-guest.sh" << "EOF"
# The boot after the kill before the rename (phase 4): the old selection,
# whole: no which.
whole
if test -e "$sw/which" || source_of /etc/sw/fstab /sw/which > /dev/null
then
    fail "the boot after a kill before the rename has which"
fi
echo "rebooted after a kill before the rename: the old selection, whole"

# Killed just after the rename: swctl add which, held right after its
# commit (hold_after_commit, in write_grub), then killed: /etc/sw/fstab
# has which, PID 1's tree hasn't, grub.cfg not rewritten.  Synced, and
# the machine stopped at once: phase 6 boots the new selection.
which_img="$(< /root/install-test-which.path)"
cp -a /root/install-test-which "$which_img"
was="$(ns 1)"
hold_after_commit /run/install-test-cut.log add which
rm /etc/sw/grub.tail
kill -KILL -- -"$cut"
wait "$cut"
cat /run/install-test-cut.log
if ! source_of /etc/sw/fstab /sw/which > /dev/null || test "$(ns 1)" != "$was" || test -e "$sw/which" || ! test -f "$which_img"
then
    fail "swctl add which, killed after its rename: which not in /etc/sw/fstab, its image gone, or live"
fi
echo "killed after the rename: /etc/sw/fstab has which, not live"
sync
echo "PASS: killed after the rename; synced, for the reboot"
EOF
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/5-crash-after" --guest "$OUT/5-guest.sh"

say "6: booted after the kill after the rename: the new selection, whole"
cat "$OUT/guest-lib.sh" - > "$OUT/6-guest.sh" << "EOF"
# The boot after the kill after the rename (phase 5): the new selection,
# whole: which mounted at boot.
whole
if ! test -x "$sw/which/bin/which"
then
    fail "the boot after a kill after the rename has no which"
fi
echo "rebooted after a kill after the rename: the new selection, whole"
# For the snapshot boot (phase 7): this script's service made one that
# does nothing (its setup renamed over: the running one keeps its own
# file, and the service stays, so the rescan after the change doesn't
# stop it), grub's default the first snapshot's entry (grub.head is the
# user's), and one more change, remove which, whose snapshot has neither
# which nor this script; swctl writes grub.cfg with it.
rm -f /etc/boot-test-guest /root/install-test-which*
printf '#!/sw/bash/bin/bash\ntrue\n' > /etc/nitro/boot-test-guest/setup.new
chmod 755 /etc/nitro/boot-test-guest/setup.new
mv -f /etc/nitro/boot-test-guest/setup.new /etc/nitro/boot-test-guest/setup
head="$(< /etc/sw/grub.head)"
printf '%s\n' "${head//set default=0/set default=1}" > /etc/sw/grub.head
live remove which
cfg="$(< /boot/grub/grub.cfg)"
if ! [[ "$cfg" == *"set default=1"* && "$cfg" == *fluffy_snapshot=1* ]] || test -e /etc/sw/fstab.new
then
    fail "grub.cfg has no snapshot entry made the default, or the new fstab the kill left is still there"
fi
whole
# On disk before the machine is stopped: grub.head, edited by hand.
sync
echo "PASS: rebooted whole and new after a kill after the rename; which removed"
EOF
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/6-crash-after-boot" --guest "$OUT/6-guest.sh"
on_image "$OUT/6-after.fstab"
if ! cmp -s "$OUT/3-after.fstab" "$OUT/6-after.fstab"
then
    die "/etc/sw/fstab after phases 4 to 6 (which added and removed) is not what it was after phase 3 (3-after.fstab, 6-after.fstab)"
fi

say "7: boot the newest snapshot from the grub.cfg swctl wrote"
"$REPO/boot-test.sh" --image "$IMG" --out "$OUT/7-snapshot"
if ! grep -aq '^swmount: booting a snapshot' "$OUT/7-snapshot/serial.log"
then
    die "the boot from grub's default entry was not a snapshot's on an overlay (7-snapshot/serial.log)"
fi

say "8: swctl upgrade again (the same world): nothing changes"
on_image "$OUT/8-upgrade.fstab" upgrade
if ! cmp -s "$OUT/6-after.fstab" "$OUT/8-upgrade.fstab"
then
    die "/etc/sw/fstab after swctl upgrade to the same world is not what it was (6-after.fstab, 8-upgrade.fstab)"
fi
image_named() {
    local src
    if fs_is_group "$1"
    then
        return 0
    fi
    fs_str "$1" source src
    if ! grep -qxF "${src##*/}" "$OUT/8-upgrade.fstab.images"
    then
        die "swctl upgrade deleted $src, which /etc/sw/fstab names"
    fi
}
table_load t "$OUT/8-upgrade.fstab"
table_each "$t" image_named
dlcall mnt_free_table "$t"
if test "$(wc -l < "$OUT/8-upgrade.fstab.images")" != "$(lines_of "$OUT/8-upgrade.fstab")"
then
    die "$(wc -l < "$OUT/8-upgrade.fstab.images") images after swctl upgrade, for $(lines_of "$OUT/8-upgrade.fstab") lines"
fi

say "9: an image /etc/sw/fstab names spoiled: swmount halts"
# vim's image's first 4 KiB (its erofs superblock among them) zeroed,
# kept aside, and grub's default the selection again; the boot must stop
# at swmount's halt, which names the way out; then the image mended.
on_root 'set -e
source "$2/common.sh"
fstab_source src "$1/etc/sw/fstab" /sw/vim-core
dd if="$1$src" of="$1/root/install-test-vim-head" bs=4096 count=1 status=none
dd if=/dev/zero of="$1$src" bs=4096 count=1 conv=notrunc status=none
sed -i "s/set default=1/set default=0/" "$1/etc/sw/grub.head" "$1/boot/grub/grub.cfg"'
if "$REPO/boot-test.sh" --image "$IMG" --out "$OUT/9-halt"
then
    die "the boot with vim's image spoiled passed"
fi
if ! grep -aq "swmount: this system can't start: boot an earlier snapshot" "$OUT/9-halt/serial.log" ||
    ! grep -aq "reboot: System halted" "$OUT/9-halt/serial.log"
then
    die "the boot with vim's image spoiled didn't halt at swmount, saying to boot a snapshot (9-halt/serial.log)"
fi
on_root 'set -e
source "$2/common.sh"
fstab_source src "$1/etc/sw/fstab" /sw/vim-core
dd if="$1/root/install-test-vim-head" of="$1$src" bs=4096 count=1 conv=notrunc status=none
rm "$1/root/install-test-vim-head"'

say "PASS: upgrade${FROM:+ from $FROM by its own swctl, vim kept} ($(lines_of "$OUT/1-upgrade.fstab") packages), add vim ($(lines_of "$OUT/2-add-vim.fstab")), add world ($(lines_of "$OUT/2-add-world.fstab")), booted; live changes, refused and no-op ones, one cut short, a new linux, the kernel's module requests, journald and cgroups; killed before and after the rename, rebooted whole each time; the newest snapshot booted; upgrade again changing nothing; a spoiled image halting the boot"
