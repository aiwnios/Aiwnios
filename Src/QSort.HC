U0 QSortI64(I64 *base,I64 num, I64 (*fp_compare)(I64 e1,I64 e2))
{/*Iterative stable Powersort + adaptive run detection for width==8.
fp_compare() passes by value instead of ref.
O(n log n) worst-case, O(n) on sorted/reverse/organ-pipe data, O(1) stack
depth (safe on 128 KiB CTask stacks), with in-place heapsort fallback on OOM.
Kept self-contained as a single function for JVM training_start.py slicing.

For ascending strings: return StrCmp(e1,e2);
For ascending ints   : return e1-e2;

Maybe, look at $LK,"::/Demo/MultiCore/MPRadix.HC"$.
*/
  I64 i,j,k,r,lo,hi,v,pos,end,cur_s,cur_l,next_s,next_l;
  I64 s1,n1,s2,n2,end2,top,pwr,pa,pb,n2x,half;
  I64 *buf,*run_s,*run_l,*run_p;
  if (num<=1) return;
  if (num<=24) {
    for (i=1;i<num;i++) {
      v=base[i];
      j=i-1;
      while (j>=0 && (*fp_compare)(base[j],v)>0) {
	base[j+1]=base[j];
	j--;
      }
      base[j+1]=v;
    }
    return;
  }
  half=num>>1;
  buf=MAlloc((half+192)*sizeof(I64));
  if (!buf) {
    // OOM fallback: iterative in-place bottom-up heapsort (O(n log n), O(1) stack).
    for (i=half-1;i>=0;i--) {
      k=i;
      v=base[k];
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=num) break;
	if (j+1<num && (*fp_compare)(base[j],base[j+1])<0) j++;
	if ((*fp_compare)(v,base[j])>=0) break;
	base[k]=base[j];
	k=j;
      }
      base[k]=v;
    }
    for (end=num-1;end>0;end--) {
      v=base[end];
      base[end]=base[0];
      k=0;
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=end) break;
	if (j+1<end && (*fp_compare)(base[j],base[j+1])<0) j++;
	if ((*fp_compare)(v,base[j])>=0) break;
	base[k]=base[j];
	k=j;
      }
      base[k]=v;
    }
    return;
  }
  run_s=buf+half;
  run_l=run_s+64;
  run_p=run_l+64;
  top=0;
  pos=0;
  cur_s=0;
  cur_l=0;
  while (TRUE) {
qs_i64_top:
    if (pos<num) {
      r=pos+1;
      if (r<num) {
	if ((*fp_compare)(base[r],base[r-1])<0) {
	  r++;
	  while (r<num && (*fp_compare)(base[r],base[r-1])<0)
	    r++;
	  // Reverse strictly-descending run in-place (equal keys never cross).
	  lo=pos;
	  hi=r-1;
	  while (lo<hi) {
	    v=base[lo];
	    base[lo]=base[hi];
	    base[hi]=v;
	    lo++;
	    hi--;
	  }
	} else {
	  r++;
	  while (r<num && (*fp_compare)(base[r],base[r-1])>=0)
	    r++;
	}
      }
      end=pos+24;
      if (end>num) end=num;
      if (r<end) {
	for (i=r;i<end;i++) {
	  v=base[i];
	  j=i-1;
	  while (j>=pos && (*fp_compare)(base[j],v)>0) {
	    base[j+1]=base[j];
	    j--;
	  }
	  base[j+1]=v;
	}
	r=end;
      }
      next_s=pos;
      next_l=r-pos;
      pos=r;
      if (!cur_l) {
	cur_s=next_s;
	cur_l=next_l;
	goto qs_i64_top;
      }
      // Munro & Wild Powersort node_power(num, cur_s, cur_l, next_l).
      pa=(cur_s<<1)+cur_l;
      pb=(next_s<<1)+next_l;
      n2x=num<<1;
      pwr=0;
      while (TRUE) {
	pwr++;
	pa<<=1;
	pb<<=1;
	if (pa>=n2x) {
	  pa-=n2x;
	  pb-=n2x;
	} else if (pb>=n2x)
	  break;
      }
    } else {
      if (!top) break;
      pwr=0;
    }
    while (top>0 && run_p[top-1]>pwr) {
      top--;
      s1=run_s[top];
      n1=run_l[top];
      s2=cur_s;
      n2=cur_l;
      if ((*fp_compare)(base[s2],base[s2-1])<0) {
	if (n1<=n2) {
	  for (i=0;i<n1;i++)
	    buf[i]=base[s1+i];
	  i=0;
	  j=s2;
	  k=s1;
	  end2=s2+n2;
	  while (i<n1 && j<end2) {
	    if ((*fp_compare)(base[j],buf[i])<0)
	      base[k++]=base[j++];
	    else
	      base[k++]=buf[i++];
	  }
	  while (i<n1)
	    base[k++]=buf[i++];
	} else {
	  for (i=0;i<n2;i++)
	    buf[i]=base[s2+i];
	  i=s2-1;
	  j=n2-1;
	  k=s2+n2-1;
	  while (i>=s1 && j>=0) {
	    if ((*fp_compare)(buf[j],base[i])<0)
	      base[k--]=base[i--];
	    else
	      base[k--]=buf[j--];
	  }
	  while (j>=0)
	    base[k--]=buf[j--];
	}
      }
      cur_s=s1;
      cur_l=n1+n2;
    }
    if (pos>=num && !pwr)
      break;
    run_s[top]=cur_s;
    run_l[top]=cur_l;
    run_p[top]=pwr;
    top++;
    cur_s=next_s;
    cur_l=next_l;
  }
  Free(buf);
}

U0 QSort2a(U8 **base,I64 num,I64 (*fp_compare)(U8 **_e1,U8 **_e2))
{//Not public. Iterative stable Powersort for width==sizeof(U8 *)==8.
//fp_compare() passes by ref.
  I64 i,j,k,r,lo,hi,pos,end,cur_s,cur_l,next_s,next_l;
  I64 s1,n1,s2,n2,end2,top,pwr,pa,pb,n2x,half;
  U8 *v,**buf;
  I64 *run_s,*run_l,*run_p;
  if (num<=1) return;
  if (num<=24) {
    for (i=1;i<num;i++) {
      v=base[i];
      j=i-1;
      while (j>=0 && (*fp_compare)(&base[j],&v)>0) {
	base[j+1]=base[j];
	j--;
      }
      base[j+1]=v;
    }
    return;
  }
  half=num>>1;
  buf=MAlloc((half+192)*sizeof(U8 *));
  if (!buf) {
    for (i=half-1;i>=0;i--) {
      k=i;
      v=base[k];
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=num) break;
	if (j+1<num && (*fp_compare)(&base[j],&base[j+1])<0) j++;
	if ((*fp_compare)(&v,&base[j])>=0) break;
	base[k]=base[j];
	k=j;
      }
      base[k]=v;
    }
    for (end=num-1;end>0;end--) {
      v=base[end];
      base[end]=base[0];
      k=0;
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=end) break;
	if (j+1<end && (*fp_compare)(&base[j],&base[j+1])<0) j++;
	if ((*fp_compare)(&v,&base[j])>=0) break;
	base[k]=base[j];
	k=j;
      }
      base[k]=v;
    }
    return;
  }
  run_s=buf+half;
  run_l=run_s+64;
  run_p=run_l+64;
  top=0;
  pos=0;
  cur_s=0;
  cur_l=0;
  while (TRUE) {
qs_i64_top:
    if (pos<num) {
      r=pos+1;
      if (r<num) {
	if ((*fp_compare)(&base[r],&base[r-1])<0) {
	  r++;
	  while (r<num && (*fp_compare)(&base[r],&base[r-1])<0)
	    r++;
	  lo=pos;
	  hi=r-1;
	  while (lo<hi) {
	    v=base[lo];
	    base[lo]=base[hi];
	    base[hi]=v;
	    lo++;
	    hi--;
	  }
	} else {
	  r++;
	  while (r<num && (*fp_compare)(&base[r],&base[r-1])>=0)
	    r++;
	}
      }
      end=pos+24;
      if (end>num) end=num;
      if (r<end) {
	for (i=r;i<end;i++) {
	  v=base[i];
	  j=i-1;
	  while (j>=pos && (*fp_compare)(&base[j],&v)>0) {
	    base[j+1]=base[j];
	    j--;
	  }
	  base[j+1]=v;
	}
	r=end;
      }
      next_s=pos;
      next_l=r-pos;
      pos=r;
      if (!cur_l) {
	cur_s=next_s;
	cur_l=next_l;
	goto qs_i64_top;
      }
      pa=(cur_s<<1)+cur_l;
      pb=(next_s<<1)+next_l;
      n2x=num<<1;
      pwr=0;
      while (TRUE) {
	pwr++;
	pa<<=1;
	pb<<=1;
	if (pa>=n2x) {
	  pa-=n2x;
	  pb-=n2x;
	} else if (pb>=n2x)
	  break;
      }
    } else {
      if (!top) break;
      pwr=0;
    }
    while (top>0 && run_p[top-1]>pwr) {
      top--;
      s1=run_s[top];
      n1=run_l[top];
      s2=cur_s;
      n2=cur_l;
      if ((*fp_compare)(&base[s2],&base[s2-1])<0) {
	if (n1<=n2) {
	  for (i=0;i<n1;i++)
	    buf[i]=base[s1+i];
	  i=0;
	  j=s2;
	  k=s1;
	  end2=s2+n2;
	  while (i<n1 && j<end2) {
	    if ((*fp_compare)(&base[j],&buf[i])<0)
	      base[k++]=base[j++];
	    else
	      base[k++]=buf[i++];
	  }
	  while (i<n1)
	    base[k++]=buf[i++];
	} else {
	  for (i=0;i<n2;i++)
	    buf[i]=base[s2+i];
	  i=s2-1;
	  j=n2-1;
	  k=s2+n2-1;
	  while (i>=s1 && j>=0) {
	    if ((*fp_compare)(&buf[j],&base[i])<0)
	      base[k--]=base[i--];
	    else
	      base[k--]=buf[j--];
	  }
	  while (j>=0)
	    base[k--]=buf[j--];
	}
      }
      cur_s=s1;
      cur_l=n1+n2;
    }
    if (pos>=num && !pwr)
      break;
    run_s[top]=cur_s;
    run_l[top]=cur_l;
    run_p[top]=pwr;
    top++;
    cur_s=next_s;
    cur_l=next_l;
  }
  Free(buf);
}

U0 QSort2b(U8 *base,I64 num, I64 width,
	I64 (*fp_compare)(U8 *e1,U8 *e2),U8 *tmp)
{//Not public. Iterative stable Powersort for arbitrary element width.
  I64 i,j,k,r,lo,hi,pos,end,cur_s,cur_l,next_s,next_l;
  I64 s1,n1,s2,n2,top,pwr,pa,pb,n2x,half;
  I64 run_s[64],run_l[64],run_p[64];
  U8 *buf,*p1,*p1_end,*p2,*p2_end,*dst,*p1_start;
  if (width<=0 || num<=1) return;
  if (num<=24) {
    for (i=1;i<num;i++) {
      MemCpy(tmp,base+i*width,width);
      j=i-1;
      while (j>=0 && (*fp_compare)(base+j*width,tmp)>0) {
	MemCpy(base+(j+1)*width,base+j*width,width);
	j--;
      }
      MemCpy(base+(j+1)*width,tmp,width);
    }
    return;
  }
  half=num>>1;
  buf=MAlloc(half*width);
  if (!buf) {
    // OOM fallback: iterative in-place heapsort using caller's tmp buffer.
    for (i=half-1;i>=0;i--) {
      k=i;
      MemCpy(tmp,base+k*width,width);
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=num) break;
	if (j+1<num && (*fp_compare)(base+j*width,base+(j+1)*width)<0) j++;
	if ((*fp_compare)(tmp,base+j*width)>=0) break;
	MemCpy(base+k*width,base+j*width,width);
	k=j;
      }
      MemCpy(base+k*width,tmp,width);
    }
    for (end=num-1;end>0;end--) {
      MemCpy(tmp,base+end*width,width);
      MemCpy(base+end*width,base,width);
      k=0;
      while (TRUE) {
	j=(k<<1)+1;
	if (j>=end) break;
	if (j+1<end && (*fp_compare)(base+j*width,base+(j+1)*width)<0) j++;
	if ((*fp_compare)(tmp,base+j*width)>=0) break;
	MemCpy(base+k*width,base+j*width,width);
	k=j;
      }
      MemCpy(base+k*width,tmp,width);
    }
    return;
  }
  top=0;
  pos=0;
  cur_s=0;
  cur_l=0;
  while (TRUE) {
qs_i64_top:
    if (pos<num) {
      r=pos+1;
      if (r<num) {
	if ((*fp_compare)(base+r*width,base+(r-1)*width)<0) {
	  r++;
	  while (r<num && (*fp_compare)(base+r*width,base+(r-1)*width)<0)
	    r++;
	  lo=pos;
	  hi=r-1;
	  while (lo<hi) {
	    MemCpy(tmp,base+lo*width,width);
	    MemCpy(base+lo*width,base+hi*width,width);
	    MemCpy(base+hi*width,tmp,width);
	    lo++;
	    hi--;
	  }
	} else {
	  r++;
	  while (r<num && (*fp_compare)(base+r*width,base+(r-1)*width)>=0)
	    r++;
	}
      }
      end=pos+24;
      if (end>num) end=num;
      if (r<end) {
	for (i=r;i<end;i++) {
	  MemCpy(tmp,base+i*width,width);
	  j=i-1;
	  while (j>=pos && (*fp_compare)(base+j*width,tmp)>0) {
	    MemCpy(base+(j+1)*width,base+j*width,width);
	    j--;
	  }
	  MemCpy(base+(j+1)*width,tmp,width);
	}
	r=end;
      }
      next_s=pos;
      next_l=r-pos;
      pos=r;
      if (!cur_l) {
	cur_s=next_s;
	cur_l=next_l;
	goto qs_i64_top;
      }
      pa=(cur_s<<1)+cur_l;
      pb=(next_s<<1)+next_l;
      n2x=num<<1;
      pwr=0;
      while (TRUE) {
	pwr++;
	pa<<=1;
	pb<<=1;
	if (pa>=n2x) {
	  pa-=n2x;
	  pb-=n2x;
	} else if (pb>=n2x)
	  break;
      }
    } else {
      if (!top) break;
      pwr=0;
    }
    while (top>0 && run_p[top-1]>pwr) {
      top--;
      s1=run_s[top];
      n1=run_l[top];
      s2=cur_s;
      n2=cur_l;
      if ((*fp_compare)(base+s2*width,base+(s2-1)*width)<0) {
	if (n1<=n2) {
	  MemCpy(buf,base+s1*width,n1*width);
	  p1=buf;
	  p1_end=buf+n1*width;
	  p2=base+s2*width;
	  p2_end=base+(s2+n2)*width;
	  dst=base+s1*width;
	  while (p1<p1_end && p2<p2_end) {
	    if ((*fp_compare)(p2,p1)<0) {
	      MemCpy(dst,p2,width);
	      p2+=width;
	    } else {
	      MemCpy(dst,p1,width);
	      p1+=width;
	    }
	    dst+=width;
	  }
	  if (p1<p1_end)
	    MemCpy(dst,p1,p1_end-p1);
	} else {
	  MemCpy(buf,base+s2*width,n2*width);
	  p1=base+(s2-1)*width;
	  p1_start=base+s1*width;
	  p2=buf+(n2-1)*width;
	  dst=base+(s2+n2-1)*width;
	  while (p1>=p1_start && p2>=buf) {
	    if ((*fp_compare)(p2,p1)<0) {
	      MemCpy(dst,p1,width);
	      p1-=width;
	    } else {
	      MemCpy(dst,p2,width);
	      p2-=width;
	    }
	    dst-=width;
	  }
	  if (p2>=buf)
	    MemCpy(base+s1*width,buf,p2-buf+width);
	}
      }
      cur_s=s1;
      cur_l=n1+n2;
    }
    if (pos>=num && !pwr)
      break;
    run_s[top]=cur_s;
    run_l[top]=cur_l;
    run_p[top]=pwr;
    top++;
    cur_s=next_s;
    cur_l=next_l;
  }
  Free(buf);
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
