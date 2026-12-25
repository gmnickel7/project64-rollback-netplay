#!/bin/sh
# Backs up the leaderboard of the Rollback N64 connect-code server.
# install.sh installs this file as /usr/local/bin/rollback-n64-backup and runs
# "rollback-n64-backup nightly" from a root timer at the quiet hour.
#
#   rollback-n64-backup nightly   dated copy on this server, then push to GitHub
#   rollback-n64-backup local     dated copy on this server only (the updater
#                                 runs this right before every server update)
#   rollback-n64-backup test      push now and report success or the exact error
#   rollback-n64-backup restore   fetch the newest journal from GitHub into an
#                                 empty data folder (--force replaces a journal
#                                 that already has scores; the old one is kept)
#   rollback-n64-backup key       print the public half of the backup key
#
# What is copied: scores.journal and moderation.txt. Never ticket.key: it is
# the server's secret and a new server makes its own.
#
# The data folder belongs to the server's own user, so everything that reads
# or writes inside it runs as that user, not as root. A server that had been
# broken into could otherwise point a file name at something else on the disk
# and have root read or overwrite it.
set -u

Data=${RN64_DATA:-/var/lib/rollback-n64}
Etc=${RN64_ETC:-/etc/rollback-n64}
State=${RN64_STATE:-/var/lib/rollback-n64-backup}
Server=${RN64_SERVER:-/usr/local/bin/rollback-n64-server}
Unit=rollback-n64-server
Conf=$Etc/backup.conf
Key=$Etc/backup_key
Hosts=$Etc/known_hosts
Work=$State/repo
FailFile=$State/push-failures
ErrFile=$State/last-error
KeepDaily=14
KeepMonthly=12
# After this many failed nightly pushes in a row the server's log says so
FailLimit=3
Repo=

say() { printf '%s\n' "$*"; }
err() { printf '%s\n' "$*" >&2; }

# Who owns the data folder (the server's user). Empty when there is no folder.
data_owner() {
    if [ -d "$Data" ]; then stat -c %U "$Data" 2>/dev/null; fi
}

# Runs a command as the data folder's owner when we are root and it is not
as_owner() {
    AsOwner=$(data_owner)
    if [ "$(id -u)" = 0 ] && [ -n "$AsOwner" ] && [ "$AsOwner" != root ] && [ "$AsOwner" != UNKNOWN ] &&
        command -v runuser >/dev/null 2>&1; then
        runuser -u "$AsOwner" -- "$@"
    else
        "$@"
    fi
}

# One line into the server's own log (journalctl -u rollback-n64-server).
# journalctl shows a line under a unit when root logs it with that unit named.
server_log() {
    if [ -d /run/systemd/journal ] && command -v logger >/dev/null 2>&1; then
        if printf 'MESSAGE=%s\nPRIORITY=3\nSYSLOG_IDENTIFIER=rollback-n64-backup\nOBJECT_SYSTEMD_UNIT=%s.service\n' "$1" "$Unit" |
            logger --journald 2>/dev/null; then
            return 0
        fi
    fi
    err "$1"
}

# Reads KEY=value from the config file; quotes around the value are optional
conf_get() {
    [ -f "$Conf" ] || return 0
    sed -n "s/^[[:space:]]*$1[[:space:]]*=[[:space:]]*//p" "$Conf" | tail -n 1 |
        sed 's/[[:space:]]*$//; s/^"\(.*\)"$/\1/; s/^'"'"'\(.*\)'"'"'$/\1/'
}

# Hides a password if someone put one inside the repository address
scrub() { sed 's#://[^/@ ]*@#://***@#g'; }

# ---------------------------------------------------------------------------
# Dated copies on this server
# ---------------------------------------------------------------------------

# Prints only the complete lines of a file. The server may be in the middle of
# writing the last line; a copy must never end in half a line.
whole_lines() {
    WholeN=$(wc -l < "$1") || return 1
    head -n "$WholeN" "$1"
}

# keep_copy FILE PREFIX SUFFIX: stores FILE as backups/PREFIX-YYYYMMDD.SUFFIX.gz
keep_copy() {
    KcTmp=$Backups/.tmp.$$
    whole_lines "$1" > "$KcTmp" || { rm -f "$KcTmp"; return 1; }
    KcDest=$Backups/$2-$Day.$3.gz
    if [ -f "$KcDest" ]; then
        if gzip -dc "$KcDest" 2>/dev/null | cmp -s - "$KcTmp"; then
            rm -f "$KcTmp"
            return 0
        fi
        # Today's copy exists and differs. The journal only ever grows, so the
        # usual case is that the old copy is the start of the new one and can
        # be replaced. If it is not, something rewrote the file: keep both.
        KcOld=$(gzip -dc "$KcDest" 2>/dev/null | wc -c)
        head -c "$KcOld" "$KcTmp" > "$KcTmp.head"
        if ! gzip -dc "$KcDest" 2>/dev/null | cmp -s - "$KcTmp.head"; then
            KcDest=$Backups/$2-$Day-$(date -u +%H%M%S).$3.gz
        fi
        rm -f "$KcTmp.head"
    fi
    if gzip -n -9 -c "$KcTmp" > "$KcDest.new" && mv -f "$KcDest.new" "$KcDest"; then
        rm -f "$KcTmp"
        return 0
    fi
    rm -f "$KcTmp" "$KcDest.new"
    return 1
}

# prune PREFIX SUFFIX: keeps every copy from the newest 14 days that have one,
# plus the first day's copies of each of the newest 12 months
prune() {
    PrDays=$(for PrF in "$Backups/$1"-*."$2".gz; do
        [ -f "$PrF" ] || continue
        PrN=${PrF##*/}
        PrN=${PrN#"$1"-}
        PrD=${PrN%"${PrN#????????}"}
        case "$PrD" in *[!0-9]*|"") continue ;; esac
        [ ${#PrD} -eq 8 ] && printf '%s\n' "$PrD"
    done | sort -u)
    [ -n "$PrDays" ] || return 0
    PrKeep=$(
        printf '%s\n' "$PrDays" | tail -n "$KeepDaily"
        # the first (oldest) day of each month that has a copy
        printf '%s\n' "$PrDays" | awk '{ m = substr($0, 1, 6); if (!(m in seen)) { seen[m] = 1; print } }' | tail -n "$KeepMonthly"
    )
    for PrF in "$Backups/$1"-*."$2".gz; do
        [ -f "$PrF" ] || continue
        PrN=${PrF##*/}
        PrN=${PrN#"$1"-}
        PrD=${PrN%"${PrN#????????}"}
        case "$PrD" in *[!0-9]*|"") continue ;; esac
        [ ${#PrD} -eq 8 ] || continue
        if ! printf '%s\n' "$PrKeep" | grep -qx "$PrD"; then
            rm -f "$PrF"
        fi
    done
    return 0
}

# Runs as the data folder's owner (see do_local)
local_inner() {
    Backups=$Data/backups
    Day=$(date -u +%Y%m%d)
    if [ ! -f "$Data/scores.journal" ]; then
        say "No scores.journal in $Data yet; nothing to copy."
        return 0
    fi
    umask 027
    mkdir -p "$Backups" || { err "Cannot create $Backups"; return 1; }
    rm -f "$Backups"/.tmp.*
    if ! keep_copy "$Data/scores.journal" scores journal; then
        err "Could not write the dated copy of scores.journal into $Backups (disk full?)"
        return 1
    fi
    if [ -f "$Data/moderation.txt" ]; then
        keep_copy "$Data/moderation.txt" moderation txt || { err "Could not write the dated copy of moderation.txt"; return 1; }
    fi
    prune scores journal
    prune moderation txt
    say "Dated copy kept: $Backups/scores-$Day.journal.gz"
    return 0
}

do_local() {
    [ -d "$Data" ] || { say "No data folder $Data yet; nothing to copy."; return 0; }
    as_owner env RN64_DATA="$Data" RN64_LOCKED=1 sh "$Self" local-inner
}

# ---------------------------------------------------------------------------
# The copy on GitHub
# ---------------------------------------------------------------------------

# Loads the config and points git at the backup key. Explains what is missing.
push_setup() {
    Repo=$(conf_get BACKUP_REPO)
    GitName=$(conf_get BACKUP_NAME)
    GitEmail=$(conf_get BACKUP_EMAIL)
    if [ -z "$Repo" ] || [ -z "$GitName" ] || [ -z "$GitEmail" ]; then
        echo "$Conf must set BACKUP_REPO, BACKUP_NAME and BACKUP_EMAIL. Run the installer again to create it." > "$ErrFile"
        return 1
    fi
    case "$Repo" in
        *@*:*|ssh://*)
            if [ ! -f "$Key" ]; then
                echo "The backup key $Key is missing. Run the installer again to create it." > "$ErrFile"
                return 1
            fi
            if ! command -v ssh >/dev/null 2>&1; then
                echo "The ssh program is missing. Run the installer again." > "$ErrFile"
                return 1
            fi
            GIT_SSH_COMMAND="ssh -i $Key -o IdentitiesOnly=yes -o BatchMode=yes -o ConnectTimeout=20 -o StrictHostKeyChecking=yes -o UserKnownHostsFile=$Hosts"
            export GIT_SSH_COMMAND
            ;;
    esac
    HOME=${HOME:-/root}
    GIT_TERMINAL_PROMPT=0
    export HOME GIT_TERMINAL_PROMPT
    if ! command -v git >/dev/null 2>&1; then
        echo "The git program is missing. Run the installer again." > "$ErrFile"
        return 1
    fi
    umask 077
    if [ ! -d "$Work/.git" ]; then
        mkdir -p "$Work" && git init -q "$Work" 2> "$ErrFile" || return 1
    fi
    git -C "$Work" symbolic-ref HEAD refs/heads/main
    return 0
}

# Brings the local history in line with GitHub's. Afterwards RemoteHas is 1
# when the repository already holds a backup branch.
sync_remote() {
    RemoteHas=0
    SrHeads=$(git ls-remote --heads "$Repo" main 2> "$ErrFile") || return 1
    [ -n "$SrHeads" ] || return 0
    RemoteHas=1
    git -C "$Work" fetch -q "$Repo" main 2> "$ErrFile" || return 1
    # Keep local commits that were never pushed (earlier failed nights);
    # otherwise continue from what GitHub has.
    if git -C "$Work" rev-parse -q --verify HEAD >/dev/null 2>&1 &&
        git -C "$Work" merge-base --is-ancestor FETCH_HEAD HEAD 2>/dev/null; then
        return 0
    fi
    git -C "$Work" update-ref refs/heads/main FETCH_HEAD 2> "$ErrFile" || return 1
    git -C "$Work" reset -q 2> "$ErrFile" || return 1
    return 0
}

# do_push [replace]: 0 = GitHub has the current journal. On failure the reason
# is in $ErrFile.
do_push() {
    : > "$ErrFile"
    push_setup || return 1
    sync_remote || return 1

    PuNew=$State/journal.new
    : > "$PuNew"
    PuHave=0
    if [ -f "$Data/scores.journal" ]; then
        PuHave=1
        as_owner sh -c 'n=$(wc -l < "$1") && head -n "$n" "$1"' sh "$Data/scores.journal" > "$PuNew" 2> "$ErrFile" || return 1
    fi

    # The journal only ever grows, so the copy on GitHub must be the start of
    # the one here. If it is not, this server's journal was reset or replaced,
    # and pushing would bury the good copy under a wrong one.
    if [ "${1:-}" != replace ] && git -C "$Work" cat-file -e HEAD:scores.journal 2>/dev/null; then
        PuSize=$(git -C "$Work" cat-file -s HEAD:scores.journal)
        head -c "$PuSize" "$PuNew" > "$PuNew.head"
        if ! git -C "$Work" show HEAD:scores.journal | cmp -s - "$PuNew.head"; then
            rm -f "$PuNew" "$PuNew.head"
            if [ "$PuHave" = 0 ]; then
                echo "The backup on GitHub holds scores but this server has no scores.journal. Nothing was pushed. To bring the scores back: rollback-n64-backup restore" > "$ErrFile"
            else
                echo "The journal on this server does not continue the one on GitHub (it was reset or replaced). Nothing was pushed. To bring the GitHub copy back: rollback-n64-backup restore --force. To keep this server's journal instead: rollback-n64-backup test --replace" > "$ErrFile"
            fi
            return 1
        fi
        rm -f "$PuNew.head"
    fi

    if [ "$PuHave" = 1 ]; then
        mv -f "$PuNew" "$Work/scores.journal"
        git -C "$Work" add -- scores.journal 2> "$ErrFile" || return 1
    else
        rm -f "$PuNew"
    fi
    if [ -f "$Data/moderation.txt" ]; then
        as_owner cat "$Data/moderation.txt" > "$Work/moderation.txt" 2> "$ErrFile" || return 1
        git -C "$Work" add -- moderation.txt 2> "$ErrFile" || return 1
    fi
    if [ ! -f "$Work/README.txt" ]; then
        cat > "$Work/README.txt" <<'README'
Automatic nightly backup of the Rollback N64 leaderboard.

scores.journal   every agreed result, one per line (nicknames, scores, times)
moderation.txt   removals

Written by the server's backup job. Do not edit by hand. Keep this
repository private. How to restore: Docs/netplay-leaderboard-server.md in the
Rollback N64 repository.
README
    fi
    git -C "$Work" add -- README.txt 2> "$ErrFile" || return 1

    if ! git -C "$Work" rev-parse -q --verify HEAD >/dev/null 2>&1 || ! git -C "$Work" diff --cached --quiet; then
        PuLines=0
        [ -f "$Work/scores.journal" ] && PuLines=$(wc -l < "$Work/scores.journal")
        git -C "$Work" -c user.name="$GitName" -c user.email="$GitEmail" -c commit.gpgsign=false \
            commit -q -m "Leaderboard backup $(date -u '+%Y-%m-%d %H:%M') UTC ($PuLines lines)" 2> "$ErrFile" || return 1
    fi
    git -C "$Work" push -q "$Repo" HEAD:refs/heads/main 2> "$ErrFile" || return 1
    : > "$ErrFile"
    return 0
}

# The reason of the last failure, on one line, without any password
last_error() {
    if [ -s "$ErrFile" ]; then
        tr '\n' ' ' < "$ErrFile" | scrub | sed 's/[[:space:]]*$//'
    else
        printf 'unknown error'
    fi
}

do_nightly() {
    NiRc=0
    do_local || NiRc=1
    if do_push; then
        rm -f "$FailFile"
        say "Pushed the leaderboard backup to $(printf '%s' "$Repo" | scrub)"
    else
        NiRc=1
        NiFails=$(cat "$FailFile" 2>/dev/null || echo 0)
        case "$NiFails" in *[!0-9]*|"") NiFails=0 ;; esac
        NiFails=$((NiFails + 1))
        echo "$NiFails" > "$FailFile"
        err "Backup push failed ($NiFails in a row): $(last_error)"
        if [ "$NiFails" -ge "$FailLimit" ]; then
            server_log "Leaderboard backup: the push to GitHub has failed $NiFails nights in a row. The scores are NOT being copied off this server. Reason: $(last_error) To check: sudo rollback-n64-backup test"
        fi
    fi
    return "$NiRc"
}

do_test() {
    if [ "${1:-}" = --replace ]; then TeMode=replace; else TeMode=; fi
    do_local || err "(the dated copy on this server failed; trying the push anyway)"
    if do_push "$TeMode"; then
        rm -f "$FailFile"
        say "Backup test: SUCCESS. The backup is on GitHub: $(printf '%s' "$Repo" | scrub)"
        [ -f "$Data/scores.journal" ] || say "(There is no scores.journal yet, so only a README was pushed. That still proves the key works.)"
        return 0
    fi
    say "Backup test: FAILED."
    say "Error: $(last_error)"
    case "$(last_error)" in
        *"connect to host"*|*"Could not resolve"*|*"timed out"*)
            say "This server could not reach GitHub. Check its network and try again." ;;
        *"Permission denied"*|*"Repository not found"*)
            say "Usual cause: the deploy key is not added to the repository, or 'Allow write access' was not ticked."
            say "The repository address is in $Conf. To see the key again: rollback-n64-backup key" ;;
        *"deploy key is read-only"*|*"marked as read only"*|*"denied to deploy key"*)
            say "Usual cause: the deploy key was added without 'Allow write access'. Delete it on GitHub and add it again with the box ticked." ;;
        *"Host key verification failed"*)
            say "GitHub's identity did not match $Hosts. Compare it with the keys GitHub publishes before changing that file." ;;
    esac
    return 1
}

do_restore() {
    ReForce=0
    [ "${1:-}" = --force ] && ReForce=1
    if [ ! -d "$Data" ]; then
        err "No data folder $Data. Run the installer first."
        return 1
    fi
    ReLines=0
    if [ -f "$Data/scores.journal" ]; then
        ReLines=$(as_owner sh -c 'wc -l < "$1"' sh "$Data/scores.journal" 2>/dev/null || echo 0)
        # One line is only the format header: a journal with no results in it
        if [ "$ReLines" -gt 1 ] && [ "$ReForce" = 0 ]; then
            say "scores.journal already holds results; left alone. (rollback-n64-backup restore --force replaces it and keeps the old file.)"
            return 0
        fi
    fi
    : > "$ErrFile"
    if ! push_setup || ! sync_remote; then
        err "Could not reach the backup repository: $(last_error)"
        return 1
    fi
    if [ "$RemoteHas" = 0 ] || ! git -C "$Work" cat-file -e FETCH_HEAD:scores.journal 2>/dev/null; then
        say "The backup repository holds no scores yet; nothing to restore."
        return 0
    fi
    ReTmp=$State/restore.$$
    rm -rf "$ReTmp"
    mkdir -p "$ReTmp" || return 1
    git -C "$Work" show FETCH_HEAD:scores.journal > "$ReTmp/scores.journal" || { rm -rf "$ReTmp"; return 1; }
    if git -C "$Work" cat-file -e FETCH_HEAD:moderation.txt 2>/dev/null; then
        git -C "$Work" show FETCH_HEAD:moderation.txt > "$ReTmp/moderation.txt"
    fi
    if [ "$(wc -l < "$ReTmp/scores.journal")" -le "$ReLines" ] && [ "$ReForce" = 0 ]; then
        say "The backup holds no more than this server already has; nothing to restore."
        rm -rf "$ReTmp"
        return 0
    fi
    # The server program must be able to read the file before it goes in
    if [ -x "$Server" ]; then
        if ! timeout 120 "$Server" --check-scores "$ReTmp" >/dev/null 2> "$ErrFile"; then
            err "The server program cannot read the journal from the backup; nothing was changed. $(last_error)"
            rm -rf "$ReTmp"
            return 1
        fi
    fi
    ReActive=0
    if command -v systemctl >/dev/null 2>&1 && systemctl is-active --quiet "$Unit" 2>/dev/null; then
        ReActive=1
        systemctl stop "$Unit"
    fi
    ReRc=0
    ReStamp=$(date -u +%Y%m%d-%H%M%S)
    if [ -f "$Data/scores.journal" ]; then
        as_owner mv "$Data/scores.journal" "$Data/scores.journal.replaced-$ReStamp" || ReRc=1
    fi
    if [ "$ReRc" = 0 ]; then
        as_owner sh -c 'umask 027; cat > "$1.restoring" && mv "$1.restoring" "$1"' sh "$Data/scores.journal" < "$ReTmp/scores.journal" || ReRc=1
    fi
    if [ "$ReRc" = 0 ] && [ -f "$ReTmp/moderation.txt" ]; then
        if [ -f "$Data/moderation.txt" ]; then
            as_owner mv "$Data/moderation.txt" "$Data/moderation.txt.replaced-$ReStamp" || ReRc=1
        fi
        as_owner sh -c 'umask 027; cat > "$1"' sh "$Data/moderation.txt" < "$ReTmp/moderation.txt" || ReRc=1
    fi
    rm -rf "$ReTmp"
    [ "$ReActive" = 1 ] && systemctl start "$Unit"
    if [ "$ReRc" != 0 ]; then
        err "Restore failed while writing into $Data."
        return 1
    fi
    say "Restored scores.journal from the backup ($(as_owner sh -c 'wc -l < "$1"' sh "$Data/scores.journal") lines)."
    return 0
}

do_key() {
    if [ ! -f "$Key.pub" ]; then
        err "No backup key yet. Run the installer; it makes one."
        return 1
    fi
    say "Public half of the backup key (safe to share; the private half never leaves this server):"
    say
    cat "$Key.pub"
    say
    say "Add it at: the backup repository on GitHub > Settings > Deploy keys > Add deploy key,"
    say "tick \"Allow write access\", save. Then run: sudo rollback-n64-backup test"
    say "Repository address in use: $(conf_get BACKUP_REPO | scrub)   (change it in $Conf)"
}

usage() {
    sed -n '2,14p' "$Self" | sed 's/^# \{0,1\}//'
}

# The script's own path, for running parts of it as the server's user
case "$0" in
    /*) Self=$0 ;;
    */*) Self=$(pwd)/$0 ;;
    *) Self=$(command -v "$0" 2>/dev/null || echo "$0") ;;
esac

Cmd=${1:-}
[ $# -gt 0 ] && shift

case "$Cmd" in
    local-inner) local_inner; exit $? ;;
    key) do_key; exit $? ;;
    nightly|local|test|restore) ;;
    *) usage; exit 2 ;;
esac

if ! mkdir -p "$State" 2>/dev/null || [ ! -w "$State" ]; then
    err "Cannot write to $State. Run this as root (sudo)."
    exit 1
fi
chmod 700 "$State" 2>/dev/null

# One backup at a time (the nightly timer and the updater can meet)
if [ -z "${RN64_LOCKED:-}" ] && command -v flock >/dev/null 2>&1; then
    RN64_LOCKED=1
    export RN64_LOCKED
    exec flock -w 600 "$State/lock" sh "$Self" "$Cmd" "$@"
fi

case "$Cmd" in
    nightly) do_nightly ;;
    local) do_local ;;
    test) do_test "$@" ;;
    restore) do_restore "$@" ;;
esac
exit $?
