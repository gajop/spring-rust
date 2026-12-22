/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

use crate::{
    ApiError, ErrorCode, Result,
    capabilities::{Game, Local, Synced},
};

impl<E: Local> crate::unsynced_random::UnsyncedRandom<'_, E> {
    // Preserve the former random::unsynced stream: seed once from the engine,
    // then draw locally so rendering cannot change this module's sequence.
    fn with_local_rng<R>(&self, call: impl FnOnce(&mut crate::pcg::Pcg32) -> R) -> Result<R> {
        self._engine.check()?;
        let mut rng = match self._engine.owner.unsynced_rng.get() {
            Some(rng) => rng,
            None => crate::pcg::Pcg32::seeded(self.next_int(i32::MIN, i32::MAX)?),
        };
        let result = call(&mut rng);
        self._engine.owner.unsynced_rng.set(Some(rng));
        self._engine.finish(Ok(result))
    }

    /// Draw from this module's own sequence, in `[0, 1)`.
    /// `next_float` draws directly from the engine's shared unsynced RNG.
    pub fn float(&self) -> Result<f32> {
        self.with_local_rng(crate::pcg::Pcg32::float)
    }

    /// Draw from this module's own sequence, in `[lower, upper]`.
    pub fn int(&self, lower: i32, upper: i32) -> Result<i32> {
        if lower > upper {
            return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
        }
        self.with_local_rng(|rng| rng.int(lower, upper))
    }

    pub fn up_to(&self, upper: i32) -> Result<i32> {
        self.int(1, upper)
    }

    pub fn range(&self, lower: f32, upper: f32) -> Result<f32> {
        Ok(lower + (upper - lower) * self.float()?)
    }

    /// Restart this module's sequence without changing the engine's RNG.
    pub fn seed(&self, seed: i32) -> Result<()> {
        self._engine.check()?;
        self._engine
            .owner
            .unsynced_rng
            .set(Some(crate::pcg::Pcg32::seeded(seed)));
        Ok(())
    }
}

impl<E: Game> crate::game::Game<'_, E> {
    pub fn current_frame(&self) -> Result<i32> {
        let frame = self.get_game_frame()?;
        Ok(((frame.high16 << 16) | (frame.low16 & 0xffff)) as i32)
    }
    pub fn map_size_elmos(&self) -> Result<(i32, i32)> {
        let info = self.get_game_map_info()?;
        Ok((info.map_size_x, info.map_size_z))
    }
}

impl<E: Game> crate::terrain::Terrain<'_, E> {
    pub fn ground_heights(&self, positions: &[[f32; 2]]) -> Result<Vec<f32>> {
        self.get_ground_heights(positions.as_flattened())
    }
}

#[cfg(not(target_arch = "wasm32"))]
fn numeric_param(value: crate::rules_params::RulesParamValue) -> Result<f32> {
    if value.type_ == crate::rules_params::RulesParamType::RulesparamTypeFloat {
        Ok(value.float_value)
    } else {
        Err(ApiError::new(ErrorCode::InvalidArgument as i32))
    }
}
impl<E: Game> crate::rules_params::RulesParams<'_, E> {
    /// Who may read a unit's rules param: the mask it was set with
    /// ([`los`](crate::rules_params::los)). To set a param again as it was, take both this and
    /// its value.
    pub fn get_unit_rules_param_los(&self, unit: i32, name: &str) -> Result<i32> {
        self._engine.check()?;
        #[cfg(target_arch = "wasm32")]
        {
            self._engine.finish(
                spring_sdk_internal::generated::owned::rules_params::get_unit_rules_param_los(
                    unit, name,
                ),
            )
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            let name = std::ffi::CString::new(name)
                .map_err(|_| ApiError::new(ErrorCode::InvalidArgument as i32))?;
            let query = crate::__sys::GetUnitRulesParamQuery {
                unitID: unit,
                paramName: name.as_ptr(),
            };
            // SAFETY: the table is static in the engine.
            let table = unsafe { self._engine.owner.native_tables.rules_params.as_ref() };
            let call = table
                .and_then(|table| table.GetUnitRulesParam)
                .ok_or(ApiError::new(ErrorCode::NotAvailable as i32))?;
            let mut result =
                core::mem::MaybeUninit::<crate::__sys::GetUnitRulesParamResult>::zeroed();
            // SAFETY: the engine fills the result; the name outlives the call.
            let result = unsafe {
                call(&query, result.as_mut_ptr());
                result.assume_init()
            };
            // SAFETY: the error, when there is one, is the engine's own and still held.
            let result = unsafe { crate::native::check_error(result.error) }.and_then(|()| {
                (result.exists)
                    .then_some(result.los)
                    .ok_or(ApiError::new(ErrorCode::NotFound as i32))
            });
            self._engine.finish(result)
        }
    }
    pub fn get_unit_rules_param_f32(&self, unit: i32, name: &str) -> Result<f32> {
        #[cfg(target_arch = "wasm32")]
        {
            self._engine.check()?;
            self._engine
                .finish(spring_sdk_internal::get_unit_rules_param_f32(unit, name))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            numeric_param(self.get_unit_rules_param(unit, name)?)
        }
    }
    pub fn get_game_rules_param_f32(&self, name: &str) -> Result<f32> {
        #[cfg(target_arch = "wasm32")]
        {
            self._engine.check()?;
            self._engine
                .finish(spring_sdk_internal::get_game_rules_param_f32(name))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            numeric_param(self.get_game_rules_param(name)?)
        }
    }
}
impl<E: Synced> crate::rules_params::RulesParams<'_, E> {
    pub fn set_unit_rules_param_f32(
        &self,
        unit: i32,
        name: &str,
        value: f32,
        los: i32,
    ) -> Result<bool> {
        #[cfg(target_arch = "wasm32")]
        {
            self._engine.check()?;
            self._engine
                .finish(spring_sdk_internal::set_unit_rules_param_f32(
                    unit, name, value, los,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        self.set_unit_rules_param(
            unit,
            name,
            &crate::rules_params::RulesParamValue {
                type_: crate::rules_params::RulesParamType::RulesparamTypeFloat,
                bool_value: false,
                float_value: value,
                string_value: String::new(),
            },
            los,
        )
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Hit {
    Unit { id: i32, position: crate::Float3 },
    Feature { id: i32, position: crate::Float3 },
    Ground(crate::Float3),
    Sky(crate::Float3),
}
impl<E: Local> crate::camera::Camera<'_, E> {
    pub fn trace_screen(
        &self,
        x: f32,
        y: f32,
        options: crate::camera::TraceScreenRayOptions,
    ) -> Result<Option<Hit>> {
        let value = self.trace_screen_ray(x, y, options)?;
        Ok(match value.hit_type {
            1 => Some(Hit::Unit {
                id: value.hit_id,
                position: value.hit_pos,
            }),
            2 => Some(Hit::Feature {
                id: value.hit_id,
                position: value.hit_pos,
            }),
            3 => Some(Hit::Ground(value.hit_pos)),
            4 => Some(Hit::Sky(value.hit_pos)),
            _ => None,
        })
    }
    pub fn ground_at(&self, x: f32, y: f32) -> Result<Option<crate::Float3>> {
        Ok(
            match self.trace_screen(
                x,
                y,
                crate::camera::TraceScreenRayOptions {
                    only_coords: true,
                    ..Default::default()
                },
            )? {
                Some(Hit::Ground(position)) => Some(position),
                _ => None,
            },
        )
    }
    pub fn unit_at(&self, x: f32, y: f32) -> Result<Option<i32>> {
        Ok(
            match self.trace_screen(x, y, crate::camera::TraceScreenRayOptions::default())? {
                Some(Hit::Unit { id, .. }) => Some(id),
                _ => None,
            },
        )
    }
}

impl<E: Game> crate::units_pieces::UnitsPieces<'_, E> {
    /// Model-space position of a named piece; `None` when the model has no such piece.
    pub fn position_by_name(&self, unit: i32, name: &str) -> Result<Option<crate::Float3>> {
        let Some(piece) = self
            .get_unit_piece_map(unit)?
            .into_iter()
            .find(|piece| piece.name == name)
        else {
            return Ok(None);
        };
        self.get_unit_piece_position(unit, piece.piece_num)
            .map(Some)
    }
}

impl<E: crate::capabilities::Render> crate::gfx::Gfx<'_, E> {
    pub fn get_view_projection_matrix(&self) -> Result<[f32; 16]> {
        self.get_matrix_data(crate::MATRIX_VIEWPROJECTION)
    }
    pub fn get_view_projection_matrix_inverse(&self) -> Result<[f32; 16]> {
        // Engine-defined matrix selector, shared by both transports.
        self.get_matrix_data(crate::MATRIX_VIEWPROJECTION_INVERSE)
    }
}

impl<E: crate::capabilities::Render> crate::gfx::Gfx<'_, E> {
    /// Compile the supplied stages and set any initial uniforms.
    pub fn compile_shader(
        &self,
        params: crate::ShaderCreateParams<'_>,
    ) -> Result<crate::gfx::CreateShaderValue> {
        let shader = self.create_shader(
            params.definitions,
            params.vertex,
            params.tcs,
            params.tes,
            params.geometry,
            params.fragment,
            params.compute,
            crate::gfx::GfxCreateShaderOptions {
                has_geo_input_type: params.geo_input_type.is_some(),
                geo_input_type: params.geo_input_type.unwrap_or(0),
                has_geo_output_type: params.geo_output_type.is_some(),
                geo_output_type: params.geo_output_type.unwrap_or(0),
                has_geo_output_verts: params.geo_output_verts.is_some(),
                geo_output_verts: params.geo_output_verts.unwrap_or(0),
            },
        )?;
        if shader.shader_id == 0 {
            return Err(ApiError::new(ErrorCode::OperationFailed as i32));
        }
        if params.uniform_ints.is_empty() && params.uniform_floats.is_empty() {
            return Ok(shader);
        }
        let configured = (|| {
            self.use_shader(shader.shader_id)?;
            for uniform in params.uniform_ints {
                let location = self.get_uniform_location(shader.shader_id, uniform.name)?;
                self.uniform_int(location, &[uniform.value], 1)?;
            }
            for uniform in params.uniform_floats {
                let location = self.get_uniform_location(shader.shader_id, uniform.name)?;
                self.uniform(location, &[uniform.value], 1)?;
            }
            Ok::<(), ApiError>(())
        })();
        let unbound = self.use_shader(0);
        configured?;
        unbound?;
        Ok(shader)
    }
}
