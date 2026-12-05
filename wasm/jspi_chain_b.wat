;; Tail module: suspends mid-execution through a JSPI suspending import.
(module
  (import "env" "suspend" (func $suspend (param i64) (result i64)))
  (global $bEntered (export "bEntered") (mut i64) (i64.const 0))
  (func (export "run") (param i64) (result i64)
    (global.set $bEntered (i64.add (global.get $bEntered) (i64.const 1)))
    (i64.add (local.get 0) (call $suspend (i64.const 7)))
  )
)
