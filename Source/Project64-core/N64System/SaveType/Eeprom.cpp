#include "stdafx.h"

#include <Project64-core\N64System\N64System.h>
#include <Project64-core\N64System\SaveType\Eeprom.h>
#include <Project64-core\N64System\SystemGlobals.h>
#include <time.h>

bool CEeprom::m_RollbackMode = false;
bool CEeprom::m_HasNetplayImage = false;
CEeprom::WaitForImageFn CEeprom::m_WaitForImage = nullptr;
void * CEeprom::m_WaitContext = nullptr;
std::vector<uint8_t> CEeprom::m_NetplayImage;

CEeprom::CEeprom(bool ReadOnly) :
    m_MemoryLoaded(false),
    m_ReadOnly(ReadOnly)
{
    memset(m_EEPROM, 0xFF, sizeof(m_EEPROM));
}

CEeprom::~CEeprom()
{
}

uint8_t byte2bcd(int32_t n)
{
    n %= 100;
    return (uint8_t)(((n / 10) << 4) | (n % 10));
}

void CEeprom::EepromCommand(uint8_t * Command)
{
    time_t curtime_time;
    struct tm curtime;

    if (g_System->m_SaveUsing == SaveChip_Auto)
    {
        g_System->m_SaveUsing = SaveChip_Eeprom_4K;
    }

    switch (Command[2])
    {
    case 0: // Check
        if (g_System->m_SaveUsing != SaveChip_Eeprom_4K && g_System->m_SaveUsing != SaveChip_Eeprom_16K)
        {
            Command[1] |= 0x80;
            break;
        }
        if (Command[1] != 3)
        {
            Command[1] |= 0x40;
            if ((Command[1] & 3) > 0)
            {
                Command[3] = 0x00;
            }
            if ((Command[1] & 3) > 1)
            {
                Command[4] = (g_System->m_SaveUsing == SaveChip_Eeprom_4K) ? 0x80 : 0xC0;
            }
            if ((Command[1] & 3) > 2)
            {
                Command[5] = 0x00;
            }
        }
        else
        {
            Command[3] = 0x00;
            Command[4] = g_System->m_SaveUsing == SaveChip_Eeprom_4K ? 0x80 : 0xC0;
            Command[5] = 0x00;
        }
        break;
    case 4: // Read from EEPROM
        if (Command[0] != 2 && g_DebugSettings.haveDebugger)
        {
            ProcessingError(Command);
        }
        if (Command[1] != 8 && g_DebugSettings.haveDebugger)
        {
            ProcessingError(Command);
        }
        ReadFrom(&Command[4], Command[3]);
        break;
    case 5: // Write to EEPROM
        if (Command[0] != 10 && g_DebugSettings.haveDebugger)
        {
            ProcessingError(Command);
        }
        if (Command[1] != 1 && g_DebugSettings.haveDebugger)
        {
            ProcessingError(Command);
        }
        WriteTo(&Command[4], Command[3]);
        break;
    case 6: // RTC status query
        Command[3] = 0x00;
        Command[4] = 0x10;
        Command[5] = 0x00;
        break;
    case 7: // Read RTC block
        switch (Command[3])
        {
        case 0: // Block number
            Command[4] = 0x00;
            Command[5] = 0x02;
            Command[12] = 0x00;
            break;
        case 1:
            // Read block, Command[2], unimplemented
            break;
        case 2: // Set RTC time
            time(&curtime_time);
            memcpy(&curtime, localtime(&curtime_time), sizeof(curtime));
            Command[4] = byte2bcd(curtime.tm_sec);
            Command[5] = byte2bcd(curtime.tm_min);
            Command[6] = 0x80 + byte2bcd(curtime.tm_hour);
            Command[7] = byte2bcd(curtime.tm_mday);
            Command[8] = byte2bcd(curtime.tm_wday);
            Command[9] = byte2bcd(curtime.tm_mon + 1);
            Command[10] = byte2bcd(curtime.tm_year);
            Command[11] = byte2bcd(curtime.tm_year / 100);
            Command[12] = 0x00; // Status
            break;
        }
        break;
    case 8:
        // Write RTC, unimplemented
        if (g_DebugSettings.showPifRamErrors)
        {
            g_Notify->DisplayError("Write RTC, unimplemented");
        }
        break;
    default:
        if (g_DebugSettings.showPifRamErrors)
        {
            g_Notify->DisplayError(stdstr_f("Unknown EepromCommand %d", Command[2]).c_str());
        }
    }
}

CPath CEeprom::SaveFilePath()
{
    CPath FileName(g_Settings->LoadStringVal(Directory_NativeSave).c_str(), stdstr_f("%s.eep", g_Settings->LoadStringVal(Game_GameName).c_str()).c_str());
    if (g_Settings->LoadBool(Setting_UniqueSaveDir))
    {
        FileName.AppendDirectory(g_Settings->LoadStringVal(Game_UniqueSaveDir).c_str());
    }
#ifdef _WIN32
    FileName.NormalizePath(CPath(CPath::MODULE_DIRECTORY));
#endif
    return FileName;
}

bool CEeprom::ReadSaveFile(std::vector<uint8_t> & Data)
{
    Data.clear();
    CPath FileName = SaveFilePath();
    if (!FileName.Exists())
    {
        return false;
    }
    CFile File;
    if (!File.Open(FileName, CFileBase::modeRead))
    {
        return false;
    }
    uint32_t Length = File.GetLength();
    if (Length > EepromSize)
    {
        Length = EepromSize;
    }
    Data.resize(Length);
    File.SeekToBegin();
    if (Length > 0 && File.Read(Data.data(), Length) != Length)
    {
        Data.clear();
        return false;
    }
    return true;
}

void CEeprom::SetNetplayImagePending(WaitForImageFn Wait, void * Context)
{
    m_WaitForImage = Wait;
    m_WaitContext = Context;
}

void CEeprom::SetNetplayImage(const std::vector<uint8_t> * Image)
{
    m_WaitForImage = nullptr;
    m_WaitContext = nullptr;
    m_HasNetplayImage = Image != nullptr;
    m_NetplayImage.clear();
    if (Image != nullptr)
    {
        m_NetplayImage = *Image;
    }
}

void CEeprom::LoadMemoryImage()
{
    if (m_MemoryLoaded)
    {
        return;
    }
    m_MemoryLoaded = true;
    if (m_WaitForImage != nullptr)
    {
        m_WaitForImage(m_WaitContext); // netplay joiner: the host's save is on its way
    }
    // Netplay: the host's frozen save; the .eep file is never opened
    std::vector<uint8_t> Image;
    if (m_HasNetplayImage)
    {
        Image = m_NetplayImage;
    }
    else
    {
        ReadSaveFile(Image); // no save yet: a blank chip
    }
    memset(m_EEPROM, 0xFF, sizeof(m_EEPROM));
    if (!Image.empty())
    {
        memcpy(m_EEPROM, Image.data(), Image.size() < sizeof(m_EEPROM) ? Image.size() : sizeof(m_EEPROM));
    }
}

void CEeprom::SaveRollbackState(CStateWriter & State)
{
    if (m_RollbackMode)
    {
        LoadMemoryImage();
        State.Write(m_EEPROM, sizeof(m_EEPROM));
    }
}

void CEeprom::LoadRollbackState(CStateReader & State)
{
    if (m_RollbackMode)
    {
        LoadMemoryImage();
        State.Read(m_EEPROM, sizeof(m_EEPROM));
    }
}

void CEeprom::LoadEeprom()
{
    memset(m_EEPROM, 0xFF, sizeof(m_EEPROM));

    CPath FileName = SaveFilePath();

    if (!FileName.DirectoryExists())
    {
        FileName.DirectoryCreate();
    }

    if (!m_File.Open(FileName, (m_ReadOnly ? CFileBase::modeRead : CFileBase::modeReadWrite) | CFileBase::modeNoTruncate | CFileBase::modeCreate))
    {
#ifdef _WIN32
        WriteTrace(TraceN64System, TraceError, "Failed to open (%s), ReadOnly = %d, LastError = %X", (const char *)FileName, m_ReadOnly, GetLastError());
#else
        WriteTrace(TraceN64System, TraceError, "Failed to open (%s), ReadOnly = %d", (const char *)FileName, m_ReadOnly);
#endif
        g_Notify->DisplayError(GS(MSG_FAIL_OPEN_EEPROM));
        return;
    }
    m_File.SeekToBegin();
    m_File.Read(m_EEPROM, sizeof(m_EEPROM));
}

void CEeprom::ReadFrom(uint8_t * Buffer, int32_t line)
{
    int32_t i;

    if (m_RollbackMode)
    {
        LoadMemoryImage();
    }
    else if (!m_File.IsOpen())
    {
        LoadEeprom();
    }

    for (i = 0; i < 8; i++)
    {
        Buffer[i] = m_EEPROM[line * 8 + i];
    }
}

void CEeprom::WriteTo(uint8_t * Buffer, int32_t line)
{
    int32_t i;

    if (m_RollbackMode)
    {
        LoadMemoryImage();
    }
    else if (!m_File.IsOpen())
    {
        LoadEeprom();
    }
    for (i = 0; i < 8; i++)
    {
        m_EEPROM[line * 8 + i] = Buffer[i];
    }
    if (!m_ReadOnly && !m_RollbackMode)
    {
        m_File.Seek(line * 8, CFile::begin);
        m_File.Write(Buffer, 8);
    }
}

void CEeprom::ProcessingError(uint8_t * /*Command*/)
{
    if (g_DebugSettings.showPifRamErrors)
    {
        g_Notify->DisplayError("What am I meant to do with this EEPROM command?");
    }
}
