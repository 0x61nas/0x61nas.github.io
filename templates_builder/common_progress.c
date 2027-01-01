#define _GNU_SOURCE
#include "common.h"
#include <pthread.h>
#include <sys/ioctl.h>

struct Progress {
    char *Label;
    char *Detail;
    size_t Total;
    size_t Current;
    double Start;
    double LastDraw;
    double LastPct;
    bool Tty;
    bool Color;
    bool Done;
    bool ThreadStarted;
    pthread_mutex_t Lock;
    pthread_t Thread;
};

static const char *progress_safe(const char *s) { return s ? s : ""; }

static double progress_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void progress_format_time(double seconds, char *buf, size_t cap)
{
    long total = (long)(seconds > 0 ? seconds + 0.5 : 0);
    if (total >= 3600) {
        long h = total / 3600, m = (total % 3600) / 60, s = total % 60;
        snprintf(buf, cap, "%ld:%02ld:%02ld", h, m, s);
    } else {
        long m = total / 60, s = total % 60;
        snprintf(buf, cap, "%02ld:%02ld", m, s);
    }
}

static int progress_terminal_width(void)
{
    struct winsize ws;
    if (ioctl(STDERR_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0) return ws.ws_col;
    const char *cols = getenv("COLUMNS");
    if (cols && *cols) {
        int n = atoi(cols);
        if (n > 0) return n;
    }
    return 100;
}

static char *progress_truncate_utf8(const char *s, size_t max_bytes)
{
    if (!s) return xstrdup("");
    size_t n = strlen(s);
    if (n <= max_bytes) return xstrdup(s);
    if (max_bytes > 3) {
        n = max_bytes - 3;
        while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
        return xfmt("%.*s...", (int)n, s);
    }
    n = max_bytes;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return xstrndup(s, n);
}

static void progress_bar_gradient(Buffer *b, int pos, int width)
{
    double t = width > 1 ? (double)pos / (double)(width - 1) : 0.0;
    int r = (int)(56 + (244 - 56) * t);
    int g = (int)(189 + (114 - 189) * t);
    int bl = (int)(248 + (182 - 248) * t);
    buf_fmt(b, "\x1b[38;2;%d;%d;%dm\xe2\x96\x88", r, g, bl);
}

static void progress_render_locked(Progress *p, bool force)
{
    double now = progress_now();
    double elapsed = now - p->Start;
    if (elapsed < 0) elapsed = 0;
    double pct = p->Total > 0 ? (100.0 * (double)p->Current / (double)p->Total) : 100.0;
    if (pct > 100.0) pct = 100.0;
    if (!p->Tty && !force) {
        double since = now - p->LastDraw;
        if (since < 5.0 && pct - p->LastPct < 10.0) return;
    }
    p->LastDraw = now;
    p->LastPct = pct;
    double eta = 0;
    if (p->Current > 0 && p->Total > 0 && p->Current < p->Total)
        eta = elapsed * (double)(p->Total - p->Current) / (double)p->Current;
    char elapsed_s[32], eta_s[32];
    progress_format_time(elapsed, elapsed_s, sizeof(elapsed_s));
    if (p->Current == 0 && !p->Done) snprintf(eta_s, sizeof(eta_s), "--:--");
    else progress_format_time(eta, eta_s, sizeof(eta_s));
    size_t cur = p->Current < p->Total ? p->Current : p->Total;

    Buffer line = {0};
    if (!p->Tty) {
        buf_fmt(&line, "%s [", progress_safe(p->Label));
        int width = 24;
        int filled = p->Total > 0 ? (int)((double)width * (double)cur / (double)p->Total + 0.5) : width;
        if (filled > width) filled = width;
        for (int i = 0; i < width; ++i) buf_char(&line, i < filled ? '#' : '.');
        buf_fmt(&line, "] %3.0f%% %zu/%zu elapsed %s eta %s", pct, cur, p->Total, elapsed_s, eta_s);
        if (p->Detail && *p->Detail) {
            char *td = progress_truncate_utf8(p->Detail, 60);
            buf_fmt(&line, " \xc2\xb7 %s", td);
            free(td);
        }
        buf_char(&line, '\n');
    } else {
        int cols = progress_terminal_width();
        if (cols < 40) cols = 40;
        if (cols > 220) cols = 220;
        int barw = cols >= 110 ? 28 : cols >= 90 ? 24 : cols >= 70 ? 16 : 10;
        const char *spinner = "\xe2\xa0\x8b\xe2\xa0\x99\xe2\xa0\xb9\xe2\xa0\xb8\xe2\xa0\xbc\xe2\xa0\xb4\xe2\xa0\xa6\xe2\xa0\xa7\xe2\xa0\x87\xe2\xa0\x8f";
        int spin_idx = (int)((now - p->Start) * 10.0) % 10;
        if (spin_idx < 0) spin_idx = 0;
        const char spin_ch[4] = { spinner[spin_idx * 3], spinner[spin_idx * 3 + 1], spinner[spin_idx * 3 + 2], 0 };
        buf_cstr(&line, "\r\x1b[2K");
        if (p->Color) buf_cstr(&line, "\x1b[38;2;56;189;248m");
        if (p->Done) buf_cstr(&line, p->Color ? "\x1b[38;2;74;222;128m\xe2\x9c\x93" : "\xe2\x9c\x93");
        else buf_cstr(&line, spin_ch);
        if (p->Color) buf_cstr(&line, "\x1b[0m ");
        else buf_cstr(&line, " ");
        int label_len = (int)strlen(progress_safe(p->Label));
        if (label_len > 18) {
            char *tl = progress_truncate_utf8(p->Label, 16);
            buf_cstr(&line, tl);
            label_len = (int)strlen(tl);
            free(tl);
        } else buf_cstr(&line, progress_safe(p->Label));
        buf_char(&line, ' ');
        int filled = p->Total > 0 ? (int)((double)barw * (double)cur / (double)p->Total + 0.5) : barw;
        if (filled > barw) filled = barw;
        for (int i = 0; i < barw; ++i) {
            if (i < filled) {
                if (p->Color) progress_bar_gradient(&line, i, barw);
                else buf_cstr(&line, "\xe2\x96\x88");
            } else {
                if (p->Color) buf_cstr(&line, "\x1b[0m\x1b[2m\xe2\x96\x91");
                else buf_cstr(&line, "\xe2\x96\x91");
            }
        }
        if (p->Color) buf_cstr(&line, "\x1b[0m");
        char pct_s[32], count_s[64];
        snprintf(pct_s, sizeof(pct_s), "%3.0f%%", pct);
        snprintf(count_s, sizeof(count_s), "%zu/%zu", cur, p->Total);
        if (p->Color) buf_fmt(&line, " \x1b[1m%s\x1b[0m \x1b[2m%s\x1b[0m", pct_s, count_s);
        else buf_fmt(&line, " %s %s", pct_s, count_s);
        char elapsed_part[96], eta_part[96];
        snprintf(elapsed_part, sizeof(elapsed_part), " \xc2\xb7 %s", elapsed_s);
        snprintf(eta_part, sizeof(eta_part), " \xc2\xb7 ETA %s", eta_s);
        if (p->Color) buf_fmt(&line, "\x1b[2m%s%s\x1b[0m", elapsed_part, eta_part);
        else buf_fmt(&line, "%s%s", elapsed_part, eta_part);
        int vis = 2 + label_len + 1 + barw + 1 + 4 + 1 + (int)strlen(count_s) + 3 + (int)strlen(elapsed_s) + 3 + 4 + (int)strlen(eta_s);
        int rem = cols - vis - 2;
        if (p->Detail && *p->Detail && rem > 6) {
            char *td = progress_truncate_utf8(p->Detail, (size_t)(rem - 3));
            if (td && *td) {
                if (p->Color) buf_fmt(&line, " \x1b[2m\xc2\xb7 %s\x1b[0m", td);
                else buf_fmt(&line, " \xc2\xb7 %s", td);
            }
            free(td);
        }
    }
    fwrite(line.data ? line.data : "", 1, line.len, stderr);
    fflush(stderr);
    free(line.data);
}

static void *progress_thread_main(void *arg)
{
    Progress *p = arg;
    struct timespec ts = { .tv_sec = 0, .tv_nsec = 100 * 1000 * 1000 };
    for (;;) {
        nanosleep(&ts, NULL);
        pthread_mutex_lock(&p->Lock);
        if (p->Done) { pthread_mutex_unlock(&p->Lock); break; }
        progress_render_locked(p, false);
        pthread_mutex_unlock(&p->Lock);
    }
    return NULL;
}

Progress *progress_start(const char *label, size_t total, bool quiet)
{
    if (quiet || total == 0) return NULL;
    Progress *p = xcalloc(1, sizeof(*p));
    p->Label = xstrdup(label && *label ? label : "progress");
    p->Total = total;
    p->Start = progress_now();
    p->LastDraw = -1000.0;
    p->LastPct = -1000.0;
    const char *term = getenv("TERM");
    p->Tty = isatty(STDERR_FILENO) && !(term && strcmp(term, "dumb") == 0);
    const char *no_color = getenv("NO_COLOR");
    p->Color = p->Tty && !(no_color && *no_color);
    pthread_mutex_init(&p->Lock, NULL);
    pthread_mutex_lock(&p->Lock);
    progress_render_locked(p, true);
    pthread_mutex_unlock(&p->Lock);
    if (pthread_create(&p->Thread, NULL, progress_thread_main, p) == 0) p->ThreadStarted = true;
    return p;
}

void progress_set(Progress *p, size_t current, const char *detail)
{
    if (!p) return;
    pthread_mutex_lock(&p->Lock);
    p->Current = current;
    if (detail && *detail) {
        free(p->Detail);
        p->Detail = xstrdup(detail);
    }
    pthread_mutex_unlock(&p->Lock);
}

void progress_advance(Progress *p, const char *detail)
{
    if (!p) return;
    pthread_mutex_lock(&p->Lock);
    if (p->Current < p->Total) p->Current++;
    if (detail && *detail) {
        free(p->Detail);
        p->Detail = xstrdup(detail);
    }
    pthread_mutex_unlock(&p->Lock);
}

void progress_finish(Progress *p, const char *detail)
{
    if (!p) return;
    pthread_mutex_lock(&p->Lock);
    p->Current = p->Total;
    if (detail && *detail) {
        free(p->Detail);
        p->Detail = xstrdup(detail);
    }
    p->Done = true;
    progress_render_locked(p, true);
    fputc('\n', stderr);
    fflush(stderr);
    pthread_mutex_unlock(&p->Lock);
    if (p->ThreadStarted) pthread_join(p->Thread, NULL);
    pthread_mutex_destroy(&p->Lock);
    free(p->Label);
    free(p->Detail);
    free(p);
}
