//! `entity-bounds`: collision templates of cars and dynamic props (SVWC v2 triangles + grind lips per model), a port
//! of tools/gen/gen_skate_entity_bounds.py that writes the same index.tsv, names.tsv, <key64>.svwc and <key64>.rails
//! bytes (Python stays the reference: setup.ps1 -PythonWorldData). Method, thresholds and file formats: the Python
//! docstring. Every float operation keeps the Python's evaluation order (the incremental hull included: same faces in
//! the same order); fragments are read in memory and all models are built in parallel.
//! Not ported (the Python has them): --wanted, --names, --no-props, --marked-only, --budget, --rail-min; gen.log lines
//! differ (no timestamp, generic failure text).

use crate::game::Game;
use crate::maprails::{cos_deg, py_min};
use crate::placement::{find, glob};
use crate::pymath::{py_hypot, py_max, py_round_n, NeumaierSum};
use crate::zbn::{self, add, cross, dot, mulv, sub, u16_at, u8_at, ptr_at, vec3_at, Bad, Mat, Tri, V3, R};
use crate::{Log, Progress};
use anyhow::Result;
use rayon::prelude::*;
use std::collections::{BTreeMap, HashMap, HashSet};
use std::hint::black_box;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicUsize, Ordering};
use vicerpf_core::rpf::Archive;

const PROP_ARCHIVES: [&str; 9] = [
    "am_barriers.rpf", "am_bollards.rpf", "am_construction.rpf", "am_benches.rpf", "am_bins.rpf", "am_fence_wire.rpf",
    "am_fencetech_wire.rpf", "am_fencetech_wood.rpf", "am_fencetech_metal.rpf",
];
const PROP_WORDS: [&str; 15] = [
    "barrier", "cone", "roadblock", "divider", "bollard", "barricade", "jersey", "sawhorse", "roadwork", "bench", "fence",
    "trashcan", "dumpster", "hydrant", "_bin_",
];
const BOX_ENVELOPE: f64 = 0.5;
const MAX_CELL: f64 = 0.12;
const MIN_PIECE: f64 = 0.06;
const T_WHEEL: u8 = 8;
/// In index.tsv's header; an index without it was written by an older decoder and is rebuilt (not kept). Change it
/// whenever the templates of the same game data would come out different.
const DECODER: &str = "decoder 2026-12-10";
const T_HEX8: u8 = 13; // 8-corner convex box (zbn::ROUND lists it for find_root; walk reads its corners)
const BUDGET: usize = 700;
const RAIL_MIN: f64 = 0.6;
const EPS: f64 = 1e-5;

pub struct Opts {
    pub out: PathBuf,
    pub vehicles: bool,
    pub force: bool,
    /// placements.sqlite of `placement-index`: where bridges.tsv's rows come from
    pub placements: PathBuf,
}

/// bridges.tsv (the plugin's bridge sites): one row per placement of a bridge leaf fragment (prefab_am_bridge_*_slod;
/// `_slod2` is a LOD never seen as a live entity), "key64\tx\ty\tz\tqx\tqy\tqz\tqw\tname". Placements with a scale
/// other than 1 are left out (the plugin assumes 1). Returns the row count.
fn write_bridges(db: &Path, idx: &HashMap<u64, (String, String)>, out: &Path) -> Result<usize> {
    let con = rusqlite::Connection::open_with_flags(db, rusqlite::OpenFlags::SQLITE_OPEN_READ_ONLY)?;
    let mut q = con.prepare("SELECT x, y, z, qx, qy, qz, qw, sxy, sz FROM p WHERE n64 = ? ORDER BY x, y, z")?;
    let mut keys: Vec<(&str, u64)> = idx.iter().filter(|(_, (n, _))| n.starts_with("prefab_am_bridge_") && n.ends_with("_slod")).map(|(&k, (n, _))| (n.as_str(), k)).collect();
    keys.sort();
    let mut rows = vec!["# vise-skate bridge sites: key64\tx\ty\tz\tqx\tqy\tqz\tqw (ymap rotation)\tname; vise-skate-gen entity-bounds, from placements.sqlite".to_string()];
    for (name, key) in keys {
        let mut r = q.query([crate::placement::hexkey(key)])?;
        while let Some(row) = r.next()? {
            let v: Vec<f64> = (0..9).map(|i| row.get(i)).collect::<rusqlite::Result<_>>()?;
            if (v[7] - 1.0).abs() > 1e-3 || (v[8] - 1.0).abs() > 1e-3 {
                continue;
            }
            rows.push(format!("{key:016X}\t{:.2}\t{:.2}\t{:.2}\t{:.4}\t{:.4}\t{:.4}\t{:.4}\t{name}", v[0], v[1], v[2], v[3], v[4], v[5], v[6]));
        }
    }
    let n = rows.len() - 1;
    std::fs::write(out.join("bridges.tsv"), rows.join("\n") + "\n")?;
    Ok(n)
}

#[cfg(test)]
#[test]
fn bridges_tsv_rows() {
    let dir = std::env::temp_dir().join(format!("vsg-bridges-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let db = dir.join("p.sqlite");
    let _ = std::fs::remove_file(&db);
    let con = rusqlite::Connection::open(&db).unwrap();
    con.execute("CREATE TABLE p (n64 TEXT, x REAL, y REAL, z REAL, qx REAL, qy REAL, qz REAL, qw REAL, sxy REAL, sz REAL)", []).unwrap();
    for (k, x, s) in [(1u64, 10.0, 1.0), (1, 20.0, 1.0), (1, 30.0, 2.0), (2, 40.0, 1.0), (3, 50.0, 1.0)] {
        con.execute("INSERT INTO p VALUES (?,?,?,?,0,0,0,1,?,1)", rusqlite::params![crate::placement::hexkey(k), x, 1.0, 2.0, s]).unwrap();
    }
    drop(con);
    let n = |s: &str| (s.to_string(), "a".to_string());
    let idx: HashMap<u64, (String, String)> = [(1, n("prefab_am_bridge_01a_slod")), (2, n("prefab_am_bridge_17_slod2")), (3, n("prefab_am_bench"))].into();
    assert_eq!(write_bridges(&db, &idx, &dir).unwrap(), 2); // the scaled placement, the slod2 and the non-bridge are out
    let t = std::fs::read_to_string(dir.join("bridges.tsv")).unwrap();
    let rows: Vec<&str> = t.lines().filter(|l| !l.starts_with('#')).collect();
    assert_eq!(rows, ["0000000000000001\t10.00\t1.00\t2.00\t0.0000\t0.0000\t0.0000\t1.0000\tprefab_am_bridge_01a_slod", "0000000000000001\t20.00\t1.00\t2.00\t0.0000\t0.0000\t0.0000\t1.0000\tprefab_am_bridge_01a_slod"]);
    let _ = std::fs::remove_dir_all(&dir);
}

// ---- vector helpers (the generator's own norm: zero vector below 1e-12) ----
fn length(a: V3) -> f64 {
    dot(a, a).sqrt()
}
fn norm0(a: V3) -> V3 {
    let l = length(a);
    if l > 1e-12 {
        [a[0] / l, a[1] / l, a[2] / l]
    } else {
        [0.0; 3]
    }
}
/// Python min(range(n), key=f) / max(...): the first index wins ties.
fn arg_by(n: usize, f: impl Fn(usize) -> f64, better: fn(f64, f64) -> bool) -> usize {
    let (mut bi, mut bk) = (0, f(0));
    for i in 1..n {
        let k = f(i);
        if better(k, bk) {
            (bi, bk) = (i, k);
        }
    }
    bi
}
fn lt(a: f64, b: f64) -> bool {
    a < b
}
fn gt(a: f64, b: f64) -> bool {
    a > b
}

// ---- convex hull (incremental; small point sets) ----
/// convex_hull: faces wound counterclockwise seen from outside over the deduplicated points; no faces when degenerate.
fn convex_hull(points: &[V3]) -> (Vec<[usize; 3]>, Vec<V3>) {
    let mut pts = Vec::new();
    let mut seen = HashSet::new();
    for &p in points {
        let k = p.map(|c| py_round_n(c, 5));
        // tuple equality: -0.0 == 0.0, NaN never equal
        if k.iter().any(|c| c.is_nan()) || seen.insert(k.map(|c| if c == 0.0 { 0 } else { c.to_bits() })) {
            pts.push(p);
        }
    }
    let n = pts.len();
    if n < 4 {
        return (Vec::new(), pts);
    }
    let i0 = arg_by(n, |i| pts[i][0], lt);
    let i1 = arg_by(n, |i| length(sub(pts[i], pts[i0])), gt);
    if length(sub(pts[i1], pts[i0])) < EPS {
        return (Vec::new(), pts);
    }
    let d01 = sub(pts[i1], pts[i0]);
    let i2 = arg_by(n, |i| length(cross(d01, sub(pts[i], pts[i0]))), gt);
    let nrm = cross(d01, sub(pts[i2], pts[i0]));
    if length(nrm) < EPS {
        return (Vec::new(), pts);
    }
    let i3 = arg_by(n, |i| dot(nrm, sub(pts[i], pts[i0])).abs(), gt);
    if dot(norm0(nrm), sub(pts[i3], pts[i0])).abs() < EPS {
        return (Vec::new(), pts);
    }
    let centre = mulv(add(add(pts[i0], pts[i1]), add(pts[i2], pts[i3])), 0.25);
    let oriented = |a: usize, b: usize, c: usize| {
        let nn = cross(sub(pts[b], pts[a]), sub(pts[c], pts[a]));
        if dot(nn, sub(pts[a], centre)) > 0.0 {
            [a, b, c]
        } else {
            [a, c, b]
        }
    };
    // a face with its plane (the Python recomputes the same plane each time)
    let face = |f: [usize; 3]| -> ([usize; 3], V3, f64) {
        let (a, b, c) = (pts[f[0]], pts[f[1]], pts[f[2]]);
        let nn = cross(sub(b, a), sub(c, a));
        let l = length(nn);
        if l < 1e-14 {
            return (f, [0.0; 3], 0.0);
        }
        let nn = mulv(nn, 1.0 / l);
        (f, nn, dot(nn, a))
    };
    let mut faces: Vec<([usize; 3], V3, f64)> =
        [oriented(i0, i1, i2), oriented(i0, i1, i3), oriented(i0, i2, i3), oriented(i1, i2, i3)].into_iter().map(face).collect();
    for i in 0..n {
        if i == i0 || i == i1 || i == i2 || i == i3 {
            continue;
        }
        let p = pts[i];
        let vis: Vec<bool> = faces.iter().map(|f| dot(f.1, p) - f.2 > EPS).collect();
        if !vis.contains(&true) {
            continue;
        }
        // horizon edges in dict insertion order (a deleted key re-inserted goes to the end)
        let mut slot: HashMap<(usize, usize), usize> = HashMap::new();
        let mut edges: Vec<Option<(usize, usize)>> = Vec::new();
        for (f, _, _) in faces.iter().zip(&vis).filter(|x| *x.1).map(|x| x.0) {
            for e in [(f[0], f[1]), (f[1], f[2]), (f[2], f[0])] {
                if let Some(s) = slot.remove(&(e.1, e.0)) {
                    edges[s] = None;
                } else if !slot.contains_key(&e) {
                    slot.insert(e, edges.len());
                    edges.push(Some(e));
                }
            }
        }
        let mut k = 0;
        faces.retain(|_| {
            k += 1;
            !vis[k - 1]
        });
        for (a, b) in edges.into_iter().flatten() {
            faces.push(face([a, b, i]));
        }
    }
    (faces.into_iter().map(|f| f.0).collect(), pts)
}

#[cfg(test)]
#[test]
fn cube_hull() {
    // 8 corners + a duplicate + a centre point: 12 outward faces, the centre inside every plane
    let mut p: Vec<V3> = (0..8).map(|i| [(i & 1) as f64, (i >> 1 & 1) as f64, (i >> 2 & 1) as f64]).collect();
    p.push([1.0, 1.0, 1.0]);
    p.push([0.5, 0.5, 0.5]);
    let (f, hp) = convex_hull(&p);
    assert_eq!((f.len(), hp.len()), (12, 9));
    assert!(inside(&hull_planes(&f, &hp), [0.5, 0.5, 0.5], 0.1));
    assert!(convex_hull(&[[0.0; 3], [1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [1.0, 1.0, 0.0]]).0.is_empty()); // flat
}

fn hull_planes(faces: &[[usize; 3]], pts: &[V3]) -> Vec<(V3, f64)> {
    let mut out = Vec::new();
    for f in faces {
        let (a, b, c) = (pts[f[0]], pts[f[1]], pts[f[2]]);
        let nn = norm0(cross(sub(b, a), sub(c, a)));
        if nn != [0.0; 3] {
            out.push((nn, dot(nn, a)));
        }
    }
    out
}

fn inside(planes: &[(V3, f64)], p: V3, eps: f64) -> bool {
    !planes.is_empty() && planes.iter().all(|&(n, d)| dot(n, p) - d < -eps)
}

// ---- bound decode ----
struct Piece {
    convex: bool,
    pts: Vec<V3>,
    tris: Vec<Tri>,
    is_box: bool,
    faces: Vec<[usize; 3]>, // empty = the Python's None / []
    hpts: Vec<V3>,
    planes: Vec<(V3, f64)>,
    contained: bool,
    ext: f64,
    cell: f64,
    cap: f64,
}

impl Piece {
    fn new(convex: bool, pts: Vec<V3>, tris: Vec<Tri>) -> Piece {
        Piece { convex, pts, tris, is_box: false, faces: Vec::new(), hpts: Vec::new(), planes: Vec::new(), contained: false, ext: 0.0, cell: 0.0, cap: 0.0 }
    }
    /// Python min / max per axis (the first of equal values wins); Err for no points (min of an empty sequence).
    fn bbox(&self) -> R<(V3, V3)> {
        let mut it: Box<dyn Iterator<Item = V3>> =
            if self.convex { Box::new(self.pts.iter().copied()) } else { Box::new(self.tris.iter().flat_map(|t| t.iter().copied())) };
        let first = it.next().ok_or(Bad)?;
        let (mut lo, mut hi) = (first, first);
        for p in it {
            for k in 0..3 {
                if p[k] < lo[k] {
                    lo[k] = p[k];
                }
                if p[k] > hi[k] {
                    hi[k] = p[k];
                }
            }
        }
        Ok((lo, hi))
    }
}

#[cfg(test)]
#[test]
fn envelope_only_when_enclosing() {
    // 3 small cubes near z = 1 (the "light"); a 0.6 x 0.05 x 0.8 m leg below them is real geometry, a 2 m box around
    // everything is the envelope
    let cube = |c: V3, h: f64, is_box: bool| {
        let pts = (0..8).map(|i| [c[0] + h * ((i & 1) as f64 * 2.0 - 1.0), c[1] + h * ((i >> 1 & 1) as f64 * 2.0 - 1.0), c[2] + h * ((i >> 2 & 1) as f64 * 2.0 - 1.0)]).collect();
        let mut p = Piece::new(true, pts, Vec::new());
        p.is_box = is_box;
        p
    };
    let mut leg = cube([0.0, 0.0, 0.4], 0.4, true);
    leg.pts.iter_mut().for_each(|p| (p[0], p[1]) = (p[0] * 0.6, p[1] * 0.05));
    let small = || vec![cube([0.0, 0.0, 1.0], 0.05, false), cube([0.1, 0.0, 1.0], 0.05, false), cube([0.2, 0.0, 1.0], 0.05, false)];
    let mut log = Vec::new();
    let t = make_template(small().into_iter().chain([leg]).collect(), &mut log).unwrap();
    assert_eq!((t.kept.len(), t.env), (4, 0));
    let t = make_template(small().into_iter().chain([cube([0.0, 0.0, 1.0], 1.0, true)]).collect(), &mut log).unwrap();
    assert_eq!(t.env, 1);
}

fn max3(e: V3) -> f64 {
    py_max(py_max(e[0], e[1]), e[2])
}

/// find_root: the embedded composite (type 6) whose children are all decodable, the one with the most children.
/// Err = the IndexError the Python does not catch there (the model fails).
fn find_root(b: &[u8]) -> R<Option<usize>> {
    enum C {
        Root(usize),
        Skip,
        Uncaught,
    }
    let ok_types = |t: u8| matches!(t, zbn::T_BOX | zbn::T_GEOM | zbn::T_BVH | zbn::T_COMPOSITE | T_WHEEL) || zbn::ROUND.contains(&t);
    let virt = b.len();
    let mut best: Option<(usize, usize)> = None;
    for o in (0..virt.saturating_sub(0xB0)).step_by(16) {
        if b[o + 0x10] != zbn::T_COMPOSITE {
            continue;
        }
        let r: R<C> = (|| {
            let (n, mx) = (u16_at(b, o + 0x9A)? as usize, u16_at(b, o + 0x98)? as usize);
            if !(0 < n && n <= mx && mx <= 4096) {
                return Ok(C::Skip);
            }
            let Some(arr) = ptr_at(b, o + 0x70)? else { return Ok(C::Skip) };
            if arr + 8 * n > virt {
                return Ok(C::Skip);
            }
            let kids = (0..n).map(|i| ptr_at(b, arr + 8 * i)).collect::<R<Vec<_>>>()?;
            for k in kids.into_iter().flatten() {
                if k >= virt {
                    return Ok(C::Skip);
                }
                let Some(&t) = b.get(k + 0x10) else { return Ok(C::Uncaught) };
                if !ok_types(t) {
                    return Ok(C::Skip);
                }
            }
            let (bmn, bmx) = (vec3_at(b, o + 0x30)?, vec3_at(b, o + 0x20)?);
            if !bmn.iter().chain(bmx.iter()).all(|v| v.abs() < 1e4) || (0..3).any(|k| bmx[k] < bmn[k]) {
                return Ok(C::Skip);
            }
            Ok(C::Root(n))
        })();
        match r {
            Ok(C::Root(n)) => {
                if best.is_none_or(|bst| n > bst.1) {
                    best = Some((o, n));
                }
            }
            Ok(C::Uncaught) => return Err(Bad),
            Ok(C::Skip) | Err(_) => {}
        }
    }
    Ok(best.map(|x| x.0))
}

/// ring_points: two 8-gon rings of radius r around p0 -> p1.
fn ring_points(p0: V3, p1: V3, r: f64) -> Vec<V3> {
    let ax = sub(p1, p0);
    let w = if length(ax) > 1e-6 { norm0(ax) } else { [0.0, 0.0, 1.0] };
    let u = norm0(cross(w, if w[2].abs() < 0.9 { [0.0, 0.0, 1.0] } else { [1.0, 0.0, 0.0] }));
    let v = cross(w, u);
    let trig = zbn::ring_trig(8);
    let mut out = Vec::with_capacity(16);
    for end in [p0, p1] {
        for &(c, s) in &trig {
            out.push(add(end, add(mulv(u, c * r), mulv(v, s * r))));
        }
    }
    out
}

fn walk(b: &[u8], o: usize, mat: &Mat, out: &mut Vec<Piece>, counts: &mut BTreeMap<u8, usize>) -> R<()> {
    let t = u8_at(b, o + 0x10)?;
    if t == zbn::T_COMPOSITE {
        let (arr, mats) = (ptr_at(b, o + 0x70)?, ptr_at(b, o + 0x78)?);
        for i in 0..u16_at(b, o + 0x9A)? as usize {
            let Some(c) = ptr_at(b, arr.ok_or(Bad)? + 8 * i)? else { continue };
            let m: Mat = match mats {
                None => None,
                Some(mp) => {
                    let q = mp + 0x40 * i;
                    b.get(q..q + 0x40).ok_or(Bad)?; // the 16-float read
                    Some([vec3_at(b, q)?, vec3_at(b, q + 16)?, vec3_at(b, q + 32)?, vec3_at(b, q + 48)?])
                }
            };
            walk(b, c, &zbn::mul(mat, &m), out, counts)?;
        }
        return Ok(());
    }
    let (mn, mx) = (vec3_at(b, o + 0x30)?, vec3_at(b, o + 0x20)?);
    *counts.entry(t).or_default() += 1;
    if t == zbn::T_GEOM || t == zbn::T_BVH {
        let p = zbn::geometry(b, o, mat)?;
        if t == zbn::T_GEOM {
            let mut pts: Vec<V3> = p.polys.iter().filter(|q| q.0 == zbn::P_TRI).flat_map(|q| q.1[..3].iter().map(|&i| p.verts[i])).collect();
            if p.polys.iter().any(|q| q.0 != zbn::P_TRI) || pts.is_empty() {
                pts = p.verts.clone();
            }
            out.push(Piece::new(true, pts, Vec::new()));
        } else {
            // zbn.triangles([p], seg=8)
            let (v, mut tris) = (&p.verts, Vec::new());
            for &(pt, ix, r) in &p.polys {
                match pt {
                    zbn::P_TRI => tris.push([v[ix[0]], v[ix[1]], v[ix[2]]]),
                    zbn::P_BOX => zbn::box_tris(ix.map(|i| v[i]), &mut tris),
                    zbn::P_CAPSULE => zbn::tube_tris(v[ix[0]], v[ix[1]], r, true, 8, &mut tris),
                    zbn::P_CYLINDER => zbn::tube_tris(v[ix[0]], v[ix[1]], r, false, 8, &mut tris),
                    _ => zbn::tube_tris(v[ix[0]], v[ix[0]], r, true, 8, &mut tris),
                }
            }
            out.push(Piece::new(false, Vec::new(), tris));
        }
    } else if t == zbn::T_BOX {
        let mut corners = Vec::with_capacity(8);
        for x in [mn[0], mx[0]] {
            for y in [mn[1], mx[1]] {
                for z in [mn[2], mx[2]] {
                    corners.push(zbn::xf(mat, [x, y, z]));
                }
            }
        }
        let mut pc = Piece::new(true, corners, Vec::new());
        pc.is_box = true;
        out.push(pc);
    } else if t == T_WHEEL {
        // wheel disc: axis local x, radius = y / z half extent [static, stanier.zft]
        let (cy, cz) = ((mn[1] + mx[1]) * 0.5, (mn[2] + mx[2]) * 0.5);
        let r = py_max(mx[1] - mn[1], mx[2] - mn[2]) * 0.5;
        let (a, c) = (zbn::xf(mat, [mn[0], cy, cz]), zbn::xf(mat, [mx[0], cy, cz]));
        out.push(Piece::new(true, ring_points(a, c, r), Vec::new()));
    } else if t == T_HEX8 {
        // 2026-12-10: type 13 is not round: 8 corners (vec4, w = flags) inline at +0x70, a box with independent top
        // (+y) and bottom (-y) faces; read as a Y cylinder of radius x/2 it bulged 0.4-1.5 m sideways (63 props DIFFERENT
        // from GET_MODEL_DIMENSIONS). [static: all 2428 type-13 bounds of 4 prop archives fit their bbox]
        let pts = (0..8).map(|i| Ok(zbn::xf(mat, vec3_at(b, o + 0x70 + 16 * i)?))).collect::<R<Vec<V3>>>()?;
        out.push(Piece::new(true, pts, Vec::new()));
    } else if zbn::ROUND.contains(&t) {
        let (cx, cy, cz) = ((mn[0] + mx[0]) * 0.5, (mn[1] + mx[1]) * 0.5, (mn[2] + mx[2]) * 0.5);
        let (r, hy) = ((mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5);
        let pts = if t == 0 {
            const D: [V3; 10] = [
                [1.0, 0.0, 0.0], [-1.0, 0.0, 0.0], [0.0, 1.0, 0.0], [0.0, -1.0, 0.0], [0.0, 0.0, 1.0], [0.0, 0.0, -1.0],
                [0.7, 0.7, 0.0], [-0.7, 0.7, 0.0], [0.7, -0.7, 0.0], [-0.7, -0.7, 0.0],
            ];
            D.iter().map(|&d| zbn::xf(mat, add([cx, cy, cz], mulv(d, r)))).collect()
        } else {
            let h = if t == 1 { py_max(0.0, hy - r) } else { hy };
            let (a, c) = (zbn::xf(mat, [cx, cy - h, cz]), zbn::xf(mat, [cx, cy + h, cz]));
            let mut pts = ring_points(a, c, r);
            if t == 1 {
                // capsule: cap tips
                let w = if length(sub(c, a)) > 1e-6 { norm0(sub(c, a)) } else { [0.0, 1.0, 0.0] };
                pts.push(sub(a, mulv(w, r)));
                pts.push(add(c, mulv(w, r)));
            }
            pts
        };
        out.push(Piece::new(true, pts, Vec::new()));
    } else {
        return Err(Bad);
    }
    Ok(())
}

// ---- shapes ----
fn cluster(pts: &[V3], cell: f64) -> R<Vec<V3>> {
    if cell <= 0.0 {
        return Ok(pts.to_vec());
    }
    let mut at: HashMap<[i64; 3], usize> = HashMap::new();
    let mut sums: Vec<[f64; 4]> = Vec::new();
    for p in pts {
        let f = p.map(|c| c / cell);
        if !f.iter().all(|x| x.is_finite()) {
            return Err(Bad); // math.floor of nan / inf raises
        }
        let s = *at.entry(f.map(|x| x.floor() as i64)).or_insert_with(|| {
            sums.push([0.0; 4]);
            sums.len() - 1
        });
        let s = &mut sums[s];
        s[0] += p[0];
        s[1] += p[1];
        s[2] += p[2];
        s[3] += 1.0;
    }
    Ok(sums.iter().map(|s| [s[0] / s[3], s[1] / s[3], s[2] / s[3]]).collect())
}

struct Template {
    kept: Vec<Piece>,
    before: usize,
    total: usize,
    cell: f64,
    env: usize,
    small: usize,
    contained: usize,
}

fn make_template(pieces: Vec<Piece>, log: &mut Vec<String>) -> R<Template> {
    let mut union = None;
    let nb: Vec<&Piece> = pieces.iter().filter(|p| !p.is_box).collect();
    if nb.len() >= 3 {
        let boxes = nb.iter().map(|p| p.bbox()).collect::<R<Vec<_>>>()?;
        let lo: Vec<f64> = (0..3).map(|k| boxes.iter().map(|b| b.0[k]).reduce(py_min).unwrap()).collect();
        let hi: Vec<f64> = (0..3).map(|k| boxes.iter().map(|b| b.1[k]).reduce(py_max).unwrap()).collect();
        union = Some(((hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2]), [lo[0], lo[1], lo[2]], [hi[0], hi[1], hi[2]]));
    }
    let (mut kept, mut env, mut small) = (Vec::new(), 0, 0);
    for p in pieces {
        let (mn, mx) = p.bbox()?;
        let ext = [mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]];
        if max3(ext) < MIN_PIECE {
            small += 1;
            continue;
        }
        if let Some((u, ulo, uhi)) = union.filter(|x| x.0 != 0.0) {
            // 2026-12-10: an envelope also encloses the other pieces; a big leg box next to a small light (traffic
            // barricade: 11 boxes around 4 small round pieces) was dropped by the volume test alone
            let encloses = (0..3).all(|k| mn[k] <= ulo[k] + 0.05 && mx[k] >= uhi[k] - 0.05);
            if p.is_box && encloses && ext[0] * ext[1] * ext[2] > BOX_ENVELOPE * u {
                env += 1;
                log.push(format!(
                    "    envelope box dropped: {:.2} x {:.2} x {:.2} m ({:.0} % of the other pieces' union box)",
                    ext[0],
                    ext[1],
                    ext[2],
                    100.0 * ext[0] * ext[1] * ext[2] / u
                ));
                continue;
            }
        }
        kept.push(p);
    }
    // tri_count_raw and build_hulls(kept, 0) hull the same points: once here
    let mut before = 0;
    for p in kept.iter_mut() {
        if !p.convex {
            before += p.tris.len();
            continue;
        }
        let (f, hp) = convex_hull(&p.pts);
        p.planes = hull_planes(&f, &hp);
        before += f.len();
        (p.faces, p.hpts) = (f, hp);
    }
    // pieces entirely inside another hull add nothing to the surface
    let mut contained = 0;
    for i in 0..kept.len() {
        if !kept[i].convex || kept[i].faces.is_empty() {
            continue;
        }
        for j in 0..kept.len() {
            let q = &kept[j];
            if j == i || !q.convex || q.planes.is_empty() || q.contained {
                continue;
            }
            if kept[i].hpts.iter().all(|&v| q.planes.iter().all(|&(n, d)| dot(n, v) - d < 0.01)) {
                kept[i].contained = true;
                contained += 1;
                break;
            }
        }
    }
    kept.retain(|p| !p.contained);
    let mut total: usize = kept.iter().map(|p| if p.convex { p.faces.len() } else { p.tris.len() }).sum();
    // over budget: coarsen the densest hull (its own clustering cell, capped at a quarter of its size)
    for p in kept.iter_mut() {
        let (mn, mx) = p.bbox()?;
        p.ext = py_max(1e-3, max3([mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]]));
        (p.cell, p.cap) = (0.0, py_min(0.25 * p.ext, MAX_CELL));
    }
    while total > BUDGET {
        let mut best: Option<(usize, f64)> = None;
        for (i, p) in kept.iter().enumerate() {
            if p.convex && p.faces.len() > 8 && p.cell < p.cap {
                let k = p.faces.len() as f64 / p.ext;
                if best.is_none_or(|b| k > b.1) {
                    best = Some((i, k));
                }
            }
        }
        let Some((i, _)) = best else { break };
        let p = &mut kept[i];
        p.cell = py_min(p.cap, if p.cell == 0.0 { 0.02 } else { p.cell * 1.4 });
        let old_n = p.faces.len();
        let (f, hp) = convex_hull(&cluster(&p.pts, p.cell)?);
        if !f.is_empty() && f.len() < old_n {
            total = total + f.len() - old_n;
            p.planes = hull_planes(&f, &hp);
            (p.faces, p.hpts) = (f, hp);
        }
        if p.cell >= p.cap {
            p.cell = p.cap;
        }
    }
    let cell = kept.iter().map(|p| p.cell).chain([0.0]).reduce(py_max).unwrap();
    Ok(Template { kept, before, total, cell, env, small, contained })
}

fn triangles_of(kept: &[Piece]) -> Vec<Tri> {
    let mut out = Vec::new();
    for p in kept {
        if p.convex {
            out.extend(p.faces.iter().map(|f| [p.hpts[f[0]], p.hpts[f[1]], p.hpts[f[2]]]));
        } else {
            out.extend_from_slice(&p.tris);
        }
    }
    out
}

// ---- rails ----
fn find_rails(kept: &[Piece], zmin: f64, zmax: f64) -> Vec<[V3; 2]> {
    let mut cands: Vec<[V3; 2]> = Vec::new();
    let hulls: Vec<&Piece> = kept.iter().filter(|p| p.convex && !p.faces.is_empty()).collect();
    let rad_to_deg = black_box(180.0) / std::f64::consts::PI; // math.degrees' radToDeg
    for p in &hulls {
        let pp = &p.hpts;
        let fnrm: Vec<V3> = p.faces.iter().map(|f| norm0(cross(sub(pp[f[1]], pp[f[0]]), sub(pp[f[2]], pp[f[0]])))).collect();
        let mut at: HashMap<(usize, usize), usize> = HashMap::new();
        let mut edge_faces: Vec<((usize, usize), Vec<usize>)> = Vec::new();
        for (fi, f) in p.faces.iter().enumerate() {
            for e in [(f[0], f[1]), (f[1], f[2]), (f[2], f[0])] {
                let key = (e.0.min(e.1), e.0.max(e.1));
                let s = *at.entry(key).or_insert_with(|| {
                    edge_faces.push((key, Vec::new()));
                    edge_faces.len() - 1
                });
                edge_faces[s].1.push(fi);
            }
        }
        for ((i, j), fs) in &edge_faces {
            if fs.len() != 2 {
                continue;
            }
            let (n1, n2) = (fnrm[fs[0]], fnrm[fs[1]]);
            let (top, side) = if n1[2] >= n2[2] { (n1, n2) } else { (n2, n1) };
            if top[2] < 0.6 || side[2] >= 0.6 {
                continue;
            }
            let c = dot(n1, n2);
            let c = if c < 1.0 { c } else { 1.0 }; // min(1.0, c)
            let c = if c > -1.0 { c } else { -1.0 }; // max(-1.0, ...)
            if c.acos() * rad_to_deg < 25.0 {
                continue;
            }
            let (a, b) = (pp[*i], pp[*j]);
            let d = sub(b, a);
            let l = length(d);
            let plan = py_hypot(d[0], d[1]);
            if l < 0.1 || plan < 1e-6 || d[2].abs() / plan > 0.2 {
                continue;
            }
            if py_min(a[2], b[2]) - zmin < py_max(0.25, 0.4 * (zmax - zmin)) {
                continue; // low steps (a jersey barrier's foot, sills) are not lips
            }
            let out_dir = norm0([side[0], side[1], 0.0]);
            let ok = [0.15, 0.5, 0.85].iter().all(|&t| {
                let m = add(a, mulv(d, t));
                let probes = [add(m, [0.0, 0.0, 0.04]), add(add(m, mulv(out_dir, 0.04)), [0.0, 0.0, 0.01]), add(m, [0.0, 0.0, 0.25])];
                !hulls.iter().any(|q| probes.iter().any(|&s| inside(&q.planes, s, 0.005)))
            });
            if ok {
                cands.push([a, b]);
            }
        }
    }
    // merge collinear edges that touch or overlap (directions within 8 deg, ends within 3 cm of the other's line)
    let lateral = |p: V3, a: V3, u: V3| {
        let w = sub(p, a);
        length(sub(w, mulv(u, dot(w, u))))
    };
    let sorted2 = |a: f64, b: f64| if b < a { [b, a] } else { [a, b] };
    let cos8 = cos_deg(8.0);
    'again: loop {
        for x in 0..cands.len() {
            let ca = cands[x];
            let u = norm0(sub(ca[1], ca[0]));
            for y in x + 1..cands.len() {
                let cb = cands[y];
                let v = norm0(sub(cb[1], cb[0]));
                if dot(u, v).abs() < cos8 {
                    continue;
                }
                if lateral(cb[0], ca[0], u) > 0.03 || lateral(cb[1], ca[0], u) > 0.03 {
                    continue;
                }
                let ta = sorted2(0.0, dot(sub(ca[1], ca[0]), u));
                let tb = sorted2(dot(sub(cb[0], ca[0]), u), dot(sub(cb[1], ca[0]), u));
                if tb[0] > ta[1] + 0.03 || tb[1] < ta[0] - 0.03 {
                    continue;
                }
                let mut pts = [ca[0], ca[1], cb[0], cb[1]];
                pts.sort_by(|p, q| dot(sub(*p, ca[0]), u).partial_cmp(&dot(sub(*q, ca[0]), u)).unwrap_or(std::cmp::Ordering::Equal));
                cands[x] = [pts[0], pts[3]];
                cands.remove(y);
                continue 'again;
            }
        }
        break;
    }
    let mut rails: Vec<[V3; 2]> = cands.into_iter().filter(|c| length(sub(c[1], c[0])) >= RAIL_MIN).collect();
    rails.sort_by(|p, q| (-length(sub(p[1], p[0]))).partial_cmp(&-length(sub(q[1], q[0]))).unwrap_or(std::cmp::Ordering::Equal));
    rails.truncate(16);
    rails
}

/// ridge_rail: one rail along a long narrow top (width <= 0.5 m, length >= 3 x width) at its centre line.
fn ridge_rail(tris: &[Tri], zmin: f64, zmax: f64) -> Option<([V3; 2], f64)> {
    let mut top: Vec<V3> = Vec::new();
    for t in tris {
        let n = norm0(cross(sub(t[1], t[0]), sub(t[2], t[0])));
        if n[2] >= 0.9 && py_min(py_min(t[0][2], t[1][2]), t[2][2]) >= zmax - 0.04 {
            top.extend_from_slice(t);
        }
    }
    if top.len() < 3 || zmax - zmin < 0.2 {
        return None;
    }
    let mm = |k: usize| (top.iter().map(|v| v[k]).reduce(py_min).unwrap(), top.iter().map(|v| v[k]).reduce(py_max).unwrap());
    let ((x0, x1), (y0, y1)) = (mm(0), mm(1));
    let (ex, ey) = (x1 - x0, y1 - y0);
    let long_x = ex >= ey;
    let (l, w) = if long_x { (ex, ey) } else { (ey, ex) };
    if l < RAIL_MIN || w > 0.5 || l < 3.0 * w {
        return None;
    }
    let mut zs = NeumaierSum::new();
    top.iter().for_each(|v| zs.add(v[2]));
    let z = zs.value() / top.len() as f64;
    if long_x {
        let c = (y0 + y1) * 0.5;
        return Some(([[x0, c, z], [x1, c, z]], w));
    }
    let c = (x0 + x1) * 0.5;
    Some(([[c, y0, z], [c, y1, z]], w))
}

// ---- outputs ----
fn write_svwc(path: &Path, tris: &[Tri], material: u8) -> std::io::Result<usize> {
    let mut recs = Vec::new();
    let mut n = 0u32;
    for t in tris {
        if !t.iter().flatten().all(|c| c.is_finite()) {
            continue;
        }
        for c in t.iter().flatten() {
            recs.extend_from_slice(&(*c as f32).to_le_bytes());
        }
        recs.extend_from_slice(&[material, 0, 0, 0]);
        n += 1;
    }
    let mut f = Vec::with_capacity(36 + recs.len());
    f.extend_from_slice(b"SVWC");
    for v in [2u32.to_le_bytes(), 4096.0f32.to_le_bytes(), 1u32.to_le_bytes(), n.to_le_bytes(), [0; 4], [0; 4], [0; 4], n.to_le_bytes()] {
        f.extend_from_slice(&v);
    }
    f.extend_from_slice(&recs);
    std::fs::write(path, f)?;
    Ok(n as usize)
}

fn material_for(name: &str, cls: &str) -> u8 {
    let n = name.to_lowercase();
    if cls == "vehicle" {
        return 55; // metal
    }
    if n.contains("cone") || n.contains("plastic") || n.contains("water") {
        return 84; // plastic
    }
    if n.contains("concrete") || n.contains("jersey") || n.contains("cement") {
        return 1; // smooth mineral
    }
    if n.contains("wood") || n.contains("sawhorse") {
        return 53; // wood
    }
    // shortcut: one material per model (the bound's per-polygon ids are not read); a drawbridge leaf is road, not metal.
    if n.starts_with("prefab_am_bridge_") {
        return 4; // smooth asphalt
    }
    55
}

/// Python's text files on Windows: '\n' written as CRLF.
fn crlf(lines: &[String]) -> String {
    lines.iter().map(|l| format!("{l}\r\n")).collect()
}

/// int(s, 16) of the hex keys in wanted.txt / marked.tsv (an optional 0x).
fn hex(s: &str) -> Option<u64> {
    let s = s.trim();
    u64::from_str_radix(s.strip_prefix("0x").or_else(|| s.strip_prefix("0X")).unwrap_or(s), 16).ok()
}

struct Built {
    row: String,
    line: String,
}

/// One model: decode, template, rails, files. Err = the model's FAILED line.
fn build(b: &[u8], key: u64, name: &str, arch: &str, cls: &str, out: &Path, log: &mut Vec<String>) -> Result<Built, String> {
    let t0 = std::time::Instant::now();
    let bad = |_| format!("{key:016X} {name}: FAILED bound data unreadable (struct / index / value error)");
    let Some(root) = find_root(b).map_err(bad)? else {
        return Err(format!("{key:016X} {name}: no decodable bound composite in {arch}"));
    };
    let (mut pieces, mut counts) = (Vec::new(), BTreeMap::new());
    walk(b, root, &None, &mut pieces, &mut counts).map_err(bad)?;
    let npieces = pieces.len();
    let t = make_template(pieces, log).map_err(bad)?;
    let tris = triangles_of(&t.kept);
    if tris.is_empty() {
        return Err(format!("{key:016X} {name}: bound decoded but no triangles"));
    }
    let mm = |k: usize, f: fn(f64, f64) -> f64| tris.iter().flat_map(|t| t.iter().map(move |v| v[k])).reduce(f).unwrap();
    let lo = [mm(0, py_min), mm(1, py_min), mm(2, py_min)];
    let hi = [mm(0, py_max), mm(1, py_max), mm(2, py_max)];
    let mut rails = find_rails(&t.kept, lo[2], hi[2]);
    if cls == "prop" {
        if let Some((ridge, width)) = ridge_rail(&tris, lo[2], hi[2]) {
            // the top's own edges (a few cm either side of the ridge) would make parallel twin rails
            let u = norm0(sub(ridge[1], ridge[0]));
            let near_ridge = |c: &[V3; 2]| {
                let v = norm0(sub(c[1], c[0]));
                let w = sub(mulv(add(c[0], c[1]), 0.5), ridge[0]);
                dot(u, v).abs() > 0.98 && length(sub(w, mulv(u, dot(w, u)))) < py_max(0.12, width)
            };
            rails = std::iter::once(ridge).chain(rails.into_iter().filter(|c| !near_ridge(c))).collect();
        }
    }
    let mat = material_for(name, cls);
    let io = |e: std::io::Error| format!("{key:016X} {name}: FAILED {e}");
    let n = write_svwc(&out.join(format!("{key:016X}.svwc")), &tris, mat).map_err(io)?;
    let mut rl = vec![format!("# {name} model-space grind lips: ax ay az bx by bz")];
    rl.extend(rails.iter().map(|r| format!("{:.4} {:.4} {:.4} {:.4} {:.4} {:.4}", r[0][0], r[0][1], r[0][2], r[1][0], r[1][1], r[1][2])));
    std::fs::write(out.join(format!("{key:016X}.rails")), crlf(&rl)).map_err(io)?;
    let types: Vec<String> = counts.iter().map(|(k, v)| format!("{k}:{v}")).collect();
    let line = format!(
        "{key:016X} {name:<24} {cls:<7} {npieces:>4} pieces (types {}; kept {}, {} envelope, {} tiny, {} inside others) | {:>5} -> {n:>4} tris (cluster {:.3} m) | {:>2} rails | bbox ({:.2} {:.2} {:.2}) ({:.2} {:.2} {:.2}) | mat {mat} | {:.0} ms",
        types.join(","),
        t.kept.len(),
        t.env,
        t.small,
        t.contained,
        t.before,
        t.cell,
        rails.len(),
        lo[0],
        lo[1],
        lo[2],
        hi[0],
        hi[1],
        hi[2],
        t0.elapsed().as_secs_f64() * 1000.0
    );
    let _ = t.total;
    let mut row = vec![format!("{key:016X}"), format!("{:08x}", key & 0xFFFF_FFFF), name.into(), cls.into(), t.before.to_string(), n.to_string(), t.kept.len().to_string(), rails.len().to_string()];
    row.extend(lo.iter().chain(hi.iter()).map(|v| format!("{v:.4}")));
    row.push(arch.into());
    Ok(Built { row: row.join("\t"), line })
}

enum Item {
    Missing(u64),
    Keep(String),
    Job { key: u64, name: String, arch: String, cls: String },
}

pub fn run(game: &Game, opts: &Opts, log: &Log, prog: &Progress) -> Result<()> {
    let t0 = std::time::Instant::now();
    let out = &opts.out;
    std::fs::create_dir_all(out)?;
    log.line(&format!("vise-skate-gen entity-bounds -> {} (budget {BUDGET} triangles, rails >= {RAIL_MIN:.2} m)", out.display()));
    prog.report(0.0, "opening the archives");
    let archives = game.archives(&[])?;
    // fragment_index: name64 of the name -> (name, archive), the first of `vicerpf find <game> *.zft` wins
    let mut idx: HashMap<u64, (String, String)> = HashMap::new();
    for p in find(game, &archives, "*.zft") {
        if !p.ends_with(".zft") {
            continue;
        }
        let (arch, name) = p.rsplit_once('/').unwrap();
        let name = &name[..name.len() - 4];
        idx.entry(vicerpf_core::hash::name64(name)).or_insert_with(|| (name.to_string(), arch.to_string()));
    }
    log.line(&format!("{} fragment names indexed", idx.len()));
    let mut want: HashMap<u64, String> = HashMap::new(); // key64 -> class
    let mut marked: Vec<u64> = Vec::new();
    let mpath = out.join("marked.tsv");
    if mpath.exists() {
        let txt = String::from_utf8_lossy(&std::fs::read(&mpath)?).into_owned();
        for line in txt.lines() {
            let f0 = line.split('\t').next().unwrap_or("");
            if !f0.is_empty() && !f0.starts_with('#') {
                if let Some(k) = hex(f0) {
                    if !marked.contains(&k) {
                        marked.push(k);
                    }
                }
            }
        }
        log.line(&format!("{} models marked solid in {}", marked.len(), mpath.display()));
    }
    let wanted = out.join("wanted.txt");
    if wanted.exists() {
        for line in std::fs::read_to_string(&wanted)?.lines() {
            let f: Vec<&str> = line.split_whitespace().collect();
            if !f.is_empty() && !f[0].starts_with('#') {
                if let Some(k) = hex(f[0]) {
                    want.insert(k, f.get(1).copied().unwrap_or("").to_string());
                }
            }
        }
        log.line(&format!("{} models from {}", want.len(), wanted.display()));
    }
    for (&k, (name, arch)) in &idx {
        let base = arch.rsplit('/').next().unwrap();
        if opts.vehicles && base.starts_with("vehicles_") && !name.contains('_') {
            want.entry(k).or_insert_with(|| "vehicle".into());
        }
        let lower = name.to_lowercase();
        if (PROP_ARCHIVES.contains(&base) || PROP_WORDS.iter().any(|w| lower.contains(w)))
            && !arch.contains("/vehicles/")
            && !["_hi", "_mid", "_lod"].iter().any(|s| name.ends_with(s))
            && matches!(want.get(&k).map(String::as_str).unwrap_or("object"), "" | "object")
        {
            want.insert(k, "prop".into()); // a prop-set model the plugin listed as 'object' is a prop
        }
    }
    for &k in &marked {
        want.insert(k, "prop".into());
    }
    let ipath = out.join("index.tsv");
    let mut old: HashMap<u64, String> = HashMap::new();
    let mut stale = false; // templates of an older decoder: rebuilt, not kept
    if ipath.exists() {
        let txt = std::fs::read_to_string(&ipath)?;
        stale = !txt.lines().next().unwrap_or("").contains(DECODER);
        if stale {
            log.line(&format!("{} is from an older decoder (no '{DECODER}' in its header): every template is rebuilt", ipath.display()));
        }
        for line in txt.lines() {
            let f: Vec<&str> = line.split('\t').collect();
            if !line.starts_with('#') && f.len() > 3 {
                if let Some(k) = hex(f[0]) {
                    old.insert(k, line.to_string());
                }
            }
        }
    }
    let mut keys: Vec<u64> = want.keys().copied().collect();
    keys.sort_unstable();
    let items: Vec<Item> = keys
        .iter()
        .map(|&key| {
            let Some((name, arch)) = idx.get(&key) else { return Item::Missing(key) };
            let w = &want[&key];
            let cls = if !w.is_empty() { w.clone() } else if arch.contains("/vehicles/") { "vehicle".into() } else { "prop".into() };
            let old_cls = old.get(&key).map(|l| l.split('\t').nth(3).unwrap_or("").to_string()).unwrap_or_default();
            if old.contains_key(&key) && out.join(format!("{key:016X}.svwc")).exists() && !opts.force && !stale && old_cls == cls {
                return Item::Keep(old[&key].clone()); // a class change rebuilds
            }
            Item::Job { key, name: name.clone(), arch: arch.clone(), cls }
        })
        .collect();
    let by_label: HashMap<&str, &Archive> = archives.iter().map(|a| (a.label.as_str(), a)).collect();
    let njobs = items.iter().filter(|i| matches!(i, Item::Job { .. })).count();
    let done = AtomicUsize::new(0);
    let results: Vec<Option<(Vec<String>, Result<Built, String>)>> = items
        .par_iter()
        .map(|it| {
            let Item::Job { key, name, arch, cls } = it else { return None };
            let mut lines = Vec::new();
            let file = format!("{name}.zft");
            let bytes = by_label.get(arch.as_str()).and_then(|a| {
                let e = a.entries.iter().filter(|e| glob(&file, &game.name(e))).last()?;
                a.read(&game.exe, e).ok()
            });
            let r = match bytes {
                Some(b) => build(&b, *key, name, arch, cls, out, &mut lines),
                None => Err(format!("{key:016X} {name}: FAILED cannot read {file} from {arch}")),
            };
            let d = done.fetch_add(1, Ordering::Relaxed) + 1;
            prog.report_n(d, njobs, 5.0, 100.0, &format!("models {d} / {njobs}"));
            Some((lines, r))
        })
        .collect();
    let (mut ok, mut skipped, mut failed, mut missing) = (0, 0, 0, 0);
    let mut rows: Vec<String> = Vec::new();
    let mut lows: Vec<(u32, Vec<String>)> = Vec::new();
    for (it, res) in items.iter().zip(results) {
        match it {
            Item::Missing(key) => {
                missing += 1;
                log.line(&format!("{key:016X}: no fragment named by this key (a ped, a drawable-only prop, or not a .zft)"));
            }
            Item::Keep(row) => {
                rows.push(row.clone());
                skipped += 1;
            }
            Item::Job { key, name, .. } => {
                let (lines, r) = res.unwrap();
                lines.iter().for_each(|l| log.line(l));
                match r {
                    Ok(b) => {
                        log.line(&b.line);
                        let low = (*key & 0xFFFF_FFFF) as u32;
                        match lows.iter_mut().find(|x| x.0 == low) {
                            Some(x) => x.1.push(name.clone()),
                            None => lows.push((low, vec![name.clone()])),
                        }
                        rows.push(b.row);
                        ok += 1;
                    }
                    Err(e) => {
                        log.line(&e);
                        failed += 1;
                    }
                }
            }
        }
    }
    let done_keys: HashSet<u64> = rows.iter().filter_map(|r| hex(r.split('\t').next().unwrap())).collect();
    rows.extend(old.iter().filter(|(k, _)| !want.contains_key(k) && !done_keys.contains(k)).map(|(_, l)| l.clone())); // --marked-only keeps the rest
    rows.sort();
    let mut lines = vec![format!("# key64\tlow32\tname\tclass\ttris_before\ttris\tpieces\trails\tlo.x\tlo.y\tlo.z\thi.x\thi.y\thi.z\tarchive\t{DECODER}")];
    lines.extend(rows);
    std::fs::write(&ipath, crlf(&lines))?;
    // model names for the plugin's aim cursor / logs
    let mut nkeys: Vec<u64> = want.keys().chain(marked.iter()).copied().collect::<HashSet<_>>().into_iter().collect();
    nkeys.sort_unstable();
    let mut names = vec!["# key64\tname (gen_skate_entity_bounds.py: wanted + marked + prop set)".to_string()];
    names.extend(nkeys.iter().filter_map(|k| idx.get(k).map(|(n, _)| format!("{k:016X}\t{n}"))));
    std::fs::write(out.join("names.tsv"), crlf(&names))?;
    if opts.placements.exists() {
        log.line(&format!("bridges.tsv: {} bridge placements", write_bridges(&opts.placements, &idx, out)?));
    } else {
        log.line(&format!("WARNING: no {}: no bridges.tsv (run placement-index first); the plugin finds bridges by its prop scan only", opts.placements.display()));
    }
    for (low, n) in &lows {
        if n.len() > 1 {
            log.line(&format!("WARNING: low32 {low:08x} shared by {n:?} (the runtime keys templates by the low 32 bits)"));
        }
    }
    log.line(&format!(
        "done: {ok} written, {skipped} kept from the last run, {failed} failed, {missing} keys without a fragment; index {}; {:.1} s",
        ipath.display(),
        t0.elapsed().as_secs_f64()
    ));
    prog.report(100.0, "entity bounds done");
    Ok(())
}
