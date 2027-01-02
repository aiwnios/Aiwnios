/* Live E2K machine-code execution harness via OpenE2K/qemu-e2k.
 *
 * Compiles AIR IR functions with AIR_TARGET_E2K on any host, packages the
 * resulting E2K VLIW bundles, relocations, and guest data into minimal static
 * ELF64 executables (EM_MCST_ELBRUS = 175) with a jump-only guest ABI startup
 * and Linux syscall (sdisp %ctpr1, 0x3) wrapper, executes them under qemu-e2k,
 * and verifies every 64-bit return value and mutated guest memory region.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "air/air.h"
#include "air/e2k.h"
#include "air/memory_ops.h"
#include "e2k_bridge.h"
#include "e2k_decode.h"
#include "e2k_encode.h"

#include <elf.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef EM_MCST_ELBRUS
#define EM_MCST_ELBRUS 175
#endif

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
      exit(1);                                                               \
    }                                                                        \
  } while (0)

#define COUNT(a) ((unsigned)(sizeof(a) / sizeof((a)[0])))
#define ARG(n) {.op = AIR_ARG, .imm = (n)}
#define IMM(n) {.op = AIR_IMM, .imm = (uint64_t)(n)}
#define BIN(op_sym, lhs, rhs) {.op = AIR_##op_sym, .a = (lhs), .b = (rhs)}
#define RET(first, last, id) {.start = (first), .end = (last), .result = (id), .exit = AIR_RET}
#define FN(v, b, n) {AIR_LITERAL(v, b), .argc = (n), .param_f64 = (uint8_t[16]){0}}

enum {
  E2K_NR_EXIT = 1,
  E2K_NR_WRITE = 4,
  E2K_CODE_VADDR = 0x400000,
  E2K_DATA_VADDR = 0x800000,
  E2K_CODE_CAP = 2 * 1024 * 1024,
  E2K_DATA_CAP = 1 * 1024 * 1024,
  E2K_STACK_SIZE = 256 * 1024,
  E2K_STACK_TOP = E2K_DATA_VADDR + E2K_STACK_SIZE,
  E2K_MAX_RELOCS = 64,
  E2K_MAX_CALLS = 8192
};

typedef struct {
  uint64_t fn_vaddr;
  uint64_t fs_val;
  uint64_t gs_val;
  unsigned argc;
  uint64_t args[12];
  uint64_t expected;
  int check_nan;
  int is_f32;
  const char *label;
} GuestCall;

typedef struct {
  uint8_t *code;
  size_t code_len;
  uint8_t *data;
  size_t data_len;
  uint32_t e_flags;
  GuestCall *calls;
  size_t ncalls;
  size_t calls_cap;
  uint64_t results_vaddr;
  uint64_t post_dump_vaddr;
  size_t post_dump_len;
} ElfImage;

static void image_init(ElfImage *img, unsigned isa_rev) {
  memset(img, 0, sizeof(*img));
  img->code = calloc(1, E2K_CODE_CAP);
  img->data = calloc(1, E2K_DATA_CAP);
  img->calls_cap = E2K_MAX_CALLS;
  img->calls = calloc(img->calls_cap, sizeof(GuestCall));
  CHECK(img->code && img->data && img->calls);
  /* Reserve space for Elf64_Ehdr + 2 Elf64_Phdr at start of CODE segment,
   * then start executable bundles on a clean 4 KiB boundary. */
  img->code_len = 0x1000;
  /* Reserve bottom 256 KiB of DATA segment exclusively for the guest stack. */
  img->data_len = E2K_STACK_SIZE;
  img->e_flags = (isa_rev & 0xffu) << 24;
}

static void image_dispose(ElfImage *img) {
  free(img->code);
  free(img->data);
  free(img->calls);
  memset(img, 0, sizeof(*img));
}

static uint64_t image_alloc_data(ElfImage *img, const void *init, size_t size, size_t align) {
  if (align < 8) align = 8;
  size_t off = (img->data_len + align - 1) & ~(align - 1);
  CHECK(off + size <= E2K_DATA_CAP);
  if (init && size) {
    memcpy(img->data + off, init, size);
  } else if (size) {
    memset(img->data + off, 0, size);
  }
  img->data_len = off + size;
  return E2K_DATA_VADDR + (uint64_t)off;
}

static size_t align_code_cursor(ElfImage *img) {
  size_t off = (img->code_len + 63u) & ~(size_t)63u;
  size_t pad = air_e2k_target_padding(E2K_CODE_VADDR + off);
  if (pad) off += pad;
  CHECK(off < E2K_CODE_CAP);
  if (off > img->code_len) {
    CHECK((off - img->code_len) % 8 == 0);
    CHECK(air_e2k_pad(img->code + img->code_len, off - img->code_len));
    img->code_len = off;
  }
  return off;
}

static void emit_bundle(ElfImage *img, const AirE2kBundle *b) {
  size_t need = air_e2k_pack(b, NULL, 0);
  CHECK(need > 0 && img->code_len + need <= E2K_CODE_CAP);
  size_t got = air_e2k_pack(b, img->code + img->code_len, E2K_CODE_CAP - img->code_len);
  CHECK(got == need);
  img->code_len += got;
}

static uint64_t image_compile_fn(ElfImage *img, AirFunction *f,
                                 const uint64_t *reloc_addrs, unsigned nreloc,
                                 const char *label) {
  size_t off = align_code_cursor(img);
  f->e2k_code_page_offset = (uint16_t)((E2K_CODE_VADDR + off) & 4095u);

  AirMachineCode code = {0};
  AirRelocs rs = {0};
  AirCompileError err = {0};
  if (!air_compile_detailed(AIR_TARGET_E2K, f, &code, &rs, &err)) {
    fprintf(stderr, "air_compile_detailed(%s) failed: %s (line %u)\n",
            label, err.message ? err.message : "unknown", err.line);
    exit(1);
  }
  CHECK(code.size > 0 && off + code.size <= E2K_CODE_CAP);

  for (size_t i = 0; i < rs.count; ++i) {
    const AirReloc *r = rs.items + i;
    CHECK(r->kind == AIR_RELOC_E2K_LITERAL64 && r->count == 8);
    CHECK(r->id < nreloc && r->site <= code.size - 8);
    uint64_t addr = reloc_addrs[r->id] + (uint64_t)r->addend;
    air_e2k_write_literal64(code.bytes + r->site, addr);
  }
  air_relocs_dispose(&rs);

  memcpy(img->code + off, code.bytes, code.size);
  img->code_len = off + code.size;
  air_machine_code_dispose(&code);
  return E2K_CODE_VADDR + (uint64_t)off;
}

static void image_add_call(ElfImage *img, uint64_t fn_vaddr, unsigned argc,
                           const uint64_t *args, uint64_t expected,
                           const char *label) {
  CHECK(img->ncalls < img->calls_cap);
  CHECK(argc <= 12);
  GuestCall *c = &img->calls[img->ncalls++];
  memset(c, 0, sizeof(*c));
  c->fn_vaddr = fn_vaddr;
  c->argc = argc;
  for (unsigned i = 0; i < argc; ++i) c->args[i] = args[i];
  c->expected = expected;
  c->label = label;
}

static void image_add_fp_call(ElfImage *img, uint64_t fn_vaddr, unsigned argc,
                              const uint64_t *args, uint64_t expected,
                              int check_nan, int is_f32, const char *label) {
  image_add_call(img, fn_vaddr, argc, args, expected, label);
  img->calls[img->ncalls - 1].check_nan = check_nan;
  img->calls[img->ncalls - 1].is_f32 = is_f32;
}

static void image_add_tls_call(ElfImage *img, uint64_t fn_vaddr,
                               uint64_t fs_val, uint64_t gs_val,
                               uint64_t expected, const char *label) {
  image_add_call(img, fn_vaddr, 0, NULL, expected, label);
  img->calls[img->ncalls - 1].fs_val = fs_val;
  img->calls[img->ncalls - 1].gs_val = gs_val;
}

static void emit_mov_imm64(ElfImage *img, unsigned dst_reg, uint64_t val) {
  AirE2kBundle b = {0};
  CHECK(air_e2k_add(&b, 0, AIR_E2K_ADDD, dst_reg, air_e2k_u5(0),
                    air_e2k_literal64(val)));
  emit_bundle(img, &b);
}

static void emit_syscall1(ElfImage *img, uint64_t nr, uint64_t arg0) {
  AirE2kBundle b1 = {0};
  CHECK(air_e2k_setwd(&b1, 12, 1, 0));
  CHECK(air_e2k_disp(&b1, 1, 0));
  b1.cs0 |= (2u << 28) | 0x3u; /* sdisp %ctpr1, 0x3 */
  CHECK(air_e2k_nop(&b1, 4));
  emit_bundle(img, &b1);

  AirE2kBundle b2 = {0};
  CHECK(air_e2k_add(&b2, 0, AIR_E2K_ADDD, air_e2k_r(8), air_e2k_u5(0), air_e2k_imm(nr)));
  CHECK(air_e2k_add(&b2, 1, AIR_E2K_ADDD, air_e2k_r(9), air_e2k_u5(0), air_e2k_imm(arg0)));
  CHECK(air_e2k_call(&b2, 1, 4, AIR_E2K_ALWAYS));
  emit_bundle(img, &b2);
}

static void emit_syscall3(ElfImage *img, uint64_t nr, uint64_t arg0,
                          uint64_t arg1, uint64_t arg2) {
  AirE2kBundle b1 = {0};
  CHECK(air_e2k_setwd(&b1, 12, 1, 0));
  CHECK(air_e2k_disp(&b1, 1, 0));
  b1.cs0 |= (2u << 28) | 0x3u; /* sdisp %ctpr1, 0x3 */
  CHECK(air_e2k_nop(&b1, 4));
  emit_bundle(img, &b1);

  AirE2kBundle b2 = {0};
  CHECK(air_e2k_add(&b2, 0, AIR_E2K_ADDD, air_e2k_r(8), air_e2k_u5(0), air_e2k_imm(nr)));
  CHECK(air_e2k_add(&b2, 1, AIR_E2K_ADDD, air_e2k_r(9), air_e2k_u5(0), air_e2k_imm(arg0)));
  emit_bundle(img, &b2);

  AirE2kBundle b3 = {0};
  CHECK(air_e2k_add(&b3, 0, AIR_E2K_ADDD, air_e2k_r(10), air_e2k_u5(0), air_e2k_literal64(arg1)));
  CHECK(air_e2k_add(&b3, 1, AIR_E2K_ADDD, air_e2k_r(11), air_e2k_u5(0), air_e2k_literal64(arg2)));
  CHECK(air_e2k_call(&b3, 1, 4, AIR_E2K_ALWAYS));
  emit_bundle(img, &b3);
}

/* Emit _start trampoline that calls every registered guest function under the
 * AIR jump-only E2K ABI, captures each 64-bit %r0 result, writes results (and
 * optional post-state data snapshot) to stdout, and exits cleanly. */
static uint64_t finalize_and_write_elf(ElfImage *img, const char *path) {
  img->results_vaddr = image_alloc_data(img, NULL, img->ncalls * 8u, 16);

  /* Allocate any overflow argument blocks (>8 args) ahead of code emission. */
  uint64_t *tail_vaddrs = calloc(img->ncalls ? img->ncalls : 1, sizeof(uint64_t));
  CHECK(tail_vaddrs);
  for (size_t i = 0; i < img->ncalls; ++i) {
    if (img->calls[i].argc > 8) {
      unsigned extra = img->calls[i].argc - 8;
      tail_vaddrs[i] = image_alloc_data(img, &img->calls[i].args[8], extra * 8u, 16);
    }
  }

  size_t entry_off = align_code_cursor(img);
  uint64_t entry_vaddr = E2K_CODE_VADDR + (uint64_t)entry_off;

  for (size_t i = 0; i < img->ncalls; ++i) {
    const GuestCall *c = &img->calls[i];

    /* Ensure guest window >= 12 pairs, fresh SP/FP, TLS globals, and args. */
    AirE2kBundle bw = {0};
    CHECK(air_e2k_setwd(&bw, 12, 1, 1));
    CHECK(air_e2k_add(&bw, 0, AIR_E2K_ADDD, air_e2k_r(AIR_E2K_SP),
                      air_e2k_u5(0), air_e2k_literal64(E2K_STACK_TOP)));
    emit_bundle(img, &bw);

    AirE2kBundle bfp = {0};
    CHECK(air_e2k_add(&bfp, 0, AIR_E2K_ADDD, air_e2k_r(AIR_E2K_FP),
                      air_e2k_r(AIR_E2K_SP), air_e2k_imm(0)));
    emit_bundle(img, &bfp);

    if (c->fs_val || c->gs_val) {
      emit_mov_imm64(img, air_e2k_g(AIR_E2K_TLS0), c->fs_val);
      emit_mov_imm64(img, air_e2k_g(AIR_E2K_TLS1), c->gs_val);
    }

    unsigned reg_args = c->argc < 8 ? c->argc : 8;
    for (unsigned a = 0; a < reg_args; ++a) {
      emit_mov_imm64(img, air_e2k_r(a), c->args[a]);
    }
    if (c->argc > 8) {
      emit_mov_imm64(img, air_e2k_r(AIR_E2K_TAIL), tail_vaddrs[i]);
    }

    /* Emit %r8 return target and ct %ctpr1, then align return target cleanly
     * away from MCSTBug 146897 end-of-page banks. We reserve 128 bytes max
     * for the load+movtd+ct sequence and compute the exact aligned return PC. */
    size_t call_seq_start = img->code_len;
    size_t worst_ret_off = (call_seq_start + 128u + 63u) & ~(size_t)63u;
    size_t pad = air_e2k_target_padding(E2K_CODE_VADDR + worst_ret_off);
    uint64_t ret_vaddr = E2K_CODE_VADDR + (uint64_t)(worst_ret_off + pad);

    emit_mov_imm64(img, air_e2k_r(AIR_E2K_LINK), ret_vaddr);
    emit_mov_imm64(img, air_e2k_r(AIR_E2K_NATIVE_TARGET), c->fn_vaddr);
    AirE2kBundle bprep = {0};
    CHECK(air_e2k_movtd(&bprep, 1, air_e2k_reg(air_e2k_r(AIR_E2K_NATIVE_TARGET))));
    emit_bundle(img, &bprep);
    AirE2kBundle bct = {0};
    CHECK(air_e2k_ct(&bct, 1, AIR_E2K_ALWAYS));
    emit_bundle(img, &bct);

    CHECK(img->code_len <= worst_ret_off + pad);
    if (img->code_len < worst_ret_off + pad) {
      size_t gap = (worst_ret_off + pad) - img->code_len;
      CHECK(air_e2k_pad(img->code + img->code_len, gap));
      img->code_len += gap;
    }
    CHECK(E2K_CODE_VADDR + (uint64_t)img->code_len == ret_vaddr);

    /* Capture %dr0 into results[i] after restoring window size. */
    AirE2kBundle bcap1 = {0};
    CHECK(air_e2k_setwd(&bcap1, 12, 1, 1));
    CHECK(air_e2k_add(&bcap1, 0, AIR_E2K_ADDD, air_e2k_r(14), air_e2k_u5(0),
                      air_e2k_literal64(img->results_vaddr + (uint64_t)(i * 8u))));
    emit_bundle(img, &bcap1);

    AirE2kBundle bcap2 = {0};
    CHECK(air_e2k_add(&bcap2, 2, AIR_E2K_STD, air_e2k_r(0), air_e2k_r(14),
                      air_e2k_imm(0)));
    emit_bundle(img, &bcap2);
  }

  /* Write all captured results (and optional post-state data region) in <=16 KiB
   * chunks so stdout pipes never truncate a single write. */
  const uint64_t chunk_max = 16384;
  uint64_t total_res = (uint64_t)img->ncalls * 8u;
  for (uint64_t ofs = 0; ofs < total_res; ofs += chunk_max) {
    uint64_t sz = total_res - ofs;
    if (sz > chunk_max) sz = chunk_max;
    emit_syscall3(img, E2K_NR_WRITE, 1, img->results_vaddr + ofs, sz);
  }
  for (uint64_t ofs = 0; ofs < img->post_dump_len; ofs += chunk_max) {
    uint64_t sz = img->post_dump_len - ofs;
    if (sz > chunk_max) sz = chunk_max;
    emit_syscall3(img, E2K_NR_WRITE, 1, img->post_dump_vaddr + ofs, sz);
  }
  emit_syscall1(img, E2K_NR_EXIT, 0);

  free(tail_vaddrs);

  /* Populate ELF64 header and 2 PT_LOAD program headers (CODE RX + DATA RW). */
  size_t code_file_sz = (img->code_len + 4095u) & ~(size_t)4095u;
  size_t data_file_sz = (img->data_len + 4095u) & ~(size_t)4095u;

  Elf64_Ehdr *eh = (Elf64_Ehdr *)img->code;
  memset(eh, 0, sizeof(*eh));
  memcpy(eh->e_ident, ELFMAG, SELFMAG);
  eh->e_ident[EI_CLASS] = ELFCLASS64;
  eh->e_ident[EI_DATA] = ELFDATA2LSB;
  eh->e_ident[EI_VERSION] = EV_CURRENT;
  eh->e_ident[EI_OSABI] = ELFOSABI_NONE;
  eh->e_type = ET_EXEC;
  eh->e_machine = EM_MCST_ELBRUS;
  eh->e_version = EV_CURRENT;
  eh->e_entry = entry_vaddr;
  eh->e_phoff = sizeof(Elf64_Ehdr);
  eh->e_ehsize = sizeof(Elf64_Ehdr);
  eh->e_phentsize = sizeof(Elf64_Phdr);
  eh->e_phnum = 2;
  eh->e_flags = img->e_flags;

  Elf64_Phdr *ph = (Elf64_Phdr *)(img->code + sizeof(Elf64_Ehdr));
  memset(ph, 0, 2 * sizeof(*ph));
  ph[0].p_type = PT_LOAD;
  ph[0].p_flags = PF_R | PF_X;
  ph[0].p_offset = 0;
  ph[0].p_vaddr = E2K_CODE_VADDR;
  ph[0].p_paddr = E2K_CODE_VADDR;
  ph[0].p_filesz = code_file_sz;
  ph[0].p_memsz = code_file_sz;
  ph[0].p_align = 4096;

  ph[1].p_type = PT_LOAD;
  ph[1].p_flags = PF_R | PF_W;
  ph[1].p_offset = code_file_sz;
  ph[1].p_vaddr = E2K_DATA_VADDR;
  ph[1].p_paddr = E2K_DATA_VADDR;
  ph[1].p_filesz = data_file_sz;
  ph[1].p_memsz = E2K_DATA_CAP;
  ph[1].p_align = 4096;

  FILE *f = fopen(path, "wb");
  CHECK(f != NULL);
  CHECK(fwrite(img->code, 1, code_file_sz, f) == code_file_sz);
  CHECK(fwrite(img->data, 1, data_file_sz, f) == data_file_sz);
  CHECK(fclose(f) == 0);
  CHECK(chmod(path, 0755) == 0);
  return entry_vaddr;
}

static void run_and_verify(const char *qemu_bin, const char *cpu_opt,
                           const ElfImage *img, const char *elf_path,
                           uint8_t *out_post_dump) {
  int pipefd[2];
  CHECK(pipe(pipefd) == 0);

  pid_t pid = fork();
  CHECK(pid >= 0);
  if (pid == 0) {
    close(pipefd[0]);
    dup2(pipefd[1], STDOUT_FILENO);
    close(pipefd[1]);
    if (cpu_opt && cpu_opt[0]) {
      execl(qemu_bin, qemu_bin, "-cpu", cpu_opt, elf_path, (char *)NULL);
    } else {
      execl(qemu_bin, qemu_bin, elf_path, (char *)NULL);
    }
    _exit(127);
  }
  close(pipefd[1]);

  size_t expect_bytes = img->ncalls * 8u + img->post_dump_len;
  uint8_t *buf = malloc(expect_bytes + 256u);
  CHECK(buf != NULL);
  size_t got = 0;
  for (;;) {
    ssize_t n = read(pipefd[0], buf + got, expect_bytes + 256u - got);
    if (n < 0) {
      if (errno == EINTR) continue;
      CHECK(0);
    }
    if (n == 0) break;
    got += (size_t)n;
    if (got >= expect_bytes + 256u) break;
  }
  close(pipefd[0]);

  int status = 0;
  CHECK(waitpid(pid, &status, 0) == pid);
  if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
    fprintf(stderr, "FAIL: qemu-e2k (%s) exited abnormally: status=0x%x\n",
            elf_path, status);
    exit(1);
  }
  if (got != expect_bytes) {
    fprintf(stderr, "FAIL: %s stdout byte count=%zu expected=%zu\n",
            elf_path, got, expect_bytes);
    exit(1);
  }

  for (size_t i = 0; i < img->ncalls; ++i) {
    uint64_t val = 0;
    memcpy(&val, buf + i * 8u, 8);
    const GuestCall *c = &img->calls[i];
    if (c->check_nan) {
      int ok = c->is_f32
                 ? (val <= UINT32_MAX && (val & UINT32_C(0x7fffffff)) > UINT32_C(0x7f800000))
                 : ((val & INT64_MAX) > UINT64_C(0x7ff0000000000000));
      if (!ok) {
        fprintf(stderr, "FAIL [%s] case %zu: expected NaN, got=0x%016" PRIx64 "\n",
                c->label ? c->label : "?", i, val);
        exit(1);
      }
    } else if (val != c->expected) {
      fprintf(stderr, "FAIL [%s] case %zu: got=0x%016" PRIx64 " expected=0x%016" PRIx64 "\n",
              c->label ? c->label : "?", i, val, c->expected);
      exit(1);
    }
  }

  if (img->post_dump_len && out_post_dump) {
    memcpy(out_post_dump, buf + img->ncalls * 8u, img->post_dump_len);
  }
  free(buf);
}

/* -------------------- Suite 1: Core ABI, Control Flow, Calls, Atomics, Bounds -------------------- */

static void run_core_suite(const char *qemu_bin, const char *work_dir) {
  ElfImage img;
  image_init(&img, 3); /* elbrus-v3 */

  /* 1. Integer leaf: a + b */
  {
    AirValue v[] = {ARG(0), ARG(1), BIN(ADD, 0, 1)};
    AirBlock b[] = {RET(0, 3, 2)};
    AirFunction f = FN(v, b, 2);
    uint64_t fn = image_compile_fn(&img, &f, NULL, 0, "integer leaf");
    image_add_call(&img, fn, 2, (uint64_t[]){15, 27}, 42, "integer leaf");
  }

  /* 2. Fs/Gs TLS globals via AIR_SEG_LOAD */
  {
    AirValue v[] = {{.op = AIR_SEG_LOAD}, {.op = AIR_SEG_LOAD, .aux = 1, .imm = 8}, BIN(XOR, 0, 1)};
    AirBlock b[] = {RET(0, 3, 2)};
    AirFunction f = FN(v, b, 0);
    uint64_t fn = image_compile_fn(&img, &f, NULL, 0, "Fs/Gs globals");
    uint64_t fs = UINT64_C(0x0011223344556677);
    uint64_t gs = UINT64_C(0x1234567887654321);
    image_add_tls_call(&img, fn, fs, gs, fs ^ gs, "Fs/Gs globals");
  }

  /* 3. Relocated data & pointer slot */
  {
    uint64_t init_data[2] = {9, 0x13245};
    uint64_t data_va = image_alloc_data(&img, init_data, sizeof(init_data), 8);
    uint64_t slot_init = data_va + 8;
    uint64_t slot_va = image_alloc_data(&img, &slot_init, sizeof(slot_init), 8);
    uint64_t refs[] = {data_va, slot_va};
    AirValue v[] = {{.op = AIR_DATA_ADDR, .imm = 8}, {.op = AIR_SHORT_ADDR, .aux = 1},
                    {.op = AIR_ICMP, .a = 0, .b = 1, .aux = AIR_CC_EQ},
                    {.op = AIR_LOAD, .aux = 8}, BIN(ADD, 2, 3)};
    AirBlock b[] = {RET(0, 5, 4)};
    AirFunction f = FN(v, b, 0);
    uint64_t fn = image_compile_fn(&img, &f, refs, 2, "relocated data");
    image_add_call(&img, fn, 0, NULL, init_data[1] + 1, "relocated data");
  }

  /* 4. Logical frame & signed 16-bit load */
  {
    AirValue v[] = {ARG(0), {.op = AIR_FRAME_ADDR, .imm = (uint64_t)-8},
                    {.op = AIR_STORE, .a = 1, .b = 0, .aux = 2},
                    {.op = AIR_LOAD, .a = 1, .aux = 18}};
    AirBlock b[] = {RET(0, 4, 3)};
    AirFunction f = FN(v, b, 1);
    f.frame_size = 8;
    uint64_t fn = image_compile_fn(&img, &f, NULL, 0, "logical frame");
    image_add_call(&img, fn, 1, (uint64_t[]){0x1ff80}, (uint64_t)-128, "logical frame");
  }

  /* 5. Loop-carried variable (AIR_VSET/AIR_VGET + AIR_JNZ) */
  {
    AirValue v[] = {IMM(0), {.op = AIR_VSET, .a = 0},
                    {.op = AIR_VGET}, IMM(1), BIN(ADD, 2, 3), {.op = AIR_VSET, .a = 4},
                    ARG(0), {.op = AIR_ICMP, .a = 4, .b = 6, .aux = AIR_CC_SLT},
                    {.op = AIR_VGET}};
    AirBlock b[] = {{.end = 2, .exit = AIR_NEXT},
                    {.start = 2, .end = 8, .exit = AIR_JNZ, .result = 7, .target = 1},
                    RET(8, 9, 8)};
    AirFunction f = FN(v, b, 1);
    f.vars = (AirVar[]){{.type = AIR_I64}};
    f.nvars = 1;
    uint64_t fn = image_compile_fn(&img, &f, NULL, 0, "loop variable");
    image_add_call(&img, fn, 1, (uint64_t[]){13}, 13, "loop(13)");
    image_add_call(&img, fn, 1, (uint64_t[]){(uint64_t)-1}, 1, "loop(-1)");
  }

  /* 6. PC-relative label + indirect jump (AIR_LADDR + AIR_JMPI) */
  {
    AirValue v[] = {{.op = AIR_LADDR, .aux = 2}, IMM(3), IMM(41)};
    AirBlock b[] = {{.end = 1, .exit = AIR_JMPI, .result = 0}, RET(1, 2, 1), RET(2, 3, 2)};
    AirFunction f = FN(v, b, 0);
    uint64_t fn = image_compile_fn(&img, &f, NULL, 0, "indirect jump");
    image_add_call(&img, fn, 0, NULL, 41, "indirect jump");
  }

  /* 7. Sparse signed range AIR_SWITCH across all 17 boundary keys */
  {
    AirSwitchCase cases[] = {{(uint64_t)-71, 1, 3}, {(uint64_t)-1, 2, 0},
                             {0, 1, 7}, {9, 2, 0}, {100, 1, 50}, {INT64_MAX, 2, 0}};
    AirSwitch sw[] = {{0, COUNT(cases), 3}};
    AirValue v[] = {ARG(0), IMM(11), IMM(22), IMM(33)};
    AirBlock b[] = {{.end = 1, .exit = AIR_SWITCH}, RET(1, 2, 1), RET(2, 3, 2), RET(3, 4, 3)};
    AirFunction f = FN(v, b, 1);
    f.switches = sw;
    f.nswitches = 1;
    f.switch_cases = cases;
    f.nswitch_cases = COUNT(cases);
    uint64_t fn = image_compile_fn(&img, &f, NULL, 0, "sparse switch");
    int64_t keys[] = {INT64_MIN, -72, -71, -69, -68, -67, -1, 0, 7, 8, 9, 10, 99, 100, 150, 151, INT64_MAX};
    for (unsigned i = 0; i < COUNT(keys); ++i) {
      int64_t x = keys[i];
      uint64_t ans = ((x >= -71 && x <= -68) || (x >= 0 && x <= 7) || (x >= 100 && x <= 150))
                       ? 11 : (x == -1 || x == 9 || x == INT64_MAX) ? 22 : 33;
      image_add_call(&img, fn, 1, (uint64_t[]){(uint64_t)x}, ans, "sparse switch");
    }
  }

  /* 8. 10-arg guest call + overflow args + recursive factorial via late-bound slot */
  {
    AirValue callee[] = {ARG(0), ARG(7), ARG(8), ARG(9),
                         BIN(ADD, 0, 1), BIN(ADD, 2, 3), BIN(ADD, 4, 5)};
    AirBlock sum_b[] = {RET(0, 7, 6)};
    AirFunction g = FN(callee, sum_b, 10);
    uint64_t child = image_compile_fn(&img, &g, NULL, 0, "10-arg callee");
    uint64_t args10[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    image_add_call(&img, child, 10, args10, 28, "10-arg callee");

    AirValue caller[] = {ARG(0), IMM(5), BIN(ADD, 0, 1), IMM(child),
                         IMM(1), IMM(2), IMM(3), IMM(4), IMM(5), IMM(6), IMM(7), IMM(8), IMM(9), IMM(10),
                         {.op = AIR_CALL, .a = 3}, BIN(ADD, 14, 2), ARG(0), BIN(ADD, 15, 16), BIN(ADD, 17, 2)};
    AirBlock ret_b[] = {RET(0, 19, 18)};
    AirCallArg ca[10];
    for (unsigned i = 0; i < 10; ++i) ca[i] = (AirCallArg){.val = i + 4};
    AirCall cs[] = {{.nargs = 10}};
    AirFunction f = FN(caller, ret_b, 1);
    f.call_args = ca;
    f.ncall_args = COUNT(ca);
    f.calls = cs;
    f.ncalls = 1;
    uint64_t parent = image_compile_fn(&img, &f, NULL, 0, "10-arg caller");
    image_add_call(&img, parent, 1, (uint64_t[]){20}, 98, "10-arg caller");

    uint64_t slot_va = image_alloc_data(&img, NULL, 8, 8);
    AirValue fact[] = {ARG(0), IMM(1), {.op = AIR_ICMP, .a = 0, .b = 1, .aux = AIR_CC_ULE},
                       ARG(0), IMM(1), BIN(SUB, 3, 4), {.op = AIR_CALL}, BIN(MUL, 3, 6), IMM(1)};
    AirBlock fb[] = {{.end = 3, .exit = AIR_JNZ, .target = 2, .result = 2},
                    RET(3, 8, 7), RET(8, 9, 8)};
    AirFunction ff = FN(fact, fb, 1);
    ff.call_args = (AirCallArg[]){{.val = 5}};
    ff.ncall_args = 1;
    ff.calls = (AirCall[]){{.nargs = 1, .is_short = 1}};
    ff.ncalls = 1;
    uint64_t rec = image_compile_fn(&img, &ff, &slot_va, 1, "recursive fact");
    /* Patch the late-bound slot in DATA directly before writing the ELF. */
    memcpy(img.data + (slot_va - E2K_DATA_VADDR), &rec, 8);
    image_add_call(&img, rec, 1, (uint64_t[]){10}, 3628800, "fact(10)");
    image_add_call(&img, rec, 1, (uint64_t[]){0}, 1, "fact(0)");
  }

  /* 9. High register pressure (>64 GPRs, based %b registers, spills, nested non-leaf) */
  {
    enum { N = 120 };
    AirValue v[N * 4 + 3] = {ARG(0)};
    uint64_t arr[N], sum = 0;
    unsigned n = 1;
    for (unsigned i = 0; i < N; ++i) {
      arr[i] = UINT64_C(0x13412312001) * i + 17;
      sum += arr[i];
      v[n++] = (AirValue)IMM(i * 8);
      v[n] = (AirValue)BIN(ADD, 0, n - 1); ++n;
      v[n] = (AirValue){.op = AIR_LOAD, .a = n - 1, .aux = 8}; ++n;
    }
    unsigned acc = 3;
    for (unsigned i = 1; i < N; ++i) {
      v[n] = (AirValue)BIN(ADD, acc, 3 * i + 3);
      acc = n++;
    }
    AirBlock b[] = {RET(0, n, acc)};
    AirFunction f = FN(v, b, 1);
    f.nv = n;
    uint64_t arr_va = image_alloc_data(&img, arr, sizeof(arr), 8);
    uint64_t leaf_fn = image_compile_fn(&img, &f, NULL, 0, "pressure leaf");
    image_add_call(&img, leaf_fn, 1, (uint64_t[]){arr_va}, sum, "pressure leaf");

    AirValue w[] = {ARG(0), IMM(leaf_fn), {.op = AIR_CALL, .a = 1}, IMM(7), BIN(ADD, 2, 3)};
    AirBlock wb[] = {RET(0, 5, 4)};
    AirFunction wf = FN(w, wb, 1);
    wf.calls = (AirCall[]){{.nargs = 1}};
    wf.ncalls = 1;
    wf.call_args = (AirCallArg[]){{.val = 0}};
    wf.ncall_args = 1;
    uint64_t inner = image_compile_fn(&img, &wf, NULL, 0, "small caller");
    image_add_call(&img, inner, 1, (uint64_t[]){arr_va}, sum + 7, "small caller");

    v[n++] = (AirValue)IMM(inner);
    v[n] = (AirValue){.op = AIR_CALL, .a = n - 1}; ++n;
    v[n] = (AirValue)BIN(ADD, acc, n - 1); ++n;
    f.nv = b[0].end = n;
    b[0].result = n - 1;
    f.calls = (AirCall[]){{.nargs = 1}};
    f.ncalls = 1;
    f.call_args = (AirCallArg[]){{.val = 0}};
    f.ncall_args = 1;
    uint64_t wide = image_compile_fn(&img, &f, NULL, 0, "pressure non-leaf");
    image_add_call(&img, wide, 1, (uint64_t[]){arr_va}, 2 * sum + 7, "pressure non-leaf");
  }

  /* 10. Post-execution DATA region to verify in-memory mutations:
   *     [0..279]   memcpy/memset/vec buffer
   *     [280..287] atomic u64 cell (init 0x8877665544332211)
   *     [288..289] bitop bytes {0x87, 0x55}
   *     [296..319] bounds check report[3] (uint64_t[3])
   */
  uint8_t post_init[320] = {0};
  for (unsigned j = 0; j < 280; ++j) post_init[j] = (uint8_t)(j * 31);
  uint64_t cell_init = UINT64_C(0x8877665544332211);
  memcpy(post_init + 280, &cell_init, 8);
  post_init[288] = 0x87;
  post_init[289] = 0x55;

  uint8_t post_expected[320];
  memcpy(post_expected, post_init, sizeof(post_init));

  uint64_t post_va = image_alloc_data(&img, post_init, sizeof(post_init), 16);
  img.post_dump_vaddr = post_va;
  img.post_dump_len = sizeof(post_init);

  /* 10a. Small memory intrinsics & vector XOR */
  {
    AirValue copy[] = {ARG(0), ARG(1),
                       {.op = AIR_MEMORY, .a = 0, .b = 1,
                        .aux = (AIR_MEM_COPY_SNAPSHOT << 8), .imm = 127}, IMM(1)};
    AirBlock b_copy[] = {RET(0, 4, 3)};
    AirFunction f = FN(copy, b_copy, 2);
    uint64_t fn = image_compile_fn(&img, &f, NULL, 0, "memcpy_small");
    memmove(post_expected + 3, post_expected, 127);
    image_add_call(&img, fn, 2, (uint64_t[]){post_va + 3, post_va}, 1, "memcpy_small");

    /* Fill guest bytes[200..222] with 202 before comparing against bytes[0..22]. */
    memset(img.data + (post_va - E2K_DATA_VADDR) + 200, 202, 23);
    memset(post_expected + 200, 202, 23);
    AirValue fill[] = {ARG(0), ARG(1),
                       {.op = AIR_MEMORY, .a = 0,
                        .aux = (AIR_MEM_FILL_BYTE << 8) | 202, .imm = 23},
                       {.op = AIR_MEMORY, .a = 0, .b = 1,
                        .aux = (AIR_MEM_COMPARE_DIFFERENT << 8), .imm = 23}};
    AirBlock b_fill[] = {RET(0, 4, 3)};
    AirFunction ff = FN(fill, b_fill, 2);
    uint64_t fn_fill = image_compile_fn(&img, &ff, NULL, 0, "memset+memcmp");
    memset(post_expected, 202, 23);
    image_add_call(&img, fn_fill, 2, (uint64_t[]){post_va, post_va + 200}, 0, "memcmp match");

    AirValue vec[] = {ARG(0), ARG(1), ARG(2),
                      {.op = AIR_V128_BIN_MEM, .type = AIR_U64, .a = 0, .b = 1, .c = 2, .aux = AIR_VEC_XOR}};
    AirBlock b_vec[] = {RET(0, 4, 3)};
    AirFunction fv = FN(vec, b_vec, 3);
    uint64_t fn_vec = image_compile_fn(&img, &fv, NULL, 0, "v128 xor");
    uint8_t src_copy[280];
    memcpy(src_copy, post_expected, 280);
    for (unsigned i = 0; i < 16; ++i) post_expected[5 + i] = src_copy[i] ^ src_copy[11 + i];
    image_add_call(&img, fn_vec, 3, (uint64_t[]){post_va + 5, post_va, post_va + 11},
                   post_va + 5, "v128 xor");
  }

  /* 10b. Atomics (RMW, CAS) & negative-offset BITOP */
  {
    uint64_t cell_va = post_va + 280;
    uint64_t cur = cell_init;
    AirValue rmw[] = {ARG(0), ARG(1), {.op = AIR_ATOMIC_RMW, .a = 0, .b = 1, .aux = 8}};
    AirBlock rb[] = {RET(0, 3, 2)};
    AirFunction fr = FN(rmw, rb, 2);
    uint64_t fn_rmw = image_compile_fn(&img, &fr, NULL, 0, "atomic rmw");
    image_add_call(&img, fn_rmw, 2, (uint64_t[]){cell_va, 9}, cur, "atomic rmw");
    cur += 9;

    AirValue cas[] = {ARG(0), ARG(1), ARG(2),
                      {.op = AIR_ATOMIC_CAS, .type = AIR_U64, .a = 0, .b = 1, .c = 2, .aux = 8}};
    AirBlock cb[] = {RET(0, 4, 3)};
    AirFunction fc = FN(cas, cb, 3);
    uint64_t fn_cas = image_compile_fn(&img, &fc, NULL, 0, "atomic cas");
    image_add_call(&img, fn_cas, 3, (uint64_t[]){cell_va, 99, 77}, cur, "atomic cas mismatch");
    image_add_call(&img, fn_cas, 3, (uint64_t[]){cell_va, cur, 44}, cur, "atomic cas match");
    cur = 44;
    memcpy(post_expected + 280, &cur, 8);

    AirValue bit[] = {ARG(0), ARG(1), {.op = AIR_BITOP, .a = 0, .b = 1, .aux = 5}};
    AirBlock bb[] = {RET(0, 3, 2)};
    AirFunction fb = FN(bit, bb, 2);
    uint64_t fn_bit = image_compile_fn(&img, &fb, NULL, 0, "atomic bitop");
    image_add_call(&img, fn_bit, 2, (uint64_t[]){post_va + 289, (uint64_t)-1}, 1, "bitop clear");
    image_add_call(&img, fn_bit, 2, (uint64_t[]){post_va + 289, (uint64_t)-1}, 0, "bitop cleared");
    post_expected[288] = 7;
  }

  /* 10c. Bounds check fast-path + slow-path returning guest reporter */
  {
    uint64_t report_va = post_va + 296;
    uint64_t refs[] = {report_va};
    AirValue handler[] = {
      ARG(0), ARG(1), {.op = AIR_DATA_ADDR}, {.op = AIR_DATA_ADDR, .imm = 8},
      {.op = AIR_DATA_ADDR, .imm = 16}, {.op = AIR_LOAD, .a = 4, .aux = 8}, IMM(1), BIN(ADD, 5, 6),
      {.op = AIR_STORE, .a = 2, .b = 0, .aux = 8}, {.op = AIR_STORE, .a = 3, .b = 1, .aux = 8},
      {.op = AIR_STORE, .a = 4, .b = 7, .aux = 8}, IMM(0xdead)
    };
    AirBlock hb[] = {RET(0, 12, 11)};
    AirFunction hf = FN(handler, hb, 2);
    uint64_t reporter = image_compile_fn(&img, &hf, refs, 1, "bounds reporter");

    int8_t shadow[] = {8, 5, -3, 0};
    uint64_t shadow_va = image_alloc_data(&img, shadow, sizeof(shadow), 8);
    const uint64_t base = UINT64_C(0x123450000000);
    AirValue v[] = {ARG(0), ARG(1), BIN(XOR, 0, 1), {.op = AIR_BOUNDS_CHECK, .a = 0, .aux = 4},
                    ARG(5), ARG(9), BIN(ADD, 2, 4), BIN(XOR, 6, 5)};
    AirBlock b[] = {RET(0, 8, 7)};
    AirFunction f = FN(v, b, 10);
    f.bc_base = base;
    f.bc_span = sizeof(shadow) * 8;
    f.bc_shadow = shadow_va;
    f.bc_fail_fn = reporter;
    uint64_t guarded = image_compile_fn(&img, &f, NULL, 0, "bounds guarded");

    /* Fast path: off=8 (shadow[1]=5 >= 0+4) -> no report */
    uint64_t ok_addr = base + 8;
    uint64_t args_ok[10] = {ok_addr, 0x7654321, 0, 0, 0, 371, 0, 0, 0, 149};
    image_add_call(&img, guarded, 10, args_ok, ((ok_addr ^ 0x7654321) + 371) ^ 149, "bounds fast");

    /* Slow path: off=10 (shadow[1]=5 < 2+4=6) -> reporter records bad_addr, width=4, count=1 */
    uint64_t bad_addr = base + 10;
    uint64_t args_bad[10] = {bad_addr, 0x7654321, 0, 0, 0, 371, 0, 0, 0, 149};
    image_add_call(&img, guarded, 10, args_bad, ((bad_addr ^ 0x7654321) + 371) ^ 149, "bounds slow");

    uint64_t rep_exp[3] = {bad_addr, 4, 1};
    memcpy(post_expected + 296, rep_exp, sizeof(rep_exp));
  }

  char elf_path[512];
  snprintf(elf_path, sizeof(elf_path), "%s/e2k_core_suite.elf", work_dir);
  finalize_and_write_elf(&img, elf_path);

  uint8_t post_actual[320];
  run_and_verify(qemu_bin, NULL, &img, elf_path, post_actual);
  if (memcmp(post_actual, post_expected, sizeof(post_expected)) != 0) {
    for (size_t k = 0; k < sizeof(post_expected); ++k) {
      if (post_actual[k] != post_expected[k]) {
        fprintf(stderr, "FAIL: post-memory mismatch at byte %zu: got=0x%02x expected=0x%02x\n",
                k, post_actual[k], post_expected[k]);
        break;
      }
    }
    exit(1);
  }
  printf("qemu-e2k core suite: %zu live guest executions + 320-byte memory state verified\n",
         img.ncalls);
  image_dispose(&img);
}

/* -------------------- Suite 2: Arithmetic & IEEE-754 F32/F64 Differential -------------------- */

static uint64_t bits64(double x) { uint64_t u; memcpy(&u, &x, 8); return u; }
static uint64_t bits32(float x) { uint32_t u; memcpy(&u, &x, 4); return u; }
static double f64_val(uint64_t u) { double x; memcpy(&x, &u, 8); return x; }
static float f32_val(uint64_t u) { uint32_t w = (uint32_t)u; float x; memcpy(&x, &w, 4); return x; }
static int is_fp_type(AirType t) { return t == AIR_F32 || t == AIR_F64; }

static int nan_bits(AirType t, uint64_t x) {
  if (t == AIR_F32) return (x & UINT32_C(0x7fffffff)) > UINT32_C(0x7f800000);
  return (x & INT64_MAX) > UINT64_C(0x7ff0000000000000);
}

static uint64_t extend_bits(uint64_t x, unsigned width, int sign) {
  if (!width || width == 64) return x;
  uint64_t bit = sign ? UINT64_C(1) << (width - 1) : 0;
  return ((x & ((UINT64_C(1) << width) - 1)) ^ bit) - bit;
}

static uint64_t mulhi_u64(uint64_t a, uint64_t b) {
  uint64_t lo = (uint64_t)(uint32_t)a * (uint32_t)b;
  uint64_t mid = (a >> 32) * (uint32_t)b + (lo >> 32);
  uint64_t mid2 = (uint32_t)a * (b >> 32) + (uint32_t)mid;
  return (a >> 32) * (b >> 32) + (mid >> 32) + (mid2 >> 32);
}

static uint64_t ref_integer(AirOp op, AirType from, int aux, uint64_t a, uint64_t b, uint64_t d) {
  unsigned shift = (unsigned)(b & 63u);
  a = extend_bits(a, air_int_width(from), 0);
  b = extend_bits(b, air_int_width(from), 0);
  int64_t x = (int64_t)extend_bits(a, air_int_width(from), 1);
  int64_t y = (int64_t)extend_bits(b, air_int_width(from), 1);
  switch (op) {
  case AIR_ZERO: return !a;
  case AIR_BNOT: return ~a;
  case AIR_NEG: return 0 - a;
  case AIR_SEXT:
  case AIR_ZEXT: return extend_bits(a, (unsigned)(8 * aux), op == AIR_SEXT);
  case AIR_ADD: return a + b;
  case AIR_SUB: return a - b;
  case AIR_MUL: return a * b;
  case AIR_UMULHI: return mulhi_u64(a, b);
  case AIR_UDIV: return a / b;
  case AIR_UMOD: return a % b;
  case AIR_SDIV: return (uint64_t)(x / y);
  case AIR_SMOD: return (uint64_t)(x % y);
  case AIR_AND: return a & b;
  case AIR_OR: return a | b;
  case AIR_XOR: return a ^ b;
  case AIR_SHL: return a << shift;
  case AIR_SHR: return a >> shift;
  case AIR_SAR: return x < 0 ? ~(~(uint64_t)x >> shift) : (uint64_t)x >> shift;
  case AIR_SELECT: return a ? b : d;
  case AIR_ICMP:
    switch (aux) {
    case AIR_CC_EQ: return a == b;
    case AIR_CC_NE: return a != b;
    case AIR_CC_SLT: return x < y;
    case AIR_CC_SLE: return x <= y;
    case AIR_CC_SGT: return x > y;
    case AIR_CC_SGE: return x >= y;
    case AIR_CC_ULT: return a < b;
    case AIR_CC_ULE: return a <= b;
    case AIR_CC_UGT: return a > b;
    case AIR_CC_UGE: return a >= b;
    }
    break;
  default: break;
  }
  CHECK(0);
  return 0;
}

static uint64_t ref_floating(AirOp op, AirType from, AirType to, int aux, uint64_t a, uint64_t b) {
  int single = from == AIR_F32;
  uint64_t sign = UINT64_C(1) << (single ? 31 : 63);
  if (op == AIR_BITCAST_F2I || op == AIR_BITCAST_I2F)
    return single || to == AIR_F32 ? (uint32_t)a : a;
  if (op == AIR_I2F)
    return to == AIR_F32 ? bits32((float)(int64_t)a) : bits64((double)(int64_t)a);
  if (op == AIR_U2F)
    return to == AIR_F32 ? bits32((float)a) : bits64((double)a);
  double x = single ? (double)f32_val(a) : f64_val(a);
  double y = single ? (double)f32_val(b) : f64_val(b);
  switch (op) {
  case AIR_FNEG: return a ^ sign;
  case AIR_FABS: return a & (sign - 1);
  case AIR_FADD: return single ? bits32(f32_val(a) + f32_val(b)) : bits64(x + y);
  case AIR_FSUB: return single ? bits32(f32_val(a) - f32_val(b)) : bits64(x - y);
  case AIR_FMUL: return single ? bits32(f32_val(a) * f32_val(b)) : bits64(x * y);
  case AIR_FDIV: return single ? bits32(f32_val(a) / f32_val(b)) : bits64(x / y);
  case AIR_FSQRT: return single ? bits32(sqrtf(f32_val(a))) : bits64(sqrt(x));
  case AIR_FCONVERT: return single ? bits64(x) : bits32((float)x);
  case AIR_F2I:
    if (nan_bits(from, a)) return 0;
    if (x >= 0x1p63) return (uint64_t)INT64_MAX;
    if (x <= -0x1p63) return (uint64_t)INT64_MIN;
    return (uint64_t)(int64_t)x;
  case AIR_F2U:
    if (nan_bits(from, a) || x <= 0) return 0;
    if (x >= 0x1p64) return UINT64_MAX;
    return (uint64_t)x;
  case AIR_FCMP:
    if (nan_bits(from, a) || nan_bits(from, b)) return aux == AIR_CC_NE;
    switch (aux) {
    case AIR_CC_EQ: return x == y;
    case AIR_CC_NE: return x != y;
    case AIR_CC_SLT: return x < y;
    case AIR_CC_SLE: return x <= y;
    case AIR_CC_SGT: return x > y;
    case AIR_CC_SGE: return x >= y;
    }
    break;
  default: break;
  }
  CHECK(0);
  return 0;
}

static void add_arith_case(ElfImage *img, AirOp op, AirType from, AirType to,
                           int aux, int select_fuse) {
  static const uint64_t int_vecs[] = {
    0, 1, 2, 7, 31, 63, 64, 0xffffffffu, 0x100000000ULL,
    0x7fffffffffffffffULL, 0x8000000000000000ULL, 0xffffffffffffffffULL,
    0x5a5a123456789abcULL
  };
  static const uint64_t f64_vecs[] = {
    0, 0x8000000000000000ULL, 0x3fe0000000000000ULL, 0x3ff0000000000000ULL,
    0xbff0000000000000ULL, 0x4008000000000000ULL, 0x43dfffffffffffffULL,
    0x7fefffffffffffffULL, 0x7ff0000000000000ULL, 0x7ff8123456789abcULL
  };
  static const uint64_t f32_vecs[] = {
    0, 0x80000000u, 0x3f000000u, 0x3f800000u, 0xbf800000u,
    0x40400000u, 0x5effffffu, 0x7f7fffffu, 0x7f800000u, 0x7fc12345u
  };
  const uint64_t on_true = UINT64_C(0x81234efab900aa11);
  const uint64_t on_false = UINT64_C(0x5e78261173ab30dd);

  uint8_t params[3] = {(uint8_t)is_fp_type(from), (uint8_t)is_fp_type(from), 0};
  AirValue v[7] = {
    {.op = AIR_ARG, .type = from, .imm = 0},
    {.op = AIR_ARG, .type = from, .imm = 1},
    {.op = AIR_ARG, .type = AIR_U64, .imm = 2},
    {.op = op, .type = to, .a = 0, .b = 1, .c = 2, .aux = aux}
  };
  if (select_fuse) {
    v[3] = (AirValue){.op = AIR_IMM, .type = AIR_U64, .imm = on_true};
    v[4] = (AirValue){.op = AIR_IMM, .type = AIR_U64, .imm = on_false};
    v[5] = (AirValue){.op = op, .type = AIR_BOOL, .a = 0, .b = 1, .aux = aux};
    v[6] = (AirValue){.op = AIR_SELECT, .type = AIR_U64, .a = 5, .b = 3, .c = 4};
  }
  unsigned n = select_fuse ? 7 : 4;
  AirBlock b = {.end = n, .result = n - 1, .exit = AIR_RET};
  AirFunction f = {.v = v, .nv = n, .block = &b, .nb = 1, .argc = 3,
                   .param_f64 = params, .ret_f64 = (uint8_t)is_fp_type(to)};
  uint64_t fn = image_compile_fn(img, &f, NULL, 0, "arith");

  const uint64_t *vecs = from == AIR_F32 ? f32_vecs : from == AIR_F64 ? f64_vecs : int_vecs;
  unsigned nv = from == AIR_F32 ? COUNT(f32_vecs) : from == AIR_F64 ? COUNT(f64_vecs) : COUNT(int_vecs);
  unsigned width = air_int_width(from);
  uint64_t z = UINT64_C(0x1122334455667788);

  /* Test diagonal + selected cross pairs to keep single ELF runtime < 50ms. */
  for (unsigned i = 0; i < nv; ++i) {
    unsigned js[3] = {i, (i + 1) % nv, (i + 5) % nv};
    for (unsigned k = 0; k < 3; ++k) {
      uint64_t x = vecs[i], y = vecs[js[k]];
      if (from == AIR_F32) { x = (uint32_t)x; y = (uint32_t)y; }
      if (width && width < 64) {
        x = extend_bits(x, width, air_int_signed(from));
        y = extend_bits(y, width, air_int_signed(from));
      }
      if ((op == AIR_UDIV || op == AIR_UMOD || op == AIR_SDIV || op == AIR_SMOD) && !y) continue;
      if ((op == AIR_SDIV || op == AIR_SMOD) && x == (uint64_t)INT64_MIN && y == UINT64_MAX) continue;
      uint64_t exp = (is_fp_type(from) || is_fp_type(to))
                       ? ref_floating(op, from, to, aux, x, y)
                       : ref_integer(op, from, aux, x, y, z);
      exp = extend_bits(exp, air_int_width(to), air_int_signed(to));
      if (select_fuse) exp = exp ? on_true : on_false;
      int any_nan = is_fp_type(to) && op != AIR_BITCAST_I2F && op != AIR_FNEG &&
                    op != AIR_FABS && nan_bits(to, exp);
      image_add_fp_call(img, fn, 3, (uint64_t[]){x, y, z}, exp, any_nan, to == AIR_F32, "arith");
    }
  }
}

static void run_arith_suite(const char *qemu_bin, const char *work_dir) {
  ElfImage img;
  image_init(&img, 3); /* elbrus-v3 */

  static const AirOp integer_ops[] = {
    AIR_ZERO, AIR_BNOT, AIR_NEG, AIR_ADD, AIR_SUB, AIR_MUL, AIR_UMULHI,
    AIR_SDIV, AIR_UDIV, AIR_SMOD, AIR_UMOD, AIR_AND, AIR_OR, AIR_XOR,
    AIR_SHL, AIR_SHR, AIR_SAR, AIR_SELECT
  };
  static const AirOp fp_ops[] = {
    AIR_FNEG, AIR_FABS, AIR_FADD, AIR_FSUB, AIR_FMUL, AIR_FDIV, AIR_FSQRT
  };
  static const AirType narrow[] = {AIR_I8, AIR_U8, AIR_I16, AIR_U16, AIR_I32, AIR_U32};

  for (unsigned i = 0; i < COUNT(integer_ops); ++i)
    add_arith_case(&img, integer_ops[i], AIR_U64, AIR_U64, 0, 0);
  for (unsigned n = 1; n <= 4; n *= 2) {
    add_arith_case(&img, AIR_SEXT, AIR_U64, AIR_I64, (int)n, 0);
    add_arith_case(&img, AIR_ZEXT, AIR_U64, AIR_U64, (int)n, 0);
  }
  for (int cc = AIR_CC_EQ; cc <= AIR_CC_UGE; ++cc) {
    add_arith_case(&img, AIR_ICMP, AIR_U64, AIR_BOOL, cc, 0);
    add_arith_case(&img, AIR_ICMP, AIR_U64, AIR_BOOL, cc, 1);
  }
  for (unsigned j = 0; j < COUNT(narrow); ++j) {
    AirType t = narrow[j];
    add_arith_case(&img, AIR_ADD, t, t, 0, 0);
    add_arith_case(&img, AIR_SUB, t, t, 0, 0);
    add_arith_case(&img, AIR_MUL, t, t, 0, 0);
    add_arith_case(&img, AIR_SAR, t, t, 0, 0);
    add_arith_case(&img, AIR_SDIV, t, t, 0, 0);
    add_arith_case(&img, AIR_UDIV, t, t, 0, 0);
    add_arith_case(&img, AIR_ICMP, t, AIR_BOOL, AIR_CC_SLT, 0);
    add_arith_case(&img, AIR_ICMP, t, AIR_BOOL, AIR_CC_ULT, 0);
  }
  for (unsigned i = 0; i < 2; ++i) {
    AirType t = i ? AIR_F32 : AIR_F64;
    for (unsigned j = 0; j < COUNT(fp_ops); ++j) add_arith_case(&img, fp_ops[j], t, t, 0, 0);
    for (int cc = AIR_CC_EQ; cc <= AIR_CC_SGE; ++cc) {
      add_arith_case(&img, AIR_FCMP, t, AIR_BOOL, cc, 0);
      add_arith_case(&img, AIR_FCMP, t, AIR_BOOL, cc, 1);
    }
    add_arith_case(&img, AIR_FCONVERT, t, i ? AIR_F64 : AIR_F32, 0, 0);
    add_arith_case(&img, AIR_F2I, t, AIR_I64, 0, 0);
    add_arith_case(&img, AIR_F2U, t, AIR_U64, 0, 0);
    add_arith_case(&img, AIR_I2F, AIR_I64, t, 0, 0);
    add_arith_case(&img, AIR_U2F, AIR_U64, t, 0, 0);
    add_arith_case(&img, AIR_BITCAST_I2F, AIR_U64, t, 0, 0);
    add_arith_case(&img, AIR_BITCAST_F2I, t, AIR_U64, 0, 0);
  }

  char elf_path[512];
  snprintf(elf_path, sizeof(elf_path), "%s/e2k_arith_suite.elf", work_dir);
  finalize_and_write_elf(&img, elf_path);
  run_and_verify(qemu_bin, NULL, &img, elf_path, NULL);
  printf("qemu-e2k arith differential suite: %zu live int/F32/F64/narrow vectors verified\n",
         img.ncalls);
  image_dispose(&img);
}

/* -------------------- Suite 3: Elbrus-v5 Opt-in Pipeline (HW Loop, V5 Pipes, IfConv, TCO) -------------------- */

static void run_v5_opt_suite(const char *qemu_bin, const char *work_dir) {
  ElfImage img;
  image_init(&img, 5); /* elbrus-v5 */

  const uint32_t all_v5_opts =
    AIR_E2K_OPT_ALLOC_RR | AIR_E2K_OPT_GREG_SPILL | AIR_E2K_OPT_V5_PIPES |
    AIR_E2K_OPT_SCHED_L1 | AIR_E2K_OPT_SCHED_L2 | AIR_E2K_OPT_IFCONV |
    AIR_E2K_OPT_IPD_POLICY | AIR_E2K_OPT_ADDR_FOLD | AIR_E2K_OPT_FP_OPT |
    AIR_E2K_OPT_CALLEE_SAVED | AIR_E2K_OPT_TCO | AIR_E2K_OPT_PLS_PRED |
    AIR_E2K_OPT_HW_LOOP | AIR_E2K_OPT_DAM | AIR_E2K_OPT_AAU;

  /* 1. Counted sum loop 0..N-1 with full v5 opts (triggers HW loop %lsr1 via AIR_CC_SLT) */
  {
    AirValue v[] = {
      IMM(0), {.op = AIR_VSET, .a = 0, .imm = 0},
      IMM(0), {.op = AIR_VSET, .a = 2, .imm = 1},
      ARG(0), {.op = AIR_VSET, .a = 4, .imm = 2},
      {.op = AIR_VGET, .imm = 1}, /* 6: i */
      {.op = AIR_VGET, .imm = 0}, /* 7: sum */
      BIN(ADD, 7, 6),             /* 8: sum + i */
      {.op = AIR_VSET, .a = 8, .imm = 0},
      IMM(1), BIN(ADD, 6, 10),    /* 11: i + 1 */
      {.op = AIR_VSET, .a = 11, .imm = 1},
      {.op = AIR_VGET, .imm = 2}, /* 13: bound */
      {.op = AIR_ICMP, .a = 11, .b = 13, .aux = AIR_CC_SLT},
      {.op = AIR_VGET, .imm = 0}
    };
    AirBlock b[] = {
      {.end = 6, .exit = AIR_NEXT},
      {.start = 6, .end = 15, .exit = AIR_JNZ, .result = 14, .target = 1},
      RET(15, 16, 15)
    };
    AirFunction f = FN(v, b, 1);
    f.vars = (AirVar[]){{.type = AIR_I64}, {.type = AIR_I64}, {.type = AIR_I64}};
    f.nvars = 3;
    f.e2k_opt_flags = all_v5_opts;
    uint64_t fn = image_compile_fn(&img, &f, NULL, 0, "v5 hw-loop sum");
    image_add_call(&img, fn, 1, (uint64_t[]){101}, 5050, "v5 hw-loop sum(0..100)");
    image_add_call(&img, fn, 1, (uint64_t[]){2}, 1, "v5 hw-loop sum(0..1)");
  }

  /* 2. Predicated if-conversion + compound PLS0 logic + F64 pow2 optimization */
  {
    AirValue v[] = {
      ARG(0), ARG(1),
      {.op = AIR_ICMP, .a = 0, .b = 1, .aux = AIR_CC_SGT},
      IMM(10), {.op = AIR_ICMP, .a = 0, .b = 3, .aux = AIR_CC_SLT},
      BIN(AND, 2, 4),
      IMM(111), IMM(222),
      {.op = AIR_SELECT, .a = 5, .b = 6, .c = 7}
    };
    AirBlock b[] = {RET(0, 9, 8)};
    AirFunction f = FN(v, b, 2);
    f.e2k_opt_flags = all_v5_opts;
    uint64_t fn = image_compile_fn(&img, &f, NULL, 0, "v5 pls+ifconv");
    image_add_call(&img, fn, 2, (uint64_t[]){7, 3}, 111, "v5 pls true");
    image_add_call(&img, fn, 2, (uint64_t[]){12, 3}, 222, "v5 pls false");
    image_add_call(&img, fn, 2, (uint64_t[]){3, 7}, 222, "v5 pls false 2");
  }

  /* 3. F64 V5 6-wide pipes + FDIV pow2 -> FMUL fold */
  {
    uint8_t params[2] = {1, 1};
    AirValue v[] = {
      {.op = AIR_ARG, .type = AIR_F64, .imm = 0},
      {.op = AIR_ARG, .type = AIR_F64, .imm = 1},
      {.op = AIR_IMM, .type = AIR_F64, .imm = bits64(4.0)},
      {.op = AIR_FADD, .type = AIR_F64, .a = 0, .b = 1},
      {.op = AIR_FDIV, .type = AIR_F64, .a = 3, .b = 2}
    };
    AirBlock b[] = {RET(0, 5, 4)};
    AirFunction f = {.v = v, .nv = 5, .block = b, .nb = 1, .argc = 2,
                     .param_f64 = params, .ret_f64 = 1,
                     .e2k_opt_flags = all_v5_opts};
    uint64_t fn = image_compile_fn(&img, &f, NULL, 0, "v5 fp opt");
    image_add_call(&img, fn, 2, (uint64_t[]){bits64(13.5), bits64(2.5)},
                   bits64((13.5 + 2.5) / 4.0), "v5 fp (13.5+2.5)/4");
  }

  /* 4. Jump-only TCO + callee-saved guest register bank */
  {
    AirValue leaf[] = {ARG(0), ARG(1), BIN(MUL, 0, 1), IMM(9), BIN(ADD, 2, 3)};
    AirBlock lb[] = {RET(0, 5, 4)};
    AirFunction lf = FN(leaf, lb, 2);
    lf.e2k_opt_flags = all_v5_opts;
    uint64_t leaf_va = image_compile_fn(&img, &lf, NULL, 0, "v5 tco callee");

    AirValue tail[] = {ARG(0), IMM(3), BIN(ADD, 0, 1), IMM(leaf_va),
                       {.op = AIR_CALL, .a = 3}};
    AirBlock tb[] = {RET(0, 5, 4)};
    AirFunction tf = FN(tail, tb, 1);
    tf.calls = (AirCall[]){{.nargs = 2}};
    tf.ncalls = 1;
    tf.call_args = (AirCallArg[]){{.val = 0}, {.val = 2}};
    tf.ncall_args = 2;
    tf.e2k_opt_flags = all_v5_opts;
    uint64_t tail_va = image_compile_fn(&img, &tf, NULL, 0, "v5 tco caller");
    image_add_call(&img, tail_va, 1, (uint64_t[]){5}, 5 * (5 + 3) + 9, "v5 tco");
  }

  /* 5. If-conversion over promoted %g26 frame-slot register with nvars==0 */
  {
    AirValue cv[] = {ARG(0), IMM(1), BIN(ADD, 0, 1)};
    AirBlock cb[] = {RET(0, 3, 2)};
    AirFunction cf = FN(cv, cb, 1);
    cf.e2k_opt_flags = all_v5_opts;
    uint64_t helper_va = image_compile_fn(&img, &cf, NULL, 0, "v5 ifconv helper");

    AirValue v[] = {
      ARG(0), IMM(helper_va), {.op = AIR_CALL, .a = 1},
      {.op = AIR_FRAME_ADDR, .imm = (uint64_t)-8}, {.op = AIR_STORE, .a = 3, .b = 2, .aux = 8},
      ARG(1), IMM(1), BIN(AND, 5, 6),
      IMM(0), {.op = AIR_FRAME_ADDR, .imm = (uint64_t)-8}, {.op = AIR_STORE, .a = 9, .b = 8, .aux = 8},
      ARG(1), IMM(2), BIN(AND, 11, 12),
      {.op = AIR_FRAME_ADDR, .imm = (uint64_t)-8}, {.op = AIR_LOAD, .a = 14, .aux = 8},
      IMM(100), BIN(ADD, 15, 16),
      {.op = AIR_FRAME_ADDR, .imm = (uint64_t)-8}, {.op = AIR_STORE, .a = 18, .b = 17, .aux = 8},
      {.op = AIR_FRAME_ADDR, .imm = (uint64_t)-8}, {.op = AIR_LOAD, .a = 20, .aux = 8},
      IMM(200), BIN(ADD, 21, 22),
      {.op = AIR_FRAME_ADDR, .imm = (uint64_t)-8}, {.op = AIR_STORE, .a = 24, .b = 23, .aux = 8},
      {.op = AIR_FRAME_ADDR, .imm = (uint64_t)-8}, {.op = AIR_LOAD, .a = 26, .aux = 8},
      IMM(helper_va), {.op = AIR_CALL, .a = 28, .aux = 1},
    };
    AirBlock b[] = {
      {.start = 0, .end = 8, .exit = AIR_JNZ, .result = 7, .target = 2},
      {.start = 8, .end = 11, .exit = AIR_NEXT},
      {.start = 11, .end = 14, .exit = AIR_JNZ, .result = 13, .target = 4},
      {.start = 14, .end = 20, .exit = AIR_JMP, .target = 5},
      {.start = 20, .end = 26, .exit = AIR_NEXT},
      {.start = 26, .end = 30, .exit = AIR_RET, .result = 29},
    };
    AirCall calls[] = {
      {.arg_start = 0, .nargs = 1},
      {.arg_start = 1, .nargs = 1},
    };
    AirCallArg cargs[] = {{.val = 0}, {.val = 27}};
    AirFunction f = FN(v, b, 2);
    f.frame_size = 16;
    f.calls = calls;
    f.ncalls = COUNT(calls);
    f.call_args = cargs;
    f.ncall_args = COUNT(cargs);
    f.e2k_opt_flags = all_v5_opts;
    uint64_t fn_va = image_compile_fn(&img, &f, NULL, 0, "v5 ifconv frame reg");
    image_add_call(&img, fn_va, 2, (uint64_t[]){40, 0}, 101, "v5 ifconv frame (40,0)");
    image_add_call(&img, fn_va, 2, (uint64_t[]){40, 1}, 142, "v5 ifconv frame (40,1)");
    image_add_call(&img, fn_va, 2, (uint64_t[]){40, 2}, 201, "v5 ifconv frame (40,2)");
    image_add_call(&img, fn_va, 2, (uint64_t[]){40, 3}, 242, "v5 ifconv frame (40,3)");
  }

  /* 6. E2K-v5 DAM speculative load hoisting (non-aliasing + exact & partial collision recovery) */
  {
    AirE2kStats st = {0};
    AirValue v[] = {
      ARG(0), ARG(1), ARG(2),
      {.op = AIR_STORE, .a = 0, .b = 2, .aux = 8},
      {.op = AIR_LOAD,  .a = 1, .aux = 8},
      IMM(1), BIN(ADD, 4, 5),
    };
    AirBlock b[] = {RET(0, COUNT(v), 6)};
    AirFunction f = FN(v, b, 3);
    f.e2k_opt_flags = all_v5_opts;
    f.e2k_stats = &st;
    uint64_t fn_va = image_compile_fn(&img, &f, NULL, 0, "v5 dam exact");
    CHECK(st.dam_spec_loads == 1);
    uint64_t init_cells[3] = {10, 41, 10};
    uint64_t cells_va = image_alloc_data(&img, init_cells, sizeof(init_cells), 8);
    image_add_call(&img, fn_va, 3, (uint64_t[]){cells_va, cells_va + 8, 99}, 42, "v5 dam noalias");
    image_add_call(&img, fn_va, 3, (uint64_t[]){cells_va + 16, cells_va + 16, 99}, 100, "v5 dam exact alias");
  }

  /* 7. E2K-v5 AAU/APB 2-stream counted %lsr1 dot-product loop */
  {
    AirE2kStats st = {0};
    AirVar vars[] = {
      {.type = AIR_I64}, {.type = AIR_I64}, {.type = AIR_I64},
      {.type = AIR_I64}, {.type = AIR_I64}
    };
    AirValue v[] = {
      IMM(0), {.op = AIR_VSET, .a = 0, .imm = 0},
      IMM(0), {.op = AIR_VSET, .a = 2, .imm = 1},
      ARG(0), {.op = AIR_VSET, .a = 4, .imm = 2},
      ARG(1), {.op = AIR_VSET, .a = 6, .imm = 3},
      ARG(2), {.op = AIR_VSET, .a = 8, .imm = 4},
      {.op = AIR_VGET, .imm = 1},
      {.op = AIR_VGET, .imm = 4},
      {.op = AIR_ICMP, .a = 10, .b = 11, .aux = AIR_CC_SGE},
      {.op = AIR_VGET, .imm = 1},
      IMM(3), BIN(SHL, 13, 14),
      {.op = AIR_VGET, .imm = 2}, BIN(ADD, 16, 15), {.op = AIR_LOAD, .a = 17, .aux = 8},
      {.op = AIR_VGET, .imm = 3}, BIN(ADD, 19, 15), {.op = AIR_LOAD, .a = 20, .aux = 8},
      BIN(MUL, 18, 21),
      {.op = AIR_VGET, .imm = 0}, BIN(ADD, 23, 22), {.op = AIR_VSET, .a = 24, .imm = 0},
      IMM(1), BIN(ADD, 13, 26), {.op = AIR_VSET, .a = 27, .imm = 1},
      {.op = AIR_VGET, .imm = 0},
    };
    AirBlock b[] = {
      {.start = 0,  .end = 10, .exit = AIR_NEXT},
      {.start = 10, .end = 13, .exit = AIR_JNZ, .result = 12, .target = 3},
      {.start = 13, .end = 29, .exit = AIR_JMP, .target = 1},
      RET(29, 30, 29),
    };
    AirFunction f = FN(v, b, 3);
    f.vars = vars;
    f.nvars = COUNT(vars);
    f.e2k_opt_flags = all_v5_opts;
    f.e2k_stats = &st;
    uint64_t fn_va = image_compile_fn(&img, &f, NULL, 0, "v5 aau dot");
    CHECK(st.aau_streams == 2);
    int64_t arr_a[64], arr_b[64], ref64 = 0;
    for (int i = 0; i < 64; ++i) {
      arr_a[i] = i + 3;
      arr_b[i] = 2 * i + 1;
      ref64 += arr_a[i] * arr_b[i];
    }
    uint64_t va_a = image_alloc_data(&img, arr_a, sizeof(arr_a), 16);
    uint64_t va_b = image_alloc_data(&img, arr_b, sizeof(arr_b), 16);
    image_add_call(&img, fn_va, 3, (uint64_t[]){va_a, va_b, 64}, (uint64_t)ref64, "v5 aau dot(64)");
    image_add_call(&img, fn_va, 3, (uint64_t[]){va_a, va_b, 1},  3, "v5 aau dot(1)");
    image_add_call(&img, fn_va, 3, (uint64_t[]){va_a, va_b, 0},  0, "v5 aau dot(0)");
  }

  /* 8. Inverted-polarity 2-target AIR_JNZ if-conversion over chained AIR_SELECT + NULL spec load */
  {
    AirVar vars[] = {{.type = AIR_I64}};
    AirValue v[] = {
      ARG(0),
      IMM(999), {.op = AIR_VSET, .a = 1, .imm = 0},
      IMM(0), {.op = AIR_ICMP, .a = 0, .b = 3, .aux = AIR_CC_NE},
      ARG(0), {.op = AIR_LOAD, .a = 5, .aux = 8},
      ARG(1), BIN(ADD, 6, 7),
      ARG(2), ARG(3),
      {.op = AIR_ICMP, .a = 8, .b = 9,  .aux = AIR_CC_SLT},
      {.op = AIR_ICMP, .a = 8, .b = 10, .aux = AIR_CC_SGT},
      {.op = AIR_SELECT, .type = AIR_I64, .a = 12, .b = 10, .c = 8},
      {.op = AIR_SELECT, .type = AIR_I64, .a = 11, .b = 9,  .c = 13},
      {.op = AIR_VSET, .a = 14, .imm = 0},
      {.op = AIR_VGET, .imm = 0},
    };
    AirBlock b[] = {
      {.start = 0,  .end = 5,  .exit = AIR_JNZ, .result = 4, .target = 1,
       .target_false = 2, .flags = AIR_BLOCK_EXPLICIT_FALSE},
      {.start = 5,  .end = 16, .exit = AIR_NEXT},
      RET(16, 17, 16),
    };
    AirFunction f = FN(v, b, 4);
    f.vars = vars;
    f.nvars = COUNT(vars);
    f.e2k_opt_flags = all_v5_opts;
    uint64_t fn_va = image_compile_fn(&img, &f, NULL, 0, "v5 ifconv select dual jnz");
    int64_t cell = 50;
    uint64_t cell_va = image_alloc_data(&img, &cell, sizeof(cell), 8);
    image_add_call(&img, fn_va, 4, (uint64_t[]){0, (uint64_t)-100, 10, 80}, 999, "v5 ifconv select NULL");
    image_add_call(&img, fn_va, 4, (uint64_t[]){cell_va, (uint64_t)-100, 10, 80}, 10, "v5 ifconv select lo");
    image_add_call(&img, fn_va, 4, (uint64_t[]){cell_va, 50, 10, 80}, 80, "v5 ifconv select hi");
    image_add_call(&img, fn_va, 4, (uint64_t[]){cell_va, 5, 10, 80}, 55, "v5 ifconv select mid");
  }

  /* 9. E2K-v5 AIR_WORD_BUILTIN (POPCNT/CTZ/BSR/ROR) + AIR_PREFETCH + 2c FMIND/FMAXD */
  {
    uint64_t pref_buf[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint64_t pref_va = image_alloc_data(&img, pref_buf, sizeof(pref_buf), 16);
    AirValue v[] = {
      ARG(0), ARG(1),
      {.op = AIR_PREFETCH, .type = AIR_U64, .a = 1},
      {.op = AIR_WORD_BUILTIN, .type = AIR_U64, .a = 0,
       .aux = air_word_builtin_mode(AIR_WORD_OP_POPCNT, 8, 0)},
      {.op = AIR_WORD_BUILTIN, .type = AIR_U64, .a = 0,
       .aux = air_word_builtin_mode(AIR_WORD_OP_CTZ, 8, 0)},
      {.op = AIR_WORD_BUILTIN, .type = AIR_U64, .a = 0,
       .aux = air_word_builtin_mode(AIR_WORD_OP_BSR, 8, 0)},
      {.op = AIR_WORD_BUILTIN, .type = AIR_U64, .a = 0,
       .aux = air_word_builtin_mode(AIR_WORD_OP_ROR, 8, 4)},
      BIN(ADD, 3, 4), BIN(ADD, 7, 5), BIN(XOR, 8, 6),
    };
    AirBlock b[] = {RET(0, COUNT(v), 9)};
    AirFunction f = FN(v, b, 2);
    f.e2k_opt_flags = all_v5_opts;
    uint64_t fn_va = image_compile_fn(&img, &f, NULL, 0, "v5 word builtin + prefetch");
    uint64_t x = UINT64_C(0x0000000000123400);
    uint64_t pop = (uint64_t)__builtin_popcountll(x);
    uint64_t ctz = (uint64_t)__builtin_ctzll(x);
    uint64_t bsr = 63u - (uint64_t)__builtin_clzll(x);
    uint64_t ror = (x >> 4) | (x << 60);
    image_add_call(&img, fn_va, 2, (uint64_t[]){x, pref_va}, (pop + ctz + bsr) ^ ror,
                   "v5 word_builtin + prefetch");
    /* Verify CTZ(0) == 64 (AIR_WORD_ZERO_WIDTH) */
    AirValue zv[] = {
      ARG(0),
      {.op = AIR_WORD_BUILTIN, .type = AIR_U64, .a = 0,
       .aux = air_word_builtin_mode(AIR_WORD_OP_CTZ, 8, 0)},
    };
    AirBlock zb[] = {RET(0, COUNT(zv), 1)};
    AirFunction zf = FN(zv, zb, 1);
    zf.e2k_opt_flags = all_v5_opts;
    uint64_t zfn_va = image_compile_fn(&img, &zf, NULL, 0, "v5 ctz zero");
    image_add_call(&img, zfn_va, 1, (uint64_t[]){0}, 64, "v5 ctz(0)==64");

    /* 2-cycle FMIND / FMAXD from AIR_FCMP + AIR_SELECT */
    AirValue fv[] = {
      {.op = AIR_ARG, .type = AIR_F64, .imm = 0},
      {.op = AIR_ARG, .type = AIR_F64, .imm = 1},
      {.op = AIR_FCMP, .type = AIR_U64, .a = 0, .b = 1, .aux = AIR_CC_SLT},
      {.op = AIR_SELECT, .type = AIR_F64, .a = 2, .b = 0, .c = 1},
      {.op = AIR_FCMP, .type = AIR_U64, .a = 0, .b = 1, .aux = AIR_CC_SGT},
      {.op = AIR_SELECT, .type = AIR_F64, .a = 4, .b = 0, .c = 1},
      {.op = AIR_FSUB, .type = AIR_F64, .a = 5, .b = 3},
    };
    AirBlock fb[] = {RET(0, COUNT(fv), 6)};
    AirFunction ff = FN(fv, fb, 2);
    ff.param_f64[0] = 1;
    ff.param_f64[1] = 1;
    ff.ret_f64 = 1;
    ff.e2k_opt_flags = all_v5_opts;
    uint64_t ffn_va = image_compile_fn(&img, &ff, NULL, 0, "v5 fmind/fmaxd");
    double da = 3.5, db = 11.25, want = 11.25 - 3.5;
    uint64_t ba_bits = 0, bb_bits = 0, bw_bits = 0;
    memcpy(&ba_bits, &da, 8);
    memcpy(&bb_bits, &db, 8);
    memcpy(&bw_bits, &want, 8);
    image_add_call(&img, ffn_va, 2, (uint64_t[]){ba_bits, bb_bits}, bw_bits, "v5 fmaxd-fmind(3.5,11.25)");
    image_add_call(&img, ffn_va, 2, (uint64_t[]){bb_bits, ba_bits}, bw_bits, "v5 fmaxd-fmind(11.25,3.5)");

    /* 10. AIR_BLIT_KEY8 32B/iter QPF SIMD + predicated tail (key=0xff).
     * Guest function: blit(dst, src, len) then return sum_{i=0..total-1} dst[i]*(i+1) + (ret == dst). */
    uint8_t bk_src[128], bk_dst_init[128];
    for (unsigned i = 0; i < 128; ++i) {
      bk_src[i] = (i % 5 == 0 || i == 15 || i == 31 || i == 32) ? 0xffu : (uint8_t)(0x10u + (i * 7u) % 200u);
      bk_dst_init[i] = (uint8_t)(0xa0u + (i * 3u) % 64u);
    }
    AirVar bk_vars[] = {{.type = AIR_U64}, {.type = AIR_U64}, {.type = AIR_U64}, {.type = AIR_U64}};
    AirValue bkv[] = {
      ARG(0), ARG(1), ARG(2), ARG(3), /* 0..3: dst, src, len, total */
      {.op = AIR_BLIT_KEY8, .type = AIR_U64, .a = 0, .b = 1, .c = 2, .imm = 0xffu}, /* 4 */
      {.op = AIR_ICMP, .type = AIR_U64, .a = 4, .b = 0, .aux = AIR_CC_EQ}, /* 5: ret == dst */
      IMM(0), /* 6 */
      {.op = AIR_VSET, .a = 6, .imm = 0}, /* 7: var0 = i = 0 */
      {.op = AIR_VSET, .a = 5, .imm = 1}, /* 8: var1 = acc = (ret == dst) */
      {.op = AIR_VSET, .a = 0, .imm = 2}, /* 9: var2 = dst */
      {.op = AIR_VSET, .a = 3, .imm = 3}, /* 10: var3 = total */
      /* block 1: loop i < total */
      {.op = AIR_VGET, .imm = 0}, /* 11 */
      {.op = AIR_VGET, .imm = 3}, /* 12 */
      {.op = AIR_ICMP, .type = AIR_U64, .a = 11, .b = 12, .aux = AIR_CC_ULT}, /* 13 */
      /* block 2: body */
      {.op = AIR_VGET, .imm = 0}, /* 14 */
      {.op = AIR_VGET, .imm = 2}, /* 15 */
      BIN(ADD, 15, 14), /* 16 */
      {.op = AIR_LOAD, .type = AIR_U64, .a = 16, .aux = 1}, /* 17 */
      IMM(1), /* 18 */
      BIN(ADD, 14, 18), /* 19 */
      BIN(MUL, 17, 19), /* 20 */
      {.op = AIR_VGET, .imm = 1}, /* 21 */
      BIN(ADD, 21, 20), /* 22 */
      {.op = AIR_VSET, .a = 22, .imm = 1}, /* 23 */
      {.op = AIR_VSET, .a = 19, .imm = 0}, /* 24 */
      /* block 3: ret var1 */
      {.op = AIR_VGET, .imm = 1}, /* 25 */
    };
    AirBlock bkb[] = {
      {.start = 0,  .end = 11, .exit = AIR_NEXT},
      {.start = 11, .end = 14, .exit = AIR_JNZ, .result = 13, .target = 2,
       .target_false = 3, .flags = AIR_BLOCK_EXPLICIT_FALSE},
      {.start = 14, .end = 25, .exit = AIR_JMP, .target = 1},
      RET(25, 26, 25),
    };
    AirFunction bkf = FN(bkv, bkb, 4);
    bkf.vars = bk_vars;
    bkf.nvars = COUNT(bk_vars);
    bkf.e2k_opt_flags = all_v5_opts;
    uint64_t bk_fn_va = image_compile_fn(&img, &bkf, NULL, 0, "v5 blit_key8");
    static const unsigned bk_lens[] = {0, 7, 16, 32, 37, 100};
    static const unsigned bk_offs[] = {0, 3, 5, 1, 7, 3};
    for (unsigned tc = 0; tc < COUNT(bk_lens); ++tc) {
      unsigned len = bk_lens[tc], doff = bk_offs[tc], soff = (tc & 1) ? 5u : 2u;
      uint64_t src_va = image_alloc_data(&img, bk_src, 128, 16);
      uint64_t dst_va = image_alloc_data(&img, bk_dst_init, 128, 16);
      uint8_t ref[128];
      memcpy(ref, bk_dst_init, 128);
      for (unsigned j = 0; j < len; ++j)
        if (bk_src[soff + j] != 0xffu) ref[doff + j] = bk_src[soff + j];
      uint64_t acc = 1;
      for (unsigned j = 0; j < 112; ++j) acc += (uint64_t)ref[doff + j] * (uint64_t)(j + 1);
      image_add_call(&img, bk_fn_va, 4,
                     (uint64_t[]){dst_va + doff, src_va + soff, len, 112},
                     acc, "v5 blit_key8");
    }
    /* Forward overlap test: dst == src + 5, len == 64 (must match sequential byte order). */
    {
      uint8_t ovl[128];
      memcpy(ovl, bk_src, 128);
      uint64_t ovl_va = image_alloc_data(&img, ovl, 128, 16);
      for (unsigned j = 0; j < 64; ++j)
        if (ovl[j] != 0xffu) ovl[5 + j] = ovl[j];
      uint64_t acc = 1;
      for (unsigned j = 0; j < 80; ++j) acc += (uint64_t)ovl[5 + j] * (uint64_t)(j + 1);
      image_add_call(&img, bk_fn_va, 4,
                     (uint64_t[]){ovl_va + 5, ovl_va, 64, 80},
                     acc, "v5 blit_key8 forward-overlap");
    }

    /* 11. Wave 10B-2: Dense O(1) PIC switch trampoline table + small 4-way parallel switch +
     * GETFD/GETFZD bitfield extract & shifted masks + 3/4-way PLS0..PLS2 trees. */
    {
      /* Dense switch: keys 10..18 with a hole at 14 -> default(999) */
      AirSwitchCase swc[] = {
        {.key = 10, .span = 0, .block = 1},
        {.key = 11, .span = 0, .block = 2},
        {.key = 12, .span = 0, .block = 3},
        {.key = 13, .span = 0, .block = 4},
        {.key = 15, .span = 1, .block = 5}, /* 15..16 */
        {.key = 17, .span = 0, .block = 6},
        {.key = 18, .span = 0, .block = 7},
      };
      AirSwitch sw = {.start = 0, .count = COUNT(swc), .default_block = 8};
      AirValue swv[] = {
        ARG(0),
        IMM(100), IMM(111), IMM(122), IMM(133), IMM(155), IMM(177), IMM(188), IMM(999),
      };
      AirBlock swb[] = {
        {.start = 0, .end = 1, .result = 0, .exit = AIR_SWITCH, .target = 0},
        RET(1, 2, 1), RET(2, 3, 2), RET(3, 4, 3), RET(4, 5, 4),
        RET(5, 6, 5), RET(6, 7, 6), RET(7, 8, 7), RET(8, 9, 8),
      };
      AirFunction swf = FN(swv, swb, 1);
      swf.switches = &sw; swf.nswitches = 1;
      swf.switch_cases = swc; swf.nswitch_cases = COUNT(swc);
      swf.e2k_opt_flags = all_v5_opts;
      uint64_t sw_va = image_compile_fn(&img, &swf, NULL, 0, "v5 dense switch");
      static const uint64_t sw_in[]  = {9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, (uint64_t)-5};
      static const uint64_t sw_exp[] = {999, 100, 111, 122, 133, 999, 155, 155, 177, 188, 999, 999};
      for (unsigned i = 0; i < COUNT(sw_in); ++i)
        image_add_call(&img, sw_va, 1, (uint64_t[]){sw_in[i]}, sw_exp[i], "v5 dense switch");

      /* GETFD ((x >> 13) & 0x3ff) + GETFZD ((x & 0xff) << 3) + shifted mask (x & 0x3fc0) */
      AirValue gfv[] = {
        ARG(0),
        IMM(13), BIN(SHR, 0, 1), IMM(0x3ff), BIN(AND, 2, 3),          /* 4: GETFD */
        IMM(0xff), BIN(AND, 0, 5), IMM(3), BIN(SHL, 6, 7),            /* 8: GETFZD shl */
        IMM(0x3fc0), BIN(AND, 0, 9),                                  /* 10: GETFZD mask */
        BIN(ADD, 4, 8), BIN(XOR, 11, 10),
      };
      AirBlock gfb[] = {RET(0, COUNT(gfv), 12)};
      AirFunction gff = FN(gfv, gfb, 1);
      gff.e2k_opt_flags = all_v5_opts;
      uint64_t gf_va = image_compile_fn(&img, &gff, NULL, 0, "v5 getfd/getfzd");
      uint64_t gx = UINT64_C(0x123456789abcdef5);
      uint64_t gwant = (((gx >> 13) & 0x3ffu) + ((gx & 0xffu) << 3)) ^ (gx & 0x3fc0u);
      image_add_call(&img, gf_va, 1, (uint64_t[]){gx}, gwant, "v5 getfd/getfzd");

      /* 4-way PLS0..PLS2 tree: (a<10 && b<20) && (c<30 && d<40) */
      AirValue pv[] = {
        ARG(0), ARG(1), ARG(2), ARG(3),
        IMM(10), IMM(20), IMM(30), IMM(40),
        {.op = AIR_ICMP, .type = AIR_U64, .a = 0, .b = 4, .aux = AIR_CC_ULT}, /* 8 */
        {.op = AIR_ICMP, .type = AIR_U64, .a = 1, .b = 5, .aux = AIR_CC_ULT}, /* 9 */
        {.op = AIR_ICMP, .type = AIR_U64, .a = 2, .b = 6, .aux = AIR_CC_ULT}, /* 10 */
        {.op = AIR_ICMP, .type = AIR_U64, .a = 3, .b = 7, .aux = AIR_CC_ULT}, /* 11 */
        BIN(AND, 8, 9),   /* 12 */
        BIN(AND, 10, 11), /* 13 */
        BIN(AND, 12, 13), /* 14: PLS0+PLS1+PLS2 4-way landp4! */
      };
      AirBlock pb[] = {RET(0, COUNT(pv), 14)};
      AirFunction pf = FN(pv, pb, 4);
      pf.e2k_opt_flags = all_v5_opts;
      uint64_t p_va = image_compile_fn(&img, &pf, NULL, 0, "v5 pls0..2 tree");
      image_add_call(&img, p_va, 4, (uint64_t[]){5, 10, 15, 20}, 1, "v5 pls4 all-true");
      image_add_call(&img, p_va, 4, (uint64_t[]){5, 10, 15, 40}, 0, "v5 pls4 d-false");
      image_add_call(&img, p_va, 4, (uint64_t[]){10, 10, 15, 20}, 0, "v5 pls4 a-false");
      image_add_call(&img, p_va, 4, (uint64_t[]){5, 20, 30, 20}, 0, "v5 pls4 bc-false");
    }
  }

  char elf_path[512];
  snprintf(elf_path, sizeof(elf_path), "%s/e2k_v5_opt_suite.elf", work_dir);
  finalize_and_write_elf(&img, elf_path);
  run_and_verify(qemu_bin, "elbrus-v5", &img, elf_path, NULL);
  printf("qemu-e2k elbrus-v5 opt-in suite: %zu live guest executions verified\n",
         img.ncalls);
  image_dispose(&img);
}

int main(int argc, char **argv) {
  if (argc != 3) {
    fprintf(stderr, "Usage: %s <qemu-e2k-bin> <work-dir>\n", argv[0]);
    return 2;
  }
  const char *qemu_bin = argv[1];
  const char *work_dir = argv[2];

  run_core_suite(qemu_bin, work_dir);
  run_arith_suite(qemu_bin, work_dir);
  run_v5_opt_suite(qemu_bin, work_dir);

  puts("ALL QEMU-E2K LIVE AIR EXECUTION SUITES PASSED");
  return 0;
}
