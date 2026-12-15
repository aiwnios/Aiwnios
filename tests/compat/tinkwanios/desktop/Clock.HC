// Adapted from Tinkwanios Kernel/KMisc.HC at
// bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1; see ../LICENSE.
public I64 GetTSC()
{//Hosted high-precision clock, in microseconds rather than CPU cycles.
  return __GetTicksHP;
}
