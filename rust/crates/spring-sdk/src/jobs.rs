/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

//! Pure byte-in/byte-out workers on native and Wasm. Declare workers with
//! `export_jobs!`. Use `spring.jobs().run_this_tick(...)` for ordered results
//! before returning, or `run_next_tick(...)` for delivery to `Module::job_result`
//! before the next tick. Workers must not read mutable globals or use engine
//! imports. Wasm defaults to a fresh instance; native runs a plain function
//! on a bounded thread pool. Pass every input explicitly, including random seeds.
//!
//! Export GameFrame for synced modules and Update for other environments. Work
//! submitted in a tick is sealed after it, and results arrive before the next
//! tick, in submission order. Native loading currently supports Menu and All;
//! their jobs use Update. Shutdown waits for workers before releasing module code.

use crate::{ApiError, Environment, ErrorCode, Result, Spring};
pub use spring_sdk_internal::job_batch::{BatchJob, JobError, OwnedJobResult};
#[cfg(target_arch = "wasm32")]
pub use spring_sdk_internal::job_batch::{BufferedJobResults, output_buffer_size};
#[cfg(target_arch = "wasm32")]
pub use spring_sdk_internal::jobs::JobId;
#[cfg(not(target_arch = "wasm32"))]
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub struct JobId(pub u32);
pub type JobResult<'a> = core::result::Result<&'a [u8], JobError>;

pub const MAX_BYTES: usize = 1024 * 1024;
/// Maximum fixed tick delay accepted by [`Jobs::run_after_ticks`].
pub const MAX_DELAY_TICKS: u32 = 300;
#[cfg(not(target_arch = "wasm32"))]
const MAX_JOBS: usize = 256;
/// Native job threads at most, within the host's budget (the cores its own pool leaves): more
/// slowed the engine's own stages beside a movement step worked out ahead (2,000-ship fight).
#[cfg(not(target_arch = "wasm32"))]
const MAX_THREADS: usize = 4;
#[cfg(not(target_arch = "wasm32"))]
const MAX_BATCH_BYTES: usize = 16 * MAX_BYTES;

/// A declared pure worker. Use `export_jobs!` so its name is also exported in
/// Wasm. The function cannot capture a Spring handle or application state.
#[derive(Clone, Copy)]
pub struct Worker {
    name: &'static str,
    #[cfg(not(target_arch = "wasm32"))]
    run: fn(&[u8]) -> Vec<u8>,
    wasm_module: Option<&'static str>,
}
impl Worker {
    #[doc(hidden)]
    pub const fn new(name: &'static str, run: fn(&[u8]) -> Vec<u8>) -> Self {
        #[cfg(target_arch = "wasm32")]
        let _ = run;
        Self {
            name,
            #[cfg(not(target_arch = "wasm32"))]
            run,
            wasm_module: None,
        }
    }

    /// Use an export from a small, separately loaded Wasm worker module instead
    /// of cloning the submitting module's memory. Native uses the worker's
    /// linked function; the module name describes only its Wasm deployment.
    pub const fn in_wasm_module(mut self, name: &'static str) -> Self {
        self.wasm_module = Some(name);
        self
    }
}

/// Select Wasm worker instantiation per submission. Native workers use the same
/// function calls regardless of the mode.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(i32)]
pub enum InstanceMode {
    /// A fresh store and instance with the ordinary allocator.
    #[default]
    Fresh = 0,
    /// A fresh store and instance backed by recycled allocations when available.
    Pooled = 1,
    /// Allow a live instance to be reused for later jobs on the same thread,
    /// whichever export of the worker module they call.
    ///
    /// Memory, globals and tables can retain mutations. Results and failures
    /// must depend solely on the current input, even after arbitrary previous
    /// jobs or when the engine runs the job in a fresh instance.
    Reuse = 2,
}

pub struct Jobs<'a, 'call, E: Environment>(&'a Spring<'call, E>);
impl<'call, E: Environment> Spring<'call, E> {
    pub fn jobs(&self) -> Jobs<'_, 'call, E> {
        Jobs(self)
    }
}
impl<E: Environment> Jobs<'_, '_, E> {
    /// Execute pure jobs now and join the whole batch before returning owned
    /// results in input order. No `Module::job_result` callback runs here; queued
    /// next-tick results keep their ordinary delivery boundary.
    ///
    /// Each input/output bound is at most 1 MiB. A tick admits 256 total jobs
    /// and 16 MiB total input across synchronous and deferred submissions, plus
    /// 16 MiB synchronous output reservations. Invalid/over-quota batches admit
    /// nothing. Guest traps/import attempts/oversized outputs occupy their own
    /// `Err(JobError)` slots. Host resource failure returns an API error/trap.
    pub fn run_this_tick(
        &self,
        worker: Worker,
        jobs: &[BatchJob<'_>],
    ) -> Result<Vec<OwnedJobResult>> {
        self.0.engine.check()?;
        if worker.name.is_empty()
            || worker.name.len() > 256
            || worker
                .wasm_module
                .is_some_and(|name| name.is_empty() || name.len() > 256)
        {
            return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
        }
        spring_sdk_internal::job_batch::bounds(jobs)?;
        #[cfg(target_arch = "wasm32")]
        let result = spring_sdk_internal::jobs::run_batch_to(
            worker.wasm_module.unwrap_or(""),
            worker.name,
            jobs,
        );
        #[cfg(not(target_arch = "wasm32"))]
        let result = self
            .0
            .engine
            .owner
            .jobs
            .try_borrow_mut()
            .map_err(|_| ApiError::new(ErrorCode::InvalidState as i32))?
            .run_batch(worker, jobs);
        self.0.engine.finish(result)
    }

    /// Queue a pure worker; deliver its result to `Module::job_result` before
    /// the next tick, in submission order. For synced code a tick is a GameFrame;
    /// for unsynced code it is an Update.
    pub fn run_next_tick(&self, worker: Worker, input: &[u8]) -> Result<JobId> {
        self.0.engine.check()?;
        if worker.name.is_empty()
            || worker.name.len() > 256
            || input.len() > MAX_BYTES
            || worker
                .wasm_module
                .is_some_and(|name| name.is_empty() || name.len() > 256)
        {
            return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
        }
        #[cfg(target_arch = "wasm32")]
        let result = match worker.wasm_module {
            Some(module) => spring_sdk_internal::jobs::submit_to(module, worker.name, input),
            None => spring_sdk_internal::jobs::submit(worker.name, input),
        };
        #[cfg(not(target_arch = "wasm32"))]
        let result = self.0.engine.owner.jobs.borrow_mut().submit(worker, input);
        self.0.engine.finish(result)
    }

    /// Like [`Self::run_this_tick`], with an explicit Wasm instance mode.
    /// Using this method in Wasm requires an engine with the instance-mode API.
    pub fn run_this_tick_with_mode(
        &self,
        worker: Worker,
        jobs: &[BatchJob<'_>],
        mode: InstanceMode,
    ) -> Result<Vec<OwnedJobResult>> {
        #[cfg(target_arch = "wasm32")]
        {
            self.0.engine.check()?;
            if worker.wasm_module == Some("") {
                return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
            }
            self.0
                .engine
                .finish(spring_sdk_internal::jobs::run_batch_to_with_mode(
                    worker.wasm_module.unwrap_or(""),
                    worker.name,
                    jobs,
                    mode as i32,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            let _ = mode;
            self.run_this_tick(worker, jobs)
        }
    }

    /// Run a batch with results written into a caller-owned buffer. Use
    /// [`output_buffer_size`] to reserve space and reuse it across batches.
    /// Returned slices borrow the buffer until the caller finishes reading them.
    /// Existing worker exports return their usual scratch pointer and length.
    #[cfg(target_arch = "wasm32")]
    pub fn run_this_tick_into<'jobs, 'output>(
        &self,
        worker: Worker,
        jobs: &'jobs [BatchJob<'jobs>],
        mode: InstanceMode,
        output: &'output mut [u8],
    ) -> Result<BufferedJobResults<'jobs, 'output>> {
        self.0.engine.check()?;
        if worker.wasm_module == Some("") {
            return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
        }
        self.0
            .engine
            .finish(spring_sdk_internal::jobs::run_batch_into(
                worker.wasm_module.unwrap_or(""),
                worker.name,
                jobs,
                mode as i32,
                output,
            ))
    }

    /// Like [`Self::run_next_tick`], with an explicit Wasm instance mode.
    /// Using this method in Wasm requires an engine with the instance-mode API.
    pub fn run_next_tick_with_mode(
        &self,
        worker: Worker,
        input: &[u8],
        mode: InstanceMode,
    ) -> Result<JobId> {
        #[cfg(target_arch = "wasm32")]
        {
            self.0.engine.check()?;
            if worker.wasm_module == Some("") {
                return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
            }
            self.0
                .engine
                .finish(spring_sdk_internal::jobs::submit_to_with_mode(
                    worker.wasm_module.unwrap_or(""),
                    worker.name,
                    input,
                    mode as i32,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            let _ = mode;
            self.run_next_tick(worker, input)
        }
    }

    /// Queue a pure worker to deliver its result to `Module::job_result`
    /// before `submitted_tick + delay_ticks` (in global submission order).
    /// Synced modules allow `1..=MAX_DELAY_TICKS`; unsynced modules only allow `1`.
    /// Using this method in Wasm requires an engine with `submit-to-after-ticks`.
    pub fn run_after_ticks(&self, worker: Worker, input: &[u8], delay_ticks: u32) -> Result<JobId> {
        self.run_after_ticks_with_mode(worker, input, delay_ticks, InstanceMode::Fresh)
    }

    /// Like [`Self::run_after_ticks`], with an explicit Wasm instance mode.
    /// Using this method in Wasm requires an engine with `submit-to-after-ticks`.
    pub fn run_after_ticks_with_mode(
        &self,
        worker: Worker,
        input: &[u8],
        delay_ticks: u32,
        mode: InstanceMode,
    ) -> Result<JobId> {
        self.0.engine.check()?;
        let synced = E::MASK == crate::RulesSynced::MASK || E::MASK == crate::GaiaSynced::MASK;
        if delay_ticks == 0
            || delay_ticks > MAX_DELAY_TICKS
            || (!synced && delay_ticks != 1)
            || worker.name.is_empty()
            || worker.name.len() > 256
            || input.len() > MAX_BYTES
            || worker
                .wasm_module
                .is_some_and(|name| name.is_empty() || name.len() > 256)
        {
            return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
        }
        #[cfg(target_arch = "wasm32")]
        {
            self.0
                .engine
                .finish(spring_sdk_internal::jobs::submit_to_after_ticks(
                    worker.wasm_module.unwrap_or(""),
                    worker.name,
                    input,
                    mode as i32,
                    delay_ticks,
                ))
        }
        #[cfg(not(target_arch = "wasm32"))]
        {
            let _ = mode;
            let result =
                self.0
                    .engine
                    .owner
                    .jobs
                    .borrow_mut()
                    .submit_after(worker, input, delay_ticks);
            self.0.engine.finish(result)
        }
    }

    /// Compatibility alias for [`Self::run_next_tick`].
    #[deprecated(note = "use run_next_tick for explicit result delivery timing")]
    pub fn submit(&self, worker: Worker, input: &[u8]) -> Result<JobId> {
        self.run_next_tick(worker, input)
    }

    /// Compatibility alias for [`Self::run_this_tick`].
    #[deprecated(note = "use run_this_tick for explicit result delivery timing")]
    pub fn run_batch(&self, worker: Worker, jobs: &[BatchJob<'_>]) -> Result<Vec<OwnedJobResult>> {
        self.run_this_tick(worker, jobs)
    }
}

/// Declare worker tokens and the Wasm worker/result exports once per module.
/// Native calls the same pure functions on background threads. Implement
/// `Module::job_result` to consume results with a fresh Spring reference.
///
/// ```ignore
/// fn double(bytes: &[u8]) -> Vec<u8> { bytes.iter().map(|b| b * 2).collect() }
/// spring_sdk::export_jobs!(APP, { DOUBLE => ("double", double) });
/// // Inside a callin:
/// let id = spring.jobs().run_next_tick(DOUBLE, &[1, 2, 3])?;
/// ```
#[macro_export]
macro_rules! export_jobs {
    ($slot:ident, {$($token:ident => ($name:literal, $worker:path)),+ $(,)?}) => {
        $(pub const $token: $crate::jobs::Worker = $crate::jobs::Worker::new($name, $worker);)+
        #[cfg(target_arch="wasm32")]
        const _: () = {
            static mut INPUT: [u8; $crate::jobs::MAX_BYTES] = [0; $crate::jobs::MAX_BYTES];
            static mut OUTPUT: [u8; $crate::jobs::MAX_BYTES] = [0; $crate::jobs::MAX_BYTES];
            #[unsafe(export_name="SPRING_JOB_INPUT_BUFFER")]
            extern "C" fn input_buffer() -> i32 {
                core::ptr::addr_of_mut!(INPUT).cast::<u8>() as usize as i32
            }
            #[unsafe(export_name="SPRING_JOB_INPUT_CAPACITY")]
            extern "C" fn input_capacity() -> i32 { $crate::jobs::MAX_BYTES as i32 }
            #[unsafe(export_name="SPRING_JOB_RESULT_BUFFER")]
            extern "C" fn result_buffer() -> i32 {
                core::ptr::addr_of_mut!(OUTPUT).cast::<u8>() as usize as i32
            }
            #[unsafe(export_name="SPRING_JOB_RESULT_CAPACITY")]
            extern "C" fn result_capacity() -> i32 { $crate::jobs::MAX_BYTES as i32 }
            #[unsafe(export_name="spring:jobs/result")]
            extern "C" fn result(id: i32, status: i32, pointer: i32, len: i32) {
                assert_eq!(pointer, result_buffer());
                assert!(len >= 0 && len as usize <= $crate::jobs::MAX_BYTES);
                let bytes = unsafe { core::slice::from_raw_parts(pointer as u32 as *const u8, len as usize) };
                let value = if status == 0 { Ok(bytes) } else { Err($crate::jobs::JobError(status as u32)) };
                $crate::module::wasm_boundary($slot.with(|slot| slot.deliver_job_result($crate::jobs::JobId(id as u32), value)));
            }
            $(const _: () = {
                #[unsafe(export_name=$name)]
                extern "C" fn run(pointer: i32, len: i32) -> i64 {
                    assert_eq!(pointer, input_buffer());
                    assert!(len >= 0 && len as usize <= $crate::jobs::MAX_BYTES);
                    let input = unsafe { core::slice::from_raw_parts(pointer as u32 as *const u8, len as usize) };
                    let output = ($worker)(input);
                    if output.len() > $crate::jobs::MAX_BYTES {
                        // An out-of-bounds span reports InvalidOutput through
                        // the worker ABI, rather than faulting the owner.
                        return ((u32::MAX as u64) | ((u32::MAX as u64) << 32)) as i64;
                    }
                    let len = output.len();
                    unsafe { core::ptr::copy_nonoverlapping(output.as_ptr(), core::ptr::addr_of_mut!(OUTPUT).cast::<u8>(), len); }
                    ((result_buffer() as u32 as u64) | ((len as u64) << 32)) as i64
                }
            };)+
        };
    };
}

#[cfg(not(target_arch = "wasm32"))]
pub(crate) mod native {
    use super::*;
    use std::{
        collections::VecDeque,
        marker::PhantomData,
        ptr::NonNull,
        sync::{Arc, Condvar, Mutex},
    };

    type Outcome = core::result::Result<Vec<u8>, JobError>;
    type Delivery = (JobId, Outcome);

    fn execute(worker: Worker, input: &[u8], max_output_bytes: usize) -> Outcome {
        std::panic::catch_unwind(|| (worker.run)(input))
            .map_err(|_| JobError(2))
            .and_then(|bytes| {
                if bytes.len() <= max_output_bytes {
                    Ok(bytes)
                } else {
                    Err(JobError(4))
                }
            })
    }

    /// Where a deferred job's result arrives. Not a `std::sync::mpsc` channel: a thread that
    /// waits on one registers a thread-exit destructor, and on the engine's thread that keeps
    /// the module's library mapped after the engine unloads it.
    #[derive(Default)]
    struct Reply {
        outcome: Mutex<Option<Outcome>>,
        sent: Condvar,
    }
    impl Reply {
        fn wait(&self) -> Outcome {
            let outcome = self.outcome.lock().unwrap();
            let mut outcome = self
                .sent
                .wait_while(outcome, |outcome| outcome.is_none())
                .unwrap();
            outcome.take().unwrap()
        }
    }

    /// The worker's end: dropped without a result, it reports the job as panicked, so that the
    /// waiter never waits for good.
    struct ReplySender(Arc<Reply>);
    impl ReplySender {
        fn send(self, outcome: Outcome) {
            *self.0.outcome.lock().unwrap() = Some(outcome);
        }
    }
    impl Drop for ReplySender {
        fn drop(&mut self) {
            let mut outcome = self.0.outcome.lock().unwrap_or_else(|e| e.into_inner());
            outcome.get_or_insert(Err(JobError(2)));
            self.0.sent.notify_one();
        }
    }

    struct Deferred {
        worker: Worker,
        input: Vec<u8>,
        result: ReplySender,
    }

    struct BatchInput {
        worker: Worker,
        input: NonNull<[u8]>,
        max_output_bytes: usize,
    }
    // BatchJoin borrows the submitting slice and waits for every slot, even
    // during unwinding. Workers only read that slice and retain no references.
    unsafe impl Send for BatchInput {}

    struct BatchSlot {
        input: Option<BatchInput>,
        result: Option<Outcome>,
    }

    #[derive(Default)]
    struct Queue {
        deferred: VecDeque<Deferred>,
        batch: Vec<BatchSlot>,
        next: usize,
        running: usize,
        stopping: bool,
    }

    #[derive(Default)]
    struct Shared {
        queue: Mutex<Queue>,
        ready: Condvar,
        finished: Condvar,
    }

    enum Work {
        Deferred(Deferred),
        Batch(usize, BatchInput),
    }

    impl Shared {
        fn run(&self) {
            loop {
                let work = {
                    let mut queue = self.queue.lock().unwrap();
                    loop {
                        if let Some(work) = queue.deferred.pop_front() {
                            break Work::Deferred(work);
                        }
                        let index = queue.next;
                        if let Some(slot) = queue.batch.get_mut(index) {
                            let input = slot.input.take().unwrap();
                            queue.next += 1;
                            break Work::Batch(index, input);
                        }
                        if queue.stopping {
                            return;
                        }
                        queue = self.ready.wait(queue).unwrap();
                    }
                };
                match work {
                    Work::Deferred(work) => {
                        work.result
                            .send(execute(work.worker, &work.input, MAX_BYTES));
                    }
                    Work::Batch(index, work) => {
                        // The join guard keeps the batch's borrowed inputs alive.
                        let result = execute(
                            work.worker,
                            unsafe { work.input.as_ref() },
                            work.max_output_bytes,
                        );
                        let mut queue = self.queue.lock().unwrap();
                        queue.batch[index].result = Some(result);
                        queue.running -= 1;
                        if queue.running == 0 {
                            self.finished.notify_one();
                        }
                    }
                }
            }
        }
    }

    struct BatchJoin<'a> {
        shared: &'a Shared,
        inputs: PhantomData<&'a [BatchJob<'a>]>,
    }
    impl<'a> BatchJoin<'a> {
        fn start(shared: &'a Shared, worker: Worker, jobs: &'a [BatchJob<'a>]) -> Self {
            let mut queue = shared.queue.lock().unwrap();
            debug_assert!(queue.batch.is_empty());
            queue.batch.extend(jobs.iter().map(|job| BatchSlot {
                input: Some(BatchInput {
                    worker,
                    input: NonNull::from(job.input),
                    max_output_bytes: job.max_output_bytes,
                }),
                result: None,
            }));
            queue.next = 0;
            queue.running = jobs.len();
            shared.ready.notify_all();
            Self {
                shared,
                inputs: PhantomData,
            }
        }
        fn wait(&self) -> std::sync::MutexGuard<'_, Queue> {
            let queue = self.shared.queue.lock().unwrap();
            self.shared
                .finished
                .wait_while(queue, |queue| queue.running != 0)
                .unwrap()
        }
        /// The caller works through the batch's untaken jobs beside the pool's threads, as a
        /// Wasm group's waiter does: it would otherwise only wait for them.
        fn help(&self) {
            loop {
                let (index, work) = {
                    let mut queue = self.shared.queue.lock().unwrap();
                    let index = queue.next;
                    let Some(slot) = queue.batch.get_mut(index) else {
                        return;
                    };
                    let work = slot.input.take().unwrap();
                    queue.next += 1;
                    (index, work)
                };
                // The join guard keeps the batch's borrowed inputs alive.
                let result = execute(
                    work.worker,
                    unsafe { work.input.as_ref() },
                    work.max_output_bytes,
                );
                let mut queue = self.shared.queue.lock().unwrap();
                queue.batch[index].result = Some(result);
                queue.running -= 1;
            }
        }
        fn collect(self) -> Vec<OwnedJobResult> {
            self.help();
            self.wait()
                .batch
                .iter_mut()
                .map(|slot| slot.result.take().unwrap())
                .collect()
        }
    }
    impl Drop for BatchJoin<'_> {
        fn drop(&mut self) {
            self.wait().batch.clear();
        }
    }

    struct Pool {
        shared: Arc<Shared>,
        threads: Vec<std::thread::JoinHandle<()>>,
    }
    impl Pool {
        fn new(config: Option<(u32, crate::module::NativeJobBootstrap)>) -> Result<Self> {
            let Some((budget, bootstrap)) = config else {
                let count = std::thread::available_parallelism()
                    .map_or(1, |n| n.get())
                    .min(MAX_THREADS);
                return Self::spawn(count);
            };
            if budget == 0 {
                return Self::spawn(0);
            }

            let count = (budget as usize).min(MAX_THREADS);
            crate::module::run_bootstrap(bootstrap, || Self::spawn(count))?
        }
        fn spawn(count: usize) -> Result<Self> {
            let mut pool = Self {
                shared: Arc::new(Shared::default()),
                threads: Vec::new(),
            };
            for _ in 0..count {
                let shared = Arc::clone(&pool.shared);
                let thread = std::thread::Builder::new()
                    .name("spring-sdk-job".into())
                    .spawn(move || shared.run())
                    .map_err(|_| ApiError::new(ErrorCode::InvalidState as i32))?;
                pool.threads.push(thread);
            }
            Ok(pool)
        }
        fn run_batch(&self, worker: Worker, jobs: &[BatchJob<'_>]) -> Vec<OwnedJobResult> {
            if self.threads.is_empty() {
                jobs.iter()
                    .map(|job| execute(worker, job.input, job.max_output_bytes))
                    .collect()
            } else {
                BatchJoin::start(&self.shared, worker, jobs).collect()
            }
        }
        fn submit(&self, work: Deferred) {
            if self.threads.is_empty() {
                work.result
                    .send(execute(work.worker, &work.input, MAX_BYTES));
            } else {
                self.shared.queue.lock().unwrap().deferred.push_back(work);
                self.shared.ready.notify_one();
            }
        }
    }
    impl Drop for Pool {
        fn drop(&mut self) {
            self.shared.queue.lock().unwrap().stopping = true;
            self.shared.ready.notify_all();
            for thread in self.threads.drain(..) {
                let _ = thread.join();
            }
        }
    }

    pub(crate) struct State {
        pending: Vec<(u32, JobId, Worker, Vec<u8>)>,
        active: Vec<(u64, JobId, Arc<Reply>)>,
        pool: Option<Pool>,
        worker_config: Option<(u32, crate::module::NativeJobBootstrap)>,
        bytes: usize,
        next_id: u32,
        tick: u64,
        in_tick: bool,
        batch_jobs: usize,
        batch_bytes: usize,
        batch_output: usize,
    }
    impl Default for State {
        fn default() -> Self {
            Self {
                pending: Vec::new(),
                active: Vec::new(),
                pool: None,
                worker_config: None,
                bytes: 0,
                next_id: 1,
                tick: 0,
                in_tick: false,
                batch_jobs: 0,
                batch_bytes: 0,
                batch_output: 0,
            }
        }
    }
    pub(crate) fn is_phase<E: Environment>(phase: u8) -> bool {
        if E::MASK == crate::RulesSynced::MASK || E::MASK == crate::GaiaSynced::MASK {
            phase == 1
        } else {
            phase == 2
        }
    }
    impl State {
        pub(crate) fn configure(
            &mut self,
            budget: u32,
            bootstrap: crate::module::NativeJobBootstrap,
        ) {
            self.worker_config = Some((budget, bootstrap));
        }
        pub(crate) fn advancing(&self) -> bool {
            self.in_tick
        }
        pub(crate) fn submit(&mut self, worker: Worker, input: &[u8]) -> Result<JobId> {
            self.submit_after(worker, input, 1)
        }
        pub(crate) fn submit_after(
            &mut self,
            worker: Worker,
            input: &[u8],
            delay_ticks: u32,
        ) -> Result<JobId> {
            if delay_ticks == 0 || delay_ticks > MAX_DELAY_TICKS {
                return Err(ApiError::new(ErrorCode::InvalidArgument as i32));
            }
            if self.next_id == 0
                || self.pending.len() + self.batch_jobs >= MAX_JOBS
                || input.len() > MAX_BATCH_BYTES - self.bytes - self.batch_bytes
            {
                return Err(ApiError::new(ErrorCode::BufferOverflow as i32));
            }
            let id = JobId(self.next_id);
            self.next_id = self.next_id.wrapping_add(1);
            self.pending.push((delay_ticks, id, worker, input.to_vec()));
            self.bytes += input.len();
            Ok(id)
        }
        pub(crate) fn run_batch(
            &mut self,
            worker: Worker,
            jobs: &[BatchJob<'_>],
        ) -> Result<Vec<OwnedJobResult>> {
            spring_sdk_internal::job_batch::bounds(jobs)?;
            let input_bytes: usize = jobs.iter().map(|job| job.input.len()).sum();
            let output_bytes: usize = jobs.iter().map(|job| job.max_output_bytes).sum();
            if jobs.len() > MAX_JOBS - self.pending.len() - self.batch_jobs
                || input_bytes > MAX_BATCH_BYTES - self.bytes - self.batch_bytes
                || output_bytes > MAX_BATCH_BYTES - self.batch_output
            {
                return Err(ApiError::new(ErrorCode::BufferOverflow as i32));
            }
            if jobs.is_empty() {
                return Ok(Vec::new());
            }
            if self.pool.is_none() {
                self.pool = Some(Pool::new(self.worker_config)?);
            }
            self.batch_jobs += jobs.len();
            self.batch_bytes += input_bytes;
            self.batch_output += output_bytes;
            Ok(self.pool.as_ref().unwrap().run_batch(worker, jobs))
        }

        pub(crate) fn begin(&mut self) -> Result<Vec<Delivery>> {
            if self.in_tick {
                return Err(ApiError::new(ErrorCode::InvalidState as i32));
            }
            self.in_tick = true;
            let now = self.tick;
            let mut due = Vec::new();
            let mut later = Vec::new();
            for item in self.active.drain(..) {
                if item.0 <= now {
                    due.push(item);
                } else {
                    later.push(item);
                }
            }
            self.active = later;
            due.sort_by_key(|(_, id, _)| *id);
            Ok(due
                .into_iter()
                .map(|(_, id, reply)| (id, reply.wait()))
                .collect())
        }
        pub(crate) fn end(&mut self) -> Result<()> {
            if !self.in_tick
                || self
                    .active
                    .iter()
                    .any(|(deliver, _, _)| *deliver <= self.tick)
            {
                return Err(ApiError::new(ErrorCode::InvalidState as i32));
            }
            if !self.pending.is_empty() && self.pool.is_none() {
                self.pool = Some(Pool::new(self.worker_config)?);
            }
            let now = self.tick;
            for (delay, id, worker, input) in self.pending.drain(..) {
                let reply = Arc::new(Reply::default());
                self.pool.as_ref().unwrap().submit(Deferred {
                    worker,
                    input,
                    result: ReplySender(Arc::clone(&reply)),
                });
                self.active.push((now + delay as u64, id, reply));
            }
            self.tick += 1;
            self.bytes = 0;
            self.batch_jobs = 0;
            self.batch_bytes = 0;
            self.batch_output = 0;
            self.in_tick = false;
            Ok(())
        }
        pub(crate) fn shutdown(&mut self) {
            self.pending.clear();
            self.pool.take(); // joins every worker before module code may unload
            self.active.clear();
        }
    }
}

#[cfg(all(test, not(target_arch = "wasm32")))]
mod tests {
    use super::*;
    use crate::{
        ModuleContext, Ui,
        module::{Module, ModuleSlot},
    };
    use std::cell::RefCell;

    const DOUBLE: Worker = Worker::new("double", |bytes| bytes.iter().map(|b| b * 2).collect());

    #[test]
    fn synchronous_batches_are_ordered_owned_and_do_not_consume_deferred_results() {
        let mut queue = native::State::default();
        let deferred = queue.submit(DOUBLE, &[9]).unwrap();
        queue.begin().unwrap();
        queue.end().unwrap();
        let worker = Worker::new("skewed", |bytes| {
            if bytes == [0] {
                std::thread::sleep(std::time::Duration::from_millis(5));
            }
            bytes.to_vec()
        });
        let inputs: Vec<_> = (0..24).map(|i| vec![i]).collect();
        let jobs: Vec<_> = inputs
            .iter()
            .map(|input| BatchJob {
                input,
                max_output_bytes: 1,
            })
            .collect();
        assert_eq!(
            queue.run_batch(worker, &jobs).unwrap(),
            inputs.iter().cloned().map(Ok).collect::<Vec<_>>()
        );
        assert_eq!(queue.begin().unwrap(), [(deferred, Ok(vec![18]))]);
        queue.end().unwrap();
        assert!(queue.begin().unwrap().is_empty());
        queue.end().unwrap();
    }

    #[test]
    fn synchronous_preflight_rejects_whole_batch_and_resets_quotas_at_tick_boundary() {
        let mut queue = native::State::default();
        let job = BatchJob {
            input: &[3],
            max_output_bytes: 1,
        };
        for _ in 0..MAX_JOBS - 1 {
            queue.submit(DOUBLE, &[]).unwrap();
        }
        assert_eq!(
            queue.run_batch(DOUBLE, &[job; 2]).unwrap_err().code,
            ErrorCode::BufferOverflow as i32
        );
        assert_eq!(queue.run_batch(DOUBLE, &[job]).unwrap(), [Ok(vec![6])]);
        assert!(queue.submit(DOUBLE, &[]).is_err());
        queue.begin().unwrap();
        queue.end().unwrap();
        let large = vec![0; MAX_BYTES];
        for _ in 0..15 {
            queue.submit(DOUBLE, &large).unwrap();
        }
        let huge = BatchJob {
            input: &large,
            max_output_bytes: 0,
        };
        assert_eq!(
            queue.run_batch(DOUBLE, &[huge; 2]).unwrap_err().code,
            ErrorCode::BufferOverflow as i32
        );
        assert_eq!(
            queue.run_batch(DOUBLE, &[huge]).unwrap(),
            [Err(JobError(4))]
        );
        assert!(queue.submit(DOUBLE, &[0]).is_err());
        queue.shutdown();
        let mut queue = native::State::default();
        queue
            .run_batch(
                DOUBLE,
                &[BatchJob {
                    input: &[],
                    max_output_bytes: MAX_BYTES,
                }; 16],
            )
            .unwrap();
        assert!(queue.run_batch(DOUBLE, &[job]).is_err());
        queue.begin().unwrap();
        queue.end().unwrap();
        assert_eq!(queue.run_batch(DOUBLE, &[job]).unwrap(), [Ok(vec![6])]);
    }

    #[test]
    fn multi_frame_deferred_jobs_deliver_at_fixed_tick_in_id_order() {
        let mut queue = native::State::default();
        assert!(queue.submit_after(DOUBLE, &[1], 0).is_err());
        assert!(
            queue
                .submit_after(DOUBLE, &[1], MAX_DELAY_TICKS + 1)
                .is_err()
        );

        queue.begin().unwrap();
        let id5 = queue.submit_after(DOUBLE, &[5], 5).unwrap();
        let id1 = queue.submit_after(DOUBLE, &[1], 1).unwrap();
        let id3 = queue.submit_after(DOUBLE, &[3], 3).unwrap();
        queue.end().unwrap();

        assert_eq!(queue.begin().unwrap(), [(id1, Ok(vec![2]))]);
        let id1_to_3 = queue.submit_after(DOUBLE, &[4], 2).unwrap();
        queue.end().unwrap();

        assert!(queue.begin().unwrap().is_empty());
        queue.end().unwrap();

        assert_eq!(
            queue.begin().unwrap(),
            [(id3, Ok(vec![6])), (id1_to_3, Ok(vec![8]))]
        );
        queue.end().unwrap();

        assert!(queue.begin().unwrap().is_empty());
        queue.end().unwrap();

        assert_eq!(queue.begin().unwrap(), [(id5, Ok(vec![10]))]);
        queue.end().unwrap();
    }

    #[test]
    fn synchronous_failures_keep_slots_and_live_module_callbacks_are_not_reentered() {
        let mut queue = native::State::default();
        let jobs = [
            BatchJob {
                input: &[0],
                max_output_bytes: 1,
            },
            BatchJob {
                input: &[1],
                max_output_bytes: 1,
            },
            BatchJob {
                input: &[2],
                max_output_bytes: 1,
            },
        ];
        let mixed = Worker::new("mixed", |bytes| match bytes[0] {
            0 => panic!("test worker trap"),
            1 => vec![1, 2],
            _ => vec![2],
        });
        assert_eq!(
            queue.run_batch(mixed, &jobs).unwrap(),
            [Err(JobError(2)), Err(JobError(4)), Ok(vec![2])]
        );
        struct App;
        impl Module<Ui> for App {
            fn initialize(spring: &mut Spring<'_, Ui>) -> Result<Self> {
                spring.jobs().run_next_tick(DOUBLE, &[5])?;
                Ok(Self)
            }
            fn job_result(&self, _: &mut Spring<'_, Ui>, _: JobId, _: JobResult<'_>) -> Result<()> {
                panic!("synchronous run must not deliver deferred callbacks");
            }
        }
        let interface = crate::__sys::NativeInterface::default();
        let slot = ModuleSlot::<Ui, App>::new();
        unsafe { slot.initialize_native(&interface) }.unwrap();
        slot.invoke_tick_for_environment::<127, 2, _>(|app, spring| {
            let one = [BatchJob {
                input: &[4],
                max_output_bytes: 1,
            }];
            assert_eq!(spring.jobs().run_this_tick(DOUBLE, &one)?, [Ok(vec![8])]);
            // The same active application and scope remain usable after join.
            slot.invoke_tick_for_environment::<127, 2, _>(|nested, spring| {
                assert!(core::ptr::eq(app, nested));
                assert_eq!(spring.jobs().run_this_tick(DOUBLE, &one)?, [Ok(vec![8])]);
                Ok(())
            })?;
            // Borrow conflicts produce an API error instead of panicking.
            let borrowed = spring.engine.owner.jobs.borrow_mut();
            assert_eq!(
                spring.jobs().run_this_tick(DOUBLE, &one).unwrap_err().code,
                ErrorCode::InvalidState as i32
            );
            drop(borrowed);
            Ok(())
        })
        .unwrap();
        slot.shutdown().unwrap();
    }

    #[test]
    fn results_are_ordered_and_new_batches_do_not_overlap_delivery() {
        let mut queue = native::State::default();
        let ids: Vec<_> = (0..64)
            .map(|i| queue.submit(DOUBLE, &[i]).unwrap())
            .collect();
        assert!(queue.begin().unwrap().is_empty());
        assert!(
            queue.begin().is_err(),
            "nested Update must not advance twice"
        );
        queue.end().unwrap();
        let results = queue.begin().unwrap();
        assert_eq!(results.len(), ids.len());
        for (i, (id, result)) in results.into_iter().enumerate() {
            assert_eq!(id, ids[i]);
            assert_eq!(result.unwrap(), [i as u8 * 2]);
        }
        queue.submit(DOUBLE, &[7]).unwrap();
        queue.end().unwrap();
        assert_eq!(queue.begin().unwrap()[0].1, Ok(vec![14]));
        queue.end().unwrap();
    }

    #[test]
    fn job_count_and_input_limits_reset_only_after_sealing() {
        let mut queue = native::State::default();
        for _ in 0..MAX_JOBS {
            queue.submit(DOUBLE, &[]).unwrap();
        }
        assert_eq!(
            queue.submit(DOUBLE, &[]).unwrap_err().code,
            ErrorCode::BufferOverflow as i32
        );
        queue.begin().unwrap();
        queue.end().unwrap();
        let input = vec![0; MAX_BYTES];
        for _ in 0..16 {
            queue.submit(DOUBLE, &input).unwrap();
        }
        assert_eq!(
            queue.submit(DOUBLE, &[0]).unwrap_err().code,
            ErrorCode::BufferOverflow as i32
        );
        queue.shutdown();
    }

    #[test]
    fn worker_failure_does_not_fault_other_jobs_or_the_pool() {
        let mut queue = native::State::default();
        queue
            .submit(Worker::new("panic", |_| panic!("job test panic")), &[])
            .unwrap();
        queue
            .submit(Worker::new("oversized", |_| vec![0; MAX_BYTES + 1]), &[])
            .unwrap();
        queue.submit(DOUBLE, &[5]).unwrap();
        queue.begin().unwrap();
        queue.end().unwrap();
        let results = queue.begin().unwrap();
        assert_eq!(
            results.iter().map(|(_, r)| r.clone()).collect::<Vec<_>>(),
            [Err(JobError(2)), Err(JobError(4)), Ok(vec![10])]
        );
        queue.end().unwrap();
    }

    #[test]
    fn shutdown_joins_running_workers_before_returning() {
        use std::sync::atomic::{AtomicBool, Ordering};
        static FINISHED: AtomicBool = AtomicBool::new(false);
        let mut queue = native::State::default();
        queue
            .submit(
                Worker::new("finish", |_| {
                    std::thread::sleep(std::time::Duration::from_millis(10));
                    FINISHED.store(true, Ordering::SeqCst);
                    vec![]
                }),
                &[],
            )
            .unwrap();
        queue.begin().unwrap();
        queue.end().unwrap();
        queue.shutdown();
        assert!(FINISHED.load(Ordering::SeqCst));
    }

    #[test]
    fn callbacks_have_a_fresh_scope_and_can_submit_the_next_batch() {
        struct App {
            values: RefCell<Vec<Vec<u8>>>,
        }
        impl Module<Ui> for App {
            fn initialize(spring: &mut Spring<'_, Ui>) -> Result<Self> {
                spring.jobs().run_next_tick(DOUBLE, &[3])?;
                Ok(Self {
                    values: RefCell::new(Vec::new()),
                })
            }
            fn job_result(
                &self,
                spring: &mut Spring<'_, Ui>,
                _: JobId,
                result: core::result::Result<&[u8], JobError>,
            ) -> Result<()> {
                self.values.borrow_mut().push(result.unwrap().to_vec());
                if self.values.borrow().len() == 1 {
                    spring
                        .module_ref()
                        .with_spring(|spring| spring.jobs().run_next_tick(DOUBLE, &[4]))?;
                }
                Ok(())
            }
        }
        let interface = crate::__sys::NativeInterface::default();
        let slot = ModuleSlot::<Ui, App>::new();
        unsafe { slot.initialize_native(&interface) }.unwrap();
        // Ui ignores GameFrame. Its first Update seals initialization work.
        slot.invoke_tick_for_environment::<127, 1, _>(|app, _| {
            assert!(app.values.borrow().is_empty());
            Ok(())
        })
        .unwrap();
        slot.invoke_tick_for_environment::<127, 2, _>(|app, _| {
            assert!(app.values.borrow().is_empty());
            // Same-thread Update reentry runs immediately, without advancing
            // the job batch or sealing it before the outer Update returns.
            slot.invoke_tick_for_environment::<127, 2, _>(|nested, _| {
                assert!(core::ptr::eq(app, nested));
                assert!(nested.values.borrow().is_empty());
                Ok(())
            })?;
            Ok(())
        })
        .unwrap();
        slot.invoke_tick_for_environment::<127, 2, _>(|app, _| {
            assert_eq!(*app.values.borrow(), [vec![6]]);
            Ok(())
        })
        .unwrap();
        slot.invoke_tick_for_environment::<127, 2, _>(|app, _| {
            assert_eq!(*app.values.borrow(), [vec![6], vec![8]]);
            Ok(())
        })
        .unwrap();
        slot.shutdown().unwrap();
        // Public submission validates oversize input before touching a worker.
        let context = unsafe { ModuleContext::<Ui>::from_native(&interface) }.unwrap();
        assert_eq!(
            context
                .with_spring(|spring| spring.jobs().run_next_tick(DOUBLE, &vec![0; MAX_BYTES + 1]))
                .unwrap()
                .unwrap_err()
                .code,
            ErrorCode::InvalidArgument as i32
        );
    }
}
