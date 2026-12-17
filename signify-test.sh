#!/bin/bash
# signify-test.sh: libfluffy's fl_signify_verify, case by case, beside
# signify -V's verdict on the same files.  A world's signature is checked
# as signify checks it (the keynums equal, pure Ed25519), and its files
# are taken only in the form signify itself writes them, nothing else
# (the user, 2026-12-17): "untrusted comment: " and a comment of 1 to
# 1023 bytes, a newline, one line of base64 as signify writes it, a
# newline, nothing after.  signify is more lenient (blanks and CRs in the
# base64, any end), so on some malformed files the two differ, on
# purpose: each case says what libfluffy must say and what signify does,
# and a case where either says otherwise fails.  Signatures made by
# signify -S and by ci/sign-world, CI's, both verify.
#
# Usage: ./signify-test.sh [--out DIR]
#
# Needs the host's cc with libmount's, libcrypto's and libcurl's headers,
# openssl and signify-openbsd.  Outputs, in DIR (default
# ./signify-test-out): the keys, messages and signature files of every
# case, and the verdicts, verdicts.log.
set -euo pipefail

die() { echo "signify-test: $*" >&2; exit 1; }
say() { echo "signify-test: $*" >&2; }

OUT="$PWD/signify-test-out"
if test "${1:-}" = --out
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
cd "$OUT"

# verify PUB MSG SIG: libfluffy's verdict, 1 or 0, and why.
say "building the verifier, with the checkout's libfluffy"
cc -O2 -Wall -Wextra -Werror -I"$REPO" -x c - "$REPO/libfluffy-core.c" "$REPO/libfluffy.c" -lmount -lcrypto -lcurl \
    -o verify <<'C'
#include <stdio.h>
#include "libfluffy.h"
int main(int argc, char **argv)
{
    if (argc != 4)
        return 2;
    int ok = fl_signify_verify(argv[1], argv[2], argv[3]);
    printf("%d%s%s\n", ok, ok ? "" : " ", ok ? "" : fl_error());
    return 0;
}
C

say "keys, messages, signatures"
signify-openbsd -G -n -c "signify-test key public key" -p test.pub -s test.sec
signify-openbsd -G -n -p other.pub -s other.sec
# A world as CI makes one: its header, then lines; signed by signify -S
# and by ci/sign-world (CI's sign step), byte for byte the same.
{
    printf '# fluffy-world 2\n# commit %040d\n# created 2026-12-17T00:00:00Z\n# branch main\n# mode native\n' 0
    for i in $(seq 300)
    do
        printf '/var/sw/p%d-1.%064d.squashfs /sw/p%d squashfs X-fluffy.size=%d 0 0\n' "$i" "$i" "$i" "$i"
    done
} > w
signify-openbsd -S -s test.sec -m w -x w.sig
bash "$REPO/ci/sign-world" test.sec w w.ci.sig
if ! cmp -s w.sig w.ci.sig
then
    die "ci/sign-world's signature is not signify's (w.sig, w.ci.sig)"
fi
signify-openbsd -S -s other.sec -m w -x w.other.sig
: > empty
signify-openbsd -S -s other.sec -m empty -x empty.sig
cp w w.byte
printf '\x01' | dd of=w.byte bs=1 seek=100 conv=notrunc status=none
cp w w.trail
echo >> w.trail

# Files made from these: hex of a file's base64 line, changed, written
# back with a comment (mk COMMENT HEX FILE).
hex() { sed -n 2p "$1" | base64 -d | od -An -v -tx1 | tr -d ' \n'; }
mk() { printf 'untrusted comment: %s\n%s\n' "$1" "$(printf '%s' "$2" | xxd -r -p | base64 -w0)" > "$3"; }
k=$(hex test.pub) b=$(hex w.sig) ok=$(hex other.pub)
mk "keynum swapped" "${ok:0:4}${k:4:16}${ok:20}" keynum.pub
mk "sig byte" "${b:0:30}$(printf %02x $(( 0x${b:30:2} ^ 1 )))${b:32}" sigbyte.sig
mk "pkalg" "4565${k:4}" pkalg.pub
mk "short" "${k:0:82}" short.pub
mk "long" "${k}00" long.pub
mk "sig short" "${b:0:146}" short.sig
sed -n 2p test.pub > nocomment.pub
printf 'untrusted comment: x\n%s\n' 'RWQ!!!notbase64!!!' > badb64.pub
printf 'untrusted comment: x\n%s\n' "$(sed -n 2p test.pub | tr -d =)A" > pad.pub
# The forms signify writes, bent: each line of the key or the signature
# as signify wrote it (pc pb, sc sb), put together otherwise (form NAME
# PUB-TEXT SIG-TEXT: NAME.pub and NAME.sig).
pc=$(sed -n 1p test.pub) pb=$(sed -n 2p test.pub) sc=$(sed -n 1p w.sig) sb=$(sed -n 2p w.sig)
long=$(printf 'x%.0s' $(seq 1005))
form() { printf '%s' "$2" > "$1.pub"; printf '%s' "$3" > "$1.sig"; }
form good "$pc"$'\n'"$pb"$'\n' "$sc"$'\n'"$sb"$'\n'
form crlf-sig "$pc"$'\n'"$pb"$'\n' "$sc"$'\r\n'"$sb"$'\r\n'
form crlf-pub "$pc"$'\r\n'"$pb"$'\r\n' "$sc"$'\n'"$sb"$'\n'
form no-final-newline "$pc"$'\n'"$pb" "$sc"$'\n'"$sb"
form trailing-line "$pc"$'\n'"$pb"$'\n'"more"$'\n' "$sc"$'\n'"$sb"$'\n'
form space-in-b64 "$pc"$'\n'"${pb:0:20} ${pb:20}"$'\n' "$sc"$'\n'"$sb"$'\n'
form lead-space "$pc"$'\n'" $pb"$'\n' "$sc"$'\n'"$sb"$'\n'
form trail-space "$pc"$'\n'"$pb "$'\n' "$sc"$'\n'"$sb"$'\n'
form trail-space4 "$pc"$'\n'"$pb    "$'\n' "$sc"$'\n'"$sb"$'\n'
form sig-tab-end "$pc"$'\n'"$pb"$'\n' "$sc"$'\n'"$sb"$'\t\n'
form comment-empty "untrusted comment: "$'\n'"$pb"$'\n' "$sc"$'\n'"$sb"$'\n'
form comment-1023 "untrusted comment: ${long}${long:0:18}"$'\n'"$pb"$'\n' "$sc"$'\n'"$sb"$'\n'
form comment-1024 "untrusted comment: ${long}${long:0:19}"$'\n'"$pb"$'\n' "$sc"$'\n'"$sb"$'\n'
form comment-2000 "untrusted comment: ${long}${long}"$'\n'"$pb"$'\n' "$sc"$'\n'"$sb"$'\n'
form sig-comment-1024 "$pc"$'\n'"$pb"$'\n' "untrusted comment: ${long}${long:0:19}"$'\n'"$sb"$'\n'
form comment-nospace "untrusted comment:x"$'\n'"$pb"$'\n' "$sc"$'\n'"$sb"$'\n'
form comment-uppercase "UNTRUSTED COMMENT: x"$'\n'"$pb"$'\n' "$sc"$'\n'"$sb"$'\n'
form no-comment "$pb"$'\n' "$sc"$'\n'"$sb"$'\n'
form blank-before "$pc"$'\n'$'\n'"$pb"$'\n' "$sc"$'\n'"$sb"$'\n'
form sig-unpadded "$pc"$'\n'"$pb"$'\n' "$sc"$'\n'"${sb%=}"$'\n'
form sig-extra-pad "$pc"$'\n'"$pb"$'\n' "$sc"$'\n'"${sb}="$'\n'
form sig-split "$pc"$'\n'"$pb"$'\n' "$sc"$'\n'"${sb:0:40}"$'\n'"${sb:40}"$'\n'
form nul-after "$pc"$'\n'"$pb"$'\n' "$sc"$'\n'"$sb"$'\n'
printf '\0' >> nul-after.pub

# case NAME LIBFLUFFY SIGNIFY PUB MSG SIG: libfluffy must say LIBFLUFFY (1
# good, 0 not) and signify -V SIGNIFY; where they differ, libfluffy is
# the stricter on purpose (a form signify doesn't write).
n=0 failed=0
: > verdicts.log
case_() {
    local name="$1" want="$2" want_s="$3" l s
    n=$(( n + 1 ))
    l=$(./verify "$4" "$5" "$6")
    if signify-openbsd -V -q -p "$4" -m "$5" -x "$6" > /dev/null 2>&1
    then
        s=1
    else
        s=0
    fi
    printf '%-22s libfluffy=%s signify=%s\n' "$name" "$l" "$s" >> verdicts.log
    if test "${l%% *}" != "$want" || test "$s" != "$want_s"
    then
        echo "FAIL $name: libfluffy said $l (wanted $want), signify $s (wanted $want_s)" >&2
        failed=1
    fi
}
# signify's own files, and the 18 cases libfluffy and signify agree on.
case_ good-signify       1 1 test.pub w w.sig
case_ good-ci-sign-world 1 1 test.pub w w.ci.sig
case_ other-trusted-key  1 1 other.pub w w.other.sig
case_ wrong-key          0 0 test.pub w w.other.sig
case_ keynum-mismatch    0 0 keynum.pub w w.sig
case_ msg-1-byte         0 0 test.pub w.byte w.sig
case_ msg-trailing-nl    0 0 test.pub w.trail w.sig
case_ sig-1-byte         0 0 test.pub w sigbyte.sig
case_ pub-pkalg          0 0 pkalg.pub w w.sig
case_ pub-short          0 0 short.pub w w.sig
case_ pub-long           0 0 long.pub w w.sig
case_ sig-short          0 0 test.pub w short.sig
case_ pub-no-comment     0 0 nocomment.pub w w.sig
case_ pub-bad-base64     0 0 badb64.pub w w.sig
case_ pub-bad-padding    0 0 pad.pub w w.sig
case_ empty-msg-good     1 1 other.pub empty empty.sig
case_ empty-msg-wrong    0 0 test.pub empty empty.sig
case_ sig-missing        0 0 test.pub w nosuch.sig
# The forms, bent.  Refused by both:
for f in comment-nospace comment-uppercase no-comment blank-before sig-unpadded sig-extra-pad sig-split
do
    case_ "$f" 0 0 "$f.pub" w "$f.sig"
done
case_ comment-1023 1 1 comment-1023.pub w comment-1023.sig
# Refused by libfluffy alone, on purpose: signify takes them (its
# base64 reader skips blanks and CRs; it reads no further than the
# base64's newline; it limits a signature's comment to 1023 bytes, as
# it writes them, but not a key's).
for f in crlf-sig crlf-pub space-in-b64 lead-space trail-space trail-space4 sig-tab-end trailing-line nul-after \
    comment-1024
do
    case_ "$f" 0 1 "$f.pub" w "$f.sig"
done
# Refused by both since libfluffy reads signify's form alone (it took
# them before; signify never did).
for f in no-final-newline comment-empty comment-2000 sig-comment-1024
do
    case_ "$f" 0 0 "$f.pub" w "$f.sig"
done

if test "$failed" != 0
then
    die "$n cases, failures above ($OUT/verdicts.log)"
fi
say "PASS: $n cases ($OUT/verdicts.log)"
