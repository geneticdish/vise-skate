//! vise-skate-gen: vise-skate's world-data generators in Rust (2026-12-09). Reads the user's own GTA VI 1.0.2.1 game
//! dump in memory (vicerpf-core: no extraction to disk) and writes the files the plugin reads, byte-identical to the
//! Python generators in tools/gen (which stay as the reference: setup.ps1 -PythonWorldData).
//!
//!   vise-skate-gen world-cache [options]      world collision tiles (gen_skate_world_cache.py)
//!   vise-skate-gen placement-index            prop placement index: placements.sqlite + names.tsv under
//!                                             generated/work/extracted/_analysis/objrails (gen_skate_object_rails.py index)
//!   vise-skate-gen map-rails [--out DIR] [--only S] [--only-meta S] [--no-props]
//!                                             map grind rails, SKRL cells (gen_skate_map_rails.py; same options)
//!   vise-skate-gen entity-bounds [--out DIR] [--vehicles] [--force]
//!                                             car / prop collision templates: <key64>.svwc + .rails, index.tsv,
//!                                             names.tsv, bridges.tsv (the bridge sites, from placement-index's
//!                                             placements.sqlite; the rest as gen_skate_entity_bounds.py; default --out: <VISE folder>\
//!                                             plugins\skate\cache\bounds with VISE_SKATE_BIN, else generated/world/bounds)
//!   vise-skate-gen board-zdr                  the board model generated/mods/stream/vise_skate/mint_skateboards_dsp_01a.zdr
//!                                             (gen_skateboard_zdr.py)
//!   vise-skate-gen board-models               the board picker catalogue generated/data/board_models.json
//!                                             (gen_skate_board_models.py)
//!   vise-skate-gen compare-tiles <a> <b>      two world-cache output folders: headers + decompressed payloads
//!   vise-skate-gen ramp-models                generated/data/ramp_models.bin + .json (gen_skate_ramp_models.py); adds
//!                                             the world-label park picks (VISE_SKATE_BIN\scripts\.data\world_labels.json)
//!   vise-skate-gen previews                   generated/data/skate_previews.bin (gen_skate_previews.py; needs
//!                                             board_models.json + ramp_models.json, vicerpf.exe for the glTF)
//!   vise-skate-gen park-rails                 generated/data/park_rails.bin + park_assets.json
//!                                             (gen_skate_park_rails.py; needs vicerpf.exe + skate_rail_census.exe)
//!   (these three: VISE_SKATE_VICERPF = vicerpf.exe, default on PATH; VISE_SKATE_CENSUS = the census tool, default
//!   generated/work/skate_rail_census/target/release; no reference headers in generated/include: the Python writes them)
//!
//! Common options / environment (as setup.ps1 sets them for the Python generators):
//!   --game DIR      VISE_SKATE_GAME: the game dump (game_scarlett_master.exe + .rpf archives)
//!   --names FILE    vicerpf's names list (default: VICERPF_NAMES, else %LOCALAPPDATA%\vicerpf\names.txt)
//!   --generated DIR VISE_SKATE_GENERATED (default: <repo>/generated): default --out / --work below it
//!   --jobs N        worker threads (default: logical cores - 1)
//!   VISE_SKATE_PROGRESS set: '##VS progress pct=.. msg=".."' lines for setup.ps1 (tools/setup-ui.ps1)
//!
//! world-cache options: --out DIR (default generated/data/worldcache), --work DIR (generated/work/vise-skate-gen),
//!   --only a,b (container substrings), --region X0 Y0 X1 Y1 (metres), --no-simplify, --compress lzms|xpress|none,
//!   --zcut M (default -5), --no-props, --placements FILE, --prop-names FILE (default: the prop placement index under
//!   generated/work/extracted/_analysis/objrails), --tiles-only (reuse the parts of the last run with --keep-parts),
//!   --keep-parts, --compare-parts DIR (the Python generator's parts folder: every block must be byte-identical),
//!   --cells cx_cy,... (only these tiles).

mod boards;
mod bounds;
mod compress;
mod datafile;
mod game;
mod glb;
mod maprails;
mod parkrails;
mod placement;
mod previews;
mod pyjson;
mod pymath;
mod ramps;
mod simplify;
mod worldcache;
mod zbn;
mod zdr;

use anyhow::{bail, Context, Result};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

pub const IMAGE_SIZE: u32 = 0x0B06_D000;
pub const TIMESTAMP: u32 = 1_794_606_036;

/// Lines to stdout and a log file.
pub struct Log {
    path: PathBuf,
    f: Mutex<std::fs::File>,
}
impl Log {
    pub fn new(path: &Path) -> Result<Log> {
        if let Some(d) = path.parent() {
            std::fs::create_dir_all(d)?;
        }
        Ok(Log { path: path.to_path_buf(), f: Mutex::new(std::fs::File::create(path).with_context(|| format!("creating {}", path.display()))?) })
    }
    pub fn line(&self, s: &str) {
        println!("{s}");
        let _ = writeln!(self.f.lock().unwrap(), "{s}");
    }
    pub fn path(&self) -> &Path {
        &self.path
    }
}

/// '##VS progress' lines (only with VISE_SKATE_PROGRESS), throttled like skate_paths.progress.
pub struct Progress {
    on: bool,
    last: Mutex<(std::time::Instant, f64)>,
}
impl Progress {
    pub fn new() -> Progress {
        Progress { on: std::env::var_os("VISE_SKATE_PROGRESS").is_some_and(|v| !v.is_empty()), last: Mutex::new((std::time::Instant::now(), -100.0)) }
    }
    pub fn report(&self, pct: f64, msg: &str) {
        if self.on {
            let mut l = self.last.lock().unwrap();
            *l = (std::time::Instant::now(), pct);
            println!("##VS progress pct={pct:.1} msg=\"{}\"", msg.replace('"', "'").replace('\n', " "));
        }
    }
    pub fn report_n(&self, done: usize, total: usize, lo: f64, hi: f64, msg: &str) {
        if !self.on || total == 0 {
            return;
        }
        let pct = lo + (hi - lo) * (done as f64 / total as f64).min(1.0);
        let mut l = self.last.lock().unwrap();
        if done < total && l.0.elapsed().as_secs_f64() < 0.25 && pct - l.1 < 1.0 {
            return;
        }
        *l = (std::time::Instant::now(), pct);
        println!("##VS progress pct={pct:.1} msg=\"{}\"", msg.replace('"', "'").replace('\n', " "));
    }
}

struct Args {
    v: Vec<String>,
}
impl Args {
    fn flag(&mut self, name: &str) -> bool {
        if let Some(i) = self.v.iter().position(|a| a == name) {
            self.v.remove(i);
            return true;
        }
        false
    }
    fn val(&mut self, name: &str) -> Result<Option<String>> {
        if let Some(i) = self.v.iter().position(|a| a == name) {
            if i + 1 >= self.v.len() {
                bail!("{name} needs a value");
            }
            let s = self.v.remove(i + 1);
            self.v.remove(i);
            return Ok(Some(s));
        }
        Ok(None)
    }
    fn vals(&mut self, name: &str, n: usize) -> Result<Option<Vec<String>>> {
        if let Some(i) = self.v.iter().position(|a| a == name) {
            if i + n >= self.v.len() {
                bail!("{name} needs {n} values");
            }
            let out: Vec<String> = self.v.drain(i + 1..i + 1 + n).collect();
            self.v.remove(i);
            return Ok(Some(out));
        }
        Ok(None)
    }
    fn done(&self) -> Result<()> {
        if !self.v.is_empty() {
            bail!("unknown arguments: {}", self.v.join(" "));
        }
        Ok(())
    }
}

fn env_path(name: &str) -> Option<PathBuf> {
    std::env::var_os(name).filter(|v| !v.is_empty()).map(PathBuf::from)
}

/// Your VISE folder (the folder holding vise_core.dll): VISE_SKATE_BIN (setup.ps1 sets it from VisePath); None if unset.
fn vise_bin() -> Option<PathBuf> {
    env_path("VISE_SKATE_BIN")
}

/// <repo>/generated: the exe sits in tools/vise-skate-gen/target/release (dev) or bin\ (release); else the cwd.
fn default_generated() -> PathBuf {
    if let Some(p) = env_path("VISE_SKATE_GENERATED") {
        return p;
    }
    if let Ok(exe) = std::env::current_exe() {
        for a in exe.ancestors() {
            if a.join("setup.ps1").is_file() && a.join("tools").is_dir() {
                return a.join("generated");
            }
        }
    }
    PathBuf::from("generated")
}

fn main() {
    if let Err(e) = real_main() {
        eprintln!("vise-skate-gen: {e:#}");
        std::process::exit(1);
    }
}

fn real_main() -> Result<()> {
    let mut all: Vec<String> = std::env::args().skip(1).collect();
    if all.is_empty() || all[0] == "-h" || all[0] == "--help" {
        println!("{}", include_str!("main.rs").lines().take_while(|l| l.starts_with("//!")).map(|l| l.trim_start_matches("//!").strip_prefix(' ').unwrap_or("")).collect::<Vec<_>>().join("\n"));
        return Ok(());
    }
    let cmd = all.remove(0);
    let mut a = Args { v: all };
    let gen = a.val("--generated")?.map(PathBuf::from).unwrap_or_else(default_generated);
    let jobs: usize = match a.val("--jobs")? {
        Some(j) => j.parse()?,
        None => std::thread::available_parallelism().map_or(4, |n| n.get()).saturating_sub(1).max(1),
    };
    rayon::ThreadPoolBuilder::new().num_threads(jobs).build_global()?;
    let game_dir = a.val("--game")?.map(PathBuf::from).or_else(|| env_path("VISE_SKATE_GAME"));
    let names = a.val("--names")?.map(PathBuf::from);
    let prog = Progress::new();
    match cmd.as_str() {
        "world-cache" => {
            let work = a.val("--work")?.map(PathBuf::from).unwrap_or_else(|| gen.join("work").join("vise-skate-gen"));
            let objrails = gen.join("work").join("extracted").join("_analysis").join("objrails");
            let region = a.vals("--region", 4)?.map(|v| -> Result<[i64; 4]> {
                let f: Vec<f64> = v.iter().map(|s| s.parse::<f64>()).collect::<Result<_, _>>()?;
                let c = |x: f64| (x / 64.0).floor() as i64;
                Ok([c(f[0].min(f[2])), c(f[1].min(f[3])), c(f[0].max(f[2])), c(f[1].max(f[3]))])
            });
            let region = match region {
                Some(r) => Some(r?),
                None => None,
            };
            let cells = match a.val("--cells")? {
                Some(s) => Some(
                    s.split(',')
                        .filter(|x| !x.is_empty())
                        .map(|c| -> Result<(i64, i64)> {
                            let (x, y) = c.rsplit_once('_').context("--cells cx_cy,...")?;
                            Ok((x.parse()?, y.parse()?))
                        })
                        .collect::<Result<Vec<_>>>()?,
                ),
                None => None,
            };
            let opts = worldcache::Opts {
                out: a.val("--out")?.map(PathBuf::from).unwrap_or_else(|| gen.join("data").join("worldcache")),
                work: work.clone(),
                only: a.val("--only")?.map(|s| s.split(',').filter(|x| !x.is_empty()).map(String::from).collect()).unwrap_or_default(),
                region,
                simplify: !a.flag("--no-simplify"),
                compress: match a.val("--compress")?.as_deref() {
                    None | Some("lzms") => compress::LZMS,
                    Some("xpress") => compress::XPRESS_HUFF,
                    Some("none") => compress::NONE,
                    Some(x) => bail!("--compress lzms|xpress|none, not {x}"),
                },
                zcut: Some(a.val("--zcut")?.map(|s| s.parse::<f64>()).transpose()?.unwrap_or(-5.0)),
                props: !a.flag("--no-props"),
                placements: a.val("--placements")?.map(PathBuf::from).unwrap_or_else(|| objrails.join("placements.sqlite")),
                prop_names: a.val("--prop-names")?.map(PathBuf::from).unwrap_or_else(|| objrails.join("names.tsv")),
                tiles_only: a.flag("--tiles-only"),
                keep_parts: a.flag("--keep-parts"),
                compare_parts: a.val("--compare-parts")?.map(PathBuf::from),
                compare_props: a.val("--compare-props")?.map(PathBuf::from),
                python_parts: a.val("--python-parts")?.map(PathBuf::from),
                cells,
            };
            a.done()?;
            let mut opts = opts;
            if opts.python_parts.is_some() {
                opts.tiles_only = true; // never touches (or deletes) the parts it reads
            }
            let log = Log::new(&work.join("worldcache-gen.log"))?;
            let need_game = !opts.tiles_only || opts.props;
            let game = if need_game {
                let d = game_dir.context("--game or VISE_SKATE_GAME: the game dump folder")?;
                Some(game::Game::open(&d, names)?)
            } else {
                None
            };
            worldcache::run(game.as_ref(), &opts, &log, &prog)
        }
        "placement-index" => {
            a.done()?;
            let an = gen.join("work").join("extracted").join("_analysis").join("objrails");
            let log = Log::new(&an.join("placement-index.log"))?;
            let game = game::Game::open(&game_dir.context("--game or VISE_SKATE_GAME: the game dump folder")?, names)?;
            placement::run(&game, &an, &log, &prog)
        }
        "map-rails" => {
            let opts = maprails::Opts {
                out: a.val("--out")?.map(PathBuf::from).unwrap_or_else(|| gen.join("work").join("extracted").join("_analysis").join("maprails").join("prebake")),
                only: a.val("--only")?.unwrap_or_default(),
                only_meta: a.val("--only-meta")?.unwrap_or_default(),
                props: !a.flag("--no-props"),
            };
            a.done()?;
            let log = Log::new(&gen.join("work").join("extracted").join("_analysis").join("maprails").join("map-rails-gen.log"))?;
            let game = game::Game::open(&game_dir.context("--game or VISE_SKATE_GAME: the game dump folder")?, names)?;
            maprails::run(&game, &opts, &log, &prog)
        }
        "entity-bounds" => {
            let opts = bounds::Opts {
                out: a.val("--out")?.map(PathBuf::from).unwrap_or_else(|| match vise_bin() {
                    Some(bin) => bin.join("plugins").join("skate").join("cache").join("bounds"),
                    None => gen.join("world").join("bounds"),
                }),
                vehicles: a.flag("--vehicles"),
                force: a.flag("--force"),
                placements: gen.join("work").join("extracted").join("_analysis").join("objrails").join("placements.sqlite"),
            };
            a.done()?;
            let log = Log::new(&opts.out.join("gen.log"))?;
            let game = game::Game::open(&game_dir.context("--game or VISE_SKATE_GAME: the game dump folder")?, names)?;
            bounds::run(&game, &opts, &log, &prog)
        }
        "board-zdr" => {
            a.done()?;
            let game = game::Game::open(&game_dir.context("--game or VISE_SKATE_GAME: the game dump folder")?, names)?;
            zdr::run(&game, &gen.join("mods").join("stream").join("vise_skate").join("mint_skateboards_dsp_01a.zdr"))
        }
        "board-models" => {
            a.done()?;
            let game = game::Game::open(&game_dir.context("--game or VISE_SKATE_GAME: the game dump folder")?, names)?;
            boards::run(&game, &gen.join("data").join("board_models.json"), &prog)
        }
        "compare-tiles" => {
            let (x, y) = (a.v.first().cloned().context("compare-tiles <a> <b>")?, a.v.get(1).cloned().context("compare-tiles <a> <b>")?);
            a.v.drain(..2);
            a.done()?;
            let log = Log::new(&std::env::temp_dir().join("vise-skate-gen-compare.log"))?;
            if !worldcache::compare_tiles(Path::new(&x), Path::new(&y), &log)? {
                std::process::exit(2);
            }
            Ok(())
        }
        "ramp-models" | "previews" | "park-rails" => {
            a.done()?;
            let game = game::Game::open(&game_dir.context("--game or VISE_SKATE_GAME: the game dump folder")?, names)?;
            match cmd.as_str() {
                "ramp-models" => ramps::run(&game, &gen, &vise_bin().unwrap_or_default(), &prog),
                "previews" => previews::run(&game, &gen, &prog),
                _ => parkrails::run(&game, &gen, &prog),
            }
        }
        _ => bail!("unknown command {cmd} (world-cache, placement-index, map-rails, entity-bounds, board-zdr, board-models, compare-tiles, ramp-models, previews, park-rails; --help)"),
    }
}
