// QSort by-reference comparator, matching the signed first 64-bit C key.
// By-value QSortI64 is intentionally not conflated with this ABI.
I64 SortCount;
I64 BenchCompare(U8 *l,U8 *r) {
  I64 *ll=l,*rr=r;
  return (*ll>*rr)-(*ll<*rr);
}
I64 BenchCompareCount(U8 *l,U8 *r) {
  SortCount++;
  return BenchCompare(l,r);
}

U0 HolySortBench()
{
  I64 sizes[5],widths[3];
  I64 i,j,d,k,p,n,w,dlen,batch,sz,t0,elapsed;
  U8 *src,*path,*a;
  sizes[0]=16; sizes[1]=64; sizes[2]=1024; sizes[3]=16384; sizes[4]=262144;
  widths[0]=8; widths[1]=16; widths[2]=64;
  "n,width,dist,trial,batch,ns,comparisons\n";
  for (i=0;i<5;i++)
    for (j=0;j<3;j++)
      for (d=0;d<8;d++) {
        n=sizes[i]; w=widths[j]; sz=n*w;
        batch=MinI64(256,MaxI64(1,262144/sz));
        path=MStrPrint("/inputs/%d-%d-%d.bin",n,w,d);
        src=FileRead(path,&dlen);
        Free(path);
        a=MAlloc(sz*batch);
        if (!src || dlen!=2*sz || !a) {
          "FAIL allocation/input %d %d %d\n",n,w,d;
          ExitAiwnios(1);
        }
        for (k=0;k<8;k++) {
          for (p=0;p<batch;p++) MemCpy(a+p*sz,src,sz);
          t0=__GetTicksHP;
          for (p=0;p<batch;p++) QSort(a+p*sz,n,w,&BenchCompare);
          elapsed=__GetTicksHP-t0;
          for (p=0;p<batch;p++)
            if (MemCmp(a+p*sz,src+sz,sz)) {
              "FAIL sortie %d %d %d %d %d\n",n,w,d,k,p;
              ExitAiwnios(1);
            }
          "%d,%d,%d,%d,%d,%d,0\n",n,w,d,k,batch,elapsed*1000;
        }
        SortCount=0;
        MemCpy(a,src,sz);
        QSort(a,n,w,&BenchCompareCount);
        if (MemCmp(a,src+sz,sz)) {
          "FAIL counted sortie %d %d %d\n",n,w,d;
          ExitAiwnios(1);
        }
        "%d,%d,%d,8,1,0,%d\n",n,w,d,SortCount;
        Free(a); Free(src);
      }
}
HolySortBench;
ExitAiwnios;
