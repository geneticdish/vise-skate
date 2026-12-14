// 2026-12-10 (user): standalone checks of mover_core.hpp (mover / fixed / prop tiers by model name, pose deltas and
// the derived turn speed). No VISE, no game. Build: cmake -DVISE_SKATE_TESTS=ON, target mover_core_test.
#include "../src/mover_core.hpp"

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

static bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) < eps; }

static mover::Pose yawed(float deg, float x = 0, float scale = 1) {
    const float r = deg / 57.29578f, c = std::cos(r) * scale, s = std::sin(r) * scale;
    mover::Pose p;
    p.ax[0][0] = c, p.ax[0][1] = s, p.ax[0][2] = 0;   // right
    p.ax[1][0] = -s, p.ax[1][1] = c, p.ax[1][2] = 0;  // forward
    p.ax[2][0] = 0, p.ax[2][1] = 0, p.ax[2][2] = scale;
    p.o[0] = x;
    return p;
}

static mover::Pose pitched(float deg) {  // deck lifting: forward tilts up about the right axis
    const float r = deg / 57.29578f;
    mover::Pose p;
    p.ax[1][0] = 0, p.ax[1][1] = std::cos(r), p.ax[1][2] = std::sin(r);
    p.ax[2][0] = 0, p.ax[2][1] = -std::sin(r), p.ax[2][2] = std::cos(r);
    return p;
}

int main() {
    using namespace mover;
    // patterns: trimmed, lowercase, empty items dropped
    const auto mv = parse_patterns(" prefab_am_bridge_ ,_BASCULE,,barrier_bridge,drawbridge ");
    CHECK(mv.size() == 4 && mv[0] == "prefab_am_bridge_" && mv[1] == "_bascule");
    const auto fx = parse_patterns("fence,post,bollard,railing,wall_");
    CHECK(parse_patterns("").empty() && parse_patterns(" , ").empty());
    // tiers (mover wins over fixed; unknown name = prop)
    CHECK(classify("prefab_am_bridge_03_slod", mv, fx) == kMover);
    CHECK(classify("PROP_AM_BARRIER_BRIDGE_01A_R", mv, fx) == kMover);
    CHECK(classify("id_23b_bridge_bascule", mv, fx) == kMover);
    CHECK(classify("lo_spl_road_drawbridgebase", mv, fx) == kMover);
    CHECK(classify("prop_fence_wood_01", mv, fx) == kFixed);
    CHECK(classify("prop_bollard_02a", mv, fx) == kFixed);
    CHECK(classify("barrier_bridge_railing", mv, fx) == kMover);
    CHECK(classify("prop_bench_01a", mv, fx) == kProp);
    CHECK(classify("", mv, fx) == kProp);
    // still: nothing moved, zero velocity
    Delta d = delta(yawed(30), yawed(30), 0.1f);
    CHECK(!moved(d) && near(d.angle_deg, 0, 0.05f) && near(d.lin[0], 0) && near(d.ang[2], 0));
    // 2 deg yaw in 0.1 s: 20 deg/s about +z, yaw change +2; scale does not matter
    d = delta(yawed(10, 0, 2.0f), yawed(12, 0, 2.0f), 0.1f);
    CHECK(moved(d) && near(d.angle_deg, 2.0f, 0.01f) && near(d.dypr[0], 2.0f, 0.01f));
    CHECK(near(d.ang[2], 20.0f / 57.29578f, 1e-3f) && near(d.ang[0], 0) && near(d.ang[1], 0));
    // yaw wraps across +-180
    d = delta(yawed(179), yawed(-179), 0.1f);
    CHECK(near(d.dypr[0], 2.0f, 0.01f));
    // deck lifting 1 deg: pitch +1, rotation about +x (right)
    d = delta(pitched(0), pitched(1), 0.1f);
    CHECK(moved(d) && near(d.dypr[1], 1.0f, 0.01f) && d.ang[0] > 0.17f && near(d.ang[2], 0));
    // translation 5 mm: not "moved"; 5 cm in 0.1 s: 0.5 m/s
    CHECK(!moved(delta(yawed(0, 0), yawed(0, 0.005f), 0.1f)));
    d = delta(yawed(0, 0), yawed(0, 0.05f), 0.1f);
    CHECK(moved(d) && near(d.lin[0], 0.5f));
    // clamps and the read gap: > 1 s -> no velocity
    d = delta(yawed(0, 0), yawed(0, 10.0f), 0.1f);
    CHECK(near(d.lin[0], 20.0f));
    d = delta(yawed(0), yawed(90), 0.1f);
    CHECK(near(d.ang[2], 3.0f));
    d = delta(yawed(0, 0), yawed(5, 1.0f), 1.5f);
    CHECK(moved(d) && near(d.lin[0], 0) && near(d.ang[2], 0));
    CHECK(near(delta(yawed(0), yawed(5), 0.0f).ang[2], 0));
    // cadence: fast while it moved within idle_ms, else slow
    CHECK(next_read(10000, 9000, 100, 3000, 500) == 10100);
    CHECK(next_read(10000, 6000, 100, 3000, 500) == 10500);
    CHECK(next_read(10000, 0, 100, 3000, 500) == 10500);
    // 2026-12-11 hinge: euler order 2 matches yaw-only poses and board.cpp's extraction (x = asin(forward.z))
    {
        const float r0[3] = {0, 0, 30 / 57.29578f}, o0[3] = {};
        CHECK(near(delta(pose_from_euler(r0, o0), yawed(30), 0).angle_deg, 0, 0.01f));
        const float r1[3] = {0.2f, 0.3f, 0.4f};
        const Pose pe = pose_from_euler(r1, o0);
        CHECK(near(std::asin(pe.ax[1][2]), 0.2f) && near(std::atan2(-pe.ax[0][2], pe.ax[2][2]), 0.3f) &&
              near(std::atan2(-pe.ax[1][0], pe.ax[1][1]), 0.4f));
        // drawbridge leaf (run 3): entity yaw 0.317, bone 1 = origin with the entity's rotation, bone 3 = hinge at the
        // origin turned y 0.341, bone 4 = tip 22 m out, bone 5 = 2.5 m below; invalid slots not ok
        const float yaw = 0.317f;
        Pose ent = yawed(yaw * 57.29578f, 0, 2.0f);  // scaled axes: the scale must survive the hinge pose
        ent.o[0] = 1264.11f, ent.o[1] = 1464.01f, ent.o[2] = 6.57f;
        BoneRead b[8];
        auto set = [&](int i, float dx, float dz, float rx, float ry) {
            b[i].ok = true, b[i].p[0] = ent.o[0] + dx, b[i].p[1] = ent.o[1], b[i].p[2] = ent.o[2] + dz;
            b[i].rot[0] = rx, b[i].rot[1] = ry, b[i].rot[2] = yaw;
        };
        set(0, 0, 0, 0, 0), set(1, 0, 0, 0, 0), set(3, 0.001f, 0, 0, 0.341f), set(4, -21.0f, 7.0f, 0, 0.341f),
            set(5, 0, -2.5f, 0.5f, 0.5f);
        float a = 0;
        CHECK(pick_hinge(b, 8, ent, &a) == 3 && near(a, 0.341f));
        set(3, 0.001f, 0, 0, 0.001f);  // lowered: under 0.002 rad -> none (entity pose)
        CHECK(pick_hinge(b, 8, ent, &a) == -1 && a == 0);
        const float hr[3] = {0, 0.341f, yaw};
        const Pose hp = hinge_pose(ent, hr);
        CHECK(near(hp.o[0], 1264.11f) && near(hp.o[2], 6.57f));
        CHECK(near(std::sqrt(hp.ax[0][0] * hp.ax[0][0] + hp.ax[0][1] * hp.ax[0][1] + hp.ax[0][2] * hp.ax[0][2]), 2.0f));
        CHECK(near(delta(ent, hp, 0).angle_deg, 0.341f * 57.29578f, 0.01f));
        CHECK(hp.ax[0][2] < 0);  // y > 0 rolls right down: a tip on local -x rises (bone 4 above)
        // 2026-12-11 tip: unused slots answer far-off positions (game: bone 6 picked, 6..1050 m drift); bone 4 wins
        b[6].ok = true, b[6].p[0] = 0, b[6].p[1] = 0, b[6].p[2] = 0;
        b[7].ok = true, b[7].p[0] = ent.o[0] + 700.0f, b[7].p[1] = ent.o[1], b[7].p[2] = ent.o[2];
        CHECK(pick_tip(b, 8, b[3].p) == 4);
        b[4].ok = false;
        CHECK(pick_tip(b, 8, b[3].p) == -1);  // bone 5 is 2.5 m out: under 5 m
        // drift in the hinge frame: a tip carried by the leaf stays put (0 m) as the hinge turns; a loose one drifts
        float tl[3], tw[3], l2[3];
        const float tip[3] = {ent.o[0] - 21.0f, ent.o[1], ent.o[2] + 7.0f};
        local_of(hp, tip, tl);
        CHECK(near(std::sqrt(tl[0] * tl[0] + tl[1] * tl[1] + tl[2] * tl[2]), std::sqrt(21.0f * 21.0f + 49.0f), 0.01f));
        const float hr2[3] = {0, 0.9f, yaw};
        const Pose hp2 = hinge_pose(ent, hr2);
        for (int k = 0; k < 3; ++k)  // the same local point carried by the raised leaf (unit axes: scale 2 divided out)
            tw[k] = hp2.o[k] + (hp2.ax[0][k] * tl[0] + hp2.ax[1][k] * tl[1] + hp2.ax[2][k] * tl[2]) / 2.0f;
        local_of(hp2, tw, l2);
        CHECK(near(l2[0], tl[0], 0.01f) && near(l2[1], tl[1], 0.01f) && near(l2[2], tl[2], 0.01f));
        local_of(hp2, tip, l2);  // the tip left where it was: the hinge-frame point moves
        CHECK(std::fabs(l2[0] - tl[0]) + std::fabs(l2[2] - tl[2]) > 5.0f);
    }
    {  // 2026-12-11 bridge-static: still -> static after static_ms; any motion / drift / refusal -> dynamic at once
        using S = StaticStep;
        CHECK(static_step(false, false, false, true, 2999, 3000) == S::kStay);
        CHECK(static_step(false, false, false, true, 3000, 3000) == S::kPromote);
        CHECK(static_step(false, true, false, true, 9000, 3000) == S::kStay);   // still moving: stays dynamic
        CHECK(static_step(false, false, false, false, 9000, 3000) == S::kStay); // a gate arm (memory differs)
        CHECK(static_step(false, false, false, true, 9000, 0) == S::kStay);     // dyn_mover_static_ms=0: off
        CHECK(static_step(true, false, false, true, 0, 3000) == S::kStay);
        CHECK(static_step(true, true, false, true, 0, 3000) == S::kDemote);
        CHECK(static_step(true, false, true, true, 0, 3000) == S::kDemote);     // drifted from the promoted pose
        CHECK(static_step(true, false, false, false, 0, 3000) == S::kDemote);
        // handover: promoted, push skipped / not sent yet -> body stays; sent in push 7, area of push 6 -> stays;
        // area of push 7 (or later) -> leaves; demoted -> back at once, whatever is installed
        CHECK(!body_leaves(true, 0, 9));
        CHECK(!body_leaves(true, 7, 6));
        CHECK(body_leaves(true, 7, 7) && body_leaves(true, 7, 8));
        CHECK(!body_leaves(false, 7, 8) && !body_leaves(false, 0, 0));
        // own posed memory shape: gate arm (no hinge) yes; lifted leaf (hinge, nothing broken) no; broken piece yes
        CHECK(use_own_shape(0xA45B1C0Bu, false, 0x80090000u));
        CHECK(!use_own_shape(0xA45B1C0Bu, true, 0x00090000u));
        CHECK(use_own_shape(0xA45B1C0Bu, true, 0x00090001u));
        CHECK(!use_own_shape(0, false, 0));
        // drift = moved() from the promoted pose: a 0.3 deg turn of the leaf is caught, 0.1 deg noise is not
        CHECK(moved(delta(pitched(0), pitched(0.3f), 0)) && !moved(delta(pitched(0), pitched(0.1f), 0)));
    }
    {  // 2026-12-14 scan reach (bridge 11, notes/2026-12-14-bridge11-label.md): radius 25, keep margin 5
        const float radius = 25, base = 30, found = radius + kScanExtra;
        // every bridge fragment's far corner from its hinge (coverage.txt) but 17_slod2 is found before the rider gets
        // there: 11_slod 33.7 (the leaf that was missed), 09_slod 36.6 the largest
        for (float corner : {24.2f, 29.9f, 30.6f, 33.7f, 36.0f, 36.6f}) CHECK(corner < found);
        // a mover is kept at least as far as it is found (no find / drop churn), short or long, dims unreadable (0)
        for (float longest : {0.0f, 2.5f, 13.7f, 34.4f, 122.0f}) CHECK(keep_reach(true, base, longest) >= found);
        CHECK(near(keep_reach(true, base, 34.4f), 64.4f));  // long movers: unchanged (base + longest)
        CHECK(near(keep_reach(false, base, 34.4f), base));  // other props: unchanged
    }
    std::printf(g_fail ? "mover_core_test: %d FAILED\n" : "mover_core_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
