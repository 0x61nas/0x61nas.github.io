#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <unistd.h>
#include <stdarg.h>

#define NOB_IMPLEMENTATION
#define NOB_STRIP_PREFIX
#include "nob.h"

#define VERSION "8.0"
#define PAGE_URL "https://thatsillyman.win/resources/openbsd/syscall-table/"
#define SOURCE_URL "https://cdn.openbsd.org/pub/OpenBSD/" VERSION "/sys.tar.gz"
#define MAN_BASE "https://man.openbsd.org/OpenBSD-" VERSION "/"
#define MASTER "syscalls.master"

#ifndef PAGE_HEADER
#define PAGE_HEADER "openbsd_page.h"
#endif

#ifndef DEFAULT_DIR
#define DEFAULT_DIR "resources/openbsd/syscall-table"
#endif

typedef struct {
    char *Type;
    char *Name;
} Arg;

typedef struct {
    int Number;
    char *NumberText;
    char *Name;
    char **Types;
    size_t TypesCount;
    char *Alias;
    char *Comment;
    char *Ret;
    char *Entry;
    Arg *Args;
    size_t ArgsCount;
    char *ArgsDisplay;
    char *Signature;
    char *Condition;
    bool HasProto;
    char *ManURL;
    char *ManSection;
} Syscall;

typedef struct {
    const char *Name;
    const char *Desc;
} TypeInfo;

static const TypeInfo type_legend[] = {
    {"STD", "always included in the system"},
    {"NOLOCK", "kernel lock is not acquired when called"},
    {"OBSOL", "obsolete, no longer included in the system"},
    {"UNIMPL", "unimplemented or reserved, not included in the system"},
    {"INDIR", "indirect entry, allows a really varargs prototype"},
    {"NOARGS", "included, but no syscall argument structure is defined"},
    {"NODEF", "included, but the syscall number is not defined"},
};

typedef struct {
    const char *Title;
    const char *Version;
    const char *PageURL;
    const char *SourceURL;
    const TypeInfo *TypeLegend;
    size_t TypeLegendCount;
    const Syscall *Syscalls;
    size_t SyscallsCount;
} Page;

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} StrVec;

typedef struct {
    Syscall *items;
    size_t count;
    size_t cap;
} ScVec;

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "ERROR: out of memory\n");
        exit(1);
    }
    return p;
}

static char *xstrndup2(const char *s, size_t n)
{
    char *copy = xmalloc(n + 1);
    memcpy(copy, s, n);
    copy[n] = '\0';
    return copy;
}

static char *xstrdup2(const char *s)
{
    if (!s) s = "";
    return xstrndup2(s, strlen(s));
}

static char *xfmt2(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *out = xmalloc((size_t)n + 1);
    vsnprintf(out, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return out;
}

static void strvec_push(StrVec *v, char *s)
{
    if (v->count == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 8;
        v->items = realloc(v->items, v->cap * sizeof(*v->items));
        if (!v->items) {
            fprintf(stderr, "ERROR: out of memory\n");
            exit(1);
        }
    }
    v->items[v->count++] = s;
}

static bool is_space_char(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool is_re_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static bool is_ident_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static char *trim_dup(const char *s)
{
    if (!s) s = "";
    size_t a = 0, b = strlen(s);
    while (a < b && is_space_char((unsigned char)s[a])) a++;
    while (b > a && is_space_char((unsigned char)s[b - 1])) b--;
    return xstrndup2(s + a, b - a);
}

static StrVec split_fields(const char *s)
{
    StrVec out = {0};
    const char *p = s;
    while (*p) {
        while (*p && is_space_char((unsigned char)*p)) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !is_space_char((unsigned char)*p)) p++;
        strvec_push(&out, xstrndup2(start, (size_t)(p - start)));
    }
    return out;
}

static StrVec split_sep(const char *s, char sep)
{
    StrVec out = {0};
    const char *p = s;
    for (;;) {
        const char *q = strchr(p, sep);
        if (!q) {
            strvec_push(&out, xstrdup2(p));
            break;
        }
        strvec_push(&out, xstrndup2(p, (size_t)(q - p)));
        p = q + 1;
    }
    return out;
}

static char *join_fields_from(const StrVec *v, size_t start)
{
    String_Builder sb = {0};
    bool first = true;
    for (size_t i = start; i < v->count; ++i) {
        if (!first) sb_append_cstr(&sb, " ");
        sb_append_cstr(&sb, v->items[i]);
        first = false;
    }
    sb_append_null(&sb);
    char *out = xstrdup2(sb.items ? sb.items : "");
    free(sb.items);
    return out;
}

static char *join_conds(const StrVec *v)
{
    String_Builder sb = {0};
    for (size_t i = 0; i < v->count; ++i) {
        if (i) sb_append_cstr(&sb, " && ");
        sb_append_cstr(&sb, v->items[i]);
    }
    sb_append_null(&sb);
    char *out = xstrdup2(sb.items ? sb.items : "");
    free(sb.items);
    return out;
}

static bool type_token_ok(const char *s)
{
    if (!s || !(*s >= 'A' && *s <= 'Z')) return false;
    for (const char *p = s + 1; *p; ++p) {
        if (!((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_')) {
            return false;
        }
    }
    return true;
}

static bool ident_token_ok(const char *s)
{
    if (!s || !((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '_')) {
        return false;
    }
    for (const char *p = s + 1; *p; ++p) {
        if (!is_ident_char((unsigned char)*p)) return false;
    }
    return true;
}

static bool parse_int_strict(const char *s, int *out)
{
    if (!s || !*s) return false;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') return false;
    if (v < INT_MIN || v > INT_MAX) return false;
    *out = (int)v;
    return true;
}

static Arg *parse_args(const char *s, size_t *count_out)
{
    *count_out = 0;
    char *trimmed = trim_dup(s);
    if (!*trimmed || strcmp(trimmed, "void") == 0) {
        free(trimmed);
        return NULL;
    }
    StrVec parts = split_sep(trimmed, ',');
    free(trimmed);
    Arg *args = NULL;
    size_t count = 0, cap = 0;
    for (size_t pi = 0; pi < parts.count; ++pi) {
        char *part = trim_dup(parts.items[pi]);
        if (!*part) {
            free(part);
            continue;
        }
        StrVec f = split_fields(part);
        free(part);
        Arg arg = {0};
        if (f.count == 1) {
            arg.Type = xstrdup2(f.items[0]);
            arg.Name = xstrdup2("");
        } else if (f.count > 1) {
            arg.Name = xstrdup2(f.items[f.count - 1]);
            String_Builder tb = {0};
            for (size_t i = 0; i < f.count - 1; ++i) {
                if (i) sb_append_cstr(&tb, " ");
                sb_append_cstr(&tb, f.items[i]);
            }
            sb_append_null(&tb);
            arg.Type = xstrdup2(tb.items ? tb.items : "");
            free(tb.items);
            if (arg.Name[0] == '*') {
                char *joined = xfmt2("%s *", arg.Type);
                free(arg.Type);
                arg.Type = trim_dup(joined);
                free(joined);
                char *rest = xstrdup2(arg.Name + 1);
                free(arg.Name);
                arg.Name = rest;
            }
        } else {
            arg.Type = xstrdup2("");
            arg.Name = xstrdup2("");
        }
        for (size_t i = 0; i < f.count; ++i) free(f.items[i]);
        free(f.items);
        if (count == cap) {
            cap = cap ? cap * 2 : 4;
            args = realloc(args, cap * sizeof(*args));
            if (!args) {
                fprintf(stderr, "ERROR: out of memory\n");
                exit(1);
            }
        }
        args[count++] = arg;
    }
    for (size_t i = 0; i < parts.count; ++i) free(parts.items[i]);
    free(parts.items);
    *count_out = count;
    return args;
}

static bool match_braced_proto(const char *rest, char **inner_out, char **alias_out)
{
    if (!rest || rest[0] != '{') return false;
    size_t n = strlen(rest);
    for (size_t idx = n; idx > 2; ) {
        --idx;
        if (rest[idx] != '}') continue;
        const char *suf = rest + idx + 1;
        size_t sl = strlen(suf);
        size_t p = 0;
        while (p < sl && is_re_space((unsigned char)suf[p])) p++;
        if (p == sl) {
            *inner_out = xstrndup2(rest + 1, idx - 1);
            *alias_out = xstrdup2("");
            return true;
        }
        if (p == 0) continue;
        size_t a = p;
        while (p < sl && !is_re_space((unsigned char)suf[p])) p++;
        size_t b = p;
        while (p < sl && is_re_space((unsigned char)suf[p])) p++;
        if (p != sl) continue;
        *inner_out = xstrndup2(rest + 1, idx - 1);
        *alias_out = xstrndup2(suf + a, b - a);
        return true;
    }
    return false;
}

static bool find_func_proto(const char *inner, size_t *func_start,
                            size_t *name_a, size_t *name_b,
                            size_t *args_a, size_t *args_b)
{
    size_t len = strlen(inner);
    if (len == 0 || inner[len - 1] != ')') return false;
    for (size_t p = 0; p + 4 <= len; ++p) {
        if (memcmp(inner + p, "sys_", 4) != 0) continue;
        size_t q = p + 4;
        size_t ns = q;
        while (q < len && is_ident_char((unsigned char)inner[q])) q++;
        if (q == ns) continue;
        size_t nb = q;
        size_t open = q;
        while (open < len && is_re_space((unsigned char)inner[open])) open++;
        if (open >= len || inner[open] != '(') continue;
        if (open >= len - 1) continue;
        *func_start = p;
        *name_a = ns;
        *name_b = nb;
        *args_a = open + 1;
        *args_b = len - 1;
        return true;
    }
    return false;
}

static int entry_score(const Syscall *sc)
{
    if (sc->HasProto) return 10;
    if (sc->Name && sc->Name[0]) return 5;
    return 0;
}

static Syscall *parse_entry(const char *line, const char *cond)
{
    StrVec fields = split_fields(line);
    if (fields.count < 2) {
        for (size_t i = 0; i < fields.count; ++i) free(fields.items[i]);
        free(fields.items);
        return NULL;
    }
    int num = 0;
    if (!parse_int_strict(fields.items[0], &num)) {
        for (size_t i = 0; i < fields.count; ++i) free(fields.items[i]);
        free(fields.items);
        return NULL;
    }

    size_t i = 1;
    StrVec types = {0};
    while (i < fields.count && type_token_ok(fields.items[i])) {
        strvec_push(&types, xstrdup2(fields.items[i]));
        i++;
    }
    if (types.count == 0) {
        for (size_t fi = 0; fi < fields.count; ++fi) free(fields.items[fi]);
        free(fields.items);
        free(types.items);
        return NULL;
    }
    char *rest = join_fields_from(&fields, i);

    Syscall *sc = xmalloc(sizeof(*sc));
    memset(sc, 0, sizeof(*sc));
    sc->Number = num;
    sc->NumberText = xfmt2("%d", num);
    sc->Name = xstrdup2("");
    sc->Types = types.items;
    sc->TypesCount = types.count;
    sc->Alias = xstrdup2("");
    sc->Comment = xstrdup2("");
    sc->Ret = xstrdup2("");
    sc->Entry = xstrdup2("");
    sc->ArgsDisplay = xstrdup2("");
    sc->Signature = xstrdup2("");
    sc->Condition = xstrdup2(cond);
    sc->ManURL = xstrdup2("");
    sc->ManSection = xstrdup2("");
    sc->Args = NULL;
    sc->ArgsCount = 0;
    sc->HasProto = false;

    bool ok = false;
    if (rest[0] == '{') {
        char *inner_raw = NULL;
        char *alias = NULL;
        if (match_braced_proto(rest, &inner_raw, &alias)) {
            char *inner = trim_dup(inner_raw);
            free(inner_raw);
            size_t il = strlen(inner);
            if (il > 0 && inner[il - 1] == ';') {
                inner[il - 1] = '\0';
                char *trimmed = trim_dup(inner);
                free(inner);
                inner = trimmed;
            }
            size_t fstart = 0, na = 0, nb = 0, aa = 0, ab = 0;
            if (find_func_proto(inner, &fstart, &na, &nb, &aa, &ab)) {
                sc->HasProto = true;
                free(sc->Ret);
                char *ret_raw = xstrndup2(inner, fstart);
                sc->Ret = trim_dup(ret_raw);
                free(ret_raw);
                char *name = xstrndup2(inner + na, nb - na);
                free(sc->Name);
                sc->Name = name;
                free(sc->Entry);
                sc->Entry = xfmt2("sys_%s", name);
                free(sc->ArgsDisplay);
                char *raw_display = xstrndup2(inner + aa, ab - aa);
                sc->ArgsDisplay = trim_dup(raw_display);
                free(raw_display);
                free(sc->Signature);
                sc->Signature = xfmt2("%s(%s)", sc->Entry, sc->ArgsDisplay);
                sc->Args = parse_args(sc->ArgsDisplay, &sc->ArgsCount);
                if (alias && *alias) {
                    free(sc->Alias);
                    sc->Alias = xstrdup2(alias);
                }
                ok = true;
            } else {
                fprintf(stderr, "unparsed prototype for syscall %d: %s\n", num, inner);
            }
            free(inner);
        }
        free(alias);
    } else {
        free(sc->Comment);
        sc->Comment = xstrdup2(rest);
        StrVec f2 = split_fields(rest);
        if (f2.count == 1 && ident_token_ok(f2.items[0])) {
            const char *nm = f2.items[0];
            if (strncmp(nm, "sys_", 4) == 0) nm += 4;
            free(sc->Name);
            sc->Name = xstrdup2(nm);
        }
        for (size_t fi = 0; fi < f2.count; ++fi) free(f2.items[fi]);
        free(f2.items);
        free(sc->Signature);
        sc->Signature = xstrdup2(rest);
        ok = true;
    }

    free(rest);
    for (size_t fi = 0; fi < fields.count; ++fi) free(fields.items[fi]);
    free(fields.items);
    if (!ok) {
        /* The rejected entry is discarded. */
        return NULL;
    }
    return sc;
}

static void append_entry(ScVec *list, Syscall *sc)
{
    for (size_t i = 0; i < list->count; ++i) {
        if (list->items[i].Number == sc->Number) {
            if (entry_score(sc) > entry_score(&list->items[i])) {
                list->items[i] = *sc;
            }
            free(sc);
            return;
        }
    }
    if (list->count == list->cap) {
        list->cap = list->cap ? list->cap * 2 : 64;
        list->items = realloc(list->items, list->cap * sizeof(*list->items));
        if (!list->items) {
            fprintf(stderr, "ERROR: out of memory\n");
            exit(1);
        }
    }
    list->items[list->count++] = *sc;
    free(sc);
}

static StrVec join_continuations(const StrVec *raw)
{
    StrVec out = {0};
    char *buf = xstrdup2("");
    for (size_t li = 0; li < raw->count; ++li) {
        const char *l = raw->items[li];
        if (*buf) {
            char *t = trim_dup(l);
            char *joined = xfmt2("%s %s", buf, t);
            free(t);
            free(buf);
            buf = joined;
        } else {
            free(buf);
            buf = xstrdup2(l);
        }
        size_t bl = strlen(buf);
        while (bl > 0 && (buf[bl - 1] == ' ' || buf[bl - 1] == '\t')) {
            buf[--bl] = '\0';
        }
        if (bl > 0 && buf[bl - 1] == '\\') {
            buf[bl - 1] = '\0';
            continue;
        }
        strvec_push(&out, buf);
        buf = xstrdup2("");
    }
    if (*buf) {
        strvec_push(&out, buf);
    } else {
        free(buf);
    }
    return out;
}

static ScVec parse_syscalls(const char *src)
{
    StrVec raw = {0};
    const char *p = src;
    for (;;) {
        const char *q = strchr(p, '\n');
        if (!q) {
            strvec_push(&raw, xstrdup2(p));
            break;
        }
        strvec_push(&raw, xstrndup2(p, (size_t)(q - p)));
        p = q + 1;
    }
    StrVec lines = join_continuations(&raw);
    for (size_t i = 0; i < raw.count; ++i) free(raw.items[i]);
    free(raw.items);

    ScVec list = {0};
    StrVec conds = {0};
    for (size_t li = 0; li < lines.count; ++li) {
        char *t = trim_dup(lines.items[li]);
        if (!*t || t[0] == ';' || strncmp(t, "#include", 8) == 0) {
            free(t);
            continue;
        }
        if (strncmp(t, "#ifdef ", 7) == 0) {
            char *c = trim_dup(t + 7);
            strvec_push(&conds, c);
            free(t);
            continue;
        }
        if (strncmp(t, "#ifndef ", 8) == 0) {
            char *c = trim_dup(t + 8);
            char *neg = xfmt2("!%s", c);
            free(c);
            strvec_push(&conds, neg);
            free(t);
            continue;
        }
        if (strncmp(t, "#if ", 4) == 0) {
            char *c = trim_dup(t + 4);
            strvec_push(&conds, c);
            free(t);
            continue;
        }
        if (strcmp(t, "#else") == 0) {
            if (conds.count > 0) {
                char *top = conds.items[conds.count - 1];
                char *toggled;
                if (top[0] == '!') toggled = xstrdup2(top + 1);
                else toggled = xfmt2("!%s", top);
                free(top);
                conds.items[conds.count - 1] = toggled;
            }
            free(t);
            continue;
        }
        if (strcmp(t, "#endif") == 0) {
            if (conds.count > 0) {
                free(conds.items[--conds.count]);
            }
            free(t);
            continue;
        }
        if (t[0] == '#') {
            free(t);
            continue;
        }
        char *cond = join_conds(&conds);
        Syscall *sc = parse_entry(t, cond);
        free(cond);
        free(t);
        if (sc) append_entry(&list, sc);
    }
    for (size_t i = 0; i < conds.count; ++i) free(conds.items[i]);
    free(conds.items);
    for (size_t i = 0; i < lines.count; ++i) free(lines.items[i]);
    free(lines.items);

    for (size_t i = 0; i < list.count; ++i) {
        Syscall *sc = &list.items[i];
        const char *section = (sc->Number == 0) ? "9" : "2";
        free(sc->ManSection);
        sc->ManSection = xstrdup2(section);
        if (sc->Name && sc->Name[0]) {
            free(sc->ManURL);
            sc->ManURL = xfmt2("%s%s.%s", MAN_BASE, sc->Name, section);
        }
    }
    for (size_t i = 1; i < list.count; ++i) {
        Syscall tmp = list.items[i];
        size_t j = i;
        while (j > 0 && list.items[j - 1].Number > tmp.Number) {
            list.items[j] = list.items[j - 1];
            j--;
        }
        list.items[j] = tmp;
    }
    return list;
}

static void sb_append_html_escaped_buf(String_Builder *sb, const char *buf)
{
    if (!buf) return;
    for (const unsigned char *p = (const unsigned char *)buf; *p; ++p) {
        switch (*p) {
            case '"':  sb_append_cstr(sb, "&#34;"); break;
            case '&':  sb_append_cstr(sb, "&amp;"); break;
            case '\'': sb_append_cstr(sb, "&#39;"); break;
            case '+':  sb_append_cstr(sb, "&#43;"); break;
            case '<':  sb_append_cstr(sb, "&lt;"); break;
            case '>':  sb_append_cstr(sb, "&gt;"); break;
            default:   da_append(sb, *p); break;
        }
    }
}

static void render_page(String_Builder *sb, const Page *page)
{
#define OUT(buf, size) sb_append_buf(sb, buf, size);
#define ESCAPED(cstr) sb_append_html_escaped_buf(sb, cstr);
#define PCT sb_append_cstr(sb, "%")
#include PAGE_HEADER
#undef PCT
#undef ESCAPED
#undef OUT
}

static bool csv_needs_quotes(const char *field)
{
    if (!*field) return false;
    if (strcmp(field, "\\.") == 0) return true;
    if (strpbrk(field, ",\"\r\n")) return true;
    return is_space_char((unsigned char)field[0]);
}

static void csv_write_field(FILE *f, const char *field)
{
    if (!field) field = "";
    bool quote = csv_needs_quotes(field);
    if (quote) fputc('"', f);
    for (const char *p = field; *p; ++p) {
        if (*p == '"') fputc('"', f);
        fputc(*p, f);
    }
    if (quote) fputc('"', f);
}

static void csv_write_row(FILE *f, const char *const *fields, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (i) fputc(',', f);
        csv_write_field(f, fields[i]);
    }
    fputc('\n', f);
}

static bool write_csv(const char *path, const Syscall *syscalls, size_t count)
{
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    const char *header[] = {"number", "name", "types", "alias", "signature", "condition", "man_url"};
    csv_write_row(f, header, 7);
    for (size_t i = 0; i < count; ++i) {
        const Syscall *sc = &syscalls[i];
        String_Builder types = {0};
        for (size_t ti = 0; ti < sc->TypesCount; ++ti) {
            if (ti) sb_append_cstr(&types, " ");
            sb_append_cstr(&types, sc->Types[ti] ? sc->Types[ti] : "");
        }
        sb_append_null(&types);
        const char *row[] = {
            sc->NumberText ? sc->NumberText : "",
            sc->Name ? sc->Name : "",
            types.items ? types.items : "",
            sc->Alias ? sc->Alias : "",
            sc->Signature ? sc->Signature : "",
            sc->Condition ? sc->Condition : "",
            sc->ManURL ? sc->ManURL : "",
        };
        csv_write_row(f, row, 7);
        free(types.items);
    }
    int err = ferror(f);
    fclose(f);
    return err == 0;
}

static char *join_path2(const char *a, const char *b)
{
    if (!a || !*a || strcmp(a, ".") == 0) return xstrdup2(b);
    size_t n = strlen(a);
    if (a[n - 1] == '/') return xfmt2("%s%s", a, b);
    return xfmt2("%s/%s", a, b);
}

static char *read_text_file(const char *path, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long size = ftell(f);
    if (size < 0) { fclose(f); return NULL; }
    rewind(f);
    char *data = xmalloc((size_t)size + 1);
    size_t n = fread(data, 1, (size_t)size, f);
    fclose(f);
    data[n] = '\0';
    if (len_out) *len_out = n;
    return data;
}

int main(int argc, char *argv[])
{
    const char *dirpath = NULL;
    if (argc > 1) {
        dirpath = argv[1];
    } else if (access(MASTER, F_OK) == 0) {
        dirpath = ".";
    } else {
        dirpath = DEFAULT_DIR;
    }

    char *master_path = join_path2(dirpath, MASTER);
    char *src = read_text_file(master_path, NULL);
    if (!src) {
        fprintf(stderr, "%s: %s\n", master_path, strerror(errno));
        free(master_path);
        return 1;
    }
    free(master_path);

    ScVec list = parse_syscalls(src);
    free(src);

    char *csv_path = join_path2(dirpath, "syscalls.csv");
    if (!write_csv(csv_path, list.items, list.count)) {
        fprintf(stderr, "CSV error: %s\n", strerror(errno));
    }
    free(csv_path);

    Page page = {0};
    page.Title = "Searchable OpenBSD Syscall Table for OpenBSD " VERSION;
    page.Version = VERSION;
    page.PageURL = PAGE_URL;
    page.SourceURL = SOURCE_URL;
    page.TypeLegend = type_legend;
    page.TypeLegendCount = sizeof(type_legend) / sizeof(type_legend[0]);
    page.Syscalls = list.items;
    page.SyscallsCount = list.count;

    String_Builder out = {0};
    render_page(&out, &page);
    char *html_path = join_path2(dirpath, "index.html");
    if (!nob_write_entire_file(html_path, out.items, out.count)) {
        fprintf(stderr, "File error: %s\n", strerror(errno));
        free(out.items);
        free(html_path);
        return 1;
    }
    free(out.items);
    free(html_path);

    StrVec count_names = {0};
    size_t *count_vals = NULL;
    size_t count_cap = 0, count_len = 0;
    for (size_t i = 0; i < list.count; ++i) {
        const Syscall *sc = &list.items[i];
        for (size_t ti = 0; ti < sc->TypesCount; ++ti) {
            const char *name = sc->Types[ti];
            size_t idx = 0;
            bool found = false;
            for (; idx < count_len; ++idx) {
                if (strcmp(count_names.items[idx], name) == 0) { found = true; break; }
            }
            if (!found) {
                if (count_len == count_cap) {
                    count_cap = count_cap ? count_cap * 2 : 8;
                    count_vals = realloc(count_vals, count_cap * sizeof(*count_vals));
                    if (!count_vals) {
                        fprintf(stderr, "ERROR: out of memory\n");
                        exit(1);
                    }
                }
                strvec_push(&count_names, xstrdup2(name));
                count_vals[count_len] = 0;
                idx = count_len++;
            }
            count_vals[idx]++;
        }
    }
    for (size_t i = 1; i < count_len; ++i) {
        char *name = count_names.items[i];
        size_t val = count_vals[i];
        size_t j = i;
        while (j > 0 && strcmp(count_names.items[j - 1], name) > 0) {
            count_names.items[j] = count_names.items[j - 1];
            count_vals[j] = count_vals[j - 1];
            j--;
        }
        count_names.items[j] = name;
        count_vals[j] = val;
    }
    String_Builder parts = {0};
    for (size_t i = 0; i < count_len; ++i) {
        if (i) sb_append_cstr(&parts, " ");
        char *part = xfmt2("%s=%zu", count_names.items[i], count_vals[i]);
        sb_append_cstr(&parts, part);
        free(part);
    }
    sb_append_null(&parts);
    fprintf(stderr, "Generated index.html and syscalls.csv (%zu syscalls; %s)\n",
            list.count, parts.items ? parts.items : "");
    free(parts.items);
    for (size_t i = 0; i < count_len; ++i) free(count_names.items[i]);
    free(count_names.items);
    free(count_vals);
    return 0;
}
