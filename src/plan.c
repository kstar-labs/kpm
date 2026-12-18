#define _POSIX_C_SOURCE 200809L

#include "plan.h"

#include "commands.h"
#include "model.h"
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static bool plan_ends_with(const char *text, const char *suffix)
{
    size_t text_len = strlen(text);
    size_t suffix_len = strlen(suffix);

    return text_len >= suffix_len &&
           strcmp(text + text_len - suffix_len, suffix) == 0;
}

static bool plan_is_source(const char *path)
{
    return plan_ends_with(path, ".c") || plan_ends_with(path, ".S") ||
           plan_ends_with(path, ".s");
}

static void plan_collect_sources(const char *workspace_root,
                                 const char *relative, KpStrVec *sources)
{
    char *full = kp_path_join(workspace_root, relative);
    struct stat st;

    if (stat(full, &st) != 0)
        kp_die("cannot stat build source '%s': %s", full, strerror(errno));
    if (S_ISREG(st.st_mode)) {
        if (plan_is_source(relative) &&
            !kp_strvec_contains(sources, relative))
            kp_strvec_push(sources, relative);
    } else if (S_ISDIR(st.st_mode)) {
        DIR *dir = opendir(full);
        struct dirent *entry;

        if (dir == NULL)
            kp_die("cannot open source directory '%s': %s", full,
                   strerror(errno));
        while ((entry = readdir(dir)) != NULL) {
            char *child;

            if (strcmp(entry->d_name, ".") == 0 ||
                strcmp(entry->d_name, "..") == 0 ||
                entry->d_name[0] == '.' ||
                strcmp(entry->d_name, "build") == 0)
                continue;
            child = kp_path_join(relative, entry->d_name);
            plan_collect_sources(workspace_root, child, sources);
            free(child);
        }
        closedir(dir);
    } else {
        kp_die("build source '%s' is neither a file nor a directory", full);
    }
    free(full);
}

static char *plan_object_path(const char *group, const char *source)
{
    KpStr path;

    kp_str_init(&path);
    kp_str_puts(&path, "build/obj/");
    kp_str_puts(&path, group);
    kp_str_putc(&path, '/');
    kp_str_puts(&path, source);
    kp_str_puts(&path, ".o");
    return kp_str_take(&path);
}

static char *plan_elf_path(const char *output)
{
    KpStr path;

    kp_str_init(&path);
    if (plan_ends_with(output, ".bin")) {
        kp_str_append(&path, output, strlen(output) - 4U);
    } else {
        kp_str_puts(&path, output);
    }
    kp_str_puts(&path, ".elf");
    return kp_str_take(&path);
}

static int plan_find_package(const KpLock *lock, const char *name)
{
    for (size_t i = 0U; i < lock->package_count; i++) {
        if (strcmp(lock->packages[i].name, name) == 0)
            return (int)i;
    }
    return -1;
}

static void plan_push_include(KpStrVec *args, const char *path)
{
    KpStr flag;

    kp_str_init(&flag);
    kp_str_puts(&flag, "-I");
    kp_str_puts(&flag, path);
    kp_strvec_push_owned(args, kp_str_take(&flag));
}

static void plan_add_package(const KpWorkspace *workspace, const KpLock *lock,
                             const char *name, bool *visited,
                             KpStrVec *cflags, KpStrVec *includes)
{
    int index = plan_find_package(lock, name);
    const KpLockPackage *package;

    if (index < 0)
        kp_die("compile group dependency '%s' is not in kpm.lock", name);
    if (visited[(size_t)index])
        return;
    visited[(size_t)index] = true;
    package = &lock->packages[(size_t)index];
    for (size_t i = 0U; i < package->build_cflags.len; i++)
        kp_strvec_push(cflags, package->build_cflags.items[i]);
    for (size_t i = 0U; i < package->include.len; i++) {
        char *package_dir = kp_path_join(workspace->vendor_abs,
                                         package->name);
        char *path = kp_path_join(package_dir, package->include.items[i]);

        plan_push_include(includes, path);
        free(package_dir);
        free(path);
    }
    for (size_t i = 0U; i < lock->dependency_count; i++) {
        if (strcmp(lock->dependencies[i].package, name) == 0)
            plan_add_package(workspace, lock, lock->dependencies[i].name,
                             visited, cflags, includes);
    }
}

static bool plan_arg_safe(const char *arg)
{
    if (arg[0] == '\0')
        return false;
    for (const unsigned char *p = (const unsigned char *)arg; *p != '\0'; p++) {
        if (!(isalnum(*p) || strchr("_@%+=:,./-", (int)*p) != NULL))
            return false;
    }
    return true;
}

static void plan_print_argument(const char *arg)
{
    if (plan_arg_safe(arg)) {
        fputs(arg, stdout);
        return;
    }
    putchar('\'');
    for (const char *p = arg; *p != '\0'; p++) {
        if (*p == '\'')
            fputs("'\\''", stdout);
        else
            putchar(*p);
    }
    putchar('\'');
}

static void plan_print_command(const KpStrVec *args)
{
    for (size_t i = 0U; i < args->len; i++) {
        if (i != 0U)
            putchar(' ');
        plan_print_argument(args->items[i]);
    }
    putchar('\n');
}

static void plan_group_sources(const KpWorkspace *workspace,
                               const KpCompileGroup *group, KpStrVec *sources)
{
    for (size_t i = 0U; i < group->sources.len; i++)
        plan_collect_sources(workspace->root, group->sources.items[i], sources);
    kp_strvec_sort(sources);
    if (sources->len == 0U)
        kp_die("compile group '%s' has no source files", group->name);
}

static void plan_print_compile_group(const KpWorkspace *workspace,
                                     const KpLock *lock,
                                     const KpTarget *target,
                                     const KpCompileGroup *group)
{
    bool *visited = kp_calloc(lock->package_count, sizeof(*visited));
    KpStrVec sources;
    KpStrVec cflags;
    KpStrVec includes;
    KpStrVec args;

    kp_strvec_init(&sources);
    kp_strvec_init(&cflags);
    kp_strvec_init(&includes);
    kp_strvec_init(&args);
    plan_group_sources(workspace, group, &sources);
    for (size_t i = 0U; i < group->deps.len; i++)
        plan_add_package(workspace, lock, group->deps.items[i], visited,
                         &cflags, &includes);
    printf("# kpm plan: compile group %s\n", group->name);
    for (size_t i = 0U; i < sources.len; i++) {
        char *object = plan_object_path(group->name, sources.items[i]);

        kp_strvec_free(&args);
        kp_strvec_init(&args);
        kp_strvec_push(&args, target->toolchain_cc);
        for (size_t j = 0U; j < target->cflags.len; j++)
            kp_strvec_push(&args, target->cflags.items[j]);
        for (size_t j = 0U; j < cflags.len; j++)
            kp_strvec_push(&args, cflags.items[j]);
        for (size_t j = 0U; j < group->cflags.len; j++)
            kp_strvec_push(&args, group->cflags.items[j]);
        for (size_t j = 0U; j < group->include.len; j++)
            plan_push_include(&args, group->include.items[j]);
        for (size_t j = 0U; j < includes.len; j++)
            kp_strvec_push(&args, includes.items[j]);
        kp_strvec_push(&args, "-c");
        kp_strvec_push(&args, sources.items[i]);
        kp_strvec_push(&args, "-o");
        kp_strvec_push(&args, object);
        plan_print_command(&args);
        free(object);
    }
    free(visited);
    kp_strvec_free(&sources);
    kp_strvec_free(&cflags);
    kp_strvec_free(&includes);
    kp_strvec_free(&args);
}

static const KpCompileGroup *plan_find_group(const KpTarget *target,
                                             const char *name)
{
    for (size_t i = 0U; i < target->compile_group_count; i++) {
        if (strcmp(target->compile_groups[i].name, name) == 0)
            return &target->compile_groups[i];
    }
    return NULL;
}

static void plan_print_link_target(const KpWorkspace *workspace,
                                   const KpTarget *target,
                                   const KpLinkTarget *link,
                                   const char *prelude)
{
    char *elf = NULL;
    KpStrVec args;

    kp_strvec_init(&args);
    if (strcmp(link->format, "binary") == 0)
        elf = plan_elf_path(link->output);
    else
        elf = kp_strdup(link->output);
    if (link->linker_script != NULL) {
        char *script_path = kp_path_join(workspace->root,
                                         link->linker_script);

        if (!kp_path_exists(script_path))
            kp_die("link target '%s' linker script '%s' does not exist",
                   link->name, link->linker_script);
        free(script_path);
    }
    printf("# kpm plan: link target %s\n", link->name);
    kp_strvec_push(&args, target->toolchain_cc);
    if (prelude != NULL) {
        KpStr flag;

        kp_str_init(&flag);
        kp_str_puts(&flag, "-Wl,-T,");
        kp_str_puts(&flag, prelude);
        kp_strvec_push_owned(&args, kp_str_take(&flag));
    }
    for (size_t i = 0U; i < target->ldflags.len; i++)
        kp_strvec_push(&args, target->ldflags.items[i]);
    for (size_t i = 0U; i < link->ldflags.len; i++)
        kp_strvec_push(&args, link->ldflags.items[i]);
    if (link->linker_script != NULL) {
        KpStr flag;

        kp_str_init(&flag);
        kp_str_puts(&flag, "-Wl,-T,");
        kp_str_puts(&flag, link->linker_script);
        kp_strvec_push_owned(&args, kp_str_take(&flag));
    }
    kp_strvec_push(&args, "-o");
    kp_strvec_push(&args, elf);
    for (size_t i = 0U; i < link->inputs.len; i++) {
        const KpCompileGroup *group = plan_find_group(target,
                                                      link->inputs.items[i]);
        KpStrVec sources;

        if (group == NULL)
            kp_die("link target '%s' references unknown compile group '%s'",
                   link->name, link->inputs.items[i]);
        kp_strvec_init(&sources);
        plan_group_sources(workspace, group, &sources);
        for (size_t j = 0U; j < sources.len; j++) {
            char *object = plan_object_path(group->name, sources.items[j]);

            kp_strvec_push_owned(&args, object);
        }
        kp_strvec_free(&sources);
    }
    plan_print_command(&args);
    if (strcmp(link->format, "binary") == 0) {
        KpStrVec copy;

        kp_strvec_init(&copy);
        kp_strvec_push(&copy, target->toolchain_objcopy);
        kp_strvec_push(&copy, "-O");
        kp_strvec_push(&copy, "binary");
        kp_strvec_push(&copy, elf);
        kp_strvec_push(&copy, link->output);
        plan_print_command(&copy);
        kp_strvec_free(&copy);
    }
    kp_strvec_free(&args);
    free(elf);
}

int kp_cmd_plan(const KpWorkspace *workspace, const char *target_name)
{
    const KpTarget *target = kp_select_target(workspace, target_name);
    KpLock lock;
    char *prelude;

    kp_load_verified_lock(workspace, &lock);
    if (target->compile_group_count == 0U ||
        target->link_target_count == 0U) {
        kp_lock_free(&lock);
        kp_die("target '%s' has no [[compile_group]] / [[link_target]] plan",
               target->name);
    }
    printf("# kpm plan: target %s\n", target->name);
    prelude = kp_write_linker_prelude(workspace, &lock);
    for (size_t i = 0U; i < target->compile_group_count; i++)
        plan_print_compile_group(workspace, &lock, target,
                                 &target->compile_groups[i]);
    for (size_t i = 0U; i < target->link_target_count; i++)
        plan_print_link_target(workspace, target,
                               &target->link_targets[i], prelude);
    free(prelude);
    kp_lock_free(&lock);
    return 0;
}
