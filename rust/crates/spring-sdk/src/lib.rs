/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

//! Scoped engine access shared by native and WebAssembly modules.

extern crate alloc;
#[cfg(all(not(target_arch = "wasm32"), panic = "abort"))]
compile_error!(
    "native spring-sdk modules require panic=unwind to contain panics at C ABI boundaries"
);
use core::marker::PhantomData;
#[cfg(not(target_arch = "wasm32"))]
#[doc(hidden)]
pub use spring_native_sys as __sys;
pub use spring_sdk_internal::{
    ApiError, DamageResult, ErrorCode, Float3, Result, UnitId, WeaponDefId,
};
use std::cell::Cell;
#[cfg(target_arch = "wasm32")]
use std::rc::Rc as Shared;
#[cfg(not(target_arch = "wasm32"))]
use std::sync::Arc as Shared;
#[cfg(not(target_arch = "wasm32"))]
mod native_thread;
#[path = "../../spring-sdk-internal/src/pcg.rs"]
mod pcg;

#[cfg(not(target_arch = "wasm32"))]
type Weak<T> = std::sync::Weak<T>;
#[cfg(target_arch = "wasm32")]
type Weak<T> = std::rc::Weak<T>;

/// Native retained captures must survive the loading-to-game-thread handoff.
#[cfg(not(target_arch = "wasm32"))]
pub trait RetainedCapture: Send {}
#[cfg(not(target_arch = "wasm32"))]
impl<T: Send> RetainedCapture for T {}
#[cfg(target_arch = "wasm32")]
pub trait RetainedCapture {}
#[cfg(target_arch = "wasm32")]
impl<T> RetainedCapture for T {}

mod sealed {
    pub trait Environment {}
}

/// An engine execution environment. Implementations are sealed.
pub trait Environment: sealed::Environment + 'static {
    const MASK: u32;
}

macro_rules! environments {
    ($($name:ident = $mask:expr),* $(,)?) => {$ (
        pub enum $name {}
        impl sealed::Environment for $name {}
        impl Environment for $name { const MASK:u32 = $mask; }
    )*};
}
environments!(
    RulesSynced = 1,
    RulesUnsynced = 2,
    GaiaSynced = 4,
    GaiaUnsynced = 8,
    Ui = 16,
    Menu = 32,
    Intro = 64,
    All = 127
);

pub mod capabilities {
    use super::*;
    macro_rules! capability {
        ($name:ident: [$($parent:ident),*] => $($environment:ident),*) => {
            pub trait $name: Environment $(+ $parent)* {}
            $(impl $name for $environment {})*
            impl $name for All {}
        };
    }
    capability!(Common: [] => RulesSynced, RulesUnsynced, GaiaSynced, GaiaUnsynced, Ui, Menu, Intro);
    capability!(Render: [Common] => RulesUnsynced, GaiaUnsynced, Ui, Menu, Intro);
    capability!(World: [Common] => RulesSynced, RulesUnsynced, GaiaSynced, GaiaUnsynced, Ui, Intro);
    capability!(Launch: [Common] => RulesSynced, RulesUnsynced, GaiaSynced, GaiaUnsynced, Ui, Menu);
    capability!(Game: [World, Launch] => RulesSynced, RulesUnsynced, GaiaSynced, GaiaUnsynced, Ui);
    capability!(Session: [Render, Launch] => RulesUnsynced, GaiaUnsynced, Ui, Menu);
    capability!(Synced: [Game] => RulesSynced, GaiaSynced);
    capability!(Local: [Game, Session] => RulesUnsynced, GaiaUnsynced, Ui);
    capability!(Downloads: [Session] => Ui, Menu);
    capability!(Replay: [Render, World] => RulesUnsynced, GaiaUnsynced, Ui, Intro);
}

/// Access to Spring for one engine callin. It cannot be stored beyond that
/// callin or sent/shared with a worker thread. It does not borrow game state.
///
/// Engine references cannot be sent to workers:
/// ```compile_fail
/// use spring_sdk::{Spring,Ui};
/// fn worker(spring: &mut Spring<'_,Ui>) {
///     std::thread::scope(|threads| { threads.spawn(move || { let _=spring.game().get_game_frame(); }); });
/// }
/// ```
/// Synced modules cannot invoke rendering calls:
/// ```compile_fail
/// use spring_sdk::{Spring,RulesSynced};
/// fn render(spring: &mut Spring<'_,RulesSynced>) {
///     let _=spring.gfx().get_matrix_data(0);
/// }
/// ```
/// UI modules cannot mutate synced units:
/// ```compile_fail
/// use spring_sdk::{Spring,Ui,unit_control::DestroyUnitOptions};
/// fn mutate(spring: &mut Spring<'_,Ui>) {
///     let _=spring.unit_control().destroy_unit(1,DestroyUnitOptions::default());
/// }
/// ```
/// Snapshot modules expose values, with no ambient engine functions:
/// ```compile_fail
/// use spring_sdk::types::game::get_game_frame;
/// ```
pub struct Spring<'call, E: Environment> {
    engine: Backend<'call>,
    environment: PhantomData<E>,
}

impl<E: Environment> Spring<'_, E> {
    /// Keep module identity in a long-lived model. Engine access through it
    /// still requires an active callin of this module.
    pub fn module_ref(&self) -> ModuleRef<E> {
        ModuleRef {
            owner: self.engine.owner.identity.clone(),
            environment: PhantomData,
        }
    }

    /// Pass another scoped handle to a helper while retaining the environment.
    /// It stays tied to this callin and cannot be stored or sent to a worker.
    pub fn reborrow(&self) -> Spring<'_, E> {
        Spring {
            engine: Backend {
                owner: self.engine.owner,
                scope: PhantomData,
            },
            environment: PhantomData,
        }
    }
}

/// Module context created at its engine entry point. Nested callins can enter
/// without borrowing the module's mutable application state.
pub struct ModuleContext<E: Environment> {
    owner: Shared<Authority>,
    environment: PhantomData<E>,
    affinity: PhantomData<*mut ()>,
}

impl<E: Environment> ModuleContext<E> {
    /// # Safety
    /// Called only by the module's engine initialization entry point, on the
    /// engine callin thread. The interface and its tables must remain valid
    /// until the context is dropped, and belong to environment `E`.
    #[cfg(not(target_arch = "wasm32"))]
    pub unsafe fn from_native(raw: *const spring_native_sys::NativeInterface) -> Result<Self> {
        unsafe { Self::from_native_with_gate(raw, None) }
    }

    #[cfg(not(target_arch = "wasm32"))]
    pub(crate) unsafe fn from_native_with_gate(
        raw: *const spring_native_sys::NativeInterface,
        gate: Option<Shared<native_thread::Gate>>,
    ) -> Result<Self> {
        if raw.is_null() {
            return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
        }
        Ok(Self {
            owner: Shared::new_cyclic(|identity| Authority {
                identity: identity.clone(),
                raw,
                native_tables: unsafe { native::Tables::new(raw) },
                gate: gate.unwrap_or_else(|| Shared::new(native_thread::Gate::new())),
                scopes: Cell::new(0),
                alive: Cell::new(true),
                error: Cell::new(None),
                unsynced_rng: Cell::new(None),
                panic: Default::default(),
                callback_failed: Default::default(),
                jobs: Default::default(),
                cus_queue: Default::default(),
                cus_flush: Cell::new(None),
                cus_batch: Cell::new(None),
            }),
            environment: PhantomData,
            affinity: PhantomData,
        })
    }

    /// # Safety
    /// The module must export `E::MASK` and be loaded in that environment.
    #[cfg(target_arch = "wasm32")]
    pub unsafe fn from_wasm() -> Self {
        Self {
            owner: Shared::new_cyclic(|identity| Authority {
                identity: identity.clone(),
                scopes: Cell::new(0),
                alive: Cell::new(true),
                error: Cell::new(None),
                unsynced_rng: Cell::new(None),
                cus_queue: Default::default(),
                cus_flush: Cell::new(None),
            }),
            environment: PhantomData,
            affinity: PhantomData,
        }
    }

    /// Enter an engine callin. The higher-ranked lifetime prevents a Spring
    /// handle (or one of its API families) escaping the callin. Nested calls
    /// enter another independent scope on the same engine thread.
    ///
    /// An API family cannot escape its callin:
    /// ```compile_fail
    /// use spring_sdk::{ModuleContext,Ui};
    /// fn escape(context: &ModuleContext<Ui>) {
    ///     let _leaked=context.with_spring(|spring| spring.game());
    /// }
    /// ```
    pub fn with_spring<R>(
        &self,
        callin: impl for<'call> FnOnce(&mut Spring<'call, E>) -> R,
    ) -> Result<R> {
        #[cfg(not(target_arch = "wasm32"))]
        let _entry = self.owner.gate.enter()?;
        let mut spring = Spring {
            engine: Backend {
                owner: &self.owner,
                scope: PhantomData,
            },
            environment: PhantomData,
        };
        spring.engine.check()?;
        let _scope = ActiveScope::enter_callin(&self.owner);
        let result = callin(&mut spring);
        spring.engine.check()?;
        Ok(result)
    }
}

impl<E: Environment> Drop for ModuleContext<E> {
    fn drop(&mut self) {
        #[cfg(not(target_arch = "wasm32"))]
        let _entry = self
            .owner
            .gate
            .enter()
            .expect("module context dropped outside engine entry");
        self.owner.alive.set(false);
        #[cfg(not(target_arch = "wasm32"))]
        self.owner.refuse_cus_batch();
        callbacks::clear_owner(&self.owner);
        #[cfg(not(target_arch = "wasm32"))]
        self.owner.jobs.borrow_mut().shutdown();
    }
}

/// One CUS operation's arguments: unit, instance, operation, piece, axis, target, value, then
/// the three floats as bits (`spring:columns` `cus-operations`, `ColumnsApi::CusOperations`).
pub(crate) type CusRecord = [u32; 10];

/// Whether CUS animation operations are batched (`Authority::queue_cus`). A native host is
/// asked at run time. A Wasm module batches only when built with `--cfg spring_cus_operations`:
/// then it imports `spring:columns` `cus-operations`, which an engine without it refuses at
/// link time; without the flag the import is never referenced and each operation is its own
/// `spring:cus` call, so the module loads on older engines.
const CUS_BATCHING: bool = !cfg!(target_arch = "wasm32") || cfg!(spring_cus_operations);

/// The most operations one `cus-operations` call takes (the host's `MAX_ENTRIES`,
/// `rts/WasmInterface/core/bindings/WasmCoreColumns.h`).
pub(crate) const CUS_BATCH_MAX: usize = 1 << 20;

struct Authority {
    identity: Weak<Authority>,
    #[cfg(not(target_arch = "wasm32"))]
    raw: *const spring_native_sys::NativeInterface,
    #[cfg(not(target_arch = "wasm32"))]
    native_tables: native::Tables,
    #[cfg(not(target_arch = "wasm32"))]
    gate: Shared<native_thread::Gate>,
    /// Entry scopes open on this module (the outermost closes a callin).
    scopes: Cell<usize>,
    alive: Cell<bool>,
    error: Cell<Option<ApiError>>,
    unsynced_rng: Cell<Option<pcg::Pcg32>>,
    #[cfg(not(target_arch = "wasm32"))]
    panic: std::cell::RefCell<Option<Box<dyn core::any::Any + Send>>>,
    #[cfg(not(target_arch = "wasm32"))]
    callback_failed: std::sync::atomic::AtomicBool,
    #[cfg(not(target_arch = "wasm32"))]
    jobs: std::cell::RefCell<jobs::native::State>,
    /// CUS animation operations not yet sent (`cus::CusEngine`): sent in one
    /// `cus-operations` call before the next engine call of any kind and before
    /// the callin returns, so the engine sees them in the same order among its
    /// calls as one call each.
    cus_queue: std::cell::RefCell<alloc::vec::Vec<CusRecord>>,
    /// The flush while operations are queued. A pointer set by `queue_cus`, so that a module
    /// that never animates (a pure worker) does not import `cus-operations`.
    cus_flush: Cell<Option<fn(&Authority)>>,
    /// Whether this callin may send `CusOperations` (asked once per callin, with an empty
    /// call: the engine grants it to synced invocations alone); where not, each operation is
    /// its own `spring:cus` call, as with a host without the call.
    #[cfg(not(target_arch = "wasm32"))]
    cus_batch: Cell<Option<bool>>,
}

impl Authority {
    /// Queue a CUS operation; false (nothing queued) where a call now would not reach the
    /// engine: an unloaded module or a pending error. Called only through
    /// [`ModuleRef::with_active_owner`], whose check is the one that this thread is inside one
    /// of the module's callins (not repeated here).
    pub(crate) fn queue_cus(&self, operation: CusRecord) -> bool {
        debug_assert!(self.scopes.get() != 0, "queue_cus outside a callin");
        if !CUS_BATCHING {
            return false;
        }
        // natively one decision per callin, cached (`may_batch_cus`, which folds these in)
        #[cfg(target_arch = "wasm32")]
        if !self.alive.get() || self.error.get().is_some() {
            return false;
        }
        #[cfg(not(target_arch = "wasm32"))]
        if !self.may_batch_cus() {
            return false;
        }
        self.cus_queue.borrow_mut().push(operation);
        self.cus_flush.set(Some(Self::flush_cus));
        true
    }

    /// Send the queued operations of a callin unwinding from a panic, as unbatched calls
    /// made before the panic would have reached the engine; a failure is not a second panic
    /// (that would abort the process), the module boundary reports the first.
    #[cfg(not(target_arch = "wasm32"))]
    #[cold]
    #[inline(never)]
    fn flush_cus_unwinding(&self) {
        self.cus_flush.set(None);
        let queued = core::mem::take(&mut *self.cus_queue.borrow_mut());
        let _ = self.send_cus_chunks(&queued);
    }

    /// `send_cus` of the operations in order, at most `CUS_BATCH_MAX` a call (the host
    /// refuses a longer one whole); stops at the first chunk not sent whole. Sent without
    /// statuses, so the host stops at the first failing operation, as the scalar calls'
    /// `expect` would: nothing after a failure runs, in a chunk or after it.
    fn send_cus_chunks(&self, queued: &[CusRecord]) -> Result<usize> {
        let mut sent = 0;
        for chunk in queued.chunks(CUS_BATCH_MAX) {
            let done = self.send_cus(chunk)?;
            sent += done;
            if done != chunk.len() {
                break;
            }
        }
        Ok(sent)
    }

    #[cold]
    #[inline(never)]
    fn flush_cus(&self) {
        self.cus_flush.set(None);
        // taken: an engine callback during the call may queue its own
        let mut queued = core::mem::take(&mut *self.cus_queue.borrow_mut());
        let sent = self.send_cus_chunks(&queued);
        // as each queued call's own `expect` would
        if sent != Ok(queued.len()) {
            panic!("CUS engine operation failed");
        }
        queued.clear();
        let mut queue = self.cus_queue.borrow_mut();
        if queue.is_empty() {
            *queue = queued;
        }
    }

    #[cfg(target_arch = "wasm32")]
    fn send_cus(&self, queued: &[CusRecord]) -> Result<usize> {
        spring_sdk_internal::columns::cus_operations(queued, None)
    }

    /// The native interface's `ColumnsApi::CusOperations` (`queue_cus` queues only with it).
    #[cfg(not(target_arch = "wasm32"))]
    fn send_cus(&self, queued: &[CusRecord]) -> Result<usize> {
        let call = self
            .cus_operations()
            .ok_or_else(|| ApiError::new(ErrorCode::NotAvailable as i32))?;
        let query = __sys::ColumnsCusOperationsQuery {
            records: queued.as_ptr().cast(),
            count: columns::native::len(queued.len())?,
            statuses: core::ptr::null_mut(),
        };
        columns::native::count(&columns::native::run(call, &query))
    }

    /// Whether the engine takes `CusOperations` in this callin: there, and granted (an empty
    /// call, which does nothing, answers it), asked once per callin.
    #[cfg(not(target_arch = "wasm32"))]
    fn may_batch_cus(&self) -> bool {
        if let Some(may) = self.cus_batch.get() {
            return may;
        }
        // a loaded module without a pending error, granted the call; what sets an error or
        // unloads the module sets this to false (`refuse_cus_batch`) for the rest of the callin
        let may = self.alive.get() && self.error.get().is_none() && self.send_cus(&[]) == Ok(0);
        self.cus_batch.set(Some(may));
        may
    }

    /// No more batching in this callin: an error is pending or the module is unloading.
    #[cfg(not(target_arch = "wasm32"))]
    pub(crate) fn refuse_cus_batch(&self) {
        self.cus_batch.set(Some(false));
    }

    #[cfg(not(target_arch = "wasm32"))]
    fn cus_operations(
        &self,
    ) -> Option<
        unsafe extern "C" fn(*const __sys::ColumnsCusOperationsQuery, *mut __sys::ColumnsResult),
    > {
        unsafe { self.raw.as_ref()?.columns.as_ref()?.CusOperations }
    }
}

// Native access to Cells is serialized by gate. Authority never escapes the
// SDK: contexts and Spring tokens are !Send/!Sync; retained handlers are Send
// and invoke under this same gate. The host owns the interface lifetime.
#[cfg(not(target_arch = "wasm32"))]
unsafe impl Send for Authority {}
#[cfg(not(target_arch = "wasm32"))]
unsafe impl Sync for Authority {}

#[cfg(not(target_arch = "wasm32"))]
thread_local! {
    static ACTIVE_OWNER: Cell<*const Authority> = const { Cell::new(core::ptr::null()) };
}
#[cfg(not(target_arch = "wasm32"))]
module_local! {
    static OUTER_OWNERS: std::cell::RefCell<Vec<*const Authority>> = const { std::cell::RefCell::new(Vec::new()) };
}
struct ActiveScope<'a> {
    owner: &'a Authority,
    #[cfg(not(target_arch = "wasm32"))]
    previous: *const Authority,
    /// A host callin's own scope (`ModuleContext::with_spring`): the enclosing callin's CUS
    /// batch decision, set aside for this one (which asks again) and restored at its end.
    /// None for a scope inside the same callin (a retained reference), which keeps it.
    #[cfg(not(target_arch = "wasm32"))]
    callin_batch: Option<Option<bool>>,
    affinity: PhantomData<*mut ()>,
}
impl<'a> ActiveScope<'a> {
    /// The scope of a host callin: it starts without the enclosing callin's CUS batch
    /// decision (the engine's authority may differ in a nested callin) and sends its queued
    /// operations before it ends.
    #[cfg(not(target_arch = "wasm32"))]
    #[inline]
    fn enter_callin(owner: &'a Authority) -> Self {
        Self::open(owner, Some(owner.cus_batch.take()))
    }
    #[cfg(target_arch = "wasm32")]
    #[inline]
    fn enter_callin(owner: &'a Authority) -> Self {
        Self::open(owner)
    }

    /// A scope inside the enclosing callin (a retained reference): its CUS batch decision kept.
    #[cfg(not(target_arch = "wasm32"))]
    #[inline]
    fn enter(owner: &'a Authority) -> Self {
        Self::open(owner, None)
    }
    #[cfg(target_arch = "wasm32")]
    #[inline]
    fn enter(owner: &'a Authority) -> Self {
        Self::open(owner)
    }

    #[inline]
    fn open(
        owner: &'a Authority,
        #[cfg(not(target_arch = "wasm32"))] callin_batch: Option<Option<bool>>,
    ) -> Self {
        owner.scopes.set(owner.scopes.get() + 1);
        #[cfg(not(target_arch = "wasm32"))]
        let previous = ACTIVE_OWNER.with(|active| {
            let previous = active.get();
            if !core::ptr::eq(previous, owner) {
                active.set(owner);
            }
            previous
        });
        #[cfg(not(target_arch = "wasm32"))]
        if !previous.is_null() && !core::ptr::eq(previous, owner) {
            Self::push_outer(previous);
        }
        Self {
            owner,
            #[cfg(not(target_arch = "wasm32"))]
            previous,
            #[cfg(not(target_arch = "wasm32"))]
            callin_batch,
            affinity: PhantomData,
        }
    }
    #[cfg(not(target_arch = "wasm32"))]
    #[cold]
    #[inline(never)]
    fn push_outer(owner: *const Authority) {
        OUTER_OWNERS.with(|owners| owners.borrow_mut().push(owner));
    }
    #[cfg(not(target_arch = "wasm32"))]
    #[cold]
    #[inline(never)]
    fn pop_outer(owner: *const Authority) {
        OUTER_OWNERS.with(|owners| {
            let removed = owners.borrow_mut().pop();
            debug_assert_eq!(removed, Some(owner));
        });
    }
    #[cfg(not(target_arch = "wasm32"))]
    #[inline]
    fn contains(owner: *const Authority) -> bool {
        ACTIVE_OWNER.with(|active| active.get() == owner)
            || OUTER_OWNERS.with(|owners| owners.borrow().contains(&owner))
    }
}
impl ActiveScope<'_> {
    /// A host callin's scope, or the outermost (on Wasm, a host callin never nests).
    #[inline]
    fn is_callin(&self) -> bool {
        #[cfg(not(target_arch = "wasm32"))]
        if self.callin_batch.is_some() {
            return true;
        }
        self.owner.scopes.get() == 1
    }

    /// Close the scope: its depth and, natively, the thread's active owner.
    #[inline]
    fn leave(&self) {
        self.owner.scopes.set(self.owner.scopes.get() - 1);
        // the enclosing callin's decision back (none at the outermost: the next asks again),
        // withdrawn if an error or unload came since it decided
        #[cfg(not(target_arch = "wasm32"))]
        if let Some(outer) = self.callin_batch {
            let owner = self.owner;
            let still = owner.alive.get() && owner.error.get().is_none();
            owner.cus_batch.set(outer.map(|may| may && still));
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            if !self.previous.is_null() && !core::ptr::eq(self.previous, self.owner) {
                Self::pop_outer(self.previous);
            }
            if !core::ptr::eq(self.previous, self.owner) {
                ACTIVE_OWNER.with(|active| active.set(self.previous));
            }
        }
    }
}
impl Drop for ActiveScope<'_> {
    #[inline]
    fn drop(&mut self) {
        // closes the scope however what follows ends: a failed send below panics (as each
        // queued call's own `expect` would), and the module boundary that catches it finds
        // the depth and the thread's owner restored
        struct Close<'s, 'a>(&'s ActiveScope<'a>);
        impl Drop for Close<'_, '_> {
            #[inline]
            fn drop(&mut self) {
                self.0.leave();
            }
        }
        let _close = Close(self);
        // a callin's scope: nothing it queued outlives it (sent while the scope is still
        // open, under its own authority, as each queued call would have been)
        if self.is_callin()
            && let Some(flush) = self.owner.cus_flush.get()
        {
            // a callin unwinding from a panic: sent without a second panic
            #[cfg(not(target_arch = "wasm32"))]
            if std::thread::panicking() {
                self.owner.flush_cus_unwinding();
                return;
            }
            flush(self.owner);
        }
    }
}

/// A module identifier for models that outlive one callin. It contains no
/// engine API table. Each use obtains a fresh scoped Spring reference, only
/// while this module is already inside an engine callin. Native identifiers
/// can move with module state; worker threads cannot obtain engine access.
pub struct ModuleRef<E: Environment> {
    #[cfg(not(target_arch = "wasm32"))]
    owner: std::sync::Weak<Authority>,
    #[cfg(target_arch = "wasm32")]
    owner: std::rc::Weak<Authority>,
    environment: PhantomData<fn() -> E>,
}
/// [`ModuleRef::key`].
#[derive(Clone)]
pub struct ModuleKey(
    #[cfg(not(target_arch = "wasm32"))] std::sync::Weak<Authority>,
    #[cfg(target_arch = "wasm32")] std::rc::Weak<Authority>,
);
impl PartialEq for ModuleKey {
    fn eq(&self, other: &Self) -> bool {
        self.0.ptr_eq(&other.0)
    }
}
impl Eq for ModuleKey {}

impl<E: Environment> Clone for ModuleRef<E> {
    fn clone(&self) -> Self {
        Self {
            owner: self.owner.clone(),
            environment: PhantomData,
        }
    }
}
impl<E: Environment> ModuleRef<E> {
    /// Which module instance the handle reaches, for any environment: equal for every handle to
    /// the same instance, so a helper can keep what it built for a module instead of building it
    /// per callin. A kept key holds its instance's allocation, so a later instance never compares
    /// equal to it.
    pub fn key(&self) -> ModuleKey {
        ModuleKey(self.owner.clone())
    }

    /// `call` with the module's authority, only where `with_spring` would reach it: on a
    /// thread inside one of the module's callins (native: its entry scope is open on this
    /// thread; Wasm: the module is in a callin). Otherwise `None`, the authority untouched.
    pub(crate) fn with_active_owner<R>(&self, call: impl FnOnce(&Authority) -> R) -> Option<R> {
        #[cfg(target_arch = "wasm32")]
        {
            let strong = self.owner.upgrade()?;
            if strong.scopes.get() == 0 {
                return None;
            }
            Some(call(&strong))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            let pointer = self.owner.as_ptr();
            if !ActiveScope::contains(pointer) {
                return None;
            }
            // as `with_spring`: TLS membership proves a live enclosing scope on this
            // thread holds the authority and its entry guard
            Some(call(unsafe { &*pointer }))
        }
    }

    pub fn with_spring<R>(
        &self,
        call: impl for<'call> FnOnce(&mut Spring<'call, E>) -> Result<R>,
    ) -> Result<R> {
        let invalid = || ApiError::new(ErrorCode::InvalidState as i32);
        #[cfg(target_arch = "wasm32")]
        let strong = self.owner.upgrade().ok_or_else(invalid)?;
        #[cfg(target_arch = "wasm32")]
        let owner = &*strong;
        #[cfg(not(target_arch = "wasm32"))]
        let owner = {
            let pointer = self.owner.as_ptr();
            if !ActiveScope::contains(pointer) {
                return Err(invalid());
            }
            // TLS membership proves a live enclosing scope holds this
            // authority and its entry guard. Weak retains the allocation's
            // identity, so a dead owner's address cannot be reused here.
            unsafe { &*pointer }
        };
        #[cfg(target_arch = "wasm32")]
        if owner.scopes.get() == 0 {
            return Err(invalid());
        }
        let engine = Backend {
            owner,
            scope: PhantomData,
        };
        engine.check()?;
        let result = engine.with_nested(call);
        engine.finish(result)
    }
}

struct Backend<'call> {
    // The enclosing callback owns the strong reference. Keep a direct borrow
    // so API calls do not load through a reference to its Arc/Rc wrapper.
    owner: &'call Authority,
    // Invariant call lifetime, and !Send + !Sync on both targets.
    scope: PhantomData<(&'call mut &'call (), *mut ())>,
}

impl Backend<'_> {
    fn reborrow(&self) -> Backend<'_> {
        Backend {
            owner: self.owner,
            scope: PhantomData,
        }
    }
    #[cfg(not(target_arch = "wasm32"))]
    fn raw(&self) -> *const spring_native_sys::NativeInterface {
        self.owner.raw
    }

    #[inline]
    fn check(&self) -> Result<()> {
        // queued CUS operations go before this call
        if let Some(flush) = self.owner.cus_flush.get() {
            flush(self.owner);
        }
        // Every Backend borrows a live entry guard, or is constructed inside
        // that guard by a retained callback/ModuleRef. It is !Send. The gate
        // cannot hand off to another thread while this token exists.
        if !self.owner.alive.get() {
            return Err(ApiError::new(ErrorCode::InvalidState as i32));
        }
        #[cfg(not(target_arch = "wasm32"))]
        if self
            .owner
            .callback_failed
            .load(std::sync::atomic::Ordering::Relaxed)
        {
            return self.callback_failure();
        }
        #[cfg(target_arch = "wasm32")]
        if let Some(error) = self.owner.error.take() {
            return Err(error);
        }
        Ok(())
    }

    #[cfg(not(target_arch = "wasm32"))]
    #[cold]
    #[inline(never)]
    fn callback_failure(&self) -> Result<()> {
        self.owner
            .callback_failed
            .store(false, std::sync::atomic::Ordering::Relaxed);
        let panic = self.owner.panic.borrow_mut().take();
        if let Some(panic) = panic {
            std::panic::resume_unwind(panic);
        }
        Err(self
            .owner
            .error
            .take()
            .unwrap_or_else(|| ApiError::new(ErrorCode::InvalidState as i32)))
    }

    #[inline]
    fn finish<R>(&self, result: Result<R>) -> Result<R> {
        self.check()?;
        result
    }

    fn with_nested<E: Environment, R>(
        &self,
        callback: impl for<'call> FnOnce(&mut Spring<'call, E>) -> R,
    ) -> R {
        let mut spring = Spring {
            engine: Backend {
                owner: self.owner,
                scope: PhantomData,
            },
            environment: PhantomData,
        };
        let _scope = ActiveScope::enter(self.owner);
        callback(&mut spring)
    }
}

pub mod types {
    #[cfg(target_arch = "wasm32")]
    include!(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../rts/wasm/generated/sdk/scoped_types_wasm.rs"
    ));
    #[cfg(not(target_arch = "wasm32"))]
    include!(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../../rts/wasm/generated/sdk/scoped_types.rs"
    ));
}

/// Command arguments borrowed for one callback. Use `to_owned` to retain them.
/// ```compile_fail
/// fn escape(command: &spring_sdk::CallinCommand<'_>) -> &'static [f32] {
///     command.params
/// }
/// ```
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct CallinCommand<'call> {
    pub id: i32,
    pub time_out: i32,
    pub page_index: u32,
    pub num_params: u32,
    pub tag: u32,
    pub options: u8,
    pub params: &'call [f32],
}
impl CallinCommand<'_> {
    pub fn to_owned(&self) -> types::callins::NativeCallinCommand {
        types::callins::NativeCallinCommand {
            id: self.id,
            time_out: self.time_out,
            page_index: self.page_index,
            num_params: self.num_params,
            tag: self.tag,
            options: self.options,
            params: self.params.to_vec(),
        }
    }
}
impl<'a> From<&'a types::callins::NativeCallinCommand> for CallinCommand<'a> {
    fn from(value: &'a types::callins::NativeCallinCommand) -> Self {
        Self {
            id: value.id,
            time_out: value.time_out,
            page_index: value.page_index,
            num_params: value.num_params,
            tag: value.tag,
            options: value.options,
            params: &value.params,
        }
    }
}
impl<'a> From<&CallinCommand<'a>> for CallinCommand<'a> {
    fn from(value: &CallinCommand<'a>) -> Self {
        *value
    }
}

include!(concat!(
    env!("CARGO_MANIFEST_DIR"),
    "/../../../rts/wasm/generated/sdk/scoped_api.rs"
));

pub use spring_sdk_internal::{cmd, consts, gl, los_state, module_local, mouse, render_profile};
#[path = "../../spring-sdk-internal/src/gfx_params.rs"]
mod gfx_params;
pub use gfx_params::*;
pub mod log_level {
    pub const DEBUG: i32 = 20;
    pub const INFO: i32 = 30;
    pub const NOTICE: i32 = 35;
    pub const WARNING: i32 = 40;
    pub const ERROR: i32 = 50;
    pub const FATAL: i32 = 60;
}
#[doc(hidden)]
pub use alloc::format as __format;
mod helpers;
mod logging;
pub use helpers::Hit;
pub use logging::ResultExt;
pub mod callbacks;
pub mod columns;
pub mod commands;
pub mod cus;
pub mod default_interface;
mod exports;
pub use spring_sdk_internal::fault;
pub mod jobs;
pub mod module;
#[cfg(not(target_arch = "wasm32"))]
mod native;
pub mod rml;
pub mod video;
#[cfg(target_arch = "wasm32")]
mod wasm;
#[cfg(target_arch = "wasm32")]
pub use spring_sdk_internal::export_callin_scratch;
#[cfg(target_arch = "wasm32")]
#[doc(hidden)]
pub use spring_sdk_internal::generated::__core_callin_scratch_wire as __callin_wire;

/// Export the Wasm callback dispatcher once per module. Native callbacks use
/// C trampolines and need no exported dispatcher.
#[macro_export]
macro_rules! export_callbacks {
    () => {
        #[cfg(target_arch = "wasm32")]
        #[unsafe(export_name = "spring:callback/dispatch")]
        pub extern "C" fn __spring_sdk_callback_dispatch(id: i32, data: i32) {
            $crate::callbacks::__dispatch(id as u32, data as u32);
        }
    };
}

#[cfg(all(test, not(target_arch = "wasm32")))]
mod tests;

include!(concat!(
    env!("CARGO_MANIFEST_DIR"),
    "/../../../rts/wasm/generated/sdk/scoped_callins.rs"
));
#[cfg(not(target_arch = "wasm32"))]
#[doc(hidden)]
pub use native::callins as __native_callins;
