#!/bin/sh
# Nightly and at-boot update of the Rollback N64 connect-code server.
# install.sh installs this file as /usr/local/bin/rollback-n64-update.
#
# Fetches the latest server code, and rebuilds and restarts the server only
# when the code changed. A failed update (such as no network yet) keeps the
# installed server. It only ever replaces files under /opt/rollback-n64/src
# and the program in /usr/local/bin; the leaderboard's data folder is never
# written here.
#
# Before a new build replaces the running program it must show that it can
# read the leaderboard already on disk (--check-scores), and a dated copy of
# the leaderboard is taken. If either fails, the old program keeps running
# and the server's log says why.
Dir=${RN64_DIR:-/opt/rollback-n64}
Data=${RN64_DATA:-/var/lib/rollback-n64}
Program=${RN64_SERVER:-/usr/local/bin/rollback-n64-server}
Backup=${RN64_BACKUP:-/usr/local/bin/rollback-n64-backup}
Unit=rollback-n64-server
User=rollback-n64
# Present while a build is being held back; makes the next run try again
Held=$Dir/update-held

# One line into the server's own log (journalctl -u rollback-n64-server)
server_log() {
    echo "$1"
    if [ -d /run/systemd/journal ] && command -v logger >/dev/null 2>&1; then
        printf 'MESSAGE=%s\nPRIORITY=3\nSYSLOG_IDENTIFIER=rollback-n64-update\nOBJECT_SYSTEMD_UNIT=%s.service\n' "$1" "$Unit" |
            logger --journald 2>/dev/null
    fi
    return 0
}

# Runs the freshly built program against the real data folder, as the server's
# own user and with a time limit (a build too old to know --check-scores must
# not sit there serving). The check opens nothing for writing.
check_scores() {
    if [ "$(id -u)" = 0 ] && id "$User" >/dev/null 2>&1 && command -v runuser >/dev/null 2>&1; then
        runuser -u "$User" -- timeout 120 "$1" --check-scores "$Data"
    else
        timeout 120 "$1" --check-scores "$Data"
    fi
}

cd "$Dir/src" || exit 0
Old=$(git rev-parse HEAD 2>/dev/null)
git fetch -q --depth 1 origin && git reset -q --hard FETCH_HEAD || exit 0
New=$(git rev-parse HEAD)
if [ "$Old" = "$New" ] && [ -x "$Program" ] && [ ! -e "$Held" ]; then
    echo "Server code unchanged ($New)"
    exit 0
fi
sh Source/NetplayServer/build.sh || exit 0
Built=$Dir/src/Source/NetplayServer/netplay-server

if [ -f "$Data/scores.journal" ]; then
    if ! check_scores "$Built"; then
        : > "$Held"
        server_log "Server update held back: the new build ($New) cannot read the leaderboard in $Data. The old program keeps running and nothing was changed."
        exit 0
    fi
    if ! "$Backup" local; then
        : > "$Held"
        server_log "Server update held back: the dated copy of the leaderboard could not be taken before updating to $New. The old program keeps running."
        exit 0
    fi
fi
rm -f "$Held"
install -m 755 "$Built" "$Program"
echo "Server updated to $New"
# At boot the server isn't running yet and starts after this; otherwise restart it
if systemctl is-active --quiet "$Unit"; then
    systemctl --no-block restart "$Unit"
fi
exit 0
