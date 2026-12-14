// vise-skate: GTA control suppression while skating (2026-12-08). See code/brain/world/skate/PORT.md section 10.
//
// GTA VI 1.0.2.1 has no DISABLE_ALL_CONTROL_ACTIONS (not in profiles/natives.1.0.2.1.json; the game's scripts use
// control-request presets, _ADD_CONTROL_REQUEST_THIS_FRAME, whose preset names are unknown). So the set is built from
// the game's own action id table (controls_table.hpp, generated from the exe at RVA 0x6191240) and every action in
// it is disabled each tick with PAD::DISABLE_CONTROL_ACTION(0, hash, 1), except the kept ones (pause / frontend /
// game menu / cursor; vehicle actions, which can't fire on foot). The runtime reads the pad itself (XInput / SDL3),
// so this does not affect skating.
//
// ini [skate]: suppress_controls=1, controls_mode=all|list, controls_keep=<names or prefixes ending in '_'>,
// controls=<extra INPUT_* names or 0x hashes, always added>.
#pragma once

#include <vise.hpp>

#include <skatev_runtime.h>

#include <cstddef>
#include <string>

namespace controls {

// Plugin entry (no natives): reads the ini, builds and logs the suppressed set once.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

// Tick only: disables the whole set for this frame (pad 0). Logs the cost of the first call and every 30 s.
void suppress();
void suppress_phone();
void cancel_phone();
// 2026-12-09 cardstyle2: the wheel actions only (names with WHEEL / QUICK_SELECT / RADIAL_MENU, next / prev weapon),
// every tick while the board is out, so LB never opens the game's wheels then (also during a bail handoff).
void suppress_wheel();

std::size_t count();

// 0.5.0 (2026-12-08): while the skate list menu (skate_ui.cpp) is open, suppress() leaves every INPUT_GAME_MENU_* and
// INPUT_FRONTEND_* action enabled even if the ini put one in the set, so the game's list menu can be driven. Tick only.
void set_menu_passthrough(bool on);
// 2026-12-10 (user): gun aim; INPUT_LOOK_* (right stick turns GTA's camera) and INPUT_AIM / _AIM_IN_AIR (forced:
// GTA's reticle) left enabled. Tick only.
void set_look_passthrough(bool on);

}  // namespace controls
