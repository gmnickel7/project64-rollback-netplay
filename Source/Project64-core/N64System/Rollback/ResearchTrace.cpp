#include "stdafx.h"

#include "ResearchTrace.h"
#include <Common/path.h>
#include <Project64-core/N64System/Mips/MemoryVirtualMem.h>
#include <Project64-core/N64System/Mips/Register.h>
#include <Project64-core/N64System/SystemGlobals.h>
#include <Project64-core/Plugins/GFXPlugin.h>
#include <Project64-core/Plugins/Plugin.h>
#include <map>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace ResearchTrace
{
bool ReadsOn = false;
uint32_t ReadLo = 0, ReadHi = 0;

static bool s_Inited = false;
static FILE * s_File = nullptr;
static uint32_t s_Vi = 0;
static bool s_Flash = false;
static uint32_t s_ShotEvery = 0;
struct POKE
{
    uint32_t Address;
    uint8_t Value;
    uint32_t FromVi;
};
static std::vector<POKE> s_Pokes;
static std::vector<uint32_t> s_DumpVis;
struct WATCH
{
    bool Pointer;     // true: Address holds a game pointer, the value is at pointer + Offset
    uint32_t Address; // physical
    uint32_t Offset;
    uint32_t Size; // 1, 2 or 4
    uint32_t Last;
    bool Seen;
};
static std::vector<WATCH> s_Watches;

// Reads a big-endian value of 1, 2 or 4 bytes at a physical address
static bool ReadGame(uint32_t PAddr, uint32_t Size, uint32_t & Value)
{
    if (g_MMU == nullptr || PAddr + Size > g_MMU->RdramSize())
    {
        return false;
    }
    uint8_t * Rdram = g_MMU->Rdram();
    Value = 0;
    for (uint32_t i = 0; i < Size; i++)
    {
        Value = (Value << 8) | Rdram[(PAddr + i) ^ 3];
    }
    return true;
}
struct SEEN
{
    uint32_t LastVi;
    uint32_t Count;
};
static std::map<uint64_t, SEEN> s_Seen; // (PC << 32) | address

static void Line(const char * Format, ...)
{
    if (s_File == nullptr)
    {
        CPath LogFile(g_Settings->LoadStringVal(Directory_Log).c_str(), "research-trace.txt");
        if (!LogFile.DirectoryExists())
        {
            LogFile.DirectoryCreate();
        }
        s_File = fopen(LogFile, "w");
        if (s_File == nullptr)
        {
            return;
        }
    }
    va_list Args;
    va_start(Args, Format);
    vfprintf(s_File, Format, Args);
    va_end(Args);
    fputc('\n', s_File);
}

void Init()
{
    if (s_Inited)
    {
        return;
    }
    s_Inited = true;
    const char * Reads = getenv("PJ64_TRACE_READS");
    if (Reads != nullptr && Reads[0] != '\0')
    {
        char * End = nullptr;
        ReadLo = (uint32_t)strtoul(Reads, &End, 16);
        ReadHi = (End != nullptr && *End == '-') ? (uint32_t)strtoul(End + 1, nullptr, 16) : ReadLo;
        ReadsOn = ReadHi >= ReadLo;
        Line("reads %08X-%08X (vi pc address size value count)", ReadLo, ReadHi);
    }
    const char * Flash = getenv("PJ64_TRACE_FLASH");
    s_Flash = Flash != nullptr && Flash[0] == '1';
    const char * Shots = getenv("PJ64_TRACE_SHOTS");
    s_ShotEvery = Shots != nullptr ? (uint32_t)strtoul(Shots, nullptr, 10) : 0;
    const char * Pokes = getenv("PJ64_TRACE_POKE");
    if (Pokes != nullptr)
    {
        std::string Text = Pokes;
        size_t Pos = 0;
        while (Pos < Text.size())
        {
            size_t Comma = Text.find(',', Pos);
            std::string Item = Text.substr(Pos, Comma == std::string::npos ? std::string::npos : Comma - Pos);
            POKE Poke = {0, 0, 0};
            unsigned A = 0, V = 0, From = 0;
            int Got = sscanf(Item.c_str(), "%x:%x@%u", &A, &V, &From);
            if (Got >= 2)
            {
                Poke.Address = A & 0x1FFFFFFF;
                Poke.Value = (uint8_t)V;
                Poke.FromVi = Got >= 3 ? From : 0;
                s_Pokes.push_back(Poke);
                Line("poke %08X=%02X from vi %u", Poke.Address, Poke.Value, Poke.FromVi);
            }
            if (Comma == std::string::npos)
            {
                break;
            }
            Pos = Comma + 1;
        }
    }
    const char * Dumps = getenv("PJ64_TRACE_DUMP");
    if (Dumps != nullptr)
    {
        const char * Pos = Dumps;
        while (*Pos != '\0')
        {
            char * End = nullptr;
            uint32_t Vi = (uint32_t)strtoul(Pos, &End, 10);
            if (End == Pos)
            {
                break;
            }
            s_DumpVis.push_back(Vi);
            Pos = (*End == ',') ? End + 1 : End;
        }
    }
    const char * Watches = getenv("PJ64_TRACE_WATCH");
    if (Watches != nullptr)
    {
        std::string Text = Watches;
        size_t Pos = 0;
        while (Pos < Text.size())
        {
            size_t Comma = Text.find(',', Pos);
            std::string Item = Text.substr(Pos, Comma == std::string::npos ? std::string::npos : Comma - Pos);
            WATCH Watch = {false, 0, 0, 4, 0, false};
            unsigned A = 0, O = 0, S = 4;
            if (!Item.empty() && Item[0] == '*')
            {
                if (sscanf(Item.c_str() + 1, "%x+%x:%u", &A, &O, &S) >= 2)
                {
                    Watch.Pointer = true;
                    Watch.Address = A & 0x1FFFFFFF;
                    Watch.Offset = O;
                    Watch.Size = S;
                    s_Watches.push_back(Watch);
                }
            }
            else if (sscanf(Item.c_str(), "%x:%u", &A, &S) >= 1)
            {
                Watch.Address = A & 0x1FFFFFFF;
                Watch.Size = S;
                s_Watches.push_back(Watch);
            }
            if (Comma == std::string::npos)
            {
                break;
            }
            Pos = Comma + 1;
        }
        Line("watching %u values (vi watch index address value)", (unsigned)s_Watches.size());
    }
    if (s_File != nullptr)
    {
        fflush(s_File);
    }
}

void OnRead(uint64_t VAddr, uint32_t Size, uint64_t Value)
{
    uint32_t V32 = (uint32_t)VAddr;
    if ((uint64_t)(int32_t)V32 != VAddr || (V32 & 0xC0000000) != 0x80000000)
    {
        return; // only KSEG0/KSEG1 map straight to physical
    }
    uint32_t PAddr = V32 & 0x1FFFFFFF;
    if (PAddr + Size - 1 < ReadLo || PAddr > ReadHi)
    {
        return;
    }
    uint32_t Pc = (uint32_t)g_Reg->m_PROGRAM_COUNTER;
    uint64_t Key = ((uint64_t)Pc << 32) | PAddr;
    std::map<uint64_t, SEEN>::iterator Found = s_Seen.find(Key);
    if (Found == s_Seen.end())
    {
        SEEN First = {s_Vi, 1};
        s_Seen[Key] = First;
        Line("%u %08X %08X %u %llX first", s_Vi, Pc, PAddr, Size, (unsigned long long)Value);
        return;
    }
    Found->second.Count++;
    // A read again after a quiet spell (a menu opening) is logged too
    if (s_Vi - Found->second.LastVi > 120)
    {
        Line("%u %08X %08X %u %llX again %u", s_Vi, Pc, PAddr, Size, (unsigned long long)Value, Found->second.Count);
    }
    Found->second.LastVi = s_Vi;
}

void OnFlashRead(uint32_t FlashOffset, uint32_t RdramAddress, uint32_t Length)
{
    if (!s_Flash)
    {
        return;
    }
    Line("%u flash %05X len %X -> rdram %08X", s_Vi, FlashOffset, Length, RdramAddress & 0x1FFFFFFF);
}

void OnVi()
{
    s_Vi++;
    if (!s_Pokes.empty() && g_MMU != nullptr)
    {
        uint8_t * Rdram = g_MMU->Rdram();
        for (size_t i = 0; i < s_Pokes.size(); i++)
        {
            if (s_Vi >= s_Pokes[i].FromVi && s_Pokes[i].Address < 0x800000)
            {
                Rdram[s_Pokes[i].Address ^ 3] = s_Pokes[i].Value;
            }
        }
    }
    for (size_t i = 0; i < s_Watches.size(); i++)
    {
        WATCH & Watch = s_Watches[i];
        uint32_t PAddr = Watch.Address, Value = 0;
        if (Watch.Pointer)
        {
            uint32_t Pointer = 0;
            if (!ReadGame(Watch.Address, 4, Pointer) || (Pointer & 0xE0000000) != 0x80000000)
            {
                continue;
            }
            PAddr = (Pointer & 0x1FFFFFFF) + Watch.Offset;
        }
        if (!ReadGame(PAddr, Watch.Size, Value))
        {
            continue;
        }
        if (!Watch.Seen || Value != Watch.Last)
        {
            Watch.Seen = true;
            Watch.Last = Value;
            Line("%u watch %u %08X %X", s_Vi, (unsigned)i, PAddr, Value);
        }
    }
    for (size_t i = 0; i < s_DumpVis.size(); i++)
    {
        if (s_DumpVis[i] != s_Vi || g_MMU == nullptr)
        {
            continue;
        }
        // The whole RDRAM in game (big-endian) byte order
        CPath DumpFile(g_Settings->LoadStringVal(Directory_Log).c_str(), stdstr_f("rdram-%06u.bin", s_Vi).c_str());
        FILE * Dump = fopen(DumpFile, "wb");
        if (Dump != nullptr)
        {
            uint8_t * Rdram = g_MMU->Rdram();
            uint32_t Size = g_MMU->RdramSize();
            std::vector<uint8_t> Out(Size);
            for (uint32_t a = 0; a < Size; a++)
            {
                Out[a] = Rdram[a ^ 3];
            }
            fwrite(Out.data(), 1, Size, Dump);
            fclose(Dump);
            Line("%u dump %u bytes", s_Vi, Size);
        }
    }
    if (s_ShotEvery != 0 && (s_Vi % s_ShotEvery) == 0 && g_Plugins != nullptr && g_Plugins->Gfx() != nullptr && g_Plugins->Gfx()->CaptureScreen != nullptr)
    {
        CPath Dir(g_Settings->LoadStringVal(Directory_Log).c_str(), "");
        Dir.AppendDirectory(stdstr_f("shots-%06u", s_Vi).c_str());
        Dir.DirectoryCreate();
        g_Plugins->Gfx()->CaptureScreen(Dir.GetDriveDirectory().c_str());
        Line("%u shot %s", s_Vi, Dir.GetDriveDirectory().c_str());
    }
    if (s_File != nullptr && (s_Vi % 60) == 0)
    {
        fflush(s_File);
    }
}
} // namespace ResearchTrace
