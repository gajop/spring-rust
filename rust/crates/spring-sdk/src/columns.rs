/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

//! Columns: one property of many units in one engine call.
//!
//! `spring.columns().get_units_f32(UnitColumn::Velocity, &ids, ColumnArg::None, &mut out, Some(&mut found))`
//! fills `out` with every unit's x, then every unit's y, then every unit's z (`components()`
//! planes of `ids.len()` values), so both sides loop over plain arrays. Each entry is read
//! (or written) exactly as the per-unit call reads it, with that call's visibility; an entry
//! the per-unit call would answer with an error is 0 in `out` and 0 in `found`.
//!
//! The whole column is one engine call: `spring:columns` in Wasm (engines after `2026.10.3101`),
//! the native interface's `ColumnsApi` natively (Native API 1.28), both the same engine code.
//! A native interface without that table (a test double) gets the per-unit calls.
//!
//! Bulk unit I/O for a frame's worth of units (engines after `2026.12.12`), as entity systems
//! read and write components in bulk (structure-of-arrays snapshots) and track changes
//! (EnTT's observers, flecs' monitors):
//! - [`Columns::read_units`]: several properties of every unit in one engine pass, each unit
//!   looked up once ([`UnitFields`]).
//! - [`Columns::fly_units`]: heading and MoveCtrl velocity of every unit in one pass; an
//!   unchanged heading keeps its axes.
//! - [`Columns::units_changed`]: the units whose team, states, command queue, rules
//!   parameters or life changed since a cursor ([`change`]), so a module caching those reads
//!   only what changed.

use crate::capabilities::{Game, Synced};
use crate::{ApiError, Environment, ErrorCode, Result, Spring};

/// A unit property a column carries. The numbers are the engine ABI.
#[repr(i32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UnitColumn {
    /// f32 x3, as `get_unit_position` with no options.
    Position = 1,
    /// f32 x3, `get_unit_position` with `mid_pos`.
    MidPosition = 2,
    /// f32 x3, `get_unit_position` with `aim_pos`.
    AimPosition = 3,
    /// f32 x3, `get_unit_velocity`.
    Velocity = 4,
    /// f32 x9: front xyz, up xyz, right xyz (`get_unit_vectors`).
    Vectors = 5,
    /// i32, `get_unit_ally_team`.
    AllyTeam = 6,
    /// i32, `get_unit_team`.
    Team = 7,
    /// i32, `get_unit_def_id`.
    DefId = 8,
    /// i32 0/1: `valid_unit_id` and not `get_unit_is_dead`. Always found.
    Alive = 9,
    /// i32 0/1, `get_unit_is_cloaked`.
    Cloaked = 10,
    /// f32 x2: health, max health (`get_unit_health`).
    Health = 11,
    /// f32, `get_unit_radius`.
    Radius = 12,
    /// i32 0/1, `is_unit_in_los`; the argument is the ally team. 0 where that call errs.
    InLos = 13,
    /// i32 0/1, `is_unit_in_radar`; the argument is the ally team.
    InRadar = 14,
    /// i32 0/1, `get_unit_is_stunned`.
    Stunned = 15,
    /// x5: type i32, unit i32, x y z f32 (`get_unit_weapon_target`); the argument is the
    /// weapon number from 1. Read it with [`Columns::get_units_raw`].
    WeaponTarget = 16,
    /// i32, the fire state of `get_unit_states`.
    FireState = 17,
    /// i32, the move state of `get_unit_states`.
    MoveState = 18,
    /// Set only, f32 x3: `move_ctrl().set_velocity`.
    MoveCtrlVelocity = 20,
    /// Set only, f32 x6: front xyz, right xyz (`set_unit_direction`).
    Direction = 21,
    /// f32, `get_unit_mass`.
    Mass = 22,
    /// x8: has_command i32, cmd_id i32, options i32, tag i32, param_count i32, param0..2 f32
    /// (`get_command_queue`). When `arg <= 0`, reads queue slot 0 verbatim; when `arg > 0`,
    /// scans up to `arg` entries and picks the first without `INTERNAL_ORDER`. Only the leading
    /// 3 parameters (`param0..2`, planes 5..7) are returned alongside `param_count` (plane 4);
    /// when `param_count > 3`, call `spring.units_commands().get_command_queue(unit, max)` for
    /// that unit to read parameters at index 3 and above. Read it with [`Columns::get_units_raw`].
    CurrentCommand = 23,
    /// x(1 + 10 k): the first k queue entries as they are, k the argument (1..=8, `<= 0`
    /// reads 1): the count i32, then per entry cmd_id i32, options i32, tag i32,
    /// param_count i32, param0..5 f32 (`get_command_queue`). Its planes depend on the
    /// argument, so it takes one for every unit ([`ColumnArg::All`] or `None`).
    CommandQueue = 24,
    /// Set only, i32 0/1: `set_unit_weapon_state(.., "aimReady", ..)`; the argument is the
    /// weapon number from 1. Write it with [`Columns::set_units_i32`].
    WeaponAimReady = 25,
    /// f32 x16, the argument the piece number from 1: the piece's model-space matrix,
    /// column-major, as `get_unit_piece_matrix`.
    PieceMatrix = 26,
    /// f32, the argument the weapon number from 1: `get_unit_weapon_state`'s `reload_frame`,
    /// the frame the weapon comes off reload. Settable: `set_unit_weapon_state(..,
    /// "reloadFrame", ..)` ([`Columns::set_units_f32_with`]).
    WeaponReloadFrame = 27,
    /// f32 seconds, the argument the weapon number from 1: `get_unit_weapon_state`'s
    /// `reload_time`. Settable: `set_unit_weapon_state(.., "reloadTime", ..)`.
    WeaponReloadTime = 28,
}

/// The highest property number.
pub const LAST_PROPERTY: i32 = UnitColumn::WeaponReloadTime as i32;

/// A projectile property a column carries. The numbers are the engine ABI.
#[repr(i32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ProjectileColumn {
    /// f32 x3, `get_projectile_position`.
    Position = 1,
    /// f32 x3, `get_projectile_velocity`.
    Velocity = 2,
    /// f32 x3, `get_projectile_view_position`.
    ViewPosition = 3,
    /// f32, `get_projectile_time_to_live`.
    TimeToLive = 4,
}

pub const LAST_PROJECTILE_PROPERTY: i32 = ProjectileColumn::TimeToLive as i32;

impl ProjectileColumn {
    pub const fn from_number(number: i32) -> Option<Self> {
        Some(match number {
            1 => Self::Position,
            2 => Self::Velocity,
            3 => Self::ViewPosition,
            4 => Self::TimeToLive,
            _ => return None,
        })
    }

    pub const fn components(self) -> usize {
        match self {
            Self::Position | Self::Velocity | Self::ViewPosition => 3,
            Self::TimeToLive => 1,
        }
    }
}

/// A set of projectile properties for [`Columns::read_projectiles`]: bit n for property n.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ProjectileFields(pub u32);

impl ProjectileFields {
    pub const fn of(properties: &[ProjectileColumn]) -> Self {
        let mut bits = 0u32;
        let mut i = 0;
        while i < properties.len() {
            bits |= 1 << properties[i] as i32;
            i += 1;
        }
        Self(bits)
    }
    pub const fn contains(self, property: ProjectileColumn) -> bool {
        self.0 & (1 << property as i32) != 0
    }
    pub const fn is_empty(self) -> bool {
        self.0 == 0
    }
    pub fn iter(self) -> impl Iterator<Item = ProjectileColumn> {
        (1..=LAST_PROJECTILE_PROPERTY)
            .filter(move |&n| self.0 & (1 << n) != 0)
            .filter_map(ProjectileColumn::from_number)
    }
    pub fn planes(self) -> usize {
        self.iter().map(ProjectileColumn::components).sum()
    }
    pub fn first_plane(self, property: ProjectileColumn) -> usize {
        self.iter()
            .take_while(|&p| (p as i32) < property as i32)
            .map(ProjectileColumn::components)
            .sum()
    }
}

/// A feature property a column carries. The numbers are the engine ABI.
#[repr(i32)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FeatureColumn {
    /// i32 0/1, `valid_feature_id`. Always found.
    Valid = 1,
    /// f32 x3, `get_feature_position`.
    Position = 2,
    /// f32 x3, `get_feature_velocity`.
    Velocity = 3,
    /// f32 x16, `get_feature_transform_matrix`.
    Transform = 4,
}

pub const LAST_FEATURE_PROPERTY: i32 = FeatureColumn::Transform as i32;

impl FeatureColumn {
    pub const fn from_number(number: i32) -> Option<Self> {
        Some(match number {
            1 => Self::Valid,
            2 => Self::Position,
            3 => Self::Velocity,
            4 => Self::Transform,
            _ => return None,
        })
    }

    pub const fn components(self) -> usize {
        match self {
            Self::Valid => 1,
            Self::Position | Self::Velocity => 3,
            Self::Transform => 16,
        }
    }
}

/// A set of feature properties for [`Columns::read_features`]: bit n for property n.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct FeatureFields(pub u32);

impl FeatureFields {
    pub const fn of(properties: &[FeatureColumn]) -> Self {
        let mut bits = 0u32;
        let mut i = 0;
        while i < properties.len() {
            bits |= 1 << properties[i] as i32;
            i += 1;
        }
        Self(bits)
    }
    pub const fn contains(self, property: FeatureColumn) -> bool {
        self.0 & (1 << property as i32) != 0
    }
    pub const fn is_empty(self) -> bool {
        self.0 == 0
    }
    pub fn iter(self) -> impl Iterator<Item = FeatureColumn> {
        (1..=LAST_FEATURE_PROPERTY)
            .filter(move |&n| self.0 & (1 << n) != 0)
            .filter_map(FeatureColumn::from_number)
    }
    pub fn planes(self) -> usize {
        self.iter().map(FeatureColumn::components).sum()
    }
    pub fn first_plane(self, property: FeatureColumn) -> usize {
        self.iter()
            .take_while(|&p| (p as i32) < property as i32)
            .map(FeatureColumn::components)
            .sum()
    }
}

/// Queue entries a [`UnitColumn::CommandQueue`] read with `arg` returns at most.
pub const fn queue_entries(arg: i32) -> usize {
    if arg < 1 {
        1
    } else if arg > 8 {
        8
    } else {
        arg as usize
    }
}

/// Values a [`UnitColumn::CommandQueue`] read gives per queue entry, and parameters of each.
pub const QUEUE_ENTRY_VALUES: usize = 10;
pub const QUEUE_ENTRY_PARAMS: usize = 6;

/// What changed, for [`Columns::units_changed`]: the engine's unit change log kinds.
/// [`Columns::nearest_enemies`] options, as `get_unit_nearest_enemy`'s.
pub mod nearest {
    /// Only enemies in the side's line of sight or radar.
    pub const LOS: u32 = 1;
    /// Measure in 3D to the enemy's surface (without [`LOS`]).
    pub const SPHERE: u32 = 2;
    /// Only enemies whose own sight reaches the unit (without [`LOS`]).
    pub const SIGHT: u32 = 4;
}

pub mod change {
    /// Created, died or deleted (a created unit has every kind).
    pub const LIFECYCLE: u32 = 1 << 0;
    /// Team and ally team.
    pub const TEAM: u32 = 1 << 1;
    /// Fire state and move state.
    pub const STATES: u32 = 1 << 2;
    /// The command queue (any change, and any engine access that could change it).
    pub const COMMANDS: u32 = 1 << 3;
    /// Unit rules parameters.
    pub const RULES_PARAMS: u32 = 1 << 4;
    /// A weapon's target: its type, unit or projectile, and (not for a unit target, whose
    /// position follows the unit) its position.
    pub const WEAPON_TARGETS: u32 = 1 << 5;
    /// A weapon's aim-ready or reload frame (`UnitColumn::WeaponAimReady`,
    /// `UnitColumn::WeaponReloadFrame`), whoever changed it: the engine's aiming and firing,
    /// a unit script or any write, this module's own included.
    pub const WEAPON_STATES: u32 = 1 << 6;
    /// Whether the unit is cloaked (`UnitColumn::Cloaked`).
    pub const CLOAK: u32 = 1 << 7;
    pub const ALL: u32 = (1 << 8) - 1;
}

/// What [`Columns::units_changed`] found.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Changed {
    /// This many units, in the first entries of the output.
    Units(usize),
    /// The history is lost: treat every unit as changed. Where the log may be read (the first
    /// call, more changes than the engine keeps, a savegame loaded in place) the cursor is the
    /// log's head: keep it. Where it may not be read, or without the log, the cursor is 0 and
    /// the next read is `Lost` too.
    Lost,
}

/// A set of readable properties for [`Columns::read_units`]: bit n for property n.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct UnitFields(pub u32);

impl UnitFields {
    pub const fn of(properties: &[UnitColumn]) -> Self {
        let mut bits = 0u32;
        let mut i = 0;
        while i < properties.len() {
            bits |= 1 << properties[i] as i32;
            i += 1;
        }
        Self(bits)
    }
    pub const fn with(self, property: UnitColumn) -> Self {
        Self(self.0 | 1 << property as i32)
    }
    pub const fn contains(self, property: UnitColumn) -> bool {
        self.0 & (1 << property as i32) != 0
    }
    pub const fn is_empty(self) -> bool {
        self.0 == 0
    }
    /// The properties in the set, in increasing order (the order of their planes).
    pub fn iter(self) -> impl Iterator<Item = UnitColumn> {
        (1..=LAST_PROPERTY)
            .filter(move |&n| self.0 & (1 << n) != 0)
            .filter_map(UnitColumn::from_number)
    }
    /// Planes a read of the set fills per unit, with `arg`.
    pub fn planes(self, arg: i32) -> usize {
        self.iter().map(|p| p.components_with(arg)).sum()
    }
    /// The first plane of `property` in a read of the set with `arg`.
    pub fn first_plane(self, property: UnitColumn, arg: i32) -> usize {
        self.iter()
            .take_while(|&p| (p as i32) < property as i32)
            .map(|p| p.components_with(arg))
            .sum()
    }
}

impl UnitColumn {
    /// The property with ABI number `number`.
    pub const fn from_number(number: i32) -> Option<Self> {
        Some(match number {
            1 => Self::Position,
            2 => Self::MidPosition,
            3 => Self::AimPosition,
            4 => Self::Velocity,
            5 => Self::Vectors,
            6 => Self::AllyTeam,
            7 => Self::Team,
            8 => Self::DefId,
            9 => Self::Alive,
            10 => Self::Cloaked,
            11 => Self::Health,
            12 => Self::Radius,
            13 => Self::InLos,
            14 => Self::InRadar,
            15 => Self::Stunned,
            16 => Self::WeaponTarget,
            17 => Self::FireState,
            18 => Self::MoveState,
            20 => Self::MoveCtrlVelocity,
            21 => Self::Direction,
            22 => Self::Mass,
            23 => Self::CurrentCommand,
            24 => Self::CommandQueue,
            25 => Self::WeaponAimReady,
            26 => Self::PieceMatrix,
            27 => Self::WeaponReloadFrame,
            28 => Self::WeaponReloadTime,
            _ => return None,
        })
    }

    /// Values per unit read with `arg`: [`Self::components`], or a
    /// [`UnitColumn::CommandQueue`]'s, which depends on it.
    pub const fn components_with(self, arg: i32) -> usize {
        match self {
            Self::CommandQueue => 1 + QUEUE_ENTRY_VALUES * queue_entries(arg),
            _ => self.components(),
        }
    }

    /// Values per unit: the planes a column of this property has (a
    /// [`UnitColumn::CommandQueue`] read with no argument).
    pub const fn components(self) -> usize {
        match self {
            Self::Position | Self::MidPosition | Self::AimPosition | Self::Velocity => 3,
            Self::MoveCtrlVelocity => 3,
            Self::Vectors => 9,
            Self::Health => 2,
            Self::WeaponTarget => 5,
            Self::CurrentCommand => 8,
            Self::CommandQueue => 1 + QUEUE_ENTRY_VALUES,
            Self::Direction => 6,
            Self::PieceMatrix => 16,
            _ => 1,
        }
    }

    const fn floats(self) -> bool {
        matches!(
            self,
            Self::Position
                | Self::MidPosition
                | Self::AimPosition
                | Self::Velocity
                | Self::Vectors
                | Self::Health
                | Self::Radius
                | Self::Mass
                | Self::MoveCtrlVelocity
                | Self::Direction
                | Self::PieceMatrix
                | Self::WeaponReloadFrame
                | Self::WeaponReloadTime
        )
    }

    /// Written only, never read (the per-unit setters): get-units refuses them.
    const fn set_only(self) -> bool {
        matches!(
            self,
            Self::MoveCtrlVelocity | Self::Direction | Self::WeaponAimReady
        )
    }

    const fn settable(self) -> bool {
        matches!(
            self,
            Self::MoveCtrlVelocity
                | Self::Direction
                | Self::WeaponAimReady
                | Self::WeaponReloadFrame
                | Self::WeaponReloadTime
        )
    }
}

/// The argument a property takes (an ally team, a weapon number): none, one for every unit,
/// or one per unit.
#[derive(Clone, Copy, Debug)]
pub enum ColumnArg<'a> {
    None,
    All(i32),
    Each(&'a [i32]),
}

impl<'a> ColumnArg<'a> {
    #[cfg(not(target_arch = "wasm32"))]
    fn of(self, i: usize) -> i32 {
        match self {
            Self::None => 0,
            Self::All(value) => value,
            Self::Each(values) => values[i],
        }
    }
    fn parts(self) -> (Option<&'a [i32]>, i32) {
        match self {
            Self::None => (None, 0),
            Self::All(value) => (None, value),
            Self::Each(values) => (Some(values), 0),
        }
    }
}

pub struct Columns<'a, 'call, E: Environment>(&'a Spring<'call, E>);

impl<'call, E: Environment> Spring<'call, E> {
    pub fn columns(&self) -> Columns<'_, 'call, E> {
        Columns(self)
    }
}

fn invalid<T>() -> Result<T> {
    Err(ApiError::new(ErrorCode::InvalidArgument as i32))
}

/// The native interface's `ColumnsApi`: the queries and the result, as `spring:columns` answers.
#[cfg(not(target_arch = "wasm32"))]
pub(crate) mod native {
    use crate::{__sys as sys, ApiError, ErrorCode, Result};
    use core::ptr::{null, null_mut};

    /// The engine's table, or `None`: a native interface without it.
    pub(crate) fn api(engine: &crate::Backend<'_>) -> Option<&'static sys::ColumnsApi> {
        // the table is static in the engine (`COLUMNS_API`)
        unsafe { engine.raw().as_ref()?.columns.as_ref() }
    }

    pub(crate) fn len(values: usize) -> Result<u32> {
        u32::try_from(values).map_err(|_| ApiError::new(ErrorCode::InvalidArgument as i32))
    }

    pub(crate) fn ptr<T>(values: Option<&[T]>) -> *const T {
        values.map_or(null(), <[T]>::as_ptr)
    }

    pub(crate) fn ptr_mut<T>(values: Option<&mut [T]>) -> *mut T {
        values.map_or(null_mut(), <[T]>::as_mut_ptr)
    }

    /// The call's count, or its error.
    pub(crate) fn count(result: &sys::ColumnsResult) -> Result<usize> {
        unsafe { crate::native::check_error(result.error)? };
        Ok(result.count as usize)
    }

    /// Calls `call` with `query`; its count or error.
    pub(crate) fn run<Q>(
        call: unsafe extern "C" fn(*const Q, *mut sys::ColumnsResult),
        query: &Q,
    ) -> sys::ColumnsResult {
        let mut result = sys::ColumnsResult::default();
        unsafe { call(query, &mut result) };
        result
    }
}

/// fly-units' heading test: of unit length within the engine's comparison epsilon
/// (`float3::cmp_eps`), as the engine computes it; NaN fails.
#[cfg(not(target_arch = "wasm32"))]
fn unit_length(v: crate::Float3) -> bool {
    let d = (v.x * v.x + v.y * v.y + v.z * v.z) - 1.0;
    (-1e-4..=1e-4).contains(&d)
}

/// fly-units' heading test for two unit axes: not parallel, their cross product (the up axis
/// the engine derives) of a length it normalises (`float3::nrm_eps`); NaN fails.
#[cfg(not(target_arch = "wasm32"))]
fn usable_axes(front: crate::Float3, right: crate::Float3) -> bool {
    let (x, y, z) = (
        right.y * front.z - right.z * front.y,
        right.z * front.x - right.x * front.z,
        right.x * front.y - right.y * front.x,
    );
    x * x + y * y + z * z > 1e-12
}

/// fly-units' velocity test, the engine's (`FiniteVelocity`): the squared length is finite
/// only where every component is (an infinity squares to one, a NaN stays NaN) and the speed
/// the engine derives from it (its root) is.
#[cfg(not(target_arch = "wasm32"))]
fn finite_velocity(v: crate::Float3) -> bool {
    (v.x * v.x + v.y * v.y + v.z * v.z).is_finite()
}

fn check_shape(
    property: UnitColumn,
    count: usize,
    planes: usize,
    flags: Option<&[u8]>,
    arg: ColumnArg<'_>,
) -> Result<()> {
    let (args_ok, shared) = match arg {
        ColumnArg::Each(values) => (
            values.len() == count && property != UnitColumn::CommandQueue,
            0,
        ),
        ColumnArg::All(value) => (true, value),
        ColumnArg::None => (true, 0),
    };
    if planes != property.components_with(shared) * count
        || flags.is_some_and(|f| f.len() != count)
        || !args_ok
    {
        return invalid();
    }
    Ok(())
}

impl<E: Game> Columns<'_, '_, E> {
    /// Read a float property of every unit in `units` into `out`; returns how many were found.
    pub fn get_units_f32(
        &self,
        property: UnitColumn,
        units: &[i32],
        arg: ColumnArg<'_>,
        out: &mut [f32],
        found: Option<&mut [u8]>,
    ) -> Result<usize> {
        if !property.floats() || property.set_only() {
            return invalid();
        }
        // f32 and u32 share size and alignment; the engine writes IEEE bits
        let planes =
            unsafe { core::slice::from_raw_parts_mut(out.as_mut_ptr().cast::<u32>(), out.len()) };
        self.get_units_raw(property, units, arg, planes, found)
    }

    /// Read an integer property of every unit in `units` into `out`; returns how many were found.
    pub fn get_units_i32(
        &self,
        property: UnitColumn,
        units: &[i32],
        arg: ColumnArg<'_>,
        out: &mut [i32],
        found: Option<&mut [u8]>,
    ) -> Result<usize> {
        if property.floats()
            || property.set_only()
            || matches!(
                property,
                UnitColumn::WeaponTarget | UnitColumn::CurrentCommand | UnitColumn::CommandQueue
            )
        {
            return invalid();
        }
        let planes =
            unsafe { core::slice::from_raw_parts_mut(out.as_mut_ptr().cast::<u32>(), out.len()) };
        self.get_units_raw(property, units, arg, planes, found)
    }

    /// Any readable property as raw 4-byte values (`f32::from_bits`, `as i32`), for mixed
    /// properties such as [`UnitColumn::WeaponTarget`]. A [`UnitColumn::CommandQueue`] is
    /// read with [`Columns::read_units`] only (its width depends on the argument; the
    /// engines' get-units refuses it): here it is an invalid argument on every host.
    pub fn get_units_raw(
        &self,
        property: UnitColumn,
        units: &[i32],
        arg: ColumnArg<'_>,
        planes: &mut [u32],
        found: Option<&mut [u8]>,
    ) -> Result<usize> {
        if property.set_only() || property == UnitColumn::CommandQueue {
            return invalid();
        }
        check_shape(property, units.len(), planes.len(), found.as_deref(), arg)?;
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            let (args, arg) = arg.parts();
            self.0
                .engine
                .finish(spring_sdk_internal::columns::get_units(
                    property as i32,
                    units,
                    args,
                    arg,
                    planes,
                    found,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.GetUnits) {
                let (args, arg) = arg.parts();
                let query = crate::__sys::ColumnsUnitsQuery {
                    property: property as i32,
                    ids: units.as_ptr(),
                    count: native::len(units.len())?,
                    args: native::ptr(args),
                    arg,
                    values: planes.as_mut_ptr(),
                    valueCount: native::len(planes.len())?,
                    flags: native::ptr_mut(found),
                };
                return self
                    .0
                    .engine
                    .finish(native::count(&native::run(call, &query)));
            }
            let mut found = found;
            planes.fill(0);
            let mut count = 0;
            for (i, &unit) in units.iter().enumerate() {
                let ok = self.read_one(property, unit, arg.of(i), planes, units.len(), i);
                if let Some(found) = found.as_deref_mut() {
                    found[i] = ok as u8;
                }
                count += ok as usize;
            }
            Ok(count)
        }
    }

    /// The float unit rules parameter `name` of every unit in `units`, as
    /// `get_unit_rules_param_f32` reads it; 0 where it has none. Returns how many had it.
    pub fn get_units_rules_param_f32(
        &self,
        name: &str,
        units: &[i32],
        out: &mut [f32],
        found: Option<&mut [u8]>,
    ) -> Result<usize> {
        if out.len() != units.len() || found.as_deref().is_some_and(|f| f.len() != units.len()) {
            return invalid();
        }
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            self.0
                .engine
                .finish(spring_sdk_internal::columns::get_units_rules_param(
                    name, units, out, found,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.GetUnitsRulesParam) {
                let query = crate::__sys::ColumnsGetRulesParamQuery {
                    name: name.as_ptr().cast(),
                    nameBytes: native::len(name.len())?,
                    ids: units.as_ptr(),
                    count: native::len(units.len())?,
                    out: out.as_mut_ptr(),
                    found: native::ptr_mut(found),
                };
                return self
                    .0
                    .engine
                    .finish(native::count(&native::run(call, &query)));
            }
            let mut found = found;
            let mut count = 0;
            for (i, &unit) in units.iter().enumerate() {
                let value = self
                    .0
                    .rules_params()
                    .get_unit_rules_param_f32(unit, name)
                    .ok();
                out[i] = value.unwrap_or(0.0);
                if let Some(found) = found.as_deref_mut() {
                    found[i] = value.is_some() as u8;
                }
                count += value.is_some() as usize;
            }
            Ok(count)
        }
    }

    #[cfg(not(target_arch = "wasm32"))]
    fn read_one(
        &self,
        property: UnitColumn,
        unit: i32,
        arg: i32,
        planes: &mut [u32],
        count: usize,
        i: usize,
    ) -> bool {
        let mut put = |plane: usize, bits: u32| planes[plane * count + i] = bits;
        let spring = self.0;
        let mut floats = |values: &[f32]| {
            for (plane, value) in values.iter().enumerate() {
                put(plane, value.to_bits());
            }
        };
        let info = spring.units_info();
        match property {
            UnitColumn::Position | UnitColumn::MidPosition | UnitColumn::AimPosition => info
                .get_unit_position(
                    unit,
                    crate::units_info::GetUnitPositionOptions {
                        mid_pos: property == UnitColumn::MidPosition,
                        aim_pos: property == UnitColumn::AimPosition,
                    },
                )
                .map(|p| floats(&[p.x, p.y, p.z]))
                .is_ok(),
            UnitColumn::Velocity => info
                .get_unit_velocity(unit)
                .map(|v| floats(&[v.x, v.y, v.z]))
                .is_ok(),
            UnitColumn::Vectors => info
                .get_unit_vectors(unit)
                .map(|v| {
                    let (f, u, r) = (v.front_dir, v.up_dir, v.right_dir);
                    floats(&[f.x, f.y, f.z, u.x, u.y, u.z, r.x, r.y, r.z])
                })
                .is_ok(),
            UnitColumn::Health => info
                .get_unit_health(unit)
                .map(|h| floats(&[h.health, h.max_health]))
                .is_ok(),
            UnitColumn::Radius => info.get_unit_radius(unit).map(|r| floats(&[r])).is_ok(),
            UnitColumn::AllyTeam => info
                .get_unit_ally_team(unit)
                .map(|v| put(0, v as u32))
                .is_ok(),
            UnitColumn::Team => info.get_unit_team(unit).map(|v| put(0, v as u32)).is_ok(),
            UnitColumn::DefId => info.get_unit_def_id(unit).map(|v| put(0, v as u32)).is_ok(),
            UnitColumn::Alive => {
                let alive = spring.units_query().valid_unit_id(unit).unwrap_or(false)
                    && !info.get_unit_is_dead(unit).unwrap_or(true);
                put(0, alive as u32);
                true
            }
            UnitColumn::Cloaked => info
                .get_unit_is_cloaked(unit)
                .map(|v| put(0, v as u32))
                .is_ok(),
            UnitColumn::Stunned => info
                .get_unit_is_stunned(unit)
                .map(|v| put(0, v as u32))
                .is_ok(),
            UnitColumn::InLos => spring
                .los()
                .is_unit_in_los(unit, arg)
                .map(|v| put(0, v as u32))
                .is_ok(),
            UnitColumn::InRadar => spring
                .los()
                .is_unit_in_radar(unit, arg)
                .map(|v| put(0, v as u32))
                .is_ok(),
            UnitColumn::WeaponTarget => spring
                .units_weapons()
                .get_unit_weapon_target(unit, arg)
                .map(|t| {
                    put(0, t.target_type as u32);
                    put(1, t.target_id as u32);
                    put(2, t.target_pos.x.to_bits());
                    put(3, t.target_pos.y.to_bits());
                    put(4, t.target_pos.z.to_bits());
                })
                .is_ok(),
            UnitColumn::FireState | UnitColumn::MoveState => info
                .get_unit_states(unit, Default::default())
                .map(|s| {
                    put(
                        0,
                        if property == UnitColumn::FireState {
                            s.fire_state
                        } else {
                            s.move_state
                        } as u32,
                    )
                })
                .is_ok(),
            UnitColumn::MoveCtrlVelocity | UnitColumn::Direction | UnitColumn::WeaponAimReady => {
                false
            }
            UnitColumn::Mass => info.get_unit_mass(unit).map(|m| floats(&[m])).is_ok(),
            UnitColumn::PieceMatrix => spring
                .units_pieces()
                .get_unit_piece_matrix(unit, arg)
                .map(|m| floats(&m.m))
                .is_ok(),
            UnitColumn::WeaponReloadFrame => spring
                .units_weapons()
                .get_unit_weapon_state(unit, arg, "reloadFrame")
                .map(|w| floats(&[w.reload_frame]))
                .is_ok(),
            UnitColumn::WeaponReloadTime => spring
                .units_weapons()
                .get_unit_weapon_state(unit, arg, "reloadTime")
                .map(|w| floats(&[w.reload_time]))
                .is_ok(),
            UnitColumn::CurrentCommand => {
                let max_commands = if arg > 0 { arg as u32 } else { 1 };
                match spring
                    .units_commands()
                    .get_command_queue(unit, max_commands)
                {
                    Ok(queue) => {
                        let chosen = queue.iter().find(|c| {
                            arg <= 0
                                || (c.options as u32 & crate::cmd::options::INTERNAL_ORDER) == 0
                        });
                        if let Some(cmd) = chosen {
                            put(0, 1);
                            put(1, cmd.cmd_id as u32);
                            put(2, cmd.options as u32);
                            put(3, cmd.tag as u32);
                            put(4, cmd.params.len() as u32);
                            for (p, &val) in cmd.params.iter().take(3).enumerate() {
                                put(5 + p, val.to_bits());
                            }
                        }
                        true
                    }
                    Err(_) => false,
                }
            }
            UnitColumn::CommandQueue => {
                let entries = queue_entries(arg);
                match spring
                    .units_commands()
                    .get_command_queue(unit, entries as u32)
                {
                    Ok(queue) => {
                        put(0, queue.len().min(entries) as u32);
                        for (c, cmd) in queue.iter().take(entries).enumerate() {
                            let first = 1 + c * QUEUE_ENTRY_VALUES;
                            put(first, cmd.cmd_id as u32);
                            put(first + 1, cmd.options as u32);
                            put(first + 2, cmd.tag as u32);
                            put(first + 3, cmd.params.len() as u32);
                            for (p, &val) in cmd.params.iter().take(QUEUE_ENTRY_PARAMS).enumerate()
                            {
                                put(first + 4 + p, val.to_bits());
                            }
                        }
                        true
                    }
                    Err(_) => false,
                }
            }
        }
    }

    /// Read every property in `fields` of every unit in `units` in one engine pass, each unit
    /// looked up once. `out` holds each property's planes (`components_with(arg)` planes of
    /// `units.len()` values) in increasing property order ([`UnitFields::first_plane`]); an
    /// entry a property's per-unit call would refuse is 0 there. `found` gets, per entry, bit
    /// n set where property n was read. Returns how many entries had any property read.
    pub fn read_units(
        &self,
        fields: UnitFields,
        units: &[i32],
        arg: ColumnArg<'_>,
        out: &mut [u32],
        found: Option<&mut [u32]>,
    ) -> Result<usize> {
        let count = units.len();
        let shared = match arg {
            ColumnArg::All(value) => value,
            ColumnArg::Each(values) => {
                if values.len() != count || fields.contains(UnitColumn::CommandQueue) {
                    return invalid();
                }
                0
            }
            ColumnArg::None => 0,
        };
        if fields.is_empty()
            || fields.0 & !((2u32 << LAST_PROPERTY) - 2) != 0
            || fields.iter().any(|p| p.set_only())
            || fields.iter().count() != fields.0.count_ones() as usize
            || out.len() != fields.planes(shared) * count
            || found.as_deref().is_some_and(|f| f.len() != count)
        {
            return invalid();
        }
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            let (args, arg) = arg.parts();
            self.0
                .engine
                .finish(spring_sdk_internal::columns::read_units(
                    fields.0, units, args, arg, out, found,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.ReadUnits) {
                let (args, arg) = arg.parts();
                let query = crate::__sys::ColumnsReadUnitsQuery {
                    fields: fields.0,
                    ids: units.as_ptr(),
                    count: native::len(count)?,
                    args: native::ptr(args),
                    arg,
                    out: out.as_mut_ptr(),
                    outCount: native::len(out.len())?,
                    found: native::ptr_mut(found),
                };
                return self
                    .0
                    .engine
                    .finish(native::count(&native::run(call, &query)));
            }
            let mut found = found;
            out.fill(0);
            let mut any = 0;
            for (i, &unit) in units.iter().enumerate() {
                let mut bits = 0u32;
                for property in fields.iter() {
                    let first = fields.first_plane(property, shared) * count;
                    let ok = self.read_one(property, unit, arg.of(i), &mut out[first..], count, i);
                    bits |= (ok as u32) << property as i32;
                }
                if let Some(found) = found.as_deref_mut() {
                    found[i] = bits;
                }
                any += (bits != 0) as usize;
            }
            Ok(any)
        }
    }

    /// Read every property in `fields` of every projectile in `projectiles` in one engine pass.
    pub fn read_projectiles(
        &self,
        fields: ProjectileFields,
        projectiles: &[i32],
        out: &mut [u32],
        found: Option<&mut [u32]>,
    ) -> Result<usize>
    where
        E: crate::capabilities::Local,
    {
        let count = projectiles.len();
        if fields.is_empty()
            || fields.0 & !((2u32 << LAST_PROJECTILE_PROPERTY) - 2) != 0
            || out.len() != fields.planes() * count
            || found.as_deref().is_some_and(|f| f.len() != count)
        {
            return invalid();
        }
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            self.0
                .engine
                .finish(spring_sdk_internal::columns::read_projectiles(
                    fields.0,
                    projectiles,
                    out,
                    found,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.ReadProjectiles) {
                let query = crate::__sys::ColumnsReadProjectilesQuery {
                    fields: fields.0,
                    ids: projectiles.as_ptr(),
                    count: native::len(count)?,
                    out: out.as_mut_ptr(),
                    outCount: native::len(out.len())?,
                    found: native::ptr_mut(found),
                };
                return self
                    .0
                    .engine
                    .finish(native::count(&native::run(call, &query)));
            }
            let mut found = found;
            out.fill(0);
            let mut any = 0;
            for (i, &id) in projectiles.iter().enumerate() {
                let mut bits = 0u32;
                for property in fields.iter() {
                    let first = fields.first_plane(property) * count;
                    let ok = match property {
                        ProjectileColumn::Position => self
                            .0
                            .projectiles()
                            .get_projectile_position(id)
                            .map(|p| {
                                out[first + i] = p.x.to_bits();
                                out[first + count + i] = p.y.to_bits();
                                out[first + 2 * count + i] = p.z.to_bits();
                            })
                            .is_ok(),
                        ProjectileColumn::Velocity => self
                            .0
                            .projectiles()
                            .get_projectile_velocity(id)
                            .map(|v| {
                                out[first + i] = v.x.to_bits();
                                out[first + count + i] = v.y.to_bits();
                                out[first + 2 * count + i] = v.z.to_bits();
                            })
                            .is_ok(),
                        ProjectileColumn::ViewPosition => self
                            .0
                            .unit_rendering()
                            .get_projectile_view_position(id)
                            .map(|p| {
                                out[first + i] = p.x.to_bits();
                                out[first + count + i] = p.y.to_bits();
                                out[first + 2 * count + i] = p.z.to_bits();
                            })
                            .is_ok(),
                        ProjectileColumn::TimeToLive => self
                            .0
                            .projectiles()
                            .get_projectile_time_to_live(id)
                            .map(|ttl| out[first + i] = ttl.to_bits())
                            .is_ok(),
                    };
                    bits |= (ok as u32) << property as i32;
                }
                if let Some(found) = found.as_deref_mut() {
                    found[i] = bits;
                }
                any += (bits != 0) as usize;
            }
            Ok(any)
        }
    }

    /// Read every property in `fields` of every feature in `features` in one engine pass.
    pub fn read_features(
        &self,
        fields: FeatureFields,
        features: &[i32],
        out: &mut [u32],
        found: Option<&mut [u32]>,
    ) -> Result<usize>
    where
        E: crate::capabilities::Local,
    {
        let count = features.len();
        if fields.is_empty()
            || fields.0 & !((2u32 << LAST_FEATURE_PROPERTY) - 2) != 0
            || out.len() != fields.planes() * count
            || found.as_deref().is_some_and(|f| f.len() != count)
        {
            return invalid();
        }
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            self.0
                .engine
                .finish(spring_sdk_internal::columns::read_features(
                    fields.0, features, out, found,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.ReadFeatures) {
                let query = crate::__sys::ColumnsReadFeaturesQuery {
                    fields: fields.0,
                    ids: features.as_ptr(),
                    count: native::len(count)?,
                    out: out.as_mut_ptr(),
                    outCount: native::len(out.len())?,
                    found: native::ptr_mut(found),
                };
                return self
                    .0
                    .engine
                    .finish(native::count(&native::run(call, &query)));
            }
            let mut found = found;
            out.fill(0);
            let mut any = 0;
            for (i, &id) in features.iter().enumerate() {
                let mut bits = 0u32;
                for property in fields.iter() {
                    let first = fields.first_plane(property) * count;
                    let ok = match property {
                        FeatureColumn::Valid => {
                            let valid = self.0.features().valid_feature_id(id).unwrap_or(false);
                            out[first + i] = valid as u32;
                            true
                        }
                        FeatureColumn::Position => self
                            .0
                            .features()
                            .get_feature_position(id)
                            .map(|p| {
                                out[first + i] = p.x.to_bits();
                                out[first + count + i] = p.y.to_bits();
                                out[first + 2 * count + i] = p.z.to_bits();
                            })
                            .is_ok(),
                        FeatureColumn::Velocity => self
                            .0
                            .features()
                            .get_feature_velocity(id)
                            .map(|v| {
                                out[first + i] = v.x.to_bits();
                                out[first + count + i] = v.y.to_bits();
                                out[first + 2 * count + i] = v.z.to_bits();
                            })
                            .is_ok(),
                        FeatureColumn::Transform => self
                            .0
                            .features()
                            .get_feature_transform_matrix(id)
                            .map(|m| {
                                for (c, &val) in m.values.iter().enumerate() {
                                    out[first + c * count + i] = val.to_bits();
                                }
                            })
                            .is_ok(),
                    };
                    bits |= (ok as u32) << property as i32;
                }
                if let Some(found) = found.as_deref_mut() {
                    found[i] = bits;
                }
                any += (bits != 0) as usize;
            }
            Ok(any)
        }
    }

    /// The distinct units with a change of a `kinds` kind ([`change`]) since `cursor`, into
    /// `units` and, if given, what changed into `unit_kinds` (the same length); the cursor
    /// moves on. Start each match at 0: a cursor kept from an earlier match is not detected.
    /// [`Changed::Lost`] says which cursor comes back. More changed units than `units` holds
    /// is an error with the cursor left as it was.
    pub fn units_changed(
        &self,
        cursor: &mut u64,
        kinds: u32,
        units: &mut [i32],
        unit_kinds: Option<&mut [u32]>,
    ) -> Result<Changed> {
        if unit_kinds
            .as_deref()
            .is_some_and(|k| k.len() != units.len())
        {
            return invalid();
        }
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            let changed = self
                .0
                .engine
                .finish(spring_sdk_internal::columns::units_changed(
                    cursor, kinds, units, unit_kinds,
                ))?;
            Ok(match changed {
                spring_sdk_internal::columns::Changed::Units(n) => Changed::Units(n),
                spring_sdk_internal::columns::Changed::Lost => Changed::Lost,
            })
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.UnitsChanged) {
                let query = crate::__sys::ColumnsUnitsChangedQuery {
                    cursor,
                    kinds,
                    units: units.as_mut_ptr(),
                    unitKinds: native::ptr_mut(unit_kinds),
                    capacity: native::len(units.len())?,
                };
                let result = native::run(call, &query);
                let changed = match unsafe { result.error.as_ref() } {
                    Some(error) if error.code == ErrorCode::InvalidState as i32 => {
                        Ok(Changed::Lost)
                    }
                    _ => native::count(&result).map(Changed::Units),
                };
                return self.0.engine.finish(changed);
            }
            let _ = (kinds, units, unit_kinds);
            // 0, which no log issues: a later read with the log starts afresh
            *cursor = 0;
            Ok(Changed::Lost)
        }
    }
}

impl<E: Synced> Columns<'_, '_, E> {
    /// `set_unit_rules_param_f32(unit, name, values[i], los)` for every unit in `units`, in
    /// one engine call: the name built once, every entry stored as the per-unit call stores
    /// it (a value and LOS a unit already has publishes nothing). `done`: a byte per entry,
    /// 1 where the unit took it. Returns how many took it.
    pub fn set_units_rules_param(
        &self,
        name: &str,
        units: &[i32],
        values: &[f32],
        los: i32,
        done: Option<&mut [u8]>,
    ) -> Result<usize> {
        if values.len() != units.len() || done.as_deref().is_some_and(|d| d.len() != units.len()) {
            return invalid();
        }
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            self.0
                .engine
                .finish(spring_sdk_internal::columns::set_units_rules_param(
                    name, units, values, los, done,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.SetUnitsRulesParam) {
                let query = crate::__sys::ColumnsSetRulesParamQuery {
                    name: name.as_ptr().cast(),
                    nameBytes: native::len(name.len())?,
                    ids: units.as_ptr(),
                    count: native::len(units.len())?,
                    values: values.as_ptr(),
                    los,
                    done: native::ptr_mut(done),
                };
                return self
                    .0
                    .engine
                    .finish(native::count(&native::run(call, &query)));
            }
            let mut done = done;
            let mut applied = 0;
            for (i, &unit) in units.iter().enumerate() {
                let ok = self
                    .0
                    .rules_params()
                    .set_unit_rules_param_f32(unit, name, values[i], los)
                    .unwrap_or(false);
                if let Some(done) = done.as_deref_mut() {
                    done[i] = ok as u8;
                }
                applied += ok as usize;
            }
            Ok(applied)
        }
    }

    /// `get_unit_nearest_enemy` of every unit in `units` within its entry of `ranges`, into
    /// `out` (the enemy's ID; -1 none or no such unit), the same answers in one engine call:
    /// the line-of-sight cylinder query (`options` [`nearest::LOS`]) from one pass over each
    /// side's visible enemies, other options one query per unit. Returns how many found one.
    pub fn nearest_enemies(
        &self,
        units: &[i32],
        ranges: &[f32],
        options: u32,
        out: &mut [i32],
    ) -> Result<usize> {
        if ranges.len() != units.len() || out.len() != units.len() || options > 7 {
            return invalid();
        }
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            self.0
                .engine
                .finish(spring_sdk_internal::columns::nearest_enemies(
                    units, ranges, options, out,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.NearestEnemies) {
                let query = crate::__sys::ColumnsNearestEnemiesQuery {
                    ids: units.as_ptr(),
                    count: native::len(units.len())?,
                    ranges: ranges.as_ptr(),
                    options,
                    out: out.as_mut_ptr(),
                };
                return self
                    .0
                    .engine
                    .finish(native::count(&native::run(call, &query)));
            }
            let mut found = 0;
            for (i, &unit) in units.iter().enumerate() {
                out[i] = self
                    .0
                    .units_query()
                    .get_unit_nearest_enemy(
                        unit,
                        ranges[i],
                        crate::units_query::GetUnitNearestEnemyOptions {
                            use_los: options & nearest::LOS != 0,
                            sphere_dist_test: options & nearest::SPHERE != 0,
                            check_sight_dist: options & nearest::SIGHT != 0,
                        },
                    )
                    .unwrap_or(-1);
                found += (out[i] >= 0) as usize;
            }
            Ok(found)
        }
    }

    /// Set the heading and MoveCtrl velocity of every unit in `units` in one engine pass.
    /// `directions`: 6 planes (front xyz, right xyz) of unit-length vectors, as
    /// `set_unit_direction` stores them after normalising (the caller normalises; a vector
    /// off unit length, or holding a NaN, is refused). `velocities`: 3 planes, as
    /// `move_ctrl().set_velocity` (a velocity the unit already has is not written again; a
    /// non-finite one is refused). `done` gets a byte per entry: 1 heading written, 4
    /// velocity written, 8 velocity already that. Returns how many took every part given.
    /// A host without the bulk call (a test double) runs the per-unit setters with the same
    /// refusals and reports 4 for every velocity it writes, never 8.
    pub fn fly_units(
        &self,
        units: &[i32],
        directions: Option<&[f32]>,
        velocities: Option<&[f32]>,
        done: Option<&mut [u8]>,
    ) -> Result<usize> {
        let count = units.len();
        if (directions.is_none() && velocities.is_none())
            || directions.is_some_and(|d| d.len() != 6 * count)
            || velocities.is_some_and(|v| v.len() != 3 * count)
            || done.as_deref().is_some_and(|d| d.len() != count)
        {
            return invalid();
        }
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            self.0
                .engine
                .finish(spring_sdk_internal::columns::fly_units(
                    units, directions, velocities, done,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.FlyUnits) {
                let query = crate::__sys::ColumnsFlyUnitsQuery {
                    ids: units.as_ptr(),
                    count: native::len(count)?,
                    directions: native::ptr(directions),
                    velocities: native::ptr(velocities),
                    done: native::ptr_mut(done),
                };
                return self
                    .0
                    .engine
                    .finish(native::count(&native::run(call, &query)));
            }
            let mut done = done;
            let mut applied = 0;
            for (i, &unit) in units.iter().enumerate() {
                let vector = |values: &[f32], first: usize| crate::Float3 {
                    x: values[first * count + i],
                    y: values[(first + 1) * count + i],
                    z: values[(first + 2) * count + i],
                };
                // the engine's input tests (set_unit_direction would normalise the axes
                // first, the MoveCtrl setter takes any velocity); a kept velocity is not
                // known here: every velocity the setter takes is written (4, never 8)
                let mut flags = 0u8;
                let mut all = true;
                if let Some(d) = directions {
                    if unit_length(vector(d, 0))
                        && unit_length(vector(d, 3))
                        && usable_axes(vector(d, 0), vector(d, 3))
                        && self
                            .0
                            .unit_control()
                            .set_unit_direction(unit, vector(d, 0), vector(d, 3))
                            .unwrap_or(false)
                    {
                        flags |= 1;
                    } else {
                        all = false;
                    }
                }
                if let Some(v) = velocities {
                    let speed = vector(v, 0);
                    if finite_velocity(speed)
                        && self
                            .0
                            .move_ctrl()
                            .set_velocity(unit, speed)
                            .unwrap_or(false)
                    {
                        flags |= 4;
                    } else {
                        all = false;
                    }
                }
                if let Some(done) = done.as_deref_mut() {
                    done[i] = flags;
                }
                applied += all as usize;
            }
            Ok(applied)
        }
    }

    /// Write an integer property ([`UnitColumn::WeaponAimReady`]) of every unit in `units`
    /// from `values`, with its argument (the weapon number) for every unit or one per unit;
    /// returns how many were applied.
    pub fn set_units_i32(
        &self,
        property: UnitColumn,
        units: &[i32],
        arg: ColumnArg<'_>,
        values: &[i32],
        done: Option<&mut [u8]>,
    ) -> Result<usize> {
        if !property.settable() || property.floats() {
            return invalid();
        }
        check_shape(property, units.len(), values.len(), done.as_deref(), arg)?;
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            let (args, shared) = arg.parts();
            let planes =
                unsafe { core::slice::from_raw_parts(values.as_ptr().cast::<u32>(), values.len()) };
            self.0
                .engine
                .finish(spring_sdk_internal::columns::set_units(
                    property as i32,
                    units,
                    args,
                    shared,
                    planes,
                    done,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.SetUnits) {
                let (args, shared) = arg.parts();
                let query = crate::__sys::ColumnsUnitsQuery {
                    property: property as i32,
                    ids: units.as_ptr(),
                    count: native::len(units.len())?,
                    args: native::ptr(args),
                    arg: shared,
                    // read only: the engine reads set-units' planes
                    values: values.as_ptr().cast::<u32>().cast_mut(),
                    valueCount: native::len(values.len())?,
                    flags: native::ptr_mut(done),
                };
                return self
                    .0
                    .engine
                    .finish(native::count(&native::run(call, &query)));
            }
            let mut done = done;
            let mut applied = 0;
            for (i, &unit) in units.iter().enumerate() {
                let ok = match property {
                    UnitColumn::WeaponAimReady => self
                        .0
                        .unit_control()
                        .set_unit_weapon_state(
                            unit,
                            arg.of(i),
                            "aimReady",
                            if values[i] != 0 { 1.0 } else { 0.0 },
                        )
                        .unwrap_or(false),
                    _ => false,
                };
                if let Some(done) = done.as_deref_mut() {
                    done[i] = ok as u8;
                }
                applied += ok as usize;
            }
            Ok(applied)
        }
    }

    /// Write a float property of every unit in `units` from `values` (planes as for reads);
    /// returns how many were applied.
    pub fn set_units_f32(
        &self,
        property: UnitColumn,
        units: &[i32],
        values: &[f32],
        done: Option<&mut [u8]>,
    ) -> Result<usize> {
        self.set_units_f32_with(property, units, ColumnArg::None, values, done)
    }

    /// [`Self::set_units_f32`] with the property's argument (a weapon number) for every unit or
    /// one per unit.
    pub fn set_units_f32_with(
        &self,
        property: UnitColumn,
        units: &[i32],
        arg: ColumnArg<'_>,
        values: &[f32],
        done: Option<&mut [u8]>,
    ) -> Result<usize> {
        if !property.settable() || !property.floats() {
            return invalid();
        }
        check_shape(property, units.len(), values.len(), done.as_deref(), arg)?;
        self.0.engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            let (args, shared) = arg.parts();
            let planes =
                unsafe { core::slice::from_raw_parts(values.as_ptr().cast::<u32>(), values.len()) };
            self.0
                .engine
                .finish(spring_sdk_internal::columns::set_units(
                    property as i32,
                    units,
                    args,
                    shared,
                    planes,
                    done,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if let Some(call) = native::api(&self.0.engine).and_then(|api| api.SetUnits) {
                let (args, shared) = arg.parts();
                let query = crate::__sys::ColumnsUnitsQuery {
                    property: property as i32,
                    ids: units.as_ptr(),
                    count: native::len(units.len())?,
                    args: native::ptr(args),
                    arg: shared,
                    // read only: the engine reads set-units' planes
                    values: values.as_ptr().cast::<u32>().cast_mut(),
                    valueCount: native::len(values.len())?,
                    flags: native::ptr_mut(done),
                };
                return self
                    .0
                    .engine
                    .finish(native::count(&native::run(call, &query)));
            }
            let mut done = done;
            let count = units.len();
            let at = |plane: usize, i: usize| values[plane * count + i];
            let mut applied = 0;
            for (i, &unit) in units.iter().enumerate() {
                let vector = |first: usize| crate::Float3 {
                    x: at(first, i),
                    y: at(first + 1, i),
                    z: at(first + 2, i),
                };
                let ok = match property {
                    UnitColumn::MoveCtrlVelocity => self
                        .0
                        .move_ctrl()
                        .set_velocity(unit, vector(0))
                        .unwrap_or(false),
                    UnitColumn::Direction => self
                        .0
                        .unit_control()
                        .set_unit_direction(unit, vector(0), vector(3))
                        .unwrap_or(false),
                    UnitColumn::WeaponReloadFrame | UnitColumn::WeaponReloadTime => self
                        .0
                        .unit_control()
                        .set_unit_weapon_state(
                            unit,
                            arg.of(i),
                            if property == UnitColumn::WeaponReloadFrame {
                                "reloadFrame"
                            } else {
                                "reloadTime"
                            },
                            at(0, i),
                        )
                        .unwrap_or(false),
                    _ => false,
                };
                if let Some(done) = done.as_deref_mut() {
                    done[i] = ok as u8;
                }
                applied += ok as usize;
            }
            Ok(applied)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::UnitColumn;

    #[test]
    fn weapon_reloads_read_and_write() {
        // get-units refused the reload columns once (every read came back not found)
        for property in [UnitColumn::WeaponReloadFrame, UnitColumn::WeaponReloadTime] {
            assert!(property.floats() && property.settable() && !property.set_only());
        }
        for property in [
            UnitColumn::MoveCtrlVelocity,
            UnitColumn::Direction,
            UnitColumn::WeaponAimReady,
        ] {
            assert!(property.settable() && property.set_only());
        }
    }

    #[cfg(not(target_arch = "wasm32"))]
    #[test]
    fn parallel_axes_are_refused() {
        let v = |x, y, z| crate::Float3 { x, y, z };
        // a valid pair, then parallel, antiparallel and NaN
        assert!(super::usable_axes(v(0.0, 0.0, 1.0), v(1.0, 0.0, 0.0)));
        assert!(!super::usable_axes(v(0.0, 1.0, 0.0), v(0.0, 1.0, 0.0)));
        assert!(!super::usable_axes(v(0.0, 1.0, 0.0), v(0.0, -1.0, 0.0)));
        assert!(!super::usable_axes(v(f32::NAN, 0.0, 1.0), v(1.0, 0.0, 0.0)));
    }
}
