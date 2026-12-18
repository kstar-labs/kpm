#define _POSIX_C_SOURCE 200809L

#include "model.h"

#include "sha256.h"
#include "toml.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* -- Small validation and TOML access helpers ----------------------------- */

static bool starts_with(const char *text, const char *prefix)
{
    return strncmp(text, prefix, strlen(prefix)) == 0;
}

static bool is_env_key(const char *key)
{
    if (key == NULL || key[0] == '\0')
        return false;
    if (!(isalpha((unsigned char)key[0]) || key[0] == '_'))
        return false;
    for (size_t i = 1U; key[i] != '\0'; i++) {
        if (!(isalnum((unsigned char)key[i]) || key[i] == '_'))
            return false;
    }
    return !starts_with(key, "KPM_");
}

static void die_at(const char *file, const char *fmt, ...)
{
    va_list ap;
    char detail[768];

    va_start(ap, fmt);
    vsnprintf(detail, sizeof(detail), fmt, ap);
    va_end(ap);
    kp_die("%s: %s", file, detail);
}

static const TomlEntry *want_entry(const TomlDoc *doc, const char *file,
                                   const char *section, int index,
                                   const char *key)
{
    const TomlEntry *entry = toml_get(doc, section, index, key);

    if (entry == NULL)
        die_at(file, "missing [%s].%s", section, key);
    return entry;
}

static const TomlEntry *optional_entry(const TomlDoc *doc,
                                       const char *section, int index,
                                       const char *key)
{
    return toml_get(doc, section, index, key);
}

static const char *want_string(const TomlDoc *doc, const char *file,
                               const char *section, int index,
                               const char *key)
{
    const TomlEntry *entry = want_entry(doc, file, section, index, key);

    if (entry->value.type != TOML_STRING)
        die_at(file, "[%s].%s must be a string", section, key);
    return entry->value.string;
}

static bool want_bool(const TomlDoc *doc, const char *file,
                      const char *section, int index, const char *key)
{
    const TomlEntry *entry = want_entry(doc, file, section, index, key);

    if (entry->value.type != TOML_BOOL)
        die_at(file, "[%s].%s must be a boolean", section, key);
    return entry->value.boolean;
}

static long long want_int(const TomlDoc *doc, const char *file,
                          const char *section, int index, const char *key)
{
    const TomlEntry *entry = want_entry(doc, file, section, index, key);

    if (entry->value.type != TOML_INT)
        die_at(file, "[%s].%s must be an integer", section, key);
    return entry->value.integer;
}

static void require_table(const TomlDoc *doc, const char *file,
                          const char *section, bool required)
{
    if (!toml_section_exists(doc, section)) {
        if (required)
            die_at(file, "missing [%s] section", section);
        return;
    }
    if (toml_section_is_array(doc, section))
        die_at(file, "[%s] must be a table, not an array of tables", section);
}

static void require_array_table(const TomlDoc *doc, const char *file,
                                const char *section, bool required)
{
    if (!toml_section_exists(doc, section)) {
        if (required)
            die_at(file, "missing [[%s]] entries", section);
        return;
    }
    if (!toml_section_is_array(doc, section))
        die_at(file, "[[%s]] must be an array of tables", section);
}

static void read_string_array(const TomlDoc *doc, const char *file,
                              const char *section, int index,
                              const char *key, bool required,
                              bool allow_empty, KpStrVec *out)
{
    const TomlEntry *entry = optional_entry(doc, section, index, key);

    if (entry == NULL) {
        if (required)
            die_at(file, "missing [%s].%s", section, key);
        return;
    }
    if (entry->value.type != TOML_ARRAY)
        die_at(file, "[%s].%s must be an array", section, key);
    if (!allow_empty && entry->value.count == 0U)
        die_at(file, "[%s].%s must not be empty", section, key);
    for (size_t i = 0U; i < entry->value.count; i++) {
        if (entry->value.items[i].type != TOML_STRING ||
            entry->value.items[i].string[0] == '\0')
            die_at(file, "[%s].%s[%zu] must be a non-empty string",
                   section, key, i);
        kp_strvec_push(out, entry->value.items[i].string);
    }
}

static bool is_sha256_hex(const char *text)
{
    if (strlen(text) != 64U)
        return false;
    for (size_t i = 0U; i < 64U; i++) {
        if (!isxdigit((unsigned char)text[i]))
            return false;
    }
    return true;
}

static bool key_in_list(const char *const *keys, const char *key)
{
    for (size_t i = 0U; keys[i] != NULL; i++) {
        if (strcmp(keys[i], key) == 0)
            return true;
    }
    return false;
}

static const char *const package_keys[] = {
    "name", "version", "license", "contract", "repository", "include", NULL
};
static const char *const generate_keys[] = {
    "argv", "version", NULL
};
static const char *const support_keys[] = {
    "arch", "platform", "boot", NULL
};
static const char *const artifact_keys[] = {
    "from", "to", NULL
};
static const char *const dependency_keys[] = {
    "name", "version", NULL
};
static const char *const target_keys[] = {
    "name", "arch", "platform", "boot", NULL
};
static const char *const compile_keys[] = {
    "cflags", "ldflags", NULL
};
static const char *const toolchain_keys[] = {
    "cc", "ar", "objcopy", NULL
};
static const char *const compile_profile_keys[] = {
    "name", "cflags", "include", NULL
};
static const char *const compile_group_keys[] = {
    "name", "sources", "deps", "needs", "profile", "cflags", "include", NULL
};
static const char *const archive_keys[] = {
    "name", "inputs", "output", NULL
};
static const char *const link_target_keys[] = {
    "name", "inputs", "ldflags", "linker_script", "output", "format", NULL
};
static const char *const package_build_keys[] = {
    "cflags", NULL
};
static const char *const command_keys[] = {
    "build", "run", NULL
};
static const char *const build_keys[] = {
    "compiler", "objcopy", "sources", "include", "linker_script", "output", NULL
};
static const char *const workspace_keys[] = {
    "name", "default_target", "targets", "vendor", "registry", NULL
};
static const char *const workspace_package_keys[] = {
    "name", "source", NULL
};

static void reject_unknown_key(const char *file, const TomlEntry *entry)
{
    die_at(file, "unsupported key [%s].%s", entry->section, entry->key);
}

static void validate_package_schema(const TomlDoc *doc, const char *file)
{
    for (size_t i = 0U; i < doc->entry_count; i++) {
        const TomlEntry *entry = &doc->entries[i];

        if (strcmp(entry->section, "package") == 0) {
            if (!key_in_list(package_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "generate") == 0) {
            if (!key_in_list(generate_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "support") == 0) {
            if (!key_in_list(support_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "artifact") == 0) {
            if (!key_in_list(artifact_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "dependency") == 0) {
            if (!key_in_list(dependency_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "build") == 0) {
            if (!key_in_list(package_build_keys, entry->key))
                reject_unknown_key(file, entry);
        } else {
            die_at(file, "unsupported section [%s]", entry->section);
        }
    }
}

static void validate_target_schema(const TomlDoc *doc, const char *file)
{
    for (size_t i = 0U; i < doc->entry_count; i++) {
        const TomlEntry *entry = &doc->entries[i];

        if (strcmp(entry->section, "config") == 0)
            continue;
        if (strcmp(entry->section, "target") == 0) {
            if (!key_in_list(target_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "compile") == 0) {
            if (!key_in_list(compile_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "commands") == 0) {
            if (!key_in_list(command_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "build") == 0) {
            if (!key_in_list(build_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "toolchain") == 0) {
            if (!key_in_list(toolchain_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "compile_profile") == 0) {
            if (!key_in_list(compile_profile_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "compile_group") == 0) {
            if (!key_in_list(compile_group_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "archive") == 0) {
            if (!key_in_list(archive_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "link_target") == 0) {
            if (!key_in_list(link_target_keys, entry->key))
                reject_unknown_key(file, entry);
        } else {
            die_at(file, "unsupported section [%s]", entry->section);
        }
    }
}

static void validate_workspace_schema(const TomlDoc *doc, const char *file)
{
    for (size_t i = 0U; i < doc->entry_count; i++) {
        const TomlEntry *entry = &doc->entries[i];

        if (strcmp(entry->section, "workspace") == 0) {
            if (!key_in_list(workspace_keys, entry->key))
                reject_unknown_key(file, entry);
        } else if (strcmp(entry->section, "package") == 0) {
            if (!key_in_list(workspace_package_keys, entry->key))
                reject_unknown_key(file, entry);
        } else {
            die_at(file, "unsupported section [%s]", entry->section);
        }
    }
}


/* -- Names and version constraints --------------------------------------- */

bool kp_valid_name(const char *name)
{
    if (name == NULL || name[0] == '\0' || !isalnum((unsigned char)name[0]))
        return false;
    for (size_t i = 1U; name[i] != '\0'; i++) {
        if (!(isalnum((unsigned char)name[i]) || name[i] == '_' ||
              name[i] == '-' || name[i] == '.'))
            return false;
    }
    return true;
}

typedef struct {
    unsigned long major;
    unsigned long minor;
    unsigned long patch;
} Semver;

static bool parse_number(const char **cursor, unsigned long *out)
{
    const char *p = *cursor;
    unsigned long value = 0U;

    if (!isdigit((unsigned char)*p))
        return false;
    while (isdigit((unsigned char)*p)) {
        unsigned int digit = (unsigned int)(*p - '0');

        if (value > (ULONG_MAX - digit) / 10U)
            return false;
        value = value * 10U + digit;
        p++;
    }
    *cursor = p;
    *out = value;
    return true;
}

static bool parse_semver(const char *text, Semver *version)
{
    const char *p = text;

    if (p == NULL || !parse_number(&p, &version->major) || *p++ != '.')
        return false;
    if (!parse_number(&p, &version->minor) || *p++ != '.')
        return false;
    if (!parse_number(&p, &version->patch) || *p != '\0')
        return false;
    return true;
}

bool kp_valid_semver(const char *version)
{
    Semver parsed;

    return parse_semver(version, &parsed);
}

static bool parse_semver_partial(const char *text, Semver *version)
{
    const char *p = text;

    memset(version, 0, sizeof(*version));
    if (!parse_number(&p, &version->major))
        return false;
    if (*p == '.') {
        p++;
        if (!parse_number(&p, &version->minor))
            return false;
        if (*p == '.') {
            p++;
            if (!parse_number(&p, &version->patch))
                return false;
        }
    }
    return *p == '\0';
}

static int semver_compare(const Semver *a, const Semver *b)
{
    if (a->major != b->major)
        return a->major < b->major ? -1 : 1;
    if (a->minor != b->minor)
        return a->minor < b->minor ? -1 : 1;
    if (a->patch != b->patch)
        return a->patch < b->patch ? -1 : 1;
    return 0;
}

bool kp_semver_satisfies(const char *version, const char *constraint)
{
    Semver actual;
    Semver lower;
    Semver upper;

    if (!parse_semver(version, &actual) || constraint == NULL)
        return false;
    if (strcmp(constraint, "*") == 0)
        return true;
    if (constraint[0] == '^' || constraint[0] == '~') {
        char kind = constraint[0];

        if (!parse_semver_partial(constraint + 1, &lower))
            return false;
        upper = lower;
        if (kind == '^') {
            if (lower.major > 0U) {
                upper.major = lower.major + 1U;
                upper.minor = 0U;
                upper.patch = 0U;
            } else if (lower.minor > 0U) {
                upper.minor = lower.minor + 1U;
                upper.patch = 0U;
            } else {
                upper.patch = lower.patch + 1U;
            }
        } else {
            upper.minor = lower.minor + 1U;
            upper.patch = 0U;
        }
        return semver_compare(&actual, &lower) >= 0 &&
               semver_compare(&actual, &upper) < 0;
    }
    if (!parse_semver_partial(constraint, &lower))
        return false;
    return semver_compare(&actual, &lower) == 0;
}

static bool valid_constraint(const char *constraint)
{
    if (constraint == NULL || constraint[0] == '\0')
        return false;
    if (strcmp(constraint, "*") == 0)
        return true;
    {
        Semver parsed;

        if (constraint[0] == '^' || constraint[0] == '~')
            return parse_semver_partial(constraint + 1, &parsed);
        return parse_semver_partial(constraint, &parsed);
    }
}

/* -- Target --------------------------------------------------------------- */

static void hash_field(KpStr *buffer, const char *name, const char *value)
{
    kp_str_append(buffer, name, strlen(name) + 1U);
    kp_str_append(buffer, value, strlen(value) + 1U);
}

char *kp_target_config_hash(const KpTarget *target)
{
    KpStr buffer;
    KpStr key;
    char digest[65];

    kp_str_init(&buffer);
    kp_str_init(&key);
    hash_field(&buffer, "target.name", target->name);
    hash_field(&buffer, "target.arch", target->arch);
    hash_field(&buffer, "target.platform", target->platform);
    hash_field(&buffer, "target.boot", target->boot);
    for (size_t i = 0U; i < target->config.len; i++) {
        kp_str_clear(&key);
        kp_str_puts(&key, "config.");
        kp_str_puts(&key, target->config.items[i].key);
        hash_field(&buffer, key.data, target->config.items[i].value);
    }
    for (size_t i = 0U; i < target->cflags.len; i++)
        hash_field(&buffer, "cflags", target->cflags.items[i]);
    for (size_t i = 0U; i < target->ldflags.len; i++)
        hash_field(&buffer, "ldflags", target->ldflags.items[i]);
    for (size_t i = 0U; i < target->compile_profile_count; i++) {
        const KpCompileProfile *profile = &target->compile_profiles[i];

        hash_field(&buffer, "compile_profile.name", profile->name);
        for (size_t j = 0U; j < profile->cflags.len; j++)
            hash_field(&buffer, "compile_profile.cflag", profile->cflags.items[j]);
        for (size_t j = 0U; j < profile->include.len; j++)
            hash_field(&buffer, "compile_profile.include", profile->include.items[j]);
    }
    for (size_t i = 0U; i < target->compile_group_count; i++) {
        const KpCompileGroup *group = &target->compile_groups[i];

        hash_field(&buffer, "compile_group.name", group->name);
        for (size_t j = 0U; j < group->sources.len; j++)
            hash_field(&buffer, "compile_group.source", group->sources.items[j]);
        for (size_t j = 0U; j < group->deps.len; j++)
            hash_field(&buffer, "compile_group.dep", group->deps.items[j]);
        for (size_t j = 0U; j < group->needs.len; j++)
            hash_field(&buffer, "compile_group.need", group->needs.items[j]);
        if (group->profile != NULL)
            hash_field(&buffer, "compile_group.profile", group->profile);
        for (size_t j = 0U; j < group->cflags.len; j++)
            hash_field(&buffer, "compile_group.cflag", group->cflags.items[j]);
        for (size_t j = 0U; j < group->include.len; j++)
            hash_field(&buffer, "compile_group.include", group->include.items[j]);
    }
    for (size_t i = 0U; i < target->archive_count; i++) {
        const KpArchive *archive = &target->archives[i];

        hash_field(&buffer, "archive.name", archive->name);
        for (size_t j = 0U; j < archive->inputs.len; j++)
            hash_field(&buffer, "archive.input", archive->inputs.items[j]);
        hash_field(&buffer, "archive.output", archive->output);
    }
    for (size_t i = 0U; i < target->link_target_count; i++) {
        const KpLinkTarget *link = &target->link_targets[i];

        hash_field(&buffer, "link_target.name", link->name);
        for (size_t j = 0U; j < link->inputs.len; j++)
            hash_field(&buffer, "link_target.input", link->inputs.items[j]);
        for (size_t j = 0U; j < link->ldflags.len; j++)
            hash_field(&buffer, "link_target.ldflag", link->ldflags.items[j]);
        if (link->linker_script != NULL)
            hash_field(&buffer, "link_target.linker_script",
                       link->linker_script);
        hash_field(&buffer, "link_target.output", link->output);
        hash_field(&buffer, "link_target.format", link->format);
    }
    kp_sha256_hex(buffer.data, buffer.len, digest);
    kp_str_free(&buffer);
    kp_str_free(&key);
    return kp_strdup(digest);
}

static void compile_profile_free(KpCompileProfile *profile)
{
    free(profile->name);
    kp_strvec_free(&profile->cflags);
    kp_strvec_free(&profile->include);
    memset(profile, 0, sizeof(*profile));
}

static void compile_group_free(KpCompileGroup *group)
{
    free(group->name);
    free(group->profile);
    kp_strvec_free(&group->sources);
    kp_strvec_free(&group->deps);
    kp_strvec_free(&group->needs);
    kp_strvec_free(&group->cflags);
    kp_strvec_free(&group->include);
    memset(group, 0, sizeof(*group));
}

static void archive_free(KpArchive *archive)
{
    free(archive->name);
    kp_strvec_free(&archive->inputs);
    free(archive->output);
    memset(archive, 0, sizeof(*archive));
}

static void link_target_free(KpLinkTarget *link)
{
    free(link->name);
    kp_strvec_free(&link->inputs);
    kp_strvec_free(&link->ldflags);
    free(link->linker_script);
    free(link->output);
    free(link->format);
    memset(link, 0, sizeof(*link));
}

static void target_free(KpTarget *target)
{
    free(target->name);
    free(target->arch);
    free(target->platform);
    free(target->boot);
    free(target->config_hash);
    free(target->source_path);
    kp_kvvec_free(&target->config);
    kp_strvec_free(&target->cflags);
    kp_strvec_free(&target->ldflags);
    kp_strvec_free(&target->build);
    kp_strvec_free(&target->run);
    free(target->build_compiler);
    free(target->build_objcopy);
    free(target->build_linker_script);
    free(target->build_output);
    kp_strvec_free(&target->build_sources);
    kp_strvec_free(&target->build_include);
    free(target->toolchain_cc);
    free(target->toolchain_ar);
    free(target->toolchain_objcopy);
    for (size_t i = 0U; i < target->compile_profile_count; i++)
        compile_profile_free(&target->compile_profiles[i]);
    free(target->compile_profiles);
    for (size_t i = 0U; i < target->compile_group_count; i++)
        compile_group_free(&target->compile_groups[i]);
    free(target->compile_groups);
    for (size_t i = 0U; i < target->archive_count; i++)
        archive_free(&target->archives[i]);
    free(target->archives);
    for (size_t i = 0U; i < target->link_target_count; i++)
        link_target_free(&target->link_targets[i]);
    free(target->link_targets);
    memset(target, 0, sizeof(*target));
}

static void target_load_file(const char *workspace_root, const char *relative,
                             KpTarget *target)
{
    char *path = kp_path_join(workspace_root, relative);
    TomlDoc doc;
    char error[512];

    memset(target, 0, sizeof(*target));
    kp_kvvec_init(&target->config);
    kp_strvec_init(&target->cflags);
    kp_strvec_init(&target->ldflags);
    kp_strvec_init(&target->build);
    kp_strvec_init(&target->run);
    kp_strvec_init(&target->build_sources);
    kp_strvec_init(&target->build_include);
    if (toml_parse_file(path, &doc, error, sizeof(error)) != 0)
        kp_die("%s", error);
    validate_target_schema(&doc, path);
    require_table(&doc, path, "target", true);
    target->name = kp_strdup(want_string(&doc, path, "target", -1, "name"));
    target->arch = kp_strdup(want_string(&doc, path, "target", -1, "arch"));
    target->platform = kp_strdup(want_string(&doc, path, "target", -1, "platform"));
    target->boot = kp_strdup(want_string(&doc, path, "target", -1, "boot"));
    if (!kp_valid_name(target->name))
        die_at(path, "invalid target name '%s'", target->name);
    if (target->arch[0] == '\0' || target->platform[0] == '\0' ||
        target->boot[0] == '\0')
        die_at(path, "target arch/platform/boot must not be empty");
    require_table(&doc, path, "compile", false);
    require_table(&doc, path, "commands", false);
    require_table(&doc, path, "config", false);
    require_table(&doc, path, "build", false);
    require_table(&doc, path, "toolchain", false);
    require_array_table(&doc, path, "compile_profile", false);
    require_array_table(&doc, path, "compile_group", false);
    require_array_table(&doc, path, "archive", false);
    require_array_table(&doc, path, "link_target", false);
    read_string_array(&doc, path, "compile", -1, "cflags", false, true,
                      &target->cflags);
    read_string_array(&doc, path, "compile", -1, "ldflags", false, true,
                      &target->ldflags);
    read_string_array(&doc, path, "commands", -1, "build", false, false,
                      &target->build);
    read_string_array(&doc, path, "commands", -1, "run", false, false,
                      &target->run);
    if (toml_section_exists(&doc, "build")) {
        const TomlEntry *entry;

        target->has_build = true;
        entry = optional_entry(&doc, "build", -1, "compiler");
        if (entry == NULL) {
            target->build_compiler = kp_strdup("cc");
        } else if (entry->value.type != TOML_STRING ||
                   entry->value.string[0] == '\0') {
            die_at(path, "[build].compiler must be a non-empty string");
        } else {
            target->build_compiler = kp_strdup(entry->value.string);
        }
        entry = optional_entry(&doc, "build", -1, "objcopy");
        if (entry == NULL) {
            target->build_objcopy = kp_strdup("objcopy");
        } else if (entry->value.type != TOML_STRING ||
                   entry->value.string[0] == '\0') {
            die_at(path, "[build].objcopy must be a non-empty string");
        } else {
            target->build_objcopy = kp_strdup(entry->value.string);
        }
        entry = optional_entry(&doc, "build", -1, "linker_script");
        if (entry != NULL) {
            if (entry->value.type != TOML_STRING ||
                !kp_is_safe_relpath(entry->value.string))
                die_at(path, "[build].linker_script must be a safe relative path");
            target->build_linker_script = kp_strdup(entry->value.string);
        }
        entry = optional_entry(&doc, "build", -1, "output");
        if (entry == NULL) {
            KpStr output;

            kp_str_init(&output);
            kp_str_puts(&output, "build/");
            kp_str_puts(&output, target->name);
            kp_str_puts(&output, ".bin");
            target->build_output = kp_str_take(&output);
        } else if (entry->value.type != TOML_STRING ||
                   !kp_is_safe_relpath(entry->value.string)) {
            die_at(path, "[build].output must be a safe relative path");
        } else {
            target->build_output = kp_strdup(entry->value.string);
        }
        read_string_array(&doc, path, "build", -1, "sources", true, false,
                          &target->build_sources);
        read_string_array(&doc, path, "build", -1, "include", false, true,
                          &target->build_include);
        for (size_t i = 0U; i < target->build_sources.len; i++) {
            if (!kp_is_safe_relpath(target->build_sources.items[i]))
                die_at(path, "[build].sources[%zu] must be a safe relative path",
                       i);
        }
        for (size_t i = 0U; i < target->build_include.len; i++) {
            if (!kp_is_safe_relpath(target->build_include.items[i]))
                die_at(path, "[build].include[%zu] must be a safe relative path",
                       i);
        }
    }
    target->toolchain_cc = kp_strdup("cc");
    target->toolchain_ar = kp_strdup("ar");
    target->toolchain_objcopy = kp_strdup("objcopy");
    if (toml_section_exists(&doc, "toolchain")) {
        const TomlEntry *entry = optional_entry(&doc, "toolchain", -1, "cc");

        if (entry != NULL) {
            if (entry->value.type != TOML_STRING ||
                entry->value.string[0] == '\0')
                die_at(path, "[toolchain].cc must be a non-empty string");
            free(target->toolchain_cc);
            target->toolchain_cc = kp_strdup(entry->value.string);
        }
        entry = optional_entry(&doc, "toolchain", -1, "ar");
        if (entry != NULL) {
            if (entry->value.type != TOML_STRING ||
                entry->value.string[0] == '\0')
                die_at(path, "[toolchain].ar must be a non-empty string");
            free(target->toolchain_ar);
            target->toolchain_ar = kp_strdup(entry->value.string);
        }
        entry = optional_entry(&doc, "toolchain", -1, "objcopy");
        if (entry != NULL) {
            if (entry->value.type != TOML_STRING ||
                entry->value.string[0] == '\0')
                die_at(path, "[toolchain].objcopy must be a non-empty string");
            free(target->toolchain_objcopy);
            target->toolchain_objcopy = kp_strdup(entry->value.string);
        }
    }
    target->compile_profile_count = toml_array_count(&doc, "compile_profile");
    target->compile_profiles = kp_calloc(target->compile_profile_count,
                                         sizeof(*target->compile_profiles));
    for (size_t i = 0U; i < target->compile_profile_count; i++) {
        KpCompileProfile *profile = &target->compile_profiles[i];
        int idx = (int)i;

        kp_strvec_init(&profile->cflags);
        kp_strvec_init(&profile->include);
        profile->name = kp_strdup(want_string(&doc, path, "compile_profile",
                                              idx, "name"));
        if (!kp_valid_name(profile->name))
            die_at(path, "invalid compile profile name '%s'", profile->name);
        for (size_t j = 0U; j < i; j++) {
            if (strcmp(target->compile_profiles[j].name, profile->name) == 0)
                die_at(path, "duplicate compile profile '%s'", profile->name);
        }
        read_string_array(&doc, path, "compile_profile", idx, "cflags", false,
                          true, &profile->cflags);
        read_string_array(&doc, path, "compile_profile", idx, "include", false,
                          true, &profile->include);
        for (size_t j = 0U; j < profile->include.len; j++) {
            if (!kp_is_safe_relpath(profile->include.items[j]))
                die_at(path, "[compile_profile].include[%zu] must be a safe relative path",
                       j);
        }
    }
    target->compile_group_count = toml_array_count(&doc, "compile_group");
    target->compile_groups = kp_calloc(target->compile_group_count,
                                       sizeof(*target->compile_groups));
    for (size_t i = 0U; i < target->compile_group_count; i++) {
        KpCompileGroup *group = &target->compile_groups[i];
        int idx = (int)i;

        kp_strvec_init(&group->sources);
        kp_strvec_init(&group->deps);
        kp_strvec_init(&group->needs);
        kp_strvec_init(&group->cflags);
        kp_strvec_init(&group->include);
        group->name = kp_strdup(want_string(&doc, path, "compile_group", idx,
                                            "name"));
        if (!kp_valid_name(group->name))
            die_at(path, "invalid compile group name '%s'", group->name);
        for (size_t j = 0U; j < i; j++) {
            if (strcmp(target->compile_groups[j].name, group->name) == 0)
                die_at(path, "duplicate compile group '%s'", group->name);
        }
        read_string_array(&doc, path, "compile_group", idx, "sources", true,
                          false, &group->sources);
        read_string_array(&doc, path, "compile_group", idx, "deps", false,
                          true, &group->deps);
        read_string_array(&doc, path, "compile_group", idx, "needs", false,
                          true, &group->needs);
        {
            const TomlEntry *entry = optional_entry(&doc, "compile_group",
                                                    idx, "profile");

            if (entry != NULL) {
                if (entry->value.type != TOML_STRING ||
                    entry->value.string[0] == '\0')
                    die_at(path, "[compile_group].profile must be a non-empty string");
                group->profile = kp_strdup(entry->value.string);
            }
        }
        read_string_array(&doc, path, "compile_group", idx, "cflags", false,
                          true, &group->cflags);
        read_string_array(&doc, path, "compile_group", idx, "include", false,
                          true, &group->include);
        for (size_t j = 0U; j < group->sources.len; j++) {
            if (!kp_is_safe_relpath(group->sources.items[j]))
                die_at(path, "[compile_group].sources[%zu] must be a safe relative path",
                       j);
        }
        for (size_t j = 0U; j < group->include.len; j++) {
            if (!kp_is_safe_relpath(group->include.items[j]))
                die_at(path, "[compile_group].include[%zu] must be a safe relative path",
                       j);
        }
        for (size_t j = 0U; j < group->deps.len; j++) {
            if (!kp_valid_name(group->deps.items[j]))
                die_at(path, "invalid compile group dependency '%s'",
                       group->deps.items[j]);
        }
        for (size_t j = 0U; j < group->needs.len; j++) {
            if (!kp_valid_name(group->needs.items[j]))
                die_at(path, "invalid compile group link dependency '%s'",
                       group->needs.items[j]);
        }
        if (group->profile != NULL) {
            bool found = false;

            for (size_t j = 0U; j < target->compile_profile_count; j++) {
                if (strcmp(target->compile_profiles[j].name,
                           group->profile) == 0) {
                    found = true;
                    break;
                }
            }
            if (!found)
                die_at(path, "compile group '%s' references unknown profile '%s'",
                       group->name, group->profile);
        }
    }
    target->archive_count = toml_array_count(&doc, "archive");
    target->archives = kp_calloc(target->archive_count,
                                 sizeof(*target->archives));
    for (size_t i = 0U; i < target->archive_count; i++) {
        KpArchive *archive = &target->archives[i];
        int idx = (int)i;

        kp_strvec_init(&archive->inputs);
        archive->name = kp_strdup(want_string(&doc, path, "archive", idx,
                                              "name"));
        if (!kp_valid_name(archive->name))
            die_at(path, "invalid archive name '%s'", archive->name);
        for (size_t j = 0U; j < i; j++) {
            if (strcmp(target->archives[j].name, archive->name) == 0)
                die_at(path, "duplicate archive '%s'", archive->name);
        }
        for (size_t j = 0U; j < target->compile_group_count; j++) {
            if (strcmp(target->compile_groups[j].name, archive->name) == 0)
                die_at(path, "archive '%s' conflicts with compile group name",
                       archive->name);
        }
        read_string_array(&doc, path, "archive", idx, "inputs", true, false,
                          &archive->inputs);
        for (size_t j = 0U; j < archive->inputs.len; j++) {
            bool found = false;

            if (!kp_valid_name(archive->inputs.items[j]))
                die_at(path, "invalid archive input '%s'",
                       archive->inputs.items[j]);
            for (size_t k = 0U; k < target->compile_group_count; k++) {
                if (strcmp(target->compile_groups[k].name,
                           archive->inputs.items[j]) == 0) {
                    found = true;
                    break;
                }
            }
            if (!found)
                die_at(path, "archive '%s' references unknown compile group '%s'",
                       archive->name, archive->inputs.items[j]);
        }
        archive->output = kp_strdup(want_string(&doc, path, "archive", idx,
                                                "output"));
        if (!kp_is_safe_relpath(archive->output))
            die_at(path, "[archive].output must be a safe relative path");
    }
    target->link_target_count = toml_array_count(&doc, "link_target");
    target->link_targets = kp_calloc(target->link_target_count,
                                     sizeof(*target->link_targets));
    for (size_t i = 0U; i < target->link_target_count; i++) {
        KpLinkTarget *link = &target->link_targets[i];
        int idx = (int)i;
        const TomlEntry *entry;

        kp_strvec_init(&link->inputs);
        kp_strvec_init(&link->ldflags);
        link->name = kp_strdup(want_string(&doc, path, "link_target", idx,
                                           "name"));
        if (!kp_valid_name(link->name))
            die_at(path, "invalid link target name '%s'", link->name);
        for (size_t j = 0U; j < i; j++) {
            if (strcmp(target->link_targets[j].name, link->name) == 0)
                die_at(path, "duplicate link target '%s'", link->name);
        }
        read_string_array(&doc, path, "link_target", idx, "inputs", true,
                          false, &link->inputs);
        read_string_array(&doc, path, "link_target", idx, "ldflags", false,
                          true, &link->ldflags);
        for (size_t j = 0U; j < link->inputs.len; j++) {
            if (link->inputs.items[j][0] == '-')
                continue;
            if (!kp_valid_name(link->inputs.items[j]))
                die_at(path, "invalid link target input '%s'",
                       link->inputs.items[j]);
        }
        entry = optional_entry(&doc, "link_target", idx, "linker_script");
        if (entry != NULL) {
            if (entry->value.type != TOML_STRING ||
                !kp_is_safe_relpath(entry->value.string))
                die_at(path, "[link_target].linker_script must be a safe relative path");
            link->linker_script = kp_strdup(entry->value.string);
        }
        link->output = kp_strdup(want_string(&doc, path, "link_target", idx,
                                             "output"));
        if (!kp_is_safe_relpath(link->output))
            die_at(path, "[link_target].output must be a safe relative path");
        entry = optional_entry(&doc, "link_target", idx, "format");
        if (entry == NULL) {
            link->format = kp_strdup("binary");
        } else {
            if (entry->value.type != TOML_STRING ||
                (strcmp(entry->value.string, "binary") != 0 &&
                 strcmp(entry->value.string, "elf") != 0))
                die_at(path, "[link_target].format must be 'binary' or 'elf'");
            link->format = kp_strdup(entry->value.string);
        }
    }
    for (size_t i = 0U; i < target->link_target_count; i++) {
        for (size_t j = 0U; j < target->link_targets[i].inputs.len; j++) {
            const char *input = target->link_targets[i].inputs.items[j];
            bool found = false;

            if (input[0] == '-')
                continue;
            for (size_t k = 0U; k < target->compile_group_count; k++) {
                if (strcmp(target->compile_groups[k].name, input) == 0) {
                    found = true;
                    break;
                }
            }
            for (size_t k = 0U; !found && k < target->archive_count; k++) {
                if (strcmp(target->archives[k].name, input) == 0)
                    found = true;
            }
            if (!found)
                die_at(path, "link target '%s' references unknown input '%s'",
                       target->link_targets[i].name, input);
        }
    }
    for (size_t i = 0U; i < target->compile_group_count; i++) {
        for (size_t j = 0U; j < target->compile_groups[i].needs.len; j++) {
            bool found = false;

            for (size_t k = 0U; k < target->link_target_count; k++) {
                if (strcmp(target->link_targets[k].name,
                           target->compile_groups[i].needs.items[j]) == 0) {
                    found = true;
                    break;
                }
            }
            if (!found)
                die_at(path, "compile group '%s' needs unknown link target '%s'",
                       target->compile_groups[i].name,
                       target->compile_groups[i].needs.items[j]);
        }
    }
    if (toml_section_exists(&doc, "config")) {
        for (size_t i = 0U; i < doc.entry_count; i++) {
            const TomlEntry *entry = &doc.entries[i];

            if (strcmp(entry->section, "config") != 0)
                continue;
            if (entry->value.type != TOML_STRING)
                die_at(path, "[config].%s must be a string", entry->key);
            if (!is_env_key(entry->key))
                die_at(path, "invalid config environment key '%s'",
                       entry->key);
            kp_kvvec_put(&target->config, entry->key, entry->value.string);
        }
    }
    kp_kvvec_sort(&target->config);
    target->config_hash = kp_target_config_hash(target);
    target->source_path = kp_strdup(path);
    toml_free(&doc);
    free(path);
}

static KpTarget *workspace_find_target_mut(KpWorkspace *workspace,
                                           const char *name)
{
    for (size_t i = 0U; i < workspace->target_count; i++) {
        if (strcmp(workspace->targets[i].name, name) == 0)
            return &workspace->targets[i];
    }
    return NULL;
}

const KpTarget *kp_workspace_find_target(const KpWorkspace *workspace,
                                        const char *name)
{
    for (size_t i = 0U; i < workspace->target_count; i++) {
        if (strcmp(workspace->targets[i].name, name) == 0)
            return &workspace->targets[i];
    }
    return NULL;
}

bool kp_package_supports_target(const KpPackageSpec *package,
                                const KpTarget *target)
{
    if (!kp_strvec_contains(&package->support_arch, "any") &&
        !kp_strvec_contains(&package->support_arch, target->arch))
        return false;
    if (!kp_strvec_contains(&package->support_platform, "any") &&
        !kp_strvec_contains(&package->support_platform, target->platform))
        return false;
    if (package->support_boot.len != 0U &&
        !kp_strvec_contains(&package->support_boot, "any") &&
        !kp_strvec_contains(&package->support_boot, target->boot))
        return false;
    return true;
}

/* -- Package manifest ----------------------------------------------------- */

void kp_package_free(KpPackageSpec *package)
{
    if (package == NULL)
        return;
    free(package->name);
    free(package->version);
    free(package->license);
    free(package->contract);
    free(package->repository);
    free(package->generator_version);
    free(package->manifest_hash);
    kp_strvec_free(&package->include);
    kp_strvec_free(&package->build_cflags);
    kp_strvec_free(&package->generator);
    kp_strvec_free(&package->support_arch);
    kp_strvec_free(&package->support_platform);
    kp_strvec_free(&package->support_boot);
    for (size_t i = 0U; i < package->artifact_count; i++) {
        free(package->artifacts[i].from);
        free(package->artifacts[i].to);
    }
    free(package->artifacts);
    for (size_t i = 0U; i < package->dependency_count; i++) {
        free(package->dependencies[i].name);
        free(package->dependencies[i].version);
    }
    free(package->dependencies);
    memset(package, 0, sizeof(*package));
}

static bool valid_include_path(const char *path)
{
    return strcmp(path, ".") == 0 || kp_is_safe_relpath(path);
}

KpPackageSpec *kp_package_load(const char *dir)
{
    KpPackageSpec *package = kp_calloc(1U, sizeof(*package));
    char *path = kp_path_join(dir, KPM_PACKAGE_FILE);
    TomlDoc doc;
    char error[512];
    char digest[65];

    kp_strvec_init(&package->include);
    kp_strvec_init(&package->build_cflags);
    kp_strvec_init(&package->generator);
    kp_strvec_init(&package->support_arch);
    kp_strvec_init(&package->support_platform);
    kp_strvec_init(&package->support_boot);
    if (toml_parse_file(path, &doc, error, sizeof(error)) != 0)
        kp_die("%s", error);
    validate_package_schema(&doc, path);
    require_table(&doc, path, "package", true);
    require_table(&doc, path, "generate", false);
    require_table(&doc, path, "support", true);
    require_table(&doc, path, "build", false);
    if (toml_section_is_array(&doc, "build"))
        die_at(path, "[[build]] is not supported; a package has one [build] table");
    package->name = kp_strdup(want_string(&doc, path, "package", -1, "name"));
    package->version = kp_strdup(want_string(&doc, path, "package", -1, "version"));
    package->license = kp_strdup(want_string(&doc, path, "package", -1, "license"));
    package->contract = kp_strdup(want_string(&doc, path, "package", -1, "contract"));
    package->repository = kp_strdup(want_string(&doc, path, "package", -1, "repository"));
    if (!kp_valid_name(package->name))
        die_at(path, "invalid package name '%s'", package->name);
    if (!kp_valid_semver(package->version))
        die_at(path, "invalid package version '%s'", package->version);
    if (package->license[0] == '\0' || package->contract[0] == '\0' ||
        package->repository[0] == '\0')
        die_at(path, "license/contract/repository must not be empty");
    read_string_array(&doc, path, "package", -1, "include", true, false,
                      &package->include);
    for (size_t i = 0U; i < package->include.len; i++) {
        if (!valid_include_path(package->include.items[i]))
            die_at(path, "include path '%s' is unsafe",
                   package->include.items[i]);
    }
    if (toml_section_exists(&doc, "build"))
        read_string_array(&doc, path, "build", -1, "cflags", true, false,
                          &package->build_cflags);
    if (toml_section_exists(&doc, "generate")) {
        read_string_array(&doc, path, "generate", -1, "argv", true, false,
                          &package->generator);
        package->generator_version =
            kp_strdup(want_string(&doc, path, "generate", -1, "version"));
        if (package->generator_version[0] == '\0')
            die_at(path, "[generate].version must not be empty");
    } else {
        package->generator_version = kp_strdup("");
    }
    read_string_array(&doc, path, "support", -1, "arch", true, false,
                      &package->support_arch);
    read_string_array(&doc, path, "support", -1, "platform", true, false,
                      &package->support_platform);
    read_string_array(&doc, path, "support", -1, "boot", false, true,
                      &package->support_boot);

    require_array_table(&doc, path, "artifact", true);
    package->artifact_count = toml_array_count(&doc, "artifact");
    if (package->artifact_count == 0U)
        die_at(path, "at least one [[artifact]] is required");
    package->artifacts = kp_calloc(package->artifact_count,
                                   sizeof(*package->artifacts));
    for (size_t i = 0U; i < package->artifact_count; i++) {
        const char *from = want_string(&doc, path, "artifact", (int)i, "from");
        const char *to = want_string(&doc, path, "artifact", (int)i, "to");

        if (!kp_is_safe_relpath(from) || !kp_is_safe_relpath(to))
            die_at(path, "artifact from/to must be safe relative paths");
        for (size_t previous = 0U; previous < i; previous++) {
            if (strcmp(package->artifacts[previous].to, to) == 0)
                die_at(path, "duplicate artifact target '%s'", to);
        }
        package->artifacts[i].from = kp_strdup(from);
        package->artifacts[i].to = kp_strdup(to);
    }

    if (toml_section_exists(&doc, "dependency")) {
        require_array_table(&doc, path, "dependency", false);
        package->dependency_count = toml_array_count(&doc, "dependency");
        package->dependencies = kp_calloc(package->dependency_count,
                                          sizeof(*package->dependencies));
        for (size_t i = 0U; i < package->dependency_count; i++) {
            const char *name = want_string(&doc, path, "dependency", (int)i, "name");
            const TomlEntry *version_entry =
                optional_entry(&doc, "dependency", (int)i, "version");
            const char *constraint;

            if (!kp_valid_name(name))
                die_at(path, "invalid dependency name '%s'", name);
            if (version_entry == NULL) {
                constraint = "*";
            } else if (version_entry->value.type == TOML_STRING) {
                constraint = version_entry->value.string;
            } else {
                die_at(path, "[dependency].version must be a string");
                constraint = "";
            }
            if (!valid_constraint(constraint))
                die_at(path, "invalid dependency constraint '%s'", constraint);
            for (size_t previous = 0U; previous < i; previous++) {
                if (strcmp(package->dependencies[previous].name, name) == 0)
                    die_at(path, "duplicate dependency '%s'", name);
            }
            package->dependencies[i].name = kp_strdup(name);
            package->dependencies[i].version = kp_strdup(constraint);
        }
    }
    if (kp_sha256_file(path, digest) != 0)
        die_at(path, "cannot hash manifest: %s", strerror(errno));
    package->manifest_hash = kp_strdup(digest);
    toml_free(&doc);
    free(path);
    return package;
}

/* -- Workspace ------------------------------------------------------------ */

static char *find_workspace_root(const char *start)
{
    char *directory = kp_realpath_owned(start);
    char *probe;

    if (directory == NULL)
        kp_die("cannot resolve workspace directory '%s': %s",
               start, strerror(errno));
    probe = kp_strdup(directory);
    for (;;) {
        char *candidate = kp_path_join(directory, KPM_WORKSPACE_FILE);

        if (kp_path_exists(candidate)) {
            free(candidate);
            free(probe);
            return directory;
        }
        free(candidate);
        {
            char *parent = kp_dirname_owned(probe);

            if (strcmp(parent, probe) == 0) {
                free(parent);
                break;
            }
            free(probe);
            probe = parent;
        }
    }
    kp_die("no %s found in '%s' or any parent directory",
           KPM_WORKSPACE_FILE, start);
    (void)probe;
    return NULL;
}

static void parse_package_source(const char *file, const char *raw,
                                 KpPackageSource *source)
{
    memset(source, 0, sizeof(*source));
    source->raw = kp_strdup(raw);
    if (starts_with(raw, "path:")) {
        source->kind = KP_SOURCE_PATH;
        source->path = kp_strdup(raw + 5);
        if (source->path[0] == '\0')
            die_at(file, "empty path source '%s'", raw);
    } else if (starts_with(raw, "git:")) {
        const char *rest = raw + 4;
        const char *hash = strchr(rest, '#');

        source->kind = KP_SOURCE_GIT;
        if (hash == NULL) {
            source->url = kp_strdup(rest);
        } else {
            source->url = kp_strndup(rest, (size_t)(hash - rest));
            source->ref = kp_strdup(hash + 1);
            if (source->ref[0] == '\0')
                die_at(file, "empty git ref in source '%s'", raw);
        }
        if (source->url[0] == '\0')
            die_at(file, "empty git source '%s'", raw);
    } else {
        die_at(file, "unsupported package source '%s' (expected path: or git:)",
               raw);
    }
}

static void package_source_free(KpPackageSource *source)
{
    free(source->name);
    free(source->raw);
    free(source->path);
    free(source->url);
    free(source->ref);
    memset(source, 0, sizeof(*source));
}

void kp_workspace_load(const char *cwd, KpWorkspace *workspace)
{
    TomlDoc doc;
    char error[512];
    char **targets = NULL;
    size_t target_count = 0U;

    memset(workspace, 0, sizeof(*workspace));
    workspace->root = find_workspace_root(cwd);
    workspace->manifest_path = kp_path_join(workspace->root, KPM_WORKSPACE_FILE);
    workspace->lock_path = kp_path_join(workspace->root, KPM_LOCK_FILE);
    kp_strvec_init(&workspace->target_files);
    if (toml_parse_file(workspace->manifest_path, &doc, error, sizeof(error)) != 0)
        kp_die("%s", error);
    validate_workspace_schema(&doc, workspace->manifest_path);
    require_table(&doc, workspace->manifest_path, "workspace", true);
    workspace->name = kp_strdup(want_string(&doc, workspace->manifest_path,
                                           "workspace", -1, "name"));
    workspace->default_target = kp_strdup(want_string(&doc, workspace->manifest_path,
                                                      "workspace", -1, "default_target"));
    if (!kp_valid_name(workspace->name))
        die_at(workspace->manifest_path, "invalid workspace name '%s'",
               workspace->name);
    if (!kp_valid_name(workspace->default_target))
        die_at(workspace->manifest_path, "invalid default target '%s'",
               workspace->default_target);
    {
        const TomlEntry *vendor =
            optional_entry(&doc, "workspace", -1, "vendor");

        if (vendor == NULL) {
            workspace->vendor_rel = kp_strdup(".kpm/vendor");
        } else {
            if (vendor->value.type != TOML_STRING)
                die_at(workspace->manifest_path,
                       "[workspace].vendor must be a string");
            workspace->vendor_rel = kp_strdup(vendor->value.string);
        }
        if (!kp_is_safe_relpath(workspace->vendor_rel))
            die_at(workspace->manifest_path, "unsafe vendor path '%s'",
                   workspace->vendor_rel);
    }
    workspace->vendor_abs = kp_path_join(workspace->root, workspace->vendor_rel);
    {
        const TomlEntry *registry =
            optional_entry(&doc, "workspace", -1, "registry");

        if (registry != NULL) {
            if (registry->value.type != TOML_STRING)
                die_at(workspace->manifest_path,
                       "[workspace].registry must be a string");
            workspace->registry = kp_strdup(registry->value.string);
        }
    }
    {
        const TomlEntry *targets_entry =
            want_entry(&doc, workspace->manifest_path, "workspace", -1, "targets");

        if (targets_entry->value.type != TOML_ARRAY ||
            targets_entry->value.count == 0U)
            die_at(workspace->manifest_path,
                   "[workspace].targets must be a non-empty array");
        target_count = targets_entry->value.count;
        targets = kp_calloc(target_count, sizeof(*targets));
        for (size_t i = 0U; i < target_count; i++) {
            const TomlValue *item = &targets_entry->value.items[i];

            if (item->type != TOML_STRING || item->string[0] == '\0')
                die_at(workspace->manifest_path,
                       "[workspace].targets[%zu] must be a non-empty string",
                       i);
            if (!kp_is_safe_relpath(item->string))
                die_at(workspace->manifest_path,
                       "unsafe target path '%s'", item->string);
            targets[i] = kp_strdup(item->string);
            kp_strvec_push(&workspace->target_files, item->string);
        }
        workspace->targets = kp_calloc(target_count, sizeof(*workspace->targets));
        workspace->target_count = target_count;
        for (size_t i = 0U; i < target_count; i++) {
            target_load_file(workspace->root, targets[i], &workspace->targets[i]);
            for (size_t j = 0U; j < i; j++) {
                if (strcmp(workspace->targets[i].name,
                           workspace->targets[j].name) == 0)
                    die_at(workspace->manifest_path,
                           "duplicate target name '%s'",
                           workspace->targets[i].name);
            }
        }
        if (workspace_find_target_mut(workspace,
                                      workspace->default_target) == NULL)
            die_at(workspace->manifest_path,
                   "default target '%s' is not listed in targets",
                   workspace->default_target);
        for (size_t i = 0U; i < target_count; i++)
            free(targets[i]);
        free(targets);
    }
    require_array_table(&doc, workspace->manifest_path, "package", false);
    workspace->package_count = toml_array_count(&doc, "package");
    workspace->packages = kp_calloc(workspace->package_count,
                                    sizeof(*workspace->packages));
    for (size_t i = 0U; i < workspace->package_count; i++) {
        const char *name = want_string(&doc, workspace->manifest_path,
                                       "package", (int)i, "name");
        const char *source = want_string(&doc, workspace->manifest_path,
                                         "package", (int)i, "source");

        if (!kp_valid_name(name))
            die_at(workspace->manifest_path, "invalid package name '%s'", name);
        for (size_t j = 0U; j < i; j++) {
            if (strcmp(workspace->packages[j].name, name) == 0)
                die_at(workspace->manifest_path,
                       "duplicate package '%s' in workspace", name);
        }
        parse_package_source(workspace->manifest_path, source,
                             &workspace->packages[i]);
        workspace->packages[i].name = kp_strdup(name);
    }
    toml_free(&doc);
}

void kp_workspace_free(KpWorkspace *workspace)
{
    free(workspace->root);
    free(workspace->manifest_path);
    free(workspace->lock_path);
    free(workspace->name);
    free(workspace->default_target);
    free(workspace->vendor_rel);
    free(workspace->vendor_abs);
    free(workspace->registry);
    for (size_t i = 0U; i < workspace->package_count; i++)
        package_source_free(&workspace->packages[i]);
    free(workspace->packages);
    kp_strvec_free(&workspace->target_files);
    for (size_t i = 0U; i < workspace->target_count; i++)
        target_free(&workspace->targets[i]);
    free(workspace->targets);
    memset(workspace, 0, sizeof(*workspace));
}

/* -- Lockfile ------------------------------------------------------------- */

static void lock_package_free(KpLockPackage *package)
{
    free(package->name);
    free(package->version);
    free(package->license);
    free(package->contract);
    free(package->repository);
    free(package->source);
    free(package->source_commit);
    free(package->generator_version);
    free(package->manifest_hash);
    kp_strvec_free(&package->generator);
    kp_strvec_free(&package->include);
    kp_strvec_free(&package->build_cflags);
    memset(package, 0, sizeof(*package));
}

static void lock_target_free(KpLockTarget *target)
{
    free(target->name);
    free(target->arch);
    free(target->platform);
    free(target->boot);
    free(target->config_hash);
    kp_strvec_free(&target->cflags);
    kp_strvec_free(&target->ldflags);
    memset(target, 0, sizeof(*target));
}

void kp_lock_free(KpLock *lock)
{
    free(lock->kpm_version);
    free(lock->hash_algorithm);
    free(lock->workspace);
    free(lock->default_target);
    free(lock->vendor);
    for (size_t i = 0U; i < lock->package_count; i++)
        lock_package_free(&lock->packages[i]);
    free(lock->packages);
    for (size_t i = 0U; i < lock->target_count; i++)
        lock_target_free(&lock->targets[i]);
    free(lock->targets);
    for (size_t i = 0U; i < lock->artifact_count; i++) {
        free(lock->artifacts[i].package);
        free(lock->artifacts[i].path);
        free(lock->artifacts[i].sha256);
    }
    free(lock->artifacts);
    for (size_t i = 0U; i < lock->dependency_count; i++) {
        free(lock->dependencies[i].package);
        free(lock->dependencies[i].name);
        free(lock->dependencies[i].constraint);
        free(lock->dependencies[i].resolved);
    }
    free(lock->dependencies);
    memset(lock, 0, sizeof(*lock));
}

static void lock_load_package(TomlDoc *doc, const char *file, size_t index,
                              KpLockPackage *package)
{
    int idx = (int)index;

    kp_strvec_init(&package->generator);
    kp_strvec_init(&package->include);
    kp_strvec_init(&package->build_cflags);
    package->name = kp_strdup(want_string(doc, file, "package", idx, "name"));
    package->version = kp_strdup(want_string(doc, file, "package", idx, "version"));
    package->license = kp_strdup(want_string(doc, file, "package", idx, "license"));
    package->contract = kp_strdup(want_string(doc, file, "package", idx, "contract"));
    package->repository = kp_strdup(want_string(doc, file, "package", idx, "repository"));
    package->source = kp_strdup(want_string(doc, file, "package", idx, "source"));
    package->source_commit = kp_strdup(want_string(doc, file, "package", idx, "source_commit"));
    package->source_dirty = want_bool(doc, file, "package", idx, "source_dirty");
    package->generator_version = kp_strdup(
        want_string(doc, file, "package", idx, "generator_version"));
    package->manifest_hash = kp_strdup(
        want_string(doc, file, "package", idx, "manifest_hash"));
    read_string_array(doc, file, "package", idx, "generator", true, true,
                      &package->generator);
    read_string_array(doc, file, "package", idx, "include", true, false,
                      &package->include);
    if (optional_entry(doc, "package", idx, "build_cflags") != NULL)
        read_string_array(doc, file, "package", idx, "build_cflags", true,
                          true, &package->build_cflags);
    if (!kp_valid_name(package->name) || !kp_valid_semver(package->version))
        die_at(file, "invalid package entry '%s'", package->name);
    if (!is_sha256_hex(package->manifest_hash))
        die_at(file, "invalid manifest hash for package '%s'", package->name);
    if (package->source_commit[0] == '\0')
        die_at(file, "empty source commit for package '%s'", package->name);
}

static void lock_load_target(TomlDoc *doc, const char *file, size_t index,
                             KpLockTarget *target)
{
    int idx = (int)index;

    kp_strvec_init(&target->cflags);
    kp_strvec_init(&target->ldflags);
    target->name = kp_strdup(want_string(doc, file, "target", idx, "name"));
    target->arch = kp_strdup(want_string(doc, file, "target", idx, "arch"));
    target->platform = kp_strdup(want_string(doc, file, "target", idx, "platform"));
    target->boot = kp_strdup(want_string(doc, file, "target", idx, "boot"));
    target->config_hash = kp_strdup(
        want_string(doc, file, "target", idx, "config_hash"));
    read_string_array(doc, file, "target", idx, "cflags", true, true,
                      &target->cflags);
    read_string_array(doc, file, "target", idx, "ldflags", true, true,
                      &target->ldflags);
    if (!kp_valid_name(target->name) || !is_sha256_hex(target->config_hash))
        die_at(file, "invalid target entry '%s'", target->name);
}

void kp_lock_load(const KpWorkspace *workspace, KpLock *lock)
{
    TomlDoc doc;
    char error[512];

    memset(lock, 0, sizeof(*lock));
    if (toml_parse_file(workspace->lock_path, &doc, error, sizeof(error)) != 0)
        kp_die("%s", error);
    lock->version = (int)want_int(&doc, workspace->lock_path, "", -1,
                                  "lock_version");
    if (lock->version != KPM_LOCK_VERSION)
        die_at(workspace->lock_path, "unsupported lock_version %d (expected %d)",
               lock->version, KPM_LOCK_VERSION);
    lock->kpm_version = kp_strdup(
        want_string(&doc, workspace->lock_path, "", -1, "kpm_version"));
    lock->hash_algorithm = kp_strdup(
        want_string(&doc, workspace->lock_path, "", -1, "hash_algorithm"));
    if (strcmp(lock->hash_algorithm, "sha256") != 0)
        die_at(workspace->lock_path, "unsupported hash_algorithm '%s'",
               lock->hash_algorithm);
    lock->workspace = kp_strdup(
        want_string(&doc, workspace->lock_path, "", -1, "workspace"));
    lock->default_target = kp_strdup(
        want_string(&doc, workspace->lock_path, "", -1, "default_target"));
    lock->vendor = kp_strdup(
        want_string(&doc, workspace->lock_path, "", -1, "vendor"));
    require_array_table(&doc, workspace->lock_path, "package", true);
    require_array_table(&doc, workspace->lock_path, "target", true);
    require_array_table(&doc, workspace->lock_path, "artifact", true);
    lock->package_count = toml_array_count(&doc, "package");
    lock->target_count = toml_array_count(&doc, "target");
    lock->artifact_count = toml_array_count(&doc, "artifact");
    lock->dependency_count = toml_array_count(&doc, "dependency");
    if (lock->package_count == 0U || lock->target_count == 0U ||
        lock->artifact_count == 0U)
        die_at(workspace->lock_path, "lockfile has empty package/target/artifact sets");
    lock->packages = kp_calloc(lock->package_count, sizeof(*lock->packages));
    for (size_t i = 0U; i < lock->package_count; i++) {
        lock_load_package(&doc, workspace->lock_path, i, &lock->packages[i]);
        for (size_t j = 0U; j < i; j++) {
            if (strcmp(lock->packages[i].name, lock->packages[j].name) == 0)
                die_at(workspace->lock_path, "duplicate package '%s' in lockfile",
                       lock->packages[i].name);
        }
    }
    lock->targets = kp_calloc(lock->target_count, sizeof(*lock->targets));
    for (size_t i = 0U; i < lock->target_count; i++) {
        lock_load_target(&doc, workspace->lock_path, i, &lock->targets[i]);
        for (size_t j = 0U; j < i; j++) {
            if (strcmp(lock->targets[i].name, lock->targets[j].name) == 0)
                die_at(workspace->lock_path, "duplicate target '%s' in lockfile",
                       lock->targets[i].name);
        }
    }
    lock->artifacts = kp_calloc(lock->artifact_count, sizeof(*lock->artifacts));
    for (size_t i = 0U; i < lock->artifact_count; i++) {
        int idx = (int)i;

        lock->artifacts[i].package = kp_strdup(
            want_string(&doc, workspace->lock_path, "artifact", idx, "package"));
        lock->artifacts[i].path = kp_strdup(
            want_string(&doc, workspace->lock_path, "artifact", idx, "path"));
        lock->artifacts[i].sha256 = kp_strdup(
            want_string(&doc, workspace->lock_path, "artifact", idx, "sha256"));
        lock->artifacts[i].size = (uint64_t)want_int(&doc, workspace->lock_path,
                                                     "artifact", idx, "size");
        if (!is_sha256_hex(lock->artifacts[i].sha256) ||
            !kp_is_safe_relpath(lock->artifacts[i].path))
            die_at(workspace->lock_path, "invalid artifact entry for '%s'",
                   lock->artifacts[i].package);
    }
    if (toml_section_exists(&doc, "dependency")) {
        require_array_table(&doc, workspace->lock_path, "dependency", false);
        lock->dependencies = kp_calloc(lock->dependency_count,
                                       sizeof(*lock->dependencies));
        for (size_t i = 0U; i < lock->dependency_count; i++) {
            int idx = (int)i;

            lock->dependencies[i].package = kp_strdup(
                want_string(&doc, workspace->lock_path, "dependency", idx,
                            "package"));
            lock->dependencies[i].name = kp_strdup(
                want_string(&doc, workspace->lock_path, "dependency", idx,
                            "name"));
            lock->dependencies[i].constraint = kp_strdup(
                want_string(&doc, workspace->lock_path, "dependency", idx,
                            "constraint"));
            lock->dependencies[i].resolved = kp_strdup(
                want_string(&doc, workspace->lock_path, "dependency", idx,
                            "resolved"));
            if (!kp_valid_name(lock->dependencies[i].package) ||
                !kp_valid_name(lock->dependencies[i].name) ||
                !valid_constraint(lock->dependencies[i].constraint) ||
                !kp_valid_semver(lock->dependencies[i].resolved))
                die_at(workspace->lock_path, "invalid dependency entry");
        }
    }
    toml_free(&doc);
}

static void append_toml_string(KpStr *out, const char *text)
{
    kp_str_putc(out, '"');
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; p++) {
        switch (*p) {
        case '\\': kp_str_puts(out, "\\\\"); break;
        case '"': kp_str_puts(out, "\\\""); break;
        case '\n': kp_str_puts(out, "\\n"); break;
        case '\r': kp_str_puts(out, "\\r"); break;
        case '\t': kp_str_puts(out, "\\t"); break;
        case '\b': kp_str_puts(out, "\\b"); break;
        case '\f': kp_str_puts(out, "\\f"); break;
        default:
            if (*p < 0x20U || *p == 0x7fU)
                kp_str_printf(out, "\\u%04x", (unsigned int)*p);
            else
                kp_str_putc(out, (char)*p);
            break;
        }
    }
    kp_str_putc(out, '"');
}

static void append_string_array(KpStr *out, const KpStrVec *items)
{
    kp_str_putc(out, '[');
    for (size_t i = 0U; i < items->len; i++) {
        if (i != 0U)
            kp_str_puts(out, ", ");
        append_toml_string(out, items->items[i]);
    }
    kp_str_putc(out, ']');
}

static void write_string_field(KpStr *out, const char *key, const char *value)
{
    kp_str_printf(out, "%s = ", key);
    append_toml_string(out, value);
    kp_str_putc(out, '\n');
}

static void write_bool_field(KpStr *out, const char *key, bool value)
{
    kp_str_printf(out, "%s = %s\n", key, value ? "true" : "false");
}

static void write_string_array_field(KpStr *out, const char *key,
                                     const KpStrVec *items)
{
    kp_str_printf(out, "%s = ", key);
    append_string_array(out, items);
    kp_str_putc(out, '\n');
}

void kp_lock_write(const KpWorkspace *workspace, const KpLock *lock)
{
    KpStr out;

    kp_str_init(&out);
    kp_str_printf(&out, "lock_version = %d\n", KPM_LOCK_VERSION);
    write_string_field(&out, "kpm_version", KPM_VERSION);
    write_string_field(&out, "hash_algorithm", "sha256");
    write_string_field(&out, "workspace", lock->workspace);
    write_string_field(&out, "default_target", lock->default_target);
    write_string_field(&out, "vendor", lock->vendor);
    for (size_t i = 0U; i < lock->target_count; i++) {
        const KpLockTarget *target = &lock->targets[i];

        kp_str_puts(&out, "\n[[target]]\n");
        write_string_field(&out, "name", target->name);
        write_string_field(&out, "arch", target->arch);
        write_string_field(&out, "platform", target->platform);
        write_string_field(&out, "boot", target->boot);
        write_string_field(&out, "config_hash", target->config_hash);
        write_string_array_field(&out, "cflags", &target->cflags);
        write_string_array_field(&out, "ldflags", &target->ldflags);
    }
    for (size_t i = 0U; i < lock->package_count; i++) {
        const KpLockPackage *package = &lock->packages[i];

        kp_str_puts(&out, "\n[[package]]\n");
        write_string_field(&out, "name", package->name);
        write_string_field(&out, "version", package->version);
        write_string_field(&out, "license", package->license);
        write_string_field(&out, "contract", package->contract);
        write_string_field(&out, "repository", package->repository);
        write_string_field(&out, "source", package->source);
        write_string_field(&out, "source_commit", package->source_commit);
        write_bool_field(&out, "source_dirty", package->source_dirty);
        write_string_array_field(&out, "generator", &package->generator);
        write_string_field(&out, "generator_version", package->generator_version);
        write_string_array_field(&out, "include", &package->include);
        write_string_array_field(&out, "build_cflags", &package->build_cflags);
        write_string_field(&out, "manifest_hash", package->manifest_hash);
    }
    for (size_t i = 0U; i < lock->artifact_count; i++) {
        const KpLockArtifact *artifact = &lock->artifacts[i];

        kp_str_puts(&out, "\n[[artifact]]\n");
        write_string_field(&out, "package", artifact->package);
        write_string_field(&out, "path", artifact->path);
        write_string_field(&out, "sha256", artifact->sha256);
        kp_str_printf(&out, "size = %llu\n",
                      (unsigned long long)artifact->size);
    }
    for (size_t i = 0U; i < lock->dependency_count; i++) {
        const KpLockDependency *dependency = &lock->dependencies[i];

        kp_str_puts(&out, "\n[[dependency]]\n");
        write_string_field(&out, "package", dependency->package);
        write_string_field(&out, "name", dependency->name);
        write_string_field(&out, "constraint", dependency->constraint);
        write_string_field(&out, "resolved", dependency->resolved);
    }
    if (kp_write_file_atomic(workspace->lock_path, out.data, out.len) != 0)
        kp_die("cannot write %s: %s", workspace->lock_path, strerror(errno));
    kp_str_free(&out);
}
