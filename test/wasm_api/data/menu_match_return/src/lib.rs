/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

//! A menu that stays loaded through two ordinary matches (the menu hidden while each runs) and
//! changes its documents while it is hidden, as a game's menu does. `run.py` checks it.
//!
//! Match 1: the menu's context stays; at the game's start its data binding (`data-rml`) gets
//! markup that inserts the menu's template, applied when the match ends. Match 2: the menu removes
//! its only context at the game's start and makes it again when it is back, with its fonts loaded
//! once, at the start: its distance-field text and `font-effect: bevel` are as before.

use spring_sdk::{
    Menu, Result, Spring,
    module::Module,
    rml::{DataModel, Variable},
    types::rml_ui::{RmlDocumentShowOptions, RmlFontFaceOptions},
};
use std::cell::{Cell, RefCell};

/// The start script of the matches, written by `run.py`.
const MATCH_SCRIPT: &str = "WasmMenu/match.txt";
const MATCHES: u32 = 2;

struct MatchReturn {
    context: Cell<u64>,
    document: Cell<u64>,
    markup: RefCell<Option<Variable<String>>>,
    /// ActivateMenu calls: the start, then one after each match.
    activations: Cell<u32>,
    matches: Cell<u32>,
    in_menu: Cell<bool>,
    frames: Cell<u32>,
}

fn log(spring: &mut Spring<'_, Menu>, text: &str) {
    spring_sdk::log_notice!(spring, "menu-match-return", "{}", text);
}

/// The menu's context and its document, bound to a model.
fn open(module: &MatchReturn, spring: &mut Spring<'_, Menu>) -> Result<()> {
    let context = spring
        .rml_ui()
        .create_context("menu-match-return")?
        .context_handle;
    let model = DataModel::create(spring, context, "dialog")?;
    let markup = model.bind(spring, "markup", String::new())?;
    let document = spring
        .rml_ui()
        .context_load_document(context, "WasmMenu/menu.rml")?
        .document_handle;
    spring
        .rml_ui()
        .document_show(document, RmlDocumentShowOptions::default())?;
    module.context.set(context);
    module.document.set(document);
    module.markup.replace(Some(markup));
    Ok(())
}

impl Module<Menu> for MatchReturn {
    fn initialize(spring: &mut Spring<'_, Menu>) -> Result<Self> {
        // Once, as a menu loads its fonts when it starts.
        let field = RmlFontFaceOptions {
            fallback: true,
            weight: None,
            face_index: 0,
            distance_field: true,
        };
        let loaded = spring
            .rml_ui()
            .load_font_face_with_options("fonts/FreeSansBold.otf", field)?;
        log(spring, &format!("distance-field face loaded: {loaded}"));
        let module = Self {
            context: Cell::new(0),
            document: Cell::new(0),
            markup: RefCell::new(None),
            activations: Cell::new(0),
            matches: Cell::new(0),
            in_menu: Cell::new(true),
            frames: Cell::new(0),
        };
        open(&module, spring)?;
        Ok(module)
    }
}

fn update(module: &MatchReturn, spring: &mut Spring<'_, Menu>, _delta_seconds: f32) -> Result<()> {
    if !module.in_menu.get() {
        return Ok(());
    }
    let frames = module.frames.get() + 1;
    module.frames.set(frames);
    if frames != 60 {
        return Ok(());
    }
    if module.matches.get() < MATCHES {
        let script = spring.vfs().read_file_as_string(MATCH_SCRIPT)?;
        module.matches.set(module.matches.get() + 1);
        log(spring, &format!("match {} starts", module.matches.get()));
        spring.system_control().reload(&script)?;
    } else {
        log(spring, "done");
        spring.system_control().quit()?;
    }
    Ok(())
}

fn activate_game(module: &MatchReturn, spring: &mut Spring<'_, Menu>) -> Result<()> {
    module.in_menu.set(false);
    match module.matches.get() {
        1 => {
            // Applied when the menu's context is next updated: the menu is hidden until the match ends.
            if let Some(markup) = module.markup.borrow().as_ref() {
                markup.set(spring, "<template src=\"dialog\"/>".to_string())?;
            }
            log(spring, "match 1: markup changed while hidden");
        }
        _ => {
            module.markup.replace(None);
            spring.rml_ui().remove_context(module.context.get())?;
            log(spring, "match 2: context removed");
        }
    }
    Ok(())
}

fn activate_menu(module: &MatchReturn, spring: &mut Spring<'_, Menu>, _message: &str) -> Result<()> {
    let activations = module.activations.get() + 1;
    module.activations.set(activations);
    module.in_menu.set(true);
    module.frames.set(0);
    match activations {
        2 => {
            let frame = spring
                .rml_ui()
                .element_get_element_by_id(module.document.get(), "dialog-frame")?;
            log(
                spring,
                if frame.exists {
                    "after match 1: template inserted"
                } else {
                    "after match 1: template missing"
                },
            );
        }
        3 => {
            open(module, spring)?;
            log(spring, "after match 2: context made again");
        }
        _ => {}
    }
    Ok(())
}

spring_sdk::export_module!(MODULE, Menu, MatchReturn);
#[cfg(target_arch = "wasm32")]
spring_sdk::export_callin_scratch!(65536);
spring_sdk::export_update!(MODULE, update);
spring_sdk::export_activate_game!(MODULE, activate_game);
spring_sdk::export_activate_menu!(MODULE, activate_menu);
