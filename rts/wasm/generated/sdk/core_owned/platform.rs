    pub mod platform {
        use super::{Result, String, Vec};

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetArchitectureQuery {
            pub unused: u8,
        }

        #[derive(Debug, Clone, PartialEq, Default)]
        pub struct GetArchitectureResult {
            pub architecture: String,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetLocalTimeQuery {
            pub unused: u8,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetLocalTimeResult {
            pub year: i32,
            pub month: i32,
            pub day: i32,
            pub hour: i32,
            pub minute: i32,
            pub second: i32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetProcessorSpeedQuery {
            pub unused: u8,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetProcessorSpeedResult {
            pub speed: f32,
            pub age: f32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct IsHeadlessQuery {
            pub unused: u8,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct IsHeadlessResult {
            pub is_headless: bool,
        }

        pub use super::types::{AtmosphereParams, BoolResult, CollisionVolumeData, CommonErrorCode, DefRef, Error, Float2, Float2Result, Float3, Float3Array, Float3Result, Float4, Float4Result, FloatArray, FloatResult, GiveOrderArrayToUnitArrayQuery, GiveOrderArrayToUnitArrayResult, GiveOrderArrayToUnitQuery, GiveOrderArrayToUnitResult, GiveOrderToUnitArrayQuery, GiveOrderToUnitArrayResult, GiveOrderToUnitQuery, GiveOrderToUnitResult, Int2, Int3, Int32Array, Int32Result, MapRenderingParams, NativeCommand, NativeExplosionParams, NativeProjectileParams, NextFloatQuery, NextFloatResult, NextIntQuery, NextIntResult, NextIntUpToQuery, NextIntUpToResult, NumberOrBool, ProjectileTargetRef, ResourcePack, RgbColor, SetSeedQuery, SetSeedResult, SoundEffectParams, StringArray, StringResult, SunLightingParams, UInt32Array, UInt32Result, UnitCostOverrides, UnitHealthValue, UnitTargetRef, WaterParams};

        #[cfg(target_arch = "wasm32")]
        mod __core_variable_output_get_architecture {
            #[link(wasm_import_module = "spring:platform")]
            unsafe extern "C" {
                #[link_name = "get-architecture"]
                pub safe fn call(punused: i32, output: i32) -> i32;
            }
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetLocalTimeValue {
            pub year: i32,
            pub month: i32,
            pub day: i32,
            pub hour: i32,
            pub minute: i32,
            pub second: i32,
        }

        #[derive(Debug, Clone, Copy, PartialEq, Default)]
        pub struct GetProcessorSpeedValue {
            pub speed: f32,
            pub age: f32,
        }

        #[inline]
        pub fn get_architecture(unused: u8) -> Result<String> {
            #[cfg(target_arch = "wasm32")]
            {
                let mut descriptor = [0u32; 3];
                let mut output = Vec::<u8>::new();
                loop {
                    let descriptor_ptr = crate::wasm_output_ptr(&mut descriptor)?;
                    let (output_ptr, output_capacity) = crate::wasm_mut_slice_parts(&mut output)?;
                    descriptor[0] = output_ptr as u32;
                    descriptor[1] = output_capacity as u32;
                    let status = __core_variable_output_get_architecture::call(unused as i32, descriptor_ptr);
                    let required = descriptor[2] as usize;
                    if status == 0 {
                        output.truncate(required);
                        return Ok(super::decode_core_string(output));
                    }
                    if status != crate::ErrorCode::BufferOverflow as i32 {
                        return Err(crate::ApiError::new(status));
                    }
                    output.resize(required, 0);
                    descriptor[2] = 0;
                }
            }
            #[cfg(not(target_arch = "wasm32"))]
            {
                let _ = (unused as i32);
                Err(unreachable!())
            }
        }

        #[inline]
        pub fn get_local_time(unused: u8) -> Result<GetLocalTimeValue> {
            let value = crate::generated::platform::get_local_time(unused)?;
            Ok(GetLocalTimeValue {
                year: value.0,
                month: value.1,
                day: value.2,
                hour: value.3,
                minute: value.4,
                second: value.5
            })
        }

        #[inline]
        pub fn get_processor_speed(unused: u8) -> Result<GetProcessorSpeedValue> {
            let value = crate::generated::platform::get_processor_speed(unused)?;
            Ok(GetProcessorSpeedValue {
                speed: value.0,
                age: value.1
            })
        }

        #[inline]
        pub fn is_headless(unused: u8) -> Result<bool> {
            let value = crate::generated::platform::is_headless(unused)?;
            Ok(value)
        }

    }

