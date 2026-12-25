#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <stdarg.h>

#define NOB_IMPLEMENTATION
#define NOB_STRIP_PREFIX
#include "nob.h"

#define VERSION "15.0"
#define MAN_PATH "FreeBSD+" VERSION "-RELEASE"
#define PAGE_URL "https://thatsillyman.win/resources/freebsd/syscall-table/"
#define SOURCE_URL "https://cgit.freebsd.org/src/plain/sys/kern/syscalls.master?h=releng/" VERSION
#define MAN_BASE "https://man.freebsd.org/cgi/man.cgi?query="
#define MASTER "syscalls.master"

#ifndef PAGE_HEADER
#define PAGE_HEADER "freebsd_syscalls_page.h"
#endif

#ifndef DEFAULT_DIR
#define DEFAULT_DIR "resources/freebsd/syscall-table"
#endif

typedef struct {
    char *Type;
    char *Name;
} Arg;

typedef struct {
    char *Number;
    char *Name;
    char **Types;
    size_t TypesCount;
    char *Audit;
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
} Syscall;

typedef struct {
    const char *Name;
    const char *Desc;
} TypeInfo;

static const TypeInfo type_legend[] = {
    {"STD", "always included"},
    {"CAPENABLED", "allowed in capability mode"},
    {"COMPAT", "included only on COMPAT kernels"},
    {"COMPAT4-14", "included only for the matching COMPAT_FREEBSD<n> ABI"},
    {"OBSOL", "obsolete, not included in the system"},
    {"RESERVED", "reserved for local or vendor use"},
    {"UNIMPL", "not implemented, placeholder only"},
    {"NOSTD", "implemented as a loadable module"},
    {"NODEF", "entry only, no structure or prototype is generated"},
    {"NOARGS", "like STD, but no argument structure is generated"},
    {"NOPROTO", "like STD, but no prototype is generated"},
    {"NOLIB", "no stubs are generated in libc or libsys"},
    {"NOTSTATIC", "the syscall is loadable"},
    {"NORETURN", "the syscall does not return"},
    {"SYSMUX", "syscall multiplexer, handled in MD syscall code"},
};

typedef struct {
    const char *OutDir;
    const char *Name;
    const char *Arch;
    const char *Title;
    const char *PageURL;
    const char *Version;
    const char *SourceURL;
    const char *ABIRefName;
    const char *ABIRefURL;
    const TypeInfo *TypeLegend;
    size_t TypeLegendCount;
    const Syscall *Syscalls;
    size_t SyscallsCount;
    const char *Registers[6];
    size_t RegistersCount;
    const char *ReturnReg;
    const char *SyscallReg;
} Page;

typedef struct {
    const char *Name;
    const char *Arch;
    const char *Title;
    const char *PageURL;
    const char *Registers[6];
    const char *ReturnReg;
    const char *SyscallReg;
    const char *ABIRefName;
    const char *ABIRefURL;
    const char *OutDir;
} ArchConfig;

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} StrVec;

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

static bool is_word_char2(unsigned char c)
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

static char *collapse_fields(const char *s)
{
    StrVec f = split_fields(s);
    char *out = join_fields_from(&f, 0);
    for (size_t i = 0; i < f.count; ++i) free(f.items[i]);
    free(f.items);
    return out;
}

static bool is_number_spec(const char *s)
{
    if (!s || !*s) return false;
    const char *dash = strchr(s, '-');
    size_t len1 = dash ? (size_t)(dash - s) : strlen(s);
    if (len1 == 0) return false;
    for (size_t i = 0; i < len1; ++i) {
        if (!isdigit((unsigned char)s[i])) return false;
    }
    if (dash) {
        const char *p = dash + 1;
        if (!*p) return false;
        for (; *p; ++p) {
            if (!isdigit((unsigned char)*p)) return false;
        }
    }
    return true;
}

static bool type_token_ok(const char *s)
{
    if (!s || !*s) return false;
    const char *p = s;
    for (;;) {
        if (!(p[0] >= 'A' && p[0] <= 'Z')) return false;
        p++;
        while ((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_') p++;
        if (!*p) return true;
        if (*p != '|') return false;
        p++;
        if (!*p) return false;
    }
}

static int first_number(const char *s)
{
    if (!s) return 0;
    char *tmp = xstrdup2(s);
    char *dash = strchr(tmp, '-');
    if (dash) *dash = '\0';
    int n = atoi(tmp);
    free(tmp);
    return n;
}

static char *condition_for(const StrVec *types)
{
    String_Builder sb = {0};
    bool first = true;
    for (size_t i = 0; i < types->count; ++i) {
        const char *t = types->items[i];
        const char *cond = NULL;
        char *owned = NULL;
        if (strcmp(t, "COMPAT") == 0) {
            cond = "COMPAT_FREEBSD";
        } else if (strncmp(t, "COMPAT", 6) == 0) {
            owned = xfmt2("COMPAT_FREEBSD%s", t + 6);
            cond = owned;
        } else if (strcmp(t, "NOSTD") == 0) {
            cond = "loadable kernel module";
        }
        if (cond) {
            if (!first) sb_append_cstr(&sb, " && ");
            sb_append_cstr(&sb, cond);
            first = false;
        }
        free(owned);
    }
    sb_append_null(&sb);
    char *out = xstrdup2(sb.items ? sb.items : "");
    free(sb.items);
    return out;
}

static bool sal_keyword(const char *p)
{
    static const char *keys[] = {
        "In", "Out", "Inout", "Contains", "Post", "Pre", "Field", "Struct", "Reserved"
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        size_t n = strlen(keys[i]);
        if (strncmp(p, keys[i], n) == 0) return true;
    }
    return false;
}

static char *sal_remove(const char *s)
{
    String_Builder sb = {0};
    size_t len = strlen(s);
    size_t i = 0;
    while (i < len) {
        if (s[i] == '_' && (i == 0 || !is_word_char2((unsigned char)s[i - 1])) && sal_keyword(s + i + 1)) {
            size_t k = i + 1;
            while (k + 1 < len && is_word_char2((unsigned char)s[k + 1])) k++;
            size_t last_us = (size_t)-1;
            for (size_t t = i + 1; t <= k; ++t) {
                if (s[t] == '_') last_us = t;
            }
            if (last_us == (size_t)-1) {
                da_append(&sb, s[i]);
                i++;
                continue;
            }
            size_t j = last_us + 1;
            if (j < len && s[j] == '(') {
                size_t p = j + 1;
                while (p < len && s[p] != ')') p++;
                if (p < len) j = p + 1;
            }
            i = j;
            continue;
        }
        da_append(&sb, s[i]);
        i++;
    }
    sb_append_null(&sb);
    char *out = xstrdup2(sb.items ? sb.items : "");
    free(sb.items);
    return out;
}

static char *extract_proto(const char *s)
{
    const char *start = strchr(s, '{');
    const char *end = strrchr(s, '}');
    if (!start || !end || end < start) return xstrdup2("");
    size_t a = (size_t)(start - s) + 1;
    size_t b = (size_t)(end - s);
    if (b < a) return xstrdup2("");
    char *raw = xstrndup2(s + a, b - a);
    char *out = trim_dup(raw);
    free(raw);
    return out;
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
        if (!*part || strcmp(part, "...") == 0) {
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
            char *star = strchr(arg.Name, '*');
            if (star) {
                size_t idx = (size_t)(star - arg.Name);
                char *prefix = xstrndup2(arg.Name, idx + 1);
                char *joined = xfmt2("%s %s", arg.Type, prefix);
                free(prefix);
                free(arg.Type);
                arg.Type = trim_dup(joined);
                free(joined);
                char *rest = xstrdup2(arg.Name + idx + 1);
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

static bool parse_proto(const char *proto_in, char **ret_out, char **entry_out,
                        char **display_out, Arg **args_out, size_t *args_count_out)
{
    *ret_out = xstrdup2("");
    *entry_out = xstrdup2("");
    *display_out = xstrdup2("");
    *args_out = NULL;
    *args_count_out = 0;

    char *proto = collapse_fields(proto_in);
    size_t plen = strlen(proto);
    if (plen > 0 && proto[plen - 1] == ';') {
        proto[plen - 1] = '\0';
    }
    char *trimmed = trim_dup(proto);
    free(proto);
    proto = trimmed;
    plen = strlen(proto);
    if (plen == 0 || proto[plen - 1] != ')') {
        free(proto);
        return false;
    }

    size_t name_start = 0, name_len = 0, open_pos = 0;
    bool matched = false;
    for (size_t i = 0; i < plen; ++i) {
        unsigned char c = (unsigned char)proto[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
            size_t j = i + 1;
            while (j < plen) {
                unsigned char d = (unsigned char)proto[j];
                if ((d >= 'a' && d <= 'z') || (d >= 'A' && d <= 'Z') ||
                    (d >= '0' && d <= '9') || d == '_') j++;
                else break;
            }
            size_t k = j;
            while (k < plen && is_space_char((unsigned char)proto[k])) k++;
            if (k < plen && proto[k] == '(') {
                name_start = i;
                name_len = j - i;
                open_pos = k;
                matched = true;
                break;
            }
            i = j - 1;
        }
    }
    if (!matched) {
        free(proto);
        return false;
    }
    char *name = xstrndup2(proto + name_start, name_len);
    size_t params_start = open_pos + 1;
    size_t params_end = plen - 1;
    char *params = xstrndup2(proto + params_start, params_end - params_start);

    size_t idx = 0;
    bool found_idx = false;
    if (plen >= name_len) {
        for (size_t pos = plen - name_len + 1; pos-- > 0;) {
            if (memcmp(proto + pos, name, name_len) == 0) {
                idx = pos;
                found_idx = true;
                break;
            }
        }
    }
    if (!found_idx) idx = 0;
    char *ret_raw = xstrndup2(proto, idx);
    char *ret_trim = trim_dup(ret_raw);
    free(ret_raw);
    char *ret_no_sal = sal_remove(ret_trim);
    free(ret_trim);
    char *ret = collapse_fields(ret_no_sal);
    free(ret_no_sal);

    char *params_no_sal = sal_remove(params);
    free(params);
    char *display = collapse_fields(params_no_sal);
    Arg *args = parse_args(params_no_sal, args_count_out);
    free(params_no_sal);

    char *entry = xfmt2("sys_%s", name);
    free(name);
    free(proto);
    *ret_out = ret;
    *entry_out = entry;
    *display_out = display;
    *args_out = args;
    return true;
}

typedef struct {
    Syscall sc;
    size_t consumed;
    bool ok;
} EntryResult;

static EntryResult parse_entry(char **lines, size_t nlines, size_t i)
{
    EntryResult res = {0};
    char *rest = NULL;
    StrVec fields = split_fields(lines[i]);
    if (fields.count < 3) goto done;
    if (!is_number_spec(fields.items[0])) goto done;
    if (strncmp(fields.items[1], "AUE_", 4) != 0) goto done;
    if (!type_token_ok(fields.items[2])) goto done;

    Syscall *sc = &res.sc;
    sc->Number = xstrdup2(fields.items[0]);
    sc->Audit = xstrdup2(fields.items[1]);
    StrVec types = split_sep(fields.items[2], '|');
    sc->TypesCount = types.count;
    sc->Types = xmalloc(types.count * sizeof(char *));
    for (size_t ti = 0; ti < types.count; ++ti) sc->Types[ti] = types.items[ti];
    free(types.items);
    sc->Condition = condition_for(&(StrVec){ .items = sc->Types, .count = sc->TypesCount });

    rest = join_fields_from(&fields, 3);
    if (strchr(rest, '{')) {
        char *buf = xstrdup2(rest);
        size_t consumed = 0;
        size_t j = i;
        while (!strchr(buf, '}') && j + 1 < nlines) {
            j++;
            consumed++;
            char *next = trim_dup(lines[j]);
            char *joined = xfmt2("%s %s", buf, next);
            free(next);
            free(buf);
            buf = joined;
        }
        char *proto = extract_proto(buf);
        if (*proto) {
            sc->HasProto = true;
            char *ret = NULL, *entry = NULL, *display = NULL;
            Arg *args = NULL;
            size_t args_count = 0;
            parse_proto(proto, &ret, &entry, &display, &args, &args_count);
            sc->Ret = ret;
            sc->Entry = entry;
            sc->ArgsDisplay = display;
            sc->Args = args;
            sc->ArgsCount = args_count;
            if (*sc->Entry) {
                sc->Name = xstrdup2(sc->Entry + 4);
                sc->Signature = xfmt2("%s(%s)", sc->Entry, sc->ArgsDisplay);
            }
            const char *close = strchr(buf, '}');
            if (close) {
                char *tail_raw = trim_dup(close + 1);
                if (*tail_raw) {
                    sc->Alias = xstrdup2(tail_raw);
                    if (!sc->Name || !*sc->Name) {
                        free(sc->Name);
                        sc->Name = xstrdup2(tail_raw);
                    }
                }
                free(tail_raw);
            }
        }
        free(proto);
        free(buf);
        res.consumed = consumed;
        res.ok = true;
        if (sc->Name && *sc->Name) {
            sc->ManURL = xfmt2("%s%s&sektion=2&manpath=%s", MAN_BASE, sc->Name, MAN_PATH);
        }
        goto done;
    }

    sc->Comment = xstrdup2(rest);
    StrVec tokens = split_fields(rest);
    if (tokens.count > 0) {
        sc->Name = xstrdup2(tokens.items[0]);
        if (tokens.count >= 2) sc->Alias = xstrdup2(tokens.items[1]);
    }
    for (size_t ti = 0; ti < tokens.count; ++ti) free(tokens.items[ti]);
    free(tokens.items);
    if (sc->Name && *sc->Name) {
        sc->ManURL = xfmt2("%s%s&sektion=2&manpath=%s", MAN_BASE, sc->Name, MAN_PATH);
    }
    res.consumed = 0;
    res.ok = true;

done:
    free(rest ? rest : NULL);
    for (size_t fi = 0; fi < fields.count; ++fi) free(fields.items[fi]);
    free(fields.items);
    return res;
}

static Syscall *parse_syscalls(const char *src, size_t *count_out)
{
    StrVec lines = {0};
    const char *p = src;
    for (;;) {
        const char *nl = strchr(p, '\n');
        if (!nl) {
            strvec_push(&lines, xstrdup2(p));
            break;
        }
        strvec_push(&lines, xstrndup2(p, (size_t)(nl - p)));
        p = nl + 1;
    }

    Syscall *syscalls = NULL;
    size_t count = 0, cap = 0;
    for (size_t i = 0; i < lines.count; ++i) {
        char *trimmed = trim_dup(lines.items[i]);
        if (!*trimmed || trimmed[0] == ';' || trimmed[0] == '#') {
            free(trimmed);
            continue;
        }
        free(trimmed);
        EntryResult entry = parse_entry(lines.items, lines.count, i);
        if (!entry.ok) continue;
        i += entry.consumed;
        if (count == cap) {
            cap = cap ? cap * 2 : 64;
            syscalls = realloc(syscalls, cap * sizeof(*syscalls));
            if (!syscalls) {
                fprintf(stderr, "ERROR: out of memory\n");
                exit(1);
            }
        }
        syscalls[count++] = entry.sc;
    }
    for (size_t i = 0; i < lines.count; ++i) free(lines.items[i]);
    free(lines.items);

    for (size_t i = 1; i < count; ++i) {
        Syscall tmp = syscalls[i];
        int tmp_num = first_number(tmp.Number);
        size_t j = i;
        while (j > 0 && first_number(syscalls[j - 1].Number) > tmp_num) {
            syscalls[j] = syscalls[j - 1];
            j--;
        }
        syscalls[j] = tmp;
    }
    *count_out = count;
    return syscalls;
}

// Matches html/template's HTML escaper.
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

static void render_page(String_Builder *sb, const Page *page, const Syscall *syscalls, size_t syscalls_count)
{
#define OUT(buf, size) sb_append_buf(sb, buf, size);
#define ESCAPED(cstr) sb_append_html_escaped_buf(sb, cstr);
#define PCT sb_append_cstr(sb, "%")
#include PAGE_HEADER
#undef PCT
#undef ESCAPED
#undef OUT
    (void)syscalls;
    (void)syscalls_count;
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
    const char *header[] = {"number", "name", "types", "audit", "alias", "signature", "condition", "man_url"};
    csv_write_row(f, header, 8);
    for (size_t i = 0; i < count; ++i) {
        const Syscall *sc = &syscalls[i];
        String_Builder types = {0};
        for (size_t ti = 0; ti < sc->TypesCount; ++ti) {
            if (ti) sb_append_cstr(&types, "|");
            sb_append_cstr(&types, sc->Types[ti] ? sc->Types[ti] : "");
        }
        sb_append_null(&types);
        const char *row[] = {
            sc->Number ? sc->Number : "",
            sc->Name ? sc->Name : "",
            types.items ? types.items : "",
            sc->Audit ? sc->Audit : "",
            sc->Alias ? sc->Alias : "",
            sc->Signature ? sc->Signature : "",
            sc->Condition ? sc->Condition : "",
            sc->ManURL ? sc->ManURL : "",
        };
        csv_write_row(f, row, 8);
        free(types.items);
    }
    int err = ferror(f);
    fclose(f);
    return err == 0;
}

static bool mkdir_p(const char *path)
{
    char *tmp = xstrdup2(path);
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    int rc = mkdir(tmp, 0755);
    free(tmp);
    return rc == 0 || errno == EEXIST;
}

static char *join_path2(const char *a, const char *b)
{
    if (!a || !*a || strcmp(a, ".") == 0) return xstrdup2(b);
    size_t n = strlen(a);
    if (a[n - 1] == '/') return xfmt2("%s%s", a, b);
    return xfmt2("%s/%s", a, b);
}

static void generate_page(const char *dirpath, const ArchConfig *conf, const Syscall *syscalls, size_t count)
{
    char *outdir = join_path2(dirpath, conf->OutDir);
    if (!mkdir_p(outdir)) {
        fprintf(stderr, "[%s] mkdir error: %s\n", conf->Name, strerror(errno));
        free(outdir);
        return;
    }
    char *csv_link = join_path2(outdir, "syscalls.csv");
    if (remove(csv_link) != 0 && errno != ENOENT) {
        fprintf(stderr, "[%s] CSV remove error: %s\n", conf->Name, strerror(errno));
    }
    if (symlink("../syscalls.csv", csv_link) != 0) {
        fprintf(stderr, "[%s] CSV symlink error: %s\n", conf->Name, strerror(errno));
    }
    free(csv_link);

    Page page = {0};
    page.OutDir = conf->OutDir;
    page.Name = conf->Name;
    page.Arch = conf->Arch;
    page.Title = conf->Title;
    page.PageURL = conf->PageURL;
    page.Version = VERSION;
    page.SourceURL = SOURCE_URL;
    page.ABIRefName = conf->ABIRefName;
    page.ABIRefURL = conf->ABIRefURL;
    page.TypeLegend = type_legend;
    page.TypeLegendCount = sizeof(type_legend) / sizeof(type_legend[0]);
    page.Syscalls = syscalls;
    page.SyscallsCount = count;
    for (size_t i = 0; i < 6; ++i) page.Registers[i] = conf->Registers[i];
    page.RegistersCount = 6;
    page.ReturnReg = conf->ReturnReg;
    page.SyscallReg = conf->SyscallReg;

    String_Builder out = {0};
    render_page(&out, &page, syscalls, count);
    char *outpath = join_path2(outdir, "index.html");
    if (!nob_write_entire_file(outpath, out.items, out.count)) {
        fprintf(stderr, "[%s] File error\n", conf->Name);
        free(out.items);
        free(outpath);
        free(outdir);
        return;
    }
    printf("Generated %s\n", outpath);
    free(out.items);
    free(outpath);
    free(outdir);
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

    size_t count = 0;
    Syscall *syscalls = parse_syscalls(src, &count);
    free(src);

    char *csv_path = join_path2(dirpath, "syscalls.csv");
    if (!write_csv(csv_path, syscalls, count)) {
        fprintf(stderr, "CSV error: %s\n", strerror(errno));
    }
    free(csv_path);

    static const ArchConfig configs[] = {
        {
            .Name = "x86_64",
            .Arch = "x86_64",
            .Title = "Searchable FreeBSD Syscall Table for x86_64",
            .PageURL = PAGE_URL,
            .Registers = {"rdi", "rsi", "rdx", "r10", "r8", "r9"},
            .ReturnReg = "%rax",
            .SyscallReg = "%rax",
            .ABIRefName = "x86-64.net syscall ABI",
            .ABIRefURL = "https://x86-64.net/abi/syscalls/",
            .OutDir = "x86_64",
        },
        {
            .Name = "arm64",
            .Arch = "ARM64",
            .Title = "Searchable FreeBSD Syscall Table for ARM64",
            .PageURL = PAGE_URL "arm64/",
            .Registers = {"x0", "x1", "x2", "x3", "x4", "x5"},
            .ReturnReg = "%x0",
            .SyscallReg = "%x8",
            .ABIRefName = "Arm 64-bit Procedure Call Standard (AAPCS64)",
            .ABIRefURL = "https://developer.arm.com/documentation/102374/0102/Procedure-Call-Standard",
            .OutDir = "arm64",
        },
        {
            .Name = "riscv64",
            .Arch = "RISC-V",
            .Title = "Searchable FreeBSD Syscall Table for RISC-V",
            .PageURL = PAGE_URL "riscv64/",
            .Registers = {"a0", "a1", "a2", "a3", "a4", "a5"},
            .ReturnReg = "%a0",
            .SyscallReg = "%a7",
            .ABIRefName = "RISC-V Register Convention (psABI)",
            .ABIRefURL = "https://docs.riscv.org/reference/abi/v1.0/riscv-cc-register-convention.html",
            .OutDir = "riscv64",
        },
    };
    for (size_t i = 0; i < sizeof(configs) / sizeof(configs[0]); ++i) {
        generate_page(dirpath, &configs[i], syscalls, count);
    }
    fprintf(stderr, "Generated %zu architecture pages (%zu syscalls)\n",
            sizeof(configs) / sizeof(configs[0]), count);
    return 0;
}
