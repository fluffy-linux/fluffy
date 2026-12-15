#!/usr/bin/env bash
# boot-test.sh: install the packages of RECIPEs (none: the packages its
# fstab keeps) from the checkout's store (swbuild's work/sw, its images
# and their lines) on a fresh disk image and boot it
# under QEMU (KVM when the host has it); it passes when a getty's
# "login:" prompt reaches the serial console and the system is running:
# once nitro's services have settled (none starting or waiting to be
# restarted), none failed (nitroctl list: no FATAL).  Or a fresh image
# given the world TAG by swctl (--install), or an image already made
# (--image), booted so.
#
# Usage: sudo ./boot-test.sh [options] [RECIPE...]
#        sudo ./boot-test.sh [options] --install TAG
#        sudo ./boot-test.sh [options] --image FILE
#
# Options:
#   --timeout N   limit, in seconds, from QEMU's start to "login:"
#                 (default 180): the test fails, and QEMU is killed.
#                 QEMU itself runs under timeout(1) for that and every
#                 wait after login: (ANALYZE_WAIT, and GUEST_WAIT with
#                 --guest), the hard limit whatever happens
#   --out DIR     where the image, the logs and the serial console's log
#                 go (default ./boot-test)
#   --keep        keep the image after a pass (it is always kept after a
#                 failure)
#   --analyze     also have the guest send a report of the boot: how
#                 long it took to settle (the kernel's clock, from its
#                 start) and nitroctl list
#   --install TAG instead of RECIPEs from the store, what an installed system
#                 starts as: the image bootstrapped (its trust, the
#                 checkout's), its source pointed at the world TAG of the
#                 same registry, and swctl upgrade run on it
#   --image FILE  boot FILE, an image made before (with --keep, by
#                 --install), as it is, and keep it
#   --guest FILE  also run FILE, a script, in the guest once boot has
#                 finished, as root, its output on a third
#                 virtio console; the test fails unless it exits 0 within
#                 GUEST_WAIT s.  It is put in the image (with --image too,
#                 which it changes) as /etc/boot-test-guest, with the nitro
#                 service that runs it, /etc/nitro/boot-test-guest
#   --net         a network card on QEMU's user-mode network (its DHCP
#                 server gives 10.0.2.15, its DNS 10.0.2.3, the host's
#                 network behind them); without it, the guest has none
#
# Environment:
#   FLUFFY_CACHE_REGISTRY
#                 the cache swbuild deploy fetches the images the store
#                 lacks from (CI's: its store has only the lines)
#   SIZE          the image's size (default 5G)
#   MEM, SMP      the guest's memory in MiB (default 2048) and CPUs (2)
#   SERIAL_TAIL   how many of the serial log's last lines to print (30)
#   ANALYZE_WAIT  after login:, how long to wait for the guest's state
#                 (and report) (default 60 s with KVM, 300 s emulated)
#   GUEST_WAIT    after login:, how long to wait for --guest's script to
#                 finish (default 300 s)
#
# Outputs, in OUT: serial.log (the console), state.log (the guest's
# state, running or degraded and the services that failed, on its second
# virtio console), report.log (with --analyze, the guest's report, on its
# first virtio console), boot-analyze.txt (the report), guest.log (with
# --guest, its script's output and status), and annotation.md with
# annotation-style, a Buildkite annotation of them.
#
# The image is what an install would make: GPT with the platform's
# partition for grub (below) and a btrfs root whose subvolume @ is the
# Fluffy root: RECIPEs' images in /var/sw and their lines as
# /etc/sw/fstab (swbuild deploy); bootstrap.sh prepares the rest
# (/swmount, /boot/grub/grub.cfg...), and Fluffy's grub is installed by
# the image's own /swmount, which mounts the image's packages as at boot,
# in a mount namespace of their own (unshare -m: swmount mounts in its
# caller's), and runs grub-install there (sw/swmount.c), so /swmount's
# mounts are tried before the boot.  grub.cfg is write_grub's
# (common.sh), as on any system, the test giving only its settings
# (boot/grub/ci.head and ci.cmdline): grub's serial terminal, and
# the platform's serial port as the kernel's console, last (so that it is
# /dev/console, where swmount and nitro write), so core-services'
# SYS/setup starts a getty there.
#
# The platform is the host's (HOSTTYPE): the test boots a world built for
# the machine it runs on.
#   x86_64   BIOS, as LFS: QEMU's q35 machine and its own firmware
#            (SeaBIOS); grub's i386-pc core in a BIOS boot partition,
#            its boot code in the disk's first sector.
#   aarch64  UEFI: QEMU's virt machine and EDK II's firmware for it
#            (AAVMF; Debian and Ubuntu's qemu-efi-aarch64); grub's
#            arm64-efi image in an EFI system partition, put by
#            grub-install --removable as EFI/BOOT/BOOTAA64.EFI, the file
#            firmware boots when it has no boot entry, so no boot entry
#            is written (--no-nvram) and the firmware keeps no variables.
#
# Exit status: 0 when "login:" appeared in time and the state is running; 1
# otherwise (no login: within the timeout, QEMU exited, a kernel panic, a
# /swmount that halted, grub found nothing to boot, a state other than running,
# or a step before the boot failed).  QEMU is killed, and
# the loop device and the mounts are released, however it ends.
#
# Needs: root, chroot, timeout, sgdisk, losetup, mkfs.btrfs, btrfs,
# unshare, ctypes.sh (common.sh); x86_64: qemu-system-x86_64; aarch64:
# qemu-system-aarch64, /usr/share/qemu-efi-aarch64/QEMU_EFI.fd,
# mkfs.vfat.  /dev/kvm, when the host has one: without it, QEMU emulates
# the machine (TCG), and a boot takes far longer.
set -euo pipefail
# (Parsed again after the re-exec into a mount namespace, below.)
args=("$@")
RECIPES=()
TIMEOUT=180 OUT="$PWD/boot-test" KEEP=0 ANALYZE=0 INSTALL="" IMAGE="" GUEST="" NET=none

die() { echo "boot-test: $*" >&2; exit 1; }
say() { echo "boot-test: $*" >&2; }
usage() { sed -n '/^# Usage:/,/^# Outputs/{/^# Outputs/q; s/^# \{0,1\}//; p}' "$0" >&2; exit 2; }

while test $# -gt 0
do
    case "$1" in
        --timeout) TIMEOUT="${2:?}"; shift 2 ;;
        --timeout=*) TIMEOUT="${1#*=}"; shift ;;
        --out) OUT="${2:?}"; shift 2 ;;
        --out=*) OUT="${1#*=}"; shift ;;
        --keep) KEEP=1; shift ;;
        --analyze) ANALYZE=1; shift ;;
        --install) INSTALL="${2:?}"; shift 2 ;;
        --image) IMAGE="${2:?}"; shift 2 ;;
        --guest) GUEST="${2:?}"; shift 2 ;;
        --net) NET=user,model=virtio-net-pci; shift ;;
        -h|--help) usage ;;
        -*) echo "boot-test: unknown argument: $1" >&2; usage ;;
        *) RECIPES+=("$1"); shift ;;
    esac
done
# From the store (RECIPEs, or none: the kept set), unless --install or --image.
case "${#RECIPES[@]}:${INSTALL:+i}:${IMAGE:+m}" in
    *::|0:i:|0::m) ;;
    *) usage ;;
esac
DEPLOY=""
if test -z "$INSTALL$IMAGE"
then
    DEPLOY=1
fi
GUEST_WAIT="${GUEST_WAIT:-300}"
if test -n "$GUEST"
then
    if ! GUEST="$(realpath -e "$GUEST")"
    then
        die "no guest script $GUEST"
    fi
fi

if ! test "$(id -u)" = "0"
then
    die "must run as root (sudo)"
fi

# Every mount in a mount namespace of its own: none propagates into the
# host's, and all go away with this script however it ends.
if test -z "${BOOT_TEST_UNSHARED:-}"
then
    BOOT_TEST_UNSHARED=1 exec unshare -m --propagation private "$0" "${args[@]}"
fi

REPO="$(dirname "$(realpath "$0")")"
# (common.sh: attach_image, source_point.)
source "$REPO/common.sh"
OUT="$(realpath -m "$OUT")"
SIZE="${SIZE:-5G}"
MEM="${MEM:-2048}"
SMP="${SMP:-2}"
SERIAL_TAIL="${SERIAL_TAIL:-30}"
if ! [[ "$TIMEOUT" =~ ^[1-9][0-9]*$ ]]
then
    die "--timeout must be a whole number of seconds, not $TIMEOUT"
fi

if ! test -x "$REPO/bootstrap.sh"
then
    die "$REPO has no bootstrap.sh"
fi
if test -n "$DEPLOY" && ! test -s "$REPO/work/sw/fstab"
then
    die "the checkout's store has no built world ($REPO/work/sw/fstab)"
fi

# The platform's parts (see above): its serial port (the kernel's
# console); grub's partition, the first (sgdisk's options); grub_install,
# which puts grub on the image; and the machine QEMU boots.
case "$HOSTTYPE" in
x86_64)
    serial=ttyS0
    grub_partition=(-n 1:0:+1M -t 1:ef02 -c 1:bios)
    grub_install() {
        in_root grub-install --target=i386-pc --boot-directory=/boot "$LOOP"
    }
    machine=(qemu-system-x86_64 -machine q35)
    ;;
aarch64)
    serial=ttyAMA0
    firmware=/usr/share/qemu-efi-aarch64/QEMU_EFI.fd
    if ! test -f "$firmware"
    then
        die "no UEFI firmware for QEMU's virt machine: $firmware (Debian and Ubuntu: apt-get install qemu-efi-aarch64)"
    fi
    grub_partition=(-n 1:0:+64M -t 1:ef00 -c 1:esp)
    # The EFI system partition: FAT32, as UEFI has it, mounted where an
    # installed system's is, /boot/efi, while grub-install puts grub there.
    grub_install() {
        mkfs.vfat -F 32 -n ESP "${LOOP}p1" &&
            mkdir -p "$MNT/boot/efi" &&
            mount "${LOOP}p1" "$MNT/boot/efi" &&
            in_root grub-install --target=arm64-efi --efi-directory=/boot/efi \
                --boot-directory=/boot --removable --no-nvram &&
            umount "$MNT/boot/efi"
    }
    machine=(qemu-system-aarch64 -machine virt -bios "$firmware")
    ;;
*)
    die "no boot test for $HOSTTYPE"
    ;;
esac
# KVM when the host has it; without it QEMU emulates the machine (TCG).
# -cpu max is the host's CPU under KVM, and all QEMU emulates without.
accel=tcg
if test -c /dev/kvm
then
    accel=kvm
fi
# After login:, the guest settles (udev's devices and modules, every
# service up) before it reports its state.  Emulated, that is many times
# slower: build 327's aarch64 world (319 packages, on arm64 runners,
# which have no KVM) had login: at 24 s and udev still loading modules at
# 88 s, past the 60 s a KVM boot needs.
if test "$accel" == "kvm"
then
    ANALYZE_WAIT="${ANALYZE_WAIT:-60}"
else
    ANALYZE_WAIT="${ANALYZE_WAIT:-300}"
fi

# On Buildkite, each part's output in a collapsed section of its own.
section() {
    if test -v BUILDKITE
    then
        echo "--- $1"
    fi
}

mkdir -p "$OUT"
IMG="$OUT/disk.img"
if test -n "$IMAGE"
then
    if ! IMG="$(realpath -e "$IMAGE")"
    then
        die "no image $IMAGE"
    fi
fi
LOG="$OUT/serial.log"
REPORT="$OUT/report.log"
STATE="$OUT/state.log"
GUEST_LOG="$OUT/guest.log"
rm -f "$LOG" "$REPORT" "$STATE" "$GUEST_LOG"
if test -z "$IMAGE"
then
    rm -f "$IMG"
fi

LOOP="" MNT="" QEMU_PID=""
cleanup() {
    local rc=$?
    set +e
    # QEMU_PID is timeout(1)'s, which passes the TERM on to QEMU, and
    # kills QEMU if it has not gone 5 s later.
    if test -n "$QEMU_PID" && kill -0 "$QEMU_PID" 2>/dev/null
    then
        kill "$QEMU_PID"
        wait "$QEMU_PID" 2>/dev/null
    fi
    if test -n "$MNT"
    then
        if mountpoint -q "$MNT"
        then
            # (-R: and aarch64's EFI system partition, when grub_install
            # left it mounted.)
            umount -R "$MNT"
        fi
        rmdir "$MNT"
    fi
    if test -n "$LOOP"
    then
        losetup -d "$LOOP"
    fi
    # The output belongs to whoever ran sudo (on CI, the agent, which
    # uploads it and cleans the checkout).
    if test -n "${SUDO_UID:-}" && test -n "${SUDO_GID:-}"
    then
        chown -R "$SUDO_UID:$SUDO_GID" "$OUT" 2>/dev/null
    fi
    if test "$rc" != "0" && test -v BUILDKITE
    then
        echo "^^^ +++"
    fi
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM HUP

# put_settle ROOT: ROOT's /etc/boot-test-settle, which waits until boot
# has finished and says how it went: nitro orders nothing and has no
# "booted" of its own, so finished means settled, every service nitro
# knows UP, a one-shot done (ONESHOT), DOWN or FATAL, none on its way
# (SETUP, STARTING, DELAY, RESTART) but the test's own (boot-test-*,
# which wait for each other), for up to a minute; while nitro doesn't
# answer (nitroctl list fails), nothing is settled.  Then "running" (nothing failed), "degraded" (a
# service FATAL, its line from nitroctl list after) or "starting" (not
# settled in time).  Bash, coreutils and nitroctl alone, which every set
# of packages booted has (core-services NEEDS them).
put_settle() {
    cat > "$1/etc/boot-test-settle" << "EOF"
#!/sw/bash/bin/bash
export PATH='/sw/*/bin'
for _ in $(seq 600)
do
    busy=(nitro) failed=()
    if ! list="$(nitroctl list)"
    then
        sleep 0.1
        continue
    fi
    busy=()
    while read -r state name rest
    do
        case "$state" in
        SETUP|STARTING|DELAY|RESTART)
            case "$name" in
            boot-test-*)
                ;;
            *)
                busy+=("$name")
                ;;
            esac
            ;;
        FATAL)
            failed+=("$state $name $rest")
            ;;
        esac
    done <<< "$list"
    if test "${#busy[@]}" == 0
    then
        break
    fi
    sleep 0.1
done
if test "${#busy[@]}" != 0
then
    echo starting
elif test "${#failed[@]}" != 0
then
    echo degraded
    printf '%s\n' "${failed[@]}"
else
    echo running
fi
EOF
    chmod 755 "$1/etc/boot-test-settle"
}

# put_guest ROOT: --guest's script in ROOT as /etc/boot-test-guest, and a
# nitro service that runs it once boot has settled, its output and then
# "@@boot-test-guest-end@@ STATUS" on the third virtio console, hvc2
# (QEMU writes it to guest.log): /etc/nitro/boot-test-guest, a one-shot (a
# setup, no run), so nitro runs it once and doesn't restart it.
put_guest() {
    put_settle "$1"
    install -m 0755 "$GUEST" "$1/etc/boot-test-guest"
    mkdir -p "$1/etc/nitro/boot-test-guest"
    cat > "$1/etc/nitro/boot-test-guest/setup" << "EOF"
#!/sw/bash/bin/bash
export PATH='/sw/*/bin'
/etc/boot-test-settle > /dev/null
{
    /etc/boot-test-guest
    echo "@@boot-test-guest-end@@ $?"
} > /dev/hvc2 2>&1
EOF
    chmod 755 "$1/etc/nitro/boot-test-guest/setup"
}

if test -n "$IMAGE" && test -n "$GUEST"
then
    section "guest script"
    attach_image LOOP "$IMG"
    MNT="$(mktemp -d "$OUT/root.XXXXXX")"
    mount -o subvol=@ "${LOOP}p2" "$MNT"
    put_guest "$MNT"
    umount "$MNT"
    rmdir "$MNT"
    MNT=""
    losetup -d "$LOOP"
    LOOP=""
fi

if test -z "$IMAGE"
then
section "image"

# The image's IDs, the root's btrfs UUID and its partition's PARTUUID,
# the same every run (write_grub finds them on the image).
fs_uuid=a3affbd1-ec89-426a-928b-0c82041ecc92
part_uuid=85710030-2128-4c64-a2b3-03fb204ba1c2

# GPT: the platform's partition for grub, and the root.
truncate -s "$SIZE" "$IMG"
sgdisk -o \
    "${grub_partition[@]}" \
    -n 2:0:0   -t 2:8304 -c 2:fluffy -u "2:$part_uuid" \
    "$IMG" > /dev/null
attach_image LOOP "$IMG"
mkfs.btrfs -q -f -L fluffy -U "$fs_uuid" "${LOOP}p2"

MNT="$(mktemp -d "$OUT/root.XXXXXX")"
mount "${LOOP}p2" "$MNT"
btrfs -q subvolume create "$MNT/@"
umount "$MNT"
mount -o subvol=@ "${LOOP}p2" "$MNT"

# grub.cfg's settings, the test's: a serial console (boot/grub/ci.head
# and ci.cmdline), no entry of the user's own; whatever writes grub.cfg
# (bootstrap.sh, swctl) writes it with them (write_grub).
mkdir -p "$MNT/etc/sw"
cp "$REPO/boot/grub/ci.head" "$MNT/etc/sw/grub.head"
# The platform's serial port the last console: the kernel's preferred one
# is the last console= it was given, and with one it has no port for
# (x86_64's ttyAMA0) /dev/console was the screen, and swmount's and
# nitro's lines never reached the serial log (#313's phase 7).
printf '%s console=%s,115200\n' "$(< "$REPO/boot/grub/ci.cmdline")" "$serial" > "$MNT/etc/sw/cmdline"
: > "$MNT/etc/sw/grub.entries"
# The images a running system of RECIPEs mounts, in /var/sw, and their
# lines as /etc/sw/fstab, from the store's (swbuild deploy: only what
# their lines name), the recipes' paths the caller's; then bootstrap.sh
# makes the rest of the root: /swmount, grub.cfg.  Or,
# --install: what an installed system starts as: bootstrapped (its
# trust), its one source pointed at the world TAG of the same registry,
# and swctl upgrade (the world's kept packages and all they need: its
# /etc/sw/fstab, /var/sw, /swmount and grub.cfg).
if test -n "$INSTALL"
then
    if ! (cd "$REPO" && FLUFFY="$MNT" ./bootstrap.sh) > "$OUT/bootstrap.log" 2>&1
    then
        cat "$OUT/bootstrap.log" >&2
        die "bootstrap.sh failed on the image"
    fi
    source_point "$MNT" "$INSTALL"
    if ! FLUFFY="$MNT" bash "$REPO/swctl" upgrade > "$OUT/install.log" 2>&1
    then
        cat "$OUT/install.log" >&2
        die "swctl upgrade failed on the image"
    fi
else
    if ! bash "$REPO/swbuild" deploy "$MNT" "${RECIPES[@]}" > "$OUT/deploy.log" 2>&1
    then
        cat "$OUT/deploy.log" >&2
        die "swbuild deploy failed on the image"
    fi
    if ! (cd "$REPO" && FLUFFY="$MNT" ./bootstrap.sh) > "$OUT/bootstrap.log" 2>&1
    then
        cat "$OUT/bootstrap.log" >&2
        die "bootstrap.sh failed on the image"
    fi
fi
say "installing Fluffy's grub on $LOOP"
# in_root COMMAND...: COMMAND run in the image's root, in a mount
# namespace of its own: the host's /dev (swmount's loop devices,
# grub-install's $LOOP), /proc and /sys in the image's root, where
# swmount mounts none (a system's own are core-services'), then its
# packages, by its /swmount, and COMMAND run there.
in_root() {
    unshare -m bash -c 'mount --rbind /dev "$1/dev" && mount -t proc proc "$1/proc" &&
        mount -t sysfs sysfs "$1/sys" && exec chroot "$1" /swmount "${@:2}"' \
        bash "$MNT" "$@"
}
if ! grub_install > "$OUT/grub-install.log" 2>&1
then
    cat "$OUT/grub-install.log" >&2
    die "grub-install failed"
fi
# Its grub.cfg, now that it has a grub: bootstrap.sh again, which does
# only what is not done yet, and writes a root's once it boots (grub
# installed).
if ! (cd "$REPO" && FLUFFY="$MNT" ./bootstrap.sh) > "$OUT/bootstrap-grub.log" 2>&1
then
    cat "$OUT/bootstrap-grub.log" >&2
    die "bootstrap.sh failed on the image, with grub installed"
fi
cfg="$MNT/boot/grub/grub.cfg"
if ! test -f "$cfg"
then
    cat "$OUT/bootstrap-grub.log" >&2
    die "no grub.cfg was written on the image"
fi
cp "$cfg" "$OUT/grub.cfg"

# The system's state once boot has finished, on the second virtio
# console, hvc1 (QEMU writes it to state.log): /etc/boot-test-settle's,
# from a nitro one-shot of the image's own, /etc/nitro/boot-test-state.  Only in this
# throwaway image.
put_settle "$MNT"
mkdir -p "$MNT/etc/nitro/boot-test-state"
cat > "$MNT/etc/nitro/boot-test-state/setup" << "EOF"
#!/sw/bash/bin/bash
/etc/boot-test-settle > /dev/hvc1 2>&1
EOF
chmod 755 "$MNT/etc/nitro/boot-test-state/setup"

# With --analyze, a report of the boot once it has settled, on the first
# virtio console, hvc0 (QEMU writes it to report.log; the getty owns the
# serial console and hangs it up when it starts), between markers: the
# kernel's clock then (seconds since it started: how long the boot took
# to settle) and nitroctl list (each service's state and how long it has
# been in it).  The host stops the guest once it has login:, the state
# and the report.
if test "$ANALYZE" = "1"
then
mkdir -p "$MNT/etc/nitro/boot-test-analyze"
cat > "$MNT/etc/nitro/boot-test-analyze/setup" << "EOF"
#!/sw/bash/bin/bash
export PATH='/sw/*/bin'
state="$(/etc/boot-test-settle)"
read -r up rest < /proc/uptime
{
    echo "@@boot-test-analyze-begin@@"
    echo "state: ${state%%$'\n'*}"
    echo "settled: ${up}s after the kernel started"
    echo
    nitroctl list
    echo "@@boot-test-analyze-end@@"
} > /dev/hvc0 2>&1
EOF
chmod 755 "$MNT/etc/nitro/boot-test-analyze/setup"
fi

if test -n "$GUEST"
then
    put_guest "$MNT"
fi

# Everything on the disk before QEMU opens it.
umount "$MNT"
rmdir "$MNT"
MNT=""
losetup -d "$LOOP"
LOOP=""
fi

section "boot"
# clean FILE: FILE, one of QEMU's, without terminal control sequences and
# carriage returns: the guest's getty's, and the firmware's, which writes
# its screen clearing to every console it finds, the virtio consoles too
# (aarch64's EDK II: ESC[2J ESC[01;01H ESC[=3h), before the guest's
# first line.
clean() {
    sed 's/\x1b\[[0-9;?!=]*[A-Za-z]//g; s/\x1b\][^\x07\x1b]*\(\x07\|\x1b\\\)//g; s/\x1bP[^\x1b]*\x1b\\//g; s/\x1b[78]//g; s/\r//g' "$1" 2>/dev/null
}
say "booting ($accel), the serial console in $LOG, for up to ${TIMEOUT}s"
start="$(date +%s.%N)"
login_by=$(( SECONDS + TIMEOUT ))
# QEMU runs under timeout(1): the hard limit, whatever happens here, for
# the boot and every wait after login: (the state and the report, and the
# guest script).  (TIMEOUT alone killed an emulated guest's script
# halfway: Buildkite #283 to #290, aarch64.)
limit=$(( TIMEOUT + ANALYZE_WAIT ))
if test -n "$GUEST"
then
    limit=$(( limit + GUEST_WAIT ))
fi
# The serial port is the console; the report, the state and the guest
# script's output each go on a virtio console of their own (hvc0, hvc1,
# hvc2, in this order), which every machine has as many of as it needs:
# aarch64's virt machine has one serial port.
timeout --kill-after=5 "$limit" \
    "${machine[@]}" -accel "$accel" -cpu max -smp "$SMP" -m "$MEM" \
    -drive "file=$IMG,format=raw,if=virtio" \
    -nic "$NET" -no-reboot \
    -nographic -monitor none -serial "file:$LOG" \
    -device virtio-serial-pci \
    -chardev "file,id=report,path=$REPORT" -device virtconsole,chardev=report \
    -chardev "file,id=state,path=$STATE" -device virtconsole,chardev=state \
    -chardev "file,id=guest,path=$GUEST_LOG" -device virtconsole,chardev=guest \
    < /dev/null > "$OUT/qemu.log" 2>&1 &
QEMU_PID=$!

# swmount's dead end, said whole: its message, then the kernel's
# "reboot: System halted" once swmount has halted.  Install-test's spoiled
# image reads both; build 330 caught the message alone, QEMU killed
# between the two lines by a poll that came in the gap.
swmount_halted() {
    grep -aq "swmount: this system can't start" "$LOG" 2>/dev/null &&
        grep -aq "reboot: System halted" "$LOG" 2>/dev/null
}

result="" qemu_rc=""
while test -z "$result"
do
    if grep -aq 'login:' "$LOG" 2>/dev/null
    then
        result=pass
    elif grep -aqE "Kernel panic|Failed to boot both default and fallback" "$LOG" 2>/dev/null ||
        swmount_halted
    then
        # Dead ends that never reach a getty: fail now, not at the timeout.
        result=stuck
    elif ! kill -0 "$QEMU_PID" 2>/dev/null
    then
        qemu_rc=0
        wait "$QEMU_PID" || qemu_rc=$?
        QEMU_PID=""
        # timeout(1): 124 when it expired (QEMU took the TERM), 137 when
        # it had to kill QEMU.
        case "$qemu_rc" in
            124|137) result=timeout ;;
            *) result=exited ;;
        esac
        # QEMU may have written the prompt just before it went.
        if grep -aq 'login:' "$LOG" 2>/dev/null
        then
            result=pass
        fi
    elif (( SECONDS >= login_by ))
    then
        # No login: in TIMEOUT; QEMU is stopped below.
        result=timeout
    else
        sleep 0.2
    fi
done
elapsed="$(awk -v a="$start" -v b="$(date +%s.%N)" 'BEGIN { printf "%.1f", b - a }')"
# After login:, wait for the guest's state (and, with --analyze, its
# report), up to ANALYZE_WAIT seconds, but not past QEMU's
# hard limit; then, with --guest, for its script, up to GUEST_WAIT
# seconds; then stop QEMU.
if test "$result" = "pass" && test -n "$QEMU_PID"
then
    for _ in $(seq $(( ANALYZE_WAIT * 5 )))
    do
        if clean "$STATE" | grep -aqE '^[a-z]+'
        then
            if ! test "$ANALYZE" = "1"
            then
                break
            fi
            if grep -aq '@@boot-test-analyze-end@@' "$REPORT" 2>/dev/null
            then
                break
            fi
        fi
        if ! kill -0 "$QEMU_PID" 2>/dev/null
        then
            break
        fi
        sleep 0.2
    done
    if test -n "$GUEST"
    then
        for _ in $(seq $(( GUEST_WAIT * 5 )))
        do
            if grep -aq '@@boot-test-guest-end@@' "$GUEST_LOG" 2>/dev/null
            then
                break
            fi
            if ! kill -0 "$QEMU_PID" 2>/dev/null
            then
                break
            fi
            sleep 0.2
        done
    fi
fi
if test -n "$QEMU_PID"
then
    kill "$QEMU_PID" 2>/dev/null || true
    wait "$QEMU_PID" 2>/dev/null || true
    QEMU_PID=""
fi

# The guest's state: running, or what it was instead (degraded: a
# service failed; starting: never settled), or none.  login: alone isn't
# a pass.
state="$(clean "$STATE" | grep -aoE '^[a-z]+' | head -n 1 || true)"
if test "$result" = "pass" && test "$state" != "running"
then
    result=state
fi
# --guest's script's status, or none (it never finished).
guest_status=""
if test -n "$GUEST"
then
    guest_status="$(clean "$GUEST_LOG" | sed -n 's/^@@boot-test-guest-end@@ \([0-9]*\)$/\1/p' | head -n 1)"
    if test "$result" = "pass" && test "$guest_status" != "0"
    then
        result=guest
    fi
fi
# The guest's report, when it sent one.
analyze="$OUT/boot-analyze.txt"
rm -f "$analyze"
clean "$REPORT" | sed -n '/@@boot-test-analyze-begin@@/,/@@boot-test-analyze-end@@/{//!p}' > "$analyze"
if ! test -s "$analyze"
then
    rm -f "$analyze"
fi

# The log's tail, without the report's blocks.
echo "----- the last $SERIAL_TAIL lines of $LOG"
clean "$LOG" | tail -n "$SERIAL_TAIL"
echo
echo "-----"
if test -f "$analyze"
then
    cat "$analyze"
    echo "-----"
elif test "$ANALYZE" = "1"
then
    echo "boot-test: no report from the guest (the test judges by login: and the state)"
fi
echo "state: ${state:-none}"
if test -n "$GUEST"
then
    echo "----- the guest script ($GUEST_LOG)"
    clean "$GUEST_LOG" | grep -av '^@@boot-test-guest-end@@' || true
    echo "-----"
    echo "guest script: ${guest_status:+status }${guest_status:-did not finish}"
fi
# The services that failed: the state's lines after its first, as
# nitroctl list gave them ("FATAL NAME ...": the name).
failed_services() {
    clean "$STATE" | sed -n 's/^FATAL \([^ ]*\).*/\1/p' | sort -u
}

# A Buildkite annotation (annotation.md, its style in annotation-style),
# which the pipeline's step posts: the result, the report's state and
# settling time, and its services.
write_annotation() {
    local style="$1" title="$2"
    {
        echo "#### Boot test: $title"
        if test -f "$analyze"
        then
            echo
            echo '```'
            sed -n '/^state:/,/^$/p' "$analyze" | sed '/^$/d'
            echo '```'
        fi
        if test -f "$analyze"
        then
            echo
            echo '<details><summary>Services (nitroctl list)</summary>'
            echo
            echo '```'
            sed '1,/^$/d' "$analyze"
            echo '```'
            echo '</details>'
        fi
        if test "$result" = "state" && test -n "$(failed_services)"
        then
            echo
            echo 'Failed to start:'
            echo
            failed_services | sed 's/^/- /'
        fi
        if test "$style" = "error"
        then
            echo
            echo '<details><summary>The serial console'"'"'s last lines</summary>'
            echo
            echo '```'
            clean "$LOG" | tail -n "$SERIAL_TAIL"
            echo '```'
            echo '</details>'
        fi
    } > "$OUT/annotation.md"
    echo "$style" > "$OUT/annotation-style"
}
case "$result" in
    pass)
        echo "boot-test: PASS: login: after ${elapsed}s, and running${GUEST:+, and the guest script passed}"
        write_annotation success "\`login:\` after ${elapsed} s, and running${GUEST:+, and the guest script passed}"
        if test "$KEEP" != "1" && test -z "$IMAGE"
        then
            rm -f "$IMG"
        fi
        ;;
    state)
        failed_services | sed 's/^/boot-test: failed to start: /' >&2
        echo "boot-test: FAIL: login: after ${elapsed}s, but the system is ${state:-in no state it told} (not running)" >&2
        write_annotation error "FAIL, \`login:\` after ${elapsed} s, but ${state:-no state}, not running"
        exit 1
        ;;
    guest)
        how="did not finish within ${GUEST_WAIT}s"
        if test -n "$guest_status"
        then
            how="exited $guest_status"
        fi
        echo "boot-test: FAIL: login: after ${elapsed}s, and running, but the guest script $how" >&2
        write_annotation error "FAIL, \`login:\` after ${elapsed} s, and running, but the guest script $how"
        exit 1
        ;;
    timeout)
        echo "boot-test: FAIL: no login: within ${TIMEOUT}s; QEMU killed" >&2
        write_annotation error "FAIL, no \`login:\` within ${TIMEOUT} s"
        exit 1
        ;;
    exited)
        cat "$OUT/qemu.log" >&2
        echo "boot-test: FAIL: QEMU exited (status $qemu_rc) after ${elapsed}s, with no login: prompt" >&2
        write_annotation error "FAIL, QEMU exited (status $qemu_rc) after ${elapsed} s with no \`login:\`"
        exit 1
        ;;
    stuck)
        echo "boot-test: FAIL: the boot came to a dead end after ${elapsed}s (see the serial log above)" >&2
        write_annotation error "FAIL, a dead end after ${elapsed} s"
        exit 1
        ;;
esac
