/* Unified checked-DataHeap kernel image emitter.
 * Captures every eligible STAGE1.HC function from Cmp without the static
 * pointer-provenance restrictions of HcrtAuto_*, and emits batched
 * HcrtKernel_<N>.class modules whose memory/service imports are projected
 * onto checked DataHeap by BoundedLinks at JAR build time. */

enum {
  JVM_KERNEL_BATCH = 48,
  JVM_KERNEL_FN_BASE = JVM_IMAGE_LIMIT + 1
};

typedef struct {
  const HcCHashFun *fun;   /* non-NULL when target is an HC_HTT_FUN */
  const char *name;
  unsigned value;
} AirJvmRawCall;

struct AirJvmRawNode {
  AirJvmCapture body;
  AirJvmRawCall *raw_calls;
  size_t nraw_calls;
  int ok;
  int batch;
  unsigned batch_slot;
  const char *drop_why;
};

static int air_jvm_kernel_descriptor(const HcCHashFun *fun, char *buf, size_t cap) {
  int packed = !!(fun->base.flags & HC_F_DOT_DOT_DOT);
  size_t pos = 0;
  if (pos + 2 >= cap) return 0;
  buf[pos++] = '(';
  const HcCMemberLst *arg = fun->base.member_lst_and_root;
  for (unsigned i = 0; i < fun->arg_cnt; ++i, arg = arg->next) {
    if (!arg || pos + 4 >= cap) return 0;
    int64_t raw = (arg->flags & HC_MLF_FUN) ? RT_PTR : air_jvm_holyc_raw(arg->member_class);
    buf[pos++] = (raw == RT_F64) ? 'D' : 'J';
  }
  if (packed) {
    if (pos + 4 >= cap) return 0;
    buf[pos++] = 'J';
    buf[pos++] = 'J';
  }
  if (pos + 3 >= cap) return 0;
  buf[pos++] = ')';
  int64_t ret = air_jvm_holyc_raw(fun->return_class);
  buf[pos++] = (ret == RT_U0) ? 'V' : (ret == RT_F64) ? 'D' : 'J';
  buf[pos] = 0;
  return 1;
}

static int air_jvm_callsite_descriptor(const AirFunction *f, unsigned val_id,
                                       int is_void, char *buf, size_t cap,
                                       uint64_t *j_mask_out) {
  const AirValue *v = &f->v[val_id];
  const AirCall *call = &f->calls[v->aux];
  size_t pos = 0;
  uint64_t j_mask = 0;
  if (pos + 2 >= cap || call->nargs > 60) return 0;
  buf[pos++] = '(';
  for (unsigned i = 0; i < call->nargs; ++i) {
    if (pos + 4 >= cap) return 0;
    const AirCallArg *a = &f->call_args[call->arg_start + i];
    if (a->is_f64) {
      buf[pos++] = 'D';
    } else {
      buf[pos++] = 'J';
      if (i < 63) j_mask |= (UINT64_C(1) << i);
    }
  }
  if (pos + 3 >= cap) return 0;
  buf[pos++] = ')';
  buf[pos++] = is_void ? 'V' : call->ret_f64 ? 'D' : 'J';
  buf[pos] = 0;
  if (j_mask_out) *j_mask_out = j_mask;
  return 1;
}

static uint64_t air_jvm_desc_j_mask(const char *desc) {
  uint64_t mask = 0;
  for (unsigned i = 0; desc[i + 1] && desc[i + 1] != ')'; ++i)
    if (desc[i + 1] == 'J' && i < 63) mask |= (UINT64_C(1) << i);
  return mask;
}

static void air_jvm_drop_raw(AirJvmRawNode *raw) {
  air_jvm_drop_body(&raw->body);
  free(raw->raw_calls);
  *raw = (AirJvmRawNode){.batch = -1};
}

static void air_jvm_drop_raw_id(int id) {
  if (air_jvm_image.raw && id >= 0) air_jvm_drop_raw(&air_jvm_image.raw[id]);
}

static void air_jvm_image_capture_raw(AirJvmRawNode *raw, const HcCHashFun *fun,
                                      const CLFuncInfo *info, const AirFunction *f,
                                      const DataItem *data, unsigned ndata,
                                      const AirJvmExceptionRegion *regions, size_t nr) {
  AirJvmModuleCapture *m = &air_jvm_module;
  const char *saved_why = NULL;
  air_jvm_drop_raw(raw);
  int packed = !!(fun->base.flags & HC_F_DOT_DOT_DOT);
  if ((fun->base.flags & 0x3f00) || !!info->is_vargs != packed || !!f->is_vararg != packed ||
      info->param_count != (int64_t)fun->arg_cnt + 2 * packed ||
      (uint64_t)info->param_count != f->argc || f->argc > 16) {
    raw->drop_why = (fun->base.flags & 0x3f00) ? "fun_flags" : f->argc > 16 ? "argc>16" : "vararg_mismatch";
    return;
  }
  int64_t ret = air_jvm_holyc_raw(fun->return_class);
  if ((ret != RT_U0 && (ret < RT_I8i || ret > RT_F64)) || (ret == RT_F64) != !!f->ret_f64) {
    raw->drop_why = "ret_type";
    return;
  }
  const HcCMemberLst *member = fun->base.member_lst_and_root;
  for (unsigned i = 0; i < f->argc; ++i, member = member->next) {
    if (!member) { raw->drop_why = "no_member"; return; }
    int64_t r = (member->flags & HC_MLF_FUN) ? RT_PTR : air_jvm_holyc_raw(member->member_class);
    if (i >= fun->arg_cnt) {
      int vector = i > fun->arg_cnt;
      const HcCHashClass *type = member->member_class;
      if (!(member->flags & HC_MLF_DOT_DOT_DOT) || !type ||
          type->ptr_stars_cnt != vector || air_jvm_holyc_raw(type - vector) != RT_I64i) {
        raw->drop_why = "vararg_tail";
        return;
      }
    }
    if (r < RT_I8i || r > RT_F64 || (r == RT_F64) != !!f->param_f64[i]) {
      raw->drop_why = "param_type";
      return;
    }
  }
  if (!air_jvm_image_abi(NULL, fun)) { raw->drop_why = "image_abi"; return; }

  AirJvmCapture *c = &raw->body;
  if (!air_jvm_clone_function(&c->f, f)) { raw->drop_why = "clone_fail"; return; }
  c->f.is_vararg = 0;
  if (nr) {
    c->exceptions = malloc(nr * sizeof *regions);
    if (!c->exceptions) {
      air_jvm_drop_body(c);
      raw->drop_why = "cannot allocate JVM exception table";
      return;
    }
    memcpy(c->exceptions, regions, nr * sizeof *regions);
    c->nexceptions = nr;
  }

  typedef struct {
    const HcCHashFun *call_fun;
    const char *call_name;
    int global_id;
    int fn_addr_id;
    int reloc_slot;
    int64_t addend;
    unsigned blob;
  } RawRef;

  AirFunction *cf = &c->f;
  RawRef *refs = calloc(ndata ? ndata : 1, sizeof *refs);
  unsigned *uses = calloc(cf->nv ? cf->nv : 1, sizeof *uses);
  raw->raw_calls = calloc(cf->nv ? cf->nv : 1, sizeof *raw->raw_calls);
  c->addresses = calloc(cf->nv ? cf->nv : 1, sizeof *c->addresses);
  if (!refs || !uses || !raw->raw_calls || !c->addresses) goto fail;

  for (unsigned i = 0; i < ndata; ++i) {
    refs[i].global_id = -1;
    refs[i].fn_addr_id = -1;
    refs[i].blob = UINT_MAX;
    const DataItem *d = data + i;
    if (!d->misc || (d->kind != DK_SHORT && d->kind != DK_RELOC)) continue;
    const HcCHash *h = (const HcCHash *)(uintptr_t)CL_MiscHi(d->misc);
    if (!h) continue;
    refs[i].reloc_slot = (d->kind == DK_RELOC);
    refs[i].addend = (int64_t)(int32_t)(uint32_t)d->misc->str_len;
    const char *label = air_jvm_image_ident((const char *)h->str);
    if (h->type & HC_HTT_FUN) {
      const HcCHashFun *dest = (const HcCHashFun *)h;
      if (label) {
        refs[i].call_fun = dest;
        refs[i].call_name = label;
        if (!refs[i].addend && air_jvm_bucket_has(m->table, h)) {
          int fid = air_jvm_image_id(dest);
          if (fid >= 0) refs[i].fn_addr_id = fid;
        }
      }
    } else if (h->type & HC_HTT_EXPORT_SYS_SYM) {
      if (label) refs[i].call_name = label;
      if (air_jvm_bucket_has(m->table, h)) {
        int gid = air_jvm_image_address(h);
        if (gid >= 0) refs[i].global_id = gid;
      }
    } else if (h->type & HC_HTT_GLBL_VAR) {
      if (air_jvm_bucket_has(m->table, h)) {
        int gid = air_jvm_image_address(h);
        if (gid >= 0) refs[i].global_id = gid;
      }
    }
  }

  air_jvm_uses(cf, uses);

  for (unsigned i = 0; i < cf->nv; ++i) {
    AirValue *v = &cf->v[i];
    if (v->op != AIR_LOAD || (v->aux & ~16) != 8) continue;
    const AirValue *p = &cf->v[v->a];
    if (p->op != AIR_DATA_ADDR || p->imm || (unsigned)p->aux >= ndata) continue;
    RawRef ref = refs[p->aux];
    if (!ref.reloc_slot || (!ref.call_name && ref.global_id < 0)) continue;
    --uses[v->a];
    if (ref.global_id >= 0 && !ref.call_fun && uses[i]) {
      /* Could be a global variable OR an exported C function symbol. */
      int used_as_call = 0;
      for (unsigned j = 0; j < cf->nv; ++j)
        if (cf->v[j].op == AIR_CALL && !cf->calls[cf->v[j].aux].is_short && cf->v[j].a == i)
          used_as_call = 1;
      if (used_as_call && ref.call_name) {
        *v = (AirValue){.op = AIR_SHORT_ADDR, .type = AIR_I64, .aux = p->aux, .line = v->line};
      } else {
        c->addresses[c->naddresses++] = (AirJvmBinding){i, (unsigned)ref.global_id};
        *v = (AirValue){.op = ref.addend ? AIR_DATA_ADDR : AIR_SHORT_ADDR,
                        .type = AIR_I64, .aux = p->aux, .line = v->line, .imm = ref.addend};
      }
    } else {
      *v = (AirValue){.op = AIR_SHORT_ADDR, .type = AIR_I64, .aux = p->aux, .line = v->line};
    }
  }

  for (unsigned i = 0; i < cf->nv; ++i) {
    AirValue *v = &cf->v[i];
    if (v->op == AIR_CALL) {
      AirCall *call = &cf->calls[v->aux];
      unsigned idx = (unsigned)call->short_data_idx;
      if (!call->is_short) {
        const AirValue *p = &cf->v[v->a];
        idx = (p->op == AIR_SHORT_ADDR && !p->imm) ? (unsigned)p->aux : ndata;
      }
      if (call->is_short && (call->short_data_idx == JVM_BEGIN_ARGV ||
                             call->short_data_idx == JVM_END_ARGV ||
                             call->short_data_idx == JVM_REQUIRE_ARGV)) {
        const char *helper = call->short_data_idx == JVM_BEGIN_ARGV ? "$beginArgv"
                           : call->short_data_idx == JVM_END_ARGV   ? "$endArgv"
                                                                    : "$requireArgv";
        call->is_vararg = 0;
        call->has_vargc_val = 0;
        call->vargc_imm = 0;
        raw->raw_calls[raw->nraw_calls++] = (AirJvmRawCall){NULL, helper, i};
      } else if (idx < ndata && refs[idx].call_name) {
        call->is_vararg = 0;
        call->has_vargc_val = 0;
        call->vargc_imm = 0;
        raw->raw_calls[raw->nraw_calls++] = (AirJvmRawCall){
            refs[idx].call_fun, refs[idx].call_name, i};
      } else if (!call->is_short) {
        const AirValue *p = &cf->v[v->a];
        if (!uses[i] && call->nargs <= 1 && p->op == AIR_DATA_ADDR && !p->imm &&
            (unsigned)p->aux < ndata && data[p->aux].kind == DK_BYTES &&
            data[p->aux].bytes && data[p->aux].len >= 1 && data[p->aux].len <= 32) {
          static const unsigned char x64_pro[6] = {0x55, 0x66, 0x48, 0x0f, 0x7e, 0xc5};
          static const unsigned char arm_pro[4] = {0xfd, 0x7b, 0xbf, 0xa9};
          static const unsigned char arm_epi[8] = {0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 0x03, 0x5f, 0xd6};
          static const unsigned char arm_ret[4] = {0xc0, 0x03, 0x5f, 0xd6};
          static const unsigned char arm_yield[4] = {0x3f, 0x20, 0x03, 0xd5};
          static const unsigned char arm_nop[4] = {0x1f, 0x20, 0x03, 0xd5};
          static const unsigned char rv_ret[4] = {0x67, 0x80, 0x00, 0x00};
          static const unsigned char rv_pause[4] = {0x0f, 0x00, 0x00, 0x01};
          static const unsigned char rv_nop[4] = {0x13, 0x00, 0x00, 0x00};
          const unsigned char *b = data[p->aux].bytes;
          size_t blen = data[p->aux].len, lo = 0, hi = blen;
          int ok_wrap = 0, is_pause = 0;
          if (blen >= 8 && !memcmp(b, x64_pro, 6) && b[blen - 2] == 0x5d && b[blen - 1] == 0xc3) {
            lo = 6; hi = blen - 2; ok_wrap = 1;
          } else if (b[blen - 1] == 0xc3) {
            lo = 0; hi = blen - 1; ok_wrap = 1;
          }
          for (size_t k = lo; ok_wrap && k < hi; ) {
            if (k + 2 <= hi && b[k] == 0xf3 && b[k + 1] == 0x90) { is_pause = 1; k += 2; }
            else if (b[k] == 0x90) k += 1;
            else ok_wrap = 0;
          }
          if (!ok_wrap && blen >= 4 && (blen & 3) == 0) {
            int arm_ok = 0;
            is_pause = 0;
            if (blen >= 12 && !memcmp(b, arm_pro, 4) && !memcmp(b + blen - 8, arm_epi, 8)) {
              lo = 4; hi = blen - 8; arm_ok = 1;
            } else if (!memcmp(b + blen - 4, arm_ret, 4)) {
              lo = 0; hi = blen - 4; arm_ok = 1;
            }
            for (size_t k = lo; arm_ok && k < hi; k += 4) {
              if (!memcmp(b + k, arm_yield, 4)) is_pause = 1;
              else if (memcmp(b + k, arm_nop, 4)) arm_ok = 0;
            }
            ok_wrap = arm_ok;
          }
          if (!ok_wrap && blen >= 4 && (blen & 1) == 0) {
            int rv_ok = 0;
            is_pause = 0;
            if (blen >= 4 && !memcmp(b + blen - 4, rv_ret, 4)) {
              lo = 0; hi = blen - 4; rv_ok = 1;
            } else if (b[blen - 2] == 0x82 && b[blen - 1] == 0x80) {
              lo = 0; hi = blen - 2; rv_ok = 1;
            }
            for (size_t k = lo; rv_ok && k < hi; ) {
              if (k + 4 <= hi && !memcmp(b + k, rv_pause, 4)) { is_pause = 1; k += 4; }
              else if (k + 4 <= hi && !memcmp(b + k, rv_nop, 4)) k += 4;
              else if (k + 2 <= hi && b[k] == 0x01 && b[k + 1] == 0x00) k += 2;
              else rv_ok = 0;
            }
            ok_wrap = rv_ok;
          }
          if (ok_wrap) {
            if (uses[v->a]) --uses[v->a];
            if (is_pause) {
              if (!raw->raw_calls) {
                raw->raw_calls = calloc(cf->nv, sizeof *raw->raw_calls);
                if (!raw->raw_calls) goto fail;
              }
              call->is_short = 1;
              call->nargs = 0;
              call->is_vararg = 0;
              call->has_vargc_val = 0;
              call->vargc_imm = 0;
              raw->raw_calls[raw->nraw_calls++] = (AirJvmRawCall){NULL, "$onSpinWait", i};
              continue;
            }
            v->op = AIR_NOP;
            continue;
          }
        }
        call->is_vararg = 0;
        call->has_vargc_val = 0;
        call->vargc_imm = 0;
        if (!c->managed_calls) {
          c->managed_calls = calloc(cf->nv, sizeof *c->managed_calls);
          if (!c->managed_calls) goto fail;
        }
        c->managed_calls[c->nmanaged_calls++] = i;
      } else {
        raw->drop_why = "unbound_call";
        goto fail;
      }
    } else if (v->op == AIR_SHORT_ADDR || v->op == AIR_DATA_ADDR) {
      if (!uses[i]) {
        v->op = AIR_NOP;
      } else if (v->op == AIR_DATA_ADDR && (unsigned)v->aux < ndata &&
                 data[v->aux].kind == DK_BYTES) {
        if (!c->blobs) {
          c->blobs = calloc(cf->nv, sizeof *c->blobs);
          if (!c->blobs) goto fail;
        }
        unsigned *blob = &refs[v->aux].blob;
        if (*blob == UINT_MAX && !air_jvm_capture_blob(m, &data[v->aux], blob)) goto fail;
        c->blobs[c->nblobs++] = (AirJvmBinding){i, *blob};
      } else if (v->op == AIR_SHORT_ADDR && !v->imm && (unsigned)v->aux < ndata &&
                 !refs[v->aux].reloc_slot && refs[v->aux].global_id >= 0) {
        c->addresses[c->naddresses++] = (AirJvmBinding){i, (unsigned)refs[v->aux].global_id};
        v->op = AIR_DATA_ADDR;
        v->imm = refs[v->aux].addend;
      } else if (v->op == AIR_SHORT_ADDR && !v->imm && (unsigned)v->aux < ndata &&
                 refs[v->aux].fn_addr_id >= 0) {
        int only_call = 1;
        for (unsigned j = 0; j < cf->nv; ++j) {
          if (cf->v[j].op == AIR_CALL && !cf->calls[cf->v[j].aux].is_short && cf->v[j].a == i)
            continue;
          if ((cf->v[j].a == i || cf->v[j].b == i || cf->v[j].c == i) && cf->v[j].op != AIR_NOP) {
            only_call = 0; break;
          }
        }
        for (unsigned j = 0; only_call && j < cf->ncall_args; ++j)
          if (cf->call_args[j].val == i) only_call = 0;
        if (!only_call) {
          c->addresses[c->naddresses++] =
              (AirJvmBinding){i, (unsigned)(JVM_KERNEL_FN_BASE + refs[v->aux].fn_addr_id)};
          v->op = AIR_DATA_ADDR;
          v->imm = 0;
        }
      }
    }
  }

  free(refs);
  free(uses);
  c->symbol = fun;
  raw->ok = 1;
  return;

fail:
  saved_why = raw->drop_why ? raw->drop_why : "bind_fail";
  free(refs);
  free(uses);
  air_jvm_drop_raw(raw);
  raw->drop_why = saved_why;
}

static int air_jvm_kernel_compile_batch(const char *owner, int batch_id,
                                        const unsigned *ids, size_t n,
                                        AirMachineCode *code_out,
                                        AirCompileError *diag_out) {
  AirJvmImage *img = &air_jvm_image;
  AirJvmModuleCapture *m = &air_jvm_module;
  AirJvmMethod methods[JVM_KERNEL_BATCH];
  AirJvmImport *imports = NULL;
  char (*imp_owners)[64] = NULL;
  char (*imp_names)[192] = NULL;
  char (*imp_descs)[80] = NULL;
  size_t imp_cap = 256, nimp = 0;
  int ok = 0;

  memset(methods, 0, sizeof methods);
  imports = calloc(imp_cap, sizeof *imports);
  imp_owners = calloc(imp_cap, sizeof *imp_owners);
  imp_names = calloc(imp_cap, sizeof *imp_names);
  imp_descs = calloc(imp_cap, sizeof *imp_descs);
  if (!imports || !imp_owners || !imp_names || !imp_descs) goto done;

  for (size_t i = 0; i < n; ++i) {
    AirJvmRawNode *raw = &img->raw[ids[i]];
    AirJvmCapture *c = &raw->body;
    AirJvmBinding *calls = raw->nraw_calls ? calloc(raw->nraw_calls, sizeof *calls) : NULL;
    AirJvmBinding *addrs = c->naddresses ? calloc(c->naddresses, sizeof *addrs) : NULL;
    if ((raw->nraw_calls && !calls) || (c->naddresses && !addrs)) { free(calls); free(addrs); goto done; }
    size_t ncalls = 0, naddrs = 0;

    for (size_t k = 0; k < raw->nraw_calls; ++k) {
      const HcCHashFun *dest = raw->raw_calls[k].fun;
      const char *dname = raw->raw_calls[k].name;
      unsigned val_id = raw->raw_calls[k].value;
      const AirCall *site = &c->f.calls[c->f.v[val_id].aux];
      int tid = dest ? air_jvm_image_id(dest) : -1;
      char cls[64], desc[80];
      uint64_t j_mask = 0;
      int direct_ok = 0;
      if (!strcmp(dname, "throw") && site->nargs == 2) {
        strcpy(cls, "aiwnios/runtime/GuestExceptions");
        dname = "raise";
        strcpy(desc, "(JJ)J");
        direct_ok = 1;
      } else if (!strcmp(dname, "$onSpinWait")) {
        strcpy(cls, "java/lang/Thread");
        dname = "onSpinWait";
        strcpy(desc, "()V");
        direct_ok = 1;
      } else if (dname[0] == '$') {
        snprintf(cls, sizeof cls, "aiwnios/runtime/BoundedLinks");
        dname = dname + 1;
        if (!strcmp(dname, "beginArgv")) { strcpy(desc, "(J)J"); j_mask = 0; }
        else if (!strcmp(dname, "endArgv")) { strcpy(desc, "(J)V"); j_mask = 1; }
        else if (!strcmp(dname, "allocateFrame")) { strcpy(desc, "(JJ)J"); j_mask = 0; }
        else if (!strcmp(dname, "freeFrame")) { strcpy(desc, "(J)V"); j_mask = 0; }
        else { strcpy(desc, "(JJ)V"); j_mask = 2; }
        direct_ok = 1;
      } else if (strcmp(dname, "ExpandBuf") && tid >= 0 && img->raw[tid].batch >= 0 && dest &&
                 air_jvm_kernel_descriptor(dest, desc, sizeof desc)) {
        unsigned target_argc = dest->arg_cnt + 2 * !!(dest->base.flags & HC_F_DOT_DOT_DOT);
        int target_void = air_jvm_holyc_raw(dest->return_class) == RT_U0;
        int target_f64 = air_jvm_holyc_raw(dest->return_class) == RT_F64;
        if (site->nargs == target_argc && (!!site->ret_f64 == target_f64)) {
          int val_used = 0;
          if (target_void) {
            for (unsigned j = 0; j < c->f.nv; ++j)
              if (c->f.v[j].op != AIR_NOP && (c->f.v[j].a == val_id || c->f.v[j].b == val_id || c->f.v[j].c == val_id))
                val_used = 1;
            for (unsigned j = 0; !val_used && j < c->f.ncall_args; ++j)
              if (c->f.call_args[j].val == val_id) val_used = 1;
            for (unsigned b = 0; !val_used && b < c->f.nb; ++b)
              if (air_exit_has_value(c->f.block[b].exit) && c->f.block[b].result == val_id) val_used = 1;
          }
          if (!val_used && img->raw[tid].batch != batch_id) {
            snprintf(cls, sizeof cls, "HcrtKernel_%d", img->raw[tid].batch);
            j_mask = air_jvm_desc_j_mask(desc);
            direct_ok = 1;
          }
        }
      }
      if (!direct_ok) {
        int val_used = 0;
        for (unsigned j = 0; j < c->f.nv; ++j)
          if (c->f.v[j].op != AIR_NOP && (c->f.v[j].a == val_id || c->f.v[j].b == val_id || c->f.v[j].c == val_id))
            val_used = 1;
        for (unsigned j = 0; !val_used && j < c->f.ncall_args; ++j)
          if (c->f.call_args[j].val == val_id) val_used = 1;
        for (unsigned b = 0; !val_used && b < c->f.nb; ++b)
          if (air_exit_has_value(c->f.block[b].exit) && c->f.block[b].result == val_id) val_used = 1;
        int is_void = !val_used && dest && air_jvm_holyc_raw(dest->return_class) == RT_U0;
        if (!air_jvm_callsite_descriptor(&c->f, val_id, is_void, desc, sizeof desc, &j_mask)) {
          free(calls); free(addrs); goto done;
        }
        snprintf(cls, sizeof cls, "aiwnios/runtime/KernelHost");
      }
      /* Always route through AirJvmImport (even for same-batch callees) so
       * frame_borrow_args permits passing &local_var to any callee. */
      size_t p = 0;
      for (; p < nimp; ++p)
        if (!strcmp(imp_owners[p], cls) && !strcmp(imp_names[p], dname) && !strcmp(imp_descs[p], desc))
          break;
      if (p == nimp) {
        if (nimp == imp_cap) {
          imp_cap *= 2;
          AirJvmImport *ni = realloc(imports, imp_cap * sizeof *imports);
          char (*no)[64] = realloc(imp_owners, imp_cap * sizeof *imp_owners);
          char (*nn)[192] = realloc(imp_names, imp_cap * sizeof *imp_names);
          char (*nd)[80] = realloc(imp_descs, imp_cap * sizeof *imp_descs);
          if (!ni || !no || !nn || !nd) { free(calls); free(addrs); goto done; }
          imports = ni; imp_owners = no; imp_names = nn; imp_descs = nd;
          for (size_t q = 0; q < nimp; ++q) {
            imports[q].class_name = imp_owners[q];
            imports[q].method_name = imp_names[q];
            imports[q].descriptor = imp_descs[q];
          }
        }
        strcpy(imp_owners[nimp], cls);
        snprintf(imp_names[nimp], sizeof imp_names[nimp], "%s", dname);
        strcpy(imp_descs[nimp], desc);
        imports[nimp] = (AirJvmImport){imp_owners[nimp], imp_names[nimp], imp_descs[nimp], j_mask};
        ++nimp;
      }
      calls[ncalls++] = (AirJvmBinding){val_id, (unsigned)(n + p)};
    }

    for (size_t k = 0; k < c->naddresses; ++k) {
      unsigned idx = c->addresses[k].index;
      char mname[192];
      if (idx >= JVM_KERNEL_FN_BASE) {
        const HcCHashFun *fn = img->nodes[idx - JVM_KERNEL_FN_BASE].fun;
        snprintf(mname, sizeof mname, "fn_%s", air_jvm_image_name(fn));
      } else {
        snprintf(mname, sizeof mname, "global_%s", (const char *)img->data[idx].symbol->str);
      }
      const char *cls = "aiwnios/runtime/KernelHost";
      const char *desc = "()J";
      size_t p = 0;
      for (; p < nimp; ++p)
        if (!strcmp(imp_owners[p], cls) && !strcmp(imp_names[p], mname) && !strcmp(imp_descs[p], desc))
          break;
      if (p == nimp) {
        if (nimp == imp_cap) {
          imp_cap *= 2;
          AirJvmImport *ni = realloc(imports, imp_cap * sizeof *imports);
          char (*no)[64] = realloc(imp_owners, imp_cap * sizeof *imp_owners);
          char (*nn)[192] = realloc(imp_names, imp_cap * sizeof *imp_names);
          char (*nd)[80] = realloc(imp_descs, imp_cap * sizeof *imp_descs);
          if (!ni || !no || !nn || !nd) { free(calls); free(addrs); goto done; }
          imports = ni; imp_owners = no; imp_names = nn; imp_descs = nd;
          for (size_t q = 0; q < nimp; ++q) {
            imports[q].class_name = imp_owners[q];
            imports[q].method_name = imp_names[q];
            imports[q].descriptor = imp_descs[q];
          }
        }
        strcpy(imp_owners[nimp], cls);
        strcpy(imp_names[nimp], mname);
        strcpy(imp_descs[nimp], desc);
        imports[nimp] = (AirJvmImport){imp_owners[nimp], imp_names[nimp], imp_descs[nimp], 0};
        ++nimp;
      }
      addrs[naddrs++] = (AirJvmBinding){c->addresses[k].value, (unsigned)p};
    }

    methods[i] = (AirJvmMethod){
        .name = air_jvm_image_name(c->symbol),
        .function = &c->f,
        .calls = calls,
        .ncalls = ncalls,
        .addresses = addrs,
        .naddresses = naddrs,
        .blobs = c->blobs,
        .nblobs = c->nblobs,
        .managed_calls = c->managed_calls,
        .nmanaged_calls = c->nmanaged_calls,
        .exceptions = c->exceptions, .nexceptions = c->nexceptions,
        .returns_void = air_jvm_holyc_raw(c->symbol->return_class) == RT_U0};
  }

  ok = air_compile_jvm_module_with_data(owner, methods, n, NULL, 0, NULL, 0,
                                        imports, nimp, m->blobs, m->nblobs, 1, code_out, diag_out);

done:
  for (size_t i = 0; i < n; ++i) {
    free((void *)methods[i].calls);
    free((void *)methods[i].addresses);
  }
  free(imports);
  free(imp_owners);
  free(imp_names);
  free(imp_descs);
  return ok;
}

static int air_jvm_lower_heap_frame(AirJvmRawNode *raw) {
  AirJvmCapture *c = &raw->body;
  AirFunction *f = &c->f;
  if (f->nb == 0 || f->frame_size < 0 || f->neg_span < 0 || f->extra_frame < 0) return 0;
  unsigned lower = (unsigned)f->frame_size;
  uint64_t upper = (((uint64_t)f->neg_span + 16 + 15) & ~15ULL) +
                   (((uint64_t)f->extra_frame + 15) & ~15ULL);
  unsigned pad = (unsigned)((((uint64_t)lower + 15) & ~15ULL) - lower);
  uint64_t total = (uint64_t)lower + upper;
  if (total == 0 || total > (1024 * 1024)) return 0;

  unsigned nfa = 0, nret = 0;
  for (unsigned i = 0; i < f->nv; ++i)
    if (f->v[i].op == AIR_FRAME_ADDR) ++nfa;
  if (nfa == 0) return 0;
  for (unsigned b = 0; b < f->nb; ++b)
    if (f->block[b].exit == AIR_RET) ++nret;

  unsigned new_nv_cap = f->nv + 7 + 2 * nfa + 2 * nret + 8;
  unsigned new_ncalls_cap = f->ncalls + 1 + nret;
  unsigned new_ncargs_cap = f->ncall_args + 2 + nret;
  unsigned new_nvars_cap = f->nvars + 2;
  size_t new_nraw_cap = raw->nraw_calls + 1 + nret;

  AirValue *nv = calloc(new_nv_cap, sizeof *nv);
  AirCall *nc = calloc(new_ncalls_cap, sizeof *nc);
  AirCallArg *nca = calloc(new_ncargs_cap, sizeof *nca);
  AirVar *nvars_arr = calloc(new_nvars_cap, sizeof *nvars_arr);
  AirJvmRawCall *nrc = calloc(new_nraw_cap, sizeof *nrc);
  unsigned *map = calloc(f->nv ? f->nv : 1, sizeof *map);
  if (!nv || !nc || !nca || !nvars_arr || !nrc || !map) {
    free(nv); free(nc); free(nca); free(nvars_arr); free(nrc); free(map);
    return 0;
  }
  if (f->ncalls) memcpy(nc, f->calls, f->ncalls * sizeof *nc);
  if (f->ncall_args) memcpy(nca, f->call_args, f->ncall_args * sizeof *nca);
  if (f->nvars) memcpy(nvars_arr, f->vars, f->nvars * sizeof *nvars_arr);
  if (raw->nraw_calls) memcpy(nrc, raw->raw_calls, raw->nraw_calls * sizeof *nrc);

  unsigned vslot_raw = f->nvars++;
  unsigned vslot_low = f->nvars++;
  nvars_arr[vslot_raw].type = AIR_I64;
  nvars_arr[vslot_low].type = AIR_I64;
  free(f->vars);
  f->vars = nvars_arr;
  f->varcap = new_nvars_cap;
  unsigned out_nv = 0, out_nc = f->ncalls, out_nca = f->ncall_args;
  size_t out_nrc = raw->nraw_calls;

  for (unsigned b = 0; b < f->nb; ++b) {
    unsigned old_start = f->block[b].start, old_end = f->block[b].end;
    unsigned new_start = out_nv;

    if (b == 0) {
      unsigned v_tot = out_nv++;
      nv[v_tot] = (AirValue){.op = AIR_IMM, .type = AIR_I64, .imm = total};
      unsigned v_pad = out_nv++;
      nv[v_pad] = (AirValue){.op = AIR_IMM, .type = AIR_I64, .imm = pad};
      unsigned arg0 = out_nca;
      nca[out_nca++] = (AirCallArg){.val = v_tot, .is_f64 = 0};
      nca[out_nca++] = (AirCallArg){.val = v_pad, .is_f64 = 0};
      unsigned ci = out_nc++;
      nc[ci] = (AirCall){.arg_start = arg0, .nargs = 2, .is_short = 1};
      unsigned v_raw = out_nv++;
      nv[v_raw] = (AirValue){.op = AIR_CALL, .type = AIR_I64, .aux = (int)ci};
      nrc[out_nrc++] = (AirJvmRawCall){NULL, "$allocateFrame", v_raw};
      unsigned v_setr = out_nv++;
      nv[v_setr] = (AirValue){.op = AIR_VSET, .type = AIR_I64, .a = v_raw, .imm = vslot_raw};
      unsigned v_low = out_nv++;
      nv[v_low] = (AirValue){.op = AIR_ADD, .type = AIR_I64, .a = v_raw, .b = v_pad};
      unsigned v_setl = out_nv++;
      nv[v_setl] = (AirValue){.op = AIR_VSET, .type = AIR_I64, .a = v_low, .imm = vslot_low};
    }

    for (unsigned oid = old_start; oid < old_end; ++oid) {
      AirValue orig = f->v[oid];
      if (orig.op == AIR_FRAME_ADDR) {
        unsigned v_base = out_nv++;
        nv[v_base] = (AirValue){.op = AIR_VGET, .type = AIR_I64, .imm = vslot_low, .line = orig.line};
        unsigned v_off = out_nv++;
        nv[v_off] = (AirValue){.op = AIR_IMM, .type = AIR_I64, .imm = orig.imm + (uint64_t)lower, .line = orig.line};
        unsigned v_addr = out_nv++;
        nv[v_addr] = (AirValue){.op = AIR_ADD, .type = AIR_I64, .a = v_base, .b = v_off, .line = orig.line};
        map[oid] = v_addr;
      } else {
        unsigned nid = out_nv++;
        nv[nid] = orig;
        map[oid] = nid;
      }
    }

    if (f->block[b].exit == AIR_RET) {
      unsigned v_getr = out_nv++;
      nv[v_getr] = (AirValue){.op = AIR_VGET, .type = AIR_I64, .imm = vslot_raw};
      unsigned arg0 = out_nca;
      nca[out_nca++] = (AirCallArg){.val = v_getr, .is_f64 = 0};
      unsigned ci = out_nc++;
      nc[ci] = (AirCall){.arg_start = arg0, .nargs = 1, .is_short = 1};
      unsigned v_free = out_nv++;
      nv[v_free] = (AirValue){.op = AIR_CALL, .type = AIR_I64, .aux = (int)ci};
      nrc[out_nrc++] = (AirJvmRawCall){NULL, "$freeFrame", v_free};
    }

    f->block[b].start = new_start;
    f->block[b].end = out_nv;
  }

  for (unsigned oid = 0; oid < f->nv; ++oid) {
    if (f->v[oid].op == AIR_FRAME_ADDR) continue;
    AirValue *v = &nv[map[oid]];
    if (v->op == AIR_CALL) {
      if (!nc[v->aux].is_short && v->a < f->nv) v->a = map[v->a];
      continue;
    }
    int arity = air_arity(v->op);
    if (arity >= 1 && v->a < f->nv) v->a = map[v->a];
    if (arity >= 2 && v->b < f->nv) v->b = map[v->b];
    if (arity == 3 && v->c < f->nv) v->c = map[v->c];
  }
  for (unsigned k = 0; k < f->ncalls; ++k)
    if (nc[k].has_vargc_val && nc[k].vargc_val < f->nv) nc[k].vargc_val = map[nc[k].vargc_val];
  for (unsigned k = 0; k < f->ncall_args; ++k)
    if (nca[k].val < f->nv) nca[k].val = map[nca[k].val];
  for (unsigned b = 0; b < f->nb; ++b) {
    if (air_exit_has_value(f->block[b].exit) && f->block[b].result < f->nv)
      f->block[b].result = map[f->block[b].result];
  }
  for (size_t k = 0; k < raw->nraw_calls; ++k) nrc[k].value = map[nrc[k].value];
  for (size_t k = 0; k < c->naddresses; ++k) c->addresses[k].value = map[c->addresses[k].value];
  for (size_t k = 0; k < c->nblobs; ++k) c->blobs[k].value = map[c->blobs[k].value];
  for (size_t k = 0; k < c->nmanaged_calls; ++k) c->managed_calls[k] = map[c->managed_calls[k]];

  free(f->v); f->v = nv; f->nv = out_nv; f->vcap = new_nv_cap;
  free(f->calls); f->calls = nc; f->ncalls = out_nc; f->callcap = new_ncalls_cap;
  free(f->call_args); f->call_args = nca; f->ncall_args = out_nca; f->call_argcap = new_ncargs_cap;
  free(raw->raw_calls); raw->raw_calls = nrc; raw->nraw_calls = out_nrc;
  free(map);
  f->frame_size = 0;
  f->neg_span = 0;
  f->extra_frame = 0;
  return 1;
}

static void air_jvm_image_emit_kernel(void) {
  AirJvmImage *img = &air_jvm_image;
  AirJvmModuleCapture *m = &air_jvm_module;
  char path[4096];
  if (snprintf(path, sizeof path, "%s/kernel.tsv", img->dir) >= (int)sizeof path) return;
  FILE *manifest = fopen(path, "wx");
  if (!manifest) return;
  fprintf(manifest, "AIWNIOS-AIR-KERNEL-1\n");

  unsigned *eligible = calloc(img->count ? img->count : 1, sizeof *eligible);
  if (!eligible) { fclose(manifest); return; }
  size_t ne = 0;
  for (size_t i = 0; i < img->count; ++i) {
    img->raw[i].batch = -1;
    if (!img->nodes[i].seen || !img->raw[i].ok) continue;
    const char *name = air_jvm_image_name(img->nodes[i].fun);
    if (!name || air_jvm_lookup_local(m->table, name, HC_HTT_FUN) != &img->nodes[i].fun->base.base.base ||
        img->nodes[i].entry != img->nodes[i].fun->exe_addr)
      continue;
    eligible[ne++] = (unsigned)i;
  }

  size_t kept = 0, dropped = 0;
  for (size_t i = 0; i < ne; ++i) {
    unsigned id = eligible[i];
    AirMachineCode probe = {0};
    AirCompileError diag = {0};
    if (air_jvm_kernel_compile_batch("HcrtKernelProbe", -2, &id, 1, &probe, &diag)) {
      eligible[kept++] = id;
    } else if (diag.message && !strcmp(diag.message, "unsupported JVM frame address use or escape") &&
               !img->raw[id].body.nexceptions && air_jvm_lower_heap_frame(&img->raw[id])) {
      free(probe.bytes);
      probe = (AirMachineCode){0};
      diag = (AirCompileError){0};
      if (air_jvm_kernel_compile_batch("HcrtKernelProbe", -2, &id, 1, &probe, &diag)) {
        eligible[kept++] = id;
      } else {
        img->raw[id].drop_why = diag.message ? diag.message : "air_emit_fail";
        ++dropped;
      }
    } else {
      img->raw[id].drop_why = diag.message ? diag.message : "air_emit_fail";
      ++dropped;
    }
    free(probe.bytes);
  }
  if (getenv("AIWN_AIR_JVM_KERNEL_DIAG")) {
    for (size_t i = 0; i < img->count; ++i)
      if (img->nodes[i].seen && img->raw[i].drop_why)
        fprintf(stderr, "kernel-drop\t%s\t%s\n", air_jvm_image_name(img->nodes[i].fun), img->raw[i].drop_why);
  }
  ne = kept;

  int nbatches = (int)((ne + JVM_KERNEL_BATCH - 1) / JVM_KERNEL_BATCH);
  for (size_t i = 0; i < ne; ++i) {
    img->raw[eligible[i]].batch = (int)(i / JVM_KERNEL_BATCH);
    img->raw[eligible[i]].batch_slot = (unsigned)(i % JVM_KERNEL_BATCH);
  }

  size_t total_emitted = 0;
  for (int b = 0; b < nbatches; ++b) {
    size_t start = (size_t)b * JVM_KERNEL_BATCH;
    size_t count = ne - start;
    if (count > JVM_KERNEL_BATCH) count = JVM_KERNEL_BATCH;
    char owner[64], file[4096];
    snprintf(owner, sizeof owner, "HcrtKernel_%d", b);
    AirMachineCode code = {0};
    AirCompileError diag = {0};
    if (air_jvm_kernel_compile_batch(owner, b, eligible + start, count, &code, &diag)) {
      if (snprintf(file, sizeof file, "%s/%s.class", img->dir, owner) < (int)sizeof file &&
          !air_jvm_write(file, &code)) {
        for (size_t i = 0; i < count; ++i) {
          const HcCHashFun *fn = img->nodes[eligible[start + i]].fun;
          char desc[32];
          air_jvm_kernel_descriptor(fn, desc, sizeof desc);
          fprintf(manifest, "%s\t%s\t%s\n", air_jvm_image_name(fn), owner, desc);
          ++total_emitted;
        }
      }
    }
    free(code.bytes);
  }

  fprintf(stderr, "air-jvm: unified HcrtKernel emitted %zu methods in %d classes (%zu skipped)\n",
          total_emitted, nbatches, dropped);
  free(eligible);
  fclose(manifest);
}
