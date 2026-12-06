# common.sh: the bash both swbuild and swctl source: logging, calls
# through ctypes.sh, sha256s, and fstabs through libmount.  Each tool's
# package carries its own copy, beside the tool (see NOTES, "swctl and
# swbuild as packages"); in the checkout, swbuild sources this one.  For
# scripts under set -euo pipefail.  It sets extglob, which its own
# patterns need, and loads ctypes.sh from PATH, so it is sourced before
# sourcepath is turned off.

# shellcheck shell=bash
# Its variables are its callers' to read (SC2034).
# shellcheck disable=SC2034

shopt -s extglob
# shellcheck disable=SC1091,SC2218
builtin source ctypes.sh

MNT_ITER_FORWARD=0

# Linux's: unshare's CLONE_NEWNS, mount's flags, umount2's MNT_DETACH.
CLONE_NEWNS=0x00020000
MS_RDONLY=0x00000001
MS_NOSUID=0x00000002
MS_NODEV=0x00000004
MS_NOEXEC=0x00000008
MS_REMOUNT=0x00000020
MS_BIND=0x00001000
MS_REC=0x00004000
MS_PRIVATE=0x00040000
MNT_DETACH=2

# On Buildkite (BUILDKITE=true), fatal opens the section the failure is in.
bk_log=0
test "${BUILDKITE:-}" != true || bk_log=1

log() {
    echo "$@" >&2
}

fatal() {
    (( ! bk_log )) || log "^^^ +++"
    log "$@"
    exit 1
}

# is_plain_name NAME: whether NAME is one path component not starting with
# . or -.  plain_name KIND NAME: fatal unless it is.
is_plain_name() {
    [[ "$1" =~ ^[a-zA-Z0-9][a-zA-Z0-9._+-]*$ ]]
}
plain_name() {
    is_plain_name "$2" || fatal "invalid $1 name: $2"
}

call() {
    local ret
    dlcall -n ret -r int "$@"
    if (( ${ret#*:} == -1 ))
    then
        fatal "call failed: $*"
    fi
}

call_ptr() {
    local var="$1"
    shift
    dlcall -n "$var" -r pointer "$@"
    if test "${!var}" == "$NULL"
    then
        fatal "call failed: $*"
    fi
}

# load_libmount: /sw's libmount, else the host's.
load_libmount() {
    if test -f /sw/util-linux/lib/libmount.so.1
    then
        dlopen /sw/util-linux/lib/libmount.so.1
    else
        dlopen libmount.so.1
    fi
}

# mount_image SRC TGT OPTIONS: the squashfs SRC mounted read-only on TGT by
# libmount, with no mount command (a phase's /sw may have none; a minimal
# system has none); 1, logged, on failure.
mount_image() {
    local cxt rc errno
    call_ptr cxt mnt_new_context
    call mnt_context_set_source "$cxt" "string:$1"
    call mnt_context_set_target "$cxt" "string:$2"
    call mnt_context_set_fstype "$cxt" "string:squashfs"
    call mnt_context_set_options "$cxt" "string:$3"
    dlcall -r int -n rc mnt_context_mount "$cxt"
    if test "$rc" != "int:0"
    then
        dlcall -r int -n errno mnt_context_get_syscall_errno "$cxt"
        log "mount $1 on $2: libmount rc=${rc#*:} errno=${errno#*:}"
    fi
    dlcall mnt_free_context "$cxt"
    test "$rc" == "int:0"
}

# A file swbuild fetched or made carries its sha256 in the xattr
# user.fluffy.sha256 once hashed, so checking it again needs no hashing (a
# gcc image is 700 MB).  Such files are only ever replaced by a rename,
# never rewritten, so the xattr can't go stale; a new file is always
# hashed, or, as deploy's copy, given the checksum of the file it was
# copied from, which was just checked.  Through libc, with no process.
sha256_xattr=user.fluffy.sha256

# sha256_keep FILE SHA256: SHA256, just worked out from FILE, into its xattr.
sha256_keep() {
    local ret
    dlcall -r int -n ret setxattr "string:$1" "string:$sha256_xattr" "string:$2" ulong:${#2} int:0
}

# sha256_hash FILE VAR: FILE hashed into VAR, and into its xattr.
sha256_hash() {
    local -n __sh_out="$2"
    local __sh_sum
    __sh_sum="$(sha256sum "$1")"
    __sh_out="${__sh_sum%% *}"
    sha256_keep "$1" "$__sh_out"
}

# sha256_of FILE VAR: FILE's sha256 into VAR, from the xattr if it has one.
sha256_of() {
    local -n __so_out="$2"
    local __so_buf __so_len __so_val
    dlcall -r pointer -n __so_buf calloc ulong:1 ulong:65
    dlcall -r long -n __so_len getxattr "string:$1" "string:$sha256_xattr" "$__so_buf" ulong:64
    __so_val=""
    if (( ${__so_len#*:} == 64 ))
    then
        dlcall -r string -n __so_val strstr "$__so_buf" string:
        __so_val="${__so_val#string:}"
    fi
    dlcall free "$__so_buf"
    if [[ "$__so_val" =~ ^[0-9a-f]{64}$ ]]
    then
        __so_out="$__so_val"
    else
        sha256_hash "$1" __so_out
    fi
}

# check_sha256 FILE SHA256: whether FILE exists and has that checksum.
check_sha256() {
    local actual
    test -f "$1" || return 1
    sha256_of "$1" actual
    test "$actual" == "$2"
}

mnt_table="$NULL"

# table_load VAR FILE: into VAR, a new libmount table of FILE's lines
# (comments kept); an empty one if there is no FILE.
table_load() {
    local -n __tl="$1"
    call_ptr __tl mnt_new_table
    call mnt_table_set_parser_errcb "$__tl" "$NULL"
    call mnt_table_enable_comments "$__tl" "int:1"
    test ! -f "$2" || call mnt_table_parse_fstab "$__tl" "string:$2"
}

# table_each TABLE FUNCTION: FUNCTION FS for each line FS of TABLE, in order.
table_each() {
    local itr p_fs ret
    local -a val=(pointer:0)
    call_ptr itr mnt_new_iter "int:$MNT_ITER_FORWARD"
    call_ptr p_fs malloc "ulong:8"
    pack "$p_fs" val
    while dlcall -r int -n ret mnt_table_next_fs "$1" "$itr" "$p_fs" && test "$ret" == "int:0"
    do
        unpack "$p_fs" val
        "$2" "${val[0]}"
    done
    dlcall free "$p_fs"
    dlcall mnt_free_iter "$itr"
}

# reload_fstab: mnt_table, the lines the fstab layer below works on,
# FSTAB's again (table_load).
reload_fstab() {
    if test -n "${mnt_table:-}" && test "$mnt_table" != "$NULL"
    then
        dlcall mnt_free_table "$mnt_table"
    fi
    table_load mnt_table "$FSTAB"
}

fs_str() {
    local __fs="$1" __field="$2"
    local -n __fs_out="$3"
    local __s
    dlcall -r string -n __s "mnt_fs_get_$__field" "$__fs"
    __fs_out="${__s#string:}"
}

# get_fs_opt FS KEY VAR: into VAR, the line FS's option KEY, unquoted, by
# libmount (mnt_fs_get_option, as ci/fluffyci/fstab.py reads it); 1 without
# it.  libmount gives the value as its start in the options and its length.
get_fs_opt() {
    local -n __opt_out="$3"
    local __p __p_len __rc
    local -a __v=(pointer ulong) __s=(string)
    __opt_out=""
    call_ptr __p malloc "ulong:16"
    printf -v __p_len 'pointer:0x%x' $(( ${__p#pointer:} + 8 ))
    dlcall -r int -n __rc mnt_fs_get_option "$1" "string:$2" "$__p" "$__p_len"
    if test "$__rc" == int:0
    then
        unpack "$__p" __v
        # (A value of no length may have no pointer: it isn't read.)
        if test "${__v[1]}" != ulong:0
        then
            unpack "$__p" __s
            __opt_out="${__s[0]#string:}"
            __opt_out="${__opt_out:0:${__v[1]#ulong:}}"
        fi
        [[ "$__opt_out" != \"*\" ]] || __opt_out="${__opt_out:1:-1}"
    fi
    dlcall free "$__p"
    case "$__rc" in
        int:0) return 0 ;;
        int:1) return 1 ;;
        *) fatal "libmount could not read the option $2 of a line (${__rc#int:})" ;;
    esac
}

# src_matches_pkg SRC PKG: whether the image SRC is PKG's,
# /sw/PKG-VERSION.squashfs (/sw/PKG-2x-1.0.squashfs is PKG-2x's).
src_matches_pkg() {
    [[ "$1" == "/sw/$2-"[0-9]*.squashfs ]] || return 1
    local ver="${1#"/sw/$2-"}"
    [[ "${ver%.squashfs}" != *-* ]]
}

# fs_by_name VAR PKG: into VAR, the first line whose image is PKG's, of any
# VERSION; NULL without one.
fs_by_name() {
    local -n __fbn="$1"
    local itr p_fs ret src
    local -a val=(pointer:0)
    __fbn="$NULL"
    call_ptr itr mnt_new_iter "int:$MNT_ITER_FORWARD"
    call_ptr p_fs malloc "ulong:8"
    pack "$p_fs" val
    while dlcall -r int -n ret mnt_table_next_fs "$mnt_table" "$itr" "$p_fs" && test "$ret" == "int:0"
    do
        unpack "$p_fs" val
        fs_str "${val[0]}" source src
        if src_matches_pkg "$src" "$2"
        then
            __fbn="${val[0]}"
            break
        fi
    done
    dlcall free "$p_fs"
    dlcall mnt_free_iter "$itr"
}

# dfs [-s] VAR STEP NODE...: into VAR, NODEs and all they lead to, depth
# first, each after what it leads to; STEP NODE sets step_deps.  A cycle is
# fatal; with -s, its edge back is skipped.
dfs() {
    local skip=""
    test "$1" != -s || { skip=1; shift; }
    local -n __dfs_out="$1"
    local step_fn="$2"
    shift 2
    local -A state=()
    local -a call_stack=()
    __dfs_out=()

    dfs_visit() {
        local node="$1" dep
        case "${state[$node]:-0}" in
            2) return 0 ;;
            1) test -n "$skip" || fatal "circular dependency detected: ${call_stack[*]} -> $node"; return 0 ;;
        esac
        local -a step_deps=()
        "$step_fn" "$node"
        state["$node"]=1
        call_stack+=("$node")
        for dep in "${step_deps[@]}"
        do
            dfs_visit "$dep"
        done
        call_stack=("${call_stack[@]:0:${#call_stack[@]}-1}")
        state["$node"]=2
        __dfs_out+=("$node")
    }

    local node
    for node in "$@"
    do
        dfs_visit "$node"
    done
}

# needs_closure VAR [-f] ROOT...: into VAR, ROOTs and all they NEED,
# transitively, by mnt_table's lines (fs_by_name, X-fluffy.needs), each
# after what it NEEDS, and each one's line into needs_line[NAME].  The one
# walk of NEEDS: what a build mounts (swbuild's mount_pkgs), what goes on
# a disk (swbuild deploy) and what a system installs (swctl install_set).
# Without -f, NEEDS as their lines name them, a cycle fatal: a cross
# build's mounts, whose -passN images stand in for finals not built yet.
# With -f, as a system mounts them: a -passN NEED read as its final
# (libgcc NEEDS glibc-pass1, which is glibc there), and the cycles that
# makes passed over (glibc NEEDS libgcc).  Fatal on a name without a
# line, naming what NEEDS it.
declare -A needs_line=()
needs_closure() {
    local -n __nc="$1"
    shift
    local __final=""
    test "${1:-}" != -f || { __final=1; shift; }
    local -A __by=()
    needs_line=()
    needs_step() {
        local fs v d
        fs_by_name fs "$1"
        test "$fs" != "$NULL" ||
            fatal "${FSTAB:-the fstab} has no line of $1${__by[$1]:+, which ${__by[$1]} NEEDS}"
        needs_line["$1"]="$fs"
        get_fs_opt "$fs" X-fluffy.needs v || v=""
        IFS=, read -ra step_deps <<< "$v"
        test -z "$__final" || step_deps=("${step_deps[@]%-pass+([0-9])}")
        for d in "${step_deps[@]}"
        do
            test -n "${__by[$d]:-}" || __by["$d"]="$1"
        done
    }
    if test -n "$__final"
    then
        dfs -s __nc needs_step "$@"
    else
        dfs __nc needs_step "$@"
    fi
}

# A package's image is /sw/PKG-VERSION.squashfs (image_path VAR PKG VERSION),
# mounted at /sw/NAME, NAME being PKG less any -passN (mount_name VAR PKG):
# a pass's image stands in for the package it comes before.
image_path() {
    printf -v "$1" '/sw/%s-%s.squashfs' "$2" "$3"
}
mount_name() {
    printf -v "$1" '%s' "${2%-pass+([0-9])}"
}

# fstab_get PKG IMAGE: PKG's line, by its image's path, else by its name
# (an earlier version's), into fs (NULL without one), and its source, image
# and recipe checksums into fs_src, fs_img and fs_chk.
fs="$NULL" fs_src="" fs_img="" fs_chk=""
fstab_get() {
    fs="$NULL" fs_src="" fs_img="" fs_chk=""
    dlcall -r pointer -n fs mnt_table_find_source "$mnt_table" "string:$2" "int:$MNT_ITER_FORWARD"
    test "$fs" != "$NULL" || fs_by_name fs "$1"
    test "$fs" != "$NULL" || return 1
    fs_str "$fs" source fs_src
    get_fs_opt "$fs" X-fluffy.image-checksum fs_img || true
    get_fs_opt "$fs" X-fluffy.recipe-checksum fs_chk || true
}

save_fstab() {
    mkdir -p "${FSTAB%/*}"
    call mnt_table_replace_file "$mnt_table" "string:$FSTAB"
    chmod 0644 "$FSTAB"
}

# fs_set SRC NAME OPTIONS: the line fs (a new one, added to the table,
# if NULL) made the image SRC's at /sw/NAME, with OPTIONS.
fs_set() {
    if test "$fs" == "$NULL"
    then
        call_ptr fs mnt_new_fs
        call mnt_table_add_fs "$mnt_table" "$fs"
        dlcall mnt_unref_fs "$fs"
    fi
    call mnt_fs_set_source "$fs" "string:$1"
    call mnt_fs_set_target "$fs" "string:/sw/$2"
    call mnt_fs_set_fstype "$fs" "string:squashfs"
    call mnt_fs_set_options "$fs" "string:$3"
}

# The OCI registry images and worlds are fetched from, as HOST/REPOSITORY
# (ghcr.io/fluffy-linux/sw), read anonymously or, given a file holding a
# token, as its user: registry_use NAME [TOKEN-FILE].
reg_name="" reg_host="" reg_repo="" reg_v2="" reg_token_file="" reg_bearer=""
registry_use() {
    reg_name="$1" reg_token_file="${2:-}" reg_bearer=""
    reg_host="${1%%/*}" reg_repo="${1#*/}"
    reg_v2="https://$reg_host/v2/$reg_repo"
}

# reg_auth: a bearer token for pulling from the registry, once, as the
# token file's user or anonymously; 1 without one.
reg_auth() {
    test -z "$reg_bearer" || return 0
    local json
    local auth=""
    if test -n "$reg_token_file" && test -r "$reg_token_file"
    then
        auth="user = \"fluffy:$(< "$reg_token_file")\""
    fi
    json="$(printf '%s\n' "$auth" | curl -fsS --retry 3 --retry-all-errors -K - \
        "https://$reg_host/token?scope=repository:$reg_repo:pull&service=$reg_host")" || return 1
    [[ "$json" =~ \"token\":\"([^\"]+)\" ]] || return 1
    reg_bearer="${BASH_REMATCH[1]}"
}

# reg_curl CONFIG ARG...: curl with ARGs, the bearer token and CONFIG
# read from stdin, so the token is never in a command line (/proc).
reg_curl() {
    printf 'header = "Authorization: Bearer %s"\n%s' "$reg_bearer" "$1" | curl -K - "${@:2}"
}

# reg_image_digest TAG VAR: the tag's one layer's checksum into VAR;
# 0 found, 1 not there, 2 on failure.
reg_image_digest() {
    local tag="$1" out code
    local -n __digest_out="$2"
    reg_auth || { log "registry: no registry token"; return 2; }
    out="$(reg_curl "" -sS --retry 3 --retry-all-errors -w '\n%{http_code}' \
        -H "Accept: application/vnd.oci.image.manifest.v1+json" "$reg_v2/manifests/$tag")" || out=$'\n000'
    code="${out##*$'\n'}"
    case "$code" in
        200) ;;
        404) return 1 ;;
        *) log "registry: GET manifest $tag: HTTP $code"; return 2 ;;
    esac
    out="${out#*\"layers\"}"
    [[ "$out" =~ \"digest\":\"sha256:([0-9a-f]{64})\" ]] || { log "registry: $tag has no layer"; return 2; }
    __digest_out="${BASH_REMATCH[1]}"
}

# reg_layer TAG MEDIATYPE VAR: into VAR, the checksum of the tag's layer of
# MEDIATYPE (a world manifest's fstab or signature); 0 found, 1 not there,
# 2 on failure.
reg_layer() {
    local tag="$1" type="$2" out code
    local -n __layer_out="$3"
    reg_auth || { log "registry: no registry token"; return 2; }
    out="$(reg_curl "" -sS --retry 3 --retry-all-errors -w '\n%{http_code}' \
        -H "Accept: application/vnd.oci.image.manifest.v1+json" "$reg_v2/manifests/$tag")" || out=$'\n000'
    code="${out##*$'\n'}"
    case "$code" in
        200) ;;
        404) return 1 ;;
        *) log "registry: GET manifest $tag: HTTP $code"; return 2 ;;
    esac
    [[ "$out" =~ \"mediaType\":\"${type//./\\.}\",\"digest\":\"sha256:([0-9a-f]{64})\" ]] ||
        { log "registry: $tag has no $type layer"; return 2; }
    __layer_out="${BASH_REMATCH[1]}"
}

# reg_get FILE SHA256...: each FILE, unless here, fetched by its SHA256,
# every transfer started at once (up to curl's 300: one big image is the
# wait, and must not queue behind small ones), each checked and given its
# xattr; fatal on any that fails or isn't its image.
reg_get() {
    local -A want=()
    while (( $# > 0 ))
    do
        check_sha256 "$1" "$2" || want["$1.new"]="$2"
        shift 2
    done
    (( ${#want[@]} > 0 )) || return 0
    reg_auth || fatal "registry: no registry token"
    local file get config=""
    for file in "${!want[@]}"
    do
        rm -f "$file"
        printf -v get 'url = "%s/blobs/sha256:%s"\noutput = "%s"\n' "$reg_v2" "${want[$file]}" "$file"
        config+="$get"
    done
    local n="${#want[@]}" start="${EPOCHREALTIME/./}" bytes
    (( n <= 300 )) || n=300
    bytes="$(reg_curl "$config" -sS -L --fail --retry 3 --retry-all-errors --parallel --parallel-max "$n" \
        -w '%{size_download}\n' | awk '{ b += $1 } END { print b + 0 }')" || true
    log "registry: ${#want[@]} images, $(( ${bytes:-0} >> 20 )) MiB, in $(( (${EPOCHREALTIME/./} - start) / 1000 )) ms"
    local sum
    while read -r sum file
    do
        if test "$sum" == "${want[$file]:-}"
        then
            sha256_keep "$file" "$sum"
            mv -f "$file" "${file%.new}"
            unset 'want[$file]'
        fi
    done < <(for file in "${!want[@]}"; do test -f "$file" && printf '%s\0' "$file"; done |
        xargs -0 -r -n 1 -P "$(nproc)" sha256sum)
    local -a bad=("${!want[@]}")
    if (( ${#bad[@]} > 0 ))
    then
        rm -f "${bad[@]}"
        fatal "registry: could not fetch ${bad[*]%.new} from $reg_name"
    fi
}
