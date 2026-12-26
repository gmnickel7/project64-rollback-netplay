#pragma once
#include <Common/path.h>
#include <Project64-core/N64System/Rollback/StateStream.h>
#include <Project64-core/Settings/DebugSettings.h>
#include <vector>

class CEeprom
{
public:
    CEeprom(bool ReadOnly);
    ~CEeprom();

    void EepromCommand(uint8_t * Command);

    // Rollback and netplay, as in CFlashRam: while rollback is in use the chip
    // lives in memory (read from the .eep file once, never written back), and
    // its contents are part of every snapshot.
    void SaveRollbackState(CStateWriter & State);
    void LoadRollbackState(CStateReader & State);
    static void SetRollbackMode(bool Enabled)
    {
        m_RollbackMode = Enabled;
    }
    // Netplay: everyone runs from the host's save, frozen when the game
    // starts (an empty image is a blank chip). nullptr clears it.
    static void SetNetplayImage(const std::vector<uint8_t> * Image);
    // Joiner: the host's save is still on its way. The first use of the chip
    // calls Wait, which must call SetNetplayImage before it returns.
    typedef void (*WaitForImageFn)(void * Context);
    static void SetNetplayImagePending(WaitForImageFn Wait, void * Context);
    // Reads this game's .eep file without creating or changing it. False and
    // an empty Data when there is no save yet.
    static bool ReadSaveFile(std::vector<uint8_t> & Data);
    enum
    {
        EepromSize = 0x800, // 16 kbit
    };

private:
    CEeprom(void);
    CEeprom(const CEeprom &);
    CEeprom & operator=(const CEeprom &);

    void ProcessingError(uint8_t * Command);
    void LoadEeprom();
    void LoadMemoryImage();
    static CPath SaveFilePath();
    void ReadFrom(uint8_t * Buffer, int32_t line);
    void WriteTo(uint8_t * Buffer, int32_t line);

    static bool m_RollbackMode;
    static bool m_HasNetplayImage;
    static WaitForImageFn m_WaitForImage;
    static void * m_WaitContext;
    static std::vector<uint8_t> m_NetplayImage;
    uint8_t m_EEPROM[EepromSize];
    bool m_MemoryLoaded; // rollback mode: m_EEPROM holds the save
    bool m_ReadOnly;
    CFile m_File;
};
