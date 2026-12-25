// Draws the netplay high-score text over the game picture: see NetplayOverlayGL.h and
// Source/Project64-plugin-spec/NetplayOverlay.h.
//
// How it is drawn. GLideN64 already draws text (its FPS counter) with a small shader that takes a
// one-channel texture as "how much of this pixel is letter" and one colour for the whole call. This file
// reuses exactly that: its own instance of that shader, a one-channel sheet of ready-made letters instead
// of a FreeType atlas, the same calls in the same order as TextDrawer::drawText, and the same
// "render state is dirty" notice afterwards. Outline, letter and the lower shade of the letter are three
// passes over three copies of the sheet, each in one colour (NetplayOverlayLayout.cpp works out which
// letters go where). Nothing here talks to OpenGL directly, everything goes through gfxContext, so it
// also works when GLideN64 runs its GL calls on a separate thread.

#include "NetplayOverlayGL.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <string.h>
#include <vector>

#include "Platform.h"
#include "DisplayWindow.h"
#include "GraphicsDrawer.h"
#include "Textures.h"
#include "GBI.h"
#include "gSP.h"
#include "gDP.h"
#include "Graphics/Context.h"
#include "Graphics/Parameters.h"
#include "Graphics/ShaderProgram.h"

#include "NetplayOverlayFont.h"
#include "NetplayOverlayLayout.h"

using namespace graphics;

namespace
{

// ---- What Project64 asked for (any thread) ----

std::mutex g_Lock;
NETPLAY_OVERLAY g_Wanted;             // Guarded by g_Lock
std::atomic<bool> g_Showing(false);   // False = Draw() returns at once, without taking the lock
std::atomic<uint32_t> g_Serial(0);    // Goes up every time g_Wanted changes

// ---- Drawing (GLideN64's drawing thread only) ----

class CRenderer
{
public:
    CRenderer() :
        m_MaxLevel(-1),
        m_Serial(0),
        m_HaveOverlay(false),
        m_ListWidth(0),
        m_ListHeight(0),
        m_ListOk(false)
    {
        for (int i = 0; i < NetplayOverlayFont::LEVEL_COUNT; i++)
        {
            m_Texture[i] = nullptr;
            m_TextureFailed[i] = false;
        }
        memset(&m_Overlay, 0, sizeof(m_Overlay));
    }

    void Draw();
    void Destroy();

private:
    bool MakeTexture(int Level);

    std::unique_ptr<TextDrawerShaderProgram> m_Program;
    CachedTexture * m_Texture[NetplayOverlayFont::LEVEL_COUNT];
    bool m_TextureFailed[NetplayOverlayFont::LEVEL_COUNT];
    int m_MaxLevel;

    NETPLAY_OVERLAY m_Overlay; // Copy of g_Wanted as of m_Serial
    uint32_t m_Serial;
    bool m_HaveOverlay;

    NetplayOverlayLayout::DRAWLIST m_List; // Laid out for m_Overlay at m_ListWidth x m_ListHeight
    int m_ListWidth, m_ListHeight;
    bool m_ListOk;
    std::vector<std::vector<RectVertex> > m_Vertices; // One list per batch of m_List
};

CRenderer g_Renderer;

bool CRenderer::MakeTexture(int Level)
{
    if (m_Texture[Level] != nullptr)
    {
        return true;
    }
    if (m_TextureFailed[Level])
    {
        return false;
    }
    std::vector<uint8_t> Texels;
    int Width = 0, Height = 0;
    if (!NetplayOverlayLayout::BuildTexture(Level, Texels, Width, Height))
    {
        m_TextureFailed[Level] = true;
        return false;
    }

    // Same recipe as the font atlas in TextDrawer.cpp: a one-channel texture in the format GLideN64 picked
    // for fonts, owned by the texture cache, filled after it is created
    const FramebufferTextureFormats & Formats = gfxContext.getFramebufferTextureFormats();
    CachedTexture * Texture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
    Texture->format = G_IM_FMT_I;
    Texture->clampS = 1;
    Texture->clampT = 1;
    Texture->frameBufferTexture = CachedTexture::fbOneSample;
    Texture->maskS = 0;
    Texture->maskT = 0;
    Texture->mirrorS = 0;
    Texture->mirrorT = 0;
    Texture->width = static_cast<u16>(Width);
    Texture->height = static_cast<u16>(Height);
    Texture->textureBytes = static_cast<u32>(Width) * static_cast<u32>(Height) * Formats.fontFormatBytes;

    Context::InitTextureParams InitParams;
    InitParams.handle = Texture->name;
    InitParams.textureUnitIndex = textureIndices::Tex[0];
    InitParams.width = static_cast<u32>(Width);
    InitParams.height = static_cast<u32>(Height);
    InitParams.internalFormat = Formats.fontInternalFormat;
    InitParams.format = Formats.fontFormat;
    InitParams.dataType = Formats.fontType;
    gfxContext.init2DTexture(InitParams);

    Context::TexParameters SetParams;
    SetParams.handle = Texture->name;
    SetParams.textureUnitIndex = textureIndices::Tex[0];
    SetParams.target = textureTarget::TEXTURE_2D;
    SetParams.minFilter = textureParameters::FILTER_LINEAR;
    SetParams.magFilter = textureParameters::FILTER_LINEAR;
    SetParams.wrapS = textureParameters::WRAP_CLAMP_TO_EDGE;
    SetParams.wrapT = textureParameters::WRAP_CLAMP_TO_EDGE;
    gfxContext.setTextureParameters(SetParams);

    // Rows of one-byte texels are not padded to four bytes
    const s32 OldAlignment = gfxContext.getTextureUnpackAlignment();
    gfxContext.setTextureUnpackAlignment(1);

    Context::UpdateTextureDataParams UpdateParams;
    UpdateParams.handle = Texture->name;
    UpdateParams.textureUnitIndex = textureIndices::Tex[0];
    UpdateParams.format = InitParams.format;
    UpdateParams.internalFormat = InitParams.internalFormat;
    UpdateParams.dataType = InitParams.dataType;
    // One upload per copy of the sheet (outline, letter, shade) keeps each upload around a megabyte
    const int LayerHeight = Height / 3;
    for (int Layer = 0; Layer < 3; Layer++)
    {
        UpdateParams.x = 0;
        UpdateParams.y = static_cast<u32>(Layer * LayerHeight);
        UpdateParams.width = static_cast<u32>(Width);
        UpdateParams.height = static_cast<u32>(LayerHeight);
        UpdateParams.data = &Texels[static_cast<size_t>(Layer) * LayerHeight * Width];
        gfxContext.update2DTexture(UpdateParams);
    }

    gfxContext.setTextureUnpackAlignment(OldAlignment);
    m_Texture[Level] = Texture;
    return true;
}

void CRenderer::Draw()
{
    // Pick up what Project64 last asked for
    const uint32_t Serial = g_Serial.load();
    if (!m_HaveOverlay || Serial != m_Serial)
    {
        std::lock_guard<std::mutex> Guard(g_Lock);
        m_Overlay = g_Wanted;
        m_Serial = g_Serial.load();
        m_HaveOverlay = true;
        m_ListOk = false;
    }

    // The game picture's rectangle inside the window, as GLideN64 itself uses it for its text and when it
    // puts the finished frame on screen: centred, above the status bar. In full screen with a 4:3 picture
    // on a 16:9 screen getWidth() is the width of the picture, not of the screen.
    DisplayWindow & Wnd = DisplayWindow::get();
    const s32 Width = static_cast<s32>(Wnd.getWidth());
    const s32 Height = static_cast<s32>(Wnd.getHeight());
    if (Width <= 0 || Height <= 0)
    {
        return;
    }

    if (m_MaxLevel < 0)
    {
        // The finest sheet whose texture the graphics card can hold (it is 3 sheets tall)
        const s32 MaxSize = gfxContext.getMaxTextureSize();
        m_MaxLevel = 0;
        for (int i = 1; i < NetplayOverlayFont::LEVEL_COUNT; i++)
        {
            const NetplayOverlayFont::LEVEL & Level = NetplayOverlayFont::g_Levels[i];
            if (Level.Width <= MaxSize && Level.Height * 3 <= MaxSize)
            {
                m_MaxLevel = i;
            }
        }
    }

    if (!m_ListOk || Width != m_ListWidth || Height != m_ListHeight)
    {
        m_ListWidth = Width;
        m_ListHeight = Height;
        m_ListOk = true;
        m_Vertices.clear();
        if (NetplayOverlayLayout::Build(m_Overlay, Width, Height, m_MaxLevel, m_List))
        {
            // Picture pixels (origin top left, Y down) to GL clip space of a viewport that covers the
            // picture (-1..1, Y up); sheet texels to 0..1. The sheet's first row is the top of a letter,
            // and it was uploaded first row first, so texture coordinate 0 is the top: the same way
            // round as TextDrawer.cpp.
            const NetplayOverlayFont::LEVEL & Level = NetplayOverlayFont::g_Levels[m_List.Level];
            const float ToClipX = 2.0f / static_cast<float>(Width);
            const float ToClipY = 2.0f / static_cast<float>(Height);
            const float ToS = 1.0f / static_cast<float>(Level.Width);
            const float ToT = 1.0f / static_cast<float>(Level.Height * 3);
            m_Vertices.resize(m_List.Batches.size());
            for (size_t b = 0; b < m_List.Batches.size(); b++)
            {
                const std::vector<NetplayOverlayLayout::QUAD> & Quads = m_List.Batches[b].Quads;
                std::vector<RectVertex> & Out = m_Vertices[b];
                Out.reserve(Quads.size() * 6);
                for (size_t q = 0; q < Quads.size(); q++)
                {
                    const NetplayOverlayLayout::QUAD & Quad = Quads[q];
                    const float X0 = Quad.X0 * ToClipX - 1.0f;
                    const float X1 = Quad.X1 * ToClipX - 1.0f;
                    const float Y0 = 1.0f - Quad.Y0 * ToClipY;
                    const float Y1 = 1.0f - Quad.Y1 * ToClipY;
                    const float S0 = Quad.U0 * ToS, S1 = Quad.U1 * ToS;
                    const float T0 = Quad.V0 * ToT, T1 = Quad.V1 * ToT;
                    RectVertex Vertex;
                    memset(&Vertex, 0, sizeof(Vertex));
                    Vertex.w = 1.0f;
                    // Two triangles, corners in the order TextDrawer.cpp uses
                    Vertex.x = X0; Vertex.y = Y0; Vertex.s0 = S0; Vertex.t0 = T0;
                    Out.push_back(Vertex);
                    Vertex.x = X1; Vertex.y = Y0; Vertex.s0 = S1; Vertex.t0 = T0;
                    Out.push_back(Vertex);
                    Vertex.x = X0; Vertex.y = Y1; Vertex.s0 = S0; Vertex.t0 = T1;
                    Out.push_back(Vertex);
                    Vertex.x = X1; Vertex.y = Y0; Vertex.s0 = S1; Vertex.t0 = T0;
                    Out.push_back(Vertex);
                    Vertex.x = X0; Vertex.y = Y1; Vertex.s0 = S0; Vertex.t0 = T1;
                    Out.push_back(Vertex);
                    Vertex.x = X1; Vertex.y = Y1; Vertex.s0 = S1; Vertex.t0 = T1;
                    Out.push_back(Vertex);
                }
            }
        }
    }
    if (m_Vertices.empty())
    {
        return;
    }

    if (!m_Program)
    {
        m_Program.reset(gfxContext.createTextDrawerShader());
        if (!m_Program)
        {
            return;
        }
    }
    if (!MakeTexture(m_List.Level))
    {
        return;
    }

    // From here on: the calls TextDrawer::drawText makes, in its order. The picture is on the window's
    // own framebuffer by now (GraphicsDrawer::drawOSD binds it the same way before it draws).
    gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);

    gfxContext.enable(enable::BLEND, true);
    gfxContext.enable(enable::CULL_FACE, false);
    gfxContext.enable(enable::DEPTH_TEST, false);
    gfxContext.enableDepthWrite(false);
    // The one difference from drawText (which uses SRC_ALPHA): the text shader multiplies the whole
    // colour, alpha included, by the letter's coverage. With a colour that is already multiplied by its
    // alpha, ONE / ONE_MINUS_SRC_ALPHA then gives plain "letter over picture" with clean edges.
    gfxContext.setBlending(blend::ONE, blend::ONE_MINUS_SRC_ALPHA);

    const s32 X = (static_cast<s32>(Wnd.getScreenWidth()) - Width) / 2;
    const s32 Y = (static_cast<s32>(Wnd.getScreenHeight()) - Height) / 2 + static_cast<s32>(Wnd.getHeightOffset());
    gfxContext.setViewport(X, Y, Width, Height);
    gfxContext.setScissor(X, Y, Width, Height);
    gSP.changed |= CHANGED_VIEWPORT;
    gDP.changed |= CHANGED_SCISSOR;

    // The sheet goes on texture unit 0, where the shader looks for it
    Context::TexParameters SetParams;
    SetParams.handle = m_Texture[m_List.Level]->name;
    SetParams.textureUnitIndex = textureIndices::Tex[0];
    SetParams.target = textureTarget::TEXTURE_2D;
    SetParams.minFilter = textureParameters::FILTER_LINEAR;
    SetParams.magFilter = textureParameters::FILTER_LINEAR;
    SetParams.wrapS = textureParameters::WRAP_CLAMP_TO_EDGE;
    SetParams.wrapT = textureParameters::WRAP_CLAMP_TO_EDGE;
    SetParams.maxMipmapLevel = Parameter(0);
    gfxContext.setTextureParameters(SetParams);
    // drawText relies on the call above to leave the texture bound. That holds for the way GLideN64 is
    // built today; binding it by name as well costs nothing and keeps working if that ever changes.
    Context::BindTextureParameters BindParams;
    BindParams.texture = m_Texture[m_List.Level]->name;
    BindParams.textureUnitIndex = textureIndices::Tex[0];
    BindParams.target = textureTarget::TEXTURE_2D;
    gfxContext.bindTexture(BindParams);

    for (size_t b = 0; b < m_Vertices.size(); b++)
    {
        const NetplayOverlayLayout::BATCH & Batch = m_List.Batches[b];
        float Colour[4] = { Batch.Red * Batch.Alpha, Batch.Green * Batch.Alpha, Batch.Blue * Batch.Alpha, Batch.Alpha };
        // setTextColor leaves no program active, so activate comes after it
        m_Program->setTextColor(Colour);
        m_Program->activate();

        Context::DrawRectParameters RectParams;
        RectParams.mode = drawmode::TRIANGLES;
        RectParams.verticesCount = static_cast<u32>(m_Vertices[b].size());
        RectParams.vertices = m_Vertices[b].data();
        RectParams.combiner = m_Program.get();
        gfxContext.drawRects(RectParams);
    }

    // Tell the drawer that blending, program and so on are no longer what it last set, as
    // GraphicsDrawer::drawText does for the FPS counter
    Wnd.getDrawer().dropRenderState();
}

void CRenderer::Destroy()
{
    for (int i = 0; i < NetplayOverlayFont::LEVEL_COUNT; i++)
    {
        if (m_Texture[i] != nullptr)
        {
            textureCache().removeFrameBufferTexture(m_Texture[i]);
            m_Texture[i] = nullptr;
        }
        m_TextureFailed[i] = false;
    }
    m_Program.reset();
    m_MaxLevel = -1;
}

} // namespace

namespace NetplayOverlayGL
{

void Draw()
{
    if (!g_Showing.load(std::memory_order_relaxed))
    {
        return;
    }
    g_Renderer.Draw();
}

void Destroy()
{
    g_Renderer.Destroy();
}

} // namespace NetplayOverlayGL

#if defined(_WIN32)
#define NETPLAY_OVERLAY_EXPORT __declspec(dllexport)
#define NETPLAY_OVERLAY_CALL __cdecl
#else
#define NETPLAY_OVERLAY_EXPORT __attribute__((visibility("default")))
#define NETPLAY_OVERLAY_CALL
#endif

extern "C" {

// The export Project64 looks up by name. __cdecl + dllexport gives the plain name "NetplayOverlay" in the
// 32-bit DLL, the same way GLideN64's other exports get theirs (it has no .def file).
NETPLAY_OVERLAY_EXPORT void NETPLAY_OVERLAY_CALL NetplayOverlay(const NETPLAY_OVERLAY * Overlay)
{
    // Refuses to link unless the drawing hooks are really compiled in (see NetplayOverlayGL.h)
    if (!NetplayOverlayGL::HooksCompiledIn())
    {
        return;
    }

    NETPLAY_OVERLAY Copy;
    memset(&Copy, 0, sizeof(Copy));
    if (Overlay != nullptr && Overlay->Size >= sizeof(uint32_t) * 2)
    {
        // A caller built against an older, shorter struct leaves the newer fields zero
        size_t Size = Overlay->Size < sizeof(Copy) ? Overlay->Size : sizeof(Copy);
        memcpy(&Copy, Overlay, Size);
    }
    Copy.Size = sizeof(Copy);

    std::lock_guard<std::mutex> Guard(g_Lock);
    g_Wanted = Copy;
    g_Serial.fetch_add(1);
    g_Showing.store(Copy.Visible != 0 && Copy.Opacity != 0);
}

} // extern "C"
