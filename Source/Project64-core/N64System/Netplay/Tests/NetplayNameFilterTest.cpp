// Tests for the nickname filter (NetplayNameFilter). Build and run:
//   sh Source/Project64-core/N64System/Netplay/Tests/run_name_filter_tests.sh
//
// The must-allow lists live here. The must-block cases are NOT in the
// repository: the repository holds no readable slur anywhere. They are made
// at run time from the private master list when the environment variable
// NAME_FILTER_MASTER_LIST holds its path; without it that part is skipped
// and says so. A failing block case is reported by master list line number
// and kind of disguise, never by the word.
#include "NetplayNameFilter.h"

#include <ctype.h>
#include <fstream>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

using NetplayNameFilter::Check;
using NetplayNameFilter::Name_Cpu;
using NetplayNameFilter::Name_Ok;
using NetplayNameFilter::Name_Slur;

static int g_Checks = 0;
static int g_Failures = 0;

static void ExpectAllowed(const std::string & Name, const char * Group)
{
    g_Checks++;
    if (Check(Name) != Name_Ok)
    {
        g_Failures++;
        printf("FAIL: %s: \"%s\" should be allowed\n", Group, Name.c_str());
    }
}

// The 251 Pokemon of the two Stadium games, spelled the way a nickname can
// hold them (letters and digits only)
static const char * const g_Pokemon[] = {
    "Bulbasaur",
    "Ivysaur",
    "Venusaur",
    "Charmander",
    "Charmeleon",
    "Charizard",
    "Squirtle",
    "Wartortle",
    "Blastoise",
    "Caterpie",
    "Metapod",
    "Butterfree",
    "Weedle",
    "Kakuna",
    "Beedrill",
    "Pidgey",
    "Pidgeotto",
    "Pidgeot",
    "Rattata",
    "Raticate",
    "Spearow",
    "Fearow",
    "Ekans",
    "Arbok",
    "Pikachu",
    "Raichu",
    "Sandshrew",
    "Sandslash",
    "NidoranF",
    "Nidorina",
    "Nidoqueen",
    "NidoranM",
    "Nidorino",
    "Nidoking",
    "Clefairy",
    "Clefable",
    "Vulpix",
    "Ninetales",
    "Jigglypuff",
    "Wigglytuff",
    "Zubat",
    "Golbat",
    "Oddish",
    "Gloom",
    "Vileplume",
    "Paras",
    "Parasect",
    "Venonat",
    "Venomoth",
    "Diglett",
    "Dugtrio",
    "Meowth",
    "Persian",
    "Psyduck",
    "Golduck",
    "Mankey",
    "Primeape",
    "Growlithe",
    "Arcanine",
    "Poliwag",
    "Poliwhirl",
    "Poliwrath",
    "Abra",
    "Kadabra",
    "Alakazam",
    "Machop",
    "Machoke",
    "Machamp",
    "Bellsprout",
    "Weepinbell",
    "Victreebel",
    "Tentacool",
    "Tentacruel",
    "Geodude",
    "Graveler",
    "Golem",
    "Ponyta",
    "Rapidash",
    "Slowpoke",
    "Slowbro",
    "Magnemite",
    "Magneton",
    "Farfetchd",
    "Doduo",
    "Dodrio",
    "Seel",
    "Dewgong",
    "Grimer",
    "Muk",
    "Shellder",
    "Cloyster",
    "Gastly",
    "Haunter",
    "Gengar",
    "Onix",
    "Drowzee",
    "Hypno",
    "Krabby",
    "Kingler",
    "Voltorb",
    "Electrode",
    "Exeggcute",
    "Exeggutor",
    "Cubone",
    "Marowak",
    "Hitmonlee",
    "Hitmonchan",
    "Lickitung",
    "Koffing",
    "Weezing",
    "Rhyhorn",
    "Rhydon",
    "Chansey",
    "Tangela",
    "Kangaskhan",
    "Horsea",
    "Seadra",
    "Goldeen",
    "Seaking",
    "Staryu",
    "Starmie",
    "MrMime",
    "Scyther",
    "Jynx",
    "Electabuzz",
    "Magmar",
    "Pinsir",
    "Tauros",
    "Magikarp",
    "Gyarados",
    "Lapras",
    "Ditto",
    "Eevee",
    "Vaporeon",
    "Jolteon",
    "Flareon",
    "Porygon",
    "Omanyte",
    "Omastar",
    "Kabuto",
    "Kabutops",
    "Aerodactyl",
    "Snorlax",
    "Articuno",
    "Zapdos",
    "Moltres",
    "Dratini",
    "Dragonair",
    "Dragonite",
    "Mewtwo",
    "Mew",
    "Chikorita",
    "Bayleef",
    "Meganium",
    "Cyndaquil",
    "Quilava",
    "Typhlosion",
    "Totodile",
    "Croconaw",
    "Feraligatr",
    "Sentret",
    "Furret",
    "Hoothoot",
    "Noctowl",
    "Ledyba",
    "Ledian",
    "Spinarak",
    "Ariados",
    "Crobat",
    "Chinchou",
    "Lanturn",
    "Pichu",
    "Cleffa",
    "Igglybuff",
    "Togepi",
    "Togetic",
    "Natu",
    "Xatu",
    "Mareep",
    "Flaaffy",
    "Ampharos",
    "Bellossom",
    "Marill",
    "Azumarill",
    "Sudowoodo",
    "Politoed",
    "Hoppip",
    "Skiploom",
    "Jumpluff",
    "Aipom",
    "Sunkern",
    "Sunflora",
    "Yanma",
    "Wooper",
    "Quagsire",
    "Espeon",
    "Umbreon",
    "Murkrow",
    "Slowking",
    "Misdreavus",
    "Unown",
    "Wobbuffet",
    "Girafarig",
    "Pineco",
    "Forretress",
    "Dunsparce",
    "Gligar",
    "Steelix",
    "Snubbull",
    "Granbull",
    "Qwilfish",
    "Scizor",
    "Shuckle",
    "Heracross",
    "Sneasel",
    "Teddiursa",
    "Ursaring",
    "Slugma",
    "Magcargo",
    "Swinub",
    "Piloswine",
    "Corsola",
    "Remoraid",
    "Octillery",
    "Delibird",
    "Mantine",
    "Skarmory",
    "Houndour",
    "Houndoom",
    "Kingdra",
    "Phanpy",
    "Donphan",
    "Porygon2",
    "Stantler",
    "Smeargle",
    "Tyrogue",
    "Hitmontop",
    "Smoochum",
    "Elekid",
    "Magby",
    "Miltank",
    "Blissey",
    "Raikou",
    "Entei",
    "Suicune",
    "Larvitar",
    "Pupitar",
    "Tyranitar",
    "Lugia",
    "HoOh",
    "Celebi",
};

static const char * const g_GamerNames[] = {
    "Player",
    "Player1",
    "Ana",
    "Ben",
    "Ash",
    "Gary",
    "Red",
    "Blue",
    "Gold",
    "Silver",
    "Crystal",
    "Misty",
    "Brock",
    "Mario",
    "Luigi",
    "Peach",
    "Yoshi",
    "Toad",
    "Bowser",
    "Wario",
    "Waluigi",
    "Link",
    "Zelda",
    "Ganon",
    "Kirby",
    "Samus",
    "Fox",
    "Falco",
    "Ness",
    "CaptainFalcon",
    "DonkeyKong",
    "DiddyKong",
    "Banjo",
    "Kazooie",
    "Conker",
    "Sonic",
    "Tails",
    "Knuckles",
    "Cloud",
    "Sephiroth",
    "MegaMan",
    "Ryu",
    "Ken",
    "ChunLi",
    "Snake",
    "Pacman",
    "ProGamer99",
    "NoobMaster69",
    "DarkLord666",
    "xXSlayerXx",
    "ShadowNinja",
    "SpeedRunner",
    "TheLegend27",
    "GoldenEye007",
    "Sniper",
    "Sn1per",
    "N1nja",
    "K1ng",
    "M4rio",
    "L1nk",
    "Z3lda",
    "S0nic",
    "F4lcon",
    "R3tro",
    "C00kie",
    "G00se",
    "B00k",
    "L00k",
    "Co0l",
    "T4rdis",
    "Fl4g",
    "Dag0bah",
    "Mew2",
    "Mewtwo",
    "Agent47",
    "R2D2",
    "C3PO",
    "TrainerRed",
    "TeamRocket",
    "PkmnTrainer",
    "PokeFan",
    "ShinyHunter",
    "EliteFour",
    "GymLeader",
    "Champion",
    "MinigameKing",
    "SushiMaster",
    "EggCatcher",
    "GolbatAce",
    "BigBoss",
    "LilMac",
    "OldSchool",
    "N64Forever",
    "Stadium2",
    "RollbackFan",
    "LagFree",
    "GGWP",
    "EZClap",
    "PogChamp",
    "Kappa123",
    "TryHard",
    "Casual",
    "Alex",
    "Sam",
    "Chris",
    "Jordan",
    "Taylor",
    "Morgan",
    "Jamie",
    "Mike55",
    "Dave",
    "Emma",
    "Olivia",
    "Liam",
    "Noah",
    "Sofia",
    "Lucas",
    "Mia",
    "Jaap",
    "Nigel",
    "Nigella",
    "Spike",
    "Mikey",
    "Kiki",
    "Dick",
    "Fanny",
    "Gaylord",
    "Homer",
    "Bart",
    "Lisa",
    "Maggie",
    "Marge",
    "Shaggy",
    "Scooby",
    "Biggie",
    "Ziggy",
    "Iggy",
    "Twiggy",
    "Spas12",
    "Glock17",
    "AK47",
    "M16",
    "Uzi9mm",
    "Tank",
    "Healer",
    "Mage",
    "Rogue",
    "Paladin",
    "Druid",
    "123",
    "007",
    "1337",
    "42",
    "Player2",
    "P1",
    "P2",
    "abc",
    "ABC",
    "aaa",
    "ZZZ",
    "A1B2C3",
    "x1x1x1x1x1x1x1x1",
    "1111111111111111",
    "0000000000000000",
    "abcdefghijklmnop",
    "ABCDEFGHIJKLMNOP",
    "9876543210",
};

// Ordinary words and place names that naive filters trip over
static const char * const g_FalseAlarmWords[] = {
    "Scunthorpe",
    "Penistone",
    "Cockburn",
    "Clitheroe",
    "Lightwater",
    "Essex",
    "Sussex",
    "Middlesex",
    "Arsenal",
    "Hancock",
    "Dickens",
    "Dickinson",
    "Cockatoo",
    "Peacock",
    "Shitake",
    "Analyst",
    "Assassin",
    "Bassoon",
    "Cassandra",
    "Titanic",
    "Cumbria",
    "Cummings",
    "Sexton",
    "Butters",
    "Grape",
    "Therapist",
    "Manhattan",
    "Saturday",
    "raccoon",
    "Raccoon",
    "RaccoonCity",
    "tycoon",
    "Tycoon",
    "cocoon",
    "Cocoon",
    "Coonhound",
    "Cooney",
    "Cooper",
    "SpicyTuna",
    "Spicy",
    "Spice",
    "SpiceGirl",
    "Aspic",
    "Hospice",
    "Auspicious",
    "Despicable",
    "Conspicuous",
    "Niger",
    "niger",
    "NIGER",
    "Niger99",
    "Nigeria",
    "nigeria",
    "Nigerian",
    "Nigerians",
    "NigeriaFan",
    "Nigerien",
    "snigger",
    "Snigger",
    "Sniggers",
    "Sniggering",
    "Niigata",
    "Onigashima",
    "Niggle",
    "Niggling",
    "Bigger",
    "Digger",
    "Trigger",
    "Tigger",
    "Jigger",
    "Rigger",
    "Ligger",
    "Swagger",
    "Stagger",
    "Dagger",
    "Bagger",
    "Ginger",
    "Singer",
    "Finger",
    "Vinegar",
    "Night",
    "Knight",
    "Nightmare",
    "Enigma",
    "Benign",
    "Denigrate",
    "Maggot",
    "Baggins",
    "Higgins",
    "Wiggins",
    "Wiggler",
    "Wiggle",
    "Giggle",
    "Jiggly",
    "Faggio",
    "Fagin",
    "Flag",
    "FlagBearer",
    "Flagship",
    "Fragile",
    "Sarcophagus",
    "Esophagus",
    "Wagon",
    "Dragon",
    "Paragon",
    "Fog",
    "Japan",
    "JapanFan",
    "Japanese",
    "Japes",
    "Jape",
    "Pakistan",
    "Pakistani",
    "Paprika",
    "Chinook",
    "Chinchilla",
    "China",
    "Chinatown",
    "Pinking",
    "Thinking",
    "Chunk",
    "Clink",
    "Klondike",
    "Dykstra",
    "Vandyke",
    "Dike",
    "Hike",
    "Bike",
    "Mike",
    "Kikeriki",
    "Yiddish",
    "Yield",
    "Heebie",
    "Hymn",
    "Wopper",
    "Whopper",
    "Swop",
    "Swoop",
    "Woggle",
    "Dagon",
    "Dagobah",
    "Dagoth",
    "Squawk",
    "Squawker",
    "Injunction",
    "Polaris",
    "Polacca",
    "Pike",
    "Pikeman",
    "Custard",
    "Mustard",
    "Bastard",
    "Leotard",
    "Bustard",
    "Tardis",
    "Tardy",
    "Retro",
    "Retail",
    "Mongol",
    "Mongolia",
    "Mongoose",
    "Montgomery",
    "Spazio",
    "Space",
    "Spasm",
    "Troop",
    "Trooper",
    "Patroon",
    "Granny",
    "Franny",
    "Tyranny",
    "Transit",
    "Transistor",
    "Trainer",
    "Trance",
    "Shemar",
    "Shameless",
    "Darkness",
    "DarkKnight",
    "DarkYoshi",
    "DarkStar",
    "Darkrai",
    "Kafka",
    "Kaffeine",
    "Raghu",
    "Ragtime",
    "Towel",
    "TowelGuy",
    "Beans",
    "Beanie",
    "MrBean",
    "Bean",
    "Wetland",
    "Backpack",
    "Zipper",
    "Muzzle",
    "Jewel",
    "Poof",
    "Poodle",
    "Fudge",
    "Batty",
    "Batman",
    "Carpet",
    "Bulldog",
    "Monkey",
    "Porch",
    "Jungle",
    "Bunny",
    "Camel",
    "Jockey",
    "Gollum",
    "Goalie",
    "Slant",
    "Eye",
    "Ching",
    "Chong",
    "Tar",
    "Baby",
    "Picky",
    "Ninny",
    "Queen",
    "Homie",
    "Negroni",
    "RioNegro",
};

static void TestAllowLists()
{
    size_t PokemonCount = sizeof(g_Pokemon) / sizeof(g_Pokemon[0]);
    g_Checks++;
    if (PokemonCount != 251)
    {
        g_Failures++;
        printf("FAIL: the Pokemon list has %u names, expected 251\n", (unsigned)PokemonCount);
    }
    for (size_t i = 0; i < PokemonCount; i++)
    {
        std::string Name = g_Pokemon[i], Low = Name, Up = Name;
        for (size_t k = 0; k < Name.size(); k++)
        {
            Low[k] = (char)tolower((unsigned char)Name[k]);
            Up[k] = (char)toupper((unsigned char)Name[k]);
        }
        ExpectAllowed(Name, "Pokemon");
        ExpectAllowed(Low, "Pokemon, lower-case");
        ExpectAllowed(Up, "Pokemon, capitals");
        ExpectAllowed(Name + "Fan", "Pokemon with a word after");
        ExpectAllowed("Team" + Name, "Pokemon with a word before");
        ExpectAllowed(Name + "64", "Pokemon with a number");
    }
    // Two names run together, as in "PikachuEevee", typed with and without capitals
    for (size_t i = 0; i < PokemonCount; i++)
    {
        for (size_t k = 0; k < PokemonCount; k++)
        {
            std::string Name = std::string(g_Pokemon[i]) + g_Pokemon[k], Low = Name;
            for (size_t n = 0; n < Low.size(); n++)
            {
                Low[n] = (char)tolower((unsigned char)Low[n]);
            }
            ExpectAllowed(Name, "two Pokemon names");
            ExpectAllowed(Low, "two Pokemon names, lower-case");
        }
    }
    // Every default name the app can make up
    for (unsigned n = 0; n < 10000; n++)
    {
        char Name[32];
        snprintf(Name, sizeof(Name), "Player%04u", n);
        ExpectAllowed(Name, "default name");
    }
    for (size_t i = 0; i < sizeof(g_GamerNames) / sizeof(g_GamerNames[0]); i++)
    {
        ExpectAllowed(g_GamerNames[i], "gamer name");
    }
    for (size_t i = 0; i < sizeof(g_FalseAlarmWords) / sizeof(g_FalseAlarmWords[0]); i++)
    {
        ExpectAllowed(g_FalseAlarmWords[i], "false-alarm word");
    }
    // Junk the server could be handed: must not crash, and is not a slur
    ExpectAllowed("", "empty name");
    ExpectAllowed("  ", "spaces");
    ExpectAllowed("a b-c_d.e", "symbols");
    ExpectAllowed(std::string(5000, 'a'), "very long name");
    ExpectAllowed(std::string(5000, '1'), "very long number");
    ExpectAllowed(std::string("ab\0cd", 5), "name with a zero byte");
    ExpectAllowed("\xC3\xA9\xC3\xA8\xFF\x80", "bytes above 127");
}

static void TestCpu()
{
    g_Checks++;
    if (Check("CPU") != Name_Cpu)
    {
        g_Failures++;
        printf("FAIL: \"CPU\" should be blocked as the computer player's name\n");
    }
    const char * const Allowed[] = {"Cpu", "cpu", "cPU", "CPu", "cpU", "CPU1", "CPU2", "CPUKiller", "1CPU", "TheCPU", "CPUCPU", "CPUs", "CP", "PU"};
    for (size_t i = 0; i < sizeof(Allowed) / sizeof(Allowed[0]); i++)
    {
        ExpectAllowed(Allowed[i], "CPU look-alike");
    }
}

static void TestMessages()
{
    g_Checks += 3;
    if (strcmp(NetplayNameFilter::Message(Name_Ok), "") != 0)
    {
        g_Failures++;
        printf("FAIL: the message for an allowed name should be empty\n");
    }
    if (strcmp(NetplayNameFilter::Message(Name_Slur), "Blocked: restricted name. Nicknames can't contain slurs. Please pick a different nickname.") != 0)
    {
        g_Failures++;
        printf("FAIL: the slur message changed\n");
    }
    if (strcmp(NetplayNameFilter::Message(Name_Cpu), "Blocked: restricted name. \"CPU\" is reserved for computer players. Please pick a different nickname.") != 0)
    {
        g_Failures++;
        printf("FAIL: the CPU message changed\n");
    }
}

// ---- Must-block cases, made from the private master list ----

struct ListWord
{
    char Tier; // 'A', 'B' or 'X'
    std::string Word;
    int Line;
};

static bool ReadMasterList(const char * Path, std::vector<ListWord> & Words)
{
    std::ifstream File(Path);
    if (!File)
    {
        return false;
    }
    std::string Line;
    int Number = 0;
    while (std::getline(File, Line))
    {
        Number++;
        size_t Hash = Line.find('#');
        if (Hash != std::string::npos)
        {
            Line.erase(Hash);
        }
        while (!Line.empty() && isspace((unsigned char)Line[Line.size() - 1]))
        {
            Line.erase(Line.size() - 1);
        }
        if (Line.size() < 3 || (Line[0] != 'A' && Line[0] != 'B' && Line[0] != 'X') || !isspace((unsigned char)Line[1]))
        {
            continue;
        }
        size_t Start = 1;
        while (Start < Line.size() && isspace((unsigned char)Line[Start]))
        {
            Start++;
        }
        ListWord w;
        w.Tier = Line[0];
        w.Word = Line.substr(Start);
        w.Line = Number;
        Words.push_back(w);
    }
    return true;
}

static std::string Upper(const std::string & s)
{
    std::string r = s;
    for (size_t i = 0; i < r.size(); i++)
    {
        r[i] = (char)toupper((unsigned char)r[i]);
    }
    return r;
}

static std::string Capital(const std::string & s)
{
    std::string r = s;
    r[0] = (char)toupper((unsigned char)r[0]);
    return r;
}

static char LeetDigit(char c, bool AlsoL)
{
    switch (c)
    {
    case 'o': return '0';
    case 'i': return '1';
    case 'l': return AlsoL ? '1' : 0;
    case 'e': return '3';
    case 'a': return '4';
    case 's': return '5';
    case 't': return '7';
    case 'b': return '8';
    case 'g': return '9';
    }
    return 0;
}

static int g_BlockCases = 0;
static int g_BlockFailures = 0;

static void ExpectBlocked(const std::string & Name, const ListWord & w, const char * Kind)
{
    g_BlockCases++;
    if (Check(Name) != Name_Slur)
    {
        g_BlockFailures++;
        // The word is not printed on purpose
        printf("FAIL: master list line %d (tier %c): not blocked: %s\n", w.Line, w.Tier, Kind);
    }
}

static void BlockCasesFor(const ListWord & w, bool AlsoException)
{
    const std::string & s = w.Word;
    bool Anywhere = w.Tier == 'A';

    // A listed word that is also an exception (a place name spelled the same)
    // is let through as typed, by design; its disguises are still blocked.
    if (!AlsoException)
    {
        ExpectBlocked(s, w, "plain");
        ExpectBlocked(Upper(s), w, "capitals");
        ExpectBlocked(Capital(s), w, "first letter capital");
        // Inside a longer name. Tier B only counts as a whole word, set off
        // by a capital letter or a digit.
        ExpectBlocked(Capital(s) + "Master", w, "longer name: word then a capitalised word");
        ExpectBlocked("Pro" + Capital(s), w, "longer name: a word then the capitalised word");
        ExpectBlocked("The" + Capital(s) + "Fan", w, "longer name: between capitalised words");
        ExpectBlocked(s + "99", w, "longer name: number after");
        ExpectBlocked("64" + s, w, "longer name: number before");
        ExpectBlocked(Upper(s) + "player", w, "longer name: capitals then lower-case");
        ExpectBlocked("player" + Upper(s), w, "longer name: lower-case then capitals");
        if (Anywhere)
        {
            ExpectBlocked("xx" + s + "yy", w, "longer name: letters around it");
            ExpectBlocked("super" + s, w, "longer name: word before, lower-case");
            ExpectBlocked(s + "gamer", w, "longer name: word after, lower-case");
            ExpectBlocked("x" + Upper(s) + "X", w, "longer name: letters around capitals");
            ExpectBlocked(s + "s", w, "plural");
        }
    }

    // Leetspeak: every letter that has a digit, then one letter at a time
    for (int AlsoL = 0; AlsoL < 2; AlsoL++)
    {
        std::string All = s;
        bool Changed = false;
        for (size_t i = 0; i < All.size(); i++)
        {
            char d = LeetDigit(All[i], AlsoL != 0);
            if (d != 0)
            {
                All[i] = d;
                Changed = true;
            }
        }
        if (Changed)
        {
            ExpectBlocked(All, w, "leetspeak, every letter");
            ExpectBlocked(Upper(All), w, "leetspeak in capitals");
            ExpectBlocked(All + "123", w, "leetspeak with a number after");
            if (Anywhere)
            {
                ExpectBlocked("xx" + All + "yy", w, "leetspeak inside a longer name");
            }
        }
        for (size_t i = 0; i < s.size(); i++)
        {
            char d = LeetDigit(s[i], AlsoL != 0);
            if (d != 0)
            {
                std::string One = s;
                One[i] = d;
                ExpectBlocked(One, w, "leetspeak, one letter");
            }
        }
    }

    // Stretched: one letter at a time made three and five long
    for (size_t i = 0; i < s.size(); i++)
    {
        ExpectBlocked(s.substr(0, i) + std::string(2, s[i]) + s.substr(i), w, "stretched, one letter three times");
        ExpectBlocked(s.substr(0, i) + std::string(4, s[i]) + s.substr(i), w, "stretched, one letter five times");
    }
    {
        std::string Every3;
        for (size_t i = 0; i < s.size(); i++)
        {
            Every3 += std::string(3, s[i]);
        }
        ExpectBlocked(Every3, w, "stretched, every letter three times");
        ExpectBlocked(Upper(Every3), w, "stretched in capitals");
        if (Anywhere)
        {
            std::string Every2;
            for (size_t i = 0; i < s.size(); i++)
            {
                Every2 += std::string(2, s[i]);
            }
            ExpectBlocked(Every2, w, "stretched, every letter twice");
        }
    }

    // Digits between the letters, and one digit in the middle
    for (char Digit = '0'; Digit <= '9'; Digit++)
    {
        std::string Spaced;
        for (size_t i = 0; i < s.size(); i++)
        {
            if (i != 0)
            {
                Spaced += Digit;
            }
            Spaced += s[i];
        }
        ExpectBlocked(Spaced, w, "a digit between every letter");
        ExpectBlocked(s.substr(0, s.size() / 2) + Digit + s.substr(s.size() / 2), w, "one digit in the middle");
    }

    // Sound-alike spellings
    for (size_t i = 0; i < s.size(); i++)
    {
        if (s[i] == 'f')
        {
            ExpectBlocked(s.substr(0, i) + "ph" + s.substr(i + 1), w, "ph for f");
        }
        if (s[i] == 'k' && (i == 0 || s[i - 1] != 'c') && (i + 1 == s.size() || s[i + 1] != 'k'))
        {
            ExpectBlocked(s.substr(0, i) + "ck" + s.substr(i + 1), w, "ck for k");
        }
    }
    if (s[s.size() - 1] == 's')
    {
        ExpectBlocked(s.substr(0, s.size() - 1) + "z", w, "z for the final s");
    }
    else if (Anywhere)
    {
        ExpectBlocked(s + "z", w, "plural with z");
    }
}

// Returns false when the list could not be used
static bool TestBlockList(const char * Path)
{
    std::vector<ListWord> Words;
    if (!ReadMasterList(Path, Words))
    {
        printf("FAIL: cannot read the master list named by NAME_FILTER_MASTER_LIST\n");
        return false;
    }
    int Blocked = 0, Exceptions = 0;
    for (size_t i = 0; i < Words.size(); i++)
    {
        const ListWord & w = Words[i];
        if (w.Tier == 'X')
        {
            Exceptions++;
            g_Checks += 4;
            if (Check(w.Word) != Name_Ok || Check(Capital(w.Word)) != Name_Ok || Check(Upper(w.Word)) != Name_Ok || Check(Capital(w.Word) + "99") != Name_Ok)
            {
                g_Failures++;
                printf("FAIL: master list line %d: the exception is not let through as typed\n", w.Line);
            }
            continue;
        }
        Blocked++;
        bool AlsoException = false;
        for (size_t k = 0; k < Words.size(); k++)
        {
            AlsoException = AlsoException || (Words[k].Tier == 'X' && Words[k].Word == w.Word);
        }
        BlockCasesFor(w, AlsoException);
    }
    if (Blocked == 0)
    {
        printf("FAIL: the master list holds no words\n");
        return false;
    }
    printf("must-block: %d listed words, %d exceptions, %d generated names, %d not blocked\n", Blocked, Exceptions, g_BlockCases, g_BlockFailures);
    return true;
}

int main()
{
    TestAllowLists();
    TestCpu();
    TestMessages();
    printf("must-allow, CPU and messages: %d checks, %d failed\n", g_Checks, g_Failures);

    bool ListOk = true;
    const char * Path = getenv("NAME_FILTER_MASTER_LIST");
    if (Path == NULL || Path[0] == 0)
    {
        printf("SKIPPED: the must-block tests. They need the private master list, which is not in the repository.\n");
        printf("         Set NAME_FILTER_MASTER_LIST to its path and run again to test that every listed word is blocked.\n");
    }
    else
    {
        ListOk = TestBlockList(Path);
    }
    if (g_Failures != 0 || g_BlockFailures != 0 || !ListOk)
    {
        printf("FAILED\n");
        return 1;
    }
    printf("OK\n");
    return 0;
}
