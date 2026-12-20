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
    char *ref;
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
    free(package->ref);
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
        base = KPM_DEFAULT_REGISTRY;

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

static int registry_package_compare(const void *left, const void *right)
{
    const KpRegistryPackage *a = left;
    const KpRegistryPackage *b = right;
    int by_name = strcmp(a->name, b->name);

    if (by_name != 0)
        return by_name;
    return kp_semver_compare(b->version, a->version);
}

static void registry_validate_versions(const KpRegistry *registry,
                                       const char *url)
{
    for (size_t i = 0U; i < registry->package_count;) {
        size_t end = i + 1U;

        while (end < registry->package_count &&
               strcmp(registry->packages[end].name,
                      registry->packages[i].name) == 0)
            end++;
        if (end - i > 1U) {
            for (size_t j = i; j < end; j++) {
                if (registry->packages[j].ref == NULL ||
                    registry->packages[j].ref[0] == '\0')
                    kp_die("multi-version package '%s' requires a ref for every version in registry %s",
                           registry->packages[i].name, url);
            }
        }
        i = end;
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
        {
            const char *ref = registry_string(
                &doc, url, "package", (int)i, "ref", false);

            if (ref != NULL && ref[0] == '\0')
                kp_die("empty ref for package '%s' in registry %s",
                       package->name, url);
            if (ref != NULL && strchr(ref, '#') != NULL)
                kp_die("ref for package '%s' must not contain '#' in registry %s",
                       package->name, url);
            if (ref != NULL && strchr(package->repository, '#') != NULL)
                kp_die("package '%s' has both repository fragment and ref in registry %s",
                       package->name, url);
            package->ref = ref == NULL ? NULL : kp_strdup(ref);
        }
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
            if (strcmp(registry->packages[j].name, package->name) == 0 &&
                strcmp(registry->packages[j].version, package->version) == 0)
                kp_die("duplicate package '%s' version '%s' in registry %s",
                       package->name, package->version, url);
        }
    }
    qsort(registry->packages, registry->package_count,
          sizeof(*registry->packages), registry_package_compare);
    registry_validate_versions(registry, url);
    toml_free(&doc);
    free(url);
}

static const KpRegistryPackage *registry_find_match(
    const KpRegistry *registry, const char *name, const char *constraint)
{
    const char *match = constraint == NULL ? "*" : constraint;

    for (size_t i = 0U; i < registry->package_count; i++) {
        if (strcmp(registry->packages[i].name, name) == 0 &&
            kp_semver_satisfies(registry->packages[i].version, match))
            return &registry->packages[i];
    }
    return NULL;
}

static const KpRegistryPackage *registry_find(const KpRegistry *registry,
                                               const char *name)
{
    return registry_find_match(registry, name, "*");
}

static const KpRegistryPackage *registry_find_exact(
    const KpRegistry *registry, const char *name, const char *version)
{
    for (size_t i = 0U; i < registry->package_count; i++) {
        if (strcmp(registry->packages[i].name, name) == 0 &&
            strcmp(registry->packages[i].version, version) == 0)
            return &registry->packages[i];
    }
    return NULL;
}

static char *registry_versions_text(const KpRegistry *registry,
                                    const char *name)
{
    KpStr versions;

    kp_str_init(&versions);
    for (size_t i = 0U; i < registry->package_count; i++) {
        if (strcmp(registry->packages[i].name, name) != 0)
            continue;
        if (versions.len != 0U)
            kp_str_puts(&versions, ", ");
        kp_str_puts(&versions, registry->packages[i].version);
    }
    if (versions.len == 0U)
        kp_str_puts(&versions, "none");
    return kp_str_take(&versions);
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

static void print_registry_package(const KpRegistryPackage *package)
{
    printf("%s %s\n", package->name, package->version);
    printf("  summary: %s\n", package->summary);
    if (package->description != NULL && package->description[0] != '\0' &&
        strcmp(package->description, package->summary) != 0)
        printf("  description: %s\n", package->description);
    printf("  license: %s\n", package->license);
    printf("  contract: %s\n", package->contract);
    printf("  repository: %s\n", package->repository);
    if (package->ref != NULL)
        printf("  ref: %s\n", package->ref);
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
}

int kp_cmd_list(const KpWorkspace *workspace, bool all)
{
    KpRegistry registry;
    size_t name_width = 4U;
    size_t version_width = 7U;

    registry_load(workspace, &registry);
    for (size_t i = 0U; i < registry.package_count; i++) {
        size_t name_len;
        size_t version_len;

        if (!all && i > 0U &&
            strcmp(registry.packages[i].name,
                   registry.packages[i - 1U].name) == 0)
            continue;
        name_len = strlen(registry.packages[i].name);
        version_len = strlen(registry.packages[i].version);
        if (name_len > name_width)
            name_width = name_len;
        if (version_len > version_width)
            version_width = version_len;
    }
    printf("%-*s  %-*s  %s\n", (int)name_width, "NAME",
           (int)version_width, "VERSION", "SUMMARY");
    for (size_t i = 0U; i < registry.package_count; i++) {
        const KpRegistryPackage *package = &registry.packages[i];

        if (!all && i > 0U &&
            strcmp(package->name, registry.packages[i - 1U].name) == 0)
            continue;
        printf("%-*s  %-*s  %s\n", (int)name_width, package->name,
               (int)version_width, package->version, package->summary);
    }
    registry_free(&registry);
    return 0;
}

int kp_cmd_explain(const KpWorkspace *workspace, const char *spec, bool all)
{
    KpRegistry registry;
    const KpRegistryPackage *package;
    const char *at = strchr(spec, '@');
    char *name;
    char *version = NULL;
    bool printed = false;

    if (at != NULL) {
        if (all)
            kp_die("--all cannot be combined with NAME@VERSION");
        name = kp_strndup(spec, (size_t)(at - spec));
        version = kp_strdup(at + 1);
        if (!kp_valid_semver(version))
            kp_die("invalid version '%s' for package '%s'", version, name);
    } else {
        name = kp_strdup(spec);
    }
    if (!kp_valid_name(name))
        kp_die("invalid package name '%s'", name);

    registry_load(workspace, &registry);
    if (version != NULL) {
        package = registry_find_exact(&registry, name, version);
        if (package == NULL) {
            char *versions = registry_versions_text(&registry, name);

            kp_die("package '%s' version '%s' was not found in the registry (available: %s)",
                   name, version, versions);
        }
        print_registry_package(package);
    } else if (all) {
        if (registry_find(&registry, name) == NULL) {
            char *versions = registry_versions_text(&registry, name);

            kp_die("package '%s' was not found in the registry (available: %s)",
                   name, versions);
        }
        for (size_t i = 0U; i < registry.package_count; i++) {
            package = &registry.packages[i];
            if (strcmp(package->name, name) != 0)
                continue;
            if (printed)
                printf("\n");
            print_registry_package(package);
            printed = true;
        }
    } else {
        package = registry_find(&registry, name);
        if (package == NULL)
            kp_die("package '%s' was not found in the registry", name);
        print_registry_package(package);
    }
    registry_free(&registry);
    free(name);
    free(version);
    return 0;
}

struct add_entry {
    char *name;
    char *version;
    char *source;
};

struct add_plan {
    struct add_entry *entries;
    size_t count;
    size_t capacity;
};

static bool workspace_has_package(const KpWorkspace *workspace,
                                  const char *name)
{
    for (size_t i = 0U; i < workspace->package_count; i++) {
        if (strcmp(workspace->packages[i].name, name) == 0)
            return true;
    }
    return false;
}

static struct add_entry *plan_find(struct add_plan *plan, const char *name)
{
    for (size_t i = 0U; i < plan->count; i++) {
        if (strcmp(plan->entries[i].name, name) == 0)
            return &plan->entries[i];
    }
    return NULL;
}

static void plan_add(struct add_plan *plan, const char *name,
                     const char *version, const char *source)
{
    if (plan->count == plan->capacity) {
        plan->capacity = plan->capacity == 0U ? 8U : plan->capacity * 2U;
        plan->entries = kp_realloc(plan->entries,
                                   plan->capacity * sizeof(*plan->entries));
    }
    plan->entries[plan->count].name = kp_strdup(name);
    plan->entries[plan->count].version =
        version == NULL ? NULL : kp_strdup(version);
    plan->entries[plan->count].source = kp_strdup(source);
    plan->count++;
}

static void plan_free(struct add_plan *plan)
{
    for (size_t i = 0U; i < plan->count; i++) {
        free(plan->entries[i].name);
        free(plan->entries[i].version);
        free(plan->entries[i].source);
    }
    free(plan->entries);
    memset(plan, 0, sizeof(*plan));
}

static bool valid_source_spec(const char *source)
{
    size_t prefix;

    if (source == NULL)
        return false;
    if (strncmp(source, "path:", 5U) == 0)
        prefix = 5U;
    else if (strncmp(source, "git:", 4U) == 0)
        prefix = 4U;
    else
        return false;
    if (source[prefix] == '\0')
        return false;
    if (strchr(source, '"') != NULL || strchr(source, '\n') != NULL ||
        strchr(source, '\r') != NULL)
        return false;
    return true;
}

static char *source_from_repository(const char *repository)
{
    KpStr source;

    if (strncmp(repository, "git:", 4U) == 0 ||
        strncmp(repository, "path:", 5U) == 0)
        return kp_strdup(repository);
    kp_str_init(&source);
    kp_str_puts(&source, "git:");
    kp_str_puts(&source, repository);
    return kp_str_take(&source);
}

static char *source_from_package(const KpRegistryPackage *package)
{
    KpStr source;

    if (package->ref == NULL)
        return source_from_repository(package->repository);
    if (strncmp(package->repository, "path:", 5U) == 0)
        kp_die("package '%s' cannot use a path repository with a ref",
               package->name);
    kp_str_init(&source);
    if (strncmp(package->repository, "git:", 4U) == 0)
        kp_str_puts(&source, package->repository);
    else {
        kp_str_puts(&source, "git:");
        kp_str_puts(&source, package->repository);
    }
    kp_str_putc(&source, '#');
    kp_str_puts(&source, package->ref);
    return kp_str_take(&source);
}

static void split_dependency(const char *text, char **name, char **constraint)
{
    size_t length = 0U;
    const char *cursor = text;

    while (cursor[length] != '\0' && cursor[length] != ' ' &&
           cursor[length] != '\t')
        length++;
    if (length == 0U)
        kp_die("empty dependency in registry entry");
    *name = kp_strndup(cursor, length);
    cursor += length;
    while (*cursor == ' ' || *cursor == '\t')
        cursor++;
    *constraint = *cursor == '\0' ? kp_strdup("*") : kp_strdup(cursor);
}

static const KpRegistryPackage *registry_require_match(
    const KpRegistry *registry, const char *name, const char *constraint)
{
    const char *match = constraint == NULL ? "*" : constraint;
    const KpRegistryPackage *package =
        registry_find_match(registry, name, match);

    if (package != NULL)
        return package;
    {
        char *versions = registry_versions_text(registry, name);

        if (strcmp(versions, "none") == 0)
            kp_die("package '%s' was not found in the registry", name);
        kp_die("no version of package '%s' matches '%s' (available: %s)",
               name, match, versions);
    }
}

static void collect_registry_package(const KpRegistry *registry,
                                     const KpWorkspace *workspace,
                                     struct add_plan *plan,
                                     const char *name, const char *constraint,
                                     bool include_deps,
                                     bool allow_existing_root)
{
    const char *match = constraint == NULL ? "*" : constraint;
    struct add_entry *existing = plan_find(plan, name);
    const KpRegistryPackage *package;
    char *source;

    if (existing != NULL) {
        if (existing->version != NULL &&
            !kp_semver_satisfies(existing->version, match))
            kp_die("package '%s' selected version %s conflicts with required constraint %s",
                   name, existing->version, match);
        return;
    }
    if (!allow_existing_root && workspace_has_package(workspace, name))
        return;
    package = registry_require_match(registry, name, match);
    source = source_from_package(package);
    if (!valid_source_spec(source))
        kp_die("registry source '%s' for '%s' is invalid", source, name);
    plan_add(plan, name, package->version, source);
    free(source);

    if (!include_deps)
        return;
    for (size_t i = 0U; i < package->dependencies.len; i++) {
        char *dependency_name;
        char *dependency_constraint;

        split_dependency(package->dependencies.items[i],
                         &dependency_name, &dependency_constraint);
        if (!kp_valid_name(dependency_name) ||
            !kp_valid_constraint(dependency_constraint))
            kp_die("invalid dependency '%s' in package '%s'",
                   package->dependencies.items[i], name);
        collect_registry_package(registry, workspace, plan,
                                 dependency_name, dependency_constraint, true,
                                 false);
        free(dependency_name);
        free(dependency_constraint);
    }
}

struct manifest_line {
    const char *text;
    size_t len;
};

static struct manifest_line *manifest_split_lines(const char *content,
                                                  size_t content_len,
                                                  size_t *out_count)
{
    size_t count = 0U;
    size_t index = 0U;
    size_t start = 0U;
    struct manifest_line *lines;

    for (size_t i = 0U; i < content_len; i++) {
        if (content[i] == '\n')
            count++;
    }
    if (content_len > 0U && content[content_len - 1U] != '\n')
        count++;
    if (out_count != NULL)
        *out_count = count;
    if (count == 0U)
        return NULL;
    lines = kp_calloc(count, sizeof(*lines));
    for (size_t i = 0U; i < content_len; i++) {
        size_t length;

        if (content[i] != '\n')
            continue;
        length = i - start;
        if (length > 0U && content[start + length - 1U] == '\r')
            length--;
        lines[index].text = content + start;
        lines[index].len = length;
        index++;
        start = i + 1U;
    }
    if (start < content_len) {
        size_t length = content_len - start;

        if (length > 0U && content[start + length - 1U] == '\r')
            length--;
        lines[index].text = content + start;
        lines[index].len = length;
        index++;
    }
    if (out_count != NULL)
        *out_count = index;
    return lines;
}

static void manifest_trim(const struct manifest_line *line,
                          const char **text, size_t *len)
{
    size_t start = 0U;
    size_t end = line->len;

    while (start < end && (line->text[start] == ' ' ||
                           line->text[start] == '\t' ||
                           line->text[start] == '\r'))
        start++;
    while (end > start && (line->text[end - 1U] == ' ' ||
                           line->text[end - 1U] == '\t' ||
                           line->text[end - 1U] == '\r'))
        end--;
    *text = line->text + start;
    *len = end - start;
}

static bool manifest_line_is_package(const struct manifest_line *line)
{
    const char *text;
    size_t len;

    manifest_trim(line, &text, &len);
    return len == 11U && memcmp(text, "[[package]]", 11U) == 0;
}

static bool manifest_line_is_section(const struct manifest_line *line)
{
    const char *text;
    size_t len;

    manifest_trim(line, &text, &len);
    return len > 0U && text[0] == '[';
}

static bool manifest_field_value(const struct manifest_line *line,
                                 const char *key, char *out,
                                 size_t out_size)
{
    const char *text;
    size_t len;
    size_t key_len = strlen(key);
    size_t pos;
    size_t value_start;

    manifest_trim(line, &text, &len);
    if (len < key_len || memcmp(text, key, key_len) != 0)
        return false;
    pos = key_len;
    while (pos < len && (text[pos] == ' ' || text[pos] == '\t'))
        pos++;
    if (pos >= len || text[pos] != '=')
        return false;
    pos++;
    while (pos < len && (text[pos] == ' ' || text[pos] == '\t'))
        pos++;
    if (pos >= len || text[pos] != '"')
        return false;
    pos++;
    value_start = pos;
    while (pos < len && text[pos] != '"')
        pos++;
    if (pos >= len)
        return false;
    if (out != NULL) {
        size_t value_len = pos - value_start;

        if (value_len >= out_size)
            return false;
        memcpy(out, text + value_start, value_len);
        out[value_len] = '\0';
    }
    return true;
}

static char *manifest_replace_package_source(const char *content,
                                             size_t content_len,
                                             const char *target,
                                             const char *new_source,
                                             size_t *out_len)
{
    size_t line_count = 0U;
    struct manifest_line *lines =
        manifest_split_lines(content, content_len, &line_count);
    size_t source_line = SIZE_MAX;
    bool found = false;
    KpStr updated;

    for (size_t i = 0U; i < line_count;) {
        if (manifest_line_is_package(&lines[i])) {
            size_t block_end = i + 1U;
            char name[256];
            bool have_name = false;
            size_t source_index = SIZE_MAX;

            while (block_end < line_count &&
                   !manifest_line_is_section(&lines[block_end]))
                block_end++;
            for (size_t k = i + 1U; k < block_end; k++) {
                if (!have_name &&
                    manifest_field_value(&lines[k], "name", name,
                                         sizeof(name)))
                    have_name = true;
                if (manifest_field_value(&lines[k], "source", NULL, 0U))
                    source_index = k;
            }
            if (have_name && strcmp(name, target) == 0) {
                found = true;
                source_line = source_index;
                break;
            }
            i = block_end;
        } else {
            i++;
        }
    }
    free(lines);
    if (!found || source_line == SIZE_MAX)
        kp_die("package '%s' has no source line in the manifest", target);
    kp_str_init(&updated);
    lines = manifest_split_lines(content, content_len, &line_count);
    for (size_t i = 0U; i < line_count; i++) {
        if (i == source_line) {
            const char *text;
            size_t len;
            size_t indent;

            manifest_trim(&lines[i], &text, &len);
            indent = (size_t)(text - lines[i].text);
            for (size_t j = 0U; j < indent; j++)
                kp_str_putc(&updated, lines[i].text[j]);
            kp_str_puts(&updated, "source = \"");
            kp_str_puts(&updated, new_source);
            kp_str_puts(&updated, "\"\n");
        } else {
            kp_str_append(&updated, lines[i].text, lines[i].len);
            kp_str_putc(&updated, '\n');
        }
    }
    free(lines);
    if (out_len != NULL)
        *out_len = updated.len;
    return kp_str_take(&updated);
}

static void apply_add_plan(const KpWorkspace *workspace,
                           const struct add_plan *plan)
{
    char *content = NULL;
    size_t content_len = 0U;
    KpStr updated;

    if (kp_read_file(workspace->manifest_path, &content, &content_len) != 0)
        kp_die("cannot read '%s': %s", workspace->manifest_path,
               strerror(errno));
    for (size_t i = 0U; i < plan->count; i++) {
        const struct add_entry *entry = &plan->entries[i];

        if (!workspace_has_package(workspace, entry->name))
            continue;
        {
            size_t replaced_len = 0U;
            char *replaced = manifest_replace_package_source(
                content, content_len, entry->name, entry->source,
                &replaced_len);

            free(content);
            content = replaced;
            content_len = replaced_len;
        }
    }
    kp_str_init(&updated);
    kp_str_append(&updated, content, content_len);
    if (content_len == 0U || content[content_len - 1U] != '\n')
        kp_str_putc(&updated, '\n');
    for (size_t i = 0U; i < plan->count; i++) {
        const struct add_entry *entry = &plan->entries[i];

        if (workspace_has_package(workspace, entry->name))
            continue;
        kp_str_puts(&updated, "\n[[package]]\nname = \"");
        kp_str_puts(&updated, entry->name);
        kp_str_puts(&updated, "\"\nsource = \"");
        kp_str_puts(&updated, entry->source);
        kp_str_puts(&updated, "\"\n");
    }
    if (kp_write_file_atomic(workspace->manifest_path, updated.data,
                             updated.len) != 0)
        kp_die("cannot write '%s': %s", workspace->manifest_path,
               strerror(errno));
    kp_str_free(&updated);
    free(content);
}

int kp_cmd_add(const KpWorkspace *workspace, const char *name_spec,
               const char *version_option, const char *source_override,
               bool no_deps)
{
    struct add_plan plan;
    KpRegistry registry;
    const char *at = strchr(name_spec, '@');
    char *name = NULL;
    char *version = NULL;
    bool registry_loaded = false;

    memset(&plan, 0, sizeof(plan));
    memset(&registry, 0, sizeof(registry));
    if (at != NULL) {
        if (version_option != NULL)
            kp_die("use either NAME@VERSION or --version, not both");
        name = kp_strndup(name_spec, (size_t)(at - name_spec));
        version = kp_strdup(at + 1);
        if (!kp_valid_semver(version))
            kp_die("invalid version '%s' for package '%s'", version, name);
    } else {
        name = kp_strdup(name_spec);
        if (version_option != NULL) {
            if (!kp_valid_constraint(version_option))
                kp_die("invalid version constraint '%s'", version_option);
            version = kp_strdup(version_option);
        }
    }
    if (!kp_valid_name(name))
        kp_die("invalid package name '%s'", name);

    if (source_override != NULL) {
        if (version != NULL)
            kp_die("--source cannot be combined with a version selector");
        if (workspace_has_package(workspace, name))
            kp_die("package '%s' is already in the workspace", name);
        if (!valid_source_spec(source_override))
            kp_die("invalid source '%s' (expected path:... or git:...)",
                   source_override);
        plan_add(&plan, name, NULL, source_override);
        printf("kpm: note: --source adds only '%s'; add its dependencies explicitly\n",
               name);
    } else {
        if (workspace_has_package(workspace, name) && version == NULL)
            kp_die("package '%s' is already in the workspace", name);
        registry_load(workspace, &registry);
        registry_loaded = true;
        collect_registry_package(&registry, workspace, &plan, name,
                                 version == NULL ? "*" : version, !no_deps,
                                 true);
        if (plan.count == 0U) {
            registry_free(&registry);
            kp_die("package '%s' is already in the workspace", name);
        }
    }
    apply_add_plan(workspace, &plan);
    for (size_t i = 0U; i < plan.count; i++) {
        bool existing = workspace_has_package(workspace,
                                              plan.entries[i].name);

        printf("kpm: %s %s (%s)\n", existing ? "updated" : "added",
               plan.entries[i].name, plan.entries[i].source);
    }
    if (kp_path_exists(workspace->lock_path))
        printf("kpm: run 'kpm sync --update' to refresh kpm.lock and .kpm/vendor\n");
    else
        printf("kpm: run 'kpm sync' to create kpm.lock and .kpm/vendor\n");

    if (registry_loaded)
        registry_free(&registry);
    plan_free(&plan);
    free(name);
    free(version);
    return 0;
}
