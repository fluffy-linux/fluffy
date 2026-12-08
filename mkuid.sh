#!/usr/bin/env bash
set -euo pipefail

MIN_ID=1073741824 # 2^30 (0x40000000)
MAX_ID=2147483647 # 2^31 - 1 (0x7fffffff)
# systemd's foreign UID range (foreign-uid-base, docs/UIDS-GIDS.md) lies inside
# [MIN_ID, MAX_ID]; nss-systemd and uid_is_foreign() own it, so never allocate there.
FOREIGN_MIN=2147352576 # 0x7ffe0000
FOREIGN_MAX=2147418111 # 0x7ffeffff
SW_DIR="$(dirname "$(realpath "$0")")/sw" # the recipes, beside this script

usage() {
    echo "Usage: $0 [--check|-c]" >&2
    exit 2
}

check_only=0
if (( $# > 0 ))
then
    case "$1" in
        --check|-c)
            check_only=1
            shift
            ;;
        *)
            usage
            ;;
    esac
fi
if ! (( $# == 0 ))
then
    usage
fi

# The reserved names, each pinned to its id (a reserved user's group is
# its uid too), by KIND:NAME.
declare -A reserved=([group:root]=0 [group:tty]=5 [group:nogroup]=65534 [passwd:root]=0 [passwd:nobody]=65534)
# By KIND:NAME and KIND:ID, where each was first seen; by KIND:ID, its name.
declare -A seen_name=() seen_id=() seen_id_name=()
declare -A used_ids=()
declare -a pending_primary_gids=()
declare -a pending_group_members=()

errors=0
err() {
    echo "mkuid: error: $*" >&2
    errors=$(( errors + 1 ))
}

# check_file KIND FILE: FILE, a package's group(5) (KIND group) or
# passwd(5) (KIND passwd) lines, each checked: its fields, its name, its
# id (a reserved name's the one it is pinned to; any other's in [MIN_ID,
# MAX_ID] and outside the foreign range), no name or id twice of a KIND;
# a group's password field x or *, a user's gid numeric, its password
# field x for root and * for every other (an unshadowed locked account),
# its home and shell absolute.  Groups' members and users' primary groups
# are checked once every file is read (pending_*).
check_file() {
    local kind="$1" f="$2" what idname fields lineno=0 loc line colons need name pass id rest gid gecos home shell want
    if test "$kind" == group
    then
        what=group idname=GID fields=name:passwd:gid:members
    else
        what=user idname=UID fields=name:passwd:uid:gid:gecos:dir:shell
    fi
    if ! test -f "$SW_DIR/$(basename "$f" ".$kind")"
    then
        err "$f: no matching package recipe '$SW_DIR/$(basename "$f" ".$kind")'"
    fi
    while IFS= read -r line || test -n "$line"
    do
        lineno=$(( lineno + 1 ))
        loc="$f:$lineno"
        if test -z "$line" || [[ "$line" == \#* || "$line" == +* || "$line" == -* ]]
        then
            err "$loc: blank, comment, or NIS (+/-) lines are not valid in $kind(5)"
            continue
        fi
        colons="${line//[^:]/}" need="${fields//[^:]/}"
        if test "${#colons}" != "${#need}"
        then
            err "$loc: expected $(( ${#need} + 1 )) colon-separated fields ($fields)"
            continue
        fi
        IFS=: read -r name pass id rest <<< "$line"
        if [[ ! "$name" =~ ^[a-z_][a-z0-9_-]*$ ]]
        then
            err "$loc: invalid $what name '$name'"
        fi
        if [[ ! "$id" =~ ^(0|[1-9][0-9]*)$ ]]
        then
            err "$loc: $what '$name' has non-numeric $idname '$id'"
            continue
        fi
        if test "$kind" == passwd
        then
            IFS=: read -r gid gecos home shell <<< "$rest"
            if [[ ! "$gid" =~ ^(0|[1-9][0-9]*)$ ]]
            then
                err "$loc: user '$name' has non-numeric GID '$gid'"
                continue
            fi
        fi
        if test -n "${reserved[$kind:$name]:-}"
        then
            if test "$id" != "${reserved[$kind:$name]}"
            then
                err "$loc: $what '$name' must have $idname ${reserved[$kind:$name]} (got $id)"
            fi
            if test "$kind" == passwd && test "$gid" != "${reserved[$kind:$name]}"
            then
                err "$loc: user '$name' must have GID ${reserved[$kind:$name]} (got $gid)"
            fi
        elif (( id < MIN_ID || id > MAX_ID ))
        then
            err "$loc: $what '$name' $idname $id outside [$MIN_ID, $MAX_ID]"
        elif (( id >= FOREIGN_MIN && id <= FOREIGN_MAX ))
        then
            err "$loc: $what '$name' $idname $id inside systemd's foreign UID range [$FOREIGN_MIN, $FOREIGN_MAX]"
        fi
        if test "$kind" == group
        then
            if test "$pass" != "x" && test "$pass" != "*"
            then
                err "$loc: group '$name' password field must be 'x' or '*' (got '$pass')"
            fi
            if test -n "$rest"
            then
                pending_group_members+=("$loc|$name|$rest")
            fi
        else
            want="*"
            if test "$name" == "root"
            then
                want="x"
            fi
            if test "$pass" != "$want"
            then
                err "$loc: user '$name' password field must be '$want' (got '$pass')"
            fi
            if [[ "$home" != /* ]]
            then
                err "$loc: user '$name' home directory '$home' must be an absolute path"
            fi
            if [[ "$shell" != /* ]]
            then
                err "$loc: user '$name' shell '$shell' must be an absolute path"
            fi
            pending_primary_gids+=("$loc|$name|$gid")
        fi
        if test -n "${seen_name[$kind:$name]:-}"
        then
            err "$loc: duplicate $what name '$name' (already in ${seen_name[$kind:$name]})"
        else
            seen_name["$kind:$name"]="$loc"
        fi
        if test -n "${seen_id[$kind:$id]:-}"
        then
            err "$loc: duplicate $idname $id for '$name' (already used by '${seen_id_name[$kind:$id]}' in ${seen_id[$kind:$id]})"
        else
            seen_id["$kind:$id"]="$loc" seen_id_name["$kind:$id"]="$name"
        fi
        used_ids[$id]=1
    done < "$f"
}

shopt -s nullglob
for f in "$SW_DIR"/*.group
do
    check_file group "$f"
done
for f in "$SW_DIR"/*.passwd
do
    check_file passwd "$f"
done
shopt -u nullglob

for entry in "${pending_primary_gids[@]}"
do
    IFS='|' read -r loc uname gid <<< "$entry"
    if test -z "${seen_id[group:$gid]:-}"
    then
        err "$loc: user '$uname' references primary GID $gid not defined in any $SW_DIR/*.group"
    fi
done

for entry in "${pending_group_members[@]}"
do
    IFS='|' read -r loc gname gmembers <<< "$entry"
    IFS=',' read -ra members <<< "$gmembers"
    for m in "${members[@]}"
    do
        if test -z "$m" || test -z "${seen_name[passwd:$m]:-}"
        then
            err "$loc: group '$gname' lists unknown member '$m' not defined in any $SW_DIR/*.passwd"
        fi
    done
done

if (( errors > 0 ))
then
    exit 1
fi

if (( check_only == 1 ))
then
    exit 0
fi

while true
do
    rand32=$(od -An -tu4 -N4 /dev/urandom | tr -d '[:space:]')
    candidate=$(( MIN_ID + (rand32 & 1073741823) ))
    if test -z "${used_ids[$candidate]:-}" && (( candidate < FOREIGN_MIN || candidate > FOREIGN_MAX ))
    then
        echo "$candidate"
        exit 0
    fi
done
