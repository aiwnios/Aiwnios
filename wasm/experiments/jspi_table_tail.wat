;; memory64 tail module: installs itself in the shared table and suspends.
(module
  (import "env" "suspend" (func $suspend (param i64) (result i64)))
  (import "env" "tbl" (table $t 4 funcref))
  (memory i64 1)
  (global $bEntered (export "bEntered") (mut i64) (i64.const 0))
  (func $tail (param i64) (result i64)
    (global.set $bEntered (i64.add (global.get $bEntered) (i64.const 1)))
    (i64.add (local.get 0) (call $suspend (i64.const 7))))
  (elem (table $t) (i32.const 1) func $tail)
)
