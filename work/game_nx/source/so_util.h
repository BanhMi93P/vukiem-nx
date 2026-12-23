/* so_util.h -- utils to load and hook ARM64 .so modules */
#ifndef __SO_UTIL_H__
#define __SO_UTIL_H__

#include <stdint.h>
#include <stddef.h>
#include <elf.h>

#define ALIGN_MEM(x, align) (((x) + ((align) - 1)) & ~((align) - 1))
#define SO_MAX_SEGMENTS 8

typedef struct {
  const char *symbol;
  uintptr_t func;
} DynLibFunction;

typedef struct so_module {
  struct so_module *next;
  char name[128];

  void *load_base, *load_virtbase;
  size_t load_size;
  void *load_memrv;

  Elf64_Phdr phdr[SO_MAX_SEGMENTS * 2];
  int phnum;

  void *so_base;
  size_t so_size;

  Elf64_Ehdr *elf_hdr;
  Elf64_Phdr *prog_hdr;
  Elf64_Shdr *sec_hdr;
  Elf64_Sym *syms;
  int num_syms;
  char *shstrtab;
  char *dynstrtab;

  uintptr_t init_array_off;
  int init_array_count;
  int init_done;

  size_t svc_tramp_off;
  int svc_patched_count;
} so_module;

void hook_arm64(uintptr_t addr, uintptr_t dst);
void *hook_arm64_trampoline(uintptr_t addr, uintptr_t dst);

void so_flush_caches(so_module *mod);
void so_free_temp(so_module *mod);
int so_load(so_module *mod, const char *filename, void *base, size_t max_size);
int so_relocate(so_module *mod);
int so_resolve(so_module *mod, DynLibFunction *funcs, int num_funcs, int taint_missing_imports);
int so_last_missing_count(void);
void so_execute_init_array(so_module *mod);
uintptr_t so_find_addr(so_module *mod, const char *symbol);
uintptr_t so_find_addr_rx(so_module *mod, const char *symbol);
uintptr_t so_try_find_addr_rx(so_module *mod, const char *symbol);
DynLibFunction *so_find_import(DynLibFunction *funcs, int num_funcs, const char *name);
void *so_resolve_external(const char *name);
so_module *so_find_module(const char *name_or_basename);
int so_is_module(void *ptr);
so_module *so_find_module_by_addr(const void *addr);
int so_dump_maps(char *buf, size_t cap);
void so_finalize(so_module *mod);
int so_unload(so_module *mod);
int so_dl_iterate_phdr(int (*callback)(void *info, size_t size, void *data), void *data);
int so_patch_code(void *dst, const void *src, size_t len);
int so_count_exports(so_module *mod);

#endif
