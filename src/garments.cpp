// vise-skate 2026-12-09 garments: see garments.hpp.

#include "garments.hpp"

#include "pose.hpp"
#include "skeleton.hpp"
#include "world_freeze_core.hpp"  // wfreeze::kFrozenScale (the replay freeze's time scale), for the cloth dt log

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace garments {
namespace {

struct State {
    const vise_host_api_v1* host = nullptr;
    // ini
    bool diag = true;
    std::vector<std::string> watch_names;
    // 2026-12-09 simulated layers: the cloth job 0x048B0590 (garments note section 8)
    bool sim_hook = true, sim_tried = false;
    std::atomic<int> sim_feed{1};
    uint64_t next_sim_log = 0, r_sim_player = 0, r_sim_injected = 0, r_sim_same = 0;
    bool dt_told = false, refused_told = false;  // replay cloth dt: each logged once
    // runtime
    bool riding = false;
    uintptr_t skel = 0;
};

State& St() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = St();
    if (!s.host) return;
    char buf[2000];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] garm: ") + buf);
}

std::vector<std::string> split(const std::wstring& w) {
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i <= w.size(); ++i) {
        const wchar_t c = i < w.size() ? w[i] : L',';
        if (c == L',' || c == L';') {
            while (!cur.empty() && cur.back() == ' ') cur.pop_back();
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else if (c < 128 && (c != L' ' || !cur.empty())) {
            cur.push_back(static_cast<char>(c));
        }
    }
    return out;
}

// garm_diag: once per skeleton, the watched bones and their nearest Skate-posed ancestor, and any hair-named bones
void resolve_watch(const skel::Pose& p) {
    State& s = St();
    s.skel = p.skel;
    std::vector<skel::Bone> bones;
    std::string why;
    if (!skel::read_bones(p, bones, why)) {
        logf(VISE_LOG_WARN, "player's bones unreadable: %s", why.c_str());
        return;
    }
    std::string have, missing;
    for (const std::string& n : s.watch_names) {
        int index = -1, slot = -1, anc = -1;
        float q[4], t[3];
        bool tgt = false;
        pose::garm_bone(n.c_str(), index, slot, anc, q, t, tgt);
        if (index < 0 || slot < 0) {
            missing += (missing.empty() ? "" : ", ") + n;
            continue;
        }
        have += (have.empty() ? "" : ", ") + n + "<" + pose::bone_name(anc);
    }
    // hair: list any bone whose name says so (Jason's 830-bone skeleton had none in the 2026-12-08 dump)
    std::string hair;
    for (const skel::Bone& b : bones) {
        std::string lo = b.name;
        for (char& c : lo) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lo.find("hair") != std::string::npos || lo.find("pony") != std::string::npos ||
            lo.find("braid") != std::string::npos)
            if (hair.size() < 200) hair += (hair.empty() ? "" : ", ") + std::string(b.name);
    }
    logf(VISE_LOG_INFO,
         "skeleton %p: %u bones in %u parts; watched (bone<nearest Skate-posed ancestor): %s%s%s; hair-named bones: %s",
         reinterpret_cast<void*>(p.skel), p.total, p.parts, have.c_str(), missing.empty() ? "" : "; not found: ",
         missing.c_str(), hair.empty() ? "none (hair is not bone-driven here: a GPU / sim drawable)" : hair.c_str());
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini_path) {
    State& s = St();
    s.host = host;
    auto I = [&](const wchar_t* k, int d) { return static_cast<int>(GetPrivateProfileIntW(L"skate", k, d, ini_path.c_str())); };
    s.diag = I(L"garm_diag", 0) != 0;
    s.sim_hook = I(L"garm_sim_hook", 1) != 0;
    s.sim_feed.store(I(L"garm_sim_feed", 1) != 0 ? 1 : 0);
    wchar_t b[1024];
    GetPrivateProfileStringW(L"skate", L"garm_bones",
                             L"PH_Hat,PH_HAT_LOC,HatBandRoot,GM_U01_C_Spine3_CF,GM_U01_L_Delt_O,GM_U01_R_Delt_O,SKEL_Head",
                             b, 1024, ini_path.c_str());
    s.watch_names = split(b);
    logf(VISE_LOG_INFO, "init: garm_sim_hook %d, garm_sim_feed %d (cloth job 0x048B0590, garments note section 8), "
         "garm_diag %d", s.sim_hook ? 1 : 0, s.sim_feed.load(), s.diag ? 1 : 0);
}

void tick(bool skating) {
    State& s = St();
    if (!s.host) return;
    skel::sim_config(s.sim_hook && s.riding, s.sim_feed.load() != 0);
    if (!skating) {
        if (s.riding) on_stop();
        return;
    }
    skel::Pose p;
    if (!pose::player_pose(p)) return;
    if (s.sim_hook && !s.sim_tried) {  // 2026-12-09 cloth job hook: installed at the first ride
        s.sim_tried = true;
        std::string msg;
        const bool ok = skel::sim_hook_install(msg);
        logf(ok ? VISE_LOG_INFO : VISE_LOG_WARN, "cloth job hook: %s", msg.c_str());
    }
    const uint64_t now = GetTickCount64();
    if (!s.riding) {
        s.riding = true;
        s.next_sim_log = now + 1000;
        s.r_sim_player = s.r_sim_injected = s.r_sim_same = 0;
        skel::SimStats sr;
        skel::sim_stats(sr);  // zero the per-interval counters
    }
    if (s.diag && p.skel != s.skel) resolve_watch(p);
    if (s.sim_hook && now >= s.next_sim_log) {  // 2026-12-09 simulated layers: one line every 5 s (lean)
        s.next_sim_log = now + 5000;
        skel::SimStats ss;
        skel::sim_stats(ss);
        s.r_sim_player += ss.player, s.r_sim_injected += ss.injected, s.r_sim_same += ss.same_src;
        logf(VISE_LOG_INFO,
             "cloth job: hook %s%s, feed %s; jobs %llu (all peds), player's %llu (director %p), "
             "frame = writer src %llu; layout A %p: injected %llu (into the writer src %llu), table refused %llu (table %llu "
             "B, frame %llu B); layout B jobs left to GTA %llu; skipped: layout unknown %llu, lag %llu; clipped %llu; "
             "stale %llu, busy %llu; after the player's writer by %.0f..%.0f us; dt job %.5f..%.5f -> fed %.5f..%.5f "
             "(%llu jobs, refused %llu), time scale %.3f; faults %llu (jobs skipped %llu), bad fields "
             "%llu%s%s%s%s%s",
             ss.installed ? "on" : "off", ss.off ? " (switched off after a fault)" : "", s.sim_feed.load() ? "ON" : "off",
             static_cast<unsigned long long>(ss.calls), static_cast<unsigned long long>(ss.player),
             reinterpret_cast<void*>(ss.player_dir), static_cast<unsigned long long>(ss.same_src),
             reinterpret_cast<void*>(ss.layout_a), static_cast<unsigned long long>(ss.injected),
             static_cast<unsigned long long>(ss.inj_src), static_cast<unsigned long long>(ss.sk_table),
             static_cast<unsigned long long>(ss.tab_bytes), static_cast<unsigned long long>(ss.frame_bytes),
             static_cast<unsigned long long>(ss.b_jobs), static_cast<unsigned long long>(ss.sk_layout),
             static_cast<unsigned long long>(ss.sk_lag), static_cast<unsigned long long>(ss.clipped),
             static_cast<unsigned long long>(ss.stale), static_cast<unsigned long long>(ss.busy), ss.dt_min_us,
             ss.dt_max_us, static_cast<double>(ss.job_dt_min), static_cast<double>(ss.job_dt_max),
             static_cast<double>(ss.fed_dt_min), static_cast<double>(ss.fed_dt_max), static_cast<unsigned long long>(ss.fed),
             static_cast<unsigned long long>(ss.refused), static_cast<double>(ss.time_scale),
             static_cast<unsigned long long>(ss.faults), static_cast<unsigned long long>(ss.skipped),
             static_cast<unsigned long long>(ss.bad), ss.bad_field ? " (first: " : "", ss.bad_field ? ss.bad_field : "",
             ss.bad_field ? [&] {
                 static thread_local char v[40];
                 std::snprintf(v, sizeof(v), " = 0x%llX)", static_cast<unsigned long long>(ss.bad_value));
                 return static_cast<const char*>(v);
             }() : "",
             ss.fault ? "; last fault: " : "", ss.fault ? ss.fault : "");
        if (!s.dt_told && ss.live_dt > 0.0f && ss.frozen_dt > 0.0f) {
            s.dt_told = true;
            logf(VISE_LOG_INFO, "cloth job dt: live %.5f s, during the replay freeze %.6f s: ratio %.4f (the freeze's "
                 "time scale %.3f; about equal = the job steps the scaled game timer)", static_cast<double>(ss.live_dt),
                 static_cast<double>(ss.frozen_dt), static_cast<double>(ss.frozen_dt / ss.live_dt),
                 static_cast<double>(wfreeze::kFrozenScale));
        }
        if (!s.refused_told && ss.refused_scale > 0.0f) {
            s.refused_told = true;
            logf(VISE_LOG_INFO, "cloth job dt: a job dt of %.5f s at the freeze's time scale %.3f would be %.3f s, past "
                 "the game's 1/15 s step: the frame was timed before the freeze engaged (expected once per replay start) "
                 "or another time-scale channel raised the scale; the job kept its own dt (counted as refused)",
                 static_cast<double>(ss.refused_job), static_cast<double>(ss.refused_scale),
                 static_cast<double>(ss.refused_job / ss.refused_scale));
        }
    }
}

void on_stop() {
    State& s = St();
    if (!s.riding) return;
    s.riding = false;
    logf(VISE_LOG_INFO, "ride summary: cloth job: player jobs %llu, frame = writer src %llu, injected %llu",
         static_cast<unsigned long long>(s.r_sim_player), static_cast<unsigned long long>(s.r_sim_same),
         static_cast<unsigned long long>(s.r_sim_injected));
    skel::sim_config(false, false);
}

void shutdown() { skel::sim_hook_uninstall(); }

void VISE_CALL menu_ovr_bind_toggle(void*, int32_t on) { pose::set_ovr_bind(on != 0); }
bool ovr_bind_on() { return pose::ovr_bind_on(); }

}  // namespace garments
