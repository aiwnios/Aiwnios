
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
  DO_REV(holyc_regva_count,
         const HolyRegvaBinding *b=&holyc_regva_rows[i];
         if (b->public_entry==entry && b->generation &&
             b->generation==CL_TierOwnerGeneration((void *)entry,b->heap))
           return b);
  return NULL;
}

static void holyc_regva_publish(HolyRegvaPeer *peer, void *pub, void *alternate,
                                CHeapCtrl *heap, CCmpCtrl *cc) {
  PV(!peer->size || holyc_regva_count==REGVA_ROWS);
  const int64_t gen=CL_TierOwnerGeneration(pub,heap);
  PV(!gen);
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
  P(v->op!=AIR_SHL || air_int_width(v->type)!=64, false);
  const AirValue *shift=&f->v[v->b], *masked=&f->v[v->a];
  P(shift->op!=AIR_IMM || shift->imm!=3 || masked->op!=AIR_AND ||
        air_int_width(masked->type)!=64, false);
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
  DOi(w, REGVA_WORDS,
      unsigned addr=at+n;
      if (!w) base=addr;
      inserted[n++]=(AirValue){.op=AIR_FRAME_ADDR,.type=AIR_I64,.imm=off+8*(unsigned)w};
      unsigned word=at+n;
      inserted[n++]=(AirValue){.op=AIR_ARG,.type=AIR_I64,.imm=first_word+(unsigned)w};
      inserted[n++]=(AirValue){.op=AIR_STORE,.type=AIR_I64,.a=addr,.b=word,.aux=8});
  unsigned address=at+n;
  inserted[n++]=(AirValue){.op=AIR_ADD,.type=AIR_I64,.a=base,.b=scaled};
  P(!air_inline_insert_values(f,b,at,inserted,n), false);
  f->v[at+n].a=address;
  return true;
}

static bool holyc_regva_plan(AirFunction *f, const AirLower *al,
                            HolyRegvaBinding *out) {
  P(!f->nb || f->nb>32 || f->nv>REGVA_VALUES || !f->is_vararg ||
        f->argc<2 || f->argc>REGVA_FIXED+2 || f->is_aot || !f->param_f64 ||
        f->param_stack || f->sysv_ret_abi || f->nasms || f->npins || f->ncalls ||
        f->nswitches || f->has_setjmp || f->bc_fail_fn || f->extra_frame ||
        f->frame_size<0 || f->frame_size>65536 || f->neg_span<0 || f->neg_span>65536 ||
        al->ndata || !al->has_argv_var || !air_valid(f), false);
  const unsigned argv_idx=f->argc-1;
  P(f->param_f64[argv_idx] || f->param_f64[argv_idx-1], false);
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
  P(root==UINT32_MAX || home_store==UINT32_MAX || var_store==UINT32_MAX, false);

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
    int arity=air_mode_arity(v->op, v->aux);
    P(!AIWN_BETWEEN(arity, 0, 3), false);
    DOi(j, arity, P(role[args[j]]!=RV_PLAIN, false));
  }
  P((dynamic_addr==UINT32_MAX)!=(dynamic_read==UINT32_MAX), false);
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
  DO(fixed, out->float_mask|=(unsigned)p[i]<<i);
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
  DOi(j, MAX_SIG, values[j]=UINT32_MAX);
  unsigned first=f->block[0].start,end=f->block[0].end,n=0;
  P(first==end || air_mode_arity(f->v[first].op, f->v[first].aux)!=0 || f->argc>MAX_SIG, true);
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
  P(n<2, true);
  P(!air_inline_insert_values(f,0,first,incoming,n), false);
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
  PV(!holyc_regva_enabled() || !holyc_regva_profile_active() ||
     holyc_regva_count==REGVA_ROWS ||
     !fun || !al->f.is_vararg || al->is_aot ||
     al->f.nv>REGVA_VALUES || al->f.nb>32 || al->f.ncalls || al->f.nasms ||
     al->ndata || !al->has_argv_var ||
     (fun->base.base.base.type&(HC_HTT_FUN|HC_HTF_IMPORT))!=HC_HTT_FUN ||
     (fun->base.flags&0x3f00u) || fun->base.ptr_stars_cnt);
  /* The private lane doesn't inherit explicit arg-pop, interrupt, raw
   * register overrides, foreign metadata, or F32/posit fixed parameters. */
  int raw=air_holyc_result(cc);
  PV(!AIWN_IN(raw, RT_I64i, RT_U64i, RT_F64, RT_U0));
  const HcCMemberLst *m=fun->base.member_lst_and_root;
  PV(!AIWN_BETWEEN(fun->arg_cnt, 0, REGVA_FIXED) ||
     (uint64_t)fun->arg_cnt+2!=al->f.argc);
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
  P(b->oom, 0);
  AIWN_VEC_GROW_MIN(b->data, b->cap, b->len + extra + 1, 65536, b->oom = 1; return 0);
  return 1;
}

static void hcrt_sb_append(HcrtStrBuf *b, const char *s, size_t n) {
  PV(!n || !hcrt_sb_reserve(b, n));
  memcpy(b->data + b->len, s, n);
  b->len += n;
  b->data[b->len] = '\0';
}

static void hcrt_sb_puts(HcrtStrBuf *b, const char *s) {
  hcrt_sb_append(b, s, strlen(s));
}

static void hcrt_sb_printf(HcrtStrBuf *b, const char *fmt, ...) {
  PV(b->oom);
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
  P(!s || !*s || strlen(s) > HCRT_LLVM_MAX_NAME, 0);
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
    P(!AIWN_BETWEEN(*p, 'a', 'z') && !AIWN_BETWEEN(*p, 'A', 'Z') &&
          !AIWN_BETWEEN(*p, '0', '9') && *p != '_', 0);
  return 1;
}

static int hcrt_llvm_has_str(char **arr, size_t n, const char *s) {
  DO(n, P(!strcmp(arr[i], s), 1));
  return 0;
}

static int hcrt_vec_grow(void **arr, size_t *cap, size_t n, size_t elem) {
  P(n < *cap, 1);
  size_t nc = *cap ? *cap * 2 : 256;
  void *p = realloc(*arr, nc * elem);
  P(!p, 0);
  *arr = p;
  *cap = nc;
  return 1;
}

static void hcrt_llvm_push_str(char ***arr, size_t *n, size_t *cap, const char *s) {
  PV(hcrt_llvm_has_str(*arr, *n, s) ||
     !hcrt_vec_grow((void **)arr, cap, *n, sizeof **arr));
  (*arr)[(*n)++] = strdup(s);
}

static int hcrt_llvm_valid_sym(const char *s) {
  P(!s || !*s, 0);
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
    P(!AIWN_BETWEEN(*p, 0x21, 0x7e), 0);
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
    if (AIWN_BETWEEN(*p, 'a', 'z') || AIWN_BETWEEN(*p, 'A', 'Z') ||
        AIWN_BETWEEN(*p, '0', '9') || *p == '_') {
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
  DO(hcrt_llvm_state.n_slots,
     PV(!strcmp(hcrt_llvm_state.slots[i].sym, sym)));
  PV(!hcrt_vec_grow((void **)&hcrt_llvm_state.slots, &hcrt_llvm_state.cap_slots,
                    hcrt_llvm_state.n_slots, sizeof *hcrt_llvm_state.slots));
  hcrt_llvm_state.slots[hcrt_llvm_state.n_slots++] =
      (HcrtLlvmSlot){strdup(sym), strdup(name), addend};
}

static void hcrt_llvm_push_call(const char *name, unsigned nargs, int ret_f64,
                                uint64_t f64_mask) {
  DO(hcrt_llvm_state.n_calls,
     PV(!strcmp(hcrt_llvm_state.calls[i].name, name)));
  PV(!hcrt_vec_grow((void **)&hcrt_llvm_state.calls, &hcrt_llvm_state.cap_calls,
                    hcrt_llvm_state.n_calls, sizeof *hcrt_llvm_state.calls));
  hcrt_llvm_state.calls[hcrt_llvm_state.n_calls++] =
      (HcrtLlvmCallSig){strdup(name), nargs, ret_f64, f64_mask};
}

static void hcrt_llvm_note_decline(const char *why) {
  PV(!hcrt_llvm_state.trace || !why);
  DO(hcrt_llvm_state.n_declines,
     if (!strcmp(hcrt_llvm_state.declines[i].reason, why)) {
       hcrt_llvm_state.declines[i].count++;
       return;
     });
  if (hcrt_llvm_state.n_declines < 64) {
    hcrt_llvm_state.declines[hcrt_llvm_state.n_declines].reason = why;
    hcrt_llvm_state.declines[hcrt_llvm_state.n_declines].count = 1;
    hcrt_llvm_state.n_declines++;
  }
}

static int hcrt_llvm_ensure_init(void) {
  P(hcrt_llvm_inited, hcrt_llvm_state.active && !hcrt_llvm_state.ll.oom);
  hcrt_llvm_inited = 1;
  const char *dir = getenv("AIWN_HCRT_LLVM_LTO_DIR");
  P(!dir || !*dir, 0);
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
  P(!hcrt_llvm_valid_sym(name), AIR_LLVM_SYM_NONE);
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
  P(data_idx < 0 || data_idx >= al->ndata, AIR_LLVM_SYM_NONE);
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
  P(idx < 0 || idx >= al->ndata, AIR_LLVM_SYM_NONE);
  const DataItem *d = &al->data[idx];
  P((d->kind != DK_SHORT && d->kind != DK_RELOC) || !d->misc, AIR_LLVM_SYM_NONE);
  P(CL_RelocAddend(d->misc) != 0, AIR_LLVM_SYM_NONE);
  const char *name = CL_RelocName(d->misc);
  P(!hcrt_llvm_valid_name(name), AIR_LLVM_SYM_NONE);
  uint64_t f64_mask = 0;
  DOi(j, AIWN_MIN(call->nargs, 64u),
      if (al->f.call_args[call->arg_start + j].is_f64)
        f64_mask |= UINT64_C(1) << j);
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
  DO(len, hcrt_sb_printf(out, "\\%02X", (unsigned)bytes[i]));
  hcrt_sb_printf(out, "\", align %zu\n", align ? align : 1);
}

static void hcrt_llvm_capture_aot_locked(const AirLower *al, CCmpCtrl *cc);
static void hcrt_llvm_capture_aot(const AirLower *al, CCmpCtrl *cc) {
  hcrt_llvm_acquire();
  hcrt_llvm_capture_aot_locked(al, cc);
  hcrt_llvm_release();
}

static void hcrt_llvm_capture_aot_locked(const AirLower *al, CCmpCtrl *cc) {
  PV(!hcrt_llvm_ensure_init());
  const char *fname = CL_AotFunName(cc);
  PV(!fname || !*fname || !hcrt_llvm_valid_name(fname));
  hcrt_llvm_state.total++;
  PV(hcrt_llvm_has_str(hcrt_llvm_state.seen_fns, hcrt_llvm_state.n_seen, fname));

  HcrtLlvmFnCtx ctx;
  ZERO_OBJ(ctx);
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

  DO(AIWN_MIN(al->ndata, 2048),
     if (ctx.blob_used[i])
       hcrt_llvm_emit_blob(&hcrt_llvm_state.ll, ctx.fn_id, (int)i,
                           al->data[i].bytes, al->data[i].len, al->data[i].align));
  hcrt_sb_append(&hcrt_llvm_state.ll, fn_ir, fn_ir_len);
  free(fn_ir);

  hcrt_llvm_push_str(&hcrt_llvm_state.seen_fns, &hcrt_llvm_state.n_seen,
                     &hcrt_llvm_state.cap_seen, fname);
  DO(ctx.nslots, hcrt_llvm_push_slot(ctx.slots[i].name, ctx.slots[i].addend));
  DO(ctx.ncalls, hcrt_llvm_push_call(ctx.calls[i].name, ctx.calls[i].nargs,
                                     ctx.calls[i].ret_f64, ctx.calls[i].f64_mask));
  hcrt_llvm_state.captured++;
}

static void hcrt_llvm_finish_locked(void);
void AiwnHcrtLlvmLtoFinish(void) {
  hcrt_llvm_acquire();
  hcrt_llvm_finish_locked();
  hcrt_llvm_release();
}

static void hcrt_llvm_finish_locked(void) {
  PV(!hcrt_llvm_inited || !hcrt_llvm_state.active);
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
    DOi(j, cs->nargs,
        hcrt_sb_printf(&hcrt_llvm_state.ll, "%s%s %%a%u", j ? ", " : "",
                       (cs->f64_mask & (UINT64_C(1) << j)) ? "double" : "i64", (unsigned)j));
    hcrt_sb_printf(&hcrt_llvm_state.ll,
                   ") alwaysinline {\n"
                   "  %%fn = load ptr, ptr @__hcrt_slot_%s, align 8\n"
                   "  %%r = tail call %s%s %%fn(",
                   sym, cc_str, rt);
    DOi(j, cs->nargs,
        hcrt_sb_printf(&hcrt_llvm_state.ll, "%s%s %%a%u", j ? ", " : "",
                       (cs->f64_mask & (UINT64_C(1) << j)) ? "double" : "i64", (unsigned)j));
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

  DO(hcrt_llvm_state.n_slots,
     hcrt_sb_printf(&hcrt_llvm_state.ll,
                    "@__hcrt_slot_%s = dso_local global i64 0, align 8\n",
                    hcrt_llvm_state.slots[i].sym));

  size_t n_used = hcrt_llvm_state.n_seen + hcrt_llvm_state.n_slots;
  if (n_used > 0) {
    hcrt_sb_printf(&hcrt_llvm_state.ll, "@llvm.used = appending global [%zu x ptr] [\n", n_used);
    size_t idx = 0;
    DO(hcrt_llvm_state.n_seen,
       hcrt_sb_printf(&hcrt_llvm_state.ll, "  ptr @__hcrt_fn_%s%s\n",
                      hcrt_llvm_state.seen_fns[i], (++idx < n_used) ? "," : ""));
    DO(hcrt_llvm_state.n_slots,
       hcrt_sb_printf(&hcrt_llvm_state.ll, "  ptr @__hcrt_slot_%s%s\n",
                      hcrt_llvm_state.slots[i].sym, (++idx < n_used) ? "," : ""));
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
  DO(hcrt_llvm_state.n_seen,
     hcrt_sb_printf(&syms, "fn\t%s\n", hcrt_llvm_state.seen_fns[i]));
  DO(hcrt_llvm_state.n_slots,
     hcrt_sb_printf(&syms, "slot\t%s\t%s\t%lld\n",
                    hcrt_llvm_state.slots[i].sym,
                    hcrt_llvm_state.slots[i].name,
                    (long long)hcrt_llvm_state.slots[i].addend));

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
    DO(hcrt_llvm_state.n_declines,
       fprintf(stderr, "  declined[%u]: %s\n",
               hcrt_llvm_state.declines[i].count,
               hcrt_llvm_state.declines[i].reason));
  }

  DO(hcrt_llvm_state.n_seen, free(hcrt_llvm_state.seen_fns[i]));
  free(hcrt_llvm_state.seen_fns);
  DO(hcrt_llvm_state.n_slots,
     free(hcrt_llvm_state.slots[i].sym);
     free(hcrt_llvm_state.slots[i].name));
  free(hcrt_llvm_state.slots);
  DO(hcrt_llvm_state.n_calls, free(hcrt_llvm_state.calls[i].name));
  free(hcrt_llvm_state.calls);
  ZERO_OBJ(hcrt_llvm_state);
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
  (void)aot;
  return aiwn_env_snapshot().e2k_ssa ? AIR_E2K_SSA_FRAME : 0;
}
#endif

static void air_e2k_setup_middle_end(AirLower *al, int is_aot) {
  int opt_level = CL_GetOptLevel(is_aot ? 0 : 1);
  if (opt_level < 0) opt_level = 2;
  al->f.use_cfg_analysis = (uint8_t)(is_aot || (al->f.e2k_opt_flags != 0 && opt_level >= 1));
  if (opt_level >= 2 && !al->f.nasms && !al->f.npins && !al->f.e2k_blocks) {
    al->f.enable_unroll = 1;
    al->f.x64_opt_flags |= AIR_X64_OPT_CFG_THREAD | AIR_X64_OPT_STRICT_ALIAS |
                           AIR_X64_OPT_VAR_HOME_REUSE | AIR_X64_OPT_REMAT |
                           AIR_OPT_FEATURES;
    air_features_set(&al->f.features, AIR_OPT_FEATURE_NARROW_STORE_LOAD, 1);
    air_features_set(&al->f.features, AIR_OPT_FEATURE_DOMINATED_FACTS, 1);
  }
}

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
          "memory=%u/%u dam=%u aau=%u occupancy=%u,%u,%u,%u,%u,%u,%u\n",
          aot ? "aot" : "jit", name && *name ? name : "<anon>",
          s->code_bytes, s->packet_count, s->alu_slots, s->padding_bytes,
          s->is_leaf, s->call_sites, s->return_sites, s->frame_bytes,
          s->gpr_high_water, s->window_gprs, s->spills.loads, s->spills.stores,
          s->caller_saves.loads, s->caller_saves.stores,
          s->return_pc.loads, s->return_pc.stores, s->caller_fp.loads, s->caller_fp.stores,
          s->memory.loads, s->memory.stores, s->dam_spec_loads, s->aau_streams,
          s->occupancy[0], s->occupancy[1], s->occupancy[2], s->occupancy[3],
          s->occupancy[4], s->occupancy[5], s->occupancy[6]);
}

static char *air_e2k_publish_compiled(
    CCmpCtrl *cc, AirLower *al, const CLFuncInfo *info, uint64_t image_off,
    AirMachineCode *code, AirRelocs *relocs, AirE2kBlockMap *blocks,
    const AirE2kStats *stats, int report_stats, int n_order,
    int64_t *size, char **dbg, CHeapCtrl *heap, const char **reason_out) {
  enum { CODE_PAGE = 4096, LITERAL_BYTES = 8, DATA_ALIGN = 16 };
  const char *why = "e2k code publication failed";
  void *allocation = NULL;

#if AIR_EXPERIMENTAL_E2K_PACKED
  if (report_stats && stats && stats->packed_alu) {
    const char *name = info->is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    fprintf(stderr, "air-e2k-packed mode=%s fn=%s ops=%u quad_loads=%u "
            "quad_stores=%u banks=%u window=%u spills=%u code=%u "
            "bulk=%u dual=%u peak_loads=%u peak_stores=%u\n",
            info->is_aot ? "aot" : "jit", name && *name ? name : "<anon>",
            stats->packed_alu, stats->packed_quad_loads, stats->packed_quad_stores,
            stats->packed_banks, stats->window_gprs, stats->spill_slots, stats->code_bytes,
            stats->packed_bulk, stats->packed_dual, stats->packed_peak_loads, stats->packed_peak_stores);
  }
#endif
#if AIR_EXPERIMENTAL_E2K_UNROLL
  if (report_stats && stats && stats->unroll_factor) {
    const char *name = info->is_aot ? CL_AotFunName(cc) : CL_CurFuncName(cc);
    fprintf(stderr, "air-e2k-unroll mode=%s fn=%s nodes=%d factor=%u exact=%u "
            "body_packets=%u body_slots=%u body_nops=%u bytes=%u window=%u spills=%u\n",
            info->is_aot ? "aot" : "jit", name && *name ? name : "<anon>", n_order,
            stats->unroll_factor, stats->unroll_exact_iterations, stats->unroll_body_packets,
            stats->unroll_body_alu_slots, stats->unroll_body_nop_cycles, stats->code_bytes,
            stats->window_gprs, stats->spill_slots);
  }
#else
  (void)n_order;
#endif
  if (!code->size || code->size > INT32_MAX - DATA_ALIGN) {
    why = "e2k emitted code size is unsupported";
    goto fail;
  }

  size_t end = code->size;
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

  for (size_t i = 0; i < relocs->count; ++i) {
    const AirReloc *r = &relocs->items[i];
    if (r->kind != AIR_RELOC_E2K_LITERAL64 || r->count != LITERAL_BYTES ||
        r->id >= (unsigned)al->ndata || (r->site & 3) ||
        r->site > code->size || code->size - r->site < LITERAL_BYTES) {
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
  if (pad)
    AIWN_STORE_AS(int64_t, base - sizeof(int64_t), -(int64_t)pad);
  memcpy(base, code->bytes, code->size);
  memset(base + code->size, 0, end - code->size);
  for (int i = 0; i < al->ndata; ++i) {
    DataItem *d = &al->data[i];
    if (d->len && d->bytes) memcpy(base + d->off, d->bytes, d->len);
    if (info->is_aot && d->kind == DK_PGO_PTR) {
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(base + d->off),
                        "__aiwn_pgo_counters", (int64_t)d->pgo_byte_off,
                        11 /* IET_IMM_I64 */, 8);
    }
    if (info->is_aot && d->kind == DK_AOT_SYM && d->sym_name) {
      CL_AotAsmRelocAdd(aiwn_publish_code_ptr(base + d->off), d->sym_name,
                        0, 11 /* IET_IMM_I64 */, 8);
    }
    if (d->kind == DK_RELOC && d->misc) {
      if (!info->is_aot)
        AIWN_STORE_AS(uint64_t, base + d->off, (uintptr_t)CL_DoNothingAddr());
      CL_FinalizeRelocEx(d->misc, base + d->off, info->is_aot);
    }
  }
  for (size_t i = 0; i < relocs->count; ++i) {
    const AirReloc *r = &relocs->items[i];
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
  DO(AIWN_MIN(al->f.argc, 64u),
     if (al->f.param_f64[i]) f64mask |= UINT64_C(1) << i);
  fnsig_add((uintptr_t)entry, al->f.argc, f64mask, al->f.is_vararg);
  if (size) *size = (int64_t)end;
  if (report_stats && stats) air_e2k_report_stats(cc, info->is_aot, stats);
#if AIR_EXPERIMENTAL_E2K_SSA
  if (report_stats && stats && stats->ssa_slots) {
    const char *name = CL_AotFunName(cc);
    fprintf(stderr, "air-e2k-ssa mode=aot fn=%s homes=%u merges=%u loads=%u "
            "stores=%u dead_stores=%u bytes=%u packets=%u frame=%u window=%u spills=%u\n",
            name && *name ? name : "<anon>", stats->ssa_slots, stats->ssa_merge_live_ins,
            stats->ssa_loads, stats->ssa_stores, stats->ssa_dead_stores,
            stats->code_bytes, stats->packet_count, stats->frame_bytes, stats->window_gprs,
            stats->spill_slots);
  }
#endif
  al->f.e2k_stats = NULL;
  al->f.e2k_blocks = NULL;
  if (blocks && blocks->offsets) {
    for (int i = 0; i < al->nlabels; ++i) {
      CCodeMisc *m = al->labels[i].m;
      unsigned k = al->labels[i].block;
      if (m->type == CMT_GOTO_LABEL && m->str && *m->str && k < blocks->capacity &&
          blocks->offsets[k] < code->size && !(blocks->offsets[k] & 7))
        CL_FinalizeJmpTab(m, entry + blocks->offsets[k]);
    }
    free(blocks->offsets);
    blocks->offsets = NULL;
  }
  if (dbg) dbg[0] = entry + code->size;
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 = 0;
  air_machine_code_dispose(code);
  air_relocs_dispose(relocs);
  return entry;

fail:
  if (al) {
    al->f.e2k_stats = NULL;
    al->f.e2k_blocks = NULL;
  }
  if (blocks && blocks->offsets) {
    free(blocks->offsets);
    blocks->offsets = NULL;
  }
  if (allocation) A_FREE(allocation);
  air_machine_code_dispose(code);
  air_relocs_dispose(relocs);
  if (reason_out) *reason_out = why;
  return NULL;
}

static char *air_try_e2k(CCmpCtrl *cc, const CLIrArray *ir, CLFuncInfo *info,
                         int64_t *size, char **dbg, CHeapCtrl *heap,
                         const char **reason_out) {
  enum { CODE_PAGE = 4096 };
  const char *why = "e2k code publication failed";
  AirCompileError detail = {0};
  AirMachineCode code = {0};
  AirRelocs relocs = {0};
  AirE2kStats stats = {0};
  AirE2kBlockMap blocks = {0};
  const int report_stats = air_e2k_stats_enabled();
  AirLower *al = air_get_ctx();
  const uint64_t image_off = info->is_aot ? (uint64_t)cc->backend_user_data3 : 0;
  if (!al) { why = "e2k lowering context allocation failed"; goto fail; }
  if (image_off > INT32_MAX || (image_off & 7)) {
    why = "e2k AOT entry offset is unsupported";
    goto fail;
  }

  air_reset_ctx(al);
  al->f.skip_verify = !CL_GetVerifyCode();
  al->e2k_heap = heap;
  al->bootstrap_licm = AiwnIsBootstrapBuild() ? aiwn_env_snapshot().block_licm : 0;
  if (!air_lower_full(al, cc, ir, info)) {
    why = al->err ? al->err : "e2k CIR lowering failed";
    goto fail;
  }
  if (al->f.bc_fail_fn) {
    void *reporter = CL_SymValByName("__air_e2k_bounds_fail");
    if (!reporter) { why = "missing e2k bounds reporter"; goto fail; }
    al->f.bc_fail_fn = (uintptr_t)reporter;
  }
  const int bootstrap = AiwnIsBootstrapBuild();
  if (!al->f.nasms && !al->f.npins && !al->f.bc_fail_fn && al->f.ncalls) {
    if (!bootstrap && !info->is_aot && CL_GetOptLevel(1) != 0) {
      unsigned inlined = air_jit_inline_leaves(&al->f, AiwnJitInlineCount());
      if (inlined && aiwn_env_snapshot().block_trace)
        fprintf(stderr, "block-jit-inline fun='%s' count=%u\n",
                CL_CurFuncName(cc), inlined);
    } else if (bootstrap && info->is_aot && CL_GetOptLevel(0) != 0 &&
               al->f.nv <= AIR_INLINE_CALLER_VALUES) {
      int inline_mode = AiwnAotInlineEnabled();
      if (inline_mode) (void)air_aot_inline_tiny_calls(al, cc, inline_mode);
    }
  }
  al->f.e2k_code_page_offset = (uint16_t)(image_off & (CODE_PAGE - 1));
  al->f.e2k_opt_flags = air_e2k_opt_flags(info->is_aot);
  air_e2k_setup_middle_end(al, info->is_aot);
#if AIR_EXPERIMENTAL_E2K_SSA
  al->f.e2k_ssa_flags = air_e2k_ssa_flags(info->is_aot);
#endif
#if AIR_EXPERIMENTAL_E2K_PACKED && defined(__iset__) && __iset__ >= 5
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
  if (bootstrap && info->is_aot && !relocs.count && !al->ndata &&
      (AiwnAotInlineEnabled() || AiwnJitInlineEnabled()))
    AiwnAotInlineRemember(cc, &al->f, code.bytes, code.size);
  return air_e2k_publish_compiled(cc, al, info, image_off, &code, &relocs, &blocks,
                                  &stats, report_stats, ir->n_order, size, dbg, heap, reason_out);

fail:
  if (al) {
    al->f.e2k_stats = NULL;
    al->f.e2k_blocks = NULL;
  }
  free(blocks.offsets);
  air_machine_code_dispose(&code);
  air_relocs_dispose(&relocs);
  if (reason_out) *reason_out = why;
  return NULL;
}

/* ===========================================================================
 * Parallel Multi-Core E2K AOT Compilation (`CL_AotNativeBatch*` for E8C2)
 * ========================================================================= */
#if AIWN_BLOCK_E2K && !defined(AIWN_WASM_HCRT)
#include <pthread.h>
#include "air/tier.h"
#include "../../vendor/air/src/e2k_encode.h"
#include "../../vendor/air/src/e2k_decode.h"
extern int64_t mp_cnt(void);

static inline int e2k_146897_bad(size_t addr) {
  unsigned p = (unsigned)(addr & 4095u);
  return (p >= 0xdc0u && p < 0xe00u) || p >= 0xee0u;
}

static int aiwn_e2k_batch_enabled(void) {
  static int en = -1;
  int v = __atomic_load_n(&en, __ATOMIC_ACQUIRE);
  if (__builtin_expect(v >= 0, 1)) return v;
  const char *e = getenv("AIWN_AOT_BATCH");
  v = (e && e[0] == '0') ? 0 : 1;
  __atomic_store_n(&en, v, __ATOMIC_RELEASE);
  return v;
}

static int aiwn_e2k_batch_trace(void) {
  static int tr = -1;
  int v = __atomic_load_n(&tr, __ATOMIC_ACQUIRE);
  if (__builtin_expect(v >= 0, 1)) return v;
  const char *e = getenv("AIWN_AOT_BATCH_TRACE");
  v = (e && e[0] != '\0' && e[0] != '0') ? 1 : 0;
  __atomic_store_n(&tr, v, __ATOMIC_RELEASE);
  return v;
}

typedef struct {
  AirLower *al;
  CCodeCtrl *saved_cc2;
  CLFuncInfo info;
  AirMachineCode code;
  AirRelocs relocs;
  AirE2kBlockMap blocks;
  AirE2kStats stats;
  uint32_t *targets;
  unsigned ntargets;
  int targets_ok;
  int report_stats;
  int n_order;
  int bootstrap;
  int ok;
  int remembered_inline;
  uintptr_t synth_rip;
  uintptr_t udata1, udata2;
  const char *err;
  char fn_name[128];
} AiwnE2kBatchSlot;

typedef struct {
  int active, compiled;
  AiwnE2kBatchSlot *slots;
  unsigned count, cap;
  AirLower **pool;
  unsigned pool_len, pool_cap;
  unsigned stat_zero_reemit, stat_reemit;
  size_t stat_pad_bytes;
} AiwnE2kBatch;

static AiwnE2kBatch g_e2k_nb;

typedef struct {
  pthread_mutex_t mtx;
  pthread_cond_t cv_work, cv_done;
  unsigned nworkers, active_workers, total_items, next_idx;
  uint64_t epoch;
  int inited;
  AiwnE2kBatch *batch;
} AiwnE2kBatchPool;

static AiwnE2kBatchPool g_e2k_pool = {
  .mtx = PTHREAD_MUTEX_INITIALIZER,
  .cv_work = PTHREAD_COND_INITIALIZER,
  .cv_done = PTHREAD_COND_INITIALIZER,
};

static AirLower *e2k_batch_acquire_lower(void) {
  if (g_e2k_nb.pool_len > 0) {
    AirLower *al = g_e2k_nb.pool[--g_e2k_nb.pool_len];
    free(al->f.obj_facts); al->f.obj_facts = NULL; al->f.obj_fact_cap = al->f.nobj_facts = 0;
    free(al->f.call_effects); al->f.call_effects = NULL; al->f.call_effect_cap = al->f.ncall_effects = 0;
    air_reset_ctx(al);
    return al;
  }
  AirLower *al = (AirLower *)calloc(1, sizeof *al);
  if (!al) return NULL;
  al->statics_idx = SIZE_MAX;
  al->f.skip_verify = !CL_GetVerifyCode();
  return al;
}

static void e2k_batch_release_lower(AirLower *al) {
  if (!al) return;
  if (g_e2k_nb.pool_len >= g_e2k_nb.pool_cap) {
    unsigned nc = g_e2k_nb.pool_cap ? g_e2k_nb.pool_cap * 2u : 256u;
    AirLower **np = (AirLower **)realloc(g_e2k_nb.pool, (size_t)nc * sizeof *np);
    if (np) { g_e2k_nb.pool = np; g_e2k_nb.pool_cap = nc; }
  }
  if (g_e2k_nb.pool_len < g_e2k_nb.pool_cap) {
    g_e2k_nb.pool[g_e2k_nb.pool_len++] = al;
    return;
  }
  DO(al->ndata, free(al->data[i].bytes));
  free(al->data); free(al->data_map); free(al->asm_relocs); free(al->inline_relocs);
  free(al->labels); free(al->label_map); free(al->iregs); free(al->fregs);
  free(al->f.v); free(al->f.block); free(al->f.switches); free(al->f.switch_cases);
  free(al->f.vars); free(al->f.calls); free(al->f.call_args); free(al->f.call_effects);
  free(al->f.asms); free(al->f.param_f64); free(al->f.obj_facts);
  air_pgo_hints_free(&al->pgo_hints);
  free(al);
}

static void e2k_batch_free_slot(AiwnE2kBatchSlot *sl) {
  air_machine_code_dispose(&sl->code);
  air_relocs_dispose(&sl->relocs);
  free(sl->blocks.offsets);
  sl->blocks.offsets = NULL;
  free(sl->targets);
  sl->targets = NULL;
  sl->ntargets = 0;
  sl->targets_ok = 0;
  e2k_batch_release_lower(sl->al);
  sl->al = NULL;
}

static int e2k_batch_push_target(AiwnE2kBatchSlot *sl, unsigned *cap, uint32_t off) {
  for (unsigned i = 0; i < sl->ntargets; ++i)
    if (sl->targets[i] == off) return 1;
  if (sl->ntargets >= *cap) {
    unsigned nc = *cap ? *cap * 2u : 16u;
    uint32_t *nt = (uint32_t *)realloc(sl->targets, (size_t)nc * sizeof *nt);
    if (!nt) return 0;
    sl->targets = nt;
    *cap = nc;
  }
  sl->targets[sl->ntargets++] = off;
  return 1;
}

/* Worker-parallel target extraction: decode emitted E2K bundles once to find
 * every possible branch, loop, call-continuation, switch-trampoline, and goto
 * label target offset so Publish can verify MCSTBug-146897 in O(ntargets). */
static void e2k_batch_collect_targets(AiwnE2kBatchSlot *sl) {
  sl->targets_ok = 0;
  if (!sl->ok || !sl->code.bytes || !sl->code.size) return;
  unsigned cap = 0;
  if (!e2k_batch_push_target(sl, &cap, 0u)) return;
  size_t off = 0;
  int in_trampoline = 0;
  while (off < sl->code.size) {
    uint64_t d[AIR_E2K_DEC_WORDS];
    size_t n = air_e2k_decode(sl->code.bytes + off, sl->code.size - off, d);
    if (!n || (n & 7u) || off + n > sl->code.size) return;
    unsigned fl = (unsigned)d[AIR_E2K_DEC_FLAGS];
    if (in_trampoline) {
      if ((fl & AIR_E2K_D_IBRANCH) && d[AIR_E2K_DEC_COND] == AIR_E2K_ALWAYS && n == 16u) {
        if (!e2k_batch_push_target(sl, &cap, (uint32_t)off)) return;
      } else {
        in_trampoline = 0;
      }
    }
    if (fl & (AIR_E2K_D_IBRANCH | AIR_E2K_D_DISP | AIR_E2K_D_LDISP)) {
      int64_t dest = (int64_t)off + (int64_t)d[AIR_E2K_DEC_DELTA];
      if (dest < 0 || (uint64_t)dest >= sl->code.size || (dest & 7)) return;
      if (!e2k_batch_push_target(sl, &cap, (uint32_t)dest)) return;
    }
    if ((fl & AIR_E2K_D_CT) && d[AIR_E2K_DEC_CT] == 1u) {
      if (off + n < sl->code.size) {
        if (!e2k_batch_push_target(sl, &cap, (uint32_t)(off + n))) return;
        in_trampoline = 1;
      }
    }
    off += n;
  }
  if (sl->blocks.offsets) {
    for (unsigned k = 0; k < sl->blocks.capacity; ++k) {
      uint32_t bo = sl->blocks.offsets[k];
      if (bo < sl->code.size && !(bo & 7u)) {
        if (!e2k_batch_push_target(sl, &cap, bo)) return;
      }
    }
  }
  sl->targets_ok = 1;
}

static int e2k_batch_targets_safe_at(const AiwnE2kBatchSlot *sl, size_t po) {
  if (!sl->targets_ok) return 0;
  for (unsigned i = 0; i < sl->ntargets; ++i)
    if (e2k_146897_bad(po + sl->targets[i])) return 0;
  return 1;
}

static void e2k_batch_compile_slot(AiwnE2kBatchSlot *sl) {
  AirLower *al = sl->al;
  AirCompileError detail = {0};
  /* Compile a private clone so al->f remains pristine and unmutated if a
   * rare giant function later needs re-emission at its exact final page offset. */
  AirFunction work = {0};
  if (!air_function_clone(&al->f, &work)) {
    sl->ok = 0;
    sl->err = "e2k batch function clone failed";
    return;
  }
  work.e2k_code_page_offset = 0;
  work.e2k_stats = sl->report_stats ? &sl->stats : NULL;
  work.e2k_blocks = sl->blocks.offsets ? &sl->blocks : NULL;
  sl->ok = air_compile_detailed(AIR_TARGET_E2K, &work, &sl->code, &sl->relocs, &detail);
  air_function_free(&work);
  if (!sl->ok) {
    sl->err = detail.message ? detail.message : "e2k batch emission failed";
    return;
  }
  e2k_batch_collect_targets(sl);
}

static void e2k_batch_drain(AiwnE2kBatch *b) {
  unsigned n = g_e2k_pool.total_items;
  for (;;) {
    unsigned idx = __atomic_fetch_add(&g_e2k_pool.next_idx, 2u, __ATOMIC_RELAXED);
    if (idx >= n) break;
    unsigned end = idx + 2u;
    if (end > n) end = n;
    for (unsigned i = idx; i < end; ++i)
      e2k_batch_compile_slot(&b->slots[i]);
  }
}

static void *e2k_batch_worker(void *arg) {
  (void)arg;
  uint64_t seen = 0;
  for (;;) {
    pthread_mutex_lock(&g_e2k_pool.mtx);
    while (g_e2k_pool.epoch == seen)
      pthread_cond_wait(&g_e2k_pool.cv_work, &g_e2k_pool.mtx);
    seen = g_e2k_pool.epoch;
    AiwnE2kBatch *b = g_e2k_pool.batch;
    pthread_mutex_unlock(&g_e2k_pool.mtx);
    e2k_batch_drain(b);
    pthread_mutex_lock(&g_e2k_pool.mtx);
    if (--g_e2k_pool.active_workers == 0u)
      pthread_cond_signal(&g_e2k_pool.cv_done);
    pthread_mutex_unlock(&g_e2k_pool.mtx);
  }
  return NULL;
}

void CL_AotNativeBatchBegin(void) {
  if (!aiwn_e2k_batch_enabled() || AiwnPgoInstrumentEnabled() || AiwnPgoUseEnabled())
    return;
  if (g_e2k_nb.active) CL_AotNativeBatchDiscard();
  g_e2k_nb.active = 1;
  g_e2k_nb.compiled = 0;
  g_e2k_nb.count = 0;
}

int64_t CL_AotNativeBatchActive(void) {
  return g_e2k_nb.active ? 1 : 0;
}

void CL_AotNativeBatchDiscard(void) {
  for (unsigned i = 0; i < g_e2k_nb.count; ++i) {
    e2k_batch_free_slot(&g_e2k_nb.slots[i]);
    if (g_e2k_nb.slots[i].saved_cc2) {
      CodeCtrlDel(g_e2k_nb.slots[i].saved_cc2);
      g_e2k_nb.slots[i].saved_cc2 = NULL;
    }
  }
  g_e2k_nb.count = 0;
  g_e2k_nb.active = 0;
  g_e2k_nb.compiled = 0;
}

int64_t CL_AotNativeBatchStage(CCmpCtrl *cc, int64_t min_ln, int64_t max_ln) {
  (void)min_ln; (void)max_ln;
  if (!g_e2k_nb.active || !cc || !cc->code_ctrl || g_e2k_nb.compiled) return -1;
  if (AiwnPgoInstrumentEnabled() || AiwnPgoUseEnabled()) return -1;
  AiwnPrepareCIRForCompile(cc);
  CLFuncInfo info;
  CL_GetFuncInfo(cc, &info);
  if (!info.is_aot) return -1;
  CLIrArray arr = CL_IrArrayBuild(cc);
  if (!arr.order || !arr.chunks || arr.n_order <= 0) return -1;
  if (g_e2k_nb.count >= g_e2k_nb.cap) {
    unsigned nc = g_e2k_nb.cap ? g_e2k_nb.cap * 2u : 128u;
    AiwnE2kBatchSlot *ns = (AiwnE2kBatchSlot *)realloc(g_e2k_nb.slots, (size_t)nc * sizeof *ns);
    if (!ns) return -1;
    g_e2k_nb.slots = ns;
    g_e2k_nb.cap = nc;
  }
  AirLower *al = e2k_batch_acquire_lower();
  if (!al) return -1;
  al->f.skip_verify = !CL_GetVerifyCode();
  al->e2k_heap = NULL;
  al->bootstrap_licm = AiwnIsBootstrapBuild() ? aiwn_env_snapshot().block_licm : 0;
  if (!air_lower_full(al, cc, &arr, &info)) {
    e2k_batch_release_lower(al);
    return -1;
  }
  if (al->f.bc_fail_fn) {
    void *reporter = CL_SymValByName("__air_e2k_bounds_fail");
    if (!reporter) { e2k_batch_release_lower(al); return -1; }
    al->f.bc_fail_fn = (uintptr_t)reporter;
  }
  const int bootstrap = AiwnIsBootstrapBuild();
  if (bootstrap && !al->f.nasms && !al->f.npins && !al->f.bc_fail_fn &&
      al->f.ncalls && CL_GetOptLevel(0) != 0 && al->f.nv <= AIR_INLINE_CALLER_VALUES) {
    int inline_mode = AiwnAotInlineEnabled();
    if (inline_mode) (void)air_aot_inline_tiny_calls(al, cc, inline_mode);
  }
  al->f.e2k_opt_flags = air_e2k_opt_flags(1);
  air_e2k_setup_middle_end(al, 1);
#if AIR_EXPERIMENTAL_E2K_SSA
  al->f.e2k_ssa_flags = air_e2k_ssa_flags(1);
#endif
#if AIR_EXPERIMENTAL_E2K_PACKED && defined(__iset__) && __iset__ >= 5
  unsigned bulk = air_e2k_packed_policy();
  al->f.e2k_packed_bulk = (uint8_t)bulk;
  al->f.e2k_packed_banks = (uint8_t)(bulk ? air_e2k_packed_banks() : 0);
  al->f.e2k_packed_private = 0;
  al->f.target_features &= ~(unsigned)AIR_FEATURE_E2K_QP;
  if (bulk) al->f.target_features |= AIR_FEATURE_E2K_QP;
#endif
#if AIR_EXPERIMENTAL_E2K_UNROLL
  al->f.e2k_unroll_factor = (uint8_t)air_e2k_unroll_factor(1);
#endif
  AirE2kBlockMap blocks = {0};
  for (int i = 0; i < al->nlabels; ++i) {
    CCodeMisc *m = al->labels[i].m;
    if (m->type != CMT_GOTO_LABEL || !m->str || !*m->str) continue;
    blocks.capacity = al->f.nb;
    blocks.offsets = (uint32_t *)malloc(sizeof(*blocks.offsets) * blocks.capacity);
    if (!blocks.offsets) { e2k_batch_release_lower(al); return -1; }
    break;
  }

  unsigned slot_id = g_e2k_nb.count++;
  AiwnE2kBatchSlot *sl = &g_e2k_nb.slots[slot_id];
  memset(sl, 0, sizeof *sl);
  sl->al = al;
  sl->info = info;
  sl->blocks = blocks;
  sl->report_stats = air_e2k_stats_enabled();
  sl->n_order = arr.n_order;
  sl->bootstrap = bootstrap;
  sl->synth_rip = UINT64_C(0x40000000) + ((uintptr_t)slot_id << 12);
  sl->udata1 = (uintptr_t)cc->backend_user_data1;
  sl->udata2 = (uintptr_t)cc->backend_user_data2;
  const char *fn = CL_AotFunName(cc);
  if (fn && *fn) {
    strncpy(sl->fn_name, fn, sizeof(sl->fn_name) - 1);
    sl->fn_name[sizeof(sl->fn_name) - 1] = '\0';
  }
  if (bootstrap && !al->ndata && (AiwnAotInlineEnabled() || AiwnJitInlineEnabled())) {
    AiwnAotInlineRememberAt(cc, &al->f, NULL, 0, sl->synth_rip);
    sl->remembered_inline = 1;
  }
  cc->backend_user_data1 = 0;
  cc->backend_user_data2 = 0;
  cc->backend_user_data3 = 0;
  free((void *)(uintptr_t)cc->backend_user_data0);
  cc->backend_user_data0 = 0;
  sl->saved_cc2 = cc->code_ctrl;
  cc->code_ctrl = sl->saved_cc2->next;
  sl->saved_cc2->next = NULL;
  CIR_Del(sl->saved_cc2);
  return (int64_t)slot_id;
}

void CL_AotNativeBatchCompileAll(void) {
  if (!g_e2k_nb.active || g_e2k_nb.compiled || !g_e2k_nb.count) return;
  unsigned n = g_e2k_nb.count;
  unsigned ncpus = 1u;
  int64_t sc = mp_cnt();
  if (sc > 1) ncpus = (unsigned)(sc > 32 ? 32 : sc);
  if (n < 4u || ncpus <= 1u) {
    for (unsigned i = 0; i < n; ++i) e2k_batch_compile_slot(&g_e2k_nb.slots[i]);
    g_e2k_nb.compiled = 1;
    return;
  }
  if (!g_e2k_pool.inited) {
    pthread_mutex_lock(&g_e2k_pool.mtx);
    if (!g_e2k_pool.inited) {
      unsigned want = ncpus - 1u;
      for (unsigned w = 0; w < want; ++w) {
        pthread_t th;
        if (pthread_create(&th, NULL, e2k_batch_worker, NULL) == 0) {
          pthread_detach(th);
          g_e2k_pool.nworkers++;
        }
      }
      g_e2k_pool.inited = 1;
    }
    pthread_mutex_unlock(&g_e2k_pool.mtx);
  }
  if (!g_e2k_pool.nworkers) {
    for (unsigned i = 0; i < n; ++i) e2k_batch_compile_slot(&g_e2k_nb.slots[i]);
    g_e2k_nb.compiled = 1;
    return;
  }
  pthread_mutex_lock(&g_e2k_pool.mtx);
  g_e2k_pool.batch = &g_e2k_nb;
  g_e2k_pool.total_items = n;
  __atomic_store_n(&g_e2k_pool.next_idx, 0u, __ATOMIC_RELEASE);
  g_e2k_pool.active_workers = g_e2k_pool.nworkers;
  g_e2k_pool.epoch++;
  pthread_cond_broadcast(&g_e2k_pool.cv_work);
  pthread_mutex_unlock(&g_e2k_pool.mtx);

  e2k_batch_drain(&g_e2k_nb);

  pthread_mutex_lock(&g_e2k_pool.mtx);
  while (g_e2k_pool.active_workers > 0u)
    pthread_cond_wait(&g_e2k_pool.cv_done, &g_e2k_pool.mtx);
  pthread_mutex_unlock(&g_e2k_pool.mtx);
  g_e2k_nb.stat_zero_reemit = 0;
  g_e2k_nb.stat_reemit = 0;
  g_e2k_nb.stat_pad_bytes = 0;
  g_e2k_nb.compiled = 1;
}

int64_t CL_AotNativeBatchPad(int64_t slot_id, int64_t rip) {
  if (!g_e2k_nb.active || !g_e2k_nb.compiled ||
      slot_id < 0 || (unsigned)slot_id >= g_e2k_nb.count)
    return 0;
  const AiwnE2kBatchSlot *sl = &g_e2k_nb.slots[slot_id];
  if (!sl->ok || !sl->targets_ok) return 0;
  size_t po = (size_t)rip & 4095u;
  /* Find smallest 8-byte aligned delta <= 512B keeping every internal target
   * clear of MCSTBug-146897 windows [0xdc0..0xe00) and [0xee0..0x1000).
   * Keeps HCRT2.BIN compact (<1% pad) while avoiding >85% of serial re-emits. */
  for (size_t delta = 0; delta <= 512u; delta += 8u) {
    if (e2k_batch_targets_safe_at(sl, po + delta)) {
      g_e2k_nb.stat_pad_bytes += delta;
      return (int64_t)delta;
    }
  }
  return 0;
}

void *CL_AotNativeBatchPublish(CCmpCtrl *cc, int64_t slot_id, int64_t final_rip,
                               int64_t *size, char **dbg, CHeapCtrl *heap) {
  enum { CODE_PAGE = 4096 };
  CL_AotAsmRelocClear();
  if (!g_e2k_nb.active || !g_e2k_nb.compiled ||
      slot_id < 0 || (unsigned)slot_id >= g_e2k_nb.count)
    return NULL;
  AiwnE2kBatchSlot *sl = &g_e2k_nb.slots[slot_id];
  if (!sl->ok || !sl->al) {
    if (sl->err) fprintf(stderr, "AIR E2K batch ('%s'): %s\n", sl->fn_name, sl->err);
    e2k_batch_free_slot(sl);
    return NULL;
  }
  uint64_t image_off = (uint64_t)final_rip;
  if (image_off > INT32_MAX || (image_off & 7)) {
    fprintf(stderr, "AIR E2K batch ('%s'): unsupported AOT entry offset\n", sl->fn_name);
    e2k_batch_free_slot(sl);
    return NULL;
  }
  AirLower *al = sl->al;
  uint16_t po = (uint16_t)(image_off & (CODE_PAGE - 1));
  /* Exact target-level MCSTBug-146897 check: avoids re-emitting ~98% of functions! */
  int page_safe = (po == 0u) || e2k_batch_targets_safe_at(sl, po);
  if (!page_safe) {
    g_e2k_nb.stat_reemit++;
    air_machine_code_dispose(&sl->code);
    air_relocs_dispose(&sl->relocs);
    memset(&sl->stats, 0, sizeof(sl->stats));
    AirCompileError detail = {0};
    al->f.e2k_code_page_offset = po;
    al->f.e2k_stats = sl->report_stats ? &sl->stats : NULL;
    al->f.e2k_blocks = sl->blocks.offsets ? &sl->blocks : NULL;
    if (!air_compile_detailed(AIR_TARGET_E2K, &al->f, &sl->code, &sl->relocs, &detail)) {
      fprintf(stderr, "AIR E2K batch re-emit ('%s'): %s\n", sl->fn_name,
              detail.message ? detail.message : "emission failed");
      e2k_batch_free_slot(sl);
      return NULL;
    }
  } else {
    g_e2k_nb.stat_zero_reemit++;
    al->f.e2k_code_page_offset = po;
  }
  if (sl->remembered_inline && cc) {
    cc->backend_user_data1 = (int64_t)sl->udata1;
    cc->backend_user_data2 = (int64_t)sl->udata2;
    AiwnAotInlineFinalizeRip(cc, sl->synth_rip, (uintptr_t)final_rip,
                             sl->code.bytes, sl->code.size);
    cc->backend_user_data1 = 0;
    cc->backend_user_data2 = 0;
  }
  if (sl->fn_name[0]) {
    free((void *)(uintptr_t)cc->backend_user_data0);
    cc->backend_user_data0 = (int64_t)(uintptr_t)strdup(sl->fn_name);
  }
  const char *why = NULL;
  char *entry = air_e2k_publish_compiled(cc, al, &sl->info, image_off, &sl->code,
                                         &sl->relocs, &sl->blocks, &sl->stats,
                                         sl->report_stats, sl->n_order, size, dbg, heap, &why);
  if (!entry && why)
    fprintf(stderr, "AIR E2K batch publish ('%s'): %s\n", sl->fn_name, why);
  if (aiwn_e2k_batch_trace() && (unsigned)slot_id + 1u == g_e2k_nb.count) {
    fprintf(stderr, "[e2k-batch] count=%u workers=%u zero_reemit=%u reemit=%u pad_bytes=%zu\n",
            g_e2k_nb.count, g_e2k_pool.nworkers + 1u, g_e2k_nb.stat_zero_reemit,
            g_e2k_nb.stat_reemit, g_e2k_nb.stat_pad_bytes);
  }
  free(sl->targets);
  sl->targets = NULL;
  sl->ntargets = 0;
  sl->targets_ok = 0;
  e2k_batch_release_lower(al);
  sl->al = NULL;
  return entry;
}

void CL_AotNativeBatchResetIfDrained(void) {
  if (g_e2k_nb.compiled) {
    for (unsigned i = 0; i < g_e2k_nb.count; ++i) {
      e2k_batch_free_slot(&g_e2k_nb.slots[i]);
      if (g_e2k_nb.slots[i].saved_cc2) {
        CodeCtrlDel(g_e2k_nb.slots[i].saved_cc2);
        g_e2k_nb.slots[i].saved_cc2 = NULL;
      }
    }
    g_e2k_nb.count = 0;
    g_e2k_nb.compiled = 0;
  }
}
#endif
#endif
