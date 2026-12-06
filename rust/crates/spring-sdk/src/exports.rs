/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

/// Declare module ownership and export initialization, shutdown, environment,
/// and retained callbacks. Native module state and retained captures must be
/// Send so initialization and subsequent engine entries can use different threads.
/// Add the lifecycle exports your module uses with the individual macros.
/// Exporting a callin outside its engine environment is a compile-time error:
/// ```compile_fail
/// use spring_sdk::{Menu,Spring,Result,module::Module};
/// struct App;
/// impl Module<Menu> for App {
///     fn initialize(_: &mut Spring<'_,Menu>)->Result<Self> {Ok(Self)}
/// }
/// fn frame(_: &App,_: &mut Spring<'_,Menu>,_:i32)->Result<()> {Ok(())}
/// spring_sdk::export_module!(APP,Menu,App);
/// spring_sdk::export_game_frame!(APP,frame);
/// fn main() {}
/// ```
#[macro_export]
macro_rules! export_module {
    ($slot:ident, $environment:ty, $module:ty) => {
        #[cfg(not(target_arch="wasm32"))]
        static $slot: $crate::module::NativeSlot<$environment,$module> = const { $crate::module::NativeSlot::new() };
        $crate::export_module!(@exports $slot, $environment, $module);
    };
    // A module whose entire lifecycle stays on its engine thread can own !Send state.
    ($slot:ident, $environment:ty, $module:ty, thread_bound) => {
        #[cfg(not(target_arch="wasm32"))]
        static $slot: $crate::module::ThreadBoundSlot<$environment,$module> = {
            std::thread_local! { static LOCAL: core::mem::ManuallyDrop<$crate::module::ModuleSlot<$environment,$module>> = const { core::mem::ManuallyDrop::new($crate::module::ModuleSlot::new()) }; }
            $crate::module::ThreadBoundSlot::new(&LOCAL)
        };
        $crate::export_module!(@exports $slot, $environment, $module);
    };
    ($slot:ident, $environment:ty, $module:ty, migrating) => {
        #[cfg(not(target_arch="wasm32"))]
        static $slot: $crate::module::NativeSlot<$environment,$module,true> = const { $crate::module::NativeSlot::new() };
        #[cfg(not(target_arch="wasm32"))]
        #[unsafe(no_mangle)]
        pub static NativeModuleSupportsOverlap: u8 = 1;
        $crate::export_module!(@exports $slot, $environment, $module);
    };
    (@exports $slot:ident, $environment:ty, $module:ty) => {
        #[cfg(target_arch="wasm32")]
        std::thread_local! { static $slot: $crate::module::ModuleSlot<$environment,$module> = const { $crate::module::ModuleSlot::new() }; }
        $crate::export_callbacks!();
        #[cfg(target_arch="wasm32")]
        #[unsafe(no_mangle)]
        pub extern "C" fn SPRING_ENV_MASK() -> i32 { <$environment as $crate::Environment>::MASK as i32 }
        #[cfg(not(target_arch="wasm32"))]
        #[unsafe(no_mangle)]
        pub static NativeModuleEnvironment: u32=<$environment as $crate::Environment>::MASK;
        #[cfg(not(target_arch="wasm32"))]
        #[unsafe(no_mangle)]
        pub static NativeModuleApiVersion: [u32;3]=$crate::NATIVE_API_VERSION;
        #[cfg(not(target_arch="wasm32"))]
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn ConfigureNativeModuleJobs(count: u32, bootstrap: $crate::module::NativeJobBootstrap) {
            unsafe { $crate::module::configure_native_jobs(count, bootstrap); }
        }
        #[cfg(not(target_arch="wasm32"))]
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn InitializeNativeModule(interface:*const $crate::__sys::NativeInterface, query:*const $crate::__sys::InitializeNativeModuleQuery, result:*mut $crate::__sys::InitializeNativeModuleResult) {
            let Some(result)=(unsafe {result.as_mut()}) else {return;};
            *result=Default::default();
            [result.moduleVersionMajor,result.moduleVersionMinor,result.moduleVersionPatch]=$crate::NATIVE_API_VERSION;
            let outcome=unsafe {$slot.with_host(|slot| {
                let query=unsafe {query.as_ref()}.ok_or($crate::ApiError::new($crate::ErrorCode::InvalidArgument as i32))?;
                if query.hostVersionMajor!=$crate::NATIVE_API_VERSION[0] || query.hostVersionMinor<$crate::NATIVE_API_VERSION[1] {return Err($crate::ApiError::new($crate::ErrorCode::NotAvailable as i32));}
                $slot.begin_lifecycle();
                let outcome=unsafe {slot.initialize_native(interface)}.map(|data| result.moduleData=data);
                outcome.and($slot.finish_lifecycle(slot))
            })};
            result.error=$crate::module::error_pointer(outcome);
        }
        #[cfg(target_arch="wasm32")]
        # [unsafe(export_name="spring:module/initialize")]
        pub extern "C" fn __spring_sdk_initialize() {
            $crate::module::wasm_boundary($slot.with(|slot|unsafe {slot.initialize_wasm()}));
        }
        #[cfg(not(target_arch="wasm32"))]
        #[unsafe(no_mangle)]
        pub unsafe extern "C" fn Shutdown(_interface:*const $crate::__sys::NativeInterface, data:*mut core::ffi::c_void, _query:*const $crate::__sys::ShutdownQuery, result:*mut $crate::__sys::ShutdownResult) {
            let Some(result)=(unsafe {result.as_mut()}) else {return;};
            let outcome=unsafe {$slot.with_host(|slot| {
                let outcome=slot.validate_identity(data).and_then(|_|slot.shutdown());
                outcome.and($slot.finish_lifecycle(slot))
            })};
            result.error=$crate::module::error_pointer(outcome);
        }
        #[cfg(target_arch="wasm32")]
        #[unsafe(export_name="spring:callin/shutdown")]
        pub extern "C" fn __spring_sdk_shutdown() { $crate::module::wasm_boundary($slot.with(|slot|slot.shutdown())); }
    };
}
