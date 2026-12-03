(module
  (memory (export "memory") 1 1)
  (global $next_frame (mut i32) (i32.const 0))
  (global $state (mut i32) (i32.const 0))
  (global $stopped (mut i32) (i32.const 0))

  (func (export "run_frame") (param $frame i32) (param $count i32) (param $stop i32) (result i64)
    (local $index i32)
    (if (i32.or (global.get $stopped) (i32.ne (local.get $frame) (global.get $next_frame)))
      (then unreachable))
    (if (i32.gt_u (local.get $count) (i32.const 16384)) (then unreachable))

    (block $done
      (loop $messages
        (br_if $done (i32.eq (local.get $index) (local.get $count)))
        (global.set $state
          (i32.add
            (i32.mul (global.get $state) (i32.const 33))
            (i32.load (i32.shl (local.get $index) (i32.const 2)))))
        (local.set $index (i32.add (local.get $index) (i32.const 1)))
        (br $messages)))

    (global.set $next_frame (i32.add (local.get $frame) (i32.const 1)))
    (global.set $stopped (local.get $stop))
    (i64.or
      (i64.shl (i64.extend_i32_u (local.get $index)) (i64.const 32))
      (i64.extend_i32_u (global.get $state)))))
