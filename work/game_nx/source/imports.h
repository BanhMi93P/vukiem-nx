#ifndef VK_IMPORTS_H
#define VK_IMPORTS_H

#include <stddef.h>
#include <stdint.h>
#include "so_util.h"

extern DynLibFunction vk_imports[];
extern const int vk_imports_num;
extern volatile int g_vk_core_ready;

uintptr_t dynlib_find_export(const char *name);
void vk_resolve_imports(so_module *mod);

#endif /* VK_IMPORTS_H */
