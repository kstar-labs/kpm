#ifndef KPM_UTIL_H
#define KPM_UTIL_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KPM_VERSION "0.1.0"

#ifndef KPM_DEFAULT_REGISTRY
#define KPM_DEFAULT_REGISTRY "https://cxc.net.cn/kpm"
#endif

void *kp_malloc(size_t size);
void *kp_calloc(size_t count, size_t size);
void *kp_realloc(void *ptr, size_t size);
char *kp_strdup(const char *s);
char *kp_strndup(const char *s, size_t n);

_Noreturn void kp_die(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

/* Growable string. */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} KpStr;

void kp_str_init(KpStr *s);
void kp_str_free(KpStr *s);
void kp_str_clear(KpStr *s);
void kp_str_append(KpStr *s, const char *data, size_t len);
void kp_str_puts(KpStr *s, const char *text);
void kp_str_putc(KpStr *s, char c);
void kp_str_printf(KpStr *s, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
char *kp_str_take(KpStr *s);

/* Growable vector of strings. */
typedef struct {
    char **items;
    size_t len;
    size_t cap;
} KpStrVec;

void kp_strvec_init(KpStrVec *vec);
void kp_strvec_push(KpStrVec *vec, const char *value);
void kp_strvec_push_owned(KpStrVec *vec, char *value);
bool kp_strvec_contains(const KpStrVec *vec, const char *value);
void kp_strvec_sort(KpStrVec *vec);
void kp_strvec_free(KpStrVec *vec);

/* Key/value pairs, used for target config and process environments. */
typedef struct {
    char *key;
    char *value;
} KpKv;

typedef struct {
    KpKv *items;
    size_t len;
    size_t cap;
} KpKvVec;

void kp_kvvec_init(KpKvVec *vec);
void kp_kvvec_put(KpKvVec *vec, const char *key, const char *value);
const char *kp_kvvec_get(const KpKvVec *vec, const char *key);
void kp_kvvec_sort(KpKvVec *vec);
void kp_kvvec_free(KpKvVec *vec);

/* Strings and paths. */
char *kp_trim_owned(char *s);
bool kp_is_safe_relpath(const char *path);
char *kp_path_join(const char *a, const char *b);
char *kp_getcwd(void);
char *kp_realpath_owned(const char *path);
char *kp_dirname_owned(const char *path);
bool kp_path_exists(const char *path);
bool kp_path_is_dir(const char *path);

/* File operations. Return 0 on success, -1 on failure. */
int kp_read_file(const char *path, char **data, size_t *len);
int kp_write_file(const char *path, const char *data, size_t len);
int kp_write_file_atomic(const char *path, const char *data, size_t len);
int kp_mkdir_p(const char *path);
int kp_rm_rf(const char *path);
int kp_copy_file(const char *src, const char *dst);

/* Run a child process. If out is non-NULL, stdout is captured. */
int kp_run(const char *cwd, char *const argv[], const KpKv *extra_env,
           size_t extra_env_count, char **out);

#endif /* KPM_UTIL_H */
