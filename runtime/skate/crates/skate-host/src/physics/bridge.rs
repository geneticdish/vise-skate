// Modified for vise-skate: configurable ride physics and animation timing.
// Modified by xdyujx for GTA VI (vise-skate), 2026-12-09: SK8V overlay patch 0050 (velocity boost; GTA VI port); collision_shapes (debug view); WORLD_COLLISION (diagnostic switches; 2026-12-10 bit 2, body vs moving host bodies only). Apache-2.0, see runtime/NOTICE.
use super::{GamePhysics, PlayerControls, SkaterRuntime};
pub use super::skater::SkatevLaunch;
use crate::{camera::CameraRuntime, graph_runtime::StockGraphs, input::ControllerInput};
use bevy::prelude::*;
use skate_data::skate_map::{Collision, Geometry, Rail, SkateMap};
use std::path::Path;
pub mod air;
pub mod bail;
pub mod skitch;
pub mod hom;
pub mod hud;
pub mod lips;
pub mod difficulty;
pub mod camera_type;
pub mod gestures;
pub mod preferences;
pub mod boost;
pub use super::host_bodies::{CHARACTER_GROUP, HostBody, HostImpactLog, HostImpulse, VEHICLE_GROUP};

/// Synthetic HOST regression for the shared moving-entity query boundary.
/// Does not load retail assets or alter a live session.
pub fn verify_dynamic_queries() {
    super::offboard::contact_toolkit::verify_dynamic_queries();
}

/// SkateV debug view (GTA VI port, 2026-12-09): one world-collision primitive
/// of the board or the skater, Skate space (`Session::collision_shapes`).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct CollisionShape {
    /// 0 sphere, 1 capsule, 2 rounded box, 3 triangle.
    pub kind: u8,
    /// 0 board, 1 skater.
    pub owner: u8,
    /// Sphere / capsule radius, box rounding, triangle fatness.
    pub radius: f32,
    /// Centre; triangle: vertex a.
    pub center: [f32; 3],
    /// Capsule: [0] = unit axis; box: basis columns; triangle: [0], [1] = vertices b, c.
    pub axes: [[f32; 3]; 3],
    /// Box half extents; capsule: [half_length, 0, 0].
    pub half_extents: [f32; 3],
}

/// SkateV diagnostics (GTA VI port, 2026-12-09, `sv_set_world_collision`):
/// which volumes meet the world. Bit 0: skater body parts; bit 1: board deck
/// and trucks (wheels always). Bit 2 (2026-12-10): with bit 0 off, the skater
/// body still meets moving host bodies (cars, props), not the static world.
/// 3 = retail; not saved.
pub static WORLD_COLLISION: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(3);

/// Drops the volumes `WORLD_COLLISION` switches off from a world query
/// (the solve's world queries and the debug view only; board-skater and
/// remote-actor contacts keep every volume).
pub(super) fn retain_world_collision(volumes: &mut Vec<skate_core::physics::board_world::BoardWorldVolume>) {
    let mask = WORLD_COLLISION.load(std::sync::atomic::Ordering::Relaxed);
    volumes.retain(|v| meets_world(v.body, mask));
}

/// Keeps the volumes that meet only moving host bodies (bit 2, bit 0 off).
pub(super) fn retain_dynamic_only(volumes: &mut Vec<skate_core::physics::board_world::BoardWorldVolume>) {
    let mask = WORLD_COLLISION.load(std::sync::atomic::Ordering::Relaxed);
    volumes.retain(|v| meets_dynamic_only(v.body, mask));
}

fn meets_dynamic_only(body: skate_core::physics::board_step::CollisionBody, mask: u32) -> bool {
    !matches!(body, skate_core::physics::board_step::CollisionBody::Board(_)) && mask & 5 == 4
}

fn meets_world(body: skate_core::physics::board_step::CollisionBody, mask: u32) -> bool {
    use skate_core::physics::{board::BodyId, board_step::CollisionBody};
    match body {
        CollisionBody::Board(BodyId::Deck | BodyId::FrontTruck | BodyId::BackTruck) => mask & 2 != 0,
        CollisionBody::Board(_) => true,
        _ => mask & 1 != 0,
    }
}

#[test]
fn world_collision_switches_keep_the_wheels() {
    use skate_core::physics::{board::BodyId, board_step::CollisionBody};
    for mask in 0..8 {
        assert!(meets_world(CollisionBody::Board(BodyId::LeftBackWheel), mask));
        assert_eq!(meets_world(CollisionBody::Board(BodyId::Deck), mask), mask & 2 != 0);
        assert_eq!(meets_world(CollisionBody::Board(BodyId::FrontTruck), mask), mask & 2 != 0);
        assert_eq!(meets_world(CollisionBody::Attached(3), mask), mask & 1 != 0);
        // bit 2: body parts the static world skips still meet cars; never the board
        assert_eq!(meets_dynamic_only(CollisionBody::Attached(3), mask), mask & 5 == 4);
        assert!(!meets_dynamic_only(CollisionBody::Board(BodyId::Deck), mask));
    }
}

#[derive(Clone, Copy, Default)]
pub struct Controls {
    pub buttons: u16,
    pub triggers: [u8; 2],
    pub left: [i16; 2],
    pub right: [i16; 2],
}
pub struct Session {
    base_gravity: skate_core::math::Vector3,
    physics: GamePhysics,
    skater: SkaterRuntime,
    controls: PlayerControls,
    graphs: StockGraphs,
    input: ControllerInput,
    camera: CameraRuntime,
    markers: crate::session_marker::Runtime,
    audio_settings: audio::Settings,
    /// SkateV skitching: per grab line tag, the model height the line was
    /// raised to (kept while that line is held).
    grab_heights: std::collections::HashMap<u32, f32>,
}
pub struct Pose {
    pub root: Mat4,
    pub bones: Vec<Mat4>,
    pub names: Vec<String>,
    pub camera: Option<(Vec3, Mat3, f32)>,
    pub velocity: Vec3,
    pub tick: u64,
    pub state: String,
}
impl Session {
    pub fn new(
        root: &Path,
        triangles: Vec<[[f32; 3]; 3]>,
        rails: Vec<Vec<[f32; 3]>>,
        spawn: [f32; 3],
        heading: f32,
    ) -> Result<Self, String> {
        Self::new_tagged(root, triangles, Vec::new(), rails, spawn, heading)
    }

    /// As `new`, with a tag per collision triangle (see `NO_GRIND_TAG`).
    pub fn new_tagged(
        root: &Path,
        triangles: Vec<[[f32; 3]; 3]>,
        tags: Vec<u32>,
        rails: Vec<Vec<[f32; 3]>>,
        spawn: [f32; 3],
        heading: f32,
    ) -> Result<Self, String> {
        let started = std::time::Instant::now();
        eprintln!("IW4L_SKATE_LOAD begin");
        skate_data::input_config::StockGameplayConfig::load(root).map_err(|e| e.to_string())?;
        let assets = skate_data::GameAssets::load(root).map_err(|e| e.to_string())?;
        let graphs = StockGraphs::load(root, &assets)?;
        let map = collision_map(triangles, tags, rails, spawn, heading);
        eprintln!("IW4L_SKATE_LOAD graphs {}ms", started.elapsed().as_millis());
        let physics = GamePhysics::load_with_map(root, Some(&map))?;
        eprintln!(
            "IW4L_SKATE_LOAD physics {}ms",
            started.elapsed().as_millis()
        );
        let skater = SkaterRuntime::load(root, &graphs, &physics, "easy")?;
        eprintln!("IW4L_SKATE_LOAD skater {}ms", started.elapsed().as_millis());
        Ok(Self {
            base_gravity: physics.settings.step.simulation.gravity_acceleration,
            physics,
            skater,
            controls: PlayerControls::load(root)?,
            graphs,
            input: ControllerInput::default(),
            camera: CameraRuntime::load(root)?,
            markers: crate::session_marker::Runtime::load(root)?,
            audio_settings: audio::Settings::load(root)?,
            grab_heights: Default::default(),
        })
    }
    /// A builder for collision to swap in later, usable on another thread.
    pub fn collision_builder(&self) -> CollisionBuilder {
        CollisionBuilder {
            material: self.physics.floor_material(),
        }
    }
    /// Swaps in collision built by `collision_builder`: the world the skater
    /// rides, climbs and grinds from the next tick.
    pub fn install_collision(&mut self, prepared: PreparedCollision) -> Result<(), String> {
        self.physics
            .install_world(prepared.world, std::sync::Arc::clone(&prepared.grind))?;
        self.skater.trajectory.bind_grind_world(prepared.grind);
        Ok(())
    }
    pub fn period(&self) -> f32 {
        self.physics.period().as_secs_f32()
    }
    pub fn set_aspect_ratio(&mut self, aspect_ratio: f32) {
        if aspect_ratio.is_finite() && aspect_ratio > 0. {
            self.camera.set_aspect_ratio(aspect_ratio);
        }
    }
    /// Eagerly decode immutable animation banks before a map is ready.
    pub fn preload(root: &Path) -> Result<(), String> {
        crate::skater_animation::AnimationSource::load(root).map(|_| ())
    }
    /// Reuse the complete world and animation session. The original teleport path
    /// resets physical bodies and animation state at the new MW2 position.
    pub fn activate(&mut self, spawn: [f32; 3], heading: f32) -> Result<Pose, String> {
        self.input = ControllerInput::default();
        self.markers.suspend();
        if self.physics.ticks == 0 {
            self.tick(Controls::default())?;
        }
        let mut transform = Mat4::from_rotation_translation(
            Quat::from_rotation_y(heading),
            Vec3::from_array(spawn),
        )
        .to_cols_array_2d();
        transform[3][3] = 0.;
        self.skater.travel_to(transform)?;
        for _ in 0..4 {
            self.tick(Controls::default())?;
        }
        self.input = ControllerInput::default();
        Ok(self.pose())
    }
    /// SkateV: the player's profile stance, applied as the standalone game
    /// applies a profile (customiser apply_preferences -> set_customisation).
    /// 0 = regular, 1 = goofy (the actor's constructed default). Call before
    /// activation; with A pushing, regular gets Skate's normal push.
    pub fn set_natural_stance(&mut self, natural: u32) {
        self.skater.animation.set_natural_stance(natural);
    }
    /// (natural stance, animations mirrored).
    pub fn natural_stance(&self) -> (u32, bool) {
        (self.skater.animation.natural_stance(), self.skater.animation.stance().1)
    }
    pub fn collect(&mut self, frame: InputFrame, dt: f32) {
        self.input.collect(frame.samples);
        self.markers.collect_time(f64::from(dt));
    }
    pub fn suspend_input(&mut self) {
        self.input = ControllerInput::default();
        self.markers.suspend();
    }
    pub fn advance(&mut self) -> Result<(), String> {
        self.input.publish_actions();
        self.advance_published()
    }
    fn advance_published(&mut self) -> Result<(), String> {
        let scale=crate::ride_tuning::gravity();
        let mut g=self.base_gravity;
        g.y *= scale;
        self.physics.settings.step.simulation.gravity_acceleration=g;
        self.skater.player_input.processed.gravity_2648=f32::from_bits(0xc11c_cccd)*scale;
        let published = self.input.tick_input();
        self.markers
            .advance(&self.input, &self.physics, &mut self.skater);
        let mut actions = published.actions();
        self.controls.update_for_physics(
            &mut actions,
            &self.physics,
            &self.skater,
            &self.camera,
        )?;
        self.controls.publish_gestures(
            self.physics.animation_profile.physics_mode,
            self.skater.player_input.physical.state.state_16,
        );
        super::frame::advance(
            &mut self.physics,
            &mut self.skater,
            &mut self.controls,
            &self.graphs,
            &mut actions,
            published.controller_available(),
            &mut self.camera,
        )
    }
    /// Deterministic raw-packet entry point for playback/diagnostics.
    pub fn tick(&mut self, input: Controls) -> Result<(), String> {
        crate::input::sample(
            &mut self.input,
            skate_core::input::xbox::XboxState {
                buttons: input.buttons,
                triggers: input.triggers,
                left: input.left,
                right: input.right,
            },
        );
        self.advance_published()
    }
    /// SkateV: Skate's scoring publication for the host HUD (read-only).
    pub fn score(&self) -> crate::scoring_runtime::View {
        self.skater.scoring.view()
    }
    /// SkateV: the physical deck body (Skate world space): position and
    /// orientation quaternion [x, y, z, w], for host board presentation.
    pub fn deck(&self) -> ([f32; 3], [f32; 4]) {
        let r = &self.physics.board.bodies()[skate_core::physics::board::BodyId::Deck.index()].rates;
        (
            [r.position.x, r.position.y, r.position.z],
            [r.orientation.x, r.orientation.y, r.orientation.z, r.orientation.w],
        )
    }
    /// SkateV debug view (GTA VI port, 2026-12-09, read-only): the board's and
    /// the skater's world-collision primitives, built as `solve::advance`
    /// builds them (board volumes the possession state enables; skeleton parts
    /// with world contacts), from the current part transforms. Skate space.
    pub fn collision_shapes(&self) -> Vec<CollisionShape> {
        use skate_core::physics::world_contact::ContactPrimitive as P;
        let v = |x: skate_core::math::Vector3| [x.x, x.y, x.z];
        let mut board = super::colliders::world_volumes(&self.physics.board, &self.physics.settings);
        board.retain(|volume| self.skater.board_possession_live.volume_enabled(volume.body));
        retain_world_collision(&mut board);
        // Err: a hat or an unfiltered volume group (the solve fails the same way): no skater shapes
        let mut skater = super::skeleton_colliders::world_volumes(&self.skater.skeleton, &self.skater.skeleton_collision)
            .unwrap_or_default();
        retain_world_collision(&mut skater);
        let owned = board.iter().map(|b| (0u8, b)).chain(skater.iter().map(|b| (1u8, b)));
        owned
            .map(|(owner, b)| {
                let mut s = CollisionShape { owner, ..Default::default() };
                match b.primitive {
                    P::Sphere(sp) => (s.center, s.radius) = (v(sp.center), sp.radius),
                    P::Capsule { center, axis, half_length, radius } => {
                        (s.kind, s.center, s.radius) = (1, v(center), radius);
                        s.axes[0] = v(axis);
                        s.half_extents = [half_length, 0.0, 0.0];
                    }
                    P::RoundedBox { center, basis, half_extents, radius } => {
                        (s.kind, s.center, s.radius) = (2, v(center), radius);
                        s.axes = basis.columns;
                        s.half_extents = v(half_extents);
                    }
                    P::Triangle(t) => {
                        (s.kind, s.center, s.radius) = (3, v(t.vertices[0]), t.fatness);
                        s.axes[0] = v(t.vertices[1]);
                        s.axes[1] = v(t.vertices[2]);
                    }
                }
                s
            })
            .collect()
    }
    /// SkateV: moving host geometry (Skate space, counterclockwise) for the
    /// following ticks, built like collision without authored edge data
    /// (TriangleVolume defaults 0x1e1 / -1 cosines) and the same packed
    /// surface as the static collision map (0). `tag` identifies the host
    /// entity in `dynamic_hits` only. Returns the triangles accepted.
    pub fn set_dynamic_triangles(&mut self, triangles: &[([[f32; 3]; 3], u32)]) -> usize {
        let surfaces: Vec<_> = triangles.iter().map(|(p, id)| (*p, *id, 0)).collect();
        self.set_dynamic_surfaces(&surfaces)
    }

    /// Entity identity and packed collision surface are independent.
    pub fn set_dynamic_surfaces(&mut self, triangles: &[([[f32; 3]; 3], u32, u32)]) -> usize {
        use skate_core::{math::Vector3, physics::board_world::WorldTriangle};
        let material = self.physics.floor_material();
        let (built, entities): (Vec<_>, Vec<_>) = triangles
            .iter()
            .filter_map(|(points, tag, surface)| {
                WorldTriangle::from_vertices(
                    points.map(|p| Vector3::new(p[0], p[1], p[2])),
                    material,
                    *surface & 0xf7ff,
                    0x1e1,
                    [-1.; 3],
                    0.,
                )
                .map(|t| (t, *tag))
            })
            .unzip();
        let n = built.len();
        self.physics.world.set_dynamic(built, entities);
        n
    }
    /// SkateV skitching: the grab lines of nearby host vehicles (replaces the
    /// previous set). Each becomes a LivingWorld vehicle object (provider
    /// 82C35B98) whose one kind-1 spline is the line; its own dynamic
    /// triangles (tagged `tag`) are its physical assembly.
    ///
    /// A line below the bottom of Skate's skitch detection box (Hash_8E3C
    /// offset minus Hash_978B extent along the skater's up, from the skater's
    /// animation frame) could never be detected: it is raised to that floor
    /// plus 1 cm (a numeric guard so the endpoints are strictly inside), in
    /// the car's model z; a line above its top (a bus or truck bumper) is
    /// lowered to that top minus 1 cm. While a line is held its height is kept.
    pub fn set_grab_lines(&mut self, lines: &[GrabLine]) -> Result<(), String> {
        use skate_core::player::offboard::grab_scene::{AssemblyData, Descriptor, Geometry};
        use skate_core::player::offboard::grab_scene::registry::{Object, Provider, Spline};
        use skate_core::player::state::PhysicalStateId;
        let held = matches!(self.skater.player_state.current(), PhysicalStateId::Skitching)
            .then_some(self.skater.skitch.skitch.id_1316);
        let s = &self.skater.skitch.settings;
        let frame = self.skater.player_input.processed.effective_anim_transform_192
            .map(|v| v.map(f32::from_bits));
        let floor = frame[3][1] + (s.detect_offset_8e3c[1] - s.detect_extents_978b[1]) + 0.01;
        let ceiling = frame[3][1] + (s.detect_offset_8e3c[1] + s.detect_extents_978b[1]) - 0.01;
        let mut heights = std::collections::HashMap::new();
        let lines: Vec<GrabLine> = lines.iter().map(|l| {
            let mut l = *l;
            let up = l.frame[2][1];
            let z = match (held == Some(l.tag), self.grab_heights.get(&l.tag)) {
                (true, Some(&z)) => z,
                _ => {
                    let world = l.frame[3][1] + l.frame[0][1] * l.points[0][0]
                        + l.frame[1][1] * l.points[0][1] + up * l.points[0][2];
                    if up > 0.5 && world < floor {
                        l.points[0][2] + (floor - world) / up
                    } else if up > 0.5 && world > ceiling {
                        l.points[0][2] - (world - ceiling) / up
                    } else {
                        l.points[0][2]
                    }
                }
            };
            l.points[0][2] = z;
            l.points[1][2] = z;
            heights.insert(l.tag, z);
            l
        }).collect();
        self.grab_heights = heights;
        let objects = lines
            .iter()
            .filter(|l| l.tag != 0)
            .map(|l| Object {
                id: l.tag,
                provider: Provider::Vehicle,
                disabled: false,
                assembly_ready: true,
                assembly: Some(AssemblyData { identity: l.tag, first_part: None }),
                frame: l.frame,
                object_vector_128: l.velocity,
                splines: vec![Spline {
                    descriptor: Descriptor { kind: 1, id: l.tag },
                    geometry: std::sync::Arc::new(Geometry {
                        id: l.tag,
                        points: l.points.to_vec(),
                        approach_vectors: vec![l.approach],
                        word_60: 0,
                    }),
                    word_272: 0,
                }],
            })
            .collect();
        self.physics.offboard_grab_scene =
            super::offboard::grab_scene::Registry::new(&self.physics.world, objects, Vec::new())?;
        Ok(())
    }
    /// SkateV contact exchange: the moving host entities near the skater,
    /// sampled by the host (replaces the previous set). Entities without a
    /// sample keep colliding as moving static geometry.
    pub fn set_host_bodies(&mut self, bodies: Vec<super::host_bodies::HostBody>) {
        self.physics.host_bodies.inputs = bodies;
    }
    /// SkateV contact exchange: impulses the board/skater applied to host
    /// entities since the last call (Skate space). Each is returned once.
    pub fn take_host_impulses(&mut self) -> Vec<super::host_bodies::HostImpulse> {
        std::mem::take(&mut self.physics.host_bodies.impulses)
    }
    /// SkateV contact exchange: host-driven impacts (a car striking the rider)
    /// since the last call, for diagnostics.
    pub fn take_host_impacts(&mut self) -> Vec<super::host_bodies::HostImpactLog> {
        std::mem::take(&mut self.physics.host_bodies.impact_log)
    }
    /// Inverse mass the solve used for each host entity tag (0: kinematic).
    pub fn host_body_masses(&self) -> std::collections::HashMap<u32, f32> {
        self.physics.host_bodies.inputs.iter().map(|b| (b.tag, b.inverse_mass)).collect()
    }
    /// SkateV: dynamic geometry the board touched since the last
    /// `set_dynamic_triangles`: (tag, point, normal) in Skate space.
    pub fn dynamic_hits(&self) -> Vec<(u32, [f32; 3], [f32; 3])> {
        self.physics
            .world
            .dynamic_hits()
            .iter()
            .map(|(t, p, n)| (*t, [p.x, p.y, p.z], [n.x, n.y, n.z]))
            .collect()
    }
    /// SkateV: retail-quirk observation (Skate world units).
    pub fn quirk_state(&self) -> QuirkState {
        let deck = self.physics.board.bodies()[skate_core::physics::board::BodyId::Deck.index()]
            .rates
            .linear_velocity;
        let com = self.skater.air_state.centre_of_mass_trajectory.velocity;
        QuirkState {
            tick: self.physics.ticks,
            state: format!("{:?}", self.skater.player_state.current()),
            board_state: self.skater.skateboard_controller.fields.state_448,
            deck_velocity: [deck.x, deck.y, deck.z],
            com_trajectory_velocity: [com[0], com[1], com[2]],
            use_com_velocity: self.skater.air_state.use_centre_of_mass_velocity,
            last_launch: self.skater.skatev_last_launch,
            override_armed: self.skater.skatev_launch_override.is_some(),
        }
    }
    /// SkateV: arm (Some) or clear (None) the one-shot off-board launch
    /// start velocity (Skate world, m/s) for RetailQuirk::BackwardsMan.
    pub fn arm_offboard_launch(&mut self, velocity: Option<[f32; 3]>) {
        self.skater.skatev_launch_override = velocity;
    }
    /// Diagnostic: force a physical state by its native id (e.g. 405
    /// GrindDarkslide, 202 PhysicsAirSecondary) through SetPhysicsState.
    #[doc(hidden)]
    pub fn force_physical_state(&mut self, id: u32) -> Result<(), String> {
        let state = skate_core::player::state::PhysicalStateId::try_from(id)
            .map_err(|_| format!("unknown physical state {id}"))?;
        super::player_state::force(&mut self.physics, &mut self.skater, state)
    }

    /// Diagnostic: one PhysicsAirSecondary update as the coordinator runs it
    /// (PreState, Update, wipeout check, post velocity, FillPhysOut), for
    /// the GrindTrick regression (the selector leaves the state before its
    /// update unless the retail exit flag stays set).
    #[doc(hidden)]
    pub fn step_grind_trick(&mut self) -> Result<(), String> {
        super::player_state::pre_state(&mut self.physics, &mut self.skater)?;
        super::grind_trick::advance(&mut self.physics, &mut self.skater)?;
        super::wipeout::check_after_physics(&self.physics, &mut self.skater)?;
        super::grind_trick::post_velocity(&mut self.physics, &self.skater);
        super::player_state::publish(&mut self.physics, &mut self.skater)
    }

    pub fn pose(&self) -> Pose {
        let v = self.physics.board.bodies()[skate_core::physics::board::BodyId::Deck.index()]
            .rates
            .linear_velocity;
        Pose {
            root: crate::animation::native_matrix(
                self.skater.animated_skeleton.roots.animation_to_world,
            ),
            bones: self
                .skater
                .render_pose
                .iter()
                .map(|m| crate::animation::native_matrix(*m))
                .collect(),
            names: self.skater.animation.evaluator.frames.bone_names.clone(),
            camera: self.camera.frame.as_ref().map(|f| {
                (
                    Vec3::new(f.position[0], f.position[1], f.position[2]),
                    Mat3::from_cols_array_2d(&f.basis.columns),
                    f.field_of_view_degrees,
                )
            }),
            velocity: Vec3::new(v.x, v.y, v.z),
            tick: self.physics.ticks,
            state: format!("{:?}", self.skater.player_state.current()),
        }
    }
}

/// SkateV: retail-quirk observation snapshot.
#[derive(Clone, Debug, Default)]
pub struct QuirkState {
    pub tick: u64,
    pub state: String,
    /// SkateboardController +448: board possession (1 carried, 2/3 released).
    pub board_state: u32,
    pub deck_velocity: [f32; 3],
    pub com_trajectory_velocity: [f32; 3],
    pub use_com_velocity: bool,
    pub last_launch: Option<SkatevLaunch>,
    pub override_armed: bool,
}

/// Collision for `Session::install_collision`, built off the simulation.
pub struct PreparedCollision {
    world: skate_core::physics::board_world::BoardWorld,
    grind: std::sync::Arc<crate::grind_world::StaticProvider>,
}

#[derive(Clone, Copy)]
pub struct CollisionBuilder {
    material: skate_core::physics::contact::RetailContactMaterial,
}

/// SkateV: a host collision triangle that wheels and bodies collide with but
/// grind line probes ignore (curb bevels: invisible ramps in front of curbs;
/// a probe hitting one made the curb read as a slope, not a grindable lip).
/// Stored in the triangle's tag, above the packed wheel-surface bits.
pub const NO_GRIND_TAG: u32 = 1 << 30;

impl CollisionBuilder {
    /// SkateV: the builder without a session. It needs only Skate's floor
    /// contact material (physics data), so a host can build the player's
    /// first working set while the session itself is still loading.
    pub fn load(root: &Path) -> Result<Self, String> {
        let data = skate_data::collections::Collections::load(root)?;
        Ok(Self {
            material: super::settings::PhysicsSettings::load(&data)?.floor_material,
        })
    }
    pub fn build(
        &self,
        triangles: Vec<[[f32; 3]; 3]>,
        rails: Vec<Vec<[f32; 3]>>,
    ) -> Result<PreparedCollision, String> {
        self.build_tagged(triangles, Vec::new(), rails)
    }

    /// As `build`, with a tag per triangle (missing tags are 0).
    pub fn build_tagged(
        &self,
        triangles: Vec<[[f32; 3]; 3]>,
        tags: Vec<u32>,
        rails: Vec<Vec<[f32; 3]>>,
    ) -> Result<PreparedCollision, String> {
        let map = collision_map(triangles, tags, rails, [0.; 3], 0.);
        Ok(PreparedCollision {
            world: crate::skate_world::collision_world(&map, self.material)?,
            grind: std::sync::Arc::new(crate::grind_world::StaticProvider::new(Some(&map))?),
        })
    }
}

/// IW4L's collision as a Skate map: one material, the triangles and rails.
fn collision_map(
    triangles: Vec<[[f32; 3]; 3]>,
    tags: Vec<u32>,
    rails: Vec<Vec<[f32; 3]>>,
    spawn: [f32; 3],
    heading: f32,
) -> SkateMap {
    let mut surface_ids = std::collections::BTreeMap::new();
    let mut materials = Vec::new();
    let material_ids: Vec<_> = (0..triangles.len()).map(|i| {
        let packed = tags.get(i).copied().unwrap_or(0) & 0xf7ff;
        *surface_ids.entry(packed).or_insert_with(|| {
            materials.push(skate_data::skate_map::Material {
                name: format!("surface_{packed:04x}"),
                flags: 0,
                friction: 0.8,
                restitution: 0.,
                color: [1.; 3],
                roughness: 1.,
                emissive: 0.,
                textures: [0; 5],
                indirect_strength: 1.,
                alpha_mode: 0,
                alpha_cutoff: 0.5,
                audio: (packed & 127) as _,
                physics: ((packed >> 7) & 15) as _,
                pattern: ((packed >> 12) & 15) as _,
                depth_layer: None,
                retail_definition: None,
            });
            materials.len() as u32
        })
    }).collect();
    SkateMap {
            version: 14,
            name: "IW4L collision".into(),
            spawn,
            heading,
            environment: vec![],
            materials,
            textures: vec![],
            geometry: Geometry {
                vertices: vec![],
                indices: vec![],
                collision: triangles
                    .into_iter()
                    .enumerate()
                    .map(|(i, points)| Collision {
                        points,
                        surface: tags.get(i).copied().unwrap_or(0),
                        material: material_ids[i],
                        native_edges: None,
                    })
                    .collect(),
            },
            rails: rails
                .into_iter()
                .enumerate()
                .map(|(i, p)| Rail {
                    name: format!("iw4_edge_{i}"),
                    closed: false,
                    points: p,
                    native: None,
                })
                .collect(),
            doors: vec![],
            lights: vec![],
            routes: vec![],
            extensions: vec![],
    }
}

/// The source engine's raw XInput transport. No Bevy deadzones, button remaps,
/// trigger reconstruction or rounding are inserted ahead of its native Pad.
#[derive(Default)]
pub struct ControllerTransport {
    capabilities: [crate::input::platform::CapabilityCache; 4],
}
pub struct InputFrame {
    samples: [Result<crate::input::platform::DevicePacket, crate::input::platform::DeviceError>; 4],
}
impl ControllerTransport {
    pub fn poll(&mut self) -> InputFrame {
        InputFrame {
            samples: std::array::from_fn(|i| {
                crate::input::platform::poll_cached(i, &mut self.capabilities[i])
            }),
        }
    }
}
impl InputFrame {
    pub fn neutral() -> Self {
        Self {
            samples: std::array::from_fn(|_|Err(crate::input::platform::DeviceError::Disconnected)),
        }
    }
    /// One controller in the first slot, already in XInput's layout:
    /// button bits, trigger bytes and signed stick axes.
    pub fn from_pad(buttons: u16, triggers: [u8; 2], left: [i16; 2], right: [i16; 2], packet: u32) -> Self {
        let mut frame = Self::neutral();
        frame.samples[0] = Ok(crate::input::platform::DevicePacket {
            number: packet,
            state: skate_core::input::xbox::XboxState { buttons, triggers, left, right },
            subtype: 1,
        });
        frame
    }
    pub fn controller(&self) -> Option<usize> {
        self.samples.iter().position(Result::is_ok)
    }
    pub fn buttons(&self) -> u16 {
        self.samples
            .iter()
            .find_map(|s| s.as_ref().ok().map(|s| s.state.buttons))
            .unwrap_or(0)
    }
}

pub mod lifecycle;

pub mod audio;

/// A host vehicle's skitch grab line. `frame` rows are the entity's axes and
/// position in Skate space (points map as row0*x + row1*y + row2*z + row3);
/// `points` and `approach` are in the entity's model space.
#[derive(Clone, Copy, Debug)]
pub struct GrabLine {
    pub tag: u32,
    pub frame: [[f32; 4]; 4],
    pub velocity: [f32; 4],
    pub points: [[f32; 4]; 2],
    pub approach: [f32; 4],
}
