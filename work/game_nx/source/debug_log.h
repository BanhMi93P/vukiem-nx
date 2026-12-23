#ifndef VK_DEBUG_LOG_H
#define VK_DEBUG_LOG_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  VK_LOG_INFO = 0,
  VK_LOG_WARN,
  VK_LOG_ERROR,
  VK_LOG_FATAL
} VkLogLevel;

void vk_log_init(const char *root, int verbose, int use_nxlink);
void vk_log_write(VkLogLevel lvl, const char *mod, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#define LOGI(mod, ...) vk_log_write(VK_LOG_INFO,  mod, __VA_ARGS__)
#define LOGW(mod, ...) vk_log_write(VK_LOG_WARN,  mod, __VA_ARGS__)
#define LOGE(mod, ...) vk_log_write(VK_LOG_ERROR, mod, __VA_ARGS__)
#define LOGF(mod, ...) vk_log_write(VK_LOG_FATAL, mod, __VA_ARGS__)

void vk_log_shutdown_ok(void);
void vk_log_dump_ring(void *file_ptr);
size_t vk_log_dump_ring_buf(char *out, size_t cap);
const char *vk_log_dir(void);
const char *vk_log_path(void);
uint64_t vk_log_uptime_ms(void);

#ifdef __cplusplus
}
#endif

#endif /* VK_DEBUG_LOG_H */
