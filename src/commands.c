#define _POSIX_C_SOURCE 200809L

#include "commands.h"

#include "plan.h"
#include "sha256.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const KpLockTarget *find_lock_target(const KpLock *lock,
                                            const char *name)
{
    for (size_t i = 0U; i < lock->target_count; i++) {
        if (strcmp(lock->targets[i].name, name) == 0)
            return &lock->targets[i];
    }
    return NULL;
}

static const KpLockPackage *find_lock_package(const KpLock *lock,
                                              const char *name)
{
    for (size_t i = 0U; i < lock->package_count; i++) {
        if (strcmp(lock->packages[i].name, name) == 0)
            return &lock->packages[i];
    }
    return NULL;
}

static bool strvec_equal(const KpStrVec *left, const KpStrVec *right)
{
    if (left->len != right->len)
        return false;
    for (size_t i = 0U; i < left->len; i++) {
        if (strcmp(left->items[i], right->items[i]) != 0)
            return false;
    }
    return true;
}

static bool target_matches_lock(const KpTarget *target,
                                const KpLockTarget *locked)
{
    return strcmp(target->arch, locked->arch) == 0 &&
           strcmp(target->platform, locked->platform) == 0 &&
           strcmp(target->boot, locked->boot) == 0 &&
           strcmp(target->config_hash, locked->config_hash) == 0 &&
           strvec_equal(&target->cflags, &locked->cflags) &&
           strvec_equal(&target->ldflags, &locked->ldflags);
}

const KpTarget *kp_select_target(const KpWorkspace *workspace,
                                 const char *name)
{
    const char *wanted = name != NULL ? name : workspace->default_target;
    const KpTarget *target = kp_workspace_find_target(workspace, wanted);

    if (target == NULL)
        kp_die("target '%s' is not defined in the workspace", wanted);
    return target;
}

static void require_synced(const KpWorkspace *workspace, const KpLock *lock);

static void load_lock(const KpWorkspace *workspace, KpLock *lock)
{
    if (!kp_path_exists(workspace->lock_path))
        kp_die("no %s in '%s'; run kpm sync first",
               KPM_LOCK_FILE, workspace->root);
    kp_lock_load(workspace, lock);
}

void kp_load_verified_lock(const KpWorkspace *workspace, KpLock *lock)
{
    load_lock(workspace, lock);
    require_synced(workspace, lock);
}

static void require_metadata_matches_lock(const KpWorkspace *workspace,
                                          const KpLock *lock)
{
    if (strcmp(workspace->name, lock->workspace) != 0 ||
        strcmp(workspace->default_target, lock->default_target) != 0 ||
        strcmp(workspace->vendor_rel, lock->vendor) != 0)
        kp_die("workspace metadata changed since kpm.lock was written; run kpm sync --update");
    if (workspace->target_count != lock->target_count)
        kp_die("workspace targets changed since kpm.lock was written; run kpm sync --update");
    for (size_t i = 0U; i < workspace->target_count; i++) {
        const KpTarget *target = &workspace->targets[i];
        const KpLockTarget *locked = find_lock_target(lock, target->name);

        if (locked == NULL || !target_matches_lock(target, locked))
            kp_die("target '%s' changed since kpm.lock was written; run kpm sync --update",
                   target->name);
    }
    if (workspace->package_count != lock->package_count)
        kp_die("workspace packages changed since kpm.lock was written; run kpm sync --update");
    for (size_t i = 0U; i < workspace->package_count; i++) {
        const KpPackageSource *source = &workspace->packages[i];
        const KpLockPackage *locked = find_lock_package(lock, source->name);

        if (locked == NULL || strcmp(source->raw, locked->source) != 0)
            kp_die("package source for '%s' changed since kpm.lock was written; run kpm sync --update",
                   source->name);
    }
}

static void verify_vendor_artifacts(const KpWorkspace *workspace,
                                    const KpLock *lock)
{
    for (size_t i = 0U; i < lock->artifact_count; i++) {
        const KpLockArtifact *artifact = &lock->artifacts[i];
        char *package_dir = kp_path_join(workspace->vendor_abs,
                                         artifact->package);
        char *path = kp_path_join(package_dir, artifact->path);
        struct stat st;
        char digest[65];

        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
            kp_die("vendored artifact %s is missing; run kpm sync",
                   path);
        if ((uint64_t)st.st_size != artifact->size ||
            kp_sha256_file(path, digest) != 0 ||
            strcmp(digest, artifact->sha256) != 0)
            kp_die("vendored artifact %s does not match kpm.lock; run kpm sync",
                   path);
        free(package_dir);
        free(path);
    }
    for (size_t i = 0U; i < lock->package_count; i++) {
        const KpLockPackage *package = &lock->packages[i];
        char *package_dir = kp_path_join(workspace->vendor_abs, package->name);

        for (size_t j = 0U; j < package->include.len; j++) {
            char *path = kp_path_join(package_dir, package->include.items[j]);

            if (!kp_path_is_dir(path))
                kp_die("vendored include path %s is missing; run kpm sync",
                       path);
            free(path);
        }
        free(package_dir);
    }
}

static void require_synced(const KpWorkspace *workspace, const KpLock *lock)
{
    require_metadata_matches_lock(workspace, lock);
    verify_vendor_artifacts(workspace, lock);
}

static char *join_strings(const KpStrVec *items, const char *separator)
{
    KpStr out;

    kp_str_init(&out);
    for (size_t i = 0U; i < items->len; i++) {
        if (i != 0U)
            kp_str_puts(&out, separator);
        kp_str_puts(&out, items->items[i]);
    }
    return kp_str_take(&out);
}

static bool ends_with(const char *text, const char *suffix)
{
    size_t text_len = strlen(text);
    size_t suffix_len = strlen(suffix);

    return text_len >= suffix_len &&
           strcmp(text + text_len - suffix_len, suffix) == 0;
}

static bool is_build_source(const char *path)
{
    return ends_with(path, ".c") || ends_with(path, ".S") ||
           ends_with(path, ".s");
}

static void collect_build_sources(const char *workspace_root,
                                  const char *relative, KpStrVec *sources)
{
    char *full = kp_path_join(workspace_root, relative);
    struct stat st;

    if (stat(full, &st) != 0)
        kp_die("cannot stat build source '%s': %s", full, strerror(errno));
    if (S_ISREG(st.st_mode)) {
        if (is_build_source(relative) &&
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
            collect_build_sources(workspace_root, child, sources);
            free(child);
        }
        closedir(dir);
    } else {
        kp_die("build source '%s' is neither a file nor a directory", full);
    }
    free(full);
}

static char *build_object_path(const char *source)
{
    KpStr path;

    kp_str_init(&path);
    kp_str_puts(&path, "build/obj/");
    kp_str_puts(&path, source);
    kp_str_puts(&path, ".o");
    return kp_str_take(&path);
}

static char *build_elf_path(const char *output)
{
    KpStr path;

    kp_str_init(&path);
    if (ends_with(output, ".bin")) {
        kp_str_append(&path, output, strlen(output) - 4U);
    } else {
        kp_str_puts(&path, output);
    }
    kp_str_puts(&path, ".elf");
    return kp_str_take(&path);
}

static void ensure_parent_directory(const char *path)
{
    char *dir = kp_dirname_owned(path);

    if (kp_mkdir_p(dir) != 0)
        kp_die("cannot create '%s': %s", dir, strerror(errno));
    free(dir);
}

static void push_include_flag(KpStrVec *args, const char *path)
{
    KpStr flag;

    kp_str_init(&flag);
    kp_str_puts(&flag, "-I");
    kp_str_puts(&flag, path);
    kp_strvec_push_owned(args, kp_str_take(&flag));
}

static void collect_include_flags(const KpWorkspace *workspace,
                                  const KpLock *lock,
                                  const KpTarget *target, KpStrVec *args)
{
    for (size_t i = 0U; i < target->build_include.len; i++)
        push_include_flag(args, target->build_include.items[i]);
    for (size_t i = 0U; i < lock->package_count; i++) {
        const KpLockPackage *package = &lock->packages[i];
        char *package_dir = kp_path_join(workspace->vendor_abs,
                                         package->name);

        for (size_t j = 0U; j < package->include.len; j++) {
            char *path = kp_path_join(package_dir, package->include.items[j]);

            push_include_flag(args, path);
            free(path);
        }
        free(package_dir);
    }
}

static char **argv_from_vec(const KpStrVec *args)
{
    char **argv = kp_calloc(args->len + 1U, sizeof(*argv));

    for (size_t i = 0U; i < args->len; i++)
        argv[i] = args->items[i];
    argv[args->len] = NULL;
    return argv;
}

static void put_ld_quoted(KpStr *out, const char *value)
{
    kp_str_putc(out, '"');
    for (const char *cursor = value; *cursor != '\0'; cursor++) {
        if (*cursor == '\\' || *cursor == '"')
            kp_str_putc(out, '\\');
        kp_str_putc(out, *cursor);
    }
    kp_str_putc(out, '"');
}

/*
 * Linker scripts are discovered by suffix: every staged *.ld artifact makes
 * its vendored directory available through a generated SEARCH_DIR prelude.
 * The prelude is passed to target commands before their own ldflags, so a
 * payload linker script can use INCLUDE "package-fragment.ld" without
 * knowing the vendor path.
 */
char *kp_write_linker_prelude(const KpWorkspace *workspace,
                              const KpLock *lock)
{
    KpStrVec dirs;
    KpStr out;
    KpStr path;
    char *meta_dir;
    char *prelude_rel;
    char *prelude_abs;
    size_t i;

    kp_strvec_init(&dirs);
    for (i = 0U; i < lock->artifact_count; i++) {
        const KpLockArtifact *artifact = &lock->artifacts[i];
        char *package_dir;
        char *full;
        char *parent;

        if (!ends_with(artifact->path, ".ld"))
            continue;
        package_dir = kp_path_join(workspace->vendor_abs, artifact->package);
        full = kp_path_join(package_dir, artifact->path);
        parent = kp_dirname_owned(full);
        free(package_dir);
        free(full);
        if (!kp_strvec_contains(&dirs, parent))
            kp_strvec_push_owned(&dirs, parent);
        else
            free(parent);
    }
    if (dirs.len == 0U) {
        kp_strvec_free(&dirs);
        return NULL;
    }
    kp_strvec_sort(&dirs);

    kp_str_init(&out);
    kp_str_puts(&out, "/* generated by kpm; do not edit */\n");
    for (i = 0U; i < dirs.len; i++) {
        kp_str_puts(&out, "SEARCH_DIR(");
        put_ld_quoted(&out, dirs.items[i]);
        kp_str_puts(&out, ")\n");
    }

    kp_str_init(&path);
    kp_str_puts(&path, KPM_WORK_DIR "/kpm-link-prelude.ld");
    prelude_rel = kp_str_take(&path);
    prelude_abs = kp_path_join(workspace->root, prelude_rel);

    {
        char *existing = NULL;
        size_t existing_len = 0U;

        if (kp_read_file(prelude_abs, &existing, &existing_len) == 0 &&
            existing_len == out.len &&
            (out.len == 0U || memcmp(existing, out.data, out.len) == 0)) {
            free(existing);
            free(prelude_abs);
            kp_str_free(&out);
            kp_strvec_free(&dirs);
            return prelude_rel;
        }
        free(existing);
    }
    meta_dir = kp_path_join(workspace->root, KPM_WORK_DIR);
    if (kp_mkdir_p(meta_dir) != 0)
        kp_die("cannot create kpm work directory %s: %s", meta_dir,
               strerror(errno));
    if (kp_write_file_atomic(prelude_abs, out.data, out.len) != 0)
        kp_die("cannot write linker prelude %s: %s", prelude_abs,
               strerror(errno));

    free(meta_dir);
    free(prelude_abs);
    kp_str_free(&out);
    kp_strvec_free(&dirs);
    return prelude_rel;
}

static void add_environment(const KpWorkspace *workspace, const KpLock *lock,
                            const KpTarget *target, const char *linker_prelude,
                            KpKvVec *env)
{
    KpStr include_dirs;

    for (size_t i = 0U; i < target->config.len; i++)
        kp_kvvec_put(env, target->config.items[i].key,
                     target->config.items[i].value);
    kp_kvvec_put(env, "KPM_TARGET", target->name);
    kp_kvvec_put(env, "KPM_TARGET_ARCH", target->arch);
    kp_kvvec_put(env, "KPM_TARGET_PLATFORM", target->platform);
    kp_kvvec_put(env, "KPM_TARGET_BOOT", target->boot);
    kp_kvvec_put(env, "KPM_TARGET_FILE", target->source_path);
    kp_kvvec_put(env, "KPM_CONFIG_HASH", target->config_hash);
    kp_kvvec_put(env, "KPM_WORKSPACE", workspace->root);
    kp_kvvec_put(env, "KPM_LOCK", workspace->lock_path);
    kp_kvvec_put(env, "KPM_VENDOR", workspace->vendor_abs);
    {
        char *joined = join_strings(&target->cflags, " ");

        kp_kvvec_put(env, "KPM_CFLAGS", joined);
        free(joined);
    }
    {
        KpStr ldflags;
        char *joined;

        kp_str_init(&ldflags);
        if (linker_prelude != NULL) {
            kp_str_puts(&ldflags, "-Wl,-T,");
            kp_str_puts(&ldflags, linker_prelude);
            if (target->ldflags.len != 0U)
                kp_str_putc(&ldflags, ' ');
        }
        for (size_t i = 0U; i < target->ldflags.len; i++) {
            if (i != 0U)
                kp_str_putc(&ldflags, ' ');
            kp_str_puts(&ldflags, target->ldflags.items[i]);
        }
        joined = kp_str_take(&ldflags);
        kp_kvvec_put(env, "KPM_LDFLAGS", joined);
        free(joined);
        if (linker_prelude != NULL)
            kp_kvvec_put(env, "KPM_LINK_PRELUDE", linker_prelude);
    }
    kp_str_init(&include_dirs);
    for (size_t i = 0U; i < lock->package_count; i++) {
        char *package_dir = kp_path_join(workspace->vendor_abs,
                                         lock->packages[i].name);

        for (size_t j = 0U; j < lock->packages[i].include.len; j++) {
            char *path = kp_path_join(package_dir,
                                      lock->packages[i].include.items[j]);

            if (include_dirs.len != 0U)
                kp_str_putc(&include_dirs, ':');
            kp_str_puts(&include_dirs, path);
            free(path);
        }
        free(package_dir);
    }
    {
        char *joined = kp_str_take(&include_dirs);

        kp_kvvec_put(env, "KPM_INCLUDE_DIRS", joined);
        free(joined);
    }
}

/*
 * Frozen hello prototype. Do not add per-file/per-group flags here; the
 * planned model lives in docs/build-model.md and is implemented by kpm plan.
 */
static int run_builtin_build(const KpWorkspace *workspace, const KpLock *lock,
                             const KpTarget *target)
{
    KpStrVec sources;
    KpStrVec objects;
    KpStrVec include_args;
    KpStrVec args;
    char *elf = NULL;
    char *prelude = NULL;
    int rc = 1;

    kp_strvec_init(&sources);
    kp_strvec_init(&objects);
    kp_strvec_init(&include_args);
    kp_strvec_init(&args);
    for (size_t i = 0U; i < target->build_sources.len; i++)
        collect_build_sources(workspace->root, target->build_sources.items[i],
                              &sources);
    kp_strvec_sort(&sources);
    if (sources.len == 0U)
        kp_die("target '%s' has no build sources", target->name);
    collect_include_flags(workspace, lock, target, &include_args);

    for (size_t i = 0U; i < sources.len; i++) {
        char *object = build_object_path(sources.items[i]);
        char **argv;

        ensure_parent_directory(object);
        kp_strvec_free(&args);
        kp_strvec_init(&args);
        kp_strvec_push(&args, target->build_compiler);
        for (size_t j = 0U; j < target->cflags.len; j++)
            kp_strvec_push(&args, target->cflags.items[j]);
        for (size_t j = 0U; j < include_args.len; j++)
            kp_strvec_push(&args, include_args.items[j]);
        kp_strvec_push(&args, "-c");
        kp_strvec_push(&args, sources.items[i]);
        kp_strvec_push(&args, "-o");
        kp_strvec_push(&args, object);
        argv = argv_from_vec(&args);
        printf("kpm: compile %s\n", sources.items[i]);
        rc = kp_run(workspace->root, argv, NULL, 0U, NULL);
        free(argv);
        if (rc != 0) {
            free(object);
            goto done;
        }
        kp_strvec_push_owned(&objects, object);
    }

    elf = build_elf_path(target->build_output);
    ensure_parent_directory(elf);
    ensure_parent_directory(target->build_output);
    prelude = kp_write_linker_prelude(workspace, lock);
    kp_strvec_free(&args);
    kp_strvec_init(&args);
    kp_strvec_push(&args, target->build_compiler);
    if (prelude != NULL) {
        KpStr flag;

        kp_str_init(&flag);
        kp_str_puts(&flag, "-Wl,-T,");
        kp_str_puts(&flag, prelude);
        kp_strvec_push_owned(&args, kp_str_take(&flag));
    }
    for (size_t i = 0U; i < target->ldflags.len; i++)
        kp_strvec_push(&args, target->ldflags.items[i]);
    if (target->build_linker_script != NULL) {
        KpStr flag;

        kp_str_init(&flag);
        kp_str_puts(&flag, "-Wl,-T,");
        kp_str_puts(&flag, target->build_linker_script);
        kp_strvec_push_owned(&args, kp_str_take(&flag));
    }
    kp_strvec_push(&args, "-o");
    kp_strvec_push(&args, elf);
    for (size_t i = 0U; i < objects.len; i++)
        kp_strvec_push(&args, objects.items[i]);
    {
        char **argv = argv_from_vec(&args);

        printf("kpm: link %s\n", elf);
        rc = kp_run(workspace->root, argv, NULL, 0U, NULL);
        free(argv);
        if (rc != 0)
            goto done;
    }
    {
        char *argv[] = {
            target->build_objcopy, "-O", "binary", elf,
            target->build_output, NULL
        };

        printf("kpm: objcopy %s\n", target->build_output);
        rc = kp_run(workspace->root, argv, NULL, 0U, NULL);
        if (rc != 0)
            goto done;
    }
    rc = 0;

done:
    free(elf);
    free(prelude);
    kp_strvec_free(&args);
    kp_strvec_free(&include_args);
    kp_strvec_free(&objects);
    kp_strvec_free(&sources);
    return rc;
}

static int run_target_command(const KpWorkspace *workspace, const KpLock *lock,
                              const KpTarget *target, const KpStrVec *command);

static bool target_has_build(const KpTarget *target)
{
    return kp_target_has_plan_graph(target) || target->build.len != 0U ||
           target->has_build;
}

static int run_build_target(const KpWorkspace *workspace, const KpLock *lock,
                            const KpTarget *target)
{
    if (kp_target_has_plan_graph(target))
        return kp_plan_build_target(workspace, lock, target);
    if (target->build.len != 0U)
        return run_target_command(workspace, lock, target, &target->build);
    if (target->has_build)
        return run_builtin_build(workspace, lock, target);
    kp_die("target '%s' has no build command or [build] section",
           target->name);
}

static int run_target_command(const KpWorkspace *workspace, const KpLock *lock,
                              const KpTarget *target, const KpStrVec *command)
{
    char **argv = kp_calloc(command->len + 1U, sizeof(*argv));
    KpKvVec env;
    char *prelude;
    int rc;

    for (size_t i = 0U; i < command->len; i++)
        argv[i] = command->items[i];
    kp_kvvec_init(&env);
    prelude = kp_write_linker_prelude(workspace, lock);
    add_environment(workspace, lock, target, prelude, &env);
    rc = kp_run(workspace->root, argv, env.items, env.len, NULL);
    kp_kvvec_free(&env);
    free(prelude);
    free(argv);
    return rc;
}

int kp_cmd_build(const KpWorkspace *workspace, const char *target_name)
{
    KpLock lock;
    const KpTarget *target = kp_select_target(workspace, target_name);
    int rc;

    kp_load_verified_lock(workspace, &lock);
    if (!target_has_build(target)) {
        kp_lock_free(&lock);
        kp_die("target '%s' has no build command or [build] section",
               target->name);
    }
    printf("kpm: build %s\n", target->name);
    rc = run_build_target(workspace, &lock, target);
    kp_lock_free(&lock);
    if (rc != 0) {
        fprintf(stderr, "kpm: build failed for target '%s' (exit %d)\n",
                target->name, rc);
        return 1;
    }
    return 0;
}

int kp_cmd_run(const KpWorkspace *workspace, const char *target_name)
{
    KpLock lock;
    const KpTarget *target = kp_select_target(workspace, target_name);
    int rc;

    kp_load_verified_lock(workspace, &lock);
    if (target->run.len == 0U) {
        kp_lock_free(&lock);
        kp_die("target '%s' has no run command", target->name);
    }
    printf("kpm: run %s\n", target->name);
    rc = run_target_command(workspace, &lock, target, &target->run);
    kp_lock_free(&lock);
    if (rc != 0) {
        fprintf(stderr, "kpm: run failed for target '%s' (exit %d)\n",
                target->name, rc);
        return 1;
    }
    return 0;
}

int kp_cmd_test_matrix(const KpWorkspace *workspace)
{
    KpLock lock;
    size_t failures = 0U;

    kp_load_verified_lock(workspace, &lock);
    for (size_t i = 0U; i < workspace->target_count; i++) {
        const KpTarget *target = &workspace->targets[i];
        int rc;

        printf("\n== kpm test: %s (%s/%s/%s) ==\n", target->name,
               target->arch, target->platform, target->boot);
        if (!target_has_build(target) || target->run.len == 0U) {
            fprintf(stderr, "kpm: target '%s' needs build and run capability\n",
                    target->name);
            failures++;
            continue;
        }
        rc = run_build_target(workspace, &lock, target);
        if (rc != 0) {
            fprintf(stderr, "kpm: build failed for target '%s' (exit %d)\n",
                    target->name, rc);
            failures++;
            continue;
        }
        rc = run_target_command(workspace, &lock, target, &target->run);
        if (rc != 0) {
            fprintf(stderr, "kpm: run failed for target '%s' (exit %d)\n",
                    target->name, rc);
            failures++;
        }
    }
    kp_lock_free(&lock);
    if (failures != 0U) {
        fprintf(stderr, "kpm: test-matrix: %zu target(s) failed\n", failures);
        return 1;
    }
    printf("\nkpm: test-matrix: %zu target(s) passed\n",
           workspace->target_count);
    return 0;
}

static int find_lock_package_index(const KpLock *lock, const char *name)
{
    for (size_t i = 0U; i < lock->package_count; i++) {
        if (strcmp(lock->packages[i].name, name) == 0)
            return (int)i;
    }
    return -1;
}

static char *concat_strings(const char *a, const char *b)
{
    KpStr out;

    kp_str_init(&out);
    kp_str_puts(&out, a);
    kp_str_puts(&out, b);
    return kp_str_take(&out);
}

static void print_dependency(const KpLock *lock, size_t package_index,
                             const char *prefix, bool last,
                             unsigned char *state)
{
    const KpLockPackage *package = &lock->packages[package_index];

    printf("%s%s%s %s", prefix, last ? "`-- " : "|-- ",
           package->name, package->version);
    if (package->contract[0] != '\0')
        printf(" [%s]", package->contract);
    printf("\n");
    state[package_index] = 1U;
    for (size_t i = 0U; i < lock->dependency_count; i++) {
        const KpLockDependency *dep = &lock->dependencies[i];
        int child;
        bool child_last;

        if (strcmp(dep->package, package->name) != 0)
            continue;
        child = find_lock_package_index(lock, dep->name);
        child_last = true;
        for (size_t j = i + 1U; j < lock->dependency_count; j++) {
            if (strcmp(lock->dependencies[j].package, package->name) == 0) {
                child_last = false;
                break;
            }
        }
        if (child < 0) {
            printf("%s%s?? %s (not in lock)\n", prefix,
                   child_last ? "    " : "|   ", dep->name);
            continue;
        }
        if (state[child] == 1U) {
            printf("%s%s%s %s (cycle)\n", prefix,
                   child_last ? "    " : "|   ", lock->packages[child].name,
                   lock->packages[child].version);
            continue;
        }
        if (state[child] == 2U) {
            printf("%s%s%s %s (already shown)\n", prefix,
                   child_last ? "    " : "|   ", lock->packages[child].name,
                   lock->packages[child].version);
            continue;
        }
        {
            char *next_prefix = concat_strings(prefix,
                                               child_last ? "    " : "|   ");

            print_dependency(lock, (size_t)child, next_prefix, child_last,
                             state);
            free(next_prefix);
        }
    }
    state[package_index] = 2U;
}

int kp_cmd_tree(const KpWorkspace *workspace)
{
    KpLock lock;
    unsigned char *state;
    bool *referenced;

    load_lock(workspace, &lock);
    state = kp_calloc(lock.package_count, sizeof(*state));
    referenced = kp_calloc(lock.package_count, sizeof(*referenced));
    printf("workspace %s\n", lock.workspace);
    for (size_t i = 0U; i < lock.dependency_count; i++) {
        int index = find_lock_package_index(&lock, lock.dependencies[i].name);

        if (index >= 0)
            referenced[index] = true;
    }
    {
        size_t remaining = 0U;

        for (size_t i = 0U; i < lock.package_count; i++) {
            if (!referenced[i])
                remaining++;
        }
        for (size_t i = 0U; i < lock.package_count; i++) {
            if (referenced[i] || state[i] != 0U)
                continue;
            print_dependency(&lock, i, "", --remaining == 0U, state);
        }
        for (size_t i = 0U; i < lock.package_count; i++) {
            if (state[i] == 0U) {
                bool has_later = false;

                for (size_t j = i + 1U; j < lock.package_count; j++) {
                    if (state[j] == 0U)
                        has_later = true;
                }
                print_dependency(&lock, i, "", !has_later, state);
            }
        }
    }
    free(referenced);
    free(state);
    kp_lock_free(&lock);
    return 0;
}

/* -- doctor --------------------------------------------------------------- */

typedef struct {
    size_t errors;
    size_t warnings;
} DoctorCounts;

static void doctor_ok(const char *fmt, ...)
{
    va_list ap;

    printf("  ok   ");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
}

static void doctor_error(DoctorCounts *counts, const char *fmt, ...)
{
    va_list ap;

    fprintf(stderr, "  error ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    counts->errors++;
}

static void doctor_warn(DoctorCounts *counts, const char *fmt, ...)
{
    va_list ap;

    fprintf(stderr, "  warn  ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    counts->warnings++;
}

static void doctor_vendor(DoctorCounts *counts, const KpWorkspace *workspace,
                          const KpLock *lock)
{
    for (size_t i = 0U; i < lock->artifact_count; i++) {
        const KpLockArtifact *artifact = &lock->artifacts[i];
        char *package_dir;
        char *path;
        struct stat st;
        char digest[65];

        if (find_lock_package(lock, artifact->package) == NULL) {
            doctor_error(counts, "artifact %s belongs to unknown package '%s'",
                         artifact->path, artifact->package);
            continue;
        }
        package_dir = kp_path_join(workspace->vendor_abs, artifact->package);
        path = kp_path_join(package_dir, artifact->path);
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            doctor_error(counts, "artifact %s is missing from vendor", path);
        } else if ((uint64_t)st.st_size != artifact->size ||
                   kp_sha256_file(path, digest) != 0 ||
                   strcmp(digest, artifact->sha256) != 0) {
            doctor_error(counts, "artifact %s does not match its locked hash",
                         path);
        } else {
            doctor_ok("artifact %s", artifact->path);
        }
        free(path);
        free(package_dir);
    }
    for (size_t i = 0U; i < lock->package_count; i++) {
        const KpLockPackage *package = &lock->packages[i];
        char *package_dir = kp_path_join(workspace->vendor_abs, package->name);

        for (size_t j = 0U; j < package->include.len; j++) {
            char *path = kp_path_join(package_dir, package->include.items[j]);

            if (!kp_path_is_dir(path))
                doctor_error(counts, "include path %s/%s is missing from vendor",
                             package->name, package->include.items[j]);
            else
                doctor_ok("include %s/%s", package->name,
                          package->include.items[j]);
            free(path);
        }
        free(package_dir);
    }
}

static void doctor_dependencies(DoctorCounts *counts, const KpLock *lock)
{
    unsigned char *state = kp_calloc(lock->package_count, sizeof(*state));
    size_t *stack = kp_malloc(lock->package_count * sizeof(*stack));
    size_t *edge = kp_malloc(lock->package_count * sizeof(*edge));
    bool have_packages = lock->package_count > 0U;

    for (size_t i = 0U; i < lock->dependency_count; i++) {
        const KpLockDependency *dep = &lock->dependencies[i];
        int owner = find_lock_package_index(lock, dep->package);
        int target = find_lock_package_index(lock, dep->name);

        if (owner < 0)
            doctor_error(counts, "dependency owner '%s' is not a package",
                         dep->package);
        if (target < 0) {
            doctor_error(counts, "package '%s' depends on unknown package '%s'",
                         dep->package, dep->name);
            continue;
        }
        if (strcmp(dep->resolved, lock->packages[target].version) != 0)
            doctor_error(counts, "dependency %s -> %s resolved to %s but package is %s",
                         dep->package, dep->name, dep->resolved,
                         lock->packages[target].version);
        if (!kp_semver_satisfies(lock->packages[target].version, dep->constraint))
            doctor_error(counts, "dependency %s -> %s does not satisfy %s",
                         dep->package, dep->name, dep->constraint);
        if (owner == target)
            doctor_error(counts, "package '%s' depends on itself", dep->package);
    }
    if (have_packages) {
        for (size_t start = 0U; start < lock->package_count; start++) {
            size_t depth = 0U;

            if (state[start] != 0U)
                continue;
            stack[0] = start;
            edge[0] = 0U;
            state[start] = 1U;
            depth = 1U;
            while (depth > 0U) {
                size_t top = depth - 1U;
                const KpLockPackage *package = &lock->packages[stack[top]];
                bool advanced = false;

                while (edge[top] < lock->dependency_count) {
                    const KpLockDependency *dep =
                        &lock->dependencies[edge[top]++];
                    int child;

                    if (strcmp(dep->package, package->name) != 0)
                        continue;
                    child = find_lock_package_index(lock, dep->name);
                    if (child < 0)
                        continue;
                    if (state[child] == 1U) {
                        doctor_error(counts, "dependency cycle includes '%s'",
                                     dep->name);
                        advanced = true;
                        break;
                    }
                    if (state[child] == 0U) {
                        stack[depth] = (size_t)child;
                        edge[depth] = 0U;
                        state[child] = 1U;
                        depth++;
                        advanced = true;
                        break;
                    }
                }
                if (!advanced) {
                    state[stack[top]] = 2U;
                    depth--;
                }
            }
        }
        doctor_ok("dependency graph checked");
    }
    free(state);
    free(stack);
    free(edge);
}

int kp_cmd_doctor(const KpWorkspace *workspace)
{
    KpLock lock;
    DoctorCounts counts = {0U, 0U};
    bool have_lock = kp_path_exists(workspace->lock_path);

    printf("kpm doctor: %s (%s)\n", workspace->name, workspace->root);
    if (!have_lock) {
        doctor_error(&counts, "no %s; run kpm sync or kpm sync --update",
                     KPM_LOCK_FILE);
        fprintf(stderr, "kpm doctor: %zu error(s), %zu warning(s)\n",
                counts.errors, counts.warnings);
        return 1;
    }
    kp_lock_load(workspace, &lock);
    if (strcmp(workspace->name, lock.workspace) != 0 ||
        strcmp(workspace->default_target, lock.default_target) != 0 ||
        strcmp(workspace->vendor_rel, lock.vendor) != 0)
        doctor_error(&counts, "workspace metadata differs from kpm.lock");
    else
        doctor_ok("workspace metadata matches");
    for (size_t i = 0U; i < workspace->target_count; i++) {
        const KpTarget *target = &workspace->targets[i];
        const KpLockTarget *locked = find_lock_target(&lock, target->name);

        if (locked == NULL)
            doctor_error(&counts, "target '%s' is missing from kpm.lock",
                         target->name);
        else if (!target_matches_lock(target, locked))
            doctor_error(&counts, "target '%s' configuration differs from kpm.lock",
                         target->name);
        else
            doctor_ok("target %s matches", target->name);
    }
    for (size_t i = 0U; i < workspace->package_count; i++) {
        const KpPackageSource *source = &workspace->packages[i];
        const KpLockPackage *locked = find_lock_package(&lock, source->name);

        if (locked == NULL)
            doctor_error(&counts, "package '%s' is missing from kpm.lock",
                         source->name);
        else if (strcmp(source->raw, locked->source) != 0)
            doctor_error(&counts, "package '%s' source differs from kpm.lock",
                         source->name);
        else
            doctor_ok("package %s source entry matches", source->name);
        if (locked != NULL && locked->source_dirty)
            doctor_warn(&counts, "package '%s' was locked from a dirty source tree",
                        source->name);
    }
    if (workspace->package_count != lock.package_count ||
        workspace->target_count != lock.target_count)
        doctor_error(&counts, "package or target count differs from kpm.lock");
    doctor_vendor(&counts, workspace, &lock);
    doctor_dependencies(&counts, &lock);
    kp_lock_free(&lock);
    printf("kpm doctor: %zu error(s), %zu warning(s)\n",
           counts.errors, counts.warnings);
    return counts.errors == 0U ? 0 : 1;
}
