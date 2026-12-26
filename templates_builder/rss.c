#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>

#define NOB_IMPLEMENTATION
#define NOB_STRIP_PREFIX
#include "nob.h"

typedef struct FeedItem {
    char *title;
    char *link;
    char *pub_date;
    long long sort_key;
} FeedItem;

static void sb_append_xml_escaped_buf(String_Builder *sb, const char *buf, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        switch (buf[i]) {
            case '&':  sb_append_cstr(sb, "&amp;");  break;
            case '<':  sb_append_cstr(sb, "&lt;");   break;
            case '>':  sb_append_cstr(sb, "&gt;");   break;
            case '"':  sb_append_cstr(sb, "&quot;"); break;
            case '\'': sb_append_cstr(sb, "&apos;"); break;
            default:   da_append(sb, buf[i]);
        }
    }
}

static char *read_file(const char *path)
{
    String_Builder sb = {0};
    if (!nob_read_entire_file(path, &sb)) return NULL;
    da_append(&sb, '\0');
    return sb.items;
}

static char *extract_between(const char *start, const char *open, const char *close)
{
    const char *a = strstr(start, open);
    if (a == NULL) return NULL;
    a += strlen(open);
    const char *b = strstr(a, close);
    if (b == NULL) return NULL;
    size_t len = (size_t)(b - a);
    while (len > 0 && (a[0] == ' ' || a[0] == '\n' || a[0] == '\r' || a[0] == '\t')) {
        a++;
        len--;
    }
    while (len > 0 && (a[len - 1] == ' ' || a[len - 1] == '\n' || a[len - 1] == '\r' || a[len - 1] == '\t')) {
        len--;
    }
    char *out = malloc(len + 1);
    if (out == NULL) return NULL;
    memcpy(out, a, len);
    out[len] = '\0';
    return out;
}

static int month_index(const char *name, size_t len)
{
    static const char *months[] = {
        "January", "February", "March", "April", "May", "June",
        "July", "August", "September", "October", "November", "December"
    };
    for (int i = 0; i < 12; ++i) {
        if (strlen(months[i]) == len && strncmp(months[i], name, len) == 0) return i;
    }
    return -1;
}

// Days since 1970-01-01 for a civil date.
static long long days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

static bool parse_posted_on(const char *html, char **out_date, long long *out_key)
{
    const char *p = strstr(html, "Posted on:");
    if (p == NULL) return false;
    p += strlen("Posted on:");
    while (*p == ' ' || *p == '\t') p++;

    char month_name[32];
    int day = 0;
    int year = 0;
    int consumed = 0;
    if (sscanf(p, "%31[A-Za-z] %d, %d%n", month_name, &day, &year, &consumed) < 3) return false;
    int month = month_index(month_name, strlen(month_name));
    if (month < 0 || day < 1 || day > 31 || year < 1970) return false;

    static const char *months_abbr[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    static const char *weekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    long long days = days_from_civil(year, month + 1, day);
    int weekday = (int)((days + 4) % 7);
    if (weekday < 0) weekday += 7;

    char *pub_date = malloc(64);
    if (pub_date == NULL) return false;
    snprintf(pub_date, 64, "%s, %02d %s %04d 00:00:00 +0000",
             weekdays[weekday], day, months_abbr[month], year);
    *out_date = pub_date;
    *out_key = days;
    return true;
}

static int compare_items(const void *a, const void *b)
{
    const FeedItem *ia = a;
    const FeedItem *ib = b;
    if (ia->sort_key != ib->sort_key) return (ia->sort_key > ib->sort_key) ? -1 : 1;
    return strcmp(ia->title, ib->title);
}

static void free_items(FeedItem *items, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        free(items[i].title);
        free(items[i].link);
        free(items[i].pub_date);
    }
    free(items);
}

static void render_page(String_Builder *sb, const FeedItem *items, size_t items_count);

#define OUT(buf, size) sb_append_buf(sb, buf, size);
#define ESCAPED(cstr) sb_append_xml_escaped_buf(sb, cstr, strlen(cstr));

static void render_page(String_Builder *sb, const FeedItem *items, size_t items_count)
{
#include "rss_page.h"
}

#undef ESCAPED
#undef OUT

int main(int argc, char *argv[])
{
    const char *root = argc > 1 ? argv[1] : ".";
    const char *articles_dir = temp_sprintf("%s/articles", root);

    DIR *dir = opendir(articles_dir);
    if (dir == NULL) {
        fprintf(stderr, "ERROR: could not open %s: %s\n", articles_dir, strerror(errno));
        return 1;
    }

    FeedItem *items = NULL;
    size_t count = 0;
    size_t capacity = 0;

    struct dirent *d;
    while ((d = readdir(dir)) != NULL) {
        if (d->d_name[0] == '.') continue;

        char index_path[4096];
        snprintf(index_path, sizeof(index_path), "%s/%s/index.html", articles_dir, d->d_name);
        struct stat st;
        if (stat(index_path, &st) != 0 || !S_ISREG(st.st_mode)) continue;

        char *html = read_file(index_path);
        if (html == NULL) continue;
        char *title = extract_between(html, "<title>", "</title>");
        char *pub_date = NULL;
        long long sort_key = 0;
        bool ok = parse_posted_on(html, &pub_date, &sort_key);
        free(html);
        if (title == NULL || !ok) {
            free(title);
            free(pub_date);
            continue;
        }

        char *link = malloc(256);
        if (link == NULL) {
            free(title);
            free(pub_date);
            closedir(dir);
            free_items(items, count);
            return 1;
        }
        snprintf(link, 256, "https://thatsillyman.win/articles/%s/", d->d_name);

        if (count == capacity) {
            capacity = capacity == 0 ? 8 : capacity * 2;
            FeedItem *grown = realloc(items, capacity * sizeof(*items));
            if (grown == NULL) {
                fprintf(stderr, "ERROR: out of memory\n");
                free(title);
                free(link);
                free(pub_date);
                closedir(dir);
                free_items(items, count);
                return 1;
            }
            items = grown;
        }
        items[count++] = (FeedItem){ title, link, pub_date, sort_key };
    }
    closedir(dir);

    qsort(items, count, sizeof(*items), compare_items);

    String_Builder sb = {0};
    render_page(&sb, items, count);

    const char *output_path = temp_sprintf("%s/feed.xml", root);
    if (!nob_write_entire_file(output_path, sb.items, sb.count)) {
        free_items(items, count);
        return 1;
    }

    printf("Generated %s with %zu items\n", output_path, count);
    free_items(items, count);
    return 0;
}
