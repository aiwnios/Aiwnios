// Private data shared by the AIR lowering and code-generation passes.

#define AIWN_PINNED_R15  (-1001)
#define AIWN_REGVAR_BASE (-2000)

#if AIWN_ARCH_WASM
#  define AIWN_WIN64 0
#elif defined(_WIN32) || defined(_WIN64)
#  define AIWN_WIN64 1
#else
#  define AIWN_WIN64 0
#endif

#define AIWN_ASM_RELOC_ABS      0
#define AIWN_ASM_RELOC_REL      1
#define AIWN_ASM_RELOC_EXPORT   2
#define AIWN_ASM_RELOC_FRAME    3
#define AIWN_ASM_RELOC_LOCAL    4
#define AIWN_ASM_RELOC_F_EXPORT 1
#define AIWN_ASM_RELOC_F_REL    2

#define AIWN_IET_REL_I32   8
#define AIWN_IET_ASM_IMM32 13
#define AIWN_IET_ASM_IMM64 14

static void aiwn_flush_code(void *rw_site, size_t len) {
  void *exec = aiwn_publish_code_ptr(rw_site);
  AIWN_CLEAR_CACHE((char *)exec, (char *)exec + len);
}

typedef enum { DK_BYTES, DK_RELOC, DK_JMPTAB, DK_SHORT, DK_JIT_ENTRY, DK_PGO_PTR, DK_AOT_SYM } DataKind;
typedef struct {
  DataKind kind;
  unsigned char *bytes;
  size_t len, cap, align, off;
  CCodeMisc *misc;
  uint64_t pgo_byte_off;
  const char *sym_name;
} DataItem;

typedef struct {
  uint32_t off;
  uint8_t width, kind, flags;
  int64_t addend;
  char name[AIWN_ASM_RELOC_NAME_MAX];
} AsmReloc;

static int is_f64(int raw) { return raw == RT_F64; }

static int64_t f64_byte_offset(uint64_t bits, int *ok) {
  double d;
  memcpy(&d, &bits, sizeof d);
  *ok = isfinite(d) && d == floor(d) && d >= (double)INT64_MIN &&
        d < 9223372036854775808.0;
  return *ok ? (int64_t)d : 0;
}

static int raw_unsigned(int raw) {
  return raw == RT_U8i || raw == RT_U16i || raw == RT_U32i || raw == RT_U64i ||
         raw == RT_PTR;
}

static int raw_bytes(int raw) {
  switch (raw) {
  case RT_U0:
    return 0;
  case RT_I8i:
  case RT_U8i:
    return 1;
  case RT_I16i:
  case RT_U16i:
    return 2;
  case RT_I32i:
  case RT_U32i:
    return 4;
  default:
    return 8;
  }
}

static int atomic_width(int raw) {
  switch (raw) {
  case RT_I8i:
  case RT_U8i:
    return 1;
  case RT_I16i:
  case RT_U16i:
    return 2;
  case RT_I32i:
  case RT_U32i:
    return 4;
  default:
    return 8;
  }
}

static size_t align_up(size_t v, size_t a) {
  return (v + a - 1) & ~(a - 1);
}

static int is_relcmp(int ty) {
  return ty == IC_LT || ty == IC_GT || ty == IC_LE || ty == IC_GE;
}

static void rpn_arity(int ty, int64_t len, int *pop, int *push) {
  *push = *pop = 0;
  switch (ty) {
  case IC_I64:
  case IC_F64:
  case IC_STR:
  case IC_CHR:
  case IC_STATIC:
  case IC_BASE_PTR:
  case IC_IREG:
  case IC_FREG:
  case IC_GLOBAL:
  case IC_RELOC:
  case IC_SHORT_ADDR:
  case IC_SCOPE_END:
    *push = 1;
    return;
  case IC_NOP:
  case __IC_SET_FRAME_SIZE:
  case IC_SUB_PROLOG:
  case __IC_SET_STATIC_DATA:
  case __IC_STATICS_SIZE:
  case IC_LABEL:
  case IC_GOTO:
  case IC_SUB_CALL:
  case IC_SUB_RET:
  case IC_LOCK:
  case IC_RAW_BYTES:
    return;
  case IC_RET:
  case IC_GOTO_IF:
  case __IC_ARG:
  case IC_GET_VARGS_PTR:
  case IC_BOUNDED_SWITCH:
  case IC_UNBOUNDED_SWITCH:
    *pop = 1;
    return;
  case IC_CALL:
  case __IC_CALL:
    *pop = (int)(len > 0 ? len : 0) + 1;
    *push = 1;
    return;
  case __IC_VARGS:
    *pop = (int)(len > 0 ? len : 0);
    *push = 1;
    return;
  case IC_STORE:
    *pop = 2;
    return;
  case IC_SELECT:
    *pop = 3;
    *push = 1;
    return;
  case IC_NEG:
  case IC_POS:
  case IC_LNOT:
  case IC_BNOT:
  case IC_TO_I64:
  case IC_TO_F64:
  case IC_TO_BOOL:
  case IC_TYPECAST:
  case IC_SQRT:
  case IC_SQR:
  case IC_SQR_I64:
  case IC_SQR_U64:
  case IC_ABS:
  case IC_SIGN_I64:
  case IC_SIN:
  case IC_COS:
  case IC_TAN:
  case IC_ATAN:
  case IC_DEREF:
  case IC_ADDR_OF:
  case IC_POST_INC:
  case IC_POST_DEC:
  case IC_PRE_INC:
  case IC_PRE_DEC:
  case IC_LOAD:
  case IC_FS:
  case IC_GS:
    *pop = 1;
    *push = 1;
    return;
  default:
    *pop = 2;
    *push = 1;
    return;
  }
}
