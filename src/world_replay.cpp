// vise-skate: world replay. See world_replay.hpp; the ring and the pose at a tick are world_replay_core.hpp.
//
// Natives ([vise-doc] = VISE docs natives-verified-1.0.2.1 rows, [game] = used by this plugin already):
//   ENTITY::GET_ENTITY_COORDS 0x6C660BB25792A0F9 (h, b -> v3), DOES_ENTITY_EXIST 0xD1F0E9882BD42914 [game];
//   ENTITY::GET_ENTITY_ROTATION 0x3CD34B701F635079 (h, i32 order -> v3) and SET_ENTITY_ROTATION 0x0121BBE16337CEB2
//   (h, v3, i32 order, b) [vise-doc; game: board.cpp, ramps.cpp, order 2];
//   ENTITY::SET_ENTITY_COORDS_NO_OFFSET 0x53E25C7ADC65CCAE (h, v3, b, b, b, f32) [vise-doc; game: the ped, all
//   bools false: the 2nd runs the game's teleport overlap clear, which deletes cars];
//   ENTITY::IS_ENTITY_A_MISSION_ENTITY 0xB24B442EEC7E6F09 [game]; ENTITY::GET_ENTITY_MODEL 0x6DEF2C9A2589560C (h -> u64)
//   [game: world_dynamic handle_resolves]; PLAYER::GET_PLAYERS_LAST_VEHICLE 0xF4F4E615D069188D (-> h) [vise-doc
//   natives-verified; vise-menu clear-area excludes it the same way].
// SET_ENTITY_ROTATION (ent, vec3, order 2, false): VISE docs re-deep/vehicles-driving-traffic-1.0.2.1.md (called in
// game; it zeroes a vehicle's velocity, which the freeze holds at 0 anyway and gives back at its release).
// Not hidden before their first sample: SET_ENTITY_VISIBLE on a vehicle leaves its occupants floating.
#include "world_replay.hpp"

#include "perf.hpp"
#include "world_dynamic.hpp"  // dynamic::nearby, dynamic::keep_claimed
#include "world_replay_core.hpp"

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
#include <map>
#include <string>
#include <vector>

namespace wreplay {
namespace {

namespace nh {
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;
constexpr uint64_t GET_ENTITY_ROTATION = 0x3CD34B701F635079ull;
constexpr uint64_t SET_ENTITY_ROTATION = 0x0121BBE16337CEB2ull;
constexpr uint64_t SET_ENTITY_COORDS_NO_OFFSET = 0x53E25C7ADC65CCAEull;
constexpr uint64_t IS_ENTITY_A_MISSION_ENTITY = 0xB24B442EEC7E6F09ull;
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;
constexpr uint64_t GET_PLAYERS_LAST_VEHICLE = 0xF4F4E615D069188Dull;
}  // namespace nh

// Posing: at most this much game-thread time a frame in the setters (SET_ENTITY_COORDS_NO_OFFSET /
// SET_ENTITY_ROTATION); the identity reads before each put are cheap (VISE docs re-deep entity-lifecycle section 6:
// DOES_ENTITY_EXIST 0.05 us, GET_ENTITY_MODEL 0.06 us) and not counted. What is left goes first next frame (round
// robin) with the pose of that frame's tick, so nothing lags behind.
constexpr double kPoseBudgetUs = 350.0;

const vise_host_api_v1* g_host = nullptr;
Ring g_ring;
uint64_t g_last_ms = 0, g_last_tick = 0;
bool g_any = false;
// the replay that plays
bool g_active = false;
std::vector<Saved> g_set;
std::size_t g_put_cursor = 0;
double g_posed_tick = -1.0;
bool g_deferred = false;  // the last frame ran out of budget: go on even if the shown frame stands
uint32_t g_frames = 0, g_skipped_gone = 0, g_same_tick = 0, g_puts = 0, g_put_rot = 0, g_deferrals = 0;
double g_pose_us = 0, g_pose_max_us = 0;
// recorder cost (logged once a minute while riding)
double g_rec_us = 0, g_rec_max_us = 0;
uint32_t g_rec_n = 0, g_rec_vehicles = 0;
ULONGLONG g_rec_log = 0;

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    if (!g_host) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(g_host).log(lvl, std::string("[skate] world replay: ") + buf);
}
#define WLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define WLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

double us_since(int64_t t0) {
    static LARGE_INTEGER f = [] {
        LARGE_INTEGER q;
        QueryPerformanceFrequency(&q);
        return q;
    }();
    return static_cast<double>(perf::now() - t0) * 1e6 / static_cast<double>(f.QuadPart ? f.QuadPart : 1);
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(g_host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            WLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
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

uint64_t model_of(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(nh::GET_ENTITY_MODEL, c, "GET_ENTITY_MODEL") ? c.return_u64(0) : 0;
}

// The same entity as `model` says (DOES_ENTITY_EXIST + GET_ENTITY_MODEL; model 0: existence alone).
bool same_entity(const vise::NativeHandle& h, uint64_t model) {
    if (!ent_bool(nh::DOES_ENTITY_EXIST, h, "DOES_ENTITY_EXIST")) return false;
    return !model || same_model(model, model_of(h));
}

vise::NativeHandle last_vehicle() {
    vise::NativeCall c;
    return nat(nh::GET_PLAYERS_LAST_VEHICLE, c, "GET_PLAYERS_LAST_VEHICLE") ? c.return_handle(0) : vise::NativeHandle{};
}

bool read_pose(const vise::NativeHandle& h, Pose& out) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_bool(false);
    if (!nat(nh::GET_ENTITY_COORDS, c, "GET_ENTITY_COORDS")) return false;
    const vise::Vec3 p = c.return_vec3(0);
    vise::NativeCall r;
    r.push_handle(h);
    r.push_i32(2);
    if (!nat(nh::GET_ENTITY_ROTATION, r, "GET_ENTITY_ROTATION")) return false;
    const vise::Vec3 q = r.return_vec3(0);
    out.p[0] = p.x, out.p[1] = p.y, out.p[2] = p.z;
    out.r[0] = q.x, out.r[1] = q.y, out.r[2] = q.z;
    return out.finite();
}

void put(const vise::NativeHandle& h, const Pose& p, bool pos, bool rot) {
    if (pos) {
        vise::NativeCall c;
        c.push_handle(h);
        c.push_vec3({p.p[0], p.p[1], p.p[2]});
        c.push_bool(false);
        c.push_bool(false);  // never the overlap clear (it deletes cars)
        c.push_bool(false);
        c.push_f32(-1.0f);
        nat(nh::SET_ENTITY_COORDS_NO_OFFSET, c, "SET_ENTITY_COORDS_NO_OFFSET");
    }
    if (rot) {
        vise::NativeCall r;
        r.push_handle(h);
        r.push_vec3({p.r[0], p.r[1], p.r[2]});
        r.push_i32(2);
        r.push_bool(false);
        nat(nh::SET_ENTITY_ROTATION, r, "SET_ENTITY_ROTATION");
    }
}

bool same(const vise::NativeHandle& a, const vise::NativeHandle& b) { return a.lo == b.lo && a.hi == b.hi; }

}  // namespace

void init(const vise_host_api_v1* host) { g_host = host; }

void clear() {
    g_ring.clear();
    g_any = false;
}

void record(const vise::NativeHandle& player, uint64_t tick, uint64_t oldest, const vise::Vec3& at) {
    if (!g_host || g_active || !std::isfinite(at.x + at.y + at.z)) return;
    const ULONGLONG now = GetTickCount64();
    if (!due(now, g_last_ms, tick, g_last_tick, g_any)) return;
    perf::Scope sc(perf::kReplay);
    const int64_t t0 = perf::now();
    g_last_ms = now, g_last_tick = tick, g_any = true;
    std::vector<vise::NativeHandle> vehs;
    dynamic::nearby(player, false, vehs);
    const vise::NativeHandle own = vehs.empty() ? vise::NativeHandle{} : last_vehicle();
    std::vector<Candidate> c;
    c.reserve(vehs.size());
    for (const auto& h : vehs) {
        if (own.valid() && same(h, own)) continue;  // the player's own vehicle is never posed
        Candidate x;
        x.key = {h.lo, h.hi};
        if (!ent_bool(nh::DOES_ENTITY_EXIST, h, "DOES_ENTITY_EXIST")) continue;
        if (ent_bool(nh::IS_ENTITY_A_MISSION_ENTITY, h, "IS_ENTITY_A_MISSION_ENTITY") && !dynamic::keep_claimed(h)) continue;
        x.model = model_of(h);
        if (!read_pose(h, x.pose)) continue;
        ++g_rec_vehicles;
        const float dx = x.pose.p[0] - at.x, dy = x.pose.p[1] - at.y, dz = x.pose.p[2] - at.z;
        x.dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        c.push_back(x);
    }
    g_ring.add(tick, pick(std::move(c)), oldest);
    const double us = us_since(t0);
    g_rec_us += us, ++g_rec_n;
    if (us > g_rec_max_us) g_rec_max_us = us;
    if (now >= g_rec_log) {
        if (g_rec_log && g_rec_n)
            WLOGI("recorder: %u samples in the last minute, avg %.1f us, max %.1f us a sample (game thread); %u vehicles "
                  "read (5 natives each); %zu vehicles, %zu poses kept",
                  g_rec_n, g_rec_us / g_rec_n, g_rec_max_us, g_rec_vehicles, g_ring.entities(), g_ring.samples());
        g_rec_log = now + 60000;
        g_rec_us = g_rec_max_us = 0, g_rec_n = g_rec_vehicles = 0;
    }
}

std::vector<Recorded> recorded() {
    std::vector<Recorded> out;
    for (const Key& k : g_ring.keys()) out.push_back({{k.first, k.second}, g_ring.model(k)});
    return out;
}

void begin(const std::vector<Recorded>& held, uint64_t live_tick, uint64_t oldest) {
    if (g_active || !g_host) return;
    g_set.clear();
    g_put_cursor = 0;
    g_posed_tick = -1.0;
    g_deferred = false;
    g_frames = g_skipped_gone = g_same_tick = g_puts = g_put_rot = g_deferrals = 0;
    g_pose_us = g_pose_max_us = 0;
    uint32_t other = 0;
    std::vector<Listed> last;
    for (const Recorded& r : held) {
        const Key k{r.h.lo, r.h.hi};
        if (!g_ring.recorded(k)) continue;  // held for the freeze only
        const uint64_t rec = g_ring.model(k);
        if (rec && r.model && rec != r.model) {  // the handle names another entity than the one recorded
            ++other;
            continue;
        }
        Saved s;
        s.key = k;
        s.model = r.model ? r.model : rec;
        if (!read_pose(r.h, s.live)) continue;
        s.at = s.live;
        g_set.push_back(s);
        last.push_back({k, s.live, s.model});
    }
    g_ring.add(live_tick, last, oldest);  // the recording ends exactly at the freeze
    g_active = true;
    WLOGI("replay: %zu recorded vehicles posed from the recording (%zu recorded in all, %zu poses; %u skipped: the "
          "handle names another model now)",
          g_set.size(), g_ring.entities(), g_ring.samples(), other);
}

std::vector<Live> live_poses() {
    std::vector<Live> out;
    for (const Saved& s : g_set) out.push_back({{s.key.first, s.key.second}, s.model, s.live});
    return out;
}

void pose(double tick, float period) {
    if (!g_active || g_set.empty()) return;
    if (tick == g_posed_tick && !g_deferred) {  // paused: everything stands where it was put
        ++g_same_tick;
        return;
    }
    perf::Scope sc(perf::kReplay);
    const int64_t t0 = perf::now();
    g_posed_tick = tick;
    // round robin from where the last frame's setter budget ran out; each put follows an identity check of that handle
    g_deferred = false;
    double setter_us_this_frame = 0;
    uint32_t done = 0;  // at least one put a frame
    std::size_t i = 0, start = g_set.empty() ? 0 : g_put_cursor % g_set.size();
    while (i < g_set.size()) {
        const std::size_t j = (start + i) % g_set.size();
        Saved& s = g_set[j];
        const At a = g_ring.at(s.key, tick, period);
        const bool posed = a.show == Show::posed;
        const Pose& want = posed ? a.pose : s.live;  // live, or not recorded yet at this tick: its live pose
        const Change c = change(s.at, want);
        if (!c.pos && !c.rot) {
            ++i;
            continue;
        }
        if (done && setter_us_this_frame > kPoseBudgetUs) {  // the rest next frame, this one first
            g_put_cursor = j;
            g_deferred = true;
            ++g_deferrals;
            break;
        }
        const vise::NativeHandle h{s.key.first, s.key.second};
        if (!same_entity(h, s.model)) {  // despawned or another entity now: nothing to put, nothing to give back
            ++g_skipped_gone;
            g_set.erase(g_set.begin() + static_cast<std::ptrdiff_t>(j));
            if (j < start) --start;  // the ring shifted under the start
            if (start >= g_set.size()) start = 0;
            continue;  // same i: the next one moved into place (or the start moved)
        }
        const int64_t ts = perf::now();
        put(h, want, c.pos, c.rot);
        setter_us_this_frame += us_since(ts);
        s.at = want;
        s.moved = posed;
        ++done;
        ++g_puts;
        g_put_rot += c.rot;
        ++i;
    }
    ++g_frames;
    const double us = us_since(t0);
    g_pose_us += us;
    if (us > g_pose_max_us) g_pose_max_us = us;
}

void end(const char* why) {
    if (!g_active) return;
    g_active = false;
    uint32_t back = 0, gone = 0;
    for (const Saved& s : g_set) {
        const vise::NativeHandle h{s.key.first, s.key.second};
        if (!same_entity(h, s.model)) {
            ++gone;
            continue;
        }
        const Change c = change(s.at, s.live);
        if (s.moved || c.pos || c.rot) put(h, s.live, true, true);  // the exact pose of the freeze
        ++back;
    }
    WLOGI("replay over (%s): %u vehicles back at their live pose, %u gone (%u during it); posing %u frames (%u skipped: "
          "the shown frame stood), avg %.1f us, max %.1f us a frame, %u puts (%u with a rotation), %u frames over the "
          "%.0f us budget",
          why, back, gone, g_skipped_gone, g_frames, g_same_tick, g_frames ? g_pose_us / g_frames : 0.0, g_pose_max_us,
          g_puts, g_put_rot, g_deferrals, kPoseBudgetUs);
    g_set.clear();
}

}  // namespace wreplay
