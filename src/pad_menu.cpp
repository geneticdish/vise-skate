// vise-skate: the gamepad card menu (2026-12-09 padmenu). See pad_menu.hpp and notes/2026-12-09-pad-menu.md.

#include "pad_menu.hpp"

#include "aim_mark.hpp"  // 2026-12-09 dynobj: Review page cursor rows + mark as solid
#include "board.hpp"
#include "teleports.hpp"  // 2026-12-10 (user): saved teleports
#include "auto_coll.hpp"
#include "collision_view.hpp"
#include "bonewatch.hpp"
#include "garments.hpp"
#include "forge.hpp"  // 2026-12-09 forge: "Park editor (free camera)"
#include "object_rails.hpp"
#include "quickmenu.hpp"  // 2026-12-14 (user): Settings boost rows
#include "reactions.hpp"  // 2026-12-09 nativebump: Hulk row
#include "skate_ui.hpp"
#include "world_cache.hpp"
#include "world_rails.hpp"  // 2026-12-11 menu-cleanup: the Rails editor list

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>

namespace pad_menu {
namespace {

constexpr uint16_t kXDpadUp = 0x0001, kXDpadDown = 0x0002, kXDpadLeft = 0x0004, kXDpadRight = 0x0008, kXLShoulder = 0x0100, kXA = 0x1000, kXB = 0x2000,
                   kXX = 0x4000, kXY = 0x8000;
constexpr uint16_t kNav = kXDpadUp | kXDpadDown | kXA | kXB | kXX | kXY;  // list pages: hidden from Skate / quick menu

// 2026-12-09 (user): Review merged into Debug ("Mark aimed object" is Debug's last row)
// 2026-12-11 menu-cleanup: kMarker = the LB-hold card (its only page); the rest are the skate menu's lists (kHome first)
// 2026-12-11 lb-menu: no Ramps list (the park editor has them); Rails editor is a Debug sub-list
enum Page : int { kMarker = 0, kHome, kBoards, kTeleport, kSettings, kDebug, kRailsEd, kDbgAB, kDbgTools, kPageCount };
constexpr const char* kPageName[kPageCount] = {"Marker", "Skate menu", "Boards", "Teleport", "Settings",
                                               "Debug", "Rails editor", "A/B switches", "Logs and tools"};
constexpr int parent(int page) { return page == kDbgAB || page == kDbgTools || page == kRailsEd ? kDebug : kHome; }
constexpr int ext_which(int page) { return page == kSettings ? 0 : page == kDbgAB ? 1 : 2; }  // pad_menu.hpp ext_rows

constexpr int kMaxItems = 20;  // board groups / models are at most 12 (static_asserts there); Debug 19
constexpr int kVisible = 8;    // rows shown at once (the list scrolls with the selection)
constexpr ULONGLONG kRepeatDelayMs = 400, kRepeatMs = 110, kFlashMs = 1800;

enum class Kind : uint8_t {
    none,
    board_group,    // arg = group
    board_model,    // arg = model
    board_drop,     // 2026-12-09 boardhand: toggle board::drop_stays
    park,
    tp,             // 2026-12-10 (user): arg = teleports:: index (A go, B deletes a saved one)
    forge_open,     // 2026-12-09 forge: open the park editor
    mark_review,
    dbg_wipeouts,   // 2026-12-10 (user): wipeout mode cycle, Debug's first row
    dbg_view,
    dbg_layer,     // 2026-12-09: arg = cview::Layer (rails, cars / peds; debuglegend: static / dynamic objects)
    dbg_world,      // 2026-12-09 debuglegend: world = the baked + auto-generated layers together
    dbg_hulk,       // 2026-12-09 nativebump: Hulk (cars flung, no bail from host bodies)
    dbg_dirs,       // 2026-12-10 (user): Show directions (GTA ped vs Skate headings, aim)
    dbg_auto,       // 2026-12-09 (user): auto collision switch (auto_coll.hpp)
    dbg_coll,       // 2026-12-10 (user): arg = diagcoll::Body (auto_coll.hpp); A view, X skating, B walking
    dbg_wcache,
    dbg_bw_skel,
    dbg_bw_frame,
    dbg_ovr_rel,
    // 2026-12-09 cardstyle2: Debug > Card position (the card anchors; hud_overlay pos_*)
    pos_open,
    pos_mode,          // edit the wheel slot / the skate menu anchor
    pos_step,          // fine 1 px / coarse 10 px
    pos_move,          // arg: 0 left, 1 right, 2 up, 3 down (A held repeats)
    pos_reset,
    pos_save,
    // 2026-12-11 menu-cleanup
    open_page,  // arg = Page
    free_cam,   // World Labels free camera (Host::free_cam)
    ext,        // arg = row of ext_rows(ext_which(page))
    rail_ed,    // arg = rails::editor_row index
    boost,      // 2026-12-14 (user): arg 0 speed, 1 jump; d-pad left / right steps it (quickmenu::step_boost_mps)
};

struct Item {
    char text[48] = {};
    int8_t check = -1;
    bool dim = false;
    bool cur = false;  // 2026-12-09: the current pick (green on the card)
    int8_t swatch = -1;  // 2026-12-09 debuglegend: check box drawn as a legend swatch (collision view colour)
    Kind kind = Kind::none;
    int arg = 0;
};

struct List {
    char title[48] = {};
    char hint[48] = {};
    Item items[kMaxItems]{};
    int n = 0;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    bool on = true, gate_on_foot = true, vise_pages = true;
    bool latched = false, toggle_req = false;  // 2026-12-11 menu-cleanup: the static skate menu is up / asked for
    bool hold_lb = false;  // 2026-12-11 menu-hold-lb: opened with LB held -> it closes when LB is released
    bool start_left = true;  // 2026-12-09 cardstyle2: ini pad_menu_start_dpad=left (default) | right (old map)
    ULONGLONG a_rep_next = 0;  // 2026-12-09 cardstyle2: A held on a Card position move row repeats
    // input
    uint16_t prev = 0, masked = 0;
    uint16_t rep_bit = 0;
    ULONGLONG rep_next = 0;
    // pages: level 0 = the page's list, 1 = its sub-list (Boards: a group's models)
    int page = kMarker;
    int level[kPageCount] = {};
    int sel[kPageCount][2] = {};
    int board_group = 0;
    // output for legend()
    bool active = false, last_riding = false;
    bool lb_skate = false;  // 2026-12-10: skating when LB went down (hud_overlay latches the same)
    List list;
    char flash[48] = {};
    ULONGLONG flash_until = 0;
    uint32_t shows = 0, picks = 0;
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[512];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] padmenu: ") + buf);
}

double ini_num(const std::wstring& ini, const wchar_t* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", key, L"", buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double v = std::wcstod(buf, &end);
    return end == buf || !std::isfinite(v) ? def : v;
}

std::string ini_str(const std::wstring& ini, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", key, def, buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(*p < 128 ? static_cast<char>(*p) : '?');
    while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) out.pop_back();
    return out;
}

bool overlay_ok() { return hud_overlay::view_available() && hud_overlay::window_allowed(); }

void flash(const char* fmt, ...) {
    State& s = S();
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(s.flash, sizeof(s.flash), fmt, ap);
    va_end(ap);
    s.flash_until = GetTickCount64() + kFlashMs;
}

Item* add(List& l, Kind k, int arg, int8_t check, const char* fmt, ...) {
    if (l.n >= kMaxItems) return nullptr;
    Item& it = l.items[l.n++];
    it = Item{};
    it.kind = k;
    it.arg = arg;
    it.check = check;
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(it.text, sizeof(it.text), fmt, ap);
    va_end(ap);
    return &it;
}

// 2026-12-10 (user): Debug collision rows: the body's view layer (white skater, azure GTA ped, yellow board)
int coll_layer(int body) {
    return body == diagcoll::kBody ? cview::kSkater : body == diagcoll::kPed ? cview::kGtaPed : cview::kBoard;
}

// X = the skating value (body: Off -> Cars -> On), B = the walking value, Y = the falling value. Atomic only: plugin_entry's ticks apply it
// on the next skating / walking mask change and log the readback.
void coll_switch(int body, int mode) {
    const bool skating = mode == diagcoll::kRide;
    std::atomic<int>& v = diagcoll::mode_values(mode)[body];
    const int m = skating ? diagcoll::next_skate(body, v.load()) : !v.load();
    v.store(m);
    const char* val = skating ? diagcoll::skate_name(body, m) : m ? "On" : "Off";
    logf(VISE_LOG_INFO, "Debug: %s - %s -> %s", diagcoll::body_name(body), diagcoll::mode_name(mode), val);
    flash("%s - %s: %s", diagcoll::body_name(body), diagcoll::mode_name(mode), val);
}

// The current page's rows (rebuilt every tick from the live state: current board, placed ramps, toggle states).
void build(List& l, int page, int level, bool view_on) {
    State& s = S();
    l = List{};
    switch (page) {
        case kHome:  // 2026-12-11 menu-cleanup: the skate menu's first list
            std::snprintf(l.title, sizeof(l.title), "Skate menu");
            std::snprintf(l.hint, sizeof(l.hint), "A open   B close");
            add(l, Kind::open_page, kBoards, -1, "Board: %s  >", board::model_display(board::model_selected()));
            add(l, Kind::open_page, kTeleport, -1, "Teleport  >");
            add(l, Kind::open_page, kSettings, -1, "Settings  >");
            if (forge::enabled()) add(l, Kind::forge_open, 0, -1, "Park editor (free camera)");
            add(l, Kind::open_page, kDebug, -1, "Debug  >");
            break;
        case kRailsEd:  // the rows of the old VISE Menu page "Skate: rails editor" (world_rails.cpp editor_row)
            std::snprintf(l.title, sizeof(l.title), "Rails editor");
            std::snprintf(l.hint, sizeof(l.hint), "A do   B back");
            for (int i = 0; i < rails::editor_row_count(); ++i) {
                const rails::EditorRow er = rails::editor_row(i);
                add(l, Kind::rail_ed, i, er.toggle ? (er.on ? 1 : 0) : -1, "%s", er.label);
            }
            break;
        case kDbgAB:
        case kDbgTools: {
            std::snprintf(l.title, sizeof(l.title), "Debug > %s", kPageName[page]);
            std::snprintf(l.hint, sizeof(l.hint), "A do / toggle   B back");
            ExtRow rows[kMaxItems];
            const int n = ext_rows(ext_which(page), rows, kMaxItems);
            for (int i = 0; i < n; ++i) add(l, Kind::ext, i, rows[i].get ? (rows[i].get() ? 1 : 0) : -1, "%s", rows[i].text);
            break;
        }
        case kBoards:
            if (level == 0) {
                const int cur = board::model_selected();
                std::snprintf(l.title, sizeof(l.title), "Board: %s", board::model_display(cur));
                std::snprintf(l.hint, sizeof(l.hint), "A open / toggle");
                for (int g = 0; g < board::group_count(); ++g)
                    if (Item* it = add(l, Kind::board_group, g, -1, "%s  >", board::group_name(g)))
                        it->cur = g == board::model_group(cur);
                // 2026-12-09 (user): the "Dropped board stays" row was removed: always on (ini board_in_hand_rule=1)
            } else {
                std::snprintf(l.title, sizeof(l.title), "Boards > %s", board::group_name(s.board_group));
                std::snprintf(l.hint, sizeof(l.hint), "A pick   B back");
                for (int i = 0; i < board::model_count(); ++i)
                    if (board::model_group(i) == s.board_group)
                        if (Item* it = add(l, Kind::board_model, i, -1, "%s", board::model_display(i)))
                            it->cur = i == board::model_selected();
            }
            break;
        case kTeleport:
            std::snprintf(l.title, sizeof(l.title), "Teleport");
            std::snprintf(l.hint, sizeof(l.hint), "A go  X save here  Y delete");
            add(l, Kind::park, 0, -1, "Skate park");
            for (int i = 0; i < teleports::count(); ++i)  // 2026-12-10 (user): built-ins, then saved (B deletes)
                add(l, Kind::tp, i, -1, "%s%s", teleports::name(i), teleports::user(i) ? "  (saved)" : "");
            break;
        case kSettings:  // 2026-12-11 menu-cleanup: Settings; level 1 = Card position (was under Debug)
        case kDebug: {
            if (page == kSettings && level == 0) {
                std::snprintf(l.title, sizeof(l.title), "Settings");
                std::snprintf(l.hint, sizeof(l.hint), "A toggle  < > change  B back");
                add(l, Kind::dbg_wipeouts, 0, -1, "Fall mode: %s", wipeouts_name());
                add(l, Kind::boost, 0, -1, "Speed boost: %g m/s  < >", quickmenu::boost_mps(false));
                add(l, Kind::boost, 1, -1, "Jump boost: %g m/s  < >", quickmenu::boost_mps(true));
                ExtRow rows[kMaxItems];
                const int n = ext_rows(ext_which(page), rows, kMaxItems);
                for (int i = 0; i < n; ++i) add(l, Kind::ext, i, rows[i].get ? (rows[i].get() ? 1 : 0) : -1, "%s", rows[i].text);
                add(l, Kind::pos_open, 0, -1, "Card position  >");
                break;
            }
            if (level == 1) {  // 2026-12-09 cardstyle2: Card position sub-page
                char pt[64];
                hud_overlay::pos_format(pt, sizeof(pt));
                std::snprintf(l.title, sizeof(l.title), "Card position: %.34s", pt);
                std::snprintf(l.hint, sizeof(l.hint), "A do (hold A on a move to repeat)  B back");
                const bool sk = hud_overlay::pos_edit_mode() == hud_overlay::kModeSkate;
                add(l, Kind::pos_mode, 0, -1, "Edit: %s", sk ? "Skate menu (board out)" : "Wheel slot (board away)");
                add(l, Kind::pos_step, 0, -1, "Step: %s", hud_overlay::pos_coarse() ? "coarse (10 px)" : "fine (1 px)");
                add(l, Kind::pos_move, 0, -1, "Move left");
                add(l, Kind::pos_move, 1, -1, "Move right");
                add(l, Kind::pos_move, 2, -1, "Move up");
                add(l, Kind::pos_move, 3, -1, "Move down");
                add(l, Kind::pos_reset, 0, -1, "Reset to default");
                add(l, Kind::pos_save, 0, -1, "Save to ini");
                break;
            }
            std::snprintf(l.title, sizeof(l.title), "Debug");
            std::snprintf(l.hint, sizeof(l.hint), "A: show  X: skate  B: walk  Y: fall");
            // 2026-12-09 (user): only the views here; card position / bone watch / garment A/B rows removed
            // (their code and the VISE Menu pages stay)
            // 2026-12-11 menu-cleanup: "Fall mode" moved to Settings
            // 2026-12-10 (user): one collision row per body first: the swatch = its view layer (A), skate = X, walk = B
            for (int b : {diagcoll::kBody, diagcoll::kPed, diagcoll::kDeck})
                if (Item* it = add(l, Kind::dbg_coll, b, cview::layer_on(coll_layer(b)) ? 1 : 0, "%s  skate: %s  walk: %s  fall: %s",
                                   diagcoll::body_name(b), diagcoll::skate_name(b, diagcoll::g_skate[b].load()),
                                   diagcoll::g_walk[b].load() ? "On" : "Off", diagcoll::g_fall[b].load() ? "On" : "Off"))
                    it->swatch = static_cast<int8_t>(cview::legend_colour(coll_layer(b)));
            add(l, Kind::dbg_view, 0, view_on ? 1 : 0, "Show Skate collision");
            {  // 2026-12-09 debuglegend: one row per view layer; its check box is the layer's colour (legend)
                // 2026-12-09 (user): world split into pre-generated (light blue) and auto-generated (deep orange)
                const struct {
                    int layer;
                    const char* text;
                } rows[] = {{cview::kBaked, "Show world (pre-generated)"},
                            {cview::kStatic, "Show static objects"},
                            {cview::kDynObj, "Show dynamic objects"},
                            {cview::kRails, "Show rails"},
                            {cview::kDyn, "Show cars and NPCs"}};
                for (const auto& r : rows)
                    if (Item* it = add(l, Kind::dbg_layer, r.layer, cview::layer_on(r.layer) ? 1 : 0, "%s", r.text))
                        it->swatch = static_cast<int8_t>(cview::legend_colour(r.layer));
            }
            // 2026-12-09 (user): the old Review page, last: marking also makes the model solid (aim_mark.cpp); the
            // aim cursor shows while this page is open, its info rows under the action
            add(l, Kind::mark_review, 0, -1, "Mark aimed  A: OK  X: bad shape  Y: not solid");  // 2026-12-10 (user)
            char info[3][48] = {};
            const int ni = aimmark::card_rows(info, 3);
            for (int i = 0; i < ni; ++i)
                if (Item* it = add(l, Kind::none, 0, -1, "%s", info[i])) it->dim = true;
            add(l, Kind::dbg_dirs, 0, cview::g_dirs.load() ? 1 : 0, "Show directions");  // 2026-12-10 (user): last
            // 2026-12-11 menu-cleanup: the collision-test switches of the old VISE Menu pages, then the two sub-lists
            add(l, Kind::dbg_wcache, 0, wcache::enabled() ? 1 : 0, "World cache: exact map collision");
            add(l, Kind::free_cam, 0, -1, "Free camera (World Labels)");  // 2026-12-11 lb-menu: moved here from the first list
            add(l, Kind::open_page, kRailsEd, -1, "Rails editor  >");      // 2026-12-11 lb-menu: a Debug sub-list now
            add(l, Kind::open_page, kDbgAB, -1, "A/B switches  >");
            add(l, Kind::open_page, kDbgTools, -1, "Logs and tools  >");
            break;
        }
        default: break;
    }
}

int& cur_sel() {
    State& s = S();
    return s.sel[s.page][s.level[s.page] ? 1 : 0];
}

int s_tp = -1;  // 2026-12-10: the teleport A picked (TickOut::tp)

// A on a row. Returns the plugin-local action (if any).
Host activate(const Item& it, bool view_on) {
    State& s = S();
    ++s.picks;
    switch (it.kind) {
        case Kind::board_group: {
            s.board_group = it.arg;
            s.level[kBoards] = 1;
            int r = 0, hl = 0;
            for (int i = 0; i < board::model_count(); ++i) {
                if (board::model_group(i) != it.arg) continue;
                if (i == board::model_selected()) hl = r;
                ++r;
            }
            s.sel[kBoards][1] = hl;
            logf(VISE_LOG_INFO, "Boards: open group %d '%s' (%d models)", it.arg, board::group_name(it.arg), r);
            return Host::none;
        }
        case Kind::board_model:
            logf(VISE_LOG_INFO, "Boards: pick model %d '%s'", it.arg, board::model_id(it.arg));
            board::select_model(it.arg, "pad menu");  // tick: saved, applied live
            flash("Board: %s", board::model_display(it.arg));
            return Host::none;
        case Kind::board_drop: {
            const bool on = !board::drop_stays();
            board::set_drop_stays(on);
            logf(VISE_LOG_INFO, "Boards: dropped board stays -> %s", on ? "on" : "off (0.9.1: back into the hand)");
            flash("Dropped board stays %s", on ? "on" : "off");
            return Host::none;
        }
        case Kind::park:
            logf(VISE_LOG_INFO, "Teleport: skate park");
            flash("Teleport: skate park");
            return Host::park;
        case Kind::tp:  // 2026-12-10 (user)
            logf(VISE_LOG_INFO, "Teleport: %s", teleports::name(it.arg));
            flash("Teleport: %s", teleports::name(it.arg));
            s_tp = it.arg;
            return Host::tp_go;
        case Kind::forge_open:  // 2026-12-09 forge: the editor's tick opens it (it ignores the A / LB still held)
            logf(VISE_LOG_INFO, "skate menu: Park editor");
            forge::request_enter("skate menu > Park editor");
            flash("Park editor");
            return Host::none;
        case Kind::mark_review:
            logf(VISE_LOG_INFO, "Review: mark aimed object (rails\\review.json + solid: cache\\bounds\\marked.tsv)");
            orails::request_mark();   // atomic; object_rails tick captures the camera ray hit
            aimmark::request_mark(aimmark::kSolidOk);  // 2026-12-10 (user): A = solid, right shape (X / B: tick)
            flash("Marked: solid, right shape");
            return Host::none;
        case Kind::dbg_view:
            logf(VISE_LOG_INFO, "Debug: Show Skate collision -> %s", view_on ? "off" : "on");
            flash("Skate collision view %s", view_on ? "off" : "on");
            return Host::view_toggle;
        case Kind::dbg_layer: {
            const bool on = !cview::layer_on(it.arg);
            cview::menu_layer_toggle(reinterpret_cast<void*>(static_cast<uintptr_t>(it.arg)), on ? 1 : 0);
            if (it.arg == cview::kRails)  // 2026-12-10 (user): the rails row also switches the purple clearance boxes
                cview::menu_layer_toggle(reinterpret_cast<void*>(static_cast<uintptr_t>(cview::kClear)), on ? 1 : 0);
            logf(VISE_LOG_INFO, "Debug: view layer %s -> %s", cview::layer_label(it.arg), on ? "on" : "off");
            flash("%s %s",
                  it.arg == cview::kRails    ? "Rails"
                  : it.arg == cview::kStatic ? "Static objects"
                  : it.arg == cview::kDynObj ? "Dynamic objects"
                  : it.arg == cview::kSkater ? "Skater collision"
                  : it.arg == cview::kBoard  ? "Board collision"
                  : it.arg == cview::kGtaPed ? "GTA ped collision"
                  : it.arg == cview::kBaked  ? "World"
                  : it.arg == cview::kAuto   ? "Auto-generated"
                                             : "Cars and NPCs",
                  on ? "shown" : "hidden");
            // the layers draw inside the collision view: showing one with the view off turns the view on
            return on && !view_on ? Host::view_toggle : Host::none;
        }
        case Kind::dbg_world: {  // 2026-12-09 debuglegend: baked + auto-generated together
            const bool on = !(cview::layer_on(cview::kBaked) || cview::layer_on(cview::kAuto));
            for (int L : {static_cast<int>(cview::kBaked), static_cast<int>(cview::kAuto)})
                cview::menu_layer_toggle(reinterpret_cast<void*>(static_cast<uintptr_t>(L)), on ? 1 : 0);
            logf(VISE_LOG_INFO, "Debug: view layers baked + auto-generated (world) -> %s", on ? "on" : "off");
            flash("World %s", on ? "shown" : "hidden");
            return on && !view_on ? Host::view_toggle : Host::none;
        }
        case Kind::dbg_auto: {  // 2026-12-09 (user): atomic only; the next host-world push leaves the live parts out
            const bool on = !autocoll::on();
            autocoll::set(on);
            logf(VISE_LOG_INFO, "Debug: auto collision (live ground + walls) -> %s", on ? "on" : "off");
            flash("Auto collision %s", on ? "on" : "off");
            return Host::none;
        }
        case Kind::dbg_coll: {  // 2026-12-10 (user): A = the body's view layer (X / B: coll_switch)
            Item layer = it;
            layer.kind = Kind::dbg_layer;
            layer.arg = coll_layer(it.arg);
            return activate(layer, view_on);
        }
        case Kind::dbg_dirs: {  // 2026-12-10 (user): atomic only; plugin_entry's view tick draws and logs
            const bool on = !cview::g_dirs.load();
            cview::g_dirs.store(on);
            logf(VISE_LOG_INFO, "Debug: Show directions -> %s", on ? "on" : "off");
            flash("Directions %s", on ? "on" : "off");
            return Host::none;
        }
        case Kind::dbg_wipeouts:  // 2026-12-10 (user): plugin_entry sets the runtime's env mask and logs
            wipeouts_next();
            flash("Fall mode: %s", wipeouts_name());
            return Host::none;
        case Kind::dbg_hulk: {  // 2026-12-09 nativebump: atomic + env var only; reactions' tick acts
            const bool on = !react::hulk_on();
            react::set_hulk(on);
            logf(VISE_LOG_INFO, "Debug: Hulk -> %s", on ? "on" : "off");
            flash("Hulk %s", on ? "on" : "off");
            return Host::none;
        }
        case Kind::dbg_wcache: {
            const bool on = !wcache::enabled();
            wcache::set_enabled(on);
            logf(VISE_LOG_INFO, "Debug: World cache exact map collision -> %s", on ? "on" : "off");
            flash("World cache %s", on ? "on" : "off");
            return Host::none;
        }
        case Kind::dbg_bw_skel:
        case Kind::dbg_bw_frame: {
            const bool frame = it.kind == Kind::dbg_bw_frame;
            if (bonewatch::armed_or_pending()) {
                flash("Bone watch already running");
                return Host::none;
            }
            if (frame) bonewatch::menu_toggle_frame(nullptr, 1);
            else bonewatch::menu_toggle(nullptr, 1);
            logf(VISE_LOG_INFO, "Debug: bone watch (%s) requested", frame ? "anim frame" : "skeleton");
            flash("Bone watch (%s): runs while skating", frame ? "frame" : "skeleton");
            return Host::none;
        }
        case Kind::dbg_ovr_rel: {
            const bool on = !garments::ovr_bind_on();
            garments::menu_ovr_bind_toggle(nullptr, on ? 1 : 0);
            logf(VISE_LOG_INFO, "Debug: garments bind-relative (ovr_rel) -> %s", on ? "on" : "off");
            flash("ovr_rel %s", on ? "on" : "off");
            return Host::none;
        }
        case Kind::pos_open:
            s.level[kSettings] = 1;
            s.sel[kSettings][1] = 2;  // "Move left"
            logf(VISE_LOG_INFO, "Settings: Card position opened");
            return Host::none;
        // ---- 2026-12-11 menu-cleanup ----
        case Kind::open_page:
            s.page = it.arg;
            s.level[s.page] = 0;
            logf(VISE_LOG_INFO, "skate menu: open '%s'", kPageName[s.page]);
            return Host::none;
        case Kind::free_cam:
            logf(VISE_LOG_INFO, "skate menu: Free camera (World Labels)");
            return Host::free_cam;
        case Kind::ext: {
            ExtRow rows[kMaxItems];
            const int n = ext_rows(ext_which(s.page), rows, kMaxItems);
            if (it.arg >= n) return Host::none;
            const ExtRow& r = rows[it.arg];
            if (r.get) {
                const bool on = !r.get();
                r.fn(r.user, on ? 1 : 0);
                logf(VISE_LOG_INFO, "%s: '%s' -> %s (reads back %s)", kPageName[s.page], r.text, on ? "on" : "off",
                     r.get() ? "on" : "off");
                flash("%.36s %s", r.text, on ? "on" : "off");
            } else {
                r.act(r.user);
                logf(VISE_LOG_INFO, "%s: '%s'", kPageName[s.page], r.text);
                flash("%.44s", r.text);
            }
            return Host::none;
        }
        case Kind::rail_ed: {
            const rails::EditorRow er = rails::editor_row(it.arg);
            void* user = reinterpret_cast<void*>(static_cast<uintptr_t>(it.arg));
            if (er.toggle) rails::menu_editor_toggle(user, er.on ? 0 : 1);
            else rails::menu_editor_action(user);
            logf(VISE_LOG_INFO, "Rails editor: '%s'%s", er.label, er.toggle ? (er.on ? " -> off" : " -> on") : "");
            flash("%.44s", er.label);
            return Host::none;
        }
        case Kind::pos_mode:
            hud_overlay::pos_set_edit_mode(hud_overlay::pos_edit_mode() == hud_overlay::kModeSkate ? hud_overlay::kModeWheel
                                                                                                   : hud_overlay::kModeSkate);
            flash("Editing the %s", hud_overlay::pos_edit_mode() == hud_overlay::kModeSkate ? "skate menu" : "wheel slot");
            return Host::none;
        case Kind::pos_step:
            hud_overlay::pos_set_coarse(!hud_overlay::pos_coarse());
            return Host::none;
        case Kind::pos_move: {
            static const int kDx[4] = {-1, 1, 0, 0}, kDy[4] = {0, 0, -1, 1};
            hud_overlay::pos_nudge(kDx[it.arg & 3], kDy[it.arg & 3]);
            return Host::none;
        }
        case Kind::pos_reset: {
            hud_overlay::pos_reset();
            char pt[64];
            hud_overlay::pos_format(pt, sizeof(pt));
            logf(VISE_LOG_INFO, "Card position: reset -> %s", pt);
            flash("Reset (not saved yet)");
            return Host::none;
        }
        case Kind::pos_save: {
            const bool ok = hud_overlay::pos_save();
            flash(ok ? "Saved to vise-skate.ini" : "Save FAILED (see the log)");
            return Host::none;
        }
        case Kind::boost:
            flash("D-pad left / right: change");
            return Host::none;
        case Kind::none: break;
    }
    return Host::none;
}

// 2026-12-11 menu-cleanup: the static skate menu closes (the LB-hold card is the Marker page again)
void close_menu(const char* why) {
    State& s = S();
    if (!s.latched) return;
    s.latched = false;
    s.page = kMarker;
    logf(VISE_LOG_INFO, "skate menu: closed (%s)", why);
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    s.on = ini_num(ini, L"pad_menu", 1) != 0;
    const std::string gate = ini_str(ini, L"pad_menu_gate", L"lb");
    s.gate_on_foot = gate != "lb_riding";
    s.vise_pages = ini_num(ini, L"pad_menu_vise_pages", 1) != 0;
    s.start_left = ini_str(ini, L"pad_menu_start_dpad", L"left") != "right";
    logf(VISE_LOG_INFO, "settings: pad_menu_start_dpad=%s: LB + d-pad %s = start / stop skating; LB + d-pad %s = "
                        "skate menu (the card, or the game's list menu without the overlay)",
         s.start_left ? "left" : "right", s.start_left ? "left" : "right", s.start_left ? "right" : "left");
    logf(VISE_LOG_INFO, "settings: pad_menu=%d pad_menu_gate=%s (%s) pad_menu_vise_pages=%d; skate menu: %d lists; "
                        "needs legend=overlay (borderless / windowed)",
         s.on ? 1 : 0, s.gate_on_foot ? "lb" : "lb_riding",
         s.gate_on_foot ? "LB held: riding or on foot" : "LB held while riding only", s.vise_pages ? 1 : 0,
         static_cast<int>(kPageCount) - 1);
}

bool configured() { return S().on; }
bool vise_pages() { return S().vise_pages; }

bool start_left() { return S().start_left; }

bool takes_menu() { return S().on && overlay_ok(); }
void request_toggle() { S().toggle_req = true; }
bool menu_wanted() { return S().latched || S().toggle_req; }
int page() { return S().page; }

// aim cursor: 2026-12-09 (user) only while Debug's "Mark aimed object" row is selected (not every Debug row)
bool lr_taken() {
    const State& s = S();
    if (!s.active || !s.latched) return false;
    const int sel = s.sel[s.page][s.level[s.page] ? 1 : 0];
    return sel >= 0 && sel < s.list.n && s.list.items[sel].kind == Kind::boost;
}

bool review_open() {
    const State& s = S();
    if (!s.active || s.page != kDebug || s.level[kDebug] != 0) return false;
    const int sel = s.sel[kDebug][0];
    return sel >= 0 && sel < s.list.n && s.list.items[sel].kind == Kind::mark_review;
}

TickOut tick(const TickIn& in) {
    State& s = S();
    TickOut out;
    const ULONGLONG now = GetTickCount64();
    const uint16_t b = in.buttons, rise = static_cast<uint16_t>(b & ~s.prev);
    s.prev = b;
    s.masked &= b;  // a masked button is Skate's again once released (even after LB went up)
    s.last_riding = in.riding;
    const bool lb = (b & kXLShoulder) != 0;
    // 2026-12-11 menu-cleanup: the static skate menu. Opens when the player is free or the board is out; closes on B on
    // the first list, a pick that leaves (teleport, editors), pause, a blocked player, or when the overlay can't draw.
    // 2026-12-13 (user) menu-hold-lb: it is only drawn while LB is held. While skating, releasing LB hides it and keeps
    // the place (list, level, selected row): the next LB press shows the same place. Off the board, releasing LB closes
    // it. Leaving skate mode, or B on the first list, goes back to the key list. While skating the chord toggles: from the key list it opens the menu, from the menu it goes back to the key list.
    const bool toggle = s.toggle_req;
    s.toggle_req = false;
    const bool menu_ok = s.on && overlay_ok() && !in.list_menu_open && !in.paused &&
                         (in.riding || in.board_out || in.on_foot_ok);
    const bool skate_mode = in.riding || in.board_out;
    if (toggle && s.latched) {
        // 2026-12-13 (user): skating: the chord = B out to the top = the key list, and the place is forgotten; off the
        // board it does nothing
        if (skate_mode) close_menu("the chord (back to the key list)");
    } else if (toggle && !menu_ok) {
        logf(VISE_LOG_INFO, "skate menu: not now (paused / player not free / game list menu open / overlay off)");
    } else if (toggle) {
        s.latched = true;
        s.page = kHome;
        s.rep_bit = 0;
        s.hold_lb = lb;  // the VISE Menu row opens it without LB: that one stays up until B / the chord
        logf(VISE_LOG_INFO, "skate menu: opened (%s%s)", in.riding ? "riding" : "on foot", s.hold_lb ? ", while LB is held" : "");
    } else if (s.latched && !menu_ok) {
        close_menu("paused / player not free / overlay off");
    } else if (s.latched && s.hold_lb && !lb && !skate_mode) {
        close_menu("LB released off the board");  // skate mode ended while LB was up: the place is forgotten
    }
    // 2026-12-09 cardstyle2: board out (skating / activating / bail handoff) too; on foot only without wheel mode (the
    // wheel slot is not a card)
    // 2026-12-10 (user): the card type is chosen at the LB press: start skating from the weapon wheel (LB + d-pad) and
    // the card waits for the next press; stop with LB held and the card stays until LB is released
    if (!lb) s.lb_skate = in.riding || in.board_out;
    const bool active = (s.latched && (lb || !s.hold_lb)) || (s.on && lb && overlay_ok() && !in.list_menu_open && !in.paused &&
                                      (s.lb_skate || (s.gate_on_foot && in.on_foot_ok && !hud_overlay::wheel_mode_on())));
    if (active != s.active) {
        if (s.shows < 200) {
            ++s.shows;
            logf(VISE_LOG_INFO, "card %s (page %d '%s', %s)", active ? "shown" : "hidden", s.page + 1, kPageName[s.page],
                 in.riding ? "riding" : "on foot");
        }
        s.active = active;
    }
    if (!active) {
        s.rep_bit = 0;
        out.mask = s.masked;
        return out;
    }
    out.active = true;
    out.marker_page = !s.latched;  // 2026-12-11 menu-cleanup: LB-hold = the Marker page only
    if (!out.marker_page) {
        s.masked |= static_cast<uint16_t>((rise & kNav) | (b & (kXDpadUp | kXDpadDown)));
        out.suppress_game = !in.riding;
        build(s.list, s.page, s.level[s.page], in.view_on);
        int& sel = cur_sel();
        const int n = s.list.n;
        // up / down: the press edge, then auto-repeat while held
        int move = 0;
        for (uint16_t bit : {kXDpadUp, kXDpadDown}) {
            if (rise & bit) {
                move = bit == kXDpadUp ? -1 : 1;
                s.rep_bit = bit;
                s.rep_next = now + kRepeatDelayMs;
            }
        }
        if (!move && s.rep_bit && (b & s.rep_bit) && now >= s.rep_next) {
            move = s.rep_bit == kXDpadUp ? -1 : 1;
            s.rep_next = now + kRepeatMs;
        }
        if (s.rep_bit && !(b & s.rep_bit)) s.rep_bit = 0;
        if (n > 0) sel = ((sel + move) % n + n) % n;
        else sel = 0;
        // 2026-12-09 cardstyle2: A held on a Card position move row repeats (400 ms, then every 50 ms)
        bool a_fire = (rise & kXA) != 0;
        if (a_fire) s.a_rep_next = now + kRepeatDelayMs;
        else if ((b & kXA) && n > 0 && s.list.items[sel].kind == Kind::pos_move && now >= s.a_rep_next)
            a_fire = true, s.a_rep_next = now + 50;
        if (a_fire && n > 0) {
            const Item it = s.list.items[sel];
            out.host = activate(it, in.view_on);
            out.tp = s_tp;
            // 2026-12-11 menu-cleanup: a pick that takes the player elsewhere closes the skate menu
            if (out.host == Host::park || out.host == Host::tp_go || out.host == Host::free_cam || it.kind == Kind::forge_open)
                close_menu("picked");
            build(s.list, s.page, s.level[s.page], in.view_on);  // a sub-list opened / a state changed
            int& sel2 = cur_sel();
            sel2 = s.list.n > 0 ? std::clamp(sel2, 0, s.list.n - 1) : 0;
        } else if ((rise & (kXX | kXY)) && n > 0 && s.list.items[sel].kind == Kind::mark_review) {
            // 2026-12-10 (user): X = solid but the wrong shape, Y = should not be solid (2026-12-11: was B; B = back)
            const int v = rise & kXX ? aimmark::kSolidBadShape : aimmark::kNotSolid;
            logf(VISE_LOG_INFO, "Review: mark aimed object -> %s", v == aimmark::kNotSolid ? "not solid" : "solid, wrong shape");
            orails::request_mark();
            aimmark::request_mark(v);
            flash("Marked: %s", v == aimmark::kNotSolid ? "not solid" : "solid, wrong shape");
        } else if ((rise & (kXX | kXB | kXY)) && n > 0 && s.list.items[sel].kind == Kind::dbg_coll) {
            // 2026-12-10 (user): on the collision rows X = skating, B = walking collision; B does not go back here
            // (Debug's collision rows are on level 0 anyway); B goes back on every other row
            coll_switch(s.list.items[sel].arg, rise & kXX ? diagcoll::kRide : rise & kXY ? diagcoll::kFall : diagcoll::kWalk);
            build(s.list, s.page, s.level[s.page], in.view_on);
        } else if ((rise & (kXDpadLeft | kXDpadRight)) && n > 0 && s.list.items[sel].kind == Kind::boost) {
            // 2026-12-14 (user): plugin_entry leaves the LB + left / right chords alone on this row (lr_taken)
            const bool jump = s.list.items[sel].arg == 1;
            s.masked |= static_cast<uint16_t>(rise & (kXDpadLeft | kXDpadRight));
            quickmenu::step_boost_mps(jump, rise & kXDpadRight ? 1 : -1);
            flash("%s boost: %g m/s (saved)", jump ? "Jump" : "Speed", quickmenu::boost_mps(jump));
            build(s.list, s.page, s.level[s.page], in.view_on);
        } else if ((rise & kXX) && s.page == kTeleport) {  // 2026-12-10 (user): save the current spot
            out.host = Host::tp_add;
        } else if ((rise & kXY) && s.page == kTeleport && n > 0 && s.list.items[sel].kind == Kind::tp) {  // 2026-12-11: was B
            const int i = s.list.items[sel].arg;
            if (teleports::user(i)) {
                logf(VISE_LOG_INFO, "Teleport: deleted '%s'", teleports::name(i));
                flash("Deleted %s", teleports::name(i));
                teleports::remove(i);
            } else {
                flash("Built-in teleport: not deleted");
            }
            build(s.list, s.page, s.level[s.page], in.view_on);
            sel = s.list.n > 0 ? std::clamp(sel, 0, s.list.n - 1) : 0;
        } else if ((rise & kXB) && s.level[s.page] > 0) {
            s.level[s.page] = 0;
            logf(VISE_LOG_INFO, "B: back to '%s'", kPageName[s.page]);
            build(s.list, s.page, 0, in.view_on);
        } else if ((rise & kXB) && s.page != kHome) {  // 2026-12-11 menu-cleanup: back one list
            s.page = parent(s.page);
            logf(VISE_LOG_INFO, "B: back to '%s'", kPageName[s.page]);
            build(s.list, s.page, s.level[s.page], in.view_on);
        } else if (rise & kXB) {
            close_menu("B on the first list");
        }
    }
    out.mask = s.masked;
    return out;
}

void legend(hud_overlay::LegendIn& li) {
    State& s = S();
    hud_overlay::LegendIn::Card& c = li.card;
    c = hud_overlay::LegendIn::Card{};
    if (!s.active) return;
    c.on = true;
    c.list = c.sticky = s.latched;  // 2026-12-11 menu-cleanup: the skate menu's list; else the Marker page (LB held)
    if (!c.list) return;
    const List& l = s.list;
    const int sel = l.n > 0 ? std::clamp(cur_sel(), 0, l.n - 1) : -1;
    c.pos_page = s.page == kSettings && s.level[kSettings] == 1;  // 2026-12-09 cardstyle2
    if (c.pos_page && sel >= 0) std::snprintf(c.pos_sel, sizeof(c.pos_sel), "%s", l.items[sel].text);
    const int vis = std::min<int>({kVisible, l.n, static_cast<int>(std::size(c.rows))});
    const int top = l.n > vis ? std::clamp(sel - vis / 2, 0, l.n - vis) : 0;
    if (l.n > vis) std::snprintf(c.title, sizeof(c.title), "%.36s  %d/%d", l.title, sel + 1, l.n);
    else std::snprintf(c.title, sizeof(c.title), "%s", l.title);
    for (int i = 0; i < vis; ++i) {
        const Item& it = l.items[top + i];
        hud_overlay::LegendIn::CardRow& r = c.rows[c.nrows++];
        std::snprintf(r.text, sizeof(r.text), "%s", it.text);
        r.check = it.check;
        r.dim = it.dim;
        r.swatch = it.swatch;  // 2026-12-09 debuglegend
        r.cur = it.cur;
        if (top + i == sel) c.sel = i;
    }
    if (GetTickCount64() < s.flash_until) std::snprintf(c.hint, sizeof(c.hint), "%s", s.flash);
    else std::snprintf(c.hint, sizeof(c.hint), "%s", l.hint);
}

void shutdown() { logf(VISE_LOG_INFO, "shutdown: %u picks", S().picks); }

}  // namespace pad_menu
