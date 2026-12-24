// Never export entry addresses or pointer-valued defaults. The one exception
// is a short printable string literal used as a HolyC default argument: it is
// source text, not a process address, and projected HcrtKernel bodies need it
// to reproduce call sites such as Dir() -> Dir(".",FALSE).
U0 JvmStringDefault(CHashFun *fn,I64 idx,U8 *str)
{
  I64 i,len=0;
  if(!str) return;
  for(i=0;i<255;i++) {
    U8 c=str[i];
    if(c==0) { len=i; break; }
    if(c<0x20 || c>0x7E) return;
  }
  if(!len || i==255) return;
  "hcrt-dft-str %s %d %s\n",fn->str,idx,str;
}
U0 JVMInspectType(CHashClass *c)
{
  CHashClass *base;
  if (!c) { " -:0:0"; return; }
  c=OptClassFwd(c);
  base=c-c->ptr_stars_cnt;
  " %s:%d:%d",base->str,c->ptr_stars_cnt,base->raw_type;
}
U0 JVMTypeOracle(U8 *name)
{
  CHashClass *klass=HashFind(name,Fs->hash_table,HTT_CLASS),*field;
  CMemberLst *m,*arg;
  CHashFun *fn;
  I64 n,stars;
  CArrayDim *dim;
  U8 *base="-";
  if (!klass) {
    "missing-type %s\n",name;
    return;
  }
  if (klass->base_class) base=klass->base_class->str;
  "record %s %d %d %d %s\n",name,klass->size,OptClassFwd(klass)->raw_type,klass->member_cnt,base;
  for (m=klass->member_lst_and_root;m;m=m->next) {
    // Keep the declared member name for nested field access. Only the
    // storage carrier follows a scalar class (e.g. CColorROPU32 -> U32).
    field=m->member_class;
    field-=field->ptr_stars_cnt;
    "member %s %s %s %d %d %d %d %d %d %d\n",name,m->str,field->str,m->member_class->ptr_stars_cnt,
      m->offset,m->size,OptClassFwd(field)->raw_type,m->dim.total_cnt,m->flags,m->dim.cnt;
    for (dim=m->dim.next;dim;dim=dim->next)
      "dim %s %s %d %d\n",name,m->str,dim->cnt,dim->total_cnt;
    if ((m->flags&MLF_FUN) && (fn=m->fun_ptr)) {
      stars=fn->ptr_stars_cnt;
      fn-=stars;
      if(stars==1 && fn->arg_cnt<=16 && !(fn->flags&0x7f00)) {
        "callback %s %s %d",name,m->str,fn->arg_cnt;
        JVMInspectType(fn->return_class);
        for(arg=fn->member_lst_and_root,n=0;n<fn->arg_cnt && arg;n++,arg=arg->next) {
          JVMInspectType(arg->member_class);
          ":%d",arg->flags;
        }
        "\n";
      }
    }
  }
}
U0 JVMConstOracle(CHashDefineStr *d)
{
  U8 *p=d->data,value[35];
  I64 n=0,c;
  if (!p || d->cnt!=-1) return;
  while (*p==' ' || *p=='\t') p++;
  if (*p=='-' || *p=='+') value[n++]=*p++;
  if (!('0'<=*p<='9' || *p=='(')) return;
  while ((c=*p) && c!=' ' && c!='\t') {
    if (n>=33 || !('0'<=c<='9' || 'A'<=c<='F' || 'a'<=c<='f' ||
                      c=='x' || c=='X' || c=='(' || c==')')) return;
    value[n++]=c;
    p++;
  }
  while (*p==' ' || *p=='\t') p++;
  if (*p) return;
  value[n]=0;
  "literal %s %s\n",d->str,value;
}
U0 JVMAllTypes()
{
  CHashTable *h=Fs->hash_table;
  CHash *entry;
  I64 slot;
  while (h) {
    for (slot=0;slot<=h->mask;slot++)
      for (entry=h->body[slot];entry;entry=entry->next) {
        if ((entry->type&HTT_CLASS) && entry->str &&
             HashFind(entry->str,Fs->hash_table,HTT_CLASS)==entry)
          JVMTypeOracle(entry->str);
        if ((entry->type&HTT_DEFINE_STR) && entry->str &&
             HashFind(entry->str,Fs->hash_table,HTT_DEFINE_STR)==entry)
          JVMConstOracle(entry);
      }
    h=h->next;
  }
}
U0 JVMInspectFunctions()
{
  CHashTable *h=Fs->hash_table;
  CHashFun *fn;
  CMemberLst *m;
  CHashClass *field;
  I64 slot,i,raw;
  while (h) {
    for (slot=0;slot<=h->mask;slot++)
      for (fn=h->body[slot];fn;fn=fn->next) {
        if (fn->type&HTT_FUN && fn->str && HashFind(fn->str,Fs->hash_table,HTT_FUN)==fn) {
          if (fn->src_link) "hcrt-src %s %s\n",fn->str,fn->src_link;
          "hcrt-fn %s %d %d %d %d",fn->str,fn->type,fn->flags,fn->arg_cnt,!!fn->exe_addr;
          JVMInspectType(fn->return_class);
          m=fn->member_lst_and_root;
          for (i=0;i<fn->arg_cnt && m;i++,m=m->next) {
            JVMInspectType(m->member_class);
            ":%d:%d",m->flags,!!(m->flags&MLF_DFT_AVAILABLE && !m->dft_val);
            field=m->member_class;
            if (field) field=OptClassFwd(field);
            raw=-1;
            if (field) raw=field->raw_type;
            if (field && m->flags&MLF_DFT_AVAILABLE && !(m->flags&MLF_FUN) && !field->ptr_stars_cnt &&
                (RT_I8<=raw<=RT_U64 || raw==RT_F64))
              ":%d",m->dft_val;
            else ":-"; // Never serialize non-null pointers or function addresses.
          }
          "\n";
          m=fn->member_lst_and_root;
          for (i=0;i<fn->arg_cnt && m;i++,m=m->next) {
            field=OptClassFwd(m->member_class);
            if (field && field->ptr_stars_cnt==1) {
              field-=field->ptr_stars_cnt;
              // INVALID_PTR (I64_MAX) is Cmp's "no default" sentinel for
              // pointers; only canonical low-half literals can be strings.
              if (field->raw_type==RT_U8 && (m->flags&MLF_DFT_AVAILABLE) &&
                  m->dft_val>0 && m->dft_val<0x0000800000000000)
                JvmStringDefault(fn,i,m->dft_val);
            }
          }
        }
      }
    h=h->next;
  }
}
JVMAllTypes;
// JVM_COMPUTED_CONSTANTS
JVMInspectFunctions;
ExitAiwnios(0);
