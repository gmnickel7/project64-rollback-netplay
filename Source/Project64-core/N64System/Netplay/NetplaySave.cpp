#include "stdafx.h"

#include "NetplaySave.h"
#include <string.h>

namespace
{
uint32_t Word(const std::vector<uint8_t> & Image, size_t At)
{
    return (uint32_t)Image[At] | ((uint32_t)Image[At + 1] << 8) | ((uint32_t)Image[At + 2] << 16) | ((uint32_t)Image[At + 3] << 24);
}

void SetWord(std::vector<uint8_t> & Image, size_t At, uint32_t Value)
{
    Image[At] = (uint8_t)Value;
    Image[At + 1] = (uint8_t)(Value >> 8);
    Image[At + 2] = (uint8_t)(Value >> 16);
    Image[At + 3] = (uint8_t)(Value >> 24);
}

std::string TrimName(const std::string & RomInternalName)
{
    std::string Name = RomInternalName;
    while (!Name.empty() && (Name[Name.size() - 1] == ' ' || Name[Name.size() - 1] == '\0'))
    {
        Name.erase(Name.size() - 1);
    }
    return Name;
}

// Mario Party 3's flags (the game's own numbers) that stand for something
// that has to be earned
const uint8_t PartyUnlocks[] = {
    0x11,             // the Mini-Game Room's "most games are locked" speech was given
    0x1D,             // Game Guy Room
    0x1E,             // Stardust Battle
    0x1F,             // Mario's Puzzle Party Pro
    0x2A, 0x2B, 0x2C, // Stardust Battle, Dizzy Dinghies, Puzzle Party Pro were announced
    0x2D,             // Super Hard
    0x2E, 0x2F,       // Waluigi and Daisy
    0x30,             // Backtrack
    0x31,             // Waluigi's Island
};

const char PartyHeader[8] = {'H', 'U', 'D', 'S', 'O', 'N', 0, 0};

// Streams are most significant bit first, but the game numbers the bits of
// its flag bytes from the least significant one
size_t PartyBit(int FirstBit, int Number)
{
    return (size_t)FirstBit + (Number / 8) * 8 + 7 - Number % 8;
}

bool GetBit(const uint8_t * Data, size_t Bit)
{
    return (Data[Bit / 8] & (0x80 >> (Bit % 8))) != 0;
}

void SetBit(uint8_t * Data, size_t Bit)
{
    Data[Bit / 8] |= (uint8_t)(0x80 >> (Bit % 8));
}

uint16_t PartyChecksum(const uint8_t * Data, size_t Length)
{
    uint32_t Sum = 0;
    for (size_t i = 0; i < Length; i++)
    {
        Sum += Data[i];
    }
    return (uint16_t)~Sum;
}

void SetHalf(uint8_t * Data, uint16_t Value)
{
    Data[0] = (uint8_t)(Value >> 8);
    Data[1] = (uint8_t)Value;
}

// A new file as the game itself writes it, but named "Party" (the game makes
// the player type a name, or picks one of its characters' at random)
void PartyNewFile(uint8_t * File)
{
    static const uint8_t Start[0x33] = {
        0xFF, 0xE4, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x03, 0x20, 0x70,
        0x80, 0x70, 0x80, 0x38, 0x40, 0x1F, 0x40, 0x70, 0x80, 0x70, 0x80, 0x70, 0x80, 0x00, 0x00, 0xA8, 0xC0};
    static const uint8_t Name[10] = {0x82, 0x6F, 0x82, 0x81, 0x82, 0x92, 0x82, 0x94, 0x82, 0x99};
    memset(File, 0, NetplaySave::PartyFileSize);
    memcpy(File, Start, sizeof(Start));
    for (size_t Bit = 0; Bit < sizeof(Name) * 8; Bit++)
    {
        if (GetBit(Name, Bit))
        {
            SetBit(File, NetplaySave::PartyNameBit + Bit);
        }
    }
}

bool PreparePartySave(std::vector<uint8_t> & Image)
{
    std::vector<uint8_t> Before = Image;
    Image.resize(NetplaySave::PartySize, 0xFF);
    if (memcmp(Image.data(), PartyHeader, sizeof(PartyHeader)) != 0)
    {
        // The game would format the chip: start from what it writes then
        // (no file used last, and the checksum of those 22 bytes)
        Image.assign(NetplaySave::PartySize, 0);
        memcpy(Image.data(), PartyHeader, sizeof(PartyHeader));
        Image[9] = 0xFF;
        SetHalf(&Image[0x1E], PartyChecksum(&Image[8], 22));
    }
    for (int i = 0; i < NetplaySave::PartyFiles; i++)
    {
        uint8_t * File = &Image[NetplaySave::PartyFileAt + (size_t)i * NetplaySave::PartyFileSize];
        if (!NetplaySave::PartyFileInUse(Image, i))
        {
            PartyNewFile(File);
        }
        for (int Game = 0; Game < 72; Game++)
        {
            SetBit(File, PartyBit(NetplaySave::PartyMinigameBit, Game));
        }
        for (size_t f = 0; f < sizeof(PartyUnlocks); f++)
        {
            SetBit(File, PartyBit(NetplaySave::PartyFlagBit, PartyUnlocks[f]));
        }
        SetHalf(&File[NetplaySave::PartyChecksumAt], PartyChecksum(File, NetplaySave::PartyChecksumAt));
    }
    return Image != Before;
}
} // namespace

bool NetplaySave::PartyFileInUse(const std::vector<uint8_t> & Image, int File)
{
    if (File < 0 || File >= PartyFiles || Image.size() < (size_t)PartySize)
    {
        return false;
    }
    const uint8_t * Data = &Image[PartyFileAt + (size_t)File * PartyFileSize];
    uint8_t Mark = 0;
    for (int i = 0; i < 8; i++)
    {
        Mark = (uint8_t)((Mark << 1) | (GetBit(Data, PartyMarkBit + i) ? 1 : 0));
    }
    uint16_t Sum = (uint16_t)((Data[PartyChecksumAt] << 8) | Data[PartyChecksumAt + 1]);
    return Mark == 0x91 && Sum == PartyChecksum(Data, PartyChecksumAt);
}

bool NetplaySave::PartyFlag(const std::vector<uint8_t> & Image, int File, int Flag)
{
    return PartyFileInUse(Image, File) && Flag >= 0 && Flag < 72 && GetBit(&Image[PartyFileAt + (size_t)File * PartyFileSize], PartyBit(PartyFlagBit, Flag));
}

bool NetplaySave::PartyMinigame(const std::vector<uint8_t> & Image, int File, int Minigame)
{
    return PartyFileInUse(Image, File) && Minigame >= 0 && Minigame < 72 && GetBit(&Image[PartyFileAt + (size_t)File * PartyFileSize], PartyBit(PartyMinigameBit, Minigame));
}

bool NetplaySave::PuzzleSlotInUse(const std::vector<uint8_t> & Image, int Slot)
{
    size_t Base = (size_t)Slot * PuzzleSlotSize;
    return Slot >= 0 && Slot < PuzzleSlots && Image.size() >= Base + PuzzleSlotSize && Word(Image, Base + PuzzleMagicAt) == 0xABCDEF00u;
}

void NetplaySave::PuzzleFreshUnlockedSave(std::vector<uint8_t> & Image)
{
    // Taken from the save the game itself writes to an erased chip (test PC,
    // 2026-12-13): slot 0, zero except for the values below; the rest of the
    // chip stays erased (0xFF).
    Image.assign(FlashSize, 0xFF);
    memset(Image.data(), 0, PuzzleDataSize);
    SetWord(Image, 0x00, 1); // save count
    SetWord(Image, 0x04, 0xB8);
    SetWord(Image, 0x08, 0x7BC);
    SetWord(Image, PuzzleMagicAt, 0xABCDEF00u);
    SetWord(Image, 0x1C, 0x36DC); // bytes of data
    Image[0x27] = 0x03;
    memset(&Image[0x2C], 0xFF, 4);
    Image[0x30] = 0x01;
    Image[0x34] = 0x02;
    memset(&Image[0x38], 0xFF, 32);
    static const uint8_t Names[8] = {0x15, 0x1C, 0x07, 0x18, 0x13, 0x1C, 0x05, 0x1C};
    memcpy(&Image[0x58], Names, sizeof(Names));
    Image[0x62] = 0x14;
    Image[0x63] = 0x1C;
    Image[0xBB] = 0x01;
    // Seven records of 0x7BC bytes
    static const uint8_t Threes[6] = {0x00, 0x02, 0x06, 0x08, 0x0A, 0x0E};
    for (int Record = 0; Record < 7; Record++)
    {
        size_t Base = 0x864 + (size_t)Record * 0x7BC;
        for (size_t i = 0; i < sizeof(Threes); i++)
        {
            Image[Base + Threes[i]] = 0x03;
        }
        if (Record < 6)
        {
            Image[Base + 0x13] = (uint8_t)(Record + 2);
        }
    }
    SetWord(Image, PuzzleSeenAt, 1);
    SetWord(Image, PuzzleUnlockAt, PuzzleUnlockAll);
}

bool NetplaySaveIsEeprom(const std::string & RomInternalName)
{
    return TrimName(RomInternalName) == "MarioParty3";
}

bool NetplayPrepareSave(const std::string & RomInternalName, std::vector<uint8_t> & Image)
{
    std::string Name = TrimName(RomInternalName);
    if (Name == "MarioParty3")
    {
        return PreparePartySave(Image);
    }
    if (Name != "PUZZLE LEAGUE N64")
    {
        return false;
    }
    bool AnySlot = false, Changed = false;
    for (int Slot = 0; Slot < NetplaySave::PuzzleSlots; Slot++)
    {
        if (!NetplaySave::PuzzleSlotInUse(Image, Slot))
        {
            continue;
        }
        AnySlot = true;
        size_t Base = (size_t)Slot * NetplaySave::PuzzleSlotSize;
        if (Word(Image, Base + NetplaySave::PuzzleUnlockAt) != NetplaySave::PuzzleUnlockAll || Word(Image, Base + NetplaySave::PuzzleSeenAt) != 1)
        {
            SetWord(Image, Base + NetplaySave::PuzzleSeenAt, 1);
            SetWord(Image, Base + NetplaySave::PuzzleUnlockAt, NetplaySave::PuzzleUnlockAll);
            Changed = true;
        }
    }
    if (!AnySlot)
    {
        // No save, or not one the game would load: it would format the chip
        // on first boot and start locked
        NetplaySave::PuzzleFreshUnlockedSave(Image);
        Changed = true;
    }
    return Changed;
}
