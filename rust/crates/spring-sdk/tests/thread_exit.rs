//! A native module leaves nothing on the engine's thread that runs at the thread's exit: glibc
//! keeps a library with such a destructor registered mapped after the engine unloads it.
#![cfg(all(target_os = "linux", target_env = "gnu"))]

use core::ffi::{c_char, c_void};
use spring_sdk::jobs::{JobError, JobId, Worker};
use spring_sdk::{Result, Spring, Ui, module};
use std::cell::Cell;

type Destructor = unsafe extern "C" fn(*mut c_void);
type Register = unsafe extern "C" fn(Destructor, *mut c_void, *mut c_void) -> i32;
type Entry = unsafe extern "C" fn(*mut c_void);

unsafe extern "C" {
    fn dlsym(handle: *mut c_void, name: *const c_char) -> *mut c_void;
}

thread_local! { static REGISTERED: Cell<usize> = const { Cell::new(0) }; }

/// In glibc's place: counts this thread's registrations, then makes them.
#[unsafe(no_mangle)]
unsafe extern "C" fn __cxa_thread_atexit_impl(
    destructor: Destructor,
    object: *mut c_void,
    library: *mut c_void,
) -> i32 {
    REGISTERED.set(REGISTERED.get() + 1);
    const RTLD_NEXT: *mut c_void = core::ptr::without_provenance_mut(usize::MAX);
    unsafe {
        let next = dlsym(RTLD_NEXT, c"__cxa_thread_atexit_impl".as_ptr());
        core::mem::transmute::<*mut c_void, Register>(next)(destructor, object, library)
    }
}

unsafe extern "C" fn host_thread(entry: Entry, state: *mut c_void) -> bool {
    // A C thread, as the engine's are.
    type Start = unsafe extern "C" fn(*mut c_void) -> *mut c_void;
    unsafe extern "C" {
        fn pthread_create(id: *mut usize, attr: *const c_void, f: Start, arg: *mut c_void) -> i32;
        fn pthread_join(id: usize, result: *mut *mut c_void) -> i32;
    }
    unsafe extern "C" fn run(call: *mut c_void) -> *mut c_void {
        let (entry, state) = unsafe { *call.cast::<(Entry, *mut c_void)>() };
        unsafe { entry(state) };
        core::ptr::null_mut()
    }
    let mut call = (entry, state);
    let mut id = 0;
    unsafe {
        pthread_create(&mut id, core::ptr::null(), run, (&raw mut call).cast()) == 0
            && pthread_join(id, core::ptr::null_mut()) == 0
    }
}

const SLOW: Worker = Worker::new("slow", |bytes| {
    std::thread::sleep(std::time::Duration::from_millis(20));
    bytes.to_vec()
});

struct App {
    results: Cell<usize>,
}
impl module::Module<Ui> for App {
    fn initialize(_: &mut Spring<'_, Ui>) -> Result<Self> {
        Ok(Self {
            results: Cell::new(0),
        })
    }
    fn job_result(
        &self,
        _: &mut Spring<'_, Ui>,
        _: JobId,
        result: core::result::Result<&[u8], JobError>,
    ) -> Result<()> {
        assert_eq!(result, Ok(&[7][..]));
        self.results.set(self.results.get() + 1);
        Ok(())
    }
}

// A module whose whole life is on the engine's thread, as the game's interface and effects are.
spring_sdk::export_module!(APP, Ui, App, thread_bound);

/// `check` on a thread as the engine's: not one Rust started, which has a registration already.
fn on_engine_thread(check: fn()) {
    unsafe extern "C" fn entry(state: *mut c_void) {
        let state = unsafe { &mut *state.cast::<(fn(), bool)>() };
        state.1 = std::panic::catch_unwind(state.0).is_ok();
    }
    let mut state = (check, false);
    assert!(unsafe { host_thread(entry, (&raw mut state).cast()) });
    assert!(state.1);
}

#[test]
fn a_plain_spawn_registers_on_the_spawning_thread() {
    on_engine_thread(|| {
        let before = REGISTERED.get();
        std::thread::spawn(|| ()).join().unwrap();
        assert!(REGISTERED.get() > before);
    });
}

#[test]
fn a_module_with_jobs_and_threads_registers_nothing_on_the_engines_thread() {
    on_engine_thread(module_life);
}

fn module_life() {
    unsafe { module::configure_native_jobs(2, host_thread) };
    let interface = spring_sdk::__sys::NativeInterface::default();
    let before = REGISTERED.get();
    APP.begin_lifecycle();
    APP.with(|slot| {
        unsafe { slot.initialize_native(&interface) }.unwrap();
        let thread = module::start_threads(|| std::thread::spawn(|| 7)).unwrap();
        assert_eq!(thread.join().unwrap(), 7);
        for tick in 0..3 {
            // The second tick waits for the first one's jobs: the workers are still asleep.
            slot.invoke_tick_for_environment::<127, 2, _>(|_, spring| {
                for _ in 0..if tick == 0 { 2 } else { 0 } {
                    spring.jobs().run_next_tick(SLOW, &[7])?;
                }
                Ok(())
            })
            .unwrap();
        }
        slot.invoke(|app, _| {
            assert_eq!(app.results.get(), 2);
            Ok(())
        })
        .unwrap();
        slot.shutdown().unwrap();
        APP.finish_lifecycle(slot).unwrap();
    });
    assert_eq!(REGISTERED.get(), before);
}
