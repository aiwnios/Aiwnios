// Focused regression: explicit `reg R10` / `reg R11` locals and parameters
// must live in the physical GPRs, including inline-asm writes.
I64 ri, rj, gout, g2, pout, qout;

U0 assign_test() {
  I64 reg R10 i;
  I64 reg R11 j;
  i = 11; j = 22;
  i = j;
  ri = i; rj = j;
}

U0 asm_test() {
  I64 reg R10 i = 1;
  I64 reg R11 j = 2;
  asm { MOV R10,77; MOV R11,88 };
  gout = i; g2 = j;
}

I64 reg_param(I64 reg R10 a, I64 reg R11 b) {
  I64 reg R10 x = a;
  I64 reg R11 y = b;
  return x + y;
}

assign_test;
asm_test;
pout = reg_param(100, 23);
qout = reg_param(7, 8);
"assign=%d,%d asm=%d,%d param=%d,%d\n", ri, rj, gout, g2, pout, qout;
