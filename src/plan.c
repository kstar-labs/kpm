#define _POSIX_C_SOURCE 200809L

#include "plan.h"

#include "commands.h"
#include "model.h"
#include "sha256.h"
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    KpStrVec args;
    KpStrVec inputs;
    char *output;
    char *depfile;
    char *label;
} PlanAction;

typedef struct {
    const KpWorkspace *workspace;
    const KpLock *lock;
    const KpTarget *target;
    bool execute;
    const char *prelude;
    size_t executed;
    size_t skipped;
} PlanRun;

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

static void plan_group_sources(const KpWorkspace *workspace,
                               const KpCompileGroup *group, KpStrVec *sources)
{
    for (size_t i = 0U; i < group->sources.len; i++)
        plan_collect_sources(workspace->root, group->sources.items[i], sources);
    kp_strvec_sort(sources);
    if (sources->len == 0U)
        kp_die("compile group '%s' has no source files", group->name);
}

static char *plan_object_path(const char *target, const char *group,
                              const char *source)
{
    KpStr path;

    kp_str_init(&path);
    kp_str_puts(&path, "build/obj/");
    kp_str_puts(&path, target);
    kp_str_putc(&path, '/');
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

static const KpCompileProfile *plan_find_profile(const KpTarget *target,
                                                 const char *name)
{
    for (size_t i = 0U; i < target->compile_profile_count; i++) {
        if (strcmp(target->compile_profiles[i].name, name) == 0)
            return &target->compile_profiles[i];
    }
    return NULL;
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

static const KpArchive *plan_find_archive(const KpTarget *target,
                                          const char *name)
{
    for (size_t i = 0U; i < target->archive_count; i++) {
        if (strcmp(target->archives[i].name, name) == 0)
            return &target->archives[i];
    }
    return NULL;
}

static int plan_find_group_index(const KpTarget *target, const char *name)
{
    for (size_t i = 0U; i < target->compile_group_count; i++) {
        if (strcmp(target->compile_groups[i].name, name) == 0)
            return (int)i;
    }
    return -1;
}

static int plan_find_archive_index(const KpTarget *target, const char *name)
{
    for (size_t i = 0U; i < target->archive_count; i++) {
        if (strcmp(target->archives[i].name, name) == 0)
            return (int)i;
    }
    return -1;
}

static int plan_find_link_index(const KpTarget *target, const char *name)
{
    for (size_t i = 0U; i < target->link_target_count; i++) {
        if (strcmp(target->link_targets[i].name, name) == 0)
            return (int)i;
    }
    return -1;
}

static int plan_find_package(const KpLock *lock, const char *name)
{
    for (size_t i = 0U; i < lock->package_count; i++) {
        if (strcmp(lock->packages[i].name, name) == 0)
            return (int)i;
    }
    return -1;
}

static char *plan_expand(const KpTarget *target, const char *text)
{
    KpStr out;
    const char *p = text;

    kp_str_init(&out);
    while (*p != '\0') {
        if (p[0] == '$' && p[1] == '$') {
            kp_str_putc(&out, '$');
            p += 2U;
        } else if (p[0] == '$' && (p[1] == '(' || p[1] == '{')) {
            char close = p[1] == '(' ? ')' : '}';
            const char *end = strchr(p + 2U, close);
            const char *value;
            char *name;

            if (end == NULL || end == p + 2U)
                kp_die("invalid build variable reference in '%s'", text);
            name = kp_strndup(p + 2U, (size_t)(end - (p + 2U)));
            value = kp_kvvec_get(&target->config, name);
            if (value == NULL)
                kp_die("undefined build variable '%s' in '%s'", name, text);
            kp_str_puts(&out, value);
            free(name);
            p = end + 1U;
        } else {
            kp_str_putc(&out, *p);
            p++;
        }
    }
    return kp_str_take(&out);
}

static void plan_push_expanded(const KpTarget *target, KpStrVec *args,
                               const char *text)
{
    kp_strvec_push_owned(args, plan_expand(target, text));
}

static void plan_push_include(const KpTarget *target, KpStrVec *args,
                              const char *path)
{
    char *expanded = plan_expand(target, path);
    KpStr flag;

    kp_str_init(&flag);
    kp_str_puts(&flag, "-I");
    kp_str_puts(&flag, expanded);
    kp_strvec_push_owned(args, kp_str_take(&flag));
    free(expanded);
}

static void plan_add_package(const KpWorkspace *workspace, const KpLock *lock,
                             const KpTarget *target, const char *name,
                             bool *visited, KpStrVec *cflags,
                             KpStrVec *includes, KpStrVec *sources)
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
        plan_push_expanded(target, cflags, package->build_cflags.items[i]);
    for (size_t i = 0U; i < package->include.len; i++) {
        char *package_dir = kp_path_join(workspace->vendor_abs,
                                         package->name);
        char *path = kp_path_join(package_dir, package->include.items[i]);

        plan_push_include(target, includes, path);
        free(package_dir);
        free(path);
    }
    for (size_t i = 0U; i < package->build_sources.len; i++) {
        KpStr source;

        kp_str_init(&source);
        kp_str_puts(&source, workspace->vendor_rel);
        kp_str_putc(&source, '/');
        kp_str_puts(&source, package->name);
        kp_str_putc(&source, '/');
        kp_str_puts(&source, package->build_sources.items[i]);
        kp_strvec_push_owned(sources, kp_str_take(&source));
    }
    for (size_t i = 0U; i < lock->dependency_count; i++) {
        if (strcmp(lock->dependencies[i].package, name) == 0)
            plan_add_package(workspace, lock, target,
                             lock->dependencies[i].name, visited, cflags,
                             includes, sources);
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

static void plan_action_init(PlanAction *action)
{
    memset(action, 0, sizeof(*action));
    kp_strvec_init(&action->args);
    kp_strvec_init(&action->inputs);
}

static void plan_action_free(PlanAction *action)
{
    kp_strvec_free(&action->args);
    kp_strvec_free(&action->inputs);
    free(action->output);
    free(action->depfile);
    free(action->label);
    memset(action, 0, sizeof(*action));
}

static void plan_action_add_input(PlanAction *action, const char *path)
{
    if (!kp_strvec_contains(&action->inputs, path))
        kp_strvec_push(&action->inputs, path);
}

static char *plan_join_root(const KpWorkspace *workspace, const char *path)
{
    return kp_path_join(workspace->root, path);
}

static bool plan_stat(const KpWorkspace *workspace, const char *path,
                      struct stat *st)
{
    char *full = plan_join_root(workspace, path);
    bool ok = stat(full, st) == 0;

    free(full);
    return ok;
}

static bool plan_mtime_newer(const struct stat *input,
                             const struct stat *output)
{
    if (input->st_mtim.tv_sec != output->st_mtim.tv_sec)
        return input->st_mtim.tv_sec > output->st_mtim.tv_sec;
    return input->st_mtim.tv_nsec > output->st_mtim.tv_nsec;
}

static void plan_ensure_parent(const KpWorkspace *workspace, const char *path)
{
    char *full = plan_join_root(workspace, path);
    char *dir = kp_dirname_owned(full);

    if (kp_mkdir_p(dir) != 0)
        kp_die("cannot create build directory '%s': %s", dir,
               strerror(errno));
    free(full);
    free(dir);
}

static char *plan_signature_path(const char *output)
{
    KpStr path;

    kp_str_init(&path);
    kp_str_puts(&path, output);
    kp_str_puts(&path, ".kpm-cmd");
    return kp_str_take(&path);
}

static void plan_action_signature(const PlanAction *action, char out[65])
{
    KpStr buffer;

    kp_str_init(&buffer);
    for (size_t i = 0U; i < action->args.len; i++) {
        kp_str_puts(&buffer, action->args.items[i]);
        kp_str_putc(&buffer, '\0');
    }
    for (size_t i = 0U; i < action->inputs.len; i++) {
        kp_str_puts(&buffer, action->inputs.items[i]);
        kp_str_putc(&buffer, '\0');
    }
    if (action->output != NULL) {
        kp_str_puts(&buffer, action->output);
        kp_str_putc(&buffer, '\0');
    }
    if (action->depfile != NULL) {
        kp_str_puts(&buffer, action->depfile);
        kp_str_putc(&buffer, '\0');
    }
    kp_sha256_hex(buffer.data, buffer.len, out);
    kp_str_free(&buffer);
}

static bool plan_depfile_uptodate(const KpWorkspace *workspace,
                                  const PlanAction *action,
                                  const struct stat *output_stat)
{
    char *path = plan_join_root(workspace, action->depfile);
    char *data = NULL;
    size_t length = 0U;
    KpStr line;
    const char *colon;
    const char *p;
    bool fresh = true;

    if (kp_read_file(path, &data, &length) != 0) {
        free(path);
        return false;
    }
    free(path);
    kp_str_init(&line);
    for (size_t i = 0U; i < length; i++) {
        if (data[i] == '\\' && i + 1U < length && data[i + 1U] == '\n') {
            i++;
            continue;
        }
        if (data[i] == '\\' && i + 2U < length && data[i + 1U] == '\r' &&
            data[i + 2U] == '\n') {
            i += 2U;
            continue;
        }
        if (data[i] == '\n')
            break;
        kp_str_putc(&line, data[i]);
    }
    free(data);
    if (line.data == NULL || line.len == 0U) {
        kp_str_free(&line);
        return false;
    }
    colon = strchr(line.data, ':');
    if (colon == NULL) {
        kp_str_free(&line);
        return false;
    }
    p = colon + 1;
    while (*p != '\0') {
        KpStr token;
        char *dep_path;
        struct stat st;

        while (*p == ' ' || *p == '\t' || *p == '\r')
            p++;
        if (*p == '\0')
            break;
        kp_str_init(&token);
        while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\r') {
            if (*p == '\\' && p[1] != '\0') {
                p++;
                kp_str_putc(&token, *p);
                p++;
            } else {
                kp_str_putc(&token, *p);
                p++;
            }
        }
        if (token.len == 0U) {
            kp_str_free(&token);
            continue;
        }
        dep_path = plan_join_root(workspace, token.data);
        if (stat(dep_path, &st) != 0 ||
            plan_mtime_newer(&st, output_stat))
            fresh = false;
        free(dep_path);
        kp_str_free(&token);
        if (!fresh)
            break;
    }
    kp_str_free(&line);
    return fresh;
}

static char *plan_action_depfile(const PlanAction *action)
{
    bool depfile = false;
    const char *mf = NULL;

    for (size_t i = 0U; i < action->args.len; i++) {
        const char *arg = action->args.items[i];

        if (strcmp(arg, "-MMD") == 0 || strcmp(arg, "-MD") == 0)
            depfile = true;
        else if (strcmp(arg, "-MF") == 0 && i + 1U < action->args.len) {
            depfile = true;
            mf = action->args.items[++i];
        }
    }
    if (!depfile)
        return NULL;
    if (mf != NULL)
        return kp_strdup(mf);
    if (plan_ends_with(action->output, ".o")) {
        KpStr path;

        kp_str_init(&path);
        kp_str_append(&path, action->output, strlen(action->output) - 2U);
        kp_str_puts(&path, ".d");
        return kp_str_take(&path);
    }
    return NULL;
}

static bool plan_action_uptodate(const KpWorkspace *workspace,
                                 const PlanAction *action, const char *digest)
{
    struct stat output_stat;
    char *signature_path;
    char *signature_data = NULL;
    size_t signature_length = 0U;
    bool uptodate = true;

    if (!plan_stat(workspace, action->output, &output_stat))
        return false;
    signature_path = plan_join_root(workspace,
                                    action->output);
    {
        KpStr p;

        kp_str_init(&p);
        kp_str_puts(&p, signature_path);
        kp_str_puts(&p, ".kpm-cmd");
        free(signature_path);
        signature_path = kp_str_take(&p);
    }
    if (kp_read_file(signature_path, &signature_data,
                     &signature_length) != 0) {
        free(signature_path);
        return false;
    }
    free(signature_path);
    if (signature_length < 64U ||
        strncmp(signature_data, digest, 64U) != 0)
        uptodate = false;
    free(signature_data);
    if (!uptodate)
        return false;
    for (size_t i = 0U; i < action->inputs.len; i++) {
        struct stat input_stat;

        if (!plan_stat(workspace, action->inputs.items[i], &input_stat) ||
            plan_mtime_newer(&input_stat, &output_stat))
            return false;
    }
    if (action->depfile != NULL &&
        !plan_depfile_uptodate(workspace, action, &output_stat))
        return false;
    return true;
}

static int plan_run_action(PlanRun *run, PlanAction *action)
{
    char digest[65];
    char **argv;
    char *output_path;
    char *signature_path;
    int rc;

    plan_action_signature(action, digest);
    if (plan_action_uptodate(run->workspace, action, digest)) {
        run->skipped++;
        return 0;
    }
    plan_ensure_parent(run->workspace, action->output);
    if (action->depfile != NULL)
        plan_ensure_parent(run->workspace, action->depfile);
    output_path = plan_join_root(run->workspace, action->output);
    signature_path = plan_signature_path(action->output);
    {
        char *full = plan_join_root(run->workspace, signature_path);

        (void)unlink(full);
        free(full);
    }
    (void)unlink(output_path);
    free(output_path);
    if (action->depfile != NULL) {
        char *dep_path = plan_join_root(run->workspace, action->depfile);

        (void)unlink(dep_path);
        free(dep_path);
    }
    if (action->label != NULL)
        printf("kpm: %s\n", action->label);
    argv = kp_calloc(action->args.len + 1U, sizeof(*argv));
    for (size_t i = 0U; i < action->args.len; i++)
        argv[i] = action->args.items[i];
    rc = kp_run(run->workspace->root, argv, NULL, 0U, NULL);
    free(argv);
    if (rc != 0) {
        free(signature_path);
        return rc;
    }
    {
        char data[66];
        char *full = plan_join_root(run->workspace, signature_path);

        snprintf(data, sizeof(data), "%s\n", digest);
        if (kp_write_file_atomic(full, data, strlen(data)) != 0)
            kp_die("cannot write build signature '%s': %s", full,
                   strerror(errno));
        free(full);
    }
    free(signature_path);
    run->executed++;
    return 0;
}

static int plan_emit_action(PlanRun *run, PlanAction *action)
{
    if (!run->execute) {
        plan_print_command(&action->args);
        return 0;
    }
    return plan_run_action(run, action);
}

static void plan_add_group_package_sources(PlanRun *run,
                                           const KpCompileGroup *group,
                                           KpStrVec *sources)
{
    bool *visited = kp_calloc(run->lock->package_count, sizeof(*visited));
    KpStrVec cflags;
    KpStrVec includes;

    kp_strvec_init(&cflags);
    kp_strvec_init(&includes);
    for (size_t i = 0U; i < group->deps.len; i++)
        plan_add_package(run->workspace, run->lock, run->target,
                         group->deps.items[i], visited, &cflags, &includes,
                         sources);
    kp_strvec_free(&cflags);
    kp_strvec_free(&includes);
    free(visited);
}

static void plan_collect_group_sources(PlanRun *run,
                                       const KpCompileGroup *group,
                                       KpStrVec *sources)
{
    plan_group_sources(run->workspace, group, sources);
    plan_add_group_package_sources(run, group, sources);
}

static void plan_add_group_objects(PlanRun *run,
                                   const KpCompileGroup *group,
                                   PlanAction *action, bool as_inputs)
{
    KpStrVec sources;

    kp_strvec_init(&sources);
    plan_collect_group_sources(run, group, &sources);
    for (size_t i = 0U; i < sources.len; i++) {
        char *object = plan_object_path(run->target->name, group->name,
                                        sources.items[i]);

        kp_strvec_push_owned(&action->args, object);
        if (as_inputs)
            plan_action_add_input(action, object);
    }
    kp_strvec_free(&sources);
}

static int plan_emit_compile_group(PlanRun *run, const KpCompileGroup *group)
{
    const KpCompileProfile *profile = NULL;
    bool *visited = kp_calloc(run->lock->package_count, sizeof(*visited));
    KpStrVec sources;
    KpStrVec package_sources;
    KpStrVec cflags;
    KpStrVec includes;
    int rc = 0;

    if (group->profile != NULL && group->profile[0] != '\0')
        profile = plan_find_profile(run->target, group->profile);
    if (group->profile != NULL && profile == NULL)
        kp_die("compile group '%s' references unknown profile '%s'",
               group->name, group->profile);
    kp_strvec_init(&sources);
    kp_strvec_init(&package_sources);
    kp_strvec_init(&cflags);
    kp_strvec_init(&includes);
    plan_group_sources(run->workspace, group, &sources);
    for (size_t i = 0U; i < group->deps.len; i++)
        plan_add_package(run->workspace, run->lock, run->target,
                         group->deps.items[i], visited, &cflags, &includes,
                         &package_sources);
    for (size_t i = 0U; i < package_sources.len; i++)
        kp_strvec_push(&sources, package_sources.items[i]);
    if (!run->execute)
        printf("# kpm plan: compile group %s\n", group->name);
    for (size_t i = 0U; i < sources.len; i++) {
        PlanAction action;
        KpStr label;
        char *object = plan_object_path(run->target->name, group->name,
                                        sources.items[i]);

        plan_action_init(&action);
        kp_strvec_push(&action.args, run->target->toolchain_cc);
        if (profile != NULL) {
            for (size_t j = 0U; j < profile->cflags.len; j++)
                plan_push_expanded(run->target, &action.args,
                                   profile->cflags.items[j]);
        }
        for (size_t j = 0U; j < cflags.len; j++)
            kp_strvec_push(&action.args, cflags.items[j]);
        for (size_t j = 0U; j < group->cflags.len; j++)
            plan_push_expanded(run->target, &action.args,
                               group->cflags.items[j]);
        for (size_t j = 0U; j < group->include.len; j++)
            plan_push_include(run->target, &action.args,
                              group->include.items[j]);
        if (profile != NULL) {
            for (size_t j = 0U; j < profile->include.len; j++)
                plan_push_include(run->target, &action.args,
                                  profile->include.items[j]);
        }
        for (size_t j = 0U; j < includes.len; j++)
            kp_strvec_push(&action.args, includes.items[j]);
        kp_strvec_push(&action.args, "-c");
        kp_strvec_push(&action.args, sources.items[i]);
        kp_strvec_push(&action.args, "-o");
        kp_strvec_push(&action.args, object);
        action.output = object;
        plan_action_add_input(&action, sources.items[i]);
        for (size_t j = 0U; j < group->needs.len; j++) {
            int link = plan_find_link_index(run->target,
                                            group->needs.items[j]);

            if (link < 0)
                kp_die("compile group '%s' needs unknown link target '%s'",
                       group->name, group->needs.items[j]);
            plan_action_add_input(&action,
                                  run->target->link_targets[link].output);
        }
        action.depfile = plan_action_depfile(&action);
        kp_str_init(&label);
        kp_str_puts(&label, "compile ");
        kp_str_puts(&label, sources.items[i]);
        action.label = kp_str_take(&label);
        rc = plan_emit_action(run, &action);
        plan_action_free(&action);
        if (rc != 0)
            break;
    }
    free(visited);
    kp_strvec_free(&sources);
    kp_strvec_free(&cflags);
    kp_strvec_free(&includes);
    return rc;
}

static int plan_emit_archive(PlanRun *run, const KpArchive *archive)
{
    PlanAction action;
    KpStr label;
    int rc;

    plan_action_init(&action);
    kp_strvec_push(&action.args, run->target->toolchain_ar);
    kp_strvec_push(&action.args, "rcs");
    kp_strvec_push(&action.args, archive->output);
    for (size_t i = 0U; i < archive->inputs.len; i++) {
        const KpCompileGroup *group =
            plan_find_group(run->target, archive->inputs.items[i]);

        if (group == NULL)
            kp_die("archive '%s' references unknown compile group '%s'",
                   archive->name, archive->inputs.items[i]);
        plan_add_group_objects(run, group, &action, true);
    }
    action.output = kp_strdup(archive->output);
    kp_str_init(&label);
    kp_str_puts(&label, "archive ");
    kp_str_puts(&label, archive->output);
    action.label = kp_str_take(&label);
    if (!run->execute)
        printf("# kpm plan: archive %s\n", archive->name);
    rc = plan_emit_action(run, &action);
    plan_action_free(&action);
    return rc;
}

static void plan_add_lock_ld_inputs(PlanRun *run, PlanAction *action)
{
    for (size_t i = 0U; i < run->lock->artifact_count; i++) {
        const KpLockArtifact *artifact = &run->lock->artifacts[i];
        char *package_dir;
        char *path;

        if (!plan_ends_with(artifact->path, ".ld"))
            continue;
        package_dir = kp_path_join(run->workspace->vendor_abs,
                                   artifact->package);
        path = kp_path_join(package_dir, artifact->path);
        plan_action_add_input(action, path);
        free(package_dir);
        free(path);
    }
}

static int plan_emit_link_target(PlanRun *run, const KpLinkTarget *link)
{
    PlanAction action;
    char *elf;
    KpStr label;
    int rc = 0;

    plan_action_init(&action);
    if (strcmp(link->format, "binary") == 0)
        elf = plan_elf_path(link->output);
    else
        elf = kp_strdup(link->output);
    if (link->linker_script != NULL) {
        char *script_path = kp_path_join(run->workspace->root,
                                         link->linker_script);

        if (!kp_path_exists(script_path))
            kp_die("link target '%s' linker script '%s' does not exist",
                   link->name, link->linker_script);
        free(script_path);
        plan_action_add_input(&action, link->linker_script);
    }
    if (!run->execute)
        printf("# kpm plan: link target %s\n", link->name);
    kp_strvec_push(&action.args, run->target->toolchain_cc);
    if (run->prelude != NULL) {
        KpStr flag;

        kp_str_init(&flag);
        kp_str_puts(&flag, "-Wl,-T,");
        kp_str_puts(&flag, run->prelude);
        kp_strvec_push_owned(&action.args, kp_str_take(&flag));
        plan_action_add_input(&action, run->prelude);
    }
    for (size_t i = 0U; i < link->ldflags.len; i++)
        plan_push_expanded(run->target, &action.args,
                           link->ldflags.items[i]);
    if (link->linker_script != NULL) {
        KpStr flag;

        kp_str_init(&flag);
        kp_str_puts(&flag, "-Wl,-T,");
        kp_str_puts(&flag, link->linker_script);
        kp_strvec_push_owned(&action.args, kp_str_take(&flag));
    }
    plan_add_lock_ld_inputs(run, &action);
    kp_strvec_push(&action.args, "-o");
    kp_strvec_push(&action.args, elf);
    action.output = kp_strdup(elf);
    for (size_t i = 0U; i < link->inputs.len; i++) {
        const char *input = link->inputs.items[i];
        const KpCompileGroup *group;
        const KpArchive *archive;

        if (input[0] == '-') {
            plan_push_expanded(run->target, &action.args, input);
            continue;
        }
        group = plan_find_group(run->target, input);
        if (group != NULL) {
            plan_add_group_objects(run, group, &action, true);
            continue;
        }
        archive = plan_find_archive(run->target, input);
        if (archive != NULL) {
            kp_strvec_push(&action.args, archive->output);
            plan_action_add_input(&action, archive->output);
            continue;
        }
        kp_die("link target '%s' references unknown input '%s'",
               link->name, input);
    }
    kp_str_init(&label);
    kp_str_puts(&label, "link ");
    kp_str_puts(&label, elf);
    action.label = kp_str_take(&label);
    rc = plan_emit_action(run, &action);
    plan_action_free(&action);
    if (rc != 0) {
        free(elf);
        return rc;
    }
    if (strcmp(link->format, "binary") == 0) {
        PlanAction copy;

        plan_action_init(&copy);
        kp_strvec_push(&copy.args, run->target->toolchain_objcopy);
        kp_strvec_push(&copy.args, "-O");
        kp_strvec_push(&copy.args, "binary");
        kp_strvec_push(&copy.args, elf);
        kp_strvec_push(&copy.args, link->output);
        copy.output = kp_strdup(link->output);
        plan_action_add_input(&copy, elf);
        kp_str_init(&label);
        kp_str_puts(&label, "objcopy ");
        kp_str_puts(&label, link->output);
        copy.label = kp_str_take(&label);
        rc = plan_emit_action(run, &copy);
        plan_action_free(&copy);
    }
    free(elf);
    return rc;
}

static bool plan_node_ready(const KpTarget *target, size_t node,
                            const bool *printed)
{
    size_t group_count = target->compile_group_count;
    size_t archive_count = target->archive_count;
    size_t archive_base = group_count;
    size_t link_base = group_count + archive_count;

    if (node < group_count) {
        const KpCompileGroup *group = &target->compile_groups[node];

        for (size_t i = 0U; i < group->needs.len; i++) {
            int link = plan_find_link_index(target, group->needs.items[i]);

            if (link < 0 ||
                !printed[link_base + (size_t)link])
                return false;
        }
        return true;
    }
    if (node < link_base) {
        const KpArchive *archive = &target->archives[node - archive_base];

        for (size_t i = 0U; i < archive->inputs.len; i++) {
            int group = plan_find_group_index(target, archive->inputs.items[i]);

            if (group < 0 || !printed[(size_t)group])
                return false;
        }
        return true;
    }
    {
        const KpLinkTarget *link = &target->link_targets[node - link_base];

        for (size_t i = 0U; i < link->inputs.len; i++) {
            const char *input = link->inputs.items[i];
            int group;
            int archive;

            if (input[0] == '-')
                continue;
            group = plan_find_group_index(target, input);
            if (group >= 0) {
                if (!printed[(size_t)group])
                    return false;
                continue;
            }
            archive = plan_find_archive_index(target, input);
            if (archive < 0 || !printed[archive_base + (size_t)archive])
                return false;
        }
        return true;
    }
}

static int plan_run_graph(PlanRun *run)
{
    size_t node_count = run->target->compile_group_count +
                        run->target->archive_count +
                        run->target->link_target_count;
    size_t link_base = run->target->compile_group_count +
                       run->target->archive_count;
    bool *printed = kp_calloc(node_count, sizeof(*printed));
    size_t printed_count = 0U;
    int rc = 0;

    while (printed_count < node_count) {
        bool progress = false;

        for (size_t i = 0U; i < node_count; i++) {
            if (printed[i] || !plan_node_ready(run->target, i, printed))
                continue;
            if (i < run->target->compile_group_count)
                rc = plan_emit_compile_group(run,
                                             &run->target->compile_groups[i]);
            else if (i < link_base)
                rc = plan_emit_archive(run,
                                       &run->target->archives[i -
                                          run->target->compile_group_count]);
            else
                rc = plan_emit_link_target(run,
                                           &run->target->link_targets[i -
                                              link_base]);
            if (rc != 0) {
                free(printed);
                return rc;
            }
            printed[i] = true;
            printed_count++;
            progress = true;
        }
        if (!progress) {
            free(printed);
            kp_die("target '%s' build graph contains a dependency cycle",
                   run->target->name);
        }
    }
    free(printed);
    return 0;
}

static char *plan_object_dir(const char *target)
{
    KpStr path;

    kp_str_init(&path);
    kp_str_puts(&path, "build/obj/");
    kp_str_puts(&path, target);
    return kp_str_take(&path);
}

static size_t plan_remove_artifact(const KpWorkspace *workspace,
                                   const char *relative)
{
    char *full = plan_join_root(workspace, relative);
    size_t removed = 0U;

    if (kp_path_exists(full)) {
        if (kp_rm_rf(full) != 0)
            kp_die("cannot remove build artifact '%s': %s", full,
                   strerror(errno));
        removed = 1U;
    }
    free(full);
    return removed;
}

static size_t plan_clean_output(const KpWorkspace *workspace,
                                const char *output)
{
    size_t removed = 0U;
    char *signature = plan_signature_path(output);

    removed += plan_remove_artifact(workspace, output);
    removed += plan_remove_artifact(workspace, signature);
    free(signature);
    return removed;
}

size_t kp_plan_clean_target(const KpWorkspace *workspace,
                            const KpTarget *target)
{
    size_t removed = 0U;
    char *object_dir = plan_object_dir(target->name);

    removed += plan_remove_artifact(workspace, object_dir);
    free(object_dir);
    for (size_t i = 0U; i < target->archive_count; i++)
        removed += plan_clean_output(workspace, target->archives[i].output);
    for (size_t i = 0U; i < target->link_target_count; i++) {
        const KpLinkTarget *link = &target->link_targets[i];

        if (strcmp(link->format, "binary") == 0) {
            char *elf = plan_elf_path(link->output);

            removed += plan_clean_output(workspace, elf);
            free(elf);
        }
        removed += plan_clean_output(workspace, link->output);
    }
    return removed;
}

bool kp_target_has_plan_graph(const KpTarget *target)
{
    return target->compile_group_count != 0U &&
           target->link_target_count != 0U;
}

int kp_cmd_plan(const KpWorkspace *workspace, const char *target_name)
{
    const KpTarget *target = kp_select_target(workspace, target_name);
    KpLock lock;
    char *prelude;
    PlanRun run;

    kp_load_verified_lock(workspace, &lock);
    if (!kp_target_has_plan_graph(target)) {
        kp_lock_free(&lock);
        kp_die("target '%s' has no [[compile_group]] / [[link_target]] plan",
               target->name);
    }
    prelude = kp_write_linker_prelude(workspace, &lock);
    printf("# kpm plan: target %s\n", target->name);
    memset(&run, 0, sizeof(run));
    run.workspace = workspace;
    run.lock = &lock;
    run.target = target;
    run.execute = false;
    run.prelude = prelude;
    (void)plan_run_graph(&run);
    free(prelude);
    kp_lock_free(&lock);
    return 0;
}

int kp_plan_build_target(const KpWorkspace *workspace, const KpLock *lock,
                         const KpTarget *target)
{
    char *prelude;
    PlanRun run;
    int rc;

    if (!kp_target_has_plan_graph(target))
        kp_die("target '%s' has no [[compile_group]] / [[link_target]] plan",
               target->name);
    prelude = kp_write_linker_prelude(workspace, lock);
    memset(&run, 0, sizeof(run));
    run.workspace = workspace;
    run.lock = lock;
    run.target = target;
    run.execute = true;
    run.prelude = prelude;
    rc = plan_run_graph(&run);
    free(prelude);
    if (rc != 0)
        return rc;
    if (run.executed == 0U)
        printf("kpm: target '%s' is up to date\n", target->name);
    else
        printf("kpm: target '%s': %zu step(s) built, %zu up to date\n",
               target->name, run.executed, run.skipped);
    return 0;
}
