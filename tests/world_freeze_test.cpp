// Replay world freeze: standalone checks of world_freeze_core.hpp (which entities are held, what the
// release gives back, the time scale and clock bookkeeping, the recovery file).
#include "../src/world_freeze_core.hpp"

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

using namespace wfreeze;

static Facts car(uint64_t id, float dist) {
    Facts f;
    f.lo = id;
    f.hi = id * 7;
    f.kind = kVehicle;
    f.dist = dist;
    f.vel[0] = 10.0f;
    return f;
}
static Facts ped(uint64_t id, float dist) {
    Facts f = car(id, dist);
    f.kind = kPed;
    return f;
}

static void judges_each_exclusion() {
    // Arrange
    Facts gone = car(1, 5), player = ped(2, 0), frozen = car(3, 5), mission = car(4, 5), claimed = car(5, 5),
          seated = ped(6, 5), dead = ped(7, 5), ragdoll = ped(8, 5), distant = car(9, kRadius + 1), ok = ped(10, 5);
    gone.exists = false;
    player.player = true;
    frozen.frozen = true;
    mission.mission = true;
    claimed.mission = claimed.claimed = true;
    seated.in_vehicle = true;
    dead.dead = true;
    ragdoll.ragdoll = true;

    // Act + Assert
    CHECK(judge(gone, kRadius) == Verdict::gone);
    CHECK(judge(player, kRadius) == Verdict::player);
    CHECK(judge(frozen, kRadius) == Verdict::frozen);
    CHECK(judge(mission, kRadius) == Verdict::mission);
    CHECK(judge(claimed, kRadius) == Verdict::hold);  // the mod's own keep-cars claim is not a mission
    CHECK(judge(seated, kRadius) == Verdict::in_vehicle);
    CHECK(judge(dead, kRadius) == Verdict::dead);
    CHECK(judge(ragdoll, kRadius) == Verdict::ragdoll);
    CHECK(judge(distant, kRadius) == Verdict::distant);
    CHECK(judge(ok, kRadius) == Verdict::hold);
}

static void plans_nearest_first_once_each_within_the_cap() {
    // Arrange: a duplicate handle, a NaN distance and more candidates than the cap
    std::vector<Facts> in = {car(1, 30), car(2, 10), car(1, 30), ped(3, 20), car(4, NAN)};

    // Act
    const Plan p = plan(in, kRadius, 2);

    // Assert
    CHECK(p.hold.size() == 2);
    CHECK(p.hold[0].lo == 2 && p.hold[1].lo == 3);
    CHECK(p.counts[static_cast<int>(Verdict::cap)] == 1);      // car 1
    CHECK(p.counts[static_cast<int>(Verdict::distant)] == 1);  // NaN distance
}

static void gives_vehicles_their_velocity_back_and_peds_none() {
    // Arrange
    Facts nan_car = car(2, 5);
    nan_car.vel[1] = NAN;

    // Act
    const Plan p = plan({car(1, 5), nan_car, ped(3, 6)}, kRadius, kCap);

    // Assert
    CHECK(p.hold.size() == 3);
    CHECK(p.hold[0].restore_velocity && p.hold[0].vel[0] == 10.0f);
    CHECK(!p.hold[1].restore_velocity);  // not read: nothing set
    CHECK(!p.hold[2].restore_velocity);  // a ped
}

static void never_holds_the_players_own_vehicle() {
    // Arrange: the player's last vehicle, near
    Facts own = car(1, 3.0f);
    own.own_vehicle = true;

    // Act
    const Plan p = plan({own, car(2, 4.0f)}, kRadius, kCap);

    // Assert
    CHECK(judge(own, kRadius) == Verdict::own_vehicle);
    CHECK(p.hold.size() == 1 && p.hold[0].lo == 2);
    CHECK(p.counts[static_cast<int>(Verdict::own_vehicle)] == 1);
}

static void keeps_each_held_entitys_model() {
    // Arrange
    Facts c = car(1, 5.0f);
    c.model = 0xABCDEF0123ull;

    // Act
    const Plan p = plan({c}, kRadius, kCap);

    // Assert
    CHECK(p.hold.size() == 1 && p.hold[0].model == 0xABCDEF0123ull);
}

static void restores_a_usable_time_scale_else_normal_time() {
    // Arrange: none (pure function)
    // Act + Assert
    CHECK(restore_scale(1.0f) == 1.0f);
    CHECK(restore_scale(0.5f) == 0.5f);  // e.g. VISE Menu slow motion
    CHECK(restore_scale(kFrozenScale) == 1.0f);
    CHECK(restore_scale(0.0f) == 1.0f);
    CHECK(restore_scale(-1.0f) == 1.0f);
    CHECK(restore_scale(3.0f) == 1.0f);
    CHECK(restore_scale(NAN) == 1.0f);
}

static void holds_the_clock_only_when_it_moved() {
    // Arrange
    const Clock held{13, 45, 10}, same{13, 45, 10}, moved{13, 45, 18}, bad{};

    // Act + Assert
    CHECK(!clock_moved(held, same));
    CHECK(clock_moved(held, moved));
    CHECK(!clock_moved(bad, moved));  // nothing read at the start: nothing to hold
    CHECK(!clock_moved(held, bad));   // a failed read: no write
}

static void engages_once_and_releases_once() {
    // Arrange
    Book b;
    Plan first = plan({car(1, 5)}, kRadius, kCap);
    Plan second = plan({car(2, 5), car(3, 5)}, kRadius, kCap);

    // Act
    const bool e1 = b.engage(first, 0.5f, {12, 0, 0});
    const bool e2 = b.engage(second, 1.0f, {13, 0, 0});
    const std::vector<Held> r1 = b.release();
    const std::vector<Held> r2 = b.release();

    // Assert
    CHECK(e1 && !e2);
    CHECK(b.scale_before == 0.5f && b.clock.h == 12);  // the first snapshot is the one given back
    CHECK(r1.size() == 1 && r1[0].lo == 1);
    CHECK(r2.empty());
    CHECK(!b.engaged);
}

static void sees_a_freeze_left_behind_only_at_its_own_scale() {
    // Arrange: none (pure function)
    // Act + Assert
    CHECK(left_frozen(kFrozenScale));
    CHECK(!left_frozen(1.0f));
    CHECK(!left_frozen(0.5f));
    CHECK(!left_frozen(0.02f));
    CHECK(!left_frozen(NAN));
}

static void the_recovery_file_round_trips() {
    // Arrange
    Recovery r;
    r.pid = 4242;
    r.created = 133789012345678901ull;
    r.scale = 0.5f;
    Held h;
    h.lo = 0xFFFFFFFFFFFFFFF0ull, h.hi = 42, h.model = 0x1234ull, h.kind = kPed;
    r.held.push_back(h);

    // Act
    Recovery back;
    const bool ok = from_text(to_text(r), back);

    // Assert
    CHECK(ok);
    CHECK(back.pid == 4242 && back.created == 133789012345678901ull);
    CHECK(back.scale == 0.5f);
    CHECK(back.held.size() == 1 && back.held[0].lo == h.lo && back.held[0].hi == 42 && back.held[0].model == 0x1234ull &&
          back.held[0].kind == kPed);
}

static void the_recovery_file_skips_broken_lines() {
    // Arrange: a truncated line, an unknown tag, a bad kind, then one good line and the freeze's own scale
    const std::string text = "held 1 2\nwhat 1 2 3\nheld 1 2 3 9\nheld 5 6 7 0\nscale 0.01\n";

    // Act
    Recovery r, none;
    const bool ok = from_text(text, r);
    const bool empty_ok = from_text("", none);

    // Assert
    CHECK(ok);
    CHECK(r.held.size() == 1 && r.held[0].lo == 5);
    CHECK(r.scale == 1.0f);  // the freeze's own value is never put back
    CHECK(!empty_ok);
}

static void a_failed_model_read_is_unknown_not_another_entity() {
    // Arrange: none (pure function)
    // Act + Assert
    CHECK(same_identity(0x10, 0x10));
    CHECK(!same_identity(0x10, 0x20));
    CHECK(same_identity(0x10, 0));  // the read failed: existence decides
    CHECK(same_identity(0, 0x20));  // never read at the freeze
}

static void names_one_recovery_file_per_process() {
    // Arrange
    const Proc a{1234, 133789012345678901ull};

    // Act
    const std::string n = file_name(a);
    Proc back;
    const bool ok = parse_file_name(n, back);

    // Assert
    CHECK(n == "replay-freeze-1234-133789012345678901.txt");
    CHECK(ok && back == a);
    Proc x;
    CHECK(!parse_file_name("replay-freeze.txt", x));
    CHECK(!parse_file_name("replay-freeze-12-34.txt.bak", x));
    CHECK(!parse_file_name("replay-freeze-012-34.txt", x));  // not canonical
    CHECK(!parse_file_name("replay-freeze-0-34.txt", x));
    CHECK(!parse_file_name("other-1-2.txt", x));
}

static void recovers_its_own_file_leaves_a_live_instances_and_deletes_a_dead_ones() {
    // Arrange
    const Proc self{100, 5000}, other{200, 6000};

    // Act + Assert
    CHECK(file_action(self, self, 5000) == FileAction::recover);
    CHECK(file_action(other, self, 6000) == FileAction::leave);   // a second game instance still running
    CHECK(file_action(other, self, 0) == FileAction::remove);     // no process with that pid
    CHECK(file_action(other, self, 7777) == FileAction::remove);  // the pid was reused by a newer process
    CHECK(file_action({100, 4000}, self, 5000) == FileAction::remove);  // our pid, an earlier process
}

int main() {
    judges_each_exclusion();
    plans_nearest_first_once_each_within_the_cap();
    gives_vehicles_their_velocity_back_and_peds_none();
    never_holds_the_players_own_vehicle();
    keeps_each_held_entitys_model();
    restores_a_usable_time_scale_else_normal_time();
    holds_the_clock_only_when_it_moved();
    engages_once_and_releases_once();
    sees_a_freeze_left_behind_only_at_its_own_scale();
    the_recovery_file_round_trips();
    the_recovery_file_skips_broken_lines();
    a_failed_model_read_is_unknown_not_another_entity();
    names_one_recovery_file_per_process();
    recovers_its_own_file_leaves_a_live_instances_and_deletes_a_dead_ones();
    if (!g_fail) std::printf("world_freeze_test: all passed\n");
    return g_fail ? 1 : 0;
}
