// Tinkwanios compatibility utilities: MD5 hashing and hosted system/heap reports.
// Adapted from Tinkwanios Adam/Opt/Utils/MD5.HC and Reports.HC at bbdf1b8c;
// see LICENSE.Tinkwanios.

U32 md5_shift_rounds[64]={
  7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
  5, 9,14,20,5, 9,14,20,5, 9,14,20,5, 9,14,20,
  4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
  6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
};

U32 md5_constants[64]={
  0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,
  0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
  0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,
  0x6b901122,0xfd987193,0xa679438e,0x49b40821,
  0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,
  0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
  0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,
  0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
  0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,
  0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
  0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,
  0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
  0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,
  0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
  0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,
  0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391
};

U32 Md5LeftRotate(U32 x,U32 y)
{
  U32 steps=y%32;
  return x<<steps | x>>(32-steps);
}

U0 Md5ProcessBlock(U8 *block,U32 *a,U32 *b,U32 *c,U32 *d)
{//Process one 64-byte MD5 block using explicit little-endian loads for s390x safety.
  U32 words[16],f,g,i,xa=*a,xb=*b,xc=*c,xd=*d;
  for (i=0;i<16;i++)
    words[i]=block[i*4] | block[i*4+1]<<8 | block[i*4+2]<<16 | block[i*4+3]<<24;
  for (i=0;i<64;i++) {
    if (i<16) {
      f=xb&xc | ~xb&xd;
      g=i;
    } else if (i<32) {
      f=xd&xb | ~xd&xc;
      g=(i*5+1)%16;
    } else if (i<48) {
      f=xb^xc^xd;
      g=(i*3+5)%16;
    } else {
      f=xc^(xb|~xd);
      g=i*7%16;
    }
    f+=xa+md5_constants[i]+words[g];
    xa=xd;
    xd=xc;
    xc=xb;
    xb+=Md5LeftRotate(f,md5_shift_rounds[i]);
  }
  *a+=xa;
  *b+=xb;
  *c+=xc;
  *d+=xd;
}

U0 Md5PrintWord(U32 part)
{
  "%02x%02x%02x%02x",part&255,(part>>8)&255,(part>>16)&255,(part>>24)&255;
}

#help_index "Hashing"
public U0 md5buf(U8 *bytes,I64 len,U8 **res=NULL)
{//Compute MD5 sum of a raw byte buffer.
  U8 *msg;
  I64 i,msg_len;
  U64 bit_len;
  U32 a,b,c,d;
  if (res) *res=NULL;
  if (len<0) return;
  msg_len=56-len%64;
  if (msg_len<1)
    msg_len+=64;
  msg_len+=len+8;
  msg=CAlloc(msg_len);
  if (!msg) return;
  if (bytes && len>0)
    MemCpy(msg,bytes,len);
  msg[len]=0x80;
  bit_len=len(U64)<<3;
  for (i=0;i<8;i++)
    msg[msg_len-8+i]=(bit_len>>(i*8))&255;
  a=0x67452301;
  b=0xefcdab89;
  c=0x98badcfe;
  d=0x10325476;
  for (i=0;i<msg_len;i+=64)
    Md5ProcessBlock(msg+i,&a,&b,&c,&d);
  if (!res) {
    Md5PrintWord(a);
    Md5PrintWord(b);
    Md5PrintWord(c);
    Md5PrintWord(d);
    "\n";
  } else {
    *res=MStrPrint("%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
	  a&255,(a>>8)&255,(a>>16)&255,(a>>24)&255,
	  b&255,(b>>8)&255,(b>>16)&255,(b>>24)&255,
	  c&255,(c>>8)&255,(c>>16)&255,(c>>24)&255,
	  d&255,(d>>8)&255,(d>>16)&255,(d>>24)&255);
  }
  Free(msg);
}

#help_index "Debugging/Heap;Memory/Debugging"
#define HL_CALLER_DEPTH 2

class CHeapLogEntry
{
  CHeapLogEntry *next;
  I64 size,cnt;
  U8 *caller[HL_CALLER_DEPTH];
};

class CHeapLogAddrEntry
{
  CHeapLogAddrEntry *next;
  U8 *addr;
  I64 size;
  U8 *caller[HL_CALLER_DEPTH];
};

CTask *heaplog_task_watched;
CHeapCtrl *heaplog_hc_watched;

public Bool HeapLog(Bool val=ON,CTask *task=NULL)
{//Select a task heap for HeapLogSizeRep()/HeapLogAddrRep().
  if (val) {
    if (Bt(&sys_semas[SEMA_HEAPLOG_ACTIVE],0)) {
      "HeapLog Already Active\n";
      return TRUE;
    }
    if (!task) task=Fs;
    if (TaskValidate(task)) {
      heaplog_task_watched=task;
      heaplog_hc_watched=task->data_heap;
    } else {
      heaplog_task_watched=NULL;
      heaplog_hc_watched=task;
    }
    LBts(&sys_semas[SEMA_HEAPLOG_ACTIVE],0);
    return FALSE;
  }
  if (!LBtr(&sys_semas[SEMA_HEAPLOG_ACTIVE],0)) {
    "HeapLog Not Active\n";
    return FALSE;
  }
  heaplog_task_watched=NULL;
  heaplog_hc_watched=NULL;
  return TRUE;
}

CHeapCtrl *HeapLogGetWatched()
{//Validate watched task before dereferencing its CHeapCtrl to prevent UAF after exit.
  if (!Bt(&sys_semas[SEMA_HEAPLOG_ACTIVE],0) || !heaplog_hc_watched)
    return NULL;
  if (heaplog_task_watched &&
        (!TaskValidate(heaplog_task_watched) ||
         heaplog_task_watched->data_heap!=heaplog_hc_watched)) {
    HeapLog(OFF);
    return NULL;
  }
  return heaplog_hc_watched;
}

CHeapLogEntry *HeapLogCollect(CHeapCtrl *hc,CHeapCtrl *scratch,I64 *_total)
{//Snapshot live allocations using Aiwnios per-arena arena_lock bits (c/mem.c).
  CHeapCtrlArena *arena;
  CMemUsed *used,*head;
  CHeapLogEntry *lst=NULL,*e;
  I64 a,total=0;
  Bool found,oom=FALSE;
  for (a=0;a<16 && !oom;a++) {
    // Match c/mem.c PickArenaMT(): hold bit a of hc->arena_lock while walking used_mem.
    while (LBts(&hc->arena_lock,a))
      PAUSE
    arena=&hc->arenas[a];
    head=&arena->used_mem;
    used=head->next;
    while (used!=head) {
      total+=used->size;
      found=FALSE;
      e=lst;
      while (e && !found) {
	if (e->size==used->size &&
	      e->caller[0]==used->caller1 && e->caller[1]==used->caller2) {
	  e->cnt++;
	  found=TRUE;
	}
	e=e->next;
      }
      if (!found) {
	e=MAlloc(sizeof(CHeapLogEntry),scratch);
	if (!e) {
	  oom=TRUE;
	  break;
	}
	e->size=used->size;
	e->cnt=1;
	e->caller[0]=used->caller1;
	e->caller[1]=used->caller2;
	e->next=lst;
	lst=e;
      }
      used=used->next;
    }
    LBtr(&hc->arena_lock,a);
  }
  *_total=total;
  return lst;
}

public U0 HeapLogSizeRep(Bool leave_it=OFF)
{//Report live allocations on the watched heap grouped by size and callers.
  CHeapCtrl *hc=HeapLogGetWatched,*scratch,*old;
  CHeapLogEntry *lst,*e;
  CDoc *doc;
  I64 i,total=0;
  if (!hc) {
    "HeapLog Not Active\n";
    return;
  }
  old=Fs->data_heap;
  scratch=HeapCtrlInit(NULL,Fs,0);
  if (!scratch) return;
  doc=DocNew;
  Fs->data_heap=scratch;
  lst=HeapLogCollect(hc,scratch,&total);
  Fs->data_heap=old;
  DocPrint(doc,"$$WW,0$$");
  e=lst;
  while (e) {
    DocPrint(doc,"%08X*%08X=%08X",e->size,e->cnt,e->size*e->cnt);
    for (i=0;i<HL_CALLER_DEPTH;i++)
      DocPrint(doc,"%P",e->caller[i]);
    DocPrint(doc,"\n");
    e=e->next;
  }
  DocPrint(doc,"\n$$LTRED$$Total:%08X$$FG$$\n",total);
  if (DocPut(Fs))
    DocInsDoc(DocPut(Fs),doc);
  else
    DocDump(doc);
  DocDel(doc);
  HeapCtrlDel(scratch);
  if (!leave_it)
    HeapLog(OFF);
}

public U0 HeapLogAddrRep(Bool leave_it=OFF)
{//Report live allocations on the watched heap by address.
  CHeapCtrl *hc=HeapLogGetWatched,*scratch,*old;
  CHeapCtrlArena *arena;
  CMemUsed *used,*head;
  CHeapLogAddrEntry *lst=NULL,*e;
  CDoc *doc;
  I64 a,total=0;
  Bool oom=FALSE;
  if (!hc) {
    "HeapLog Not Active\n";
    return;
  }
  old=Fs->data_heap;
  scratch=HeapCtrlInit(NULL,Fs,0);
  if (!scratch) return;
  // Snapshot into scratch while holding arena_lock so DocPrint/%P never runs
  // with an arena lock held.
  Fs->data_heap=scratch;
  for (a=0;a<16 && !oom;a++) {
    while (LBts(&hc->arena_lock,a))
      PAUSE
    arena=&hc->arenas[a];
    head=&arena->used_mem;
    used=head->next;
    while (used!=head) {
      e=MAlloc(sizeof(CHeapLogAddrEntry),scratch);
      if (!e) {
	oom=TRUE;
	break;
      }
      e->addr=(used+1)(U8 *);
      e->size=used->size;
      e->caller[0]=used->caller1;
      e->caller[1]=used->caller2;
      e->next=lst;
      lst=e;
      total+=used->size;
      used=used->next;
    }
    LBtr(&hc->arena_lock,a);
  }
  Fs->data_heap=old;
  doc=DocNew;
  DocPrint(doc,"$$WW,0$$");
  e=lst;
  while (e) {
    DocPrint(doc,"$$PURPLE$$%08X$$FG$$%08X%P%P\n",
	  e->size,e->addr,e->caller[0],e->caller[1]);
    e=e->next;
  }
  DocPrint(doc,"\n$$LTRED$$Total:%08X$$FG$$\n",total);
  if (DocPut(Fs))
    DocInsDoc(DocPut(Fs),doc);
  else
    DocDump(doc);
  DocDel(doc);
  HeapCtrlDel(scratch);
  if (!leave_it)
    HeapLog(OFF);
}

#help_index "Memory/Info;Info"
U0 MemRepTask(CTask *task,I64 indent)
{
  CTask *task1;
  CHeapCtrl *ch=task->code_heap,*dh=task->data_heap;
  I64 c_a=0,c_u=0,d_a=0,d_u=0;
  if (ch) { c_a=ch->alloced_u8s; c_u=ch->used_u8s; }
  if (dh) { d_a=dh->alloced_u8s; d_u=dh->used_u8s; }
  "%h*c$$MA,T=\"%08X\",LM=\"Kill(0x%X);\n\"$$ code:%08X/%08X data:%08X/%08X "
  "$$TX,\"%$$Q...\",SCX=16$$\n",
	indent,CH_SPACE,task,task,c_u,c_a,d_u,d_a,task->task_title;
  task1=task->next_child_task;
  while (task1!=(&task->next_child_task)(U8 *)
	-offset(CTask.next_sibling_task)) {
    MemRepTask(task1,indent+2);
    task1=task1->next_sibling_task;
  }
}

public U0 MemRep()
{//Report per-task code and data heap usage across all cores.
  CCPU *c;
  I64 i,bl=BreakLock;
  "$$WW,0$$$$LTBLUE$$Task Heaps$$FG$$ (used/alloced)\n";
  for (i=0;i<mp_cnt;i++) {
    c=&cpu_structs[i];
    "$$PURPLE$$CPU%02X$$FG$$\n",i;
    MemRepTask(c->seth_task,2);
  }
  if (bl) BreakUnlock;
}

#help_index "Info"
U0 NoHostHardware(U8 *what)
{//Shared diagnostic for bare-metal reports unavailable in a hosted runtime.
  "$$LTRED$$%s$$FG$$ is not available in hosted Aiwnios: it reads bare-metal hardware.\n",what;
}

public U0 SysRepLite()   {NoHostHardware("SysRepLite");}
public U0 BIOSRep()      {NoHostHardware("BIOSRep");}
public U0 PCIRep()       {NoHostHardware("PCIRep");}
public U0 MemBIOSRep()   {NoHostHardware("MemBIOSRep");}
public U0 MemPageRep()   {NoHostHardware("MemPageRep");}

public I64 DskChk(U8 drv_let=0,Bool fix=FALSE,Bool confirm=TRUE)
{
  drv_let; fix; confirm;
  NoHostHardware("DskChk");
  return 0;
}

public U0 DskView(U8 drv_let=0)
{
  drv_let;
  NoHostHardware("DskView");
}

public U0 DrvView(U8 drv_let=0)
{
  drv_let;
  NoHostHardware("DrvView");
}

public I64 ATARep(Bool pmt=TRUE,Bool just_ide=FALSE,CATARep **_head=NULL)
{
  pmt; just_ide;
  if (_head) *_head=NULL;
  NoHostHardware("ATARep");
  return 0;
}

public I64 DrvUnused(U8 drv_let=0)
{
  drv_let;
  NoHostHardware("DrvUnused");
  return 0;
}
#help_index ""
