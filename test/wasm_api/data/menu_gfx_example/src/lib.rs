/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

//! The smallest menu that uses the engine's menu graphics: shader-drawn panels and a curved
//! screen (RCSS alone, `WasmMenu/menu.rcss`), distance-field text, and a render target the module draws each frame and
//! an RmlUi `<texture flip="y">` shows. Copy it to start a game's menu. `run.py` checks it.

use spring_sdk::{
    Menu, Result, Spring,
    module::Module,
    types::{
        gfx::{GfxSaveImageOptions, GfxTextureParams},
        rml_ui::{RmlDocumentShowOptions, RmlFontFaceOptions},
    },
};
use std::cell::Cell;

const TEXTURE_2D_RGBA8: u32 = 0x8058;
const LINEAR: u32 = 0x2601;
const CLAMP_TO_EDGE: u32 = 0x812F;
const COLOR_BUFFER_BIT: u32 = 0x4000;
const TRIANGLES: u32 = 0x0004;
const BACK: u32 = 0x0405;

/// One triangle that covers the target; `uv` runs 0..1 from the bottom left.
const VERTEX: &str = "#version 430 compatibility
out vec2 uv;
void main() {
	vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
	uv = p;
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
";
/// What the module draws into its target: a turning colour wheel, its top half lighter so the
/// runner can tell the picture is upright.
const FRAGMENT: &str = "#version 430 compatibility
in vec2 uv;
uniform float seconds;
out vec4 colour;
void main() {
	vec2 p = uv * 2.0 - 1.0;
	float a = atan(p.y, p.x) + seconds;
	vec3 wheel = 0.5 + 0.5 * cos(a + vec3(0.0, 2.1, 4.2));
	float disc = 1.0 - smoothstep(0.85, 0.9, length(p));
	colour = vec4(wheel * mix(0.4, 1.0, uv.y) * disc, disc);
}
";

struct Example {
    context: u64,
    document: u64,
    target: String,
    size: (i32, i32),
    shader: u32,
    seconds_at: i32,
    vao: u32,
    seconds: Cell<f32>,
    frames: Cell<u32>,
    saved: Cell<bool>,
}

fn log(spring: &mut Spring<'_, Menu>, text: &str) {
    spring_sdk::log_notice!(spring, "menu-gfx-example", "{}", text);
}

impl Module<Menu> for Example {
    fn initialize(spring: &mut Spring<'_, Menu>) -> Result<Self> {
        spring.rml_ui().load_font_face_with_options(
            "fonts/FreeSansBold.otf",
            RmlFontFaceOptions {
                fallback: true,
                weight: None,
                face_index: 0,
                distance_field: true,
            },
        )?;
        let context = spring
            .rml_ui()
            .create_context("menu-gfx-example")?
            .context_handle;
        let document = spring
            .rml_ui()
            .context_load_document(context, "WasmMenu/menu.rml")?
            .document_handle;
        spring
            .rml_ui()
            .document_show(document, RmlDocumentShowOptions::default())?;

        // A render target the size of the element that shows it.
        let view = spring
            .rml_ui()
            .element_get_element_by_id(document, "view")?;
        let width = spring
            .rml_ui()
            .element_get_client_width(view.element_handle)?;
        let height = spring
            .rml_ui()
            .element_get_client_height(view.element_handle)?;
        let size = (
            (width.round() as i32).max(16),
            (height.round() as i32).max(16),
        );
        let target = spring.gfx().create_texture(
            size.0,
            size.1,
            1,
            GfxTextureParams {
                format: TEXTURE_2D_RGBA8,
                min_filter: LINEAR,
                mag_filter: LINEAR,
                wrap_s: CLAMP_TO_EDGE,
                wrap_t: CLAMP_TO_EDGE,
                fbo: true,
                ..Default::default()
            },
        )?;
        let texture = spring
            .rml_ui()
            .element_get_element_by_id(document, "target")?;
        spring
            .rml_ui()
            .element_set_attribute(texture.element_handle, "src", &target)?;

        let shader = match spring.gfx().create_shader(
            "",
            VERTEX,
            "",
            "",
            "",
            FRAGMENT,
            "",
            Default::default(),
        ) {
            Ok(made) => made.shader_id,
            Err(error) => {
                let compile_log = spring.gfx().get_shader_log().unwrap_or_default();
                log(spring, &format!("shader failed: {compile_log}"));
                return Err(error);
            }
        };
        let seconds_at = spring.gfx().get_uniform_location(shader, "seconds")?;
        let vao = spring.gfx().get_vao()?.vao_id;

        // Clicks: the runner clicks where the curved picture shows the corner button but its flat
        // layout does not reach.
        let corner = spring
            .rml_ui()
            .element_get_element_by_id(document, "corner")?;
        spring.rml_ui().element_add_event_listener(
            corner.element_handle,
            "click",
            false,
            move |spring, _event| {
                log(spring, "clicked corner");
                Ok(())
            },
        )?;
        log(spring, &format!("target {target} {}x{}", size.0, size.1));
        Ok(Self {
            context,
            document,
            target,
            size,
            shader,
            seconds_at,
            vao,
            seconds: Cell::new(0.0),
            frames: Cell::new(0),
            saved: Cell::new(false),
        })
    }

    fn shutdown(&self, spring: &mut Spring<'_, Menu>) -> Result<()> {
        spring.gfx().delete_texture(&self.target)?;
        spring.gfx().delete_shader(self.shader)?;
        spring.gfx().delete_vao(self.vao)?;
        spring.rml_ui().document_close(self.document)?;
        spring.rml_ui().remove_context(self.context)?;
        Ok(())
    }
}

/// Outside a match the menu's Update gets the seconds since the last one.
fn update(module: &Example, _spring: &mut Spring<'_, Menu>, delta_seconds: f32) -> Result<()> {
    module
        .seconds
        .set(module.seconds.get() + delta_seconds.min(0.25));
    Ok(())
}

/// Draw into the target before RmlUi draws the document that shows it.
fn draw_screen(module: &Example, spring: &mut Spring<'_, Menu>, _w: i32, _h: i32) -> Result<()> {
    let gfx = spring.gfx();
    gfx.use_shader(module.shader)?;
    gfx.uniform(module.seconds_at, &[module.seconds.get()], 1)?;
    let vao = module.vao;
    spring.gfx().render_to_texture(&module.target, |spring| {
        let _ = spring
            .gfx()
            .clear(COLOR_BUFFER_BIT, &[0.0, 0.0, 0.0, 0.0], 4);
        let _ = spring.gfx().draw_arrays_vao(vao, TRIANGLES, 3, 0, 1, 0);
    })?;
    spring.gfx().use_shader(0)?;
    Ok(())
}

/// After the document is drawn: one picture for the runner, then a line it waits for.
fn draw_screen_post(module: &Example, spring: &mut Spring<'_, Menu>, w: i32, h: i32) -> Result<()> {
    let frames = module.frames.get() + 1;
    module.frames.set(frames);
    if frames == 90 && !module.saved.replace(true) {
        let options = GfxSaveImageOptions {
            yflip: true,
            ..Default::default()
        };
        spring
            .gfx()
            .save_image(0, 0, w, h, "menu-gfx-example.png", options, BACK)?;
        log(
            spring,
            &format!("ready {w}x{h} target {}x{}", module.size.0, module.size.1),
        );
    }
    Ok(())
}

spring_sdk::export_module!(MODULE, Menu, Example);
#[cfg(target_arch = "wasm32")]
spring_sdk::export_callin_scratch!(65536);
spring_sdk::export_update!(MODULE, update);
spring_sdk::export_draw_screen!(MODULE, draw_screen);
spring_sdk::export_draw_screen_post!(MODULE, draw_screen_post);
