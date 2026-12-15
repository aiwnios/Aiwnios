#include "backend/aot_inline_bridge.h"
/* A second, opt-in sink for the existing Cmp -> typed CIR -> AIR pipeline.
 * No HCRT source text crosses this boundary. Retain AIR by value until the
 * compiler closes its AOT scope: forward declarations and cycles are legal.
 * Only resolved symbolic edges survive; native addresses never reach disk. */
enum { JVM_IMAGE_LIMIT = 4096 };
typedef struct {
  const HcCHashFun *fun;
  AirJvmCapture body;
  const char *why;
  const uint8_t *entry;
  int seen, checked;
} AirJvmImageNode;
typedef struct {
  const char *dir;
  FILE *report;
  AirJvmImageNode *nodes;
  size_t count;
  char *excludes;
  const char *excluded[JVM_MODULE_LIMIT];
  size_t nexcluded;
  int failed;
} AirJvmImage;
static _Thread_local AirJvmImage air_jvm_image;

static const char *air_jvm_image_name(const HcCHashFun *fun) {
  const char *name = (const char *)fun->base.base.base.str;
  if (!name || !*name || (*name >= '0' && *name <= '9')) return NULL;
  for (size_t i = 0; name[i]; ++i) {
    char x = name[i];
    if (i >= 160 || !(x == '_' || (x >= 'A' && x <= 'Z') ||
        (x >= 'a' && x <= 'z') || (x >= '0' && x <= '9'))) return NULL;
  }
  return name;
}

static int air_jvm_image_id(const HcCHashFun *fun) {
  AirJvmImage *img = &air_jvm_image;
  for (size_t i = 0; i < img->count; ++i)
    if (img->nodes[i].fun == fun) return (int)i;
  if (img->count == JVM_IMAGE_LIMIT) { img->failed = 1; return -1; }
  img->nodes[img->count].fun = fun;
  return (int)img->count++;
}

static AirJvmImageNode *air_jvm_image_begin(CCmpCtrl *cc, const CLFuncInfo *info) {
  AirJvmImage *img = &air_jvm_image;
  if (!img->nodes || img->failed || !info->is_aot || !cc->backend_user_data4 ||
      (void *)(uintptr_t)cc->backend_user_data5 != air_jvm_module.table) return NULL;
  const HcCHashFun *fun = (const HcCHashFun *)(uintptr_t)cc->backend_user_data4;
  const char *name = air_jvm_image_name(fun);
  if (!name) return NULL;
  int id = air_jvm_image_id(fun);
  if (id < 0) return NULL;
  AirJvmImageNode *node = img->nodes + id;
  /* Cmp legitimately includes some files twice (StrA.HC in HCRT).
   * Follow its last definition for this symbol, then check both table
   * identity and final code offset again at seal. */
  if (node->seen) {
    air_jvm_drop_body(&node->body);
    *node = (AirJvmImageNode){.fun=fun};
  }
  node->seen = 1;
  node->entry = fun->exe_addr;
  if (air_jvm_named(name, img->excluded, img->nexcluded) >= 0)
    node->why = "environment";
  if (node->why) return NULL;
  return node;
}

/* HolyC allows an erased list cursor (T **p; p = *p). Only recognize
 * this recursive root if the AIR actually feeds a single read-only word
 * load back to the same pointer local. No second source, stores or calls. */
static int air_jvm_image_cursor(const AirFunction *f) {
  unsigned load = f->nv;
  if (f->argc != 1 || f->ncalls) return 0;
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = f->v + i;
    if (v->op == AIR_LOAD) {
      if (load != f->nv || (v->aux & ~16) != 8 || v->a >= i || f->v[v->a].op != AIR_VGET)
        return 0;
      load = i;
    } else if (v->op > AIR_VSET && v->op != AIR_ICMP && v->op != AIR_ZERO && v->op != AIR_ADD) return 0;
  }
  if (load == f->nv) return 0;
  int root = 0, back = 0;
  for (unsigned i = 0; i < f->nv; ++i) {
    const AirValue *v = f->v + i;
    if (v->op != AIR_VSET || v->imm != f->v[f->v[load].a].imm) continue;
    if (v->a >= i) return 0;
    if (f->v[v->a].op == AIR_ARG && !f->v[v->a].imm) root = 1;
    else if (v->a == load) back = 1;
    else return 0;
  }
  return root && back;
}

static void air_jvm_image_capture(AirJvmImageNode *node, const CLFuncInfo *info,
                                  const AirFunction *f, const DataItem *data, unsigned ndata) {
  AirJvmModuleCapture *m = &air_jvm_module;
  AirJvmCapture *c = &node->body;
  AirJvmRequest req = {.module_methods="image", .checked_memory=1};
  const HcCHashFun *fun = node->fun;
  const char *name = air_jvm_image_name(fun);
  /* Temporary call indices for this routine only. Resolve by the compiler's
   * symbol identity, never by spellings found in comments, macros or locals. */
  int ids[JVM_MODULE_LIMIT];
  m->nmethods = 0;
  for (unsigned i = 0; i < ndata; ++i) {
    const DataItem *d = data + i;
    if (!d->misc || (d->kind != DK_SHORT && d->kind != DK_RELOC)) continue;
    const HcCHash *h = (const HcCHash *)(uintptr_t)CL_MiscHi(d->misc);
    if (!h || !(h->type & HC_HTT_FUN) || !air_jvm_bucket_has(m->table, h)) continue;
    const HcCHashFun *dest = (const HcCHashFun *)h;
    const char *label = air_jvm_image_name(dest);
    if (!label) continue;
    int slot = air_jvm_named(label, m->methods, m->nmethods);
    if (slot >= 0) {
      if (air_jvm_image.nodes[ids[slot]].fun != dest) node->why = "ambiguous binding";
      continue;
    }
    fprintf(air_jvm_image.report, "ref\t%s\t%s\n", name, label);
    if (h->type & HC_HTF_IMPORT ||
        air_jvm_named(label, m->import_names, m->nimports) >= 0) continue;
    if (m->nmethods == JVM_MODULE_LIMIT) { node->why = "too many references"; break; }
    int id = air_jvm_image_id(dest);
    if (id < 0) return;
    ids[m->nmethods] = id;
    m->methods[m->nmethods++] = label;
  }
  if (!node->why) node->why = air_jvm_check_holyc(&req, fun, info, f);
  if (node->why) return;
  const HcCMemberLst *arg = fun->base.member_lst_and_root;
  for (unsigned i = 0; i < f->argc; ++i, arg = arg->next) {
    if (arg->member_class->ptr_stars_cnt == 2) {
      if (!air_jvm_image_cursor(f)) { node->why = "unproven pointer cursor"; return; }
      node->checked = 2;
    } else if (arg->member_class->ptr_stars_cnt) node->checked = 1;
  }
  if (!air_jvm_clone_function(&c->f, f)) node->why = "unsupported AIR body";
  else if (!air_jvm_module_bind(c, data, ndata, 0)) node->why = "cannot bind symbols";
  else if (c->nblobs || c->nglobals || c->naddresses) node->why = "needs guest data";
  else if (c->ncalls != c->f.ncalls) node->why = "unbound call or indirect call";
  /* A void function with only private-frame spills and no calls has no
   * observable implementation (including Cmp's prologues for empty bodies).
   * Never present it as a working API merely because it compiled. */
  if (!node->why && !c->ncalls && air_jvm_holyc_raw(fun->return_class) == RT_U0 &&
      !air_jvm_local_frame_only(&(AirJvmMethod){.function=&c->f}))
    node->why = "void body has no observable effect";
  if (node->why) return;
  c->symbol = fun;
  for (size_t i = 0; i < c->ncalls; ++i) {
    unsigned local = c->calls[i].index;
    c->calls[i].index = local < m->nmethods ? (unsigned)ids[local] :
                       (unsigned)(JVM_IMAGE_LIMIT + local - m->nmethods);
  }
}

/* Build each rooted subgraph using the ordinary AIR module emitter. The
 * original capture stays immutable except for the idempotent F64 adaptation.
 * Group-local method indices are assigned only after the closure is known. */
static int air_jvm_image_emit(unsigned root) {
  AirJvmImage *img = &air_jvm_image;
  AirJvmModuleCapture *m = &air_jvm_module;
  unsigned ids[JVM_MODULE_LIMIT] = {root};
  unsigned imports[JVM_MODULE_LIMIT];
  AirJvmImport linked[JVM_MODULE_LIMIT];
  size_t n = 1, ni = 0;
  int checked = img->nodes[root].checked;
  const char *name = air_jvm_image_name(img->nodes[root].fun);
  const char *why = NULL, *bad = NULL;
  for (size_t i = 0; !why && i < n; ++i) {
    AirJvmImageNode *node = img->nodes + ids[i];
    AirJvmCapture *c = &node->body;
    bad = air_jvm_image_name(node->fun);
    if (node->why) why = node->why;
    else if (!c->symbol) why = "no captured definition";
    else if (air_jvm_lookup_local(m->table, bad, HC_HTT_FUN) != &node->fun->base.base.base ||
             node->entry != node->fun->exe_addr)
      why = "rebound method";
    else if (node->checked && !checked) why = "pointer dependency without storage";
    for (size_t k = 0; !why && k < c->ncalls; ++k) {
      unsigned target = c->calls[k].index;
      if (target >= JVM_IMAGE_LIMIT) {
        unsigned idx = target - JVM_IMAGE_LIMIT;
        const HcCHash *h = m->import_symbols[idx];
        const HcCHashFun *fun = air_jvm_import_decl(h);
        if (!fun || air_jvm_lookup_local(m->table, m->import_names[idx], HC_HTT_FUN) != h ||
            !air_jvm_import_signature(fun, m->imports[idx].descriptor, 0))
          why = "incompatible host import";
        else if (checked && strcmp(m->imports[idx].class_name, "java/lang/Math"))
          why = "checked body requires pure imports";
        else {
          size_t p = 0;
          while (p < ni && imports[p] != idx) ++p;
          if (p == ni) { imports[ni] = idx; linked[ni++] = m->imports[idx]; }
        }
      } else {
        size_t p = 0;
        while (p < n && ids[p] != target) ++p;
        if (p == n) {
          if (n == JVM_MODULE_LIMIT) why = "closure too large";
          else ids[n++] = target;
        }
      }
    }
  }
  AirJvmMethod methods[JVM_MODULE_LIMIT] = {{0}};
  AirMachineCode code = {0};
  AirCompileError diagnostic = {0};
  if (!why) {
    m->nmethods = n;
    for (size_t i = 0; i < n; ++i) m->body[i].symbol = img->nodes[ids[i]].fun;
    for (size_t i = 0; !why && i < n; ++i) {
      AirJvmCapture c = img->nodes[ids[i]].body;
      bad = air_jvm_image_name(c.symbol);
      c.calls = air_jvm_copy_array(c.calls, c.ncalls, sizeof *c.calls);
      if (c.ncalls && !c.calls) { img->failed = 1; why = "allocation failure"; break; }
      for (size_t k = 0; k < c.ncalls; ++k) {
        unsigned target = c.calls[k].index;
        if (target >= JVM_IMAGE_LIMIT) c.calls[k].index = (unsigned)n + target - JVM_IMAGE_LIMIT;
        else for (unsigned p = 0; p < n; ++p) if (ids[p] == target) { c.calls[k].index = p; break; }
      }
      why = air_jvm_link_f64(m, &c);
      for (size_t k = 0; k < c.ncalls; ++k) {
        unsigned target = c.calls[k].index;
        if (target >= n) for (unsigned p = 0; p < ni; ++p)
          if (imports[p] == target - n) { c.calls[k].index = (unsigned)n + p; break; }
      }
      methods[i] = (AirJvmMethod){.name=bad, .function=&img->nodes[ids[i]].body.f,
          .calls=c.calls, .ncalls=c.ncalls,
          .returns_void=air_jvm_holyc_raw(c.symbol->return_class)==RT_U0};
      if (!why && !checked) why = air_jvm_local_frame_only(&methods[i]);
    }
  }
  char owner[192], file[4096];
  snprintf(owner, sizeof owner, "HcrtAuto_%s", name);
  if (!why) {
    bad = NULL;
    int ok = checked ?
      air_compile_jvm_module_checked(owner,methods,n,linked,ni,"aiwnios/runtime/LiveDataMemory$Checked",
                                     &code,&diagnostic) :
      air_compile_jvm_module_linked(owner,methods,n,NULL,0,NULL,0,linked,ni,1,&code,&diagnostic);
    if (!ok) why = diagnostic.message ? diagnostic.message : "cannot emit class";
  }
  if (!why && (snprintf(file,sizeof file,"%s/%s.class",img->dir,owner) >= (int)sizeof file ||
               air_jvm_write(file,&code))) img->failed = 1;
  if (why) fprintf(img->report,"skip\t%s\t%s\t%s\n",name,bad ? bad : "-",why);
  else {
    fprintf(img->report,"emit\t%s\t%d\t",name,checked);
    for (size_t i = n; i > 0; --i) fprintf(img->report,"%s%s",methods[i-1].name,i==1?"":",");
    fprintf(img->report,"\t");
    for (size_t i = 0; i < ni; ++i) fprintf(img->report,"%s%s",i?",":"",m->import_names[imports[i]]);
    fprintf(img->report,"\n");
  }
  for (size_t i = 0; i < n; ++i) free((void *)methods[i].calls);
  free(code.bytes);
  return !why;
}

static int64_t air_jvm_image_scope(void *table, int64_t op) {
  AirJvmImage *img = &air_jvm_image;
  AirJvmModuleCapture *m = &air_jvm_module;
  if (!op) {
    if (!table || m->table || !AiwnIsBootstrapBuild()) return 0;
    m->table = table;
    img->dir = getenv("AIWN_AIR_JVM_IMAGE");
    const char *excluded = getenv("AIWN_AIR_JVM_EXCLUDE");
    char path[4096];
    int ok = 1;
    if (!img->dir || !excluded || !(img->excludes = strdup(excluded)) ||
        snprintf(path,sizeof path,"%s/image.tsv",img->dir) >= (int)sizeof path ||
        !(img->report = fopen(path,"wx")) ||
        !(img->nodes = calloc(JVM_IMAGE_LIMIT,sizeof *img->nodes)) ||
        air_jvm_read_imports(m,air_jvm_config()->module_imports,0)) img->failed = 1;
    if (!img->failed) {
      img->nexcluded = air_jvm_split(img->excludes,img->excluded,1,&ok);
      if (!ok) img->failed = 1;
      fprintf(img->report,"AIWNIOS-AIR-IMAGE-1\n");
    }
    return 1;
  }
  if (m->table != table) return 1;
  size_t emitted = 0, seen = 0;
  for (size_t i = 0; op==1 && !img->failed && i < img->count; ++i)
    if (img->nodes[i].seen) { ++seen; emitted += air_jvm_image_emit((unsigned)i); }
  if (img->report) {
    if (op==1 && !img->failed) fprintf(img->report,"end\t%zu\t%zu\n",seen,emitted);
    if (ferror(img->report)) img->failed = 1;
    if (fclose(img->report)) img->failed = 1;
  }
  int ok = !img->failed && op == 1;
  if (!ok) fprintf(stderr,"air-jvm: incomplete AOT image, discard generated files\n");
  else fprintf(stderr,"air-jvm: Cmp captured %zu bodies and emitted %zu classes\n",seen,emitted);
  for (size_t i = 0; i < img->count; ++i) air_jvm_drop_body(&img->nodes[i].body);
  free(img->nodes); free(img->excludes);
  *img = (AirJvmImage){0};
  air_jvm_module_drop();
  return ok;
}
