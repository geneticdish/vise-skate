// 2026-12-14 (owner): standalone checks of bridge_sites_core.hpp (bridges as world collision with a cached pose): the
// placement pose, the pose cache round trip, reach, and the static / dynamic switch. No VISE, no game.
// Build: cmake -DVISE_SKATE_TESTS=ON, target bridge_sites_test.
#include "../src/bridge_sites_core.hpp"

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

// a model-space point at a pose
static void world(const mover::Pose& p, const float l[3], float w[3]) {
    for (int k = 0; k < 3; ++k) w[k] = p.o[k] + p.ax[0][k] * l[0] + p.ax[1][k] * l[1] + p.ax[2][k] * l[2];
}

int main() {
    using namespace bsite;
    // bridge 11 (labels #10 / #11), rows of the 2026-12-10 map scan: the leaves face each other
    Site a, b;
    CHECK(parse_site("6F0CA73ABA26EE8E\t1178.29\t90.34\t16.56\t0\t0\t0.9860\t0.1667\tprefab_am_bridge_11_slod", a));
    CHECK(parse_site("6F0CA73ABA26EE8E\t1232.48\t109.20\t16.56\t0\t0\t-0.1667\t0.9860\tprefab_am_bridge_11_slod", b));
    CHECK(a.model == 0x6F0CA73ABA26EE8Eull && a.name == "prefab_am_bridge_11_slod" && !a.cached);
    CHECK(!parse_site("# key64\tx\ty\tz", a) && !parse_site("", a) && !parse_site("0\t1\t2\t3\t0\t0\t0\t1\tx", a));
    CHECK(parse_site("6F0CA73ABA26EE8E\t1178.29\t90.34\t16.56\t0\t0\t0.9860\t0.1667\tprefab_am_bridge_11_slod", a));
    {  // the deck runs 29.2 m along local -X: vi_14's tip ends at ~(1205.9, 100.0) (2026-12-14 note, section 3), half
       // way to sb_30's hinge; both tips meet (origins 57.4 m apart)
        const float tip[3] = {-29.2f, 0, 0};
        float wa[3], wb[3];
        world(a.pose, tip, wa);
        world(b.pose, tip, wb);
        CHECK(near(wa[0], 1205.9f, 0.3f) && near(wa[1], 100.0f, 0.3f) && near(wa[2], 16.56f));
        CHECK(std::hypot(wa[0] - wb[0], wa[1] - wb[1]) < 1.5f);
        // the axes are a rotation (unit, up stays up)
        CHECK(near(a.pose.ax[2][2], 1.0f) && near(std::hypot(a.pose.ax[0][0], a.pose.ax[0][1]), 1.0f));
    }
    {  // cache round trip: a settled (raised 30 deg) pose comes back for its site only
        mover::Pose raised = a.pose;
        const float c = std::cos(0.5236f), s = std::sin(0.5236f);
        for (int k = 0; k < 3; ++k) {  // turn right / up about forward (the hinge axis)
            const float r = a.pose.ax[0][k], u = a.pose.ax[2][k];
            raised.ax[0][k] = c * r + s * u, raised.ax[2][k] = -s * r + c * u;
        }
        Site st = a;
        settle(st, raised);
        CHECK(st.cached && st.ver == 2 && st.gen == 0 && !st.dyn);
        const std::string line = cache_line(st);
        uint64_t model = 0;
        float o[3];
        mover::Pose p;
        CHECK(parse_cache(line, model, o, p));
        CHECK(model == st.model && near(o[0], 1178.29f) && near(o[1], 90.34f));
        CHECK(!mover::moved(mover::delta(raised, p, 0)));  // same pose within 1 cm / 0.2 deg
        Site fresh = a, other = b;
        CHECK(apply_cache(fresh, model, o, p) && fresh.cached && !mover::moved(mover::delta(raised, fresh.pose, 0)));
        CHECK(!apply_cache(other, model, o, p) && !other.cached);  // the other leaf keeps its placement pose
        CHECK(!parse_cache("# header", model, o, p) && !parse_cache("6F0CA73ABA26EE8E\t1\t2", model, o, p));
    }
    {  // a far site with no entity: active within the world-cache reach, static at its placement pose
        Site st = b;
        CHECK(next_active(false, 90.0f, 96.0f) && !next_active(false, 97.0f, 96.0f));
        CHECK(next_active(true, 110.0f, 96.0f) && !next_active(true, 113.0f, 96.0f));  // hysteresis
        st.active = next_active(st.active, 90.0f, 96.0f);
        CHECK(st.bound == 0 && emits(st, true));
        CHECK(!emits(st, false));  // template not loaded yet: nothing, the push follows when it is
        st.active = false;
        CHECK(!emits(st, true));
    }
    {  // the switch: a bound entity standing at the site's sent copy starts static; one standing elsewhere (raised
       // while we were away) takes the copy out; it comes back in its new pose once it settles
        Site st = a;
        st.active = true;
        const mover::Pose same = st.pose;
        mover::Pose moved = st.pose;
        moved.ax[2][0] += 0.05f, moved.ax[0][2] -= 0.05f;  // ~3 deg
        CHECK(on_bound(st, false, File::kTrue, same) == Bind::kKeep);  // copy not sent yet (gen 0): wait
        st.gen = 7;
        CHECK(on_bound(st, false, File::kTrue, same) == Bind::kStartStatic);
        CHECK(on_bound(st, true, File::kTrue, moved) == Bind::kKeep);  // promoted: its own static_step demotes it
        CHECK(on_bound(st, false, File::kNoPose, moved) == Bind::kKeep);  // no pose read yet: wait
        // pose read, verdict pending (or never: no export / faulted): elsewhere goes at once, the same pose waits
        CHECK(on_bound(st, false, File::kPending, moved) == Bind::kGoDynamic);
        CHECK(on_bound(st, false, File::kPending, same) == Bind::kKeep);
        CHECK(on_bound(st, false, File::kRefused, same) == Bind::kGoDynamic);  // damaged / memory shape differs
        CHECK(on_bound(st, false, File::kTrue, moved) == Bind::kGoDynamic);
        st.dyn = true;
        CHECK(!emits(st, true));
        CHECK(on_bound(st, false, File::kTrue, same) == Bind::kKeep);  // dynamic until it settles
        settle(st, moved);
        CHECK(emits(st, true) && st.ver == 2 && st.gen == 0 && st.cached);
        CHECK(on_bound(st, false, File::kTrue, moved) == Bind::kKeep);  // the new copy is not sent yet
    }
    {  // raised cache, lowered bridge (review finding 1, scenario A): the cache says 60 deg up, the entity is down.
       // The raised copy (a wall across the road) leaves as soon as the entity's pose is read, verdict or not.
        Site st = a;
        mover::Pose raised = a.pose;
        const float c = std::cos(1.0472f), s = std::sin(1.0472f);
        for (int k = 0; k < 3; ++k) {
            const float r = a.pose.ax[0][k], u = a.pose.ax[2][k];
            raised.ax[0][k] = c * r + s * u, raised.ax[2][k] = -s * r + c * u;
        }
        uint64_t model = 0;
        float o[3];
        mover::Pose p;
        settle(st, raised);
        CHECK(parse_cache(cache_line(st), model, o, p));
        Site next = a;  // the next session: placement row + the raised cache line
        CHECK(apply_cache(next, model, o, p));
        next.active = true, next.gen = 3;  // its raised copy is in the host world
        CHECK(emits(next, true));
        const mover::Pose lowered = a.pose;
        CHECK(on_bound(next, false, File::kNoPose, lowered) == Bind::kKeep);
        CHECK(on_bound(next, false, File::kPending, lowered) == Bind::kGoDynamic);
        CHECK(on_bound(next, false, File::kTrue, lowered) == Bind::kGoDynamic);
        next.dyn = true;
        CHECK(!emits(next, true));  // the wall is out of the push
        settle(next, lowered);      // it stood still dyn_mover_static_ms: lowered from now on (and cached)
        CHECK(emits(next, true) && !mover::moved(mover::delta(lowered, next.pose, 0)));
    }
    std::printf(g_fail ? "bridge_sites_test: %d FAILED\n" : "bridge_sites_test: all passed\n", g_fail);
    return g_fail ? 1 : 0;
}
