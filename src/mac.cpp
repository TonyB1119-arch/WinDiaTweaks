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
#undef GetCurrentTime
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.Foundation.Numerics.h>
#include <winrt/Microsoft.UI.h>
#include <winrt/Microsoft.UI.Content.h>
#include <winrt/Microsoft.UI.Xaml.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>
#include <winrt/Microsoft.UI.Xaml.Controls.Primitives.h>
#include <winrt/Microsoft.UI.Xaml.Input.h>
#include <winrt/Microsoft.UI.Xaml.Markup.h>
#include <winrt/Microsoft.UI.Xaml.Media.h>
#include <winrt/Microsoft.UI.Xaml.Shapes.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>

#include <atomic>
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

static std::vector<InstanceHandle> Nodes(const std::wstring& name) {
    std::vector<InstanceHandle> out;
    Engine_ForEachNode([&](const NodeRef& r) {
        if (r.name == name) out.push_back(r.handle);
    });
    return out;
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

static const double kLight = 12, kLightGap = 8, kLightsW = 3 * kLight + 2 * kLightGap;  // 52
static const double kAfterLights = 12;  // between the green button and Dia's logo

struct LightColors {
    uint32_t fill, stroke, glyph;
};
static const LightColors kClose{0xFFFF5F57, 0xFFE2463F, 0xFF4D0000};
static const LightColors kMin{0xFFFEBC2E, 0xFFE1A116, 0xFF995700};
static const LightColors kZoom{0xFF28C840, 0xFF12AC28, 0xFF006500};

struct Light {
    winrt::weak_ref<muxc::Button> button;
    winrt::weak_ref<muxsh::Ellipse> dot;
    winrt::weak_ref<muxsh::Path> glyph;
    LightColors colors;
};

struct Lights {
    winrt::weak_ref<mux::FrameworkElement> header;
    winrt::weak_ref<mux::FrameworkElement> logo;
    winrt::weak_ref<muxc::Canvas> host;    // a 0x0 canvas next to the logo: never clips, takes no room
    winrt::weak_ref<muxc::StackPanel> panel;
    winrt::Windows::Foundation::Numerics::float3 logoTranslation{};  // Dia's own, put back when off
    bool hover = false, inactive = false, dark = false;
    Light l[3];
};
static thread_local std::vector<Lights> t_lights;

// Lines for close (×) and minimize (−), and macOS's two full-screen triangles for zoom; drawn 12×12.
static const wchar_t* kGlyphXaml[3] = {
    L"<Path xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' Width='12' Height='12' "
    L"StrokeThickness='1.2' StrokeStartLineCap='Round' StrokeEndLineCap='Round' Data='M3.8,3.8 L8.2,8.2 M8.2,3.8 L3.8,8.2'/>",
    L"<Path xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' Width='12' Height='12' "
    L"StrokeThickness='1.3' StrokeStartLineCap='Round' StrokeEndLineCap='Round' Data='M3.2,6 L8.8,6'/>",
    L"<Path xmlns='http://schemas.microsoft.com/winfx/2006/xaml/presentation' Width='12' Height='12' "
    L"Data='M3.6,3.6 L7.4,3.6 L3.6,7.4 Z M8.4,8.4 L4.6,8.4 L8.4,4.6 Z'/>",
};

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

static void PaintLights(Lights& s) {
    bool gray = s.inactive && !s.hover && Engine_TweakValue(L"macLightsInactive") != L"color";
    for (auto& l : s.l) {
        auto dot = l.dot.get();
        auto glyph = l.glyph.get();
        auto b = l.button.get();
        if (!dot || !glyph || !b) continue;
        bool pressed = b.IsPressed();
        uint32_t fill = gray ? (s.dark ? 0xFF4E4E50 : 0xFFDDDDDD) : l.colors.fill;
        uint32_t stroke = gray ? (s.dark ? 0xFF3E3E40 : 0xFFCFCFCF) : l.colors.stroke;
        if (pressed && !gray) {  // a little darker while held, as on macOS
            auto dim = [](uint32_t c) {
                uint32_t r = ((c >> 16) & 0xFF) * 82 / 100, g = ((c >> 8) & 0xFF) * 82 / 100, bl = (c & 0xFF) * 82 / 100;
                return 0xFF000000 | (r << 16) | (g << 8) | bl;
            };
            fill = dim(fill);
        }
        dot.Fill(Solid(fill));
        dot.Stroke(Solid(stroke));
        auto gb = Solid(l.colors.glyph);
        bool solid = &l == &s.l[2];  // (zoom's triangles are filled; the other two are lines)
        muxm::Brush none{nullptr};
        glyph.Stroke(solid ? none : muxm::Brush(gb));
        glyph.Fill(solid ? muxm::Brush(gb) : none);
        glyph.Opacity(s.hover ? 1.0 : 0.0);
    }
}

static void RepaintAll() {
    for (auto& s : t_lights) PaintLights(s);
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
        muxc::Grid g;
        g.Width(kLight);
        g.Height(kLight);
        muxsh::Ellipse dot;
        dot.Width(kLight);
        dot.Height(kLight);
        dot.StrokeThickness(0.5);
        g.Children().Append(dot);
        auto glyph = LoadXaml(kGlyphXaml[i]).try_as<muxsh::Path>();
        if (!glyph) glyph = muxsh::Path();
        glyph.IsHitTestVisible(false);
        g.Children().Append(glyph);
        b.Content(g);
        b.Click([i](wf::IInspectable const& sender, auto&&) {
            if (auto fe = sender.try_as<mux::FrameworkElement>()) WindowCommand(fe, i);
        });
        b.RegisterPropertyChangedCallback(muxc::Primitives::ButtonBase::IsPressedProperty(),
                                          [](mux::DependencyObject const&, mux::DependencyProperty const&) { RepaintAll(); });
        p.Children().Append(b);
        s.l[i].button = winrt::make_weak(b);
        s.l[i].dot = winrt::make_weak(dot);
        s.l[i].glyph = winrt::make_weak(glyph);
        s.l[i].colors = *colors[i];
    }
    p.PointerEntered([](wf::IInspectable const& sender, auto&&) {
        for (auto& s : t_lights)
            if (s.panel.get() == sender.try_as<muxc::StackPanel>()) s.hover = true, PaintLights(s);
    });
    p.PointerExited([](wf::IInspectable const& sender, auto&&) {
        for (auto& s : t_lights)
            if (s.panel.get() == sender.try_as<muxc::StackPanel>()) s.hover = false, PaintLights(s);
    });
    // A press on the buttons' row must not reach Dia's sidebar handler (which drags the window).
    p.PointerPressed([](auto&&, mux::Input::PointerRoutedEventArgs const& e) { e.Handled(true); });
    return p;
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

static void RemoveLights(Lights& s) {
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

static void UpdateLights() {
    bool on = MacOn(L"macTrafficLights");
    if (!on) {
        for (auto& s : t_lights) RemoveLights(s);
        t_lights.clear();
        return;
    }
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
        HWND hwnd = TopOf(header);
        bool inactive = hwnd && fgRoot != hwnd && fg != hwnd;
        bool dark = header.ActualTheme() == mux::ElementTheme::Dark;
        auto dot = s->l[0].dot.get();
        if (inactive != s->inactive || dark != s->dark || !dot || !dot.Fill()) {
            s->inactive = inactive, s->dark = dark;
            PaintLights(*s);
        }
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
            if (Identity(p.XamlRoot()) == xamlRoot) return true;  // (sidebar open or closed: always the Mac ones)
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

static void ForgetChat(ChatIcon& c) {
    try {
        if (auto b = c.button.get(); b && c.fgToken) b.UnregisterPropertyChangedCallback(muxc::Control::ForegroundProperty(), c.fgToken);
        if (auto bub = c.bubble.get())
            if (auto parent = muxm::VisualTreeHelper::GetParent(bub).try_as<muxc::Panel>()) {
                uint32_t i;
                if (parent.Children().IndexOf(bub, i)) parent.Children().RemoveAt(i);
            }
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
        bool known = false;
        for (auto& c : t_chat)
            if (c.button.get() == btn && c.bubble.get()) known = true;
        if (known) continue;
        // Dia's icon: of the icon-like elements in the button (font glyph, path, picture), the biggest one
        // that's actually on screen (the button also holds hidden alternates, e.g. for other states).
        mux::FrameworkElement icon{nullptr};
        double area = 0;
        muxc::TextBlock label{nullptr};
        FindIn(btn, [&](const mux::DependencyObject& d) {
            if (auto tb = d.try_as<muxc::TextBlock>(); tb && !label && !tb.Text().empty()) label = tb;
            bool iconish = d.try_as<muxc::FontIcon>() || d.try_as<muxc::PathIcon>() || d.try_as<muxc::BitmapIcon>() ||
                           d.try_as<muxc::ImageIcon>() || d.try_as<muxc::AnimatedIcon>() || d.try_as<muxc::Image>() ||
                           d.try_as<muxsh::Path>();
            auto fe = d.try_as<mux::FrameworkElement>();
            if (iconish && fe && Shown(fe) && fe.Opacity() > 0.05 && fe.ActualWidth() * fe.ActualHeight() > area) {
                area = fe.ActualWidth() * fe.ActualHeight();
                icon = fe;
            }
            return false;  // (look at everything)
        });
        if (!icon || area < 16) continue;  // (not laid out yet)
        // A Path inside an icon control: replace the whole control, not just its shape.
        for (auto up = muxm::VisualTreeHelper::GetParent(icon); up && up != btn; up = muxm::VisualTreeHelper::GetParent(up))
            if (up.try_as<muxc::IconElement>() || up.try_as<muxc::AnimatedIcon>()) icon = up.as<mux::FrameworkElement>();
        auto parent = muxm::VisualTreeHelper::GetParent(icon).try_as<muxc::Panel>();
        if (!parent) {  // (no panel to put the bubble in: leave Dia's icon, and say where it is)
            static thread_local bool told = false;
            if (!told) told = true, Log("mac: Chat icon not replaced, its parent isn't a panel: %s", Chain(icon, 6).c_str());
            continue;
        }
        auto bubble = LoadXaml(kBubbleXaml).try_as<muxsh::Path>();
        if (!bubble) continue;
        double size = icon.ActualWidth() > 0 ? icon.ActualWidth() : 16;
        bubble.Width(size);
        bubble.Height(size);
        bubble.Margin(icon.Margin());
        bubble.VerticalAlignment(mux::VerticalAlignment::Center);
        bubble.HorizontalAlignment(icon.HorizontalAlignment());
        bubble.IsHitTestVisible(false);
        // Same color as the "Chat" text next to it: black on a light toolbar, white on a dark one.
        muxm::Brush ink = label ? label.Foreground() : btn.Foreground();
        bubble.Fill(ink);
        if (auto g = parent.try_as<muxc::Grid>()) {
            muxc::Grid::SetRow(bubble, muxc::Grid::GetRow(icon));
            muxc::Grid::SetColumn(bubble, muxc::Grid::GetColumn(icon));
        }
        uint32_t at = 0;
        parent.Children().IndexOf(icon, at);
        parent.Children().InsertAt(at, bubble);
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
        Log("mac: Chat icon replaced");
    }
    for (auto it = t_chat.begin(); it != t_chat.end();) {
        if (!it->button.get() || !it->bubble.get()) {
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
    put(d, L"OverlayCornerRadius", box_value(mux::CornerRadius{10, 10, 10, 10}));
    put(d, L"SliderTrackThemeHeight", box_value(4.0));
    // The knob: a white pill (a long squircle), like macOS's media sliders, with no inner dot.
    put(d, L"SliderHorizontalThumbWidth", box_value(24.0));
    put(d, L"SliderHorizontalThumbHeight", box_value(14.0));
    put(d, L"SliderVerticalThumbWidth", box_value(14.0));
    put(d, L"SliderVerticalThumbHeight", box_value(24.0));
    put(d, L"SliderThumbCornerRadius", box_value(mux::CornerRadius{7, 7, 7, 7}));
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

// ---------------------------------------------------------------- tick

void Mac_Tick() {
    static thread_local int tick = 0;
    tick++;
    const char* stage = "lights";
    try {
        UpdateLights();  // every tick: follows window focus and the sidebar promptly
        if (tick % 3 == 0) {
            stage = "nav";
            UpdateNavIcons();
            stage = "chat";
            UpdateChatIcon();
            stage = "shadows";
            UpdateShadows();
        }
        if (tick % 10 == 0) stage = "resources", UpdateResources();
    } catch (winrt::hresult_error const& e) {
        Log("mac tick error 0x%08lx (%s)", (unsigned long)e.code(), stage);
    } catch (...) {
        Log("mac tick error (%s)", stage);
    }
}
