I64 HasLower(U8 *src)
{
  I64 ch;
  while (ch=*src++)
    if ('a'<=ch<='z')
      return TRUE;
  return FALSE;
}

U0 HashFunSegFind(CHashTable *h,U8 *addr,
	Bool *_has_lower,U64 *_best,CHash **_res)
{
  Bool *has_lower=*_has_lower;
  CHashExport *tmpex;
  U64 i,j,best=*_best;
  CHash *res=*_res;
  for (i=0;i<=h->mask;i++) {
    tmpex=h->body[i];
    while (tmpex) {
      j=0;
      if (tmpex->type&HTT_FUN) {
	if (!Bt(&tmpex(CHashFun *)->flags,Cf_EXTERN) &&
	      !Bt(&tmpex(CHashFun *)->flags,Ff_INTERNAL))
	  j=tmpex(CHashFun *)->exe_addr;
      } else if (tmpex->type&HTT_EXPORT_SYS_SYM)
	j=tmpex->val;
      if (j) {
	j=addr(I64)-j;
	if (0<=j<=best) {
	  if (tmpex->type&HTT_EXPORT_SYS_SYM) {
	    if (j<best || j==best && !has_lower) {
	      has_lower=HasLower(tmpex->str);
	      best=j;
	      res=tmpex;
	    }
	  } else if (tmpex->type&HTT_FUN) {
	    if (j<best || j==best &&
		  (res && res->type&HTT_EXPORT_SYS_SYM||!has_lower)) {
	      has_lower=HasLower(tmpex->str);
	      best=j;
	      res=tmpex;
	    }
	  }
	}
      }
      tmpex=tmpex->next;
    }
  }
  *_has_lower=has_lower;
  *_best=best;
  *_res =res;
}

CHash *FunSegFind(U8 *addr,I64 *_offset)
{//See $LK,"Hash",A="HI:Hash"$.
  CHash *res=NULL;
  Bool has_lower=FALSE;
  CTask *task;
  CHashTable *h;
  CCPU *c;
  U64 i,best=0xFFFF;
  U8 *t_entry=NULL;
  I64 t_off=0;
  // Map interior PCs of promoted Tier 1/2/3 JIT bodies back to their canonical
  // CHashFun.exe_addr so CallerRep/SrcEdLink resolve promoted frames accurately.
  if (CL_TierLookup(addr,&t_entry,&t_off,NULL)>=1 && t_entry)
    addr=t_entry;
  else
    t_entry=NULL;
  if (IsDbgMode)
    for (i=0;i<mp_cnt;i++) {
      c=&cpu_structs[i];
      task=c->seth_task;
      do {
	if (!TaskValidate(task)) goto fs_abort_task;
	h=task->hash_table;
	while (h) {
	  HashFunSegFind(h,addr,&has_lower,&best,&res);
    h=h->next;
	}
	task=task->next_task;
      } while (task!=c->seth_task);
fs_abort_task:;
    }
  else {
    h=Fs->hash_table;
    while (h) {
      HashFunSegFind(h,addr,&has_lower,&best,&res);
      h=h->next;
    }
  }
  if (t_entry && res)
    *_offset=t_off;
  else
    *_offset=best;
  return res;
}

U0 FunSegCacheAdd(CHash *tmps,U8 *addr)
{
  I64 i;
  CDbgInfo *dbg_info;
  CFunSegCache *tmpfsc;
  // Cache export-sys-syms too: backtraces print C functions (PrintWarn,
  // Caller, ...) and those have no dbg_info, so they previously fell through
  // to the full HashFunSegFind scan on every single lookup.
  if (tmps && (tmps->type&HTT_FUN || tmps->type&HTT_EXPORT_SYS_SYM)) {
    // Index by address, not round-robin: backtraces resolve the same handful
    // of addresses repeatedly, so an address-indexed slot hits instead of
    // being evicted after every 256 lookups.
    lock i=(addr(I64)>>6)&(FUN_SEG_CACHE_SIZE-4);
    // 4-way set-associative: address-indexed sets avoid the round-robin
    // eviction storm, and the 4 ways absorb collisions between hot functions.
    I64 k,best_k=0;
    F64 oldest=1e300;
    for (k=0;k<4;k++) {
      tmpfsc=&dbg.fun_seg_cache[i+k];
      if (!tmpfsc->str[0]) { best_k=k; break; }
      if (tmpfsc->time_stamp<oldest) { oldest=tmpfsc->time_stamp; best_k=k; }
    }
    tmpfsc=&dbg.fun_seg_cache[i+best_k];
    if (tmps->type&HTT_FUN && (dbg_info=tmps(CHashFun *)->dbg_info)) {
      tmpfsc->base=dbg_info->body[0];
      if (addr<tmpfsc->base)
	tmpfsc->base=addr;
      tmpfsc->limit=dbg_info->body[dbg_info->max_line+1-dbg_info->min_line];
      if (addr>=tmpfsc->limit)
	tmpfsc->limit=addr+1;
    } else {
      // No line table: cache this exact address only.
      tmpfsc->base=addr;
      tmpfsc->limit=addr+1;
    }
    i=MinI64(StrLen(tmps->str),FUN_SEG_CACHE_STR_LEN-1);
    MemCpy(tmpfsc->str,tmps->str,i);
    tmpfsc->str[i]=0;
    tmpfsc->time_stamp=tS;
  }
}

U8 *FunSegCacheFind(U8 *addr,I64 *_offset)
{
  I64 i;
  F64 timeout;
  CFunSegCache *tmpfsc=dbg.fun_seg_cache;
  /*if (addr==SYS_IDLE_PT) { TODO wut is this?
    *_offset=0;
    return "SYS_IDLE_PT";
  } else */ {
    // Entries were stamped with tS (now) but required time_stamp > tS+8.0,
    // so the cache could NEVER hit and every lookup fell through to the
    // full HashFunSegFind bucket walk.  Accept entries from the last 8s.
    timeout=tS-8.0;
    // O(1) direct lookup in the address-indexed slot (the old code linearly
    // scanned every slot for every address).
    I64 k,slot=(addr(I64)>>6)&(FUN_SEG_CACHE_SIZE-4);
    for (k=0;k<4;k++) {
      tmpfsc=&dbg.fun_seg_cache[slot+k];
      if (tmpfsc->base<=addr<tmpfsc->limit &&
	    tmpfsc->time_stamp>timeout) {
	*_offset=addr-tmpfsc->base;
	// A cache slot can hold an empty name (e.g. an export whose str was
	// recycled).  Returning it made %P print a bare "&" / "." instead of
	// a usable symbol.  Fall through to the full lookup instead.
	if(tmpfsc->str[0])
	  return tmpfsc->str;
      }
    }
    return NULL;
  }
}

U0 StrPrintFunSeg(U8 *buf,I64 addr,I64 field_len,I64 flags)
{
  I64 _offset;
  CHashExport *tmpex;
  U8 *str,*str2;
  Bool is_fun=FALSE;
  if (!(flags&PRTF_TRUNCATE))
    field_len=0;
  if (addr) {
    if (str=FunSegCacheFind(addr,&_offset)) {
      if (1 /*addr!=SYS_IDLE_PT*/ ) //TODO restroe?
  is_fun=TRUE;
    } else  {
      if (tmpex=FunSegFind(addr,&_offset)) {
	if (tmpex->type&HTT_FUN)
	  is_fun=TRUE;
	FunSegCacheAdd(tmpex,addr);
	str=tmpex->str;
      }
    }
    // An empty symbol is not a name: print the hex address below rather than
    // a bare "&" (or "." in the comma form).
    if (str && *str) {
      if (_offset>0xFFFF) _offset=0xFFFF;
      if (flags&PRTF_COMMA) {
	if (is_fun) {
	  str2=MStrPrint("&%s",str);
	  if (!field_len)
	    StrCpy(buf,str2);
	  else if (flags&PRTF_LEFT_JUSTIFY && StrLen(str2)<field_len)
	    StrCpy(buf,str2);
	  else
	    StrPrint(buf,"%*ts",field_len,str2);
	  Free(str2);
	} else {
	  if (!field_len)
	    StrCpy(buf,str);
	  else if (flags&PRTF_LEFT_JUSTIFY && StrLen(str)<field_len)
	    StrCpy(buf,str);
	  else
	    StrPrint(buf,"%*ts",field_len,str);
	}
      } else {
	if (is_fun) {
	  str2=MStrPrint("&%s",str);
	  if (field_len && field_len>7) {
	    if (flags&PRTF_LEFT_JUSTIFY && StrLen(str2)<field_len-7)
	      StrPrint(buf,"%s+0x%04X",str2,_offset);
	    else
	      StrPrint(buf,"%*ts+0x%04X",field_len-7,str2,_offset);
	  } else
	    StrPrint(buf,"%s+0x%04X",str2,_offset);
	  Free(str2);
	} else {
	  if (field_len && field_len>7) {
	    if (flags&PRTF_LEFT_JUSTIFY && StrLen(str)<field_len-7)
	      StrPrint(buf,"%s+0x%04X",str,_offset);
	    else
	      StrPrint(buf,"%*ts+0x%04X",field_len-7,str,_offset);
	  } else
	    StrPrint(buf,"%s+0x%04X",str,_offset);
	}
      }
      return;
    }
  }
  if (flags&PRTF_COMMA)
    StrCpy(buf,".");
  else if (flags&PRTF_TRUNCATE && field_len)
    StrPrint(buf,"%*tX",field_len,addr);
  else
    StrPrint(buf,"%X",addr);
}

I64 SrcLineNum(U8 *addr,I64 cnt=1)
{//linenum for src of addr.
  CHashSrcSym *tmph;
  I64 cur_line,first_line,last_line,num_lines,_offset;
  CDbgInfo *dbg_info;
  U64 *body; //Changed by nroot to be U64
  U8 *src,*src2;
  I64 best_dist=I64_MAX,best_ln;
  if (tmph=FunSegFind(addr,&_offset)) {
    if (tmph->type&(HTT_FUN|HTT_EXPORT_SYS_SYM)) {
      if (dbg_info=tmph->dbg_info) {
	num_lines=dbg_info->max_line-dbg_info->min_line+1;
	body=dbg_info->body;

	cur_line=0;
	best_ln=0;
        while(cur_line<num_lines) {
	  if(body[cur_line])
	    if(AbsI64(addr-body[cur_line])<best_dist) 
	      best_dist=AbsI64(addr-body[cur_line]),best_ln=cur_line;
	  cur_line++;
	}

	return best_ln+dbg_info->min_line;

      } else if (tmph->src_link) {
	src =StrNew(tmph->src_link);
	src2=StrNew(tmph->src_link);
	StrLastRem(src,",",src2);
	cur_line=Str2I64(src2);
	Free(src);
	Free(src2);
	return cur_line;
      }
    }
  }
  return -1;
}

U8 *SrcFileName(U8 *addr,I64 cnt=1,CTask *mem_task=NULL)
{//MAlloc filename for src of addr.
  CHashSrcSym *tmph;
  I64 i,j,ii,_offset,best=NULL,d,best_d;
  U64 *body;
  CDbgInfo *dbg_info;
  U8 *src;
  if ((tmph=FunSegFind(addr,&_offset)) &&
	tmph->type&(HTT_FUN|HTT_EXPORT_SYS_SYM)) {
    if (dbg_info=tmph->dbg_info) {
      j=dbg_info->max_line-dbg_info->min_line+1;
      body=dbg_info->body;
      best_d=I64_MAX;
      for (i=0;i<j;i++) {
	if (0<body[i]<=addr<body[i]+cnt) {
	  ii=i+1;
	  while (ii<j && !body[ii])
	    ii++;
	  if (body[ii] && addr<body[ii]) {
	    d=addr-body[i];
	    if (d<best_d) {
	      best_d=d;
	      best=tmph->src_link;
	    }
	  }
	}
      }
    } else
      best=tmph->src_link;
  }
  if (best) {
    src=StrNew(best,mem_task);
    StrFirstRem(src,":");
    StrLastRem(src,",");
    return src;
  } else
    return NULL;
}

U8 *SrcEdLink(U8 *addr,I64 cnt=1,CTask *mem_task=NULL)
{//MAlloc file,line link to src of addr.
  U8 *filename,*st,*st2;
  I64 linenum;
  if (filename=SrcFileName(addr,cnt)) {
    linenum=SrcLineNum(addr,cnt);
    if (linenum<1)
      linenum=1;
    st2=MStrPrint("FL:%s,%d",filename,linenum);
    Free(filename);
    st=StrNew(st2,mem_task);
    Free(st2);
    return st;
  }
  return NULL;
}

Bool PutSrcLink(U8 *addr,I64 cnt=1,U8 *buf=NULL)
{//Put to StdOut a $LK,"DolDoc",A="FI:::/Doc/DolDocOverview.DD"$ file,line link to src of addr.
  U8 *src;
  if (src=SrcEdLink(addr,cnt)) {
    if (buf)
      StrPrint(buf,"$$LK,\"%p\",A=\"%s\"$$",addr,src);
    else
      "$$LK,\"%p\",A=\"%s\"$$",addr,src;
    Free(src);
    return TRUE;
  } else if (buf)
    *buf=0;
  return FALSE;
}
Bool Man(U8 *st,I64 edf_dof_flags=0)
{//Owner's manual for symbol.  Edit src code for symbol.
  Bool res=FALSE;
  U8 **st2;
  CHashSrcSym *tmph;
  if (IsRaw) {
    if ((tmph=HashFind(st,Fs->hash_table,HTG_SRC_SYM)) && tmph->src_link)
      res=EdLiteFileLine(tmph->src_link,edf_dof_flags);
  } else {
    st2=MStrPrint("MN:%s",st);
    res=Ed(st2,edf_dof_flags);
    Free(st2);
  }
  return res;
}
