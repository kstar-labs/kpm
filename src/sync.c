#define _POSIX_C_SOURCE 200809L

#include "sync.h"

#include "host_contract.h"
#include "sha256.h"
#include "source.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    char *from;
    char *to;
    char *sha256;
    uint64_t size;
} KpComputedArtifact;

typedef struct {
    KpPackageSpec *spec;
    KpResolvedSource source;
    KpComputedArtifact *artifacts;
    size_t artifact_count;
} KpPreparedPackage;

static int find_prepared(const KpPreparedPackage *prepared, size_t count,
                         const char *name);

static void strvec_copy(KpStrVec *dst, const KpStrVec *src)
{
    for (size_t i = 0U; i < src->len; i++)
        kp_strvec_push(dst, src->items[i]);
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

static const KpLockArtifact *find_lock_artifact(const KpLock *lock,
                                                const char *package,
                                                const char *path)
{
    for (size_t i = 0U; i < lock->artifact_count; i++) {
        if (strcmp(lock->artifacts[i].package, package) == 0 &&
            strcmp(lock->artifacts[i].path, path) == 0)
            return &lock->artifacts[i];
    }
    return NULL;
}

static size_t count_lock_artifacts(const KpLock *lock, const char *package)
{
    size_t count = 0U;

    for (size_t i = 0U; i < lock->artifact_count; i++) {
        if (strcmp(lock->artifacts[i].package, package) == 0)
            count++;
    }
    return count;
}

static void validate_workspace_lock(const KpWorkspace *workspace,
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

        if (locked == NULL)
            kp_die("target '%s' is missing from kpm.lock; run kpm sync --update",
                   target->name);
        if (strcmp(target->arch, locked->arch) != 0 ||
            strcmp(target->platform, locked->platform) != 0 ||
            strcmp(target->boot, locked->boot) != 0 ||
            strcmp(target->config_hash, locked->config_hash) != 0)
            kp_die("target '%s' changed since kpm.lock was written; run kpm sync --update",
                   target->name);
    }
    if (workspace->package_count != lock->package_count)
        kp_die("workspace packages changed since kpm.lock was written; run kpm sync --update");
    for (size_t i = 0U; i < workspace->package_count; i++) {
        const KpPackageSource *source = &workspace->packages[i];
        const KpLockPackage *locked = find_lock_package(lock, source->name);

        if (locked == NULL)
            kp_die("package '%s' is missing from kpm.lock; run kpm sync --update",
                   source->name);
        if (strcmp(source->raw, locked->source) != 0)
            kp_die("package '%s' source changed since kpm.lock was written; run kpm sync --update",
                   source->name);
    }
}

static void require_lock_package_metadata(const KpPackageSpec *spec,
                                          const KpLockPackage *locked)
{
    if (strcmp(spec->version, locked->version) != 0 ||
        strcmp(spec->license, locked->license) != 0 ||
        strcmp(spec->contract, locked->contract) != 0 ||
        strcmp(spec->repository, locked->repository) != 0 ||
        strcmp(spec->generator_version, locked->generator_version) != 0 ||
        strcmp(spec->manifest_hash, locked->manifest_hash) != 0 ||
        !strvec_equal(&spec->generator, &locked->generator) ||
        !strvec_equal(&spec->include, &locked->include) ||
        !strvec_equal(&spec->build_cflags, &locked->build_cflags) ||
        !strvec_equal(&spec->build_sources, &locked->build_sources))
        kp_die("package '%s' metadata changed since kpm.lock was written; run kpm sync --update",
               spec->name);
}

static KpComputedArtifact *compute_artifacts(const KpPackageSpec *spec,
                                             const char *source_root,
                                             size_t *count_out)
{
    size_t count = spec->artifact_count + spec->build_sources.len;
    KpComputedArtifact *artifacts =
        kp_calloc(count, sizeof(*artifacts));

    for (size_t i = 0U; i < count; i++) {
        const char *from;
        const char *to;
        char *path;
        struct stat st;
        char digest[65];

        if (i < spec->artifact_count) {
            from = spec->artifacts[i].from;
            to = spec->artifacts[i].to;
        } else {
            from = spec->build_sources.items[i - spec->artifact_count];
            to = from;
        }
        path = kp_path_join(source_root, from);
        if (stat(path, &st) != 0)
            kp_die("package '%s': artifact/build source %s is missing: %s",
                   spec->name, from, strerror(errno));
        if (!S_ISREG(st.st_mode))
            kp_die("package '%s': artifact/build source %s is not a regular file",
                   spec->name, from);
        if (kp_sha256_file(path, digest) != 0)
            kp_die("package '%s': cannot hash %s: %s",
                   spec->name, path, strerror(errno));
        artifacts[i].from = kp_strdup(from);
        artifacts[i].to = kp_strdup(to);
        artifacts[i].sha256 = kp_strdup(digest);
        artifacts[i].size = (uint64_t)st.st_size;
        free(path);
    }
    *count_out = count;
    return artifacts;
}

static void run_generator(const KpPackageSpec *spec, const char *source_root)
{
    char **argv;
    int rc;

    if (spec->generator.len == 0U)
        return;
    argv = kp_calloc(spec->generator.len + 1U, sizeof(*argv));
    for (size_t i = 0U; i < spec->generator.len; i++)
        argv[i] = spec->generator.items[i];
    printf("kpm: generating %s\n", spec->name);
    rc = kp_run(source_root, argv, NULL, 0U, NULL);
    free(argv);
    if (rc != 0)
        kp_die("generator for package '%s' failed with exit code %d",
               spec->name, rc);
}

static void check_package_target_support(const KpPackageSpec *spec,
                                         const KpWorkspace *workspace)
{
    for (size_t i = 0U; i < workspace->target_count; i++) {
        if (!kp_package_supports_target(spec, &workspace->targets[i]))
            kp_die("package '%s' does not support target '%s' (%s/%s/%s)",
                   spec->name, workspace->targets[i].name,
                   workspace->targets[i].arch, workspace->targets[i].platform,
                   workspace->targets[i].boot);
    }
}

static void verify_lock_artifacts(const KpPackageSpec *spec, const KpLock *lock,
                                  const KpComputedArtifact *computed,
                                  size_t computed_count)
{
    if (count_lock_artifacts(lock, spec->name) != computed_count)
        kp_die("package '%s' artifact set changed since kpm.lock was written; run kpm sync --update",
               spec->name);
    for (size_t i = 0U; i < computed_count; i++) {
        const KpLockArtifact *locked =
            find_lock_artifact(lock, spec->name, computed[i].to);

        if (locked == NULL)
            kp_die("package '%s' artifact/build source '%s' is missing from kpm.lock",
                   spec->name, computed[i].to);
        if (strcmp(locked->sha256, computed[i].sha256) != 0 ||
            locked->size != computed[i].size)
            kp_die("artifact/build source '%s' of package '%s' differs from kpm.lock",
                   computed[i].to, spec->name);
    }
}

static void verify_lock_dependencies(const KpPreparedPackage *prepared,
                                     size_t package_count, const KpLock *lock)
{
    size_t expected = 0U;

    for (size_t i = 0U; i < package_count; i++)
        expected += prepared[i].spec->dependency_count;
    if (expected != lock->dependency_count)
        kp_die("dependency set changed since kpm.lock was written; run kpm sync --update");
    for (size_t i = 0U; i < package_count; i++) {
        const KpPackageSpec *spec = prepared[i].spec;

        for (size_t j = 0U; j < spec->dependency_count; j++) {
            const KpDependencySpec *dep = &spec->dependencies[j];
            bool found = false;

            for (size_t k = 0U; k < lock->dependency_count; k++) {
                const KpLockDependency *locked = &lock->dependencies[k];

                if (strcmp(locked->package, spec->name) == 0 &&
                    strcmp(locked->name, dep->name) == 0) {
                    if (strcmp(locked->constraint, dep->version) != 0)
                        kp_die("dependency constraint of '%s' -> '%s' changed; run kpm sync --update",
                               spec->name, dep->name);
                    {
                        int dep_index = find_prepared(prepared, package_count,
                                                      dep->name);

                        if (dep_index < 0 ||
                            strcmp(locked->resolved,
                                   prepared[dep_index].spec->version) != 0)
                            kp_die("dependency resolution changed since kpm.lock was written; run kpm sync --update");
                    }
                    found = true;
                    break;
                }
            }
            if (!found)
                kp_die("dependency '%s' -> '%s' is missing from kpm.lock; run kpm sync --update",
                       spec->name, dep->name);
        }
    }
}

static int find_prepared(const KpPreparedPackage *prepared, size_t count,
                         const char *name)
{
    for (size_t i = 0U; i < count; i++) {
        if (strcmp(prepared[i].spec->name, name) == 0)
            return (int)i;
    }
    return -1;
}

static void check_dependency_cycles(const KpPreparedPackage *prepared,
                                    size_t count)
{
    unsigned char *state = kp_calloc(count, sizeof(*state));

    /* State: 0 = unvisited, 1 = on stack, 2 = done. */
    for (size_t start = 0U; start < count; start++) {
        size_t *stack = NULL;
        size_t *next_edge = NULL;
        size_t depth = 0U;
        bool cycle = false;

        if (state[start] != 0U)
            continue;
        stack = kp_malloc(count * sizeof(*stack));
        next_edge = kp_malloc(count * sizeof(*next_edge));
        stack[depth] = start;
        next_edge[depth] = 0U;
        state[start] = 1U;
        depth++;
        while (depth > 0U) {
            size_t top = depth - 1U;
            const KpPackageSpec *spec = prepared[stack[top]].spec;

            if (next_edge[top] >= spec->dependency_count) {
                state[stack[top]] = 2U;
                depth--;
                continue;
            }
            {
                const char *dep_name =
                    spec->dependencies[next_edge[top]++].name;
                int dep = find_prepared(prepared, count, dep_name);

                if (dep < 0)
                    kp_die("package '%s' depends on unknown workspace package '%s'",
                           spec->name, dep_name);
                if (state[dep] == 1U) {
                    cycle = true;
                    break;
                }
                if (state[dep] == 0U) {
                    stack[depth] = (size_t)dep;
                    next_edge[depth] = 0U;
                    state[dep] = 1U;
                    depth++;
                }
            }
        }
        free(stack);
        free(next_edge);
        if (cycle) {
            free(state);
            kp_die("dependency cycle in workspace packages");
        }
    }
    free(state);
}

static void check_dependencies(const KpPreparedPackage *prepared,
                               size_t count)
{
    for (size_t i = 0U; i < count; i++) {
        const KpPackageSpec *spec = prepared[i].spec;

        for (size_t j = 0U; j < spec->dependency_count; j++) {
            const KpDependencySpec *dep = &spec->dependencies[j];
            int dep_index = find_prepared(prepared, count, dep->name);

            if (dep_index < 0)
                kp_die("package '%s' depends on unknown workspace package '%s'",
                       spec->name, dep->name);
            if (dep_index == (int)i)
                kp_die("package '%s' depends on itself", spec->name);
            if (!kp_semver_satisfies(prepared[dep_index].spec->version,
                                     dep->version))
                kp_die("package '%s' requires %s %s but workspace provides %s",
                       spec->name, dep->name, dep->version,
                       prepared[dep_index].spec->version);
        }
    }
    check_dependency_cycles(prepared, count);
}

static void check_git_ref(const KpPackageSource *source)
{
    if (source->kind == KP_SOURCE_GIT && source->ref != NULL &&
        source->ref[0] == '-')
        kp_die("unsafe git ref '%s'", source->ref);
}

static void prepare_packages(const KpWorkspace *workspace, const KpLock *lock,
                             bool update, bool allow_dirty,
                             KpPreparedPackage **out_prepared)
{
    KpPreparedPackage *prepared =
        kp_calloc(workspace->package_count, sizeof(*prepared));
    bool fresh = update || lock == NULL;

    for (size_t i = 0U; i < workspace->package_count; i++) {
        const KpPackageSource *source = &workspace->packages[i];
        const KpLockPackage *locked = NULL;

        check_git_ref(source);
        if (!fresh) {
            locked = find_lock_package(lock, source->name);
            if (locked == NULL)
                kp_die("package '%s' is missing from kpm.lock", source->name);
            kp_source_verify_locked(workspace, source, locked->source_commit,
                                    locked->source_dirty,
                                    &prepared[i].source);
        } else {
            kp_source_acquire(workspace, source, update || lock == NULL,
                              allow_dirty, &prepared[i].source);
        }
        prepared[i].spec = kp_package_load(prepared[i].source.path);
        if (strcmp(prepared[i].spec->name, source->name) != 0)
            kp_die("package source for '%s' contains manifest for '%s'",
                   source->name, prepared[i].spec->name);
        if (fresh && prepared[i].source.dirty)
            printf("kpm: warning: %s was locked from a dirty source tree\n",
                   source->name);
        if (!fresh) {
            if (strcmp(prepared[i].spec->manifest_hash,
                       locked->manifest_hash) != 0)
                kp_die("package '%s' manifest changed since kpm.lock was written; run kpm sync --update",
                       source->name);
            require_lock_package_metadata(prepared[i].spec, locked);
        }
        check_package_target_support(prepared[i].spec, workspace);
    }
    check_dependencies(prepared, workspace->package_count);
    for (size_t i = 0U; i < workspace->package_count; i++) {
        run_generator(prepared[i].spec, prepared[i].source.path);
        kp_host_contract_generate(prepared[i].spec,
                                  prepared[i].source.path);
        prepared[i].artifacts = compute_artifacts(
            prepared[i].spec, prepared[i].source.path,
            &prepared[i].artifact_count);
        if (!fresh)
            verify_lock_artifacts(prepared[i].spec, lock,
                                  prepared[i].artifacts,
                                  prepared[i].artifact_count);
    }
    if (!fresh)
        verify_lock_dependencies(prepared, workspace->package_count, lock);
    *out_prepared = prepared;
}

static void free_prepared(KpPreparedPackage *prepared, size_t count)
{
    for (size_t i = 0U; i < count; i++) {
        kp_package_free(prepared[i].spec);
        free(prepared[i].spec);
        kp_source_free(&prepared[i].source);
        for (size_t j = 0U; j < prepared[i].artifact_count; j++) {
            free(prepared[i].artifacts[j].from);
            free(prepared[i].artifacts[j].to);
            free(prepared[i].artifacts[j].sha256);
        }
        free(prepared[i].artifacts);
    }
    free(prepared);
}

static KpLock *build_lock(const KpWorkspace *workspace,
                          const KpPreparedPackage *prepared)
{
    KpLock *lock = kp_calloc(1U, sizeof(*lock));
    size_t artifact_count = 0U;
    size_t dependency_count = 0U;

    for (size_t i = 0U; i < workspace->package_count; i++) {
        artifact_count += prepared[i].artifact_count;
        dependency_count += prepared[i].spec->dependency_count;
    }
    lock->version = KPM_LOCK_VERSION;
    lock->kpm_version = kp_strdup(KPM_VERSION);
    lock->hash_algorithm = kp_strdup("sha256");
    lock->workspace = kp_strdup(workspace->name);
    lock->default_target = kp_strdup(workspace->default_target);
    lock->vendor = kp_strdup(workspace->vendor_rel);
    lock->target_count = workspace->target_count;
    lock->targets = kp_calloc(lock->target_count, sizeof(*lock->targets));
    for (size_t i = 0U; i < lock->target_count; i++) {
        const KpTarget *source = &workspace->targets[i];
        KpLockTarget *target = &lock->targets[i];

        target->name = kp_strdup(source->name);
        target->arch = kp_strdup(source->arch);
        target->platform = kp_strdup(source->platform);
        target->boot = kp_strdup(source->boot);
        target->config_hash = kp_strdup(source->config_hash);
    }
    lock->package_count = workspace->package_count;
    lock->packages = kp_calloc(lock->package_count, sizeof(*lock->packages));
    lock->artifact_count = artifact_count;
    lock->artifacts = kp_calloc(artifact_count, sizeof(*lock->artifacts));
    lock->dependency_count = dependency_count;
    lock->dependencies = kp_calloc(dependency_count, sizeof(*lock->dependencies));
    {
        size_t artifact_index = 0U;
        size_t dependency_index = 0U;

        for (size_t i = 0U; i < workspace->package_count; i++) {
            const KpPackageSpec *spec = prepared[i].spec;
            KpLockPackage *locked = &lock->packages[i];

            locked->name = kp_strdup(spec->name);
            locked->version = kp_strdup(spec->version);
            locked->license = kp_strdup(spec->license);
            locked->contract = kp_strdup(spec->contract);
            locked->repository = kp_strdup(spec->repository);
            locked->source = kp_strdup(workspace->packages[i].raw);
            locked->source_commit = kp_strdup(prepared[i].source.commit);
            locked->source_dirty = prepared[i].source.dirty;
            kp_strvec_init(&locked->generator);
            kp_strvec_init(&locked->include);
            kp_strvec_init(&locked->build_cflags);
            kp_strvec_init(&locked->build_sources);
            strvec_copy(&locked->generator, &spec->generator);
            locked->generator_version = kp_strdup(spec->generator_version);
            strvec_copy(&locked->include, &spec->include);
            strvec_copy(&locked->build_cflags, &spec->build_cflags);
            strvec_copy(&locked->build_sources, &spec->build_sources);
            locked->manifest_hash = kp_strdup(spec->manifest_hash);
            for (size_t j = 0U; j < prepared[i].artifact_count; j++) {
                KpLockArtifact *artifact =
                    &lock->artifacts[artifact_index++];

                artifact->package = kp_strdup(spec->name);
                artifact->path = kp_strdup(prepared[i].artifacts[j].to);
                artifact->sha256 = kp_strdup(prepared[i].artifacts[j].sha256);
                artifact->size = prepared[i].artifacts[j].size;
            }
            for (size_t j = 0U; j < spec->dependency_count; j++) {
                const KpDependencySpec *dep = &spec->dependencies[j];
                int dep_index = find_prepared(prepared,
                                              workspace->package_count,
                                              dep->name);
                KpLockDependency *locked_dep =
                    &lock->dependencies[dependency_index++];

                if (dep_index < 0)
                    kp_die("internal dependency resolution error");
                locked_dep->package = kp_strdup(spec->name);
                locked_dep->name = kp_strdup(dep->name);
                locked_dep->constraint = kp_strdup(dep->version);
                locked_dep->resolved = kp_strdup(
                    prepared[dep_index].spec->version);
            }
        }
    }
    return lock;
}

static void ensure_directory(const char *path)
{
    if (kp_mkdir_p(path) != 0)
        kp_die("cannot create directory %s: %s", path, strerror(errno));
}

static void copy_artifact_to_stage(const char *stage, const KpPreparedPackage *pkg,
                                   size_t artifact_index)
{
    const KpPackageSpec *spec = pkg->spec;
    const KpComputedArtifact *artifact = &pkg->artifacts[artifact_index];
    char *package_dir = kp_path_join(stage, spec->name);
    char *destination = kp_path_join(package_dir, artifact->to);
    char *parent = kp_dirname_owned(destination);
    char *source_path = kp_path_join(pkg->source.path, artifact->from);
    char digest[65];

    ensure_directory(package_dir);
    ensure_directory(parent);
    if (kp_copy_file(source_path, destination) != 0)
        kp_die("cannot copy %s to %s: %s", source_path, destination,
               strerror(errno));
    if (kp_sha256_file(destination, digest) != 0 ||
        strcmp(digest, artifact->sha256) != 0)
        kp_die("staged artifact %s does not match its source", destination);
    free(package_dir);
    free(destination);
    free(parent);
    free(source_path);
}

static void check_staged_includes(const KpWorkspace *workspace,
                                  const KpPreparedPackage *prepared,
                                  const char *stage)
{
    for (size_t i = 0U; i < workspace->package_count; i++) {
        const KpPackageSpec *spec = prepared[i].spec;
        char *package_dir = kp_path_join(stage, spec->name);

        for (size_t j = 0U; j < spec->include.len; j++) {
            char *path = kp_path_join(package_dir, spec->include.items[j]);

            if (!kp_path_is_dir(path))
                kp_die("package '%s' include path '%s' was not staged",
                       spec->name, spec->include.items[j]);
            free(path);
        }
        free(package_dir);
    }
}

static void stage_and_swap_vendor(const KpWorkspace *workspace,
                                  const KpPreparedPackage *prepared)
{
    char *meta_dir = kp_path_join(workspace->root, KPM_WORK_DIR);
    char *stage = kp_path_join(meta_dir, "vendor-stage");
    char *backup = kp_path_join(meta_dir, "vendor-old");
    char *vendor_parent = kp_dirname_owned(workspace->vendor_abs);
    bool old_moved = false;

    if (kp_rm_rf(stage) != 0 || kp_rm_rf(backup) != 0)
        kp_die("cannot clean vendor staging directory: %s", strerror(errno));
    ensure_directory(stage);
    for (size_t i = 0U; i < workspace->package_count; i++) {
        for (size_t j = 0U; j < prepared[i].artifact_count; j++)
            copy_artifact_to_stage(stage, &prepared[i], j);
    }
    check_staged_includes(workspace, prepared, stage);
    ensure_directory(vendor_parent);
    if (kp_path_exists(workspace->vendor_abs)) {
        if (rename(workspace->vendor_abs, backup) != 0)
            kp_die("cannot move old vendor directory %s: %s",
                   workspace->vendor_abs, strerror(errno));
        old_moved = true;
    }
    if (rename(stage, workspace->vendor_abs) != 0) {
        int saved = errno;

        if (old_moved)
            (void)rename(backup, workspace->vendor_abs);
        kp_die("cannot install vendored packages at %s: %s",
               workspace->vendor_abs, strerror(saved));
    }
    if (old_moved && kp_rm_rf(backup) != 0)
        kp_die("cannot remove old vendor backup %s: %s", backup,
               strerror(errno));
    free(meta_dir);
    free(stage);
    free(backup);
    free(vendor_parent);
}

void kp_sync(const KpWorkspace *workspace, bool update, bool allow_dirty)
{
    if (workspace->package_count == 0U)
        kp_die("workspace has no packages; run 'kpm add NAME' first");
    KpLock *lock = NULL;
    KpPreparedPackage *prepared = NULL;
    bool have_lock = kp_path_exists(workspace->lock_path);
    bool fresh = update || !have_lock;

    if (have_lock && !update) {
        lock = kp_calloc(1U, sizeof(*lock));
        kp_lock_load(workspace, lock);
        validate_workspace_lock(workspace, lock);
    }
    prepare_packages(workspace, lock, update, allow_dirty, &prepared);
    stage_and_swap_vendor(workspace, prepared);
    if (fresh) {
        KpLock *new_lock = build_lock(workspace, prepared);

        kp_lock_write(workspace, new_lock);
        kp_lock_free(new_lock);
        free(new_lock);
        printf("kpm: wrote %s\n", KPM_LOCK_FILE);
    } else {
        printf("kpm: lock verified; vendor refreshed\n");
    }
    if (lock != NULL) {
        kp_lock_free(lock);
        free(lock);
    }
    free_prepared(prepared, workspace->package_count);
}
