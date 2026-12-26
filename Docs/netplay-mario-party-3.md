# Mario Party 3 in netplay

Everything in `netplay.md` and `netplay-4p.md` still holds. This page is only what is different for this game.

## What is in
- The US release only: header name `MarioParty3`, CRC `7C3829D9-6E8247CE`, country E (`Game_MarioParty3`). The European and Japanese releases are refused, because the unlocks below depend on the US save layout.
- 2 to 4 players. Empty seats are the game's own computer characters.
- `Project64.rdb` already has the game (32bit=1, RDRAM Size=8, 16 kbit EEPROM).
- GLideN64 has no settings of its own for the game, so netplay adds a `MARIOPARTY3` section with the four RDRAM copies off, as the lobby's graphics check asks.
- Input delay uses the default tuning until the game's own lag has been measured.

## Save sync: EEPROM
The other netplay games save to FlashRAM; this one uses a 2 KB EEPROM, so `CEeprom` now works the way `CFlashRam` does in netplay:
- The host's `.eep` file is read once and sent to the joiners. Everyone plays from that copy in memory, and nobody's file is written, so progress and records from a match are not kept.
- The chip's contents are part of every rollback snapshot and of the state a rejoining player receives.
- Netplay sets the save type to 16 kbit EEPROM itself, whatever a player's own game settings say.
- The single-player rollback test mode also keeps the EEPROM in memory now. Normal play is unchanged.

## Always unlocked (decided 2026-12-25)
A netplay match starts with everything unlocked, whatever save the host has. `NetplayPrepareSave` (`NetplaySave.cpp`) does this to the host's copy before it is sent:
- A file in use keeps its name, records and saved party, and gets every unlock.
- An empty or damaged file becomes a new, unlocked file named "Party". So all three files can be picked.
- A save that is missing or is not this game's becomes three such files.

What is unlocked: all 67 mini-games in the Mini-Game Room (with Stardust Battle, Dizzy Dinghies and Mario's Puzzle Party Pro), the Game Guy Room, the Waluigi's Island and Backtrack boards, Super Hard computer players, and Waluigi and Daisy. Story Mode ranks are left as they are in the host's save.

### Save layout
Big-endian, 0x800 bytes:

| Offset | Size | What |
| --- | --- | --- |
| 0x000 | 8 | `HUDSON\0\0` |
| 0x008 | 0x18 | common block: last file used at +1 (0xFF for none), checksum at +0x16 |
| 0x020 | 0x2A0 each | three files, checksum at +0x29E |

A checksum is the inverted 16-bit sum of the bytes before it in its block. A file starts with a packed bit field, highest bit first:

| Bit | Bits | What |
| --- | --- | --- |
| 10 | 8 | 0x91 when the file is in use |
| 18 | 3 | language |
| 21 | 80 | name, five Shift-JIS characters |
| 101 | 72 | mini-games unlocked |
| 173 | 72 | flags |

Within the last two, number n is bit n % 8 (lowest first) of byte n / 8. The flags netplay sets:

| Flag | What |
| --- | --- |
| 0x11 | the Mini-Game Room's "most games are locked" talk was heard |
| 0x1D | Game Guy Room |
| 0x1E, 0x1F | Stardust Battle, Mario's Puzzle Party Pro |
| 0x2A to 0x2C | the unlock messages for the three extra mini-games were shown |
| 0x2D | Super Hard |
| 0x2E, 0x2F | Waluigi, Daisy (already set in a new file) |
| 0x30, 0x31 | Backtrack, Waluigi's Island |

## Checked so far
- Unit tests: the header check, and the prepared save for no save, an erased chip, junk, a locked save, a damaged file and a file cut short.
- The save this code makes, loaded in the game in another emulator (2026-12-25): the game accepts all three files and leaves the unlocks as they are. Waluigi's Island, Backtrack and Super Hard can be picked, and the Mini-Game Room lists all 67 games.

## Not checked yet
Nothing here has run in Project64 itself. Before this is merged it needs, on a PC:
- a match with scripted inputs (sync, rollback, stalls), including board play and several mini-games;
- the picture with the RDRAM copies off;
- the Game Guy Room (its flag was read from the game's code, but the room itself was not visited);
- the game's own lag, for `TuningFor`;
- rejoining a running match;
- people playing it.

## Known limits
- Erasing a file during a match and making a new one gives a normal, locked file for the rest of that match. The next match is unlocked again.
