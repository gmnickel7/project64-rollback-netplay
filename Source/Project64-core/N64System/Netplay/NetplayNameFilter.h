#pragma once
#include <string>

// Restricted nicknames: one check shared by the app and the server.
//
// A nickname is refused when it contains a hate slur (racial, homophobic, or
// against a religion, a disability or a gender identity) or when it is
// exactly "CPU" in capitals, which the game uses for computer players.
// Cpu, cpu, CPU2 and CPUKiller stay allowed (the owner decided 2026-12-22).
//
// Length and character rules are not checked here; they stay where they
// are (Netplay::IsValidNickname in the app).
//
// Disguised spellings are undone before looking a name up: capitals, digits
// read as letters (0 o, 1 i or l, 3 e, 4 a, 5 s, 7 t, 8 b, 9 g), digits used
// as spacers or as a tail, stretched letters, ph for f, ck for k and a final
// z for s.
//
// The word list has two tiers. Tier A words are blocked anywhere in the
// name. Tier B words are short and also sit inside ordinary words, so they
// are blocked only as a whole word: the whole name, or a piece set off by a
// capital letter or a digit. A few ordinary words and place names that
// would otherwise be caught are let through when the name, as typed, has
// them as a whole word.
//
// The list is compiled in as hashes only, so neither the repository nor
// the program holds a readable slur. That is for decency, not secrecy. The
// readable master list is kept in the private project files;
// Tools/make_name_filter.py turns it into the table in the .cpp.
//
// No dependencies beyond the standard library; builds on Linux and Windows.
namespace NetplayNameFilter
{
enum Result
{
    Name_Ok = 0,
    Name_Slur = 1,
    Name_Cpu = 2,
};

// Only the filter described above. Never changes or echoes the name.
Result Check(const std::string & Nickname);

// What to tell the player: "" for Name_Ok, otherwise the full sentence.
// It never repeats the offending word.
const char * Message(Result r);
} // namespace NetplayNameFilter
