// vise-skate: hold-LB quick menu with boosts (2026-12-09 quickmenu). See quickmenu.hpp and
// code/brain/world/skate/notes/2026-12-09-quickmenu.md.

#include "quickmenu.hpp"

#include "camera.hpp"  // 2026-12-10: camera::g_type (LB + B)

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <iterator>

namespace quickmenu {
namespace {

constexpr uint16_t kXLShoulder = 0x0100, kXA = 0x1000, kXB = 0x2000, kXX = 0x4000, kXY = 0x8000;
constexpr uint16_t kFace = kXA | kXB | kXX | kXY;

// Optional runtime export (SK8V `boost` branch, 2026-12-09, overlay patch 0050; ABI stays 8): adds `dv` (GTA world,
// m/s, Z up) to the board and skater bodies before the next Skate solve, in free-riding states only (PhysicsGround,
// SlideGround, RevertGround, PhysicsAir). flags bit 0: only when the board has wheel contact. Returns 1 when queued;
// whether it applied is in the runtime log (skatev-runtime.log "velocity boost: ..."). Headless (flat ground, Skate
// data): +6 m/s along the travel took 6.8 -> 12.7 m/s (12.1 after 1 s); +5 m/s up launched PhysicsGround ->
// PhysicsAir, deck peak +1.34 m, landed at +63 ticks without a bail.
using SvAddVelocityFn = std::uint32_t(__cdecl*)(void*, const SvVec3*, std::uint32_t);
using SvSetDifficultyLocalFn = std::uint32_t(__cdecl*)(void*, std::uint32_t);

// ---- the page / slot table (2026-12-09 quickmenu). Y is always "next page"; B is free on every page. ----
struct Slot {
    uint16_t button = 0;
    Action action = Action::none;
    const char* label = nullptr;
};
struct Page {
    const char* name;
    Slot slots[5];
};
// 2026-12-10 (user): LB + L3 = camera Low / High, LB + R3 = regular / goofy, LB + B = gun mode
constexpr uint16_t kXL3 = 0x0040, kXR3 = 0x0080;
constexpr Page kPages[] = {
    {"Ride", {{kXA, Action::speed_boost, "Speed"}, {kXX, Action::jump_boost, "Jump"},
              {kXB, Action::gun, "Aim gun"}, {kXL3, Action::camera, "Camera"}, {kXR3, Action::stance, "Stance"}}},
    // 2026-12-09: page 2 'Tools' removed (boards / teleports live on the LB pad card); Y is no longer taken
};
constexpr int kPageCount = static_cast<int>(std::size(kPages));

enum class SpeedMethod { off, auto_, impulse, motor, push };
enum class JumpMethod { off, auto_, impulse, flick };

struct State {
    const vise_host_api_v1* host = nullptr;
    std::wstring ini;  // 2026-12-14: Settings rows save the boost strengths here
    bool on = true;
    bool page_reset = true;
    SpeedMethod speed_method = SpeedMethod::auto_;
    JumpMethod jump_method = JumpMethod::auto_;
    int speed_ms = 1500, speed_cd_ms = 3000, push_taps = 3, base_difficulty = 0;
    float speed_mps = 6.0f, jump_mps = 25.0f;
    int jump_cd_ms = 1500, flick_crouch_ms = 160, flick_pop_ms = 70, readback_ms = 2000;
    // runtime exports (resolved per module)
    HMODULE mod = nullptr;
    SvAddVelocityFn add_velocity = nullptr;
    SvSetDifficultyLocalFn set_difficulty = nullptr;
    bool faulted = false;  // a runtime call faulted: boosts off for the session
    // input
    uint16_t prev = 0;
    uint16_t masked = 0;  // face buttons hidden from Skate until released
    int page = 0;
    bool was_quick = false;
    // speed boost
    ULONGLONG speed_cd_until = 0;
    bool motor_on = false;  // difficulty 3 set, restore pending
    ULONGLONG motor_until = 0;
    ULONGLONG push_t0 = 0;  // push taps running since
    // jump boost
    ULONGLONG jump_cd_until = 0;
    ULONGLONG flick_t0 = 0;
    // readback
    struct Watch {
        bool on = false;
        const char* what = "";
        ULONGLONG t0 = 0, until = 0, peak_at = 0;
        float v0 = 0, vpeak = 0, z0 = 0, zpeak = 0;
        char st0[64] = {}, st1[64] = {};
    } speed_w, jump_w;
    uint32_t fires = 0;
    // legend
    hud_overlay::LegendIn::QuickRow rows[5]{};
    int nrows = 0;
    char title[48] = {};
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
    vise::Host(s.host).log(lvl, std::string("[skate] quick: ") + buf);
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
    for (const wchar_t* p = buf; *p; ++p)
        if (*p != L' ' && *p != L'\t') out += static_cast<char>(*p < 128 ? std::tolower(static_cast<int>(*p)) : '?');
    return out;
}

// SEH wrappers for the two runtime calls (no C++ objects in these frames)
bool call_add_velocity(SvAddVelocityFn f, void* rt, const SvVec3* dv, uint32_t flags, uint32_t& ret) noexcept {
    __try {
        ret = f(rt, dv, flags);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool call_set_difficulty(SvSetDifficultyLocalFn f, void* rt, uint32_t index, uint32_t& ret) noexcept {
    __try {
        ret = f(rt, index);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void resolve(HMODULE mod) {
    State& s = S();
    if (mod == s.mod) return;
    s.mod = mod;
    s.add_velocity = mod ? reinterpret_cast<SvAddVelocityFn>(GetProcAddress(mod, "sv_add_velocity")) : nullptr;
    s.set_difficulty = mod ? reinterpret_cast<SvSetDifficultyLocalFn>(GetProcAddress(mod, "sv_set_difficulty")) : nullptr;
    if (mod)
        logf(VISE_LOG_INFO, "runtime exports: sv_add_velocity %s (optional; SK8V boost branch runtime), sv_set_difficulty %s",
             s.add_velocity ? "FOUND" : "missing", s.set_difficulty ? "found" : "missing");
}

float hspeed(const SvOutput* o) {
    if (!o) return 0.0f;
    const float v = std::hypot(o->velocity.x, o->velocity.y);
    return std::isfinite(v) ? v : 0.0f;
}

bool set_difficulty(void* rt, uint32_t index, const char* why) {
    State& s = S();
    if (!s.set_difficulty || !rt || s.faulted) return false;
    uint32_t ret = 0;
    if (!call_set_difficulty(s.set_difficulty, rt, index, ret)) {
        s.faulted = true;
        logf(VISE_LOG_ERROR, "sv_set_difficulty(%u) faulted (%s): boosts off for this session", index, why);
        return false;
    }
    logf(VISE_LOG_INFO, "sv_set_difficulty(%u = %s) -> %u (%s)", index,
         index == 0 ? "easy" : index == 1 ? "normal" : index == 2 ? "hardcore" : index == 3 ? "motorized" : "?", ret, why);
    return ret != 0;
}

bool add_velocity(void* rt, const SvVec3& dv, const char* what) {
    State& s = S();
    if (!s.add_velocity || !rt || s.faulted) return false;
    uint32_t ret = 0;
    // 2026-12-14 (user): 0 = also in the air and on a rail (the runtime refuses bails, off-board and scripted states)
    if (!call_add_velocity(s.add_velocity, rt, &dv, 0u, ret)) {
        s.faulted = true;
        logf(VISE_LOG_ERROR, "sv_add_velocity faulted (%s): boosts off for this session", what);
        return false;
    }
    logf(VISE_LOG_INFO, "%s: sv_add_velocity(%.2f, %.2f, %.2f m/s) -> %u", what, dv.x, dv.y, dv.z, ret);
    return ret != 0;
}

void end_motor(void* rt, const char* why) {
    State& s = S();
    if (!s.motor_on) return;
    s.motor_on = false;
    s.motor_until = 0;
    if (!set_difficulty(rt, static_cast<uint32_t>(s.base_difficulty), why))
        logf(VISE_LOG_WARN, "speed boost: difficulty NOT restored to %d (%s; runtime %s)", s.base_difficulty, why,
             rt ? "refused / faulted" : "not live: a new runtime starts at easy");
}

void watch_begin(State::Watch& w, const char* what, const SvOutput* o, ULONGLONG now, int extra_ms) {
    w.on = true;
    w.what = what;
    w.t0 = now;
    w.until = now + static_cast<ULONGLONG>(extra_ms);
    w.v0 = w.vpeak = hspeed(o);
    w.z0 = w.zpeak = o ? o->skater_position.z : 0.0f;
    w.peak_at = now;
    std::snprintf(w.st0, sizeof(w.st0), "%s", o && o->state_utf8[0] ? o->state_utf8 : "?");
    w.st1[0] = 0;
}

void watch_tick(State::Watch& w, const SvOutput* o, bool riding, ULONGLONG now, bool height) {
    if (!w.on) return;
    if (riding && o) {
        const float v = hspeed(o), z = o->skater_position.z;
        if (!height && v > w.vpeak) w.vpeak = v, w.peak_at = now;
        if (height && std::isfinite(z) && z > w.zpeak) w.zpeak = z, w.peak_at = now;
        if (!w.st1[0] && o->state_utf8[0] && std::strcmp(o->state_utf8, w.st0) != 0)
            std::snprintf(w.st1, sizeof(w.st1), "%s", o->state_utf8);
    }
    if (!riding || now >= w.until) {
        w.on = false;
        const float vnow = riding ? hspeed(o) : 0.0f;
        if (height)
            logf(VISE_LOG_INFO, "%s result: height peak %+.2f m over the start at +%llu ms (start state '%s', next state "
                                "'%s', horizontal speed %.1f -> %.1f m/s)%s",
                 w.what, w.zpeak - w.z0, w.peak_at - w.t0, w.st0, w.st1[0] ? w.st1 : "(unchanged)", w.v0, vnow,
                 riding ? "" : " (watch cut: not riding)");
        else
            logf(VISE_LOG_INFO, "%s result: horizontal speed %.1f m/s at the press, peak %.1f m/s (%+.1f) at +%llu ms, "
                                "%.1f m/s after %llu ms (state '%s' -> '%s')%s",
                 w.what, w.v0, w.vpeak, w.vpeak - w.v0, w.peak_at - w.t0, vnow, now - w.t0, w.st0,
                 w.st1[0] ? w.st1 : "(unchanged)", riding ? "" : " (watch cut: not riding)");
    }
}

// Unit forward along the travel (velocity), else along the skater heading [guess: GTA heading, forward = (-sin, cos)].
SvVec3 forward_dir(const SvOutput* o, const char*& src) {
    const float vx = o->velocity.x, vy = o->velocity.y, v = std::hypot(vx, vy);
    if (std::isfinite(v) && v > 1.0f) return src = "travel", SvVec3{vx / v, vy / v, 0.0f};
    const float h = o->skater_heading_degrees * 0.017453293f;
    return src = "heading (slow)", SvVec3{-std::sin(h), std::cos(h), 0.0f};
}

bool airborne(const SvOutput* o) { return o && (std::strstr(o->state_utf8, "Air") || std::strstr(o->state_utf8, "Grind")); }

void fire_speed(const TickIn& in, ULONGLONG now) {
    State& s = S();
    const SpeedMethod m = s.speed_method == SpeedMethod::auto_ ? (s.add_velocity ? SpeedMethod::impulse
                                                                  : s.set_difficulty ? SpeedMethod::motor : SpeedMethod::push)
                                                               : s.speed_method;
    if (m == SpeedMethod::off) return logf(VISE_LOG_INFO, "speed boost: off (ini boost_speed_method=off)");
    if (now < s.speed_cd_until) return logf(VISE_LOG_INFO, "speed boost: cooldown, %llu ms left", s.speed_cd_until - now);
    if (!in.on_board) return logf(VISE_LOG_INFO, "speed boost: refused (not on the board, state '%s')", in.out->state_utf8);
    if (s.motor_on || s.push_t0) return logf(VISE_LOG_INFO, "speed boost: already running");
    // 2026-12-14 (user): impulse works in the air and on a rail; motor / push need the wheels down
    if (m != SpeedMethod::impulse && airborne(in.out))
        return logf(VISE_LOG_INFO, "speed boost: refused (state '%s': in the air / grinding)", in.out->state_utf8);
    bool ok = false;
    if (m == SpeedMethod::impulse) {
        const char* src = "";
        const SvVec3 f = forward_dir(in.out, src);
        const SvVec3 dv{f.x * s.speed_mps, f.y * s.speed_mps, 0.0f};
        ok = add_velocity(in.rt, dv, "speed boost (impulse)");
        if (ok) logf(VISE_LOG_INFO, "speed boost (impulse): +%.1f m/s along the %s", s.speed_mps, src);
    } else if (m == SpeedMethod::motor) {
        ok = set_difficulty(in.rt, 3, "speed boost: Skate 3 motorized mode on");
        if (ok) {
            s.motor_on = true;
            s.motor_until = now + static_cast<ULONGLONG>(s.speed_ms);
            logf(VISE_LOG_INFO, "speed boost (motor): Skate's motor drives toward MotorTopSpeed (90 km/h) for %d ms, then "
                                "difficulty %d again", s.speed_ms, s.base_difficulty);
        }
    } else {  // push
        s.push_t0 = now;
        ok = true;
        logf(VISE_LOG_INFO, "speed boost (push): %d synthetic A taps (Skate pushes)", s.push_taps);
    }
    if (!ok) return logf(VISE_LOG_WARN, "speed boost: not applied (method %s)",
                         m == SpeedMethod::impulse ? "impulse" : m == SpeedMethod::motor ? "motor" : "push");
    ++s.fires;
    s.speed_cd_until = now + static_cast<ULONGLONG>(s.speed_cd_ms);
    watch_begin(s.speed_w, m == SpeedMethod::impulse ? "speed boost (impulse)" : m == SpeedMethod::motor ? "speed boost (motor)"
                                                                                                         : "speed boost (push)",
                in.out, now, (m == SpeedMethod::motor ? s.speed_ms : 0) + s.readback_ms);
}

void fire_jump(const TickIn& in, ULONGLONG now) {
    State& s = S();
    const JumpMethod m = s.jump_method == JumpMethod::auto_ ? (s.add_velocity ? JumpMethod::impulse : JumpMethod::flick)
                                                            : s.jump_method;
    if (m == JumpMethod::off) return logf(VISE_LOG_INFO, "jump boost: off (ini boost_jump_method=off)");
    if (now < s.jump_cd_until) return logf(VISE_LOG_INFO, "jump boost: cooldown, %llu ms left", s.jump_cd_until - now);
    if (!in.on_board) return logf(VISE_LOG_INFO, "jump boost: refused (not on the board, state '%s')", in.out->state_utf8);
    if (m != JumpMethod::impulse && airborne(in.out))  // 2026-12-14 (user): the impulse works in the air / on a rail
        return logf(VISE_LOG_INFO, "jump boost: refused (state '%s': in the air / grinding)", in.out->state_utf8);
    if (s.flick_t0) return logf(VISE_LOG_INFO, "jump boost: already running");
    bool ok = false;
    if (m == JumpMethod::impulse) {
        ok = add_velocity(in.rt, SvVec3{0.0f, 0.0f, s.jump_mps}, "jump boost (impulse)");
    } else {
        s.flick_t0 = now;
        ok = true;
        logf(VISE_LOG_INFO, "jump boost (flick): synthetic right stick down %d ms, then up %d ms (a full ollie flick)",
             s.flick_crouch_ms, s.flick_pop_ms);
    }
    if (!ok) return logf(VISE_LOG_WARN, "jump boost: not applied");
    ++s.fires;
    s.jump_cd_until = now + static_cast<ULONGLONG>(s.jump_cd_ms);
    watch_begin(s.jump_w, m == JumpMethod::impulse ? "jump boost (impulse)" : "jump boost (flick)", in.out, now,
                s.flick_crouch_ms + s.flick_pop_ms + s.readback_ms);
}

const char* method_name(SpeedMethod m) {
    return m == SpeedMethod::off ? "off" : m == SpeedMethod::impulse ? "impulse" : m == SpeedMethod::motor ? "motor"
                                       : m == SpeedMethod::push ? "push" : "auto";
}
const char* method_name(JumpMethod m) {
    return m == JumpMethod::off ? "off" : m == JumpMethod::impulse ? "impulse" : m == JumpMethod::flick ? "flick" : "auto";
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    s.ini = ini;
    s.on = ini_num(ini, L"quick_menu", 1) != 0;
    s.page_reset = ini_num(ini, L"quick_page_reset", 1) != 0;
    const std::string sm = ini_str(ini, L"boost_speed_method", L"auto");
    s.speed_method = sm == "off" ? SpeedMethod::off : sm == "impulse" ? SpeedMethod::impulse : sm == "motor" ? SpeedMethod::motor
                     : sm == "push" ? SpeedMethod::push : SpeedMethod::auto_;
    const std::string jm = ini_str(ini, L"boost_jump_method", L"auto");
    s.jump_method = jm == "off" ? JumpMethod::off : jm == "impulse" ? JumpMethod::impulse : jm == "flick" ? JumpMethod::flick
                    : JumpMethod::auto_;
    s.speed_ms = std::clamp(static_cast<int>(ini_num(ini, L"boost_speed_ms", 1500)), 100, 10000);
    s.speed_cd_ms = std::clamp(static_cast<int>(ini_num(ini, L"boost_speed_cooldown_ms", 0)), 0, 60000);
    s.speed_mps = std::clamp(static_cast<float>(ini_num(ini, L"boost_speed_mps", 6)), 0.5f, 30.0f);
    s.base_difficulty = std::clamp(static_cast<int>(ini_num(ini, L"boost_base_difficulty", 0)), 0, 2);
    s.push_taps = std::clamp(static_cast<int>(ini_num(ini, L"boost_push_taps", 3)), 1, 10);
    s.jump_mps = std::clamp(static_cast<float>(ini_num(ini, L"boost_jump_mps", 25)), 0.5f, 40.0f);
    s.jump_cd_ms = std::clamp(static_cast<int>(ini_num(ini, L"boost_jump_cooldown_ms", 0)), 0, 60000);
    s.flick_crouch_ms = std::clamp(static_cast<int>(ini_num(ini, L"boost_flick_crouch_ms", 160)), 30, 1000);
    s.flick_pop_ms = std::clamp(static_cast<int>(ini_num(ini, L"boost_flick_pop_ms", 70)), 20, 500);
    s.readback_ms = std::clamp(static_cast<int>(ini_num(ini, L"boost_readback_ms", 2000)), 200, 10000);
    logf(VISE_LOG_INFO, "settings: quick_menu=%d quick_page_reset=%d, %d pages (Y = next page); speed boost %s (%d ms, "
                        "cooldown %d ms, %.1f m/s impulse, %d push taps, base difficulty %d); jump boost %s (%.1f m/s "
                        "impulse, flick %d + %d ms, cooldown %d ms); readback %d ms",
         s.on ? 1 : 0, s.page_reset ? 1 : 0, kPageCount, method_name(s.speed_method), s.speed_ms, s.speed_cd_ms,
         s.speed_mps, s.push_taps, s.base_difficulty, method_name(s.jump_method), s.jump_mps, s.flick_crouch_ms,
         s.flick_pop_ms, s.jump_cd_ms, s.readback_ms);
}

TickOut tick(const TickIn& in) {
    State& s = S();
    TickOut out;
    const ULONGLONG now = GetTickCount64();
    resolve(in.mod);
    const uint16_t b = in.buttons, pb = s.prev;
    s.prev = b;
    const uint16_t rise = static_cast<uint16_t>(b & ~pb);
    const bool lb_now = (b & kXLShoulder) != 0, lb_before = (pb & kXLShoulder) != 0;
    s.masked &= b;  // a masked face button is Skate's again once released

    // running boosts: end / restore first (also when riding stopped: the stop, a bail, the menu)
    if (s.motor_on && (!in.riding || !in.on_board || now >= s.motor_until))
        end_motor(in.rt, !in.riding ? "boost ended: not riding" : !in.on_board ? "boost ended: off the board / bail" : "boost time over");
    if (s.push_t0) {
        const ULONGLONG t = now - s.push_t0;
        const ULONGLONG cycle = 220, total = cycle * static_cast<ULONGLONG>(s.push_taps);
        if (!in.riding || !in.on_board || in.menu_open || t >= total) s.push_t0 = 0;
        else if (t % cycle < 110) out.add |= kXA;
    }
    if (s.flick_t0) {
        const ULONGLONG t = now - s.flick_t0;
        const ULONGLONG c = static_cast<ULONGLONG>(s.flick_crouch_ms), p = static_cast<ULONGLONG>(s.flick_pop_ms);
        if (!in.riding || in.menu_open || t >= c + p) {
            s.flick_t0 = 0;
        } else {
            out.rs_override = true;
            out.rs_x = 0;
            out.rs_y = t < c ? static_cast<int16_t>(-32767) : static_cast<int16_t>(32767);
        }
    }
    watch_tick(s.speed_w, in.out, in.riding, now, false);
    watch_tick(s.jump_w, in.out, in.riding, now, true);

    const bool active = s.on && in.riding && !in.menu_open && in.out;
    if (!lb_now && s.page_reset) s.page = 0;
    if (active && lb_now && lb_before) {
        const uint16_t edges = static_cast<uint16_t>(rise & (kFace | kXL3 | kXR3) & ~s.masked);
        for (uint16_t bit : {kXA, kXX, kXB, kXL3, kXR3}) {  // 2026-12-09: Y left to Skate (no page switch)
            if (!(edges & bit)) continue;
            s.masked |= bit;  // hidden from Skate until released (even after LB goes up)
            if (bit == kXY) {
                if (kPageCount > 1) {
                    s.page = (s.page + 1) % kPageCount;
                    logf(VISE_LOG_INFO, "LB + Y -> page %d/%d '%s'", s.page + 1, kPageCount, kPages[s.page].name);
                }
                continue;
            }
            const Page& pg = kPages[s.page];
            const Slot* slot = nullptr;
            for (const Slot& sl : pg.slots)
                if (sl.button == bit && sl.action != Action::none) slot = &sl;
            const char* bn = bit == kXA ? "A" : bit == kXX ? "X" : bit == kXL3 ? "L3" : bit == kXR3 ? "R3" : "B";
            if (!slot) {
                logf(VISE_LOG_INFO, "LB + %s on page '%s': free slot (masked, nothing)", bn, pg.name);
                continue;
            }
            logf(VISE_LOG_INFO, "LB + %s on page '%s' -> %s (state '%s', %.1f m/s)", bn, pg.name, slot->label,
                 in.out->state_utf8, hspeed(in.out));
            if (s.faulted && (slot->action == Action::speed_boost || slot->action == Action::jump_boost)) {
                logf(VISE_LOG_WARN, "boosts are off for this session (a runtime call faulted)");
                continue;
            }
            switch (slot->action) {
                case Action::speed_boost: fire_speed(in, now); break;
                case Action::jump_boost: fire_jump(in, now); break;
                case Action::camera: {  // atomic only; plugin_entry's cam_type_tick sends it and logs the readback
                    const int t = camera::g_type.load() ? 0 : 1;
                    camera::g_type.store(t);
                    logf(VISE_LOG_INFO, "LB + L3: camera -> %s", t ? "High" : "Low");
                    break;
                }
                case Action::gun: {  // atomic only; plugin_entry's gun::tick aims and fires
                    const bool on = !camera::g_gun.load();
                    camera::g_gun.store(on);
                    logf(VISE_LOG_INFO, "LB + B: gun mode %s", on ? "ON" : "off");
                    break;
                }
                case Action::stance: {  // atomic only; plugin_entry's stance_tick sends it (sv_set_stance)
                    const int t = camera::g_goofy.load() ? 0 : 1;
                    camera::g_goofy.store(t);
                    logf(VISE_LOG_INFO, "LB + R3: stance -> %s", t ? "goofy" : "regular");
                    break;
                }
                default: out.host = slot->action; break;
            }
        }
    }
    // 2026-12-11 lb-menu: the keys list (hud_overlay draws it as floating text on the right) is the same on foot and
    // riding; dim = grey (not available / not active), lit rows are white. The slots only act while riding (active).
    s.was_quick = s.on && lb_now && !in.menu_open;
    out.mask = s.masked;
    // menu open: the menu already feeds Skate a neutral pad; no synthetic input either
    if (in.menu_open) out.add = 0, out.rs_override = false;

    // legend rows (published by legend())
    s.nrows = 0;
    s.title[0] = 0;
    if (s.was_quick) {
        const Page& pg = kPages[s.page];
        for (const Slot& sl : pg.slots) {
            if (sl.action == Action::none || s.nrows >= 5) continue;
            hud_overlay::LegendIn::QuickRow& r = s.rows[s.nrows++];
            r = {};
            r.glyph = sl.button == kXA ? 'A' : sl.button == kXX ? 'X' : sl.button == kXB ? 'B'
                    : sl.button == kXL3 ? 'L' : sl.button == kXR3 ? 'R' : 'Y';
            std::snprintf(r.text, sizeof(r.text), "%s", sl.label);
            r.dim = !in.riding;
            if (sl.action == Action::camera)
                std::snprintf(r.text, sizeof(r.text), "Camera: %s", camera::g_type.load() ? "High" : "Low");
            if (sl.action == Action::stance)
                std::snprintf(r.text, sizeof(r.text), "Stance: %s", camera::g_goofy.load() ? "Goofy" : "Regular");
            if (sl.action == Action::gun) {
                const bool gun = camera::g_gun.load();
                std::snprintf(r.text, sizeof(r.text), "Aim gun: %s", gun ? "On" : "Off");
                r.dim = !in.riding || !gun;  // white while gun mode is on
            }
            const bool boost = sl.action == Action::speed_boost || sl.action == Action::jump_boost;
            if (boost && in.riding) {  // on foot: plain label, grey (no board note)
                const bool speed = sl.action == Action::speed_boost;
                const ULONGLONG cd = speed ? s.speed_cd_until : s.jump_cd_until;
                const int cd_ms = speed ? s.speed_cd_ms : s.jump_cd_ms;
                if (s.faulted) {
                    r.dim = true;
                    std::snprintf(r.text, sizeof(r.text), "%s (off)", sl.label);
                } else if (speed && s.motor_on) {
                    std::snprintf(r.text, sizeof(r.text), "%s: ON", sl.label);
                } else if (!in.on_board) {
                    r.dim = true;
                    std::snprintf(r.text, sizeof(r.text), "%s (on the board)", sl.label);
                } else if (now < cd && cd_ms > 0) {
                    r.dim = true;
                    std::snprintf(r.text, sizeof(r.text), "%s: wait %.1f s", sl.label, static_cast<double>(cd - now) / 1000.0);
                }
            }
        }
    }
    return out;
}

void legend(hud_overlay::LegendIn& li) {
    State& s = S();
    li.quick = s.nrows > 0;
    li.quick_n = s.nrows;
    std::snprintf(li.quick_title, sizeof(li.quick_title), "%s", s.title);
    for (int i = 0; i < s.nrows && i < 5; ++i) li.quick_rows[i] = s.rows[i];
}

bool boost_active() { return S().motor_on || S().push_t0 || S().flick_t0; }

float boost_mps(bool jump) { return jump ? S().jump_mps : S().speed_mps; }

void step_boost_mps(bool jump, int dir) {
    State& s = S();
    float& v = jump ? s.jump_mps : s.speed_mps;
    const float step = jump ? 5.0f : 1.0f, hi = jump ? 40.0f : 30.0f;  // hi = init's clamps
    v = std::clamp(v + static_cast<float>(dir) * step, step, hi);
    wchar_t b[32];
    std::swprintf(b, std::size(b), L"%g", v);
    const wchar_t* key = jump ? L"boost_jump_mps" : L"boost_speed_mps";
    const bool ok = !s.ini.empty() && WritePrivateProfileStringW(L"skate", key, b, s.ini.c_str()) != 0;
    logf(ok ? VISE_LOG_INFO : VISE_LOG_WARN, "Settings: %s boost -> %g m/s (%ls %s)", jump ? "jump" : "speed", v, key,
         ok ? "saved to the ini" : "NOT saved");
}
int page() { return S().page; }

void shutdown() {
    State& s = S();
    if (s.motor_on)
        logf(VISE_LOG_WARN, "unload with the speed boost's motorized difficulty still set (the runtime keeps it until a "
                            "new runtime starts)");
    logf(VISE_LOG_INFO, "shutdown: %u boosts fired", s.fires);
}

}  // namespace quickmenu
