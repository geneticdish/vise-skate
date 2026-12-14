# vise-skate: settings and logs

Settings are in `vise-skate.ini` in `<VISE folder>\plugins\` (the VISE folder: your runtime's folder holding
`vise_core.dll`). Every key is documented in the file itself; the plugin reads it at game start, so restart the game
after a change. A reinstall keeps your edits: to get a newer version's keys and defaults, delete it (or run
`install.ps1 -All`, which backs up the old one and lists the changed keys) and install again. The keys most players change are listed in
[CONTROLS.md](../CONTROLS.md#settings-vise-skateini).

In game: hold LB for the key list, LB + D-pad right for the skate menu (VISE Menu > Skate is a small fallback).

## Collision switches

`body_coll_skating=cars` (default) lets the skater's body hit only cars while riding (fixes catching in bowls and
floor clipping at speed) and `body_coll_walking=1` the map on foot and in bails. The card's Debug page has one row
each for Skater body, GTA ped and Board deck: A draws its collision shapes, X switches its skating collision (body:
Off / Cars / On), B its walking collision.

Where the collision comes from (world cache, live sampling, cars and people): [port-overview.md](port-overview.md);
building the world data: [setup.md](setup.md#setup-manual).

## Logs

`<VISE folder>\vise.log` (lines `[skate]`) and `<VISE folder>\plugins\skate\skatev-runtime.log`. Live numbers (one
record a second) go to `<VISE folder>\plugins\skate\skate-stats.jsonl`, read by `tools/debug-view`. The setup log is
under `build\setup-logs\`.

## Ride tuning and prop scans

Build and install the plugin and runtime together for ride tuning. In Skate settings, adjust gravity
from 0.1× to 2×, flip speed from 0.5× to 3× and grind assist from 1× to 3×. Gravity affects the
skater only. Unlimited airtime keeps ground penetration recovery active. Disable it to restore
the 30-second air limit.

The INI setting `bnd_scan_ms` limits object scanning to a time budget in milliseconds
(default 12, range 0–100). Zero disables the budget. A partial scan keeps previously tracked
objects until a complete scan can confirm a miss.
