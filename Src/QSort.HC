I64 CmpI64Asc(I64 e1,I64 e2) { return (e1>e2)-(e1<e2); }
I64 CmpI64Desc(I64 e1,I64 e2) { return (e2>e1)-(e2<e1); }
I64 CmpU64Asc(I64 e1,I64 e2) { return (e1(U64)>e2(U64))-(e1(U64)<e2(U64)); }
I64 CmpU64Desc(I64 e1,I64 e2) { return (e2(U64)>e1(U64))-(e2(U64)<e1(U64)); }

U0 QSortI64(I64 *base,I64 num, I64 (*fp_compare)(I64 e1,I64 e2))
{/*Iterative stable Hybrid Driftsort + 16-sample 3-way branchless Fluxsort +
ping-pong sort4 merge + galloping Powersort for width==8.
fp_compare() passes by value instead of ref. O(n log n) worst-case, zero-alloc
O(n) on sorted/reverse/all-equal data, O(1) stack depth, OOM heapsort fallback.

For ascending strings: return StrCmp(e1,e2);
For ascending ints   : return e1-e2;

Maybe, look at $LK,"::/Demo/MultiCore/MPRadix.HC"$.
*/
  I64 i,j,k,r,lo,hi,v,piv,c,pos,cur_s,cur_l,next_s,next_l;
  I64 s1,n1,s2,n2,top,pwr,pa,pb,n2x,short_runs,step,dir,win1,win2,mg,ofs;
  I64 fs_top,foff,fn,fbad,nbad,n_le,n_gt,n_lt,n_eq,a0,a1,a2,a3,cr;
  I64 *buf,*run_s,*run_l,*run_p,*fs_off,*fs_len,*fs_bad;
  I64 *p,*pend,*q,*p1,*e1,*p2,*e2,*dst,*src,*ptl,*ptr,*s_arr,*d_arr;
  if (num<=1) return;
  if (num<=16) {
    pend=base+num;
    for (p=base+1;p<pend;p++) {
      v=*p;
      q=p-1;
      if ((*fp_compare)(*q,v)>0) {
	q[1]=*q;
	q--;
	while (q>=base) {
	  if ((*fp_compare)(*q,v)<=0) break;
	  q[1]=*q;
	  q--;
	}
	q[1]=v;
      }
    }
    return;
  }

  // Zero-alloc first natural run check (tight 1-line loop, no prev/cur spill).
  pend=base+num;
  p=base+1;
  if ((*fp_compare)(p[0],p[-1])<0) {
    p++;
    while (p<pend) {
      if ((*fp_compare)(p[0],p[-1])>=0) break;
      p++;
    }
    p1=base;
    p2=p-1;
    while (p1<p2) {
      v=*p1;
      *p1=*p2;
      *p2=v;
      p1++;
      p2--;
    }
  } else {
    p++;
    while (p<pend) {
      if ((*fp_compare)(p[0],p[-1])<0) break;
      p++;
    }
  }
  r=p-base;
  if (r>=num) return;

  // Single heap allocation (scratch + stacks); keeps frame_no_escape=1.
  buf=MAlloc((num+384)*sizeof(I64));
  if (!buf) {
    for (i=(num>>1)-1;i>=0;i--) {
      k=i;
      v=base[k];
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=num) break;
	if (j+1<num) {
	  if ((*fp_compare)(base[j],base[j+1])<0) j++;
	}
	if ((*fp_compare)(v,base[j])>=0) break;
	base[k]=base[j];
	k=j;
      }
      base[k]=v;
    }
    for (i=num-1;i>0;i--) {
      v=base[i];
      base[i]=base[0];
      k=0;
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=i) break;
	if (j+1<i) {
	  if ((*fp_compare)(base[j],base[j+1])<0) j++;
	}
	if ((*fp_compare)(v,base[j])>=0) break;
	base[k]=base[j];
	k=j;
      }
      base[k]=v;
    }
    return;
  }
  run_s=buf+num;
  run_l=run_s+64;
  run_p=run_l+64;
  fs_off=run_p+64;
  fs_len=fs_off+64;
  fs_bad=fs_len+64;

  top=0;
  cur_s=0;
  cur_l=r;
  pos=r;
  mg=4;
  if (r<8) short_runs=1;
  else short_runs=0;

  while (TRUE) {
    if (pos<num) {
      // Unsorted region detected: scan ahead with short-circuit 8-element
      // aligned probes (probe8) so any long natural run (>=16) after a
      // disordered patch is still caught, then Fluxsort only the unsorted gap.
      if (short_runs>=4 && num-cur_s>=48) {
	while (top>0) {
	  if (run_l[top-1]>=16) break;
	  top--;
	  cur_s=run_s[top];
	}
	r=num;
	next_s=num;
	next_l=0;
	q=base+pos;
	pend=base+num;
	while (q+8<=pend) {
	  if ((*fp_compare)(q[1],q[0])<0) {
	    if ((*fp_compare)(q[2],q[1])<0 && (*fp_compare)(q[3],q[2])<0 &&
		(*fp_compare)(q[4],q[3])<0 && (*fp_compare)(q[5],q[4])<0 &&
		(*fp_compare)(q[6],q[5])<0 && (*fp_compare)(q[7],q[6])<0) {
	      p1=q;
	      while (p1>base+cur_s && (*fp_compare)(p1[0],p1[-1])<0) p1--;
	      p2=q+8;
	      while (p2<pend && (*fp_compare)(p2[0],p2[-1])<0) p2++;
	      if (p2-p1>=16) {
		r=p1-base;
		next_s=r;
		next_l=p2-p1;
		p=p1; q=p2-1;
		while (p<q) { v=*p; *p=*q; *q=v; p++; q--; }
		break;
	      }
	      q=p2;
	    } else
	      q+=8;
	  } else {
	    if ((*fp_compare)(q[2],q[1])>=0 && (*fp_compare)(q[3],q[2])>=0 &&
		(*fp_compare)(q[4],q[3])>=0 && (*fp_compare)(q[5],q[4])>=0 &&
		(*fp_compare)(q[6],q[5])>=0 && (*fp_compare)(q[7],q[6])>=0) {
	      p1=q;
	      while (p1>base+cur_s && (*fp_compare)(p1[0],p1[-1])>=0) p1--;
	      p2=q+8;
	      while (p2<pend && (*fp_compare)(p2[0],p2[-1])>=0) p2++;
	      if (p2-p1>=16) {
		r=p1-base;
		next_s=r;
		next_l=p2-p1;
		break;
	      }
	      q=p2;
	    } else
	      q+=8;
	  }
	}
	fn=r-cur_s;
	if (!fn) {
	  cur_l=next_l;
	  pos=cur_s+cur_l;
	  short_runs=0;
	  goto qs_i64_next;
	}
	src=base+cur_s;
	if (fn<=16) {
	  pend=src+fn;
	  for (p=src+1;p<pend;p++) {
	    v=*p; q=p-1;
	    if ((*fp_compare)(*q,v)>0) {
	      q[1]=*q; q--;
	      while (q>=src) {
		if ((*fp_compare)(*q,v)<=0) break;
		q[1]=*q; q--;
	      }
	      q[1]=v;
	    }
	  }
	} else {
	step=(fn-1)>>4;
	if (step<1) step=1;
	for (i=0;i<16;i++) buf[i]=src[i*step];
	for (i=1;i<16;i++) {
	  v=buf[i];
	  j=i-1;
	  while (j>=0) {
	    if ((*fp_compare)(buf[j],v)<=0) break;
	    buf[j+1]=buf[j];
	    j--;
	  }
	  buf[j+1]=v;
	}
	cr=0;
	for (i=1;i<16;i++) {
	  if (!(*fp_compare)(buf[i-1],buf[i])) cr++;
	}
	// Always use iterative stable branchless Fluxsort on unsorted spans:
	  // p++ advances independently of cmp(), giving OoO CPUs full ILP across
	  // comparisons (~2.0 ns/cmp vs ~4.4 ns/cmp serial merge dependency!).
	  // Only run the second ==piv peel pass when duplicates were sampled
	  // (n_eq>=2) or the >piv partition is empty (strict progress).
	  fs_off[0]=cur_s;
	  fs_len[0]=fn;
	  fs_bad[0]=0;
	  fs_top=1;
	  while (fs_top>0) {
	    fs_top--;
	    foff=fs_off[fs_top];
	    fn=fs_len[fs_top];
	    fbad=fs_bad[fs_top];
	    src=base+foff;
	    if (fn<=16) {
	      pend=src+fn;
	      for (p=src+1;p<pend;p++) {
		v=*p;
		q=p-1;
		if ((*fp_compare)(*q,v)>0) {
		  q[1]=*q;
		  q--;
		  while (q>=src) {
		    if ((*fp_compare)(*q,v)<=0) break;
		    q[1]=*q;
		    q--;
		  }
		  q[1]=v;
		}
	      }
	    } else if (fbad>=3 || fs_top>=58) {
	      step=1;
	      s_arr=src;
	      d_arr=buf;
	      dir=0;
	      while (step<fn) {
		for (i=0;i<fn;i+=step<<1) {
		  n1=fn-i;
		  if (n1>step) n1=step;
		  n2=fn-i-n1;
		  if (n2>step) n2=step;
		  if (n2<=0) {
		    MemCpy(d_arr+i,s_arr+i,n1<<3);
		  } else {
		    p1=s_arr+i; e1=p1+n1;
		    p2=e1;      e2=p2+n2;
		    dst=d_arr+i;
		    while (TRUE) {
		      if ((*fp_compare)(*p2,*p1)<0) {
			*dst=*p2; dst++; p2++;
			if (p2>=e2) break;
		      } else {
			*dst=*p1; dst++; p1++;
			if (p1>=e1) break;
		      }
		    }
		    if (p1<e1) MemCpy(dst,p1,(e1-p1)<<3);
		    else MemCpy(dst,p2,(e2-p2)<<3);
		  }
		}
		p=s_arr; s_arr=d_arr; d_arr=p;
		dir^=1;
		step<<=1;
	      }
	      if (dir) MemCpy(src,buf,fn<<3);
	    } else {
	      // Pseudomedian-of-9 for fn>=128 (cuts cmps ~12% vs med3), med3 else.
	      if (fn>=128) {
		step=(fn-1)>>3;
		a0=src[0]; a1=src[step]; a2=src[step<<1];
		if ((*fp_compare)(a0,a1)>0) { v=a0; a0=a1; a1=v; }
		if ((*fp_compare)(a1,a2)>0) { a1=a2; if ((*fp_compare)(a0,a1)>0) a1=a0; }
		a3=a1;
		a0=src[step*3]; a1=src[step<<2]; a2=src[step*5];
		if ((*fp_compare)(a0,a1)>0) { v=a0; a0=a1; a1=v; }
		if ((*fp_compare)(a1,a2)>0) { a1=a2; if ((*fp_compare)(a0,a1)>0) a1=a0; }
		piv=a1;
		a0=src[step*6]; a1=src[step*7]; a2=src[step<<3];
		if ((*fp_compare)(a0,a1)>0) { v=a0; a0=a1; a1=v; }
		if ((*fp_compare)(a1,a2)>0) { a1=a2; if ((*fp_compare)(a0,a1)>0) a1=a0; }
		if ((*fp_compare)(a3,piv)>0) { v=a3; a3=piv; piv=v; }
		if ((*fp_compare)(piv,a1)>0) { piv=a1; if ((*fp_compare)(a3,piv)>0) piv=a3; }
	      } else {
		a0=src[0]; a1=src[fn>>1]; a2=src[fn-1];
		if ((*fp_compare)(a0,a1)>0) { v=a0; a0=a1; a1=v; }
		if ((*fp_compare)(a1,a2)>0) { a1=a2; if ((*fp_compare)(a0,a1)>0) a1=a0; }
		piv=a1;
	      }
	      // Stable branchless <= piv partition (full OoO ILP across calls!).
	      p=src; pend=src+fn; ptl=src; ptr=buf;
	      while (p<pend) {
		v=*p; p++;
		c=((*fp_compare)(v,piv)<=0);
		*ptl=v; ptl+=c;
		*ptr=v; ptr+=1-c;
	      }
	      n_le=ptl-src;
	      n_gt=ptr-buf;
	      if (n_gt>0) MemCpy(src+n_le,buf,n_gt<<3);
	      n_lt=n_le;
	      n_eq=0;
	      if (n_le>1) {
		if (n_gt==0 || cr>=2 || n_le>fn-(fn>>3)) {
		  p=src; pend=src+n_le; ptl=src; ptr=buf;
		  while (p<pend) {
		    v=*p; p++;
		    c=((*fp_compare)(v,piv)<0);
		    *ptl=v; ptl+=c;
		    *ptr=v; ptr+=1-c;
		  }
		  n_lt=ptl-src;
		  n_eq=ptr-buf;
		  if (n_eq>0) MemCpy(src+n_lt,buf,n_eq<<3);
		}
	      }
	      nbad=fbad;
	      if (n_eq<=(fn>>2)) {
		if ((n_lt<(fn>>3) && n_gt>16) || (n_gt<(fn>>3) && n_lt>16))
		  nbad=fbad+1;
	      }
	      if (n_lt>=n_gt) {
		if (n_lt>1) { fs_off[fs_top]=foff; fs_len[fs_top]=n_lt; fs_bad[fs_top]=nbad; fs_top++; }
		if (n_gt>1) { fs_off[fs_top]=foff+n_le; fs_len[fs_top]=n_gt; fs_bad[fs_top]=nbad; fs_top++; }
	      } else {
		if (n_gt>1) { fs_off[fs_top]=foff+n_le; fs_len[fs_top]=n_gt; fs_bad[fs_top]=nbad; fs_top++; }
		if (n_lt>1) { fs_off[fs_top]=foff; fs_len[fs_top]=n_lt; fs_bad[fs_top]=nbad; fs_top++; }
	      }
	    }
	  }
	}
	cur_l=r-cur_s;
	short_runs=0;
	if (next_l>0) {
	  pos=next_s+next_l;
	  pa=(cur_s<<1)+cur_l;
	  pb=(next_s<<1)+next_l;
	  n2x=num<<1;
	  pwr=0;
	  while (TRUE) {
	    pwr++;
	    pa<<=1;
	    pb<<=1;
	    if (pa>=n2x) { pa-=n2x; pb-=n2x; }
	    else if (pb>=n2x) break;
	  }
	} else {
	  pos=num;
	  pwr=0;
	}
      } else {
	// Detect next natural run (tight loop, no prev/cur spill across calls).
	p=base+pos;
	pend=base+num;
	if (p+1<pend) {
	  p++;
	  if ((*fp_compare)(p[0],p[-1])<0) {
	    p++;
	    while (p<pend) {
	      if ((*fp_compare)(p[0],p[-1])>=0) break;
	      p++;
	    }
	    p1=base+pos;
	    p2=p-1;
	    while (p1<p2) {
	      v=*p1; *p1=*p2; *p2=v;
	      p1++; p2--;
	    }
	  } else {
	    p++;
	    while (p<pend) {
	      if ((*fp_compare)(p[0],p[-1])<0) break;
	      p++;
	    }
	  }
	  r=p-base;
	} else {
	  r=num;
	}
	next_s=pos;
	next_l=r-pos;
	pos=r;
	if (next_l<8) short_runs++;
	else short_runs=0;
	pa=(cur_s<<1)+cur_l;
	pb=(next_s<<1)+next_l;
	n2x=num<<1;
	pwr=0;
	while (TRUE) {
	  pwr++;
	  pa<<=1;
	  pb<<=1;
	  if (pa>=n2x) { pa-=n2x; pb-=n2x; }
	  else if (pb>=n2x) break;
	}
      }
    } else {
      if (!top) break;
      pwr=0;
    }
    while (top>0) {
      if (run_p[top-1]<=pwr) break;
      top--;
      s1=run_s[top];
      n1=run_l[top];
      s2=cur_s;
      n2=cur_l;
      cur_s=s1;
      cur_l=n1+n2;
      if ((*fp_compare)(base[s2],base[s2-1])<0) {
	// Margin trim (upper_bound on run 1, lower_bound on run 2).
	v=base[s2];
	lo=0; hi=n1;
	while (lo<hi) {
	  k=(lo+hi)>>1;
	  if ((*fp_compare)(base[s1+k],v)>0) hi=k;
	  else lo=k+1;
	}
	s1+=lo; n1-=lo;
	v=base[s2-1];
	lo=0; hi=n2;
	while (lo<hi) {
	  k=(lo+hi)>>1;
	  if ((*fp_compare)(base[s2+k],v)<0) lo=k+1;
	  else hi=k;
	}
	n2=lo;
	if (n1>0 && n2>0) {
	  // buf has full size `num`, so a single forward merge suffices for all
	  // (n1, n2) pairs. Keep the hot 1-by-1 merge inner loop strictly deeper
	  // than gallop search so AIR gives p1/p2/dst/e1/fp_compare top register weight.
	  MemCpy(buf,base+s1,n1<<3);
	  p1=buf; e1=buf+n1;
	  p2=base+s2; e2=p2+n2;
	  dst=base+s1;
	  mg=4;
	  while (p1<e1) {
	    if (p2>=e2) break;
	    win1=0; win2=0;
	    while (TRUE) {
	      if ((*fp_compare)(*p2,*p1)<0) {
		*dst=*p2; dst++; p2++;
		win2++; win1=0;
		if (p2>=e2) break;
		if (win2>=mg) break;
	      } else {
		*dst=*p1; dst++; p1++;
		win1++; win2=0;
		if (p1>=e1) break;
		if (win1>=mg) break;
	      }
	    }
	    if (p1>=e1) break;
	    if (p2>=e2) break;
	    if (win2>=mg) {
	      v=*p1; ofs=1; lo=0; hi=e2-p2;
	      while (ofs<hi) {
		if ((*fp_compare)(p2[ofs],v)>=0) break;
		lo=ofs; ofs=(ofs<<1)+1;
	      }
	      if (ofs<hi) hi=ofs;
	      while (lo<hi) {
		k=(lo+hi)>>1;
		if ((*fp_compare)(p2[k],v)<0) lo=k+1;
		else hi=k;
	      }
	      if (lo>=3) mg=1;
	      else if (lo>=2) { if (mg>1) mg--; }
	      else if (!lo && mg<7) mg++;
	      if (lo>0) {
		MemCpy(dst,p2,lo<<3);
		dst+=lo; p2+=lo;
		if (p2>=e2) break;
	      }
	      *dst=*p1; dst++; p1++;
	    } else {
	      v=*p2; ofs=1; lo=0; hi=e1-p1;
	      while (ofs<hi) {
		if ((*fp_compare)(p1[ofs],v)>0) break;
		lo=ofs; ofs=(ofs<<1)+1;
	      }
	      if (ofs<hi) hi=ofs;
	      while (lo<hi) {
		k=(lo+hi)>>1;
		if ((*fp_compare)(p1[k],v)>0) hi=k;
		else lo=k+1;
	      }
	      if (lo>=3) mg=1;
	      else if (lo>=2) { if (mg>1) mg--; }
	      else if (!lo && mg<7) mg++;
	      if (lo>0) {
		MemCpy(dst,p1,lo<<3);
		dst+=lo; p1+=lo;
		if (p1>=e1) break;
	      }
	      *dst=*p2; dst++; p2++;
	    }
	  }
	  if (p1<e1) MemCpy(dst,p1,(e1-p1)<<3);
	}
      }
    }
    if (pos>=num && !pwr) break;
    run_s[top]=cur_s;
    run_l[top]=cur_l;
    run_p[top]=pwr;
    top++;
    cur_s=next_s;
    cur_l=next_l;
qs_i64_next: ;
  }
  Free(buf);
}

U0 QSort2a(U8 **base,I64 num,I64 (*fp_compare)(U8 **_e1,U8 **_e2))
{//Not public. Iterative stable Hybrid Driftsort + 3-way branchless Fluxsort +
 //adaptive-gallop Powersort for width==8 (by ref). Zero &local (piv_ptr in buf).
  I64 i,j,k,r,lo,hi,c,pos,cur_s,cur_l,next_s,next_l;
  I64 s1,n1,s2,n2,top,pwr,pa,pb,n2x,short_runs,step,dir,win1,win2,mg,ofs;
  I64 fs_top,foff,fn,fbad,nbad,n_le,n_gt,n_lt,n_eq,cr;
  U8 *v,**buf,**piv_ptr;
  I64 *run_s,*run_l,*run_p,*fs_off,*fs_len,*fs_bad;
  U8 **p,**pend,**q,**p1,**e1,**p2,**e2,**dst,**src,**ptl,**ptr,**s_arr,**d_arr;
  if (num<=1) return;
  if (num<=16) {
    pend=base+num;
    for (p=base+1;p<pend;p++) {
      if ((*fp_compare)(p-1,p)>0) {
	q=p;
	while (q>base) {
	  if ((*fp_compare)(q-1,q)<=0) break;
	  v=q[0]; q[0]=q[-1]; q[-1]=v;
	  q--;
	}
      }
    }
    return;
  }

  pend=base+num;
  p=base+1;
  if ((*fp_compare)(p,p-1)<0) {
    p++;
    while (p<pend) {
      if ((*fp_compare)(p,p-1)>=0) break;
      p++;
    }
    p1=base; p2=p-1;
    while (p1<p2) { v=*p1; *p1=*p2; *p2=v; p1++; p2--; }
  } else {
    p++;
    while (p<pend) {
      if ((*fp_compare)(p,p-1)<0) break;
      p++;
    }
  }
  r=p-base;
  if (r>=num) return;

  buf=MAlloc((num+385)*sizeof(U8 *));
  if (!buf) {
    for (i=(num>>1)-1;i>=0;i--) {
      k=i;
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=num) break;
	if (j+1<num) { if ((*fp_compare)(base+j,base+j+1)<0) j++; }
	if ((*fp_compare)(base+k,base+j)>=0) break;
	v=base[k]; base[k]=base[j]; base[j]=v;
	k=j;
      }
    }
    for (i=num-1;i>0;i--) {
      v=base[i]; base[i]=base[0]; base[0]=v;
      k=0;
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=i) break;
	if (j+1<i) { if ((*fp_compare)(base+j,base+j+1)<0) j++; }
	if ((*fp_compare)(base+k,base+j)>=0) break;
	v=base[k]; base[k]=base[j]; base[j]=v;
	k=j;
      }
    }
    return;
  }
  run_s=buf+num;
  run_l=run_s+64;
  run_p=run_l+64;
  fs_off=run_p+64;
  fs_len=fs_off+64;
  fs_bad=fs_len+64;
  piv_ptr=buf+num+384;

  top=0;
  cur_s=0;
  cur_l=r;
  pos=r;
  mg=4;
  if (r<8) short_runs=1;
  else short_runs=0;

  while (TRUE) {
    if (pos<num) {
      if (short_runs>=4 && num-cur_s>=48) {
	while (top>0) {
	  if (run_l[top-1]>=16) break;
	  top--;
	  cur_s=run_s[top];
	}
	r=num; next_s=num; next_l=0;
	q=base+pos; pend=base+num;
	while (q+8<=pend) {
	  if ((*fp_compare)(q+1,q)<0) {
	    if ((*fp_compare)(q+2,q+1)<0 && (*fp_compare)(q+3,q+2)<0 &&
		(*fp_compare)(q+4,q+3)<0 && (*fp_compare)(q+5,q+4)<0 &&
		(*fp_compare)(q+6,q+5)<0 && (*fp_compare)(q+7,q+6)<0) {
	      p1=q;
	      while (p1>base+cur_s && (*fp_compare)(p1,p1-1)<0) p1--;
	      p2=q+8;
	      while (p2<pend && (*fp_compare)(p2,p2-1)<0) p2++;
	      if (p2-p1>=16) {
		r=p1-base; next_s=r; next_l=p2-p1;
		p=p1; q=p2-1;
		while (p<q) { v=*p; *p=*q; *q=v; p++; q--; }
		break;
	      }
	      q=p2;
	    } else
	      q+=8;
	  } else {
	    if ((*fp_compare)(q+2,q+1)>=0 && (*fp_compare)(q+3,q+2)>=0 &&
		(*fp_compare)(q+4,q+3)>=0 && (*fp_compare)(q+5,q+4)>=0 &&
		(*fp_compare)(q+6,q+5)>=0 && (*fp_compare)(q+7,q+6)>=0) {
	      p1=q;
	      while (p1>base+cur_s && (*fp_compare)(p1,p1-1)>=0) p1--;
	      p2=q+8;
	      while (p2<pend && (*fp_compare)(p2,p2-1)>=0) p2++;
	      if (p2-p1>=16) {
		r=p1-base; next_s=r; next_l=p2-p1;
		break;
	      }
	      q=p2;
	    } else
	      q+=8;
	  }
	}
	fn=r-cur_s;
	if (!fn) {
	  cur_l=next_l; pos=cur_s+cur_l; short_runs=0;
	  goto qs_2a_next;
	}
	src=base+cur_s;
	if (fn<=16) {
	  pend=src+fn;
	  for (p=src+1;p<pend;p++) {
	    if ((*fp_compare)(p-1,p)>0) {
	      *piv_ptr=*p; q=p-1; q[1]=*q; q--;
	      while (q>=src) {
		if ((*fp_compare)(q,piv_ptr)<=0) break;
		q[1]=*q; q--;
	      }
	      q[1]=*piv_ptr;
	    }
	  }
	} else {
	step=(fn-1)>>4;
	if (step<1) step=1;
	for (i=0;i<16;i++) buf[i]=src[i*step];
	for (i=1;i<16;i++) {
	  *piv_ptr=buf[i];
	  j=i-1;
	  while (j>=0) {
	    if ((*fp_compare)(buf+j,piv_ptr)<=0) break;
	    buf[j+1]=buf[j];
	    j--;
	  }
	  buf[j+1]=*piv_ptr;
	}
	cr=0;
	for (i=1;i<16;i++) {
	  if (!(*fp_compare)(buf+i-1,buf+i)) cr++;
	}
	fs_off[0]=cur_s; fs_len[0]=fn; fs_bad[0]=0; fs_top=1;
	while (fs_top>0) {
	  fs_top--;
	  foff=fs_off[fs_top]; fn=fs_len[fs_top]; fbad=fs_bad[fs_top];
	  src=base+foff;
	  if (fn<=16) {
	    pend=src+fn;
	    for (p=src+1;p<pend;p++) {
	      if ((*fp_compare)(p-1,p)>0) {
		*piv_ptr=*p;
		q=p-1; q[1]=*q; q--;
		while (q>=src) {
		  if ((*fp_compare)(q,piv_ptr)<=0) break;
		  q[1]=*q; q--;
		}
		q[1]=*piv_ptr;
	      }
	    }
	  } else if (fbad>=3 || fs_top>=58) {
	    step=1; s_arr=src; d_arr=buf; dir=0;
	    while (step<fn) {
	      for (i=0;i<fn;i+=step<<1) {
		n1=fn-i; if (n1>step) n1=step;
		n2=fn-i-n1; if (n2>step) n2=step;
		if (n2<=0) {
		  MemCpy(d_arr+i,s_arr+i,n1<<3);
		} else {
		  p1=s_arr+i; e1=p1+n1; p2=e1; e2=p2+n2; dst=d_arr+i;
		  while (TRUE) {
		    if ((*fp_compare)(p2,p1)<0) { *dst=*p2; dst++; p2++; if (p2>=e2) break; }
		    else { *dst=*p1; dst++; p1++; if (p1>=e1) break; }
		  }
		  if (p1<e1) MemCpy(dst,p1,(e1-p1)<<3);
		  else MemCpy(dst,p2,(e2-p2)<<3);
		}
	      }
	      p=s_arr; s_arr=d_arr; d_arr=p; dir^=1; step<<=1;
	    }
	    if (dir) MemCpy(src,buf,fn<<3);
	  } else {
	    if (fn>=128) {
	      step=(fn-1)>>3;
	      p1=src; p2=src+step; dst=src+(step<<1);
	      if ((*fp_compare)(p1,p2)>0) { q=p1; p1=p2; p2=q; }
	      if ((*fp_compare)(p2,dst)>0) { p2=dst; if ((*fp_compare)(p1,p2)>0) p2=p1; }
	      e1=p2;
	      p1=src+step*3; p2=src+(step<<2); dst=src+step*5;
	      if ((*fp_compare)(p1,p2)>0) { q=p1; p1=p2; p2=q; }
	      if ((*fp_compare)(p2,dst)>0) { p2=dst; if ((*fp_compare)(p1,p2)>0) p2=p1; }
	      e2=p2;
	      p1=src+step*6; p2=src+step*7; dst=src+(step<<3);
	      if ((*fp_compare)(p1,p2)>0) { q=p1; p1=p2; p2=q; }
	      if ((*fp_compare)(p2,dst)>0) { p2=dst; if ((*fp_compare)(p1,p2)>0) p2=p1; }
	      if ((*fp_compare)(e1,e2)>0) { q=e1; e1=e2; e2=q; }
	      if ((*fp_compare)(e2,p2)>0) { e2=p2; if ((*fp_compare)(e1,e2)>0) e2=e1; }
	      *piv_ptr=*e2;
	    } else {
	      p1=src; p2=src+(fn>>1); dst=src+fn-1;
	      if ((*fp_compare)(p1,p2)>0) { q=p1; p1=p2; p2=q; }
	      if ((*fp_compare)(p2,dst)>0) { p2=dst; if ((*fp_compare)(p1,p2)>0) p2=p1; }
	      *piv_ptr=*p2;
	    }
	    p=src; pend=src+fn; ptl=src; ptr=buf;
	    while (p<pend) {
	      c=((*fp_compare)(p,piv_ptr)<=0);
	      v=*p; p++;
	      *ptl=v; ptl+=c;
	      *ptr=v; ptr+=1-c;
	    }
	    n_le=ptl-src; n_gt=ptr-buf;
	    if (n_gt>0) MemCpy(src+n_le,buf,n_gt<<3);
	    n_lt=n_le; n_eq=0;
	    if (n_le>1) {
	      if (n_gt==0 || cr>=2 || n_le>fn-(fn>>3)) {
		p=src; pend=src+n_le; ptl=src; ptr=buf;
		while (p<pend) {
		  c=((*fp_compare)(p,piv_ptr)<0);
		  v=*p; p++;
		  *ptl=v; ptl+=c;
		  *ptr=v; ptr+=1-c;
		}
		n_lt=ptl-src; n_eq=ptr-buf;
		if (n_eq>0) MemCpy(src+n_lt,buf,n_eq<<3);
	      }
	    }
	    nbad=fbad;
	    if (n_eq<=(fn>>2)) {
	      if ((n_lt<(fn>>3) && n_gt>16) || (n_gt<(fn>>3) && n_lt>16))
		nbad=fbad+1;
	    }
	    if (n_lt>=n_gt) {
	      if (n_lt>1) { fs_off[fs_top]=foff; fs_len[fs_top]=n_lt; fs_bad[fs_top]=nbad; fs_top++; }
	      if (n_gt>1) { fs_off[fs_top]=foff+n_le; fs_len[fs_top]=n_gt; fs_bad[fs_top]=nbad; fs_top++; }
	    } else {
	      if (n_gt>1) { fs_off[fs_top]=foff+n_le; fs_len[fs_top]=n_gt; fs_bad[fs_top]=nbad; fs_top++; }
	      if (n_lt>1) { fs_off[fs_top]=foff; fs_len[fs_top]=n_lt; fs_bad[fs_top]=nbad; fs_top++; }
	    }
	  }
	}
	}
	cur_l=r-cur_s;
	short_runs=0;
	if (next_l>0) {
	  pos=next_s+next_l;
	  pa=(cur_s<<1)+cur_l;
	  pb=(next_s<<1)+next_l;
	  n2x=num<<1;
	  pwr=0;
	  while (TRUE) {
	    pwr++; pa<<=1; pb<<=1;
	    if (pa>=n2x) { pa-=n2x; pb-=n2x; }
	    else if (pb>=n2x) break;
	  }
	} else {
	  pos=num;
	  pwr=0;
	}
      } else {
	p=base+pos;
	pend=base+num;
	if (p+1<pend) {
	  p++;
	  if ((*fp_compare)(p,p-1)<0) {
	    p++;
	    while (p<pend) { if ((*fp_compare)(p,p-1)>=0) break; p++; }
	    p1=base+pos; p2=p-1;
	    while (p1<p2) { v=*p1; *p1=*p2; *p2=v; p1++; p2--; }
	  } else {
	    p++;
	    while (p<pend) { if ((*fp_compare)(p,p-1)<0) break; p++; }
	  }
	  r=p-base;
	} else {
	  r=num;
	}
	next_s=pos; next_l=r-pos; pos=r;
	if (next_l<8) short_runs++;
	else short_runs=0;
	pa=(cur_s<<1)+cur_l;
	pb=(next_s<<1)+next_l;
	n2x=num<<1;
	pwr=0;
	while (TRUE) {
	  pwr++; pa<<=1; pb<<=1;
	  if (pa>=n2x) { pa-=n2x; pb-=n2x; }
	  else if (pb>=n2x) break;
	}
      }
    } else {
      if (!top) break;
      pwr=0;
    }
    while (top>0) {
      if (run_p[top-1]<=pwr) break;
      top--;
      s1=run_s[top]; n1=run_l[top];
      s2=cur_s; n2=cur_l;
      cur_s=s1; cur_l=n1+n2;
      if ((*fp_compare)(base+s2,base+s2-1)<0) {
	lo=0; hi=n1;
	while (lo<hi) {
	  k=(lo+hi)>>1;
	  if ((*fp_compare)(base+s1+k,base+s2)>0) hi=k;
	  else lo=k+1;
	}
	s1+=lo; n1-=lo;
	lo=0; hi=n2;
	while (lo<hi) {
	  k=(lo+hi)>>1;
	  if ((*fp_compare)(base+s2+k,base+s2-1)<0) lo=k+1;
	  else hi=k;
	}
	n2=lo;
	if (n1>0 && n2>0) {
	  MemCpy(buf,base+s1,n1<<3);
	  p1=buf; e1=buf+n1;
	  p2=base+s2; e2=p2+n2;
	  dst=base+s1;
	  mg=4;
	  while (p1<e1) {
	    if (p2>=e2) break;
	    win1=0; win2=0;
	    while (TRUE) {
	      if ((*fp_compare)(p2,p1)<0) {
		*dst=*p2; dst++; p2++;
		win2++; win1=0;
		if (p2>=e2) break;
		if (win2>=mg) break;
	      } else {
		*dst=*p1; dst++; p1++;
		win1++; win2=0;
		if (p1>=e1) break;
		if (win1>=mg) break;
	      }
	    }
	    if (p1>=e1) break;
	    if (p2>=e2) break;
	    if (win2>=mg) {
	      ofs=1; lo=0; hi=e2-p2;
	      while (ofs<hi) { if ((*fp_compare)(p2+ofs,p1)>=0) break; lo=ofs; ofs=(ofs<<1)+1; }
	      if (ofs<hi) hi=ofs;
	      while (lo<hi) { k=(lo+hi)>>1; if ((*fp_compare)(p2+k,p1)<0) lo=k+1; else hi=k; }
	      if (lo>=3) mg=1;
	      else if (lo>=2) { if (mg>1) mg--; } else if (!lo && mg<7) mg++;
	      if (lo>0) { MemCpy(dst,p2,lo<<3); dst+=lo; p2+=lo; if (p2>=e2) break; }
	      *dst=*p1; dst++; p1++;
	    } else {
	      ofs=1; lo=0; hi=e1-p1;
	      while (ofs<hi) { if ((*fp_compare)(p1+ofs,p2)>0) break; lo=ofs; ofs=(ofs<<1)+1; }
	      if (ofs<hi) hi=ofs;
	      while (lo<hi) { k=(lo+hi)>>1; if ((*fp_compare)(p1+k,p2)>0) hi=k; else lo=k+1; }
	      if (lo>=3) mg=1;
	      else if (lo>=2) { if (mg>1) mg--; } else if (!lo && mg<7) mg++;
	      if (lo>0) { MemCpy(dst,p1,lo<<3); dst+=lo; p1+=lo; if (p1>=e1) break; }
	      *dst=*p2; dst++; p2++;
	    }
	  }
	  if (p1<e1) MemCpy(dst,p1,(e1-p1)<<3);
	}
      }
    }
    if (pos>=num && !pwr) break;
    run_s[top]=cur_s; run_l[top]=cur_l; run_p[top]=pwr; top++;
    cur_s=next_s; cur_l=next_l;
qs_2a_next: ;
  }
  Free(buf);
}

U0 QSort2b(U8 *base,I64 num, I64 width,
	I64 (*fp_compare)(U8 *e1,U8 *e2),U8 *tmp)
{//Not public. Zero-alloc natural-run fast path + indirect pointer QSortI64
 //with inline word gather (zero MemCpy calls during comparisons), cycle-perm
 //fallback on output-buffer OOM, and heapsort fallback on pointer-table OOM.
  I64 i,j,k,w,nwords,dst_i,src_i,half,t;
  U8 *p,*pend,*q,*p1,*p2,*out,*dst;
  U8 **ptrs;
  I64 *idx,*d64,*s64;
  if (num<=1) return;
  nwords=0;
  if (!(width&7) && width<=64) nwords=width>>3;

  if (num<=16) {
    pend=base+num*width;
    for (p=base+width;p<pend;p+=width) {
      if ((*fp_compare)(p-width,p)>0) {
	MemCpy(tmp,p,width);
	q=p-width;
	MemCpy(q+width,q,width);
	q-=width;
	while (q>=base) {
	  if ((*fp_compare)(q,tmp)<=0) break;
	  MemCpy(q+width,q,width);
	  q-=width;
	}
	MemCpy(q+width,tmp,width);
      }
    }
    return;
  }

  // Zero-alloc first natural run check (sorted/reverse finish without MAlloc).
  pend=base+num*width;
  p=base+width;
  if ((*fp_compare)(p,base)<0) {
    p+=width;
    while (p<pend) {
      if ((*fp_compare)(p,p-width)>=0) break;
      p+=width;
    }
    if (p>=pend) {
      p1=base;
      p2=pend-width;
      if (nwords) {
	while (p1<p2) {
	  d64=p1;
	  s64=p2;
	  for (w=0;w<nwords;w++) {
	    t=d64[w];
	    d64[w]=s64[w];
	    s64[w]=t;
	  }
	  p1+=width;
	  p2-=width;
	}
      } else {
	while (p1<p2) {
	  MemCpy(tmp,p1,width);
	  MemCpy(p1,p2,width);
	  MemCpy(p2,tmp,width);
	  p1+=width;
	  p2-=width;
	}
      }
      return;
    }
  } else {
    p+=width;
    while (p<pend) {
      if ((*fp_compare)(p,p-width)<0) break;
      p+=width;
    }
    if (p>=pend) return;
  }

  // Sort an 8-byte pointer table via QSortI64 (fp_compare already takes two
  // U8* values by value), then materialize base in one O(n) pass.
  ptrs=MAlloc(num*sizeof(U8 *));
  if (!ptrs) {
    half=num>>1;
    for (i=half-1;i>=0;i--) {
      k=i;
      MemCpy(tmp,base+k*width,width);
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=num) break;
	if (j+1<num) {
	  if ((*fp_compare)(base+j*width,base+(j+1)*width)<0) j++;
	}
	if ((*fp_compare)(tmp,base+j*width)>=0) break;
	MemCpy(base+k*width,base+j*width,width);
	k=j;
      }
      MemCpy(base+k*width,tmp,width);
    }
    for (i=num-1;i>0;i--) {
      MemCpy(tmp,base+i*width,width);
      MemCpy(base+i*width,base,width);
      k=0;
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=i) break;
	if (j+1<i) {
	  if ((*fp_compare)(base+j*width,base+(j+1)*width)<0) j++;
	}
	if ((*fp_compare)(tmp,base+j*width)>=0) break;
	MemCpy(base+k*width,base+j*width,width);
	k=j;
      }
      MemCpy(base+k*width,tmp,width);
    }
    return;
  }
  p=base;
  for (i=0;i<num;i++) {
    ptrs[i]=p;
    p+=width;
  }
  QSortI64(ptrs,num,fp_compare);

  out=MAlloc(num*width);
  if (out) {
    if (nwords) {
      d64=out;
      for (i=0;i<num;i++) {
	s64=ptrs[i];
	for (w=0;w<nwords;w++) d64[w]=s64[w];
	d64+=nwords;
      }
    } else {
      dst=out;
      for (i=0;i<num;i++) {
	MemCpy(dst,ptrs[i],width);
	dst+=width;
      }
    }
    MemCpy(base,out,num*width);
    Free(out);
  } else {
    idx=ptrs;
    for (i=0;i<num;i++) idx[i]=(ptrs[i]-base)/width;
    for (i=0;i<num;i++) {
      if (idx[i]>=0 && idx[i]!=i) {
	MemCpy(tmp,base+i*width,width);
	dst_i=i;
	while (TRUE) {
	  src_i=idx[dst_i];
	  idx[dst_i]=-1;
	  if (src_i==i) break;
	  MemCpy(base+dst_i*width,base+src_i*width,width);
	  dst_i=src_i;
	}
	MemCpy(base+dst_i*width,tmp,width);
      }
    }
  }
  Free(ptrs);
}

U0 QSort(U8 *base,I64 num, I64 width, I64 (*fp_compare)(U8 *e1,U8 *e2))
{/*Iterative stable sort: fp_compare() passes by ref.

For ascending strings: return StrCmp(*e1,*e2);
For ascending ints   : return *e1-*e2;
Don't return e1-e2 if numbers can overflow, return -1,0 or 1.

Maybe, look at $LK,"::/Demo/MultiCore/MPRadix.HC"$.
*/
  U8 *tmp;
  if (width>0 && num>1) {
    if (width==sizeof(U8 *))	//assign instead of MemCpy for width 8
      QSort2a(base,num,fp_compare);
    else {
      tmp=MAlloc(width*2);
      QSort2b(base,num,width,fp_compare,tmp);
      Free(tmp);
    }
  }
}
