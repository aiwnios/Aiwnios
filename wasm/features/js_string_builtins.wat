(module (import "wasm:js-string" "concat" (func $c (param externref externref) (result externref))) (func (export "f") (param externref externref) (result externref) local.get 0 local.get 1 call $c))
