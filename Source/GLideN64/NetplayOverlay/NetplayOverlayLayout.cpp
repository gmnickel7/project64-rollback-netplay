// Layout of the netplay high-score text: see NetplayOverlayLayout.h.
//
// The look was decided by the owner on 2026-12-22: no box, cyan letters straight on the game picture in
// the style of the game's own score text, the row set in this match in white-gold with a small red NEW!
// tag that pulses. All positions below are in pixels of a 640x480 grid laid over the game picture.

#include "NetplayOverlayLayout.h"

#include <math.h>
#include <string.h>
#include <string>

#include "NetplayOverlayFont.h"

using namespace NetplayOverlayFont;

namespace
{

// ---- Look ----

enum
{
    COLOUR_CYAN = 0, // Normal text
    COLOUR_GOLD = 1, // The row set in this match
    COLOUR_RED = 2,  // The NEW! tag
    COLOUR_COUNT = 3,
};

struct COLOURS
{
    float Top[3];     // Letter colour at the top of a capital
    float Bottom[3];  // Letter colour at the baseline
    float Outline[3];
};

const COLOURS g_Colours[COLOUR_COUNT] =
{
    { { 215, 253, 255 }, { 40, 200, 245 }, { 0, 30, 70 } },
    { { 255, 254, 236 }, { 255, 226, 122 }, { 0, 30, 70 } },
    { { 255, 128, 112 }, { 226, 30, 40 }, { 92, 0, 12 } },
};

// The NEW! tag at the top of its pulse: this much bigger, and this far towards white
const float TAG_PULSE_GROW = 0.14f;
const float TAG_PULSE_LIGHTEN = 0.35f;

// ---- Measurements (grid pixels) ----

const float GRID_WIDTH = 640.0f;
const float GRID_HEIGHT = 480.0f;

// Block layout
const float BLOCK_MAX_WIDTH = 300.0f; // Outlines and the NEW! tag come on top of this
const float BLOCK_ROW_PITCH = 30.0f;  // Baseline to baseline
const float BLOCK_HEADING_GAP = 32.0f; // Heading baseline to the baseline of the first row
const float BLOCK_COLUMN_GAP = 22.0f; // Least space between the longest nickname and the scores
const float BLOCK_UNIT_GAP = 4.0f;    // Score to its unit
const float BLOCK_TAG_GAP = 5.0f;     // NEW! tag to the rank number

// Line layout
const float LINE_COLUMN_PITCH = 197.0f; // Centre to centre of two places
const float LINE_COLUMN_WIDTH = 188.0f; // Widest a place may get before its text is squeezed
const float LINE_HEADING_GAP = 19.0f;   // Heading baseline to nickname baseline
const float LINE_SCORE_GAP = 23.0f;     // Nickname baseline to score baseline

// "No scores yet"
const float EMPTY_GAP = 10.0f; // Heading baseline to the top of the capitals of the empty text

// A long nickname is squeezed sideways, never cut. Below this it would be unreadable, so past that the
// text is allowed to get wider than the limits above instead.
const float MIN_SQUEEZE = 0.45f;

// One character placed on the grid
struct ITEM
{
    int Size;
    unsigned char Ch;
    float PenX, Baseline;
    float ScaleX, ScaleY;
    int Colour;
    bool Tag;
};

// Text fields of the struct are not guaranteed to end in a zero byte
std::string FieldText(const char * Field, size_t FieldSize)
{
    size_t Len = 0;
    while (Len < FieldSize && Field[Len] != '\0')
    {
        Len += 1;
    }
    return std::string(Field, Len);
}

// The character that is drawn for Ch at this size: itself, '?' if the sheet does not have it, 0 if neither
unsigned char SheetChar(int Size, char Ch)
{
    unsigned char Code = (unsigned char)Ch;
    if (Code < 128 && g_Sizes[Size].Advance[Code] > 0.0f)
    {
        return Code;
    }
    return g_Sizes[Size].Advance[(unsigned char)'?'] > 0.0f ? (unsigned char)'?' : (unsigned char)0;
}

float TextWidth(int Size, const std::string & Text)
{
    float Width = 0.0f;
    for (size_t i = 0; i < Text.size(); i++)
    {
        unsigned char Code = SheetChar(Size, Text[i]);
        if (Code != 0)
        {
            Width += g_Sizes[Size].Advance[Code];
        }
    }
    return Width;
}

// Adds Text with its left end at X; returns the pen position after it
float AddText(std::vector<ITEM> & Items, int Size, const std::string & Text, float X, float Baseline, float ScaleX, float ScaleY,
              int Colour, bool Tag = false)
{
    for (size_t i = 0; i < Text.size(); i++)
    {
        unsigned char Code = SheetChar(Size, Text[i]);
        if (Code == 0)
        {
            continue;
        }
        ITEM Item;
        Item.Size = Size;
        Item.Ch = Code;
        Item.PenX = X;
        Item.Baseline = Baseline;
        Item.ScaleX = ScaleX;
        Item.ScaleY = ScaleY;
        Item.Colour = Colour;
        Item.Tag = Tag;
        Items.push_back(Item);
        X += g_Sizes[Size].Advance[Code] * ScaleX;
    }
    return X;
}

// Text centred on CentreX, squeezed sideways if it is wider than MaxWidth
void AddCentred(std::vector<ITEM> & Items, int Size, const std::string & Text, float CentreX, float Baseline, float MaxWidth,
                int Colour)
{
    float Width = TextWidth(Size, Text);
    float Squeeze = 1.0f;
    if (Width > MaxWidth && Width > 0.0f)
    {
        Squeeze = MaxWidth / Width;
        if (Squeeze < MIN_SQUEEZE)
        {
            Squeeze = MIN_SQUEEZE;
        }
    }
    AddText(Items, Size, Text, CentreX - Width * Squeeze * 0.5f, Baseline, Squeeze, 1.0f, Colour);
}

// 0 at the bottom of the pulse, 1 at the top; one full swing per 256 steps of the caller's counter
float PulseAmount(uint32_t Pulse)
{
    return 0.5f - 0.5f * cosf((float)(Pulse & 255) * (6.2831853f / 256.0f));
}

// The NEW! tag, grown around its own centre. Right is its right edge and CapTop the top of its capitals,
// both at rest.
void AddTag(std::vector<ITEM> & Items, float Right, float CapTop, uint32_t Pulse)
{
    const SIZE_METRICS & Tag = g_Sizes[SIZE_TAG];
    const std::string Text = "NEW!";
    float Width = TextWidth(SIZE_TAG, Text);
    float Scale = 1.0f + TAG_PULSE_GROW * PulseAmount(Pulse);
    float CentreX = Right - Width * 0.5f;
    float CentreY = CapTop + Tag.CapHeight * 0.5f;
    AddText(Items, SIZE_TAG, Text, CentreX - Width * Scale * 0.5f, CentreY + Tag.CapHeight * Scale * 0.5f, Scale, Scale, COLOUR_RED,
            true);
}

std::string RankText(uint32_t Row)
{
    std::string Text;
    Text += (char)('1' + Row);
    Text += '.';
    return Text;
}

// Heading with "No scores yet" under it; the same in both layouts apart from the heading's size
void LayoutEmpty(const NETPLAY_OVERLAY & Overlay, int HeadingSize, std::vector<ITEM> & Items)
{
    const SIZE_METRICS & Heading = g_Sizes[HeadingSize];
    const SIZE_METRICS & Empty = g_Sizes[SIZE_LINE_SCORE];
    float Height = Heading.CapHeight + EMPTY_GAP + Empty.CapHeight;
    float HeadingBaseline = (float)Overlay.CentreY - Height * 0.5f + Heading.CapHeight;
    float CentreX = (float)Overlay.CentreX;
    AddCentred(Items, HeadingSize, FieldText(Overlay.Heading, sizeof(Overlay.Heading)), CentreX, HeadingBaseline, BLOCK_MAX_WIDTH,
               COLOUR_CYAN);
    AddCentred(Items, SIZE_LINE_SCORE, FieldText(Overlay.EmptyText, sizeof(Overlay.EmptyText)), CentreX,
               HeadingBaseline + EMPTY_GAP + Empty.CapHeight, BLOCK_MAX_WIDTH, COLOUR_CYAN);
}

// Heading, then one row per place: rank and nickname on the left, score in bigger digits on the right with
// its unit in small letters after it (the look of the game's own "1300 Points")
void LayoutBlock(const NETPLAY_OVERLAY & Overlay, uint32_t Rows, std::vector<ITEM> & Items)
{
    const SIZE_METRICS & Row = g_Sizes[SIZE_ROW];
    const SIZE_METRICS & Heading = g_Sizes[SIZE_HEADING];

    std::string Name[3], Score[3], Unit[3];
    float NameWidth[3], ScoreWidth[3];
    float RankColumn = 0.0f, MaxName = 0.0f, MaxScore = 0.0f, MaxUnit = 0.0f;
    for (uint32_t i = 0; i < Rows; i++)
    {
        Name[i] = FieldText(Overlay.Rows[i].Name, sizeof(Overlay.Rows[i].Name));
        Score[i] = FieldText(Overlay.Rows[i].Score, sizeof(Overlay.Rows[i].Score));
        Unit[i] = FieldText(Overlay.Rows[i].Unit, sizeof(Overlay.Rows[i].Unit));
        NameWidth[i] = TextWidth(SIZE_ROW, Name[i]);
        ScoreWidth[i] = TextWidth(SIZE_SCORE, Score[i]);
        float RankWidth = TextWidth(SIZE_ROW, RankText(i) + " ");
        float UnitWidth = TextWidth(SIZE_SMALL, Unit[i]);
        RankColumn = RankWidth > RankColumn ? RankWidth : RankColumn;
        MaxName = NameWidth[i] > MaxName ? NameWidth[i] : MaxName;
        MaxScore = ScoreWidth[i] > MaxScore ? ScoreWidth[i] : MaxScore;
        MaxUnit = UnitWidth > MaxUnit ? UnitWidth : MaxUnit;
    }
    float UnitGap = MaxUnit > 0.0f ? BLOCK_UNIT_GAP : 0.0f;

    // The block is only as wide as its longest nickname and score. If that is too wide, the nickname
    // column gives way: nicknames longer than what is left are squeezed sideways to fit it.
    float Fixed = RankColumn + BLOCK_COLUMN_GAP + MaxScore + UnitGap + MaxUnit;
    float NameColumn = MaxName;
    if (Fixed + NameColumn > BLOCK_MAX_WIDTH)
    {
        NameColumn = BLOCK_MAX_WIDTH - Fixed;
        if (NameColumn < MaxName * MIN_SQUEEZE)
        {
            NameColumn = MaxName * MIN_SQUEEZE;
        }
    }
    float Width = Fixed + NameColumn;
    float Left = (float)Overlay.CentreX - Width * 0.5f;

    float Height = Heading.CapHeight + BLOCK_HEADING_GAP + (float)(Rows - 1) * BLOCK_ROW_PITCH;
    float HeadingBaseline = (float)Overlay.CentreY - Height * 0.5f + Heading.CapHeight;
    AddCentred(Items, SIZE_HEADING, FieldText(Overlay.Heading, sizeof(Overlay.Heading)), (float)Overlay.CentreX, HeadingBaseline,
               BLOCK_MAX_WIDTH, COLOUR_CYAN);

    float ScoreRight = Left + RankColumn + NameColumn + BLOCK_COLUMN_GAP + MaxScore;
    for (uint32_t i = 0; i < Rows; i++)
    {
        float Baseline = HeadingBaseline + BLOCK_HEADING_GAP + (float)i * BLOCK_ROW_PITCH;
        int Colour = Overlay.Rows[i].IsNew != 0 ? COLOUR_GOLD : COLOUR_CYAN;
        float Squeeze = NameWidth[i] > NameColumn ? NameColumn / NameWidth[i] : 1.0f;
        AddText(Items, SIZE_ROW, RankText(i), Left, Baseline, 1.0f, 1.0f, Colour);
        AddText(Items, SIZE_ROW, Name[i], Left + RankColumn, Baseline, Squeeze, 1.0f, Colour);
        AddText(Items, SIZE_SCORE, Score[i], ScoreRight - ScoreWidth[i], Baseline, 1.0f, 1.0f, Colour);
        AddText(Items, SIZE_SMALL, Unit[i], ScoreRight + UnitGap, Baseline, 1.0f, 1.0f, Colour);
        if (Overlay.Rows[i].IsNew != 0)
        {
            // Left of the rank, raised so it sits at the top corner of the row
            AddTag(Items, Left - BLOCK_TAG_GAP, Baseline - Row.CapHeight - 2.0f, Overlay.Pulse);
        }
    }
}

// Heading, then the places side by side with the nickname over the score: for crowded screens
void LayoutLine(const NETPLAY_OVERLAY & Overlay, uint32_t Rows, std::vector<ITEM> & Items)
{
    const SIZE_METRICS & Heading = g_Sizes[SIZE_SMALL];
    const SIZE_METRICS & NameSize = g_Sizes[SIZE_SMALL];
    const SIZE_METRICS & Tag = g_Sizes[SIZE_TAG];

    float CentreX = (float)Overlay.CentreX;
    float Height = Heading.CapHeight + LINE_HEADING_GAP + LINE_SCORE_GAP;
    float HeadingBaseline = (float)Overlay.CentreY - Height * 0.5f + Heading.CapHeight;
    float NameBaseline = HeadingBaseline + LINE_HEADING_GAP;
    float ScoreBaseline = NameBaseline + LINE_SCORE_GAP;

    std::string HeadingText = FieldText(Overlay.Heading, sizeof(Overlay.Heading));
    float HeadingWidth = TextWidth(SIZE_SMALL, HeadingText);
    if (HeadingWidth > LINE_COLUMN_WIDTH)
    {
        HeadingWidth = LINE_COLUMN_WIDTH;
    }
    AddCentred(Items, SIZE_SMALL, HeadingText, CentreX, HeadingBaseline, LINE_COLUMN_WIDTH, COLOUR_CYAN);

    for (uint32_t i = 0; i < Rows; i++)
    {
        float ColumnCentre = CentreX + ((float)i - (float)(Rows - 1) * 0.5f) * LINE_COLUMN_PITCH;
        int Colour = Overlay.Rows[i].IsNew != 0 ? COLOUR_GOLD : COLOUR_CYAN;

        // "1. Nickname": only the nickname gives way when it is too wide
        std::string Rank = RankText(i) + " ";
        std::string Name = FieldText(Overlay.Rows[i].Name, sizeof(Overlay.Rows[i].Name));
        float RankWidth = TextWidth(SIZE_SMALL, Rank);
        float NameWidth = TextWidth(SIZE_SMALL, Name);
        float Squeeze = 1.0f;
        if (RankWidth + NameWidth > LINE_COLUMN_WIDTH && NameWidth > 0.0f)
        {
            Squeeze = (LINE_COLUMN_WIDTH - RankWidth) / NameWidth;
            if (Squeeze < MIN_SQUEEZE)
            {
                Squeeze = MIN_SQUEEZE;
            }
        }
        float NameLeft = ColumnCentre - (RankWidth + NameWidth * Squeeze) * 0.5f;
        float Pen = AddText(Items, SIZE_SMALL, Rank, NameLeft, NameBaseline, 1.0f, 1.0f, Colour);
        AddText(Items, SIZE_SMALL, Name, Pen, NameBaseline, Squeeze, 1.0f, Colour);

        // "9120 Points" under it
        std::string Score = FieldText(Overlay.Rows[i].Score, sizeof(Overlay.Rows[i].Score));
        std::string Unit = FieldText(Overlay.Rows[i].Unit, sizeof(Overlay.Rows[i].Unit));
        if (!Unit.empty())
        {
            Score += " " + Unit;
        }
        AddCentred(Items, SIZE_LINE_SCORE, Score, ColumnCentre, ScoreBaseline, LINE_COLUMN_WIDTH, Colour);

        if (Overlay.Rows[i].IsNew != 0)
        {
            // Above the left end of the nickname. The heading can be in the way there: a place right
            // under the heading gets its tag just left of the heading, a place to the right of the
            // centre (two places) just right of it, which is still above its own nickname.
            float TagWidth = TextWidth(SIZE_TAG, "NEW!");
            float Right = NameLeft + 8.0f;
            float HeadingLeft = CentreX - HeadingWidth * 0.5f;
            float HeadingRight = CentreX + HeadingWidth * 0.5f;
            if (Right > HeadingLeft - 7.0f && Right - TagWidth < HeadingRight + 7.0f)
            {
                Right = ColumnCentre > CentreX + 1.0f ? HeadingRight + 7.0f + TagWidth : HeadingLeft - 7.0f;
            }
            AddTag(Items, Right, NameBaseline - NameSize.CapHeight - 4.0f - Tag.CapHeight, Overlay.Pulse);
        }
    }
}

void GrowBounds(float Bounds[4], float X0, float Y0, float X1, float Y1)
{
    Bounds[0] = X0 < Bounds[0] ? X0 : Bounds[0];
    Bounds[1] = Y0 < Bounds[1] ? Y0 : Bounds[1];
    Bounds[2] = X1 > Bounds[2] ? X1 : Bounds[2];
    Bounds[3] = Y1 > Bounds[3] ? Y1 : Bounds[3];
}

} // namespace

namespace NetplayOverlayLayout
{

int PickLevel(int PictureWidth, int PictureHeight, int MaxLevel)
{
    if (MaxLevel < 0)
    {
        MaxLevel = 0;
    }
    if (MaxLevel > LEVEL_COUNT - 1)
    {
        MaxLevel = LEVEL_COUNT - 1;
    }
    float ScaleX = (float)PictureWidth / GRID_WIDTH;
    float ScaleY = (float)PictureHeight / GRID_HEIGHT;
    float Scale = ScaleX > ScaleY ? ScaleX : ScaleY;
    for (int i = 0; i < MaxLevel; i++)
    {
        // Shrinking a finer sheet a little stays sharp, stretching a coarser one does not
        if ((float)g_Levels[i].Scale >= Scale * 0.999f)
        {
            return i;
        }
    }
    return MaxLevel;
}

bool Build(const NETPLAY_OVERLAY & Overlay, int PictureWidth, int PictureHeight, int MaxLevel, DRAWLIST & List)
{
    List.Level = 0;
    List.Batches.clear();
    for (int i = 0; i < 4; i++)
    {
        List.Bounds[i] = 0.0f;
        List.BoundsNoTag[i] = 0.0f;
    }
    if (Overlay.Visible == 0 || Overlay.Opacity == 0 || PictureWidth <= 0 || PictureHeight <= 0)
    {
        return false;
    }

    std::vector<ITEM> Items;
    Items.reserve(128);
    uint32_t Rows = Overlay.RowCount > 3 ? 3 : Overlay.RowCount;
    if (Rows == 0)
    {
        LayoutEmpty(Overlay, Overlay.Layout == 1 ? (int)SIZE_SMALL : (int)SIZE_HEADING, Items);
    }
    else if (Overlay.Layout == 1)
    {
        LayoutLine(Overlay, Rows, Items);
    }
    else
    {
        LayoutBlock(Overlay, Rows, Items);
    }

    // Batches in drawing order. Every outline goes down before any letter so that the outline of one
    // letter never covers its neighbour. A letter is drawn twice: once whole in its top colour, then
    // again in its bottom colour from the sheet copy that fades in towards the baseline, which gives the
    // soft top-to-bottom shade without needing a colour per corner.
    float Opacity = (float)(Overlay.Opacity > 255 ? 255 : Overlay.Opacity) / 255.0f;
    float Lighten = TAG_PULSE_LIGHTEN * PulseAmount(Overlay.Pulse);
    List.Batches.resize(3 * COLOUR_COUNT);
    for (int Layer = 0; Layer < 3; Layer++)
    {
        for (int Colour = 0; Colour < COLOUR_COUNT; Colour++)
        {
            const COLOURS & Set = g_Colours[Colour];
            const float * Rgb = Layer == 0 ? Set.Outline : (Layer == 1 ? Set.Top : Set.Bottom);
            float Mix = (Colour == COLOUR_RED && Layer != 0) ? Lighten : 0.0f;
            BATCH & Batch = List.Batches[Layer * COLOUR_COUNT + Colour];
            Batch.Red = (Rgb[0] + (255.0f - Rgb[0]) * Mix) / 255.0f;
            Batch.Green = (Rgb[1] + (255.0f - Rgb[1]) * Mix) / 255.0f;
            Batch.Blue = (Rgb[2] + (255.0f - Rgb[2]) * Mix) / 255.0f;
            Batch.Alpha = Opacity;
        }
    }

    List.Level = PickLevel(PictureWidth, PictureHeight, MaxLevel);
    const LEVEL & Level = g_Levels[List.Level];
    float GridX = (float)PictureWidth / GRID_WIDTH;
    float GridY = (float)PictureHeight / GRID_HEIGHT;
    float Bounds[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
    float BoundsNoTag[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
    for (size_t i = 0; i < Items.size(); i++)
    {
        const ITEM & Item = Items[i];
        const GLYPH & Glyph = Level.Glyphs[Item.Size][Item.Ch];
        if (Glyph.W == 0 || Glyph.H == 0)
        {
            continue;
        }
        // Picture pixels per sheet texel
        float StepX = GridX / (float)Level.Scale * Item.ScaleX;
        float StepY = GridY / (float)Level.Scale * Item.ScaleY;
        float PenX = Item.PenX * GridX;
        float Baseline = Item.Baseline * GridY;
        // When the sheet matches the picture texel for pixel, put the letter on whole pixels so it is
        // drawn exactly as it was made; at any other scale rounding would only make the spacing uneven
        if (fabsf(StepX - 1.0f) < 0.01f)
        {
            PenX = floorf(PenX + 0.5f);
        }
        if (fabsf(StepY - 1.0f) < 0.01f)
        {
            Baseline = floorf(Baseline + 0.5f);
        }
        QUAD Quad;
        Quad.X0 = PenX + (float)Glyph.BearX * StepX;
        Quad.Y0 = Baseline + (float)Glyph.BearY * StepY;
        Quad.X1 = Quad.X0 + (float)Glyph.W * StepX;
        Quad.Y1 = Quad.Y0 + (float)Glyph.H * StepY;
        Quad.U0 = (float)Glyph.X;
        Quad.U1 = (float)(Glyph.X + Glyph.W);
        for (int Layer = 0; Layer < 3; Layer++)
        {
            Quad.V0 = (float)(Glyph.Y + Layer * Level.Height);
            Quad.V1 = (float)(Glyph.Y + Glyph.H + Layer * Level.Height);
            List.Batches[Layer * COLOUR_COUNT + Item.Colour].Quads.push_back(Quad);
        }
        GrowBounds(Bounds, Quad.X0 / GridX, Quad.Y0 / GridY, Quad.X1 / GridX, Quad.Y1 / GridY);
        if (!Item.Tag)
        {
            GrowBounds(BoundsNoTag, Quad.X0 / GridX, Quad.Y0 / GridY, Quad.X1 / GridX, Quad.Y1 / GridY);
        }
    }

    // Drop the colours that are not used this time
    std::vector<BATCH> Used;
    for (size_t i = 0; i < List.Batches.size(); i++)
    {
        if (!List.Batches[i].Quads.empty())
        {
            Used.push_back(BATCH());
            Used.back().Red = List.Batches[i].Red;
            Used.back().Green = List.Batches[i].Green;
            Used.back().Blue = List.Batches[i].Blue;
            Used.back().Alpha = List.Batches[i].Alpha;
            Used.back().Quads.swap(List.Batches[i].Quads);
        }
    }
    List.Batches.swap(Used);
    if (List.Batches.empty())
    {
        return false;
    }
    for (int i = 0; i < 4; i++)
    {
        List.Bounds[i] = Bounds[i];
        List.BoundsNoTag[i] = BoundsNoTag[i] < 1e8f && BoundsNoTag[i] > -1e8f ? BoundsNoTag[i] : Bounds[i];
    }
    return true;
}

bool UnpackSheet(const unsigned char * Packed, int PackedSize, std::vector<uint8_t> & Out, size_t Size)
{
    // Control byte c: c < 128 copies the next c + 1 bytes, c >= 128 repeats the next byte c - 126 times
    // (the writer is rle() in font/make_font_sheet.py)
    Out.clear();
    Out.reserve(Size);
    int Pos = 0;
    while (Pos < PackedSize)
    {
        unsigned Control = Packed[Pos++];
        if (Control < 128)
        {
            unsigned Count = Control + 1;
            if (Pos + (int)Count > PackedSize || Out.size() + Count > Size)
            {
                return false;
            }
            Out.insert(Out.end(), Packed + Pos, Packed + Pos + Count);
            Pos += (int)Count;
        }
        else
        {
            unsigned Count = Control - 126;
            if (Pos >= PackedSize || Out.size() + Count > Size)
            {
                return false;
            }
            Out.insert(Out.end(), Count, Packed[Pos++]);
        }
    }
    return Out.size() == Size;
}

bool BuildTexture(int LevelIndex, std::vector<uint8_t> & Texels, int & Width, int & Height)
{
    Texels.clear();
    Width = 0;
    Height = 0;
    if (LevelIndex < 0 || LevelIndex >= LEVEL_COUNT)
    {
        return false;
    }
    const LEVEL & Level = g_Levels[LevelIndex];
    size_t LayerSize = (size_t)Level.Width * (size_t)Level.Height;
    std::vector<uint8_t> Sheet;
    if (!UnpackSheet(Level.Packed, Level.PackedSize, Sheet, LayerSize))
    {
        return false;
    }

    // GLideN64's text shader does not use the texel as coverage directly, it first raises it to the
    // power 1/1.8. Store coverage to the power 1.8 so that what comes out of the shader is the coverage
    // the sheet was made with.
    uint8_t Curve[256];
    for (int i = 0; i < 256; i++)
    {
        Curve[i] = (uint8_t)(powf((float)i / 255.0f, 1.8f) * 255.0f + 0.5f);
    }

    Texels.assign(LayerSize * 3, 0);
    uint8_t * Outline = &Texels[0];
    uint8_t * Letter = &Texels[LayerSize];
    uint8_t * Shade = &Texels[LayerSize * 2];
    // A sheet byte packs two coverages: 0..128 is the outline growing to full, 129..255 the letter itself
    // growing to full on top of a full outline
    for (size_t i = 0; i < LayerSize; i++)
    {
        unsigned Value = Sheet[i];
        unsigned OutlineCover = (Value < 128 ? Value : 128) * 255 / 128;
        unsigned LetterCover = Value > 128 ? (Value - 128) * 255 / 127 : 0;
        Outline[i] = Curve[OutlineCover];
        Letter[i] = (uint8_t)LetterCover; // Still plain coverage: the shade below is worked out from it
    }
    // Third copy: the letter fading in from the top of the capitals (nothing) to the baseline (full)
    for (int Size = 0; Size < SIZE_COUNT; Size++)
    {
        float CapHeight = g_Sizes[Size].CapHeight * (float)Level.Scale;
        for (int Ch = 0; Ch < 128; Ch++)
        {
            const GLYPH & Glyph = Level.Glyphs[Size][Ch];
            for (int y = 0; y < Glyph.H; y++)
            {
                float Amount = 1.0f + ((float)(Glyph.BearY + y) + 0.5f) / CapHeight;
                Amount = Amount < 0.0f ? 0.0f : (Amount > 1.0f ? 1.0f : Amount);
                size_t Row = (size_t)(Glyph.Y + y) * (size_t)Level.Width + Glyph.X;
                for (int x = 0; x < Glyph.W; x++)
                {
                    Shade[Row + x] = Curve[(unsigned)((float)Letter[Row + x] * Amount + 0.5f)];
                }
            }
        }
    }
    for (size_t i = 0; i < LayerSize; i++)
    {
        Letter[i] = Curve[Letter[i]];
    }
    Width = Level.Width;
    Height = Level.Height * 3;
    return true;
}

} // namespace NetplayOverlayLayout
