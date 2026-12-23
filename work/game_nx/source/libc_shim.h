#ifndef VK_LIBC_SHIM_H
#define VK_LIBC_SHIM_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <pthread.h>
#include <time.h>

extern uint8_t fake_sF[3][0x100];
extern FILE *fake_stdin_ptr;
extern FILE *fake_stdout_ptr;
extern FILE *fake_stderr_ptr;
extern const char *z_ctype_ptr;
extern uint64_t __stack_chk_guard_fake;

void nx_sd_flush(void);
int  libc_is_dir_fd(int fd);
int  libc_is_write_fd(int fd);
int  libc_is_savedb_fd(int fd);

/* Log / system */
int  __android_log_print_fake(int prio, const char *tag, const char *fmt, ...);
void __android_log_assert_fake(const char *cond, const char *tag, const char *fmt, ...);
void android_set_abort_message_fake(const char *msg);
void __stack_chk_fail_fake(void);
int  __cxa_atexit_fake(void (*fn)(void *), void *arg, void *dso);
void __cxa_finalize_fake(void *dso);
int  __register_atfork_fake(void);
int  __system_property_get_fake(const char *name, char *value);
unsigned long getauxval_fake(unsigned long type);
long syscall_fake(long number, ...);
int64_t vk_linux_svc_dispatch(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2,
                              uint64_t a3, uint64_t a4, uint64_t a5);
long sysconf_fake(int name);
int  getentropy_fake(void *buf, size_t len);
int  clock_gettime_fake(int bionic_clk, struct timespec *tp);

/* Fortify */
void *__memcpy_chk_fake(void *dst, const void *src, size_t n, size_t dstlen);
void *__memmove_chk_fake(void *dst, const void *src, size_t n, size_t dstlen);
void *__memset_chk_fake(void *dst, int c, size_t n, size_t dstlen);
char *__strcat_chk_fake(char *dst, const char *src, size_t dstlen);
char *__strchr_chk_fake(const char *s, int c, size_t slen);
char *__strcpy_chk_fake(char *dst, const char *src, size_t dstlen);
size_t __strlen_chk_fake(const char *s, size_t slen);
char *__strncpy_chk_fake(char *dst, const char *src, size_t n, size_t dstlen);
char *__strncpy_chk2_fake(char *dst, const char *src, size_t n, size_t dstlen, size_t srclen);
char *__strrchr_chk_fake(const char *s, int c, size_t slen);
int   __vsnprintf_chk_fake(char *s, size_t maxlen, int flag, size_t slen, const char *fmt, va_list va);
int   __vsprintf_chk_fake(char *s, int flag, size_t slen, const char *fmt, va_list va);
long  __read_chk_fake(int fd, void *buf, size_t count, size_t buflen);
size_t __fread_chk_fake(void *ptr, size_t size, size_t n, FILE *stream, size_t buflen);
size_t __fwrite_chk_fake(const void *ptr, size_t size, size_t n, FILE *stream, size_t buflen);
void  __FD_SET_chk_fake(int fd, void *set, size_t setlen);
void  __FD_CLR_chk_fake(int fd, void *set, size_t setlen);
int   __FD_ISSET_chk_fake(int fd, const void *set, size_t setlen);

/* Stdio & POSIX IO */
FILE *fopen_fake(const char *path, const char *mode);
FILE *freopen_fake(const char *path, const char *mode, FILE *f);
int   fclose_fake(FILE *f);
size_t fread_fake(void *ptr, size_t size, size_t n, FILE *f);
size_t fwrite_fake(const void *ptr, size_t size, size_t n, FILE *f);
int   fprintf_fake(FILE *f, const char *fmt, ...);
int   vfprintf_fake(FILE *f, const char *fmt, va_list va);
int   fputc_fake(int c, FILE *f);
int   fputs_fake(const char *s, FILE *f);
int   fgetc_fake(FILE *f);
char *fgets_fake(char *s, int n, FILE *f);
int   getc_fake(FILE *f);
int   ungetc_fake(int c, FILE *f);
int   fflush_fake(FILE *f);
int   feof_fake(FILE *f);
int   ferror_fake(FILE *f);
int   fileno_fake(FILE *f);
int   fseek_fake(FILE *f, long off, int whence);
long  ftell_fake(FILE *f);
char *tmpnam_fake(char *s);

int   open_fake(const char *path, int flags, ...);
long  read_fake(int fd, void *buf, size_t count);
long  write_fake(int fd, const void *buf, size_t count);
int   close_fake(int fd);
long  pread_impl(int fd, void *buf, size_t n, long off);
long  pwrite_impl(int fd, const void *buf, size_t n, long off);
long  z_lseek(int fd, long off, int whence);
int   rename_fake(const char *oldp, const char *newp);
int   remove_fake(const char *path);
int   unlink_fake(const char *path);
int   mkdir_fake(const char *path, unsigned mode);
int   rmdir_fake(const char *path);
int   access_impl(const char *path, int mode);
void *opendir_fake(const char *path);
void *readdir_fake(void *dirp);
int   stat_fake(const char *path, void *st);
int   fstat_fake(int fd, void *st);
int   lstat_fake(const char *path, void *st);
char *realpath_fake(const char *path, char *resolved);
char *getcwd_fake(char *buf, size_t size);
char *getenv_fake(const char *name);
int   getpwuid_r_fake(int uid, void *pwd, char *buf, size_t buflen, void **result);

/* Memory */
int   posix_memalign_fake(void **out, size_t align, size_t size);
void *mmap_fake(void *addr, size_t length, int prot, int flags, int fd, long offset);
int   munmap_fake(void *addr, size_t length);
int   mprotect_fake(void *addr, size_t len, int prot);
void *mremap_fake(void *old_addr, size_t old_sz, size_t new_sz, int flags, ...);
int   madvise_fake(void *addr, size_t len, int advice);

/* Pthread */
int   pthread_create_fake(pthread_t *thread, const void *bionic_attr, void *entry, void *arg);
int   pthread_detach_fake(pthread_t thread);
void  pthread_exit_fake(void *retval);
int   pthread_join_fake(pthread_t thread, void **retval);
int   pthread_mutex_init_fake(pthread_mutex_t **uid, const int *attr);
int   pthread_mutex_destroy_fake(pthread_mutex_t **uid);
int   pthread_mutex_lock_fake(pthread_mutex_t **uid);
int   pthread_mutex_trylock_fake(pthread_mutex_t **uid);
int   pthread_mutex_unlock_fake(pthread_mutex_t **uid);
int   pthread_mutexattr_init_fake(int *a);
int   pthread_mutexattr_settype_fake(int *a, int t);
int   pthread_cond_init_fake(pthread_cond_t **cnd, const int *attr);
int   pthread_cond_destroy_fake(pthread_cond_t **cnd);
int   pthread_cond_broadcast_fake(pthread_cond_t **cnd);
int   pthread_cond_signal_fake(pthread_cond_t **cnd);
int   pthread_cond_wait_fake(pthread_cond_t **cnd, pthread_mutex_t **mtx);
int   pthread_cond_timedwait_fake(pthread_cond_t **cnd, pthread_mutex_t **mtx, const struct timespec *t);
int   pthread_rwlock_init_fake(void **rw, const void *attr);
int   pthread_rwlock_destroy_fake(void **rw);
int   pthread_rwlock_rdlock_fake(void **rw);
int   pthread_rwlock_wrlock_fake(void **rw);
int   pthread_rwlock_unlock_fake(void **rw);
int   pthread_once_fake(volatile int *once, void (*init)(void));
int   pthread_attr_init_fake(void *a);
int   pthread_attr_destroy_fake(void *a);
int   pthread_attr_setdetachstate_fake(void *a, int s);
int   pthread_attr_setstacksize_fake(void *a, size_t s);
int   pthread_key_create_fake(unsigned *key, void (*dtor)(void *));
int   pthread_key_delete_fake(unsigned key);
void *pthread_getspecific_fake(unsigned key);
int   pthread_setspecific_fake(unsigned key, const void *value);
int   pthread_sigmask_fake(int how, const void *set, void *old);

/* Misc / Locale / Safe string */
void *newlocale_fake(int mask, const char *locale, void *base);
void  freelocale_fake(void *loc);
void *uselocale_fake(void *loc);
int   z_isdigit_l(int c, void *l);
int   z_islower_l(int c, void *l);
int   z_isupper_l(int c, void *l);
int   z_isxdigit_l(int c, void *l);
int   z_iswlower_l(int wc, void *l);
size_t strftime_l_fake(char *s, size_t max, const char *fmt, const void *tm, void *loc);
long double strtold_l_fake(const char *s, char **end, void *loc);
long long strtoll_l_fake(const char *s, char **end, int base, void *loc);
unsigned long long strtoull_l_fake(const char *s, char **end, int base, void *loc);
size_t z_mbsnrtowcs(wchar_t *dst, const char **src, size_t nms, size_t len, void *ps);
size_t z_wcsnrtombs(char *dst, const wchar_t **src, size_t nwc, size_t len, void *ps);
int   z_strcmp(const char *a, const char *b);
int   z_strncmp(const char *a, const char *b, size_t n);
int   z_strcasecmp(const char *a, const char *b);
int   z_strncasecmp(const char *a, const char *b, size_t n);
char *z_strstr(const char *h, const char *n);
char *z_strchr(const char *s, int c);
char *z_strrchr(const char *s, int c);
size_t z_strlen(const char *s);
char *z_basename(const char *path);
void *z_memrchr(const void *s, int c, size_t n);
int   strerror_r_fake(int err, char *buf, size_t len);
void  sincosf_fake(float x, float *s, float *c);

#endif /* VK_LIBC_SHIM_H */
