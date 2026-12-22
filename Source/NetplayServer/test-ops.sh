#!/bin/sh
# Dry run of the server's helper scripts (backup, removal, updater) without
# systemd and without GitHub: sh Source/NetplayServer/test-ops.sh
# Everything happens in a temporary folder. A local bare git repository stands
# in for the private backup repository, and small stand-in scripts stand in
# for the server program and for systemctl. Needs git and gzip.
# shellcheck disable=SC2086,SC2319,SC2181,SC2016
set -u
Here=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
Pass=0
Fail=0

ok() {
    if [ "$1" = 0 ]; then Pass=$((Pass + 1)); else Fail=$((Fail + 1)); echo "FAIL: $2"; fi
}
# check "what" command...: passes when the command succeeds
check() { What=$1; shift; "$@" >/dev/null 2>&1; ok $? "$What"; }
# refuse "what" command...: passes when the command fails
refuse() { What=$1; shift; if "$@" >/dev/null 2>&1; then ok 1 "$What"; else ok 0 "$What"; fi; }

RN64_DATA=$T/data
RN64_ETC=$T/etc
RN64_STATE=$T/state
RN64_SERVER=$T/bin/rollback-n64-server
export RN64_DATA RN64_ETC RN64_STATE RN64_SERVER
Backup="sh $Here/rollback-n64-backup.sh"
Void="sh $Here/rollback-n64-void.sh"
Day=$(date -u +%Y%m%d)

mkdir -p "$RN64_DATA" "$RN64_ETC" "$T/bin"
git init -q --bare "$T/remote.git"
cat > "$RN64_ETC/backup.conf" <<CONF
# test settings
BACKUP_REPO=$T/remote.git
BACKUP_NAME=backup-test
BACKUP_EMAIL=backup-test@users.noreply.github.com
CONF
# Stand-in server program: --check-scores passes while $T/check-ok exists
cat > "$RN64_SERVER" <<STUB
#!/bin/sh
[ "\$1" = --check-scores ] && [ -f "\$2/scores.journal" ] && [ -e "$T/check-ok" ]
STUB
chmod 755 "$RN64_SERVER"
: > "$T/check-ok"
remote_file() { git --git-dir="$T/remote.git" show "main:$1" 2>/dev/null; }

echo "== dated copies on the server"
check "local with no journal is not an error" $Backup local
refuse "no backups folder appears before there is a journal" test -d "$RN64_DATA/backups"
printf 'RN64SCORES 1\nR seq=1 name=Ana score=10\nR seq=2 name=Ben sc' > "$RN64_DATA/scores.journal"
echo secret > "$RN64_DATA/ticket.key"
check "local copy" $Backup local
[ "$(gzip -dc "$RN64_DATA/backups/scores-$Day.journal.gz")" = "$(printf 'RN64SCORES 1\nR seq=1 name=Ana score=10')" ]
ok $? "the copy holds whole lines only (the half-written last line is left out)"
printf 'ore=20\n' >> "$RN64_DATA/scores.journal"
check "local copy again after growth" $Backup local
[ "$(gzip -dc "$RN64_DATA/backups/scores-$Day.journal.gz" | wc -l)" -eq 3 ]
ok $? "today's copy is replaced by the longer one"
[ "$(find "$RN64_DATA/backups" -name 'scores-*' | wc -l)" -eq 1 ]
ok $? "still one copy for today"
cp "$RN64_DATA/scores.journal" "$T/good.journal"
printf 'RN64SCORES 1\nR seq=1 name=Cy score=99\n' > "$RN64_DATA/scores.journal"
check "local copy after the journal was rewritten" $Backup local
[ "$(find "$RN64_DATA/backups" -name "scores-$Day*" | wc -l)" -eq 2 ]
ok $? "a rewritten journal gets a second copy; the first is not overwritten"
cp "$T/good.journal" "$RN64_DATA/scores.journal"
rm -f "$RN64_DATA"/backups/scores-"$Day"-*

echo "== keeping 14 daily and 12 monthly copies"
# 500 made-up days ending today, one copy each
I=1
while [ "$I" -le 500 ]; do
    D=$(date -u -d "$I days ago" +%Y%m%d)
    : | gzip -c > "$RN64_DATA/backups/scores-$D.journal.gz"
    I=$((I + 1))
done
check "local copy with 500 old copies present" $Backup local
Left=$(find "$RN64_DATA/backups" -name 'scores-*.journal.gz' | sed 's/.*scores-\([0-9]*\).*/\1/' | sort)
Want=$( (
    I=0
    while [ "$I" -le 13 ]; do date -u -d "$I days ago" +%Y%m%d; I=$((I + 1)); done
    # first day of this month and of the 11 before it (all within the 500 days)
    I=0
    while [ "$I" -le 11 ]; do date -u -d "$(date -u +%Y-%m-01) -$I month" +%Y%m%d; I=$((I + 1)); done
) | sort -u)
[ "$Left" = "$Want" ]
ok $? "exactly the newest 14 days and the first day of the newest 12 months are left"
check "ticket.key is not in the backups folder" sh -c "! ls '$RN64_DATA/backups' | grep -q ticket"

echo "== push to the backup repository"
echo "void seq=1 port=1" > "$RN64_DATA/moderation.txt"
Out=$($Backup test 2>&1)
ok $? "backup test succeeds"
case "$Out" in *SUCCESS*) ok 0 x ;; *) ok 1 "backup test says SUCCESS" ;; esac
[ "$(remote_file scores.journal)" = "$(cat "$T/good.journal")" ]
ok $? "the repository holds the journal"
[ "$(remote_file moderation.txt)" = "void seq=1 port=1" ]
ok $? "the repository holds the moderation file"
[ "$(git --git-dir="$T/remote.git" ls-tree -r --name-only main | sort | tr '\n' ' ')" = "README.txt moderation.txt scores.journal " ]
ok $? "the repository holds nothing else (no ticket.key)"
[ "$(git --git-dir="$T/remote.git" log -1 --format='%an <%ae> / %cn <%ce>' main)" = "backup-test <backup-test@users.noreply.github.com> / backup-test <backup-test@users.noreply.github.com>" ]
ok $? "commits carry the configured identity"
Before=$(git --git-dir="$T/remote.git" rev-parse main)
check "nightly with nothing new" $Backup nightly
[ "$(git --git-dir="$T/remote.git" rev-parse main)" = "$Before" ]
ok $? "no new commit when nothing changed"
printf 'R seq=3 name=Ana score=30\n' >> "$RN64_DATA/scores.journal"
check "nightly after a new result" $Backup nightly
[ "$(remote_file scores.journal | wc -l)" -eq 4 ] && [ "$(git --git-dir="$T/remote.git" rev-list --count main)" -eq 2 ]
ok $? "a new result makes one more commit"

echo "== failed pushes"
sed -i "s#^BACKUP_REPO=.*#BACKUP_REPO=$T/missing.git#" "$RN64_ETC/backup.conf"
Out=$($Backup test 2>&1)
[ $? -ne 0 ] && case "$Out" in *FAILED*missing.git*) true ;; *) false ;; esac
ok $? "backup test reports FAILED with git's own error"
refuse "a failed test does not count as a failed night" test -f "$RN64_STATE/push-failures"
refuse "nightly 1 fails" $Backup nightly
Out2=$($Backup nightly 2>&1)
case "$Out2" in *"nights in a row"*) ok 1 "no alarm after two failures" ;; *) ok 0 x ;; esac
Out3=$($Backup nightly 2>&1)
case "$Out3" in *"failed 3 nights in a row"*) ok 0 x ;; *) ok 1 "alarm line after three failures" ;; esac
[ -f "$RN64_DATA/backups/scores-$Day.journal.gz" ]
ok $? "the copy on the server is still made when the push fails"
sed -i "s#^BACKUP_REPO=.*#BACKUP_REPO=$T/remote.git#" "$RN64_ETC/backup.conf"
check "nightly works again" $Backup nightly
refuse "the failure count is cleared by a good push" test -f "$RN64_STATE/push-failures"

echo "== a reset journal is never pushed over a good backup"
cp "$RN64_DATA/scores.journal" "$T/good.journal"
printf 'RN64SCORES 1\n' > "$RN64_DATA/scores.journal"
Before=$(git --git-dir="$T/remote.git" rev-parse main)
Out=$($Backup nightly 2>&1)
[ $? -ne 0 ] && case "$Out" in *"does not continue"*) true ;; *) false ;; esac
ok $? "push of a reset journal is refused with a reason"
[ "$(git --git-dir="$T/remote.git" rev-parse main)" = "$Before" ]
ok $? "the repository is unchanged"
rm -f "$RN64_DATA/scores.journal"
Out=$($Backup nightly 2>&1)
[ $? -ne 0 ] && case "$Out" in *"has no scores.journal"*) true ;; *) false ;; esac
ok $? "push with the journal missing is refused with a reason"
rm -f "$RN64_STATE/push-failures"

echo "== restore"
rm -rf "$RN64_DATA" "$RN64_STATE"
mkdir -p "$RN64_DATA"
rm -f "$T/check-ok"
refuse "restore stops when the server program cannot read the backup" $Backup restore
refuse "nothing was put in the data folder" test -e "$RN64_DATA/scores.journal"
: > "$T/check-ok"
check "restore into an empty data folder (fresh state folder too)" $Backup restore
cmp -s "$RN64_DATA/scores.journal" "$T/good.journal"
ok $? "the restored journal is the newest one pushed"
[ "$(cat "$RN64_DATA/moderation.txt")" = "void seq=1 port=1" ]
ok $? "the moderation file is restored"
refuse "ticket.key is not restored (it was never backed up)" test -e "$RN64_DATA/ticket.key"
check "nightly right after a restore" $Backup nightly
printf 'RN64SCORES 1\n' > "$RN64_DATA/scores.journal"
check "restore over a journal with only its heading line" $Backup restore
cmp -s "$RN64_DATA/scores.journal" "$T/good.journal"
ok $? "a heading-only journal is replaced"
check "the replaced file is kept" sh -c "ls '$RN64_DATA'/scores.journal.replaced-* "
printf 'RN64SCORES 1\nR seq=1 name=Cy score=5\nR seq=2 name=Cy score=6\n' > "$RN64_DATA/scores.journal"
check "restore with results present does nothing" $Backup restore
[ "$(wc -l < "$RN64_DATA/scores.journal")" -eq 3 ]
ok $? "a journal with results is left alone"
check "restore --force" $Backup restore --force
cmp -s "$RN64_DATA/scores.journal" "$T/good.journal"
ok $? "restore --force replaces it"
printf 'RN64SCORES 1\nR seq=1 name=Cy score=5\n' > "$RN64_DATA/scores.journal"
check "test --replace pushes a different journal on purpose" $Backup test --replace
[ "$(remote_file scores.journal | wc -l)" -eq 2 ] && [ "$(git --git-dir="$T/remote.git" show "main~1:scores.journal" | wc -l)" -eq 4 ]
ok $? "the earlier journal is still in the repository's history"

echo "== removal command"
rm -f "$RN64_DATA/moderation.txt"
check "void seq and port" $Void seq=1042 port=1
check "void src (capitals are lowered)" $Void src=AB12CD34
check "void the same line twice" $Void seq=1042 port=1
check "void a whole result" $Void seq=77
[ "$(cat "$RN64_DATA/moderation.txt")" = "$(printf 'void seq=1042 port=1\nvoid src=ab12cd34\nvoid seq=77')" ]
ok $? "moderation.txt holds each line once"
printf 'void seq=7 port=2' >> "$RN64_DATA/moderation.txt"
check "append after a file without a final line break" $Void seq=8 port=3
[ "$(tail -n 2 "$RN64_DATA/moderation.txt")" = "$(printf 'void seq=7 port=2\nvoid seq=8 port=3')" ]
ok $? "lines are not glued together"
Lines=$(wc -l < "$RN64_DATA/moderation.txt")
refuse "port without seq" $Void port=2
refuse "port out of range" $Void seq=5 port=9
refuse "seq not a number" $Void seq=5x port=1
refuse "src too short" $Void src=abc
refuse "src not hex" $Void src=zzzzzzzz
refuse "src with seq" $Void src=ab12cd34 seq=1
refuse "line break smuggled in" $Void "src=ab12cd34
void src=00000000"
refuse "unknown word" $Void everything
[ "$(wc -l < "$RN64_DATA/moderation.txt")" -eq "$Lines" ]
ok $? "refused requests add nothing"
check "no arguments lists the removals" sh -c "$Void | grep -q 'void src=ab12cd34'"

echo "== updater"
U=$T/upd
mkdir -p "$U/origin/Source/NetplayServer" "$U/dir" "$U/stub"
# Stand-in build: makes a "server" that prints its version; --check-scores
# passes while $T/check-ok exists
cat > "$U/origin/Source/NetplayServer/build.sh" <<STUB
#!/bin/sh
cat > "\$(dirname "\$0")/netplay-server" <<INNER
#!/bin/sh
if [ "\\\$1" = --check-scores ]; then [ -e "$T/check-ok" ]; exit; fi
echo version-VERSION
INNER
chmod 755 "\$(dirname "\$0")/netplay-server"
STUB
sed -i 's/VERSION/1/' "$U/origin/Source/NetplayServer/build.sh"
git -C "$U/origin" init -q
git -C "$U/origin" add -A
git -C "$U/origin" -c user.name=t -c user.email=t@example.invalid commit -q -m one
git clone -q "$U/origin" "$U/dir/src"
printf '#!/bin/sh\necho "systemctl $*" >> "%s/systemctl.log"\n[ "$1" = is-active ]\n' "$U" > "$U/stub/systemctl"
printf '#!/bin/sh\nRN64_DATA=%s RN64_ETC=%s RN64_STATE=%s exec sh %s/rollback-n64-backup.sh "$@"\n' "$RN64_DATA" "$RN64_ETC" "$RN64_STATE" "$Here" > "$U/stub/backup"
chmod 755 "$U/stub/systemctl" "$U/stub/backup"
Update="env PATH=$U/stub:$PATH RN64_DIR=$U/dir RN64_SERVER=$U/program RN64_BACKUP=$U/stub/backup sh $Here/rollback-n64-update.sh"
rm -rf "$RN64_DATA/backups"
check "first run installs the program" $Update
[ "$("$U/program")" = version-1 ]
ok $? "program is version 1"
[ -f "$RN64_DATA/backups/scores-$Day.journal.gz" ]
ok $? "a dated copy was taken before the swap"
Out=$($Update 2>&1)
case "$Out" in *unchanged*) ok 0 x ;; *) ok 1 "unchanged code is not rebuilt" ;; esac
sed -i 's/version-1/version-2/' "$U/origin/Source/NetplayServer/build.sh"
git -C "$U/origin" -c user.name=t -c user.email=t@example.invalid commit -q -am two
rm -f "$T/check-ok" "$U/systemctl.log"
Out=$($Update 2>&1)
case "$Out" in *"held back"*"cannot read the leaderboard"*) ok 0 x ;; *) ok 1 "a build that fails the check is reported" ;; esac
[ "$("$U/program")" = version-1 ]
ok $? "the old program is kept when the check fails"
refuse "the server is not restarted when the check fails" grep -q restart "$U/systemctl.log"
: > "$T/check-ok"
check "next run, same code, check now passes" $Update
[ "$("$U/program")" = version-2 ]
ok $? "the held build is swapped in once it passes"
check "the server is restarted after a swap" grep -q "restart rollback-n64-server" "$U/systemctl.log"
sed -i 's/version-2/version-3/' "$U/origin/Source/NetplayServer/build.sh"
git -C "$U/origin" -c user.name=t -c user.email=t@example.invalid commit -q -am three
printf '#!/bin/sh\nexit 1\n' > "$U/stub/backup"
Out=$($Update 2>&1)
case "$Out" in *"held back"*"dated copy"*) ok 0 x ;; *) ok 1 "a failed dated copy is reported" ;; esac
[ "$("$U/program")" = version-2 ]
ok $? "the old program is kept when the dated copy fails"

echo
echo "$Pass passed, $Fail failed"
[ "$Fail" = 0 ]
