// vise-skate: world replay recording. Pure (no natives, no Windows): a per-entity ring of poses tagged
// with the Skate tick, the rate / range limits of the recorder, and the pose an entity takes at the tick a replay shows.
// world_replay.cpp records (natives) and poses; tests/world_replay_test.cpp checks this part.
//
// Ticks are the runtime's Skate ticks (SvOutput::tick, 60 a second), which every frame of the skater's replay keeps, so
// the frame the replay shows (between two recorded frames' ticks) finds the world as it was then.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <utility>
#include <vector>

namespace wreplay {

inline constexpr float kRateHz = 10.0f;       // samples a second (interpolated between)
inline constexpr float kRange = 70.0f;        // metres from the skater
inline constexpr std::size_t kMaxEntities = 32;  // per sample (the nearby list holds 32 vehicles)
inline constexpr float kMaxGapS = 0.6f;       // samples farther apart are not interpolated (the entity was not listed)

struct Pose {
    float p[3] = {0, 0, 0};
    float r[3] = {0, 0, 0};  // GET_ENTITY_ROTATION order 2, radians (pitch, roll, yaw)
    bool finite() const {
        return std::isfinite(p[0] + p[1] + p[2] + r[0] + r[1] + r[2]);
    }
};

using Key = std::pair<uint64_t, uint64_t>;  // the 16-byte entity handle

// Shortest-way angle blend (radians).
inline float lerp_angle(float a, float b, float t) {
    constexpr float kTwoPi = 6.28318530718f;
    float d = std::fmod(b - a, kTwoPi);
    if (d > kTwoPi * 0.5f) d -= kTwoPi;
    if (d < -kTwoPi * 0.5f) d += kTwoPi;
    return a + d * t;
}

inline Pose mix(const Pose& a, const Pose& b, float t) {
    Pose o;
    for (int i = 0; i < 3; ++i) {
        o.p[i] = a.p[i] + (b.p[i] - a.p[i]) * t;
        o.r[i] = lerp_angle(a.r[i], b.r[i], t);
    }
    return o;
}

// One entity of one sample. `model` (GET_ENTITY_MODEL, 0 = not read) tells a handle the game gave to another entity
// within the kept seconds apart from the one recorded: the ring starts that entity's track over.
struct Listed {
    Key key{};
    Pose pose{};
    uint64_t model = 0;
};

// The same entity as recorded: a model read of 0 (failed or not read) is unknown, never a mismatch.
inline bool same_model(uint64_t want, uint64_t read) { return !want || !read || want == read; }

// What a frame must put for an entity already at `from`: nothing below a few millimetres / a twentieth of a degree,
// the rotation only when it turned (two natives become one, or none, for a vehicle standing or driving straight).
inline constexpr float kPutEpsM = 0.003f;
inline constexpr float kPutEpsRad = 0.001f;
struct Change {
    bool pos = false;
    bool rot = false;
};
inline Change change(const Pose& from, const Pose& to) {
    Change c;
    for (int i = 0; i < 3; ++i) {
        if (std::fabs(to.p[i] - from.p[i]) > kPutEpsM) c.pos = true;
        if (std::fabs(lerp_angle(from.r[i], to.r[i], 1.0f) - from.r[i]) > kPutEpsRad) c.rot = true;
    }
    return c;
}

// Whether the recorder takes a sample now: every 1 / kRateHz of wall time, and never twice in one Skate tick.
inline bool due(uint64_t now_ms, uint64_t last_ms, uint64_t tick, uint64_t last_tick, bool any_yet) {
    if (!any_yet) return true;
    if (tick == last_tick) return false;
    return now_ms >= last_ms + static_cast<uint64_t>(1000.0f / kRateHz);
}

// What an entity shows at a tick of the replay.
enum class Show : uint8_t {
    before_recorded,  // not around yet at that tick: it stands at its live pose
    posed,   // from the recording
    live,    // after its last sample: where it stands now
};

struct At {
    Show show = Show::live;
    Pose pose{};
};

class Ring {
public:
    // One sample: the entities listed at Skate tick `tick`. A tick going back (a new session) starts a new ring. A
    // handle listed with another model than its track's is another entity now: its track starts over. `oldest`: the
    // tick of the skater's oldest kept frame; older samples go, except the one each track needs to reach it.
    void add(uint64_t tick, const std::vector<Listed>& listed, uint64_t oldest) {
        if (have_ && tick < newest_) clear();
        if (have_ && tick == newest_) return;
        newest_ = tick;
        have_ = true;
        for (const Listed& e : listed) {
            if (!e.pose.finite()) continue;
            Track& t = tracks_[e.key];
            if (e.model && t.model && e.model != t.model) t.samples.clear();
            if (e.model) t.model = e.model;
            t.samples.push_back({tick, e.pose});
        }
        trim(oldest);
    }

    void clear() {
        tracks_.clear();
        have_ = false;
        newest_ = 0;
    }

    std::size_t entities() const { return tracks_.size(); }
    std::size_t samples() const {
        std::size_t n = 0;
        for (const auto& kv : tracks_) n += kv.second.samples.size();
        return n;
    }
    bool recorded(const Key& k) const { return tracks_.count(k) != 0; }
    // The model the entity was recorded with (0: never read).
    uint64_t model(const Key& k) const {
        const auto it = tracks_.find(k);
        return it == tracks_.end() ? 0 : it->second.model;
    }
    std::vector<Key> keys() const {
        std::vector<Key> out;
        out.reserve(tracks_.size());
        for (const auto& kv : tracks_) out.push_back(kv.first);
        return out;
    }

    // The entity at Skate tick `t` (fractional).
    At at(const Key& k, double t, float period) const {
        At out;
        const auto it = tracks_.find(k);
        if (it == tracks_.end() || it->second.samples.empty()) {
            out.show = Show::live;
            return out;
        }
        const std::deque<Sample>& s = it->second.samples;
        const double gap_ticks = static_cast<double>(kMaxGapS) / std::max(period, 1e-4f);
        if (t < static_cast<double>(s.front().tick)) {
            out.show = Show::before_recorded;
            return out;
        }
        if (t >= static_cast<double>(s.back().tick)) {
            // its newest sample is the freeze's own neighbourhood: live from there (it stands at its live pose)
            if (t - static_cast<double>(s.back().tick) <= gap_ticks) {
                out.show = Show::posed;
                out.pose = s.back().pose;
            }
            return out;  // live otherwise
        }
        const auto b = std::upper_bound(s.begin(), s.end(), t, [](double v, const Sample& x) { return v < static_cast<double>(x.tick); });
        const auto a = b - 1;
        out.show = Show::posed;
        const double span = static_cast<double>(b->tick - a->tick);
        if (span <= 0.0 || span > gap_ticks) {
            out.pose = a->pose;  // not listed in between: hold where it was last seen
            return out;
        }
        out.pose = mix(a->pose, b->pose, static_cast<float>((t - static_cast<double>(a->tick)) / span));
        return out;
    }

private:
    struct Sample {
        uint64_t tick;
        Pose pose;
    };
    struct Track {
        uint64_t model = 0;
        std::deque<Sample> samples;
    };
    void trim(uint64_t oldest) {
        for (auto it = tracks_.begin(); it != tracks_.end();) {
            auto& d = it->second.samples;
            while (d.size() > 1 && d[1].tick <= oldest) d.pop_front();
            if (d.empty() || d.back().tick < oldest) it = tracks_.erase(it);
            else ++it;
        }
    }
    std::map<Key, Track> tracks_;
    uint64_t newest_ = 0;
    bool have_ = false;
};

// The Skate tick the replay shows: `weight` of the way from the recorded frame at tick `from` to the one at `to`
// (rideclip from / to / weight). A pair out of order (a new recording in between) shows `from`.
inline double tick_between(uint64_t from, uint64_t to, float weight) {
    if (to <= from || !std::isfinite(weight)) return static_cast<double>(from);
    return static_cast<double>(from) + static_cast<double>(to - from) * static_cast<double>(std::clamp(weight, 0.0f, 1.0f));
}

// The entities of one sample: listed, within range, nearest first, at most kMaxEntities.
struct Candidate {
    Key key{};
    Pose pose{};
    float dist = 0;
    uint64_t model = 0;
};
inline std::vector<Listed> pick(std::vector<Candidate> c) {
    std::vector<Listed> out;
    std::stable_sort(c.begin(), c.end(), [](const Candidate& a, const Candidate& b) { return a.dist < b.dist; });
    for (const Candidate& x : c) {
        if (out.size() >= kMaxEntities) break;
        if (!std::isfinite(x.dist) || x.dist > kRange || !x.pose.finite()) continue;
        out.push_back({x.key, x.pose, x.model});
    }
    return out;
}

// What a replay changed on one entity, to give back exactly at its end.
struct Saved {
    Key key{};
    uint64_t model = 0;  // checked again before the live pose is put back
    Pose live{};         // the pose at the freeze
    Pose at{};           // where the last put left it
    bool moved = false;  // posed away from its live pose
};

}  // namespace wreplay
