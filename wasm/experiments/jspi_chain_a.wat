;; Chain head module: calls into module B through a JS import that may suspend.
;; Proof of a real per-task wasm stack: the local set before the call and the
;; memory marker written before it must both survive the suspension below it.
(module
  (import "env" "callB" (func $callB (param i64) (result i64)))
  (memory (export "mem") 1)
  (global $entered (export "entered") (mut i64) (i64.const 0))
  (global $resumed (export "resumed") (mut i64) (i64.const 0))
  (func (export "run") (param i64) (result i64)
    (local $keep i64)
    (global.set $entered (i64.add (global.get $entered) (i64.const 1)))
    (local.set $keep (i64.mul (local.get 0) (i64.const 10)))
    (i64.store (i32.const 0) (i64.const 4321))
    (local.set $keep
      (i64.add (local.get $keep) (call $callB (i64.const 3))))
    (global.set $resumed (i64.add (global.get $resumed) (i64.const 1)))
    (i64.add (i64.add (local.get $keep) (i64.load (i32.const 0)))
             (i64.const 0))
  )
)
