;; memory64 head module: calls the tail DIRECTLY through a shared indirect
;; function table (no JS frame between them), then finishes after the tail
;; suspends and resumes.  Late-linked aiwnios code has exactly this shape.
(module
  (import "env" "suspend" (func $suspend (param i64) (result i64)))
  (import "env" "tbl" (table $t 4 funcref))
  (type $sig (func (param i64) (result i64)))
  (memory (export "mem") i64 1)
  (global $entered (export "entered") (mut i64) (i64.const 0))
  (global $resumed (export "resumed") (mut i64) (i64.const 0))
  (func (export "head") (param i64) (result i64)
    (local $keep i64)
    (global.set $entered (i64.add (global.get $entered) (i64.const 1)))
    (local.set $keep (i64.mul (local.get 0) (i64.const 10)))
    (i64.store (i64.const 0) (i64.const 4321))
    (local.set $keep
      (i64.add (local.get $keep)
               (call_indirect $t (type $sig) (i64.const 3) (i32.const 1))))
    (global.set $resumed (i64.add (global.get $resumed) (i64.const 1)))
    (i64.add (local.get $keep) (i64.load (i64.const 0))))
)
