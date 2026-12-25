# registry-test/contents.sh DIR: what registry-test.sh's registry serves,
# made in DIR: two throwaway signify key pairs (test.*, the root's trusted
# one, and other.*, which no root trusts), a TLS certificate for
# 127.0.0.1 (cert.pem, key.pem: curl trusts it by CURL_CA_BUNDLE), and the
# registry's files in DIR/reg (server.mjs's): package images, worlds of
# the repository fluffy/test, good and each kind of bad one, an index, and
# the library's fault blobs.  Beside them the sums the checks need
# (KIND.sum, many.sums, index.sum), and the good world's bytes (w.fstab)
# and the cross world's (cross.fstab).
# Signed and hashed here, so nothing is kept in the checkout but this.
set -euo pipefail
d="$1"
mkdir -p "$d/reg/blobs" "$d/reg/manifests/fluffy/test" "$d/reg/manifests/lib" "$d/reg/manifests/renew"
cd "$d"
signify-openbsd -G -n -p test.pub -s test.sec
signify-openbsd -G -n -p other.pub -s other.sec
openssl req -x509 -newkey rsa:2048 -nodes -keyout key.pem -out cert.pem -days 2 -subj /CN=127.0.0.1 \
    -addext subjectAltName=IP:127.0.0.1 2> /dev/null
cp cert.pem key.pem reg/
t="$(mktemp -d -p .)"

# blob FILE: FILE served as a blob, by its sha256, which is printed.
blob() {
    local s
    s="$(sha256sum < "$1" | cut -d' ' -f1)"
    cp "$1" "reg/blobs/$s"
    echo "$s"
}

# The packages' images (a line of text each: no image is mounted here;
# big's, 3 MiB, the meter's; foo 2.2's, 1 MiB more than foo 2.1's, an
# upgrade's), each named by its sha256 as a world names it, and their
# sizes.
declare -A img=() size=()
for p in system-1.0 foo-2.1 foo-2.2 bar-3.0 bar-pass1-3.0 baz-0.9 big-1.0
do
    if test "$p" == big-1.0
    then
        head -c 3145728 /dev/zero | tr '\0' b > "$t/i"
    elif test "$p" == foo-2.2
    then
        { printf 'image of %s\n' foo-2.1; head -c 1048576 /dev/zero; } > "$t/i"
    else
        printf 'image of %s\n' "$p" > "$t/i"
    fi
    img[$p]="/var/sw/$p.$(blob "$t/i").erofs" size[$p]="$(stat -c %s "$t/i")"
done

# line IMAGE NAME [NEEDS [SIZE]]: a world's line of IMAGE, mounted at
# /sw/NAME, its size SIZE (default: the image's; "-": none).
line() {
    local z="${4:-${size[$1]}}"
    if test "$z" == -
    then
        z=""
    fi
    echo "${img[$1]} /sw/$2 erofs ${3:+X-fluffy.needs=$3,}X-fluffy.recipe-checksum=$(printf '%064d' 7)${z:+,X-fluffy.size=$z} 0 0"
}
# The good world: system needs foo, foo needs bar, baz needed by nothing.
good_lines() {
    line system-1.0 system foo
    line foo-2.1 foo bar
    line bar-3.0 bar
    line baz-0.9 baz
}

# A cross world's, which swbuild reads: foo needs bar's pass, whose line
# comes first at bar's mount point.
cross_lines() {
    line system-1.0 system foo
    line bar-pass1-3.0 bar
    line foo-2.1 foo bar-pass1
    line bar-3.0 bar
    line baz-0.9 baz
}

# world TAG CREATED [KEY [FORMAT [MODE]]]: the world of stdin's lines, made
# at CREATED and signed by KEY (test's), of the world format FORMAT (3) and
# the mode MODE (native), pushed as fluffy/test's TAG: its manifest's two
# layers, the fstab and its signature (w-nolayer and w-nosig lack one).
world() {
    local tag="$1" created="$2" key="${3:-test}" format="${4:-3}" mode="${5:-native}" f s fz sz layers
    {
        printf '# fluffy-world %s\n# commit %040d\n# created %s\n# branch main\n# mode %s\n' "$format" 1 "$created" "$mode"
        cat
    } > "$t/w"
    signify-openbsd -S -s "$key.sec" -m "$t/w" -x "$t/w.sig"
    f="$(blob "$t/w")" fz="$(stat -c %s "$t/w")"
    s="$(blob "$t/w.sig")" sz="$(stat -c %s "$t/w.sig")"
    case "$tag" in
        w-nolayer) layers='{"mediaType":"application/vnd.fluffy.signify","digest":"sha256:'$s'","size":'$sz'}' ;;
        w-nosig) layers='{"mediaType":"application/vnd.fluffy.fstab","digest":"sha256:'$f'","size":'$fz'}' ;;
        # (OCI's descriptor without its size.)
        w-nolayersize) layers='{"mediaType":"application/vnd.fluffy.fstab","digest":"sha256:'$f'"},{"mediaType":"application/vnd.fluffy.signify","digest":"sha256:'$s'","size":'$sz'}' ;;
        *) layers='{"mediaType":"application/vnd.fluffy.fstab","digest":"sha256:'$f'","size":'$fz'},{"mediaType":"application/vnd.fluffy.signify","digest":"sha256:'$s'","size":'$sz'}' ;;
    esac
    printf '{"schemaVersion":2,"mediaType":"application/vnd.oci.image.manifest.v1+json","layers":[%s]}' "$layers" \
        > "reg/manifests/fluffy/test/$tag"
    case "$tag" in
        w-good) cp "$t/w" w.fstab ;;
        w-cross) cp "$t/w" cross.fstab ;;
    esac
}
good_lines | world w-good 2026-12-16T12:00:00Z
good_lines | world w-older 2026-12-01T12:00:00Z
good_lines | world w-nolayer 2026-12-16T12:00:00Z
good_lines | world w-nosig 2026-12-16T12:00:00Z
good_lines | world w-nolayersize 2026-12-16T12:00:00Z
good_lines | world w-badsig 2026-12-16T12:00:00Z other
# A world of the format before (2: SquashFS images), signed.
good_lines | world w-format2 2026-12-16T12:00:00Z test 2
# A cross world, signed, and a native one with a cross build's image.
cross_lines | world w-cross 2026-12-16T12:00:00Z test 3 cross
{ line bar-pass1-3.0 bar; good_lines | grep -v ' /sw/bar '; } | world w-pass1 2026-12-17T12:00:00Z
# (bar dropped: foo still needs it, so its installed line stays.)
good_lines | grep -v ' /sw/bar ' | world w-drop 2026-12-17T12:00:00Z
{ good_lines; line baz-0.9 baz; } | world w-twolines 2026-12-17T12:00:00Z
# baz's line without its size, then with a wrong one; big's world.
good_lines | sed '/ \/sw\/baz /s/,X-fluffy.size=[0-9]*//' | world w-nosize 2026-12-17T12:00:00Z
good_lines | sed '/ \/sw\/baz /s/X-fluffy.size=[0-9]*/X-fluffy.size=5/' | world w-badsize 2026-12-17T12:00:00Z
{ good_lines; line big-1.0 big; } | world w-big 2026-12-17T12:00:00Z
# foo 2.2 for 2.1: an upgrade.
good_lines | sed "s|${img[foo-2.1]} |${img[foo-2.2]} |; s|X-fluffy.size=${size[foo-2.1]}|X-fluffy.size=${size[foo-2.2]}|" |
    world w-newfoo 2026-12-18T12:00:00Z
{ good_lines; echo "${img[baz-0.9]} /opt/baz erofs defaults 0 0"; } | world w-badtarget 2026-12-17T12:00:00Z
{ good_lines; echo "/var/sw/quux.erofs /sw/quux erofs defaults 0 0"; } | world w-nosum 2026-12-17T12:00:00Z
{ good_lines; echo "${img[baz-0.9]} /sw/zed erofs defaults 0 0"; } | world w-otherpkg 2026-12-17T12:00:00Z
# A signed fstab whose first line is no world's header.
good_lines > "$t/w"
signify-openbsd -S -s test.sec -m "$t/w" -x "$t/w.sig"
printf '{"mediaType":"application/vnd.oci.image.manifest.v1+json","layers":[{"mediaType":"application/vnd.fluffy.fstab","digest":"sha256:%s","size":%s},{"mediaType":"application/vnd.fluffy.signify","digest":"sha256:%s","size":%s}]}' \
    "$(blob "$t/w")" "$(stat -c %s "$t/w")" "$(blob "$t/w.sig")" "$(stat -c %s "$t/w.sig")" > reg/manifests/fluffy/test/w-noheader
# (A manifest whose name ends .500 is answered 500.)
: > reg/manifests/fluffy/test/w-err.500

# An index, as CI's joined worlds are: an entry of another platform, one
# of a variant, then this machine's (amd64 or arm64), each naming the good
# world by its digest; one whose first entry nests too deep (no world
# found), one of another platform only, and the index by its own digest.
gd="$(sha256sum < reg/manifests/fluffy/test/w-good | cut -d' ' -f1)"
cp reg/manifests/fluffy/test/w-good "reg/manifests/fluffy/test/sha256_$gd"
entry() {
    printf '{"mediaType":"application/vnd.oci.image.manifest.v1+json","digest":"sha256:%s","size":1,"platform":{"architecture":"%s","os":"linux"%s}}' \
        "$gd" "$1" "${2:+,\"variant\":\"$2\"}"
}
case "$(uname -m)" in
    x86_64) here=amd64 other=arm64 ;;
    aarch64) here=arm64 other=amd64 ;;
esac
printf '{"schemaVersion":2,"mediaType":"application/vnd.oci.image.index.v1+json","manifests":[%s, %s,%s]}' \
    "$(entry "$other")" "$(entry "$here" unkernel)" "$(entry "$here")" > reg/manifests/fluffy/test/w-index
id="$(sha256sum < reg/manifests/fluffy/test/w-index | cut -d' ' -f1)"
cp reg/manifests/fluffy/test/w-index "reg/manifests/fluffy/test/sha256_$id"
echo "$id" > index.sum
printf '{"mediaType":"application/vnd.oci.image.index.v1+json","manifests":[{"a":{"b":{"c":1}}},%s]}' "$(entry "$here")" \
    > reg/manifests/fluffy/test/w-deep
printf '{"mediaType":"application/vnd.oci.image.index.v1+json","manifests":[%s]}' "$(entry s390x)" \
    > reg/manifests/fluffy/test/w-otherarch

# The library's: a blob of each fault (70000 bytes, so a cut one is cut
# halfway), one whose bytes aren't its sum, 305 small ones (more than the
# 300 transfers curl runs at once: "SUM SIZE" lines), and the manifests
# reg_image_digests reads (nosize's layer without its size).
faults='{'
for k in flaky cut norange always500
do
    head -c 70000 /dev/zero | tr '\0' "${k:0:1}" > "$t/b"
    s="$(blob "$t/b")"
    faults+="\"$s\":\"$k\","
    echo "$s" > "$k.sum"
done
echo '"-":"-"}' | sed "s/^/$faults/" > reg/faults.json
printf 'expected\n' | sha256sum | cut -d' ' -f1 > bad.sum
printf 'served\n' > "reg/blobs/$(cat bad.sum)"
: > many.sums
for i in $(seq 305)
do
    printf 'small %d\n' "$i" > "$t/b"
    echo "$(blob "$t/b") $(stat -c %s "$t/b")" >> many.sums
done
printf '{"mediaType":"application/vnd.oci.image.manifest.v1+json","layers":[{"mediaType":"x","digest":"sha256:%064d","size":1234}]}' 5 \
    > reg/manifests/lib/has
printf '{"mediaType":"application/vnd.oci.image.manifest.v1+json","layers":[{"mediaType":"x","digest":"sha256:%064d"}]}' 5 \
    > reg/manifests/lib/nosize
cp reg/manifests/lib/has reg/manifests/renew/has
printf '{"mediaType":"application/vnd.oci.image.manifest.v1+json"}' > reg/manifests/lib/nolayers
: > reg/manifests/lib/broken.500
rm -rf "$t"
