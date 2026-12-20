#define _POSIX_C_SOURCE 200809L

#include "host_contract.h"

#include "toml.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *group;
    char *name;
    char *symbol;
    bool required;
} HcField;

typedef struct {
    char *name;
    char *struct_name;
    char *variable;
    char *setter;
    size_t field_count;
} HcGroup;

static bool hc_identifier(const char *text)
{
    if (text == NULL || text[0] == '\0' ||
        !(isalpha((unsigned char)text[0]) || text[0] == '_'))
        return false;
    for (size_t i = 1U; text[i] != '\0'; i++) {
        if (!(isalnum((unsigned char)text[i]) || text[i] == '_'))
            return false;
    }
    return true;
}

static bool hc_include_name(const char *text)
{
    size_t length;

    if (text == NULL || text[0] == '\0' || strchr(text, '"') != NULL ||
        strchr(text, '\n') != NULL || strchr(text, '\r') != NULL)
        return false;
    length = strlen(text);
    return length > 2U && kp_is_safe_relpath(text) &&
           strcmp(text + length - 2U, ".h") == 0;
}

static const TomlEntry *hc_entry(const TomlDoc *doc, const char *file,
                                 const char *section, int index,
                                 const char *key)
{
    const TomlEntry *entry = toml_get(doc, section, index, key);

    if (entry == NULL)
        kp_die("%s: missing [%s].%s", file, section, key);
    return entry;
}

static const char *hc_string(const TomlDoc *doc, const char *file,
                             const char *section, int index,
                             const char *key)
{
    const TomlEntry *entry = hc_entry(doc, file, section, index, key);

    if (entry->value.type != TOML_STRING)
        kp_die("%s: [%s].%s must be a string", file, section, key);
    return entry->value.string;
}

static bool hc_bool(const TomlDoc *doc, const char *file,
                    const char *section, int index, const char *key)
{
    const TomlEntry *entry = hc_entry(doc, file, section, index, key);

    if (entry->value.type != TOML_BOOL)
        kp_die("%s: [%s].%s must be a boolean", file, section, key);
    return entry->value.boolean;
}

static void hc_read_includes(const TomlDoc *doc, const char *file,
                             KpStrVec *out)
{
    const TomlEntry *entry = toml_get(doc, "host", -1, "include");

    if (entry == NULL)
        kp_die("%s: missing [host].include", file);
    if (entry->value.type != TOML_ARRAY || entry->value.count == 0U)
        kp_die("%s: [host].include must be a non-empty array", file);
    for (size_t i = 0U; i < entry->value.count; i++) {
        const char *text = entry->value.items[i].string;

        if (entry->value.items[i].type != TOML_STRING ||
            !hc_include_name(text))
            kp_die("%s: [host].include[%zu] must be a safe .h path", file, i);
        kp_strvec_push(out, text);
    }
}

static void hc_free(HcGroup *groups, size_t group_count,
                    HcField *fields, size_t field_count, KpStrVec *includes)
{
    for (size_t i = 0U; i < group_count; i++) {
        free(groups[i].name);
        free(groups[i].struct_name);
        free(groups[i].variable);
        free(groups[i].setter);
    }
    for (size_t i = 0U; i < field_count; i++) {
        free(fields[i].group);
        free(fields[i].name);
        free(fields[i].symbol);
    }
    free(groups);
    free(fields);
    kp_strvec_free(includes);
}

void kp_host_contract_generate(const KpPackageSpec *pkg,
                               const char *source_root)
{
    char *contract_path;
    char *output_path;
    char *output_dir;
    TomlDoc doc;
    char error[512];
    const char *register_name;
    KpStrVec includes;
    HcGroup *groups;
    HcField *fields;
    size_t group_count;
    size_t field_count;
    KpStr out;

    if (pkg == NULL || pkg->host_contract == NULL ||
        pkg->host_contract[0] == '\0')
        return;
    if (!kp_strvec_contains(&pkg->build_sources, pkg->host_contract_output))
        kp_die("package '%s': host_contract_output is not in build.sources",
               pkg->name);

    contract_path = kp_path_join(source_root, pkg->host_contract);
    if (toml_parse_file(contract_path, &doc, error, sizeof(error)) != 0)
        kp_die("%s", error);
    if (!toml_section_exists(&doc, "host") ||
        toml_section_is_array(&doc, "host"))
        kp_die("%s: missing [host] table", contract_path);
    {
        const TomlEntry *version = toml_get(&doc, "", -1, "version");

        if (version == NULL || version->value.type != TOML_INT ||
            version->value.integer != 1)
            kp_die("%s: host contract version must be 1", contract_path);
    }
    register_name = hc_string(&doc, contract_path, "host", -1, "register");
    if (!hc_identifier(register_name))
        kp_die("%s: [host].register is not a C identifier", contract_path);
    kp_strvec_init(&includes);
    hc_read_includes(&doc, contract_path, &includes);

    if (!toml_section_exists(&doc, "group") ||
        !toml_section_is_array(&doc, "group"))
        kp_die("%s: missing [[group]] entries", contract_path);
    if (!toml_section_exists(&doc, "field") ||
        !toml_section_is_array(&doc, "field"))
        kp_die("%s: missing [[field]] entries", contract_path);
    group_count = toml_array_count(&doc, "group");
    field_count = toml_array_count(&doc, "field");
    if (group_count == 0U || field_count == 0U)
        kp_die("%s: host contract has no groups or fields", contract_path);
    groups = kp_calloc(group_count, sizeof(*groups));
    fields = kp_calloc(field_count, sizeof(*fields));

    for (size_t i = 0U; i < group_count; i++) {
        groups[i].name = kp_strdup(hc_string(&doc, contract_path, "group",
                                             (int)i, "name"));
        groups[i].struct_name = kp_strdup(hc_string(&doc, contract_path,
                                                    "group", (int)i,
                                                    "struct"));
        groups[i].variable = kp_strdup(hc_string(&doc, contract_path, "group",
                                                 (int)i, "variable"));
        groups[i].setter = kp_strdup(hc_string(&doc, contract_path, "group",
                                               (int)i, "setter"));
        if (!hc_identifier(groups[i].name) ||
            !hc_identifier(groups[i].struct_name) ||
            !hc_identifier(groups[i].variable) ||
            !hc_identifier(groups[i].setter))
            kp_die("%s: group names/struct/variable/setter must be C identifiers",
                   contract_path);
        for (size_t j = 0U; j < i; j++) {
            if (strcmp(groups[i].name, groups[j].name) == 0 ||
                strcmp(groups[i].variable, groups[j].variable) == 0)
                kp_die("%s: duplicate group name or variable '%s'",
                       contract_path, groups[i].name);
        }
    }

    for (size_t i = 0U; i < field_count; i++) {
        size_t group_index = SIZE_MAX;

        fields[i].group = kp_strdup(hc_string(&doc, contract_path, "field",
                                              (int)i, "group"));
        fields[i].name = kp_strdup(hc_string(&doc, contract_path, "field",
                                             (int)i, "name"));
        fields[i].symbol = kp_strdup(hc_string(&doc, contract_path, "field",
                                               (int)i, "symbol"));
        fields[i].required = hc_bool(&doc, contract_path, "field", (int)i,
                                     "required");
        if (!hc_identifier(fields[i].name) ||
            !hc_identifier(fields[i].symbol))
            kp_die("%s: field name and symbol must be C identifiers",
                   contract_path);
        for (size_t j = 0U; j < group_count; j++) {
            if (strcmp(groups[j].name, fields[i].group) == 0) {
                group_index = j;
                break;
            }
        }
        if (group_index == SIZE_MAX)
            kp_die("%s: field '%s' references unknown group '%s'",
                   contract_path, fields[i].name, fields[i].group);
        for (size_t j = 0U; j < i; j++) {
            if (strcmp(fields[i].name, fields[j].name) == 0 &&
                strcmp(fields[i].group, fields[j].group) == 0)
                kp_die("%s: duplicate field '%s' in group '%s'",
                       contract_path, fields[i].name, fields[i].group);
            if (strcmp(fields[i].symbol, fields[j].symbol) == 0)
                kp_die("%s: duplicate host symbol '%s'", contract_path,
                       fields[i].symbol);
        }
        groups[group_index].field_count++;
    }
    for (size_t i = 0U; i < group_count; i++) {
        if (groups[i].field_count == 0U)
            kp_die("%s: group '%s' has no fields", contract_path,
                   groups[i].name);
    }

    kp_str_init(&out);
    kp_str_puts(&out, "/* Generated by kpm from ");
    kp_str_puts(&out, pkg->host_contract);
    kp_str_puts(&out, ". Do not edit. */\n\n");
    for (size_t i = 0U; i < includes.len; i++) {
        kp_str_puts(&out, "#include \"");
        kp_str_puts(&out, includes.items[i]);
        kp_str_puts(&out, "\"\n");
    }
    kp_str_puts(&out, "\n");
    for (size_t i = 0U; i < group_count; i++) {
        kp_str_puts(&out, "static const struct ");
        kp_str_puts(&out, groups[i].struct_name);
        kp_str_putc(&out, ' ');
        kp_str_puts(&out, groups[i].variable);
        kp_str_puts(&out, " = {\n");
        for (size_t j = 0U; j < field_count; j++) {
            if (strcmp(fields[j].group, groups[i].name) != 0)
                continue;
            kp_str_puts(&out, "    .");
            kp_str_puts(&out, fields[j].name);
            kp_str_puts(&out, " = ");
            kp_str_puts(&out, fields[j].symbol);
            kp_str_puts(&out, ",\n");
        }
        kp_str_puts(&out, "};\n\n");
    }
    kp_str_puts(&out, "void ");
    kp_str_puts(&out, register_name);
    kp_str_puts(&out, "(void)\n{\n");
    for (size_t i = 0U; i < group_count; i++) {
        kp_str_puts(&out, "    ");
        kp_str_puts(&out, groups[i].setter);
        kp_str_puts(&out, "(&");
        kp_str_puts(&out, groups[i].variable);
        kp_str_puts(&out, ");\n");
    }
    kp_str_puts(&out, "}\n");

    output_path = kp_path_join(source_root, pkg->host_contract_output);
    output_dir = kp_dirname_owned(output_path);
    if (kp_mkdir_p(output_dir) != 0)
        kp_die("cannot create host contract output directory '%s': %s",
               output_dir, strerror(errno));
    if (kp_write_file_atomic(output_path, out.data, out.len) != 0)
        kp_die("cannot write generated host contract source '%s': %s",
               output_path, strerror(errno));

    kp_str_free(&out);
    hc_free(groups, group_count, fields, field_count, &includes);
    toml_free(&doc);
    free(contract_path);
    free(output_path);
    free(output_dir);
}
