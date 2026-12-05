I64 WasmAdd(I64 a, I64 b) { return a + b; }
U0 Main() { "sum=%d\n",WasmAdd(2,3); }
Main;
