// vise-skate: cars and peds as solid bodies. See world_dynamic.hpp and code/brain/world/skate/PORT.md section 12.
//
// Natives and evidence (2026-12-08; [vise-doc] = code/VISE/docs natives-verified / re-shards rows, [static] = the
// game's decompiled scripts, [game] = seen working in our own plugins):
//   GET_PED_NEARBY_VEHICLES 0x05DEF27D30079634: h ped, ptr out -> ; GET_PED_NEARBY_PEDS 0x8173B594DC070A03: h ped,
//     ptr out, i32 ignoreType (-1) -> . Both write a GC-managed script array pointer into *out: header q[2] = count,
//     16-byte handles from +0x28 [vise-doc: re-deep "allocate RAGE 9 GC-managed script arrays ... store the pointer
//     into *(scrArray**)outArg"; vise-menu scarlett_runtime.cpp scan_managed_entity_array; scripts iterate
//     `local.Length` / `foreach`]. Read here with SEH-guarded copies.
//   GET_ENTITY_COORDS 0x6C660BB25792A0F9 (h, b -> v3), GET_ENTITY_HEADING 0x91D0AAF83DCF226A (h -> f32 radians),
//     DOES_ENTITY_EXIST, IS_PED_IN_ANY_VEHICLE (h,b,b,b), IS_PED_DEAD_OR_DYING (h,b): PORT.md section 3.
//   GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS 0x4F1ED7B7E7660CD7: h, v3 -> v3 [game: board.cpp deck-up readback err 0.0
//     deg]. Axes = offset(unit) - offset(0): model-to-world columns with scale (GET_ENTITY_MATRIX is not in 1.0.2.1's
//     native table).
//   GET_ENTITY_MODEL 0x6DEF2C9A2589560C: h -> u64 model key [game: skeleton probe].
//   GET_MODEL_DIMENSIONS 0x2FAB58182347222A: u64 model, ptr min, ptr max -> [vise-doc: "u64,u64,u64", p0 a full
//     64-bit key]. Outs 16-byte aligned (vmovaps safety, as the other vector outs).
//   GET_ENTITY_VELOCITY 0x27306B56B7FA2D4E: h, i32 -1 (root) -> v3 [vise-doc: "MUST pass -1 for root velocity"].
//   GET_ENTITY_ROTATION_VELOCITY 0x9749C5EA51F1FB46: h -> v3 [vise-doc, model-listed; units/space unverified: sent
//     only with dyn_angular=1, logged raw].
//   GET_ENTITY_BONE_INDEX_BY_NAME 0x3893EDB145357016: h, i32 joaat(bone name) -> i32 [vise-doc "h,i32->i32";
//     static: scripts pass hashes, e.g. 0xD418625E = joaat("chassis") on vehicles]. bumper_r = 0x8D48FD33 (not
//     used by the scripts: existence unverified).
//   GET_WORLD_POSITION_OF_ENTITY_BONE 0xCB97E35A7D305AF1: h, i32 index -> v3 [game: skeleton probe].
//   2026-12-09 dynbounds (ped parts, ped_shapes_core.hpp): GET_PED_BONE_INDEX 0x41A551CEC0BD72F7 (h, i32 id16 -> i32
//     index) and GET_PED_BONE_COORDS 0xBF1794B1E83F8039 (h, i32 id16, v3 offset -> v3) [game: board.cpp hand bone and
//     the skeleton probe on the player; NPCs: first use here]. sv_set_ped_parts (SK8V ABI 8, SvPedPart 108 bytes):
//     optional export, looked up next to sv_set_dynamic_bodies.

#include "world_dynamic.hpp"

#include "reactions.hpp"  // 2026-12-09 reactions: hits / impulses -> ped ragdoll, car pushes
#include "entity_bounds.hpp"  // 2026-12-09 entity bounds: exact templates, props, entity rails
#include "ramps.hpp"          // 2026-12-09 forge: placed pieces are static triangles already (skip them here)
#include "world_rails.hpp"    // 2026-12-09 entity bounds: rails::set_entity_rails
#include "object_rails.hpp"   // 2026-12-09 rail-editor: user rails may replace a model's auto lips
#include "ped_shapes_core.hpp"  // 2026-12-09 dynbounds: ped body parts (capsules / rounded boxes) for sv_set_ped_parts
#include "mover_core.hpp"       // 2026-12-10 (user): mover / fixed tiers, pose deltas, derived turn speed
#include "bridge_sites_core.hpp"  // 2026-12-14 (owner): bridges as world collision with a cached pose
#include "board.hpp"            // 2026-12-11 live prop shapes: board::game_image (build-checked image base)
#include "stats.hpp"            // 2026-12-11 live stats
#include "prop_gate.hpp"        // 2026-12-11 bnd_props_all: load gate (near ring + velocity cone)

#include <skatev_runtime.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace dynamic {
namespace {

namespace nh {
constexpr uint64_t GET_PED_NEARBY_VEHICLES = 0x05DEF27D30079634ull;
constexpr uint64_t GET_PED_NEARBY_PEDS = 0x8173B594DC070A03ull;
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;
constexpr uint64_t GET_ENTITY_HEADING = 0x91D0AAF83DCF226Aull;
constexpr uint64_t GET_OFFSET_IN_WORLD = 0x4F1ED7B7E7660CD7ull;
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;
constexpr uint64_t GET_MODEL_DIMENSIONS = 0x2FAB58182347222Aull;
constexpr uint64_t GET_ENTITY_VELOCITY = 0x27306B56B7FA2D4Eull;
constexpr uint64_t GET_ENTITY_ROTATION_VELOCITY = 0x9749C5EA51F1FB46ull;
constexpr uint64_t GET_ENTITY_BONE_INDEX_BY_NAME = 0x3893EDB145357016ull;
constexpr uint64_t GET_WORLD_POSITION_OF_ENTITY_BONE = 0xCB97E35A7D305AF1ull;
// 2026-12-11 hinge movers: h, i32 bone index -> v3 world rotation (order 2, radians) [game: Luau drawbridge probe run 3]
constexpr uint64_t GET_WORLD_ROTATION_OF_ENTITY_BONE = 0x8D09B8C0C54C5889ull;
constexpr uint64_t IS_PED_IN_ANY_VEHICLE = 0xE2DA35F466854298ull;
constexpr uint64_t IS_PED_DEAD_OR_DYING = 0x7736AFC7CCE82124ull;
constexpr uint64_t GET_PED_BONE_INDEX = 0x41A551CEC0BD72F7ull;   // 2026-12-09 dynbounds
constexpr uint64_t GET_PED_BONE_COORDS = 0xBF1794B1E83F8039ull;  // 2026-12-09 dynbounds
// 2026-12-09 keep cars: nearby cars held as mission entities (the game's cleanup never removes those)
constexpr uint64_t SET_ENTITY_AS_MISSION_ENTITY = 0xF7D1A79123E63D77ull;      // h, b, b [vise-doc]
constexpr uint64_t IS_ENTITY_A_MISSION_ENTITY = 0xB24B442EEC7E6F09ull;        // h -> b (reactions.cpp)
// 2026-12-11 bnd_props_all exclusions (natives.1.0.2.1.json; the story scripts call both with one entity, return bool)
constexpr uint64_t IS_ENTITY_ATTACHED = 0x40A63F48119529C5ull;              // h -> b
constexpr uint64_t GET_ENTITY_COLLISION_DISABLED = 0xF0BA562555D0522Cull;   // h -> b
constexpr uint64_t SET_VEHICLE_AS_NO_LONGER_NEEDED = 0xBE729DC69D64058Bull;   // ptr to 16-aligned handle [verified doc]
constexpr uint64_t SET_PED_AS_NO_LONGER_NEEDED = 0xC9AB631CDA6A22BDull;       // ptr to handle [guess: next to the vehicle one]
// 2026-12-09 dynobj: knocking props over (hashes from profiles/natives.1.0.2.1.json; layouts [static] story scripts:
// SET_ENTITY_DYNAMIC(h, 1), PHYSICS.ACTIVATE_PHYSICS(h), HAS_OBJECT_BEEN_BROKEN(h, 1); APPLY_FORCE_TO_ENTITY as
// reactions.cpp [game: cars pushed]). First use on map props here: read back (position / velocity) and logged.
constexpr uint64_t SET_ENTITY_DYNAMIC = 0x09931CBB0403BB8Cull;
constexpr uint64_t ACTIVATE_PHYSICS = 0x0F1DF8CF8EFCEE52ull;
constexpr uint64_t APPLY_FORCE_TO_ENTITY = 0xCCC0F63B0EA170A2ull;
constexpr uint64_t HAS_OBJECT_BEEN_BROKEN = 0xB633BC1D754048F3ull;
}  // namespace nh

constexpr int32_t kBumperR = static_cast<int32_t>(0x8D48FD33u);  // joaat("bumper_r")
constexpr uint32_t kKindVehicle = 0, kKindPed = 1;                // SK8V tag kinds (bits 28..30)
constexpr uint32_t kKindObject = 2;  // 2026-12-09 entity bounds: props from the object scan (runtime kind 2 = object)

struct alignas(16) Out16 {
    float v[4];
};

struct Cfg {
    bool on = true;
    float radius = 40.0f;
    int max_bodies = 32;
    int scan_ms = 250;
    float ped_half = 0.3f;
    bool angular = false;
    bool skitch = true;
    float vanish_near = 10.0f;
    // 0.6.0 (2026-12-08): fast list refresh near movement, lookahead, widening
    int scan_fast_ms = 100;      // list re-read interval while the skater or a nearby car moves fast
    float fast_speed = 4.0f;     // m/s: "fast"
    float lookahead_s = 0.06f;   // bodies are sent where they will be this far ahead (runtime latency)
    float widen_s = 0.05f;       // box grown along its motion by speed * this (each end), capped
    float widen_max = 1.0f;
    // 2026-12-09 dynbounds: peds as body parts (sv_set_ped_parts) instead of boxes
    bool ped_parts = true;        // dyn_ped_parts
    int ped_bones_max = 8;        // dyn_ped_bones_max: nearest peds posed from their bones each tick
    float ped_bones_radius = 15;  // dyn_ped_bones_radius (m)
    float ped_radius = 0.25f;     // dyn_ped_radius: the column capsule of the other peds
    float ped_part_scale = 1.0f;  // dyn_ped_part_scale: body part radii / half widths times this
    float ped_mass = 75.0f;       // dyn_ped_mass (kg), split over the parts
    bool ped_box_too = false;     // dyn_ped_box_too: also send the solid box (2026-12-09: parts alone do not stop the skater)
    // 2026-12-09 keep cars: cars within keep_radius are claimed as mission entities, released past 2x keep_radius
    bool keep_cars = true;      // dyn_keep_cars
    bool log_verbose = false;   // log_verbose (2026-12-10 review S10): the "1 s" blocks
    bool keep_peds = true;      // dyn_keep_peds (2026-12-09: NPCs vanished too)
    float keep_radius = 15.0f;  // dyn_keep_cars_radius (m)
    // 2026-12-09 dynobj: stable prop identity + knock-over (notes/2026-12-09-dynamic-objects.md)
    int obj_miss_scans = 3;        // dyn_obj_miss_scans: full scans in a row without the object before it is dropped
    float obj_match_m = 0.75f;     // dyn_obj_match_m: a scanned object within this of a tracked one (same model) is it
    float obj_keep_margin = 5.0f;  // dyn_obj_keep_margin: dropped past bnd_props_radius + this
    bool knock = true;             // dyn_obj_knock
    float knock_speed = 5.0f;      // dyn_obj_knock_speed: skater m/s (horizontal) from which a hit knocks the prop over
    float knock_gain = 1.0f;       // dyn_obj_knock_gain: prop velocity change = skater speed x this (direction of travel)
    float knock_lift = 1.5f;       // dyn_obj_knock_lift: m/s upward added
    float knock_max_dv = 12.0f;    // dyn_obj_knock_max_dv: cap (m/s)
    int knock_ghost_ms = 700;      // dyn_obj_knock_ghost_ms: no collision this long after a knock (the skater rides through)
    int follow_ms = 4000;          // dyn_obj_follow_ms: follow scans this long after a knock (collision follows the prop)
    int follow_scan_ms = 100;      // dyn_obj_follow_scan_ms
    int tri_budget_props = 6000;   // 2026-12-09 dynobj2: bnd_tri_budget_props (props' own template triangle budget)
    float drop_moved = 15.0f;      // dyn_obj_drop_moved: a prop this far from where it stood loses its collision (0 never)
    // 2026-12-10 (user): tiered pose reads (movers fast while moving, fixed read once), knock guard
    int mover_ms = 100;            // dyn_mover_ms: mover re-read while it moved in the last dyn_mover_idle_ms
    int mover_idle_ms = 3000;      // dyn_mover_idle_ms
    int mover_max_per_tick = 8;    // dyn_mover_max_per_tick: mover re-finds per tick
    int tri_budget_movers = 64000; // bnd_tri_budget_movers: movers' own template triangle budget
    int mover_static_ms = 3000;    // 2026-12-11 dyn_mover_static_ms: a mover still this long goes static (0 never)
    float knock_max_m = 4.0f;      // react_knock_max_m: never knock a model whose longest side is over this
};

struct Track {
    uint32_t id = 0;
    uint32_t kind = 0;
    vise::NativeHandle h{};
    uint64_t model = 0;
    int32_t bone = -2;  // -2 not asked yet, -1 none
    vise::Vec3 pos{};
    float dist = 1e9f;
    ULONGLONG listed = 0, last_hit = 0, last_hit_log = 0, near_since = 0;
    ULONGLONG first_listed = 0, last_sent = 0;  // 0.6.0
    uint32_t sent = 0;                          // 0.6.0: times this entity was in a sv_set_dynamic_bodies call
    float speed = 0;                            // 0.6.0: last |velocity|
    uint32_t hits = 0;
    // 2026-12-09 entity bounds
    bool exact = false;           // sent with its exact template this tick
    ULONGLONG still_since = 0;    // speed below bnd_rails_still_speed since (0 = moving)
    float ax[3][3] = {};          // model axes with scale (right, forward, up) and origin of the last make_body
    vise::Vec3 origin{};
    bool axes_ok = false;
    vise::Vec3 vel{};  // 2026-12-09 vehicle-ragdoll: last GET_ENTITY_VELOCITY (for the bail's vehicle-contact test)
    uint8_t ped_shape = 0;  // 2026-12-09 dynbounds: last send 0 box, 1 body parts, 2 column
    int ped_reject = 0;     // 2026-12-09 dynbounds: last pedshape::Reject of its bones
    uint8_t keep = 0;       // 2026-12-09 keep cars: 0 not asked, 1 claimed by us, 2 already a mission entity (left alone)
    // 2026-12-09 dynobj: props keyed by identity (map key {0, kObjKey | seq}), handle refreshed by scans
    bool obj = false;
    std::pair<uint64_t, uint64_t> key{};  // 2026-12-09 dynobj2: its map key (sent_keys must name it, not the handle)
    bool live = false;            // the handle resolves this tick (fresh from a scan, or DOES_ENTITY_EXIST + model)
    bool stale = false;           // the handle stopped resolving: no natives on it until a scan refreshes it
    ULONGLONG scanned = 0;        // tick time of the scan that gave the current handle
    uint8_t miss = 0;             // full scans in a row that should have seen it
    bool marked = false;          // a user-marked model
    vise::Vec3 spawn{};           // where it stood when first seen
    SvDynamicBody body{};         // last body built from a live pose (re-sent while the handle is stale)
    bool have_body = false;
    bool present = false;         // in the last send
    ULONGLONG sent_tick = 0;      // `now` of the last send it was in
    const char* why_absent = "";  // reason of the last absent tick
    uint32_t ticks_present = 0, ticks_absent = 0, drops = 0, returns = 0;
    ULONGLONG next_drop_log = 0;
    // knock-over
    ULONGLONG knocked = 0, ghost_until = 0, follow_until = 0, next_follow = 0, knock_cool = 0;
    uint8_t knock_stage = 0;      // 1: readback due, 2: read back
    uint8_t follow_miss = 0;
    vise::Vec3 knock_pos{};
    bool fallen = false;          // collision dropped for good (broken / lost / far from spawn)
    const char* fallen_why = "";
    // 2026-12-10 (user): pose tier (mover_core.hpp), mover motion (reference pose, derived velocity, move log)
    uint8_t tier = mover::kProp;
    ULONGLONG next_pose = 0, moved_at = 0, ref_t = 0, move_start = 0, next_move_log = 0;
    mover::Pose ref, start;
    bool have_ref = false, moving = false;
    float vlin[3] = {}, vang[3] = {};
    // 2026-12-11 (user): hinge-following movers: hinge bone (-1 none yet; bones scanned at most once a second), its
    // angle from the entity (deg), tip bone (farthest, > 5 m) local to the hinge frame and its read-back drift (m)
    int8_t hinge = -1, tip = -1;
    ULONGLONG next_bone_scan = 0;
    float hinge_deg = 0, tip_local[3] = {}, tip_drift = 0;
    // 2026-12-11 (user): own shape key of a damaged fragment (0: the model's), last logged parts word
    uint32_t inst_key = 0, inst_parts = 0;
    bool budget_warned = false;  // 2026-12-11: a mover sent as its box over bnd_tri_budget_movers (WARN once)
    // 2026-12-11 (user, bridge-static): in the static host world since promoted_at, at the pose (sax, sorg) of then
    bool promoted = false;
    const char* static_no = nullptr;  // why it stays dynamic, last logged
    ULONGLONG promoted_at = 0;
    uint32_t static_gen = 0;  // the host push that first carried this promotion's static copy (0: not sent yet)
    float sax[3][3] = {};
    vise::Vec3 sorg{};
    bool extra = false;          // 2026-12-11 bnd_props_all: loaded by the gate only (dropped when it leaves it)
    bool ledgered = false;       // 2026-12-11: counted once in the unknown-shape ledger
    int site = -1;               // 2026-12-14 bridge sites: index in State::sites (-1: not a site)
};

struct Dims {
    bool ok = false;
    float lo[3] = {}, hi[3] = {};
};

struct Sec {
    uint32_t scans = 0, listed_veh = 0, listed_ped = 0, list_fail = 0;
    uint32_t sends = 0, accepted_calls = 0, rejected_calls = 0, bodies_sum = 0, bodies_max = 0, veh_sum = 0,
             ped_sum = 0;
    uint32_t skipped_in_vehicle = 0, skipped_dead = 0, skipped_bad = 0;
    uint32_t hit_records = 0, impulses = 0, vanished = 0, dropped = 0;
    uint32_t fast_scans = 0, first_sent = 0, first_delay_ms_max = 0;  // 0.6.0
    uint32_t exact_sum = 0, exact_tris_sum = 0, over_budget = 0, objects_listed = 0, obj_sum = 0;  // 2026-12-09 entity bounds
    // 2026-12-09 dynbounds: peds sent as body parts / columns / boxes (summed per tick), bone sets refused by reason,
    // models without the bones, parts summed, sv_set_ped_parts calls accepted / rejected, bone read time
    uint32_t ped_body_sum = 0, ped_col_sum = 0, ped_box_sum = 0, bone_rejects[5] = {}, no_bones = 0, parts_sum = 0,
             parts_calls = 0, parts_rejected = 0;
    double bones_us_sum = 0, bones_us_max = 0;
    double us_sum = 0, us_max = 0;
    uint32_t ticks = 0;
    // 2026-12-09 dynobj: prop identity / presence (the flicker proof) and knocks
    uint32_t o_scans = 0, o_scan_fail = 0, o_found = 0, o_by_handle = 0, o_by_place = 0, o_new = 0, o_capped = 0;
    uint32_t o_missed = 0, o_drop_miss = 0, o_drop_range = 0, o_stale_ticks = 0, o_live_ticks = 0, o_reused = 0;
    uint32_t o_sent_sum = 0, o_p2a = 0, o_a2p = 0, o_follow_scans = 0, o_knocks = 0, o_slow = 0, o_knock_fail = 0;
    uint32_t o_fallen = 0;
    uint32_t o_evicted = 0, o_over_budget = 0;  // 2026-12-09 dynobj2
    uint32_t m_reads = 0, m_lost = 0, f_reused = 0, k_guarded = 0;  // 2026-12-10 (user): movers / fixed / knock guard
    // 2026-12-14: full scans at the native's 256 cap (last where), bridge site scans and what they found
    uint32_t o_scan_capped = 0, site_scans = 0, site_found = 0;
    vise::Vec3 capped_at{NAN, NAN, NAN};
    // 2026-12-11 bnd_props_all: candidates scanned, refused by the cover filter, loaded / dropped by the gate, bodies
    // and triangles sent (summed per tick), scan_props time
    uint32_t pa_seen = 0, pa_refused = 0, pa_new = 0, pa_dropped = 0, pa_sent_sum = 0, pa_tris_sum = 0, pa_excluded = 0;
    double pa_scan_us = 0;
};

// 2026-12-09 vehicle-ragdoll: vehicle-contact ring size (a hit + an impulse per tick on a roof fills ~2 s)
constexpr uint32_t kVehRing = 256;

using SetBodiesFn = SvSetDynamicBodiesFn;
using GetHitsFn = SvGetDynamicHitsFn;
using GetImpulsesFn = SvGetDynamicImpulsesFn;
using SetPartsFn = SvSetPedPartsFn;  // 2026-12-09 dynbounds

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    std::atomic<bool> toggle{true};
    HMODULE bound = nullptr;
    SetBodiesFn set_bodies = nullptr;
    SvNotePropEntityFn note_prop = nullptr;  // 2026-12-11 live prop shapes (null: mode off or an older runtime)
    SvNotePropInstanceFn note_inst = nullptr;  // 2026-12-11 damaged fragments' own shapes (null: older runtime)
    bool props_shadow = false;               // 2026-12-11: live_prop_shapes=shadow (unlisted-mover log)
    bool props_off = false;                  // 2026-12-11: ResolveEntity failed its checks / faulted, or runtime off
    int notes_left = 0;                      // 2026-12-11: notes per object scan
    std::unordered_map<uint64_t, int32_t> mem;  // 2026-12-11: per model 0 retry, -1 settled, n > 0 memory tris in use
    SvPropShapeVerdictFn verdict = nullptr;  // 2026-12-11 bridge-static: memory vs file per model (null: older runtime)
    // 2026-12-11 bridge-static: promoted set of the last push the runtime took, next "movers" push retry, and the
    // installed area's host generation (null: older runtime or faulted, movers stay dynamic)
    uint64_t sent_sig = 0;
    ULONGLONG static_ask_at = 0;
    SvInstalledHostGenerationFn installed_gen = nullptr;
    // 2026-12-11 (user, shadow only): models outside dyn_mover_patterns seen moving: track id, where it stood, returned
    struct Unlisted {
        uint32_t id;
        vise::Vec3 spawn;
        bool returned;
    };
    std::unordered_map<uint64_t, Unlisted> unlisted;
    GetHitsFn get_hits = nullptr;
    GetImpulsesFn get_impulses = nullptr;
    std::map<std::pair<uint64_t, uint64_t>, Track> tracks;
    std::unordered_map<uint32_t, std::pair<uint64_t, uint64_t>> by_id;
    std::unordered_map<uint64_t, Dims> dims;
    uint32_t next_id = 1;
    ULONGLONG next_scan = 0, next_log = 0;
    bool sent_nonzero = false;
    bool was_active = false;
    Sec sec;
    uint64_t total_sends = 0, total_hits = 0, total_impulses = 0, total_vanished = 0;
    uint32_t last_sent = 0, last_ret = 0;
    LARGE_INTEGER freq{};
    std::vector<SvDynamicBody> bodies;
    // 2026-12-09 entity bounds
    std::vector<std::pair<uint64_t, uint64_t>> sent_keys;  // track key per entry of `bodies`
    ULONGLONG next_obj_scan = 0, next_rails = 0;
    // 2026-12-14 (owner) bridge sites: bridges.tsv + bridge_poses.tsv (bounds cache), on radius = wcache_radius
    std::vector<bsite::Site> sites;
    float site_on = 96.0f;
    uint64_t rails_hash = 0;
    bool rails_sent = false;
    size_t rails_count = 0;
    // 2026-12-09 vehicle-ragdoll: vehicle contacts ring (bail handoff), skater velocity this / previous tick
    VehContact veh_ring[kVehRing] = {};
    uint32_t veh_next = 0, veh_count = 0;
    SvVec3 sk_vel{NAN, NAN, NAN}, sk_vel_prev{NAN, NAN, NAN};
    // 2026-12-11 bnd_props_all: per model archetype type flags (once an instance answered), models logged at first
    // load, unknown-shape ledger (plugins\skate\unknown-shapes.tsv, one row per model, rewritten every 30 s if changed)
    std::unordered_map<uint64_t, uint32_t> pa_flags;
    std::unordered_set<uint64_t> pa_logged;
    struct Unknown {
        std::string name, first;
        float pos[3] = {}, dims[3] = {};
        bool inst = false;
        uint32_t flags = 0, count = 0;
    };
    std::map<uint64_t, Unknown> ledger;
    std::wstring ledger_path;
    bool ledger_dirty = false;
    ULONGLONG ledger_next = 0;
    // 2026-12-09 dynbounds: ped parts
    SetPartsFn set_parts = nullptr;
    std::atomic<bool> parts_toggle{true};
    std::vector<SvPedPart> parts;                 // sent last (also drawn by ped_part_lines)
    bool parts_nonzero = false;
    bool parts_off = false;                       // switched off for the session (runtime refused 3 calls in a row)
    int parts_rejects_row = 0;
    uint32_t parts_last_sent = 0, parts_last_ret = 0;
    uint64_t parts_total_calls = 0;
    std::unordered_map<uint64_t, bool> bones_ok;  // ped model -> every body bone key resolves (GET_PED_BONE_INDEX)
    // 2026-12-09 dynobj
    uint64_t obj_seq = 0;
    uint64_t total_p2a = 0, total_a2p = 0, total_knocks = 0;
};
constexpr uint64_t kObjKey = 0x0B1E000000000000ull;  // 2026-12-09 dynobj: map key hi of identity-keyed props (lo = 0)

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[900];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    vise::Host(s.host).log(lvl, std::string("[skate] dynamic: ") + buf);
}
#define DLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define DLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

std::wstring wide(const char* s) {
    std::wstring w;
    for (; *s; ++s) w.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*s)));
    return w;
}
double ini_num(const std::wstring& path, const char* key, double def) {
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"skate", wide(key).c_str(), L"", buf, 64, path.c_str());
    if (!buf[0]) return def;
    wchar_t* end = nullptr;
    const double v = std::wcstod(buf, &end);
    return end == buf ? def : v;
}

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            DLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        }
        return false;
    }
    return true;
}

bool ent_bool(uint64_t hash, const vise::NativeHandle& h, const char* what) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(hash, c, what) && c.return_bool(0);
}

// 2026-12-09 keep cars. Parked cars the skater touched kept vanishing (vise.log 12:19 / 12:24: 6-9 per session, 15-90
// ms after contact, mostly with no push from us; the placement warp flag only made it rarer). Whatever game system
// removes them (population / unstick cleanup), it never removes mission entities: a car near the skater is claimed
// with SET_ENTITY_AS_MISSION_ENTITY(car, 1, 1) and handed back with SET_VEHICLE_AS_NO_LONGER_NEEDED once far. Cars
// that already are mission entities (story scripts) are left alone. NOT run in game.
struct KeepStats {
    uint32_t claimed = 0, claim_failed = 0, released = 0, foreign = 0, held = 0;
    uint64_t total_claimed = 0, total_released = 0;
} g_keep;

uint32_t held_now() {
    uint32_t n = 0;
    for (const auto& kv : S().tracks) n += kv.second.keep == 1;
    return n;
}

void keep_release(Track& t) {
    if (t.keep != 1) return;
    t.keep = 0;
    alignas(16) vise::NativeHandle a = t.h;  // the native reads (and may zero) the handle at the pointer
    vise::NativeCall c;
    c.push_u64(reinterpret_cast<uint64_t>(&a));
    if (t.kind == kKindPed) nat(nh::SET_PED_AS_NO_LONGER_NEEDED, c, "SET_PED_AS_NO_LONGER_NEEDED");
    else nat(nh::SET_VEHICLE_AS_NO_LONGER_NEEDED, c, "SET_VEHICLE_AS_NO_LONGER_NEEDED");
    ++g_keep.released;
    ++g_keep.total_released;
}

void keep_claim(Track& t) {
    if (ent_bool(nh::IS_ENTITY_A_MISSION_ENTITY, t.h, "IS_ENTITY_A_MISSION_ENTITY")) {
        t.keep = 2;
        ++g_keep.foreign;
        return;
    }
    vise::NativeCall c;
    c.push_handle(t.h);
    c.push_bool(true);
    c.push_bool(true);
    nat(nh::SET_ENTITY_AS_MISSION_ENTITY, c, "SET_ENTITY_AS_MISSION_ENTITY");
    if (ent_bool(nh::IS_ENTITY_A_MISSION_ENTITY, t.h, "IS_ENTITY_A_MISSION_ENTITY")) {  // rule 10: read it back
        t.keep = 1;
        ++g_keep.claimed;
        ++g_keep.total_claimed;
    } else {
        t.keep = 2;  // do not retry every tick
        ++g_keep.claim_failed;
    }
}

vise::Vec3 ent_v3(uint64_t hash, const vise::NativeHandle& h, const char* what) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(hash, c, what) ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}

vise::Vec3 coords(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_bool(false);
    return nat(nh::GET_ENTITY_COORDS, c, "GET_ENTITY_COORDS") ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}

vise::Vec3 offset(const vise::NativeHandle& h, vise::Vec3 o) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_vec3(o);
    return nat(nh::GET_OFFSET_IN_WORLD, c, "GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS") ? c.return_vec3(0)
                                                                                    : vise::Vec3{NAN, NAN, NAN};
}

bool finite3(const vise::Vec3& v) { return std::isfinite(v.x + v.y + v.z); }

// SEH-guarded copy (the managed array lives in a script heap; never trust it).
bool safe_copy(void* dst, uintptr_t src, size_t n) noexcept {
    __try {
        std::memcpy(dst, reinterpret_cast<const void*>(src), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Reads the managed array whose pointer the native stored in buf[0]. Returns false when the header is unreadable.
bool read_array(const uint64_t* buf, std::vector<vise::NativeHandle>& out, size_t cap) {
    const uintptr_t arr = static_cast<uintptr_t>(buf[0]);
    if (arr < 0x10000u) return false;
    uint64_t header[5] = {};
    if (!safe_copy(header, arr, sizeof(header))) return false;
    const uint64_t count = header[2];
    if (count > 512u) return false;
    for (uint64_t i = 0; i < count && out.size() < cap; ++i) {
        uint64_t pair[2] = {};
        if (!safe_copy(pair, arr + 0x28u + static_cast<uintptr_t>(i) * 16u, sizeof(pair))) return false;
        const vise::NativeHandle h{pair[0], pair[1]};
        if (h.valid()) out.push_back(h);
    }
    return true;
}

template <class F>
bool guarded(F& f) noexcept {
    __try {
        f();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void bind(HMODULE mod) {
    State& s = S();
    if (s.bound == mod) return;
    s.bound = mod;
    s.set_bodies = mod ? reinterpret_cast<SetBodiesFn>(GetProcAddress(mod, "sv_set_dynamic_bodies")) : nullptr;
    s.get_hits = mod ? reinterpret_cast<GetHitsFn>(GetProcAddress(mod, "sv_get_dynamic_hits")) : nullptr;
    s.get_impulses = mod ? reinterpret_cast<GetImpulsesFn>(GetProcAddress(mod, "sv_get_dynamic_impulses")) : nullptr;
    s.set_parts = mod ? reinterpret_cast<SetPartsFn>(GetProcAddress(mod, "sv_set_ped_parts")) : nullptr;  // dynbounds
    {  // 2026-12-11 live prop shapes: only with live_prop_shapes=shadow|on (plugin_entry sets the variable)
        wchar_t m[8] = {};
        const bool want = GetEnvironmentVariableW(L"SKATEV_LIVE_PROP_SHAPES", m, 8) > 0;
        s.props_shadow = want && !wcscmp(m, L"shadow");
        s.note_prop = mod && want ? reinterpret_cast<SvNotePropEntityFn>(GetProcAddress(mod, "sv_note_prop_entity")) : nullptr;
        s.note_inst = mod && want ? reinterpret_cast<SvNotePropInstanceFn>(GetProcAddress(mod, "sv_note_prop_instance")) : nullptr;
        s.verdict = mod && want ? reinterpret_cast<SvPropShapeVerdictFn>(GetProcAddress(mod, "sv_prop_shape_verdict")) : nullptr;
        if (mod && want) DLOGI("live prop shapes (%ls): sv_note_prop_entity %s, sv_note_prop_instance %s, "
                               "sv_prop_shape_verdict %s", m, s.note_prop ? "yes" : "NO (file shapes only)",
                               s.note_inst ? "yes" : "NO", s.verdict ? "yes" : "NO (movers with a memory shape stay dynamic)");
    }
    s.installed_gen = mod ? reinterpret_cast<SvInstalledHostGenerationFn>(GetProcAddress(mod, "sv_installed_host_generation")) : nullptr;
    if (mod)
        DLOGI("runtime exports: sv_set_dynamic_bodies %s, sv_get_dynamic_hits %s, sv_get_dynamic_impulses %s, "
              "sv_set_ped_parts %s, sv_installed_host_generation %s",
              s.set_bodies ? "yes" : "NO", s.get_hits ? "yes" : "NO", s.get_impulses ? "yes" : "NO",
              s.set_parts ? "yes" : "NO (peds stay boxes)",
              s.installed_gen ? "yes" : "NO (still movers stay dynamic)");
}

const char* kind_name(uint32_t k) { return k == kKindVehicle ? "vehicle" : k == kKindObject ? "object" : "ped"; }

void scan(const vise::NativeHandle& player, ULONGLONG now) {
    State& s = S();
    ++s.sec.scans;
    auto list = [&](uint64_t hash, bool peds, uint32_t kind) {
        alignas(16) uint64_t buf[8] = {};
        vise::NativeCall c;
        c.push_handle(player);
        c.push_u64(reinterpret_cast<uint64_t>(buf));
        if (peds) c.push_i32(-1);
        if (!nat(hash, c, peds ? "GET_PED_NEARBY_PEDS" : "GET_PED_NEARBY_VEHICLES")) return;
        std::vector<vise::NativeHandle> hs;
        if (!read_array(buf, hs, 128)) {
            ++s.sec.list_fail;
            return;
        }
        (peds ? s.sec.listed_ped : s.sec.listed_veh) += static_cast<uint32_t>(hs.size());
        for (const auto& h : hs) {
            if (h.lo == player.lo && h.hi == player.hi) continue;
            auto [it, fresh] = s.tracks.try_emplace({h.lo, h.hi});
            Track& t = it->second;
            if (fresh) {
                t.first_listed = now;
                t.id = s.next_id++ & 0x0FFFFFFFu;
                if (t.id == 0) t.id = s.next_id++ & 0x0FFFFFFFu;
                t.kind = kind;
                t.h = h;
                s.by_id[t.id] = {h.lo, h.hi};
            }
            t.listed = now;
        }
    };
    list(nh::GET_PED_NEARBY_VEHICLES, false, kKindVehicle);
    list(nh::GET_PED_NEARBY_PEDS, true, kKindPed);
}

const Dims& model_dims(uint64_t model) {
    State& s = S();
    auto [it, fresh] = s.dims.try_emplace(model);
    if (fresh) {
        Out16 lo{}, hi{};
        vise::NativeCall c;
        c.push_u64(model);
        c.push_u64(reinterpret_cast<uint64_t>(&lo));
        c.push_u64(reinterpret_cast<uint64_t>(&hi));
        Dims& d = it->second;
        if (nat(nh::GET_MODEL_DIMENSIONS, c, "GET_MODEL_DIMENSIONS")) {
            for (int k = 0; k < 3; ++k) d.lo[k] = lo.v[k], d.hi[k] = hi.v[k];
            d.ok = std::isfinite(d.lo[0] + d.lo[1] + d.lo[2] + d.hi[0] + d.hi[1] + d.hi[2]) && d.hi[0] > d.lo[0] &&
                   d.hi[1] > d.lo[1] && d.hi[2] > d.lo[2];
        }
        DLOGI("model %016llX dims: min (%.2f, %.2f, %.2f) max (%.2f, %.2f, %.2f) -> %s",
              static_cast<unsigned long long>(model), d.lo[0], d.lo[1], d.lo[2], d.hi[0], d.hi[1], d.hi[2],
              d.ok ? "ok" : "UNUSABLE (no body)");
    }
    return it->second;
}

SvQuat quat_from_axes(const float r[3], const float f[3], const float u[3]) {
    // Rotation matrix with columns right, forward, up (local x, y, z -> world).
    const float m00 = r[0], m01 = f[0], m02 = u[0], m10 = r[1], m11 = f[1], m12 = u[1], m20 = r[2], m21 = f[2],
                m22 = u[2];
    SvQuat q{};
    const float tr = m00 + m11 + m22;
    if (tr > 0) {
        const float k = std::sqrt(tr + 1.0f) * 2.0f;
        q.w = 0.25f * k, q.x = (m21 - m12) / k, q.y = (m02 - m20) / k, q.z = (m10 - m01) / k;
    } else if (m00 > m11 && m00 > m22) {
        const float k = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q.w = (m21 - m12) / k, q.x = 0.25f * k, q.y = (m01 + m10) / k, q.z = (m02 + m20) / k;
    } else if (m11 > m22) {
        const float k = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q.w = (m02 - m20) / k, q.x = (m01 + m10) / k, q.y = 0.25f * k, q.z = (m12 + m21) / k;
    } else {
        const float k = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q.w = (m10 - m01) / k, q.x = (m02 + m20) / k, q.y = (m12 + m21) / k, q.z = 0.25f * k;
    }
    return q;
}

// ---- 2026-12-11 (user): hinge-following movers (mover_core.hpp pick_hinge / hinge_pose) --------------------------
mover::BoneRead read_bone(const Track& t, int i, bool rotation = true) {
    mover::BoneRead r;
    vise::NativeCall c;
    c.push_handle(t.h);
    c.push_i32(i);
    const vise::Vec3 p = nat(nh::GET_WORLD_POSITION_OF_ENTITY_BONE, c, "GET_WORLD_POSITION_OF_ENTITY_BONE")
                             ? c.return_vec3(0)
                             : vise::Vec3{NAN, NAN, NAN};
    vise::Vec3 q{0, 0, 0};
    if (rotation) {
        vise::NativeCall d;
        d.push_handle(t.h);
        d.push_i32(i);
        q = nat(nh::GET_WORLD_ROTATION_OF_ENTITY_BONE, d, "GET_WORLD_ROTATION_OF_ENTITY_BONE") ? d.return_vec3(0)
                                                                                                : vise::Vec3{NAN, NAN, NAN};
    }
    r.ok = finite3(p) && finite3(q);
    r.p[0] = p.x, r.p[1] = p.y, r.p[2] = p.z;
    r.rot[0] = q.x, r.rot[1] = q.y, r.rot[2] = q.z;
    return r;
}

// A mover whose model has a bone at its origin turned away from the entity (the drawbridge leaf's hinge) is posed
// from that bone: r / f / u (the entity's axes, scale included) are replaced by the hinge's, so the template and box
// turn with the leaf and mover_read sees the turn as motion (fast reads, derived velocity). Bones 0..7 are scanned
// until a hinge is found (at most once a second), then the hinge and the tip (read-back) are read each pose read.
void mover_hinge(Track& t, float r[3], float f[3], float u[3]) {
    mover::Pose ent;
    for (int k = 0; k < 3; ++k) ent.ax[0][k] = r[k], ent.ax[1][k] = f[k], ent.ax[2][k] = u[k];
    ent.o[0] = t.pos.x, ent.o[1] = t.pos.y, ent.o[2] = t.pos.z;
    mover::BoneRead hb;
    float ang = 0;
    bool found = false;
    if (t.hinge < 0) {
        const ULONGLONG now = GetTickCount64();
        if (now < t.next_bone_scan) return;
        // 2026-12-11 bridge-static: a promoted leaf's first turn must bring it back at once (16 bone natives a scan)
        t.next_bone_scan = now + (t.promoted ? static_cast<ULONGLONG>(S().cfg.mover_ms) : 1000);
        mover::BoneRead b[8];
        for (int i = 0; i < 8; ++i) b[i] = read_bone(t, i);
        const int h = mover::pick_hinge(b, 8, ent, &ang);
        if (h < 0) return;
        t.hinge = static_cast<int8_t>(h), hb = b[h], found = true;
        t.tip = static_cast<int8_t>(mover::pick_tip(b, 8, hb.p));  // farthest sane bone (bone 4 on the drawbridge)
    } else {
        hb = read_bone(t, t.hinge);
        if (!hb.ok) return;  // the entity pose this read
        ang = mover::delta(ent, mover::pose_from_euler(hb.rot, hb.p), 0).angle_deg / 57.29578f;
    }
    const mover::Pose p = mover::hinge_pose(ent, hb.rot);
    for (int k = 0; k < 3; ++k) r[k] = p.ax[0][k], f[k] = p.ax[1][k], u[k] = p.ax[2][k];
    t.hinge_deg = ang * 57.29578f;
    if (t.tip >= 0) {  // read-back: the tip bone should stay put in the hinge frame (else the euler order is wrong)
        const mover::BoneRead tb = read_bone(t, t.tip, false);
        float l[3];
        mover::local_of(p, tb.p, l);  // in the hinge frame: stays put while the leaf turns if the pose is right
        if (found && !tb.ok) {
            t.tip = -1;
        } else if (found) {
            for (int i = 0; i < 3; ++i) t.tip_local[i] = l[i];
        } else if (tb.ok) {
            t.tip_drift = std::sqrt((l[0] - t.tip_local[0]) * (l[0] - t.tip_local[0]) +
                                    (l[1] - t.tip_local[1]) * (l[1] - t.tip_local[1]) +
                                    (l[2] - t.tip_local[2]) * (l[2] - t.tip_local[2]));
        }
    }
    if (found)
        DLOGI("mover #%u %s hinge bone %d at %.2f deg from the entity (rot %.3f, %.3f, %.3f rad); tip bone %d; "
              "the body turns with it (the model's shape: its own memory shape is already posed, own_shape)",
              t.id, ebounds::name_of(t.model), t.hinge, t.hinge_deg, hb.rot[0], hb.rot[1], hb.rot[2], t.tip);
}

// Fills one body. Returns false (and counts why) when the entity is skipped.
int mem_tris(uint64_t model);  // 2026-12-11 live prop shapes (below scan_props)

bool make_body(Track& t, SvDynamicBody& b) {
    State& s = S();
    if (t.kind == kKindPed) {
        vise::NativeCall c;
        c.push_handle(t.h);
        c.push_bool(false);
        c.push_bool(false);
        c.push_bool(true);
        if (nat(nh::IS_PED_IN_ANY_VEHICLE, c, "IS_PED_IN_ANY_VEHICLE") && c.return_bool(0)) {
            ++s.sec.skipped_in_vehicle;  // the vehicle's box covers them
            return false;
        }
        vise::NativeCall d;
        d.push_handle(t.h);
        d.push_bool(true);
        if (nat(nh::IS_PED_DEAD_OR_DYING, d, "IS_PED_DEAD_OR_DYING") && d.return_bool(0)) {
            ++s.sec.skipped_dead;  // lying down: an upright box would be wrong
            return false;
        }
    }
    if (!t.model) {
        vise::NativeCall c;
        c.push_handle(t.h);
        t.model = nat(nh::GET_ENTITY_MODEL, c, "GET_ENTITY_MODEL") ? c.return_u64(0) : 0;
        if (!t.model) return ++s.sec.skipped_bad, false;
    }
    const Dims& dm = model_dims(t.model);
    if (!dm.ok) return ++s.sec.skipped_bad, false;
    vise::Vec3 o = t.pos;
    // 0.6.0: velocity first, so the box can be sent where the body will be when the runtime steps.
    vise::NativeCall v;
    v.push_handle(t.h);
    v.push_i32(-1);
    vise::Vec3 lv = nat(nh::GET_ENTITY_VELOCITY, v, "GET_ENTITY_VELOCITY") ? v.return_vec3(0) : vise::Vec3{0, 0, 0};
    if (!finite3(lv)) lv = {0, 0, 0};
    t.speed = std::sqrt(lv.x * lv.x + lv.y * lv.y + lv.z * lv.z);
    t.vel = lv;  // 2026-12-09 vehicle-ragdoll
    const float la = s.cfg.lookahead_s;
    float r[3], f[3], u[3];
    if (t.kind == kKindVehicle || t.kind == kKindObject) {  // 2026-12-09 entity bounds: objects too (any rotation)
        const vise::Vec3 ox = offset(t.h, {1, 0, 0}), oy = offset(t.h, {0, 1, 0}), oz = offset(t.h, {0, 0, 1}),
                         o0 = offset(t.h, {0, 0, 0});
        if (!finite3(ox) || !finite3(oy) || !finite3(oz) || !finite3(o0)) return ++s.sec.skipped_bad, false;
        r[0] = ox.x - o0.x, r[1] = ox.y - o0.y, r[2] = ox.z - o0.z;
        f[0] = oy.x - o0.x, f[1] = oy.y - o0.y, f[2] = oy.z - o0.z;
        u[0] = oz.x - o0.x, u[1] = oz.y - o0.y, u[2] = oz.z - o0.z;
        if (t.kind == kKindObject && t.tier == mover::kMover) mover_hinge(t, r, f, u);  // 2026-12-11 (user)
    } else {
        vise::NativeCall c;
        c.push_handle(t.h);
        const float hd = nat(nh::GET_ENTITY_HEADING, c, "GET_ENTITY_HEADING") ? c.return_f32(0) : NAN;
        if (!std::isfinite(hd)) return ++s.sec.skipped_bad, false;
        // GTA heading (radians): forward = (-sin h, cos h, 0), right = (cos h, sin h, 0).
        r[0] = std::cos(hd), r[1] = std::sin(hd), r[2] = 0;
        f[0] = -std::sin(hd), f[1] = std::cos(hd), f[2] = 0;
        u[0] = 0, u[1] = 0, u[2] = 1;
    }
    auto len = [](const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
    const float sx = len(r), sy = len(f), sz = len(u);
    if (!(sx > 1e-4f && sy > 1e-4f && sz > 1e-4f && sx < 100.0f && sy < 100.0f && sz < 100.0f))
        return ++s.sec.skipped_bad, false;
    const float nr[3] = {r[0] / sx, r[1] / sx, r[2] / sx}, nf[3] = {f[0] / sy, f[1] / sy, f[2] / sy},
                nu[3] = {u[0] / sz, u[1] / sz, u[2] / sz};
    const float cx = (dm.lo[0] + dm.hi[0]) * 0.5f, cy = (dm.lo[1] + dm.hi[1]) * 0.5f, cz = (dm.lo[2] + dm.hi[2]) * 0.5f;
    b = {};
    b.size = sizeof(SvDynamicBody);
    b.model_hash = static_cast<uint32_t>(t.model);  // runtime key: low 32 bits (only names a missing template file)
    const vise::Vec3 shift{lv.x * la, lv.y * la, lv.z * la};
    o = {o.x + shift.x, o.y + shift.y, o.z + shift.z};
    b.position = {o.x, o.y, o.z};
    b.right = {r[0], r[1], r[2]};
    b.forward = {f[0], f[1], f[2]};
    b.up = {u[0], u[1], u[2]};
    b.fallback.tag = (t.kind << 28) | (t.id & 0x0FFFFFFFu);
    b.fallback.center = {o.x + r[0] * cx + f[0] * cy + u[0] * cz, o.y + r[1] * cx + f[1] * cy + u[1] * cz,
                         o.z + r[2] * cx + f[2] * cy + u[2] * cz};
    b.fallback.rotation = quat_from_axes(nr, nf, nu);
    b.fallback.half_extents = {(dm.hi[0] - dm.lo[0]) * 0.5f * sx, (dm.hi[1] - dm.lo[1]) * 0.5f * sy,
                               (dm.hi[2] - dm.lo[2]) * 0.5f * sz};
    if (t.kind == kKindPed) {  // model bounds include the arm span; a body is narrower (SK8V AddBody)
        b.fallback.half_extents.x = std::min(b.fallback.half_extents.x, s.cfg.ped_half);
        b.fallback.half_extents.y = std::min(b.fallback.half_extents.y, s.cfg.ped_half);
    }
    {  // 0.6.0: grow along the motion (each end) so a fast body is not missed between ticks
        const float vr = std::fabs(lv.x * nr[0] + lv.y * nr[1] + lv.z * nr[2]);
        const float vf = std::fabs(lv.x * nf[0] + lv.y * nf[1] + lv.z * nf[2]);
        b.fallback.half_extents.x += std::min(vr * s.cfg.widen_s, s.cfg.widen_max);
        b.fallback.half_extents.y += std::min(vf * s.cfg.widen_s, s.cfg.widen_max);
    }
    const SvVec3& he = b.fallback.half_extents;
    if (!(he.x > 0.02f && he.y > 0.02f && he.z > 0.02f && he.x < 39.0f && he.y < 39.0f && he.z < 39.0f))
        return ++s.sec.skipped_bad, false;
    b.flags = 1;  // the runtime may use the box (no exact GTA VI template exists)
    {  // 2026-12-09 entity bounds: exact template (the runtime's <low32>.svwc) or the box (model 0: never a lookup)
        t.exact = false;
        for (int k = 0; k < 3; ++k) t.ax[0][k] = r[k], t.ax[1][k] = f[k], t.ax[2][k] = u[k];
        t.origin = t.pos;
        t.axes_ok = true;
        const float still = ebounds::cfg().still_speed;
        if (t.speed < still) {
            if (!t.still_since) t.still_since = GetTickCount64();
        } else {
            t.still_since = 0;
        }
        if (ebounds::cfg().on) {
            const ebounds::Status st = t.kind == kKindPed ? ebounds::kNone : ebounds::status(t.model);
            if (t.kind == kKindObject && mem_tris(t.model) > 0) {
                t.exact = true;  // 2026-12-11 live_prop_shapes=on: the runtime has the model's shape from memory
            } else if (st == ebounds::kReady && ebounds::note_dims(t.model, dm.lo, dm.hi)) {
                t.exact = true;
            } else {  // no template, still loading, or rejected by note_dims (index.tsv lists it: not wanted.txt)
                if (st == ebounds::kNone) ebounds::note_missing(t.model, t.kind, dm.lo, dm.hi);
                b.model_hash = 0;
            }
        }
    }
    b.linear_velocity = {lv.x, lv.y, lv.z};
    if (s.cfg.angular) {
        const vise::Vec3 av = ent_v3(nh::GET_ENTITY_ROTATION_VELOCITY, t.h, "GET_ENTITY_ROTATION_VELOCITY");
        if (finite3(av)) b.angular_velocity = {av.x, av.y, av.z};
    }
    if (t.kind == kKindVehicle && s.cfg.skitch) {
        if (t.bone == -2) {
            vise::NativeCall c;
            c.push_handle(t.h);
            c.push_i32(kBumperR);
            t.bone = nat(nh::GET_ENTITY_BONE_INDEX_BY_NAME, c, "GET_ENTITY_BONE_INDEX_BY_NAME") ? c.return_i32(0) : -1;
            if (t.bone < -1) t.bone = -1;
        }
        if (t.bone >= 0) {
            vise::NativeCall c;
            c.push_handle(t.h);
            c.push_i32(t.bone);
            const vise::Vec3 gp = nat(nh::GET_WORLD_POSITION_OF_ENTITY_BONE, c, "GET_WORLD_POSITION_OF_ENTITY_BONE")
                                      ? c.return_vec3(0)
                                      : vise::Vec3{NAN, NAN, NAN};
            const float dx = gp.x - o.x, dy = gp.y - o.y, dz = gp.z - o.z;
            if (finite3(gp) && dx * dx + dy * dy + dz * dz < 100.0f) {  // a bone 10 m away is a bad read
                b.grab_point = {gp.x + shift.x, gp.y + shift.y, gp.z + shift.z};
                b.grab_flags = 1;
            }
        }
    }
    return true;
}

// ---- 2026-12-09 dynbounds: peds as body parts (ped_shapes_core.hpp; PORT.md section 47) -----------------------
bool parts_active() {
    const State& s = S();
    return s.cfg.ped_parts && s.parts_toggle.load() && !s.parts_off && s.set_parts != nullptr;
}

// Once per ped model: every body bone key resolves (GET_PED_BONE_INDEX >= 0). Logged with the first missing key.
bool model_has_bones(const Track& t) {
    State& s = S();
    if (auto it = s.bones_ok.find(t.model); it != s.bones_ok.end()) return it->second;
    int missing = -1, idx[pedshape::kBones] = {};
    for (int i = 0; i < pedshape::kBones; ++i) {
        vise::NativeCall c;
        c.push_handle(t.h);
        c.push_i32(pedshape::kBoneKey[i]);
        idx[i] = nat(nh::GET_PED_BONE_INDEX, c, "GET_PED_BONE_INDEX") ? c.return_i32(0) : -1;
        if (idx[i] < 0 && missing < 0) missing = i;
    }
    const bool ok = missing < 0;
    s.bones_ok[t.model] = ok;
    if (ok)
        DLOGI("ped model %016llX: all %d body bones found (head %d, pelvis-side thighs %d / %d, hands %d / %d): body parts",
              static_cast<unsigned long long>(t.model), pedshape::kBones, idx[pedshape::kHead], idx[pedshape::kLThigh],
              idx[pedshape::kRThigh], idx[pedshape::kLHand], idx[pedshape::kRHand]);
    else
        DLOGW("ped model %016llX: bone %s (key %d) not found: column capsule only", static_cast<unsigned long long>(t.model),
              pedshape::kBoneName[missing], pedshape::kBoneKey[missing]);
    return ok;
}

// Appends the ped's parts to s.parts: body parts from its live bones (bones = true and the model has them), else a
// column from its model box. `b` = the body make_body filled (position already moved by the lookahead). Returns
// 0 none (the caller sends the box), 1 body, 2 column.
uint8_t build_ped_parts(Track& t, const SvDynamicBody& b, bool bones) {
    State& s = S();
    pedshape::Tuning tu;
    tu.scale = s.cfg.ped_part_scale;
    tu.column_radius = s.cfg.ped_radius;
    tu.total_mass = s.cfg.ped_mass;
    const uint32_t tag = b.fallback.tag;
    const pedshape::V vel{b.linear_velocity.x, b.linear_velocity.y, b.linear_velocity.z};
    const float la = s.cfg.lookahead_s;
    const pedshape::V shift = vel * la;
    const size_t mark = s.parts.size();
    if (bones && model_has_bones(t)) {
        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        pedshape::V p[pedshape::kBones];
        for (int i = 0; i < pedshape::kBones; ++i) {
            vise::NativeCall c;
            c.push_handle(t.h);
            c.push_i32(pedshape::kBoneKey[i]);
            c.push_vec3({0, 0, 0});
            const vise::Vec3 w = nat(nh::GET_PED_BONE_COORDS, c, "GET_PED_BONE_COORDS") ? c.return_vec3(0)
                                                                                        : vise::Vec3{NAN, NAN, NAN};
            p[i] = pedshape::V{w.x, w.y, w.z} + shift;
        }
        QueryPerformanceCounter(&t1);
        const double us = s.freq.QuadPart ? static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 /
                                                static_cast<double>(s.freq.QuadPart)
                                          : 0.0;
        s.sec.bones_us_sum += us;
        s.sec.bones_us_max = std::max(s.sec.bones_us_max, us);
        const pedshape::V origin = pedshape::V{t.pos.x, t.pos.y, t.pos.z} + shift;
        t.ped_reject = pedshape::body(p, origin, tag, vel, tu, s.parts);
        if (t.ped_reject == pedshape::kOk) {
            bool ok = true;
            for (size_t i = mark; i < s.parts.size(); ++i) ok = ok && pedshape::valid(s.parts[i]);
            if (ok) return 1;
            s.parts.resize(mark);
            t.ped_reject = pedshape::kNotFinite;
        }
        s.sec.bone_rejects[std::clamp(t.ped_reject, 0, 4)] += 1;
    } else if (bones) {
        ++s.sec.no_bones;
    }
    const Dims& dm = model_dims(t.model);  // cached by make_body
    const float zlo = b.position.z + (dm.ok ? dm.lo[2] : -1.0f), zhi = b.position.z + (dm.ok ? dm.hi[2] : 0.8f);
    if (pedshape::column(pedshape::V{b.position.x, b.position.y, 0}, zlo, zhi, tag, vel, tu, s.parts) &&
        pedshape::valid(s.parts.back()))
        return 2;
    s.parts.resize(mark);
    return 0;
}

bool send_parts(void* rt) {
    State& s = S();
    if (!s.set_parts) return true;
    const uint32_t n = static_cast<uint32_t>(s.parts.size());
    uint32_t ret = 0;
    auto f = [&] { ret = s.set_parts(rt, n ? s.parts.data() : nullptr, n); };
    if (!guarded(f)) return false;
    ++s.parts_total_calls;
    ++s.sec.parts_calls;
    s.parts_last_sent = n;
    s.parts_last_ret = ret;
    s.parts_nonzero = n > 0;
    if (ret != n) {
        ++s.sec.parts_rejected;
        if (++s.parts_rejects_row >= 3 && !s.parts_off) {
            s.parts_off = true;  // peds go back to boxes from the next tick
            DLOGW("sv_set_ped_parts(%u) -> %u three times in a row: ped parts OFF for this session (peds are boxes "
                  "again); first part: kind %u tag %08X centre (%.2f %.2f %.2f) half (%.3f %.3f %.3f) r %.3f m %.1f",
                  n, ret, n ? s.parts[0].kind : 0u, n ? s.parts[0].tag : 0u, n ? s.parts[0].centre.x : 0.0f,
                  n ? s.parts[0].centre.y : 0.0f, n ? s.parts[0].centre.z : 0.0f, n ? s.parts[0].half_extents.x : 0.0f,
                  n ? s.parts[0].half_extents.y : 0.0f, n ? s.parts[0].half_extents.z : 0.0f, n ? s.parts[0].radius : 0.0f,
                  n ? s.parts[0].mass_kg : 0.0f);
        }
    } else {
        s.parts_rejects_row = 0;
    }
    return true;
}
// ---- end 2026-12-09 dynbounds ----------------------------------------------------------------------------------

// 2026-12-09 vehicle-ragdoll: one vehicle contact into the ring (bail handoff reads it).
void note_vehicle_contact(const Track& t, bool impulse, const SvVec3& point, const SvVec3& dir, float mag,
                          ULONGLONG now) {
    State& s = S();
    VehContact& c = s.veh_ring[s.veh_next];
    s.veh_next = (s.veh_next + 1) % kVehRing;
    s.veh_count = std::min<uint32_t>(s.veh_count + 1, kVehRing);
    c.t = now;
    c.id = t.id;
    c.model = t.model;
    c.impulse = impulse;
    c.point = point;
    c.normal = dir;
    c.impulse_ns = mag;
    c.car_vel = t.vel;
    c.sk_vel = s.sk_vel;
    c.sk_vel_prev = s.sk_vel_prev;
}

void obj_contact(Track& t, const SvVec3& point, ULONGLONG now);  // 2026-12-09 dynobj (below)

void log_hits_and_impulses(ULONGLONG now, void* rt) {
    State& s = S();
    if (s.get_hits) {
        SvDynamicHit hits[32] = {};
        uint32_t n = 0;
        auto f = [&] { n = s.get_hits(rt, hits, 32); };
        if (!guarded(f)) throw 1;
        s.sec.hit_records += n;
        for (uint32_t i = 0; i < n && i < 32; ++i) {
            const uint32_t tag = hits[i].tag & 0x7FFFFFFFu;
            auto id = s.by_id.find(tag & 0x0FFFFFFFu);
            if (id == s.by_id.end()) continue;
            auto it = s.tracks.find(id->second);
            if (it == s.tracks.end()) continue;
            Track& t = it->second;
            t.last_hit = now;
            ++t.hits;
            if (t.kind == kKindVehicle)  // 2026-12-09 vehicle-ragdoll
                note_vehicle_contact(t, false, hits[i].point, hits[i].normal, 0.0f, now);
            if (t.kind != kKindObject)  // 2026-12-09 entity bounds: props are not pushed (reactions knows cars / peds)
                react::on_hit(t.kind, t.h, t.id, hits[i], now);  // 2026-12-09 reactions (cooldown inside)
            else if (t.obj)
                obj_contact(t, hits[i].point, now);  // 2026-12-09 dynobj: slow = blocks, fast = knocked over
            if (now >= t.last_hit_log) {
                t.last_hit_log = now + 2000;
                DLOGI("hit: %s #%u (model %016llX, %.1f m) at (%.2f, %.2f, %.2f) normal (%.2f, %.2f, %.2f)",
                      kind_name(t.kind), t.id, static_cast<unsigned long long>(t.model), t.dist, hits[i].point.x,
                      hits[i].point.y, hits[i].point.z, hits[i].normal.x, hits[i].normal.y, hits[i].normal.z);
            }
        }
    }
    if (s.get_impulses) {
        SvDynamicImpulse imp[16] = {};
        imp[0].size = sizeof(SvDynamicImpulse);
        uint32_t n = 0;
        auto f = [&] { n = s.get_impulses(rt, imp, 16); };
        if (!guarded(f)) throw 2;
        for (uint32_t i = 0; i < n && i < 16; ++i) {
            ++s.sec.impulses;
            const SvDynamicImpulse& m = imp[i];
            const uint32_t id = m.tag & 0x0FFFFFFFu;
            const float mag = std::sqrt(m.impulse.x * m.impulse.x + m.impulse.y * m.impulse.y + m.impulse.z * m.impulse.z);
            // 2026-12-09 reactions: hand the impulse to its tracked entity (reactions.cpp sums / clamps / applies)
            const uint32_t kind = (m.tag >> 28) & 7u;
            if (auto bi = s.by_id.find(id); bi != s.by_id.end())
                if (auto ti = s.tracks.find(bi->second);
                    ti != s.tracks.end() && ti->second.kind == kind && kind != kKindObject) {  // 2026-12-09 entity bounds
                    react::on_impulse(kind, ti->second.h, id, m, now);
                    if (kind == kKindVehicle && mag > 0.0f && std::isfinite(mag))  // 2026-12-09 vehicle-ragdoll
                        note_vehicle_contact(ti->second, true, m.point,
                                             SvVec3{m.impulse.x / mag, m.impulse.y / mag, m.impulse.z / mag}, mag, now);
                } else if (ti != s.tracks.end() && kind == kKindObject && ti->second.obj) {
                    obj_contact(ti->second, m.point, now);  // 2026-12-09 dynobj
                }
            if (s.sec.impulses <= 6) {  // per second
                const auto bi = s.by_id.find(id);  // 2026-12-11 (user): which prop (model) was touched
                const auto ti = bi != s.by_id.end() ? s.tracks.find(bi->second) : s.tracks.end();
                const bool known = ti != s.tracks.end() && ti->second.obj;
                DLOGI("impulse: %s #%u%s%s%s tick %llu at (%.2f, %.2f, %.2f) J (%.1f, %.1f, %.1f) "
                      "|%.1f| N s, mass %.0f kg, dw (%.2f, %.2f, %.2f) (applied by react: if react_cars / react_peds)",
                      kind_name(kind), id, known ? " " : "", known ? ebounds::name_of(ti->second.model) : "",
                      known && ti->second.extra ? " (props_all)" : "", static_cast<unsigned long long>(m.tick), m.point.x, m.point.y,
                      m.point.z, m.impulse.x, m.impulse.y, m.impulse.z, mag, m.mass_kg, m.angular_velocity_change.x,
                      m.angular_velocity_change.y, m.angular_velocity_change.z);
            }
        }
    }
}

bool send(void* rt, const SvDynamicBody* b, uint32_t n) {
    State& s = S();
    if (!s.set_bodies) return true;
    uint32_t ret = 0;
    auto f = [&] { ret = s.set_bodies(rt, b, n); };
    if (!guarded(f)) return false;
    ++s.sec.sends;
    ++s.total_sends;
    (ret == n ? s.sec.accepted_calls : s.sec.rejected_calls) += 1;
    if (ret != n && n > 0) {
        static ULONGLONG next = 0;
        if (GetTickCount64() >= next) {
            next = GetTickCount64() + 5000;
            DLOGW("sv_set_dynamic_bodies(%u) -> %u: REJECTED (a record failed the runtime's checks)", n, ret);
        }
    }
    s.last_sent = n;
    s.last_ret = ret;
    s.sent_nonzero = n > 0;
    return true;
}

double qpc_us(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
    return S().freq.QuadPart ? static_cast<double>(b.QuadPart - a.QuadPart) * 1e6 / static_cast<double>(S().freq.QuadPart)
                             : 0.0;
}

// 2026-12-09 entity bounds: model point -> world with a track's last axes (scale included).
void to_world(const Track& t, const float p[3], float o[3]) {
    const float org[3] = {t.origin.x, t.origin.y, t.origin.z};
    for (int k = 0; k < 3; ++k) o[k] = org[k] + t.ax[0][k] * p[0] + t.ax[1][k] * p[1] + t.ax[2][k] * p[2];
}

// ---- 2026-12-09 dynobj: props by identity (notes/2026-12-09-dynamic-objects.md) ---------------------------------
// Cause of the flicker [game: vise.log 2026-12-09 14:41, 1152 "vanished: object" lines; "1 s exact: ... 0.1 props
// (object scan listed 4)"]: the scan's object handles stop resolving 1-2 ticks after the scan; the tick loop erased the
// track at once (DOES_ENTITY_EXIST false) and the next scan (bnd_props_ms later) created it again with a new id. So a
// prop collided for 1-2 ticks every 500 ms: the skater stood inside it and was pushed out when it popped in.
float dist3(const vise::Vec3& a, const vise::Vec3& b) {
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// 2026-12-10 (user): longest side of the model box (0 when unusable)
float model_longest(uint64_t model) {
    const Dims& d = model_dims(model);
    return d.ok ? std::max({d.hi[0] - d.lo[0], d.hi[1] - d.lo[1], d.hi[2] - d.lo[2]}) : 0.0f;
}

// Kept while within this of the skater. 2026-12-10 (user): a mover's origin is its pivot, so a skater at the far end
// of a 28 m deck is farther than bnd_props_radius from it: movers keep their own length on top (their follow scans
// refresh them, the full scan may not list them). 2026-12-14: a bridge site's entity is kept as far as the site is active.
float keep_reach(const Track& t) {
    if (t.site >= 0) return S().site_on + bsite::kOffExtra;
    const float base = ebounds::cfg().props_radius + S().cfg.obj_keep_margin;
    return t.tier == mover::kMover ? base + model_longest(t.model) : base;
}

void obj_refresh(Track& t, const ebounds::Obj& o, ULONGLONG now) {
    t.h = o.h;
    t.live = true;
    t.stale = false;
    t.scanned = now;
    t.miss = 0;
    t.listed = now;
    t.pos = o.pos;
    t.marked = o.marked;
}

Track* obj_new(const ebounds::Obj& o, ULONGLONG now) {
    State& s = S();
    const std::pair<uint64_t, uint64_t> key{0, kObjKey | (++s.obj_seq & 0x0000FFFFFFFFFFFFull)};
    Track& t = s.tracks[key];
    t.key = key;  // 2026-12-09 dynobj2
    t.first_listed = now;
    t.id = s.next_id++ & 0x0FFFFFFFu;
    if (t.id == 0) t.id = s.next_id++ & 0x0FFFFFFFu;
    t.kind = kKindObject;
    t.obj = true;
    t.model = o.model;
    t.spawn = o.pos;
    t.tier = ebounds::tier(o.model);  // 2026-12-10 (user)
    t.extra = o.extra;                // 2026-12-11 bnd_props_all
    s.sec.pa_new += o.extra;
    s.by_id[t.id] = key;
    obj_refresh(t, o, now);
    if (t.tier == mover::kMover) {  // 2026-12-14 bridge sites: the entity of a site (model + origin)
        const float p[3] = {o.pos.x, o.pos.y, o.pos.z};
        for (size_t i = 0; i < s.sites.size(); ++i) {
            bsite::Site& st = s.sites[i];
            if (st.bound || !bsite::same_site(st, o.model, p)) continue;
            st.bound = t.id;
            t.site = static_cast<int>(i);
            DLOGI("bridge site %zu %s bound to entity #%u at (%.2f, %.2f, %.2f); site %s, %s pose", i, st.name.c_str(),
                  t.id, o.pos.x, o.pos.y, o.pos.z, st.dyn ? "DYNAMIC" : "static", st.cached ? "cached" : "placement");
            break;
        }
        // 2026-12-14 (review finding 2): a site's model near an active site that did not bind leaves the site's copy
        // standing while this entity moves (and both static while still): say which site and why
        for (size_t i = 0; t.site < 0 && i < s.sites.size(); ++i) {
            const bsite::Site& st = s.sites[i];
            if (!st.active || st.model != o.model || !bsite::same_site(st, o.model, p, 5.0f)) continue;
            DLOGW("bridge site %zu %s: entity #%u of its model at (%.2f, %.2f, %.2f), %.2f m from the site origin, did NOT "
                  "bind (%s): the site's static copy does not follow it", i, st.name.c_str(), t.id, o.pos.x, o.pos.y,
                  o.pos.z, std::sqrt((p[0] - st.o[0]) * (p[0] - st.o[0]) + (p[1] - st.o[1]) * (p[1] - st.o[1]) +
                                     (p[2] - st.o[2]) * (p[2] - st.o[2])),
                  st.bound ? "the site is bound to another entity" : "farther than 1 m from the origin");
            break;
        }
    }
    return &t;
}

// The tracked object for a scanned one: same handle, else the same model nearest within `reach`. `taken` = already
// matched by this scan.
Track* obj_match(const ebounds::Obj& o, float reach, const std::vector<const Track*>& taken, ULONGLONG now) {
    State& s = S();
    Track* best = nullptr;
    float bd = reach;
    for (auto& kv : s.tracks) {
        Track& t = kv.second;
        if (!t.obj || t.model != o.model) continue;
        if (std::find(taken.begin(), taken.end(), &t) != taken.end()) continue;
        if (t.h.lo == o.h.lo && t.h.hi == o.h.hi) return &t;
        // a knocked prop flies: it may be metres from its last followed pose (else a duplicate track would collide)
        const float d = dist3(t.pos, o.pos) - (now < t.follow_until ? 3.0f : 0.0f);
        if (d < bd) bd = d, best = &t;
    }
    return best;
}

void obj_erase(std::map<std::pair<uint64_t, uint64_t>, Track>::iterator it, const char* why, ULONGLONG now) {
    State& s = S();
    const Track& t = it->second;
    if (!t.extra)  // 2026-12-11 bnd_props_all: gate churn is counted (pa_dropped), not logged per object
    DLOGI("object #%u %s (%016llX) dropped: %s; tracked %llu ms, present %u ticks, absent %u ticks, %u drop-outs, "
          "%u returns%s",
          t.id, ebounds::name_of(t.model), static_cast<unsigned long long>(t.model), why,
          static_cast<unsigned long long>(now - t.first_listed), t.ticks_present, t.ticks_absent, t.drops, t.returns,
          t.knocked ? ", was knocked" : "");
    if (t.site >= 0) {  // 2026-12-14 bridge sites: a site left while its entity moved stays dynamic (pose unknown)
        bsite::Site& st = s.sites[static_cast<size_t>(t.site)];
        st.bound = 0;
        if (st.dyn)
            DLOGI("bridge site %d %s unbound while DYNAMIC: no static copy until its entity is bound again", t.site,
                  st.name.c_str());
    }
    s.by_id.erase(t.id);
    s.tracks.erase(it);
}

// 2026-12-09 dynobj2: at bnd_props_max, the farthest tracked prop (not matched by this scan, not knocked) farther than
// `d` + 2 m gives its slot to a nearer one. True when one was dropped. 2026-12-11 bnd_props_all: `extra` picks the
// pool: an extra only evicts extras, a listed prop only listed ones (each pool has its own bnd_props_max).
bool obj_evict_farther(float d, const std::vector<const Track*>& taken, ULONGLONG now, bool extra) {
    State& s = S();
    auto farthest = s.tracks.end();
    float fd = d + 2.0f;
    for (auto it = s.tracks.begin(); it != s.tracks.end(); ++it) {
        const Track& t = it->second;
        if (!t.obj || t.extra != extra || now < t.follow_until || t.tier == mover::kMover ||  // 2026-12-10 (user): movers stay
            std::find(taken.begin(), taken.end(), &t) != taken.end())
            continue;
        if (t.dist > fd) fd = t.dist, farthest = it;
    }
    if (farthest == s.tracks.end()) return false;
    obj_erase(farthest, "farthest at bnd_props_max: a nearer prop takes its slot", now);
    return true;
}

// ---- 2026-12-11 live prop shapes (vise-skate.ini live_prop_shapes=shadow|on) -------------------------------------
// Script handle -> CObject entity through the engine's ResolveEntity (RVA 0x007BA630, `const scrGuid*` -> entity, RTTI
// 0x291DD2F1; VISE scarlett_runtime kRvaEntityResolve, used there for peds). Its bytes were checked against the running
// game 2026-12-11 (extracted/_analysis/engine-decomp/2026-12-11-live-prop-shapes/resolve_entity_bytes_live.txt).
// Called from the tick right after the scan that returned the handle; build + signature checked once, SEH-wrapped,
// off for the session on a fault. The runtime does the rest (entity -> instance -> archetype -> bound, prop_shapes.rs).
constexpr uintptr_t kRvaResolveEntity = 0x007BA630;
constexpr uint8_t kResolveSig0[] = {0x56, 0x48, 0x83, 0xEC, 0x20, 0xE8};
constexpr uint8_t kResolveSig1[] = {0x48, 0x85, 0xC0, 0x74, 0x1E, 0x48, 0x89, 0xC6, 0x48, 0x8B, 0x00,
                                    0xBA, 0xF1, 0xD2, 0x1D, 0x29, 0x48, 0x89, 0xF1, 0xFF, 0x50, 0x08};  // at +0x0A

uintptr_t resolve_fn() {
    static uintptr_t fn = [] {
        const uintptr_t img = board::game_image();
        uint8_t b[0x20] = {};
        SIZE_T got = 0;
        const bool ok = img && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(img + kRvaResolveEntity), b,
                                                 sizeof(b), &got) && got == sizeof(b) &&
                        !std::memcmp(b, kResolveSig0, sizeof(kResolveSig0)) && !std::memcmp(b + 0x0A, kResolveSig1, sizeof(kResolveSig1));
        DLOGI("live prop shapes: ResolveEntity image+0x%llX %s", static_cast<unsigned long long>(kRvaResolveEntity),
              ok ? "signature ok" : img ? "SIGNATURE MISMATCH: off" : "no 1.0.2.1 image: off");
        return ok ? img + kRvaResolveEntity : uintptr_t{0};
    }();
    return fn;
}

// UINTPTR_MAX = faulted. POD only (__try).
uintptr_t seh_resolve(uintptr_t fn, uint64_t lo, uint64_t hi) noexcept {
    alignas(16) uint64_t ref[2] = {lo, hi};
    __try {
        return reinterpret_cast<uintptr_t(__fastcall*)(const void*)>(fn)(ref);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return UINTPTR_MAX;
    }
}

// 2026-12-11 (user): GTA's own fields that may say "this moves", read fault-free from the entity (offsets [live]
// 2026-12-11, note 2026-12-11-live-prop-shapes.md): entity vtable RVA, type byte +0x30, model info (+0x20) vtable RVA,
// physics instance (+0x38) vtable RVA, archetype (instance +0x8) type / include flags (+0x28 / +0x2C).
uint64_t read_q(uintptr_t a) {  // fault-free qword read (0 when unreadable)
    uint64_t v = 0;
    SIZE_T got = 0;
    return a > 0x10000 && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(a), &v, 8, &got) ? v : 0ull;
}

std::string game_class(uintptr_t e) {
    const uintptr_t img = board::game_image();
    const auto q = read_q;
    auto rva = [&](uint64_t vt) { return vt > img && vt < img + 0x0B06D000u ? vt - img : 0ull; };
    const uint64_t inst = q(e + 0x38), arch = inst ? q(inst + 8) : 0, fl = arch ? q(arch + 0x28) : 0;
    char b[200];
    std::snprintf(b, sizeof(b), "entity vt %llX type %u, model info vt %llX, instance vt %llX, archetype vt %llX flags %08X/%08X",
                  rva(q(e)), static_cast<unsigned>(q(e + 0x30) & 0xFF), rva(q(q(e + 0x20))), rva(inst ? q(inst) : 0),
                  rva(arch ? q(arch) : 0), static_cast<unsigned>(fl), static_cast<unsigned>(fl >> 32));
    return b;
}

const char* tier_name(uint8_t t) { return t == mover::kMover ? "pattern mover" : t == mover::kFixed ? "fixed" : "prop"; }

// One object per unsettled model (at most notes_left per scan): its entity goes to the runtime, which reads the
// model's bound from memory (shadow: compare and log; on: use it).
void note_prop(void* rt, const ebounds::Obj& o) {
    State& s = S();
    if (!s.note_prop || s.props_off || !rt || s.notes_left <= 0) return;
    if (const auto it = s.mem.find(o.model); it != s.mem.end() && it->second != 0) return;
    const uintptr_t fn = resolve_fn();
    if (!fn) {
        s.props_off = true;
        return;
    }
    --s.notes_left;
    const uintptr_t e = seh_resolve(fn, o.h.lo, o.h.hi);
    if (e == UINTPTR_MAX) {
        s.props_off = true;
        DLOGW("live prop shapes: ResolveEntity FAULTED: off for this session (file shapes)");
        return;
    }
    if (!e) return;  // handle already dead: another object of the model next scan
    if (s.props_shadow && !s.mem.count(o.model))  // 2026-12-11 (user): ours vs GTA's own fields, once per model
        DLOGI("prop class %s (%016llX) at (%.1f, %.1f, %.1f): ours %s; game: %s", ebounds::name_of(o.model),
              static_cast<unsigned long long>(o.model), o.pos.x, o.pos.y, o.pos.z, tier_name(ebounds::tier(o.model)),
              game_class(e).c_str());
    const uint32_t r = s.note_prop(rt, static_cast<uint32_t>(o.model), e, o.pos.x, o.pos.y, o.pos.z);
    if (r == 0) {
        s.props_off = true;
        DLOGI("live prop shapes: the runtime is off (mode off, or no GTA VI 1.0.2.1 image)");
        return;
    }
    s.mem[o.model] = r == 1 ? 0 : r == 2 ? -1 : static_cast<int32_t>(r & 0x7FFFFFFFu);
}

// 2026-12-11 bnd_props_all: may this extra model load? GTA's archetype type flags (entity +0x38 instance -> +0x8
// archetype -> +0x28, read as in game_class), cached per model once an instance answers. Census of ~350 objects
// (note 2026-12-11-piece-keys-and-prop-solidity.md) [inferred from GTA V flag names]. Vegetation by name
// (propgate::veg_refused: flags 0x82010 on trees and bushes alike [log, combined test 2026-12-11]). cover mode
// also needs 0x10 or the static-map set 0x3e and a longest side >= 0.3 m (no litter / lights / balls). The skip list
// (bnd_props_all_skip) is checked first. 1 load, 0 never, -1 no answer yet (no instance / handle gone / resolve off /
// dims not readable): not loaded, asked again next scan.
int extra_verdict(const ebounds::Obj& o, int& budget) {
    State& s = S();
    const ebounds::Cfg& bc = ebounds::cfg();
    if (bc.props_all_skip_keys.count(o.model)) return 0;
    std::string n = ebounds::name_of(o.model);
    for (char& ch : n) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (const std::string& part : bc.props_all_skip_names)
        if (!n.empty() && n.find(part) != std::string::npos) return 0;
    if (propgate::veg_refused(n, 0, bc.props_all_trees) || propgate::small_refused(n)) return 0;  // by name, before any engine read
    auto it = s.pa_flags.find(o.model);
    if (it == s.pa_flags.end()) {
        const uintptr_t fn = s.props_off ? 0 : resolve_fn();
        if (!fn) {
            static bool said = false;
            if (!said) said = true, DLOGW("bnd_props_all: ResolveEntity is off (signature / earlier fault): no extra "
                                          "props load this session");
            s.props_off = true;
            return -1;
        }
        if (budget <= 0) return -1;
        --budget;
        const uintptr_t e = seh_resolve(fn, o.h.lo, o.h.hi);
        if (e == UINTPTR_MAX) {
            s.props_off = true;
            DLOGW("bnd_props_all: ResolveEntity FAULTED: off for this session (no new extra props)");
            return -1;
        }
        const uint64_t inst = e ? read_q(e + 0x38) : 0, arch = inst ? read_q(inst + 8) : 0;
        if (!arch) return -1;
        it = s.pa_flags.emplace(o.model, static_cast<uint32_t>(read_q(arch + 0x28))).first;
    }
    const uint32_t f = it->second;
    if (propgate::veg_refused(n, f, bc.props_all_trees)) return 0;  // unnamed foliage
    if (bc.props_all == 1) return 1;
    if (!((f & 0x10) || f == 0x3e)) return 0;
    if (!model_dims(o.model).ok) {  // dims not readable yet (model streaming?): ask again, don't cache
        s.dims.erase(o.model);
        return -1;
    }
    return model_longest(o.model) >= 0.3f ? 1 : 0;
}

// 2026-12-11 (user): never an extra: our board, anything attached (phones / bags in ped hands, parts on cars or the
// player) and anything GTA does not collide with (our frozen board has collision disabled, ghosts). Ramps are
// skipped earlier (ramps::owns_entity). Two natives per gated extra per scan.
bool extra_excluded(const ebounds::Obj& o) {
    return board::owns_entity(o.h) || ent_bool(nh::IS_ENTITY_ATTACHED, o.h, "IS_ENTITY_ATTACHED") ||
           ent_bool(nh::GET_ENTITY_COLLISION_DISABLED, o.h, "GET_ENTITY_COLLISION_DISABLED");
}

// 2026-12-11 (user): unknown-shape ledger for later RE. An extra that loaded but has neither a file template nor a
// memory shape (memory read settled without one, or memory shapes off) gets no collision; its model gets one row in
// plugins\skate\unknown-shapes.tsv (count = objects met, once per track). Rows are kept in memory and the file is
// rewritten at most every 30 s (ledger_flush), never per frame.
// shortcut: the last <= 30 s of rows are lost when the game closes (no flush at unload), add one if it matters.
void note_unknown_shape(Track& t) {
    State& s = S();
    if (t.ledgered || ebounds::status(t.model) != ebounds::kNone) return;  // a template exists or is still loading
    const auto m = s.mem.find(t.model);
    const bool mem_settled = !s.note_prop || s.props_off || (m != s.mem.end() && m->second < 0);
    if (!mem_settled) return;  // the memory read may still give a shape
    t.ledgered = true;
    auto [it, fresh] = s.ledger.try_emplace(t.model);
    State::Unknown& u = it->second;
    if (fresh) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char ts[32];
        std::snprintf(ts, sizeof ts, "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                      st.wSecond);
        u.first = ts;
        u.name = ebounds::name_of(t.model);
        u.pos[0] = t.pos.x, u.pos[1] = t.pos.y, u.pos[2] = t.pos.z;
        const auto f = s.pa_flags.find(t.model);
        u.inst = f != s.pa_flags.end();
        u.flags = u.inst ? f->second : 0;
        const Dims& d = model_dims(t.model);
        for (int k = 0; k < 3; ++k) u.dims[k] = d.ok ? d.hi[k] - d.lo[k] : 0.0f;
        DLOGI("props_all unknown shape: %s (%016llX) #%u at (%.1f, %.1f, %.1f): no file template, no memory shape -> no "
              "collision; flags %08X, dims %.2f x %.2f x %.2f (unknown-shapes.tsv)",
              u.name.empty() ? "?" : u.name.c_str(), static_cast<unsigned long long>(t.model), t.id, t.pos.x, t.pos.y,
              t.pos.z, u.flags, u.dims[0], u.dims[1], u.dims[2]);
    }
    ++u.count;
    s.ledger_dirty = true;
}

void ledger_load() {
    State& s = S();
    std::ifstream f(s.ledger_path);
    for (std::string line; std::getline(f, line);) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream in(line);
        std::string key, inst, flags;
        State::Unknown u;
        std::getline(in, key, '\t');
        std::getline(in, u.name, '\t');
        std::getline(in, u.first, '\t');
        in >> u.pos[0] >> u.pos[1] >> u.pos[2] >> inst >> flags >> u.dims[0] >> u.dims[1] >> u.dims[2] >> u.count;
        if (key.empty() || !in) continue;
        u.inst = inst == "yes";
        u.flags = static_cast<uint32_t>(std::strtoul(flags.c_str(), nullptr, 16));
        s.ledger[std::strtoull(key.c_str(), nullptr, 16)] = u;
    }
}

void ledger_flush(ULONGLONG now) {
    State& s = S();
    if (!s.ledger_dirty || now < s.ledger_next || s.ledger_path.empty()) return;
    s.ledger_next = now + 30000;
    s.ledger_dirty = false;
    std::ofstream f(s.ledger_path, std::ios::trunc);
    f << "# vise-skate bnd_props_all: props with no file template and no memory shape (no collision). One row per "
         "model; count = objects met. For RE: find the bound of these models.\n"
         "# key64\tname\tfirst_seen\tx\ty\tz\tinstance\tflags\tdx\tdy\tdz\tcount\n";
    char b[320];
    for (const auto& [k, u] : s.ledger) {
        std::snprintf(b, sizeof b, "%016llX\t%s\t%s\t%.2f\t%.2f\t%.2f\t%s\t%08X\t%.2f\t%.2f\t%.2f\t%u\n",
                      static_cast<unsigned long long>(k), u.name.c_str(), u.first.c_str(), u.pos[0], u.pos[1], u.pos[2],
                      u.inst ? "yes" : "no", u.flags, u.dims[0], u.dims[1], u.dims[2], u.count);
        f << b;
    }
    if (!f) DLOGW("unknown-shapes.tsv: write failed (%ls)", s.ledger_path.c_str());
}

// Memory shape triangles in use for the model (live_prop_shapes=on), else 0.
int mem_tris(uint64_t model) {
    const auto it = S().mem.find(model);
    return it != S().mem.end() && it->second > 0 ? it->second : 0;
}

// 2026-12-11 (user: a half-broken bridge gate arm still collided where its broken piece was): each scan, every object
// of a model whose memory shape is in use asks the runtime whether its own composite lost children (a fragment piece
// broke off); if so the body is sent with the object's own shape key (send loop). Logged when that state changes.
void note_instance(void* rt, Track& t, const ebounds::Obj& o) {
    State& s = S();
    if (!s.note_inst || s.props_off || !rt || mem_tris(o.model) <= 0) return;
    const uintptr_t fn = resolve_fn();
    const uintptr_t e = fn ? seh_resolve(fn, o.h.lo, o.h.hi) : 0;
    if (e == UINTPTR_MAX) {
        s.props_off = true;
        DLOGW("live prop shapes: ResolveEntity FAULTED: off for this session (file shapes)");
        return;
    }
    if (!e) return;
    uint32_t parts = 0;
    const uint32_t key = s.note_inst(rt, static_cast<uint32_t>(o.model), e, o.pos.x, o.pos.y, o.pos.z, &parts);
    const bool interesting = (parts & 0x8000FFFFu) != 0 || key != 0;
    if (key != t.inst_key || (parts != t.inst_parts && (interesting || t.inst_parts & 0x8000FFFFu))) {
        char src[64];
        if (key) std::snprintf(src, sizeof src, "this object's own memory shape (key %08X)", key);
        DLOGI("fragment %s #%u at (%.2f, %.2f, %.2f): %u of %u parts broken%s -> collision from %s", ebounds::name_of(t.model),
              t.id, o.pos.x, o.pos.y, o.pos.z, parts & 0xFFFFu, (parts >> 16) & 0x7FFFu,
              parts & 0x80000000u ? " (own bound)" : "", key ? src : "the model's shape");
    }
    t.inst_key = key;
    t.inst_parts = parts;
}

// 2026-12-11 (user, build d: "lifted the bridge up halfway, but the collisions are for the bridge a little higher"):
// an object's own memory shape is read at its live pose (child matrices +0x78), and a mover posed from its hinge bone
// is turned by that bone too: the lifted leaf collided at twice its angle (hit normals ~34 deg at 16.6 deg). Such a
// mover uses the model's shape (read lowered, verdict Matched) unless a piece broke off.
// shortcut: a hinge mover with a broken piece still turns twice; strip the pose from its own shape if that shows up.
bool own_shape(const Track& t) { return mover::use_own_shape(t.inst_key, t.hinge >= 0, t.inst_parts); }

// 2026-12-11 (user, live_prop_shapes=shadow only, log only): a tracked object outside dyn_mover_patterns whose
// position changed between two scans of the same handle (> 5 cm), not knocked by the skater, logged once per model
// (name, where, how far / fast) and once more if it comes back to where it stood: candidates for dyn_mover_patterns
// (gates, garage doors, lifts, swinging barriers). Same handle only: a place match may be another object of the model.
void note_unlisted_move(const Track& t, const ebounds::Obj& o, ULONGLONG now) {
    State& s = S();
    if (!s.props_shadow || t.tier == mover::kMover || t.knocked || now < t.follow_until || now < t.ghost_until ||
        t.h.lo != o.h.lo || t.h.hi != o.h.hi || !t.scanned)
        return;
    const float d = dist3(o.pos, t.pos);
    const auto it = s.unlisted.find(t.model);
    if (it != s.unlisted.end()) {
        if (it->second.id == t.id && !it->second.returned && d > 0.05f && dist3(o.pos, it->second.spawn) < 0.05f) {
            it->second.returned = true;
            DLOGI("unlisted mover %s (%016llX) #%u returned to (%.2f, %.2f, %.2f)", ebounds::name_of(t.model),
                  static_cast<unsigned long long>(t.model), t.id, o.pos.x, o.pos.y, o.pos.z);
        }
        return;
    }
    if (!(d > 0.05f)) return;
    s.unlisted[t.model] = {t.id, t.spawn, false};
    const float dt = static_cast<float>(now - t.scanned) / 1000.0f;
    const uintptr_t fn = s.props_off ? 0 : resolve_fn();
    const uintptr_t e = fn ? seh_resolve(fn, o.h.lo, o.h.hi) : 0;
    if (e == UINTPTR_MAX) s.props_off = true;
    DLOGI("unlisted mover %s (%016llX) #%u moved %.2f m in %.2f s (%.2f m/s) at (%.2f, %.2f, %.2f), %.2f m from where it "
          "stood; ours %s (not in dyn_mover_patterns); game: %s", ebounds::name_of(t.model),
          static_cast<unsigned long long>(t.model), t.id, d, dt, dt > 0 ? d / dt : 0.0f, o.pos.x, o.pos.y, o.pos.z,
          dist3(o.pos, t.spawn), tier_name(ebounds::tier(t.model)),
          e && e != UINTPTR_MAX ? game_class(e).c_str() : "entity not resolved");
}

// Full scan every bnd_props_ms: refresh handles, add new props (nearest first, bnd_props_max), count misses.
void scan_props(const vise::Vec3& me, ULONGLONG now, void* rt) {
    State& s = S();
    const ebounds::Cfg& bc = ebounds::cfg();
    if (!bc.on || !bc.props || now < s.next_obj_scan || !finite3(me)) return;
    s.next_obj_scan = now + static_cast<ULONGLONG>(bc.props_ms);
    s.notes_left = 4;  // 2026-12-11 live prop shapes: a model's read is a few hundred us; bounded per scan
    std::vector<ebounds::Obj> objs;
    // shortcut: scan_objects reads at most 256 entities (enumeration order) within bnd_props_radius; a denser spot
    // loses some, upgrade to a second small scan centred ahead if pa_seen sits at the cap
    bool scan_cut=false;
    int listed = -1;
    if (!ebounds::scan_objects(me, bc.props_radius, bc.props_all ? 256 : std::max(bc.props_max * 4, 64), objs, &listed, &scan_cut)) {
        ++s.sec.o_scan_fail;  // a failed scan counts no misses
        return;
    }
    if (listed >= 256) ++s.sec.o_scan_capped, s.sec.capped_at = me;  // 2026-12-14: most items lost there
    // 2026-12-14 (owner) bridge sites: a 2 m scan at each active site's origin (never capped) finds its entity, however
    // far or dense; its movers join the list once (by handle), bind in obj_new and are refreshed like any listed prop
    for (const bsite::Site& st : s.sites) {
        if (!st.active) continue;
        std::vector<ebounds::Obj> at;
        ++s.sec.site_scans;
        if (!ebounds::scan_objects({st.o[0], st.o[1], st.o[2]}, bsite::kScanR, 8, at)) continue;
        for (const ebounds::Obj& o : at) {
            if (o.model != st.model) continue;
            bool dup = false;
            for (const ebounds::Obj& e : objs) dup = dup || (e.h.lo == o.h.lo && e.h.hi == o.h.hi);
            if (!dup) objs.push_back(o), ++s.sec.site_found;
        }
    }
    const SvVec3 v = s.sk_vel;
    auto gate = [&](const vise::Vec3& p, float slack) {
        return propgate::in_gate(p.x - me.x, p.y - me.y, p.z - me.z, v.x, v.y, v.z, bc.props_all_near,
                                 bc.props_all_ahead_s, slack);
    };
    int cover_budget = 16;  // engine resolves per scan for models whose archetype flags are not read yet
    ++s.sec.o_scans;
    s.sec.objects_listed += static_cast<uint32_t>(objs.size());
    s.sec.o_found += static_cast<uint32_t>(objs.size());
    std::sort(objs.begin(), objs.end(),
              [&](const ebounds::Obj& a, const ebounds::Obj& b) { return dist3(a.pos, me) < dist3(b.pos, me); });
    int counts[2] = {0, 0};  // 2026-12-11 bnd_props_all: tracked listed props / extras, bnd_props_max each
    for (const auto& kv : s.tracks)
        if (kv.second.obj) ++counts[kv.second.extra];
    std::vector<const Track*> taken;
    for (const ebounds::Obj& o : objs) {
        if (ramps::owns_entity(o.h)) continue;  // 2026-12-09 forge: ramps.cpp sends its exact triangles (no double)
        if (o.extra) {  // 2026-12-11 bnd_props_all: kept inside the wide gate, loaded inside the narrow one
            ++s.sec.pa_seen;
            if (!gate(o.pos, 1.5f)) continue;  // an unmatched loaded one is dropped below
            if (extra_excluded(o)) {
                ++s.sec.pa_excluded;
                continue;
            }
            if (extra_verdict(o, cover_budget) != 1) {
                ++s.sec.pa_refused;
                continue;
            }
        }
        Track* t = obj_match(o, s.cfg.obj_match_m, taken, now);
        if (!t && o.extra && !gate(o.pos, 1.0f)) continue;
        if (t) {
            (t->h.lo == o.h.lo && t->h.hi == o.h.hi ? s.sec.o_by_handle : s.sec.o_by_place) += 1;
            note_unlisted_move(*t, o, now);  // 2026-12-11 (user): shadow log of non-pattern objects that move
            obj_refresh(*t, o, now);
        } else if (counts[o.extra] < bc.props_max || ebounds::tier(o.model) == mover::kMover) {  // 2026-12-10 (user): movers always
            t = obj_new(o, now);
            ++counts[o.extra];
            ++s.sec.o_new;
        } else if (obj_evict_farther(dist3(o.pos, me), taken, now, o.extra)) {  // 2026-12-09 dynobj2: nearest props first
            t = obj_new(o, now);
            ++s.sec.o_new;
            ++s.sec.o_evicted;
        } else {
            ++s.sec.o_capped;
            continue;
        }
        taken.push_back(t);
        note_prop(rt, o);  // 2026-12-11 live prop shapes
        note_instance(rt, *t, o);  // 2026-12-11 damaged fragments
    }
    // misses: a tracked prop well inside the scan radius that no scanned object matched
    for (auto it = s.tracks.begin(); it != s.tracks.end();) {
        Track& t = it->second;
        if (!t.obj || std::find(taken.begin(), taken.end(), &t) != taken.end()) {
            ++it;
            continue;
        }
        const float d = dist3(t.pos, me);
        if (!scan_cut && t.extra && now >= t.follow_until) {  // 2026-12-11 bnd_props_all: left the gate (or the scan): unload now
            ++s.sec.pa_dropped;
            const auto next = std::next(it);
            obj_erase(it, "left the bnd_props_all gate", now);
            it = next;
            continue;
        }
        if (d > keep_reach(t)) {
            ++s.sec.o_drop_range;
            const auto next = std::next(it);
            obj_erase(it, "out of range", now);
            it = next;
            continue;
        }
        if (!scan_cut && d < bc.props_radius - 1.0f && now >= t.follow_until) {  // a knocked prop is followed by its own scans
            ++s.sec.o_missed;
            if (++t.miss >= s.cfg.obj_miss_scans) {
                ++s.sec.o_drop_miss;
                const auto next = std::next(it);
                obj_erase(it, "not in the last scans (gone / streamed out / model swapped)", now);
                it = next;
                continue;
            }
        }
        ++it;
    }
}

// Focused scan around one prop (knocked: it moves): a fresh handle + live pose for this tick. False: not found.
bool obj_follow(Track& t, ULONGLONG now) {
    State& s = S();
    ++s.sec.o_follow_scans;
    const float r = 1.5f + std::min(t.speed, 20.0f) * static_cast<float>(s.cfg.follow_scan_ms) / 1000.0f * 2.0f;
    std::vector<ebounds::Obj> objs;
    if (!ebounds::scan_objects(t.pos, r, 32, objs)) return false;
    const ebounds::Obj* best = nullptr;  // the same model nearest to where `t` was
    float bd = r + 0.5f;
    for (const ebounds::Obj& o : objs) {
        if (o.model != t.model) continue;
        const float d = (o.h.lo == t.h.lo && o.h.hi == t.h.hi) ? 0.0f : dist3(o.pos, t.pos);
        if (d < bd) bd = d, best = &o;
    }
    if (!best) return false;
    obj_refresh(t, *best, now);
    return true;
}

void obj_knock_readback(Track& t, ULONGLONG now) {
    vise::NativeCall c;
    c.push_handle(t.h);
    c.push_i32(-1);
    const vise::Vec3 lv = nat(nh::GET_ENTITY_VELOCITY, c, "GET_ENTITY_VELOCITY") ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
    const float moved = dist3(t.pos, t.knock_pos);
    const float sp = finite3(lv) ? std::sqrt(lv.x * lv.x + lv.y * lv.y + lv.z * lv.z) : -1.0f;
    const bool moving = moved > 0.05f || sp > 0.2f;
    DLOGI("knock readback object #%u %s, %llu ms after: moved %.2f m, speed %.2f m/s -> %s", t.id,
          ebounds::name_of(t.model), static_cast<unsigned long long>(now - t.knocked), moved, sp,
          moving ? "KNOCKED OVER (collision follows it)" : "did NOT move (fixed / frozen prop): solid again");
    if (!moving) t.ghost_until = 0, t.follow_until = 0;
    if (!moving && t.tier == mover::kProp) t.tier = mover::kFixed;  // 2026-12-10 (user): read once, never knocked again
    t.knock_stage = 2;
}

// A runtime contact on a prop (hit record or impulse): slow = the prop blocks (nothing to do); fast = knock it over.
void obj_contact(Track& t, const SvVec3& point, ULONGLONG now) {
    State& s = S();
    const Cfg& c = s.cfg;
    if (!c.knock || t.fallen || now < t.knock_cool) return;
    // 2026-12-10 (user): never knock movers (bridge decks / barriers), fixed props (fences, or read back "did NOT
    // move") or anything big: SET_ENTITY_DYNAMIC on a map fixture is a needless risk and the knock ghost let the
    // skater drop through a bridge deck. Their collision stays on.
    if (t.tier != mover::kProp || model_longest(t.model) > c.knock_max_m) {
        ++s.sec.k_guarded;
        t.knock_cool = now + 1000;
        return;
    }
    const float hv = std::sqrt(s.sk_vel.x * s.sk_vel.x + s.sk_vel.y * s.sk_vel.y);
    if (!std::isfinite(hv)) return;
    if (hv < c.knock_speed) {
        ++s.sec.o_slow;
        t.knock_cool = now + 300;
        return;
    }
    t.knock_cool = now + 1000;
    if (!t.live && !obj_follow(t, now)) {
        ++s.sec.o_knock_fail;
        DLOGW("knock object #%u %s at %.1f m/s: no live handle (focused scan found nothing): not knocked", t.id,
              ebounds::name_of(t.model), hv);
        return;
    }
    const float mag = std::min(hv * c.knock_gain, c.knock_max_dv);
    const vise::Vec3 dv{s.sk_vel.x / hv * mag, s.sk_vel.y / hv * mag, c.knock_lift};
    vise::NativeCall d;
    d.push_handle(t.h);
    d.push_bool(true);
    const bool dyn_ok = nat(nh::SET_ENTITY_DYNAMIC, d, "SET_ENTITY_DYNAMIC");
    vise::NativeCall a;
    a.push_handle(t.h);
    const bool act_ok = nat(nh::ACTIVATE_PHYSICS, a, "ACTIVATE_PHYSICS");
    const vise::Vec3 off = std::isfinite(point.x + point.y + point.z)
                               ? vise::Vec3{point.x - t.pos.x, point.y - t.pos.y, point.z - t.pos.z}
                               : vise::Vec3{0, 0, 0};
    const bool off_ok = std::fabs(off.x) < 5 && std::fabs(off.y) < 5 && std::fabs(off.z) < 5;
    vise::NativeCall f;  // APPLY_FORCE_TO_ENTITY(h, 1 impulse, dv, offset, bone 0, world force, world offset,
    f.push_handle(t.h);  //   scale by mass (dv = velocity change), audio, time warp)
    f.push_i32(1);
    f.push_vec3(dv);
    f.push_vec3(off_ok ? off : vise::Vec3{0, 0, 0});
    f.push_i32(0);
    f.push_bool(false);
    f.push_bool(false);
    f.push_bool(true);
    f.push_bool(true);
    f.push_bool(true);
    const bool force_ok = nat(nh::APPLY_FORCE_TO_ENTITY, f, "APPLY_FORCE_TO_ENTITY");
    ++s.sec.o_knocks;
    ++s.total_knocks;
    t.knocked = now;
    t.knock_pos = t.pos;
    t.still_since = 0;  // 2026-12-09 dynobj2: its rails drop while it moves
    t.knock_stage = 1;
    t.ghost_until = now + static_cast<ULONGLONG>(c.knock_ghost_ms);
    t.follow_until = now + static_cast<ULONGLONG>(c.follow_ms);
    t.next_follow = now + static_cast<ULONGLONG>(c.follow_scan_ms);
    t.follow_miss = 0;
    DLOGI("KNOCK object #%u %s (%016llX) at %.1f m/s: dv (%.1f, %.1f, %.1f) at offset (%.2f, %.2f, %.2f); "
          "SET_ENTITY_DYNAMIC %s, ACTIVATE_PHYSICS %s, APPLY_FORCE_TO_ENTITY %s; no collision for %d ms, then it follows "
          "the prop for %d ms",
          t.id, ebounds::name_of(t.model), static_cast<unsigned long long>(t.model), hv, dv.x, dv.y, dv.z, off.x, off.y,
          off.z, dyn_ok ? "ok" : "FAILED", act_ok ? "ok" : "FAILED", force_ok ? "ok" : "FAILED", c.knock_ghost_ms,
          c.follow_ms);
}

// Per tick, before the body loop: follow scans of knocked props, readback, broken / far checks.
void obj_follow_tick(ULONGLONG now) {
    State& s = S();
    int budget = 2;
    for (auto& kv : s.tracks) {
        Track& t = kv.second;
        if (!t.obj || t.fallen || now >= t.follow_until || now < t.next_follow) continue;
        if (budget-- <= 0) break;
        t.next_follow = now + static_cast<ULONGLONG>(s.cfg.follow_scan_ms);
        if (t.scanned != now && !obj_follow(t, now)) {
            if (++t.follow_miss >= 5) {
                t.fallen = true;
                t.fallen_why = "lost after the knock (broken into pieces / flew off)";
                ++s.sec.o_fallen;
                DLOGI("object #%u %s: %s: collision dropped", t.id, ebounds::name_of(t.model), t.fallen_why);
            }
            continue;
        }
        t.follow_miss = 0;
        if (t.knock_stage == 1 && now - t.knocked >= 250) obj_knock_readback(t, now);
        vise::NativeCall b;
        b.push_handle(t.h);
        b.push_i32(1);
        if (nat(nh::HAS_OBJECT_BEEN_BROKEN, b, "HAS_OBJECT_BEEN_BROKEN") && b.return_bool(0)) {
            t.fallen = true;
            t.fallen_why = "broken (HAS_OBJECT_BEEN_BROKEN)";
        } else if (s.cfg.drop_moved > 0 && dist3(t.pos, t.spawn) > s.cfg.drop_moved) {
            t.fallen = true;
            t.fallen_why = "far from where it stood (dyn_obj_drop_moved)";
        }
        if (t.fallen) {
            ++s.sec.o_fallen;
            DLOGI("object #%u %s: %s: collision dropped (%.1f m from its spawn)", t.id, ebounds::name_of(t.model),
                  t.fallen_why, dist3(t.pos, t.spawn));
        }
    }
}

// ---- 2026-12-10 (user): movers (bridge decks / barriers) ----------------------------------------------------------
void log_move(const Track& t, const char* what, const mover::Pose& now_pose) {
    const mover::Delta d = mover::delta(t.start, now_pose, 0);
    char hg[96] = "";  // 2026-12-11 (user): hinge movers
    if (t.hinge >= 0)
        std::snprintf(hg, sizeof hg, "; hinge bone %d at %.2f deg, tip bone %d drift %.2f m", t.hinge, t.hinge_deg,
                      t.tip, t.tip_drift);
    DLOGI("mover #%u %s %s at (%.2f, %.2f, %.2f): moved %.3f m, turned %.2f deg (yaw %+.2f, pitch %+.2f, roll %+.2f) "
          "in %llu ms; speed %.2f m/s, turn %.2f deg/s%s",
          t.id, ebounds::name_of(t.model), what, now_pose.o[0], now_pose.o[1], now_pose.o[2], d.moved_m, d.angle_deg,
          d.dypr[0], d.dypr[1], d.dypr[2], static_cast<unsigned long long>(t.moved_at - t.move_start),
          std::sqrt(t.vlin[0] * t.vlin[0] + t.vlin[1] * t.vlin[1] + t.vlin[2] * t.vlin[2]),
          std::sqrt(t.vang[0] * t.vang[0] + t.vang[1] * t.vang[1] + t.vang[2] * t.vang[2]) * 57.29578f, hg);
}

// After a live make_body: compare with the reference pose (the last read that showed motion, or <= 1 s old), derive
// the velocity from the change (instead of GET_ENTITY_VELOCITY / the unverified rotation-velocity native: a moving
// deck must carry the skater) and log the motion. The reference only moves on when the change passes 1 cm / 0.2 deg,
// so a slow deck (a few deg/s, under 0.2 deg per tick) is still seen.
void mover_read(Track& t, SvDynamicBody& b, ULONGLONG now) {
    State& s = S();
    mover::Pose p;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) p.ax[i][k] = t.ax[i][k];
    p.o[0] = t.origin.x, p.o[1] = t.origin.y, p.o[2] = t.origin.z;
    if (!t.have_ref) {
        t.ref = p, t.ref_t = now, t.have_ref = true;
    } else {
        const mover::Delta d = mover::delta(t.ref, p, static_cast<float>(now - t.ref_t) / 1000.0f);
        if (mover::moved(d)) {
            for (int k = 0; k < 3; ++k) t.vlin[k] = d.lin[k], t.vang[k] = d.ang[k];
            t.moved_at = now;
            if (!t.moving) {
                t.moving = true;
                t.move_start = now;
                t.start = t.ref;
                t.next_move_log = now + 2000;
                log_move(t, "STARTS MOVING", p);
            } else if (now >= t.next_move_log) {
                t.next_move_log = now + 2000;
                log_move(t, "moving", p);
            }
            t.next_pose = std::min(t.next_pose, now + static_cast<ULONGLONG>(s.cfg.mover_ms));  // back to fast
            t.ref = p, t.ref_t = now;
        } else if (now - t.ref_t > 1000) {  // still for a second: no velocity
            for (int k = 0; k < 3; ++k) t.vlin[k] = 0, t.vang[k] = 0;
            t.ref = p, t.ref_t = now;
        }
    }
    // the runtime puts the contact body at the box centre: the velocity there is v(origin) + w x (centre - origin)
    const float r[3] = {b.fallback.center.x - p.o[0], b.fallback.center.y - p.o[1], b.fallback.center.z - p.o[2]};
    const float* w = t.vang;
    b.linear_velocity = {t.vlin[0] + w[1] * r[2] - w[2] * r[1], t.vlin[1] + w[2] * r[0] - w[0] * r[2],
                         t.vlin[2] + w[0] * r[1] - w[1] * r[0]};
    b.angular_velocity = {w[0], w[1], w[2]};
}

// Per tick, after obj_follow_tick: a mover whose handle went stale is re-found (focused scan, obj_follow) every
// dyn_mover_ms while it moved in the last dyn_mover_idle_ms, else every bnd_props_ms; at most dyn_mover_max_per_tick
// re-finds a tick. Logs when a mover stops.
void mover_tick(ULONGLONG now) {
    State& s = S();
    int budget = s.cfg.mover_max_per_tick;
    for (auto& kv : s.tracks) {
        Track& t = kv.second;
        if (!t.obj || t.tier != mover::kMover || t.fallen) continue;
        if (t.moving && now - t.moved_at >= static_cast<ULONGLONG>(s.cfg.mover_idle_ms)) {
            t.moving = false;
            log_move(t, "STOPPED", t.ref);
        }
        if (now < t.next_pose || budget <= 0) continue;
        t.next_pose = mover::next_read(now, t.moved_at, s.cfg.mover_ms, s.cfg.mover_idle_ms, ebounds::cfg().props_ms);
        if (t.scanned == now || (t.live && !t.stale)) continue;  // the handle still resolves: read this tick anyway
        --budget;
        ++s.sec.m_reads;
        if (!obj_follow(t, now)) ++s.sec.m_lost;
    }
}

// The prop's body this tick: from its live pose, else the last one (the prop did not move while its handle is
// stale; a knocked one is followed by obj_follow_tick). False = not sent (why_absent says why).
bool obj_body(Track& t, SvDynamicBody& b, ULONGLONG now) {
    State& s = S();
    if (t.fallen) {
        t.why_absent = t.fallen_why;
        return false;
    }
    bool ok = false;
    // 2026-12-10 (user): a fixed prop is read once; a scan that finds it displaced (> 1 cm) reads it again
    const bool fixed_same = t.tier == mover::kFixed && t.have_body && dist3(t.pos, t.origin) < 0.01f;
    if (t.live && !fixed_same) {
        ok = make_body(t, b);
        if (ok && t.tier == mover::kMover) mover_read(t, b, now);
        if (ok) t.body = b, t.have_body = true;
    }
    if (fixed_same) ++s.sec.f_reused;
    if (!ok && t.have_body) {
        b = t.body;
        // 2026-12-10 (user): a mover keeps its derived turn speed between reads (zeroed by mover_read after 1 s still)
        const bool keep_v = t.tier == mover::kMover && now - t.ref_t <= 1000;
        if (!keep_v) {
            b.linear_velocity = {0, 0, 0};
            b.angular_velocity = {0, 0, 0};
        }
        if (ebounds::cfg().on) {  // template loads are budgeted per tick: the status may have changed
            t.exact = ebounds::status(t.model) == ebounds::kReady || mem_tris(t.model) > 0;  // 2026-12-11 memory shape
            b.model_hash = t.exact ? static_cast<uint32_t>(t.model) : 0u;
        }
        ++s.sec.o_reused;
        ok = true;
    }
    if (!ok) {
        t.why_absent = t.live ? "body refused (model box unusable / bad axes)" : "no pose yet";
        return false;
    }
    if (now < t.ghost_until) {
        t.why_absent = "knocked (no collision while it flies)";
        return false;
    }
    return true;
}

// ---- 2026-12-11 (user, drawbridge: "once we detect that it's not moving after a few seconds ... treat it as a regular
// static object instead of an entity ... When it does start moving, detect that"): bridge-static ---------------------
// The runtime collides with the host's file template only when no memory shape is in use, or the memory shape's box
// matched the file's (a drawbridge leaf: Matched 0.09 m; a gate arm: Differ 13 m, memory raised while the file is
// lowered [log build b, skatev-runtime.log 721.42]). Returns why a mover may not go static now (null: it may).
// 2026-12-14 bridge sites: refusals that mean the site's file-template copy is wrong, and the ones before a pose read
constexpr const char* kNoDamaged = "fallen / knocked / own damaged shape";
constexpr const char* kNoMemDiffers = "its memory shape differs from the file template";
constexpr const char* kNoTemplate = "no raw file template";
constexpr const char* kNoPose = "no pose";
const char* static_refusal(const Track& t, void* rt) {
    State& s = S();
    const ebounds::Model* m = ebounds::model(t.model);
    if (!m || m->tris.empty() || m->rejected) return kNoTemplate;
    if (t.fallen || t.knocked || own_shape(t)) return kNoDamaged;
    if (!t.axes_ok || !t.have_body) return kNoPose;
    if (!s.installed_gen) return "runtime has no sv_installed_host_generation";  // else both channels for good
    if (!s.note_prop || s.props_off) return nullptr;  // live prop shapes off: the runtime uses the file template
    const auto it = s.mem.find(t.model);
    if (it == s.mem.end() || it->second == 0) return "memory shape not settled yet";
    if (it->second < 0) return nullptr;  // settled without a memory shape: the file template is used
    uint32_t v = 0;
    auto f = [&] { v = s.verdict(rt, static_cast<uint32_t>(t.model)); };
    if (s.verdict && !guarded(f)) s.verdict = nullptr;  // faulted: movers with a memory shape stay dynamic
    return v == 1 ? nullptr : v == 0 ? "memory vs file not compared yet" : kNoMemDiffers;
}

// ---- 2026-12-14 (owner) bridge sites: bridges.tsv (game placements, generated) + bridge_poses.tsv (settled poses) ----
// shortcut: bridges.tsv comes from the 2026-12-10 bridges scan (extracted/_analysis/engine-decomp/2026-12-14-bridge11/
// make_bridges_tsv.py), not from setup; have vise-skate-gen entity-bounds write it from placements.sqlite before a release
void load_sites() {
    State& s = S();
    s.sites.clear();
    std::ifstream f(ebounds::dir() + L"\\bridges.tsv");
    std::string line;
    bsite::Site st;
    while (std::getline(f, line))
        if (bsite::parse_site(line, st)) s.sites.push_back(st);
    std::ifstream c(ebounds::dir() + L"\\bridge_poses.tsv");
    uint32_t cached = 0;
    while (std::getline(c, line)) {
        uint64_t model = 0;
        float o[3];
        mover::Pose p;
        if (!bsite::parse_cache(line, model, o, p)) continue;
        for (bsite::Site& x : s.sites)
            if (bsite::apply_cache(x, model, o, p)) {
                ++cached;
                break;
            }
    }
    DLOGI("bridge sites: %zu from bridges.tsv (%u with a cached pose from bridge_poses.tsv), active within %.0f m "
          "(wcache_radius), off past %.0f m%s", s.sites.size(), cached, s.site_on, s.site_on + bsite::kOffExtra,
          s.sites.empty() ? ": none (no bridges.tsv in the bounds cache): bridges are found by the prop scan only" : "");
}

// Rewritten whole (tmp + rename) when a site settles in a new pose: a few dozen lines, rare.
void save_site_poses() {
    const State& s = S();
    const std::wstring path = ebounds::dir() + L"\\bridge_poses.tsv", tmp = path + L".tmp";
    std::string body =
        "# vise-skate bridge sites: settled pose per site (model key, site origin, axes right / forward / up, origin); "
        "written by the plugin, delete to fall back to the placement poses\n";
    for (const bsite::Site& st : s.sites)
        if (st.cached) body += bsite::cache_line(st);
    bool ok = false;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(body.data(), static_cast<std::streamsize>(body.size()));
        f.close();
        ok = !f.fail();
    }
    // 2026-12-14 (review finding 4): a short tmp (full disk, I/O error) must not replace a good cache
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    ok = ok && GetFileAttributesExW(tmp.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeHigh == 0 &&
         fa.nFileSizeLow == body.size();
    if (!ok) {
        DLOGW("bridge sites: writing %ls failed (stream or size, %zu bytes expected): the old bridge_poses.tsv is kept, "
              "this session's settled poses stay in memory only", tmp.c_str(), body.size());
        DeleteFileW(tmp.c_str());
        return;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING))
        DLOGW("bridge sites: cannot replace %ls (error %lu): the old file is kept", path.c_str(), GetLastError());
}

// Each tick: reach (with hysteresis) and the template load (ebounds' per-tick budget).
void sites_tick(const vise::Vec3& me) {
    State& s = S();
    for (size_t i = 0; i < s.sites.size(); ++i) {
        bsite::Site& st = s.sites[i];
        const bool on = bsite::next_active(st.active, std::hypot(st.o[0] - me.x, st.o[1] - me.y), s.site_on);
        if (on != st.active) {
            st.active = on;
            st.gen = 0;  // out of the push while off: its copy is sent again before an entity may leave the send
            DLOGI("bridge site %zu %s %s at %.0f m (%s pose%s)", i, st.name.c_str(), on ? "ACTIVE" : "off",
                  std::hypot(st.o[0] - me.x, st.o[1] - me.y), st.cached ? "cached" : "placement",
                  st.dyn ? ", dynamic" : "");
        }
        if (st.active) ebounds::status(st.model);
    }
}

bool site_emits(const bsite::Site& st) { return bsite::emits(st, ebounds::model(st.model) != nullptr); }

// Each tick a mover is posed (obj_body ok). Promote: the pose has not moved (mover_read) for dyn_mover_static_ms.
// Demote at once: mover_read saw motion, or the pose drifted from the promoted one (1 cm / 0.2 deg), or it is no
// longer file-true. A demoted mover waits dyn_mover_static_ms again (moved_at).
void promote_check(Track& t, ULONGLONG now, void* rt) {
    State& s = S();
    if (!t.obj || t.tier != mover::kMover) return;
    mover::Pose cur, st;
    for (int i = 0; i < 3; ++i)
        for (int k = 0; k < 3; ++k) cur.ax[i][k] = t.ax[i][k], st.ax[i][k] = t.sax[i][k];
    cur.o[0] = t.origin.x, cur.o[1] = t.origin.y, cur.o[2] = t.origin.z;
    st.o[0] = t.sorg.x, st.o[1] = t.sorg.y, st.o[2] = t.sorg.z;
    const mover::Delta d = mover::delta(st, cur, 0);
    const char* no = static_refusal(t, rt);
    const ULONGLONG since = std::max(t.moved_at, t.first_listed);
    bsite::Site* site = t.site >= 0 ? &s.sites[static_cast<size_t>(t.site)] : nullptr;
    if (site) {  // 2026-12-14 (owner) bridge sites: start static at the site's pose, or take its copy out of the world
        const mover::Delta sd = mover::delta(site->pose, cur, 0);
        const bsite::File file = !no ? bsite::File::kTrue
                                 : no == kNoTemplate || no == kNoPose     ? bsite::File::kNoPose
                                 : no == kNoDamaged || no == kNoMemDiffers ? bsite::File::kRefused
                                                                            : bsite::File::kPending;
        switch (bsite::on_bound(*site, t.promoted, file, cur)) {
            case bsite::Bind::kStartStatic:
                t.promoted = true;
                t.promoted_at = now;
                t.static_gen = site->gen;  // the runtime has the site's copy from that push: the body leaves then
                for (int i = 0; i < 3; ++i)
                    for (int k = 0; k < 3; ++k) t.sax[i][k] = site->pose.ax[i][k];
                t.sorg = {site->pose.o[0], site->pose.o[1], site->pose.o[2]};
                t.static_no = no;
                DLOGI("mover #%u %s starts STATIC at bridge site %d's %s pose (%.3f m, %.2f deg off%s): no still wait",
                      t.id, ebounds::name_of(t.model), t.site, site->cached ? "cached" : "placement", sd.moved_m,
                      sd.angle_deg, t.hinge >= 0 ? ", hinge bone" : "");
                return;
            case bsite::Bind::kGoDynamic:
                site->dyn = true;
                DLOGI("bridge site %d %s DYNAMIC: %s (%.3f m, %.2f deg from its %s pose%s): its static copy leaves the "
                      "host world, entity #%u is a dynamic body until it stands still", t.site, site->name.c_str(),
                      no ? no : "its entity stands elsewhere", sd.moved_m, sd.angle_deg,
                      site->cached ? "cached" : "placement", t.hinge >= 0 ? ", hinge bone" : "", t.id);
                break;
            case bsite::Bind::kKeep:
                break;
        }
    }
    switch (mover::static_step(t.promoted, t.moving, t.promoted && mover::moved(d), !no, now - since, s.cfg.mover_static_ms)) {
        case mover::StaticStep::kDemote:
            t.promoted = false;
            t.moved_at = now;
            t.why_absent = "";  // back in the send this tick (the next handover logs again)
            if (site) site->dyn = true;  // 2026-12-14: the site's copy leaves with it
            DLOGI("mover #%u %s back to DYNAMIC after %llu ms static: %s (moved %.3f m, turned %.2f deg%s)", t.id,
                  ebounds::name_of(t.model), static_cast<unsigned long long>(now - t.promoted_at),
                  no ? no : "its pose changed", d.moved_m, d.angle_deg, t.hinge >= 0 ? ", hinge bone" : "");
            break;
        case mover::StaticStep::kPromote:
            t.promoted = true;
            t.promoted_at = now;
            t.static_gen = 0;
            for (int i = 0; i < 3; ++i)
                for (int k = 0; k < 3; ++k) t.sax[i][k] = t.ax[i][k];
            t.sorg = t.origin;
            if (site) {  // 2026-12-14: the settled pose is the site's (and the cache's) from now on
                bsite::settle(*site, cur);
                save_site_poses();
            }
            DLOGI("mover #%u %s STATIC: still %llu ms at (%.2f, %.2f, %.2f)%s: %u file triangles go into the host "
                  "world, the dynamic body leaves the send once the runtime installed them%s", t.id, ebounds::name_of(t.model),
                  static_cast<unsigned long long>(now - since), t.origin.x, t.origin.y, t.origin.z,
                  t.hinge >= 0 ? " (hinge pose)" : "", ebounds::model(t.model)->n_tris,
                  site ? " (bridge site pose cached)" : "");
            break;
        case mover::StaticStep::kStay:
            if (!t.promoted && no && no != t.static_no && s.cfg.mover_static_ms)
                DLOGI("mover #%u %s stays dynamic: %s", t.id, ebounds::name_of(t.model), no);
            break;
    }
    t.static_no = no;
}
}  // namespace

// push_host_world: the promoted movers' file triangles at their promoted pose (push kind `kind`).
// 2026-12-14 (owner): + the active bridge sites at their static pose, whether or not GTA has the entity (a bound,
// promoted entity is emitted through its site, not twice).
uint32_t append_static(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds, uint8_t kind) {
    const size_t before = all.size();
    auto put = [&](const ebounds::Model& m, const float ax[3][3], const float o[3]) {
        auto c = [&](int k, const float* p) { return o[k] + ax[0][k] * p[0] + ax[1][k] * p[1] + ax[2][k] * p[2]; };
        auto w = [&](const float* p) { return SvVec3{c(0, p), c(1, p), c(2, p)}; };
        for (size_t i = 0; i + 9 <= m.tris.size(); i += 9)
            all.push_back({w(&m.tris[i]), w(&m.tris[i + 3]), w(&m.tris[i + 6]), m.material});
    };
    for (const bsite::Site& st : S().sites)
        if (site_emits(st)) put(*ebounds::model(st.model), st.pose.ax, st.pose.o);
    for (const auto& kv : S().tracks) {
        const Track& t = kv.second;
        const ebounds::Model* m = t.promoted && t.site < 0 ? ebounds::model(t.model) : nullptr;
        if (!m) continue;
        const float o[3] = {t.sorg.x, t.sorg.y, t.sorg.z};
        put(*m, t.sax, o);
    }
    kinds.resize(all.size(), kind);
    return static_cast<uint32_t>(all.size() - before);
}

// The static set (0: none): changes when a mover is promoted, demoted, drops out of range or is forgotten, and when a
// bridge site comes into / leaves reach, gets its template, turns dynamic or settles in a new pose.
uint64_t static_sig() {
    uint64_t h = 0;
    auto mix = [&](uint64_t v) { h = ((h ? h : 0xCBF29CE484222325ull) ^ v) * 0x100000001B3ull; };
    const State& s = S();
    for (size_t i = 0; i < s.sites.size(); ++i)
        if (site_emits(s.sites[i])) mix((1ull << 63) | (static_cast<uint64_t>(i) << 32) | s.sites[i].ver);
    for (const auto& kv : s.tracks)
        if (kv.second.promoted && kv.second.site < 0)
            mix(static_cast<uint64_t>(kv.second.id) << 32 ^ kv.second.promoted_at);
    return h;
}

void static_sent(uint64_t sig, uint32_t gen) {
    State& s = S();
    if (sig != static_sig()) return;  // the set changed while the push was out: the next "movers" push carries it
    s.sent_sig = sig;
    for (bsite::Site& st : s.sites)
        if (site_emits(st) && !st.gen) st.gen = gen;
    for (auto& kv : s.tracks)
        if (kv.second.promoted && !kv.second.static_gen) kv.second.static_gen = gen;
}

bool static_push_due(ULONGLONG now) {
    State& s = S();
    if (static_sig() == s.sent_sig || now < s.static_ask_at) return false;
    s.static_ask_at = now + 250;  // retried until a push is sent (a push can be busy, throttled or skipped)
    return true;
}
namespace {
// ---- end bridge-static -----------------------------------------------------------------------------------------------

// After the send: present / absent per prop. An unexpected drop-out (not a knock ghost, not fallen) is a WARN: with
// the identity fix there should be none while the prop is in range.
void obj_presence(ULONGLONG now) {
    State& s = S();
    for (auto& kv : s.tracks) {
        Track& t = kv.second;
        if (!t.obj) continue;
        const bool p = t.sent_tick == now;
        if (p) {
            ++t.ticks_present;
            ++s.sec.o_sent_sum;
        } else {
            ++t.ticks_absent;
        }
        if (t.present && !p) {
            ++t.drops;
            // 2026-12-11 bnd_props_all: an extra without a shape yet / over budget is left out on purpose (no box)
            const bool expected = t.fallen || now < t.ghost_until || t.extra || t.promoted;  // 2026-12-11 bridge-static
            if (!expected) {
                ++s.sec.o_p2a;
                ++s.total_p2a;
                if (now >= t.next_drop_log) {
                    t.next_drop_log = now + 2000;
                    DLOGW("object #%u %s (%016llX) dropped OUT of the send: %s; %.1f m away, handle %s, %u drop-outs so far",
                          t.id, ebounds::name_of(t.model), static_cast<unsigned long long>(t.model), t.why_absent, t.dist,
                          t.live ? "live" : "stale", t.drops);
                }
            }
        } else if (!t.present && p && t.ticks_present > 1) {
            ++t.returns;
            ++s.sec.o_a2p;
            ++s.total_a2p;
        }
        t.present = p;
    }
}
// ---- end 2026-12-09 dynobj -----------------------------------------------------------------------------------------

// 2026-12-09 entity bounds: grind lips of still entities with exact templates -> world_rails (kind 3, keyed).
void update_entity_rails(ULONGLONG now, bool active) {
    State& s = S();
    const ebounds::Cfg& bc = ebounds::cfg();
    if (!bc.on || !bc.rails) return;
    if (!active) {
        if (s.rails_sent) {
            rails::set_entity_rails({});
            s.rails_sent = false;
            s.rails_hash = 0;
            s.rails_count = 0;
        }
        return;
    }
    if (now < s.next_rails) return;
    s.next_rails = now + static_cast<ULONGLONG>(bc.rails_ms);
    std::vector<rails::EntityRail> out;
    uint64_t hash = 0xCBF29CE484222325ull;
    for (const auto& key : s.sent_keys) {
        auto it = s.tracks.find(key);
        if (it == s.tracks.end()) continue;
        const Track& t = it->second;
        const bool shape = t.exact || (t.obj && ebounds::model(t.model) != nullptr);  // 2026-12-09 dynobj2
        // 2026-12-10 (user): a moving mover has no lips (GET_ENTITY_VELOCITY may read 0 on a scripted / animated deck)
        if (!shape || !t.axes_ok || t.dist > bc.rails_radius || !t.still_since || t.moving ||
            now - t.still_since < static_cast<ULONGLONG>(bc.still_ms))
            continue;
        // 2026-12-11 (user: "the bridge rails are still blocking me"): never template lips on a mover. A gate arm's
        // file holds the LOWERED boom (15 lips at 0.7-1.6 m across the road) while the raised memory shape collides
        // [log build b]: the lips stood as solid tubes across the road. A static leaf gets the runtime's own rails.
        if (t.obj && t.tier == mover::kMover) continue;
        const ebounds::Model* m = ebounds::model(t.model);
        if (!m || m->rails.empty()) continue;
        if (orails::replaces_auto(t.model)) continue;  // 2026-12-09 rail-editor: the user's rails replace these lips
        // the key moves with the entity: 10 cm / ~1 degree steps replace its rails
        const auto q = [](float v, float step) { return static_cast<uint64_t>(static_cast<int64_t>(std::lround(v / step))); };
        uint64_t ph = q(t.origin.x, 0.1f) * 73856093ull ^ q(t.origin.y, 0.1f) * 19349663ull ^ q(t.origin.z, 0.1f) * 83492791ull ^
                      q(t.ax[1][0], 0.02f) * 2654435761ull ^ q(t.ax[1][1], 0.02f) * 40503ull ^ q(t.ax[2][2], 0.02f) * 97ull;
        ph &= 0xFFFFFFull;
        for (size_t i = 0; i < m->rails.size() && i < 255; ++i) {
            rails::EntityRail er{};
            to_world(t, m->rails[i].a, er.a);
            to_world(t, m->rails[i].b, er.b);
            er.width = bc.rail_width;
            er.key = (0xEBull << 56) | (static_cast<uint64_t>(t.id & 0xFFFFFFu) << 32) | (ph << 8) | i;
            char src[96];
            std::snprintf(src, sizeof(src), "%s#%u.%zu", m->name.c_str(), t.id, i);
            er.src = src;
            hash = (hash ^ er.key) * 0x100000001B3ull;
            out.push_back(std::move(er));
        }
    }
    // refresh every bnd_rails_ms even when unchanged (world_rails drops stale kind-3 rails)
    rails::set_entity_rails(out);
    s.rails_sent = true;
    if (hash != s.rails_hash) {
        s.rails_hash = hash;
        DLOGI("entity rails: %zu lips on %s still entities within %.0f m (were %zu)", out.size(),
              out.empty() ? "no" : "the", bc.rails_radius, s.rails_count);
        s.rails_count = out.size();
    }
}

}  // namespace

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    ebounds::init(host, ini);  // 2026-12-09 entity bounds: index + runtime template copy (file I/O, no natives)
    QueryPerformanceFrequency(&s.freq);
    if (ebounds::cfg().props_all) {  // 2026-12-11 unknown-shape ledger next to the skate folder's other files
        s.ledger_path = ini.substr(0, ini.find_last_of(L"\\/") + 1) + L"skate\\unknown-shapes.tsv";
        ledger_load();
    }
    Cfg& c = s.cfg;
    c.on = ini_num(ini, "world_dynamic", 1) != 0;
    c.radius = std::clamp(static_cast<float>(ini_num(ini, "dyn_radius", 40)), 5.0f, 150.0f);
    c.max_bodies = std::clamp(static_cast<int>(ini_num(ini, "dyn_max", 32)), 1, 128);
    c.scan_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_scan_ms", 250)), 50, 5000);
    c.ped_half = std::clamp(static_cast<float>(ini_num(ini, "dyn_ped_half", 0.3)), 0.1f, 1.0f);
    c.angular = ini_num(ini, "dyn_angular", 0) != 0;
    c.skitch = ini_num(ini, "dyn_skitch", 1) != 0;
    c.vanish_near = std::clamp(static_cast<float>(ini_num(ini, "dyn_vanish_near", 10)), 1.0f, 100.0f);
    c.keep_cars = ini_num(ini, "dyn_keep_cars", 1) != 0;
    c.log_verbose = ini_num(ini, "log_verbose", 0) != 0;
    c.keep_peds = ini_num(ini, "dyn_keep_peds", 1) != 0;
    c.ped_box_too = ini_num(ini, "dyn_ped_box_too", 0) != 0;
    c.keep_radius = std::clamp(static_cast<float>(ini_num(ini, "dyn_keep_cars_radius", 15)), 3.0f, 60.0f);
    c.scan_fast_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_scan_fast_ms", 100)), 33, 5000);
    c.fast_speed = std::clamp(static_cast<float>(ini_num(ini, "dyn_fast_speed", 4)), 0.5f, 50.0f);
    c.lookahead_s = std::clamp(static_cast<float>(ini_num(ini, "dyn_lookahead_s", 0.06)), 0.0f, 0.5f);
    c.widen_s = std::clamp(static_cast<float>(ini_num(ini, "dyn_widen_s", 0.05)), 0.0f, 0.5f);
    c.widen_max = std::clamp(static_cast<float>(ini_num(ini, "dyn_widen_max", 1.0)), 0.0f, 5.0f);
    // 2026-12-09 dynbounds
    c.ped_parts = ini_num(ini, "dyn_ped_parts", 1) != 0;
    c.ped_bones_max = std::clamp(static_cast<int>(ini_num(ini, "dyn_ped_bones_max", 8)), 0, 32);
    c.ped_bones_radius = std::clamp(static_cast<float>(ini_num(ini, "dyn_ped_bones_radius", 15)), 1.0f, 60.0f);
    c.ped_radius = std::clamp(static_cast<float>(ini_num(ini, "dyn_ped_radius", 0.25)), 0.1f, 0.6f);
    c.ped_part_scale = std::clamp(static_cast<float>(ini_num(ini, "dyn_ped_part_scale", 1.0)), 0.5f, 2.0f);
    c.ped_mass = std::clamp(static_cast<float>(ini_num(ini, "dyn_ped_mass", 75)), 1.0f, 200.0f);  // 2026-12-10 (user): >= 1 kg (light NPCs: the skater plows through)
    // 2026-12-09 dynobj
    c.obj_miss_scans = std::clamp(static_cast<int>(ini_num(ini, "dyn_obj_miss_scans", 3)), 1, 50);
    c.obj_match_m = std::clamp(static_cast<float>(ini_num(ini, "dyn_obj_match_m", 0.75)), 0.05f, 5.0f);
    c.obj_keep_margin = std::clamp(static_cast<float>(ini_num(ini, "dyn_obj_keep_margin", 5)), 0.0f, 50.0f);
    c.knock = ini_num(ini, "dyn_obj_knock", 1) != 0;
    c.knock_speed = std::clamp(static_cast<float>(ini_num(ini, "dyn_obj_knock_speed", 5)), 0.5f, 50.0f);
    c.knock_gain = std::clamp(static_cast<float>(ini_num(ini, "dyn_obj_knock_gain", 1.0)), 0.0f, 5.0f);
    c.knock_lift = std::clamp(static_cast<float>(ini_num(ini, "dyn_obj_knock_lift", 1.5)), 0.0f, 10.0f);
    c.knock_max_dv = std::clamp(static_cast<float>(ini_num(ini, "dyn_obj_knock_max_dv", 12)), 0.0f, 50.0f);
    c.knock_ghost_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_obj_knock_ghost_ms", 700)), 0, 10000);
    c.follow_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_obj_follow_ms", 4000)), 0, 30000);
    c.follow_scan_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_obj_follow_scan_ms", 100)), 33, 2000);
    c.drop_moved = std::clamp(static_cast<float>(ini_num(ini, "dyn_obj_drop_moved", 15)), 0.0f, 500.0f);
    c.tri_budget_props = std::clamp(static_cast<int>(ini_num(ini, "bnd_tri_budget_props", 6000)), 0, 100000);
    // 2026-12-10 (user): tiered pose reads + knock guard
    c.mover_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_mover_ms", 100)), 16, 5000);
    c.mover_idle_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_mover_idle_ms", 3000)), 0, 60000);
    c.mover_max_per_tick = std::clamp(static_cast<int>(ini_num(ini, "dyn_mover_max_per_tick", 8)), 0, 64);
    c.tri_budget_movers = std::clamp(static_cast<int>(ini_num(ini, "bnd_tri_budget_movers", 64000)), 0, 100000);
    c.knock_max_m = std::clamp(static_cast<float>(ini_num(ini, "react_knock_max_m", 4)), 0.1f, 1000.0f);
    c.mover_static_ms = std::clamp(static_cast<int>(ini_num(ini, "dyn_mover_static_ms", 3000)), 0, 60000);
    // 2026-12-14 (owner) bridge sites: the same reach as the world-cache tiles (wcache_radius, world_cache.cpp clamp)
    s.site_on = static_cast<float>(std::clamp(ini_num(ini, "wcache_radius", 96.0), 16.0, 512.0));
    load_sites();
    DLOGI("config movers: a mover whose pose has not changed for %d ms goes into the static world (its file template at "
          "that pose) and out of the dynamic send; the first pose change brings it back at once%s",
          c.mover_static_ms, c.mover_static_ms ? "" : " (dyn_mover_static_ms=0: OFF, movers stay dynamic)");
    DLOGI("config movers: re-read every %d ms while moved in the last %d ms (else bnd_props_ms), at most %d re-finds a "
          "tick, own budget %d triangles; velocity from matrix deltas; no knock on movers / fixed / models over %.1f m",
          c.mover_ms, c.mover_idle_ms, c.mover_max_per_tick, c.tri_budget_movers, c.knock_max_m);
    DLOGI("config dynobj2: props' exact shapes have their own budget of %d triangles (bnd_tri_budget_props; cars / NPCs "
          "keep bnd_tri_budget), nearest first; at bnd_props_max a nearer prop takes the farthest one's slot",
          c.tri_budget_props);
    DLOGI("config dynobj: props kept by identity (model + place; a stale handle keeps the last pose), dropped after %d "
          "missed scans or past bnd_props_radius + %.1f m, match %.2f m; knock-over %s from %.1f m/s (dv = speed x %.2f "
          "+ %.1f up, max %.1f m/s; no collision %d ms, then followed %d ms every %d ms; dropped %.0f m from its spawn%s)",
          c.obj_miss_scans, c.obj_keep_margin, c.obj_match_m, c.knock ? "ON" : "off", c.knock_speed, c.knock_gain,
          c.knock_lift, c.knock_max_dv, c.knock_ghost_ms, c.follow_ms, c.follow_scan_ms, c.drop_moved,
          c.drop_moved > 0 ? "" : " (never)");
    DLOGI("config dynbounds: ped parts %s (sv_set_ped_parts): nearest %d peds within %.0f m as %d body parts from "
          "their bones each tick (%d bone reads each), the others one %.2f m column capsule (model box height); part "
          "scale %.2f, %.0f kg a ped; peds sent as parts get no box",
          c.ped_parts ? "ON" : "off (ini dyn_ped_parts=0: boxes)", c.ped_bones_max, c.ped_bones_radius,
          pedshape::kBodyParts, pedshape::kBones, c.ped_radius, c.ped_part_scale, c.ped_mass);
    DLOGI("config 0.6.0: lists every %d ms while the skater or a car within 20 m moves > %.1f m/s; bodies sent %.0f ms "
          "ahead along their velocity, boxes grown by speed x %.2f s per end (max %.1f m)",
          c.scan_fast_ms, c.fast_speed, c.lookahead_s * 1000.0f, c.widen_s, c.widen_max);
    DLOGI("config: %s; nearest %d within %.0f m, lists re-read every %d ms, ped half width %.2f m, angular velocity %s, "
          "skitch grab points %s",
          c.on ? "on" : "OFF (ini world_dynamic=0)", c.max_bodies, c.radius, c.scan_ms, c.ped_half,
          c.angular ? "sent" : "not sent", c.skitch ? "on" : "off");
}

void set_enabled(bool on) { S().toggle = on; }
void set_ped_parts(bool on) { S().parts_toggle = on; }  // 2026-12-09 dynbounds
bool ped_parts_enabled() { return S().cfg.ped_parts && S().parts_toggle.load(); }
bool ped_parts_configured() { return S().cfg.ped_parts; }
bool keep_claimed(const vise::NativeHandle& h) {
    const auto it = S().tracks.find({h.lo, h.hi});
    return it != S().tracks.end() && it->second.keep == 1;
}

bool nearby(const vise::NativeHandle& player, bool peds, std::vector<vise::NativeHandle>& out) {
    out.clear();
    alignas(16) uint64_t buf[8] = {};
    vise::NativeCall c;
    c.push_handle(player);
    c.push_u64(reinterpret_cast<uint64_t>(buf));
    if (peds) c.push_i32(-1);
    if (!nat(peds ? nh::GET_PED_NEARBY_PEDS : nh::GET_PED_NEARBY_VEHICLES, c,
             peds ? "GET_PED_NEARBY_PEDS" : "GET_PED_NEARBY_VEHICLES"))
        return false;
    return read_array(buf, out, 128);
}

// 2026-12-09 nativebump2
void near_peds(const vise::Vec3& at, float radius, std::vector<NearPed>& out) {
    out.clear();
    if (!finite3(at)) return;
    for (const auto& kv : S().tracks) {
        const Track& t = kv.second;
        if (t.kind != kKindPed || !finite3(t.pos) || t.dist > 20.0f) continue;
        const float dx = t.pos.x - at.x, dy = t.pos.y - at.y, dz = t.pos.z - at.z;
        const float d = std::sqrt(dx * dx + dy * dy);
        if (d <= radius && std::fabs(dz) <= 1.5f) out.push_back({t.h, t.id, d, t.vel});
    }
}
// ---- 2026-12-09 dynobj --------------------------------------------------------------------------------------------
bool object_state(uint64_t model, const vise::Vec3& at, ObjInfo& out) {
    out = ObjInfo{};
    const Track* best = nullptr;
    float bd = 2.0f;
    for (const auto& kv : S().tracks) {
        const Track& t = kv.second;
        if (!t.obj || t.model != model) continue;
        const float d = dist3(t.pos, at);
        if (d < bd) bd = d, best = &t;
    }
    if (!best) return false;
    out.tracked = true;
    out.present = best->present;
    out.exact = best->exact;
    out.live = best->live;
    out.fallen = best->fallen;
    out.ghost = GetTickCount64() < best->ghost_until;
    out.id = best->id;
    out.drops = best->drops;
    out.dist = bd;
    return true;
}
void request_object_scan() { S().next_obj_scan = 0; }

// ---- 2026-12-09 vehicle-ragdoll -----------------------------------------------------------------------------------
void set_skater_velocity(const SvVec3& v) {
    State& s = S();
    s.sk_vel_prev = s.sk_vel;
    s.sk_vel = v;
}

void vehicle_contacts(ULONGLONG since, std::vector<VehContact>& out) {
    const State& s = S();
    out.clear();
    for (uint32_t k = 0; k < s.veh_count; ++k) {  // oldest first
        const VehContact& c = s.veh_ring[(s.veh_next + kVehRing - s.veh_count + k) % kVehRing];
        if (c.t >= since) out.push_back(c);
    }
}

bool nearest_vehicle(const SvVec3& p, float& dist, float& speed, uint32_t& id) {
    const State& s = S();
    bool any = false;
    dist = 1e9f;
    for (const auto& kv : s.tracks) {
        const Track& t = kv.second;
        if (t.kind != kKindVehicle) continue;
        const float dx = t.pos.x - p.x, dy = t.pos.y - p.y, dz = t.pos.z - p.z;
        const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d < dist) {
            dist = d;
            speed = t.speed;
            id = t.id;
            any = true;
        }
    }
    return any;
}
bool configured() { return S().cfg.on; }
bool enabled() { return S().cfg.on && S().toggle.load(); }

bool tick(const vise::NativeHandle& player, bool skating, HMODULE rt_mod, void* rt) {
    State& s = S();
    bind(rt_mod);
    const ULONGLONG now = GetTickCount64();
    const bool active = enabled() && skating && rt && player.valid();
    if (!active) {
        if (s.was_active) {
            s.was_active = false;
            DLOGI("off (%s): %zu tracked entities forgotten; %llu sends, %llu hit records, %llu impulses, %llu vanished",
                  !enabled() ? "toggle/ini" : "not skating", s.tracks.size(),
                  static_cast<unsigned long long>(s.total_sends), static_cast<unsigned long long>(s.total_hits),
                  static_cast<unsigned long long>(s.total_impulses), static_cast<unsigned long long>(s.total_vanished));
            for (auto& kv : s.tracks) keep_release(kv.second);  // 2026-12-09 keep cars: hand them back
            s.tracks.clear();
            s.by_id.clear();
            s.sent_keys.clear();  // 2026-12-09 entity bounds
            for (bsite::Site& st : s.sites) st.active = false, st.bound = 0, st.gen = 0;  // 2026-12-14 bridge sites
        }
        update_entity_rails(now, false);  // 2026-12-09 entity bounds: withdraw entity rails
        if (s.sent_nonzero && rt) {  // withdraw the bodies
            if (!send(rt, nullptr, 0)) return false;
        }
        if (s.parts_nonzero && rt) {  // 2026-12-09 dynbounds: withdraw the ped parts
            s.parts.clear();
            if (!send_parts(rt)) return false;
        }
        return true;
    }
    if (!s.was_active) {
        s.was_active = true;
        s.next_scan = 0;
        DLOGI("on: gathering vehicles and peds around the player");
    }
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    // Update every tracked entity; detect the ones that stopped existing.
    const vise::Vec3 me = coords(player);
    {  // 0.6.0: re-read the game's lists faster while the skater or a car within 20 m moves fast
        static vise::Vec3 prev{NAN, NAN, NAN};
        static ULONGLONG prev_t = 0;
        float my_speed = 0;
        if (finite3(prev) && finite3(me) && now > prev_t)
            my_speed = std::hypot(me.x - prev.x, me.y - prev.y) * 1000.0f / static_cast<float>(now - prev_t);
        prev = me;
        prev_t = now;
        bool fast = my_speed > s.cfg.fast_speed;
        for (const auto& kv : s.tracks)
            if (kv.second.kind == kKindVehicle && kv.second.dist < 20.0f && kv.second.speed > s.cfg.fast_speed) fast = true;
        const ULONGLONG every = static_cast<ULONGLONG>(fast ? std::min(s.cfg.scan_fast_ms, s.cfg.scan_ms) : s.cfg.scan_ms);
        if (s.next_scan > now + every) s.next_scan = now + every;  // speed-up takes effect at once
        if (now >= s.next_scan) {
            s.next_scan = now + every;
            if (fast) ++s.sec.fast_scans;
            scan(player, now);
        }
    }
    ebounds::begin_tick();  // 2026-12-09 entity bounds
    if (finite3(me)) sites_tick(me);  // 2026-12-14 (owner) bridge sites: reach + templates (no natives)
    {
        LARGE_INTEGER q0, q1;
        QueryPerformanceCounter(&q0);
        scan_props(me, now, rt);  // 2026-12-09 entity bounds; 2026-12-09 dynobj: identity, misses, nearest-first cap
        QueryPerformanceCounter(&q1);
        s.sec.pa_scan_us += qpc_us(q0, q1);  // 2026-12-11: the prop scan's own cost (all props, not only extras)
    }
    obj_follow_tick(now);   // 2026-12-09 dynobj: knocked props
    mover_tick(now);        // 2026-12-10 (user): movers re-found at their tier's cadence
    std::vector<Track*> nearby;
    for (auto it = s.tracks.begin(); it != s.tracks.end();) {
        Track& t = it->second;
        if (t.obj) {  // 2026-12-09 dynobj: a stale handle keeps the prop (last pose); scans decide when it is gone
            bool live = t.scanned == now;
            // 2026-12-10 (user): a fixed prop with a body is not re-checked between scans (read once)
            if (!live && !t.stale && t.h.valid() && !(t.tier == mover::kFixed && t.have_body)) {
                live = ent_bool(nh::DOES_ENTITY_EXIST, t.h, "DOES_ENTITY_EXIST");
                if (live) {  // a recycled handle would name another entity: the model must still match
                    vise::NativeCall mc;
                    mc.push_handle(t.h);
                    live = nat(nh::GET_ENTITY_MODEL, mc, "GET_ENTITY_MODEL") && mc.return_u64(0) == t.model;
                }
                t.stale = !live;
            }
            if (live) {
                const vise::Vec3 p = t.scanned == now ? t.pos : coords(t.h);
                if (finite3(p)) t.pos = p;
                else live = false, t.stale = true;
            }
            t.live = live;
            (live ? s.sec.o_live_ticks : s.sec.o_stale_ticks) += 1;
            t.dist = finite3(me) ? dist3(t.pos, me) : 1e9f;
            if (t.dist <= keep_reach(t)) nearby.push_back(&t);
            else t.why_absent = "out of range", t.promoted = false;  // 2026-12-11 bridge-static: its static copy goes too
            ++it;
            continue;
        }
        if (!ent_bool(nh::DOES_ENTITY_EXIST, t.h, "DOES_ENTITY_EXIST")) {
            if (t.dist <= s.cfg.vanish_near) {
                ++s.sec.vanished;
                ++s.total_vanished;
                const std::string touched = t.last_hit ? std::to_string(now - t.last_hit) + " ms ago" : "never";
                const std::string sent = t.sent ? "SENT to the runtime " + std::to_string(t.sent) + " times (last " +
                                                      std::to_string(now - t.last_sent) + " ms ago)"
                                                : "NEVER sent to the runtime";
                DLOGW("vanished: %s #%u (model %016llX) no longer exists; last seen %.1f m away at (%.1f, %.1f, %.1f) "
                      "moving %.1f m/s, first listed %llu ms ago, last listed %llu ms ago; %s; skater touched it %s (%u "
                      "hit records)",
                      kind_name(t.kind), t.id, static_cast<unsigned long long>(t.model), t.dist, t.pos.x, t.pos.y,
                      t.pos.z, t.speed, static_cast<unsigned long long>(now - t.first_listed),
                      static_cast<unsigned long long>(now - t.listed), sent.c_str(), touched.c_str(), t.hits);
            } else {
                ++s.sec.dropped;
            }
            s.by_id.erase(t.id);
            it = s.tracks.erase(it);
            continue;
        }
        t.pos = coords(t.h);
        if (finite3(t.pos) && finite3(me)) {
            const float dx = t.pos.x - me.x, dy = t.pos.y - me.y, dz = t.pos.z - me.z;
            t.dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        } else {
            t.dist = 1e9f;
        }
        if ((t.kind == kKindVehicle && s.cfg.keep_cars) || (t.kind == kKindPed && s.cfg.keep_peds)) {  // keep cars / peds
            if (t.keep == 0 && t.dist <= s.cfg.keep_radius) keep_claim(t);
            else if (t.keep == 1 && t.dist > s.cfg.keep_radius * 2.0f) keep_release(t);
        } else if (t.keep == 1) {
            keep_release(t);
        }
        if (t.dist > s.cfg.radius * 1.5f && now - t.listed > 3000) {  // far and no longer in the game's lists
            keep_release(t);
            ++s.sec.dropped;
            s.by_id.erase(t.id);
            it = s.tracks.erase(it);
            continue;
        }
        if (t.dist <= s.cfg.radius) nearby.push_back(&t);
        ++it;
    }
    std::sort(nearby.begin(), nearby.end(), [](const Track* a, const Track* b) { return a->dist < b->dist; });
    s.bodies.clear();
    s.sent_keys.clear();       // 2026-12-09 entity bounds
    int exact_tris = 0;        // 2026-12-09 entity bounds: template triangles in this send (nearest first)
    int exact_tris_obj = 0;    // 2026-12-09 dynobj2: props' template triangles (own budget)
    int exact_tris_mover = 0;  // 2026-12-10 (user): movers' template triangles (own budget)
    uint32_t veh = 0, peds = 0, exact = 0, objs = 0;
    s.parts.clear();             // 2026-12-09 dynbounds
    const bool parts_on = parts_active();
    int taken = 0, posed = 0;    // bodies + peds as parts (dyn_max), peds posed from bones (dyn_ped_bones_max)
    uint32_t ped_body = 0, ped_col = 0, ped_box = 0;
    // 2026-12-11: sv_set_dynamic_bodies refuses the whole call above 128 bodies. Cars / peds (dyn_max) and movers are
    // never dropped for it: plain props get what is left (nearest first).
    int props_left = 128 - s.cfg.max_bodies;
    for (const Track* t : nearby) props_left -= t->obj && t->tier == mover::kMover;
    uint32_t installed = 0;  // 2026-12-11 bridge-static: the runtime's installed area's host push (handover)
    auto ig = [&] { installed = s.installed_gen(rt); };
    if (s.installed_gen && !guarded(ig)) s.installed_gen = nullptr;
    for (Track* t : nearby) {
        const bool plain_prop = t->obj && t->tier != mover::kMover;
        if (plain_prop && props_left <= 0) continue;
        if (!t->obj && taken >= s.cfg.max_bodies) continue;  // 2026-12-09 dynobj: props have their own cap
        SvDynamicBody b{};
        if (t->obj) {  // 2026-12-09 dynobj: live pose, else the last body (stale handle)
            if (!obj_body(*t, b, now)) continue;
            promote_check(*t, now, rt);  // 2026-12-11 bridge-static: a still mover is static host world, not a body
            if (mover::body_leaves(t->promoted, t->static_gen, installed)) {
                static constexpr const char* kStatic = "static (in the host world while it stands still)";
                if (t->why_absent != kStatic)
                    DLOGI("mover #%u %s handed over: the runtime installed host push %u (static copy sent in push %u, "
                          "%llu ms after the promotion); dynamic body out of the send", t->id, ebounds::name_of(t->model),
                          installed, t->static_gen, static_cast<unsigned long long>(now - t->promoted_at));
                t->why_absent = kStatic;
                continue;
            }
        } else if (!make_body(*t, b)) {
            continue;
        }
        if (t->kind == kKindPed) {  // 2026-12-09 dynbounds: body parts / column instead of the box
            t->ped_shape = 0;
            if (parts_on) {
                const bool bones = posed < s.cfg.ped_bones_max && t->dist <= s.cfg.ped_bones_radius;
                t->ped_shape = build_ped_parts(*t, b, bones);
                posed += bones ? 1 : 0;
            }
            if (t->ped_shape) {
                (t->ped_shape == 1 ? ped_body : ped_col) += 1;
                ++taken;
                if (!t->sent) {
                    ++s.sec.first_sent;
                    s.sec.first_delay_ms_max = std::max(s.sec.first_delay_ms_max, static_cast<uint32_t>(now - t->first_listed));
                }
                ++t->sent;
                t->last_sent = now;
                ++peds;
                // 2026-12-09: the runtime treats ped parts as another skater's body (soft character contact, no solid
                // stop: "NPCs don't collide with the player at all"); the box goes through the solid triangle path.
                if (!s.cfg.ped_box_too) continue;
            } else {
                ++ped_box;
                ++taken;
            }
        } else if (!t->obj) {
            ++taken;
        }
        if (t->exact) {  // 2026-12-09 entity bounds: over the triangle budget the rest go as boxes
            const ebounds::Model* m = ebounds::model(t->model);
            const int n = mem_tris(t->model) ? mem_tris(t->model) : m ? static_cast<int>(m->n_tris) : 0;  // 2026-12-11
            // 2026-12-09 dynobj2: props have their own budget (bnd_tri_budget_props), cars / peds bnd_tri_budget
            // 2026-12-10 (user): movers have their own (bnd_tri_budget_movers: a bridge deck is ~8.5k triangles)
            const bool mv = t->obj && t->tier == mover::kMover;
            int& used = mv ? exact_tris_mover : t->obj ? exact_tris_obj : exact_tris;
            const int budget = mv ? s.cfg.tri_budget_movers : t->obj ? s.cfg.tri_budget_props : ebounds::cfg().tri_budget;
            if (used + n > budget) {
                t->exact = false;
                b.model_hash = 0;
                ++s.sec.over_budget;
                if (t->obj) ++s.sec.o_over_budget;
                // 2026-12-11 (user, drawbridge): a mover's box is a solid block (a deck leaf's reaches 1.2 m above
                // the road and over the seam): the rider stood on it / was pushed into the deck. Say so once.
                if (mv && !t->budget_warned) {
                    t->budget_warned = true;
                    DLOGW("mover #%u %s sent as its BOX: %d + %d triangles over bnd_tri_budget_movers=%d (raise it)",
                          t->id, ebounds::name_of(t->model), used, n, budget);
                }
            } else {
                used += n;
                if (t->extra) {  // 2026-12-11 bnd_props_all
                    s.sec.pa_tris_sum += static_cast<uint32_t>(n);
                    if (s.pa_logged.insert(t->model).second)  // (user) grow the skip list from these
                        DLOGI("props_all first load: %s (%016llX) #%u at (%.1f, %.1f, %.1f): shape from %s, %d triangles, "
                              "archetype flags %08X", ebounds::name_of(t->model), static_cast<unsigned long long>(t->model),
                              t->id, t->pos.x, t->pos.y, t->pos.z, mem_tris(t->model) ? "GTA memory" : "file template",
                              n, s.pa_flags.count(t->model) ? s.pa_flags[t->model] : 0u);
                }
                ++exact;
                if (own_shape(*t) && b.model_hash) b.model_hash = t->inst_key;  // 2026-12-11: damaged fragment's own shape
            }
        }
        // 2026-12-11 (user): an extra never goes as a box: no shape (yet), or over budget = no collision
        if (t->extra && !t->exact) {
            note_unknown_shape(*t);
            continue;
        }
        objs += t->kind == kKindObject;
        props_left -= plain_prop;
        if (t->extra) s.sec.pa_sent_sum += 1;
        s.bodies.push_back(b);
        // 2026-12-09 dynobj2: props are keyed by identity, not by handle. The handle here made every lookup through
        // sent_keys miss them [game 15:39: benches drawn as red boxes, no green layer, no bench rails]
        s.sent_keys.push_back(t->obj ? t->key : std::pair<uint64_t, uint64_t>{t->h.lo, t->h.hi});
        if (!t->sent) {  // 0.6.0: how long from the first listing to the first send
            ++s.sec.first_sent;
            s.sec.first_delay_ms_max = std::max(s.sec.first_delay_ms_max, static_cast<uint32_t>(now - t->first_listed));
        }
        ++t->sent;
        t->last_sent = now;
        t->sent_tick = now;  // 2026-12-09 dynobj
        if (t->kind != kKindObject) (t->kind == kKindVehicle ? veh : peds) += 1;  // 2026-12-09 dynobj: props were counted as peds
    }
    obj_presence(now);  // 2026-12-09 dynobj: present / absent transitions per prop (the flicker proof)
    const uint32_t n = static_cast<uint32_t>(s.bodies.size());
    if (!send(rt, s.bodies.empty() ? nullptr : s.bodies.data(), n)) return false;
    if ((!s.parts.empty() || s.parts_nonzero) && !send_parts(rt)) return false;  // 2026-12-09 dynbounds
    s.sec.ped_body_sum += ped_body;
    s.sec.ped_col_sum += ped_col;
    s.sec.ped_box_sum += ped_box;
    s.sec.parts_sum += static_cast<uint32_t>(s.parts.size());
    s.sec.bodies_sum += n;
    s.sec.bodies_max = std::max(s.sec.bodies_max, n);
    s.sec.veh_sum += veh;
    s.sec.ped_sum += peds;
    s.sec.exact_sum += exact;                                  // 2026-12-09 entity bounds
    s.sec.exact_tris_sum += static_cast<uint32_t>(exact_tris);
    s.sec.obj_sum += objs;
    update_entity_rails(now, true);
    try {
        log_hits_and_impulses(now, rt);
    } catch (int) {
        return false;
    }
    QueryPerformanceCounter(&t1);
    const double us = qpc_us(t0, t1);
    s.sec.us_sum += us;
    s.sec.us_max = std::max(s.sec.us_max, us);
    ++s.sec.ticks;
    if (now >= s.next_log) {
        s.next_log = now + 1000;
        const Sec& c = s.sec;
        const double tk = c.ticks ? c.ticks : 1;
        {  // 2026-12-11 live stats: the same counters, with or without log_verbose
            stats::Rec& r = stats::cur();
            r.have_dyn = true;
            r.d_scans = c.scans, r.d_veh = c.listed_veh, r.d_peds = c.listed_ped;
            r.d_tracked = static_cast<uint32_t>(s.tracks.size()), r.d_listed = c.objects_listed;
            r.d_oscans = c.o_scans, r.d_ofail = c.o_scan_fail, r.d_mreads = c.m_reads, r.d_mlost = c.m_lost;
            r.d_bodies = c.bodies_sum / tk, r.d_props = c.obj_sum / tk, r.d_us_avg = c.us_sum / tk, r.d_us_max = c.us_max;
            r.pa_on = ebounds::cfg().props_all != 0;  // 2026-12-11 bnd_props_all
            r.pa_seen = c.pa_seen, r.pa_excluded = c.pa_excluded, r.pa_refused = c.pa_refused, r.pa_new = c.pa_new, r.pa_dropped = c.pa_dropped;
            r.pa_bodies = c.pa_sent_sum / tk, r.pa_tris = c.pa_tris_sum / tk, r.pa_scan_us = c.pa_scan_us;
        }
        if (ebounds::cfg().props_all)
            DLOGI("1 s bnd_props_all=%s: %u candidates scanned, %u excluded (ours / attached / no collision), %u refused "
                  "(plants, trees off, skip list, cover flags, or flags not read yet), %u loaded, %u unloaded | avg %.1f "
                  "extra bodies, %.0f triangles (no boxes) | prop scans %.0f us this second; dynamic tick avg %.0f us, "
                  "max %.0f | unknown-shape models %zu",
                  ebounds::cfg().props_all == 1 ? "all" : "cover", c.pa_seen, c.pa_excluded, c.pa_refused, c.pa_new,
                  c.pa_dropped, c.pa_sent_sum / tk, c.pa_tris_sum / tk, c.pa_scan_us, c.us_sum / tk, c.us_max,
                  s.ledger.size());
        ledger_flush(now);  // 2026-12-11: at most every 30 s, only when changed
        if (s.cfg.log_verbose) {
        DLOGI("1 s: %u list reads (game listed %u vehicles, %u peds%s), %zu tracked | sent %u times, avg %.1f bodies "
              "(%.1f vehicles, %.1f peds), max %u; accepted %u, rejected %u (last %u -> %u) | skipped: %u in vehicles, "
              "%u dead, %u bad | hit records %u, impulses %u, vanished %u, dropped %u | %u fast list reads, %u newly "
              "sent (max %u ms from first listing) | %.0f us per tick avg, %.0f max",
              c.scans, c.listed_veh, c.listed_ped, c.list_fail ? ", SOME LISTS UNREADABLE" : "", s.tracks.size(),
              c.sends, c.bodies_sum / tk, c.veh_sum / tk, c.ped_sum / tk, c.bodies_max, c.accepted_calls,
              c.rejected_calls, s.last_sent, s.last_ret, c.skipped_in_vehicle, c.skipped_dead, c.skipped_bad,
              c.hit_records, c.impulses, c.vanished, c.dropped, c.fast_scans, c.first_sent, c.first_delay_ms_max,
              c.us_sum / tk, c.us_max);
        if (s.cfg.keep_cars || s.cfg.keep_peds) {  // 2026-12-09 keep cars / peds
            DLOGI("1 s keep cars + peds (radius %.0f m): claimed %u (read back as mission entity), claim failed %u, released "
                  "%u, left alone (already mission) %u, held now %u; totals claimed %llu released %llu",
                  s.cfg.keep_radius, g_keep.claimed, g_keep.claim_failed, g_keep.released, g_keep.foreign,
                  held_now(), static_cast<unsigned long long>(g_keep.total_claimed),
                  static_cast<unsigned long long>(g_keep.total_released));
        }
        if (ebounds::cfg().on)  // 2026-12-09 entity bounds
            DLOGI("1 s exact: avg %.1f bodies with exact templates (%.0f triangles), %.1f props (object scan listed %u), "
                  "%u sends over the triangle budget, %zu entity rails; unlisted movers seen %zu",
                  c.exact_sum / tk, c.exact_tris_sum / tk, c.obj_sum / tk, c.objects_listed, c.over_budget, s.rails_count,
                  s.unlisted.size());
        if (ebounds::cfg().on && ebounds::cfg().props) {  // 2026-12-09 dynobj: prop identity / presence / knocks
            uint32_t tracked = 0, fallen = 0, marked = 0;
            for (const auto& kv : s.tracks)
                if (kv.second.obj) ++tracked, fallen += kv.second.fallen, marked += kv.second.marked;
            DLOGI("1 s objects: %u tracked (%u marked models, %u fallen) | %u full scans (%u failed) found %u: matched %u by "
                  "handle + %u by place, %u new, %u over bnd_props_max | %u scan misses, dropped %u (missed %d scans) + %u "
                  "(out of range) | avg %.1f props sent; handle live %u / stale %u prop-ticks, %u sends from the last pose | "
                  "present->absent %u (unexpected), absent->present %u; session %llu / %llu | knocks %u, slow contacts %u, "
                  "knock failures %u, follow scans %u, fallen %u | dynobj2: %u nearer props took a far one's slot, %u prop "
                  "sends as boxes over bnd_tri_budget_props",
                  tracked, marked, fallen, c.o_scans, c.o_scan_fail, c.o_found, c.o_by_handle, c.o_by_place, c.o_new,
                  c.o_capped, c.o_missed, c.o_drop_miss, s.cfg.obj_miss_scans, c.o_drop_range, c.o_sent_sum / tk,
                  c.o_live_ticks, c.o_stale_ticks, c.o_reused, c.o_p2a, c.o_a2p,
                  static_cast<unsigned long long>(s.total_p2a), static_cast<unsigned long long>(s.total_a2p), c.o_knocks,
                  c.o_slow, c.o_knock_fail, c.o_follow_scans, c.o_fallen, c.o_evicted, c.o_over_budget);
            DLOGI("1 s movers: %u re-finds (%u lost) | fixed props: %u sends from the read-once pose | knocks refused "
                  "(mover / fixed / over react_knock_max_m): %u",
                  c.m_reads, c.m_lost, c.f_reused, c.k_guarded);
            uint32_t on = 0, emit = 0, dyn = 0, bound = 0;  // 2026-12-14 (owner) bridge sites
            for (const bsite::Site& st : s.sites)
                if (st.active) ++on, emit += site_emits(st), dyn += st.dyn, bound += st.bound != 0;
            DLOGI("1 s bridges: %u sites active (%u static in the host world, %u dynamic, %u bound to an entity) | %u site "
                  "scans found %u entities the full scan missed | %u full scans at the 256 cap (most items lost; last at "
                  "%.1f, %.1f)",
                  on, emit, dyn, bound, c.site_scans, c.site_found, c.o_scan_capped, c.capped_at.x, c.capped_at.y);
        }
        if (s.cfg.ped_parts)  // 2026-12-09 dynbounds
            DLOGI("1 s peds: %s; avg %.1f peds as body parts, %.1f as columns, %.1f as boxes, %.1f parts; "
                  "sv_set_ped_parts %u calls, %u rejected (last %u -> %u); bone sets refused: %u not finite, %u far, "
                  "%u limb, %u trunk; %u peds without the bones; bone reads %.0f us per tick avg, %.0f max per ped",
                  parts_active() ? "parts ON" : (s.parts_off ? "parts OFF (runtime refused)" : !s.set_parts ? "parts OFF (no export)" : "parts off (menu)"),
                  c.ped_body_sum / tk, c.ped_col_sum / tk, c.ped_box_sum / tk, c.parts_sum / tk, c.parts_calls,
                  c.parts_rejected, s.parts_last_sent, s.parts_last_ret, c.bone_rejects[1], c.bone_rejects[2],
                  c.bone_rejects[3], c.bone_rejects[4], c.no_bones, c.bones_us_sum / tk, c.bones_us_max);
        }
        g_keep.claimed = g_keep.claim_failed = g_keep.released = g_keep.foreign = g_keep.held = 0;
        s.total_hits += c.hit_records;
        s.total_impulses += c.impulses;
        s.sec = {};
    }
    return true;
}

void boxes(std::vector<SvBox>& out, int which) {  // 0.8.0 collision view
    const State& s = S();
    for (size_t i = 0; i < s.bodies.size(); ++i) {
        if (which != 0) {  // 2026-12-09 debuglegend: cars / peds vs props
            const auto kt = i < s.sent_keys.size() ? s.tracks.find(s.sent_keys[i]) : s.tracks.end();
            const bool obj = kt != s.tracks.end() && kt->second.kind == kKindObject;
            if (obj != (which == 2)) continue;
        }
        if (s.bodies[i].model_hash != 0 && ebounds::cfg().on && ebounds::cfg().view && i < s.sent_keys.size()) {
            auto it = s.tracks.find(s.sent_keys[i]);  // 2026-12-09 entity bounds: exact ones are drawn by exact_lines
            // 2026-12-11: a memory-only shape (no template edges to draw) keeps its box in the view
            if (it != s.tracks.end() && it->second.exact && ebounds::model(it->second.model)) continue;
        }
        out.push_back(s.bodies[i].fallback);
    }
}

// 2026-12-09 entity bounds: the exact templates sent last, as world-space edges (bnd_view_max_lines at most).
void exact_lines(const std::function<void(const float a[3], const float b[3])>& line, int which) {
    const State& s = S();
    const ebounds::Cfg& bc = ebounds::cfg();
    if (!bc.on || !bc.view) return;
    int left = bc.view_max_lines;
    for (size_t i = 0; i < s.bodies.size() && i < s.sent_keys.size() && left > 0; ++i) {
        auto it = s.tracks.find(s.sent_keys[i]);
        if (it == s.tracks.end() || !it->second.exact || !it->second.axes_ok) continue;
        if (which != 0 && (it->second.kind == kKindObject) != (which == 2)) continue;  // 2026-12-09 debuglegend
        const ebounds::Model* m = ebounds::model(it->second.model);
        if (!m) continue;
        for (size_t e = 0; e + 6 <= m->edges.size() && left > 0; e += 6, --left) {
            float a[3], b[3];
            to_world(it->second, &m->edges[e], a);
            to_world(it->second, &m->edges[e + 3], b);
            line(a, b);
        }
    }
}

// 2026-12-09 dynbounds: wireframes of the ped parts sent last.
void ped_part_lines(const std::function<void(const float a[3], const float b[3])>& line) {
    for (const SvPedPart& p : S().parts) pedshape::wire(p, line);
}

void log_stats(const char* why) {
    State& s = S();
    uint32_t veh = 0, peds = 0, bones = 0;
    for (const auto& kv : s.tracks) {
        (kv.second.kind == kKindVehicle ? veh : peds) += 1;
        bones += kv.second.bone >= 0;
    }
    DLOGI("stats (%s): %s, %s; tracked %u vehicles (%u with bumper_r) + %u peds, %zu models measured; last send %u -> "
          "%u; totals %llu sends, %llu hit records, %llu impulses, %llu vanished; exports set %d hits %d impulses %d",
          why, enabled() ? "ON" : (configured() ? "off (menu)" : "OFF (ini)"), s.was_active ? "active" : "idle", veh,
          bones, peds, s.dims.size(), s.last_sent, s.last_ret, static_cast<unsigned long long>(s.total_sends),
          static_cast<unsigned long long>(s.total_hits), static_cast<unsigned long long>(s.total_impulses),
          static_cast<unsigned long long>(s.total_vanished), s.set_bodies != nullptr, s.get_hits != nullptr,
          s.get_impulses != nullptr);
    ebounds::log_stats(why);  // 2026-12-09 entity bounds
    DLOGI("ped parts (%s): %s; last call %u parts -> %u, %llu calls; %zu ped models checked for bones",  // dynbounds
          why, parts_active() ? "ON" : (!s.cfg.ped_parts ? "OFF (ini)" : s.parts_off ? "OFF (runtime refused)" : !s.set_parts ? "OFF (no export)" : "off (menu)"),
          s.parts_last_sent, s.parts_last_ret, static_cast<unsigned long long>(s.parts_total_calls), s.bones_ok.size());
    for (const auto& kv : s.tracks) {
        const Track& t = kv.second;
        if (t.dist > 15.0f) continue;
        DLOGI("  %s #%u model %016llX at %.1f m, bone %d, %u hit records%s%s", kind_name(t.kind), t.id,
              static_cast<unsigned long long>(t.model), t.dist, t.bone, t.hits,
              t.kind != kKindPed ? "" : t.ped_shape == 1 ? ", body parts" : t.ped_shape == 2 ? ", column" : ", box",
              t.kind == kKindPed && t.ped_reject ? (std::string(" (bones refused: ") + pedshape::reject_name(t.ped_reject) + ")").c_str() : "");
    }
}

}  // namespace dynamic
