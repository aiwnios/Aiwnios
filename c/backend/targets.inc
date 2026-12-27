
/* ==== c/backend/x64_holyc_regva.inc ==== */
#if defined(AIWN_TARGET_X64_REGVA_ONLY)
/* Private aiwn-sysv variadic entries. Do not spell this ABI on a public
 * symbol: old HCRT, address-of, native imports and unknown targets keep
 * passing the ordinary full count and mutable argv vector. */
#if AIWN_ARCH_X86_64 && !defined(_WIN32) && !AIWN_ARCH_WASM && !defined(AIWN_WASM_HCRT)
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
      al->ndata || !al->has_argv_var ||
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
#endif

/* ==== c/backend/hcrt_llvm_lto.inc ==== */
#if defined(AIWN_TARGET_LLVM_LTO_ONLY)
/* HCRT2.BIN LLVM IR capture during -db bootstrap.
 *
 * Activated on native Clang/LLVM targets (x86_64, aarch64, riscv64, s390x;
 * Linux, BSD, Windows/MinGW64) when AIWN_HCRT_LLVM_LTO_DIR=<dir> is set.
 * Accumulates the complete LLVM IR module, external-callee trampolines, and
 * symbol list in memory, then writes them via AiwnHostWriteFile() (io_uring /
 * NT native I/O) with zero stdio FILE* / fopen usage. The build system
 * (CMake / Bazel / scripts/build-native.sh) runs clang -flto=full + ld.lld. */
#if (AIWN_ARCH_X86_64 || AIWN_ARCH_AARCH64 || AIWN_ARCH_RISCV64 || AIWN_ARCH_S390X) && \
    !defined(__APPLE__) && !AIWN_ARCH_WASM && !defined(AIWN_WASM_HCRT)
#include "air/llvm_emit.h"
#include "../aiwn_fs.h"
#include <stdarg.h>

#if defined(__FreeBSD__)
#  define AIWN_HCRT_LLVM_OS "unknown-freebsd"
#elif defined(__OpenBSD__)
#  define AIWN_HCRT_LLVM_OS "unknown-openbsd"
#elif defined(__NetBSD__)
#  define AIWN_HCRT_LLVM_OS "unknown-netbsd"
#else
/* On Windows (_WIN32), target an ELF triple with `win64cc` calling convention
 * so ld.lld -T cmake/hcrt_bin.ld --oformat=binary emits HCRT2.BIN directly. */
#  define AIWN_HCRT_LLVM_OS "unknown-linux-gnu"
#endif

#if AIWN_ARCH_X86_64
#  define AIWN_HCRT_LLVM_TRIPLE "x86_64-" AIWN_HCRT_LLVM_OS
#elif AIWN_ARCH_AARCH64
#  define AIWN_HCRT_LLVM_TRIPLE "aarch64-" AIWN_HCRT_LLVM_OS
#elif AIWN_ARCH_RISCV64
#  define AIWN_HCRT_LLVM_TRIPLE "riscv64-" AIWN_HCRT_LLVM_OS
#elif AIWN_ARCH_S390X
#  define AIWN_HCRT_LLVM_TRIPLE "s390x-" AIWN_HCRT_LLVM_OS
#endif

typedef struct {
  char *data;
  size_t len, cap;
  int oom;
} HcrtStrBuf;

static int hcrt_sb_reserve(HcrtStrBuf *b, size_t extra) {
  if (b->oom) return 0;
  if (b->len + extra + 1 <= b->cap) return 1;
  size_t nc = b->cap ? b->cap * 2 : 65536;
  while (nc < b->len + extra + 1) nc *= 2;
  char *p = (char *)realloc(b->data, nc);
  if (!p) { b->oom = 1; return 0; }
  b->data = p;
  b->cap = nc;
  return 1;
}

static void hcrt_sb_append(HcrtStrBuf *b, const char *s, size_t n) {
  if (!n || !hcrt_sb_reserve(b, n)) return;
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = '\0';
}

static void hcrt_sb_puts(HcrtStrBuf *b, const char *s) {
  hcrt_sb_append(b, s, strlen(s));
}

static void hcrt_sb_printf(HcrtStrBuf *b, const char *fmt, ...) {
  if (b->oom) return;
  va_list ap, ap2;
  va_start(ap, fmt);
  va_copy(ap2, ap);
  int need = vsnprintf(NULL, 0, fmt, ap);
  va_end(ap);
  if (need < 0 || !hcrt_sb_reserve(b, (size_t)need)) {
    va_end(ap2);
    b->oom = 1;
    return;
  }
  vsnprintf(b->data + b->len, (size_t)need + 1, fmt, ap2);
  b->len += (size_t)need;
  va_end(ap2);
}

typedef struct {
  char *name;
  unsigned nargs;
  int ret_f64;
  uint64_t f64_mask;
} HcrtLlvmCallSig;

typedef struct {
  const char *reason;
  unsigned count;
} HcrtDeclineCount;

typedef struct {
  char *sym;      /* LLVM slot symbol suffix (e.g. "foo" or "foo__off_10") */
  char *name;     /* Target HolyC symbol name */
  int64_t addend; /* Signed byte addend (encoded in IET_IMM_I64 offset) */
} HcrtLlvmSlot;

typedef struct {
  char dir[384];
  int active;
  int trace;
  HcrtStrBuf ll;
  unsigned fn_seq;
  unsigned captured;
  unsigned declined;
  unsigned total;
  HcrtDeclineCount declines[64];
  unsigned n_declines;
  char **seen_fns;
  size_t n_seen, cap_seen;
  HcrtLlvmSlot *slots;
  size_t n_slots, cap_slots;
  HcrtLlvmCallSig *calls;
  size_t n_calls, cap_calls;
} HcrtLlvmState;

static HcrtLlvmState hcrt_llvm_state;
static int hcrt_llvm_inited;
/* The capture state is process-global; AOT compiles may run on any core. */
static atomic_flag hcrt_llvm_lock = ATOMIC_FLAG_INIT;
static void hcrt_llvm_acquire(void) {
  while (atomic_flag_test_and_set_explicit(&hcrt_llvm_lock, memory_order_acquire))
    PAUSE;
}
static void hcrt_llvm_release(void) {
  atomic_flag_clear_explicit(&hcrt_llvm_lock, memory_order_release);
}

/* Names longer than this would be truncated by the fixed llvm_name buffer. */
#define HCRT_LLVM_MAX_NAME 160
static int hcrt_llvm_valid_name(const char *s) {
  if (!s || !*s || strlen(s) > HCRT_LLVM_MAX_NAME) return 0;
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
    if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
          (*p >= '0' && *p <= '9') || *p == '_'))
      return 0;
  }
  return 1;
}

static int hcrt_llvm_has_str(char **arr, size_t n, const char *s) {
  for (size_t i = 0; i < n; ++i)
    if (!strcmp(arr[i], s)) return 1;
  return 0;
}

static int hcrt_vec_grow(void **arr, size_t *cap, size_t n, size_t elem) {
  if (n < *cap) return 1;
  size_t nc = *cap ? *cap * 2 : 256;
  void *p = realloc(*arr, nc * elem);
  if (!p) return 0;
  *arr = p;
  *cap = nc;
  return 1;
}

static void hcrt_llvm_push_str(char ***arr, size_t *n, size_t *cap, const char *s) {
  if (hcrt_llvm_has_str(*arr, *n, s) ||
      !hcrt_vec_grow((void **)arr, cap, *n, sizeof **arr))
    return;
  (*arr)[(*n)++] = strdup(s);
}

static int hcrt_llvm_valid_sym(const char *s) {
  if (!s || !*s) return 0;
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
    if (*p < 0x21 || *p > 0x7e) return 0;
  }
  return 1;
}

/* Mangled slot symbols must be unique per (name, addend). When escaping
 * would overflow `out`, the tail is replaced by a hash of the full key, so
 * two long names sharing a prefix can never collide by truncation. */
static void hcrt_llvm_format_slot_sym(char *out, size_t cap,
                                      const char *name, int64_t addend) {
  enum { HASH_SUFFIX = 20 }; /* "__h" + 16 hex + NUL */
  uint64_t h = 1469598103934665603ull;
  for (const unsigned char *p = (const unsigned char *)name; *p; ++p)
    h = (h ^ *p) * 1099511628211ull;
  h = (h ^ (uint64_t)addend) * 1099511628211ull;
  size_t pos = 0;
  int truncated = 0;
  for (const unsigned char *p = (const unsigned char *)name; *p && pos + 6 < cap; ++p) {
    if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
        (*p >= '0' && *p <= '9') || *p == '_') {
      out[pos++] = (char)*p;
    } else {
      pos += (size_t)snprintf(out + pos, cap - pos, "_x%02x_", (unsigned)*p);
    }
    if (p[1] && pos + 6 >= cap) truncated = 1;
  }
  out[pos] = '\0';
  if (addend > 0 && pos + 24 < cap) {
    snprintf(out + pos, cap - pos, "__off_p%llx", (unsigned long long)addend);
  } else if (addend < 0 && pos + 24 < cap) {
    snprintf(out + pos, cap - pos, "__off_m%llx",
             (unsigned long long)(-(uint64_t)addend));
  } else if (addend) {
    truncated = 1;
  }
  if (truncated && cap > HASH_SUFFIX) {
    pos = strlen(out);
    if (pos > cap - HASH_SUFFIX) pos = cap - HASH_SUFFIX;
    snprintf(out + pos, cap - pos, "__h%016llx", (unsigned long long)h);
  }
}

static void hcrt_llvm_push_slot(const char *name, int64_t addend) {
  char sym[224];
  hcrt_llvm_format_slot_sym(sym, sizeof sym, name, addend);
  for (size_t i = 0; i < hcrt_llvm_state.n_slots; ++i)
    if (!strcmp(hcrt_llvm_state.slots[i].sym, sym)) return;
  if (!hcrt_vec_grow((void **)&hcrt_llvm_state.slots, &hcrt_llvm_state.cap_slots,
                     hcrt_llvm_state.n_slots, sizeof *hcrt_llvm_state.slots))
    return;
  hcrt_llvm_state.slots[hcrt_llvm_state.n_slots++] =
      (HcrtLlvmSlot){strdup(sym), strdup(name), addend};
}

static void hcrt_llvm_push_call(const char *name, unsigned nargs, int ret_f64,
                                uint64_t f64_mask) {
  for (size_t i = 0; i < hcrt_llvm_state.n_calls; ++i)
    if (!strcmp(hcrt_llvm_state.calls[i].name, name)) return;
  if (!hcrt_vec_grow((void **)&hcrt_llvm_state.calls, &hcrt_llvm_state.cap_calls,
                     hcrt_llvm_state.n_calls, sizeof *hcrt_llvm_state.calls))
    return;
  hcrt_llvm_state.calls[hcrt_llvm_state.n_calls++] =
      (HcrtLlvmCallSig){strdup(name), nargs, ret_f64, f64_mask};
}

static void hcrt_llvm_note_decline(const char *why) {
  if (!hcrt_llvm_state.trace || !why) return;
  for (unsigned i = 0; i < hcrt_llvm_state.n_declines; ++i) {
    if (!strcmp(hcrt_llvm_state.declines[i].reason, why)) {
      hcrt_llvm_state.declines[i].count++;
      return;
    }
  }
  if (hcrt_llvm_state.n_declines < 64) {
    hcrt_llvm_state.declines[hcrt_llvm_state.n_declines].reason = why;
    hcrt_llvm_state.declines[hcrt_llvm_state.n_declines].count = 1;
    hcrt_llvm_state.n_declines++;
  }
}

static int hcrt_llvm_ensure_init(void) {
  if (hcrt_llvm_inited) return hcrt_llvm_state.active && !hcrt_llvm_state.ll.oom;
  hcrt_llvm_inited = 1;
  const char *dir = getenv("AIWN_HCRT_LLVM_LTO_DIR");
  if (!dir || !*dir) return 0;
  snprintf(hcrt_llvm_state.dir, sizeof hcrt_llvm_state.dir, "%s", dir);
  const char *tr = getenv("AIWN_HCRT_LLVM_LTO_TRACE");
  hcrt_llvm_state.trace = (tr && *tr && strcmp(tr, "0") != 0);
  hcrt_llvm_state.active = 1;
  hcrt_sb_puts(&hcrt_llvm_state.ll,
               "source_filename = \"HCRT2.HC\"\n"
               "target triple = \"" AIWN_HCRT_LLVM_TRIPLE "\"\n\n");
  hcrt_sb_puts(&hcrt_llvm_state.ll, air_llvm_intrinsics_str());
  return !hcrt_llvm_state.ll.oom;
}

typedef struct {
  const AirLower *al;
  unsigned fn_id;
  uint8_t blob_used[2048];
  struct {
    const char *name;
    int64_t addend;
  } slots[2048];
  unsigned nslots;
  struct {
    const char *name;
    unsigned nargs;
    int ret_f64;
    uint64_t f64_mask;
  } calls[2048];
  unsigned ncalls;
} HcrtLlvmFnCtx;

static AirLlvmSymKind hcrt_llvm_record_slot(HcrtLlvmFnCtx *c, const char *name,
                                            int64_t addend, int is_short,
                                            char *name_out, size_t cap) {
  if (!hcrt_llvm_valid_sym(name)) return AIR_LLVM_SYM_NONE;
  if (c->nslots < 2048) {
    c->slots[c->nslots].name = name;
    c->slots[c->nslots].addend = addend;
    c->nslots++;
  }
  char sym[224];
  hcrt_llvm_format_slot_sym(sym, sizeof sym, name, addend);
  snprintf(name_out, cap, "__hcrt_slot_%s", sym);
  /* AIR_DATA_ADDR (is_short==0) yields the address of the 8-byte reloc slot;
   * AIR_SHORT_ADDR (is_short==1) yields the target symbol address directly. */
  return is_short ? AIR_LLVM_SYM_SLOT : AIR_LLVM_SYM_DIRECT;
}

static AirLlvmSymKind hcrt_llvm_resolve_data(void *vctx, int data_idx, int is_short,
                                             char *name_out, size_t cap) {
  HcrtLlvmFnCtx *c = (HcrtLlvmFnCtx *)vctx;
  const AirLower *al = c->al;
  if (data_idx < 0 || data_idx >= al->ndata) return AIR_LLVM_SYM_NONE;
  const DataItem *d = &al->data[data_idx];
  if (d->kind == DK_BYTES && !is_short && d->bytes && d->len > 0 && data_idx < 2048) {
    c->blob_used[data_idx] = 1;
    snprintf(name_out, cap, "__hcrt_blob_%u_%d", c->fn_id, data_idx);
    return AIR_LLVM_SYM_BLOB;
  }
  if (d->kind == DK_AOT_SYM && d->sym_name)
    return hcrt_llvm_record_slot(c, d->sym_name, 0, is_short, name_out, cap);
  if ((d->kind == DK_RELOC || d->kind == DK_SHORT) && d->misc) {
    int64_t addend = CL_RelocAddend(d->misc);
    if (addend < INT32_MIN || addend > INT32_MAX) return AIR_LLVM_SYM_NONE;
    return hcrt_llvm_record_slot(c, CL_RelocName(d->misc), addend, is_short,
                                 name_out, cap);
  }
  if (hcrt_llvm_state.trace) {
    fprintf(stderr, "  resolve_data fail: idx=%d kind=%d is_short=%d bytes=%p len=%zu misc=%p name=%s addend=%lld\n",
            data_idx, (int)d->kind, is_short, (const void *)d->bytes, d->len,
            (const void *)d->misc,
            d->misc ? (CL_RelocName(d->misc) ? CL_RelocName(d->misc) : "<null>") : "<none>",
            d->misc ? (long long)CL_RelocAddend(d->misc) : 0LL);
  }
  return AIR_LLVM_SYM_NONE;
}

static AirLlvmSymKind hcrt_llvm_resolve_call(void *vctx, const AirCall *call,
                                             char *name_out, size_t cap) {
  HcrtLlvmFnCtx *c = (HcrtLlvmFnCtx *)vctx;
  const AirLower *al = c->al;
  int idx = call->short_data_idx;
  if (idx < 0 || idx >= al->ndata) return AIR_LLVM_SYM_NONE;
  const DataItem *d = &al->data[idx];
  if ((d->kind != DK_SHORT && d->kind != DK_RELOC) || !d->misc)
    return AIR_LLVM_SYM_NONE;
  if (CL_RelocAddend(d->misc) != 0) return AIR_LLVM_SYM_NONE;
  const char *name = CL_RelocName(d->misc);
  if (!hcrt_llvm_valid_name(name)) return AIR_LLVM_SYM_NONE;
  uint64_t f64_mask = 0;
  for (unsigned j = 0; j < call->nargs && j < 64; ++j)
    if (al->f.call_args[call->arg_start + j].is_f64)
      f64_mask |= UINT64_C(1) << j;
  if (c->ncalls < 2048) {
    c->calls[c->ncalls].name = name;
    c->calls[c->ncalls].nargs = call->nargs;
    c->calls[c->ncalls].ret_f64 = call->ret_f64;
    c->calls[c->ncalls].f64_mask = f64_mask;
    c->ncalls++;
  }
  snprintf(name_out, cap, "__hcrt_fn_%s", name);
  return AIR_LLVM_SYM_DIRECT;
}

static void hcrt_llvm_emit_blob(HcrtStrBuf *out, unsigned fn_id, int idx,
                                const uint8_t *bytes, size_t len, size_t align) {
  hcrt_sb_printf(out, "@__hcrt_blob_%u_%d = private unnamed_addr constant [%zu x i8] c\"",
                 fn_id, idx, len);
  for (size_t i = 0; i < len; ++i)
    hcrt_sb_printf(out, "\\%02X", (unsigned)bytes[i]);
  hcrt_sb_printf(out, "\", align %zu\n", align ? align : 1);
}

static void hcrt_llvm_capture_aot_locked(const AirLower *al, CCmpCtrl *cc);
static void hcrt_llvm_capture_aot(const AirLower *al, CCmpCtrl *cc) {
  hcrt_llvm_acquire();
  hcrt_llvm_capture_aot_locked(al, cc);
  hcrt_llvm_release();
}

static void hcrt_llvm_capture_aot_locked(const AirLower *al, CCmpCtrl *cc) {
  if (!hcrt_llvm_ensure_init()) return;
  const char *fname = CL_AotFunName(cc);
  if (!fname || !*fname || !hcrt_llvm_valid_name(fname)) return;
  hcrt_llvm_state.total++;
  if (hcrt_llvm_has_str(hcrt_llvm_state.seen_fns, hcrt_llvm_state.n_seen, fname))
    return;

  HcrtLlvmFnCtx ctx;
  memset(&ctx, 0, sizeof ctx);
  ctx.al = al;
  ctx.fn_id = hcrt_llvm_state.fn_seq++;

  char llvm_name[192];
  snprintf(llvm_name, sizeof llvm_name, "__hcrt_fn_%s", fname);
  AirLlvmOptions opts = {
      .fn_name = llvm_name,
      .is_internal = 0,
      .no_red_zone = AIWN_ARCH_X86_64 ? 1 : 0,
#if AIWN_CAP_TLS_FS_SEGMENT
      .tls_fs_segment = 1,
#else
      .tls_fs_segment = 0,
#endif
#if defined(_WIN32) && AIWN_ARCH_X86_64
      .win64_cc = 1,
#else
      .win64_cc = 0,
#endif
#if AIWN_ARCH_AARCH64
      .tls_aarch64_x28 = 1,
#else
      .tls_aarch64_x28 = 0,
#endif
  };
  AirLlvmCallbacks cb = {
      .ctx = &ctx,
      .resolve_data = hcrt_llvm_resolve_data,
      .resolve_call = hcrt_llvm_resolve_call,
  };

  char *fn_ir = NULL;
  size_t fn_ir_len = 0;
  const char *why = air_emit_llvm_fn_str(&fn_ir, &fn_ir_len, &al->f, &opts, &cb);
  if (why || !fn_ir) {
    hcrt_llvm_state.declined++;
    hcrt_llvm_note_decline(why ? why : "oom");
    if (hcrt_llvm_state.trace)
      fprintf(stderr, "  decline fn=%s reason=%s\n", fname, why ? why : "oom");
    free(fn_ir);
    return;
  }

  for (int i = 0; i < al->ndata && i < 2048; ++i) {
    if (ctx.blob_used[i])
      hcrt_llvm_emit_blob(&hcrt_llvm_state.ll, ctx.fn_id, i,
                          al->data[i].bytes, al->data[i].len, al->data[i].align);
  }
  hcrt_sb_append(&hcrt_llvm_state.ll, fn_ir, fn_ir_len);
  free(fn_ir);

  hcrt_llvm_push_str(&hcrt_llvm_state.seen_fns, &hcrt_llvm_state.n_seen,
                     &hcrt_llvm_state.cap_seen, fname);
  for (unsigned i = 0; i < ctx.nslots; ++i)
    hcrt_llvm_push_slot(ctx.slots[i].name, ctx.slots[i].addend);
  for (unsigned i = 0; i < ctx.ncalls; ++i)
    hcrt_llvm_push_call(ctx.calls[i].name, ctx.calls[i].nargs,
                        ctx.calls[i].ret_f64, ctx.calls[i].f64_mask);
  hcrt_llvm_state.captured++;
}

static void hcrt_llvm_finish_locked(void);
void AiwnHcrtLlvmLtoFinish(void) {
  hcrt_llvm_acquire();
  hcrt_llvm_finish_locked();
  hcrt_llvm_release();
}

static void hcrt_llvm_finish_locked(void) {
  if (!hcrt_llvm_inited || !hcrt_llvm_state.active) return;
  hcrt_llvm_state.active = 0;

  HcrtStrBuf syms = {0};

  /* External/host callees not defined in HCRT2.BIN become `internal alwaysinline`
   * direct-slot tail-call wrappers so LLVM emits `call *__hcrt_slot_<name>(%rip)`
   * (or tail-jump) directly at every call site with zero trampoline hops and
   * zero per-arch trampoline assembly. */
  for (size_t i = 0; i < hcrt_llvm_state.n_calls; ++i) {
    const HcrtLlvmCallSig *cs = &hcrt_llvm_state.calls[i];
    if (hcrt_llvm_has_str(hcrt_llvm_state.seen_fns, hcrt_llvm_state.n_seen, cs->name))
      continue;
    hcrt_llvm_push_slot(cs->name, 0);
    char sym[224];
    hcrt_llvm_format_slot_sym(sym, sizeof sym, cs->name, 0);
    const char *rt = cs->ret_f64 ? "double" : "i64";
#if defined(_WIN32) && AIWN_ARCH_X86_64
    const char *cc_str = "win64cc ";
#else
    const char *cc_str = "";
#endif
    hcrt_sb_printf(&hcrt_llvm_state.ll, "define internal %s%s @__hcrt_fn_%s(",
                   cc_str, rt, cs->name);
    for (unsigned j = 0; j < cs->nargs; ++j)
      hcrt_sb_printf(&hcrt_llvm_state.ll, "%s%s %%a%u", j ? ", " : "",
                     (cs->f64_mask & (UINT64_C(1) << j)) ? "double" : "i64", j);
    hcrt_sb_printf(&hcrt_llvm_state.ll,
                   ") alwaysinline {\n"
                   "  %%fn = load ptr, ptr @__hcrt_slot_%s, align 8\n"
                   "  %%r = tail call %s%s %%fn(",
                   sym, cc_str, rt);
    for (unsigned j = 0; j < cs->nargs; ++j)
      hcrt_sb_printf(&hcrt_llvm_state.ll, "%s%s %%a%u", j ? ", " : "",
                     (cs->f64_mask & (UINT64_C(1) << j)) ? "double" : "i64", j);
    hcrt_sb_printf(&hcrt_llvm_state.ll, ")\n  ret %s %%r\n}\n", rt);
  }

  /* Forward compiler-generated freestanding libcalls (memmove/memcpy/memset)
   * directly to the host's vectorized MemCpy/MemSet via IET_IMM_I64 slots. */
  hcrt_llvm_push_slot("MemCpy", 0);
  hcrt_llvm_push_slot("MemSet", 0);
  {
#if AIWN_ARCH_AARCH64
    const char *extra_attr = " \"target-features\"=\"+reserve-x28\"";
#else
    const char *extra_attr = "";
#endif
    hcrt_sb_printf(&hcrt_llvm_state.ll,
                   "define dso_local ptr @memmove(ptr %%d, ptr %%s, i64 %%n)%s {\n"
                   "  %%fn = load ptr, ptr @__hcrt_slot_MemCpy, align 8\n"
                   "  %%r = tail call ptr %%fn(ptr %%d, ptr %%s, i64 %%n)\n"
                   "  ret ptr %%r\n"
                   "}\n"
                   "define dso_local ptr @memcpy(ptr %%d, ptr %%s, i64 %%n)%s {\n"
                   "  %%fn = load ptr, ptr @__hcrt_slot_MemCpy, align 8\n"
                   "  %%r = tail call ptr %%fn(ptr %%d, ptr %%s, i64 %%n)\n"
                   "  ret ptr %%r\n"
                   "}\n"
                   "define dso_local ptr @memset(ptr %%d, i32 %%c, i64 %%n)%s {\n"
                   "  %%fn = load ptr, ptr @__hcrt_slot_MemSet, align 8\n"
                   "  %%v = zext i32 %%c to i64\n"
                   "  %%r = tail call ptr %%fn(ptr %%d, i64 %%v, i64 %%n)\n"
                   "  ret ptr %%r\n"
                   "}\n"
                   "@llvm.compiler.used = appending global [3 x ptr] [ptr @memmove, ptr @memcpy, ptr @memset], section \"llvm.metadata\"\n",
                   extra_attr, extra_attr, extra_attr);
  }

  for (size_t i = 0; i < hcrt_llvm_state.n_slots; ++i)
    hcrt_sb_printf(&hcrt_llvm_state.ll,
                   "@__hcrt_slot_%s = dso_local global i64 0, align 8\n",
                   hcrt_llvm_state.slots[i].sym);

  size_t n_used = hcrt_llvm_state.n_seen + hcrt_llvm_state.n_slots;
  if (n_used > 0) {
    hcrt_sb_printf(&hcrt_llvm_state.ll, "@llvm.used = appending global [%zu x ptr] [\n", n_used);
    size_t idx = 0;
    for (size_t i = 0; i < hcrt_llvm_state.n_seen; ++i)
      hcrt_sb_printf(&hcrt_llvm_state.ll, "  ptr @__hcrt_fn_%s%s\n",
                     hcrt_llvm_state.seen_fns[i], (++idx < n_used) ? "," : "");
    for (size_t i = 0; i < hcrt_llvm_state.n_slots; ++i)
      hcrt_sb_printf(&hcrt_llvm_state.ll, "  ptr @__hcrt_slot_%s%s\n",
                     hcrt_llvm_state.slots[i].sym, (++idx < n_used) ? "," : "");
    hcrt_sb_puts(&hcrt_llvm_state.ll, "], section \"llvm.metadata\"\n");
  }
  /* Declare PIC Level = 2 explicitly so any downstream LTO plugin (including
   * mold -Wl,-r / LLVMgold) preserves RIP-relative PIC codegen instead of
   * falling back to static 32-bit jump-table relocations. */
  hcrt_sb_puts(&hcrt_llvm_state.ll,
               "!llvm.module.flags = !{!0}\n"
               "!0 = !{i32 8, !\"PIC Level\", i32 2}\n");

  hcrt_sb_printf(&syms, "meta\t%u\t%u\n",
                 hcrt_llvm_state.captured, hcrt_llvm_state.declined);
  for (size_t i = 0; i < hcrt_llvm_state.n_seen; ++i)
    hcrt_sb_printf(&syms, "fn\t%s\n", hcrt_llvm_state.seen_fns[i]);
  for (size_t i = 0; i < hcrt_llvm_state.n_slots; ++i)
    hcrt_sb_printf(&syms, "slot\t%s\t%s\t%lld\n",
                   hcrt_llvm_state.slots[i].sym,
                   hcrt_llvm_state.slots[i].name,
                   (long long)hcrt_llvm_state.slots[i].addend);

  char ll_path[512], syms_path[512];
  snprintf(ll_path, sizeof ll_path, "%s/hcrt_lto.ll", hcrt_llvm_state.dir);
  snprintf(syms_path, sizeof syms_path, "%s/hcrt_lto_syms.txt", hcrt_llvm_state.dir);

  if (hcrt_llvm_state.ll.oom || syms.oom) {
    fprintf(stderr, "HCRT-LLVM-LTO: out of memory; nothing written to %s\n",
            hcrt_llvm_state.dir);
  } else if (!AiwnHostWriteFile(ll_path, hcrt_llvm_state.ll.data,
                                hcrt_llvm_state.ll.len) ||
             !AiwnHostWriteFile(syms_path, syms.data, syms.len)) {
    /* The link step must not pick up a stale/partial pair. */
    fprintf(stderr, "HCRT-LLVM-LTO: failed to write %s or %s\n", ll_path,
            syms_path);
    remove(ll_path);
    remove(syms_path);
  }
  free(hcrt_llvm_state.ll.data);
  free(syms.data);

  fprintf(stderr, "HCRT-LLVM-LTO: emitted %u/%u unique AOT fns (declined %u, %zu slots) into %s\n",
          hcrt_llvm_state.captured,
          hcrt_llvm_state.captured + hcrt_llvm_state.declined,
          hcrt_llvm_state.declined, hcrt_llvm_state.n_slots, hcrt_llvm_state.dir);
  if (hcrt_llvm_state.trace) {
    for (unsigned i = 0; i < hcrt_llvm_state.n_declines; ++i)
      fprintf(stderr, "  declined[%u]: %s\n",
              hcrt_llvm_state.declines[i].count,
              hcrt_llvm_state.declines[i].reason);
  }

  for (size_t i = 0; i < hcrt_llvm_state.n_seen; ++i)
    free(hcrt_llvm_state.seen_fns[i]);
  free(hcrt_llvm_state.seen_fns);
  for (size_t i = 0; i < hcrt_llvm_state.n_slots; ++i) {
    free(hcrt_llvm_state.slots[i].sym);
    free(hcrt_llvm_state.slots[i].name);
  }
  free(hcrt_llvm_state.slots);
  for (size_t i = 0; i < hcrt_llvm_state.n_calls; ++i)
    free(hcrt_llvm_state.calls[i].name);
  free(hcrt_llvm_state.calls);
  memset(&hcrt_llvm_state, 0, sizeof hcrt_llvm_state);
}
/* Experiment selectors for the Clang .ll HCRT route. They only change which
 * AIR work feeds the captured module; the native path keeps its own copy. */
static inline int hcrt_llvm_route_requested(void) {
  return aiwn_env_snapshot().hcrt_llvm_route;
}
static inline int hcrt_llvm_early_capture(void) {
  return aiwn_env_snapshot().hcrt_llvm_early_capture;
}
static inline int hcrt_llvm_lean(void) {
  return aiwn_env_snapshot().hcrt_llvm_lean;
}
#else
static inline void hcrt_llvm_capture_aot(const AirLower *al, CCmpCtrl *cc) {
  (void)al;
  (void)cc;
}
static inline int hcrt_llvm_route_requested(void) { return 0; }
static inline int hcrt_llvm_early_capture(void) { return 0; }
static inline int hcrt_llvm_lean(void) { return 0; }
void AiwnHcrtLlvmLtoFinish(void) {}
#endif
#endif

/* ==== c/backend/e2k_publish.inc ==== */
#if defined(AIWN_TARGET_E2K_PUBLISH_ONLY)
/* AIR e2k byte publication. The backend emits guest ABI entries, never
 * directly callable native C functions. Complete validation before adding
 * AOT fixups so a rejected compile cannot leak partial relocation state. */
#include "air/e2k.h"
#include "../e2kconfig.h"

static uint32_t air_e2k_opt_flags(int is_aot) {
  AiwnEnv env = aiwn_env_snapshot();
  return is_aot ? env.e2k_opt_flags_aot : env.e2k_opt_flags_jit;
}

static int air_e2k_stats_enabled(void) {
  return aiwn_env_snapshot().e2k_stats;
}

#if AIR_EXPERIMENTAL_E2K_SSA
static uint8_t air_e2k_ssa_flags(int aot) {
  if (!aot) return 0;
  return aiwn_env_snapshot().e2k_ssa ? AIR_E2K_SSA_FRAME : 0;
}
#endif

#if AIR_EXPERIMENTAL_E2K_PACKED && defined(__iset__) && __iset__ >= 5
static unsigned air_e2k_packed_policy(void) {
  int p = aiwn_env_snapshot().e2k_packed;
  return p > 0 ? (unsigned)p : 0u;
}
static unsigned air_e2k_packed_banks(void) {
  int p = aiwn_env_snapshot().e2k_packed_banks;
  return p > 0 ? (unsigned)p : 0u;
}
#endif

#if AIR_EXPERIMENTAL_E2K_UNROLL
static unsigned air_e2k_unroll_factor(int aot) {
  AiwnEnv env = aiwn_env_snapshot();
  int policy = env.e2k_unroll;
#if AIWN_E2K_DEFAULT_AOT_UNROLL
  if (aot && policy == -2) return AIWN_E2K_DEFAULT_AOT_UNROLL;
#endif
#if AIR_EXPERIMENTAL_E2K_PACKED
  if (!aot && (policy < 0 || policy == 2 || policy == 4 || (policy & AIR_E2K_UNROLL_HARD))) {
    return env.e2k_jit_unroll ? AIR_E2K_UNROLL_JIT_SMALL : 0u;
  }
#endif
  return policy < 0 ? 0u : (unsigned)policy;
}
#endif

static void air_e2k_report_stats(CCmpCtrl *cc, int aot, const AirE2kStats *s) {
  const char *name = aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
  fprintf(stderr,
          "air-e2k-static mode=%s fn=%s bytes=%u packets=%u slots=%u pad=%u "
          "leaf=%u calls=%u returns=%u frame=%u gprs=%u window=%u "
          "spills=%u/%u live_calls=%u/%u return_pc=%u/%u caller_fp=%u/%u "
          "memory=%u/%u occupancy=%u,%u,%u,%u,%u,%u,%u\n",
          aot ? "aot" : "jit", name && *name ? name : "<anon>",
          s->code_bytes, s->packet_count, s->alu_slots, s->padding_bytes,
          s->is_leaf, s->call_sites, s->return_sites, s->frame_bytes,
          s->gpr_high_water, s->window_gprs, s->spills.loads, s->spills.stores,
          s->caller_saves.loads, s->caller_saves.stores,
          s->return_pc.loads, s->return_pc.stores, s->caller_fp.loads, s->caller_fp.stores,
          s->memory.loads, s->memory.stores,
          s->occupancy[0], s->occupancy[1], s->occupancy[2], s->occupancy[3],
          s->occupancy[4], s->occupancy[5], s->occupancy[6]);
}

static char *air_try_e2k(CCmpCtrl *cc, const CLIrArray *ir, CLFuncInfo *info,
                         int64_t *size, char **dbg, CHeapCtrl *heap,
                         const char **reason_out) {
  enum { CODE_PAGE = 4096, LITERAL_BYTES = 8, DATA_ALIGN = 16 };
  const char *why = "e2k code publication failed";
  AirCompileError detail = {0};
  AirMachineCode code = {0};
  AirRelocs relocs = {0};
  AirE2kStats stats = {0};
  AirE2kBlockMap blocks = {0};
  const int report_stats = air_e2k_stats_enabled();
  AirLower *al = air_get_ctx();
  void *allocation = NULL;
  const uint64_t image_off = info->is_aot ? (uint64_t)cc->backend_user_data3 : 0;
  if (!al) { why = "e2k lowering context allocation failed"; goto fail; }
  if (image_off > INT32_MAX || (image_off & 7)) {
    why = "e2k AOT entry offset is unsupported";
    goto fail;
  }

  air_reset_ctx(al);
  al->e2k_heap = heap;
  if (!air_lower_full(al, cc, ir, info, RT_UNDEF)) {
    why = al->err ? al->err : "e2k CIR lowering failed";
    goto fail;
  }
  if (al->f.bc_fail_fn) {
    // The JIT jumps to a guest entry, not the native AiwnBoundsFail address.
    // Share one void-returning STK gate across instrumented functions.
    void *reporter = CL_SymValByName("__air_e2k_bounds_fail");
    if (!reporter) { why = "missing e2k bounds reporter"; goto fail; }
    al->f.bc_fail_fn = (uintptr_t)reporter;
  }
  al->f.e2k_code_page_offset = (uint16_t)(image_off & (CODE_PAGE - 1));
  al->f.e2k_opt_flags = air_e2k_opt_flags(info->is_aot);
  al->f.use_cfg_analysis = info->is_aot;
#if AIR_EXPERIMENTAL_E2K_SSA
  al->f.e2k_ssa_flags = air_e2k_ssa_flags(info->is_aot);
#endif
#if AIR_EXPERIMENTAL_E2K_PACKED && defined(__iset__) && __iset__ >= 5
  /* Do not search cold interactive/JIT functions for source vectorization.
   * Auto packing still requires a private frame-span proof in AIR. */
  unsigned bulk=info->is_aot?air_e2k_packed_policy():0;
  al->f.e2k_packed_bulk=(uint8_t)bulk;
  al->f.e2k_packed_banks=(uint8_t)(bulk?air_e2k_packed_banks():0);
  al->f.e2k_packed_private=0;
  al->f.target_features&=~(unsigned)AIR_FEATURE_E2K_QP;
  if (bulk) al->f.target_features|=AIR_FEATURE_E2K_QP;
#endif
#if AIR_EXPERIMENTAL_E2K_UNROLL
  al->f.e2k_unroll_factor = (uint8_t)air_e2k_unroll_factor(info->is_aot);
#endif
  al->f.e2k_stats = report_stats ? &stats : NULL;
  al->f.e2k_blocks = NULL;
  // Anonymous compiler labels need no side table. Request original block
  // offsets only when the HolyC source declared a label that can be shown.
  for (int i = 0; dbg && i < al->nlabels; ++i) {
    CCodeMisc *m = al->labels[i].m;
    if (m->type != CMT_GOTO_LABEL || !m->str || !*m->str) continue;
    blocks.capacity = al->f.nb;
    blocks.offsets = malloc(sizeof(*blocks.offsets) * blocks.capacity);
    if (!blocks.offsets) { why = "e2k debug label allocation failed"; goto fail; }
    al->f.e2k_blocks = &blocks;
    break;
  }
  if (info->is_aot && AiwnIsBootstrapBuild() && AiwnPgoUseEnabled())
    AiwnPgoAttach(&al->f, CL_AotFunName(cc), &al->pgo_hints);
  if (!air_compile_detailed(AIR_TARGET_E2K, &al->f, &code, &relocs, &detail)) {
    al->f.block_counts = NULL;
    al->f.branch_prob = NULL;
    air_pgo_hints_free(&al->pgo_hints);
    why = detail.message ? detail.message : "e2k emission failed";
    goto fail;
  }
  al->f.block_counts = NULL;
  al->f.branch_prob = NULL;
  air_pgo_hints_free(&al->pgo_hints);
#if AIR_EXPERIMENTAL_E2K_PACKED
  if (report_stats && stats.packed_alu) {
    const char *name = info->is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    fprintf(stderr, "air-e2k-packed mode=%s fn=%s ops=%u quad_loads=%u "
            "quad_stores=%u banks=%u window=%u spills=%u code=%u "
            "bulk=%u dual=%u peak_loads=%u peak_stores=%u\n",
            info->is_aot ? "aot" : "jit", name && *name ? name : "<anon>",
            stats.packed_alu, stats.packed_quad_loads, stats.packed_quad_stores,
            stats.packed_banks, stats.window_gprs, stats.spill_slots, stats.code_bytes,
            stats.packed_bulk, stats.packed_dual, stats.packed_peak_loads, stats.packed_peak_stores);
  }
#endif
#if AIR_EXPERIMENTAL_E2K_UNROLL
  if (report_stats && stats.unroll_factor) {
    const char *name = info->is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    fprintf(stderr, "air-e2k-unroll mode=%s fn=%s nodes=%d factor=%u exact=%u "
            "body_packets=%u body_slots=%u body_nops=%u bytes=%u window=%u spills=%u\n",
            info->is_aot ? "aot" : "jit", name && *name ? name : "<anon>", ir->n_order,
            stats.unroll_factor, stats.unroll_exact_iterations, stats.unroll_body_packets,
            stats.unroll_body_alu_slots, stats.unroll_body_nop_cycles, stats.code_bytes,
            stats.window_gprs, stats.spill_slots);
  }
#endif
  if (!code.size || code.size > INT32_MAX - DATA_ALIGN) {
    why = "e2k emitted code size is unsupported";
    goto fail;
  }

  size_t end = code.size;
  if (al->ndata)
    end += (-(end + (size_t)image_off)) & (DATA_ALIGN - 1);
  for (int i = 0; i < al->ndata; ++i) {
    DataItem *d = &al->data[i];
    if (!d->align || d->align > DATA_ALIGN || (d->align & (d->align - 1)) ||
        d->kind == DK_JMPTAB || d->kind == DK_JIT_ENTRY) {
      why = "unsupported e2k data item layout";
      goto fail;
    }
    end += (-(end + (size_t)image_off)) & (d->align - 1);
    if (end > INT32_MAX || d->len > INT32_MAX - end) {
      why = "e2k data layout overflow";
      goto fail;
    }
    d->off = end;
    end += d->len;
  }

  for (size_t i = 0; i < relocs.count; ++i) {
    const AirReloc *r = &relocs.items[i];
    if (r->kind != AIR_RELOC_E2K_LITERAL64 || r->count != LITERAL_BYTES ||
        r->id >= (unsigned)al->ndata || (r->site & 3) ||
        r->site > code.size || code.size - r->site < LITERAL_BYTES) {
      why = "invalid e2k literal relocation";
      goto fail;
    }
    const DataItem *d = &al->data[r->id];
    int64_t offset;
    if (d->kind == DK_SHORT) {
      if (!info->is_aot || !d->misc || !CL_RelocName(d->misc) ||
          !*CL_RelocName(d->misc) ||
          __builtin_add_overflow(CL_MiscLo(d->misc), r->addend, &offset) ||
          offset < INT32_MIN || offset > INT32_MAX) {
        why = "invalid e2k symbol relocation";
        goto fail;
      }
    } else {
      if (__builtin_add_overflow((int64_t)d->off, r->addend, &offset) ||
          offset < 0 || (uint64_t)offset > end ||
          (info->is_aot && image_off + (uint64_t)offset > INT32_MAX)) {
        why = "invalid e2k module data relocation";
        goto fail;
      }
    }
  }

  /* Keep the same RX residue assumed during packet layout. The allocator's
   * negative-offset marker is only needed when the returned address moved.
   * Raw RW and RX aliases get the same padding, even if not the same VMA. */
  allocation = CL_CodeAlloc(heap, (int64_t)(end + CODE_PAGE + sizeof(int64_t)));
  if (!allocation) { why = "e2k code heap allocation failed"; goto fail; }
  unsigned char *rw = CL_CodeWritePtr(allocation);
  size_t pad = ((size_t)al->f.e2k_code_page_offset - (uintptr_t)allocation)
               & (CODE_PAGE - 1);
  if (pad && pad < sizeof(int64_t)) pad += CODE_PAGE;
  unsigned char *base = rw + pad;
  char *entry = aiwn_publish_code_ptr(base);
  if (((uintptr_t)entry & (CODE_PAGE - 1)) != al->f.e2k_code_page_offset) {
    why = "e2k RX placement does not match the emitter layout";
    goto fail;
  }
  if (pad) {
    int64_t marker = -(int64_t)pad;
    memcpy(base - sizeof marker, &marker, sizeof marker);
  }
  memcpy(base, code.bytes, code.size);
  memset(base + code.size, 0, end - code.size);
  for (int i = 0; i < al->ndata; ++i) {
    DataItem *d = &al->data[i];
    if (d->len && d->bytes) memcpy(base + d->off, d->bytes, d->len);
    if (info->is_aot && d->kind == DK_PGO_PTR) {
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(base + d->off),
                        "__aiwn_pgo_counters", (int64_t)d->pgo_byte_off,
                        11 /* IET_IMM_I64 */, 8);
    }
    if (info->is_aot && d->kind == DK_AOT_SYM && d->sym_name) {
      /* air_helper_addr() emits AIR_DATA_ADDR(slot) followed by a 64-bit load
       * from that slot. Patch the 8-byte data slot with IET_IMM_I64 so the
       * code literal below resolves to the slot's module address via
       * AIWN_IET_E2K_MODULE64 (patching the literal directly would dereference
       * the callee's first instruction word as a code pointer). */
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(base + d->off), d->sym_name,
                        0, 11 /* IET_IMM_I64 */, 8);
    }
    if (d->kind == DK_RELOC && d->misc) {
      if (!info->is_aot) {
        uint64_t fallback = (uintptr_t)CL_DoNothingAddr();
        memcpy(base + d->off, &fallback, sizeof fallback);
      }
      CL_FinalizeRelocEx(d->misc, base + d->off, info->is_aot);
    }
  }
  for (size_t i = 0; i < relocs.count; ++i) {
    const AirReloc *r = &relocs.items[i];
    DataItem *d = &al->data[r->id];
    unsigned char *site = base + r->site;
    if (d->kind == DK_SHORT) {
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(site), CL_RelocName(d->misc),
                        CL_MiscLo(d->misc) + r->addend, AIWN_IET_E2K_LITERAL64, LITERAL_BYTES);
    } else if (info->is_aot) {
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(site), "",
                        (int64_t)image_off + (int64_t)d->off + r->addend,
                        AIWN_IET_E2K_MODULE64, LITERAL_BYTES);
    } else {
      const uint64_t absolute = (uintptr_t)entry + (int64_t)d->off + r->addend;
      asm_write_patch(site, 4, absolute >> 32);
      asm_write_patch(site + 4, 4, (uint32_t)absolute);
    }
  }
  aiwn_flush_code(base, end);

  uint64_t f64mask = 0;
  for (unsigned i = 0; i < al->f.argc && i < 64; ++i)
    if (al->f.param_f64[i]) f64mask |= UINT64_C(1) << i;
  fnsig_add((uintptr_t)entry, al->f.argc, f64mask, al->f.is_vararg);
  if (size) *size = (int64_t)end;
  if (report_stats) air_e2k_report_stats(cc, info->is_aot, &stats);
#if AIR_EXPERIMENTAL_E2K_SSA
  if (report_stats && stats.ssa_slots) {
    const char *name = CL_AotFunName(cc);
    fprintf(stderr, "air-e2k-ssa mode=aot fn=%s homes=%u merges=%u loads=%u "
            "stores=%u dead_stores=%u bytes=%u packets=%u frame=%u window=%u spills=%u\n",
            name && *name ? name : "<anon>", stats.ssa_slots, stats.ssa_merge_live_ins,
            stats.ssa_loads, stats.ssa_stores, stats.ssa_dead_stores,
            stats.code_bytes, stats.packet_count, stats.frame_bytes, stats.window_gprs,
            stats.spill_slots);
  }
#endif
  al->f.e2k_stats = NULL;
  al->f.e2k_blocks = NULL;
  if (blocks.offsets) {
    for (int i = 0; i < al->nlabels; ++i) {
      CCodeMisc *m = al->labels[i].m;
      unsigned k = al->labels[i].block;
      // Do not resurrect dead blocks or use the nearest surviving label.
      if (m->type == CMT_GOTO_LABEL && m->str && *m->str && k < blocks.capacity &&
          blocks.offsets[k] < code.size && !(blocks.offsets[k] & 7))
        CL_FinalizeJmpTab(m, entry + blocks.offsets[k]);
    }
    free(blocks.offsets);
  }
  /* Keep the returned allocation size inclusive of data for the loader.
   * The e2k HolyC handoff uses its first debug word for the exclusive
   * end of text. Arbitrary static data can look like valid packets. */
  if (dbg) dbg[0] = entry + code.size;
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 = 0;
  air_machine_code_dispose(&code);
  air_relocs_dispose(&relocs);
  return entry;

fail:
  if (al) {
    al->f.e2k_stats = NULL;
    al->f.e2k_blocks = NULL;
  }
  free(blocks.offsets);
  if (allocation) A_FREE(allocation);
  air_machine_code_dispose(&code);
  air_relocs_dispose(&relocs);
  if (reason_out) *reason_out = why;
  return NULL;
}
#endif
