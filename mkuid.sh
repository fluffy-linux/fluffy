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

declare -A seen_user_file=()
declare -A seen_uid_file=()
declare -A seen_uid_user=()
declare -A seen_group_file=()
declare -A seen_gid_file=()
declare -A seen_gid_group=()
declare -A used_ids=()
declare -a pending_primary_gids=()
declare -a pending_group_members=()

errors=0
err() {
    echo "mkuid: error: $*" >&2
    errors=$(( errors + 1 ))
}

shopt -s nullglob
passwd_files=("$SW_DIR"/*.passwd)
group_files=("$SW_DIR"/*.group)
shopt -u nullglob

for f in "${group_files[@]}"
do
    base="$(basename "$f" .group)"
    if ! test -f "$SW_DIR/$base"
    then
        err "$f: no matching package recipe '$SW_DIR/$base'"
    fi

    lineno=0
    while IFS= read -r line || test -n "$line"
    do
        lineno=$(( lineno + 1 ))
        loc="$f:$lineno"

        if test -z "$line" || [[ "$line" == \#* || "$line" == +* || "$line" == -* ]]
        then
            err "$loc: blank, comment, or NIS (+/-) lines are not valid in group(5)"
            continue
        fi

        IFS=: read -r gname gpass gid gmembers extra <<< "$line"
        colons="${line//[^:]/}"
        if (( ${#colons} != 3 )) || test -n "${extra:-}"
        then
            err "$loc: expected 4 colon-separated fields (name:passwd:gid:members)"
            continue
        fi

        if [[ ! "$gname" =~ ^[a-z_][a-z0-9_-]*$ ]]
        then
            err "$loc: invalid group name '$gname'"
        fi

        if test "$gpass" != "x" && test "$gpass" != "*"
        then
            err "$loc: group '$gname' password field must be 'x' or '*' (got '$gpass')"
        fi

        if [[ ! "$gid" =~ ^(0|[1-9][0-9]*)$ ]]
        then
            err "$loc: group '$gname' has non-numeric GID '$gid'"
            continue
        fi

        if test "$gname" == "root"
        then
            if ! (( gid == 0 ))
            then
                err "$loc: group 'root' must have GID 0 (got $gid)"
            fi
        elif test "$gname" == "tty"
        then
            if ! (( gid == 5 ))
            then
                err "$loc: group 'tty' must have GID 5 (got $gid)"
            fi
        elif test "$gname" == "nogroup"
        then
            if ! (( gid == 65534 ))
            then
                err "$loc: group 'nogroup' must have GID 65534 (got $gid)"
            fi
        else
            if (( gid < MIN_ID || gid > MAX_ID ))
            then
                err "$loc: group '$gname' GID $gid outside [$MIN_ID, $MAX_ID]"
            elif (( gid >= FOREIGN_MIN && gid <= FOREIGN_MAX ))
            then
                err "$loc: group '$gname' GID $gid inside systemd's foreign UID range [$FOREIGN_MIN, $FOREIGN_MAX]"
            fi
        fi

        if test -n "${seen_group_file[$gname]:-}"
        then
            err "$loc: duplicate group name '$gname' (already in ${seen_group_file[$gname]})"
        else
            seen_group_file[$gname]="$loc"
        fi

        if test -n "${seen_gid_file[$gid]:-}"
        then
            err "$loc: duplicate GID $gid for '$gname' (already used by '${seen_gid_group[$gid]}' in ${seen_gid_file[$gid]})"
        else
            seen_gid_file[$gid]="$loc"
            seen_gid_group[$gid]="$gname"
        fi

        if test -n "$gmembers"
        then
            pending_group_members+=("$loc|$gname|$gmembers")
        fi

        used_ids[$gid]=1
    done < "$f"
done

for f in "${passwd_files[@]}"
do
    base="$(basename "$f" .passwd)"
    if ! test -f "$SW_DIR/$base"
    then
        err "$f: no matching package recipe '$SW_DIR/$base'"
    fi

    lineno=0
    while IFS= read -r line || test -n "$line"
    do
        lineno=$(( lineno + 1 ))
        loc="$f:$lineno"

        if test -z "$line" || [[ "$line" == \#* || "$line" == +* || "$line" == -* ]]
        then
            err "$loc: blank, comment, or NIS (+/-) lines are not valid in passwd(5)"
            continue
        fi

        IFS=: read -r uname upass uid gid gecos home shell extra <<< "$line"
        colons="${line//[^:]/}"
        if (( ${#colons} != 6 )) || test -n "${extra:-}"
        then
            err "$loc: expected 7 colon-separated fields (name:passwd:uid:gid:gecos:dir:shell)"
            continue
        fi

        if [[ ! "$uname" =~ ^[a-z_][a-z0-9_-]*$ ]]
        then
            err "$loc: invalid user name '$uname'"
        fi

        if [[ ! "$uid" =~ ^(0|[1-9][0-9]*)$ ]]
        then
            err "$loc: user '$uname' has non-numeric UID '$uid'"
            continue
        fi

        if [[ ! "$gid" =~ ^(0|[1-9][0-9]*)$ ]]
        then
            err "$loc: user '$uname' has non-numeric GID '$gid'"
            continue
        fi

        if test "$uname" == "root"
        then
            if ! (( uid == 0 ))
            then
                err "$loc: user 'root' must have UID 0 (got $uid)"
            fi
            if ! (( gid == 0 ))
            then
                err "$loc: user 'root' must have GID 0 (got $gid)"
            fi
            if test "$upass" != "x"
            then
                err "$loc: user 'root' password field must be 'x' (got '$upass')"
            fi
        elif test "$uname" == "nobody"
        then
            if ! (( uid == 65534 ))
            then
                err "$loc: user 'nobody' must have UID 65534 (got $uid)"
            fi
            if ! (( gid == 65534 ))
            then
                err "$loc: user 'nobody' must have GID 65534 (got $gid)"
            fi
            if test "$upass" != "*"
            then
                err "$loc: user 'nobody' password field must be '*' (got '$upass')"
            fi
        else
            if (( uid < MIN_ID || uid > MAX_ID ))
            then
                err "$loc: user '$uname' UID $uid outside [$MIN_ID, $MAX_ID]"
            elif (( uid >= FOREIGN_MIN && uid <= FOREIGN_MAX ))
            then
                err "$loc: user '$uname' UID $uid inside systemd's foreign UID range [$FOREIGN_MIN, $FOREIGN_MAX]"
            fi
            if test "$upass" != "*"
            then
                err "$loc: vendor user '$uname' password field must be '*' (unshadowed locked account; got '$upass')"
            fi
        fi

        if [[ "$home" != /* ]]
        then
            err "$loc: user '$uname' home directory '$home' must be an absolute path"
        fi

        if [[ "$shell" != /* ]]
        then
            err "$loc: user '$uname' shell '$shell' must be an absolute path"
        fi

        if test -n "${seen_user_file[$uname]:-}"
        then
            err "$loc: duplicate user name '$uname' (already in ${seen_user_file[$uname]})"
        else
            seen_user_file[$uname]="$loc"
        fi

        if test -n "${seen_uid_file[$uid]:-}"
        then
            err "$loc: duplicate UID $uid for '$uname' (already used by '${seen_uid_user[$uid]}' in ${seen_uid_file[$uid]})"
        else
            seen_uid_file[$uid]="$loc"
            seen_uid_user[$uid]="$uname"
        fi

        used_ids[$uid]=1
        pending_primary_gids+=("$loc|$uname|$gid")
    done < "$f"
done

for entry in "${pending_primary_gids[@]}"
do
    IFS='|' read -r loc uname gid <<< "$entry"
    if test -z "${seen_gid_file[$gid]:-}"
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
        if test -z "$m" || test -z "${seen_user_file[$m]:-}"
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
