// Modified by xdyujx for GTA VI (vise-skate), 2026-12-09: new file, tests of sv_add_velocity (GTA VI port; Apache-2.0, see NOTICE); 2026-12-14: 25 m/s jump test.
//! Velocity boost (sv_add_velocity, overlay patch 0050; GTA VI port 2026-12-09)
//! on a live Skate session over flat ground. Needs the converted Skate data:
//! SKATEV_DATA_ROOT=<dir>\assets cargo test --release -p skatev-runtime
//! boost -- --ignored --nocapture
use skate_host::bridge::{Controls, Session};

const A: u16 = 0x1000;

fn data_root() -> Option<std::path::PathBuf> {
    let root = std::env::var_os("SKATEV_DATA_ROOT")?;
    Some(root.into())
}

/// A 400 m square at y = 0, wound counterclockwise seen from +Y.
fn flat() -> Vec<[[f32; 3]; 3]> {
    let l = 200.0;
    vec![
        [[-l, 0.0, -l], [-l, 0.0, l], [l, 0.0, l]],
        [[-l, 0.0, -l], [l, 0.0, l], [l, 0.0, -l]],
    ]
}

struct Sample {
    state: String,
    v: [f32; 3],
    deck_y: f32,
}
fn sample(s: &Session) -> Sample {
    let p = s.pose();
    Sample { state: p.state, v: p.velocity.to_array(), deck_y: s.deck().0[1] }
}
fn horizontal(v: [f32; 3]) -> f32 {
    v[0].hypot(v[2])
}

/// Ride: push with A for `push` ticks, then roll `roll` ticks.
fn ride(s: &mut Session, push: u32, roll: u32) {
    for i in 0..push {
        // tap A: down 6 ticks, up 6 ticks
        let buttons = if i % 12 < 6 { A } else { 0 };
        s.tick(Controls { buttons, ..Default::default() }).unwrap();
    }
    for _ in 0..roll {
        s.tick(Controls::default()).unwrap();
    }
}

fn session(root: &std::path::Path) -> Session {
    let mut s = Session::new(root, flat(), Vec::new(), [0.0, 0.0, 0.0], 0.0).unwrap();
    s.activate([0.0, 0.0, 0.0], 0.0).unwrap();
    s
}

#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn speed_boost_adds_horizontal_speed_on_the_ground() {
    let Some(root) = data_root() else { return eprintln!("SKATEV_DATA_ROOT unset: skipped") };
    let mut s = session(&root);
    ride(&mut s, 120, 30);
    let before = sample(&s);
    eprintln!("before: {} v {:?} horizontal {:.2}", before.state, before.v, horizontal(before.v));
    assert_eq!(before.state, "PhysicsGround");
    let h = horizontal(before.v);
    assert!(h > 1.0, "the push must get the board rolling ({h:.2} m/s)");
    let dir = [before.v[0] / h, 0.0, before.v[2] / h];
    assert!(s.queue_velocity_boost([dir[0] * 6.0, 0.0, dir[2] * 6.0], true));
    s.tick(Controls::default()).unwrap();
    let report = s.take_velocity_boost_report().expect("report");
    eprintln!("report: {report:?}");
    assert!(report.applied, "{}", report.reason);
    for t in [1u32, 10, 30, 60] {
        let a = sample(&s);
        eprintln!("+{t}: {} v {:?} horizontal {:.2}", a.state, a.v, horizontal(a.v));
        if t == 10 {
            assert!(horizontal(a.v) > h + 4.0, "speed after 10 ticks {:.2} vs {h:.2} before", horizontal(a.v));
        }
        let next = [10u32, 30, 60, 61].iter().find(|n| **n > t).copied().unwrap();
        for _ in t..next {
            s.tick(Controls::default()).unwrap();
        }
    }
}

#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn jump_boost_launches_from_the_ground_higher_than_an_ollie() {
    let Some(root) = data_root() else { return eprintln!("SKATEV_DATA_ROOT unset: skipped") };
    let (rise, s, states) = jump(&root, 5.0, 180);
    // 5 m/s up: v^2 / 2g ~ 1.27 m ballistic; an ollie measured +0.57 m in game.
    assert!(rise > 0.9, "deck rose only {rise:.3} m");
    assert!(s.pose().state != "WipeoutGround", "bailed: {states:?}");
}

/// 2026-12-14: at 25 m/s no landing is predicted, PhysicsAir falls back to its
/// centre-of-mass trajectory, and that seed used to drop the boost (+0.41 m, bail).
#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn jump_boost_25_keeps_its_height_in_the_com_fallback() {
    let Some(root) = data_root() else { return eprintln!("SKATEV_DATA_ROOT unset: skipped") };
    let (rise, _, _) = jump(&root, 25.0, 420);
    // 25 m/s up: v^2 / 2g ~ 32 m ballistic.
    assert!(rise > 20.0, "deck rose only {rise:.3} m");
}

/// Ride, boost `up` m/s straight up, watch `ticks`: (deck peak rise, session, states).
fn jump(root: &std::path::Path, up: f32, ticks: u32) -> (f32, Session, Vec<String>) {
    let mut s = session(root);
    ride(&mut s, 60, 30);
    let before = sample(&s);
    eprintln!("before: {} v {:?} deck y {:.3}", before.state, before.v, before.deck_y);
    assert_eq!(before.state, "PhysicsGround");
    assert!(s.queue_velocity_boost([0.0, up, 0.0], true));
    let mut peak = before.deck_y;
    let mut states = Vec::new();
    let mut landed_at = None;
    for t in 1..=ticks {
        s.tick(Controls::default()).unwrap();
        if t == 1 {
            let report = s.take_velocity_boost_report().expect("report");
            eprintln!("report: {report:?}");
            assert!(report.applied, "{}", report.reason);
        }
        let a = sample(&s);
        peak = peak.max(a.deck_y);
        if states.last() != Some(&a.state) {
            eprintln!("+{t}: {} v {:?} deck y {:+.3}", a.state, a.v, a.deck_y - before.deck_y);
            states.push(a.state.clone());
        }
        if t > 5 && landed_at.is_none() && a.state == "PhysicsGround" && states.len() > 1 {
            landed_at = Some(t);
        }
    }
    let rise = peak - before.deck_y;
    eprintln!("states {states:?}; deck peak {rise:+.3} m; back on the ground at +{landed_at:?} ticks");
    assert!(states.iter().any(|s| s == "PhysicsAir"), "never left the ground: {states:?}");
    (rise, s, states)
}

/// 2026-12-14: on a rail the horizontal part goes along the rail (either way along it), the vertical part is kept.
#[test]
fn along_rail_keeps_the_grind_on_the_rail_and_the_pop() {
    use skate_host::bridge::boost::along_rail;
    let close = |a: [f32; 3], b: [f32; 3]| a.iter().zip(b).all(|(x, y)| (x - y).abs() < 1e-4);
    // a speed boost slightly off a rail along +x: all of it along the rail
    let d = along_rail([6.0, 0.0, 0.5], [2.0, 0.0, 0.0, 0.0]);
    assert!(close(d, [6.0, 0.0, 0.0]), "{d:?}");
    // a rail pointing against the travel still speeds the travel up
    let d = along_rail([6.0, 0.0, 0.0], [-1.0, 0.0, 0.0, 0.0]);
    assert!(close(d, [6.0, 0.0, 0.0]), "{d:?}");
    // a sloped rail (45 deg): the push follows the slope
    let s = std::f32::consts::FRAC_1_SQRT_2;
    let d = along_rail([4.0, 0.0, 0.0], [s, s, 0.0, 0.0]);
    assert!(close(d, [2.0, 2.0, 0.0]), "{d:?}");
    // a jump boost on a rail: straight up, unchanged
    let d = along_rail([0.0, 25.0, 0.0], [0.0, 0.0, 1.0, 0.0]);
    assert!(close(d, [0.0, 25.0, 0.0]), "{d:?}");
    // no rail direction: only the vertical part
    assert!(close(along_rail([3.0, 1.0, 3.0], [0.0; 4]), [0.0, 1.0, 0.0]));
}

/// 2026-12-14 (user): a jump boost in the air (KnownAir after a 5 m/s jump) goes higher than the jump alone (+1.34 m).
#[test]
#[ignore = "needs the converted Skate data (SKATEV_DATA_ROOT)"]
fn jump_boost_in_the_air_adds_height() {
    let Some(root) = data_root() else { return eprintln!("SKATEV_DATA_ROOT unset: skipped") };
    let mut s = session(&root);
    ride(&mut s, 60, 30);
    let start = sample(&s).deck_y;
    assert!(s.queue_velocity_boost([0.0, 5.0, 0.0], true));
    let mut peak = start;
    let mut boosted = false;
    let mut forced = false;
    for t in 1..=300u32 {
        s.tick(Controls::default()).unwrap();
        if let Some(r) = s.take_velocity_boost_report() {
            eprintln!("+{t}: report {r:?}");
            assert!(r.applied, "{}", r.reason);
            // the second boost went through the forced KnownAir -> PhysicsAir path
            forced |= boosted && r.state == "KnownAir";
        }
        let a = sample(&s);
        peak = peak.max(a.deck_y);
        if !boosted && a.state == "KnownAir" {
            eprintln!("+{t}: {} v {:?} deck y {:+.3}: second boost, 10 m/s up, no wheel contact", a.state, a.v, a.deck_y - start);
            assert!(s.queue_velocity_boost([0.0, 10.0, 0.0], false));
            boosted = true;
        }
    }
    let rise = peak - start;
    eprintln!("air boost: deck peak {rise:+.3} m, ends in {}", s.pose().state);
    assert!(boosted, "never reached KnownAir");
    assert!(forced, "the second boost was not applied in KnownAir");
    // 5 m/s then +10 m/s near the start of the arc: measured +11.4 m; > 8 fails if a good part of the 10 m/s is lost
    assert!(rise > 8.0, "deck rose only {rise:.3} m");
}

/// 2026-12-14 (review): stacked air boosts stop at a 60 m/s deck speed; slowing down is always allowed.
#[test]
fn boost_speed_cap() {
    use skate_host::bridge::boost::over_speed_cap;
    assert!(!over_speed_cap([0.0, 0.0, 0.0], [0.0, 40.0, 0.0]));
    assert!(!over_speed_cap([10.0, 25.0, 0.0], [0.0, 25.0, 0.0]));
    assert!(over_speed_cap([0.0, 45.0, 0.0], [0.0, 25.0, 0.0]));
    assert!(over_speed_cap([50.0, 0.0, 0.0], [0.0, 40.0, 0.0]));
    // already over the cap (a long fall): a boost that slows it is fine, one that adds is not
    assert!(!over_speed_cap([0.0, -70.0, 0.0], [0.0, 25.0, 0.0]));
    assert!(over_speed_cap([0.0, 70.0, 0.0], [0.0, 1.0, 0.0]));
}
