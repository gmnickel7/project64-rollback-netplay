# The leaderboard on the server

The connect-code server also keeps the global high scores. This page is for whoever runs the server: where the scores are, how they are backed up, how to get them back, and how to remove a score. Installing the server itself is in [connect-code-server.md](connect-code-server.md).

## Where the scores are

Everything is in one folder on the server, `/var/lib/rollback-n64`. The installer creates it and nothing ever deletes it: not the installer when it is run again, not the nightly update.

| File | What it is |
| --- | --- |
| `scores.journal` | Every agreed result, one per line. Lines are only ever added. |
| `moderation.txt` | The removals (see "Removing a score"). |
| `ticket.key` | The server's secret. Made on first start. Never backed up. |
| `backups/` | Dated copies of the first two files. |

The server is started with `--data /var/lib/rollback-n64`. Without that folder the leaderboard is off and the server only matches players.

Before the nightly update swaps in a new version of the server, the new version must show that it can read `scores.journal`. If it cannot, the old version keeps running and the server's log says so (`journalctl -u rollback-n64-server`).

## Backups

Every night at the quiet hour (11:15 UTC unless changed), and right before every update of the server:

1. A dated copy goes to `/var/lib/rollback-n64/backups/scores-YYYYMMDD.journal.gz` (and `moderation-YYYYMMDD.txt.gz`). The last 14 days are kept, plus one copy for each of the last 12 months.
2. The nightly run also sends `scores.journal` and `moderation.txt` to a private GitHub repository. This is the copy that survives losing the server. Every night's state stays in that repository's history.

The backup holds nicknames, scores, times and scrambled source ids. It holds no addresses. Keep the repository private.

If the nightly send fails three nights in a row, the server's log says so every night until it works again.

A journal that does not continue the one already on GitHub (for example an empty one after a mistake with the data folder) is never sent; the log explains what to do.

### One-time setup

1. On GitHub, create a new **private** repository for the backup, named `rollback-n64-leaderboard-backup`. Put nothing else in it.
2. Run the installer on the server once (the usual install line from [connect-code-server.md](connect-code-server.md)). At the end it prints one line starting with `ssh-ed25519`: the public half of a key made for the backup.
3. In the new repository: Settings > Deploy keys > Add deploy key. Paste that line, tick "Allow write access", save. This key reaches only that one repository.
4. On the server, run `sudo rollback-n64-backup test`. It sends the first copy and prints `SUCCESS` or the exact error.

After that the backup runs by itself.

A different repository address goes in `/etc/rollback-n64/backup.conf` (`BACKUP_REPO=git@github.com:ACCOUNT/REPOSITORY.git`), or in front of the install line as `NETPLAY_BACKUP_REPO=...`. The same file holds the name and e-mail put on the backup's commits; by default this is the GitHub no-reply address of the account the server code comes from, so no real address is published. `sudo rollback-n64-backup key` prints the public key again.

## Restore

On a new server, three steps:

1. Run the installer.
2. Add the key it prints to the backup repository (step 3 above).
3. Run `sudo rollback-n64-backup restore`.

Step 3 fetches the newest journal, checks that the server can read it, puts it in place and restarts the server. If players already set scores on the new server before step 3, it leaves them alone and says so; `sudo rollback-n64-backup restore --force` replaces them with the backup (the replaced file stays in the folder under a new name).

If the old server's key (`/etc/rollback-n64/backup_key`) is copied to the new server before step 1, the installer does all of this by itself.

To go back to a dated copy on the same server instead (for example after a mistaken change):

```
sudo systemctl stop rollback-n64-server
sudo -u rollback-n64 sh -c 'gunzip -c /var/lib/rollback-n64/backups/scores-YYYYMMDD.journal.gz > /var/lib/rollback-n64/scores.journal'
sudo systemctl start rollback-n64-server
```

If `scores.journal` is missing while `backups/` holds copies, the server keeps the leaderboard off instead of starting again from zero. Put a journal back with one of the two ways above.

`ticket.key` is not restored; a new server makes its own. Scores are unaffected. Source ids of new results will differ from the ones in old lines.

## Removing a score

Each new top-3 entry is written to the server's log with its `seq`, `port` and `src`.

- One player's entry in one result: `sudo rollback-n64-void seq=1042 port=1`
- Every player's entry in one result: `sudo rollback-n64-void seq=1042`
- Everything sent from one source: `sudo rollback-n64-void src=ab12cd34`

The boards change at once. The command adds a line to `moderation.txt` and tells the server to read it again; nothing is deleted from `scores.journal`. `sudo rollback-n64-void` on its own lists the removals so far.

To undo a removal, delete its line from `moderation.txt` (`sudo nano /var/lib/rollback-n64/moderation.txt`) and run `sudo systemctl kill -s HUP rollback-n64-server`.

## For developers

`sh Source/NetplayServer/test-ops.sh` dry-runs the backup, restore, removal and update scripts in a temporary folder, with a local git repository standing in for GitHub.
