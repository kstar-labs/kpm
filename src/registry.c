#define _POSIX_C_SOURCE 200809L

#include "registry.h"

#include "toml.h"
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    char *name;
    char *version;
    char *summary;
    char *description;
    char *license;
    char *contract;
    char *repository;
    KpStrVec arch;
    KpStrVec platform;
    KpStrVec boot;
    KpStrVec dependencies;
    KpStrVec artifacts;
} KpRegistryPackage;

typedef struct {
    int version;
    KpRegistryPackage *packages;
    size_t package_count;
} KpRegistry;

static void registry_die_at(const char *file, const char *fmt, ...)
{
    va_list ap;
    char detail[768];

    va_start(ap, fmt);
    vsnprintf(detail, sizeof(detail), fmt, ap);
    va_end(ap);
    kp_die("%s: %s", file, detail);
}

static const TomlEntry *registry_optional(const TomlDoc *doc,
                                          const char *section, int index,
                                          const char *key)
{
    return toml_get(doc, section, index, key);
}

static const char *registry_string(const TomlDoc *doc, const char *file,
                                   const char *section, int index,
                                   const char *key, bool required)
{
    const TomlEntry *entry =
        registry_optional(doc, section, index, key);

    if (entry == NULL) {
        if (required)
            registry_die_at(file, "missing [%s].%s", section, key);
        return NULL;
    }
    if (entry->value.type != TOML_STRING)
        registry_die_at(file, "[%s].%s must be a string", section, key);
    return entry->value.string;
}

static void registry_string_array(const TomlDoc *doc, const char *file,
                                  const char *section, int index,
                                  const char *key, KpStrVec *out)
{
    const TomlEntry *entry =
        registry_optional(doc, section, index, key);

    if (entry == NULL)
        return;
    if (entry->value.type != TOML_ARRAY)
        registry_die_at(file, "[%s].%s must be an array", section, key);
    for (size_t i = 0U; i < entry->value.count; i++) {
        const TomlValue *item = &entry->value.items[i];

        if (item->type != TOML_STRING)
            registry_die_at(file, "[%s].%s[%zu] must be a string",
                            section, key, i);
        kp_strvec_push(out, item->string);
    }
}

static void registry_package_free(KpRegistryPackage *package)
{
    free(package->name);
    free(package->version);
    free(package->summary);
    free(package->description);
    free(package->license);
    free(package->contract);
    free(package->repository);
    kp_strvec_free(&package->arch);
    kp_strvec_free(&package->platform);
    kp_strvec_free(&package->boot);
    kp_strvec_free(&package->dependencies);
    kp_strvec_free(&package->artifacts);
    memset(package, 0, sizeof(*package));
}

static void registry_free(KpRegistry *registry)
{
    for (size_t i = 0U; i < registry->package_count; i++)
        registry_package_free(&registry->packages[i]);
    free(registry->packages);
    memset(registry, 0, sizeof(*registry));
}

static char *registry_url(const KpWorkspace *workspace)
{
    const char *env = getenv("KPM_REGISTRY");
    const char *base;
    KpStr url;

    if (env != NULL && env[0] != '\0')
        base = env;
    else if (workspace->registry != NULL && workspace->registry[0] != '\0')
        base = workspace->registry;
    else
        kp_die("no registry configured; set [workspace].registry in kpm.toml "
               "or KPM_REGISTRY");

    kp_str_init(&url);
    kp_str_puts(&url, base);
    if (url.len == 0U || url.data[url.len - 1U] != '/')
        kp_str_putc(&url, '/');
    kp_str_puts(&url, "index.toml");
    return kp_str_take(&url);
}

static void registry_fetch_to_file(const char *url, char *path, size_t path_size)
{
    char template[] = "/tmp/kpm-registry-XXXXXX";
    int fd;
    char *argv[] = {
        "curl", "-fsSL", "--connect-timeout", "5", "--max-time", "20",
        "-o", NULL, NULL, NULL
    };
    int rc;

    if (strlen(template) >= path_size)
        kp_die("temporary path too long");
    strcpy(path, template);
    fd = mkstemp(path);
    if (fd < 0)
        kp_die("cannot create temporary registry file: %s", strerror(errno));
    if (close(fd) != 0) {
        (void)unlink(path);
        kp_die("cannot close temporary registry file: %s", strerror(errno));
    }
    argv[7] = path;
    argv[8] = (char *)url;
    rc = kp_run(NULL, argv, NULL, 0U, NULL);
    if (rc != 0) {
        (void)unlink(path);
        kp_die("cannot fetch registry index %s (curl exit %d)", url, rc);
    }
}

static void registry_load(const KpWorkspace *workspace, KpRegistry *registry)
{
    char *url = registry_url(workspace);
    char path[128];
    TomlDoc doc;
    char error[512];
    const TomlEntry *version_entry;
    size_t count;

    memset(registry, 0, sizeof(*registry));
    registry_fetch_to_file(url, path, sizeof(path));
    if (toml_parse_file(path, &doc, error, sizeof(error)) != 0) {
        (void)unlink(path);
        kp_die("invalid registry index %s: %s", url, error);
    }
    (void)unlink(path);

    version_entry = toml_get(&doc, "", -1, "registry_version");
    if (version_entry == NULL)
        kp_die("invalid registry index %s: missing registry_version", url);
    if (version_entry->value.type != TOML_INT)
        kp_die("invalid registry index %s: registry_version must be an integer",
               url);
    if (version_entry->value.integer != 1)
        kp_die("unsupported registry_version %lld in %s (expected 1)",
               version_entry->value.integer, url);
    registry->version = 1;

    if (toml_section_exists(&doc, "package") &&
        !toml_section_is_array(&doc, "package")) {
        kp_die("invalid registry index %s: [[package]] must be an array of "
               "tables", url);
    }
    count = toml_array_count(&doc, "package");
    registry->packages = kp_calloc(count, sizeof(*registry->packages));
    registry->package_count = count;
    for (size_t i = 0U; i < count; i++) {
        KpRegistryPackage *package = &registry->packages[i];
        const char *summary;
        const char *license;
        const char *contract;
        const char *repository;
        const char *name;

        kp_strvec_init(&package->arch);
        kp_strvec_init(&package->platform);
        kp_strvec_init(&package->boot);
        kp_strvec_init(&package->dependencies);
        kp_strvec_init(&package->artifacts);
        name = registry_string(&doc, url, "package", (int)i, "name", true);
        package->name = kp_strdup(name);
        package->version = kp_strdup(registry_string(&doc, url, "package",
                                                     (int)i, "version", true));
        summary = registry_string(&doc, url, "package", (int)i, "summary", true);
        package->summary = kp_strdup(summary);
        {
            const char *description = registry_string(
                &doc, url, "package", (int)i, "description", false);
            package->description =
                description == NULL ? NULL : kp_strdup(description);
        }
        license = registry_string(&doc, url, "package", (int)i, "license", true);
        package->license = kp_strdup(license);
        contract = registry_string(&doc, url, "package", (int)i, "contract", true);
        package->contract = kp_strdup(contract);
        repository = registry_string(&doc, url, "package", (int)i, "repository",
                                     true);
        package->repository = kp_strdup(repository);
        registry_string_array(&doc, url, "package", (int)i, "arch",
                              &package->arch);
        registry_string_array(&doc, url, "package", (int)i, "platform",
                              &package->platform);
        registry_string_array(&doc, url, "package", (int)i, "boot",
                              &package->boot);
        registry_string_array(&doc, url, "package", (int)i, "dependencies",
                              &package->dependencies);
        registry_string_array(&doc, url, "package", (int)i, "artifacts",
                              &package->artifacts);
        if (!kp_valid_name(package->name) ||
            !kp_valid_semver(package->version))
            kp_die("invalid package entry '%s' in registry %s",
                   package->name, url);
        if (package->description == NULL || package->description[0] == '\0') {
            free(package->description);
            package->description = kp_strdup(package->summary);
        }
        for (size_t j = 0U; j < i; j++) {
            if (strcmp(registry->packages[j].name, package->name) == 0)
                kp_die("duplicate package '%s' in registry %s",
                       package->name, url);
        }
    }
    toml_free(&doc);
    free(url);
}

static const KpRegistryPackage *registry_find(const KpRegistry *registry,
                                               const char *name)
{
    for (size_t i = 0U; i < registry->package_count; i++) {
        if (strcmp(registry->packages[i].name, name) == 0)
            return &registry->packages[i];
    }
    return NULL;
}

static void print_joined(const KpStrVec *values)
{
    if (values->len == 0U) {
        printf("none");
        return;
    }
    for (size_t i = 0U; i < values->len; i++) {
        if (i != 0U)
            printf(", ");
        printf("%s", values->items[i]);
    }
}

int kp_cmd_list(const KpWorkspace *workspace)
{
    KpRegistry registry;
    size_t name_width = 4U;
    size_t version_width = 7U;

    registry_load(workspace, &registry);
    for (size_t i = 0U; i < registry.package_count; i++) {
        size_t name_len = strlen(registry.packages[i].name);
        size_t version_len = strlen(registry.packages[i].version);

        if (name_len > name_width)
            name_width = name_len;
        if (version_len > version_width)
            version_width = version_len;
    }
    printf("%-*s  %-*s  %s\n", (int)name_width, "NAME",
           (int)version_width, "VERSION", "SUMMARY");
    for (size_t i = 0U; i < registry.package_count; i++) {
        const KpRegistryPackage *package = &registry.packages[i];

        printf("%-*s  %-*s  %s\n", (int)name_width, package->name,
               (int)version_width, package->version, package->summary);
    }
    registry_free(&registry);
    return 0;
}

int kp_cmd_explain(const KpWorkspace *workspace, const char *name)
{
    KpRegistry registry;
    const KpRegistryPackage *package;

    registry_load(workspace, &registry);
    package = registry_find(&registry, name);
    if (package == NULL) {
        registry_free(&registry);
        kp_die("package '%s' was not found in the registry", name);
    }
    printf("%s %s\n", package->name, package->version);
    printf("  summary: %s\n", package->summary);
    if (package->description != NULL && package->description[0] != '\0' &&
        strcmp(package->description, package->summary) != 0)
        printf("  description: %s\n", package->description);
    printf("  license: %s\n", package->license);
    printf("  contract: %s\n", package->contract);
    printf("  repository: %s\n", package->repository);
    printf("  arch: ");
    print_joined(&package->arch);
    printf("\n  platform: ");
    print_joined(&package->platform);
    printf("\n  boot: ");
    print_joined(&package->boot);
    printf("\n  dependencies: ");
    print_joined(&package->dependencies);
    printf("\n  artifacts: ");
    print_joined(&package->artifacts);
    printf("\n");
    registry_free(&registry);
    return 0;
}
