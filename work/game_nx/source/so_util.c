/* so_util.c -- ARM64 ELF64 loader for Nintendo Switch (adapted from sd2-nx / 9dragons_nx, MIT) */
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <elf.h>

#include "config.h"
#include "so_util.h"
#include "util.h"
#include "error.h"
#include "debug_log.h"

#ifndef DT_RELR
#define DT_RELR    36
#define DT_RELRSZ  35
#define DT_RELRENT 37
#endif
#define DT_ANDROID_RELR    0x6fffe000
#define DT_ANDROID_RELRSZ  0x6fffe001
#define DT_ANDROID_RELRENT 0x6fffe003

static so_module *so_list = NULL;
static int g_last_missing = 0;
volatile int g_vk_unstuck_req = 0;

void hook_arm64(uintptr_t addr, uintptr_t dst) {
  if (!addr) return;
  uint32_t stub[4];
  stub[0] = 0x58000051u; /* LDR X17, #0x8 */
  stub[1] = 0xd61f0220u; /* BR  X17 */
  *(uint64_t *)(stub + 2) = dst;
  so_patch_code((void *)addr, stub, sizeof stub);
}

#define TRAMP_PAGE_SIZE 0x1000u
#define TRAMP_SLOT_SIZE 32u
#define TRAMP_MAX_SLOTS (TRAMP_PAGE_SIZE / TRAMP_SLOT_SIZE)

static uint8_t *g_tramp_rx   = NULL;
static size_t   g_tramp_used = 0;

static int is_arm64_pc_relative(uint32_t w) {
  if ((w & 0x1F000000u) == 0x10000000u) return 1;
  if ((w & 0x7C000000u) == 0x14000000u) return 1;
  if ((w & 0xFF000010u) == 0x54000000u) return 1;
  if ((w & 0x7E000000u) == 0x34000000u) return 1;
  if ((w & 0x7E000000u) == 0x36000000u) return 1;
  if ((w & 0x3B000000u) == 0x18000000u) return 1;
  return 0;
}

void *hook_arm64_trampoline(uintptr_t addr, uintptr_t dst) {
  if (!addr || !dst) return NULL;
  const uint32_t *orig = (const uint32_t *)addr;
  for (int i = 0; i < 4; i++) {
    if (is_arm64_pc_relative(orig[i])) {
      LOGW("hook", "trampoline rejected pc-rel insn @ %p[%d] (0x%08x)", (void *)addr, i, orig[i]);
      return NULL;
    }
  }

  if (!g_tramp_rx) {
    void *backing = memalign(TRAMP_PAGE_SIZE, TRAMP_PAGE_SIZE);
    if (!backing) return NULL;
    memset(backing, 0, TRAMP_PAGE_SIZE);
    virtmemLock();
    void *virt = virtmemFindCodeMemory(TRAMP_PAGE_SIZE, TRAMP_PAGE_SIZE);
    VirtmemReservation *rv = virt ? virtmemAddReservation(virt, TRAMP_PAGE_SIZE) : NULL;
    virtmemUnlock();
    if (!virt || !rv) { free(backing); return NULL; }

    Result rc = svcMapProcessCodeMemory(envGetOwnProcessHandle(), (u64)virt, (u64)backing, TRAMP_PAGE_SIZE);
    if (R_FAILED(rc)) {
      virtmemLock(); virtmemRemoveReservation(rv); virtmemUnlock();
      free(backing);
      return NULL;
    }
    rc = svcSetProcessMemoryPermission(envGetOwnProcessHandle(), (u64)virt, TRAMP_PAGE_SIZE, Perm_Rx);
    if (R_FAILED(rc)) return NULL;
    g_tramp_rx = (uint8_t *)virt;
  }

  if (g_tramp_used >= TRAMP_MAX_SLOTS) return NULL;
  uint8_t *slot = g_tramp_rx + g_tramp_used * TRAMP_SLOT_SIZE;
  g_tramp_used++;

  uint32_t tramp[8];
  tramp[0] = orig[0]; tramp[1] = orig[1]; tramp[2] = orig[2]; tramp[3] = orig[3];
  tramp[4] = 0x58000051u;
  tramp[5] = 0xd61f0220u;
  *(uint64_t *)(tramp + 6) = (uint64_t)(addr + 16);

  if (so_patch_code(slot, tramp, sizeof(tramp)) != 0) return NULL;
  hook_arm64(addr, dst);
  return (void *)slot;
}

void so_flush_caches(so_module *mod) {
  armDCacheFlush(mod->load_virtbase, mod->load_size);
  armICacheInvalidate(mod->load_virtbase, mod->load_size);
}

#ifndef SHT_INIT_ARRAY
#define SHT_INIT_ARRAY 14
#endif

void so_free_temp(so_module *mod) {
  free(mod->so_base);
  mod->so_base = NULL;
  mod->elf_hdr = NULL;
  mod->prog_hdr = NULL;
  mod->sec_hdr = NULL;
  mod->shstrtab = NULL;
}

void so_finalize(so_module *mod) {
  Result rc = svcMapProcessCodeMemory(envGetOwnProcessHandle(),
                                      (u64)mod->load_virtbase,
                                      (u64)mod->load_base,
                                      mod->load_size);
  if (R_FAILED(rc)) fatal_error("svcMapProcessCodeMemory(%s) failed: %08x", mod->name, rc);

  const size_t num_pages = mod->load_size / 0x1000;
  uint8_t *is_x_page = calloc(num_pages, 1);
  if (!is_x_page) fatal_error("Out of memory in so_finalize");

  for (int i = 0; i < mod->phnum; i++) {
    const Elf64_Phdr *p = &mod->phdr[i];
    if (p->p_type != PT_LOAD || (p->p_flags & PF_X) != PF_X) continue;
    const size_t first = p->p_vaddr / 0x1000;
    const size_t last  = (ALIGN_MEM(p->p_vaddr + p->p_memsz, 0x1000) / 0x1000) - 1;
    for (size_t pg = first; pg <= last && pg < num_pages; pg++)
      is_x_page[pg] = 1;
  }
  if (mod->svc_tramp_off && mod->svc_tramp_off + 0x2000 <= mod->load_size) {
    size_t tpg = mod->svc_tramp_off / 0x1000;
    if (tpg < num_pages) is_x_page[tpg] = 1;
    if (tpg + 1 < num_pages) is_x_page[tpg + 1] = 1;
  }

  for (int want_x = 1; want_x >= 0; want_x--) {
    size_t pg = 0;
    while (pg < num_pages) {
      if (is_x_page[pg] != want_x) { pg++; continue; }
      size_t run_end = pg;
      while (run_end < num_pages && is_x_page[run_end] == want_x) run_end++;
      const u64 addr = (u64)mod->load_virtbase + pg * 0x1000;
      const u64 size = (run_end - pg) * 0x1000;
      rc = svcSetProcessMemoryPermission(envGetOwnProcessHandle(), addr, size, want_x ? Perm_Rx : Perm_Rw);
      if (R_FAILED(rc)) fatal_error("svcSetProcessMemoryPermission(%s %s %p) failed: %08x",
                                    mod->name, want_x ? "RX" : "RW", (void *)addr, rc);
      pg = run_end;
    }
  }
  free(is_x_page);

  const uintptr_t delta = (uintptr_t)mod->load_virtbase - (uintptr_t)mod->load_base;
  if (mod->syms)      mod->syms      = (Elf64_Sym *)((uintptr_t)mod->syms + delta);
  if (mod->dynstrtab) mod->dynstrtab = (char *)((uintptr_t)mod->dynstrtab + delta);
}

extern void vk_linux_svc_bridge(void);

static uint32_t encode_arm64_b(size_t from_off, size_t to_off, int is_bl) {
  int64_t diff = (int64_t)to_off - (int64_t)from_off;
  uint32_t imm26 = (uint32_t)((diff >> 2) & 0x03FFFFFF);
  return (is_bl ? 0x94000000u : 0x14000000u) | imm26;
}

static void so_patch_linux_svc(so_module *mod) {
  if (!mod || !mod->load_base || !mod->svc_tramp_off || mod->svc_tramp_off + 0x2000 > mod->load_size)
    return;

  uint8_t *base = (uint8_t *)mod->load_base;
  uint32_t *hdr = (uint32_t *)(base + mod->svc_tramp_off);
  hdr[0] = 0xa9bf47f0u; /* stp x16, x17, [sp, #-16]! */
  hdr[1] = 0x58000071u; /* ldr x17, #12 */
  hdr[2] = 0xd61f0220u; /* br  x17 */
  hdr[3] = 0xd503201fu; /* nop */
  *(uint64_t *)(hdr + 4) = (uint64_t)(uintptr_t)&vk_linux_svc_bridge;

  int count = 0;
  const int max_stubs = (0x2000 - 0x20) / 16;
  for (int i = 0; i < mod->elf_hdr->e_shnum; i++) {
    const Elf64_Shdr *sh = &mod->sec_hdr[i];
    if ((sh->sh_flags & SHF_EXECINSTR) == 0 || sh->sh_size < 4) continue;
    size_t start = (size_t)sh->sh_addr;
    size_t end   = start + (size_t)sh->sh_size;
    if (end > mod->svc_tramp_off) end = mod->svc_tramp_off;
    for (size_t off = ALIGN_MEM(start, 4); off + 4 <= end; off += 4) {
      uint32_t *insn = (uint32_t *)(base + off);
      if (*insn != 0xd4000001u) continue; /* svc #0 */
      if (count >= max_stubs) {
        LOGW("loader", "SVC trampoline table full (%d) in %s", max_stubs, mod->name);
        break;
      }
      size_t stub_off = mod->svc_tramp_off + 0x20 + (size_t)count * 16;
      uint32_t *stub = (uint32_t *)(base + stub_off);
      stub[0] = 0xa9bf7bfdu; /* stp x29, x30, [sp, #-16]! */
      stub[1] = encode_arm64_b(stub_off + 4, mod->svc_tramp_off, 1);
      stub[2] = 0xa8c17bfdu; /* ldp x29, x30, [sp], #16 */
      stub[3] = encode_arm64_b(stub_off + 12, off + 4, 0);
      *insn   = encode_arm64_b(off, stub_off, 0);
      count++;
    }
  }
  mod->svc_patched_count = count;
  LOGI("loader", "Patched %d Linux svc #0 sites in %s", count, mod->name);
}

static uintptr_t g_fmodm_virtbase = 0;

/* Lua 4.0 post-creatnpc spawner, rebind & rename:
 * - Spawns missing quest/shop NPCs across the 7 starter villages & 7 major cities.
 * - Rebinds village/city static shop & Vo Su scripts to Ba Lang Huyen (map 53) scripts
 *   so starter quest steps (e.g. Tho Ren) work in every village.
 * - Renames untranslated GBK NPCs to Vietnamese UTF-8 on all maps (incl. map 53). */
static const char vk_extra_npc_lua[] =
  "function _vk_sp(idx, tpl, lv, cx, cy, name, scr)\n"
  "  DelNpcWithName(idx, name, 0)\n"
  "  local id = AddNpc(tpl, lv, idx, cx * 32, cy * 32, 1, name)\n"
  "  if id and id > 0 then\n"
  "    SetNpcScript(id, scr)\n"
  "    SetNpcLifeRep(id, 200000)\n"
  "    return 1\n"
  "  end\n"
  "  return 0\n"
  "end\n"
  "function main()\n"
  "  Say(\"H\341\273\227 Tr\341\273\243 T\303\242n Th\341\273\247: Ch\303\240o m\341\273\253ng \304\221\341\272\241i hi\341\273\207p! Ta c\303\263 th\341\273\203 gi\303\272p g\303\254?\", 7, \"G\341\273\243i \303\275 nhi\341\273\207m v\341\273\245 theo c\341\272\245p/_vk_ht_quest\", \"H\341\273\223i ph\341\273\245c Sinh/N\341\273\231i L\341\273\261c (mi\341\273\205n ph\303\255)/_vk_ht_heal\", \"Mua Th\341\272\247n H\303\240nh Ph\303\271 (50 v\341\272\241n l\306\260\341\273\243ng)/_vk_ht_sxf\", \"\304\220\341\273\223ng H\303\240nh / Bot (800 Xu)/_vk_ht_bot\", \"G\341\273\241 k\341\272\271t (V\341\273\201 \304\221i\341\273\203m an to\303\240n)/_vk_ht_unstuck\", \"H\306\260\341\273\233ng d\341\272\253n Th\341\272\247n H\303\240nh Ph\303\271/_vk_ht_guide\", \"\304\220\303\263ng/_vk_ht_no\")\n"
  "end\n"
  "function _vk_ht_unstuck()\n"
  "  local m, cx, cy = GetWorldPos()\n"
  "  local safe = {\n"
  "    [20]={3551,6216}, [53]={1612,3167}, [99]={1638,3186}, [100]={1634,3197},\n"
  "    [101]={1683,3133}, [121]={1933,4512}, [153]={1664,3225}, [174]={1616,3190},\n"
  "    [1]={1592,3170}, [11]={3156,5076}, [37]={1723,3079}, [78]={1562,3218},\n"
  "    [80]={1757,3005}, [162]={1576,3132}, [176]={1574,2933}\n"
  "  }\n"
  "  local p = m and safe[m] or nil\n"
  "  if p then SetPos(p[1], p[2]); Msg2Player(\"\304\220\303\243 \304\221\306\260a v\341\273\201 \304\221i\341\273\203m an to\303\240n!\") else NewWorld(53, 1612, 3167); Msg2Player(\"\304\220\303\243 v\341\273\201 Ba L\304\203ng Huy\341\273\207n!\") end\n"
  "end\n"
  "function _vk_ht_quest()\n"
  "  local lv = GetLevel() or 1\n"
  "  local fac = GetFaction() or \"\"\n"
  "  local nofac = (fac == \"\" or fac == \"0\")\n"
  "  if lv < 10 then\n"
  "    Talk(1, \"\", \"[C\341\272\245p \" .. lv .. \"] Chu\341\273\227i Nhi\341\273\207m v\341\273\245 T\303\242n Th\341\273\247: g\341\272\267p Bao Th\341\272\255p B\303\241t -> \304\220\341\272\241i Th\341\272\241ch \304\220\341\272\247u -> Th\341\273\243 R\303\250n -> Ti\341\273\207m Thu\341\273\221c -> Long Ng\305\251 -> V\303\265 S\306\260. Sau \304\221\303\263 \304\221\303\241nh qu\303\241i ngo\303\240i th\303\264n l\303\252n C\341\272\245p 10.\")\n"
  "  elseif lv < 20 then\n"
  "    if nofac then\n"
  "      Talk(1, \"\", \"[C\341\272\245p \" .. lv .. \" - Ch\306\260a v\303\240o ph\303\241i] 1) G\341\272\267p NPC M\303\264n Ph\303\241i Ti\341\272\277p D\341\272\253n ngay trong th\303\264n \304\221\341\273\203 gia nh\341\272\255p 1 trong 10 ph\303\241i v\303\240 nh\341\272\255n skill 1x-5x. 2) G\341\272\267p D\303\243 T\341\272\251u (th\303\264n/th\303\240nh) nh\341\272\255n chu\341\273\227i nhi\341\273\207m v\341\273\245 D\303\243 T\341\272\251u. 3) Train qu\303\241i quanh th\303\264n ho\341\272\267c S\306\241n \304\220\341\273\231ng l\303\252n C\341\272\245p 20.\")\n"
  "    else\n"
  "      Talk(1, \"\", \"[C\341\272\245p \" .. lv .. \" - Ph\303\241i \" .. fac .. \"] 1) L\303\240m Nhi\341\273\207m v\341\273\245 M\303\264n Ph\303\241i c\341\272\245p 10 (v\341\273\201 b\341\272\243n m\303\264n ho\341\272\267c g\341\272\267p Ch\306\260\341\273\237ng M\303\264n). 2) Nh\341\272\255n chu\341\273\227i D\303\243 T\341\272\251u \341\273\237 th\303\264n/th\303\240nh \304\221\341\273\203 ki\341\272\277m \304\221\341\273\223 xanh, ti\341\273\201n v\303\240 EXP. 3) Train qu\303\241i l\303\252n C\341\272\245p 20 (c\303\263 th\341\273\203 chi\303\252u m\341\273\231 \304\220\341\273\223ng H\303\240nh khi \304\221\341\273\247 800 Xu).\")\n"
  "    end\n"
  "  elseif lv < 30 then\n"
  "    Talk(1, \"\", \"[C\341\272\245p \" .. lv .. \"] 1) Nhi\341\273\207m v\341\273\245 M\303\264n Ph\303\241i c\341\272\245p 20. 2) Chu\341\273\227i D\303\243 T\341\272\251u. 3) Train b\303\243i qu\303\241i c\341\272\245p 2x / S\306\241n \304\220\341\273\231ng v\303\240 mua Ng\341\273\261a di chuy\341\273\203n.\")\n"
  "  elseif lv < 40 then\n"
  "    Talk(1, \"\", \"[C\341\272\245p \" .. lv .. \"] 1) Nhi\341\273\207m v\341\273\245 M\303\264n Ph\303\241i c\341\272\245p 30. 2) Chu\341\273\227i D\303\243 T\341\272\251u & nhi\341\273\207m v\341\273\245 Ch\303\255nh Tuy\341\272\277n / Ho\303\240ng Kim s\306\241 c\341\272\245p. 3) Train b\303\243i 3x.\")\n"
  "  elseif lv < 50 then\n"
  "    Talk(1, \"\", \"[C\341\272\245p \" .. lv .. \"] 1) Nhi\341\273\207m v\341\273\245 M\303\264n Ph\303\241i c\341\272\245p 40. 2) Chi\341\272\277n Tr\306\260\341\273\235ng T\341\273\221ng Kim S\306\241 C\341\272\245p (b\303\241o danh t\341\272\241i th\303\240nh th\341\273\213). 3) Chu\341\273\227i D\303\243 T\341\272\251u.\")\n"
  "  elseif lv < 60 then\n"
  "    Talk(1, \"\", \"[C\341\272\245p \" .. lv .. \"] 1) Nhi\341\273\207m v\341\273\245 M\303\264n Ph\303\241i c\341\272\245p 50. 2) Nhi\341\273\207m v\341\273\245 S\303\241t Th\341\273\247 & T\341\273\221ng Kim S\306\241 C\341\272\245p. 3) Chu\341\273\227i D\303\243 T\341\272\251u.\")\n"
  "  elseif lv < 80 then\n"
  "    Talk(1, \"\", \"[C\341\272\245p \" .. lv .. \"] 1) Nhi\341\273\207m v\341\273\245 Xu\341\272\245t S\306\260 (c\341\272\245p 60). 2) Ho\341\272\241t \304\221\341\273\231ng V\306\260\341\273\243t \341\272\242i (c\303\263 bot \304\221\341\273\223ng \304\221\341\273\231i), T\341\273\221ng Kim, S\303\241t Th\341\273\247 v\303\240 D\303\243 T\341\272\251u.\")\n"
  "  else\n"
  "    Talk(1, \"\", \"[C\341\272\245p \" .. lv .. \"] 1) Luy\341\273\207n B\303\255 K\303\255p & K\341\273\271 n\304\203ng 90 (k\341\273\203 c\341\272\243 cho \304\220\341\273\223ng H\303\240nh). 2) Boss Ho\303\240ng Kim, V\306\260\341\273\243t \341\272\242i, T\341\273\221ng Kim Trung/Cao v\303\240 Li\303\252n \304\220\341\272\245u.\")\n"
  "  end\n"
  "end\n"
  "function _vk_buy_bot(fac, sex, lbl)\n"
  "  if GetXu() < 800 then\n"
  "    Talk(1, \"\", \"H\341\273\227 Tr\341\273\243 T\303\242n Th\341\273\247: C\341\272\247n 800 Xu trong h\303\240nh trang \304\221\341\273\203 chi\303\252u m\341\273\231 \304\220\341\273\223ng H\303\240nh (\" .. lbl .. \").\")\n"
  "    return\n"
  "  end\n"
  "  local rc, msg = Companion_Create(fac, sex, lbl)\n"
  "  if rc == 1 then\n"
  "    PrePayXu(800)\n"
  "    Companion_SetActive(1)\n"
  "    Msg2Player(\"\304\220\303\243 chi\303\252u m\341\273\231 \304\220\341\273\223ng H\303\240nh \" .. lbl .. \"! M\341\273\237 n\303\272t \304\220\341\273\223ng H\303\240nh tr\303\252n thanh c\303\264ng c\341\273\245 \304\221\341\273\203 qu\341\272\243n l\303\275.\")\n"
  "  else\n"
  "    Talk(1, \"\", \"Kh\303\264ng th\341\273\203 chi\303\252u m\341\273\231 \304\220\341\273\223ng H\303\240nh: \" .. (msg or (\"m\303\243 \" .. (rc or -1))))\n"
  "  end\n"
  "end\n"
  "function _vk_ht_bot()\n"
  "  Say(\"H\341\273\227 Tr\341\273\243 T\303\242n Th\341\273\247: Qu\341\272\243n l\303\275 \304\220\341\273\223ng H\303\240nh (Bot chi\341\272\277n \304\221\341\272\245u \304\221i c\303\271ng, c\303\263 th\341\273\203 Nh\341\272\255p H\341\273\223n). C\341\272\247n 800 Xu \304\221\341\273\203 chi\303\252u m\341\273\231.\", 4, \"Chi\303\252u m\341\273\231 \304\220\341\273\223ng H\303\240nh (800 Xu)/_vk_ht_bot_p1\", \"G\341\273\215i \304\220\341\273\223ng H\303\240nh ra/_vk_ht_bot_on\", \"C\341\272\245t \304\220\341\273\223ng H\303\240nh/_vk_ht_bot_off\", \"\304\220\303\263ng/_vk_ht_no\")\n"
  "end\n"
  "function _vk_ht_bot_on()\n"
  "  if Companion_SetActive(1) == 1 then Msg2Player(\"\304\220\303\243 g\341\273\215i \304\220\341\273\223ng H\303\240nh ra!\") else Talk(1, \"\", \"Ch\306\260a th\341\273\203 g\341\273\215i \304\220\341\273\223ng H\303\240nh. H\303\243y chi\303\252u m\341\273\231 tr\306\260\341\273\233c (800 Xu) ho\341\272\267c r\341\273\235i khu v\341\273\261c c\341\272\245m.\") end\n"
  "end\n"
  "function _vk_ht_bot_off()\n"
  "  if Companion_SetActive(0) == 1 then Msg2Player(\"\304\220\303\243 c\341\272\245t \304\220\341\273\223ng H\303\240nh!\") else Talk(1, \"\", \"Ch\306\260a s\341\273\237 h\341\273\257u \304\220\341\273\223ng H\303\240nh.\") end\n"
  "end\n"
  "function _vk_ht_bot_p1()\n"
  "  Say(\"Ch\341\273\215n m\303\264n ph\303\241i cho \304\220\341\273\223ng H\303\240nh (1/2) \342\200\224 800 Xu:\", 6, \"Thi\341\272\277u L\303\242m (Nam)/_vk_bc_0\", \"Thi\303\252n V\306\260\306\241ng (Nam)/_vk_bc_1\", \"\304\220\306\260\341\273\235ng M\303\264n (Nam/N\341\273\257)/_vk_bs_2\", \"Ng\305\251 \304\220\341\273\231c (Nam/N\341\273\257)/_vk_bs_3\", \"Nga My (N\341\273\257)/_vk_bc_4\", \"Trang sau/_vk_ht_bot_p2\")\n"
  "end\n"
  "function _vk_ht_bot_p2()\n"
  "  Say(\"Ch\341\273\215n m\303\264n ph\303\241i cho \304\220\341\273\223ng H\303\240nh (2/2) \342\200\224 800 Xu:\", 6, \"Th\303\272y Y\303\252n (N\341\273\257)/_vk_bc_5\", \"C\303\241i Bang (Nam/N\341\273\257)/_vk_bs_6\", \"Thi\303\252n Nh\341\272\253n (Nam/N\341\273\257)/_vk_bs_7\", \"V\303\265 \304\220ang (Nam/N\341\273\257)/_vk_bs_8\", \"C\303\264n L\303\264n (Nam/N\341\273\257)/_vk_bs_9\", \"Quay l\341\272\241i/_vk_ht_bot_p1\")\n"
  "end\n"
  "function _vk_bc_0() _vk_buy_bot(0, 0, \"Thi\341\272\277u L\303\242m\") end\n"
  "function _vk_bc_1() _vk_buy_bot(1, 0, \"Thi\303\252n V\306\260\306\241ng\") end\n"
  "function _vk_bs_2() Say(\"Ch\341\273\215n gi\341\273\233i t\303\255nh \304\220\341\273\223ng H\303\240nh \304\220\306\260\341\273\235ng M\303\264n:\", 3, \"Nam/_vk_bc_2m\", \"N\341\273\257/_vk_bc_2f\", \"Quay l\341\272\241i/_vk_ht_bot_p1\") end\n"
  "function _vk_bc_2m() _vk_buy_bot(2, 0, \"\304\220\306\260\341\273\235ng M\303\264n\") end\n"
  "function _vk_bc_2f() _vk_buy_bot(2, 1, \"\304\220\306\260\341\273\235ng M\303\264n\") end\n"
  "function _vk_bs_3() Say(\"Ch\341\273\215n gi\341\273\233i t\303\255nh \304\220\341\273\223ng H\303\240nh Ng\305\251 \304\220\341\273\231c:\", 3, \"Nam/_vk_bc_3m\", \"N\341\273\257/_vk_bc_3f\", \"Quay l\341\272\241i/_vk_ht_bot_p1\") end\n"
  "function _vk_bc_3m() _vk_buy_bot(3, 0, \"Ng\305\251 \304\220\341\273\231c\") end\n"
  "function _vk_bc_3f() _vk_buy_bot(3, 1, \"Ng\305\251 \304\220\341\273\231c\") end\n"
  "function _vk_bc_4() _vk_buy_bot(4, 1, \"Nga My\") end\n"
  "function _vk_bc_5() _vk_buy_bot(5, 1, \"Th\303\272y Y\303\252n\") end\n"
  "function _vk_bs_6() Say(\"Ch\341\273\215n gi\341\273\233i t\303\255nh \304\220\341\273\223ng H\303\240nh C\303\241i Bang:\", 3, \"Nam/_vk_bc_6m\", \"N\341\273\257/_vk_bc_6f\", \"Quay l\341\272\241i/_vk_ht_bot_p2\") end\n"
  "function _vk_bc_6m() _vk_buy_bot(6, 0, \"C\303\241i Bang\") end\n"
  "function _vk_bc_6f() _vk_buy_bot(6, 1, \"C\303\241i Bang\") end\n"
  "function _vk_bs_7() Say(\"Ch\341\273\215n gi\341\273\233i t\303\255nh \304\220\341\273\223ng H\303\240nh Thi\303\252n Nh\341\272\253n:\", 3, \"Nam/_vk_bc_7m\", \"N\341\273\257/_vk_bc_7f\", \"Quay l\341\272\241i/_vk_ht_bot_p2\") end\n"
  "function _vk_bc_7m() _vk_buy_bot(7, 0, \"Thi\303\252n Nh\341\272\253n\") end\n"
  "function _vk_bc_7f() _vk_buy_bot(7, 1, \"Thi\303\252n Nh\341\272\253n\") end\n"
  "function _vk_bs_8() Say(\"Ch\341\273\215n gi\341\273\233i t\303\255nh \304\220\341\273\223ng H\303\240nh V\303\265 \304\220ang:\", 3, \"Nam/_vk_bc_8m\", \"N\341\273\257/_vk_bc_8f\", \"Quay l\341\272\241i/_vk_ht_bot_p2\") end\n"
  "function _vk_bc_8m() _vk_buy_bot(8, 0, \"V\303\265 \304\220ang\") end\n"
  "function _vk_bc_8f() _vk_buy_bot(8, 1, \"V\303\265 \304\220ang\") end\n"
  "function _vk_bs_9() Say(\"Ch\341\273\215n gi\341\273\233i t\303\255nh \304\220\341\273\223ng H\303\240nh C\303\264n L\303\264n:\", 3, \"Nam/_vk_bc_9m\", \"N\341\273\257/_vk_bc_9f\", \"Quay l\341\272\241i/_vk_ht_bot_p2\") end\n"
  "function _vk_bc_9m() _vk_buy_bot(9, 0, \"C\303\264n L\303\264n\") end\n"
  "function _vk_bc_9f() _vk_buy_bot(9, 1, \"C\303\264n L\303\264n\") end\n"
  "function _vk_ht_heal()\n"
  "  RestoreLife(); RestoreMana(); RestoreStamina(); Msg2Player(\"\304\220\303\243 h\341\273\223i ph\341\273\245c \304\221\341\272\247y Sinh L\341\273\261c, N\341\273\231i L\341\273\261c v\303\240 Th\341\273\203 L\341\273\261c!\")\n"
  "end\n"
  "function _vk_ht_sxf()\n"
  "  if GetCash() >= 500000 then\n"
  "    Pay(500000)\n"
  "    AddEventItem(\"\311\361\320\320\267\373\")\n"
  "    Msg2Player(\"\304\220\303\243 mua 1 Th\341\272\247n H\303\240nh Ph\303\271 (50 v\341\272\241n l\306\260\341\273\243ng)!\")\n"
  "  else\n"
  "    Talk(1, \"\", \"H\341\273\227 Tr\341\273\243 T\303\242n Th\341\273\247: C\341\272\247n 50 v\341\272\241n l\306\260\341\273\243ng (500.000 b\341\272\241c) \304\221\341\273\203 mua Th\341\272\247n H\303\240nh Ph\303\271. Ho\341\272\267c m\341\273\237 C\341\273\255a H\303\240ng (thanh tr\303\252n) -> m\341\273\245c Nguy\303\252n Th\341\272\241ch (50 v\341\272\241n l\306\260\341\273\243ng) / C\306\260\341\273\235ng H\303\263a (3000 Xu).\")\n"
  "  end\n"
  "end\n"
  "function _vk_ht_guide()\n"
  "  Talk(1, \"\", \"H\306\260\341\273\233ng d\341\272\253n: M\341\273\237 C\341\273\255a H\303\240ng (thanh tr\303\252n) -> m\341\273\245c Nguy\303\252n Th\341\272\241ch (50 v\341\272\241n l\306\260\341\273\243ng) ho\341\272\267c C\306\260\341\273\235ng H\303\263a (3000 Xu) \304\221\341\273\203 mua Th\341\272\247n H\303\240nh Ph\303\271 t\341\273\261 bay xuy\303\252n map. Ch\306\260a c\303\263 ph\303\271 th\303\254 \304\221i qua NPC Xa Phu trong th\303\264n/th\303\240nh.\")\n"
  "end\n"
  "function _vk_ht_no()\n"
  "end\n"
  "local s_bsb_n = \"Bao Th\341\272\255p B\303\241t\"\n"
  "local s_bsb_s = \"\\\\script\\\\task\\\\newtask\\\\baoshiba\\\\\302\267\310\313_\260\374\312\256\260\313.lua\"\n"
  "local s_dst_n = \"\304\220\341\272\241i Th\341\272\241ch \304\220\341\272\247u\"\n"
  "local s_dst_s = \"\\\\script\\\\task\\\\newtask\\\\baoshiba\\\\dashitou.lua\"\n"
  "local s_lw_n  = \"\301\372\316\345\"\n"
  "local s_lw_s  = \"\\\\script\\\\task\\\\newtask\\\\education\\\\\302\267\310\313_\301\372\316\345.lua\"\n"
  "local s_ht_n  = \"H\341\273\227 Tr\341\273\243 T\303\242n Th\341\273\247\"\n"
  "local s_ht_s  = \"\\\\script\\\\task\\\\creatnpc.lua\"\n"
  "local s_ys_n  = \"\322\260\333\305\"\n"
  "local s_ys_s  = \"\\\\script\\\\global\\\\seasonnpc.lua\"\n"
  "local s_lg_n  = \"\300\361\271\331\"\n"
  "local s_lg_s  = \"\\\\script\\\\global\\\\\302\267\310\313_\300\361\271\331.lua\"\n"
  "local s_ln_n  = \"Nhi\341\272\277p Th\303\255 Tr\341\272\247n\"\n"
  "local s_ln_s  = \"\\\\script\\\\\301\275\272\376\307\370\\\\npc\\\\\300\317\304\364.lua\"\n"
  "local s_yp_n  = \"Ng\303\264 Th\341\272\247n Y\"\n"
  "local s_yp_s  = \"\\\\script\\\\\301\275\272\376\307\370\\\\\260\315\301\352\317\330\\\\npc\\\\\260\315\301\352\317\330_\322\251\265\352\300\317\260\345\266\324\273\260.lua\"\n"
  "local s_ws_n  = \"\316\344\312\246\"\n"
  "local s_ws_s  = \"\\\\script\\\\\301\275\272\376\307\370\\\\\260\315\301\352\317\330\\\\npc\\\\\260\315\301\352\317\330\316\344\312\246.lua\"\n"
  "local s_tj_n  = \"\314\372\275\263\"\n"
  "local s_tj_s  = \"\\\\script\\\\\301\275\272\376\307\370\\\\\260\315\301\352\317\330\\\\npc\\\\\260\315\301\352\317\330_\314\372\275\263\266\324\273\260.lua\"\n"
  "local s_zh_s  = \"\\\\script\\\\\301\275\272\376\307\370\\\\\260\315\301\352\317\330\\\\npc\\\\\260\315\301\352\317\330_\324\323\273\365\265\352\300\317\260\345\266\324\273\260.lua\"\n"
  "local list = {\n"
  "  { 20,  974, 80, 3538, 6201, s_bsb_n, s_bsb_s },\n"
  "  { 20, 1574, 80, 3545, 6194, s_dst_n, s_dst_s },\n"
  "  { 20,   87, 95, 3531, 6196, s_ht_n,  s_ht_s  },\n"
  "  { 20,  663, 80, 3530, 6205, s_lw_n,  s_lw_s  },\n"
  "  { 99,  974, 80, 1578, 3216, s_bsb_n, s_bsb_s },\n"
  "  { 99, 1574, 80, 1572, 3230, s_dst_n, s_dst_s },\n"
  "  { 99,   87, 95, 1585, 3211, s_ht_n,  s_ht_s  },\n"
  "  { 99,  663, 80, 1570, 3220, s_lw_n,  s_lw_s  },\n"
  "  { 99,  203, 95, 1594, 3228, s_yp_n,  s_yp_s  },\n"
  "  {100,  974, 80, 1608, 3162, s_bsb_n, s_bsb_s },\n"
  "  {100, 1574, 80, 1598, 3175, s_dst_n, s_dst_s },\n"
  "  {100,   87, 95, 1614, 3156, s_ht_n,  s_ht_s  },\n"
  "  {100,  663, 80, 1614, 3168, s_lw_n,  s_lw_s  },\n"
  "  {101,  974, 80, 1699, 3123, s_bsb_n, s_bsb_s },\n"
  "  {101, 1574, 80, 1684, 3125, s_dst_n, s_dst_s },\n"
  "  {101,   87, 95, 1692, 3118, s_ht_n,  s_ht_s  },\n"
  "  {101,  663, 80, 1691, 3127, s_lw_n,  s_lw_s  },\n"
  "  {121,  974, 80, 2030, 4507, s_bsb_n, s_bsb_s },\n"
  "  {121, 1574, 80, 2037, 4493, s_dst_n, s_dst_s },\n"
  "  {121,   87, 95, 2023, 4502, s_ht_n,  s_ht_s  },\n"
  "  {121,  663, 80, 2022, 4511, s_lw_n,  s_lw_s  },\n"
  "  {153,  974, 80, 1615, 3258, s_bsb_n, s_bsb_s },\n"
  "  {153, 1574, 80, 1603, 3243, s_dst_n, s_dst_s },\n"
  "  {153,   87, 95, 1622, 3253, s_ht_n,  s_ht_s  },\n"
  "  {153,  663, 80, 1607, 3262, s_lw_n,  s_lw_s  },\n"
  "  {174,  974, 80, 1648, 3311, s_bsb_n, s_bsb_s },\n"
  "  {174, 1574, 80, 1651, 3291, s_dst_n, s_dst_s },\n"
  "  {174,   87, 95, 1641, 3306, s_ht_n,  s_ht_s  },\n"
  "  {174,  663, 80, 1640, 3315, s_lw_n,  s_lw_s  },\n"
  "  {174,  203, 95, 1574, 3254, s_yp_n,  s_yp_s  },\n"
  "  {174,  200, 95, 1580, 3458, s_ws_n,  s_ws_s  },\n"
  "  {  1,  769, 95, 1507, 3196, s_ln_n,  s_ln_s  },\n"
  "  { 11,  769, 95, 3207, 4978, s_ln_n,  s_ln_s  },\n"
  "  { 37,  769, 95, 1645, 3048, s_ln_n,  s_ln_s  },\n"
  "  { 78,  666, 95, 1594, 3289, s_ys_n,  s_ys_s  },\n"
  "  { 78,  199, 95, 1552, 3218, s_tj_n,  s_tj_s  },\n"
  "  { 80,  769, 95, 1701, 2960, s_ln_n,  s_ln_s  },\n"
  "  {162,  769, 95, 1574, 3223, s_ln_n,  s_ln_s  },\n"
  "  {162,  199, 95, 1559, 3266, s_tj_n,  s_tj_s  },\n"
  "  {176,  666, 95, 1561, 2979, s_ys_n,  s_ys_s  },\n"
  "  {176,  703, 95, 1506, 2980, s_lg_n,  s_lg_s  },\n"
  "  {176,  769, 95, 1370, 3008, s_ln_n,  s_ln_s  }\n"
  "}\n"
  "local added = 0\n"
  "for i = 1, getn(list) do\n"
  "  local e = list[i]\n"
  "  local idx = SubWorldID2Idx(e[1])\n"
  "  if idx and idx >= 0 then\n"
  "    added = added + _vk_sp(idx, e[2], e[3], e[4], e[5], e[6], e[7])\n"
  "  end\n"
  "end\n"
  "local curm = -1\n"
  "local is_vill = 0\n"
  "local is_city = 0\n"
  "local vmaps = { 20, 99, 100, 101, 121, 153, 174 }\n"
  "for i = 1, getn(vmaps) do\n"
  "  local idx = SubWorldID2Idx(vmaps[i])\n"
  "  if idx and idx >= 0 then curm = vmaps[i]; is_vill = 1 end\n"
  "end\n"
  "local cmaps = { 1, 11, 37, 78, 80, 162, 176 }\n"
  "for i = 1, getn(cmaps) do\n"
  "  local idx = SubWorldID2Idx(cmaps[i])\n"
  "  if idx and idx >= 0 then curm = cmaps[i]; is_city = 1 end\n"
  "end\n"
  "if SubWorldID2Idx(53) >= 0 then curm = 53 end\n"
  "_vk_last_map = curm\n"
  "local rebind_v = {}\n"
  "rebind_v[\"\314\372\275\263\"] = s_tj_s\n"
  "rebind_v[\"\314\372\275\263\300\317\260\345\"] = s_tj_s\n"
  "rebind_v[\"\322\251\265\352\300\317\260\345\"] = s_yp_s\n"
  "rebind_v[\"\326\354\317\311\325\362\322\251\265\352\300\317\260\345\"] = s_yp_s\n"
  "rebind_v[\"\265\276\317\343\264\345\322\251\265\352\300\317\260\345\"] = s_yp_s\n"
  "rebind_v[\"\316\344\312\246\"] = s_ws_s\n"
  "rebind_v[\"\324\323\273\365\265\352\300\317\260\345\"] = s_zh_s\n"
  "local rebind_c = {}\n"
  "rebind_c[\"\314\372\275\263\"] = s_tj_s\n"
  "rebind_c[\"\315\365\314\372\275\263\"] = s_tj_s\n"
  "rebind_c[\"\307\372\314\372\275\263\"] = s_tj_s\n"
  "local ren = {}\n"
  "ren[\"\260\374\312\256\260\313\"] = s_bsb_n\n"
  "ren[\"\264\363\312\257\315\267\"] = s_dst_n\n"
  "ren[\"H Tr Tn Th\"] = s_ht_n\n"
  "ren[\"\300\317\304\364\"] = s_ln_n\n"
  "ren[\"\316\342\311\361\322\275\"] = s_yp_n\n"
  "ren[\"\316\344\312\246\"] = \"V\303\265 S\306\260\"\n"
  "ren[\"\273\330\312\325\325\276\"] = \"Kim S\306\241n Ch\306\260\341\273\237ng M\303\264n\"\n"
  "ren[\"\314\372\275\263\300\317\260\345\"] = \"Ch\341\273\247 Ti\341\273\207m R\303\250n\"\n"
  "ren[\"\326\354\317\311\325\362\322\251\265\352\300\317\260\345\"] = \"Ch\341\273\247 Ti\341\273\207m Thu\341\273\221c\"\n"
  "ren[\"\265\276\317\343\264\345\322\251\265\352\300\317\260\345\"] = \"Ch\341\273\247 Ti\341\273\207m Thu\341\273\221c\"\n"
  "local rebind_all = {}\n"
  "rebind_all[\"H Tr Tn Th\"] = s_ht_s\n"
  "local rb = nil\n"
  "if is_vill == 1 then rb = rebind_v end\n"
  "if is_city == 1 then rb = rebind_c end\n"
  "local rebound = 0\n"
  "local renamed = 0\n"
  "local guide_done = 0\n"
  "local s_gd_n = \"C\341\272\251m Nang\"\n"
  "if _vk_maxn and _vk_maxn > 1 then\n"
  "  for n = 1, _vk_maxn - 1 do\n"
  "    if GetNpcKind(n) == 3 then\n"
  "      local nm = GetNpcName(n)\n"
  "      if nm and nm ~= \"\" then\n"
  "        if rebind_all[nm] then\n"
  "          SetNpcScript(n, rebind_all[nm])\n"
  "          rebound = rebound + 1\n"
  "        elseif rb and rb[nm] then\n"
  "          SetNpcScript(n, rb[nm])\n"
  "          rebound = rebound + 1\n"
  "        end\n"
  "        if guide_done == 0 and ((curm == 53 and (nm == s_ht_n or nm == \"H Tr Tn Th\" or nm == \"Ho Tro Tan Thu\" or nm == s_bsb_n)) or (is_city == 1 and (nm == s_ln_n or nm == \"\300\317\304\364\"))) then\n"
  "          local gx, gy = GetNpcPos(n)\n"
  "          local sidx = SubWorldID2Idx(curm)\n"
  "          if sidx and sidx >= 0 and gx and gy and gx > 0 and gy > 0 then\n"
  "            DelNpcWithName(sidx, s_gd_n, 0)\n"
  "            local gid = AddNpc(87, 95, sidx, gx + 96, gy, 1, s_gd_n)\n"
  "            if gid and gid > 0 then SetNpcScript(gid, s_ht_s); SetNpcLifeRep(gid, 200000); added = added + 1; guide_done = 1 end\n"
  "          end\n"
  "        end\n"
  "        if ren[nm] then\n"
  "          SetNpcName(n, ren[nm])\n"
  "          renamed = renamed + 1\n"
  "        end\n"
  "      end\n"
  "    end\n"
  "  end\n"
  "end\n"
  "if (added > 0 or rebound > 0 or renamed > 0) and print then\n"
  "  print(\"[NPC-FIX] map=\" .. curm .. \" spawned=\" .. added .. \" rebound=\" .. rebound .. \" renamed=\" .. renamed .. \" maxn=\" .. (_vk_maxn or 0))\n"
  "end\n";

static int vk_on_server_tick(void *a0) {
  typedef int (*orig_fn)(void *);
  const uintptr_t fb = g_fmodm_virtbase;
  if (fb && g_vk_unstuck_req) {
    g_vk_unstuck_req = 0;
    uint8_t *const *pp = *(uint8_t *const *const *)(uintptr_t)(fb + 0x3fcc50u);
    uint8_t *const *pn = *(uint8_t *const *const *)(uintptr_t)(fb + 0x3fcc58u);
    uint8_t *const *ps = *(uint8_t *const *const *)(uintptr_t)(fb + 0x3fcd70u);
    int max_npc = *(volatile const int *)(uintptr_t)(fb + 0x401d40u);
    int max_sw  = *(volatile const int *)(uintptr_t)(fb + 0x401d38u);
    uint8_t *g_pl = (pp && (uintptr_t)pp > 0x10000000ULL) ? *pp : NULL;
    uint8_t *g_np = (pn && (uintptr_t)pn > 0x10000000ULL) ? *pn : NULL;
    uint8_t *g_sw = (ps && (uintptr_t)ps > 0x10000000ULL) ? *ps : NULL;
    if (g_pl && g_np && g_sw && max_npc > 1 && max_sw > 0) {
      int found_slot = -1, npc_idx = 0;
      for (int p = 1; p < 64; p++) {
        int idx = *(const int *)(g_pl + (size_t)p * 0x291d8u + 0x20200u);
        if (idx > 0 && idx < max_npc) {
          uint8_t *cand = g_np + (size_t)idx * 0x2238u;
          int sw = *(const int *)(cand + 6372u);
          if (sw >= 0 && sw < max_sw) {
            found_slot = p;
            npc_idx = idx;
            break;
          }
        }
      }
      if (found_slot < 0) {
        int idx0 = *(const int *)(g_pl + 0x20200u);
        if (idx0 > 0 && idx0 < max_npc) {
          found_slot = 0;
          npc_idx = idx0;
        }
      }
      if (found_slot >= 0) {
        uint8_t *npc = g_np + (size_t)npc_idx * 0x2238u;
        int sw_idx = *(const int *)(npc + 6372u);
        if (sw_idx >= 0 && sw_idx < max_sw) {
          int map_id = *(const int *)(g_sw + (size_t)sw_idx * 0x3d618u + 4u);
          typedef void (*srv_get_mps_fn)(void *, int *, int *, int *);
          typedef int  (*srv_set_pos_fn)(void *, int, int, int, int);
          typedef int  (*srv_change_world_fn)(void *, int, int, int, int);
          int ox = 0, oy = 0, oz = 0;
          ((srv_get_mps_fn)(fb + 0x2e8dd4u))(npc, &ox, &oy, &oz);
          /* Exact walkable pathfinder node-0 coordinates from assets/maps/CityMaps/City*.map */
          static const struct { int id, mx, my; } k_safe[] = {
            { 20, 113652, 198912 }, { 53, 51593, 101357 }, { 99, 52427, 101957 }, { 100, 52309, 102305 },
            { 101, 53860, 100274 }, { 121, 61876, 144405 }, { 153, 53273, 103217 }, { 174, 51734, 102092 },
            { 1, 50949, 101457 }, { 11, 101022, 162451 }, { 37, 55154, 98548 }, { 78, 50013, 103004 },
            { 80, 56227, 96170 }, { 162, 50452, 100235 }, { 176, 50369, 93883 }
          };
          int tx = ox, ty = oy - 96, found_safe = 0;
          for (unsigned i = 0; i < sizeof(k_safe) / sizeof(k_safe[0]); i++) {
            if (k_safe[i].id == map_id) {
              tx = k_safe[i].mx;
              ty = k_safe[i].my;
              found_safe = 1;
              break;
            }
          }
          int64_t dx = (int64_t)(tx - ox), dy = (int64_t)(ty - oy);
          int near_safe = found_safe && (dx * dx + dy * dy <= 160LL * 160LL);
          if (near_safe) {
            int dst_map = (map_id == 53) ? 20 : 53;
            int dst_x = (dst_map == 53) ? 51593 : 113652;
            int dst_y = (dst_map == 53) ? 101357 : 198912;
            int rc = ((srv_change_world_fn)(fb + 0x28cfe0u))(npc, dst_map, dst_x, dst_y, 0);
            LOGI("unstuck", "slot=%d ChangeWorld map=%d (%d,%d) -> map=%d (%d,%d) rc=%d",
                 found_slot, map_id, ox, oy, dst_map, dst_x, dst_y, rc);
          } else {
            int rc = ((srv_set_pos_fn)(fb + 0x13aa30u))(npc, tx, ty, 0, 0);
            LOGI("unstuck", "slot=%d SetPos map=%d npc=%d (%d,%d) -> (%d,%d) rc=%d",
                 found_slot, map_id, npc_idx, ox, oy, tx, ty, rc);
          }
        } else {
          LOGW("unstuck", "invalid sw_idx=%d for slot=%d npc=%d", sw_idx, found_slot, npc_idx);
        }
      } else {
        LOGW("unstuck", "no active player slot 0..63 (p0=%d p1=%d p2=%d p3=%d max_npc=%d max_sw=%d)",
             *(const int *)(g_pl + 0x20200u),
             *(const int *)(g_pl + 0x291d8u + 0x20200u),
             *(const int *)(g_pl + 2u * 0x291d8u + 0x20200u),
             *(const int *)(g_pl + 3u * 0x291d8u + 0x20200u),
             max_npc, max_sw);
      }
    }
  }
  return ((orig_fn)(fb + 0xf4d8cu))(a0);
}

static int vk_after_creatnpc(void *a0, const char *path, const char *fn, int a3, void *a4) {
  typedef int (*call_named_fn)(void *, const char *, const char *, int, void *);
  typedef void *(*get_script_fn)(const char *);
  typedef int (*lua_gettop_fn)(void *);
  typedef int (*lua_dobuffer_fn)(void *, const char *, size_t, const char *);
  typedef void (*lua_settop_fn)(void *, int);

  const uintptr_t base = g_fmodm_virtbase;
  call_named_fn orig = (call_named_fn)(base + 0x2ad664u);
  int ret = orig(a0, path, fn, a3, a4);
  if (!base || !path) return ret;

  void *ks = ((get_script_fn)(base + 0x335054u))(path);
  if (!ks) {
    LOGW("npc", "after creatnpc: GetScript(%s) returned NULL (orig=%d)", path, ret);
    return ret;
  }
  void *L = *(void **)((uint8_t *)ks + 272);
  if (!L) {
    LOGW("npc", "after creatnpc: m_LuaState NULL for %s (orig=%d)", path, ret);
    return ret;
  }
  lua_gettop_fn l_gettop = (lua_gettop_fn)(base + 0xf7468u);
  lua_dobuffer_fn l_dobuf = (lua_dobuffer_fn)(base + 0x237904u);
  lua_settop_fn l_settop = (lua_settop_fn)(base + 0x23bcacu);
  int top_before = l_gettop(L);
  int max_npc = *(const int *)(base + 0x401d40u);
  if (max_npc < 1) max_npc = 1;
  if (max_npc > 16384) max_npc = 16384;
  char hdr[48];
  int hdr_len = snprintf(hdr, sizeof(hdr), "_vk_maxn = %d\n", max_npc);
  if (hdr_len > 0) {
    (void)l_dobuf(L, hdr, (size_t)hdr_len, "vk_hdr");
  }
  int rc = l_dobuf(L, vk_extra_npc_lua, sizeof(vk_extra_npc_lua) - 1, "vk_extra_npc");
  int top_after = l_gettop(L);
  l_settop(L, top_before);
  LOGI("npc", "after creatnpc (%s::%s): orig=%d maxn=%d dobuf_rc=%d top=%d->%d",
       path, fn ? fn : "(null)", ret, max_npc, rc, top_before, top_after);
  return ret;
}

int so_load(so_module *mod, const char *filename, void *base, size_t max_size) {
  int res = 0;
  memset(mod, 0, sizeof(*mod));
  snprintf(mod->name, sizeof(mod->name), "%s", filename);

  FILE *fd = fopen(filename, "rb");
  if (!fd) return -1;

  fseek(fd, 0, SEEK_END);
  mod->so_size = (size_t)ftell(fd);
  fseek(fd, 0, SEEK_SET);

  mod->so_base = malloc(mod->so_size);
  if (!mod->so_base) { fclose(fd); return -2; }

  if (fread(mod->so_base, 1, mod->so_size, fd) != mod->so_size) {
    fclose(fd);
    res = -5;
    goto err_free_so;
  }
  fclose(fd);

  if (mod->so_size < sizeof(Elf64_Ehdr) || memcmp(mod->so_base, ELFMAG, SELFMAG) != 0) {
    res = -1;
    goto err_free_so;
  }

  mod->elf_hdr  = (Elf64_Ehdr *)mod->so_base;
  mod->prog_hdr = (Elf64_Phdr *)((uintptr_t)mod->so_base + mod->elf_hdr->e_phoff);
  mod->sec_hdr  = (Elf64_Shdr *)((uintptr_t)mod->so_base + mod->elf_hdr->e_shoff);
  mod->shstrtab = (char *)((uintptr_t)mod->so_base + mod->sec_hdr[mod->elf_hdr->e_shstrndx].sh_offset);

  if (mod->elf_hdr->e_phnum > SO_MAX_SEGMENTS * 2) {
    res = -4;
    goto err_free_so;
  }

  mod->phnum = mod->elf_hdr->e_phnum;
  memcpy(mod->phdr, mod->prog_hdr, (size_t)mod->phnum * sizeof(Elf64_Phdr));

  mod->load_size = 0;
  for (int i = 0; i < mod->elf_hdr->e_phnum; i++) {
    if (mod->prog_hdr[i].p_type == PT_LOAD) {
      const size_t seg_end = mod->prog_hdr[i].p_vaddr + mod->prog_hdr[i].p_memsz;
      if (seg_end > mod->load_size) mod->load_size = seg_end;
    }
  }
  mod->load_size = ALIGN_MEM(mod->load_size, 0x1000);
  mod->svc_tramp_off = mod->load_size;
  mod->load_size += 0x2000;
  if (mod->load_size > max_size) { res = -3; goto err_free_so; }

  mod->load_base = base;
  if (!mod->load_base) { res = -2; goto err_free_so; }
  memset(mod->load_base, 0, mod->load_size);

  virtmemLock();
  mod->load_virtbase = virtmemFindCodeMemory(mod->load_size, 0x1000);
  mod->load_memrv    = virtmemAddReservation(mod->load_virtbase, mod->load_size);
  virtmemUnlock();

  if (!mod->load_virtbase || !mod->load_memrv) { res = -6; goto err_free_so; }

  for (int i = 0; i < mod->elf_hdr->e_phnum; i++) {
    Elf64_Phdr *p = &mod->prog_hdr[i];
    if (p->p_type == PT_LOAD) {
      memcpy((void *)((uintptr_t)mod->load_base + p->p_vaddr),
             (void *)((uintptr_t)mod->so_base + p->p_offset),
             p->p_filesz);
    }
    p->p_vaddr += (Elf64_Addr)mod->load_virtbase;
  }

  so_patch_linux_svc(mod);

  if (strstr(filename, "libMyGame.so") && mod->load_size > 0x890220) {
    uint32_t *ins0 = (uint32_t *)((uintptr_t)mod->load_base + 0x89020cu);
    uint32_t *ins1 = (uint32_t *)((uintptr_t)mod->load_base + 0x890218u);
    if (*ins0 == 0x7107d01fU && *ins1 == 0x7107d03fU) {
      /* Fix quest auto-path cell->MPS scaling threshold: npcpos.lua passes cell coords
       * (e.g. Map 20 Bao Thap Bat = 3538, 6201 -> MPS 113216, 198432), which stock code
       * failed to multiply by 32 because it checked <= 500 (0x1f4) instead of <= 12288 (0x3000). */
      *ins0 = 0x71400c1fU; /* cmp w0, #0x3, lsl #12 (12288) */
      *ins1 = 0x71400c3fU; /* cmp w1, #0x3, lsl #12 (12288) */
      LOGI("loader", "Patched PathFinder cell->MPS threshold (500 -> 12288) in %s", filename);
    }
  }

  if (strstr(filename, "libMyGame.so") && mod->load_size > 0x83fe18 &&
      mod->svc_tramp_off && mod->svc_tramp_off + 0x2000 <= mod->load_size &&
      mod->svc_patched_count < 0x170) {
    uint32_t *ins_adrp = (uint32_t *)((uintptr_t)mod->load_base + 0x83fe04u);
    uint32_t *ins_add  = (uint32_t *)((uintptr_t)mod->load_base + 0x83fe0cu);
    const size_t str_off = mod->svc_tramp_off + 0x1900u;
    static const char k_sxf_hint[] = "Kh\303\264ng c\303\263 Th\341\272\247n H\303\240nh Ph\303\271! M\341\273\237 C\341\273\255a H\303\240ng -> m\341\273\245c Nguy\303\252n Th\341\272\241ch (50 v\341\272\241n l\306\260\341\273\243ng) ho\341\272\267c C\306\260\341\273\235ng H\303\263a (3000 Xu), hay g\341\272\267p H\341\273\227 Tr\341\273\243 T\303\242n Th\341\273\247 \304\221\341\273\203 mua, ho\341\272\267c \304\221i qua Xa Phu.";
    int64_t page_diff = ((int64_t)(str_off & ~(size_t)0xfffu) - (int64_t)(0x83fe04u & ~(size_t)0xfffu)) >> 12;
    if (*ins_adrp == 0xb0ffce61u && *ins_add == 0x91122821u &&
        sizeof(k_sxf_hint) <= 0x600u &&
        page_diff >= -(1LL << 20) && page_diff < (1LL << 20)) {
      memcpy((uint8_t *)mod->load_base + str_off, k_sxf_hint, sizeof(k_sxf_hint));
      uint32_t immlo = (uint32_t)(page_diff & 3);
      uint32_t immhi = (uint32_t)((page_diff >> 2) & 0x7ffff);
      *ins_adrp = 0x90000001u | (immlo << 29) | (immhi << 5);
      *ins_add  = 0x91000021u | (((uint32_t)(str_off & 0xfffu)) << 10);
      LOGI("loader", "Patched Than Hanh Phu hint string at 0x83fe04 -> 0x%zx (%zu B) in %s",
           str_off, sizeof(k_sxf_hint), filename);
    }
  }

  if (strstr(filename, "libfmodM.so") && mod->load_size > 0x3db5e8 &&
      mod->svc_tramp_off && mod->svc_tramp_off + 0x2000 <= mod->load_size &&
      mod->svc_patched_count < 0x170) {
    const size_t call_off = 0x3db5dcu;
    const size_t stub_off = mod->svc_tramp_off + 0x1800u;
    int64_t diff = (int64_t)stub_off - (int64_t)call_off;
    uint32_t *call_site = (uint32_t *)((uintptr_t)mod->load_base + call_off);
    if (*call_site == 0x97fb4822u && diff >= -(1LL << 27) && diff < (1LL << 27)) {
      uint32_t *stub = (uint32_t *)((uintptr_t)mod->load_base + stub_off);
      stub[0] = 0x58000051u; /* ldr x17, #8 */
      stub[1] = 0xd61f0220u; /* br  x17 */
      *(uint64_t *)(stub + 2) = (uint64_t)(uintptr_t)&vk_after_creatnpc;
      *call_site = encode_arm64_b(call_off, stub_off, 1); /* bl stub_off */
      g_fmodm_virtbase = (uintptr_t)mod->load_virtbase;
      LOGI("loader", "Hooked post-creatnpc spawner at 0x%zx -> stub 0x%zx in %s",
           call_off, stub_off, filename);
    } else {
      LOGW("loader", "Skipped post-creatnpc hook in %s (insn=0x%08x diff=%lld)",
           filename, *call_site, (long long)diff);
    }
    const size_t tick_off = 0x27bc84u;
    const size_t tick_stub_off = mod->svc_tramp_off + 0x1880u;
    int64_t tdiff = (int64_t)tick_stub_off - (int64_t)tick_off;
    uint32_t *tick_site = (uint32_t *)((uintptr_t)mod->load_base + tick_off);
    if (*tick_site == 0x97f9e442u && tdiff >= -(1LL << 27) && tdiff < (1LL << 27)) {
      uint32_t *tstub = (uint32_t *)((uintptr_t)mod->load_base + tick_stub_off);
      tstub[0] = 0x58000051u; /* ldr x17, #8 */
      tstub[1] = 0xd61f0220u; /* br  x17 */
      *(uint64_t *)(tstub + 2) = (uint64_t)(uintptr_t)&vk_on_server_tick;
      *tick_site = encode_arm64_b(tick_off, tick_stub_off, 1); /* bl tick_stub_off */
      LOGI("loader", "Hooked server tick unstuck at 0x%zx -> stub 0x%zx in %s",
           tick_off, tick_stub_off, filename);
    } else {
      LOGW("loader", "Skipped server tick hook in %s (insn=0x%08x diff=%lld)",
           filename, *tick_site, (long long)tdiff);
    }
  }

  for (int i = 0; i < mod->elf_hdr->e_shnum; i++) {
    char *sh_name = mod->shstrtab + mod->sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".dynsym") == 0) {
      mod->syms = (Elf64_Sym *)((uintptr_t)mod->load_base + mod->sec_hdr[i].sh_addr);
      mod->num_syms = (int)(mod->sec_hdr[i].sh_size / sizeof(Elf64_Sym));
    } else if (strcmp(sh_name, ".dynstr") == 0) {
      mod->dynstrtab = (char *)((uintptr_t)mod->load_base + mod->sec_hdr[i].sh_addr);
    } else if (strcmp(sh_name, ".init_array") == 0 || mod->sec_hdr[i].sh_type == SHT_INIT_ARRAY) {
      mod->init_array_off = (uintptr_t)mod->sec_hdr[i].sh_addr;
      mod->init_array_count = (int)(mod->sec_hdr[i].sh_size / sizeof(uintptr_t));
    }
  }

  if (!mod->syms || !mod->dynstrtab) { res = -2; goto err_free_load; }

  mod->next = NULL;
  if (!so_list) so_list = mod;
  else {
    so_module *m = so_list;
    while (m->next) m = m->next;
    m->next = mod;
  }
  return 0;

err_free_load:
  virtmemLock();
  virtmemRemoveReservation(mod->load_memrv);
  virtmemUnlock();
err_free_so:
  free(mod->so_base);
  mod->so_base = NULL;
  return res;
}

static Elf64_Xword so_dynamic_tag(so_module *mod, Elf64_Sxword tag) {
  for (int i = 0; i < mod->phnum; i++) {
    if (mod->phdr[i].p_type == PT_DYNAMIC) {
      const Elf64_Dyn *dyn = (const Elf64_Dyn *)((uintptr_t)mod->so_base + mod->phdr[i].p_offset);
      for (; dyn->d_tag != DT_NULL; dyn++)
        if (dyn->d_tag == tag) return dyn->d_un.d_val;
    }
  }
  return 0;
}

static void so_process_relr(so_module *mod, const Elf64_Xword *relr, size_t relrsz) {
  uintptr_t where = 0;
  const size_t count = relrsz / sizeof(Elf64_Xword);
  for (size_t i = 0; i < count; i++) {
    const Elf64_Xword entry = relr[i];
    if ((entry & 1) == 0) {
      where = (uintptr_t)entry;
      *(uint64_t *)((uintptr_t)mod->load_base + where) += (uint64_t)mod->load_virtbase;
      where += 8;
    } else {
      for (int bit = 1; bit < 64; bit++) {
        if (entry & (1ull << bit))
          *(uint64_t *)((uintptr_t)mod->load_base + where + (bit - 1) * 8) += (uint64_t)mod->load_virtbase;
      }
      where += 63 * 8;
    }
  }
}

int so_relocate(so_module *mod) {
  for (int i = 0; i < mod->elf_hdr->e_shnum; i++) {
    char *sh_name = mod->shstrtab + mod->sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".rela.dyn") == 0 || strcmp(sh_name, ".rela.plt") == 0) {
      Elf64_Rela *rels = (Elf64_Rela *)((uintptr_t)mod->load_base + mod->sec_hdr[i].sh_addr);
      int n = (int)(mod->sec_hdr[i].sh_size / sizeof(Elf64_Rela));
      for (int j = 0; j < n; j++) {
        uintptr_t *ptr = (uintptr_t *)((uintptr_t)mod->load_base + rels[j].r_offset);
        Elf64_Sym *sym = &mod->syms[ELF64_R_SYM(rels[j].r_info)];
        int type = ELF64_R_TYPE(rels[j].r_info);
        switch (type) {
          case R_AARCH64_ABS64:
            if (sym->st_shndx == SHN_UNDEF) *ptr = (uintptr_t)rels[j].r_addend;
            else *ptr = (uintptr_t)mod->load_virtbase + sym->st_value + rels[j].r_addend;
            break;
          case R_AARCH64_RELATIVE:
            *ptr = (uintptr_t)mod->load_virtbase + rels[j].r_addend;
            break;
          case R_AARCH64_GLOB_DAT:
          case R_AARCH64_JUMP_SLOT:
            if (sym->st_shndx != SHN_UNDEF)
              *ptr = (uintptr_t)mod->load_virtbase + sym->st_value + rels[j].r_addend;
            break;
          default:
            fatal_error("Unknown relocation type 0x%x in %s", type, mod->name);
            break;
        }
      }
    }
  }

  Elf64_Xword relr_off = so_dynamic_tag(mod, DT_RELR);
  Elf64_Xword relr_sz  = so_dynamic_tag(mod, DT_RELRSZ);
  if (!relr_off) {
    relr_off = so_dynamic_tag(mod, DT_ANDROID_RELR);
    relr_sz  = so_dynamic_tag(mod, DT_ANDROID_RELRSZ);
  }
  if (relr_off && relr_sz) {
    so_process_relr(mod, (const Elf64_Xword *)((uintptr_t)mod->load_base + relr_off), relr_sz);
  }
  return 0;
}

static uintptr_t so_lookup_export(so_module *mod, const char *name) {
  for (int i = 0; i < mod->num_syms; i++) {
    if (mod->syms[i].st_shndx == SHN_UNDEF) continue;
    if (ELF64_ST_BIND(mod->syms[i].st_info) == STB_LOCAL) continue;
    const char *sname = mod->dynstrtab + mod->syms[i].st_name;
    if (sname[0] == name[0] && strcmp(sname, name) == 0)
      return (uintptr_t)mod->load_virtbase + mod->syms[i].st_value;
  }
  return 0;
}

void *so_resolve_external(const char *name) {
  if (!name) return NULL;
  for (so_module *m = so_list; m; m = m->next) {
    const uintptr_t addr = so_lookup_export(m, name);
    if (addr) return (void *)addr;
  }
  return NULL;
}

so_module *so_find_module(const char *name_or_basename) {
  if (!name_or_basename) return NULL;
  const char *q = strrchr(name_or_basename, '/');
  q = q ? q + 1 : name_or_basename;
  for (so_module *m = so_list; m; m = m->next) {
    const char *mb = strrchr(m->name, '/');
    mb = mb ? mb + 1 : m->name;
    if (strcmp(mb, q) == 0 || strcmp(m->name, name_or_basename) == 0)
      return m;
  }
  return NULL;
}

int so_is_module(void *ptr) {
  if (!ptr) return 0;
  for (so_module *m = so_list; m; m = m->next)
    if (m == (so_module *)ptr) return 1;
  return 0;
}

so_module *so_find_module_by_addr(const void *addr) {
  const uintptr_t a = (uintptr_t)addr;
  for (so_module *m = so_list; m; m = m->next) {
    const uintptr_t base = (uintptr_t)m->load_virtbase;
    if (a >= base && a < base + m->load_size) return m;
  }
  return NULL;
}

int so_dump_maps(char *buf, size_t cap) {
  if (!buf || cap == 0) return 0;
  size_t off = 0;
  for (so_module *m = so_list; m; m = m->next) {
    uintptr_t s = (uintptr_t)m->load_virtbase;
    uintptr_t e = s + m->load_size;
    int n = snprintf(buf + off, cap - off,
                     "%012lx-%012lx r-xp 00000000 00:00 0          %s\n",
                     (unsigned long)s, (unsigned long)e, m->name[0] ? m->name : "module");
    if (n < 0 || (size_t)n >= cap - off) break;
    off += (size_t)n;
  }
  buf[off < cap ? off : cap - 1] = '\0';
  return (int)off;
}

static uintptr_t so_resolve_symbol(so_module *mod, DynLibFunction *funcs, int num_funcs, const char *name) {
  for (int k = 0; k < num_funcs; k++) {
    if (strcmp(name, funcs[k].symbol) == 0)
      return funcs[k].func;
  }
  for (so_module *m = so_list; m; m = m->next) {
    if (m == mod) continue;
    const uintptr_t addr = so_lookup_export(m, name);
    if (addr) return addr;
  }
  return 0;
}

int so_last_missing_count(void) { return g_last_missing; }

int so_resolve(so_module *mod, DynLibFunction *funcs, int num_funcs, int taint_missing_imports) {
  int missing = 0;
  g_last_missing = 0;
  for (int i = 0; i < mod->elf_hdr->e_shnum; i++) {
    char *sh_name = mod->shstrtab + mod->sec_hdr[i].sh_name;
    if (strcmp(sh_name, ".rela.dyn") == 0 || strcmp(sh_name, ".rela.plt") == 0) {
      Elf64_Rela *rels = (Elf64_Rela *)((uintptr_t)mod->load_base + mod->sec_hdr[i].sh_addr);
      int n = (int)(mod->sec_hdr[i].sh_size / sizeof(Elf64_Rela));
      for (int j = 0; j < n; j++) {
        uintptr_t *ptr = (uintptr_t *)((uintptr_t)mod->load_base + rels[j].r_offset);
        Elf64_Sym *sym = &mod->syms[ELF64_R_SYM(rels[j].r_info)];
        int type = ELF64_R_TYPE(rels[j].r_info);
        if (type == R_AARCH64_ABS64 || type == R_AARCH64_GLOB_DAT || type == R_AARCH64_JUMP_SLOT) {
          if (sym->st_shndx == SHN_UNDEF) {
            char *name = mod->dynstrtab + sym->st_name;
            uintptr_t addr = so_resolve_symbol(mod, funcs, num_funcs, name);
            if (addr) {
              *ptr = addr + rels[j].r_addend;
            } else {
              missing++;
              LOGW("loader", "%s: unresolved import: %s", mod->name, name);
              if (taint_missing_imports) *ptr = rels[j].r_offset;
            }
          }
        }
      }
    }
  }
  g_last_missing = missing;
  if (missing) LOGW("loader", "%s: %d unresolved imports", mod->name, missing);
  return 0;
}

void so_execute_init_array(so_module *mod) {
  if (!mod || mod->init_done) return;
  LOGI("init", ">>> enter init_array for %s (%d ctors)", mod->name, mod->init_array_count);
  if (mod->init_array_off && mod->init_array_count > 0) {
    int (**init_array)(void) = (void *)((uintptr_t)mod->load_virtbase + mod->init_array_off);
    for (int j = 0; j < mod->init_array_count; j++) {
      uintptr_t fn = (uintptr_t)init_array[j];
      if (fn == 0 || fn == (uintptr_t)-1) continue;
      init_array[j]();
    }
  }
  mod->init_done = 1;
  LOGI("init", "%s: ctors done (%d ctors)", mod->name, mod->init_array_count);
}

uintptr_t so_find_addr(so_module *mod, const char *symbol) {
  for (int i = 0; i < mod->num_syms; i++) {
    char *name = mod->dynstrtab + mod->syms[i].st_name;
    if (strcmp(name, symbol) == 0)
      return (uintptr_t)mod->load_base + mod->syms[i].st_value;
  }
  fatal_error("Could not find symbol: %s", symbol);
  return 0;
}

uintptr_t so_try_find_addr_rx(so_module *mod, const char *symbol) {
  for (int i = 0; i < mod->num_syms; i++) {
    char *name = mod->dynstrtab + mod->syms[i].st_name;
    if (strcmp(name, symbol) == 0)
      return (uintptr_t)mod->load_virtbase + mod->syms[i].st_value;
  }
  return 0;
}

uintptr_t so_find_addr_rx(so_module *mod, const char *symbol) {
  const uintptr_t addr = so_try_find_addr_rx(mod, symbol);
  if (!addr) fatal_error("Could not find symbol: %s", symbol);
  return addr;
}

DynLibFunction *so_find_import(DynLibFunction *funcs, int num_funcs, const char *name) {
  for (int i = 0; i < num_funcs; ++i)
    if (!strcmp(funcs[i].symbol, name)) return &funcs[i];
  return NULL;
}

int so_unload(so_module *mod) {
  if (!mod->load_base) return -1;
  if (mod->so_base) so_free_temp(mod);
  for (int i = 0; i < mod->phnum; i++) {
    const Elf64_Phdr *p = &mod->phdr[i];
    if (p->p_type != PT_LOAD || !(p->p_flags & PF_X)) continue;
    const u64 seg_start = ((u64)mod->load_virtbase + p->p_vaddr) & ~0xFFFull;
    const u64 seg_end = ALIGN_MEM((u64)mod->load_virtbase + p->p_vaddr + p->p_memsz, 0x1000);
    svcSetProcessMemoryPermission(envGetOwnProcessHandle(), seg_start, seg_end - seg_start, Perm_Rw);
  }
  svcUnmapProcessCodeMemory(envGetOwnProcessHandle(), (u64)mod->load_virtbase, (u64)mod->load_base, mod->load_size);
  virtmemLock();
  virtmemRemoveReservation(mod->load_memrv);
  virtmemUnlock();
  if (so_list == mod) so_list = mod->next;
  else {
    for (so_module *m = so_list; m; m = m->next) {
      if (m->next == mod) { m->next = mod->next; break; }
    }
  }
  return 0;
}

struct so_dl_phdr_info {
  Elf64_Addr dlpi_addr;
  const char *dlpi_name;
  const Elf64_Phdr *dlpi_phdr;
  Elf64_Half dlpi_phnum;
};

int so_dl_iterate_phdr(int (*callback)(void *info, size_t size, void *data), void *data) {
  static volatile int phdr_cnt = 0;
  if (__atomic_fetch_add(&phdr_cnt, 1, __ATOMIC_RELAXED) < 8) {
    LOGI("dl", "dl_iterate_phdr() called");
  }
  int ret = 0;
  for (so_module *mod = so_list; mod; mod = mod->next) {
    struct so_dl_phdr_info info;
    info.dlpi_addr  = (Elf64_Addr)mod->load_virtbase;
    info.dlpi_name  = mod->name;
    info.dlpi_phdr  = mod->phdr;
    info.dlpi_phnum = (Elf64_Half)mod->phnum;
    ret = callback(&info, sizeof(info), data);
    if (ret) break;
  }
  return ret;
}

int so_patch_code(void *dst, const void *src, size_t len) {
  uintptr_t start = (uintptr_t)dst & ~0xFFFull;
  size_t maplen = ((((uintptr_t)dst + len) - start) + 0xFFF) & ~0xFFFull;
  size_t off = (uintptr_t)dst - start;
  virtmemLock();
  void *alias = virtmemFindAslr(maplen, 0);
  VirtmemReservation *rv = alias ? virtmemAddReservation(alias, maplen) : NULL;
  virtmemUnlock();
  if (!alias) return -1;
  Result rc = svcMapProcessMemory(alias, envGetOwnProcessHandle(), (u64)start, maplen);
  if (R_FAILED(rc)) {
    virtmemLock(); if (rv) virtmemRemoveReservation(rv); virtmemUnlock();
    return -2;
  }
  memcpy((uint8_t *)alias + off, src, len);
  svcUnmapProcessMemory(alias, envGetOwnProcessHandle(), (u64)start, maplen);
  virtmemLock(); if (rv) virtmemRemoveReservation(rv); virtmemUnlock();
  armDCacheFlush(dst, len);
  armICacheInvalidate(dst, len);
  return 0;
}

int so_count_exports(so_module *mod) {
  if (!mod || !mod->syms) return 0;
  int c = 0;
  for (int i = 0; i < mod->num_syms; i++) {
    if (mod->syms[i].st_shndx != SHN_UNDEF && ELF64_ST_BIND(mod->syms[i].st_info) != STB_LOCAL)
      c++;
  }
  return c;
}
