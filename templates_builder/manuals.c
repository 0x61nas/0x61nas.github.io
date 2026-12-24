#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <errno.h>

#define NOB_IMPLEMENTATION
#define NOB_STRIP_PREFIX
#include "nob.h"

typedef struct {
    char *name;
    long long mtime_ms;
    char date[16];
    char time[32];
} Entry;

// Taken from https://stackoverflow.com/a/7382028
void sb_append_html_escaped_buf(String_Builder *sb, const char *buf, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        switch (buf[i]) {
            case '&':  sb_append_cstr(sb, "&amp;");  break;
            case '<':  sb_append_cstr(sb, "&lt;");   break;
            case '>':  sb_append_cstr(sb, "&gt;");   break;
            case '"':  sb_append_cstr(sb, "&quot;"); break;
            case '\'': sb_append_cstr(sb, "&#39;");  break;
            default:   da_append(sb, buf[i]);
        }
    }
}

#ifndef PAGE_HEADER
#define PAGE_HEADER "manuals_page.h"
#endif

#ifndef DEFAULT_DIR
#define DEFAULT_DIR "manuals"
#endif

void render_page(String_Builder *sb, const Entry *entries, size_t entries_count)
{
#define OUT(buf, size) sb_append_buf(sb, buf, size);
#define ESCAPED(cstr) sb_append_html_escaped_buf(sb, cstr, strlen(cstr));
#define DATE_MS(x) sb_append_cstr(sb, temp_sprintf("%lld", (long long)(x)));
#include PAGE_HEADER
#undef DATE_MS
#undef ESCAPED
#undef OUT
}

bool is_skipped_name(const char *name)
{
    size_t len = strlen(name);
    if (len == 0) return true;
    if (name[0] == '.') return true;
    if (name[len - 1] == '~') return true;
    if (strcmp(name, "index.html") == 0) return true;
    if (strcmp(name, "style.css") == 0) return true;
    if (len >= 3 && strcmp(name + len - 3, ".tt") == 0) return true;
    if (len >= 4 && strcmp(name + len - 4, ".bak") == 0) return true;
    if (len >= 4 && strcmp(name + len - 4, ".asc") == 0) return true;
    return false;
}

void fill_time_fields(Entry *entry, time_t mtime)
{
    struct tm tm;
    localtime_r(&mtime, &tm);

    snprintf(entry->date, sizeof(entry->date), "%d/%d/%02d",
             tm.tm_mon + 1, tm.tm_mday, tm.tm_year % 100);

    char tz[8] = "UTC";
    strftime(tz, sizeof(tz), "%z", &tm);
    char tz_text[16];
    if (strlen(tz) == 5) {
        char sign = tz[0] == '-' ? '-' : '+';
        int hours = (tz[1] - '0') * 10 + (tz[2] - '0');
        int minutes = (tz[3] - '0') * 10 + (tz[4] - '0');
        if (minutes != 0) {
            snprintf(tz_text, sizeof(tz_text), "GMT%c%d:%02d", sign, hours, minutes);
        } else {
            snprintf(tz_text, sizeof(tz_text), "GMT%c%d", sign, hours);
        }
    } else {
        snprintf(tz_text, sizeof(tz_text), "GMT");
    }

    int hour12 = tm.tm_hour % 12;
    if (hour12 == 0) hour12 = 12;
    const char *ampm = tm.tm_hour < 12 ? "AM" : "PM";

    snprintf(entry->time, sizeof(entry->time), "%d:%02d:%02d %s %s",
             hour12, tm.tm_min, tm.tm_sec, ampm, tz_text);
}

long long mtime_to_ms(const struct stat *st)
{
#ifdef __APPLE__
    return (long long)st->st_mtimespec.tv_sec * 1000LL + st->st_mtimespec.tv_nsec / 1000000LL;
#else
    return (long long)st->st_mtim.tv_sec * 1000LL + st->st_mtim.tv_nsec / 1000000LL;
#endif
}

int compare_entries(const void *a, const void *b)
{
    const Entry *ea = a;
    const Entry *eb = b;
    return strcmp(ea->name, eb->name);
}

bool collect_entries(const char *dirpath, Entry **out_entries, size_t *out_count)
{
    DIR *dir = opendir(dirpath);
    if (dir == NULL) {
        fprintf(stderr, "ERROR: could not open directory %s: %s\n", dirpath, strerror(errno));
        return false;
    }

    Entry *entries = NULL;
    size_t count = 0;
    size_t capacity = 0;

    struct dirent *d;
    while ((d = readdir(dir)) != NULL) {
        if (strcmp(d->d_name, ".") == 0 || strcmp(d->d_name, "..") == 0) continue;
        if (is_skipped_name(d->d_name)) continue;

        const char *fullpath = temp_sprintf("%s/%s", dirpath, d->d_name);
        struct stat st;
        if (stat(fullpath, &st) != 0) {
            fprintf(stderr, "WARN: could not stat %s: %s\n", fullpath, strerror(errno));
            continue;
        }
#ifdef LIST_DIRS
        if (!S_ISDIR(st.st_mode)) continue;
#else
        if (!S_ISREG(st.st_mode)) continue;
#endif

        Entry entry = {0};
        entry.name = strdup(d->d_name);
        if (entry.name == NULL) {
            fprintf(stderr, "ERROR: out of memory\n");
            closedir(dir);
            return false;
        }
        entry.mtime_ms = mtime_to_ms(&st);
        fill_time_fields(&entry, st.st_mtime);
        if (count == capacity) {
            capacity = capacity == 0 ? 8 : capacity * 2;
            Entry *grown = realloc(entries, capacity * sizeof(*entries));
            if (grown == NULL) {
                fprintf(stderr, "ERROR: out of memory\n");
                closedir(dir);
                return false;
            }
            entries = grown;
        }
        entries[count++] = entry;
    }
    closedir(dir);

    qsort(entries, count, sizeof(*entries), compare_entries);

    *out_entries = entries;
    *out_count = count;
    return true;
}

int main(int argc, char *argv[])
{
    const char *dirpath = argc > 1 ? argv[1] : DEFAULT_DIR;

    Entry *entries = NULL;
    size_t entries_count = 0;
    if (!collect_entries(dirpath, &entries, &entries_count)) return 1;

    String_Builder sb = {0};
    render_page(&sb, entries, entries_count);

    const char *output_path = temp_sprintf("%s/index.html", dirpath);
    if (!nob_write_entire_file(output_path, sb.items, sb.count)) return 1;

    printf("Generated %s with %zu entries\n", output_path, entries_count);
    return 0;
}
