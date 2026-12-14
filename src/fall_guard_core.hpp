// vise-skate 2026-12-11: the fall guard's decision per tick (plugin_entry.cpp fall_guard_tick does the probes).
// Pure: no VISE, no game (tests/fall_guard_test.cpp).
#pragma once

#include <algorithm>
#include <cmath>

namespace fallguard {

struct Timers {
    float below_s = 0, nofloor_s = 0;
    float prev_z = NAN;
    float floor_top = NAN;  // highest GTA floor seen within 3 m under the skater since the last safe spot (its ground)
    bool falling = false;   // sampler / fine grid: don't recentre on this position
};

// One tick. `floor_near`: GTA floor within 3 m under the skater, at `under`. `above`: GTA ground probed down from
// above the skater and the safe spot (NaN = none / not probed). `safe_z`: the last safe spot's ground (NaN = none).
// Returns true when the guard should fire: more than `depth` below a surface for 0.25 s, unless that surface is a
// ceiling; or falling (> 2 m/s down) with no floor within 3 m and no GTA ground under them for `fall_s`, counted only
// once the skater is back under the floor it last stood on.
inline bool step(Timers& t, float z, float dt, bool floor_near, float under, float above, float safe_z, float depth,
                 float fall_s, bool unlimited_air = false) {
    if (floor_near && std::isfinite(under)) t.floor_top = std::isfinite(t.floor_top) ? std::max(t.floor_top, under) : under;
    // 2026-12-11: a surface more than 3 m over every floor the skater rode or flew over since the last safe spot is a
    // ceiling, not the ground they fell through (park, -970.4 122.9: airborne at z 7.05 over floor 1.8 under a deck at
    // 9.72 -> false respawn). Against the floor, not the skater's apex: riding uphill the surface ahead rises over the
    // apex and still counts.
    const bool ceiling = t.floor_top + 3.0f < above;
    const bool below = !floor_near && std::isfinite(above) && z < above - depth && !ceiling;
    t.below_s = below ? t.below_s + dt : 0.0f;
    const float vz = std::isfinite(t.prev_z) ? (z - t.prev_z) / dt : 0.0f;
    t.prev_z = z;
    // 2026-12-11: a jump (boost_jump_mps 25-40 = 32-82 m up) comes down for seconds with no floor within 3 m; above
    // the floor it took off from it is known air, not a fall
    const bool under_takeoff = !(z >= safe_z);
    // 2026-12-14: GTA ground found under the skater is a drop onto real ground however long (a boost off a roof); a
    // fall-through sinks under that ground and the depth rule fires instead. Free fall counts only over no ground.
    const bool over_ground = above <= z;  // NaN (none / not probed) compares false
    t.nofloor_s = (!unlimited_air && vz < -2.0f && !floor_near && under_takeoff && !over_ground) ? t.nofloor_s + dt : 0.0f;
    t.falling = t.below_s > 0.1f || t.nofloor_s > 0.3f;
    return t.below_s > 0.25f || t.nofloor_s > fall_s;
}

}  // namespace fallguard
