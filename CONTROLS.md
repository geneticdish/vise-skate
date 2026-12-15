# vise-skate controls

How to ride, find your way around and build with vise-skate (Skate 3 skating in GTA VI). Everything here works with a
controller. Button names are the ones printed on an Xbox pad: **LB / RB** (bumpers), **LT / RT** (triggers),
**A B X Y**, **D-pad**, **L3 / R3** (click a stick), **Back** (the View button). Skating itself has no keyboard
controls; keyboard keys are listed only where they exist.

Almost everything starts from **LB**. Hold it while the board is out and the buttons you can use are listed at the bottom right of the screen.

## Contents

- [Cheat sheet](#cheat-sheet)
- [Your first ride (1 minute)](#your-first-ride-1-minute)
- [The LB key list](#the-lb-key-list)
- [The skate menu](#the-skate-menu)
- [Riding](#riding)
- [I want to...](#i-want-to)
  - [get somewhere fast](#get-somewhere-fast)
  - [change how forgiving falls are](#change-how-forgiving-falls-are)
  - [use a gun while skating](#use-a-gun-while-skating)
  - [go faster or jump higher](#go-faster-or-jump-higher)
  - [change the camera or my stance](#change-the-camera-or-my-stance)
  - [pick a different board](#pick-a-different-board)
  - [build a skate park](#build-a-skate-park)
  - [label things in the world (and add them to the park editor)](#label-things-in-the-world-and-add-them-to-the-park-editor)
- [VISE Menu pages](#vise-menu-pages)
- [Traps and fixes](#traps-and-fixes)
- [Settings (vise-skate.ini)](#settings-vise-skateini)

## Cheat sheet

| Press | Does |
|---|---|
| **LB** + **D-pad left** | Start skating / stop skating |
| **Y** | Get on / off the board |
| **A** (or **X**) | Push |
| **Right stick** flick | Ollie and flip tricks (Skate 3's flick-it) |
| **LT / RT** in the air | Grab |
| **B** | Brake |
| Hold **LB** | Show the key list |
| **LB** + **D-pad right** | Open the skate menu while skating, or back to the key list from it (boards, teleports, settings, park editor, debug) |
| **LB** + **A** / **LB** + **X** | Speed / jump boost |
| **LB** + **B** | Aim gun: gun mode on / off |

## Your first ride (1 minute)

1. Stand somewhere flat, on foot, out of a car.
2. Hold **LB** and press **D-pad left**. You now stand with the board in your hand.
3. Press **Y** to step on the board.
4. Press **A** to push. Push a few times to pick up speed. Steer with the **left stick**.
5. Pull the **right stick** down, then flick it up: an ollie.
6. Press **B** to slow down.
7. To finish, hold **LB** and press **D-pad left** again. The board is put away.

## The LB key list

With the board out (skating, or standing with the board in hand), hold **LB** and the buttons you can use are listed as plain text at the bottom right of the screen (no card, no
background; description on the left, the button icon on the right); let go to hide it. It is the same list on foot and while riding. A line is **white** when it works right
now and **grey** when it doesn't (for example **Speed** and **Jump** are grey on foot, **Aim gun** is white only while
gun mode is on, **Start / stop skating** is white while you skate).

| Press (while holding LB) | Does |
|---|---|
| **A** | Speed boost (riding) |
| **X** | Jump boost (riding) |
| **B** | Aim gun: gun mode on / off (riding) |
| **L3** | Camera high / low (riding) |
| **R3** | Stance regular / goofy (riding) |
| **D-pad up** (tap) | Go to the marker (riding) |
| **D-pad down** | Place a marker (riding) |
| **D-pad left** | Start or stop skating |
| **D-pad right** | Open the skate menu (below) |

Without the board out (before you start skating, or after you put it away), LB shows the game's usual weapon wheel with only a small skate slot, as before.

The list needs the game in **borderless or windowed** mode. In exclusive fullscreen it is invisible.

## The skate menu

**LB** + **D-pad right** opens the skate menu. Release **LB** to keep browsing. Press **B** at the top level to close the menu.
It is a list about half the screen wide, to the right of the minimap.

| Press | Does |
|---|---|
| **D-pad up / down** | Move through the list (hold to scroll) |
| **A** | Open / choose / toggle the highlighted row |
| **B** | Back one list. On the first list: leave the menu (LB shows the key list again) |
| **LB** + **D-pad right** (while skating) | From any list: back to the key list and forget the place. From the key list: open the menu again |

Without the board, LB keeps the game's weapon wheel.

While the menu is open your D-pad and face buttons go to the menu, not to the skater. On foot, the game's own
controls pause while it is open. It also closes when you pause. The menu opened from VISE Menu (no LB held) stays open until **B**.

| List | What it is for | Buttons |
|---|---|---|
| **Board** | Pick the board model | **A** opens a group (Boards, Jokes, Weapons), **A** picks a board (saved for next time) |
| **Teleport** | Jump to saved spots | **A**: go there. **X**: save where you stand. **Y**: delete a saved spot (built-in spots can't be deleted) |
| **Settings** | Fall mode, **Speed boost** / **Jump boost** strength, Skate 3 sounds, world collision, hit reactions, hide hat / props, **Card position** (move the menu, save to the ini) | **A** toggles. On a boost row **D-pad left / right** changes it (speed 1 m/s, jump 5 m/s a step, up to 30 / 40), at once and saved to the ini |
| **Park editor (free camera)** | Opens the park editor (ramps are in its palette) | See [build a skate park](#build-a-skate-park) |
| **Debug** | Collision checks, logs, the world label camera and the rails editor | See below |

**Debug** has: three collision rows (Skater body, GTA ped, Board deck: **A** shows it, **X** / **B** / **Y** change
whether it collides while skating / walking / falling; on these three rows **B** does not go back), "Show Skate
collision" and layer checkboxes (world, static objects, dynamic objects, rails, cars and NPCs), "Mark aimed" (aim at
an object; **A** = solid, right shape, **X** = solid, wrong shape, **Y** = not solid; the verdict is saved as a note
and A/X make that model solid), "Show directions", "World cache: exact map collision",
**Free camera (World Labels)** (starts / stops the world label camera; needs the `world_labels.luau` script, see
[label things](#label-things-in-the-world-and-add-them-to-the-park-editor)), **Rails editor** (add your own rails, hide
park rails; **A** runs the row), and two more lists:
**A/B switches** (legend window, wall rays, fine ground probes, rails, rail prop scan, cars / peds bodies, ped body
shapes, skating pose, use baked cells) and **Logs and tools** (perf profile, runtime verbose log, log panel, status,
world stats, character report, rail logs, test board). You can ignore all of these for normal riding.

In exclusive fullscreen the menu can't draw; **LB** + **D-pad right** then opens the game's own small list menu instead
(Board, Teleport: skate park, Ramps, Mark aimed object, Start skating). It closes when you let go of **LB** (no remembered place there).

## Riding

Riding uses Skate 3's own controls; vise-skate passes your pad straight to Skate 3.

| Press | Does |
|---|---|
| **A** | Push (right foot) |
| **X** | Push (left foot) |
| **Left stick** | Steer and turn. Push it all the way to the side to powerslide |
| **Right stick** | Flick-it tricks (pull down, flick up = ollie), manuals, board adjust in the air |
| **LT / RT** | Crouch; in the air, grab the board |
| **RB** | Grab the world (coping, hand plants) |
| **B** | Brake. In the air: bail out of a trick |
| **Y** | Step off / back on the board |
| **D-pad** (without LB) | Skate 3 gestures (one per direction) |
| Hold **L3 + R3 + LT + RT** | Bail on purpose |
| **A** or **X** after a fall | Get back up |
| Off the board: **LT** / **RT** | Drop / throw the board |

If you fall through the map, vise-skate puts you back at the last safe spot you rode and restarts skating by itself.

## I want to...

### get somewhere fast

| Do this | Result |
|---|---|
| Skate menu > **Teleport**, highlight a spot, **A** | Teleport there. "Skate park" is always first |
| Skate menu > **Teleport**, **X** | Save where you stand ("Saved 1", "Saved 2", ...) |
| Skate menu > **Teleport**, highlight a saved spot, **Y** | Delete it |
| **LB** + **D-pad down** while riding | Place a marker (refused if you are in the air or the ground isn't flat enough) |
| **LB** + tap **D-pad up** | Go back to the marker |

Saved spots live in `teleports_user.txt` in the plugin's `skate` folder.

### change how forgiving falls are

Three fall modes, switched live:

| Mode | Falls |
|---|---|
| **normal** | Like Skate 3 |
| **forgiving** | No falls from: board twisted off your feet, bad landing angle, hard landing, landing a grind too fast, losing balance at low speed, leaning into a wall |
| **off** | None of Skate 3's fall reasons knock you down (a fall the engine forces can still happen) |

Switch with the skate menu > **Settings**, first row **Fall mode**, press **A**. The mode you start with is set in
the ini (`wipeouts`).

### use a gun while skating

1. On foot, before you start skating, equip a gun.
2. Start skating.
3. **LB** + **B**: gun mode on (the key list shows "Aim gun: On").
4. Hold **LT** to aim (the game's camera and crosshair take over; the right stick aims, so no tricks while aiming).
5. Pull **RT** to fire. An empty clip reloads by itself; **B** while holding LT reloads early.
6. **LB** + **B** again: gun mode off.

Aiming while standing with the board in hand drops the board.

### go faster or jump higher

While riding, on the board, with wheels on the ground:

| Press | Does |
|---|---|
| **LB** + **A** | Speed boost (adds speed in the direction you're rolling) |
| **LB** + **X** | Jump boost (pops you upward) |

Both work on the ground, in the air and on a rail: in the air the jump boost adds height and the speed boost adds
speed the way you're going; on a rail the speed boost speeds the grind up along the rail and the jump boost pops you
off it upward. They're refused off the board or while bailing; the key list says why.

### change the camera or my stance

| Press | Does |
|---|---|
| **LB** + **L3** | Camera high / low |
| **LB** + **R3** | Stance regular / goofy |

Both reset to the ini values the next time the game starts.

### pick a different board

Skate menu > **Board**: **A** opens a group (Boards, Jokes, Weapons), **A** on a board picks it. It is applied at
once and remembered.

### review a ride

Press **View** (PlayStation **Create / Share**) or **F6** while riding to review up to 30 seconds.
Use **LT / RT** to scrub backward or forward, release to pause, and tap **LB / RB** to step frames.
Playback supports 1×, 0.5× and 0.25× with matching Skate audio. The world stops while the replay plays: people,
props and the clock stand still, and the cars that were around you replay how they drove. Your clothes and hair move
as they did on the ride. When you leave, everything carries on where it was. People and props don't replay; they
wait where they were when you started the replay. Your own car is left alone: it neither stops nor replays. If you
start the replay while you skitch, the world keeps running.

Choose the recorded camera, free camera, tripod or keyframed path. Press **R3** or **Tab** for
keyframe editing and use the D-pad prompts to manage up to 32 keys. Finish editing before
ending the ride. Clips and camera keys are temporary.

### build a skate park

Use **R3 + X** or **F** to toggle ground snapping and **R3 + Y** or **M** to place a session
marker at the camera target. A saved layout keeps the scale of each ramp. While riding,
use **LB + D-pad up** or **F5** to return to the marker. **RB + R3** toggles free flight.
Resuming from flight or returning to an editor marker resets momentum and clears replay history.


The park editor is a free camera with a palette (ramps, rails, ledges, bowls, park pieces and more).

If the palette has no ramps, run Setup again ("Ramp models not generated").

**Park editor.** Open it from the skate menu (**Park editor (free camera)**). If you were
skating, skating stops first and starts again when you leave. You are frozen and can't
be hurt while editing. The card at the bottom always shows the buttons for what you're doing.

Flying and choosing:

| Press | Does |
|---|---|
| **Left stick** | Fly |
| **Right stick** | Look |
| **RT / LT** | Up / down |
| Hold **L3** | Fly faster |
| **D-pad left / right** | Palette category |
| **D-pad up / down** | Palette item |
| **R3** | Grid: off / 0.25 / 0.5 / 1 m |
| **Back** | Editor menu (see below) |
| Hold **B** | Leave the editor |

Nothing held:

| Press | Does |
|---|---|
| **A** | Spawn the selected piece where you aim (you then hold it) |
| **X** | Grab the piece you aim at |
| **Y** | Delete the piece you aim at |
| **LB / RB** | Turn the aimed piece by one step (15 degrees by default) |

Holding a piece (it follows your aim):

| Press | Does |
|---|---|
| **Left stick** | Nudge it |
| **RT / LT** | Lift / lower it |
| **LB / RB** | Turn it by one step |
| **L3** | Switch which way LB / RB turn: yaw, pitch, roll |
| **X** | Let go (place it) |
| **A** | Place a copy and keep holding |
| **B** | Put it back where you picked it up |
| **Y** | Delete it |

Editor menu (**Back**; **D-pad up / down** to pick, **A** to use, **B** to close): Snap to ground, Grid, Rotate
step (5 / 15 / 45 / 90 degrees), Layout slot (1-4), Save layout to slot, Load layout slot, Clear all pieces (press A
twice), Exit editor.

Your pieces are saved automatically and come back next time. The 4 layout slots are separate saved parks you can
switch between.

### label things in the world (and add them to the park editor)

The world label editor is a separate free-camera tool (a VISE Luau script, `tools/luau/world_labels.luau`). Copy it
into `<VISE folder>\scripts\` by hand (the folder holding `vise_core.dll`); Setup doesn't install it. Labels are notes only: they don't change
collision or skating. One use is to add real objects from the city (benches, barriers, ...) to the park editor's
palette. *(Park picks: not yet tested in game.)*

| Press | Does |
|---|---|
| **F8**, or **RB** + **D-pad up** | Free camera on / off |
| **Left stick** / **Right stick** | Fly / look |
| **RT / LT** | Up / down |
| Hold **L3** | Fly faster |
| **A** | Label what you aim at (opens the label menu) |
| Hold **B** | Leave |

It is also in the skate menu: **LB** + **D-pad right** > **Debug** > **Free camera (World Labels)** (vise-skate presses the script's F8
for you). The script no longer adds a Mods page (F10 / LB + RB) or a VISE Menu entry.

The label menu (**A**):

| Row | Does |
|---|---|
| **Type** | What it is: Static map, Entity (object), Mover, Fixed prop, Rail / grind edge, Floor / deck, Wall, Ignore, Other |
| **Descriptor** | **D-pad left / right** through presets: deck, rail, ledge, fence, barrier, bridge, ramp, stairs, curb, bench, pole, sign |
| **Type Descriptor...** | Type your own on the on-screen keyboard |
| **Park editor** | Add this object to a park editor section (No, Ramps, Rails, Ledges & blocks, Bowls / pipes, Park pieces, Misc). Greyed out for map geometry and things that aren't objects |
| **Save Label** / **Delete Label** | Save, or delete an existing label |

To put your park picks into the palette, close the game and run this in the vise-skate folder:

```
.\setup.ps1 -From gen-ramps -Force -Install
```

Then start the game. Each section holds at most 12 pieces (64 in all); **Ledges & blocks** already has 11, so only one
more pick fits there. Picks that don't fit are skipped with a "section is full" message.

## VISE Menu pages

Open VISE Menu with **F4** or **Insert**, or **RB** + **D-pad left** on the pad (VISE's default; changeable in VISE
Menu settings). D-pad moves, **A** picks, **B** goes back. vise-skate adds one small page, **Skate**, as a fallback;
everything else is in the [skate menu](#the-skate-menu):

| Row | Does |
|---|---|
| Start skating / Stop skating | Same as **LB** + **D-pad left** |
| Open skate menu | Same as **LB** + **D-pad right** (close VISE Menu to use it) |
| Status (logged) | Writes the status to the log |

## Traps and fixes

| Problem | Fix |
|---|---|
| Stuck frozen, or walking through things, after you stop skating | Start skating and stop again (**LB** + **D-pad left** twice) |
| The phone won't open | It is blocked while **LB** is held, while the key list is up, and for 2 seconds after you stop skating. Let go of LB and of **D-pad up**, wait, try again |
| Can't find the Boards / Teleport lists | They are in the skate menu: **LB** + **D-pad right** |
| The LB key list or the skate menu doesn't show | Switch the game to borderless or windowed (exclusive fullscreen hides them) |
| LB + D-pad left does nothing | Get out of the car, finish the cutscene, or wait until you can move freely |
| Pressing A/X/B with LB held doesn't push/brake | With LB held, face buttons are boosts and gun mode. Let go of LB |
| Gun mode: LT does nothing | Equip a gun on foot before you start skating |
| Boost refused | Be on the board, not bailing |
| Park editor won't open | Get out of the car / cutscene; if you were skating, it waits for skating to stop |
| Park pick missing from the palette | Run the `setup.ps1 -From gen-ramps` step above and restart the game; check that its section wasn't full |
| Changed `vise-skate.ini`, nothing happened | The plugin reads it at game start: restart the game. Luau scripts (like the label editor) reload by themselves |

## Settings (vise-skate.ini)

`vise-skate.ini` sits in `<VISE folder>\plugins\` (the folder holding `vise_core.dll`). Changes take effect the next time the game starts. Reinstalling keeps
your edits; to get a newer version's keys and defaults, delete it (or run `install.ps1 -All`) and install again. The ones
worth changing:

| Key | Default | What it does |
|---|---|---|
| `wipeouts` | `forgiving` | Fall mode at start: `normal`, `forgiving` or `off` |
| `wipeouts_forgiving` | `3,5,6,8,11,19` | Which fall reasons `forgiving` ignores |
| `lifecycle` | `1` | `1`: start on foot with the board in hand (press Y). `0`: start on the board |
| `camera_type` | `high` | Start camera: `high` or `low` |
| `presentation_flags` | `1` | Add `8` (so `9`) to start in goofy stance |
| `camera` | `1` | `0` uses GTA's camera instead of Skate 3's |
| `board_model` | `skateboard` | Start board (the Boards page choice overrides it) |
| `board_on_stop` | `ground` | When skating ends by itself, leave the board on the ground or `delete` it |
| `pad_menu_start_dpad` | `left` | `right` swaps the start/stop and next-page D-pad directions |
| `audio`, `audio_volume` | `1`, `1.0` | Skate 3 sounds on / off, volume |
| `react_peds`, `react_cars`, `react_rumble` | `1` | Hit reactions for people, cars, controller rumble |
| `boost_speed_mps`, `boost_jump_mps` | `6`, `25` | Strength of the speed and jump boosts (also skate menu > Settings) |
| `boost_speed_cooldown_ms`, `boost_jump_cooldown_ms` | `0` | Wait between boosts |
| `gun_damage`, `gun_interval_ms`, `gun_reload_ms` | `40`, `160`, `1500` | Gun mode damage, time between shots, reload time |
| `gun_drop_board` | `1` | Aiming while standing drops the board |
| `tricks` | `on` | Skate 3 trick names on screen |
| `gesture_up` / `_down` / `_left` / `_right` | `23` / `7` / `24` / `22` | Which Skate 3 gesture each D-pad direction plays (37 or more = off) |
| `deck_coll_skating` | `0` | Board deck collision while skating |
| `live_static_bounds` | `on` | Use the game's own loaded map collision (experimental) |
| `live_prop_shapes` | `on` | Read prop and moving-object collision from the game (drawbridges, gates, broken objects) |
| `bnd_props_all` | `cover` | Solid street objects near you (poles, signs, benches, tables, trees off) block the board: `off`, `cover` or `all` |
| `wcache` | `1` | Use the world-cache tiles together with the game's live map collision |
| `ramps`, `forge` | `1` | Ramp models in the park editor, and the park editor, on / off |
| `forge_invert_y` | `0` | Invert look up/down in the park editor |
| `legend` | `overlay` | The LB key list and skate menu; `hint` uses the game's hint box, `off` hides it |
| `fall_guard` | `1` | Put you back on a safe spot if you fall through the map |
