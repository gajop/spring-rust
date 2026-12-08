/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

//! A Wasm module stops itself with its own account of why (`spring:fault/abort`). The engine
//! traps the module at once and reports the text with the fault: in the trap's reason and as the
//! `ModuleFault` callin's `message`, which the modules still running receive. Without it a Rust
//! panic reaches the engine as a bare `unreachable` trap.

#[cfg(target_arch = "wasm32")]
mod raw {
    #[link(wasm_import_module = "spring:fault")]
    unsafe extern "C" {
        #[link_name = "abort"]
        pub safe fn abort(text: i32, length: i32);
    }
}

/// Stops this module now; the engine keeps `message` as the fault's account (at most 4 KiB, cut
/// at a character). Never returns.
#[cfg(target_arch = "wasm32")]
pub fn abort(message: &str) -> ! {
    raw::abort(message.as_ptr() as usize as i32, message.len() as i32);
    core::arch::wasm32::unreachable()
}
