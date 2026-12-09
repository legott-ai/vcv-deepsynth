#pragma once

// DeepSynth boutique hardware UI kit for VCV Rack 2.
//
// The panel SVGs (res/DeepSynth*.svg) carry geometry only: faceplate gradient,
// bevels, recessed bays, dividers and knob tick marks. NanoSVG drops <text>, so
// every word, badge, display and lit element on the panel is drawn here with
// NanoVG.

#include <rack.hpp>
#include "../core/account_session.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace deepsynth::ui_helpers {

using namespace rack;

// ---------------------------------------------------------------------------
// Palette
// ---------------------------------------------------------------------------
namespace pal {
inline NVGcolor inkHi() { return nvgRGB(0xe2, 0xe8, 0xf0); }
inline NVGcolor inkTitle() { return nvgRGB(0xf1, 0xf5, 0xf9); }
inline NVGcolor inkMid() { return nvgRGB(0x94, 0xa3, 0xb8); }
inline NVGcolor inkLow() { return nvgRGB(0x64, 0x74, 0x8b); }
inline NVGcolor inkFaint() { return nvgRGB(0x47, 0x52, 0x63); }
inline NVGcolor oledBg() { return nvgRGB(0x07, 0x09, 0x0d); }
inline NVGcolor oledRim() { return nvgRGB(0x24, 0x2a, 0x36); }
inline NVGcolor oledGrid() { return nvgRGB(0x12, 0x17, 0x20); }
inline NVGcolor track() { return nvgRGB(0x1b, 0x20, 0x2a); }
inline NVGcolor emerald() { return nvgRGB(0x34, 0xd3, 0x99); }
inline NVGcolor cyan() { return nvgRGB(0x38, 0xbd, 0xf8); }
inline NVGcolor amber() { return nvgRGB(0xfb, 0xbf, 0x24); }
inline NVGcolor violet() { return nvgRGB(0xa7, 0x8b, 0xfa); }
inline NVGcolor rose() { return nvgRGB(0xfb, 0x71, 0x85); }
inline NVGcolor red() { return nvgRGB(0xf8, 0x71, 0x71); }

inline NVGcolor withAlpha(NVGcolor c, float a) {
    c.a = a;
    return c;
}
inline NVGcolor mix(NVGcolor a, NVGcolor b, float t) {
    return nvgLerpRGBA(a, b, std::clamp(t, 0.f, 1.f));
}
} // namespace pal

inline void setUiFont(NVGcontext* vg) {
    if (APP && APP->window && APP->window->uiFont && APP->window->uiFont->handle >= 0) {
        nvgFontFaceId(vg, APP->window->uiFont->handle);
    }
}

// Monospace face used by LedDisplay text; falls back to the UI font.
inline void setMonoFont(NVGcontext* vg) {
    if (APP && APP->window) {
        std::shared_ptr<window::Font> font = APP->window->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
        if (font && font->handle >= 0) {
            nvgFontFaceId(vg, font->handle);
            return;
        }
    }
    setUiFont(vg);
}

inline float textWidth(NVGcontext* vg, const char* text) {
    float bounds[4] = {0.f, 0.f, 0.f, 0.f};
    nvgTextBounds(vg, 0.f, 0.f, text, nullptr, bounds);
    return bounds[2] - bounds[0];
}

// Trims `text` with a trailing ellipsis so it fits in `maxW` px at the current font.
inline std::string fitText(NVGcontext* vg, const std::string& text, float maxW) {
    if (text.empty() || textWidth(vg, text.c_str()) <= maxW) return text;
    std::string s = text;
    while (!s.empty()) {
        s.pop_back();
        std::string t = s + "...";
        if (textWidth(vg, t.c_str()) <= maxW) return t;
    }
    return "";
}

inline std::string upper(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// Soft circular glow, used for LEDs and lit arcs on the light layer.
inline void drawGlow(NVGcontext* vg, float cx, float cy, float r, NVGcolor c, float strength = 0.35f) {
    nvgBeginPath(vg);
    nvgCircle(vg, cx, cy, r * 2.2f);
    nvgFillPaint(vg, nvgRadialGradient(vg, cx, cy, r * 0.3f, r * 2.2f, pal::withAlpha(c, strength), pal::withAlpha(c, 0.f)));
    nvgFill(vg);
}

// ---------------------------------------------------------------------------
// Silkscreen typography
// ---------------------------------------------------------------------------

// Plain centered label (kept for small one-off captions).
inline void drawSmallLabel(const widget::Widget::DrawArgs& args,
                           float x,
                           float y,
                           const char* text,
                           NVGcolor col = pal::inkMid(),
                           float fontSize = 7.5f) {
    setUiFont(args.vg);
    nvgFontSize(args.vg, fontSize);
    nvgTextLetterSpacing(args.vg, 0.4f);
    nvgTextAlign(args.vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(args.vg, col);
    nvgText(args.vg, x, y, text, nullptr);
    nvgTextLetterSpacing(args.vg, 0.f);
}

// Micro uppercase group header with an optional hairline running to the right.
inline void drawSectionLabel(const widget::Widget::DrawArgs& args,
                             float x,
                             float y,
                             const char* text,
                             NVGcolor col = pal::inkLow(),
                             int align = NVG_ALIGN_LEFT,
                             float ruleTo = -1.f) {
    NVGcontext* vg = args.vg;
    setUiFont(vg);
    nvgFontSize(vg, 6.2f);
    nvgTextLetterSpacing(vg, 1.1f);
    nvgTextAlign(vg, align | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, col);
    nvgText(vg, x, y, text, nullptr);
    if (ruleTo > 0.f && align == NVG_ALIGN_LEFT) {
        float w = textWidth(vg, text) + 4.f;
        if (x + w < ruleTo) {
            nvgBeginPath(vg);
            nvgMoveTo(vg, x + w, y + 0.5f);
            nvgLineTo(vg, ruleTo, y + 0.5f);
            nvgStrokeWidth(vg, 0.6f);
            nvgStrokeColor(vg, pal::withAlpha(col, 0.35f));
            nvgStroke(vg);
        }
    }
    nvgTextLetterSpacing(vg, 0.f);
}

// Jack caption. Inputs are muted silkscreen; outputs are inverted pills.
inline void drawJackLabel(const widget::Widget::DrawArgs& args,
                          float x,
                          float y,
                          const char* text,
                          bool isOutput = false,
                          NVGcolor accent = pal::inkHi()) {
    NVGcontext* vg = args.vg;
    setUiFont(vg);
    nvgFontSize(vg, 6.6f);
    nvgTextLetterSpacing(vg, 0.6f);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    if (isOutput) {
        float w = textWidth(vg, text) + 7.f;
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x - w * 0.5f, y - 4.3f, w, 8.6f, 4.3f);
        nvgFillColor(vg, pal::mix(pal::inkHi(), accent, 0.18f));
        nvgFill(vg);
        nvgFillColor(vg, nvgRGB(0x0d, 0x0f, 0x14));
    } else {
        nvgFillColor(vg, pal::inkMid());
    }
    nvgText(vg, x, y + 0.3f, text, nullptr);
    nvgTextLetterSpacing(vg, 0.f);
}

// Two-state switch legend: `left` and `right` sit either side of a toggle;
// the active side is lit in the accent colour.
inline void drawSwitchLegend(const widget::Widget::DrawArgs& args,
                             float cx,
                             float cy,
                             float halfGap,
                             const char* left,
                             const char* right,
                             bool rightActive,
                             NVGcolor accent) {
    NVGcontext* vg = args.vg;
    setUiFont(vg);
    nvgFontSize(vg, 7.0f);
    nvgTextLetterSpacing(vg, 0.7f);
    nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, rightActive ? pal::inkLow() : accent);
    nvgText(vg, cx - halfGap, cy, left, nullptr);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, rightActive ? accent : pal::inkLow());
    nvgText(vg, cx + halfGap, cy, right, nullptr);
    nvgTextLetterSpacing(vg, 0.f);
}

// ---------------------------------------------------------------------------
// Header
// ---------------------------------------------------------------------------

// Title + accent pip inside the machined header bar (bar geometry lives in the
// SVG at y 5.8..13.4 mm), and a subtitle badge at the panel foot.
inline void drawPanelHeader(const widget::Widget::DrawArgs& args,
                            float widthPx,
                            float heightPx,
                            const char* title,
                            const char* subtitle,
                            NVGcolor accent = pal::cyan()) {
    NVGcontext* vg = args.vg;
    const float barY = mm2px(5.8f);
    const float barH = mm2px(7.6f);
    const float midY = barY + barH * 0.5f;

    // Accent pip at the left end of the bar.
    const float pipX = mm2px(5.6f);
    nvgBeginPath(vg);
    nvgRoundedRect(vg, pipX, midY - mm2px(1.7f), mm2px(1.0f), mm2px(3.4f), 1.2f);
    nvgFillColor(vg, accent);
    nvgFill(vg);

    setUiFont(vg);
    nvgFontSize(vg, 11.0f);
    nvgTextLetterSpacing(vg, 1.6f);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    // Faux-bold: two passes half a pixel apart.
    nvgFillColor(vg, pal::inkTitle());
    nvgText(vg, widthPx * 0.5f, midY + 0.5f, title, nullptr);
    nvgText(vg, widthPx * 0.5f + 0.45f, midY + 0.5f, title, nullptr);
    nvgTextLetterSpacing(vg, 0.f);

    // Subtitle badge at the panel foot.
    nvgFontSize(vg, 6.4f);
    nvgTextLetterSpacing(vg, 1.4f);
    const float footY = heightPx - mm2px(4.9f);
    float w = textWidth(vg, subtitle) + 12.f;
    nvgBeginPath(vg);
    nvgRoundedRect(vg, widthPx * 0.5f - w * 0.5f, footY - 5.f, w, 10.f, 5.f);
    nvgFillColor(vg, nvgRGB(0x10, 0x13, 0x19));
    nvgFill(vg);
    nvgStrokeWidth(vg, 0.8f);
    nvgStrokeColor(vg, nvgRGB(0x26, 0x2b, 0x36));
    nvgStroke(vg);
    nvgBeginPath(vg);
    nvgCircle(vg, widthPx * 0.5f - w * 0.5f + 5.f, footY, 1.3f);
    nvgFillColor(vg, pal::withAlpha(accent, 0.8f));
    nvgFill(vg);
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, pal::inkLow());
    nvgText(vg, widthPx * 0.5f + 2.f, footY + 0.3f, subtitle, nullptr);
    nvgTextLetterSpacing(vg, 0.f);
}

// ---------------------------------------------------------------------------
// Knob value ring
// ---------------------------------------------------------------------------

// 270-ish degree ring around a Rack RoundKnob (Rack sweeps -0.83*PI..+0.83*PI
// from 12 o'clock). Draw on the light layer so the lit arc stays bright in a
// dimmed room. Bipolar rings light from the centre detent outwards.
inline void drawKnobArc(const widget::Widget::DrawArgs& args,
                        app::ParamWidget* knob,
                        NVGcolor accent,
                        bool bipolar = false) {
    if (!knob) return;
    NVGcontext* vg = args.vg;
    const math::Vec c = knob->box.getCenter();
    const float r = knob->box.size.x * 0.5f + 2.4f;
    const float a0 = static_cast<float>(-M_PI * 0.5 - 0.83 * M_PI);
    const float a1 = static_cast<float>(-M_PI * 0.5 + 0.83 * M_PI);
    const float amid = static_cast<float>(-M_PI * 0.5);

    float v = 0.5f;
    if (engine::ParamQuantity* pq = knob->getParamQuantity()) {
        v = std::clamp(pq->getScaledValue(), 0.f, 1.f);
    }
    const float av = a0 + (a1 - a0) * v;

    nvgLineCap(vg, NVG_ROUND);
    // Dark track.
    nvgBeginPath(vg);
    nvgArc(vg, c.x, c.y, r, a0, a1, NVG_CW);
    nvgStrokeWidth(vg, 1.9f);
    nvgStrokeColor(vg, pal::track());
    nvgStroke(vg);

    // Lit value arc with a soft halo pass underneath.
    float from = bipolar ? amid : a0;
    float lo = std::min(from, av);
    float hi = std::max(from, av);
    if (hi - lo > 0.01f) {
        nvgBeginPath(vg);
        nvgArc(vg, c.x, c.y, r, lo, hi, NVG_CW);
        nvgStrokeWidth(vg, 3.6f);
        nvgStrokeColor(vg, pal::withAlpha(accent, 0.16f));
        nvgStroke(vg);
        nvgBeginPath(vg);
        nvgArc(vg, c.x, c.y, r, lo, hi, NVG_CW);
        nvgStrokeWidth(vg, 1.9f);
        nvgStrokeColor(vg, accent);
        nvgStroke(vg);
    }
    nvgLineCap(vg, NVG_BUTT);

    // Tick dots at min / mid / max.
    const float tr = r + 2.6f;
    const float ticks[3] = {a0, amid, a1};
    for (float a : ticks) {
        nvgBeginPath(vg);
        nvgCircle(vg, c.x + std::cos(a) * tr, c.y + std::sin(a) * tr, 0.75f);
        nvgFillColor(vg, pal::inkLow());
        nvgFill(vg);
    }
    // Value head.
    nvgBeginPath(vg);
    nvgCircle(vg, c.x + std::cos(av) * r, c.y + std::sin(av) * r, 1.5f);
    nvgFillColor(vg, pal::mix(accent, pal::inkHi(), 0.45f));
    nvgFill(vg);
}

// ---------------------------------------------------------------------------
// OLED drawing helpers (coordinates are local to the OLED box)
// ---------------------------------------------------------------------------

// Badge pill. Returns its width so callers can flow badges left-to-right or
// right-to-left (`alignRight` anchors the badge's right edge at `x`).
inline float drawBadge(NVGcontext* vg,
                       float x,
                       float y,
                       const char* text,
                       NVGcolor color,
                       bool filled = false,
                       bool alignRight = false,
                       float fontSize = 6.6f) {
    setUiFont(vg);
    nvgFontSize(vg, fontSize);
    nvgTextLetterSpacing(vg, 0.7f);
    const float h = fontSize + 4.4f;
    const float w = textWidth(vg, text) + 8.f;
    const float bx = alignRight ? x - w : x;
    nvgBeginPath(vg);
    nvgRoundedRect(vg, bx, y, w, h, h * 0.5f);
    if (filled) {
        nvgFillColor(vg, color);
        nvgFill(vg);
    } else {
        nvgFillColor(vg, pal::withAlpha(color, 0.12f));
        nvgFill(vg);
        nvgStrokeWidth(vg, 0.8f);
        nvgStrokeColor(vg, pal::withAlpha(color, 0.55f));
        nvgStroke(vg);
    }
    nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, filled ? pal::oledBg() : color);
    nvgText(vg, bx + w * 0.5f + 0.35f, y + h * 0.5f + 0.3f, text, nullptr);
    nvgTextLetterSpacing(vg, 0.f);
    return w;
}

// Status pill with a leading LED dot.
inline float drawStatusPill(NVGcontext* vg, float x, float y, const char* text, NVGcolor color, float pulse = 1.f) {
    setUiFont(vg);
    nvgFontSize(vg, 6.8f);
    nvgTextLetterSpacing(vg, 0.9f);
    const float h = 11.2f;
    const float w = textWidth(vg, text) + 15.f;
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, w, h, h * 0.5f);
    nvgFillColor(vg, pal::withAlpha(color, 0.14f));
    nvgFill(vg);
    nvgStrokeWidth(vg, 0.8f);
    nvgStrokeColor(vg, pal::withAlpha(color, 0.5f));
    nvgStroke(vg);
    drawGlow(vg, x + 5.6f, y + h * 0.5f, 2.f, color, 0.45f * pulse);
    nvgBeginPath(vg);
    nvgCircle(vg, x + 5.6f, y + h * 0.5f, 1.9f);
    nvgFillColor(vg, pal::withAlpha(color, 0.35f + 0.65f * pulse));
    nvgFill(vg);
    nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
    nvgFillColor(vg, color);
    nvgText(vg, x + 10.f, y + h * 0.5f + 0.3f, text, nullptr);
    nvgTextLetterSpacing(vg, 0.f);
    return w;
}

// Thin horizontal meter. Bipolar meters fill from the centre.
inline void drawMiniBar(NVGcontext* vg,
                        float x,
                        float y,
                        float w,
                        float h,
                        float value,
                        NVGcolor color,
                        bool bipolar = false) {
    nvgBeginPath(vg);
    nvgRoundedRect(vg, x, y, w, h, h * 0.5f);
    nvgFillColor(vg, pal::track());
    nvgFill(vg);
    float v = std::clamp(value, 0.f, 1.f);
    float fx = x;
    float fw = w * v;
    if (bipolar) {
        float mid = x + w * 0.5f;
        float end = x + w * v;
        fx = std::min(mid, end);
        fw = std::fabs(end - mid);
    }
    if (fw > 0.5f) {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, fx, y, fw, h, h * 0.5f);
        nvgFillPaint(vg, nvgLinearGradient(vg, x, y, x + w, y, pal::withAlpha(color, 0.55f), color));
        nvgFill(vg);
    }
    if (bipolar) {
        nvgBeginPath(vg);
        nvgRect(vg, x + w * 0.5f - 0.4f, y - 1.f, 0.8f, h + 2.f);
        nvgFillColor(vg, pal::inkLow());
        nvgFill(vg);
    }
}

// Vertical segmented level meter (bottom-up), value 0..1.
inline void drawMiniMeter(NVGcontext* vg, float x, float y, float w, float h, float value, NVGcolor color) {
    const int segs = 12;
    const float gap = 1.f;
    const float sh = (h - gap * (segs - 1)) / segs;
    const int lit = static_cast<int>(std::round(std::clamp(value, 0.f, 1.f) * segs));
    for (int i = 0; i < segs; ++i) {
        float sy = y + h - (i + 1) * sh - i * gap;
        NVGcolor c = color;
        if (i >= segs - 2) c = pal::red();
        else if (i >= segs - 4) c = pal::amber();
        nvgBeginPath(vg);
        nvgRect(vg, x, sy, w, sh);
        nvgFillColor(vg, i < lit ? c : pal::withAlpha(c, 0.08f));
        nvgFill(vg);
    }
}

// Oscilloscope trace. `samples` are already normalised to -1..1.
inline void drawMiniScope(NVGcontext* vg,
                          float x,
                          float y,
                          float w,
                          float h,
                          const float* samples,
                          int n,
                          NVGcolor color,
                          bool drawFrame = true) {
    if (drawFrame) {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, x, y, w, h, 2.f);
        nvgFillColor(vg, nvgRGB(0x0a, 0x0d, 0x13));
        nvgFill(vg);
        // Graticule.
        nvgBeginPath(vg);
        for (int i = 1; i < 4; ++i) {
            float gx = x + w * i / 4.f;
            nvgMoveTo(vg, gx, y + 1.f);
            nvgLineTo(vg, gx, y + h - 1.f);
        }
        nvgMoveTo(vg, x + 1.f, y + h * 0.5f);
        nvgLineTo(vg, x + w - 1.f, y + h * 0.5f);
        nvgStrokeWidth(vg, 0.5f);
        nvgStrokeColor(vg, pal::oledGrid());
        nvgStroke(vg);
    }
    if (n < 2) return;
    nvgSave(vg);
    nvgIntersectScissor(vg, x, y, w, h);
    nvgBeginPath(vg);
    for (int i = 0; i < n; ++i) {
        float px = x + w * static_cast<float>(i) / static_cast<float>(n - 1);
        float py = y + h * 0.5f - std::clamp(samples[i], -1.f, 1.f) * (h * 0.45f);
        if (i == 0) nvgMoveTo(vg, px, py);
        else nvgLineTo(vg, px, py);
    }
    nvgLineJoin(vg, NVG_ROUND);
    nvgStrokeWidth(vg, 2.6f);
    nvgStrokeColor(vg, pal::withAlpha(color, 0.18f));
    nvgStroke(vg);
    nvgStrokeWidth(vg, 1.1f);
    nvgStrokeColor(vg, color);
    nvgStroke(vg);
    nvgRestore(vg);
}

// ---------------------------------------------------------------------------
// Prompt input well
// ---------------------------------------------------------------------------
struct PromptTextField : LedDisplayTextField {
    std::function<void()> onEnterPressed;
    std::function<void(const std::string&)> onTextChanged;
    NVGcolor accent = pal::cyan();

    PromptTextField() {
        bgColor = nvgRGBA(0, 0, 0, 0);
        color = pal::inkHi();
        textOffset = math::Vec(15.f, 6.f);
    }

    bool isFocused() const {
        return APP && APP->event && APP->event->selectedWidget == this;
    }

    void drawWell(NVGcontext* vg) {
        const float w = box.size.x;
        const float h = box.size.y;
        const bool focus = isFocused();
        // Recessed well.
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0, 0, w, h, 3.f);
        nvgFillColor(vg, pal::oledBg());
        nvgFill(vg);
        // Inner top shadow.
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0, 0, w, h, 3.f);
        nvgFillPaint(vg, nvgLinearGradient(vg, 0, 0, 0, 7.f, nvgRGBA(0, 0, 0, 150), nvgRGBA(0, 0, 0, 0)));
        nvgFill(vg);
        // Rim / focus ring.
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0.5f, 0.5f, w - 1.f, h - 1.f, 3.f);
        nvgStrokeWidth(vg, 1.f);
        nvgStrokeColor(vg, focus ? pal::withAlpha(accent, 0.6f) : pal::oledRim());
        nvgStroke(vg);
        // Bottom bevel highlight (well is sunk into the panel).
        nvgBeginPath(vg);
        nvgMoveTo(vg, 3.f, h + 0.6f);
        nvgLineTo(vg, w - 3.f, h + 0.6f);
        nvgStrokeWidth(vg, 0.7f);
        nvgStrokeColor(vg, nvgRGBA(255, 255, 255, 14));
        nvgStroke(vg);
    }

    void draw(const DrawArgs& args) override {
        drawWell(args.vg);
        LedDisplayTextField::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            NVGcontext* vg = args.vg;
            const bool focus = isFocused();
            if (focus) {
                nvgBeginPath(vg);
                nvgRoundedRect(vg, -1.f, -1.f, box.size.x + 2.f, box.size.y + 2.f, 4.f);
                nvgStrokeWidth(vg, 1.2f);
                nvgStrokeColor(vg, pal::withAlpha(accent, 0.22f));
                nvgStroke(vg);
            }
            // Prompt glyph.
            setMonoFont(vg);
            nvgFontSize(vg, 12.f);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
            nvgFillColor(vg, focus ? accent : pal::withAlpha(accent, 0.6f));
            nvgText(vg, 6.f, textOffset.y + 0.5f, ">", nullptr);
        }
        // Keep the text inside the well no matter how long the prompt is.
        nvgSave(args.vg);
        nvgIntersectScissor(args.vg, 13.f, 1.f, box.size.x - 16.f, box.size.y - 2.f);
        LedDisplayTextField::drawLayer(args, layer);
        nvgRestore(args.vg);
        if (layer == 1 && text.empty() && !placeholder.empty()) {
            setMonoFont(args.vg);
            nvgFontSize(args.vg, 12.f);
            nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
            nvgFillColor(args.vg, pal::inkFaint());
            nvgText(args.vg, textOffset.x, textOffset.y + 0.5f, placeholder.c_str(), nullptr);
        }
    }

    void onSelectKey(const SelectKeyEvent& e) override {
        if (e.action == GLFW_PRESS && (e.key == GLFW_KEY_ENTER || e.key == GLFW_KEY_KP_ENTER)) {
            if (onEnterPressed) {
                onEnterPressed();
            }
            e.consume(this);
            return;
        }
        LedDisplayTextField::onSelectKey(e);
        if (onTextChanged) {
            onTextChanged(getText());
        }
    }

    void onSelectText(const SelectTextEvent& e) override {
        LedDisplayTextField::onSelectText(e);
        if (onTextChanged) {
            onTextChanged(getText());
        }
    }
};

// ---------------------------------------------------------------------------
// Anodized keycap button
// ---------------------------------------------------------------------------
struct ActionChipButton : widget::OpaqueWidget {
    std::function<std::string()> labelFn;
    std::function<void()> onClick;
    // Optional leading LED dot (e.g. slot colour); `dotLitFn` dims it when false.
    std::function<NVGcolor()> dotColorFn;
    std::function<bool()> dotLitFn;
    // Optional active state: accent-tinted cap; `pulseActive` breathes it.
    std::function<bool()> activeFn;
    bool pulseActive = false;
    // Optional small caption drawn left-aligned in front of the label.
    std::string caption;

    NVGcolor fill = nvgRGB(0x1e, 0x23, 0x2d); // kept for API compatibility
    NVGcolor accent = pal::cyan();
    float fontSize = 9.4f;
    bool leftAlign = false;
    bool pressed = false;
    bool hovered = false;

    void onButton(const ButtonEvent& e) override {
        if (e.button == GLFW_MOUSE_BUTTON_LEFT) {
            if (e.action == GLFW_PRESS) {
                pressed = true;
                if (onClick) onClick();
                e.consume(this);
            } else if (e.action == GLFW_RELEASE) {
                pressed = false;
            }
        }
    }
    void onDragEnd(const DragEndEvent& e) override {
        pressed = false;
        OpaqueWidget::onDragEnd(e);
    }
    void onEnter(const EnterEvent& e) override {
        hovered = true;
        OpaqueWidget::onEnter(e);
    }
    void onLeave(const LeaveEvent& e) override {
        hovered = false;
        pressed = false;
        OpaqueWidget::onLeave(e);
    }

    bool isActive() const { return activeFn && activeFn(); }

    float pulse() const {
        if (!pulseActive) return 1.f;
        double t = system::getTime();
        return 0.55f + 0.45f * static_cast<float>(0.5 + 0.5 * std::sin(t * 6.0));
    }

    void draw(const DrawArgs& args) override {
        NVGcontext* vg = args.vg;
        const float w = box.size.x;
        const float h = box.size.y;
        const float r = std::min(3.f, h * 0.3f);
        const float dy = pressed ? 1.f : 0.f;
        const bool active = isActive();

        // Base lip / drop shadow.
        if (!pressed) {
            nvgBeginPath(vg);
            nvgRoundedRect(vg, 0, 1.2f, w, h, r);
            nvgFillColor(vg, nvgRGB(0x06, 0x07, 0x0a));
            nvgFill(vg);
        }

        // Cap body.
        NVGcolor top = hovered ? nvgRGB(0x2e, 0x34, 0x41) : nvgRGB(0x27, 0x2c, 0x37);
        NVGcolor bot = hovered ? nvgRGB(0x1f, 0x24, 0x2e) : nvgRGB(0x1a, 0x1e, 0x27);
        if (pressed) {
            top = nvgRGB(0x18, 0x1c, 0x24);
            bot = nvgRGB(0x1d, 0x21, 0x2a);
        }
        if (active) {
            float k = 0.18f * pulse();
            top = pal::mix(top, accent, k);
            bot = pal::mix(bot, accent, k * 0.6f);
        }
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0, dy, w, h, r);
        nvgFillPaint(vg, nvgLinearGradient(vg, 0, dy, 0, dy + h, top, bot));
        nvgFill(vg);

        // Muted border; accent only when active.
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0.5f, dy + 0.5f, w - 1.f, h - 1.f, r);
        nvgStrokeWidth(vg, 0.9f);
        nvgStrokeColor(vg, active ? pal::withAlpha(accent, 0.45f + 0.35f * pulse()) : nvgRGB(0x33, 0x39, 0x46));
        nvgStroke(vg);

        // Top-edge highlight.
        if (!pressed) {
            nvgBeginPath(vg);
            nvgMoveTo(vg, r, dy + 1.1f);
            nvgLineTo(vg, w - r, dy + 1.1f);
            nvgStrokeWidth(vg, 0.8f);
            nvgStrokeColor(vg, nvgRGBA(255, 255, 255, hovered ? 34 : 22));
            nvgStroke(vg);
        }

        float textX = w * 0.5f;
        int align = NVG_ALIGN_CENTER;
        float leftPad = 6.f;

        // Leading LED dot.
        if (dotColorFn) {
            NVGcolor dc = dotColorFn();
            bool lit = !dotLitFn || dotLitFn();
            float cx = 6.f;
            float cy = dy + h * 0.5f;
            nvgBeginPath(vg);
            nvgRoundedRect(vg, cx - 2.f, cy - h * 0.28f, 4.f, h * 0.56f, 2.f);
            nvgFillColor(vg, lit ? dc : pal::withAlpha(dc, 0.18f));
            nvgFill(vg);
            leftPad = 12.f;
        } else {
            // Restrained accent tick at the bottom centre of the cap.
            nvgBeginPath(vg);
            nvgRoundedRect(vg, w * 0.5f - 5.f, dy + h - 2.6f, 10.f, 1.2f, 0.6f);
            nvgFillColor(vg, pal::withAlpha(accent, hovered || active ? 0.9f : 0.55f));
            nvgFill(vg);
        }
        if (leftAlign || dotColorFn) {
            textX = leftPad;
            align = NVG_ALIGN_LEFT;
        }

        std::string txt = labelFn ? labelFn() : "";
        setUiFont(vg);
        nvgFontSize(vg, fontSize);
        nvgTextLetterSpacing(vg, 0.6f);
        nvgSave(vg);
        nvgIntersectScissor(vg, 2.f, dy, w - 4.f, h);
        if (!caption.empty()) {
            nvgFontSize(vg, fontSize * 0.72f);
            nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
            nvgFillColor(vg, pal::inkLow());
            nvgText(vg, leftPad, dy + h * 0.5f + 0.3f, caption.c_str(), nullptr);
            leftPad += textWidth(vg, caption.c_str()) + 4.f;
            nvgFontSize(vg, fontSize);
            if (align == NVG_ALIGN_LEFT) textX = leftPad;
        }
        if (align == NVG_ALIGN_LEFT) txt = fitText(vg, txt, w - textX - 4.f);
        nvgTextAlign(vg, align | NVG_ALIGN_MIDDLE);
        nvgFillColor(vg, active ? pal::mix(pal::inkHi(), accent, 0.5f * pulse()) : (hovered ? pal::inkTitle() : pal::inkHi()));
        nvgText(vg, textX, dy + h * 0.5f + 0.3f, txt.c_str(), nullptr);
        nvgRestore(vg);
        nvgTextLetterSpacing(vg, 0.f);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1 && dotColorFn && (!dotLitFn || dotLitFn())) {
            float dy = pressed ? 1.f : 0.f;
            drawGlow(args.vg, 6.f, dy + box.size.y * 0.5f, 2.4f, dotColorFn(), 0.4f);
        }
        OpaqueWidget::drawLayer(args, layer);
    }
};

// ---------------------------------------------------------------------------
// Obsidian glass display
// ---------------------------------------------------------------------------
struct OledPanel : widget::Widget {
    std::function<void(const DrawArgs&, const math::Vec&)> drawFn;

    void drawBackground(const DrawArgs& args) {
        NVGcontext* vg = args.vg;
        const float w = box.size.x;
        const float h = box.size.y;
        // Glass.
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0, 0, w, h, 3.f);
        nvgFillColor(vg, pal::oledBg());
        nvgFill(vg);
        // Inner bezel.
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 2.f, 2.f, w - 4.f, h - 4.f, 2.f);
        nvgStrokeWidth(vg, 1.f);
        nvgStrokeColor(vg, nvgRGB(0x0f, 0x13, 0x1a));
        nvgStroke(vg);
        // Faint sheen across the top edge.
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 1.f, 1.f, w - 2.f, h * 0.32f, 2.5f);
        nvgFillPaint(vg, nvgLinearGradient(vg, 0, 1.f, 0, h * 0.32f, nvgRGBA(255, 255, 255, 11), nvgRGBA(255, 255, 255, 0)));
        nvgFill(vg);
        // Metallic rim.
        nvgBeginPath(vg);
        nvgRoundedRect(vg, 0.5f, 0.5f, w - 1.f, h - 1.f, 3.f);
        nvgStrokeWidth(vg, 1.f);
        nvgStrokeColor(vg, pal::oledRim());
        nvgStroke(vg);
    }

    void draw(const DrawArgs& args) override {
        drawBackground(args);
        Widget::draw(args);
    }

    void drawLayer(const DrawArgs& args, int layer) override {
        if (layer == 1) {
            drawBackground(args);
            setUiFont(args.vg);
            if (drawFn) {
                nvgSave(args.vg);
                nvgIntersectScissor(args.vg, 1.f, 1.f, box.size.x - 2.f, box.size.y - 2.f);
                drawFn(args, box.size);
                nvgRestore(args.vg);
            }
        }
        Widget::drawLayer(args, layer);
    }
};

// ---------------------------------------------------------------------------
// Shared DeepSynth Account & 50 Daily Credits context menu
// ---------------------------------------------------------------------------
inline bool copyToClipboard(const std::string& text) {
    if (text.empty()) return false;
    if (APP && APP->window && APP->window->win) {
        glfwSetClipboardString(APP->window->win, text.c_str());
        return true;
    }
    return false;
}

inline void triggerBrowserSignIn() {
    std::string code;
    std::string url = deepsynth::AccountSession::instance().beginSignIn(&code);
    if (!code.empty()) {
        copyToClipboard(code);
    }
    if (!url.empty()) {
        rack::system::openBrowser(url);
    }
}

inline void appendDeepSynthAccountMenu(ui::Menu* menu) {
    if (!menu) return;
    auto& acct = deepsynth::AccountSession::instance();
    deepsynth::AccountSnapshot snap = acct.snapshot();

    menu->addChild(new ui::MenuSeparator);
    menu->addChild(createMenuLabel("DeepSynth Account (50 Credits / Day)"));

    if (snap.signedIn) {
        std::string crLabel = "Signed in - Daily Credits: " +
                              std::to_string(snap.dailyRemaining) + " / " +
                              std::to_string(snap.dailyLimit) + " (resets 00:00 UTC)";
        menu->addChild(createMenuLabel(crLabel));
        menu->addChild(createMenuItem("Sign Out of DeepSynth", "", []() {
            deepsynth::AccountSession::instance().signOut(true);
        }));
    } else if (snap.pendingApproval) {
        std::string code = snap.approvalCode;
        menu->addChild(createMenuLabel("Approval Code: " + code + " (enter at deepsynth.ai)"));
        menu->addChild(createMenuItem("Copy Approval Code (" + code + ")", "", [code]() {
            copyToClipboard(code);
        }));
        menu->addChild(createMenuItem("Check Browser Approval Now", "", []() {
            std::string err;
            deepsynth::AccountSession::instance().pollSessionOnce(&err);
        }));
        menu->addChild(createMenuItem("Open Sign-In Page Again", "", [code]() {
            copyToClipboard(code);
            std::string pendingUrl = deepsynth::AccountSession::instance().pendingSignInUrl();
            if (!pendingUrl.empty()) {
                rack::system::openBrowser(pendingUrl);
            } else {
                triggerBrowserSignIn();
            }
        }));
        menu->addChild(createMenuItem("Cancel Sign-In", "", []() {
            deepsynth::AccountSession::instance().cancelPendingSignIn();
        }));
    } else {
        menu->addChild(createMenuLabel("Status: Not signed in (Sign up for 50 free/day)"));
        menu->addChild(createMenuItem("Sign In / Sign Up at deepsynth.ai...", "", []() {
            triggerBrowserSignIn();
        }));
    }

    if (snap.envOverrideActive) {
        menu->addChild(createMenuLabel("Env Override: " + snap.effectiveBaseUrl));
    } else {
        menu->addChild(createSubmenuItem("API Backend", "", [](ui::Menu* sub) {
            auto cur = deepsynth::AccountSession::instance().apiBackend();
            sub->addChild(createCheckMenuItem(
                "DeepSynth Cloud (deepsynth.ai - 50/day)", "",
                [=]() { return cur == deepsynth::ApiBackend::CLOUD; },
                []() { deepsynth::AccountSession::instance().setApiBackend(deepsynth::ApiBackend::CLOUD); }));
            sub->addChild(createCheckMenuItem(
                "Local Dev Server (127.0.0.1:8888)", "",
                [=]() { return cur == deepsynth::ApiBackend::LOCAL; },
                []() { deepsynth::AccountSession::instance().setApiBackend(deepsynth::ApiBackend::LOCAL); }));
        }));
    }
}

} // namespace deepsynth::ui_helpers
