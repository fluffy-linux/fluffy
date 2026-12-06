# common.sh: the bash both swbuild and swctl source: logging, calls
# through ctypes.sh, sha256s, and fstabs through libmount.  Each tool's
# package carries its own copy, beside the tool (see NOTES, "swctl and
# swbuild as packages"); in the checkout, swbuild sources this one.  For
# scripts under set -euo pipefail.  It sets extglob, which its own
# patterns need, and loads ctypes.sh from PATH, so it is sourced before
# sourcepath is turned off.

shopt -s extglob
source ctypes.sh
dlopen libmount.so.1

# libmount
MNT_ITER_FORWARD=0 # walk a table first line to last

# Linux
CLONE_NEWNS=0x00020000 # unshare: a mount namespace of our own
MS_RDONLY=0x00000001 # mount: read-only
MS_NOSUID=0x00000002 # mount: setuid/setgid bits ignored
MS_NODEV=0x00000004 # mount: device files can't be opened
MS_NOEXEC=0x00000008 # mount: nothing on it runs
MS_REMOUNT=0x00000020 # mount: change an existing mount's flags
MS_BIND=0x00001000 # mount: a tree seen again at a second place
MS_REC=0x00004000 # mount: with BIND or PRIVATE, every mount below too
MS_PRIVATE=0x00040000 # mount: mounts and unmounts don't propagate
MNT_DETACH=2 # umount2: unmount now, free once no longer in use

log() {
    echo "$@" >&2
}

fatal() {
    if test -v BUILDKITE
    then
        log "^^^ +++" # Buildkite: open the section the failure is in
    fi
    log "$@"
    exit 1
}

# require_plain_name NAME MESSAGE: fatal MESSAGE unless NAME is one path
# component, not starting with . or -.
require_plain_name() {
    [[ "$1" =~ ^[a-zA-Z0-9][a-zA-Z0-9._+-]*$ ]] || fatal "$2"
}

# errno's address, this thread's (call reads it).
dlcall -r pointer -n errno_ptr __errno_location

# call [-n VAR] [-r TYPE] FUNCTION ARG...: dlcall's, its result (of TYPE,
# int by default) into VAR; fatal on a failure, naming it: a NULL pointer
# or libc's -1 (errno), or libmount's -errno.
call() {
    local __ret __var=__ret __type=int __e
    local -a __errno=(int:0)
    while true
    do
        case "$1" in
            -n) __var="$2"; shift 2 ;;
            -r) __type="$2"; shift 2 ;;
            *) break ;;
        esac
    done
    dlcall -n "$__var" -r "$__type" "$@"
    # (errno read at once: bash's own expansions reset it.)
    unpack "$errno_ptr" __errno
    case "${!__var}" in
        "$NULL"|int:-1) __e="${__errno[0]#int:}" ;;
        int:-*) __e="${!__var#int:-}" ;;
        *) return 0 ;;
    esac
    dlcall -r string -n __e strerror "int:$__e"
    fatal "$1 failed: ${__e#string:} (${*:2})"
}

# mount_image SRC TGT OPTIONS: the squashfs SRC mounted on TGT by libmount
# with OPTIONS, fstab's (ro, nodev, X-mount.mkdir to make TGT, ...); with
# no mount command (a phase's /sw may have none; a minimal system has none).
mount_image() {
    local cxt rc errno
    call -n cxt -r pointer mnt_new_context
    call mnt_context_set_source "$cxt" "string:$1"
    call mnt_context_set_target "$cxt" "string:$2"
    call mnt_context_set_fstype "$cxt" "string:squashfs"
    call mnt_context_set_options "$cxt" "string:$3"
    dlcall -r int -n rc mnt_context_mount "$cxt"
    if test "$rc" != "int:0"
    then
        dlcall -r int -n errno mnt_context_get_syscall_errno "$cxt"
        fatal "mount $1 on $2: libmount rc=${rc#int:} errno=${errno#int:}"
    fi
    dlcall mnt_free_context "$cxt"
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

# table_errcb RET TABLE FILE LINE: libmount's parser error callback; a line
# it cannot parse is fatal (as ci/fluffyci/fstab.py's), not skipped.
table_errcb() {
    local -a r=(int:-22)
    log "${3#string:}: line ${4#int:}: libmount cannot parse it"
    pack "$1" r
}
callback -n table_errcb_ptr table_errcb int pointer string int

# table_new VAR FILE: into VAR, a new libmount table, empty, comments
# kept; FILE, the file it is of, its name in messages (table_file[TABLE]).
declare -A table_file=()
table_new() {
    local -n __tn="$1"
    call -n __tn -r pointer mnt_new_table
    call mnt_table_set_parser_errcb "$__tn" "$table_errcb_ptr"
    dlcall mnt_table_enable_comments "$__tn" "int:1"
    table_file["$__tn"]="$2"
}

# table_load VAR FILE: into VAR, a new table of FILE's lines (table_new);
# an empty one if there is no FILE.
table_load() {
    local -n __tl="$1"
    table_new __tl "$2"
    test ! -f "$2" || call mnt_table_parse_fstab "$__tl" "string:$2"
}

# table_save TABLE FILE: TABLE's lines written as FILE, at once (a
# rename), its directory made if missing; mode 0644.
table_save() {
    mkdir -p "${2%/*}"
    call mnt_table_replace_file "$1" "string:$2"
    chmod 0644 "$2"
}

# table_each TABLE FUNCTION: FUNCTION FS for each line FS of TABLE, in
# order, until FUNCTION returns non-zero.
table_each() {
    local itr p_fs ret
    local -a val=(pointer:0)
    call -n itr -r pointer mnt_new_iter "int:$MNT_ITER_FORWARD"
    call -n p_fs -r pointer malloc "ulong:8"
    pack "$p_fs" val
    while dlcall -r int -n ret mnt_table_next_fs "$1" "$itr" "$p_fs" && test "$ret" == "int:0"
    do
        unpack "$p_fs" val
        "$2" "${val[0]}" || break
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
    call -n __p -r pointer malloc "ulong:16"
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

# fs_by_name VAR TABLE PKG: into VAR, TABLE's first line whose image is
# PKG's, of any VERSION; NULL without one.
fs_by_name() {
    local -n __fbn="$1"
    local __fbn_pkg="$3"
    __fbn="$NULL"
    table_each "$2" fs_by_name_match
}
fs_by_name_match() {
    local src
    fs_str "$1" source src
    src_matches_pkg "$src" "$__fbn_pkg" || return 0
    __fbn="$1"
    return 1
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

# table_source VAR TABLE TARGET: into VAR, the source of TABLE's line
# mounted at TARGET; empty without one.
table_source() {
    local -n __ts="$1"
    local __f
    __ts=""
    dlcall -r pointer -n __f mnt_table_find_target "$2" "string:$3" int:0
    test "$__f" == "$NULL" || fs_str "$__f" source __ts
}

# fstab_source VAR FILE TARGET: into VAR, the source of the fstab FILE's
# line mounted at TARGET (table_source); empty without one.
fstab_source() {
    local __t
    table_load __t "$2"
    table_source "$1" "$__t" "$3"
    dlcall mnt_free_table "$__t"
}

# needs_closure VAR TABLE [-f] ROOT...: into VAR, ROOTs and all they NEED,
# transitively, by TABLE's lines (fs_by_name, X-fluffy.needs), each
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
    local __table="$2"
    shift 2
    local __final=""
    test "${1:-}" != -f || { __final=1; shift; }
    local -A __by=()
    needs_line=()
    needs_step() {
        local fs v d
        fs_by_name fs "$__table" "$1"
        test "$fs" != "$NULL" ||
            fatal "${table_file[$__table]} has no line of $1${__by[$1]:+, which ${__by[$1]} NEEDS}"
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
    test "$fs" != "$NULL" || fs_by_name fs "$mnt_table" "$1"
    test "$fs" != "$NULL" || return 1
    fs_str "$fs" source fs_src
    get_fs_opt "$fs" X-fluffy.image-checksum fs_img || true
    get_fs_opt "$fs" X-fluffy.recipe-checksum fs_chk || true
}


# fs_set SRC NAME OPTIONS: the line fs (a new one, added to the table,
# if NULL) made the image SRC's at /sw/NAME, with OPTIONS.
fs_set() {
    if test "$fs" == "$NULL"
    then
        call -n fs -r pointer mnt_new_fs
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

# reg_manifest TAG VAR: into VAR, the tag's manifest; 0 found, 1 not
# there, 2 on failure.
reg_manifest() {
    local out code
    local -n __manifest_out="$2"
    reg_auth || { log "registry: no registry token"; return 2; }
    out="$(reg_curl "" -sS --retry 3 --retry-all-errors -w '\n%{http_code}' \
        -H "Accept: application/vnd.oci.image.manifest.v1+json" "$reg_v2/manifests/$1")" || out=$'\n000'
    code="${out##*$'\n'}"
    case "$code" in
        200) ;;
        404) return 1 ;;
        *) log "registry: GET manifest $1: HTTP $code"; return 2 ;;
    esac
    __manifest_out="${out%$'\n'*}"
}

# reg_image_digest TAG VAR: the tag's one layer's checksum into VAR;
# 0 found, 1 not there, 2 on failure.
reg_image_digest() {
    local m
    local -n __digest_out="$2"
    reg_manifest "$1" m || return
    m="${m#*\"layers\"}"
    [[ "$m" =~ \"digest\":\"sha256:([0-9a-f]{64})\" ]] || { log "registry: $1 has no layer"; return 2; }
    __digest_out="${BASH_REMATCH[1]}"
}

# reg_layer TAG MEDIATYPE VAR: into VAR, the checksum of the tag's layer of
# MEDIATYPE (a world manifest's fstab or signature); 0 found, 1 not there,
# 2 on failure.
reg_layer() {
    local m
    local -n __layer_out="$3"
    reg_manifest "$1" m || return
    [[ "$m" =~ \"mediaType\":\"${2//./\\.}\",\"digest\":\"sha256:([0-9a-f]{64})\" ]] ||
        { log "registry: $1 has no $2 layer"; return 2; }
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
