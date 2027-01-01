#include "common.h"

typedef struct {
    const char *text;
    size_t len;
    size_t pos;
    char *err;
} JsonParser;

static void jfail(JsonParser *p, const char *msg)
{
    if (p->err == NULL) p->err = xfmt("%s at byte %zu", msg, p->pos);
}

static JVal *jnew(JType type)
{
    JVal *v = xcalloc(1, sizeof(JVal));
    v->type = type;
    return v;
}

static void skip_ws(JsonParser *p)
{
    while (p->pos < p->len) {
        char c = p->text[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->pos++;
        else break;
    }
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_hex4(JsonParser *p, unsigned *out)
{
    if (p->pos + 4 > p->len) return false;
    unsigned value = 0;
    for (int i = 0; i < 4; ++i) {
        int h = hex_value(p->text[p->pos + i]);
        if (h < 0) return false;
        value = value * 16 + (unsigned)h;
    }
    p->pos += 4;
    *out = value;
    return true;
}

static void append_utf8(Buffer *b, unsigned cp)
{
    if (cp <= 0x7F) {
        buf_char(b, (char)cp);
    } else if (cp <= 0x7FF) {
        buf_char(b, (char)(0xC0 | (cp >> 6)));
        buf_char(b, (char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        buf_char(b, (char)(0xE0 | (cp >> 12)));
        buf_char(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_char(b, (char)(0x80 | (cp & 0x3F)));
    } else {
        buf_char(b, (char)(0xF0 | (cp >> 18)));
        buf_char(b, (char)(0x80 | ((cp >> 12) & 0x3F)));
        buf_char(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
        buf_char(b, (char)(0x80 | (cp & 0x3F)));
    }
}

static char *parse_string_raw(JsonParser *p, size_t *len_out)
{
    if (p->pos >= p->len || p->text[p->pos] != '"') {
        jfail(p, "expected string");
        return NULL;
    }
    p->pos++;
    Buffer b = {0};
    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->text[p->pos++];
        if (c == '"') {
            if (len_out) *len_out = b.len;
            return b.data ? b.data : xstrdup("");
        }
        if (c < 0x20) {
            jfail(p, "invalid control character in string");
            free(b.data);
            return NULL;
        }
        if (c != '\\') {
            buf_char(&b, (char)c);
            continue;
        }
        if (p->pos >= p->len) break;
        char esc = p->text[p->pos++];
        switch (esc) {
            case '"': buf_char(&b, '"'); break;
            case '\\': buf_char(&b, '\\'); break;
            case '/': buf_char(&b, '/'); break;
            case 'b': buf_char(&b, '\b'); break;
            case 'f': buf_char(&b, '\f'); break;
            case 'n': buf_char(&b, '\n'); break;
            case 'r': buf_char(&b, '\r'); break;
            case 't': buf_char(&b, '\t'); break;
            case 'u': {
                unsigned cp;
                if (!parse_hex4(p, &cp)) {
                    jfail(p, "invalid unicode escape");
                    free(b.data);
                    return NULL;
                }
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (p->pos + 6 <= p->len && p->text[p->pos] == '\\' && p->text[p->pos + 1] == 'u') {
                        p->pos += 2;
                        unsigned low;
                        if (parse_hex4(p, &low) && low >= 0xDC00 && low <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                        } else {
                            cp = 0xFFFD;
                        }
                    } else {
                        cp = 0xFFFD;
                    }
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    cp = 0xFFFD;
                }
                if (cp == 0) buf_char(&b, '\x01');
                else append_utf8(&b, cp);
                break;
            }
            default:
                jfail(p, "invalid escape");
                free(b.data);
                return NULL;
        }
    }
    jfail(p, "unterminated string");
    free(b.data);
    return NULL;
}

static JVal *parse_value(JsonParser *p);

static JVal *parse_number(JsonParser *p)
{
    size_t start = p->pos;
    if (p->pos < p->len && p->text[p->pos] == '-') p->pos++;
    if (p->pos >= p->len) {
        jfail(p, "invalid number");
        return NULL;
    }
    if (p->text[p->pos] == '0') {
        p->pos++;
    } else if (p->text[p->pos] >= '1' && p->text[p->pos] <= '9') {
        while (p->pos < p->len && p->text[p->pos] >= '0' && p->text[p->pos] <= '9') p->pos++;
    } else {
        jfail(p, "invalid number");
        return NULL;
    }
    if (p->pos < p->len && p->text[p->pos] == '.') {
        p->pos++;
        if (p->pos >= p->len || p->text[p->pos] < '0' || p->text[p->pos] > '9') {
            jfail(p, "invalid number");
            return NULL;
        }
        while (p->pos < p->len && p->text[p->pos] >= '0' && p->text[p->pos] <= '9') p->pos++;
    }
    if (p->pos < p->len && (p->text[p->pos] == 'e' || p->text[p->pos] == 'E')) {
        p->pos++;
        if (p->pos < p->len && (p->text[p->pos] == '+' || p->text[p->pos] == '-')) p->pos++;
        if (p->pos >= p->len || p->text[p->pos] < '0' || p->text[p->pos] > '9') {
            jfail(p, "invalid number");
            return NULL;
        }
        while (p->pos < p->len && p->text[p->pos] >= '0' && p->text[p->pos] <= '9') p->pos++;
    }
    char *num = xstrndup(p->text + start, p->pos - start);
    JVal *v = jnew(J_NUMBER);
    v->number = strtod(num, NULL);
    free(num);
    return v;
}

static JVal *parse_array(JsonParser *p)
{
    p->pos++;
    JVal *arr = jnew(J_ARRAY);
    skip_ws(p);
    if (p->pos < p->len && p->text[p->pos] == ']') {
        p->pos++;
        return arr;
    }
    while (p->pos < p->len) {
        JVal *item = parse_value(p);
        if (item == NULL) return arr;
        if (arr->len == arr->cap) {
            arr->cap = arr->cap ? arr->cap * 2 : 8;
            arr->items = realloc(arr->items, arr->cap * sizeof(JVal *));
            if (arr->items == NULL) exit(1);
        }
        arr->items[arr->len++] = item;
        skip_ws(p);
        if (p->pos < p->len && p->text[p->pos] == ',') {
            p->pos++;
            skip_ws(p);
            continue;
        }
        if (p->pos < p->len && p->text[p->pos] == ']') {
            p->pos++;
            return arr;
        }
        jfail(p, "expected ',' or ']'");
        return arr;
    }
    jfail(p, "unterminated array");
    return arr;
}

static JVal *parse_object(JsonParser *p)
{
    p->pos++;
    JVal *obj = jnew(J_OBJECT);
    skip_ws(p);
    if (p->pos < p->len && p->text[p->pos] == '}') {
        p->pos++;
        return obj;
    }
    while (p->pos < p->len) {
        skip_ws(p);
        char *key = parse_string_raw(p, NULL);
        if (key == NULL) return obj;
        skip_ws(p);
        if (p->pos >= p->len || p->text[p->pos] != ':') {
            jfail(p, "expected ':'");
            return obj;
        }
        p->pos++;
        skip_ws(p);
        JVal *val = parse_value(p);
        if (val == NULL) return obj;
        if (obj->len == obj->cap) {
            obj->cap = obj->cap ? obj->cap * 2 : 8;
            obj->items = realloc(obj->items, obj->cap * sizeof(JVal *));
            obj->keys = realloc(obj->keys, obj->cap * sizeof(char *));
            if (obj->items == NULL || obj->keys == NULL) exit(1);
        }
        obj->keys[obj->len] = key;
        obj->items[obj->len] = val;
        obj->len++;
        skip_ws(p);
        if (p->pos < p->len && p->text[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->pos < p->len && p->text[p->pos] == '}') {
            p->pos++;
            return obj;
        }
        jfail(p, "expected ',' or '}'");
        return obj;
    }
    jfail(p, "unterminated object");
    return obj;
}

static JVal *parse_value(JsonParser *p)
{
    skip_ws(p);
    if (p->pos >= p->len) {
        jfail(p, "unexpected end of JSON");
        return NULL;
    }
    char c = p->text[p->pos];
    if (c == '{') return parse_object(p);
    if (c == '[') return parse_array(p);
    if (c == '"') {
        size_t slen = 0;
        char *s = parse_string_raw(p, &slen);
        if (s == NULL) return NULL;
        JVal *v = jnew(J_STRING);
        v->string = s;
        v->slen = slen;
        return v;
    }
    if (c == 't' && p->pos + 4 <= p->len && memcmp(p->text + p->pos, "true", 4) == 0) {
        p->pos += 4;
        JVal *v = jnew(J_BOOL);
        v->boolean = true;
        return v;
    }
    if (c == 'f' && p->pos + 5 <= p->len && memcmp(p->text + p->pos, "false", 5) == 0) {
        p->pos += 5;
        JVal *v = jnew(J_BOOL);
        v->boolean = false;
        return v;
    }
    if (c == 'n' && p->pos + 4 <= p->len && memcmp(p->text + p->pos, "null", 4) == 0) {
        p->pos += 4;
        return jnew(J_NULL);
    }
    if (c == '-' || (c >= '0' && c <= '9')) return parse_number(p);
    jfail(p, "unexpected character");
    return NULL;
}

JVal *json_parse(const char *text, size_t len, char **err)
{
    JsonParser p = { .text = text, .len = len, .pos = 0, .err = NULL };
    JVal *value = parse_value(&p);
    if (value != NULL) {
        skip_ws(&p);
        if (p.pos != p.len) jfail(&p, "unexpected trailing data");
    }
    if (p.err != NULL) {
        if (err) *err = p.err;
        else free(p.err);
        return NULL;
    }
    if (value == NULL && err) *err = xstrdup("empty JSON value");
    return value;
}

const JVal *j_get(const JVal *obj, const char *key)
{
    if (obj == NULL || obj->type != J_OBJECT || key == NULL) return NULL;
    for (size_t i = 0; i < obj->len; ++i) {
        if (strcmp(obj->keys[i], key) == 0) return obj->items[i];
    }
    return NULL;
}

const char *j_string_value(const JVal *val)
{
    if (val == NULL || val->type != J_STRING) return NULL;
    return val->string ? val->string : "";
}

double j_number_value(const JVal *val)
{
    if (val == NULL || val->type != J_NUMBER) return 0;
    return val->number;
}

const char *j_str(const JVal *obj, const char *key)
{
    const char *s = j_string_value(j_get(obj, key));
    return s ? s : "";
}

double j_num(const JVal *obj, const char *key, double def)
{
    const JVal *v = j_get(obj, key);
    if (v == NULL || v->type != J_NUMBER) return def;
    return v->number;
}

long long j_int(const JVal *obj, const char *key, long long def)
{
    const JVal *v = j_get(obj, key);
    if (v == NULL || v->type != J_NUMBER) return def;
    return (long long)v->number;
}

bool j_bool(const JVal *obj, const char *key, bool def)
{
    const JVal *v = j_get(obj, key);
    if (v == NULL || v->type != J_BOOL) return def;
    return v->boolean;
}

size_t j_len(const JVal *val)
{
    if (val == NULL) return 0;
    if (val->type == J_ARRAY || val->type == J_OBJECT) return val->len;
    return 0;
}

const JVal *j_at(const JVal *val, size_t index)
{
    if (val == NULL || val->type != J_ARRAY || index >= val->len) return NULL;
    return val->items[index];
}

const JVal *j_field_at(const JVal *obj, size_t index, const char **key)
{
    if (obj == NULL || obj->type != J_OBJECT || index >= obj->len) return NULL;
    if (key) *key = obj->keys[index];
    return obj->items[index];
}

void json_free(JVal *v)
{
    if (!v) return;
    if (v->type == J_STRING) free(v->string);
    if (v->type == J_ARRAY || v->type == J_OBJECT) {
        for (size_t i = 0; i < v->len; ++i) {
            if (v->type == J_OBJECT) free(v->keys[i]);
            json_free(v->items[i]);
        }
        free(v->items);
        if (v->type == J_OBJECT) free(v->keys);
    }
    free(v);
}

void t_json_write_string(Buffer *b, const char *s)
{
    if (!s) { buf_cstr(b, "\"\""); return; }
    buf_char(b, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        unsigned char c = *p;
        switch (c) {
            case '"': buf_cstr(b, "\\\""); break;
            case '\\': buf_cstr(b, "\\\\"); break;
            case '\b': buf_cstr(b, "\\b"); break;
            case '\f': buf_cstr(b, "\\f"); break;
            case '\n': buf_cstr(b, "\\n"); break;
            case '\r': buf_cstr(b, "\\r"); break;
            case '\t': buf_cstr(b, "\\t"); break;
            case '<': buf_cstr(b, "\\u003c"); break;
            case '>': buf_cstr(b, "\\u003e"); break;
            case '&': buf_cstr(b, "\\u0026"); break;
            case 0x01: buf_cstr(b, "\\u0000"); break;
            default:
                if (c < 0x20) buf_fmt(b, "\\u%04x", c);
                else buf_char(b, (char)c);
        }
    }
    buf_char(b, '"');
}
