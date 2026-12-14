// vise-skate stage B: runtime character pose -> player skeleton, through skeleton.cpp's post-writer hook.
// See pose.hpp and code/brain/character/notes/ped-skeleton.md section 9.
#include "ride_replay.hpp"
#include "pose.hpp"

#include "skeleton.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <skatev_runtime.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "transition.hpp"  // 2026-12-09 transition timing

namespace pose {
std::atomic<bool> g_upper_gta{false};  // 2026-12-10 gun aim: arms, neck, head from GTA (set_upper_gta)
std::atomic<int> g_spine_full{3};       // 2026-12-10: SKEL_Spine<d> fully GTA's from this d (lower ones blend)
std::atomic<bool> g_look{false};         // 2026-12-10: neck / head look at g_look_dir (model space) while aiming
std::atomic<bool> g_one_arm{false};      // 2026-12-10: aiming behind the board: the left arm stays Skate's (one-arm aim)
std::atomic<float> g_body_hdg{0.0f};     // 2026-12-10: Skate's pelvis facing, GTA heading (radians), set each pose tick
std::atomic<unsigned long long> g_body_at{0};  // GetTickCount64 of that value (0 = none)
std::atomic<float> g_look_dir[3];
namespace {

constexpr float kPi = 3.14159265358979f;

struct State {
    LogFn log = nullptr;
    std::wstring ini, dir;
    std::atomic<bool> enabled{true};
    std::atomic<bool> test_req{false};
    bool hook_failed = false, fault_logged = false;
    // skeleton cache (per S)
    uintptr_t skel = 0;
    uint32_t total = 0, slots = 0;
    std::vector<skel::Bone> bones;
    std::vector<int> order;          // bone indices, parents first (by depth)
    std::vector<int16_t> pslot;      // parent slot per bone (-1 root); -2 = parent not animated (not computable)
    std::vector<uint32_t> replay_slots;
    std::vector<uint8_t> posed_name; // SKEL_* / RB_* (driven by the runtime)
    std::vector<uint8_t> upper;      // 2026-12-10 gun aim: under SKEL_Spine0, not spine (neck, head, arms): GTA's locals
    std::vector<uint8_t> left_arm;   // 2026-12-10 gun aim: SKEL_L_Clavicle and below (Skate's again for one-arm aiming)
    std::vector<float> spine_w;      // 2026-12-10 gun aim: SKEL_Spine<d> -> d + 1 (0 = not spine); weight at frame time
    std::vector<float> look_fwd;     // 2026-12-10 gun aim: 3 per bone, the bone's forward in its object frame (bind: model +Y)
    int look_neck = -1, look_head = -1, pelvis = -1;  // pelvis: 2026-12-10 the walking body heading
    // test
    bool test_on = false;
    ULONGLONG test_t0 = 0, test_end = 0;
    int test_bone = -1;
    float test_deg = 45.0f, test_secs = 5.0f;
    uint32_t test_ticks = 0, test_holds = 0;
    // skating
    bool skating_pose = false, char_set = false, char_failed = false, no_pose_logged = false, flags_warned = false;
    uint64_t char_model = 0;  // model sv_set_character was given (a player switch, e.g. Lucia -> Jason, re-sends)
    uint32_t pose_frames = 0, pose_short = 0;
    std::vector<float> mats;
    SvSetCharacterFn set_char = nullptr;
    SvGetCharacterPoseFn get_pose = nullptr;
    void* fn_mod = nullptr;
    bool runtime_faulted = false;
    // stats
    ULONGLONG next_stats = 0;
    skel::HookStats prev{};
    uint32_t published = 0, published_prev = 0;
    bool publishing = false;
    bool last_enabled = true;
    // 2026-12-08 (Jason's shoulders): ini pose_skip / pose_bind (bone-name prefixes, comma separated), pose_rolls,
    // pose_diag_seconds. See code/brain/character/notes/ped-skeleton.md section 10.
    std::vector<std::string> skip_prefixes, bind_prefixes;
    // 2026-12-09 garments (PORT.md section 46): ini ovr_rel. Every non-SKEL_/RB_ bone (garments GM_, hat / prop
    // points PH_, kit-part roots and their children) is written after the game's writer as its nearest Skate-posed
    // ancestor's new object x its transform relative to that ancestor: 0 "game" = the game's current pose (Follow
    // chain: parent's new object x the game's local, which composes to exactly that), 1 "bind" = the bind chain
    // (SetLocal: every such bone held at its bind local), except bones starting with ovr_bind_keep (face, muscle
    // helpers: their game local is the face / corrective animation).
    int ovr_rel = 0;
    std::atomic<int> ovr_req{0};  // menu A/B (atomic); the tick rebuilds the flags when it differs from ovr_rel
    std::vector<std::string> ovr_keep;
    bool cov_logged = false;  // coverage line once per ride
    bool rolls_on = true;
    int diag_secs = 5;
    std::vector<uint8_t> bind_follow;  // non-posed animated bones held at their bind local (pose_bind)
    uint32_t skipped = 0;              // SKEL_/RB_ bones left to the game by pose_skip
    // GTA VI twist (roll) bones, posed as the game's own expression does (measured on both dumps): the runtime's
    // ped.rs only knows GTA V's roll names (RB_*_ArmRoll, ForeArmRoll, Neck), so it moved these rigidly with their
    // parent: the whole upper-arm twist landed on the shoulder (RB_*_Shoulder01 counter-twists it in game).
    struct Roll {
        int bone = -1, owner = -1, owner_parent = -1, src = -1;  // src: the twisted bone (owner, or the hand)
        bool forearm = false;  // false: on the twisted bone, keeps `share` of its twist (shoulder, thigh)
                               // true: on the forearm, takes `share` of the hand's twist (wrist)
        float axis[3] = {1, 0, 0};  // twist axis in the owner's frame (bind direction to the segment end)
        float share = 0.0f;         // position along the segment in bind (0..1)
        float max_deg = 0.0f;       // largest correction this ride (diagnostic)
        float last_deg = 0.0f;      // correction in the last frame (vs the runtime's rigid roll)
        float twist_deg = 0.0f;     // the source bone's twist in the last frame
        bool valid = false;         // posed in the last frame
        // 0.7.1: unwrapped twist (continuous across the +-180 deg wrap) and frames clamped this ride
        float prev_rad = 0.0f;
        bool have_prev = false;
        uint32_t clamped = 0;
    };
    std::vector<Roll> rolls;
    // 0.7.1 (2026-12-08, PORT.md section 19)
    bool scale_skeleton = true;   // ini pose_scale_skeleton: runtime skeleton.json bind translations x entity scale
    float twist_max_deg = 120.0f; // ini pose_twist_max_deg: roll-bone source twist clamp (0 = off)
    uint64_t flags_model = ~0ull; // model the skip / bind flags were built for (pose_skip_<model>, pose_bind_<model>)
    std::vector<std::string> model_skip, model_bind;
    float sent_scale = 1.0f;      // scale the runtime skeleton was written with
    std::atomic<bool> report_req{false};
    // last ride's rt/bind length ratios (diag_start), per model
    uint64_t ratio_model = 0;
    std::vector<std::pair<std::string, float>> ratios;
    // per-frame runtime pose in model space (quat xyzw, translation), valid flag
    std::vector<float> rq, rtr;
    std::vector<uint8_t> rok;
    bool diag_start_pending = true;
    bool diag_start_on = false;  // 2026-12-09 lifecycle: ini pose_diag_start (default 0: ~11 ms per start)
    bool log_verbose = false;    // ini log_verbose
    ULONGLONG next_diag = 0;
    // 0.7.2 (2026-12-08, PORT.md section 20): pose_mode=output|after_writer, the clothes diag (category per slot,
    // armed at each ride's first publish), injection counters for the ride
    bool output_mode = true;
    std::vector<uint8_t> cat_slot;   // skel::HookDiag categories by slot
    std::vector<int> bone_of_slot;   // slot -> bone index
    bool clothes_diag_pending = true, clothes_diag_running = false;
    uint32_t inject_bones = 0, inject_planned = 0;  // last frame: entries flagged for the anim output
    // 0.8.0 (2026-12-08, PORT.md section 21): resolve cache (the engine resolver + skeleton getter ran every tick;
    // now once a second or when the handle / counts change, S's header is re-read from memory in between), the
    // "publish to the hook" A/B switch, per-tick timing, reused scratch
    skel::Pose pc{};
    bool pc_ok = false;
    // 0.8.0b: garment re-anchoring and the once-per-ride refusal log
    bool reanchor = true;
    std::vector<std::string> reanchor_pre;
    // 0.8.8 (2026-12-09, PORT.md section 29): anchor rule and path source. limb (default) = the nearest Skate-posed
    // ancestor (upper-garment GM_U* bones skip leg bones up to SKEL_Pelvis: the shirt hem); torso = the 0.8.0b rule
    // (nearest SKEL_Pelvis / SKEL_Spine*, which walked across Skate-posed limbs: trouser knees, sleeves, elbows, delts and
    // the collar were placed where GTA's own limbs were). reanchor_bind: the path below the anchor uses bind locals
    // instead of the game's frame locals (no frame read in the hook).
    bool reanchor_limb = true, reanchor_bind = false;
    bool refuse_logged = false;
    uint32_t refuse_wait = 0;
    uint64_t pc_lo = 0, pc_hi = 0;
    ULONGLONG pc_until = 0;
    std::atomic<bool> publish{true};
    bool last_publish = true;
    std::vector<uint8_t> done;
    LARGE_INTEGER qf{};
    double t_tick = 0, t_tick_max = 0, t_getpose = 0, t_build = 0, t_resolve = 0;
    double t_read = 0, t_pass = 0, t_pub = 0;  // 2026-12-10 review S2: the "rest" split (entity/root reads, passes, publish)
    uint64_t n_tick = 0, n_skate = 0, n_resolve = 0, n_cached = 0, n_entries = 0;
    // 2026-12-09 transition (PORT.md section 33): the character is sent once per (model, scale, runtime handle) and
    // kept across rides (the runtime's presenter keeps it through sv_deactivate / sv_request_activate); the
    // skeleton.json is written once per (model, scale) per session, by the idle pre-warm on a worker thread.
    float char_scale = 0.0f;
    void* char_rt = nullptr;
    bool char_kept = false;        // this ride reuses the character sent earlier (no sv_set_character)
    bool kept_resent = false;      // the fallback re-send ran this ride
    uint32_t ride_ticks = 0;       // skate ticks this ride (for the fallback)
    std::vector<std::string> written;  // skeleton folders written this session
    // 2026-12-09 fix: a rebuild caught mid-stream (812 bones but 70 slots, while headphones came off) gave collapsed
    // parents; its skeleton.json was refused by the runtime ("not an upright skeleton") and then reused all session
    bool skel_complete = true;
    bool prewarm = true;           // ini pose_prewarm (default 1)
    struct Prewarm {
        ULONGLONG next = 0;        // next idle check (every 2 s; 50 ms while the json write runs)
        bool logged_done = false;
        uint64_t model = 0;
        float scale = 0.0f;
        double rebuild_ms = 0, json_ms = 0;
        std::string dir;           // folder being written
        std::thread io;
        std::atomic<int> io_state{0};  // 0 idle, 1 writing, 2 written, 3 failed
        double io_ms = 0;
    } pw;
    // 2026-12-09 anim-review: the skeleton folder / re-send are keyed on the bone count too (ini pose_skel_bone_key,
    // default 1). vise.log 2026-12-09 03:12: Lucia pre-warmed with 812 bones, rode with an 817-bone outfit: "runtime pose
    // has 812 of 817 bones" for the whole ride, and the fallback re-send reused the stale 812-bone json (was_written).
    bool skel_bone_key = true;
    uint32_t sent_bones = 0;       // bones in the skeleton.json last sent with sv_set_character
} g_s;

uint32_t g_rebuilds = 0;  // 2026-12-09 transition: skeleton rebuilds this session (resolve)

double qpc_us_since(const LARGE_INTEGER& a) {
    LARGE_INTEGER b;
    QueryPerformanceCounter(&b);
    if (!g_s.qf.QuadPart) QueryPerformanceFrequency(&g_s.qf);
    return static_cast<double>(b.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(g_s.qf.QuadPart);
}

void logv(bool warn, const char* fmt, ...) {
    if (!g_s.log) return;
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    g_s.log(warn, b);
}
#define PLOG(...) logv(false, __VA_ARGS__)
#define PWARN(...) logv(true, __VA_ARGS__)

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? static_cast<size_t>(n - 1) : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

int ini_int(const char* key, int def) {
    wchar_t k[64];
    MultiByteToWideChar(CP_UTF8, 0, key, -1, k, 64);
    return static_cast<int>(GetPrivateProfileIntW(L"skate", k, def, g_s.ini.c_str()));
}

// comma-separated name prefixes (spaces trimmed, empty items dropped)
std::vector<std::string> ini_prefixes(const char* key, const char* def) {
    wchar_t k[64], d[256], v[1024];
    MultiByteToWideChar(CP_UTF8, 0, key, -1, k, 64);
    MultiByteToWideChar(CP_UTF8, 0, def, -1, d, 256);
    GetPrivateProfileStringW(L"skate", k, d, v, 1024, g_s.ini.c_str());
    std::vector<std::string> out;
    std::string cur;
    const std::string s = narrow(v);
    for (size_t i = 0; i <= s.size(); ++i) {
        const char c = i < s.size() ? s[i] : ',';
        if (c == ',' || c == ';') {
            while (!cur.empty() && cur.back() == ' ') cur.pop_back();
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else if (c != ' ' || !cur.empty()) {
            cur.push_back(c);
        }
    }
    return out;
}

bool has_prefix(const char* name, const std::vector<std::string>& pre) {
    for (const std::string& p : pre)
        if (std::strncmp(name, p.c_str(), p.size()) == 0) return true;
    return false;
}

std::string join(const std::vector<std::string>& v) {
    std::string s;
    for (const std::string& x : v) s += (s.empty() ? "" : ",") + x;
    return s.empty() ? "(none)" : s;
}

// ---- quaternions (x, y, z, w), the game's convention --------------------------------------------------------------
void qmul(const float* a, const float* b, float* o) {
    const float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    const float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    const float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    const float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    o[0] = x, o[1] = y, o[2] = z, o[3] = w;
}
void qconj(const float* a, float* o) { o[0] = -a[0], o[1] = -a[1], o[2] = -a[2], o[3] = a[3]; }
void qnorm(float* q) {
    const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (n > 1e-8f)
        for (int i = 0; i < 4; ++i) q[i] /= n;
}
float qangle_deg(const float* a, const float* b) {  // rotation between two orientations
    float d = std::fabs(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]);
    d = std::min(d, 1.0f);
    return 2.0f * std::acos(d) * 180.0f / kPi;
}
float qrot_deg(const float* q) {  // rotation angle of q
    const float w = std::min(std::fabs(q[3]), 1.0f);
    return 2.0f * std::acos(w) * 180.0f / kPi;
}
float twist_rad(const float* q, const float* axis) {  // signed twist of q about the unit axis, (-pi, pi]
    const float p = q[0] * axis[0] + q[1] * axis[1] + q[2] * axis[2];
    float a = 2.0f * std::atan2(p, q[3]);
    if (a > kPi) a -= 2.0f * kPi;
    if (a < -kPi) a += 2.0f * kPi;
    return a;
}
void qaxis(const float* axis, float rad, float* o) {
    const float s = std::sin(rad * 0.5f);
    o[0] = axis[0] * s, o[1] = axis[1] * s, o[2] = axis[2] * s, o[3] = std::cos(rad * 0.5f);
}
int bone_by_name(const char* n) {
    for (size_t i = 0; i < g_s.bones.size(); ++i)
        if (std::strcmp(g_s.bones[i].name, n) == 0) return static_cast<int>(i);
    return -1;
}

// GTA VI roll bones (names from both dumps, 2026-12-08): RB_<s>_Shoulder01..03 on SKEL_<s>_UpperArm (segment to the
// forearm), RB_<s>_Thigh01..03 on SKEL_<s>_Thigh (segment to the calf), RB_<s>_Wrist01..03 on SKEL_<s>_Forearm
// (share of the hand's twist). The game's idle pose fits share = bind position along the segment: Jason upper arm
// twist +18.9 deg -> Shoulder01 (share 0) -16.1, Shoulder03 (0.67) -7.6; Lucia +2.3 -> -2.4 / -0.9; thighs and
// wrists the same way.
void build_rolls() {
    g_s.rolls.clear();
    static const char* kSides[2] = {"L", "R"};
    struct Kind {
        const char* fmt;
        const char* owner;
        const char* child;
        bool forearm;
    };
    static const Kind kKinds[3] = {{"RB_%s_Shoulder0%d", "SKEL_%s_UpperArm", "SKEL_%s_Forearm", false},
                                   {"RB_%s_Thigh0%d", "SKEL_%s_Thigh", "SKEL_%s_Calf", false},
                                   {"RB_%s_Wrist0%d", "SKEL_%s_Forearm", "SKEL_%s_Hand", true}};
    for (const Kind& k : kKinds)
        for (const char* s : kSides) {
            char on[64], cn[64];
            std::snprintf(on, sizeof(on), k.owner, s);
            std::snprintf(cn, sizeof(cn), k.child, s);
            const int owner = bone_by_name(on), child = bone_by_name(cn);
            if (owner < 0 || child < 0 || g_s.bones[child].parent != owner) continue;
            const float* ct = g_s.bones[child].bt;
            const float len = std::sqrt(ct[0] * ct[0] + ct[1] * ct[1] + ct[2] * ct[2]);
            if (len < 1e-4f) continue;
            for (int n = 1; n <= 3; ++n) {
                char rn[64];
                std::snprintf(rn, sizeof(rn), k.fmt, s, n);
                const int bone = bone_by_name(rn);
                if (bone < 0 || g_s.bones[bone].parent != owner) continue;
                State::Roll r;
                r.bone = bone;
                r.owner = owner;
                r.owner_parent = g_s.bones[owner].parent;
                r.src = k.forearm ? child : owner;
                r.forearm = k.forearm;
                for (int a = 0; a < 3; ++a) r.axis[a] = ct[a] / len;
                const float* bt = g_s.bones[bone].bt;
                r.share = std::clamp((bt[0] * r.axis[0] + bt[1] * r.axis[1] + bt[2] * r.axis[2]) / len, 0.0f, 1.0f);
                if (r.owner_parent < 0) continue;
                g_s.rolls.push_back(r);
            }
        }
}

bool hook_ready() {
    if (skel::hook_installed()) return true;
    if (g_s.hook_failed) return false;
    std::string msg;
    if (!skel::hook_install(msg)) {
        g_s.hook_failed = true;
        PWARN("pose hook: NOT installed: %s", msg.c_str());
        return false;
    }
    PLOG("pose hook: installed: %s", msg.c_str());
    return true;
}

// one resolve per tick; bones + plan rebuilt when S or its counts change
bool resolve(const TickIn& in, skel::Pose& p) {
    std::string why;
    if (!in.ped_lo) return false;
    const ULONGLONG now = GetTickCount64();
    bool cached = false;
    if (g_s.pc_ok && in.ped_lo == g_s.pc_lo && in.ped_hi == g_s.pc_hi && now < g_s.pc_until) {
        skel::Pose c = g_s.pc;
        if (skel::reread(c)) {
            p = c;
            g_s.pc = c;
            cached = true;
            ++g_s.n_cached;
        }
    }
    if (!cached) {
        g_s.pc_ok = false;
        if (!skel::resolve(in.ped_lo, in.ped_hi, p, why)) return false;
        ++g_s.n_resolve;
        g_s.pc = p;
        g_s.pc_ok = true;
        g_s.pc_lo = in.ped_lo;
        g_s.pc_hi = in.ped_hi;
        g_s.pc_until = now + 1000;
    }
    // 2026-12-09 transition: model 0 = "not read this tick" (the tick reads GET_ENTITY_MODEL only while skating or
    // when a pre-warm check is due): it never forces a rebuild (before: every stop rebuilt for model 0)
    // 2026-12-09 garments: the ovr_rel menu toggle forces one rebuild (with a known model, so the per-model lists stay)
    const bool ovr_change = g_s.ovr_req.load() != g_s.ovr_rel && in.model != 0;
    if (ovr_change) {
        g_s.ovr_rel = g_s.ovr_req.load();
        PLOG("pose: ovr_rel -> %s (menu): rebuilding the bone flags", g_s.ovr_rel == 1 ? "bind" : "game");
    }
    if (!ovr_change && p.skel == g_s.skel && p.total == g_s.total && p.slots == g_s.slots && !g_s.bones.empty() &&
        (in.model == g_s.flags_model || in.model == 0))
        return true;
    // 2026-12-09 transition: the rebuild below (bone records read through ~2-3 VirtualQuery each, plan, rolls) ran at
    // every start AND stop (the model went 0 <-> model); now once per skeleton / model, pre-warmed while idle
    transition::Scope ts_rb("pose.skeleton_rebuild");
    ++g_rebuilds;
    LARGE_INTEGER t_rb;  // 2026-12-11 pose stall: rebuild / bone read ms in the skeleton line
    QueryPerformanceCounter(&t_rb);
    if (in.model != g_s.flags_model) {  // 0.7.1: per-model pose_skip_<model16hex> / pose_bind_<model16hex>
        g_s.flags_model = in.model;
        char k[64];
        std::snprintf(k, sizeof(k), "pose_skip_%016llX", static_cast<unsigned long long>(in.model));
        g_s.model_skip = ini_prefixes(k, "");
        std::snprintf(k, sizeof(k), "pose_bind_%016llX", static_cast<unsigned long long>(in.model));
        g_s.model_bind = ini_prefixes(k, "");
        if (!g_s.model_skip.empty() || !g_s.model_bind.empty())
            PLOG("pose: model 0x%016llX: per-model pose_skip %s, pose_bind %s (added to the global lists)",
                 static_cast<unsigned long long>(in.model), join(g_s.model_skip).c_str(), join(g_s.model_bind).c_str());
    }
    std::vector<std::string> skip_pre = g_s.skip_prefixes, bind_pre = g_s.bind_prefixes;
    skip_pre.insert(skip_pre.end(), g_s.model_skip.begin(), g_s.model_skip.end());
    bind_pre.insert(bind_pre.end(), g_s.model_bind.begin(), g_s.model_bind.end());
    std::vector<skel::Bone> bones;
    LARGE_INTEGER t_rd;
    QueryPerformanceCounter(&t_rd);
    if (!skel::read_bones(p, bones, why)) {
        PWARN("pose: bones unreadable: %s", why.c_str());
        return false;
    }
    const double read_ms = qpc_us_since(t_rd) / 1000.0;
    const uint32_t n = p.total;
    std::vector<int> depth(n, -1);
    for (uint32_t i = 0; i < n; ++i) {  // depth by walking up (bounded)
        int d = 0, j = static_cast<int>(i);
        while (j >= 0 && d < 512) {
            j = bones[j].parent;
            ++d;
        }
        depth[i] = d;
    }
    g_s.order.resize(n);
    for (uint32_t i = 0; i < n; ++i) g_s.order[i] = static_cast<int>(i);
    std::stable_sort(g_s.order.begin(), g_s.order.end(), [&](int a, int b) { return depth[a] < depth[b]; });
    g_s.pslot.assign(n, -2);
    g_s.posed_name.assign(n, 0);
    g_s.bind_follow.assign(n, 0);
    g_s.skipped = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const int par = bones[i].parent;
        if (par < 0) g_s.pslot[i] = -1;
        else if (par < static_cast<int>(n) && bones[par].slot >= 0) g_s.pslot[i] = bones[par].slot;
        const bool named = std::strncmp(bones[i].name, "SKEL_", 5) == 0 || std::strncmp(bones[i].name, "RB_", 3) == 0;
        // pose_skip: SKEL_/RB_ bones left to the game (they follow their parent with the game's local)
        const bool skip = named && has_prefix(bones[i].name, skip_pre);
        g_s.posed_name[i] = named && !skip;
        g_s.skipped += (skip && bones[i].slot >= 0) ? 1u : 0u;
        g_s.bind_follow[i] = !g_s.posed_name[i] && has_prefix(bones[i].name, bind_pre);
        if (g_s.ovr_rel == 1 && !g_s.posed_name[i] && !named && !has_prefix(bones[i].name, g_s.ovr_keep))
            g_s.bind_follow[i] = 1;  // 2026-12-09 garments: ovr_rel=bind
    }
    // 2026-12-10 gun aim (SK8V gun_pose.h Compose): SKEL_Spine<d> bones blend from Skate's to GTA's object rotation
    // (weight from d at frame time, g_spine_full); every other bone under SKEL_Spine0 (neck, head, arms) follows with
    // GTA's local; SKEL_Neck0 / SKEL_Head then turn toward the aim (look_fwd: their forward from the bind pose).
    g_s.upper.assign(n, 0);
    g_s.spine_w.assign(n, 0.0f);
    for (uint32_t i = 0; i < n; ++i) {
        const char* nm = bones[i].name;
        if (std::strncmp(nm, "SKEL_Spine", 10) == 0 && nm[10] >= '0' && nm[10] <= '9' && nm[11] == 0) {
            g_s.spine_w[i] = float(nm[10] - '0' + 1);
            continue;
        }
        for (int a = bones[i].parent, guard = 0; a >= 0 && a < static_cast<int>(n) && guard < 64; a = bones[a].parent, ++guard)
            if (std::strcmp(bones[a].name, "SKEL_Spine0") == 0) {
                g_s.upper[i] = 1;
                break;
            }
    }
    g_s.left_arm.assign(n, 0);
    for (uint32_t i = 0; i < n; ++i)
        for (int a = static_cast<int>(i), guard = 0; a >= 0 && a < static_cast<int>(n) && guard < 64; a = bones[a].parent, ++guard)
            if (std::strcmp(bones[a].name, "SKEL_L_Clavicle") == 0) {
                g_s.left_arm[i] = 1;
                break;
            }
    {  // bind object rotation (parents first, by walking up) -> the look bones' forward in their own object frame
        g_s.look_fwd.assign(size_t(n) * 3, 0.0f);
        g_s.look_neck = g_s.look_head = g_s.pelvis = -1;
        for (uint32_t i = 0; i < n; ++i) {
            const bool neck = std::strcmp(bones[i].name, "SKEL_Neck0") == 0, head = std::strcmp(bones[i].name, "SKEL_Head") == 0;
            const bool pelvis = std::strcmp(bones[i].name, "SKEL_Pelvis") == 0;
            if (!neck && !head && !pelvis) continue;
            float q[4] = {0, 0, 0, 1};
            for (int a = static_cast<int>(i), guard = 0; a >= 0 && a < static_cast<int>(n) && guard < 64; a = bones[a].parent, ++guard) {
                float t[4];
                qmul(bones[a].bq, q, t);  // bind object = ... parent bind local * own bind local
                std::memcpy(q, t, sizeof(q));
            }
            qnorm(q);
            // the face is -Y in the bind pose (2026-12-10: +Y turned the head away from the aim; logged +Y -> (0, -1, 0))
            float c[4], v[4] = {0, -1, 0, 0}, tmp[4], r[4];  // face direction into the bone frame: conj(q) * v * q
            qconj(q, c);
            qmul(c, v, tmp);
            qmul(tmp, q, r);
            std::memcpy(&g_s.look_fwd[size_t(i) * 3], r, 3 * sizeof(float));
            (pelvis ? g_s.pelvis : neck ? g_s.look_neck : g_s.look_head) = static_cast<int>(i);
            PLOG("gun look: %s forward in its frame (%.2f, %.2f, %.2f)", bones[i].name, r[0], r[1], r[2]);
        }
    }
    g_s.cat_slot.assign(p.slots, 4);
    g_s.bone_of_slot.assign(p.slots, -1);
    for (uint32_t i = 0; i < n; ++i) {
        const int sl = bones[i].slot;
        if (sl < 0 || static_cast<uint32_t>(sl) >= p.slots) continue;
        const char* nm = bones[i].name;
        uint8_t c = 4;  // other helpers (MH_, BM_, PH_, CH_, OH_, ...)
        if (std::strncmp(nm, "SKEL_", 5) == 0) c = 0;
        else if (std::strncmp(nm, "RB_", 3) == 0) c = 1;
        else if (std::strncmp(nm, "GM_", 3) == 0) c = 2;
        else if (std::strncmp(nm, "FB_", 3) == 0 || std::strncmp(nm, "FACIAL_", 7) == 0) c = 3;
        g_s.cat_slot[sl] = c;
        g_s.bone_of_slot[sl] = static_cast<int>(i);
    }
    g_s.bones = std::move(bones);
    g_s.skel = p.skel;
    g_s.total = p.total;
    g_s.slots = p.slots;
    {  // 0.8.0b re-anchoring plan (animation-pipeline.md to-do 3)
        skel::ReanchorPlan* plan = nullptr;
        uint32_t no_anchor = 0;
        if (g_s.reanchor && !g_s.reanchor_pre.empty()) {
            plan = new skel::ReanchorPlan();
            plan->skel = p.skel;
            plan->total = p.total;
            plan->slots = p.slots;
            plan->use_bind = g_s.reanchor_bind;
            auto is_torso = [&](int j) {
                const char* nm = g_s.bones[j].name;
                return std::strcmp(nm, "SKEL_Pelvis") == 0 || std::strncmp(nm, "SKEL_Spine", 10) == 0;
            };
            // 0.8.8 (PORT.md section 29): a leg bone (thigh / calf / foot and their roll bones) under which an upper
            // garment's hem hangs: the hem follows the pelvis, not the raised thigh
            auto is_leg = [&](int j) {
                const char* nm = g_s.bones[j].name;
                return std::strstr(nm, "Thigh") || std::strstr(nm, "Calf") || std::strstr(nm, "Foot") ||
                       std::strstr(nm, "Toe") || std::strstr(nm, "Knee");
            };
            uint32_t follow_only = 0, hem = 0;
            for (int i : g_s.order) {
                const skel::Bone& b = g_s.bones[i];
                if (b.slot < 0 || g_s.posed_name[i] || !has_prefix(b.name, g_s.reanchor_pre)) continue;
                std::vector<int> chain;  // bone up to (not including) the anchor
                int j = i, anchor = -1;
                bool skipped_posed = false;
                const bool upper = std::strncmp(b.name, "GM_U", 4) == 0;
                for (int guard = 0; j >= 0 && guard < 64; ++guard) {
                    if (j != i) {
                        if (!g_s.reanchor_limb) {
                            if (is_torso(j)) {
                                anchor = j;
                                break;
                            }
                        } else if (g_s.posed_name[j]) {
                            if (is_torso(j) || !(upper && is_leg(j))) {
                                anchor = j;
                                break;
                            }
                            skipped_posed = true;  // the hem: walk on to SKEL_Pelvis
                        }
                    }
                    chain.push_back(j);
                    j = g_s.bones[j].parent;
                }
                if (anchor < 0 || g_s.bones[anchor].slot < 0 || g_s.pslot[i] < -1) {
                    ++no_anchor;
                    continue;
                }
                if (g_s.reanchor_limb && !skipped_posed) {
                    // anchor = the nearest Skate-posed ancestor: the writer already composes this bone from it (frame
                    // locals of the helpers in between, our injected anchor), and the post pass redoes it below a
                    // non-injected anchor. Nothing to re-anchor.
                    ++follow_only;
                    continue;
                }
                hem += skipped_posed ? 1u : 0u;
                skel::ReanchorBone rb;
                rb.slot = static_cast<int16_t>(b.slot);
                rb.parent_slot = static_cast<int16_t>(g_s.pslot[i]);
                rb.anchor_slot = static_cast<int16_t>(g_s.bones[anchor].slot);
                rb.path_off = static_cast<uint16_t>(plan->path.size());
                rb.path_len = static_cast<uint16_t>(chain.size());
                for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                    skel::ReanchorPath ph;
                    ph.bone = static_cast<int16_t>(*it);
                    std::memcpy(ph.bq, g_s.bones[*it].bq, sizeof(ph.bq));
                    std::memcpy(ph.bt, g_s.bones[*it].bt, sizeof(ph.bt));
                    plan->path.push_back(ph);
                }
                plan->b.push_back(rb);
            }
            if (g_s.reanchor_limb)
                PLOG("pose: re-anchoring (anchor limb, source %s): %zu bones (%s) re-anchored (%u upper-garment hem bones "
                     "under leg bones -> SKEL_Pelvis), %u follow their nearest Skate-posed ancestor (not planned), %zu path "
                     "steps, %u without an anchor",
                     g_s.reanchor_bind ? "bind" : "game", plan->b.size(), join(g_s.reanchor_pre).c_str(), hem,
                     follow_only, plan->path.size(), no_anchor);
            else
                PLOG("pose: re-anchoring (anchor torso, 0.8.0b rule, source %s): %zu bones (%s) to SKEL_Pelvis / "
                     "SKEL_Spine*, %zu path steps, %u without an anchor (left as before)",
                     g_s.reanchor_bind ? "bind" : "game", plan->b.size(), join(g_s.reanchor_pre).c_str(),
                     plan->path.size(), no_anchor);
            if (plan->b.empty()) delete plan, plan = nullptr;
        }
        skel::reanchor_set(plan);
    }
    g_s.replay_slots.clear();
    uint32_t posed = 0, held = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if(g_s.posed_name[i] && g_s.bones[i].slot>=0)g_s.replay_slots.push_back(i);
        posed += (g_s.posed_name[i] && g_s.bones[i].slot >= 0) ? 1u : 0u;
        held += (g_s.bind_follow[i] && g_s.bones[i].slot >= 0) ? 1u : 0u;
    }
    build_rolls();
    PLOG("pose: skeleton %p: %u bones, %u slots, %u SKEL_/RB_ bones with a slot (posed from the runtime), %u left to "
         "the game (pose_skip %s), %u held at bind (pose_bind %s); the other animated bones follow their parents; "
         "rebuilt in %.1f ms (bone reads %.1f ms)",
         reinterpret_cast<void*>(p.skel), p.total, p.slots, posed, g_s.skipped, join(skip_pre).c_str(), held,
         join(bind_pre).c_str(), qpc_us_since(t_rb) / 1000.0, read_ms);
    // 2026-12-09 fix: only a complete rebuild may reach the runtime; every rebuild invalidates the files written so
    // far this session (same folder name, other parents) and makes the ride / pre-warm send the character again
    g_s.skel_complete = p.slots * 2 >= p.total && posed >= 90;
    g_s.written.clear();
    g_s.char_set = false;
    if (!g_s.skel_complete)
        PWARN("pose: skeleton %p incomplete (%u of %u slots, %u SKEL_/RB_ posed): not sent to the runtime until a "
              "complete rebuild (GTA's animation stays meanwhile)",
              reinterpret_cast<void*>(p.skel), p.slots, p.total, posed);
    std::string rl;
    for (const State::Roll& r : g_s.rolls) {
        char b[96];
        std::snprintf(b, sizeof(b), "%s%s %.2f", rl.empty() ? "" : ", ", g_s.bones[r.bone].name, r.share);
        rl += b;
    }
    PLOG("pose: roll bones (twist share along the segment) %s: %s", g_s.rolls_on ? "posed like the game's expression"
                                                                                  : "OFF (pose_rolls=0: rigid)",
         rl.empty() ? "none found" : rl.c_str());
    return true;
}

// Plan helper: adds `follow` entries for every animated descendant reachable from `marked` (parents first).
// `mark` holds 1 for bones that already have an entry; returns entries written.
void add_followers(skel::PoseFrame& f, std::vector<uint8_t>& mark) {
    for (int i : g_s.order) {
        if (mark[i]) continue;
        const skel::Bone& b = g_s.bones[i];
        if (b.slot < 0 || b.parent < 0 || !mark[b.parent] || g_s.pslot[i] < -1) continue;
        skel::PoseEntry& e = f.e[f.n++];
        e = skel::PoseEntry{};
        e.slot = b.slot;
        e.parent_slot = g_s.pslot[i];
        e.mode = skel::kPoseFollow;
        mark[i] = 1;
    }
}

// ---- the head test ---------------------------------------------------------------------------------------------

void test_start(const TickIn& in) {
    if (g_s.test_on) return PLOG("pose hook test: already running");
    if (in.skating) return PWARN("pose hook test: not while skating (the skating pose owns the hook)");
    skel::Pose p;
    if (!resolve(in, p)) return PWARN("pose hook test: player skeleton not resolved");
    int head = -1;
    for (size_t i = 0; i < g_s.bones.size(); ++i)
        if (std::strcmp(g_s.bones[i].name, "SKEL_Head") == 0) head = static_cast<int>(i);
    if (head < 0 || g_s.bones[head].slot < 0 || g_s.pslot[head] < -1)
        return PWARN("pose hook test: SKEL_Head not animated");
    if (!hook_ready()) return;
    g_s.test_bone = head;
    g_s.test_on = true;
    g_s.test_t0 = GetTickCount64();
    g_s.test_end = g_s.test_t0 + static_cast<ULONGLONG>(g_s.test_secs * 1000.0f);
    g_s.test_ticks = g_s.test_holds = 0;
    PLOG("pose hook test: SKEL_Head (slot %d) swings +-%.0f deg about its local X (period 1.6 s) for %.0f s, written "
         "by the hook after the game's writer. Watch the head.",
         g_s.bones[head].slot, g_s.test_deg, g_s.test_secs);
}

void test_tick(const TickIn& in, skel::Pose& p, bool have) {
    const ULONGLONG now = GetTickCount64();
    if (!have || p.skel != g_s.skel) {
        g_s.test_on = false;
        skel::hook_set_target(0);
        skel::hook_clear();
        return PWARN("pose hook test: end (skeleton lost)");
    }
    (void)in;
    // did the record still hold the hook's value when the tick ran? (the hook writes after the game's writer)
    skel::HookStats s;
    skel::hook_stats(s);
    skel::Rec loc{};
    const int head = g_s.test_bone;
    if (s.applied && skel::read_rec(p.local_at(g_s.bones[head].slot), loc) && std::memcmp(loc.q, s.last_q, 16) == 0)
        ++g_s.test_holds;
    ++g_s.test_ticks;
    if (now >= g_s.test_end) {
        g_s.test_on = false;
        skel::hook_set_target(0);
        skel::hook_clear();
        PLOG("pose hook test: end after %u ticks: the head's local record held the hook's value at tick time on %u "
             "ticks (expected: nearly all). Visible = the head swung on screen.",
             g_s.test_ticks, g_s.test_holds);
        return;
    }
    const float t = static_cast<float>(now - g_s.test_t0) / 1000.0f;
    const float a = g_s.test_deg * std::sin(2.0f * kPi * t / 1.6f) * kPi / 180.0f;
    skel::PoseFrame& f = skel::hook_back_frame();
    f.skel = p.skel;
    f.slots = p.slots;
    f.total = p.total;
    f.n = 0;
    std::vector<uint8_t> mark(g_s.total, 0);
    skel::PoseEntry& e = f.e[f.n++];
    e = skel::PoseEntry{};
    e.slot = g_s.bones[head].slot;
    e.parent_slot = g_s.pslot[head];
    e.mode = skel::kPoseRotateLocal;
    e.q[0] = std::sin(a * 0.5f);
    e.q[1] = 0.0f;
    e.q[2] = 0.0f;
    e.q[3] = std::cos(a * 0.5f);
    mark[head] = 1;
    add_followers(f, mark);
    skel::hook_set_target(p.skel);
    skel::hook_publish();
    ++g_s.published;
}

// ---- skating: runtime pose -> model space ----------------------------------------------------------------------

void quat_from_axes(const float x[3], const float y[3], const float z[3], float q[4]) {
    // columns = bone axes in model space: m[r][c]
    const float m00 = x[0], m10 = x[1], m20 = x[2], m01 = y[0], m11 = y[1], m21 = y[2], m02 = z[0], m12 = z[1],
                m22 = z[2];
    const float tr = m00 + m11 + m22;
    if (tr > 0.0f) {
        const float s = std::sqrt(tr + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (m21 - m12) / s;
        q[1] = (m02 - m20) / s;
        q[2] = (m10 - m01) / s;
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q[3] = (m21 - m12) / s;
        q[0] = 0.25f * s;
        q[1] = (m01 + m10) / s;
        q[2] = (m02 + m20) / s;
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q[3] = (m02 - m20) / s;
        q[0] = (m01 + m10) / s;
        q[1] = 0.25f * s;
        q[2] = (m12 + m21) / s;
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q[3] = (m10 - m01) / s;
        q[0] = (m02 + m20) / s;
        q[1] = (m12 + m21) / s;
        q[2] = 0.25f * s;
    }
}

uint32_t call_set_char(SvSetCharacterFn f, void* rt, const SvCharacter* c, bool& fault) noexcept {
    __try {
        return f(rt, c);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fault = true;
        return 0;
    }
}
uint32_t call_get_pose(SvGetCharacterPoseFn f, void* rt, float* out, uint32_t cap, bool& fault) noexcept {
    __try {
        return f(rt, out, cap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fault = true;
        return 0;
    }
}

// skeleton.json for the runtime (ped.rs format), from the live skeleton. GTA VI has no SKEL_Neck_1 (ped.rs MAP needs
// it): SKEL_Neck0 (the neck base, parent of Neck1 -> Neck2 -> Head) carries that name here. Bone order = ours, so the
// runtime's pose index = our bone index.
// 0.7.1: translations x `scale` (the entity scale; ini pose_scale_skeleton). The runtime fits Skate's skater on the
// json's lengths and poses them in world units with no entity scale, and skate_tick divides the world translations
// by the entity scale: unscaled, Jason (scale 1.027) came out 2.6% short in model space and Lucia (0.942) 6.2% long
// (diag rt/bind 0.97 / 1.06, 2026-12-08). Scaled, world = the rendered size and model = bind.
// 2026-12-09 transition: split into folder / text / file write so the idle pre-warm can write it on a worker thread
// (the ride used to write ~100 KB from the tick at its first skating frame).
std::wstring skeleton_wdir(uint64_t model, float scale) {
    char hex[48];
    // the scale is in the folder name so a scaled skeleton never shares a path with the 0.7.0 unscaled one
    if (std::fabs(scale - 1.0f) < 1e-4f) std::snprintf(hex, sizeof(hex), "%016llX", static_cast<unsigned long long>(model));
    else
        std::snprintf(hex, sizeof(hex), "%016llX_s%04d", static_cast<unsigned long long>(model),
                      static_cast<int>(std::lround(scale * 1000.0f)));
    // 2026-12-09 anim-review: + "_b<bones>" (outfits change the bone count: 812 vs 817 for Lucia)
    if (g_s.skel_bone_key && !g_s.bones.empty()) {
        const size_t l = std::strlen(hex);
        std::snprintf(hex + l, sizeof(hex) - l, "_b%u", static_cast<unsigned>(g_s.bones.size()));
    }
    return g_s.dir + L"\\skeleton_" + std::wstring(hex, hex + std::strlen(hex)) + L"_sk8v";
}

std::string skeleton_json(float scale) {
    std::string js;
    js.reserve(g_s.bones.size() * 200 + 32);
    js += "{\"bones\":[\n";
    char b[512];
    for (size_t i = 0; i < g_s.bones.size(); ++i) {
        const skel::Bone& bn = g_s.bones[i];
        const char* name = std::strcmp(bn.name, "SKEL_Neck0") == 0 ? "SKEL_Neck_1" : bn.name;
        js += "{\"name\":\"";
        for (const char* c = name; *c; ++c)
            if (*c != '"' && *c != '\\') js += *c;
        std::snprintf(b, sizeof(b),
                      "\",\"tag\":%u,\"parent\":%d,\"r\":[%.7g,%.7g,%.7g,%.7g],\"t\":[%.7g,%.7g,%.7g],"
                      "\"s\":[%.7g,%.7g,%.7g]}%s\n",
                      bn.id16, bn.parent, bn.bq[0], bn.bq[1], bn.bq[2], bn.bq[3], bn.bt[0] * scale, bn.bt[1] * scale,
                      bn.bt[2] * scale, bn.bs[0], bn.bs[1], bn.bs[2], i + 1 < g_s.bones.size() ? "," : "");
        js += b;
    }
    js += "]}\n";
    return js;
}

bool write_skeleton_file(const std::wstring& root, const std::wstring& dir, const std::string& js) {
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring path = dir + L"\\skeleton.json";
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
    const bool ok = std::fwrite(js.data(), 1, js.size(), f) == js.size();
    return std::fclose(f) == 0 && ok;
}

bool was_written(const std::string& dir) {
    return std::find(g_s.written.begin(), g_s.written.end(), dir) != g_s.written.end();
}

std::string write_runtime_skeleton(uint64_t model, float scale) {
    const std::wstring dir = skeleton_wdir(model, scale);
    const std::string nd = narrow(dir);
    if (was_written(nd)) return nd;  // 2026-12-09 transition: once per session per (model, scale)
    if (!write_skeleton_file(g_s.dir, dir, skeleton_json(scale))) return {};
    g_s.written.push_back(nd);
    return nd;
}

float entity_scale(const skel::Entity& ent) {
    float sc = 1.0f;
    if (g_s.scale_skeleton) {
        sc = (ent.scale[0] + ent.scale[1] + ent.scale[2]) / 3.0f;
        if (!std::isfinite(sc) || sc < 0.5f || sc > 2.0f) sc = 1.0f;
    }
    return sc;
}

bool runtime_fns(void* mod) {
    if (g_s.fn_mod != mod) {
        g_s.fn_mod = mod;
        HMODULE m = static_cast<HMODULE>(mod);
        g_s.set_char = m ? reinterpret_cast<SvSetCharacterFn>(GetProcAddress(m, "sv_set_character")) : nullptr;
        g_s.get_pose = m ? reinterpret_cast<SvGetCharacterPoseFn>(GetProcAddress(m, "sv_get_character_pose")) : nullptr;
    }
    return g_s.set_char && g_s.get_pose;
}

// sv_set_character only queues a job: the runtime's worker loads the ped cache and fits Skate's skeleton to it.
// Returns false on a fault (runtime_faulted set).
bool send_character(void* rt, uint64_t model, float scale, const std::string& live, const char* why) {
    const std::string cache = narrow(g_s.dir) + "\\pedcache";  // non-null: the GTA ped, not Skate's skater
    SvCharacter c{};
    c.size = sizeof(c);
    c.model_hash = static_cast<uint32_t>(model);
    c.cache_root_utf8 = cache.c_str();
    c.triangle_budget = 0;
    c.live_skeleton_utf8 = live.c_str();
    bool fault = false;
    uint32_t ok = 0;
    {
        transition::Scope ts("pose.set_character");
        ok = call_set_char(g_s.set_char, rt, &c, fault);
    }
    if (fault) {
        g_s.runtime_faulted = true;
        PWARN("pose: sv_set_character faulted: skating pose off for this session");
        return false;
    }
    g_s.char_set = true;
    g_s.char_model = model;
    g_s.char_scale = scale;
    g_s.char_rt = rt;
    g_s.sent_scale = scale;
    g_s.sent_bones = static_cast<uint32_t>(g_s.bones.size());  // 2026-12-09 anim-review
    PLOG("pose: sv_set_character(model low 32 bits 0x%08X, scale %.3f, cache %s, live skeleton %s) -> %u (%s; the "
         "runtime log says whether it posed the live skeleton)",
         c.model_hash, scale, cache.c_str(), live.c_str(), ok, why);
    return true;
}

void stop_skating_pose(const char* why) {
    if (!g_s.skating_pose) return;
    g_s.skating_pose = false;
    // 2026-12-09 transition: char_set stays (the runtime keeps the character across rides; skate_tick re-sends it
    // for another model / scale / runtime handle, and once if a kept one gives no pose)
    g_s.refuse_logged = false;
    g_s.cov_logged = false;
    g_s.refuse_wait = 0;
    skel::hook_set_target(0);
    skel::hook_clear();
    PLOG("pose: skating pose off (%s): %u frames published, %u ticks without a full pose", why, g_s.pose_frames,
         g_s.pose_short);
    std::string rl;
    for (State::Roll& r : g_s.rolls) {
        char b[112];
        std::snprintf(b, sizeof(b), "%s%s %.1f%s", rl.empty() ? "" : ", ", g_s.bones[r.bone].name, r.max_deg,
                      r.clamped ? " (twist clamped)" : "");
        rl += b;
        if (r.clamped)
            std::snprintf(b, sizeof(b), "[%u]", r.clamped), rl += b;
        r.max_deg = 0.0f;
        r.clamped = 0;
        r.have_prev = false;
    }
    if (!rl.empty())
        PLOG("pose: diag ride end: largest roll-bone correction vs the runtime's rigid roll (deg, %s): %s",
             g_s.rolls_on ? "applied" : "measured only, pose_rolls=0", rl.c_str());
    g_s.diag_start_pending = true;
}

// GTA VI roll bones as the game's expression drives them (State::Roll). Measures the change against the runtime's
// rigid roll (the diagnostic) and, with pose_rolls=1, replaces it. Needs the runtime pose of the owner, its parent
// (or the hand) and the roll bone this frame.
void apply_rolls() {
    for (State::Roll& r : g_s.rolls) {
        r.valid = false;
        if (!g_s.rok[r.bone] || !g_s.rok[r.owner] || !g_s.rok[r.src] || (!r.forearm && !g_s.rok[r.owner_parent]))
            continue;
        const float* ro = &g_s.rq[size_t(r.owner) * 4];
        float c[4], loc[4], bc[4], d[4];
        if (!r.forearm) {  // the owner's own twist: d = bind^-1 * (parent^-1 * owner)
            qconj(&g_s.rq[size_t(r.owner_parent) * 4], c);
            qmul(c, ro, loc);
            qconj(g_s.bones[r.owner].bq, bc);
            qmul(bc, loc, d);
        } else {  // the hand's twist in the forearm frame: d = (forearm^-1 * hand) * bind^-1
            qconj(ro, c);
            qmul(c, &g_s.rq[size_t(r.src) * 4], loc);
            qconj(g_s.bones[r.src].bq, bc);
            qmul(loc, bc, d);
        }
        qnorm(d);
        float a = twist_rad(d, r.axis);
        // 0.7.1: unwrap against the last frame (no 360 deg jump of the share when the twist crosses +-180) and clamp
        // (the 0.7.0 rides restarted mid-fall showed source twists of -82 / +60 deg and corrections up to 89.9 deg)
        if (r.have_prev) {
            float dlt = a - r.prev_rad;
            while (dlt > kPi) dlt -= 2.0f * kPi;
            while (dlt < -kPi) dlt += 2.0f * kPi;
            a = r.prev_rad + dlt;
        }
        r.have_prev = true;
        if (g_s.twist_max_deg > 0.0f) {
            const float lim = g_s.twist_max_deg * kPi / 180.0f;
            if (a > lim || a < -lim) {
                a = std::clamp(a, -lim, lim);
                ++r.clamped;
            }
        }
        r.prev_rad = a;
        float tw[4], bq[4], l[4], out[4];
        qaxis(r.axis, r.forearm ? a * r.share : a * (r.share - 1.0f), tw);
        std::memcpy(bq, g_s.bones[r.bone].bq, sizeof(bq));
        qnorm(bq);
        qmul(tw, bq, l);
        qmul(ro, l, out);
        qnorm(out);
        float* rb = &g_s.rq[size_t(r.bone) * 4];
        r.last_deg = qangle_deg(out, rb);
        r.twist_deg = a * 180.0f / kPi;
        r.max_deg = std::max(r.max_deg, r.last_deg);
        r.valid = true;
        if (g_s.rolls_on) std::memcpy(rb, out, sizeof(out));
    }
}

// local rotation of bone i in this frame's runtime pose (parent's runtime pose, else the game's object record)
bool runtime_local(const skel::Pose& p, int i, float out[4]) {
    const int par = g_s.bones[i].parent;
    float pq[4] = {0, 0, 0, 1};
    if (par >= 0) {
        if (g_s.rok[par]) std::memcpy(pq, &g_s.rq[size_t(par) * 4], sizeof(pq));
        else {
            skel::Rec po{};
            if (g_s.bones[par].slot < 0 || !skel::read_rec(p.object_at(g_s.bones[par].slot), po)) return false;
            std::memcpy(pq, po.q, sizeof(pq));
        }
    }
    float c[4];
    qconj(pq, c);
    qmul(c, &g_s.rq[size_t(i) * 4], out);
    qnorm(out);
    return true;
}

// local-vs-bind angle and the twist about the bone's own segment (unit axis = direction to `child` in bind)
void vs_bind(const skel::Bone& b, const float local[4], int child, float& ang, float& twist) {
    float bq[4], bc[4], d[4];
    std::memcpy(bq, b.bq, sizeof(bq));
    qnorm(bq);
    ang = qangle_deg(local, bq);
    qconj(bq, bc);
    qmul(bc, local, d);
    float axis[3] = {1, 0, 0};
    if (child >= 0) {
        const float* t = g_s.bones[child].bt;
        const float n = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
        if (n > 1e-4f)
            for (int k = 0; k < 3; ++k) axis[k] = t[k] / n;
    }
    twist = twist_rad(d, axis) * 180.0f / kPi;
}

// At the first full pose of a ride (before the first publish: the records still hold the game's own animation):
// per key bone, the runtime's model-space orientation vs the game's, both locals vs the bind local (and their twist),
// and the bone's length: bind (= live skeleton) vs the runtime's posed segment vs the game's animated segment.
void diag_start(const skel::Pose& p, const skel::Entity& ent, uint64_t model) {
    static const char* const kBones[][2] = {
        {"SKEL_Spine3", "SKEL_Spine4"},          {"SKEL_Spine6", "SKEL_Neck0"},
        {"SKEL_L_Clavicle", "SKEL_L_UpperArm"},  {"SKEL_R_Clavicle", "SKEL_R_UpperArm"},
        {"SKEL_L_UpperArm", "SKEL_L_Forearm"},   {"SKEL_R_UpperArm", "SKEL_R_Forearm"},
        {"SKEL_L_Forearm", "SKEL_L_Hand"},       {"SKEL_R_Forearm", "SKEL_R_Hand"},
        {"SKEL_L_Hand", "SKEL_L_Finger20"},      {"SKEL_R_Hand", "SKEL_R_Finger20"},
        {"SKEL_Head", ""},
    };
    PLOG("pose: diag start (model 0x%016llX, %u bones, entity scale %.3f/%.3f, runtime skeleton written x %.3f: rt/bind "
         "expected %.2f): runtime (Skate fitted on this skeleton) vs the game's own animation this frame; lengths in "
         "model units: bind = live skeleton, rt = runtime pose, game = game pose",
         static_cast<unsigned long long>(model), g_s.total, ent.scale[0], ent.scale[2], g_s.sent_scale,
         ent.scale[0] > 1e-4f ? g_s.sent_scale / ent.scale[0] : 0.0f);
    g_s.ratio_model = model;
    g_s.ratios.clear();
    for (const auto& kb : kBones) {
        const int i = bone_by_name(kb[0]);
        const int c = kb[1][0] ? bone_by_name(kb[1]) : -1;
        if (i < 0) {
            PLOG("pose: diag %s: not in this skeleton", kb[0]);
            continue;
        }
        const skel::Bone& b = g_s.bones[i];
        skel::Rec go{}, gl{};
        const bool g_ok = b.slot >= 0 && skel::read_rec(p.object_at(b.slot), go) && skel::read_rec(p.local_at(b.slot), gl);
        if (!g_s.rok[i] || !g_ok) {
            PLOG("pose: diag %s: %s", kb[0], !g_s.rok[i] ? "not posed by the runtime (pose_skip or no matrix)"
                                                         : "game records unreadable");
            continue;
        }
        float rl[4] = {0, 0, 0, 1}, ra = 0, rtw = 0, ga = 0, gtw = 0;
        const bool rl_ok = runtime_local(p, i, rl);
        if (rl_ok) vs_bind(b, rl, c, ra, rtw);
        vs_bind(b, gl.q, c, ga, gtw);
        char len[160] = "";
        if (c >= 0) {
            const float* bt = g_s.bones[c].bt;
            const float lb = std::sqrt(bt[0] * bt[0] + bt[1] * bt[1] + bt[2] * bt[2]);
            float lr = -1.0f, lg = -1.0f;
            if (g_s.rok[c]) {
                const float* a = &g_s.rtr[size_t(i) * 3];
                const float* z = &g_s.rtr[size_t(c) * 3];
                lr = std::sqrt((z[0] - a[0]) * (z[0] - a[0]) + (z[1] - a[1]) * (z[1] - a[1]) + (z[2] - a[2]) * (z[2] - a[2]));
            }
            skel::Rec co{};
            if (g_s.bones[c].slot >= 0 && skel::read_rec(p.object_at(g_s.bones[c].slot), co))
                lg = std::sqrt((co.t[0] - go.t[0]) * (co.t[0] - go.t[0]) + (co.t[1] - go.t[1]) * (co.t[1] - go.t[1]) +
                               (co.t[2] - go.t[2]) * (co.t[2] - go.t[2]));
            std::snprintf(len, sizeof(len), "; length to %s: bind %.3f, rt %.3f, game %.3f (rt/bind %.2f)", kb[1], lb,
                          lr, lg, lb > 1e-4f && lr >= 0.0f ? lr / lb : 0.0f);
            if (lb > 1e-4f && lr >= 0.0f) g_s.ratios.emplace_back(std::string(kb[0]) + "->" + kb[1], lr / lb);
        }
        PLOG("pose: diag %s: rt vs game (model space) %.1f deg; local vs bind: rt %.1f (twist %+.1f), game %.1f "
             "(twist %+.1f)%s",
             kb[0], qangle_deg(&g_s.rq[size_t(i) * 4], go.q), rl_ok ? ra : -1.0f, rtw, ga, gtw, len);
    }
    std::string rl;
    for (const State::Roll& r : g_s.rolls) {
        if (!r.valid) continue;
        char b[112];
        std::snprintf(b, sizeof(b), "%s%s twist %+.1f -> %.1f", rl.empty() ? "" : ", ", g_s.bones[r.bone].name,
                      r.twist_deg, r.last_deg);
        rl += b;
    }
    PLOG("pose: diag start rolls (source twist deg -> correction deg vs rigid): %s", rl.empty() ? "none" : rl.c_str());
}

// Every pose_diag_seconds while riding: clavicle and upper-arm locals vs bind, and the shoulder/wrist/thigh roll
// corrections (the records hold our pose by now, so no game comparison).
void diag_periodic(const skel::Pose& p) {
    std::string s;
    for (const char* n : {"SKEL_L_Clavicle", "SKEL_R_Clavicle", "SKEL_L_UpperArm", "SKEL_R_UpperArm"}) {
        const int i = bone_by_name(n);
        float rl[4];
        if (i < 0 || !g_s.rok[i] || !runtime_local(p, i, rl)) continue;
        const int c = bone_by_name(std::strstr(n, "Clavicle") ? (n[5] == 'L' ? "SKEL_L_UpperArm" : "SKEL_R_UpperArm")
                                                              : (n[5] == 'L' ? "SKEL_L_Forearm" : "SKEL_R_Forearm"));
        float a = 0, tw = 0;
        vs_bind(g_s.bones[i], rl, c, a, tw);
        char b[96];
        std::snprintf(b, sizeof(b), "%s%s %.1f (twist %+.1f)", s.empty() ? "" : ", ", n + 5, a, tw);
        s += b;
    }
    std::string rs;
    for (const State::Roll& r : g_s.rolls) {
        if (!r.valid || std::strstr(g_s.bones[r.bone].name, "01") == nullptr) continue;
        char b[96];
        std::snprintf(b, sizeof(b), "%s%s %.1f (max %.1f)", rs.empty() ? "" : ", ", g_s.bones[r.bone].name + 3,
                      r.last_deg, r.max_deg);
        rs += b;
    }
    PLOG("pose: diag: rt local vs bind (deg): %s | roll corrections now (max this ride): %s", s.c_str(), rs.c_str());
}

void skate_tick(const TickIn& in, skel::Pose& p, bool have) {
    if (!(in.presentation_flags & 1)) {
        if (!g_s.flags_warned) {
            g_s.flags_warned = true;
            PWARN("pose: presentation_flags bit 0 is clear: the runtime skins its own skater and publishes no "
                  "character pose. Set presentation_flags=1 (ini) to pose the GTA ped.");
        }
        return stop_skating_pose("presentation_flags");
    }
    if (!have) return stop_skating_pose("skeleton not resolved");
    if (g_s.runtime_faulted || g_s.char_failed) return;
    if (!runtime_fns(in.mod)) {
        g_s.char_failed = true;
        return PWARN("pose: the runtime has no sv_set_character / sv_get_character_pose: no skating pose");
    }
    {
        transition::Scope ts("pose.hook_install");
        if (!hook_ready()) return;
    }
    if (!g_s.skating_pose) {
        g_s.skating_pose = true;
        g_s.pose_frames = g_s.pose_short = 0;
        g_s.no_pose_logged = false;
        g_s.clothes_diag_pending = true;
        g_s.ride_ticks = 0;
        g_s.kept_resent = false;
        g_s.char_kept = g_s.char_set;  // decided below (model / scale / runtime handle)
    }
    ++g_s.ride_ticks;
    if (g_s.char_set && g_s.char_model != in.model) {
        PLOG("pose: player model changed 0x%016llX -> 0x%016llX: re-sending the character to the runtime",
             static_cast<unsigned long long>(g_s.char_model), static_cast<unsigned long long>(in.model));
        g_s.char_set = false;
        g_s.no_pose_logged = false;
        g_s.diag_start_pending = true;
    }
    skel::Entity ent{};
    LARGE_INTEGER tr;
    QueryPerformanceCounter(&tr);
    const bool ent_ok = skel::read_entity_tick(p, ent);
    g_s.t_read += qpc_us_since(tr);
    if (!ent_ok) return;
    // 2026-12-09 transition: the character stays with the runtime across rides; re-sent only for another model, a
    // changed entity scale or a new runtime handle (recovery). Pre-warmed while idle when possible (prewarm_tick).
    const float sc = entity_scale(ent);
    if (g_s.char_set && (g_s.char_rt != in.rt || std::fabs(sc - g_s.char_scale) > 0.002f)) {
        PLOG("pose: character re-sent: %s (scale %.3f -> %.3f)", g_s.char_rt != in.rt ? "new runtime handle" : "entity scale changed",
             g_s.char_scale, sc);
        g_s.char_set = false;
    }
    // 2026-12-09 anim-review: another outfit can add / remove bones (812 -> 817): the runtime must get the new json
    if (g_s.char_set && g_s.skel_bone_key && g_s.sent_bones != g_s.total) {
        PLOG("pose: character re-sent: bone count changed %u -> %u (outfit change)", g_s.sent_bones, g_s.total);
        g_s.char_set = false;
    }
    if (!g_s.char_set && !g_s.skel_complete) return;  // wait for a complete rebuild (see State::skel_complete)
    if (!g_s.char_set) {
        g_s.char_kept = false;
        if (g_s.scale_skeleton && sc == 1.0f && std::fabs((ent.scale[0] + ent.scale[1] + ent.scale[2]) / 3.0f - 1.0f) > 1e-3f)
            PWARN("pose: entity scale %.3f/%.3f/%.3f out of range: runtime skeleton unscaled", ent.scale[0],
                  ent.scale[1], ent.scale[2]);
        std::string live;
        {
            transition::Scope ts("pose.write_skeleton");
            live = write_runtime_skeleton(in.model, sc);
        }
        if (live.empty()) {
            g_s.char_failed = true;
            return PWARN("pose: can't write the runtime skeleton.json under %s", narrow(g_s.dir).c_str());
        }
        PLOG("pose: runtime skeleton for model 0x%016llX at bind translations x %.3f (entity scale %.3f/%.3f/%.3f, "
             "pose_scale_skeleton %d): %s",
             static_cast<unsigned long long>(in.model), sc, ent.scale[0], ent.scale[1], ent.scale[2],
             g_s.scale_skeleton ? 1 : 0, live.c_str());
        if (!send_character(in.rt, in.model, sc, live, "at the ride's first frame (not pre-warmed)")) return;
    } else if (g_s.ride_ticks == 1) {
        PLOG("pose: character model 0x%016llX (scale %.3f) already with the runtime: no sv_set_character this ride",
             static_cast<unsigned long long>(g_s.char_model), g_s.char_scale);
    }
    g_s.mats.resize(size_t(g_s.total) * 16);
    bool fault = false;
    LARGE_INTEGER tg;
    QueryPerformanceCounter(&tg);
    uint32_t n = 0;
    {
        transition::Scope ts("pose.get_pose");
        if(rideclip::playing && rideclip::pose_sample(g_s.mats,&g_s.replay_slots)){
            n=g_s.total;
        } else {
            n = call_get_pose(g_s.get_pose, in.rt, g_s.mats.data(), g_s.total, fault);
            if(!fault && n==g_s.total && rideclip::capturing)
                rideclip::capture_pose(g_s.mats,g_s.replay_slots);
            if(!fault && n==g_s.total && !rideclip::playing) rideclip::pose_sample(g_s.mats,&g_s.replay_slots);
        }
    }
    g_s.t_getpose += qpc_us_since(tg);
    if (fault) {
        g_s.runtime_faulted = true;
        stop_skating_pose("sv_get_character_pose faulted");
        return PWARN("pose: sv_get_character_pose faulted: skating pose off for this session");
    }
    // 2026-12-09 transition fallback: a kept character with no full pose 60 ticks into the ride (a runtime build that
    // drops the character on deactivate?): send it again once
    if (n != g_s.total && g_s.char_kept && !g_s.kept_resent && g_s.ride_ticks > 60) {
        g_s.kept_resent = true;
        PWARN("pose: kept character gave no full pose after %u ticks (%u of %u bones): sending sv_set_character again",
              g_s.ride_ticks, n, g_s.total);
        const std::string live = write_runtime_skeleton(in.model, sc);
        if (!live.empty()) send_character(in.rt, in.model, sc, live, "fallback re-send");
    }
    if (n != g_s.total) {
        ++g_s.pose_short;
        if (!g_s.no_pose_logged) {
            g_s.no_pose_logged = true;
            PLOG("pose: runtime pose has %u of %u bones (still loading, or the character was not fitted: see the "
                 "runtime log); GTA's animation stays until it has all",
                 n, g_s.total);
        }
        skel::hook_set_target(0);
        return;
    }
    // pass 1: the runtime's world matrices -> model space, for every bone it poses
    LARGE_INTEGER tp;
    QueryPerformanceCounter(&tp);
    const size_t nb = g_s.total;
    g_s.rq.assign(nb * 4, 0.0f);
    g_s.rtr.assign(nb * 3, 0.0f);
    g_s.rok.assign(nb, 0);
    for (size_t i = 0; i < nb; ++i) {
        if (!g_s.posed_name[i] || g_s.bones[i].slot < 0) continue;
        const float* m = &g_s.mats[i * 16];
        bool finite = true;
        for (int k = 0; k < 16; ++k) finite = finite && std::isfinite(m[k]);
        if (!finite) continue;
        float ax[3][3], t[3];
        const auto& offset=rideclip::flight.delta;
        const float d[3] = {m[12]+offset.x-ent.t_world[0], m[13]+offset.y-ent.t_world[1], m[14]+offset.z-ent.t_world[2]};
        for (int r = 0; r < 3; ++r) {  // model component r = dot(entity row r, world vector)
            t[r] = (ent.r[r][0] * d[0] + ent.r[r][1] * d[1] + ent.r[r][2] * d[2]) /
                   (ent.scale[r] != 0.0f ? ent.scale[r] : 1.0f);
            for (int a = 0; a < 3; ++a)
                ax[a][r] = ent.r[r][0] * m[a * 4 + 0] + ent.r[r][1] * m[a * 4 + 1] + ent.r[r][2] * m[a * 4 + 2];
        }
        for (auto& v : ax) {
            const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (l > 1e-6f)
                for (float& comp : v) comp /= l;
        }
        quat_from_axes(ax[0], ax[1], ax[2], &g_s.rq[i * 4]);
        qnorm(&g_s.rq[i * 4]);
        std::memcpy(&g_s.rtr[i * 3], t, sizeof(t));
        g_s.rok[i] = 1;
    }
    // 2026-12-10 (user: the minimap arrow / GTA facing did not match the walking body): Skate's pelvis facing in the world
    // (its face axis from the bind pose through its world axes), as a GTA heading for the walking placement
    if (g_s.pelvis >= 0 && static_cast<size_t>(g_s.pelvis) < nb && g_s.rok[g_s.pelvis]) {
        const float* m = &g_s.mats[size_t(g_s.pelvis) * 16];
        const float* fl = &g_s.look_fwd[size_t(g_s.pelvis) * 3];
        float fw[3];
        for (int k = 0; k < 3; ++k) fw[k] = fl[0] * m[0 * 4 + k] + fl[1] * m[1 * 4 + k] + fl[2] * m[2 * 4 + k];
        if (fw[0] * fw[0] + fw[1] * fw[1] > 1e-4f) {
            g_body_hdg.store(std::atan2(-fw[0], fw[1]));  // GTA heading: forward = (-sin h, cos h)
            g_body_at.store(GetTickCount64());
        }
    }
    // GTA VI roll bones (the runtime moved them rigidly), measured always, replaced with pose_rolls=1
    apply_rolls();
    const ULONGLONG now = GetTickCount64();
    if (g_s.diag_start_pending) {
        g_s.diag_start_pending = false;
        transition::Scope ts("pose.diag_start");
        // 2026-12-09 lifecycle: ~11 ms on every start's first frame; off by default (ini pose_diag_start=1)
        if (g_s.diag_start_on) diag_start(p, ent, in.model);  // before the first publish: the records still hold the game's pose
        g_s.next_diag = now + static_cast<ULONGLONG>(std::max(g_s.diag_secs, 1)) * 1000;
    } else if (g_s.diag_secs > 0 && now >= g_s.next_diag) {
        g_s.next_diag = now + static_cast<ULONGLONG>(g_s.diag_secs) * 1000;
        diag_periodic(p);
    }
    skel::PoseFrame& f = skel::hook_back_frame();
    f.skel = p.skel;
    f.slots = p.slots;
    f.total = p.total;
    f.n = 0;
    // pass 2, parents first: posed bones (SKEL_*/RB_* minus pose_skip) take the runtime's model-space transform;
    // every other animated bone under an already written bone (face, garments, helpers) keeps the game's local and
    // follows its parent, or is held at its bind local (pose_bind)
    //
    // 0.7.2 pose_mode=output: every set-object entry whose parent is posed this frame (or is the root record) also
    // carries its LOCAL (parent-relative) transform, and every pose_bind entry its bind local; the hook writes those
    // into the anim output before the game's writer runs, so the writer and every later consumer of that frame
    // (attachments such as hats, fragment / clothing sync: PORT.md section 20) see Skate's pose. Bones under a
    // helper parent (SKEL_*_Scapula / Acromion under BM_*_Clavicle, SKEL_*_Collarbone under MH_Sternum) are only
    // posed after the writer (their parent's object is not known before it).
    skel::Rec root{};
    QueryPerformanceCounter(&tr);
    const bool root_ok = skel::read_rec_tick(p.root_at(), root);
    const double root_us = qpc_us_since(tr);
    g_s.t_read += root_us;
    std::vector<uint8_t>& done = g_s.done;  // 0.8.0: reused scratch (no per-tick allocation)
    done.assign(g_s.total, 0);
    g_s.inject_planned = 0;
    for (int i : g_s.order) {
        const skel::Bone& b = g_s.bones[i];
        if (b.slot < 0 || g_s.pslot[i] < -1) continue;
        const bool parent_ok = b.parent < 0 || done[b.parent] || !g_s.posed_name[b.parent];
        // 2026-12-10 gun aim: GTA's locals for the bones above the waist blend (the fully-GTA spine keeps GTA's shape:
        // its positions too, not Skate's), minus the left arm when aiming one-armed
        const bool up = g_upper_gta.load(std::memory_order_relaxed);
        const bool spine_gta = up && i < static_cast<int>(g_s.spine_w.size()) && g_s.spine_w[i] > 0.0f &&
                               static_cast<int>(g_s.spine_w[i]) - 1 >= g_spine_full.load(std::memory_order_relaxed);
        const bool one_arm = g_one_arm.load(std::memory_order_relaxed) && i < static_cast<int>(g_s.left_arm.size()) && g_s.left_arm[i];
        const bool gta_upper = spine_gta || (up && i < static_cast<int>(g_s.upper.size()) && g_s.upper[i] && !one_arm);
        if (g_s.posed_name[i] && !gta_upper && parent_ok && g_s.rok[i]) {
            skel::PoseEntry& e = f.e[f.n++];
            e = skel::PoseEntry{};
            e.slot = b.slot;
            e.bone = static_cast<int16_t>(i);
            e.parent_slot = g_s.pslot[i];
            e.mode = skel::kPoseSetObject;
            std::memcpy(e.q, &g_s.rq[size_t(i) * 4], sizeof(e.q));
            std::memcpy(e.t, &g_s.rtr[size_t(i) * 3], sizeof(e.t));
            // parent transform for the local: our posed parent (scale 1, as the game's records hold), or the root
            const float* pq = nullptr;
            const float* pt = nullptr;
            float ps[3] = {1, 1, 1};
            if (b.parent < 0) {
                if (root_ok) pq = root.q, pt = root.t, ps[0] = root.s[0], ps[1] = root.s[1], ps[2] = root.s[2];
            } else if (g_s.posed_name[b.parent] && g_s.rok[b.parent] && done[b.parent]) {
                pq = &g_s.rq[size_t(b.parent) * 4];
                pt = &g_s.rtr[size_t(b.parent) * 3];
            }
            if (g_s.output_mode && pq) {
                float pc[4];
                qconj(pq, pc);
                qmul(pc, e.q, e.lq);
                qnorm(e.lq);
                const float d[4] = {e.t[0] - pt[0], e.t[1] - pt[1], e.t[2] - pt[2], 0.0f};
                float tmp[4], r[4];
                qmul(pc, d, tmp);
                qmul(tmp, pq, r);  // conj(P) * d * P
                for (int k = 0; k < 3; ++k) e.lt[k] = ps[k] != 0.0f ? r[k] / ps[k] : r[k];
                bool fin = true;
                for (int k = 0; k < 4; ++k) fin = fin && std::isfinite(e.lq[k]);
                for (int k = 0; k < 3; ++k) fin = fin && std::isfinite(e.lt[k]);
                e.inject = fin ? 1 : 0;
                g_s.inject_planned += e.inject;
            }
            if (one_arm && b.parent >= 0 && g_s.rok[b.parent]) {
                // 2026-12-10 (user): the one-arm left arm hangs off GTA's torso (above the waist transition) with Skate's
                // arm shape: Skate's local against Skate's parent, set as the local under the parent as it is now
                const float* sq = &g_s.rq[size_t(b.parent) * 4];
                const float* st = &g_s.rtr[size_t(b.parent) * 3];
                float pc[4], lq[4], tmp[4], r[4];
                qconj(sq, pc);
                qmul(pc, e.q, lq);
                qnorm(lq);
                const float dv[4] = {e.t[0] - st[0], e.t[1] - st[1], e.t[2] - st[2], 0.0f};
                qmul(pc, dv, tmp);
                qmul(tmp, sq, r);
                e.mode = skel::kPoseSetLocal;
                std::memcpy(e.q, lq, sizeof(e.q));
                for (int k = 0; k < 3; ++k) e.t[k] = r[k];
                g_s.inject_planned -= e.inject;
                e.inject = 0;
            } else if (g_upper_gta.load(std::memory_order_relaxed) && i < static_cast<int>(g_s.spine_w.size()) && g_s.spine_w[i] > 0.0f) {
                e.mode = skel::kPoseGameRot;  // 2026-12-10 gun aim: rotation toward GTA's, applied after the writer
                g_s.inject_planned -= e.inject;
                e.inject = 0;
                const int d = static_cast<int>(g_s.spine_w[i]) - 1, full = std::max(0, g_spine_full.load(std::memory_order_relaxed));
                e.lt[0] = d >= full ? 1.0f : float(d + 1) / float(full + 1);
            }
            done[i] = 1;
            continue;
        }
        if (b.parent >= 0 && done[b.parent]) {
            skel::PoseEntry& e = f.e[f.n++];
            e = skel::PoseEntry{};
            e.slot = b.slot;
            e.bone = static_cast<int16_t>(i);
            e.parent_slot = g_s.pslot[i];
            if (g_s.bind_follow[i]) {
                e.mode = skel::kPoseSetLocal;
                std::memcpy(e.q, b.bq, sizeof(e.q));
                std::memcpy(e.t, b.bt, sizeof(e.t));
                if (g_s.output_mode) {
                    std::memcpy(e.lq, b.bq, sizeof(e.lq));
                    std::memcpy(e.lt, b.bt, sizeof(e.lt));
                    e.inject = 1;
                    ++g_s.inject_planned;
                }
            } else if (g_upper_gta.load(std::memory_order_relaxed) && g_look.load(std::memory_order_relaxed) &&
                       (static_cast<int>(i) == g_s.look_neck || static_cast<int>(i) == g_s.look_head)) {
                // 2026-12-10 gun aim: GTA's local, then turned toward the aim (neck 40 % up to 30 deg, head the rest up to 60)
                const bool neck = static_cast<int>(i) == g_s.look_neck;
                e.mode = skel::kPoseFollowLook;
                std::memcpy(e.q, &g_s.look_fwd[size_t(i) * 3], 3 * sizeof(float));
                for (int k = 0; k < 3; ++k) e.t[k] = g_look_dir[k].load(std::memory_order_relaxed);
                e.lt[0] = neck ? 0.4f : 1.0f;
                e.lt[1] = (neck ? 30.0f : 60.0f) * kPi / 180.0f;
            } else {
                e.mode = skel::kPoseFollow;
            }
            done[i] = 1;
        }
    }
    g_s.n_entries += f.n;
    g_s.t_pass += qpc_us_since(tp) - root_us;
    QueryPerformanceCounter(&tp);
    struct PubTimer {  // every return below
        LARGE_INTEGER t;
        ~PubTimer() { g_s.t_pub += qpc_us_since(t); }
    } pub_timer{tp};
    // 2026-12-09 garments: coverage of the full-skeleton write, once per ride: every animated bone of all parts should
    // be in the frame (set object / follow / bind local); "unreached" = no posed ancestor (free roots such as
    // PH_GroundReference, OH_*: left to the game)
    if (!g_s.cov_logged) {
        g_s.cov_logged = true;
        uint32_t n_set = 0, n_fol = 0, n_bind = 0, n_un = 0, n_noslot = 0;
        uint32_t per_part[skel::kMaxParts] = {}, per_part_done[skel::kMaxParts] = {};
        std::string un;
        for (uint32_t k = 0; k < f.n; ++k) {
            const uint8_t m = f.e[k].mode;
            n_set += m == skel::kPoseSetObject, n_fol += m == skel::kPoseFollow, n_bind += m == skel::kPoseSetLocal;
        }
        for (size_t i = 0; i < g_s.bones.size(); ++i) {
            const skel::Bone& b = g_s.bones[i];
            const uint32_t pt = std::min<uint32_t>(b.part, skel::kMaxParts - 1);
            ++per_part[pt];
            if (b.slot < 0 || g_s.pslot[i] < -1) {
                ++n_noslot;
                continue;
            }
            if (done[i]) {
                ++per_part_done[pt];
                continue;
            }
            ++n_un;
            if (un.size() < 200) un += std::string(un.empty() ? "" : ", ") + b.name;
        }
        std::string pp;
        for (uint32_t k = 0; k < skel::kMaxParts; ++k)
            if (per_part[k]) {
                char b[32];
                std::snprintf(b, sizeof(b), "%s%u:%u/%u", pp.empty() ? "" : " ", k, per_part_done[k], per_part[k]);
                pp += b;
            }
        PLOG("pose: full-skeleton write (ovr_rel=%s): %u bones, %u entries: set object %u, follow %u, bind local %u; "
             "not animated %u, unreached %u%s%s; per part written/bones %s",
             g_s.ovr_rel == 1 ? "bind" : "game", static_cast<unsigned>(g_s.bones.size()), f.n, n_set, n_fol, n_bind,
             n_noslot, n_un, un.empty() ? "" : ": ", un.c_str(), pp.c_str());
    }
    // 0.8.0 A/B "Pose: publish to the hook": off = everything above still runs (the tick's cost), but the hook gets
    // no target (the game's animation stays): separates the tick's cost from the hook / game-side cost
    const bool pub = g_s.publish.load();
    if (pub != g_s.last_publish) {
        g_s.last_publish = pub;
        PLOG("pose: publish to the hook %s (A/B: the tick still computes the pose)", pub ? "ON" : "OFF");
    }
    if (!pub) {
        skel::hook_set_target(0);
        return;
    }
    skel::hook_set_target(p.skel);
    // 0.8.0b: once per ride (after ~30 published frames, when the hook has read the index table): refusal per bone
    if (g_s.output_mode && !g_s.refuse_logged && ++g_s.refuse_wait >= 30) {
        static skel::InjCode codes[skel::kMaxBones];
        const uint32_t nc = skel::inj_codes(f, codes, skel::kMaxBones);
        skel::HookStats hs;
        skel::hook_stats(hs);
        if (nc || g_s.refuse_wait > 300) {
            g_s.refuse_logged = true;
            std::string line;
            int on_line = 0;
            PLOG("pose: injection: %u of %u flagged bones have a channel the index table refuses (once per ride):", nc,
                 g_s.inject_planned);
            for (uint32_t k = 0; k < nc; ++k) {
                const skel::InjCode& c = codes[k];
                char b[160];
                std::snprintf(b, sizeof(b), "%s%s rot=%s trans=%s", on_line ? "; " : "",
                              c.bone >= 0 && static_cast<size_t>(c.bone) < g_s.bones.size() ? g_s.bones[c.bone].name : "?",
                              c.rot ? skel::inj_cat_name(c.rot) : "ok", c.trans ? skel::inj_cat_name(c.trans) : "ok");
                line += b;
                if (++on_line == 6 || k + 1 == nc) {
                    PLOG("pose:   %s", line.c_str());
                    line.clear();
                    on_line = 0;
                }
            }
        }
    }
    skel::hook_publish();
    ++g_s.pose_frames;
    ++g_s.published;
    if (g_s.clothes_diag_pending && !g_s.clothes_diag_running) {
        // 0.7.2: once per ride, at the first publish: what rewrites our bones after the write (by the next frame),
        // and which other skeletons are posed from the player's anim output
        g_s.clothes_diag_pending = false;
        g_s.clothes_diag_running = true;
        transition::Scope ts("pose.clothes_diag_arm");
        skel::hook_diag_arm(g_s.cat_slot.data(), static_cast<uint32_t>(g_s.cat_slot.size()), 1500);
        PLOG("pose: clothes diag armed (pose_mode %s; %u entries, %u flagged for the anim output)",
             g_s.output_mode ? "output" : "after_writer", f.n, g_s.inject_planned);
    }
}

// 0.7.2: the clothes diag's result (once per ride), see skel::HookDiag
void clothes_diag_log() {
    if (!g_s.clothes_diag_running) return;
    skel::HookDiag d;
    if (!skel::hook_diag_take(d)) return;
    g_s.clothes_diag_running = false;
    static const char* const kCat[skel::kCats] = {"SKEL", "RB", "GM(cloth)", "face", "helpers"};
    if (!d.rewrite_done) {
        PLOG("pose: clothes diag: rewrite check did not complete (no applied frame followed by a writer call in "
             "the window)");
    } else {
        PLOG("pose: clothes diag: bones changed after our write by the player's next writer call (%u ms later, "
             "pose buffer %s, %u slots):",
             d.ms_between, d.buf_moved ? "moved (copy)" : "same", d.slots);
        for (int c = 0; c < skel::kCats; ++c) {
            std::string names;
            for (int k = 0; k < 6; ++k) {
                const int sl = d.first_changed[c][k];
                if (sl < 0) break;
                const int bi = static_cast<size_t>(sl) < g_s.bone_of_slot.size() ? g_s.bone_of_slot[sl] : -1;
                names += names.empty() ? "" : ",";
                names += bi >= 0 ? g_s.bones[bi].name : "?";
            }
            PLOG("pose: clothes diag:   %-9s %u of %u changed (local %u, object %u; object max %.3f m / %.1f deg)%s%s",
                 kCat[c], std::max(d.changed_local[c], d.changed_object[c]), d.total[c], d.changed_local[c],
                 d.changed_object[c], d.max_obj_dt[c], d.max_obj_deg[c], names.empty() ? "" : " e.g. ",
                 names.c_str());
        }
    }
    PLOG("pose: clothes diag: player writer calls %u in the window (anim output changed %u times), caller ret image+0x%llX; "
         "index table: %s, %u bones, %u B, frame spans %u floats, %u bones with private rot+trans tracks, %u "
         "offsets with bit 15",
         d.player_calls, d.src_changes, static_cast<unsigned long long>(d.player_ret), d.tab_ok ? "ok" : "NOT ok",
         d.tab_bones, d.tab_bytes, d.frame_floats, d.private_bones, d.high_bit);
    if (d.nsib == 0) {
        PLOG("pose: clothes diag: no other skeleton was posed from the player's anim output / index table");
    } else {
        for (uint32_t k = 0; k < d.nsib && k < 8; ++k) {
            const auto& sb = d.sib[k];
            PLOG("pose: clothes diag: other skeleton %p (%u bones, %u slots) posed %u times from the player's %s%s, "
                 "caller ret image+0x%llX",
                 reinterpret_cast<void*>(sb.skel), sb.total, sb.slots, sb.calls, sb.same_src ? "anim output" : "",
                 sb.same_idx ? (sb.same_src ? " + index table" : "index table") : "",
                 static_cast<unsigned long long>(sb.ret));
        }
        if (d.sib_overflow) PLOG("pose: clothes diag: ... and %u more calls from further skeletons", d.sib_overflow);
    }
    // 0.8.0: index table per channel, the injection's categories so far
    for (int ch = 0; ch < 2; ++ch) {
        std::string c;
        for (int k = 0; k < skel::kInjCats; ++k) {
            if (!d.chan_codes[ch][k]) continue;
            char b[64];
            std::snprintf(b, sizeof(b), "%s%s %u", c.empty() ? "" : ", ", skel::inj_cat_name(k), d.chan_codes[ch][k]);
            c += b;
        }
        PLOG("pose: clothes diag: index table, %s channel of %u bones: %s", ch ? "translation" : "rotation",
             d.tab_bones, c.c_str());
    }
    {
        skel::HookStats st;
        skel::hook_stats(st);
        std::string c;
        for (int k = 0; k < skel::kInjCats; ++k) {
            if (!st.inj_cat[k]) continue;
            char b[64];
            std::snprintf(b, sizeof(b), "%s%s %llu", c.empty() ? "" : ", ", skel::inj_cat_name(k),
                          static_cast<unsigned long long>(st.inj_cat[k]));
            c += b;
        }
        PLOG("pose: clothes diag: injection so far (channels): %s; bones written %llu, one channel %llu, refused %llu",
             c.empty() ? "none" : c.c_str(), static_cast<unsigned long long>(st.inj_bones),
             static_cast<unsigned long long>(st.inj_partial), static_cast<unsigned long long>(st.inj_refused));
    }
}

void stats_tick() {
    {
        transition::Scope ts("pose.clothes_diag_log");
        clothes_diag_log();
    }
    const ULONGLONG now = GetTickCount64();
    skel::HookStats s;
    skel::hook_stats(s);
    if (s.off && !g_s.fault_logged) {
        g_s.fault_logged = true;
        PWARN("pose hook: FAULT, posing off for this session (the hook passes through): %s", s.fault.c_str());
    }
    const bool active = g_s.test_on || g_s.skating_pose;
    if (!s.installed || now < g_s.next_stats) return;
    g_s.next_stats = now + 1000;
    if (!active && !g_s.publishing) return;
    g_s.publishing = active;
    if (!g_s.log_verbose) {
        g_s.prev = s;
        g_s.published_prev = g_s.published;
        return;
    }
    PLOG("pose hook: last 1 s: writer calls %llu, player matches %llu, applied %llu, buffer moves %llu, stale %llu, "
         "no frame %llu, layout mismatch %llu, busy %llu; frames published %u",
         s.calls - g_s.prev.calls, s.matches - g_s.prev.matches, s.applied - g_s.prev.applied,
         s.moves - g_s.prev.moves, s.stale - g_s.prev.stale, s.empty - g_s.prev.empty, s.mismatch - g_s.prev.mismatch,
         s.busy - g_s.prev.busy, g_s.published - g_s.published_prev);
    if (g_s.output_mode && active)
        PLOG("pose hook: last 1 s (pose_mode output): anim outputs injected %llu, bones written %llu, refused %llu "
             "(of %u flagged per frame), calls refused %llu%s%s",
             s.injected - g_s.prev.injected, s.inj_bones - g_s.prev.inj_bones, s.inj_refused - g_s.prev.inj_refused,
             g_s.inject_planned, s.inj_failed - g_s.prev.inj_failed, s.inj_failed != g_s.prev.inj_failed ? ": " : "",
             s.inj_failed != g_s.prev.inj_failed ? s.inj_why.c_str() : "");
    if (g_s.output_mode && active) {  // 0.8.0: channels per category
        std::string c;
        for (int k = 0; k < skel::kInjCats; ++k) {
            const uint64_t d = s.inj_cat[k] - g_s.prev.inj_cat[k];
            if (!d) continue;
            char b[64];
            std::snprintf(b, sizeof(b), "%s%s %llu", c.empty() ? "" : ", ", skel::inj_cat_name(k),
                          static_cast<unsigned long long>(d));
            c += b;
        }
        PLOG("pose hook: last 1 s: channels (rot + trans) by category: %s; bones with one channel only %llu",
             c.empty() ? "none" : c.c_str(), static_cast<unsigned long long>(s.inj_partial - g_s.prev.inj_partial));
    }
    if (active)
        PLOG("pose hook: last 1 s: post pass entries redone %llu, skipped %llu (already right from the injected frame); "
             "garment bones re-anchored %llu",
             static_cast<unsigned long long>(s.post_done - g_s.prev.post_done),
             static_cast<unsigned long long>(s.post_skipped - g_s.prev.post_skipped),
             static_cast<unsigned long long>(s.reanchored - g_s.prev.reanchored));
    g_s.prev = s;
    g_s.published_prev = g_s.published;
}

// ---- 0.7.1 "Character report (logged)" -----------------------------------------------------------------------------

// bind model-space transforms (parents first), from the bind locals; rotation unused for positions beyond chaining
void bind_model(std::vector<float>& mq, std::vector<float>& mt) {
    const size_t n = g_s.bones.size();
    mq.assign(n * 4, 0.0f);
    mt.assign(n * 3, 0.0f);
    std::vector<uint8_t> ok(n, 0);
    for (int i : g_s.order) {
        const skel::Bone& b = g_s.bones[i];
        float bq[4];
        std::memcpy(bq, b.bq, sizeof(bq));
        qnorm(bq);
        if (b.parent < 0 || b.parent >= static_cast<int>(n) || !ok[b.parent]) {
            std::memcpy(&mq[size_t(i) * 4], bq, sizeof(bq));
            std::memcpy(&mt[size_t(i) * 3], b.bt, sizeof(float) * 3);
        } else {
            const float* pq = &mq[size_t(b.parent) * 4];
            const float* pt = &mt[size_t(b.parent) * 3];
            float v[4] = {b.bt[0], b.bt[1], b.bt[2], 0}, c[4], tmp[4], r[4];
            qconj(pq, c);
            qmul(pq, v, tmp);
            qmul(tmp, c, r);
            for (int k = 0; k < 3; ++k) mt[size_t(i) * 3 + k] = pt[k] + r[k];
            qmul(pq, bq, &mq[size_t(i) * 4]);
            qnorm(&mq[size_t(i) * 4]);
        }
        ok[i] = 1;
    }
}

float bone_len(int child) {
    if (child < 0) return -1.0f;
    const float* t = g_s.bones[child].bt;
    return std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
}

void character_report(const TickIn& in, const skel::Pose& p) {
    const ReportIn& r = *in.report;
    char hex[24];
    std::snprintf(hex, sizeof(hex), "%016llX", static_cast<unsigned long long>(in.model));
    skel::Entity ent{};
    const bool ent_ok = skel::read_entity(p, ent);
    std::vector<float> mq, mt;
    bind_model(mq, mt);
    std::string js = "{\n";
    char b[640];
    auto add = [&](const char* fmt, auto... a) {
        std::snprintf(b, sizeof(b), fmt, a...);
        js += b;
    };
    add("\"model\":\"0x%s\",\"bones\":%u,\"slots\":%u,\"entity_scale\":[%.4f,%.4f,%.4f],\"skating\":%s,\n", hex, g_s.total,
        g_s.slots, ent_ok ? ent.scale[0] : 0.0f, ent_ok ? ent.scale[1] : 0.0f, ent_ok ? ent.scale[2] : 0.0f,
        r.skating ? "true" : "false");
    PLOG("character report: model 0x%s, %u bones, entity scale %.3f/%.3f/%.3f%s", hex, g_s.total,
         ent_ok ? ent.scale[0] : 0.0f, ent_ok ? ent.scale[1] : 0.0f, ent_ok ? ent.scale[2] : 0.0f,
         r.skating ? " (skating: the live pose is ours)" : "");
    // 1. heights: bind (model units) and the live pose in world vs the origin
    static const char* const kH[] = {"SKEL_ROOT", "SKEL_Pelvis", "SKEL_Head", "SKEL_L_Foot", "SKEL_R_Foot",
                                     "SKEL_L_Toe0", "SKEL_R_Toe0"};
    js += "\"heights\":{";
    bool first = true;
    float bind_head = NAN, bind_toe = NAN, live_head = NAN, live_toe = NAN;
    for (const char* n : kH) {
        const int i = bone_by_name(n);
        if (i < 0) continue;
        const float bz = mt[size_t(i) * 3 + 2];
        float lz = NAN, wz = NAN;
        skel::Rec o{};
        if (g_s.bones[i].slot >= 0 && skel::read_rec(p.object_at(g_s.bones[i].slot), o)) {
            lz = o.t[2];
            if (ent_ok) {
                float w[3];
                skel::to_world(ent, o.t, w);
                wz = w[2];
            }
        }
        if (!std::strcmp(n, "SKEL_Head")) bind_head = bz, live_head = lz;
        if (!std::strcmp(n, "SKEL_L_Toe0")) bind_toe = bz, live_toe = lz;
        PLOG("character report: %-12s bind z %+.3f (model) | live z %+.3f (model), world z %.3f = origin %+.3f", n, bz,
             lz, wz, r.origin_ok && std::isfinite(wz) ? wz - r.origin[2] : NAN);
        add("%s\"%s\":{\"bind_z\":%.4f,\"live_z\":%.4f,\"world_z\":%.4f,\"world_minus_origin\":%.4f}", first ? "" : ",", n,
            bz, std::isfinite(lz) ? lz : 0.0f, std::isfinite(wz) ? wz : 0.0f,
            r.origin_ok && std::isfinite(wz) ? wz - r.origin[2] : 0.0f);
        first = false;
    }
    js += "},\n";
    PLOG("character report: head to toe: bind %.3f, live %.3f (model units); x scale = %.3f m", bind_head - bind_toe,
         live_head - live_toe, (bind_head - bind_toe) * (ent_ok ? ent.scale[2] : 1.0f));
    // 2. ground / capsule
    const float origin_above = r.origin_ok && r.ground_ok ? r.origin[2] - r.ground_z : NAN;
    PLOG("character report: origin (%.2f, %.2f, %.2f), probed ground z %.3f -> origin %.3f above it; "
         "GET_ENTITY_HEIGHT_ABOVE_GROUND %s %.3f; ini ped_z_offset %.2f (origin above Skate's contact while skating: %+.3f "
         "vs this standing value)",
         r.origin[0], r.origin[1], r.origin[2], r.ground_ok ? r.ground_z : NAN, origin_above, r.hag_ok ? "" : "(failed)",
         r.hag_ok ? r.height_above_ground : NAN, r.ped_z_offset,
         std::isfinite(origin_above) ? r.ped_z_offset - origin_above : NAN);
    add("\"ground\":{\"origin\":[%.4f,%.4f,%.4f],\"ground_z\":%.4f,\"origin_above_ground\":%.4f,"
        "\"height_above_ground_native\":%.4f,\"ped_z_offset\":%.3f},\n",
        r.origin[0], r.origin[1], r.origin[2], r.ground_ok ? r.ground_z : 0.0f,
        std::isfinite(origin_above) ? origin_above : 0.0f, r.hag_ok ? r.height_above_ground : 0.0f, r.ped_z_offset);
    // 3. chains (bind lengths, model units)
    static const char* const kC[][2] = {
        {"SKEL_L_Clavicle", "SKEL_L_UpperArm"}, {"SKEL_L_UpperArm", "SKEL_L_Forearm"}, {"SKEL_L_Forearm", "SKEL_L_Hand"},
        {"SKEL_R_Clavicle", "SKEL_R_UpperArm"}, {"SKEL_R_UpperArm", "SKEL_R_Forearm"}, {"SKEL_R_Forearm", "SKEL_R_Hand"},
        {"SKEL_Pelvis", "SKEL_L_Thigh"},        {"SKEL_L_Thigh", "SKEL_L_Calf"},        {"SKEL_L_Calf", "SKEL_L_Foot"},
        {"SKEL_L_Foot", "SKEL_L_Toe0"},         {"SKEL_Pelvis", "SKEL_R_Thigh"},        {"SKEL_R_Thigh", "SKEL_R_Calf"},
        {"SKEL_R_Calf", "SKEL_R_Foot"},         {"SKEL_R_Foot", "SKEL_R_Toe0"}};
    js += "\"chains\":{";
    std::string cl;
    first = true;
    float arm[2] = {0, 0}, leg[2] = {0, 0};
    for (const auto& c : kC) {
        const int pi = bone_by_name(c[0]), ci = bone_by_name(c[1]);
        float l = -1.0f;
        if (pi >= 0 && ci >= 0) {  // model-space distance (works when the child is not a direct child)
            const float* a = &mt[size_t(pi) * 3];
            const float* z = &mt[size_t(ci) * 3];
            l = std::sqrt((z[0] - a[0]) * (z[0] - a[0]) + (z[1] - a[1]) * (z[1] - a[1]) + (z[2] - a[2]) * (z[2] - a[2]));
        }
        const int side = c[1][5] == 'R' ? 1 : 0;
        if (l > 0 && (std::strstr(c[0], "UpperArm") || std::strstr(c[0], "Forearm"))) arm[side] += l;
        if (l > 0 && (std::strstr(c[0], "Thigh") || std::strstr(c[0], "Calf"))) leg[side] += l;
        std::snprintf(b, sizeof(b), "%s%s->%s %.3f", cl.empty() ? "" : ", ", c[0] + 5, c[1] + 5, l);
        cl += b;
        add("%s\"%s->%s\":%.4f", first ? "" : ",", c[0], c[1], l);
        first = false;
    }
    js += "},\n";
    PLOG("character report: chains (bind, model units): %s", cl.c_str());
    PLOG("character report: arm (upper + fore) L %.3f R %.3f, leg (thigh + calf) L %.3f R %.3f", arm[0], arm[1], leg[0],
         leg[1]);
    add("\"arm_length\":[%.4f,%.4f],\"leg_length\":[%.4f,%.4f],\n", arm[0], arm[1], leg[0], leg[1]);
    // 4. limb roots: bind twist axis (direction to the child in the bone's own frame) and bind local rotation
    static const char* const kL[][2] = {{"SKEL_L_UpperArm", "SKEL_L_Forearm"},
                                        {"SKEL_R_UpperArm", "SKEL_R_Forearm"},
                                        {"SKEL_L_Thigh", "SKEL_L_Calf"},
                                        {"SKEL_R_Thigh", "SKEL_R_Calf"}};
    js += "\"limb_roots\":{";
    first = true;
    for (const auto& l : kL) {
        const int i = bone_by_name(l[0]), c = bone_by_name(l[1]);
        if (i < 0 || c < 0) continue;
        const float len = bone_len(c);
        const float* t = g_s.bones[c].bt;
        float ax[3] = {0, 0, 0};
        if (len > 1e-4f)
            for (int k = 0; k < 3; ++k) ax[k] = t[k] / len;
        float bq[4];
        std::memcpy(bq, g_s.bones[i].bq, sizeof(bq));
        qnorm(bq);
        PLOG("character report: limb root %s: twist axis (local) (%+.3f, %+.3f, %+.3f), segment %.3f, bind local "
             "rotation %.1f deg, child parent %s",
             l[0], ax[0], ax[1], ax[2], len, qrot_deg(bq), g_s.bones[c].parent == i ? "direct" : "NOT direct");
        add("%s\"%s\":{\"axis\":[%.4f,%.4f,%.4f],\"segment\":%.4f,\"bind_rot_deg\":%.2f}", first ? "" : ",", l[0], ax[0],
            ax[1], ax[2], len, qrot_deg(bq));
        first = false;
    }
    js += "},\n";
    // 5. roll bones
    js += "\"roll_bones\":[";
    first = true;
    for (const State::Roll& rr : g_s.rolls) {
        const skel::Bone& bb = g_s.bones[rr.bone];
        float bq[4];
        std::memcpy(bq, bb.bq, sizeof(bq));
        qnorm(bq);
        PLOG("character report: roll %-16s on %-16s axis (%+.3f, %+.3f, %+.3f) share %.2f (%s), bind t (%.3f, %.3f, "
             "%.3f), bind rot %.1f deg",
             bb.name, g_s.bones[rr.owner].name, rr.axis[0], rr.axis[1], rr.axis[2], rr.share,
             rr.forearm ? "of the hand's twist" : "keeps this much of the owner's twist", bb.bt[0], bb.bt[1], bb.bt[2],
             qrot_deg(bq));
        add("%s{\"bone\":\"%s\",\"owner\":\"%s\",\"axis\":[%.4f,%.4f,%.4f],\"share\":%.4f,\"wrist\":%s,"
            "\"bind_t\":[%.4f,%.4f,%.4f],\"bind_rot_deg\":%.2f}",
            first ? "" : ",", bb.name, g_s.bones[rr.owner].name, rr.axis[0], rr.axis[1], rr.axis[2], rr.share,
            rr.forearm ? "true" : "false", bb.bt[0], bb.bt[1], bb.bt[2], qrot_deg(bq));
        first = false;
    }
    js += "],\n";
    PLOG("character report: %zu roll bones found (expected 18)", g_s.rolls.size());
    // 6. runtime fit: last ride's rt/bind ratios for this model
    const bool have_rt = g_s.ratio_model == in.model && !g_s.ratios.empty();
    std::string rl;
    js += "\"runtime_rt_over_bind\":{";
    first = true;
    if (have_rt)
        for (const auto& pr : g_s.ratios) {
            std::snprintf(b, sizeof(b), "%s%s %.3f", rl.empty() ? "" : ", ", pr.first.c_str() + 5, pr.second);
            rl += b;
            add("%s\"%s\":%.4f", first ? "" : ",", pr.first.c_str(), pr.second);
            first = false;
        }
    add("},\"runtime_skeleton_scale\":%.4f\n}\n", g_s.char_model == in.model ? g_s.sent_scale : 0.0f);
    PLOG("character report: runtime fit (last ride on this model, rt/bind, 1.00 = exact; skeleton written x %.3f): %s",
         g_s.sent_scale, have_rt ? rl.c_str() : "no ride on this model yet (ride, then run the report again)");
    CreateDirectoryW(g_s.dir.c_str(), nullptr);
    const std::wstring path = g_s.dir + L"\\character_" + std::wstring(hex, hex + std::strlen(hex)) + L".json";
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return PWARN("character report: can't write %s", narrow(path).c_str());
    std::fwrite(js.data(), 1, js.size(), f);
    std::fclose(f);
    PLOG("character report: written %s (%zu bytes)", narrow(path).c_str(), js.size());
}

// ---- 2026-12-09 transition: idle pre-warm ---------------------------------------------------------------------------
// While on foot (not skating, runtime live, player not held), every 2 s: resolve the player's skeleton (the bone
// rebuild runs here once per skeleton / model instead of at the first skating frame), build skeleton.json and write
// it on a worker thread, then sv_set_character (a job: the runtime's worker loads + fits the ped before any ride).
// The ride then finds the character already sent (skate_tick) and only reads the pose.
void prewarm_tick(const TickIn& in) {
    State::Prewarm& w = g_s.pw;
    const ULONGLONG now = GetTickCount64();
    if (now < w.next) return;
    w.next = now + 2000;
    if (!(in.presentation_flags & 1) || g_s.runtime_faulted || g_s.char_failed || !runtime_fns(in.mod)) return;
    // the json writer finished?
    const int io = w.io_state.load();
    if (io == 1) {
        w.next = now + 50;
        return;
    }
    if (io == 2 || io == 3) {
        if (w.io.joinable()) w.io.join();
        w.io_state.store(0);
        if (io == 3) {
            PWARN("pose: pre-warm: can't write %s\\skeleton.json (the ride writes it then)", w.dir.c_str());
            w.next = now + 30000;
            return;
        }
        g_s.written.push_back(w.dir);
        if (in.model == w.model && in.rt) {
            send_character(in.rt, w.model, w.scale, w.dir, "pre-warmed while idle");
            PLOG("pose: pre-warm done for model 0x%016llX (scale %.3f): skeleton rebuild %.1f ms, json %.1f ms on the "
                 "tick, file write %.1f ms on a worker; the next ride sends nothing",
                 static_cast<unsigned long long>(w.model), w.scale, w.rebuild_ms, w.json_ms, w.io_ms);
        }
        return;
    }
    skel::Pose p;
    const uint32_t rb0 = g_rebuilds;
    LARGE_INTEGER t0;
    QueryPerformanceCounter(&t0);
    if (!resolve(in, p)) return;
    const double rb_ms = qpc_us_since(t0) / 1000.0;
    if (g_rebuilds != rb0) {
        PLOG("pose: pre-warm: skeleton %p rebuilt while idle in %.1f ms (model 0x%016llX)", reinterpret_cast<void*>(p.skel),
             rb_ms, static_cast<unsigned long long>(in.model));
        w.rebuild_ms = rb_ms;
    }
    if (!g_s.skel_complete) return;  // 2026-12-09 fix: never pre-warm a half-loaded skeleton
    skel::Entity ent{};
    if (!skel::read_entity(p, ent)) return;
    const float sc = entity_scale(ent);
    if (g_s.char_set && g_s.char_model == in.model && g_s.char_rt == in.rt && std::fabs(sc - g_s.char_scale) <= 0.002f &&
        (!g_s.skel_bone_key || g_s.sent_bones == p.total))  // 2026-12-09 anim-review: same bone count too
        return;  // already with the runtime
    const std::string dir = narrow(skeleton_wdir(in.model, sc));
    if (was_written(dir)) {
        send_character(in.rt, in.model, sc, dir, "pre-warmed while idle (skeleton.json already written)");
        return;
    }
    LARGE_INTEGER tj;
    QueryPerformanceCounter(&tj);
    std::string js = skeleton_json(sc);
    w.json_ms = qpc_us_since(tj) / 1000.0;
    w.model = in.model;
    w.scale = sc;
    w.dir = dir;
    w.io_state.store(1);
    const std::wstring root = g_s.dir, wdir = skeleton_wdir(in.model, sc);
    w.io = std::thread([root, wdir, data = std::move(js)] {
        LARGE_INTEGER a, b, f;
        QueryPerformanceCounter(&a);
        const bool ok = write_skeleton_file(root, wdir, data);
        QueryPerformanceCounter(&b);
        QueryPerformanceFrequency(&f);
        g_s.pw.io_ms = static_cast<double>(b.QuadPart - a.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart);
        g_s.pw.io_state.store(ok ? 2 : 3);
    });
    w.next = now + 50;
}

}  // namespace

// 2026-12-09 anim-review: see pose.hpp StageBone
bool player_matrix(uintptr_t& skel_out, uintptr_t& ent_out) {
    skel_out = ent_out = 0;
    if (!g_s.pc_ok) return false;
    skel::Pose p = g_s.pc;
    if (!skel::reread(p) || p.skel != g_s.skel) return false;
    skel_out = p.skel;
    ent_out = p.ent;
    return true;
}

bool player_pose(skel::Pose& out) {  // 2026-12-09 garments
    if (!g_s.pc_ok) return false;
    skel::Pose p = g_s.pc;
    if (!skel::reread(p) || p.skel != g_s.skel) return false;
    out = p;
    return true;
}

bool stage_bones(const char* const* names, uint32_t n, StageBone* out, uint32_t& bones_total) {
    bones_total = g_s.total;
    if (!g_s.pc_ok || g_s.bones.empty()) return false;
    skel::Pose p = g_s.pc;
    if (!skel::reread(p) || p.skel != g_s.skel || p.total != g_s.bones.size()) return false;
    skel::Entity ent{};
    if (!skel::read_entity(p, ent)) return false;
    const bool have_target = g_s.skating_pose && g_s.rok.size() == g_s.bones.size() && g_s.rtr.size() == g_s.bones.size() * 3;
    for (uint32_t k = 0; k < n; ++k) {
        StageBone& o = out[k];
        o = StageBone{};
        if (!names[k]) continue;
        for (size_t i = 0; i < g_s.bones.size(); ++i)
            if (std::strcmp(g_s.bones[i].name, names[k]) == 0) {
                o.index = static_cast<int>(i);
                o.slot = g_s.bones[i].slot;
                break;
            }
        if (o.index < 0) continue;
        if (o.slot >= 0 && static_cast<uint32_t>(o.slot) < p.slots) {
            skel::Rec r{};
            if (skel::read_rec(p.object_at(o.slot), r) && std::isfinite(r.t[0] + r.t[1] + r.t[2] + r.q[0] + r.q[3])) {
                std::memcpy(o.obj_model, r.t, sizeof(o.obj_model));
                std::memcpy(o.obj_q, r.q, sizeof(o.obj_q));
                skel::to_world(ent, o.obj_model, o.obj_world);
                o.obj_ok = true;
            }
        }
        if (have_target && g_s.rok[size_t(o.index)]) {
            std::memcpy(o.target_model, &g_s.rtr[size_t(o.index) * 3], sizeof(o.target_model));
            std::memcpy(o.target_q, &g_s.rq[size_t(o.index) * 4], sizeof(o.target_q));
            skel::to_world(ent, o.target_model, o.target_world);
            o.target_ok = true;
            if (o.obj_ok) o.ang_deg = qangle_deg(o.target_q, o.obj_q);
        }
    }
    return true;
}

void set_ovr_bind(bool on) { g_s.ovr_req.store(on ? 1 : 0); }  // 2026-12-09 garments (menu: atomic only)
bool ovr_bind_on() { return g_s.ovr_req.load() == 1; }
// 2026-12-09 garments: the player's posed state for the garments diag (index, slot, target model transform)
bool garm_bone(const char* name, int& index, int& slot, int& anc, float anc_q[4], float anc_t[3], bool& have_target) {
    index = slot = anc = -1;
    have_target = false;
    for (size_t i = 0; i < g_s.bones.size(); ++i)
        if (std::strcmp(g_s.bones[i].name, name) == 0) {
            index = static_cast<int>(i);
            slot = g_s.bones[i].slot;
            break;
        }
    if (index < 0) return false;
    // nearest Skate-posed ancestor (the bone itself when posed)
    int a = index;
    while (a >= 0 && !(static_cast<size_t>(a) < g_s.posed_name.size() && g_s.posed_name[a])) a = g_s.bones[a].parent;
    anc = a;
    if (a >= 0 && g_s.skating_pose && g_s.rok.size() == g_s.bones.size() && g_s.rok[size_t(a)]) {
        std::memcpy(anc_q, &g_s.rq[size_t(a) * 4], 16);
        std::memcpy(anc_t, &g_s.rtr[size_t(a) * 3], 12);
        have_target = true;
    }
    return true;
}
const char* bone_name(int index) {
    return index >= 0 && static_cast<size_t>(index) < g_s.bones.size() ? g_s.bones[size_t(index)].name : "?";
}

bool wants_model() {  // 2026-12-09 transition: the tick passes GET_ENTITY_MODEL while idle when a check is due
    return g_s.enabled.load() && !g_s.skating_pose && GetTickCount64() >= g_s.pw.next;
}

void init(const std::wstring& ini_path, const std::wstring& skate_dir, LogFn log) {
    g_s.log = log;
    g_s.ini = ini_path;
    g_s.dir = skate_dir;
    g_s.enabled.store(ini_int("pose", 1) != 0);
    g_s.last_enabled = g_s.enabled.load();
    g_s.test_secs = static_cast<float>(std::clamp(ini_int("pose_hook_test_seconds", 5), 1, 30));
    g_s.test_deg = static_cast<float>(std::clamp(ini_int("pose_hook_test_degrees", 45), 5, 90));
    g_s.skip_prefixes = ini_prefixes("pose_skip", "");
    g_s.bind_prefixes = ini_prefixes("pose_bind", "");
    g_s.ovr_rel = ini_int("ovr_rel", 0) == 1 ? 1 : 0;  // 2026-12-09 garments: 0 game, 1 bind
    g_s.ovr_req.store(g_s.ovr_rel);
    g_s.ovr_keep = ini_prefixes("ovr_bind_keep", "FB_,FACIAL_,Face,MH_");
    g_s.rolls_on = ini_int("pose_rolls", 1) != 0;
    g_s.diag_secs = std::clamp(ini_int("pose_diag_seconds", 0), 0, 600);
    g_s.diag_start_on = ini_int("pose_diag_start", 0) != 0;  // 2026-12-09 lifecycle
    g_s.log_verbose = ini_int("log_verbose", 0) != 0;        // 2026-12-10 review S10: "pose hook: last 1 s" lines
    g_s.scale_skeleton = ini_int("pose_scale_skeleton", 1) != 0;
    g_s.twist_max_deg = static_cast<float>(std::clamp(ini_int("pose_twist_max_deg", 120), 0, 180));
    g_s.prewarm = ini_int("pose_prewarm", 1) != 0;  // 2026-12-09 transition
    g_s.skel_bone_key = ini_int("pose_skel_bone_key", 1) != 0;  // 2026-12-09 anim-review
    {
        wchar_t v[64];
        GetPrivateProfileStringW(L"skate", L"pose_mode", L"output", v, 64, g_s.ini.c_str());
        const std::string m = narrow(v);
        g_s.output_mode = m != "after_writer";
        if (m != "output" && m != "after_writer")
            PWARN("pose: ini pose_mode=%s unknown (output | after_writer): using output", m.c_str());
        skel::hook_set_output_mode(g_s.output_mode);
        // 0.8.0 (PORT.md section 21): injection per channel, bit-15 reading
        // 0.8.0b (animation-pipeline.md section 2): bit 15 = no track in this frame (the offset points at a shared
        // sentinel): never written; all-ones lanes in a bone's own private track = "not set this frame": written
        // (2026-12-10 review S9: the pose_siblings sibling plans deleted)
        const bool over_bind = ini_int("pose_inject_over_bind", 1) != 0;
        skel::inj_config(1, over_bind);
        g_s.reanchor = ini_int("pose_reanchor", 1) != 0;
        g_s.reanchor_pre = ini_prefixes("pose_reanchor_prefixes", "GM_");
        {  // 0.8.8: pose_reanchor_anchor=limb|torso, pose_reanchor_source=game|bind
            wchar_t a[32], s[32];
            GetPrivateProfileStringW(L"skate", L"pose_reanchor_anchor", L"limb", a, 32, g_s.ini.c_str());
            GetPrivateProfileStringW(L"skate", L"pose_reanchor_source", L"game", s, 32, g_s.ini.c_str());
            const std::string an = narrow(a), sn = narrow(s);
            g_s.reanchor_limb = an != "torso";
            g_s.reanchor_bind = sn == "bind";
            if (an != "limb" && an != "torso") PWARN("pose: ini pose_reanchor_anchor=%s unknown (limb | torso): limb", an.c_str());
            if (sn != "game" && sn != "bind") PWARN("pose: ini pose_reanchor_source=%s unknown (game | bind): game", sn.c_str());
        }
        PLOG("pose: injection per channel (bit-15 offsets never written, shared tracks refused), pose_inject_over_bind "
             "%d; pose_reanchor %d (%s: object "
             "= Skate anchor x inverse(game anchor) x game object; pose_reanchor_anchor %s, pose_reanchor_source %s)",
             over_bind ? 1 : 0, g_s.reanchor ? 1 : 0, join(g_s.reanchor_pre).c_str(),
             g_s.reanchor_limb ? "limb (nearest Skate-posed ancestor; GM_U* skip leg bones up to SKEL_Pelvis)"
                               : "torso (0.8.0b: nearest SKEL_Pelvis / SKEL_Spine*, across limbs)",
             g_s.reanchor_bind ? "bind" : "game (frame locals)");
        PLOG("pose: pose_mode %s (%s)", g_s.output_mode ? "output" : "after_writer",
             g_s.output_mode ? "Skate's locals go into the anim output before the game's writer, then S's records "
                               "are rewritten after it"
                             : "only S's records are rewritten after the game's writer (0.7.1 behaviour)");
    }
    PLOG("pose: stage B ready: skating pose %s (ini pose), hook installs on first use; pose_skip %s, pose_bind %s, "
         "pose_rolls %d, pose_diag_seconds %d, pose_diag_start %d, pose_scale_skeleton %d, pose_twist_max_deg %.0f",
         g_s.enabled.load() ? "ON" : "off", join(g_s.skip_prefixes).c_str(), join(g_s.bind_prefixes).c_str(),
         g_s.rolls_on ? 1 : 0, g_s.diag_secs, g_s.diag_start_on ? 1 : 0, g_s.scale_skeleton ? 1 : 0,
         g_s.twist_max_deg);
}

void set_enabled(bool on) { g_s.enabled.store(on); }
void set_upper_gta(bool on) { g_upper_gta.store(on); }
void set_spine_full(int d) { g_spine_full.store(d); }
void set_one_arm(bool on) { g_one_arm.store(on); }
bool body_heading(float& rad) {
    const unsigned long long at = g_body_at.load();
    if (!at || GetTickCount64() - at > 500) return false;
    rad = g_body_hdg.load();
    return std::isfinite(rad);
}
void set_aim_look(bool on, float yaw_rel, float pitch) {
    // model space: +Y forward, +Z up; yaw like the ped heading (forward = (-sin, cos))
    g_look_dir[0].store(-std::sin(yaw_rel) * std::cos(pitch));
    g_look_dir[1].store(std::cos(yaw_rel) * std::cos(pitch));
    g_look_dir[2].store(std::sin(pitch));
    g_look.store(on);
}
bool enabled() { return g_s.enabled.load(); }
void request_test() { g_s.test_req.store(true); }
void request_report() { g_s.report_req.store(true); }
bool report_pending() { return g_s.report_req.load(); }

void tick(const TickIn& in) {
    if (in.report && g_s.report_req.exchange(false)) {
        skel::Pose p;
        if (resolve(in, p)) character_report(in, p);
        else PWARN("character report: player skeleton not resolved");
    }
    const bool en = g_s.enabled.load();
    if (en != g_s.last_enabled) {
        g_s.last_enabled = en;
        PLOG("pose: skating pose %s (menu)", en ? "ON" : "OFF");
    }
    const bool want_test = g_s.test_req.exchange(false);
    const bool need = want_test || g_s.test_on || (en && in.skating && in.rt) || g_s.skating_pose;
    if (need) {
        LARGE_INTEGER t0;
        QueryPerformanceCounter(&t0);
        skel::Pose p;
        const bool have = resolve(in, p);
        g_s.t_resolve += qpc_us_since(t0);  // result 17: the pose tick split (resolve / get pose / rest)
        if (want_test) test_start(in);
        if (g_s.test_on) test_tick(in, p, have);
        else if (en && in.skating && in.rt) skate_tick(in, p, have), ++g_s.n_skate;
        else stop_skating_pose(!en ? "menu" : "not skating");
        const double us = qpc_us_since(t0);
        g_s.t_tick += us;
        g_s.t_tick_max = std::max(g_s.t_tick_max, us);
        ++g_s.n_tick;
    } else if (en && g_s.prewarm && in.model && in.rt && !in.skating && !transition::busy()) {
        prewarm_tick(in);  // 2026-12-09 transition: idle, no transition window open
    }
    stats_tick();
}

void set_publish(bool on) { g_s.publish.store(on); }
bool publish() { return g_s.publish.load(); }

void perf(Perf& o) {
    o.ticks = g_s.n_tick;
    o.skate_ticks = g_s.n_skate;
    o.tick_us = g_s.t_tick;
    o.tick_max_us = g_s.t_tick_max;
    o.getpose_us = g_s.t_getpose;
    o.resolve_us = g_s.t_resolve;
    o.read_us = g_s.t_read;
    o.pass_us = g_s.t_pass;
    o.pub_us = g_s.t_pub;
    o.resolves = g_s.n_resolve;
    o.cached = g_s.n_cached;
    o.entries = g_s.n_entries;
    o.bones = g_s.total;
    g_s.n_tick = g_s.n_skate = g_s.n_resolve = g_s.n_cached = g_s.n_entries = 0;
    g_s.t_tick = g_s.t_tick_max = g_s.t_getpose = g_s.t_resolve = g_s.t_read = g_s.t_pass = g_s.t_pub = 0;
}

void shutdown() {
    skel::hook_set_target(0);
    skel::hook_uninstall();
    if (g_s.pw.io.joinable()) g_s.pw.io.join();  // 2026-12-09 transition: the skeleton.json writer (short)
}

void runtime_recreated() {  // 0.8.3 (tick): the runtime was destroyed and created again
    g_s.char_set = false;
    g_s.char_failed = false;
    g_s.runtime_faulted = false;
    g_s.diag_start_pending = true;
}

}  // namespace pose
