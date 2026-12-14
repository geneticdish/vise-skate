// vise-skate: the small d-pad legend (2026-12-08, 0.7.0-exp). See code/brain/world/skate/PORT.md section 17 and
// notes/2026-12-08-ux-controls.md section 4 (route 1).
//
// A click-through, topmost, layered (per-pixel alpha) window on its own thread, as vise-menu's overlay_d3d11.cpp
// tracks the game window (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
// game window = the largest visible top-level window of this process). Drawing is plain software + GDI text into a
// 32-bit premultiplied DIB, shown with UpdateLayeredWindow (no D3D: nothing to lose on a device reset). The panel
// sits at the ini screen fractions legend_x / legend_y (its bottom-left corner, client-relative), ~200 x 90 px at
// 1080p x legend_scale.
//
// The tick decides what to show (legend_tick: LB held while riding or on foot, hold progress, "Marker placed" flash)
// and publishes a Frame under a mutex; the window thread never calls natives. It hides the window when the game is not
// the foreground window, is minimised, or no Frame came for 400 ms. Thread log lines are queued and written by the
// tick (drain in legend_tick). Any window / GDI failure ends the thread: the tick then falls back to the hint box.
//
// ini [skate]: legend=overlay|hint|off (default overlay), legend_x=0.16, legend_y=0.93, legend_scale=1.
// 2026-12-09 cardstyle (notes/2026-12-09-pad-menu.md, "Card style"): legend_show_delay=0.5 (LB held this long before
// the window draws; drawing only, input untouched), legend_fade_in=0.18 / legend_fade_out=0.15 (window constant
// alpha, smoothstep), legend_slot=1 (slot box like the game's LB item slots left of the panel, skateboard icon, one
// bottom bar with legend_slot_label + the page tabs), legend_slot_size=100 (px at 1080p). legend_x = the panel's left
// edge (the slot box hangs left of it), legend_y = the bottom edge.
// 2026-12-09 preview (notes/2026-12-09-pad-menu.md, "Model preview"): on the pad card's Boards / Ramps pages the slot box
// shows a thumbnail of the highlighted model (offline renders read from skate_previews.bin, made by
// tools/gen/gen_skate_previews.py; 2026-12-09 runtime-data; PNG decoded with WIC on the window thread), cross-faded over legend_preview_fade;
// legend_preview=1, legend_preview_size=96 (px at 1080p; the slot widens to fit).
// Invisible in exclusive fullscreen (larp: use borderless / Alt+Enter).
#pragma once

#include <vise.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace hud_overlay {

// Plugin entry (no natives): reads the ini, logs it, starts the window thread when legend=overlay.
void init(const vise_host_api_v1* host, const std::wstring& ini_path);

struct LegendIn {
    uint16_t buttons = 0;        // raw pad (XInput layout)
    bool sonyKeys=false, replayReady=false, flightReady=false;
    bool riding = false;         // skate state ACTIVE
    bool on_foot_ok = false;     // not skating and the player is free (only computed when needs_state())
    bool menu_open = false;      // skate list menu open / holding the pad
    bool paused = false;         // game paused / loading / faded (only computed when needs_state())
    float marker_dist = -1.0f;   // 2D distance skater -> our marker guess (-1 = none)
    uint32_t marker_places = 0;  // place chords seen so far (marker.cpp)
    bool marker_doubtful = false;
    // 2026-12-09 quickmenu: the LB quick menu (quickmenu.cpp) while riding with LB held: a title row, then one row per
    // face-button slot (glyph 'A' / 'B' / 'X' / 'Y'), drawn above the d-pad rows. bar = cooldown / armed bar (-1 none).
    struct QuickRow {
        char glyph = 0;
        char text[40] = {};
        float bar = -1.0f;
        bool dim = false;  // slot not usable now (cooldown, off the board)
        bool lit = false;  // its button is down / just fired
    };
    bool quick = false;
    char quick_title[48] = {};
    QuickRow quick_rows[5]{};
    int quick_n = 0;
    // 2026-12-09 padmenu: the gamepad card (pad_menu.cpp; notes/2026-12-09-pad-menu.md). card.on = the pad menu owns
    // the panel: the page tabs run in one row along its bottom edge. Marker page (list = false): the legend above,
    // d-pad left reads left_text ("Next page: ..."). List pages: a title row, the page's rows (sel = selection band,
    // check = on / off box, -1 none), a hint row, then d-pad right / left.
    struct CardRow {
        int8_t replay_button = 0;
        char text[48] = {};
        int8_t check = -1;
        bool dim = false;
        bool cur = false;  // 2026-12-09: the current pick: green text (was a " (current)" suffix)
        // 2026-12-09 debuglegend: the check box is a legend swatch in this collision view colour (kViewRgb index;
        // -1 = the usual green check)
        int8_t swatch = -1;
    };
    // 2026-12-11 menu-cleanup: no page tabs / next-page text any more. sticky = the static skate menu (LB + d-pad right): the
    // list card is drawn without LB (on foot too) until pad_menu closes it.
    struct Card {
        float playhead=-1, marks[32]{};
        int markCount=0;
        bool on = false;
        bool list = false;
        bool sticky = false;
        char title[48] = {};
        CardRow rows[10]{};
        int nrows = 0, sel = -1;
        char hint[48] = {};
        // 2026-12-09 cardstyle2: the Card position sub-page is open (pos_sel = its selected row's text): while the
        // wheel anchor is edited the card is drawn as the wheel slot, with pos_sel + the position in its hint pill
        bool pos_page = false;
        char pos_sel[40] = {};
        // 2026-12-09 preview: the model the highlighted row is about ("board:<id>" / "ramp:<id>", board::model_id /
        // ramps::model_id; empty = none): the slot box shows its offline thumbnail (skate_previews.bin) instead of
        // the skateboard icon, cross-fading when it changes (ini legend_preview, legend_preview_size, _fade)
        char preview[32] = {};
    };
    Card card;
    // 2026-12-09 cardstyle2: skate_on = skate state not off (activating / active); board_out = skate_on or a bail
    // handoff running (the board is the player's: skate card, right of the minimap). Not board_out = wheel mode (the
    // game's item slots are up on LB: only our slot + the start hint). start_left = d-pad left starts / stops
    // (pad_menu_start_dpad=left, default), else d-pad right (the old map).
    bool skate_on = false;
    bool board_out = false;
    bool start_left = true;
    // 2026-12-09 forge: the park editor runs (forge.cpp fills ed): the card is shown without LB.
    // 2026-12-09 forge2: own layout: [preview slot | palette list] at a fixed height (legend_editor_h, the minimap's,
    // the list scrolls with the selection kept visible; category tabs in the bar) + a second card floating to its right
    // with the status line, the face-button legend for the current state and the hint lines.
    bool editor = false;
    struct EdRow {
        char text[48] = {};
        bool cur = false;  // green text (the held piece's model)
        bool dim = false;
    };
    struct Editor {
        bool keyboard=false, sony=false, ground=false, tools=false;
        EdRow items[16]{};
        int nitems = 0, sel = -1;
        char tabs[8][16] = {};
        int ntabs = 0, tab = -1;
        char preview[32] = {};    // "ramp:<id>" of the highlighted item (slot thumbnail)
        char status[48] = {};     // side card title line
        char axis[48] = {};       // side card second line (rotation axis / step / grid); empty = none
        QuickRow faces[4]{};      // glyph 'A' / 'B' / 'X' / 'Y'
        int nfaces = 0;
        char hint[2][48] = {};    // dim lines under the face rows (empty = none)
    };
    Editor ed;
};

// Tick: true when legend_tick needs on_foot_ok / paused this tick (LB held or a flash running).
bool needs_state(uint16_t buttons);

// Tick, every frame: decides the legend, publishes it to the window, drains the thread's log. Returns true when the
// old hint box should be up instead (legend=hint, or the overlay failed), i.e. riding with LB held.
bool legend_tick(const LegendIn& in);

// Plugin unload (no natives): stops and joins the window thread (it destroys its window).
void shutdown();

// ---- 0.8.0 (2026-12-08, PORT.md section 21) ----
// The legend window exists only while shown (created on show, destroyed on hide). A/B: off = no window at all (and
// no hint box fallback); menu (atomic).
void set_window_allowed(bool on);
bool window_allowed();

// Collision debug view: a second click-through window over the game's client area, drawn by the window thread with
// GDI lines. Segment coordinates are camera units: x / (z * tan(vertical fov / 2)) and y likewise (+y up); the thread
// maps them to pixels with the client height (no aspect needed). col = source (0 coarse ground, 1 fine ground,
// 2 walls, 3 wall top strips, 4 rails, 5 baked, 6 dynamic boxes, 7 marker tile; 2026-12-08, PORT.md section 23:
// 8 high-detail baked layer, 9 bake selection / region outline, 10 aim crosshair + hit; 0.8.2 (section 24): 11 custom
// rails, 12 rails editor draft points + spline preview); wide = 3 px (rails).
struct ViewSeg {
    float x0, y0, x1, y1;
    uint8_t col, wide;
};
// 0.8.5 (PORT.md section 27): 13 Low layer, 14 Medium layer, 15 prebake layer, 16 rail clearance volume
// 2026-12-09 debuglegend: 19 static objects (amber), 20 dynamic objects (green), 21 world (light blue)
constexpr int kViewColours = 22;  // 0.8.2: 11 custom rails, 12 rails editor draft; 2026-12-09 automesh: 17 edges
void view_set(bool on);                       // tick: view on / off (off destroys the window)
bool view_available();                        // the window thread runs (legend=overlay, no failure)
void view_publish(std::vector<ViewSeg>& segs);  // tick: hands the segments over under the mutex (swaps)

// ---- 2026-12-09 cardstyle2: card anchors and the "Card position" controls (any thread: atomics; the ini write is
// serialised). Two anchors, client fractions: wheel = our slot's left edge / bottom edge in the game's item-slot row
// (on foot, LB); skate = the card's left edge / bottom edge right of the minimap (board out, LB). legend_x / legend_y
// stay the anchor of the old look (legend_slot=0).
// 2026-12-11 lb-menu: kModeMenu = the skate menu (no slot box, half the screen wide, skate anchor); kModeKeys = the LB-hold
// key list (floating text on the right, no panel). Frame modes only: pos_edit_mode stays kModeWheel / kModeSkate.
enum CardMode : int { kModeLegacy = 0, kModeWheel = 1, kModeSkate = 2, kModeMenu = 3, kModeKeys = 4 };
bool wheel_mode_on();               // legend_slot=1 and legend_wheel_mode=1: on foot only the wheel slot is drawn
int pos_edit_mode();               // kModeWheel / kModeSkate: the anchor the controls move
void pos_set_edit_mode(int mode);
bool pos_coarse();                 // step: fine 1 px / coarse 10 px (at 1080p, 16:9)
void pos_set_coarse(bool on);
void pos_nudge(int dx, int dy);    // steps; +x right, +y down; edits the pos_edit_mode anchor
void pos_reset();                  // the edited anchor back to its built-in default
bool pos_save();                   // writes legend_wheel_x/_y and legend_skate_x/_y to the ini (false: write failed)
void pos_get(int mode, float& x, float& y);
void pos_preview(unsigned ms);     // draw the edited state's card without LB for ms (VISE Menu edits)
float card_h();                    // 2026-12-09 (user): skate card height, px at 1080p (legend_card_h)
void card_h_nudge(float d);        // +taller / -shorter, px at 1080p (live, not saved)
bool card_h_save();                // writes legend_card_h
void pos_format(char* out, size_t n);  // "Wheel slot x 0.1554 y 0.9263" (the edited anchor)

struct WindowStats {
    double thread_us = 0, view_us = 0;  // window thread busy time / view drawing time since the last call
    uint64_t loops = 0, view_draws = 0;
    bool legend_exists = false, view_exists = false, allowed = true, running = false;
};
void window_stats(WindowStats& out);

}  // namespace hud_overlay
