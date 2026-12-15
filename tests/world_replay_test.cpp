// World replay: standalone checks of world_replay_core.hpp (recorder rate, per-entity ring, the pose at the
// replay's tick, sample picking, what a frame puts).
#include "../src/world_replay_core.hpp"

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

using namespace wreplay;

static constexpr float P = 1.0f / 60.0f;
static const Key kCar{1, 2}, kOther{3, 4};

static Pose at_x(float x, float yaw = 0.0f) {
    Pose p;
    p.p[0] = x;
    p.r[2] = yaw;
    return p;
}

static bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

static void samples_at_the_rate_and_once_per_tick() {
    // Arrange: the last sample at 1000 ms, Skate tick 5
    // Act + Assert
    CHECK(due(1000, 0, 5, 0, false));      // the first sample
    CHECK(!due(1050, 1000, 8, 5, true));   // 50 ms later
    CHECK(due(1100, 1000, 11, 5, true));   // 100 ms later
    CHECK(!due(1300, 1000, 5, 5, true));   // the same Skate tick (the session is held)
}

static void interpolates_between_samples() {
    // Arrange: the car drives +x at 6 m per 6 ticks (10 Hz)
    Ring r;
    for (uint64_t t = 0; t <= 60; t += 6) r.add(t, {{kCar, at_x(static_cast<float>(t))}}, 0);

    // Act
    const At a = r.at(kCar, 15.0, P);

    // Assert
    CHECK(a.show == Show::posed);
    CHECK(near(a.pose.p[0], 15.0f));
}

static void blends_the_heading_the_short_way() {
    // Arrange: yaw from +170 deg to -170 deg
    Ring r;
    r.add(0, {{kCar, at_x(0, 2.96706f)}}, 0);
    r.add(6, {{kCar, at_x(0, -2.96706f)}}, 0);

    // Act
    const At a = r.at(kCar, 3.0, P);

    // Assert: through 180 deg, not through 0
    CHECK(std::fabs(std::fabs(a.pose.r[2]) - 3.14159f) < 1e-3f);
}

static void hides_before_the_first_sample_and_is_live_after_the_last() {
    // Arrange: the car arrives at tick 30; the recording runs to tick 60
    Ring r;
    for (uint64_t t = 0; t <= 60; t += 6) {
        std::vector<Listed> s = {{kOther, at_x(0)}};
        if (t >= 30) s.push_back({kCar, at_x(static_cast<float>(t))});
        r.add(t, s, 0);
    }

    // Act
    const At before = r.at(kCar, 12.0, P);
    const At after = r.at(kCar, 200.0, P);
    const At unknown = r.at(Key{9, 9}, 12.0, P);

    // Assert
    CHECK(before.show == Show::before_recorded);
    CHECK(after.show == Show::live);
    CHECK(unknown.show == Show::live);  // never recorded: left where it stands
}

static void holds_across_a_gap_where_it_was_not_listed() {
    // Arrange: seen at ticks 0 and 120 only (2 s apart: out of the list meanwhile)
    Ring r;
    r.add(0, {{kCar, at_x(0)}}, 0);
    for (uint64_t t = 6; t < 120; t += 6) r.add(t, {{kOther, at_x(0)}}, 0);
    r.add(120, {{kCar, at_x(100)}}, 0);

    // Act
    const At a = r.at(kCar, 60.0, P);

    // Assert: no 100 m slide; it stays where it was last seen
    CHECK(a.show == Show::posed && near(a.pose.p[0], 0.0f));
}

static void keeps_back_to_the_skaters_oldest_frame_and_restarts_on_a_new_session() {
    // Arrange: 10 Hz samples to tick 600 while the skater keeps 303 ticks, so its oldest kept frame ends at tick 297
    // (between the samples at 294 and 300); the second car is listed from tick 294 on
    Ring r;
    for (uint64_t t = 0; t <= 600; t += 6) {
        std::vector<Listed> s = {{kCar, at_x(static_cast<float>(t))}};
        if (t >= 294) s.push_back({kOther, at_x(0)});
        r.add(t, s, t > 303 ? t - 303 : 0);
    }

    // Act
    const At old = r.at(kCar, 60.0, P);
    const At edge = r.at(kCar, 297.0, P);
    const std::size_t kept = r.samples();
    r.add(10, {{kOther, at_x(0)}}, 0);  // the tick went back

    // Assert
    CHECK(old.show == Show::before_recorded);  // trimmed: older than the skater's recording
    CHECK(edge.show == Show::posed && near(edge.pose.p[0], 297.0f));  // the sample before the edge is kept
    CHECK(kept == 2 * 52);  // ticks 294..600 for each car
    CHECK(!r.recorded(kCar) && r.recorded(kOther));
}

static void drops_a_track_that_ended_before_the_skaters_oldest_frame() {
    // Arrange: a car seen at ticks 0..60 only
    Ring r;
    for (uint64_t t = 0; t <= 60; t += 6) r.add(t, {{kCar, at_x(0)}, {kOther, at_x(0)}}, 0);
    for (uint64_t t = 66; t <= 120; t += 6) r.add(t, {{kOther, at_x(0)}}, 0);

    // Act: the skater's oldest frame moves past it
    r.add(126, {{kOther, at_x(0)}}, 100);

    // Assert
    CHECK(!r.recorded(kCar));
    CHECK(r.recorded(kOther));
}

static void skips_bad_poses() {
    // Arrange
    Ring r;
    Pose bad = at_x(0);
    bad.p[1] = NAN;

    // Act
    r.add(0, {{kCar, bad}}, 0);

    // Assert
    CHECK(!r.recorded(kCar));
}

static void picks_the_nearest_within_range() {
    // Arrange: 40 candidates, every 1 m, plus one beyond the range and one NaN
    std::vector<Candidate> c;
    for (uint64_t i = 0; i < 40; ++i) c.push_back({Key{i + 10, 0}, at_x(0), static_cast<float>(39 - i) * 1.0f});
    c.push_back({Key{1, 0}, at_x(0), kRange + 1.0f});
    c.push_back({Key{2, 0}, at_x(0), NAN});

    // Act
    const auto s = pick(c);

    // Assert
    CHECK(s.size() == kMaxEntities);
    CHECK(s.front().key.first == 49);  // distance 0
    for (const auto& e : s) CHECK(e.key.first >= 10);
}

static void finds_the_shown_tick_between_two_recorded_frames() {
    // Arrange: the replay shows a quarter of the way from the frame at tick 1000 to the one at tick 1004
    const uint64_t from = 1000, to = 1004;

    // Act
    const double quarter = tick_between(from, to, 0.25f);
    const double held = tick_between(from, from, 0.7f);
    const double back = tick_between(from, 10, 0.5f);
    const double bad = tick_between(from, to, NAN);
    const double over = tick_between(from, to, 3.0f);

    // Assert
    CHECK(std::fabs(quarter - 1001.0) < 1e-9);
    CHECK(held == 1000.0);  // the newest frame: no next one
    CHECK(back == 1000.0);  // a new recording in between
    CHECK(bad == 1000.0);
    CHECK(over == 1004.0);
}

static void starts_a_track_over_when_the_handle_names_another_model() {
    // Arrange: the handle is a car of model 100
    Ring r;
    r.add(0, {{kCar, at_x(0), 100}}, 0);
    r.add(6, {{kCar, at_x(6), 100}}, 0);

    // Act: the game gives the handle to a model 200
    r.add(12, {{kCar, at_x(500), 200}}, 0);

    // Assert
    CHECK(r.model(kCar) == 200);
    CHECK(r.samples() == 1);
    CHECK(r.at(kCar, 3.0, P).show == Show::before_recorded);  // the old car's poses are gone
    CHECK(r.model(kOther) == 0);
}

static void keeps_the_track_when_the_model_is_the_same_or_unread() {
    // Arrange
    Ring r;
    r.add(0, {{kCar, at_x(0), 100}}, 0);

    // Act
    r.add(6, {{kCar, at_x(6), 0}}, 0);
    r.add(12, {{kCar, at_x(12), 100}}, 0);

    // Assert
    CHECK(r.samples() == 3);
    CHECK(r.model(kCar) == 100);
}

static void puts_only_what_changed() {
    // Arrange
    const Pose a = at_x(10.0f, 3.1f);
    Pose moved = a, turned = a, wrapped = a, tiny = a;
    moved.p[0] += 0.05f;
    turned.r[2] += 0.01f;
    wrapped.r[2] = 3.1f - 6.28318530718f;  // the same heading, one turn apart
    tiny.p[1] += 0.001f;

    // Act
    const Change m = change(a, moved), t = change(a, turned), w = change(a, wrapped), n = change(a, tiny);

    // Assert
    CHECK(m.pos && !m.rot);
    CHECK(!t.pos && t.rot);
    CHECK(!w.pos && !w.rot);
    CHECK(!n.pos && !n.rot);
}

static void a_failed_model_read_is_unknown() {
    // Arrange: none (pure function)
    // Act + Assert
    CHECK(same_model(7, 7));
    CHECK(!same_model(7, 8));
    CHECK(same_model(7, 0));
    CHECK(same_model(0, 8));
}

int main() {
    samples_at_the_rate_and_once_per_tick();
    interpolates_between_samples();
    blends_the_heading_the_short_way();
    hides_before_the_first_sample_and_is_live_after_the_last();
    holds_across_a_gap_where_it_was_not_listed();
    keeps_back_to_the_skaters_oldest_frame_and_restarts_on_a_new_session();
    drops_a_track_that_ended_before_the_skaters_oldest_frame();
    skips_bad_poses();
    picks_the_nearest_within_range();
    finds_the_shown_tick_between_two_recorded_frames();
    starts_a_track_over_when_the_handle_names_another_model();
    keeps_the_track_when_the_model_is_the_same_or_unread();
    puts_only_what_changed();
    a_failed_model_read_is_unknown();
    if (!g_fail) std::printf("world_replay_test: all passed\n");
    return g_fail ? 1 : 0;
}
