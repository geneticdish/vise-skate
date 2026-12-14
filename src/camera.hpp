// vise-skate: the skate camera (2026-12-08). See code/brain/world/skate/PORT.md section 10.
//
// Source (ini camera_source): "runtime" = Skate 3's own follow camera from the runtime (SvOutput.camera_valid /
// camera_position / camera_rotation degrees pitch-roll-yaw order 2 / camera_fov; SK8V's host sets exactly these
// each frame), "host" = a chase camera computed here, "auto" (default) = the runtime's when it publishes one, else
// the host's (sources switch with a short blend).
//
// Host chase camera: follows the skater root (steady through board flips), behind and above it, looking at the
// skater; yaw springs toward the travel direction (horizontal velocity) at speed, toward the skater's facing when
// slow; level (roll 0) always; pulls in at low speed; kept above the ground. No stick input anywhere.
//
// Natives (tick only): CREATE_CAMERA(DEFAULT_SCRIPTED_CAMERA, 1), SET_CAM_ACTIVE, RENDER_SCRIPT_CAMS, SET_CAM_COORD,
// SET_CAM_ROT (radians, order 2), SET_CAM_FOV, DOES_CAM_EXIST / IS_CAM_RENDERING (re-assert every 500 ms: the
// elected script program can change, CLAUDE.md rule 4), DESTROY_CAM. Vignette fix modes (see below):
// _CLEAR_CAM_DOF_PARAMS, SET_CAM_MOTION_BLUR_STRENGTH, _SET_LENS_MODEL_OF_CAM, _SET_TIMECYCLE_MODIFIER_BY_HASH,
// SET_TIMECYCLE_MODIFIER_STRENGTH, GET_TIMECYCLE_MODIFIER_INDEX, CLEAR_TIMECYCLE_MODIFIER.
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <atomic>
#include <string>

namespace camera {

// 2026-12-10 (user): Skate 3's camera angle, 0 Low / 1 High (the runtime's default), ini camera_type=low|high; the
// menu sets it, plugin_entry's tick sends it with sv_set_camera_type.
inline std::atomic<int> g_type{1};
// 2026-12-10 (user): the skater's stance, 0 regular / 1 goofy (start: ini presentation_flags bit 3); LB + R3 sets it,
// plugin_entry's tick sends it with sv_set_stance. Kept here with the camera: the riding options the quick menu toggles.
inline std::atomic<int> g_goofy{0};
// 2026-12-10 (user): gun mode, LB + B on the main card page (quickmenu); the tick's gun code aims while it is on.
inline std::atomic<bool> g_gun{false};
// 2026-12-10: gun aim (RB held): update() hands the view to GTA's gameplay camera (200 ms ease) and takes it back.
inline std::atomic<bool> g_yield{false};
// 2026-12-10: GTA's _IS_PED_AIMING for the player this tick (gun::tick reads it while aiming); update() hands the view
// over only once GTA's aim has settled (the first aim of a session flickers 0/1 for 2 frames, and the ease snapped).
inline std::atomic<bool> g_gta_aiming{false};
// 2026-12-10: the skate camera's last yaw / pitch (radians), for the gun aim's first moments: GTA's rendered camera still
// points where it was before the ride until the aim's sync takes hold (the first aim turned the body behind).
inline std::atomic<float> g_view_yaw{0.0f}, g_view_pitch{0.0f};
inline std::atomic<bool> g_view_ok{false};
// 2026-12-10 (user: the first aim snapped behind-left): GTA's gameplay camera heading is RELATIVE to the ped, so the
// gun aim must not turn the ped until the hand-off (sync + ease) is done. Tick count when it is done; 0 = not yet.
inline std::atomic<unsigned long long> g_gta_cam_at{0};

// Plugin entry (no natives): reads the ini camera* keys.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Tick, every frame while skating is ACTIVE (riding, bailing, or off-board with the board in hand).
void update(const SvOutput& out);

// Tick: stop rendering (eases back to GTA's camera) and undo the vignette fix; the script camera is deactivated and
// destroyed by idle_tick once the ease is done (2026-12-09 lifecycle).
void off(const char* why,bool photo=false);
bool gameplay_rendering();

// 2026-12-09 transition (PORT.md section 33): tick, from start_skating: create the script camera now (not rendered;
// update() renders it after the first pose). A CREATE_CAMERA -1 is retried every tick, GTA's camera stays meanwhile.
void prepare();

// 2026-12-09 lifecycle (PORT.md section 35): tick, every tick. Destroys the last ride's camera once GTA's camera has
// eased back in (off() only stops rendering), and while not skating prewarms the vignette fix once (image and
// signature checks, the three exposure modifiers found) so the first start does not pay for it.
void idle_tick(bool skating);

// Plugin unload (no natives): logs a live camera.
void shutdown();

// Vignette fix (2026-12-09, PORT.md section 30; brain world/notes/2026-12-09-speed-aim-vignette.md). ini
// cam_vignette_fix: 0 off, 1 exposure-system vignette modifiers SPOTMETER_fast / _fast_vignettefix / _aiming
// disabled (engine data write, the default), 2 speed-vignette thresholds raised (engine data write), 3 counter
// timecycle MODULE_postfx_base (script timecycle slot), 4 camera DOF cleared + motion blur 0, 5 camera lens model
// 0x785F0137, 6 all of 1..5. Applied from the tick while skating; everything is restored at the stop.
// Menu callback (no natives): asks the tick for the next mode (0 -> 1 -> ... -> 6 -> 0).
void VISE_CALL menu_cycle_vignette(void* user);

}  // namespace camera
