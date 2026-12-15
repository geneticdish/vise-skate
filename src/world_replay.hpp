// vise-skate: world replay. The vehicles near the skater are recorded with the skater's own replay and posed from the
// recording while it plays, so a replay shows how the traffic moved. Pure part in world_replay_core.hpp.
//
// Recording: every 100 ms of riding (10 Hz, never twice in one Skate tick) the game's nearby vehicle list around the
// player is read (PED::GET_PED_NEARBY_VEHICLES via dynamic::nearby) and the nearest 32 within 70 m that exist and are
// not mission entities (the mod's own keep-cars claims excepted) nor the player's last vehicle are kept with their
// position, rotation (order 2) and model, tagged with the Skate tick. Kept back to the skater's oldest kept frame. Each vehicle costs 5 natives (DOES_ENTITY_EXIST, IS_ENTITY_A_MISSION_ENTITY, GET_ENTITY_MODEL,
// GET_ENTITY_COORDS, GET_ENTITY_ROTATION), plus 2 a sample (the list, GET_PLAYERS_LAST_VEHICLE). The recorder logs
// its cost once a minute.
// Replay: the recorded vehicles that still exist with the recorded model are held by the world freeze too
// (world_freeze.hpp), wherever they are now; when the shown frame moved, each goes where the recording has it
// (SET_ENTITY_COORDS_NO_OFFSET with no overlap clear; SET_ENTITY_ROTATION only when it turned; nothing when it stands)
// and stands at its live pose outside its recorded span (not hidden before it: SET_ENTITY_VISIBLE on a vehicle would
// leave its occupants floating). Each put follows an identity check of that handle (DOES_ENTITY_EXIST +
// GET_ENTITY_MODEL; a failed model read is unknown, existence decides); the setters spend at most 350 us a frame (the
// rest first next frame, at that frame's tick). End: every posed vehicle gets its live pose back before the freeze
// lets it go (which gives its velocity back).
// Not replayed: peds (their animation is held by the time scale: a posed ped would glide as a statue; peds in a vehicle
// ride along with it) and props (object handles go stale 1-2 ticks after a scan: one could not be put back for sure).
//
// Tick thread only (natives).
#pragma once

#include <vise.hpp>

#include "world_replay_core.hpp"  // Pose

#include <cstdint>
#include <vector>

namespace wreplay {

void init(const vise_host_api_v1* host);

// While riding and no replay plays: takes a sample when one is due. `tick` = SvOutput::tick, `oldest` = the tick of
// the skater's oldest kept frame, `at` = the skater.
void record(const vise::NativeHandle& player, uint64_t tick, uint64_t oldest, const vise::Vec3& at);
// A new recording: the traffic's starts over too.
void clear();

// A vehicle and its model (0: not read).
struct Recorded {
    vise::NativeHandle h{};
    uint64_t model = 0;
};
// The recorded vehicles with the model each was recorded with (for the freeze to hold; existence, model and mission
// checks are the freeze's).
std::vector<Recorded> recorded();
// Replay started (after the freeze engaged): the vehicles the freeze holds (with the model it read) that the recording
// knows with that model are the posed set; their live pose is saved and added as the recording's last sample (Skate
// tick `live_tick`; `oldest` as for record).
void begin(const std::vector<Recorded>& held, uint64_t live_tick, uint64_t oldest);
// The posed set's live poses (the freeze's recovery file keeps them in case the plugin goes away mid-replay).
struct Live {
    vise::NativeHandle h{};
    uint64_t model = 0;
    Pose pose{};
};
std::vector<Live> live_poses();
// Every tick the replay shows a frame: poses the set at Skate tick `tick` (fractional); nothing when the shown tick has
// not moved since the last call.
void pose(double tick, float period);
// Replay over: every posed vehicle back to its live pose (before the freeze lets go).
void end(const char* why);

}  // namespace wreplay
