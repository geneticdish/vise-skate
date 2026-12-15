// vise-skate: world freeze bookkeeping for the replay. Pure (no natives, no Windows): which nearby
// entities the freeze holds, what it must give back, the script time scale to restore and the clock to hold.
// world_freeze.cpp reads the facts with natives and applies the plan; tests/world_freeze_test.cpp checks this part.
//
// The freeze (world_freeze.hpp): MISC::SET_TIME_SCALE at its lowest safe value slows the whole world (physics,
// traffic, peds, props, particles) to 1 %; the moving vehicles and walking peds near the skater are additionally held
// still with FREEZE_ENTITY_POSITION, so nothing creeps while a replay plays; the clock is held at its value.
// On release every held entity that still exists is let go (vehicles get their velocity back), the time scale goes
// back to what it was, and the clock to where it stood.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace wfreeze {

// MISC::SET_TIME_SCALE while the world is frozen. 0.0 must never be passed (it sets the game's time-scale lock);
// VISE's SDK clamps to [0.01, 1.0] (World::kMinSafeTimeScale).
inline constexpr float kFrozenScale = 0.01f;
// Nearby vehicles / peds held still (GET_PED_NEARBY_* lists hold 32 each and reach about 50-66 m), plus the vehicles
// the world replay recorded (wherever they are now), nearest first.
inline constexpr float kRadius = 80.0f;
inline constexpr std::size_t kCap = 96;

enum Kind : uint8_t { kVehicle = 0, kPed = 1 };

// What the plugin read about one listed entity (natives), before the freeze.
struct Facts {
    uint64_t lo = 0, hi = 0;  // the 16-byte entity handle
    uint8_t kind = kVehicle;
    bool exists = true;
    bool player = false;      // the player's own ped
    bool own_vehicle = false; // the player's last vehicle (GET_PLAYERS_LAST_VEHICLE): never held, never posed
    uint64_t model = 0;       // GET_ENTITY_MODEL: the release / recovery let go only the same entity
    bool frozen = false;      // IS_ENTITY_FROZEN: somebody else holds it (the mod's board / ramps, a script)
    bool mission = false;     // IS_ENTITY_A_MISSION_ENTITY
    bool claimed = false;     // a mission entity only because the mod's keep-cars made it one (dynamic::keep_claimed)
    bool in_vehicle = false;  // a ped in a vehicle: the vehicle is held instead
    bool ragdoll = false;     // a ragdolling ped: left to the time scale (a frozen ragdoll can stay stuck)
    bool dead = false;
    float dist = 0.0f;        // metres from the skater
    bool recorded = false;    // in the world replay's recording: held wherever it is now (it will be posed)
    float vel[3] = {0, 0, 0}; // GET_ENTITY_VELOCITY (root)
};

enum class Verdict : uint8_t { hold, gone, player, own_vehicle, frozen, mission, in_vehicle, ragdoll, dead, distant, cap, count };

inline const char* verdict_name(Verdict v) {
    static constexpr const char* k[] = {"held",    "gone",         "player",  "the player's vehicle",
                                        "already frozen", "mission", "in a vehicle", "ragdoll", "dead",
                                        "out of range",   "over the cap"};
    const auto i = static_cast<std::size_t>(v);
    return i < sizeof(k) / sizeof(k[0]) ? k[i] : "?";
}

// One entity on its own (the cap is the plan's).
inline Verdict judge(const Facts& f, float radius) {
    if (!f.exists) return Verdict::gone;
    if (f.player) return Verdict::player;
    if (f.own_vehicle) return Verdict::own_vehicle;
    if (f.frozen) return Verdict::frozen;  // never ours to let go
    if (f.mission && !f.claimed) return Verdict::mission;
    if (f.kind == kPed) {
        if (f.in_vehicle) return Verdict::in_vehicle;
        if (f.dead) return Verdict::dead;
        if (f.ragdoll) return Verdict::ragdoll;
    }
    if (!f.recorded && (!std::isfinite(f.dist) || f.dist > radius)) return Verdict::distant;
    return Verdict::hold;
}

// What the release gives back for one held entity.
struct Held {
    uint64_t lo = 0, hi = 0;
    uint8_t kind = kVehicle;
    uint64_t model = 0;  // the entity's model at the freeze (0: unknown, the handle alone decides)
    float vel[3] = {0, 0, 0};
    bool restore_velocity = false;  // vehicles with a finite velocity (peds walk by animation: no velocity set)
};

struct Plan {
    std::vector<Held> hold;
    uint32_t counts[static_cast<std::size_t>(Verdict::count)] = {};
};

// Nearest first, each handle once, at most `cap` held.
inline Plan plan(std::vector<Facts> facts, float radius, std::size_t cap) {
    Plan p;
    std::stable_sort(facts.begin(), facts.end(), [](const Facts& a, const Facts& b) {
        const float da = std::isfinite(a.dist) ? a.dist : INFINITY, db = std::isfinite(b.dist) ? b.dist : INFINITY;
        return da < db;
    });
    // a handle listed twice (nearby and recorded) counts once, as recorded
    std::set<std::pair<uint64_t, uint64_t>> rec;
    for (const Facts& f : facts)
        if (f.recorded) rec.insert({f.lo, f.hi});
    std::set<std::pair<uint64_t, uint64_t>> seen;
    for (Facts f : facts) {
        if (!seen.insert({f.lo, f.hi}).second) continue;
        f.recorded = f.recorded || rec.count({f.lo, f.hi}) != 0;
        Verdict v = judge(f, radius);
        if (v == Verdict::hold && p.hold.size() >= cap) v = Verdict::cap;
        ++p.counts[static_cast<std::size_t>(v)];
        if (v != Verdict::hold) continue;
        Held h;
        h.lo = f.lo, h.hi = f.hi, h.kind = f.kind, h.model = f.model;
        h.restore_velocity = f.kind == kVehicle && std::isfinite(f.vel[0] + f.vel[1] + f.vel[2]);
        if (h.restore_velocity) h.vel[0] = f.vel[0], h.vel[1] = f.vel[1], h.vel[2] = f.vel[2];
        p.hold.push_back(h);
    }
    return p;
}

// The script time scale to put back: what _GET_SCRIPT_TIME_SCALE read before the freeze when that is a usable scale
// (the native's effective range is (0, 1]), else normal time.
inline float restore_scale(float before) {
    if (!std::isfinite(before) || before <= 0.0f || before > 1.0f) return 1.0f;
    if (before <= kFrozenScale) return 1.0f;  // our own freeze value left over (an earlier freeze not released)
    return before;
}

struct Clock {
    int h = -1, m = -1, s = -1;
    bool valid() const { return h >= 0 && h < 24 && m >= 0 && m < 60 && s >= 0 && s < 60; }
    bool operator==(const Clock& o) const { return h == o.h && m == o.m && s == o.s; }
};

// The clock is put back when it moved off the held value (read every tick while frozen).
inline bool clock_moved(const Clock& held, const Clock& now) { return held.valid() && now.valid() && !(held == now); }

// The same entity as recorded: a model read of 0 (the call failed, or nothing read) is unknown, never a mismatch, so
// existence alone decides then and a live entity is never left frozen for want of a read.
inline bool same_identity(uint64_t want, uint64_t read) { return !want || !read || want == read; }

// The script time scale reads as the freeze's own value: a freeze left behind (the plugin faulted or was unloaded
// while a replay played; natives cannot run at unload). The first tick after a load puts normal time back.
inline bool left_frozen(float read) { return std::isfinite(read) && std::fabs(read - kFrozenScale) < 1e-4f; }

// Recovery file (the plugin's data folder, written at the freeze, deleted at its release): what a freeze left behind
// by a fault or an unload must give back on the next load. Handles mean nothing in another game process, and two game
// instances may share the folder: one file per process, named replay-freeze-<pid>-<creation time>.txt (the creation
// time tells a reused pid apart). A load recovers only its own process's file and deletes only files whose process is
// gone. Lines:
//   pid <n> <creation time>                        the game process that wrote it
//   scale <f>                                      the time scale to put back
//   held <lo> <hi> <model> <kind>                  an entity held still (let go if it still exists with that model)
//   pose <lo> <hi> <model> <x y z> <rx ry rz>      a vehicle the world replay posed: its live pose to put back first
struct Back {
    uint64_t lo = 0, hi = 0, model = 0;
    float p[3] = {0, 0, 0};
    float r[3] = {0, 0, 0};
};
struct Recovery {
    uint32_t pid = 0;
    uint64_t created = 0;  // the process's creation time (FILETIME as one number)
    float scale = 1.0f;
    std::vector<Held> held;
    std::vector<Back> poses;
};

inline std::string to_text(const Recovery& r) {
    std::string out;
    char line[256];
    std::snprintf(line, sizeof(line), "pid %u %llu\nscale %.9g\n", static_cast<unsigned>(r.pid),
                  static_cast<unsigned long long>(r.created), static_cast<double>(r.scale));
    out += line;
    for (const Held& h : r.held) {
        std::snprintf(line, sizeof(line), "held %llu %llu %llu %u\n", static_cast<unsigned long long>(h.lo),
                      static_cast<unsigned long long>(h.hi), static_cast<unsigned long long>(h.model),
                      static_cast<unsigned>(h.kind));
        out += line;
    }
    for (const Back& b : r.poses) {
        std::snprintf(line, sizeof(line), "pose %llu %llu %llu %.9g %.9g %.9g %.9g %.9g %.9g\n",
                      static_cast<unsigned long long>(b.lo), static_cast<unsigned long long>(b.hi),
                      static_cast<unsigned long long>(b.model), static_cast<double>(b.p[0]), static_cast<double>(b.p[1]),
                      static_cast<double>(b.p[2]), static_cast<double>(b.r[0]), static_cast<double>(b.r[1]),
                      static_cast<double>(b.r[2]));
        out += line;
    }
    return out;
}

// Unknown or broken lines are skipped; false when nothing usable was read.
inline bool from_text(const std::string& text, Recovery& out) {
    out = Recovery{};
    bool any = false;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream ls(line);
        std::string tag;
        ls >> tag;
        if (tag == "pid") {
            unsigned v = 0;
            unsigned long long c = 0;
            if (ls >> v >> c) out.pid = v, out.created = c;
        } else if (tag == "scale") {
            float v = 0;
            if (ls >> v) out.scale = restore_scale(v), any = true;
        } else if (tag == "held") {
            Held h;
            unsigned kind = 0;
            if (ls >> h.lo >> h.hi >> h.model >> kind && kind <= kPed) {
                h.kind = static_cast<uint8_t>(kind);
                out.held.push_back(h);
                any = true;
            }
        } else if (tag == "pose") {
            Back b;
            if (ls >> b.lo >> b.hi >> b.model >> b.p[0] >> b.p[1] >> b.p[2] >> b.r[0] >> b.r[1] >> b.r[2] &&
                std::isfinite(b.p[0] + b.p[1] + b.p[2] + b.r[0] + b.r[1] + b.r[2])) {
                out.poses.push_back(b);
                any = true;
            }
        }
    }
    return any;
}

// A process identity: pid + creation time.
struct Proc {
    uint32_t pid = 0;
    uint64_t created = 0;
    bool operator==(const Proc& o) const { return pid == o.pid && created == o.created; }
};

inline std::string file_name(const Proc& p) {
    char b[96];
    std::snprintf(b, sizeof(b), "replay-freeze-%u-%llu.txt", static_cast<unsigned>(p.pid),
                  static_cast<unsigned long long>(p.created));
    return b;
}

// The process a recovery file name names; false for any other name.
inline bool parse_file_name(const std::string& name, Proc& out) {
    static const std::string head = "replay-freeze-", tail = ".txt";
    if (name.size() <= head.size() + tail.size() || name.compare(0, head.size(), head) != 0 ||
        name.compare(name.size() - tail.size(), tail.size(), tail) != 0)
        return false;
    const std::string mid = name.substr(head.size(), name.size() - head.size() - tail.size());
    const std::size_t dash = mid.find('-');
    if (dash == std::string::npos || dash == 0 || dash + 1 >= mid.size() || dash > 10 || mid.size() - dash - 1 > 20)
        return false;
    uint64_t v[2] = {0, 0};
    const std::string part[2] = {mid.substr(0, dash), mid.substr(dash + 1)};
    for (int i = 0; i < 2; ++i)
        for (char ch : part[i]) {
            if (ch < '0' || ch > '9') return false;
            const uint64_t d = static_cast<uint64_t>(ch - '0');
            if (v[i] > (UINT64_MAX - d) / 10) return false;
            v[i] = v[i] * 10 + d;
        }
    if (!v[0] || v[0] > UINT32_MAX) return false;
    out = {static_cast<uint32_t>(v[0]), v[1]};
    return file_name(out) == name;  // canonical: no leading zeros
}

// What a load does with one recovery file: its own process's is recovered; one whose process still runs (another game
// instance) is left alone; one whose process is gone (no process with that pid, or one created at another time) is
// deleted. `running`: the creation time of the process now running with the file's pid (0: none).
enum class FileAction : uint8_t { recover, leave, remove };
inline FileAction file_action(const Proc& file, const Proc& self, uint64_t running) {
    if (file == self) return FileAction::recover;
    if (running && running == file.created) return FileAction::leave;
    return FileAction::remove;
}

// Replay cloth dt: GTA's CPU cloth / hair job takes its dt from the frame timer, min(real frame, 1/15 s) * the applied
// time scale. The time scale the freeze holds the world at, for the cloth job detour (skel::sim_time_scale), from the
// read-back of the script time scale right after SET_TIME_SCALE: our own value, or no read (the native set it: nothing
// says otherwise), gives kFrozenScale; any other value means SET_TIME_SCALE was refused (the game's time-scale lock;
// the frame timer then runs real time), so 1.0: the step is not slowed and needs no correction.
inline float cloth_scale(float read_back) {
    if (std::isfinite(read_back) && std::fabs(read_back - kFrozenScale) > 1e-4f) return 1.0f;
    return kFrozenScale;
}

// The game's longest frame step: the frame timer clips the real frame at 1/15 s (constant 0x146159EC0) before it
// applies the time scale.
inline constexpr float kGameMaxStep = 1.0f / 15.0f;
// The rounding of the timer's multiply and of the divide in cloth_dt (a few 1e-7, relative): not a tuning margin.
inline constexpr float kStepRounding = 1e-5f;

// What the cloth job steps with: `game` = its own dt (no freeze, or an unusable value), `fed` = the corrected dt,
// `refused` = its own dt, because job_dt / scale exceeds the game's clip: the frame was not timed at `scale` (the
// freeze engaged after this frame's timer ran, or another time-scale channel raised the applied scale).
enum class ClothVerdict : uint8_t { game, fed, refused };
struct ClothDt {
    float dt = 0.0f;
    ClothVerdict v = ClothVerdict::game;
};

// The dt for the player's cloth job while the freeze holds the world at `scale`: job_dt / scale, which is the dt the
// same frame gets in a ride, min(real, 1/15) (the game's clip kept, nothing added). The solver divides the ped's
// per-frame motion by this dt; with the scaled job dt it would see 1 / scale times the ride's velocities.
inline ClothDt cloth_dt(float job_dt, float scale) {
    if (!std::isfinite(job_dt) || job_dt <= 0.0f || !std::isfinite(scale) || scale <= 0.0f || scale >= 1.0f)
        return {job_dt, ClothVerdict::game};
    const float fed = job_dt / scale;
    if (!(fed <= kGameMaxStep * (1.0f + kStepRounding))) return {job_dt, ClothVerdict::refused};
    return {fed, ClothVerdict::fed};
}

// recover(): tries while the game's natives answer nothing (a loading state), at most this many ticks.
inline constexpr int kRecoverTries = 600;

// Lifecycle: engage once, release once; a second engage while engaged changes nothing (the first snapshot of the
// world is the one to give back).
struct Book {
    bool engaged = false;
    float scale_before = 1.0f;
    Clock clock{};
    std::vector<Held> held;

    bool engage(Plan p, float scale_read, Clock c) {
        if (engaged) return false;
        engaged = true;
        scale_before = restore_scale(scale_read);
        clock = c;
        held = std::move(p.hold);
        return true;
    }
    // The list to give back (empty when not engaged); the book is clear afterwards.
    std::vector<Held> release() {
        if (!engaged) return {};
        engaged = false;
        return std::exchange(held, {});
    }
};

}  // namespace wfreeze
