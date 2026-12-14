// 2026-12-11: sim of fall_guard_core.hpp (the fall guard's per-tick decision) against a simple world: one floor height
// under the skater (or none), an optional ceiling. No VISE, no game.
#include "../src/fall_guard_core.hpp"

#include <array>
#include <cmath>
#include <cstdio>

static int g_fail = 0;
#define CHECK(c)                                                     \
    do {                                                             \
        if (!(c)) {                                                  \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            ++g_fail;                                                \
        }                                                            \
    } while (0)

namespace {

constexpr float kDt = 1.0f / 60.0f, kG = 9.81f, kDepth = 2.5f, kFallS = 1.5f;  // ini defaults

struct World {
    float floor = 0;        // GTA ground under the skater at x = 0 (NaN = none)
    float grade = 0;        // the floor rises grade m per m along +x
    float ceiling = NAN;    // a GTA surface over the skater (deck, canopy)
    bool solid_runtime = true;  // false: the runtime has no floor (the skater sinks through GTA's)
};

// GTA's ground probed down from `from` at the skater (x): the highest surface at or below it.
float probe(const World& w, float x, float from) {
    if (std::isfinite(w.ceiling) && w.ceiling <= from) return w.ceiling;
    const float f = w.floor + w.grade * x;
    return std::isfinite(f) && f <= from ? f : NAN;
}

// Runs a skater from x 0, z0 with speed (vx, vz0) (safe spot on ground safe_z) for at most `secs`; lands on the
// runtime floor when it has one. Returns the time the guard fired, or -1.
float run(const World& w, float z0, float vz0, float safe_z, float secs, float vx = 0, bool unlimited_air = false) {
    fallguard::Timers t;
    t.floor_top = safe_z;  // a safe spot was just stored here
    float x = 0, z = z0, vz = vz0;
    for (float s = 0; s < secs; s += kDt) {
        vz -= kG * kDt;
        z += vz * kDt;
        x += vx * kDt;
        const float fx = w.floor + w.grade * x;
        if (w.solid_runtime && std::isfinite(fx) && z <= fx + 0.3f && vz < w.grade * vx) {
            z = fx + 0.3f;
            vz = w.grade * vx;
        }
        const float under = probe(w, x, z + 0.5f);
        // the plugin: a floor under the skater only counts within 3 m; a ceiling is under z + 0.5 only when touching
        const bool floor_near = std::isfinite(under) && under > z - 3.0f;
        const float above = floor_near ? NAN : probe(w, x, std::max(z, safe_z) + 3.0f);
        if (fallguard::step(t, z, kDt, floor_near, under, above, safe_z, kDepth, kFallS, unlimited_air)) return s;
    }
    return -1;
}

}  // namespace

int main() {
    const World open{};  // flat floor at 0, nothing above
    // boosted jumps from the floor (boost_jump_mps 25 default, 40 clamp): 32 / 82 m up, 5 / 8 s in the air
    CHECK(run(open, 0.3f, 25.0f, 0.0f, 8.0f) < 0);
    CHECK(run(open, 0.3f, 40.0f, 0.0f, 12.0f) < 0);
    // no takeoff floor known (fired before 2026-12-14): GTA ground under the skater keeps the free-fall timer off
    CHECK(run(open, 0.3f, 25.0f, NAN, 8.0f) < 0);
    // a boosted jump off a 10 m ledge, down to the street at 0 (the skater left the ledge at once)
    CHECK(run(open, 10.3f, 25.0f, 10.0f, 8.0f) < 0);
    CHECK(run(open, 10.3f, 40.0f, 10.0f, 12.0f) < 0);
    // 2026-12-14: off a 60 / 100 m roof to the street: more than 1.5 s under the takeoff floor, but over GTA ground
    CHECK(run(open, 60.3f, 25.0f, 60.0f, 15.0f) < 0);
    CHECK(run(open, 100.3f, 40.0f, 100.0f, 20.0f) < 0);
    CHECK(run(open, 60.3f, 0.0f, 60.0f, 10.0f) < 0);  // rolling off the roof edge, no boost
    // the build-b park "fall": airborne to z 7.05 from floor 1.27 under a deck at 9.72
    World park{};
    park.floor = 1.27f, park.ceiling = 9.72f;
    CHECK(run(park, 1.57f, std::sqrt(2.0f * kG * 5.48f), 1.27f, 4.0f) < 0);
    // real fall-throughs still fire: the runtime has no floor and the skater sinks under GTA's ground at 0 ...
    World hole{};
    hole.solid_runtime = false;
    const float sink = run(hole, 0.3f, 0.0f, 0.0f, 5.0f);
    CHECK(sink > 0 && sink < 1.5f);
    // ... also after a boosted jump comes back down there
    const float sink_jump = run(hole, 0.3f, 25.0f, 0.0f, 12.0f);
    CHECK(sink_jump > 5.0f && sink_jump < 7.0f);
    // ... and into a void (no GTA ground at all): the free-fall timer, once under the takeoff floor
    World voidw{};
    voidw.floor = NAN;
    const float fall = run(voidw, 0.3f, 0.0f, 0.0f, 5.0f);
    CHECK(fall > 1.5f && fall < 2.5f);
    // Unlimited air disables the void timer but keeps recovery below known ground.
    CHECK(run(voidw, 0.3f, 0, 0, 5, 0, true) < 0);
    CHECK(run(hole, 0.3f, 0, 0, 5, 0, true) > 0);
    // ... and riding uphill when the runtime floor goes (the surface ahead rises over the arc's apex: an apex rule
    // took it for a ceiling and fell back to the free-fall timer, ~2 s). Steeper / faster (0.3 at 15, 0.5 at 10 m/s)
    // the surface outruns the probe start (skater + 3 m) before 0.25 s below: the free-fall timer, as before 7ce89e1.
    World hill = hole;
    for (const auto& gv : {std::array<float, 2>{0.1f, 15.0f}, {0.2f, 10.0f}, {0.3f, 6.0f}, {0.3f, 10.0f}, {0.5f, 6.0f}}) {
        hill.grade = gv[0];
        const float up = run(hill, 0.3f, gv[0] * gv[1], 0.0f, 5.0f, gv[1]);
        std::printf("fall_guard_test: uphill grade %.1f at %.0f m/s fires at %.2f s\n", gv[0], gv[1], up);
        CHECK(up > 0 && up < 1.3f);
    }
    // riding uphill on a solid runtime floor: nothing
    World ramp{};
    ramp.grade = 0.3f;
    CHECK(run(ramp, 0.3f, 3.0f, 0.0f, 5.0f, 10.0f) < 0);
    std::printf("fall_guard_test: sink %.2f s, sink after a 25 m/s jump %.2f s, void %.2f s\n", sink, sink_jump, fall);
    if (g_fail) {
        std::printf("fall_guard_test: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("fall_guard_test: all passed\n");
    return 0;
}
