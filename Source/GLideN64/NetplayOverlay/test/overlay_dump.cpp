// Offline check of the netplay high-score text, for machines without Windows or a graphics card.
//
// Runs the very layout code the plugin uses (NetplayOverlayLayout.cpp + the generated letter sheet) for a
// set of sample overlays, checks a few rules, and writes for each one the list of textured rectangles the
// plugin would hand to OpenGL, plus the sheet textures. composite.py then paints those rectangles over
// real captures of the game the way the plugin's shader and blending would. See run_tests.sh.

#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "../NetplayOverlayFont.h"
#include "../NetplayOverlayLayout.h"

using namespace NetplayOverlayLayout;

static int g_Failures = 0;

#define CHECK(Condition, ...)                      \
    do                                             \
    {                                              \
        if (!(Condition))                          \
        {                                          \
            g_Failures += 1;                       \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                   \
            printf("\n");                          \
        }                                          \
    } while (0)

struct SAMPLE_ROW
{
    const char * Name;
    const char * Score;
    const char * Unit;
    bool IsNew;
};

static void SetField(char * Field, size_t FieldSize, const char * Text)
{
    // Like a careless caller: fills the field to the brim with no zero byte when the text is that long
    memset(Field, 0, FieldSize);
    size_t Len = strlen(Text);
    memcpy(Field, Text, Len < FieldSize ? Len : FieldSize);
}

static NETPLAY_OVERLAY MakeOverlay(uint32_t Layout, int32_t CentreX, int32_t CentreY, const SAMPLE_ROW * Rows, uint32_t RowCount,
                                   uint32_t Opacity = 255, uint32_t Pulse = 0)
{
    NETPLAY_OVERLAY Overlay;
    memset(&Overlay, 0, sizeof(Overlay));
    Overlay.Size = sizeof(Overlay);
    Overlay.Visible = 1;
    Overlay.Layout = Layout;
    Overlay.CentreX = CentreX;
    Overlay.CentreY = CentreY;
    Overlay.Opacity = Opacity;
    Overlay.Pulse = Pulse;
    Overlay.RowCount = RowCount;
    SetField(Overlay.Heading, sizeof(Overlay.Heading), "WORLD BEST");
    SetField(Overlay.EmptyText, sizeof(Overlay.EmptyText), "No scores yet");
    for (uint32_t i = 0; i < RowCount && i < 3; i++)
    {
        SetField(Overlay.Rows[i].Name, sizeof(Overlay.Rows[i].Name), Rows[i].Name);
        SetField(Overlay.Rows[i].Score, sizeof(Overlay.Rows[i].Score), Rows[i].Score);
        SetField(Overlay.Rows[i].Unit, sizeof(Overlay.Rows[i].Unit), Rows[i].Unit);
        Overlay.Rows[i].IsNew = Rows[i].IsNew ? 1 : 0;
    }
    return Overlay;
}

static bool WriteList(const std::string & Path, const DRAWLIST & List, int Width, int Height)
{
    FILE * File = fopen(Path.c_str(), "w");
    if (File == nullptr)
    {
        return false;
    }
    const NetplayOverlayFont::LEVEL & Level = NetplayOverlayFont::g_Levels[List.Level];
    fprintf(File, "picture %d %d\n", Width, Height);
    fprintf(File, "level %d texture %d %d\n", List.Level, Level.Width, Level.Height * 3);
    fprintf(File, "bounds %.3f %.3f %.3f %.3f\n", List.Bounds[0], List.Bounds[1], List.Bounds[2], List.Bounds[3]);
    for (size_t b = 0; b < List.Batches.size(); b++)
    {
        const BATCH & Batch = List.Batches[b];
        fprintf(File, "batch %.6f %.6f %.6f %.6f %u\n", Batch.Red, Batch.Green, Batch.Blue, Batch.Alpha, (unsigned)Batch.Quads.size());
        for (size_t q = 0; q < Batch.Quads.size(); q++)
        {
            const QUAD & Quad = Batch.Quads[q];
            fprintf(File, "%.4f %.4f %.4f %.4f %.2f %.2f %.2f %.2f\n", Quad.X0, Quad.Y0, Quad.X1, Quad.Y1, Quad.U0, Quad.V0, Quad.U1,
                    Quad.V1);
        }
    }
    fclose(File);
    return true;
}

// Lays one sample out, checks it stays on the picture and inside the size the design allows, writes it
static void Sample(const std::string & OutDir, const char * Name, const NETPLAY_OVERLAY & Overlay, int Width, int Height,
                   float MaxWidth, float MaxHeight, bool CentredX = true)
{
    DRAWLIST List;
    bool Drawn = Build(Overlay, Width, Height, NetplayOverlayFont::LEVEL_COUNT - 1, List);
    CHECK(Drawn, "%s: nothing to draw", Name);
    if (!Drawn)
    {
        return;
    }
    CHECK(List.Bounds[0] >= 0.0f && List.Bounds[1] >= 0.0f && List.Bounds[2] <= 640.0f && List.Bounds[3] <= 480.0f,
          "%s: runs off the picture (%.1f %.1f %.1f %.1f)", Name, List.Bounds[0], List.Bounds[1], List.Bounds[2], List.Bounds[3]);
    float TextWidth = List.BoundsNoTag[2] - List.BoundsNoTag[0];
    float TextHeight = List.BoundsNoTag[3] - List.BoundsNoTag[1];
    CHECK(TextWidth <= MaxWidth, "%s: %.1f wide, limit %.1f", Name, TextWidth, MaxWidth);
    CHECK(TextHeight <= MaxHeight, "%s: %.1f high, limit %.1f", Name, TextHeight, MaxHeight);
    // Centred on its anchor (the NEW! tag hangs outside and does not count)
    float MidX = (List.BoundsNoTag[0] + List.BoundsNoTag[2]) * 0.5f;
    float MidY = (List.BoundsNoTag[1] + List.BoundsNoTag[3]) * 0.5f;
    // (in the line layout the places are centred, not the ink: a long name on one side shifts the ink)
    CHECK(!CentredX || (MidX > (float)Overlay.CentreX - 3.0f && MidX < (float)Overlay.CentreX + 3.0f), "%s: centre x %.1f, wanted %d",
          Name, MidX, Overlay.CentreX);
    CHECK(MidY > (float)Overlay.CentreY - 5.0f && MidY < (float)Overlay.CentreY + 5.0f, "%s: centre y %.1f, wanted %d", Name, MidY,
          Overlay.CentreY);
    // Every rectangle must take its letter from inside the texture
    const NetplayOverlayFont::LEVEL & Level = NetplayOverlayFont::g_Levels[List.Level];
    size_t Quads = 0;
    for (size_t b = 0; b < List.Batches.size(); b++)
    {
        for (size_t q = 0; q < List.Batches[b].Quads.size(); q++)
        {
            const QUAD & Quad = List.Batches[b].Quads[q];
            Quads += 1;
            CHECK(Quad.U0 >= 0.0f && Quad.U1 <= (float)Level.Width && Quad.V0 >= 0.0f && Quad.V1 <= (float)(Level.Height * 3) &&
                      Quad.U0 < Quad.U1 && Quad.V0 < Quad.V1 && Quad.X0 < Quad.X1 && Quad.Y0 < Quad.Y1,
                  "%s: bad rectangle", Name);
        }
    }
    printf("%-28s %4dx%-4d sheet %dx  %3u rectangles  text %.1f x %.1f at (%.1f, %.1f)\n", Name, Width, Height, Level.Scale,
           (unsigned)Quads, TextWidth, TextHeight, MidX, MidY);
    CHECK(WriteList(OutDir + "/" + Name + ".txt", List, Width, Height), "%s: can not write", Name);
}

int main(int argc, char ** argv)
{
    if (argc < 2)
    {
        printf("usage: overlay_dump <output folder>\n");
        return 2;
    }
    std::string OutDir = argv[1];

    // ---- The sheets ----
    for (int Level = 0; Level < NetplayOverlayFont::LEVEL_COUNT; Level++)
    {
        std::vector<uint8_t> Texels;
        int Width = 0, Height = 0;
        bool Ok = BuildTexture(Level, Texels, Width, Height);
        CHECK(Ok, "sheet %d does not unpack", Level);
        CHECK(Width == NetplayOverlayFont::g_Levels[Level].Width && Height == NetplayOverlayFont::g_Levels[Level].Height * 3,
              "sheet %d has the wrong size", Level);
        CHECK(Texels.size() == (size_t)Width * (size_t)Height, "sheet %d has the wrong number of texels", Level);
        if (!Ok)
        {
            continue;
        }
        char Path[512];
        snprintf(Path, sizeof(Path), "%s/sheet_%d.pgm", OutDir.c_str(), Level);
        FILE * File = fopen(Path, "wb");
        CHECK(File != nullptr, "can not write %s", Path);
        if (File != nullptr)
        {
            fprintf(File, "P5\n%d %d\n255\n", Width, Height);
            fwrite(&Texels[0], 1, Texels.size(), File);
            fclose(File);
        }
        // Every character the texts need must have a picture at every size that is used for text
        const char * Needed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.,'\"!-:;?";
        for (int Size = 0; Size < NetplayOverlayFont::SIZE_TAG; Size++)
        {
            for (const char * Ch = Needed; *Ch != '\0'; Ch++)
            {
                CHECK(NetplayOverlayFont::g_Levels[Level].Glyphs[Size][(unsigned char)*Ch].W > 0, "sheet %d size %d lacks '%c'", Level,
                      Size, *Ch);
            }
            CHECK(NetplayOverlayFont::g_Sizes[Size].Advance[' '] > 0.0f, "size %d has no space", Size);
        }
    }
    {
        // Damaged data must be refused, not read past its end
        const NetplayOverlayFont::LEVEL & Level = NetplayOverlayFont::g_Levels[0];
        std::vector<uint8_t> Out;
        size_t Size = (size_t)Level.Width * (size_t)Level.Height;
        CHECK(UnpackSheet(Level.Packed, Level.PackedSize, Out, Size), "sheet 0 should unpack");
        CHECK(!UnpackSheet(Level.Packed, Level.PackedSize - 1, Out, Size), "cut-off sheet accepted");
        CHECK(!UnpackSheet(Level.Packed, Level.PackedSize, Out, Size - 1), "sheet bigger than its texture accepted");
        std::vector<uint8_t> Dummy;
        int DummyWidth = 0, DummyHeight = 0;
        CHECK(!BuildTexture(-1, Dummy, DummyWidth, DummyHeight), "level -1 accepted");
        CHECK(!BuildTexture(NetplayOverlayFont::LEVEL_COUNT, Dummy, DummyWidth, DummyHeight), "level past the last accepted");
    }

    // ---- Sample overlays ----
    const SAMPLE_ROW Three[3] = { { "AceTrainer", "14", "", false }, { "MistyFan99", "12", "", true }, { "Player3", "11", "", false } };
    const SAMPLE_ROW Points[3] = { { "AceTrainer", "9120", "Points", false }, { "MistyFan99", "8800", "Points", true }, { "Player3", "8450", "Points", false } };
    const SAMPLE_ROW Sushi[3] = { { "AceTrainer", "7450", "", false }, { "MistyFan99", "6980", "", true }, { "Player3", "6120", "", false } };
    const SAMPLE_ROW NewFirst[3] = { { "Ana", "15", "", true }, { "AceTrainer", "14", "", false }, { "Ben", "11", "", false } };
    const SAMPLE_ROW Long[3] = { { "WWWWWWWWWWWWWWWW", "20000", "Points", true }, { "MistyFan99Player", "19900", "Points", false }, { "iiiiiiiiiiiiiiii", "100", "Points", false } };
    const SAMPLE_ROW LongNoUnit[3] = { { "Abcdefghijklmnop", "99", "", false }, { "MMMMMMMMMMMMMMMM", "98", "", true }, { "Player3", "7", "", false } };
    const SAMPLE_ROW Short[3] = { { "Ana", "999", "", false }, { "Ben", "5", "", true }, { "Cy", "1", "", false } };

    const float BlockW = 300.0f + 8.0f; // The design's limit plus outline and soft edge on both sides
    const float BlockH = 120.0f;
    const float LineW = 3.0f * 197.0f;
    const float LineH = 64.0f;

    // Block layout with 3, 2, 1 and 0 rows (Furret's Frolic anchor)
    Sample(OutDir, "block-3-rows", MakeOverlay(0, 320, 330, Three, 3), 640, 480, BlockW, BlockH);
    Sample(OutDir, "block-2-rows", MakeOverlay(0, 320, 330, Three, 2), 640, 480, BlockW, BlockH);
    Sample(OutDir, "block-1-row", MakeOverlay(0, 320, 330, Three, 1), 640, 480, BlockW, BlockH);
    Sample(OutDir, "block-0-rows", MakeOverlay(0, 320, 330, Three, 0), 640, 480, BlockW, BlockH);
    // A new record in first place, at the bottom and the top of the tag's pulse, and half faded in
    Sample(OutDir, "block-new-record-pulse-0", MakeOverlay(0, 320, 330, NewFirst, 3, 255, 0), 640, 480, BlockW, BlockH);
    Sample(OutDir, "block-new-record-pulse-128", MakeOverlay(0, 320, 330, NewFirst, 3, 255, 128), 640, 480, BlockW, BlockH);
    Sample(OutDir, "block-half-faded", MakeOverlay(0, 320, 330, Three, 3, 128, 64), 640, 480, BlockW, BlockH);
    // Scores with a unit (Eager Eevee anchor), 16-character nicknames with and without a unit
    Sample(OutDir, "block-points", MakeOverlay(0, 320, 290, Points, 3), 640, 480, BlockW, BlockH);
    Sample(OutDir, "block-16-char-names-points", MakeOverlay(0, 320, 290, Long, 3), 640, 480, BlockW, BlockH);
    Sample(OutDir, "block-16-char-names", MakeOverlay(0, 320, 330, LongNoUnit, 3), 640, 480, BlockW, BlockH);
    Sample(OutDir, "block-short-names", MakeOverlay(0, 320, 330, Short, 3), 640, 480, BlockW, BlockH);
    // Line layout (Sushi-Go-Round and Delibird's Delivery anchors)
    Sample(OutDir, "line-3-rows", MakeOverlay(1, 320, 322, Sushi, 3), 640, 480, LineW, LineH, false);
    Sample(OutDir, "line-2-rows", MakeOverlay(1, 320, 322, Sushi, 2), 640, 480, LineW, LineH, false);
    Sample(OutDir, "line-1-row", MakeOverlay(1, 320, 322, NewFirst, 1), 640, 480, LineW, LineH, false);
    Sample(OutDir, "line-0-rows", MakeOverlay(1, 320, 322, Sushi, 0), 640, 480, LineW, LineH, false);
    Sample(OutDir, "line-points", MakeOverlay(1, 320, 444, Points, 3), 640, 480, LineW, LineH, false);
    Sample(OutDir, "line-16-char-names", MakeOverlay(1, 320, 444, Long, 3), 640, 480, LineW, LineH, false);
    Sample(OutDir, "line-short-new-middle", MakeOverlay(1, 320, 322, Short, 3, 255, 128), 640, 480, LineW, LineH, false);
    // Other window sizes: the same overlay must sit on the same spot of the picture
    Sample(OutDir, "size-320x240-block", MakeOverlay(0, 320, 330, Three, 3), 320, 240, BlockW, BlockH);
    Sample(OutDir, "size-800x600-block", MakeOverlay(0, 320, 330, Three, 3), 800, 600, BlockW, BlockH);
    Sample(OutDir, "size-960x720-block", MakeOverlay(0, 320, 330, Three, 3), 960, 720, BlockW, BlockH);
    Sample(OutDir, "size-1440x1080-block", MakeOverlay(0, 320, 330, Three, 3), 1440, 1080, BlockW, BlockH);
    Sample(OutDir, "size-1440x1080-line", MakeOverlay(1, 320, 444, Points, 3), 1440, 1080, LineW, LineH, false);
    Sample(OutDir, "size-2880x2160-block", MakeOverlay(0, 320, 330, Long, 3), 2880, 2160, BlockW, BlockH);

    // ---- Cases that must draw nothing or must not crash ----
    {
        DRAWLIST List;
        NETPLAY_OVERLAY Hidden = MakeOverlay(0, 320, 330, Three, 3);
        Hidden.Visible = 0;
        CHECK(!Build(Hidden, 640, 480, 2, List) && List.Batches.empty(), "hidden overlay draws");
        NETPLAY_OVERLAY Clear = MakeOverlay(0, 320, 330, Three, 3, 0);
        CHECK(!Build(Clear, 640, 480, 2, List) && List.Batches.empty(), "fully transparent overlay draws");
        NETPLAY_OVERLAY Visible = MakeOverlay(0, 320, 330, Three, 3);
        CHECK(!Build(Visible, 0, 0, 2, List), "draws on a picture with no size");

        // A row count past 3 is treated as 3; odd bytes become '?' and nothing reads past a field
        NETPLAY_OVERLAY Odd = MakeOverlay(0, 320, 330, Three, 3);
        Odd.RowCount = 77;
        memset(Odd.Rows[0].Name, '\xE9', sizeof(Odd.Rows[0].Name));
        memset(Odd.Rows[1].Score, '9', sizeof(Odd.Rows[1].Score));
        memset(Odd.Rows[2].Unit, '#', sizeof(Odd.Rows[2].Unit));
        memset(Odd.Heading, 'W', sizeof(Odd.Heading));
        CHECK(Build(Odd, 640, 480, 2, List), "odd overlay draws nothing");
        size_t Quads = 0;
        for (size_t b = 0; b < List.Batches.size(); b++)
        {
            Quads += List.Batches[b].Quads.size();
        }
        // 32 heading letters, 3 x "N.", names of 20, 10 and 7, scores of 2, 16 and 2, one unit of 12 and
        // one NEW! tag, each in three passes
        CHECK(Quads == 3 * (32 + 6 + 20 + 10 + 7 + 2 + 16 + 2 + 12 + 4), "odd overlay has %u rectangles", (unsigned)Quads);

        // A coarser sheet is used when the caller can not hold the finest one
        CHECK(PickLevel(1440, 1080, 2) == 2 && PickLevel(1440, 1080, 1) == 1 && PickLevel(640, 480, 2) == 0 &&
                  PickLevel(641, 480, 2) == 1 && PickLevel(1280, 960, 2) == 1 && PickLevel(4000, 3000, 2) == 2,
              "wrong sheet picked");
    }

    if (g_Failures != 0)
    {
        printf("%d check(s) FAILED\n", g_Failures);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}
