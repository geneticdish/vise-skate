# vise-skate: setup in detail

What you need, what the setup wizard does, what it downloads, and the same setup by hand. For players the short
version is in the [README](../README.md). Building the plugin from source: [building.md](building.md).

Version 0.14.0. Built for and tested only on GTA VI **Xbox Series build 1.0.2.1** run on PC
through a runtime that loads VISE (larp, vodka, ...).

- **Offline, single-player use only.** Nothing here touches online play.
- **No game files in this repository**: no binaries, assets, dumps or data extracted from GTA VI or Skate 3. You must
  own the games. Everything built from game data (the board model, collision, rail and ramp tables, thumbnails) is
  generated **locally by `setup.ps1` from your own copy** into the ignored `generated/` folder, and stays there.
- Unofficial fan project, unaffiliated with Rockstar Games, Take-Two Interactive or Electronic Arts.

## Requirements

| What | Version / where | Used for |
|---|---|---|
| GTA VI game dump | Xbox Series **1.0.2.1** (`game_scarlett_master.exe`, image size 0x0B06D000, timestamp 1794606036) + its `.rpf` archives, your own copy | read (never written) by the generators |
| a runtime + VISE | VISE installed into your runtime (larp, vodka, ...); its folder holding `vise_core.dll` is the install target (tested with upstream 0f79f01, v0.3.2+) | loads the plugin; `vise-vfs` streams the board model |
| VISE checkout | [letilav0/VISE](https://github.com/letilav0/VISE) | SDK headers `sdk/include` (`vise.h`, `vise_game.hpp`) |
| Skate 3 | Skate 3 for Xbox 360 as an ISO (e.g. `Skate3.iso`, a dump of your own disc) or its extracted folder, converted by `setup.ps1 -SkateData` into `SkateDataDir` (`assets\`, `audio\`; a folder converted earlier by SK8V's own setup works too) | the simulation, sounds, trick fonts (without it: layer mode) |
| for `-SkateData` | the pinned donor engine tools and the skate-xma decoder source in `downloads\` (see "What gets downloaded"), a Python with numpy + Pillow (`SkatePython`) | converting Skate 3 |
| vicerpf | RPF9 archive tool (`vicerpf.exe`, built with cargo) | reading the game archives |
| Python | 3.12+ (stdlib only) | only `-PythonGen` / `-PythonWorldData` (the generators run in Rust, `tools/vise-skate-gen`, by default) |
| CMake + MSVC | CMake 3.24+, Visual Studio 2026 Build Tools (x64, C++20) | building the plugin |
| Rust | rustup + cargo; `runtime/rust-toolchain.toml` pins Rust 1.98.1 for the runtime (rustup installs it on first build) | `SkateVRuntime.dll`, the rail census tool |

## Easy setup: double-click `Setup - Player.cmd` (or `Setup - Developer.cmd`)

`Setup - Player.cmd` (players) and `Setup - Developer.cmd` (building from source) open the setup wizard (`setup-gui.ps1`, a window for Windows PowerShell 5.1 or PowerShell 7; nothing to
install). In the release zip the player wizard is `Setup.cmd`.

- **Player setup** (the default): for the release zip, whose `bin\` holds the prebuilt plugin (`vise-skate.asi`,
  `SkateVRuntime.dll`, `xex_image.exe`, `skate-xma.exe`). Pick the GTA VI folder and your Skate 3 ISO (both
  usually found for you; the VISE folder is found while the game runs, or for a runtime with a known folder), check the Downloads page,
  press **Install**. No compilers (the generators are `bin\vise-skate-gen.exe`). Python is only for converting Skate 3: if no Python 3.12+ with numpy + Pillow is found, the official embeddable Python
  (~31 MB, downloaded on the Downloads page) is unpacked into `python\` (`tools/get-python.ps1`). **Advanced** holds the Skate data folder, world data (on), regenerate,
  and stance (Regular/Goofy). In a source checkout without `bin\` the wizard says the binaries
  must be built and offers the developer setup.
- **Developer setup** (`Setup - Developer.cmd`, or the button on the first page): every path of `setup.config.ps1` with a
  live check, the options below (build, generators, Skate data, world data, install), then the same run.
- **Downloads page** (both modes, just before the run): one card per external file your options need, with what it
  is, why, its licence, links to the project and the exact pinned version. **Download** fetches it into `downloads\`
  (progress shown), **Open link** opens it in your browser so you can download it yourself (your antivirus scans it),
  **I have it...** copies the file you picked into `downloads\`. Every file is checked before use (SHA-256, or for a
  GitHub source zip the commit id that `git archive` writes as the zip comment); Start stays blocked until all are
  verified. `setup.ps1` itself never downloads: a missing file fails its step with where to get it, unless you run
  `setup.ps1 -Fetch` (downloads the missing ones it needs, as the Download button does).

### What gets downloaded

Listed in [`downloads.json`](../downloads.json) (the wizard reads it). Bundled = the release zip carries it pre-filled in
`downloads\`, verified, with its licence files and source in `licenses\<id>\`.

| Item | Why | Licence | Mode | Bundled |
|---|---|---|---|---|
| [skate-3-rust-engine](https://github.com/SK8-ENGINE/skate-3-rust-engine) @ [`cb79689`](https://github.com/SK8-ENGINE/skate-3-rust-engine/tree/cb7968930f14dad38457e98720d1a274e469eec2) (source zip) | its `tools/asset_pipeline` converts your Skate 3 disc (Skate 3 data) | asset_pipeline + HUD modules Apache-2.0 by grant; the rest none (run in place only) | Player, Dev | no: most of it has no licence |
| [SK8V](https://github.com/becaring/SK8V) @ [`6a1a6e2`](https://github.com/becaring/SK8V/tree/6a1a6e2e369d1bc11382636400ed2b9d99a58142) (source zip, `rust/skate-xma` used) | builds the `skate-xma` audio decoder (releases ship it prebuilt) | LGPL-2.1-or-later | Dev | no (source; the built `skate-xma.exe` is) |
| [Python 3.13.15 embeddable](https://www.python.org/downloads/release/python-31315/) | runs the generators and the conversion when no Python 3.12+ with numpy + Pillow is found | PSF-2.0 | Player | no |
| [numpy 2.2.6](https://pypi.org/project/numpy/2.2.6/) wheel | the conversion tools (with the portable Python) | BSD-3-Clause + bundled-library notices | Player | no |
| [Pillow 11.3.0](https://pypi.org/project/pillow/11.3.0/) wheel | the conversion tools (with the portable Python) | MIT-CMU (HPND) | Player | no |
| [ViceViewerVI](https://github.com/rpfexplorer/ViceViewerVI) name list @ [`17fe800`](https://github.com/rpfexplorer/ViceViewerVI/tree/17fe80068866f52c231811d343f04b64ed1c5d6b) (`names.txt.gz`) | the archive file names setup's `names` step builds vicerpf's list from (once, into `generated\work\names.txt`) | MIT | Player, Dev | no |
| [vicerpf-core](https://github.com/0x000NULL/vicerpf) @ `582b5ab`, crates.io crates, Rust 1.98.1 (rustup) | the developer build; fetched by cargo / rustup, not staged (shown for information) | MIT / per crate / MIT + Apache-2.0 | Dev | n/a |

The wizard writes `setup.config.ps1` (and reads it next time), runs `setup.ps1` in the background with a progress
bar per step, an overall bar with the time left, the live log (also saved under `build\setup-logs\`), Cancel (stops
the whole process tree) and Retry (reruns from the failed step). `"Setup - Developer.cmd" -Demo` (from a terminal) shows a simulated run that touches
nothing.

The same progress shows in a console: `.\setup.ps1` draws a step list and bars. `-Protocol` prints machine-readable
`##VS` lines instead (what the wizard reads), e.g. `##VS step=gen-zdr state=start title="Board model (.zdr)"`,
`##VS progress step=gen-zdr pct=42 msg="..."`, `##VS step=gen-zdr state=done secs=12`. New switches:
`-Mode Player|Dev` (default: Player when `bin\` holds the prebuilt plugin), `-Stance Regular|Goofy`.

## Setup (manual)

1. Copy `setup.config.example.ps1` to `setup.config.ps1` and set your paths (game dump, vicerpf, Python, CMake, VISE,
   Skate 3 disc and data folder, `VisePath`: your VISE folder, the one holding `vise_core.dll`). Every value can also be given as an environment variable
   `VISE_SKATE_<Name>` (e.g. `VISE_SKATE_GameDir`).
2. Run `.\setup.ps1` in PowerShell from the repository folder. It:
   1. checks every dependency (paths, versions, the game build) and names each missing one;
   2. builds the runtime (`cargo build --release` in `runtime/`) and the offline rail census tool
      (`tools/gen/skate_rail_census`, against `runtime/skatev-runtime`);
   3. runs the generators against your game files, in order, into `generated/`:

      | Step | Generator | Output |
      |---|---|---|
      | a | `gen_skateboard_zdr.py` | `mods/stream/vise_skate/mint_skateboards_dsp_01a.zdr`: the board model |
      | b | `gen_skate_board_models.py` | `data/board_models.json`: the board picker's models |
      | c | `gen_skate_ramp_models.py` | `data/ramp_models.bin`: placeable ramps with their collision |
      | d | `gen_skate_previews.py` | `data/skate_previews.bin`: card thumbnails |
      | e | `gen_skate_park_rails.py` | `data/park_rails.bin`: skate park rails |

      Existing outputs are kept (`-Force` regenerates). The first run takes a few minutes. The `.bin` files are the
      plugin's **runtime data files**: the plugin reads them at startup from `<VISE folder>\plugins\skate\data\` (ini
      `data_dir`); nothing game-derived is compiled into `vise-skate.asi`, so a clean checkout builds without them.
      Missing or invalid files are logged (`[skate] data: ...`) and the plugin degrades: no thumbnails = the
      skateboard icon, no ramp models = the Ramps page says "Ramp models not generated: run Setup", no park rails =
      the park has no extra rails. The generators also write reference headers into `generated/include/` (used by
      the tests and offline tools only). Format: `tools/gen/skate_datafile.py`.
   4. configures and builds the plugin with CMake: `build\Release\vise-skate.asi`.
3. Install with the game closed: `.\install.ps1` (or `.\setup.ps1 -Install`). It copies into your VISE folder
   (`VisePath`; `-VisePath <dir>` for one run, `-WhatIf` to list source -> target only):
   `plugins\vise-skate.asi`, `plugins\skate\SkateVRuntime.dll`, `plugins\skate\data\*.bin` (the runtime data files),
   `mods\stream\vise_skate\*.zdr` and, after `-WorldData`, the world data. Your installed `plugins\vise-skate.ini` is
   kept: only `data_root` / `audio_cache` (from `SkateDataDir`) and the stance bit are set in it (a first install
   copies the repo's). So new keys and changed defaults don't reach it: `.\install.ps1 -All` (or deleting
   `plugins\vise-skate.ini`) takes the repo's ini again, with those three set; the old one goes to the backup and the
   changed keys are listed. The script never closes or starts the game: while it runs, only a lone changed
   `vise-skate.asi` is copied (VISE hot-reloads it); anything else is refused until you close the game. Replaced files
   are backed up first.

**World collision: `.\setup.ps1 -WorldData` (recommended).** The world cache (`worldcache` tiles: the map's own
static collision, decoded offline from the game's `.zbn` bounds into 64 m tiles) is the world collision source: the
plugin streams the tiles near the player as exact triangles. `-WorldData` builds it, plus map-wide grind rails and
vehicle / prop collision templates, into `generated/world/` (about 5-10 minutes with the Rust generators, about 2 GB); `install.ps1` then installs
them (the templates step also writes `bridges.tsv`, the placements of the bridge pieces the plugin's bridge sites need; a
setup from before 0.14.0 reruns that step once for it). Without it the plugin falls back to live sampling (heightfield, wall rays) around the player. (The older
skate-park prebake cells are retired: they overrode the world cache; `bake_prebake=0` in the ini.)

**Skate 3 data: `.\setup.ps1 -SkateData`.** Converts Skate 3 for Xbox 360, dumped from your own disc (`SkateDisc`: the ISO, e.g. `Skate3.iso`, or its
extracted folder) into `SkateDataDir` (`assets\`: physics, skater, HUD; `audio\`: sample cache and tuning), with
`tools/skate3/prepare-skate.py` (the Skate half of SK8V's `prepare.py`, no GTA V needed): disc, convert, audio,
audio-tuning, each resumable. It unpacks the donor engine's conversion tools
([SK8-ENGINE/skate-3-rust-engine](https://github.com/SK8-ENGINE/skate-3-rust-engine) at the pinned `cb79689`; run in
place, not copied) and builds the `skate-xma` audio decoder from SK8V's source (LGPL-2.1+, not vendored) into
`generated\work`, from the verified source zips in `downloads\` (see "What gets downloaded"), unless `SkateDonorDir` /
`SkateXma` point at copies you have. Needs a Python with numpy and Pillow (`SkatePython`); git is not needed. A few minutes and about 1.5 GB. If you already converted Skate 3 with SK8V, just set
`SkateDataDir` to that folder.

Other switches: `-CheckOnly` (dependency check only), `-SkipGenerate`, `-SkipBuild`, `-Config <file>`.

The generators themselves (`vise-skate-gen`) and building by hand: [building.md](building.md).
