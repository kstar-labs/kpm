#ifndef KPM_MODEL_H
#define KPM_MODEL_H

#include "util.h"

#include <stdbool.h>
#include <stddef.h>

#define KPM_LOCK_VERSION 1
#define KPM_PACKAGE_FILE "kpackage.toml"
#define KPM_WORKSPACE_FILE "kpm.toml"
#define KPM_LOCK_FILE "kpm.lock"
#define KPM_WORK_DIR ".kpm"

typedef struct {
    char *from;
    char *to;
} KpArtifactSpec;

typedef struct {
    char *name;
    char *version;
} KpDependencySpec;

typedef struct {
    char *name;
    char *version;
    char *license;
    char *contract;
    char *repository;
    KpStrVec include;
    KpStrVec build_cflags;
    KpStrVec generator;
    char *generator_version;
    KpArtifactSpec *artifacts;
    size_t artifact_count;
    KpDependencySpec *dependencies;
    size_t dependency_count;
    KpStrVec support_arch;
    KpStrVec support_platform;
    KpStrVec support_boot;
    char *manifest_hash;
} KpPackageSpec;

typedef struct {
    char *name;
    KpStrVec cflags;
    KpStrVec include;
} KpCompileProfile;

typedef struct {
    char *name;
    KpStrVec sources;
    KpStrVec deps;
    KpStrVec needs;
    char *profile;
    KpStrVec cflags;
    KpStrVec include;
} KpCompileGroup;

typedef struct {
    char *name;
    KpStrVec inputs;
    char *output;
} KpArchive;

typedef struct {
    char *name;
    KpStrVec inputs;
    KpStrVec ldflags;
    char *linker_script;
    char *output;
    char *format;
} KpLinkTarget;

typedef struct {
    char *name;
    char *arch;
    char *platform;
    char *boot;
    KpKvVec config;
    KpStrVec cflags;
    KpStrVec ldflags;
    KpStrVec build;
    KpStrVec run;
    char *build_compiler;
    char *build_objcopy;
    char *build_linker_script;
    char *build_output;
    KpStrVec build_sources;
    KpStrVec build_include;
    bool has_build;
    char *toolchain_cc;
    char *toolchain_ar;
    char *toolchain_objcopy;
    KpCompileProfile *compile_profiles;
    size_t compile_profile_count;
    KpCompileGroup *compile_groups;
    size_t compile_group_count;
    KpArchive *archives;
    size_t archive_count;
    KpLinkTarget *link_targets;
    size_t link_target_count;
    char *config_hash;
    char *source_path;
} KpTarget;

typedef enum {
    KP_SOURCE_PATH = 0,
    KP_SOURCE_GIT
} KpSourceKind;

typedef struct {
    char *name;
    char *raw;
    KpSourceKind kind;
    char *path;
    char *url;
    char *ref;
} KpPackageSource;

typedef struct {
    char *root;
    char *manifest_path;
    char *lock_path;
    char *name;
    char *default_target;
    char *vendor_rel;
    char *vendor_abs;
    char *registry;
    KpPackageSource *packages;
    size_t package_count;
    KpStrVec target_files;
    KpTarget *targets;
    size_t target_count;
} KpWorkspace;

typedef struct {
    char *name;
    char *version;
    char *license;
    char *contract;
    char *repository;
    char *source;
    char *source_commit;
    bool source_dirty;
    KpStrVec generator;
    char *generator_version;
    KpStrVec include;
    KpStrVec build_cflags;
    char *manifest_hash;
} KpLockPackage;

typedef struct {
    char *name;
    char *arch;
    char *platform;
    char *boot;
    char *config_hash;
    KpStrVec cflags;
    KpStrVec ldflags;
} KpLockTarget;

typedef struct {
    char *package;
    char *path;
    char *sha256;
    uint64_t size;
} KpLockArtifact;

typedef struct {
    char *package;
    char *name;
    char *constraint;
    char *resolved;
} KpLockDependency;

typedef struct {
    int version;
    char *kpm_version;
    char *hash_algorithm;
    char *workspace;
    char *default_target;
    char *vendor;
    KpLockPackage *packages;
    size_t package_count;
    KpLockTarget *targets;
    size_t target_count;
    KpLockArtifact *artifacts;
    size_t artifact_count;
    KpLockDependency *dependencies;
    size_t dependency_count;
} KpLock;

void kp_workspace_load(const char *cwd, KpWorkspace *workspace);
void kp_workspace_free(KpWorkspace *workspace);
const KpTarget *kp_workspace_find_target(const KpWorkspace *workspace,
                                        const char *name);

KpPackageSpec *kp_package_load(const char *dir);
void kp_package_free(KpPackageSpec *package);

char *kp_target_config_hash(const KpTarget *target);
bool kp_package_supports_target(const KpPackageSpec *package,
                                const KpTarget *target);
bool kp_valid_name(const char *name);
bool kp_valid_semver(const char *version);
bool kp_semver_satisfies(const char *version, const char *constraint);

void kp_lock_load(const KpWorkspace *workspace, KpLock *lock);
void kp_lock_free(KpLock *lock);
void kp_lock_write(const KpWorkspace *workspace, const KpLock *lock);

#endif /* KPM_MODEL_H */
