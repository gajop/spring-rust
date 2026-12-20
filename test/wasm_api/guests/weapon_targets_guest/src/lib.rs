// This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
//! Two copies of this guest load as two rules-synced modules: one takes weapon searches whole,
//! one answers target by target. Every target the first is asked about must reach the second
//! too (`test/wasm_api/check_weapon_targets_mixed.py`).
#![no_std]
extern crate alloc;

use core::alloc::{GlobalAlloc, Layout};
use core::sync::atomic::{AtomicBool, AtomicUsize, Ordering};

// The regression runs once; a small bump allocator keeps the guest self-contained.
struct TestBumpAllocator;

const HEAP_SIZE: usize = 4 * 1024 * 1024;
static mut HEAP: [u8; HEAP_SIZE] = [0; HEAP_SIZE];
static NEXT: AtomicUsize = AtomicUsize::new(0);

unsafe impl GlobalAlloc for TestBumpAllocator {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        let base = core::ptr::addr_of_mut!(HEAP).cast::<u8>() as usize;
        let mut current = NEXT.load(Ordering::Relaxed);
        loop {
            let aligned = (base + current + layout.align() - 1) & !(layout.align() - 1);
            let offset = aligned - base;
            let Some(end) = offset.checked_add(layout.size()) else {
                return core::ptr::null_mut();
            };
            if end > HEAP_SIZE {
                return core::ptr::null_mut();
            }
            match NEXT.compare_exchange_weak(current, end, Ordering::Relaxed, Ordering::Relaxed) {
                Ok(_) => return aligned as *mut u8,
                Err(next) => current = next,
            }
        }
    }

    unsafe fn dealloc(&self, _ptr: *mut u8, _layout: Layout) {}
}

#[global_allocator]
static ALLOCATOR: TestBumpAllocator = TestBumpAllocator;

static ASKED: AtomicBool = AtomicBool::new(false);
static TARGETS: AtomicUsize = AtomicUsize::new(0);

/// One log line the first time the module is asked, and the running count of targets it was
/// asked about in the game rules param `name`, for the check to compare.
fn asked(line: &str, name: &str, targets: usize) {
    if !ASKED.swap(true, Ordering::Relaxed) {
        let _ = spring::messages::echo(line, "");
    }
    let total = TARGETS.fetch_add(targets, Ordering::Relaxed) + targets;
    let value = spring::rules_params::RulesParamValue {
        type_: spring::rules_params::RulesParamType::RulesparamTypeFloat,
        bool_value: false,
        float_value: total as f32,
        string_value: alloc::string::String::new(),
    };
    let _ = spring::rules_params::set_game_rules_param(name, &value, spring::rules_params::los::PUBLIC);
}

#[cfg(feature = "batch")]
spring::export_callin_scratch!(65536);

#[cfg(feature = "batch")]
fn allow_all(_attacker: i32, _weapon: i32, _def: i32, targets: &[i32], priorities: &[f32]) {
    asked("WEAPON_TARGETS_BATCH_ASKED", "weapon_targets_batch", targets.len());
    let allowed = alloc::vec![1u8; targets.len()];
    if spring::owned::system_control::answer_weapon_targets(&allowed, priorities).is_err() {
        let _ = spring::messages::echo("WEAPON_TARGETS_MIXED_FAIL: answer refused", "");
    }
}

#[cfg(feature = "batch")]
spring::export_allow_weapon_targets!(allow_all);

#[cfg(not(feature = "batch"))]
fn allow_one(
    _attacker: i32,
    _target: i32,
    _weapon: i32,
    _def: i32,
    _has_priority: bool,
    priority: f32,
) -> (bool, f32) {
    asked("WEAPON_TARGET_SINGLE_ASKED", "weapon_targets_single", 1);
    (true, priority)
}

#[cfg(not(feature = "batch"))]
spring::export_allow_weapon_target!(allow_one);

spring::export_environment_mask!(1u32);

#[panic_handler]
fn panic(info: &core::panic::PanicInfo<'_>) -> ! {
    let _ = spring::messages::echo(&alloc::format!("WEAPON_TARGETS_MIXED_FAIL: {info}"), "");
    core::arch::wasm32::unreachable()
}
