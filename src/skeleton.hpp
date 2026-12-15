// vise-skate: GTA VI 1.0.2.1 ped skeleton reader / one-bone writer (stage A of "body pose").
// Layout, RVAs and evidence: code/brain/character/notes/ped-skeleton.md. No natives here (the caller runs those in the
// tick); every engine call and memory access is build-checked, signature-checked and SEH-guarded, and the first
// fault switches the whole module off for the session.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace skel {

constexpr uint32_t kMaxBones = 2048, kMaxParts = 16;

// One resolved skeleton (valid for the tick it was resolved in).
struct Pose {
    uintptr_t base = 0;     // game image base (larp-image-*.dll under larp)
    uintptr_t ped = 0;      // CPed* (0x0526E340 resolver)
    uintptr_t getter = 0;   // ped vtable +0xA8 target (absolute)
    uintptr_t skel = 0;     // the skeleton object S (ped vtable +0xA8 result)
    uintptr_t buf = 0;      // S+0x00 pose buffer
    uintptr_t ent = 0;      // S+0x08 entity matrix (4 rows x 16 bytes)
    uint32_t parts = 0;     // S+0x14 skeleton-data parts
    uintptr_t part[kMaxParts] = {};      // S+0x18 + 8*i  (crSkeletonData*)
    uint32_t part_bones[kMaxParts] = {}; // part +0x6C (u16)
    uint32_t part0 = 0;     // S+0x1D0 bones of part 0
    uint32_t total = 0;     // S+0x1D4 bones in all parts
    uint32_t slots = 0;     // S+0x1D8 K: animated transforms (records) in the pose buffer
    // pose buffer: [K locals][root][K objects][i16 slot[total]][i16 parent[total]], records 0x30 = quat, trans, scale
    uintptr_t local_at(int slot) const { return buf + uintptr_t(slot) * 0x30; }
    uintptr_t root_at() const { return buf + uintptr_t(slots) * 0x30; }
    uintptr_t object_at(int slot) const { return buf + (uintptr_t(slots) + 1 + uintptr_t(slot)) * 0x30; }
    uintptr_t slot_table() const { return buf + (uintptr_t(slots) * 2 + 1) * 0x30; }
    uintptr_t parent_table() const { return slot_table() + uintptr_t(total) * 2; }
};

struct Rec {  // one pose record (0x30)
    float q[4], t[4], s[4];
};

struct Bone {
    int index = -1;
    uint32_t id32 = 0;      // bone record +0x1C (key map; not joaat of the name)
    uint16_t id16 = 0;      // bone record +0x4A (key map)
    int16_t parent_data = -1;  // bone record +0x46 (index within its part)
    int16_t parent = -1;       // pose buffer parent table (global index)
    int16_t slot = -1;         // pose buffer slot table (-1 = not animated)
    uint32_t part = 0;
    char name[64] = {};
    float bq[4] = {}, bt[3] = {}, bs[3] = {};  // bind local (bone record)
    bool live = false;
    Rec local{}, object{};
};

struct Status {
    bool off = false;       // switched off after a fault or a failed build/signature check
    std::string why;        // last reason
};

// Image base + build + signature checks (once; cached). false = unusable this session.
bool ready(std::string& why);
const Status& status();

// Resolves the skeleton of the ped behind a 16-byte handle and validates the layout. Calls two engine functions
// (resolver, ped vtable +0xA8) under SEH.
bool resolve(uint64_t lo, uint64_t hi, Pose& out, std::string& why);

// Reads every bone (names, ids, parents, bind locals, live local/object records). Guarded reads only.
bool read_bones(const Pose& p, std::vector<Bone>& out, std::string& why);

bool read_rec(uintptr_t at, Rec& out);
bool write_quat(uintptr_t rec_at, const float q[4]);  // targeted, writable check, SEH; returns false on fault
bool read_bytes(uintptr_t at, void* dst, size_t n);

// Entity transform: rows R0..R2 (unit axes), scale (x = y = row1.w + 1, z = row2.w + 1; row0.w is not a scale) and
// the sector-packed translation row.
struct Entity {
    float r[3][3];
    float scale[3];
    float t_rem[3];
    int16_t sector[2];
    float t_world[3];  // t_rem + 32 * sector (x, y)
};
bool read_entity(const Pose& p, Entity& e);
// 2026-12-10 review S2: the same reads through range caches (no VirtualQuery per call); pose tick only
bool read_entity_tick(const Pose& p, Entity& e);
bool read_rec_tick(uintptr_t at, Rec& out);
// model-space point -> world, as the game's 0x04FB4F10 does (translation from the decoded row)
void to_world(const Entity& e, const float p[3], float out[3]);

// Background change-timing sampler for one record (reads only; own thread, bounded).
void timing_start(uintptr_t rec_at, const float ours[4], uint32_t ms);
void timing_note_tick();      // the tick's start time (QPC)
void timing_set_ours(const float ours[4]);
void timing_retarget(uintptr_t rec_at);  // the record moved (new pose buffer): watch the new address, no event
bool timing_done();
std::string timing_summary();

// Description of the last fault (module + RVA), "" if none.
std::string last_fault();

// Pose buffer address history (S+0 changes every 0.3-0.5 s in game): every address, dwell, reuse vs new.
void buf_reset();
bool buf_note(uintptr_t buf);  // true = the buffer moved since the last note
std::string buf_summary();

// "Find pose writer": hardware write watch (DR0-DR3, write, 8 bytes) on the bone's object record, its local record,
// the buffer's first record and S+0 on every thread of the process (threads that already use debug registers are
// left alone). A first-in VEH records RIP, thread, registers, unwind and a call-preceded stack scan into a fixed
// ring. Stops at max_hits or ms; re-arms when the buffer moves; clears every thread at the end, on a fault, and in
// watch_shutdown(). No natives.
bool watch_start(const Pose& p, int slot, uint32_t max_hits, uint32_t ms, std::string& msg);
bool watch_active();
void watch_tick(const Pose* p, std::vector<std::string>& lines);  // once per tick; p = this tick's resolve or null
void watch_stop(const char* why, std::vector<std::string>& lines);
void watch_shutdown();  // plugin unload: clear the debug registers, remove the VEH

// ---- stage B: post-writer pose hook (detour of the per-frame pose writer 0x04DA5740) ----
// The tick fills the back frame and publishes it (lock-free triple buffer); the hook, on the game's anim worker,
// right after the writer, applies the latest frame to the target skeleton's current buffer (S+0 read per call).
enum PoseMode : uint8_t {
    kPoseSetObject = 0,    // object := (q, t) given in model space; local derived from the parent as it is now
    kPoseFollow = 1,       // object := parent object * the game's local (children of posed bones)
    kPoseRotateLocal = 2,  // local.q := local.q * q, then object := parent object * local (tests)
    kPoseSetLocal = 3,     // local.q/t := (q, t) (the game's local scale kept), object := parent object * local
    kPoseGameRot = 4,      // 2026-12-10 gun aim: object.q := nlerp(q, the game's object q, lt[0]); object.t := t
    kPoseFollowLook = 5,   // 2026-12-10 gun aim: follow, then turn the bone so its forward (q[0..2], bone object
                           // frame) points at t (model-space unit direction): lt[0] share of the angle, at most lt[1] rad
                           // (2026-12-08: ini pose_bind, helpers held at their bind local instead of the game's)
};
struct PoseEntry {
    int16_t slot = -1;
    int16_t parent_slot = -1;  // -1 = the root record
    uint8_t mode = kPoseFollow;
    uint8_t inject = 0;        // 0.7.2 pose_mode=output: write lq/lt into the anim output before the writer runs
    int16_t bone = -1;         // global bone index (row of the writer's index table)
    float q[4] = {0, 0, 0, 1};
    float t[3] = {};
    float lq[4] = {0, 0, 0, 1};  // 0.7.2: the local (parent-relative) rotation / translation for the anim output
    float lt[3] = {};
};
// 0.8.0 (2026-12-08, PORT.md section 21): anim output injection, per channel (rotation / translation) categories.
// Table codes (per bone channel, from the index table): kInjOk writable, kInjMisaligned (offset not a multiple of 4 or
// bone out of range), kInjShared (another plain track reads the same floats), kInjSharedBit15 (only bit-15 tracks read
// them: refused only in bit-15 mode "frame"), kInjBit15 (the channel's own offset has bit 15: in mode "other" it does
// not address this frame), kInjOverlap (rotation and translation overlap). Value codes (per frame): kInjBind (a bind
// marker / non-finite value: written when pose_inject_over_bind), kInjValue (finite but implausible: refused).
enum InjCat : int { kInjOk = 0, kInjMisaligned, kInjShared, kInjSharedBit15, kInjBit15, kInjOverlap, kInjBind, kInjValue,
                    kInjCats };
const char* inj_cat_name(int c);
// pose_bit15: 0 = "frame" (bit-15 offsets index this frame too: 0.7.2 behaviour), 1 = "other" (they do not: their
// floats are left out of the overlap count and the channel is not written). pose_inject_over_bind: see kInjBind.
void inj_config(int bit15_mode, bool over_bind);

struct PoseFrame {
    uintptr_t skel = 0;  // only this skeleton is posed
    uint32_t slots = 0, total = 0;  // must match S+0x1D8 / S+0x1D4 at apply time
    uint32_t n = 0;                 // entries, parents before children
    uint64_t made_ms = 0;           // set by hook_publish; frames older than 400 ms are not applied
    PoseEntry e[kMaxBones];
};
struct HookStats {
    uint64_t calls = 0, matches = 0, applied = 0, moves = 0, stale = 0, empty = 0, mismatch = 0, busy = 0;
    // 0.7.2 pose_mode=output: frames whose anim output got our locals, bones written, bones refused by the index
    // table check (shared / overlapping / out-of-range offsets), calls refused whole (table or frame check failed)
    uint64_t injected = 0, inj_bones = 0, inj_refused = 0, inj_failed = 0;
    // 0.8.0: bones with one channel written; channel counts per InjCat (kInjOk = channels written)
    uint64_t inj_partial = 0, inj_cat[kInjCats] = {};
    // 0.8.0b: post pass entries redone / skipped (already right from the injected frame), garment bones re-anchored
    uint64_t post_done = 0, post_skipped = 0, reanchored = 0;
    std::string inj_why;  // last whole-call refusal reason
    bool off = false, installed = false;
    float last_q[4] = {};  // local quat of the first entry after the last apply
    std::string fault;
};
bool hook_install(std::string& msg);  // build + signature checks, stub within 2 GB, atomic 8-byte patch, readback
void hook_uninstall();                // restores the 8 bytes (the stub stays allocated)
bool hook_installed();
void hook_set_target(uintptr_t skel); // 0 = pose nothing
uintptr_t hook_target();
PoseFrame& hook_back_frame();         // tick only
void hook_publish();                  // tick only
void hook_clear();                    // publish an empty frame
void hook_stats(HookStats& s);

// ---- 0.7.2 (2026-12-08, PORT.md section 20): clothes / attachments follow the pose ----
// pose_mode: false = after_writer (0.3-0.7.1: only S's records are rewritten after the writer), true = output (the
// player's anim output frame gets our posed locals BEFORE the writer, then the after-writer pass runs as before).
// The frame is the writer's source; later jobs of the same chain (0x048AA870: attachments, fragment sync) read
// the frame through the same index table, not S's records.
void hook_set_output_mode(bool on);
bool hook_output_mode();

// ---- 0.8.0 (2026-12-08, PORT.md section 21): FPS profile and A/B ----
// Pass-through: the detour only calls the original writer (nothing read or written; timing still counted).
void hook_set_passthrough(bool on);
bool hook_passthrough();
// Hook timing since the last call (consumed): player writer calls timed, our time before / after the original
// (pre = rewrite check + anim output injection, post = S's records), the original writer for the player, the slowest
// call of ours, and every 32nd other ped's writer as a baseline. vq_calls = VirtualQuery walks inside the hook.
struct HookPerf {
    uint64_t calls = 0, matches = 0, busy = 0;  // totals (the caller diffs them)
    uint64_t timed = 0, other_n = 0, vq_calls = 0;
    double pre_us = 0, post_us = 0, orig_us = 0, max_ours_us = 0, other_us = 0;  // sums (max: max)
    bool pass = false, output = false, target = false;
};
void hook_perf(HookPerf& p);
// Re-reads S's header (buffer, entity matrix, counts) from memory only (SEH, no engine call); false = counts changed
// or unreadable: resolve again.
bool reread(Pose& p);

// Diagnostics, armed by the tick at a ride start. Category per slot: 0 SKEL_, 1 RB_, 2 GM_ (garment / cloth bones),
// 3 FB_/FACIAL_ (face), 4 other helpers (MH_, BM_, PH_, ...).
constexpr int kCats = 5;
struct HookDiag {
    // "rewrite" check: the records right after our write vs the same slots at the player's next writer call
    bool rewrite_done = false;
    uint32_t slots = 0;
    uint32_t changed_local[kCats] = {}, changed_object[kCats] = {}, total[kCats] = {};
    float max_obj_dt[kCats] = {}, max_obj_deg[kCats] = {};
    int16_t first_changed[kCats][6] = {};  // up to 6 changed slots per category (-1 = none)
    bool buf_moved = false;
    uint32_t ms_between = 0;
    // "siblings" check: other writer calls (other skeletons) sharing the player's anim output or index table
    bool sib_done = false;
    uint32_t player_calls = 0, src_changes = 0;
    uintptr_t player_ret = 0;  // return address of the player's writer call (image RVA; absolute if outside)
    struct Sib {
        uintptr_t skel = 0, ret = 0;  // ret: caller's return address (image RVA)
        uint32_t calls = 0, same_src = 0, same_idx = 0, slots = 0, total = 0;
    } sib[8];
    uint32_t nsib = 0, sib_overflow = 0;
    // index table check (output mode, or computed once for the diag): bones, table bytes, frame floats spanned,
    // bones whose rotation + translation tracks are private (injectable), offsets with the 0x8000 bit
    uint32_t tab_bones = 0, tab_bytes = 0, frame_floats = 0, private_bones = 0, high_bit = 0;
    uint32_t chan_codes[2][kInjCats] = {};  // 0.8.0: bones per table code, [0] rotation, [1] translation
    bool tab_ok = false;
};
// cat: one byte per slot (copied); window_ms: how long the sibling check runs
void hook_diag_arm(const uint8_t* cat, uint32_t n, uint32_t window_ms);
// true once both checks finished (or timed out); copies the results and disarms
bool hook_diag_take(HookDiag& out);

// ---- 0.8.0b garment / helper re-anchoring (animation-pipeline.md to-do 3) ----
// Per bone: slot, its parent's slot (-1 root), the anchor's slot (nearest SKEL_Pelvis / SKEL_Spine* ancestor) and the
// path below the anchor down to the bone (global bone indices + bind locals), parents first.
struct ReanchorBone {
    int16_t slot = -1, parent_slot = -1, anchor_slot = -1;
    uint16_t path_off = 0, path_len = 0;
};
struct ReanchorPath {
    int16_t bone = -1;
    float bq[4] = {0, 0, 0, 1}, bt[3] = {};
};
struct ReanchorPlan {
    uintptr_t skel = 0;
    uint32_t total = 0, slots = 0;
    bool use_bind = false;  // 0.8.8: the path below the anchor from bind locals (no frame read in the hook)
    std::vector<ReanchorBone> b;
    std::vector<ReanchorPath> path;
};
void reanchor_set(ReanchorPlan* plan);  // tick; takes ownership (nullptr = off)

// Flagged entries whose channel the index table refuses (for the once-per-ride per-bone log). Tick only.
struct InjCode {
    int16_t bone;
    uint8_t rot, trans;  // InjCat
};
uint32_t inj_codes(const PoseFrame& f, InjCode* out, uint32_t max);

// ---- 2026-12-09 anim-inject (PORT.md section 45, notes/2026-12-09-anim-inject.md) ----
// Entity matrix (S+8 = entity +0x50: rows at +0x00/+0x10/+0x20, translation remainder at +0x30 and int16 sector x/y
// at +0x3C/+0x3E: world = rem + 32 * sector). The anim-stamp diag and hook placement were deleted 2026-12-10 (review
// S4: 1 player anim batch per tick, world-true pose). By pointer (S+8). read: guarded. write (ainj_matrix_place): rows (nullptr = keep) xyz lanes and the
// world translation as remainder against the CURRENT sector (refused if the remainder would exceed 96 m or the move
// exceeds max_move_m); w lanes untouched; region + SEH guarded. Tick only.
bool read_entity_at(uintptr_t ent, Entity& e);
bool write_entity_at(uintptr_t ent, const float (*rows)[3], const float t_world[3], float max_move_m, std::string& why);


// ---- 2026-12-09 garments (code/brain/world/skate/notes/2026-12-09-garments.md, PORT.md section 46) ----
// 2026-12-10 review S9: the linked skeletons, palette / frag sync / capture hooks, the render copy fix and the A/B probe
// were deleted; the cloth job feed below is the production path.
// Simulated layers (garments note section 8): the secondary-motion / CPU cloth job 0x048B0590 reads the anim frame, not
// S. feed = our pose into that frame before the job.
bool sim_hook_install(std::string& msg);
void sim_hook_uninstall();
void sim_config(bool on, bool feed);
struct SimStats {
    bool installed = false, off = false;
    uintptr_t player_dir = 0;
    uint64_t calls = 0, player = 0, injected = 0, stale = 0, busy = 0, same_src = 0, faults = 0, skipped = 0, bad = 0;
    // feed (result 13): injected into the writer's own src; skipped: layout not the writer src's / bad size, writer
    // older than 40 ms, index table larger than the frame; track channels refused past the frame end; sizes in bytes
    uint64_t inj_src = 0, sk_layout = 0, sk_lag = 0, sk_table = 0, clipped = 0, frame_bytes = 0, tab_bytes = 0;
    // layout A = the writer table's (dir+8); b_jobs = the player's jobs on another layout, left to GTA (review S1)
    uintptr_t layout_a = 0;
    uint64_t b_jobs = 0;
    const char* bad_field = nullptr;  // the first bad field seen (sticky), with its value
    uintptr_t bad_value = 0;
    double dt_min_us = -1, dt_max_us = -1;  // cloth job time minus the player's last writer call (-1 = none)
    const char* fault = nullptr;
    // replay cloth dt: the player's job dt as the game set it (rec+0x48) this interval (-1 = none), the
    // latest one seen live and frozen (0 = none yet), the freeze's time scale; the jobs fed the unscaled dt and its
    // range; refused = job dt / scale past the game's 1/15 clip (the frame was timed before the freeze), the first one
    // (sticky, 0 = none)
    float time_scale = 1.0f, job_dt_min = -1.0f, job_dt_max = -1.0f, live_dt = 0.0f, frozen_dt = 0.0f;
    float fed_dt_min = -1.0f, fed_dt_max = -1.0f, refused_job = 0.0f, refused_scale = 0.0f;
    uint64_t fed = 0, refused = 0;
};
void sim_stats(SimStats& o);  // counters reset
// Replay cloth dt: the time scale the replay freeze (world_freeze.cpp) holds the world at, 1.0 = no freeze.
// Set by the freeze on engage and on every release; read by the cloth job detour (any thread, no natives).
void sim_time_scale(float s) noexcept;
// The cloth job detour is installed, switched on (garm_sim_hook, riding) and not switched off after faults: only then
// does the replay's cloth dt correction run.
bool sim_running() noexcept;
// 2026-12-09 lean: our cost in the two hooks since the last call (player calls only): pose writer detour (pre + post)
// and the cloth job detour (match + feed, every job)
struct LeanPerf {
    uint64_t writer_n = 0, cloth_n = 0;
    double writer_avg_us = 0, writer_max_us = 0, cloth_avg_us = 0, cloth_max_us = 0;
    // result 17: the cloth hook per path: 0 other peds' jobs, 1 player layout A, 2 player layout B, 3 player other
    uint64_t path_n[4] = {};
    double path_avg_us[4] = {}, path_max_us[4] = {};
};
void lean_perf(LeanPerf& o);
// the player's anim output frame (as the pose hook last saw it) and global bone one's rotation / translation track
// addresses in it (index table: 12 bytes per bone, u16 float offsets). Any thread.
bool frame_track(int bone, uintptr_t& rot, uintptr_t& trans, uintptr_t& src) noexcept;

}  // namespace skel
