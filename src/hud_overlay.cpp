// vise-skate: the small d-pad legend window. See hud_overlay.hpp and PORT.md section 17.

#include "hud_overlay.hpp"
#include "editor_mouse.hpp"
#include "trick_hud.hpp"
#include "log_panel.hpp"  // 2026-12-08: log panel (PORT.md section 25)
#include "bake_panel.hpp"  // 2026-12-08: bake progress panel (PORT.md section 23)
#include "collision_view.hpp"  // 0.8.5: the view's selection + projection run here (PORT.md section 27)
#include "skate_data.hpp"  // 2026-12-09 runtime-data: card thumbnails from skate_previews.bin (gen_skate_previews.py)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <wincodec.h>  // 2026-12-09 preview: WIC decodes the baked thumbnail PNGs (window thread)

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <mutex>
#include <vector>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace hud_overlay {
namespace {

constexpr uint16_t kXDpadUp = 0x0001, kXDpadDown = 0x0002, kXDpadLeft = 0x0004, kXDpadRight = 0x0008,
                   kXLShoulder = 0x0100;
constexpr wchar_t kClassName[] = L"ViseSkateLegendOverlay";
constexpr ULONGLONG kStaleMs = 400;     // no Frame for this long -> hidden (tick stopped: loading, quarantine)
constexpr ULONGLONG kFlashMs = 1500;    // "Marker placed" flash
constexpr size_t kMaxQueuedLogs = 200;

enum Arm : uint8_t { kUp = 0, kDown = 1, kLeft = 2, kRight = 3,
                     kFaceA = 4, kFaceB = 5, kFaceX = 6, kFaceY = 7, kTitle = 8,  // 2026-12-09 quickmenu: face slots, title
                     kItem = 9, kHint = 10,  // 2026-12-09 padmenu: card list row (check box column), dim hint row
                     kStickL = 11, kStickR = 12, kReturnTap=13, kEmergency=14, kReplayKey=15, kFlightKey=16 };  // 2026-12-10: L3 / R3 slots (drawn like a face button)
bool face_arm(int a) { return (a >= kFaceA && a <= kFaceY) || a == kStickL || a == kStickR; }
const wchar_t* face_label(int a) {
    static const wchar_t* const kAbxy[] = {L"A", L"B", L"X", L"Y"};
    return a == kStickL ? L"L3" : a == kStickR ? L"R3" : kAbxy[(a - kFaceA) & 3];
}
Arm glyph_arm(char g) {
    return g == 'A' ? kFaceA : g == 'B' ? kFaceB : g == 'X' ? kFaceX : g == 'L' ? kStickL : g == 'R' ? kStickR : kFaceY;
}

struct Row {
    int8_t replay_button=0;
    Arm arm = kUp;
    char text[48] = {};
    float bar = -1.0f;  // 2026-12-09 quickmenu: own bar (cooldown / armed), -1 none
    bool dim = false;   // 2026-12-09 quickmenu: text and glyph dimmed
    int8_t check = -1;  // 2026-12-09 padmenu: kItem on / off box (-1 none)
    bool cur = false;   // 2026-12-09: the current pick: green text
    int8_t swatch = -1; // 2026-12-09 debuglegend: check box = legend swatch (kViewRgb index)
};
constexpr int kMaxRows = 16;  // 2026-12-09 quickmenu: was 4; padmenu: 16 (title + 10 card rows + hint + d-pad rows)
constexpr int kMaxTabs = 8;   // 2026-12-09 padmenu: page tabs along the panel's bottom edge

struct Frame {
        float playhead=-1, marks[32]{};
        int markCount=0;
    bool visible = false;
    uint8_t nrows = 0;
    Row rows[kMaxRows]{};
    int8_t highlight = -1;     // row whose d-pad direction is pressed now
    int8_t progress_row = -1;  // row with a hold-progress bar
    float progress = 0.0f;     // 0..1
    int8_t flash_row = -1;     // row shown as just done
    bool flash_bad = false;    // flash in the "doubtful" colour
    uint8_t ntabs = 0;         // 2026-12-09 padmenu: page tabs (0 = no tab strip)
    int8_t tab_cur = -1;
    char tabs[kMaxTabs][16] = {};
    // 2026-12-09 cardstyle: GetTickCount64 time from which the window thread may draw this frame (LB held:
    // LB down + legend_show_delay; 0 = at once). Timing only: not compared by same().
    ULONGLONG show_at = 0;
    // 2026-12-09 cardstyle2: 0 legacy (legend_slot=0: legend_x / legend_y), 1 wheel (slot + start hint only, wheel
    // anchor), 2 skate (slot box + panel + tab bar, skate anchor)
    uint8_t mode = 0;
    // 2026-12-09 cardstyle3: skate card bottom bar under the slot: d-pad glyph (bar_arm, lit while held) + bar_text
    // ("Stop" / "Start") instead of the slot label; empty = the label
    char bar_text[16] = {};
    uint8_t bar_arm = 0;
    bool bar_lit = false;
    // 2026-12-09 cardstyle4: the next-page d-pad glyph left of the tabs in the bar (replaces the "Next" row)
    bool tab_glyph = false, tab_lit = false;
    uint8_t tab_arm = 0;
    // 2026-12-09 preview: thumbnail key of the highlighted model ("board:<id>" / "ramp:<id>"; empty = the icon)
    char preview[32] = {};
    // 2026-12-09 forge2: park editor layout: rows = the palette (fixed height, scrolled to keep `highlight` visible),
    // side = the floating legend card right of it (status, face buttons, hints)
    bool ed = false, edKeys=false, edSony=false, edGround=false, edTools=false;
    uint8_t side_n = 0;
    Row side[8]{};
};

bool same(const Frame& a, const Frame& b) {
    if(a.playhead!=b.playhead || a.markCount!=b.markCount ||
       !std::equal(a.marks,a.marks+a.markCount,b.marks))return false;
    if (a.visible != b.visible || a.nrows != b.nrows || a.highlight != b.highlight || a.progress_row != b.progress_row ||
        a.flash_row != b.flash_row || a.flash_bad != b.flash_bad || std::fabs(a.progress - b.progress) > 0.004f ||
        a.ntabs != b.ntabs || a.tab_cur != b.tab_cur || a.mode != b.mode || a.bar_arm != b.bar_arm ||
        a.bar_lit != b.bar_lit || std::strcmp(a.bar_text, b.bar_text) != 0 || a.tab_glyph != b.tab_glyph ||
        a.tab_lit != b.tab_lit || a.tab_arm != b.tab_arm || std::strcmp(a.preview, b.preview) != 0 || a.ed != b.ed || a.edKeys!=b.edKeys || a.edGround!=b.edGround || a.edTools!=b.edTools || a.edSony!=b.edSony ||
        a.side_n != b.side_n)
        return false;
    for (int i = 0; i < a.side_n && i < 8; ++i)  // 2026-12-09 forge2
        if (a.side[i].arm != b.side[i].arm || std::strcmp(a.side[i].text, b.side[i].text) != 0 ||
            a.side[i].dim != b.side[i].dim || a.side[i].cur != b.side[i].cur)
            return false;
    for (int i = 0; i < a.nrows; ++i)
        if (a.rows[i].replay_button!=b.rows[i].replay_button || a.rows[i].arm != b.rows[i].arm || std::strcmp(a.rows[i].text, b.rows[i].text) != 0 ||
            a.rows[i].dim != b.rows[i].dim || a.rows[i].check != b.rows[i].check || a.rows[i].cur != b.rows[i].cur ||
            std::fabs(a.rows[i].bar - b.rows[i].bar) > 0.004f)
            return false;
    for (int i = 0; i < a.ntabs && i < kMaxTabs; ++i)
        if (std::strcmp(a.tabs[i], b.tabs[i]) != 0) return false;
    return true;
}

enum class Mode { off, hint, overlay };
enum Status : int { kOff = 0, kStarting = 1, kRunning = 2, kFailed = 3 };

// 0.8.0 collision view: segments in camera units (x / (z tan(fov_v / 2)), y likewise; the thread maps them with the
// client height), colour = source index (view_colour order), wide = rails.
using Seg = ViewSeg;
// coarse ground, fine ground, walls, wall top strips, rails, baked, dynamic boxes, marker tile, 2026-12-08 (PORT.md
// section 23): high-detail baked layer, bake selection / region outline, aim crosshair + hit (never pure black: black
// is the colour key)
const COLORREF kViewRgb[kViewColours] = {RGB(90, 120, 200), RGB(60, 220, 90),  RGB(255, 150, 40), RGB(255, 235, 60),
                                         RGB(255, 60, 255), RGB(40, 230, 230), RGB(255, 50, 50),  RGB(245, 245, 245),
                                         RGB(170, 120, 255), RGB(0, 255, 150), RGB(255, 90, 170),
                                         RGB(200, 255, 0), RGB(0, 140, 255),  // 0.8.2: custom rails, editor draft
                                         // 0.8.5: Low layer, Medium layer, prebake layer, rail clearance volume
                                         RGB(0, 160, 150), RGB(120, 190, 255), RGB(150, 170, 90), RGB(150, 60, 170),
                                         RGB(255, 100, 0),  // 2026-12-09 automesh: second-pass edges (deep orange)
                                         RGB(150, 180, 210),  // 2026-12-09 worldcache: world cache tiles (steel blue)
                                         // 2026-12-09 debuglegend: static objects amber, dynamic objects green, world
                                         // light blue (the Debug rows' legend colours)
                                         RGB(255, 185, 30), RGB(70, 235, 110), RGB(140, 205, 255)};

struct Shared {
    std::mutex mx;
    Frame frame;
    ULONGLONG pub_ms = 0;
    std::vector<Seg> segs;     // 0.8.0 collision view
    uint64_t seg_gen = 0;
    ULONGLONG seg_ms = 0;
    bool view_on = false;
    std::mutex log_mx;
    std::vector<std::string> logs;
    size_t dropped = 0;
};

Shared& SH() {
    static Shared s;
    return s;
}

// Settings + tick-side state (tick thread only, except the atomics).
// 2026-12-09 cardstyle2: default anchors, estimated from the user's captures (16:9; client fractions): wheel = our slot's
// left / bottom edge one slot gap right of the Adrenaline slot, bottom on the item slots' bottom; skate = the card's
// left / bottom edge one gap right of the minimap, bottom on the minimap's bottom.
constexpr float kDefWheelX = 0.1554f, kDefWheelY = 0.9263f, kDefSkateX = 0.1895f, kDefSkateY = 0.9736f;

struct State {
    const vise_host_api_v1* host = nullptr;
    Mode mode = Mode::overlay;
    float x = 0.16f, y = 0.93f, scale = 1.0f;
    // 2026-12-09 cardstyle (ini, read before the window thread starts): LB hold before the panel is drawn, fade times,
    // the slot box left of the panel (on / off, size at 1080p, label in its bottom bar)
    ULONGLONG show_delay_ms = 350;  // 2026-12-09 cardstyle2: 0.5 -> 0.3 s (user); cardstyle4: 0.35 (the game, measured)
    float fade_in_s = 0.18f, fade_out_s = 0.15f;
    bool slot_on = true;
    float slot_px = 107.0f;  // 2026-12-09 cardstyle2: 100 -> 107 (the game's slots measured in the user's captures)
    char slot_label[24] = "Skate";
    ULONGLONG lb_since = 0;  // tick: when LB went down (0 = up)
    // 2026-12-09 cardstyle2: wheel mode on foot (legend_wheel_mode), the two anchors (client fractions, any thread),
    // the Card position controls' state, the VISE Menu preview, the ini path for saving
    bool wheel_mode = true;
    float hint_dy = 36.0f;  // px at 1080p: slot bottom -> centre of the start hint (the game's X / Y glyph row)
    float card_radius = 14.0f;     // 2026-12-09 cardstyle3: skate card outer corners, px at 1080p (minimap ~14)
    float skate_fade_in_s = 0.08f;  // 2026-12-09 cardstyle3: skate card fade 50 % -> 100 % (0 = none)
    // 2026-12-09 cardstyle4: the game's item-slot open / close, measured frame by frame from the user's 30 fps
    // capture (extracted/_analysis/card-render/2026-12-09-wheel-anim/index.txt). Open: the slots rise from ~22 px
    // (1080p) below with an ease-out (power 2) over 0.133 s while fading in over ~0.08 s; the X / Y glyph row does not
    // move and fades in ~0.09 s later over ~0.08 s. Close: no movement, a ~0.06 s fade starting ~0.11 s after our LB
    // release read.
    float wslide_px = 22.0f, wslide_s = 0.133f, wslide_pow = 2.0f, wfade_s = 0.08f;
    float wglyph_delay_s = 0.09f, wglyph_fade_s = 0.08f, wglyph_slide_px = 0.0f;
    float wclose_delay_s = 0.11f, wclose_fade_s = 0.06f;
    float skate_slide_px = 0.0f;  // the same rise for the skate card (0 = off)
    // 2026-12-09 preview: the slot shows the highlighted model's thumbnail on the Boards / Ramps pages (legend_preview),
    // drawn preview_px square at 1080p (legend_preview_size; the slot widens / the body grows to fit), cross-faded over
    // legend_preview_fade seconds when the highlighted model changes
    bool preview_on = true;
    float preview_px = 96.0f, preview_fade_s = 0.15f;
    // 2026-12-09 forge2: park editor card height (body + bar), px at 1080p: the minimap's (~170 px measured, see
    // notes/2026-12-09-pad-menu.md "Minimap radius"); legend_editor_h
    // 2026-12-09 (user): the same fixed height for every skate card page (legend_card_h, default = legend_editor_h):
    // the card matches the minimap; longer pages scroll. Adjustable live from VISE Menu > Skate: card position.
    std::atomic<float> editor_h{170.0f};
    std::atomic<float> wheel_x{0.1554f}, wheel_y{0.9263f}, skate_x{0.1895f}, skate_y{0.9736f};
    std::atomic<int> edit_mode{1};
    std::atomic<bool> coarse{false};
    std::atomic<ULONGLONG> preview_until{0};
    std::wstring ini;
    std::mutex ini_mx;
    std::atomic<int> status{kOff};
    HANDLE thread = nullptr;
    HANDLE stop_ev = nullptr;
    char fail_reason[160] = {};
    bool fallback_logged = false;
    // tick
    bool was_visible = false;
    const char* last_ctx = "";
    uint32_t vis_lines = 0;
    uint32_t places_base = 0;
    bool places_init = false;
    ULONGLONG flash_until = 0;
    bool flash_bad = false;
    ULONGLONG up_since = 0;
    // 0.8.0 (PORT.md section 21): A/B switch (no window at all when off), window existence, thread cost
    std::atomic<bool> allowed{true};
    bool last_allowed = true;
    std::atomic<bool> legend_exists{false}, view_exists{false};
    std::atomic<uint64_t> thr_qpc{0}, thr_loops{0}, view_draws{0}, view_qpc{0};
    uint64_t qpc_freq = 0;
    bool full_logged = false;
    bool lb_skate = false;   // tick: skating when LB went down (the card type holds until LB is released)
};

State& S() {
    static State s;
    return s;
}

void tick_log(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[512];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] legend: ") + buf);
}

// Window thread: queued, written by the tick.
void queue_log(const char* fmt, ...) {
    char buf[512];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    Shared& sh = SH();
    std::lock_guard<std::mutex> lk(sh.log_mx);
    if (sh.logs.size() >= kMaxQueuedLogs) {
        ++sh.dropped;
        return;
    }
    sh.logs.emplace_back(buf);
}

void drain_log() {
    State& s = S();
    Shared& sh = SH();
    std::vector<std::string> v;
    size_t dropped = 0;
    {
        std::lock_guard<std::mutex> lk(sh.log_mx);
        v.swap(sh.logs);
        dropped = sh.dropped;
        sh.dropped = 0;
    }
    if (!s.host) return;
    for (const auto& l : v) vise::Host(s.host).log(VISE_LOG_INFO, "[skate] legend: " + l);
    if (dropped) tick_log(VISE_LOG_WARN, "%zu window-thread lines dropped (queue full)", dropped);
}

std::string ini_str(const std::wstring& ini, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[128] = {};
    GetPrivateProfileStringW(L"skate", key, def, buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(*p < 128 ? static_cast<char>(*p) : '?');
    while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
    return out;
}

float ini_f(const std::wstring& ini, const wchar_t* key, float def, float lo, float hi) {
    const std::string v = ini_str(ini, key, L"");
    if (v.empty()) return def;
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    if (end == v.c_str() || !std::isfinite(d)) return def;
    return std::clamp(static_cast<float>(d), lo, hi);
}

// =================================================================================================================
// window thread: game window tracking (vise-menu overlay_d3d11.cpp technique, reduced)
// =================================================================================================================

struct EnumCtx {
    DWORD pid = 0;
    HWND self = nullptr;
    HWND best_unowned = nullptr, best_any = nullptr;
    long long area_unowned = 0, area_any = 0;
};

BOOL CALLBACK enum_proc(HWND hwnd, LPARAM lp) {
    auto* c = reinterpret_cast<EnumCtx*>(lp);
    if (hwnd == c->self || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != c->pid) return TRUE;
    if (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) return TRUE;
    constexpr LONG_PTR kExcluded =
        WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP;
    if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & kExcluded) return TRUE;  // overlays (vise-menu's, ours), helpers
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
    RECT rc{};
    if (!GetClientRect(hwnd, &rc)) return TRUE;
    const long long w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w < 320 || h < 240) return TRUE;
    const long long a = w * h;
    if (a > c->area_any) c->area_any = a, c->best_any = hwnd;
    if (!GetWindow(hwnd, GW_OWNER) && a > c->area_unowned) c->area_unowned = a, c->best_unowned = hwnd;
    return TRUE;
}

HWND find_game_window(HWND self) {
    EnumCtx c;
    c.pid = GetCurrentProcessId();
    c.self = self;
    EnumWindows(enum_proc, reinterpret_cast<LPARAM>(&c));
    return c.best_unowned ? c.best_unowned : c.best_any;
}

bool process_foreground() {
    const HWND fg = GetForegroundWindow();
    if (!fg || IsIconic(fg)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

bool client_screen_rect(HWND hwnd, RECT& out) {
    RECT c{};
    if (!GetClientRect(hwnd, &c)) return false;
    POINT tl{c.left, c.top}, br{c.right, c.bottom};
    if (!ClientToScreen(hwnd, &tl) || !ClientToScreen(hwnd, &br) || br.x <= tl.x || br.y <= tl.y) return false;
    out = {tl.x, tl.y, br.x, br.y};
    return true;
}

void thread_dpi_aware() {
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (!u) return;
    using Fn = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);
    auto f = reinterpret_cast<Fn>(GetProcAddress(u, "SetThreadDpiAwarenessContext"));
    if (f && !f(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) f(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
}

LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, m, w, l);
}

// =================================================================================================================
// window thread: drawing (premultiplied BGRA, top-down)
// =================================================================================================================

struct Rgb {
    float r, g, b;
};
constexpr Rgb kSurf{.24f,.94f,.91f}, kRose{1.f,.28f,.58f}, kNight{.045f,.055f,.125f};
constexpr Rgb kPanel{0.024f, 0.045f, 0.055f}, kBand{0.06f, 0.26f, 0.30f}, kArmOff{0.42f, 0.42f, 0.46f},
              kArmOwn{0.92f, 0.92f, 0.94f}, kAccent{0.79f, 1.f, 0.14f}, kGood{0.45f, 0.92f, 0.45f},
              kBad{1.0f, 0.45f, 0.35f}, kText{0.96f, 0.96f, 0.96f}, kTrack{0.30f, 0.30f, 0.34f};

struct Canvas {
    int w = 0, h = 0;
    uint8_t* px = nullptr;  // BGRA premultiplied
    void over(int x, int y, Rgb c, float a) {
        if (x < 0 || y < 0 || x >= w || y >= h || a <= 0.0f) return;
        a = std::min(a, 1.0f);
        uint8_t* p = px + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
        const float k = 1.0f - a;
        p[0] = static_cast<uint8_t>(std::clamp(c.b * a * 255.0f + p[0] * k, 0.0f, 255.0f));
        p[1] = static_cast<uint8_t>(std::clamp(c.g * a * 255.0f + p[1] * k, 0.0f, 255.0f));
        p[2] = static_cast<uint8_t>(std::clamp(c.r * a * 255.0f + p[2] * k, 0.0f, 255.0f));
        p[3] = static_cast<uint8_t>(std::clamp(a * 255.0f + p[3] * k, 0.0f, 255.0f));
    }
    // Anti-aliased rounded rectangle (signed distance per pixel centre).
    void rrect(float x0, float y0, float x1, float y1, float rad, Rgb c, float alpha) {
        if (x1 <= x0 || y1 <= y0) return;
        rad = std::min({rad, (x1 - x0) * 0.5f, (y1 - y0) * 0.5f});
        const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        const float hx = (x1 - x0) * 0.5f - rad, hy = (y1 - y0) * 0.5f - rad;
        const int ix0 = std::max(0, static_cast<int>(std::floor(x0)) - 1), ix1 = std::min(w - 1, static_cast<int>(x1) + 1);
        const int iy0 = std::max(0, static_cast<int>(std::floor(y0)) - 1), iy1 = std::min(h - 1, static_cast<int>(y1) + 1);
        for (int y = iy0; y <= iy1; ++y)
            for (int x = ix0; x <= ix1; ++x) {
                const float qx = std::fabs(x + 0.5f - cx) - hx, qy = std::fabs(y + 0.5f - cy) - hy;
                const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
                const float d = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - rad;
                const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                if (cov > 0.0f) over(x, y, c, cov * alpha);
            }
    }
    // 2026-12-09 cardstyle: rectangle with its own radius per corner (top-left, top-right, bottom-right, bottom-left),
    // so pieces that touch (slot box | panel | bottom bar) meet with square edges.
    void rrect4(float x0, float y0, float x1, float y1, float rtl, float rtr, float rbr, float rbl, Rgb c, float alpha) {
        if (x1 <= x0 || y1 <= y0) return;
        const float lim = std::min((x1 - x0) * 0.5f, (y1 - y0) * 0.5f);
        rtl = std::min(rtl, lim), rtr = std::min(rtr, lim), rbr = std::min(rbr, lim), rbl = std::min(rbl, lim);
        const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        const int ix0 = std::max(0, static_cast<int>(std::floor(x0)) - 1), ix1 = std::min(w - 1, static_cast<int>(x1) + 1);
        const int iy0 = std::max(0, static_cast<int>(std::floor(y0)) - 1), iy1 = std::min(h - 1, static_cast<int>(y1) + 1);
        for (int y = iy0; y <= iy1; ++y)
            for (int x = ix0; x <= ix1; ++x) {
                const float fx = x + 0.5f, fy = y + 0.5f;
                const float rad = fx < cx ? (fy < cy ? rtl : rbl) : (fy < cy ? rtr : rbr);
                const float hx = (x1 - x0) * 0.5f - rad, hy = (y1 - y0) * 0.5f - rad;
                const float qx = std::fabs(fx - cx) - hx, qy = std::fabs(fy - cy) - hy;
                const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
                const float d = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - rad;
                const float cov = std::clamp(0.5f - d, 0.0f, 1.0f);
                if (cov > 0.0f) over(x, y, c, cov * alpha);
            }
    }
};

// 2026-12-09 cardstyle: signed distance of a rounded box (half sizes hx, hy, corner radius r) at local (u, v).
float sd_rbox(float u, float v, float hx, float hy, float r) {
    const float qx = std::fabs(u) - hx + r, qy = std::fabs(v) - hy + r;
    const float ox = std::max(qx, 0.0f), oy = std::max(qy, 0.0f);
    return std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
}

// 2026-12-09 cardstyle: the slot box icon, a skateboard seen from above, lying diagonally (tail bottom-left, nose
// top-right) in a square of side a centred at (cx, cy): deck (a stadium with a soft cross gradient), trucks' hanger
// stubs and four wheels showing past its edges, four bolt dots per truck. Grey / light grey like the game's item
// icons (pill bottle, syringe). No game texture: none of the archive / strings / runtime name lists has a skateboard
// UI icon (searched "skate", "skateboard", "deck" 2026-12-09); drawn as anti-aliased signed distances, any size.
void skateboard_icon(Canvas& cv, float cx, float cy, float a, float alpha = 1.0f) {  // preview: + alpha
    constexpr float kAng = -0.66f;  // about -38 degrees: deck axis points up-right (screen y is down)
    const float cu = std::cos(kAng), su = std::sin(kAng);
    const float hl = 0.59f * a, hw = 0.135f * a;            // deck half length / half width
    const float tu = 0.60f * hl;                             // trucks at +-tu along the deck
    const float wu = 0.075f * a, wv = 0.06f * a, wr = 0.03f * a;  // wheel half sizes, radius
    const float wvc = hw + 0.045f * a;                       // wheel centre off the deck axis
    const float ext = hl + 0.02f * a;
    const int x0 = std::max(0, static_cast<int>(cx - ext) - 2), x1 = std::min(cv.w - 1, static_cast<int>(cx + ext) + 2);
    const int y0 = std::max(0, static_cast<int>(cy - ext) - 2), y1 = std::min(cv.h - 1, static_cast<int>(cy + ext) + 2);
    constexpr Rgb kWheel{0.42f, 0.42f, 0.43f}, kHanger{0.50f, 0.50f, 0.51f}, kEdge{0.16f, 0.16f, 0.17f},
                  kBolt{0.36f, 0.36f, 0.37f};
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            const float u = dx * cu + dy * su, v = -dx * su + dy * cu;  // u along the deck, v across
            const float au = std::fabs(u), av = std::fabs(v);
            // wheels + hanger stubs (under the deck)
            const float dw = sd_rbox(au - tu, av - wvc, wu, wv, wr);
            const float dh = sd_rbox(au - tu, v, 0.022f * a, wvc, 0.01f * a);
            if (const float c = std::clamp(0.5f - dh, 0.0f, 1.0f); c > 0.0f) cv.over(x, y, kHanger, (c * 0.9f) * alpha);
            if (const float c = std::clamp(0.5f - dw, 0.0f, 1.0f); c > 0.0f) cv.over(x, y, kWheel, (c * 0.95f) * alpha);
            // deck: a thin dark rim, then the light top with a soft gradient across (lighter in the middle)
            const float dd = sd_rbox(u, v, hl, hw, hw);
            if (const float c = std::clamp(1.5f - dd, 0.0f, 1.0f); c > 0.0f) cv.over(x, y, kEdge, (c * 0.55f) * alpha);
            if (const float c = std::clamp(-0.5f - dd, 0.0f, 1.0f); c > 0.0f) {
                const float t = std::clamp(av / hw, 0.0f, 1.0f);
                const float g = 0.60f - 0.12f * t * t;
                cv.over(x, y, Rgb{g, g, g + 0.01f}, c * 0.88f * alpha);
            }
            // kicktail creases and bolts
            const float kt = hl - 1.05f * hw;
            if (const float c = std::clamp(0.6f - std::fabs(au - kt), 0.0f, 1.0f) * std::clamp(-1.0f - dd, 0.0f, 1.0f); c > 0.0f)
                cv.over(x, y, kBolt, (c * 0.5f) * alpha);
            const float bu = std::fabs(au - tu) - 0.035f * a, bv = av - 0.05f * a;
            const float db = std::sqrt(bu * bu + bv * bv) - 0.016f * a;
            if (const float c = std::clamp(0.5f - db, 0.0f, 1.0f); c > 0.0f) cv.over(x, y, kBolt, (c * 0.9f) * alpha);
        }
}

// 2026-12-09 preview: model thumbnails (notes/2026-12-09-pad-menu.md, "Model preview"). skate_previews.bin (loaded at
// startup by skate_data.cpp; 2026-12-09 runtime-data: no longer compiled in) holds one 128 x 128 straight-alpha RGBA
// PNG per board / ramp model, rendered offline from the model's own mesh + texture (tools/gen/gen_skate_previews.py);
// no file = no images = the skateboard icon everywhere. Each is decoded once, on first use, with WIC on the window thread (COM is
// initialised there by thread_entry) into premultiplied BGRA; a failed decode is logged once and the icon stays.
struct Thumb {
    int w = 0, h = 0;
    std::vector<uint8_t> px;  // premultiplied BGRA, top-down
};
struct ThumbCache {
    IWICImagingFactory* wic = nullptr;
    bool wic_failed = false;
    std::vector<Thumb> th;      // one per preview_data::images() entry (sized on first use)
    std::vector<int8_t> state;  // 0 not tried, 1 decoded, -1 failed
    uint32_t decoded = 0;
};
ThumbCache& TC() {
    static ThumbCache c;
    return c;
}

bool wic_decode(IWICImagingFactory* f, const unsigned char* png, uint32_t len, Thumb& out) {
    IWICStream* st = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* fr = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    if (SUCCEEDED(f->CreateStream(&st)) && SUCCEEDED(st->InitializeFromMemory(const_cast<BYTE*>(png), len)) &&
        SUCCEEDED(f->CreateDecoderFromStream(st, nullptr, WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &fr)) && SUCCEEDED(f->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(fr, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom))) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 1024 && h <= 1024) {
            out.w = static_cast<int>(w);
            out.h = static_cast<int>(h);
            out.px.assign(static_cast<size_t>(w) * h * 4u, 0);
            ok = SUCCEEDED(conv->CopyPixels(nullptr, w * 4u, static_cast<UINT>(out.px.size()), out.px.data()));
        }
    }
    if (conv) conv->Release();
    if (fr) fr->Release();
    if (dec) dec->Release();
    if (st) st->Release();
    return ok;
}

// The decoded thumbnail for a key ("board:surf"), or null (no image for it: the plain skateboard; decode failed).
const Thumb* thumb(const char* key) {
    if (!key || !key[0]) return nullptr;
    ThumbCache& c = TC();
    const std::vector<preview_data::Image>& imgs = preview_data::images();  // empty without skate_previews.bin
    if (c.state.size() != imgs.size()) c.th.assign(imgs.size(), Thumb{}), c.state.assign(imgs.size(), 0);
    for (size_t i = 0; i < imgs.size(); ++i) {
        if (std::strcmp(imgs[i].key, key) != 0) continue;
        if (c.state[i] == 0) {
            c.state[i] = -1;
            if (!c.wic && !c.wic_failed) {
                const HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&c.wic));
                if (FAILED(hr)) {
                    c.wic = nullptr;
                    c.wic_failed = true;
                    queue_log("preview: WIC factory failed (hr 0x%08lX): the slot keeps the skateboard icon", static_cast<unsigned long>(hr));
                }
            }
            if (c.wic && wic_decode(c.wic, imgs[i].png, imgs[i].len, c.th[i])) {
                c.state[i] = 1;
                if (c.decoded++ < 3) queue_log("preview: decoded '%s' (%d x %d)", key, c.th[i].w, c.th[i].h);
            } else if (c.wic) {
                queue_log("preview: decoding '%s' failed: the icon instead", key);
            }
        }
        return c.state[i] == 1 ? &c.th[i] : nullptr;
    }
    return nullptr;
}

void thumbs_release() {
    ThumbCache& c = TC();
    if (c.wic) c.wic->Release(), c.wic = nullptr;
}

// Draws a thumbnail as a size x size square centred at (cx, cy) with the given alpha: each pixel averages n x n
// bilinear taps over its source footprint (n = ceil(source px per pixel), so a 128 px image drawn at 64 does not alias).
void draw_thumb(Canvas& cv, const Thumb& t, float cx, float cy, float size, float alpha) {
    if (alpha <= 0.0f || size < 2.0f || t.w <= 0 || t.h <= 0) return;
    const float k = static_cast<float>(t.w) / size;
    const int n = std::clamp(static_cast<int>(std::ceil(k)), 1, 4);
    const float left = cx - size * 0.5f, top = cy - size * 0.5f;
    const int x0 = std::max(0, static_cast<int>(std::floor(left))), x1 = std::min(cv.w - 1, static_cast<int>(std::ceil(left + size)));
    const int y0 = std::max(0, static_cast<int>(std::floor(top))), y1 = std::min(cv.h - 1, static_cast<int>(std::ceil(top + size)));
    auto texel = [&](int x, int y, int c) {
        x = std::clamp(x, 0, t.w - 1), y = std::clamp(y, 0, t.h - 1);
        return static_cast<float>(t.px[(static_cast<size_t>(y) * static_cast<size_t>(t.w) + static_cast<size_t>(x)) * 4u + static_cast<size_t>(c)]);
    };
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            float acc[4] = {0, 0, 0, 0};
            for (int sy = 0; sy < n; ++sy)
                for (int sx = 0; sx < n; ++sx) {
                    const float u = (x + (sx + 0.5f) / n - left) * k - 0.5f, v = (y + (sy + 0.5f) / n - top) * k - 0.5f;
                    if (u < -0.5f || v < -0.5f || u > t.w - 0.5f || v > t.h - 0.5f) continue;
                    const int iu = static_cast<int>(std::floor(u)), iv = static_cast<int>(std::floor(v));
                    const float fu = u - iu, fv = v - iv;
                    for (int c = 0; c < 4; ++c)
                        acc[c] += (texel(iu, iv, c) * (1 - fu) + texel(iu + 1, iv, c) * fu) * (1 - fv) +
                                  (texel(iu, iv + 1, c) * (1 - fu) + texel(iu + 1, iv + 1, c) * fu) * fv;
                }
            const float a = acc[3] / (255.0f * n * n);
            if (a <= 0.002f) continue;
            const float d = 1.0f / (acc[3]);  // premultiplied -> straight colour (0..1)
            cv.over(x, y, Rgb{acc[2] * d, acc[1] * d, acc[0] * d}, a * alpha);
        }
}

// D-pad cross centred at (cx, cy), size sz; the row's own arm lit (accent when pressed / flashing).
void dpad(Canvas& cv, float cx, float cy, float sz, Arm own, Rgb own_col) {
    const float hw = sz * 0.19f, hl = sz * 0.5f, r = sz * 0.07f;
    cv.rrect(cx - hw, cy - hl, cx + hw, cy + hl, r, kArmOff, 0.95f);
    cv.rrect(cx - hl, cy - hw, cx + hl, cy + hw, r, kArmOff, 0.95f);
    const float in = hw * 0.9f;  // the lit arm stops short of the centre
    switch (own) {
        case kUp: cv.rrect(cx - hw, cy - hl, cx + hw, cy - in, r, own_col, 1.0f); break;
        case kDown: cv.rrect(cx - hw, cy + in, cx + hw, cy + hl, r, own_col, 1.0f); break;
        case kLeft: cv.rrect(cx - hl, cy - hw, cx - in, cy + hw, r, own_col, 1.0f); break;
        case kRight: cv.rrect(cx + in, cy - hw, cx + hl, cy + hw, r, own_col, 1.0f); break;
    }
}

// 2026-12-09 quickmenu: an Xbox face button (filled circle in its colour; the letter is drawn as text)
void face(Canvas& cv, float cx, float cy, float sz, Arm a, bool lit, bool dim) {
    static const Rgb kFaceRgb[4] = {{0.33f, 0.70f, 0.25f}, {0.85f, 0.22f, 0.20f}, {0.20f, 0.45f, 0.90f}, {0.95f, 0.75f, 0.10f}};
    const Rgb c = a >= kStickL ? Rgb{0.42f, 0.44f, 0.50f} : kFaceRgb[(a - kFaceA) & 3];  // sticks: grey
    const float r = sz * 0.5f;
    if (lit) cv.rrect(cx - r - 1.5f, cy - r - 1.5f, cx + r + 1.5f, cy + r + 1.5f, r + 1.5f, kAccent, 1.0f);
    cv.rrect(cx - r, cy - r, cx + r, cy + r, r, c, dim ? 0.45f : 1.0f);
}

// Scalable line art on the overlay canvas, independent of installed symbol fonts.
void ps_button(Canvas& cv,float x,float y,float size,int button){
    const float radius=size*.49f;
    cv.rrect(x-radius,y-radius,x+radius,y+radius,radius,{.09f,.11f,.15f},1.f);
    const Rgb ink[]={{.50f,.77f,1.f},{1.f,.48f,.44f},{1.f,.61f,.83f},{.35f,.95f,.79f}};
    const float w=std::max(1.4f,size*.084f);
    auto segment=[&](float ax,float ay,float bx,float by){
        int n=int(std::ceil(size*1.6f));
        for(int i=0;i<=n;i++){
            float t=float(i)/n;
            float px=x+size*(ax+(bx-ax)*t),py=y+size*(ay+(by-ay)*t);
            cv.rrect(px-w*.5f,py-w*.5f,px+w*.5f,py+w*.5f,w*.5f,ink[button-1],1.f);
        }
    };
    switch(button){
        case 1:segment(-.22f,-.22f,.22f,.22f);segment(-.22f,.22f,.22f,-.22f);break;
        case 2:{
            float r=size*.29f;
            cv.rrect(x-r,y-r,x+r,y+r,r,ink[1],1.f); r-=w;
            cv.rrect(x-r,y-r,x+r,y+r,r,{.09f,.11f,.15f},1.f);break;
        }
        case 3:{
            float r=size*.25f;
            cv.rrect(x-r,y-r,x+r,y+r,1.f,ink[2],1.f); r-=w;
            cv.rrect(x-r,y-r,x+r,y+r,.5f,{.09f,.11f,.15f},1.f);break;
        }
        case 4:segment(0,-.30f,.28f,.20f);segment(.28f,.20f,-.28f,.20f);segment(-.28f,.20f,0,-.30f);break;
    }
}

struct Gdi {
    HDC screen = nullptr;
    HDC cv_dc = nullptr, mask_dc = nullptr;
    HBITMAP cv_bmp = nullptr, mask_bmp = nullptr;
    HGDIOBJ cv_old = nullptr, mask_old = nullptr, font_old = nullptr;
    uint8_t* cv_bits = nullptr;
    uint8_t* mask_bits = nullptr;
    int w = 0, h = 0;
    HFONT font = nullptr;
    int font_px = 0;

    void free_bitmaps() {
        if (cv_dc && cv_old) SelectObject(cv_dc, cv_old);
        if (mask_dc && mask_old) SelectObject(mask_dc, mask_old);
        cv_old = mask_old = nullptr;
        if (cv_bmp) DeleteObject(cv_bmp);
        if (mask_bmp) DeleteObject(mask_bmp);
        cv_bmp = mask_bmp = nullptr;
        cv_bits = mask_bits = nullptr;
        w = h = 0;
    }
    void free_all() {
        free_bitmaps();
        if (mask_dc && font_old) SelectObject(mask_dc, font_old);
        font_old = nullptr;
        if (font) DeleteObject(font);
        font = nullptr;
        if (cv_dc) DeleteDC(cv_dc);
        if (mask_dc) DeleteDC(mask_dc);
        cv_dc = mask_dc = nullptr;
        if (screen) ReleaseDC(nullptr, screen);
        screen = nullptr;
    }
    bool init() {
        screen = GetDC(nullptr);
        if (!screen) return false;
        cv_dc = CreateCompatibleDC(screen);
        mask_dc = CreateCompatibleDC(screen);
        return cv_dc && mask_dc;
    }
    bool ensure_font(int px) {
        if (font && font_px == px) return true;
        HFONT f = CreateFontW(-px, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                              CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        if (!f) return false;
        HGDIOBJ old = SelectObject(mask_dc, f);
        if (!font_old) font_old = old;
        if (font) DeleteObject(font);
        font = f;
        font_px = px;
        return true;
    }
    static HBITMAP dib(HDC dc, int w, int h, uint8_t*& bits) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;  // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* p = nullptr;
        HBITMAP b = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
        bits = static_cast<uint8_t*>(p);
        return b;
    }
    bool ensure_size(int nw, int nh) {
        if (cv_bmp && w == nw && h == nh) return true;
        free_bitmaps();
        cv_bmp = dib(cv_dc, nw, nh, cv_bits);
        mask_bmp = dib(mask_dc, nw, nh, mask_bits);
        if (!cv_bmp || !mask_bmp || !cv_bits || !mask_bits) return free_bitmaps(), false;
        cv_old = SelectObject(cv_dc, cv_bmp);
        mask_old = SelectObject(mask_dc, mask_bmp);
        w = nw;
        h = nh;
        return true;
    }
};

std::wstring widen(const char* s) {
    wchar_t buf[64] = {};
    MultiByteToWideChar(CP_UTF8, 0, s, -1, buf, static_cast<int>(std::size(buf)) - 1);
    return buf;
}

struct Layout {
    float s = 1.0f;
    int w = 0, h = 0;
    float pad = 8, rowh = 20, glyph = 14, gap = 8;
    int font_px = 15;
    // 2026-12-09 padmenu: tab strip (below the rows): top, height, inner text padding, gap between tabs
    float tab_y = 0, tab_h = 0, tab_pad = 0, tab_gap = 0;
    // 2026-12-09 cardstyle: ox = panel's left edge (slot box width, 0 without it), rows_y = top of the first row,
    // tab_x0 = left of the first tab; with the slot box: body_h = height above the bottom bar, bar_h = bar height
    float ox = 0, rows_y = 0, tab_x0 = 0, slot = 0, body_h = 0, bar_h = 0;
    // 2026-12-09 cardstyle2: wheel mode (slot + the start hint under it only): hint centre y, glyph radius, text left,
    // text width; icon = the fixed icon size (0.70 x the square body), drawn bottom-aligned (centred in the bottom
    // square of the slot box) so it does not move between pages
    bool wheel = false;
    float hint_cy = 0, hint_r = 0, hint_tx = 0, hint_tw = 0, icon = 0;
    // 2026-12-09 preview: thumbnail side (0 = no preview: the icon in the bottom square), centred in the slot body
    float thumb = 0;
    // 2026-12-09 forge2: editor layout: rows row0 .. row0 + nvis - 1 are drawn (scroll); main_w = the main card's width
    // (the window also holds the side card: side_x .. side_x + side_w, bottom-aligned, side_h tall)
    int row0 = 0, nvis = -1;
    float main_w = 0, side_x = 0, side_w = 0, side_h = 0;
    // 2026-12-10 (user): shortcut-only pages (no list rows) that don't fit flow into 2 columns of col_n rows (no scroll)
    int cols = 1, col_n = 0;
    float col_w = 0;
    bool keys = false;  // 2026-12-11 lb-menu: kModeKeys: floating text + glyph column, no panel
};

// 2026-12-09 padmenu: text width of a tab label with the current font (0 when it can't be measured)
int text_w(Gdi& g, const char* s) {
    const std::wstring t = widen(s);
    SIZE sz{};
    return GetTextExtentPoint32W(g.mask_dc, t.c_str(), static_cast<int>(t.size()), &sz) ? static_cast<int>(sz.cx) : 0;
}

bool no_glyph(Arm a) { return a == kTitle || a == kHint; }  // 2026-12-09 padmenu: rows that start at the left pad

// Size of the panel for this frame at scale s (text measured with the font).
Layout measure(Gdi& g, const Frame& f, float s, int client_w) {
    Layout L;
    L.s = s;
    L.pad = 8 * s;
    L.rowh = 21 * s;
    L.glyph = 14 * s;
    L.gap = 8 * s;
    L.font_px = std::max(9, static_cast<int>(std::lround(15 * s)));
    if (f.mode == kModeKeys) {  // 2026-12-11 lb-menu: the LB-hold key list: a bigger font, a glyph column, no panel
        L.keys = true;
        L.rowh = 32 * s;
        L.glyph = 26 * s;
        L.gap = 14 * s;
        L.font_px = std::max(11, static_cast<int>(std::lround(19 * s)));
        int lw = 0;
        if (g.ensure_font(L.font_px))
            for (int i = 0; i < f.nrows; ++i) lw = std::max(lw, text_w(g, f.rows[i].text));
        L.w = static_cast<int>(std::ceil(L.pad * 2 + lw + L.gap + 102*s));
        L.h = static_cast<int>(std::ceil(L.pad * 2 + L.rowh * std::max<int>(1, f.nrows)));
        L.rows_y = L.pad;
        return L;
    }
    if (f.mode == kModeMenu) {  // 2026-12-11 lb-menu: the skate menu: no slot box, half the screen wide, fixed height
        L.w = std::max(static_cast<int>(std::lround(client_w * 0.5f)), static_cast<int>(std::lround(200 * s)));
        L.h = static_cast<int>(std::round(S().editor_h.load() * s));
        if(f.playhead>=0){
            int content = 0;
            for(int j=0;j<f.nrows;++j)
                content = std::max(content,text_w(g,f.rows[j].text)+int((f.rows[j].replay_button?76:24)*s));
            L.w = std::min(client_w, std::max(int(318*s),int(2*L.pad)+content));
            L.glyph=18*s;
            L.rowh=24*s;
            L.h=int(std::ceil(2*L.pad+L.rowh*f.nrows+18*s));
        }
        L.body_h = static_cast<float>(L.h) - (f.playhead>=0 ? 14*s : 0);
        const int fit = std::max(1, static_cast<int>((L.body_h - 2 * L.pad) / L.rowh));
        L.nvis = std::min<int>(fit, f.nrows);
        L.row0 = std::clamp((f.highlight >= 0 ? f.highlight : 0) - L.nvis / 2, 0, std::max(0, f.nrows - L.nvis));
        L.rows_y = std::round((L.body_h - L.rowh * std::max(1, L.nvis)) * 0.5f);
        return L;
    }
    int tw = 0;
    if (g.ensure_font(L.font_px)) {
        for (int i = 0; i < f.nrows; ++i) {
            const std::wstring t = widen(f.rows[i].text);
            SIZE sz{};
            int extra = 0;  // 2026-12-09 quickmenu: a title row starts at the glyph column
            if (no_glyph(f.rows[i].arm)) extra = -static_cast<int>(L.glyph + L.gap);
            if (GetTextExtentPoint32W(g.mask_dc, t.c_str(), static_cast<int>(t.size()), &sz))
                tw = std::max(tw, static_cast<int>(sz.cx) + extra);
        }
    }
    // Fixed minimum width (~200 px at 1080p) so the panel does not jump when the flash text changes.
    L.w = std::max(static_cast<int>(std::ceil(L.pad * 2 + L.glyph + L.gap + tw + 2 * s)), static_cast<int>(200 * s));
    L.h = static_cast<int>(std::ceil(L.pad * 2 + L.rowh * std::max<int>(1, f.nrows)));
    L.rows_y = L.pad;
    L.tab_pad = 7 * s;
    L.tab_gap = 3 * s;
    float strip = 0;
    for (int i = 0; i < f.ntabs && i < kMaxTabs; ++i) strip += text_w(g, f.tabs[i]) + 2 * L.tab_pad + (i ? L.tab_gap : 0);
    if (S().slot_on) {
        // 2026-12-09 cardstyle: [slot box | panel] over one bottom bar (slot label, then the tabs). The slot box is
        // square (slot_px at 1080p) unless the panel is taller: then both take the panel's height (same top / bottom).
        L.slot = std::round(S().slot_px * s);
        L.bar_h = std::round(31 * s);  // 2026-12-09 cardstyle2: 30 -> 31 (the game's bar, measured)
        L.slot = std::max(L.slot, std::ceil(text_w(g, S().slot_label) + 2 * L.pad));
        if (f.bar_text[0])  // 2026-12-09 cardstyle3: glyph + "Stop" in the bar under the slot
            L.slot = std::max(L.slot, std::ceil(L.glyph + L.gap + text_w(g, f.bar_text) + 2 * L.pad));
        L.icon = (L.slot - L.bar_h) * 0.70f;
        if (f.mode == kModeWheel) {
            // 2026-12-09 cardstyle2: only the slot (square) and, below it in the game's X / Y glyph row, a round
            // d-pad glyph centred under the slot with its text to the right (one row: rows[0])
            L.wheel = true;
            L.body_h = L.slot - L.bar_h;
            L.hint_r = std::round(14 * s);
            L.hint_cy = L.slot + std::round(S().hint_dy * s);
            L.hint_tx = L.slot * 0.5f + L.hint_r + 8 * s;
            // 2026-12-09 cardstyle3: the start hint is the glyph alone (no text); text only for the position editor
            L.hint_tw = f.nrows && f.rows[0].text[0] ? static_cast<float>(text_w(g, f.rows[0].text)) : 0.0f;
            L.w = static_cast<int>(std::ceil(L.hint_tw > 0 ? std::max(L.slot, L.hint_tx + L.hint_tw + 8 * s) : L.slot));
            L.h = static_cast<int>(std::ceil(L.hint_cy + L.hint_r + 2 * s));
            L.rows_y = static_cast<float>(L.h);  // no panel rows
            return L;
        }
        // 2026-12-09 preview: the highlighted model's thumbnail, centred in the slot body; the slot widens and the body
        // grows to fit it (with a 5 px margin at 1080p); the icon keeps its size
        if (S().preview_on && f.preview[0]) {
            L.thumb = std::round(S().preview_px * s);
            L.slot = std::max(L.slot, L.thumb + 2 * std::round(5 * s));
        }
        const float tg = f.tab_glyph ? L.glyph + L.gap : 0.0f;  // 2026-12-09 cardstyle4: next-page glyph before the tabs
        const int panel_w = std::max(L.w, f.ntabs || f.tab_glyph ? static_cast<int>(std::ceil(L.pad * 2 + tg + strip)) : 0);
        const float content_h = L.pad * 2 + L.rowh * std::max<int>(1, f.nrows);
        L.body_h = std::max({L.slot - L.bar_h, std::ceil(content_h), L.thumb > 0.0f ? L.thumb + 2 * std::round(5 * s) : 0.0f});
        L.rows_y = std::round((L.body_h - L.rowh * std::max<int>(1, f.nrows)) * 0.5f);  // rows centred in the body
        L.ox = L.slot;
        L.w = static_cast<int>(L.slot) + panel_w;
        L.h = static_cast<int>(L.body_h + L.bar_h);
        L.tab_h = L.bar_h - 8 * s;
        L.tab_y = L.body_h + 4 * s;
        L.tab_x0 = L.ox + L.pad + tg;
        if (f.ed || f.mode == kModeSkate) {  // 2026-12-09 (user): every skate card page, not only the editor
            // 2026-12-09 forge2: the editor card has a fixed height (legend_editor_h at 1080p: the minimap's), the list
            // scrolls (the highlighted row kept in the middle when it can be), a thin scroll bar on the panel's right
            const float total = std::round(S().editor_h.load() * s);
            L.body_h = std::max(total - L.bar_h, L.thumb > 0.0f ? L.thumb + 2 * std::round(5 * s) : L.slot - L.bar_h);
            const int fit = std::max(1, static_cast<int>((L.body_h - 2 * L.pad) / L.rowh));
            bool list = false;
            for (int i = 0; i < f.nrows; ++i) list = list || f.rows[i].arm == kItem;
            if (!list && !f.ed && f.nrows > fit) {  // 2026-12-10 (user): shortcut hints side by side, no scrolling
                L.cols = 2;
                L.col_n = (f.nrows + 1) / 2;
                L.col_w = std::ceil(L.pad + L.glyph + L.gap + tw + 2 * s);
            }
            L.nvis = std::min<int>(fit, L.cols == 2 ? L.col_n : f.nrows);
            const int hl = f.highlight >= 0 ? f.highlight : 0;
            L.row0 = L.cols == 2 ? 0 : std::clamp(hl - L.nvis / 2, 0, std::max(0, f.nrows - L.nvis));
            L.rows_y = std::round((L.body_h - L.rowh * std::max(1, L.nvis)) * 0.5f);
            const float sb = L.cols == 1 && L.nvis < f.nrows ? std::round(6 * s) : 0.0f;
            const int pw2 = L.cols == 2 ? std::max(panel_w, static_cast<int>(std::ceil(2 * L.col_w + L.pad))) : panel_w;
            L.main_w = L.slot + pw2 + sb;
            L.h = static_cast<int>(L.body_h + L.bar_h);
            L.tab_y = L.body_h + 4 * s;
            // the side card: status / face rows / hints, bottom-aligned with the main card, at most its height
            int stw = 0;
            for (int i = 0; i < f.side_n && i < 8; ++i) {
                int extra = no_glyph(f.side[i].arm) ? 0 : static_cast<int>(L.glyph + L.gap);
                stw = std::max(stw, text_w(g, f.side[i].text) + extra);
            }
            if (f.side_n) {
                L.side_x = L.main_w + std::round(8 * s);
                L.side_w = std::max(std::ceil(L.pad * 2 + stw + 2 * s), std::round(150 * s));
                if (f.ed) L.side_x = std::max(L.side_x, std::floor(client_w*.97f-L.side_w));
                L.side_h = std::min(static_cast<float>(L.h), std::ceil(L.pad * 2 + L.rowh * f.side_n));
                L.w = static_cast<int>(std::ceil(L.side_x + L.side_w));
            } else {
                L.w = static_cast<int>(std::ceil(L.main_w));
            }
        }
    } else if (f.ntabs) {  // 2026-12-09 padmenu: one row of tabs under the rows; the panel is at least as wide as the strip
        L.tab_h = L.rowh;
        L.tab_y = L.pad + L.rowh * std::max<int>(1, f.nrows) + 3 * s;
        L.tab_x0 = L.pad;
        L.w = std::max(L.w, static_cast<int>(std::ceil(L.pad * 2 + strip)));
        L.h = static_cast<int>(std::ceil(L.tab_y + L.tab_h + L.pad));
    }
    return L;
}

// 2026-12-09 cardstyle: colours of the game's LB item slots (sampled from the user's 1440p capture over a dark scene:
// body ~(33, 34, 29), bottom bar ~(32, 32, 39), slightly blue; both let the scene's tint through).
constexpr Rgb kSlotBody{0.24f, 0.24f, 0.23f}, kSlotBar{0.14f, 0.14f, 0.19f};
constexpr float kSlotBodyA = 0.45f, kSlotBarA = 0.85f;

// 2026-12-09 cardstyle4: wheel slot animation state for one render: the slot drawn dy px lower (and the glyph gdy px),
// each part's alpha (applied per row band after drawing: the slot's rows, then the glyph's)
struct Anim {
    float dy = 0.0f, gdy = 0.0f, a_slot = 1.0f, a_glyph = 1.0f;
    // 2026-12-09 preview: the thumbnail to draw (null = the skateboard icon) and, while `fading`, the previous one
    // under it: old at 1 - mix, new at mix
    const Thumb* tnew = nullptr;
    const Thumb* told = nullptr;
    float mix = 1.0f;
    bool fading = false;
};

bool render(Gdi& g, const Frame& f, const Layout& L, const Anim& an = Anim{}) {
    if (!g.ensure_size(L.w, L.h) || !g.ensure_font(L.font_px)) return false;
    Canvas cv{L.w, L.h, g.cv_bits};
    std::memset(g.cv_bits, 0, static_cast<size_t>(L.w) * static_cast<size_t>(L.h) * 4u);
    std::memset(g.mask_bits, 0, static_cast<size_t>(L.w) * static_cast<size_t>(L.h) * 4u);
    const float s = L.s;
    const bool slot = L.slot > 0.0f;
    // text mask (white on black, grayscale AA) first; composited after the shapes
    SetBkMode(g.mask_dc, TRANSPARENT);
    SetTextColor(g.mask_dc, RGB(255, 255, 255));
    TEXTMETRICW tm{};
    GetTextMetricsW(g.mask_dc, &tm);
    if (L.wheel) {
        // 2026-12-09 cardstyle2: wheel mode: the slot box alone (square, 2 px corners) + the start hint under it
        const float r = 2 * s;
        // 2026-12-09 cardstyle4: the slot dy lower while it rises, the glyph gdy lower; both kept inside the window
        const float dy = std::clamp(std::round(an.dy), 0.0f, std::max(0.0f, L.h - L.slot));
        const float gdy = std::clamp(std::round(an.gdy), 0.0f, std::max(0.0f, L.h - (L.hint_cy + L.hint_r)));
        cv.rrect4(0, dy, L.slot, dy + L.body_h, r, r, 0, 0, kSlotBody, kSlotBodyA);
        cv.rrect4(0, dy + L.body_h, L.slot, dy + L.slot, 0, 0, r, r, kSlotBar, kSlotBarA);
        skateboard_icon(cv, L.slot * 0.5f, dy + L.body_h * 0.5f, L.icon);
        const std::wstring lab = widen(S().slot_label);
        SIZE lsz{};
        GetTextExtentPoint32W(g.mask_dc, lab.c_str(), static_cast<int>(lab.size()), &lsz);
        TextOutW(g.mask_dc, static_cast<int>(std::lround(L.slot * 0.5f - lsz.cx * 0.5f)),
                 static_cast<int>(std::lround(dy + L.body_h + (L.bar_h - tm.tmHeight) * 0.5f)), lab.c_str(),
                 static_cast<int>(lab.size()));
        if (f.nrows && an.a_glyph > 0.0f) {
            // round glyph like the game's X / Y buttons (light disc), a dark d-pad cross on it, the row's own arm lit;
            // the text on a dark pill so it reads over any scene
            const float gx = L.slot * 0.5f, cy = L.hint_cy + gdy;
            if (L.hint_tw > 0)
                cv.rrect(L.hint_tx - 6 * s, cy - 12 * s, L.hint_tx + L.hint_tw + 8 * s, cy + 12 * s, 12 * s, kPanel, 0.62f);
            cv.rrect(gx - L.hint_r, cy - L.hint_r, gx + L.hint_r, cy + L.hint_r, L.hint_r, Rgb{0.93f, 0.93f, 0.93f}, 0.95f);
            const Rgb own = f.highlight == 0 ? kAccent : Rgb{0.05f, 0.05f, 0.06f};
            const float sz = L.hint_r * 1.35f, hw = sz * 0.19f, hl = sz * 0.5f, rr = sz * 0.07f, in = hw * 0.9f;
            cv.rrect(gx - hw, cy - hl, gx + hw, cy + hl, rr, Rgb{0.42f, 0.42f, 0.44f}, 1.0f);
            cv.rrect(gx - hl, cy - hw, gx + hl, cy + hw, rr, Rgb{0.42f, 0.42f, 0.44f}, 1.0f);
            switch (f.rows[0].arm) {
                case kUp: cv.rrect(gx - hw, cy - hl, gx + hw, cy - in, rr, own, 1.0f); break;
                case kDown: cv.rrect(gx - hw, cy + in, gx + hw, cy + hl, rr, own, 1.0f); break;
                case kLeft: cv.rrect(gx - hl, cy - hw, gx - in, cy + hw, rr, own, 1.0f); break;
                default: cv.rrect(gx + in, cy - hw, gx + hl, cy + hw, rr, own, 1.0f); break;
            }
            const std::wstring t = widen(f.rows[0].text);
            TextOutW(g.mask_dc, static_cast<int>(std::lround(L.hint_tx)), static_cast<int>(std::lround(cy - tm.tmHeight * 0.5f)),
                     t.c_str(), static_cast<int>(t.size()));
        }
        GdiFlush();
        const size_t n = static_cast<size_t>(L.w) * static_cast<size_t>(L.h);
        for (size_t i = 0; i < n; ++i) {
            const uint8_t* m = g.mask_bits + i * 4u;
            const uint8_t cov = std::max({m[0], m[1], m[2]});
            if (cov) cv.over(static_cast<int>(i % static_cast<size_t>(L.w)), static_cast<int>(i / static_cast<size_t>(L.w)), kText, cov / 255.0f);
        }
        // 2026-12-09 cardstyle4: per-part alpha: rows down to the slot's (moved) bottom are the slot, the rest the glyph
        // row (premultiplied BGRA: scale all four bytes)
        if (an.a_slot < 1.0f || an.a_glyph < 1.0f) {
            const int split = std::clamp(static_cast<int>(std::ceil(dy + L.slot)), 0, L.h);
            for (int y = 0; y < L.h; ++y) {
                const float a = std::clamp(y < split ? an.a_slot : an.a_glyph, 0.0f, 1.0f);
                if (a >= 1.0f) continue;
                uint8_t* p = g.cv_bits + static_cast<size_t>(y) * static_cast<size_t>(L.w) * 4u;
                for (int k = 0; k < L.w * 4; ++k) p[k] = static_cast<uint8_t>(std::lround(p[k] * a));
            }
        }
        return true;
    }
    if (L.keys) {
        // 2026-12-11 lb-menu: floating text, no panel: the description left-aligned, the button glyph (the menu's own
        // face / stick / d-pad glyphs) right-aligned in its own column. Text has a dark outline; white = the row works
        // now, grey (Row::dim) = it doesn't.
        const int W = L.w, H = L.h, rad = std::max(1, static_cast<int>(std::lround(1.2f * s)));
        const float gx = W - L.pad - L.glyph * 0.5f, halo = 1.5f * s;
        const Rgb kBlack{0.0f, 0.0f, 0.0f}, kGreyInk{0.55f, 0.55f, 0.58f}, kWhiteInk{1.0f, 1.0f, 1.0f};
        for (int i = 0; i < f.nrows; ++i) {  // glyph shapes (a dark halo first so they read over any scene)
            const float cy = L.rows_y + L.rowh * i + L.rowh * 0.5f;
            const Row& r = f.rows[i];
            if(r.arm==kTitle){
                cv.rrect(L.pad,cy+13*s,W-L.pad,cy+15*s,s,kSurf,.8f);
                continue;
            }
            if(r.arm>=kReturnTap){
                const bool pair=r.arm==kEmergency || r.arm==kFlightKey;
                auto cap=[&](float center,const wchar_t* label,bool stick){
                    SIZE size{};
                    const int len=int(wcslen(label));
                    GetTextExtentPoint32W(g.mask_dc,label,len,&size);
                    float half=std::max(18*s,size.cx*.5f+5*s);
                    cv.rrect(center-half,cy-13*s,center+half,cy+13*s,stick?13*s:5*s,kNight,.92f);
                    TextOutW(g.mask_dc,int(center-size.cx*.5f),int(cy-tm.tmHeight*.5f),label,len);
                };
                if(r.arm==kReplayKey)cap(gx-28*s,f.edSony?L"Create":L"View",false);
                else cap(gx-(pair?62:7)*s,f.edSony?L"R1":L"RB",false);
                if(pair){
                    TextOutW(g.mask_dc,int(gx-40*s),int(cy-tm.tmHeight*.5f),L"+",1);
                    if(r.arm==kFlightKey)cap(gx-7*s,f.edSony?L"R3":L"RS",true);
                    else if(f.edSony)ps_button(cv,gx,cy,L.glyph,2);
                    else face(cv,gx,cy,L.glyph,kFaceB,false,r.dim);
                }
                continue;
            }
            if (face_arm(r.arm)) {
                cv.rrect(gx - L.glyph * 0.5f - halo, cy - L.glyph * 0.5f - halo, gx + L.glyph * 0.5f + halo,
                         cy + L.glyph * 0.5f + halo, L.glyph * 0.5f + halo, kBlack, 0.55f);
                if(f.edSony && r.arm<=kFaceY)ps_button(cv,gx,cy,L.glyph,1+int(r.arm)-int(kFaceA));
                else if(r.arm==kStickL || r.arm==kStickR)
                    cv.rrect(gx-16*s,cy-13*s,gx+16*s,cy+13*s,13*s,kNight,.95f);
                else face(cv, gx, cy, L.glyph, r.arm, false, r.dim);
            } else {
                const float hw = L.glyph * 0.19f + halo, hl = L.glyph * 0.5f + halo;
                cv.rrect(gx - hw, cy - hl, gx + hw, cy + hl, 2 * s, kBlack, 0.55f);
                cv.rrect(gx - hl, cy - hw, gx + hl, cy + hw, 2 * s, kBlack, 0.55f);
                // the d-pad glyph: a cross with its own direction's arm white; the whole cross dark grey when the row is dim
                const Rgb base = r.dim ? kArmOff : Rgb{0.66f, 0.66f, 0.70f};
                const float hw2 = L.glyph * 0.19f, hl2 = L.glyph * 0.5f, rr = L.glyph * 0.07f, in = hw2 * 0.9f;
                cv.rrect(gx - hw2, cy - hl2, gx + hw2, cy + hl2, rr, base, 0.95f);
                cv.rrect(gx - hl2, cy - hw2, gx + hl2, cy + hw2, rr, base, 0.95f);
                if (!r.dim) {
                    switch (r.arm) {
                        case kUp: cv.rrect(gx - hw2, cy - hl2, gx + hw2, cy - in, rr, kArmOwn, 1.0f); break;
                        case kDown: cv.rrect(gx - hw2, cy + in, gx + hw2, cy + hl2, rr, kArmOwn, 1.0f); break;
                        case kLeft: cv.rrect(gx - hl2, cy - hw2, gx - in, cy + hw2, rr, kArmOwn, 1.0f); break;
                        default: cv.rrect(gx + in, cy - hw2, gx + hl2, cy + hw2, rr, kArmOwn, 1.0f); break;
                    }
                }
            }
        }
        for (int i = 0; i < f.nrows; ++i) {  // descriptions
            const std::wstring t = widen(f.rows[i].text);
            TextOutW(g.mask_dc, static_cast<int>(std::lround(L.pad)),
                     static_cast<int>(std::lround(L.rows_y + L.rowh * i + (L.rowh - tm.tmHeight) * 0.5f)), t.c_str(),
                     static_cast<int>(t.size()));
        }
        GdiFlush();
        std::vector<uint8_t> cov(static_cast<size_t>(W) * static_cast<size_t>(H));
        for (size_t i = 0; i < cov.size(); ++i) {
            const uint8_t* m = g.mask_bits + i * 4u;
            cov[i] = std::max({m[0], m[1], m[2]});
        }
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                int o = 0;  // outline strength: the strongest coverage within rad px
                for (int dy = -rad; dy <= rad; ++dy)
                    for (int dx = -rad; dx <= rad; ++dx) {
                        const int xx = x + dx, yy = y + dy;
                        if (xx >= 0 && yy >= 0 && xx < W && yy < H) o = std::max<int>(o, cov[static_cast<size_t>(yy) * W + xx]);
                    }
                if (o) cv.over(x, y, kBlack, std::min(1.0f, o / 255.0f * 0.9f));
            }
        for (int y = 0; y < H; ++y) {
            const int row = static_cast<int>((y - L.rows_y) / L.rowh);
            const Rgb ink = row>=0 && row<f.nrows && f.rows[row].arm==kTitle?kSurf:
                row >= 0 && row < f.nrows && f.rows[row].dim ? kGreyInk : kWhiteInk;
            for (int x = 0; x < W; ++x)
                if (const uint8_t c = cov[static_cast<size_t>(y) * W + x]) cv.over(x, y, ink, c / 255.0f);
        }
        // the letters on the face / stick glyphs (A, X, B, L3, R3), on top of the shapes, no outline
        std::memset(g.mask_bits, 0, static_cast<size_t>(W) * static_cast<size_t>(H) * 4u);
        for (int i = 0; i < f.nrows; ++i) {
            const Arm a=f.rows[i].arm;
            if(!face_arm(a) && !(a==kEmergency && !f.edSony))continue;
            if(f.edSony && a>=kFaceA && a<=kFaceY)continue;
            const wchar_t* letter=a==kEmergency?L"B":!f.edSony && a==kStickL?L"LS":
                !f.edSony && a==kStickR?L"RS":face_label(a);
            const int ln = static_cast<int>(wcslen(letter));
            SIZE lsz{};
            GetTextExtentPoint32W(g.mask_dc, letter, ln, &lsz);
            TextOutW(g.mask_dc, static_cast<int>(std::lround(gx - lsz.cx * 0.5f)),
                     static_cast<int>(std::lround(L.rows_y + L.rowh * i + (L.rowh - tm.tmHeight) * 0.5f)), letter, ln);
        }
        GdiFlush();
        for (int y = 0; y < H; ++y) {
            const int row = static_cast<int>((y - L.rows_y) / L.rowh);
            const Rgb ink = row >= 0 && row < f.nrows && f.rows[row].dim ? kGreyInk : kWhiteInk;
            for (int x = 0; x < W; ++x) {
                const uint8_t* m = g.mask_bits + (static_cast<size_t>(y) * W + x) * 4u;
                if (const uint8_t c = std::max({m[0], m[1], m[2]})) cv.over(x, y, ink, c / 255.0f);
            }
        }
        return true;
    }
    if (slot) {
        // 2026-12-09 cardstyle: slot box (square corners, 2 px rounding outside), panel attached to its right (the
        // old panel colour, top-right corner rounded), one bar under both (slot label + the tabs)
        // 2026-12-09 cardstyle3: the card's four outer corners share one large radius (legend_card_radius, px at
        // 1080p; the minimap's corners measure ~14), inner seams stay square
        const float r = std::round(S().card_radius * s), W = L.main_w > 0 ? L.main_w : static_cast<float>(L.w);
        cv.rrect4(0, 0, L.slot, L.body_h, r, 0, 0, 0, kSlotBody, kSlotBodyA);
        cv.rrect4(L.slot, 0, W, L.body_h, 0, r, 0, 0, kPanel, 0.72f);
        cv.rrect4(0, L.body_h, W, static_cast<float>(L.h), 0, 0, r, r, kSlotBar, kSlotBarA);
        // 2026-12-09 cardstyle2: fixed icon size, centred in the bottom square of the box (just above the bar), so it
        // stays put when a taller page stretches the box upwards
        if (L.thumb > 0.0f) {
            // 2026-12-09 preview: the highlighted model (or the icon at 0.8 x the thumbnail side when it has no image),
            // centred in the body; while the pick changes, the old one fades out under the new one
            const float tcx = L.slot * 0.5f, tcy = L.body_h * 0.5f;
            auto visual = [&](const Thumb* t, float a) {
                if (t) draw_thumb(cv, *t, tcx, tcy, L.thumb, a);
                else skateboard_icon(cv, tcx, tcy, L.thumb * 0.8f, a);
            };
            if (an.fading) visual(an.told, 1.0f - an.mix), visual(an.tnew, an.mix);
            else visual(an.tnew, 1.0f);
        } else {
            skateboard_icon(cv, L.slot * 0.5f, L.body_h - (L.slot - L.bar_h) * 0.5f, L.icon);
        }
        const std::wstring lab = widen(f.bar_text[0] ? f.bar_text : S().slot_label);
        SIZE lsz{};
        GetTextExtentPoint32W(g.mask_dc, lab.c_str(), static_cast<int>(lab.size()), &lsz);
        const float bar_cy = L.body_h + L.bar_h * 0.5f;
        float lx = L.slot * 0.5f - lsz.cx * 0.5f;
        if (f.bar_text[0]) {  // 2026-12-09 cardstyle3: d-pad glyph + "Stop", centred together under the slot
            const float gw = L.glyph + L.gap;
            lx = L.slot * 0.5f - (gw + lsz.cx) * 0.5f + gw;
            dpad(cv, lx - gw + L.glyph * 0.5f, bar_cy, L.glyph, static_cast<Arm>(f.bar_arm), f.bar_lit ? kAccent : kArmOwn);
        }
        TextOutW(g.mask_dc, static_cast<int>(std::lround(lx)), static_cast<int>(std::lround(bar_cy - tm.tmHeight * 0.5f)),
                 lab.c_str(), static_cast<int>(lab.size()));
    } else {
        cv.rrect(0.5f, 0.5f, L.w - 0.5f, L.h - 0.5f, f.mode == kModeMenu ? std::round(S().card_radius * s) : 7 * s, f.playhead>=0?kNight:kPanel, 0.88f);
        if(f.mode==kModeMenu){
            float left=L.pad,right=L.w-L.pad;
            cv.rrect(left,3*s,left+std::min(90*s,(right-left)*.4f),6*s,s,f.playhead>=0?kSurf:kAccent,1);
            for(int j=0;j<3;++j)
                cv.rrect(right-(j*11+9)*s,3*s,right-j*11*s,6*s,s,f.playhead>=0?kRose:kBand,1);
            if(f.playhead>=0){
                float cy=L.h-9*s,cur=left+(right-left)*f.playhead;
                for(int j=0;j<=20;++j){
                    const float x=left+(right-left)*j/20.f;
                    cv.rrect(x-.6f*s,cy-(j%5?4:6)*s,x+.6f*s,cy+4*s,.4f*s,kArmOwn,.48f);
                }
                cv.rrect(left,cy-2*s,right,cy+2*s,s,kBand,1);
                if(cur>left)cv.rrect(left,cy-2*s,cur,cy+2*s,s,kRose,1);
                for(int j=0;j<f.markCount;++j){
                    float at=left+(right-left)*f.marks[j];
                    cv.rrect(at-2*s,cy-5*s,at+2*s,cy+5*s,s,kSurf,1);
                }
                cv.rrect(cur-2*s,cy-7*s,cur+2*s,cy+7*s,2*s,kText,1);
            }
        }
    }
    const float sb_x0 = L.ox, sb_w = (L.main_w > 0 ? L.main_w : L.w) - L.ox;  // the panel's left edge / width
    const int row0 = L.row0, row1 = L.cols == 2 ? f.nrows : L.nvis >= 0 ? L.row0 + L.nvis : f.nrows;  // forge2: scroll
    for (int i = row0; i < row1 && i < f.nrows; ++i) {
        // 2026-12-10 (user): 2 columns: row i goes to column i / col_n, line i % col_n
        const int col = L.cols == 2 ? i / L.col_n : 0, line = L.cols == 2 ? i % L.col_n : i - row0;
        if (L.cols == 2 && line >= L.nvis) continue;
        const float px0 = L.ox + col * L.col_w, pw = L.cols == 2 ? L.col_w : (L.main_w > 0 ? L.main_w : L.w) - L.ox;
        const float text_x = px0 + L.pad + L.glyph + L.gap;
        const float y0 = L.rows_y + L.rowh * line, cy = y0 + L.rowh * 0.5f;
        const bool hl = i == f.highlight, fl = i == f.flash_row;
        if (hl || fl) cv.rrect(px0 + L.pad * 0.5f, y0 + s, px0 + pw - L.pad * 0.5f, y0 + L.rowh - s, 4 * s, kBand, 0.85f);
        const Rgb own = fl ? (f.flash_bad ? kBad : kGood) : hl ? kAccent : kArmOwn;
        const Arm arm = f.rows[i].arm;
        const bool bar_row = i == f.progress_row || f.rows[i].bar >= 0.0f;
        const int ty = static_cast<int>(std::lround(cy - tm.tmHeight * 0.5f - (bar_row ? 1.5f * s : 0.0f)));
        float tx = text_x;
        const float gx = px0 + L.pad + L.glyph * 0.5f;
        if (no_glyph(arm)) {  // 2026-12-09 quickmenu: page title, no glyph (padmenu: + hint row)
            tx = px0 + L.pad;
        } else if (arm == kItem) {  // 2026-12-09 padmenu: card row; check box when it is an on / off row
            const float rr = L.glyph * 0.36f, bx = px0 + L.pad * 0.5f;
            if (hl) cv.rrect(bx, y0 + 3 * s, bx + 2.5f * s, y0 + L.rowh - 3 * s, 1.2f * s, kAccent, 1.0f);
            const int sw = f.rows[i].swatch;
            const int button=f.rows[i].replay_button;
            if(f.playhead>=0 && !button){
                tx=px0+L.pad+9*s;
                cv.rrect(px0+L.pad,cy-3*s,px0+L.pad+3*s,cy+3*s,s,i<=2?kRose:kSurf,.85f);
            }
            if(button)tx=px0+L.pad+72*s;
            if(std::abs(button)>=5){
                const int code=std::abs(button);
                const bool sony=button>0;
                float start=px0+L.pad;
                if(code==7 || code==8 || code==9 || code==13){
                    Arm first=code==9?kLeft:code==8?kDown:kUp;
                    dpad(cv,gx,cy,L.glyph,first,kSurf);
                    if(code==9 || code==13)dpad(cv,gx+24*s,cy,L.glyph,code==9?kRight:kDown,kSurf);
                }else{
                    auto cap=[&](float at,const wchar_t* label,bool stick){
                        float w=30*s,h=10*s;
                        cv.rrect(at,cy-h,at+w,cy+h,stick?h:4*s,kBand,1);
                        SIZE sz{};
                        GetTextExtentPoint32W(g.mask_dc,label,2,&sz);
                        TextOutW(g.mask_dc,int(at+(w-sz.cx)*.5f),ty,label,2);
                    };
                    if(code==5 || code==14)cap(start,code==5?(sony?L"R3":L"RS"):(sony?L"L3":L"LS"),true);
                    else{
                        const bool trig=code==6;
                        cap(start,trig?(sony?L"L2":L"LT"):code==11?(sony?L"R1":L"RB"):(sony?L"L1":L"LB"),false);
                        if(trig || code==12)cap(start+33*s,trig?(sony?L"R2":L"RT"):(sony?L"R1":L"RB"),false);
                    }
                }
            }
            else if(button>0 && button<=4) ps_button(cv,gx,cy,L.glyph,button);
            else if(button<0 && button>=-4){
                Arm a=static_cast<Arm>(kFaceA-button-1);
                face(cv,gx,cy,L.glyph,a,false,false);
                SIZE sz{};
                GetTextExtentPoint32W(g.mask_dc,face_label(a),1,&sz);
                TextOutW(g.mask_dc,int(gx-sz.cx*.5f),ty,face_label(a),1);
            }
            else if (f.rows[i].check >= 0 && sw >= 0 && sw < kViewColours) {  // 2026-12-09 debuglegend: legend swatch
                // the layer's view colour: filled when shown; a colour ring around a dark centre when hidden
                const COLORREF c = kViewRgb[sw];
                const Rgb lc{GetRValue(c) / 255.0f, GetGValue(c) / 255.0f, GetBValue(c) / 255.0f};
                cv.rrect(gx - rr, cy - rr, gx + rr, cy + rr, 2.5f * s, lc, f.rows[i].dim ? 0.45f : 1.0f);
                if (f.rows[i].check <= 0)
                    cv.rrect(gx - rr + 2.5f * s, cy - rr + 2.5f * s, gx + rr - 2.5f * s, cy + rr - 2.5f * s, 1.2f * s, kPanel, 0.92f);
            } else if (f.rows[i].check >= 0) {
                cv.rrect(gx - rr, cy - rr, gx + rr, cy + rr, 2.5f * s, kArmOff, f.rows[i].dim ? 0.45f : 0.95f);
                if (f.rows[i].check > 0) cv.rrect(gx - rr + 2 * s, cy - rr + 2 * s, gx + rr - 2 * s, cy + rr - 2 * s, 1.5f * s, kGood, 1.0f);
            }
        } else if (face_arm(arm)) {  // 2026-12-09 quickmenu: face slot glyph + its letter (2026-12-10: L3 / R3)
            face(cv, gx, cy, L.glyph, arm, hl, f.rows[i].dim);
            const wchar_t* letter = face_label(arm);
            const int ln = static_cast<int>(wcslen(letter));
            SIZE lsz{};
            GetTextExtentPoint32W(g.mask_dc, letter, ln, &lsz);
            TextOutW(g.mask_dc, static_cast<int>(std::lround(gx - lsz.cx * 0.5f)), static_cast<int>(std::lround(cy - tm.tmHeight * 0.5f)),
                     letter, ln);
        } else {
            dpad(cv, gx, cy, L.glyph, arm, own);
        }
        const std::wstring t = widen(f.rows[i].text);
        TextOutW(g.mask_dc, static_cast<int>(std::lround(tx)), ty, t.c_str(), static_cast<int>(t.size()));
        if (f.rows[i].bar >= 0.0f && i != f.progress_row) {  // 2026-12-09 quickmenu: slot bar (cooldown / armed)
            const float by0 = y0 + L.rowh - 4.5f * s, by1 = by0 + 2.5f * s, bx0 = text_x, bx1 = L.cols == 2 ? px0 + pw - L.pad : L.w - L.pad;
            cv.rrect(bx0, by0, bx1, by1, 1.2f * s, kTrack, 0.9f);
            const float p = std::clamp(f.rows[i].bar, 0.0f, 1.0f);
            if (p > 0.0f) cv.rrect(bx0, by0, bx0 + (bx1 - bx0) * p, by1, 1.2f * s, f.rows[i].dim ? kArmOff : kGood, 1.0f);
        }
        if (i == f.progress_row) {
            const float by0 = y0 + L.rowh - 4.5f * s, by1 = by0 + 2.5f * s, bx0 = text_x, bx1 = L.cols == 2 ? px0 + pw - L.pad : L.w - L.pad;
            cv.rrect(bx0, by0, bx1, by1, 1.2f * s, kTrack, 0.9f);
            const float p = std::clamp(f.progress, 0.0f, 1.0f);
            if (p > 0.0f) cv.rrect(bx0, by0, bx0 + (bx1 - bx0) * p, by1, 1.2f * s, p >= 1.0f ? kGood : kAccent, 1.0f);
        }
    }
    if (L.cols == 1 && L.nvis >= 0 && L.nvis < f.nrows) {  // 2026-12-09 forge2: scroll bar (track + thumb) on the panel's right
        const float x1 = sb_x0 + sb_w - 3 * s, x0 = x1 - 3 * s, t0 = L.rows_y + 2 * s, t1 = L.rows_y + L.rowh * L.nvis - 2 * s;
        cv.rrect(x0, t0, x1, t1, 1.5f * s, kTrack, 0.8f);
        const float u0 = static_cast<float>(L.row0) / f.nrows, u1 = static_cast<float>(L.row0 + L.nvis) / f.nrows;
        cv.rrect(x0, t0 + (t1 - t0) * u0, x1, t0 + (t1 - t0) * u1, 1.5f * s, kArmOwn, 1.0f);
    }
    if (L.side_w > 0) {  // 2026-12-09 forge2: the floating legend card (own rounded panel, bottom-aligned)
        if (f.ed) {
            const float x = L.main_w+10*s, right=L.side_x-10*s;
            const wchar_t* label=f.edKeys?
                (f.edGround?L"F  Ground ON     M  Marker     RMB  Fly":L"F  Ground OFF     M  Marker     T / Y  Depth"):
                f.edSony?(f.edGround?L"R3 + Square  Ground ON      R3 + Triangle  Marker":L"R3 + Square  Ground OFF      R3 + Triangle  Marker"):
                (f.edGround?L"RS + X  Ground ON      RS + Y  Marker":L"RS + X  Ground OFF      RS + Y  Marker");
            SIZE sz{};
            int len=int(wcslen(label));
            GetTextExtentPoint32W(g.mask_dc,label,len,&sz);
            if(sz.cx+2*L.pad>right-x) {
                label=f.edKeys?L"F   Snap    M   Marker":f.edSony?L"R3 + Square   Snap":L"RS + X   Snap";
                len=int(wcslen(label));
                GetTextExtentPoint32W(g.mask_dc,label,len,&sz);
            }
            if(sz.cx+2*L.pad<=right-x) {
                cv.rrect(x,0,right,sz.cy+2*L.pad,5*s,kNight,.91f);
                cv.rrect(x,0,x+4*s,sz.cy+2*L.pad,2*s,kRose,1);
                TextOutW(g.mask_dc,int((x+right-sz.cx)/2),int(L.pad),label,len);
                if(!f.edKeys){
                    const float line=std::max(L.glyph+6*s,sz.cy+8*s);
                    auto pair=[&](int row,const wchar_t* a,const wchar_t* b,const wchar_t* action){
                        SIZE ts{};
                        int n=int(wcslen(action));
                        GetTextExtentPoint32W(g.mask_dc,action,n,&ts);
                        const float w=ts.cx+92*s, left=(x+right-w)/2;
                        const float cy=sz.cy+2*L.pad+4*s+line*(row+.5f);
                        if(left<x || cy+line/2>L.h)return;
                        cv.rrect(left,cy-line/2,left+w,cy+line/2,4*s,kNight,.89f);
                        auto cap=[&](float cx,const wchar_t* name){
                            SIZE t{};
                            GetTextExtentPoint32W(g.mask_dc,name,2,&t);
                            cv.rrect(cx-16*s,cy-line*.42f,cx+16*s,cy+line*.42f,row==1?line*.42f:4*s,kBand,1);
                            TextOutW(g.mask_dc,int(cx-t.cx/2),int(cy-t.cy/2),name,2);
                        };
                        if(row<2){cap(left+22*s,a);cap(left+58*s,b);}
                        else{
                            dpad(cv,left+22*s,cy,L.glyph,row==2?kUp:kLeft,kSurf);
                            dpad(cv,left+58*s,cy,L.glyph,row==2?kDown:kRight,kSurf);
                        }
                        TextOutW(g.mask_dc,int(left+80*s),int(cy-ts.cy/2),action,n);
                    };
                    pair(0,f.edSony?L"L1":L"LB",f.edSony?L"R1":L"RB",L"Rotate");
                    pair(1,f.edSony?L"L3":L"LS",f.edSony?L"R3":L"RS",f.edTools?L"Fit / Tools":L"Fast or axis / Tools");
                    pair(2,nullptr,nullptr,f.edTools?L"Scale":L"Piece");
                    pair(3,nullptr,nullptr,f.edTools?L"Free depth":L"Category");
                }
            }
        }
        const float sx = L.side_x, sy = L.h - L.side_h, r = std::min(std::round(S().card_radius * s), L.side_h * 0.5f);
        cv.rrect(sx, sy, sx + L.side_w, static_cast<float>(L.h), r, kPanel, 0.72f);
        for (int k = 0; k < f.side_n && k < 8; ++k) {
            const float y0 = sy + L.pad + L.rowh * k, cy = y0 + L.rowh * 0.5f;
            if (y0 + L.rowh > L.h + 0.5f) break;
            const Arm arm = f.side[k].arm;
            const float gx = sx + L.pad + L.glyph * 0.5f;
            float tx = sx + L.pad + L.glyph + L.gap;
            if (no_glyph(arm)) {
                tx = sx + L.pad;
            } else if(f.edSony && arm>=kFaceA && arm<=kFaceY){
                ps_button(cv,gx,cy,L.glyph,1+int(arm)-int(kFaceA));
            } else if (face_arm(arm)) {
                face(cv, gx, cy, L.glyph, arm, false, f.side[k].dim);
                const wchar_t* letter = face_label(arm);
                const int ln = static_cast<int>(wcslen(letter));
                SIZE lsz{};
                GetTextExtentPoint32W(g.mask_dc, letter, ln, &lsz);
                TextOutW(g.mask_dc, static_cast<int>(std::lround(gx - lsz.cx * 0.5f)),
                         static_cast<int>(std::lround(cy - tm.tmHeight * 0.5f)), letter, ln);
            } else {
                dpad(cv, gx, cy, L.glyph, arm, kArmOwn);
            }
            const std::wstring t = widen(f.side[k].text);
            TextOutW(g.mask_dc, static_cast<int>(std::lround(tx)), static_cast<int>(std::lround(cy - tm.tmHeight * 0.5f)),
                     t.c_str(), static_cast<int>(t.size()));
        }
    }
    if (f.tab_glyph)  // 2026-12-09 cardstyle4: "d-pad right cycles these tabs", lit while held
        dpad(cv, L.tab_x0 - L.gap - L.glyph * 0.5f, L.body_h + L.bar_h * 0.5f, L.glyph, static_cast<Arm>(f.tab_arm),
             f.tab_lit ? kAccent : kArmOwn);
    float cur_x0 = -1, cur_x1 = -1;  // 2026-12-09 padmenu: the current tab (bright text); the others are dimmed
    if (f.ntabs) {
        float x = L.tab_x0;
        for (int i = 0; i < f.ntabs && i < kMaxTabs; ++i) {
            const float w = text_w(g, f.tabs[i]) + 2 * L.tab_pad;
            const bool cur = i == f.tab_cur;
            cv.rrect(x, L.tab_y, x + w, L.tab_y + L.tab_h, 4 * s, kBand, cur ? 0.95f : 0.45f);
            if (cur) {
                cv.rrect(x + 2 * s, L.tab_y + L.tab_h - 3 * s, x + w - 2 * s, L.tab_y + L.tab_h - 0.5f * s, 1.2f * s, kAccent, 1.0f);
                cur_x0 = x, cur_x1 = x + w;
            }
            const std::wstring t = widen(f.tabs[i]);
            TextOutW(g.mask_dc, static_cast<int>(std::lround(x + L.tab_pad)),
                     static_cast<int>(std::lround(L.tab_y + (L.tab_h - tm.tmHeight) * 0.5f - s)), t.c_str(),
                     static_cast<int>(t.size()));
            x += w + L.tab_gap;
        }
    }
    GdiFlush();
    const size_t n = static_cast<size_t>(L.w) * static_cast<size_t>(L.h);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t* m = g.mask_bits + i * 4u;
        uint8_t cov = std::max({m[0], m[1], m[2]});
        Rgb ink = kText;
        if (cov) {  // 2026-12-09 quickmenu: dimmed rows get faint text (padmenu: + hint rows, tabs but the current one)
            const float py = static_cast<float>(i / static_cast<size_t>(L.w));
            const float px = static_cast<float>(i % static_cast<size_t>(L.w));
            if (f.playhead>=0 && py < L.rows_y+L.rowh) ink = kSurf;
            else if (L.side_w > 0 && px >= L.side_x) {  // 2026-12-09 forge2: side card rows: hints dim, cur green
                const int row = static_cast<int>((py - (L.h - L.side_h) - L.pad) / L.rowh);
                if (row >= 0 && row < f.side_n && row < 8) {
                    if (f.side[row].dim || f.side[row].arm == kHint) cov = static_cast<uint8_t>(cov * 4 / 5);
                    else if (f.ed && row==0) ink=kSurf;
                    else if (f.side[row].cur) ink = kGood;
                }
            } else if (f.ntabs && py >= L.tab_y && px >= L.tab_x0 - 1.0f) {  // cardstyle: the slot label (left of tab_x0) stays bright
                if (px < cur_x0 || px >= cur_x1) cov = static_cast<uint8_t>(cov * 11 / 20);
            } else if (py >= L.rows_y) {
                const int row = static_cast<int>((py - L.rows_y) / L.rowh) + L.row0;  // 2026-12-09 forge2: + scroll
                if (row >= 0 && row < f.nrows && (f.rows[row].dim || f.rows[row].arm == kHint))
                    cov = static_cast<uint8_t>(cov * 2 / 5);
                else if (row >= 0 && row < f.nrows && f.rows[row].cur)
                    ink = kGood;  // 2026-12-09: the current pick in green
            }
        }
        if (cov) cv.over(static_cast<int>(i % static_cast<size_t>(L.w)), static_cast<int>(i / static_cast<size_t>(L.w)), ink, cov / 255.0f);
    }
    return true;
}

// =================================================================================================================
// window thread main
// =================================================================================================================

void fail(const char* what) {
    State& s = S();
    std::snprintf(s.fail_reason, sizeof(s.fail_reason), "%s (error %lu)", what, GetLastError());
    queue_log("window thread FAILED: %s; falling back to the hint box", s.fail_reason);
    s.status = kFailed;
}

// 0.8.0 (2026-12-08, PORT.md section 21): the windows exist only while shown. The legend window is created when the
// panel must show and DESTROYED when it hides (0.7.x kept one hidden topmost layered window for the whole session);
// the collision debug view is a second window of the same class, also created / destroyed on demand. With the
// "Legend window" debug toggle off (S().allowed) neither window exists (the thread idles at 50 ms).
HWND make_window(HMODULE mod, const wchar_t* title) {
    return CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                           kClassName, title, WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, mod, nullptr);
}

// Collision view drawing: plain GDI lines into a 32-bit DIB, shown with a colour key (black = transparent), so no
// per-pixel alpha pass over the whole client area is needed.
struct ViewGdi {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ old = nullptr;
    uint8_t* bits = nullptr;
    int w = 0, h = 0;
    HPEN pens[kViewColours][2] = {};
    bool init(HDC screen) {
        dc = CreateCompatibleDC(screen);
        if (!dc) return false;
        for (int c = 0; c < kViewColours; ++c)
            for (int k = 0; k < 2; ++k) pens[c][k] = CreatePen(PS_SOLID, k ? 3 : 1, kViewRgb[c]);
        return true;
    }
    void free_bmp() {
        if (dc && old) SelectObject(dc, old);
        old = nullptr;
        if (bmp) DeleteObject(bmp);
        bmp = nullptr;
        bits = nullptr;
        w = h = 0;
    }
    void free_all() {
        free_bmp();
        for (auto& row : pens)
            for (HPEN& p : row)
                if (p) DeleteObject(p), p = nullptr;
        if (dc) DeleteDC(dc), dc = nullptr;
    }
    bool ensure(int nw, int nh) {
        if (bmp && w == nw && h == nh) return true;
        free_bmp();
        bmp = Gdi::dib(dc, nw, nh, bits);
        if (!bmp || !bits) return free_bmp(), false;
        old = SelectObject(dc, bmp);
        w = nw;
        h = nh;
        return true;
    }
};

void run() {
    State& s = S();
    thread_dpi_aware();
    HMODULE self_mod = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&wnd_proc), &self_mod);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &wnd_proc;
    wc.hInstance = self_mod;
    wc.lpszClassName = kClassName;
    const bool registered = RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    if (!registered) return fail("RegisterClassExW");
    Gdi gdi;
    ViewGdi vg;
    if (!gdi.init() || !vg.init(gdi.screen)) {
        fail("GDI DCs");
        vg.free_all();
        gdi.free_all();
        UnregisterClassW(kClassName, self_mod);
        return;
    }
    s.status = kRunning;
    queue_log("window thread %lu running (GDI + UpdateLayeredWindow); windows are created only while shown",
              GetCurrentThreadId());
    LARGE_INTEGER qf{};
    QueryPerformanceFrequency(&qf);

    HWND hwnd = nullptr, vwnd = nullptr;  // legend / collision view (null = destroyed)
    // trick display window (trick_hud.cpp paints; created only while a trick panel shows)
    trick_hud::Painter tpaint;
    HWND twnd = nullptr;
    POINT t_pos{-1, -1};
    SIZE t_size{};
    BYTE t_alpha = 0;
    // 2026-12-08 bake progress panel (bake_panel.cpp paints; created only while a bake runs / its result shows)
    bake_panel::Painter bpaint;
    HWND bwnd = nullptr;
    POINT b_pos{-1, -1};
    SIZE b_size{};
    BYTE b_alpha = 0;
    // 2026-12-08 log panel (log_panel.cpp tails bin\vise.log and paints)
    log_panel::Painter lpaint;
    HWND lwnd = nullptr;
    POINT l_pos{-1, -1};
    SIZE l_size{};
    HWND game = nullptr;
    ULONGLONG next_find = 0;
    Frame drawn{};
    bool have_drawn = false;
    RECT last_client{};
    POINT last_pos{-1, -1};
    SIZE last_size{};
    int ulw_failures = 0;
    uint32_t geo_lines = 0, hide_lines = 0, made = 0;
    std::vector<Seg> segs;
    uint64_t seg_gen_drawn = ~0ull;
    RECT v_client{};
    DWORD wait_ms = 50;
    // 2026-12-09 cardstyle: legend fade. fade_u runs 0..1 (up at 1 / legend_fade_in per second while shown, down at
    // 1 / legend_fade_out after it is no longer wanted); the window's constant alpha is smoothstep(fade_u).
    float fade_u = 0.0f;
    BYTE drawn_alpha = 0;
    LONGLONG prev_qpc = 0;
    // 2026-12-09 cardstyle4: open / close animation clocks (QPC): anim_t0 = first draw of this showing, close_t0 = first
    // loop that no longer wants the card (the wheel slot holds legend_wheel_close_delay, then fades)
    LONGLONG anim_t0 = 0, close_t0 = 0;
    Anim drawn_anim{};
    // 2026-12-09 preview: the thumbnail key now shown, the one fading out, and when the change started (0 = no fade)
    char pv_new[32] = {}, pv_old[32] = {};
    LONGLONG pv_t0 = 0;
    auto secs_since = [&](LONGLONG t, LONGLONG from) {
        return static_cast<float>(t - from) / static_cast<float>(qf.QuadPart);
    };
    auto sstep = [](float u) {
        u = std::clamp(u, 0.0f, 1.0f);
        return u * u * (3.0f - 2.0f * u);
    };
    uint32_t fade_lines = 0;

    while (WaitForSingleObject(s.stop_ev, wait_ms) == WAIT_TIMEOUT) {
        LARGE_INTEGER t0;
        QueryPerformanceCounter(&t0);
        // seconds since the last loop, capped so a long idle wait does not jump the fade
        const float dt = prev_qpc ? std::min(0.034f, static_cast<float>(t0.QuadPart - prev_qpc) / static_cast<float>(qf.QuadPart)) : 0.0f;
        prev_qpc = t0.QuadPart;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Frame f;
        ULONGLONG pub = 0, seg_ms = 0;
        bool view_on = false;
        uint64_t seg_gen = 0;
        {
            Shared& sh = SH();
            std::lock_guard<std::mutex> lk(sh.mx);
            f = sh.frame;
            pub = sh.pub_ms;
            view_on = sh.view_on;
            seg_gen = sh.seg_gen;
            seg_ms = sh.seg_ms;
        }
        // 0.8.5 (PORT.md section 27): the collision view is selected and projected on this thread from the tick's
        // camera + the latest composed set (cview); the 0.8.0 tick-built segments (sh.segs) are no longer used.
        if (view_on) {
            unsigned long long cms = 0;
            cview::thread_build(segs, seg_gen, cms);
            seg_ms = static_cast<ULONGLONG>(cms);
        }
        const ULONGLONG now = GetTickCount64();
        const bool allowed = s.allowed.load();
        const bool want_legend = allowed && f.visible;
        const bool want_view = allowed && view_on;
        const bool want_tricks = allowed && trick_hud::enabled();
        const bool want_bake = bake_panel::enabled();  // independent of the legend A/B toggle
        const bool want_logp = log_panel::enabled();
        if ((want_legend || want_view || want_tricks || want_bake || want_logp) && (!game || !IsWindow(game))) {
            game = nullptr;
            if (now >= next_find) {
                game = find_game_window(hwnd ? hwnd : vwnd);
                next_find = now + 1000;
                if (game) {
                    char title[96] = {};
                    GetWindowTextA(game, title, static_cast<int>(sizeof(title)));
                    queue_log("game window %p '%s'", static_cast<void*>(game), title);
                }
            }
        }
        auto game_why = [&](RECT& client) -> const char* {
            if (!game) return "no game window";
            if (IsIconic(game)) return "game minimised";
            if (!process_foreground()) return "game not the foreground window";
            if (!client_screen_rect(game, client)) return "no client rect";
            return nullptr;
        };
        // ---- legend ----
        {
            const char* why = nullptr;
            RECT client{};
            bool soft = false;  // 2026-12-09 cardstyle: fade out (LB released / still in the show delay) instead of a cut
            bool fading = false;
            if (!allowed) why = "legend window switched off (debug toggle)";
            else if (!f.visible) why = "nothing to show", soft = true;
            else if (now - pub > kStaleMs) why = "no tick for 400 ms";
            else if (now < f.show_at) why = "show delay", soft = true;
            else why = game_why(client);
            if (why && soft && hwnd && have_drawn && drawn.mode == kModeWheel && fade_u > 0.0f) {
                // 2026-12-09 cardstyle4: the game's slots close ~0.11 s after our release read, then fade in ~0.06 s
                // with no movement: hold the last drawn frame, then fade the window's constant alpha (1 - smoothstep)
                if (!close_t0) close_t0 = t0.QuadPart;
                const float tc = secs_since(t0.QuadPart, close_t0) - s.wclose_delay_s;
                const float a = tc <= 0.0f ? 1.0f : s.wclose_fade_s > 0.0f ? 1.0f - sstep(tc / s.wclose_fade_s) : 0.0f;
                const BYTE ab = static_cast<BYTE>(std::lround(a * 255.0f));
                if (a > 0.0f && ab != drawn_alpha) {
                    POINT src{0, 0};
                    BLENDFUNCTION bf{AC_SRC_OVER, 0, ab, AC_SRC_ALPHA};
                    if (UpdateLayeredWindow(hwnd, gdi.screen, &last_pos, &last_size, gdi.cv_dc, &src, 0, &bf, ULW_ALPHA))
                        drawn_alpha = ab;
                }
                fading = a > 0.0f;
            } else if (why && soft && hwnd && have_drawn && s.fade_out_s > 0.0f && fade_u > 0.0f) {
                fade_u = std::max(0.0f, fade_u - dt / s.fade_out_s);
                const float a = fade_u * fade_u * (3.0f - 2.0f * fade_u);
                const BYTE ab = static_cast<BYTE>(std::lround(a * 255.0f));
                if (fade_u > 0.0f && ab != drawn_alpha) {  // the DIB still holds the last drawn frame
                    POINT src{0, 0};
                    BLENDFUNCTION bf{AC_SRC_OVER, 0, ab, AC_SRC_ALPHA};
                    if (UpdateLayeredWindow(hwnd, gdi.screen, &last_pos, &last_size, gdi.cv_dc, &src, 0, &bf, ULW_ALPHA))
                        drawn_alpha = ab;
                }
                fading = fade_u > 0.0f;  // keep the window until the fade ends
            }
            if (fading) {
                // fading out: nothing else this loop
            } else if (why) {
                fade_u = 0.0f;
                drawn_alpha = 0;
                close_t0 = 0;
                if (hwnd) {
                    DestroyWindow(hwnd);
                    hwnd = nullptr;
                    have_drawn = false;
                    last_pos = {-1, -1};
                    s.legend_exists.store(false);
                    if (std::strcmp(why, "nothing to show") != 0 && hide_lines < 100) {
                        ++hide_lines;
                        queue_log("window destroyed: %s", why);
                    }
                }
            } else {
                if (!hwnd) {
                    hwnd = make_window(self_mod, L"vise-skate legend");
                    if (!hwnd) {
                        fail("CreateWindowExW");
                        break;
                    }
                    s.legend_exists.store(true);
                    if (made++ < 3) queue_log("legend window %p created (destroyed again when it hides)", static_cast<void*>(hwnd));
                }
                const int cw = client.right - client.left, ch = client.bottom - client.top;
                const float sc = std::clamp(s.scale * static_cast<float>(ch) / 1080.0f, 0.4f, 4.0f);
                const Layout L = measure(gdi, f, sc, cw);
                // 2026-12-09 cardstyle2: per mode. Wheel: the slot's left / bottom edge at the wheel anchor (the hint
                // hangs below). Skate: the card's left / bottom edge at the skate anchor (right of the minimap).
                // Legacy (legend_slot=0): legend_x = left, legend_y = bottom, as before.
                float ax = s.x, ay = s.y, below = 0.0f;
                if (f.mode == kModeWheel) ax = s.wheel_x.load(), ay = s.wheel_y.load(), below = L.h - L.slot;
                else if (f.mode == kModeSkate || f.mode == kModeMenu) ax = s.skate_x.load(), ay = s.skate_y.load();
                POINT pos{client.left + static_cast<LONG>(std::lround(ax * cw)),
                          client.top + static_cast<LONG>(std::lround(ay * ch + below)) - L.h};
                // 2026-12-11 lb-menu: the key list: bottom right (3 % from the right edge, 5 % above the bottom)
                if (f.mode == kModeKeys) pos = {client.right - L.w - static_cast<LONG>(std::lround(0.03f * cw)),
                                                client.bottom - L.h - static_cast<LONG>(std::lround(0.05f * ch))};
                if (f.ed && L.side_w>0) pos = {client.left+(cw-L.w)/2,client.top+ch/40};
                if (f.playhead>=0) pos = {client.left+cw/40,client.bottom-ch/20-L.h};
                pos.x = std::clamp<LONG>(pos.x, client.left, std::max<LONG>(client.left, client.right - L.w));
                pos.y = std::clamp<LONG>(pos.y, client.top, std::max<LONG>(client.top, client.bottom - L.h));
                if(f.playhead>=0)
                    editor_mouse::timeline.store({int(pos.x+L.pad),int(pos.x+L.w-L.pad),int(pos.y+L.h-9*sc),int(11*sc)});
                const SIZE size{L.w, L.h};
                // 2026-12-09 cardstyle4: open animation (see State::wslide_px): the wheel slot rises and fades in, its
                // glyph fades in later; the skate card can rise too (legend_skate_slide_px, window position only)
                close_t0 = 0;
                if (fade_u <= 0.0f || !anim_t0) anim_t0 = t0.QuadPart;
                const float ta = secs_since(t0.QuadPart, anim_t0);
                auto rise = [&](float px, float t) {
                    const float u = s.wslide_s > 0.0f ? std::clamp(t / s.wslide_s, 0.0f, 1.0f) : 1.0f;
                    return px * sc * std::pow(1.0f - u, s.wslide_pow);
                };
                Anim an{};
                if (f.mode == kModeWheel) {
                    an.dy = rise(s.wslide_px, ta);
                    an.gdy = rise(s.wglyph_slide_px, ta - s.wglyph_delay_s);
                    an.a_slot = s.wfade_s > 0.0f ? sstep(ta / s.wfade_s) : 1.0f;
                    an.a_glyph = s.wglyph_fade_s > 0.0f ? sstep((ta - s.wglyph_delay_s) / s.wglyph_fade_s)
                                                        : (ta >= s.wglyph_delay_s ? 1.0f : 0.0f);
                } else if (f.mode == kModeSkate && s.skate_slide_px > 0.0f) {
                    pos.y += static_cast<LONG>(std::lround(rise(s.skate_slide_px, ta)));
                }
                // 2026-12-09 preview: a new key cross-fades from the shown one (or from the icon when entering a
                // preview page) over legend_preview_fade; no fade on the first frame of a showing or when leaving
                if (std::strcmp(f.preview, pv_new) != 0) {
                    if (fade_u <= 0.0f || !have_drawn || !f.preview[0] || s.preview_fade_s <= 0.0f) {
                        pv_old[0] = 0;
                        pv_t0 = 0;
                    } else {
                        std::memcpy(pv_old, pv_new, sizeof(pv_old));
                        pv_t0 = t0.QuadPart;
                    }
                    std::snprintf(pv_new, sizeof(pv_new), "%s", f.preview);
                }
                if (f.mode == kModeSkate && f.preview[0]) {
                    an.tnew = thumb(pv_new);
                    if (pv_t0) {
                        an.mix = sstep(secs_since(t0.QuadPart, pv_t0) / s.preview_fade_s);
                        if (an.mix >= 1.0f) pv_t0 = 0;
                        else an.told = thumb(pv_old), an.fading = true;
                    }
                }
                const bool anim_redraw = std::lround(an.dy) != std::lround(drawn_anim.dy) ||
                                         std::lround(an.gdy) != std::lround(drawn_anim.gdy) ||
                                         std::lround(an.a_slot * 255) != std::lround(drawn_anim.a_slot * 255) ||
                                         std::lround(an.a_glyph * 255) != std::lround(drawn_anim.a_glyph * 255) ||
                                         an.tnew != drawn_anim.tnew || an.fading != drawn_anim.fading ||
                                         std::lround(an.mix * 64) != std::lround(drawn_anim.mix * 64);
                const bool geo_changed = pos.x != last_pos.x || pos.y != last_pos.y || size.cx != last_size.cx ||
                                         size.cy != last_size.cy || std::memcmp(&client, &last_client, sizeof(RECT)) != 0;
                const bool content_changed = !have_drawn || !same(f, drawn);
                // 2026-12-09 cardstyle: fade in (smoothstep over legend_fade_in; 0 = at once)
                const bool fade_start = fade_u <= 0.0f;
                // 2026-12-09 cardstyle3: the skate card starts at half alpha (visible on its first frame) and reaches
                // full over legend_skate_fade_in; the wheel slot fades from 0 over legend_fade_in
                // 2026-12-09 cardstyle4: the wheel slot's alphas are in the render (Anim), the window stays opaque
                const float fin = (f.mode == kModeSkate || f.mode == kModeMenu) ? s.skate_fade_in_s : f.mode == kModeWheel ? 0.0f : s.fade_in_s;
                if (fade_start && (f.mode == kModeSkate || f.mode == kModeMenu)) fade_u = 0.5f;
                fade_u = fin > 0.0f ? std::min(1.0f, fade_u + std::max(dt, 0.001f) / fin) : 1.0f;
                const float fa = fade_u * fade_u * (3.0f - 2.0f * fade_u);
                const BYTE ab = static_cast<BYTE>(std::max(1L, std::lround(fa * 255.0f)));
                if (fade_start && fade_lines < 20) {
                    ++fade_lines;
                    queue_log("legend drawn %llu ms after it became visible to the tick (show delay %llu ms), fade in "
                              "%.2f s", f.show_at && now > f.show_at ? now - f.show_at + s.show_delay_ms : 0ull,
                              f.show_at ? s.show_delay_ms : 0ull, s.fade_in_s);
                }
                if (geo_changed || content_changed || anim_redraw || ab != drawn_alpha) {
                    if ((geo_changed || content_changed || anim_redraw) && !render(gdi, f, L, an)) {
                        fail("CreateDIBSection / font");
                        break;
                    }
                    POINT src{0, 0};
                    BLENDFUNCTION bf{AC_SRC_OVER, 0, ab, AC_SRC_ALPHA};
                    if (!UpdateLayeredWindow(hwnd, gdi.screen, &pos, const_cast<SIZE*>(&size), gdi.cv_dc, &src, 0, &bf,
                                             ULW_ALPHA)) {
                        if (++ulw_failures >= 3) {
                            fail("UpdateLayeredWindow (3 times)");
                            break;
                        }
                    } else {
                        ulw_failures = 0;
                        drawn_alpha = ab;
                        drawn_anim = an;
                        const bool first = !have_drawn;
                        drawn = f;
                        have_drawn = true;
                        if (geo_changed && geo_lines < 50) {
                            ++geo_lines;
                            queue_log("window at (%ld, %ld) %ld x %ld px, client (%ld, %ld) %d x %d, scale %.2f",
                                      pos.x - client.left, pos.y - client.top, size.cx, size.cy, client.left, client.top,
                                      cw, ch, sc);
                        }
                        last_pos = pos;
                        last_size = size;
                        last_client = client;
                        if (first) {
                            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                        }
                    }
                }
            }
        }
        // ---- collision debug view ----
        {
            RECT client{};
            const char* why = nullptr;
            if (!want_view) why = "off";
            else if (now - seg_ms > 600) why = "no segments for 600 ms";
            else why = game_why(client);
            if (why) {
                if (vwnd) {
                    DestroyWindow(vwnd);
                    vwnd = nullptr;
                    seg_gen_drawn = ~0ull;
                    s.view_exists.store(false);
                    queue_log("collision view window destroyed (%s)", why);
                }
            } else {
                if (!vwnd) {
                    vwnd = make_window(self_mod, L"vise-skate collision view");
                    if (!vwnd) {
                        queue_log("collision view: CreateWindowExW failed (error %lu)", GetLastError());
                        std::lock_guard<std::mutex> lk(SH().mx);
                        SH().view_on = false;
                    } else {
                        s.view_exists.store(true);
                        queue_log("collision view window %p created (full client, colour key; invisible in exclusive "
                                  "fullscreen)",
                                  static_cast<void*>(vwnd));
                    }
                }
                const bool geo = std::memcmp(&client, &v_client, sizeof(RECT)) != 0;
                if (vwnd && (seg_gen != seg_gen_drawn || geo)) {
                    LARGE_INTEGER d0;
                    QueryPerformanceCounter(&d0);
                    const int cw = client.right - client.left, ch = client.bottom - client.top;
                    if (vg.ensure(cw, ch)) {
                        std::memset(vg.bits, 0, static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4u);
                        const float hx = cw * 0.5f, hy = ch * 0.5f, k = ch * 0.5f;
                        int cur = -1;
                        for (const Seg& sg : segs) {
                            const int pen = (sg.col % kViewColours) * 2 + (sg.wide ? 1 : 0);
                            if (pen != cur) SelectObject(vg.dc, vg.pens[pen / 2][pen % 2]), cur = pen;
                            MoveToEx(vg.dc, static_cast<int>(hx + sg.x0 * k), static_cast<int>(hy - sg.y0 * k), nullptr);
                            LineTo(vg.dc, static_cast<int>(hx + sg.x1 * k), static_cast<int>(hy - sg.y1 * k));
                        }
                        GdiFlush();
                        POINT src{0, 0}, pos{client.left, client.top};
                        SIZE size{cw, ch};
                        if (UpdateLayeredWindow(vwnd, gdi.screen, &pos, &size, vg.dc, &src, RGB(0, 0, 0), nullptr,
                                                ULW_COLORKEY)) {
                            if (seg_gen_drawn == ~0ull) {
                                ShowWindow(vwnd, SW_SHOWNOACTIVATE);
                                SetWindowPos(vwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                            }
                            seg_gen_drawn = seg_gen;
                            v_client = client;
                        }
                    }
                    LARGE_INTEGER d1;
                    QueryPerformanceCounter(&d1);
                    s.view_draws.fetch_add(1);
                    s.view_qpc.fetch_add(static_cast<uint64_t>(d1.QuadPart - d0.QuadPart));
                }
            }
        }
        // ---- trick display (trick_hud.cpp): drawing only; the tick reads the runtime ----
        {
            RECT client{};
            const char* why = want_tricks ? game_why(client) : "off";
            trick_hud::PaintOut to;
            const bool show = !why && tpaint.frame(client.right - client.left, client.bottom - client.top, to);
            if (!show) {
                if (twnd) {
                    DestroyWindow(twnd);
                    twnd = nullptr;
                    t_pos = {-1, -1};
                }
            } else {
                if (!twnd) {
                    twnd = make_window(self_mod, L"vise-skate tricks");
                    if (!twnd) queue_log("trick window: CreateWindowExW failed (error %lu)", GetLastError());
                }
                if (twnd) {
                    POINT pos{client.left + to.pos.x, client.top + to.pos.y};
                    const bool moved = pos.x != t_pos.x || pos.y != t_pos.y || to.size.cx != t_size.cx ||
                                       to.size.cy != t_size.cy;
                    if (to.repainted || moved || to.alpha != t_alpha) {
                        POINT src{0, 0};
                        SIZE size = to.size;
                        BLENDFUNCTION bf{AC_SRC_OVER, 0, to.alpha, AC_SRC_ALPHA};
                        if (UpdateLayeredWindow(twnd, gdi.screen, &pos, &size, to.dc, &src, 0, &bf, ULW_ALPHA)) {
                            if (t_pos.x == -1) {
                                ShowWindow(twnd, SW_SHOWNOACTIVATE);
                                SetWindowPos(twnd, HWND_TOPMOST, 0, 0, 0, 0,
                                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                            }
                            t_pos = pos;
                            t_size = size;
                            t_alpha = to.alpha;
                        }
                    }
                }
            }
        }
        // ---- bake progress panel (bake_panel.cpp): drawing only; the tick publishes the state ----
        {
            RECT client{};
            const char* why = want_bake ? game_why(client) : "off";
            bake_panel::PaintOut bo;
            const bool show = !why && bpaint.frame(client.right - client.left, client.bottom - client.top, bo);
            if (!show) {
                if (bwnd) {
                    DestroyWindow(bwnd);
                    bwnd = nullptr;
                    b_pos = {-1, -1};
                }
            } else {
                if (!bwnd) {
                    bwnd = make_window(self_mod, L"vise-skate bake");
                    if (!bwnd) queue_log("bake panel window: CreateWindowExW failed (error %lu)", GetLastError());
                }
                if (bwnd) {
                    POINT pos{client.left + bo.pos.x, client.top + bo.pos.y};
                    const bool moved = pos.x != b_pos.x || pos.y != b_pos.y || bo.size.cx != b_size.cx ||
                                       bo.size.cy != b_size.cy;
                    if (bo.repainted || moved || bo.alpha != b_alpha) {
                        POINT src{0, 0};
                        SIZE size = bo.size;
                        BLENDFUNCTION bf{AC_SRC_OVER, 0, bo.alpha, AC_SRC_ALPHA};
                        if (UpdateLayeredWindow(bwnd, gdi.screen, &pos, &size, bo.dc, &src, 0, &bf, ULW_ALPHA)) {
                            if (b_pos.x == -1) {
                                ShowWindow(bwnd, SW_SHOWNOACTIVATE);
                                SetWindowPos(bwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                            }
                            b_pos = pos;
                            b_size = size;
                            b_alpha = bo.alpha;
                        }
                    }
                }
            }
        }
        // ---- log panel (log_panel.cpp): tails vise.log; drawing only ----
        {
            RECT client{};
            const char* why = want_logp ? game_why(client) : "off";
            log_panel::PaintOut lo;
            const bool show = lpaint.frame(why ? 0 : client.right - client.left, why ? 0 : client.bottom - client.top, lo) && !why;
            if (!show) {
                if (lwnd) {
                    DestroyWindow(lwnd);
                    lwnd = nullptr;
                    l_pos = {-1, -1};
                }
            } else {
                if (!lwnd) {
                    lwnd = make_window(self_mod, L"vise-skate log");
                    if (!lwnd) queue_log("log panel window: CreateWindowExW failed (error %lu)", GetLastError());
                }
                if (lwnd) {
                    POINT pos{client.left + lo.pos.x, client.top + lo.pos.y};
                    const bool moved = pos.x != l_pos.x || pos.y != l_pos.y || lo.size.cx != l_size.cx ||
                                       lo.size.cy != l_size.cy;
                    if (lo.repainted || moved) {
                        POINT src{0, 0};
                        SIZE size = lo.size;
                        BLENDFUNCTION bf{AC_SRC_OVER, 0, lo.alpha, AC_SRC_ALPHA};
                        if (UpdateLayeredWindow(lwnd, gdi.screen, &pos, &size, lo.dc, &src, 0, &bf, ULW_ALPHA)) {
                            if (l_pos.x == -1) {
                                ShowWindow(lwnd, SW_SHOWNOACTIVATE);
                                SetWindowPos(lwnd, HWND_TOPMOST, 0, 0, 0, 0,
                                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                            }
                            l_pos = pos;
                            l_size = size;
                        }
                    }
                }
            }
        }
        // 2026-12-09 cardstyle: + a visible frame still in its show delay, so the fade starts on time
        wait_ms = (hwnd || vwnd || twnd || bwnd || lwnd || (want_legend && now - pub <= kStaleMs)) ? 15 : 50;
        LARGE_INTEGER t1;
        QueryPerformanceCounter(&t1);
        s.thr_qpc.fetch_add(static_cast<uint64_t>(t1.QuadPart - t0.QuadPart));
        s.thr_loops.fetch_add(1);
        if (!s.qpc_freq) s.qpc_freq = static_cast<uint64_t>(qf.QuadPart);
    }
    if (hwnd) DestroyWindow(hwnd);
    if (twnd) DestroyWindow(twnd);
    tpaint.release();
    if (bwnd) DestroyWindow(bwnd);
    bpaint.release();
    if (lwnd) DestroyWindow(lwnd);
    lpaint.release();
    if (vwnd) DestroyWindow(vwnd);
    s.legend_exists.store(false);
    s.view_exists.store(false);
    vg.free_all();
    gdi.free_all();
    UnregisterClassW(kClassName, self_mod);
    queue_log("window thread ended");
}

DWORD WINAPI thread_entry(void*) {
    // 2026-12-09 preview: COM for WIC (thumbnail PNGs); our own thread, so the apartment is ours to pick
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    __try {
        run();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        State& s = S();
        std::snprintf(s.fail_reason, sizeof(s.fail_reason), "SEH 0x%08lX in the window thread", GetExceptionCode());
        s.status = kFailed;
    }
    thumbs_release();
    if (SUCCEEDED(co)) CoUninitialize();
    return 0;
}

// =================================================================================================================
// tick side
// =================================================================================================================

Row* set_row(Frame& f, Arm arm, const char* text) {
    if (f.nrows >= kMaxRows) return nullptr;
    Row& r = f.rows[f.nrows++];
    r.arm = arm;
    std::snprintf(r.text, sizeof(r.text), "%s", text);
    return &r;
}

void publish(const Frame& f) {
    Shared& sh = SH();
    std::lock_guard<std::mutex> lk(sh.mx);
    sh.frame = f;
    sh.pub_ms = GetTickCount64();
}

const char* mode_name(Mode m) { return m == Mode::overlay ? "overlay" : m == Mode::hint ? "hint" : "off"; }

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    const std::string m = ini_str(ini, L"legend", L"overlay");
    s.mode = m == "off" ? Mode::off : m == "hint" ? Mode::hint : Mode::overlay;
    s.x = ini_f(ini, L"legend_x", 0.16f, 0.0f, 1.0f);
    s.y = ini_f(ini, L"legend_y", 0.93f, 0.0f, 1.0f);
    s.scale = ini_f(ini, L"legend_scale", 1.0f, 0.3f, 4.0f);
    tick_log(VISE_LOG_INFO, "settings: legend=%s (ini '%s'), legend_x=%.3f legend_y=%.3f (bottom-left corner, client "
                            "fractions), legend_scale=%.2f",
             mode_name(s.mode), m.c_str(), s.x, s.y, s.scale);
    // 2026-12-09 cardstyle
    s.show_delay_ms = static_cast<ULONGLONG>(std::lround(ini_f(ini, L"legend_show_delay", 0.35f, 0.0f, 5.0f) * 1000.0f));
    s.fade_in_s = ini_f(ini, L"legend_fade_in", 0.18f, 0.0f, 2.0f);
    s.fade_out_s = ini_f(ini, L"legend_fade_out", 0.15f, 0.0f, 2.0f);
    s.slot_on = ini_f(ini, L"legend_slot", 1.0f, 0.0f, 1.0f) >= 0.5f;
    s.slot_px = ini_f(ini, L"legend_slot_size", 107.0f, 40.0f, 300.0f);
    // 2026-12-09 cardstyle2: wheel mode, anchors, hint row offset
    s.ini = ini;
    s.wheel_mode = ini_f(ini, L"legend_wheel_mode", 1.0f, 0.0f, 1.0f) >= 0.5f;
    s.wheel_x = ini_f(ini, L"legend_wheel_x", kDefWheelX, 0.0f, 1.0f);
    s.wheel_y = ini_f(ini, L"legend_wheel_y", kDefWheelY, 0.0f, 1.0f);
    s.skate_x = ini_f(ini, L"legend_skate_x", kDefSkateX, 0.0f, 1.0f);
    s.skate_y = ini_f(ini, L"legend_skate_y", kDefSkateY, 0.0f, 1.0f);
    s.hint_dy = ini_f(ini, L"legend_wheel_hint_dy", 36.0f, 0.0f, 200.0f);
    s.card_radius = ini_f(ini, L"legend_card_radius", 14.0f, 0.0f, 60.0f);  // 2026-12-09 cardstyle3
    s.skate_fade_in_s = ini_f(ini, L"legend_skate_fade_in", 0.08f, 0.0f, 2.0f);
    // 2026-12-09 cardstyle4: the wheel slot's open / close animation (the game's item slots)
    s.wslide_px = ini_f(ini, L"legend_wheel_slide_px", 22.0f, 0.0f, 120.0f);
    s.wslide_s = ini_f(ini, L"legend_wheel_slide_time", 0.133f, 0.0f, 2.0f);
    s.wslide_pow = ini_f(ini, L"legend_wheel_slide_ease", 2.0f, 1.0f, 6.0f);
    s.wfade_s = ini_f(ini, L"legend_wheel_fade_in", 0.08f, 0.0f, 2.0f);
    s.wglyph_delay_s = ini_f(ini, L"legend_wheel_glyph_delay", 0.09f, 0.0f, 2.0f);
    s.wglyph_fade_s = ini_f(ini, L"legend_wheel_glyph_fade_in", 0.08f, 0.0f, 2.0f);
    s.wglyph_slide_px = ini_f(ini, L"legend_wheel_glyph_slide_px", 0.0f, 0.0f, 120.0f);
    s.wclose_delay_s = ini_f(ini, L"legend_wheel_close_delay", 0.11f, 0.0f, 2.0f);
    s.wclose_fade_s = ini_f(ini, L"legend_wheel_close_fade", 0.06f, 0.0f, 2.0f);
    s.skate_slide_px = ini_f(ini, L"legend_skate_slide_px", 0.0f, 0.0f, 120.0f);
    s.preview_on = ini_f(ini, L"legend_preview", 1.0f, 0.0f, 1.0f) >= 0.5f;  // 2026-12-09 preview
    s.preview_px = ini_f(ini, L"legend_preview_size", 96.0f, 32.0f, 300.0f);
    s.editor_h = ini_f(ini, L"legend_card_h", ini_f(ini, L"legend_editor_h", 170.0f, 80.0f, 600.0f), 80.0f, 600.0f);
    s.preview_fade_s = ini_f(ini, L"legend_preview_fade", 0.15f, 0.0f, 2.0f);
    tick_log(VISE_LOG_INFO, "settings: legend_preview=%d (Boards / Ramps pages: the highlighted model in the slot, %zu "
                            "thumbnails from skate_previews.bin), legend_preview_size=%.0f px at 1080p, legend_preview_fade=%.2f s; "
                            "legend_card_h=%.0f px at 1080p (skate card + park editor)",
             s.preview_on ? 1 : 0, preview_data::images().size(), s.preview_px, s.preview_fade_s, s.editor_h.load());
    tick_log(VISE_LOG_INFO, "settings: wheel slot open: rise %.0f px over %.3f s (ease-out power %.1f), fade %.2f s, glyph "
                            "after %.2f s fade %.2f s rise %.0f px; close: hold %.2f s, fade %.2f s; skate card rise %.0f px",
             s.wslide_px, s.wslide_s, s.wslide_pow, s.wfade_s, s.wglyph_delay_s, s.wglyph_fade_s, s.wglyph_slide_px,
             s.wclose_delay_s, s.wclose_fade_s, s.skate_slide_px);
    tick_log(VISE_LOG_INFO, "settings: legend_card_radius=%.0f px at 1080p, legend_skate_fade_in=%.2f s (from 50 %% "
                            "alpha, no delay), the show delay applies to the wheel slot only",
             s.card_radius, s.skate_fade_in_s);
    tick_log(VISE_LOG_INFO, "settings: legend_wheel_mode=%d, legend_wheel_x=%.4f legend_wheel_y=%.4f (slot left / bottom), "
                            "legend_skate_x=%.4f legend_skate_y=%.4f (card left / bottom), legend_wheel_hint_dy=%.0f",
             s.wheel_mode ? 1 : 0, s.wheel_x.load(), s.wheel_y.load(), s.skate_x.load(), s.skate_y.load(), s.hint_dy);
    const std::string lab = ini_str(ini, L"legend_slot_label", L"Skate");
    std::snprintf(s.slot_label, sizeof(s.slot_label), "%s", lab.c_str());
    tick_log(VISE_LOG_INFO, "settings: legend_show_delay=%.2f s, legend_fade_in=%.2f s, legend_fade_out=%.2f s, "
                            "legend_slot=%d, legend_slot_size=%.0f px at 1080p, legend_slot_label='%s'",
             static_cast<double>(s.show_delay_ms) / 1000.0, s.fade_in_s, s.fade_out_s, s.slot_on ? 1 : 0, s.slot_px,
             s.slot_label);
    if (s.mode != Mode::overlay) return;
    s.stop_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!s.stop_ev) {
        std::snprintf(s.fail_reason, sizeof(s.fail_reason), "CreateEvent failed (error %lu)", GetLastError());
        s.status = kFailed;
        tick_log(VISE_LOG_WARN, "%s: falling back to the hint box", s.fail_reason);
        return;
    }
    s.status = kStarting;
    s.thread = CreateThread(nullptr, 0, &thread_entry, nullptr, 0, nullptr);
    if (!s.thread) {
        std::snprintf(s.fail_reason, sizeof(s.fail_reason), "CreateThread failed (error %lu)", GetLastError());
        s.status = kFailed;
        tick_log(VISE_LOG_WARN, "%s: falling back to the hint box", s.fail_reason);
        return;
    }
    tick_log(VISE_LOG_INFO, "window thread started (shows while LB is held: riding or on foot; needs borderless / "
                            "windowed, invisible in exclusive fullscreen)");
}

bool needs_state(uint16_t buttons) {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    return s.mode != Mode::off && ((buttons & kXLShoulder) || now < s.flash_until || now < s.preview_until.load());
}

// ---- 2026-12-09 cardstyle2: card position controls ----
bool wheel_mode_on() { return S().slot_on && S().wheel_mode; }
int pos_edit_mode() { return S().edit_mode.load(); }
void pos_set_edit_mode(int mode) { S().edit_mode.store(mode == kModeSkate ? kModeSkate : kModeWheel); }
bool pos_coarse() { return S().coarse.load(); }
void pos_set_coarse(bool on) { S().coarse.store(on); }

void pos_nudge(int dx, int dy) {
    State& s = S();
    const float k = s.coarse.load() ? 10.0f : 1.0f;  // px at 1920 x 1080
    std::atomic<float>& ax = s.edit_mode.load() == kModeSkate ? s.skate_x : s.wheel_x;
    std::atomic<float>& ay = s.edit_mode.load() == kModeSkate ? s.skate_y : s.wheel_y;
    ax.store(std::clamp(ax.load() + dx * k / 1920.0f, 0.0f, 1.0f));
    ay.store(std::clamp(ay.load() + dy * k / 1080.0f, 0.0f, 1.0f));
}

void pos_reset() {
    State& s = S();
    if (s.edit_mode.load() == kModeSkate) s.skate_x = kDefSkateX, s.skate_y = kDefSkateY;
    else s.wheel_x = kDefWheelX, s.wheel_y = kDefWheelY;
}

// 2026-12-09 (user): skate card height (legend_card_h), px at 1080p
float card_h() { return S().editor_h.load(); }
void card_h_nudge(float d) {
    State& s = S();
    const float v = std::clamp(std::round(s.editor_h.load() + d), 80.0f, 600.0f);
    s.editor_h.store(v);
    queue_log("card height -> %.0f px at 1080p (not saved)", v);
}
bool card_h_save() {
    State& s = S();
    std::lock_guard<std::mutex> lk(s.ini_mx);
    if (s.ini.empty()) return false;
    wchar_t b[32];
    std::swprintf(b, std::size(b), L"%.0f", static_cast<double>(s.editor_h.load()));
    const bool ok = WritePrivateProfileStringW(L"skate", L"legend_card_h", b, s.ini.c_str()) != 0;
    queue_log("card height saved to the ini (%s): legend_card_h=%.0f", ok ? "ok" : "WRITE FAILED", s.editor_h.load());
    return ok;
}

bool pos_save() {
    State& s = S();
    std::lock_guard<std::mutex> lk(s.ini_mx);
    if (s.ini.empty()) return false;
    bool ok = true;
    auto put = [&](const wchar_t* key, float v) {
        wchar_t b[32];
        std::swprintf(b, std::size(b), L"%.4f", static_cast<double>(v));
        ok &= WritePrivateProfileStringW(L"skate", key, b, s.ini.c_str()) != 0;
    };
    put(L"legend_wheel_x", s.wheel_x.load());
    put(L"legend_wheel_y", s.wheel_y.load());
    put(L"legend_skate_x", s.skate_x.load());
    put(L"legend_skate_y", s.skate_y.load());
    queue_log("card position saved to the ini (%s): legend_wheel_x=%.4f legend_wheel_y=%.4f legend_skate_x=%.4f "
              "legend_skate_y=%.4f", ok ? "ok" : "WRITE FAILED", s.wheel_x.load(), s.wheel_y.load(), s.skate_x.load(),
              s.skate_y.load());
    return ok;
}

void pos_get(int mode, float& x, float& y) {
    State& s = S();
    x = mode == kModeSkate ? s.skate_x.load() : s.wheel_x.load();
    y = mode == kModeSkate ? s.skate_y.load() : s.wheel_y.load();
}

void pos_preview(unsigned ms) { S().preview_until.store(GetTickCount64() + ms); }

void pos_format(char* out, size_t n) {
    float x = 0, y = 0;
    const int m = pos_edit_mode();
    pos_get(m, x, y);
    std::snprintf(out, n, "%s x %.4f y %.4f", m == kModeSkate ? "Skate card" : "Wheel slot", x, y);
}

// 2026-12-09 forge2: the park editor's Frame from LegendIn::Editor (also used by tools/card_render)
void editor_frame(const LegendIn::Editor& ed, bool preview_on, Frame& f) {
    f.visible = true;
    f.ed = true; f.edKeys=ed.keyboard; f.edSony=ed.sony; f.edGround=ed.ground; f.edTools=ed.tools;
    for (int i = 0; i < ed.nitems && i < 16; ++i)
        if (Row* r = set_row(f, kItem, ed.items[i].text)) {
            r->dim = ed.items[i].dim;
            r->cur = ed.items[i].cur;
            if (i == ed.sel) f.highlight = static_cast<int8_t>(f.nrows - 1);
        }
    if (preview_on) std::snprintf(f.preview, sizeof(f.preview), "%s", ed.preview);
    auto side = [&](Arm a, const char* t, bool dim) {
        if (!t[0] || f.side_n >= 8) return;
        Row& r = f.side[f.side_n++];
        r = Row{};
        r.arm = a;
        std::snprintf(r.text, sizeof(r.text), "%s", t);
        r.dim = dim;
    };
    side(kTitle, ed.status, false);
    side(kTitle, ed.axis, false);
    for (int i = 0; i < ed.nfaces && i < 4; ++i) {
        const LegendIn::QuickRow& q = ed.faces[i];
        side(q.glyph?glyph_arm(q.glyph):kTitle, q.text, q.dim);
    }
    side(kHint, ed.hint[0], true);
    side(kHint, ed.hint[1], true);
    f.ntabs = static_cast<uint8_t>(std::clamp(ed.ntabs, 0, kMaxTabs));
    f.tab_cur = static_cast<int8_t>(ed.tab);
    for (int i = 0; i < f.ntabs; ++i) std::snprintf(f.tabs[i], sizeof(f.tabs[i]), "%s", ed.tabs[i]);
}

bool legend_tick(const LegendIn& in) {
    State& s = S();
    drain_log();
    if (s.mode == Mode::off) return false;
    const ULONGLONG now = GetTickCount64();
    const bool lb = (in.buttons & kXLShoulder) != 0;
    const bool allowed = s.allowed.load();
    if (allowed != s.last_allowed) {
        s.last_allowed = allowed;
        tick_log(VISE_LOG_INFO, "legend window %s (debug toggle)", allowed ? "allowed again" : "OFF: no window, no hint box");
    }
    if (!allowed) {
        if (s.was_visible) tick_log(VISE_LOG_INFO, "hidden (legend window switched off)"), s.was_visible = false;
        publish(Frame{});
        return false;
    }
    const bool overlay = s.mode == Mode::overlay && s.status.load() != kFailed;
    if (s.mode == Mode::overlay && !overlay && !s.fallback_logged) {
        s.fallback_logged = true;
        tick_log(VISE_LOG_WARN, "overlay unavailable (%s): using the hint box instead", s.fail_reason);
    }
    // marker place flash (our guess: acceptance is not exported)
    if (!s.places_init) s.places_init = true, s.places_base = in.marker_places;
    if (in.marker_places != s.places_base) {
        s.places_base = in.marker_places;
        if (in.riding) {
            s.flash_until = now + kFlashMs;
            s.flash_bad = in.marker_doubtful;
        }
    }
    if (!in.riding) s.flash_until = 0;
    const bool flash = now < s.flash_until;
    // go-to hold progress (Skate fires after 0.2 s at <= 100 m .. 1.0 s at >= 1000 m; 0.6 s when we have no guess)
    float progress = 0.0f;
    if (in.riding && lb && (in.buttons & kXDpadUp)) {
        if (!s.up_since) s.up_since = now, s.full_logged = false;
        const float need = in.marker_dist < 0.0f ? 0.6f : 0.2f + 0.8f * std::clamp((in.marker_dist - 100.0f) / 900.0f, 0.0f, 1.0f);
        progress = std::min(1.0f, static_cast<float>(now - s.up_since) / 1000.0f / need);
        if (progress >= 1.0f && !s.full_logged) {
            s.full_logged = true;
            tick_log(VISE_LOG_INFO, "go-to hold bar full after %llu ms (expected %.2f s, marker guess %s)",
                     now - s.up_since, need, in.marker_dist < 0.0f ? "none: fixed 0.6 s" : "distance-based");
        }
    } else {
        s.up_since = 0;
    }

    Frame f;
    const char* ctx = "";
    const char* why_not = nullptr;
    // 2026-12-09 cardstyle2: board out (skating, activating, bail handoff) = skate mode; on foot without the board =
    // wheel mode (our slot in the game's item row + the start hint: the original LB menu, unchanged)
    if (in.menu_open) why_not = "skate menu open";
    else if (in.paused && (lb || flash)) why_not = "game paused / loading / faded";
    else if (in.riding && (lb || flash)) ctx = "riding";
    else if (in.board_out && lb) ctx = "board out";
    else if (!in.board_out && lb && in.on_foot_ok) ctx = "on foot";
    else why_not = lb ? "player not free" : "LB released";
    if (in.editor) why_not = nullptr, ctx = "park editor";  // 2026-12-09 forge: always up while the editor runs
    const LegendIn::Card& cd = in.card;
    // 2026-12-11 menu-cleanup: the static skate menu stays up without LB (pad_menu closes it on pause / blocked)
    if (cd.on && cd.sticky && !in.editor) why_not = nullptr, ctx = "skate menu";
    const Arm arm_go = in.start_left ? kLeft : kRight, arm_next = in.start_left ? kRight : kLeft;
    int mode = kModeLegacy;
    // 2026-12-10 (user): starting / stopping with LB held keeps this hold's card type (no skate card over the weapon
    // wheel); the other one shows at the next LB press
    if (!lb) s.lb_skate = in.riding || in.board_out;
    if (s.slot_on) mode = (s.lb_skate || !s.wheel_mode || cd.sticky) ? kModeSkate : kModeWheel;
    char postxt[64] = {};
    pos_format(postxt, sizeof(postxt));
    // the wheel slot's start hint lights while its d-pad direction is held (LB down)
    const bool edit_wheel = s.slot_on && pos_edit_mode() == kModeWheel;
    if (in.editor) {  // 2026-12-09 forge2: the park editor card (palette list + floating legend card)
        if (s.slot_on) mode = kModeSkate;
        editor_frame(in.ed, s.preview_on, f);
    } else if (!why_not && cd.on && cd.pos_page && edit_wheel) {
        // 2026-12-09 cardstyle2: pad card Card position page, wheel anchor edited: drawn as the wheel slot; its hint
        // pill shows the selected control and the position
        f.visible = true;
        mode = kModeWheel;
        char t[48];
        std::snprintf(t, sizeof(t), "%.20s  %s", cd.pos_sel, postxt + (std::strncmp(postxt, "Wheel slot ", 11) == 0 ? 11 : 0));
        set_row(f, arm_go, t);
    } else if (!why_not && mode == kModeWheel) {  // 2026-12-09 cardstyle2: on foot: the slot + the start hint only
        f.visible = true;
        set_row(f, arm_go, "");  // 2026-12-09 cardstyle3: the glyph alone (no text)
        const uint16_t go_bit = in.start_left ? kXDpadLeft : kXDpadRight;
        if (lb && (in.buttons & go_bit)) f.highlight = 0;
    } else if (!why_not && cd.on && cd.list) {  // 2026-12-09 padmenu: a list of the skate menu
        // 2026-12-11 lb-menu: no slot box / skateboard icon / bar; half the screen wide (kModeMenu)
        f.visible = true;
        mode = kModeMenu;
        f.playhead=cd.playhead; f.markCount=cd.markCount;
        std::copy_n(cd.marks,cd.markCount,f.marks);
        set_row(f, kTitle, cd.title);
        for (int i = 0; i < cd.nrows && i < static_cast<int>(std::size(cd.rows)); ++i)
            if (Row* r = set_row(f, kItem, cd.rows[i].text)) {
                r->replay_button=cd.rows[i].replay_button;
                r->check = cd.rows[i].check;
                r->dim = cd.rows[i].dim;
                r->cur = cd.rows[i].cur;
                r->swatch = cd.rows[i].swatch;  // 2026-12-09 debuglegend
                if (i == cd.sel) f.highlight = static_cast<int8_t>(f.nrows - 1);
            }
        if (cd.hint[0]) set_row(f, kHint, cd.hint);
    } else if (!why_not) {
        // 2026-12-11 lb-menu: LB held in skate mode (board out, on foot or riding; the same list): the key bindings as
        // floating text at the bottom right, no card / icon. The row's arm is its button glyph; Row::dim = grey (not
        // available / not active), else white.
        f.visible = true;
        mode = kModeKeys;
        auto key_row = [&](Arm a, const char* text, bool dim) {
            if (Row* r = set_row(f, a, text)) r->dim = dim;
        };
        f.edSony=in.sonyKeys;
        key_row(kTitle,in.sonyKeys?"HOLD L1":"HOLD LB",false);
        for (int i = 0; i < in.quick_n && i < 5; ++i) {  // A X B L3 R3, from quickmenu.cpp (dim = grey)
            const LegendIn::QuickRow& q = in.quick_rows[i];
            key_row(glyph_arm(q.glyph), q.text, q.dim);
        }
        key_row(kUp, "Return to marker", !in.riding);
        key_row(kDown, flash ? (s.flash_bad ? "Marker refused?" : "Marker placed") : "Place marker", !in.riding);
        key_row(arm_go, "Start / stop skating", !in.skate_on);
        key_row(arm_next, "Skate menu", false);
        key_row(kTitle,in.sonyKeys?"RELEASE L1":"RELEASE LB",false);
        key_row(kReplayKey,"Replay editor",!in.replayReady);
        key_row(kFlightKey,"Noclip",!in.flightReady);
    }
    f.mode = static_cast<uint8_t>(mode);
    // 2026-12-09 cardstyle: while LB is what shows it, the window draws only after LB has been down legend_show_delay
    // (input is untouched: the chords and the card read the pad in their own tick code). A marker flash shows at once.
    if (lb && !s.lb_since) s.lb_since = now ? now : 1;
    if (!lb) s.lb_since = 0;
    // 2026-12-09 cardstyle3: the delay only in the wheel state (it matches the game's wheel); skate mode shows on the LB press
    if (f.visible && lb && !flash && mode == kModeWheel) f.show_at = s.lb_since + s.show_delay_ms;
    if (overlay) publish(f);
    if (f.visible != s.was_visible || (f.visible && std::strcmp(ctx, s.last_ctx) != 0)) {
        if (s.vis_lines < 400) {
            ++s.vis_lines;
            if (f.visible) tick_log(VISE_LOG_INFO, "shown (%s, %s, %d rows) via %s", ctx, lb ? "LB held" : "marker flash",
                                    f.nrows, overlay ? "overlay" : "hint box");
            else tick_log(VISE_LOG_INFO, "hidden (%s)", why_not ? why_not : "?");
        }
        s.was_visible = f.visible;
        s.last_ctx = ctx;
    }
    // hint box fallback: the old behaviour (riding, LB held, menu not open)
    return !overlay && in.riding && lb && !in.menu_open;
}

void set_window_allowed(bool on) { S().allowed.store(on); }
bool window_allowed() { return S().allowed.load(); }

void view_set(bool on) {
    Shared& sh = SH();
    std::lock_guard<std::mutex> lk(sh.mx);
    sh.view_on = on;
    if (!on) sh.segs.clear();
}

bool view_available() { return S().mode == Mode::overlay && S().status.load() == kRunning; }

void view_publish(std::vector<ViewSeg>& segs) {
    Shared& sh = SH();
    std::lock_guard<std::mutex> lk(sh.mx);
    sh.segs.swap(segs);
    ++sh.seg_gen;
    sh.seg_ms = GetTickCount64();
}

void window_stats(WindowStats& o) {
    State& s = S();
    const double us = s.qpc_freq ? 1e6 / static_cast<double>(s.qpc_freq) : 0.0;
    o.thread_us = static_cast<double>(s.thr_qpc.exchange(0)) * us;
    o.loops = s.thr_loops.exchange(0);
    o.view_draws = s.view_draws.exchange(0);
    o.view_us = static_cast<double>(s.view_qpc.exchange(0)) * us;
    o.legend_exists = s.legend_exists.load();
    o.view_exists = s.view_exists.load();
    o.allowed = s.allowed.load();
    o.running = s.status.load() == kRunning;
}

void shutdown() {
    State& s = S();
    if (s.thread) {
        if (s.stop_ev) SetEvent(s.stop_ev);
        const DWORD w = WaitForSingleObject(s.thread, 1500);
        if (w != WAIT_OBJECT_0)
            tick_log(VISE_LOG_WARN, "window thread did not stop within 1.5 s (left running)");
        CloseHandle(s.thread);
        s.thread = nullptr;
    }
    if (s.stop_ev) CloseHandle(s.stop_ev), s.stop_ev = nullptr;
    drain_log();
    if (s.status.load() != kOff) tick_log(VISE_LOG_INFO, "stopped");
    s.status = kOff;
}

}  // namespace hud_overlay
