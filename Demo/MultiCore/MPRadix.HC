/*
On an 8-core machine, this takes the top 3-bits
of random numbers and distributes them to the 8 cores
for sorting.  Then, it merge sorts them.
*/

#define NUM	1000000

I64 my_mp_cnt=1<<Bsr(mp_cnt);//Power of 2

I32 *arg1,*arg2;
I32 *b[my_mp_cnt],bn[my_mp_cnt];
I64 mp_not_done_flags;

I64 Compare(I32 *e1,I32 *e2)
{
  return *e1-*e2;
}

I32 Med3I32(I32 a,I32 b,I32 c)
{
  I32 t;
  if (a>b) { t=a; a=b; b=t; }
  if (b>c) { b=c; if (a>b) b=a; }
  return b;
}

U0 QSortU32(I32 *base,I64 num)
{//Iterative in-place Introsort + 3-way Dutch-flag peel + heapsort fallback.
//O(n) on sorted/reverse/equal, O(n log n) worst-case, O(1) stack & zero alloc.
  I64 s_lo[64],s_hi[64],s_bad[64];
  I64 sp,lo,hi,n,bad,limit,i,j,k,step,lt,gt,left_n,right_n,nbad;
  I32 piv,v,a0,a1,a2,t,*a;
  if (num<=1) return;
  if (num<=24) {
    if (base[1]<base[0]) {
      i=2;
      while (i<num && base[i]<base[i-1]) i++;
      lo=0; hi=i-1;
      while (lo<hi) { t=base[lo]; base[lo]=base[hi]; base[hi]=t; lo++; hi--; }
      if (i>=num) return;
    } else
      i=1;
    for (;i<num;i++) {
      v=base[i];
      if (v<base[i-1]) {
	j=i;
	do {
	  base[j]=base[j-1];
	  j--;
	} while (j>0 && v<base[j-1]);
	base[j]=v;
      }
    }
    return;
  }
  if (base[1]<base[0]) {
    i=2;
    while (i<num && base[i]<=base[i-1]) i++;
    if (i>=num) {
      lo=0; hi=num-1;
      while (lo<hi) { t=base[lo]; base[lo]=base[hi]; base[hi]=t; lo++; hi--; }
      return;
    }
  } else {
    i=2;
    while (i<num && base[i]>=base[i-1]) i++;
    if (i>=num) return;
  }

  limit=2;
  for (k=num;k>1;k>>=1) limit+=2;

  s_lo[0]=0; s_hi[0]=num; s_bad[0]=0; sp=1;
  while (sp>0) {
    sp--;
    lo=s_lo[sp]; hi=s_hi[sp]; bad=s_bad[sp];
    n=hi-lo;
    if (n<=24) {
      for (i=lo+1;i<hi;i++) {
	v=base[i];
	if (v<base[i-1]) {
	  j=i;
	  do {
	    base[j]=base[j-1];
	    j--;
	  } while (j>lo && v<base[j-1]);
	  base[j]=v;
	}
      }
    } else if (bad>=limit || sp>=60) {
      a=base+lo;
      for (i=(n>>1)-1;i>=0;i--) {
	k=i; v=a[k];
	while (TRUE) {
	  j=(k<<1)+1;
	  if (j>=n) break;
	  if (j+1<n && a[j]<a[j+1]) j++;
	  if (v>=a[j]) break;
	  a[k]=a[j]; k=j;
	}
	a[k]=v;
      }
      for (i=n-1;i>0;i--) {
	v=a[i]; a[i]=a[0]; k=0;
	while (TRUE) {
	  j=(k<<1)+1;
	  if (j>=i) break;
	  if (j+1<i && a[j]<a[j+1]) j++;
	  if (v>=a[j]) break;
	  a[k]=a[j]; k=j;
	}
	a[k]=v;
      }
    } else {
      if (n>=128) {
	step=(n-1)>>3;
	a0=Med3I32(base[lo],base[lo+step],base[lo+(step<<1)]);
	a1=Med3I32(base[lo+step*3],base[lo+(step<<2)],base[lo+step*5]);
	a2=Med3I32(base[lo+step*6],base[lo+step*7],base[hi-1]);
	piv=Med3I32(a0,a1,a2);
      } else
	piv=Med3I32(base[lo],base[lo+(n>>1)],base[hi-1]);

      i=lo-1; j=hi;
      while (TRUE) {
	do i++; while (base[i]<piv);
	do j--; while (base[j]>piv);
	if (i>=j) break;
	t=base[i]; base[i]=base[j]; base[j]=t;
      }
      left_n=j-lo+1;
      right_n=hi-(j+1);
      if (left_n<(n>>3) || right_n<(n>>3)) {
	lt=lo; i=lo; gt=hi-1;
	while (i<=gt) {
	  v=base[i];
	  if (v<piv) { base[i]=base[lt]; base[lt]=v; lt++; i++; }
	  else if (v>piv) { base[i]=base[gt]; base[gt]=v; gt--; }
	  else i++;
	}
	left_n=lt-lo;
	right_n=hi-(gt+1);
	nbad=bad;
	if ((gt-lt+1)<=(n>>2)) nbad=bad+1;
	if (left_n>=right_n) {
	  if (left_n>1) { s_lo[sp]=lo; s_hi[sp]=lt; s_bad[sp]=nbad; sp++; }
	  if (right_n>1) { s_lo[sp]=gt+1; s_hi[sp]=hi; s_bad[sp]=nbad; sp++; }
	} else {
	  if (right_n>1) { s_lo[sp]=gt+1; s_hi[sp]=hi; s_bad[sp]=nbad; sp++; }
	  if (left_n>1) { s_lo[sp]=lo; s_hi[sp]=lt; s_bad[sp]=nbad; sp++; }
	}
      } else {
	if (left_n>=right_n) {
	  if (left_n>1) { s_lo[sp]=lo; s_hi[sp]=j+1; s_bad[sp]=bad; sp++; }
	  if (right_n>1) { s_lo[sp]=j+1; s_hi[sp]=hi; s_bad[sp]=bad; sp++; }
	} else {
	  if (right_n>1) { s_lo[sp]=j+1; s_hi[sp]=hi; s_bad[sp]=bad; sp++; }
	  if (left_n>1) { s_lo[sp]=lo; s_hi[sp]=j+1; s_bad[sp]=bad; sp++; }
	}
      }
    }
  }
}

U0 MPSort(I64 dummy=0)
{
  no_warn dummy;
  QSortU32(b[Gs->num],bn[Gs->num]);
  LBtr(&mp_not_done_flags,Gs->num);
}

U0 MPRadixSortDemo(I64 dummy=0)
{
  no_warn dummy;
  I64 i,j,k1,k2;
  F64 t0;
  arg1=MAlloc(NUM*sizeof(I32));
  for (i=0;i<NUM;i++)
    arg1[i]=RandI32;

  arg2=MAlloc(NUM*sizeof(I32));

  "$$GREEN$$QSort$$FG$$\n";
  t0=tS;
  MemCpy(arg2,arg1,sizeof(I32)*NUM);
  QSort(arg2,NUM,sizeof(I32),&Compare);
  "Time:%9.6f\n",tS-t0;
  D(arg2+NUM/4);

  "$$GREEN$$QSortU32$$FG$$\n";
  t0=tS;
  MemCpy(arg2,arg1,sizeof(I32)*NUM);
  QSortU32(arg2,NUM);
  "Time:%9.6f\n",tS-t0;
  D(arg2+NUM/4);

  for (i=0;i<my_mp_cnt;i++) {
//$WW,0$We must do full size, just in case.
    //There will be uneven split between cores
    //depending on the distribution of rand numbers.
    b[i]=MAlloc(NUM*sizeof(I32));
    bn[i]=0;
  }

  if (my_mp_cnt<2) throw('MultCore');

  "$$GREEN$$MP Radix QSortU32$$FG$$\n";
  t0=tS;
  k1=32-Bsr(my_mp_cnt);
  k2=my_mp_cnt/2;
  for (i=0;i<NUM;i++) {
    j=arg1[i]>>k1+k2; //This is a preliminary radix sort.
    b[j][bn[j]++]=arg1[i];
  }
  mp_not_done_flags=1<<my_mp_cnt-1;
  for (i=0;i<my_mp_cnt;i++)
    Spawn(&MPSort,NULL,NULL,i);
  while (mp_not_done_flags)
    Yield;
  j=0;
  for (i=0;i<my_mp_cnt;i++) {
    MemCpy(&arg2[j],b[i],bn[i]*sizeof(I32));
    j+=bn[i];
  }
  "Time:%9.6f\n",tS-t0;
  D(arg2+NUM/4);

  Free(arg1);
  Free(arg2);
  for (i=0;i<my_mp_cnt;i++)
    Free(b[i]);
}

MPRadixSortDemo;

/*$HL,0$ Results on 8 Cores 3.397GHz Core i7:
$FG,2$QSort$FG$
Time: 0.759998
$FG,2$QSortU32$FG$
Time: 0.093684
$FG,2$MP Radix QSortU32$FG$
Time: 0.045450
$HL,1$*/
