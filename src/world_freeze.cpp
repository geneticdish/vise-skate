// vise-skate: the world stops while a replay plays. See world_freeze.hpp; bookkeeping in world_freeze_core.hpp.
//
// Natives ([vise-doc] = VISE docs natives-verified-1.0.2.1 / re-deep rows, [game] = used by this plugin already):
//   via VISE's vise::game::World (vise_game.hpp): MISC::SET_TIME_SCALE (set_time_scale, clamped to
//   kMinSafeTimeScale..1) and CLOCK::SET_CLOCK_TIME (set_clock_time, no skip event); MISC::_GET_SCRIPT_TIME_SCALE and
//   CLOCK::GET_CLOCK_* through its NativeInvoker::try_call;
//   ENTITY::FREEZE_ENTITY_POSITION 0x294E68AB82610485 (h, b) [game: player hold, board, ramps];
//   ENTITY::IS_ENTITY_FROZEN 0xA848BFF0F7C2B682 (h -> b) [game: world_dynamic body flags];
//   ENTITY::IS_ENTITY_A_MISSION_ENTITY 0xB24B442EEC7E6F09, PED::IS_PED_IN_ANY_VEHICLE 0xE2DA35F466854298 (h, b),
//   PED::IS_PED_RAGDOLL 0xA7E3A4AAB81B1688, PED::IS_PED_DEAD_OR_DYING 0x7736AFC7CCE82124 (h, b),
//   ENTITY::GET_ENTITY_VELOCITY 0x27306B56B7FA2D4E (h, -1), ENTITY::SET_ENTITY_VELOCITY 0x91692E90E3664484
//   [game: reactions.cpp]; ENTITY::GET_ENTITY_MODEL 0x6DEF2C9A2589560C [game]; PLAYER::GET_PLAYERS_LAST_VEHICLE
//   0xF4F4E615D069188D (-> h) [vise-doc natives-verified]; the nearby lists through dynamic::nearby [game]; recovery
//   puts poses back with SET_ENTITY_COORDS_NO_OFFSET 0x53E25C7ADC65CCAE (no overlap clear) and SET_ENTITY_ROTATION
//   0x0121BBE16337CEB2 (order 2, false) as world_replay.cpp.
#include "world_freeze.hpp"

#include "perf.hpp"
#include "skeleton.hpp"       // skel::sim_time_scale: the cloth job's dt follows the freeze's time scale
#include "world_dynamic.hpp"  // dynamic::nearby (the game's nearby lists), dynamic::keep_claimed
#include "world_freeze_core.hpp"

#include <vise_game.hpp>  // vise::game::World: time scale and clock

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace wfreeze {
namespace {

static_assert(kFrozenScale == vise::game::World::kMinSafeTimeScale, "the freeze runs at VISE's lowest safe time scale");

namespace nh {
constexpr uint64_t FREEZE_ENTITY_POSITION = 0x294E68AB82610485ull;
constexpr uint64_t IS_ENTITY_FROZEN = 0xA848BFF0F7C2B682ull;
constexpr uint64_t IS_ENTITY_A_MISSION_ENTITY = 0xB24B442EEC7E6F09ull;
constexpr uint64_t IS_PED_IN_ANY_VEHICLE = 0xE2DA35F466854298ull;
constexpr uint64_t IS_PED_RAGDOLL = 0xA7E3A4AAB81B1688ull;
constexpr uint64_t IS_PED_DEAD_OR_DYING = 0x7736AFC7CCE82124ull;
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;
constexpr uint64_t GET_ENTITY_VELOCITY = 0x27306B56B7FA2D4Eull;
constexpr uint64_t SET_ENTITY_VELOCITY = 0x91692E90E3664484ull;
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;
constexpr uint64_t GET_PLAYERS_LAST_VEHICLE = 0xF4F4E615D069188Dull;
constexpr uint64_t SET_ENTITY_COORDS_NO_OFFSET = 0x53E25C7ADC65CCAEull;
constexpr uint64_t SET_ENTITY_ROTATION = 0x0121BBE16337CEB2ull;
}  // namespace nh

const vise_host_api_v1* g_host = nullptr;
std::wstring g_data_dir;
std::wstring g_recovery_file;
Proc g_this_process;
bool g_recovered = false;
int g_recover_tries = 0;
Book g_book;
uint32_t g_clock_sets = 0, g_scale_sets = 0;
ULONGLONG g_since = 0;
float g_scale_owed = NAN;  // a time scale a release sent and the game did not take (re-sent by recover)
int g_scale_owed_sends = 0;

double ms_since(int64_t t0) {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return static_cast<double>(perf::now() - t0) * 1000.0 / static_cast<double>(f.QuadPart ? f.QuadPart : 1);
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    if (!g_host) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(g_host).log(lvl, std::string("[skate] freeze: ") + buf);
}
#define FLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define FLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

vise::game::World world() { return vise::game::World(g_host); }

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(g_host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            FLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}

bool ent_bool(uint64_t hash, const vise::NativeHandle& h, const char* what) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(hash, c, what) && c.return_bool(0);
}

vise::Vec3 v3(uint64_t hash, const vise::NativeHandle& h, bool coords, const char* what) {
    vise::NativeCall c;
    c.push_handle(h);
    if (coords) c.push_bool(false);
    else c.push_i32(-1);  // GET_ENTITY_VELOCITY: -1 = the root
    return nat(hash, c, what) ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}

uint64_t model_of(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(nh::GET_ENTITY_MODEL, c, "GET_ENTITY_MODEL") ? c.return_u64(0) : 0;
}

// The same entity as `model` says (a model of 0, or a failed read: existence alone; same_identity).
bool same_entity(const vise::NativeHandle& h, uint64_t model) {
    if (!ent_bool(nh::DOES_ENTITY_EXIST, h, "DOES_ENTITY_EXIST")) return false;
    return !model || same_identity(model, model_of(h));
}

// For recover(): 1 the same entity, 0 not (gone or another model), -1 the natives did not answer (retry later).
int same_entity_checked(const vise::NativeHandle& h, uint64_t model) {
    vise::NativeCall c;
    c.push_handle(h);
    if (vise::Host(g_host).invoke_native(nh::DOES_ENTITY_EXIST, c) != VISE_OK) return -1;
    if (!c.return_bool(0)) return 0;
    return !model || same_identity(model, model_of(h)) ? 1 : 0;
}

vise::NativeHandle last_vehicle() {
    vise::NativeCall c;
    return nat(nh::GET_PLAYERS_LAST_VEHICLE, c, "GET_PLAYERS_LAST_VEHICLE") ? c.return_handle(0) : vise::NativeHandle{};
}

bool freeze(const vise::NativeHandle& h, bool on) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_bool(on);
    return nat(nh::FREEZE_ENTITY_POSITION, c, "FREEZE_ENTITY_POSITION");
}

void set_scale(float v) {
    if (world().set_time_scale(v)) ++g_scale_sets;
}

// Reads through the SDK's invoker with try_call: World::script_time_scale / clock_time give 0 for a failed call, and a
// clock of 00:00:00 read by mistake would be held and set.
float read_scale() {
    const auto v = vise::game::NativeInvoker(g_host).try_call<float>(vise::natives::MISC::_GET_SCRIPT_TIME_SCALE);
    return v ? *v : NAN;
}

int clock_part(uint64_t hash) {
    const auto v = vise::game::NativeInvoker(g_host).try_call<int32_t>(hash);
    return v ? *v : -1;
}

Clock read_clock() {
    namespace ck = vise::natives::CLOCK;
    return {clock_part(ck::GET_CLOCK_HOURS), clock_part(ck::GET_CLOCK_MINUTES), clock_part(ck::GET_CLOCK_SECONDS)};
}

void set_clock(const Clock& k) {
    if (world().set_clock_time(k.h, k.m, k.s, false)) ++g_clock_sets;
}

void put_pose(const vise::NativeHandle& h, const float p[3], const float r[3]) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_vec3({p[0], p[1], p[2]});
    c.push_bool(false);
    c.push_bool(false);  // never the overlap clear (it deletes cars)
    c.push_bool(false);
    c.push_f32(-1.0f);
    nat(nh::SET_ENTITY_COORDS_NO_OFFSET, c, "SET_ENTITY_COORDS_NO_OFFSET");
    vise::NativeCall q;
    q.push_handle(h);
    q.push_vec3({r[0], r[1], r[2]});
    q.push_i32(2);
    q.push_bool(false);
    nat(nh::SET_ENTITY_ROTATION, q, "SET_ENTITY_ROTATION");
}

Facts facts_of(const vise::NativeHandle& h, uint8_t kind, const vise::NativeHandle& player, const vise::NativeHandle& own,
               const vise::Vec3& at) {
    Facts f;
    f.lo = h.lo, f.hi = h.hi, f.kind = kind;
    f.player = h.lo == player.lo && h.hi == player.hi;
    f.own_vehicle = own.valid() && h.lo == own.lo && h.hi == own.hi;
    f.exists = ent_bool(nh::DOES_ENTITY_EXIST, h, "DOES_ENTITY_EXIST");
    if (!f.exists || f.player || f.own_vehicle) return f;
    f.model = model_of(h);
    f.frozen = ent_bool(nh::IS_ENTITY_FROZEN, h, "IS_ENTITY_FROZEN");
    f.mission = ent_bool(nh::IS_ENTITY_A_MISSION_ENTITY, h, "IS_ENTITY_A_MISSION_ENTITY");
    f.claimed = f.mission && dynamic::keep_claimed(h);
    if (kind == kPed) {
        vise::NativeCall c;  // IS_PED_IN_ANY_VEHICLE(h, false, false, true): as plugin_entry's in-vehicle test
        c.push_handle(h);
        c.push_bool(false);
        c.push_bool(false);
        c.push_bool(true);
        f.in_vehicle = nat(nh::IS_PED_IN_ANY_VEHICLE, c, "IS_PED_IN_ANY_VEHICLE") && c.return_bool(0);
        vise::NativeCall d;
        d.push_handle(h);
        d.push_bool(true);
        f.dead = nat(nh::IS_PED_DEAD_OR_DYING, d, "IS_PED_DEAD_OR_DYING") && d.return_bool(0);
        f.ragdoll = ent_bool(nh::IS_PED_RAGDOLL, h, "IS_PED_RAGDOLL");
    }
    const vise::Vec3 p = v3(nh::GET_ENTITY_COORDS, h, true, "GET_ENTITY_COORDS");
    f.dist = std::sqrt((p.x - at.x) * (p.x - at.x) + (p.y - at.y) * (p.y - at.y) + (p.z - at.z) * (p.z - at.z));
    if (kind == kVehicle) {
        const vise::Vec3 v = v3(nh::GET_ENTITY_VELOCITY, h, false, "GET_ENTITY_VELOCITY");
        f.vel[0] = v.x, f.vel[1] = v.y, f.vel[2] = v.z;
    }
    return f;
}

// ---- recovery file ----
Recovery g_recovery_record;  // held while engaged

void write_file() {
    if (g_recovery_file.empty()) return;
    std::ofstream o(g_recovery_file, std::ios::binary | std::ios::trunc);
    if (o) o << to_text(g_recovery_record);
    if (!o) FLOGW("could not write the recovery file (a fault mid-replay would leave the world slowed until the game's "
                  "scripts reset it)");
}

void delete_file() {
    if (!g_recovery_file.empty()) DeleteFileW(g_recovery_file.c_str());
}

uint64_t filetime_u64(const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

// The creation time of the process running with `pid` now (0: none, or it has exited).
uint64_t running_created(uint32_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;  // gone (or not ours to open: then its creation time is unknown and the file counts as dead)
    uint64_t out = 0;
    DWORD code = 0;
    FILETIME c{}, e{}, k{}, u{};
    if (GetExitCodeProcess(h, &code) && code == STILL_ACTIVE && GetProcessTimes(h, &c, &e, &k, &u)) out = filetime_u64(c);
    CloseHandle(h);
    return out;
}

// The scale a release owes, sent again while the read-back still answers the freeze's value, at most kRecoverTries
// ticks: a mission or a menu may hold that value on purpose. A read that answers nothing trusts the send.
void pay_owed_scale() {
    if (!std::isfinite(g_scale_owed) || g_book.engaged) return;
    set_scale(g_scale_owed);
    ++g_scale_owed_sends;
    const float now = read_scale();
    if (left_frozen(now) && g_scale_owed_sends < kRecoverTries) return;  // next tick
    if (left_frozen(now))
        FLOGW("the time scale still reads %.3f after %d sends of %.3f: given up", now, g_scale_owed_sends,
              g_scale_owed);
    else
        FLOGI("time scale %.3f put back after the release could not (reads %.3f)", g_scale_owed, now);
    g_scale_owed = NAN;
}

std::wstring widen_ascii(const std::string& s) { return std::wstring(s.begin(), s.end()); }

// The other processes' files (no natives): a second game instance's file stays, a dead one's goes.
void sweep_other_files() {
    if (g_data_dir.empty()) return;
    WIN32_FIND_DATAW fd{};
    HANDLE f = FindFirstFileW((g_data_dir + L"\\replay-freeze-*.txt").c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return;
    uint32_t removed = 0, left = 0;
    do {
        std::string name;
        for (const wchar_t* w = fd.cFileName; *w; ++w) name.push_back(*w < 128 ? static_cast<char>(*w) : '?');
        Proc p;
        if (!parse_file_name(name, p)) continue;
        const uint64_t created_now = p == g_this_process ? g_this_process.created : running_created(p.pid);
        switch (file_action(p, g_this_process, created_now)) {
            case FileAction::recover: break;
            case FileAction::leave: ++left; break;
            case FileAction::remove: DeleteFileW((g_data_dir + L"\\" + fd.cFileName).c_str()), ++removed; break;
        }
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    if (removed || left)
        FLOGI("recovery: %u freeze files of game processes that are gone deleted, %u of a running game instance left "
              "alone", removed, left);
}
}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& dir) {
    g_host = host;
    g_data_dir = dir;
    g_this_process.pid = GetCurrentProcessId();
    FILETIME c{}, e{}, k{}, u{};
    g_this_process.created = GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u) ? filetime_u64(c) : 0;
    g_recovery_file = dir.empty() ? std::wstring() : dir + L"\\" + widen_ascii(file_name(g_this_process));
    g_recovered = false;
    g_recover_tries = 0;
}

void recover() {
    if (!g_host) return;
    pay_owed_scale();
    if (g_recovered) return;
    if (g_recover_tries == 0) sweep_other_files();
    ++g_recover_tries;
    Recovery r;
    bool have = false;
    if (!g_recovery_file.empty()) {
        std::ifstream in(g_recovery_file, std::ios::binary);
        if (in) {
            std::stringstream ss;
            ss << in.rdbuf();
            have = from_text(ss.str(), r);
        }
    }
    // natives answer? (a loading state may refuse them: try again on a later tick, a bounded number of times)
    const float now = read_scale();
    auto later = [&](const char* why) {
        if (g_recover_tries < kRecoverTries) return;  // next tick
        g_recovered = true;
        FLOGW("recovery: gave up after %d ticks (%s); the file stays for the next load", g_recover_tries, why);
    };
    if (!std::isfinite(now)) return later("_GET_SCRIPT_TIME_SCALE does not answer");
    if (!have) {
        g_recovered = true;
        if (!g_book.engaged) skel::sim_time_scale(1.0f);  // no freeze of ours runs after a load
        if (!g_recovery_file.empty()) DeleteFileW(g_recovery_file.c_str());  // empty or unreadable
        if (left_frozen(now)) {
            set_scale(1.0f);
            FLOGW("recovery: the script time scale read %.3f (the freeze's own value) after a load: set back to 1.0", now);
        }
        return;
    }
    // every entity is checked before anything is changed, so a refused native leaves the file for a retry
    std::vector<int> pose_ok, held_ok;
    for (const Back& b : r.poses) {
        const int v = same_entity_checked({b.lo, b.hi}, b.model);
        if (v < 0) return later("DOES_ENTITY_EXIST does not answer");
        pose_ok.push_back(v);
    }
    for (const Held& e : r.held) {
        const int v = same_entity_checked({e.lo, e.hi}, e.model);
        if (v < 0) return later("DOES_ENTITY_EXIST does not answer");
        held_ok.push_back(v);
    }
    uint32_t posed = 0, let_go = 0, gone = 0;
    for (size_t i = 0; i < r.poses.size(); ++i) {
        if (!pose_ok[i]) continue;
        put_pose({r.poses[i].lo, r.poses[i].hi}, r.poses[i].p, r.poses[i].r);
        ++posed;
    }
    for (size_t i = 0; i < r.held.size(); ++i) {
        if (!held_ok[i]) {
            ++gone;
            continue;
        }
        freeze({r.held[i].lo, r.held[i].hi}, false);
        ++let_go;
    }
    if (left_frozen(now)) set_scale(r.scale);
    if (!g_book.engaged) skel::sim_time_scale(1.0f);
    g_recovered = true;
    DeleteFileW(g_recovery_file.c_str());  // only now: its natives ran
    FLOGW("recovery (after %d ticks): a replay freeze was left behind (the plugin faulted or was unloaded mid-replay): "
          "%u vehicles back at their live pose, %u entities let go (no velocity: they start from rest), %u gone or "
          "another model; time scale %.3f -> %.3f",
          g_recover_tries, posed, let_go, gone, now, left_frozen(now) ? r.scale : now);
}

bool engaged() { return g_book.engaged; }

void engage(const vise::NativeHandle& player, const char* why, const std::vector<Ent>& recorded) {
    if (g_book.engaged || !g_host) return;
    const int64_t t0 = perf::now();
    const vise::Vec3 at = v3(nh::GET_ENTITY_COORDS, player, true, "GET_ENTITY_COORDS");
    std::vector<vise::NativeHandle> vehs, peds;
    const bool listed = std::isfinite(at.x + at.y + at.z) &&
                        (dynamic::nearby(player, false, vehs) | dynamic::nearby(player, true, peds));
    const vise::NativeHandle own = last_vehicle();
    std::vector<Facts> facts;
    facts.reserve(vehs.size() + peds.size() + recorded.size());
    for (const auto& h : vehs) facts.push_back(facts_of(h, kVehicle, player, own, at));
    for (const auto& h : peds) facts.push_back(facts_of(h, kPed, player, own, at));
    uint32_t reused = 0;
    for (const Ent& e : recorded) {
        Facts f = facts_of(e.h, kVehicle, player, own, at);
        if (f.exists && e.model && f.model && f.model != e.model) {  // the handle names another entity now
            ++reused;
            continue;
        }
        f.recorded = true;
        facts.push_back(f);
    }
    Plan p = plan(std::move(facts), kRadius, kCap);
    uint32_t held = 0, cars = 0;
    for (const Held& h : p.hold) {
        if (!freeze({h.lo, h.hi}, true)) continue;
        ++held;
        cars += h.kind == kVehicle;
    }
    const float before = std::isfinite(g_scale_owed) ? g_scale_owed : read_scale();
    g_scale_owed = NAN;
    const Clock clock = read_clock();
    g_book.engage(p, before, clock);
    g_clock_sets = g_scale_sets = 0;
    g_since = GetTickCount64();
    set_scale(kFrozenScale);
    const float now = read_scale();
    // the cloth job's dt from now on (this frame's was timed before the SET_TIME_SCALE: skel refuses that one)
    skel::sim_time_scale(cloth_scale(now));
    static bool told_off = false;
    if (!told_off && !skel::sim_running()) {
        told_off = true;
        FLOGW("the cloth job hook is not running (garm_sim_hook off, not installed, or switched off after faults): "
              "clothes and hair step with the slowed time scale during this replay (logged once)");
    }
    char skipped[320] = {};
    size_t n = 0;
    for (size_t i = 1; i < static_cast<size_t>(Verdict::count); ++i)
        if (p.counts[i] && n < sizeof(skipped))
            n += static_cast<size_t>(std::snprintf(skipped + n, sizeof(skipped) - n, "%s%u %s", n ? ", " : "", p.counts[i],
                                                   verdict_name(static_cast<Verdict>(i))));
    if (reused && n < sizeof(skipped))
        n += static_cast<size_t>(std::snprintf(skipped + n, sizeof(skipped) - n, "%s%u recorded handles naming another "
                                               "model now", n ? ", " : "", reused));
    // g_book keeps only the entities FREEZE_ENTITY_POSITION accepted
    if (held != g_book.held.size()) {
        std::vector<Held> ok;
        for (const Held& h : g_book.held)
            if (ent_bool(nh::IS_ENTITY_FROZEN, {h.lo, h.hi}, "IS_ENTITY_FROZEN")) ok.push_back(h);
        g_book.held = std::move(ok);
    }
    g_recovery_record = Recovery{};
    g_recovery_record.pid = g_this_process.pid;
    g_recovery_record.created = g_this_process.created;
    g_recovery_record.scale = g_book.scale_before;
    g_recovery_record.held = g_book.held;
    write_file();
    FLOGI("engaged (%s): time scale %.3f -> %.3f (read back %.3f; restores %.3f), clock %02d:%02d:%02d held; %u held "
          "still (%u vehicles, %u peds) of %zu vehicles + %zu peds listed + %zu recorded vehicles%s; skipped: %s; "
          "%.2f ms",
          why, before, kFrozenScale, now, g_book.scale_before, clock.h, clock.m, clock.s, held, cars, held - cars,
          vehs.size(), peds.size(), recorded.size(), listed ? "" : " (nearby lists unreadable)", n ? skipped : "none", ms_since(t0));
    if (std::isfinite(now) && std::fabs(now - kFrozenScale) > 1e-4f)
        FLOGW("the script time scale reads %.3f after SET_TIME_SCALE(%.2f): the game's time-scale lock may be set; only "
              "the held entities stand still", now, kFrozenScale);
}

std::vector<Ent> held_vehicles() {
    std::vector<Ent> out;
    for (const Held& h : g_book.held)
        if (h.kind == kVehicle) out.push_back({{h.lo, h.hi}, h.model});
    return out;
}

void persist(const std::vector<LivePose>& posed) {
    if (!g_book.engaged) return;
    g_recovery_record.poses.clear();
    for (const LivePose& lp : posed) {
        Back b;
        b.lo = lp.e.h.lo, b.hi = lp.e.h.hi, b.model = lp.e.model;
        for (int i = 0; i < 3; ++i) b.p[i] = lp.p[i], b.r[i] = lp.r[i];
        g_recovery_record.poses.push_back(b);
    }
    write_file();
}

void tick() {
    if (!g_book.engaged) return;
    set_scale(kFrozenScale);  // other scripts share the channel
    const Clock now = read_clock();
    if (clock_moved(g_book.clock, now)) set_clock(g_book.clock);
}

void release(const char* why) {
    if (!g_book.engaged) return;
    const int64_t t0 = perf::now();
    const float scale = g_book.scale_before;
    const Clock clock = g_book.clock;
    const std::vector<Held> held = g_book.release();
    skel::sim_time_scale(1.0f);  // the cloth job's own dt again
    uint32_t back = 0, gone = 0, vel = 0;
    for (const Held& h : held) {
        const vise::NativeHandle e{h.lo, h.hi};
        if (!same_entity(e, h.model)) {
            ++gone;
            continue;
        }
        freeze(e, false);
        ++back;
        if (h.restore_velocity) {
            vise::NativeCall c;
            c.push_handle(e);
            c.push_vec3({h.vel[0], h.vel[1], h.vel[2]});
            vel += nat(nh::SET_ENTITY_VELOCITY, c, "SET_ENTITY_VELOCITY");
        }
    }
    set_scale(scale);
    if (const float now = read_scale(); left_frozen(now)) {
        g_scale_owed = scale;
        g_scale_owed_sends = 0;
        FLOGW("the time scale did not go back to %.3f (reads %.3f): sent again on the next ticks, at most %d", scale,
              now, kRecoverTries);
    }
    if (clock.valid()) set_clock(clock);
    g_recovery_record = Recovery{};
    delete_file();
    FLOGI("released (%s) after %.1f s: time scale %.3f, clock %02d:%02d:%02d (held by %u sets); %u let go (%u velocities "
          "back), %u gone or another model meanwhile; %.2f ms",
          why, static_cast<double>(GetTickCount64() - g_since) / 1000.0, scale, clock.h, clock.m, clock.s,
          g_clock_sets > 0 ? g_clock_sets - 1 : 0, back, vel, gone, ms_since(t0));
}

void on_unload() {
    skel::sim_time_scale(1.0f);
    if (g_book.engaged)
        FLOGW("unload during a replay: natives can't run here, so the world stays slowed (time scale %.2f) and %zu "
              "entities frozen until the plugin loads again in this game session: its first tick reads the recovery "
              "file and lets them go (a game restart clears it all anyway)",
              kFrozenScale, g_book.held.size());
}

}  // namespace wfreeze
