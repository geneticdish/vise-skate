// vise-skate: FPS profile. See perf.hpp and PORT.md section 21.

#include "perf.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>

namespace perf {
namespace {

constexpr const char* kNames[kCount] = {"step", "sample", "walls", "fine",  "rails", "dynamic", "push", "pose",
                                        "board", "audio", "legend", "suppress", "view", "bake", "menu/ui",
                                        "replay"};

struct Acc {
    int64_t sum = 0, max = 0;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    std::atomic<bool> on{false};
    bool was_on = false;
    double freq = 1.0;
    Acc sub[kCount];
    int64_t in_tick = 0;  // this tick's sub time so far (for the max per tick)
    int64_t tick_sub[kCount] = {};
    // frame
    double frame_sum = 0, frame_max = 0, wall_sum = 0, wall_max = 0;
    uint32_t ticks = 0, wall_n = 0;
    int64_t tick_t0 = 0;
    int64_t tick_sum = 0, tick_max = 0;
    ULONGLONG next = 0;
} g;

}  // namespace

void init(const vise_host_api_v1* host) {
    g.host = host;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    g.freq = static_cast<double>(f.QuadPart);
}

void set_enabled(bool on) { g.on.store(on); }
bool enabled() { return g.on.load(); }

int64_t now() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

void add(Sub s, int64_t t0) {
    if (s < 0 || s >= kCount) return;
    g.tick_sub[s] += now() - t0;
}

void tick_begin(float frame_time, float wall_dt) {
    g.tick_t0 = now();
    if (frame_time > 0 && frame_time < 5.0f) {
        g.frame_sum += frame_time;
        g.frame_max = std::max(g.frame_max, static_cast<double>(frame_time));
    }
    if (wall_dt > 0 && wall_dt < 5.0f) {
        g.wall_sum += wall_dt;
        g.wall_max = std::max(g.wall_max, static_cast<double>(wall_dt));
        ++g.wall_n;
    }
    for (int64_t& v : g.tick_sub) v = 0;
}

void tick_end() {
    const int64_t d = now() - g.tick_t0;
    g.tick_sum += d;
    g.tick_max = std::max(g.tick_max, d);
    ++g.ticks;
    for (int i = 0; i < kCount; ++i) {
        g.sub[i].sum += g.tick_sub[i];
        g.sub[i].max = std::max(g.sub[i].max, g.tick_sub[i]);
    }
}

// 2026-12-09 transition
void tick_sections_ms(double out[kCount]) {
    for (int i = 0; i < kCount; ++i) out[i] = static_cast<double>(g.tick_sub[i]) * 1000.0 / g.freq;
}
const char* section_name(int i) { return i >= 0 && i < kCount ? kNames[i] : "?"; }

bool due(Window* w) {
    const ULONGLONG t = GetTickCount64();
    const bool on = g.on.load();
    if (on != g.was_on) {
        g.was_on = on;
        if (g.host)
            vise::Host(g.host).log(VISE_LOG_INFO, on ? "[skate] perf: profile ON (one line per second)"
                                                     : "[skate] perf: profile off");
        g.next = t + 1000;
        // start the first window clean
        for (Acc& a : g.sub) a = Acc{};
        g.frame_sum = g.frame_max = g.wall_sum = g.wall_max = 0;
        g.ticks = g.wall_n = 0;
        g.tick_sum = g.tick_max = 0;
        return false;
    }
    if (t < g.next) return false;
    g.next = t + 1000;
    if (w && g.ticks) {  // 2026-12-11 live stats: the window, on or off
        const double n = g.ticks, us = 1e6 / g.freq;
        *w = {g.ticks, g.frame_sum / n * 1000.0, g.frame_max * 1000.0, g.wall_n ? g.wall_sum / g.wall_n * 1000.0 : 0.0,
              g.wall_max * 1000.0, static_cast<double>(g.tick_sum) * us / n, static_cast<double>(g.tick_max) * us};
    }
    if (!on) {  // keep the windows bounded while off
        for (Acc& a : g.sub) a = Acc{};
        g.frame_sum = g.frame_max = g.wall_sum = g.wall_max = 0;
        g.ticks = g.wall_n = 0;
        g.tick_sum = g.tick_max = 0;
        return false;
    }
    return true;
}

void log_second(bool riding, const std::string* extra, int n_extra) {
    if (!g.host) return;
    const double us = 1e6 / g.freq;
    const double n = g.ticks ? static_cast<double>(g.ticks) : 1.0;
    const double favg = g.ticks ? g.frame_sum / n * 1000.0 : 0.0;
    const double wavg = g.wall_n ? g.wall_sum / g.wall_n * 1000.0 : 0.0;
    const double tavg = static_cast<double>(g.tick_sum) * us / n;
    char head[512];
    std::snprintf(head, sizeof(head),
                  "[skate] perf: 1 s (%s): game frame avg %.1f ms (%.0f fps), max %.1f ms (GET_FRAME_TIME, %u ticks); "
                  "tick interval avg %.1f ms (%.0f fps), max %.1f ms | our tick avg %.0f us, max %.0f us (%.1f %% of "
                  "the frame)",
                  riding ? "riding" : "on foot", favg, favg > 0 ? 1000.0 / favg : 0.0, g.frame_max * 1000.0, g.ticks,
                  wavg, wavg > 0 ? 1000.0 / wavg : 0.0, g.wall_max * 1000.0, tavg,
                  static_cast<double>(g.tick_max) * us, favg > 0 ? tavg / (favg * 10.0) : 0.0);
    std::string line = head;
    line += " | avg/max us per tick:";
    for (int i = 0; i < kCount; ++i) {
        if (g.sub[i].max == 0) continue;
        char b[64];
        std::snprintf(b, sizeof(b), " %s %.0f/%.0f", kNames[i], static_cast<double>(g.sub[i].sum) * us / n,
                      static_cast<double>(g.sub[i].max) * us);
        line += b;
    }
    vise::Host(g.host).log(VISE_LOG_INFO, line);
    for (int i = 0; i < n_extra; ++i)
        if (!extra[i].empty()) vise::Host(g.host).log(VISE_LOG_INFO, "[skate] perf: " + extra[i]);
    for (Acc& a : g.sub) a = Acc{};
    g.frame_sum = g.frame_max = g.wall_sum = g.wall_max = 0;
    g.ticks = g.wall_n = 0;
    g.tick_sum = g.tick_max = 0;
}

}  // namespace perf
