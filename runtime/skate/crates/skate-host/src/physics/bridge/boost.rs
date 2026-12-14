// Modified by xdyujx for GTA VI (vise-skate), 2026-12-09: new file, SK8V overlay patch 0050 (velocity boost; GTA VI port); 2026-12-14: carry into the air COM seed, KnownAir / rails, 60 m/s cap, errors passed up. Apache-2.0, see runtime/NOTICE.
//! SkateV velocity boost (overlay patch 0050; GTA VI port, 2026-12-09).
//!
//! A host-requested one-shot velocity change (Skate world, m/s). `frame`
//! applies it after every state's own velocity writes and forces and right
//! before the shared solve, to the board's seven bodies and the skater's
//! skeleton parts alike (the skater stays on the deck). The solver, the
//! contacts and the state selector then see ordinary motion: an upward change
//! on the ground lifts the wheels off, and the selector's own
//! `!colliding && off_ground` rule enters PhysicsAir the way a ramp lip does,
//! launching the trajectory from the boosted board velocity.
//!
//! The board's retained post-physics velocities get the same change, so the
//! next acceleration sample does not read the boost as an impact.
use super::Session;
use super::super::{GamePhysics, SkaterRuntime};
use skate_core::player::state::PhysicalStateId;

/// A request older than this many ticks when it could first apply is dropped
/// (a state without the shared solve, e.g. climbing, ran meanwhile).
const MAX_AGE_TICKS: u64 = 30;

#[derive(Clone, Copy, Debug)]
pub struct VelocityBoost {
    /// Skate world (Y up), m/s.
    pub delta: [f32; 3],
    /// Apply only while at least one wheel touches the ground.
    pub wheel_contact_only: bool,
    pub queued_tick: u64,
}

#[derive(Clone, Debug, Default)]
pub struct VelocityBoostReport {
    pub tick: u64,
    pub applied: bool,
    /// Why it was not applied (empty when applied).
    pub reason: &'static str,
    pub state: String,
    pub delta: [f32; 3],
    /// Deck linear velocity before / after the change (Skate world).
    pub deck_before: [f32; 3],
    pub deck_after: [f32; 3],
    pub wheel_contacts: u8,
    /// The air state's centre-of-mass trajectory got the change too.
    pub com_trajectory: bool,
}

impl Session {
    /// Queue `delta` (Skate world, m/s) for the next tick; replaces a pending
    /// request. False (nothing queued) for a non-finite delta.
    pub fn queue_velocity_boost(&mut self, delta: [f32; 3], wheel_contact_only: bool) -> bool {
        if !delta.iter().all(|v| v.is_finite()) {
            return false;
        }
        self.skater.skatev_boost = Some(VelocityBoost {
            delta,
            wheel_contact_only,
            queued_tick: self.physics.ticks,
        });
        true
    }
    /// What the last request did, once it was applied or dropped.
    pub fn take_velocity_boost_report(&mut self) -> Option<VelocityBoostReport> {
        self.skater.skatev_boost_report.take()
    }
}

/// A ground boost older than this many ticks no longer reaches a PhysicsAir COM seed.
const CARRY_TICKS: u64 = 12;

/// 2026-12-14: PhysicsAir seeds its centre-of-mass trajectory from the animation
/// reckoning velocity (Processed 608), which a ground boost never reaches. When no
/// landing is predicted (a high boost jump) the board is then driven to that seed
/// and the boost is lost (25 m/s up became -24.6 m/s the next tick). `seed` plus
/// the fresh ground boost, consumed once.
pub(crate) fn com_seed(carry: &mut Option<([f32; 3], u64)>, tick: u64, mut seed: [f32; 4]) -> [f32; 4] {
    if let Some((d, at)) = carry.take()
        && tick.saturating_sub(at) <= CARRY_TICKS
    {
        for i in 0..3 {
            seed[i] += d[i];
        }
    }
    seed
}

/// States where the board rolls or flies freely (no rail, bail, off-board
/// or scripted motion that would overwrite or fight the change).
fn free_riding(state: PhysicalStateId) -> bool {
    matches!(
        state,
        PhysicalStateId::PhysicsGround
            | PhysicalStateId::SlideGround
            | PhysicalStateId::RevertGround
            | PhysicalStateId::PhysicsAir
    )
}

/// 2026-12-14 (user): on a rail the horizontal part of a boost goes along the rail (the grind speeds up and stays on
/// it); the vertical part is kept (a jump boost pops off the rail).
pub fn along_rail(d: [f32; 3], rail: [f32; 4]) -> [f32; 3] {
    let n = (rail[0] * rail[0] + rail[1] * rail[1] + rail[2] * rail[2]).sqrt();
    if !(n > 1e-3) {
        return [0.0, d[1], 0.0];
    }
    let u = [rail[0] / n, rail[1] / n, rail[2] / n];
    let a = d[0] * u[0] + d[2] * u[2];
    [a * u[0], a * u[1] + d[1], a * u[2]]
}

/// 2026-12-14 (review): air boosts with cooldown 0 could stack without limit (tunnelling, past the 61.9 m/s wipeout).
const MAX_DECK_SPEED: f32 = 60.0;

/// The boost would take the deck above `MAX_DECK_SPEED` and faster than it already is (slowing down is always allowed).
pub fn over_speed_cap(v: [f32; 3], d: [f32; 3]) -> bool {
    let len = |a: [f32; 3]| (a[0] * a[0] + a[1] * a[1] + a[2] * a[2]).sqrt();
    let after = len([v[0] + d[0], v[1] + d[1], v[2] + d[2]]);
    after > MAX_DECK_SPEED && after > len(v)
}

pub(crate) fn apply(physics: &mut GamePhysics, skater: &mut SkaterRuntime) -> Result<(), String> {
    let Some(mut boost) = skater.skatev_boost.take() else { return Ok(()) };
    let mut state = skater.player_state.current();
    let deck = skate_core::physics::board::BodyId::Deck.index();
    let v = physics.board.bodies()[deck].rates.linear_velocity;
    let wheels = physics.riding.ground.wheel_contact_count;
    let mut report = VelocityBoostReport {
        tick: physics.ticks,
        state: format!("{state:?}"),
        delta: boost.delta,
        deck_before: [v.x, v.y, v.z],
        deck_after: [v.x, v.y, v.z],
        wheel_contacts: wheels,
        ..Default::default()
    };
    report.reason = if physics.ticks.saturating_sub(boost.queued_tick) > MAX_AGE_TICKS {
        "expired (no solve tick since the request)"
    } else if !(free_riding(state) || state == PhysicalStateId::KnownAir || state.is_grind()) {
        "state is not riding, in the air or grinding (bail, off board, animated or scripted)"
    } else if boost.wheel_contact_only && wheels == 0 {
        "no wheel contact"
    } else {
        ""
    };
    if report.reason.is_empty() && state.is_grind() {
        match skater.grind.rail_direction() {
            Some(rail) => boost.delta = along_rail(boost.delta, rail),
            None => report.reason = "grind without a rail direction",
        }
        report.delta = boost.delta;
    }
    if report.reason.is_empty() && over_speed_cap(report.deck_before, boost.delta) {
        report.reason = "deck speed would pass the 60 m/s boost cap";
    }
    // 2026-12-14 (user): KnownAir drives the board along its selected trajectory, which would undo the change: back to
    // PhysicsAir, which flies the boosted velocity and predicts a new landing next tick.
    if report.reason.is_empty() && state == PhysicalStateId::KnownAir {
        skater.trajectory.selector.reset();
        // A failed force can leave the transition half done (state published, enter not run): stop the tick like every
        // other transition does.
        if let Err(e) = super::super::player_state::force(physics, skater, PhysicalStateId::PhysicsAir) {
            report.reason = "KnownAir -> PhysicsAir failed";
            skater.skatev_boost_report = Some(report);
            return Err(format!("velocity boost: KnownAir -> PhysicsAir: {e}"));
        }
        state = PhysicalStateId::PhysicsAir;
    }
    if report.reason.is_empty() {
        let [dx, dy, dz] = boost.delta;
        for body in physics.board.bodies_mut() {
            body.rates.linear_velocity.x += dx;
            body.rates.linear_velocity.y += dy;
            body.rates.linear_velocity.z += dz;
        }
        for previous in &mut physics.riding.ground.previous_velocities {
            previous.x += dx;
            previous.y += dy;
            previous.z += dz;
        }
        skate_core::player::wipeout_state::body::add_velocity(&mut skater.skeleton, [dx, dy, dz, 0.0]);
        if state == PhysicalStateId::PhysicsAir {
            let air = &mut skater.air_state;
            if air.use_centre_of_mass_velocity {
                let t = &mut air.centre_of_mass_trajectory.velocity;
                t[0] += dx;
                t[1] += dy;
                t[2] += dz;
                report.com_trajectory = true;
            }
            // Re-predict the landing from the new velocity on the next tick.
            air.trajectory_query_countdown = 0;
        }
        // A COM seed taken later (no landing predicted) reads the unboosted reckoning: see com_seed.
        skater.skatev_boost_carry = (!report.com_trajectory).then_some((boost.delta, physics.ticks));
        let v = physics.board.bodies()[deck].rates.linear_velocity;
        report.deck_after = [v.x, v.y, v.z];
        report.applied = true;
    }
    skater.skatev_boost_report = Some(report);
    Ok(())
}
