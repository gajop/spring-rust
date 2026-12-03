// This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
//! Jobs in private instances, available in every Core environment.
//!
//! Synced results arrive before GameFrame in the next simulation frame, in global
//! submission order. Local/UI/menu results arrive before the next Update after
//! sealing; Intro uses loading-screen updates. Local IDs/limits are per owner.
//! Job exports receive copied bytes and must not call engine imports.

use crate::{ApiError, ErrorCode, Result, wasm_slice_parts};

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub struct JobId(pub u32);

/// A worker execution failure, delivered deterministically rather than faulting
/// the rules instance. Host resource failures terminate simulation separately.
#[cfg(feature = "alloc")]
pub use crate::job_batch::JobError;
#[cfg(not(feature = "alloc"))]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct JobError(pub u32);

mod raw {
    #[link(wasm_import_module = "spring:jobs")]
    unsafe extern "C" {
        #[link_name = "submit"]
        pub safe fn submit(name: i32, name_bytes: i32, input: i32, input_bytes: i32) -> i64;
        #[link_name = "submit-to"]
        pub safe fn submit_to(
            module: i32,
            module_bytes: i32,
            name: i32,
            name_bytes: i32,
            input: i32,
            input_bytes: i32,
        ) -> i64;
        #[link_name = "submit-to-with-mode"]
        pub safe fn submit_to_with_mode(
            module: i32,
            module_bytes: i32,
            name: i32,
            name_bytes: i32,
            input: i32,
            input_bytes: i32,
            mode: i32,
        ) -> i64;
        #[link_name = "submit-to-after-ticks"]
        pub safe fn submit_to_after_ticks(
            module: i32,
            module_bytes: i32,
            name: i32,
            name_bytes: i32,
            input: i32,
            input_bytes: i32,
            mode: i32,
            delay_ticks: i32,
        ) -> i64;
        #[cfg(feature = "alloc")]
        #[link_name = "run-batch-to"]
        pub safe fn run_batch_to(
            module: i32,
            module_bytes: i32,
            name: i32,
            name_bytes: i32,
            input: i32,
            input_bytes: i32,
            output: i32,
            output_bytes: i32,
        ) -> i64;
        #[cfg(feature = "alloc")]
        #[link_name = "run-batch-to-with-mode"]
        pub safe fn run_batch_to_with_mode(
            module: i32,
            module_bytes: i32,
            name: i32,
            name_bytes: i32,
            input: i32,
            input_bytes: i32,
            output: i32,
            output_bytes: i32,
            mode: i32,
        ) -> i64;
        #[cfg(feature = "alloc")]
        #[link_name = "run-batch-to-with-snapshot"]
        pub safe fn run_batch_to_with_snapshot(
            module: i32,
            module_bytes: i32,
            name: i32,
            name_bytes: i32,
            input: i32,
            input_bytes: i32,
            output: i32,
            output_bytes: i32,
            mode: i32,
            snapshot: i32,
            snapshot_bytes: i32,
        ) -> i64;
        #[cfg(feature = "alloc")]
        #[link_name = "run-batch-to-buffer"]
        pub safe fn run_batch_to_buffer(
            module: i32,
            module_bytes: i32,
            name: i32,
            name_bytes: i32,
            input: i32,
            input_bytes: i32,
            output: i32,
            output_bytes: i32,
            mode: i32,
        ) -> i64;
        #[cfg(feature = "alloc")]
        #[link_name = "run-batch-to-buffer-with-snapshot"]
        pub safe fn run_batch_to_buffer_with_snapshot(
            module: i32,
            module_bytes: i32,
            name: i32,
            name_bytes: i32,
            input: i32,
            input_bytes: i32,
            output: i32,
            output_bytes: i32,
            mode: i32,
            snapshot: i32,
            snapshot_bytes: i32,
        ) -> i64;
    }
}

#[link(wasm_import_module = "spring:job-snapshot")]
unsafe extern "C" {
    #[link_name = "load-i32"]
    safe fn snapshot_load_i32(byte_offset: u32) -> u32;
    #[link_name = "copy-to"]
    safe fn snapshot_copy_to_raw(byte_offset: u32, destination: i32, bytes: i32);
    #[link_name = "size"]
    safe fn snapshot_size_raw() -> u32;
    #[link_name = "array-i32"]
    safe fn snapshot_array_i32_raw(byte_offset: u32) -> u32;
}

/// Load a little-endian word from the immutable input of the current snapshot job.
/// Traps in ordinary call-ins and when the word crosses the provided input boundary.
#[inline]
pub fn snapshot_load_u32(byte_offset: u32) -> u32 {
    snapshot_load_i32(byte_offset)
}

/// Byte length of the immutable input of the current snapshot job.
#[inline]
pub fn snapshot_size() -> u32 {
    snapshot_size_raw()
}

/// Copy a range from the current snapshot into a slice in the worker's own memory.
/// The whole range is checked once. Traps outside a snapshot job or on an invalid range.
#[inline]
pub fn snapshot_copy_to(byte_offset: u32, destination: &mut [u8]) -> Result<()> {
    let (pointer, bytes) = crate::wasm_mut_slice_parts(destination)?;
    snapshot_copy_to_raw(byte_offset, pointer, bytes);
    Ok(())
}

/// A borrowed range of little-endian words in the current job snapshot.
pub struct SnapshotWords<'snapshot> {
    byte_offset: u32,
    words: usize,
    lifetime: core::marker::PhantomData<&'snapshot [u8]>,
}

impl SnapshotWords<'_> {
    pub fn len(&self) -> usize {
        self.words
    }

    pub fn is_empty(&self) -> bool {
        self.words == 0
    }

    /// Read one word within this view.
    #[inline]
    pub fn get(&self, index: usize) -> Option<u32> {
        (index < self.words).then(|| snapshot_array_i32_raw(self.byte_offset + index as u32 * 4))
    }

    /// Read the range in order. The engine lowers each read to a shared Wasm load.
    #[inline]
    pub fn iter(&self) -> impl ExactSizeIterator<Item = u32> + '_ {
        let byte_offset = self.byte_offset;
        (0..self.words).map(move |index| snapshot_array_i32_raw(byte_offset + index as u32 * 4))
    }
}

/// Check one range and let the worker read its words directly from shared memory.
/// Returns `None` if the range exceeds the current snapshot.
/// The view lasts for the callback, including when the engine reuses a job instance.
#[inline]
pub fn with_snapshot_words<R>(
    byte_offset: u32,
    words: usize,
    read: impl for<'snapshot> FnOnce(SnapshotWords<'snapshot>) -> R,
) -> Option<R> {
    let available = snapshot_size_raw().checked_sub(byte_offset)?;
    if words > (available / 4) as usize {
        return None;
    }
    Some(read(SnapshotWords {
        byte_offset,
        words,
        lifetime: core::marker::PhantomData,
    }))
}

/// A borrowed byte range in the current job snapshot.
pub struct SnapshotBytes<'snapshot> {
    byte_offset: u32,
    bytes: usize,
    lifetime: core::marker::PhantomData<&'snapshot [u8]>,
}

impl SnapshotBytes<'_> {
    /// Read a byte inside this view.
    #[inline]
    pub fn byte(&self, offset: usize) -> Option<u8> {
        // The underlying word load can use the zero padding at the end of
        // the snapshot. Only the addressed byte is exposed by this view.
        (offset < self.bytes)
            .then(|| snapshot_array_i32_raw(self.byte_offset + offset as u32) as u8)
    }

    /// Read an unaligned little-endian word inside this view.
    #[inline]
    pub fn word(&self, offset: usize) -> Option<u32> {
        (offset <= self.bytes && self.bytes - offset >= 4)
            .then(|| snapshot_array_i32_raw(self.byte_offset + offset as u32))
    }
}

/// Check one byte range and allow local reads through the view for the callback.
#[inline]
pub fn with_snapshot_bytes<R>(
    byte_offset: u32,
    bytes: usize,
    read: impl for<'snapshot> FnOnce(SnapshotBytes<'snapshot>) -> R,
) -> Option<R> {
    if bytes > snapshot_size_raw().checked_sub(byte_offset)? as usize {
        return None;
    }
    Some(read(SnapshotBytes {
        byte_offset,
        bytes,
        lifetime: core::marker::PhantomData,
    }))
}

/// Synchronous ordered pure jobs, returning owned bytes directly. An empty
/// module name means this module. No result scratch export/callback is needed.
#[cfg(feature = "alloc")]
pub fn run_batch_to(
    module_name: &str,
    export_name: &str,
    jobs: &[crate::job_batch::BatchJob<'_>],
) -> Result<alloc::vec::Vec<crate::job_batch::OwnedJobResult>> {
    run_batch_impl(
        module_name,
        export_name,
        jobs,
        |[
            module,
            module_bytes,
            name,
            name_bytes,
            input,
            input_bytes,
            output,
            output_bytes,
        ]| {
            raw::run_batch_to(
                module,
                module_bytes,
                name,
                name_bytes,
                input,
                input_bytes,
                output,
                output_bytes,
            )
        },
    )
}

#[cfg(feature = "alloc")]
pub fn run_batch_to_with_mode(
    module_name: &str,
    export_name: &str,
    jobs: &[crate::job_batch::BatchJob<'_>],
    mode: i32,
) -> Result<alloc::vec::Vec<crate::job_batch::OwnedJobResult>> {
    run_batch_impl(
        module_name,
        export_name,
        jobs,
        |[
            module,
            module_bytes,
            name,
            name_bytes,
            input,
            input_bytes,
            output,
            output_bytes,
        ]| {
            raw::run_batch_to_with_mode(
                module,
                module_bytes,
                name,
                name_bytes,
                input,
                input_bytes,
                output,
                output_bytes,
                mode,
            )
        },
    )
}

#[cfg(feature = "alloc")]
pub fn run_batch_to_with_snapshot(
    module_name: &str,
    export_name: &str,
    jobs: &[crate::job_batch::BatchJob<'_>],
    mode: i32,
    snapshot: &[u8],
) -> Result<alloc::vec::Vec<crate::job_batch::OwnedJobResult>> {
    if snapshot.len() > crate::job_batch::MAX_BYTES {
        return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
    }
    let (snapshot, snapshot_bytes) = wasm_slice_parts(snapshot)?;
    run_batch_impl(
        module_name,
        export_name,
        jobs,
        |[
            module,
            module_bytes,
            name,
            name_bytes,
            input,
            input_bytes,
            output,
            output_bytes,
        ]| {
            raw::run_batch_to_with_snapshot(
                module,
                module_bytes,
                name,
                name_bytes,
                input,
                input_bytes,
                output,
                output_bytes,
                mode,
                snapshot,
                snapshot_bytes,
            )
        },
    )
}

#[cfg(feature = "alloc")]
pub fn run_batch_into<'jobs, 'output>(
    module_name: &str,
    export_name: &str,
    jobs: &'jobs [crate::job_batch::BatchJob<'jobs>],
    mode: i32,
    snapshot: Option<&[u8]>,
    output: &'output mut [u8],
) -> Result<crate::job_batch::BufferedJobResults<'jobs, 'output>> {
    validate_batch_names(module_name, export_name)?;
    let snapshot = snapshot
        .map(|bytes| {
            if bytes.len() > crate::job_batch::MAX_BYTES {
                return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
            }
            wasm_slice_parts(bytes)
        })
        .transpose()?;
    let reserved = crate::job_batch::output_buffer_size(jobs)?;
    let output = output
        .get_mut(..reserved)
        .ok_or_else(|| ApiError::new(ErrorCode::BufferOverflow as i32))?;
    let (input, _) = crate::job_batch::encode(jobs)?;
    let size = call_batch_into(
        module_name,
        export_name,
        &input,
        output,
        |[
            module,
            module_bytes,
            name,
            name_bytes,
            input,
            input_bytes,
            output,
            output_bytes,
        ]| {
            if let Some((snapshot, snapshot_bytes)) = snapshot {
                raw::run_batch_to_buffer_with_snapshot(
                    module,
                    module_bytes,
                    name,
                    name_bytes,
                    input,
                    input_bytes,
                    output,
                    output_bytes,
                    mode,
                    snapshot,
                    snapshot_bytes,
                )
            } else {
                raw::run_batch_to_buffer(
                    module,
                    module_bytes,
                    name,
                    name_bytes,
                    input,
                    input_bytes,
                    output,
                    output_bytes,
                    mode,
                )
            }
        },
    )?;
    crate::job_batch::decode_buffered(&output[..size], jobs)
}

#[cfg(feature = "alloc")]
fn validate_batch_names(module_name: &str, export_name: &str) -> Result<()> {
    if module_name.len() > 256 || export_name.is_empty() || export_name.len() > 256 {
        return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
    }
    Ok(())
}

#[cfg(feature = "alloc")]
fn run_batch_impl(
    module_name: &str,
    export_name: &str,
    jobs: &[crate::job_batch::BatchJob<'_>],
    call: impl FnOnce([i32; 8]) -> i64,
) -> Result<alloc::vec::Vec<crate::job_batch::OwnedJobResult>> {
    validate_batch_names(module_name, export_name)?;
    let (input, capacity) = crate::job_batch::encode(jobs)?;
    let mut output = alloc::vec![0u8; capacity];
    let size = call_batch_into(module_name, export_name, &input, &mut output, call)?;
    crate::job_batch::decode(&output[..size], jobs)
}

#[cfg(feature = "alloc")]
fn call_batch_into(
    module_name: &str,
    export_name: &str,
    input: &[u8],
    output: &mut [u8],
    call: impl FnOnce([i32; 8]) -> i64,
) -> Result<usize> {
    let (module, module_bytes) = wasm_slice_parts(module_name.as_bytes())?;
    let (name, name_bytes) = wasm_slice_parts(export_name.as_bytes())?;
    let (input, input_bytes) = wasm_slice_parts(input)?;
    let (pointer, output_bytes) = crate::wasm_mut_slice_parts(output)?;
    let packed = call([
        module,
        module_bytes,
        name,
        name_bytes,
        input,
        input_bytes,
        pointer,
        output_bytes,
    ]) as u64;
    let status = (packed >> 32) as i32;
    if status != 0 {
        return Err(ApiError::new(status));
    }
    let size = packed as u32 as usize;
    if size > output.len() {
        return Err(ApiError::new(ErrorCode::InvalidState as i32));
    }
    Ok(size)
}

/// Submit a named `(input_ptr: i32, input_len: i32) -> i64` worker export.
/// The output packs a u32 pointer in the low word and byte length in the high
/// word. The engine copies inputs now and copies results back next frame.
///
/// Call `export_job_results!(handler, capacity)` once in the submitting module.
/// Export `SPRING_JOB_INPUT_BUFFER` and `SPRING_JOB_INPUT_CAPACITY` for workers.
#[inline]
pub fn submit(export_name: &str, input: &[u8]) -> Result<JobId> {
    if export_name.is_empty() || export_name.len() > 256 || input.len() > 1024 * 1024 {
        return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
    }
    let (name, name_bytes) = wasm_slice_parts(export_name.as_bytes())?;
    let (input, input_bytes) = wasm_slice_parts(input)?;
    let packed = raw::submit(name, name_bytes, input, input_bytes) as u64;
    let status = (packed >> 32) as i32;
    if status != 0 {
        return Err(ApiError::new(status));
    }
    Ok(JobId(packed as u32))
}

/// Run an export from another loaded compatible module, retaining results in the
/// submitting module. This lets rules use a small dedicated navigation worker
/// instead of instantiating the entire game's large linear memory per job.
/// Synced owners can target either synced world; local owners target their own
/// environment. Workers in every world are forbidden from calling host imports.
#[inline]
pub fn submit_to(module_name: &str, export_name: &str, input: &[u8]) -> Result<JobId> {
    if module_name.is_empty() {
        return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
    }
    submit_to_impl(
        module_name,
        export_name,
        input,
        |[module, module_bytes, name, name_bytes, input, input_bytes]| {
            raw::submit_to(module, module_bytes, name, name_bytes, input, input_bytes)
        },
    )
}

/// An empty module name targets the submitting module.
pub fn submit_to_with_mode(
    module_name: &str,
    export_name: &str,
    input: &[u8],
    mode: i32,
) -> Result<JobId> {
    submit_to_impl(
        module_name,
        export_name,
        input,
        |[module, module_bytes, name, name_bytes, input, input_bytes]| {
            raw::submit_to_with_mode(
                module,
                module_bytes,
                name,
                name_bytes,
                input,
                input_bytes,
                mode,
            )
        },
    )
}

/// An empty module name targets the submitting module.
/// Delivers deterministically at `submitted_frame + delay_ticks` (`1..=300`; unsynced queues only allow `1`).
pub fn submit_to_after_ticks(
    module_name: &str,
    export_name: &str,
    input: &[u8],
    mode: i32,
    delay_ticks: u32,
) -> Result<JobId> {
    if delay_ticks == 0 || delay_ticks > 300 {
        return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
    }
    submit_to_impl(
        module_name,
        export_name,
        input,
        |[module, module_bytes, name, name_bytes, input, input_bytes]| {
            raw::submit_to_after_ticks(
                module,
                module_bytes,
                name,
                name_bytes,
                input,
                input_bytes,
                mode,
                delay_ticks as i32,
            )
        },
    )
}

fn submit_to_impl(
    module_name: &str,
    export_name: &str,
    input: &[u8],
    call: impl FnOnce([i32; 6]) -> i64,
) -> Result<JobId> {
    if module_name.len() > 256
        || export_name.is_empty()
        || export_name.len() > 256
        || input.len() > 1024 * 1024
    {
        return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
    }
    let (module, module_bytes) = wasm_slice_parts(module_name.as_bytes())?;
    let (name, name_bytes) = wasm_slice_parts(export_name.as_bytes())?;
    let (input, input_bytes) = wasm_slice_parts(input)?;
    let packed = call([module, module_bytes, name, name_bytes, input, input_bytes]) as u64;
    let status = (packed >> 32) as i32;
    if status != 0 {
        return Err(ApiError::new(status));
    }
    Ok(JobId(packed as u32))
}

/// Export the result scratch buffer and a callback taking
/// `(JobId, core::result::Result<&[u8], JobError>)`. The borrowed bytes are valid
/// only during the callback; copy anything needed later into game state.
#[macro_export]
macro_rules! export_job_results {
    ($handler:path, $capacity:expr) => {
        #[cfg(target_arch = "wasm32")]
        static mut __SPRING_JOB_RESULTS: [u8; $capacity] = [0; $capacity];

        #[cfg(target_arch = "wasm32")]
        #[unsafe(export_name = "SPRING_JOB_RESULT_BUFFER")]
        pub extern "C" fn __spring_job_result_buffer() -> i32 {
            core::ptr::addr_of_mut!(__SPRING_JOB_RESULTS) as *mut u8 as usize as i32
        }

        #[cfg(target_arch = "wasm32")]
        #[unsafe(export_name = "SPRING_JOB_RESULT_CAPACITY")]
        pub extern "C" fn __spring_job_result_capacity() -> i32 {
            const {
                assert!($capacity > 0 && $capacity <= 1024 * 1024);
            }
            $capacity as i32
        }

        #[cfg(target_arch = "wasm32")]
        #[unsafe(export_name = "spring:jobs/result")]
        pub extern "C" fn __spring_job_result(id: i32, status: i32, pointer: i32, len: i32) {
            // A handler requiring &'static bytes must not type-check: the
            // engine reuses scratch after this callback. Coerce to a function
            // accepting any borrowed lifetime before constructing the slice.
            let handler: for<'result> fn(
                $crate::jobs::JobId,
                core::result::Result<&'result [u8], $crate::jobs::JobError>,
            ) = $handler;
            if status != 0 {
                handler(
                    $crate::jobs::JobId(id as u32),
                    Err($crate::jobs::JobError(status as u32)),
                );
                return;
            }
            assert_eq!(pointer, __spring_job_result_buffer());
            assert!(len >= 0 && len as usize <= $capacity);
            // The engine has returned from all workers and written this private
            // buffer. Results never re-enter another result callback, and the
            // guest has no threads or shared memory.
            let bytes =
                unsafe { core::slice::from_raw_parts(pointer as u32 as *const u8, len as usize) };
            handler($crate::jobs::JobId(id as u32), Ok(bytes));
        }
    };
}
