#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>

#define NOB_IMPLEMENTATION
#define NOB_STRIP_PREFIX
#include "nob.h"

#define VERSION "7.2"
#define KERNEL_BASE "https://raw.githubusercontent.com/torvalds/linux/v" VERSION

#ifndef PAGE_HEADER
#define PAGE_HEADER "syscalls_page.h"
#endif

#ifndef DEFAULT_DIR
#define DEFAULT_DIR "linux/syscall-table"
#endif

typedef struct {
    char *number;
    char *name;
    bool implemented;
    char *entrypoint;
    char **args;
    size_t args_count;
} Syscall;

typedef struct {
    const char *arch;
    const char *title;
    const char *page_url;
    const char *table_url;
    const char *table_name;
    const char *registers[6];
    const char *return_reg;
    const char *syscall_reg;
    const char *out_file;
} Page;

// Matches html/template's HTML escaper.
void sb_append_html_escaped_buf(String_Builder *sb, const char *buf)
{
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

void render_page(String_Builder *sb, const Page *page, const Syscall *syscalls, size_t syscalls_count)
{
#define OUT(buf, size) sb_append_buf(sb, buf, size);
#define ESCAPED(cstr) sb_append_html_escaped_buf(sb, cstr);
#define PCT sb_append_cstr(sb, "%")
#include PAGE_HEADER
#undef PCT
#undef ESCAPED
#undef OUT
}

bool fetch_url(const char *url, String_Builder *sb)
{
    char *command = temp_sprintf("curl -fsSL -- '%s'", url);
    FILE *pipe = popen(command, "r");
    if (pipe == NULL) {
        fprintf(stderr, "ERROR: could not run curl: %s\n", strerror(errno));
        return false;
    }

    char buffer[4096];
    size_t n;
    while ((n = fread(buffer, 1, sizeof(buffer), pipe)) > 0) {
        sb_append_buf(sb, buffer, n);
    }

    int status = pclose(pipe);
    if (status != 0) {
        fprintf(stderr, "ERROR: could not download %s\n", url);
        return false;
    }
    return true;
}

char *sb_to_cstr(const String_Builder *sb)
{
    char *s = malloc(sb->count + 1);
    if (s == NULL) {
        fprintf(stderr, "ERROR: out of memory\n");
        exit(1);
    }
    memcpy(s, sb->items, sb->count);
    s[sb->count] = '\0';
    return s;
}

char *xstrndup(const char *s, size_t n)
{
    char *copy = malloc(n + 1);
    if (copy == NULL) {
        fprintf(stderr, "ERROR: out of memory\n");
        exit(1);
    }
    memcpy(copy, s, n);
    copy[n] = '\0';
    return copy;
}

bool is_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

bool is_regex_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\f' || c == '\r';
}

bool is_word_char(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

bool has_suffix(const char *s, const char *suffix)
{
    size_t s_len = strlen(s);
    size_t suffix_len = strlen(suffix);
    if (suffix_len > s_len) return false;
    return strcmp(s + s_len - suffix_len, suffix) == 0;
}

char *clean_arg(const char *s, size_t n)
{
    char *tmp = malloc(n + 1);
    if (tmp == NULL) {
        fprintf(stderr, "ERROR: out of memory\n");
        exit(1);
    }

    size_t m = 0;
    for (size_t i = 0; i < n;) {
        if (i + 7 <= n && memcmp(s + i, "__user ", 7) == 0) {
            i += 7;
            continue;
        }
        tmp[m++] = s[i++];
    }
    tmp[m] = '\0';

    size_t a = 0;
    size_t b = m;
    while (a < b && is_space((unsigned char)tmp[a])) a++;
    while (b > a && is_space((unsigned char)tmp[b - 1])) b--;

    char *res = xstrndup(tmp + a, b - a);
    free(tmp);
    return res;
}

void append_arg(Syscall *sc, size_t *capacity, char *arg)
{
    if (sc->args_count == *capacity) {
        *capacity = *capacity == 0 ? 4 : *capacity * 2;
        sc->args = realloc(sc->args, *capacity * sizeof(*sc->args));
        if (sc->args == NULL) {
            fprintf(stderr, "ERROR: out of memory\n");
            exit(1);
        }
    }
    sc->args[sc->args_count++] = arg;
}

bool find_syscall_decl(const char *headers, const char *entry, const char **capture, size_t *capture_len)
{
    const char *asmlinkage_prefix = "asmlinkage long ";
    const char *unsigned_prefix = "unsigned long ";
    size_t asmlinkage_len = strlen(asmlinkage_prefix);
    size_t unsigned_len = strlen(unsigned_prefix);
    size_t entry_len = strlen(entry);
    size_t headers_len = strlen(headers);

    for (size_t i = 0; i < headers_len; ++i) {
        size_t prefix_len = 0;
        if (strncmp(headers + i, asmlinkage_prefix, asmlinkage_len) == 0) {
            prefix_len = asmlinkage_len;
        } else if (strncmp(headers + i, unsigned_prefix, unsigned_len) == 0) {
            prefix_len = unsigned_len;
        } else {
            continue;
        }

        size_t pos = i + prefix_len;
        if (pos + entry_len >= headers_len) continue;
        if (memcmp(headers + pos, entry, entry_len) != 0) continue;

        size_t open = pos + entry_len;
        if (headers[open] != '(') continue;

        size_t close = open + 1;
        while (close < headers_len && headers[close] != ')') close++;
        if (close >= headers_len) continue;
        if (close == open + 1) continue;
        if (close + 1 >= headers_len || headers[close + 1] != ';') continue;

        *capture = headers + open + 1;
        *capture_len = close - (open + 1);
        return true;
    }
    return false;
}

Syscall parse_entry(const char *num, const char *name, const char *entry, const char *headers)
{
    Syscall sc = {0};
    sc.number = xstrndup(num, strlen(num));
    sc.name = xstrndup(name, strlen(name));

    if (entry == NULL || entry[0] == '\0') {
        sc.implemented = false;
        sc.entrypoint = xstrndup("", 0);
        return sc;
    }

    char *resolved = xstrndup(entry, strlen(entry));
    if (strcmp(resolved, "sys_mmap") == 0) {
        free(resolved);
        resolved = xstrndup("ksys_mmap_pgoff", strlen("ksys_mmap_pgoff"));
    }

    const char *capture = NULL;
    size_t capture_len = 0;
    size_t capacity = 0;

    if (find_syscall_decl(headers, resolved, &capture, &capture_len)) {
        if (capture_len == 4 && memcmp(capture, "void", 4) == 0) {
            // No arguments.
        } else {
            size_t start = 0;
            for (size_t i = 0; i <= capture_len; ++i) {
                if (i == capture_len || capture[i] == ',') {
                    append_arg(&sc, &capacity, clean_arg(capture + start, i - start));
                    start = i + 1;
                }
            }
        }
    } else if (strcmp(resolved, "sys_rt_sigreturn") == 0) {
        // No arguments.
    } else if (strcmp(resolved, "sys_modify_ldt") == 0) {
        append_arg(&sc, &capacity, xstrndup("int func", strlen("int func")));
        append_arg(&sc, &capacity, xstrndup("void *ptr", strlen("void *ptr")));
        append_arg(&sc, &capacity, xstrndup("unsigned long bytecount", strlen("unsigned long bytecount")));
    } else if (strcmp(resolved, "sys_arch_prctl") == 0) {
        append_arg(&sc, &capacity, xstrndup("int option", strlen("int option")));
        append_arg(&sc, &capacity, xstrndup("unsigned long arg2", strlen("unsigned long arg2")));
    } else if (strcmp(resolved, "sys_iopl") == 0) {
        append_arg(&sc, &capacity, xstrndup("unsigned int level", strlen("unsigned int level")));
    } else {
        append_arg(&sc, &capacity, xstrndup("complex arguments", strlen("complex arguments")));
    }

    sc.implemented = true;
    if (strncmp(resolved, "sys_", 4) == 0) {
        sc.entrypoint = xstrndup(resolved + 4, strlen(resolved + 4));
    } else {
        sc.entrypoint = xstrndup(resolved, strlen(resolved));
    }
    free(resolved);
    return sc;
}

void append_syscall(Syscall **syscalls, size_t *count, size_t *capacity, Syscall sc)
{
    if (*count == *capacity) {
        *capacity = *capacity == 0 ? 64 : *capacity * 2;
        *syscalls = realloc(*syscalls, *capacity * sizeof(**syscalls));
        if (*syscalls == NULL) {
            fprintf(stderr, "ERROR: out of memory\n");
            exit(1);
        }
    }
    (*syscalls)[(*count)++] = sc;
}

void parse_tbl(const char *table, const char *headers, Syscall **out_syscalls, size_t *out_count)
{
    Syscall *syscalls = NULL;
    size_t count = 0;
    size_t capacity = 0;
    size_t len = strlen(table);
    size_t pos = 0;

    while (pos < len) {
        size_t end = pos;
        while (end < len && table[end] != '\n') end++;

        char *line = xstrndup(table + pos, end - pos);
        char *s = line;
        while (*s && is_space((unsigned char)*s)) s++;
        char *e = s + strlen(s);
        while (e > s && is_space((unsigned char)e[-1])) e--;
        *e = '\0';

        if (*s == '\0' || *s == '#') {
            free(line);
        } else {
            char *fields[4];
            size_t nfields = 0;
            char *p = s;
            while (*p) {
                while (*p && is_space((unsigned char)*p)) p++;
                if (*p == '\0') break;
                char *start = p;
                while (*p && !is_space((unsigned char)*p)) p++;
                if (*p) *p++ = '\0';
                if (nfields < 4) fields[nfields++] = start;
            }

            if (nfields >= 3 && strcmp(fields[1], "x32") != 0) {
                const char *entry = nfields >= 4 ? fields[3] : "";
                Syscall sc = parse_entry(fields[0], fields[2], entry, headers);
                append_syscall(&syscalls, &count, &capacity, sc);
            }
            free(line);
        }

        pos = end + 1;
    }

    *out_syscalls = syscalls;
    *out_count = count;
}

void parse_unistd(const char *table, const char *headers, Syscall **out_syscalls, size_t *out_count)
{
    Syscall *syscalls = NULL;
    size_t count = 0;
    size_t capacity = 0;
    size_t len = strlen(table);
    size_t pos = 0;
    const char *needle = "#define __NR_";
    size_t needle_len = strlen(needle);

    while (pos < len) {
        size_t end = pos;
        while (end < len && table[end] != '\n') end++;

        size_t i = pos;
        bool matched = false;
        size_t name_start = 0, name_len = 0, num_start = 0, num_len = 0;

        while (i < end) {
            if (i + needle_len <= end && memcmp(table + i, needle, needle_len) == 0) {
                size_t j = i + needle_len;
                size_t word_start = j;
                while (j < end && is_word_char((unsigned char)table[j])) j++;
                if (j > word_start) {
                    size_t word_end = j;
                    size_t space_start = j;
                    while (j < end && is_regex_space((unsigned char)table[j])) j++;
                    if (j > space_start) {
                        size_t digit_start = j;
                        while (j < end && table[j] >= '0' && table[j] <= '9') j++;
                        if (j > digit_start) {
                            name_start = word_start;
                            name_len = word_end - word_start;
                            num_start = digit_start;
                            num_len = j - digit_start;
                            matched = true;
                            break;
                        }
                    }
                }
            }
            i++;
        }

        if (matched) {
            char *name = xstrndup(table + name_start, name_len);
            char *num = xstrndup(table + num_start, num_len);
            char *entry = malloc(strlen("sys_") + name_len + 1);
            if (entry == NULL) {
                fprintf(stderr, "ERROR: out of memory\n");
                exit(1);
            }
            memcpy(entry, "sys_", 4);
            memcpy(entry + 4, name, name_len);
            entry[4 + name_len] = '\0';

            Syscall sc = parse_entry(num, name, entry, headers);
            append_syscall(&syscalls, &count, &capacity, sc);

            free(name);
            free(num);
            free(entry);
        }

        pos = end + 1;
    }

    *out_syscalls = syscalls;
    *out_count = count;
}

int main(int argc, char *argv[])
{
    const char *dirpath = argc > 1 ? argv[1] : DEFAULT_DIR;

    static const Page pages[] = {
        {
            .arch = "x86_64",
            .title = "Searchable Linux Syscall Table for x86_64",
            .page_url = "https://thatsillyman.win/linux/syscall-table/",
            .table_url = KERNEL_BASE "/arch/x86/entry/syscalls/syscall_64.tbl",
            .table_name = "syscall_64.tbl",
            .registers = {"rdi", "rsi", "rdx", "r10", "r8", "r9"},
            .return_reg = "%rax",
            .syscall_reg = "%rax",
            .out_file = "x86_64/index.html",
        },
        {
            .arch = "ARM64",
            .title = "Searchable Linux Syscall Table for ARM64",
            .page_url = "https://thatsillyman.win/linux/syscall-table/arm64",
            .table_url = KERNEL_BASE "/include/uapi/asm-generic/unistd.h",
            .table_name = "unistd.h",
            .registers = {"x0", "x1", "x2", "x3", "x4", "x5"},
            .return_reg = "%x0",
            .syscall_reg = "%x8",
            .out_file = "arm64/index.html",
        },
        {
            .arch = "RISC-V",
            .title = "Searchable Linux Syscall Table for RISC-V",
            .page_url = "https://thatsillyman.win/linux/syscall-table/riscv",
            .table_url = KERNEL_BASE "/include/uapi/asm-generic/unistd.h",
            .table_name = "unistd.h",
            .registers = {"a0", "a1", "a2", "a3", "a4", "a5"},
            .return_reg = "%x1",
            .syscall_reg = "%a7",
            .out_file = "riscv/index.html",
        },
    };

    String_Builder headers_sb = {0};
    if (!fetch_url(KERNEL_BASE "/include/linux/syscalls.h", &headers_sb)) return 1;
    char *headers = sb_to_cstr(&headers_sb);

    for (size_t p = 0; p < sizeof(pages) / sizeof(pages[0]); ++p) {
        const Page *page = &pages[p];

        String_Builder table_sb = {0};
        if (!fetch_url(page->table_url, &table_sb)) return 1;
        char *table = sb_to_cstr(&table_sb);

        Syscall *syscalls = NULL;
        size_t syscalls_count = 0;
        if (has_suffix(page->table_url, ".tbl")) {
            parse_tbl(table, headers, &syscalls, &syscalls_count);
        } else {
            parse_unistd(table, headers, &syscalls, &syscalls_count);
        }

        String_Builder out = {0};
        render_page(&out, page, syscalls, syscalls_count);

        const char *output_path = temp_sprintf("%s/%s", dirpath, page->out_file);
        if (!nob_write_entire_file(output_path, out.items, out.count)) return 1;

        printf("Generated %s with %zu syscalls\n", output_path, syscalls_count);
    }

    return 0;
}
