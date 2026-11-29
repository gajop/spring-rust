/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

//! Version 1 of the frame records returned by the engine's render profiler.

use alloc::vec::Vec;

macro_rules! passes {
    ($($name:ident),+ $(,)?) => {
        #[derive(Debug, Clone, Copy, PartialEq, Eq)]
        #[repr(u32)]
        pub enum Pass { $($name),+ }

        impl Pass {
            pub const ALL: &'static [Self] = &[$(Self::$name),+];
        }
    };
}

passes!(
    Draw,
    Genesis,
    Shadows,
    UnitShadows,
    FeatureShadows,
    TerrainShadows,
    Environment,
    World,
    Terrain,
    Decals,
    Foliage,
    Sky,
    OpaqueModels,
    OpaqueUnits,
    UnitDepth,
    DeferredUnits,
    OpaqueFeatures,
    FeatureDepth,
    DeferredFeatures,
    OpaqueProjectiles,
    AlphaModels,
    AlphaUnits,
    AlphaFeatures,
    Particles,
    Water,
    WorldCallin,
    WorldIcons,
    Screen,
    ScreenIcons,
    ScreenEffects,
    Interface,
    RmlUi,
    ScreenPost,
);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ModelKind {
    Unit,
    Feature,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Frame {
    /// Monotonic capture sequence. Gaps indicate lost or overwritten records.
    pub sequence: u32,
    pub draw_frame: u32,
    pub sim_frame: i32,
    /// False if the renderer cannot collect hardware timestamps.
    pub gpu_available: bool,
    pub passes: Vec<PassRecord>,
    pub models: Vec<ModelCount>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PassRecord {
    pub pass: Pass,
    /// None at the root and for passes skipped this frame.
    pub parent: Option<Pass>,
    pub visits: u32,
    pub cpu_ns: u64,
    pub gpu_ns: u64,
    /// Excludes the inclusive durations of the pass's immediate children.
    pub self_cpu_ns: u64,
    pub self_gpu_ns: u64,
    /// Observed direct draw calls, excluding display list invocations.
    pub draw_calls: u64,
    /// Includes each command in a multi-draw and metadata from known lists.
    pub draw_commands: u64,
    pub triangles: u64,
    pub list_calls: u64,
    pub unknown_lists: u64,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ModelCount {
    pub pass: Pass,
    pub kind: ModelKind,
    /// Zero-based selected LOD. Base geometry without a material LOD is level 0.
    pub lod: u32,
    /// Distinct model object IDs that submitted geometry in this pass. In the
    /// unit/feature shadow pass this is the corresponding shadow-caster count.
    pub submitted: u32,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DecodeError {
    UnsupportedVersion(u32),
    MalformedRecord,
}

impl Frame {
    /// Decode the bytes from `spring.profiling().get_render_profile_frame(cursor)`.
    /// Empty bytes mean the engine has no newer completed frame.
    pub fn decode(bytes: &[u8]) -> Result<Option<Self>, DecodeError> {
        if bytes.is_empty() {
            return Ok(None);
        }

        let invalid = DecodeError::MalformedRecord;
        let mut reader = Reader(bytes);
        let version = reader.u32().ok_or(invalid)?;
        if version != 1 {
            return Err(DecodeError::UnsupportedVersion(version));
        }
        let sequence = reader.u32().ok_or(invalid)?;
        let draw_frame = reader.u32().ok_or(invalid)?;
        let sim_frame = reader.u32().ok_or(invalid)? as i32;
        let gpu_available = match reader.u32() {
            Some(0) => false,
            Some(1) => true,
            _ => return Err(invalid),
        };
        if reader.u32() != Some(Pass::ALL.len() as u32) {
            return Err(invalid);
        }

        let passes = Pass::ALL
            .iter()
            .map(|&pass| reader.pass_record(pass))
            .collect::<Option<Vec<_>>>()
            .ok_or(invalid)?;

        if !reader.0.len().is_multiple_of(16) {
            return Err(invalid);
        }
        let mut models = Vec::with_capacity(reader.0.len() / 16);
        while !reader.0.is_empty() {
            models.push(reader.model_count().ok_or(invalid)?);
        }
        Ok(Some(Self {
            sequence,
            draw_frame,
            sim_frame,
            gpu_available,
            passes,
            models,
        }))
    }

    pub fn pass(&self, pass: Pass) -> &PassRecord {
        &self.passes[pass as usize]
    }
}

struct Reader<'a>(&'a [u8]);

impl Reader<'_> {
    fn u32(&mut self) -> Option<u32> {
        let (value, rest) = self.0.split_first_chunk()?;
        self.0 = rest;
        Some(u32::from_le_bytes(*value))
    }

    fn u64(&mut self) -> Option<u64> {
        let (value, rest) = self.0.split_first_chunk()?;
        self.0 = rest;
        Some(u64::from_le_bytes(*value))
    }

    fn pass(&mut self) -> Option<Pass> {
        Pass::ALL.get(self.u32()? as usize).copied()
    }

    fn pass_record(&mut self, pass: Pass) -> Option<PassRecord> {
        let parent = self.pass()?;
        let visits = self.u32()?;
        Some(PassRecord {
            pass,
            parent: (pass != Pass::Draw && visits != 0).then_some(parent),
            visits,
            cpu_ns: self.u64()?,
            gpu_ns: self.u64()?,
            self_cpu_ns: self.u64()?,
            self_gpu_ns: self.u64()?,
            draw_calls: self.u64()?,
            draw_commands: self.u64()?,
            triangles: self.u64()?,
            list_calls: self.u64()?,
            unknown_lists: self.u64()?,
        })
    }

    fn model_count(&mut self) -> Option<ModelCount> {
        let pass = self.pass()?;
        let kind = match self.u32()? {
            0 => ModelKind::Unit,
            1 => ModelKind::Feature,
            _ => return None,
        };
        Some(ModelCount {
            pass,
            kind,
            lod: self.u32()?,
            submitted: self.u32()?,
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decode_frame_and_validate_length() {
        let mut bytes = Vec::new();
        for field in [1u32, 31, 901, 450, 1, Pass::ALL.len() as u32] {
            bytes.extend(field.to_le_bytes());
        }
        for &pass in Pass::ALL {
            bytes.extend((Pass::OpaqueUnits as u32).to_le_bytes());
            bytes.extend(u32::from(pass == Pass::UnitDepth).to_le_bytes());
            for field in 1..=9u64 {
                bytes.extend(field.to_le_bytes());
            }
        }
        for field in [Pass::UnitDepth as u32, 0, 2, 64] {
            bytes.extend(field.to_le_bytes());
        }
        let frame = Frame::decode(&bytes).unwrap().unwrap();
        assert_eq!(
            (frame.sequence, frame.draw_frame, frame.sim_frame),
            (31, 901, 450)
        );
        assert!(frame.gpu_available);
        let depth = frame.pass(Pass::UnitDepth);
        assert_eq!(depth.parent, Some(Pass::OpaqueUnits));
        assert_eq!(depth.cpu_ns, 1);
        assert_eq!(depth.triangles, 7);
        assert_eq!(frame.models[0].lod, 2);
        assert_eq!(frame.models[0].submitted, 64);
        assert_eq!(
            Frame::decode(&bytes[..bytes.len() - 1]),
            Err(DecodeError::MalformedRecord)
        );
        assert_eq!(Frame::decode(&[]), Ok(None));
    }
}
