;; Cost probe for the three ways a generated function can reach another one.
(module
  (import "env" "tbl" (table $tbl 4 funcref))
  (import "env" "plain" (func $plain (param i64) (result i64)))
  (import "env" "susp" (func $susp (param i64) (result i64)))
  (type $u (func (param i64) (result i64)))

  (func (export "direct") (param $n i64) (result i64)
    (local $i i64) (local $acc i64)
    (block $done (loop $again
      (br_if $done (i64.ge_u (local.get $i) (local.get $n)))
      (local.set $acc (i64.add (local.get $acc)
        (call_indirect $tbl (type $u) (local.get $i) (i32.const 1))))
      (local.set $i (i64.add (local.get $i) (i64.const 1)))
      (br $again)))
    (local.get $acc))

  (func (export "viaPlain") (param $n i64) (result i64)
    (local $i i64) (local $acc i64)
    (block $done (loop $again
      (br_if $done (i64.ge_u (local.get $i) (local.get $n)))
      (local.set $acc (i64.add (local.get $acc) (call $plain (local.get $i))))
      (local.set $i (i64.add (local.get $i) (i64.const 1)))
      (br $again)))
    (local.get $acc))

  (func (export "viaSusp") (param $n i64) (result i64)
    (local $i i64) (local $acc i64)
    (block $done (loop $again
      (br_if $done (i64.ge_u (local.get $i) (local.get $n)))
      (local.set $acc (i64.add (local.get $acc) (call $susp (local.get $i))))
      (local.set $i (i64.add (local.get $i) (i64.const 1)))
      (br $again)))
    (local.get $acc))
)
