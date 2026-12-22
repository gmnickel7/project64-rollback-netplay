// Built without the precompiled header (see the project file), so the same
// file compiles into the server and the tests with nothing else around it.
#include "NetplayNameFilter.h"

#include <stddef.h>
#include <stdint.h>
#include <vector>

namespace
{
// One listed word. Words are stored squeezed (each run of the same letter
// once), as a hash; Doubles has bit n set when letter group n of the word is
// a doubled letter, which the name then has to double as well. Without that
// a word with a double "o" would also block every name with a single one.
// Exceptions are hashed as typed (lower-case, not squeezed), Doubles is 0.
struct Entry
{
    uint64_t Hash;
    uint16_t Doubles;
    uint8_t Kind;
};

enum
{
    Kind_Anywhere = 0,  // tier A
    Kind_WholeWord = 1, // tier B
    Kind_Exception = 2,
    MaxGroups = 16,   // bits in Entry::Doubles: no listed word has more letter groups
    MaxNameLength = 64, // far above any nickname; keeps the work small for junk input
    MaxOnesTriedFreely = 5,
};

// The table is written by Tools/make_name_filter.py from the readable master
// list, which is kept in the private project files and never in the
// repository. Do not edit it by hand; sorted by hash.
// BEGIN GENERATED TABLE (Tools/make_name_filter.py)
// 44 words blocked anywhere, 59 blocked as a whole word, 13 exceptions.
const Entry g_Table[] = {
    {0x00C8DFA7CD9E6DA3ULL, 0x0004, 1},
    {0x09C5D9417B634C0FULL, 0x0000, 1},
    {0x0ADAE04AA274E03DULL, 0x0000, 0},
    {0x0B5517F8ADF612C2ULL, 0x0000, 2},
    {0x0B5C49774689DF61ULL, 0x0000, 1},
    {0x0B62F7F8AE0219BEULL, 0x0000, 2},
    {0x0F1C2159313632BAULL, 0x0000, 1},
    {0x0FD0FD4C4F685EDCULL, 0x0000, 1},
    {0x1014F22AFEDF3B95ULL, 0x0000, 1},
    {0x103E4CEF09018BEBULL, 0x0080, 0},
    {0x1244843BA58C590EULL, 0x0004, 0},
    {0x13573D1D35A3C8F9ULL, 0x0000, 1},
    {0x1372351D35BA8319ULL, 0x0000, 1},
    {0x1E007F6A5291F686ULL, 0x0000, 1},
    {0x1E21BF71532E132AULL, 0x0000, 1},
    {0x1EE1A2F27291ED58ULL, 0x0000, 2},
    {0x20AF8D40B715F244ULL, 0x0002, 1},
    {0x23E55892BF70B3FBULL, 0x0000, 0},
    {0x26526DF2AC431269ULL, 0x0004, 0},
    {0x26DC125220A063EBULL, 0x0000, 1},
    {0x31BE3FA2E3A0814CULL, 0x0100, 0},
    {0x33BE4CE7B8712FE1ULL, 0x0002, 0},
    {0x3458B4E17F1D59E4ULL, 0x0000, 1},
    {0x3639C58D6328B7A6ULL, 0x0000, 0},
    {0x3639C58D6328B7A6ULL, 0x0004, 0},
    {0x37AA6C8F9921C2C3ULL, 0x0000, 2},
    {0x37BB461FEEAD8466ULL, 0x0000, 0},
    {0x39029DBF509368B0ULL, 0x0000, 2},
    {0x3C7C9D64ACBEA0B5ULL, 0x0002, 1},
    {0x3EA80182E8A6A75DULL, 0x0000, 1},
    {0x44EC268D6ABD8983ULL, 0x0000, 0},
    {0x476CDE59A102899FULL, 0x0000, 0},
    {0x483B2E4B5CECAF04ULL, 0x0000, 0},
    {0x48434F77691CC205ULL, 0x0000, 1},
    {0x48435877691CD150ULL, 0x0000, 1},
    {0x487D17AAEE58E35DULL, 0x0000, 1},
    {0x4BDE4571C80B7E33ULL, 0x0004, 0},
    {0x4C95FBA56FF07CD0ULL, 0x0000, 1},
    {0x4EEF50BA0840B38CULL, 0x0004, 0},
    {0x5228511072F9E11AULL, 0x0000, 2},
    {0x55E0C9415E34A0F0ULL, 0x0000, 0},
    {0x58E4FEA3B7D70E51ULL, 0x0000, 0},
    {0x5A32AD777371B2B5ULL, 0x0000, 1},
    {0x5D0CFDBDB009C89AULL, 0x0000, 1},
    {0x641D70C2BE24E683ULL, 0x0004, 0},
    {0x653E5E10DE5CD32EULL, 0x0000, 0},
    {0x6A3B60542BC345B1ULL, 0x0000, 1},
    {0x76D21A985D38DE78ULL, 0x0000, 0},
    {0x773DDEAAEA4F2B9BULL, 0x0004, 0},
    {0x7AE52E5A81FFEDA2ULL, 0x0000, 1},
    {0x86181C0FB316DBDBULL, 0x0000, 1},
    {0x8D0C7FAA4E3A5FB8ULL, 0x0004, 0},
    {0x8D197FAA4E44EA14ULL, 0x0004, 0},
    {0x8D2E83AA4E574CEAULL, 0x0000, 0},
    {0x8D2E83AA4E574CEAULL, 0x0004, 0},
    {0x946327F35E9A056BULL, 0x0000, 2},
    {0x9590E4B0DA7A1E27ULL, 0x0000, 0},
    {0x960CA7D4E526017CULL, 0x0000, 1},
    {0x975E7A9133771018ULL, 0x0000, 0},
    {0x9AEA0D7706E4FADFULL, 0x0002, 1},
    {0x9B17349482F276A5ULL, 0x0000, 1},
    {0x9E9BDFFA65FAA75AULL, 0x0000, 1},
    {0x9F118FC5C2129EBBULL, 0x0000, 0},
    {0x9F37E4833D6AB36CULL, 0x0000, 0},
    {0x9FE9D5ACE3CD56B9ULL, 0x0000, 1},
    {0x9FE9DBACE3CD60EBULL, 0x0000, 1},
    {0xA320CBBE6960DD6EULL, 0x0000, 0},
    {0xAA3DC24A8059568EULL, 0x0000, 0},
    {0xAAF9667BB4EB9E05ULL, 0x0000, 0},
    {0xABD01F7C4D522611ULL, 0x0002, 1},
    {0xAC05FB566947E2E7ULL, 0x0000, 1},
    {0xB00D140EEE38BB2EULL, 0x0040, 0},
    {0xB5CF87F92A32C672ULL, 0x0000, 1},
    {0xB5F2F953C61BC530ULL, 0x0000, 1},
    {0xB61B35E1C8908C22ULL, 0x0004, 1},
    {0xB6DBD920C3E8579AULL, 0x0000, 1},
    {0xB9A0C18DB587BF55ULL, 0x0004, 0},
    {0xBECCED89BFF67D2BULL, 0x0000, 2},
    {0xBF5EB4771C0E8F84ULL, 0x0002, 1},
    {0xC3EFF110F44313E6ULL, 0x0000, 2},
    {0xC593AAA24BED4D1EULL, 0x0000, 1},
    {0xC5B57CBA4AD267B8ULL, 0x0000, 1},
    {0xC5B586BA4AD278B6ULL, 0x0004, 0},
    {0xC5B587BA4AD27A69ULL, 0x0000, 1},
    {0xC5C29EBA4ADD2BDAULL, 0x0000, 1},
    {0xC5C29EBA4ADD2BDAULL, 0x0000, 2},
    {0xC5C29EBA4ADD2BDAULL, 0x0004, 0},
    {0xC5E496BA4AFA04A8ULL, 0x0004, 0},
    {0xC5F89EBA4B0ABB4AULL, 0x0004, 0},
    {0xC5F8A4BA4B0AC57CULL, 0x0004, 0},
    {0xC62BE1771F617011ULL, 0x0000, 1},
    {0xCABFE3E47164C0D5ULL, 0x0000, 0},
    {0xCBCCB1833951CA4DULL, 0x0000, 1},
    {0xD3658A62F754FB52ULL, 0x0000, 0},
    {0xD37CD9903666800CULL, 0x0000, 0},
    {0xD53D15E79191C159ULL, 0x0004, 1},
    {0xD78101ACDC1EC702ULL, 0x0004, 0},
    {0xD7AFD5ACDC45ED00ULL, 0x0000, 1},
    {0xD7AFD5ACDC45ED00ULL, 0x0004, 0},
    {0xD7AFE7ACDC460B96ULL, 0x0000, 1},
    {0xD8662E7729F62F58ULL, 0x0002, 1},
    {0xDD3ECF59A5788178ULL, 0x0000, 1},
    {0xE2FF738E9F184B8BULL, 0x0000, 1},
    {0xE3B5B3D5B48803C1ULL, 0x0000, 0},
    {0xE7227DE79BDE6E82ULL, 0x0000, 1},
    {0xE74075E79BF75E79ULL, 0x0000, 1},
    {0xE88D627C5AAB3A5EULL, 0x0004, 1},
    {0xE89B5B7C5AB76BD5ULL, 0x0004, 1},
    {0xEA847E7734727900ULL, 0x0000, 1},
    {0xED0F8D09DB78B09FULL, 0x0000, 2},
    {0xEEC49BA7C3374D17ULL, 0x0008, 0},
    {0xEF97D010B725F1C6ULL, 0x0008, 0},
    {0xEFD5CD2EEF9B79D7ULL, 0x0020, 0},
    {0xF19C578E1E845E69ULL, 0x0000, 1},
    {0xF1D356AD4FD73E78ULL, 0x0000, 1},
    {0xF418CFC978460238ULL, 0x0000, 1},
    {0xF46F9D391B936716ULL, 0x0000, 2},
    {0xF7681A4E25ABEB12ULL, 0x0004, 1},
    {0xF7FCCB04074F609FULL, 0x0000, 2},
    {0xFAFA93C96B4DA909ULL, 0x0000, 1},
    {0xFAFA93C96B4DA909ULL, 0x0008, 1},
    {0xFB157AC96B644646ULL, 0x0000, 1},
    {0xFD29FCDB6084F42BULL, 0x0000, 0},
};
// END GENERATED TABLE

const size_t g_TableCount = sizeof(g_Table) / sizeof(g_Table[0]);

// 64-bit FNV-1a, started from a fixed prefix ("np-name/1:") so the values are
// of no use as a general word hash. Kept in step with the tool.
const uint64_t FnvPrime = 0x100000001B3ULL;

uint64_t HashStart()
{
    uint64_t h = 0xCBF29CE484222325ULL;
    const char * Prefix = "np-name/1:";
    for (const char * p = Prefix; *p != 0; p++)
    {
        h = (h ^ (uint8_t)*p) * FnvPrime;
    }
    return h;
}

inline uint64_t HashAdd(uint64_t h, char c)
{
    return (h ^ (uint8_t)c) * FnvPrime;
}

// First table entry with this hash, or g_TableCount
size_t FindFirst(uint64_t Hash)
{
    size_t Low = 0, High = g_TableCount;
    while (Low < High)
    {
        size_t Mid = Low + (High - Low) / 2;
        if (g_Table[Mid].Hash < Hash)
        {
            Low = Mid + 1;
        }
        else
        {
            High = Mid;
        }
    }
    return (Low < g_TableCount && g_Table[Low].Hash == Hash) ? Low : g_TableCount;
}

inline bool IsUpper(char c)
{
    return c >= 'A' && c <= 'Z';
}
inline bool IsLower(char c)
{
    return c >= 'a' && c <= 'z';
}
inline bool IsDigit(char c)
{
    return c >= '0' && c <= '9';
}
inline char Lower(char c)
{
    return IsUpper(c) ? (char)(c - 'A' + 'a') : c;
}

// One character of a plain form of the name: a lower-case letter, or 0 for
// a break that no word can run across.
struct Sym
{
    char Letter;
    bool CamelStart; // a capital that starts a word (PlayerOne: the O)
    bool CaseStart;  // the case changed here (WORDplayer: the p; playerWORD: the W)
};
typedef std::vector<Sym> Form;

struct Run
{
    char Letter;
    uint8_t Count;
};

// Squeezes a piece into its letter groups. Also undoes the sound-alike
// spellings when asked: ph reads as f, ck as k, and a z at the very end as s.
void MakeRuns(const Form & F, size_t Begin, size_t End, bool SoundAlike, std::vector<Run> & Runs)
{
    Runs.clear();
    for (size_t i = Begin; i < End; i++)
    {
        char c = F[i].Letter;
        if (SoundAlike)
        {
            if (c == 'p' && i + 1 < End && F[i + 1].Letter == 'h')
            {
                c = 'f';
                i++;
            }
            else if (c == 'c' && i + 1 < End && F[i + 1].Letter == 'k')
            {
                continue;
            }
            else if (c == 'z' && i + 1 == End)
            {
                c = 's';
            }
        }
        if (!Runs.empty() && Runs.back().Letter == c)
        {
            if (Runs.back().Count < 255)
            {
                Runs.back().Count++;
            }
        }
        else
        {
            Run r = {c, 1};
            Runs.push_back(r);
        }
    }
}

// Tier A: is a listed word anywhere inside these letter groups? A group may
// be longer than the word asks for (stretched spelling), never shorter.
bool HasWordAnywhere(const std::vector<Run> & Runs)
{
    for (size_t Start = 0; Start < Runs.size(); Start++)
    {
        uint64_t h = HashStart();
        for (size_t Len = 1; Len <= (size_t)MaxGroups && Start + Len <= Runs.size(); Len++)
        {
            h = HashAdd(h, Runs[Start + Len - 1].Letter);
            for (size_t e = FindFirst(h); e < g_TableCount && g_Table[e].Hash == h; e++)
            {
                if (g_Table[e].Kind != Kind_Anywhere)
                {
                    continue;
                }
                bool Fits = true;
                for (size_t k = 0; k < Len && Fits; k++)
                {
                    if ((g_Table[e].Doubles >> k) & 1)
                    {
                        Fits = Runs[Start + k].Count >= 2;
                    }
                }
                if (Fits)
                {
                    return true;
                }
            }
        }
    }
    return false;
}

// Tier B: are these letter groups, as a whole, a listed word? Stricter than
// tier A about repeats, because these are short words with ordinary
// neighbours (a common first name is one of them with a doubled vowel): a
// group must have the word's own count, or be stretched to three or more.
bool IsWholeWord(const std::vector<Run> & Runs)
{
    if (Runs.empty() || Runs.size() > (size_t)MaxGroups)
    {
        return false;
    }
    uint64_t h = HashStart();
    for (size_t i = 0; i < Runs.size(); i++)
    {
        h = HashAdd(h, Runs[i].Letter);
    }
    for (size_t e = FindFirst(h); e < g_TableCount && g_Table[e].Hash == h; e++)
    {
        if (g_Table[e].Kind != Kind_WholeWord)
        {
            continue;
        }
        bool Fits = true;
        for (size_t k = 0; k < Runs.size() && Fits; k++)
        {
            unsigned Wanted = ((g_Table[e].Doubles >> k) & 1) ? 2 : 1;
            Fits = Runs[k].Count == Wanted || Runs[k].Count >= 3;
        }
        if (Fits)
        {
            return true;
        }
    }
    return false;
}

bool PieceIsWholeWord(const Form & F, size_t Begin, size_t End, std::vector<Run> & Runs)
{
    if (Begin >= End)
    {
        return false;
    }
    MakeRuns(F, Begin, End, false, Runs);
    if (IsWholeWord(Runs))
    {
        return true;
    }
    MakeRuns(F, Begin, End, true, Runs);
    return IsWholeWord(Runs);
}

// Looks one plain form over. Breaks split it into stretches; tier A is
// searched inside each stretch, tier B is tried on each stretch and on its
// pieces set off by capitals (two ways of cutting, so both WordPlayer and
// WORDplayer come apart at the right place).
bool FormHasSlur(const Form & F, bool SearchAnywhere)
{
    std::vector<Run> Runs;
    size_t Begin = 0;
    while (Begin < F.size())
    {
        if (F[Begin].Letter == 0)
        {
            Begin++;
            continue;
        }
        size_t End = Begin;
        while (End < F.size() && F[End].Letter != 0)
        {
            End++;
        }
        if (SearchAnywhere)
        {
            MakeRuns(F, Begin, End, false, Runs);
            if (HasWordAnywhere(Runs))
            {
                return true;
            }
            MakeRuns(F, Begin, End, true, Runs);
            if (HasWordAnywhere(Runs))
            {
                return true;
            }
        }
        if (PieceIsWholeWord(F, Begin, End, Runs))
        {
            return true;
        }
        for (int Way = 0; Way < 2; Way++)
        {
            size_t PieceBegin = Begin;
            for (size_t i = Begin + 1; i <= End; i++)
            {
                if (i == End || (Way == 0 ? F[i].CamelStart : F[i].CaseStart))
                {
                    // The whole stretch was tried above
                    if ((PieceBegin != Begin || i != End) && PieceIsWholeWord(F, PieceBegin, i, Runs))
                    {
                        return true;
                    }
                    PieceBegin = i;
                }
            }
        }
        Begin = End;
    }
    return false;
}

// Digits read as letters. 2 and 6 stand for no letter and count as a break.
char LeetLetter(char Digit, bool OneIsL)
{
    switch (Digit)
    {
    case '0': return 'o';
    case '1': return OneIsL ? 'l' : 'i';
    case '3': return 'e';
    case '4': return 'a';
    case '5': return 's';
    case '7': return 't';
    case '8': return 'b';
    case '9': return 'g';
    }
    return 0;
}

struct Typed
{
    char Char;       // as typed; anything but a letter or digit is a break
    bool CamelStart; // see Sym
    bool CaseStart;
    bool Excepted;   // inside an exception word: reads as a break
};

// Exceptions are compared with the name as typed: only capitals are
// ignored, so a stretched or leetspeak spelling never qualifies.
bool IsExceptionWord(const std::vector<Typed> & Name, size_t Begin, size_t End)
{
    if (End - Begin < 3)
    {
        return false;
    }
    uint64_t h = HashStart();
    for (size_t i = Begin; i < End; i++)
    {
        h = HashAdd(h, Lower(Name[i].Char));
    }
    for (size_t e = FindFirst(h); e < g_TableCount && g_Table[e].Hash == h; e++)
    {
        if (g_Table[e].Kind == Kind_Exception)
        {
            return true;
        }
    }
    return false;
}

// Marks the exception words: the letters between digits, and their pieces
// set off by a capital letter.
void MarkExceptions(std::vector<Typed> & Name)
{
    size_t Begin = 0;
    while (Begin < Name.size())
    {
        if (!IsUpper(Name[Begin].Char) && !IsLower(Name[Begin].Char))
        {
            Begin++;
            continue;
        }
        size_t End = Begin;
        while (End < Name.size() && (IsUpper(Name[End].Char) || IsLower(Name[End].Char)))
        {
            End++;
        }
        if (IsExceptionWord(Name, Begin, End))
        {
            for (size_t i = Begin; i < End; i++)
            {
                Name[i].Excepted = true;
            }
        }
        else
        {
            size_t PieceBegin = Begin;
            for (size_t i = Begin + 1; i <= End; i++)
            {
                if (i == End || Name[i].CamelStart)
                {
                    if (IsExceptionWord(Name, PieceBegin, i))
                    {
                        for (size_t k = PieceBegin; k < i; k++)
                        {
                            Name[k].Excepted = true;
                        }
                    }
                    PieceBegin = i;
                }
            }
        }
        Begin = End;
    }
}

enum DigitMode
{
    Digits_Leet,    // read as letters
    Digits_Removed, // dropped, the letters around them join up
    Digits_Break,   // split the name
};

// Builds one plain form. OnesAsL: bit n set reads the n-th "1" of the name
// as l instead of i. TailBreaks: that many digits at the very end are a
// plain number after the name (Word123) and count as breaks even in the
// leetspeak reading.
void MakeForm(const std::vector<Typed> & Name, DigitMode Mode, uint32_t OnesAsL, size_t TailBreaks, Form & F)
{
    F.clear();
    size_t OneIndex = 0;
    for (size_t i = 0; i < Name.size(); i++)
    {
        const Typed & t = Name[i];
        Sym s = {0, false, false};
        if (t.Excepted)
        {
            // stays a break
        }
        else if (IsDigit(t.Char))
        {
            bool OneIsL = false;
            if (t.Char == '1')
            {
                OneIsL = OneIndex < 32 && ((OnesAsL >> OneIndex) & 1) != 0;
                OneIndex++;
            }
            if (Mode == Digits_Removed)
            {
                continue;
            }
            if (Mode == Digits_Leet && i + TailBreaks < Name.size())
            {
                s.Letter = LeetLetter(t.Char, OneIsL);
            }
        }
        else if (IsUpper(t.Char) || IsLower(t.Char))
        {
            // A capital right after a digit starts a word in every reading
            bool AfterDigit = IsUpper(t.Char) && i > 0 && IsDigit(Name[i - 1].Char);
            s.Letter = Lower(t.Char);
            s.CamelStart = t.CamelStart || AfterDigit;
            s.CaseStart = t.CaseStart || AfterDigit;
        }
        F.push_back(s);
    }
}

bool HasSlur(const std::string & Nickname)
{
    size_t Length = Nickname.size() < (size_t)MaxNameLength ? Nickname.size() : (size_t)MaxNameLength;
    std::vector<Typed> Name(Length);
    size_t Ones = 0, TailDigits = 0;
    bool AnyDigit = false;
    for (size_t i = 0; i < Length; i++)
    {
        char c = Nickname[i];
        Typed t = {c, false, false, false};
        if (IsUpper(c) && i > 0)
        {
            char Prev = Nickname[i - 1];
            bool NextIsLower = i + 1 < Length && IsLower(Nickname[i + 1]);
            t.CamelStart = IsLower(Prev) || (IsUpper(Prev) && NextIsLower);
            t.CaseStart = IsLower(Prev);
        }
        else if (IsLower(c) && i > 0)
        {
            // Two or more capitals before it; one is just a capitalised word
            t.CaseStart = i > 1 && IsUpper(Nickname[i - 1]) && IsUpper(Nickname[i - 2]);
        }
        if (c == '1')
        {
            Ones++;
        }
        TailDigits = IsDigit(c) ? TailDigits + 1 : 0;
        AnyDigit = AnyDigit || IsDigit(c);
        Name[i] = t;
    }
    MarkExceptions(Name);

    Form F;
    MakeForm(Name, Digits_Removed, 0, 0, F);
    if (FormHasSlur(F, true))
    {
        return true;
    }
    if (!AnyDigit)
    {
        // No digits: every other form is the same as this one
        return false;
    }
    MakeForm(Name, Digits_Break, 0, 0, F);
    if (FormHasSlur(F, false))
    {
        return true;
    }

    // Both readings of 1. With a few of them every mix is tried; with many,
    // only all-i and all-l, which keeps the work bounded.
    uint32_t Readings = Ones <= (size_t)MaxOnesTriedFreely ? (1u << Ones) : 2;
    for (uint32_t r = 0; r < Readings; r++)
    {
        uint32_t OnesAsL = Ones <= (size_t)MaxOnesTriedFreely ? r : (r == 0 ? 0 : 0xFFFFFFFFu);
        for (size_t Tail = 0; Tail <= TailDigits; Tail++)
        {
            MakeForm(Name, Digits_Leet, OnesAsL, Tail, F);
            // Words anywhere only need the full reading: a shorter one has
            // the same letters, less the tail
            if (FormHasSlur(F, Tail == 0))
            {
                return true;
            }
        }
    }
    return false;
}
} // namespace

namespace NetplayNameFilter
{
Result Check(const std::string & Nickname)
{
    // Only the exact name in capitals: that is how the game labels computer
    // players. Cpu, cpu, CPU2 and CPUKiller are allowed.
    if (Nickname == "CPU")
    {
        return Name_Cpu;
    }
    return HasSlur(Nickname) ? Name_Slur : Name_Ok;
}

const char * Message(Result r)
{
    switch (r)
    {
    case Name_Slur: return "Blocked: restricted name. Nicknames can't contain slurs. Please pick a different nickname.";
    case Name_Cpu: return "Blocked: restricted name. \"CPU\" is reserved for computer players. Please pick a different nickname.";
    case Name_Ok: break;
    }
    return "";
}
} // namespace NetplayNameFilter
