// vise-skate: the skate camera. See camera.hpp and code/brain/world/skate/PORT.md section 10.
//
// Evidence: CREATE_CAMERA / SET_CAM_* / RENDER_SCRIPT_CAMS / DESTROY_CAM layouts are PORT.md section 3 [scr];
// DOES_CAM_EXIST (i32 -> b) and IS_CAM_RENDERING (i32 -> b): the scripts' forms `DOES_CAM_EXIST(cam) != 0`,
// `IS_CAM_ACTIVE(cam) && !IS_CAM_RENDERING(cam)` [scr]; hashes from profiles/natives.1.0.2.1.json.

#include "ride_replay.hpp"
#include "camera.hpp"

#include "board.hpp"       // 2026-12-09 lifecycle: board::game_image() (shared image lookup)
#include "transition.hpp"  // 2026-12-09 transition timing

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
#include <cstdlib>
#include <cstring>
#include <string>

namespace camera {
namespace {

namespace nh {
constexpr uint64_t CREATE_CAMERA = 0x15B993B9A8320786ull;       // u32 cam hash, b -> i32
constexpr uint64_t SET_CAM_COORD = 0x611B6219061182BEull;       // i32, v3, b
constexpr uint64_t SET_CAM_ROT = 0xF52878E69C20597Eull;         // i32, v3 radians, i32 order, b
constexpr uint64_t SET_CAM_FOV = 0x77262BD6D89991A6ull;         // i32, f32 degrees
constexpr uint64_t SET_CAM_ACTIVE = 0x9EC7FF3778D6A435ull;      // i32, b
constexpr uint64_t RENDER_SCRIPT_CAMS = 0x1B6BD1B0CCD7EE98ull;  // b render, b ease, i32 ms, b, b, i32
constexpr uint64_t DESTROY_CAM = 0x2802AEBAB1981F49ull;         // i32, b
constexpr uint64_t DOES_CAM_EXIST = 0x89B028FBEAC52BA8ull;      // i32 -> b
constexpr uint64_t IS_CAM_RENDERING = 0x3AC92C60BBEA0759ull;    // i32 -> b
constexpr uint64_t GET_GROUND_Z_AND_NORMAL = 0x9CE61954D5D63565ull;  // v3, ptr f32, ptr v3 -> b (16-aligned outs)
// Vignette fix (2026-12-09). Layouts from the decompiled story scripts [scr]: _CLEAR_CAM_DOF_PARAMS(cam) (0x28810676
// func_015C25), SET_CAM_MOTION_BLUR_STRENGTH(cam, 0) (5 uses), _SET_LENS_MODEL_OF_CAM(cam, 0x280842C6, lens)
// (ClubLaunchParty, introairboat), _SET_TIMECYCLE_MODIFIER_BY_HASH(hash) + SET_TIMECYCLE_MODIFIER_STRENGTH(f) +
// CLEAR_TIMECYCLE_MODIFIER() (70 uses), GET_TIMECYCLE_MODIFIER_INDEX() -> i32 (Kerosene weather.cpp).
constexpr uint64_t CLEAR_CAM_DOF_PARAMS = 0x2CF00221E03938D8ull;          // i32
constexpr uint64_t SET_CAM_MOTION_BLUR_STRENGTH = 0x9BE7E061BA0276ECull;  // i32, f32
constexpr uint64_t SET_LENS_MODEL_OF_CAM = 0xDFA4DD96B0DE810Eull;         // i32, u32 dictionary, u32 lens
constexpr uint64_t SET_TIMECYCLE_MODIFIER_BY_HASH = 0xDF6B189FEBC2F881ull;  // u32
constexpr uint64_t SET_TIMECYCLE_MODIFIER_STRENGTH = 0x3AB3C0C80248B363ull;  // f32
constexpr uint64_t GET_TIMECYCLE_MODIFIER_INDEX = 0x6C1D4C2C58FAC6BDull;     // -> i32
constexpr uint64_t CLEAR_TIMECYCLE_MODIFIER = 0x29CB6E04F1C0B50Dull;         // ()
// 2026-12-09 gameplay-cam sync: 2 f32 radians (heading, pitch) relative to the player [scr: 0x40490FDB = pi, -0.35f]
constexpr uint64_t CUT_GAMEPLAY_CAM_TO_RELATIVE_HEADING_AND_PITCH = 0x19A22EB794602C16ull;
constexpr uint64_t PLAYER_PED_ID = 0x6471F11FF69D8A77ull;       // -> h
constexpr uint64_t GET_ENTITY_HEADING = 0x91D0AAF83DCF226Aull;  // h -> f32 radians
constexpr uint64_t GET_FINAL_RENDERED_CAM_ROT = 0x7A22D9359FD97A42ull;  // i32 order -> v3 radians (x pitch, z yaw)
}  // namespace nh

constexpr uint32_t kCamDefaultScripted = 0x019286A9u;  // joaat("DEFAULT_SCRIPTED_CAMERA")
constexpr float kPi = 3.14159265358979f;
constexpr float kDeg = kPi / 180.0f;

enum class Source { autosel, runtime, host };

struct Cfg {
    bool enabled = true;
    Source source = Source::autosel;
    float distance = 3.6f, distance_slow = 2.6f, full_speed = 8.0f;
    float height = 1.4f, look_height = 1.0f, pitch = 0.0f;  // pitch: extra degrees (+ up)
    float fov = 60.0f, fov_speed = 6.0f, fov_scale = 1.0f;
    float yaw_lag = 0.35f, pos_lag = 0.05f, z_lag = 0.25f, dist_lag = 0.6f;
    float yaw_min_speed = 1.5f;
    float heading_offset = 180.0f;  // degrees added to SvOutput.skater_heading_degrees to get the facing (see .hpp)
    float ground_clearance = 0.4f;
    float blend = 0.5f;
    int ease_ms = 500;
    bool match = true;          // 2026-12-10: ride starts with GTA's camera direction (camera_match_gta)
    float match_ease_s = 0.8f;  // time constant of the ease back behind the skater once moving (camera_match_ease_s)
    bool sync_gameplay = true;  // 2026-12-09 gameplay-cam sync
    int sync_ms = 100;
};

struct Pose {
    float x = 0, y = 0, z = 0;
    float pitch = 0, yaw = 0;  // radians; roll is always 0
    float fov = 60;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    int32_t cam = 0;
    bool on = false;
    bool rendering = false;
    // host chase state
    bool init = false;
    float fx = 0, fy = 0, fz = 0, yaw = 0, dist = 0;
    // output / blend
    Source used = Source::host;
    bool have_last = false;
    Pose last{}, from{};
    float blend_t = 1e9f;
    ULONGLONG next_sync = 0;  // 2026-12-09 gameplay-cam sync
    bool sync_logged = false;
    LARGE_INTEGER freq{}, prev{};
    ULONGLONG next_check = 0, next_log = 0;
    int runtime_valid = -1;
    uint32_t recreated = 0, reasserted = 0, frames = 0;
    // vignette fix (see the "vignette fix" section below)
    int vmode = 1;           // wanted mode (ini cam_vignette_fix, cycled from the menu)
    int vapplied = -1;       // mode applied now (-1 = none: not skating)
    bool cam_fix_on = false;  // a camera-level fix (DOF / blur / lens) was applied to s.cam
    // 2026-12-09 transition: CREATE_CAMERA can return -1 (DOES_CAM_EXIST 0); the camera is then retried every tick
    // (not every 500 ms through reassert) and rendered only once it exists and has its first pose.
    bool render_on = false;   // SET_CAM_ACTIVE + RENDER_SCRIPT_CAMS(1) done for s.cam
    bool eased = false;       // this ride's first render (with the ini ease) done
    float match_off = 0.0f;   // 2026-12-10: orbit offset (rad) so the ride starts looking where GTA's camera did
    bool match_moving = false; // the skater moved since: the offset eases out
    uint32_t create_fails = 0;
    ULONGLONG fail_t0 = 0, next_try = 0;
    // 2026-12-09 lifecycle: last ride's camera, deactivated + destroyed once the ease back to GTA's camera is done;
    // vignette fix prewarmed while idle (once)
    bool has_dead = false;
    int32_t dead_cam = 0;
    ULONGLONG dead_at = 0;
    bool prewarmed = false;
};
std::atomic<int> g_vcycle{0};  // menu presses not yet taken by the tick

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
    vise::Host(s.host).log(lvl, std::string("[skate] camera: ") + buf);
}
#define CLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define CLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        CLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        return false;
    }
    return true;
}

bool cam_bool(uint64_t hash, const char* what) {
    vise::NativeCall c;
    c.push_i32(S().cam);
    return nat(hash, c, what) && c.return_bool(0);
}

void render(bool on, bool ease, int ms) {
    vise::NativeCall r;  // render, ease, ease ms, p3 (scripts pass 1), p4, p5
    r.push_bool(on);
    r.push_bool(ease);
    r.push_i32(ms);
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

struct alignas(16) Out16 {
    float v[4];
};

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

float wrap(float a) {
    while (a > kPi) a -= 2 * kPi;
    while (a < -kPi) a += 2 * kPi;
    return a;
}

float approach(float lag, float dt) { return lag <= 0.0f ? 1.0f : 1.0f - std::exp(-dt / lag); }

bool finite3(const SvVec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// GTA heading convention: yaw h looks along (-sin h, cos h).
float yaw_of(float dx, float dy) { return std::atan2(-dx, dy); }

Pose host_pose(const SvOutput& o, float dt) {
    State& s = S();
    const Cfg& c = s.cfg;
    const SvVec3 t = finite3(o.skater_position) ? o.skater_position : o.board_position;
    const float vx = std::isfinite(o.velocity.x) ? o.velocity.x : 0.0f;
    const float vy = std::isfinite(o.velocity.y) ? o.velocity.y : 0.0f;
    const float speed = std::sqrt(vx * vx + vy * vy);
    const float facing = wrap((o.skater_heading_degrees + c.heading_offset) * kDeg);
    if (!s.init) {
        s.fx = t.x, s.fy = t.y, s.fz = t.z;
        s.yaw = std::isfinite(facing) ? facing : 0.0f;
        s.dist = c.distance_slow;
        s.init = true;
    }
    // Yaw: travel direction at speed (steady through spins and flips), the skater's facing when slow.
    const float target = speed > c.yaw_min_speed ? yaw_of(vx, vy) : (std::isfinite(facing) ? facing : s.yaw);
    s.yaw = wrap(s.yaw + wrap(target - s.yaw) * approach(c.yaw_lag, dt));
    const float ap = approach(c.pos_lag, dt), az = approach(c.z_lag, dt);
    s.fx += (t.x - s.fx) * ap;
    s.fy += (t.y - s.fy) * ap;
    s.fz += (t.z - s.fz) * az;
    const float k = std::clamp(speed / std::max(c.full_speed, 0.1f), 0.0f, 1.0f);
    s.dist += (c.distance_slow + (c.distance - c.distance_slow) * k - s.dist) * approach(c.dist_lag, dt);
    Pose p;
    p.x = s.fx + std::sin(s.yaw) * s.dist;  // behind = minus forward (-sin, cos)
    p.y = s.fy - std::cos(s.yaw) * s.dist;
    p.z = s.fz + c.height;
    float gz = NAN;
    if (ground_z(p.x, p.y, p.z + 0.5f, gz) && p.z < gz + c.ground_clearance) p.z = gz + c.ground_clearance;
    const float lx = s.fx - p.x, ly = s.fy - p.y, lz = s.fz + c.look_height - p.z;
    p.yaw = yaw_of(lx, ly);
    p.pitch = std::atan2(lz, std::sqrt(lx * lx + ly * ly)) + c.pitch * kDeg;
    p.fov = c.fov + c.fov_speed * k;
    return p;
}

Pose runtime_pose(const SvOutput& o) {
    const Cfg& c = S().cfg;
    Pose p;
    p.x = o.camera_position.x, p.y = o.camera_position.y, p.z = o.camera_position.z;
    p.pitch = o.camera_rotation.x * kDeg;  // SvOutput: degrees (pitch, roll, yaw), order 2; roll dropped (level)
    p.yaw = o.camera_rotation.z * kDeg;
    p.fov = o.camera_fov * c.fov_scale;
    return p;
}

const char* source_name(Source v) {
    return v == Source::runtime ? "runtime (Skate 3 camera)" : v == Source::host ? "host chase" : "auto";
}

// 2026-12-09 transition: creates the script camera WITHOUT rendering it (update() renders it after its first pose).
// Before: CREATE_CAMERA -> -1 (DOES_CAM_EXIST 0) still went on to SET_CAM_ACTIVE(-1) + RENDER_SCRIPT_CAMS(1, ease) and
// marked the camera on; reassert() found it "gone" 500 ms later and tried again (vise.log 2026-12-09: -1, -1, then 7
// about 1 s after the start, right after a park teleport). Now a failed create leaves GTA's camera, is retried on
// the next tick (every 250 ms after 30 tries) and is logged once with the try count when it finally works.
bool create() {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    if (now < s.next_try) return false;
    transition::Scope ts("camera.create");
    vise::NativeCall c;
    c.push_u32(kCamDefaultScripted);
    c.push_bool(true);
    if (!nat(nh::CREATE_CAMERA, c, "CREATE_CAMERA")) {
        s.next_try = now + 250;
        return false;
    }
    const int32_t cam = c.return_i32(0);
    s.cam = cam;
    const bool exists = cam >= 0 && cam_bool(nh::DOES_CAM_EXIST, "DOES_CAM_EXIST");
    if (!exists) {
        if (s.create_fails++ == 0) s.fail_t0 = now;
        s.next_try = s.create_fails < 30 ? 0 : now + 250;
        if (s.create_fails == 1 || s.create_fails % 30 == 0)
            CLOGW("CREATE_CAMERA(DEFAULT_SCRIPTED_CAMERA) -> %d, exists 0 (try %u): no script camera (pool slot / the "
                  "elected script program's handler?); GTA's camera stays, retrying %s",
                  cam, s.create_fails, s.create_fails < 30 ? "next tick" : "every 250 ms");
        s.cam = 0;
        s.on = false;
        s.render_on = false;
        return false;
    }
    s.cam_fix_on = false;  // camera-level vignette fixes go on in the next vfix_tick
    s.on = true;
    s.render_on = false;
    s.next_check = now + 500;
    CLOGI("CREATE_CAMERA(DEFAULT_SCRIPTED_CAMERA) -> %d, exists 1%s (renders after its first pose); source %s", s.cam,
          s.create_fails ? (std::string(" after ") + std::to_string(s.create_fails) + " failed tries over " +
                            std::to_string(now - s.fail_t0) + " ms")
                               .c_str()
                         : "",
          source_name(s.cfg.source));
    transition::mark(s.create_fails ? "camera created (after -1)" : "camera created");
    s.create_fails = 0;
    s.next_try = 0;
    return true;
}

// The first pose is applied: make the camera active and render it (the ride's first render eases in from GTA's
// camera over camera_ease_ms; re-creates cut).
void start_render() {
    State& s = S();
    transition::Scope ts("camera.render");
    set_active(true);
    const bool ease = !s.eased && s.cfg.ease_ms > 0;
    render(true, ease, ease ? s.cfg.ease_ms : 0);
    s.render_on = true;
    s.eased = true;
    CLOGI("RENDER_SCRIPT_CAMS(1, ease %d ms) for camera %d", ease ? s.cfg.ease_ms : 0, s.cam);
    transition::mark("camera rendering");
}

// The elected script program can change (CLAUDE.md rule 4): check the camera still exists and renders.
void reassert() {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    if (now < s.next_check) return;
    s.next_check = now + 500;
    if (!cam_bool(nh::DOES_CAM_EXIST, "DOES_CAM_EXIST")) {
        ++s.recreated;
        CLOGW("script camera %d is gone (script program changed?): re-creating (#%u)", s.cam, s.recreated);
        s.on = false;
        s.render_on = false;
        create();  // 2026-12-09 transition: renders in update() after the pose (retried every tick if -1)
        return;
    }
    if (!s.render_on) return;  // 2026-12-09 transition: not rendered yet (first pose not applied)
    s.rendering = cam_bool(nh::IS_CAM_RENDERING, "IS_CAM_RENDERING");
    if (!s.rendering) {
        ++s.reasserted;
        if (s.reasserted <= 5 || s.reasserted % 20 == 0)
            CLOGW("script camera %d exists but is not rendering: SET_CAM_ACTIVE + RENDER_SCRIPT_CAMS again (#%u)", s.cam,
                  s.reasserted);
        set_active(true);
        render(true, false, 0);
    }
}

void apply(const Pose& p) {
    State& s = S();
    vise::NativeCall c;
    c.push_i32(s.cam);
    c.push_vec3({p.x, p.y, p.z});
    c.push_bool(false);
    nat(nh::SET_CAM_COORD, c, "SET_CAM_COORD");
    vise::NativeCall r;
    r.push_i32(s.cam);
    r.push_vec3({p.pitch, 0.0f, p.yaw});
    r.push_i32(2);
    r.push_bool(false);
    nat(nh::SET_CAM_ROT, r, "SET_CAM_ROT");
    vise::NativeCall f;
    f.push_i32(s.cam);
    f.push_f32(std::clamp(p.fov, 20.0f, 120.0f));
    nat(nh::SET_CAM_FOV, f, "SET_CAM_FOV");
}

// ---- vignette fix (2026-12-09) ------------------------------------------------------------------------------------
// Static RE of 1.0.2.1 (code/brain/world/notes/2026-12-09-speed-aim-vignette.md) [image + archive]:
// - The only gameplay vignettes in the timecycle data are the exposure system's modifiers SPOTMETER_fast (vignette
//   intensity 1.0), SPOTMETER_fast_vignettefix (0.75) and SPOTMETER_aiming (0.6) (common.rpf tc_mods_postfx.xml); the
//   weathers and MODULE_postfx_base hold vignette 0. No camera / lens metadata field is a vignette.
// - Each frame +0x496970 pushes the exposure modifiers through the timecycle push +0x52A9890: "fast" (flag 0x40 of
//   the state word +0x7B97AA8, strength +0x7B97AA0) when the player's speed (+0x7B97AA4, mph) passes the tunables
//   +0x7B957C4 (min, default 50 mph) .. +0x7B957C8 (max, 60 mph); "aiming" (byte +0x7B97AAC, strength +0x7B97A84)
//   from the player info +0xE6A. The push skips a modifier whose word +0x48 has bit 0x40.
// - Modifiers are found by joaat(lower name) in the timecycle manager +0xAB468C0 (+0x48 remap pairs, count +0x68;
//   sorted 16-byte entries {u32 hash, u64 modifier} at [+0x88], count u16 +0x90), like +0x494D20.
// Unproven: whether one of these is what shows while skating (the diagnostic line logs the state every 2 s).
enum VMode { kVOff = 0, kVSpot = 1, kVSpeed = 2, kVTc = 3, kVCamDof = 4, kVLens = 5, kVAll = 6, kVCount = 7 };

const char* vmode_name(int m) {
    switch (m) {
        case kVOff: return "0 off";
        case kVSpot: return "1 exposure vignette modifiers off (SPOTMETER_fast/_vignettefix/_aiming)";
        case kVSpeed: return "2 speed-vignette thresholds raised";
        case kVTc: return "3 counter timecycle MODULE_postfx_base";
        case kVCamDof: return "4 camera DOF cleared + motion blur 0";
        case kVLens: return "5 camera lens model 0x785F0137";
        case kVAll: return "6 all of 1..5";
        default: return "?";
    }
}
bool has(int mode, int part) { return mode == part || (mode == kVAll && part != kVOff); }

constexpr uint32_t kImageSize = 0x0B06D000u, kTimestamp = 1794606036u;
constexpr uint32_t kRvaSpeedRead = 0x00C43D33u;   // vmovss xmm0,[rip->min]; vmovss xmm2,[rip->max] (RIP-relative)
constexpr uint8_t kSigSpeedRead[] = {0xC5, 0xFA, 0x10, 0x05, 0x89, 0x1A, 0xF5, 0x06,
                                     0xC5, 0xFA, 0x10, 0x15, 0x85, 0x1A, 0xF5, 0x06};
constexpr uint32_t kRvaFastPush = 0x00496B61u;    // mov eax,SPOTMETER_fast_vignettefix; mov edx,SPOTMETER_fast; lea rcx,[mgr]
constexpr uint8_t kSigFastPush[] = {0xB8, 0x83, 0xF8, 0x9A, 0x92, 0xBA, 0x6C, 0xFE, 0xB6,
                                    0xF2, 0x48, 0x8D, 0x0D, 0x4E, 0xFD, 0x6A, 0x0A};
constexpr uint32_t kRvaTcPush = 0x052A9890u;      // the push: ... mov eax,[rcx+48h]; test al,40h; jnz skip
constexpr uint8_t kSigTcPush[] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x38, 0xC5, 0xF8, 0x29, 0x74, 0x24, 0x20, 0xC5, 0xF8, 0x57,
                                  0xC0, 0xC5, 0xF8, 0x2E, 0xC1, 0x77, 0x61, 0x8B, 0x41, 0x48, 0xA8, 0x40, 0x75, 0x5A};
constexpr uint32_t kRvaSpeedMin = 0x07B957C4u, kRvaSpeedMax = 0x07B957C8u;
constexpr uint32_t kRvaExpAimStr = 0x07B97A84u, kRvaExpFast = 0x07B97AA0u, kRvaExpMph = 0x07B97AA4u;
constexpr uint32_t kRvaExpFlags = 0x07B97AA8u, kRvaExpAim = 0x07B97AACu;
constexpr uint32_t kRvaTcMgr = 0x0AB468C0u;
constexpr uint32_t kModFlagSkip = 0x40u;  // modifier word +0x48: the push skips it
constexpr float kSpeedOffMin = 1.0e9f, kSpeedOffMax = 2.0e9f;
constexpr uint32_t kSpotHashes[3] = {0xF2B6FE6Cu, 0x929AF883u, 0x1791BD90u};  // joaat: spotmeter_fast, _fast_vignettefix, _aiming
constexpr const char* kSpotNames[3] = {"SPOTMETER_fast", "SPOTMETER_fast_vignettefix", "SPOTMETER_aiming"};
constexpr uint32_t kTcCounter = 0x5E985C87u;  // joaat("module_postfx_base"): vignette intensity 0 [archive]
constexpr uint32_t kLensDict = 0x280842C6u;   // joaat("default_lens_models") [archive, cracked]
constexpr uint32_t kLensModel = 0x785F0137u;  // lens model of camera metadata 0xE7F48565 (cam_core 902c6420cc18367d.zmt)

struct VEngine {
    bool checked = false, ok = false;
    uintptr_t base = 0;
    // spotmeter modifiers: pointer, whether we set the bit
    uintptr_t mod[3] = {};
    bool mod_set[3] = {};
    // speed thresholds
    bool speed_set = false;
    float speed_min0 = 0, speed_max0 = 0;
    // counter timecycle
    bool tc_set = false;
    int32_t tc_index = -1;
    // diagnostic
    uint32_t last_flags = 0xFFFFFFFFu;
    uint8_t last_aim = 0xFF;
    ULONGLONG next_assert = 0;
    uint32_t reasserts = 0;
};
VEngine& VE() {
    static VEngine v;
    return v;
}

// 2026-12-09 lifecycle (transition costs): VirtualQuery is not O(1): it walks the pages of the region to report its
// size, and the timecycle modifiers sit in a large uniform heap region. camera.vignette cost 57-357 ms per start and
// stop.camera_off 20-45 ms (vise.log 2026-12-09), all of it in these checks. Reads are now SEH-guarded copies only
// (rule 9: guarded reads); a write target is checked with VirtualQuery once per address (cached) and every write is
// still SEH-guarded and read back.
bool readable(uintptr_t a, size_t n, bool write = false) {
    if (a < 0x10000u || a > 0x00007FFFFFFEFFFFull - n) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    const DWORD need = write ? (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)
                             : (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
    if ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mbi.Protect & need)) return false;
    return a + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}
bool seh_copy(void* dst, const void* src, size_t n) noexcept {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool sane(uintptr_t a, size_t n) { return a >= 0x10000u && a <= 0x00007FFFFFFEFFFFull - n; }
bool rd(uintptr_t a, void* dst, size_t n) { return sane(a, n) && seh_copy(dst, reinterpret_cast<const void*>(a), n); }
template <class T>
bool rd(uintptr_t a, T& v) {
    return rd(a, &v, sizeof(T));
}
// Write targets already checked writable (VirtualQuery once per address; 2026-12-09 lifecycle).
uintptr_t g_wr_ok[8] = {};
bool writable_cached(uintptr_t a) {
    for (uintptr_t w : g_wr_ok)
        if (w == a) return true;
    if (!readable(a, 4, true)) return false;
    for (uintptr_t& w : g_wr_ok)
        if (!w) {
            w = a;
            break;
        }
    return true;
}
// Targeted 4-byte write into the game's writable data (never code), SEH-guarded, read back.
template <class T>
bool wr(uintptr_t a, T v) {
    static_assert(sizeof(T) == 4, "4-byte writes only");
    T back{};
    return writable_cached(a) && seh_copy(reinterpret_cast<void*>(a), &v, sizeof(T)) && rd(a, back) &&
           std::memcmp(&back, &v, sizeof(T)) == 0;
}

bool sig_at(uintptr_t a, const uint8_t* sig, size_t n) {
    uint8_t b[32] = {};
    return n <= sizeof(b) && rd(a, b, n) && std::memcmp(b, sig, n) == 0;
}

// Build + signature checks, once (no natives: may run anywhere, but is only called from the tick).
bool vengine() {
    VEngine& v = VE();
    if (v.checked) return v.ok;
    v.checked = true;
    v.base = board::game_image();  // 2026-12-09 lifecycle: one shared (module-list) image lookup, not a second scan
    if (!v.base) {
        CLOGW("vignette fix: no 1.0.2.1 game image (size 0x%X, timestamp %u): engine modes 1 / 2 and the exposure "
              "readout are off", kImageSize, kTimestamp);
        return false;
    }
    const bool a = sig_at(v.base + kRvaSpeedRead, kSigSpeedRead, sizeof(kSigSpeedRead));
    const bool b = sig_at(v.base + kRvaFastPush, kSigFastPush, sizeof(kSigFastPush));
    const bool c = sig_at(v.base + kRvaTcPush, kSigTcPush, sizeof(kSigTcPush));
    v.ok = a && b && c;
    CLOGI("vignette fix: image 0x%llX; speed read +0x%X %s, fast push +0x%X %s, timecycle push +0x%X %s -> engine "
          "modes %s", static_cast<unsigned long long>(v.base), kRvaSpeedRead, a ? "ok" : "MISMATCH", kRvaFastPush,
          b ? "ok" : "MISMATCH", kRvaTcPush, c ? "ok" : "MISMATCH", v.ok ? "on" : "OFF");
    return v.ok;
}

// The timecycle manager's lookup (+0x494D20), read-only.
uintptr_t find_modifier(uint32_t hash) {
    const VEngine& v = VE();
    const uintptr_t mgr = v.base + kRvaTcMgr;
    int32_t nremap = 0;
    if (rd(mgr + 0x68, nremap) && nremap > 0 && nremap <= 4)
        for (int i = 0; i < nremap; ++i) {
            uint32_t pr[2] = {};
            if (rd(mgr + 0x48 + static_cast<uintptr_t>(i) * 8, pr, sizeof(pr)) && pr[0] == hash) {
                hash = pr[1];
                break;
            }
        }
    uintptr_t tab = 0;
    uint16_t count = 0;
    if (!rd(mgr + 0x88, tab) || !rd(mgr + 0x90, count) || !tab || !count) return 0;
    uint32_t lo = 0, hi = count;  // sorted by hash (the game's binary search)
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        uint32_t h = 0;
        if (!rd(tab + static_cast<uintptr_t>(mid) * 16, h)) return 0;
        if (h < hash) lo = mid + 1;
        else hi = mid;
    }
    uint32_t h = 0;
    uintptr_t mod = 0;
    if (lo >= count || !rd(tab + static_cast<uintptr_t>(lo) * 16, h) || h != hash ||
        !rd(tab + static_cast<uintptr_t>(lo) * 16 + 8, mod) || !writable_cached(mod + 0x48))
        return 0;
    return mod;
}

// Diagnostic: the exposure system's state (read-only). Logs on a change of the fast / aim / cinematic bits, and
// returns a one-line summary for the 2 s camera line.
void exposure_state(char* out, size_t n, bool log_change) {
    out[0] = 0;
    VEngine& v = VE();
    if (!v.ok) return;
    uint32_t flags = 0;
    uint8_t aim = 0;
    float mph = 0, fast = 0, aims = 0, mn = 0, mx = 0;
    if (!rd(v.base + kRvaExpFlags, flags) || !rd(v.base + kRvaExpAim, aim) || !rd(v.base + kRvaExpMph, mph) ||
        !rd(v.base + kRvaExpFast, fast) || !rd(v.base + kRvaExpAimStr, aims) || !rd(v.base + kRvaSpeedMin, mn) ||
        !rd(v.base + kRvaSpeedMax, mx)) {
        std::snprintf(out, n, "exposure: unreadable");
        return;
    }
    std::snprintf(out, n,
                  "exposure: flags 0x%X (player %d, cinematic cam %d, FAST %d str %.2f, phone %d, stealth %d), speed "
                  "%.1f mph (vignette from %.0f to %.0f), AIM %u str %.2f",
                  flags & 0xFFu, (flags >> 1) & 1, (flags >> 2) & 1, (flags >> 6) & 1, fast, (flags >> 3) & 1,
                  (flags >> 7) & 1, mph, mn, mx, aim, aims);
    const uint32_t key = flags & 0x44u;
    if (log_change && (key != (v.last_flags & 0x44u) || aim != v.last_aim))
        CLOGI("vignette: %s", out);
    v.last_flags = flags;
    v.last_aim = aim;
}

void apply_cam_fix(int mode) {  // camera-level parts, on the current s.cam
    State& s = S();
    if (!s.on) return;
    if (has(mode, kVCamDof)) {
        vise::NativeCall c;
        c.push_i32(s.cam);
        const bool a = nat(nh::CLEAR_CAM_DOF_PARAMS, c, "_CLEAR_CAM_DOF_PARAMS");
        vise::NativeCall b;
        b.push_i32(s.cam);
        b.push_f32(0.0f);
        const bool m = nat(nh::SET_CAM_MOTION_BLUR_STRENGTH, b, "SET_CAM_MOTION_BLUR_STRENGTH");
        CLOGI("vignette fix 4: _CLEAR_CAM_DOF_PARAMS(%d) %s, SET_CAM_MOTION_BLUR_STRENGTH(%d, 0) %s", s.cam,
              a ? "called" : "FAILED", s.cam, m ? "called" : "FAILED");
        s.cam_fix_on = true;
    }
    if (has(mode, kVLens)) {
        vise::NativeCall c;
        c.push_i32(s.cam);
        c.push_u32(kLensDict);
        c.push_u32(kLensModel);
        const bool a = nat(nh::SET_LENS_MODEL_OF_CAM, c, "_SET_LENS_MODEL_OF_CAM");
        CLOGI("vignette fix 5: _SET_LENS_MODEL_OF_CAM(%d, default_lens_models 0x%08X, 0x%08X) %s", s.cam, kLensDict,
              kLensModel, a ? "called" : "FAILED");
        s.cam_fix_on = true;
    }
}

int32_t tc_index() {
    vise::NativeCall c;
    return nat(nh::GET_TIMECYCLE_MODIFIER_INDEX, c, "GET_TIMECYCLE_MODIFIER_INDEX") ? c.return_i32(0) : -2;
}

void vfix_apply(int mode) {
    VEngine& v = VE();
    State& s = S();
    CLOGI("vignette fix: applying mode %s", vmode_name(mode));
    if ((has(mode, kVSpot) || has(mode, kVSpeed)) && !vengine())
        CLOGW("vignette fix: engine checks failed: modes 1 / 2 skipped");
    if (has(mode, kVSpot) && v.ok) {
        for (int i = 0; i < 3; ++i) {
            const uintptr_t m = find_modifier(kSpotHashes[i]);
            uint32_t w = 0;
            if (!m || !rd(m + 0x48, w)) {
                CLOGW("vignette fix 1: %s (0x%08X) not found in the timecycle manager", kSpotNames[i], kSpotHashes[i]);
                continue;
            }
            v.mod[i] = m;
            if (w & kModFlagSkip) {
                CLOGI("vignette fix 1: %s word +0x48 = 0x%X already has 0x40: left alone", kSpotNames[i], w);
                continue;
            }
            const bool ok = wr(m + 0x48, w | kModFlagSkip);
            uint32_t back = 0;
            rd(m + 0x48, back);
            v.mod_set[i] = ok;
            CLOGI("vignette fix 1: %s modifier 0x%llX word +0x48 0x%X -> 0x%X (read back 0x%X) %s", kSpotNames[i],
                  static_cast<unsigned long long>(m), w, w | kModFlagSkip, back, ok ? "ok" : "WRITE FAILED");
        }
    }
    if (has(mode, kVSpeed) && v.ok && !v.speed_set) {
        float mn = 0, mx = 0;
        if (rd(v.base + kRvaSpeedMin, mn) && rd(v.base + kRvaSpeedMax, mx) && std::isfinite(mn) && std::isfinite(mx) &&
            mn < kSpeedOffMin) {
            v.speed_min0 = mn, v.speed_max0 = mx;
            const bool a = wr(v.base + kRvaSpeedMax, kSpeedOffMax), b = wr(v.base + kRvaSpeedMin, kSpeedOffMin);
            v.speed_set = a && b;
            float bmn = 0, bmx = 0;
            rd(v.base + kRvaSpeedMin, bmn);
            rd(v.base + kRvaSpeedMax, bmx);
            CLOGI("vignette fix 2: speed vignette %.1f..%.1f mph -> %.0f..%.0f (read back %.0f..%.0f) %s", mn, mx,
                  kSpeedOffMin, kSpeedOffMax, bmn, bmx, v.speed_set ? "ok" : "WRITE FAILED");
        } else {
            CLOGW("vignette fix 2: thresholds unreadable or odd (%.3g..%.3g): skipped", mn, mx);
        }
    }
    if (has(mode, kVTc)) {
        if (v.ok)
            CLOGI("vignette fix 3: MODULE_postfx_base (0x%08X) %s in the timecycle manager", kTcCounter,
                  find_modifier(kTcCounter) ? "found" : "NOT found");
        const int32_t before = tc_index();
        vise::NativeCall c;
        c.push_u32(kTcCounter);
        nat(nh::SET_TIMECYCLE_MODIFIER_BY_HASH, c, "_SET_TIMECYCLE_MODIFIER_BY_HASH");
        vise::NativeCall st;
        st.push_f32(1.0f);
        nat(nh::SET_TIMECYCLE_MODIFIER_STRENGTH, st, "SET_TIMECYCLE_MODIFIER_STRENGTH");
        v.tc_index = tc_index();
        v.tc_set = true;
        CLOGI("vignette fix 3: _SET_TIMECYCLE_MODIFIER_BY_HASH(0x%08X) + strength 1: script timecycle index %d -> %d",
              kTcCounter, before, v.tc_index);
    }
    if (s.on) apply_cam_fix(mode);
    v.next_assert = GetTickCount64() + 500;
}

// Re-assert (every 500 ms): tunables reload can put the thresholds back; another script can replace the script
// timecycle modifier; a modifier word can be rewritten.
void vfix_reassert(int mode) {
    VEngine& v = VE();
    const ULONGLONG now = GetTickCount64();
    if (now < v.next_assert) return;
    v.next_assert = now + 500;
    if (has(mode, kVSpot) && v.ok)
        for (int i = 0; i < 3; ++i) {
            uint32_t w = 0;
            if (v.mod_set[i] && rd(v.mod[i] + 0x48, w) && !(w & kModFlagSkip) && wr(v.mod[i] + 0x48, w | kModFlagSkip))
                if (++v.reasserts <= 5) CLOGW("vignette fix 1: %s lost bit 0x40 (0x%X): set again", kSpotNames[i], w);
        }
    if (has(mode, kVSpeed) && v.speed_set) {
        float mn = 0;
        if (rd(v.base + kRvaSpeedMin, mn) && mn != kSpeedOffMin) {
            v.speed_min0 = mn;
            float mx = 0;
            if (rd(v.base + kRvaSpeedMax, mx)) v.speed_max0 = mx;
            wr(v.base + kRvaSpeedMax, kSpeedOffMax);
            wr(v.base + kRvaSpeedMin, kSpeedOffMin);
            if (++v.reasserts <= 5) CLOGW("vignette fix 2: thresholds were reset (%.1f..%.1f): raised again", mn, mx);
        }
    }
    if (has(mode, kVTc) && v.tc_set) {
        const int32_t idx = tc_index();
        if (idx != v.tc_index) {
            if (++v.reasserts <= 5)
                CLOGW("vignette fix 3: script timecycle index %d (ours %d): another script set one; left to it", idx,
                      v.tc_index);
            v.tc_set = false;  // never fight a script's own look
        }
    }
}


// A camera-level fix (DOF / blur / lens) has no "undo" native: a fresh camera takes over (made active and rendering
// before the old one is destroyed, so GTA's camera never shows in between).
void recreate_cam() {
    State& s = S();
    if (!s.on) return;
    const int32_t old = s.cam;
    vise::NativeCall c;
    c.push_u32(kCamDefaultScripted);
    c.push_bool(true);
    if (!nat(nh::CREATE_CAMERA, c, "CREATE_CAMERA")) return;
    const int32_t fresh = c.return_i32(0);
    if (fresh < 0) {  // 2026-12-09 transition: no camera (-1): keep the old one and its fixes
        CLOGW("vignette fix: CREATE_CAMERA -> %d: camera %d kept (camera-level fixes stay)", fresh, old);
        return;
    }
    s.cam = fresh;
    set_active(true);
    render(true, false, 0);
    if (s.have_last) apply(s.last);
    vise::NativeCall d;
    d.push_i32(old);
    d.push_bool(false);
    nat(nh::DESTROY_CAM, d, "DESTROY_CAM");
    s.cam_fix_on = false;
    CLOGI("vignette fix: camera %d replaced by a fresh camera %d (drops the camera-level fixes)", old, s.cam);
}

void vfix_undo(int mode, bool recreate) {
    VEngine& v = VE();
    State& s = S();
    if (mode <= kVOff) return;
    for (int i = 0; i < 3; ++i) {
        if (!v.mod_set[i]) continue;
        uint32_t w = 0;
        const bool ok = rd(v.mod[i] + 0x48, w) && (!(w & kModFlagSkip) || wr(v.mod[i] + 0x48, w & ~kModFlagSkip));
        uint32_t back = 0;
        rd(v.mod[i] + 0x48, back);
        CLOGI("vignette fix 1 off: %s word +0x48 0x%X -> 0x%X (read back) %s", kSpotNames[i], w, back,
              ok ? "restored" : "RESTORE FAILED");
        v.mod_set[i] = false;
    }
    if (v.speed_set) {
        float mn = 0;
        const bool ours = rd(v.base + kRvaSpeedMin, mn) && mn == kSpeedOffMin;
        bool ok = true;
        if (ours) ok = wr(v.base + kRvaSpeedMin, v.speed_min0) && wr(v.base + kRvaSpeedMax, v.speed_max0);
        float bmn = 0, bmx = 0;
        rd(v.base + kRvaSpeedMin, bmn);
        rd(v.base + kRvaSpeedMax, bmx);
        CLOGI("vignette fix 2 off: thresholds %s: now %.1f..%.1f mph%s", ours ? "restored" : "already changed by the game",
              bmn, bmx, ok ? "" : " (RESTORE FAILED)");
        v.speed_set = false;
    }
    if (v.tc_set) {
        const int32_t idx = tc_index();
        if (idx == v.tc_index) {
            vise::NativeCall c;
            nat(nh::CLEAR_TIMECYCLE_MODIFIER, c, "CLEAR_TIMECYCLE_MODIFIER");
        }
        CLOGI("vignette fix 3 off: script timecycle index %d (ours %d): %s; now %d", idx, v.tc_index,
              idx == v.tc_index ? "CLEAR_TIMECYCLE_MODIFIER" : "not ours, left", tc_index());
        v.tc_set = false;
        v.tc_index = -1;
    }
    if (recreate && s.cam_fix_on) recreate_cam();
}

// Tick: take the menu's cycle presses and keep the wanted mode applied.
void vfix_tick() {
    State& s = S();
    vengine();  // once: build + signature checks (also gates the read-only exposure readout)
    const int presses = g_vcycle.exchange(0);
    if (presses > 0) {
        const int was = s.vmode;
        s.vmode = (s.vmode + presses) % kVCount;
        CLOGI("vignette fix: cycle %s -> %s (menu)", vmode_name(was), vmode_name(s.vmode));
    }
    if (s.vapplied != s.vmode) {
        if (s.vapplied > kVOff) vfix_undo(s.vapplied, true);
        s.vapplied = s.vmode;
        if (s.vmode > kVOff) vfix_apply(s.vmode);
        else CLOGI("vignette fix: mode 0 off (nothing applied)");
    } else if (s.vapplied > kVOff) {
        if (s.on && !s.cam_fix_on && (has(s.vapplied, kVCamDof) || has(s.vapplied, kVLens)))
            apply_cam_fix(s.vapplied);  // a re-created camera
        vfix_reassert(s.vapplied);
    }
}

// 2026-12-09 lifecycle: the deferred half of off() (tick only).
void destroy_dead(const char* why) {
    State& s = S();
    if (!s.has_dead) return;
    s.has_dead = false;
    const int32_t keep = s.cam;
    s.cam = s.dead_cam;  // set_active / cam_bool act on s.cam
    if (s.on && keep == s.dead_cam) {  // the same handle is live again (cannot happen: a new ride creates a new one)
        s.cam = keep;
        return;
    }
    set_active(false);
    vise::NativeCall d;
    d.push_i32(s.dead_cam);
    d.push_bool(false);
    nat(nh::DESTROY_CAM, d, "DESTROY_CAM");
    const bool still = cam_bool(nh::DOES_CAM_EXIST, "DOES_CAM_EXIST");
    s.cam = keep;
    CLOGI("old camera %d (%s): SET_CAM_ACTIVE(0), DESTROY_CAM; exists after %d", s.dead_cam, why, still ? 1 : 0);
}

float num(const std::wstring& ini, const wchar_t* key, double def, double lo, double hi) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", key, L"", buf, 64, ini.c_str());
    wchar_t* end = nullptr;
    const double v = std::wcstod(buf, &end);
    return static_cast<float>(std::clamp(end == buf || !std::isfinite(v) ? def : v, lo, hi));
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    QueryPerformanceFrequency(&s.freq);
    Cfg& c = s.cfg;
    c.enabled = num(ini, L"camera", 1, 0, 1) != 0.0f;
    wchar_t src[32] = {};
    GetPrivateProfileStringW(L"skate", L"camera_source", L"auto", src, 32, ini.c_str());
    c.source = _wcsicmp(src, L"runtime") == 0 ? Source::runtime : _wcsicmp(src, L"host") == 0 ? Source::host
                                                                                              : Source::autosel;
    c.distance = num(ini, L"camera_distance", 3.6, 0.5, 30);
    c.distance_slow = num(ini, L"camera_distance_slow", 2.6, 0.5, 30);
    c.full_speed = num(ini, L"camera_full_speed", 8.0, 0.5, 60);
    c.height = num(ini, L"camera_height", 1.4, -2, 20);
    c.look_height = num(ini, L"camera_look_height", 1.0, -2, 5);
    c.pitch = num(ini, L"camera_pitch", 0.0, -60, 60);
    c.fov = num(ini, L"camera_fov", 60, 20, 120);
    c.fov_speed = num(ini, L"camera_fov_speed", 6, 0, 40);
    c.fov_scale = num(ini, L"camera_fov_scale", 1.0, 0.3, 2.0);
    c.yaw_lag = num(ini, L"camera_yaw_lag", 0.35, 0, 5);
    c.pos_lag = num(ini, L"camera_pos_lag", 0.05, 0, 2);
    c.z_lag = num(ini, L"camera_z_lag", 0.25, 0, 2);
    c.dist_lag = num(ini, L"camera_distance_lag", 0.6, 0, 5);
    c.yaw_min_speed = num(ini, L"camera_yaw_min_speed", 1.5, 0, 20);
    c.heading_offset = num(ini, L"camera_heading_offset", 180, -360, 360);
    c.ground_clearance = num(ini, L"camera_ground_clearance", 0.4, 0, 3);
    c.blend = num(ini, L"camera_blend", 0.5, 0, 5);
    c.ease_ms = static_cast<int>(num(ini, L"camera_ease_ms", 500, 0, 5000));
    c.match = num(ini, L"camera_match_gta", 1, 0, 1) != 0.0f;
    c.match_ease_s = num(ini, L"camera_match_ease_s", 0.8, 0.05, 10.0);
    c.sync_gameplay = num(ini, L"camera_sync_gameplay", 1, 0, 1) != 0;
    c.sync_ms = static_cast<int>(num(ini, L"camera_sync_ms", 100, 0, 2000));
    s.vmode = static_cast<int>(num(ini, L"cam_vignette_fix", 1, 0, kVCount - 1));
    CLOGI("vignette fix: ini cam_vignette_fix = %s (cycle in game: Skate: debug > Camera: next vignette fix)",
          vmode_name(s.vmode));
    CLOGI("%s; source %s; host chase: distance %.2f (slow %.2f, full at %.1f m/s), height %.2f, look at +%.2f, pitch "
          "%+.1f deg, fov %.0f (+%.0f at speed), lags yaw %.2f / pos %.2f / z %.2f / distance %.2f s, yaw follows travel "
          "above %.1f m/s else facing (heading %+.0f deg), ground clearance %.2f; runtime fov x%.2f; blend %.2f s; ease "
          "%d ms",
          c.enabled ? "on" : "off (camera=0: GTA's own camera)", source_name(c.source), c.distance, c.distance_slow,
          c.full_speed, c.height, c.look_height, c.pitch, c.fov, c.fov_speed, c.yaw_lag, c.pos_lag, c.z_lag, c.dist_lag,
          c.yaw_min_speed, c.heading_offset, c.ground_clearance, c.fov_scale, c.blend, c.ease_ms);
}

static void sync_gameplay(const Pose& p, const char* why);  // 2026-12-09 gameplay-cam sync (defined before off)

void update(const SvOutput& o) {
    State& s = S();
    if (!s.host || !s.cfg.enabled) return;
    LARGE_INTEGER now_q;
    QueryPerformanceCounter(&now_q);
    float dt = 0.0f;
    if (s.prev.QuadPart && s.freq.QuadPart)
        dt = static_cast<float>(now_q.QuadPart - s.prev.QuadPart) / static_cast<float>(s.freq.QuadPart);
    s.prev = now_q;
    if (!(dt > 0.0f) || dt > 0.5f) {  // first frame or a long gap: snap
        dt = 0.0f;
        s.init = false;
    }
    dt = std::min(dt, 0.1f);
    if (!s.on && !create()) return;
    // 2026-12-10 gun aim: GTA's gameplay camera while LT is held (aligned to ours first), ours again after. While
    // yielded the script camera keeps its pose updated (not rendered), so the ease back starts from where it is now.
    constexpr int kAimEaseMs = 200;
    static bool yielded = false;
    const bool yield = g_yield.load();
    // 2026-12-10 (user: the first aim of a session snapped, later aims eased): on a session's first aim the gun task
    // 0x152 is already running and GTA's _IS_PED_AIMING takes 2 frames and flickers 1/0/1 (later aims: 0 -> 1 in one
    // frame; vise.log 2026-12-10 13:53 / 14:04 / 15:40 "gun state"). The hand-off ran on the aim's first tick, so the ease
    // targeted a gameplay camera GTA then switched again. Now: CUT once GTA aims (again after a flicker), ease out on
    // the next tick if GTA still aims; at most kAimWaitMs, then as before.
    constexpr ULONGLONG kAimWaitMs = 250;
    static ULONGLONG aim_t0 = 0;
    static int aim_ticks = 0, aim_syncs = 0;
    static ULONGLONG resync_until = 0;
    if (yield && s.render_on) {
        const ULONGLONG t = GetTickCount64();
        if (!aim_t0) aim_t0 = t, aim_ticks = 0, aim_syncs = 0;
        aim_ticks = g_gta_aiming.load() ? aim_ticks + 1 : 0;
        const bool late = t - aim_t0 >= kAimWaitMs;
        if (aim_syncs && (aim_ticks >= 2 || late)) {
            render(false, true, kAimEaseMs);
            s.render_on = false;
            yielded = true;
            g_gta_cam_at.store(t + kAimEaseMs);
            resync_until = t + kAimEaseMs + 500;  // re-sync window below (bounded: the right stick turns it after)
            CLOGI("gun aim: GTA's gameplay camera (RENDER_SCRIPT_CAMS(0, ease %d ms)) after %llu ms, %d tick(s) of GTA "
                  "aiming, %d gameplay-cam sync(s)%s",
                  kAimEaseMs, t - aim_t0, aim_ticks, aim_syncs, late ? " (wait timed out)" : "");
            aim_t0 = 0;
        } else if (aim_ticks == 1 || (late && !aim_syncs)) {
            if (s.have_last) sync_gameplay(s.last, "gun aim");
            ++aim_syncs;
        }
    } else if (yield && yielded && s.have_last && GetTickCount64() < resync_until) {
        // 2026-12-10 (user: the first aim still snapped; trace 17:49): on a session's first aim GTA's aim camera starts
        // after our sync with its own heading (asked rel -19, got -152). Re-sync while it is off by > 10 deg; the body
        // turn waits (g_gta_cam_at moves on) until it holds.
        vise::NativeCall pc, hc, rc;
        if (nat(nh::PLAYER_PED_ID, pc, "PLAYER_PED_ID")) {
            hc.push_handle(pc.return_handle(0));
            if (nat(nh::GET_ENTITY_HEADING, hc, "GET_ENTITY_HEADING") &&
                nat(0xFB7667553B540AC9ull, rc, "GET_GAMEPLAY_CAM_RELATIVE_HEADING")) {
                const float want = wrap(s.last.yaw - hc.return_f32(0)), got = rc.return_f32(0);
                if (std::isfinite(got) && std::fabs(wrap(want - got)) > 10.0f * kDeg) {
                    static int fixes = 0;
                    sync_gameplay(s.last, ++fixes <= 20 ? "gun aim re-sync" : nullptr);
                    g_gta_cam_at.store(GetTickCount64() + 100);
                }
            }
        }
    } else if (!yield) {
        aim_t0 = 0;
        g_gta_cam_at.store(0);
    }
    reassert();
    if (!s.on) return;
    if (!yield) {
        transition::Scope ts("camera.vignette");
        vfix_tick();
    }

    const int valid = o.camera_valid ? 1 : 0;
    if (valid != s.runtime_valid) {
        CLOGI("runtime camera_valid %d -> %d (state '%s')", s.runtime_valid, valid, o.state_utf8);
        s.runtime_valid = valid;
    }
    // runtime / auto: Skate's camera whenever the runtime publishes one; otherwise (and for "host") the chase camera.
    const Source want = s.cfg.source != Source::host && valid ? Source::runtime : Source::host;
    const Pose hp = host_pose(o, dt);  // always computed, so a switch to the host camera starts warm
    Pose p = want == Source::runtime ? runtime_pose(o) : hp;
    if (want != s.used) {
        CLOGI("source %s -> %s", source_name(s.used), source_name(want));
        s.used = want;
        if (s.have_last) {
            s.from = s.last;
            s.blend_t = 0.0f;
        }
    }
    if (s.blend_t < s.cfg.blend) {
        s.blend_t += dt;
        float a = std::clamp(s.blend_t / std::max(s.cfg.blend, 1e-3f), 0.0f, 1.0f);
        a = a * a * (3.0f - 2.0f * a);
        p.x = s.from.x + (p.x - s.from.x) * a;
        p.y = s.from.y + (p.y - s.from.y) * a;
        p.z = s.from.z + (p.z - s.from.z) * a;
        p.pitch = s.from.pitch + wrap(p.pitch - s.from.pitch) * a;
        p.yaw = wrap(s.from.yaw + wrap(p.yaw - s.from.yaw) * a);
        p.fov = s.from.fov + (p.fov - s.from.fov) * a;
    }
    // 2026-12-10 (user): GTA -> Skate keeps GTA's camera direction. At the ride's first render the camera orbits the
    // skater by (GTA camera yaw - Skate camera yaw); held while the skater stands, then eased out (camera_match_ease_s)
    // once they move, so it settles behind the skater as Skate 3 places it.
    if (s.cfg.match && !s.eased && !s.render_on && !yield && std::isfinite(p.yaw)) {
        vise::NativeCall c;
        c.push_i32(2);
        if (nat(nh::GET_FINAL_RENDERED_CAM_ROT, c, "GET_FINAL_RENDERED_CAM_ROT")) {
            s.match_off = wrap(c.return_vec3(0).z - p.yaw);
            s.match_moving = false;
            CLOGI("ride start: camera turned %.1f deg to GTA's view (eases out once the skater moves)", s.match_off / kDeg);
        }
    }
    if (s.match_off != 0.0f) {
        const float sp = std::sqrt(o.velocity.x * o.velocity.x + o.velocity.y * o.velocity.y);
        if (sp > 1.0f) s.match_moving = true;
        if (s.match_moving) {
            const float k = std::clamp(dt / std::max(s.cfg.match_ease_s, 0.05f), 0.0f, 1.0f);
            s.match_off = std::fabs(s.match_off) < 0.002f ? 0.0f : s.match_off * (1.0f - k);
        }
        const float cx = o.skater_position.x, cy = o.skater_position.y;
        const float dx = p.x - cx, dy = p.y - cy, cs = std::cos(s.match_off), sn = std::sin(s.match_off);
        p.x = cx + dx * cs - dy * sn;  // orbit about the skater (CCW, like GTA headings)
        p.y = cy + dx * sn + dy * cs;
        p.yaw = wrap(p.yaw + s.match_off);
    }
    if (!(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::isfinite(p.pitch) &&
          std::isfinite(p.yaw) && std::isfinite(p.fov)))
        return;
    if (rideclip::flight.on) {
        p.x=o.camera_position.x; p.y=o.camera_position.y; p.z=o.camera_position.z;
        p.yaw=rideclip::flight.az; p.pitch=rideclip::flight.tilt;
    } else rideclip::camera(p,dt);
    apply(p);
    const ULONGLONG now = GetTickCount64();
    if (yielded && !yield) {  // gun aim over: ease back to the (already posed) skate camera
        yielded = false;
        set_active(true);
        render(true, true, kAimEaseMs);
        s.render_on = true;
        // IS_CAM_RENDERING can read 0 mid-blend; a re-assert then would re-render without ease (the snap)
        s.next_check = now + kAimEaseMs + 300;
        CLOGI("gun aim over: skate camera again (RENDER_SCRIPT_CAMS(1, ease %d ms)) at (%.2f, %.2f, %.2f) pitch %.1f "
              "yaw %.1f deg; re-assert held %d ms",
              kAimEaseMs, p.x, p.y, p.z, p.pitch / kDeg, p.yaw / kDeg, kAimEaseMs + 300);
    } else if (!s.render_on && !yield) {
        start_render();  // 2026-12-09 transition: render once the camera has its first pose
    }
    s.last = p;
    g_view_yaw.store(p.yaw), g_view_pitch.store(p.pitch), g_view_ok.store(true);
    s.have_last = true;
    ++s.frames;
    if (!yield && s.cfg.sync_gameplay && now >= s.next_sync) {  // 2026-12-09 gameplay-cam sync (not while aiming)
        s.next_sync = now + static_cast<ULONGLONG>(s.cfg.sync_ms);
        sync_gameplay(p, s.sync_logged ? nullptr : "first");
        s.sync_logged = true;
    }
    if (now >= s.next_log) {
        s.next_log = now + 2000;
        const float sp = std::sqrt(o.velocity.x * o.velocity.x + o.velocity.y * o.velocity.y);
        CLOGI("%s: cam %d at (%.2f, %.2f, %.2f) pitch %.1f yaw %.1f deg fov %.1f | skater (%.2f, %.2f, %.2f) speed "
              "%.1f m/s heading %.1f | distance %.2f | rendering %d | runtime cam valid %d | %u frames",
              source_name(s.used), s.cam, p.x, p.y, p.z, p.pitch / kDeg, p.yaw / kDeg, p.fov, o.skater_position.x,
              o.skater_position.y, o.skater_position.z, sp, o.skater_heading_degrees, s.dist, s.rendering ? 1 : 0, valid,
              s.frames);
        char ex[320];
        exposure_state(ex, sizeof(ex), false);
        CLOGI("vignette fix mode %s | %s", vmode_name(s.vapplied), ex[0] ? ex : "exposure: no engine readout");
    } else {
        char ex[320];
        exposure_state(ex, sizeof(ex), true);  // logs at once when the fast / aim / cinematic state changes
    }
}

// 2026-12-09: keep GTA's own gameplay camera pointing where the skate camera points (relative to the player's
// heading), so leaving skate mode doesn't snap back to the pre-skate angle. ini camera_sync_gameplay (1), every
// camera_sync_ms (100) while skating and once more at the stop.
static void sync_gameplay(const Pose& p, const char* why) {
    State& s = S();
    if (!s.cfg.sync_gameplay) return;
    vise::NativeCall pc;
    if (!nat(nh::PLAYER_PED_ID, pc, "PLAYER_PED_ID")) return;
    vise::NativeCall hc;
    hc.push_handle(pc.return_handle(0));
    if (!nat(nh::GET_ENTITY_HEADING, hc, "GET_ENTITY_HEADING")) return;
    const float ped = hc.return_f32(0);
    if (!std::isfinite(ped)) return;
    const float rel = wrap(p.yaw - ped);
    const float pitch = std::clamp(p.pitch, -1.2f, 1.0f);
    vise::NativeCall c;
    c.push_f32(rel);
    c.push_f32(pitch);
    const bool ok = nat(nh::CUT_GAMEPLAY_CAM_TO_RELATIVE_HEADING_AND_PITCH, c, "_CUT_GAMEPLAY_CAM_TO_RELATIVE_HEADING_AND_PITCH");
    if (why) CLOGI("gameplay cam synced (%s): skate cam yaw %.1f pitch %.1f deg, ped heading %.1f -> relative heading "
                   "%.1f pitch %.1f deg (%s)", why, p.yaw / kDeg, p.pitch / kDeg, ped / kDeg, rel / kDeg, pitch / kDeg,
                   ok ? "ok" : "call failed");
}

bool gameplay_rendering(){
    vise::NativeCall c;
    return nat(0xB7CB1BED799F158Eull,c,"IS_GAMEPLAY_CAM_RENDERING") && c.return_bool(0);
}
void off(const char* why,bool photo) {
    State& s = S();
    if (!photo && s.on && s.have_last) sync_gameplay(s.last, why);  // before have_last is cleared
    s.init = false;
    s.have_last = false;
    s.blend_t = 1e9f;
    s.runtime_valid = -1;
    s.prev.QuadPart = 0;
    if (!s.host) return;
    if (s.vapplied > kVOff) vfix_undo(s.vapplied, false);  // engine data / timecycle back now (natives: tick)
    s.vapplied = -1;
    s.cam_fix_on = false;
    // 2026-12-09 transition: next ride starts clean (first render eases again, no pending create retry)
    const bool was_rendering = s.render_on;
    s.render_on = false;
    s.eased = false;
    s.match_off = 0.0f;
    s.next_try = 0;
    if (s.create_fails) {
        CLOGW("off (%s): no script camera was ever created this ride (%u CREATE_CAMERA tries returned -1)", why,
              s.create_fails);
        s.create_fails = 0;
    }
    if (!s.on) return;
    // Do not turn off an already-active GTA photo camera. Only relinquish
    // our own view, without an ease that could run after photo mode starts.
    if(photo){
        const bool ours=cam_bool(nh::DOES_CAM_EXIST,"DOES_CAM_EXIST") &&
                        cam_bool(nh::IS_CAM_RENDERING,"IS_CAM_RENDERING");
        if(ours)render(false,false,0);
        if(s.has_dead)destroy_dead("prior ride");
        s.dead_cam=s.cam;
        s.has_dead=true;
        s.on=false;s.rendering=false;s.frames=0;
        destroy_dead("photo handoff");
        CLOGI("Photo mode: released Skate camera and overrides, owned view %d",int(ours));
        return;
    }
    if (was_rendering) render(false, s.cfg.ease_ms > 0, s.cfg.ease_ms);
    // 2026-12-09 lifecycle: SET_CAM_ACTIVE(0) + DESTROY_CAM wait until GTA's camera has eased back in (the script
    // camera is the ease's start; SK8V's host keeps its fading camera the same way), and leave the stop tick.
    if (s.has_dead) destroy_dead("a newer stop");
    s.dead_cam = s.cam;
    s.has_dead = true;
    s.dead_at = GetTickCount64() + static_cast<ULONGLONG>(was_rendering && s.cfg.ease_ms > 0 ? s.cfg.ease_ms : 0) + 100;
    CLOGI("off (%s): RENDER_SCRIPT_CAMS(0, ease %d ms); SET_CAM_ACTIVE(0) + DESTROY_CAM(%d) in %llu ms; %u frames, %u "
          "re-creates, %u re-renders",
          why, was_rendering ? s.cfg.ease_ms : 0, s.cam, s.dead_at - GetTickCount64(), s.frames, s.recreated,
          s.reasserted);
    s.on = false;
    s.rendering = false;
    s.frames = 0;
}

// 2026-12-09 lifecycle: every tick (cheap): the deferred destroy of the last ride's camera, and the idle prewarm of the
// vignette fix (image + signature checks and the three modifier addresses found once, before the first start).
void idle_tick(bool skating) {
    State& s = S();
    if (!s.host) return;
    if (s.has_dead && GetTickCount64() >= s.dead_at) destroy_dead("ease done");
    if (skating || s.prewarmed || !s.cfg.enabled || !has(s.vmode, kVSpot)) return;
    s.prewarmed = true;
    LARGE_INTEGER t0{}, t1{};
    QueryPerformanceCounter(&t0);
    if (!vengine()) return;
    int found = 0;
    for (int i = 0; i < 3; ++i) found += find_modifier(kSpotHashes[i]) ? 1 : 0;
    QueryPerformanceCounter(&t1);
    CLOGI("vignette fix: prewarmed while idle: %d of 3 exposure modifiers found (%.1f ms)", found,
          s.freq.QuadPart ? static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / static_cast<double>(s.freq.QuadPart)
                          : 0.0);
}

// 2026-12-09 transition: start_skating creates the camera (not rendered) on the chord tick, so a -1 is retried
// during the activation ticks and the first ACTIVE frame only applies the pose and renders.
void prepare() {
    State& s = S();
    if (!s.host || !s.cfg.enabled || s.on) return;
    s.prev.QuadPart = 0;
    create();
}

void shutdown() {
    State& s = S();
    if (s.on) CLOGW("unload with script camera %d live: natives can't run here; the game drops it with the script", s.cam);
    if (s.vapplied > kVOff) {
        // Engine data writes need no native: put them back here too (the timecycle slot is left to the game).
        VEngine& v = VE();
        for (int i = 0; i < 3; ++i) {
            uint32_t w = 0;
            if (v.mod_set[i] && rd(v.mod[i] + 0x48, w) && (w & kModFlagSkip)) wr(v.mod[i] + 0x48, w & ~kModFlagSkip);
            v.mod_set[i] = false;
        }
        float mn = 0;
        if (v.speed_set && rd(v.base + kRvaSpeedMin, mn) && mn == kSpeedOffMin) {
            wr(v.base + kRvaSpeedMin, v.speed_min0);
            wr(v.base + kRvaSpeedMax, v.speed_max0);
        }
        v.speed_set = false;
        CLOGW("unload while vignette fix %s was applied: engine data restored", vmode_name(s.vapplied));
        s.vapplied = -1;
    }
    s.host = nullptr;
}

void VISE_CALL menu_cycle_vignette(void*) {
    // Menu thread: no natives. The tick takes the press (vfix_tick) and logs the new mode.
    const int n = g_vcycle.fetch_add(1) + 1;
    State& s = S();
    if (s.host && !s.on)
        logf(VISE_LOG_INFO, "vignette fix: cycle asked (%d pending): applies in the tick while skating", n);
}

}  // namespace camera
