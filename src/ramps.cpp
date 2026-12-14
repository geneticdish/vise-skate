// vise-skate: placeable ramps, ledges and rails (2026-12-09 ramps). See ramps.hpp and
// code/brain/world/skate/notes/2026-12-09-ramps.md.

#include "ramps.hpp"

#include "board.hpp"  // board::spawn_* (the task-token create path)
#include "skate_data.hpp"  // 2026-12-09 runtime-data: the model table from ramp_models.bin
#include "ramps_store.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>

namespace ramps {
namespace {

// ---- natives (hashes / layouts as board.cpp, skate_ui.cpp; [vise-doc] there) ----
namespace nh {
constexpr uint64_t REQUEST_MODEL = 0x9DB903CF05D701C5ull;                  // u64 ->
constexpr uint64_t HAS_MODEL_LOADED = 0x622A2E49ED7C4747ull;               // u64 -> b
constexpr uint64_t SET_MODEL_AS_NO_LONGER_NEEDED = 0xD742B065B5269106ull;  // u64 ->
constexpr uint64_t IS_MODEL_IN_CDIMAGE = 0x8E930071290C4928ull;            // u64 -> b
constexpr uint64_t GET_MODEL_DIMENSIONS = 0x2FAB58182347222Aull;           // u64, ptr v3, ptr v3 (16-aligned)
constexpr uint64_t DELETE_OBJECT = 0x78DD3D9C6CE6EBD9ull;                  // ptr to 16-aligned handle
constexpr uint64_t DELETE_ENTITY = 0x42E65B68B32C7387ull;                  // ptr to 16-aligned handle
constexpr uint64_t DELETE_ENTITY_DEFERRED = 0x18DF83E9A16B15F6ull;         // h
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;              // h -> b
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;               // h -> u64
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;              // h, b -> v3
constexpr uint64_t GET_ENTITY_HEADING = 0x91D0AAF83DCF226Aull;             // h -> f32 radians
constexpr uint64_t SET_ENTITY_COORDS_NO_OFFSET = 0x53E25C7ADC65CCAEull;    // h, v3, b, b, b, f32 ->
constexpr uint64_t SET_ENTITY_HEADING = 0xBA3B9AE430D463F9ull;             // h, f32 radians ->
constexpr uint64_t SET_ENTITY_ROTATION = 0x0121BBE16337CEB2ull;  // h, v3 radians, i32 order, b (board.cpp) 2026-12-09 forge2
constexpr uint64_t GET_OFFSET_IN_WORLD = 0x4F1ED7B7E7660CD7ull;            // h, v3 -> v3
constexpr uint64_t SET_ENTITY_AS_MISSION_ENTITY = 0xF7D1A79123E63D77ull;   // h, b, b
constexpr uint64_t SET_ENTITY_COLLISION = 0xF6BAC47309907DF6ull;           // h, b, b, b
constexpr uint64_t GET_ENTITY_COLLISION_DISABLED = 0xF0BA562555D0522Cull;  // h -> b
constexpr uint64_t FREEZE_ENTITY_POSITION = 0x294E68AB82610485ull;         // h, b
constexpr uint64_t IS_ENTITY_FROZEN = 0xA848BFF0F7C2B682ull;               // h -> b
constexpr uint64_t SET_ENTITY_VISIBLE = 0x37B27ED0E86B4B03ull;             // h, b
constexpr uint64_t GET_GROUND_Z_AND_NORMAL = 0x9CE61954D5D63565ull;        // v3, ptr f32, ptr v3 -> b (16-aligned)
// 2026-12-09 forge: layouts from the decompiled story scripts [static]: SET_ENTITY_ALPHA(h, i32 alpha, b skin)
// ("SET_ENTITY_ALPHA((Cells2)f_10->f_10, local_0, 0)"), RESET_ENTITY_ALPHA(h); SET_ENTITY_COLLISION(h, 1, 0, 0) on.
constexpr uint64_t SET_ENTITY_ALPHA = 0xE2618458F20896D4ull;    // h, i32, b
constexpr uint64_t RESET_ENTITY_ALPHA = 0xB88626548BB4610Bull;  // h
}  // namespace nh

// 2026-12-09 runtime-data: the model table is read at startup from ramp_models.bin (skate_data.cpp checks what the old
// static_asserts did: 1..64 models, at most 12 per category (skate_ui lends at most 12 labels, pad_menu 16 rows),
// triangle ranges, categories). Set by init; no file / an invalid one = 0 models = ramps off (cfg.on false, the Ramps
// page says "Ramp models not generated: run Setup"), and ramps.json is left as it is.
const ramp_data::Model* kModels = nullptr;
int kModelCount = 0;

struct Cfg {
    bool on = true;               // ramps
    bool collision = true;        // ramps_collision
    float place_dist = 2.0f;      // ramps_place_dist (m, player -> the model's near end)
    float rotate_deg = 45.0f;     // ramps_rotate_deg
    float pick_radius = 25.0f;    // ramps_pick_radius (Rotate / Remove nearest)
    float stream_in = 120.0f;     // ramps_stream_in
    float stream_out = 160.0f;    // ramps_stream_out
    float world_radius = 60.0f;   // ramps_world_radius (collision sent within, of the skater)
    int max = 64;                 // ramps_max
    float clear_margin = 0.6f;    // ramps_clear_margin
    float clear_above = 0.08f;    // ramps_clear_above
    bool apron = true;            // ramps_apron
    int load_ticks = 300;         // ramps_load_ticks
    int check_ms = 1000;          // ramps_check_ms
    int retry_ms = 30000;         // ramps_retry_ms
    float ped_z_offset = 1.0f;    // ped_z_offset (shared key): feet = origin - this when the ground probe fails
    std::string model = "kicker"; // ramps_model (used when ramps.json has none)
};

enum class St { absent, model, submit, wait, live, failed };
const char* st_name(St s) {
    switch (s) {
        case St::absent: return "absent";
        case St::model: return "loading model";
        case St::submit: return "creating";
        case St::wait: return "create task";
        case St::live: return "live";
        default: return "failed";
    }
}

struct Placed {
    uint32_t id = 0;
    int model = 0;
    float x = 0, y = 0, z = 0, h = 0;  // entity origin, heading (radians)
    float scale = 1.0f;
    int requested_lod=0;
    float pt = 0, rl = 0;              // 2026-12-09 forge2: pitch / roll (radians); tilted = ever set (rotation path)
    bool tilted = false;
    // entity
    St st = St::absent;
    vise::NativeHandle ent{};
    int job = -1;  // index into State::jobs (fixed storage: a pinned task holder never moves in memory)
    ULONGLONG t0 = 0, next_request = 0, retry_at = 0, next_check = 0;
    int ticks = 0, submit_tries = 0;
    uintptr_t program = 0;
    bool readback_due = false;
    // collision (world space, from the read-back axes)
    bool axes_ok = false;
    float O[3] = {}, R[3][3] = {};  // R columns = model x / y / z in world
    float apron_z[4] = {};          // corner heights (local corners lo-lo, hi-lo, hi-hi, lo-hi of footprint + margin)
    float box_lo[2] = {}, box_hi[2] = {};  // world plan AABB of footprint + margin
    uint32_t rev = 0;
    std::vector<SvHostTri> tris;  // world, ramp triangles + apron
    // 2026-12-09 forge: held by the park editor (no Skate collision, GTA collision off), alpha (-1 = untouched)
    bool held = false;
    int alpha = -1;
};

struct Pending {
    vise::NativeHandle h{};
    int age = 0;
    std::string why;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::wstring path;  // ramps.json
    std::vector<Placed> placed;
    uint32_t next_id = 1;
    int sel = 0;
    bool bad_model[ramp_data::kMaxModels] = {};
    bool cd_logged[ramp_data::kMaxModels] = {};
    bool no_models = false;  // 2026-12-09 runtime-data: ramp_models.bin missing / invalid
    int busy = -1;  // index of the placement in model / submit / wait
    // Create jobs: the pin holder stays at one address from pin to unpin (the vector of placements reallocates). A
    // slot whose task was still running after 300 ticks stays taken for the session (left pinned, never reused).
    static constexpr int kJobs = 8;
    board::SpawnJob jobs[kJobs];
    bool job_used[kJobs] = {};
    std::vector<int> orphans;  // job slots whose placement went away (the object is deleted when the task finishes)
    std::vector<Pending> pending;           // deletes awaiting the next-tick readback
    Op op = Op::place;
    bool op_pending = false;
    uint64_t emit_sig = 0;
    std::vector<int> emit;  // indices emitted at the last tick
    // stats
    uint32_t created = 0, recreated = 0, deleted = 0, failed = 0, pushes = 0;
    uint32_t last_cleared = 0, last_appended = 0;
    ULONGLONG next_stats = 0;
    // 2026-12-09 forge: streaming centre override (the editor camera), the layout name written with ramps.json
    uint32_t editorPriority=0;
    bool center_on = false;
    float center_x = 0, center_y = 0;
    std::wstring dir;     // <plugin dir>\skate
    std::string layout;   // "" = edited in place
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[1024];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] ramps: ") + buf);
}
#define RLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define RLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

// ---- ini ----
std::string ini_str(const std::wstring& ini, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[256] = {};
    GetPrivateProfileStringW(L"skate", key, def, buf, static_cast<DWORD>(std::size(buf)), ini.c_str());
    std::string out;
    for (const wchar_t* p = buf; *p; ++p) out.push_back(*p < 128 ? static_cast<char>(*p) : '?');
    return out;
}
double ini_num(const std::wstring& ini, const wchar_t* key, double def) {
    const std::string v = ini_str(ini, key, L"");
    char* end = nullptr;
    const double d = std::strtod(v.c_str(), &end);
    return v.empty() || end == v.c_str() || !std::isfinite(d) ? def : d;
}

// ---- natives ----
bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        RLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        return false;
    }
    return true;
}
bool model_bool(uint64_t hash, uint64_t key, const char* what) {
    vise::NativeCall c;
    c.push_u64(key);
    return nat(hash, c, what) && c.return_bool(0);
}
void model_void(uint64_t hash, uint64_t key, const char* what) {
    vise::NativeCall c;
    c.push_u64(key);
    nat(hash, c, what);
}
bool ent_bool(uint64_t hash, const vise::NativeHandle& h, const char* what) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(hash, c, what) && c.return_bool(0);
}
void ent_set(uint64_t hash, const vise::NativeHandle& h, std::initializer_list<bool> bs, const char* what) {
    vise::NativeCall c;
    c.push_handle(h);
    for (bool b : bs) c.push_bool(b);
    nat(hash, c, what);
}
bool exists(const vise::NativeHandle& h) { return h.valid() && ent_bool(nh::DOES_ENTITY_EXIST, h, "DOES_ENTITY_EXIST"); }
uint64_t ent_model(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(nh::GET_ENTITY_MODEL, c, "GET_ENTITY_MODEL") ? c.return_u64(0) : 0;
}
vise::Vec3 ent_coords(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_bool(false);
    return nat(nh::GET_ENTITY_COORDS, c, "GET_ENTITY_COORDS") ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}
float ent_heading(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(nh::GET_ENTITY_HEADING, c, "GET_ENTITY_HEADING") ? c.return_f32(0) : NAN;
}
vise::Vec3 ent_offset(const vise::NativeHandle& h, vise::Vec3 o) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_vec3(o);
    return nat(nh::GET_OFFSET_IN_WORLD, c, "GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS") ? c.return_vec3(0)
                                                                                    : vise::Vec3{NAN, NAN, NAN};
}
// 2026-12-09 forge2: rot = a tilted piece (or one that was): SET_ENTITY_ROTATION({pitch, roll, heading}, order 2), as
// board.cpp places the board; untilted pieces keep SET_ENTITY_HEADING (the path the ramps were checked with).
void set_pose(const vise::NativeHandle& h, float x, float y, float z, float heading, bool rot = false, float pitch = 0,
              float roll = 0) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_vec3({x, y, z});
    c.push_bool(false);
    c.push_bool(false);
    c.push_bool(false);
    c.push_f32(-1.0f);
    nat(nh::SET_ENTITY_COORDS_NO_OFFSET, c, "SET_ENTITY_COORDS_NO_OFFSET");
    if (rot) {
        vise::NativeCall q;
        q.push_handle(h);
        q.push_vec3({pitch, roll, heading});
        q.push_i32(2);
        q.push_bool(true);
        nat(nh::SET_ENTITY_ROTATION, q, "SET_ENTITY_ROTATION");
        return;
    }
    vise::NativeCall r;
    r.push_handle(h);
    r.push_f32(heading);
    nat(nh::SET_ENTITY_HEADING, r, "SET_ENTITY_HEADING");
}
struct alignas(16) Out16 {
    float v[4];
};
bool ground_z(float x, float y, float z, float& gz) {
    Out16 zo{}, no{};
    zo.v[0] = NAN;
    vise::NativeCall c;
    c.push_vec3({x, y, z});
    c.push_u64(reinterpret_cast<uint64_t>(&zo));
    c.push_u64(reinterpret_cast<uint64_t>(&no));
    if (!nat(nh::GET_GROUND_Z_AND_NORMAL, c, "GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD")) return false;
    gz = zo.v[0];
    return c.return_bool(0) && std::isfinite(gz);
}
void delete_ptr(uint64_t hash, const vise::NativeHandle& h, const char* what) {
    alignas(16) vise::NativeHandle a = h;  // the native zeroes 16 bytes at the pointer
    vise::NativeCall c;
    c.push_u64(reinterpret_cast<uint64_t>(&a));
    nat(hash, c, what);
}

bool finite3(const vise::Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
float rad2deg(float r) { return r * 57.2957795f; }

// Escalating delete (board.cpp delete_entity): mission entity, DELETE_OBJECT, DELETE_ENTITY, _DELETE_ENTITY_DEFERRED;
// next-tick readback; a survivor after 3 ticks is hidden with its collision off.
void delete_entity(const vise::NativeHandle& h, const char* why) {
    State& s = S();
    if (!h.valid() || !exists(h)) return;
    ent_set(nh::SET_ENTITY_AS_MISSION_ENTITY, h, {true, true}, "SET_ENTITY_AS_MISSION_ENTITY");
    delete_ptr(nh::DELETE_OBJECT, h, "DELETE_OBJECT");
    bool e = exists(h);
    if (e) {
        delete_ptr(nh::DELETE_ENTITY, h, "DELETE_ENTITY");
        e = exists(h);
    }
    if (e) {
        vise::NativeCall c;
        c.push_handle(h);
        nat(nh::DELETE_ENTITY_DEFERRED, c, "_DELETE_ENTITY_DEFERRED");
        e = exists(h);
    }
    ++s.deleted;
    RLOGI("delete (%s): handle %016llX:%016llX -> exists %d (same tick; readback next tick)", why,
          static_cast<unsigned long long>(h.hi), static_cast<unsigned long long>(h.lo), e ? 1 : 0);
    s.pending.push_back({h, 0, why});
}

void pending_tick() {
    State& s = S();
    for (size_t i = 0; i < s.pending.size();) {
        Pending& d = s.pending[i];
        ++d.age;
        const bool e = exists(d.h);
        if (d.age == 1)
            RLOGI("delete readback (%s): DOES_ENTITY_EXIST %d -> %s", d.why.c_str(), e ? 1 : 0, e ? "STILL THERE" : "deleted");
        if (!e) {
            s.pending.erase(s.pending.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (d.age >= 3) {
            ent_set(nh::SET_ENTITY_VISIBLE, d.h, {false}, "SET_ENTITY_VISIBLE");
            ent_set(nh::SET_ENTITY_COLLISION, d.h, {false, false, false}, "SET_ENTITY_COLLISION");
            RLOGW("delete (%s): handle %016llX:%016llX still exists after 3 ticks: hidden, collision off", d.why.c_str(),
                  static_cast<unsigned long long>(d.h.hi), static_cast<unsigned long long>(d.h.lo));
            s.pending.erase(s.pending.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

// ---- persistence ----
int model_index(const std::string& id) {
    for (int i = 0; i < kModelCount; ++i)
        if (id == kModels[i].id) return i;
    return -1;
}

// Writes the placements to `path` (atomic: .tmp + MoveFileEx). 2026-12-09 forge: shared with the layout files.
bool write_file(const std::wstring& path, const std::string& layout) {
    State& s = S();
    if (s.no_models) return false;  // 2026-12-09 runtime-data: no model table: never overwrite the user's files
    ramps_store::File f;
    f.selected = kModels[s.sel].id;
    f.layout = layout;
    {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char t[32];
        std::snprintf(t, sizeof(t), "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                      st.wSecond);
        f.saved = t;
    }
    for (const Placed& p : s.placed)
        f.ramps.push_back({kModels[p.model].id, p.x, p.y, p.z, rad2deg(p.h), rad2deg(p.pt), rad2deg(p.rl), p.scale});
    const std::string text = ramps_store::to_json(f);
    const std::wstring tmp = path + L".tmp";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!o) {
            RLOGW("save: can't write %ls", tmp.c_str());
            return false;
        }
        o << text;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        RLOGW("save: rename to %ls failed (error %lu)", path.c_str(), GetLastError());
        return false;
    }
    return true;
}

void save() {
    State& s = S();
    if (write_file(s.path, s.layout))
        RLOGI("saved %zu placements (model '%s') -> %ls", s.placed.size(), kModels[s.sel].id, s.path.c_str());
}

void load() {
    State& s = S();
    std::ifstream in(s.path, std::ios::binary);
    if (!in) {
        RLOGI("no %ls yet (nothing placed): model '%s' (ini ramps_model)", s.path.c_str(), kModels[s.sel].id);
        return;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    ramps_store::File f;
    std::string err;
    int skipped = 0;
    if (!ramps_store::from_json(ss.str(), f, err, skipped)) {
        RLOGW("%ls: %s: ignored (it is overwritten at the next change)", s.path.c_str(), err.c_str());
        return;
    }
    if (const int m = model_index(f.selected); m >= 0) s.sel = m;
    s.layout = f.layout;
    int unknown = 0;
    for (const ramps_store::Entry& e : f.ramps) {
        const int m = model_index(e.model);
        if (m < 0) {
            ++unknown;
            continue;
        }
        if (static_cast<int>(s.placed.size()) >= s.cfg.max) break;
        Placed p;
        p.id = s.next_id++;
        p.model = m;
        p.x = e.x, p.y = e.y, p.z = e.z;
        p.h = e.heading_deg * 0.0174532925f;
        p.scale = e.scale;
        p.pt = e.pitch_deg * 0.0174532925f, p.rl = e.roll_deg * 0.0174532925f;  // 2026-12-09 forge2
        p.tilted = p.pt != 0.0f || p.rl != 0.0f;
        s.placed.push_back(std::move(p));
    }
    RLOGI("loaded %zu placements from %ls (model '%s'; %d skipped as malformed, %d with an unknown model)",
          s.placed.size(), s.path.c_str(), kModels[s.sel].id, skipped, unknown);
}

// ---- geometry ----
float plan_dist(const Placed& p, float x, float y) {
    const ramp_data::Model& md = kModels[p.model];
    float ax[2], ay[2];
    ramps_store::axes_xy(p.h, ax, ay);
    const float cx = (md.lo[0] + md.hi[0]) * (.5f*p.scale), cy = (md.lo[1] + md.hi[1]) * (.5f*p.scale);
    return std::hypot(p.x + ax[0] * cx + ay[0] * cy - x, p.y + ax[1] * cx + ay[1] * cy - y);
}

void to_world(const Placed& p, const float local[3], SvVec3& w) {
    const float m[3] = {local[0]*p.scale, local[1]*p.scale, local[2]*p.scale};
    w.x = p.O[0] + p.R[0][0] * m[0] + p.R[0][1] * m[1] + p.R[0][2] * m[2];
    w.y = p.O[1] + p.R[1][0] * m[0] + p.R[1][1] * m[1] + p.R[1][2] * m[2];
    w.z = p.O[2] + p.R[2][0] * m[0] + p.R[2][1] * m[1] + p.R[2][2] * m[2];
}

// Local (model) plan coordinates of a world point (R orthonormal).
void to_local(const Placed& p, float x, float y, float z, float& lx, float& ly, float& lz) {
    const float d[3] = {(x - p.O[0])/p.scale, (y - p.O[1])/p.scale, (z - p.O[2])/p.scale};
    lx = p.R[0][0] * d[0] + p.R[1][0] * d[1] + p.R[2][0] * d[2];
    ly = p.R[0][1] * d[0] + p.R[1][1] * d[1] + p.R[2][1] * d[2];
    lz = p.R[0][2] * d[0] + p.R[1][2] * d[1] + p.R[2][2] * d[2];
}

// Apron height (bilinear over the 4 probed corners) at local plan (lx, ly).
float apron_at(const Placed& p, float lx, float ly) {
    const ramp_data::Model& md = kModels[p.model];
    const float m = S().cfg.clear_margin/p.scale;
    const float x0 = md.lo[0] - m, x1 = md.hi[0] + m, y0 = md.lo[1] - m, y1 = md.hi[1] + m;
    const float u = std::clamp((lx - x0) / std::max(x1 - x0, 1e-3f), 0.0f, 1.0f);
    const float v = std::clamp((ly - y0) / std::max(y1 - y0, 1e-3f), 0.0f, 1.0f);
    return (p.apron_z[0] * (1 - u) + p.apron_z[1] * u) * (1 - v) + (p.apron_z[3] * (1 - u) + p.apron_z[2] * u) * v;
}

// After the create / a rotation: read the entity's frame back, probe the apron corners, build the world triangles.
bool mega(const Placed& p) { return std::strcmp(kModels[p.model].id,"mega")==0; }

// Rebind only after the final transform. A held preview must remain intangible.
void enable_mega(Placed& p) {
    if (!mega(p) || p.held || !p.ent.valid()) return;
    ent_set(nh::SET_ENTITY_COLLISION,p.ent,{true,false,false},"SET_ENTITY_COLLISION");
    ent_set(nh::FREEZE_ENTITY_POSITION,p.ent,{true},"FREEZE_ENTITY_POSITION");
}

void readback(Placed& p) {
    State& s = S();
    const ramp_data::Model& md = kModels[p.model];
    const vise::Vec3 o = ent_coords(p.ent);
    const vise::Vec3 ex = ent_offset(p.ent, {1, 0, 0}), ey = ent_offset(p.ent, {0, 1, 0}), ez = ent_offset(p.ent, {0, 0, 1});
    const float hd = ent_heading(p.ent);
    const bool frozen = ent_bool(nh::IS_ENTITY_FROZEN, p.ent, "IS_ENTITY_FROZEN");
    bool coll_off = ent_bool(nh::GET_ENTITY_COLLISION_DISABLED, p.ent, "GET_ENTITY_COLLISION_DISABLED");
    if (coll_off && mega(p) && !p.held) {
        enable_mega(p);
        coll_off = ent_bool(nh::GET_ENTITY_COLLISION_DISABLED,p.ent,"GET_ENTITY_COLLISION_DISABLED");
        RLOGI("mega #%u collision retry: disabled=%d scale=%.2f",p.id,int(coll_off),p.scale);
    }
    p.axes_ok = false;
    if (!finite3(o) || !finite3(ex) || !finite3(ey) || !finite3(ez)) {
        RLOGW("#%u '%s': readback failed (coords / offsets not finite): no collision for it", p.id, md.id);
        return;
    }
    float R[3][3];
    const vise::Vec3 cols[3] = {ex, ey, ez};
    float worst_len = 0, worst_dot = 0;
    for (int j = 0; j < 3; ++j) {
        R[0][j] = cols[j].x - o.x, R[1][j] = cols[j].y - o.y, R[2][j] = cols[j].z - o.z;
        const float L = std::sqrt(R[0][j] * R[0][j] + R[1][j] * R[1][j] + R[2][j] * R[2][j]);
        worst_len = std::max(worst_len, std::min(std::fabs(L - 1.0f), std::fabs(L - p.scale)));
        if (L > 1e-4f)
            for (int i = 0; i < 3; ++i) R[i][j] /= L;
    }
    for (int a = 0; a < 3; ++a)
        for (int b = a + 1; b < 3; ++b)
            worst_dot = std::max(worst_dot, std::fabs(R[0][a] * R[0][b] + R[1][a] * R[1][b] + R[2][a] * R[2][b]));
    // expected from the stored pose (GTA heading convention), for the log
    float ax[2], ay[2];
    ramps_store::axes_xy(p.h, ax, ay);
    const float err_x = std::acos(std::clamp(R[0][0] * ax[0] + R[1][0] * ax[1], -1.0f, 1.0f));
    const float err_y = std::acos(std::clamp(R[0][1] * ay[0] + R[1][1] * ay[1], -1.0f, 1.0f));
    const float dpos = std::hypot(o.x - p.x, o.y - p.y);
    if (worst_len > 0.02f || worst_dot > 0.02f) {
        RLOGW("#%u '%s': read-back axes not a rotation (length off %.3f, dot %.3f): using the stored heading", p.id,
              md.id, worst_len, worst_dot);
        R[0][0] = ax[0], R[1][0] = ax[1], R[2][0] = 0;
        R[0][1] = ay[0], R[1][1] = ay[1], R[2][1] = 0;
        R[0][2] = 0, R[1][2] = 0, R[2][2] = 1;
    }
    std::memcpy(p.R, R, sizeof(R));
    p.O[0] = o.x, p.O[1] = o.y, p.O[2] = o.z;
    // apron corners (footprint + margin), probed from origin + 1.5 m; a miss or a jump > 0.75 m = the origin height
    const float m = s.cfg.clear_margin/p.scale;
    const float cx[4] = {md.lo[0] - m, md.hi[0] + m, md.hi[0] + m, md.lo[0] - m};
    const float cy[4] = {md.lo[1] - m, md.lo[1] - m, md.hi[1] + m, md.hi[1] + m};
    int probed = 0;
    p.box_lo[0] = p.box_lo[1] = INFINITY;
    p.box_hi[0] = p.box_hi[1] = -INFINITY;
    for (int k = 0; k < 4; ++k) {
        const float lm[3] = {cx[k], cy[k], 0.0f};
        SvVec3 w{};
        to_world(p, lm, w);
        p.box_lo[0] = std::min(p.box_lo[0], w.x), p.box_hi[0] = std::max(p.box_hi[0], w.x);
        p.box_lo[1] = std::min(p.box_lo[1], w.y), p.box_hi[1] = std::max(p.box_hi[1], w.y);
        float gz = NAN;
        if (s.cfg.apron && ground_z(w.x, w.y, o.z + 1.5f, gz) && std::fabs(gz - o.z) <= 0.75f) {
            p.apron_z[k] = gz;
            ++probed;
        } else {
            p.apron_z[k] = o.z;
        }
    }
    // world triangles: the model's (outward / up-facing in model space; R is a rotation, so kept) + the apron
    p.tris.clear();
    p.tris.reserve(md.count + 2);
    const float* t = ramp_data::table().tris.data() + static_cast<size_t>(md.first) * 9;
    auto triangle=[&](const float* a,const float* b,const float* c){
        SvHostTri w{};
        to_world(p,a,w.a);
        to_world(p,b,w.b);
        to_world(p,c,w.c);
        for (const auto& v : {w.a,w.b,w.c}) {
            p.box_lo[0]=std::min(p.box_lo[0],v.x); p.box_hi[0]=std::max(p.box_hi[0],v.x);
            p.box_lo[1]=std::min(p.box_lo[1],v.y); p.box_hi[1]=std::max(p.box_hi[1],v.y);
        }
        w.material = md.material;
        p.tris.push_back(w);
    };
    const auto deck=ride_surface::profile(md.id);
    if(deck.n){
        const bool grounded=probed==4 && std::fabs(R[2][2]-1.f)<.001f;
        deck.strips(p.scale,grounded,[&](ride_surface::Point lo,ride_surface::Point hi){
            const float a[]={md.lo[0],lo.y,lo.z}, b[]={md.hi[0],lo.y,lo.z};
            const float c[]={md.hi[0],hi.y,hi.z}, d[]={md.lo[0],hi.y,hi.z};
            triangle(a,b,c); triangle(a,c,d);
        });
        RLOGI("smooth deck #%u %s %.2fx: %zu triangles, runout %d",p.id,md.id,p.scale,p.tris.size(),int(grounded));
    } else for(uint32_t i=0;i<md.count;++i,t+=9) triangle(t,t+3,t+6);
    if (s.cfg.apron && probed > 0 && !deck.n) {
        SvVec3 c[4];
        for (int k = 0; k < 4; ++k) {
            const float lm[3] = {cx[k], cy[k], 0.0f};
            to_world(p, lm, c[k]);
            c[k].z = p.apron_z[k];
        }
        SvHostTri a{c[0], c[1], c[2], md.material}, b{c[0], c[2], c[3], md.material};
        for (SvHostTri* q : {&a, &b}) {  // up-facing (CCW from above)
            const float nz = (q->b.x - q->a.x) * (q->c.y - q->a.y) - (q->b.y - q->a.y) * (q->c.x - q->a.x);
            if (nz < 0) std::swap(q->b, q->c);
            p.tris.push_back(*q);
        }
    }
    p.axes_ok = true;
    ++p.rev;
    RLOGI("#%u '%s' live: origin (%.2f, %.2f, %.2f) (stored (%.2f, %.2f, %.2f), %.3f m off), heading read %.1f deg "
          "(stored %.1f); axes from GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS: x (%.3f, %.3f, %.3f) y (%.3f, %.3f, %.3f) "
          "z (%.3f, %.3f, %.3f), vs the heading formula x %.1f deg y %.1f deg off; frozen %d, collision disabled %d; "
          "apron corners %d of 4 probed (z %.2f %.2f %.2f %.2f); %zu world triangles",
          p.id, md.id, o.x, o.y, o.z, p.x, p.y, p.z, dpos, rad2deg(hd), rad2deg(p.h), R[0][0], R[1][0], R[2][0], R[0][1],
          R[1][1], R[2][1], R[0][2], R[1][2], R[2][2], rad2deg(err_x), rad2deg(err_y), frozen ? 1 : 0, coll_off ? 1 : 0,
          probed, p.apron_z[0], p.apron_z[1], p.apron_z[2], p.apron_z[3], p.tris.size());
}

// ---- entity life ----
void update_lod(Placed& p,float scale,bool verify=false){
    const auto& md=kModels[p.model];
    const float radius=ride_surface::reach(md.lo,md.hi,scale);
    const int target=ride_surface::draw_distance(radius);
    if(!verify && p.requested_lod==target)return;
    vise::NativeCall c;
    c.push_handle(p.ent);
    c.push_i32(target);
    if(!nat(0x58378840A04BF80Full,c,"SET_ENTITY_LOD_DIST"))return;
    p.requested_lod=target;
    if(verify){
        vise::NativeCall q;
        q.push_handle(p.ent);
        if(nat(0xD56B797C20DBF2F3ull,q,"GET_ENTITY_LOD_DIST"))
            RLOGI("draw distance #%u %s %.2fx: requested %d, read %d, radius %.1f",p.id,md.id,scale,target,q.return_i32(0),radius);
    }
}

bool apply_scale(Placed& p, float value) {
    vise::NativeCall c;
    c.push_handle(p.ent);
    c.push_f32(value);
    if(!nat(0xCC3E4B57B7CE42ABULL, c, "_SET_OBJECT_SCALE"))return false;
    update_lod(p,value);
    return true;
}

void configure(Placed& p) {
    p.requested_lod=0;
    const ramp_data::Model& md = kModels[p.model];
    ent_set(nh::SET_ENTITY_AS_MISSION_ENTITY, p.ent, {true, true}, "SET_ENTITY_AS_MISSION_ENTITY");
    set_pose(p.ent, p.x, p.y, p.z, p.h, p.tilted, p.pt, p.rl);
    if (p.scale != 1 && !apply_scale(p,p.scale)) p.scale = 1;
    update_lod(p,p.scale,true);
    enable_mega(p);
    ent_set(nh::FREEZE_ENTITY_POSITION, p.ent, {true}, "FREEZE_ENTITY_POSITION");
    model_void(nh::SET_MODEL_AS_NO_LONGER_NEEDED, md.key, "SET_MODEL_AS_NO_LONGER_NEEDED");
    if (p.held) ent_set(nh::SET_ENTITY_COLLISION, p.ent, {false, false, false}, "SET_ENTITY_COLLISION");  // 2026-12-09 forge
    if (p.alpha >= 0) {
        vise::NativeCall c;
        c.push_handle(p.ent);
        c.push_i32(p.alpha);
        c.push_bool(false);
        nat(nh::SET_ENTITY_ALPHA, c, "SET_ENTITY_ALPHA");
    }
    p.readback_due = true;  // next tick (the pose settles)
    p.next_check = GetTickCount64() + static_cast<ULONGLONG>(S().cfg.check_ms);
}

int job_alloc() {
    State& s = S();
    for (int i = 0; i < State::kJobs; ++i)
        if (!s.job_used[i]) {
            s.job_used[i] = true;
            s.jobs[i] = board::SpawnJob{};
            return i;
        }
    return -1;
}

// Frees a job slot unless its task is still pinned (running) or was left pinned after the timeout (`leaked`).
void job_release(int& j, bool leaked) {
    State& s = S();
    if (j >= 0 && j < State::kJobs && !leaked && !s.jobs[j].pinned) s.job_used[j] = false;
    j = -1;
}

void drop_entity(Placed& p, const char* why) {
    State& s = S();
    if (p.st == St::wait && p.job >= 0 && s.jobs[p.job].pinned) {
        s.orphans.push_back(p.job);  // never unpin a running task: poll it out (orphans_tick)
        p.job = -1;
    }
    job_release(p.job, false);
    if (p.st == St::model) model_void(nh::SET_MODEL_AS_NO_LONGER_NEEDED, kModels[p.model].key, "SET_MODEL_AS_NO_LONGER_NEEDED");
    if (p.ent.valid()) delete_entity(p.ent, why);
    p.ent = {};
    p.st = St::absent;
    p.axes_ok = false;
    p.tris.clear();
}

void fail(Placed& p, const char* why, bool job_leaked = false) {
    State& s = S();
    ++s.failed;
    RLOGW("#%u '%s' (%s): %s -> retry in %d s", p.id, kModels[p.model].id, kModels[p.model].name, why,
          s.cfg.retry_ms / 1000);
    if (p.st == St::model) model_void(nh::SET_MODEL_AS_NO_LONGER_NEEDED, kModels[p.model].key, "SET_MODEL_AS_NO_LONGER_NEEDED");
    p.st = St::failed;
    p.retry_at = GetTickCount64() + static_cast<ULONGLONG>(s.cfg.retry_ms);
    job_release(p.job, job_leaked);
}

void spawn_step(Placed& p) {
    State& s = S();
    const ramp_data::Model& md = kModels[p.model];
    const ULONGLONG now = GetTickCount64();
    if (p.st == St::model) {
        ++p.ticks;
        if (p.ticks > s.cfg.load_ticks) return fail(p, "model not loaded in time (ini ramps_load_ticks)");
        if (now >= p.next_request) {
            p.next_request = now + 500;
            model_void(nh::REQUEST_MODEL, md.key, "REQUEST_MODEL");
        }
        if (!model_bool(nh::HAS_MODEL_LOADED, md.key, "HAS_MODEL_LOADED")) return;
        RLOGI("#%u '%s': model loaded after %llu ms / %d ticks", p.id, md.id, now - p.t0, p.ticks);
        if (!s.cd_logged[p.model]) {  // once per model: the game's model box vs the generator's
            s.cd_logged[p.model] = true;
            Out16 lo{}, hi{};
            for (int k = 0; k < 4; ++k) lo.v[k] = hi.v[k] = NAN;
            vise::NativeCall c;
            c.push_u64(md.key);
            c.push_u64(reinterpret_cast<uint64_t>(&lo));
            c.push_u64(reinterpret_cast<uint64_t>(&hi));
            if (nat(nh::GET_MODEL_DIMENSIONS, c, "GET_MODEL_DIMENSIONS"))
                RLOGI("GET_MODEL_DIMENSIONS('%s'): min (%.3f, %.3f, %.3f) max (%.3f, %.3f, %.3f); archetype (static) "
                      "(%.3f, %.3f, %.3f)..(%.3f, %.3f, %.3f); collision bbox (%.3f, %.3f, %.3f)..(%.3f, %.3f, %.3f)",
                      md.id, lo.v[0], lo.v[1], lo.v[2], hi.v[0], hi.v[1], hi.v[2], md.arch_lo[0], md.arch_lo[1],
                      md.arch_lo[2], md.arch_hi[0], md.arch_hi[1], md.arch_hi[2], md.lo[0], md.lo[1], md.lo[2],
                      md.hi[0], md.hi[1], md.hi[2]);
        }
        p.st = St::submit;
        p.submit_tries = 0;
    }
    if (p.st == St::submit) {
        const char* why = "";
        if (p.job < 0) p.job = job_alloc();
        if (p.job < 0) {
            if (++p.submit_tries < 300) return;  // every slot busy (orphans finishing): wait
            return fail(p, "no free create job slot (create tasks left pinned)");
        }
        board::SpawnJob& j = s.jobs[p.job];
        if (!board::spawn_submit(md.key, {p.x, p.y, p.z}, j, why)) {
            if (why[0] == 'n' && why[1] == 'o' && why[2] == '_' && ++p.submit_tries < 300) return;  // transient
            return fail(p, why, std::strstr(why, "no strong handle") != nullptr);  // pinned, can't poll: slot kept
        }
        p.program = j.program;
        p.st = St::wait;
        RLOGI("#%u '%s': CREATE_OBJECT_NO_OFFSET submitted at (%.2f, %.2f, %.2f), task pinned (job %d, TLS slot %d, "
              "program 0x%llX)",
              p.id, md.id, p.x, p.y, p.z, p.job, j.slot, static_cast<unsigned long long>(p.program));
        return;
    }
    if (p.st == St::wait) {
        if (p.job < 0) return fail(p, "lost its create job");
        vise::NativeHandle h{};
        const char* why = "";
        board::SpawnJob& j = s.jobs[p.job];
        const board::SpawnRes r = board::spawn_poll(j, h, why);
        if (r == board::SpawnRes::pending) return;
        if (r == board::SpawnRes::failed) return fail(p, why, j.frames >= 300);  // timed out: left pinned, slot kept
        job_release(p.job, false);
        p.ent = h;
        if (!exists(h)) return fail(p, "DOES_ENTITY_EXIST false right after the task");
        const uint64_t got = ent_model(h);
        p.st = St::live;
        ++s.created;
        configure(p);
        RLOGI("#%u '%s': created after %llu ms: handle %016llX:%016llX model 0x%016llX (%s), program 0x%llX",
              p.id, md.id, now - p.t0, static_cast<unsigned long long>(h.hi), static_cast<unsigned long long>(h.lo),
              static_cast<unsigned long long>(got), got == md.key ? "ok" : "MISMATCH",
              static_cast<unsigned long long>(p.program));
    }
}

void begin_spawn(Placed& p) {
    State& s = S();
    const ramp_data::Model& md = kModels[p.model];
    if (s.bad_model[p.model]) return;
    if (!board::spawn_ready()) {
        fail(p, "create path unavailable (board engine checks failed or off after a fault)");
        return;
    }
    if (!model_bool(nh::IS_MODEL_IN_CDIMAGE, md.key, "IS_MODEL_IN_CDIMAGE")) {
        s.bad_model[p.model] = true;
        RLOGW("'%s' (%s 0x%016llX): IS_MODEL_IN_CDIMAGE false: this model can't be placed this session", md.id, md.name,
              static_cast<unsigned long long>(md.key));
        p.st = St::failed;
        p.retry_at = ~0ull;
        return;
    }
    p.st = St::model;
    p.t0 = GetTickCount64();
    p.ticks = 0;
    p.next_request = 0;
    RLOGI("#%u '%s' (%s): spawn at (%.2f, %.2f, %.2f) heading %.1f deg", p.id, md.id, md.name, p.x, p.y, p.z,
          rad2deg(p.h));
}

void orphans_tick() {
    State& s = S();
    for (size_t i = 0; i < s.orphans.size();) {
        vise::NativeHandle h{};
        const char* why = "";
        int j = s.orphans[i];
        board::SpawnJob& job = s.jobs[j];
        const board::SpawnRes r = board::spawn_poll(job, h, why);
        if (r == board::SpawnRes::pending) {
            ++i;
            continue;
        }
        if (r == board::SpawnRes::done) delete_entity(h, "create finished after its ramp was removed");
        job_release(j, job.frames >= 300);
        s.orphans.erase(s.orphans.begin() + static_cast<std::ptrdiff_t>(i));
    }
}

// ---- menu ops ----
int nearest(float x, float y) {
    State& s = S();
    int best = -1;
    float bd = s.cfg.pick_radius;
    for (int i = 0; i < static_cast<int>(s.placed.size()); ++i) {
        const float d = plan_dist(s.placed[static_cast<size_t>(i)], x, y);
        if (d < bd) bd = d, best = i;
    }
    return best;
}

void do_op(const vise::NativeHandle& ped) {
    State& s = S();
    const vise::Vec3 at = ent_coords(ped);
    if (!finite3(at)) return RLOGW("op: no player position");
    switch (s.op) {
        case Op::place: {
            if (static_cast<int>(s.placed.size()) >= s.cfg.max)
                return RLOGW("place: %zu placements already (ini ramps_max %d): remove some first", s.placed.size(),
                             s.cfg.max);
            const ramp_data::Model& md = kModels[s.sel];
            const float h = ent_heading(ped);
            if (!std::isfinite(h)) return RLOGW("place: no player heading");
            Placed p;
            p.id = s.next_id++;
            p.model = s.sel;
            ramps_store::place_origin(md.fwd_axis, md.fwd_sign, md.lo, md.hi, at.x, at.y, h, s.cfg.place_dist, p.x, p.y,
                                      p.h);
            float gz = NAN;
            const bool gok = ground_z(p.x, p.y, at.z + 1.5f, gz);
            p.z = (gok ? gz : at.z - s.cfg.ped_z_offset) + md.z_lift;  // 2026-12-09 forge: z_lift (pipes)
            RLOGI("place #%u '%s' (%s): player (%.2f, %.2f, %.2f) heading %.1f deg -> origin (%.2f, %.2f, %.2f) (ground "
                  "%s) heading %.1f deg; model forward %c%c lined up with the facing, near end %.2f m ahead",
                  p.id, md.id, md.name, at.x, at.y, at.z, rad2deg(h), p.x, p.y, p.z, gok ? "probed" : "probe failed: feet",
                  rad2deg(p.h), md.fwd_sign > 0 ? '+' : '-', md.fwd_axis ? 'y' : 'x', s.cfg.place_dist);
            s.placed.push_back(std::move(p));
            save();
            break;
        }
        case Op::rotate: {
            const int i = nearest(at.x, at.y);
            if (i < 0) return RLOGI("rotate: nothing placed within %.0f m", s.cfg.pick_radius);
            Placed& p = s.placed[static_cast<size_t>(i)];
            const ramp_data::Model& md = kModels[p.model];
            ramps_store::rotate_about_centre(md.lo, md.hi, p.x, p.y, p.h, s.cfg.rotate_deg * 0.0174532925f);
            if (p.st == St::live && p.ent.valid()) {
                set_pose(p.ent, p.x, p.y, p.z, p.h, p.tilted, p.pt, p.rl);
                p.readback_due = true;
                p.axes_ok = false;
            }
            RLOGI("rotate #%u '%s' by %.0f deg -> origin (%.2f, %.2f) heading %.1f deg", p.id, md.id, s.cfg.rotate_deg,
                  p.x, p.y, rad2deg(p.h));
            save();
            break;
        }
        case Op::remove: {
            const int i = nearest(at.x, at.y);
            if (i < 0) return RLOGI("remove: nothing placed within %.0f m", s.cfg.pick_radius);
            Placed& p = s.placed[static_cast<size_t>(i)];
            RLOGI("remove #%u '%s' at (%.2f, %.2f, %.2f)", p.id, kModels[p.model].id, p.x, p.y, p.z);
            drop_entity(p, "remove nearest");
            s.emit.clear();
            s.placed.erase(s.placed.begin() + i);
            s.busy = -1;
            save();
            break;
        }
        case Op::clear: {
            RLOGI("clear all: %zu placements", s.placed.size());
            for (Placed& p : s.placed) drop_entity(p, "clear all");
            s.emit.clear();
            s.placed.clear();
            s.busy = -1;
            save();
            break;
        }
    }
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------

void init(const vise_host_api_v1* host, const std::wstring& ini, const std::wstring& skate_dir) {
    State& s = S();
    s.host = host;
    Cfg& c = s.cfg;
    c.on = ini_num(ini, L"ramps", 1) != 0;
    // 2026-12-09 runtime-data: the models from ramp_models.bin (loaded before init by skate_data::load_all)
    const ramp_data::Table& rt = ramp_data::table();
    kModels = rt.info.ok() ? rt.models.data() : nullptr;
    kModelCount = rt.info.ok() ? static_cast<int>(rt.models.size()) : 0;
    s.no_models = kModelCount == 0;
    c.collision = ini_num(ini, L"ramps_collision", 1) != 0;
    c.place_dist = static_cast<float>(std::clamp(ini_num(ini, L"ramps_place_dist", 2.0), 0.0, 30.0));
    c.rotate_deg = static_cast<float>(std::clamp(ini_num(ini, L"ramps_rotate_deg", 45.0), -180.0, 180.0));
    c.pick_radius = static_cast<float>(std::clamp(ini_num(ini, L"ramps_pick_radius", 25.0), 1.0, 500.0));
    c.stream_in = static_cast<float>(std::clamp(ini_num(ini, L"ramps_stream_in", 120.0), 10.0, 1000.0));
    c.stream_out = static_cast<float>(std::clamp(ini_num(ini, L"ramps_stream_out", 160.0), c.stream_in + 10.0, 1500.0));
    c.world_radius = static_cast<float>(std::clamp(ini_num(ini, L"ramps_world_radius", 60.0), 5.0, 500.0));
    c.max = static_cast<int>(std::clamp(ini_num(ini, L"ramps_max", 64), 1.0, 512.0));
    c.clear_margin = static_cast<float>(std::clamp(ini_num(ini, L"ramps_clear_margin", 0.6), 0.0, 3.0));
    c.clear_above = static_cast<float>(std::clamp(ini_num(ini, L"ramps_clear_above", 0.08), 0.01, 1.0));
    c.apron = ini_num(ini, L"ramps_apron", 1) != 0;
    c.load_ticks = static_cast<int>(std::clamp(ini_num(ini, L"ramps_load_ticks", 300), 30.0, 3000.0));
    c.check_ms = static_cast<int>(std::clamp(ini_num(ini, L"ramps_check_ms", 1000), 100.0, 10000.0));
    c.retry_ms = static_cast<int>(std::clamp(ini_num(ini, L"ramps_retry_ms", 30000), 1000.0, 600000.0));
    c.ped_z_offset = static_cast<float>(std::clamp(ini_num(ini, L"ped_z_offset", 1.0), 0.0, 3.0));
    c.model = ini_str(ini, L"ramps_model", L"kicker");
    s.sel = std::max(model_index(c.model), 0);
    s.path = skate_dir + L"\\ramps.json";
    s.dir = skate_dir;  // 2026-12-09 forge: the layouts folder lives here
    std::string list;
    uint32_t tris = 0;
    for (int i = 0; i < kModelCount; ++i) {
        list += (i ? ", " : "") + std::string(kModels[i].id);
        tris += kModels[i].count;
    }
    RLOGI("config: ramps=%d collision=%d place %.1f m, rotate %.0f deg, pick %.0f m, stream in %.0f / out %.0f m, "
          "collision within %.0f m, max %d, clear margin %.2f m above %.2f m, apron %d, load %d ticks, check %d ms; "
          "%d models (%u collision triangles): %s",
          c.on ? 1 : 0, c.collision ? 1 : 0, c.place_dist, c.rotate_deg, c.pick_radius, c.stream_in, c.stream_out,
          c.world_radius, c.max, c.clear_margin, c.clear_above, c.apron ? 1 : 0, c.load_ticks, c.check_ms, kModelCount,
          tris, list.c_str());
    if (s.no_models) {
        RLOGW("no ramp models (%s): ramps off, the Ramps page says \"Ramp models not generated: run Setup\"; %ls is "
              "left as it is",
              skate_data::describe(rt.info, "ramp_models.bin").c_str(), s.path.c_str());
        c.on = false;
        return;
    }
    if (c.on) load();
}

bool enabled() { return S().cfg.on; }
bool models_missing() { return S().no_models; }

bool tick(const vise::NativeHandle& ped, float qx, float qy) {
    State& s = S();
    if (!s.host || !s.cfg.on) return false;
    pending_tick();
    orphans_tick();
    if (s.op_pending) {
        s.op_pending = false;
        if (ped.valid()) do_op(ped);
    }
    vise::Vec3 at = ped.valid() ? ent_coords(ped) : vise::Vec3{NAN, NAN, NAN};
    if (s.center_on) at = {s.center_x, s.center_y, 0.0f};  // 2026-12-09 forge: the editor camera streams them in
    const ULONGLONG now = GetTickCount64();
    const bool have_at = finite3(at);
    // Conservatively include the entire piece before its first transform readback.
    auto stream_distance=[&](const Placed& p){
        if(s.center_on && p.id==s.editorPriority)return -2.f;
        if(p.held)return -1.f;
        const auto& md=kModels[p.model];
        const float radius=ride_surface::reach(md.lo,md.hi,p.scale);
        const float keep=radius*(s.center_on?3.5f:2.f);
        if(s.center_on && p.scale>2.f && std::hypot(p.x-at.x,p.y-at.y)<ride_surface::draw_distance(radius)*.85f)return 0.f;
        return std::max(0.f,std::hypot(p.x-at.x,p.y-at.y)-keep);
    };
    // stream: delete far ones, check live ones, read back the new / rotated ones
    for (Placed& p : s.placed) {
        const float d = have_at ? stream_distance(p) : 0.0f;
        if (p.st == St::live) {
            if (have_at && d > s.cfg.stream_out && (!s.center_on || std::hypot(p.x-at.x,p.y-at.y)>p.requested_lod)) {
                RLOGI("#%u '%s': %.0f m away: streamed out", p.id, kModels[p.model].id, d);
                drop_entity(p, "streamed out");
                continue;
            }
            if (p.readback_due) {
                p.readback_due = false;
                readback(p);
            }
            if (now >= p.next_check) {
                p.next_check = now + static_cast<ULONGLONG>(s.cfg.check_ms);
                const bool e = exists(p.ent);
                const uint64_t m = e ? ent_model(p.ent) : 0;
                if (!e || m != kModels[p.model].key) {
                    RLOGW("#%u '%s': entity %s (model 0x%016llX): creating it again (the elected script program may "
                          "have changed)",
                          p.id, kModels[p.model].id, e ? "holds another model" : "gone", static_cast<unsigned long long>(m));
                    p.ent = {};
                    p.st = St::absent;
                    p.axes_ok = false;
                    p.tris.clear();
                    ++s.recreated;
                } else if (!p.held && mega(p) &&
                           ent_bool(nh::GET_ENTITY_COLLISION_DISABLED,p.ent,"GET_ENTITY_COLLISION_DISABLED")) {
                    enable_mega(p);
                }
            }
        } else if (p.st == St::failed && now >= p.retry_at && p.retry_at != ~0ull) {
            p.st = St::absent;
        }
    }
    // one create in flight: continue it, else start the nearest absent placement in range (found by state each tick,
    // so removals that shift indices can't strand a spawning placement)
    s.busy = -1;
    for (int i = 0; i < static_cast<int>(s.placed.size()); ++i) {
        const St st = s.placed[static_cast<size_t>(i)].st;
        if (st == St::model || st == St::submit || st == St::wait) {
            s.busy = i;
            break;
        }
    }
    if (s.busy >= 0) {
        spawn_step(s.placed[static_cast<size_t>(s.busy)]);
    } else if (have_at) {
        int best = -1;
        float bd = s.cfg.stream_in;
        for (int i = 0; i < static_cast<int>(s.placed.size()); ++i) {
            const Placed& p = s.placed[static_cast<size_t>(i)];
            if (p.st != St::absent || s.bad_model[p.model]) continue;
            const float d = stream_distance(p);
            if (d < bd) bd = d, best = i;
        }
        if (best >= 0) {
            Placed& p = s.placed[static_cast<size_t>(best)];
            begin_spawn(p);
            if (p.st == St::model) spawn_step(p);
        }
    }
    // the emitted set: live ramps with a frame, within world_radius of the skater / player
    s.emit.clear();
    uint64_t sig = 1469598103934665603ull;
    if (s.cfg.collision && std::isfinite(qx + qy)) {
        for (int i = 0; i < static_cast<int>(s.placed.size()); ++i) {
            const Placed& p = s.placed[static_cast<size_t>(i)];
            if (p.st != St::live || !p.axes_ok || p.tris.empty() || p.held) continue;  // forge: held = moving
            const float dx=std::max({0.f,p.box_lo[0]-qx,qx-p.box_hi[0]});
            const float dy=std::max({0.f,p.box_lo[1]-qy,qy-p.box_hi[1]});
            if (std::hypot(dx,dy) > s.cfg.world_radius + 10.0f) continue;
            s.emit.push_back(i);
            sig = (sig ^ (static_cast<uint64_t>(p.id) << 32 | p.rev)) * 1099511628211ull;
        }
    }
    sig ^= s.emit.size();
    if (now >= s.next_stats && !s.placed.empty()) {
        s.next_stats = now + 30000;
        log_stats("30 s");
    }
    if (sig != s.emit_sig) {
        s.emit_sig = sig;
        ++s.pushes;
        RLOGI("collision set changed: %zu ramps emitted (of %zu placed): a host world push is due", s.emit.size(),
              s.placed.size());
        return true;
    }
    return false;
}

// A live ramp may be the only available floor over water or a cache gap.
bool supports(float x,float y,float max_z,float* z,SurfaceTest test) {
    const State& s=S();
    for(int i:s.emit){
        const Placed& p=s.placed[static_cast<size_t>(i)];
        if(x<p.box_lo[0] || x>p.box_hi[0] || y<p.box_lo[1] || y>p.box_hi[1]) continue;
        if(test(p.tris,0,p.tris.size(),x,y,z,max_z))return true;
    }
    return false;
}

uint32_t append(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds) {
    State& s = S();
    if (!s.cfg.on || s.emit.empty()) return 0;
    kinds.resize(all.size(), 0);
    // 1. drop what the sampler / walls / a bake raised over a ramp's footprint (+ margin)
    const float top_pad = 0.5f;
    size_t w = 0;
    uint32_t cleared = 0;
    for (size_t i = 0; i < all.size(); ++i) {
        const SvHostTri& t = all[i];
        const float cx = (t.a.x + t.b.x + t.c.x) / 3.0f, cy = (t.a.y + t.b.y + t.c.y) / 3.0f;
        const float zmax = std::max({t.a.z, t.b.z, t.c.z}), zmin = std::min({t.a.z, t.b.z, t.c.z});
        bool drop = false;
        for (int e : s.emit) {
            const Placed& p = s.placed[static_cast<size_t>(e)];
            if (cx < p.box_lo[0] || cx > p.box_hi[0] || cy < p.box_lo[1] || cy > p.box_hi[1]) continue;
            const ramp_data::Model& md = kModels[p.model];
            float lx, ly, lz;
            to_local(p, cx, cy, (zmax + zmin) * 0.5f, lx, ly, lz);
            const float m = s.cfg.clear_margin/p.scale;
            if (lx < md.lo[0] - m || lx > md.hi[0] + m || ly < md.lo[1] - m || ly > md.hi[1] + m) continue;
            if (zmax - apron_at(p, lx, ly) <= s.cfg.clear_above) continue;  // ground level: kept
            if (zmin > p.O[2] + p.scale*md.hi[2] + top_pad) continue;               // above the ramp (a bridge): kept
            drop = true;
            break;
        }
        if (drop) {
            ++cleared;
            continue;
        }
        if (w != i) {
            all[w] = all[i];
            kinds[w] = kinds[i];
        }
        ++w;
    }
    all.resize(w);
    kinds.resize(w);
    // 2. the ramps
    const size_t before = all.size();
    for (int e : s.emit) {
        const Placed& p = s.placed[static_cast<size_t>(e)];
        all.insert(all.end(), p.tris.begin(), p.tris.end());
    }
    kinds.resize(all.size(), kPushKind);
    const uint32_t added = static_cast<uint32_t>(all.size() - before);
    if (added != s.last_appended || cleared != s.last_cleared)
        RLOGI("host world: %u ramp triangles appended (%zu ramps, aprons included), %u live / baked triangles raised "
              "over their footprints dropped",
              added, s.emit.size(), cleared);
    s.last_appended = added, s.last_cleared = cleared;
    return added;
}

int model_count() { return kModelCount; }
const char* model_display(int i) { return i >= 0 && i < kModelCount ? kModels[i].display : "?"; }
const char* model_id(int i) { return i >= 0 && i < kModelCount ? kModels[i].id : "?"; }
int model_selected() { return S().sel; }
void select_model(int i) {
    State& s = S();
    if (i < 0 || i >= kModelCount || i == s.sel) return;
    RLOGI("model: '%s' -> '%s' (%s)", kModels[s.sel].id, kModels[i].id, kModels[i].name);
    s.sel = i;
    save();
}
int placed_count() { return static_cast<int>(S().placed.size()); }
void request(Op op) {
    State& s = S();
    s.op = op;
    s.op_pending = true;
}

void log_stats(const char* why) {
    State& s = S();
    int n[6] = {};
    for (const Placed& p : s.placed) ++n[static_cast<int>(p.st)];
    RLOGI("stats (%s): %zu placed: %d live, %d absent, %d spawning, %d failed; %zu emitted; created %u, re-created %u, "
          "deleted %u, failures %u; orphan tasks %zu; last push %u triangles appended / %u dropped",
          why, s.placed.size(), n[static_cast<int>(St::live)], n[static_cast<int>(St::absent)],
          n[static_cast<int>(St::model)] + n[static_cast<int>(St::submit)] + n[static_cast<int>(St::wait)],
          n[static_cast<int>(St::failed)], s.emit.size(), s.created, s.recreated, s.deleted, s.failed, s.orphans.size(),
          s.last_appended, s.last_cleared);
}

void shutdown() {
    State& s = S();
    size_t live = 0, pinned = 0;
    for (const Placed& p : s.placed) {
        live += p.st == St::live;
        pinned += p.st == St::wait && p.job >= 0 && s.jobs[p.job].pinned;
    }
    pinned += s.orphans.size();
    if (live || pinned)
        RLOGW("unload: %zu ramp entities live, %zu create tasks pinned: natives can't run here, they stay until the game "
              "cleans them up (ramps.json keeps the placements)",
              live, pinned);
    s.host = nullptr;
}

// ---- 2026-12-09 forge: park editor API ----------------------------------------------------------------------------
namespace {
int find_id(uint32_t id) {
    State& s = S();
    for (int i = 0; i < static_cast<int>(s.placed.size()); ++i)
        if (s.placed[static_cast<size_t>(i)].id == id) return i;
    return -1;
}
std::wstring layout_path(int slot) { return S().dir + L"\\layouts\\layout" + std::to_wstring(slot) + L".json"; }
}  // namespace

int category_count() { return static_cast<int>(ramp_data::table().categories.size()); }
const char* category_name(int c) { return c >= 0 && c < category_count() ? ramp_data::table().categories[static_cast<size_t>(c)].display : "?"; }
int model_category(int m) { return m >= 0 && m < kModelCount ? kModels[m].category : -1; }
float model_z_lift(int m) { return m >= 0 && m < kModelCount ? kModels[m].z_lift : 0.0f; }
void model_box(int m, float lo[3], float hi[3]) {
    for (int k = 0; k < 3; ++k) {
        lo[k] = m >= 0 && m < kModelCount ? kModels[m].lo[k] : 0.0f;
        hi[k] = m >= 0 && m < kModelCount ? kModels[m].hi[k] : 0.0f;
    }
}
void model_fwd(int m, int& axis, int& sign) {
    axis = m >= 0 && m < kModelCount ? kModels[m].fwd_axis : 1;
    sign = m >= 0 && m < kModelCount ? kModels[m].fwd_sign : 1;
}

uint32_t add(int model, float x, float y, float z, float h, const char* why) {
    State& s = S();
    if (!s.cfg.on || model < 0 || model >= kModelCount || !std::isfinite(x + y + z + h)) return 0;
    if (static_cast<int>(s.placed.size()) >= s.cfg.max) {
        RLOGW("add (%s): %zu placements already (ini ramps_max %d)", why, s.placed.size(), s.cfg.max);
        return 0;
    }
    if (s.bad_model[model]) {
        RLOGW("add (%s): '%s' is not in the cdimage this session", why, kModels[model].id);
        return 0;
    }
    Placed p;
    p.id = s.next_id++;
    p.model = model;
    p.x = x, p.y = y, p.z = z, p.h = h;
    while (p.h > ramps_store::kPi) p.h -= 2 * ramps_store::kPi;
    while (p.h <= -ramps_store::kPi) p.h += 2 * ramps_store::kPi;
    RLOGI("add #%u '%s' (%s) (%s): origin (%.2f, %.2f, %.2f) heading %.1f deg", p.id, kModels[model].id,
          kModels[model].name, why, x, y, z, rad2deg(p.h));
    const uint32_t id = p.id;
    if(s.center_on)s.editorPriority=id;
    s.placed.push_back(std::move(p));
    s.layout.clear();
    save();
    return id;
}

bool info(uint32_t id, Info& out) {
    State& s = S();
    const int i = find_id(id);
    if (i < 0) return false;
    const Placed& p = s.placed[static_cast<size_t>(i)];
    out.id = p.id;
    out.model = p.model;
    out.x = p.x, out.y = p.y, out.z = p.z, out.h = p.h;
    out.scale = p.scale;
    out.pitch = p.pt, out.roll = p.rl;  // 2026-12-09 forge2
    out.live = p.st == St::live && p.ent.valid();
    out.failed=p.st==St::failed;
    out.held = p.held;
    out.ent = p.ent;
    return true;
}

bool move(uint32_t id, float x, float y, float z, float h) {
    State& s = S();
    const int i = find_id(id);
    if (i < 0 || !std::isfinite(x + y + z + h)) return false;
    Placed& p = s.placed[static_cast<size_t>(i)];
    while (h > ramps_store::kPi) h -= 2 * ramps_store::kPi;
    while (h <= -ramps_store::kPi) h += 2 * ramps_store::kPi;
    p.x = x, p.y = y, p.z = z, p.h = h;
    if (p.st == St::live && p.ent.valid()) {
        set_pose(p.ent, x, y, z, h, p.tilted, p.pt, p.rl);
        p.axes_ok = false;
        p.tris.clear();
        if (!p.held) p.readback_due = true;
    }
    if (!p.held) {
        s.layout.clear();
        save();
    }
    return true;
}

bool set_scale(uint32_t id, float value) {
    const int i = find_id(id);
    if (i < 0 || !(value >= .25f && std::isfinite(value))) return false;
    Placed& p = S().placed[static_cast<size_t>(i)];
    if (p.scale == value) return true;
    if (p.st == St::live && p.ent.valid()) {
        if (!apply_scale(p, value)) return false;
        p.axes_ok = false;
        p.tris.clear();
        if (!p.held) p.readback_due = true;
    }
    p.scale = value;
    if (!p.held) { S().layout.clear(); save(); }
    return true;
}

bool set_tilt(uint32_t id, float pitch, float roll) {  // 2026-12-09 forge2
    State& s = S();
    const int i = find_id(id);
    if (i < 0 || !std::isfinite(pitch + roll)) return false;
    Placed& p = s.placed[static_cast<size_t>(i)];
    auto wrap = [](float a) {
        while (a > ramps_store::kPi) a -= 2 * ramps_store::kPi;
        while (a <= -ramps_store::kPi) a += 2 * ramps_store::kPi;
        return a;
    };
    p.pt = wrap(pitch), p.rl = wrap(roll);
    p.tilted = true;
    if (p.st == St::live && p.ent.valid()) {
        set_pose(p.ent, p.x, p.y, p.z, p.h, true, p.pt, p.rl);
        p.axes_ok = false;
        p.tris.clear();
        if (!p.held) p.readback_due = true;
    }
    RLOGI("tilt #%u '%s': pitch %.1f roll %.1f deg (heading %.1f)%s", p.id, kModels[p.model].id, rad2deg(p.pt),
          rad2deg(p.rl), rad2deg(p.h), p.held ? " (held: collision after release)" : "");
    if (!p.held) {
        s.layout.clear();
        save();
    }
    return true;
}

void set_held(uint32_t id, bool held) {
    State& s = S();
    const int i = find_id(id);
    if (i < 0) return;
    Placed& p = s.placed[static_cast<size_t>(i)];
    if (p.held == held) return;
    p.held = held;
    const bool live = p.st == St::live && p.ent.valid();
    if (live) {
        if (!held && mega(p) && p.scale!=1 && !apply_scale(p,p.scale)) p.scale=1;
        ent_set(nh::SET_ENTITY_COLLISION, p.ent, {!held, false, false}, "SET_ENTITY_COLLISION");
        if (!held)update_lod(p,p.scale,true);
        if (!held) p.readback_due = true;  // frame read back next tick -> collision set changes -> push
    }
    RLOGI("#%u '%s' %s (entity %s): %s", p.id, kModels[p.model].id, held ? "grabbed" : "released",
          live ? "live" : "not created yet",
          held ? "GTA collision off, left out of Skate's collision" : "GTA collision on, frame read back next tick");
    if (!held) {
        s.layout.clear();
        save();
    }
}

void set_alpha(uint32_t id, int alpha) {
    State& s = S();
    const int i = find_id(id);
    if (i < 0) return;
    Placed& p = s.placed[static_cast<size_t>(i)];
    alpha = alpha < 0 ? -1 : std::min(alpha, 255);
    if (p.alpha == alpha) return;
    p.alpha = alpha;
    if (p.st != St::live || !p.ent.valid()) return;
    vise::NativeCall c;
    c.push_handle(p.ent);
    if (alpha < 0) {
        nat(nh::RESET_ENTITY_ALPHA, c, "RESET_ENTITY_ALPHA");
    } else {
        c.push_i32(alpha);
        c.push_bool(false);
        nat(nh::SET_ENTITY_ALPHA, c, "SET_ENTITY_ALPHA");
    }
}

bool remove(uint32_t id, const char* why) {
    State& s = S();
    const int i = find_id(id);
    if (i < 0) return false;
    Placed& p = s.placed[static_cast<size_t>(i)];
    RLOGI("remove #%u '%s' at (%.2f, %.2f, %.2f) (%s)", p.id, kModels[p.model].id, p.x, p.y, p.z, why);
    drop_entity(p, why);
    s.emit.clear();
    s.placed.erase(s.placed.begin() + i);
    s.busy = -1;
    s.layout.clear();
    save();
    return true;
}

void clear_all(const char* why) {
    State& s = S();
    if (s.no_models) return;  // 2026-12-09 runtime-data
    RLOGI("clear all (%s): %zu placements", why, s.placed.size());
    for (Placed& p : s.placed) drop_entity(p, why);
    s.emit.clear();
    s.placed.clear();
    s.busy = -1;
    s.layout.clear();
    save();
}

uint32_t pick(float x, float y, float z, const vise::NativeHandle& hit_ent, float radius) {
    State& s = S();
    if (hit_ent.valid())
        for (const Placed& p : s.placed)
            if (p.ent.valid() && p.ent.lo == hit_ent.lo && p.ent.hi == hit_ent.hi) return p.id;
    uint32_t best = 0;
    float bd = INFINITY;
    for (const Placed& p : s.placed) {  // footprint (+0.5 m) holding the point, in the stored pose
        const ramp_data::Model& md = kModels[p.model];
        float ax[2], ay[2];
        ramps_store::axes_xy(p.h, ax, ay);
        const float dx = (x - p.x)/p.scale, dy = (y - p.y)/p.scale;
        const float lx = dx * ax[0] + dy * ax[1], ly = dx * ay[0] + dy * ay[1];
        if (lx < md.lo[0] - 0.5f || lx > md.hi[0] + 0.5f || ly < md.lo[1] - 0.5f || ly > md.hi[1] + 0.5f) continue;
        if (z < p.z + p.scale*md.lo[2] - 1.0f || z > p.z + p.scale*md.hi[2] + 1.0f) continue;
        const float d = plan_dist(p, x, y);
        if (d < bd) bd = d, best = p.id;
    }
    if (best) return best;
    for (const Placed& p : s.placed) {
        const float d = plan_dist(p, x, y);
        if (d < radius && d < bd) bd = d, best = p.id;
    }
    return best;
}

bool owns_entity(const vise::NativeHandle& h) {
    if (!h.valid()) return false;
    for (const Placed& p : S().placed)
        if (p.ent.valid() && p.ent.lo == h.lo && p.ent.hi == h.hi) return true;
    return false;
}

void set_stream_center(bool on, float x, float y) {
    State& s = S();
    if (on != s.center_on) RLOGI("stream centre: %s", on ? "the editor camera" : "the player again");
    if(!on)s.editorPriority=0;
    s.center_on = on && std::isfinite(x + y);
    s.center_x = x, s.center_y = y;
}

bool layout_exists(int slot) {
    const DWORD a = GetFileAttributesW(layout_path(slot).c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool layout_save(int slot) {
    State& s = S();
    CreateDirectoryW((s.dir + L"\\layouts").c_str(), nullptr);
    const std::wstring path = layout_path(slot);
    const std::string name = "layout" + std::to_string(slot);
    if (!write_file(path, name)) return false;
    s.layout = name;
    save();
    RLOGI("layout %d saved: %zu placements -> %ls", slot, s.placed.size(), path.c_str());
    return true;
}

bool layout_load(int slot) {
    State& s = S();
    if (s.no_models) return false;  // 2026-12-09 runtime-data
    const std::wstring path = layout_path(slot);
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        RLOGW("layout %d: no file %ls", slot, path.c_str());
        return false;
    }
    std::stringstream ss;
    ss << in.rdbuf();
    ramps_store::File f;
    std::string err;
    int skipped = 0;
    if (!ramps_store::from_json(ss.str(), f, err, skipped)) {
        RLOGW("layout %d: %ls: %s: not loaded", slot, path.c_str(), err.c_str());
        return false;
    }
    for (Placed& p : s.placed) drop_entity(p, "layout load");
    s.emit.clear();
    s.placed.clear();
    s.busy = -1;
    int unknown = 0;
    for (const ramps_store::Entry& e : f.ramps) {
        const int m = model_index(e.model);
        if (m < 0) {
            ++unknown;
            continue;
        }
        if (static_cast<int>(s.placed.size()) >= s.cfg.max) break;
        Placed p;
        p.id = s.next_id++;
        p.model = m;
        p.x = e.x, p.y = e.y, p.z = e.z;
        p.h = e.heading_deg * 0.0174532925f;
        p.scale = e.scale;
        p.pt = e.pitch_deg * 0.0174532925f, p.rl = e.roll_deg * 0.0174532925f;  // 2026-12-09 forge2
        p.tilted = p.pt != 0.0f || p.rl != 0.0f;
        s.placed.push_back(std::move(p));
    }
    s.layout = "layout" + std::to_string(slot);
    save();
    RLOGI("layout %d loaded from %ls (saved %s): %zu placements (%d malformed, %d unknown model)", slot, path.c_str(),
          f.saved.empty() ? "?" : f.saved.c_str(), s.placed.size(), skipped, unknown);
    return true;
}

}  // namespace ramps
