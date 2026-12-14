// vise-skate: bridges as world collision with a cached pose, pure part (no VISE, no game).
// 2026-12-14 (owner): a bridge leaf is a site from the game's placements (bridges.tsv), static host world at its cached
// pose (bridge_poses.tsv) or its placement pose while the skater is within reach, whether or not GTA has the entity;
// the live entity only switches it to a dynamic body while it moves. Design: code/brain/world/skate/notes/
// 2026-12-14-bridge11-label.md section 6. Test: tests/bridge_sites_test.cpp.
#pragma once

#include "mover_core.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace bsite {

constexpr float kBindM = 1.0f;  // a listed entity of the site's model within this of its origin is the site's
constexpr float kScanR = 2.0f;  // the site scan's radius around the origin (never near the native's 256 cap)
constexpr float kOffExtra = 16.0f;  // active within the on radius (wcache_radius), off past it + this

struct Site {
    uint64_t model = 0;
    float o[3] = {};       // placement origin (the entity origin, a leaf's hinge)
    mover::Pose pose;      // the static pose: cached, else the placement's (lowered)
    bool cached = false;   // pose from bridge_poses.tsv or a settled live read
    bool active = false;   // within reach of the skater
    bool dyn = false;      // its bound entity moves or differs from `pose`: no static copy
    uint32_t bound = 0;    // id of the tracked entity bound to it (0: none)
    uint32_t ver = 1;      // pose version (static_sig)
    uint32_t gen = 0;      // host push that carried this version (0: not sent yet)
    std::string name;
};

// ymap rotation (x, y, z, w), conjugated as the park props' (bridge 11's two leaves face each other only this way).
inline mover::Pose placement_pose(const float o[3], const float q[4]) {
    const float x = -q[0], y = -q[1], z = -q[2], w = q[3];
    mover::Pose p;
    p.ax[0][0] = 1 - 2 * (y * y + z * z), p.ax[0][1] = 2 * (x * y + z * w), p.ax[0][2] = 2 * (x * z - y * w);
    p.ax[1][0] = 2 * (x * y - z * w), p.ax[1][1] = 1 - 2 * (x * x + z * z), p.ax[1][2] = 2 * (y * z + x * w);
    p.ax[2][0] = 2 * (x * z + y * w), p.ax[2][1] = 2 * (y * z - x * w), p.ax[2][2] = 1 - 2 * (x * x + y * y);
    for (int k = 0; k < 3; ++k) p.o[k] = o[k];
    return p;
}

// "KEY64HEX f1 f2 ... fn" (whitespace separated): the key and n finite floats; *rest = what follows. False: malformed.
inline bool read_row(const std::string& line, uint64_t& key, float* v, int n, const char** rest = nullptr) {
    if (line.empty() || line[0] == '#') return false;
    const char* p = line.c_str();
    char* e = nullptr;
    key = std::strtoull(p, &e, 16);
    if (e == p || !key) return false;
    for (int i = 0; i < n; ++i) {
        p = e;
        v[i] = std::strtof(p, &e);
        if (e == p || !std::isfinite(v[i])) return false;
    }
    if (rest) *rest = e;
    return true;
}

// bridges.tsv: "KEY64HEX\tx\ty\tz\tqx\tqy\tqz\tqw\tname" ('#' comments). False: not a site line.
inline bool parse_site(const std::string& line, Site& s) {
    uint64_t k = 0;
    float v[7];
    const char* rest = nullptr;
    if (!read_row(line, k, v, 7, &rest)) return false;
    s = Site{};
    s.model = k;
    for (int i = 0; i < 3; ++i) s.o[i] = v[i];
    s.pose = placement_pose(v, v + 3);
    while (*rest == ' ' || *rest == '\t') ++rest;
    s.name.assign(rest, std::strcspn(rest, " \t\r\n"));
    return true;
}

inline bool same_site(const Site& s, uint64_t model, const float o[3], float m = kBindM) {
    const float dx = o[0] - s.o[0], dy = o[1] - s.o[1], dz = o[2] - s.o[2];
    return model == s.model && dx * dx + dy * dy + dz * dz <= m * m;
}

// bridge_poses.tsv: "KEY64HEX\tsite x y z\t9 axes (right, forward, up)\torigin x y z"
inline std::string cache_line(const Site& s) {
    char b[512];
    const auto& a = s.pose.ax;
    std::snprintf(b, sizeof b,
                  "%016llX\t%.3f\t%.3f\t%.3f\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%.6f\t%.3f\t%.3f\t%.3f\n",
                  static_cast<unsigned long long>(s.model), s.o[0], s.o[1], s.o[2], a[0][0], a[0][1], a[0][2], a[1][0],
                  a[1][1], a[1][2], a[2][0], a[2][1], a[2][2], s.pose.o[0], s.pose.o[1], s.pose.o[2]);
    return b;
}

inline bool parse_cache(const std::string& line, uint64_t& model, float o[3], mover::Pose& p) {
    uint64_t k = 0;
    float v[15];
    if (!read_row(line, k, v, 15)) return false;
    model = k;
    for (int i = 0; i < 3; ++i) o[i] = v[i], p.o[i] = v[12 + i];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) p.ax[i][j] = v[3 + i * 3 + j];
    return true;
}

// A cache line for this site: its pose replaces the placement's. True when it matched.
inline bool apply_cache(Site& s, uint64_t model, const float o[3], const mover::Pose& p) {
    if (!same_site(s, model, o, 0.5f)) return false;
    s.pose = p;
    s.cached = true;
    return true;
}

// Reach with hysteresis (plan distance to the origin).
inline bool next_active(bool active, float d, float on_m) { return active ? d <= on_m + kOffExtra : d <= on_m; }

// Its static copy goes into the host push.
inline bool emits(const Site& s, bool template_ready) { return s.active && !s.dyn && template_ready; }

// A bound entity's pose read, before its own promote / demote step. kStartStatic: it stands where the site's static
// copy (already sent: gen) is, so it is static at once (no still timer); kGoDynamic: it stands elsewhere or its shape
// is not the file template, the site's copy leaves the push and the entity is a dynamic body until it settles
// (settle()). kNoPose (no pose / template read yet): wait, the site's copy stays. kPending (the pose is read, the shape
// verdict is not, or never comes: no verdict / installed-generation export, or it faulted): a pose elsewhere still
// takes the copy out at once (review 2026-12-14 finding 1: a stale raised cache over a lowered bridge is a wall); the
// same pose waits.
enum class Bind { kKeep, kStartStatic, kGoDynamic };
enum class File { kTrue, kNoPose, kPending, kRefused };
inline Bind on_bound(const Site& s, bool promoted, File file, const mover::Pose& live) {
    if (promoted || s.dyn || file == File::kNoPose) return Bind::kKeep;
    if (file == File::kRefused || mover::moved(mover::delta(s.pose, live, 0))) return Bind::kGoDynamic;
    if (file == File::kPending) return Bind::kKeep;
    return s.gen ? Bind::kStartStatic : Bind::kKeep;
}

// The bound entity was promoted (still dyn_mover_static_ms) at `p`: the site's static pose from now on (and cached).
inline void settle(Site& s, const mover::Pose& p) {
    s.pose = p;
    s.cached = true;
    s.dyn = false;
    ++s.ver;
    s.gen = 0;
}

}  // namespace bsite
