// vise-skate: exact collision shapes for cars and dynamic props (2026-12-09 entity bounds).
// See code/brain/world/skate/PORT.md section 35b ("Exact entity bounds") and
// code/brain/world/skate/notes/2026-12-09-entity-bounds.md; the template / index formats and how to add a model:
// code/brain/world/skate/COLLISION.md sections 3.2 and 5.
//
// Path (offline, verified statically and against the runtime's own log): a model key from GET_ENTITY_MODEL is the
// archive entry name64 of `<model>.zft`; that fragment embeds the model's phBound composite (zbn.py layout + type 8
// wheel discs). code/tools/re/gen_skate_entity_bounds.py decodes it, rebuilds the convex pieces, simplifies to a
// triangle budget, derives grind lips and writes, per model key, into plugins\skate\cache\bounds\:
//   <key64 %016X>.svwc   SVWC v2 raw triangles (model space; the runtime's svwc::Cache::read_all format)
//   <key64 %016X>.rails  grind lips (model space), one "ax ay az bx by bz" per line
//   index.tsv            key, low32, name, class (vehicle / prop / object), counts, bbox
// No game memory is read: the bound in memory (entity -> phInst -> archetype -> phBound) is not mapped for 1.0.2.1's
// ECS entities, while the file path is the same data the game loads (see the brain note).
//
// This module (no natives except the object scan):
// - init: reads the index, copies every <key64>.svwc to the runtime's template folder
//   (<world_cache with extension "prop-models">\<low32 %08x>.svwc, dynamic.rs Templates) before the runtime meets a
//   model, so the runtime loads exact shapes by itself. Low-32 collisions are skipped (logged).
// - model(key): the template (triangles, unique edges for the collision view, rails, bbox), read lazily from the
//   cache folder (a few files per tick at most).
// - note_missing: models met without a template go to cache\bounds\wanted.txt (once each); the generator reads it.
// - scan_objects (tick): nearby objects through the story scripts' itemset enumeration (CREATE_ITEMSET ->
//   _GET_ENTITIES_NEAR_POINT(type 3) -> GET_INDEXED_ITEM_IN_ITEMSET -> _GET_ENTITY_FROM_ITEM -> DESTROY_ITEMSET).
#pragma once

#include <vise.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <Windows.h>

#include <cstdint>
#include <string>
#include <unordered_set>
#include <vector>

namespace ebounds {

enum Class : uint8_t { kVehicle = 0, kProp = 1, kObject = 2 };

struct Rail {
    float a[3], b[3];
};

struct Model {
    uint64_t key = 0;
    std::string name;
    uint8_t cls = kObject;
    uint32_t tris_before = 0;    // generator: decoded triangles before simplification
    std::vector<float> tris;     // 9 floats a triangle, model space (empty when the file is not raw v2)
    std::vector<float> edges;    // 6 floats an edge (unique, for the collision view)
    std::vector<Rail> rails;     // model space
    float lo[3] = {}, hi[3] = {};
    uint32_t n_tris = 0;
    uint8_t material = 0;        // 2026-12-11 bridge-static: the file's first record's material (one per model)
    bool copied = false;         // the runtime's <low32>.svwc is in place (exact shape in the runtime)
    bool rejected = false;       // 2026-12-10: sticks out of GET_MODEL_DIMENSIONS by > bnd_mismatch_m: the box is used
};

struct Cfg {
    int scan_ms = 12;
    bool on = true;               // bnd_on
    int tri_budget = 9000;        // bnd_tri_budget: exact template triangles per send (nearest first)
    bool props = true;            // bnd_props
    float props_radius = 25.0f;   // bnd_props_radius
    int props_ms = 500;           // bnd_props_ms
    int props_max = 24;           // bnd_props_max
    bool objects_all = false;     // bnd_objects_all
    int props_all = 0;            // 2026-12-11 bnd_props_all: 0 off, 1 all, 2 cover (archetype flag filter)
    float props_all_near = 5.0f;  // bnd_props_all_near: load ring (m)
    float props_all_ahead_s = 1.5f;  // bnd_props_all_ahead_s: cone reach = near + speed x this (max 30 m)
    bool props_all_trees = false;    // bnd_props_all_trees: veg_tree_* models collide (default off)
    std::unordered_set<uint64_t> props_all_skip_keys;  // bnd_props_all_skip: model keys never loaded
    std::vector<std::string> props_all_skip_names;     // bnd_props_all_skip: lowercase name parts never loaded
    bool wanted = true;           // bnd_wanted
    bool rails = true;            // bnd_rails
    int rails_ms = 500;           // bnd_rails_ms
    int still_ms = 1000;          // bnd_rails_still_ms
    float still_speed = 0.15f;    // bnd_rails_still_speed
    float rails_radius = 30.0f;   // bnd_rails_radius
    float rail_width = 0.05f;     // bnd_rail_width
    bool view = true;             // bnd_view
    int view_max_lines = 30000;   // bnd_view_max_lines (2026-12-11: one drawbridge leaf alone has 11.7k edges)
    float mismatch_m = 0.3f;      // bnd_mismatch_m: reject a template sticking out of the game's dims by more (0 = off)
};

// Plugin entry (no natives): ini block bnd_*; index + template copy (file I/O only).
void init(const vise_host_api_v1* host, const std::wstring& ini_path);
const Cfg& cfg();

// Status of a model key. kReady: model() returns the template and the runtime has its file.
enum Status : uint8_t { kNone = 0, kPending = 1, kReady = 2 };
Status status(uint64_t key);           // loads lazily (budgeted per tick, see begin_tick)
const Model* model(uint64_t key);      // kReady only, else nullptr
bool listed(uint64_t key, uint8_t* cls = nullptr);  // in index.tsv (template exists on disk)
void begin_tick();                     // resets the per-tick load budget

// A model met without a template: appended to wanted.txt once (kind: 0 vehicle, 1 ped, 2 object).
void note_missing(uint64_t key, uint32_t kind, const float lo[3], const float hi[3]);
// Once per model: template bbox vs GET_MODEL_DIMENSIONS (evidence that model space matches). False = the template is
// rejected (it sticks out of the dims box by more than bnd_mismatch_m): status() / model() then treat the model as
// box-only.
bool note_dims(uint64_t key, const float lo[3], const float hi[3]);

// Tick only (natives): nearby objects. Returns false when an enumeration native failed.
// 2026-12-09 dynobj: every object whose model becomes a body (body_model) is returned with its position (at most
// `max`, enumeration order: the caller sorts by distance and applies its own cap). The handle is only good for the
// tick of the scan (and maybe the next): DOES_ENTITY_EXIST turns false 1-2 ticks later [game: 1152 "vanished: object"
// lines in vise.log 2026-12-09 14:41, first listed 31-47 ms before]. Callers keep their own identity (model + place).
struct Obj {
    vise::NativeHandle h;
    uint64_t model = 0;
    vise::Vec3 pos{};
    bool marked = false;  // a user-marked model (marked.tsv)
    bool extra = false;   // 2026-12-11 bnd_props_all: returned only because of it (no other rule makes it a body)
};
// count_out (2026-12-14): the native's entity count (-1: failed). At its cap (256) most items come back unusable
// [game: vise.log 2026-12-14 :32886 / :37114, 16 of 256 became bodies], so a capped scan is not a reliable finder.
bool scan_objects(const vise::Vec3& at, float radius, int max, std::vector<Obj>& out, int* count_out = nullptr, bool* cut = nullptr);
// 2026-12-14 bridge sites: the bounds cache folder (bridges.tsv, bridge_poses.tsv live there)
const std::wstring& dir();

// 2026-12-09 dynobj: objects of this model become dynamic bodies: a 'prop' template, any object template with
// bnd_objects_all, or a model the user marked as solid (marked.tsv; exact template when listed, else the model box).
bool body_model(uint64_t key);

// 2026-12-09 dynobj: user-marked models (plugins\skate\cache\bounds\marked.tsv, read at start, appended by mark()).
// The generator (gen_skate_entity_bounds.py) reads the same file: marked keys are built as class 'prop'.
bool marked(uint64_t key);
size_t marked_count();
// Appends the model (once). Returns 1 newly marked, 0 already marked, -1 the file write failed (marked for this
// session anyway). lo / hi: GET_MODEL_DIMENSIONS (logged into the file for the generator / the user).
int mark(uint64_t key, const float lo[3], const float hi[3], const char* source);
// 2026-12-10 (user): a review verdict for the model (Mark aimed object: A solid + right shape, X solid + wrong
// shape, B not solid), appended to cache\bounds\review_notes.tsv with where it was aimed. false: write failed.
bool note(uint64_t key, const char* name, const char* verdict, const float at[3], const char* shape);
// Model name from index.tsv or names.tsv (the generator writes names for wanted / marked keys); "" when unknown.
const char* name_of(uint64_t key);
// 2026-12-10 (user): pose tier by model name (mover_core.hpp: 0 prop, 1 mover, 2 fixed) from ini dyn_mover_patterns /
// dyn_fixed_patterns; cached per key. Movers with a template always become bodies (body_model), any class.
unsigned char tier(uint64_t key);
// Template bbox from index.tsv (model space). False when the model has no template.
bool index_bbox(uint64_t key, float lo[3], float hi[3]);

void log_stats(const char* why);

}  // namespace ebounds
