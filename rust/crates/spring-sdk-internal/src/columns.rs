// This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
//! One property of many units in one engine call (`spring:columns`).
//!
//! Values travel as planes of 4-byte values: every unit's first component, then every
//! unit's second, and so on. Each entry runs the per-unit import's own engine read or
//! write; an entry that import would refuse is zeroed and marked 0 in `found`.

use crate::{ApiError, ErrorCode, Result, wasm_mut_slice_parts, wasm_slice_parts};

mod raw {
    #[link(wasm_import_module = "spring:columns")]
    unsafe extern "C" {
        #[link_name = "get-units"]
        pub safe fn get_units(
            property: i32,
            ids: i32,
            count: i32,
            args: i32,
            arg: i32,
            out: i32,
            out_bytes: i32,
            found: i32,
        ) -> i64;
        #[link_name = "set-units"]
        pub safe fn set_units(
            property: i32,
            ids: i32,
            count: i32,
            args: i32,
            arg: i32,
            values: i32,
            values_bytes: i32,
            done: i32,
        ) -> i64;
        #[link_name = "get-units-rules-param"]
        pub safe fn get_units_rules_param(
            name: i32,
            name_bytes: i32,
            ids: i32,
            count: i32,
            out: i32,
            found: i32,
        ) -> i64;
        #[link_name = "read-units"]
        pub safe fn read_units(
            fields: i32,
            ids: i32,
            count: i32,
            args: i32,
            arg: i32,
            out: i32,
            out_bytes: i32,
            found: i32,
        ) -> i64;
        #[link_name = "fly-units"]
        pub safe fn fly_units(
            ids: i32,
            count: i32,
            directions: i32,
            velocities: i32,
            done: i32,
        ) -> i64;
        #[link_name = "nearest-enemies"]
        pub safe fn nearest_enemies(
            ids: i32,
            count: i32,
            ranges: i32,
            options: i32,
            out: i32,
        ) -> i64;
        #[link_name = "set-units-rules-param"]
        pub safe fn set_units_rules_param(
            name: i32,
            name_bytes: i32,
            ids: i32,
            count: i32,
            values: i32,
            los: i32,
            done: i32,
        ) -> i64;
        #[link_name = "units-changed"]
        pub safe fn units_changed(
            cursor: i32,
            kinds: i32,
            units: i32,
            unit_kinds: i32,
            capacity: i32,
        ) -> i64;
        #[link_name = "cus-operations"]
        pub safe fn cus_operations(records: i32, count: i32, statuses: i32) -> i64;
        #[link_name = "read-projectiles"]
        pub safe fn read_projectiles(
            fields: i32,
            ids: i32,
            count: i32,
            out: i32,
            out_bytes: i32,
            found: i32,
        ) -> i64;
        #[link_name = "read-features"]
        pub safe fn read_features(
            fields: i32,
            ids: i32,
            count: i32,
            out: i32,
            out_bytes: i32,
            found: i32,
        ) -> i64;
    }
}

fn unpack(packed: i64) -> Result<usize> {
    let packed = packed as u64;
    let status = (packed >> 32) as i32;
    if status != 0 {
        return Err(ApiError::new(status));
    }
    Ok(packed as u32 as usize)
}

fn flags(flags: Option<&mut [u8]>, count: usize) -> Result<i32> {
    match flags {
        None => Ok(0),
        Some(flags) if flags.len() == count => Ok(wasm_mut_slice_parts(flags)?.0),
        Some(_) => Err(ApiError::new(ErrorCode::InvalidArgument as i32)),
    }
}

fn arguments(args: Option<&[i32]>, count: usize) -> Result<i32> {
    match args {
        None => Ok(0),
        Some(args) if args.len() == count => Ok(wasm_slice_parts(args)?.0),
        Some(_) => Err(ApiError::new(ErrorCode::InvalidArgument as i32)),
    }
}

/// Read `property` of every unit in `ids` into `planes` (4-byte values, all of the first
/// component, then all of the second...). `args` gives each entry its argument, else
/// `arg` is every entry's. Returns how many entries were found.
pub fn get_units(
    property: i32,
    ids: &[i32],
    args: Option<&[i32]>,
    arg: i32,
    planes: &mut [u32],
    found: Option<&mut [u8]>,
) -> Result<usize> {
    let count = ids.len();
    let found = flags(found, count)?;
    let args = arguments(args, count)?;
    let (ids, _) = wasm_slice_parts(ids)?;
    let bytes = planes.len() * 4;
    let (out, _) = wasm_mut_slice_parts(planes)?;
    unpack(raw::get_units(
        property,
        ids,
        count as i32,
        args,
        arg,
        out,
        bytes as i32,
        found,
    ))
}

/// Write `property` of every unit in `ids` from `planes`; synced modules only.
pub fn set_units(
    property: i32,
    ids: &[i32],
    args: Option<&[i32]>,
    arg: i32,
    planes: &[u32],
    done: Option<&mut [u8]>,
) -> Result<usize> {
    let count = ids.len();
    let done = flags(done, count)?;
    let args = arguments(args, count)?;
    let (ids, _) = wasm_slice_parts(ids)?;
    let bytes = planes.len() * 4;
    let (values, _) = wasm_slice_parts(planes)?;
    unpack(raw::set_units(
        property,
        ids,
        count as i32,
        args,
        arg,
        values,
        bytes as i32,
        done,
    ))
}

/// The float unit rules parameter `name` of every unit in `ids`, as
/// `get-unit-rules-param-f32` reads it; 0 where it has none.
pub fn get_units_rules_param(
    name: &str,
    ids: &[i32],
    out: &mut [f32],
    found: Option<&mut [u8]>,
) -> Result<usize> {
    let count = ids.len();
    if out.len() != count {
        return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
    }
    let found = flags(found, count)?;
    let (name_pointer, name_bytes) = wasm_slice_parts(name.as_bytes())?;
    let (ids, _) = wasm_slice_parts(ids)?;
    let (out, _) = wasm_mut_slice_parts(out)?;
    unpack(raw::get_units_rules_param(
        name_pointer,
        name_bytes,
        ids,
        count as i32,
        out,
        found,
    ))
}

/// Read every property in `fields` (bit n for property n) of every unit in `ids` in one
/// engine pass: `planes` holds each property's planes in increasing property order; `found`
/// (optional) a bit set per entry for every property read. Returns how many entries had any.
pub fn read_units(
    fields: u32,
    ids: &[i32],
    args: Option<&[i32]>,
    arg: i32,
    planes: &mut [u32],
    found: Option<&mut [u32]>,
) -> Result<usize> {
    let count = ids.len();
    let found = match found {
        None => 0,
        Some(found) if found.len() == count => wasm_mut_slice_parts(found)?.0,
        Some(_) => return Err(ApiError::new(ErrorCode::InvalidArgument as i32)),
    };
    let args = arguments(args, count)?;
    let (ids, _) = wasm_slice_parts(ids)?;
    let bytes = planes.len() * 4;
    let (out, _) = wasm_mut_slice_parts(planes)?;
    unpack(raw::read_units(
        fields as i32,
        ids,
        count as i32,
        args,
        arg,
        out,
        bytes as i32,
        found,
    ))
}

/// Set the heading (`directions`: front xyz, right xyz planes of unit vectors) and MoveCtrl
/// velocity (`velocities`: xyz planes) of every unit in `ids` in one engine pass; synced
/// modules only. `done` gets a byte per entry: 1 heading written, 4 velocity written, 8
/// velocity already that. Returns how many took every part given.
pub fn fly_units(
    ids: &[i32],
    directions: Option<&[f32]>,
    velocities: Option<&[f32]>,
    done: Option<&mut [u8]>,
) -> Result<usize> {
    let count = ids.len();
    let invalid = || ApiError::new(ErrorCode::InvalidArgument as i32);
    let directions = match directions {
        None => 0,
        Some(values) if values.len() == 6 * count => wasm_slice_parts(values)?.0,
        Some(_) => return Err(invalid()),
    };
    let velocities = match velocities {
        None => 0,
        Some(values) if values.len() == 3 * count => wasm_slice_parts(values)?.0,
        Some(_) => return Err(invalid()),
    };
    let done = flags(done, count)?;
    let (ids, _) = wasm_slice_parts(ids)?;
    unpack(raw::fly_units(
        ids,
        count as i32,
        directions,
        velocities,
        done,
    ))
}

/// get-unit-nearest-enemy for every unit in `ids` within its entry of `ranges`, into `out`
/// (the enemy's ID, -1 none or no such unit); `options` bit 0 use LOS, bit 1 sphere distance,
/// bit 2 check sight distance. Synced modules only. Returns how many found one.
pub fn nearest_enemies(
    ids: &[i32],
    ranges: &[f32],
    options: u32,
    out: &mut [i32],
) -> Result<usize> {
    let count = ids.len();
    if ranges.len() != count || out.len() != count {
        return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
    }
    let (ids, _) = wasm_slice_parts(ids)?;
    let (ranges, _) = wasm_slice_parts(ranges)?;
    let (out, _) = wasm_mut_slice_parts(out)?;
    unpack(raw::nearest_enemies(
        ids,
        count as i32,
        ranges,
        options as i32,
        out,
    ))
}

/// `set-unit-rules-param-f32(id, name, values[i], los)` for every unit in `ids`; synced
/// modules only. `done` gets a byte per entry, 1 where the unit took it. Returns how many
/// took it.
pub fn set_units_rules_param(
    name: &str,
    ids: &[i32],
    values: &[f32],
    los: i32,
    done: Option<&mut [u8]>,
) -> Result<usize> {
    let count = ids.len();
    if values.len() != count {
        return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
    }
    let done = flags(done, count)?;
    let (name, name_bytes) = wasm_slice_parts(name.as_bytes())?;
    let (ids, _) = wasm_slice_parts(ids)?;
    let (values, _) = wasm_slice_parts(values)?;
    unpack(raw::set_units_rules_param(
        name,
        name_bytes,
        ids,
        count as i32,
        values,
        los,
        done,
    ))
}

/// What [`units_changed`] found.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Changed {
    /// This many units, in the first entries of the output.
    Units(usize),
    /// The history is lost: every unit may have changed. Where the log may be read (the first
    /// call, too many changes, a savegame loaded in place) the cursor is the log's head: keep
    /// it. Where it may not be read the cursor is 0 and the next read is `Lost` too.
    Lost,
}

/// The distinct units with a change of a `kinds` kind since `cursor` (0 at each match's
/// start), into `units` and `unit_kinds`; `cursor` moves on. More changed units than `units`
/// holds is `BufferOverflow` with the cursor left as it was.
pub fn units_changed(
    cursor: &mut u64,
    kinds: u32,
    units: &mut [i32],
    unit_kinds: Option<&mut [u32]>,
) -> Result<Changed> {
    let capacity = units.len();
    let unit_kinds = match unit_kinds {
        None => 0,
        Some(values) if values.len() == capacity => wasm_mut_slice_parts(values)?.0,
        Some(_) => return Err(ApiError::new(ErrorCode::InvalidArgument as i32)),
    };
    let cursor_pointer = crate::wasm_output_ptr(cursor)?;
    let (units, _) = wasm_mut_slice_parts(units)?;
    let packed = raw::units_changed(
        cursor_pointer,
        kinds as i32,
        units,
        unit_kinds,
        capacity as i32,
    ) as u64;
    let status = (packed >> 32) as i32;
    if status == ErrorCode::InvalidState as i32 {
        return Ok(Changed::Lost);
    }
    if status != 0 {
        return Err(ApiError::new(status));
    }
    Ok(Changed::Units(packed as u32 as usize))
}

/// One `spring:cus` `operation` call's arguments: unit, instance, operation, piece, axis,
/// target, value, then the three floats as bits.
pub type CusOperation = [u32; 10];

/// Runs the records as `spring:cus` `operation` runs them, in order; synced modules only.
/// Two modes: with `statuses`, every record runs and each call's status (0 done) is written;
/// without, the call stops at the first record that fails and runs none after it. Returns how
/// many completed (without statuses, the failed record's index).
pub fn cus_operations(records: &[CusOperation], statuses: Option<&mut [i32]>) -> Result<usize> {
    let count = records.len();
    let statuses = match statuses {
        None => 0,
        Some(out) if out.len() == count => wasm_mut_slice_parts(out)?.0,
        Some(_) => return Err(ApiError::new(ErrorCode::InvalidArgument as i32)),
    };
    let (records, _) = wasm_slice_parts(records)?;
    unpack(raw::cus_operations(records, count as i32, statuses))
}

/// Read every property in `fields` (bit n for projectile property n) of every projectile in
/// `ids` in one engine pass: `planes` holds each property's planes in increasing property order;
/// `found` (optional) a bit set per entry for every property read. Returns how many entries had any.
pub fn read_projectiles(
    fields: u32,
    ids: &[i32],
    planes: &mut [u32],
    found: Option<&mut [u32]>,
) -> Result<usize> {
    let count = ids.len();
    let found = match found {
        None => 0,
        Some(found) if found.len() == count => wasm_mut_slice_parts(found)?.0,
        Some(_) => return Err(ApiError::new(ErrorCode::InvalidArgument as i32)),
    };
    let (ids, _) = wasm_slice_parts(ids)?;
    let bytes = planes.len() * 4;
    let (out, _) = wasm_mut_slice_parts(planes)?;
    unpack(raw::read_projectiles(
        fields as i32,
        ids,
        count as i32,
        out,
        bytes as i32,
        found,
    ))
}

/// Read every property in `fields` (bit n for feature property n) of every feature in `ids`
/// in one engine pass: `planes` holds each property's planes in increasing property order;
/// `found` (optional) a bit set per entry for every property read. Returns how many entries had any.
pub fn read_features(
    fields: u32,
    ids: &[i32],
    planes: &mut [u32],
    found: Option<&mut [u32]>,
) -> Result<usize> {
    let count = ids.len();
    let found = match found {
        None => 0,
        Some(found) if found.len() == count => wasm_mut_slice_parts(found)?.0,
        Some(_) => return Err(ApiError::new(ErrorCode::InvalidArgument as i32)),
    };
    let (ids, _) = wasm_slice_parts(ids)?;
    let bytes = planes.len() * 4;
    let (out, _) = wasm_mut_slice_parts(planes)?;
    unpack(raw::read_features(
        fields as i32,
        ids,
        count as i32,
        out,
        bytes as i32,
        found,
    ))
}
