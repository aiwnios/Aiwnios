// Tinkwanios Kernel/KMisc.HC at bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1.
// The Tinkerer; license in ../LICENSE. Public so Adam's child tasks can call it.

public U0 CPURep(Bool full=FALSE)
{//Report number of cores and the tick frequency.
  no_warn full;
  "%03X Cores %6h?nHz\n",mp_cnt,ToF64(cnts.time_stamp_freq);
}
