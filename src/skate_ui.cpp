// vise-skate: game-UI pieces (hint, list menu, skate park teleport). See skate_ui.hpp and PORT.md section 14.

#include "skate_ui.hpp"

#include "board.hpp"  // 2026-12-09 board picker
#include "ramps.hpp"  // 2026-12-09 ramps: the Ramps sub-list
#include "controls.hpp"
#include "object_rails.hpp"  // 2026-12-09 rail-editor: "Mark for rail review" row
#include "aim_mark.hpp"     // 2026-12-09 dynobj: the same row marks the model as solid
#include "forge.hpp"        // 2026-12-11: park teleport keeps a freeze only while the park editor runs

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
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <vector>

namespace skate_ui {
namespace {

// ---- natives (GTA VI 1.0.2.1 + VISE's own). Layouts / evidence: PORT.md section 14. ----
constexpr uint64_t VISE_SHOW_HINT = 0x56495345484E5431ull;          // buf, buf, f32, u32 x4 -> i32 (core hud_hint.hpp)
constexpr uint64_t CLEAR_MESSAGE_REQUEST = 0x028F05B3DB4CB0FAull;   // i32 type, i32 id -> (re-shards; core game_ui.cpp)
constexpr uint64_t VISE_SET_TEXT_LABEL = 0x5649534554584C31ull;     // u32 label, buf words -> b (core text_labels.hpp)
constexpr uint64_t VISE_CLEAR_TEXT_LABEL = 0x5649534554584C30ull;   // u32 label -> b
constexpr uint64_t TASK_CLEAR_LIST_MENU_ITEMS = 0x868B9264EC2C9BAAull;  // ->
constexpr uint64_t CREATE_LOCALIZED_TEXT = 0x2383CE86E9D52467ull;   // i32 0, u32 label, u64 0 -> u64 text
constexpr uint64_t INSERT_LIST_MENU_ITEM = 0x3D12B03B73A11760ull;   // u64 text, b, b enabled, b, i32 -1 ->
constexpr uint64_t SET_LIST_MENU_HIGHLIGHT = 0x2C6E0E183E98C78Full; // i32 row0 -> (_SET_ENTITY_LIST_MENU_HIGHLIGHT)
constexpr uint64_t OPEN_LIST_MENU_AT_COORDS = 0x99E3B31A96BBCDB7ull;  // v3, packed v2 (0), i32 0 ->
constexpr uint64_t CLOSE_LIST_MENU = 0x147BAA06E0592E15ull;         // ->
constexpr uint64_t IS_CONTROL_JUST_PRESSED = 0xE224B6D0A7FBE8EFull; // i32 pad, u32 action -> b
constexpr uint64_t GET_PAUSE_STATE_FLAGS = 0x720E1FEEB8C2F549ull;   // -> b (meaning unverified; edge only)
constexpr uint64_t PLAYER_PED_ID = 0x6471F11FF69D8A77ull;           // -> h
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;       // h, b -> v3
constexpr uint64_t GET_GROUND_Z_AND_NORMAL = 0x9CE61954D5D63565ull; // v3, ptr f32, ptr v3 -> b (16-aligned outs)
constexpr uint64_t SET_ENTITY_COORDS_NO_OFFSET = 0x53E25C7ADC65CCAEull;  // h, v3, b, b, b, f32 ->
constexpr uint64_t SET_ENTITY_HEADING = 0xBA3B9AE430D463F9ull;      // h, f32 radians ->
constexpr uint64_t GET_ENTITY_HEADING = 0x91D0AAF83DCF226Aull;      // h -> f32 radians
constexpr uint64_t FREEZE_ENTITY_POSITION = 0x294E68AB82610485ull;  // h, b ->
constexpr uint64_t IS_ENTITY_FROZEN = 0xA848BFF0F7C2B682ull;        // h -> b
// 2026-12-11 teleport preload: VISE Menu's (plugins/vise-menu/src/natives.hpp, v0.4.0)
constexpr uint64_t SET_FOCUS_POS_AND_VEL = 0x99BABF1DDA091077ull;   // v3, v3 ->
constexpr uint64_t CLEAR_FOCUS = 0x1B6C104179335083ull;             // ->
constexpr uint64_t REQUEST_COLLISION_AT_COORD = 0x9D5FCC36F5C8DF0Eull;  // v3 ->
constexpr uint64_t HAS_COLLISION_LOADED_AT_POS = 0xEC63BA54940423B9ull; // v3 -> b
constexpr uint64_t LOAD_SCENE_START_SPHERE = 0x40D0E830AEC0755Aull; // v3, f32, i32 -> b
constexpr uint64_t LOAD_SCENE_STOP = 0x63C1863CA574FEE6ull;         // -> (never NEW_LOAD_SCENE_STOP)
constexpr uint64_t IS_LOAD_SCENE_ACTIVE = 0x3888A0D530BA20AFull;    // -> b
constexpr uint64_t IS_LOAD_SCENE_LOADED = 0xA3F8F868F6F608E4ull;    // -> b

constexpr uint32_t kHudHintType = 7;

constexpr uint32_t joaat(const char* p) noexcept {
    uint32_t h = 0;
    for (; *p; ++p) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        h += static_cast<uint8_t>(c);
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}
constexpr uint32_t kMenuUp = joaat("INPUT_GAME_MENU_UP");
constexpr uint32_t kMenuDown = joaat("INPUT_GAME_MENU_DOWN");
constexpr uint32_t kMenuAccept = joaat("INPUT_GAME_MENU_ACCEPT");
constexpr uint32_t kMenuCancel = joaat("INPUT_GAME_MENU_CANCEL");
static_assert(kMenuUp == 0x911CB09Eu && kMenuDown == 0x4403F97Fu, "brain ui README hashes");
static_assert(kMenuAccept == 0x43DBF61Fu && kMenuCancel == 0x308588E6u, "brain ui README hashes");

constexpr uint16_t kXStart = 0x0010, kXLShoulder = 0x0100;

// Labels lent to our rows while the list is open (list_menu_helpers.luau LABEL_POOL: rarely shown by the game).
constexpr const char* kLabelPool[] = {"INTERACT_DEFUSE",  "INTERACT_THREATEN", "INTERACT_INTIMIDATE", "INTERACT_LOOT",
                                      "INTERACT_ROB",     "INTERACT_INSPECT",  "INTERACT_SEARCH",     "INTERACT_SELL",
                                      "INTERACT_GIVE",    "INTERACT_HELP",     "INTERACT_BUY",        "INTERACT_DRINK"};
// Ticks before the highlight is set again (list_menu_helpers.luau QUIET_AFTER_*).
constexpr int kQuietAfterPress = 15, kQuietAfterOpen = 5;

constexpr char kHintTitle[] = "Session marker";
constexpr char kHintBody[] = "D-pad down: place   Hold d-pad up: go to marker";
constexpr char kRowStart[] = "Start skating";
constexpr char kRowPark[] = "Skate park";  // 2026-12-09: in the Teleport sub-list
constexpr char kRowTeleport[] = "Teleport";
constexpr int kOpenTeleports = -2;  // row_model marker: the main list's Teleport row opens the locations
// 2026-12-09 rail-editor: main-list row; the next tick records the aimed object into rails\review.json
constexpr char kRowMarkReview[] = "Mark aimed object";  // 2026-12-09 dynobj: rail review + mark as solid
constexpr int kMarkReview = -4;  // (-3 = ramps kOpenRamps)  // row_model marker
// 2026-12-09 ramps: the main list's Ramps row opens the ramps list; its rows carry these row_model markers
constexpr char kRowRamps[] = "Ramps";
constexpr char kRowRampPlace[] = "Place in front of me";
constexpr char kRowRampRotate[] = "Rotate nearest";
constexpr char kRowRampRemove[] = "Remove nearest";
constexpr int kOpenRamps = -3, kRampModel = -10, kRampPlace = -11, kRampRotate = -12, kRampRemove = -13,
              kRampClear = -14;
// end 2026-12-09 ramps
// 2026-12-09: teleport locations (one for now; add rows here, each with its Pick)
// 2026-12-09 board picker: no "Stop skating" / "Close" rows any more (LB + d-pad right stops, B closes).
constexpr int kMaxRows = static_cast<int>(std::size(kLabelPool));

struct alignas(16) Out16 {
    float v[4];
};

struct State {
    const vise_host_api_v1* host = nullptr;
    // hint
    bool hint_on = true, hint_dead = false, hint_shown = false, hint_refused = false;
    int32_t hint_id = 0;
    uint32_t hint_shows = 0;
    // menu
    bool menu_on = true, menu_dead = false, open = false, wait_release = false, pause_base = false, pause_ok = true;
    uint16_t prev_buttons = 0;
    int rows = 0, hl = 0, sync_in = -1;
    Pick actions[kMaxRows] = {};
    const char* words[kMaxRows] = {};
    uint32_t lent[kMaxRows] = {};
    int lent_n = 0;
    // 2026-12-09 board picker: which list is up, the model of each board row, the row texts we build, and a list to
    // open on the next tick (switching lists closes this one first)
    // (2026-12-09 board picker: groups = Boards / Jokes / Weapons, boards = the models of `group`)
    enum class List { main, groups, boards, teleport, ramps, ramp_models } list = List::main,
                                                                           reopen = List::main;  // 2026-12-09 ramps: +2
    char ramp_rows[2][64] = {};  // 2026-12-09 ramps: "Model: ..." and "Clear all (n)"
    bool reopen_pending = false, skating_at_open = false, hold_lb = false;
    int reopen_hl = 0;
    int group = 0;
    int row_model[kMaxRows] = {};
    char board_row[64] = {};
    char model_rows[kMaxRows][64] = {};
    ULONGLONG opened_at = 0;
    bool refused_logged = false;
    bool open_req = false;  // 0.7.0: menu_request_toggle()
    // park
    float park[3] = {-977.0f, 136.0f, 2.8f};
    float park_heading_deg = 0.0f;
    float tg[3] = {0, 0, 0}, tg_h = 0;  // 2026-12-10: this teleport's target (the park or a saved spot)
    int park_wait_ms = 10000;  // 2026-12-11: VISE Menu's teleport timeout
    bool place_b[3] = {false, true, true};
    // 2026-12-11 teleport preload (VISE Menu's begin_ground_sweep_teleport / advance_teleport): loading = frozen in
    // place while focus + collision + load scene stream the target; settle = placed, 150 ms before the release
    enum class Park { idle, loading, settle } pk = Park::idle;
    vise::NativeHandle pk_ped{};
    bool pk_was_frozen = false;
    bool pk_scene = false, pk_scene_ready = false;
    int pk_ready_samples = 0;
    float pk_origin = 1.0f;
    ULONGLONG pk_t0 = 0, pk_deadline = 0, pk_placed_at = 0;
    uint32_t pk_probes = 0;
    float pk_ground = NAN;
};

State& S() {
    static State s;
    return s;
}

void logf(const char* tag, vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[1024];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] ") + tag + ": " + buf);
}

std::string ini_str(const std::wstring& ini, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[256] = {};
    GetPrivateProfileStringW(L"skate", key, def, buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(*p < 128 ? static_cast<char>(*p) : '?');
    return out;
}

double num(const std::string& v, double def) {
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    return end == v.c_str() || !std::isfinite(d) ? def : d;
}

vise_status_t call(uint64_t hash, vise::NativeCall& c) { return vise::Host(S().host).invoke_native(hash, c); }

// ---- small native helpers (tick only) ----
vise::NativeHandle player() {
    vise::NativeCall c;
    return call(PLAYER_PED_ID, c) == VISE_OK ? c.return_handle(0) : vise::NativeHandle{};
}
vise::Vec3 coords(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_bool(false);
    return call(GET_ENTITY_COORDS, c) == VISE_OK ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}
bool ground(float x, float y, float z, float& gz) {
    Out16 zo{}, no{};
    zo.v[0] = NAN;
    vise::NativeCall c;
    c.push_vec3({x, y, z});
    c.push_u64(reinterpret_cast<uint64_t>(&zo));
    c.push_u64(reinterpret_cast<uint64_t>(&no));
    if (call(GET_GROUND_Z_AND_NORMAL, c) != VISE_OK) return false;
    gz = zo.v[0];
    return c.return_bool(0) && std::isfinite(gz);
}
void set_coords(const vise::NativeHandle& h, float x, float y, float z) {
    const State& s = S();
    vise::NativeCall c;
    c.push_handle(h);
    c.push_vec3({x, y, z});
    c.push_bool(s.place_b[0]);
    c.push_bool(s.place_b[1]);
    c.push_bool(s.place_b[2]);
    c.push_f32(-1.0f);
    call(SET_ENTITY_COORDS_NO_OFFSET, c);
}
void set_heading(const vise::NativeHandle& h, float rad) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_f32(rad);
    call(SET_ENTITY_HEADING, c);
}
float heading_deg(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    return call(GET_ENTITY_HEADING, c) == VISE_OK ? c.return_f32(0) * 57.2957795f : NAN;
}
void freeze(const vise::NativeHandle& h, bool on) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_bool(on);
    call(FREEZE_ENTITY_POSITION, c);
}
bool is_frozen(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    return call(IS_ENTITY_FROZEN, c) == VISE_OK && c.return_bool(0);
}
bool nat_b(uint64_t h) {  // no-argument native -> b
    vise::NativeCall c;
    return call(h, c) == VISE_OK && c.return_bool(0);
}
bool nat_v3(uint64_t h, float x, float y, float z) {  // (v3) -> b or void
    vise::NativeCall c;
    c.push_vec3({x, y, z});
    return call(h, c) == VISE_OK && c.return_bool(0);
}
bool scene_start(const vise::Vec3& at) {
    vise::NativeCall c;
    c.push_vec3(at);
    c.push_f32(60.0f);
    c.push_i32(0);
    return call(LOAD_SCENE_START_SPHERE, c) == VISE_OK && c.return_bool(0);
}
void set_focus(const vise::Vec3& at) {
    vise::NativeCall c;
    c.push_vec3(at);
    c.push_vec3({0.0f, 0.0f, 0.0f});
    call(SET_FOCUS_POS_AND_VEL, c);
}
bool just_pressed(uint32_t action) {
    vise::NativeCall c;
    c.push_i32(0);
    c.push_u32(action);
    return call(IS_CONTROL_JUST_PRESSED, c) == VISE_OK && c.return_bool(0);
}
bool pause_flags(bool& ok) {
    vise::NativeCall c;
    ok = call(GET_PAUSE_STATE_FLAGS, c) == VISE_OK;
    return ok && c.return_bool(0);
}

// ---- menu internals ----
void give_labels_back() {
    State& s = S();
    for (int i = 0; i < s.lent_n; ++i) {
        vise::NativeCall c;
        c.push_u32(s.lent[i]);
        const vise_status_t st = call(VISE_CLEAR_TEXT_LABEL, c);
        if (st != VISE_OK)
            logf("menu", VISE_LOG_WARN, "VISE::_CLEAR_TEXT_LABEL(0x%08X): %s: the label keeps our words until the game "
                                       "exits", s.lent[i], vise_status_name(st));
    }
    s.lent_n = 0;
}

void menu_dead(const char* why) {
    State& s = S();
    vise::NativeCall c;
    call(TASK_CLEAR_LIST_MENU_ITEMS, c);
    give_labels_back();
    s.menu_dead = true;
    s.open = false;
    controls::set_menu_passthrough(false);
    logf("menu", VISE_LOG_WARN, "%s: the skate menu is OFF for this session (VISE Menu > Skate rows still work)", why);
}

void set_highlight(int row0) {
    vise::NativeCall c;
    c.push_i32(row0);
    call(SET_LIST_MENU_HIGHLIGHT, c);
}

// 2026-12-09 board picker: the first list (main) or the board models (boards); `hl` = the row to highlight.
bool open_menu(bool skating, State::List which, int hl) {
    State& s = S();
    s.rows = 0;
    auto add = [&](const char* w, Pick a, int model) {
        if (s.rows >= kMaxRows) return;
        s.words[s.rows] = w;
        s.actions[s.rows] = a;
        s.row_model[s.rows] = model;
        ++s.rows;
    };
    if (which == State::List::main) {  // 2026-12-09: Board first, Teleport (sub-list) second, Start (on foot) last
        std::snprintf(s.board_row, sizeof(s.board_row), "Board: %s", board::model_display(board::model_selected()));
        add(s.board_row, Pick::board, -1);
        add(kRowTeleport, Pick::none, kOpenTeleports);
        if (ramps::enabled()) add(kRowRamps, Pick::none, kOpenRamps);  // 2026-12-09 ramps
        add(kRowMarkReview, Pick::none, kMarkReview);  // 2026-12-09 rail-editor
        if (!skating) add(kRowStart, Pick::toggle_skate, -1);  // LB + d-pad right also starts / stops
    } else if (which == State::List::teleport) {
        add(kRowPark, Pick::park, -1);
    } else if (which == State::List::ramps) {  // 2026-12-09 ramps
        std::snprintf(s.ramp_rows[0], sizeof(s.ramp_rows[0]), "Model: %s",
                      ramps::model_display(ramps::model_selected()));
        std::snprintf(s.ramp_rows[1], sizeof(s.ramp_rows[1]), "Clear all (%d placed)", ramps::placed_count());
        add(s.ramp_rows[0], Pick::none, kRampModel);
        add(kRowRampPlace, Pick::none, kRampPlace);
        add(kRowRampRotate, Pick::none, kRampRotate);
        add(kRowRampRemove, Pick::none, kRampRemove);
        add(s.ramp_rows[1], Pick::none, kRampClear);
    } else if (which == State::List::ramp_models) {  // 2026-12-09 ramps (ramps.cpp static_asserts <= 12 per category)
        // 2026-12-09 forge: the current model's palette category only (37 models; the editor browses them all)
        const int cat = std::max(ramps::model_category(ramps::model_selected()), 0);
        for (int i = 0, r = 0; i < ramps::model_count() && r < kMaxRows; ++i) {
            if (ramps::model_category(i) != cat) continue;
            std::snprintf(s.model_rows[r], sizeof(s.model_rows[r]), "%s%s", ramps::model_display(i),
                          i == ramps::model_selected() ? " (current)" : "");
            add(s.model_rows[r], Pick::none, i);
            ++r;
        }
    } else if (which == State::List::groups) {  // 2026-12-09 board picker: one row per sub-list
        const int n = std::min(board::group_count(), kMaxRows);
        for (int g = 0; g < n; ++g) {
            std::snprintf(s.model_rows[g], sizeof(s.model_rows[g]), "%s%s", board::group_name(g),
                          g == board::model_group(board::model_selected()) ? " (current)" : "");
            add(s.model_rows[g], Pick::board, g);
        }
    } else {  // the models of s.group (board.cpp static_asserts at most kMaxRows per group)
        for (int i = 0, r = 0; i < board::model_count() && r < kMaxRows; ++i) {
            if (board::model_group(i) != s.group) continue;
            std::snprintf(s.model_rows[r], sizeof(s.model_rows[r]), "%s%s", board::model_display(i),
                          i == board::model_selected() ? " (current)" : "");
            add(s.model_rows[r], Pick::board, i);
            ++r;
        }
    }
    s.list = which;
    s.skating_at_open = skating;
    hl = std::clamp(hl, 0, std::max(s.rows - 1, 0));
    s.lent_n = 0;
    // 1. lend one label per row our words (list_menu_helpers.luau order)
    size_t pool = 0;
    for (int i = 0; i < s.rows; ++i) {
        uint32_t label = 0;
        while (!label && pool < std::size(kLabelPool)) {
            const uint32_t cand = joaat(kLabelPool[pool++]);
            vise::NativeCall c;
            c.push_u32(cand);
            c.push_u64(reinterpret_cast<uint64_t>(s.words[i]));  // NUL-terminated, static
            const vise_status_t st = call(VISE_SET_TEXT_LABEL, c);
            if (st != VISE_OK) {
                char why[160];
                std::snprintf(why, sizeof(why), "VISE::_SET_TEXT_LABEL unavailable (%s)", vise_status_name(st));
                menu_dead(why);
                return false;
            }
            if (c.return_bool(0)) label = cand;
        }
        if (!label) {
            menu_dead("no label left in the pool for a row");
            return false;
        }
        s.lent[s.lent_n++] = label;
    }
    // 2. clear, 3. one localized text + insert per row
    {
        vise::NativeCall c;
        if (const vise_status_t st = call(TASK_CLEAR_LIST_MENU_ITEMS, c); st != VISE_OK) {
            char why[160];
            std::snprintf(why, sizeof(why), "_TASK_CLEAR_LIST_MENU_ITEMS: %s", vise_status_name(st));
            menu_dead(why);
            return false;
        }
    }
    for (int i = 0; i < s.rows; ++i) {
        vise::NativeCall t;
        t.push_i32(0);
        t.push_u32(s.lent[i]);
        t.push_u64(0);
        const vise_status_t st = call(CREATE_LOCALIZED_TEXT, t);
        const uint64_t text = t.return_u64(0);
        if (st != VISE_OK || !text) {
            char why[160];
            std::snprintf(why, sizeof(why), "row %d: _CREATE_LOCALIZED_TEXT(0, 0x%08X, 0) -> %s, text 0x%llX", i + 1,
                          s.lent[i], vise_status_name(st), static_cast<unsigned long long>(text));
            menu_dead(why);
            return false;
        }
        vise::NativeCall c;
        c.push_u64(text);
        c.push_bool(true);
        c.push_bool(true);  // enabled (not greyed)
        c.push_bool(true);
        c.push_i32(-1);
        if (const vise_status_t st2 = call(INSERT_LIST_MENU_ITEM, c); st2 != VISE_OK) {
            char why[160];
            std::snprintf(why, sizeof(why), "row %d: _INSERT_LIST_MENU_ITEM: %s", i + 1, vise_status_name(st2));
            menu_dead(why);
            return false;
        }
    }
    // 4. highlight, 5. open mid-screen (0, 0, 0 as the F7 demo; a world point can push rows off screen)
    set_highlight(hl);
    {
        vise::NativeCall c;
        c.push_vec3({0.0f, 0.0f, 0.0f});
        c.push_u64(0);  // packed 2 x f32 (0, 0)
        c.push_i32(0);
        if (const vise_status_t st = call(OPEN_LIST_MENU_AT_COORDS, c); st != VISE_OK) {
            char why[160];
            std::snprintf(why, sizeof(why), "_OPEN_LIST_MENU_AT_COORDS: %s", vise_status_name(st));
            menu_dead(why);
            return false;
        }
    }
    s.open = true;
    s.hl = hl;
    s.sync_in = kQuietAfterOpen;
    s.opened_at = GetTickCount64();
    bool ok = false;
    s.pause_base = pause_flags(ok);
    s.pause_ok = ok;
    controls::set_menu_passthrough(true);
    std::string rows;
    for (int i = 0; i < s.rows; ++i) {
        char one[96];
        std::snprintf(one, sizeof(one), "%s'%s' (0x%08X)", i ? " / " : "", s.words[i], s.lent[i]);
        rows += one;
    }
    logf("menu", VISE_LOG_INFO, "opened %s list (%s): %d rows %s on lent labels, row %d highlighted; pause flags at open "
                                "%d%s",
         which == State::List::main     ? "the skate"
         : which == State::List::groups ? "the board group"
         : which == State::List::teleport ? "the teleport"
         : which == State::List::ramps ? "the ramps"               // 2026-12-09 ramps
         : which == State::List::ramp_models ? "the ramp model"    // 2026-12-09 ramps
                                        : board::group_name(s.group),
         skating ? "skating" : "on foot", s.rows, rows.c_str(),
         hl + 1, s.pause_base ? 1 : 0, ok ? "" : " (_GET_PAUSE_STATE_FLAGS unavailable)");
    return true;
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    s.hint_on = num(ini_str(ini, L"marker_hint", L"1"), 1) != 0;
    s.menu_on = num(ini_str(ini, L"skate_menu", L"1"), 1) != 0;
    {
        const std::string v = ini_str(ini, L"park_pos", L"-951,135,2.8");
        float f[3] = {s.park[0], s.park[1], s.park[2]};
        int n = 0;
        const char* p = v.c_str();
        while (n < 3 && *p) {
            char* end = nullptr;
            const double d = std::strtod(p, &end);
            if (end == p) break;
            if (std::isfinite(d)) f[n] = static_cast<float>(d);
            ++n;
            p = end;
            while (*p == ',' || *p == ' ' || *p == '\t') ++p;
        }
        if (n == 3) std::memcpy(s.park, f, sizeof(f));
        else logf("park", VISE_LOG_WARN, "park_pos '%s' is not x,y,z: using (%.1f, %.1f, %.1f)", v.c_str(), s.park[0],
                  s.park[1], s.park[2]);
    }
    s.park_heading_deg = static_cast<float>(num(ini_str(ini, L"park_heading", L"0"), 0));
    s.park_wait_ms = static_cast<int>(std::clamp(num(ini_str(ini, L"park_wait_ms", L"10000"), 10000), 500.0, 30000.0));
    {
        const std::string v = ini_str(ini, L"place_bools", L"0,1,1");
        int i = 0;
        for (char ch : v)
            if (ch == '0' || ch == '1') {
                if (i < 3) s.place_b[i] = ch == '1';
                ++i;
            }
    }
    logf("menu", VISE_LOG_INFO, "settings: marker_hint=%d, skate_menu=%d (LB + d-pad right), park_pos=(%.1f, %.1f, %.2f) "
                                "park_heading=%.1f deg, park_wait_ms=%d",
         s.hint_on ? 1 : 0, s.menu_on ? 1 : 0, s.park[0], s.park[1], s.park[2], s.park_heading_deg, s.park_wait_ms);
}

// ---------------------------------------------------------------------------------------------------------------
// hint
// ---------------------------------------------------------------------------------------------------------------

void hint_clear(const char* why) {
    State& s = S();
    if (!s.hint_shown) return;
    s.hint_shown = false;
    vise::NativeCall c;
    c.push_i32(static_cast<int32_t>(kHudHintType));
    c.push_i32(s.hint_id);
    const vise_status_t st = call(CLEAR_MESSAGE_REQUEST, c);
    logf("hint", st == VISE_OK ? VISE_LOG_INFO : VISE_LOG_WARN, "cleared (%s): _CLEAR_MESSAGE_REQUEST(7, %d) -> %s", why,
         s.hint_id, vise_status_name(st));
    s.hint_id = 0;
}

void hint_tick(bool want) {
    State& s = S();
    if (!want) {
        s.hint_refused = false;
        hint_clear("LB released / not skating");
        return;
    }
    if (!s.hint_on || s.hint_dead || s.hint_shown || s.hint_refused) return;
    vise::NativeCall c;
    c.push_u64(reinterpret_cast<uint64_t>(kHintTitle));
    c.push_u64(reinterpret_cast<uint64_t>(kHintBody));
    c.push_f32(0.0f);  // 0 = until cleared (VISE writes 5000 s)
    c.push_u32(0);
    c.push_u32(0);
    c.push_u32(0);
    c.push_u32(0);
    const vise_status_t st = call(VISE_SHOW_HINT, c);
    if (st != VISE_OK) {
        s.hint_dead = true;
        logf("hint", VISE_LOG_WARN, "VISE::_SHOW_HINT -> %s: hint box off for this session (marker chords still work)",
             vise_status_name(st));
        return;
    }
    const int32_t id = c.return_i32(0);
    if (!id) {
        s.hint_refused = true;  // retried on the next LB press
        logf("hint", VISE_LOG_WARN, "VISE::_SHOW_HINT -> id 0 (the game turned the message down)");
        return;
    }
    s.hint_id = id;
    s.hint_shown = true;
    ++s.hint_shows;
    logf("hint", VISE_LOG_INFO, "shown #%u: id %d ('%s' / '%s')", s.hint_shows, id, kHintTitle, kHintBody);
}

// ---------------------------------------------------------------------------------------------------------------
// list menu
// ---------------------------------------------------------------------------------------------------------------

bool menu_open() { return S().open; }

void menu_request_toggle() { S().open_req = true; }

void menu_close(const char* why) {
    State& s = S();
    s.reopen_pending = false;  // 2026-12-09 board picker: a pending list switch is dropped too
    if (!s.open) return;
    vise::NativeCall c;
    const vise_status_t st = call(CLOSE_LIST_MENU, c);
    s.open = false;
    s.wait_release = true;
    s.sync_in = -1;
    give_labels_back();
    controls::set_menu_passthrough(false);
    logf("menu", st == VISE_OK ? VISE_LOG_INFO : VISE_LOG_WARN, "closed (%s) after %llu ms: _CLOSE_LIST_MENU -> %s", why,
         GetTickCount64() - s.opened_at, vise_status_name(st));
    if (st != VISE_OK) menu_dead("_CLOSE_LIST_MENU failed");
}

bool pad_blocked(const SvPad& pad) {
    State& s = S();
    if (s.open) return true;
    if (s.wait_release && pad.buttons == 0) {
        s.wait_release = false;
        logf("menu", VISE_LOG_INFO, "pad released: the skate runtime gets the pad again");
    }
    return s.wait_release;
}

Pick menu_tick(const SvPad& pad, bool can_open, bool skating) {
    State& s = S();
    const uint16_t b = pad.buttons, pb = s.prev_buttons;
    s.prev_buttons = b;
    // 2026-12-11 menu-cleanup: plugin_entry.cpp detects the skate menu chord (LB + d-pad) and asks here
    // only when the card can't be the menu (no overlay / pad_menu=0): this list is the fallback.
    const bool chord_edge = s.open_req;
    s.open_req = false;
    if (!s.open) {
        if (s.reopen_pending) {  // 2026-12-09 board picker: the list switch asked on the last tick (the player was
            s.reopen_pending = false;  // free then: can_open is only computed while a menu is up or on the chord)
            if (s.menu_on && !s.menu_dead) open_menu(skating, s.reopen, s.reopen_hl);
            return Pick::none;
        }
        if (!chord_edge) return Pick::none;
        if (!s.menu_on || s.menu_dead) {
            if (!s.refused_logged)
                logf("menu", VISE_LOG_INFO, "LB + d-pad right: skate menu %s", s.menu_dead ? "is off for this session" : "off (ini skate_menu=0)");
            s.refused_logged = true;
            return Pick::none;
        }
        if (!can_open) {
            logf("menu", VISE_LOG_INFO, "LB + d-pad right: not now (player not on foot / blocked)");
            return Pick::none;
        }
        hint_clear("menu opens");
        s.hold_lb = (b & kXLShoulder) != 0;  // 2026-12-11 (user): opened with LB held -> closes when LB is released
        open_menu(skating, State::List::main, 0);
        return Pick::none;
    }
    // open
    if (!can_open) {
        menu_close("player blocked (vehicle / dead / gone)");
        return Pick::none;
    }
    if (chord_edge) {
        menu_close("the chord again");
        return Pick::close;
    }
    if (s.hold_lb && !(b & kXLShoulder)) {
        menu_close("LB released");
        return Pick::close;
    }
    if ((b & kXStart) && !(pb & kXStart)) {
        menu_close("pause (Start pressed)");
        return Pick::close;
    }
    if (s.pause_ok) {
        bool ok = false;
        const bool p = pause_flags(ok);
        if (ok && p && !s.pause_base) {
            menu_close("pause state flags 0 -> 1");
            return Pick::close;
        }
        if (ok) s.pause_base = p;
    }
    if (just_pressed(kMenuUp)) {
        s.hl = (s.hl + s.rows - 1) % s.rows;  // the game wraps too
        s.sync_in = kQuietAfterPress;
        logf("menu", VISE_LOG_INFO, "up -> row %d '%s'", s.hl + 1, s.words[s.hl]);
    } else if (just_pressed(kMenuDown)) {
        s.hl = (s.hl + 1) % s.rows;
        s.sync_in = kQuietAfterPress;
        logf("menu", VISE_LOG_INFO, "down -> row %d '%s'", s.hl + 1, s.words[s.hl]);
    }
    if (just_pressed(kMenuAccept)) {
        const int row = s.hl;
        char why[128];
        if (s.list == State::List::main && s.actions[row] == Pick::board) {  // 2026-12-09 board picker
            std::snprintf(why, sizeof(why), "picked row %d '%s': board groups next tick", row + 1, s.words[row]);
            menu_close(why);
            s.reopen_pending = true;
            s.reopen = State::List::groups;
            s.reopen_hl = std::max(board::model_group(board::model_selected()), 0);
            return Pick::none;
        }
        if (s.list == State::List::main && s.row_model[row] == kOpenTeleports) {  // 2026-12-09 teleport sub-list
            std::snprintf(why, sizeof(why), "picked row %d '%s': teleport locations next tick", row + 1, s.words[row]);
            menu_close(why);
            s.reopen_pending = true;
            s.reopen = State::List::teleport;
            s.reopen_hl = 0;
            return Pick::none;
        }
        if (s.list == State::List::main && s.row_model[row] == kMarkReview) {  // 2026-12-09 rail-editor
            std::snprintf(why, sizeof(why), "picked row %d '%s': the aimed object goes to rails\\review.json and is marked solid", row + 1,
                          s.words[row]);
            menu_close(why);
            orails::request_mark();   // atomic; object_rails tick captures the camera ray hit
            aimmark::request_mark();  // 2026-12-09 dynobj: atomic; aim_mark tick marks the model as solid
            return Pick::none;
        }
        // ---- 2026-12-09 ramps: the Ramps row, its list (ops run in ramps::tick; the list reopens on the same row) and
        // the model list (a pick returns to the ramps list)
        if (s.list == State::List::main && s.row_model[row] == kOpenRamps) {
            std::snprintf(why, sizeof(why), "picked row %d '%s': ramps list next tick", row + 1, s.words[row]);
            menu_close(why);
            s.reopen_pending = true;
            s.reopen = State::List::ramps;
            s.reopen_hl = 1;  // Place in front of me
            return Pick::none;
        }
        if (s.list == State::List::ramps) {
            const int code = s.row_model[row];
            std::snprintf(why, sizeof(why), "ramps list: picked row %d '%s'", row + 1, s.words[row]);
            menu_close(why);
            s.reopen_pending = true;
            s.reopen = State::List::ramps;
            s.reopen_hl = row;
            if (code == kRampModel) {
                s.reopen = State::List::ramp_models;
                s.reopen_hl = ramps::model_selected();
            } else if (code == kRampPlace) {
                ramps::request(ramps::Op::place);
            } else if (code == kRampRotate) {
                ramps::request(ramps::Op::rotate);
            } else if (code == kRampRemove) {
                ramps::request(ramps::Op::remove);
            } else if (code == kRampClear) {
                ramps::request(ramps::Op::clear);
            }
            return Pick::none;
        }
        if (s.list == State::List::ramp_models) {
            const int m = s.row_model[row];
            std::snprintf(why, sizeof(why), "ramp models: picked row %d '%s' (model '%s')", row + 1, s.words[row],
                          ramps::model_id(m));
            menu_close(why);
            ramps::select_model(m);  // saved in ramps.json
            s.reopen_pending = true;
            s.reopen = State::List::ramps;
            s.reopen_hl = 1;  // Place in front of me
            return Pick::none;
        }
        // end 2026-12-09 ramps
        if (s.list == State::List::groups) {  // 2026-12-09 board picker: a group row opens its models next tick
            const int g = s.row_model[row];
            std::snprintf(why, sizeof(why), "picked group row %d '%s': its list next tick", row + 1, s.words[row]);
            menu_close(why);
            s.group = g;
            s.reopen_pending = true;
            s.reopen = State::List::boards;
            s.reopen_hl = 0;
            for (int i = 0, r = 0; i < board::model_count(); ++i) {  // highlight the current model when it is here
                if (board::model_group(i) != g) continue;
                if (i == board::model_selected()) s.reopen_hl = r;
                ++r;
            }
            return Pick::none;
        }
        if (s.list == State::List::boards) {
            const int m = s.row_model[row];
            std::snprintf(why, sizeof(why), "board list: picked row %d '%s' (model '%s')", row + 1, s.words[row],
                          board::model_id(m));
            menu_close(why);
            board::select_model(m, "skate menu");  // tick: saved, applied live
            return Pick::board;
        }
        std::snprintf(why, sizeof(why), "picked row %d '%s'", row + 1, s.words[row]);
        menu_close(why);
        return s.actions[row];
    }
    if (just_pressed(kMenuCancel)) {
        if (s.list == State::List::boards) {  // 2026-12-09 board picker: B goes back to the groups
            menu_close("B in a board list: back to the board groups next tick");
            s.reopen_pending = true;
            s.reopen = State::List::groups;
            s.reopen_hl = s.group;
            return Pick::none;
        }
        if (s.list == State::List::groups) {  // B in the groups goes back to the skate list
            menu_close("B in the board groups: back to the skate list next tick");
            s.reopen_pending = true;
            s.reopen = State::List::main;
            s.reopen_hl = 0;  // the Board row (first since 2026-12-09)
            return Pick::none;
        }
        if (s.list == State::List::ramps || s.list == State::List::ramp_models) {  // 2026-12-09 ramps: B goes back
            const bool models = s.list == State::List::ramp_models;
            menu_close(models ? "B in the ramp models: back to the ramps list next tick"
                              : "B in the ramps list: back to the skate list next tick");
            s.reopen_pending = true;
            s.reopen = models ? State::List::ramps : State::List::main;
            s.reopen_hl = models ? 0 : 2;  // the Model row / the Ramps row
            return Pick::none;
        }
        if (s.list == State::List::teleport) {  // 2026-12-09: B in the locations goes back to the skate list
            menu_close("B in the teleport list: back to the skate list next tick");
            s.reopen_pending = true;
            s.reopen = State::List::main;
            s.reopen_hl = 1;  // the Teleport row
            return Pick::none;
        }
        menu_close("B (GAME_MENU_CANCEL)");
        return Pick::close;
    }
    if (s.sync_in > 0 && --s.sync_in == 0) {
        s.sync_in = -1;
        set_highlight(s.hl);  // put the game back in step once the buttons are quiet
    }
    return Pick::none;
}

// ---------------------------------------------------------------------------------------------------------------
// skate park teleport
// ---------------------------------------------------------------------------------------------------------------

bool park_busy() { return S().pk != State::Park::idle; }

void park_begin(const vise::NativeHandle& ped, float origin_guess, const float* to, float to_heading_deg) {
    State& s = S();
    if (s.pk == State::Park::idle) {  // 2026-12-10: a saved teleport, else the park
        std::memcpy(s.tg, to ? to : s.park, sizeof(s.tg));
        s.tg_h = to ? to_heading_deg : s.park_heading_deg;
    }
    if (s.pk != State::Park::idle) {
        logf("park", VISE_LOG_INFO, "a teleport is already running");
        return;
    }
    if (!ped.valid()) {
        logf("park", VISE_LOG_WARN, "no player ped");
        return;
    }
    // The ped's normal origin height, measured here (0.94 m on Lucia, PORT.md section 10), else the guess.
    const vise::Vec3 at = coords(ped);
    float gz = NAN;
    const bool gok = std::isfinite(at.z) && ground(at.x, at.y, at.z + 1.0f, gz);
    const float h = gok ? at.z - gz : NAN;
    s.pk_origin = std::isfinite(h) && h > 0.3f && h < 2.0f ? h : origin_guess;
    logf("park", VISE_LOG_INFO, "start: from (%.2f, %.2f, %.2f) heading %.1f deg; ped origin above ground here %.2f m "
                                "(%s) -> using %.2f m",
         at.x, at.y, at.z, heading_deg(ped), h, gok ? "measured" : "probe failed", s.pk_origin);
    s.pk_ped = ped;
    // 2026-12-11 stuck on foot: the skate release runs in this same tick and may still read frozen; adopting it latched
    // the player frozen for good. Only the park editor freezes the player on purpose.
    s.pk_was_frozen = is_frozen(ped) && forge::active();
    // 2026-12-11 preload, as VISE Menu (trainer.cpp begin_ground_sweep_teleport): freeze where we are, focus + collision
    // request at the target, a 60 m load scene (stopped first if one runs; one retry); the move waits for it (park_tick)
    freeze(ped, true);
    const vise::Vec3 focus{s.tg[0], s.tg[1], std::max(s.tg[2], 50.0f)};
    set_focus(focus);
    nat_v3(REQUEST_COLLISION_AT_COORD, focus.x, focus.y, focus.z);
    if (nat_b(IS_LOAD_SCENE_ACTIVE)) nat_b(LOAD_SCENE_STOP);
    s.pk_scene = scene_start(focus);
    if (!s.pk_scene) {
        nat_b(LOAD_SCENE_STOP);
        s.pk_scene = scene_start(focus);
    }
    s.pk_scene_ready = !s.pk_scene;
    s.pk_ready_samples = 0;
    logf("park", VISE_LOG_INFO, "teleport: preload (%.1f, %.1f, %.2f) heading %.1f deg: frozen in place (was %d, now %d), "
                                "SET_FOCUS_POS_AND_VEL + REQUEST_COLLISION_AT_COORD at (%.1f, %.1f, %.1f), "
                                "LOAD_SCENE_START_SPHERE r60 -> %d; up to %d ms",
         s.tg[0], s.tg[1], s.tg[2], s.tg_h, s.pk_was_frozen ? 1 : 0, is_frozen(ped) ? 1 : 0, focus.x, focus.y, focus.z,
         s.pk_scene ? 1 : 0, s.park_wait_ms);
    s.pk = State::Park::loading;
    s.pk_t0 = GetTickCount64();
    s.pk_deadline = s.pk_t0 + static_cast<ULONGLONG>(s.park_wait_ms);
    s.pk_probes = 0;
    s.pk_ground = NAN;
}

namespace {
void park_release(const vise::NativeHandle& ped) {  // VISE Menu's finish_tp: load scene off, focus back, unfreeze
    State& s = S();
    if (s.pk_scene || nat_b(IS_LOAD_SCENE_ACTIVE)) nat_b(LOAD_SCENE_STOP);
    nat_b(CLEAR_FOCUS);
    if (ped.valid()) freeze(ped, s.pk_was_frozen);
    s.pk = State::Park::idle;
}
}  // namespace

bool park_tick(vise::Vec3* ground_out) {
    State& s = S();
    if (s.pk == State::Park::idle) return false;
    const ULONGLONG now = GetTickCount64();
    const vise::NativeHandle ped = player();
    if (ped.lo != s.pk_ped.lo || ped.hi != s.pk_ped.hi) {
        logf("park", VISE_LOG_WARN, "the player ped changed during the teleport: abandoned (old ped left frozen=%d)",
             s.pk_was_frozen ? 1 : 0);
        park_release(vise::NativeHandle{});
        return false;
    }
    if (s.pk == State::Park::settle) {  // VISE Menu: 0.15 s after the move, then release
        if (now - s.pk_placed_at < 150) return false;
        park_release(ped);
        const vise::Vec3 at = coords(ped);
        float gz = NAN;
        const bool gok = ground(at.x, at.y, at.z + 1.0f, gz);
        logf("park", VISE_LOG_INFO, "teleport: released (load scene stopped, CLEAR_FOCUS, frozen %d): ped (%.2f, %.2f, "
                                    "%.2f) heading %.1f deg; ground %.2f (%s): origin %.2f m above it; %.1f m from the "
                                    "target",
             is_frozen(ped) ? 1 : 0, at.x, at.y, at.z, heading_deg(ped), gz, gok ? "ok" : "probe failed", at.z - gz,
             std::hypot(at.x - s.tg[0], at.y - s.tg[1]));
        if (ground_out) *ground_out = {s.tg[0], s.tg[1], s.pk_ground};
        return true;
    }
    // loading (VISE Menu advance_teleport): the load scene up to 2.5 s, then ground + HAS_COLLISION_LOADED_AT_POS on 3
    // ticks in a row (>= 0.2 s in); the deadline places at the target z
    const ULONGLONG el = now - s.pk_t0;
    const bool timeout = now >= s.pk_deadline;
    float gz = NAN;
    bool hit = false;
    if (!timeout) {
        nat_v3(REQUEST_COLLISION_AT_COORD, s.tg[0], s.tg[1], 1000.0f);
        if (!s.pk_scene_ready) {
            const bool loaded = nat_b(IS_LOAD_SCENE_LOADED);
            if (!loaded && el < 2500) return false;
            s.pk_scene_ready = true;
            logf("park", VISE_LOG_INFO, "teleport: preload: load scene %s after %llu ms", loaded ? "loaded" : "NOT loaded "
                 "(2.5 s: going on)", el);
        }
        ++s.pk_probes;
        hit = ground(s.tg[0], s.tg[1], s.tg[2] + 50.0f, gz);
        if (!hit) return false;
        if (!nat_v3(HAS_COLLISION_LOADED_AT_POS, s.tg[0], s.tg[1], gz + s.pk_origin)) {
            s.pk_ready_samples = 0;
            return false;
        }
        if (++s.pk_ready_samples < 3 || el < 200) return false;
    }
    s.pk_ground = hit ? gz : s.tg[2];
    const float z = s.pk_ground + s.pk_origin;
    set_coords(ped, s.tg[0], s.tg[1], z);
    set_heading(ped, s.tg_h * 0.0174532925f);
    if (hit)
        logf("park", VISE_LOG_INFO, "teleport: preload loaded after %llu ms (%u probes, ground z %.2f, collision loaded 3 "
                                    "ticks); placed at (%.1f, %.1f, %.2f) = ground + %.2f",
             el, s.pk_probes, gz, s.tg[0], s.tg[1], z, s.pk_origin);
    else
        logf("park", VISE_LOG_WARN, "teleport: preload timeout after %llu ms (%u probes, no ground / collision): placed at "
                                    "the target z %.2f + %.2f = %.2f (may fall)",
             el, s.pk_probes, s.tg[2], s.pk_origin, z);
    s.pk = State::Park::settle;
    s.pk_placed_at = now;
    return false;
}

void shutdown() {
    State& s = S();
    if (s.open) logf("menu", VISE_LOG_WARN, "unload with the list menu open: natives can't run here; it stays until the game "
                                           "closes a list (labels keep our words until exit)");
    if (s.hint_shown) logf("hint", VISE_LOG_WARN, "unload with the hint up (id %d): natives can't run here", s.hint_id);
    if (s.pk != State::Park::idle) logf("park", VISE_LOG_WARN, "unload during a teleport: the ped may stay frozen");
}

}  // namespace skate_ui
