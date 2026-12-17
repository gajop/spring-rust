/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

//! The smallest menu that uses the engine's menu graphics: shader-drawn panels and a curved screen
//! (RCSS alone, `WasmMenu/menu.rcss`), distance-field text, a render target the module draws each
//! frame and an RmlUi `<texture flip="y">` shows, and a live game behind it (`BehindMenu=1`), if
//! the archive has its start script. Copy it to start a game's menu. `run.py` checks it.

use spring_sdk::{
    Menu, Result, Spring,
    module::Module,
    types::{
        gfx::{GfxSaveImageOptions, GfxTextureParams},
        rml_ui::{RmlDocumentShowOptions, RmlFontFaceOptions},
    },
};
use std::{
    cell::{Cell, RefCell},
    rc::Rc,
};

const TEXTURE_2D_RGBA8: u32 = 0x8058;
const LINEAR: u32 = 0x2601;
const CLAMP_TO_EDGE: u32 = 0x812F;
const COLOR_BUFFER_BIT: u32 = 0x4000;
const TRIANGLES: u32 = 0x0004;
const BACK: u32 = 0x0405;

/// The start script of the game the "Live game" button starts behind the menu.
const LIVE_SCRIPT: &str = "WasmMenu/live.txt";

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
    /// The `<texture>` that shows the target.
    shown_in: u64,
    target: RefCell<String>,
    size: Cell<(i32, i32)>,
    /// The element's size, the target's at first.
    full_size: (i32, i32),
    shader: u32,
    seconds_at: i32,
    vao: u32,
    seconds: Cell<f32>,
    frames: Cell<u32>,
    saved: Cell<bool>,
    live: Rc<Cell<Live>>,
}

#[derive(Clone, Copy, PartialEq)]
enum Live {
    No,
    Start,
    /// Asked for; the menu goes on drawing while it loads.
    Started,
    /// A second start was refused, as one is until this game has loaded.
    Refused,
}

fn log(spring: &mut Spring<'_, Menu>, text: &str) {
    spring_sdk::log_notice!(spring, "menu-gfx-example", "{}", text);
}

impl Module<Menu> for Example {
    fn initialize(spring: &mut Spring<'_, Menu>) -> Result<Self> {
        let font = "fonts/FreeSansBold.otf";
        let field = RmlFontFaceOptions {
            fallback: true,
            weight: None,
            face_index: 0,
            distance_field: true,
        };
        // Ok(false) where the driver has no distance-field text: a bitmap face then.
        if !spring
            .rml_ui()
            .load_font_face_with_options(font, field.clone())?
        {
            log(spring, "no distance-field text: the face is a bitmap");
            let bitmap = RmlFontFaceOptions {
                distance_field: false,
                ..field
            };
            spring.rml_ui().load_font_face_with_options(font, bitmap)?;
        }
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
        let target = create_target(spring, size)?;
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
        let live = Rc::new(Cell::new(Live::No));
        let button = spring
            .rml_ui()
            .element_get_element_by_id(document, "live")?;
        let pressed = live.clone();
        spring.rml_ui().element_add_event_listener(
            button.element_handle,
            "click",
            false,
            move |_spring, _event| {
                if pressed.get() == Live::No {
                    pressed.set(Live::Start);
                }
                Ok(())
            },
        )?;
        log(spring, &format!("target {target} {}x{}", size.0, size.1));
        Ok(Self {
            context,
            document,
            shown_in: texture.element_handle,
            target: RefCell::new(target),
            size: Cell::new(size),
            full_size: size,
            shader,
            seconds_at,
            vao,
            seconds: Cell::new(0.0),
            frames: Cell::new(0),
            saved: Cell::new(false),
            live,
        })
    }

    fn shutdown(&self, spring: &mut Spring<'_, Menu>) -> Result<()> {
        spring.gfx().delete_texture(&self.target.borrow())?;
        spring.gfx().delete_shader(self.shader)?;
        spring.gfx().delete_vao(self.vao)?;
        spring.rml_ui().document_close(self.document)?;
        spring.rml_ui().remove_context(self.context)?;
        Ok(())
    }
}

fn create_target(spring: &mut Spring<'_, Menu>, size: (i32, i32)) -> Result<String> {
    spring.gfx().create_texture(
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
    )
}

/// A target of another size in place of the old one, as when its element is resized: the new one
/// shown, the old one deleted, in DrawScreen after RmlUi laid the document out for this frame.
fn remake_target(module: &Example, spring: &mut Spring<'_, Menu>) -> Result<()> {
    let (w, h) = module.size.get();
    let size = if (w, h) == module.full_size {
        ((w / 2).max(16), (h / 2).max(16))
    } else {
        module.full_size
    };
    let target = create_target(spring, size)?;
    spring
        .rml_ui()
        .element_set_attribute(module.shown_in, "src", &target)?;
    let old = module.target.replace(target);
    spring.gfx().delete_texture(&old)?;
    module.size.set(size);
    log(spring, &format!("target remade {}x{}", size.0, size.1));
    Ok(())
}

/// Outside a match the menu's Update gets the seconds since the last one.
fn update(module: &Example, spring: &mut Spring<'_, Menu>, delta_seconds: f32) -> Result<()> {
    module
        .seconds
        .set(module.seconds.get() + delta_seconds.min(0.25));
    if matches!(module.live.get(), Live::Start | Live::Started) {
        start_live(module, spring)?;
    }
    Ok(())
}

/// Start the live game. The menu, its module and all it made stay; the next updates come while
/// the game loads, and the first asks again to show that one game at a time is the rule.
fn start_live(module: &Example, spring: &mut Spring<'_, Menu>) -> Result<()> {
    let script = match spring.vfs().read_file_as_string(LIVE_SCRIPT) {
        Ok(script) => script,
        Err(_) => {
            module.live.set(Live::No);
            log(spring, "no live game in this archive");
            return Ok(());
        }
    };
    match spring.system_control().reload(&script) {
        Ok(_) => {
            module.live.set(Live::Started);
            let body = spring
                .rml_ui()
                .element_get_element_by_id(module.document, "page")?;
            spring
                .rml_ui()
                .element_set_class(body.element_handle, "live", true)?;
            log(spring, "live game starts");
        }
        Err(_) => {
            module.live.set(Live::Refused);
            log(spring, "second start refused");
        }
    }
    Ok(())
}

/// The pointer where no element takes it, and the wheel and the keys: the same in the menu alone
/// and in front of a live game, which gets none of them.
fn mouse_press(
    module: &Example,
    spring: &mut Spring<'_, Menu>,
    _x: i32,
    _y: i32,
    button: i32,
) -> Result<bool> {
    log(spring, &format!("pressed {button}"));
    if module.live.get() == Live::Refused {
        // another picture, with the live game in it
        module.frames.set(0);
        module.saved.set(false);
    }
    Ok(true)
}

fn mouse_release(
    _: &Example,
    spring: &mut Spring<'_, Menu>,
    _x: i32,
    _y: i32,
    button: i32,
) -> Result<()> {
    log(spring, &format!("released {button}"));
    Ok(())
}

fn mouse_wheel(_: &Example, spring: &mut Spring<'_, Menu>, up: bool, _value: f32) -> Result<bool> {
    log(spring, if up { "wheel up" } else { "wheel down" });
    Ok(true)
}

/// Draw into the target before RmlUi draws the document that shows it. The frame a picture is
/// taken of shows a target made in it.
fn draw_screen(module: &Example, spring: &mut Spring<'_, Menu>, _w: i32, _h: i32) -> Result<()> {
    if module.frames.get() + 1 == 90 && !module.saved.get() {
        remake_target(module, spring)?;
    }
    let gfx = spring.gfx();
    gfx.use_shader(module.shader)?;
    gfx.uniform(module.seconds_at, &[module.seconds.get()], 1)?;
    let vao = module.vao;
    let target = module.target.borrow().clone();
    spring.gfx().render_to_texture(&target, |spring| {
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
        let (picture, word) = match module.live.get() {
            Live::No => ("menu-gfx-example.png", "ready"),
            _ => ("menu-gfx-example-live.png", "live picture"),
        };
        let options = GfxSaveImageOptions {
            yflip: true,
            ..Default::default()
        };
        spring
            .gfx()
            .save_image(0, 0, w, h, picture, options, BACK)?;
        log(
            spring,
            &format!(
                "{word} {w}x{h} target {}x{}",
                module.size.get().0,
                module.size.get().1
            ),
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
spring_sdk::export_mouse_press!(MODULE, mouse_press);
spring_sdk::export_mouse_release!(MODULE, mouse_release);
spring_sdk::export_mouse_wheel!(MODULE, mouse_wheel);
