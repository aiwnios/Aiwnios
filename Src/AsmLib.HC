U0 AOTStoreCodeU8(CCmpCtrl *cc,U8 b)
{
  CAOTCtrl *aotc=cc->aotc;
  I64 i=aotc->rip>>AOT_BIN_BLK_BITS;
  CAOTBinBlk *tmpbin;
  if(aotc->last_bin && aotc->last_bin_idx==i)
    tmpbin=aotc->last_bin;
  else {
    tmpbin=aotc->bin;
    while (i--)
      if (!(tmpbin=tmpbin->next)) {
        i=aotc->rip>>AOT_BIN_BLK_BITS+1;
        tmpbin=&aotc->bin;
        while (i--) {
          if (!tmpbin->next)
            tmpbin->next=CAlloc(sizeof(CAOTBinBlk));
          tmpbin=tmpbin->next;
        }
        break;
      }
    aotc->last_bin=tmpbin;
    aotc->last_bin_idx=aotc->rip>>AOT_BIN_BLK_BITS;
  }
  tmpbin->body[aotc->rip++ & (AOT_BIN_BLK_SIZE-1)]=b;
  if (aotc->lst) {
    if (aotc->lst_col>=24) {
      '\n';
      aotc->lst_col=0;
    }
    "%02X ",b;
    aotc->lst_col+=3;
  }
  if (aotc->rip>aotc->num_bin_U8s)
    aotc->num_bin_U8s=aotc->rip;
}

U0 AOTStoreCodeU32(CCmpCtrl *cc,U32 d)
{
  CAOTCtrl *aotc=cc->aotc;
  I64 i=aotc->rip>>AOT_BIN_BLK_BITS,j=(aotc->rip+sizeof(U32))>>AOT_BIN_BLK_BITS;
  U32 *_d;
  CAOTBinBlk *tmpbin;
  if (i!=j)
    for (i=0;i<sizeof(U32);i++)
      AOTStoreCodeU8(cc,d.u8[i]);
  else {
    tmpbin=aotc->bin;
    while (i--)
      if (!(tmpbin=tmpbin->next)) {
	i=aotc->rip>>AOT_BIN_BLK_BITS+1;
	tmpbin=&aotc->bin;
	while (i--) {
	  if (!tmpbin->next)
	    tmpbin->next=CAlloc(sizeof(CAOTBinBlk));
	  tmpbin=tmpbin->next;
	}
	break;
      }
    _d=tmpbin->body+ aotc->rip&(AOT_BIN_BLK_SIZE-1);
    *_d=d;
    aotc->rip+=sizeof(U32);
    if (aotc->lst) {
      if (aotc->lst_col>=24) {
	'\n';
	aotc->lst_col=0;
      }
      "%08X ",d;
      aotc->lst_col+=9;
    }
    if (aotc->rip>aotc->num_bin_U8s)
      aotc->num_bin_U8s=aotc->rip;
  }
}

U0 AOTStoreCodeU64(CCmpCtrl *cc,U64 q)
{
  CAOTCtrl *aotc=cc->aotc;
  I64	i=aotc->rip>>AOT_BIN_BLK_BITS,
	j=(aotc->rip+sizeof(I64))>>AOT_BIN_BLK_BITS, *_q;
  CAOTBinBlk *tmpbin;
  if (i!=j)
    for (i=0;i<sizeof(I64);i++)
      AOTStoreCodeU8(cc,q.u8[i]);
  else {
    tmpbin=aotc->bin;
    while (i--)
      if (!(tmpbin=tmpbin->next)) {
	i=aotc->rip>>AOT_BIN_BLK_BITS+1;
	tmpbin=&aotc->bin;
	while (i--) {
	  if (!tmpbin->next)
	    tmpbin->next=CAlloc(sizeof(CAOTBinBlk));
	  tmpbin=tmpbin->next;
	}
	break;
      }
    _q=tmpbin->body+ aotc->rip&(AOT_BIN_BLK_SIZE-1);
    *_q=q;
    aotc->rip+=sizeof(I64);
    if (aotc->lst) {
      if (aotc->lst_col>=24) {
	'\n';
	aotc->lst_col=0;
      }
      "%016X ",q;
      aotc->lst_col+=17;
    }
    if (aotc->rip>aotc->num_bin_U8s)
      aotc->num_bin_U8s=aotc->rip;
  }
}

// Find the AOT block holding `rip`, using the shared last-block cache.
// The random-access writers used to walk the block list from the head for
// every single byte (O(n^2) over the code blob); FillInShortCalls patches four
// bytes per short call, so this was the dominant bootstrap hotspot.
CAOTBinBlk *AOTBlkForRip(CCmpCtrl *cc,I64 rip)
{
  if (rip<0)
    throw('Compiler');
  CAOTCtrl *aotc=cc->aotc;
  CAOTBinBlk *tmpbin;
  I64 i,idx=rip>>AOT_BIN_BLK_BITS;
  if(aotc->last_bin && aotc->last_bin_idx==idx)
    return aotc->last_bin;
  tmpbin=&aotc->bin;
  i=idx+1; // &bin is one step before block 0
  while(i--) {
    if(!tmpbin->next) {
      tmpbin->next=CAlloc(sizeof(CAOTBinBlk));
      tmpbin->next->next=NULL;
    }
    tmpbin=tmpbin->next;
  }
  aotc->last_bin=tmpbin;
  aotc->last_bin_idx=idx;
  return tmpbin;
}

U0 AOTStoreCodeU8At(CCmpCtrl *cc,I64 rip,...)
{
  CAOTCtrl *aotc=cc->aotc;
  CAOTBinBlk *tmpbin;
  I64 j;
  for (j=0;j<argc;j++) {
    tmpbin=AOTBlkForRip(cc,rip);
    tmpbin->body[rip++ & (AOT_BIN_BLK_SIZE-1)]=argv[j];
  }
  if (rip>aotc->num_bin_U8s)
    aotc->num_bin_U8s=rip;
}
U0 AOTOrBytesU8At(CCmpCtrl *cc,I64 rip,...)
{
  CAOTCtrl *aotc=cc->aotc;
  CAOTBinBlk *tmpbin;
  I64 j;
  for (j=0;j<argc;j++) {
    tmpbin=AOTBlkForRip(cc,rip);
    tmpbin->body[rip++ & (AOT_BIN_BLK_SIZE-1)]|=argv[j];
  }
  if (rip>aotc->num_bin_U8s)
    aotc->num_bin_U8s=rip;
}

U0 AOTAndBytesU8At(CCmpCtrl *cc,I64 rip,...)
{
  CAOTCtrl *aotc=cc->aotc;
  CAOTBinBlk *tmpbin;
  I64 j;
  for (j=0;j<argc;j++) {
    tmpbin=AOTBlkForRip(cc,rip);
    tmpbin->body[rip++ & (AOT_BIN_BLK_SIZE-1)]&=argv[j];
  }
  if (rip>aotc->num_bin_U8s)
    aotc->num_bin_U8s=rip;
}

// Bulk-append cnt bytes to the AOT blob.  One MemCpy per compiled fragment
// replaces the old per-byte/per-U64 AOTStoreCode* loops.
U0 AOTStoreCodeBuf(CCmpCtrl *cc,U8 *src,I64 cnt)
{
  CAOTCtrl *aotc=cc->aotc;
  CAOTBinBlk *tmpbin;
  I64 i,n,off,idx;
  while (cnt) {
    off=aotc->rip&(AOT_BIN_BLK_SIZE-1);
    idx=aotc->rip>>AOT_BIN_BLK_BITS;
    if (aotc->last_bin && aotc->last_bin_idx==idx)
      tmpbin=aotc->last_bin;
    else {
      tmpbin=aotc->bin;
      i=idx;
      while (i--) {
        if (!tmpbin->next)
          tmpbin->next=CAlloc(sizeof(CAOTBinBlk));
        tmpbin=tmpbin->next;
      }
      aotc->last_bin=tmpbin;
      aotc->last_bin_idx=idx;
    }
    n=AOT_BIN_BLK_SIZE-off;
    if (n>cnt) n=cnt;
    MemCpy(tmpbin->body+off,src,n);
    src+=n;
    aotc->rip+=n;
    cnt-=n;
  }
  if (aotc->rip>aotc->num_bin_U8s)
    aotc->num_bin_U8s=aotc->rip;
}

// Keep AOT executable code (kind=1) and writable globals/statics (kind=2) on
// disjoint 4 KiB pages so stores to globals never invalidate code pages (both
// host I-cache snoops and QEMU SMC TB invalidations).
U0 AOTSwitchSection(CCmpCtrl *cc,I64 kind)
{
#ifndef TARGET_WASM
  CAOTCtrl *aotc=cc->aotc;
  if (aotc->section_kind && aotc->section_kind!=kind) {
    while (aotc->rip&7)
      AOTStoreCodeU8(cc,0);
    while (aotc->rip&4095)
      AOTStoreCodeU64(cc,0);
  }
#ifdef TARGET_E2K
  // Each function and IET_MAIN thunk starts here. The loader page-aligns
  // the image; AIR uses the resulting RIP modulo 4096 for internal labels
  // and return PCs. Avoid the non-AAU CODE_PLACEMENT ranges (MCST 146897,
  // Linux arch/e2k/net/bpf_jit_comp_lib.h) without padding every entry to 4K.
  if (kind==1) {
    I64 off;
    while (aotc->rip&7)
      AOTStoreCodeU8(cc,0);
    off=aotc->rip&4095;
    if (off>=0xDC0 && off<0xE00)
      while ((aotc->rip&4095)<0xE00)
        AOTStoreCodeU64(cc,0);
    if (off>=0xEE0)
      while (aotc->rip&4095)
        AOTStoreCodeU64(cc,0);
  }
#endif
  aotc->section_kind=kind;
#endif
}
