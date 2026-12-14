// vise-skate: the park editor (2026-12-09 forge). A controller-first placement mode for skate park pieces, after
// the general UX of a console level editor (fly a free camera, browse a palette with the d-pad, spawn / grab / nudge /
// rotate / delete with the face buttons and bumpers). See code/brain/world/skate/notes/2026-12-09-park-editor.md.
//
// It edits ramps.cpp's placements (same entities, same ramps.json, same static host-world collision): spawns go
// through ramps::add (task-token create), moves through ramps::move, a held piece is left out of Skate's collision
// until it is released (its frame is then read back and the host world pushed again).
//
// Entry: pad card Ramps page "Edit park" or VISE Menu Skate > "Park editor" (both only set an atomic; the tick acts).
// While it runs: our own script camera (DEFAULT_SCRIPTED_CAMERA, CREATE_CAMERA / SET_CAM_* / RENDER_SCRIPT_CAMS as
// camera.cpp; SET_FOCUS_POS_AND_VEL as VISE Menu's freecam), the player frozen (+ invincible, ini), every GTA control
// action disabled each tick (controls::suppress), the rest of the plugin gets a neutral pad, and the overlay card
// shows the palette, the selection and the controls. The aim is a synchronous LOS shape test from the camera.
// Exit (B, the menu, or skating starting) restores the gameplay camera, focus and the player.
//
// Natives only in tick(); request_* are atomics (any thread).
#pragma once

#include "hud_overlay.hpp"

#include <vise.hpp>

#include <skatev_runtime.h>

#include <string>

namespace forge {
// Script thread only. Survives leaving the editor and restarting a ride.
struct Spot { bool valid=false; float x=0,y=0,z=0,yaw=0; };
inline Spot spot{};

// Plugin entry (no natives): ini block "2026-12-09 forge".
void init(const vise_host_api_v1* host, const std::wstring& ini_path);
bool enabled();

void request_enter(const char* why);  // atomic: the next tick enters (skating: stops it first)
bool active();                        // the editor runs (tick state)
// The editor owns the pad (running, or its buttons are still down after the exit): the rest of the plugin should see
// a neutral pad this tick.
bool wants_pad();
// True once when the editor waits for skating to stop (the host sets its stop request).
bool wants_skate_stop();
bool wants_skate_start();  // 2026-12-09 (user): exit asked to start skating again (once)
// An entry is requested / waiting: the host fills TickIn::player_free (blocked() costs natives) only then.
bool enter_pending();

struct TickIn {
    vise::NativeHandle ped{};
    SvPad pad{};
    bool sony=false;
    bool skating = false;      // skate state not off
    bool player_free = false;  // blocked(ped) == nullptr (no cutscene / vehicle / ragdoll)
    float dt = 0.016f;
};
void tick(const TickIn& in);  // natives

// The card (title, palette rows, face-button rows, status); call after pad_menu::legend. No natives.
void legend(hud_overlay::LegendIn& li);

void shutdown();  // no natives: logs if the editor was still up

}  // namespace forge
