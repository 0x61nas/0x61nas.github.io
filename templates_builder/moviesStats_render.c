#define _GNU_SOURCE
#include "moviesStats.h"
#include <unistd.h>

static void render_esc(Buffer *out, const char *s)
{
    if (s == NULL) return;
    for (const char *p = s; *p; ++p) {
        switch (*p) {
            case '&': buf_cstr(out, "&amp;"); break;
            case '<': buf_cstr(out, "&lt;"); break;
            case '>': buf_cstr(out, "&gt;"); break;
            case '"': buf_cstr(out, "&#34;"); break;
            case '\'': buf_cstr(out, "&#39;"); break;
            case '+': buf_cstr(out, "&#43;"); break;
            default: buf_char(out, *p); break;
        }
    }
}

static void render_num(Buffer *out, long long n)
{
    char *s = format_comma(n);
    buf_cstr(out, s);
    free(s);
}

static void render_long(Buffer *out, long long n)
{
    char *s = format_long(n);
    buf_cstr(out, s);
    free(s);
}

static void render_tmp(Buffer *out, char *s)
{
    if (s != NULL) buf_cstr(out, s);
    free(s);
}

static void render_page(Buffer *out, PageData *p)
{
#define OUT(data, size) buf_append((out), (data), (size))
#define PCT buf_char((out), '%')
#include "moviesStats_page.h"
#undef PCT
#undef OUT
}

static void render_year_review_page(Buffer *out, MoviesStatsYearReview *r, const char *back_url)
{
#define OUT(data, size) buf_append((out), (data), (size))
#define PCT buf_char((out), '%')
#include "moviesStats_review_page.h"
#undef PCT
#undef OUT
}

static bool write_buffer_atomic(const char *path, Buffer *out, const char *tmp_prefix, char **err)
{
    char *dir = path_dir(path);
    if (strcmp(dir, ".") != 0 && strcmp(dir, "/") != 0) {
        char *copy = xstrdup(dir);
        size_t n = strlen(copy);
        for (size_t i = 1; i <= n; ++i) {
            if (copy[i] == '/' || copy[i] == '\0') {
                char saved = copy[i];
                copy[i] = '\0';
                if (copy[0] != '\0' && mkdir(copy, 0755) != 0 && errno != EEXIST) {
                    if (err) *err = xfmt("mkdir %s: %s", copy, strerror(errno));
                    free(copy);
                    free(dir);
                    return false;
                }
                copy[i] = saved;
            }
        }
        free(copy);
    }

    char *tmp = xfmt("%s/.%s-XXXXXX", dir, tmp_prefix);
    int fd = mkstemp(tmp);
    if (fd < 0) {
        if (err) *err = xfmt("open %s: %s", tmp, strerror(errno));
        free(tmp);
        free(dir);
        return false;
    }
    size_t written = 0;
    const char *data = out->data ? out->data : "";
    while (written < out->len) {
        ssize_t n = write(fd, data + written, out->len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (err) *err = xfmt("write %s: %s", tmp, strerror(errno));
            close(fd);
            unlink(tmp);
            free(tmp);
            free(dir);
            return false;
        }
        written += (size_t)n;
    }
    if (fchmod(fd, 0644) != 0) {
        if (err) *err = xfmt("chmod %s: %s", tmp, strerror(errno));
        close(fd);
        unlink(tmp);
        free(tmp);
        free(dir);
        return false;
    }
    if (close(fd) != 0) {
        if (err) *err = xfmt("close %s: %s", tmp, strerror(errno));
        unlink(tmp);
        free(tmp);
        free(dir);
        return false;
    }
    if (rename(tmp, path) != 0) {
        if (err) *err = xfmt("rename %s %s: %s", tmp, path, strerror(errno));
        unlink(tmp);
        free(tmp);
        free(dir);
        return false;
    }
    free(tmp);
    free(dir);
    return true;
}

bool write_page(const char *path, PageData *page, char **err)
{
    Buffer out = {0};
    render_page(&out, page);
    bool ok = write_buffer_atomic(path, &out, "moviesStats", err);
    free(out.data);
    return ok;
}

bool write_year_review_page(const char *path, MoviesStatsYearReview *review, const char *back_url, char **err)
{
    Buffer out = {0};
    render_year_review_page(&out, review, back_url);
    bool ok = write_buffer_atomic(path, &out, "moviesStats-review", err);
    free(out.data);
    return ok;
}
