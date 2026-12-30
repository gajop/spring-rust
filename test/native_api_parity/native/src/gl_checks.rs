use super::*;
use serde_json::{Map, Value};
use spring_native::constants::*;
use std::ffi::CStr;

const PARITY_VERTEX_SHADER: &str = r#"#version 120
uniform float u_scalar;
uniform float u_floatArray[2];
uniform vec2 u_vector;
uniform int u_int;
uniform int u_intArray[2];
uniform mat4 u_matrix;
void main() {
    float offset = u_scalar + u_floatArray[0] + u_vector.x + float(u_int) +
        float(u_intArray[0]) + u_matrix[0][0];
    gl_Position = gl_Vertex + vec4(offset * 0.0001);
}
"#;

const PARITY_FRAGMENT_SHADER: &str = r#"#version 120
uniform float u_scalar;
uniform float u_floatArray[2];
uniform vec2 u_vector;
uniform int u_int;
uniform int u_intArray[2];
uniform mat4 u_matrix;
uniform vec4 u_color;
void main() {
    float offset = u_scalar + u_floatArray[1] + u_vector.y + float(u_int) +
        float(u_intArray[1]) + u_matrix[1][1];
    gl_FragColor = u_color + vec4(offset * 0.0001);
}
"#;

fn rounded(value: f32) -> Value {
    // Lua's fixture deliberately represents non-finite values, and the
    // engine's shadow parameters can use a very large finite sentinel for
    // the same unbounded value.  Normalize both forms before arithmetic can
    // overflow serde_json's number representation into `null`.
    if value == f32::INFINITY || value > 1.0e30 {
        return serde_json::json!("inf");
    }
    if value == f32::NEG_INFINITY || value < -1.0e30 {
        return serde_json::json!("-inf");
    }
    if value.is_nan() {
        return serde_json::json!("nan");
    }
    let value = (value * 100_000.0).round() / 100_000.0;
    let value = ((value as f64) * 100_000_000.0).round() / 100_000_000.0;
    if value.fract() == 0.0 {
        serde_json::json!(value as i64)
    } else {
        serde_json::json!(value)
    }
}

fn values(values: impl IntoIterator<Item = f32>) -> Vec<Value> {
    values.into_iter().map(rounded).collect()
}

fn record(result: &mut Map<String, Value>, name: &str, values: Vec<Value>) {
    result.insert(
        name.to_owned(),
        serde_json::json!({
            "n": values.len(),
            "values": values,
        }),
    );
}

fn record_void(result: &mut Map<String, Value>, name: &str) {
    record(result, name, Vec::new());
}

fn json_values_equal(left: &Value, right: &Value) -> bool {
    match (left, right) {
        (Value::Number(left), Value::Number(right)) => {
            let Some(left) = left.as_f64() else {
                return false;
            };
            let Some(right) = right.as_f64() else {
                return false;
            };
            (left - right).abs() <= 1.0e-5
                || (left - right).abs() <= 1.0e-6 * left.abs().max(right.abs())
        }
        (Value::Array(left), Value::Array(right)) => {
            left.len() == right.len()
                && left
                    .iter()
                    .zip(right)
                    .all(|(left, right)| json_values_equal(left, right))
        }
        (Value::Object(left), Value::Object(right)) => {
            left.len() == right.len()
                && left.iter().all(|(key, left)| {
                    right
                        .get(key)
                        .is_some_and(|right| json_values_equal(left, right))
                })
        }
        _ => left == right,
    }
}

fn compare_result(message: &Value, actual: Map<String, Value>, label: &str) -> Result<(), String> {
    let expected = message
        .get("result")
        .ok_or_else(|| format!("{label} payload is missing `result`"))?;
    let actual = Value::Object(actual);
    if !json_values_equal(expected, &actual) {
        return Err(format!(
            "{label} result mismatch: expected={expected}, actual={actual}"
        ));
    }
    Ok(())
}

fn atlas_entries_value(entries: &[spring_native::sys::GfxAtlasTextureEntry]) -> Value {
    let mut normalized = entries
        .iter()
        .map(|entry| {
            let name = if entry.name.is_null() {
                String::new()
            } else {
                unsafe { CStr::from_ptr(entry.name).to_string_lossy().into_owned() }
            };
            (name, [entry.x1, entry.x2, entry.y1, entry.y2])
        })
        .collect::<Vec<_>>();
    normalized.sort_by(|left, right| left.0.cmp(&right.0));
    Value::Array(
        normalized
            .into_iter()
            .map(|(name, coords)| {
                serde_json::json!([
                    name,
                    rounded(coords[0]),
                    rounded(coords[1]),
                    rounded(coords[2]),
                    rounded(coords[3]),
                ])
            })
            .collect(),
    )
}

fn fixture_i32(message: &Value, field: &str) -> Result<i32, String> {
    message
        .get("fixture")
        .and_then(|fixture| fixture.get(field))
        .and_then(Value::as_i64)
        .and_then(|value| i32::try_from(value).ok())
        .ok_or_else(|| format!("missing integer fixture field `{field}`"))
}

fn value_result(
    floats: [f32; 4],
    count: u32,
    bool_value: bool,
    has_bool: bool,
    string_value: Option<String>,
) -> Vec<Value> {
    let mut result = values(floats.into_iter().take(count as usize));
    if has_bool {
        result.push(serde_json::json!(bool_value));
    }
    if let Some(value) = string_value {
        result.push(serde_json::json!(value));
    }
    result
}

impl NativeApiParity {
    pub(crate) fn check_gl_state_queries(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        record(
            &mut actual,
            "gl.HasExtension",
            vec![serde_json::json!(gfx
                .has_extension("GL_NATIVE_API_PARITY_NOT_AN_EXTENSION")
                .map_err(|error| format!(
                    "HasExtension failed: {error:?}"
                ))?)],
        );

        let (viewport, viewport_count) = gfx
            .get_number(0x0BA2, 4)
            .map_err(|error| format!("GetNumber(VIEWPORT) failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetNumber",
            values(viewport.into_iter().take(viewport_count as usize)),
        );

        let version = gfx
            .get_string(0x1F02)
            .map_err(|error| format!("GetString(VERSION) failed: {error:?}"))?
            .unwrap_or_else(|| "[NULL]".to_owned());
        record(
            &mut actual,
            "gl.GetString",
            vec![serde_json::json!(version)],
        );

        let (view_size_x, view_size_y) = gfx
            .get_view_sizes()
            .map_err(|error| format!("GetViewSizes failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetViewSizes",
            vec![
                serde_json::json!(view_size_x),
                serde_json::json!(view_size_y),
            ],
        );

        let (near_plane, far_plane, min_range, max_range) = gfx
            .get_view_range(5)
            .map_err(|error| format!("GetViewRange failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetViewRange",
            values([near_plane, far_plane, min_range, max_range]),
        );

        let shadow = gfx
            .get_shadow_map_params()
            .map_err(|error| format!("GetShadowMapParams failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetShadowMapParams",
            values([shadow.x, shadow.y, shadow.z, shadow.w]),
        );

        let atmosphere = gfx
            .get_atmosphere("", "")
            .map_err(|error| format!("GetAtmosphere() failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetAtmosphere",
            value_result(
                atmosphere.0,
                atmosphere.1,
                atmosphere.2,
                atmosphere.3,
                atmosphere.4,
            ),
        );

        let sun = gfx
            .get_sun("", "")
            .map_err(|error| format!("GetSun() failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetSun",
            value_result(sun.0, sun.1, sun.2, sun.3, sun.4),
        );

        let water = gfx
            .get_water_rendering("absorb", "")
            .map_err(|error| format!("GetWaterRendering(absorb) failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetWaterRendering",
            value_result(water.0, water.1, water.2, water.3, water.4),
        );

        let map = gfx
            .get_map_rendering("voidWater", "")
            .map_err(|error| format!("GetMapRendering(voidWater) failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetMapRendering",
            value_result(map.0, map.1, map.2, map.3, map.4),
        );

        let (screen_x, screen_y, screen_z) = gfx
            .get_screen_view_trans()
            .map_err(|error| format!("GetScreenViewTrans failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetScreenViewTrans",
            values([screen_x, screen_y, screen_z]),
        );

        compare_result(message, actual, "gl.state_queries")
    }

    pub(crate) fn check_gl_state_mutations(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }
        void!("gl.ResetState", gfx.reset_state());
        void!("gl.ResetMatrices", gfx.reset_matrices());
        void!("gl.MatrixMode", gfx.matrix_mode(GL_PROJECTION));
        void!("gl.LoadIdentity", gfx.load_identity());
        void!("gl.Translate", gfx.translate(1.0, 2.0, 3.0));
        void!("gl.Scale", gfx.scale(2.0, 3.0, 4.0));
        void!("gl.Rotate", gfx.rotate(15.0, 0.0, 1.0, 0.0));
        void!("gl.PushMatrix", gfx.push_matrix());
        void!("gl.PopMatrix", gfx.pop_matrix());
        void!("gl.Ortho", gfx.ortho(-1.0, 1.0, -1.0, 1.0, 0.1, 100.0));
        void!("gl.Frustum", gfx.frustum(-0.1, 0.1, -0.1, 0.1, 0.1, 100.0));
        void!(
            "gl.LoadMatrix",
            gfx.load_matrix([
                1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0,
            ])
        );
        void!(
            "gl.MultMatrix",
            gfx.mult_matrix([
                1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 1.0, 2.0, 3.0, 1.0,
            ])
        );
        let matrix = gfx
            .get_matrix_data(GL_PROJECTION)
            .map_err(|error| format!("GetMatrixData failed: {error:?}"))?;
        record(&mut actual, "gl.GetMatrixData", values(matrix));
        void!("gl.MatrixMode.restore", gfx.matrix_mode(GL_MODELVIEW));
        void!("gl.ResetMatrices.restore", gfx.reset_matrices());

        void!(
            "gl.DepthTest",
            gfx.depth_test(spring_native::GfxDepthTestOptions {
                enable: true,
                set_func: true,
                func: GL_LEQUAL,
            })
        );
        void!("gl.DepthMask", gfx.depth_mask(false));
        void!("gl.Culling", gfx.culling(true));
        void!("gl.Blending", gfx.blending(true));
        void!(
            "gl.BlendFunc",
            gfx.blend_func(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)
        );
        void!("gl.BlendEquation", gfx.blend_equation(GL_FUNC_ADD));
        void!(
            "gl.ColorMask",
            gfx.color_mask(spring_native::GfxColorMaskOptions {
                red: true,
                green: false,
                blue: true,
                alpha: false,
            })
        );
        void!("gl.AlphaToCoverage", gfx.alpha_to_coverage(false));
        void!("gl.StencilTest", gfx.stencil_test(false));
        void!("gl.Scissor", gfx.scissor(0, 0, 64, 64));
        void!("gl.Viewport", gfx.viewport(0, 0, 64, 64));
        void!("gl.LineWidth", gfx.line_width(2.0));
        void!("gl.PointSize", gfx.point_size(3.0));
        void!("gl.Fog", gfx.fog(false));
        void!("gl.Lighting", gfx.lighting(false));
        void!("gl.ResetState.restore", gfx.reset_state());

        compare_result(message, actual, "gl.state_mutations")
    }

    pub(crate) fn check_gl_fixed_immediate(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }
        macro_rules! side_effect {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
            }};
        }

        // Keep this sequence in lockstep with runGlFixedImmediateSurfaceApiTest
        // in the Lua fixture.  The native descriptors use explicit options for
        // Lua's overloaded calls, but the resulting GL state must be identical.
        void!("gl.ResetState", gfx.reset_state());
        void!(
            "gl.DepthTest",
            gfx.depth_test(spring_native::GfxDepthTestOptions {
                enable: true,
                set_func: true,
                func: GL_GREATER,
            })
        );
        void!("gl.Culling", gfx.culling(true));
        side_effect!(
            "gl.BlendFunc",
            gfx.blend_func(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA)
        );
        void!("gl.Blending", gfx.blending(true));
        void!(
            "gl.BlendFuncSeparate",
            gfx.blend_func_separate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO)
        );
        void!(
            "gl.BlendEquationSeparate",
            gfx.blend_equation_separate(GL_FUNC_ADD, GL_FUNC_REVERSE_SUBTRACT)
        );
        void!(
            "gl.ColorMask",
            gfx.color_mask(spring_native::GfxColorMaskOptions {
                red: true,
                green: false,
                blue: true,
                alpha: false,
            })
        );
        void!("gl.AlphaTest", gfx.alpha_test(true, GL_LESS, 0.25));
        void!("gl.AlphaToCoverage", gfx.alpha_to_coverage(false));
        void!("gl.DepthClamp", gfx.depth_clamp(true));
        void!("gl.LogicOp", gfx.logic_op(true, GL_XOR));
        void!("gl.ShadeModel", gfx.shade_model(GL_FLAT));
        void!("gl.Scissor", gfx.scissor(4, 5, 64, 32));
        void!("gl.LineStipple", gfx.line_stipple(2, 0xAAAA));
        void!("gl.PointSprite", gfx.point_sprite(true));
        void!(
            "gl.PolygonMode",
            gfx.polygon_mode(GL_FRONT_AND_BACK, GL_FILL)
        );
        void!("gl.PolygonOffset", gfx.polygon_offset(1.25, 2.5));
        void!("gl.StencilTest", gfx.stencil_test(true));
        void!("gl.StencilFunc", gfx.stencil_func(GL_LEQUAL, 1, 0xFF));
        void!(
            "gl.StencilFuncSeparate",
            gfx.stencil_func_separate(GL_FRONT_AND_BACK, GL_GEQUAL, 2, 0x7F)
        );
        void!("gl.StencilMask", gfx.stencil_mask(0xF0));
        void!(
            "gl.StencilMaskSeparate",
            gfx.stencil_mask_separate(GL_FRONT_AND_BACK, 0x0F)
        );
        void!(
            "gl.StencilOp",
            gfx.stencil_op(0x1E00, GL_REPLACE, GL_INVERT)
        );
        void!(
            "gl.StencilOpSeparate",
            gfx.stencil_op_separate(GL_FRONT_AND_BACK, 0x1E00, GL_ZERO, GL_REPLACE)
        );
        void!("gl.ClipDistance", gfx.clip_distance(0, true));
        void!("gl.ClipPlane", gfx.clip_plane(1, [1.0, 0.0, 0.0, 0.0]));

        // Lua PointParameter expands one six-argument call into four GL
        // operations.  Exercise the same expansion through the native API.
        void!(
            "gl.PointParameter",
            gfx.point_parameter(0x8129, 0.0, [0.5, 0.25, 0.125, 0.0], 3,)
        );
        side_effect!(
            "gl.PointParameter.sizeMin",
            gfx.point_parameter(0x8126, 1.0, [0.0; 4], 1)
        );
        side_effect!(
            "gl.PointParameter.sizeMax",
            gfx.point_parameter(0x8127, 64.0, [0.0; 4], 1)
        );
        side_effect!(
            "gl.PointParameter.sizeFade",
            gfx.point_parameter(0x8128, 8.0, [0.0; 4], 1)
        );
        void!(
            "gl.Light",
            gfx.light(
                0,
                spring_native::GfxLightOptions::default(),
                GL_DIFFUSE,
                [1.0, 0.5, 0.25, 1.0],
                4,
            )
        );
        void!(
            "gl.Material",
            gfx.material(GL_AMBIENT, [0.1, 0.2, 0.3, 1.0], 4)
        );
        void!(
            "gl.TexEnv",
            gfx.tex_env(
                GL_TEXTURE_ENV,
                GL_TEXTURE_ENV_COLOR,
                [0.1, 0.2, 0.3, 0.4],
                4
            )
        );
        void!(
            "gl.MultiTexEnv",
            gfx.multi_tex_env(
                1,
                GL_TEXTURE_ENV,
                GL_TEXTURE_ENV_MODE,
                [GL_MODULATE as f32, 0.0, 0.0, 0.0],
                1
            )
        );
        void!(
            "gl.TexGen",
            gfx.tex_gen(
                GL_S,
                spring_native::GfxTexGenOptions::default(),
                GL_TEXTURE_GEN_MODE,
                [GL_OBJECT_LINEAR as f32, 0.0, 0.0, 0.0],
                1,
            )
        );
        void!(
            "gl.MultiTexGen",
            gfx.multi_tex_gen(
                1,
                GL_T,
                spring_native::GfxMultiTexGenOptions::default(),
                GL_TEXTURE_GEN_MODE,
                [GL_EYE_LINEAR as f32, 0.0, 0.0, 0.0],
                1,
            )
        );
        void!("gl.PushAttrib", gfx.push_attrib(GL_ENABLE_BIT));
        void!("gl.PopAttrib", gfx.pop_attrib());
        void!("gl.MemoryBarrier", gfx.memory_barrier(0));
        void!("gl.DispatchCompute", gfx.dispatch_compute(1, 1, 1, 0));
        void!("gl.ActiveTexture", gfx.active_texture(1));
        side_effect!(
            "gl.ActiveTexture.TexEnv",
            gfx.tex_env(
                GL_TEXTURE_ENV,
                GL_TEXTURE_ENV_MODE,
                [GL_MODULATE as f32, 0.0, 0.0, 0.0],
                1
            )
        );
        side_effect!("gl.ActiveTexture.restore", gfx.active_texture(0));
        void!(
            "gl.ObjectLabel",
            gfx.object_label(GL_TEXTURE, 0, "native-api-parity")
        );
        void!(
            "gl.PushDebugGroup",
            gfx.push_debug_group(1, "native-api-parity", false)
        );
        void!("gl.PopDebugGroup", gfx.pop_debug_group());

        let fixed = |name: &str| {
            gfx.get_fixed_state(name)
                .map_err(|error| format!("GetFixedState({name}) failed: {error:?}"))
        };
        let (bools, bool_count, ints, int_count, _floats, float_count) = fixed("blending")?;
        record(
            &mut actual,
            "gl.GetFixedState.blending",
            std::iter::once(serde_json::json!(bools[0]))
                .chain(
                    ints.into_iter()
                        .take(int_count as usize)
                        .map(|v| serde_json::json!(v)),
                )
                .collect(),
        );
        if bool_count != 1 || float_count != 0 {
            return Err("GetFixedState(blending) returned unexpected slots".to_owned());
        }

        let (bools, bool_count, ints, int_count, _floats, float_count) = fixed("depth")?;
        record(
            &mut actual,
            "gl.GetFixedState.depth",
            vec![
                serde_json::json!(bools[0]),
                serde_json::json!(bools[1]),
                serde_json::json!(ints[0]),
            ],
        );
        if bool_count != 2 || int_count != 1 || float_count != 0 {
            return Err("GetFixedState(depth) returned unexpected slots".to_owned());
        }

        let (bools, bool_count, ints, int_count, _floats, float_count) = fixed("culling")?;
        record(
            &mut actual,
            "gl.GetFixedState.culling",
            vec![serde_json::json!(bools[0]), serde_json::json!(ints[0])],
        );
        if bool_count != 1 || int_count != 1 || float_count != 0 {
            return Err("GetFixedState(culling) returned unexpected slots".to_owned());
        }

        let (bools, bool_count, _ints, int_count, _floats, float_count) = fixed("colorMask")?;
        record(
            &mut actual,
            "gl.GetFixedState.colorMask",
            bools
                .into_iter()
                .take(bool_count as usize)
                .map(|v| serde_json::json!(v))
                .collect(),
        );
        if bool_count != 4 || int_count != 0 || float_count != 0 {
            return Err("GetFixedState(colorMask) returned unexpected slots".to_owned());
        }

        let (bools, bool_count, ints, int_count, floats, float_count) = fixed("alphaTest")?;
        record(
            &mut actual,
            "gl.GetFixedState.alphaTest",
            vec![
                serde_json::json!(bools[0]),
                serde_json::json!(ints[0]),
                rounded(floats[0]),
            ],
        );
        if bool_count != 1 || int_count != 1 || float_count != 1 {
            return Err("GetFixedState(alphaTest) returned unexpected slots".to_owned());
        }

        let (_bools, bool_count, _ints, int_count, floats, float_count) = fixed("lineWidth")?;
        record(
            &mut actual,
            "gl.GetFixedState.lineWidth",
            vec![rounded(floats[0])],
        );
        if bool_count != 0 || int_count != 0 || float_count != 1 {
            return Err("GetFixedState(lineWidth) returned unexpected slots".to_owned());
        }

        let (bools, bool_count, ints, int_count, floats, float_count) = fixed("pointSize")?;
        record(
            &mut actual,
            "gl.GetFixedState.pointSize",
            vec![serde_json::json!(bools[0]), rounded(floats[0])],
        );
        if bool_count != 1 || int_count != 0 || float_count != 1 {
            return Err("GetFixedState(pointSize) returned unexpected slots".to_owned());
        }

        let _ = (ints, floats); // keep the closure destructuring explicit above
        void!("gl.ResetState.restore", gfx.reset_state());
        compare_result(message, actual, "gl.fixed_immediate")
    }

    pub(crate) fn check_gl_immediate_primitives(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }

        void!(
            "gl.Clear",
            gfx.clear(GL_COLOR_BUFFER_BIT, [0.1, 0.2, 0.3, 0.4], 4)
        );
        void!(
            "gl.BeginEnd",
            gfx.begin_end(GL_TRIANGLES, || {
                let _ = gfx.color(0.2, 0.3, 0.4, 0.5);
                let _ = gfx.secondary_color(0.6, 0.7, 0.8);
                let _ = gfx.normal(0.0, 1.0, 0.0);
                let _ = gfx.tex_coord(0.1, 0.2, 0.3, 0.4, 4);
                let _ = gfx.multi_tex_coord(1, 0.2, 0.3, 0.4, 0.5, 4);
                let _ = gfx.fog_coord(0.6);
                let _ = gfx.edge_flag(false);
                let _ = gfx.vertex(0.0, 0.0, 0.0, 1.0, 4);
                let _ = gfx.vertex(1.0, 0.0, 0.0, 1.0, 4);
                let _ = gfx.vertex(0.0, 1.0, 0.0, 1.0, 4);
            })
        );

        let vertices = [
            spring_native::sys::GfxVertexData {
                vertex: [0.0, 0.0, 0.0],
                normal: [0.0, 1.0, 0.0],
                texCoord: [0.0, 0.0],
                color: [1.0, 0.0, 0.0, 1.0],
                hasVertex: true,
                hasNormal: true,
                hasTexCoord: true,
                hasColor: true,
            },
            spring_native::sys::GfxVertexData {
                vertex: [1.0, 0.0, 0.0],
                normal: [0.0, 1.0, 0.0],
                texCoord: [1.0, 0.0],
                color: [0.0, 1.0, 0.0, 1.0],
                hasVertex: true,
                hasNormal: true,
                hasTexCoord: true,
                hasColor: true,
            },
            spring_native::sys::GfxVertexData {
                vertex: [0.0, 1.0, 0.0],
                normal: [0.0, 1.0, 0.0],
                texCoord: [0.0, 1.0],
                color: [0.0, 0.0, 1.0, 1.0],
                hasVertex: true,
                hasNormal: true,
                hasTexCoord: true,
                hasColor: true,
            },
        ];
        void!("gl.Shape", gfx.shape(GL_TRIANGLES, &vertices));
        void!("gl.Rect", gfx.rect(-1.0, -1.0, 1.0, 1.0));
        void!(
            "gl.TexRect",
            gfx.tex_rect(-1.0, -1.0, 1.0, 1.0, 0.1, 0.2, 0.9, 0.8)
        );
        void!("gl.Billboard", gfx.billboard());
        void!(
            "gl.PushPopMatrix",
            gfx.push_pop_matrix(|| {
                let _ = gfx.translate(1.0, 2.0, 3.0);
            })
        );
        void!("gl.UnsafeState", gfx.unsafe_state(GL_BLEND, true, || {}));
        void!("gl.Flush", gfx.flush());
        void!("gl.Finish", gfx.finish());

        gfx.color(0.11, 0.22, 0.33, 0.44)
            .map_err(|error| format!("current color setup failed: {error:?}"))?;
        gfx.normal(0.55, 0.66, 0.77)
            .map_err(|error| format!("current normal setup failed: {error:?}"))?;
        gfx.tex_coord(0.12, 0.23, 0.34, 0.45, 4)
            .map_err(|error| format!("current texcoord setup failed: {error:?}"))?;
        gfx.secondary_color(0.56, 0.67, 0.78)
            .map_err(|error| format!("current secondary color setup failed: {error:?}"))?;
        gfx.fog_coord(0.89)
            .map_err(|error| format!("current fog coordinate setup failed: {error:?}"))?;
        gfx.edge_flag(false)
            .map_err(|error| format!("current edge flag setup failed: {error:?}"))?;

        let read_number = |pname, count| {
            gfx.get_number(pname, count)
                .map_err(|error| format!("GetNumber({pname:#x}) failed: {error:?}"))
        };
        let (raw_values, count) = read_number(0x0B00, 4)?;
        record(
            &mut actual,
            "gl.GetNumber.currentColor",
            values(raw_values.into_iter().take(count as usize)),
        );
        let (raw_values, count) = read_number(0x0B02, 3)?;
        record(
            &mut actual,
            "gl.GetNumber.currentNormal",
            values(raw_values.into_iter().take(count as usize)),
        );
        let (raw_values, count) = read_number(0x0B03, 4)?;
        record(
            &mut actual,
            "gl.GetNumber.currentTexCoord",
            values(raw_values.into_iter().take(count as usize)),
        );
        let (raw_values, count) = read_number(0x8459, 4)?;
        record(
            &mut actual,
            "gl.GetNumber.currentSecondaryColor",
            values(raw_values.into_iter().take(count as usize)),
        );
        let (raw_values, count) = read_number(0x8453, 1)?;
        record(
            &mut actual,
            "gl.GetNumber.currentFogCoord",
            values(raw_values.into_iter().take(count as usize)),
        );
        let (raw_values, count) = read_number(0x0B43, 1)?;
        record(
            &mut actual,
            "gl.GetNumber.edgeFlag",
            values(raw_values.into_iter().take(count as usize)),
        );

        void!("gl.ResetState.restore", gfx.reset_state());
        compare_result(message, actual, "gl.immediate_primitives")
    }

    pub(crate) fn check_gl_shader_uniforms(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }
        macro_rules! side_effect {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
            }};
        }

        let (shader_id, raw_shader_id) = gfx
            .create_shader(
                "",
                PARITY_VERTEX_SHADER,
                "",
                "",
                "",
                PARITY_FRAGMENT_SHADER,
                "",
                spring_native::GfxCreateShaderOptions::default(),
            )
            .map_err(|error| format!("CreateShader failed: {error:?}"))?;
        if shader_id == 0 || raw_shader_id == 0 {
            return Err(format!(
                "CreateShader returned invalid handles: shader={shader_id}, program={raw_shader_id}"
            ));
        }
        record(
            &mut actual,
            "gl.CreateShader",
            vec![serde_json::json!(true), serde_json::json!(true)],
        );

        let shader_log = gfx
            .get_shader_log()
            .map_err(|error| format!("GetShaderLog failed: {error:?}"))?
            .unwrap_or_default();
        record(
            &mut actual,
            "gl.GetShaderLog",
            vec![serde_json::json!(shader_log)],
        );

        record(
            &mut actual,
            "gl.UseShader",
            vec![serde_json::json!(gfx
                .use_shader(shader_id)
                .map_err(|error| format!("UseShader failed: {error:?}"))?)],
        );
        let (subroutine_index, _subroutine_available) = gfx
            .get_subroutine_index(
                shader_id,
                GL_VERTEX_SHADER,
                "native_api_parity_missing_subroutine",
            )
            .map_err(|error| format!("GetSubroutineIndex failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetSubroutineIndex",
            vec![serde_json::json!(subroutine_index)],
        );
        void!(
            "gl.UniformSubroutine",
            gfx.uniform_subroutine(GL_VERTEX_SHADER, 0)
        );
        let (current_program, current_program_count) = gfx
            .get_number(0x8B8D, 1)
            .map_err(|error| format!("GetNumber(CURRENT_PROGRAM) failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetNumber.currentProgram",
            vec![serde_json::json!(
                current_program_count > 0 && current_program[0] > 0.0
            )],
        );

        let uniform_names = [
            "u_scalar",
            "u_floatArray",
            "u_vector",
            "u_int",
            "u_intArray",
            "u_matrix",
            "u_color",
        ];
        let mut locations = std::collections::BTreeMap::new();
        for name in uniform_names {
            let location = gfx
                .get_uniform_location(shader_id, name)
                .map_err(|error| format!("GetUniformLocation({name}) failed: {error:?}"))?;
            locations.insert(name, location);
            record(
                &mut actual,
                &format!("gl.GetUniformLocation.{name}"),
                vec![serde_json::json!(location)],
            );
        }

        let mut active_uniforms = gfx
            .get_active_uniforms(shader_id)
            .map_err(|error| format!("GetActiveUniforms failed: {error:?}"))?
            .into_iter()
            .map(|uniform| {
                let name = unsafe { CStr::from_ptr(uniform.name).to_string_lossy().into_owned() };
                let type_name =
                    unsafe { CStr::from_ptr(uniform.type_).to_string_lossy().into_owned() };
                serde_json::json!([
                    name,
                    type_name,
                    uniform.length,
                    uniform.size,
                    uniform.location
                ])
            })
            .collect::<Vec<_>>();
        active_uniforms.sort_by(|left, right| left[0].as_str().cmp(&right[0].as_str()));
        record(
            &mut actual,
            "gl.GetActiveUniforms",
            vec![Value::Array(active_uniforms)],
        );

        void!(
            "gl.Uniform",
            gfx.uniform(locations["u_scalar"], [1.25, 0.0, 0.0, 0.0], 1)
        );
        side_effect!(
            "gl.Uniform.vector",
            gfx.uniform(locations["u_vector"], [2.0, 3.0, 0.0, 0.0], 2)
        );
        side_effect!(
            "gl.Uniform.color",
            gfx.uniform(locations["u_color"], [0.1, 0.2, 0.3, 0.4], 4)
        );
        void!(
            "gl.UniformInt",
            gfx.uniform_int(locations["u_int"], [7, 0, 0, 0], 1)
        );
        void!(
            "gl.UniformArray",
            gfx.uniform_array_float(locations["u_floatArray"], &[1.5, 2.5], 1)
        );
        side_effect!(
            "gl.UniformArray.int",
            gfx.uniform_array_int(locations["u_intArray"], &[3, 4], 1)
        );
        void!(
            "gl.UniformMatrix",
            gfx.uniform_matrix(
                locations["u_matrix"],
                &[1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0,],
                false,
            )
        );
        void!(
            "gl.ActiveShader",
            gfx.active_shader(shader_id, || {
                let _ = gfx.uniform(locations["u_scalar"], [1.5, 0.0, 0.0, 0.0], 1);
            })
        );
        void!(
            "gl.SetGeometryShaderParameter",
            gfx.set_geometry_shader_parameter(shader_id, 0x8DDC, GL_TRIANGLES as i32)
        );
        void!(
            "gl.SetTesselationShaderParameter",
            gfx.set_tesselation_shader_parameter(0x8E72, 3, [0.0; 4], 0, false)
        );
        let unit_id = fixture_i32(message, "unitID")?;
        let feature_id = fixture_i32(message, "featureID")?;
        record(
            &mut actual,
            "gl.SetUnitBufferUniforms",
            vec![serde_json::json!(gfx
                .set_unit_buffer_uniforms(unit_id, &[1.25, 2.5, 3.75], 2)
                .map_err(|error| format!(
                    "SetUnitBufferUniforms failed: {error:?}"
                ))?)],
        );
        record(
            &mut actual,
            "gl.SetFeatureBufferUniforms",
            vec![serde_json::json!(gfx
                .set_feature_buffer_uniforms(feature_id, &[4.5, 5.75], 1)
                .map_err(|error| format!(
                    "SetFeatureBufferUniforms failed: {error:?}"
                ))?)],
        );

        match gfx
            .get_engine_uniform_buffer_def(0)
            .map_err(|error| format!("GetEngineUniformBufferDef failed: {error:?}"))?
        {
            Some(value) => record(
                &mut actual,
                "gl.GetEngineUniformBufferDef",
                vec![serde_json::json!(value)],
            ),
            None => {}
        }
        let model_definition = gfx
            .get_engine_model_uniform_data_def()
            .map_err(|error| format!("GetEngineModelUniformDataDef failed: {error:?}"))?;
        if let Some(value) = model_definition {
            record(
                &mut actual,
                "gl.GetEngineModelUniformDataDef",
                vec![serde_json::json!(value)],
            );
            let (elements, bytes) = gfx
                .get_engine_model_uniform_data_size()
                .map_err(|error| format!("GetEngineModelUniformDataSize failed: {error:?}"))?;
            record(
                &mut actual,
                "gl.GetEngineModelUniformDataSize",
                vec![serde_json::json!(elements), serde_json::json!(bytes)],
            );
        }

        let restored = gfx
            .use_shader(0)
            .map_err(|error| format!("UseShader(0) failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.UseShader.restore",
            vec![serde_json::json!(restored)],
        );
        let deleted = gfx
            .delete_shader(shader_id)
            .map_err(|error| format!("DeleteShader failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.DeleteShader",
            vec![serde_json::json!(deleted)],
        );
        let invalid = gfx
            .use_shader(shader_id)
            .map_err(|error| format!("UseShader(deleted) failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.UseShader.invalid",
            vec![serde_json::json!(invalid)],
        );

        compare_result(message, actual, "gl.shader_uniforms")
    }

    pub(crate) fn check_gl_texture_resources(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }

        let texture_params = spring_native::sys::GfxTextureParams {
            target: GL_TEXTURE_2D,
            format: GL_RGBA8,
            minFilter: GL_LINEAR,
            magFilter: GL_LINEAR,
            wrapS: GL_CLAMP_TO_EDGE,
            wrapT: GL_CLAMP_TO_EDGE,
            wrapR: GL_CLAMP_TO_EDGE,
            ..spring_native::sys::GfxTextureParams::default()
        };
        let texture_name = gfx
            .create_texture(4, 4, 0, texture_params)
            .map_err(|error| format!("CreateTexture failed: {error:?}"))?
            .ok_or_else(|| "CreateTexture returned no texture name".to_owned())?;
        record(
            &mut actual,
            "gl.CreateTexture",
            vec![serde_json::json!(true)],
        );

        let (xsize, ysize, zsize, texture_id, target, _fbo) = gfx
            .texture_info(&texture_name)
            .map_err(|error| format!("TextureInfo failed: {error:?}"))?;
        actual.insert(
            "gl.TextureInfo".to_owned(),
            serde_json::json!({
                "n": 1,
                "values": [{
                    "xsize": xsize,
                    "ysize": ysize,
                    "zsize": zsize,
                    "target": target,
                }],
            }),
        );
        record(
            &mut actual,
            "gl.TextureInfo.idValid",
            vec![serde_json::json!(texture_id > 0)],
        );

        record(
            &mut actual,
            "gl.Texture",
            vec![serde_json::json!(gfx
                .bind_texture(&texture_name, -1, true)
                .map_err(|error| format!(
                    "Texture bind failed: {error:?}"
                ))?)],
        );
        let changed_params = spring_native::sys::GfxTextureParams {
            minFilter: GL_NEAREST,
            magFilter: GL_NEAREST,
            wrapS: GL_CLAMP_TO_EDGE,
            wrapT: GL_CLAMP_TO_EDGE,
            wrapR: GL_CLAMP_TO_EDGE,
            ..spring_native::sys::GfxTextureParams::default()
        };
        void!(
            "gl.ChangeTextureParams",
            gfx.change_texture_params(&texture_name, changed_params)
        );
        let (binding, binding_count) = gfx
            .get_number(0x8069, 1)
            .map_err(|error| format!("GetNumber(TEXTURE_BINDING_2D) failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetNumber.textureBinding",
            vec![serde_json::json!(binding_count > 0 && binding[0] > 0.0)],
        );
        record(
            &mut actual,
            "gl.Texture.disable",
            vec![serde_json::json!(gfx
                .bind_texture(&texture_name, -1, false)
                .map_err(|error| format!(
                    "Texture disable failed: {error:?}"
                ))?)],
        );
        void!(
            "gl.CopyToTexture",
            gfx.copy_to_texture(&texture_name, 0, 0, 0, 0, 1, 1, GL_TEXTURE_2D, 0)
        );
        void!("gl.GenerateMipmap", gfx.generate_mipmap(&texture_name));
        void!(
            "gl.BindImageTexture",
            gfx.bind_image_texture(0, &texture_name, 0, 0, false, GL_READ_WRITE, GL_RGBA8)
        );

        void!(
            "gl.Clear",
            gfx.clear(GL_COLOR_BUFFER_BIT, [0.21, 0.31, 0.41, 0.51], 4)
        );
        let (pixels, _components) = gfx
            .read_pixels(0, 0, 1, 1, GL_RGBA)
            .map_err(|error| format!("ReadPixels failed: {error:?}"))?;
        record(&mut actual, "gl.ReadPixels", values(pixels));
        record(
            &mut actual,
            "gl.SaveImage",
            vec![serde_json::json!(gfx
                .save_image(
                    0,
                    0,
                    1,
                    1,
                    "native_api_parity_texture.png",
                    spring_native::GfxSaveImageOptions {
                        alpha: false,
                        yflip: false,
                        grayscale16bit: false,
                    },
                    0,
                )
                .map_err(|error| format!("SaveImage failed: {error:?}"))?)],
        );

        let fbo_params = spring_native::sys::GfxTextureParams {
            target: GL_TEXTURE_2D,
            format: GL_RGBA8,
            minFilter: GL_LINEAR,
            magFilter: GL_LINEAR,
            wrapS: GL_CLAMP_TO_EDGE,
            wrapT: GL_CLAMP_TO_EDGE,
            fbo: true,
            fboDepth: true,
            ..spring_native::sys::GfxTextureParams::default()
        };
        let fbo_texture_name = gfx
            .create_texture(4, 4, 0, fbo_params)
            .map_err(|error| format!("CreateTexture(fbo) failed: {error:?}"))?
            .ok_or_else(|| "CreateTexture(fbo) returned no texture name".to_owned())?;
        record(
            &mut actual,
            "gl.CreateTexture.fbo",
            vec![serde_json::json!(true)],
        );
        let mut callback_error = None;
        gfx.render_to_texture(&fbo_texture_name, || {
            if let Err(error) = gfx.clear(GL_COLOR_BUFFER_BIT, [0.21, 0.31, 0.41, 0.51], 4) {
                callback_error = Some(format!("{error:?}"));
            }
        })
        .map_err(|error| format!("RenderToTexture failed: {error:?}"))?;
        if let Some(error) = callback_error {
            return Err(format!("RenderToTexture callback failed: {error}"));
        }
        record_void(&mut actual, "gl.RenderToTexture");
        record(
            &mut actual,
            "gl.DeleteTextureFBO",
            vec![serde_json::json!(gfx
                .delete_texture_fbo(&fbo_texture_name)
                .map_err(|error| format!(
                    "DeleteTextureFBO failed: {error:?}"
                ))?)],
        );
        record(
            &mut actual,
            "gl.DeleteTexture.fbo",
            vec![serde_json::json!(gfx
                .delete_texture(&fbo_texture_name)
                .map_err(|error| format!(
                    "DeleteTexture(fbo) failed: {error:?}"
                ))?)],
        );
        record(
            &mut actual,
            "gl.DeleteTexture",
            vec![serde_json::json!(gfx
                .delete_texture(&texture_name)
                .map_err(|error| format!(
                    "DeleteTexture failed: {error:?}"
                ))?)],
        );

        compare_result(message, actual, "gl.texture_resources")
    }

    pub(crate) fn check_gl_lists_queries(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }

        void!("gl.ResetState", gfx.reset_state());
        let mut list_callback_error = None;
        let list_id = gfx
            .create_list(|| {
                if let Err(error) = gfx.begin_end(GL_TRIANGLES, || {
                    let _ = gfx.color(0.17, 0.27, 0.37, 0.47);
                    let _ = gfx.vertex(0.0, 0.0, 0.0, 1.0, 4);
                    let _ = gfx.vertex(1.0, 0.0, 0.0, 1.0, 4);
                    let _ = gfx.vertex(0.0, 1.0, 0.0, 1.0, 4);
                }) {
                    list_callback_error = Some(format!("{error:?}"));
                }
            })
            .map_err(|error| format!("CreateList failed: {error:?}"))?;
        if let Some(error) = list_callback_error {
            return Err(format!("CreateList callback failed: {error}"));
        }
        record(
            &mut actual,
            "gl.CreateList",
            vec![serde_json::json!(list_id > 0)],
        );
        void!("gl.CallList", gfx.call_list(list_id));
        void!("gl.DeleteList", gfx.delete_list(list_id));

        let query_id = gfx
            .create_query(None)
            .map_err(|error| format!("CreateQuery failed: {error:?}"))?;
        let mut query_callback_error = None;
        gfx.run_query(query_id, || {
            if let Err(error) = gfx.begin_end(GL_TRIANGLES, || {
                let _ = gfx.vertex(0.0, 0.0, 0.0, 1.0, 4);
                let _ = gfx.vertex(1.0, 0.0, 0.0, 1.0, 4);
                let _ = gfx.vertex(0.0, 1.0, 0.0, 1.0, 4);
            }) {
                query_callback_error = Some(format!("{error:?}"));
            }
        })
        .map_err(|error| format!("RunQuery failed: {error:?}"))?;
        if let Some(error) = query_callback_error {
            return Err(format!("RunQuery callback failed: {error}"));
        }
        record_void(&mut actual, "gl.RunQuery");
        record(
            &mut actual,
            "gl.GetQuery",
            vec![serde_json::json!(gfx
                .get_query(query_id)
                .map_err(|error| format!("GetQuery failed: {error:?}"))?)],
        );
        void!("gl.DeleteQuery", gfx.delete_query(query_id));

        compare_result(message, actual, "gl.lists_queries")
    }

    pub(crate) fn check_gl_atlas(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }

        void!("gl.ResetState", gfx.reset_state());
        let texture_params = spring_native::sys::GfxTextureParams {
            target: GL_TEXTURE_2D,
            format: GL_RGBA8,
            minFilter: GL_LINEAR,
            magFilter: GL_LINEAR,
            wrapS: GL_CLAMP_TO_EDGE,
            wrapT: GL_CLAMP_TO_EDGE,
            wrapR: GL_CLAMP_TO_EDGE,
            ..spring_native::sys::GfxTextureParams::default()
        };
        let texture_name = gfx
            .create_texture(4, 4, 0, texture_params)
            .map_err(|error| format!("CreateTexture failed: {error:?}"))?
            .ok_or_else(|| "CreateTexture returned no texture name".to_owned())?;
        let atlas_name = gfx
            .create_texture_atlas(256, 256, 0)
            .map_err(|error| format!("CreateTextureAtlas failed: {error:?}"))?
            .ok_or_else(|| "CreateTextureAtlas returned no atlas name".to_owned())?;
        record(
            &mut actual,
            "gl.CreateTexture",
            vec![serde_json::json!(true)],
        );
        record(
            &mut actual,
            "gl.CreateTextureAtlas",
            vec![serde_json::json!(true)],
        );
        void!(
            "gl.AddAtlasTexture",
            gfx.add_atlas_texture(&atlas_name, &texture_name)
        );
        record(
            &mut actual,
            "gl.FinalizeTextureAtlas",
            vec![serde_json::json!(gfx
                .finalize_texture_atlas(&atlas_name)
                .map_err(|error| format!(
                "FinalizeTextureAtlas failed: {error:?}"
            ))?)],
        );
        let (x1, x2, y1, y2, page) = gfx
            .get_atlas_texture(&atlas_name, &texture_name)
            .map_err(|error| format!("GetAtlasTexture failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetAtlasTexture",
            vec![
                rounded(x1),
                rounded(x2),
                rounded(y1),
                rounded(y2),
                serde_json::json!(page),
            ],
        );
        record(
            &mut actual,
            "gl.DeleteTextureAtlas",
            vec![serde_json::json!(gfx
                .delete_texture_atlas(&atlas_name)
                .map_err(|error| format!(
                    "DeleteTextureAtlas failed: {error:?}"
                ))?)],
        );
        record(
            &mut actual,
            "gl.DeleteTexture",
            vec![serde_json::json!(gfx
                .delete_texture(&texture_name)
                .map_err(|error| format!(
                    "DeleteTexture failed: {error:?}"
                ))?)],
        );

        let engine_atlas = gfx
            .get_engine_atlas_textures("$explosions")
            .map_err(|error| format!("GetEngineAtlasTextures failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetEngineAtlasTextures",
            vec![atlas_entries_value(&engine_atlas)],
        );

        let global_entries = gfx
            .get_global_tex_names()
            .map_err(|error| format!("GetGlobalTexNames failed: {error:?}"))?;
        let mut global_names = global_entries
            .iter()
            .filter_map(|entry| {
                (!entry.name.is_null())
                    .then(|| unsafe { CStr::from_ptr(entry.name).to_string_lossy().into_owned() })
            })
            .collect::<Vec<_>>();
        global_names.sort();
        record(
            &mut actual,
            "gl.GetGlobalTexNames",
            vec![serde_json::json!(global_names)],
        );
        if let Some(name) = global_names.first() {
            let (x1, x2, y1, y2, _page) = gfx
                .get_global_tex_coords(name)
                .map_err(|error| format!("GetGlobalTexCoords failed: {error:?}"))?;
            record(
                &mut actual,
                "gl.GetGlobalTexCoords",
                values([x1, x2, y1, y2]),
            );
        } else {
            record(&mut actual, "gl.GetGlobalTexCoords", Vec::new());
        }

        compare_result(message, actual, "gl.atlas")
    }

    pub(crate) fn check_gl_fbo(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }

        void!("gl.ResetState", gfx.reset_state());
        let texture_params = spring_native::sys::GfxTextureParams {
            target: GL_TEXTURE_2D,
            format: GL_RGBA8,
            minFilter: GL_LINEAR,
            magFilter: GL_LINEAR,
            wrapS: GL_CLAMP_TO_EDGE,
            wrapT: GL_CLAMP_TO_EDGE,
            wrapR: GL_CLAMP_TO_EDGE,
            ..spring_native::sys::GfxTextureParams::default()
        };
        let source_texture = gfx
            .create_texture(4, 4, 0, texture_params)
            .map_err(|error| format!("CreateTexture(source) failed: {error:?}"))?
            .ok_or_else(|| "CreateTexture(source) returned no name".to_owned())?;
        let destination_texture = gfx
            .create_texture(4, 4, 0, texture_params)
            .map_err(|error| format!("CreateTexture(destination) failed: {error:?}"))?
            .ok_or_else(|| "CreateTexture(destination) returned no name".to_owned())?;
        let depth_rbo = gfx
            .create_rbo(4, 4, GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, 0)
            .map_err(|error| format!("CreateRBO failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.CreateTexture",
            vec![serde_json::json!(true)],
        );
        record(
            &mut actual,
            "gl.CreateRBO",
            vec![serde_json::json!(depth_rbo > 0)],
        );
        let (rbo_valid, rbo_target, rbo_format, rbo_xsize, rbo_ysize, rbo_samples) = gfx
            .get_rboinfo(depth_rbo)
            .map_err(|error| format!("GetRBOInfo failed: {error:?}"))?;
        record(&mut actual, "RBO.valid", vec![serde_json::json!(rbo_valid)]);
        record(
            &mut actual,
            "RBO.target",
            vec![serde_json::json!(rbo_target)],
        );
        record(
            &mut actual,
            "RBO.format",
            vec![serde_json::json!(rbo_format)],
        );
        record(&mut actual, "RBO.xsize", vec![serde_json::json!(rbo_xsize)]);
        record(&mut actual, "RBO.ysize", vec![serde_json::json!(rbo_ysize)]);
        record(
            &mut actual,
            "RBO.samples",
            vec![serde_json::json!(rbo_samples)],
        );

        let draw_buffers = [GL_COLOR_ATTACHMENT0];
        let source_name = std::ffi::CString::new(source_texture.clone())
            .map_err(|error| format!("source texture name is invalid: {error}"))?;
        let source_attachments = [
            spring_native::sys::GfxFBOAttachment {
                attachment: GL_COLOR_ATTACHMENT0,
                textureName: source_name.as_ptr(),
                textureTarget: GL_TEXTURE_2D,
                mipLevel: 0,
                rboID: 0,
                useRBO: false,
            },
            spring_native::sys::GfxFBOAttachment {
                attachment: GL_DEPTH_ATTACHMENT,
                textureName: std::ptr::null(),
                textureTarget: 0,
                mipLevel: 0,
                rboID: depth_rbo,
                useRBO: true,
            },
        ];
        let destination_name = std::ffi::CString::new(destination_texture.clone())
            .map_err(|error| format!("destination texture name is invalid: {error}"))?;
        let destination_attachments = [spring_native::sys::GfxFBOAttachment {
            attachment: GL_COLOR_ATTACHMENT0,
            textureName: destination_name.as_ptr(),
            textureTarget: GL_TEXTURE_2D,
            mipLevel: 0,
            rboID: 0,
            useRBO: false,
        }];
        let (source_fbo, _) = gfx
            .create_fbo(GL_FRAMEBUFFER, &source_attachments, &draw_buffers, 0)
            .map_err(|error| format!("CreateFBO(source) failed: {error:?}"))?;
        let (destination_fbo, _) = gfx
            .create_fbo(GL_FRAMEBUFFER, &destination_attachments, &draw_buffers, 0)
            .map_err(|error| format!("CreateFBO(destination) failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.CreateFBO",
            vec![serde_json::json!(source_fbo > 0 && destination_fbo > 0)],
        );

        let (source_valid, source_status) = gfx
            .is_valid_fbo(source_fbo, GL_FRAMEBUFFER)
            .map_err(|error| format!("IsValidFBO(source) failed: {error:?}"))?;
        let (destination_valid, destination_status) = gfx
            .is_valid_fbo(destination_fbo, GL_FRAMEBUFFER)
            .map_err(|error| format!("IsValidFBO(destination) failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.IsValidFBO",
            vec![
                serde_json::json!(source_valid),
                serde_json::json!(source_status),
                serde_json::json!(destination_valid),
                serde_json::json!(destination_status),
            ],
        );

        gfx.set_fboattachment(
            destination_fbo,
            GL_COLOR_ATTACHMENT0,
            &source_texture,
            GL_TEXTURE_2D,
            0,
            0,
            false,
        )
        .map_err(|error| format!("SetFBOAttachment(dynamic) failed: {error:?}"))?;
        gfx.set_fbodraw_buffers(destination_fbo, &[GL_COLOR_ATTACHMENT0])
            .map_err(|error| format!("SetFBODrawBuffers(dynamic) failed: {error:?}"))?;
        gfx.set_fboread_buffer(destination_fbo, GL_COLOR_ATTACHMENT0)
            .map_err(|error| format!("SetFBOReadBuffer(dynamic) failed: {error:?}"))?;
        let (dynamic_valid, dynamic_status) = gfx
            .is_valid_fbo(destination_fbo, GL_FRAMEBUFFER)
            .map_err(|error| format!("IsValidFBO(dynamic) failed: {error:?}"))?;
        record(
            &mut actual,
            "FBO.dynamic attachment keys",
            vec![
                serde_json::json!(dynamic_valid),
                serde_json::json!(dynamic_status),
            ],
        );

        let (previous_fbo, has_previous) =
            gfx.raw_bind_fbo(false, source_fbo, GL_FRAMEBUFFER, 0)
                .map_err(|error| format!("RawBindFBO(bind) failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.RawBindFBO",
            vec![serde_json::json!(previous_fbo)],
        );
        gfx.raw_bind_fbo(true, 0, GL_FRAMEBUFFER, 0)
            .map_err(|error| format!("RawBindFBO(restore) failed: {error:?}"))?;
        record_void(&mut actual, "gl.RawBindFBO.restore");
        let _ = has_previous;

        let mut clear_result = None;
        let mut callback_error = None;
        gfx.active_fbo(source_fbo, GL_FRAMEBUFFER, true, || {
            if let Err(error) = gfx.clear(GL_COLOR_BUFFER_BIT, [0.17, 0.27, 0.37, 0.47], 4) {
                callback_error = Some(format!("Clear failed: {error:?}"));
                return;
            }
            match gfx.clear_attachment_fbo(
                GL_FRAMEBUFFER,
                GL_COLOR_ATTACHMENT0,
                [0.21, 0.31, 0.41, 0.51],
                4,
            ) {
                Ok(value) => clear_result = Some(value),
                Err(error) => {
                    callback_error = Some(format!("ClearAttachmentFBO failed: {error:?}"))
                }
            }
        })
        .map_err(|error| format!("ActiveFBO failed: {error:?}"))?;
        if let Some(error) = callback_error {
            return Err(error);
        }
        record_void(&mut actual, "gl.ActiveFBO");
        record(
            &mut actual,
            "gl.ClearAttachmentFBO",
            vec![serde_json::json!(clear_result.unwrap_or(false))],
        );

        void!(
            "gl.BlitFBO",
            gfx.blit_fbo(
                source_fbo,
                destination_fbo,
                0,
                0,
                4,
                4,
                0,
                0,
                4,
                4,
                GL_COLOR_BUFFER_BIT,
                GL_NEAREST,
            )
        );
        void!("gl.DeleteFBO", gfx.delete_fbo(source_fbo));
        gfx.delete_fbo(destination_fbo)
            .map_err(|error| format!("DeleteFBO(destination) failed: {error:?}"))?;
        void!("gl.DeleteRBO", gfx.delete_rbo(depth_rbo));
        gfx.delete_texture(&source_texture)
            .map_err(|error| format!("DeleteTexture(source) failed: {error:?}"))?;
        gfx.delete_texture(&destination_texture)
            .map_err(|error| format!("DeleteTexture(destination) failed: {error:?}"))?;
        record_void(&mut actual, "gl.DeleteTexture");

        compare_result(message, actual, "gl.fbo")
    }

    pub(crate) fn check_gl_fonts(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }

        void!("gl.ResetState", gfx.reset_state());
        void!("gl.Color", gfx.color(0.31, 0.41, 0.51, 0.61));
        void!("gl.BeginText", gfx.begin_text(false));
        void!("gl.Text", gfx.text("Native parity", 8.0, 8.0, 12.0, ""));
        void!("gl.EndText", gfx.end_text());
        record(
            &mut actual,
            "gl.GetTextWidth",
            vec![rounded(gfx.get_text_width("Native parity").map_err(
                |error| format!("GetTextWidth failed: {error:?}"),
            )?)],
        );
        let (height, descender, lines) = gfx
            .get_text_height("Native parity")
            .map_err(|error| format!("GetTextHeight failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetTextHeight",
            vec![
                rounded(height),
                rounded(descender),
                serde_json::json!(lines),
            ],
        );

        let font_id = gfx
            .load_font("fonts/FreeSansBold.otf", 12, 2, 15.0)
            .map_err(|error| format!("LoadFont failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.LoadFont",
            vec![serde_json::json!(font_id > 0)],
        );
        let (
            path,
            family,
            style,
            size,
            line_height,
            font_descender,
            outline_width,
            outline_weight,
            texture_width,
            texture_height,
        ) = gfx
            .get_font_info(font_id)
            .map_err(|error| format!("GetFontInfo failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.LoadFont.info",
            vec![
                path.map_or(Value::Null, |value| serde_json::json!(value)),
                family.map_or(Value::Null, |value| serde_json::json!(value)),
                style.map_or(Value::Null, |value| serde_json::json!(value)),
                rounded(size),
                rounded(line_height),
                rounded(line_height),
                rounded(font_descender),
                rounded(outline_width),
                rounded(outline_weight),
                serde_json::json!(texture_width),
                serde_json::json!(texture_height),
            ],
        );
        record(
            &mut actual,
            "LuaFont.GetTextWidth",
            vec![rounded(
                gfx.font_get_text_width(font_id, "Native parity", 0.0, 0.0, 12.0, "")
                    .map_err(|error| format!("LuaFont.GetTextWidth failed: {error:?}"))?,
            )],
        );
        let (height, descender, lines) = gfx
            .font_get_text_height(font_id, "Native parity", 0.0, 0.0, 12.0, "")
            .map_err(|error| format!("LuaFont.GetTextHeight failed: {error:?}"))?;
        record(
            &mut actual,
            "LuaFont.GetTextHeight",
            vec![
                rounded(height),
                rounded(descender),
                serde_json::json!(lines),
            ],
        );
        let (wrapped, wrapped_lines) = gfx
            .font_wrap_text(font_id, "one two three four", 20.0, 100.0, 12.0)
            .map_err(|error| format!("LuaFont.WrapText failed: {error:?}"))?;
        record(
            &mut actual,
            "LuaFont.WrapText",
            vec![
                wrapped.map_or(Value::Null, |value| serde_json::json!(value)),
                serde_json::json!(wrapped_lines),
            ],
        );
        void!(
            "LuaFont.SetTextColor",
            gfx.font_set_text_color(font_id, 0.11, 0.22, 0.33, 0.44)
        );
        void!(
            "LuaFont.SetOutlineColor",
            gfx.font_set_outline_color(font_id, 0.55, 0.66, 0.77, 0.88)
        );
        void!(
            "LuaFont.SetAutoOutlineColor",
            gfx.font_set_auto_outline_color(font_id, true)
        );
        void!("LuaFont.Begin", gfx.font_begin(font_id, false));
        void!(
            "LuaFont.Print",
            gfx.font_print(font_id, "Native parity", 8.0, 8.0, 12.0, "")
        );
        void!(
            "LuaFont.PrintWorld",
            gfx.font_print_world(
                font_id,
                "Native parity",
                spring_native::sys::Float3 {
                    x: 0.0,
                    y: 0.0,
                    z: 0.0,
                },
                12.0,
                "",
            )
        );
        void!("LuaFont.End", gfx.font_end(font_id));
        void!(
            "LuaFont.SubmitBuffered",
            gfx.font_submit_buffered(
                font_id,
                spring_native::GfxFontSubmitBufferedOptions {
                    no_billboarding: true,
                    user_defined_blending: false,
                },
            )
        );
        void!("LuaFont.BindTexture", gfx.font_bind_texture(font_id));
        void!("gl.DeleteFont", gfx.delete_font(font_id));
        record(
            &mut actual,
            "gl.AddFallbackFont",
            vec![serde_json::json!(gfx
                .add_fallback_font("fonts/FreeSansBold.otf")
                .map_err(|error| format!(
                    "AddFallbackFont failed: {error:?}"
                ))?)],
        );
        void!("gl.ClearFallbackFonts", gfx.clear_fallback_fonts());
        void!("gl.ResetState.restore", gfx.reset_state());

        compare_result(message, actual, "gl.fonts")
    }

    pub(crate) fn check_gl_minimap(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let geometry = self
            .interface
            .display()
            .get_mini_map_geometry()
            .map_err(|error| format!("GetMiniMapGeometry failed: {error:?}"))?;
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }

        void!(
            "gl.ConfigMiniMap",
            gfx.config_mini_map(geometry.posX, geometry.posY, geometry.sizeX, geometry.sizeY)
        );
        void!("gl.SlaveMiniMap", gfx.slave_mini_map(true));
        void!("gl.DrawMiniMap", gfx.draw_mini_map(true));
        void!("gl.DrawMiniMap.custom", gfx.draw_mini_map(false));
        void!("gl.SlaveMiniMap.restore", gfx.slave_mini_map(false));
        void!(
            "gl.ConfigMiniMap.restore",
            gfx.config_mini_map(geometry.posX, geometry.posY, geometry.sizeX, geometry.sizeY)
        );

        compare_result(message, actual, "gl.minimap")
    }

    pub(crate) fn check_gl_resource_handles(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let mut actual = Map::new();

        let (vao_id, vao_raw_id) = gfx
            .get_vao()
            .map_err(|error| format!("GetVAO failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetVAO",
            vec![serde_json::json!(vao_id != 0 && vao_raw_id != 0)],
        );

        let (vbo_id, vbo_raw_id, vbo_target) = gfx
            .get_vbo(GL_ARRAY_BUFFER, false)
            .map_err(|error| format!("GetVBO failed: {error:?}"))?;
        record(
            &mut actual,
            "gl.GetVBO",
            vec![
                serde_json::json!(vbo_id != 0 && vbo_raw_id != 0),
                serde_json::json!(vbo_target),
            ],
        );

        gfx.delete_vao(vao_id)
            .map_err(|error| format!("VAO:Delete failed: {error:?}"))?;
        record_void(&mut actual, "gl.GetVAO.Delete");
        gfx.delete_vbo(vbo_id)
            .map_err(|error| format!("VBO:Delete failed: {error:?}"))?;
        record_void(&mut actual, "gl.GetVBO.Delete");
        gfx.swap_buffers()
            .map_err(|error| format!("SwapBuffers failed: {error:?}"))?;
        record_void(&mut actual, "gl.SwapBuffers");

        compare_result(message, actual, "gl.resource_handles")
    }

    /// KeepUploadsVBO has no Lua counterpart: every write to a buffer whose uploads the engine does
    /// not keep must leave the GPU with the same bytes as the same write to a buffer whose uploads
    /// it keeps, and answer the same.
    fn check_unkept_uploads(
        &self,
        unit_def_id: u32,
        team_id: i32,
        projectile_id: Option<u32>,
    ) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let attribute =
            |id: i32, type_: u32, size: i32| spring_native::sys::GfxVBOAttributeOptions {
                id,
                type_,
                size,
                normalized: false,
            };
        let make = |keep: bool, target: u32, elements: i32, attributes: &[_]| {
            let (vbo, _, _) = gfx
                .get_vbo(target, false)
                .map_err(|error| format!("GetVBO failed: {error:?}"))?;
            if !keep {
                gfx.keep_uploads_vbo(vbo, false)
                    .map_err(|error| format!("KeepUploadsVBO failed: {error:?}"))?;
            }
            let indices = target == GL_ELEMENT_ARRAY_BUFFER;
            gfx.define_vbo(
                vbo,
                elements,
                indices,
                GL_UNSIGNED_INT,
                false,
                0,
                attributes,
            )
            .map_err(|error| format!("DefineVBO failed: {error:?}"))?;
            Ok::<u32, String>(vbo)
        };
        let same = |what: &str,
                    target: u32,
                    elements: i32,
                    attributes: &[_],
                    write: &dyn Fn(u32) -> Result<Vec<u32>, String>| {
            let mut seen = Vec::new();
            for keep in [true, false] {
                let vbo = make(keep, target, elements, attributes)?;
                let answers =
                    write(vbo).map_err(|error| format!("{what}, keep={keep}: {error}"))?;
                let held = gfx
                    .download_vbo(vbo, -1, 0, elements, true)
                    .map_err(|error| format!("{what}, keep={keep}: DownloadVBO: {error:?}"))?;
                let copy = gfx.download_vbo(vbo, -1, 0, elements, false);
                if copy.is_ok() != keep {
                    return Err(format!(
                        "{what}, keep={keep}: a copy to read: {}",
                        copy.is_ok()
                    ));
                }
                gfx.delete_vbo(vbo)
                    .map_err(|error| format!("{what}: DeleteVBO: {error:?}"))?;
                seen.push((answers, held));
            }
            let [(kept_answers, kept), (answers, held)] = [seen.remove(0), seen.remove(0)];
            if (&kept_answers, &kept) != (&answers, &held) {
                return Err(format!(
                    "{what}: kept {kept_answers:?} {kept:?}, not kept {answers:?} {held:?}"
                ));
            }
            Ok::<Vec<f32>, String>(held)
        };
        let upload = |vbo: u32, data: &[f32], attribute: i32, at: i32| {
            gfx.upload_vbo(vbo, data, attribute, at, 0, 0)
                .map_err(|error| format!("UploadVBO({attribute}, {at}): {error:?}"))
        };
        let numbers = |count: usize| (1..=count).map(|n| n as f32).collect::<Vec<f32>>();

        let floats = [attribute(0, GL_FLOAT, 2), attribute(1, GL_FLOAT, 4)];
        let held = same("floats", GL_ARRAY_BUFFER, 4, &floats, &|vbo| {
            Ok(vec![
                upload(vbo, &numbers(24), -1, 0)?,
                // From the second element, more than fits; then an element and one attribute.
                upload(vbo, &[7.0; 40], -1, 1)?,
                upload(vbo, &[8.0; 9], -1, 2)?,
                // One attribute of two elements: the other keeps its values.
                upload(vbo, &numbers(8), 1, 1)?,
            ])
        })?;
        // What the four uploads above leave, by hand: two values, then four, an element.
        let mut wanted = numbers(24);
        wanted[6..].fill(7.0);
        wanted[12..20].fill(8.0);
        wanted[8..12].copy_from_slice(&[1.0, 2.0, 3.0, 4.0]);
        wanted[14..18].copy_from_slice(&[5.0, 6.0, 7.0, 8.0]);
        if held != wanted {
            return Err(format!("floats: {held:?}, should be {wanted:?}"));
        }
        same("a cleared buffer", GL_ARRAY_BUFFER, 4, &floats, &|vbo| {
            let filled = upload(vbo, &numbers(24), -1, 0)?;
            gfx.clear_vbo(vbo)
                .map_err(|error| format!("ClearVBO: {error:?}"))?;
            Ok(vec![filled])
        })?;
        for source_kept in [true, false] {
            let held = same("a copy", GL_ARRAY_BUFFER, 4, &floats, &|vbo| {
                let source = make(source_kept, GL_ARRAY_BUFFER, 2, &floats)?;
                let sent = upload(source, &numbers(12), -1, 0)?;
                let filled = upload(vbo, &[9.0; 24], -1, 0)?;
                let copied = gfx
                    .copy_to_vbo(source, vbo, 48)
                    .map_err(|error| format!("CopyToVBO: {error:?}"))?;
                gfx.delete_vbo(source)
                    .map_err(|error| format!("DeleteVBO(source): {error:?}"))?;
                // The rest of the buffer is still written to as before.
                let after = upload(vbo, &[3.0; 6], -1, 3)?;
                Ok(vec![sent, filled, u32::from(copied), after])
            })?;
            let mut wanted = numbers(12);
            wanted.extend([9.0; 6]);
            wanted.extend([3.0; 6]);
            if held != wanted {
                return Err(format!("a copy: {held:?}, should be {wanted:?}"));
            }
        }
        let mixed = [attribute(0, GL_FLOAT, 1), attribute(1, GL_UNSIGNED_INT, 2)];
        same("converted values", GL_ARRAY_BUFFER, 4, &mixed, &|vbo| {
            Ok(vec![
                upload(vbo, &numbers(12), -1, 0)?,
                upload(vbo, &[70.0; 40], -1, 2)?,
                upload(vbo, &[80.0; 4], -1, 1)?,
                upload(vbo, &numbers(4), 1, 0)?,
            ])
        })?;
        same("indices", GL_ELEMENT_ARRAY_BUFFER, 8, &[], &|vbo| {
            Ok(vec![
                upload(vbo, &numbers(8), -1, 0)?,
                upload(vbo, &[90.0; 3], -1, 4)?,
                upload(vbo, &[91.0; 9], -1, 6)?,
            ])
        })?;
        let instances = [attribute(0, GL_FLOAT, 2), attribute(1, GL_UNSIGNED_INT, 4)];
        same("instance data", GL_ARRAY_BUFFER, 3, &instances, &|vbo| {
            let filled = upload(vbo, &numbers(18), -1, 0)?;
            let written = gfx
                .instance_data_from_unit_defs_vbo(vbo, &[unit_def_id], 1, team_id, 1)
                .map_err(|error| format!("InstanceDataFromUnitDefsVBO: {error:?}"))?;
            Ok(vec![filled, written])
        })?;
        let projectile_id = projectile_id.ok_or("the fixture has no projectile")?;
        let rows = [0, 1, 2, 3].map(|row| attribute(row, GL_FLOAT, 4));
        let vectors = [attribute(0, GL_FLOAT_VEC4, 4)];
        let matrix = [attribute(0, GL_FLOAT_MAT4, 1)];
        for (what, target, layout) in [
            ("matrix rows", GL_ARRAY_BUFFER, &rows[..]),
            ("matrix vectors", GL_SHADER_STORAGE_BUFFER, &vectors[..]),
            ("matrices", GL_SHADER_STORAGE_BUFFER, &matrix[..]),
        ] {
            same(what, target, 3, layout, &|vbo| {
                let filled = upload(vbo, &numbers(48), -1, 0)?;
                let written = gfx
                    .matrix_data_from_projectiles_vbo(vbo, &[projectile_id], 0, -1, 1)
                    .map_err(|error| format!("MatrixDataFromProjectilesVBO: {error:?}"))?;
                Ok(vec![filled, written])
            })?;
        }
        // An attribute too small for a matrix takes none: it would run past the buffer.
        for keep in [true, false] {
            let vbo = make(
                keep,
                GL_SHADER_STORAGE_BUFFER,
                1,
                &[attribute(0, GL_FLOAT_VEC4, 1)],
            )?;
            let written = gfx.matrix_data_from_projectiles_vbo(vbo, &[projectile_id], 0, -1, 0);
            if written.is_ok() {
                return Err("MatrixDataFromProjectilesVBO took a 16-byte attribute".to_owned());
            }
            gfx.delete_vbo(vbo)
                .map_err(|error| format!("DeleteVBO failed: {error:?}"))?;
        }

        // A first element and a count whose sum overflows an i32 are past the buffer's end.
        let vbo = make(true, GL_ARRAY_BUFFER, 1, &floats)?;
        let (vao, _) = gfx
            .get_vao()
            .map_err(|error| format!("GetVAO failed: {error:?}"))?;
        gfx.attach_vertex_buffer_vao(vao, vbo)
            .map_err(|error| format!("AttachVertexBufferVAO failed: {error:?}"))?;
        if gfx
            .draw_arrays_vao(vao, GL_TRIANGLES, i32::MAX, 1, 0, 0)
            .is_ok()
        {
            return Err("DrawArraysVAO drew past the buffer".to_owned());
        }
        gfx.delete_vao(vao)
            .map_err(|error| format!("DeleteVAO failed: {error:?}"))?;
        gfx.delete_vbo(vbo)
            .map_err(|error| format!("DeleteVBO failed: {error:?}"))?;

        // Settled once the buffer is defined, and never a way into the engine's own model buffers.
        let vbo = make(true, GL_ARRAY_BUFFER, 1, &floats)?;
        if gfx.keep_uploads_vbo(vbo, false).is_ok() {
            return Err("KeepUploadsVBO took a defined buffer".to_owned());
        }
        gfx.delete_vbo(vbo)
            .map_err(|error| format!("DeleteVBO failed: {error:?}"))?;
        let (models, _, _) = gfx
            .get_vbo(GL_ARRAY_BUFFER, false)
            .map_err(|error| format!("GetVBO(models) failed: {error:?}"))?;
        gfx.keep_uploads_vbo(models, false)
            .map_err(|error| format!("KeepUploadsVBO(models) failed: {error:?}"))?;
        gfx.models_vbo(models)
            .map_err(|error| format!("ModelsVBO failed: {error:?}"))?;
        if upload(models, &[0.0; 16], -1, 0).is_ok() {
            return Err("UploadVBO wrote to the engine's model buffer".to_owned());
        }
        gfx.delete_vbo(models)
            .map_err(|error| format!("DeleteVBO(models) failed: {error:?}"))
    }

    pub(crate) fn check_gl_userdata(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let userdata_fixture = message
            .get("userdataFixture")
            .ok_or_else(|| "gl.userdata payload is missing userdataFixture".to_owned())?;
        let fixture_i32 = |field: &str| {
            userdata_fixture
                .get(field)
                .and_then(Value::as_i64)
                .and_then(|value| i32::try_from(value).ok())
                .ok_or_else(|| format!("gl.userdata fixture is missing integer field `{field}`"))
        };
        let unit_id = fixture_i32("unitID")? as u32;
        let feature_id = fixture_i32("featureID")? as u32;
        let unit_def_id = fixture_i32("unitDefID")? as u32;
        let feature_def_id = fixture_i32("featureDefID")? as u32;
        let team_id = fixture_i32("teamID")?;
        let projectile_id = userdata_fixture
            .get("projectileID")
            .and_then(Value::as_i64)
            .and_then(|id| i32::try_from(id).ok())
            .map(|id| id as u32);
        let mut actual = Map::new();

        let attribute =
            |id: i32, type_: u32, size: i32| spring_native::sys::GfxVBOAttributeOptions {
                id,
                type_,
                size,
                normalized: false,
            };
        let record_download = |actual: &mut Map<String, Value>, name: &str, data: Vec<f32>| {
            record(
                actual,
                name,
                vec![Value::Array(data.into_iter().map(rounded).collect())],
            );
        };

        let (vertex_vbo, _, _) = gfx
            .get_vbo(GL_ARRAY_BUFFER, false)
            .map_err(|error| format!("GetVBO(vertex) failed: {error:?}"))?;
        let (instance_vbo, _, _) = gfx
            .get_vbo(GL_ARRAY_BUFFER, false)
            .map_err(|error| format!("GetVBO(instance) failed: {error:?}"))?;
        let (copy_vbo, _, _) = gfx
            .get_vbo(GL_ARRAY_BUFFER, false)
            .map_err(|error| format!("GetVBO(copy) failed: {error:?}"))?;
        let (index_vbo, _, _) = gfx
            .get_vbo(GL_ELEMENT_ARRAY_BUFFER, false)
            .map_err(|error| format!("GetVBO(index) failed: {error:?}"))?;
        let (uniform_vbo, _, _) = gfx
            .get_vbo(GL_UNIFORM_BUFFER, false)
            .map_err(|error| format!("GetVBO(uniform) failed: {error:?}"))?;
        let (engine_instance_vbo, _, _) = gfx
            .get_vbo(GL_ARRAY_BUFFER, false)
            .map_err(|error| format!("GetVBO(engine instance) failed: {error:?}"))?;
        let (matrix_vbo, _, _) = gfx
            .get_vbo(GL_UNIFORM_BUFFER, false)
            .map_err(|error| format!("GetVBO(matrix) failed: {error:?}"))?;

        let vertex_attributes = [attribute(0, GL_FLOAT, 2), attribute(1, GL_FLOAT, 4)];
        let instance_attributes = [attribute(2, GL_FLOAT, 4)];
        let engine_instance_attributes = [attribute(0, GL_UNSIGNED_INT, 4)];
        let matrix_attributes = [attribute(0, GL_FLOAT_MAT4, 1)];
        gfx.define_vbo(vertex_vbo, 3, false, 0, false, 0, &vertex_attributes)
            .map_err(|error| format!("DefineVBO(vertex) failed: {error:?}"))?;
        gfx.define_vbo(copy_vbo, 3, false, 0, false, 0, &vertex_attributes)
            .map_err(|error| format!("DefineVBO(copy) failed: {error:?}"))?;
        gfx.define_vbo(instance_vbo, 2, false, 0, false, 0, &instance_attributes)
            .map_err(|error| format!("DefineVBO(instance) failed: {error:?}"))?;
        gfx.define_vbo(index_vbo, 3, true, GL_UNSIGNED_INT, false, 0, &[])
            .map_err(|error| format!("DefineVBO(index) failed: {error:?}"))?;
        gfx.define_vbo(uniform_vbo, 2, false, 0, true, 2, &[])
            .map_err(|error| format!("DefineVBO(uniform) failed: {error:?}"))?;
        gfx.define_vbo(
            engine_instance_vbo,
            1,
            false,
            0,
            false,
            0,
            &engine_instance_attributes,
        )
        .map_err(|error| format!("DefineVBO(engine instance) failed: {error:?}"))?;
        gfx.define_vbo(matrix_vbo, 1, false, 0, false, 0, &matrix_attributes)
            .map_err(|error| format!("DefineVBO(matrix) failed: {error:?}"))?;
        record_void(&mut actual, "VBO.Define");

        let (elements, buffer_size, gpu_size, _, _, _) = gfx
            .get_vboinfo(vertex_vbo)
            .map_err(|error| format!("GetVBOInfo(vertex) failed: {error:?}"))?;
        record(
            &mut actual,
            "VBO.GetBufferSize",
            vec![
                serde_json::json!(elements),
                serde_json::json!(buffer_size),
                serde_json::json!(gpu_size),
            ],
        );
        record(
            &mut actual,
            "VBO.GetID",
            vec![serde_json::json!(
                gfx.get_idvbo(vertex_vbo)
                    .map_err(|error| format!("GetIDVBO failed: {error:?}"))?
                    > 0
            )],
        );

        let full_data = [
            1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 12.0, 13.0, 14.0, 15.0, 16.0,
            17.0, 18.0,
        ];
        record(
            &mut actual,
            "VBO.Upload",
            vec![serde_json::json!(gfx
                .upload_vbo(vertex_vbo, &full_data, -1, 0, 1, 0)
                .map_err(|error| format!(
                    "UploadVBO(full) failed: {error:?}"
                ))?)],
        );
        let attribute_data = [99.0, 20.0, 21.0, 22.0, 23.0, 88.0];
        record(
            &mut actual,
            "VBO.Upload.attribute",
            vec![serde_json::json!(gfx
                .upload_vbo(vertex_vbo, &attribute_data, 1, 1, 2, 5)
                .map_err(|error| format!(
                    "UploadVBO(attribute) failed: {error:?}"
                ))?)],
        );
        record_download(
            &mut actual,
            "VBO.Download",
            gfx.download_vbo(vertex_vbo, -1, 0, 3, false)
                .map_err(|error| format!("DownloadVBO(full) failed: {error:?}"))?,
        );
        record_download(
            &mut actual,
            "VBO.Download.attribute",
            gfx.download_vbo(vertex_vbo, 1, 1, 1, false)
                .map_err(|error| format!("DownloadVBO(attribute) failed: {error:?}"))?,
        );

        record(
            &mut actual,
            "VBO.CopyTo",
            vec![serde_json::json!(gfx
                .copy_to_vbo(vertex_vbo, copy_vbo, gpu_size as i32)
                .map_err(|error| format!("CopyToVBO failed: {error:?}"))?)],
        );
        record_download(
            &mut actual,
            "VBO.CopyTo.Download",
            gfx.download_vbo(copy_vbo, -1, 0, 3, true)
                .map_err(|error| format!("DownloadVBO(copy) failed: {error:?}"))?,
        );
        gfx.dump_definition_vbo(vertex_vbo)
            .map_err(|error| format!("DumpDefinitionVBO failed: {error:?}"))?;
        record_void(&mut actual, "VBO.DumpDefinition");
        gfx.clear_vbo(vertex_vbo)
            .map_err(|error| format!("ClearVBO failed: {error:?}"))?;
        record_void(&mut actual, "VBO.Clear");
        record_download(
            &mut actual,
            "VBO.Clear.Download",
            gfx.download_vbo(vertex_vbo, -1, 0, 1, false)
                .map_err(|error| format!("DownloadVBO(clear) failed: {error:?}"))?,
        );

        record(
            &mut actual,
            "VBO.BindBufferRange",
            vec![serde_json::json!(gfx
                .bind_buffer_range_vbo(uniform_vbo, 6, 0, 1, GL_UNIFORM_BUFFER, true)
                .map_err(|error| format!(
                    "BindBufferRangeVBO failed: {error:?}"
                ))?)],
        );
        record(
            &mut actual,
            "VBO.UnbindBufferRange",
            vec![serde_json::json!(gfx
                .unbind_buffer_range_vbo(uniform_vbo, 6, 0, 1, GL_UNIFORM_BUFFER, true)
                .map_err(|error| format!(
                    "UnbindBufferRangeVBO failed: {error:?}"
                ))?)],
        );

        let (model_vertex_vbo, _, _) = gfx
            .get_vbo(GL_ARRAY_BUFFER, false)
            .map_err(|error| format!("GetVBO(model vertex) failed: {error:?}"))?;
        let (model_index_vbo, _, _) = gfx
            .get_vbo(GL_ELEMENT_ARRAY_BUFFER, false)
            .map_err(|error| format!("GetVBO(model index) failed: {error:?}"))?;
        record(
            &mut actual,
            "VBO.ModelsVBO",
            vec![
                serde_json::json!(gfx
                    .models_vbo(model_vertex_vbo)
                    .map_err(|error| format!("ModelsVBO(vertex) failed: {error:?}"))?),
                serde_json::json!(gfx
                    .models_vbo(model_index_vbo)
                    .map_err(|error| format!("ModelsVBO(index) failed: {error:?}"))?),
            ],
        );

        let unit_def_ids = [unit_def_id];
        let feature_def_ids = [feature_def_id];
        let unit_ids = [unit_id];
        let feature_ids = [feature_id];
        let unit_def_single = gfx
            .instance_data_from_unit_defs_vbo(engine_instance_vbo, &unit_def_ids, 0, team_id, 0)
            .map_err(|error| format!("InstanceDataFromUnitDefIDs(single) failed: {error:?}"))?;
        let unit_def_table = gfx
            .instance_data_from_unit_defs_vbo(engine_instance_vbo, &unit_def_ids, 0, team_id, 0)
            .map_err(|error| format!("InstanceDataFromUnitDefIDs(table) failed: {error:?}"))?;
        record(
            &mut actual,
            "VBO.InstanceDataFromUnitDefIDs",
            vec![
                serde_json::json!(unit_def_single),
                serde_json::json!(unit_def_table),
            ],
        );
        record_download(
            &mut actual,
            "VBO.InstanceDataFromUnitDefIDs.Download",
            gfx.download_vbo(engine_instance_vbo, 0, 0, 1, false)
                .map_err(|error| format!("DownloadVBO(unit def instance) failed: {error:?}"))?,
        );
        let feature_def_single = gfx
            .instance_data_from_feature_defs_vbo(
                engine_instance_vbo,
                &feature_def_ids,
                0,
                team_id,
                0,
            )
            .map_err(|error| format!("InstanceDataFromFeatureDefIDs(single) failed: {error:?}"))?;
        let feature_def_table = gfx
            .instance_data_from_feature_defs_vbo(
                engine_instance_vbo,
                &feature_def_ids,
                0,
                team_id,
                0,
            )
            .map_err(|error| format!("InstanceDataFromFeatureDefIDs(table) failed: {error:?}"))?;
        record(
            &mut actual,
            "VBO.InstanceDataFromFeatureDefIDs",
            vec![
                serde_json::json!(feature_def_single),
                serde_json::json!(feature_def_table),
            ],
        );
        record_download(
            &mut actual,
            "VBO.InstanceDataFromFeatureDefIDs.Download",
            gfx.download_vbo(engine_instance_vbo, 0, 0, 1, false)
                .map_err(|error| format!("DownloadVBO(feature def instance) failed: {error:?}"))?,
        );
        let unit_single = gfx
            .instance_data_from_units_vbo(engine_instance_vbo, &unit_ids, 0, -1, 0)
            .map_err(|error| format!("InstanceDataFromUnitIDs(single) failed: {error:?}"))?;
        let unit_table = gfx
            .instance_data_from_units_vbo(engine_instance_vbo, &unit_ids, 0, -1, 0)
            .map_err(|error| format!("InstanceDataFromUnitIDs(table) failed: {error:?}"))?;
        record(
            &mut actual,
            "VBO.InstanceDataFromUnitIDs",
            vec![
                serde_json::json!(unit_single),
                serde_json::json!(unit_table),
            ],
        );
        record_download(
            &mut actual,
            "VBO.InstanceDataFromUnitIDs.Download",
            gfx.download_vbo(engine_instance_vbo, 0, 0, 1, false)
                .map_err(|error| format!("DownloadVBO(unit instance) failed: {error:?}"))?,
        );
        let feature_single = gfx
            .instance_data_from_features_vbo(engine_instance_vbo, &feature_ids, 0, -1, 0)
            .map_err(|error| format!("InstanceDataFromFeatureIDs(single) failed: {error:?}"))?;
        let feature_table = gfx
            .instance_data_from_features_vbo(engine_instance_vbo, &feature_ids, 0, -1, 0)
            .map_err(|error| format!("InstanceDataFromFeatureIDs(table) failed: {error:?}"))?;
        record(
            &mut actual,
            "VBO.InstanceDataFromFeatureIDs",
            vec![
                serde_json::json!(feature_single),
                serde_json::json!(feature_table),
            ],
        );
        record_download(
            &mut actual,
            "VBO.InstanceDataFromFeatureIDs.Download",
            gfx.download_vbo(engine_instance_vbo, 0, 0, 1, false)
                .map_err(|error| format!("DownloadVBO(feature instance) failed: {error:?}"))?,
        );
        record_download(
            &mut actual,
            "VBO.InstanceData.Download",
            gfx.download_vbo(engine_instance_vbo, 0, 0, 1, false)
                .map_err(|error| format!("DownloadVBO(instance) failed: {error:?}"))?,
        );

        if let Some(projectile_id) = projectile_id {
            let projectile_ids = [projectile_id];
            let matrix_single = gfx
                .matrix_data_from_projectiles_vbo(matrix_vbo, &projectile_ids, 0, -1, 0)
                .map_err(|error| {
                    format!("MatrixDataFromProjectileIDs(single) failed: {error:?}")
                })?;
            let matrix_table = gfx
                .matrix_data_from_projectiles_vbo(matrix_vbo, &projectile_ids, 0, -1, 0)
                .map_err(|error| format!("MatrixDataFromProjectileIDs(table) failed: {error:?}"))?;
            record(
                &mut actual,
                "VBO.MatrixDataFromProjectileIDs",
                vec![
                    serde_json::json!(matrix_single),
                    serde_json::json!(matrix_table),
                ],
            );
            record_download(
                &mut actual,
                "VBO.MatrixData.Download",
                gfx.download_vbo(matrix_vbo, -1, 0, 1, false)
                    .map_err(|error| format!("DownloadVBO(matrix) failed: {error:?}"))?,
            );
        }

        let (draw_vao, _) = gfx
            .get_vao()
            .map_err(|error| format!("GetVAO(draw) failed: {error:?}"))?;
        let (submission_vao, _) = gfx
            .get_vao()
            .map_err(|error| format!("GetVAO(submission) failed: {error:?}"))?;
        gfx.attach_vertex_buffer_vao(draw_vao, vertex_vbo)
            .map_err(|error| format!("AttachVertexBufferVAO failed: {error:?}"))?;
        record_void(&mut actual, "VAO.AttachVertexBuffer");
        gfx.attach_instance_buffer_vao(draw_vao, instance_vbo)
            .map_err(|error| format!("AttachInstanceBufferVAO failed: {error:?}"))?;
        record_void(&mut actual, "VAO.AttachInstanceBuffer");
        gfx.attach_index_buffer_vao(draw_vao, index_vbo)
            .map_err(|error| format!("AttachIndexBufferVAO failed: {error:?}"))?;
        record_void(&mut actual, "VAO.AttachIndexBuffer");
        gfx.draw_arrays_vao(draw_vao, GL_TRIANGLES, 3, 0, 0, 0)
            .map_err(|error| format!("DrawArraysVAO failed: {error:?}"))?;
        record_void(&mut actual, "VAO.DrawArrays");
        gfx.draw_elements_vao(draw_vao, GL_TRIANGLES, 3, 0, 0, 0, 0)
            .map_err(|error| format!("DrawElementsVAO failed: {error:?}"))?;
        record_void(&mut actual, "VAO.DrawElements");

        gfx.attach_vertex_buffer_vao(submission_vao, model_vertex_vbo)
            .map_err(|error| format!("AttachVertexBufferVAO(submission) failed: {error:?}"))?;
        gfx.attach_index_buffer_vao(submission_vao, model_index_vbo)
            .map_err(|error| format!("AttachIndexBufferVAO(submission) failed: {error:?}"))?;
        gfx.clear_submission_vao(submission_vao)
            .map_err(|error| format!("ClearSubmissionVAO failed: {error:?}"))?;
        record_void(&mut actual, "VAO.ClearSubmission");
        record(
            &mut actual,
            "VAO.AddUnitsToSubmission",
            vec![serde_json::json!(gfx
                .add_units_to_submission_vao(submission_vao, &unit_ids)
                .map_err(|error| format!(
                    "AddUnitsToSubmissionVAO failed: {error:?}"
                ))?)],
        );
        record(
            &mut actual,
            "VAO.AddFeaturesToSubmission",
            vec![serde_json::json!(gfx
                .add_features_to_submission_vao(submission_vao, &feature_ids)
                .map_err(|error| format!(
                    "AddFeaturesToSubmissionVAO failed: {error:?}"
                ))?)],
        );
        record(
            &mut actual,
            "VAO.AddUnitDefsToSubmission",
            vec![serde_json::json!(gfx
                .add_unit_defs_to_submission_vao(submission_vao, &unit_def_ids)
                .map_err(|error| format!(
                    "AddUnitDefsToSubmissionVAO failed: {error:?}"
                ))?)],
        );
        record(
            &mut actual,
            "VAO.AddFeatureDefsToSubmission",
            vec![serde_json::json!(gfx
                .add_feature_defs_to_submission_vao(submission_vao, &feature_def_ids)
                .map_err(|error| format!(
                    "AddFeatureDefsToSubmissionVAO failed: {error:?}"
                ))?)],
        );
        gfx.remove_from_submission_vao(submission_vao, 1)
            .map_err(|error| format!("RemoveFromSubmissionVAO failed: {error:?}"))?;
        record_void(&mut actual, "VAO.RemoveFromSubmission");
        gfx.submit_vao(submission_vao)
            .map_err(|error| format!("SubmitVAO failed: {error:?}"))?;
        record_void(&mut actual, "VAO.Submit");
        gfx.clear_submission_vao(submission_vao)
            .map_err(|error| format!("ClearSubmissionVAO(restore) failed: {error:?}"))?;

        gfx.delete_vao(draw_vao)
            .map_err(|error| format!("DeleteVAO(draw) failed: {error:?}"))?;
        gfx.delete_vao(submission_vao)
            .map_err(|error| format!("DeleteVAO(submission) failed: {error:?}"))?;
        record_void(&mut actual, "VAO.Delete");
        for (name, vbo_id) in [
            ("vertex", vertex_vbo),
            ("instance", instance_vbo),
            ("copy", copy_vbo),
            ("index", index_vbo),
            ("uniform", uniform_vbo),
            ("engine instance", engine_instance_vbo),
            ("matrix", matrix_vbo),
            ("model vertex", model_vertex_vbo),
            ("model index", model_index_vbo),
        ] {
            gfx.delete_vbo(vbo_id)
                .map_err(|error| format!("DeleteVBO({name}) failed: {error:?}"))?;
        }
        record_void(&mut actual, "VBO.Delete");

        self.check_unkept_uploads(unit_def_id, team_id, projectile_id)?;

        compare_result(message, actual, "gl.userdata")
    }

    pub(crate) fn check_gl_object_drawing(&self, message: &Value) -> Result<(), String> {
        let gfx = self.interface.gfx();
        let unit_id = fixture_i32(message, "unitID")?;
        let feature_id = fixture_i32(message, "featureID")?;
        let unit_def_id = fixture_i32(message, "unitDefID")?;
        let feature_def_id = fixture_i32(message, "featureDefID")?;
        let team_id = fixture_i32(message, "teamID")?;
        let piece_id = fixture_i32(message, "pieceID")?;
        let weapon_def_id = fixture_i32(message, "weaponDefID").ok();
        let mut actual = Map::new();

        macro_rules! void {
            ($name:literal, $call:expr) => {{
                $call.map_err(|error| format!("{} failed: {error:?}", $name))?;
                record_void(&mut actual, $name);
            }};
        }
        macro_rules! reset {
            () => {{
                gfx.reset_matrices()
                    .map_err(|error| format!("gl.ResetMatrices failed: {error:?}"))?;
            }};
        }
        macro_rules! matrix {
            ($name:literal) => {{
                record(
                    &mut actual,
                    $name,
                    values(
                        gfx.get_matrix_data(GL_MODELVIEW)
                            .map_err(|error| format!("{} failed: {error:?}", $name))?,
                    ),
                );
            }};
        }

        // The Lua side of this check calls gl.Unit/gl.Feature without a LOD
        // argument, so leave has_lua_mat_lod false to match: the draw then
        // auto-selects the object's Lua-material LOD exactly as Lua does.
        let unit_options = |apply_transform, do_raw_draw| spring_native::GfxUnitDrawOptions {
            apply_transform,
            do_raw_draw,
            no_lua_call: true,
            full_model: true,
            has_lua_mat_lod: false,
            lua_mat_lod: 0,
        };
        let feature_options = |apply_transform, do_raw_draw| spring_native::GfxFeatureDrawOptions {
            apply_transform,
            do_raw_draw,
            no_lua_call: true,
            has_lua_mat_lod: false,
            lua_mat_lod: 0,
        };
        let shape_options = spring_native::GfxObjectShapeOptions {
            raw_state: true,
            to_screen: false,
            opaque: true,
        };

        void!("gl.Unit", gfx.unit(unit_id, unit_options(true, false)));
        void!(
            "gl.Unit.rawDraw",
            gfx.unit(unit_id, unit_options(true, true))
        );
        void!(
            "gl.UnitRaw",
            gfx.unit_raw(unit_id, unit_options(false, false))
        );
        void!(
            "gl.UnitRaw.rawDraw",
            gfx.unit_raw(unit_id, unit_options(false, true))
        );
        void!(
            "gl.Feature",
            gfx.feature(feature_id, feature_options(true, false))
        );
        void!(
            "gl.Feature.rawDraw",
            gfx.feature(feature_id, feature_options(true, true))
        );
        void!(
            "gl.FeatureRaw",
            gfx.feature_raw(feature_id, feature_options(false, false))
        );
        void!(
            "gl.FeatureRaw.rawDraw",
            gfx.feature_raw(feature_id, feature_options(false, true))
        );
        void!("gl.UnitTextures.push", gfx.unit_textures(unit_id, true));
        void!("gl.UnitTextures.pop", gfx.unit_textures(unit_id, false));
        void!(
            "gl.FeatureTextures.push",
            gfx.feature_textures(feature_id, true)
        );
        void!(
            "gl.FeatureTextures.pop",
            gfx.feature_textures(feature_id, false)
        );
        void!(
            "gl.UnitShape",
            gfx.unit_shape(unit_def_id, team_id, shape_options)
        );
        void!(
            "gl.UnitShapeTextures.push",
            gfx.unit_shape_textures(unit_def_id, true)
        );
        void!(
            "gl.UnitShapeTextures.pop",
            gfx.unit_shape_textures(unit_def_id, false)
        );
        void!(
            "gl.FeatureShape",
            gfx.feature_shape(feature_def_id, team_id, shape_options)
        );
        void!(
            "gl.FeatureShapeTextures.push",
            gfx.feature_shape_textures(feature_def_id, true)
        );
        void!(
            "gl.FeatureShapeTextures.pop",
            gfx.feature_shape_textures(feature_def_id, false)
        );

        reset!();
        void!("gl.UnitMultMatrix", gfx.unit_mult_matrix(unit_id));
        matrix!("gl.UnitMultMatrix.matrix");
        reset!();
        void!("gl.UnitPiece", gfx.unit_piece(unit_id, piece_id));
        reset!();
        void!(
            "gl.UnitPieceMatrix",
            gfx.unit_piece_matrix(unit_id, piece_id)
        );
        matrix!("gl.UnitPieceMatrix.matrix");
        reset!();
        void!(
            "gl.UnitPieceMultMatrix",
            gfx.unit_piece_mult_matrix(unit_id, piece_id)
        );
        matrix!("gl.UnitPieceMultMatrix.matrix");
        reset!();
        void!("gl.FeatureMultMatrix", gfx.feature_mult_matrix(feature_id));
        matrix!("gl.FeatureMultMatrix.matrix");
        reset!();
        void!("gl.FeaturePiece", gfx.feature_piece(feature_id, piece_id));
        reset!();
        void!(
            "gl.FeaturePieceMatrix",
            gfx.feature_piece_matrix(feature_id, piece_id)
        );
        matrix!("gl.FeaturePieceMatrix.matrix");
        reset!();
        void!(
            "gl.FeaturePieceMultMatrix",
            gfx.feature_piece_mult_matrix(feature_id, piece_id)
        );
        matrix!("gl.FeaturePieceMultMatrix.matrix");

        void!(
            "gl.DrawGroundCircle",
            gfx.draw_ground_circle(
                spring_native::sys::Float3 {
                    x: 64.0,
                    y: 0.0,
                    z: 64.0,
                },
                12.0,
                16,
                false,
                0.0,
                0.0,
                0,
            )
        );
        if let Some(weapon_def_id) = weapon_def_id {
            void!(
                "gl.DrawGroundCircle.ballistic",
                gfx.draw_ground_circle(
                    spring_native::sys::Float3 {
                        x: 64.0,
                        y: 0.0,
                        z: 64.0,
                    },
                    12.0,
                    16,
                    true,
                    0.1,
                    0.5,
                    weapon_def_id,
                )
            );
        }
        void!(
            "gl.DrawGroundQuad",
            gfx.draw_ground_quad(0.0, 0.0, 128.0, 128.0, false, 0.0, 0.0, 0.0, 0.0)
        );
        void!(
            "gl.DrawGroundQuad.textured",
            gfx.draw_ground_quad(0.0, 0.0, 128.0, 128.0, true, 0.1, 0.2, 0.8, 0.9)
        );

        let mut list_callback_error = None;
        let list_id = gfx
            .create_list(|| {
                if let Err(error) = gfx.begin_end(GL_TRIANGLES, || {
                    let _ = gfx.vertex(0.0, 0.0, 0.0, 1.0, 4);
                    let _ = gfx.vertex(1.0, 0.0, 0.0, 1.0, 4);
                    let _ = gfx.vertex(0.0, 1.0, 0.0, 1.0, 4);
                }) {
                    list_callback_error = Some(format!("{error:?}"));
                }
            })
            .map_err(|error| format!("CreateList failed: {error:?}"))?;
        if let Some(error) = list_callback_error {
            return Err(format!("CreateList callback failed: {error}"));
        }
        void!(
            "gl.DrawListAtUnit",
            gfx.draw_list_at_unit(
                unit_id,
                list_id,
                true,
                spring_native::sys::Float3 {
                    x: 1.0,
                    y: 1.0,
                    z: 1.0,
                },
                0.0,
                spring_native::sys::Float3 {
                    x: 0.0,
                    y: 1.0,
                    z: 0.0,
                },
            )
        );
        void!("gl.DeleteList", gfx.delete_list(list_id));

        let mut callback_matrix = None;
        let mut callback_error = None;
        void!(
            "gl.DrawFuncAtUnit",
            gfx.draw_func_at_unit(unit_id, true, || {
                match gfx.get_matrix_data(GL_MODELVIEW) {
                    Ok(matrix) => callback_matrix = Some(values(matrix)),
                    Err(error) => callback_error = Some(format!("{error:?}")),
                }
                let _ = gfx.color(0.21, 0.31, 0.41, 0.51);
            })
        );
        if let Some(error) = callback_error {
            return Err(format!("DrawFuncAtUnit callback failed: {error}"));
        }
        record(
            &mut actual,
            "gl.DrawFuncAtUnit.matrix",
            callback_matrix.unwrap_or_default(),
        );

        reset!();
        compare_result(message, actual, "gl.object_drawing")
    }
}
