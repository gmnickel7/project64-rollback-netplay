#!/bin/sh
# Removes results from the Rollback N64 leaderboard.
# install.sh installs this file as /usr/local/bin/rollback-n64-void.
#
#   sudo rollback-n64-void seq=1042 port=1   remove one player's entry from one result
#   sudo rollback-n64-void seq=1042          remove every player's entry from that result
#   sudo rollback-n64-void src=ab12cd34      remove everything sent from one source
#   sudo rollback-n64-void                   show this help and the removals so far
#
# seq, port and src are in the server's log line for each new top-3 entry and
# in scores.journal. The line is added to moderation.txt and the server is
# told to read it again (SIGHUP); the boards change at once. Nothing is
# deleted from scores.journal. To undo a removal, delete its line from
# moderation.txt and run: sudo systemctl kill -s HUP rollback-n64-server
set -u
Data=${RN64_DATA:-/var/lib/rollback-n64}
Unit=rollback-n64-server
File=$Data/moderation.txt

usage() {
    sed -n '2,14p' "$0" | sed 's/^# \{0,1\}//'
}

# The data folder belongs to the server's user; write inside it as that user
as_owner() {
    AsOwner=$(stat -c %U "$Data" 2>/dev/null)
    if [ "$(id -u)" = 0 ] && [ -n "$AsOwner" ] && [ "$AsOwner" != root ] && [ "$AsOwner" != UNKNOWN ] &&
        command -v runuser >/dev/null 2>&1; then
        runuser -u "$AsOwner" -- "$@"
    else
        "$@"
    fi
}

if [ $# -eq 0 ]; then
    usage
    echo
    if [ -s "$File" ]; then
        echo "Removals so far ($File):"
        as_owner cat "$File"
    else
        echo "No removals so far."
    fi
    exit 0
fi

Seq=
Port=
Src=
for Arg in "$@"; do
    case "$Arg" in
        seq=*) Seq=${Arg#seq=} ;;
        port=*) Port=${Arg#port=} ;;
        src=*) Src=${Arg#src=} ;;
        *) echo "Not understood: $Arg" >&2; usage >&2; exit 2 ;;
    esac
done

if [ -n "$Src" ] && [ -z "$Seq$Port" ]; then
    Src=$(printf '%s' "$Src" | tr 'A-F' 'a-f')
    case "$Src" in
        *[!0-9a-f]*) echo "src must be 8 characters, 0-9 and a-f (as shown in the server's log)" >&2; exit 2 ;;
    esac
    if [ ${#Src} -ne 8 ]; then
        echo "src must be 8 characters, 0-9 and a-f (as shown in the server's log)" >&2
        exit 2
    fi
    Line="void src=$Src"
elif [ -n "$Seq" ] && [ -z "$Src" ]; then
    case "$Seq" in
        *[!0-9]*) echo "seq must be a whole number" >&2; exit 2 ;;
    esac
    Line="void seq=$Seq"
    if [ -n "$Port" ]; then
        case "$Port" in
            [1-4]) ;;
            *) echo "port must be 1, 2, 3 or 4 (the controller port)" >&2; exit 2 ;;
        esac
        Line="void seq=$Seq port=$Port"
    fi
else
    echo "Give seq=N (with or without port=P), or src=XXXXXXXX." >&2
    usage >&2
    exit 2
fi

if [ ! -d "$Data" ]; then
    echo "No data folder $Data. The leaderboard is not set up on this server." >&2
    exit 1
fi

if [ -f "$File" ] && as_owner grep -qxF "$Line" "$File"; then
    echo "Already there: $Line"
else
    # A file left without a final line break must not glue two lines together
    if ! as_owner sh -c '
        umask 027
        if [ -s "$1" ] && [ -n "$(tail -c 1 "$1")" ]; then echo >> "$1" || exit 1; fi
        printf "%s\n" "$2" >> "$1"' sh "$File" "$Line"; then
        echo "Could not write to $File. Run this with sudo." >&2
        exit 1
    fi
    echo "Added to $File: $Line"
fi

if command -v systemctl >/dev/null 2>&1 && systemctl is-active --quiet "$Unit" 2>/dev/null; then
    if systemctl kill -s HUP "$Unit"; then
        echo "The server was told to read the file again; the boards are updated."
    else
        echo "Could not signal the server. Run: sudo systemctl kill -s HUP $Unit" >&2
        exit 1
    fi
else
    echo "The server is not running; the removal applies when it starts."
fi
