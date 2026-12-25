#!/bin/sh
# Installs the Rollback N64 connect-code server on a fresh Ubuntu or Debian
# server and keeps it running (systemd). Run as root, one line:
#   curl -fsSL https://raw.githubusercontent.com/gmnickel7/project64-rollback-netplay/netplay-v2-4p/Source/NetplayServer/install.sh | sudo sh
# Running it again updates the server to the latest code. After this, the
# server keeps itself up to date with no one logged in:
#  - Ubuntu security patches install every night (unattended-upgrades), and
#    the machine reboots at the quiet hour when a patch needs it.
#  - The server code is fetched from the same branch every night and on each
#    boot; it is rebuilt and restarted only when the code changed.
#  - The leaderboard is backed up every night, on this server and to a private
#    GitHub repository (Docs/netplay-leaderboard-server.md).
# Quiet hour: 11:00 UTC (3 AM Pacific in winter, 4 AM in summer). Change it
# with NETPLAY_QUIET_UTC=HH (whole hours, UTC).
#
# The leaderboard lives in /var/lib/rollback-n64. This script creates that
# folder and never deletes or empties it, however often it is run.
# NETPLAY_BACKUP_REPO=git@github.com:OWNER/REPO.git picks the private
# repository the backup is pushed to (kept in /etc/rollback-n64/backup.conf).
set -e
Repo=${NETPLAY_REPO:-https://github.com/gmnickel7/project64-rollback-netplay.git}
Branch=${NETPLAY_BRANCH:-netplay-v2-4p}
Port=${NETPLAY_PORT:-51065}
Dir=/opt/rollback-n64
Data=/var/lib/rollback-n64
Etc=/etc/rollback-n64
# Default placeholder for the backup repository: the account this server code
# comes from, with the repository name the docs suggest. Commits to it carry
# that account's GitHub no-reply address.
BackupRepoDefault=git@github.com:gmnickel7/rollback-n64-leaderboard-backup.git
BackupName=gmnickel7
BackupEmail=218008425+gmnickel7@users.noreply.github.com
Quiet=${NETPLAY_QUIET_UTC:-11}
case "$Quiet" in [0-9]|[01][0-9]|2[0-3]) ;; *) echo "NETPLAY_QUIET_UTC must be an hour, 0-23" >&2; exit 1 ;; esac
Hour=${Quiet#0}
Quiet=$(printf '%02d' "$Hour")
# OS patches install 30 minutes before the quiet hour, code updates 30 after
PatchAt=$(printf '%02d:30' $(( (Hour + 23) % 24 )))
# The leaderboard backup runs between the reboot (quiet hour) and the code update
BackupAt="$Quiet:15"

# Build tools, only when missing (a rerun doesn't touch apt). Waits up to
# 15 minutes for Ubuntu's automatic updates, which hold apt's lock after boot.
# ssh is what the nightly leaderboard backup pushes with.
if ! command -v g++ >/dev/null 2>&1 || ! command -v git >/dev/null 2>&1 || ! command -v ssh-keygen >/dev/null 2>&1; then
    apt-get -o DPkg::Lock::Timeout=900 update -qq
    DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=900 install -y -qq g++ git ca-certificates openssh-client >/dev/null
fi

# Automatic OS security patches (Ubuntu/Debian)
if ! dpkg -s unattended-upgrades >/dev/null 2>&1; then
    apt-get -o DPkg::Lock::Timeout=900 update -qq
    DEBIAN_FRONTEND=noninteractive apt-get -o DPkg::Lock::Timeout=900 install -y -qq unattended-upgrades >/dev/null
fi
cat > /etc/apt/apt.conf.d/20auto-upgrades <<'APT'
APT::Periodic::Update-Package-Lists "1";
APT::Periodic::Unattended-Upgrade "1";
APT::Periodic::AutocleanInterval "7";
APT
# Reboot time is the server's local time; convert from the quiet hour in UTC
RebootAt=$(date -d "$Quiet:00 UTC" +%H:%M 2>/dev/null || echo "$Quiet:00")
cat > /etc/apt/apt.conf.d/52rollback-n64-upgrades <<APT
// Written by the Rollback N64 server installer
Unattended-Upgrade::Automatic-Reboot "true";
Unattended-Upgrade::Automatic-Reboot-Time "$RebootAt";
Unattended-Upgrade::Remove-Unused-Kernel-Packages "true";
Unattended-Upgrade::Remove-Unused-Dependencies "true";
APT
# Install patches just before the quiet hour, not at Ubuntu's default time
# (06:00 server time, which is evening play time in the Americas)
mkdir -p /etc/systemd/system/apt-daily-upgrade.timer.d
cat > /etc/systemd/system/apt-daily-upgrade.timer.d/rollback-n64.conf <<UNIT
[Timer]
OnCalendar=
OnCalendar=*-*-* $PatchAt:00 UTC
RandomizedDelaySec=0
UNIT

# Only the files the server needs, not the whole emulator
rm -rf "$Dir/src"
mkdir -p "$Dir"
git clone -q --depth 1 --branch "$Branch" --filter=blob:none --sparse "$Repo" "$Dir/src"
cd "$Dir/src"
git sparse-checkout set Source/NetplayServer Source/Project64-core/N64System/Netplay
sh Source/NetplayServer/build.sh

id rollback-n64 >/dev/null 2>&1 || useradd --system --no-create-home --shell /usr/sbin/nologin rollback-n64

# The leaderboard's folder, owned by the server's user. systemd keeps it that
# way (StateDirectory below). Created here so a restore can fill it before the
# server first starts. Nothing in this script ever removes it.
install -d -o rollback-n64 -g rollback-n64 -m 750 "$Data"

# Helper commands: nightly update, backup, removal
install -m 755 Source/NetplayServer/rollback-n64-update.sh /usr/local/bin/rollback-n64-update
install -m 755 Source/NetplayServer/rollback-n64-backup.sh /usr/local/bin/rollback-n64-backup
install -m 755 Source/NetplayServer/rollback-n64-void.sh /usr/local/bin/rollback-n64-void

# Backup settings and key. Only root can read the folder. The key reaches one
# repository only (a GitHub deploy key); its private half is never printed.
install -d -m 700 "$Etc"
if [ ! -f "$Etc/backup.conf" ]; then
    cat > "$Etc/backup.conf" <<CONF
# Where the nightly leaderboard backup is pushed: a PRIVATE GitHub repository
# that holds nothing else, reached over SSH with the deploy key next to this
# file. After changing it, run: sudo rollback-n64-backup test
BACKUP_REPO=${NETPLAY_BACKUP_REPO:-$BackupRepoDefault}
# Name and e-mail on the backup commits (the repository owner's GitHub
# no-reply address, so no real address is published)
BACKUP_NAME=$BackupName
BACKUP_EMAIL=$BackupEmail
CONF
elif [ -n "${NETPLAY_BACKUP_REPO:-}" ]; then
    grep -v '^[[:space:]]*BACKUP_REPO[[:space:]]*=' "$Etc/backup.conf" > "$Etc/backup.conf.new" || true
    echo "BACKUP_REPO=$NETPLAY_BACKUP_REPO" >> "$Etc/backup.conf.new"
    mv "$Etc/backup.conf.new" "$Etc/backup.conf"
fi
chmod 600 "$Etc/backup.conf"
# GitHub's published SSH identity, so the backup only ever talks to GitHub
if [ ! -f "$Etc/known_hosts" ]; then
    echo "github.com ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl" > "$Etc/known_hosts"
fi
KeyNew=0
if [ ! -f "$Etc/backup_key" ]; then
    rm -f "$Etc/backup_key.pub"
    (umask 077; ssh-keygen -q -t ed25519 -N "" -C rollback-n64-leaderboard-backup -f "$Etc/backup_key")
    KeyNew=1
fi
chmod 600 "$Etc/backup_key"
# A key copied over from an earlier server may come without its public half
if [ ! -s "$Etc/backup_key.pub" ]; then
    ssh-keygen -y -f "$Etc/backup_key" > "$Etc/backup_key.pub"
fi

# A rerun is an update: before the new program replaces the old one it must
# show it can read the leaderboard on disk, and a dated copy is taken. If
# either fails, stop here with the old program untouched.
if [ -f "$Data/scores.journal" ]; then
    if ! runuser -u rollback-n64 -- timeout 120 "$Dir/src/Source/NetplayServer/netplay-server" --check-scores "$Data"; then
        echo "The new server build cannot read the leaderboard in $Data." >&2
        echo "The server program was not replaced; the old one keeps running." >&2
        exit 1
    fi
    if ! /usr/local/bin/rollback-n64-backup local; then
        echo "Could not take the dated copy of the leaderboard before updating." >&2
        echo "The server program was not replaced; the old one keeps running." >&2
        exit 1
    fi
fi
install -m 755 Source/NetplayServer/netplay-server /usr/local/bin/rollback-n64-server
rm -f "$Dir/update-held"

cat > /etc/systemd/system/rollback-n64-server.service <<UNIT
[Unit]
Description=Rollback N64 connect-code server
After=network-online.target

[Service]
ExecStart=/usr/local/bin/rollback-n64-server $Port --data $Data
User=rollback-n64
# The leaderboard's folder ($Data): the one place the server may write
StateDirectory=rollback-n64
StateDirectoryMode=0750
Restart=always
RestartSec=2
NoNewPrivileges=true
ProtectSystem=strict
ProtectHome=true
PrivateTmp=true

[Install]
WantedBy=multi-user.target
UNIT
# On each boot and every night, fetch the latest server code
# (/usr/local/bin/rollback-n64-update, installed above). Rebuild and restart
# only when it changed; a failed update (such as no network yet) keeps the
# installed server, and so does a new build that cannot read the leaderboard
# on disk.
cat > /etc/systemd/system/rollback-n64-update.service <<UNIT
[Unit]
Description=Update the Rollback N64 connect-code server
Wants=network-online.target
After=network-online.target
Before=rollback-n64-server.service

[Service]
Type=oneshot
ExecStart=/usr/local/bin/rollback-n64-update
TimeoutStartSec=600

[Install]
WantedBy=multi-user.target
UNIT
cat > /etc/systemd/system/rollback-n64-update.timer <<UNIT
[Unit]
Description=Nightly update of the Rollback N64 connect-code server

[Timer]
OnCalendar=*-*-* $Quiet:30:00 UTC
Persistent=true

[Install]
WantedBy=timers.target
UNIT
# Every night: a dated copy of the leaderboard on this server, then a push to
# the private backup repository
cat > /etc/systemd/system/rollback-n64-backup.service <<UNIT
[Unit]
Description=Back up the Rollback N64 leaderboard
Wants=network-online.target
After=network-online.target

[Service]
Type=oneshot
ExecStart=/usr/local/bin/rollback-n64-backup nightly
TimeoutStartSec=900
UNIT
cat > /etc/systemd/system/rollback-n64-backup.timer <<UNIT
[Unit]
Description=Nightly backup of the Rollback N64 leaderboard

[Timer]
OnCalendar=*-*-* $BackupAt:00 UTC
Persistent=true

[Install]
WantedBy=timers.target
UNIT
systemctl daemon-reload
systemctl enable -q rollback-n64-update
systemctl enable -q --now rollback-n64-update.timer
systemctl enable -q --now rollback-n64-backup.timer
systemctl restart apt-daily-upgrade.timer
systemctl enable -q rollback-n64-server

# A new server taking over from a lost one: the backup key was copied here
# before this run and there are no scores yet (no journal, or one with only
# its heading line). Fetch the newest journal from the backup repository.
Restored=
if [ "$KeyNew" = 0 ]; then
    Lines=0
    if [ -f "$Data/scores.journal" ]; then
        Lines=$(runuser -u rollback-n64 -- sh -c 'wc -l < "$1"' sh "$Data/scores.journal" 2>/dev/null || echo 2)
    fi
    if [ "$Lines" -le 1 ]; then
        if /usr/local/bin/rollback-n64-backup restore; then
            Restored=ok
        else
            Restored=failed
        fi
    fi
fi
systemctl restart rollback-n64-server

# Oracle's Ubuntu images block incoming ports with iptables; open ours
if command -v iptables >/dev/null 2>&1 && ! iptables -C INPUT -p udp --dport "$Port" -j ACCEPT 2>/dev/null; then
    iptables -I INPUT 1 -p udp --dport "$Port" -j ACCEPT
    if command -v netfilter-persistent >/dev/null 2>&1; then
        netfilter-persistent save >/dev/null 2>&1 || true
    fi
fi

sleep 1
systemctl --no-pager --lines=3 status rollback-n64-server | head -n 5
Ip=$(curl -fsS4 --max-time 5 https://ifconfig.me 2>/dev/null || echo "this server's public IP")
echo
echo "Done. In Rollback N64, Settings > Netplay > connect-code server: $Ip"
echo "Security patches install nightly at $PatchAt UTC (reboot at $RebootAt server time if a patch needs it);"
echo "server code updates nightly at $Quiet:30 UTC and on every boot."
echo "Also allow UDP port $Port in your cloud provider's firewall (Oracle: the subnet's security list)."
echo
echo "Leaderboard: stored in $Data (never deleted by this installer or by updates)."
echo "Backup: every night at $BackupAt UTC, on this server and to $(sed -n 's/^BACKUP_REPO=//p' "$Etc/backup.conf" | tail -n 1)"
if [ "$Restored" = failed ]; then
    echo "The scores could NOT be fetched from the backup repository (see the message above)."
    echo "When that is fixed, run: sudo rollback-n64-backup restore"
fi
if [ ! -f "$Data/scores.journal" ] && ls "$Data"/backups/scores-*.journal.gz >/dev/null 2>&1; then
    echo "WARNING: $Data has no scores.journal but holds older copies in backups/."
    echo "The leaderboard stays off until one is put back (Docs/netplay-leaderboard-server.md, Restore)."
fi
# Until a push has worked, show the owner what is left to do
if [ "$KeyNew" = 1 ] || [ -f /var/lib/rollback-n64-backup/push-failures ] || [ ! -f /var/lib/rollback-n64-backup/repo/.git/refs/heads/main ]; then
    echo
    echo "To finish setting up the backup (one time):"
    echo " 1. On GitHub, create a new PRIVATE repository for the backup. Its address must be"
    echo "    the one shown above (or put its address in $Etc/backup.conf)."
    echo " 2. In that repository: Settings > Deploy keys > Add deploy key. Paste this line,"
    echo "    tick \"Allow write access\", save:"
    echo
    cat "$Etc/backup_key.pub"
    echo
    echo " 3. Back here, run:  sudo rollback-n64-backup test"
    echo "    It pushes the first copy and says SUCCESS or the exact error."
fi
