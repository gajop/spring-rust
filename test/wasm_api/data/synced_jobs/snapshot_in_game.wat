;; This file is part of the Spring engine (GPL v2 or later), see LICENSE.html
(module
  (import "spring:jobs" "run-batch-to-with-snapshot"
    (func $batch (param i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32) (result i64)))
  (import "spring:jobs" "run-batch-to"
    (func $plain_batch (param i32 i32 i32 i32 i32 i32 i32 i32) (result i64)))
  (import "spring:jobs" "run-batch-to-buffer"
    (func $plain_buffer (param i32 i32 i32 i32 i32 i32 i32 i32 i32) (result i64)))
  (import "spring:jobs" "run-batch-to-buffer-with-snapshot"
    (func $snapshot_buffer (param i32 i32 i32 i32 i32 i32 i32 i32 i32 i32 i32) (result i64)))
  (import "spring:job-snapshot" "array-i32" (func $array (param i32) (result i32)))
  (import "spring:job-snapshot" "size" (func $size (result i32)))
  (import "spring:messages" "echo" (func $echo (param i32 i32 i32 i32) (result i64)))
  (memory (export "memory") 1 1)
  (data (i32.const 256) "work")
  (data (i32.const 264) "plain")
  (data (i32.const 320) "WASM_SNAPSHOT_IMPORT_PASSED")
  (data (i32.const 2048)
    "\01\00\00\00\04\00\00\00"
    "\04\00\00\00\04\00\00\00\00\00\00\00"
    "\04\00\00\00\04\00\00\00\04\00\00\00"
    "\04\00\00\00\04\00\00\00\00\00\00\00"
    "\04\00\00\00\04\00\00\00\04\00\00\00")
  (data (i32.const 2112)
    "\01\00\00\00\04\00\00\00"
    "\04\00\00\00\08\00\00\00\00\00\00\00"
    "\04\00\00\00\04\00\00\00\04\00\00\00"
    "\04\00\00\00\02\00\00\00\00\00\00\00"
    "\04\00\00\00\08\00\00\00\04\00\00\00")
  (func (export "SPRING_ENV_MASK") (result i32) i32.const 1)
  (func (export "SPRING_JOB_INPUT_BUFFER") (result i32) i32.const 1024)
  (func (export "SPRING_JOB_INPUT_CAPACITY") (result i32) i32.const 16)
  (func $assert (param $ok i32) local.get $ok i32.eqz if unreachable end)
  (func (export "work") (param $job i32) (param i32) (result i64)
    (local $offset i32)
    local.get $job i32.load local.tee $offset i64.extend_i32_u i64.const 4 i64.add
    call $size i64.extend_i32_u i64.gt_u if unreachable end
    i32.const 32
    local.get $offset call $array
    i32.const 0 call $array
    i32.add i32.store
    i64.const 17179869216)
  (func (export "plain") (param $job i32) (param i32) (result i64)
    i32.const 32
    local.get $job i32.load i32.const 77 i32.add i32.store
    i64.const 17179869216)
  ;; Point the output at the original snapshot. Results are written after
  ;; the workers join and never back into their snapshot.
  (func $run (param $size i32) (result i64)
    i32.const 0 i32.const 0 i32.const 256 i32.const 4
    i32.const 2048 i32.const 56 i32.const 3072 i32.const 56
    i32.const 2 i32.const 3072 local.get $size call $batch)
  (func $run_buffer (param $capacity i32) (result i64)
    i32.const 0 i32.const 0 i32.const 256 i32.const 4
    i32.const 2112 i32.const 56 i32.const 3072 local.get $capacity
    i32.const 2 i32.const 3112 i32.const 8 call $snapshot_buffer)
  (func (export "spring:callin/game-frame") (param $frame i32)
    local.get $frame i32.eqz if
      i32.const 3072 i32.const 10 i32.store
      i32.const 3076 i32.const 20 i32.store
      i32.const 8 call $run i64.const 56 i64.eq call $assert
      i32.const 3088 i32.load i32.const 20 i32.eq call $assert
      i32.const 3100 i32.load i32.const 30 i32.eq call $assert
      i32.const 3112 i32.load i32.const 20 i32.eq call $assert
      i32.const 3124 i32.load i32.const 30 i32.eq call $assert
    end
    local.get $frame i32.const 1 i32.eq if
      ;; Reuse the instances with a shorter snapshot. Reads of its old tail trap.
      i32.const 3072 i32.const 101 i32.store
      i32.const 4 call $run i64.const 48 i64.eq call $assert
      i32.const 3088 i32.load i32.const 202 i32.eq call $assert
      i32.const 3092 i32.load i32.const 2 i32.eq call $assert
      i32.const 3108 i32.load i32.const 202 i32.eq call $assert
      i32.const 3112 i32.load i32.const 2 i32.eq call $assert
      ;; Ordinary exports in the same module still take private inputs.
      i32.const 0 i32.const 0 i32.const 264 i32.const 5
      i32.const 2048 i32.const 56 i32.const 3072 i32.const 56 call $plain_batch
      i64.const 56 i64.eq call $assert
      i32.const 3088 i32.load i32.const 77 i32.eq call $assert
      i32.const 3100 i32.load i32.const 81 i32.eq call $assert
    end
    local.get $frame i32.const 2 i32.eq if
      ;; The first job's destination aliases the caller's snapshot bytes.
      ;; Other jobs still see the original publication.
      i32.const 3072 i32.const 238 i32.const 62 memory.fill
      i32.const 3112 i32.const 10 i32.store
      i32.const 3116 i32.const 20 i32.store
      i32.const 61 call $run_buffer i64.const 38654705726 i64.eq call $assert
      i32.const 3112 i32.load i32.const 10 i32.eq call $assert
      i32.const 62 call $run_buffer i64.const 62 i64.eq call $assert
      i32.const 3072 i32.load i32.const 2 i32.eq call $assert
      i32.const 3076 i32.load i32.const 4 i32.eq call $assert
      i32.const 3084 i32.load i32.const 4 i32.eq call $assert
      i32.const 3096 i32.load i32.const 4 i32.eq call $assert
      i32.const 3100 i32.load i32.eqz call $assert
      i32.const 3112 i32.load i32.const 20 i32.eq call $assert
      i32.const 3116 i32.load i32.const 20 i32.eq call $assert
      i32.const 3120 i32.load i32.const 30 i32.eq call $assert
      i32.const 3124 i32.load16_u i32.const 61166 i32.eq call $assert
      i32.const 3126 i32.load i32.const 30 i32.eq call $assert
      ;; Ordinary buffered batches can alias the input descriptor as well.
      i32.const 0 i32.const 0 i32.const 264 i32.const 5
      i32.const 2112 i32.const 56 i32.const 2112 i32.const 62 i32.const 2 call $plain_buffer
      i64.const 62 i64.eq call $assert
      i32.const 2112 i32.load i32.const 2 i32.eq call $assert
      i32.const 2152 i32.load i32.const 77 i32.eq call $assert
      i32.const 2160 i32.load i32.const 81 i32.eq call $assert
      i32.const 2166 i32.load i32.const 81 i32.eq call $assert
      i32.const 320 i32.const 27 i32.const 0 i32.const 0 call $echo
      i64.const 32 i64.shr_u i64.eqz call $assert
    end))
