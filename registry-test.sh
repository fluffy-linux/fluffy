#!/bin/bash
# registry-test.sh: libfluffy's registry client, and swctl's upgrade, add
# and remove with it, against a registry of the test's own on 127.0.0.1
# (registry-test/server.mjs, serving what registry-test/contents.sh
# makes): retries, resumes, a token renewed or refused, more than 300
# blobs at once, indexes and their entries, worlds signed or not, each
# kind of bad world, a root's sources and selection broken each way, the
# lock and what a swctl cut short leaves.  Every case checked against
# what it must give.  Unprivileged: swctl runs on roots in directories
# (FLUFFY), which mount nothing in what these cases do.
#
# Usage: ./registry-test.sh [--out DIR]
#
# Needs the host's cc with libmount's and libcrypto's headers, node,
# curl, openssl and signify-openbsd (as CI's agents are provisioned).
# Outputs, in DIR (default ./registry-test-out): the registry's files and
# its log (reg/server.log), the driver's and each swctl case's output.
set -euo pipefail

die() { echo "registry-test: $*" >&2; exit 1; }
say() { echo "registry-test: $*" >&2; }

OUT="$PWD/registry-test-out"
if test "${1:-}" == --out
then
    OUT="$(realpath -m "${2:?}")"
    shift 2
fi
if test $# -ne 0
then
    die "Usage: $0 [--out DIR]"
fi
REPO="$(dirname "$(realpath "$0")")"
rm -rf "$OUT"
mkdir -p "$OUT"

# The checkout's swctl and the driver, with the checkout's libfluffy.
say "building swctl and the driver"
lib=("$REPO/libfluffy-core.c" "$REPO/libfluffy.c")
cc -O2 -Wall -Wextra -Werror -I"$REPO" "$REPO/swctl.c" "${lib[@]}" -lmount -lcrypto -lcurl -o "$OUT/swctl"
cc -O2 -Wall -Wextra -Werror -I"$REPO" "$REPO/registry-test/driver.c" "${lib[@]}" -lmount -lcrypto -lcurl -o "$OUT/driver"

say "the registry's contents"
bash "$REPO/registry-test/contents.sh" "$OUT"
node "$REPO/registry-test/server.mjs" "$OUT/reg" &
server=$!
trap 'kill "$server" 2> /dev/null || true' EXIT
for _ in $(seq 100)
do
    if test -e "$OUT/reg/port"
    then
        break
    fi
    sleep 0.1
done
if ! test -e "$OUT/reg/port"
then
    die "the registry didn't start"
fi
port="$(< "$OUT/reg/port")"
export CURL_CA_BUNDLE="$OUT/cert.pem"

say "libfluffy's client (driver), against 127.0.0.1:$port"
rc=0
"$OUT/driver" "$port" "$OUT" > "$OUT/driver.log" 2>&1 || rc=$?
grep '^FAIL' "$OUT/driver.log" >&2 || true
if test "$rc" != 0
then
    die "the driver failed ($OUT/driver.log)"
fi

# The root, in a directory: the test's key trusted, its source the
# registry's fluffy/test at a tag (point TAG).
r="$OUT/root"
fresh() {
    rm -rf "$r"
    mkdir -p "$r/etc/sw"
    cp "$OUT/test.pub" "$r/etc/sw/test.fstab.pub"
    point w-good
}
point() {
    echo "127.0.0.1:$port/fluffy/test:$1" > "$r/etc/sw/test.fstab.image"
}
# expect RC TEXT ARG...: swctl ARGs on the root exit RC, saying TEXT.
n=0 failed=0
expect() {
    local want_rc="$1" want="$2" got rc=0
    shift 2
    n=$(( n + 1 ))
    got="$(FLUFFY="$r" "$OUT/swctl" "$@" 2>&1)" || rc=$?
    printf '== %s\n%s\nrc=%s\n' "$*" "$got" "$rc" >> "$OUT/swctl.log"
    if test "$rc" != "$want_rc" || [[ "$got" != *"$want"* ]]
    then
        echo "FAIL swctl $* (case $n): rc $rc, wanted $want_rc, saying: $want; it said:" >&2
        echo "$got" >&2
        failed=1
    fi
}

# said RC ARG... <<< TEXT: swctl ARGs on the root exit RC, saying exactly
# TEXT (a change's summary: the user's, 2026-12-18), stdout and stderr.
said() {
    local want_rc="$1" want got rc=0
    shift
    want="$(cat)"
    n=$(( n + 1 ))
    got="$(FLUFFY="$r" "$OUT/swctl" "$@" 2>&1)" || rc=$?
    printf '== %s\n%s\nrc=%s\n' "$*" "$got" "$rc" >> "$OUT/swctl.log"
    if test "$rc" != "$want_rc" || test "$got" != "$want"
    then
        echo "FAIL swctl $* (case $n): rc $rc, wanted $want_rc, saying:" >&2
        echo "$want" >&2
        echo "it said:" >&2
        echo "$got" >&2
        failed=1
    fi
}

# listed RC ARG... <<< TEXT: swctl ARGs on the root exit RC, printing
# exactly TEXT on stdout (a listing), nothing on stderr.
listed() {
    local want_rc="$1" want got rc=0
    shift
    want="$(cat)"
    n=$(( n + 1 ))
    got="$(FLUFFY="$r" "$OUT/swctl" "$@" 2> "$OUT/stderr")" || rc=$?
    printf '== %s\n%s\nrc=%s\n' "$*" "$got" "$rc" >> "$OUT/swctl.log"
    if test "$rc" != "$want_rc" || test "$got" != "$want" || test -s "$OUT/stderr"
    then
        echo "FAIL swctl $* (case $n): rc $rc, wanted $want_rc, printing:" >&2
        echo "$want" >&2
        echo "it printed:" >&2
        echo "$got" >&2
        cat "$OUT/stderr" >&2
        failed=1
    fi
}

say "swctl, against 127.0.0.1:$port"
: > "$OUT/swctl.log"
fresh
expect 1 "swctl: no world installed ($r/var/sw/fstab): swctl upgrade first" add foo
expect 1 "swctl: nothing installed ($r/etc/sw/fstab): swctl upgrade first" list installed
expect 1 "swctl: no world installed ($r/var/sw/fstab): swctl upgrade first" list available
expect 1 "swctl: no world installed ($r/var/sw/fstab): swctl upgrade first" list
# A change says what it did, one line a kind (the images here are a
# line of text each: 0 KiB used or freed).
said 0 upgrade <<< $'bar, foo, system added\n0 KiB used'
# The world installed already: its manifest read, nothing fetched.
seen="$(wc -l < "$OUT/reg/server.log")"
said 0 upgrade <<< "nothing to upgrade"
if tail -n +"$(( seen + 1 ))" "$OUT/reg/server.log" | grep -q '/blobs/'
then
    echo "FAIL swctl upgrade, the world installed already, fetched a blob" >&2
    failed=1
fi
said 0 add baz <<< $'baz added\n0 KiB used'
said 0 add baz <<< "baz is already installed"
said 0 remove baz <<< $'baz removed\n0 KiB freed'
said 0 add --group mine baz <<< $'baz added\n0 KiB used'
# The listings (NOTES, "Listing"): foo added directly to the default
# group, and needed by system (the group system's) too; bar needed by
# foo alone; baz in the group mine.
said 0 add foo <<< "foo is already installed"
listed 0 list installed << 'LISTED'
bar     3.0  (via foo; system: system)
baz     0.9  (via mine: baz)
foo     2.1  (via foo; system: system)
system  1.0  (via system: system)
LISTED
listed 0 why bar << 'LISTED'
bar 3.0
  foo > bar
  system: system > foo > bar
LISTED
listed 0 why foo << 'LISTED'
foo 2.1
  foo
  system: system > foo
LISTED
listed 0 why baz << 'LISTED'
baz 0.9
  mine: baz
LISTED
# Every package of the world installed: none available, and swctl list
# is swctl list installed.
listed 0 list available < /dev/null
listed 0 list << 'LISTED'
bar     3.0  (via foo; system: system)
baz     0.9  (via mine: baz)
foo     2.1  (via foo; system: system)
system  1.0  (via system: system)
LISTED
# (An installed version other than the world's: the selection's line of
# foo naming foo 2.0's image, by hand; the listings only read it.  An
# installed package's version is the installed image's.)
cp "$r/etc/sw/fstab" "$OUT/selection.list"
sed -i 's|/var/sw/foo-2\.1\.|/var/sw/foo-2.0.|' "$r/etc/sw/fstab"
listed 0 list << 'LISTED'
bar     3.0  (via foo; system: system)
baz     0.9  (via mine: baz)
foo     2.0  (via foo; system: system)
system  1.0  (via system: system)
LISTED
cp "$OUT/selection.list" "$r/etc/sw/fstab"
expect 1 "swctl: nosuch is not installed" why nosuch
expect 1 "Usage: $OUT/swctl why <package>" why
expect 1 "Usage: $OUT/swctl list [installed|available]" list everything
expect 1 "Usage: $OUT/swctl list [installed|available]" list installed available
said 0 remove foo <<< "foo stays: another group, or what one needs, needs it"
said 0 remove --group mine baz <<< $'baz removed\n0 KiB freed'
# baz no longer installed: available, and listed with no reason; foo
# out of the default group, kept by system alone.
listed 0 list available <<< "baz  0.9"
listed 0 list << 'LISTED'
bar     3.0  (via system: system)
baz     0.9
foo     2.1  (via system: system)
system  1.0  (via system: system)
LISTED
expect 1 "swctl: foo is in no group; it is needed by system " remove foo
expect 1 "swctl: the installed world has no package nosuch" add nosuch
point w-index
said 0 upgrade <<< "nothing to upgrade"
point w-drop
said 0 upgrade << 'SAID'
nothing to upgrade
bar stays as installed: the world has it no longer, and a group needs it
SAID
said 0 add baz <<< $'baz added\n0 KiB used'
said 0 remove baz <<< $'baz removed\n0 KiB freed'
# A line without its size, and one whose size is wrong: refused where
# its image is fetched (baz, added), not before.
point w-nosize
said 0 upgrade <<< "nothing to upgrade"
expect 1 "swctl: the line of /sw/baz has no X-fluffy.size" add baz
point w-badsize
said 0 upgrade <<< "nothing to upgrade"
expect 1 "is 17 bytes, not the 5 its line gives" add baz
point w-drop
expect 0 "bar stays as installed" upgrade
point w-older
expect 1 "is older (2026-12-01T12:00:00Z) than the world installed (2026-12-17T12:00:00Z)" upgrade
point w-twolines
expect 1 "swctl: two lines of baz in the world" upgrade
point w-badtarget
expect 1 "swctl: a world's line mounts no /sw/NAME: /opt/baz" upgrade
point w-nosum
expect 1 "swctl: the world's line of quux names no image by its sha256" upgrade
point w-otherpkg
expect 1 "swctl: the world's line of zed names another package's image" upgrade
point w-pass1
expect 1 "swctl: the world's line of bar names another package's image" upgrade
point w-cross
expect 1 "is a cross world, which nothing is installed from" upgrade
point w-noheader
expect 1 "is no world manifest" upgrade
point w-format2
expect 1 "is a world of format 2; this swctl reads format 3" upgrade
point w-nolayer
expect 1 "has no fstab layer" upgrade
point w-nosig
expect 1 "swctl: no signature of the world" upgrade
point w-nolayersize
expect 1 "has no fstab layer" upgrade
point w-badsig
expect 1 "is not signed by a trusted key ($r/etc/sw/test.fstab.pub)" upgrade
point w-err
expect 1 "registry: GET manifest w-err: HTTP 500" upgrade
point w-missing
expect 1 "swctl: no world 127.0.0.1:$port/fluffy/test:w-missing" upgrade
point w-deep
expect 1 "names no world of linux/" upgrade
point w-good
cp "$OUT/test.pub" "$r/etc/sw/second.fstab.image"
expect 1 "more than one source" add baz
rm "$r/etc/sw/second.fstab.image"
mv "$r/etc/sw/test.fstab.image" "$OUT/image"
expect 1 "no source ($r/etc/sw/*.fstab.image)" add baz
echo 'not a ref' > "$r/etc/sw/test.fstab.image"
expect 1 "names no REGISTRY:TAG: not a ref" add baz
mv "$OUT/image" "$r/etc/sw/test.fstab.image"
mv "$r/etc/sw/test.fstab.pub" "$OUT/pub"
expect 1 "swctl: no trusted keys ($r/etc/sw/*.fstab.pub)" upgrade
mv "$OUT/pub" "$r/etc/sw/test.fstab.pub"
touch "$r/var/sw/a.new" "$r/var/sw/b.put" "$r/swmount.new" "$r/etc/sw/fstab.new"
said 0 add baz << SAID
swctl: $r/etc/sw/fstab.new, left by a swctl cut short, removed
swctl: $r/var/sw/a.new, left by a swctl cut short, removed
swctl: $r/var/sw/b.put, left by a swctl cut short, removed
swctl: $r/swmount.new, left by a swctl cut short, removed
baz added
0 KiB used
SAID
flock "$r/var/sw/swctl.lock" sleep 2 &
holder=$!
sleep 0.5
expect 0 "swctl: waiting for swctl PID" remove baz
wait "$holder"
# On a terminal (script(1)'s, 60 columns, no locale: ASCII), the
# download meter, big's 3 MiB: frames drawn, the first one's total exact
# (its line's X-fluffy.size) as every one's, none wider than the
# terminal, and the last erased before swctl's summary.  (A frame ends
# "RATE/s  DONE/ALL".)
point w-big
said 0 upgrade <<< "nothing to upgrade"
env -u LANG -u LC_ALL -u LC_CTYPE TERM=vt220 FLUFFY="$r" script -qfec "stty cols 60; $OUT/swctl add big" "$OUT/meter.raw" > /dev/null
if ! grep -q $'\r\033\[K#*-* 0 KiB / 3.0 MiB ' "$OUT/meter.raw" ||
    awk -v RS='\r' '/\/s  [0-9]+\/[0-9]+/ && !/ \/ 3\.0 MiB / { bad = 1 } END { exit !bad }' "$OUT/meter.raw" ||
    awk -v RS='\r' 'length($0) > 63 && /\/s  [0-9]+\/[0-9]+/ { bad = 1 } END { exit !bad }' "$OUT/meter.raw" ||
    ! grep -q $'\r\033\[Kbig added' "$OUT/meter.raw"
then
    echo "FAIL the download meter on a terminal ($OUT/meter.raw)" >&2
    failed=1
fi
said 0 remove big <<< $'big removed\n3.0 MiB freed'
# On Unkernel's kernel, as it names itself to a program compiled to
# WebAssembly (uname interposed by LD_PRELOAD: -unkernel+ after the host's
# release, the machine wasm64), and a terminal, the relay's notice before
# the first request, erased before the meter and the summary; off a
# terminal, nothing of it.
cat > "$OUT/unkernel-uname.c" << 'UNAME'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <string.h>
#include <sys/utsname.h>
int uname(struct utsname *u)
{
    int (*real)(struct utsname *) = (int (*)(struct utsname *))dlsym(RTLD_NEXT, "uname");
    int rc = real(u);
    strncat(u->release, "-unkernel+", sizeof(u->release) - strlen(u->release) - 1);
    strcpy(u->machine, "wasm64");
    return rc;
}
UNAME
cc -O2 -Wall -Werror -shared -fPIC "$OUT/unkernel-uname.c" -ldl -o "$OUT/unkernel-uname.so"
env -u LANG -u LC_ALL -u LC_CTYPE TERM=vt220 FLUFFY="$r" LD_PRELOAD="$OUT/unkernel-uname.so" \
    script -qfec "stty cols 60; $OUT/swctl add big" "$OUT/relay.raw" > /dev/null
if ! grep -q 'starting relay (~6 s)\.\.\. (browser only)'$'\r\033\[K' "$OUT/relay.raw" ||
    ! grep -q $'\r\033\[Kbig added' "$OUT/relay.raw"
then
    echo "FAIL the relay's notice on a terminal, on Unkernel ($OUT/relay.raw)" >&2
    failed=1
fi
n=$(( n + 1 ))
if test "$(FLUFFY="$r" LD_PRELOAD="$OUT/unkernel-uname.so" "$OUT/swctl" remove big 2>&1)" != $'big removed\n3.0 MiB freed'
then
    echo "FAIL the relay's notice off a terminal, on Unkernel: said something" >&2
    failed=1
fi
point w-drop
expect 0 "bar stays as installed" upgrade
# An upgrade: foo 2.1's image for 2.2's, 1 MiB more; bar, kept as
# installed, the world's again, the same image.  From the index, whose
# world for wasm64 it is.
point w-index
LD_PRELOAD="$OUT/unkernel-uname.so" said 0 upgrade <<< $'foo upgraded\n1.0 MiB used'
point w-good

cp "$r/etc/sw/fstab" "$OUT/selection"
broken() {
    { cat "$OUT/selection"; echo "$1"; } > "$r/etc/sw/fstab"
}
broken 'none mine none X-fluffy.needs=foo,X-fluffy.keep=1 0 0'
expect 1 "the line of mine has a keep mark (X-fluffy.keep=1): groups replaced keep marks" add baz
broken 'none .x none X-fluffy.needs=foo 0 0'
expect 1 "a group's name is no plain name: .x" add baz
broken 'none system none X-fluffy.needs=foo 0 0'
expect 1 "two lines of the group system" add baz
broken 'this line has" no end'
expect 1 "libmount cannot parse it" add baz
cp "$OUT/selection" "$r/etc/sw/fstab"
rm "$r/var/sw/fstab"
expect 1 "swctl: no world installed" add baz

if test "$failed" != 0
then
    die "swctl failed (above; $OUT/swctl.log)"
fi
say "PASS: libfluffy's client ($(grep -c '^PASS' "$OUT/driver.log") cases), swctl ($n cases)"
