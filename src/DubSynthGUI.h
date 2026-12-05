// DubSynthGUI.h - Native Desktop Hardware GUI for Dub Synth (DUB-01) (Windows & macOS).
//
// SPDX-License-Identifier: MIT
//
// Renders a 1180x720 single-panel dark/amber hardware synthesizer interface with:
//   - Top Preset Selector, Voice Activity LEDs, Audition Chord trigger, Panic, & Stereo Peak Meters
//   - 4 Performance Macros + Master Volume
//   - Dual Glowing Amber Hardware CRT Scopes (OSC WAVE with live Morph/FM/PWM + SHAPER OUT)
//   - Live Dual Filter (24dB Ladder LP + 12dB Formant BP) Frequency Response Display
//   - All 77 DUB-01 parameters across 5 logical hardware modules on one screen.

#ifndef DUB_SYNTH_GUI_H
#define DUB_SYNTH_GUI_H

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
  #define NOMINMAX
  #endif
  #include <windows.h>
  #include <windowsx.h>
#endif

#include "vst3_abi.h"
#include "DubSynthEngine.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace dubsynth {

#if defined(__APPLE__)
class DubSynthPlugView;
namespace mac_gui {
struct Host;
Host*     createHost(DubSynthPlugView* owner);
void      destroyHost(Host* host);
bool      attachToParent(Host* host, void* parentNSView, int w, int h);
void*     createStandaloneView(Host* host, int w, int h);
void      detach(Host* host);
void      resizeView(Host* host, int w, int h);
void      invalidate(Host* host);
float     backingScale(Host* host);
uint32_t* ensureBuffer(Host* host, int w, int h, float uiScale);
void      releaseBuffer(Host* host);
void      drawText(Host* host, const char* text, int px, int py, int pw, int ph,
                   int fontId, uint32_t rgb24, uint32_t alignFlags);
void      getScreenCursorPos(int& sx, int& sy);
} // namespace mac_gui
#endif

class IGuiParameterBridge
{
public:
    virtual ~IGuiParameterBridge() = default;
    virtual DubSynthEngine& engine() = 0;
    virtual void beginEditParam(vst3::ParamID id) = 0;
    virtual void performEditParam(vst3::ParamID id, double normValue) = 0;
    virtual void endEditParam(vst3::ParamID id) = 0;
    virtual void selectPresetFromGui(int programIndex) = 0;
    virtual void getViewSize(int& w, int& h) const = 0;
    virtual void setViewSize(int w, int h) = 0;
};

class DubSynthPlugView : public vst3::IPlugView
{
public:
    static constexpr int kWidth     = 1180;
    static constexpr int kHeight    = 720;
    static constexpr int kMinWidth  = 590;  // 50%
    static constexpr int kMinHeight = 360;
    static constexpr int kMaxWidth  = 2360; // 200%
    static constexpr int kMaxHeight = 1440;
#if defined(_WIN32)
    static constexpr UINT_PTR kTimerId = 0xD0B1;
#endif

    explicit DubSynthPlugView(IGuiParameterBridge* bridge)
        : bridge_(bridge)
    {
        if (bridge_)
        {
            bridge_->getViewSize(viewW_, viewH_);
            viewW_ = clamp(viewW_, kMinWidth, kMaxWidth);
            viewH_ = clamp(viewH_, kMinHeight, kMaxHeight);
        }
#if defined(__APPLE__)
        macHost_ = mac_gui::createHost(this);
#endif
        buildWidgets();
    }

    virtual ~DubSynthPlugView()
    {
        destroyWindow();
#if defined(__APPLE__)
        if (macHost_)
        {
            mac_gui::destroyHost(macHost_);
            macHost_ = nullptr;
        }
#endif
    }

    // --- FUnknown ---
    vst3::tresult VST3_API queryInterface(const vst3::TUID _iid, void** obj) override
    {
        if (!obj) return vst3::kInvalidArgument;
        if (vst3::iidEqual(_iid, 0x00000000, 0x00000000, 0xC0000000, 0x00000046) || // FUnknown
            vst3::iidEqual(_iid, 0x5BC32507, 0xD06049EA, 0xA6151B52, 0x2B755B29))   // IPlugView
        {
            addRef();
            *obj = static_cast<vst3::IPlugView*>(this);
            return vst3::kResultOk;
        }
        *obj = nullptr;
        return vst3::kNoInterface;
    }

    vst3::uint32 VST3_API addRef() override
    {
        return ++refCount_;
    }

    vst3::uint32 VST3_API release() override
    {
        const vst3::uint32 r = --refCount_;
        if (r == 0) delete this;
        return r;
    }

    // --- IPlugView ---
    vst3::tresult VST3_API isPlatformTypeSupported(vst3::FIDString type) override
    {
#if defined(_WIN32)
        if (type && std::strcmp(type, "HWND") == 0)
            return vst3::kResultTrue;
#elif defined(__APPLE__)
        if (type && std::strcmp(type, "NSView") == 0)
            return vst3::kResultTrue;
#endif
        return vst3::kResultFalse;
    }

    vst3::tresult VST3_API attached(void* parent, vst3::FIDString type) override
    {
        if (!parent || isPlatformTypeSupported(type) != vst3::kResultTrue)
            return vst3::kInvalidArgument;

        destroyWindow();
#if defined(_WIN32)
        registerWindowClass();

        HWND parentHwnd = static_cast<HWND>(parent);
        hwnd_ = CreateWindowExW(
            0,
            kWindowClassName,
            L"Dub Synth (DUB-01)",
            WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
            0, 0, viewW_, viewH_,
            parentHwnd,
            nullptr,
            GetModuleHandleW(nullptr),
            this);

        if (!hwnd_) return vst3::kInternalError;

        ensureDIB();
        SetTimer(hwnd_, kTimerId, 33, nullptr); // ~30 FPS adaptive scope & meter refresh
        InvalidateRect(hwnd_, nullptr, FALSE);
        return vst3::kResultOk;
#elif defined(__APPLE__)
        if (!macHost_) macHost_ = mac_gui::createHost(this);
        if (!mac_gui::attachToParent(macHost_, parent, viewW_, viewH_))
            return vst3::kInternalError;
        ensureDIB();
        invalidateView();
        return vst3::kResultOk;
#else
        return vst3::kNotImplemented;
#endif
    }

    vst3::tresult VST3_API removed() override
    {
        destroyWindow();
        return vst3::kResultOk;
    }

    vst3::tresult VST3_API onWheel(float distance) override
    {
        if (hoveredWidget_ >= 0 && hoveredWidget_ < (int)widgets_.size())
        {
            handleWheelOnWidget(widgets_[(size_t)hoveredWidget_], distance);
            return vst3::kResultTrue;
        }
        return vst3::kResultFalse;
    }

    vst3::tresult VST3_API onKeyDown(vst3::char16 /*key*/, vst3::int16 /*keyCode*/, vst3::int16 /*modifiers*/) override
    {
        return vst3::kResultFalse;
    }

    vst3::tresult VST3_API onKeyUp(vst3::char16 /*key*/, vst3::int16 /*keyCode*/, vst3::int16 /*modifiers*/) override
    {
        return vst3::kResultFalse;
    }

    vst3::tresult VST3_API getSize(vst3::ViewRect* size) override
    {
        if (!size) return vst3::kInvalidArgument;
        size->left   = 0;
        size->top    = 0;
        size->right  = viewW_;
        size->bottom = viewH_;
        return vst3::kResultOk;
    }

    vst3::tresult VST3_API onSize(vst3::ViewRect* newSize) override
    {
        if (!newSize) return vst3::kInvalidArgument;
        const int w = clamp((int)newSize->getWidth(),  kMinWidth,  kMaxWidth);
        const int h = clamp((int)newSize->getHeight(), kMinHeight, kMaxHeight);
        viewW_ = w;
        viewH_ = h;
        if (bridge_) bridge_->setViewSize(viewW_, viewH_);
#if defined(_WIN32)
        if (hwnd_)
        {
            SetWindowPos(hwnd_, nullptr, 0, 0, viewW_, viewH_, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
#elif defined(__APPLE__)
        if (macHost_)
        {
            mac_gui::resizeView(macHost_, viewW_, viewH_);
            invalidateView();
        }
#endif
        return vst3::kResultOk;
    }

    vst3::tresult VST3_API onFocus(vst3::TBool /*state*/) override
    {
        return vst3::kResultOk;
    }

    vst3::tresult VST3_API setFrame(vst3::IPlugFrame* frame) override
    {
        plugFrame_ = frame;
        return vst3::kResultOk;
    }

    vst3::tresult VST3_API canResize() override
    {
        return vst3::kResultTrue;
    }

    vst3::tresult VST3_API checkSizeConstraint(vst3::ViewRect* rect) override
    {
        if (!rect) return vst3::kInvalidArgument;
        const int reqW = std::max(1, (int)rect->getWidth());
        const int reqH = std::max(1, (int)rect->getHeight());
        const int dw = std::abs(reqW - viewW_);
        const int dh = std::abs(reqH - viewH_);
        double scale = 1.0;
        if (dw < 4 && dh >= 4)
            scale = (double)reqH / (double)kHeight;
        else if (dh < 4 && dw >= 4)
            scale = (double)reqW / (double)kWidth;
        else
            scale = ((double)reqW / (double)kWidth + (double)reqH / (double)kHeight) * 0.5;
        scale = clamp(scale, 0.5, 2.0);
        rect->right  = rect->left + (int)std::lround((double)kWidth * scale);
        rect->bottom = rect->top  + (int)std::lround((double)kHeight * scale);
        return vst3::kResultOk;
    }

    // Offscreen render helper for automated visual verification & screenshots
    const uint32_t* renderOffscreenFrame()
    {
        ensureDIB();
        renderFrame();
        if (pixels_)
        {
            for (int i = 0; i < dibW_ * dibH_; ++i)
                pixels_[i] |= 0xFF000000u;
        }
        return pixels_;
    }

#if defined(__APPLE__)
    // Entry points used by the Cocoa NSView host (both VST3 and AU)
    void* createStandaloneNSView()
    {
        if (!macHost_) macHost_ = mac_gui::createHost(this);
        void* v = mac_gui::createStandaloneView(macHost_, viewW_, viewH_);
        ensureDIB();
        return v;
    }

    void handlePlatformPaint()
    {
        ensureDIB();
        renderFrame();
    }

    void handlePlatformTimer()
    {
        if (!bridge_) return;
        const DubSynthEngine& eng = bridge_->engine();
        const bool hotMeters = (eng.peakL() > 1e-4f || eng.peakR() > 1e-4f || eng.isAudioActive());
        const uint64_t h = computeVisualHash(eng);
        if (hotMeters || h != lastVisualHash_)
            invalidateView();
    }

    void handlePlatformResize(int nw, int nh)
    {
        if (nw <= 0 || nh <= 0) return;
        const int cw = clamp(nw, kMinWidth,  kMaxWidth);
        const int ch = clamp(nh, kMinHeight, kMaxHeight);
        if (cw != viewW_ || ch != viewH_)
        {
            viewW_ = cw;
            viewH_ = ch;
            if (bridge_) bridge_->setViewSize(cw, ch);
        }
        invalidateView();
    }

    void handlePlatformMouseDown(int clientX, int clientY, bool rightButton, bool doubleClick)
    {
        onMouseDown(toLogicalX(clientX), toLogicalY(clientY), rightButton, doubleClick);
    }

    void handlePlatformMouseMove(int clientX, int clientY, bool fineMod)
    {
        onMouseMove(toLogicalX(clientX), toLogicalY(clientY), fineMod);
    }

    void handlePlatformMouseUp()
    {
        onMouseUp();
    }

    void handlePlatformWheel(int clientX, int clientY, float wheelDelta)
    {
        const int hit = hitTestWidget(toLogicalX(clientX), toLogicalY(clientY));
        if (hit >= 0)
            handleWheelOnWidget(widgets_[(size_t)hit], wheelDelta);
    }

    bool isClientPointInResizeGrip(int clientX, int clientY) const
    {
        return draggingResize_ || isInResizeGrip(toLogicalX(clientX), toLogicalY(clientY));
    }

    int viewWidth() const  { return viewW_; }
    int viewHeight() const { return viewH_; }
    int backbufferWidth() const  { return dibW_; }
    int backbufferHeight() const { return dibH_; }
    const uint32_t* backbufferPixels() const { return pixels_; }
#endif

private:
    enum class WidgetKind
    {
        Knob,
        VFader,
        HFader,
        SegSwitch,
        ChoiceBox,
        CycleButton
    };

    struct Widget
    {
        WidgetKind kind = WidgetKind::Knob;
        int paramIdx = 0;
        int x = 0, y = 0, w = 0, h = 0;
        int cx = 0, cy = 0, radius = 16;
        bool bipolar = false;
        std::string label;
        std::string subLabel;
        std::vector<std::string> shortChoices;
    };

    struct PopupMenuState
    {
        bool active = false;
        int paramIdx = -1; // -2 = Preset selector, >= 0 = parameter index
        int x = 0, y = 0, w = 180, itemH = 22;
        int cols = 1;
        int hoveredItem = -1;
        std::vector<std::string> items;
    };

#if defined(_WIN32)
    static constexpr const wchar_t* kWindowClassName = L"ForgeryDubSynthVST3ViewWndClass";
    using GuiFontHandle = HFONT;
    using GuiColor      = COLORREF;
    using GuiAlignFlags = UINT;
#else
    using GuiFontHandle = int;
    using GuiColor      = uint32_t;
    using GuiAlignFlags = uint32_t;
    static constexpr uint32_t DT_LEFT       = 0x0000;
    static constexpr uint32_t DT_CENTER     = 0x0001;
    static constexpr uint32_t DT_RIGHT      = 0x0002;
    static constexpr uint32_t DT_VCENTER    = 0x0004;
    static constexpr uint32_t DT_SINGLELINE = 0x0020;
#endif

    // --- Color Helpers (0x00RRGGBB in top-down 32-bit DIB / BGRA little-endian) ---
    static constexpr uint32_t rgb(uint8_t r, uint8_t g, uint8_t b)
    {
        return (0xFFu << 24) | (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
    }

    static constexpr GuiColor cref(uint8_t r, uint8_t g, uint8_t b)
    {
#if defined(_WIN32)
        return RGB(r, g, b);
#else
        return (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
#endif
    }

    static uint32_t blendColor(uint32_t dst, uint8_t r, uint8_t g, uint8_t b, float alpha)
    {
        alpha = clamp(alpha, 0.0f, 1.0f);
        const float inv = 1.0f - alpha;
        const uint8_t dr = (uint8_t)((dst >> 16) & 0xFF);
        const uint8_t dg = (uint8_t)((dst >> 8) & 0xFF);
        const uint8_t db = (uint8_t)(dst & 0xFF);
        const uint8_t nr = (uint8_t)clamp((int)(dr * inv + r * alpha + 0.5f), 0, 255);
        const uint8_t ng = (uint8_t)clamp((int)(dg * inv + g * alpha + 0.5f), 0, 255);
        const uint8_t nb = (uint8_t)clamp((int)(db * inv + b * alpha + 0.5f), 0, 255);
        return rgb(nr, ng, nb);
    }

    float uiScale() const
    {
        return (dibW_ > 0 && dibH_ > 0)
            ? std::min((float)dibW_ / (float)kWidth, (float)dibH_ / (float)kHeight)
            : 1.0f;
    }
    int sx(float lx) const { return (int)std::lround(lx * (float)std::max(1, dibW_) / (float)kWidth); }
    int sy(float ly) const { return (int)std::lround(ly * (float)std::max(1, dibH_) / (float)kHeight); }
    float sxf(float lx) const { return lx * (float)std::max(1, dibW_) / (float)kWidth; }
    float syf(float ly) const { return ly * (float)std::max(1, dibH_) / (float)kHeight; }
    int toLogicalX(int clientX) const { return (int)std::lround((float)clientX * (float)kWidth / (float)std::max(1, viewW_)); }
    int toLogicalY(int clientY) const { return (int)std::lround((float)clientY * (float)kHeight / (float)std::max(1, viewH_)); }

    void putPixel(int x, int y, uint32_t col)
    {
        if ((unsigned)x < (unsigned)dibW_ && (unsigned)y < (unsigned)dibH_)
            pixels_[y * dibW_ + x] = col;
    }

    void blendPixel(int x, int y, uint8_t r, uint8_t g, uint8_t b, float a)
    {
        if ((unsigned)x < (unsigned)dibW_ && (unsigned)y < (unsigned)dibH_ && a > 0.0f)
        {
            uint32_t& dst = pixels_[y * dibW_ + x];
            dst = blendColor(dst, r, g, b, a);
        }
    }

    void fillRect(int lx, int ly, int lw, int lh, uint32_t col)
    {
        if (lw <= 0 || lh <= 0 || !pixels_) return;
        int x0 = sx((float)lx);
        int y0 = sy((float)ly);
        int x1 = sx((float)(lx + lw));
        int y1 = sy((float)(ly + lh));
        if (x1 <= x0) x1 = x0 + 1;
        if (y1 <= y0) y1 = y0 + 1;
        x0 = std::max(0, x0);
        y0 = std::max(0, y0);
        x1 = std::min(dibW_, x1);
        y1 = std::min(dibH_, y1);
        for (int py = y0; py < y1; ++py)
        {
            uint32_t* row = pixels_ + py * dibW_;
            for (int px = x0; px < x1; ++px) row[px] = col;
        }
    }

    void fillRoundedRect(int lx, int ly, int lw, int lh, int lrad, uint32_t fillCol, uint32_t borderCol)
    {
        if (lw <= 0 || lh <= 0 || !pixels_) return;
        const int x = sx((float)lx);
        const int y = sy((float)ly);
        const int w = std::max(2, sx((float)(lx + lw)) - x);
        const int h = std::max(2, sy((float)(ly + lh)) - y);
        const int rad = std::max(1, (int)std::lround((float)lrad * uiScale()));

        const int x0 = std::max(0, x);
        const int y0 = std::max(0, y);
        const int x1 = std::min(dibW_, x + w);
        const int y1 = std::min(dibH_, y + h);
        const float r = (float)std::max(1, rad);

        for (int py = y0; py < y1; ++py)
        {
            for (int px = x0; px < x1; ++px)
            {
                float dx = 0.0f, dy = 0.0f;
                if (px < x + rad)           dx = (float)(x + rad - px);
                else if (px >= x + w - rad) dx = (float)(px - (x + w - rad - 1));
                if (py < y + rad)           dy = (float)(y + rad - py);
                else if (py >= y + h - rad) dy = (float)(py - (y + h - rad - 1));

                if (dx > 0.0f && dy > 0.0f)
                {
                    const float d = std::hypot(dx, dy);
                    if (d > r + 0.7f) continue;
                    if (d > r - 0.8f)
                    {
                        const float a = clamp(r + 0.7f - d, 0.0f, 1.0f);
                        blendPixel(px, py, (borderCol >> 16) & 0xFF, (borderCol >> 8) & 0xFF, borderCol & 0xFF, a);
                        continue;
                    }
                }
                const bool onEdge = (px == x || px == x + w - 1 || py == y || py == y + h - 1);
                pixels_[py * dibW_ + px] = onEdge ? borderCol : fillCol;
            }
        }
    }

    void drawLineAA(float lx0, float ly0, float lx1, float ly1, uint8_t r, uint8_t g, uint8_t b, float alpha = 1.0f, float thickness = 1.4f)
    {
        const float x0 = sxf(lx0), y0 = syf(ly0);
        const float x1 = sxf(lx1), y1 = syf(ly1);
        const float thick = std::max(0.95f, thickness * uiScale());
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const int steps = std::max(1, (int)std::ceil(std::max(std::fabs(dx), std::fabs(dy)) * 2.0f));
        const int rad = (int)std::ceil(thick + 1.0f);
        for (int s = 0; s <= steps; ++s)
        {
            const float t = (float)s / (float)steps;
            const float px = x0 + dx * t;
            const float py = y0 + dy * t;
            const int ix = (int)std::round(px);
            const int iy = (int)std::round(py);
            for (int oy = -rad; oy <= rad; ++oy)
            {
                for (int ox = -rad; ox <= rad; ++ox)
                {
                    const float dist = std::hypot(px - (float)(ix + ox), py - (float)(iy + oy));
                    if (dist < thick)
                    {
                        const float a = alpha * clamp(1.0f - (dist / thick), 0.0f, 1.0f);
                        blendPixel(ix + ox, iy + oy, r, g, b, a);
                    }
                }
            }
        }
    }

    void drawAmberScopeSegment(float lx0, float ly0, float lx1, float ly1, int lClipX0, int lClipY0, int lClipX1, int lClipY1)
    {
        const float x0 = sxf(lx0), y0 = syf(ly0);
        const float x1 = sxf(lx1), y1 = syf(ly1);
        const int clipX0 = sx((float)lClipX0);
        const int clipY0 = sy((float)lClipY0);
        const int clipX1 = sx((float)lClipX1);
        const int clipY1 = sy((float)lClipY1);
        const float s = clamp(uiScale(), 0.7f, 2.0f);
        const int pad = (int)std::ceil(2.2f * s);

        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const int steps = std::max(1, (int)std::ceil(std::max(std::fabs(dx), std::fabs(dy)) * 2.0f));
        for (int st = 0; st <= steps; ++st)
        {
            const float t = (float)st / (float)steps;
            const float px = x0 + dx * t;
            const float py = y0 + dy * t;
            const int ix = (int)std::round(px);
            const int iy = (int)std::round(py);
            for (int oy = -pad; oy <= pad; ++oy)
            {
                const int yy = iy + oy;
                if (yy <= clipY0 || yy >= clipY1) continue;
                for (int ox = -pad; ox <= pad; ++ox)
                {
                    const int xx = ix + ox;
                    if (xx <= clipX0 || xx >= clipX1) continue;
                    const float dist = std::hypot(px - (float)xx, py - (float)yy);
                    if (dist < 2.2f * s)
                    {
                        if (dist < 0.95f * s)
                        {
                            const float a = 0.95f * (1.0f - dist / (1.4f * s));
                            blendPixel(xx, yy, 255, 178, 44, a);
                        }
                        else
                        {
                            const float a = 0.28f * (1.0f - (dist - 0.95f * s) / (1.25f * s));
                            blendPixel(xx, yy, 214, 112, 14, a);
                        }
                    }
                }
            }
        }
    }

    // --- Widget Construction (All 62 Parameters) ---
    void addKnob(int paramIdx, int cx, int cy, int radius, const char* label, bool bipolar = false, const char* subLabel = "")
    {
        Widget w;
        w.kind = WidgetKind::Knob;
        w.paramIdx = paramIdx;
        w.cx = cx;
        w.cy = cy;
        w.radius = radius;
        w.bipolar = bipolar;
        w.label = label;
        w.subLabel = subLabel;
        w.x = cx - radius - 12;
        w.y = cy - radius - 16;
        w.w = (radius + 12) * 2;
        w.h = (radius + 16) * 2;
        widgets_.push_back(std::move(w));
    }

    void addVFader(int paramIdx, int cx, int yTop, int trackH, const char* label)
    {
        Widget w;
        w.kind = WidgetKind::VFader;
        w.paramIdx = paramIdx;
        w.cx = cx;
        w.y = yTop;
        w.h = trackH;
        w.x = cx - 16;
        w.w = 32;
        w.label = label;
        widgets_.push_back(std::move(w));
    }

    void addHFader(int paramIdx, int x, int y, int width, int height, const char* label)
    {
        Widget w;
        w.kind = WidgetKind::HFader;
        w.paramIdx = paramIdx;
        w.x = x; w.y = y; w.w = width; w.h = height;
        w.label = label;
        widgets_.push_back(std::move(w));
    }

    void addSegSwitch(int paramIdx, int x, int y, int width, int height, const char* label, std::vector<std::string> choices)
    {
        Widget w;
        w.kind = WidgetKind::SegSwitch;
        w.paramIdx = paramIdx;
        w.x = x; w.y = y; w.w = width; w.h = height;
        w.label = label;
        w.shortChoices = std::move(choices);
        widgets_.push_back(std::move(w));
    }

    void addChoiceBox(int paramIdx, int x, int y, int width, int height, const char* label)
    {
        Widget w;
        w.kind = WidgetKind::ChoiceBox;
        w.paramIdx = paramIdx;
        w.x = x; w.y = y; w.w = width; w.h = height;
        w.label = label;
        widgets_.push_back(std::move(w));
    }

    void addCycleButton(int paramIdx, int x, int y, int width, int height, const char* label)
    {
        Widget w;
        w.kind = WidgetKind::CycleButton;
        w.paramIdx = paramIdx;
        w.x = x; w.y = y; w.w = width; w.h = height;
        w.label = label;
        widgets_.push_back(std::move(w));
    }

    void buildWidgets()
    {
        widgets_.clear();

        // 1. Panel A: PERFORMANCE MACROS & MASTER (5 large knobs, r = 21)
        addKnob(kMacroSubmerge, 60,  146, 21, "SUBMERGE",   false, "LP+Rev+Damp");
        addKnob(kMacroDubThrow, 150, 146, 21, "DUB THROW",  false, "Echo Send/FB");
        addKnob(kMacroDetDrift, 240, 146, 21, "DETUNE/DRF", false, "Pitch+Wow");
        addKnob(kMacroSatGrit,  330, 146, 21, "SAT / GRIT", false, "Drive+Noise");
        addKnob(kMaster,        420, 146, 21, "MASTER",     false, "Output Level");

        // 2. Panel D: CHORD & OSCILLATOR STACK
        addChoiceBox  (kChordType,   22,  264, 104, 24, "");
        addSegSwitch  (kChordSpread, 130, 264, 174, 24, "Spread", {"Close", "Open 1", "Open 2", "Wide"});
        addCycleButton(kSubWave,     308, 264, 90,  24, "Sub");
        addCycleButton(kNoiseType,   402, 264, 94,  24, "N");
        addCycleButton(kNoiseMode,   500, 264, 74,  24, "");

        // Panel D Row 1 (8 knobs, cy = 334, r = 15)
        addKnob(kOscWave,      50,  334, 15, "Wave Morph");
        addKnob(kFmAmount,     120, 334, 15, "FM Amount");
        addKnob(kPwmDepth,     190, 334, 15, "PWM Depth");
        addKnob(kEnvToPwm,     260, 334, 15, "Env>PWM", true);
        addKnob(kVoiceDetune,  330, 334, 15, "Detune");
        addKnob(kAnalogDrift,  400, 334, 15, "Ana Drift");
        addKnob(kStereoWidth,  470, 334, 15, "Width");
        addKnob(kSubLevel,     540, 334, 15, "Sub Level");

        // Panel D Row 2 (8 knobs aligned with Row 1 columns, cy = 418, r = 15)
        addKnob(kAnalogSlop,   50,  418, 15, "Ana Slop");
        addKnob(kNoiseLevel,   120, 418, 15, "Noise Lvl");
        addKnob(kRandomMod,    190, 418, 15, "Rand Mod");
        addKnob(kChordStrum,   260, 418, 15, "Strum");
        addKnob(kCustomSt1,    330, 418, 15, "Cust 1 st", true);
        addKnob(kCustomSt2,    400, 418, 15, "Cust 2 st", true);
        addKnob(kCustomSt3,    470, 418, 15, "Cust 3 st", true);
        addKnob(kCustomSt4,    540, 418, 15, "Cust 4 st", true);

        // 3. Panel E: PRE-FILTER WAVESHAPER (5 controls)
        addSegSwitch(kWsType, 602, 264, 196, 24, "WS Type", {"Tape", "TubeFold", "BitCrush"});
        addKnob(kWsDrive, 634, 340, 18, "WS Drive");
        addKnob(kWsBias,  700, 340, 18, "WS Bias", true);
        addKnob(kWsMix,   766, 340, 18, "WS Mix");
        addSegSwitch(kOversample, 604, 424, 192, 24, "OS", {"1x Eco", "2x HQ"});

        // 4. Panel F: FILTER ENGINE (9 controls)
        addKnob(kCutoff,      854,  312, 15, "LP Cutoff");
        addKnob(kResonance,   923,  312, 15, "LP Reso");
        addKnob(kFilterDrive, 992,  312, 15, "Filt Drive");
        addKnob(kEnvToCutoff, 1061, 312, 15, "Env>Cut", true);
        addKnob(kResoGrit,    1130, 312, 15, "Reso Grit");

        addKnob(kHpCutoff,    848,  408, 15, "HP Cutoff");
        addKnob(kBpCutoff,    908,  408, 15, "BP Cutoff");
        addKnob(kBpResonance, 968,  408, 15, "BP Reso");
        addKnob(kBpMix,       1028, 408, 15, "BP Mix");

        // 5. Panel G: ENVELOPES (8 vertical faders) & MOD LFOs (2 mode/div + 6 knobs)
        addVFader(kAmpAtk,  42,  536, 106, "ATK");
        addVFader(kAmpDec,  81,  536, 106, "DEC");
        addVFader(kAmpSust, 120, 536, 106, "SUS");
        addVFader(kAmpRel,  159, 536, 106, "REL");

        addVFader(kFiltAtk,  208, 536, 106, "F.ATK");
        addVFader(kFiltDec,  247, 536, 106, "F.DEC");
        addVFader(kFiltSust, 286, 536, 106, "F.SUS");
        addVFader(kFiltRel,  325, 536, 106, "F.REL");

        addSegSwitch(kLfo1Mode, 366, 504, 118, 22, "LFO1", {"Free", "Sync", "S&H"});
        addChoiceBox(kLfo1Div,  488, 504, 88,  22, "");

        addKnob(kLfo1ToCutoff, 394, 566, 14, "LFO1>Cut");
        addKnob(kLfo1Rate,     468, 566, 14, "LFO1 Rate");
        addKnob(kLfo3ToDelay,  542, 566, 14, "LFO3>Wow");
        addKnob(kLfo2ToPanDet, 394, 650, 14, "LFO2>Pan");
        addKnob(kLfo2Rate,     468, 650, 14, "LFO2 Rate");
        addKnob(kLfoToMorph,   542, 650, 14, "LFO>Morph");

        // 6. Panel H: INTEGRATED DUB FX MATRIX (16 controls)
        addSegSwitch(kDelaySync,  604, 504, 96,  24, "Dly Sync", {"Free", "Sync"});
        addChoiceBox(kDelayDivL,  706, 504, 118, 24, "Div L");
        addChoiceBox(kDelayDivR,  830, 504, 118, 24, "Div R");
        addSegSwitch(kReverbType, 954, 504, 120, 24, "Reverb", {"Plate", "Spring"});

        addKnob(kChorusMix,     636,  572, 15, "Chorus Mix");
        addKnob(kDelayTimeL,    728,  572, 15, "Dly Time L");
        addKnob(kDelayTimeR,    820,  572, 15, "Dly Time R");
        addKnob(kDelayFeedback, 912,  572, 15, "Dly Fdbk");
        addKnob(kDelayDamping,  1004, 572, 15, "Dly Damp");
        addKnob(kDelayMix,      1096, 572, 15, "Dly Mix");

        addKnob(kWowFlutter,    636,  654, 15, "Wow/Flut");
        addKnob(kDelayPhase,    728,  654, 15, "Dly Phaser");
        addKnob(kDelayToReverb, 820,  654, 15, "Dly>Rev");
        addKnob(kReverbMix,     912,  654, 15, "Rev Mix");
        addKnob(kReverbDecay,   1004, 654, 15, "Rev Decay");
        addKnob(kReverbDamp,    1096, 654, 15, "Rev Damp");

        // 7. Per-Stage Header Gain-Staging Faders (-12.0 .. +6.0 dB, next to Stage Clip LEDs)
        addHFader(kStage1Gain, 12  + 572 - 72, 236 + 6, 48, 14, "LVL");
        addHFader(kStage2Gain, 592 + 216 - 72, 236 + 6, 48, 14, "LVL");
        addHFader(kStage3Gain, 816 + 352 - 72, 236 + 6, 48, 14, "LVL");
        addHFader(kStage4Gain, 12  + 572 - 72, 476 + 6, 48, 14, "LVL");
        addHFader(kStage5Gain, 592 + 576 - 72, 476 + 6, 48, 14, "LVL");
    }

    // --- Platform-neutral View Helpers ---
    void invalidateView()
    {
#if defined(_WIN32)
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
#elif defined(__APPLE__)
        if (macHost_) mac_gui::invalidate(macHost_);
#endif
    }

    void setMouseCapture(bool capture)
    {
#if defined(_WIN32)
        if (!hwnd_) return;
        if (capture) SetCapture(hwnd_);
        else         ReleaseCapture();
#else
        (void)capture;
#endif
    }

    static void getScreenCursorPos(int& sx, int& sy)
    {
#if defined(_WIN32)
        POINT pt{};
        GetCursorPos(&pt);
        sx = (int)pt.x;
        sy = (int)pt.y;
#elif defined(__APPLE__)
        mac_gui::getScreenCursorPos(sx, sy);
#else
        sx = 0;
        sy = 0;
#endif
    }

    // --- DIB / Backbuffer & Font Management ---
    void releaseDIBAndFonts()
    {
#if defined(_WIN32)
        if (memDC_)
        {
            if (oldBmp_) SelectObject(memDC_, oldBmp_);
            if (dib_) DeleteObject(dib_);
            DeleteDC(memDC_);
            memDC_ = nullptr;
            dib_ = nullptr;
            pixels_ = nullptr;
            oldBmp_ = nullptr;
        }
        auto delFont = [](HFONT& f) { if (f) { DeleteObject(f); f = nullptr; } };
        delFont(fontBrand_);
        delFont(fontPanel_);
        delFont(fontLabel_);
        delFont(fontValue_);
        delFont(fontSmall_);
#elif defined(__APPLE__)
        if (macHost_) mac_gui::releaseBuffer(macHost_);
        pixels_ = nullptr;
#endif
        dibW_ = 0;
        dibH_ = 0;
        bgPixels_.clear();
        bgReady_ = false;
    }

    void ensureDIB()
    {
#if defined(_WIN32)
        const int targetW = std::max((int)kWidth,  clamp(viewW_, kMinWidth,  kMaxWidth));
        const int targetH = std::max((int)kHeight, clamp(viewH_, kMinHeight, kMaxHeight));
        if (memDC_ && dib_ && pixels_ && dibW_ == targetW && dibH_ == targetH) return;

        releaseDIBAndFonts();

        dibW_ = targetW;
        dibH_ = targetH;

        HDC screenDC = GetDC(nullptr);
        memDC_ = CreateCompatibleDC(screenDC);
        ReleaseDC(nullptr, screenDC);

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth       = dibW_;
        bmi.bmiHeader.biHeight      = -dibH_; // top-down
        bmi.bmiHeader.biPlanes      = 1;
        bmi.bmiHeader.biBitCount    = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        dib_ = CreateDIBSection(memDC_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        pixels_ = static_cast<uint32_t*>(bits);
        oldBmp_ = SelectObject(memDC_, dib_);
        SetBkMode(memDC_, TRANSPARENT);

        const float sc = uiScale();
        fontBrand_  = CreateFontA(-std::max(9, (int)std::lround(16.0f * sc)), 0, 0, 0, FW_HEAVY,    FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
        fontPanel_  = CreateFontA(-std::max(8, (int)std::lround(12.0f * sc)), 0, 0, 0, FW_BOLD,     FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
        fontLabel_  = CreateFontA(-std::max(7, (int)std::lround(11.0f * sc)), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");
        fontValue_  = CreateFontA(-std::max(7, (int)std::lround(11.0f * sc)), 0, 0, 0, FW_MEDIUM,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH   | FF_MODERN, "Consolas");
        fontSmall_  = CreateFontA(-std::max(7, (int)std::lround(10.0f * sc)), 0, 0, 0, FW_NORMAL,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, "Segoe UI");

        buildStaticBackground();
#elif defined(__APPLE__)
        const float bScale = macHost_ ? clamp(mac_gui::backingScale(macHost_), 1.0f, 2.0f) : 1.0f;
        const int scaledW = (int)std::lround((float)clamp(viewW_, kMinWidth,  kMaxWidth)  * bScale);
        const int scaledH = (int)std::lround((float)clamp(viewH_, kMinHeight, kMaxHeight) * bScale);
        const int targetW = clamp(std::max((int)kWidth,  scaledW), (int)kWidth,  kMaxWidth * 2);
        const int targetH = clamp(std::max((int)kHeight, scaledH), (int)kHeight, kMaxHeight * 2);
        if (pixels_ && dibW_ == targetW && dibH_ == targetH) return;

        releaseDIBAndFonts();
        dibW_ = targetW;
        dibH_ = targetH;
        if (macHost_)
            pixels_ = mac_gui::ensureBuffer(macHost_, dibW_, dibH_, uiScale());
        buildStaticBackground();
#endif
    }

    void destroyWindow()
    {
#if defined(_WIN32)
        if (hwnd_)
        {
            KillTimer(hwnd_, kTimerId);
            if (bridge_) bridge_->engine().setAuditionNote(-1);
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
#elif defined(__APPLE__)
        if (bridge_) bridge_->engine().setAuditionNote(-1);
        if (macHost_) mac_gui::detach(macHost_);
#endif
        releaseDIBAndFonts();
    }

    void drawText(const char* text, int x, int y, int w, int h, GuiFontHandle font, GuiColor color, GuiAlignFlags align = DT_CENTER | DT_VCENTER | DT_SINGLELINE)
    {
        if (!text || !text[0]) return;
#if defined(_WIN32)
        if (!memDC_) return;
        SelectObject(memDC_, font);
        SetTextColor(memDC_, color);
        RECT rc{sx((float)x), sy((float)y), sx((float)(x + w)), sy((float)(y + h))};
        DrawTextA(memDC_, text, -1, &rc, align | DT_NOPREFIX);
#elif defined(__APPLE__)
        if (!macHost_ || !pixels_) return;
        const int px = sx((float)x);
        const int py = sy((float)y);
        const int pw = sx((float)(x + w)) - px;
        const int ph = sy((float)(y + h)) - py;
        mac_gui::drawText(macHost_, text, px, py, pw, ph, font, color, align);
#endif
    }

    void drawStageLed(int x, int y, float peak)
    {
        uint32_t fillCol   = rgb(34, 36, 35);
        uint32_t borderCol = rgb(68, 64, 58);
        if (peak >= 0.98f)
        {
            fillCol   = rgb(248, 58, 48);   // Red: Clipping
            borderCol = rgb(255, 150, 140);
        }
        else if (peak >= 0.70f)
        {
            fillCol   = rgb(255, 164, 28);  // Orange: Hot / approaching saturation
            borderCol = rgb(255, 215, 110);
        }
        else if (peak >= 0.005f)
        {
            fillCol   = rgb(46, 214, 92);   // Green: Clean signal
            borderCol = rgb(130, 245, 160);
        }
        fillRoundedRect(x, y, 10, 10, 5, fillCol, borderCol);
    }

    // --- Rendering ---
    void drawModulePanel(int x, int y, int w, int h, const char* title, const char* rightTag = nullptr, float stagePeak = -1.0f, bool hasGainFader = false, bool hasStageLed = false)
    {
        fillRoundedRect(x, y, w, h, 6, rgb(27, 28, 31), rgb(52, 50, 46));
        // Header strip
        fillRect(x + 2, y + 2, w - 4, 22, rgb(34, 33, 31));
        fillRect(x + 2, y + 24, w - 4, 1, rgb(66, 56, 40));
        // Amber accent bar on left of header
        fillRect(x + 8, y + 7, 3, 12, rgb(255, 162, 26));
        const bool showLed = hasStageLed || (stagePeak >= 0.0f);
        const int rightPad = hasGainFader ? 94 : (showLed ? 42 : 24);
        drawText(title, x + 16, y + 2, w - rightPad, 22, fontPanel_, cref(244, 242, 238), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        if (rightTag && rightTag[0])
        {
            drawText(rightTag, x + 16, y + 2, w - rightPad, 22, fontSmall_, cref(204, 160, 92), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
        if (stagePeak >= 0.0f)
        {
            drawStageLed(x + w - 18, y + 8, stagePeak);
        }
    }

    static float scopeMorphSample(float morph01, float phase01, float fmAmt, float pwmMod)
    {
        float pm = 0.0f;
        if (fmAmt > 0.001f)
            pm = std::sin(kTwoPi * phase01 * 2.0f) * (fmAmt * 0.36f);
        const float t = wrapPhase(phase01 + pm);
        const float saw = 2.0f * t - 1.0f;
        const float pulseBlend = (morph01 > 0.5f) ? ((morph01 - 0.5f) * 2.0f) : 0.0f;
        const float pw = clamp(lerp(0.5f, 0.22f, pulseBlend) + pwmMod, 0.08f, 0.92f);
        const float pulse = (t < pw) ? 1.0f : -1.0f;

        float out = 0.0f;
        if (morph01 <= 0.5f)
        {
            const float tri = (t < 0.5f) ? (4.0f * t - 1.0f) : (3.0f - 4.0f * t);
            out = lerp(tri, saw, morph01 * 2.0f);
        }
        else
        {
            out = lerp(saw, pulse, pulseBlend);
        }
        if (std::fabs(pwmMod) > 0.01f && pulseBlend < 0.75f)
        {
            out = lerp(out, pulse, clamp(std::fabs(pwmMod) * 1.4f, 0.0f, 0.65f));
        }
        return out;
    }

    static float scopeShaperSample(float x, int wsType, float drive, float bias, float mix)
    {
        const float xb = x + bias;
        const float gx = drive * xb;
        float y = x;
        if (wsType == 0)
        {
            const float x2 = 0.15f * xb * xb * drive;
            y = std::tanh(gx + x2) - std::tanh(x2);
        }
        else if (wsType == 1)
        {
            const float v = clamp(gx * 0.65f, -4.0f, 4.0f);
            y = std::sin(0.5f * kPi * v);
        }
        else
        {
            const float driveNorm = clamp(std::log(drive) / std::log(20.0f), 0.0f, 1.0f);
            const float steps = std::pow(2.0f, 8.0f + (2.2f - 8.0f) * driveNorm);
            const float driven = std::tanh(gx * 0.38f);
            y = std::round(driven * steps) / steps;
        }
        return lerp(x, y * 0.92f, mix);
    }

    void drawCRTFrame(int lx, int ly, int lw, int lh)
    {
        fillRoundedRect(lx, ly, lw, lh, 4, rgb(18, 17, 16), rgb(74, 60, 42));
        const int x = sx((float)lx);
        const int y = sy((float)ly);
        const int w = std::max(4, sx((float)(lx + lw)) - x);
        const int h = std::max(4, sy((float)(ly + lh)) - y);
        // Graticule grid
        const int midY = y + h / 2;
        const int q1Y  = y + h / 4;
        const int q3Y  = y + (3 * h) / 4;
        for (int px = x + 2; px < x + w - 2; ++px)
        {
            putPixel(px, midY, rgb(52, 44, 34));
            if ((px & 1) == 0)
            {
                putPixel(px, q1Y, rgb(32, 29, 26));
                putPixel(px, q3Y, rgb(32, 29, 26));
            }
        }
        for (int g = 1; g < 6; ++g)
        {
            const int gx = x + (w * g) / 6;
            for (int py = y + 2; py < y + h - 2; ++py)
            {
                if (py != midY) putPixel(gx, py, rgb(32, 29, 26));
            }
        }
    }

    void drawDualScopes(const DubSynthEngine& eng, const EngineParams& ep)
    {
        const float envLvl = eng.liveEnvLevel();
        const float pwmPhi = eng.livePwmPhase();
        const float pwmMod = ep.pwmDepth01 * 0.35f * std::sin(kTwoPi * pwmPhi) + ep.envToPwm * 0.35f * envLvl;
        const float effMorph = clamp(ep.oscWaveMorph + eng.liveMorphMod(), 0.0f, 1.0f);

        // 1. Left Scope: OSC WAVE (x=488, y=94, w=318, h=124)
        {
            const int sx = 488, sy = 94, sw = 318, sh = 124;

            const int padX = 10;
            const int drawW = sw - 2 * padX;
            const float midY = (float)sy + (float)sh * 0.52f;
            const float ampY = (float)sh * 0.34f;

            float prevX = (float)(sx + padX);
            float prevY = midY;
            for (int i = 0; i <= drawW; ++i)
            {
                const float phase = ((float)i / (float)drawW) * 2.0f;
                const float val = scopeMorphSample(effMorph, phase, ep.fmAmount, pwmMod);
                const float cx = (float)(sx + padX + i);
                const float cy = midY - clamp(val, -1.12f, 1.12f) * ampY;
                if (i > 0)
                    drawAmberScopeSegment(prevX, prevY, cx, cy, sx + 1, sy + 1, sx + sw - 2, sy + sh - 2);
                prevX = cx;
                prevY = cy;
            }

            char info[96];
            std::snprintf(info, sizeof(info), "MORPH %.0f%%   FM %.0f%%   PWM %.0f%%",
                          effMorph * 100.0f, ep.fmAmount * 100.0f, ep.pwmDepth01 * 100.0f);
            drawText(info, sx + 8, sy + sh - 18, sw - 16, 14, fontSmall_, cref(170, 145, 105), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }

        // 2. Right Scope: SHAPER OUT (x=838, y=94, w=318, h=124)
        {
            const int sx = 838, sy = 94, sw = 318, sh = 124;

            const int padX = 10;
            const int drawW = sw - 2 * padX;
            const float midY = (float)sy + (float)sh * 0.52f;
            const float ampY = (float)sh * 0.34f;
            const float driveNorm = clamp(std::log(ep.wsDrive) / std::log(20.0f), 0.0f, 1.0f);
            const int holdIdx = std::max(1, 1 + (int)(driveNorm * 7.0f));

            float heldY = 0.0f;
            float prevX = (float)(sx + padX);
            float prevY = midY;
            for (int i = 0; i <= drawW; ++i)
            {
                const float phase = ((float)i / (float)drawW) * 2.0f;
                const float raw = 0.68f * std::sin(kTwoPi * phase) + 0.34f * scopeMorphSample(effMorph, phase, ep.fmAmount * 0.4f, 0.0f);
                float shaped = 0.0f;
                if (ep.wsType == 2 && (i % holdIdx != 0))
                    shaped = heldY;
                else
                {
                    shaped = scopeShaperSample(raw, ep.wsType, ep.wsDrive, ep.wsBias, ep.wsMix);
                    heldY = shaped;
                }
                const float cx = (float)(sx + padX + i);
                const float cy = midY - clamp(shaped, -1.12f, 1.12f) * ampY;
                if (i > 0)
                    drawAmberScopeSegment(prevX, prevY, cx, cy, sx + 1, sy + 1, sx + sw - 2, sy + sh - 2);
                prevX = cx;
                prevY = cy;
            }

            const char* wsNames[3] = {"TAPE SAT", "TUBE FOLD", "S950 CRUSH"};
            char info[96];
            std::snprintf(info, sizeof(info), "%s   %.1fx   BIAS %+.2f   MIX %.0f%%",
                          wsNames[clamp(ep.wsType, 0, 2)], ep.wsDrive, ep.wsBias, ep.wsMix * 100.0f);
            drawText(info, sx + 8, sy + sh - 18, sw - 16, 14, fontSmall_, cref(170, 145, 105), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
    }

    void drawFilterGraph(const DubSynthEngine& eng, const EngineParams& ep)
    {
        const int gx = 1064, gy = 368, gw = 94, gh = 86;

        const float envLvl = eng.liveEnvLevel();
        const float lfo1Oct = eng.liveLfo1Oct();
        const float effLpHz = clamp(ep.cutoffHz * std::pow(2.0f, ep.envToCutoff * 4.0f * envLvl + lfo1Oct), 30.0f, 18000.0f);
        const float effBpHz = clamp(ep.bpCutoffHz * std::pow(2.0f, ep.envToCutoff * 2.0f * envLvl), 120.0f, 6000.0f);

        const int pad = 6;
        const int w = gw - 2 * pad;
        const float baseLineY = (float)(gy + gh - 12);
        const float scaleY = (float)(gh - 26);

        float prevX = (float)(gx + pad);
        float prevY = baseLineY;
        for (int i = 0; i <= w; ++i)
        {
            const float normX = (float)i / (float)w;
            const float freq = 20.0f * std::pow(16000.0f / 20.0f, normX);

            // 12dB/oct High-Pass magnitude
            float magHP = 1.0f;
            if (ep.hpCutoffHz > 21.0f)
            {
                const float rHP  = freq / ep.hpCutoffHz;
                const float rHP2 = rHP * rHP;
                magHP = rHP2 / std::sqrt(1.0f + rHP2 * rHP2);
            }

            // 24dB Ladder LP magnitude + resonance peak + Reso Grit harmonic shoulder
            const float rLP = freq / effLpHz;
            const float rLP4 = rLP * rLP * rLP * rLP;
            const float gritShoulder = (ep.resoGrit01 > 0.01f && ep.resonance01 > 0.05f)
                ? (ep.resoGrit01 * ep.resonance01 * 0.28f * std::exp(-14.0f * sq(std::log2(std::max(0.01f, rLP * 0.68f)))))
                : 0.0f;
            const float resoPeak = ep.resonance01 * 1.35f * std::exp(-8.0f * sq(std::log2(std::max(0.01f, rLP)))) + gritShoulder;
            const float magLP = 1.0f / std::sqrt(1.0f + rLP4) + resoPeak;

            // Parallel 12dB Formant BP magnitude
            const float octDistBP = std::log2(std::max(0.01f, freq / effBpHz));
            const float bw = lerp(0.55f, 0.14f, ep.bpReso01);
            const float magBP = ep.bpMix01 * (1.0f + ep.bpReso01 * 0.7f) * std::exp(-sq(octDistBP / bw));

            const float tot = clamp(magHP * (magLP + magBP) * 0.58f, 0.0f, 1.15f);
            const float cx = (float)(gx + pad + i);
            const float cy = baseLineY - tot * scaleY;
            if (i > 0)
                drawAmberScopeSegment(prevX, prevY, cx, cy, gx + 1, gy + 1, gx + gw - 2, gy + gh - 2);
            prevX = cx;
            prevY = cy;
        }
    }

    void drawKnobWidget(const Widget& w, const DubSynthEngine& eng, bool isHovered, bool isActive)
    {
        const float norm = eng.getNormalised(w.paramIdx);
        const float plain = eng.get(w.paramIdx);
        const std::string valStr = eng.param(w.paramIdx).displayWithUnit(plain);

        // Title above
        const GuiColor titleCol = (isHovered || isActive) ? cref(255, 196, 92) : cref(232, 229, 222);
        drawText(w.label.c_str(), w.cx - 42, w.cy - w.radius - 19, 84, 14, fontLabel_, titleCol);

        // Outer ring, smooth anti-aliased value arc, & metallic cap body
        constexpr float kStartAng = -0.75f * kPi;
        constexpr float kEndAng   = +0.75f * kPi;
        const float valAng  = lerp(kStartAng, kEndAng, norm);
        const float zeroAng = w.bipolar ? 0.0f : kStartAng;
        const float arcLo   = std::min(zeroAng, valAng);
        const float arcHi   = std::max(zeroAng, valAng);

        const float sc = uiScale();
        const int kcx = sx((float)w.cx);
        const int kcy = sy((float)w.cy);
        const int r = std::max(7, (int)std::lround((float)w.radius * sc));
        const float arcInner = (float)r + 2.0f * sc;
        const float arcOuter = (float)r + 4.8f * sc;
        const int outerR = (int)std::ceil(arcOuter) + 2;

        for (int dy = -outerR; dy <= outerR; ++dy)
        {
            for (int dx = -outerR; dx <= outerR; ++dx)
            {
                const float d = std::hypot((float)dx, (float)dy);
                if (d <= (float)r - 0.5f)
                {
                    const int shade = clamp(44 - (dy * 12) / std::max(1, r), 24, 60);
                    putPixel(kcx + dx, kcy + dy, rgb((uint8_t)shade, (uint8_t)(shade + 1), (uint8_t)(shade + 4)));
                }
                else if (d <= (float)r + 0.8f * std::max(1.0f, sc))
                {
                    putPixel(kcx + dx, kcy + dy, isActive ? rgb(255, 174, 42) : rgb(78, 76, 72));
                }
                else if (d >= arcInner - 0.7f && d <= arcOuter + 0.7f)
                {
                    const float ang = std::atan2((float)dx, -(float)dy);
                    if (ang >= kStartAng && ang <= kEndAng)
                    {
                        float cov = 1.0f;
                        if (d < arcInner) cov = clamp(1.0f - (arcInner - d) / 0.7f, 0.0f, 1.0f);
                        else if (d > arcOuter) cov = clamp(1.0f - (d - arcOuter) / 0.7f, 0.0f, 1.0f);

                        const bool lit = (ang >= arcLo && ang <= arcHi);
                        if (lit)
                            blendPixel(kcx + dx, kcy + dy, 255, 166, 28, 0.96f * cov);
                        else
                            blendPixel(kcx + dx, kcy + dy, 48, 46, 44, 0.88f * cov);
                    }
                }
            }
        }

        // Pointer line on knob cap (drawLineAA maps logical coordinates to physical pixels)
        const float p0x = (float)w.cx + std::sin(valAng) * ((float)w.radius * 0.25f);
        const float p0y = (float)w.cy - std::cos(valAng) * ((float)w.radius * 0.25f);
        const float p1x = (float)w.cx + std::sin(valAng) * ((float)w.radius * 0.86f);
        const float p1y = (float)w.cy - std::cos(valAng) * ((float)w.radius * 0.86f);
        drawLineAA(p0x, p0y, p1x, p1y, 255, 180, 50, 1.0f, 1.6f);

        // Value readout below
        drawText(valStr.c_str(), w.cx - 42, w.cy + w.radius + 6, 84, 13, fontValue_, cref(255, 174, 42));

        if (!w.subLabel.empty())
        {
            drawText(w.subLabel.c_str(), w.cx - 44, w.cy + w.radius + 19, 88, 12, fontSmall_, cref(138, 134, 126));
        }
    }

    void drawVFaderWidget(const Widget& w, const DubSynthEngine& eng, bool isHovered, bool isActive)
    {
        const float norm = eng.getNormalised(w.paramIdx);
        const float plain = eng.get(w.paramIdx);
        const std::string valStr = eng.param(w.paramIdx).displayWithUnit(plain);

        const GuiColor titleCol = (isHovered || isActive) ? cref(255, 196, 92) : cref(228, 224, 218);
        drawText(w.label.c_str(), w.cx - 21, w.y - 16, 42, 13, fontLabel_, titleCol);

        // Track slot
        fillRoundedRect(w.cx - 4, w.y, 8, w.h, 3, rgb(18, 18, 20), rgb(56, 54, 50));

        // Tick marks
        for (int t = 0; t <= 4; ++t)
        {
            const int ty = w.y + 6 + ((w.h - 12) * t) / 4;
            fillRect(w.cx - 9, ty, 3, 1, rgb(70, 66, 60));
            fillRect(w.cx + 6, ty, 3, 1, rgb(70, 66, 60));
        }

        const int thumbY = w.y + 6 + (int)std::round((1.0f - norm) * (float)(w.h - 12));
        const int fillTop = thumbY;
        const int fillBot = w.y + w.h - 3;
        if (fillBot > fillTop)
        {
            fillRect(w.cx - 2, fillTop, 4, fillBot - fillTop, rgb(235, 148, 22));
        }

        // Fader thumb cap
        fillRoundedRect(w.cx - 11, thumbY - 6, 22, 12, 3, rgb(52, 53, 58), isActive ? rgb(255, 184, 56) : rgb(108, 102, 92));
        fillRect(w.cx - 8, thumbY, 16, 2, rgb(255, 174, 42));

        drawText(valStr.c_str(), w.cx - 22, w.y + w.h + 3, 44, 13, fontValue_, cref(255, 174, 42));
    }

    void drawHFaderWidget(const Widget& w, const DubSynthEngine& eng, bool isHovered, bool isActive)
    {
        const float norm = eng.getNormalised(w.paramIdx);

        // Recessed track slot
        fillRoundedRect(w.x, w.y + 4, w.w, 6, 2, rgb(18, 18, 20), (isHovered || isActive) ? rgb(210, 148, 42) : rgb(58, 54, 48));

        // 0 dB unity tick mark
        const int zeroX = w.x + 4 + (int)std::lround((12.0f / 18.0f) * (float)(w.w - 8));
        fillRect(zeroX, w.y + 1, 1, w.h - 2, rgb(120, 114, 104));

        // Active fill from 0 dB unity to thumb
        const int thumbX = w.x + 4 + (int)std::lround(norm * (float)(w.w - 8));
        const int barLo = std::min(zeroX, thumbX);
        const int barHi = std::max(zeroX, thumbX);
        if (barHi > barLo)
        {
            fillRect(barLo, w.y + 5, barHi - barLo, 4, rgb(235, 148, 22));
        }

        // Thumb cap with amber indicator line
        fillRoundedRect(thumbX - 4, w.y + 1, 8, w.h - 2, 2, rgb(52, 53, 58), isActive ? rgb(255, 184, 56) : rgb(108, 102, 92));
        fillRect(thumbX, w.y + 3, 1, w.h - 6, rgb(255, 174, 42));
    }

    void drawSegSwitchWidget(const Widget& w, const DubSynthEngine& eng, bool isHovered)
    {
        const int cur = eng.getInt(w.paramIdx);
        const int n = std::max(1, (int)w.shortChoices.size());
        const bool isUnisonSpread = (w.paramIdx == kChordSpread && eng.getInt(kChordType) == 0);
        static const char* kUnisonLabels[4] = { "1 Osc", "2 Osc", "3 Osc", "4 Osc" };
        fillRoundedRect(w.x, w.y, w.w, w.h, 4, rgb(19, 20, 22), isHovered ? rgb(120, 98, 62) : rgb(62, 58, 52));

        for (int i = 0; i < n; ++i)
        {
            const int sx0 = w.x + (w.w * i) / n;
            const int sx1 = w.x + (w.w * (i + 1)) / n;
            const int sw = sx1 - sx0;
            const bool active = (i == cur);
            const char* segTxt = isUnisonSpread ? kUnisonLabels[clamp(i, 0, 3)] : w.shortChoices[(size_t)i].c_str();
            if (active)
            {
                fillRoundedRect(sx0 + 2, w.y + 2, sw - 4, w.h - 4, 3, rgb(198, 118, 14), rgb(255, 186, 58));
                drawText(segTxt, sx0, w.y, sw, w.h, fontLabel_, cref(20, 18, 15));
            }
            else
            {
                drawText(segTxt, sx0, w.y, sw, w.h, fontSmall_, cref(182, 178, 170));
            }
        }
    }

    void drawChoiceBoxWidget(const Widget& w, const DubSynthEngine& eng, bool isHovered)
    {
        const int arrowW = (w.w < 100) ? 18 : 22;
        fillRoundedRect(w.x, w.y, w.w, w.h, 4, rgb(20, 21, 24), isHovered ? rgb(210, 148, 42) : rgb(72, 66, 56));
        // Left & Right arrow boxes
        fillRect(w.x + arrowW, w.y + 3, 1, w.h - 6, rgb(52, 48, 42));
        fillRect(w.x + w.w - arrowW, w.y + 3, 1, w.h - 6, rgb(52, 48, 42));
        drawText("<", w.x, w.y, arrowW, w.h, fontLabel_, cref(225, 162, 48));
        drawText(">", w.x + w.w - arrowW, w.y, arrowW, w.h, fontLabel_, cref(225, 162, 48));

        const std::string val = eng.param(w.paramIdx).display(eng.get(w.paramIdx));
        std::string txt = w.label.empty() ? val : (w.label + ": " + val);
        drawText(txt.c_str(), w.x + arrowW + 2, w.y, w.w - 2 * arrowW - 4, w.h, fontLabel_, cref(255, 184, 58));
    }

    void drawCycleButtonWidget(const Widget& w, const DubSynthEngine& eng, bool isHovered)
    {
        fillRoundedRect(w.x, w.y, w.w, w.h, 4, isHovered ? rgb(32, 30, 26) : rgb(20, 21, 24),
                        isHovered ? rgb(255, 184, 58) : rgb(92, 78, 56));
        fillRoundedRect(w.x + 7, w.y + (w.h / 2) - 3, 5, 6, 2, rgb(255, 168, 28), rgb(255, 200, 92));
        const std::string val = eng.param(w.paramIdx).display(eng.get(w.paramIdx));
        std::string txt = w.label.empty() ? val : (w.label + ": " + val);
        drawText(txt.c_str(), w.x + 15, w.y, w.w - 19, w.h, fontLabel_, cref(255, 184, 58));
    }

    void drawHeaderBarDynamic(const DubSynthEngine& eng)
    {
        // 8 Voice Activity LEDs (x=305..422)
        const uint32_t vMask = eng.activeVoiceMask();
        for (int v = 0; v < kNumStabVoices; ++v)
        {
            const int lx = 310 + v * 13;
            const int ly = 33;
            const bool on = (vMask & (1u << v)) != 0;
            fillRoundedRect(lx, ly, 9, 12, 2, on ? rgb(255, 176, 36) : rgb(34, 33, 32), on ? rgb(255, 220, 120) : rgb(62, 58, 52));
        }

        // Preset Selector Bar (x=434, y=18, w=282, h=32)
        fillRoundedRect(434, 18, 28, 32, 4, rgb(32, 33, 37), rgb(78, 68, 52));
        drawText("<", 434, 18, 28, 32, fontPanel_, cref(255, 174, 42));

        fillRoundedRect(466, 18, 216, 32, 4, rgb(18, 19, 22), rgb(110, 88, 52));
        char presetBuf[96];
        const int curProg = eng.currentProgram();
        std::snprintf(presetBuf, sizeof(presetBuf), "PRESET %02d: %s", curProg + 1, eng.programName(curProg));
        drawText(presetBuf, 474, 18, 200, 32, fontPanel_, cref(255, 186, 62));

        fillRoundedRect(686, 18, 28, 32, 4, rgb(32, 33, 37), rgb(78, 68, 52));
        drawText(">", 686, 18, 28, 32, fontPanel_, cref(255, 174, 42));

        // Audition Chord & Panic Buttons (x=726..908)
        const bool auditionOn = (eng.auditionNote() >= 0) || auditionLatched_;
        fillRoundedRect(726, 18, 122, 32, 4, auditionOn ? rgb(210, 126, 16) : rgb(34, 35, 40),
                        auditionOn ? rgb(255, 204, 92) : rgb(92, 78, 56));
        drawText(auditionOn ? "AUDITION [ON]" : "AUDITION CHORD", 726, 18, 122, 32, fontLabel_,
                 auditionOn ? cref(18, 16, 14) : cref(255, 182, 54));

        fillRoundedRect(854, 18, 54, 32, 4, rgb(38, 28, 28), rgb(104, 62, 58));
        drawText("PANIC", 854, 18, 54, 32, fontLabel_, cref(238, 142, 128));

        // Live Parameter LCD Readout (x=916, y=18, w=152, h=32)
        fillRoundedRect(916, 18, 152, 32, 4, rgb(16, 17, 19), rgb(64, 58, 48));
        const int focusWidget = (draggingWidget_ >= 0) ? draggingWidget_ : hoveredWidget_;
        if (focusWidget >= 0 && focusWidget < (int)widgets_.size())
        {
            const int pIdx = widgets_[(size_t)focusWidget].paramIdx;
            const auto& pr = eng.param(pIdx);
            const std::string vText = pr.displayWithUnit(eng.get(pIdx));
            drawText(pr.name.c_str(), 922, 19, 140, 14, fontSmall_, cref(172, 166, 156), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            drawText(vText.c_str(),   922, 33, 140, 15, fontValue_, cref(255, 182, 52),  DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
        else
        {
            const int cType = eng.getInt(kChordType);
            const int cSprd = eng.getInt(kChordSpread);
            if (cType == 0)
            {
                char uniNotes[64];
                std::snprintf(uniNotes, sizeof(uniNotes), "[%d OSC / NOTE]", clamp(cSprd + 1, 1, 4));
                drawText("UNISON DENSITY", 922, 19, 140, 14, fontSmall_, cref(162, 156, 146), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                drawText(uniNotes,         922, 33, 140, 15, fontValue_, cref(255, 178, 48),  DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }
            else
            {
                int cust[4] = {eng.getInt(kCustomSt1), eng.getInt(kCustomSt2), eng.getInt(kCustomSt3), eng.getInt(kCustomSt4)};
                float st[4] = {0, 3, 7, 10};
                ChordStabVoice::getChordSemitones(cType, cSprd, cust, st);
                char chordNotes[64];
                std::snprintf(chordNotes, sizeof(chordNotes), "[%+d, %+d, %+d, %+d st]",
                              (int)std::lround(st[0]), (int)std::lround(st[1]),
                              (int)std::lround(st[2]), (int)std::lround(st[3]));
                drawText("CHORD VOICING", 922, 19, 140, 14, fontSmall_, cref(162, 156, 146), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                drawText(chordNotes,      922, 33, 140, 15, fontValue_, cref(255, 178, 48),  DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }
        }

        // Stereo Output Peak Meters (x=1076..1158, y=18..50)
        const float pL = clamp(eng.peakL(), 0.0f, 1.0f);
        const float pR = clamp(eng.peakR(), 0.0f, 1.0f);
        constexpr int kSegs = 12;
        for (int s = 0; s < kSegs; ++s)
        {
            const float thresh = (float)(s + 1) / (float)kSegs;
            const int sx = 1090 + s * 5;
            const uint32_t activeCol = (s >= 10) ? rgb(245, 78, 56) : (s >= 8) ? rgb(255, 205, 56) : rgb(255, 162, 26);
            fillRect(sx, 21, 4, 10, (pL >= thresh) ? activeCol : rgb(34, 33, 32));
            fillRect(sx, 37, 4, 10, (pR >= thresh) ? activeCol : rgb(34, 33, 32));
        }
    }

    void drawPopupMenu()
    {
        if (!popup_.active || popup_.items.empty()) return;
        const int n = (int)popup_.items.size();
        const int rows = (n + popup_.cols - 1) / popup_.cols;
        const int totalH = rows * popup_.itemH + 8;
        const int totalW = popup_.w;

        fillRoundedRect(popup_.x, popup_.y, totalW, totalH, 5, rgb(22, 23, 26), rgb(255, 172, 38));
        const int colW = (totalW - 8) / popup_.cols;

        for (int i = 0; i < n; ++i)
        {
            const int c = i / rows;
            const int r = i % rows;
            const int ix = popup_.x + 4 + c * colW;
            const int iy = popup_.y + 4 + r * popup_.itemH;
            const bool hov = (i == popup_.hoveredItem);
            if (hov)
                fillRoundedRect(ix, iy, colW, popup_.itemH, 3, rgb(210, 126, 16), rgb(255, 196, 72));
            drawText(popup_.items[(size_t)i].c_str(), ix + 6, iy, colW - 12, popup_.itemH,
                     fontLabel_, hov ? cref(18, 16, 14) : cref(242, 238, 230), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
    }

    void buildStaticBackground()
    {
        if (!pixels_ || dibW_ <= 0 || dibH_ <= 0) return;

        // Background chassis fill
        fillRect(0, 0, kWidth, kHeight, rgb(18, 19, 22));

        // Static Header frame & labels
        fillRoundedRect(12, 10, 1156, 48, 6, rgb(24, 25, 28), rgb(68, 58, 42));
        fillRect(20, 18, 4, 32, rgb(255, 162, 26));
        drawText("FORGERY // DUB-01", 32, 14, 230, 18, fontBrand_, cref(255, 172, 38), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        drawText("DUB TECHNO CHORD SYNTHESIZER  |  8-VOICE 32-OSC", 32, 33, 270, 16, fontSmall_, cref(158, 152, 142), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        drawText("VOICES", 305, 14, 110, 14, fontSmall_, cref(158, 152, 142), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        drawText("L", 1076, 19, 12, 14, fontSmall_, cref(180, 175, 165));
        drawText("R", 1076, 35, 12, 14, fontSmall_, cref(180, 175, 165));

        // Row 1 Panels (without live stage LED; reserve right padding for Stage 0 LED)
        drawModulePanel(12,  66, 456, 162, "PERFORMANCE MACROS & MASTER", "DUB-01 MACRO MATRIX", -1.0f, false, true);
        drawModulePanel(476, 66, 342, 162, "OSC WAVE // MORPH + FM + PWM", "DRAG: MORPH / FM");
        drawModulePanel(826, 66, 342, 162, "SHAPER OUT // PRE-FILTER DRIVE", "DRAG: DRIVE / BIAS");

        // Static CRT Scope frames + graticules + titles
        drawCRTFrame(488, 94, 318, 124);
        drawText("OSC WAVE", 488 + 10, 94 + 4, 120, 16, fontPanel_, cref(210, 170, 108), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        drawCRTFrame(838, 94, 318, 124);
        drawText("SHAPER OUT", 838 + 10, 94 + 4, 120, 16, fontPanel_, cref(210, 170, 108), DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        // Row 2 Panels
        drawModulePanel(12,  236, 572, 232, "1 // CHORD & OSCILLATOR STACK", "OSCS + SUB + NOISE", -1.0f, true);
        drawModulePanel(592, 236, 216, 232, "2 // WAVESHAPER", "", -1.0f, true);
        drawModulePanel(816, 236, 352, 232, "3 // FILTER ENGINE", "HP + LP + BP", -1.0f, true);

        // Pre-Filter Shaper info badge
        fillRoundedRect(604, 386, 192, 30, 4, rgb(20, 21, 24), rgb(56, 52, 44));
        drawText("PRE-FILTER 10Hz DC BLOCK + COMP", 608, 388, 184, 26, fontSmall_, cref(198, 160, 96));

        // Dual Filter response static CRT frame + title
        drawCRTFrame(1064, 368, 94, 86);
        drawText("HP / LP / BP", 1064 + 6, 368 + 3, 94 - 12, 13, fontSmall_, cref(195, 158, 98), DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        // Row 3 Panels
        drawModulePanel(12,  476, 572, 232, "4 // STAB / 8s SWELL ENVELOPES & LFOs", "CONVEX SWELL ADSR", -1.0f, true);
        drawModulePanel(592, 476, 576, 232, "5 // INTEGRATED DUB FX MATRIX", "CHORUS -> DELAY -> REVERB", -1.0f, true);

        // Static ADSR sub-labels in Panel G
        drawText("AMP ADSR (1ms - 8s)",    20,  502, 160, 14, fontSmall_, cref(198, 160, 96));
        drawText("FILTER ADSR (1ms - 8s)", 186, 502, 160, 14, fontSmall_, cref(198, 160, 96));

        drawResizeGrip();
#if defined(_WIN32)
        GdiFlush();
#endif

        const size_t nPix = (size_t)dibW_ * (size_t)dibH_;
        bgPixels_.resize(nPix);
        std::memcpy(bgPixels_.data(), pixels_, nPix * sizeof(uint32_t));
        bgReady_ = true;
    }

    uint64_t computeVisualHash(const DubSynthEngine& eng) const
    {
        uint64_t h = 14695981039346656037ULL;
        auto mixU32 = [&h](uint32_t v) {
            h ^= (uint64_t)v;
            h *= 1099511628211ULL;
        };
        auto mixF32 = [&mixU32](float f) {
            uint32_t b = 0;
            std::memcpy(&b, &f, 4);
            mixU32(b);
        };
        for (int i = 0; i < kNumParams; ++i)
            mixF32(eng.getNormalised(i));
        mixU32((uint32_t)eng.currentProgram());
        mixU32((uint32_t)(hoveredWidget_ + 2));
        mixU32((uint32_t)(draggingWidget_ + 2));
        mixU32((uint32_t)draggingScope_);
        mixU32(popup_.active ? 1u : 0u);
        mixU32((uint32_t)(popup_.hoveredItem + 2));
        mixU32(auditionLatched_ ? 1u : 0u);
        mixU32((uint32_t)(eng.auditionNote() + 2));
        mixU32(eng.activeVoiceMask());
        mixU32(eng.isAudioActive() ? 1u : 0u);
        mixF32(eng.liveEnvLevel());
        mixF32(eng.livePwmPhase());
        mixF32(eng.liveLfo1Oct());
        mixF32(eng.liveMorphMod());
        return h;
    }

    void renderFrame()
    {
        if (!pixels_ || !bridge_) return;
        const DubSynthEngine& eng = bridge_->engine();

        if (!bgReady_ || bgPixels_.size() != (size_t)dibW_ * (size_t)dibH_)
            buildStaticBackground();
        std::memcpy(pixels_, bgPixels_.data(), bgPixels_.size() * sizeof(uint32_t));

        EngineParams ep;
        eng.readEngineParams(ep);

        // Header Bar dynamic elements (Voice LEDs, Preset Selector, Buttons, LCD, Peak Meters)
        drawHeaderBarDynamic(eng);

        // Live Stage Clip LEDs (Stages 0..5)
        drawStageLed(12  + 456 - 18, 66  + 8, eng.stagePeak(0));
        drawStageLed(12  + 572 - 18, 236 + 8, eng.stagePeak(1));
        drawStageLed(592 + 216 - 18, 236 + 8, eng.stagePeak(2));
        drawStageLed(816 + 352 - 18, 236 + 8, eng.stagePeak(3));
        drawStageLed(12  + 572 - 18, 476 + 8, eng.stagePeak(4));
        drawStageLed(592 + 576 - 18, 476 + 8, eng.stagePeak(5));

        // Scopes & Filter Graph (using single readEngineParams copy)
        drawDualScopes(eng, ep);
        drawFilterGraph(eng, ep);

        // Self-oscillation badge in Panel H
        const float effFdbk = eng.get(kDelayFeedback) + eng.get(kMacroDubThrow) * 0.25f;
        const bool selfOsc = effFdbk >= 98.0f;
        fillRoundedRect(1080, 504, 76, 24, 4, selfOsc ? rgb(195, 92, 18) : rgb(22, 23, 26),
                        selfOsc ? rgb(255, 192, 72) : rgb(62, 58, 50));
        drawText(selfOsc ? "SELF-OSC!" : "TAPE SAT", 1080, 504, 76, 24,
                 fontSmall_, selfOsc ? cref(255, 240, 210) : cref(172, 164, 152));

        // Draw all parameter widgets
        for (int i = 0; i < (int)widgets_.size(); ++i)
        {
            const Widget& w = widgets_[(size_t)i];
            const bool hov = (i == hoveredWidget_);
            const bool act = (i == draggingWidget_);
            switch (w.kind)
            {
                case WidgetKind::Knob:        drawKnobWidget(w, eng, hov, act); break;
                case WidgetKind::VFader:      drawVFaderWidget(w, eng, hov, act); break;
                case WidgetKind::HFader:      drawHFaderWidget(w, eng, hov, act); break;
                case WidgetKind::SegSwitch:   drawSegSwitchWidget(w, eng, hov); break;
                case WidgetKind::ChoiceBox:   drawChoiceBoxWidget(w, eng, hov); break;
                case WidgetKind::CycleButton: drawCycleButtonWidget(w, eng, hov); break;
            }
        }

        drawPopupMenu();
        lastVisualHash_ = computeVisualHash(eng);
    }

    static bool isInResizeGrip(int lx, int ly)
    {
        return lx >= kWidth - 22 && ly >= kHeight - 22;
    }

    void drawResizeGrip()
    {
        for (int k = 0; k < 3; ++k)
        {
            const float off = (float)k * 4.0f;
            const float x0 = (float)(kWidth - 15) + off;
            const float y0 = (float)(kHeight - 3);
            const float x1 = (float)(kWidth - 3);
            const float y1 = (float)(kHeight - 15) + off;
            drawLineAA(x0, y0, x1, y1, 218, 154, 48, 0.78f, 1.15f);
        }
    }

    void requestResize(int targetW, int targetH)
    {
        vst3::ViewRect rc{0, 0, targetW, targetH};
        checkSizeConstraint(&rc);
        const int newW = rc.getWidth();
        const int newH = rc.getHeight();
        if (newW == viewW_ && newH == viewH_) return;
        if (plugFrame_)
        {
            plugFrame_->resizeView(this, &rc);
        }
        if (viewW_ != newW || viewH_ != newH)
        {
            onSize(&rc);
        }
    }

    // --- Hit Testing & Interaction ---
    static bool ptInRect(int px, int py, int rx, int ry, int rw, int rh)
    {
        return px >= rx && px < rx + rw && py >= ry && py < ry + rh;
    }

    int hitTestWidget(int mx, int my) const
    {
        for (int i = 0; i < (int)widgets_.size(); ++i)
        {
            const Widget& w = widgets_[(size_t)i];
            if (ptInRect(mx, my, w.x, w.y, w.w, w.h))
                return i;
        }
        return -1;
    }

    void setParamNormFromGui(int paramIdx, float newNorm)
    {
        if (!bridge_) return;
        newNorm = clamp(newNorm, 0.0f, 1.0f);
        bridge_->engine().setNormalised(paramIdx, newNorm);
        bridge_->performEditParam((vst3::ParamID)paramIdx, (double)newNorm);
    }

    void resetParamToDefault(int paramIdx)
    {
        if (!bridge_) return;
        const auto& pr = bridge_->engine().param(paramIdx);
        const float defNorm = pr.toNormalised(pr.def);
        bridge_->beginEditParam((vst3::ParamID)paramIdx);
        setParamNormFromGui(paramIdx, defNorm);
        bridge_->endEditParam((vst3::ParamID)paramIdx);
    }

    void openPopupForChoice(int paramIdx, int anchorX, int anchorY, int minW)
    {
        if (!bridge_) return;
        popup_.active = true;
        popup_.paramIdx = paramIdx;
        popup_.hoveredItem = -1;
        popup_.items.clear();

        if (paramIdx == -3)
        {
            popup_.items = { "50%", "65%", "75%", "85%", "100% (Default)", "125%", "150%", "200%" };
            popup_.cols = 1;
            popup_.w = std::max(minW, 132);
        }
        else if (paramIdx == -2)
        {
            const int n = bridge_->engine().numPrograms();
            for (int i = 0; i < n; ++i)
            {
                char buf[64];
                std::snprintf(buf, sizeof(buf), "%02d  %s", i + 1, bridge_->engine().programName(i));
                popup_.items.push_back(buf);
            }
            popup_.cols = 1;
            popup_.w = std::max(minW, 216);
        }
        else
        {
            const auto& choices = bridge_->engine().param(paramIdx).choices;
            popup_.items = choices;
            popup_.cols = (choices.size() > 10) ? 2 : 1;
            popup_.w = std::max(minW, popup_.cols * 110);
        }

        const int rows = ((int)popup_.items.size() + popup_.cols - 1) / popup_.cols;
        const int totalH = rows * popup_.itemH + 8;
        popup_.x = clamp(anchorX, 12, kWidth - popup_.w - 12);
        popup_.y = (anchorY + totalH > kHeight - 12) ? (anchorY - totalH - 26) : anchorY;
        popup_.y = clamp(popup_.y, 12, std::max(12, kHeight - totalH - 12));
    }

    void handleWheelOnWidget(const Widget& w, float wheelDelta)
    {
        if (!bridge_) return;
        auto& eng = bridge_->engine();
        const auto& pr = eng.param(w.paramIdx);
        bridge_->beginEditParam((vst3::ParamID)w.paramIdx);
        if (pr.kind == ParamSpec::Kind::Choice || pr.kind == ParamSpec::Kind::Int)
        {
            const float step = (wheelDelta > 0.0f) ? 1.0f : -1.0f;
            const float nextPlain = clamp(eng.get(w.paramIdx) + step, pr.min, pr.max);
            setParamNormFromGui(w.paramIdx, pr.toNormalised(nextPlain));
        }
        else
        {
            const float curNorm = eng.getNormalised(w.paramIdx);
            setParamNormFromGui(w.paramIdx, curNorm + wheelDelta * 0.04f);
        }
        bridge_->endEditParam((vst3::ParamID)w.paramIdx);
        invalidateView();
    }

    void onMouseDown(int mx, int my, bool rightButton, bool doubleClick)
    {
        if (!bridge_) return;
        auto& eng = bridge_->engine();

        // 0. Check open Popup Menu first
        if (popup_.active)
        {
            const int n = (int)popup_.items.size();
            const int rows = (n + popup_.cols - 1) / popup_.cols;
            const int totalH = rows * popup_.itemH + 8;
            if (ptInRect(mx, my, popup_.x, popup_.y, popup_.w, totalH))
            {
                const int colW = (popup_.w - 8) / popup_.cols;
                const int c = clamp((mx - (popup_.x + 4)) / std::max(1, colW), 0, popup_.cols - 1);
                const int r = clamp((my - (popup_.y + 4)) / popup_.itemH, 0, rows - 1);
                const int idx = c * rows + r;
                if (idx >= 0 && idx < n)
                {
                    if (popup_.paramIdx == -3)
                    {
                        static const int kZoomPcts[] = { 50, 65, 75, 85, 100, 125, 150, 200 };
                        const int pct = kZoomPcts[clamp(idx, 0, 7)];
                        popup_.active = false;
                        requestResize((kWidth * pct) / 100, (kHeight * pct) / 100);
                        invalidateView();
                        return;
                    }
                    else if (popup_.paramIdx == -2)
                    {
                        bridge_->selectPresetFromGui(idx);
                    }
                    else
                    {
                        const auto& pr = eng.param(popup_.paramIdx);
                        bridge_->beginEditParam((vst3::ParamID)popup_.paramIdx);
                        setParamNormFromGui(popup_.paramIdx, pr.toNormalised((float)idx));
                        bridge_->endEditParam((vst3::ParamID)popup_.paramIdx);
                    }
                }
            }
            popup_.active = false;
            invalidateView();
            return;
        }

        // 0b. Bottom-right Resize Grip
        if (isInResizeGrip(mx, my))
        {
            if (rightButton)
            {
                openPopupForChoice(-3, kWidth - 144, kHeight, 132);
                invalidateView();
                return;
            }
            if (doubleClick)
            {
                requestResize(kWidth, kHeight);
                invalidateView();
                return;
            }
            draggingResize_ = true;
            getScreenCursorPos(resizeStartScreenX_, resizeStartScreenY_);
            resizeStartW_ = viewW_;
            resizeStartH_ = viewH_;
            setMouseCapture(true);
            return;
        }

        // 1. Header Preset Controls
        if (ptInRect(mx, my, 434, 18, 28, 32)) // Prev Preset
        {
            const int next = (eng.currentProgram() + eng.numPrograms() - 1) % eng.numPrograms();
            bridge_->selectPresetFromGui(next);
            invalidateView();
            return;
        }
        if (ptInRect(mx, my, 686, 18, 28, 32)) // Next Preset
        {
            const int next = (eng.currentProgram() + 1) % eng.numPrograms();
            bridge_->selectPresetFromGui(next);
            invalidateView();
            return;
        }
        if (ptInRect(mx, my, 466, 18, 216, 32)) // Preset Dropdown
        {
            openPopupForChoice(-2, 466, 52, 216);
            invalidateView();
            return;
        }

        // 2. Audition Chord & Panic Buttons
        if (ptInRect(mx, my, 726, 18, 122, 32))
        {
            if (rightButton)
            {
                auditionLatched_ = !auditionLatched_;
                eng.setAuditionNote(auditionLatched_ ? 60 : -1);
            }
            else
            {
                auditionLatched_ = false;
                auditionHolding_ = true;
                eng.setAuditionNote(60);
                setMouseCapture(true);
            }
            invalidateView();
            return;
        }
        if (ptInRect(mx, my, 854, 18, 54, 32))
        {
            auditionLatched_ = false;
            auditionHolding_ = false;
            eng.setAuditionNote(-1);
            eng.requestPanic();
            invalidateView();
            return;
        }

        // 3. Interactive Scopes & Filter Graph Dragging
        if (ptInRect(mx, my, 488, 94, 318, 124)) // Left Scope -> Morph (X) & FM (Y)
        {
            draggingScope_ = 1;
            setMouseCapture(true);
            bridge_->beginEditParam(kOscWave);
            bridge_->beginEditParam(kFmAmount);
            onMouseMove(mx, my, false);
            return;
        }
        if (ptInRect(mx, my, 838, 94, 318, 124)) // Right Scope -> WS Drive (X) & WS Bias (Y)
        {
            draggingScope_ = 2;
            setMouseCapture(true);
            bridge_->beginEditParam(kWsDrive);
            bridge_->beginEditParam(kWsBias);
            onMouseMove(mx, my, false);
            return;
        }
        if (ptInRect(mx, my, 1064, 368, 94, 86)) // Filter Graph -> LP Cutoff (X) & LP Reso (Y)
        {
            draggingScope_ = 3;
            setMouseCapture(true);
            bridge_->beginEditParam(kCutoff);
            bridge_->beginEditParam(kResonance);
            onMouseMove(mx, my, false);
            return;
        }

        // 4. Widgets
        const int hit = hitTestWidget(mx, my);
        if (hit < 0) return;
        const Widget& w = widgets_[(size_t)hit];

        if (w.kind == WidgetKind::CycleButton)
        {
            if (rightButton)
            {
                openPopupForChoice(w.paramIdx, w.x, w.y + w.h + 2, w.w);
            }
            else
            {
                const auto& pr = eng.param(w.paramIdx);
                const int n = std::max(1, (int)pr.choices.size());
                const int cur = eng.getInt(w.paramIdx);
                const int next = (cur + 1) % n;
                bridge_->beginEditParam((vst3::ParamID)w.paramIdx);
                setParamNormFromGui(w.paramIdx, pr.toNormalised((float)next));
                bridge_->endEditParam((vst3::ParamID)w.paramIdx);
            }
            invalidateView();
            return;
        }

        if (rightButton || doubleClick)
        {
            resetParamToDefault(w.paramIdx);
            invalidateView();
            return;
        }

        if (w.kind == WidgetKind::SegSwitch)
        {
            const int n = std::max(1, (int)w.shortChoices.size());
            const int seg = clamp(((mx - w.x) * n) / std::max(1, w.w), 0, n - 1);
            const auto& pr = eng.param(w.paramIdx);
            bridge_->beginEditParam((vst3::ParamID)w.paramIdx);
            setParamNormFromGui(w.paramIdx, pr.toNormalised((float)seg));
            bridge_->endEditParam((vst3::ParamID)w.paramIdx);
            invalidateView();
            return;
        }

        if (w.kind == WidgetKind::ChoiceBox)
        {
            const int arrowW = (w.w < 100) ? 18 : 22;
            const auto& pr = eng.param(w.paramIdx);
            const int n = std::max(1, (int)pr.choices.size());
            const int cur = eng.getInt(w.paramIdx);
            if (mx < w.x + arrowW)
            {
                const int next = (cur + n - 1) % n;
                bridge_->beginEditParam((vst3::ParamID)w.paramIdx);
                setParamNormFromGui(w.paramIdx, pr.toNormalised((float)next));
                bridge_->endEditParam((vst3::ParamID)w.paramIdx);
            }
            else if (mx >= w.x + w.w - arrowW)
            {
                const int next = (cur + 1) % n;
                bridge_->beginEditParam((vst3::ParamID)w.paramIdx);
                setParamNormFromGui(w.paramIdx, pr.toNormalised((float)next));
                bridge_->endEditParam((vst3::ParamID)w.paramIdx);
            }
            else
            {
                openPopupForChoice(w.paramIdx, w.x, w.y + w.h + 2, w.w);
            }
            invalidateView();
            return;
        }

        // Knob, Vertical Fader, or Horizontal Header Fader drag start
        draggingWidget_ = hit;
        dragStartX_     = mx;
        dragStartY_     = my;
        dragStartNorm_  = eng.getNormalised(w.paramIdx);
        bridge_->beginEditParam((vst3::ParamID)w.paramIdx);
        setMouseCapture(true);
        invalidateView();
    }

    void onMouseMove(int mx, int my, bool shiftDown)
    {
        if (!bridge_) return;

        if (draggingResize_)
        {
            int curSX = 0, curSY = 0;
            getScreenCursorPos(curSX, curSY);
            const int reqW = resizeStartW_ + (curSX - resizeStartScreenX_);
            const int reqH = resizeStartH_ + (curSY - resizeStartScreenY_);
            requestResize(reqW, reqH);
            invalidateView();
            return;
        }

        if (popup_.active)
        {
            const int n = (int)popup_.items.size();
            const int rows = (n + popup_.cols - 1) / popup_.cols;
            const int totalH = rows * popup_.itemH + 8;
            int hov = -1;
            if (ptInRect(mx, my, popup_.x, popup_.y, popup_.w, totalH))
            {
                const int colW = (popup_.w - 8) / popup_.cols;
                const int c = clamp((mx - (popup_.x + 4)) / std::max(1, colW), 0, popup_.cols - 1);
                const int r = clamp((my - (popup_.y + 4)) / popup_.itemH, 0, rows - 1);
                const int idx = c * rows + r;
                if (idx >= 0 && idx < n) hov = idx;
            }
            if (hov != popup_.hoveredItem)
            {
                popup_.hoveredItem = hov;
                invalidateView();
            }
            return;
        }

        if (draggingScope_ == 1)
        {
            const float nx = clamp((float)(mx - 498) / 298.0f, 0.0f, 1.0f);
            const float ny = clamp(1.0f - (float)(my - 104) / 104.0f, 0.0f, 1.0f);
            setParamNormFromGui(kOscWave, nx);
            setParamNormFromGui(kFmAmount, ny);
            invalidateView();
            return;
        }
        if (draggingScope_ == 2)
        {
            const float nx = clamp((float)(mx - 848) / 298.0f, 0.0f, 1.0f);
            const float ny = clamp(1.0f - (float)(my - 104) / 104.0f, 0.0f, 1.0f);
            setParamNormFromGui(kWsDrive, nx);
            setParamNormFromGui(kWsBias, ny);
            invalidateView();
            return;
        }
        if (draggingScope_ == 3)
        {
            const float nx = clamp((float)(mx - 1070) / 82.0f, 0.0f, 1.0f);
            const float ny = clamp(1.0f - (float)(my - 374) / 74.0f, 0.0f, 1.0f);
            setParamNormFromGui(kCutoff, nx);
            setParamNormFromGui(kResonance, ny);
            invalidateView();
            return;
        }

        if (draggingWidget_ >= 0 && draggingWidget_ < (int)widgets_.size())
        {
            const Widget& w = widgets_[(size_t)draggingWidget_];
            float delta = 0.0f;
            if (w.kind == WidgetKind::HFader)
            {
                const float sens = shiftDown ? 300.0f : 65.0f;
                delta = ((float)(mx - dragStartX_) + (float)(dragStartY_ - my) * 0.5f) / sens;
            }
            else
            {
                const float sens = shiftDown ? 700.0f : ((w.kind == WidgetKind::VFader) ? 106.0f : 150.0f);
                delta = (float)(dragStartY_ - my) / sens;
            }
            const float nextNorm = clamp(dragStartNorm_ + delta, 0.0f, 1.0f);
            setParamNormFromGui(w.paramIdx, nextNorm);
            dragStartX_ = mx;
            dragStartY_ = my;
            dragStartNorm_ = nextNorm;
            invalidateView();
            return;
        }

        const int hit = hitTestWidget(mx, my);
        if (hit != hoveredWidget_)
        {
            hoveredWidget_ = hit;
            invalidateView();
        }
    }

    void onMouseUp()
    {
        if (draggingResize_)
        {
            draggingResize_ = false;
            setMouseCapture(false);
            invalidateView();
        }
        if (auditionHolding_)
        {
            auditionHolding_ = false;
            if (bridge_ && !auditionLatched_) bridge_->engine().setAuditionNote(-1);
            setMouseCapture(false);
            invalidateView();
        }
        if (draggingScope_ != 0)
        {
            if (bridge_)
            {
                if (draggingScope_ == 1) { bridge_->endEditParam(kOscWave); bridge_->endEditParam(kFmAmount); }
                if (draggingScope_ == 2) { bridge_->endEditParam(kWsDrive); bridge_->endEditParam(kWsBias); }
                if (draggingScope_ == 3) { bridge_->endEditParam(kCutoff);  bridge_->endEditParam(kResonance); }
            }
            draggingScope_ = 0;
            setMouseCapture(false);
            invalidateView();
        }
        if (draggingWidget_ >= 0 && draggingWidget_ < (int)widgets_.size())
        {
            const int pIdx = widgets_[(size_t)draggingWidget_].paramIdx;
            draggingWidget_ = -1;
            if (bridge_) bridge_->endEditParam((vst3::ParamID)pIdx);
            setMouseCapture(false);
            invalidateView();
        }
    }

#if defined(_WIN32)
    // --- Win32 Window Class & Proc ---
    static void registerWindowClass()
    {
        static bool registered = false;
        if (registered) return;
        WNDCLASSEXW wc{};
        wc.cbSize        = sizeof(WNDCLASSEXW);
        wc.style         = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc   = &DubSynthPlugView::wndProc;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = kWindowClassName;
        RegisterClassExW(&wc);
        registered = true;
    }

    void blitToHDC(HDC hdc)
    {
        if (!memDC_ || !hdc) return;
        if (viewW_ == dibW_ && viewH_ == dibH_)
        {
            BitBlt(hdc, 0, 0, viewW_, viewH_, memDC_, 0, 0, SRCCOPY);
        }
        else
        {
            SetStretchBltMode(hdc, HALFTONE);
            SetBrushOrgEx(hdc, 0, 0, nullptr);
            StretchBlt(hdc, 0, 0, viewW_, viewH_, memDC_, 0, 0, dibW_, dibH_, SRCCOPY);
        }
    }

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        DubSynthPlugView* self = nullptr;
        if (msg == WM_NCCREATE)
        {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<DubSynthPlugView*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        else
        {
            self = reinterpret_cast<DubSynthPlugView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }

        if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);

        switch (msg)
        {
            case WM_ERASEBKGND:
                return 1;

            case WM_SIZE:
            {
                const int nw = LOWORD(lParam);
                const int nh = HIWORD(lParam);
                if (nw > 0 && nh > 0)
                {
                    const int cw = clamp(nw, kMinWidth,  kMaxWidth);
                    const int ch = clamp(nh, kMinHeight, kMaxHeight);
                    if (cw != self->viewW_ || ch != self->viewH_)
                    {
                        self->viewW_ = cw;
                        self->viewH_ = ch;
                        if (self->bridge_) self->bridge_->setViewSize(cw, ch);
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }

            case WM_SETCURSOR:
            {
                if (LOWORD(lParam) == HTCLIENT)
                {
                    POINT pt{};
                    GetCursorPos(&pt);
                    ScreenToClient(hwnd, &pt);
                    const int lx = self->toLogicalX(pt.x);
                    const int ly = self->toLogicalY(pt.y);
                    if (self->draggingResize_ || isInResizeGrip(lx, ly))
                    {
                        SetCursor(LoadCursor(nullptr, IDC_SIZENWSE));
                        return TRUE;
                    }
                }
                break;
            }

            case WM_PAINT:
            {
                PAINTSTRUCT ps;
                HDC hdc = BeginPaint(hwnd, &ps);
                self->ensureDIB();
                self->renderFrame();
                self->blitToHDC(hdc);
                EndPaint(hwnd, &ps);
                return 0;
            }

            case WM_PRINTCLIENT:
            {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                self->ensureDIB();
                self->renderFrame();
                self->blitToHDC(hdc);
                return 0;
            }

            case WM_TIMER:
                if (wParam == kTimerId && self->bridge_)
                {
                    const DubSynthEngine& eng = self->bridge_->engine();
                    const bool hotMeters = (eng.peakL() > 1e-4f || eng.peakR() > 1e-4f || eng.isAudioActive());
                    const uint64_t h = self->computeVisualHash(eng);
                    if (hotMeters || h != self->lastVisualHash_)
                        InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;

            case WM_LBUTTONDOWN:
                self->onMouseDown(self->toLogicalX(GET_X_LPARAM(lParam)), self->toLogicalY(GET_Y_LPARAM(lParam)), false, false);
                return 0;

            case WM_LBUTTONDBLCLK:
                self->onMouseDown(self->toLogicalX(GET_X_LPARAM(lParam)), self->toLogicalY(GET_Y_LPARAM(lParam)), false, true);
                return 0;

            case WM_RBUTTONDOWN:
                self->onMouseDown(self->toLogicalX(GET_X_LPARAM(lParam)), self->toLogicalY(GET_Y_LPARAM(lParam)), true, false);
                return 0;

            case WM_MOUSEMOVE:
                self->onMouseMove(self->toLogicalX(GET_X_LPARAM(lParam)), self->toLogicalY(GET_Y_LPARAM(lParam)), (wParam & MK_SHIFT) != 0);
                return 0;

            case WM_LBUTTONUP:
            case WM_RBUTTONUP:
                self->onMouseUp();
                return 0;

            case WM_MOUSEWHEEL:
            {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd, &pt);
                const int hit = self->hitTestWidget(self->toLogicalX(pt.x), self->toLogicalY(pt.y));
                if (hit >= 0)
                {
                    const float dist = (float)GET_WHEEL_DELTA_WPARAM(wParam) / (float)WHEEL_DELTA;
                    self->handleWheelOnWidget(self->widgets_[(size_t)hit], dist);
                }
                return 0;
            }

            default:
                break;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
#endif // _WIN32

    std::atomic<vst3::uint32> refCount_{1};
    IGuiParameterBridge* bridge_ = nullptr;
    vst3::IPlugFrame* plugFrame_ = nullptr;
#if defined(_WIN32)
    HWND hwnd_ = nullptr;
#elif defined(__APPLE__)
    mac_gui::Host* macHost_ = nullptr;
#endif
    int viewW_ = kWidth;
    int viewH_ = kHeight;

#if defined(_WIN32)
    HDC memDC_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ oldBmp_ = nullptr;
#endif
    uint32_t* pixels_ = nullptr;
    int dibW_ = 0;
    int dibH_ = 0;
    std::vector<uint32_t> bgPixels_;
    bool bgReady_ = false;
    uint64_t lastVisualHash_ = 0;

#if defined(_WIN32)
    HFONT fontBrand_ = nullptr;
    HFONT fontPanel_ = nullptr;
    HFONT fontLabel_ = nullptr;
    HFONT fontValue_ = nullptr;
    HFONT fontSmall_ = nullptr;
#else
    GuiFontHandle fontBrand_ = 0;
    GuiFontHandle fontPanel_ = 1;
    GuiFontHandle fontLabel_ = 2;
    GuiFontHandle fontValue_ = 3;
    GuiFontHandle fontSmall_ = 4;
#endif

    std::vector<Widget> widgets_;
    int hoveredWidget_  = -1;
    int draggingWidget_ = -1;
    int draggingScope_  = 0;
    int dragStartX_     = 0;
    int dragStartY_     = 0;
    float dragStartNorm_ = 0.0f;

    bool auditionHolding_ = false;
    bool auditionLatched_ = false;
    bool draggingResize_  = false;
    int resizeStartScreenX_ = 0;
    int resizeStartScreenY_ = 0;
    int resizeStartW_ = kWidth;
    int resizeStartH_ = kHeight;
    PopupMenuState popup_;
};

} // namespace dubsynth

#endif // DUB_SYNTH_GUI_H
