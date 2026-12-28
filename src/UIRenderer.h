#pragma once
#define GLFW_INCLUDE_VULKAN
#define GLFW_INCLUDE_NONE // see VulkanContext.h — must be repeated at every raw glfw3.h include site
#include <GLFW/glfw3.h>
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <vk_mem_alloc.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <glm/glm.hpp>
#include <vector>
#include <string>
#include "UIPlot.h"

struct VulkanContext;   // forward declare
struct Clay_Color;      // forward declare (SatelliteSim.h text fields)
struct Clay_BoundingBox; // forward declare (declaredThisFrame)
struct Clay_ElementData; // forward declare (touchZone)
struct Clay_ElementId;  // forward declare (full definition in clay.h, included by UIRenderer.cpp
                        // and by any .cpp that calls scrollbar())

// Single vertex format for all UI geometry (rectangles, text glyphs, icons).
// The fragment shader switches rendering mode based on `mode`.
// localPos/halfSize/cornerRadius drive a rounded-rect SDF in the fragment shader
// (mode=0 only) — Clay reports a per-element cornerRadius but the renderer never
// actually read it before; every "rounded" panel/button/window rendered as a
// plain sharp-cornered rect regardless of the CLAY_CORNER_RADIUS() value.
struct UIVertex {
    glm::vec2 pos;          // screen-space pixels, origin top-left
    glm::vec2 uv;           // atlas UV (font atlas for mode=1, icon atlas for mode=2)
    glm::vec4 color;        // RGBA [0,1]
    float     mode;         // 0.0 = solid rectangle, 1.0 = text glyph, 2.0 = icon sprite
    glm::vec2 localPos;     // position relative to the rect's center, in pixels
    glm::vec2 halfSize;     // rect half-width/half-height, in pixels
    glm::vec4 cornerRadius; // topLeft, topRight, bottomLeft, bottomRight (pixels) — matches Clay_CornerRadius field order
};

struct UIPushConstants {
    glm::vec2 screenSize; // viewport size in pixels, used by vertex shader for NDC conversion
};

// Per-frame mouse, button, and scroll state — read by simulations in buildUI().
struct UIInput {
    float screenW  = 0, screenH  = 0; // window dimensions in pixels
    float mouseX   = 0, mouseY   = 0; // current cursor position
    float dMouseX  = 0, dMouseY  = 0; // cursor delta since last frame
    bool  lmbDown     = false; // left mouse button held
    bool  lmbPressed  = false; // went down this frame
    bool  lmbReleased = false; // went up this frame
    bool  rmbDown     = false; // right mouse button held
    bool  rmbPressed  = false;
    bool  rmbReleased = false;
    float scrollX     = 0.0f;  // horizontal scroll delta this frame
    float scrollY     = 0.0f;  // vertical scroll delta this frame (positive = scroll up)
    bool  shiftDown   = false;
    bool  ctrlDown    = false;
    bool  lmbDoubleClicked = false;
    float dt = 0;
    // Phone mode (UIRenderer "Touch"): this frame's press is a tap (a finger that came up where it went down). longPress: a
    // finger has rested on one spot (a button's tip shows then, and lifting it presses nothing).
    bool  tap         = false;
    bool  longPress   = false;
};

// Bitmask of which edge(s) of a window are being hovered/dragged for resize.
// A single bit = a straight edge (EW/NS cursor); two adjacent bits = a corner
// (NWSE/NESW cursor). See UIRenderer::updateWindowChrome.
enum WindowResizeEdge : uint8_t {
    kResizeNone   = 0,
    kResizeLeft   = 1 << 0,
    kResizeRight  = 1 << 1,
    kResizeTop    = 1 << 2,
    kResizeBottom = 1 << 3,
};

// Shared drag/resize state for a movable, resizable Clay window or panel.
// -1 x/y is the "not yet placed" sentinel (existing convention) — the owning
// sim centers/places the window on first open. w/h have no such sentinel; the
// owner must set them once (e.g. a default size) before the first
// updateWindowChrome() call.
struct WindowChrome {
    bool    open       = false;
    float   x = -1.0f, y = -1.0f;
    float   w = 0.0f, h = 0.0f;
    bool    dragging   = false;
    uint8_t resizeEdge = kResizeNone;

    // Internal to UIRenderer::updateWindowChrome — anchor snapshot (mouse position +
    // window rect at the moment a drag/resize begins) so tracking stays absolute
    // rather than accumulating per-frame deltas. Without this, once a min/max size
    // or screen-edge clamp caps the window for a moment, the cursor and the window
    // edge drift apart permanently (the edge keeps matching the clamped rate of
    // change instead of re-snapping to the cursor once back in range).
    bool  dragAnchored_   = false;
    float dragStartMouseX_ = 0, dragStartMouseY_ = 0, dragStartX_ = 0, dragStartY_ = 0;
    bool  resizeAnchored_  = false;
    float resizeStartMouseX_ = 0, resizeStartMouseY_ = 0;
    float resizeStartX_ = 0, resizeStartY_ = 0, resizeStartW_ = 0, resizeStartH_ = 0;
};

// ── Line plot (Clay custom element) ──────────────────────────────────────────
// Point a CLAY element's `.custom.customData` at a UIPlot to draw line series inside its box.
// Coordinates are normalized to the box: x 0..1 left to right, y 0..1 bottom to top (outside is
// clipped to the box); a NaN y breaks the line. The UIPlot and its arrays must stay alive until
// record() — keep them in members, like runtime Clay strings.
struct UIPlotSeries {
    const float* x = nullptr;
    const float* y = nullptr;
    int          count = 0;
    glm::vec4    color{1.0f};
    float        thickness = 1.5f; // pixels
};
struct UIPlot {
    static constexpr uint32_t kMagic = 0x504C4F54u; // 'PLOT' — guards against foreign custom data
    uint32_t            magic = kMagic;
    const UIPlotSeries* series = nullptr;
    int                 seriesCount = 0;
};

// ── Line segments (Clay custom element) ──────────────────────────────────────
// Point a CLAY element's `.custom.customData` at a UILines to draw anti-aliased segments (pushLineSegment) placed
// by the CALLER in pixels relative to the element's box: an overlay on the view (photo mode's field frame). The
// struct and its array must stay alive until record().
struct UILineSeg {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
};
struct UILines {
    static constexpr uint32_t kMagic = 0x4C494E45u; // 'LINE'
    uint32_t         magic = kMagic;
    const UILineSeg* segs = nullptr;
    int              count = 0;
    glm::vec4        color{1.0f};
    float            thickness = 1.0f; // pixels
};

// ── External image (Clay custom element) ─────────────────────────────────────
// Point a CLAY element's `.custom.customData` at a UIImage to draw a texture the caller owns (an
// offscreen render — Phase 4's model viewer) stretched over the element's box. `imageId` comes from
// UIRenderer::registerImage(). The image must be in SHADER_READ_ONLY_OPTIMAL whenever the UI pass
// runs, and must hold display-ready values in the swapchain's own format family (the UI copies
// texels straight through, as it does for icons). Do NOT give the UIImage element its own
// backgroundColor: Clay emits CUSTOM before that element's RECTANGLE, which then covers the image —
// put a backing colour on a parent instead.
//
// u0..v1 is a sub-rect of the texture, so ONE render can be drawn into two elements of different
// shapes without stretching: the info window's small 4:3 view samples a centred 4:3 crop of the wider
// target the popped-out 3D window renders at (see SatelliteSim::viewerAspect).
struct UIImage {
    static constexpr uint32_t kMagic = 0x494D4745u; // 'IMGE'
    uint32_t magic = kMagic;
    uint32_t imageId = 0; // 0 = none
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
};

// ── Text block (Clay custom element) ─────────────────────────────────────────
// Lines of text and solid quads placed by the CALLER, relative to the element's box: a multi-line text box's
// wrapped lines, selection and caret, or marks drawn over an image. Clay measures none of it — a long text that
// changes with every key press otherwise fills Clay's text-measurement cache (each distinct string is an entry
// holding one item per word). The block, its arrays and the strings must stay alive until record().
struct UITextRun  { const char* text = nullptr; int len = 0; float x = 0.0f, y = 0.0f; };
struct UITextQuad { float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f; glm::vec4 color{1.0f}; };
struct UITextBlock {
    static constexpr uint32_t kMagic = 0x54585442u; // 'TXTB'
    uint32_t magic = kMagic;
    const UITextRun*  runs = nullptr;
    int               runCount = 0;
    const UITextQuad* quads = nullptr;  // drawn first (under the text)
    int               quadCount = 0;
    float             fontSize = 12.0f;
    glm::vec4         color{1.0f};
};

class UIRenderer {
public:
    // Night-vision UI (UIPalette.h, theme "Night red"): pushQuad maps every colour to red. Static: the
    // boot screen and the sim set it without holding the renderer.
    static void setColorFilter(bool nightRed) { s_nightFilter = nightRed; }
    static bool colorFilter() { return s_nightFilter; }
    // While a frame's layout is being declared: was this element declared in it so far, and its box from the last
    // layout (Clay keeps an element's entry, and its stale box, for frames after it stops being declared).
    static bool declaredThisFrame(Clay_ElementId id, Clay_BoundingBox *lastBox = nullptr);
    // The width pushText gives `len` characters at `fontSize`, and the height of a line (for callers that lay
    // text out themselves: UITextBlock). Pass tabular = true for fixed-width digits (fontId 1).
    float textAdvance(const char* text, int len, float fontSize, bool tabular = false) const;
    // ── Phone mode (web/MOBILE.md "The interface"): layout units and touch ────
    // The layout is in CSS pixels there (phone::density() framebuffer pixels each), so every fixed size in the app's windows
    // keeps its physical size: UIInput, Clay boxes and the harness's `ui` commands are all in layout units. 1 elsewhere.
    static float layoutScale();
    // What a finger does to the UI, decided in beginFrame from phone::touches() (the first one marked `ui`), or from the mouse
    // where there are none. A press reaches the widgets when the finger comes UP where it went down (a tap); before that the
    // finger is free to scroll the list under it. Widgets that a finger drags say so, each frame they are drawn:
    enum class TouchZone : uint8_t
    {
        Press,  // pressed the moment it is touched (a view that turns, a map)
        Slide,  // pressed when the finger moves sideways (a slider in a scrolling list)
    };
    void touchZone(TouchZone z, float x, float y, float w, float h) { touchZones_.push_back({z, x, y, w, h}); }
    void touchZone(TouchZone z, const Clay_ElementData& d);
    // A drag the caller takes for itself (a sheet pulled up or down): asked while the finger has not decided yet.
    bool  touchUndecided() const { return touch_.mode == TouchMode::Pending; }
    void  touchClaim(bool up, bool down) { touch_.claimUp = up; touch_.claimDown = down; }
    bool  touchClaimed() const { return touch_.mode == TouchMode::Claimed; }
    bool  touchClaimReleased() const { return touch_.released; } // the frame a claimed drag ends
    float touchStartX() const { return touch_.sx; }
    float touchStartY() const { return touch_.sy; }
    float touchDy() const { return touch_.y - touch_.sy; }
    float touchVelY() const { return touch_.vy; }                 // layout units a second, smoothed
    // Touches the caller reads itself (the flight stick): they never become the UI's pointer.
    void  touchOwn(int id) { touchOwned_.push_back(id); }
    // The raw pointer in layout units, for a stand-in without phone::touches() (the mouse as one finger).
    bool  touchRaw(float &x, float &y) const { x = touch_.x; y = touch_.y; return touch_.down; }
    // What can be pressed this frame (phone mode), for the layout dump: its box less what a scroll view hides of it.
    void  noteTarget(uint32_t clayId) { targets_.push_back(clayId); }
    struct DumpTarget { std::string id; uint32_t index = 0; float x = 0, y = 0, w = 0, h = 0, fullW = 0, fullH = 0; };
    const std::vector<DumpTarget> &dumpTargets() const { return dumpTargets_; }
    // Is there UI at this point (FRAMEBUFFER pixels, as phone::Touch)? Last frame's capture rects.
    bool  uiAt(float fbX, float fbY) const;

    // Call every frame a widget owns a mouse drag (a text selection, a rubber band, a plot pan): the scroll view under
    // the pointer is not dragged along with it on the next frame.
    void holdDragScroll() { holdDragScroll_ = true; }
    // Call every frame the pointer is over a wheel-zoomable widget (e.g. a plot) so Clay's scroll containers do not
    // consume the mouse wheel at the same time; UIInput::scrollY still delivers the raw wheel delta to the widget.
    void holdWheelScroll() { holdWheelScroll_ = true; }
    // Call after VulkanContext is initialized. `window` is used only to set OS resize
    // cursors while hovering/dragging a window edge (see updateWindowChrome). `pass` is the render
    // pass the UI pipeline is built against; VK_NULL_HANDLE (the default, so every pre-existing
    // caller is unaffected) means ctx.renderPass. App passes ctx.renderPassBoot here when the boot
    // screen is on (BOOT_LOADER_PLAN.md §3.3) and then rebuildPipeline() re-points the pipeline at
    // ctx.renderPass once the simulation is up — the boot screen and the app share this one
    // UIRenderer: same font/icon atlases, same descriptor sets, same Clay arena.
    void init(VulkanContext& ctx, GLFWwindow* window, VkRenderPass pass = VK_NULL_HANDLE);

    // Rebuild just the pipeline (and its layout if it ever needed one) against a different render
    // pass, for the boot-screen handover above. Deliberately does NOT touch anything else: the font
    // atlas, icon atlas, descriptor sets and the Clay arena survive (see the init() comment).
    void rebuildPipeline(VulkanContext& ctx, VkRenderPass pass);

    // Call when swapchain is recreated (window resize).
    void onResize(VulkanContext& ctx);

    // Release all Vulkan resources.
    void cleanup(VkDevice device);

    // Call once at the start of each frame, before the simulation's buildUI().
    void beginFrame(float width, float height,
                    float mouseX, float mouseY, bool lmbDown, bool rmbDown,
                    float scrollDeltaX, float scrollDeltaY,
                    float dt,
                    bool shiftDown = false, bool ctrlDown = false);

    // Call inside the render pass, after sim->recordDraw() and before vkCmdEndRenderPass.
    void record(VkCommandBuffer cmd, VulkanContext& ctx);

    // Per-frame input state — read by simulations in buildUI().
    const UIInput& input() const { return frameInput; }

    // Register a screen rect that should absorb mouse events (toolbar, open windows, etc.).
    void addMouseCaptureRect(float x, float y, float w, float h);

    // True if mouse is currently over any registered capture rect (one-frame lag).
    bool mouseOverUI() const { return prevMouseOverUI; }

    // Font IDs for CLAY_TEXT_CONFIG: 0 = proportional UI font, 1 = same SDF atlas with tabular digits.
    uint16_t defaultFontId() const { return 0; }
    uint16_t tabularFontId() const { return 1; }

    // ── Icon atlas ────────────────────────────────────────────────────────────
    // Load PNG icons from disk and pack into a horizontal GPU atlas.
    // Call from buildUI() on first frame (lazy init); safe to call once.
    // Returns the number of icons successfully loaded.
    int loadIcons(VulkanContext& ctx, const char* const* paths, int count);

    // Number of icons currently loaded.
    int iconCount() const { return (int)iconEntries.size(); }

    // ── External images (UIImage) ─────────────────────────────────────────────
    // Registers a sampled image for UIImage elements; returns its id (> 0), or 0 when all
    // kMaxExternalImages slots are taken. updateImage() re-points an id (e.g. after the owner
    // recreated the image on resize); the caller must not update an id while a recorded frame
    // that samples it is still pending (single frame in flight: update before recording).
    static constexpr int kMaxExternalImages = 8; // viewer, bookmarks, reports, the Kessler tracker's globe, the Weather
                                                 // window's radar and its cyclone-track map (+2 spare)
    uint32_t registerImage(VkDevice device, VkImageView view, VkSampler sampler);
    void     updateImage(VkDevice device, uint32_t id, VkImageView view, VkSampler sampler);

    // ── Window chrome (drag + resize) ────────────────────────────────────────────
    // Applies pending drag/resize deltas to `c` and clamps position/size — call once
    // per window, BEFORE building its CLAY() tree, mirroring the existing
    // apply-delta-before-layout idiom. Does NOT arm dragging (that requires
    // Clay_Hovered() on the title bar, which only the caller's CLAY tree can do);
    // callers set c.dragging = true themselves when their title bar is pressed.
    // Resize IS armed here — a plain mouse-rect hit test (no CLAY element needed)
    // against all four edges/corners of [x,y,w,h], each edge anchored so the
    // opposite edge stays fixed (dragging the left edge doesn't move the right one).
    // Also requests an OS resize cursor (EW/NS/NWSE/NESW) via glfwSetCursor while
    // hovering or dragging an edge — applied once at the end of the frame in record().
    // Returns true while the window is being dragged or resized this frame, so
    // callers can skip other click handling.
    bool updateWindowChrome(WindowChrome& c, const UIInput& inp,
                             float minW, float minH, float maxW, float maxH);

    // ── Tooltips ──────────────────────────────────────────────────────────────
    // Declares a small floating text box near the mouse cursor if `show` is true.
    // Flips to the left/above the cursor when it would otherwise clip off the
    // right/bottom screen edge (uses inp.screenW/H — no post-layout size query
    // needed since the flip only needs to know which side has room, not the
    // tooltip's exact rendered width).
    // Call right after computing an element's current-frame hover bool, e.g.:
    //   bool n = Clay_Hovered(); ... ui.tooltip(inp, n, "Speed up time (.)");
    void tooltip(const UIInput& inp, bool show, const char* text, uint16_t fontSize = 12);
    // Structured multi-line tooltip: optional title line + aligned label / right-aligned tabular value rows.
    void tooltipKV(const UIInput& inp, bool show, const char* title,
                   const UITooltipRow* rows, int rowCount, uint16_t fontSize = 11);

    // ── Scroll indicator ─────────────────────────────────────────────────────
    // Draws a thin vertical scrollbar thumb along the right edge of the scroll
    // container identified by `containerId` (the same CLAY_ID(...) passed to that
    // container's own CLAY() call) — a no-op if the container isn't found or its
    // content isn't taller than the visible area. Call anywhere in the same frame
    // after that container has been declared (floating elements aren't scoped to
    // their lexical position). Makes scrollable panels visibly scrollable instead
    // of relying on the user discovering they can scroll by trial and error.
    // `zIndex` must be the z of the floating root the container lives in (every window is 10):
    // Clay sorts roots stably by z, so at the window's own z the thumb draws right after its
    // window and under any window declared later. A higher z put every thumb over every window.
    void scrollbar(Clay_ElementId containerId, int16_t zIndex = 10);

    // ── Layout dump (harness `ui dump`, docs/HARNESS.md) ─────────────────────
    // The next record() keeps a copy of every render command: kind, box, element id (when it has a
    // string one), text, and the scissor it was drawn under. Frames whose UI is skipped (a clean
    // screenshot) don't record, so poll layoutDumpReady().
    struct LayoutItem
    {
        const char *kind; // rect, text, border, image, custom, scissor_start, scissor_end
        float x, y, w, h;
        std::string id;
        uint32_t idIndex = 0; // the element's index (CLAY_IDI / CLAY_SIDI), 0 for a plain CLAY_ID
        std::string text;
        float clip[4]; // the active scissor (x, y, w, h); the full screen when none
        int fontSize;
    };
    void requestLayoutDump()
    {
        layoutDumpPending_ = true;
        layoutDumpReady_ = false;
    }
    bool layoutDumpReady() const { return layoutDumpReady_; }
    bool layoutDumpPending() const { return layoutDumpPending_; } // the next record() dumps (the run HUD hides)
    const std::vector<LayoutItem> &layoutDump() const { return layoutDump_; }

private:
    static inline bool s_nightFilter = false;
    bool layoutDumpPending_ = false;
    bool layoutDumpReady_ = false;
    std::vector<LayoutItem> layoutDump_;
    // ── Clay state ────────────────────────────────────────────────────────
    void*    clayMemory     = nullptr;
    uint32_t clayMemorySize = 0;

    // ── Font (stb_truetype) ───────────────────────────────────────────────
    // SDF encoding of the font atlas — ui.frag's kSdfOnEdge / kSdfDistScale must match.
    static constexpr int   kSdfPad       = 8;      // texels of distance kept around each glyph
    static constexpr int   kSdfOnEdge    = 128;    // the stored value ON the outline
    static constexpr float kSdfDistScale = 16.0f;  // stored units per texel of distance (128/8: +-8 texels)
    struct FontAtlas {
        VkImage        image   = VK_NULL_HANDLE;
        VmaAllocation memory  = VK_NULL_HANDLE;
        VkImageView    view    = VK_NULL_HANDLE;
        VkSampler      sampler = VK_NULL_HANDLE;
        // A signed-distance-field atlas (2026-10-21; it was a plain stbtt_BakeFontBitmap bitmap): ASCII 32-126
        // baked once at bakedSize by stbtt_GetCodepointSDF (loadFont), every Clay fontSize drawn from it by a
        // ratio (pushText's renderScale) with ui.frag reconstructing the edge over one screen pixel — crisp at
        // any size. charData (stbtt_bakedchar, from a throw-away bitmap bake at the same size) keeps the
        // metrics every layout uses; `sdf` holds each glyph's atlas rect and offset (padding included).
        struct SdfGlyph {
            int   x0 = 0, y0 = 0, x1 = 0, y1 = 0; // atlas texels; x1 == x0 = no outline (space)
            float xoff = 0.0f, yoff = 0.0f;       // from the pen / baseline, in bakedSize pixels
        };
        int            atlasW  = 1024;
        int            atlasH  = 1024;
        float          bakedSize = 48.0f;
        float          tabularDigitAdv = 0.0f; // baked-size max xadvance across '0'..'9'
        std::vector<SdfGlyph> sdf;
        std::vector<uint8_t> charData;
        std::vector<uint8_t> fileData;
        void*                fontInfo = nullptr;
    } font;

    // ── Icon atlas (stb_image, RGBA8) ─────────────────────────────────────
    struct IconEntry {
        float u0, v0, u1, v1; // UV rectangle in the packed atlas
    };
    VkImage        iconImage   = VK_NULL_HANDLE;
    VmaAllocation iconMemory  = VK_NULL_HANDLE;
    VkImageView    iconView    = VK_NULL_HANDLE;
    VkSampler      iconSampler = VK_NULL_HANDLE;
    std::vector<IconEntry> iconEntries;

    void createIconPlaceholder(VulkanContext& ctx);
    void uploadIconAtlas(VulkanContext& ctx, const std::vector<uint8_t>& rgba, int w, int h);
    void rebindIconDescriptor(VkDevice device);

    // ── Window-edge resize cursors ──────────────────────────────────────────
    GLFWwindow* window_     = nullptr;
    GLFWcursor* cursorEW    = nullptr; // GLFW_RESIZE_EW_CURSOR
    GLFWcursor* cursorNS    = nullptr; // GLFW_RESIZE_NS_CURSOR
    GLFWcursor* cursorNWSE  = nullptr; // GLFW_RESIZE_NWSE_CURSOR
    GLFWcursor* cursorNESW  = nullptr; // GLFW_RESIZE_NESW_CURSOR
    int         pendingCursorShape = -1; // GLFW_RESIZE_*_CURSOR requested this frame, or -1 = default
    void requestCursor(int glfwResizeCursorShape) { pendingCursorShape = glfwResizeCursorShape; }
    void applyCursor(); // called once at the end of record()

    // ── GPU geometry buffers (persistently mapped host-visible) ───────────
    bool holdDragScroll_  = false;
    bool holdWheelScroll_ = false;
    static const uint32_t MAX_VERTS;   // 131072; half on a phone, where the buffers grow up to it
    static const uint32_t MAX_INDICES; // MAX_VERTS * 3
    uint32_t vertCap_ = 0;             // what the buffers below hold now (a phone's grow)
    void makeBuffers(VulkanContext& ctx, uint32_t verts);

    VkBuffer       vertBuf = VK_NULL_HANDLE;
    VmaAllocation vertMem = VK_NULL_HANDLE;
    void*          vertMapped = nullptr;

    VkBuffer       idxBuf  = VK_NULL_HANDLE;
    VmaAllocation idxMem  = VK_NULL_HANDLE;
    void*          idxMapped = nullptr;

    // ── Descriptors ───────────────────────────────────────────────────────
    VkDescriptorSetLayout descLayout = VK_NULL_HANDLE;
    VkDescriptorPool      descPool   = VK_NULL_HANDLE;
    VkDescriptorSet       descSet    = VK_NULL_HANDLE;
    VkDescriptorSet       extSets[kMaxExternalImages] = {}; // binding 1 = the external image
    int                   extCount = 0;

    // ── Pipeline ──────────────────────────────────────────────────────────
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    VkPipeline       pipeline   = VK_NULL_HANDLE;
    // The render pass `pipeline` was built against — ctx.renderPass normally, ctx.renderPassBoot
    // while the boot screen is up (see rebuildPipeline). Also read by onResize(), so a resize during
    // boot rebuilds the pipeline against the pass that is actually in use.
    VkRenderPass     pipelinePass_ = VK_NULL_HANDLE;

    // ── Per-frame CPU-side geometry ───────────────────────────────────────
    std::vector<UIVertex>  vertices;
    std::vector<uint32_t>  indices;
    uint32_t               batchVertOffset = 0; // running write offset in vertBuf (in #vertices)
    uint32_t               batchIdxOffset  = 0; // running write offset in idxBuf  (in #indices)
    float                  frameW = 800.0f, frameH = 600.0f;

    // ── Input tracking ────────────────────────────────────────────────────
    UIInput frameInput;
    bool    prevLmb = false, prevRmb = false;
    float   prevMx  = 0,     prevMy  = 0;
    double  elapsedSec_   = 0.0;
    double  lastClickSec_ = -10.0;
    float   lastClickX_   = -1e5f, lastClickY_ = -1e5f;
    bool    mouseIsOverUI = false;
    bool    prevMouseOverUI = false;
    int     tooltipSeq = 0; // unique CLAY id suffix per tooltip() call this frame; reset in beginFrame

    // ── Touch (phone mode) ────────────────────────────────────────────────
    enum class TouchMode : uint8_t { Idle, Pending, Scroll, Press, Claimed, TapUp, Long };
    struct ZoneRect { TouchZone z; float x, y, w, h; };
    struct { TouchMode mode = TouchMode::Idle; bool down = false, wasDown = false, claimUp = false, claimDown = false, released = false;
             bool follow = false; // it is fingers_.front() (else the mouse)
             int id = -1; float x = -1e5f, y = -1e5f, sx = 0, sy = 0, px = 0, py = 0, vy = 0, t = 0; } touch_; // px, py: what the widgets saw last
    // The fingers that came down on the UI, oldest first, each until the UI has seen all it did (touchFrame).
    struct UiFinger { int id; float sx, sy, x, y; bool down = true, cancelled = false; std::vector<std::pair<double, float>> trail; };
    std::vector<UiFinger> fingers_;
    std::vector<ZoneRect> touchZones_;
    std::vector<int>      touchOwned_;
    struct CapRect { float x, y, w, h; };
    std::vector<CapRect>  capRects_, capRectsPrev_;
    std::vector<uint32_t>   targets_;
    std::vector<DumpTarget> dumpTargets_;
    // Turns the finger into this frame's pointer. scrollDown: the finger drives Clay's scrolling and nothing else.
    void touchFrame(float &mx, float &my, bool &lmb, bool &scrollDown, float dt);

    // ── Private helpers ───────────────────────────────────────────────────
    void loadFont(VulkanContext& ctx);
    void createPipeline(VulkanContext& ctx);
    void destroyPipeline(VkDevice device);
    // Draws the pending geometry with `set` bound (descSet — font + icon atlases — by default).
    void flushBatch(VkCommandBuffer cmd, VkDescriptorSet set = VK_NULL_HANDLE);

    // cornerRadius defaults to 0 (sharp corners) — safe for every existing caller
    // (text glyphs, icons, border strips) that doesn't care about rounding; only
    // the RECTANGLE render-command handler in record() passes a real value.
    void pushQuad(float x, float y, float w, float h,
                  float u0, float v0, float u1, float v1,
                  glm::vec4 color, float mode,
                  glm::vec4 cornerRadius = glm::vec4(0.0f));
    void pushQuadGradV(float x0, float y0Top, float x1, float y1Top, float yBase,
                       glm::vec4 topColor, glm::vec4 botColor);
    void pushLineSegment(float x0, float y0, float x1, float y1,
                         float thickness, glm::vec4 color,
                         float arcStartPx = 0.0f, float dashPeriodPx = 0.0f, float dashDuty = 0.58f);
    void pushCircle(float cx, float cy, float radius, glm::vec4 color);
    void pushText(float x, float y, const char* text, int len,
                  float fontSize, glm::vec4 color, bool tabular = false);
    void pushPlot(float bx, float by, float bw, float bh, const UIPlot& plot);
    void pushPlotCanvas(VkCommandBuffer cmd, std::vector<VkRect2D>& scissorStack, const VkRect2D& fullScissor,
                        float bx, float by, float bw, float bh, const UIPlotCanvas& pc);
};
