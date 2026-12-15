// vise-skate: cars and peds as solid bodies for the runtime (2026-12-08, 0.4.0-exp).
// See code/brain/world/skate/PORT.md section 13 (exact templates: section 35b; vehicle-contact ring for the
// vehicle-only ragdoll handoff: section 38); the whole collision pipeline: code/brain/world/skate/COLLISION.md.
//
// While skating, nearby vehicles and peds (PED::GET_PED_NEARBY_VEHICLES / GET_PED_NEARBY_PEDS on the player, a
// GC-managed script array, re-read every dyn_scan_ms; never GET_CLOSEST_*) are sent each tick with
// sv_set_dynamic_bodies as SvDynamicBody records: entity origin + model axes (GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS
// of the unit axes for vehicles, heading for peds), a fallback oriented box from GET_MODEL_DIMENSIONS (flag 1 = the
// runtime may use the box: there are no exact GTA VI templates), velocities, and for vehicles the bumper_r bone as
// the skitch grab point. The runtime turns each into 12 box triangles in Skate's dynamic collision (vehicles also as
// kinematic contact proxies). Hits (sv_get_dynamic_hits) and impulses (sv_get_dynamic_impulses) are logged and
// (2026-12-09 reactions, 0.9.0) handed to reactions.cpp: peds ragdoll + push, cars get Skate's impulse.
//
// 2026-12-09 entity bounds (entity_bounds.hpp): bodies whose model has an exact template (fragment bound decoded
// offline into plugins/skate/cache/bounds, copied to the runtime's prop-models folder at start) are sent with their model key and
// collide with their real shape; the others are sent with model 0 (the box, no runtime lookup). Nearby props with a
// template (barriers, dividers, cones, bollards) join as kind 2 from an itemset object scan. Grind lips of still
// entities go to world_rails as live rails (kind 3).
//
// Also watches for the user's "cars/peds disappear" report: a tracked body whose handle stops existing while it was
// near is logged as "vanished" with its last distance and whether the skater touched it.
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <functional>
#include <string>
#include <vector>

namespace dynamic {

// Plugin entry (no natives): ini keys world_dynamic / dyn_*.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

void set_enabled(bool on);  // menu toggle (atomic only)
bool enabled();             // toggle && ini
bool configured();          // ini world_dynamic

// Tick. `skating`: runtime ACTIVE. `rt_mod` / `rt`: the runtime DLL and its handle (null: not live). Returns false
// when a runtime call faulted (the caller switches the runtime off).
bool tick(const vise::NativeHandle& player, bool skating, HMODULE rt_mod, void* rt);

// Menu "World stats (logged)".
void log_stats(const char* why);

// 2026-12-11 (user, drawbridge) bridge-static: a mover still for dyn_mover_static_ms leaves the dynamic send and goes
// into the static host world (its file template at the pose of then); its first pose change brings it back at once.
// push_host_world appends the promoted triangles (push kind `kind`, no natives) and notes static_sig() of that
// compose; push_finish calls static_sent(sig, push generation) once the runtime has that set (sent, or the same set
// as the last push). static_push_due() is true (every 250 ms) while the promoted set differs from the one the runtime
// took: the caller pushes the host world ("movers", urgent). The dynamic body leaves only once the runtime installed
// an area of that generation (sv_installed_host_generation, mover::body_leaves).
uint32_t append_static(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds, uint8_t kind);
uint64_t static_sig();
void static_sent(uint64_t sig, uint32_t gen);
bool static_push_due(ULONGLONG now);
// 0.8.0: the boxes sent last (fallback boxes of the tracked bodies), for the collision view.
// 2026-12-09 entity bounds: bodies sent with an exact template are left out (drawn by exact_lines).
// 2026-12-09 debuglegend: which = 0 all, 1 cars / peds only, 2 props (kind 2) only (Debug rows draw them apart).
void boxes(std::vector<SvBox>& out, int which = 0);
// 2026-12-09 entity bounds: edges of the exact templates sent last, world space (ini bnd_view / bnd_view_max_lines).
void exact_lines(const std::function<void(const float a[3], const float b[3])>& line, int which = 0);

// 2026-12-09 dynbounds (PORT.md section 47): peds as body parts through sv_set_ped_parts instead of boxes. The nearest
// dyn_ped_bones_max peds within dyn_ped_bones_radius get 14 capsules / rounded boxes posed from 17 live bones
// (GET_PED_BONE_COORDS) each tick; the others one vertical capsule as tall as their model box. Peds sent as parts get
// no box (as SK8V's GTA V host). ini dyn_ped_parts (default 1); menu toggle (atomic only). The runtime refusing three
// calls in a row switches parts off for the session (boxes again).
void set_ped_parts(bool on);
bool ped_parts_enabled();     // ini && toggle
bool ped_parts_configured();  // ini dyn_ped_parts
// Wireframes (world space) of the ped parts sent last, for the collision view / HUD.
void ped_part_lines(const std::function<void(const float a[3], const float b[3])>& line);

// 2026-12-09 vehicle-ragdoll: every runtime contact on a tracked VEHICLE (sv_get_dynamic_hits record or
// sv_get_dynamic_impulses record whose body has kind 0 = vehicle; peds and kind-2 props are never listed) is kept in a
// short ring with the car's velocity and the skater's velocity of this tick and the previous one, so the bail handoff
// (plugin_entry.cpp namespace bail) can tell a Skate wipeout caused by a car from one caused by anything else.
struct VehContact {
    ULONGLONG t = 0;           // GetTickCount64 when the plugin read the record
    uint32_t id = 0;           // tag id (28 bits)
    uint64_t model = 0;
    bool impulse = false;      // false = hit record (point + normal), true = impulse record (point + J)
    SvVec3 point{}, normal{};  // hit: the runtime's contact normal (GTA world, sign unknown); impulse: J / |J|
    float impulse_ns = 0;      // |J| (impulse records only)
    vise::Vec3 car_vel{};      // GET_ENTITY_VELOCITY of the car at its last make_body
    SvVec3 sk_vel{}, sk_vel_prev{};  // skater velocity (SvOutput::velocity) this tick / the previous tick
};
// Each tick before tick(): the skater's velocity (SvOutput::velocity, GTA world m/s; NaN = unknown).
void set_skater_velocity(const SvVec3& v);
// Vehicle contacts read at or after `since` (oldest first), at most the ring size (256).
void vehicle_contacts(ULONGLONG since, std::vector<VehContact>& out);
// Nearest tracked vehicle to `p` (origin distance) for the bail log: false when none is tracked.
bool nearest_vehicle(const SvVec3& p, float& dist, float& speed, uint32_t& id);

// 2026-12-09 keep cars / peds: true for an entity this tracker made a mission entity (reactions still push it)
bool keep_claimed(const vise::NativeHandle& h);
// The game's nearby vehicles or peds around `player` (GET_PED_NEARBY_VEHICLES / _PEDS, 32 each, about 50-66 m), read
// now as the body scan reads them. False when the native failed or its array was unreadable.
bool nearby(const vise::NativeHandle& player, bool peds, std::vector<vise::NativeHandle>& out);

// 2026-12-09 nativebump2: tracked peds whose origin is within `radius` m of `at` horizontally and 1.5 m vertically
// (positions / velocities of this tick's update; no natives). For the bump tier's proximity check (reactions.cpp).
struct NearPed {
    vise::NativeHandle h{};
    uint32_t id = 0;
    float dist = 0;   // horizontal
    vise::Vec3 vel{};
};
void near_peds(const vise::Vec3& at, float radius, std::vector<NearPed>& out);
// 2026-12-09 dynobj (notes/2026-12-09-dynamic-objects.md). Props (kind 2) are tracked by identity (model + place), not
// by handle: an object handle from the itemset scan stops resolving 1-2 ticks after the scan (DOES_ENTITY_EXIST false),
// which used to erase the body every tick after a scan and re-create it (new id) at the next scan every bnd_props_ms:
// the collision flickered. Now a stale handle keeps the body at its last pose until a scan refreshes the handle; an
// object is dropped only after dyn_obj_miss_scans scans that should have seen it did not, or out of range
// (bnd_props_radius + dyn_obj_keep_margin). Fast hits knock props over (SET_ENTITY_DYNAMIC + ACTIVATE_PHYSICS +
// APPLY_FORCE_TO_ENTITY, then follow scans keep the collision on the moving prop; ini dyn_obj_knock_*).
struct ObjInfo {
    bool tracked = false, present = false, exact = false, live = false, fallen = false, ghost = false;
    uint32_t id = 0, drops = 0;
    float dist = 0;  // metres from `at` to the tracked pose
};
// The tracked object of `model` nearest to `at` (within 2 m). No natives.
bool object_state(uint64_t model, const vise::Vec3& at, ObjInfo& out);
// The next tick runs the full object scan (a model was just marked as solid).
void request_object_scan();
}  // namespace dynamic
