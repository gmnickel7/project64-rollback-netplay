#pragma once
// The leaderboard's packets between the app and the connect-code server.
// All six ride on one packet type (0x3B) of the connect-code port, each with
// a sub-type and the leaderboard's own version byte, because only a few
// packet types are left. Header only; used by the server and the app alike.
//
//   U8 0x3B, U16 NetplayMatch::Version, U8 SubType, U8 ScoreVersion, body
//
// Old servers ignore the type, and old apps never send it.
//
//   Ticket request  app     zero padding up to TicketRequestSize
//   Ticket          server  U8 Reason, U32 Time, 16 bytes Mac, U16 ValidSeconds
//   Report          app     ticket, U32 Nonce, U8 OwnPort, the shared part
//   Report answer   server  U32 Nonce, U8 Status, U8 Have, U8 Need, U8 Reason,
//                           and when saved: U16 Game, U64 Version, one board
//   Board request   app     ticket, U32 Nonce, U16 Game
//   Boards          server  U32 Nonce, U8 Reason, U16 Game, U64 Version,
//                           U8 Count, boards
//   A board is U16 Board, U16 Rules, U8 Rows, then per row Str Name,
//   U32 Score, U64 Seq, U32 Time.
//
// A ticket is the server's proof that the app really receives packets at
// the address it sends from: the time it was made and a keyed hash of that
// time and the address. The server keeps no list of tickets.
//
// The shared part of a report is everything every PC in the match reads from
// the same game state. The server stores a result only when the shared parts
// of all connected players' reports are the same, byte for byte.
#include "NetplayMatch.h"
#include "NetplayScoreBoards.h"
#include "NetplayWire.h"
#include <string.h>

namespace NetplayScores
{
enum
{
    ScoreVersion = 1,
    HeaderSize = 5,
    // A ticket request is padded to the size of its answer, so the server
    // can't be used to send more bytes at a forged address than it received
    TicketRequestSize = 40,
    TicketMacSize = 16,
    TicketValidSeconds = 600,
    MaxRomLength = 24,
    // The boards answer is kept inside one unfragmented datagram
    MaxBoardsPacket = 1200,
};

enum SubType
{
    Sub_TicketRequest = 1,
    Sub_Ticket = 2,
    Sub_Report = 3,
    Sub_ReportAnswer = 4,
    Sub_BoardRequest = 5,
    Sub_Boards = 6,
};

enum AnswerStatus
{
    Answer_Waiting = 1, // Have of Need connected players have reported
    Answer_Saved = 2,   // written to disk; carries the board's new top rows
    Answer_Refused = 3, // see Reason
};

// Why the server said no. Reason_Ticket and Reason_Busy are passing (the
// app gets a fresh ticket, or tries again later); every other one is final
// for that report.
enum RefuseReason
{
    Reason_None = 0,
    Reason_Ticket = 1,       // ticket missing, expired or made for another address
    Reason_Busy = 2,         // too many requests from this address, or too many results waiting
    Reason_Unavailable = 3,  // the leaderboard is switched off or its storage failed
    Reason_Version = 4,      // the app speaks another leaderboard version
    Reason_BadField = 5,     // a field has a value or character that is not allowed
    Reason_OnePlayer = 6,    // fewer than two connected players
    Reason_BadScore = 7,     // a score outside the board's cap or step
    Reason_ShortRound = 8,   // the round was shorter than the board allows
    Reason_Conflict = 9,     // the players' reports differ
    Reason_SameAddress = 10, // every report came from one internet address
    Reason_Silent = 11,      // a connected player did not report in time
    Reason_TooMany = 12,     // too many stored results from one address this hour
};

inline const char * ReasonText(uint8_t Reason)
{
    switch (Reason)
    {
    case Reason_None: return "";
    case Reason_Ticket: return "The leaderboard ticket ran out.";
    case Reason_Busy: return "The leaderboard is busy. Trying again.";
    case Reason_Unavailable: return "Leaderboard unavailable.";
    case Reason_Version: return "This game version doesn't match the leaderboard. Update the game.";
    case Reason_BadField: return "The leaderboard refused the result (a field is not allowed).";
    case Reason_OnePlayer: return "Scores count only with two or more players.";
    case Reason_BadScore: return "The leaderboard refused the result (score out of range).";
    case Reason_ShortRound: return "The leaderboard refused the result (round too short).";
    case Reason_Conflict: return "The players' results differ, so nothing was saved.";
    case Reason_SameAddress: return "Scores don't count when every player shares one internet address.";
    case Reason_Silent: return "A player's result never arrived, so nothing was saved.";
    case Reason_TooMany: return "Too many results from one internet address this hour.";
    }
    return "The leaderboard refused the result.";
}

struct TICKET
{
    uint32_t Time = 0; // seconds since 1970 on the server's clock
    uint8_t Mac[TicketMacSize] = {0};
};

// What one PC reports about one finished minigame. Everything except
// OwnPort is the shared part and must be the same on every PC of the match.
struct REPORT
{
    uint8_t MatchId[32] = {0}; // NetplayScores::MatchId()
    uint16_t Game = 0;
    uint16_t Board = 0;
    uint16_t Rules = 0;
    uint32_t ScoreTick = 0;    // netplay tick the final scores were latched on
    uint32_t RoundTicks = 0;   // ticks from the round's start to ScoreTick
    uint32_t CheckTick = 0;    // the first regular state check at or after ScoreTick that passed
    uint64_t CheckHash = 0;    // its state hash
    uint8_t ConnectedMask = 0; // bit n = port n is a connected netplay player at the score tick
    uint8_t HumanMask = 0;     // bit n = the game marks port n as human
    uint32_t AppVersion = 0;   // the app's netplay version
    std::string Rom;           // short id of the game file: up to 24 of A-Z a-z 0-9 . _ -
    std::string Name[4];       // nickname per port; empty for a port nobody is connected on
    uint32_t Score[4] = {0, 0, 0, 0};
    uint8_t OwnPort = 0; // the sender's port, 0..3 (not part of the shared part)
};

// Copies what the score reader found into a report; the caller adds the
// match id, the state check, who is connected, the nicknames and its port
inline void FillFromResult(REPORT & Report, const RESULT & Result)
{
    Report.Game = Result.Game;
    Report.Board = Result.Board;
    Report.Rules = Result.Rules;
    Report.ScoreTick = Result.ScoreTick;
    Report.RoundTicks = Result.RoundTicks;
    Report.HumanMask = Result.HumanMask;
    for (int i = 0; i < 4; i++)
    {
        Report.Score[i] = Result.Score[i];
    }
}

struct REPORT_ANSWER
{
    uint32_t Nonce = 0;
    uint8_t Status = 0; // AnswerStatus
    uint8_t Have = 0, Need = 0;
    uint8_t Reason = 0;
    // When saved: the board's new top rows and the game's board version
    uint16_t Game = 0;
    uint64_t Version = 0;
    BOARD Board;
};

inline void WriteHeader(CNetWriter & w, uint8_t Sub)
{
    w.U8(NetplayMatch::Pkt_Scores);
    w.U16(NetplayMatch::Version);
    w.U8(Sub);
    w.U8(ScoreVersion);
}

inline bool IsScorePacket(const uint8_t * Data, size_t Size)
{
    return Size >= HeaderSize && Data[0] == NetplayMatch::Pkt_Scores;
}
// 0 when it isn't a leaderboard packet
inline uint8_t PacketSubType(const uint8_t * Data, size_t Size)
{
    return IsScorePacket(Data, Size) ? Data[3] : 0;
}
inline uint8_t PacketScoreVersion(const uint8_t * Data, size_t Size)
{
    return IsScorePacket(Data, Size) ? Data[4] : 0;
}
// A reader placed after the header; false for another type, sub-type or version
inline bool ReadHeader(CNetReader & r, uint8_t Sub)
{
    uint8_t Type = r.U8();
    uint16_t MatchVersion = r.U16();
    uint8_t GotSub = r.U8();
    uint8_t Version = r.U8();
    // The matchmaking version is not compared: the boards are shared by
    // every app version, so only ScoreVersion decides who can talk
    (void)MatchVersion;
    return !r.Bad() && Type == NetplayMatch::Pkt_Scores && GotSub == Sub && Version == ScoreVersion;
}

inline void WriteTicket(CNetWriter & w, const TICKET & Ticket)
{
    w.U32(Ticket.Time);
    w.Bytes(Ticket.Mac, TicketMacSize);
}
inline void ReadTicket(CNetReader & r, TICKET & Ticket)
{
    Ticket.Time = r.U32();
    r.Bytes(Ticket.Mac, TicketMacSize);
}

inline bool ValidRom(const std::string & Rom)
{
    if (Rom.size() > MaxRomLength)
    {
        return false;
    }
    for (size_t i = 0; i < Rom.size(); i++)
    {
        char c = Rom[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
        {
            return false;
        }
    }
    return true;
}

// ---- Ticket request and ticket ----

inline void EncodeTicketRequest(std::vector<uint8_t> & Packet)
{
    Packet.clear();
    CNetWriter w(Packet);
    WriteHeader(w, Sub_TicketRequest);
    Packet.resize(TicketRequestSize, 0);
}
inline bool DecodeTicketRequest(const uint8_t * Data, size_t Size)
{
    CNetReader r(Data, Size);
    return ReadHeader(r, Sub_TicketRequest) && Size >= TicketRequestSize;
}

inline void EncodeTicket(std::vector<uint8_t> & Packet, uint8_t Reason, const TICKET & Ticket)
{
    Packet.clear();
    CNetWriter w(Packet);
    WriteHeader(w, Sub_Ticket);
    w.U8(Reason);
    WriteTicket(w, Ticket);
    w.U16(TicketValidSeconds);
}
inline bool DecodeTicket(const uint8_t * Data, size_t Size, uint8_t & Reason, TICKET & Ticket, uint16_t & ValidSeconds)
{
    CNetReader r(Data, Size);
    if (!ReadHeader(r, Sub_Ticket))
    {
        return false;
    }
    Reason = r.U8();
    ReadTicket(r, Ticket);
    ValidSeconds = r.U16();
    return !r.Bad();
}

// ---- Report ----

// The part of a report every PC must agree on, in the form it is compared in
inline void EncodeShared(const REPORT & Report, std::vector<uint8_t> & Out)
{
    CNetWriter w(Out);
    w.Bytes(Report.MatchId, sizeof(Report.MatchId));
    w.U16(Report.Game);
    w.U16(Report.Board);
    w.U16(Report.Rules);
    w.U32(Report.ScoreTick);
    w.U32(Report.RoundTicks);
    w.U32(Report.CheckTick);
    w.U64(Report.CheckHash);
    w.U8(Report.ConnectedMask);
    w.U8(Report.HumanMask);
    w.U32(Report.AppVersion);
    w.Str(Report.Rom);
    for (int i = 0; i < 4; i++)
    {
        w.Str(Report.Name[i]);
        w.U32(Report.Score[i]);
    }
}

inline void EncodeReport(std::vector<uint8_t> & Packet, const TICKET & Ticket, uint32_t Nonce, const REPORT & Report)
{
    Packet.clear();
    CNetWriter w(Packet);
    WriteHeader(w, Sub_Report);
    WriteTicket(w, Ticket);
    w.U32(Nonce);
    w.U8(Report.OwnPort);
    EncodeShared(Report, Packet);
}

// False for a packet that is cut short or has a text field longer than the
// wire allows. Whether the values make sense is the server's check.
inline bool DecodeReport(const uint8_t * Data, size_t Size, TICKET & Ticket, uint32_t & Nonce, REPORT & Report)
{
    CNetReader r(Data, Size);
    if (!ReadHeader(r, Sub_Report))
    {
        return false;
    }
    ReadTicket(r, Ticket);
    Nonce = r.U32();
    Report.OwnPort = r.U8();
    r.Bytes(Report.MatchId, sizeof(Report.MatchId));
    Report.Game = r.U16();
    Report.Board = r.U16();
    Report.Rules = r.U16();
    Report.ScoreTick = r.U32();
    Report.RoundTicks = r.U32();
    Report.CheckTick = r.U32();
    Report.CheckHash = r.U64();
    Report.ConnectedMask = r.U8();
    Report.HumanMask = r.U8();
    Report.AppVersion = r.U32();
    Report.Rom = r.Str();
    bool Fits = Report.Rom.size() <= MaxRomLength;
    for (int i = 0; i < 4; i++)
    {
        Report.Name[i] = r.Str();
        Report.Score[i] = r.U32();
        Fits = Fits && Report.Name[i].size() <= MaxNameLength;
    }
    return !r.Bad() && Fits;
}

// ---- Boards ----

inline void WriteBoard(CNetWriter & w, const BOARD & Board)
{
    size_t Rows = Board.Rows.size() < MaxRows ? Board.Rows.size() : (size_t)MaxRows;
    w.U16(Board.Board);
    w.U16(Board.Rules);
    w.U8((uint8_t)Rows);
    for (size_t i = 0; i < Rows; i++)
    {
        w.Str(Board.Rows[i].Name.substr(0, MaxNameLength));
        w.U32(Board.Rows[i].Score);
        w.U64(Board.Rows[i].Seq);
        w.U32(Board.Rows[i].Time);
    }
}
inline bool ReadBoard(CNetReader & r, BOARD & Board)
{
    Board.Board = r.U16();
    Board.Rules = r.U16();
    size_t Rows = r.U8();
    Board.Rows.clear();
    if (r.Bad() || Rows > MaxRows)
    {
        return false;
    }
    for (size_t i = 0; i < Rows; i++)
    {
        ROW Row;
        Row.Name = r.Str();
        Row.Score = r.U32();
        Row.Seq = r.U64();
        Row.Time = r.U32();
        // A name is drawn on screen, so it is held to the nickname rule
        if (r.Bad() || !ValidNickname(Row.Name))
        {
            return false;
        }
        Board.Rows.push_back(Row);
    }
    return true;
}

inline void EncodeReportAnswer(std::vector<uint8_t> & Packet, const REPORT_ANSWER & Answer)
{
    Packet.clear();
    CNetWriter w(Packet);
    WriteHeader(w, Sub_ReportAnswer);
    w.U32(Answer.Nonce);
    w.U8(Answer.Status);
    w.U8(Answer.Have);
    w.U8(Answer.Need);
    w.U8(Answer.Reason);
    if (Answer.Status == Answer_Saved)
    {
        w.U16(Answer.Game);
        w.U64(Answer.Version);
        WriteBoard(w, Answer.Board);
    }
}
inline bool DecodeReportAnswer(const uint8_t * Data, size_t Size, REPORT_ANSWER & Answer)
{
    CNetReader r(Data, Size);
    if (!ReadHeader(r, Sub_ReportAnswer))
    {
        return false;
    }
    Answer.Nonce = r.U32();
    Answer.Status = r.U8();
    Answer.Have = r.U8();
    Answer.Need = r.U8();
    Answer.Reason = r.U8();
    if (r.Bad() || Answer.Status < Answer_Waiting || Answer.Status > Answer_Refused)
    {
        return false;
    }
    if (Answer.Status == Answer_Saved)
    {
        Answer.Game = r.U16();
        Answer.Version = r.U64();
        if (!ReadBoard(r, Answer.Board))
        {
            return false;
        }
    }
    return !r.Bad();
}

inline void EncodeBoardRequest(std::vector<uint8_t> & Packet, const TICKET & Ticket, uint32_t Nonce, uint16_t Game)
{
    Packet.clear();
    CNetWriter w(Packet);
    WriteHeader(w, Sub_BoardRequest);
    WriteTicket(w, Ticket);
    w.U32(Nonce);
    w.U16(Game);
}
inline bool DecodeBoardRequest(const uint8_t * Data, size_t Size, TICKET & Ticket, uint32_t & Nonce, uint16_t & Game)
{
    CNetReader r(Data, Size);
    if (!ReadHeader(r, Sub_BoardRequest))
    {
        return false;
    }
    ReadTicket(r, Ticket);
    Nonce = r.U32();
    Game = r.U16();
    return !r.Bad();
}

// Boards that would push the packet past MaxBoardsPacket are left out (ten
// boards of three full rows fit with room to spare)
inline void EncodeBoards(std::vector<uint8_t> & Packet, uint32_t Nonce, uint8_t Reason, const BOARDS & Boards)
{
    Packet.clear();
    CNetWriter w(Packet);
    WriteHeader(w, Sub_Boards);
    w.U32(Nonce);
    w.U8(Reason);
    w.U16(Boards.Game);
    w.U64(Boards.Version);
    size_t CountAt = Packet.size();
    w.U8(0);
    size_t Count = 0;
    for (size_t i = 0; i < Boards.Boards.size() && Count < 255; i++)
    {
        size_t Before = Packet.size();
        WriteBoard(w, Boards.Boards[i]);
        if (Packet.size() > MaxBoardsPacket)
        {
            Packet.resize(Before);
            break;
        }
        Count++;
    }
    Packet[CountAt] = (uint8_t)Count;
}
inline bool DecodeBoards(const uint8_t * Data, size_t Size, uint32_t & Nonce, uint8_t & Reason, BOARDS & Boards)
{
    CNetReader r(Data, Size);
    if (!ReadHeader(r, Sub_Boards))
    {
        return false;
    }
    Nonce = r.U32();
    Reason = r.U8();
    Boards.Game = r.U16();
    Boards.Version = r.U64();
    size_t Count = r.U8();
    Boards.Boards.clear();
    if (r.Bad())
    {
        return false;
    }
    for (size_t i = 0; i < Count; i++)
    {
        BOARD Board;
        if (!ReadBoard(r, Board))
        {
            return false;
        }
        Boards.Boards.push_back(Board);
    }
    return true;
}
} // namespace NetplayScores
