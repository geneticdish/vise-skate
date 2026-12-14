// vise-skate: the visible skateboard. See board.hpp and code/brain/world/skate/PORT.md "Board" (2026-12-08).
//
// Evidence for every native layout below: [vise-doc] = code/VISE/docs/natives-verified-1.0.2.1.md or vise-menu's
// verified use (natives.hpp / scarlett_runtime.cpp / trainer.cpp); [static] = the game's own scripts
// (extracted/_analysis/decomp/story000); [guess] = not seen working in game yet.

#include "board.hpp"

#include "pose.hpp"

#include <psapi.h>  // 2026-12-09 lifecycle: K32EnumProcessModules (kernel32) for the image lookup

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace board {
namespace {

// ---- natives (GTA VI 1.0.2.1) -----------------------------------------------------------------------------------
namespace nh {
constexpr uint64_t PLAYER_PED_ID = 0x6471F11FF69D8A77ull;                  // -> h
constexpr uint64_t REQUEST_MODEL = 0x9DB903CF05D701C5ull;                  // u64 model key -> [vise-doc]
constexpr uint64_t HAS_MODEL_LOADED = 0x622A2E49ED7C4747ull;               // u64 -> b [vise-doc]
constexpr uint64_t SET_MODEL_AS_NO_LONGER_NEEDED = 0xD742B065B5269106ull;  // u64 -> [vise-doc]
constexpr uint64_t IS_MODEL_IN_CDIMAGE = 0x8E930071290C4928ull;            // u64 -> b [vise-doc]
constexpr uint64_t IS_MODEL_VALID = 0xF848F103C6D37271ull;                 // u64 -> b [vise-doc]
// returns a TASK; 11 cells {model, v3, 0 net, 1 host, 0, dynamic, force_object, flags, 0, object task token}
constexpr uint64_t CREATE_OBJECT_NO_OFFSET = 0xB5D931480F975EE7ull;        // [vise-doc] (vise-menu prop spawner)
constexpr uint64_t DELETE_OBJECT = 0x78DD3D9C6CE6EBD9ull;                  // ptr to 16-aligned handle [vise-doc]
constexpr uint64_t DOES_ENTITY_EXIST = 0xD1F0E9882BD42914ull;              // h -> b
constexpr uint64_t GET_ENTITY_MODEL = 0x6DEF2C9A2589560Cull;               // h -> u64
constexpr uint64_t GET_ENTITY_COORDS = 0x6C660BB25792A0F9ull;              // h, b -> v3
constexpr uint64_t GET_ENTITY_HEADING = 0x91D0AAF83DCF226Aull;             // h -> f32 radians
constexpr uint64_t SET_ENTITY_COORDS_NO_OFFSET = 0x53E25C7ADC65CCAEull;    // h, v3, b, b, b, f32 ->
constexpr uint64_t SET_ENTITY_ROTATION = 0x0121BBE16337CEB2ull;            // h, v3 radians, i32 order, b [vise-doc]
constexpr uint64_t GET_ENTITY_ROTATION = 0x3CD34B701F635079ull;            // h, i32 order -> v3 radians [vise-doc]
constexpr uint64_t GET_OFFSET_IN_WORLD = 0x4F1ED7B7E7660CD7ull;            // h, v3 -> v3 [vise-doc sweep]
constexpr uint64_t SET_ENTITY_AS_MISSION_ENTITY = 0xF7D1A79123E63D77ull;   // h, b, b [vise-doc]
constexpr uint64_t SET_ENTITY_COLLISION = 0xF6BAC47309907DF6ull;           // h, b, b, b [vise-doc]
constexpr uint64_t GET_ENTITY_COLLISION_DISABLED = 0xF0BA562555D0522Cull;  // h -> b
constexpr uint64_t FREEZE_ENTITY_POSITION = 0x294E68AB82610485ull;         // h, b
constexpr uint64_t IS_ENTITY_FROZEN = 0xA848BFF0F7C2B682ull;               // h -> b
constexpr uint64_t SET_ENTITY_VISIBLE = 0x37B27ED0E86B4B03ull;             // h, b (3 cells) [vise-doc]
constexpr uint64_t IS_ENTITY_VISIBLE = 0x805BFB3500369134ull;              // h -> b [vise-doc]
// Deletes (2026-12-08 fix): DELETE_ENTITY takes a pointer to a 16-aligned handle like DELETE_OBJECT (zeroes it);
// _DELETE_ENTITY_DEFERRED takes the handle by value. vise-menu's verified cleanup runs SET_ENTITY_AS_MISSION_ENTITY
// (e, 1, 1), DELETE_OBJECT, then DELETE_ENTITY / _DELETE_ENTITY_DEFERRED while DOES_ENTITY_EXIST [vise-doc: vise-menu
// natives.hpp delete_*_safe, trainer.cpp cleanup]; the scripts set mission entity before DELETE_OBJECT(ref h) [static].
constexpr uint64_t DELETE_ENTITY = 0x42E65B68B32C7387ull;                  // ptr to 16-aligned handle [vise-doc]
constexpr uint64_t DELETE_ENTITY_DEFERRED = 0x18DF83E9A16B15F6ull;         // h [vise-doc]
constexpr uint64_t GET_GROUND_Z_AND_NORMAL = 0x9CE61954D5D63565ull;        // v3, ptr f32, ptr v3 -> b (16-aligned)
// 0.8.0 board in hand (2026-12-08). Layout from the story scripts' calls (decomp story000):
// ATTACH_ENTITY_TO_ENTITY(e1, e2, i32 bone index, v3 offset, v3 rotation, b, b, b, i32, i32 rotation order 2)
// = 14 cells; DETACH_ENTITY(e, b, b) (scripts pass 1, 1); IS_ENTITY_ATTACHED_TO_ENTITY(e1, e2) -> b. Rotation unit
// assumed radians (as every VI rotation native) [guess: readback logs GET_ENTITY_ROTATION after the attach].
constexpr uint64_t ATTACH_ENTITY_TO_ENTITY = 0x54F86920946442C7ull;
constexpr uint64_t DETACH_ENTITY = 0x4071352C9B321629ull;
constexpr uint64_t IS_ENTITY_ATTACHED_TO_ENTITY = 0x6B68FAC1EAB5C3ADull;
constexpr uint64_t GET_PED_BONE_INDEX = 0x41A551CEC0BD72F7ull;  // h, i32 bone key (id16) -> i32 index
// 0.8.0 carry fix (2026-12-08). Rotation unit of ATTACH_ENTITY_TO_ENTITY is radians [static: the scripts pass
// (0, 0, -1.5707964), (0, 0, 0.43633232), (-0.077, -1.607, -0.73) ...; order 2 in the last cell].
// GET_PED_BONE_COORDS(ped, i32 id16, v3 offset) -> v3 [vise-doc: vise-menu natives.hpp / trainer.cpp head bone];
// the offset is taken as bone-local (GTA V semantics) [guess: hand_frame() checks the axes it gives are orthonormal].
// _GET_LAST_DRAWN_POSITION_OF_ENTITY_BONE(h, i32 bone index) -> v3 [static: scripts call it with
// GET_ENTITY_BONE_INDEX_BY_NAME; VISE re-deep "h,i32->v3"]: logged once per carry next to the bone coords.
constexpr uint64_t GET_PED_BONE_COORDS = 0xBF1794B1E83F8039ull;
constexpr uint64_t GET_LAST_DRAWN_POS_OF_BONE = 0x7F9A6E15A1DEBEEDull;
// 2026-12-09 board picker: model checks logged before a non-default board is requested.
constexpr uint64_t IS_MODEL_A_PED = 0x292E82253C0F6216ull;      // u64 -> b [vise-doc: natives-verified, type byte 6]
constexpr uint64_t IS_MODEL_A_VEHICLE = 0xD21824F5CAB09D98ull;  // u64 -> b [vise-doc: natives-verified, type byte 5]
// MISC::GET_MODEL_DIMENSIONS(u64 model, ptr min, ptr max): the scripts pass &local vectors two cells apart (16 bytes)
// [static: decomp 0x0206057F.cs GET_MODEL_DIMENSIONS(GET_ENTITY_MODEL(e), &local_38, &local_40)].
constexpr uint64_t GET_MODEL_DIMENSIONS = 0x2FAB58182347222Aull;
}  // namespace nh

// mint_skateboards_dsp_01a: model key = low 64 bits of MurmurHash3 x64_128 of the name (vicerpf hash); the
// archetype lives in levels.rpf/.../am_shop_fixings_metadata.rpf (2026-12-08, hash found in the entry).
constexpr uint64_t kModel = 0x6EFFD188BE34A35Cull;
constexpr const char* kModelName = "mint_skateboards_dsp_01a";
// Deck centre (mid thickness) in model space, from gen_skateboard_zdr.py's log: the generator keeps the rack's middle
// deck where it was, so the model origin is not the deck centre.
constexpr float kDeckCentre[3] = {-0.0222f, -0.0405f, -0.0017f};
constexpr float kDeckToGround = 0.0852f;  // deck centre above the wheels' lowest point (model y -0.0405 vs -0.1257)
// Model origin above the wheels' lowest point: gen_skateboard_zdr.py puts the wheel bottom at model y -0.1257 (deck
// bottom -0.0464 - WHEEL_DROP 0.0493 - WHEEL_R 0.030), y = deck up. Default of ini board_ground_clearance.
constexpr float kOriginAboveContact = 0.1257f;

// ---- 2026-12-09 board picker: board models (PORT.md "Board picker", brain world/skate/notes/2026-12-09-board-models.md) --
// Game-derived names, hashes and sizes (GTA VI 1.0.2.1 archives), generated by code/tools/re/gen_skate_board_models.py
// (data: code/data/skate/board_models.json). Every entry: drawable / fragment found with vicerpf, archetype record in
// the props archive's _metadata sibling (an object archetype, not a ped or vehicle), key = name64 (low 64 bits of
// MurmurHash3 x64_128 of the lowercase name). Placement maps the model into the default board's frame ("ref": x across,
// y deck up, z nose): `up` / `nose` are signed model axes, across = up x nose. `deck` = the model point placed at the
// runtime's board position (deck top - 5.9 mm at mid length, like the default deck centre); `deck_above_low` = that
// point above the model's lowest point along up (an idle board lying on the ground). Sizes = archetype bbMax - bbMin.
// [static] all of it; transforms are size-based guesses until seen in game (ini board_model_<id>_offset / _rot).
// 2026-12-09 board picker: the skate menu's sub-lists (Boards / Jokes / Weapons), one list each.
enum Group : uint8_t { G_boards, G_jokes, G_weapons, G_count };
constexpr const char* kGroupNames[G_count] = {"Boards", "Jokes", "Weapons"};
struct ModelDef {
    const char* id;       // ini / json name
    const char* display;  // menu text
    const char* name;     // archetype name
    uint64_t key;
    const char* up;    // "+y" ...
    const char* nose;  // "+z" ...
    float deck[3];
    float deck_above_low;
    bool carry;  // the runtime's carried-board transform makes sense (else hidden while in hand)
    float size[3];
    Group group;  // menu sub-list
    // 2026-12-09 boardload: `alt` = id of the model used instead when this one fails (or, for weapon_asset, at once
    // unless ini board_weapon_direct=1); weapon_asset = a w_* gun base drawable from data.rpf/models/weapons.rpf whose
    // REQUEST_MODEL never finished in game (vise.log 2026-12-09: ar_adb / ar_kozlov / sniper / mg "not loaded after
    // 300 ticks", in cdimage 1 valid 1) [game]; no script requests any weapons.rpf model by key [script: 2896 names
    // scanned, extracted/_analysis/engine-decomp/2026-12-09-boardload]; the game builds weapons through
    // _CREATE_WEAPON_OBJECT_ASYNC (weapon item hash, task type 0x425FEA071C340970) [script], not used here (rule 5).
    const char* alt = nullptr;
    bool weapon_asset = false;
};
constexpr ModelDef kModels[] = {
    // default: the rack prop rewritten by gen_skateboard_zdr.py (vise-vfs); box of the edited deck + wheels
    {"skateboard", "Skateboard", kModelName, kModel, "+y", "+z", {-0.0222f, -0.0405f, -0.0017f}, kDeckToGround, true,
     {0.260f, 0.092f, 0.820f}, G_boards},
    {"surf_short", "Surfboard (short)", "prop_am_surfboard_03a", 0xB69CB4F526C28337ull, "-y", "+z",
     {0.0000f, -0.0669f, 0.9119f}, 0.1479f, true, {0.515f, 0.210f, 1.824f}, G_boards},
    {"surf", "Surfboard", "prop_am_surfboard_01a", 0xC1114394A87FB245ull, "-y", "+z",
     {0.0000f, -0.0449f, 1.2083f}, 0.1831f, true, {0.676f, 0.276f, 2.414f}, G_boards},
    {"surf_long", "Surfboard (long)", "prop_am_surfboard_02a", 0xBEA8B8B59AE5AAF2ull, "-y", "+z",
     {0.0000f, -0.0693f, 1.6707f}, 0.1821f, false, {0.661f, 0.292f, 3.343f}, G_boards},
    {"boogie", "Boogie board", "prop_am_boogie_board_01a", 0xD876E4DA700CA52Dull, "+y", "-z",
     {0.0000f, 0.0229f, 0.5022f}, 0.0463f, true, {0.559f, 0.053f, 1.000f}, G_boards},
    {"plank", "Plank", "prop_am_wood_plank_ky35_01a", 0x75EF4E0B932823D6ull, "+z", "+x",
     {0.0000f, 0.0000f, 0.0073f}, 0.0205f, true, {1.236f, 0.279f, 0.026f}, G_boards},
    {"plank_long", "Plank (long)", "prop_am_ld_mission_plank_01a", 0xA55C1438C937ACD6ull, "+y", "+x",
     {0.0000f, 0.0063f, 0.0000f}, 0.0210f, false, {2.373f, 0.029f, 0.172f}, G_boards},
    {"ironing", "Ironing board", "prop_am_iron_board_01a", 0x65BA0D69471E553Eull, "+y", "+z",
     {-0.0027f, -0.0147f, 0.6350f}, 0.0478f, true, {0.440f, 0.062f, 1.270f}, G_boards},
    {"door", "Door", "prop_am_door_a1_01a_l", 0xB899B05195FDDDB9ull, "+y", "+z",
     {0.4978f, 0.0263f, 1.1001f}, 0.1147f, false, {1.013f, 0.177f, 2.200f}, G_boards},
    {"mattress", "Mattress", "prop_am_rub_mattress_01a", 0x5B6360AFA8343B03ull, "+z", "+x",
     {-0.0090f, 0.0012f, 0.1591f}, 0.1596f, false, {2.088f, 1.565f, 0.209f}, G_boards},
    // 2026-12-09 joke boards: props and weapon models. Weapons (w_*) are plain object archetypes listed in
    // data.rpf/models/weapons.rpf/weapons.zmt and created like any prop (REQUEST_MODEL + CREATE_OBJECT_NO_OFFSET):
    // the base drawable is the whole gun as one low-detail mesh (the parts are separate *_barrel_01 ... drawables
    // that only the weapon-object path attaches). [static] until seen in game; a failed load / create falls back.
    {"stop_plate", "Stop sign", "prop_am_sign_board_stop_01a", 0xA3217AC37BE8BADEull, "+y", "+z",
     {0.0054f, -0.0577f, 0.0002f}, 0.0107f, true, {0.762f, 0.069f, 0.762f}, G_jokes},
    {"stop_pole", "Stop sign + pole", "prop_am_sign_stop_01a", 0x56315D4581855F43ull, "+y", "+z",
     {0.0020f, 0.0151f, 1.4587f}, 0.0766f, false, {1.022f, 0.083f, 3.393f}, G_jokes},
    {"coffin", "Coffin", "prop_am_excon_coffin_01a", 0xBFBE1F3F93A833CEull, "+z", "+y",
     {-0.0088f, 0.0000f, 0.4472f}, 0.4472f, false, {0.862f, 1.918f, 0.464f}, G_jokes},
    {"beer_pallet", "Pallet of beer", "prop_am_beer_disp_pallet_01a", 0x4CF23092CBED5CDDull, "+z", "+y",
     {0.0005f, 0.0049f, 1.2041f}, 1.2041f, false, {1.166f, 1.353f, 1.210f}, G_jokes},
    {"tire", "Giant tire", "prop_am_excon_oversizedtire_01a", 0xEB20CCF9E20A45E8ull, "+y", "+x",
     {0.0000f, 0.6689f, 0.0000f}, 1.3750f, false, {3.644f, 1.404f, 3.644f}, G_jokes},
    {"bbq", "BBQ grill", "prop_am_bbq_03a", 0x378E14BC44157E17ull, "+z", "+x",
     {0.0002f, 0.0000f, 0.8632f}, 0.8642f, false, {1.091f, 0.609f, 0.870f}, G_jokes},
    {"ar_adb", "Assault rifle", "w_ar_adb_01", 0x27D5C6BDEFB1AF03ull, "+z", "+x",
     {0.0603f, 0.0000f, 0.0486f}, 0.1883f, true, {0.937f, 0.074f, 0.208f}, G_weapons, "rifle", true},
    {"ar_kozlov", "AK rifle", "w_ar_kozlov_01", 0xAAC40D680213EE2Eull, "+z", "+x",
     {0.0053f, 0.0000f, 0.0372f}, 0.1784f, true, {0.897f, 0.037f, 0.269f}, G_weapons, "rifle", true},
    {"sniper", "Sniper rifle", "w_sr_fairview_01", 0x929CB32451F689F1ull, "+z", "+x",
     {0.0012f, 0.0000f, 0.0146f}, 0.1489f, true, {1.114f, 0.054f, 0.218f}, G_weapons, "sniper_shop", true},
    {"mg", "Machine gun", "w_mg_goodwin_01", 0x51B3A7EB5425D87Dull, "+z", "+x",
     {0.0960f, 0.0320f, 0.0514f}, 0.2080f, true, {0.971f, 0.197f, 0.214f}, G_weapons, "rifle", true},
    {"bat", "Baseball bat", "w_me_baseballbat_01", 0x1B2F3B04D7780028ull, "+y", "+z",
     {0.0000f, 0.0156f, 0.2981f}, 0.0493f, true, {0.068f, 0.068f, 0.869f}, G_weapons},
    {"pool_cue", "Pool cue", "w_me_poolcue_01", 0x05F8CB15E1B72292ull, "+y", "+z",
     {-0.0015f, 0.0056f, 0.0000f}, 0.0174f, true, {0.032f, 0.032f, 1.498f}, G_weapons},
    // 2026-12-09 boardload: gun-shop display presets (levels/americas/props/commercial/am_shop_gun.rpf, archetypes in
    // am_shop_gun_metadata): whole-gun props that load like any prop; the w_* guns' substitutes (alt). Same axes as the
    // w_* guns (magazine -z, barrel +x) [static: archetype boxes, glTF extents; gen_skate_board_models.py].
    {"rifle", "Assault rifle (shop)", "w_preset_rifle_assault_01", 0xF7115110228BF2E5ull, "+z", "+x",
     {0.0684f, 0.0000f, 0.1308f}, 0.2436f, true, {0.774f, 0.071f, 0.253f}, G_weapons},
    {"sniper_shop", "Sniper rifle (shop)", "w_preset_rifle_sniper_01", 0xCF9B2463BA37A1A6ull, "+z", "+x",
     {0.1782f, 0.0000f, 0.0527f}, 0.1420f, true, {1.080f, 0.045f, 0.148f}, G_weapons},
    {"shotgun", "Shotgun", "w_preset_shotgun_01", 0x91C7CD3336E1E855ull, "+z", "+x",
     {0.1968f, 0.0000f, 0.0742f}, 0.1743f, true, {1.044f, 0.045f, 0.180f}, G_weapons},
    {"shotgun_short", "Shotgun (short)", "w_preset_shotgun_short_01", 0x5DE21172D954B5B1ull, "+z", "+x",
     {0.1262f, 0.0000f, 0.0742f}, 0.1123f, true, {0.584f, 0.045f, 0.118f}, G_weapons},
};
constexpr int kModelCount = static_cast<int>(sizeof(kModels) / sizeof(kModels[0]));
constexpr int group_size(Group g) {
    int n = 0;
    for (const ModelDef& m : kModels) n += m.group == g ? 1 : 0;
    return n;
}
static_assert(group_size(G_boards) <= 12 && group_size(G_jokes) <= 12 && group_size(G_weapons) <= 12,
              "the skate list menu lends at most 12 labels per list (skate_ui kLabelPool)");

// ---- task-token spawner (vise-menu scarlett_runtime.cpp, reduced) ------------------------------------------------
constexpr uint32_t kImageSize = 0x0B06D000u;
constexpr uint32_t kTimestamp = 1794606036u;
constexpr uintptr_t kRvaTaskPin = 0x0381A110u;    // pin(holder[4], task)
constexpr uintptr_t kRvaTaskUnpin = 0x0205D410u;  // unpin(holder[4], nullptr)
// Prologues (game_scarlett_master.exe 1.0.2.1); both end before the first gs:[0x58] load larp rewrites.
constexpr uint8_t kPinSig[16] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57,
                                 0x53, 0x48, 0x83, 0xEC, 0x38, 0x48, 0x89, 0xD7};
constexpr uint8_t kUnpinSig[19] = {0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48,
                                   0x83, 0xEC, 0x28, 0x83, 0x39, 0x00, 0x48, 0x89, 0xCE};
constexpr uint64_t kObjectTaskType = 0x5A67CA801EB43EC7ull;

constexpr float kPi = 3.14159265358979f;

struct Cfg {
    bool enabled = true;
    float up = 0.0f, fwd = 0.0f, side = 0.0f;  // metres, board frame: along the deck's up / long axis / across
    float test_distance = 1.5f;
    float ped_z_offset = 1.0f;
    bool hide_in_hand = true;
    // 0.8.0 board in hand (Skate's board-in-hand state), carry fix 2026-12-08: 0 = hidden (board_hide_in_hand) as
    // before; 1 = auto: placed every tick at the runtime's carried board transform (Skate's carry pose) while the
    // Skate pose drives the ped, else the fixed hand attach; 2 = always the fixed hand attach.
    int in_hand_mode = 1;
    int hand_bone = 22798;  // SKEL_R_Hand id16 (skeleton probe dump, player model 0x6B13B6B43F959856)
    // Fixed attach, entity origin in the hand bone's frame (m) / rotation (deg, order 2). auto = side carry derived
    // from the hand bone's measured axes at attach time (see hand_attach); explicit values override.
    bool hand_off_auto = true, hand_rot_auto = true;
    float hand_off[3] = {0.0f, 0.0f, 0.0f}, hand_rot[3] = {0.0f, 0.0f, 0.0f};
    float ground_clearance = kOriginAboveContact;  // model origin above the ground for an idle board (m)
    bool stop_ground = true;                       // on Stop: leave the board on the ground (else delete it)
    // 2026-12-09 board picker: per-model fine tune (ini board_model_<id>_offset = side, forward, up m; _rot = pitch,
    // roll, yaw deg, in the board frame) and the load limit before falling back to the skateboard.
    float m_off[kModelCount][3] = {};
    float m_rot[kModelCount][3] = {};
    int model_load_ticks = 300;
    // 2026-12-09 boardhand (PORT.md section 48). In hand = which Skate state counts as "board in hand":
    // 1 (default) = SkateboardController possession 1 (held) only: a dropped / thrown (2), hidden (3) or returning (4)
    // board follows the runtime's free board; 0 = the 0.9.1 rule (lifecycle phase RELEASED or possession 1), which
    // snapped a dropped board into the hand (fixed attach after 10 ticks > 1.5 m away) or hid it. ini board_in_hand_rule.
    std::atomic<int> hand_rule{1};
    // Every model follows the runtime's carried transform in hand (1, default); 0 = only the models marked carry
    // (others hidden while in hand, as before). ini board_carry_all.
    bool carry_all = true;
    // Fixed hand attach fallback for every model with a per-model grip point (1, default); 0 = only the skateboard,
    // other models hidden instead (as before). ini board_attach_all.
    bool attach_all = true;
    // Skate hides a released board more than 30 m away (possession 3: its physics moved 1000 m off the player until
    // the trigger / Y fetch). 1 (default) = the GTA entity stays where it was; 0 = it follows the runtime (gone). ini
    // board_hidden_stay.
    bool hidden_stay = true;
    // 2026-12-09 boardload (brain world/skate/notes/2026-12-09-board-model-loading.md).
    // ini board_weapon_direct: 0 (default) = a w_* gun board (weapon_asset) takes its substitute at once (the gun-shop
    // display prop, ModelDef alt); 1 = REQUEST_MODEL the w_* archetype first (re-test), the substitute after the load
    // limit.
    bool weapon_direct = false;
    // ini board_override_check: on every skateboard spawn, read vise.log for vise-vfs's last [stream:...] line about
    // mint_skateboards_dsp_01a.zdr and log it (replaced_late / intercepted_at_mount = the edited board; skipped_loaded =
    // the stock rack was resident when vise-vfs bound the file: the stock drawable shows this session).
    bool override_check = true;
    // ini board_override_wait_ms: when that line is skipped_loaded, release the model and wait up to this long for the
    // override to bind (vise-vfs logs replaced_late after a Rescan once the stock drawable is evicted) before creating
    // the board; 0 = no wait (log only).
    int override_wait_ms = 8000;
};

// 2026-12-09 boardload: refresh = waiting for the skateboard's vise-vfs override (stock drawable resident).
enum class St { none, refresh, model, submit, wait, live, failed };
// ride = follows the runtime; test = menu spawn in front of the player; idle = left where skating stopped. test and
// idle boards lie flat on the ground (re-checked every second).
enum class Mode { off, ride, test, idle };

struct Spawned {
    vise::NativeHandle h{};
    uintptr_t program = 0;  // script program current when it was created (owner hypothesis for the delete bug)
};
struct PendingDelete {
    vise::NativeHandle h{};
    int age = 0;
    std::string why;
};

struct State {
    const vise_host_api_v1* host = nullptr;
    Cfg cfg;
    St st = St::none;
    Mode want = Mode::off;  // what the board should be doing
    vise::NativeHandle ent{};
    std::string why;
    // spawn
    ULONGLONG model_since = 0, next_request = 0;
    uint64_t holder[4] = {};
    uint32_t strong = 0;
    int32_t tls_slot = -1;
    int frames = 0, submit_retries = 0;
    bool pinned = false;
    vise::Vec3 spawn_at{};
    uintptr_t spawn_prog = 0;
    // placement
    bool hidden = false;
    bool attached = false;     // 0.8.0: attached to the player's hand
    int attach_check = 0;      // ticks until the attach readback
    // carry (board in hand), one record per carry: chosen mode, ticks, the once-per-carry measurement
    enum class Carry { none, runtime, attach };
    Carry carry = Carry::none;
    int carry_ticks = 0, carry_bad = 0, carry_good = 0;
    bool carry_measured = false;
    uint32_t carries = 0;
    float attach_w[3][3] = {};  // fixed attach: the side-carry orientation wanted in world (columns = model axes)
    bool have_target = false;
    vise::Vec3 target{}, target_rot{}, target_up{}, target_nose{};
    float target_w[3][3] = {};  // model -> world of the last target (columns = model x, y, z in world)
    SvVec3 board_pos{};
    float board_rot[3][3] = {};
    bool have_board = false;
    // idle / test grounding
    float idle_x = 0, idle_y = 0, idle_zref = 0, idle_yaw = 0;
    bool grounded = false, ground_fail_logged = false;
    float ground_z = NAN;
    ULONGLONG next_ground = 0;
    // deletes
    std::vector<Spawned> spawned;  // every board this plugin created this session
    std::vector<PendingDelete> pending;
    std::atomic<bool> delete_all_req{false};
    ULONGLONG next_readback = 0, next_reassert = 0;
    uint32_t placed = 0;
    uint32_t phase = 0xFFFFFFFFu, possession = 0xFFFFFFFFu;
    // engine
    uintptr_t base = 0, image = 0;
    bool image_checked = false;
    bool engine_checked = false, engine_ok = false;
    int32_t cached_slot = -1;
    // token scan cursor (batched across ticks)
    struct ObjectLookup {
        uintptr_t prog=0, tab=0;
        uint32_t count=0, range=0, next=0, index=0;
    } lookups[16]{};
    unsigned nextLookup=0;
    // menu
    std::atomic<bool> menu_req{false};
    char label[96] = "Board: none";
    // runtime lifecycle export
    HMODULE rt_mod = nullptr;
    SvLifecycleGetStateFn get_state = nullptr;
    bool rt_fault = false;
    // 2026-12-09 board picker: cur = the model of the live / spawning entity, sel = the user's choice (persisted);
    // fix = model -> ref (incl. the ini rot), mup / mnose = the ref up / nose in model axes; bad = failed this session.
    int cur = 0, sel = 0;
    float fix[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    float mup[3] = {0, 1, 0}, mnose[3] = {0, 0, 1};
    bool bad[kModelCount] = {};
    bool dims_logged[kModelCount] = {};
    int model_ticks = 0;
    std::wstring sel_path;  // <plugin dir>\skate\board_model.json
    // 2026-12-09 lifecycle: idle model request
    ULONGLONG prewarm_next = 0;
    bool prewarm_loaded = false;
    // 2026-12-09 boardhand: what the board does now (logged on change with the model and the Skate possession)
    const char* action = nullptr;
    bool life_ok = false;   // in_hand() read the runtime's lifecycle state this tick (phase / possession current)
    bool far_stay = false;  // possession 3 with board_hidden_stay: the entity is left where Skate hid the board
    // 2026-12-09 boardload: vise-vfs state of the skateboard override, read incrementally from vise.log
    std::wstring log_path;          // <bin>/vise.log (the ini is <bin>/plugins/vise-skate.ini)
    uint64_t log_off = 0;           // bytes of vise.log already scanned
    uint32_t vfs_seq = 0;           // count of [stream:...] lines about the skateboard file seen so far
    char vfs_kind[32] = "none";     // the last one's kind (replaced_late, skipped_loaded, ...), "none" = no line yet
    char vfs_logged[32] = "";       // last kind logged by the spawn check
    uint32_t refresh_gaveup = 0;    // vfs_seq of the skipped_loaded line the last refresh gave up on (no second wait)
    ULONGLONG refresh_since = 0, refresh_next_load = 0, refresh_next_scan = 0;
    int refresh_loaded = -1;        // HAS_MODEL_LOADED during the refresh wait (-1 = not read yet)
    bool prewarm_skip_logged = false;
};

State& S() {
    static State s;
    return s;
}

void logf(vise_log_level_t lvl, const char* fmt, ...) {
    State& s = S();
    if (!s.host) return;
    char buf[768];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::string m = "[skate] board: ";
    m += buf;
    vise::Host(s.host).log(lvl, m);
}
#define BLOGI(...) logf(VISE_LOG_INFO, __VA_ARGS__)
#define BLOGW(...) logf(VISE_LOG_WARN, __VA_ARGS__)

// ---- guarded memory ----------------------------------------------------------------------------------------------

bool readable(uintptr_t a, size_t n) {
    if (a < 0x10000u || a > 0x00007FFFFFFEFFFFull - n) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    constexpr DWORD kRead = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                            PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if ((mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mbi.Protect & kRead)) return false;
    return a + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

bool seh_copy(void* dst, const void* src, size_t n) noexcept {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool rd(uintptr_t a, void* dst, size_t n) { return readable(a, n) && seh_copy(dst, reinterpret_cast<const void*>(a), n); }
template <class T>
bool rd(uintptr_t a, T& v) {
    return rd(a, &v, sizeof(T));
}

bool pe_matches(uintptr_t base) {
    IMAGE_DOS_HEADER dos{};
    if (!rd(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 || dos.e_lfanew > 0x1000) return false;
    IMAGE_NT_HEADERS64 nt{};
    return rd(base + static_cast<uintptr_t>(dos.e_lfanew), nt) && nt.Signature == IMAGE_NT_SIGNATURE &&
           nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC && nt.OptionalHeader.SizeOfImage == kImageSize &&
           nt.FileHeader.TimeDateStamp == kTimestamp;
}

// Game image (game_scarlett_master.exe, or larp-image-*.dll under larp): the module whose PE size and timestamp are
// 1.0.2.1's.
uintptr_t find_image() {
    // 2026-12-09 lifecycle: the loaded-module list first (a few PE header checks). The address-space walk below cost
    // ~300 ms (start.board 305 ms on the first start, vise.log 2026-12-09: VirtualQuery walks big regions page by page)
    // and stays as the fallback for an image that is not in the loader's list.
    {
        HMODULE mods[1024];
        DWORD need = 0;
        if (K32EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &need)) {
            const DWORD n = std::min<DWORD>(need / sizeof(HMODULE), 1024);
            for (DWORD i = 0; i < n; ++i)
                if (pe_matches(reinterpret_cast<uintptr_t>(mods[i]))) return reinterpret_cast<uintptr_t>(mods[i]);
        }
    }
    uintptr_t cur = 0x10000u;
    MEMORY_BASIC_INFORMATION mbi{};
    while (VirtualQuery(reinterpret_cast<const void*>(cur), &mbi, sizeof(mbi))) {
        const uintptr_t b = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t next = b + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && mbi.AllocationBase == mbi.BaseAddress &&
            !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && pe_matches(b))
            return b;
        if (next <= cur) break;
        cur = next;
    }
    return 0;
}

bool exec_at(uintptr_t a) {
    MEMORY_BASIC_INFORMATION mbi{};
    constexpr DWORD kExec = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT &&
           !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && (mbi.Protect & kExec);
}

bool sig_at(uintptr_t a, const uint8_t* sig, size_t n) {
    uint8_t b[32] = {};
    return n <= sizeof(b) && exec_at(a) && rd(a, b, n) && std::memcmp(b, sig, n) == 0;
}

// Build + signature checks, once.
bool engine_ready() {
    State& s = S();
    if (s.engine_checked) return s.engine_ok;
    s.engine_checked = true;
    s.base = game_image();  // 2026-12-09 lifecycle: one cached lookup for the plugin (board, camera, controls, audio)
    if (!s.base) {
        BLOGW("engine: no 1.0.2.1 game image (size 0x%X, timestamp %u) in the process: board off", kImageSize,
              kTimestamp);
        return false;
    }
    const bool pin = sig_at(s.base + kRvaTaskPin, kPinSig, sizeof(kPinSig));
    const bool unpin = sig_at(s.base + kRvaTaskUnpin, kUnpinSig, sizeof(kUnpinSig));
    s.engine_ok = pin && unpin;
    BLOGI("engine: image 0x%llX, task pin +0x%X %s, unpin +0x%X %s", static_cast<unsigned long long>(s.base),
          kRvaTaskPin, pin ? "ok" : "SIGNATURE MISMATCH", kRvaTaskUnpin, unpin ? "ok" : "SIGNATURE MISMATCH");
    return s.engine_ok;
}

uintptr_t tls_block(int32_t slot) {
    if (slot < 0 || slot >= 128) return 0;
    const uintptr_t arr = static_cast<uintptr_t>(__readgsqword(0x58));
    uintptr_t blk = 0;
    return arr >= 0x10000u && rd(arr + static_cast<uintptr_t>(slot) * 8u, blk) && blk >= 0x10000u ? blk : 0;
}

uintptr_t seh_call_getter(uintptr_t fn, uintptr_t ctx) noexcept {
    __try {
        return reinterpret_cast<uintptr_t (*)(uintptr_t)>(fn)(ctx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The running script program behind a TLS slot (scarlett_runtime.cpp program_via_tls_slot): blk+0x1478 VM context,
// frame stack non-empty, vtable +0x20 getter (inside the image, executable), program +0x144 count / +0x148 table.
uintptr_t program_at(int32_t slot) {
    State& s = S();
    const uintptr_t blk = tls_block(slot);
    uintptr_t ctx = 0, fb = 0, cf = 0, vt = 0, fn = 0;
    if (!blk || !rd(blk + 0x1478u, ctx) || ctx < 0x10000u) return 0;
    if (!rd(ctx + 0x40u, fb) || !rd(ctx + 0x48u, cf) || fb < 0x10000u || cf < fb) return 0;
    if (!rd(ctx, vt) || vt < s.base || vt >= s.base + kImageSize) return 0;
    if (!rd(vt + 0x20u, fn) || fn < s.base || fn >= s.base + kImageSize || !exec_at(fn)) return 0;
    const uintptr_t prog = seh_call_getter(fn, ctx);
    uint32_t count = 0;
    uintptr_t tab = 0;
    if (prog < 0x10000u || !rd(prog + 0x144u, count) || count == 0 || count > 64 || !rd(prog + 0x148u, tab) ||
        !readable(tab, 24))
        return 0;
    return prog;
}

uintptr_t current_program(int32_t& slot) {
    State& s = S();
    if (s.cached_slot >= 0)
        if (const uintptr_t p = program_at(s.cached_slot)) return slot = s.cached_slot, p;
    for (int32_t k = 0; k < 128; ++k)
        if (const uintptr_t p = program_at(k)) return s.cached_slot = slot = k, p;
    return slot = -1, 0;
}

// Object task token of the current program: its type table holds { module, reserved, u32 base, u32 end } rows;
// records (136 bytes, type hash at +0x10) at module +0x30; token = base + record index. Scans at most 24 batches of
// 64 records per call (resumes next tick), like vise-menu.
uint32_t object_token(int32_t& slot, const char*& why) {
    State& s = S();
    const uintptr_t prog = current_program(slot);
    if (!prog) return why = "no_tls_prog", 0;
    uintptr_t tab = 0;
    uint32_t count = 0;
    if (!rd(prog + 0x148u, tab) || !rd(prog + 0x144u, count) || count == 0 || count > 64) return why = "no_tls_prog", 0;
    // VISE can alternate script programs each tick. Keep independent cursors so
    // the next visit continues instead of restarting the first batch forever.
    State::ObjectLookup* entry=nullptr;
    for(auto& item:s.lookups){
        if(item.prog==prog && item.tab==tab && item.count==count){entry=&item;break;}
    }
    if(!entry){
        entry=&s.lookups[s.nextLookup++ % 16];
        *entry={prog,tab,count};
    }
    auto& cur=*entry;
    constexpr uint32_t kStride = 136, kBatch = 64;
    static uint8_t buf[kBatch * kStride];
    // Program-specific type indices seen in existing game logs are hints only.
    // Confirm against the current type table before every use, including cache hits.
    struct Row { uintptr_t mod; uint64_t reserved; uint32_t base,end; };
    for(uint32_t row=0; row<count; ++row){
        Row e{};
        if(!rd(tab+row*sizeof(Row),e) || e.mod<0x10000u || e.end<=e.base || e.end-e.base>200000u)continue;
        for(uint32_t idx:{cur.index,3661u,30751u}){
            if(!idx || idx<e.base || idx>=e.end)continue;
            uintptr_t recs=0;
            uint64_t type=0;
            if(rd(e.mod+0x30u,recs) && recs>=0x10000u &&
               rd(recs+static_cast<uintptr_t>(idx-e.base)*kStride+0x10u,type) && type==kObjectTaskType)
                return cur.index=idx;
        }
    }
    cur.index=0;
    uint32_t batches = 0;
    for (; cur.range < count; ++cur.range, cur.next = 0) {
        Row e{};
        uintptr_t recs = 0;
        if (!rd(tab + cur.range * sizeof(Row), e) || e.mod < 0x10000u || e.end <= e.base ||
            e.end - e.base > 200000u || !rd(e.mod + 0x30u, recs) || recs < 0x10000u)
            continue;
        for (uint32_t t = std::max(cur.next, e.base); t < e.end; t += kBatch) {
            if (batches++ >= 24) {
                cur.next = t;
                return why = "no_task_token(scanning)", 0;
            }
            const uint32_t n = std::min(kBatch, e.end - t);
            if (!rd(recs + static_cast<uintptr_t>(t - e.base) * kStride, buf, static_cast<size_t>(n) * kStride)) break;
            for (uint32_t i = 0; i < n; ++i) {
                uint64_t h = 0;
                std::memcpy(&h, buf + static_cast<size_t>(i) * kStride + 0x10u, 8);
                if (h == kObjectTaskType) return cur.index = t + i;
            }
        }
    }
    cur.range = 0, cur.next = 0;
    return why = "no_task_token(absent)", 0;
}

bool seh_pin(uint64_t holder[4], uintptr_t task) noexcept {
    std::memset(holder, 0, 32);
    __try {
        reinterpret_cast<void (*)(void*, void*)>(S().base + kRvaTaskPin)(holder, reinterpret_cast<void*>(task));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::memset(holder, 0, 32);
        return false;
    }
}

bool seh_unpin(uint64_t holder[4]) noexcept {
    __try {
        reinterpret_cast<void (*)(void*, void*)>(S().base + kRvaTaskUnpin)(holder, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uintptr_t resolve_strong(int32_t slot, uint32_t h) {
    const uintptr_t blk = tls_block(slot);
    uintptr_t heap = 0, slots = 0;
    uint32_t stride = 0;
    uint64_t tagged = 0;
    if (!h || !blk || !rd(blk + 0x1470u, heap) || heap < 0x10000u || !rd(heap + 0x1610u, slots) || slots < 0x10000u ||
        !rd(heap + 0x161Cu, stride) || stride < 8 || stride > 0x1000)
        return 0;
    if (!rd(slots + static_cast<uintptr_t>((h >> 4) & 0xFFFFFFu) * stride, tagged)) return 0;
    return static_cast<uintptr_t>(tagged & 0x00FFFFFFFFFFFFFFull);
}

// ---- natives ------------------------------------------------------------------------------------------------------

bool nat(uint64_t hash, vise::NativeCall& c, const char* what) {
    const vise_status_t st = vise::Host(S().host).invoke_native(hash, c);
    if (st != VISE_OK) {
        BLOGW("%s: invoke_native status %s (%d)", what, vise_status_name(st), static_cast<int>(st));
        return false;
    }
    return true;
}

// 2026-12-09 board picker: the model of the live / spawning board (kModels[S().cur]).
const ModelDef& cur_model() { return kModels[S().cur]; }

bool known_model(uint64_t key) {
    for (const ModelDef& m : kModels)
        if (m.key == key) return true;
    return false;
}

bool model_bool(uint64_t hash, const char* what) {
    vise::NativeCall c;
    c.push_u64(cur_model().key);
    return nat(hash, c, what) && c.return_bool(0);
}

void model_void(uint64_t hash, const char* what) {
    vise::NativeCall c;
    c.push_u64(cur_model().key);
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

vise::Vec3 ent_coords(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_bool(false);
    return nat(nh::GET_ENTITY_COORDS, c, "GET_ENTITY_COORDS") ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}

vise::Vec3 ent_rot(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_i32(2);
    return nat(nh::GET_ENTITY_ROTATION, c, "GET_ENTITY_ROTATION") ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}

vise::Vec3 ent_offset(const vise::NativeHandle& h, vise::Vec3 o) {
    vise::NativeCall c;
    c.push_handle(h);
    c.push_vec3(o);
    return nat(nh::GET_OFFSET_IN_WORLD, c, "GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS") ? c.return_vec3(0)
                                                                                    : vise::Vec3{NAN, NAN, NAN};
}

uint64_t ent_model(const vise::NativeHandle& h) {
    vise::NativeCall c;
    c.push_handle(h);
    return nat(nh::GET_ENTITY_MODEL, c, "GET_ENTITY_MODEL") ? c.return_u64(0) : 0;
}

vise::NativeHandle player_ped() {
    vise::NativeCall c;
    return nat(nh::PLAYER_PED_ID, c, "PLAYER_PED_ID") ? c.return_handle(0) : vise::NativeHandle{};
}

void set_visible(const vise::NativeHandle& h, bool v) { ent_set(nh::SET_ENTITY_VISIBLE, h, {v}, "SET_ENTITY_VISIBLE"); }

bool attached_to(const vise::NativeHandle& a, const vise::NativeHandle& b) {
    vise::NativeCall c;
    c.push_handle(a);
    c.push_handle(b);
    return nat(nh::IS_ENTITY_ATTACHED_TO_ENTITY, c, "IS_ENTITY_ATTACHED_TO_ENTITY") && c.return_bool(0);
}

// ---- maths --------------------------------------------------------------------------------------------------------

struct M3 {
    float m[3][3];  // m[row][col]; columns = images of the model axes
};

M3 from_quat(const SvQuat& q0) {
    float n = std::sqrt(q0.x * q0.x + q0.y * q0.y + q0.z * q0.z + q0.w * q0.w);
    if (!(n > 1e-6f)) n = 1.0f;
    const float x = q0.x / n, y = q0.y / n, z = q0.z / n, w = q0.w / n;
    return {{{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)},
             {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
             {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}}};
}

M3 mul(const M3& a, const M3& b) {
    M3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    return r;
}

vise::Vec3 apply(const M3& a, const float v[3]) {
    return {a.m[0][0] * v[0] + a.m[0][1] * v[1] + a.m[0][2] * v[2], a.m[1][0] * v[0] + a.m[1][1] * v[1] + a.m[1][2] * v[2],
            a.m[2][0] * v[0] + a.m[2][1] * v[1] + a.m[2][2] * v[2]};
}

// Model -> board frame: model x (across) -> x, model y (deck up) -> z, model z (along) -> -y. Rx(+90 deg).
constexpr M3 kModelToBoard = {{{1, 0, 0}, {0, 0, -1}, {0, 1, 0}}};

// Euler angles (radians) for SET_ENTITY_ROTATION rotation order 2, taken as R = Rz(z) * Rx(x) * Ry(y): pitch x =
// asin(forward.z), yaw z = atan2(-forward.x, forward.y), roll y = atan2(-right.z, up.z) (forward = column 1). [guess:
// matches GTA V's order 2 and the camera MatrixToEuler fast path; the per-second readback checks it in game.]
vise::Vec3 euler_yxz(const M3& r) {
    const float sx = std::clamp(r.m[2][1], -1.0f, 1.0f);
    const float x = std::asin(sx);
    float y, z;
    if (std::fabs(sx) < 0.9999f) {
        y = std::atan2(-r.m[2][0], r.m[2][2]);
        z = std::atan2(-r.m[0][1], r.m[1][1]);
    } else {  // gimbal: put it all in z
        y = 0.0f;
        z = std::atan2(r.m[1][0], r.m[0][0]);
    }
    return {x, y, z};
}

float dist(const vise::Vec3& a, const vise::Vec3& b) {
    return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
}
bool finite(const vise::Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// Entity placement for a board frame (origin `p` = the runtime's deck position, rotation `q`, GTA space).
// 2026-12-09 board picker: ref -> world = board_rot * kModelToBoard (the default board's model frame), model -> world =
// that * fix (model -> ref, identity for the skateboard). Offsets (ini board_offset_* + board_model_<id>_offset) are in
// the ref frame; the entity origin = p + Wref * off - Wmodel * deck. For the skateboard this is the 2026-12-08 formula.
void target_from(const SvVec3& p, const M3& board_rot) {
    State& s = S();
    const ModelDef& md = cur_model();
    const M3 wr = mul(board_rot, kModelToBoard);  // ref -> world
    M3 fx{};
    std::memcpy(fx.m, s.fix, sizeof(fx.m));
    const M3 w = mul(wr, fx);  // model -> world
    const float* mo = s.cfg.m_off[s.cur];  // side, forward, up
    const float off_ref[3] = {s.cfg.side + mo[0], s.cfg.up + mo[2], s.cfg.fwd + mo[1]};  // ref x, y (up), z (nose)
    const vise::Vec3 o = apply(wr, off_ref), c = apply(w, md.deck);
    const vise::Vec3 d{o.x - c.x, o.y - c.y, o.z - c.z};
    s.board_pos = p;
    std::memcpy(s.board_rot, board_rot.m, sizeof(s.board_rot));
    s.have_board = true;
    s.target = {p.x + d.x, p.y + d.y, p.z + d.z};
    s.target_rot = euler_yxz(w);
    const float up[3] = {0, 1, 0}, nose[3] = {0, 0, 1};
    s.target_up = apply(wr, up);
    s.target_nose = apply(wr, nose);  // ref +z = the runtime's long axis q*(0,-1,0) (SK8V: the facing end)
    std::memcpy(s.target_w, w.m, sizeof(s.target_w));
    s.have_target = finite(s.target) && finite(s.target_rot);
}

// 2026-12-09 board picker: model -> ref for kModels[s.cur] and the ini rot (pitch about ref x, roll about the nose,
// yaw about up: T = Ry(yaw) Rx(pitch) Rz(roll)); fix = T * A^T with A = [across | up | nose] in model axes.
void compute_fix() {
    State& s = S();
    const ModelDef& md = cur_model();
    auto axis = [](const char* a, float v[3]) {
        v[0] = v[1] = v[2] = 0.0f;
        const int k = a[1] == 'x' ? 0 : a[1] == 'y' ? 1 : 2;
        v[k] = a[0] == '-' ? -1.0f : 1.0f;
    };
    float up[3], nose[3];
    axis(md.up, up);
    axis(md.nose, nose);
    const float across[3] = {up[1] * nose[2] - up[2] * nose[1], up[2] * nose[0] - up[0] * nose[2],
                             up[0] * nose[1] - up[1] * nose[0]};
    M3 rt{};  // A^T: rows = across, up, nose (model -> ref)
    for (int j = 0; j < 3; ++j) {
        rt.m[0][j] = across[j];
        rt.m[1][j] = up[j];
        rt.m[2][j] = nose[j];
    }
    constexpr float d2r = kPi / 180.0f;
    const float* r = s.cfg.m_rot[s.cur];
    const float px = r[0] * d2r, rz = r[1] * d2r, yy = r[2] * d2r;
    const M3 rx_ = {{{1, 0, 0}, {0, std::cos(px), -std::sin(px)}, {0, std::sin(px), std::cos(px)}}};
    const M3 ry_ = {{{std::cos(yy), 0, std::sin(yy)}, {0, 1, 0}, {-std::sin(yy), 0, std::cos(yy)}}};
    const M3 rz_ = {{{std::cos(rz), -std::sin(rz), 0}, {std::sin(rz), std::cos(rz), 0}, {0, 0, 1}}};
    const M3 f = mul(mul(mul(ry_, rx_), rz_), rt);
    std::memcpy(s.fix, f.m, sizeof(s.fix));
    for (int j = 0; j < 3; ++j) {  // ref up / nose in model axes = rows 1 / 2 of fix (fix is a rotation)
        s.mup[j] = f.m[1][j];
        s.mnose[j] = f.m[2][j];
    }
}

// Deck point above the ground for a board lying flat (skateboard: the ini board_ground_clearance + deck centre y).
float deck_height() {
    const State& s = S();
    return s.cur == 0 ? s.cfg.ground_clearance + kDeckCentre[1] : cur_model().deck_above_low;
}

M3 rot_z(float a) {
    const float c = std::cos(a), sn = std::sin(a);
    return {{{c, -sn, 0}, {sn, c, 0}, {0, 0, 1}}};
}

void place() {
    State& s = S();
    if (!s.have_target) return;
    vise::NativeCall c;
    c.push_handle(s.ent);
    c.push_vec3(s.target);
    c.push_bool(false);
    c.push_bool(false);
    c.push_bool(false);
    c.push_f32(-1.0f);
    nat(nh::SET_ENTITY_COORDS_NO_OFFSET, c, "SET_ENTITY_COORDS_NO_OFFSET");
    vise::NativeCall r;
    r.push_handle(s.ent);
    r.push_vec3(s.target_rot);
    r.push_i32(2);
    r.push_bool(true);
    nat(nh::SET_ENTITY_ROTATION, r, "SET_ENTITY_ROTATION");
    ++s.placed;
}

// ---- lifecycle ----------------------------------------------------------------------------------------------------

void set_label(const char* l) {
    State& s = S();
    std::snprintf(s.label, sizeof(s.label), "%s", l);
}

void fail(const char* why) {
    State& s = S();
    s.why = why;
    s.st = St::failed;
    BLOGW("spawn failed: %s", why);
    set_label("Board: failed (see log)");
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
    alignas(16) vise::NativeHandle a = h;  // the native zeroes 16 bytes at the pointer (vmovups)
    vise::NativeCall c;
    c.push_u64(reinterpret_cast<uint64_t>(&a));
    nat(hash, c, what);
}

// Deletes one board entity, escalating like vise-menu's cleanup, and queues a next-tick DOES_ENTITY_EXIST readback.
// Logs the script program current now and the one that created it: in GTA VI an object belongs to the program that
// created it, and the elected VISE script program can change between spawn and delete (tokens 3661 / 30751 in the
// 2026-12-08 log); SET_ENTITY_AS_MISSION_ENTITY(e, 1, 1) first takes it over for the current program [guess].
void delete_entity(const vise::NativeHandle& h, const char* why) {
    State& s = S();
    if (!h.valid() || !exists(h)) return;
    int32_t slot = -1;
    const uintptr_t prog = engine_ready() ? current_program(slot) : 0;
    uintptr_t owner = 0;
    for (const Spawned& sp : s.spawned)
        if (sp.h.hi == h.hi && sp.h.lo == h.lo) owner = sp.program;
    ent_set(nh::SET_ENTITY_AS_MISSION_ENTITY, h, {true, true}, "SET_ENTITY_AS_MISSION_ENTITY");
    delete_ptr(nh::DELETE_OBJECT, h, "DELETE_OBJECT");
    const bool e1 = exists(h);
    bool e2 = e1, e3 = e1;
    if (e1) {
        delete_ptr(nh::DELETE_ENTITY, h, "DELETE_ENTITY");
        e3 = e2 = exists(h);
    }
    if (e2) {
        vise::NativeCall c;
        c.push_handle(h);
        nat(nh::DELETE_ENTITY_DEFERRED, c, "_DELETE_ENTITY_DEFERRED");
        e3 = exists(h);
    }
    BLOGI("delete (%s): handle %016llX:%016llX; program now 0x%llX (TLS slot %d), created by 0x%llX (%s); "
          "SET_ENTITY_AS_MISSION_ENTITY(1,1), DELETE_OBJECT -> exists %d%s%s (same tick; next-tick readback follows)",
          why, static_cast<unsigned long long>(h.hi), static_cast<unsigned long long>(h.lo),
          static_cast<unsigned long long>(prog), slot, static_cast<unsigned long long>(owner),
          !owner ? "unknown" : owner == prog ? "same" : "OTHER program", e1 ? 1 : 0,
          e1 ? (e2 ? ", DELETE_ENTITY -> exists 1" : ", DELETE_ENTITY -> exists 0") : "",
          e2 ? (e3 ? ", _DELETE_ENTITY_DEFERRED -> exists 1" : ", _DELETE_ENTITY_DEFERRED -> exists 0") : "");
    s.pending.push_back({h, 0, why});
}

void delete_board(const char* why) {
    State& s = S();
    if (!s.ent.valid()) return;
    delete_entity(s.ent, why);
    s.ent = {};
    s.st = St::none;
    s.want = Mode::off;
    s.hidden = false;
    s.have_target = false;
    s.grounded = false;
    set_label("Board: none");
}

// Next-tick readback of every delete; a board that survives 3 ticks is hidden instead (and stays in the list for
// "Delete all skate boards").
void pending_tick() {
    State& s = S();
    for (size_t i = 0; i < s.pending.size();) {
        PendingDelete& d = s.pending[i];
        ++d.age;
        const bool e = exists(d.h);
        if (d.age == 1)
            BLOGI("delete readback (%s, next tick): handle %016llX:%016llX DOES_ENTITY_EXIST %d -> %s", d.why.c_str(),
                  static_cast<unsigned long long>(d.h.hi), static_cast<unsigned long long>(d.h.lo), e ? 1 : 0,
                  e ? "STILL THERE" : "deleted");
        if (!e) {
            s.spawned.erase(std::remove_if(s.spawned.begin(), s.spawned.end(),
                                           [&](const Spawned& sp) { return sp.h.hi == d.h.hi && sp.h.lo == d.h.lo; }),
                            s.spawned.end());
            s.pending.erase(s.pending.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        if (d.age >= 3) {
            set_visible(d.h, false);
            const bool vis = ent_bool(nh::IS_ENTITY_VISIBLE, d.h, "IS_ENTITY_VISIBLE");
            BLOGW("delete (%s): handle %016llX:%016llX still exists after 3 ticks: hidden instead (visible now %d); "
                  "'Delete all skate boards' retries it",
                  d.why.c_str(), static_cast<unsigned long long>(d.h.hi), static_cast<unsigned long long>(d.h.lo),
                  vis ? 1 : 0);
            s.pending.erase(s.pending.begin() + static_cast<std::ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void delete_all() {
    State& s = S();
    size_t live = 0, other = 0;
    const size_t known = s.spawned.size();
    const std::vector<Spawned> list = s.spawned;
    for (const Spawned& sp : list) {
        if (!exists(sp.h)) continue;
        if (!known_model(ent_model(sp.h))) {  // handle reused by something else: leave it (2026-12-09: any board model)
            ++other;
            continue;
        }
        ++live;
        if (s.ent.valid() && sp.h.hi == s.ent.hi && sp.h.lo == s.ent.lo) delete_board("delete all");
        else delete_entity(sp.h, "delete all");
    }
    if (s.st == St::live && s.ent.valid()) delete_board("delete all (current)");
    BLOGI("delete all: %zu boards spawned this session, %zu still existed (deleting; readback next tick), %zu handles "
          "now hold another model (left alone); boards from earlier game sessions are not known to the plugin",
          known, live, other);
}

const char* mode_name(Mode m) {
    return m == Mode::ride ? "ride" : m == Mode::test ? "test" : m == Mode::idle ? "idle" : "off";
}

void begin(Mode m);
int model_index(const char* id);

// 2026-12-09 boardload: the model a spawn of choice `m` really uses. A w_* gun (weapon_asset) goes to its substitute
// (ModelDef alt, the gun-shop display prop) unless ini board_weapon_direct=1; a model that failed this session goes to
// its substitute, else to the skateboard. `why` (optional) says which rule applied.
int resolve_model(int m, const char** why = nullptr) {
    State& s = S();
    if (why) *why = "chosen";
    for (int step = 0; step < 4; ++step) {
        if (m < 0 || m >= kModelCount) break;
        const ModelDef& d = kModels[m];
        const int a = d.alt ? model_index(d.alt) : -1;
        if (d.weapon_asset && !s.cfg.weapon_direct && a >= 0 && a != m) {
            if (why) *why = "weapon archetype: its shop prop (ini board_weapon_direct=0)";
            m = a;
            continue;
        }
        if (!s.bad[m]) return m;
        if (a < 0 || a == m) break;
        if (why) *why = "failed earlier this session: its substitute";
        m = a;
    }
    if (why) *why = "failed earlier this session: the skateboard";
    return 0;
}

// 2026-12-09 board picker: a non-default model failed (not in the cdimage, a ped / vehicle, not loaded in time, create
// refused): skip it until the game restarts and spawn its substitute (2026-12-09 boardload: ModelDef alt) or the
// skateboard instead. The saved choice is kept.
void fallback(const char* why) {
    State& s = S();
    if (s.cur == 0) return fail(why);
    const ModelDef& md = cur_model();
    s.bad[s.cur] = true;
    const int next = resolve_model(s.sel);
    BLOGW("model '%s' (%s 0x%016llX) failed: %s -> falling back to '%s' (%s) for this session (the choice stays "
          "saved)",
          md.id, md.name, static_cast<unsigned long long>(md.key), why, kModels[next].id, kModels[next].name);
    model_void(nh::SET_MODEL_AS_NO_LONGER_NEEDED, "SET_MODEL_AS_NO_LONGER_NEEDED");
    s.st = St::none;
    if (s.want == Mode::off) return;
    begin(s.want);  // sel is bad now: picks the substitute / the skateboard
}

// ---- 2026-12-09 boardload: the skateboard's vise-vfs override, read back from vise.log ----------------------------
// vise-vfs binds bin\mods\stream\vise_skate\mint_skateboards_dsp_01a.zdr when its stream hook attaches (after
// RawStreamer starts, i.e. after the plugins' first ticks). If the stock rack drawable is resident at that moment (a
// shop near the spawn point places mint_skateboards_dsp_01a: 24 map sections reference it, vicerpf refs [static]) it
// logs [stream:skipped_loaded] and never retries in that session (stream_hook.cpp sync only revisits Pending /
// BoundToRaw entries [static]): the stock five-deck rack shows (vise.log 2026-12-09: 4 of 37 sessions [game]). A
// Rescan (VISE Menu > vise-vfs) re-binds it and logs [stream:replaced_late] once the drawable is not loaded.
constexpr const char* kVfsFile = "mint_skateboards_dsp_01a.zdr";

// Scans vise.log from the last offset for "[vise-vfs] [stream:<kind>] ...mint_skateboards_dsp_01a.zdr" lines; the
// file is rewritten at each game start (smaller than the offset -> from the top). Cheap: only the new bytes are read.
void vfs_scan() {
    State& s = S();
    if (s.log_path.empty()) return;
    HANDLE h = CreateFileW(s.log_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size)) {
        CloseHandle(h);
        return;
    }
    const uint64_t end = static_cast<uint64_t>(size.QuadPart);
    if (end < s.log_off) {  // a new log (game restarted with the plugin loaded is impossible, but stay safe)
        s.log_off = 0;
        s.vfs_seq = 0;
        std::snprintf(s.vfs_kind, sizeof(s.vfs_kind), "none");
    }
    std::string buf;
    if (end > s.log_off) {
        const uint64_t want = std::min<uint64_t>(end - s.log_off, 64ull << 20);
        buf.resize(static_cast<size_t>(want));
        LARGE_INTEGER at{};
        at.QuadPart = static_cast<LONGLONG>(s.log_off);
        DWORD got = 0;
        if (!SetFilePointerEx(h, at, nullptr, FILE_BEGIN) ||
            !ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr))
            got = 0;
        buf.resize(got);
    }
    CloseHandle(h);
    const size_t last_nl = buf.rfind('\n');
    if (last_nl == std::string::npos) return;  // no complete line yet
    s.log_off += last_nl + 1;
    size_t p = 0;
    while (p <= last_nl) {
        const size_t e = buf.find('\n', p);
        const std::string_view line(buf.data() + p, e - p);
        p = e + 1;
        const size_t k = line.find("[vise-vfs] [stream:");
        if (k == std::string_view::npos || line.find(kVfsFile) == std::string_view::npos) continue;
        const size_t a = k + 19, b = line.find(']', a);
        if (b == std::string_view::npos || b - a >= sizeof(s.vfs_kind)) continue;
        std::memcpy(s.vfs_kind, line.data() + a, b - a);
        s.vfs_kind[b - a] = 0;
        ++s.vfs_seq;
    }
}

// The override is in place: bound at mount, or replaced late (not loaded when bound).
bool vfs_good(const char* k) {
    return !std::strcmp(k, "replaced_late") || !std::strcmp(k, "intercepted_at_mount") || !std::strcmp(k, "bound");
}

const char* vfs_meaning(const char* k) {
    return vfs_good(k)                            ? "the edited skateboard (vise-vfs override bound)"
           : !std::strcmp(k, "skipped_loaded")    ? "the STOCK rack: its drawable was resident when vise-vfs bound the "
                                                    "file, so the override is not used this session"
           : !std::strcmp(k, "none")              ? "no vise-vfs line about the file (vise-vfs not loaded, the file "
                                                    "missing from mods\\stream, or not bound yet): the stock rack"
                                                  : "vise-vfs reported a failure: the stock rack";
}

// begin() for the skateboard: log the override state; enter the refresh wait when the stock drawable is resident.
// Returns true when the refresh wait started.
bool vfs_check_on_spawn() {
    State& s = S();
    if (!s.cfg.override_check) return false;
    vfs_scan();
    if (std::strcmp(s.vfs_logged, s.vfs_kind) != 0) {
        std::snprintf(s.vfs_logged, sizeof(s.vfs_logged), "%s", s.vfs_kind);
        logf(vfs_good(s.vfs_kind) ? VISE_LOG_INFO : VISE_LOG_WARN,
             "skateboard override (vise.log, last vise-vfs line about %s): %s -> %s", kVfsFile, s.vfs_kind,
             vfs_meaning(s.vfs_kind));
    }
    // 2026-12-10: "none" (vise-vfs has not bound the file yet) waits too: requesting now would load the stock drawable
    // first and make vise-vfs skip the override (2026-12-10-ztyp-custom-board.md)
    const bool unbound = !std::strcmp(s.vfs_kind, "none");
    if ((!unbound && std::strcmp(s.vfs_kind, "skipped_loaded") != 0) || s.cfg.override_wait_ms <= 0) return false;
    if (s.refresh_gaveup == s.vfs_seq) {
        // waited for this skipped_loaded line already: a second wait only if the drawable left memory since
        if (model_bool(nh::HAS_MODEL_LOADED, "HAS_MODEL_LOADED")) return false;
    }
    s.st = St::refresh;
    s.refresh_since = GetTickCount64();
    s.refresh_next_load = s.refresh_next_scan = 0;
    s.refresh_loaded = -1;
    model_void(nh::SET_MODEL_AS_NO_LONGER_NEEDED, "SET_MODEL_AS_NO_LONGER_NEEDED");
    if (unbound)
        BLOGW("skateboard override: waiting up to %d ms (ini board_override_wait_ms) for vise-vfs to bind %s before "
              "requesting the board (a request first would load the stock drawable)", s.cfg.override_wait_ms, kVfsFile);
    else
    BLOGW("skateboard override: waiting up to %d ms (ini board_override_wait_ms) for the edited board: the plugin "
          "released the model; once HAS_MODEL_LOADED reads 0 (the stock drawable left memory: move away from shops "
          "with skateboard racks) use VISE Menu > Extensions > vise-vfs > 'Rescan mods/ & mods/stream/' and the board "
          "spawns as soon as vise-vfs logs replaced_late",
          s.cfg.override_wait_ms);
    set_label("Board: waiting for the vise-vfs override");
    return true;
}

// St::refresh, every tick: HAS_MODEL_LOADED every 500 ms (logged on change), vise.log every 1 s; the edited board
// bound -> load / create; the wait over -> load / create the stock one (logged, no second wait for the same line).
void refresh_tick() {
    State& s = S();
    const ULONGLONG now = GetTickCount64();
    if (now >= s.refresh_next_load) {
        s.refresh_next_load = now + 500;
        const int l = model_bool(nh::HAS_MODEL_LOADED, "HAS_MODEL_LOADED") ? 1 : 0;
        if (l != s.refresh_loaded) {
            s.refresh_loaded = l;
            BLOGI("skateboard override wait (%llu ms): HAS_MODEL_LOADED %d -> %s", now - s.refresh_since, l,
                  l ? "the stock drawable is still resident (held by the world or another board)"
                    : "not loaded: a vise-vfs Rescan now binds the edited board (replaced_late)");
        }
    }
    if (now >= s.refresh_next_scan) {
        s.refresh_next_scan = now + 1000;
        vfs_scan();
        if (vfs_good(s.vfs_kind)) {
            std::snprintf(s.vfs_logged, sizeof(s.vfs_logged), "%s", s.vfs_kind);
            BLOGI("skateboard override: vise-vfs now reports %s after %llu ms -> loading the edited board", s.vfs_kind,
                  now - s.refresh_since);
            s.st = St::model;
            s.model_since = now;
            s.model_ticks = 0;
            s.next_request = 0;
            set_label("Board: loading model");
            return;
        }
    }
    if (now - s.refresh_since >= static_cast<ULONGLONG>(s.cfg.override_wait_ms)) {
        s.refresh_gaveup = s.vfs_seq;
        BLOGW("skateboard override: still %s after %llu ms (HAS_MODEL_LOADED %d) -> the stock rack this time; no new "
              "wait until the drawable leaves memory (then a Stop / Start or a model change retries)",
              s.vfs_kind, now - s.refresh_since, s.refresh_loaded);
        s.st = St::model;
        s.model_since = now;
        s.model_ticks = 0;
        s.next_request = 0;
        set_label("Board: loading model");
    }
}

void begin(Mode m) {
    State& s = S();
    s.want = m;
    if (s.st == St::live || s.st == St::refresh || s.st == St::model || s.st == St::submit || s.st == St::wait) return;
    if (!engine_ready()) return fail("engine checks failed (see the engine line)");
    // 2026-12-09 board picker: a new entity takes the selected model (2026-12-09 boardload: its substitute / the
    // skateboard when that one failed earlier or is a w_* gun archetype)
    const char* rule = "chosen";
    s.cur = resolve_model(s.sel, &rule);
    if (s.cur != s.sel)
        BLOGI("model '%s' -> '%s' (%s): %s", kModels[s.sel].id, kModels[s.cur].id, kModels[s.cur].name, rule);
    compute_fix();
    s.st = St::model;
    s.model_since = GetTickCount64();
    s.model_ticks = 0;
    s.next_request = 0;
    s.submit_retries = 0;
    const ModelDef& md = cur_model();
    const bool cd = model_bool(nh::IS_MODEL_IN_CDIMAGE, "IS_MODEL_IN_CDIMAGE");
    const bool valid = model_bool(nh::IS_MODEL_VALID, "IS_MODEL_VALID");
    const bool ped = model_bool(nh::IS_MODEL_A_PED, "IS_MODEL_A_PED");
    const bool veh = model_bool(nh::IS_MODEL_A_VEHICLE, "IS_MODEL_A_VEHICLE");
    BLOGI("spawn (%s): model '%s' %s 0x%016llX in cdimage %d valid %d ped %d vehicle %d; archetype size %.3f x %.3f x "
          "%.3f m",
          mode_name(m), md.id, md.name, static_cast<unsigned long long>(md.key), cd ? 1 : 0, valid ? 1 : 0, ped ? 1 : 0,
          veh ? 1 : 0, md.size[0], md.size[1], md.size[2]);
    if (s.cur != 0 && (!cd || ped || veh))
        return fallback(!cd ? "IS_MODEL_IN_CDIMAGE false" : ped ? "it is a ped model" : "it is a vehicle model");
    if (s.cur == 0 && vfs_check_on_spawn()) return;  // 2026-12-09 boardload: stock drawable resident -> wait
    set_label("Board: loading model");
}

void configure() {
    State& s = S();
    ent_set(nh::SET_ENTITY_AS_MISSION_ENTITY, s.ent, {true, true}, "SET_ENTITY_AS_MISSION_ENTITY");
    ent_set(nh::SET_ENTITY_COLLISION, s.ent, {false, false, false}, "SET_ENTITY_COLLISION");
    ent_set(nh::FREEZE_ENTITY_POSITION, s.ent, {true}, "FREEZE_ENTITY_POSITION");
    model_void(nh::SET_MODEL_AS_NO_LONGER_NEEDED, "SET_MODEL_AS_NO_LONGER_NEEDED");
    const uint64_t model = ent_model(s.ent);
    const bool coll_off = ent_bool(nh::GET_ENTITY_COLLISION_DISABLED, s.ent, "GET_ENTITY_COLLISION_DISABLED");
    const bool frz = ent_bool(nh::IS_ENTITY_FROZEN, s.ent, "_IS_ENTITY_FROZEN");
    const vise::Vec3 at = ent_coords(s.ent);
    const ModelDef& md = cur_model();
    BLOGI("spawned: handle %016llX:%016llX model 0x%016llX (%s), collision disabled %d, frozen %d, at (%.2f, %.2f, "
          "%.2f) asked (%.2f, %.2f, %.2f)",
          static_cast<unsigned long long>(s.ent.hi), static_cast<unsigned long long>(s.ent.lo),
          static_cast<unsigned long long>(model), model == md.key ? "ok" : "OTHER MODEL", coll_off ? 1 : 0,
          frz ? 1 : 0, at.x, at.y, at.z, s.spawn_at.x, s.spawn_at.y, s.spawn_at.z);
    // 2026-12-09 board picker: the transform applied to this model
    const float* mo = s.cfg.m_off[s.cur];
    const float* mr = s.cfg.m_rot[s.cur];
    BLOGI("model '%s' (%s): up %s nose %s, deck point (%.4f, %.4f, %.4f) model m, %.4f m above its lowest point; "
          "offsets side %.3f forward %.3f up %.3f m (board_offset_* + board_model_%s_offset), rot pitch %.1f roll %.1f "
          "yaw %.1f deg (board_model_%s_rot); carry %s",
          md.id, md.display, md.up, md.nose, md.deck[0], md.deck[1], md.deck[2], deck_height(), s.cfg.side + mo[0],
          s.cfg.fwd + mo[1], s.cfg.up + mo[2], md.id, mr[0], mr[1], mr[2], md.id,
          !md.carry && !s.cfg.carry_all     ? "hidden while in hand"
          : s.cur == 0 || s.cfg.attach_all  ? "runtime carry transform, fixed hand attach as fallback"
                                            : "runtime carry transform, hidden instead of the hand attach");
    s.next_readback = 0;
    s.next_reassert = GetTickCount64() + 1000;
    s.placed = 0;
    s.hidden = false;
}

// Idle / test board flat on the ground: deck along `yaw`, model origin `ground_clearance` above the ground under
// (x, y) (wheels on the ground), probed from zref + 1.5 m down. Returns false while the probe fails (retried).
bool ground_target(float x, float y, float zref, float yaw) {
    State& s = S();
    float gz = NAN;
    if (!ground_z(x, y, zref + 1.5f, gz)) {
        if (!s.ground_fail_logged) BLOGW("ground probe failed under (%.2f, %.2f) from z %.2f: retrying", x, y, zref + 1.5f);
        s.ground_fail_logged = true;
        return false;
    }
    s.ground_fail_logged = false;
    const SvVec3 p{x, y, gz + deck_height()};  // deck point above the ground (2026-12-09 board picker: per model)
    target_from(p, rot_z(yaw));
    if (!s.grounded || std::fabs(gz - s.ground_z) > 0.01f)
        BLOGI("grounded (%s): ground z %.3f under (%.2f, %.2f) -> origin z %.3f (clearance %.4f), yaw %.1f deg",
              s.want == Mode::idle ? "idle" : "test", gz, x, y, s.target.z, s.cfg.ground_clearance, yaw * 180.0f / kPi);
    s.ground_z = gz;
    s.grounded = true;
    return true;
}

// Where to spawn / place a test board: `test_distance` m in front of the player, deck along the heading, on the ground.
void test_target() {
    State& s = S();
    const vise::NativeHandle ped = player_ped();
    vise::NativeCall c;
    c.push_handle(ped);
    const float hd = nat(nh::GET_ENTITY_HEADING, c, "GET_ENTITY_HEADING") ? c.return_f32(0) : 0.0f;
    const vise::Vec3 at = ent_coords(ped);
    if (!finite(at)) return;
    const float fx = -std::sin(hd), fy = std::cos(hd);  // GTA forward for heading h (radians)
    s.idle_x = at.x + fx * s.cfg.test_distance;
    s.idle_y = at.y + fy * s.cfg.test_distance;
    s.idle_zref = at.z;
    s.idle_yaw = hd;
    if (ground_target(s.idle_x, s.idle_y, s.idle_zref, s.idle_yaw)) return;
    // no ground yet (collision streaming): feet estimate until the probe works
    const SvVec3 p{s.idle_x, s.idle_y, at.z - s.cfg.ped_z_offset + deck_height()};
    target_from(p, rot_z(hd));
}

void spawn_tick() {
    State& s = S();
    if (s.st == St::refresh) {  // 2026-12-09 boardload
        refresh_tick();
        if (s.st != St::model) return;
    }
    const ULONGLONG now = GetTickCount64();
    if (s.st == St::model) {
        ++s.model_ticks;
        if (s.cur != 0 && s.model_ticks > s.cfg.model_load_ticks) {  // 2026-12-09 board picker
            char b[128];
            std::snprintf(b, sizeof(b), "not loaded after %d ticks / %llu ms (ini board_model_load_ticks)",
                          s.model_ticks - 1, now - s.model_since);
            return fallback(b);
        }
        if (now - s.model_since > 10000) {
            if (s.cur != 0) return fallback("not loaded after 10 s");
            return fail("model not loaded after 10 s (vise-vfs file or archetype?)");
        }
        if (now >= s.next_request) {
            s.next_request = now + 500;
            model_void(nh::REQUEST_MODEL, "REQUEST_MODEL");
        }
        if (!model_bool(nh::HAS_MODEL_LOADED, "HAS_MODEL_LOADED")) return;
        BLOGI("model '%s' loaded after %llu ms / %d ticks", cur_model().id, now - s.model_since, s.model_ticks);
        if (!s.dims_logged[s.cur]) {  // 2026-12-09 board picker: the game's own model box, once per model
            s.dims_logged[s.cur] = true;
            Out16 lo{}, hi{};
            for (int k = 0; k < 4; ++k) lo.v[k] = hi.v[k] = NAN;
            vise::NativeCall c;
            c.push_u64(cur_model().key);
            c.push_u64(reinterpret_cast<uint64_t>(&lo));
            c.push_u64(reinterpret_cast<uint64_t>(&hi));
            if (nat(nh::GET_MODEL_DIMENSIONS, c, "GET_MODEL_DIMENSIONS")) {
                const float* a = cur_model().size;
                BLOGI("GET_MODEL_DIMENSIONS('%s'): min (%.3f, %.3f, %.3f) max (%.3f, %.3f, %.3f) = %.3f x %.3f x %.3f m; "
                      "archetype box (static) %.3f x %.3f x %.3f m",
                      cur_model().id, lo.v[0], lo.v[1], lo.v[2], hi.v[0], hi.v[1], hi.v[2], hi.v[0] - lo.v[0],
                      hi.v[1] - lo.v[1], hi.v[2] - lo.v[2], a[0], a[1], a[2]);
            }
        }
        s.st = St::submit;
    }
    if (s.st == St::submit) {
        // spawn point: under the player for a ride (moved every tick anyway), in front of the player for a test
        const vise::NativeHandle ped = player_ped();
        vise::Vec3 at = ent_coords(ped);
        if (s.want == Mode::test) {
            test_target();
            if (s.have_target) at = s.target;
        }
        if (!finite(at)) return;
        s.spawn_at = at;
        int32_t slot = -1;
        const char* why = "";
        const uint32_t token = object_token(slot, why);
        if (!token) {
            if (++s.submit_retries < 300) return;  // no_tls_prog / scanning: transient, retry next tick
            return fail(why);
        }
        vise::NativeCall c;  // {model, v3, 0 net, 1 host, 0, dynamic 0, force_object 0, flags 0, 0, token}
        c.push_u64(cur_model().key);  // 2026-12-09 board picker
        c.push_vec3(at);
        c.push_u64(0);
        c.push_u64(1);
        c.push_u64(0);
        c.push_u64(0);
        c.push_u64(0);
        c.push_u64(0);
        c.push_u64(0);
        c.push_u64(token);
        if (!nat(nh::CREATE_OBJECT_NO_OFFSET, c, "CREATE_OBJECT_NO_OFFSET")) return fail("CREATE_OBJECT_NO_OFFSET call");
        const uintptr_t task = static_cast<uintptr_t>(c.return_u64(0));
        if (task < 0x10000u || !readable(task, 0x40)) {
            char b[64];
            std::snprintf(b, sizeof(b), "bad task pointer 0x%llX", static_cast<unsigned long long>(task));
            return fail(b);
        }
        if (!seh_pin(s.holder, task)) {
            s.engine_ok = false;  // 2026-12-09 audit: a faulting engine call stays off for the session (rule 8)
            return fail("task pin faulted (engine path off until restart)");
        }
        s.strong = static_cast<uint32_t>(s.holder[0]);
        if (!s.strong) return fail("task pin gave no strong handle");
        s.pinned = true;
        s.tls_slot = slot;
        s.spawn_prog = current_program(slot);
        s.frames = 0;
        s.st = St::wait;
        BLOGI("CREATE_OBJECT_NO_OFFSET: token %u (TLS slot %d), task 0x%llX pinned (strong 0x%X), at (%.2f, %.2f, %.2f)",
              token, slot, static_cast<unsigned long long>(task), s.strong, at.x, at.y, at.z);
        set_label("Board: spawning");
        return;
    }
    if (s.st == St::wait) {
        const uintptr_t a = resolve_strong(s.tls_slot, s.strong);
        uint64_t q[8] = {};
        if (a >= 0x10000u && rd(a, q, sizeof(q))) {
            const uint32_t status = static_cast<uint32_t>((q[2] >> 16) & 0xFFu);
            if (status >= 5u) {  // finished: only now unpin
                const uint64_t err = q[4];
                const vise::NativeHandle h{q[5], q[6]};
                if (!seh_unpin(s.holder)) {
                    s.engine_ok = false;  // 2026-12-09 audit: off for the session after a fault (rule 8)
                    BLOGW("task unpin faulted: engine path off until restart");
                }
                s.pinned = false;
                BLOGI("task finished after %d ticks: status %u error 0x%llX handle %016llX:%016llX", s.frames, status,
                      static_cast<unsigned long long>(err), static_cast<unsigned long long>(h.hi),
                      static_cast<unsigned long long>(h.lo));
                if (status != 5u || err != 0 || !h.valid()) {
                    if (s.cur != 0) return fallback("the engine refused the create task");  // 2026-12-09 board picker
                    return fail("the engine refused the create task");
                }
                s.ent = h;
                s.spawned.push_back({h, s.spawn_prog});
                if (!exists(s.ent)) return fail("DOES_ENTITY_EXIST false right after the task");
                s.st = St::live;
                configure();
                set_label("Board: spawned");
                BLOGI("created by script program 0x%llX; %zu boards spawned this session",
                      static_cast<unsigned long long>(s.spawn_prog), s.spawned.size());
                if (s.want == Mode::off) delete_board("stopped while spawning");
                return;
            }
        }
        if (++s.frames >= 300) {
            // Never unpin a task that is still running (corrupts the script heap): leave it pinned.
            s.pinned = false;
            return fail("create task still running after 300 ticks (left pinned)");
        }
    }
}

bool seh_get_state(SvLifecycleGetStateFn f, const void* rt, SvLifecycleState* st, uint32_t* ok) noexcept {
    __try {
        *ok = f(rt, st);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Board in hand (SK8V lifecycle: RELEASED, or possession 1 = held) -> hidden. [guess: possession values]
bool in_hand(HMODULE rt_mod, const void* rt) {
    State& s = S();
    s.life_ok = false;
    if (!rt_mod || !rt || s.rt_fault) return false;
    if (rt_mod != s.rt_mod) {
        s.rt_mod = rt_mod;
        s.get_state = reinterpret_cast<SvLifecycleGetStateFn>(GetProcAddress(rt_mod, "sv_lifecycle_get_state"));
        BLOGI("runtime export sv_lifecycle_get_state %s", s.get_state ? "found" : "missing (board never hidden)");
    }
    if (!s.get_state) return false;
    SvLifecycleState st{};
    st.size = sizeof(st);
    uint32_t ok = 0;
    const bool good = seh_get_state(s.get_state, rt, &st, &ok);
    if (!good) {
        s.rt_fault = true;
        BLOGW("sv_lifecycle_get_state faulted: in-hand hiding off");
        return false;
    }
    if (!ok) return false;
    s.life_ok = true;
    if (st.phase != s.phase || st.board_possession != s.possession) {
        BLOGI("lifecycle phase %u, board possession %u, skate state %u", st.phase, st.board_possession,
              st.skate_state);
        s.phase = st.phase;
        s.possession = st.board_possession;
    }
    // 2026-12-09 boardhand: possession 1 only (ini board_in_hand_rule=1, default). The phase stays RELEASED after the
    // player drops / throws the board on foot (SK8V lifecycle.rs leaves RELEASED only on a remount), so the old rule
    // carried a free board: vise.log 2026-12-09 "lifecycle phase 4, board possession 2" -> "runtime carry transform ->
    // fixed hand attach ... runtime board 2.21 m from the ped" = the board snapped into the hand [in game, log].
    if (s.cfg.hand_rule.load() != 0) return st.board_possession == 1u;
    return st.phase == SV_LIFECYCLE_RELEASED || st.board_possession == 1u;
}

void readback(const char* mode) {
    State& s = S();
    const vise::Vec3 at = ent_coords(s.ent);
    const vise::Vec3 rot = ent_rot(s.ent);
    const vise::Vec3 o = ent_offset(s.ent, {s.mup[0], s.mup[1], s.mup[2]});  // deck up in model axes (2026-12-09)
    const vise::Vec3 up{o.x - at.x, o.y - at.y, o.z - at.z};
    const float up_err = std::acos(std::clamp(up.x * s.target_up.x + up.y * s.target_up.y + up.z * s.target_up.z,
                                              -1.0f, 1.0f)) * 180.0f / kPi;
    BLOGI("%s: at (%.3f, %.3f, %.3f) target (%.3f, %.3f, %.3f) off %.3f m | rot (%.3f, %.3f, %.3f) set (%.3f, %.3f, "
          "%.3f) rad | deck up (%.2f, %.2f, %.2f) want (%.2f, %.2f, %.2f) err %.1f deg | visible %d hidden %d | "
          "placed %u | model '%s'",
          mode, at.x, at.y, at.z, s.target.x, s.target.y, s.target.z, dist(at, s.target), rot.x, rot.y, rot.z,
          s.target_rot.x, s.target_rot.y, s.target_rot.z, up.x, up.y, up.z, s.target_up.x, s.target_up.y,
          s.target_up.z, up_err, ent_bool(nh::IS_ENTITY_VISIBLE, s.ent, "IS_ENTITY_VISIBLE") ? 1 : 0,
          s.hidden ? 1 : 0, s.placed, cur_model().id);
}

}  // namespace

// ---- 2026-12-09 board picker: choice, persistence, per-model ini --------------------------------------------------

void hand_detach(const char* why);  // below (board in hand)

namespace {

int model_index(const char* id) {
    for (int i = 0; i < kModelCount; ++i)
        if (_stricmp(kModels[i].id, id) == 0) return i;
    return -1;
}

// <plugin dir>\skate\board_model.json = {"board_model": "<id>"}: read the id (no JSON library needed for one string).
std::string read_saved(const std::wstring& path) {
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return {};
    char buf[512] = {};
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[n] = 0;
    const char* k = std::strstr(buf, "\"board_model\"");
    if (!k) return {};
    const char* a = std::strchr(k + 13, '"');
    if (!a) return {};
    const char* b = std::strchr(a + 1, '"');
    return b ? std::string(a + 1, b) : std::string{};
}

void save_choice() {
    State& s = S();
    if (s.sel_path.empty()) return;
    FILE* f = nullptr;
    if (_wfopen_s(&f, s.sel_path.c_str(), L"wb") != 0 || !f) {
        BLOGW("could not write the board choice to %ls (kept for this session only)", s.sel_path.c_str());
        return;
    }
    std::fprintf(f, "{\"board_model\": \"%s\"}\n", kModels[s.sel].id);
    std::fclose(f);
    BLOGI("choice saved: '%s' -> %ls", kModels[s.sel].id, s.sel_path.c_str());
}

void init_models(const std::wstring& ini) {
    State& s = S();
    auto str = [&](const std::wstring& key, const wchar_t* def) {
        wchar_t b[128] = {};
        GetPrivateProfileStringW(L"skate", key.c_str(), def, b, 128, ini.c_str());
        std::string o;
        for (const wchar_t* p = b; *p; ++p) o.push_back(*p < 128 ? static_cast<char>(*p) : '?');
        return o;
    };
    s.cfg.model_load_ticks = std::clamp(static_cast<int>(GetPrivateProfileIntW(L"skate", L"board_model_load_ticks", 300,
                                                                               ini.c_str())),
                                        30, 3000);
    for (int i = 0; i < kModelCount; ++i) {
        const std::wstring id(kModels[i].id, kModels[i].id + std::strlen(kModels[i].id));
        float t[3];
        const std::string o = str(L"board_model_" + id + L"_offset", L"");
        if (!o.empty() && sscanf_s(o.c_str(), "%f , %f , %f", &t[0], &t[1], &t[2]) == 3)
            for (int k = 0; k < 3; ++k) s.cfg.m_off[i][k] = std::clamp(t[k], -2.0f, 2.0f);
        const std::string r = str(L"board_model_" + id + L"_rot", L"");
        if (!r.empty() && sscanf_s(r.c_str(), "%f , %f , %f", &t[0], &t[1], &t[2]) == 3)
            for (int k = 0; k < 3; ++k) s.cfg.m_rot[i][k] = std::clamp(t[k], -360.0f, 360.0f);
        const float* a = s.cfg.m_off[i];
        const float* b = s.cfg.m_rot[i];
        if (a[0] != 0 || a[1] != 0 || a[2] != 0 || b[0] != 0 || b[1] != 0 || b[2] != 0)
            BLOGI("ini: model '%s' offset (side %.3f, forward %.3f, up %.3f) m, rot (pitch %.1f, roll %.1f, yaw %.1f) deg",
                  kModels[i].id, a[0], a[1], a[2], b[0], b[1], b[2]);
    }
    // choice: the saved json first, else ini board_model, else the skateboard
    const size_t cut = ini.find_last_of(L"\\/");
    const std::wstring dir = (cut == std::wstring::npos ? std::wstring(L".") : ini.substr(0, cut)) + L"\\skate";
    CreateDirectoryW(dir.c_str(), nullptr);
    s.sel_path = dir + L"\\board_model.json";
    const std::string saved = read_saved(s.sel_path);
    const std::string from_ini = str(L"board_model", L"skateboard");
    int i = saved.empty() ? -1 : model_index(saved.c_str());
    const char* src = "saved choice";
    if (i < 0) {
        if (!saved.empty()) BLOGW("saved board '%s' is not a known model: using the ini", saved.c_str());
        i = model_index(from_ini.c_str());
        src = "ini board_model";
    }
    if (i < 0) {
        BLOGW("ini board_model '%s' is not a known model: using the skateboard", from_ini.c_str());
        i = 0;
        src = "default";
    }
    s.sel = s.cur = i;
    compute_fix();
    std::string list;
    for (const ModelDef& m : kModels) list += std::string(list.empty() ? "" : ", ") + m.id;
    BLOGI("board model '%s' (%s, %s 0x%016llX) from the %s (%ls); %d models: %s; load limit %d ticks",
          kModels[i].id, kModels[i].display, kModels[i].name, static_cast<unsigned long long>(kModels[i].key), src,
          s.sel_path.c_str(), kModelCount, list.c_str(), s.cfg.model_load_ticks);
}

// Tick: a live / loading board of another model than the choice is replaced (deleted, then the chosen model is
// requested, loaded and created on the same path as every board). A running create task finishes first.
void apply_choice() {
    State& s = S();
    const int want = resolve_model(s.sel);  // 2026-12-09 boardload: substitutes
    if (want == s.cur) return;
    if (s.st == St::live) {
        const Mode w = s.want;
        BLOGI("model change '%s' -> '%s' (%s board): delete, then request / load / create the new model",
              kModels[s.cur].id, kModels[want].id, mode_name(w));
        hand_detach("board model change");  // no-op unless attached
        s.carry = State::Carry::none;
        delete_board("board model change");
        s.next_ground = 0;
        if (w != Mode::off) begin(w);
        else s.cur = want;
    } else if (s.st == St::refresh || s.st == St::model || s.st == St::submit) {
        BLOGI("model change '%s' -> '%s' while loading: the old request is dropped", kModels[s.cur].id,
              kModels[want].id);
        model_void(nh::SET_MODEL_AS_NO_LONGER_NEEDED, "SET_MODEL_AS_NO_LONGER_NEEDED");
        s.st = St::none;
        begin(s.want);
    } else if (s.st == St::none || s.st == St::failed) {
        s.cur = want;  // the next spawn takes it
        compute_fix();
    }  // St::wait: the create task finishes first, then the live branch above replaces it
}

}  // namespace

// ---- API ----------------------------------------------------------------------------------------------------------

void init(const vise_host_api_v1* host, const std::wstring& ini) {
    State& s = S();
    s.host = host;
    auto num = [&](const wchar_t* key, double def) {
        wchar_t buf[64] = {};
        GetPrivateProfileStringW(L"skate", key, L"", buf, 64, ini.c_str());
        wchar_t* end = nullptr;
        const double v = std::wcstod(buf, &end);
        return end == buf || !std::isfinite(v) ? def : v;
    };
    s.cfg.enabled = num(L"board", 1) != 0;
    s.cfg.up = std::clamp(static_cast<float>(num(L"board_offset_up", 0.0)), -1.0f, 1.0f);
    s.cfg.fwd = std::clamp(static_cast<float>(num(L"board_offset_forward", 0.0)), -1.0f, 1.0f);
    s.cfg.side = std::clamp(static_cast<float>(num(L"board_offset_side", 0.0)), -1.0f, 1.0f);
    s.cfg.test_distance = std::clamp(static_cast<float>(num(L"board_test_distance", 1.5)), 0.0f, 10.0f);
    s.cfg.ped_z_offset = std::clamp(static_cast<float>(num(L"ped_z_offset", 1.0)), -2.0f, 3.0f);
    s.cfg.hide_in_hand = num(L"board_hide_in_hand", 1) != 0;
    s.cfg.in_hand_mode = std::clamp(static_cast<int>(num(L"board_in_hand", 1)), 0, 2);
    s.cfg.hand_bone = static_cast<int>(num(L"board_hand_bone", 22798));
    {
        // "x, y, z" = explicit; empty or "auto" = derived at attach time
        auto triple = [&](const wchar_t* key, float* v) {
            wchar_t b[96] = {};
            GetPrivateProfileStringW(L"skate", key, L"auto", b, 96, ini.c_str());
            float t[3];
            if (!b[0] || swscanf_s(b, L"%f , %f , %f", &t[0], &t[1], &t[2]) != 3) return true;
            for (int k = 0; k < 3; ++k) v[k] = std::clamp(t[k], -360.0f, 360.0f);
            return false;
        };
        s.cfg.hand_off_auto = triple(L"board_hand_offset", s.cfg.hand_off);
        s.cfg.hand_rot_auto = triple(L"board_hand_rot", s.cfg.hand_rot);
    }
    char offs[64] = "auto", rots[64] = "auto";
    if (!s.cfg.hand_off_auto)
        std::snprintf(offs, sizeof(offs), "%.3f %.3f %.3f m", s.cfg.hand_off[0], s.cfg.hand_off[1], s.cfg.hand_off[2]);
    if (!s.cfg.hand_rot_auto)
        std::snprintf(rots, sizeof(rots), "%.1f %.1f %.1f deg", s.cfg.hand_rot[0], s.cfg.hand_rot[1], s.cfg.hand_rot[2]);
    BLOGI("board in hand: %s (fixed attach: bone id16 %d, offset %s, rot %s)",
          s.cfg.in_hand_mode == 0   ? "off (hidden while in hand, ini board_in_hand=0)"
          : s.cfg.in_hand_mode == 1 ? "auto (runtime carry transform while the Skate pose drives the ped, else fixed "
                                      "hand attach; ini board_in_hand=1)"
                                    : "fixed hand attach (ini board_in_hand=2)",
          s.cfg.hand_bone, offs, rots);
    // 2026-12-09 boardhand (PORT.md section 48)
    s.cfg.hand_rule.store(num(L"board_in_hand_rule", 1) != 0 ? 1 : 0);
    s.cfg.carry_all = num(L"board_carry_all", 1) != 0;
    s.cfg.attach_all = num(L"board_attach_all", 1) != 0;
    s.cfg.hidden_stay = num(L"board_hidden_stay", 1) != 0;
    BLOGI("boardhand: in hand = %s; carry %s; hand attach fallback %s; a board Skate hides (> 30 m) %s",
          s.cfg.hand_rule.load() ? "possession held only (dropped / thrown boards stay free until LT / RT or Y fetches "
                                   "them; ini board_in_hand_rule=1)"
                                 : "phase RELEASED or possession held (0.9.1 rule, ini board_in_hand_rule=0)",
          s.cfg.carry_all ? "every model (ini board_carry_all=1)" : "carry-marked models only (board_carry_all=0)",
          s.cfg.attach_all ? "every model, per-model grip (ini board_attach_all=1)"
                           : "skateboard only, others hidden (board_attach_all=0)",
          s.cfg.hidden_stay ? "stays where it was (ini board_hidden_stay=1)" : "follows the runtime (board_hidden_stay=0)");
    s.cfg.ground_clearance =
        std::clamp(static_cast<float>(num(L"board_ground_clearance", kOriginAboveContact)), -0.5f, 1.0f);
    wchar_t act[32] = {};
    GetPrivateProfileStringW(L"skate", L"board_on_stop", L"ground", act, 32, ini.c_str());
    s.cfg.stop_ground = _wcsicmp(act, L"delete") != 0;
    BLOGI("%s; model %s 0x%016llX; offsets up %.3f forward %.3f side %.3f m; hide in hand %d; idle/test board origin "
          "%.4f m above the ground; on stop: %s",
          s.cfg.enabled ? "on" : "off (ini board=0)", kModelName, static_cast<unsigned long long>(kModel), s.cfg.up,
          s.cfg.fwd, s.cfg.side, s.cfg.hide_in_hand ? 1 : 0, s.cfg.ground_clearance,
          s.cfg.stop_ground ? "left on the ground" : "deleted");
    init_models(ini);  // 2026-12-09 board picker
    // 2026-12-09 boardload
    s.cfg.weapon_direct = num(L"board_weapon_direct", 0) != 0;
    s.cfg.override_check = num(L"board_override_check", 1) != 0;
    s.cfg.override_wait_ms = std::clamp(static_cast<int>(num(L"board_override_wait_ms", 8000)), 0, 120000);
    {
        // ini: <bin>\plugins\vise-skate.ini -> log: <bin>\vise.log (as log_panel.cpp)
        const size_t cut = ini.find_last_of(L"\\/");
        const std::wstring dir = cut == std::wstring::npos ? std::wstring(L".") : ini.substr(0, cut);
        const size_t cut2 = dir.find_last_of(L"\\/");
        s.log_path = (cut2 == std::wstring::npos ? dir : dir.substr(0, cut2)) + L"\\vise.log";
    }
    BLOGI("boardload: w_* gun boards %s; skateboard override check %s (vise.log %ls), wait %d ms when vise-vfs "
          "skipped it (ini board_override_wait_ms)",
          s.cfg.weapon_direct ? "request the weapon archetype first (ini board_weapon_direct=1)"
                              : "use their gun-shop display prop (ini board_weapon_direct=0)",
          s.cfg.override_check ? "on" : "off (ini board_override_check=0)", s.log_path.c_str(), s.cfg.override_wait_ms);
}


// ---- 0.8.0 board in hand (PORT.md section 21; carry fix 21c, 2026-12-08) ----
//
// Why the 0.8.0 attach was wrong [us 2026-12-08 vise.log + screenshot; static: brain character/animation-pipeline.md
// "Hats / props"]: the board was attached to SKEL_R_Hand with offset (0.08, 0, 0) and rotation 0, i.e. in the hand
// bone's own axes (x = wrist -> fingers, y/z across the palm), so the deck took the hand's orientation (92-155 deg off
// the runtime's carried deck) and hung 0.4-0.8 m from where Skate holds it. And an attached prop is placed by the
// consumer job from the anim *frame*, while the skating pose writes the visible hand into S after the writer (frame
// injection refuses part of the arm chain): the attach follows GTA's animated hand, not the hand on screen.
// While skating is ACTIVE (RELEASED included) the runtime keeps publishing Skate's carried board (board_position /
// board_rotation, deck up horizontal = a side carry), and the visible hand is Skate's hand. So the carry places the
// board at the runtime's transform every tick, exactly as while riding (Carry::runtime). The fixed attach stays as
// the fallback when the Skate pose does not drive the ped or the runtime's transform is unusable (Carry::attach).
//
// Board model axes (gen_skateboard_zdr.py; riding placement kModelToBoard): x = across the deck, y = deck up (grip
// side), z = along the deck, +z = the runtime's long axis q*(0,-1,0) = the nose (SK8V faces the skater along it).
// Fixed side carry (right hand): grip tape against the leg (model +y = -ped right), nose up (model +z = world up),
// so model +x = ped forward, wheels outward; the hand (PH_R_Hand point, 0.075 m along the hand bone's x from the
// wrist, skeleton dump) holds the front truck hanger (model (deck centre x, -0.085, deck centre z + 0.25)).

namespace {

constexpr int kPalmBone = 7966;                          // PH_R_Hand id16 (skeleton dump: SKEL_R_Hand + (0.075, 0, 0))
constexpr float kPalmInHand[3] = {0.075f, 0.0f, 0.0f};   // PH_R_Hand bind translation in SKEL_R_Hand's frame
constexpr float kGripModel[3] = {kDeckCentre[0], -0.085f, kDeckCentre[2] + 0.25f};  // front truck hanger
// Board box in model space for the hand-to-board distance: wheels bottom to grip top, deck + wheels across, deck
// length (Skate 3 deck ~0.81 m).
constexpr float kBoxLo[3] = {kDeckCentre[0] - 0.13f, -0.1257f, kDeckCentre[2] - 0.41f};
constexpr float kBoxHi[3] = {kDeckCentre[0] + 0.13f, -0.034f, kDeckCentre[2] + 0.41f};
constexpr float kR2D = 180.0f / kPi;

vise::Vec3 sub(const vise::Vec3& a, const vise::Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
float dot(const vise::Vec3& a, const vise::Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float len(const vise::Vec3& a) { return std::sqrt(dot(a, a)); }
vise::Vec3 scl(const vise::Vec3& a, float k) { return {a.x * k, a.y * k, a.z * k}; }
vise::Vec3 cross(const vise::Vec3& a, const vise::Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
float angle_deg(const vise::Vec3& a, const vise::Vec3& b) {
    const float l = len(a) * len(b);
    return l > 1e-6f ? std::acos(std::clamp(dot(a, b) / l, -1.0f, 1.0f)) * kR2D : NAN;
}
vise::Vec3 col(const float m[3][3], int j) { return {m[0][j], m[1][j], m[2][j]}; }
float comp(const vise::Vec3& v, int k) { return k == 0 ? v.x : k == 1 ? v.y : v.z; }
M3 m3(const float a[3][3]) {
    M3 r{};
    std::memcpy(r.m, a, sizeof(r.m));
    return r;
}

vise::Vec3 bone_coords(const vise::NativeHandle& ped, int id16, vise::Vec3 off) {
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_i32(id16);
    c.push_vec3(off);
    return nat(nh::GET_PED_BONE_COORDS, c, "GET_PED_BONE_COORDS") ? c.return_vec3(0) : vise::Vec3{NAN, NAN, NAN};
}

int32_t bone_index(const vise::NativeHandle& ped, int id16) {
    vise::NativeCall c;
    c.push_handle(ped);
    c.push_i32(id16);
    return nat(nh::GET_PED_BONE_INDEX, c, "GET_PED_BONE_INDEX") ? c.return_i32(0) : -1;
}

float ped_heading(const vise::NativeHandle& ped) {
    vise::NativeCall c;
    c.push_handle(ped);
    return nat(nh::GET_ENTITY_HEADING, c, "GET_ENTITY_HEADING") ? c.return_f32(0) : NAN;
}

// The hand bone's world frame from GET_PED_BONE_COORDS at the origin and 0.1 m along each local axis. ok = the three
// vectors are unit length (+-15 %), orthogonal (|cos| < 0.15) and right-handed: proof that the offset is bone-local.
struct HandFrame {
    vise::Vec3 o{}, ax[3]{};
    bool ok = false;
    float worst_len = 0, worst_cos = 0, det = 0;
};
HandFrame hand_frame(const vise::NativeHandle& ped, int id16) {
    HandFrame f;
    f.o = bone_coords(ped, id16, {0, 0, 0});
    vise::Vec3 a[3];
    for (int k = 0; k < 3; ++k) {
        const vise::Vec3 off{k == 0 ? 0.1f : 0.0f, k == 1 ? 0.1f : 0.0f, k == 2 ? 0.1f : 0.0f};
        a[k] = scl(sub(bone_coords(ped, id16, off), f.o), 10.0f);
        f.worst_len = std::max(f.worst_len, std::fabs(len(a[k]) - 1.0f));
    }
    if (!finite(f.o) || !finite(a[0]) || !finite(a[1]) || !finite(a[2])) {
        f.worst_len = NAN;
        return f;
    }
    f.worst_cos = std::max({std::fabs(dot(a[0], a[1])), std::fabs(dot(a[0], a[2])), std::fabs(dot(a[1], a[2]))});
    f.det = dot(cross(a[0], a[1]), a[2]);
    f.ok = f.worst_len < 0.15f && f.worst_cos < 0.15f && f.det > 0.5f;
    // Gram-Schmidt (x kept, y made orthogonal, z = x cross y)
    const vise::Vec3 x = scl(a[0], 1.0f / std::max(len(a[0]), 1e-6f));
    vise::Vec3 y = sub(a[1], scl(x, dot(a[1], x)));
    y = scl(y, 1.0f / std::max(len(y), 1e-6f));
    f.ax[0] = x, f.ax[1] = y, f.ax[2] = cross(x, y);
    return f;
}

// Side carry wanted in world for a ped heading (radians): columns = model x, y, z = forward, -right, up.
M3 side_carry_world(float heading) {
    const float fx = -std::sin(heading), fy = std::cos(heading);  // GTA forward
    const float rx = fy, ry = -fx;                                 // right = forward x up
    return {{{fx, -rx, 0}, {fy, -ry, 0}, {0, 0, 1}}};
}

// Hand-relative rotation for the side carry when the hand frame can't be measured [guess: hand bone x down the
// hanging arm, y = thumb forward, z = away from the body]: model x -> hand y, model y -> -hand z, model z -> -hand x.
constexpr M3 kStaticCarryInHand = {{{0, 0, -1}, {1, 0, 0}, {0, -1, 0}}};

M3 transpose(const M3& a) {
    M3 r{};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.m[i][j] = a.m[j][i];
    return r;
}

// Palm point (PH_R_Hand) to the nearest point of the board box placed by `w` (model -> world) at `origin` (m).
float palm_to_box(const vise::Vec3& palm, const vise::Vec3& origin, const float w[3][3]) {
    const vise::Vec3 d = sub(palm, origin);
    float q = 0;
    for (int k = 0; k < 3; ++k) {
        const float m = dot(d, col(w, k));  // model coordinate k
        const float c = std::clamp(m, kBoxLo[k], kBoxHi[k]);
        q += (m - c) * (m - c);
    }
    return std::sqrt(q);
}

// Entity axes in world from GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS (columns = model x, y, z).
bool ent_axes(const vise::NativeHandle& e, vise::Vec3& at, vise::Vec3 ax[3]) {
    at = ent_coords(e);
    for (int k = 0; k < 3; ++k)
        ax[k] = sub(ent_offset(e, {k == 0 ? 1.0f : 0.0f, k == 1 ? 1.0f : 0.0f, k == 2 ? 1.0f : 0.0f}), at);
    return finite(at) && finite(ax[0]) && finite(ax[1]) && finite(ax[2]);
}

const char* carry_name(State::Carry c) {
    return c == State::Carry::runtime ? "runtime carry transform" : c == State::Carry::attach ? "fixed hand attach"
                                                                                             : "none";
}

// 2026-12-09 boardhand: the point the palm holds, model space. Skateboard: the front truck hanger (kGripModel). Other
// models (board_attach_all=1): as on the skateboard, a point under the deck point (half the model's thickness along
// its deck-up axis) and towards the nose (0.25 m, at most 30 % of the length). [static: archetype sizes; a guess for
// the look until seen in game; the readback logs the palm distance]
void grip_model(float g[3]) {
    const State& s = S();
    if (s.cur == 0) {
        for (int k = 0; k < 3; ++k) g[k] = kGripModel[k];
        return;
    }
    const ModelDef& md = cur_model();
    float thick = 0, length = 0;
    for (int k = 0; k < 3; ++k) {
        thick += std::fabs(s.mup[k]) * md.size[k];
        length += std::fabs(s.mnose[k]) * md.size[k];
    }
    const float along = std::min(0.25f, 0.3f * length);
    for (int k = 0; k < 3; ++k) g[k] = md.deck[k] - s.mup[k] * 0.5f * thick + s.mnose[k] * along;
}

M3 fix_m3() {
    M3 f{};
    std::memcpy(f.m, S().fix, sizeof(f.m));
    return f;
}

}  // namespace

void hand_attach(const SvOutput* out) {
    State& s = S();
    const vise::NativeHandle ped = player_ped();
    if (!ped.valid()) return;
    const int32_t bone = bone_index(ped, s.cfg.hand_bone);
    if (bone < 0) {
        BLOGW("in hand: GET_PED_BONE_INDEX(player, %d) = %d: no such bone, board hidden instead", s.cfg.hand_bone, bone);
        s.cfg.in_hand_mode = 0;
        return;
    }
    // Rotation / offset in the hand bone's frame. auto: R_rel = H^T * W_side (H = measured hand axes), else the
    // static guess; offset puts the front truck hanger on the palm point: o = palm - R_rel * grip.
    const float hd = ped_heading(ped);
    const M3 want = side_carry_world(std::isfinite(hd) ? hd : 0.0f);
    std::memcpy(s.attach_w, want.m, sizeof(s.attach_w));
    const HandFrame hf = hand_frame(ped, s.cfg.hand_bone);
    // 2026-12-09 boardhand: `want` is the side carry of the ref frame (= the skateboard's model frame); the entity's
    // model frame is ref * fix (identity for the skateboard), so every model gets the same carry pose.
    const M3 fx = fix_m3();
    M3 rel = mul(kStaticCarryInHand, fx);
    const char* how = "static guess (hand frame not measurable)";
    if (hf.ok) {
        M3 h{};
        for (int r = 0; r < 3; ++r)
            for (int j = 0; j < 3; ++j) h.m[r][j] = comp(hf.ax[j], r);
        rel = mul(mul(transpose(h), want), fx);
        how = "measured hand frame";
    }
    vise::Vec3 rot_rad = euler_yxz(rel);
    float grip[3];
    grip_model(grip);
    const vise::Vec3 g = apply(rel, grip);
    vise::Vec3 off{kPalmInHand[0] - g.x, kPalmInHand[1] - g.y, kPalmInHand[2] - g.z};
    constexpr float d2r = kPi / 180.0f;
    if (!s.cfg.hand_off_auto) off = {s.cfg.hand_off[0], s.cfg.hand_off[1], s.cfg.hand_off[2]};
    if (!s.cfg.hand_rot_auto) rot_rad = {s.cfg.hand_rot[0] * d2r, s.cfg.hand_rot[1] * d2r, s.cfg.hand_rot[2] * d2r};
    vise::NativeCall c;
    c.push_handle(s.ent);
    c.push_handle(ped);
    c.push_i32(bone);
    c.push_vec3(off);
    c.push_vec3(rot_rad);  // radians [static]
    c.push_bool(false);  // soft pinning
    c.push_bool(false);  // collision
    c.push_bool(false);  // is ped
    c.push_i32(0);       // vertex index
    c.push_i32(2);       // rotation order
    if (!nat(nh::ATTACH_ENTITY_TO_ENTITY, c, "ATTACH_ENTITY_TO_ENTITY")) return;
    s.attached = true;
    s.attach_check = 2;
    if (s.hidden) {
        set_visible(s.ent, true);
        s.hidden = false;
    }
    const SvVec3 bp = out ? out->board_position : SvVec3{NAN, NAN, NAN};
    BLOGI("in hand: model '%s' grip (%.3f, %.3f, %.3f) model m; ATTACH_ENTITY_TO_ENTITY(board, player, bone index %d = "
          "id16 %d, offset (%.3f, %.3f, %.3f) m, rot "
          "(%.1f, %.1f, %.1f) deg = (%.3f, %.3f, %.3f) rad order 2); %s%s%s; hand frame |len-1| max %.3f, |cos| max "
          "%.3f, det %.2f -> %s; runtime board_position (%.2f, %.2f, %.2f). For the ini: board_hand_offset=%.3f, %.3f, "
          "%.3f / board_hand_rot=%.1f, %.1f, %.1f",
          cur_model().id, grip[0], grip[1], grip[2], bone, s.cfg.hand_bone, off.x, off.y, off.z, rot_rad.x * kR2D, rot_rad.y * kR2D, rot_rad.z * kR2D, rot_rad.x,
          rot_rad.y, rot_rad.z, how, s.cfg.hand_off_auto ? "" : ", offset from the ini",
          s.cfg.hand_rot_auto ? "" : ", rotation from the ini", hf.worst_len, hf.worst_cos, hf.det,
          hf.ok ? "bone-local offsets confirmed" : "NOT orthonormal", bp.x, bp.y, bp.z, off.x, off.y, off.z,
          rot_rad.x * kR2D, rot_rad.y * kR2D, rot_rad.z * kR2D);
}

void hand_detach(const char* why) {
    State& s = S();
    if (!s.attached) return;
    s.attached = false;
    vise::NativeCall c;
    c.push_handle(s.ent);
    c.push_bool(false);
    c.push_bool(false);
    nat(nh::DETACH_ENTITY, c, "DETACH_ENTITY");
    const bool still = attached_to(s.ent, player_ped());
    BLOGI("in hand: detached (%s); IS_ENTITY_ATTACHED_TO_ENTITY now %d", why, still ? 1 : 0);
    s.placed = 0;
}

// Fixed attach, 2 ticks after ATTACH: attached? deck up / nose of the entity vs the wanted side carry and vs the
// runtime's carried deck; palm (PH_R_Hand) to the front truck hanger. Targets: < 10 deg, < 5 cm.
void hand_readback(const SvOutput* out) {
    State& s = S();
    if (!s.attached || s.attach_check <= 0 || --s.attach_check != 0) return;
    const vise::NativeHandle ped = player_ped();
    const bool on = attached_to(s.ent, ped);
    vise::Vec3 at{}, ax[3];
    const bool axes = ent_axes(s.ent, at, ax);
    const vise::Vec3 palm = bone_coords(ped, kPalmBone, {0, 0, 0});
    float gm[3];
    grip_model(gm);  // 2026-12-09 boardhand: per model
    const vise::Vec3 grip = ent_offset(s.ent, {gm[0], gm[1], gm[2]});
    const float grip_d = dist(palm, grip);
    // the entity's deck up / nose = model axes mup / mnose (model y / z for the skateboard)
    auto ent_dir = [&](const float m[3]) {
        return vise::Vec3{ax[0].x * m[0] + ax[1].x * m[1] + ax[2].x * m[2], ax[0].y * m[0] + ax[1].y * m[1] + ax[2].y * m[2],
                          ax[0].z * m[0] + ax[1].z * m[1] + ax[2].z * m[2]};
    };
    const float up_w = axes ? angle_deg(ent_dir(s.mup), col(s.attach_w, 1)) : NAN;
    const float nose_w = axes ? angle_deg(ent_dir(s.mnose), col(s.attach_w, 2)) : NAN;
    const float up_rt = axes && s.have_target ? angle_deg(ent_dir(s.mup), s.target_up) : NAN;
    const float nose_rt = axes && s.have_target ? angle_deg(ent_dir(s.mnose), s.target_nose) : NAN;
    const SvVec3 bp = out ? out->board_position : SvVec3{NAN, NAN, NAN};
    const bool pass = on && grip_d < 0.05f && up_w < 10.0f && nose_w < 10.0f;
    BLOGI("in hand readback (carry %u, fixed hand attach, model '%s'): IS_ENTITY_ATTACHED_TO_ENTITY %d, board at (%.2f, "
          "%.2f, %.2f); palm (PH_R_Hand) to the grip point %.3f m; vs the side carry: deck up err %.1f deg, nose err %.1f "
          "deg; vs the runtime's carried board: deck up err %.1f deg, nose err %.1f deg, board_position (%.2f, %.2f, "
          "%.2f) %.2f m away -> %s (targets < 5 cm, < 10 deg vs the side carry)",
          s.carries, cur_model().id, on ? 1 : 0, at.x, at.y, at.z, grip_d, up_w, nose_w, up_rt, nose_rt, bp.x, bp.y, bp.z,
          dist(at, {bp.x, bp.y, bp.z}), pass ? "PASS" : "MISS");
    if (!on) {
        BLOGW("in hand: the attach did not hold: board hidden instead for this session");
        s.attached = false;
        s.cfg.in_hand_mode = 0;
    }
}

// Runtime carry, once per carry after 20 ticks: the entity against the runtime's carried board (what place() hit)
// and the GTA hand against the board, from two hand sources: GET_PED_BONE_COORDS (may read the anim frame = GTA's
// hand) and _GET_LAST_DRAWN_POSITION_OF_ENTITY_BONE (drawn skeleton = the visible, Skate-posed hand [guess]).
void carry_measure(const vise::NativeHandle& ped) {
    State& s = S();
    vise::Vec3 at{}, ax[3];
    const bool axes = ent_axes(s.ent, at, ax);
    const float pos_err = axes ? dist(at, s.target) : NAN;
    // 2026-12-09 board picker: the entity's deck up / nose = the model axes mup / mnose (model y / z for the skateboard)
    auto ent_dir = [&](const float m[3]) {
        return vise::Vec3{ax[0].x * m[0] + ax[1].x * m[1] + ax[2].x * m[2], ax[0].y * m[0] + ax[1].y * m[1] + ax[2].y * m[2],
                          ax[0].z * m[0] + ax[1].z * m[1] + ax[2].z * m[2]};
    };
    const float up_err = axes ? angle_deg(ent_dir(s.mup), s.target_up) : NAN;
    const float nose_err = axes ? angle_deg(ent_dir(s.mnose), s.target_nose) : NAN;
    const vise::Vec3 palm_bc = bone_coords(ped, kPalmBone, {0, 0, 0});
    const int32_t pi = bone_index(ped, kPalmBone);
    vise::Vec3 palm_dr{NAN, NAN, NAN};
    if (pi >= 0) {
        vise::NativeCall c;
        c.push_handle(ped);
        c.push_i32(pi);
        if (nat(nh::GET_LAST_DRAWN_POS_OF_BONE, c, "_GET_LAST_DRAWN_POSITION_OF_ENTITY_BONE")) palm_dr = c.return_vec3(0);
    }
    // the box is the skateboard's (2026-12-09 board picker: NAN for other models)
    const float d_bc = finite(palm_bc) && s.cur == 0 ? palm_to_box(palm_bc, s.target, s.target_w) : NAN;
    const float d_dr = finite(palm_dr) && s.cur == 0 ? palm_to_box(palm_dr, s.target, s.target_w) : NAN;
    const vise::Vec3 centre = apply(m3(s.target_w), cur_model().deck);
    const vise::Vec3 deck{s.target.x + centre.x, s.target.y + centre.y, s.target.z + centre.z};
    const bool pass = pos_err < 0.05f && up_err < 10.0f && nose_err < 10.0f;
    BLOGI("in hand (carry %u, runtime carry transform, %d ticks): entity vs the runtime's carried board: pos err %.3f m, "
          "deck up err %.1f deg, nose err %.1f deg -> %s; hand to board: palm (PH_R_Hand, GET_PED_BONE_COORDS) %.3f m "
          "from the board box, %.3f m from the deck centre; palm (last drawn) %.3f m from the box (%s); deck up (%.2f, "
          "%.2f, %.2f) = %s carry",
          s.carries, s.carry_ticks, pos_err, up_err, nose_err, pass ? "PASS" : "MISS", d_bc, dist(palm_bc, deck), d_dr,
          pi < 0 ? "no PH_R_Hand index" : finite(palm_dr) ? "the visible hand [guess]" : "no value", s.target_up.x,
          s.target_up.y, s.target_up.z, std::fabs(s.target_up.z) < 0.5f ? "a side (deck on edge)" : "a flat");
}

// Every tick while the board is in hand (board_in_hand 1/2): choose the carry mode, place or attach.
const char* carry_tick(const SvOutput* out) {
    State& s = S();
    const vise::NativeHandle ped = player_ped();
    const bool first = s.carry == State::Carry::none;
    if (first) {
        ++s.carries;
        s.carry_ticks = 0, s.carry_bad = 0, s.carry_good = 0, s.carry_measured = false;
    }
    ++s.carry_ticks;
    // The runtime's carried board is usable when finite and near the ped (Skate holds it at arm's length).
    const vise::Vec3 pc = ent_coords(ped);
    // 2026-12-09 boardhand: measured from the runtime's deck point (board_pos), not the entity origin: a long model's
    // origin sits metres from its deck point (door 1.1 m, stop pole 1.46 m), which failed the 1.5 m test and sent it
    // to the attach fallback (= hidden) although the runtime's carried board was fine. Same for the skateboard (cm).
    const vise::Vec3 bpos{s.board_pos.x, s.board_pos.y, s.board_pos.z};
    const float rt_d = s.have_target && s.have_board && finite(pc) ? dist(bpos, pc) : NAN;
    const bool rt_ok = out && std::isfinite(rt_d) && rt_d < 1.5f;
    s.carry_bad = rt_ok ? 0 : s.carry_bad + 1;
    s.carry_good = rt_ok ? s.carry_good + 1 : 0;
    // Hysteresis: runtime -> attach after 10 bad ticks, attach -> runtime after 30 good ones (first tick: as is).
    const bool rt_usable = first ? rt_ok : s.carry == State::Carry::attach ? s.carry_good >= 30 : s.carry_bad < 10;
    const bool posed = pose::enabled() && pose::publish();
    State::Carry want = State::Carry::runtime;
    const char* why = "the Skate pose drives the visible hand and the runtime publishes its carried board";
    if (s.cfg.in_hand_mode == 2) {
        want = State::Carry::attach;
        why = "ini board_in_hand=2";
    } else if (!posed) {
        want = State::Carry::attach;
        why = "the Skate pose is off (Pose / publish toggle): GTA's animation drives the arm, the runtime's board is "
              "not in that hand";
    } else if (!rt_usable) {
        want = State::Carry::attach;
        why = "the runtime's carried board is unusable (non-finite or > 1.5 m from the ped)";
    }
    if (want != s.carry) {
        BLOGI("in hand (carry %u): %s -> %s: %s; runtime board %.2f m from the ped origin", s.carries,
              carry_name(s.carry), carry_name(want), why, rt_d);
        if (s.carry == State::Carry::attach) hand_detach("carry mode change");
        s.carry = want;
    }
    if (s.carry == State::Carry::runtime) {
        if (s.hidden) {
            set_visible(s.ent, true);
            s.hidden = false;
        }
        if (rt_ok) place();
        if (!s.carry_measured && s.carry_ticks >= 20 && rt_ok) {
            s.carry_measured = true;
            carry_measure(ped);
        }
        return "in hand (runtime)";
    }
    // 2026-12-09 board picker: the hand attach gripped only the skateboard's front truck, other models were hidden;
    // boardhand: every model has a grip point (grip_model) unless ini board_attach_all=0.
    if (s.cur != 0 && !s.cfg.attach_all) {
        if (!s.hidden) {
            set_visible(s.ent, false);
            s.hidden = true;
            BLOGI("in hand (carry %u): model '%s' has no hand grip point: hidden instead of the fixed hand attach",
                  s.carries, cur_model().id);
        }
        return "in hand (hidden)";
    }
    if (!s.attached) hand_attach(out);
    hand_readback(out);
    return "in hand (attach)";
}

void on_start() {
    State& s = S();
    if (!s.cfg.enabled) return;
    if (s.st == St::live && s.want == Mode::test) BLOGI("test board becomes the ride board");
    if (s.st == St::failed) s.st = St::none;  // try again on every start
    s.action = nullptr;  // 2026-12-09 boardhand: log the first state of this ride
    s.far_stay = false;
    begin(Mode::ride);
}

void on_stop(const char* why) {
    State& s = S();
    if (s.want == Mode::off && s.st == St::none) return;
    if (s.st == St::live) hand_detach(why);
    s.carry = State::Carry::none;
    if (s.st == St::live && s.cfg.stop_ground && s.want == Mode::ride && s.have_board) {
        // Leave it lying where skating stopped: flat, along the board's long axis, wheels on the ground.
        const float lx = s.board_rot[0][1], ly = s.board_rot[1][1];  // board +y (long axis) in GTA space
        s.idle_yaw = std::hypot(lx, ly) > 0.3f ? std::atan2(-lx, ly) : s.target_rot.z;
        s.idle_x = s.board_pos.x, s.idle_y = s.board_pos.y, s.idle_zref = s.board_pos.z;
        s.want = Mode::idle;
        s.grounded = false;
        s.next_ground = 0;
        if (s.hidden) {
            set_visible(s.ent, true);
            s.hidden = false;
        }
        BLOGI("stop (%s): board left on the ground at (%.2f, %.2f) yaw %.1f deg (ini board_on_stop=ground)", why,
              s.idle_x, s.idle_y, s.idle_yaw * 180.0f / kPi);
        set_label("Board: idle");
        return;
    }
    s.want = Mode::off;
    if (s.st == St::live) delete_board(why);
    else if (s.st == St::refresh || s.st == St::model || s.st == St::submit) {
        model_void(nh::SET_MODEL_AS_NO_LONGER_NEEDED, "SET_MODEL_AS_NO_LONGER_NEEDED");
        s.st = St::none;
        set_label("Board: none");
        BLOGI("stop (%s) before the create task: nothing spawned", why);
    } else if (s.st == St::wait) {
        BLOGI("stop (%s) while the create task runs: deleted when it finishes", why);
    }
}

// ---- 2026-12-09 lifecycle (PORT.md section 35) ----
// Put-away (lifecycle mode): the board leaves the hand and is hidden, not dropped; the entity is kept so the next
// start shows it again without a create task. A board still spawning is cancelled as on_stop does.
void on_put_away(const char* why) {
    State& s = S();
    if (s.want == Mode::off && s.st == St::none) return;
    if (s.st != St::live) return on_stop(why);
    hand_detach(why);  // no-op unless attached
    s.carry = State::Carry::none;
    if (!s.hidden) set_visible(s.ent, false);
    s.hidden = true;
    s.want = Mode::off;
    const bool vis = ent_bool(nh::IS_ENTITY_VISIBLE, s.ent, "IS_ENTITY_VISIBLE");
    BLOGI("put away (%s): board '%s' hidden and kept for the next start (no ground drop); IS_ENTITY_VISIBLE %d", why,
          cur_model().id, vis ? 1 : 0);
    set_label("Board: put away");
}

// While not skating: the image / signature checks once, and the selected model requested every 2 s while no board
// entity exists, so the first start neither scans memory nor waits for the model (start.board 305 ms, 2026-12-09).
void prewarm() {
    State& s = S();
    if (!s.host || !s.cfg.enabled) return;
    if (!s.engine_checked) {
        LARGE_INTEGER f{}, a{}, b{};
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        const bool ok = engine_ready();
        QueryPerformanceCounter(&b);
        BLOGI("prewarm: engine checks %s in %.1f ms (idle)", ok ? "ok" : "FAILED",
              f.QuadPart ? static_cast<double>(b.QuadPart - a.QuadPart) * 1000.0 / static_cast<double>(f.QuadPart) : 0.0);
    }
    if (s.st != St::none || !s.engine_ok) return;
    const ULONGLONG now = GetTickCount64();
    if (now < s.prewarm_next) return;
    s.prewarm_next = now + 2000;
    const int m = resolve_model(s.sel);  // 2026-12-09 boardload: substitutes
    if (m == 0 && s.cfg.override_check && s.cfg.override_wait_ms > 0) {
        // 2026-12-09 boardload: no idle request while the skateboard's override was skipped (the request would hold
        // the stock drawable in memory and block the refresh). 2026-12-10: nor before vise-vfs has bound the file
        // ("none"): our own early request loaded the stock drawable and made vise-vfs skip the override
        vfs_scan();
        if (!vfs_good(s.vfs_kind)) {
            if (!s.prewarm_skip_logged)
                BLOGI("prewarm: skateboard not requested while idle: vise-vfs override %s (requested once it is bound)",
                      s.vfs_kind);
            s.prewarm_skip_logged = true;
            return;
        }
    }
    vise::NativeCall c;
    c.push_u64(kModels[m].key);
    nat(nh::REQUEST_MODEL, c, "REQUEST_MODEL");
    vise::NativeCall h;
    h.push_u64(kModels[m].key);
    const bool loaded = nat(nh::HAS_MODEL_LOADED, h, "HAS_MODEL_LOADED") && h.return_bool(0);
    if (loaded != s.prewarm_loaded) {
        s.prewarm_loaded = loaded;
        BLOGI("prewarm: model '%s' requested while idle: loaded %d", kModels[m].id, loaded ? 1 : 0);
    }
}
// ---- end 2026-12-09 lifecycle ----

void tick(const SvOutput* out, HMODULE rt_mod, const void* rt) {
    State& s = S();
    if (!s.host) return;
    if (s.menu_req.exchange(false)) {
        if (!s.cfg.enabled) {
            BLOGI("menu: off in the ini (board=0)");
        } else if (out) {
            BLOGI("menu: skating; board %s, placed %u times", s.label, s.placed);
            if (s.st == St::live) readback("menu readback");
        } else if (s.st == St::live) {
            delete_board("menu");
        } else if (s.st == St::wait) {
            s.want = Mode::off;
            BLOGI("menu: the create task runs: deleted when it finishes");
        } else {
            if (s.st == St::failed) s.st = St::none;
            begin(Mode::test);
        }
    }
    if (s.delete_all_req.exchange(false)) delete_all();
    pending_tick();
    if (s.cfg.enabled) apply_choice();  // 2026-12-09 board picker: live model change
    if (s.st == St::refresh || s.st == St::model || s.st == St::submit || s.st == St::wait) spawn_tick();
    if (s.st == St::live) {
        if (!exists(s.ent)) {
            BLOGW("the board entity is gone (handle %016llX:%016llX)", static_cast<unsigned long long>(s.ent.hi),
                  static_cast<unsigned long long>(s.ent.lo));
            s.ent = {};
            s.attached = false;
            s.carry = State::Carry::none;
            s.st = St::none;
            set_label("Board: none");
            if (s.want == Mode::ride && out) begin(Mode::ride);
        } else {
            const ULONGLONG now = GetTickCount64();
            const char* mode = "ride";
            if (out && s.want != Mode::ride && s.want != Mode::off) s.want = Mode::ride;  // re-mounted an idle board
            if (out && s.want == Mode::ride) {
                const bool held = in_hand(rt_mod, rt);
                // 2026-12-09 boardhand: Skate hid the released board (possession 3, > 30 m away: its physics sits
                // 1000 m off the player until LT / RT or Y fetches it): keep the entity and the stored board pose
                // where they were (board_hidden_stay=1), so the fetch zips it back from there.
                const bool stay = s.cfg.hidden_stay && !held && s.life_ok && s.possession == 3u && s.have_target;
                const SvVec3 p = out->board_position;
                if (!stay && std::isfinite(p.x + p.y + p.z)) target_from(p, from_quat(out->board_rotation));
                // 2026-12-09 board picker: long boards were hidden in hand; boardhand: all carried (board_carry_all=1)
                const bool carry_ok = s.cfg.carry_all || cur_model().carry;
                const char* act = !s.life_ok        ? "follows the runtime (no lifecycle state)"
                                  : held            ? (s.cfg.in_hand_mode != 0 && carry_ok ? "in hand" : "in hand, hidden")
                                  : stay            ? "hidden by Skate (> 30 m): stays where it was"
                                  : s.possession == 2u ? "free (dropped / thrown): follows the runtime's board"
                                  : s.possession == 4u ? "returning to the hand (fetch)"
                                  : s.possession == 3u ? "hidden by Skate (> 30 m): follows the runtime (ini)"
                                                       : "riding / wipeout: follows the runtime's board";
                if (act != s.action) {
                    BLOGI("board '%s': %s (lifecycle phase %u, possession %u, rule %s)", cur_model().id, act, s.phase,
                          s.possession, s.cfg.hand_rule.load() ? "possession" : "phase (0.9.1)");
                    s.action = act;
                }
                if (held && s.cfg.in_hand_mode != 0 && carry_ok) {  // 0.8.0 + carry fix: in the player's right hand
                    s.far_stay = false;
                    mode = carry_tick(out);
                } else if (stay) {
                    if (s.attached) hand_detach("hidden by Skate");
                    s.carry = State::Carry::none;
                    if (!s.far_stay) {
                        s.far_stay = true;
                        const vise::Vec3 at = ent_coords(s.ent);
                        const vise::Vec3 pc = ent_coords(player_ped());
                        BLOGI("board '%s' left at (%.2f, %.2f, %.2f), %.1f m from the player (Skate hid it); the runtime "
                              "board is at (%.0f, %.0f, %.0f) until the fetch",
                              cur_model().id, at.x, at.y, at.z, dist(at, pc), p.x, p.y, p.z);
                    }
                    if (s.hidden) {
                        set_visible(s.ent, true);
                        s.hidden = false;
                    }
                    mode = "free (stays)";
                } else {
                    s.far_stay = false;
                    if (s.attached) hand_detach("riding again");
                    if (s.carry != State::Carry::none)
                        BLOGI("in hand (carry %u) ended after %d ticks (%s)", s.carries, s.carry_ticks,
                              held                 ? "board_in_hand off"
                              : s.possession == 2u ? "dropped / thrown: the board is free"
                                                   : "riding again");
                    s.carry = State::Carry::none;
                    const bool hide = (s.cfg.hide_in_hand || !carry_ok) && held;
                    if (hide != s.hidden) {
                        set_visible(s.ent, !hide);
                        s.hidden = hide;
                        BLOGI("%s (board in hand)", hide ? "hidden" : "shown");
                    }
                    place();
                }
            } else if (s.want == Mode::test || s.want == Mode::idle) {
                // Lying on the ground: placed when grounded, the ground re-probed every second (collision streams).
                mode = s.want == Mode::test ? "test" : "idle";
                if (s.placed == 0 && s.want == Mode::test) {
                    test_target();
                    place();
                } else if (now >= s.next_ground) {
                    s.next_ground = now + (s.grounded ? 1000 : 250);
                    const float old = s.ground_z;
                    const bool was = s.grounded;
                    if (ground_target(s.idle_x, s.idle_y, s.idle_zref, s.idle_yaw) &&
                        (!was || std::fabs(s.ground_z - old) > 0.01f))
                        place();
                }
            } else if (s.want == Mode::ride) {
                mode = "ride (no output yet)";
            }
            if (now >= s.next_reassert) {  // the elected script thread can change: re-assert the holds
                s.next_reassert = now + 1000;
                ent_set(nh::SET_ENTITY_COLLISION, s.ent, {false, false, false}, "SET_ENTITY_COLLISION");
                ent_set(nh::FREEZE_ENTITY_POSITION, s.ent, {true}, "FREEZE_ENTITY_POSITION");
            }
            if (now >= s.next_readback && s.have_target && s.want != Mode::off) {  // 2026-12-09 lifecycle: not a put-away board
                s.next_readback = now + 1000;
                readback(mode);
            }
        }
    }
}

void VISE_CALL menu_action(void*) { S().menu_req.store(true); }

void VISE_CALL menu_delete_all(void*) { S().delete_all_req.store(true); }

uintptr_t game_image() {
    State& s = S();
    if (!s.image_checked) {
        s.image_checked = true;
        s.image = find_image();
    }
    return s.image;
}

const char* menu_label() { return S().label; }

// ---- 2026-12-09 board picker API ----
int model_count() { return kModelCount; }
const char* model_display(int i) { return i >= 0 && i < kModelCount ? kModels[i].display : "?"; }
const char* model_id(int i) { return i >= 0 && i < kModelCount ? kModels[i].id : "?"; }
int model_selected() { return S().sel; }
bool drop_stays() { return S().cfg.hand_rule.load() != 0; }
void set_drop_stays(bool on) {
    State& s = S();
    s.cfg.hand_rule.store(on ? 1 : 0);
    s.action = nullptr;  // tick-only reader; re-logs the board's state with the new rule
    BLOGI("boardhand: in-hand rule -> %s (pad menu; ini board_in_hand_rule keeps the start value)",
          on ? "possession held only (drops stay)" : "phase RELEASED or held (0.9.1)");
}
int group_count() { return G_count; }
const char* group_name(int g) { return g >= 0 && g < G_count ? kGroupNames[g] : "?"; }
int model_group(int i) { return i >= 0 && i < kModelCount ? static_cast<int>(kModels[i].group) : -1; }

void select_model(int i, const char* why) {
    State& s = S();
    if (i < 0 || i >= kModelCount) return;
    const int old = s.sel;
    s.sel = i;
    s.bad[i] = false;  // picked again on purpose: one more try this session
    BLOGI("choice (%s): '%s' -> '%s' (%s); board entity now '%s': %s", why, kModels[old].id, kModels[i].id,
          kModels[i].name, kModels[s.cur].id,
          s.st == St::live                         ? "live, replaced now"
          : s.st == St::wait                       ? "create task running, replaced when it finishes"
          : s.st == St::refresh || s.st == St::model || s.st == St::submit ? "loading, restarted with the new model"
                                                    : "none, the next spawn takes it");
    save_choice();
    if (s.host && s.cfg.enabled) apply_choice();
}

void shutdown() {
    State& s = S();
    if (s.st == St::live)
        BLOGW("unload with a board spawned (handle %016llX:%016llX): natives can't run here, it stays until the "
              "game cleans it up",
              static_cast<unsigned long long>(s.ent.hi), static_cast<unsigned long long>(s.ent.lo));
    if (s.pinned) BLOGW("unload with the create task still pinned (left pinned)");
    size_t others = 0;
    for (const Spawned& sp : s.spawned) others += !(sp.h.hi == s.ent.hi && sp.h.lo == s.ent.lo);
    if (others) BLOGW("unload: %zu other board handles from this session may still exist", others);
    s.host = nullptr;
}

// ---- 2026-12-09 ramps: the create path above (spawn_tick submit / wait), for ramps.cpp ----
bool spawn_ready() { return S().host && engine_ready(); }

bool owns_entity(const vise::NativeHandle& h) {
    const vise::NativeHandle& e = S().ent;
    return h.valid() && e.valid() && e.lo == h.lo && e.hi == h.hi;
}

bool spawn_submit(uint64_t model, const vise::Vec3& at, SpawnJob& j, const char*& why) {
    State& s = S();
    j = SpawnJob{};
    if (!spawn_ready()) return why = "engine checks failed or off after a fault", false;
    int32_t slot = -1;
    why = "";
    const uint32_t token = object_token(slot, why);
    if (!token) return false;  // no_tls_prog / no_task_token(...): transient
    vise::NativeCall c;  // {model, v3, 0 net, 1 host, 0, dynamic 0, force_object 0, flags 0, 0, token} (as spawn_tick)
    c.push_u64(model);
    c.push_vec3(at);
    c.push_u64(0);
    c.push_u64(1);
    c.push_u64(0);
    c.push_u64(0);
    c.push_u64(0);
    c.push_u64(0);
    c.push_u64(0);
    c.push_u64(token);
    if (!nat(nh::CREATE_OBJECT_NO_OFFSET, c, "CREATE_OBJECT_NO_OFFSET (ramps)")) return why = "CREATE_OBJECT_NO_OFFSET call", false;
    const uintptr_t task = static_cast<uintptr_t>(c.return_u64(0));
    if (task < 0x10000u || !readable(task, 0x40)) return why = "bad task pointer", false;
    if (!seh_pin(j.holder, task)) {
        s.engine_ok = false;  // off for the session after a fault (rule 8)
        return why = "task pin faulted (engine path off until restart)", false;
    }
    j.strong = static_cast<uint32_t>(j.holder[0]);
    if (!j.strong) return why = "task pin gave no strong handle", false;
    j.pinned = true;
    j.slot = slot;
    j.program = current_program(slot);
    j.frames = 0;
    return true;
}

SpawnRes spawn_poll(SpawnJob& j, vise::NativeHandle& h, const char*& why) {
    State& s = S();
    if (!j.pinned) return why = "no job", SpawnRes::failed;
    const uintptr_t a = resolve_strong(j.slot, j.strong);
    uint64_t q[8] = {};
    if (a >= 0x10000u && rd(a, q, sizeof(q))) {
        const uint32_t status = static_cast<uint32_t>((q[2] >> 16) & 0xFFu);
        if (status >= 5u) {  // finished: only now unpin
            const uint64_t err = q[4];
            h = vise::NativeHandle{q[5], q[6]};
            if (!seh_unpin(j.holder)) {
                s.engine_ok = false;
                BLOGW("task unpin faulted (ramps): engine path off until restart");
            }
            j.pinned = false;
            if (status != 5u || err != 0 || !h.valid()) return why = "the engine refused the create task", SpawnRes::failed;
            return SpawnRes::done;
        }
    }
    if (++j.frames >= 300) {
        j.pinned = false;  // never unpin a task that is still running: left pinned
        return why = "create task still running after 300 ticks (left pinned)", SpawnRes::failed;
    }
    return SpawnRes::pending;
}
// end 2026-12-09 ramps

}  // namespace board
