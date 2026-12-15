// vise-skate: FPS profile (2026-12-08, 0.8.0-exp). See code/brain/world/skate/PORT.md section 21.
//
// Every subsystem of the tick is timed with QPC (always: a QPC read is ~20 ns); when the debug toggle
// "Perf profile (logged)" is on, one line per second is logged:
//   [skate] perf: 1 s (riding|on foot): game frame avg F ms (N fps), max M ms (GET_FRAME_TIME, n ticks); tick interval
//   avg A ms (N fps), max B ms | our tick avg X us, max Y us (P % of the frame) | step .., walls .., fine .., ...
// plus the caller's extra lines (pose tick / pose hook, legend window, switches).
// Tick thread only (no locks).
#pragma once

#include <vise.hpp>

#include <cstdint>
#include <string>

namespace perf {

enum Sub : int {
    kStep = 0,   // sv_step + sv_get_output + ped placement (skate_tick)
    kSample,     // coarse ground sampler
    kWalls,
    kFine,
    kRails,
    kDynamic,
    kPush,       // composing + hashing + sv_set_host_world
    kPose,       // pose::tick (resolve, sv_get_character_pose, frame build)
    kBoard,
    kAudio,
    kLegend,     // legend_tick (tick side; the window thread is logged separately)
    kSuppress,   // DISABLE_CONTROL_ACTION set
    kView,       // collision debug view (projection)
    kBake,
    kMenu,       // menu / chords / ui
    kReplay,     // world replay: the traffic recorder (riding) and posing the recorded vehicles (replay)
    kCount
};

void init(const vise_host_api_v1* host);
void set_enabled(bool on);  // menu (atomic)
bool enabled();

int64_t now();                 // QPC ticks
void add(Sub s, int64_t t0);   // adds now() - t0 to s
struct Scope {
    Sub s;
    int64_t t0;
    explicit Scope(Sub sub) : s(sub), t0(now()) {}
    ~Scope() { add(s, t0); }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

// Once per tick, at its start: GET_FRAME_TIME and the QPC interval since the last tick start (seconds).
void tick_begin(float frame_time, float wall_dt);
// Once per tick, at its end: the whole tick's cost is measured from tick_begin.
void tick_end();

// 2026-12-09 transition (transition.cpp): this tick's section times in ms (valid after tick_end until the next
// tick_begin) and the section names.
void tick_sections_ms(double out[kCount]);
const char* section_name(int i);

// Once per second (enabled only): true when the line was due; `riding` labels it; `extra` lines are logged after it
// (each prefixed "[skate] perf: ").
// 2026-12-11 live stats: `w` gets the finished second (ticks 0: none), whether the profile is on or not.
struct Window {
    uint32_t ticks = 0;
    double frame_avg_ms = 0, frame_max_ms = 0, gap_avg_ms = 0, gap_max_ms = 0, tick_avg_us = 0, tick_max_us = 0;
};
bool due(Window* w = nullptr);
void log_second(bool riding, const std::string* extra, int n_extra);

}  // namespace perf
