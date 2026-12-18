#define _POSIX_C_SOURCE 200809L

#include "toml.h"

#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *src;
    size_t len;
    size_t pos;
    int line;
    TomlDoc *doc;
    char *current_section;
    int current_index;
    char err[512];
    bool failed;
} Parser;

static void parser_error(Parser *p, const char *fmt, ...)
{
    va_list ap;
    char detail[400];

    if (p->failed)
        return;
    va_start(ap, fmt);
    vsnprintf(detail, sizeof(detail), fmt, ap);
    va_end(ap);
    snprintf(p->err, sizeof(p->err), "line %d: %s", p->line, detail);
    p->failed = true;
}

static void free_value(TomlValue *value)
{
    if (value->type == TOML_STRING) {
        free(value->string);
    } else if (value->type == TOML_ARRAY) {
        for (size_t i = 0U; i < value->count; i++)
            free_value(&value->items[i]);
        free(value->items);
    }
    memset(value, 0, sizeof(*value));
}

void toml_free(TomlDoc *doc)
{
    for (size_t i = 0U; i < doc->entry_count; i++) {
        free(doc->entries[i].section);
        free(doc->entries[i].key);
        free_value(&doc->entries[i].value);
    }
    free(doc->entries);
    for (size_t i = 0U; i < doc->section_count; i++)
        free(doc->sections[i].name);
    free(doc->sections);
    memset(doc, 0, sizeof(*doc));
}

static TomlSection *find_section(TomlDoc *doc, const char *name)
{
    for (size_t i = 0U; i < doc->section_count; i++) {
        if (strcmp(doc->sections[i].name, name) == 0)
            return &doc->sections[i];
    }
    return NULL;
}

static TomlSection *ensure_section(TomlDoc *doc, const char *name)
{
    TomlSection *section = find_section(doc, name);

    if (section != NULL)
        return section;
    if (doc->section_count == doc->section_cap) {
        doc->section_cap = doc->section_cap == 0U ? 8U : doc->section_cap * 2U;
        doc->sections = kp_realloc(doc->sections, doc->section_cap * sizeof(*doc->sections));
    }
    section = &doc->sections[doc->section_count++];
    section->name = kp_strdup(name);
    section->is_array = false;
    section->count = 0U;
    return section;
}

static bool is_key_char(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '-';
}

static void skip_space(Parser *p)
{
    while (p->pos < p->len && (p->src[p->pos] == ' ' || p->src[p->pos] == '\t'))
        p->pos++;
}

static void skip_space_newlines_comments(Parser *p)
{
    while (p->pos < p->len) {
        char c = p->src[p->pos];

        if (c == ' ' || c == '\t' || c == '\r') {
            p->pos++;
        } else if (c == '\n') {
            p->pos++;
            p->line++;
        } else if (c == '#') {
            while (p->pos < p->len && p->src[p->pos] != '\n')
                p->pos++;
        } else {
            break;
        }
    }
}

static void skip_line_comment(Parser *p)
{
    while (p->pos < p->len && p->src[p->pos] != '\n')
        p->pos++;
}

static char *parse_bare_name(Parser *p, bool section_name)
{
    size_t start = p->pos;

    while (p->pos < p->len && is_key_char(p->src[p->pos]))
        p->pos++;
    if (p->pos == start) {
        parser_error(p, section_name ? "invalid section name" : "expected a key");
        return NULL;
    }
    return kp_strndup(p->src + start, p->pos - start);
}

static void append_utf8(KpStr *out, unsigned long codepoint)
{
    if (codepoint <= 0x7FU) {
        kp_str_putc(out, (char)codepoint);
    } else if (codepoint <= 0x7FFU) {
        kp_str_putc(out, (char)(0xC0U | (codepoint >> 6)));
        kp_str_putc(out, (char)(0x80U | (codepoint & 0x3FU)));
    } else if (codepoint <= 0xFFFFU) {
        kp_str_putc(out, (char)(0xE0U | (codepoint >> 12)));
        kp_str_putc(out, (char)(0x80U | ((codepoint >> 6) & 0x3FU)));
        kp_str_putc(out, (char)(0x80U | (codepoint & 0x3FU)));
    } else {
        kp_str_putc(out, (char)(0xF0U | (codepoint >> 18)));
        kp_str_putc(out, (char)(0x80U | ((codepoint >> 12) & 0x3FU)));
        kp_str_putc(out, (char)(0x80U | ((codepoint >> 6) & 0x3FU)));
        kp_str_putc(out, (char)(0x80U | (codepoint & 0x3FU)));
    }
}

static char *parse_basic_string(Parser *p)
{
    KpStr out;

    p->pos++; /* opening quote */
    kp_str_init(&out);
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos++];

        if (c == '"')
            return kp_str_take(&out);
        if (c == '\n' || (c < 0x20U && c != '\t')) {
            parser_error(p, "control character in string");
            break;
        }
        if (c != '\\') {
            kp_str_putc(&out, (char)c);
            continue;
        }
        if (p->pos >= p->len) {
            parser_error(p, "unterminated escape sequence");
            break;
        }
        c = (unsigned char)p->src[p->pos++];
        switch (c) {
        case 'b': kp_str_putc(&out, '\b'); break;
        case 't': kp_str_putc(&out, '\t'); break;
        case 'n': kp_str_putc(&out, '\n'); break;
        case 'f': kp_str_putc(&out, '\f'); break;
        case 'r': kp_str_putc(&out, '\r'); break;
        case '"': kp_str_putc(&out, '"'); break;
        case '\\': kp_str_putc(&out, '\\'); break;
        case 'u':
        case 'U': {
            size_t digits = c == 'u' ? 4U : 8U;
            unsigned long codepoint = 0U;

            if (p->pos + digits > p->len) {
                parser_error(p, "truncated unicode escape");
                goto fail;
            }
            for (size_t i = 0U; i < digits; i++) {
                char h = p->src[p->pos++];

                if (!isxdigit((unsigned char)h)) {
                    parser_error(p, "invalid unicode escape");
                    goto fail;
                }
                codepoint = codepoint * 16U +
                            (unsigned long)(isdigit((unsigned char)h)
                                                ? h - '0'
                                                : (tolower((unsigned char)h) - 'a' + 10));
            }
            if (codepoint > 0x10FFFFU ||
                (codepoint >= 0xD800U && codepoint <= 0xDFFFU)) {
                parser_error(p, "invalid unicode code point");
                goto fail;
            }
            append_utf8(&out, codepoint);
            break;
        }
        default:
            parser_error(p, "unsupported escape '\\%c'", (char)c);
            goto fail;
        }
    }
    parser_error(p, "unterminated string");
fail:
    kp_str_free(&out);
    return NULL;
}

static char *parse_literal_string(Parser *p)
{
    size_t start;
    size_t end;

    p->pos++;
    start = p->pos;
    while (p->pos < p->len && p->src[p->pos] != '\'' &&
           p->src[p->pos] != '\n')
        p->pos++;
    if (p->pos >= p->len || p->src[p->pos] != '\'') {
        parser_error(p, "unterminated literal string");
        return NULL;
    }
    end = p->pos++;
    return kp_strndup(p->src + start, end - start);
}

static bool parse_value(Parser *p, TomlValue *out);

static int parse_array_items(Parser *p, TomlValue *array)
{
    skip_space_newlines_comments(p);
    if (p->pos < p->len && p->src[p->pos] == ']') {
        p->pos++;
        return 0;
    }
    for (;;) {
        TomlValue item;

        memset(&item, 0, sizeof(item));
        if (!parse_value(p, &item)) {
            free_value(&item);
            return -1;
        }
        array->items = kp_realloc(array->items,
                                  (array->count + 1U) * sizeof(*array->items));
        array->items[array->count++] = item;
        skip_space_newlines_comments(p);
        if (p->pos >= p->len) {
            parser_error(p, "unterminated array");
            return -1;
        }
        if (p->src[p->pos] == ']') {
            p->pos++;
            return 0;
        }
        if (p->src[p->pos] != ',') {
            parser_error(p, "expected ',' or ']' in array");
            return -1;
        }
        p->pos++;
        skip_space_newlines_comments(p);
        if (p->pos < p->len && p->src[p->pos] == ']') {
            p->pos++;
            return 0;
        }
    }
}

static bool parse_value(Parser *p, TomlValue *out)
{
    char c;

    memset(out, 0, sizeof(*out));
    skip_space_newlines_comments(p);
    if (p->pos >= p->len) {
        parser_error(p, "expected a value");
        return false;
    }
    c = p->src[p->pos];
    if (c == '"') {
        char *text = parse_basic_string(p);

        if (text == NULL)
            return false;
        out->type = TOML_STRING;
        out->string = text;
        return true;
    }
    if (c == '\'') {
        char *text = parse_literal_string(p);

        if (text == NULL)
            return false;
        out->type = TOML_STRING;
        out->string = text;
        return true;
    }
    if (c == '[') {
        p->pos++;
        out->type = TOML_ARRAY;
        return parse_array_items(p, out) == 0;
    }
    if (c == 't' &&
        p->pos + 4U <= p->len &&
        strncmp(p->src + p->pos, "true", 4U) == 0) {
        p->pos += 4U;
        out->type = TOML_BOOL;
        out->boolean = true;
        return true;
    }
    if (c == 'f' &&
        p->pos + 5U <= p->len &&
        strncmp(p->src + p->pos, "false", 5U) == 0) {
        p->pos += 5U;
        out->type = TOML_BOOL;
        out->boolean = false;
        return true;
    }
    if (c == '+' || c == '-' || isdigit((unsigned char)c)) {
        size_t start = p->pos;
        char *end;
        long long value;

        if (p->src[p->pos] == '+' || p->src[p->pos] == '-')
            p->pos++;
        if (p->pos >= p->len || !isdigit((unsigned char)p->src[p->pos])) {
            parser_error(p, "invalid integer");
            return false;
        }
        while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos]))
            p->pos++;
        errno = 0;
        value = strtoll(p->src + start, &end, 10);
        if (errno == ERANGE || end != p->src + p->pos) {
            parser_error(p, "integer out of range");
            return false;
        }
        out->type = TOML_INT;
        out->integer = value;
        return true;
    }
    parser_error(p, "unsupported value");
    return false;
}

static int append_entry(Parser *p, const char *key, TomlValue *value)
{
    TomlDoc *doc = p->doc;

    for (size_t i = 0U; i < doc->entry_count; i++) {
        TomlEntry *entry = &doc->entries[i];

        if (entry->array_index == p->current_index &&
            strcmp(entry->section, p->current_section) == 0 &&
            strcmp(entry->key, key) == 0) {
            parser_error(p, "duplicate key '%s'", key);
            free_value(value);
            return -1;
        }
    }
    if (doc->entry_count == doc->entry_cap) {
        doc->entry_cap = doc->entry_cap == 0U ? 16U : doc->entry_cap * 2U;
        doc->entries = kp_realloc(doc->entries, doc->entry_cap * sizeof(*doc->entries));
    }
    {
        TomlEntry *entry = &doc->entries[doc->entry_count++];

        entry->section = kp_strdup(p->current_section);
        entry->array_index = p->current_index;
        entry->key = kp_strdup(key);
        entry->value = *value;
        entry->line = p->line;
    }
    return 0;
}

static int parse_section_header(Parser *p)
{
    bool array = false;
    char *name;
    TomlSection *section;

    p->pos++;
    if (p->pos < p->len && p->src[p->pos] == '[') {
        array = true;
        p->pos++;
    }
    skip_space(p);
    name = parse_bare_name(p, true);
    if (name == NULL)
        return -1;
    skip_space(p);
    if (array) {
        if (p->pos + 1U >= p->len || p->src[p->pos] != ']' ||
            p->src[p->pos + 1U] != ']') {
            parser_error(p, "expected ']]'");
            free(name);
            return -1;
        }
        p->pos += 2U;
    } else {
        if (p->pos >= p->len || p->src[p->pos] != ']') {
            parser_error(p, "expected ']'");
            free(name);
            return -1;
        }
        p->pos++;
    }
    section = find_section(p->doc, name);
    if (section != NULL && section->is_array != array) {
        parser_error(p, "section '%s' is used as both table and array", name);
        free(name);
        return -1;
    }
    if (!array && section != NULL) {
        parser_error(p, "table '%s' is defined more than once", name);
        free(name);
        return -1;
    }
    section = ensure_section(p->doc, name);
    if (array) {
        section->is_array = true;
        p->current_index = (int)section->count;
        section->count++;
    } else {
        section->is_array = false;
        p->current_index = -1;
    }
    free(p->current_section);
    p->current_section = name; /* takes ownership */
    skip_space(p);
    if (p->pos < p->len && p->src[p->pos] == '#')
        skip_line_comment(p);
    return 0;
}

int toml_parse_file(const char *path, TomlDoc *doc, char *err, size_t err_size)
{
    char *content = NULL;
    size_t content_len = 0U;
    Parser p;

    memset(doc, 0, sizeof(*doc));
    memset(&p, 0, sizeof(p));
    p.line = 1;
    p.current_section = kp_strdup("");
    p.current_index = -1;
    p.doc = doc;
    if (kp_read_file(path, &content, &content_len) != 0) {
        if (err != NULL && err_size > 0U)
            snprintf(err, err_size, "cannot read %s: %s", path, strerror(errno));
        free(p.current_section);
        return -1;
    }
    p.src = content;
    p.len = content_len;
    while (!p.failed) {
        skip_space_newlines_comments(&p);
        if (p.pos >= p.len)
            break;
        if (p.src[p.pos] == '[') {
            if (parse_section_header(&p) != 0)
                break;
            continue;
        }
        {
            char *key = parse_bare_name(&p, false);
            TomlValue value;

            memset(&value, 0, sizeof(value));
            if (key == NULL)
                break;
            skip_space(&p);
            if (p.pos >= p.len || p.src[p.pos] != '=') {
                parser_error(&p, "expected '=' after '%s'", key);
                free(key);
                break;
            }
            p.pos++;
            if (!parse_value(&p, &value)) {
                free(key);
                free_value(&value);
                break;
            }
            if (append_entry(&p, key, &value) != 0) {
                free(key);
                break;
            }
            free(key);
            skip_space(&p);
            if (p.pos < p.len && p.src[p.pos] == '#')
                skip_line_comment(&p);
        }
    }
    if (!p.failed) {
        free(content);
        free(p.current_section);
        return 0;
    }
    if (err != NULL && err_size > 0U)
        snprintf(err, err_size, "%s", p.err);
    free(content);
    free(p.current_section);
    toml_free(doc);
    return -1;
}

const TomlEntry *toml_get(const TomlDoc *doc, const char *section,
                          int array_index, const char *key)
{
    for (size_t i = 0U; i < doc->entry_count; i++) {
        const TomlEntry *entry = &doc->entries[i];

        if (entry->array_index == array_index &&
            strcmp(entry->section, section) == 0 &&
            strcmp(entry->key, key) == 0)
            return entry;
    }
    return NULL;
}

size_t toml_array_count(const TomlDoc *doc, const char *section)
{
    for (size_t i = 0U; i < doc->section_count; i++) {
        if (strcmp(doc->sections[i].name, section) == 0 &&
            doc->sections[i].is_array)
            return doc->sections[i].count;
    }
    return 0U;
}

bool toml_section_is_array(const TomlDoc *doc, const char *section)
{
    for (size_t i = 0U; i < doc->section_count; i++) {
        if (strcmp(doc->sections[i].name, section) == 0)
            return doc->sections[i].is_array;
    }
    return false;
}

bool toml_section_exists(const TomlDoc *doc, const char *section)
{
    return find_section((TomlDoc *)doc, section) != NULL;
}
