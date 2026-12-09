// mac.cpp - "macOS Look": makes Dia for Windows look like Dia for Mac.
//   * Mac window buttons: red, yellow and green at the top left of the sidebar header. While they show,
//     Windows' own minimize/maximize/close are hidden (ui.cpp asks Mac_OwnsWindowButtons). With the
//     sidebar closed there is no header to hold them, so Windows' buttons come back: the window can
//     always be closed.
//   * Mac back/forward: thin chevrons in place of Windows' arrows (Dia's own buttons, only the glyph).
//   * Mac Chat icon: a filled speech bubble in the Chat button, in the button's own text color.
//   * Soft shadows: a very light shadow under the New Tab / command bar box and the selected tab.
//   * Mac controls: a resource dictionary merged into Dia's app resources, so WinUI's own sliders,
//     switches, menus and corner radii take macOS's look (white round slider knob, accent fill, accent
//     menu highlight, rounder corners). Removed again when turned off.
//
// Everything is undone when its switch (or the macLook master switch) goes off. Elements are found by the
// names Dia gives them; when one isn't there (a Dia update renamed it), that part quietly does nothing.
// Built on WinDiaTweaks (MIT, zioder and contributors), inspired by JaceThings/DiaTweaks for macOS.

#include <unknwn.h>
#include <d2d1.h>
#include <robuffer.h>
#include <windows.graphics.interop.h>
#undef GetCurrentTime
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Microsoft.UI.h>
#include <winrt/Microsoft.UI.Content.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Microsoft.UI.Composition.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Hosting.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Shapes.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Provider.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.Text.h>

#include <algorithm>
#include <limits>
#include <chrono>
#include <atomic>
#include <fstream>
#include <set>
#include <unordered_map>
#include <cmath>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "engine.h"

namespace wf = winrt::Windows::Foundation;
namespace mux = winrt::Microsoft::UI::Xaml;
namespace muxc = winrt::Microsoft::UI::Xaml::Controls;
namespace muxm = winrt::Microsoft::UI::Xaml::Media;
namespace muxsh = winrt::Microsoft::UI::Xaml::Shapes;
using Color = winrt::Windows::UI::Color;
using winrt::box_value;

#define Log Engine_Log

// ---------------------------------------------------------------- helpers

static bool MacOn(const wchar_t* key) { return Engine_TweakOn(L"macLook") && Engine_TweakOn(key); }

template <class T>
static T Obj(InstanceHandle h) {
    IInspectable* p = Engine_Object(h);
    if (!p) return nullptr;
    wf::IInspectable i;
    winrt::attach_abi(i, p);
    return i.try_as<T>();
}

// Dia's named elements, collected in one pass over its tree and kept until the tree changes (while a
// window is dragged or nothing happens, no pass at all: the tick costs next to nothing).
static std::vector<InstanceHandle> Nodes(const std::wstring& name) {
    static thread_local unsigned long long rev = ~0ull;
    static thread_local std::unordered_map<std::wstring, std::vector<InstanceHandle>> byName;
    auto now = Engine_TreeRevision();
    if (now != rev) {
        rev = now;
        byName.clear();
        Engine_ForEachNode([&](const NodeRef& r) {
            if (!r.name.empty()) byName[r.name].push_back(r.handle);
        });
    }
    auto it = byName.find(name);
    return it == byName.end() ? std::vector<InstanceHandle>{} : it->second;
}

static mux::DependencyObject FindIn(const mux::DependencyObject& root, const std::function<bool(const mux::DependencyObject&)>& want,
                                    int depth = 0) {
    if (!root || depth > 40) return nullptr;
    if (want(root)) return root;
    int n = muxm::VisualTreeHelper::GetChildrenCount(root);
    for (int i = 0; i < n; i++)
        if (auto r = FindIn(muxm::VisualTreeHelper::GetChild(root, i), want, depth + 1)) return r;
    return nullptr;
}

static mux::FrameworkElement Named(const mux::DependencyObject& root, const wchar_t* name) {
    return FindIn(root, [name](const mux::DependencyObject& d) {
               auto fe = d.try_as<mux::FrameworkElement>();
               return fe && fe.Name() == name;
           })
        .try_as<mux::FrameworkElement>();
}

static bool Shown(const mux::FrameworkElement& fe) {
    for (mux::DependencyObject d = fe; d; d = muxm::VisualTreeHelper::GetParent(d))
        if (auto u = d.try_as<mux::UIElement>(); u && u.Visibility() != mux::Visibility::Visible) return false;
    return true;
}

static void* Identity(const wf::IInspectable& o) { return o ? winrt::get_abi(o.as<wf::IUnknown>()) : nullptr; }

static Color Argb(uint32_t v) { return {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}; }
static muxm::SolidColorBrush Solid(uint32_t argb) { return muxm::SolidColorBrush(Argb(argb)); }

// The top-level window an element is in.
static HWND TopOf(const mux::FrameworkElement& fe) {
    try {
        if (!fe) return nullptr;
        auto root = fe.XamlRoot();
        if (!root) return nullptr;
        auto env = root.ContentIslandEnvironment();
        if (!env) return nullptr;
        return GetAncestor((HWND)(uintptr_t)env.AppWindowId().Value, GA_ROOT);
    } catch (...) {
        return nullptr;
    }
}

static wf::IInspectable LocalValue(const mux::DependencyObject& d, const mux::DependencyProperty& dp) {
    auto v = d.ReadLocalValue(dp);
    return v == mux::DependencyProperty::UnsetValue() ? nullptr : v;
}
static void PutBack(const mux::DependencyObject& d, const mux::DependencyProperty& dp, const wf::IInspectable& v) {
    if (v) d.SetValue(dp, v);
    else d.ClearValue(dp);
}

static wf::IInspectable LoadXaml(const wchar_t* xaml) {
    try {
        return winrt::Microsoft::UI::Xaml::Markup::XamlReader::Load(xaml);
    } catch (winrt::hresult_error const& e) {
        Log("mac: xaml didn't load (0x%08lx)", (unsigned long)e.code());
        return nullptr;
    }
}

// ---------------------------------------------------------------- accent colors (macOS's own set)

static const MacAccent kAccents[] = {
    {L"blue", L"Blue", 0xFF007AFF},   {L"purple", L"Purple", 0xFF953D96}, {L"pink", L"Pink", 0xFFF74F9E},
    {L"red", L"Red", 0xFFE0383E},     {L"orange", L"Orange", 0xFFF7821B}, {L"yellow", L"Yellow", 0xFFFFC600},
    {L"green", L"Green", 0xFF62BA46}, {L"graphite", L"Graphite", 0xFF8C8C8C},
};

const MacAccent* Mac_Accents(size_t& count) {
    count = std::size(kAccents);
    return kAccents;
}

static uint32_t AccentArgb() {
    std::wstring v = Engine_TweakValue(L"macAccent");
    for (auto& a : kAccents)
        if (v == a.key) return a.argb;
    return kAccents[0].argb;
}

bool Mac_SliderAccent(uint32_t& argb) {
    if (!MacOn(L"macControls")) return false;
    argb = AccentArgb();
    return true;
}

// ---------------------------------------------------------------- Mac window buttons

static const double kLight = 14, kLightGap = 8, kLightsW = 3 * kLight + 2 * kLightGap;  // 58
static const double kAfterLights = 12;  // between the green button and Dia's logo

struct LightColors {
    uint32_t fill, stroke, glyph;
};
static const LightColors kClose{0xFFFF5F57, 0xFFE0443E, 0xFF8C1A10};
static const LightColors kMin{0xFFFEBC2E, 0xFFDEA123, 0xFF985712};
static const LightColors kZoom{0xFF28C840, 0xFF1AAB29, 0xFF0A6414};

struct Light {
    winrt::weak_ref<muxc::Button> button;
    winrt::weak_ref<muxc::Border> dot;  // a 12 px round border (the same kind of element Dia draws its own buttons with)
    winrt::weak_ref<mux::FrameworkElement> glyph;  // ×, − or the full-screen triangles (shown while the pointer is over the row)
    winrt::weak_ref<muxc::Border> shine;
    muxm::CompositeTransform xf{nullptr};                // the pull, drawn with plain XAML transforms
    muxm::TranslateTransform gxf{nullptr}, sxf{nullptr};
    float st = 1, stV = 0, tx = 0, txV = 0, ty = 0, tyV = 0, angle = 0;
    bool springing = false;
    LightColors colors;
    bool glyphShown = false;
    bool dragging = false;  // pressed, and the pointer is pulling it (it stretches after the pointer)
    ULONGLONG eventAt = 0;  // when the button's own pointer events last saw a press (0: never)
};

struct Lights {
    winrt::weak_ref<mux::FrameworkElement> header;
    winrt::weak_ref<mux::FrameworkElement> logo;
    winrt::weak_ref<muxc::Canvas> host;    // a 0x0 canvas next to the logo: never clips, takes no room
    winrt::weak_ref<muxc::StackPanel> panel;
    winrt::Windows::Foundation::Numerics::float3 logoTranslation{};  // Dia's own, put back when off
    bool hover = false, inactive = false, dark = false;
    int hovered = -1;  // which button the pointer is on (it springs up a little)
    bool polled = false;  // the hover came from the tick's own pointer check (so that check also ends it)
    int drag = -1;        // the button being held and pulled
    int pollDrag = -1;    // a press seen only by the pointer check (Windows kept the events from the buttons)
    ULONGLONG pollAt = 0;
    bool wasDown = false;
    winrt::Windows::Graphics::RectInt32 pass{};  // the area handed back from Windows' window dragging
    bool passSet = false;
    bool confirmed = false;  // seen on screen, inside the window: only then do Windows' buttons hide
    int age = 0;             // ticks since added (the report is written once they've settled)
    Light l[3];
};
static thread_local std::vector<Lights> t_lights;

// A button that draws only its content: no Windows hover square, no focus rectangle.
static muxc::ControlTemplate BareTemplate() {
    static thread_local muxc::ControlTemplate t{nullptr};
    if (!t)
        t = LoadXaml(L"<ControlTemplate xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' TargetType='Button'>"
                     L"<ContentPresenter Background='Transparent' Content='{TemplateBinding Content}'/></ControlTemplate>")
                .try_as<muxc::ControlTemplate>();
    return t;
}

static void WindowCommand(const mux::FrameworkElement& from, int which) {
    HWND top = TopOf(from);
    if (!top) return;
    WPARAM cmd = which == 0 ? SC_CLOSE : which == 1 ? SC_MINIMIZE : (IsZoomed(top) ? SC_RESTORE : SC_MAXIMIZE);
    PostMessageW(top, WM_SYSCOMMAND, cmd, 0);
}

static uint32_t Dim(uint32_t c, int pct) {
    uint32_t r = ((c >> 16) & 0xFF) * pct / 100, g = ((c >> 8) & 0xFF) * pct / 100, b = (c & 0xFF) * pct / 100;
    return (c & 0xFF000000) | (r << 16) | (g << 8) | b;
}

// ---- jelly: the buttons move on springs (Windows' own natural-motion animations), so they overshoot and
// settle softly: a hover springs a button up a touch, a press pushes it in. Held and pulled, a button
// stretches after the pointer like jelly; let go, it springs back to its spot, wobbling as it settles.
static void Spring(const mux::UIElement& el, float sx, float sy, float damping, int periodMs, float vx = 0, float vy = 0) {
    try {
        auto v = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(el);
        v.CenterPoint({(float)kLight / 2, (float)kLight / 2, 0});
        auto a = v.Compositor().CreateSpringVector3Animation();
        a.FinalValue(wf::IReference<winrt::Windows::Foundation::Numerics::float3>(winrt::Windows::Foundation::Numerics::float3{sx, sy, 1.0f}));
        a.DampingRatio(damping);
        a.Period(std::chrono::milliseconds(periodMs));
        if (vx != 0 || vy != 0) a.InitialVelocity({vx, vy, 0});
        v.StartAnimation(L"Scale", a);
    } catch (...) {
    }
}

static const float kHoverScale = 1.16f, kPressScale = 0.84f;

static void JellyEnter(const mux::UIElement& el) { Spring(el, kHoverScale, kHoverScale, 0.42f, 55); }
static void JellyLeave(const mux::UIElement& el) { Spring(el, 1.0f, 1.0f, 0.5f, 60); }
static void JellyPress(const mux::UIElement& el) { Spring(el, kPressScale, kPressScale, 0.75f, 35); }
static void JellyRelease(const mux::UIElement& el, bool over) {
    if (over) Spring(el, kHoverScale, kHoverScale, 0.35f, 55);  // (a little bounce out)
    else JellyLeave(el);
}

// The pull: the color stretches toward the pointer (longer along the pull, thinner across it, its middle
// following part of the way); the glyph and the highlight ride along without stretching. Drawn with
// plain XAML render transforms, and sprung back home frame by frame (a small spring simulation).
static void ApplyPull(Light& l) {
    auto dot = l.dot.get();
    if (!dot) return;
    if (!l.xf) {
        l.xf = muxm::CompositeTransform();
        l.xf.CenterX(kLight / 2);
        l.xf.CenterY(kLight / 2);
        dot.RenderTransform(l.xf);
    }
    float thin = 1.0f / std::sqrt((std::max)(l.st, 0.3f));  // (keeps its size: thinner as it gets longer)
    l.xf.ScaleX(l.st);
    l.xf.ScaleY(thin);
    l.xf.Rotation(l.angle);
    l.xf.TranslateX(l.tx);
    l.xf.TranslateY(l.ty);
    auto ride = [&](const mux::UIElement& e, muxm::TranslateTransform& t) {
        if (!e) return;
        if (!t) {
            t = muxm::TranslateTransform();
            e.RenderTransform(t);
        }
        t.X(l.tx * 0.8);
        t.Y(l.ty * 0.8);
    };
    if (auto g = l.glyph.get()) ride(g, l.gxf);
    if (auto sh = l.shine.get()) ride(sh, l.sxf);
}

static void Pull(Light& l, double dx, double dy) {
    try {
        double len = std::hypot(dx, dy);
        if (len < 0.5) return;
        double pull = (std::min)(len, 46.0);
        double move = (std::min)(pull * 0.32, 11.0);
        l.springing = false;
        l.st = (float)(1 + 0.022 * pull);  // up to about twice as long
        l.tx = (float)(dx / len * move);
        l.ty = (float)(dy / len * move);
        l.angle = (float)(std::atan2(dy, dx) * 180.0 / 3.14159265358979);
        l.stV = l.txV = l.tyV = 0;
        ApplyPull(l);
    } catch (winrt::hresult_error const& e) {
        static bool told = false;
        if (!told) told = true, Log("mac: window button stretch failed (0x%08lx)", (unsigned long)e.code());
    } catch (...) {
    }
}

// Letting go: a damped spring takes it home, overshooting a little so it wobbles like jelly.
static thread_local winrt::event_token t_springToken{};
static thread_local bool t_springOn = false;
static thread_local std::chrono::steady_clock::time_point t_springLast{};
static void StepSprings(double dt) {
    const double w = 2 * 3.14159265358979 / 0.085, k = w * w, c = 2 * 0.22 * w;
    bool any = false;
    for (auto& s : t_lights)
        for (auto& l : s.l) {
            if (!l.springing) continue;
            for (double t = 0; t < dt; t += 0.002) {
                float h = (float)(std::min)(0.002, dt - t);
                auto step = [&](float& x, float& v, float target) {
                    v += (float)((-k * (x - target) - c * v) * h);
                    x += v * h;
                };
                step(l.st, l.stV, 1.0f);
                step(l.tx, l.txV, 0.0f);
                step(l.ty, l.tyV, 0.0f);
            }
            if (std::abs(l.st - 1) < 0.002f && std::abs(l.tx) < 0.05f && std::abs(l.ty) < 0.05f && std::abs(l.stV) < 0.05f &&
                std::abs(l.txV) < 0.5f && std::abs(l.tyV) < 0.5f) {
                l.st = 1, l.tx = l.ty = 0, l.stV = l.txV = l.tyV = 0;
                l.springing = false;
            }
            try {
                ApplyPull(l);
            } catch (...) {
                l.springing = false;
            }
            any = any || l.springing;
        }
    if (!any && t_springOn) {
        muxm::CompositionTarget::Rendering(t_springToken);
        t_springOn = false;
    }
}
static void LetGo(Light& l) {
    l.springing = true;
    if (t_springOn) return;
    try {
        t_springLast = std::chrono::steady_clock::now();
        t_springToken = muxm::CompositionTarget::Rendering([](auto&&, auto&&) {
            auto now = std::chrono::steady_clock::now();
            double dt = (std::min)(std::chrono::duration<double>(now - t_springLast).count(), 0.05);
            t_springLast = now;
            StepSprings(dt);
        });
        t_springOn = true;
    } catch (...) {
        l.st = 1, l.tx = l.ty = 0, l.springing = false;
        ApplyPull(l);
    }
}

// Fades a button's glyph in or out (its own visual, so the XAML opacity stays put).
static void FadeGlyph(const mux::UIElement& el, bool show) {
    try {
        namespace anim = winrt::Microsoft::UI::Xaml::Media::Animation;
        anim::DoubleAnimation a;
        a.To(wf::IReference<double>(show ? 1.0 : 0.0));
        a.Duration(mux::DurationHelper::FromTimeSpan(std::chrono::milliseconds(show ? 110 : 160)));
        anim::Storyboard sb;
        anim::Storyboard::SetTarget(a, el);
        anim::Storyboard::SetTargetProperty(a, L"Opacity");
        sb.Children().Append(a);
        sb.Begin();
    } catch (...) {
        el.Opacity(show ? 1.0 : 0.0);  // (no fade, but there)
    }
}

static uint32_t Mix(uint32_t a, uint32_t b, int pctB) {
    auto ch = [&](int sh) { return ((((a >> sh) & 0xFF) * (100 - pctB) + ((b >> sh) & 0xFF) * pctB) / 100) & 0xFF; };
    return (a & 0xFF000000) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
}

// Today's macOS look: a clean color, a little lighter at the top, with a soft light on the upper rim.
static muxm::Brush LightFill(uint32_t base) {
    try {
        muxm::LinearGradientBrush g;
        g.StartPoint({0.5, 0});
        g.EndPoint({0.5, 1});
        muxm::GradientStop top, bottom;
        top.Color(Argb(Mix(base, 0xFFFFFFFF, 16)));
        top.Offset(0.0);
        bottom.Color(Argb(base));
        bottom.Offset(0.75);
        g.GradientStops().Append(top);
        g.GradientStops().Append(bottom);
        return g;
    } catch (...) {
        return Solid(base);
    }
}

// The soft highlight across the top of each button: white fading to nothing.
static muxm::Brush Shine() {
    muxm::LinearGradientBrush g;
    g.StartPoint({0.5, 0});
    g.EndPoint({0.5, 1});
    muxm::GradientStop a, b;
    a.Color(Color{0x55, 0xFF, 0xFF, 0xFF});
    a.Offset(0);
    b.Color(Color{0x00, 0xFF, 0xFF, 0xFF});
    b.Offset(1);
    g.GradientStops().Append(a);
    g.GradientStops().Append(b);
    return g;
}

// The glyphs as shapes built in code (no font, no XAML text): ×, − and the two corner triangles of
// "full screen", in a 14 px canvas.
static mux::FrameworkElement LightGlyph(int which) {
    muxc::Canvas c;
    c.Name(L"diatweaksMacGlyph");
    c.Width(kLight);
    c.Height(kLight);
    c.IsHitTestVisible(false);
    const double k = kLight / 14.0;
    auto line = [&](double x1, double y1, double x2, double y2) {
        muxsh::Line ln;
        ln.X1(x1 * k), ln.Y1(y1 * k), ln.X2(x2 * k), ln.Y2(y2 * k);
        ln.StrokeThickness(1.45);
        ln.StrokeStartLineCap(muxm::PenLineCap::Round);
        ln.StrokeEndLineCap(muxm::PenLineCap::Round);
        c.Children().Append(ln);
    };
    auto tri = [&](float x1, float y1, float x2, float y2, float x3, float y3) {
        muxsh::Polygon pg;
        pg.Points(muxm::PointCollection());
        pg.Points().Append({(float)(x1 * k), (float)(y1 * k)});
        pg.Points().Append({(float)(x2 * k), (float)(y2 * k)});
        pg.Points().Append({(float)(x3 * k), (float)(y3 * k)});
        pg.StrokeThickness(0.6);
        pg.StrokeLineJoin(muxm::PenLineJoin::Round);
        c.Children().Append(pg);
    };
    if (which == 0) line(4.9, 4.9, 9.1, 9.1), line(9.1, 4.9, 4.9, 9.1);
    else if (which == 1) line(4.3, 7, 9.7, 7);
    else tri(4.3f, 4.3f, 8.5f, 4.3f, 4.3f, 8.5f), tri(9.7f, 9.7f, 5.5f, 9.7f, 9.7f, 5.5f);
    return c;
}

static void ColorGlyph(const mux::FrameworkElement& g, int, uint32_t color) {
    auto c = g.try_as<muxc::Panel>();
    if (!c) return;
    for (auto const& ch : c.Children()) {
        if (auto ln = ch.try_as<muxsh::Line>()) ln.Stroke(Solid(color));
        else if (auto pg = ch.try_as<muxsh::Polygon>()) pg.Fill(Solid(color)), pg.Stroke(Solid(color));
    }
}

// For the log: Windows' drag ("caption") and passthrough areas of the window, and where an element is.
static void LogRegions(const mux::FrameworkElement& el) {
    try {
        auto root = el.XamlRoot();
        if (!root || !root.ContentIslandEnvironment()) return;
        double sc = root.RasterizationScale();
        auto at = el.TransformToVisual(nullptr).TransformPoint({0, 0});
        Log("mac: window buttons at %.0f,%.0f (px), %.0fx%.0f", at.X * sc, at.Y * sc, el.ActualWidth() * sc, el.ActualHeight() * sc);
        auto src = winrt::Microsoft::UI::Input::InputNonClientPointerSource::GetForWindowId(root.ContentIslandEnvironment().AppWindowId());
        using Kind = winrt::Microsoft::UI::Input::NonClientRegionKind;
        for (auto [k, nm] : {std::pair{Kind::Caption, "caption"}, std::pair{Kind::Passthrough, "passthrough"}})
            for (auto r : src.GetRegionRects(k)) Log("mac:   %s area %d,%d %dx%d", nm, r.X, r.Y, r.Width, r.Height);
    } catch (...) {
    }
}

// Shows or hides a button's glyph with plain XAML opacity (its own visual kept fully opaque).
static void ShowGlyph(const mux::FrameworkElement& g, bool show) {
    try {
        auto v = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::GetElementVisual(g);
        v.StopAnimation(L"Opacity");
        v.Opacity(1.0f);
    } catch (...) {
    }
    g.Opacity(show ? 1.0 : 0.0);
    static int told = 0;
    if (told < 4) {
        told++;
        Log("mac: glyph %s (%.0fx%.0f, in tree: %d)", show ? "shown" : "hidden", g.ActualWidth(), g.ActualHeight(),
            muxm::VisualTreeHelper::GetParent(g) ? 1 : 0);
        if (told == 1)
            for (mux::DependencyObject d = g; d; d = muxm::VisualTreeHelper::GetParent(d))
                if (auto fe = d.try_as<mux::FrameworkElement>(); fe && fe.Name() == L"diatweaksMacLights") {
                    LogRegions(fe);
                    break;
                }
    }
}

// Colors and glyphs for one set of buttons. Each step on its own: one failing can't stop the rest.
static void PaintLights(Lights& s) {
    bool gray = s.inactive && !s.hover && Engine_TweakValue(L"macLightsInactive") != L"color";
    for (int i = 0; i < 3; i++) {
        auto& l = s.l[i];
        auto dot = l.dot.get();
        auto b = l.button.get();
        if (!dot || !b) continue;
        bool pressed = false;
        try {
            pressed = b.IsPressed();
        } catch (...) {
        }
        uint32_t fill = gray ? (s.dark ? 0xFF4E4E50 : 0xFFDDDDDD) : l.colors.fill;
        uint32_t stroke = gray ? (s.dark ? 0xFF3E3E40 : 0xFFCFCFCF) : l.colors.stroke;
        if (!gray && pressed) fill = Dim(fill, 82), stroke = Dim(stroke, 82);  // darker while held, as on macOS
        else if (!gray && s.hovered == i) fill = Mix(fill, 0xFFFFFFFF, 14);   // the one under the pointer lights up
        try {
            dot.Background(LightFill(fill));
            dot.BorderBrush(Solid(stroke));
        } catch (winrt::hresult_error const& e) {
            static thread_local bool told = false;
            if (!told) told = true, Log("mac: window buttons couldn't be colored (0x%08lx)", (unsigned long)e.code());
        }
        if (auto g = l.glyph.get()) {
            try {
                ColorGlyph(g, i, pressed ? Dim(l.colors.glyph, 70) : l.colors.glyph);
                bool show = s.hover || s.drag >= 0;  // (held: the glyphs stay while it's pulled away)
                if (l.glyphShown != show) l.glyphShown = show, ShowGlyph(g, show);
            } catch (...) {
            }
        }
    }
}

static void RepaintAll() {
    for (auto& s : t_lights) PaintLights(s);
}

static Lights* LightsOf(const wf::IInspectable& panelOrChild) {
    auto fe = panelOrChild.try_as<mux::FrameworkElement>();
    for (mux::DependencyObject d = fe; d; d = muxm::VisualTreeHelper::GetParent(d))
        if (auto sp = d.try_as<muxc::StackPanel>())
            for (auto& s : t_lights)
                if (s.panel.get() == sp) return &s;
    return nullptr;
}

// The pointer moved onto button i (-1: off them all), from the buttons' own events or from the check on
// each tick (which catches what the events can miss): springs, colors and glyphs follow.
static void HoverLight(Lights& s, int i) {
    bool over = i >= 0;
    if (s.hovered == i && s.hover == over) return;
    int was = s.hovered;
    s.hovered = i;
    s.hover = over;
    if (was >= 0 && was != i)
        if (auto b = s.l[was].button.get()) JellyLeave(b);
    if (i >= 0 && i != was)
        if (auto b = s.l[i].button.get()) JellyEnter(b);
    PaintLights(s);
}

static muxc::StackPanel MakeLights(Lights& s) {
    muxc::StackPanel p;
    p.Name(L"diatweaksMacLights");
    p.Orientation(muxc::Orientation::Horizontal);
    p.Spacing(kLightGap);
    p.HorizontalAlignment(mux::HorizontalAlignment::Left);
    p.VerticalAlignment(mux::VerticalAlignment::Top);
    p.Background(muxm::SolidColorBrush(Color{0, 0, 0, 0}));  // hover over the gaps counts too
    const LightColors* colors[3] = {&kClose, &kMin, &kZoom};
    const wchar_t* names[3] = {L"Close", L"Minimize", L"Maximize"};
    auto tmpl = BareTemplate();
    for (int i = 0; i < 3; i++) {
        muxc::Button b;
        if (tmpl) b.Template(tmpl);
        b.Width(kLight);
        b.Height(kLight);
        b.Padding({0, 0, 0, 0});
        b.MinWidth(0);
        b.MinHeight(0);
        b.IsTabStop(false);
        b.UseSystemFocusVisuals(false);
        winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(b, names[i]);
        muxc::ToolTipService::SetToolTip(b, box_value(names[i]));
        muxc::Grid g;
        g.Width(kLight);
        g.Height(kLight);
        muxc::Border dot;
        dot.Name(L"diatweaksMacLight");
        dot.Width(kLight);
        dot.Height(kLight);
        dot.CornerRadius({kLight / 2, kLight / 2, kLight / 2, kLight / 2});
        dot.BorderThickness({0.6, 0.6, 0.6, 0.6});
        dot.Background(LightFill(colors[i]->fill));  // (colored from the start; PaintLights keeps it right)
        dot.BorderBrush(Solid(colors[i]->stroke));
        g.Children().Append(dot);
        muxc::Border shine;  // the soft light on the top rim
        shine.Width(kLight * 0.62);
        shine.Height(kLight * 0.34);
        shine.CornerRadius({kLight * 0.31, kLight * 0.31, kLight * 0.17, kLight * 0.17});
        shine.HorizontalAlignment(mux::HorizontalAlignment::Center);
        shine.VerticalAlignment(mux::VerticalAlignment::Top);
        shine.Margin({0, kLight * 0.07, 0, 0});
        shine.Background(Shine());
        shine.IsHitTestVisible(false);
        g.Children().Append(shine);
        s.l[i].shine = winrt::make_weak(shine);
        for (mux::UIElement e : {mux::UIElement(dot), mux::UIElement(shine)})
            winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(e, true);
        if (auto glyph = LightGlyph(i)) {
            glyph.HorizontalAlignment(mux::HorizontalAlignment::Center);
            glyph.VerticalAlignment(mux::VerticalAlignment::Center);
            ColorGlyph(glyph, i, colors[i]->glyph);
            g.Children().Append(glyph);
            winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview::SetIsTranslationEnabled(glyph, true);
            glyph.Opacity(0);
            s.l[i].glyph = winrt::make_weak(glyph);
        } else {
            Log("mac: window button glyph couldn't be drawn");
        }
        b.Content(g);
        b.Click([i](wf::IInspectable const& sender, auto&&) {
            if (auto fe = sender.try_as<mux::FrameworkElement>()) WindowCommand(fe, i);
        });
        // Pressed: pushed in and darker; let go: bounces back out.
        b.RegisterPropertyChangedCallback(muxc::Primitives::ButtonBase::IsPressedProperty(),
                                          [i](mux::DependencyObject const& d, mux::DependencyProperty const&) {
                                              auto btn = d.try_as<muxc::Button>();
                                              if (!btn) return;
                                              Lights* ls = LightsOf(btn);
                                              if (btn.IsPressed()) JellyPress(btn);
                                              else JellyRelease(btn, ls && ls->hovered == i);
                                              RepaintAll();
                                          });
        // Held and pulled: the button stretches after the pointer (the button keeps the pointer while held,
        // so this follows it anywhere); let go anywhere, it springs back home. Released off the button
        // there's no click, as on macOS.
        b.AddHandler(mux::UIElement::PointerPressedEvent(),
                     winrt::box_value(mux::Input::PointerEventHandler([i](wf::IInspectable const& sender, mux::Input::PointerRoutedEventArgs const& e) {
                         auto btn = sender.try_as<muxc::Button>();
                         Lights* ls = LightsOf(sender);
                         if (!btn || !ls || !e.GetCurrentPoint(btn).Properties().IsLeftButtonPressed()) return;
                         ls->drag = i;
                         ls->l[i].dragging = true;
                         static int toldPress = 0;
                         if (toldPress < 3) toldPress++, Log("mac: window button %d pressed", i);
                         ls->l[i].eventAt = GetTickCount64();
                         btn.CapturePointer(e.Pointer());
                     })),
                     true);
        b.AddHandler(mux::UIElement::PointerMovedEvent(),
                     winrt::box_value(mux::Input::PointerEventHandler([i](wf::IInspectable const& sender, mux::Input::PointerRoutedEventArgs const& e) {
                         auto btn = sender.try_as<muxc::Button>();
                         Lights* ls = LightsOf(sender);
                         if (!btn || !ls || !ls->l[i].dragging) return;
                         auto at = e.GetCurrentPoint(btn).Position();
                         Pull(ls->l[i], at.X - kLight / 2, at.Y - kLight / 2);
                         static int toldPull = 0;
                         if (toldPull < 3) toldPull++, Log("mac: window button %d pulled to %.0f,%.0f", i, at.X, at.Y);
                     })),
                     true);
        auto letGo = winrt::box_value(mux::Input::PointerEventHandler([i](wf::IInspectable const& sender, auto&&) {
            Lights* ls = LightsOf(sender);
            if (!ls || !ls->l[i].dragging) return;
            ls->l[i].dragging = false;
            ls->drag = -1;
            LetGo(ls->l[i]);
            static int toldGo = 0;
            if (toldGo < 3) toldGo++, Log("mac: window button %d let go", i);
            PaintLights(*ls);
        }));
        b.AddHandler(mux::UIElement::PointerReleasedEvent(), letGo, true);
        b.AddHandler(mux::UIElement::PointerCaptureLostEvent(), letGo, true);
        b.AddHandler(mux::UIElement::PointerCanceledEvent(), letGo, true);
        // Hover. (Buttons mark pointer events handled: listen to handled ones too.)
        b.AddHandler(mux::UIElement::PointerEnteredEvent(),
                     winrt::box_value(mux::Input::PointerEventHandler([i](wf::IInspectable const& sender, auto&&) {
                         if (Lights* ls = LightsOf(sender)) HoverLight(*ls, i);
                     })),
                     true);
        b.AddHandler(mux::UIElement::PointerExitedEvent(),
                     winrt::box_value(mux::Input::PointerEventHandler([i](wf::IInspectable const& sender, auto&&) {
                         if (Lights* ls = LightsOf(sender); ls && ls->hovered == i) {
                             ls->hovered = -1;  // (still over the row: the glyphs stay)
                             if (auto e = sender.try_as<mux::UIElement>()) JellyLeave(e);
                             PaintLights(*ls);
                         }
                     })),
                     true);
        p.Children().Append(b);
        s.l[i].button = winrt::make_weak(b);
        s.l[i].dot = winrt::make_weak(dot);
        s.l[i].colors = *colors[i];
    }
    // Over any of the three: all show their glyph (macOS shows them together).
    p.AddHandler(mux::UIElement::PointerEnteredEvent(),
                 winrt::box_value(mux::Input::PointerEventHandler([](wf::IInspectable const& sender, auto&&) {
                     if (Lights* ls = LightsOf(sender); ls && !ls->hover) ls->hover = true, PaintLights(*ls);
                 })),
                 true);
    p.AddHandler(mux::UIElement::PointerExitedEvent(),
                 winrt::box_value(mux::Input::PointerEventHandler([](wf::IInspectable const& sender, auto&&) {
                     if (Lights* ls = LightsOf(sender)) HoverLight(*ls, -1);
                 })),
                 true);
    // A press on the buttons' row must not reach Dia's sidebar handler (which drags the window).
    p.PointerPressed([](auto&&, mux::Input::PointerRoutedEventArgs const& e) { e.Handled(true); });
    return p;
}

// Where the pointer is, relative to the buttons' row (false: can't tell).
static bool PointerAtLights(Lights& s, double& x, double& y, bool& onTop) {
    auto p = s.panel.get();
    if (!p || !p.XamlRoot() || !Shown(p)) return false;
    HWND top = TopOf(p);
    POINT pt;
    if (!top || !GetCursorPos(&pt)) return false;
    HWND under = WindowFromPoint(pt);  // (Dia's window, not another one over it)
    onTop = under && GetAncestor(under, GA_ROOT) == top;
    if (!ScreenToClient(top, &pt)) return false;
    double scale = p.XamlRoot().RasterizationScale();
    if (scale <= 0) scale = 1;
    auto at = p.TransformToVisual(nullptr).TransformPoint({0, 0});
    x = pt.x / scale - at.X, y = pt.y / scale - at.Y;
    return true;
}

// Which button the pointer is over (-1: off the row, -2: in a gap between two).
static int PointerOnLights(Lights& s, double x, double y) {
    const double pad = 3;  // (a little slack around the row, as on macOS)
    if (y < -pad || y > kLight + pad || x < -pad || x > kLightsW + pad) return -1;
    for (int i = 0; i < 3; i++) {
        double left = i * (kLight + kLightGap);
        if (x >= left - 1 && x <= left + kLight + 1) return i;
    }
    return -2;
}

// The pointer, watched directly (about 60 times a second): Windows can keep the pointer's events from
// the sidebar's top strip (the window's drag area), so hover, press, pull and click all work from here
// too. When the buttons' own events do arrive, they lead and this steps aside.
static void PollLights(Lights& s) {
    double x = 0, y = 0;
    bool onTop = false;
    if (!PointerAtLights(s, x, y, onTop)) return;
    int at = onTop || s.pollDrag >= 0 ? PointerOnLights(s, x, y) : -1;
    bool down = (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON) & 0x8000) != 0;
    // Press and pull.
    if (s.pollDrag < 0 && down && !s.wasDown && at >= 0 && s.drag < 0) {
        s.pollDrag = at;
        s.pollAt = GetTickCount64();
        s.drag = at;
        if (auto b = s.l[at].button.get()) JellyPress(b);
        PaintLights(s);
    }
    if (s.pollDrag >= 0) {
        int i = s.pollDrag;
        auto& l = s.l[i];
        auto b = l.button.get();
        if (l.eventAt >= s.pollAt) {
            s.pollDrag = -1;  // (the button's own events have it)
        } else if (down) {
            Pull(l, x - (i * (kLight + kLightGap) + kLight / 2), y - kLight / 2);
        } else {
            bool over = at == i;
            s.pollDrag = -1;
            s.drag = -1;
            LetGo(l);
            if (b) JellyRelease(b, over);
            if (over && b) WindowCommand(b, i);  // (let go on the button: a click, as on macOS)
            PaintLights(s);
        }
    }
    s.wasDown = down;
    // Hover.
    if (s.drag >= 0) return;
    if (at >= 0 && (!s.hover || s.hovered != at)) s.polled = true, HoverLight(s, at);
    else if (at == -2 && !s.hover) s.polled = true, s.hover = true, PaintLights(s);
    else if (at == -1 && s.polled) s.polled = false, HoverLight(s, -1);
}

// Hands the buttons' area back from Windows' window dragging (a "passthrough" area), so the pointer's
// events reach them. Kept next to the areas Dia sets itself; put back if Dia replaces them.
static void PassThroughLights(Lights& s, bool remove) {
    try {
        auto p = s.panel.get();
        mux::XamlRoot root{nullptr};
        if (p) root = p.XamlRoot();
        if (!root)
            if (auto h = s.header.get()) root = h.XamlRoot();
        if (!root) return;
        auto env = root.ContentIslandEnvironment();
        if (!env) return;
        auto src = winrt::Microsoft::UI::Input::InputNonClientPointerSource::GetForWindowId(env.AppWindowId());
        using Kind = winrt::Microsoft::UI::Input::NonClientRegionKind;
        auto now = src.GetRegionRects(Kind::Passthrough);
        std::vector<winrt::Windows::Graphics::RectInt32> rects(now.begin(), now.end());
        auto same = [](const winrt::Windows::Graphics::RectInt32& a, const winrt::Windows::Graphics::RectInt32& b) {
            return a.X == b.X && a.Y == b.Y && a.Width == b.Width && a.Height == b.Height;
        };
        winrt::Windows::Graphics::RectInt32 want{};
        bool have = false;
        if (!remove && p && Shown(p)) {
            double scale = root.RasterizationScale();
            if (scale <= 0) scale = 1;
            auto at = p.TransformToVisual(nullptr).TransformPoint({0, 0});
            const double pad = 4;
            want = {(int32_t)std::floor((at.X - pad) * scale), (int32_t)std::floor((at.Y - pad) * scale),
                    (int32_t)std::ceil((kLightsW + 2 * pad) * scale), (int32_t)std::ceil((kLight + 2 * pad) * scale)};
            have = want.Width > 0 && want.Height > 0;
        }
        bool present = false;
        for (auto& r : rects)
            if (have && same(r, want)) present = true;
        if (present && (!s.passSet || same(s.pass, want))) {
            s.pass = want, s.passSet = true;
            return;
        }
        if (s.passSet) std::erase_if(rects, [&](const auto& r) { return same(r, s.pass); });
        if (have && !present) rects.push_back(want);
        src.SetRegionRects(Kind::Passthrough, rects);
        s.pass = want;
        s.passSet = have;
    } catch (...) {
    }
}

// The pointer check runs on its own quick timer (the tick is too slow to follow a drag smoothly).
static thread_local winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer t_lightsTimer{nullptr};
static void EnsureLightsTimer() {
    if (t_lightsTimer) return;
    try {
        auto q = winrt::Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();
        if (!q) return;
        t_lightsTimer = q.CreateTimer();
        t_lightsTimer.Interval(std::chrono::milliseconds(16));
        t_lightsTimer.Tick([](auto&&, auto&&) {
            if (!MacOn(L"macTrafficLights")) return;
            for (auto& s : t_lights) {
                try {
                    PollLights(s);
                } catch (...) {
                }
            }
        });
        t_lightsTimer.Start();
    } catch (...) {
    }
}

static std::string U8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), n, nullptr, nullptr);
    return out;
}

// "Type#Name" of an element and its parents, for the log (to see where Dia keeps its logo).
static std::string Chain(const mux::DependencyObject& from, int levels) {
    std::string out;
    mux::DependencyObject d = from;
    for (int i = 0; d && i < levels; i++, d = muxm::VisualTreeHelper::GetParent(d)) {
        std::wstring t(winrt::get_class_name(d));
        if (auto dot = t.rfind(L'.'); dot != std::wstring::npos) t = t.substr(dot + 1);
        if (auto fe = d.try_as<mux::FrameworkElement>()) {
            if (!fe.Name().empty()) t += L"#" + std::wstring(fe.Name());
            wchar_t sz[48];
            swprintf(sz, 48, L"(%.0fx%.0f)", fe.ActualWidth(), fe.ActualHeight());
            t += sz;
        }
        out += (i ? " < " : "") + U8(t);
    }
    return out;
}

static void PassThroughLights(Lights& s, bool remove);

static void RemoveLights(Lights& s) {
    PassThroughLights(s, true);
    try {
        if (auto host = s.host.get())
            if (auto parent = muxm::VisualTreeHelper::GetParent(host).try_as<muxc::Panel>()) {
                uint32_t i;
                if (parent.Children().IndexOf(host, i)) parent.Children().RemoveAt(i);
            }
        if (auto logo = s.logo.get()) logo.Translation(s.logoTranslation);
    } catch (...) {
    }
    s.host = nullptr;
    s.panel = nullptr;
}

// The buttons live in a 0x0 Canvas put in the same cell as Dia's logo (a Canvas never clips what's in
// it and takes no room, so Dia's layout doesn't change). They sit where the logo was; the logo is moved
// right by a render offset only (Translation), so it can't be squeezed out of its cell.
static bool AddLights(Lights& s, const mux::FrameworkElement& header, const mux::FrameworkElement& logo) {
    auto parent = muxm::VisualTreeHelper::GetParent(logo).try_as<muxc::Panel>();
    if (!parent) {
        Log("mac: window buttons: the logo isn't in a panel: %s", Chain(logo, 6).c_str());
        return false;
    }
    muxc::Canvas host;
    host.Name(L"diatweaksMacLightsHost");
    host.Width(0);
    host.Height(0);
    host.HorizontalAlignment(mux::HorizontalAlignment::Left);
    host.VerticalAlignment(mux::VerticalAlignment::Top);
    host.IsHitTestVisible(true);
    muxc::Grid::SetRow(host, muxc::Grid::GetRow(logo));
    muxc::Grid::SetColumn(host, muxc::Grid::GetColumn(logo));
    muxc::Canvas::SetZIndex(host, 1000);
    if (auto sp = parent.try_as<muxc::StackPanel>(); sp && sp.Spacing() > 0)
        host.Margin({sp.Orientation() == muxc::Orientation::Horizontal ? -sp.Spacing() : 0, sp.Orientation() == muxc::Orientation::Vertical ? -sp.Spacing() : 0, 0, 0});
    auto p = MakeLights(s);
    host.Children().Append(p);
    uint32_t at = 0;
    parent.Children().IndexOf(logo, at);
    parent.Children().InsertAt(at + 1, host);  // (after the logo: drawn above it)
    s.host = winrt::make_weak(host);
    s.panel = winrt::make_weak(p);
    s.logoTranslation = logo.Translation();
    auto t = s.logoTranslation;
    logo.Translation({t.x + (float)(kLightsW + kAfterLights), t.y, t.z});
    Log("mac: window buttons added; logo in %s", Chain(logo, 5).c_str());
    return true;
}

// Puts the buttons where the logo's spot is (in the canvas' own coordinates), vertically centered on it.
static void PlaceLights(Lights& s, const mux::FrameworkElement& logo) {
    auto host = s.host.get();
    auto p = s.panel.get();
    if (!host || !p) return;
    try {
        // Layout positions in the shared parent (ActualOffset leaves out our render offset on the logo).
        auto lo = logo.ActualOffset(), ho = host.ActualOffset();
        double x = lo.x - ho.x + 4;
        double top = lo.y - ho.y, h = logo.ActualHeight();
        if (auto bg = Named(logo, L"BackgroundBorder"); bg && bg.ActualHeight() > 0) {  // Dia's 32 px square
            top += bg.TransformToVisual(logo).TransformPoint({0, 0}).Y;
            h = bg.ActualHeight();
        }
        double y = std::round(top + h / 2 - kLight / 2);
        if (std::abs(muxc::Canvas::GetLeft(p) - x) > 0.5) muxc::Canvas::SetLeft(p, x);
        if (std::abs(muxc::Canvas::GetTop(p) - y) > 0.5) muxc::Canvas::SetTop(p, y);
    } catch (...) {
    }
}

static void ReportLights(Lights& s);

// The buttons really show: laid out, not hidden, and inside the window.
static bool LightsOnScreen(Lights& s) {
    try {
        auto p = s.panel.get();
        auto dot = s.l[0].dot.get();
        if (!p || !dot || dot.ActualWidth() < 1 || !dot.Background() || !Shown(p) || !p.XamlRoot()) return false;
        auto at = dot.TransformToVisual(nullptr).TransformPoint({0, 0});
        auto sz = p.XamlRoot().Size();
        return at.X >= 0 && at.Y >= 0 && at.X + 12 <= sz.Width && at.Y + 12 <= sz.Height;
    } catch (...) {
        return false;
    }
}

static void UpdateLights() {
    bool on = MacOn(L"macTrafficLights");
    if (!on) {
        for (auto& s : t_lights) RemoveLights(s);
        t_lights.clear();
        return;
    }
    EnsureLightsTimer();
    HWND fg = GetForegroundWindow();
    HWND fgRoot = fg ? GetAncestor(fg, GA_ROOTOWNER) : nullptr;
    for (auto h : Nodes(L"WindowDragHeader")) {
        auto header = Obj<mux::FrameworkElement>(h);
        if (!header || !header.XamlRoot()) continue;
        Lights* s = nullptr;
        for (auto& x : t_lights)
            if (x.header.get() == header) s = &x;
        mux::FrameworkElement logo{nullptr};
        if (s) logo = s->logo.get();
        if (!logo) logo = Named(header, L"AppMenuButton");
        if (!logo || logo.ActualWidth() <= 0) continue;  // (laid out next tick)
        if (!s) {
            Lights n;
            n.header = winrt::make_weak(header);
            n.logo = winrt::make_weak(logo);
            t_lights.push_back(n);
            s = &t_lights.back();
            bool ok = false;
            try {
                ok = AddLights(*s, header, logo);
            } catch (winrt::hresult_error const& e) {
                Log("mac: window buttons couldn't be added (0x%08lx): %s", (unsigned long)e.code(), Chain(logo, 6).c_str());
            }
            if (!ok) {
                RemoveLights(*s);
                s->logo = nullptr;  // (marks it as tried: not retried every tick)
                continue;
            }
        }
        if (!s->panel.get()) continue;
        PlaceLights(*s, logo);
        if (!s->confirmed) s->confirmed = LightsOnScreen(*s);
        if (++s->age == 20) ReportLights(*s);
        HWND hwnd = TopOf(header);
        bool inactive = hwnd && fgRoot != hwnd && fg != hwnd;
        bool dark = header.ActualTheme() == mux::ElementTheme::Dark;
        auto dot = s->l[0].dot.get();
        if (inactive != s->inactive || dark != s->dark || !dot || !dot.Background()) {
            s->inactive = inactive, s->dark = dark;
            PaintLights(*s);
        }
        // The pointer, checked here too: starts the hover if the events didn't, ends the hovers it started.
        PollLights(*s);
        PassThroughLights(*s, false);
    }
    // Headers that went away (window closed), or buttons Dia threw out with a rebuilt header.
    for (auto it = t_lights.begin(); it != t_lights.end();) {
        bool tried = !it->logo.get() && !it->panel.get();
        if (!it->header.get() || (!tried && (!it->host.get() || !it->panel.get() || !it->host.get().Parent()))) {
            RemoveLights(*it);
            it = t_lights.erase(it);
        } else
            ++it;
    }
}

bool Mac_OwnsWindowButtons(void* xamlRoot) {
    if (!xamlRoot || !MacOn(L"macTrafficLights")) return false;
    for (auto& s : t_lights) {
        auto p = s.panel.get();
        if (!p) continue;
        try {
            // (sidebar open or closed: always the Mac ones, once they've been seen working in this window)
            if (s.confirmed && Identity(p.XamlRoot()) == xamlRoot) return true;
        } catch (...) {
        }
    }
    return false;
}

// ---------------------------------------------------------------- glyph swaps (back/forward chevrons)

struct GlyphSwap {
    winrt::weak_ref<muxc::FontIcon> icon;
    wf::IInspectable saved{nullptr};  // Dia's local Glyph (or none)
    std::wstring want;
    int64_t token = 0;
};
static thread_local std::vector<GlyphSwap> t_glyphs;

static void ForgetGlyph(GlyphSwap& g) {
    if (auto f = g.icon.get()) {
        try {
            if (g.token) f.UnregisterPropertyChangedCallback(muxc::FontIcon::GlyphProperty(), g.token);
            PutBack(f, muxc::FontIcon::GlyphProperty(), g.saved);
        } catch (...) {
        }
    }
}

static void SwapGlyph(const muxc::FontIcon& f, const std::wstring& want) {
    for (auto& g : t_glyphs)
        if (g.icon.get() == f) {
            if (std::wstring(f.Glyph()) != want) f.Glyph(want);
            return;
        }
    GlyphSwap g;
    g.icon = winrt::make_weak(f);
    g.saved = LocalValue(f, muxc::FontIcon::GlyphProperty());
    g.want = want;
    f.Glyph(want);
    // Dia sets the glyph again (theme change, RTL...): put ours back before the frame is drawn.
    g.token = f.RegisterPropertyChangedCallback(muxc::FontIcon::GlyphProperty(),
                                                [want](mux::DependencyObject const& d, mux::DependencyProperty const&) {
                                                    auto fi = d.try_as<muxc::FontIcon>();
                                                    if (fi && MacOn(L"macNavIcons") && std::wstring(fi.Glyph()) != want) fi.Glyph(want);
                                                });
    t_glyphs.push_back(g);
}

static void UpdateNavIcons() {
    if (!MacOn(L"macNavIcons")) {
        for (auto& g : t_glyphs) ForgetGlyph(g);
        t_glyphs.clear();
        return;
    }
    // Segoe Fluent's thin chevrons are the closest to SF Symbols' chevron.left / chevron.right.
    for (auto [name, glyph] : {std::pair{L"BackButton", L"\xE76B"}, std::pair{L"ForwardButton", L"\xE76C"}})
        for (auto h : Nodes(name)) {
            auto b = Obj<mux::FrameworkElement>(h);
            if (!b) continue;
            auto fi = FindIn(b, [](const mux::DependencyObject& d) { return (bool)d.try_as<muxc::FontIcon>(); }).try_as<muxc::FontIcon>();
            if (fi) SwapGlyph(fi, glyph);
        }
    std::erase_if(t_glyphs, [](const GlyphSwap& g) { return !g.icon.get(); });
}

// ---------------------------------------------------------------- Chat icon (filled speech bubble)

struct ChatIcon {
    winrt::weak_ref<muxc::Button> button;
    winrt::weak_ref<mux::FrameworkElement> original;
    winrt::weak_ref<muxsh::Path> bubble;
    mux::Visibility originalVis = mux::Visibility::Visible;
    int64_t fgToken = 0;
};
static thread_local std::vector<ChatIcon> t_chat;

static const wchar_t* kBubbleXaml =
    L"<Path xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' Stretch='Uniform' "
    L"Data='M8,1.6 C3.9,1.6 1,4.2 1,7.4 C1,9.2 1.9,10.8 3.4,11.9 L2.7,14.6 L6,12.9 C6.6,13.1 7.3,13.2 8,13.2 "
    L"C12.1,13.2 15,10.6 15,7.4 C15,4.2 12.1,1.6 8,1.6 Z'/>";

static const wchar_t* kBubbleName = L"diatweaksMacChatBubble";

// Our bubbles under an element (normally one; more only if something went wrong).
static std::vector<muxsh::Path> BubblesIn(const mux::DependencyObject& root) {
    std::vector<muxsh::Path> out;
    FindIn(root, [&](const mux::DependencyObject& d) {
        if (auto p = d.try_as<muxsh::Path>(); p && p.Name() == kBubbleName) out.push_back(p);
        return false;
    });
    return out;
}

static void RemoveFromParent(const mux::UIElement& el) {
    if (auto parent = muxm::VisualTreeHelper::GetParent(el).try_as<muxc::Panel>()) {
        uint32_t i;
        if (parent.Children().IndexOf(el, i)) parent.Children().RemoveAt(i);
    }
}

static void ForgetChat(ChatIcon& c) {
    try {
        auto b = c.button.get();
        if (b && c.fgToken) b.UnregisterPropertyChangedCallback(muxc::Control::ForegroundProperty(), c.fgToken);
        if (b)
            for (auto& bub : BubblesIn(b)) RemoveFromParent(bub);
        else if (auto bub = c.bubble.get())
            RemoveFromParent(bub);
        if (auto o = c.original.get()) o.Visibility(c.originalVis);
    } catch (...) {
    }
}

static muxc::Button ChatButtonIn(const mux::FrameworkElement& host) {
    return FindIn(host, [](const mux::DependencyObject& d) {
               auto b = d.try_as<muxc::Button>();
               return b && b.Name() == L"ChatButton";
           })
        .try_as<muxc::Button>();
}

static void UpdateChatIcon() {
    if (!MacOn(L"macChatIcon")) {
        for (auto& c : t_chat) ForgetChat(c);
        t_chat.clear();
        return;
    }
    for (auto h : Nodes(L"ChatButtonHost")) {
        auto host = Obj<mux::FrameworkElement>(h);
        if (!host || !host.IsLoaded()) continue;
        auto btn = ChatButtonIn(host);
        if (!btn) continue;
        // Exactly one bubble per button: extras (from Dia moving or rebuilding the button) go.
        auto have = BubblesIn(btn);
        for (size_t i = 1; i < have.size(); i++) RemoveFromParent(have[i]);
        ChatIcon* known = nullptr;
        for (auto& c : t_chat)
            if (c.button.get() == btn) known = &c;
        if (known && !have.empty()) {
            // Keep Dia's own icon hidden (Dia may show it again when the button changes state).
            if (auto o = known->original.get(); o && o.Visibility() != mux::Visibility::Collapsed)
                o.Visibility(mux::Visibility::Collapsed);
            continue;
        }
        // Dia's icon: of the icon-like elements in the button (font glyph, path, picture), the biggest one
        // that's on screen (the button also holds hidden alternates, e.g. for other states). Never ours.
        mux::FrameworkElement icon{nullptr};
        double area = 0;
        muxc::TextBlock label{nullptr};
        FindIn(btn, [&](const mux::DependencyObject& d) {
            if (auto tb = d.try_as<muxc::TextBlock>(); tb && !label && !tb.Text().empty()) label = tb;
            auto fe = d.try_as<mux::FrameworkElement>();
            if (!fe || fe.Name() == kBubbleName) return false;
            bool iconish = d.try_as<muxc::FontIcon>() || d.try_as<muxc::PathIcon>() || d.try_as<muxc::BitmapIcon>() ||
                           d.try_as<muxc::ImageIcon>() || d.try_as<muxc::AnimatedIcon>() || d.try_as<muxc::Image>() ||
                           d.try_as<muxsh::Path>();
            if (iconish && Shown(fe) && fe.Opacity() > 0.05 && fe.ActualWidth() * fe.ActualHeight() > area) {
                area = fe.ActualWidth() * fe.ActualHeight();
                icon = fe;
            }
            return false;  // (look at everything)
        });
        if (!icon || area < 16) continue;  // (not laid out yet)
        // A shape inside an icon control: replace the whole control, not just its shape.
        for (auto up = muxm::VisualTreeHelper::GetParent(icon); up && up != btn; up = muxm::VisualTreeHelper::GetParent(up))
            if (up.try_as<muxc::IconElement>() || up.try_as<muxc::AnimatedIcon>()) icon = up.as<mux::FrameworkElement>();
        auto parent = muxm::VisualTreeHelper::GetParent(icon).try_as<muxc::Panel>();
        if (!parent) {  // (no panel to put the bubble in: leave Dia's icon, and say where it is)
            static thread_local bool told = false;
            if (!told) told = true, Log("mac: Chat icon not replaced, its parent isn't a panel: %s", Chain(icon, 6).c_str());
            continue;
        }
        if (known) {  // (its bubble went missing: start this button over)
            ForgetChat(*known);
            std::erase_if(t_chat, [&](const ChatIcon& c) { return &c == known; });
            known = nullptr;
        }
        muxsh::Path bubble = have.empty() ? LoadXaml(kBubbleXaml).try_as<muxsh::Path>() : have[0];
        if (!bubble) continue;
        bubble.Name(kBubbleName);
        double size = icon.ActualWidth() > 0 ? icon.ActualWidth() : 16;
        bubble.Width(size);
        bubble.Height(size);
        bubble.Margin(icon.Margin());
        bubble.VerticalAlignment(mux::VerticalAlignment::Center);
        bubble.HorizontalAlignment(icon.HorizontalAlignment());
        bubble.IsHitTestVisible(false);
        // Same color as the "Chat" text next to it: black on a light toolbar, white on a dark one.
        bubble.Fill(label ? label.Foreground() : btn.Foreground());
        if (have.empty()) {
            if (parent.try_as<muxc::Grid>()) {
                muxc::Grid::SetRow(bubble, muxc::Grid::GetRow(icon));
                muxc::Grid::SetColumn(bubble, muxc::Grid::GetColumn(icon));
            }
            uint32_t at = 0;
            parent.Children().IndexOf(icon, at);
            parent.Children().InsertAt(at, bubble);
        }
        ChatIcon c;
        c.button = winrt::make_weak(btn);
        c.original = winrt::make_weak(icon);
        c.bubble = winrt::make_weak(bubble);
        c.originalVis = icon.Visibility();
        icon.Visibility(mux::Visibility::Collapsed);
        winrt::weak_ref<muxsh::Path> wb = bubble;
        winrt::weak_ref<muxc::TextBlock> wl = label ? winrt::make_weak(label) : winrt::weak_ref<muxc::TextBlock>{};
        c.fgToken = btn.RegisterPropertyChangedCallback(muxc::Control::ForegroundProperty(),
                                                        [wb, wl](mux::DependencyObject const& d, mux::DependencyProperty const&) {
                                                            auto p = wb.get();
                                                            if (!p) return;
                                                            if (auto l = wl.get()) p.Fill(l.Foreground());
                                                            else if (auto b = d.try_as<muxc::Control>()) p.Fill(b.Foreground());
                                                        });
        t_chat.push_back(c);
        Log("mac: Chat icon replaced (%s)", Chain(icon, 3).c_str());
    }
    for (auto it = t_chat.begin(); it != t_chat.end();) {
        if (!it->button.get()) {
            ForgetChat(*it);
            it = t_chat.erase(it);
        } else
            ++it;
    }
}

// ---------------------------------------------------------------- soft shadows

struct Lifted {
    winrt::weak_ref<mux::UIElement> el;
    muxm::Shadow shadow{nullptr};
    winrt::Windows::Foundation::Numerics::float3 translation{};
    wf::IInspectable radius{nullptr};  // Border's local CornerRadius, when we rounded it
    bool rounded = false;
};
static thread_local std::vector<Lifted> t_lifted;

static Lifted* FindLifted(const mux::UIElement& el) {
    for (auto& l : t_lifted)
        if (l.el.get() == el) return &l;
    return nullptr;
}

static void Unlift(Lifted& l) {
    auto el = l.el.get();
    if (!el) return;
    try {
        el.Shadow(l.shadow);
        el.Translation(l.translation);
        if (l.rounded)
            if (auto b = el.try_as<muxc::Border>()) PutBack(b, muxc::Border::CornerRadiusProperty(), l.radius);
    } catch (...) {
    }
}

// z: how high it floats (ThemeShadow's depth). Small numbers keep the shadow very faint.
static void Lift(const mux::UIElement& el, float z, double roundTo) {
    if (FindLifted(el)) return;
    Lifted l;
    l.el = winrt::make_weak(el);
    l.shadow = el.Shadow();
    l.translation = el.Translation();
    try {
        el.Shadow(muxm::ThemeShadow());
        el.Translation({l.translation.x, l.translation.y, l.translation.z + z});
        if (roundTo > 0)
            if (auto b = el.try_as<muxc::Border>(); b && b.CornerRadius().TopLeft < roundTo) {
                l.radius = LocalValue(b, muxc::Border::CornerRadiusProperty());
                l.rounded = true;
                b.CornerRadius({roundTo, roundTo, roundTo, roundTo});
            }
    } catch (...) {
        return;
    }
    t_lifted.push_back(l);
}

static double Alpha(const muxm::Brush& b) {
    auto s = b.try_as<muxm::SolidColorBrush>();
    if (!s) return 0;
    return s.Color().A / 255.0 * s.Opacity();
}

// The box on the New Tab page and in the Ctrl+L / Ctrl+T command bar: the first filled, rounded border
// under Dia's CommandBarContainerRoot that's about as wide as it.
static mux::UIElement CommandBarCard(const mux::FrameworkElement& root) {
    return FindIn(root, [&](const mux::DependencyObject& d) {
               auto b = d.try_as<muxc::Border>();
               return b && b.Background() && Alpha(b.Background()) > 0.05 && b.CornerRadius().TopLeft > 0 &&
                      b.ActualWidth() > 0.8 * root.ActualWidth() && b.ActualWidth() > 200;
           })
        .try_as<mux::UIElement>();
}

// The selected tab in each sidebar: of each list's tab rows, the one with the strongest fill (Dia fills
// the selected row; a hovered one gets a fainter fill).
static void SelectedTabs(std::vector<mux::UIElement>& out) {
    for (auto h : Nodes(L"RowsPanel")) {
        auto rows = Obj<muxc::Panel>(h);
        if (!rows || rows.ActualHeight() <= 0 || !Shown(rows)) continue;
        mux::UIElement best{nullptr};
        double bestA = 0, second = 0;
        for (auto const& child : rows.Children()) {
            auto uc = child.try_as<muxc::UserControl>();
            if (!uc) uc = FindIn(child, [](const mux::DependencyObject& d) { return (bool)d.try_as<muxc::UserControl>(); }).try_as<muxc::UserControl>();
            if (!uc || uc.ActualWidth() <= 0) continue;
            auto grid = uc.Content().try_as<muxc::Grid>();
            if (!grid || grid.ColumnDefinitions().Size() != 5) continue;  // a tab row (see ui.cpp AllTabRows)
            double w = uc.ActualWidth();
            mux::UIElement fillEl{nullptr};
            double a = 0;
            FindIn(uc, [&](const mux::DependencyObject& d) {
                auto fe = d.try_as<mux::FrameworkElement>();
                if (!fe || fe.ActualWidth() < 0.8 * w) return false;
                muxm::Brush bg{nullptr};
                if (auto b = d.try_as<muxc::Border>()) bg = b.Background();
                else if (auto p = d.try_as<muxc::Panel>()) bg = p.Background();
                else if (auto c = d.try_as<muxc::Control>()) bg = c.Background();
                double x = bg ? Alpha(bg) * fe.Opacity() : 0;
                if (x > a) a = x, fillEl = fe;
                return false;  // (look at everything)
            });
            if (a > bestA) second = bestA, bestA = a, best = fillEl;
            else if (a > second) second = a;
        }
        if (best && bestA > 0.02 && bestA > second + 0.01) out.push_back(best);
    }
}

// How high the new tab box and the selected tab float (ThemeShadow depth): soft but plainly there.
static const float kBarLift = 28.0f, kTabLift = 14.0f;

static void UpdateShadows() {
    bool on = MacOn(L"macShadows");
    bool round = MacOn(L"macControls");
    std::vector<std::pair<mux::UIElement, std::pair<float, double>>> want;
    if (on) {
        for (auto h : Nodes(L"CommandBarContainerRoot")) {
            auto root = Obj<mux::FrameworkElement>(h);
            if (!root || !root.XamlRoot() || root.ActualWidth() <= 0) continue;
            if (auto card = CommandBarCard(root)) want.push_back({card, {kBarLift, round ? 16.0 : 0.0}});
        }
        std::vector<mux::UIElement> tabs;
        SelectedTabs(tabs);
        for (auto& t : tabs) want.push_back({t, {kTabLift, 0.0}});
    }
    // Drop what no longer qualifies (tab no longer selected, switched off).
    for (auto it = t_lifted.begin(); it != t_lifted.end();) {
        auto el = it->el.get();
        bool keep = false;
        if (el)
            for (auto& [w, z] : want)
                if (w == el) keep = true;
        if (!keep) {
            Unlift(*it);
            it = t_lifted.erase(it);
        } else
            ++it;
    }
    for (auto& [el, zr] : want) Lift(el, zr.first, zr.second);
    static thread_local size_t logged = (size_t)-1;
    if (on && t_lifted.size() != logged) {
        logged = t_lifted.size();
        Log("mac: shadows on %zu element(s)", logged);
    }
}

// ---------------------------------------------------------------- glass buttons and address bar
// Back / forward (joined into one pill with a hairline between, like Safari), reload, Downloads, Chat
// and tab search become soft glass: a faint fill, a hairline outline, fully round, and a subtle shadow
// that lifts them off the sidebar or toolbar. The selected tab gets the same hairline, and Dia's address
// field becomes a frosted (blurred) pill. Settings > macOS Look > Toolbar > Glass buttons.

struct GlassSaved {
    winrt::weak_ref<mux::DependencyObject> obj;
    mux::DependencyProperty dp{nullptr};
    wf::IInspectable value{nullptr};
};
struct GlassLift {
    winrt::weak_ref<mux::UIElement> el;
    muxm::Shadow shadow{nullptr};
    winrt::Windows::Foundation::Numerics::float3 translation{};
};
struct GlassButton {
    winrt::weak_ref<mux::FrameworkElement> el;
    double h = -1;
    bool dark = false;
    int part = 0;  // 0 alone, 1 left half of a pair, 2 right half
};
static thread_local std::vector<GlassSaved> t_glassSaved;
static thread_local std::vector<GlassLift> t_glassLifts;
static thread_local std::vector<GlassButton> t_glassed;

static void GlassSet(const mux::DependencyObject& o, const mux::DependencyProperty& dp, const wf::IInspectable& v) {
    bool saved = false;
    for (auto& x : t_glassSaved)
        if (x.dp == dp && x.obj.get() == o) saved = true;
    if (!saved) t_glassSaved.push_back({winrt::make_weak(o), dp, LocalValue(o, dp)});
    o.SetValue(dp, v);
}
static bool GlassHas(const mux::DependencyObject& o, const mux::DependencyProperty& dp) {
    for (auto& x : t_glassSaved)
        if (x.dp == dp && x.obj.get() == o) return true;
    return false;
}
static void GlassRestore(const mux::DependencyObject& o) {  // (nullptr: everything)
    for (auto it = t_glassSaved.begin(); it != t_glassSaved.end();) {
        auto obj = it->obj.get();
        if (o && obj != o) {
            ++it;
            continue;
        }
        if (obj) try {
                PutBack(obj, it->dp, it->value);
            } catch (...) {
            }
        it = t_glassSaved.erase(it);
    }
}
static void GlassLiftUp(const mux::UIElement& el, float z) {
    for (auto& l : t_glassLifts)
        if (l.el.get() == el) return;
    GlassLift l;
    l.el = winrt::make_weak(el);
    try {
        l.shadow = el.Shadow();
        l.translation = el.Translation();
        el.Shadow(muxm::ThemeShadow());
        el.Translation({l.translation.x, l.translation.y, l.translation.z + z});
    } catch (...) {
        return;
    }
    t_glassLifts.push_back(l);
}
static void GlassDrop(const mux::UIElement& el) {  // (nullptr: all)
    for (auto it = t_glassLifts.begin(); it != t_glassLifts.end();) {
        auto e = it->el.get();
        if (el && e != el) {
            ++it;
            continue;
        }
        if (e) try {
                e.Shadow(it->shadow);
                e.Translation(it->translation);
            } catch (...) {
            }
        it = t_glassLifts.erase(it);
    }
}

// The four looks of a part that draws a box: its fill, outline color, outline width and corners.
struct ChromeDps {
    mux::DependencyProperty bg{nullptr}, brush{nullptr}, thick{nullptr}, radius{nullptr};
};
static bool ChromeOf(const mux::DependencyObject& d, ChromeDps& c) {
    if (d.try_as<muxc::Border>())
        c = {muxc::Border::BackgroundProperty(), muxc::Border::BorderBrushProperty(), muxc::Border::BorderThicknessProperty(),
             muxc::Border::CornerRadiusProperty()};
    else if (d.try_as<muxc::Grid>())
        c = {muxc::Panel::BackgroundProperty(), muxc::Grid::BorderBrushProperty(), muxc::Grid::BorderThicknessProperty(),
             muxc::Grid::CornerRadiusProperty()};
    else if (d.try_as<muxc::ContentPresenter>())
        c = {muxc::ContentPresenter::BackgroundProperty(), muxc::ContentPresenter::BorderBrushProperty(),
             muxc::ContentPresenter::BorderThicknessProperty(), muxc::ContentPresenter::CornerRadiusProperty()};
    else if (d.try_as<muxc::Control>())
        c = {muxc::Control::BackgroundProperty(), muxc::Control::BorderBrushProperty(), muxc::Control::BorderThicknessProperty(),
             muxc::Control::CornerRadiusProperty()};
    else return false;
    return true;
}

// What draws a button's box: the root of its template (falls back to the button's own properties).
static mux::DependencyObject ButtonChrome(const muxc::Button& b) {
    if (muxm::VisualTreeHelper::GetChildrenCount(b) > 0) {
        auto root = muxm::VisualTreeHelper::GetChild(b, 0);
        ChromeDps c;
        if (ChromeOf(root, c)) return root;
    }
    return b;
}

// A top-to-bottom gradient (the glass's sheen and its rim).
static muxm::Brush GlassGrad(uint32_t top, uint32_t bottom) {
    muxm::LinearGradientBrush g;
    g.StartPoint({0.5, 0});
    g.EndPoint({0.5, 1});
    muxm::GradientStop a, b;
    a.Color(Argb(top));
    a.Offset(0);
    b.Color(Argb(bottom));
    b.Offset(1);
    g.GradientStops().Append(a);
    g.GradientStops().Append(b);
    return g;
}
// Like Safari's buttons: a soft sheen (lighter at the top) inside a rim that's bright along the top and
// darker along the bottom, a little thicker there, so the button looks lifted off what's behind it.
static muxm::Brush GlassFill(bool dark) { return dark ? GlassGrad(0x3DFFFFFF, 0x1FFFFFFF) : GlassGrad(0xFFFFFFFF, 0xF2F6F6F6); }
static muxm::Brush GlassRim(bool dark) { return dark ? GlassGrad(0x6BFFFFFF, 0x47000000) : GlassGrad(0x12000000, 0x3D000000); }

static void PaintGlass(const mux::DependencyObject& chrome, double r, bool dark, int part, bool frosted) {
    ChromeDps c;
    if (!ChromeOf(chrome, c)) return;
    muxm::Brush fill{nullptr};
    if (frosted) {
        muxm::AcrylicBrush a;
        a.TintColor(dark ? Color{255, 32, 32, 34} : Color{255, 255, 255, 255});
        a.TintOpacity(dark ? 0.55 : 0.6);
        a.TintLuminosityOpacity(wf::IReference<double>(dark ? 0.75 : 0.85));
        a.FallbackColor(dark ? Color{255, 40, 40, 42} : Color{255, 246, 246, 246});
        fill = a;
    } else {
        fill = GlassFill(dark);
    }
    GlassSet(chrome, c.bg, fill);
    GlassSet(chrome, c.brush, GlassRim(dark));
    mux::Thickness t{1, 1, 1, 1.5};
    mux::CornerRadius cr{r, r, r, r};
    if (part == 1) t = {1, 1, 0, 1.5}, cr = {r, 0, 0, r};
    if (part == 2) cr = {0, r, r, 0};  // (its left edge is the hairline between the two)
    GlassSet(chrome, c.thick, winrt::box_value(t));
    GlassSet(chrome, c.radius, winrt::box_value(cr));
}

static muxc::Button VisibleButton(const wchar_t* name, const mux::XamlRoot& root = nullptr) {
    muxc::Button pick{nullptr};
    for (auto h : Nodes(name)) {
        auto b = Obj<muxc::Button>(h);
        if (!b || !b.XamlRoot() || (root && b.XamlRoot() != root) || b.ActualWidth() <= 0 || b.ActualHeight() <= 0 || !Shown(b)) continue;
        pick = b;
        break;
    }
    return pick;
}

static void UpdateGlassButtons() {
    bool on = MacOn(L"macGlassButtons");
    std::erase_if(t_glassed, [](const GlassButton& g) { return !g.el.get(); });
    std::erase_if(t_glassSaved, [](const GlassSaved& s) { return !s.obj.get(); });
    std::erase_if(t_glassLifts, [](const GlassLift& l) { return !l.el.get(); });
    if (!on) {
        if (!t_glassed.empty() || !t_glassSaved.empty()) {
            GlassRestore(nullptr);
            GlassDrop(nullptr);
            t_glassed.clear();
        }
        return;
    }
    // What should be glass right now: (element, part, frosted, lift).
    struct Want {
        mux::FrameworkElement el;
        int part;
        bool frosted;
        float z;
    };
    std::vector<Want> want;
    auto add = [&](const mux::FrameworkElement& el, int part, bool frosted, float z) {
        if (!el) return;
        for (auto& w : want)
            if (w.el == el) return;
        want.push_back({el, part, frosted, z});
    };
    // Back and forward: one pill when they sit side by side.
    for (auto h : Nodes(L"BackButton")) {
        auto back = Obj<muxc::Button>(h);
        if (!back || !back.XamlRoot() || back.ActualWidth() <= 0 || !Shown(back)) continue;
        auto fwd = VisibleButton(L"ForwardButton", back.XamlRoot());
        bool paired = false;
        if (fwd && muxm::VisualTreeHelper::GetParent(fwd) == muxm::VisualTreeHelper::GetParent(back)) {
            auto a = back.TransformToVisual(nullptr).TransformPoint({0, 0});
            auto b = fwd.TransformToVisual(nullptr).TransformPoint({0, 0});
            double gap = b.X - (a.X + back.ActualWidth());
            if (gap > -1 && gap < 12 && std::abs(a.Y - b.Y) < 2) {
                paired = true;
                if (gap > 0.5 && !GlassHas(fwd, mux::FrameworkElement::MarginProperty())) {
                    auto m = fwd.Margin();
                    GlassSet(fwd, mux::FrameworkElement::MarginProperty(), winrt::box_value(mux::Thickness{m.Left - gap, m.Top, m.Right, m.Bottom}));
                }
                add(back, 1, false, 6);
                add(fwd, 2, false, 6);
            }
        }
        if (!paired) {
            add(back, 0, false, 6);
            if (fwd) add(fwd, 0, false, 6);
        }
    }
    for (auto name : {L"ReloadButton", L"diatweaksMacDownloads", L"diatweaksMacChat", L"OverflowButton", L"ChatButton", L"diatweaksMacNav"})
        for (auto h : Nodes(name)) {
            auto b = Obj<muxc::Button>(h);
            if (b && b.XamlRoot() && b.ActualWidth() > 0 && b.ActualHeight() > 0 && Shown(b)) add(b, 0, false, 6);
        }
    // Dia's address field: a frosted pill.
    for (auto h : Nodes(L"AssistantBarHost")) {
        auto host = Obj<mux::FrameworkElement>(h);
        if (!host || !host.XamlRoot() || host.ActualWidth() < 120 || host.ActualHeight() <= 0 || !Shown(host)) continue;
        add(host, 0, true, 8);
    }
    // Drop what's no longer wanted.
    for (auto it = t_glassed.begin(); it != t_glassed.end();) {
        auto el = it->el.get();
        bool keep = false;
        for (auto& w : want)
            if (w.el == el) keep = true;
        if (!keep && el) {
            if (auto b = el.try_as<muxc::Button>()) GlassRestore(ButtonChrome(b));
            else GlassRestore(el);
            GlassRestore(el);
            GlassDrop(el);
        }
        if (!keep) it = t_glassed.erase(it);
        else ++it;
    }
    // Paint the new ones (and repaint on a size or theme change).
    for (auto& w : want) {
        GlassButton* g = nullptr;
        for (auto& x : t_glassed)
            if (x.el.get() == w.el) g = &x;
        double h = w.el.ActualHeight();
        bool dark = w.el.ActualTheme() == mux::ElementTheme::Dark;
        if (g && std::abs(g->h - h) < 0.5 && g->dark == dark && g->part == w.part) continue;
        try {
            mux::DependencyObject chrome = w.el;
            if (auto b = w.el.try_as<muxc::Button>()) chrome = ButtonChrome(b);
            else if (ChromeDps c; !ChromeOf(w.el, c)) {  // (the address field: its first box that fills it)
                chrome = FindIn(w.el, [&](const mux::DependencyObject& d) {
                    auto fe = d.try_as<mux::FrameworkElement>();
                    ChromeDps cc;
                    return fe && ChromeOf(d, cc) && fe.ActualWidth() >= 0.9 * w.el.ActualWidth() && fe.ActualHeight() >= 0.8 * h;
                });
                if (!chrome) continue;
            }
            // Icon buttons become true circles (32 px, like Safari's); wider ones (a label, the back /
            // forward pair) keep their width and become 32 px tall pills. The address field keeps its size.
            double r = h / 2;
            if (!w.frosted) {
                const double side = 32;
                bool icon = w.part == 0 && w.el.ActualWidth() <= w.el.ActualHeight() * 1.4;
                GlassSet(w.el, mux::FrameworkElement::MinHeightProperty(), winrt::box_value(0.0));
                GlassSet(w.el, mux::FrameworkElement::HeightProperty(), winrt::box_value(side));
                if (icon) {
                    GlassSet(w.el, mux::FrameworkElement::MinWidthProperty(), winrt::box_value(0.0));
                    GlassSet(w.el, mux::FrameworkElement::WidthProperty(), winrt::box_value(side));
                } else if (w.el.ActualWidth() < side + 4) {
                    GlassSet(w.el, mux::FrameworkElement::WidthProperty(), winrt::box_value(side + 4));
                }
                r = side / 2;
            }
            PaintGlass(chrome, r, dark, w.part, w.frosted);
            GlassDrop(w.el);  // (no square shadow box behind a round button: the rim does the lifting)
        } catch (winrt::hresult_error const& e) {
            static int told = 0;
            if (told++ < 3) Log("mac: glass couldn't be applied to %s (0x%08lx)", U8(std::wstring(w.el.Name())).c_str(), (unsigned long)e.code());
            continue;
        }
        if (g) g->h = h, g->dark = dark, g->part = w.part;
        else t_glassed.push_back({winrt::make_weak(w.el), h, dark, w.part});
    }
}

// The selected tab: a hairline around it, the same as the buttons.
static thread_local std::vector<winrt::weak_ref<mux::DependencyObject>> t_tabOutlined;
static void UpdateTabOutline() {
    std::vector<mux::UIElement> tabs;
    if (MacOn(L"macGlassButtons")) SelectedTabs(tabs);
    for (auto it = t_tabOutlined.begin(); it != t_tabOutlined.end();) {
        auto o = it->get();
        bool keep = false;
        for (auto& t : tabs)
            if (o && t == o) keep = true;
        if (!keep) {
            if (o) GlassRestore(o);
            it = t_tabOutlined.erase(it);
        } else
            ++it;
    }
    for (auto& t : tabs) {
        bool known = false;
        for (auto& w : t_tabOutlined)
            if (w.get() == t) known = true;
        if (known) continue;
        auto fe = t.try_as<mux::FrameworkElement>();
        bool dark = fe && fe.ActualTheme() == mux::ElementTheme::Dark;
        try {
            ChromeDps c;
            if (ChromeOf(t, c)) {  // the buttons' rim (Dia's own fill stays: it marks which tab is selected)
                GlassSet(t, c.brush, GlassRim(dark));
                GlassSet(t, c.thick, winrt::box_value(mux::Thickness{1, 1, 1, 1.5}));
                double r = (std::max)(10.0, fe ? (std::min)(12.0, fe.ActualHeight() / 3) : 10.0);
                GlassSet(t, c.radius, winrt::box_value(mux::CornerRadius{r, r, r, r}));
            } else if (auto rc = t.try_as<muxsh::Rectangle>()) {  // (drawn as a rectangle shape)
                GlassSet(rc, muxsh::Shape::StrokeProperty(), GlassRim(dark));
                GlassSet(rc, muxsh::Shape::StrokeThicknessProperty(), winrt::box_value(1.0));
                GlassSet(rc, muxsh::Rectangle::RadiusXProperty(), winrt::box_value(10.0));
                GlassSet(rc, muxsh::Rectangle::RadiusYProperty(), winrt::box_value(10.0));
            } else {
                static bool told = false;
                if (!told) told = true, Log("mac: selected tab is drawn by a %s (no glass for it yet)", U8(std::wstring(winrt::get_class_name(t))).c_str());
                continue;
            }
        } catch (...) {
            continue;
        }
        t_tabOutlined.push_back(winrt::make_weak(mux::DependencyObject(t)));
    }
}

// ---------------------------------------------------------------- Mac controls (app-wide resources)

static std::mutex g_resLock;
static mux::ResourceDictionary g_res{nullptr};  // ours, merged into the app's resources
static uint32_t g_resAccent = 0;
static DWORD g_resThread = 0;  // the thread that added it (resources belong to one thread)

static mux::ResourceDictionary BuildResources(uint32_t accent) {
    using namespace winrt;
    mux::ResourceDictionary d, light, dark;
    auto put = [](mux::ResourceDictionary& r, const wchar_t* k, wf::IInspectable const& v) { r.Insert(box_value(hstring(k)), v); };
    auto brush = [](uint32_t c) { return muxm::SolidColorBrush(Argb(c)); };
    uint32_t a = accent, aHover = (accent & 0x00FFFFFF) | 0xE6000000, aPress = (accent & 0x00FFFFFF) | 0xCC000000;
    for (auto* r : {&light, &dark}) {
        bool isDark = r == &dark;
        uint32_t track = isDark ? 0x40FFFFFF : 0x24000000;     // the unfilled part of a slider
        uint32_t switchOff = isDark ? 0xFF39393D : 0xFFE3E3E8;  // a switch that's off
        // Sliders: accent fill, thin track, a plain white round knob (no Windows accent dot).
        for (auto k : {L"SliderTrackValueFill", L"SliderTrackValueFillPointerOver", L"SliderTrackValueFillPressed"}) put(*r, k, brush(a));
        for (auto k : {L"SliderTrackFill", L"SliderTrackFillPointerOver", L"SliderTrackFillPressed"}) put(*r, k, brush(track));
        for (auto k : {L"SliderThumbBackground", L"SliderThumbBackgroundPointerOver", L"SliderThumbBackgroundPressed",
                       L"SliderOuterThumbBackground"})
            put(*r, k, brush(0xFFFFFFFF));
        put(*r, L"SliderThumbBorderBrush", brush(isDark ? 0x33000000 : 0x26000000));
        // Switches: accent when on, light gray when off, a white knob either way.
        for (auto k : {L"ToggleSwitchFillOn", L"ToggleSwitchFillOnPointerOver", L"ToggleSwitchStrokeOn",
                       L"ToggleSwitchStrokeOnPointerOver"})
            put(*r, k, brush(a));
        for (auto k : {L"ToggleSwitchFillOnPressed", L"ToggleSwitchStrokeOnPressed"}) put(*r, k, brush(aPress));
        for (auto k : {L"ToggleSwitchFillOff", L"ToggleSwitchFillOffPointerOver", L"ToggleSwitchFillOffPressed"}) put(*r, k, brush(switchOff));
        for (auto k : {L"ToggleSwitchStrokeOff", L"ToggleSwitchStrokeOffPointerOver", L"ToggleSwitchStrokeOffPressed"})
            put(*r, k, brush(0x00000000));
        for (auto k : {L"ToggleSwitchKnobFillOn", L"ToggleSwitchKnobFillOnPointerOver", L"ToggleSwitchKnobFillOnPressed",
                       L"ToggleSwitchKnobFillOff", L"ToggleSwitchKnobFillOffPointerOver", L"ToggleSwitchKnobFillOffPressed"})
            put(*r, k, brush(0xFFFFFFFF));
        // Menus: the hovered item fills with the accent, its text white (macOS's menu highlight).
        put(*r, L"MenuFlyoutItemBackgroundPointerOver", brush(a));
        put(*r, L"MenuFlyoutItemBackgroundPressed", brush(aPress));
        for (auto k : {L"MenuFlyoutItemForegroundPointerOver", L"MenuFlyoutItemForegroundPressed",
                       L"MenuFlyoutSubItemForegroundPointerOver", L"MenuFlyoutItemKeyboardAcceleratorTextForegroundPointerOver"})
            put(*r, k, brush(0xFFFFFFFF));
        put(*r, L"MenuFlyoutSubItemBackgroundPointerOver", brush(a));
        put(*r, L"MenuFlyoutItemKeyboardAcceleratorTextForeground", brush(isDark ? 0x8CFFFFFF : 0x80000000));
        put(*r, L"MenuFlyoutSeparatorBackground", brush(isDark ? 0x24FFFFFF : 0x1A000000));
        // Text boxes: no gradient underline; a soft accent ring when focused.
        uint32_t field = isDark ? 0x1FFFFFFF : 0x1F000000;
        for (auto k : {L"TextControlElevationBorderBrush", L"TextControlBorderBrush", L"TextControlBorderBrushPointerOver"})
            put(*r, k, brush(field));
        for (auto k : {L"TextControlElevationBorderFocusedBrush", L"TextControlBorderBrushFocused"})
            put(*r, k, brush((accent & 0x00FFFFFF) | 0x99000000));
        // Accent-colored controls (accent buttons, check boxes, selection) in the Mac accent.
        put(*r, L"AccentFillColorDefaultBrush", brush(a));
        put(*r, L"AccentFillColorSecondaryBrush", brush(aHover));
        put(*r, L"AccentFillColorTertiaryBrush", brush(aPress));
    }
    d.ThemeDictionaries().Insert(box_value(L"Light"), light);
    d.ThemeDictionaries().Insert(box_value(L"Dark"), dark);
    // Shapes and sizes are the same in both themes.
    put(d, L"ControlCornerRadius", box_value(mux::CornerRadius{6, 6, 6, 6}));
    put(d, L"OverlayCornerRadius", box_value(mux::CornerRadius{14, 14, 14, 14}));
    put(d, L"SliderTrackThemeHeight", box_value(4.0));
    // Menus the Mac way: shorter rows, a little inset, separators that stop short of the edges.
    put(d, L"MenuFlyoutItemThemePadding", box_value(mux::Thickness{10, 4, 10, 5}));
    put(d, L"MenuFlyoutItemThemePaddingNarrow", box_value(mux::Thickness{10, 3, 10, 4}));
    put(d, L"MenuFlyoutPresenterThemePadding", box_value(mux::Thickness{0, 5, 0, 5}));
    put(d, L"MenuFlyoutSeparatorThemePadding", box_value(mux::Thickness{10, 4, 10, 4}));
    put(d, L"MenuFlyoutSeparatorHeight", box_value(1.0));
    // The knob: a white pill (a long squircle), like macOS's media sliders, with no inner dot.
    put(d, L"SliderHorizontalThumbWidth", box_value(24.0));
    put(d, L"SliderHorizontalThumbHeight", box_value(17.0));
    put(d, L"SliderVerticalThumbWidth", box_value(17.0));
    put(d, L"SliderVerticalThumbHeight", box_value(24.0));
    put(d, L"SliderThumbCornerRadius", box_value(mux::CornerRadius{8.5, 8.5, 8.5, 8.5}));
    put(d, L"SliderInnerThumbWidth", box_value(0.0));
    put(d, L"SliderInnerThumbHeight", box_value(0.0));
    // Text boxes (the tab search box too): an even, thin border that turns the accent when focused,
    // instead of Windows' blue underline.
    put(d, L"TextControlBorderThemeThickness", box_value(mux::Thickness{1, 1, 1, 1}));
    put(d, L"TextControlBorderThemeThicknessFocused", box_value(mux::Thickness{1, 1, 1, 1}));
    return d;
}

static void RemoveResources() {
    if (!g_res) return;
    if (g_resThread != GetCurrentThreadId()) return;  // (only the thread that added it can take it out)
    try {
        auto merged = mux::Application::Current().Resources().MergedDictionaries();
        uint32_t i;
        if (merged.IndexOf(g_res, i)) merged.RemoveAt(i);
    } catch (...) {
    }
    g_res = nullptr;
    g_resAccent = 0;
    Log("mac: controls back to Windows' look");
}

static void UpdateResources() {
    std::lock_guard lock(g_resLock);
    bool on = MacOn(L"macControls");
    uint32_t accent = on ? AccentArgb() : 0;
    if (!on) return RemoveResources();
    if (g_res && g_resAccent == accent) return;
    if (g_res && g_resThread != GetCurrentThreadId()) return;  // (another thread owns it; it updates it)
    try {
        auto merged = mux::Application::Current().Resources().MergedDictionaries();
        auto fresh = BuildResources(accent);
        if (g_res) {
            uint32_t i;
            if (merged.IndexOf(g_res, i)) merged.RemoveAt(i);
        }
        merged.Append(fresh);  // last merged wins over WinUI's own (merged earlier)
        g_res = fresh;
        g_resAccent = accent;
        g_resThread = GetCurrentThreadId();
        Log("mac: Mac controls on (accent %08x)", accent);
    } catch (winrt::hresult_error const& e) {
        Log("mac: can't change app resources here (0x%08lx)", (unsigned long)e.code());
    } catch (...) {
    }
}

// ---------------------------------------------------------------- report (mac-probe.txt)
// What the add-on finds in Dia, written next to tap.log: the sidebar header (with our buttons), the Chat
// button and each kind of popup the first time it opens. Sent back, it shows exactly how Dia builds them.

static std::mutex g_reportLock;
static bool g_reportStarted = false;
static size_t g_reportBytes = 0;
static std::set<std::wstring> g_reported;

static bool Reported(const std::wstring& key) {
    std::lock_guard l(g_reportLock);
    return g_reported.count(key) > 0 || g_reported.size() >= 30;
}

static void Report(const std::wstring& key, const std::string& body) {
    std::lock_guard l(g_reportLock);
    if (g_reported.count(key) || g_reported.size() >= 30 || g_reportBytes > 800000) return;
    g_reported.insert(key);
    std::ofstream f(Engine_Dir() + L"\\mac-probe.txt", std::ios::binary | (g_reportStarted ? std::ios::app : std::ios::trunc));
    g_reportStarted = true;
    std::string text = "==== " + U8(key) + "\n" + body + "\n";
    f << text;
    g_reportBytes += text.size();
}

static void Describe(std::string& o, const mux::DependencyObject& d, int depth, int& budget) {
    if (!d || budget <= 0 || depth > 16) return;
    budget--;
    std::wstring t(winrt::get_class_name(d));
    if (auto dot = t.rfind(L'.'); dot != std::wstring::npos) t = t.substr(dot + 1);
    std::string line(depth * 2, ' ');
    line += U8(t);
    if (auto fe = d.try_as<mux::FrameworkElement>()) {
        if (!fe.Name().empty()) line += " #" + U8(std::wstring(fe.Name()));
        char b[256];
        auto off = fe.ActualOffset();
        auto tr = fe.Translation();
        snprintf(b, sizeof b, " %s op=%.2f size=%.0fx%.0f off=%.0f,%.0f row=%d col=%d", fe.Visibility() == mux::Visibility::Visible ? "V" : "C",
                 fe.Opacity(), fe.ActualWidth(), fe.ActualHeight(), off.x, off.y, muxc::Grid::GetRow(fe), muxc::Grid::GetColumn(fe));
        line += b;
        try {
            auto at = fe.TransformToVisual(nullptr).TransformPoint({0, 0});
            snprintf(b, sizeof b, " at=%.0f,%.0f", at.X, at.Y);
            line += b;
        } catch (...) {
        }
        if (tr.x || tr.y || tr.z) snprintf(b, sizeof b, " transl=%.0f,%.0f,%.0f", tr.x, tr.y, tr.z), line += b;
        muxm::Brush bg{nullptr};
        mux::CornerRadius cr{};
        if (auto x = d.try_as<muxc::Border>()) bg = x.Background(), cr = x.CornerRadius();
        else if (auto x = d.try_as<muxc::Control>()) bg = x.Background(), cr = x.CornerRadius();
        else if (auto x = d.try_as<muxc::Grid>()) bg = x.Background(), cr = x.CornerRadius();
        else if (auto x = d.try_as<muxc::Panel>()) bg = x.Background();
        if (auto sc = bg.try_as<muxm::SolidColorBrush>())
            snprintf(b, sizeof b, " bg=%02x%02x%02x%02x", sc.Color().A, sc.Color().R, sc.Color().G, sc.Color().B), line += b;
        else if (bg)
            line += " bg=" + U8(std::wstring(winrt::get_class_name(bg)));
        if (cr.TopLeft) snprintf(b, sizeof b, " radius=%.0f", cr.TopLeft), line += b;
        if (fe.Clip()) line += " clip";
        if (!fe.IsHitTestVisible()) line += " nohit";
        if (auto tb = d.try_as<muxc::TextBlock>()) line += " \"" + U8(std::wstring(tb.Text()).substr(0, 40)) + "\"";
        if (auto tx = d.try_as<muxc::TextBox>()) line += " placeholder=\"" + U8(std::wstring(tx.PlaceholderText()).substr(0, 40)) + "\"";
        if (auto fi = d.try_as<muxc::FontIcon>()) snprintf(b, sizeof b, " glyph=%04x", fi.Glyph().empty() ? 0 : (unsigned)fi.Glyph()[0]), line += b;
    }
    o += line + "\n";
    int n = muxm::VisualTreeHelper::GetChildrenCount(d);
    for (int i = 0; i < n; i++) Describe(o, muxm::VisualTreeHelper::GetChild(d, i), depth + 1, budget);
}

static std::string Tree(const mux::DependencyObject& root, int budget = 400) {
    std::string o;
    Describe(o, root, 0, budget);
    return o;
}

static void ReportLights(Lights& s) {
    auto header = s.header.get();
    if (!header || Reported(L"sidebar header")) return;
    std::string body = "logo: " + (s.logo.get() ? Chain(s.logo.get(), 8) : std::string("?")) + "\n";
    body += std::string("on screen: ") + (s.confirmed ? "yes" : "no") + "\n";
    body += Tree(header, 300);
    Report(L"sidebar header", body);
}

// ---------------------------------------------------------------- Apple-style smooth corners
// WinUI's CornerRadius is a plain circular arc. Apple's corners ease into the straight edges ("corner
// smoothing"): the curve starts earlier and has no sudden change in curvature. Done here as a
// composition clip shaped by a Direct2D path, rebuilt when the element changes size.

struct SquircleSource
    : winrt::implements<SquircleSource, winrt::Windows::Graphics::IGeometrySource2D, ABI::Windows::Graphics::IGeometrySource2DInterop> {
    winrt::com_ptr<ID2D1Geometry> geometry;
    IFACEMETHODIMP GetGeometry(ID2D1Geometry** value) override {
        if (!value) return E_POINTER;
        geometry.copy_to(value);
        return S_OK;
    }
    IFACEMETHODIMP TryGetGeometryUsingFactory(ID2D1Factory*, ID2D1Geometry** value) override {
        if (value) *value = nullptr;
        return E_NOTIMPL;
    }
};

static ID2D1Factory* D2D() {
    static winrt::com_ptr<ID2D1Factory> f;
    static std::once_flag once;
    std::call_once(once, [] { D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory), nullptr, f.put_void()); });
    return f.get();
}

// A rounded rectangle whose corners start 1.53 × r from the corner and ease in (like iOS / macOS), each
// corner with its own radius (0 = square), inset by `in` on every side (for drawing an outline).
struct Radii {
    float tl = 0, tr = 0, br = 0, bl = 0;
    float Max() const { return (std::max)((std::max)(tl, tr), (std::max)(br, bl)); }
};

static winrt::com_ptr<ID2D1Geometry> SquirclePath(float w, float h, Radii r, float in = 0) {
    winrt::com_ptr<ID2D1PathGeometry> path;
    auto f = D2D();
    if (!f || FAILED(f->CreatePathGeometry(path.put()))) return nullptr;
    winrt::com_ptr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(sink.put()))) return nullptr;
    float x0 = in, y0 = in, x1 = w - in, y1 = h - in;
    float half = (std::min)(x1 - x0, y1 - y0) / 2;
    auto len = [&](float rad) { return (std::max)(0.0f, (std::min)((rad - in) * 1.528f, half)); };
    float a = len(r.tl), b = len(r.tr), c = len(r.br), d = len(r.bl);
    const float kk = 0.36f;  // how close to the corner the curve's handles sit
    auto pt = [](float x, float y) { return D2D1::Point2F(x, y); };
    auto bez = [&](float ax, float ay, float bx, float by, float cx, float cy) {
        sink->AddBezier(D2D1::BezierSegment(pt(ax, ay), pt(bx, by), pt(cx, cy)));
    };
    sink->BeginFigure(pt(x0 + a, y0), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(pt(x1 - b, y0));
    if (b > 0) bez(x1 - b * kk, y0, x1, y0 + b * kk, x1, y0 + b);
    sink->AddLine(pt(x1, y1 - c));
    if (c > 0) bez(x1, y1 - c * kk, x1 - c * kk, y1, x1 - c, y1);
    sink->AddLine(pt(x0 + d, y1));
    if (d > 0) bez(x0 + d * kk, y1, x0, y1 - d * kk, x0, y1 - d);
    sink->AddLine(pt(x0, y0 + a));
    if (a > 0) bez(x0, y0 + a * kk, x0 + a * kk, y0, x0 + a, y0);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return nullptr;
    return path.as<ID2D1Geometry>();
}

namespace comp = winrt::Microsoft::UI::Composition;
using ECP = winrt::Microsoft::UI::Xaml::Hosting::ElementCompositionPreview;

static comp::CompositionPathGeometry PathGeometry(const comp::Compositor& c, const winrt::com_ptr<ID2D1Geometry>& geo) {
    auto src = winrt::make_self<SquircleSource>();
    src->geometry = geo;
    return c.CreatePathGeometry(comp::CompositionPath(src.as<winrt::Windows::Graphics::IGeometrySource2D>()));
}

// Everything except the four corner slivers between a rectangle and its smooth rounded shape (at x,y in
// the parent's coordinates). As a clip on a popup window's root it trims Windows' frosted backdrop to the
// smooth corners too, and leaves the shadow around the popup alone.
static winrt::com_ptr<ID2D1Geometry> CornerCut(float x, float y, float w, float h, Radii r) {
    auto f = D2D();
    auto shape = SquirclePath(w, h, r);
    if (!f || !shape) return nullptr;
    winrt::com_ptr<ID2D1TransformedGeometry> moved;
    if (FAILED(f->CreateTransformedGeometry(shape.get(), D2D1::Matrix3x2F::Translation(x, y), moved.put()))) return nullptr;
    winrt::com_ptr<ID2D1RectangleGeometry> all, box;
    if (FAILED(f->CreateRectangleGeometry(D2D1::RectF(-20000, -20000, 20000, 20000), all.put())) ||
        FAILED(f->CreateRectangleGeometry(D2D1::RectF(x, y, x + w, y + h), box.put())))
        return nullptr;
    // Alternate fill: outside the box 1 layer (kept), inside the smooth shape 3 (kept), corner slivers 2 (cut).
    ID2D1Geometry* parts[3] = {all.get(), box.get(), moved.get()};
    winrt::com_ptr<ID2D1GeometryGroup> group;
    if (FAILED(f->CreateGeometryGroup(D2D1_FILL_MODE_ALTERNATE, parts, 3, group.put()))) return nullptr;
    return group.as<ID2D1Geometry>();
}

// What an element draws with: its corner radii, and its outline (if it has an even one).
static bool ReadShape(const mux::DependencyObject& d, Radii& r, mux::DependencyProperty& brushDp, double& thick) {
    mux::CornerRadius cr{};
    mux::Thickness t{};
    brushDp = nullptr;
    if (auto x = d.try_as<muxc::Border>()) cr = x.CornerRadius(), t = x.BorderThickness(), brushDp = muxc::Border::BorderBrushProperty();
    else if (auto x = d.try_as<muxc::Grid>()) cr = x.CornerRadius(), t = x.BorderThickness(), brushDp = muxc::Grid::BorderBrushProperty();
    else if (auto x = d.try_as<muxc::ContentPresenter>()) cr = x.CornerRadius(), t = x.BorderThickness(), brushDp = muxc::ContentPresenter::BorderBrushProperty();
    else if (auto x = d.try_as<muxc::StackPanel>()) cr = x.CornerRadius(), t = x.BorderThickness(), brushDp = muxc::StackPanel::BorderBrushProperty();
    else return false;
    r = {(float)cr.TopLeft, (float)cr.TopRight, (float)cr.BottomRight, (float)cr.BottomLeft};
    bool even = t.Left == t.Top && t.Top == t.Right && t.Right == t.Bottom;
    if (!even) return false;  // (a one-sided line, e.g. a separator: leave it)
    thick = t.Left;
    return true;
}

static muxm::SolidColorBrush ClearBrush() {
    static thread_local muxm::SolidColorBrush b{nullptr};
    if (!b) b = muxm::SolidColorBrush(Color{0, 0, 0, 0});
    return b;
}

struct Smoothed {
    winrt::weak_ref<mux::FrameworkElement> el;
    winrt::event_token sized{};
    // Outline, redrawn along the smooth curve (Dia's own is made see-through, or the clip would cut its corners).
    mux::DependencyProperty brushDp{nullptr};
    wf::IInspectable savedBrush{nullptr};
    int64_t brushToken = 0;
    double thick = 0;
    Color stroke{};
    bool outline = false;
    comp::ShapeVisual shape{nullptr};
};
static thread_local std::unordered_map<void*, Smoothed> t_smoothed;  // by element identity
static thread_local std::set<void*> t_smoothSeen;  // elements already looked at (smoothed or not)

static void ApplySmoothNow(Smoothed& s) {
    auto fe = s.el.get();
    if (!fe) return;
    float w = (float)fe.ActualWidth(), h = (float)fe.ActualHeight();
    if (w < 2 || h < 2) return;
    Radii r;
    mux::DependencyProperty dp{nullptr};
    double thick = 0;
    if (!ReadShape(fe, r, dp, thick) || r.Max() <= 0) return;
    auto visual = ECP::GetElementVisual(fe);
    auto c = visual.Compositor();
    auto geo = SquirclePath(w, h, r);
    if (!geo) return;
    visual.Clip(c.CreateGeometricClip(PathGeometry(c, geo)));
    if (!s.outline) return;
    float t = (float)s.thick;
    auto line = SquirclePath(w, h, r, t / 2);
    if (!line) return;
    if (!s.shape) {
        s.shape = c.CreateShapeVisual();
        ECP::SetElementChildVisual(fe, s.shape);
    }
    s.shape.Size({w, h});
    s.shape.Shapes().Clear();
    auto sprite = c.CreateSpriteShape(PathGeometry(c, line));
    sprite.StrokeBrush(c.CreateColorBrush(s.stroke));
    sprite.StrokeThickness(t);
    s.shape.Shapes().Append(sprite);
}

// (Runs from WinUI events too: nothing may escape into Dia.)
static void ApplySmooth(Smoothed& s) {
    try {
        ApplySmoothNow(s);
    } catch (...) {
        static thread_local bool told = false;
        if (!told) told = true, Log("mac: smooth corners: a shape couldn't be applied");
    }
}

// Dia changed the outline's color (hover, focus, theme): take the new color, keep Dia's line hidden.
static void OnBrush(const mux::DependencyObject& d) try {
    auto it = t_smoothed.find(Identity(d));
    if (it == t_smoothed.end() || !it->second.outline) return;
    auto& s = it->second;
    auto v = d.GetValue(s.brushDp).try_as<muxm::SolidColorBrush>();
    if (!v || v == ClearBrush()) return;
    s.savedBrush = v;
    s.stroke = {(uint8_t)(v.Color().A * v.Opacity()), v.Color().R, v.Color().G, v.Color().B};
    d.SetValue(s.brushDp, ClearBrush());
    ApplySmooth(s);
} catch (...) {
}

static void Smooth(const mux::FrameworkElement& fe) {
    void* id = Identity(fe);
    if (t_smoothed.count(id)) return;
    t_smoothSeen.insert(id);
    Radii r;
    mux::DependencyProperty dp{nullptr};
    double thick = 0;
    if (!ReadShape(fe, r, dp, thick) || r.Max() <= 0) return;
    if (fe.Clip()) return;  // (Dia clips it itself)
    try {
        if (ECP::GetElementVisual(fe).Clip()) return;  // (already clipped: Dia's or another tweak's)
    } catch (...) {
        return;
    }
    Smoothed s;
    s.el = winrt::make_weak(fe);
    s.brushDp = dp;
    s.thick = thick;
    if (thick > 0) {
        auto v = fe.GetValue(dp).try_as<muxm::SolidColorBrush>();
        bool visible = v && v.Color().A * v.Opacity() > 8;
        bool childFree = !ECP::GetElementChildVisual(fe);
        if (visible && childFree) {
            s.outline = true;
            s.savedBrush = LocalValue(fe, dp);
            s.stroke = {(uint8_t)(v.Color().A * v.Opacity()), v.Color().R, v.Color().G, v.Color().B};
            fe.SetValue(dp, ClearBrush());
            s.brushToken = fe.RegisterPropertyChangedCallback(dp, [](mux::DependencyObject const& d, mux::DependencyProperty const&) { OnBrush(d); });
        } else if (visible) {
            return;  // (an outline we can't redraw: leave it round rather than cut its corners)
        }
    }
    auto& placed = t_smoothed[id] = s;
    ApplySmooth(placed);
    placed.sized = fe.SizeChanged([id](wf::IInspectable const&, auto&&) {
        if (auto it = t_smoothed.find(id); it != t_smoothed.end()) ApplySmooth(it->second);
    });
}

static void Unsmooth(Smoothed& s) {
    if (auto fe = s.el.get()) {
        try {
            fe.SizeChanged(s.sized);
            ECP::GetElementVisual(fe).Clip(nullptr);
            if (s.outline) {
                if (s.brushToken) fe.UnregisterPropertyChangedCallback(s.brushDp, s.brushToken);
                if (s.shape) ECP::SetElementChildVisual(fe, nullptr);
                PutBack(fe, s.brushDp, s.savedBrush);
            }
        } catch (...) {
        }
    }
}

// Every rounded thing in Dia (buttons, highlights, the address bar, boxes, cards, popups, menus): Dia's
// rounded borders and panels are found when they appear and given smooth corners. Circles and pills keep
// theirs (they have no straight edge to ease into), and big containers (the page) are left alone.
static void UpdateSmoothAll() {
    static thread_local unsigned long long lastRev = 0;
    auto rev = Engine_TreeRevision();
    if (rev == lastRev) return;
    lastRev = rev;
    int added = 0;
    std::vector<InstanceHandle> todo;
    Engine_ForEachNode([&](const NodeRef& n) {
        auto& t = n.type;
        auto ends = [&](const wchar_t* suf) {
            size_t l = wcslen(suf);
            return t.size() >= l && t.compare(t.size() - l, l, suf) == 0;
        };
        if (ends(L"Controls.Border") || ends(L"Controls.Grid") || ends(L"Controls.ContentPresenter") || ends(L"Controls.StackPanel"))
            todo.push_back(n.handle);
    });
    for (auto h : todo) {
        if (added > 400 || t_smoothed.size() > 3000) break;  // (spread over later passes)
        auto fe = Obj<mux::FrameworkElement>(h);
        if (!fe) continue;
        void* id = Identity(fe);
        if (t_smoothSeen.count(id)) continue;
        double w = fe.ActualWidth(), hh = fe.ActualHeight();
        if (w < 6 || hh < 6) continue;  // (not laid out yet: next pass)
        t_smoothSeen.insert(id);
        if (w * hh > 700.0 * 700.0) continue;
        if (fe.Name().size() >= 9 && std::wstring_view(fe.Name()).substr(0, 9) == L"diatweaks" && fe.Name() != L"diatweaksMacChatBubble") continue;
        Radii r;
        mux::DependencyProperty dp{nullptr};
        double thick = 0;
        if (!ReadShape(fe, r, dp, thick) || r.Max() < 3) continue;
        if (r.Max() >= (std::min)(w, hh) / 2 - 0.5) continue;  // (a circle or a pill)
        if (fe.Shadow()) continue;  // (floats with a shadow: a clip could cut it)
        Smooth(fe);
        added++;
    }
    if (t_smoothSeen.size() > 20000) t_smoothSeen.clear();  // (old elements are gone; re-check the live ones)
}

// ---------------------------------------------------------------- corner radii we change (put back when off)

struct Radius {
    winrt::weak_ref<mux::DependencyObject> el;
    mux::DependencyProperty dp{nullptr};
    wf::IInspectable saved{nullptr};
};
static thread_local std::vector<Radius> t_radii;

static mux::DependencyProperty RadiusDp(const mux::DependencyObject& d) {
    if (d.try_as<muxc::Border>()) return muxc::Border::CornerRadiusProperty();
    if (d.try_as<muxc::Control>()) return muxc::Control::CornerRadiusProperty();
    if (d.try_as<muxc::Grid>()) return muxc::Grid::CornerRadiusProperty();
    if (d.try_as<muxc::StackPanel>()) return muxc::StackPanel::CornerRadiusProperty();
    if (d.try_as<muxc::ContentPresenter>()) return muxc::ContentPresenter::CornerRadiusProperty();
    return nullptr;
}

static void SetRadius(const mux::DependencyObject& d, double r) {
    auto dp = RadiusDp(d);
    if (!dp) return;
    bool known = false;
    for (auto& x : t_radii)
        if (x.el.get() == d) known = true;
    if (!known) t_radii.push_back({winrt::make_weak(d), dp, LocalValue(d, dp)});
    auto cur = winrt::unbox_value_or<mux::CornerRadius>(d.GetValue(dp), mux::CornerRadius{});
    if (std::abs(cur.TopLeft - r) > 0.1 || std::abs(cur.BottomRight - r) > 0.1) d.SetValue(dp, box_value(mux::CornerRadius{r, r, r, r}));
}

static void RestoreRadii() {
    for (auto& x : t_radii)
        if (auto d = x.el.get()) {
            try {
                PutBack(d, x.dp, x.saved);
            } catch (...) {
            }
        }
    t_radii.clear();
}

// ---------------------------------------------------------------- send buttons: round, like on the Mac

static void UpdateSendButtons() {
    for (auto h : Nodes(L"SubmitButton")) {
        auto b = Obj<mux::FrameworkElement>(h);
        if (!b || b.ActualHeight() < 8) continue;
        double r = b.ActualHeight() / 2;
        SetRadius(b, r);
        // Its own background square inside (if Dia draws one) rounds the same.
        FindIn(b, [&](const mux::DependencyObject& d) {
            auto fe = d.try_as<mux::FrameworkElement>();
            if (fe && fe != b && RadiusDp(d) && fe.ActualWidth() >= 0.8 * b.ActualWidth() && fe.ActualHeight() >= 0.8 * b.ActualHeight())
                SetRadius(d, fe.ActualHeight() / 2);
            return false;
        });
    }
}

// ---------------------------------------------------------------- popups (tab search, downloads, tab previews, media)

struct StyledPopup {
    winrt::weak_ref<muxc::Primitives::Popup> popup;
    winrt::weak_ref<mux::FrameworkElement> surface;
    wf::IInspectable savedBg{nullptr};
    winrt::weak_ref<muxc::Border> innerBg;
    wf::IInspectable savedInnerBg{nullptr};
    bool backdrop = false;
    std::vector<std::pair<winrt::weak_ref<muxc::Border>, int64_t>> watched;  // (text box borders kept flat)
    comp::Visual windowRoot{nullptr};  // a windowed popup's top visual, clipped to the smooth corners
    float cutX = -1, cutY = -1, cutW = -1, cutH = -1;
    std::wstring kind;
    bool visited = false;  // open in this pass (a closed popup's window may be new when it opens again)
};
static thread_local std::vector<StyledPopup> t_popups;
static const double kPopupRadius = 14;

static std::wstring TextOf(const mux::DependencyObject& root) {
    std::wstring all;
    FindIn(root, [&](const mux::DependencyObject& d) {
        if (auto tb = d.try_as<muxc::TextBlock>()) all += std::wstring(tb.Text()) + L"|";
        else if (auto tx = d.try_as<muxc::TextBox>()) all += std::wstring(tx.PlaceholderText()) + L"|";
        return all.size() > 600;
    });
    return all;
}

static bool Has(const std::wstring& hay, const wchar_t* needle) {
    std::wstring a = hay, b = needle;
    for (auto& c : a) c = towlower(c);
    for (auto& c : b) c = towlower(c);
    return a.find(b) != std::wstring::npos;
}

// The popup's shape: Dia's own cards are a Border named "Card" (tab search, tab previews; their frosted
// background is inside them); otherwise the outermost rounded element about as big as the popup
// (FlyoutPresenter, MenuFlyoutPresenter).
static mux::FrameworkElement PopupSurface(const mux::FrameworkElement& child) {
    if (auto card = Named(child, L"Card")) return card;
    double w = child.ActualWidth(), h = child.ActualHeight();
    return FindIn(child, [&](const mux::DependencyObject& d) {
               auto fe = d.try_as<mux::FrameworkElement>();
               if (!fe || fe.ActualWidth() < 40 || fe.ActualWidth() < 0.85 * w || fe.ActualHeight() < 0.85 * h) return false;
               mux::CornerRadius cr{};
               if (auto x = d.try_as<muxc::Border>()) cr = x.CornerRadius();
               else if (auto x = d.try_as<muxc::Control>()) cr = x.CornerRadius();
               else if (auto x = d.try_as<muxc::Grid>()) cr = x.CornerRadius();
               return cr.TopLeft > 0;
           })
        .try_as<mux::FrameworkElement>();
}

// Text boxes in a popup (the tab search box): no Windows underline or border, rounder.
static void FlattenTextBoxes(StyledPopup& sp, const mux::FrameworkElement& child) {
    FindIn(child, [&](const mux::DependencyObject& d) {
        auto tb = d.try_as<muxc::TextBox>();
        if (!tb) return false;
        SetRadius(tb, 10);
        auto border = FindIn(tb, [](const mux::DependencyObject& x) {
                          auto b = x.try_as<muxc::Border>();
                          return b && b.Name() == L"BorderElement";
                      }).try_as<muxc::Border>();
        if (border) {
            SetRadius(border, 10);
            auto flat = [](muxc::Border const& b) {
                if (b.BorderThickness().Bottom != 0 || b.BorderThickness().Top != 0) b.BorderThickness({0, 0, 0, 0});
            };
            flat(border);
            // Focus puts Windows' underline back (a visual state): flatten it again before it's drawn.
            auto tok = border.RegisterPropertyChangedCallback(muxc::Border::BorderThicknessProperty(),
                                                              [flat](mux::DependencyObject const& x, mux::DependencyProperty const&) {
                                                                  try {
                                                                      if (auto b = x.try_as<muxc::Border>(); b && MacOn(L"macControls")) flat(b);
                                                                  } catch (...) {
                                                                  }
                                                              });
            sp.watched.push_back({winrt::make_weak(border), tok});
        }
        return false;
    });
}

static void ForgetWindowCut(StyledPopup& sp);

static void Unstyle(StyledPopup& sp) {
    try {
        if (auto s = sp.surface.get(); s && sp.backdrop) {
            if (auto b = s.try_as<muxc::Border>()) b.Background(sp.savedBg.try_as<muxm::Brush>());
            else if (auto c = s.try_as<muxc::Control>()) c.Background(sp.savedBg.try_as<muxm::Brush>());
            else if (auto p = s.try_as<muxc::Panel>()) p.Background(sp.savedBg.try_as<muxm::Brush>());
        }
        if (auto b = sp.innerBg.get()) b.Background(sp.savedInnerBg.try_as<muxm::Brush>());
        for (auto& [w, tok] : sp.watched)
            if (auto b = w.get()) b.UnregisterPropertyChangedCallback(muxc::Border::BorderThicknessProperty(), tok);
    } catch (...) {
    }
    ForgetWindowCut(sp);
}

static muxm::Brush SurfaceBrush(const mux::FrameworkElement& s) {
    if (auto b = s.try_as<muxc::Border>()) return b.Background();
    if (auto c = s.try_as<muxc::Control>()) return c.Background();
    if (auto p = s.try_as<muxc::Panel>()) return p.Background();
    return nullptr;
}
static void SetSurfaceBrush(const mux::FrameworkElement& s, const muxm::Brush& br) {
    if (auto b = s.try_as<muxc::Border>()) b.Background(br);
    else if (auto c = s.try_as<muxc::Control>()) c.Background(br);
    else if (auto p = s.try_as<muxc::Panel>()) p.Background(br);
}

// Blur what's behind the popup (the downloads list): Windows' acrylic behind a see-through background.
static void BlurBehind(StyledPopup& sp, const muxc::Primitives::Popup& popup, const mux::FrameworkElement& surface) {
    auto old = SurfaceBrush(surface);
    Color c{};
    if (auto sc = old.try_as<muxm::SolidColorBrush>()) c = sc.Color();
    else if (auto ac = old.try_as<muxm::AcrylicBrush>()) c = ac.TintColor();  // (Dia's: acrylic, but over the web page
    else return;                                                               //  it has nothing it can blur)
    sp.savedBg = old;
    sp.backdrop = true;
    // The same brush sits on the presenter's inner border too: make that see-through as well.
    FindIn(surface, [&](const mux::DependencyObject& d) {
        auto b = d.try_as<muxc::Border>();
        if (b && b != surface && b.Background().try_as<muxm::AcrylicBrush>()) {
            if (!sp.innerBg.get()) sp.innerBg = winrt::make_weak(b), sp.savedInnerBg = b.Background();
            b.Background(muxm::SolidColorBrush(Color{0, 0, 0, 0}));
        }
        return false;
    });
    // A popup inside Dia's window sits over the page's own window, which no XAML blur can reach: from the
    // next opening on it gets a window of its own, where Windows' acrylic blurs whatever is behind it.
    try {
        if (popup.ShouldConstrainToRootBounds()) popup.ShouldConstrainToRootBounds(false);
    } catch (...) {
    }
    try {
        if (!popup.ShouldConstrainToRootBounds()) {  // its own window: the system's acrylic behind it
            popup.SystemBackdrop(muxm::DesktopAcrylicBackdrop());
            SetSurfaceBrush(surface, muxm::SolidColorBrush(winrt::Windows::UI::Color{0xA8, c.R, c.G, c.B}));
            return;
        }
    } catch (...) {
    }
    muxm::AcrylicBrush acrylic;  // inside the window: in-app acrylic
    acrylic.TintColor(winrt::Windows::UI::Color{0xFF, c.R, c.G, c.B});
    acrylic.TintOpacity(0.55);
    acrylic.TintLuminosityOpacity(0.85);
    acrylic.FallbackColor(c);
    SetSurfaceBrush(surface, acrylic);
}

// A popup in a window of its own (menus, the tab search, downloads): Windows paints a frosted backdrop
// behind its whole window with its own (smaller, plain) corners, so trimming only the popup's surface
// would leave that backdrop showing at the corners. Clip the window's top visual the same way instead.
// If the top visual can't be reached, the surface keeps Windows' corner size so nothing shows behind it.
static void ForgetWindowCut(StyledPopup& sp) {
    try {
        if (sp.windowRoot) sp.windowRoot.Clip(nullptr);
    } catch (...) {
    }
    sp.windowRoot = nullptr;
    sp.cutX = sp.cutY = sp.cutW = sp.cutH = -1;
}

static void CutWindowCorners(StyledPopup& sp, const mux::FrameworkElement& child, const mux::FrameworkElement& surface) {
    if (!MacOn(L"macSmoothCorners")) return ForgetWindowCut(sp);
    if (!sp.windowRoot) {
        comp::Visual top{nullptr};
        try {
            for (comp::Visual v = ECP::GetElementVisual(child); v; v = v.Parent()) top = v;
        } catch (...) {
        }
        if (!top || top == ECP::GetElementVisual(child)) {
            static thread_local bool told = false;
            if (!told) told = true, Log("mac: popup windows: top visual not reachable; using Windows' corner size");
            SetRadius(surface, 8);
            return;
        }
        sp.windowRoot = top;
    }
    Radii r;
    mux::DependencyProperty dp{nullptr};
    double thick = 0;
    if (!ReadShape(surface, r, dp, thick) || r.Max() <= 0) return;
    // Where the surface is in the popup window: inside the popup's content, plus where the content sits
    // in the window (its visuals' offsets up to the top).
    auto at = surface.TransformToVisual(child).TransformPoint({0, 0});
    try {
        auto top = sp.windowRoot;
        for (comp::Visual v = ECP::GetElementVisual(child); v && v != top; v = v.Parent()) {
            auto o = v.Offset();
            at.X += o.x, at.Y += o.y;
        }
    } catch (...) {
    }
    float x = (float)at.X, y = (float)at.Y, w = (float)surface.ActualWidth(), h = (float)surface.ActualHeight();
    if (x == sp.cutX && y == sp.cutY && w == sp.cutW && h == sp.cutH) return;  // (unchanged since last time)
    auto geo = CornerCut(x, y, w, h, r);
    if (!geo) return;
    auto c = sp.windowRoot.Compositor();
    sp.windowRoot.Clip(c.CreateGeometricClip(PathGeometry(c, geo)));
    sp.cutX = x, sp.cutY = y, sp.cutW = w, sp.cutH = h;
}

// Tab previews the Mac way: the title in semibold, the address quieter and smaller, and the buttons as
// soft filled rounded squares instead of bare icons.
static void MacPreview(const mux::FrameworkElement& child) {
    bool dark = child.ActualTheme() == mux::ElementTheme::Dark;
    if (auto rows = Named(child, L"ContentRows")) {
        int n = 0;
        FindIn(rows, [&](const mux::DependencyObject& d) {
            auto tb = d.try_as<muxc::TextBlock>();
            if (!tb || tb.Text().empty()) return false;
            if (n == 0) tb.FontWeight(winrt::Windows::UI::Text::FontWeight{600});
            else if (n == 1) tb.Opacity(0.6), tb.FontSize((std::max)(11.0, tb.FontSize() - 1));
            return ++n >= 2;
        });
    }
    if (auto row = Named(child, L"ActionsRow"))
        FindIn(row, [&](const mux::DependencyObject& d) {
            if (auto b = d.try_as<muxc::Button>()) {
                SetRadius(b, 8);
                b.Background(Solid(dark ? 0x17FFFFFF : 0x0F000000));
            }
            return false;
        });
}

// ---------------------------------------------------------------- downloads in the sidebar
// A downloads button in the sidebar header, just left of the tab search button. It opens Dia's own
// downloads list under it; Dia's toolbar button is hidden meanwhile.

// Our sidebar buttons (downloads, chat) live in a small tray: in the sidebar header just left of tab
// search, or with "buttons at the bottom" in a bar at the bottom of the sidebar, where Dia's own tab
// search button moves too. They look exactly like Dia's tab search button (its own template).

struct HiddenEl {
    winrt::weak_ref<mux::FrameworkElement> el;
    wf::IInspectable vis{nullptr}, maxW{nullptr}, op{nullptr}, hit{nullptr};
};
static thread_local std::vector<HiddenEl> t_hidden;  // Dia's toolbar downloads / chat, while ours stand in

static void HideEl(const mux::FrameworkElement& el, bool collapse) {
    bool known = false;
    for (auto& x : t_hidden)
        if (x.el.get() == el) known = true;
    if (!known)
        t_hidden.push_back({winrt::make_weak(el), LocalValue(el, mux::UIElement::VisibilityProperty()),
                            LocalValue(el, mux::FrameworkElement::MaxWidthProperty()), LocalValue(el, mux::UIElement::OpacityProperty()),
                            LocalValue(el, mux::UIElement::IsHitTestVisibleProperty())});
    if (collapse) {
        if (el.Visibility() != mux::Visibility::Collapsed) el.Visibility(mux::Visibility::Collapsed);
    } else {  // (still "shown", so Dia's button can be invoked; just takes no room and can't be seen)
        if (el.MaxWidth() != 0) el.MaxWidth(0);
        if (el.Opacity() != 0) el.Opacity(0);
        if (el.IsHitTestVisible()) el.IsHitTestVisible(false);
    }
}

static void UnhideAll(const std::function<bool(const mux::FrameworkElement&)>& which) {
    for (auto it = t_hidden.begin(); it != t_hidden.end();) {
        auto e = it->el.get();
        if (e && !which(e)) {
            ++it;
            continue;
        }
        if (e) {
            try {
                PutBack(e, mux::UIElement::VisibilityProperty(), it->vis);
                PutBack(e, mux::FrameworkElement::MaxWidthProperty(), it->maxW);
                PutBack(e, mux::UIElement::OpacityProperty(), it->op);
                PutBack(e, mux::UIElement::IsHitTestVisibleProperty(), it->hit);
            } catch (...) {
            }
        }
        it = t_hidden.erase(it);
    }
}

static muxc::Button DiaButtonIn(const wchar_t* hostName, const wchar_t* buttonName, const mux::XamlRoot& root) {
    muxc::Button any{nullptr};
    for (auto h : Nodes(hostName)) {
        auto host = Obj<mux::FrameworkElement>(h);
        if (!host || !host.IsLoaded()) continue;
        auto b = FindIn(host, [buttonName](const mux::DependencyObject& d) {
                     auto x = d.try_as<muxc::Button>();
                     return x && (!buttonName || x.Name() == buttonName);
                 }).try_as<muxc::Button>();
        if (!b) continue;
        if (root && host.XamlRoot() == root) return b;
        if (!any) any = b;
    }
    return any;
}

// The list opens from our button: below it in the header, above it at the bottom of the sidebar.
static void ShowDownloadsAt(const muxc::Primitives::FlyoutBase& f, const muxc::Button& from) {
    muxc::Primitives::FlyoutShowOptions opts;
    opts.Placement(MacOn(L"macSidebarButtonsBottom") ? muxc::Primitives::FlyoutPlacementMode::TopEdgeAlignedLeft
                                                     : muxc::Primitives::FlyoutPlacementMode::BottomEdgeAlignedLeft);
    f.ShowAt(from, opts);
}

// Our sidebar Downloads button in this window (laid out and showing), if there is one.
static muxc::Button OurDownloadsButton(const mux::XamlRoot& root) {
    if (!MacOn(L"macDownloadsInSidebar")) return nullptr;
    for (auto h : Nodes(L"diatweaksMacDownloads"))
        if (auto b = Obj<muxc::Button>(h); b && (!root || b.XamlRoot() == root) && b.ActualWidth() > 0 && Shown(b)) return b;
    return nullptr;
}

static void OpenDownloads(const muxc::Button& from) {
    auto dia = DiaButtonIn(L"DownloadsHost", nullptr, from.XamlRoot());
    if (!dia) return;
    if (auto f = dia.Flyout()) {
        ShowDownloadsAt(f, from);
    } else {
        winrt::Microsoft::UI::Xaml::Automation::Peers::ButtonAutomationPeer(dia).Invoke();  // (Dia opens it itself)
    }
}

static void OpenChat(const muxc::Button& from) {
    if (auto dia = DiaButtonIn(L"ChatButtonHost", L"ChatButton", from.XamlRoot()))
        winrt::Microsoft::UI::Xaml::Automation::Peers::ButtonAutomationPeer(dia).Invoke();  // (Dia's chat panel opens or closes)
}

// A button made like Dia's tab search button: same template (so the same hover square, and no box
// when idle), same size, with a small outline icon like the sidebar's others.
static muxc::Button SidebarButton(const muxc::Button& like, const wchar_t* glyph, const wchar_t* name, const wchar_t* tip) {
    muxc::Button b;
    b.Name(name);
    if (like) {
        if (auto t = like.Template()) b.Template(t);
        if (auto st = like.Style()) b.Style(st);
        b.Background(like.Background());
        b.BorderBrush(like.BorderBrush());
        b.BorderThickness(like.BorderThickness());
        b.Padding(like.Padding());
        b.CornerRadius(like.CornerRadius());
        b.Foreground(like.Foreground());
    } else {
        if (auto t = BareTemplate()) b.Template(t);
    }
    b.Width(like && like.ActualWidth() > 0 ? like.ActualWidth() : 32);
    b.Height(like && like.ActualHeight() > 0 ? like.ActualHeight() : 44);
    b.MinWidth(0);
    muxc::FontIcon icon;
    icon.Glyph(glyph);
    icon.FontSize(13);  // (the size of the sidebar's other icons)
    b.Content(icon);
    winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(b, tip);
    muxc::ToolTipService::SetToolTip(b, box_value(tip));
    return b;
}

static void HookDownloadsOpening(const muxc::Primitives::FlyoutBase& f);

struct Tray {
    winrt::weak_ref<muxc::Grid> header;
    winrt::weak_ref<muxc::StackPanel> tray;
    winrt::weak_ref<muxc::Grid> bar;            // bottom mode: the bar at the bottom of the sidebar
    winrt::weak_ref<mux::FrameworkElement> tabSearch;  // Dia's OverflowButtonHost, moved into the bar
    uint32_t tabSearchAt = 0;
    std::wstring layout;  // which buttons and where, to notice a settings change
};
static thread_local std::vector<Tray> t_trays;

static void TearDown(Tray& t) {
    try {
        if (auto ts = t.tabSearch.get()) {  // Dia's tab search button back where it was
            RemoveFromParent(ts);
            if (auto h = t.header.get()) h.Children().InsertAt((std::min)(t.tabSearchAt, h.Children().Size()), ts);
        }
        if (auto tr = t.tray.get()) RemoveFromParent(tr);
        if (auto b = t.bar.get()) RemoveFromParent(b);
    } catch (...) {
    }
}

static void UpdateSidebarButtons() {
    bool dl = MacOn(L"macDownloadsInSidebar"), chat = MacOn(L"macChatInSidebar"), bottom = MacOn(L"macSidebarButtonsBottom");
    std::wstring layout = (dl ? L"d" : L"") + std::wstring(chat ? L"c" : L"") + (bottom ? L"b" : L"");
    if (!dl) UnhideAll([](const mux::FrameworkElement& e) { return e.Name() == L"DownloadsHost"; });
    if (!chat) UnhideAll([](const mux::FrameworkElement& e) { return e.Name() == L"ChatButtonHost"; });
    for (auto it = t_trays.begin(); it != t_trays.end();) {
        if (!it->header.get() || it->layout != layout || !it->tray.get()) {
            TearDown(*it);
            it = t_trays.erase(it);
        } else
            ++it;
    }
    if (!dl && !chat && !bottom) return;
    for (auto h : Nodes(L"WindowDragHeader")) {
        auto header = Obj<muxc::Grid>(h);
        if (!header || !header.XamlRoot()) continue;
        bool have = false;
        for (auto& t : t_trays)
            if (t.header.get() == header) have = true;
        if (have) continue;
        auto tsHost = Named(header, L"OverflowButtonHost");
        auto like = Named(header, L"OverflowButton").try_as<muxc::Button>();
        Tray t;
        t.header = winrt::make_weak(header);
        t.layout = layout;
        muxc::StackPanel tray;
        tray.Name(L"diatweaksMacTray");
        tray.Orientation(muxc::Orientation::Horizontal);
        if (chat) {
            auto b = SidebarButton(like, L"\xE8BD", L"diatweaksMacChat", L"Chat");  // (Message)
            b.Click([](wf::IInspectable const& sender, auto&&) {
                try {
                    if (auto me = sender.try_as<muxc::Button>()) OpenChat(me);
                } catch (...) {
                }
            });
            tray.Children().Append(b);
        }
        if (dl) {
            auto b = SidebarButton(like, L"\xE896", L"diatweaksMacDownloads", L"Downloads");  // (Download)
            b.Click([](wf::IInspectable const& sender, auto&&) {
                try {
                    if (auto me = sender.try_as<muxc::Button>()) OpenDownloads(me);
                } catch (...) {
                }
            });
            tray.Children().Append(b);
        }
        try {
            if (bottom) {
                // A bar along the bottom of the sidebar (the last row of Dia's sidebar grid, otherwise
                // only used by its space switcher): Chat and Downloads at its left end, tab search at its right.
                auto paging = muxm::VisualTreeHelper::GetParent(header).try_as<muxc::Grid>();
                if (!paging) continue;
                muxc::Grid bar;
                bar.Name(L"diatweaksMacBottomBar");
                bar.Height(like && like.ActualHeight() > 0 ? like.ActualHeight() : 44);
                bar.Padding({8, 0, 8, 4});
                bar.VerticalAlignment(mux::VerticalAlignment::Bottom);
                int rows = (int)paging.RowDefinitions().Size();
                muxc::Grid::SetRow(bar, rows > 0 ? rows - 1 : 0);
                muxc::StackPanel right;
                right.Name(L"diatweaksMacTrayRight");
                right.Orientation(muxc::Orientation::Horizontal);
                right.HorizontalAlignment(mux::HorizontalAlignment::Right);
                right.VerticalAlignment(mux::VerticalAlignment::Center);
                if (tsHost) {
                    uint32_t at = 0;
                    if (header.Children().IndexOf(tsHost, at)) {
                        header.Children().RemoveAt(at);
                        t.tabSearch = winrt::make_weak(tsHost);
                        t.tabSearchAt = at;
                        right.Children().Append(tsHost);
                    }
                }
                tray.HorizontalAlignment(mux::HorizontalAlignment::Left);
                tray.VerticalAlignment(mux::VerticalAlignment::Center);
                bar.Children().Append(tray);
                bar.Children().Append(right);
                paging.Children().Append(bar);
                t.bar = winrt::make_weak(bar);
            } else {
                muxc::Grid::SetColumn(tray, header.ColumnDefinitions().Size() > 2 ? 1 : 0);
                tray.HorizontalAlignment(mux::HorizontalAlignment::Right);
                tray.VerticalAlignment(mux::VerticalAlignment::Top);
                header.Children().Append(tray);
            }
        } catch (winrt::hresult_error const& e) {
            Log("mac: sidebar buttons couldn't be placed (0x%08lx)", (unsigned long)e.code());
            TearDown(t);
            continue;
        }
        t.tray = winrt::make_weak(tray);
        t_trays.push_back(t);
        Log("mac: sidebar buttons placed (%s)", bottom ? "bottom" : "header");
    }
    // Dia's own toolbar buttons step aside while ours stand in.
    if (dl)
        for (auto h : Nodes(L"DownloadsHost"))
            if (auto host = Obj<mux::FrameworkElement>(h)) {
                auto b = FindIn(host, [](const mux::DependencyObject& d) { return (bool)d.try_as<muxc::Button>(); }).try_as<muxc::Button>();
                if (b) HideEl(host, (bool)b.Flyout());  // (no flyout: Dia opens the list itself, so keep its button "shown")
                if (b && b.Flyout()) HookDownloadsOpening(b.Flyout());  // (Dia's own opening moves to ours)
            }
    if (chat)
        for (auto h : Nodes(L"ChatButtonHost"))
            if (auto host = Obj<mux::FrameworkElement>(h)) HideEl(host, false);
}

// ---------------------------------------------------------------- our own address row in the sidebar
// A row under the sidebar header: back, forward, reload, and a pill with the page's name. Clicking the
// pill opens Dia's own command bar (as Ctrl+L does), floating in the middle of the window, where the
// address can be edited, searched on Google or asked of Dia. Nothing of Dia's is moved: its buttons are
// pressed for us through accessibility, so its own toolbar keeps working (or can be hidden).

struct AddressRow {
    winrt::weak_ref<muxc::Grid> header, paging;
    winrt::weak_ref<muxc::Grid> row;
    winrt::weak_ref<muxc::TextBlock> label;
    winrt::weak_ref<muxc::Border> pill;
    winrt::weak_ref<muxc::Button> back, fwd;
    wf::IInspectable headerHeight{nullptr};
    bool addedRows = false;
    bool changedPagingRow = false;
    mux::GridLength pagingRow{};
};
static thread_local std::vector<AddressRow> t_addr;

static void PressDia(const wchar_t* name, const mux::XamlRoot& root) {
    // Dia's button for the page this window shows: the one laid out (the others belong to hidden tabs).
    muxc::Button pick{nullptr};
    for (auto h : Nodes(name)) {
        auto b = Obj<muxc::Button>(h);
        if (!b || b.XamlRoot() != root || b.ActualWidth() <= 0) continue;
        pick = b;
        if (Shown(b)) break;
    }
    if (pick && pick.IsEnabled()) winrt::Microsoft::UI::Xaml::Automation::Peers::ButtonAutomationPeer(pick).Invoke();
}

static void OpenAddress() {  // Dia's own Ctrl+L
    INPUT in[4] = {};
    for (auto& i : in) i.type = INPUT_KEYBOARD;
    in[0].ki.wVk = VK_CONTROL;
    in[1].ki.wVk = 'L';
    in[2].ki.wVk = 'L';
    in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].ki.wVk = VK_CONTROL;
    in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, in, sizeof(INPUT));
}

// The page's name as Dia shows it in its address field (falls back to the window's title).
static std::wstring PageName(const mux::XamlRoot& root, HWND top) {
    for (auto h : Nodes(L"AssistantBarHost")) {
        auto host = Obj<mux::FrameworkElement>(h);
        if (!host || host.XamlRoot() != root || host.ActualWidth() <= 0 || !Shown(host)) continue;
        std::wstring t;
        FindIn(host, [&](const mux::DependencyObject& d) {
            if (auto tb = d.try_as<muxc::TextBlock>(); tb && !tb.Text().empty() && tb.ActualWidth() > 0) t = tb.Text();
            return !t.empty();
        });
        if (!t.empty()) return t;
    }
    wchar_t buf[512] = {};
    if (top) GetWindowTextW(top, buf, 512);
    std::wstring t = buf;
    for (auto suffix : {L" - Dia", L" — Dia"})
        if (t.size() > wcslen(suffix) && t.compare(t.size() - wcslen(suffix), wcslen(suffix), suffix) == 0) t.resize(t.size() - wcslen(suffix));
    return t.empty() ? L"Search or enter address" : t;
}

static void RemoveAddressRow(AddressRow& a) {
    try {
        if (auto r = a.row.get()) RemoveFromParent(r);
        if (auto h = a.header.get()) {
            if (a.addedRows) h.RowDefinitions().Clear();
            PutBack(h, mux::FrameworkElement::HeightProperty(), a.headerHeight);
        }
        if (auto p = a.paging.get(); p && a.changedPagingRow && p.RowDefinitions().Size() > 0) p.RowDefinitions().GetAt(0).Height(a.pagingRow);
    } catch (...) {
    }
}

static void UpdateAddressRows() {
    bool on = MacOn(L"macSidebarAddress") && !Engine_TweakOn(L"arcUrlBar");  // (the old moved-in bar wins if it's on)
    std::erase_if(t_addr, [](AddressRow& a) {
        bool gone = !a.header.get() || !a.row.get();
        if (gone) RemoveAddressRow(a);
        return gone;
    });
    if (!on) {
        for (auto& a : t_addr) RemoveAddressRow(a);
        t_addr.clear();
        return;
    }
    for (auto h : Nodes(L"WindowDragHeader")) {
        auto header = Obj<muxc::Grid>(h);
        if (!header || !header.XamlRoot() || header.ActualHeight() <= 0) continue;
        AddressRow* known = nullptr;
        for (auto& a : t_addr)
            if (a.header.get() == header) known = &a;
        if (!known) {
            auto paging = muxm::VisualTreeHelper::GetParent(header).try_as<muxc::Grid>();
            if (!paging) continue;
            AddressRow a;
            a.header = winrt::make_weak(header);
            a.paging = winrt::make_weak(paging);
            a.headerHeight = LocalValue(header, mux::FrameworkElement::HeightProperty());
            double top = header.ActualHeight();
            try {
                // The header gets a second row (its own first row keeps its height); it and the sidebar's
                // first row size to fit, so the tabs below move down by the address row.
                if (header.RowDefinitions().Size() == 0) {
                    muxc::RowDefinition r0, r1;
                    r0.Height({top, mux::GridUnitType::Pixel});
                    r1.Height(mux::GridLengthHelper::Auto());
                    header.RowDefinitions().Append(r0);
                    header.RowDefinitions().Append(r1);
                    a.addedRows = true;
                } else {
                    muxc::RowDefinition r1;
                    r1.Height(mux::GridLengthHelper::Auto());
                    header.RowDefinitions().Append(r1);
                }
                header.Height(std::numeric_limits<double>::quiet_NaN());
                if (paging.RowDefinitions().Size() > 0) {
                    auto r0 = paging.RowDefinitions().GetAt(0);
                    if (r0.Height().GridUnitType != mux::GridUnitType::Auto) {
                        a.pagingRow = r0.Height();
                        a.changedPagingRow = true;
                        r0.Height(mux::GridLengthHelper::Auto());
                    }
                }
                auto like = Named(header, L"OverflowButton").try_as<muxc::Button>();
                muxc::Grid row;
                row.Name(L"diatweaksMacAddressRow");
                row.Margin({8, 0, 8, 8});
                row.ColumnSpacing(2);
                muxc::ColumnDefinition c0, c1, c2, c3;
                c0.Width(mux::GridLengthHelper::Auto());
                c1.Width(mux::GridLengthHelper::Auto());
                c2.Width(mux::GridLengthHelper::Auto());
                c3.Width({1, mux::GridUnitType::Star});
                for (auto& c : {c0, c1, c2, c3}) row.ColumnDefinitions().Append(c);
                muxc::Grid::SetRow(row, (int)header.RowDefinitions().Size() - 1);
                muxc::Grid::SetColumnSpan(row, (std::max)(1, (int)header.ColumnDefinitions().Size()));
                const wchar_t* glyphs[3] = {L"\xE76B", L"\xE76C", L"\xE72C"};  // (chevrons like the toolbar's, reload)
                const wchar_t* names[3] = {L"BackButton", L"ForwardButton", L"ReloadButton"};
                const wchar_t* tips[3] = {L"Back", L"Forward", L"Reload"};
                for (int i = 0; i < 3; i++) {
                    auto b = SidebarButton(like, glyphs[i], L"diatweaksMacNav", tips[i]);
                    b.Width(28);
                    b.Height(32);
                    muxc::Grid::SetColumn(b, i);
                    std::wstring dia = names[i];
                    b.Click([dia](wf::IInspectable const& sender, auto&&) {
                        try {
                            if (auto me = sender.try_as<mux::FrameworkElement>()) PressDia(dia.c_str(), me.XamlRoot());
                        } catch (...) {
                        }
                    });
                    row.Children().Append(b);
                    if (i == 0) a.back = winrt::make_weak(b);
                    if (i == 1) a.fwd = winrt::make_weak(b);
                }
                // The pill: a soft rounded field with the page's name; click to type an address or search.
                bool dark = header.ActualTheme() == mux::ElementTheme::Dark;
                muxc::Border pill;
                pill.Name(L"diatweaksMacAddressPill");
                pill.Height(32);
                pill.Margin({4, 0, 0, 0});
                pill.CornerRadius({10, 10, 10, 10});
                pill.Background(Solid(dark ? 0x14FFFFFF : 0x0D000000));
                pill.Padding({10, 0, 10, 0});
                muxc::TextBlock label;
                label.VerticalAlignment(mux::VerticalAlignment::Center);
                label.TextTrimming(mux::TextTrimming::CharacterEllipsis);
                label.FontSize(13);
                label.Opacity(0.85);
                label.Text(PageName(header.XamlRoot(), TopOf(header)));
                if (like) label.Foreground(like.Foreground());
                pill.Child(label);
                muxc::Grid::SetColumn(pill, 3);
                pill.PointerEntered([dark](wf::IInspectable const& s, auto&&) {
                    if (auto p = s.try_as<muxc::Border>()) p.Background(Solid(dark ? 0x22FFFFFF : 0x17000000));
                });
                pill.PointerExited([dark](wf::IInspectable const& s, auto&&) {
                    if (auto p = s.try_as<muxc::Border>()) p.Background(Solid(dark ? 0x14FFFFFF : 0x0D000000));
                });
                pill.PointerPressed([](auto&&, mux::Input::PointerRoutedEventArgs const& e) { e.Handled(true); });  // (no window drag)
                pill.Tapped([](auto&&, auto&&) {
                    try {
                        OpenAddress();
                    } catch (...) {
                    }
                });
                winrt::Microsoft::UI::Xaml::Automation::AutomationProperties::SetName(pill, L"Address");
                row.Children().Append(pill);
                header.Children().Append(row);
                a.row = winrt::make_weak(row);
                a.label = winrt::make_weak(label);
                a.pill = winrt::make_weak(pill);
            } catch (winrt::hresult_error const& e) {
                Log("mac: address row couldn't be added (0x%08lx)", (unsigned long)e.code());
                RemoveAddressRow(a);
                continue;
            }
            t_addr.push_back(a);
            Log("mac: address row added to a sidebar header");
            known = &t_addr.back();
        }
        // Keep the name and the back / forward state in step with the page.
        if (auto label = known->label.get()) {
            auto name = PageName(header.XamlRoot(), TopOf(header));
            if (std::wstring(label.Text()) != name) label.Text(name);
        }
        auto enabledLike = [&](const wchar_t* dia, const winrt::weak_ref<muxc::Button>& ours) {
            auto b = ours.get();
            if (!b) return;
            bool en = true;
            for (auto hh : Nodes(dia))
                if (auto d = Obj<muxc::Button>(hh); d && d.XamlRoot() == header.XamlRoot() && d.ActualWidth() > 0 && Shown(d)) {
                    en = d.IsEnabled();
                    break;
                }
            if (b.IsEnabled() != en) b.IsEnabled(en);
        };
        enabledLike(L"BackButton", known->back);
        enabledLike(L"ForwardButton", known->fwd);
    }
}

// ---------------------------------------------------------------- theme (Settings > macOS Look > Theme)
static std::vector<mux::XamlRoot> OurRoots();
// Theme colors laid over Dia's own gradient tint, light / dark / auto, and a fine grain that breaks up
// the steps (banding) an 8-bit display shows in Dia's soft gradients.

static std::vector<uint32_t> ThemeColors() {
    std::vector<uint32_t> out;
    std::wstring v = Engine_TweakValue(L"macThemeColors");
    size_t i = 0;
    while (i < v.size() && out.size() < 3) {
        size_t j = v.find(L',', i);
        std::wstring part = v.substr(i, j == std::wstring::npos ? std::wstring::npos : j - i);
        if (part.size() == 6) out.push_back(0xFF000000 | (uint32_t)wcstoul(part.c_str(), nullptr, 16));
        if (j == std::wstring::npos) break;
        i = j + 1;
    }
    return out;
}

static int Pct(const wchar_t* key, int def) {
    std::wstring v = Engine_TweakValue(key);
    if (v.empty()) return def;
    return (std::max)(0, (std::min)(100, _wtoi(v.c_str())));
}

static bool IsGradient(const muxm::Brush& b) { return b && (b.try_as<muxm::LinearGradientBrush>() || b.try_as<muxm::RadialGradientBrush>()); }

// Dia's soft background layers: borders with nothing inside them, filled with a gradient, named "...Tint",
// or lying on top of one of Dia's blurred backdrops (SystemBackdropElement: the frosted sidebar, the
// New Tab page). The grain goes inside them (as their only child), never next to them: Dia's blur stays
// exactly as Dia set it up.
static thread_local std::vector<winrt::weak_ref<muxc::Border>> t_layers;
static bool IsBackdrop(const mux::DependencyObject& d) {
    std::wstring t(winrt::get_class_name(d));
    return t.size() >= 21 && t.compare(t.size() - 21, 21, L"SystemBackdropElement") == 0;
}
static bool OnBackdrop(const muxc::Border& b) {
    auto parent = muxm::VisualTreeHelper::GetParent(b).try_as<muxc::Panel>();
    if (!parent) return false;
    for (auto const& c : parent.Children())
        if (IsBackdrop(c)) return true;
    return false;
}
static bool OurGrain(const mux::UIElement& e) {
    auto fe = e.try_as<mux::FrameworkElement>();
    return fe && fe.Name() == L"diatweaksGrain";
}
static void FindLayers() {
    static thread_local unsigned long long rev = ~0ull;
    auto now = Engine_TreeRevision();
    if (now == rev) return;
    rev = now;
    std::vector<InstanceHandle> borders, backdrops;
    Engine_ForEachNode([&](const NodeRef& n) {
        if (n.type.size() >= 15 && n.type.compare(n.type.size() - 15, 15, L"Controls.Border") == 0) borders.push_back(n.handle);
        if (n.type.size() >= 21 && n.type.compare(n.type.size() - 21, 21, L"SystemBackdropElement") == 0) backdrops.push_back(n.handle);
    });
    t_layers.clear();
    std::string report;
    for (auto h : borders) {
        auto b = Obj<muxc::Border>(h);
        if (!b || (b.Child() && !OurGrain(b.Child())) || b.ActualWidth() < 150 || b.ActualHeight() < 150) continue;
        bool tint = b.Name().size() > 3 && std::wstring_view(b.Name()).ends_with(L"Tint");
        if (!IsGradient(b.Background()) && !tint && !OnBackdrop(b)) continue;
        t_layers.push_back(winrt::make_weak(b));
        if (report.size() < 6000) report += Chain(b, 6) + "\n";
    }
    if (!report.empty() && !Reported(L"gradient layers")) Report(L"gradient layers", report);
    // Where Dia's blurred backdrops are, and what lies with them (to know where the grain can go).
    if (!backdrops.empty() && !Reported(L"backdrops")) {
        std::string r;
        for (auto h : backdrops) {
            auto e = Obj<mux::FrameworkElement>(h);
            if (!e || r.size() > 6000) continue;
            r += Chain(e, 7) + "\n";
            if (auto parent = muxm::VisualTreeHelper::GetParent(e).try_as<muxc::Panel>())
                for (auto const& c : parent.Children()) r += "    with " + Chain(c, 1) + "\n";
        }
        Report(L"backdrops", r);
    }
}

// The grain: one 1024 px tile of soft noise, its strength in the pixels themselves (no opacity on the
// element, which can make Windows draw it apart from what's behind).
static thread_local muxm::Imaging::WriteableBitmap t_grainBitmap{nullptr};
static thread_local int t_grainPct = -1;
static muxm::Imaging::WriteableBitmap GrainBitmap(int pct) {
    if (t_grainBitmap && t_grainPct == pct) return t_grainBitmap;
    const int n = 1024;
    auto wb = muxm::Imaging::WriteableBitmap(n, n);
    uint8_t* px = nullptr;
    wb.PixelBuffer().as<::Windows::Storage::Streams::IBufferByteAccess>()->Buffer(&px);
    uint32_t a = (uint32_t)std::lround(pct * 0.0007 * 255);  // 100 % = 7 % noise: enough to dither, too little to look dirty
    if (a < 1) a = 1;
    uint32_t x = 0x9E3779B9u;
    for (int i = 0; i < n * n; i++) {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;  // xorshift
        uint8_t g = (uint8_t)((x >> 24) * a / 255);  // (premultiplied)
        px[i * 4 + 0] = g, px[i * 4 + 1] = g, px[i * 4 + 2] = g, px[i * 4 + 3] = (uint8_t)a;
    }
    wb.Invalidate();
    t_grainBitmap = wb;
    t_grainPct = pct;
    return wb;
}

struct Grained {
    winrt::weak_ref<muxc::Border> layer;
    winrt::weak_ref<muxc::Image> image;
};
static thread_local std::vector<Grained> t_grain;

static void UpdateGrain() {
    int pct = Engine_TweakOn(L"macLook") ? Pct(L"macGrain", 30) : 0;
    if (pct == 0) {
        for (auto& g : t_grain)
            if (auto l = g.layer.get(); l && l.Child() && OurGrain(l.Child())) l.Child(nullptr);
        t_grain.clear();
        return;
    }
    auto bmp = GrainBitmap(pct);
    std::erase_if(t_grain, [](const Grained& g) {
        auto l = g.layer.get();
        auto i = g.image.get();
        return !l || !i || l.Child() != i;  // (gone, or Dia put something of its own in it)
    });
    for (auto& w : t_layers) {
        auto layer = w.get();
        if (!layer) continue;
        Grained* known = nullptr;
        for (auto& g : t_grain)
            if (g.layer.get() == layer) known = &g;
        if (known) {
            if (auto i = known->image.get(); i && i.Source() != bmp) i.Source(bmp);
            continue;
        }
        if (layer.Child()) continue;
        muxc::Image img;
        img.Name(L"diatweaksGrain");
        img.Source(bmp);
        img.Stretch(muxm::Stretch::UniformToFill);
        img.IsHitTestVisible(false);
        layer.Child(img);  // (sized by the layer itself, clipped to its rounded corners)
        t_grain.push_back({winrt::make_weak(layer), winrt::make_weak(img)});
    }
}

// The sidebar's glass: how much of Dia's tint covers its blur (Settings > macOS Look > Sidebar tint).
// 100 is Dia's own; lower lets more of the blurred desktop or page through.
static thread_local std::vector<std::pair<winrt::weak_ref<muxc::Border>, wf::IInspectable>> t_glassTint;
static void UpdateSidebarGlass() {
    int pct = Engine_TweakOn(L"macLook") ? Pct(L"macSidebarGlass", 100) : 100;
    std::erase_if(t_glassTint, [](const auto& x) { return !x.first.get(); });
    if (pct >= 100) {
        for (auto& [w, saved] : t_glassTint)
            if (auto l = w.get()) PutBack(l, mux::UIElement::OpacityProperty(), saved);
        t_glassTint.clear();
        return;
    }
    double op = pct / 100.0;
    for (auto& w : t_layers) {
        auto l = w.get();
        if (!l) continue;
        std::wstring name(l.Name());
        if (name.find(L"Sidebar") == std::wstring::npos || !name.ends_with(L"Tint") || !OnBackdrop(l)) continue;
        bool known = false;
        for (auto& [k, saved] : t_glassTint)
            if (k.get() == l) known = true;
        if (!known) t_glassTint.push_back({winrt::make_weak(l), LocalValue(l, mux::UIElement::OpacityProperty())});
        if (std::abs(l.Opacity() - op) > 0.001) l.Opacity(op);
    }
}

// Tab search from the bar at the bottom of the sidebar: Dia opens its list below the button, which
// there is off the bottom of the window. Moved up so it sits just above the button instead.
static void UpdateTabSearchPlacement() {
    if (!MacOn(L"macSidebarButtonsBottom")) return;
    for (auto h : Nodes(L"diatweaksMacTrayRight")) {
        auto right = Obj<mux::FrameworkElement>(h);
        if (!right || !right.XamlRoot() || !Shown(right)) continue;
        auto btn = Named(right, L"OverflowButton");
        if (!btn) continue;
        auto pops = muxm::VisualTreeHelper::GetOpenPopupsForXamlRoot(right.XamlRoot());
        for (auto const& pop : pops) {
            auto child = pop.Child().try_as<mux::FrameworkElement>();
            if (!child || child.ActualHeight() <= 0) continue;
            bool tabSearch = (bool)FindIn(child, [](const mux::DependencyObject& d) {
                auto fe = d.try_as<mux::FrameworkElement>();
                return fe && fe.Name() == L"SearchBox";
            });
            if (!tabSearch) continue;
            auto rel = child.TransformToVisual(btn).TransformPoint({0, 0});
            double want = -child.ActualHeight() - 6;  // (its bottom 6 px above the button)
            double delta = rel.Y - want;
            if (std::abs(delta) > 1) pop.VerticalOffset(pop.VerticalOffset() - delta);
        }
    }
}

// Theme colors: a soft diagonal gradient through up to three colors, over Dia's "...Tint" layers.
struct Tinted {
    winrt::weak_ref<muxc::Border> layer;
    wf::IInspectable saved{nullptr};
    int64_t token = 0;
};
static thread_local std::vector<Tinted> t_tinted;
static thread_local muxm::Brush t_themeBrush{nullptr};
static thread_local std::wstring t_themeSig;

static muxm::Brush ThemeBrush(const std::vector<uint32_t>& colors, int intensity) {
    muxm::LinearGradientBrush g;
    g.StartPoint({0, 0});
    g.EndPoint({1, 1});
    uint8_t a = (uint8_t)(intensity * 2.3);
    for (size_t i = 0; i < colors.size(); i++) {
        muxm::GradientStop st;
        auto c = colors[i];
        st.Color(Color{a, (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c});
        st.Offset(colors.size() == 1 ? 0.0 : (double)i / (colors.size() - 1));
        g.GradientStops().Append(st);
    }
    if (colors.size() == 1) {  // (one color: a gentle fade of it)
        muxm::GradientStop st;
        auto c = colors[0];
        st.Color(Color{(uint8_t)(a * 0.55), (uint8_t)(c >> 16), (uint8_t)(c >> 8), (uint8_t)c});
        st.Offset(1.0);
        g.GradientStops().Append(st);
    }
    return g;
}

static void Untint() {
    for (auto& t : t_tinted)
        if (auto l = t.layer.get()) {
            try {
                if (t.token) l.UnregisterPropertyChangedCallback(muxc::Border::BackgroundProperty(), t.token);
                PutBack(l, muxc::Border::BackgroundProperty(), t.saved);
            } catch (...) {
            }
        }
    t_tinted.clear();
    t_themeBrush = nullptr;
    t_themeSig.clear();
}

static void UpdateTint() {
    auto colors = MacOn(L"macLook") ? ThemeColors() : std::vector<uint32_t>{};
    if (colors.empty()) return Untint();
    int intensity = Pct(L"macThemeIntensity", 60);
    std::wstring sig = Engine_TweakValue(L"macThemeColors") + L"|" + std::to_wstring(intensity);
    if (sig != t_themeSig) {
        t_themeSig = sig;
        t_themeBrush = ThemeBrush(colors, intensity);
        for (auto& t : t_tinted)
            if (auto l = t.layer.get()) l.Background(t_themeBrush);
    }
    std::erase_if(t_tinted, [](const Tinted& t) { return !t.layer.get(); });
    for (auto& w : t_layers) {
        auto layer = w.get();
        if (!layer || !(layer.Name().size() > 3 && std::wstring_view(layer.Name()).ends_with(L"Tint"))) continue;
        bool known = false;
        for (auto& t : t_tinted)
            if (t.layer.get() == layer) known = true;
        if (known) continue;
        Tinted t;
        t.layer = winrt::make_weak(layer);
        t.saved = LocalValue(layer, muxc::Border::BackgroundProperty());
        layer.Background(t_themeBrush);
        // Dia repaints its tint (a space switch, its own theme): ours goes back on top.
        t.token = layer.RegisterPropertyChangedCallback(muxc::Border::BackgroundProperty(),
                                                        [](mux::DependencyObject const& d, mux::DependencyProperty const&) {
                                                            try {
                                                                auto b = d.try_as<muxc::Border>();
                                                                if (b && t_themeBrush && b.Background() != t_themeBrush) b.Background(t_themeBrush);
                                                            } catch (...) {
                                                            }
                                                        });
        t_tinted.push_back(t);
    }
}

// Light / Dark / Auto (Auto: Dia decides, as without this tweak).
static thread_local std::vector<std::pair<winrt::weak_ref<mux::FrameworkElement>, wf::IInspectable>> t_modeRoots;
static void UpdateMode() {
    std::wstring mode = MacOn(L"macLook") ? Engine_TweakValue(L"macThemeMode") : L"auto";
    if (mode != L"light" && mode != L"dark") {
        for (auto& [w, saved] : t_modeRoots)
            if (auto fe = w.get()) PutBack(fe, mux::FrameworkElement::RequestedThemeProperty(), saved);
        t_modeRoots.clear();
        return;
    }
    auto want = mode == L"light" ? mux::ElementTheme::Light : mux::ElementTheme::Dark;
    for (auto& root : OurRoots()) {
        auto fe = root.Content().try_as<mux::FrameworkElement>();
        if (!fe) continue;
        bool known = false;
        for (auto& [w, saved] : t_modeRoots)
            if (w.get() == fe) known = true;
        if (!known) t_modeRoots.push_back({winrt::make_weak(fe), LocalValue(fe, mux::FrameworkElement::RequestedThemeProperty())});
        if (fe.RequestedTheme() != want) fe.RequestedTheme(want);
    }
}

// The command bar (New Tab box, Ctrl+L / Ctrl+T, the address from the sidebar) as frosted glass:
// Windows' acrylic over whatever is behind it, tinted with Dia's own color for the box.
struct Glassed {
    winrt::weak_ref<muxc::Border> card;
    wf::IInspectable saved{nullptr};
};
static thread_local std::vector<Glassed> t_glass;

static void UpdateCommandBarGlass() {
    bool on = MacOn(L"macControls");
    std::erase_if(t_glass, [](const Glassed& g) { return !g.card.get(); });
    if (!on) {
        for (auto& g : t_glass)
            if (auto c = g.card.get()) PutBack(c, muxc::Border::BackgroundProperty(), g.saved);
        t_glass.clear();
        return;
    }
    for (auto h : Nodes(L"CommandBarContainerRoot")) {
        auto root = Obj<mux::FrameworkElement>(h);
        if (!root || root.ActualWidth() <= 0) continue;
        auto card = CommandBarCard(root).try_as<muxc::Border>();
        if (!card) continue;
        bool known = false;
        for (auto& g : t_glass)
            if (g.card.get() == card) known = true;
        if (known) continue;
        auto sc = card.Background().try_as<muxm::SolidColorBrush>();
        if (!sc) continue;  // (already acrylic or a gradient: leave it)
        auto c = sc.Color();
        t_glass.push_back({winrt::make_weak(card), LocalValue(card, muxc::Border::BackgroundProperty())});
        muxm::AcrylicBrush glass;
        glass.TintColor(Color{0xFF, c.R, c.G, c.B});
        glass.TintOpacity(0.5);
        glass.TintLuminosityOpacity(0.78);
        glass.FallbackColor(c);
        card.Background(glass);
    }
}

// From the address in the sidebar (Address bar: Sidebar), the command bar floats centered over the window
// instead of opening as Dia's large panel at the address (ui.cpp's PlaceCommandBar asks this).
bool Mac_FloatingCommandBar() {
    if (!MacOn(L"macCenterCommandBar")) return false;
    if (MacOn(L"macSidebarAddress")) return true;  // (our own address row)
    return Engine_TweakOn(L"arcUrlBar") && Engine_TweakValue(L"arcUrlBar") == L"sidebar";
}

// The downloads list: its flyout (on Dia's downloads button) is told before it opens to use a window of
// its own with Windows' acrylic, the only blur that can show the web page behind it.
struct FlyoutBlur {
    winrt::weak_ref<muxc::Primitives::FlyoutBase> fly;
    wf::IInspectable savedBackdrop{nullptr}, savedConstrain{nullptr};
};
static thread_local std::vector<FlyoutBlur> t_flyoutBlur;

// When a download finishes Dia opens the list on its own, from its toolbar button (top right, even
// with ours in the sidebar). Opened from anywhere but our button, it's moved over to ours.
static thread_local std::set<void*> t_dlHooked;
static void HookDownloadsOpening(const muxc::Primitives::FlyoutBase& f) {
    if (!t_dlHooked.insert(winrt::get_abi(f)).second) return;
    f.Opening([](wf::IInspectable const& sender, auto&&) {
        try {
            auto fly = sender.try_as<muxc::Primitives::FlyoutBase>();
            if (!fly) return;
            auto target = fly.Target();
            if (target && target.Name() == L"diatweaksMacDownloads") return;  // (ours: where it should be)
            auto ours = OurDownloadsButton(target ? target.XamlRoot() : nullptr);
            if (!ours) return;
            winrt::weak_ref<muxc::Primitives::FlyoutBase> wf_ = fly;
            winrt::weak_ref<muxc::Button> wo = ours;
            ours.DispatcherQueue().TryEnqueue([wf_, wo] {
                try {
                    auto fl = wf_.get();
                    auto b = wo.get();
                    if (!fl || !b) return;
                    fl.Hide();
                    b.DispatcherQueue().TryEnqueue([wf_, wo] {
                        try {
                            if (auto fl2 = wf_.get())
                                if (auto b2 = wo.get()) ShowDownloadsAt(fl2, b2);
                        } catch (...) {
                        }
                    });
                } catch (...) {
                }
            });
            Log("mac: downloads list opened by Dia: moved to the sidebar button");
        } catch (...) {
        }
    });
}

static void UpdateDownloadsFlyout() {
    using FB = muxc::Primitives::FlyoutBase;
    if (!MacOn(L"macControls")) {
        for (auto& x : t_flyoutBlur)
            if (auto f = x.fly.get()) {
                try {
                    PutBack(f, FB::SystemBackdropProperty(), x.savedBackdrop);
                    PutBack(f, FB::ShouldConstrainToRootBoundsProperty(), x.savedConstrain);
                } catch (...) {
                }
            }
        t_flyoutBlur.clear();
        return;
    }
    std::erase_if(t_flyoutBlur, [](const FlyoutBlur& x) { return !x.fly.get(); });
    for (auto h : Nodes(L"DownloadsHost")) {
        auto host = Obj<mux::FrameworkElement>(h);
        if (!host) continue;
        FindIn(host, [&](const mux::DependencyObject& d) {
            auto b = d.try_as<muxc::Button>();
            if (!b) return false;
            muxc::Primitives::FlyoutBase f = b.Flyout();
            if (!f) return false;
            for (auto& x : t_flyoutBlur)
                if (x.fly.get() == f) return true;
            FlyoutBlur x;
            x.fly = winrt::make_weak(f);
            x.savedBackdrop = LocalValue(f, FB::SystemBackdropProperty());
            x.savedConstrain = LocalValue(f, FB::ShouldConstrainToRootBoundsProperty());
            f.ShouldConstrainToRootBounds(false);
            f.SystemBackdrop(muxm::DesktopAcrylicBackdrop());
            HookDownloadsOpening(f);
            t_flyoutBlur.push_back(x);
            Log("mac: downloads list set to blur what's behind it");
            return true;
        });
    }
}

static std::vector<mux::XamlRoot> OurRoots() {
    std::vector<mux::XamlRoot> roots;
    for (auto name : {L"NavigationBarHost", L"WindowDragHeader"})
        for (auto h : Nodes(name))
            if (auto fe = Obj<mux::FrameworkElement>(h))
                if (auto r = fe.XamlRoot(); r && std::find(roots.begin(), roots.end(), r) == roots.end()) roots.push_back(r);
    return roots;
}

static void UpdatePopups() {
    bool on = MacOn(L"macControls");
    std::erase_if(t_popups, [](const StyledPopup& p) { return !p.popup.get(); });
    if (!on) {
        for (auto& p : t_popups) Unstyle(p);
        t_popups.clear();
        return;
    }
    for (auto& p : t_popups) p.visited = false;
    for (auto& root : OurRoots()) {
        winrt::Windows::Foundation::Collections::IVectorView<muxc::Primitives::Popup> pops{nullptr};
        try {
            pops = muxm::VisualTreeHelper::GetOpenPopupsForXamlRoot(root);
        } catch (...) {
            continue;
        }
        for (auto const& popup : pops) {
            auto child = popup.Child().try_as<mux::FrameworkElement>();
            if (!child || child.ActualWidth() < 40) continue;
            StyledPopup* seen = nullptr;
            for (auto& p : t_popups)
                if (p.popup.get() == popup) seen = &p;
            if (seen) {
                seen->visited = true;
                if (seen->kind == L"downloads") {  // (Dia may reset the backdrop each time it opens)
                    try {
                        if (!popup.ShouldConstrainToRootBounds() && !popup.SystemBackdrop()) popup.SystemBackdrop(muxm::DesktopAcrylicBackdrop());
                    } catch (...) {
                    }
                }
                if (auto surf = seen->surface.get(); surf && !popup.ShouldConstrainToRootBounds())
                    CutWindowCorners(*seen, child, surf);
                continue;
            }
            std::wstring text = TextOf(child);
            bool isMenu = (bool)FindIn(child, [](const mux::DependencyObject& d) { return (bool)d.try_as<muxc::MenuFlyoutPresenter>(); });
            bool preview = (bool)Named(child, L"ActionsRow") || (bool)Named(child, L"TitleText");  // (Dia's tab hover card)
            std::wstring kind = Has(text, L"Search tabs") || Has(text, L"Open tabs") ? L"tab search"
                              : Has(text, L"downloads")                              ? L"downloads"
                              : preview                                              ? L"tab preview"
                              : FindIn(child, [](const mux::DependencyObject& d) { return (bool)d.try_as<muxc::Slider>(); }) ? L"media"
                              : isMenu ? L"menu" : L"popup: " + text.substr(0, 40);
            if (!Reported(kind)) Report(kind, Tree(child, 350));
            StyledPopup sp;
            sp.popup = winrt::make_weak(popup);
            auto surface = PopupSurface(child);
            double r = isMenu ? 10 : kPopupRadius;
            if (surface) {
                sp.surface = winrt::make_weak(surface);
                SetRadius(surface, r);
                if (MacOn(L"macSmoothCorners")) Smooth(surface);
                if (kind == L"downloads") BlurBehind(sp, popup, surface);
                if (!popup.ShouldConstrainToRootBounds()) CutWindowCorners(sp, child, surface);
            }
            if (kind == L"tab search") FlattenTextBoxes(sp, child);
            if (kind == L"tab preview") MacPreview(child);
            sp.visited = true;
            sp.kind = kind;
            t_popups.push_back(std::move(sp));
        }
    }
    for (auto& p : t_popups)
        if (!p.visited && p.windowRoot) ForgetWindowCut(p);  // (closed: its window may be a new one next time)
}

// ---------------------------------------------------------------- tick

// Runs one part; a failure in it is logged (once per part and error) and doesn't stop the others.
template <class F>
static void Stage(const char* name, F&& fn) {
    static thread_local std::set<std::string> told;
    try {
        fn();
    } catch (winrt::hresult_error const& e) {
        char b[96];
        snprintf(b, sizeof b, "%s 0x%08lx", name, (unsigned long)e.code());
        if (told.insert(b).second) Log("mac: %s failed", b);
    } catch (...) {
        if (told.insert(name).second) Log("mac: %s failed", name);
    }
}

void Mac_Tick() {
    static thread_local int tick = 0;
    tick++;
    Stage("window buttons", [] { UpdateLights(); });
    Stage("tab search place", [] { UpdateTabSearchPlacement(); });  // every tick: follows window focus and the sidebar promptly
    if (tick % 2 == 0) Stage("popups", [] { UpdatePopups(); });
    if (tick % 5 == 0) Stage("downloads blur", [] { UpdateDownloadsFlyout(); });
    if (tick % 3 == 0) {
        Stage("send buttons", [] {
            bool controls = MacOn(L"macControls");
            if (controls) UpdateSendButtons();
            else if (!t_radii.empty() && t_popups.empty()) RestoreRadii();
            if (!MacOn(L"macSmoothCorners") && !t_smoothed.empty()) {
                for (auto& [id, x] : t_smoothed) Unsmooth(x);
                t_smoothed.clear();
                t_smoothSeen.clear();
            }
            std::erase_if(t_smoothed, [](const auto& kv) { return !kv.second.el.get(); });
            std::erase_if(t_radii, [](const Radius& x) { return !x.el.get(); });
        });
        Stage("report", [] {
            if (Reported(L"chat button")) return;
            for (auto h : Nodes(L"ChatButtonHost"))
                if (auto host = Obj<mux::FrameworkElement>(h); host && host.ActualWidth() > 0) {
                    Report(L"chat button", Tree(host, 120));
                    break;
                }
        });
        Stage("chevrons", [] { UpdateNavIcons(); });
        Stage("chat icon", [] { UpdateChatIcon(); });
        Stage("shadows", [] { UpdateShadows(); });
        Stage("glass", [] { UpdateCommandBarGlass(); });
        Stage("glass buttons", [] {
            UpdateGlassButtons();
            UpdateTabOutline();
        });
        Stage("smooth corners", [] {
            if (MacOn(L"macSmoothCorners")) UpdateSmoothAll();
        });
    }
    if (tick % 10 == 0) Stage("controls", [] { UpdateResources(); });
    if (tick % 4 == 0) {
        Stage("sidebar buttons", [] { UpdateSidebarButtons(); });
        Stage("address row", [] { UpdateAddressRows(); });
        Stage("sidebar glass", [] { UpdateSidebarGlass(); });
        Stage("theme", [] {
            FindLayers();
            UpdateGrain();
            UpdateTint();
            UpdateMode();
        });
    }
}
