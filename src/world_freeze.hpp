// vise-skate: the world stops while a replay plays. Bookkeeping in world_freeze_core.hpp.
//
// How (game natives only, no memory writes; VISE has no world pause that keeps the scripted camera and the ped's pose
// writer running):
//   - MISC::SET_TIME_SCALE(0.01): the whole simulation (physics, traffic, peds, props, particles, the game timer) runs
//     at 1 %. Re-asserted every tick (other scripts share the channel). Never 0.0 (the game's time-scale lock). The
//     scale before is read with MISC::_GET_SCRIPT_TIME_SCALE and put back. SET_GAME_PAUSED is not used: it stops the
//     update loop the ped pose and the camera need.
//   - ENTITY::FREEZE_ENTITY_POSITION on the vehicles and on-foot peds near the skater (PED::GET_PED_NEARBY_VEHICLES /
//     _PEDS around the player, read when the replay starts, before the ped moves to the replay's first frame): what
//     would still creep at 1 % stands still. Only entities nobody else froze; never mission entities (unless the mod's
//     own keep-cars claim), the player's last vehicle (GET_PLAYERS_LAST_VEHICLE), peds in vehicles, ragdolling or dead
//     peds. Props are left to the time scale (object handles go stale 1-2 ticks after a scan, so one could not be
//     reliably let go again).
//   - CLOCK: the clock is read when the freeze starts and set back (SET_CLOCK_TIME, no skip event) whenever it moved.
//     CLOCK::PAUSE_CLOCK is not used: it dereferences the script handler without a null check (VISE docs).
//   - The vehicles the world replay recorded (world_replay.hpp) are held too, wherever they are now, if they still have
//     the recorded model (same exclusions otherwise): the world replay poses them.
// Release: every held entity that still exists with the model it had is let go; vehicles get the velocity they had
// (SET_ENTITY_VELOCITY); the time scale and the clock go back.
// Time scale and clock go through VISE's SDK (vise::game::World: set_time_scale clamps to its kMinSafeTimeScale,
// set_clock_time).
// Clothes and hair: the cloth job's dt is the scaled game timer, so the freeze hands its time scale to the cloth job
// detour (skel::sim_time_scale; 1.0 again at every release) and the player's clothes step at the ride's dt.
//
// Tick thread only (natives). Unload cannot run natives: while engaged, a recovery file in the plugin's folder
// (skate\replay-freeze-<pid>-<process creation time>.txt, one per game process: the scale to put back, the held
// handles with their models, the posed vehicles' live poses) is kept; the next load in the same game process (recover,
// from its first tick, retried while the natives do not answer, at most kRecoverTries ticks) puts those poses back,
// lets those entities go, puts the time scale back and only then deletes the file. Files of game processes that are
// gone are deleted; a running second instance's file is left alone. A script time scale found at the freeze's own
// value with no file is put back to 1.0 too. A failed model read never counts as another entity (same_identity).
#pragma once

#include <vise.hpp>

#include <string>
#include <vector>

namespace wfreeze {

// `dir`: the plugin's data folder (the recovery file). No natives.
void init(const vise_host_api_v1* host, const std::wstring& dir);
// Every tick (natives): undoes a freeze a fault or an unload left behind in this game process (until done), and sends
// again a time scale a release could not put back (while it still reads the freeze's value, at most kRecoverTries
// ticks).
void recover();

// An entity and its model (0: not read).
struct Ent {
    vise::NativeHandle h{};
    uint64_t model = 0;
};

// Freezes the world around `player` (idempotent: a second engage keeps the first snapshot). Call while the ped still
// stands at the live skater. `recorded`: vehicles the world replay will pose, held wherever they are if they still
// have the recorded model (same exclusions otherwise). `why` for the log.
void engage(const vise::NativeHandle& player, const char* why, const std::vector<Ent>& recorded = {});
// The vehicles the freeze holds, with the model read at the freeze (the world replay poses only these).
std::vector<Ent> held_vehicles();
// After the world replay began: the recovery file with its live poses too.
struct LivePose {
    Ent e;
    float p[3] = {0, 0, 0};
    float r[3] = {0, 0, 0};
};
void persist(const std::vector<LivePose>& posed);
// Every tick while engaged: the time scale re-asserted, the clock held.
void tick();
// Lets everything go that engage froze (idempotent).
void release(const char* why);
bool engaged();

// Plugin unload (no natives): logs a freeze left engaged (its recovery file stays for the next load).
void on_unload();

}  // namespace wfreeze
