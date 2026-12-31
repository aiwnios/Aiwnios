// Read or write up to one word of packed bits, with LSB-first numbering.
// On big-endian targets, flip byte lanes within each 64-bit word (^7) so bit 0
// addresses the LSB of an I64/U64 bitfield storage word, matching little-endian.
public U64 BitFieldGet(U8 *p,I64 bit_offset,I64 width)
{
  U64 result=0;
  I64 i,bit,byte_idx;
  if (bit_offset<0 || bit_offset>0x7FFFFFFFFFFFFFC0 || width<1 || width>64)
    throw('Bounds');
  for (i=0;i<width;i++) {
    bit=bit_offset+i;
#ifdef TARGET_BIG_ENDIAN
    byte_idx=(bit>>3)^7;
#else
    byte_idx=bit>>3;
#endif
    if (p[byte_idx]&(1<<(bit&7)))
      result|=1(U64)<<i;
  }
  return result;
}

public U0 BitFieldSet(U8 *p,I64 bit_offset,I64 width,U64 value)
{
  I64 i,bit,byte_idx,mask;
  if (bit_offset<0 || bit_offset>0x7FFFFFFFFFFFFFC0 || width<1 || width>64)
    throw('Bounds');
  for (i=0;i<width;i++) {
    bit=bit_offset+i;
#ifdef TARGET_BIG_ENDIAN
    byte_idx=(bit>>3)^7;
#else
    byte_idx=bit>>3;
#endif
    mask=1<<(bit&7);
    if ((value>>i)&1)
      p[byte_idx]|=mask;
    else
      p[byte_idx]&=~mask;
  }
}

// Compiler-generated access uses the declared storage size, with one
// load/store and no dependency on the layout of CMemberLst in the host.
public I64 AiwnBitMember(U8 *p,I64 layout,I64 store,I64 value)
{
  I64 width=layout&255,off=(layout>>8)&255,size=layout>>24;
  U64 word,mask=~0(U64),result,sign;
  switch (size) {
    case 1: word=*p; break;
    case 2: word=*p(U16 *); break;
    case 4: word=*p(U32 *); break;
    case 8: word=*p(U64 *); break;
    default: throw('Bounds');
  }
  if (width<64)
    mask=(1(U64)<<width)-1;
  if (store) {
    result=value&mask;
    word=(word&~(mask<<off))|(result<<off);
    switch (size) {
      case 1: *p=word; break;
      case 2: *p(U16 *)=word; break;
      case 4: *p(U32 *)=word; break;
      case 8: *p(U64 *)=word; break;
    }
  } else
    result=(word>>off)&mask;
  if (layout&0x10000) {
    sign=1(U64)<<(width-1);
    result=(result^sign)-sign;
  }
  return result;
}

Bool LBEqu(U8 *ptr,I64 bit,Bool b) {
  if(b)
    return LBts(ptr,bit);
  return LBtr(ptr,bit);
}

U16 EndianU16(U16 d)
{//Swap big<-->little endian.
  I64 res=0;
  res.u8[1]=d.u8[0];
  res.u8[0]=d.u8[1];
  return res;
}

U32 EndianU32(U32 d)
{//Swap big<-->little endian.
  I64 res=0;
  res.u8[3]=d.u8[0];
  res.u8[2]=d.u8[1];
  res.u8[1]=d.u8[2];
  res.u8[0]=d.u8[3];
  return res;
}

I64 EndianI64(I64 d)
{//Swap big<-->little endian.
  U64 res;
  res.u8[7]=d.u8[0];
  res.u8[6]=d.u8[1];
  res.u8[5]=d.u8[2];
  res.u8[4]=d.u8[3];
  res.u8[3]=d.u8[4];
  res.u8[2]=d.u8[5];
  res.u8[1]=d.u8[6];
  res.u8[0]=d.u8[7];
  return res;
}

U8 *EMemCpy(U8 *dst,U8 *src,I64 cnt)
{//Copy low `cnt` bytes of a 64-bit scalar (`src`) into `dst` in host-endian order.
#ifdef TARGET_BIG_ENDIAN
  if (0<cnt<8)
    return MemCpy(dst,src(U8 *)+(8-cnt),cnt);
#endif
  return MemCpy(dst,src,cnt);
}

I64 BCnt(I64 d)
{//Count set bits in I64.
  I64 res=0,i;
  for (i=0;i<8;i++)
    res+=set_bits_table[d.u8[i]];
  return res;
}

F64 tS()
{//Time since boot in seconds as a float.
  return __GetTicksHP/1000000.;
}

Bool Blink(F64 Hz=2.5)
{//Return TRUE, then FALSE, then TRUE at given frequency.
  if (!Hz) return 0;
  return ToI64(cnts.jiffies*2*Hz/JIFFY_FREQ)&1;
}

U0 SleepUntil(I64 wake_jiffy)
{//Not for power-saving.  It is to make a program pause without hogging the CPU.
  Bool old_idle=LBts(&(Fs->task_flags),TASKf_IDLE);
  Fs->wake_jiffy=wake_jiffy;
  Yield;
  if(old_idle)
    LBts(&(Fs->task_flags),TASKf_IDLE);
  else
    LBtr(&(Fs->task_flags),TASKf_IDLE);
}

U0 Sleep(I64 mS)
{//Not for power-saving.  It is to make a program pause without hogging the CPU.
  Bool old_idle=LBts(&(Fs->task_flags),TASKf_IDLE);
  if (!mS)
    Yield;
  Fs->wake_jiffy=__GetTicks+mS;
  Yield;
  if(old_idle)
    LBts(&(Fs->task_flags),TASKf_IDLE);
  else
    LBtr(&(Fs->task_flags),TASKf_IDLE);
}

F64 Ona2Freq(I8 ona)
{//Ona to freq. Ona=60 is 440.0Hz.
  if (!ona)
    return 0;
  else
    return 440.0/32*Pow(2.0,ona/12.0);
}

I8 Freq2Ona(F64 freq)
{//Freq to Ona. 440.0Hz is Ona=60.
  if (freq>0)
    return ClampI64(12*Log2(32.0/440.0*freq),1,I8_MAX);
  else
    return 0;
}

U0 Snd(I8 ona=0)
{//Play ona, a piano key num. 0 means rest.
  SndFreq(Ona2Freq(ona));
}

Bool ScrnCast(Bool val=ON,Bool just_audio=FALSE,U8 *print_fmt="T:/Video/%X.GR")
{//WinMgr saves GR files to a dir.
  Bool old_val;
  scrncast.just_audio=just_audio;
  if (val) {
    if (!(old_val=LBtr(&scrncast.record,0))) {
      Free(scrncast.print_fmt);
      scrncast.print_fmt=StrNew(print_fmt,adam_task);
      scrncast.t0_now=Now;
      scrncast.snd_head.tS=scrncast.t0_tS=tS;
      scrncast.snd_head.ona=scrncast.ona;
      LBts(&scrncast.record,0);
    }
  } else
    old_val=LBtr(&scrncast.record,0);
  Snd;
  return old_val;
}

U0 SndRst()
{//Fix stuck sound.
  Snd;
}

U0 Beep(I8 ona=62,Bool busy=FALSE)
{//Make beep at given ona freq.
  Snd(ona);
  Sleep(500);
  Snd;
  Sleep(200);
}

Bool Mute(Bool val)
{//Turn-off sound.
  Bool res=FALSE;
  /* TODO RESTORE
  if (val) {
    Snd;
    res=LBts(&sys_semas[SEMA_MUTE],0);
  } else
    res=LBtr(&sys_semas[SEMA_MUTE],0);
  */
  return res;
}

Bool IsMute()
{//Return is-mute flag.
  //return Bt(&sys_semas[SEMA_MUTE],0);
  return 0; //TODO RESTORE
}

Bool Silent(Bool val=ON)
{//Turn-off StdOut console text. (Not sound.)
  return LBEqu(&(Fs->display_flags),DISPLAYf_SILENT,val);
}

Bool IsSilent()
{//Return StdOut turned-off?
  return Bt(&(Fs->display_flags),DISPLAYf_SILENT);
}

Bool SysDbg(Bool val)
{//Set SysDbg bit you can use while debugging.
  //return LBEqu(&sys_semas[SEMA_DEBUG],0,val);
  return 0; //TODO RESTORE
}

Bool IsSysDbg()
{//Return SysDbg bit.
  //return Bt(&sys_semas[SEMA_DEBUG],0);
  return 0; //TODO RESTORE
}

Bool Raw(Bool val)
{//Set to direct scrn, BLACK & WHITE, non-windowed output mode.
  return 0; //TODO RESTORE
  /*if (!val)
    VGAFlush;
  return !LBEqu(&(Fs->display_flags),DISPLAYf_NOT_RAW,!val);
  */
}

Bool IsRaw()
{//Are we in BLACK & WHITE raw scrn mode?
  return IsCmdLineMode;//return !Bt(&(Fs->display_flags),DISPLAYf_NOT_RAW); TODO RESTORE
}

Bool SingleUser(Bool val)
{//Set single-user mode.
  return 0;//LBEqu(&sys_semas[SEMA_SINGLE_USER],0,val); TODO RESTORE
}

Bool IsSingleUser()
{//Return single-user mode.
  return 0; //TODO RESTORE
}

Bool DbgMode(Bool val)
{//Set dbg-mode.
  return 0; //TODO RESTORE
}

Bool IsDbgMode()
{
  return 0; //TODO RESTORE
}

U0 ProgressBarsRst(U8 *path=NULL)
{//Reset all progress bars to zero.
  ProgressBarsRegTf(path);
  MemSet(sys_progresses,0,4*sizeof(CProgress));
}

public U0 ZeroClass(U8 *ptr,I64 s_elem=firstsize)
{
  MemSet(ptr,0,s_elem);
}

public U0 ClassCpy(U8 *dst,U8 *src,I64 n_elem=1,I64 s_elem=firstsize)
{
  MemCpy(dst,src,n_elem*s_elem);
}

// Tinkwanios compatibility helpers (Kernel/KMisc.HC at bbdf1b8c; see LICENSE.Tinkwanios).
I64 TinkArrayBytes(I64 count,I64 width)
{
  if (count<=0 || width<=0 || count>I64_MAX/width)
    return 0;
  return count*width;
}

public U0 ArrayZero(U8 *ptr,I64 n_elem,I64 s_elem=firstsize)
{//Zero n_elem elements of size s_elem (defaults to firstsize).
  I64 n=TinkArrayBytes(n_elem,s_elem);
  if (ptr && n) MemSet(ptr,0,n);
}

public Bool ArrayMAlloc(U8 **ptr,I64 n_elem,I64 s_elem=firstsize)
{//Allocate uninitialized array for n_elem elements of size s_elem.
  I64 n=TinkArrayBytes(n_elem,s_elem);
  U8 *array;
  if (!ptr || !n || !(array=MAlloc(n))) return FALSE;
  *ptr=array;
  return TRUE;
}

public Bool ArrayCAlloc(U8 **ptr,I64 n_elem,I64 s_elem=firstsize)
{//Allocate zeroed array for n_elem elements of size s_elem.
  I64 n=TinkArrayBytes(n_elem,s_elem);
  U8 *array;
  if (!ptr || !n || !(array=CAlloc(n))) return FALSE;
  *ptr=array;
  return TRUE;
}

public U8 *ReAlloc(U8 *ptr,I64 size=firstsize)
{//Resize allocation while preserving old readable extent on failure or growth.
  U8 *array;
  if (size<0) return NULL;
  if (!size) {
    Free(ptr);
    return NULL;
  }
  if (!(array=MAlloc(size))) return NULL;
  if (ptr) {
    MemCpy(array,ptr,MinI64(MSize(ptr),size));
    Free(ptr);
  }
  return array;
}

public Bool ArrayReAlloc(U8 **ptr,I64 n_elem,I64 s_elem=firstsize)
{//Resize array in-place via ReAlloc; leaves *ptr intact if resize fails.
  I64 n=TinkArrayBytes(n_elem,s_elem);
  U8 *array;
  if (!ptr || !n || !(array=ReAlloc(*ptr,n))) return FALSE;
  *ptr=array;
  return TRUE;
}

public I64 ArraySize(U8 *ptr,I64 s_elem=firstsize)
{//Return element capacity of allocated array.
  if (!ptr || s_elem<=0) return 0;
  return MSize(ptr)/s_elem;
}

public U0 CPURep(Bool full=FALSE)
{//Report number of cores, tick frequency, and live host rseq CPU/NUMA/mm_cid.
  "%03X Cores %6h?nHz\n",mp_cnt,ToF64(cnts.time_stamp_freq);
  if (full) {
    I64 rcpu=RseqCpuId;
    if (rcpu>=0)
      "Host CPU:%d NUMA Node:%d mm_cid:%d\n",rcpu,RseqNodeId,RseqMmCid;
  }
}

public I64 GetTSC()
{//Hosted high-precision clock in microseconds; KbdMsEvtTime clamps against jiffies.
  return __GetTicksHP;
}
