// vise-skate: the park editor (2026-12-09 forge). See forge.hpp and
// code/brain/world/skate/notes/2026-12-09-park-editor.md.
//
// Natives (hashes from profiles/natives.1.0.2.1.json; layouts as used elsewhere in this plugin / VISE):
//   camera: CREATE_CAMERA / SET_CAM_COORD / SET_CAM_ROT (radians, order 2) / SET_CAM_FOV / SET_CAM_ACTIVE /
//     RENDER_SCRIPT_CAMS / DESTROY_CAM / DOES_CAM_EXIST / IS_CAM_RENDERING as camera.cpp [scr, PORT.md section 3];
//     GET_GAMEPLAY_CAM_COORD / _ROT(2) (radians) and SET_FOCUS_POS_AND_VEL(v3, v3) / CLEAR_FOCUS() as VISE Menu's
//     freecam (plugins/vise-menu/src/trainer.cpp apply_freecam_tick);
//   aim: START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE + GET_SHAPE_TEST_RESULT as bake_tool.cpp cast();
//   ground: GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD as ramps.cpp;
//   player: FREEZE_ENTITY_POSITION(h, b), IS_ENTITY_FROZEN(h), SET_ENTITY_INVINCIBLE(h, b) [scr:
//     "SET_ENTITY_INVINCIBLE(SCRIPT._TAG_GET_PERSCHAR_PED(..), 1)"].

#include "forge.hpp"
#include "editor_mouse.hpp"

#include "controls.hpp"
#include "ramps.hpp"
#include "ramps_store.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>

namespace forge {
namespace {

namespace nh {
constexpr uint64_t CREATE_CAMERA = 0x15B993B9A8320786ull;            // u32 cam hash, b -> i32
constexpr uint64_t SET_CAM_COORD = 0x611B6219061182BEull;            // i32, v3, b
constexpr uint64_t SET_CAM_ROT = 0xF52878E69C20597Eull;              // i32, v3 radians, i32 order, b
constexpr uint64_t SET_CAM_FOV = 0x77262BD6D89991A6ull;              // i32, f32 degrees
constexpr uint64_t SET_CAM_ACTIVE = 0x9EC7FF3778D6A435ull;           // i32, b
constexpr uint64_t RENDER_SCRIPT_CAMS = 0x1B6BD1B0CCD7EE98ull;       // b, b, i32, b, b, i32
constexpr uint64_t DESTROY_CAM = 0x2802AEBAB1981F49ull;              // i32, b
constexpr uint64_t DOES_CAM_EXIST = 0x89B028FBEAC52BA8ull;           // i32 -> b
constexpr uint64_t IS_CAM_RENDERING = 0x3AC92C60BBEA0759ull;         // i32 -> b
constexpr uint64_t GET_GAMEPLAY_CAM_COORD = 0xF467A691A6ACDFDFull;   // -> v3
constexpr uint64_t GET_GAMEPLAY_CAM_ROT = 0xA7D6A859FDAD2D4Aull;     // i32 order -> v3 radians
constexpr uint64_t SET_FOCUS_POS_AND_VEL = 0x99BABF1DDA091077ull;    // v3, v3
constexpr uint64_t CLEAR_FOCUS = 0x1B6C104179335083ull;              // ()
constexpr uint64_t FREEZE_ENTITY_POSITION = 0x294E68AB82610485ull;   // h, b
constexpr uint64_t IS_ENTITY_FROZEN = 0xA848BFF0F7C2B682ull;         // h -> b
constexpr uint64_t SET_ENTITY_INVINCIBLE = 0x3BD903475A3C78C9ull;    // h, b
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;        // h -> b
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;        // h, b -> v3
constexpr uint64_t LOS_PROBE_SYNC = 0x5CE1AA79C886F927ull;           // v3, v3, i32 flags, h ignore, i32 options -> i32
constexpr uint64_t GET_SHAPE_TEST_RESULT = 0xAEF704E212175383ull;    // i32, ptr hit, ptr v3, ptr v3, ptr h, b -> i32
constexpr uint64_t GET_GROUND_Z_AND_NORMAL = 0x9CE61954D5D63565ull;  // v3, ptr f32, ptr v3 -> b
}  // namespace nh

constexpr uint32_t kCamDefaultScripted = 0x019286A9u;  // joaat("DEFAULT_SCRIPTED_CAMERA")
constexpr float kPi = 3.14159265358979f;

// XInput layout (SvPad)
constexpr uint16_t kUp = 0x0001, kDown = 0x0002, kLeft = 0x0004, kRight = 0x0008, kBack = 0x0020, kL3 = 0x0040,
                   kR3 = 0x0080, kLB = 0x0100, kRB = 0x0200, kA = 0x1000, kB = 0x2000, kX = 0x4000, kY = 0x8000;

constexpr float kGrids[] = {0.0f, 0.25f, 0.5f, 1.0f};
constexpr float kRotSteps[] = {5.0f, 15.0f, 45.0f, 90.0f};
constexpr int kSlots = 4;

struct alignas(16) Out16 {
    float v[4];
};
struct alignas(16) OutHandle {
    uint64_t q[2];
};

struct Cfg {
    bool on = true;               // forge
    float cam_speed = 10.0f;      // forge_cam_speed (m/s)
    float cam_fast = 4.0f;        // forge_cam_fast (L3 held: speed x this)
    float look_speed = 110.0f;    // forge_look_speed (deg/s at full stick)
    bool invert_y = false;        // forge_invert_y
    float fov = 60.0f;            // forge_fov (deg)
    float deadzone = 0.18f;       // forge_deadzone (stick fraction)
    float aim_range = 120.0f;     // forge_aim_range (m)
    int ray_flags = 19;           // forge_ray_flags (as orails_mark_flags)
    int ray_options = 4;          // forge_ray_options
    float pick_radius = 2.0f;     // forge_pick_radius (m around the aim hit, after the footprint test)
    float nudge_speed = 1.5f;     // forge_nudge_speed (m/s at full stick, held piece)
    float lift_speed = 1.0f;      // forge_lift_speed (m/s at full trigger, held piece)
    int grid = 0;                 // forge_grid (index: 0 off, 1 0.25 m, 2 0.5 m, 3 1 m)
    int rot_step = 1;             // forge_rot_step (index: 5 / 15 / 45 / 90 deg)
    bool snap_ground = true;      // forge_snap_ground
    bool grab_on_spawn = true;    // forge_grab_on_spawn
    bool freeze_player = true;    // forge_freeze_player
    bool invincible = true;       // forge_invincible
    int aim_alpha = 190;          // forge_aim_alpha (0..255, -1 = no highlight)
    int grab_alpha = 120;         // forge_grab_alpha
    int stop_wait_ms = 6000;      // forge_stop_wait_ms (entering while skating: wait this long for the stop)
    int resume_skate = 1;  // 2026-12-09 (user) forge_resume_skate: on exit start skating again; 1 = if it was skating
                           // when the editor opened, 2 = always, 0 = never
    int exit_hold_ms = 500;       // forge_exit_hold_ms (B held this long exits)
};

enum class Mode { off, wait_stop, on };

struct Grab {
    uint32_t id = 0;
    int model = -1;
    float original_scale = 1, scale = 1;
    float ox = 0, oy = 0, oz = 0, oh = 0;  // pose at pick-up (B puts it back)
    float off_x = 0, off_y = 0;            // plan centre - aim hit
    float z_off = 0;                       // origin z - surface under the centre (ground snap) / absolute delta
    float h = 0;
    float last_x = NAN, last_y = NAN, last_z = NAN, last_h = NAN;
    // 2026-12-09 forge2: tilt (radians) now / at pick-up / last sent
    float pt = 0, rl = 0, opt = 0, orl = 0, last_pt = 0, last_rl = 0;
};

// 2026-12-09 forge2: what LB / RB turn while a piece is held (L3 cycles; nothing held = always yaw)
enum RotAxis { kYaw = 0, kPitch = 1, kRoll = 2 };
const char* axis_name(int a) { return a == kPitch ? "pitch" : a == kRoll ? "roll" : "yaw"; }

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::atomic<bool> enter_req{false};
    Mode mode = Mode::off;
    ULONGLONG wait_until = 0;
    bool stop_asked = false;  // wait_stop: the host's stop request is sent once
    bool was_skating = false;  // 2026-12-09 (user): the editor stopped skating to open
    bool start_req = false;    // exit: the host starts skating again (wants_skate_start)
    // camera
    int32_t cam = -1;
    bool cam_render = false;
    float depth = 8;
    bool zooming=false, saveDown=false, keyboard=true, sony=false, fitDown=false;
    float viewRange=0, range=8;
    editor_mouse::Tools tools{};
    bool waitMove=false;
    POINT zoomMouse{};
    POINT mouse{};
    uint16_t click = 0;
    bool flying = false, toggle_down = false, marker_down=false;
    int scale_key = 0;
    uint64_t scale_next = 0;
    float cx = 0, cy = 0, cz = 0, pitch = 0, yaw = 0;  // radians (pitch x, yaw z)
    ULONGLONG next_check = 0;
    uint32_t cam_reasserts = 0;
    // player
    vise::NativeHandle ped{};
    bool was_frozen = false;
    uint32_t freeze_reasserts = 0;
    // pad
    uint16_t prev = 0, latched = 0;  // latched: buttons down at entry / after a menu close (ignored until released)
    bool pad_owned_after = false;    // after exit: keep the pad until every button is up
    ULONGLONG b_down_at = 0;         // B held since (exit needs a hold: a tap that closes VISE Menu must not exit)
    // palette
    int cat = 0;
    int item[16] = {};  // per category: row
    // aim
    bool have_hit = false;
    vise::Vec3 hit{}, hit_n{};
    vise::NativeHandle hit_ent{};
    uint32_t aimed = 0;
    // grab
    Grab g;
    int rot_axis = kYaw;  // 2026-12-09 forge2
    // menu (Back)
    bool menu = false;
    int menu_sel = 0;
    int slot = 1;
    bool clear_armed = false;
    // card text
    char flash[48] = {};
    ULONGLONG flash_until = 0;
    // stats
    uint32_t pendingPiece=0;
    ULONGLONG pendingSince=0;
    uint32_t spawned = 0, moved = 0, deleted = 0, sessions = 0;
    ULONGLONG t_enter = 0;
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[768];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] forge: ") + buf);
}
#define FLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define FLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

void flash(const char* fmt, ...) {
    State& s = S();
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(s.flash, sizeof(s.flash), fmt, ap);
    va_end(ap);
    s.flash_until = GetTickCount64() + 2000;
}

double ini_num(const std::wstring& ini, const wchar_t* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", key, L"", buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double v = std::wcstod(buf, &end);
    return end == buf || !std::isfinite(v) ? def : v;
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static uint32_t fails = 0;
        if (++fails <= 20) FLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        return false;
    }
    return true;
}
bool cam_bool(uint64_t hash, const char* what) {
    vise::NativeCall c;
    c.push_i32(S().cam);
    return nat(hash, c, what) && c.return_bool(0);
}
void ent_bool_set(uint64_t hash, const vise::NativeHandle& h, bool b, const char* what) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_bool(b);
    nat(hash, c, what);
}
bool ent_bool_get(uint64_t hash, const vise::NativeHandle& h, const char* what) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(hash, c, what) && c.return_bool(0);
}
bool finite3(const vise::Vec3& v) { return std::isfinite(v.x + v.y + v.z); }
float rad2deg(float r) { return r * 57.2957795f; }
float wrap(float a) {
    while (a > kPi) a -= 2 * kPi;
    while (a <= -kPi) a += 2 * kPi;
    return a;
}

bool ground_z(float x, float y, float z, float& gz) {
    Out16 zo{}, no{};
    zo.v[0] = NAN;
    vise::NativeCall c;
    c.push_vec3({x, y, z});
    c.push_u64(reinterpret_cast<uint64_t>(&zo));
    c.push_u64(reinterpret_cast<uint64_t>(&no));
    if (!nat(nh::GET_GROUND_Z_AND_NORMAL, c, "GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD")) return false;
    gz = zo.v[0];
    return c.return_bool(0) && std::isfinite(gz);
}

// 1 hit, 0 clear, -1 failed (bake_tool.cpp cast()).
int cast(const vise::Vec3& a, const vise::Vec3& b, const vise::NativeHandle& ignore, vise::Vec3& at, vise::Vec3& n,
         vise::NativeHandle& ent) {
    State& s = S();
    vise::NativeCall c;
    c.push_vec3(a);
    c.push_vec3(b);
    c.push_i32(s.cfg.ray_flags);
    c.push_handle(ignore);
    c.push_i32(s.cfg.ray_options);
    if (!nat(nh::LOS_PROBE_SYNC, c, "START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE")) return -1;
    const int32_t probe = c.return_i32(0);
    if (probe == 0) return -1;
    Out16 hit{}, co{}, no{};
    OutHandle eh{};
    vise::NativeCall r;
    r.push_i32(probe);
    r.push_u64(reinterpret_cast<uint64_t>(&hit));
    r.push_u64(reinterpret_cast<uint64_t>(&co));
    r.push_u64(reinterpret_cast<uint64_t>(&no));
    r.push_u64(reinterpret_cast<uint64_t>(&eh));
    r.push_bool(false);
    if (!nat(nh::GET_SHAPE_TEST_RESULT, r, "GET_SHAPE_TEST_RESULT") || r.return_i32(0) != 2) return -1;
    int32_t h = 0;
    std::memcpy(&h, hit.v, 4);
    if (h == 0) return 0;
    at = {co.v[0], co.v[1], co.v[2]};
    n = {no.v[0], no.v[1], no.v[2]};
    ent = vise::NativeHandle{eh.q[0], eh.q[1]};
    return finite3(at) && finite3(n) ? 1 : -1;
}

// ---- palette ----
int cat_count() { return std::min(ramps::category_count(), static_cast<int>(std::size(S().item))); }
int cat_models(int c, int* out, int cap) {
    int n = 0;
    for (int m = 0; m < ramps::model_count() && n < cap; ++m)
        if (ramps::model_category(m) == c) out[n++] = m;
    return n;
}
int selected_model() {
    State& s = S();
    int ms[64];
    const int n = cat_models(s.cat, ms, 64);
    if (n <= 0) return -1;
    return ms[std::clamp(s.item[s.cat], 0, n - 1)];
}

// ---- camera ----
void render(bool on) {
    vise::NativeCall r;  // render, ease, ease ms, p3 (scripts pass 1), p4, p5 (camera.cpp)
    r.push_bool(on);
    r.push_bool(false);
    r.push_i32(0);
    r.push_bool(true);
    r.push_bool(false);
    r.push_i32(0);
    nat(nh::RENDER_SCRIPT_CAMS, r, "RENDER_SCRIPT_CAMS");
}
void set_active(bool on) {
    vise::NativeCall a;
    a.push_i32(S().cam);
    a.push_bool(on);
    nat(nh::SET_CAM_ACTIVE, a, "SET_CAM_ACTIVE");
}
void cam_apply() {
    State& s = S();
    vise::NativeCall c;
    c.push_i32(s.cam);
    c.push_vec3({s.cx, s.cy, s.cz});
    c.push_bool(false);
    nat(nh::SET_CAM_COORD, c, "SET_CAM_COORD");
    vise::NativeCall r;
    r.push_i32(s.cam);
    r.push_vec3({s.pitch, 0.0f, s.yaw});
    r.push_i32(2);
    r.push_bool(false);
    nat(nh::SET_CAM_ROT, r, "SET_CAM_ROT");
    vise::NativeCall f;
    f.push_vec3({s.cx, s.cy, s.cz});
    f.push_vec3({0.0f, 0.0f, 0.0f});
    nat(nh::SET_FOCUS_POS_AND_VEL, f, "SET_FOCUS_POS_AND_VEL");
}
bool cam_create() {
    State& s = S();
    vise::NativeCall c;
    c.push_u32(kCamDefaultScripted);
    c.push_bool(true);
    if (!nat(nh::CREATE_CAMERA, c, "CREATE_CAMERA")) return false;
    s.cam = c.return_i32(0);
    if (s.cam < 0 || !cam_bool(nh::DOES_CAM_EXIST, "DOES_CAM_EXIST")) {
        FLOGW("CREATE_CAMERA(DEFAULT_SCRIPTED_CAMERA) -> %d, exists 0: no editor camera", s.cam);
        s.cam = -1;
        return false;
    }
    vise::NativeCall f;
    f.push_i32(s.cam);
    f.push_f32(std::clamp(s.cfg.fov, 20.0f, 120.0f));
    nat(nh::SET_CAM_FOV, f, "SET_CAM_FOV");
    cam_apply();
    set_active(true);
    render(true);
    s.cam_render = true;
    return true;
}
void cam_destroy() {
    State& s = S();
    render(false);
    if (s.cam >= 0 && cam_bool(nh::DOES_CAM_EXIST, "DOES_CAM_EXIST")) {
        set_active(false);
        vise::NativeCall d;
        d.push_i32(s.cam);
        d.push_bool(false);
        nat(nh::DESTROY_CAM, d, "DESTROY_CAM");
    }
    vise::NativeCall cf;
    nat(nh::CLEAR_FOCUS, cf, "CLEAR_FOCUS");
    s.cam = -1;
    s.cam_render = false;
}

// ---- enter / exit ----
void release_grab(bool cancel, const char* why);

bool enter(const TickIn& in) {
    State& s = S();
    if (!in.ped.valid() || !in.player_free) {
        FLOGW("enter refused: the player is not free (vehicle / cutscene / ragdoll / no ped)");
        return false;
    }
    vise::NativeCall cc, cr;
    vise::Vec3 pos{NAN, NAN, NAN}, rot{NAN, NAN, NAN};
    if (nat(nh::GET_GAMEPLAY_CAM_COORD, cc, "GET_GAMEPLAY_CAM_COORD")) pos = cc.return_vec3(0);
    cr.push_i32(2);
    if (nat(nh::GET_GAMEPLAY_CAM_ROT, cr, "GET_GAMEPLAY_CAM_ROT")) rot = cr.return_vec3(0);
    if (!finite3(pos) || !finite3(rot)) {
        FLOGW("enter refused: gameplay camera pose not readable");
        return false;
    }
    s.cx = pos.x, s.cy = pos.y, s.cz = pos.z;
    s.pitch = std::clamp(rot.x, -1.52f, 1.52f);
    s.yaw = wrap(rot.z);
    if (!cam_create()) return false;
    s.ped = in.ped;
    s.was_frozen = ent_bool_get(nh::IS_ENTITY_FROZEN, s.ped, "IS_ENTITY_FROZEN");
    if (s.cfg.freeze_player) ent_bool_set(nh::FREEZE_ENTITY_POSITION, s.ped, true, "FREEZE_ENTITY_POSITION");
    if (s.cfg.invincible) ent_bool_set(nh::SET_ENTITY_INVINCIBLE, s.ped, true, "SET_ENTITY_INVINCIBLE");
    const bool fz = ent_bool_get(nh::IS_ENTITY_FROZEN, s.ped, "IS_ENTITY_FROZEN");
    s.mode = Mode::on;
    s.keyboard=!in.pad.connected; s.tools={};s.range=8;s.waitMove=false; s.viewRange=s.cfg.aim_range; s.depth=8; s.fitDown=false; s.zooming=s.flying=false; s.saveDown=false;
    s.latched = in.pad.buttons;  // the press that opened it (A on the card, LB) is ignored until released
    s.prev = in.pad.buttons;
    s.menu = false;
    s.aimed = 0;
    s.g = Grab{};
    s.b_down_at = 0;
    s.t_enter = GetTickCount64();
    s.next_check = s.t_enter + 500;
    ++s.sessions;
    // palette starts on the quick-place model's category / row
    const int sel = ramps::model_selected();
    const int c = ramps::model_category(sel);
    if (c >= 0 && c < cat_count()) {
        s.cat = c;
        int ms[64];
        const int n = cat_models(c, ms, 64);
        for (int i = 0; i < n; ++i)
            if (ms[i] == sel) s.item[c] = i;
    }
    ramps::set_stream_center(true, s.cx, s.cy);
    FLOGI("entered (#%u): camera %d at (%.2f, %.2f, %.2f) pitch %.1f yaw %.1f deg, fov %.0f; player %016llX:%016llX "
          "frozen %d -> %d (was %d), invincible %s; %d placed; palette '%s' / '%s'",
          s.sessions, s.cam, s.cx, s.cy, s.cz, rad2deg(s.pitch), rad2deg(s.yaw), s.cfg.fov,
          static_cast<unsigned long long>(s.ped.hi), static_cast<unsigned long long>(s.ped.lo),
          s.cfg.freeze_player ? 1 : 0, fz ? 1 : 0, s.was_frozen ? 1 : 0, s.cfg.invincible ? "on" : "untouched",
          ramps::placed_count(), ramps::category_name(s.cat), ramps::model_display(selected_model()));
    flash("Park editor");
    return true;
}

void exit_editor(const char* why) {
    State& s = S();
    if (s.mode != Mode::on) {
        s.mode = Mode::off;
        return;
    }
    if (s.g.id) release_grab(true, "editor exit");
    if (s.aimed) ramps::set_alpha(s.aimed, -1);
    s.aimed = 0;
    cam_destroy();
    bool fz = false;
    if (s.ped.valid() && ent_bool_get(nh::DOES_ENTITY_EXIST, s.ped, "DOES_ENTITY_EXIST")) {
        if (s.cfg.freeze_player) ent_bool_set(nh::FREEZE_ENTITY_POSITION, s.ped, s.was_frozen, "FREEZE_ENTITY_POSITION");
        if (s.cfg.invincible) ent_bool_set(nh::SET_ENTITY_INVINCIBLE, s.ped, false, "SET_ENTITY_INVINCIBLE");
        fz = ent_bool_get(nh::IS_ENTITY_FROZEN, s.ped, "IS_ENTITY_FROZEN");
    }
    ramps::set_stream_center(false, 0, 0);
    s.mode = Mode::off;
    s.pad_owned_after = true;
    // 2026-12-09 (user): back on the board, standing, instead of on foot (not when skating itself closed the editor)
    if (std::strcmp(why, "skating started") != 0 &&
        (s.cfg.resume_skate == 2 || (s.cfg.resume_skate == 1 && s.was_skating))) {
        s.start_req = true;
        FLOGI("exit: skating again (forge_resume_skate=%d, was skating %d)", s.cfg.resume_skate, s.was_skating ? 1 : 0);
    }
    FLOGI("exited (%s) after %llu s: gameplay camera back (RENDER_SCRIPT_CAMS 0, DESTROY_CAM, CLEAR_FOCUS); player "
          "frozen %d (restored to %d)%s; %u spawned, %u moved, %u deleted this run; %d placed",
          why, (GetTickCount64() - s.t_enter) / 1000, fz ? 1 : 0, s.was_frozen ? 1 : 0,
          fz != s.was_frozen ? " MISMATCH (the elected script program changed? FREEZE binds to the caller)" : "",
          s.spawned, s.moved, s.deleted, ramps::placed_count());
    s.pendingPiece=0;
    s.spawned = s.moved = s.deleted = 0;
}

// ---- grab ----
float rot_step_rad() { return kRotSteps[std::clamp(S().cfg.rot_step, 0, 3)] * kPi / 180.0f; }
float grid_m() { return kGrids[std::clamp(S().cfg.grid, 0, 3)]; }

// Plan centre of model m at origin (x, y) heading h, and back.
void centre_of(int m, float x, float y, float h, float& wx, float& wy, float scale) {
    float lo[3], hi[3], ax[2], ay[2];
    ramps::model_box(m, lo, hi);
    ramps_store::axes_xy(h, ax, ay);
    const float cx = (lo[0] + hi[0]) * (scale*.5f), cy = (lo[1] + hi[1]) * (scale*.5f);
    wx = x + ax[0] * cx + ay[0] * cy;
    wy = y + ax[1] * cx + ay[1] * cy;
}
void origin_for_centre(int m, float wx, float wy, float h, float& x, float& y, float scale = 1) {
    float lo[3], hi[3], ax[2], ay[2];
    ramps::model_box(m, lo, hi);
    ramps_store::axes_xy(h, ax, ay);
    const float cx = (lo[0] + hi[0]) * (scale*.5f), cy = (lo[1] + hi[1]) * (scale*.5f);
    x = wx - (ax[0] * cx + ay[0] * cy);
    y = wy - (ax[1] * cx + ay[1] * cy);
}

void begin_grab(uint32_t id, const char* why) {
    State& s = S();
    ramps::Info pi;
    if (!ramps::info(id, pi)) return;
    if (s.aimed && s.aimed != id) ramps::set_alpha(s.aimed, -1);
    s.aimed = 0;
    Grab& g = s.g;
    g = Grab{};
    g.id = id;
    g.model = pi.model;
    g.original_scale = g.scale = pi.scale;
    g.ox = pi.x, g.oy = pi.y, g.oz = pi.z, g.oh = pi.h;
    g.h = pi.h;
    g.pt = g.opt = g.last_pt = pi.pitch;  // 2026-12-09 forge2
    g.rl = g.orl = g.last_rl = pi.roll;
    g.off_x=g.off_y=0;
    g.z_off=ramps::model_z_lift(pi.model);
    ramps::set_held(id, true);
    ramps::set_alpha(id, pi.scale>2.f?-1:s.cfg.grab_alpha);
    FLOGI("grab #%u '%s' (%s): origin (%.2f, %.2f, %.2f) heading %.1f deg, entity %s %016llX:%016llX; offset from the "
          "aim (%.2f, %.2f), height above the surface %.2f m",
          id, ramps::model_id(pi.model), why, pi.x, pi.y, pi.z, rad2deg(pi.h), pi.live ? "live" : "not created yet",
          static_cast<unsigned long long>(pi.ent.hi), static_cast<unsigned long long>(pi.ent.lo), g.off_x, g.off_y,
          g.z_off);
    flash("Grabbed: %.30s", ramps::model_display(pi.model));
}

void release_grab(bool cancel, const char* why) {
    State& s = S();
    Grab& g = s.g;
    if (!g.id) return;
    const uint32_t id = g.id;
    if (cancel) {
        ramps::move(id, g.ox, g.oy, g.oz, g.oh);
        ramps::set_scale(id, g.original_scale);
        if (g.pt != g.opt || g.rl != g.orl) ramps::set_tilt(id, g.opt, g.orl);  // 2026-12-09 forge2
    }
    ramps::set_alpha(id, -1);
    ramps::set_held(id, false);  // frame read back next tick, collision set changes -> host world push; saved
    ramps::Info pi;
    if (ramps::info(id, pi)) {
        if (!cancel) ++s.moved;
        FLOGI("%s #%u '%s' (%s): origin (%.2f, %.2f, %.2f) heading %.1f deg (picked up at (%.2f, %.2f, %.2f) %.1f deg); "
              "entity %s; collision re-sent to Skate after the readback",
              cancel ? "put back" : "release", id, ramps::model_id(pi.model), why, pi.x, pi.y, pi.z, rad2deg(pi.h), g.ox,
              g.oy, g.oz, rad2deg(g.oh), pi.live ? "live" : "not created yet");
        flash("%s: %.30s", cancel ? "Put back" : "Placed", ramps::model_display(pi.model));
    }
    g = Grab{};
}

// Each tick while held: the piece follows the aim (+ the nudged offset), snapped.
void grab_tick(float nx, float ny, float lift, float dt) {
    State& s = S();
    Grab& g = s.g;
    ramps::Info pi;
    if (!ramps::info(g.id, pi)) {
        FLOGW("held #%u is gone (removed elsewhere)", g.id);
        g = Grab{};
        return;
    }
    if (g.pt != g.last_pt || g.rl != g.last_rl) {  // 2026-12-09 forge2: LB / RB on pitch / roll
        g.last_pt = g.pt, g.last_rl = g.rl;
        ramps::set_tilt(g.id, g.pt, g.rl);
    }
    // nudge in the camera's yaw frame
    const float fx = -std::sin(s.yaw), fy = std::cos(s.yaw), rx = std::cos(s.yaw), ry = std::sin(s.yaw);
    g.off_x += (rx * nx + fx * ny) * s.cfg.nudge_speed * dt;
    g.off_y += (ry * nx + fy * ny) * s.cfg.nudge_speed * dt;
    g.z_off += lift * s.cfg.lift_speed * dt;
    if (!s.have_hit) return;  // aim on the sky: the piece stays
    float wx = s.hit.x + g.off_x, wy = s.hit.y + g.off_y;
    const float gs = grid_m();
    if (gs > 0) wx = std::round(wx / gs) * gs, wy = std::round(wy / gs) * gs;
    float x, y;
    origin_for_centre(g.model, wx, wy, g.h, x, y, g.scale);
    float z = s.hit.z + g.z_off;
    if (!s.cfg.snap_ground && gs > 0) z = std::round(z/gs)*gs;
    if (std::fabs(x - g.last_x) < 0.002f && std::fabs(y - g.last_y) < 0.002f && std::fabs(z - g.last_z) < 0.002f &&
        std::fabs(g.h - g.last_h) < 0.001f)
        return;
    g.last_x = x, g.last_y = y, g.last_z = z, g.last_h = g.h;
    ramps::move(g.id, x, y, z, g.h);
}

// ---- actions ----
void spawn_selected(const char* why) {
    State& s = S();
    const int m = selected_model();
    if (m < 0 || !s.have_hit) {
        flash(s.have_hit ? "No model" : "Aim at the ground");
        FLOGI("spawn: %s", s.have_hit ? "no model in this category" : "nothing aimed (sky / too far)");
        return;
    }
    int axis, sign;
    ramps::model_fwd(m, axis, sign);
    // the model's forward axis along the camera's facing (ramps: you ride up them looking that way)
    const float h = ramps_store::heading_for(axis, sign, s.yaw);
    float wx = s.hit.x, wy = s.hit.y;
    const float gs = grid_m();
    if (gs > 0) wx = std::round(wx / gs) * gs, wy = std::round(wy / gs) * gs;
    float x, y;
    origin_for_centre(m, wx, wy, h, x, y);
    float z=s.hit.z;
    const char* zsrc="aim hit";
    z += ramps::model_z_lift(m);
    if (!s.cfg.snap_ground && gs > 0) z = std::round(z/gs)*gs;
    const uint32_t id = ramps::add(m, x, y, z, h, why);
    if (!id) {
        flash("Can't place (limit?)");
        return;
    }
    ++s.spawned;
    ramps::select_model(m);  // the quick-place model follows the editor (saved)
    FLOGI("spawn #%u '%s' at the aim (%.2f, %.2f, %.2f) normal z %.2f -> origin (%.2f, %.2f, %.2f) (%s, z_lift %.2f) "
          "heading %.1f deg (camera yaw %.1f), grid %.2f m",
          id, ramps::model_id(m), s.hit.x, s.hit.y, s.hit.z, s.hit_n.z, x, y, z, zsrc, ramps::model_z_lift(m),
          rad2deg(h), rad2deg(s.yaw), gs);
    s.pendingPiece=id;
    s.pendingSince=GetTickCount64();
    flash("Loading #%u  %.22s",id,ramps::model_display(m));

}

void stamp_copy() {
    State& s = S();
    ramps::Info pi;
    if (!s.g.id || !ramps::info(s.g.id, pi)) return;
    const uint32_t id = ramps::add(pi.model, pi.x, pi.y, pi.z, pi.h, "editor stamp");
    if (id && (pi.pitch != 0.0f || pi.roll != 0.0f)) ramps::set_tilt(id, pi.pitch, pi.roll);  // 2026-12-09 forge2
    if (id) {
        ramps::set_scale(id, pi.scale);
        ++s.spawned;
        FLOGI("stamp: copy #%u of #%u '%s' at (%.2f, %.2f, %.2f) heading %.1f deg", id, s.g.id, ramps::model_id(pi.model),
              pi.x, pi.y, pi.z, rad2deg(pi.h));
        s.pendingPiece=id;
        s.pendingSince=GetTickCount64();
        flash("Loading copy #%u",id);
    }
}

void rotate_aimed(int dir) {
    State& s = S();
    const float step = rot_step_rad();
    if (s.g.id) {  // 2026-12-09 forge2: the axis L3 picked (yaw / pitch / roll), snapped to the step
        float& a = s.rot_axis == kPitch ? s.g.pt : s.rot_axis == kRoll ? s.g.rl : s.g.h;
        a = wrap(std::round((a + dir * step) / step) * step);
        if (s.rot_axis == kYaw) s.g.last_h = NAN;
        flash("%s %+.0f deg", axis_name(s.rot_axis), rad2deg(a));
        return;
    }
    ramps::Info pi;
    if (!s.aimed || !ramps::info(s.aimed, pi)) return;
    float lo[3], hi[3];
    ramps::model_box(pi.model, lo, hi);
    float x = pi.x, y = pi.y, h = pi.h;
    const float target = wrap(std::round((h + dir * step) / step) * step);
    ramps_store::rotate_about_centre(lo, hi, x, y, h, wrap(target - h));
    ramps::move(s.aimed, x, y, pi.z, h);
    ++s.moved;
    FLOGI("rotate #%u '%s' by %+.0f deg -> heading %.1f deg (about its centre)", s.aimed, ramps::model_id(pi.model),
          dir * rad2deg(step), rad2deg(h));
}

void delete_target() {
    State& s = S();
    const uint32_t id = s.g.id ? s.g.id : s.aimed;
    if (!id) {
        flash("Nothing aimed");
        return;
    }
    ramps::Info pi;
    ramps::info(id, pi);
    if (s.g.id) {
        ramps::set_held(id, false);
        s.g = Grab{};
    }
    s.aimed = 0;
    if (ramps::remove(id, "editor delete")) {
        ++s.deleted;
        flash("Deleted: %.30s", ramps::model_display(pi.model));
    }
}

// ---- Back menu ----
enum MenuRow { kMSnap = 0, kMGrid, kMRot, kMSlot, kMSave, kMLoad, kMClear, kMExit, kMRows };

void menu_text(int row, char* out, size_t n) {
    State& s = S();
    switch (row) {
        case kMSnap: std::snprintf(out, n, "Snap to ground: %s", s.cfg.snap_ground ? "on" : "off"); break;
        case kMGrid:
            if (grid_m() > 0) std::snprintf(out, n, "Grid: %.2f m", grid_m());
            else std::snprintf(out, n, "Grid: off");
            break;
        case kMRot: std::snprintf(out, n, "Rotate step: %.0f deg", kRotSteps[std::clamp(s.cfg.rot_step, 0, 3)]); break;
        case kMSlot: std::snprintf(out, n, "Layout slot: %d%s", s.slot, ramps::layout_exists(s.slot) ? " (saved)" : " (empty)"); break;
        case kMSave: std::snprintf(out, n, "Save layout to slot %d", s.slot); break;
        case kMLoad: std::snprintf(out, n, "Load layout slot %d", s.slot); break;
        case kMClear:
            std::snprintf(out, n, "%s", s.clear_armed ? "Clear all: press A again" : "Clear all pieces");
            break;
        case kMExit: std::snprintf(out, n, "Exit editor"); break;
        default: out[0] = 0;
    }
}

void menu_activate(int row) {
    State& s = S();
    if (row != kMClear) s.clear_armed = false;
    switch (row) {
        case kMSnap: if(s.cfg.snap_ground && s.have_hit)s.depth=s.range;
            s.cfg.snap_ground = !s.cfg.snap_ground; break;
        case kMGrid: s.cfg.grid = (s.cfg.grid + 1) % 4; break;
        case kMRot: s.cfg.rot_step = (s.cfg.rot_step + 1) % 4; break;
        case kMSlot: s.slot = s.slot % kSlots + 1; break;
        case kMSave:
            flash(ramps::layout_save(s.slot) ? "Saved to slot %d" : "Save to slot %d FAILED", s.slot);
            break;
        case kMLoad:
            if (s.g.id) release_grab(true, "layout load");
            if (s.aimed) ramps::set_alpha(s.aimed, -1), s.aimed = 0;
            flash(ramps::layout_load(s.slot) ? "Loaded slot %d" : "Slot %d: nothing saved", s.slot);
            break;
        case kMClear:
            if (!s.clear_armed) {
                s.clear_armed = true;
                break;
            }
            s.clear_armed = false;
            if (s.g.id) release_grab(true, "clear all");
            s.aimed = 0;
            ramps::clear_all("editor menu");
            flash("Cleared");
            break;
        case kMExit: exit_editor("menu"); return;
        default: break;
    }
    char t[48];
    menu_text(row, t, sizeof(t));
    FLOGI("menu: %s", t);
}

float stick(int16_t v, float dz) {
    float f = std::clamp(static_cast<float>(v) / 32767.0f, -1.0f, 1.0f);
    const float a = std::fabs(f);
    if (a < dz) return 0.0f;
    f = (a - dz) / (1.0f - dz) * (f < 0 ? -1.0f : 1.0f);
    return f * std::fabs(f);  // finer control near the centre
}

void run(const TickIn& in) {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    const float dt = std::clamp(in.dt, 0.0f, 0.1f);
    controls::suppress();  // every GTA action off this frame (pause / frontend kept: controls.cpp)
    // re-assert what binds to the calling script (CLAUDE.md rule 4): the camera and the freeze
    if (now >= s.next_check) {
        s.next_check = now + 500;
        if (s.cam < 0 || !cam_bool(nh::DOES_CAM_EXIST, "DOES_CAM_EXIST")) {
            ++s.cam_reasserts;
            FLOGW("editor camera gone (script program changed?): re-creating (#%u)", s.cam_reasserts);
            if (!cam_create()) {
                exit_editor("camera lost");
                return;
            }
        } else if (!cam_bool(nh::IS_CAM_RENDERING, "IS_CAM_RENDERING")) {
            ++s.cam_reasserts;
            if (s.cam_reasserts <= 5) FLOGW("editor camera %d not rendering: SET_CAM_ACTIVE + RENDER_SCRIPT_CAMS again", s.cam);
            set_active(true);
            render(true);
        }
        if (s.cfg.freeze_player && s.ped.valid() && !ent_bool_get(nh::IS_ENTITY_FROZEN, s.ped, "IS_ENTITY_FROZEN")) {
            if (++s.freeze_reasserts <= 5) FLOGW("player not frozen any more: FREEZE_ENTITY_POSITION again");
            ent_bool_set(nh::FREEZE_ENTITY_POSITION, s.ped, true, "FREEZE_ENTITY_POSITION");
        }
    }
    if(s.pendingPiece){
        ramps::Info item{};
        if(!ramps::info(s.pendingPiece,item))s.pendingPiece=0;
        else if(item.live){
            flash("Placed #%u   %.22s",item.id,ramps::model_display(item.model));
            s.pendingPiece=0;
        }else if(item.failed){
            flash("#%u failed to load - check log",item.id);
            s.pendingPiece=0;
        }else if(now-s.pendingSince>2000 && now>=s.flash_until){
            flash("#%u still loading",item.id);
        }
    }
    // pad: edges; buttons down at entry / menu switch stay ignored until released
    const SvPad& p = in.pad;
    DWORD owner = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &owner);
    const bool focused = owner == GetCurrentProcessId();
    auto key = [&](int vk){ return focused && (GetAsyncKeyState(vk) & 0x8000); };
    uint16_t b=static_cast<uint16_t>(s.tools.update(p.buttons,p.left_trigger,p.right_trigger,
        focused && p.connected && !s.menu && !(s.latched&kR3)));
    const auto& tool=s.tools;
    s.sony=in.sony;
    if (p.buttons || p.left_trigger>25 || p.right_trigger>25 || std::abs(int(p.left_x))>9000 ||
        std::abs(int(p.left_y))>9000 || std::abs(int(p.right_x))>9000 || std::abs(int(p.right_y))>9000) s.keyboard=false;
    const bool fly = !s.menu && (key(VK_RBUTTON) || key(VK_MENU));
    const bool saving=key(VK_CONTROL)&&key('S');
    if(s.flying && !fly)s.waitMove=true;
    if(!key('W')&&!key('A')&&!key('S')&&!key('D')&&!key('E')&&!key('Q'))s.waitMove=false;
    if(saving && !s.saveDown && !s.menu)menu_activate(kMSave);
    s.saveDown=saving;
    if(!fly && !s.waitMove && (!s.g.id || s.menu) && !saving){
        if(key('W'))b|=kUp;
        if(key('S'))b|=kDown;
        if(key('A'))b|=kLeft;
        if(key('D'))b|=kRight;
    }
    if (key(VK_UP)) b |= kUp;
    if (key(VK_DOWN)) b |= kDown;
    if (key(VK_LEFT)) b |= kLeft;
    if (key(VK_RIGHT)) b |= kRight;
    if (key(VK_TAB)) b |= kBack;
    if (key(VK_ESCAPE)||key(VK_BACK)) b |= kB;
    if (key(VK_RETURN) || key(VK_INSERT)) b |= kA;
    if (key(VK_SPACE)) b|=kA;
    if(s.menu && key(VK_LBUTTON))b|=kA;
    if(s.menu)s.zooming=false;
    if (!s.menu) {
        // Pull the camera back along the placement ray. Keep the free-placement
        // target in world space instead of carrying it backwards with the view.
        if(((key('V') && !s.fitDown) || tool.fit) && s.g.id && s.have_hit){
            float lo[3],hi[3];ramps::model_box(s.g.model,lo,hi);
            const float size=s.g.scale*std::hypot(hi[0]-lo[0],hi[1]-lo[1],hi[2]-lo[2]);
            const float distance=std::min(5000.f,std::max(3.f,.65f*size/std::sin(s.cfg.fov*kPi/360.f)));
            const float d=distance*std::cos(s.pitch);
            s.cx=s.hit.x+d*std::sin(s.yaw);s.cy=s.hit.y-d*std::cos(s.yaw);
            s.cz=s.hit.z-distance*std::sin(s.pitch);
            if(!s.cfg.snap_ground)s.depth=distance;
            s.viewRange=std::max(s.cfg.aim_range,distance*1.5f);
            s.range=distance;
            if(!tool.fit)s.keyboard=true;
            flash("View distance %.0f m",distance);
        }
        s.fitDown=key('V');
        // Latch the click action until release even if Shift is released first.
        if (!key(VK_LBUTTON)) s.click = 0;
        else if (!fly) {
            if (!s.click) s.click = key(VK_SHIFT) ? kA : kX;
            b |= s.click;
        }
        if (key(VK_DELETE)||key('X')) b |= kY;
        if(key('H'))b|=kX;
        if(key('I') || key('J') || key('K') || key('L')){
            s.keyboard=true;
            s.yaw=wrap(s.yaw+dt*1.7f*(key('J')-key('L')));
            s.pitch+=dt*1.4f*(key('I')-key('K'));
        }
        float zoom=dt*1.6f*(key('B')-key('N'))-.13f*editor_mouse::frame.wheel;
        POINT cursor{};
        if(!fly && key(VK_MBUTTON)){
            if(!GetCursorPos(&cursor))cursor=s.zoomMouse;
            if(s.zooming)zoom+=.006f*editor_mouse::axis(editor_mouse::frame.y,float(cursor.y-s.zoomMouse.y));
            RECT bounds{};
            if(!editor_mouse::frame.relative && GetWindowRect(GetForegroundWindow(),&bounds) &&
               (cursor.y<=bounds.top+3 || cursor.y>=bounds.bottom-4)){
                int mid=(bounds.top+bounds.bottom)/2;
                if(SetCursorPos(cursor.x,mid))cursor.y=mid;
            }
            s.zoomMouse=cursor;s.zooming=true;
        } else s.zooming=false;
        if(zoom || tool.zoom || key('0')){
            // Move along the optical axis. Keep the free placement point stationary.
            const float old=s.cfg.snap_ground?s.range:s.depth;
            const float distance=key('0')?8.f:editor_mouse::dolly(old,zoom+dt*1.6f*tool.zoom);
            const float delta=distance-old;
            s.cx+=std::sin(s.yaw)*std::cos(s.pitch)*delta;
            s.cy-=std::cos(s.yaw)*std::cos(s.pitch)*delta;
            s.cz-=std::sin(s.pitch)*delta;
            s.range=distance;
            if(!s.cfg.snap_ground)s.depth=distance;
            s.viewRange=std::max(s.cfg.aim_range,distance*1.6f);
            flash("Camera %.1f m",distance);
        }
        if (key('G')) b |= kR3;
        if (key('R')) b |= kL3;
        if (key('Z')) b |= kLB;
        if (key('C')) b |= kRB;
        if (tool.snap || (key('F') && !s.toggle_down)) {
            menu_activate(kMSnap);
            flash(s.cfg.snap_ground ? "Surface snap" : "Free placement / clipping allowed");
        }
        if (!s.cfg.snap_ground)
            s.depth = std::clamp(s.depth + ((key(VK_PRIOR)||key('T'))-(key(VK_NEXT)||key('Y'))+tool.depth)*dt*std::max(8.f,s.depth), 1.f, 5000.f);
        int dir = int(key('3')||key(VK_OEM_PLUS)||key(VK_ADD))-int(key('1')||key(VK_OEM_MINUS)||key(VK_SUBTRACT));
        if(key('2'))dir=2;
        if(fly || zoom || dir || key('W') || key('S') || key('E') || key('Q') || key('F') || key('T') || key('Y')) s.keyboard=true;
        if(tool.scale)dir=tool.scale;
        if(tool.reset)dir=2;
        if (s.g.id && dir && (dir != s.scale_key || now >= s.scale_next)) {
            const float step=(key(VK_SHIFT) || (tool.down && (p.buttons&kLB)))?std::max(1.f,std::floor(s.g.scale*.025f)):.05f;
            float value=dir==2?1.f:std::max(.25f,s.g.scale+step*dir);
            if (ramps::set_scale(s.g.id,value)){
                if((s.g.scale>2.f)!=(value>2.f))ramps::set_alpha(s.g.id,value>2.f?-1:s.cfg.grab_alpha);
                s.g.scale=value;
            }
            else flash("Scale unavailable");
            s.scale_next = now + (s.scale_key == dir ? 75 : 300);
        }
        s.scale_key = dir;
    }
    if(!p.connected || (b & ~p.buttons) || key(VK_LBUTTON) || key(VK_MBUTTON)) s.keyboard=true;
    s.toggle_down = key('F');
    POINT pos{};
    if (fly) {
        if(!GetCursorPos(&pos))pos=s.mouse;
        if (s.flying) {
            const float gain=key(VK_CONTROL)?.00065f:.0025f;
            s.yaw=wrap(s.yaw-gain*editor_mouse::axis(editor_mouse::frame.x,float(pos.x-s.mouse.x)));
            s.pitch-=gain*editor_mouse::axis(editor_mouse::frame.y,float(pos.y-s.mouse.y));
        }
        s.mouse = pos;
        RECT bounds{};
        if (!editor_mouse::frame.relative && GetWindowRect(GetForegroundWindow(), &bounds) &&
            (pos.x <= bounds.left+3 || pos.x >= bounds.right-4 ||
             pos.y <= bounds.top+3 || pos.y >= bounds.bottom-4)) {
            const int x=(bounds.left+bounds.right)/2, y=(bounds.top+bounds.bottom)/2;
            if (SetCursorPos(x,y)) s.mouse = {x,y};
        }
        const float speed = s.cfg.cam_speed * dt * (key(VK_SHIFT) ? s.cfg.cam_fast*std::max(1.f,std::min(50.f,s.g.scale)*.2f) : 1.f);
        float forward = speed*(key('W')-(!saving && key('S'))), right = speed*(key('D')-key('A'));
        s.cx += right*std::cos(s.yaw)-forward*std::sin(s.yaw);
        s.cy += right*std::sin(s.yaw)+forward*std::cos(s.yaw);
        s.cz += speed*(key('E')-key('Q'));
        s.flying = true;
    } else s.flying = false;
    s.latched &= b;
    const uint16_t live = static_cast<uint16_t>(b & ~s.latched);
    const uint16_t rise = static_cast<uint16_t>(live & ~s.prev);
    s.prev = b;
    const float dz = s.cfg.deadzone;
    const float lx = stick(p.left_x, dz), ly = stick(p.left_y, dz), rxs = stick(p.right_x, dz), rys = stick(p.right_y, dz);
    const float lt = tool.waitTriggers?0.f:p.left_trigger / 255.0f, rt = tool.waitTriggers?0.f:p.right_trigger / 255.0f;
    const bool holding = s.g.id != 0;
    // Keep the camera independent while carrying a piece.
    s.yaw = wrap(s.yaw - rxs * s.cfg.look_speed * kPi / 180.0f * dt);
    s.pitch = std::clamp(s.pitch + (s.cfg.invert_y ? -rys : rys) * s.cfg.look_speed * kPi / 180.0f * dt, -1.52f, 1.52f);
    if (!s.menu && !(holding && tool.down)) {
        const float sp = s.cfg.cam_speed * ((!holding && (live & kL3)) ? s.cfg.cam_fast : 1.0f) * dt;
        const float fx = -std::sin(s.yaw), fy = std::cos(s.yaw), rx = std::cos(s.yaw), ry = std::sin(s.yaw);
        s.cx += (fx * ly + rx * lx) * sp;
        s.cy += (fy * ly + ry * lx) * sp;
        s.cz += (rt - lt) * sp;
    }
    cam_apply();
    ramps::set_stream_center(true, s.cx, s.cy);
    // aim ray from the camera (the held piece / player ignored)
    {
        const float cp = std::cos(s.pitch), sp = std::sin(s.pitch);
        const float fw[3] = {-std::sin(s.yaw) * cp, std::cos(s.yaw) * cp, sp};
        const vise::Vec3 a{s.cx + fw[0] * 0.3f, s.cy + fw[1] * 0.3f, s.cz + fw[2] * 0.3f};
        const vise::Vec3 e{s.cx + fw[0] * s.viewRange, s.cy + fw[1] * s.viewRange, s.cz + fw[2] * s.viewRange};
        ramps::Info gi;
        const vise::NativeHandle ignore = holding && ramps::info(s.g.id, gi) && gi.ent.valid() ? gi.ent : s.ped;
        vise::Vec3 at{}, n{};
        vise::NativeHandle ent{};
        const int r = cast(a, e, ignore, at, n, ent);
        s.have_hit = r == 1;
        if (s.have_hit) {
            s.hit = at; s.hit_n = n; s.hit_ent = ent;
            if(s.cfg.snap_ground)s.range=std::clamp(std::hypot(at.x-s.cx,at.y-s.cy,at.z-s.cz),.65f,5000.f);
        }
        else s.hit_ent = {};
    }
    // aimed piece highlight (not while holding)
    if (!holding) {
        const uint32_t a = s.have_hit ? ramps::pick(s.hit.x, s.hit.y, s.hit.z, s.hit_ent, s.cfg.pick_radius) : 0;
        if (a != s.aimed) {
            if (s.aimed) ramps::set_alpha(s.aimed, -1);
            if (a && s.cfg.aim_alpha >= 0) {
                ramps::Info target{};
                if(ramps::info(a,target) && target.scale<=2)ramps::set_alpha(a,s.cfg.aim_alpha);
            }
            s.aimed = a;
        }
    }
    // Keep real ray picking, then use an unconstrained placement point.
    if (!s.cfg.snap_ground) {
        const float d = s.depth * std::cos(s.pitch);
        s.hit = {s.cx-d*std::sin(s.yaw), s.cy+d*std::cos(s.yaw), s.cz+s.depth*std::sin(s.pitch)};
        s.hit_n = {0,0,1};
        s.have_hit = true;
    }
    const bool markKey=key('M');
    if(!s.menu && (tool.marker || (markKey && !s.marker_down))){
        if(markKey)s.keyboard=true;
        if(s.have_hit && std::isfinite(s.hit.x+s.hit.y+s.hit.z+s.yaw)){
            spot={true,s.hit.x,s.hit.y,s.hit.z+.06f,s.yaw};
            flash("Marker set   Z %.1f m",spot.z);
        } else flash("No surface - turn snap off");
    }
    s.marker_down=markKey;
    // Back: the menu
    if (rise & kBack) {
        s.menu = !s.menu;
        s.clear_armed = false;
        FLOGI("menu %s", s.menu ? "opened" : "closed");
    }
    if (s.menu) {
        if (rise & kUp) s.menu_sel = (s.menu_sel + kMRows - 1) % kMRows;
        if (rise & kDown) s.menu_sel = (s.menu_sel + 1) % kMRows;
        if (rise & kA) menu_activate(s.menu_sel);
        if (s.mode != Mode::on) return;
        if (rise & kB) s.menu = false, s.clear_armed = false;
        if (holding) grab_tick(0, 0, 0, dt);
        return;
    }
    // palette
    const int nc = cat_count();
    if (nc > 0) {
        if (rise & kLeft) s.cat = (s.cat + nc - 1) % nc;
        if (rise & kRight) s.cat = (s.cat + 1) % nc;
        int ms[64];
        const int n = cat_models(s.cat, ms, 64);
        if (n > 0) {
            if (rise & kUp) s.item[s.cat] = (s.item[s.cat] + n - 1) % n;
            if (rise & kDown) s.item[s.cat] = (s.item[s.cat] + 1) % n;
        }
    }
    if ((rise & kR3) || tool.tap) {
        s.cfg.grid = (s.cfg.grid + 1) % 4;
        if (grid_m() > 0) flash("Grid %.2f m", grid_m());
        else flash("Grid off");
    }
    if (holding && (rise & kL3)) {  // 2026-12-09 forge2: L3 while holding = the LB / RB axis (free fly: L3 = fast)
        s.rot_axis = (s.rot_axis + 1) % 3;
        flash("Rotation axis: %s", axis_name(s.rot_axis));
        FLOGI("rotation axis -> %s (held #%u: pitch %.1f roll %.1f heading %.1f deg)", axis_name(s.rot_axis), s.g.id,
              rad2deg(s.g.pt), rad2deg(s.g.rl), rad2deg(s.g.h));
    }
    if (rise & kLB) rotate_aimed(-1);
    if (rise & kRB) rotate_aimed(1);
    if (holding) {
        if(rise & (kX|kA)){
            if(!s.have_hit){flash("No surface - turn snap off");return;}
            grab_tick(0,0,0,dt);
            if(!s.g.id)return;
        }
        if (rise & kX) {
            release_grab(false, "X");
        } else if (rise & kB) {
            release_grab(true, "B");
        } else if (rise & kY) {
            delete_target();
        } else {
            if (rise & kA) stamp_copy();
            const float amount=fly || saving || s.waitMove ? 0.f : key(VK_SHIFT)?5.f:1.f;
            grab_tick((tool.down?lx:0)+amount*(key('D')-key('A')),(tool.down?ly:0)+amount*(key('W')-key('S')),
                      amount*(key('E')-key('Q')),dt);
        }
        return;
    }
    if (rise & kB) s.b_down_at = now;
    if (!(live & kB)) s.b_down_at = 0;
    if (rise & kA) spawn_selected("editor A");
    else if (rise & kX) {
        if (s.aimed) begin_grab(s.aimed, "X on the aimed piece");
        else flash("Aim at a placed piece");
    } else if (rise & kY) delete_target();
    else if (s.b_down_at && now - s.b_down_at >= static_cast<ULONGLONG>(s.cfg.exit_hold_ms)) {
        s.b_down_at = 0;
        exit_editor("B held");
    } else if (rise & kB) flash(s.keyboard?"Hold Esc to exit":s.sony?"Hold Circle to exit":"Hold B to exit");
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    Cfg& c = s.cfg;
    c.on = ini_num(ini, L"forge", 1) != 0;
    c.cam_speed = static_cast<float>(std::clamp(ini_num(ini, L"forge_cam_speed", 10.0), 0.5, 100.0));
    c.cam_fast = static_cast<float>(std::clamp(ini_num(ini, L"forge_cam_fast", 4.0), 1.0, 20.0));
    c.look_speed = static_cast<float>(std::clamp(ini_num(ini, L"forge_look_speed", 110.0), 10.0, 400.0));
    c.invert_y = ini_num(ini, L"forge_invert_y", 0) != 0;
    c.fov = static_cast<float>(std::clamp(ini_num(ini, L"forge_fov", 60.0), 20.0, 120.0));
    c.deadzone = static_cast<float>(std::clamp(ini_num(ini, L"forge_deadzone", 0.18), 0.0, 0.6));
    c.aim_range = static_cast<float>(std::clamp(ini_num(ini, L"forge_aim_range", 120.0), 5.0, 500.0));
    c.ray_flags = static_cast<int>(ini_num(ini, L"forge_ray_flags", 19));
    c.ray_options = static_cast<int>(ini_num(ini, L"forge_ray_options", 4));
    c.pick_radius = static_cast<float>(std::clamp(ini_num(ini, L"forge_pick_radius", 2.0), 0.0, 20.0));
    c.nudge_speed = static_cast<float>(std::clamp(ini_num(ini, L"forge_nudge_speed", 1.5), 0.05, 20.0));
    c.lift_speed = static_cast<float>(std::clamp(ini_num(ini, L"forge_lift_speed", 1.0), 0.05, 20.0));
    c.grid = static_cast<int>(std::clamp(ini_num(ini, L"forge_grid", 0), 0.0, 3.0));
    c.rot_step = static_cast<int>(std::clamp(ini_num(ini, L"forge_rot_step", 1), 0.0, 3.0));
    c.snap_ground = ini_num(ini, L"forge_snap_ground", 1) != 0;
    c.grab_on_spawn = ini_num(ini, L"forge_grab_on_spawn", 1) != 0;
    c.freeze_player = ini_num(ini, L"forge_freeze_player", 1) != 0;
    c.invincible = ini_num(ini, L"forge_invincible", 1) != 0;
    c.aim_alpha = static_cast<int>(std::clamp(ini_num(ini, L"forge_aim_alpha", 190), -1.0, 255.0));
    c.grab_alpha = static_cast<int>(std::clamp(ini_num(ini, L"forge_grab_alpha", 120), -1.0, 255.0));
    c.stop_wait_ms = static_cast<int>(std::clamp(ini_num(ini, L"forge_stop_wait_ms", 6000), 500.0, 30000.0));
    c.resume_skate = static_cast<int>(std::clamp(ini_num(ini, L"forge_resume_skate", 1), 0.0, 2.0));
    c.exit_hold_ms = static_cast<int>(std::clamp(ini_num(ini, L"forge_exit_hold_ms", 500), 0.0, 5000.0));
    FLOGI("config: forge=%d cam %.1f m/s (x%.1f with L3), look %.0f deg/s, invert %d, fov %.0f, deadzone %.2f, aim %.0f m "
          "(flags %d options %d), pick %.1f m, nudge %.2f m/s, lift %.2f m/s, grid %.2f m, rotate step %.0f deg, ground "
          "snap %d, grab on spawn %d, freeze %d, invincible %d, alpha aim %d / held %d; %d categories, %d models",
          c.on ? 1 : 0, c.cam_speed, c.cam_fast, c.look_speed, c.invert_y ? 1 : 0, c.fov, c.deadzone, c.aim_range,
          c.ray_flags, c.ray_options, c.pick_radius, c.nudge_speed, c.lift_speed, kGrids[c.grid], kRotSteps[c.rot_step],
          c.snap_ground ? 1 : 0, c.grab_on_spawn ? 1 : 0, c.freeze_player ? 1 : 0, c.invincible ? 1 : 0, c.aim_alpha,
          c.grab_alpha, ramps::category_count(), ramps::model_count());
}

bool enabled() { return S().cfg.on && ramps::enabled(); }

void request_enter(const char* why) {
    State& s = S();
    if (!enabled()) {
        FLOGW("enter (%s) ignored: forge=0 or ramps=0 in the ini", why);
        return;
    }
    s.enter_req.store(true);
    FLOGI("enter requested (%s)", why);
}

bool active() { return S().mode == Mode::on; }
bool wants_pad() { return S().mode == Mode::on || S().pad_owned_after; }
bool wants_skate_stop() {
    State& s = S();
    if (s.mode != Mode::wait_stop || s.stop_asked) return false;
    s.stop_asked = true;
    return true;
}
bool wants_skate_start() {  // 2026-12-09 (user): once, after exit_editor asked for it
    State& s = S();
    const bool r = s.start_req;
    s.start_req = false;
    return r;
}
bool enter_pending() { return S().enter_req.load() || S().mode == Mode::wait_stop; }

void tick(const TickIn& in) {
    State& s = S();
    if (!s.host) return;
    if (s.pad_owned_after && s.mode == Mode::off && in.pad.buttons == 0) s.pad_owned_after = false;
    const bool req = s.enter_req.exchange(false);
    if (req && s.mode == Mode::off) {
        s.was_skating = in.skating;
        if (in.skating) {
            s.mode = Mode::wait_stop;
            s.stop_asked = false;
            s.wait_until = GetTickCount64() + static_cast<ULONGLONG>(s.cfg.stop_wait_ms);
            FLOGI("skating: stopping first (waits up to %d ms)", s.cfg.stop_wait_ms);
        } else if (!enter(in)) {
            s.mode = Mode::off;
        }
    }
    if (s.mode == Mode::wait_stop) {
        if (!in.skating) {
            s.mode = Mode::off;
            if (!enter(in)) s.mode = Mode::off;
        } else if (GetTickCount64() >= s.wait_until) {
            s.mode = Mode::off;
            FLOGW("skating did not stop within %d ms: editor not opened", s.cfg.stop_wait_ms);
        }
        return;
    }
    if (s.mode != Mode::on) return;
    if (in.skating) {
        exit_editor("skating started");
        return;
    }
    run(in);
}

void legend(hud_overlay::LegendIn& li) {
    // 2026-12-09 forge2: own layout (hud_overlay LegendIn::Editor): the palette list (or the Back menu) scrolls in a
    // fixed-height card with the highlighted model's thumbnail in the slot; status, face buttons and hints float in a
    // second card to its right.
    State& s = S();
    if (s.mode != Mode::on) return;
    li.editor = true;
    li.quick = false;
    hud_overlay::LegendIn::Editor& e = li.ed;
    e = hud_overlay::LegendIn::Editor{};
    e.ground=s.cfg.snap_ground;e.tools=s.tools.down;e.keyboard=s.keyboard;e.sony=s.sony;
    const int nc = cat_count();
    e.ntabs = std::min(nc, static_cast<int>(std::size(e.tabs)));
    e.tab = s.menu ? -1 : s.cat;
    for (int i = 0; i < e.ntabs; ++i) {  // short tab names (the bar is narrow): the first word
        const char* n = ramps::category_name(i);
        int k = 0;
        while (n[k] && n[k] != ' ' && k < 15) ++k;
        std::snprintf(e.tabs[i], sizeof(e.tabs[i]), "%.*s", k, n);
    }
    const bool holding = s.g.id != 0;
    auto face = [&](char glyph, const char* t) {
        if (e.nfaces >= 4) return;
        hud_overlay::LegendIn::QuickRow& r = e.faces[e.nfaces++];
        r = hud_overlay::LegendIn::QuickRow{};
        r.glyph = s.keyboard ? 0 : glyph;
        const char* label=glyph=='A'?"Space":glyph=='X'?"Click":glyph=='Y'?"X":"Esc";
        if(!r.glyph) std::snprintf(r.text,sizeof(r.text),"%s    %s",label,t);
        else std::snprintf(r.text,sizeof(r.text),"%s",t);
    };
    char grid[16];
    if (grid_m() > 0) std::snprintf(grid, sizeof(grid), "%.2f m", grid_m());
    else std::snprintf(grid, sizeof(grid), "off");
    const float step = kRotSteps[std::clamp(s.cfg.rot_step, 0, 3)];
    if (s.menu) {
        for (int r = 0; r < kMRows && e.nitems < static_cast<int>(std::size(e.items)); ++r) {
            menu_text(r, e.items[e.nitems].text, sizeof(e.items[e.nitems].text));
            if (r == s.menu_sel) e.sel = e.nitems;
            ++e.nitems;
        }
        std::snprintf(e.status, sizeof(e.status), "Editor menu");
        face('A', "Do / toggle");
        face('B', "Close menu");
        std::snprintf(e.hint[0], sizeof(e.hint[0]), s.keyboard?"W / S    Select":"D-pad up/down: pick");
    } else {
        int ms[64];
        const int n = cat_models(s.cat, ms, 64);
        const int sel = n > 0 ? std::clamp(s.item[s.cat], 0, n - 1) : -1;
        for (int i = 0; i < n && e.nitems < static_cast<int>(std::size(e.items)); ++i) {
            std::snprintf(e.items[e.nitems].text, sizeof(e.items[e.nitems].text), "%s", ramps::model_display(ms[i]));
            e.items[e.nitems].cur = holding && ms[i] == s.g.model;
            ++e.nitems;
        }
        e.sel = sel;
        if (sel >= 0) std::snprintf(e.preview, sizeof(e.preview), "ramp:%s", ramps::model_id(ms[sel]));
        std::snprintf(e.status, sizeof(e.status), "%s %d/%d, %d placed", ramps::category_name(s.cat), sel + 1, n,
                      ramps::placed_count());
        if (holding) {
            ramps::Info pi;
            // the side card fits 7 rows at the minimap's height: status = the held pose, one hint (or the flash)
            if (ramps::info(s.g.id, pi))
                std::snprintf(e.status, sizeof(e.status), "TRANSFORM   %.2fx   Z %.2f", pi.scale, pi.z);
            std::snprintf(e.axis, sizeof(e.axis), s.keyboard?"Z / C    %s %.0f deg    R Axis":s.sony?"L1/R1: %s %.0f deg (L3 axis)":"LB/RB: %s %.0f deg (L3 axis)", axis_name(s.rot_axis), step);
            face('A', "Place a copy");
            face('X', "Release");
            face('Y', "Delete");
            face('B', "Put back");
            std::snprintf(e.hint[0], sizeof(e.hint[0]), "1 / 3 Scale   G Grid %s   F %s", grid, s.cfg.snap_ground?"Ground":"Free");
            std::snprintf(e.hint[1],sizeof(e.hint[1]),"V Fit    Q E Lift    T Y Depth");
            if (GetTickCount64() < s.flash_until) std::snprintf(e.hint[0], sizeof(e.hint[0]), "%s", s.flash);
        } else {
            std::snprintf(e.axis, sizeof(e.axis), s.keyboard?"Z / C    Turn %.0f    Grid %s":s.sony?"L1/R1: yaw %.0f deg, grid %s":"LB/RB: yaw %.0f deg, grid %s", step, grid);
            face('A', "Spawn at the aim");
            face('X', s.aimed ? "Grab" : "Grab (aim at a piece)");
            face('Y', s.aimed ? "Delete" : "Delete (aim at a piece)");
            face('B', "Exit (hold)");
            std::snprintf(e.hint[0], sizeof(e.hint[0]), "W S Piece    A D Category    Tab Menu");
        }
    }
    if (!holding && !s.menu) std::snprintf(e.hint[1], sizeof(e.hint[1]), "F %s   G Grid   Click Grab", s.cfg.snap_ground?"Ground":"Free");
    if(!s.keyboard && !s.menu){
        std::snprintf(e.hint[0],sizeof(e.hint[0]),s.sony?"Hold R3   Scale / camera    Tap   Grid":"Hold RS   Scale / camera    Tap   Grid");
        std::snprintf(e.hint[1],sizeof(e.hint[1]),s.sony?"Create   Menu":"View   Menu");
        if(s.tools.down){
            std::snprintf(e.axis,sizeof(e.axis),"D-pad Up / Down     Scale");
            e.nfaces=0;
            face('X',s.cfg.snap_ground?"Ground snap OFF":"Ground snap ON");
            face('Y',"Set marker at aim");
            face('A',"Reset scale");
            std::snprintf(e.hint[0],sizeof(e.hint[0]),s.sony?"L2 / R2   Out / in    L3   Fit":"LT / RT   Out / in    LS   Fit");
            std::snprintf(e.hint[1],sizeof(e.hint[1]),s.sony?"L1 Fast    Left / Right Free depth":"LB Fast    Left / Right Free depth");
        }
    }
    if (!s.menu && GetTickCount64() < s.flash_until) std::snprintf(e.hint[1], sizeof(e.hint[1]), "%s", s.flash);
}

void shutdown() {
    State& s = S();
    if (s.mode == Mode::on)
        FLOGW("unload while the editor runs: natives can't run here; the script camera / freeze stay until the game "
              "cleans them up (or the next load)");
    s.host = nullptr;
}

}  // namespace forge
