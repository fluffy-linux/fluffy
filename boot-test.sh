#!/usr/bin/env bash
# boot-test.sh: install the packages of RECIPEs (none: the packages its
# fstab keeps) from a built Fluffy root on a fresh disk image and boot it
# under QEMU/KVM; it passes when a getty's
# "login:" prompt reaches the serial console and systemd says the system is
# running (systemctl is-system-running: no unit failed).  Or a fresh image
# given the world TAG by swctl (--install), or an image already made
# (--image), booted so.
#
# Usage: sudo FLUFFY=/mnt/ci ./boot-test.sh [options] [RECIPE...]
#        sudo ./boot-test.sh [options] --install TAG
#        sudo ./boot-test.sh [options] --image FILE
#
# Options (each also settable by the environment variable in capitals):
#   --timeout N   hard limit, in seconds, from QEMU's start to "login:"
#                 (TIMEOUT, default 180): QEMU runs under timeout(1), is
#                 killed when it expires, and the test fails
#   --out DIR     where the image, the logs and the serial console's log
#                 go (OUT, default ./boot-test)
#   --keep        keep the image after a pass (KEEP=1; it is always kept
#                 after a failure)
#   --analyze     also have the guest send systemd-analyze's report and
#                 plot (ANALYZE=1): a script that needs bash, coreutils
#                 and gzip, so only for a set of packages that has them
#   --install TAG instead of RECIPEs from FLUFFY, what an installed system
#                 starts as (INSTALL=TAG): the image bootstrapped (its
#                 trust, the checkout's), its source pointed at the world
#                 TAG of the same registry, and swctl upgrade run on it
#   --image FILE  boot FILE, an image made before (IMAGE=FILE; with
#                 --keep, by --install), as it is, and keep it
#   --guest FILE  also run FILE, a script, in the guest once boot has
#                 finished (GUEST=FILE), as root, its output on a fourth
#                 serial port; the test fails unless it exits 0 within
#                 GUEST_WAIT s.  It is put in the image (with --image too,
#                 which it changes) as /etc/boot-test-guest, with its unit
#
# Environment:
#   FLUFFY        a Fluffy root holding RECIPEs' images and their lines
#                 (RECIPEs alone)
#   SIZE          the image's size (default 5G)
#   MEM, SMP      the guest's memory in MiB (default 2048) and CPUs (2)
#   SERIAL_TAIL   how many of the serial log's last lines to print (30)
#   ANALYZE_WAIT  after login:, how long to wait for the guest's state
#                 (and systemd-analyze report) (default 60 s)
#   GUEST_WAIT    after login:, how long to wait for --guest's script to
#                 finish (default 300 s)
#
# Outputs, in OUT: serial.log (the console), state.log (the guest's
# systemctl is-system-running, on its third serial port, with nothing but
# systemd), report.log (with --analyze, the guest's systemd-analyze
# report, on its second serial port), boot-analyze.txt
# (systemd-analyze time, critical-chain and blame), boot-plot.svg
# (systemd-analyze plot), guest.log (with --guest, its script's output
# and status), and annotation.md with annotation-style, a Buildkite
# annotation of them.
#
# The image is what an install would make: GPT with a BIOS boot partition
# and a btrfs root whose subvolume @ is the Fluffy root, holding RECIPEs'
# images (swbuild deploy); bootstrap.sh prepares the rest (/etc/fstab, /init,
# /boot/grub/grub.cfg...), and Fluffy's grub is installed by the image's
# own /init, which mounts the image's packages as at boot, in a mount
# namespace of its own, and runs grub-install there (sw/init.c), so
# /init's mounts are tried before the boot.  grub.cfg is write_grub's
# (common.sh), as on any system, the test giving only its settings
# (boot/grub/ci.head and ci.cmdline): grub's serial terminal, and
# console=ttyS0 for the kernel, so systemd's getty generator starts a
# getty there.  The firmware is QEMU's own (SeaBIOS).
#
# Exit status: 0 when "login:" appeared in time and the state is running; 1
# otherwise (no login: within the timeout, QEMU exited, a kernel panic, a
# dead /init, grub found nothing to boot, a state other than running or
# none, or a step before the boot failed).  QEMU is killed, and
# the loop device and the mounts are released, however it ends.
#
# Needs: root, /dev/kvm, chroot, qemu-system-x86_64,
# timeout, sgdisk, losetup, mkfs.btrfs, btrfs, unshare, ctypes.sh (common.sh).
set -euo pipefail
RECIPES=()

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
        -h|--help) usage ;;
        -*) echo "boot-test: unknown argument: $1" >&2; usage ;;
        *) RECIPES+=("$1"); shift ;;
    esac
done
INSTALL="${INSTALL:-}" IMAGE="${IMAGE:-}"
# From FLUFFY (RECIPEs, or none: the kept set), unless --install or --image.
case "${#RECIPES[@]}:${INSTALL:+i}:${IMAGE:+m}" in
    *::|0:i:|0::m) ;;
    *) usage ;;
esac
DEPLOY=""
if test -z "$INSTALL$IMAGE"
then
    DEPLOY=1
fi
TIMEOUT="${TIMEOUT:-180}"
OUT="${OUT:-$PWD/boot-test}"
KEEP="${KEEP:-0}"
ANALYZE="${ANALYZE:-0}"
ANALYZE_WAIT="${ANALYZE_WAIT:-60}"
GUEST="${GUEST:-}"
GUEST_WAIT="${GUEST_WAIT:-300}"
if test -n "$GUEST"
then
    if ! GUEST="$(realpath -e "$GUEST")"
    then
        die "no guest script $GUEST"
    fi
fi
export TIMEOUT OUT KEEP ANALYZE ANALYZE_WAIT INSTALL IMAGE GUEST GUEST_WAIT

if ! test "$(id -u)" = "0"
then
    die "must run as root (sudo)"
fi

# Every mount in a mount namespace of its own: none propagates into the
# host's, and all go away with this script however it ends.
if test -z "${BOOT_TEST_UNSHARED:-}"
then
    BOOT_TEST_UNSHARED=1 exec unshare -m --propagation private "$0" "${RECIPES[@]}"
fi

if test -n "$DEPLOY"
then
    FLUFFY="$(realpath "${FLUFFY:?set FLUFFY to the built Fluffy root}")"
fi
REPO="$(dirname "$(realpath "$0")")"
# (common.sh: attach_image.)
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
if test -n "$DEPLOY" && ! test -s "$FLUFFY/sw/.build/fstab"
then
    die "$FLUFFY has no built world ($FLUFFY/sw/.build/fstab)"
fi
if ! test -c /dev/kvm
then
    die "no /dev/kvm"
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
            umount "$MNT"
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

# put_guest ROOT: --guest's script in ROOT as /etc/boot-test-guest, and a
# unit that runs it once boot has finished (/etc/boot-test-guest-run),
# its output and then "@@boot-test-guest-end@@ STATUS" on the fourth
# serial port, ttyS3 (QEMU writes it to guest.log).  Type=exec, as the
# state's.  Through a pipe and builtins alone (no cat: the least set has
# no coreutils), not straight to the tty: systemd's tools query a
# terminal.
put_guest() {
    install -m 0755 "$GUEST" "$1/etc/boot-test-guest"
    cat > "$1/etc/boot-test-guest-run" << "EOF"
#!/sw/bash/bin/bash
export PATH='/sw/*/bin' TERM=dumb COLUMNS=80 LINES=24 SYSTEMD_COLORS=0 SYSTEMD_PAGER=cat
systemctl is-system-running --wait > /dev/null 2>&1
{
    /etc/boot-test-guest
    echo "@@boot-test-guest-end@@ $?"
} 2>&1 | while IFS= read -r l; do printf '%s\n' "$l"; done > /dev/ttyS3
EOF
    chmod 755 "$1/etc/boot-test-guest-run"
    mkdir -p "$1/etc/systemd/system/multi-user.target.wants"
    cat > "$1/etc/systemd/system/boot-test-guest.service" << "EOF"
[Unit]
Description=boot-test: the guest script, on the fourth serial port
After=multi-user.target

[Service]
Type=exec
ExecStart=/etc/boot-test-guest-run

[Install]
WantedBy=multi-user.target
EOF
    ln -sf ../boot-test-guest.service "$1/etc/systemd/system/multi-user.target.wants/boot-test-guest.service"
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

# GPT: a BIOS boot partition, where grub's i386-pc core goes, and the root.
truncate -s "$SIZE" "$IMG"
sgdisk -o \
    -n 1:0:+1M -t 1:ef02 -c 1:bios \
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
cp "$REPO/boot/grub/ci.cmdline" "$MNT/etc/sw/cmdline"
: > "$MNT/etc/sw/grub.entries"
# The images a running system of RECIPEs mounts, and their lines as the
# image's /etc/swbuild/fstab, from FLUFFY's (swbuild deploy: only what
# their lines name, no earlier build's image FLUFFY/sw may hold), the
# recipes' paths the caller's; then bootstrap.sh makes the rest of the
# root: its /etc/sw/fstab from those lines, /init, grub.cfg.
# Or, --install: what an installed system starts as: bootstrapped (its
# trust), its one source pointed at the world TAG of the same registry,
# and swctl upgrade (the world's kept packages and all they need, into
# /var/sw and /etc/sw/fstab; /init and grub.cfg from them).
if test -n "$INSTALL"
then
    if ! (cd "$REPO" && FLUFFY="$MNT" ./bootstrap.sh) > "$OUT/bootstrap.log" 2>&1
    then
        cat "$OUT/bootstrap.log" >&2
        die "bootstrap.sh failed on the image"
    fi
    sources=("$MNT"/etc/sw/*.fstab.image)
    if (( ${#sources[@]} != 1 )) || test ! -f "${sources[0]}"
    then
        die "the image has no one source (/etc/sw/*.fstab.image)"
    fi
    ref="$(< "${sources[0]}")"
    printf '%s:%s\n' "${ref%:*}" "$INSTALL" > "${sources[0]}"
    if ! FLUFFY="$MNT" bash "$REPO/swctl" upgrade > "$OUT/install.log" 2>&1
    then
        cat "$OUT/install.log" >&2
        die "swctl upgrade failed on the image"
    fi
else
    if ! FLUFFY="$FLUFFY" "$REPO/swbuild" deploy "$MNT" "${RECIPES[@]}" > "$OUT/deploy.log" 2>&1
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
if ! chroot "$MNT" /init grub-install --target=i386-pc --boot-directory=/boot "$LOOP" \
    > "$OUT/grub-install.log" 2>&1
then
    cat "$OUT/grub-install.log" >&2
    die "grub-install failed"
fi
# Its grub.cfg, now that it has a grub: bootstrap.sh again, which does
# only what is not done yet, and writes a root's once it boots (grub
# installed, swctl mounted).
if ! (cd "$REPO" && FLUFFY="$MNT" ./bootstrap.sh) > "$OUT/bootstrap-grub.log" 2>&1
then
    cat "$OUT/bootstrap-grub.log" >&2
    die "bootstrap.sh failed on the image, with grub installed"
fi
cfg="$MNT/boot/grub/grub.cfg"
if ! test -f "$cfg"
then
    cat "$OUT/bootstrap-grub.log" >&2
    die "no grub.cfg was written on the image (the image mounts no /sw/linux, or no /sw/swctl)"
fi
cp "$cfg" "$OUT/grub.cfg"

# The system's state once boot has finished, on a third serial port, ttyS2
# (QEMU writes it to state.log), with nothing but systemd, which every set
# of packages booted has: systemctl is-system-running --wait.  Type=exec,
# so the unit is up at once and doesn't hold up the boot it waits for; its
# exit status ignored (-), so a degraded system's unit doesn't fail too.
# Straight to the tty: TERM, COLUMNS and LINES given and colours off, so
# systemctl asks the terminal nothing (it would wait for answers that never
# come).  Only in this throwaway image.
mkdir -p "$MNT/etc/systemd/system/multi-user.target.wants"
cat > "$MNT/etc/systemd/system/boot-test-state.service" << "EOF"
[Unit]
Description=boot-test: the system's state on the third serial port
After=multi-user.target

[Service]
Type=exec
Environment=TERM=dumb COLUMNS=80 LINES=24 SYSTEMD_COLORS=0 SYSTEMD_PAGER=cat
ExecStart=-/sw/systemd/bin/systemctl is-system-running --wait
StandardOutput=file:/dev/ttyS2
StandardError=file:/dev/ttyS2

[Install]
WantedBy=multi-user.target
EOF
ln -sf ../boot-test-state.service "$MNT/etc/systemd/system/multi-user.target.wants/boot-test-state.service"

# With --analyze, the boot's own measurements, from systemd-analyze, once
# boot has finished: on a second serial port between markers, the plot (an
# SVG timeline) gzipped and in base64.  The host stops the guest once it
# has login:, the state and the report.  Type=exec, as above.
if test "$ANALYZE" = "1"
then
cat > "$MNT/etc/boot-test-analyze" << "EOF"
#!/sw/bash/bin/bash
export PATH='/sw/*/bin' SYSTEMD_COLORS=0 SYSTEMD_PAGER=cat TERM=dumb
systemctl is-system-running --wait > /dev/null 2>&1
# On the second serial port, ttyS1 (QEMU writes it to report.log): the
# getty owns the console's, ttyS0, and hangs it up when it starts.  Through
# a pipe, not straight to the tty: on a terminal, systemd's tools query it
# (cursor position, OSC context) and wait for answers that never come.
{
    echo "@@boot-test-analyze-begin@@"
    echo "state: $(systemctl is-system-running)"
    systemd-analyze time
    echo
    systemd-analyze critical-chain
    echo
    systemd-analyze blame | head -n 40
    echo "@@boot-test-analyze-end@@"
    echo "@@boot-test-plot-begin@@"
    systemd-analyze plot | gzip -9 | base64
    echo "@@boot-test-plot-end@@"
} 2>&1 | cat > /dev/ttyS1
EOF
chmod 755 "$MNT/etc/boot-test-analyze"
cat > "$MNT/etc/systemd/system/boot-test-analyze.service" << "EOF"
[Unit]
Description=boot-test: systemd-analyze on the serial console
After=multi-user.target

[Service]
Type=exec
ExecStart=/etc/boot-test-analyze

[Install]
WantedBy=multi-user.target
EOF
ln -sf ../boot-test-analyze.service "$MNT/etc/systemd/system/multi-user.target.wants/boot-test-analyze.service"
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
say "booting, the serial console in $LOG, for up to ${TIMEOUT}s"
start="$(date +%s.%N)"
# QEMU runs under timeout(1): the hard limit, whatever happens here.
timeout --kill-after=5 "$TIMEOUT" \
    qemu-system-x86_64 -enable-kvm -machine q35 -cpu host -smp "$SMP" -m "$MEM" \
    -drive "file=$IMG,format=raw,if=virtio" \
    -nic none -no-reboot \
    -nographic -monitor none -serial "file:$LOG" -serial "file:$REPORT" -serial "file:$STATE" -serial "file:$GUEST_LOG" \
    < /dev/null > "$OUT/qemu.log" 2>&1 &
QEMU_PID=$!

result="" qemu_rc=""
while test -z "$result"
do
    if grep -aq 'login:' "$LOG" 2>/dev/null
    then
        result=pass
    elif grep -aqE 'Kernel panic|init: FATAL: emergency shell failed|Failed to boot both default and fallback' "$LOG" 2>/dev/null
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
    else
        sleep 0.2
    fi
done
elapsed="$(awk -v a="$start" -v b="$(date +%s.%N)" 'BEGIN { printf "%.1f", b - a }')"
# After login:, wait for the guest's state (and, with --analyze, its
# systemd-analyze report), up to ANALYZE_WAIT seconds, but not past QEMU's
# hard limit; then, with --guest, for its script, up to GUEST_WAIT
# seconds; then stop QEMU.
if test "$result" = "pass" && test -n "$QEMU_PID"
then
    for _ in $(seq $(( ANALYZE_WAIT * 5 )))
    do
        if grep -aqE '^[a-z]+' "$STATE" 2>/dev/null
        then
            if ! test "$ANALYZE" = "1"
            then
                break
            fi
            if grep -aq '@@boot-test-plot-end@@' "$REPORT" 2>/dev/null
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

# The log without terminal control sequences and carriage returns.
clean_log() {
    sed 's/\x1b\[[0-9;?!]*[A-Za-z]//g; s/\x1b\][^\x07\x1b]*\(\x07\|\x1b\\\)//g; s/\x1bP[^\x1b]*\x1b\\//g; s/\x1b[78]//g; s/\r//g' "$LOG" 2>/dev/null
}
# The guest's state: running, or what it was instead (degraded: a unit
# failed), or none.  login: alone isn't a pass.
state="$(tr -d '\r' < "$STATE" 2>/dev/null | grep -aoE '^[a-z]+' | head -n 1 || true)"
if test "$result" = "pass" && test "$state" != "running"
then
    result=state
fi
# --guest's script's status, or none (it never finished).
guest_status=""
if test -n "$GUEST"
then
    guest_status="$(tr -d '\r' < "$GUEST_LOG" 2>/dev/null | sed -n 's/^@@boot-test-guest-end@@ \([0-9]*\)$/\1/p' | head -n 1)"
    if test "$result" = "pass" && test "$guest_status" != "0"
    then
        result=guest
    fi
fi
# systemd-analyze's report and plot, when the guest sent them.
analyze="$OUT/boot-analyze.txt" plot="$OUT/boot-plot.svg"
rm -f "$analyze" "$plot"
tr -d '\r' < "$REPORT" 2>/dev/null | sed -n '/@@boot-test-analyze-begin@@/,/@@boot-test-analyze-end@@/{//!p}' > "$analyze"
if ! test -s "$analyze"
then
    rm -f "$analyze"
fi
tr -d '\r' < "$REPORT" 2>/dev/null | sed -n '/@@boot-test-plot-begin@@/,/@@boot-test-plot-end@@/{//!p}' | base64 -d 2>/dev/null | gunzip > "$plot" 2>/dev/null || true
if ! test -s "$plot"
then
    rm -f "$plot"
fi

# The log's tail, without the report's blocks.
echo "----- the last $SERIAL_TAIL lines of $LOG"
clean_log | sed '/@@boot-test-analyze-begin@@/,/@@boot-test-plot-end@@/d' | tail -n "$SERIAL_TAIL"
echo
echo "-----"
if test -f "$analyze"
then
    cat "$analyze"
    echo "-----"
elif test "$ANALYZE" = "1"
then
    echo "boot-test: no systemd-analyze report from the guest (the test judges by login: and the state)"
fi
echo "state: ${state:-none}"
if test -n "$GUEST"
then
    echo "----- the guest script ($GUEST_LOG)"
    tr -d '\r' < "$GUEST_LOG" 2>/dev/null | grep -av '^@@boot-test-guest-end@@' || true
    echo "-----"
    echo "guest script: ${guest_status:+status }${guest_status:-did not finish}"
fi
# The units that failed, as the console said.
failed_units() {
    clean_log | sed -n 's/.*\[FAILED\] Failed to start \(.*\)\.$/\1/p' | sort -u
}

# A Buildkite annotation (annotation.md, its style in annotation-style),
# which the pipeline's step posts: the result, systemd-analyze's times, the
# plot from the step's artifacts, and the critical chain.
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
        if test -f "$plot"
        then
            echo
            echo '<img src="artifact://boot-test/boot-plot.svg" alt="systemd-analyze plot of the boot">'
        fi
        if test -f "$analyze"
        then
            echo
            echo '<details><summary>Critical chain and slowest units</summary>'
            echo
            echo '```'
            sed '1,/^$/d' "$analyze"
            echo '```'
            echo '</details>'
        fi
        if test "$result" = "state" && test -n "$(failed_units)"
        then
            echo
            echo 'Failed to start:'
            echo
            failed_units | sed 's/^/- /'
        fi
        if test "$style" = "error"
        then
            echo
            echo '<details><summary>The serial console'"'"'s last lines</summary>'
            echo
            echo '```'
            clean_log | sed '/@@boot-test-analyze-begin@@/,/@@boot-test-plot-end@@/d' | tail -n "$SERIAL_TAIL"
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
        failed_units | sed 's/^/boot-test: failed to start: /' >&2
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
