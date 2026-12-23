#ifndef VK_CRASH_HANDLER_H
#define VK_CRASH_HANDLER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void vk_crash_set_nro_base(uintptr_t base, size_t size);
int  crash_resolve_module(uintptr_t addr, char *name_out, size_t name_cap, uintptr_t *base_out);

#ifdef __cplusplus
}
#endif

#endif /* VK_CRASH_HANDLER_H */
