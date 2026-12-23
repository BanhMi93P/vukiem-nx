#ifndef VK_JNI_FAKE_H
#define VK_JNI_FAKE_H

#include <stdint.h>

extern void *fake_vm;
extern void *fake_env;

void  jni_init(void);
void *jni_make_activity_object(void);
void *jni_make_asset_manager_object(void);
void *jni_make_string(const char *utf);
void *jni_make_object(const char *label);
void *jni_make_byte_array(const void *data, int len);
void *jni_make_int_array(const int32_t *data, int len);
void *jni_make_float_array(const float *data, int len);
void  jni_free_temp(void *obj);
const void *jni_pri_array_data(void *arr, int *out_len);
const char *jni_string_utf8(void *str);

#endif /* VK_JNI_FAKE_H */
