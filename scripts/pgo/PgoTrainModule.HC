#include "Src/KernelA.HH"

// Exercise the same self-hosted AOT compile/load path as a guest module.
public I64 PgoTrainSum(I64 n)
{
  I64 i, sum = 0;
  for (i = 0; i < n; i++)
    sum += i;
  return sum;
}
