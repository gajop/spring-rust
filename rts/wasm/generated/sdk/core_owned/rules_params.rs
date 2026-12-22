    pub mod rules_params {
        use super::{Result, String, Vec};

        #[repr(i32)]
        #[derive(Debug, Clone, Copy, PartialEq, Eq)]
        pub enum RulesParamLOS {
            RulesparamlosAllied = 2,
            RulesparamlosAlliedMask = 62,
            RulesparamlosInlos = 4,
            RulesparamlosInlosMask = 60,
            RulesparamlosInradar = 16,
            RulesparamlosInradarMask = 48,
            RulesparamlosPrivate = 1,
            RulesparamlosPrivateMask = 63,
            RulesparamlosPublic = 32,
            RulesparamlosTyped = 8,
            RulesparamlosTypedMask = 56,
        }

        #[allow(non_upper_case_globals)]
        impl RulesParamLOS {
            pub const RulesparamlosPublicMask: Self = Self::RulesparamlosPublic;
        }

        #[repr(i32)]
        #[derive(Debug, Clone, Copy, PartialEq, Eq)]
        pub enum RulesParamType {
            RulesparamTypeBool = 0,
            RulesparamTypeFloat = 1,
            RulesparamTypeString = 2,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetFeatureRulesParamQuery {
            pub feature_id: i32,
            pub param_name: String,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct GetFeatureRulesParamResult {
            pub value: RulesParamValue,
            pub los: i32,
            pub exists: bool,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetFeatureRulesParamsQuery {
            pub feature_id: i32,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetFeatureRulesParamsResult {
            pub names: Vec<String>,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetGameRulesParamQuery {
            pub param_name: String,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct GetGameRulesParamResult {
            pub value: RulesParamValue,
            pub los: i32,
            pub exists: bool,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetGameRulesParamsQuery {
            pub unused: u8,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetGameRulesParamsResult {
            pub names: Vec<String>,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetPlayerRulesParamQuery {
            pub player_id: i32,
            pub param_name: String,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct GetPlayerRulesParamResult {
            pub value: RulesParamValue,
            pub los: i32,
            pub exists: bool,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetPlayerRulesParamsQuery {
            pub player_id: i32,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetPlayerRulesParamsResult {
            pub names: Vec<String>,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetTeamRulesParamQuery {
            pub team_id: i32,
            pub param_name: String,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct GetTeamRulesParamResult {
            pub value: RulesParamValue,
            pub los: i32,
            pub exists: bool,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetTeamRulesParamsQuery {
            pub team_id: i32,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetTeamRulesParamsResult {
            pub names: Vec<String>,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetUnitRulesParamQuery {
            pub unit_id: i32,
            pub param_name: String,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct GetUnitRulesParamResult {
            pub value: RulesParamValue,
            pub los: i32,
            pub exists: bool,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetUnitRulesParamsQuery {
            pub unit_id: i32,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetUnitRulesParamsResult {
            pub names: Vec<String>,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct RulesParamValue {
            pub type_: RulesParamType,
            pub bool_value: bool,
            pub float_value: f32,
            pub string_value: String,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct SetFeatureRulesParamQuery {
            pub feature_id: i32,
            pub param_name: String,
            pub value: RulesParamValue,
            pub los: i32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct SetFeatureRulesParamResult {
            pub success: bool,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct SetGameRulesParamQuery {
            pub param_name: String,
            pub value: RulesParamValue,
            pub los: i32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct SetGameRulesParamResult {
            pub success: bool,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct SetPlayerRulesParamQuery {
            pub player_id: i32,
            pub param_name: String,
            pub value: RulesParamValue,
            pub los: i32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct SetPlayerRulesParamResult {
            pub success: bool,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct SetTeamRulesParamQuery {
            pub team_id: i32,
            pub param_name: String,
            pub value: RulesParamValue,
            pub los: i32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct SetTeamRulesParamResult {
            pub success: bool,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct SetUnitRulesParamQuery {
            pub unit_id: i32,
            pub param_name: String,
            pub value: RulesParamValue,
            pub los: i32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct SetUnitRulesParamResult {
            pub success: bool,
        }

        pub use super::types::{AtmosphereParams, BoolResult, CollisionVolumeData, CommonErrorCode, DefRef, Error, Float2, Float2Result, Float3, Float3Array, Float3Result, Float4, Float4Result, FloatArray, FloatResult, GiveOrderArrayToUnitArrayQuery, GiveOrderArrayToUnitArrayResult, GiveOrderArrayToUnitQuery, GiveOrderArrayToUnitResult, GiveOrderToUnitArrayQuery, GiveOrderToUnitArrayResult, GiveOrderToUnitQuery, GiveOrderToUnitResult, Int2, Int3, Int32Array, Int32Result, MapRenderingParams, NativeCommand, NativeExplosionParams, NativeProjectileParams, NextFloatQuery, NextFloatResult, NextIntQuery, NextIntResult, NextIntUpToQuery, NextIntUpToResult, NumberOrBool, ProjectileTargetRef, ResourcePack, RgbColor, SetSeedQuery, SetSeedResult, SoundEffectParams, StringArray, StringResult, SunLightingParams, UInt32Array, UInt32Result, UnitCostOverrides, UnitHealthValue, UnitTargetRef, WaterParams};

        #[derive(Debug, Clone, PartialEq)]
        pub struct GetFeatureRulesParamValue {
            pub value: RulesParamValue,
            pub los: i32,
            pub exists: bool,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct GetGameRulesParamValue {
            pub value: RulesParamValue,
            pub los: i32,
            pub exists: bool,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct GetPlayerRulesParamValue {
            pub value: RulesParamValue,
            pub los: i32,
            pub exists: bool,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct GetTeamRulesParamValue {
            pub value: RulesParamValue,
            pub los: i32,
            pub exists: bool,
        }

        #[derive(Debug, Clone, PartialEq)]
        pub struct GetUnitRulesParamValue {
            pub value: RulesParamValue,
            pub los: i32,
            pub exists: bool,
        }

        /// Read a rules param. Returns `ErrorCode::NotFound` if absent or hidden.
        #[inline]
        pub fn get_feature_rules_param(feature_id: i32, param_name: &str) -> Result<RulesParamValue> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_feature_rules_param(feature_id, &__blob0, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = GetFeatureRulesParamValue {
                            value: RulesParamValue { type_: { let __value = crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?; match __value {
                            0 => RulesParamType::RulesparamTypeBool,
                            1 => RulesParamType::RulesparamTypeFloat,
                            2 => RulesParamType::RulesparamTypeString,
                            _ => return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32)),
                        } }, bool_value: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, float_value: crate::generated::__core_wire::f32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, string_value: crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? },
                            los: crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                            exists: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                        };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        if !__result.exists { return Err(crate::ApiError::new(crate::ErrorCode::NotFound as i32)); }
                        return Ok(__result.value);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        /// Who may read a rules param: the mask it was set with. Returns `ErrorCode::NotFound` if absent or hidden.
        #[inline]
        pub fn get_feature_rules_param_los(feature_id: i32, param_name: &str) -> Result<i32> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_feature_rules_param(feature_id, &__blob0, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = GetFeatureRulesParamValue {
                            value: RulesParamValue { type_: { let __value = crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?; match __value {
                            0 => RulesParamType::RulesparamTypeBool,
                            1 => RulesParamType::RulesparamTypeFloat,
                            2 => RulesParamType::RulesparamTypeString,
                            _ => return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32)),
                        } }, bool_value: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, float_value: crate::generated::__core_wire::f32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, string_value: crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? },
                            los: crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                            exists: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                        };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        if !__result.exists { return Err(crate::ApiError::new(crate::ErrorCode::NotFound as i32)); }
                        return Ok(__result.los);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        #[inline]
        pub fn get_feature_rules_params(feature_id: i32) -> Result<Vec<String>> {
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_feature_rules_params(feature_id, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = { let __count = crate::generated::__core_wire::u32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? as usize; let mut __items = Vec::with_capacity(__count); for _ in 0..__count { __items.push(crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?); } __items };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        return Ok(__result);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        /// Read a rules param. Returns `ErrorCode::NotFound` if absent or hidden.
        #[inline]
        pub fn get_game_rules_param(param_name: &str) -> Result<RulesParamValue> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_game_rules_param(&__blob0, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = GetGameRulesParamValue {
                            value: RulesParamValue { type_: { let __value = crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?; match __value {
                            0 => RulesParamType::RulesparamTypeBool,
                            1 => RulesParamType::RulesparamTypeFloat,
                            2 => RulesParamType::RulesparamTypeString,
                            _ => return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32)),
                        } }, bool_value: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, float_value: crate::generated::__core_wire::f32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, string_value: crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? },
                            los: crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                            exists: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                        };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        if !__result.exists { return Err(crate::ApiError::new(crate::ErrorCode::NotFound as i32)); }
                        return Ok(__result.value);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        /// Who may read a rules param: the mask it was set with. Returns `ErrorCode::NotFound` if absent or hidden.
        #[inline]
        pub fn get_game_rules_param_los(param_name: &str) -> Result<i32> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_game_rules_param(&__blob0, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = GetGameRulesParamValue {
                            value: RulesParamValue { type_: { let __value = crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?; match __value {
                            0 => RulesParamType::RulesparamTypeBool,
                            1 => RulesParamType::RulesparamTypeFloat,
                            2 => RulesParamType::RulesparamTypeString,
                            _ => return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32)),
                        } }, bool_value: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, float_value: crate::generated::__core_wire::f32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, string_value: crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? },
                            los: crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                            exists: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                        };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        if !__result.exists { return Err(crate::ApiError::new(crate::ErrorCode::NotFound as i32)); }
                        return Ok(__result.los);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        #[inline]
        pub fn get_game_rules_params(unused: u8) -> Result<Vec<String>> {
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_game_rules_params(unused as i32, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = { let __count = crate::generated::__core_wire::u32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? as usize; let mut __items = Vec::with_capacity(__count); for _ in 0..__count { __items.push(crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?); } __items };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        return Ok(__result);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        /// Read a rules param. Returns `ErrorCode::NotFound` if absent or hidden.
        #[inline]
        pub fn get_player_rules_param(player_id: i32, param_name: &str) -> Result<RulesParamValue> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_player_rules_param(player_id, &__blob0, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = GetPlayerRulesParamValue {
                            value: RulesParamValue { type_: { let __value = crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?; match __value {
                            0 => RulesParamType::RulesparamTypeBool,
                            1 => RulesParamType::RulesparamTypeFloat,
                            2 => RulesParamType::RulesparamTypeString,
                            _ => return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32)),
                        } }, bool_value: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, float_value: crate::generated::__core_wire::f32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, string_value: crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? },
                            los: crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                            exists: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                        };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        if !__result.exists { return Err(crate::ApiError::new(crate::ErrorCode::NotFound as i32)); }
                        return Ok(__result.value);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        /// Who may read a rules param: the mask it was set with. Returns `ErrorCode::NotFound` if absent or hidden.
        #[inline]
        pub fn get_player_rules_param_los(player_id: i32, param_name: &str) -> Result<i32> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_player_rules_param(player_id, &__blob0, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = GetPlayerRulesParamValue {
                            value: RulesParamValue { type_: { let __value = crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?; match __value {
                            0 => RulesParamType::RulesparamTypeBool,
                            1 => RulesParamType::RulesparamTypeFloat,
                            2 => RulesParamType::RulesparamTypeString,
                            _ => return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32)),
                        } }, bool_value: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, float_value: crate::generated::__core_wire::f32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, string_value: crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? },
                            los: crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                            exists: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                        };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        if !__result.exists { return Err(crate::ApiError::new(crate::ErrorCode::NotFound as i32)); }
                        return Ok(__result.los);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        #[inline]
        pub fn get_player_rules_params(player_id: i32) -> Result<Vec<String>> {
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_player_rules_params(player_id, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = { let __count = crate::generated::__core_wire::u32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? as usize; let mut __items = Vec::with_capacity(__count); for _ in 0..__count { __items.push(crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?); } __items };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        return Ok(__result);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        /// Read a rules param. Returns `ErrorCode::NotFound` if absent or hidden.
        #[inline]
        pub fn get_team_rules_param(team_id: i32, param_name: &str) -> Result<RulesParamValue> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_team_rules_param(team_id, &__blob0, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = GetTeamRulesParamValue {
                            value: RulesParamValue { type_: { let __value = crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?; match __value {
                            0 => RulesParamType::RulesparamTypeBool,
                            1 => RulesParamType::RulesparamTypeFloat,
                            2 => RulesParamType::RulesparamTypeString,
                            _ => return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32)),
                        } }, bool_value: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, float_value: crate::generated::__core_wire::f32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, string_value: crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? },
                            los: crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                            exists: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                        };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        if !__result.exists { return Err(crate::ApiError::new(crate::ErrorCode::NotFound as i32)); }
                        return Ok(__result.value);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        /// Who may read a rules param: the mask it was set with. Returns `ErrorCode::NotFound` if absent or hidden.
        #[inline]
        pub fn get_team_rules_param_los(team_id: i32, param_name: &str) -> Result<i32> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_team_rules_param(team_id, &__blob0, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = GetTeamRulesParamValue {
                            value: RulesParamValue { type_: { let __value = crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?; match __value {
                            0 => RulesParamType::RulesparamTypeBool,
                            1 => RulesParamType::RulesparamTypeFloat,
                            2 => RulesParamType::RulesparamTypeString,
                            _ => return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32)),
                        } }, bool_value: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, float_value: crate::generated::__core_wire::f32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, string_value: crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? },
                            los: crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                            exists: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                        };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        if !__result.exists { return Err(crate::ApiError::new(crate::ErrorCode::NotFound as i32)); }
                        return Ok(__result.los);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        #[inline]
        pub fn get_team_rules_params(team_id: i32) -> Result<Vec<String>> {
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_team_rules_params(team_id, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = { let __count = crate::generated::__core_wire::u32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? as usize; let mut __items = Vec::with_capacity(__count); for _ in 0..__count { __items.push(crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?); } __items };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        return Ok(__result);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        /// Read a rules param. Returns `ErrorCode::NotFound` if absent or hidden.
        #[inline]
        pub fn get_unit_rules_param(unit_id: i32, param_name: &str) -> Result<RulesParamValue> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_unit_rules_param(unit_id, &__blob0, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = GetUnitRulesParamValue {
                            value: RulesParamValue { type_: { let __value = crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?; match __value {
                            0 => RulesParamType::RulesparamTypeBool,
                            1 => RulesParamType::RulesparamTypeFloat,
                            2 => RulesParamType::RulesparamTypeString,
                            _ => return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32)),
                        } }, bool_value: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, float_value: crate::generated::__core_wire::f32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, string_value: crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? },
                            los: crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                            exists: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                        };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        if !__result.exists { return Err(crate::ApiError::new(crate::ErrorCode::NotFound as i32)); }
                        return Ok(__result.value);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        /// Who may read a rules param: the mask it was set with. Returns `ErrorCode::NotFound` if absent or hidden.
        #[inline]
        pub fn get_unit_rules_param_los(unit_id: i32, param_name: &str) -> Result<i32> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_unit_rules_param(unit_id, &__blob0, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = GetUnitRulesParamValue {
                            value: RulesParamValue { type_: { let __value = crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?; match __value {
                            0 => RulesParamType::RulesparamTypeBool,
                            1 => RulesParamType::RulesparamTypeFloat,
                            2 => RulesParamType::RulesparamTypeString,
                            _ => return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32)),
                        } }, bool_value: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, float_value: crate::generated::__core_wire::f32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?, string_value: crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? },
                            los: crate::generated::__core_wire::i32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                            exists: crate::generated::__core_wire::boolean(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?,
                        };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        if !__result.exists { return Err(crate::ApiError::new(crate::ErrorCode::NotFound as i32)); }
                        return Ok(__result.los);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        #[inline]
        pub fn get_unit_rules_params(unit_id: i32) -> Result<Vec<String>> {
            // Last result size: repeated queries fit on the first call, so the
            // native getter does not run a second time just to size the buffer.
            static __SIZE_HINT: core::sync::atomic::AtomicUsize = core::sync::atomic::AtomicUsize::new(0);
            let mut __output = alloc::vec![0u8; __SIZE_HINT.load(core::sync::atomic::Ordering::Relaxed)];
            loop {
                match crate::generated::dynamic_output::rules_params::get_unit_rules_params(unit_id, &mut __output) {
                    Ok(required) => {
                        __SIZE_HINT.store(required, core::sync::atomic::Ordering::Relaxed);
                        __output.truncate(required);
                        let mut __cursor = 0usize;
                        let __result = { let __count = crate::generated::__core_wire::u32(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))? as usize; let mut __items = Vec::with_capacity(__count); for _ in 0..__count { __items.push(crate::generated::__core_wire::string(&__output, &mut __cursor).ok_or(crate::ApiError::new(crate::ErrorCode::Internal as i32))?); } __items };
                        if !crate::generated::__core_wire::finish(&__output, &mut __cursor, 8) {
                            return Err(crate::ApiError::new(crate::ErrorCode::Internal as i32));
                        }
                        return Ok(__result);
                    }
                    Err(error) if error.error.code == crate::ErrorCode::BufferOverflow as i32 => {
                        __output.resize(error.required, 0);
                    }
                    Err(error) => return Err(error.error),
                }
            }
        }

        #[inline]
        pub fn set_feature_rules_param(feature_id: i32, param_name: &str, value: &RulesParamValue, los: i32) -> Result<bool> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            let __blob1 = { let mut __b = Vec::new(); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(value.type_ as i32).to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(if value.bool_value { 1u32 } else { 0u32 }).to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&value.float_value.to_bits().to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(value.string_value.len() as u32).to_le_bytes()); __b.extend_from_slice(value.string_value.as_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b };
            crate::generated::dynamic_input::rules_params::set_feature_rules_param(feature_id, los, &__blob0, &__blob1)
        }

        #[inline]
        pub fn set_game_rules_param(param_name: &str, value: &RulesParamValue, los: i32) -> Result<bool> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            let __blob1 = { let mut __b = Vec::new(); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(value.type_ as i32).to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(if value.bool_value { 1u32 } else { 0u32 }).to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&value.float_value.to_bits().to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(value.string_value.len() as u32).to_le_bytes()); __b.extend_from_slice(value.string_value.as_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b };
            crate::generated::dynamic_input::rules_params::set_game_rules_param(los, &__blob0, &__blob1)
        }

        #[inline]
        pub fn set_player_rules_param(player_id: i32, param_name: &str, value: &RulesParamValue, los: i32) -> Result<bool> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            let __blob1 = { let mut __b = Vec::new(); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(value.type_ as i32).to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(if value.bool_value { 1u32 } else { 0u32 }).to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&value.float_value.to_bits().to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(value.string_value.len() as u32).to_le_bytes()); __b.extend_from_slice(value.string_value.as_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b };
            crate::generated::dynamic_input::rules_params::set_player_rules_param(player_id, los, &__blob0, &__blob1)
        }

        #[inline]
        pub fn set_team_rules_param(team_id: i32, param_name: &str, value: &RulesParamValue, los: i32) -> Result<bool> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            let __blob1 = { let mut __b = Vec::new(); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(value.type_ as i32).to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(if value.bool_value { 1u32 } else { 0u32 }).to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&value.float_value.to_bits().to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(value.string_value.len() as u32).to_le_bytes()); __b.extend_from_slice(value.string_value.as_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b };
            crate::generated::dynamic_input::rules_params::set_team_rules_param(team_id, los, &__blob0, &__blob1)
        }

        #[inline]
        pub fn set_unit_rules_param(unit_id: i32, param_name: &str, value: &RulesParamValue, los: i32) -> Result<bool> {
            let __blob0 = { let mut __b = Vec::with_capacity(4 + param_name.len()); __b.extend_from_slice(&(param_name.len() as u32).to_le_bytes()); __b.extend_from_slice(param_name.as_bytes()); __b };
            let __blob1 = { let mut __b = Vec::new(); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(value.type_ as i32).to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(if value.bool_value { 1u32 } else { 0u32 }).to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&value.float_value.to_bits().to_le_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b.extend_from_slice(&(value.string_value.len() as u32).to_le_bytes()); __b.extend_from_slice(value.string_value.as_bytes()); while !__b.len().is_multiple_of(4) { __b.push(0); } __b };
            crate::generated::dynamic_input::rules_params::set_unit_rules_param(unit_id, los, &__blob0, &__blob1)
        }

    }

