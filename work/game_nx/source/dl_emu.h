#ifndef VK_DL_EMU_H
#define VK_DL_EMU_H

#include "so_util.h"

void *dlopen_fake(const char *filename, int flags);
void *dlsym_fake(void *handle, const char *symbol);
int   dlclose_fake(void *handle);
char *dlerror_fake(void);

/* Hook called from main.c to allow on-demand loading into the pre-reserved SO arena. */
void vk_dl_set_arena_loader(int (*loader_fn)(const char *basename, so_module **out_mod));

#endif /* VK_DL_EMU_H */
