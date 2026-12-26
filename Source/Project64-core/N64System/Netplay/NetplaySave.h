#pragma once
#include <stdint.h>
#include <string>
#include <vector>

// What netplay does to the host's save before both players start from it.
//
// Pokemon Puzzle League ("PUZZLE LEAGUE N64") hides five trainers on the
// 2P trainer screen until they are unlocked. Netplay always starts with
// everything unlocked, whatever save the host has (decided 2026-12-13):
// every save slot in the image gets its unlock flags set, and a host without
// a usable save gets the game's own freshly formatted save with them set.
// Only the copy in memory changes; the host's file is never written.
//
// Image is the FlashRAM image as Project64 keeps it (the .fla file's bytes:
// every 32-bit word in the PC's byte order). Returns true if it was changed.
// Other games: the image is left alone.
//
// Mario Party 3 ("MarioParty3") hides boards, minigames, modes and a skill
// level until they are earned. The same rule applies: every file in the save
// gets everything unlocked, and an empty or damaged file becomes a new,
// unlocked one, so whichever file is picked has it all. Records, names and a
// party saved half-way stay. Image is the EEPROM image (the .eep file's
// bytes, in the N64's byte order).
bool NetplayPrepareSave(const std::string & RomInternalName, std::vector<uint8_t> & Image);

// True for the games that save to a 16 kbit EEPROM instead of FlashRAM
bool NetplaySaveIsEeprom(const std::string & RomInternalName);

namespace NetplaySave
{
enum
{
    FlashSize = 0x20000,
    // Pokemon Puzzle League: eight save slots; the game writes the next slot
    // each time it saves and loads the one with the highest count
    PuzzleSlotSize = 0x4000,
    PuzzleSlots = 8,
    PuzzleDataSize = 0x3700, // what the game writes of a slot (0x36DC, in 128-byte blocks)
    PuzzleMagicAt = 0x10,    // 0xABCDEF00
    PuzzleSeenAt = 0x0C,     // 1 once the game has saved an unlock
    PuzzleUnlockAt = 0x14,   // 8: the five hidden trainers are there
    PuzzleUnlockAll = 8,

    // Mario Party 3 (U): "HUDSON\0\0", 24 bytes about the whole save, then
    // three files. A file is a stream of packed bit fields (most significant
    // bit first), then a checksum: all bytes before it added up, inverted.
    PartySize = 0x800,
    PartyFiles = 3,
    PartyFileAt = 0x20,
    PartyFileSize = 0x2A0,
    PartyChecksumAt = 0x29E,
    // Bit positions in a file
    PartyMarkBit = 10,      // 8 bits, 0x91 in a file that is in use
    PartyNameBit = 21,      // 5 Shift-JIS characters
    PartyMinigameBit = 101, // 9 bytes: minigames that can be picked
    PartyFlagBit = 173,     // 9 bytes: the game's flags
};

// True if the slot at Slot * PuzzleSlotSize holds a save (its magic is there)
bool PuzzleSlotInUse(const std::vector<uint8_t> & Image, int Slot);
// The save the game writes to an empty chip on first boot, with the unlock set
void PuzzleFreshUnlockedSave(std::vector<uint8_t> & Image);

// True if the game would load this file (0 to 2)
bool PartyFileInUse(const std::vector<uint8_t> & Image, int File);
// True if a flag / minigame bit is set in a file that is in use
bool PartyFlag(const std::vector<uint8_t> & Image, int File, int Flag);
bool PartyMinigame(const std::vector<uint8_t> & Image, int File, int Minigame);
} // namespace NetplaySave
