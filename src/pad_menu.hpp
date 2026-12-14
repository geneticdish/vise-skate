// vise-skate: the gamepad card menu (2026-12-09 padmenu). See code/brain/world/skate/notes/2026-12-09-pad-menu.md
// (control map, gate choice, what was ported, test steps; NOT run in game yet).
//
// The LB legend panel (hud_overlay.cpp) becomes a paged card while LB is held (riding, or on foot when the player is
// free; ini pad_menu_gate). Page tabs run in one row along the card's bottom edge.
//
//   LB + d-pad right  next page (wraps)                     [every page; replaces "LB + left = skate list menu"]
//   LB + d-pad left   start / stop skating                  [every page; plugin_entry's chord]
//   2026-12-09 cardstyle2: left / right swapped (user); ini pad_menu_start_dpad=right restores the old map
//   (right = start / stop, left = next page). On foot (not board out) the card is not shown: the overlay draws only
//   our slot in the game's item row (wheel mode); the card is up while the board is out (riding, activating, bail
//   handoff). Debug > Card position moves the two anchors (wheel slot / skate card) and saves them to the ini.
//   LB + d-pad up/dn  Marker page: go to marker / place marker (as before)
//                     list pages: move the selection (auto-repeat while held)
//   LB + A            Marker page: quick slot (quickmenu.cpp, as before); list pages: select / toggle / open
//   LB + B            list pages: back out of a sub-page (Marker page: quick menu's free slot, as before)
//
// Pages: Marker, Boards (groups > models), Teleport, Ramps (ops > models), Review (mark for rail review), Debug (the
// collision view, world cache, bone watch and the newest garment A/B rows only).
//
// 2026-12-11 menu-cleanup (user): the text above is the 2026-12-09 design; what changed:
//   - The LB-hold card shows ONLY the Marker page (no page tabs, no next-page chord).
//   - LB + d-pad right (or VISE Menu > Skate > "Open skate menu") opens the same card as the static
//     SKATE MENU: it stays up without LB. D-pad up / down move, A picks, B goes back one list (B on the first list
//     closes), the chord again closes. Lists: Skate menu (home) > Board, Teleport, Ramps, Park editor, Free camera,
//     Settings (> Card position), Rails editor, Debug (> A/B switches, Logs and tools).
//   - Needs the overlay (borderless / windowed). Without it plugin_entry opens the game's list menu (skate_ui) instead.
//   - Teleport: Y deletes a saved spot; Mark aimed: Y = not solid (B is "back" on those rows now).
//
// The card calls the same functions the VISE Menu rows / the skate list menu call (atomics or tick-side requests);
// the two plugin-local ones (park teleport, collision view) come back in TickOut::host. On list pages every d-pad up /
// down and face button pressed while the card is up is hidden from Skate and from the quick menu until released; on
// foot the game's controls are disabled while a list page is up (TickOut::suppress_game).
//
// Tick only. No natives here (board::select_model / ramps::request / orails::request_mark are tick-side requests).
#pragma once

#include <vise.hpp>

#include "hud_overlay.hpp"

#include <cstdint>
#include <string>

namespace pad_menu {

void init(const vise_host_api_v1* host, const std::wstring& ini_path);

bool configured();  // ini pad_menu=1
bool vise_pages();  // ini pad_menu_vise_pages=1 (default): the VISE Menu pages stay mounted as the fallback

// 2026-12-11 menu-cleanup: the skate menu chord (LB + d-pad right) opens / closes the card as the static
// skate menu when this is true (pad menu on and the overlay can draw); else plugin_entry opens the game's list menu.
bool takes_menu();
void request_toggle();  // the next tick opens the skate menu, or closes it
bool menu_wanted();     // the skate menu is up or asked for: plugin_entry computes on_foot_ok / paused then
// 2026-12-09 cardstyle2: true = LB + d-pad left starts / stops skating (default), false = LB + d-pad right (old map).
bool start_left();
// 2026-12-09 dynobj: the card is up on Debug with "Mark aimed object" selected (aim_mark draws the cursor then).
void close_for_replay();
bool review_open();
// 2026-12-14 (user): the skate menu's selected row takes d-pad left / right (Settings boost rows): plugin_entry skips
// its LB + left / right chords (start / stop, menu) then
bool lr_taken();
// test bridge: 0 Marker (LB card), 1 Skate menu, 2 Boards, 3 Teleport, 4 Ramps, 5 Settings, 6 Rails editor, 7 Debug,
// 8 A/B switches, 9 Logs and tools
int page();

// tp_*: 2026-12-10 saved teleports; free_cam: 2026-12-11 the World Labels free camera (plugin_entry presses its key)
enum class Host : uint8_t { none, park, view_toggle, tp_go, tp_add, free_cam };

// 2026-12-11 menu-cleanup: the rows of Settings (0), Debug > A/B switches (1) and Debug > Logs and tools (2) call
// plugin_entry's existing menu callbacks (atomics / tick-side requests only). get != null: a toggle (fn(user, !get()));
// else an action (act(user)). Filled by plugin_entry.cpp.
struct ExtRow {
    const char* text;
    bool (*get)();
    void(VISE_CALL* fn)(void*, int32_t);
    void(VISE_CALL* act)(void*);
    void* user;
};
int ext_rows(int which, ExtRow* out, int max);

struct TickIn {
    uint16_t buttons = 0;         // raw pad (XInput layout)
    bool riding = false;          // skate state ACTIVE and the runtime live
    bool on_foot_ok = false;      // not skating and the player is free (computed while LB is held / menu_wanted())
    bool paused = false;          // game paused / loading / faded (computed while LB is held / menu_wanted())
    bool list_menu_open = false;  // the game's skate list menu (LB + d-pad right) is open / holds the pad
    bool view_on = false;         // "Show Skate collision" (plugin_entry's g_view_on)
    bool board_out = false;       // 2026-12-09 cardstyle2: skate state not off, or a bail handoff running
};

struct TickOut {
    bool active = false;       // the card is up
    bool marker_page = true;   // up / down / face buttons keep their old meaning (marker chords, quick slots)
    uint16_t mask = 0;         // buttons to hide from Skate and the quick menu this tick
    bool suppress_game = false;  // on foot, list page up: disable the game's controls this tick
    Host host = Host::none;    // a plugin-local action picked this tick
    int tp = -1;               // Host::tp_go: teleports:: index
};

// Every tick, after the chord block and the skate list menu, before run_pad is masked.
TickOut tick(const TickIn& in);

// Fills li.card (after tick, same tick).
void legend(hud_overlay::LegendIn& li);

void shutdown();

// 2026-12-10 (user): Debug's first row, the wipeout mode (normal / forgiving / off); defined in plugin_entry.cpp.
const char* wipeouts_name();
void wipeouts_next();

}  // namespace pad_menu
