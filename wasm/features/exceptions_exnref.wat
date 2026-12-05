(module
  (tag $t (param i64 i64))
  (func (export "f") (result i64)
    (local $e exnref)
    block $handler (result i64 i64 exnref)
      try_table (catch_ref $t $handler)
        i64.const 0x1234
        i64.const 7
        throw $t
      end
      unreachable
    end
    local.set $e
    i64.add
  )
)
