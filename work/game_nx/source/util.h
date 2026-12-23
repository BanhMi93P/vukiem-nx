#ifndef VK_UTIL_H
#define VK_UTIL_H

#include <stdint.h>
#include "config.h"

int debugPrintf(char *text, ...);
void debug_log_flush(void);

void install_bionic_tls(void *buf);
void vk_set_main_tls(void *buf);
void vk_reassert_main_tls(void);

static inline void *armGetTlsRw(void) {
  void *ret;
  __asm__("mrs %x[data], s3_3_c13_c0_2" : [data] "=r"(ret));
  return ret;
}

static inline void armSetTlsRw(void *addr) {
  __asm__("msr s3_3_c13_c0_2, %0" : : "r"(addr));
}

int ret0(void);
int retm1(void);

#endif /* VK_UTIL_H */
