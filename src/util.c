#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L

#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

void *kp_malloc(size_t size)
{
    void *ptr = malloc(size == 0 ? 1 : size);

    if (ptr == NULL)
        kp_die("out of memory");
    return ptr;
}

void *kp_calloc(size_t count, size_t size)
{
    void *ptr = calloc(count == 0 ? 1 : count, size == 0 ? 1 : size);

    if (ptr == NULL)
        kp_die("out of memory");
    return ptr;
}

void *kp_realloc(void *ptr, size_t size)
{
    void *result = realloc(ptr, size == 0 ? 1 : size);

    if (result == NULL)
        kp_die("out of memory");
    return result;
}

char *kp_strdup(const char *s)
{
    size_t len;
    char *copy;

    if (s == NULL)
        return NULL;
    len = strlen(s);
    copy = kp_malloc(len + 1U);
    memcpy(copy, s, len + 1U);
    return copy;
}

char *kp_strndup(const char *s, size_t n)
{
    size_t len = 0U;
    char *copy;

    if (s == NULL)
        return NULL;
    while (len < n && s[len] != '\0')
        len++;
    copy = kp_malloc(len + 1U);
    memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

_Noreturn void kp_die(const char *fmt, ...)
{
    va_list ap;

    fflush(stdout);
    fprintf(stderr, "kpm: error: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

/* -- KpStr ---------------------------------------------------------------- */

void kp_str_init(KpStr *s)
{
    s->data = NULL;
    s->len = 0U;
    s->cap = 0U;
}

void kp_str_free(KpStr *s)
{
    free(s->data);
    s->data = NULL;
    s->len = 0U;
    s->cap = 0U;
}

void kp_str_clear(KpStr *s)
{
    s->len = 0U;
    if (s->data != NULL)
        s->data[0] = '\0';
}

static void kp_str_reserve(KpStr *s, size_t additional)
{
    size_t needed = s->len + additional + 1U;
    size_t cap;

    if (needed <= s->cap)
        return;
    cap = s->cap == 0U ? 64U : s->cap;
    while (cap < needed) {
        if (cap > SIZE_MAX / 2U)
            kp_die("string is too long");
        cap *= 2U;
    }
    s->data = kp_realloc(s->data, cap);
    s->cap = cap;
}

void kp_str_append(KpStr *s, const char *data, size_t len)
{
    if (len == 0U)
        return;
    kp_str_reserve(s, len);
    memcpy(s->data + s->len, data, len);
    s->len += len;
    s->data[s->len] = '\0';
}

void kp_str_puts(KpStr *s, const char *text)
{
    kp_str_append(s, text, strlen(text));
}

void kp_str_putc(KpStr *s, char c)
{
    kp_str_append(s, &c, 1U);
}

void kp_str_printf(KpStr *s, const char *fmt, ...)
{
    va_list ap;
    va_list copy;
    int needed;

    va_start(ap, fmt);
    va_copy(copy, ap);
    needed = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (needed < 0) {
        va_end(ap);
        kp_die("formatting failed");
    }
    kp_str_reserve(s, (size_t)needed);
    vsnprintf(s->data + s->len, (size_t)needed + 1U, fmt, ap);
    va_end(ap);
    s->len += (size_t)needed;
}

char *kp_str_take(KpStr *s)
{
    char *result = s->data;

    if (result == NULL)
        result = kp_strdup("");
    s->data = NULL;
    s->len = 0U;
    s->cap = 0U;
    return result;
}

/* -- KpStrVec ------------------------------------------------------------- */

void kp_strvec_init(KpStrVec *vec)
{
    vec->items = NULL;
    vec->len = 0U;
    vec->cap = 0U;
}

void kp_strvec_push_owned(KpStrVec *vec, char *value)
{
    if (vec->len == vec->cap) {
        vec->cap = vec->cap == 0U ? 8U : vec->cap * 2U;
        vec->items = kp_realloc(vec->items, vec->cap * sizeof(*vec->items));
    }
    vec->items[vec->len++] = value;
}

void kp_strvec_push(KpStrVec *vec, const char *value)
{
    kp_strvec_push_owned(vec, kp_strdup(value));
}

bool kp_strvec_contains(const KpStrVec *vec, const char *value)
{
    for (size_t i = 0U; i < vec->len; i++) {
        if (strcmp(vec->items[i], value) == 0)
            return true;
    }
    return false;
}

static int compare_strings(const void *a, const void *b)
{
    const char *const *left = a;
    const char *const *right = b;

    return strcmp(*left, *right);
}

void kp_strvec_sort(KpStrVec *vec)
{
    if (vec->len > 1U)
        qsort(vec->items, vec->len, sizeof(*vec->items), compare_strings);
}

void kp_strvec_free(KpStrVec *vec)
{
    for (size_t i = 0U; i < vec->len; i++)
        free(vec->items[i]);
    free(vec->items);
    vec->items = NULL;
    vec->len = 0U;
    vec->cap = 0U;
}

/* -- KpKvVec -------------------------------------------------------------- */

void kp_kvvec_init(KpKvVec *vec)
{
    vec->items = NULL;
    vec->len = 0U;
    vec->cap = 0U;
}

void kp_kvvec_put(KpKvVec *vec, const char *key, const char *value)
{
    for (size_t i = 0U; i < vec->len; i++) {
        if (strcmp(vec->items[i].key, key) == 0) {
            free(vec->items[i].value);
            vec->items[i].value = kp_strdup(value);
            return;
        }
    }
    if (vec->len == vec->cap) {
        vec->cap = vec->cap == 0U ? 8U : vec->cap * 2U;
        vec->items = kp_realloc(vec->items, vec->cap * sizeof(*vec->items));
    }
    vec->items[vec->len].key = kp_strdup(key);
    vec->items[vec->len].value = kp_strdup(value);
    vec->len++;
}

const char *kp_kvvec_get(const KpKvVec *vec, const char *key)
{
    for (size_t i = 0U; i < vec->len; i++) {
        if (strcmp(vec->items[i].key, key) == 0)
            return vec->items[i].value;
    }
    return NULL;
}

static int compare_kv(const void *a, const void *b)
{
    const KpKv *left = a;
    const KpKv *right = b;

    return strcmp(left->key, right->key);
}

void kp_kvvec_sort(KpKvVec *vec)
{
    if (vec->len > 1U)
        qsort(vec->items, vec->len, sizeof(*vec->items), compare_kv);
}

void kp_kvvec_free(KpKvVec *vec)
{
    for (size_t i = 0U; i < vec->len; i++) {
        free(vec->items[i].key);
        free(vec->items[i].value);
    }
    free(vec->items);
    vec->items = NULL;
    vec->len = 0U;
    vec->cap = 0U;
}

/* -- Strings and paths ---------------------------------------------------- */

char *kp_trim_owned(char *s)
{
    size_t start = 0U;
    size_t end;
    size_t len;

    while (s[start] != '\0' && isspace((unsigned char)s[start]))
        start++;
    end = strlen(s);
    while (end > start && isspace((unsigned char)s[end - 1U]))
        end--;
    len = end - start;
    if (start > 0U)
        memmove(s, s + start, len);
    s[len] = '\0';
    return s;
}

bool kp_is_safe_relpath(const char *path)
{
    const char *p;

    if (path == NULL || path[0] == '\0' || path[0] == '/')
        return false;
    p = path;
    while (*p != '\0') {
        const char *end = strchr(p, '/');
        size_t len = end == NULL ? strlen(p) : (size_t)(end - p);

        if (len == 0U || (len == 1U && p[0] == '.') ||
            (len == 2U && p[0] == '.' && p[1] == '.'))
            return false;
        for (size_t i = 0U; i < len; i++) {
            if (p[i] == '\\')
                return false;
        }
        if (end == NULL)
            break;
        p = end + 1U;
    }
    return true;
}

char *kp_path_join(const char *a, const char *b)
{
    KpStr out;

    if (a == NULL || a[0] == '\0')
        return kp_strdup(b);
    if (b == NULL || b[0] == '\0')
        return kp_strdup(a);
    if (b[0] == '/')
        return kp_strdup(b);
    kp_str_init(&out);
    kp_str_puts(&out, a);
    if (out.len > 0U && out.data[out.len - 1U] != '/')
        kp_str_putc(&out, '/');
    kp_str_puts(&out, b);
    return kp_str_take(&out);
}

char *kp_getcwd(void)
{
    size_t cap = 256U;
    char *buffer = kp_malloc(cap);

    for (;;) {
        if (getcwd(buffer, cap) != NULL)
            return buffer;
        if (errno != ERANGE)
            kp_die("cannot determine current directory: %s", strerror(errno));
        cap *= 2U;
        buffer = kp_realloc(buffer, cap);
    }
}

char *kp_realpath_owned(const char *path)
{
    char *result = realpath(path, NULL);

    return result;
}

char *kp_dirname_owned(const char *path)
{
    char *copy = kp_strdup(path);
    char *slash = strrchr(copy, '/');

    if (slash == NULL)
        return kp_strdup(".");
    if (slash == copy)
        return kp_strdup("/");
    *slash = '\0';
    return copy;
}

bool kp_path_exists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0;
}

bool kp_path_is_dir(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* -- Files ---------------------------------------------------------------- */

int kp_read_file(const char *path, char **data, size_t *len)
{
    FILE *fp;
    char *buffer = NULL;
    size_t used = 0U;
    size_t cap = 4096U;

    fp = fopen(path, "rb");
    if (fp == NULL)
        return -1;
    buffer = kp_malloc(cap);
    for (;;) {
        size_t available = cap - used - 1U;
        size_t got;

        if (available == 0U) {
            if (cap > SIZE_MAX / 2U) {
                fclose(fp);
                free(buffer);
                errno = EOVERFLOW;
                return -1;
            }
            cap *= 2U;
            buffer = kp_realloc(buffer, cap);
            available = cap - used - 1U;
        }
        got = fread(buffer + used, 1U, available, fp);
        used += got;
        if (got < available) {
            if (ferror(fp)) {
                int saved = errno;
                fclose(fp);
                free(buffer);
                errno = saved;
                return -1;
            }
            break;
        }
    }
    fclose(fp);
    buffer[used] = '\0';
    *data = buffer;
    if (len != NULL)
        *len = used;
    return 0;
}

int kp_write_file(const char *path, const char *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    size_t offset = 0U;

    if (fd < 0)
        return -1;
    while (offset < len) {
        ssize_t written = write(fd, data + offset, len - offset);

        if (written < 0) {
            if (errno == EINTR)
                continue;
            {
                int saved = errno;
                close(fd);
                errno = saved;
            }
            return -1;
        }
        offset += (size_t)written;
    }
    if (close(fd) != 0)
        return -1;
    return 0;
}

int kp_write_file_atomic(const char *path, const char *data, size_t len)
{
    char *tmp;
    KpStr name;
    int rc;

    kp_str_init(&name);
    kp_str_printf(&name, "%s.tmp.%ld", path, (long)getpid());
    tmp = kp_str_take(&name);
    rc = kp_write_file(tmp, data, len);
    if (rc == 0 && rename(tmp, path) != 0)
        rc = -1;
    if (rc != 0) {
        int saved = errno;
        unlink(tmp);
        free(tmp);
        errno = saved;
        return -1;
    }
    free(tmp);
    return 0;
}

int kp_mkdir_p(const char *path)
{
    char *copy = kp_strdup(path);
    char *p;
    size_t len = strlen(copy);

    if (len > 1U && copy[len - 1U] == '/')
        copy[len - 1U] = '\0';
    for (p = copy + 1; *p != '\0'; p++) {
        if (*p != '/')
            continue;
        *p = '\0';
        if (mkdir(copy, 0755) != 0 && errno != EEXIST) {
            int saved = errno;
            free(copy);
            errno = saved;
            return -1;
        }
        *p = '/';
    }
    if (mkdir(copy, 0755) != 0 && errno != EEXIST) {
        int saved = errno;
        free(copy);
        errno = saved;
        return -1;
    }
    free(copy);
    return 0;
}

int kp_rm_rf(const char *path)
{
    struct stat st;

    if (lstat(path, &st) != 0) {
        if (errno == ENOENT)
            return 0;
        return -1;
    }
    if (!S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode))
        return unlink(path);
    {
        DIR *dir = opendir(path);
        struct dirent *entry;

        if (dir == NULL)
            return -1;
        while ((entry = readdir(dir)) != NULL) {
            char *child;
            int rc;

            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0)
                continue;
            child = kp_path_join(path, entry->d_name);
            rc = kp_rm_rf(child);
            free(child);
            if (rc != 0) {
                int saved = errno;
                closedir(dir);
                errno = saved;
                return -1;
            }
        }
        closedir(dir);
    }
    return rmdir(path);
}

int kp_copy_file(const char *src, const char *dst)
{
    int in;
    int out;
    unsigned char buffer[65536];
    int result = 0;

    in = open(src, O_RDONLY);
    if (in < 0)
        return -1;
    out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        int saved = errno;
        close(in);
        errno = saved;
        return -1;
    }
    for (;;) {
        ssize_t got = read(in, buffer, sizeof(buffer));
        ssize_t offset = 0;

        if (got < 0) {
            if (errno == EINTR)
                continue;
            result = -1;
            break;
        }
        if (got == 0)
            break;
        while (offset < got) {
            ssize_t written = write(out, buffer + offset, (size_t)(got - offset));

            if (written < 0) {
                if (errno == EINTR)
                    continue;
                result = -1;
                break;
            }
            offset += written;
        }
        if (result != 0)
            break;
    }
    if (result != 0) {
        int saved = errno;
        close(in);
        close(out);
        errno = saved;
        return -1;
    }
    if (close(in) != 0)
        result = -1;
    if (close(out) != 0)
        result = -1;
    return result;
}

/* -- Processes ------------------------------------------------------------ */

int kp_run(const char *cwd, char *const argv[], const KpKv *extra_env,
           size_t extra_env_count, char **out)
{
    int pipe_fds[2] = {-1, -1};
    pid_t pid;
    int status = 0;
    KpStr captured;
    int rc;

    kp_str_init(&captured);
    if (out != NULL && pipe(pipe_fds) != 0)
        return -1;
    fflush(NULL);
    pid = fork();
    if (pid < 0) {
        if (pipe_fds[0] >= 0) {
            close(pipe_fds[0]);
            close(pipe_fds[1]);
        }
        return -1;
    }
    if (pid == 0) {
        if (cwd != NULL && chdir(cwd) != 0) {
            fprintf(stderr, "kpm: cannot enter %s: %s\n", cwd, strerror(errno));
            _exit(127);
        }
        for (size_t i = 0U; i < extra_env_count; i++) {
            if (setenv(extra_env[i].key, extra_env[i].value, 1) != 0) {
                fprintf(stderr, "kpm: cannot set environment %s\n", extra_env[i].key);
                _exit(127);
            }
        }
        if (out != NULL) {
            close(pipe_fds[0]);
            if (dup2(pipe_fds[1], STDOUT_FILENO) < 0)
                _exit(127);
            close(pipe_fds[1]);
        }
        execvp(argv[0], argv);
        fprintf(stderr, "kpm: cannot execute %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    if (out != NULL) {
        char buffer[4096];

        close(pipe_fds[1]);
        for (;;) {
            ssize_t got = read(pipe_fds[0], buffer, sizeof(buffer));

            if (got < 0) {
                if (errno == EINTR)
                    continue;
                close(pipe_fds[0]);
                waitpid(pid, &status, 0);
                kp_str_free(&captured);
                return -1;
            }
            if (got == 0)
                break;
            kp_str_append(&captured, buffer, (size_t)got);
        }
        close(pipe_fds[0]);
        *out = kp_str_take(&captured);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR)
            return -1;
    }
    if (WIFEXITED(status))
        rc = WEXITSTATUS(status);
    else if (WIFSIGNALED(status))
        rc = 128 + WTERMSIG(status);
    else
        rc = 1;
    if (out == NULL)
        kp_str_free(&captured);
    return rc;
}
