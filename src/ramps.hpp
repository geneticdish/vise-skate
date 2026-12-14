// vise-skate: placeable ramps, ledges and rails on the street (2026-12-09 ramps).
// See code/brain/world/skate/PORT.md section 42 and code/brain/world/skate/notes/2026-12-09-ramps.md; the host-world
// layer order (ramps = push kind 10): code/brain/world/skate/COLLISION.md section 2.
//
// Models: ramp_models.bin, read at startup (skate_data.cpp; 2026-12-09 runtime-data, no longer compiled in), generated
// by tools/gen/gen_skate_ramp_models.py: GTA VI props (racing ramps, bench, boxes, jersey barrier, picnic table, rails,
// ...) with their exact collision decoded offline from each model's own phBound (model space, wound outward / up-facing;
// rail top bars as boxes). Without the file: no models, ramps off (enabled() false, models_missing() true).
//
// Placement (skate menu > Ramps, tick): the chosen model is placed `ramps_place_dist` in front of the player, its
// forward axis (ramps: the way they rise) along the player's facing, centred on that line, on GET_GROUND_Z under its
// origin. Rotate / Remove act on the nearest placement within 25 m; Clear all removes every one. Saved to
// <plugin dir>\skate\ramps.json (ramps_store.hpp) at every change.
//
// Entities: REQUEST_MODEL -> HAS_MODEL_LOADED -> CREATE_OBJECT_NO_OFFSET through board.cpp's task-token create path
// (board::spawn_*), one create at a time, nearest first, for placements within ramps_stream_in; then mission entity,
// exact origin + heading, frozen, collision left on (GTA's own collision for the player on foot / cars). Deleted
// beyond ramps_stream_out. Existence + model checked every ramps_check_ms: an entity that is gone (the elected script
// program changed, a cleanup) is created again. Unload: natives can't run, the entities are logged and left.
//
// Collision for Skate: STATIC host-world triangles (not dynamic bodies). For each live ramp within ramps_world_radius
// the model's triangles are transformed by the entity's read-back axes (GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS of the
// unit axes: the same frame GTA draws it with) and appended in push_host_world (kind 10), after the live / baked
// triangles that the sampler or a bake raised over the ramp's footprint are dropped and a ground apron (footprint +
// ramps_clear_margin, corner heights probed once) fills the gap. Why static: the runtime's rail finder (rails.rs) runs
// on static triangles only, so ramp lips, box edges and rail tops become grindable with no extra data; ramps don't
// move; no dependence on the runtime's per-model template cache (a miss is cached for the session); no share of the
// dynamic-body triangle budget.
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ramps {

constexpr uint8_t kPushKind = 10;  // host-world push kind (collision view colour 10, pink; "auto" layer)

// Plugin entry (no natives): ini block "2026-12-09 ramps", ramps.json.
void init(const vise_host_api_v1* host, const std::wstring& ini_path, const std::wstring& skate_dir);
bool enabled();
bool models_missing();  // 2026-12-09 runtime-data: ramp_models.bin missing / invalid (the Ramps page says "run Setup")

// Tick (natives). `ped` = the player; (qx, qy) = the skater (riding) or the player (on foot): collision is emitted
// for ramps within ramps_world_radius of it. Returns true when the emitted collision changed (a push is due).
bool tick(const vise::NativeHandle& ped, float qx, float qy);

// push_host_world, after every other non-rail source (no natives): drops triangles raised over a live ramp's
// footprint, appends the ramps' triangles + aprons (kinds kPushKind). Returns the triangles appended.
using SurfaceTest = bool (*)(const std::vector<SvHostTri>&,size_t,size_t,float,float,float*,float);
bool supports(float x,float y,float max_z,float* z,SurfaceTest test);
uint32_t append(std::vector<SvHostTri>& all, std::vector<uint8_t>& kinds);

// ---- skate menu (skate_ui.cpp; tick) ----
int model_count();
const char* model_display(int i);
const char* model_id(int i);
int model_selected();
void select_model(int i);  // saved in ramps.json
int placed_count();
enum class Op { place, rotate, remove, clear };
void request(Op op);  // runs in the next ramps::tick (same tick when called from the skate menu)

void log_stats(const char* why);
void shutdown();  // no natives: logs the entities left

// ---- 2026-12-09 forge: the park editor (forge.cpp) works on the same placements (tick only unless noted) ----
// Palette categories (generated with the models: Ramps, Rails, Ledges & blocks, Bowls / pipes, Park pieces, Misc).
int category_count();                     // no natives
const char* category_name(int c);         // no natives
int model_category(int m);                // no natives
float model_z_lift(int m);                // origin height above the probed ground on placement (no natives)
void model_box(int m, float lo[3], float hi[3]);  // collision bbox, model space (no natives)
void model_fwd(int m, int& axis, int& sign);      // the axis lined up with a facing (no natives)

struct Info {
    uint32_t id = 0;
    int model = -1;
    float x = 0, y = 0, z = 0, h = 0;  // entity origin, heading (radians)
    float scale = 1.0f;
    float pitch = 0, roll = 0;         // 2026-12-09 forge2: tilt (radians; SET_ENTITY_ROTATION order 2 x / y)
    bool live = false, held = false, failed=false;
    vise::NativeHandle ent{};
};
// New placement at an exact origin / heading (radians). Created by the normal spawn path (nearest first within
// ramps_stream_in of the stream centre). Saved. Returns its id, 0 when refused (ramps_max, bad model).
uint32_t add(int model, float x, float y, float z, float h, const char* why);
bool info(uint32_t id, Info& out);
// Moves a placement (the live entity at once). A held placement is left out of Skate's collision and its GTA
// collision is off; set_held(false) re-reads its frame (collision pushed again) and saves.
bool move(uint32_t id, float x, float y, float z, float h);
void set_held(uint32_t id, bool held);
// 2026-12-09 forge2: tilt a placement (radians, x = pitch, y = roll about the model's own axes, order 2 with the
// heading). Same rules as move (held: no save / no collision until released).
bool set_scale(uint32_t id, float scale);
bool set_tilt(uint32_t id, float pitch, float roll);
void set_alpha(uint32_t id, int alpha);  // SET_ENTITY_ALPHA on the live entity; < 0 = RESET_ENTITY_ALPHA
bool remove(uint32_t id, const char* why);
void clear_all(const char* why);
// The placement aimed at: `hit_ent` (shape-test entity) if it is one of ours, else the one whose footprint (+0.5 m)
// holds the hit point, else the nearest centre within `radius` of it. 0 = none.
uint32_t pick(float x, float y, float z, const vise::NativeHandle& hit_ent, float radius);
bool owns_entity(const vise::NativeHandle& h);  // a live placement's entity (world_dynamic skips it); no natives
// Streaming centre override (the editor camera); off = the player.
void set_stream_center(bool on, float x, float y);
// Layouts: <plugin dir>\skate\layouts\layout<slot>.json, the ramps.json format. load replaces every placement.
bool layout_save(int slot);
bool layout_load(int slot);
bool layout_exists(int slot);  // no natives


}  // namespace ramps
