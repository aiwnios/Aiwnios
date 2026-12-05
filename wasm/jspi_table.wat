;; Two instances sharing one table: the head calls the tail DIRECTLY through
;; call_indirect (no JS frame in between) and the tail suspends via JSPI.
;; This is the shape aiwnios needs when the main module late-links generated
;; code into its own indirect function table.
(module
  (import "env" "suspend" (func $suspend (param i64) (result i64)))
  (import "env" "tbl" (table $t 4 funcref))
  (type $sig (func (param i64) (result i64)))
  (global $entered (export "entered") (mut i64) (i64.const 0))
  (global $resumed (export "resumed") (mut i64) (i64.const 0))
  (func (export "head") (param i64) (result i64)
    (local $keep i64)
    (global.set $entered (i64.add (global.get $entered) (i64.const 1)))
    (local.set $keep (i64.mul (local.get 0) (i64.const 10)))
    (local.set $keep
      (i64.add (local.get $keep)
               (call_indirect $t (type $sig) (i64.const 3) (i32.const 1))))
    (global.set $resumed (i64.add (global.get $resumed) (i64.const 1)))
    (local.get $keep))
)
