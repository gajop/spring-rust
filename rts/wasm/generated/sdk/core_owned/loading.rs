    pub mod loading {
        use super::{Result, String, Vec};

        #[repr(i32)]
        #[derive(Debug, Clone, Copy, PartialEq, Eq)]
        pub enum LoadingPhase {
            LoadingPhasePreparing = 1,
            LoadingPhaseStarted = 3,
            LoadingPhaseWaiting = 2,
            LoadingPhaseWorld = 0,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct DrawBootScreenQuery {
            pub unused: u8,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct DrawBootScreenResult {
            pub drawn: bool,
            pub seconds: f32,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetLoadStageQuery {
            pub name: String,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetLoadStageResult {
            pub known: bool,
            pub done: u32,
            pub total: u32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetLoadStateQuery {
            pub unused: u8,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetLoadStateResult {
            pub phase: u32,
            pub world_done: u32,
            pub world_total: u32,
            pub elapsed_micros: u64,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct RequestWorldDrawQuery {
            pub unused: u8,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct RequestWorldDrawResult {
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct SetLoadStageQuery {
            pub name: String,
            pub done: u32,
            pub total: u32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct SetLoadStageResult {
        }

        pub use super::types::{AtmosphereParams, BoolResult, CollisionVolumeData, CommonErrorCode, DefRef, Error, Float2, Float2Result, Float3, Float3Array, Float3Result, Float4, Float4Result, FloatArray, FloatResult, GiveOrderArrayToUnitArrayQuery, GiveOrderArrayToUnitArrayResult, GiveOrderArrayToUnitQuery, GiveOrderArrayToUnitResult, GiveOrderToUnitArrayQuery, GiveOrderToUnitArrayResult, GiveOrderToUnitQuery, GiveOrderToUnitResult, Int2, Int3, Int32Array, Int32Result, MapRenderingParams, NativeCommand, NativeExplosionParams, NativeProjectileParams, NextFloatQuery, NextFloatResult, NextIntQuery, NextIntResult, NextIntUpToQuery, NextIntUpToResult, NumberOrBool, ProjectileTargetRef, ResourcePack, RgbColor, SetSeedQuery, SetSeedResult, SoundEffectParams, StringArray, StringResult, SunLightingParams, UInt32Array, UInt32Result, UnitCostOverrides, UnitHealthValue, UnitTargetRef, WaterParams};

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct DrawBootScreenValue {
            pub drawn: bool,
            pub seconds: f32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetLoadStageValue {
            pub known: bool,
            pub done: u32,
            pub total: u32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetLoadStateValue {
            pub phase: u32,
            pub world_done: u32,
            pub world_total: u32,
            pub elapsed_micros: u64,
        }

        #[inline]
        pub fn draw_boot_screen(unused: u8) -> Result<DrawBootScreenValue> {
            let value = crate::generated::loading::draw_boot_screen(unused)?;
            Ok(DrawBootScreenValue {
                drawn: value.0,
                seconds: value.1
            })
        }

        #[inline]
        pub fn get_load_stage(name: &str) -> Result<GetLoadStageValue> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + name.len()); __b.extend_from_slice(&(name.len() as u32).to_le_bytes()); __b.extend_from_slice(name.as_bytes()); __b };
            let mut __output = [0u8; 12];
            crate::generated::dynamic_input::loading::get_load_stage(&__blob0, &mut __output)?;
            let mut __cursor = 0usize;
            Ok(GetLoadStageValue {
                known: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                done: crate::generated::__core_wire::u32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                total: crate::generated::__core_wire::u32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?
            })
        }

        #[inline]
        pub fn get_load_state(unused: u8) -> Result<GetLoadStateValue> {
            let value = crate::generated::loading::get_load_state(unused)?;
            Ok(GetLoadStateValue {
                phase: value.0,
                world_done: value.1,
                world_total: value.2,
                elapsed_micros: value.3
            })
        }

        #[inline]
        pub fn request_world_draw(unused: u8) -> Result<()> {
            crate::generated::loading::request_world_draw(unused)?;
            Ok(())
        }

        #[inline]
        pub fn set_load_stage(name: &str, done: u32, total: u32) -> Result<()> {
            let mut __core_string_0_scratch = [0u8; 256];
            let __core_string_0_buf = match super::write_cstr(name, &mut __core_string_0_scratch) {
                Some(s) => super::CStrBuf::Stack(s),
                None => super::CStrBuf::Heap(super::str_to_cstr_heap(name)?),
            };
            crate::generated::borrowed::loading::set_load_stage(__core_string_0_buf.as_cstr(), done, total)
        }

    }

