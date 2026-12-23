/* Private aiwn-sysv variadic entries. Do not spell this ABI on a public
 * symbol: old HCRT, address-of, native imports and unknown targets keep
 * passing the ordinary full count and mutable argv vector. */
#if AIWN_ARCH_X86_64 && !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(AIWN_WASM_HCRT)
#define AIWN_HAVE_HOLYC_REGVA 1
#include "air/abi_profile.h"
#include "air/tier.h"
enum { REGVA_WORDS=8, REGVA_FIXED=8, REGVA_VALUES=512, REGVA_BYTES=4096,
       REGVA_ROWS=128 };
typedef struct {
  uintptr_t public_entry, private_entry;
  CHeapCtrl *heap;
  int64_t generation;
  unsigned fixed, words, float_mask;
  unsigned ret_f64, late;
} HolyRegvaBinding;
typedef struct {
  HolyRegvaBinding abi;
  unsigned size;
  unsigned char bytes[REGVA_BYTES];
} HolyRegvaPeer;

static int holyc_regva_mode;

static bool holyc_regva_enabled(void) {
  return holyc_regva_mode || aiwn_env_snapshot().holyc_regva;
}

static bool holyc_regva_profile_active(void) {
  return air_abi_current_profile()->preset==AIR_ABI_AIWNIOS_SYSV;
}

static _Thread_local HolyRegvaBinding holyc_regva_rows[REGVA_ROWS];

void CL_EnableHolyCRegva(void) {
  holyc_regva_mode=1; /* Strict paired process, before any guest threads. */
}

static _Thread_local unsigned holyc_regva_count;

static const HolyRegvaBinding *holyc_regva_lookup(uintptr_t entry) {
  for (unsigned i=holyc_regva_count;i--;) {
    const HolyRegvaBinding *b=&holyc_regva_rows[i];
    if (b->public_entry==entry && b->generation &&
        b->generation==CL_TierOwnerGeneration((void *)entry,b->heap))
      return b;
  }
  return NULL;
}

static void holyc_regva_publish(HolyRegvaPeer *peer, void *pub, void *alternate,
                                CHeapCtrl *heap, CCmpCtrl *cc) {
  if (!peer->size || holyc_regva_count==REGVA_ROWS) return;
  const int64_t gen=CL_TierOwnerGeneration(pub,heap);
  if (!gen) return;
  peer->abi.public_entry=(uintptr_t)pub;
  peer->abi.private_entry=(uintptr_t)alternate;
  peer->abi.heap=heap;
  peer->abi.generation=gen;
  holyc_regva_rows[holyc_regva_count++]=peer->abi;
  const HcCHashFun *fun=(const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  if (aiwn_env_snapshot().block_trace)
    fprintf(stderr,"holyc-regva peer name='%s' public=%p private=%p fixed=%u words=%u late=%u bytes=%u\n",
            fun->base.base.base.str,pub,alternate,peer->abi.fixed,peer->abi.words,
            peer->abi.late,peer->size);
}

/* This verifier is deliberately narrower than general alias analysis. The
 * only addressable objects in a candidate are disjoint local frame homes and
 * the legacy argv vector. The vector's pointer itself cannot be observed:
 * every derived address must end as an aligned word read whose index is
 * constant or fits the explicitly checked masked cold-block case.
 * This reserves mutable/escaped/forwarded argv for the legacy path. */
enum { RV_PLAIN=-1, RV_FRAME=-2, RV_ERASE=-3, RV_DYNAMIC=-4 };

static bool holyc_regva_const_offset(const AirFunction *f,unsigned id,uint64_t *off) {
  const AirValue *v=&f->v[id];
  if (v->op==AIR_IMM && air_int_width(v->type)==64) {
    *off=v->imm;
    return true;
  }
  /* The HolyC frontend hasn't folded argv[constant]'s word scaling at
   * this point. Prove the exact bounded unsigned shift, not its spelling. */
  if (v->op==AIR_SHL && air_int_width(v->type)==64) {
    const AirValue *word=&f->v[v->a], *shift=&f->v[v->b];
    if (word->op==AIR_IMM && shift->op==AIR_IMM && shift->imm==3 &&
        air_int_width(word->type)==64 && air_int_width(shift->type)==64 &&
        word->imm<REGVA_WORDS) {
      *off=word->imm<<3;
      return true;
    }
  }
  return false;
}

/* Only the exact word-scale of an index masked to [0,7] is an
 * admitted dynamic address. This opt-in path only accepts eight supplied
 * words and never speculates a read or a vector store across a branch. */
static bool holyc_regva_masked_offset(const AirFunction *f,unsigned id) {
  const AirValue *v=&f->v[id];
  if (v->op!=AIR_SHL || air_int_width(v->type)!=64) return false;
  const AirValue *shift=&f->v[v->b], *masked=&f->v[v->a];
  if (shift->op!=AIR_IMM || shift->imm!=3 || masked->op!=AIR_AND ||
      air_int_width(masked->type)!=64) return false;
  const AirValue *a=&f->v[masked->a], *b=&f->v[masked->b];
  return (a->op==AIR_IMM && a->imm==REGVA_WORDS-1) ||
         (b->op==AIR_IMM && b->imm==REGVA_WORDS-1);
}

static bool holyc_regva_word_load(const AirValue *v) {
  return v->op==AIR_LOAD &&
    (((v->aux&~16)==8 && (v->type==AIR_I64 || v->type==AIR_U64)) ||
     (v->aux==(8|32) && v->type==AIR_F64));
}

static bool holyc_regva_materialize(AirFunction *f,unsigned b,unsigned at,
                                   unsigned scaled,unsigned first_word) {
  unsigned n=0, base=0;
  AirValue inserted[3*REGVA_WORDS+1];
  /* Same private frame area as air_alloc_extra_frame, without sharing the
   * original caller's vector or making it observable outside this block. */
  unsigned off=((unsigned)f->neg_span+16+15)&~15u;
  f->extra_frame=REGVA_WORDS*8;
  for (unsigned w=0;w<REGVA_WORDS;++w) {
    unsigned addr=at+n;
    if (!w) base=addr;
    inserted[n++]=(AirValue){.op=AIR_FRAME_ADDR,.type=AIR_I64,.imm=off+8*w};
    unsigned word=at+n;
    inserted[n++]=(AirValue){.op=AIR_ARG,.type=AIR_I64,.imm=first_word+w};
    inserted[n++]=(AirValue){.op=AIR_STORE,.type=AIR_I64,.a=addr,.b=word,.aux=8};
  }
  unsigned address=at+n;
  inserted[n++]=(AirValue){.op=AIR_ADD,.type=AIR_I64,.a=base,.b=scaled};
  if (!air_inline_insert_values(f,b,at,inserted,n)) return false;
  f->v[at+n].a=address;
  return true;
}

static bool holyc_regva_plan(AirFunction *f, const AirLower *al,
                            HolyRegvaBinding *out) {
  if (!f->nb || f->nb>32 || f->nv>REGVA_VALUES || !f->is_vararg ||
      f->argc<2 || f->argc>REGVA_FIXED+2 || f->is_aot || !f->param_f64 ||
      f->param_stack || f->sysv_ret_abi || f->nasms || f->npins || f->ncalls ||
      f->nswitches || f->has_setjmp || f->bc_fail_fn || f->extra_frame ||
      f->frame_size<0 || f->frame_size>65536 || f->neg_span<0 || f->neg_span>65536 ||
      al->ndata || !al->has_argv_var || !air_valid(f))
    return false;
  const unsigned argv_idx=f->argc-1;
  if (f->param_f64[argv_idx] || f->param_f64[argv_idx-1]) return false;
  unsigned root=UINT32_MAX, home_store=UINT32_MAX, var_store=UINT32_MAX;
  unsigned home_var=UINT32_MAX;
  int64_t home=0;
  for (unsigned i=f->block[0].start;i<f->block[0].end;++i) {
    const AirValue *v=&f->v[i];
    if (v->op==AIR_ARG && v->imm==argv_idx) {
      if (root!=UINT32_MAX || v->type!=AIR_I64) return false;
      root=i;
    } else if (root!=UINT32_MAX && v->op==AIR_STORE && v->b==root) {
      if (home_store!=UINT32_MAX || v->type!=AIR_I64 || (v->aux&~16)!=8 ||
          f->v[v->a].op!=AIR_FRAME_ADDR || f->v[v->a].aux) return false;
      home_store=i;
      home=(int64_t)f->v[v->a].imm;
      if (home<INT32_MIN || home>INT32_MAX-8 || (home%8)) return false;
    } else if (v->op==AIR_VSET && v->imm==al->argv_var) {
      if (var_store!=UINT32_MAX || root==UINT32_MAX || v->a!=root) return false;
      var_store=i;
    } else if (root!=UINT32_MAX && v->op==AIR_VSET && v->a==root &&
               home_store==UINT32_MAX) {
      home_store=i;
      home_var=(unsigned)v->imm;
    }
  }
  if (root==UINT32_MAX || home_store==UINT32_MAX || var_store==UINT32_MAX)
    return false;

  int8_t role[REGVA_VALUES], word[REGVA_VALUES];
  memset(role,RV_PLAIN,f->nv);
  memset(word,-1,f->nv);
  role[root]=0;
  unsigned words=0, dynamic_offset=UINT32_MAX, dynamic_addr=UINT32_MAX;
  unsigned dynamic_read=UINT32_MAX;
  for (unsigned i=0;i<f->nv;++i) {
    const AirValue *v=&f->v[i];
    if (i==root || i==home_store || i==var_store) continue;
    switch (v->op) {
    case AIR_FRAME_ADDR:
      if (v->aux || (int64_t)v->imm<INT32_MIN ||
          (int64_t)v->imm>INT32_MAX-8) return false;
      role[i]=RV_FRAME;
      continue;
    case AIR_ARG:
      if (v->imm==argv_idx) return false;
      continue;
    case AIR_VGET:
      if (v->imm==al->argv_var || v->imm==home_var) role[i]=0;
      continue;
    case AIR_VSET:
      if (v->imm==al->argv_var || v->imm==home_var) return false;
      break;
    case AIR_ADD:
      if (role[v->a]>=0 || role[v->b]>=0) {
        unsigned p=role[v->a]>=0 ? v->a : v->b;
        unsigned delta=p==v->a ? v->b : v->a;
        uint64_t off;
        if (v->type!=AIR_I64 || role[delta]!=RV_PLAIN) return false;
        if (!holyc_regva_const_offset(f,delta,&off)) {
          if (role[p]!=0 || dynamic_addr!=UINT32_MAX || i<f->block[0].end ||
              !holyc_regva_masked_offset(f,delta)) return false;
          dynamic_addr=i;
          dynamic_offset=delta;
          role[i]=RV_DYNAMIC;
          continue;
        }
        if (off>=REGVA_WORDS*8 || (off%8)) return false;
        unsigned at=(unsigned)role[p]+(unsigned)off/8;
        if (at>=REGVA_WORDS) return false;
        role[i]=(int8_t)at;
        continue;
      }
      break;
    case AIR_COPY:
      if (role[v->a]>=0 && v->type==AIR_I64) {
        role[i]=role[v->a];
        continue;
      }
      break;
    case AIR_LOAD: case AIR_STORE: {
      if (role[v->a]==RV_FRAME) {
        int64_t off=(int64_t)f->v[v->a].imm;
        unsigned width=v->aux&15u;
        if ((v->aux&~63u) || (width!=1 && width!=2 && width!=4 && width!=8))
          return false;
        if (home_var==UINT32_MAX && off<home+8 && off+width>home) {
          if (off!=home || (v->aux&~16)!=8 || v->type!=AIR_I64)
            return false;
          if (v->op==AIR_LOAD) {
            role[i]=0;
          } else {
            /* The borrowed prologue homes the same immutable pointer
             * again via its hidden AirVar. No other write to that home. */
            const AirValue *data=&f->v[v->b];
            if (i>=f->block[0].end || role[v->b]!=0 ||
                data->op!=AIR_VGET || data->imm!=al->argv_var)
              return false;
            role[i]=RV_ERASE;
          }
        } else if (v->op==AIR_STORE && role[v->b]!=RV_PLAIN) return false;
      } else if (role[v->a]>=0 && holyc_regva_word_load(v)) {
        word[i]=role[v->a];
        if ((unsigned)word[i]+1>words) words=(unsigned)word[i]+1;
      } else if (role[v->a]==RV_DYNAMIC && holyc_regva_word_load(v)) {
        if (dynamic_read!=UINT32_MAX || i<f->block[0].end) return false;
        /* The frame staging must consume the offset in the same block as
         * its original use; valid typed AIR uses block-local SSA values. */
        dynamic_read=i;
        words=REGVA_WORDS;
      } else return false;
      continue;
    }
    /* Constrain the effects and the representation, not the operands'
     * dynamic values. No atomics, address escape, machine state, or asm. */
    case AIR_NOP: case AIR_IMM: case AIR_ZERO:
      break;
    case AIR_SUB: case AIR_MUL: case AIR_AND: case AIR_OR: case AIR_XOR:
    case AIR_SHL: case AIR_SHR: case AIR_SAR: case AIR_NEG: case AIR_BNOT:
    case AIR_ICMP: case AIR_SELECT: case AIR_ZEXT: case AIR_SEXT:
    case AIR_BITCAST_F2I: case AIR_BITCAST_I2F:
    case AIR_FADD: case AIR_FSUB: case AIR_FMUL: case AIR_FDIV:
    case AIR_FNEG: case AIR_FABS: case AIR_FCMP:
      break;
    default: return false;
    }
    const unsigned args[]={v->a,v->b,v->c};
    int arity=air_arity(v->op);
    if (arity<0 || arity>3) return false;
    for (int j=0;j<arity;j++)
      if (role[args[j]]!=RV_PLAIN) return false;
  }
  if ((dynamic_addr==UINT32_MAX)!=(dynamic_read==UINT32_MAX)) return false;
  for (unsigned b=0;b<f->nb;++b) {
    const AirBlock *blk=&f->block[b];
    if (dynamic_read!=UINT32_MAX) {
      if ((blk->exit==AIR_JMP || blk->exit==AIR_JNZ) && blk->target<=b)
        return false;
      if (dynamic_read>=blk->start && dynamic_read<blk->end &&
          dynamic_offset<blk->start) return false;
    }
    if (blk->exit==AIR_RET || blk->exit==AIR_JNZ) {
      if (role[blk->result]!=RV_PLAIN) return false;
    } else if (blk->exit!=AIR_JMP && blk->exit!=AIR_NEXT) return false;
  }

  /* Keep the native fixed argument classes followed by the full I64 count.
   * Insert the highest referenced prefix of the word tape as incoming GPR
   * arguments (stack overflow uses the same fixed SysV layout). */
  unsigned fixed=argv_idx-1;
  unsigned new_argc=argv_idx+words;
  uint8_t *p=realloc(f->param_f64,new_argc);
  if (!p) return false;
  f->param_f64=p;
  f->param_cap=new_argc;
  f->argc=new_argc;
  memset(p+argv_idx,0,words);
  f->is_vararg=0;
  /* Descending order: insertions leave earlier IDs and the proof intact.
   * Each replacement is local to the block of the original load. Late
   * uses of incoming arg registers use AIR's normal protective homes. */
  for (unsigned b=f->nb;b--;) {
    for (unsigned i=f->block[b].end;i-->f->block[b].start;) {
      AirValue *v=&f->v[i];
      if (i==dynamic_read) {
        if (!holyc_regva_materialize(f,b,i,dynamic_offset,argv_idx)) return false;
      } else if (role[i]>=0 || role[i]==RV_ERASE || role[i]==RV_DYNAMIC ||
                 i==home_store || i==var_store) {
        v->op=AIR_NOP;
      } else if (word[i]>=0) {
        AirValue in={.op=AIR_ARG,.type=AIR_I64,.imm=argv_idx+(unsigned)word[i],
                     .line=v->line};
        if (v->type==AIR_F64) {
          if (!air_inline_insert_values(f,b,i,&in,1)) return false;
          v=&f->v[i+1];
          v->op=AIR_BITCAST_I2F;
          v->a=i;
          v->b=v->c=0;
          v->imm=v->aux=0;
        } else {
          in.type=v->type;
          *v=in;
        }
      }
    }
  }
  *out=(HolyRegvaBinding){.fixed=fixed,.words=words,.ret_f64=f->ret_f64,
                         .late=dynamic_read!=UINT32_MAX};
  for (unsigned i=0;i<fixed;++i) out->float_mask|=(unsigned)p[i]<<i;
  return air_valid(f);
}

/* Incoming register arguments are directly available at entry. If the
 * scalar peer uses them all in its first block, issue the AIR_ARG reads
 * together before its first ordinary operation. Without this grouping
 * the native allocator has to protect each late incoming register in a
 * stack home, even though no control-flow join or call has seen it. */
static bool holyc_regva_group_entry_args(AirFunction *f) {
  enum { MAX_SIG=REGVA_FIXED+1+REGVA_WORDS };
  unsigned values[MAX_SIG];
  AirValue incoming[MAX_SIG];
  for (unsigned j=0;j<MAX_SIG;++j) values[j]=UINT32_MAX;
  unsigned first=f->block[0].start,end=f->block[0].end,n=0;
  if (first==end || air_arity(f->v[first].op)!=0 || f->argc>MAX_SIG)
    return true;
  for (unsigned i=0;i<f->nv;++i) {
    const AirValue *v=&f->v[i];
    if (v->op!=AIR_ARG) continue;
    if (i<first || i>=end || v->imm>=f->argc) return true;
    unsigned arg=(unsigned)v->imm,j=values[arg];
    if (j==UINT32_MAX) {
      values[arg]=n;
      incoming[n++]=*v;
    } else if (incoming[j].type!=v->type) return true;
  }
  if (n<2) return true;
  if (!air_inline_insert_values(f,0,first,incoming,n)) return false;
  for (unsigned i=first+n;i<end+n;++i) {
    AirValue *v=&f->v[i];
    if (v->op!=AIR_ARG) continue;
    unsigned a=values[(unsigned)v->imm];
    v->op=AIR_COPY;
    v->a=first+a;
    v->b=v->c=0;
    v->aux=v->imm=0;
  }
  return air_valid(f);
}

static void holyc_regva_emit(HolyRegvaPeer *out, const AirLower *al,
                             CCmpCtrl *cc, int optimize) {
  const HcCHashFun *fun=(const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  if (!holyc_regva_enabled() || !holyc_regva_profile_active() ||
      holyc_regva_count==REGVA_ROWS ||
      !fun || !al->f.is_vararg || al->is_aot ||
      al->f.nv>REGVA_VALUES || al->f.nb>32 || al->f.ncalls || al->f.nasms ||
      al->jvm_image || al->ndata || !al->has_argv_var ||
      (fun->base.base.base.type&(HC_HTT_FUN|HC_HTF_IMPORT))!=HC_HTT_FUN ||
      (fun->base.flags&0x3f00u) || fun->base.ptr_stars_cnt)
    return;
  /* The private lane doesn't inherit explicit arg-pop, interrupt, raw
   * register overrides, foreign metadata, or F32/posit fixed parameters. */
  int raw=air_holyc_result(cc);
  if (raw!=RT_I64i && raw!=RT_U64i && raw!=RT_F64 && raw!=RT_U0) return;
  const HcCMemberLst *m=fun->base.member_lst_and_root;
  if (fun->arg_cnt<0 || fun->arg_cnt>REGVA_FIXED ||
      (uint64_t)fun->arg_cnt+2!=al->f.argc) return;
  for (int64_t i=0;i<fun->arg_cnt;++i,m=m->next) {
    if (!m || (m->flags&(HC_MLF_FUN|HC_MLF_DOT_DOT_DOT)) || m->dim.next) return;
    const HcCHashClass *c=m->member_class;
    if (!c || c->ptr_stars_cnt) return;
    if ((c->base.base.type&HC_HTT_CLASS) && c->raw_type==RT_PTR) c=c->fwd_class;
    if (!c || c->ptr_stars_cnt || c->size!=8 ||
        (c->raw_type!=RT_I64i && c->raw_type!=RT_U64i && c->raw_type!=RT_F64) ||
        al->f.param_f64[i]!=(c->raw_type==RT_F64))
      return;
  }

  AirFunction f={0};
  AirAllocation a={0};
  X64Layout l={0};
  AirOffsets off={0};
  X64Stream s={0};
  if (air_function_clone(&al->f,&f) && holyc_regva_plan(&f,al,&out->abi) &&
      (out->abi.late || holyc_regva_group_entry_args(&f)) &&
      air_optimize_target(&f,&a,optimize)) {
    if (optimize) {
      AirSsaStats stats=air_global_ssa(&f,&a);
      if ((stats.folds || stats.dead) &&
          (!air_valid(&f) || !air_optimize_target(&f,&a,1))) goto done;
    }
    if (x64_allocate(&f,&a,&l) && x64_generate_mode(&f,&a,&l,&off,&s,0) &&
        !off.nblob_refs && !off.nladdr_refs && s.len && s.len<=REGVA_BYTES) {
      memcpy(out->bytes,s.bytes,s.len);
      out->size=(unsigned)s.len;
      if (aiwn_env_snapshot().block_trace)
        fprintf(stderr,"holyc-regva homes name='%s' gpr=%u xmm=%u\n",
                fun->base.base.base.str,
                __builtin_popcount(l.scalar_home_mask&0xffffu),
                __builtin_popcount(l.scalar_home_mask>>16));
    }
  }
done:
  free(l.arg_is_reg);
  free(l.arg_loc);
  free(off.end);
  free(off.block);
  free(off.blob_refs);
  free(off.laddr_refs);
  free(s.bytes);
  free(a.last);
  free(a.reg);
  free(a.spill);
  free(a.var_reg);
  free(a.var_slot);
  air_function_free(&f);
}
#endif
