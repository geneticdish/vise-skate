// vise-skate: moving map objects (bridge decks, bridge barriers) vs fixed props, pure part (no VISE, no game).
// 2026-12-10 (user): "do we need to evaluate the moving body every tick? ... lower that for different tiered moving
// objects ... differentiate between fences and definitely automatically moving objects like bridges". Tiers by model
// name (ini dyn_mover_patterns / dyn_fixed_patterns), pose deltas between two matrix reads, and the turn speed derived
// from them (the runtime carries a skater standing on a moving deck by the body's linear + angular velocity).
// Research: code/brain/world/skate/notes/2026-12-10-live-bridge-collision.md. Test: tests/mover_core_test.cpp.
#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace mover {

enum Tier : unsigned char { kProp = 0, kMover = 1, kFixed = 2 };

// "a, B ,c" -> {"a", "b", "c"} (lowercase, trimmed, empty items dropped)
inline std::vector<std::string> parse_patterns(const std::string& csv) {
    std::vector<std::string> out;
    std::string cur;
    auto flush = [&] {
        const size_t a = cur.find_first_not_of(" \t"), b = cur.find_last_not_of(" \t");
        if (a != std::string::npos) out.push_back(cur.substr(a, b - a + 1));
        cur.clear();
    };
    for (char ch : csv) {
        if (ch == ',') flush();
        else cur.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    flush();
    return out;
}

// case-insensitive substring match of any pattern
inline bool matches(const std::string& name, const std::vector<std::string>& pats) {
    std::string low(name);
    for (char& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (const std::string& p : pats)
        if (low.find(p) != std::string::npos) return true;
    return false;
}

// mover wins over fixed (a "bridge barrier railing" still moves); unknown names are ordinary props
inline Tier classify(const std::string& name, const std::vector<std::string>& movers,
                     const std::vector<std::string>& fixed) {
    if (name.empty()) return kProp;
    if (matches(name, movers)) return kMover;
    if (matches(name, fixed)) return kFixed;
    return kProp;
}

// A pose: model axes (right, forward, up; scale included) and origin, as make_body reads them.
struct Pose {
    float ax[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    float o[3] = {};
};

struct Delta {
    float moved_m = 0;     // origin displacement
    float angle_deg = 0;   // rotation angle between the two orientations
    float lin[3] = {};     // m/s (0 when dt is out of range)
    float ang[3] = {};     // rad/s, world space (0 when dt is out of range)
    float dypr[3] = {};    // yaw / pitch / roll change, degrees
};

inline void unit_axes(const Pose& p, float u[3][3]) {
    for (int i = 0; i < 3; ++i) {
        const float l = std::sqrt(p.ax[i][0] * p.ax[i][0] + p.ax[i][1] * p.ax[i][1] + p.ax[i][2] * p.ax[i][2]);
        for (int k = 0; k < 3; ++k) u[i][k] = l > 1e-6f ? p.ax[i][k] / l : (i == k ? 1.0f : 0.0f);
    }
}

// yaw (heading of forward), pitch (forward up), roll (right down), degrees
inline void ypr(const Pose& p, float out[3]) {
    float u[3][3];
    unit_axes(p, u);
    constexpr float kDeg = 57.29578f;
    out[0] = std::atan2(-u[1][0], u[1][1]) * kDeg;
    out[1] = std::asin(std::clamp(u[1][2], -1.0f, 1.0f)) * kDeg;
    out[2] = std::atan2(-u[0][2], u[2][2]) * kDeg;
}

// Change from `a` to `b` over dt seconds. Velocities are clamped (max_lin m/s, max_ang rad/s) and zero when dt is not
// in (0, max_dt] (a read gap over a second says nothing about the motion now).
inline Delta delta(const Pose& a, const Pose& b, float dt, float max_dt = 1.0f, float max_lin = 20.0f,
                   float max_ang = 3.0f) {
    Delta d;
    const float dp[3] = {b.o[0] - a.o[0], b.o[1] - a.o[1], b.o[2] - a.o[2]};
    d.moved_m = std::sqrt(dp[0] * dp[0] + dp[1] * dp[1] + dp[2] * dp[2]);
    float ua[3][3], ub[3][3];
    unit_axes(a, ua);
    unit_axes(b, ub);
    // R_rel = Rb * Ra^T (columns of R = the axes): R_rel[r][c] = sum_i ub[i][r] * ua[i][c]
    float m[3][3];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m[r][c] = ub[0][r] * ua[0][c] + ub[1][r] * ua[1][c] + ub[2][r] * ua[2][c];
    const float cosv = std::clamp((m[0][0] + m[1][1] + m[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f);
    const float ang = std::acos(cosv);
    d.angle_deg = ang * 57.29578f;
    float ya[3], yb[3];
    ypr(a, ya);
    ypr(b, yb);
    for (int k = 0; k < 3; ++k) {
        float v = yb[k] - ya[k];
        while (v > 180.0f) v -= 360.0f;
        while (v < -180.0f) v += 360.0f;
        d.dypr[k] = v;
    }
    if (!(dt > 0.0f && dt <= max_dt)) return d;
    for (int k = 0; k < 3; ++k) d.lin[k] = dp[k] / dt;
    const float ll = std::sqrt(d.lin[0] * d.lin[0] + d.lin[1] * d.lin[1] + d.lin[2] * d.lin[2]);
    if (ll > max_lin)
        for (float& v : d.lin) v *= max_lin / ll;
    if (ang > 1e-5f) {  // axis from the skew part (small / moderate angles: a mover turns a few degrees per read)
        float ax[3] = {m[2][1] - m[1][2], m[0][2] - m[2][0], m[1][0] - m[0][1]};
        const float al = std::sqrt(ax[0] * ax[0] + ax[1] * ax[1] + ax[2] * ax[2]);
        if (al > 1e-7f) {
            const float w = std::min(ang / dt, max_ang);
            for (int k = 0; k < 3; ++k) d.ang[k] = ax[k] / al * w;
        }
    }
    return d;
}

// "it moved" thresholds (user: > 1 cm or > 0.2 deg)
inline bool moved(const Delta& d, float min_m = 0.01f, float min_deg = 0.2f) {
    return d.moved_m > min_m || d.angle_deg > min_deg;
}

// ---- 2026-12-11 (user): hinge-following movers ----------------------------------------------------------------------
// A fragment mover (the drawbridge leaf prefab_am_bridge_03_slod) lifts by turning a bone at the entity origin (bone 3,
// game: notes/2026-12-11-live-prop-shapes.md run 3), never the entity: the leaf is posed from that bone's rotation.
// GTA rotation order 2 (radians x, y, z): R = Rz(z) * Rx(x) * Ry(y), columns right, forward, up [guess, as board.cpp
// euler_yxz; world_dynamic logs the tip bone's drift in the posed frame to check it in game].
inline Pose pose_from_euler(const float rot[3], const float o[3]) {
    const float cx = std::cos(rot[0]), sx = std::sin(rot[0]), cy = std::cos(rot[1]), sy = std::sin(rot[1]),
                cz = std::cos(rot[2]), sz = std::sin(rot[2]);
    Pose p;
    p.ax[0][0] = cz * cy - sz * sx * sy, p.ax[0][1] = sz * cy + cz * sx * sy, p.ax[0][2] = -cx * sy;  // right
    p.ax[1][0] = -sz * cx, p.ax[1][1] = cz * cx, p.ax[1][2] = sx;                                    // forward
    p.ax[2][0] = cz * sy + sz * sx * cy, p.ax[2][1] = sz * sy - cz * sx * cy, p.ax[2][2] = cx * cy;  // up
    for (int k = 0; k < 3; ++k) p.o[k] = o[k];
    return p;
}

struct BoneRead {
    bool ok = false;  // both natives answered with finite values
    float p[3] = {};  // world position
    float rot[3] = {};  // world rotation, order 2, radians
};

// The hinge: among bones within max_m of the entity origin, the one turned most from the entity (over min_rad).
// Returns its index (angle in *angle_rad) or -1.
inline int pick_hinge(const BoneRead* b, int n, const Pose& ent, float* angle_rad = nullptr, float max_m = 0.5f,
                      float min_rad = 0.002f) {
    int best = -1;
    float best_a = min_rad;
    for (int i = 0; i < n; ++i) {
        if (!b[i].ok) continue;
        const float d[3] = {b[i].p[0] - ent.o[0], b[i].p[1] - ent.o[1], b[i].p[2] - ent.o[2]};
        if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] > max_m * max_m) continue;
        const float a = delta(ent, pose_from_euler(b[i].rot, b[i].p), 0).angle_deg / 57.29578f;
        if (a > best_a) best = i, best_a = a;
    }
    if (angle_rad) *angle_rad = best >= 0 ? best_a : 0.0f;
    return best;
}

// The entity's pose turned to the hinge's rotation about the entity origin (axis lengths = the entity's scale kept).
// shortcut: the whole template turns with the hinge bone (parts not on that bone turn too); upgrade to per-part
// fragment child matrices if a mover needs it
inline Pose hinge_pose(const Pose& ent, const float rot[3]) {
    Pose p = pose_from_euler(rot, ent.o);
    for (int i = 0; i < 3; ++i) {
        const float l = std::sqrt(ent.ax[i][0] * ent.ax[i][0] + ent.ax[i][1] * ent.ax[i][1] + ent.ax[i][2] * ent.ax[i][2]);
        for (int k = 0; k < 3; ++k) p.ax[i][k] *= l;
    }
    return p;
}

// The tip for the read-back: the farthest bone from the hinge origin whose position is sane (min_m..max_m away).
// Game 2026-12-11: unused slots past the leaf's 6 bones answered with far-off positions, so "farthest" alone picked
// bone 6 and logged 6..1050 m drift; the real tip is bone 4, ~22 m out. Returns -1 if none.
inline int pick_tip(const BoneRead* b, int n, const float o[3], float min_m = 5.0f, float max_m = 60.0f) {
    int best = -1;
    float best2 = min_m * min_m;
    for (int i = 0; i < n; ++i) {
        const float d[3] = {b[i].p[0] - o[0], b[i].p[1] - o[1], b[i].p[2] - o[2]};
        const float d2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
        if (b[i].ok && d2 > best2 && d2 < max_m * max_m) best = i, best2 = d2;
    }
    return best;
}

// A world point in a pose's frame (unit axes; the pose's scale left out), metres.
inline void local_of(const Pose& p, const float w[3], float out[3]) {
    const float d[3] = {w[0] - p.o[0], w[1] - p.o[1], w[2] - p.o[2]};
    for (int i = 0; i < 3; ++i) {
        const float l = std::sqrt(p.ax[i][0] * p.ax[i][0] + p.ax[i][1] * p.ax[i][1] + p.ax[i][2] * p.ax[i][2]);
        out[i] = l > 1e-7f ? (p.ax[i][0] * d[0] + p.ax[i][1] * d[1] + p.ax[i][2] * d[2]) / l : 0.0f;
    }
}

// 2026-12-11 (user, drawbridge): a still mover is static host world, a moving one a dynamic body. promoted: static
// now; moving / drift: motion seen since (drift = the pose now vs the promoted one passed `moved`); ok: its file
// template is the shape in use; still_ms: how long the pose has not changed. Demotion wins over everything.
enum class StaticStep { kStay, kPromote, kDemote };
inline StaticStep static_step(bool promoted, bool moving, bool drift, bool ok, unsigned long long still_ms, int static_ms) {
    if (promoted) return moving || drift || !ok ? StaticStep::kDemote : StaticStep::kStay;
    return static_ms > 0 && !moving && ok && still_ms >= static_cast<unsigned long long>(static_ms) ? StaticStep::kPromote
                                                                                                    : StaticStep::kStay;
}

// bridge-static handover: a promoted mover's dynamic body leaves the send only once the runtime installed an area
// built from a host push that carried its static copy (static_gen: that push, 0 = not sent yet; installed: the
// runtime's sv_installed_host_generation). A demoted one is back in the send at once (its static copy goes with the
// next push, rebuilt at once). No gap: until then the leaf is both (the same pose, it stands still).
inline bool body_leaves(bool promoted, unsigned static_gen, unsigned installed) {
    return promoted && static_gen != 0 && installed >= static_gen;
}

// An object's own memory shape (key != 0) is already at its live pose; a body posed from its hinge bone would turn it
// twice (build d: the half-lifted leaf collided at ~2x its angle). Hinge-posed: the model's shape unless a piece broke
// off (parts low 16 bits = broken count).
inline bool use_own_shape(unsigned key, bool hinge_posed, unsigned parts) {
    return key != 0 && (!hinge_posed || (parts & 0xFFFFu) != 0);
}

// Next pose read for a mover: fast while it moved in the last idle_ms, else the slow (prop scan) cadence.
inline unsigned long long next_read(unsigned long long now, unsigned long long moved_at, int fast_ms, int idle_ms,
                                    int slow_ms) {
    const bool recent = moved_at && now - moved_at < static_cast<unsigned long long>(idle_ms);
    return now + static_cast<unsigned long long>(recent ? fast_ms : slow_ms);
}

// 2026-12-14 (bridge 11): a mover's origin is its hinge and its deck runs up to 36 m past it, so the prop scan looks
// kScanExtra farther for movers only (other props stay within radius). Kept out to margin + max(longest, kScanExtra)
// past radius: never nearer than where it was found, so a short mover (gate arm) is not found and dropped by turns.
constexpr float kScanExtra = 12.0f;
inline float keep_reach(bool is_mover, float base, float longest) {
    return is_mover ? base + std::max(longest, kScanExtra) : base;
}

}  // namespace mover
