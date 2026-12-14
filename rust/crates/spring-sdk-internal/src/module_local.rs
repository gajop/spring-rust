//! Match state that the SDK drops before unloading a native module.
//!
//! Wasm gets ordinary thread locals. A native module's values are dropped when
//! its exported lifecycle ends, without registering a thread-exit destructor
//! that could keep the library mapped. Ordinary host callers (such as tests)
//! get Rust's normal thread-exit cleanup.

/// Declare module-thread locals with the same syntax as `std::thread_local!`.
#[macro_export]
macro_rules! module_local {
    ($( $(#[$attr:meta])* $vis:vis static $name:ident : $ty:ty = $init:expr; )*) => {$(
        #[cfg(target_arch = "wasm32")]
        std::thread_local! { $(#[$attr])* $vis static $name: $ty = $init; }
        #[cfg(not(target_arch = "wasm32"))]
        $(#[$attr])*
        $vis static $name: $crate::module_local::Local<$ty> = {
            std::thread_local! {
                static MANAGED: core::mem::ManuallyDrop<core::cell::RefCell<Option<$ty>>> =
                    const { core::mem::ManuallyDrop::new(core::cell::RefCell::new(None)) };
                static ORDINARY: $ty = $init;
            }
            $crate::module_local::Local::new(&MANAGED, &ORDINARY, || $init, || {
                // Drop outside the borrow, just as for a module's owned state.
                let _value = MANAGED.with(|cell| cell.borrow_mut().take());
            })
        };
    )*};
}

#[cfg(not(target_arch = "wasm32"))]
mod native {
    extern crate std;

    use alloc::{collections::BTreeMap, rc::Rc, vec::Vec};
    use core::mem::ManuallyDrop;
    use core::{
        any::Any,
        cell::{Cell, RefCell},
    };
    use std::thread::LocalKey;

    /// The teardowns registered outside a module's own state, run at its end.
    type CleanupStack = ManuallyDrop<RefCell<Vec<fn()>>>;

    std::thread_local! {
        static ACTIVE: Cell<bool> = const { Cell::new(false) };
        static CLEANUP: CleanupStack = const { ManuallyDrop::new(RefCell::new(Vec::new())) };
        static OWNER: Cell<Option<core::ptr::NonNull<State>>> = const { Cell::new(None) };
    }

    /// Storage for a native module that follows engine ownership.
    #[doc(hidden)]
    pub struct State {
        active: Cell<bool>,
        values: RefCell<BTreeMap<usize, Rc<dyn Any>>>,
        cleanup: RefCell<Vec<fn()>>,
    }

    impl Default for State {
        fn default() -> Self {
            Self::new()
        }
    }

    impl State {
        pub const fn new() -> Self {
            Self {
                active: Cell::new(false),
                values: RefCell::new(BTreeMap::new()),
                cleanup: RefCell::new(Vec::new()),
            }
        }

        pub fn enter<R>(&self, call: impl FnOnce() -> R) -> R {
            struct Restore(Option<core::ptr::NonNull<State>>);
            impl Drop for Restore {
                fn drop(&mut self) {
                    OWNER.set(self.0);
                }
            }
            let _restore = Restore(OWNER.replace(Some(self.into())));
            call()
        }
    }

    fn with_owner<R>(call: impl FnOnce(&State) -> R) -> Option<R> {
        // The entry guard keeps the owner alive and on this thread through the call.
        OWNER.get().map(|owner| call(unsafe { owner.as_ref() }))
    }

    #[doc(hidden)]
    pub fn begin() {
        if with_owner(|owner| owner.active.set(true)).is_none() {
            ACTIVE.set(true);
        }
    }

    /// Register a teardown for match state that lives outside an SDK local.
    /// Call once when initializing the state. Returns false outside a managed
    /// module lifecycle, where the caller continues to own that state.
    pub fn on_shutdown(drop: fn()) -> bool {
        if let Some(registered) = with_owner(|owner| {
            if owner.active.get() {
                owner.cleanup.borrow_mut().push(drop);
            }
            owner.active.get()
        }) {
            return registered;
        }
        if !ACTIVE.get() {
            return false;
        }
        CLEANUP.with(|cleanup| cleanup.borrow_mut().push(drop));
        true
    }

    #[doc(hidden)]
    pub fn finish() -> bool {
        if let Some(clean) = with_owner(|owner| {
            if !owner.active.replace(false) {
                return true;
            }
            let cleanup = owner.cleanup.take();
            let mut clean = true;
            for drop in cleanup.into_iter().rev() {
                clean &= std::panic::catch_unwind(drop).is_ok();
            }
            let values = owner.values.take();
            clean &=
                std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| drop(values))).is_ok();
            clean
        }) {
            return clean;
        }
        let mut clean = true;
        if ACTIVE.replace(false) {
            let cleanup = CLEANUP.with(|cleanup| core::mem::take(&mut *cleanup.borrow_mut()));
            for drop in cleanup.into_iter().rev() {
                clean &= std::panic::catch_unwind(drop).is_ok();
            }
        }
        clean
    }

    #[doc(hidden)]
    pub struct Local<T: 'static> {
        managed: &'static LocalKey<ManuallyDrop<RefCell<Option<T>>>>,
        ordinary: &'static LocalKey<T>,
        init: fn() -> T,
        reset: fn(),
    }
    impl<T> Local<T> {
        pub const fn new(
            managed: &'static LocalKey<ManuallyDrop<RefCell<Option<T>>>>,
            ordinary: &'static LocalKey<T>,
            init: fn() -> T,
            reset: fn(),
        ) -> Self {
            Self {
                managed,
                ordinary,
                init,
                reset,
            }
        }

        #[inline]
        pub fn with<R>(&'static self, f: impl FnOnce(&T) -> R) -> R {
            if let Some(owner) = OWNER.get() {
                // The owning slot serializes entries, including initialization and shutdown.
                let owner = unsafe { owner.as_ref() };
                if owner.active.get() {
                    let key = core::ptr::from_ref(self).addr();
                    let existing = owner.values.borrow().get(&key).cloned();
                    let value = existing.unwrap_or_else(|| {
                        let value = Rc::new((self.init)());
                        owner.values.borrow_mut().insert(key, value.clone());
                        value
                    });
                    return f(value.downcast_ref::<T>().expect("module local type"));
                }
            }
            if !ACTIVE.get() {
                return self.ordinary.with(f);
            }
            self.managed.with(|cell| {
                if let Some(value) = &*cell.borrow() {
                    return f(value);
                }
                let value = (self.init)();
                *cell.borrow_mut() = Some(value);
                on_shutdown(self.reset);
                f(cell.borrow().as_ref().unwrap())
            })
        }
    }
    impl<T> Local<Cell<T>> {
        #[inline]
        pub fn get(&'static self) -> T
        where
            T: Copy,
        {
            self.with(Cell::get)
        }
        #[inline]
        pub fn set(&'static self, value: T) {
            self.with(|cell| cell.set(value));
        }
        #[inline]
        pub fn replace(&'static self, value: T) -> T {
            self.with(|cell| cell.replace(value))
        }
        #[inline]
        pub fn take(&'static self) -> T
        where
            T: Default,
        {
            self.with(Cell::take)
        }
    }
    impl<T> Local<RefCell<T>> {
        #[inline]
        pub fn with_borrow<R>(&'static self, f: impl FnOnce(&T) -> R) -> R {
            self.with(|cell| f(&cell.borrow()))
        }
        #[inline]
        pub fn with_borrow_mut<R>(&'static self, f: impl FnOnce(&mut T) -> R) -> R {
            self.with(|cell| f(&mut cell.borrow_mut()))
        }
    }

    #[cfg(test)]
    mod tests {
        use super::*;
        use alloc::rc::Rc;

        module_local! { static MATCH: RefCell<Rc<u32>> = RefCell::new(Rc::new(1)); }

        #[test]
        fn drops_match_state_and_restores_initial_value() {
            MATCH.with_borrow_mut(|value| *value = Rc::new(2));
            for _ in 0..2 {
                begin();
                let previous = MATCH.with_borrow(|value| {
                    assert_eq!(**value, 1);
                    MATCH.with_borrow(Rc::downgrade)
                });
                assert!(finish());
                assert!(previous.upgrade().is_none());
                assert_eq!(MATCH.with_borrow(|value| **value), 2);
            }
        }
    }
}

#[cfg(not(target_arch = "wasm32"))]
pub use native::*;
