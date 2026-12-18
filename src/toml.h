#ifndef KPM_TOML_H
#define KPM_TOML_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    TOML_STRING = 0,
    TOML_BOOL,
    TOML_INT,
    TOML_ARRAY
} TomlType;

typedef struct TomlValue {
    TomlType type;
    char *string;
    bool boolean;
    long long integer;
    struct TomlValue *items;
    size_t count;
} TomlValue;

typedef struct {
    char *section;
    int array_index;
    char *key;
    TomlValue value;
    int line;
} TomlEntry;

typedef struct {
    char *name;
    bool is_array;
    size_t count;
} TomlSection;

typedef struct {
    TomlEntry *entries;
    size_t entry_count;
    size_t entry_cap;
    TomlSection *sections;
    size_t section_count;
    size_t section_cap;
} TomlDoc;

/*
 * Parser for the TOML subset used by kpm:
 *   - flat [section] and [[array-of-tables]] headers;
 *   - scalar string/bool/integer values;
 *   - arrays of scalar values, including nested arrays;
 *   - comments and multi-line arrays.
 * Inline tables, dates, dotted keys, multi-line strings and quoted keys are
 * intentionally rejected.
 */
int toml_parse_file(const char *path, TomlDoc *doc, char *err, size_t err_size);
void toml_free(TomlDoc *doc);

const TomlEntry *toml_get(const TomlDoc *doc, const char *section,
                          int array_index, const char *key);
size_t toml_array_count(const TomlDoc *doc, const char *section);
bool toml_section_is_array(const TomlDoc *doc, const char *section);
bool toml_section_exists(const TomlDoc *doc, const char *section);

#endif /* KPM_TOML_H */
