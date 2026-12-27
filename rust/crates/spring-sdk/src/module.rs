/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

//! Module ownership and engine entry scopes. No mutable module borrow is held
//! across user code. Put independently mutable state behind Resource/RefCell,
//! and end those borrows before callouts that can reenter it.

use crate::{ApiError, Environment, ErrorCode, ModuleContext, Result, Spring};
use std::{
    cell::{Cell, RefCell},
    rc::Rc,
};

pub trait Module<E: Environment>: Sized + 'static {
    fn initialize(spring: &mut Spring<'_, E>) -> Result<Self>;
    /// Runs once the module is installed, right after `initialize` and before any callin, while
    /// the engine loads the module: Lua's `Initialize`. Unlike `initialize`, it may re-enter the
    /// module (its slot, CUS host and addon state are reachable). An error unloads the module.
    fn start(&self, _spring: &mut Spring<'_, E>) -> Result<()> {
        Ok(())
    }
    fn shutdown(&self, _spring: &mut Spring<'_, E>) -> Result<()> {
        Ok(())
    }
    /// Results arrive in submission order, before the next GameFrame (synced)
    /// or Update (local). The bytes belong to this callback; copy to retain them.
    fn job_result(
        &self,
        _spring: &mut Spring<'_, E>,
        _id: crate::jobs::JobId,
        _result: core::result::Result<&[u8], crate::jobs::JobError>,
    ) -> Result<()> {
        Ok(())
    }
}

struct Instance<E: Environment, T> {
    context: ModuleContext<E>,
    module: T,
}
/// A host service that runs an entry on a fresh thread and joins it before
/// returning. A false result means the entry did not run.
#[cfg(not(target_arch = "wasm32"))]
#[doc(hidden)]
pub type NativeJobBootstrap = unsafe extern "C" fn(
    unsafe extern "C" fn(*mut core::ffi::c_void),
    *mut core::ffi::c_void,
) -> bool;

#[cfg(not(target_arch = "wasm32"))]
static NATIVE_JOB_CONFIG: std::sync::Mutex<Option<(u32, NativeJobBootstrap)>> =
    std::sync::Mutex::new(None);

/// The native host supplies this budget and bootstrap before initialization.
///
/// # Safety
/// Bootstrap must obey the synchronous lifetime and result contract of
/// [`NativeJobBootstrap`] and remain callable until the module shuts down.
#[cfg(not(target_arch = "wasm32"))]
#[doc(hidden)]
pub unsafe fn configure_native_jobs(budget: u32, bootstrap: NativeJobBootstrap) {
    *NATIVE_JOB_CONFIG.lock().unwrap() = Some((budget, bootstrap));
}

/// Run `start` on a thread that ends before this returns, for a native module that starts
/// threads of its own: start them inside `start` and return their handles.
///
/// `std::thread` registers a thread-exit destructor on the thread that spawns. On the engine's
/// thread, which outlives the module, glibc then keeps the module's library mapped after the
/// engine unloads it. The engine lends the short-lived thread, so nothing is registered on its own.
/// Join every thread before the module shuts down. Without a host (tests), `start` runs here.
/// Fails when the thread cannot be started or `start` panics.
#[cfg(not(target_arch = "wasm32"))]
pub fn start_threads<R: Send>(start: impl FnOnce() -> R + Send) -> Result<R> {
    let bootstrap = NATIVE_JOB_CONFIG
        .lock()
        .unwrap()
        .map(|(_, bootstrap)| bootstrap);
    match bootstrap {
        Some(bootstrap) => run_bootstrap(bootstrap, start),
        None => Ok(start()),
    }
}

/// Run `start` through the host's `bootstrap`, which joins its thread before it returns.
#[cfg(not(target_arch = "wasm32"))]
pub(crate) fn run_bootstrap<R: Send, F: FnOnce() -> R + Send>(
    bootstrap: NativeJobBootstrap,
    start: F,
) -> Result<R> {
    struct Startup<F, R> {
        start: Option<F>,
        result: Option<R>,
    }
    unsafe extern "C" fn entry<R, F: FnOnce() -> R>(state: *mut core::ffi::c_void) {
        // The host invokes this once and joins before the caller can access or release its
        // stack-owned `Startup` again.
        let state = unsafe { &mut *state.cast::<Startup<F, R>>() };
        if let Some(start) = state.start.take() {
            state.result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(start)).ok();
        }
    }
    let mut state = Startup {
        start: Some(start),
        result: None,
    };
    let launched = unsafe { bootstrap(entry::<R, F>, (&raw mut state).cast()) };
    state.result.filter(|_| launched).ok_or_else(invalid)
}

/// One module instance per engine thread, normally declared by `export_module!`.
/// A second initialization is rejected until the first instance is shut down.
pub struct ModuleSlot<E: Environment, T> {
    instance: RefCell<Option<Rc<Instance<E, T>>>>,
    transitioning: Cell<bool>,
    poisoned: Cell<bool>,
    #[cfg(not(target_arch = "wasm32"))]
    native_gate: RefCell<Option<std::sync::Arc<crate::native_thread::Gate>>>,
}
impl<E: Environment, T: Module<E>> Default for ModuleSlot<E, T> {
    fn default() -> Self {
        Self::new()
    }
}
impl<E: Environment, T: Module<E>> ModuleSlot<E, T> {
    pub const fn new() -> Self {
        Self {
            instance: RefCell::new(None),
            transitioning: Cell::new(false),
            poisoned: Cell::new(false),
            #[cfg(not(target_arch = "wasm32"))]
            native_gate: RefCell::new(None),
        }
    }

    /// # Safety
    /// Same admission requirements as `ModuleContext::from_native`.
    #[cfg(not(target_arch = "wasm32"))]
    pub unsafe fn initialize_native(
        &self,
        interface: *const crate::__sys::NativeInterface,
    ) -> Result<*mut core::ffi::c_void> {
        let context = unsafe {
            ModuleContext::<E>::from_native_with_gate(interface, self.native_gate.borrow().clone())?
        };
        if let Some((budget, bootstrap)) = *NATIVE_JOB_CONFIG.lock().unwrap() {
            context.owner.jobs.borrow_mut().configure(budget, bootstrap);
        }
        self.initialize(context)?;
        Ok(self.identity())
    }

    /// # Safety
    /// The host must have admitted the module in environment E.
    #[cfg(target_arch = "wasm32")]
    pub unsafe fn initialize_wasm(&self) -> Result<()> {
        self.initialize(unsafe { ModuleContext::<E>::from_wasm() })
    }

    fn initialize(&self, context: ModuleContext<E>) -> Result<()> {
        if self.transitioning.replace(true) {
            return Err(invalid());
        }
        let result = self.boundary(|| {
            if self.instance.borrow().is_some() {
                return Err(invalid());
            }
            let module = context.with_spring(T::initialize)??;
            *self.instance.borrow_mut() = Some(Rc::new(Instance { context, module }));
            self.poisoned.set(false);
            Ok(())
        });
        self.transitioning.set(false);
        result?;
        let started = self.invoke(|module, spring| module.start(spring));
        if started.is_err() {
            // The host has no initialized handle on this path. Drop the instance
            // here, including workers and retained callbacks, before returning.
            let _ = self.shutdown();
        }
        started
    }

    /// Run a callin. Clone the instance before invoking user code so nested
    /// callins can enter immediately and no registry borrow crosses a callout.
    /// A module borrow cannot escape a callin even though the slot uses shared
    /// access and can be shut down through another shared reference.
    /// ```compile_fail
    /// use spring_sdk::{Menu,Spring,Result,module::{Module,ModuleSlot}};
    /// struct App;
    /// impl Module<Menu> for App {
    ///     fn initialize(_: &mut Spring<'_,Menu>)->Result<Self> {Ok(Self)}
    /// }
    /// fn escape(slot:&ModuleSlot<Menu,App>)->&App {
    ///     slot.invoke(|module,_|Ok(module)).unwrap()
    /// }
    /// ```
    pub fn invoke<R>(
        &self,
        handler: impl for<'call> FnOnce(&T, &mut Spring<'call, E>) -> Result<R>,
    ) -> Result<R> {
        if self.transitioning.get() || self.poisoned.get() {
            return Err(invalid());
        }
        self.boundary(|| {
            let instance = self
                .instance
                .borrow()
                .as_ref()
                .cloned()
                .ok_or_else(invalid)?;
            instance
                .context
                .with_spring(|spring| handler(&instance.module, spring))?
        })
    }

    #[doc(hidden)]
    pub fn invoke_for_environment<const MASK: u32, R>(
        &self,
        handler: impl for<'call> FnOnce(&T, &mut Spring<'call, E>) -> Result<R>,
    ) -> Result<R> {
        const {
            assert!(
                MASK & E::MASK != 0,
                "callin is not available in this module environment"
            );
        }
        self.invoke(handler)
    }

    pub fn shutdown(&self) -> Result<()> {
        if self.transitioning.replace(true) {
            return Err(invalid());
        }
        let result = self.boundary(|| {
            let instance = self.instance.borrow_mut().take().ok_or_else(invalid)?;
            if self.poisoned.get() {
                return Ok(());
            }
            instance
                .context
                .with_spring(|spring| instance.module.shutdown(spring))?
        });
        self.transitioning.set(false);
        result
    }

    #[doc(hidden)]
    pub fn deliver_job_result(
        &self,
        id: crate::jobs::JobId,
        result: core::result::Result<&[u8], crate::jobs::JobError>,
    ) -> Result<()> {
        self.invoke(|module, spring| module.job_result(spring, id, result))
    }

    #[doc(hidden)]
    pub fn invoke_tick_for_environment<const MASK: u32, const PHASE: u8, R>(
        &self,
        handler: impl for<'call> FnOnce(&T, &mut Spring<'call, E>) -> Result<R>,
    ) -> Result<R> {
        self.invoke_for_environment::<MASK, _>(|module, spring| {
            #[cfg(not(target_arch = "wasm32"))]
            let advance = crate::jobs::native::is_phase::<E>(PHASE)
                && !spring.engine.owner.jobs.borrow().advancing();
            #[cfg(not(target_arch = "wasm32"))]
            if advance {
                let deliveries = spring.engine.owner.jobs.borrow_mut().begin()?;
                // Release the queue borrow before user callbacks. They may
                // submit more work or make reentrant engine calls.
                for (id, result) in deliveries {
                    module.job_result(spring, id, result.as_deref().map_err(|e| *e))?;
                }
            }
            let result = handler(module, spring)?;
            #[cfg(not(target_arch = "wasm32"))]
            if advance {
                spring.engine.owner.jobs.borrow_mut().end()?;
            }
            Ok(result)
        })
    }

    #[doc(hidden)]
    pub fn identity(&self) -> *mut core::ffi::c_void {
        self.instance
            .borrow()
            .as_ref()
            .map_or(core::ptr::null_mut(), |instance| {
                Rc::as_ptr(instance).cast_mut().cast()
            })
    }
    #[doc(hidden)]
    pub fn validate_identity(&self, identity: *mut core::ffi::c_void) -> Result<()> {
        if identity.is_null() || identity != self.identity() {
            Err(invalid())
        } else {
            Ok(())
        }
    }

    #[cold]
    #[inline(never)]
    fn fail(&self) {
        self.poisoned.set(true);
        if let Some(instance) = self.instance.borrow().as_ref() {
            instance.context.owner.alive.set(false);
        }
    }

    fn boundary<R>(&self, call: impl FnOnce() -> Result<R>) -> Result<R> {
        #[cfg(not(target_arch = "wasm32"))]
        let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(call))
            .unwrap_or_else(|_| Err(invalid()));
        #[cfg(target_arch = "wasm32")]
        let result = call();
        if result.is_err() {
            self.fail();
        }
        result
    }
}
fn invalid() -> ApiError {
    ApiError::new(ErrorCode::InvalidState as i32)
}

/// Trap errors at a Wasm entry boundary. The engine records the trap and
/// unloads the module; continuing with partially updated game state is unsafe.
#[cfg(target_arch = "wasm32")]
#[doc(hidden)]
pub fn wasm_boundary<R>(result: Result<R>) -> R {
    result.unwrap_or_else(|_| core::arch::wasm32::unreachable())
}

#[cfg(not(target_arch = "wasm32"))]
thread_local! {
    static ERROR:RefCell<crate::__sys::Error>=const {RefCell::new(crate::__sys::Error {code:0,message:core::ptr::null()})};
    static ERROR_MESSAGE: RefCell<[u8; 64]> = const { RefCell::new([0; 64]) };
}
/// Error storage belongs to this thread and remains valid until the next
/// callin error is returned. The host reads it immediately at the boundary.
#[cfg(not(target_arch = "wasm32"))]
#[doc(hidden)]
#[inline]
pub fn error_pointer(result: Result<()>) -> *const crate::__sys::Error {
    match result {
        Ok(()) => core::ptr::null(),
        Err(error) => native_error(error),
    }
}
#[cfg(not(target_arch = "wasm32"))]
#[cold]
#[inline(never)]
fn native_error(error: ApiError) -> *const crate::__sys::Error {
    ERROR.with(|slot| {
        let mut slot = slot.borrow_mut();
        slot.code = error.code;
        ERROR_MESSAGE.with(|message| {
            let mut message = message.borrow_mut();
            use std::io::Write as _;
            // A fixed-size message is enough for this prefix and any i32 code.
            let mut buffer = &mut message[..];
            let _ = write!(
                buffer,
                "spring-sdk module callin failed (error code {})\0",
                error.code
            );
            slot.message = message.as_ptr().cast();
        });
        &*slot as *const _
    })
}

/// # Safety
/// Pointer must reference a host query byte array of `length` bytes.
#[cfg(not(target_arch = "wasm32"))]
#[doc(hidden)]
pub unsafe fn copy_message(pointer: *const u8, length: usize) -> Result<Vec<u8>> {
    Ok(unsafe { crate::native::read_slice(pointer, length)? }.to_vec())
}

#[doc(hidden)]
pub fn decode_string(bytes: Vec<u8>) -> String {
    match String::from_utf8(bytes) {
        Ok(value) => value,
        Err(error) => error.into_bytes().into_iter().map(char::from).collect(),
    }
}
fn word(bytes: &[u8], offset: usize) -> Result<u32> {
    let end = offset.checked_add(4).ok_or_else(invalid)?;
    Ok(u32::from_le_bytes(
        bytes
            .get(offset..end)
            .ok_or_else(invalid)?
            .try_into()
            .unwrap(),
    ))
}
/// Reviewed specialized console codec: offset/length pairs then level.
#[doc(hidden)]
pub fn console_payload(bytes: &[u8]) -> Result<(&[u8], &[u8], i32)> {
    if bytes.len() < 20 {
        return Err(invalid());
    }
    let span = |offset: usize| -> Result<&[u8]> {
        let begin = word(bytes, offset)? as usize;
        let length = word(bytes, offset + 4)? as usize;
        if begin < 20 {
            return Err(invalid());
        }
        bytes
            .get(begin..begin.checked_add(length).ok_or_else(invalid)?)
            .ok_or_else(invalid)
    };
    Ok((span(0)?, span(8)?, word(bytes, 16)? as i32))
}
/// Reviewed specialized command codec: six words followed by f32 parameters.
#[doc(hidden)]
pub fn command_payload(bytes: &[u8]) -> Result<(i32, i32, u32, u32, u8, Vec<f32>)> {
    let count = word(bytes, 12)? as usize;
    let expected = count
        .checked_mul(4)
        .and_then(|n| n.checked_add(24))
        .ok_or_else(invalid)?;
    if bytes.len() != expected {
        return Err(invalid());
    }
    let options = word(bytes, 20)?.try_into().map_err(|_| invalid())?;
    let params = bytes[24..]
        .as_chunks::<4>()
        .0
        .iter()
        .map(|b| f32::from_le_bytes(*b))
        .collect();
    Ok((
        word(bytes, 0)? as i32,
        word(bytes, 4)? as i32,
        word(bytes, 8)?,
        word(bytes, 16)?,
        options,
        params,
    ))
}

/// Native storage shared by initialization, subsequent engine threads, and
/// shutdown. The module is Send so its owned state can move between serialized
/// engine entries. A scoped Spring reference still cannot leave a callin.
#[cfg(not(target_arch = "wasm32"))]
pub struct NativeSlot<E: Environment, T, const MANAGED: bool = false> {
    gate: std::sync::OnceLock<std::sync::Arc<crate::native_thread::Gate>>,
    slot: std::cell::UnsafeCell<ModuleSlot<E, T>>,
    locals: Option<crate::module_local::State>,
}
// The gate excludes concurrent accesses to the slot. Its internal Rc instance
// clones never escape an entry. T and retained user captures are Send; no user
// value is accessed while another engine thread owns the gate.
#[cfg(not(target_arch = "wasm32"))]
unsafe impl<E: Environment, T: Send> Sync for NativeSlot<E, T> {}
/// A native module whose match state moves together between engine entries.
///
/// # Safety
/// All values used in managed module locals, including aliases or retained
/// callbacks sharing them, must be safe to move together with the module.
/// The module must not depend on ordinary thread locals for match state.
#[cfg(not(target_arch = "wasm32"))]
pub unsafe trait MigratingModule: Send {}
#[cfg(not(target_arch = "wasm32"))]
unsafe impl<E: Environment, T: MigratingModule> Sync for NativeSlot<E, T, true> {}
#[cfg(not(target_arch = "wasm32"))]
impl<E: Environment, T: Module<E> + Send> Default for NativeSlot<E, T> {
    fn default() -> Self {
        Self::new()
    }
}
#[cfg(not(target_arch = "wasm32"))]
impl<E: Environment, T: Module<E> + Send, const MANAGED: bool> NativeSlot<E, T, MANAGED> {
    #[doc(hidden)]
    pub fn begin_lifecycle(&self) {
        if MANAGED {
            crate::module_local::begin();
        }
    }
    #[doc(hidden)]
    pub fn finish_lifecycle(&self, slot: &ModuleSlot<E, T>) -> Result<()> {
        if MANAGED
            && !slot.transitioning.get()
            && slot.identity().is_null()
            && !crate::module_local::finish()
        {
            return Err(ApiError::new(ErrorCode::Internal as i32));
        }
        Ok(())
    }

    pub const fn new() -> Self {
        Self {
            gate: std::sync::OnceLock::new(),
            slot: std::cell::UnsafeCell::new(ModuleSlot::new()),
            locals: if MANAGED {
                Some(crate::module_local::State::new())
            } else {
                None
            },
        }
    }
    /// Read/invoke from the current engine thread. This cannot admit a worker.
    pub fn with<R>(&self, call: impl for<'a> FnOnce(&'a ModuleSlot<E, T>) -> R) -> R {
        let gate = self.gate.get().expect("native module has not initialized");
        let _entry = gate
            .enter()
            .expect("native module accessed outside engine thread");
        self.with_slot(call)
    }
    /// # Safety
    /// Called only from an engine ABI entry for this module, with live host
    /// arguments. The host must finish all entries before unloading the DLL.
    #[doc(hidden)]
    pub unsafe fn with_host<R>(&self, call: impl for<'a> FnOnce(&'a ModuleSlot<E, T>) -> R) -> R {
        let gate = self.gate.get_or_init(|| {
            let gate = std::sync::Arc::new(crate::native_thread::Gate::new());
            // OnceLock excludes all slot access until publication. Bind
            // the context gate once, rather than borrowing this RefCell
            // on every subsequent engine entry.
            unsafe { &*self.slot.get() }
                .native_gate
                .replace(Some(gate.clone()));
            gate
        });
        let _entry = unsafe { gate.enter_host() };
        self.with_slot(call)
    }

    fn with_slot<R>(&self, call: impl for<'a> FnOnce(&'a ModuleSlot<E, T>) -> R) -> R {
        let slot = unsafe { &*self.slot.get() };
        match &self.locals {
            Some(locals) => locals.enter(|| call(slot)),
            None => call(slot),
        }
    }
}

// A scoped engine module stays on the thread that initialized it. Thread-local
// storage keeps non-Send add-ons and their retained state on that thread.
#[cfg(not(target_arch = "wasm32"))]
#[doc(hidden)]
pub struct ThreadBoundSlot<E: Environment, T: 'static> {
    local: &'static std::thread::LocalKey<std::mem::ManuallyDrop<ModuleSlot<E, T>>>,
}
#[cfg(not(target_arch = "wasm32"))]
impl<E: Environment, T: Module<E>> ThreadBoundSlot<E, T> {
    pub const fn new(
        local: &'static std::thread::LocalKey<std::mem::ManuallyDrop<ModuleSlot<E, T>>>,
    ) -> Self {
        Self { local }
    }
    pub fn begin_lifecycle(&self) {
        crate::module_local::begin();
    }
    pub fn finish_lifecycle(&self, slot: &ModuleSlot<E, T>) -> Result<()> {
        let idle = !slot.transitioning.get() && slot.identity().is_null();
        if idle && !crate::module_local::finish() {
            return Err(ApiError::new(ErrorCode::Internal as i32));
        }
        Ok(())
    }
    pub fn with<R>(&self, call: impl FnOnce(&ModuleSlot<E, T>) -> R) -> R {
        self.local.with(|slot| call(slot))
    }
    /// # Safety
    /// The host must complete the module lifecycle on the initializing thread.
    pub unsafe fn with_host<R>(&self, call: impl FnOnce(&ModuleSlot<E, T>) -> R) -> R {
        self.with(call)
    }
}

#[cfg(all(test, not(target_arch = "wasm32")))]
mod tests {
    use super::*;

    struct Rules;
    impl Module<crate::RulesSynced> for Rules {
        fn initialize(_: &mut Spring<'_, crate::RulesSynced>) -> Result<Self> {
            Ok(Self)
        }
    }
    // This fixture keeps all Rc aliases inside the slot.
    unsafe impl MigratingModule for Rules {}

    #[test]
    fn module_locals_follow_the_native_slot_between_engine_threads() {
        crate::module_local! { static COUNTER: Rc<Cell<u32>> = Rc::new(Cell::new(0)); }
        static RULES: NativeSlot<crate::RulesSynced, Rules, true> = NativeSlot::new();

        unsafe {
            RULES.with_host(|_| {
                RULES.begin_lifecycle();
                COUNTER.with(|counter| counter.set(5));
            });
        }
        std::thread::spawn(|| unsafe {
            RULES.with_host(|_| {
                COUNTER.with(|counter| assert_eq!(counter.replace(9), 5));
            });
        })
        .join()
        .unwrap();
        unsafe {
            RULES.with_host(|slot| {
                COUNTER.with(|counter| assert_eq!(counter.get(), 9));
                RULES.finish_lifecycle(slot).unwrap();
                RULES.begin_lifecycle();
                COUNTER.with(|counter| assert_eq!(counter.get(), 0));
                RULES.finish_lifecycle(slot).unwrap();
            });
        }
    }
}
