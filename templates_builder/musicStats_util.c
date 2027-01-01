#define _GNU_SOURCE
#include "musicStats.h"
#include <dirent.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/time.h>

char *t_safe(const char *s) { return (char *)(s ? s : ""); }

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
        buf_fmt(&line, "%s [", t_safe(p->Label));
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
        int label_len = (int)strlen(t_safe(p->Label));
        if (label_len > 18) {
            char *tl = progress_truncate_utf8(p->Label, 16);
            buf_cstr(&line, tl);
            label_len = (int)strlen(tl);
            free(tl);
        } else buf_cstr(&line, t_safe(p->Label));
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


typedef struct MusicStatsParallelState {
    MusicStatsParallelFn fn;
    void *ctx;
    size_t count;
    size_t next;
    pthread_mutex_t mu;
} MusicStatsParallelState;

static void *musicStats_parallel_worker(void *arg)
{
    MusicStatsParallelState *st = arg;
    for (;;) {
        pthread_mutex_lock(&st->mu);
        size_t i = st->next < st->count ? st->next++ : st->count;
        pthread_mutex_unlock(&st->mu);
        if (i >= st->count) break;
        st->fn(st->ctx, i);
    }
    return NULL;
}

void musicStats_parallel_for(size_t count, int workers, MusicStatsParallelFn fn, void *ctx)
{
    if (count == 0 || !fn) return;
    if (workers < 1) workers = 1;
    if ((size_t)workers > count) workers = (int)count;
    if (workers == 1) {
        for (size_t i = 0; i < count; ++i) fn(ctx, i);
        return;
    }
    MusicStatsParallelState st = { .fn = fn, .ctx = ctx, .count = count, .next = 0 };
    pthread_mutex_init(&st.mu, NULL);
    pthread_t *threads = xcalloc((size_t)workers - 1, sizeof(pthread_t));
    int created = 0;
    for (int i = 0; i < workers - 1; ++i) {
        if (pthread_create(&threads[created], NULL, musicStats_parallel_worker, &st) != 0) break;
        created++;
    }
    musicStats_parallel_worker(&st);
    for (int i = 0; i < created; ++i) pthread_join(threads[i], NULL);
    free(threads);
    pthread_mutex_destroy(&st.mu);
}

char *t_lower(const char *s)
{
    if (!s) return xstrdup("");
    Buffer b = {0};
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        unsigned char c = *p;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c - 'A' + 'a');
        buf_char(&b, (char)c);
    }
    return b.data ? b.data : xstrdup("");
}

bool t_equal_fold(const char *a, const char *b)
{
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return *a == *b;
}

char *t_path_base(const char *p)
{
    if (!p) return xstrdup("");
    const char *slash = strrchr(p, '/');
    return xstrdup(slash ? slash + 1 : p);
}

char *t_path_join(const char *a, const char *b) { return path_join(a, b); }

char *t_rel_url(const char *from_dir, const char *target)
{
    char *rel = path_rel(from_dir, target);
    if (!rel || !rel[0]) {
        free(rel);
        return xstrdup(target ? target : "");
    }
    return rel;
}

bool t_file_exists(const char *path)
{
    struct stat st;
    return path && stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
}

bool t_mkdir_all(const char *path)
{
    if (!path || !*path) return true;
    char *copy = xstrdup(path);
    size_t n = strlen(copy);
    for (size_t i = 1; i <= n; ++i) {
        if (copy[i] == '/' || copy[i] == '\0') {
            char saved = copy[i];
            copy[i] = '\0';
            if (copy[0] && mkdir(copy, 0755) != 0 && errno != EEXIST) {
                struct stat st;
                if (stat(copy, &st) != 0 || !S_ISDIR(st.st_mode)) {
                    free(copy);
                    return false;
                }
            }
            copy[i] = saved;
        }
    }
    free(copy);
    return true;
}

char *t_read_file(const char *path, size_t *len_out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buffer b = {0};
    char chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) buf_append(&b, chunk, n);
    fclose(f);
    if (len_out) *len_out = b.len;
    return b.data ? b.data : xstrdup("");
}

bool t_write_atomic(const char *path, const void *data, size_t len, char **err)
{
    char *dir = path_dir(path);
    if (strcmp(dir, ".") != 0 && strcmp(dir, "/") != 0) {
        if (!t_mkdir_all(dir)) {
            if (err) *err = xfmt("mkdir %s: %s", dir, strerror(errno));
            free(dir);
            return false;
        }
    }
    char *tmp = xfmt("%s/.musicStats-XXXXXX", dir);
    int fd = mkstemp(tmp);
    if (fd < 0) {
        if (err) *err = xfmt("open %s: %s", tmp, strerror(errno));
        free(tmp); free(dir);
        return false;
    }
    size_t written = 0;
    const char *p = data;
    while (written < len) {
        ssize_t n = write(fd, p + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (err) *err = xfmt("write %s: %s", tmp, strerror(errno));
            close(fd); unlink(tmp); free(tmp); free(dir);
            return false;
        }
        written += (size_t)n;
    }
    fchmod(fd, 0644);
    if (close(fd) != 0) {
        if (err) *err = xfmt("close %s: %s", tmp, strerror(errno));
        unlink(tmp); free(tmp); free(dir);
        return false;
    }
    if (rename(tmp, path) != 0) {
        if (err) *err = xfmt("rename %s %s: %s", tmp, path, strerror(errno));
        unlink(tmp); free(tmp); free(dir);
        return false;
    }
    free(tmp); free(dir);
    return true;
}

Time t_now_time(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    Time t = { .sec = ts.tv_sec, .nsec = (int32_t)ts.tv_nsec, .valid = true };
    return t;
}

Time t_time_from_unix(int64_t sec)
{
    Time t = { .sec = sec, .nsec = 0, .valid = true };
    return t;
}

Time t_date_local_hms(int y, int m, int d, int hh, int mm, int ss)
{
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    tm.tm_hour = hh;
    tm.tm_min = mm;
    tm.tm_sec = ss;
    tm.tm_isdst = -1;
    time_t sec = mktime(&tm);
    Time t = { .sec = (int64_t)sec, .nsec = 0, .valid = true };
    return t;
}

Time t_date_local(int y, int m, int d) { return t_date_local_hms(y, m, d, 0, 0, 0); }

Time t_civil_utc(int y, int m, int d)
{
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    time_t sec = timegm(&tm);
    Time t = { .sec = (int64_t)sec, .nsec = 0, .valid = true };
    return t;
}

Time t_add_days(Time t, int days)
{
    if (!t.valid) return t;
    struct tm tm;
    time_t sec = (time_t)t.sec;
    localtime_r(&sec, &tm);
    tm.tm_mday += days;
    tm.tm_isdst = -1;
    time_t out = mktime(&tm);
    Time r = t;
    r.sec = (int64_t)out;
    return r;
}

Time t_add_months(Time t, int months)
{
    if (!t.valid) return t;
    struct tm tm;
    time_t sec = (time_t)t.sec;
    localtime_r(&sec, &tm);
    tm.tm_mon += months;
    tm.tm_isdst = -1;
    time_t out = mktime(&tm);
    Time r = t;
    r.sec = (int64_t)out;
    return r;
}

Time t_add_seconds(Time t, double secs)
{
    if (!t.valid) return t;
    double total = (double)t.sec + (double)t.nsec / 1e9 + secs;
    double fl = floor(total);
    Time r;
    r.sec = (int64_t)fl;
    r.nsec = (int32_t)llround((total - fl) * 1e9);
    if (r.nsec >= 1000000000) { r.sec += 1; r.nsec -= 1000000000; }
    if (r.nsec < 0) { r.sec -= 1; r.nsec += 1000000000; }
    r.valid = true;
    return r;
}

Time t_add_ns(Time t, int64_t ns)
{
    if (!t.valid) return t;
    int64_t total = (int64_t)t.nsec + ns;
    int64_t add_sec = total / 1000000000;
    int64_t rem = total % 1000000000;
    if (rem < 0) { rem += 1000000000; add_sec -= 1; }
    t.sec += add_sec;
    t.nsec = (int32_t)rem;
    return t;
}

int t_local_year(Time t) { struct tm tm; time_t s = (time_t)t.sec; localtime_r(&s, &tm); return tm.tm_year + 1900; }
int t_local_month(Time t) { struct tm tm; time_t s = (time_t)t.sec; localtime_r(&s, &tm); return tm.tm_mon + 1; }
int t_local_day(Time t) { struct tm tm; time_t s = (time_t)t.sec; localtime_r(&s, &tm); return tm.tm_mday; }
int t_local_hour(Time t) { struct tm tm; time_t s = (time_t)t.sec; localtime_r(&s, &tm); return tm.tm_hour; }
int t_local_min(Time t) { struct tm tm; time_t s = (time_t)t.sec; localtime_r(&s, &tm); return tm.tm_min; }
int t_local_sec(Time t) { struct tm tm; time_t s = (time_t)t.sec; localtime_r(&s, &tm); return tm.tm_sec; }
int t_local_wday(Time t) { struct tm tm; time_t s = (time_t)t.sec; localtime_r(&s, &tm); return tm.tm_wday; }
int t_yday(Time t) { struct tm tm; time_t s = (time_t)t.sec; localtime_r(&s, &tm); return tm.tm_yday + 1; }
bool t_time_zero(Time t) { return !t.valid; }

double t_since_seconds(Time t)
{
    if (!t.valid) return 0;
    Time now = t_now_time();
    double d = (double)(now.sec - t.sec) + (double)(now.nsec - t.nsec) / 1e9;
    return d;
}

int t_compare_time(Time a, Time b)
{
    if (a.valid != b.valid) return a.valid ? 1 : -1;
    if (a.sec != b.sec) return a.sec < b.sec ? -1 : 1;
    if (a.nsec != b.nsec) return a.nsec < b.nsec ? -1 : 1;
    return 0;
}

static const char *T_MON_SHORT[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
static const char *T_WDAY_SHORT[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
static const char *T_WDAY_LONG[] = {"Sunday","Monday","Tuesday","Wednesday","Thursday","Friday","Saturday"};

char *t_format_offset(int offset)
{
    char sign = '+';
    if (offset < 0) { sign = '-'; offset = -offset; }
    return xfmt("%c%02d:%02d", sign, offset / 3600, (offset % 3600) / 60);
}

char *t_go_date(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%s %d, %d", T_MON_SHORT[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900);
}

char *t_go_day(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%s, %s %d", T_WDAY_SHORT[tm.tm_wday], T_MON_SHORT[tm.tm_mon], tm.tm_mday);
}

char *t_go_datetime(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%s %d, %d · %02d:%02d", T_MON_SHORT[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900, tm.tm_hour, tm.tm_min);
}

char *t_go_month(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%s %d", T_MON_SHORT[tm.tm_mon], tm.tm_year + 1900);
}

char *t_go_month_year(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%s %d", T_MON_SHORT[tm.tm_mon], tm.tm_year + 1900);
}

char *t_go_timeofday(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%02d:%02d", tm.tm_hour, tm.tm_min);
}

char *t_go_shorttime(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%s %d, %02d:%02d", T_MON_SHORT[tm.tm_mon], tm.tm_mday, tm.tm_hour, tm.tm_min);
}

char *t_go_weekday(Time t)
{
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xstrdup(T_WDAY_LONG[tm.tm_wday]);
}

char *t_go_monthday(Time t)
{
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%s %d", T_MON_SHORT[tm.tm_mon], tm.tm_mday);
}

char *t_go_heatday(Time t)
{
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%s, %s %d, %d", T_WDAY_SHORT[tm.tm_wday], T_MON_SHORT[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900);
}

char *t_go_iso(Time t)
{
    if (!t.valid) return xstrdup("0001-01-01T00:00:00Z");
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    int offset = tz_offset_at(t);
    Buffer b = {0};
    buf_fmt(&b, "%04d-%02d-%02dT%02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    if (t.nsec != 0) {
        char frac[16]; snprintf(frac, sizeof(frac), "%09d", t.nsec);
        int n = 9; while (n > 0 && frac[n - 1] == '0') n--;
        buf_char(&b, '.'); buf_append(&b, frac, (size_t)n);
    }
    if (offset == 0) buf_char(&b, 'Z');
    else { char *z = t_format_offset(offset); buf_cstr(&b, z); free(z); }
    return b.data ? b.data : xstrdup("");
}

char *t_date_key(Time t)
{
    if (!t.valid) return xstrdup("");
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

char *t_month_key(Time t)
{
    if (!t.valid) return xstrdup("");
    time_t s = (time_t)t.sec; struct tm tm; localtime_r(&s, &tm);
    return xfmt("%04d-%02d", tm.tm_year + 1900, tm.tm_mon + 1);
}

char *t_num(long long n) { return format_comma(n); }

char *t_float(double v, int digits)
{
    if (isnan(v) || isinf(v)) return xstrdup("0");
    return xfmt("%.*f", digits, v);
}

char *t_pct(double v)
{
    char *f = t_float(v, 1);
    char *out = xfmt("%s%%", f);
    free(f);
    return out;
}

char *t_dur(double seconds)
{
    if (seconds <= 0) return xstrdup("0m");
    long long total = (long long)llround(seconds);
    long long h = total / 3600;
    long long m = (total % 3600) / 60;
    long long s = total % 60;
    if (h > 0) {
        if (m > 0) return xfmt("%lldh %lldm", h, m);
        return xfmt("%lldh", h);
    }
    if (m > 0) {
        if (s > 0 && m < 10) return xfmt("%lldm %llds", m, s);
        return xfmt("%lldm", m);
    }
    return xfmt("%llds", s);
}

char *t_trackdur(double seconds)
{
    if (seconds <= 0) return xstrdup("0:00");
    long long total = (long long)llround(seconds);
    long long h = total / 3600;
    long long m = (total % 3600) / 60;
    long long s = total % 60;
    if (h > 0) return xfmt("%lld:%02lld:%02lld", h, m, s);
    return xfmt("%lld:%02lld", m, s);
}

char *t_css_w(double pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return xfmt("width:%.3f%%", pct);
}

char *t_css_h(double pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return xfmt("height:%.3f%%", pct);
}

char *t_printf2(double v) { return xfmt("%.2f", v); }
double t_percent(double part, double whole) { return whole <= 0 ? 0 : part / whole * 100.0; }
double t_clamp(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

int t_duration_bucket_index(double d)
{
    if (d < 120) return 0;
    if (d < 180) return 1;
    if (d < 240) return 2;
    if (d < 300) return 3;
    if (d < 420) return 4;
    return 5;
}

int t_heat_level(int plays, int max)
{
    if (plays <= 0 || max <= 0) return 0;
    double ratio = (double)plays / (double)max;
    if (ratio <= 0.25) return 1;
    if (ratio <= 0.50) return 2;
    if (ratio <= 0.75) return 3;
    return 4;
}

/* UTF-8 helpers */
int t_utf8_decode(const char *s, size_t len, unsigned *cp, int *bytes)
{
    if (len == 0) { *cp = 0; *bytes = 0; return 0; }
    const unsigned char *p = (const unsigned char *)s;
    unsigned c = p[0];
    if (c < 0x80) { *cp = c; *bytes = 1; return 1; }
    if ((c & 0xE0) == 0xC0 && len >= 2 && (p[1] & 0xC0) == 0x80) {
        *cp = ((c & 0x1F) << 6) | (p[1] & 0x3F); *bytes = 2; return 1;
    }
    if ((c & 0xF0) == 0xE0 && len >= 3 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        *cp = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); *bytes = 3; return 1;
    }
    if ((c & 0xF8) == 0xF0 && len >= 4 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
        *cp = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); *bytes = 4; return 1;
    }
    *cp = 0xFFFD; *bytes = 1; return 0;
}

static void utf8_append(Buffer *b, unsigned cp)
{
    if (cp <= 0x7F) buf_char(b, (char)cp);
    else if (cp <= 0x7FF) { buf_char(b, (char)(0xC0 | (cp >> 6))); buf_char(b, (char)(0x80 | (cp & 0x3F))); }
    else if (cp <= 0xFFFF) { buf_char(b, (char)(0xE0 | (cp >> 12))); buf_char(b, (char)(0x80 | ((cp >> 6) & 0x3F))); buf_char(b, (char)(0x80 | (cp & 0x3F))); }
    else { buf_char(b, (char)(0xF0 | (cp >> 18))); buf_char(b, (char)(0x80 | ((cp >> 12) & 0x3F))); buf_char(b, (char)(0x80 | ((cp >> 6) & 0x3F))); buf_char(b, (char)(0x80 | (cp & 0x3F))); }
}

int t_utf8_runes(const char *s)
{
    if (!s) return 0;
    int n = 0; size_t len = strlen(s), i = 0;
    while (i < len) { unsigned cp; int b; t_utf8_decode(s + i, len - i, &cp, &b); if (b <= 0) break; i += (size_t)b; n++; }
    return n;
}

bool t_is_letter(unsigned c)
{
    if (c < 128) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (c >= 0xC0 && c <= 0x24F && c != 0xD7 && c != 0xF7) return true;
    if (c >= 0x370 && c <= 0x3FF) return true;
    if (c >= 0x400 && c <= 0x52F) return true;
    if (c >= 0x590 && c <= 0x5FF) return true;
    if (c >= 0x600 && c <= 0x6FF) return true;
    if (c >= 0x900 && c <= 0x97F) return true;
    if (c >= 0xE00 && c <= 0xE7F) return true;
    if (c >= 0x1E00 && c <= 0x1FFF) return true;
    if (c >= 0x3040 && c <= 0x30FF) return true;
    if (c >= 0x3400 && c <= 0x9FFF) return true;
    if (c >= 0xAC00 && c <= 0xD7AF) return true;
    if (c >= 0xF900 && c <= 0xFAFF) return true;
    if (c >= 0x20000 && c <= 0x2FA1F) return true;
    return false;
}

bool t_is_digit(unsigned c) { return c >= '0' && c <= '9'; }
bool t_is_mark(unsigned c)
{
    return (c >= 0x300 && c <= 0x36F) || (c >= 0x591 && c <= 0x5BD) || (c >= 0x610 && c <= 0x61A) ||
           (c >= 0x64B && c <= 0x65F) || (c >= 0x670 && c <= 0x670) || (c >= 0x6D6 && c <= 0x6ED) ||
           (c >= 0x900 && c <= 0x903);
}

int t_script_kind(unsigned c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c <= 0x24F) || (c >= 0x1E00 && c <= 0x1EFF)) return 1; /* latin */
    if (c >= 0x600 && c <= 0x6FF) return 2; /* arabic */
    if (c >= 0x400 && c <= 0x52F) return 3; /* cyrillic */
    if (c >= 0x370 && c <= 0x3FF) return 4; /* greek */
    if (c >= 0x590 && c <= 0x5FF) return 5; /* hebrew */
    if (c >= 0x900 && c <= 0x97F) return 6; /* devanagari */
    if (c >= 0x3400 && c <= 0x9FFF) return 7; /* han */
    if (c >= 0x3040 && c <= 0x309F) return 8; /* hiragana */
    if (c >= 0x30A0 && c <= 0x30FF) return 9; /* katakana */
    if (c >= 0xAC00 && c <= 0xD7AF) return 10; /* hangul */
    if (c >= 0xE00 && c <= 0xE7F) return 11; /* thai */
    return 0;
}

static unsigned lower_cp(unsigned c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c >= 0x391 && c <= 0x3AB && c != 0x3A2) return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    return c;
}

char *t_lower_utf8(const char *s)
{
    if (!s) return xstrdup("");
    Buffer b = {0};
    size_t len = strlen(s), i = 0;
    while (i < len) {
        unsigned cp; int bytes;
        t_utf8_decode(s + i, len - i, &cp, &bytes);
        if (bytes <= 0) break;
        utf8_append(&b, lower_cp(cp));
        i += (size_t)bytes;
    }
    return b.data ? b.data : xstrdup("");
}

char *t_trim_chars(const char *s, const char *chars)
{
    if (!s) return xstrdup("");
    size_t a = 0, b = strlen(s);
    while (a < b && strchr(chars, s[a])) a++;
    while (b > a && strchr(chars, s[b - 1])) b--;
    return xstrndup(s + a, b - a);
}

/* Normalization matching Go unicode.IsLetter / IsDigit / space */
char *t_normalize_art_name(const char *s)
{
    if (!s) return xstrdup("");
    char *lower = t_lower_utf8(s);
    Buffer b = {0};
    bool space = false;
    size_t len = strlen(lower), i = 0;
    while (i < len) {
        unsigned cp; int bytes;
        t_utf8_decode(lower + i, len - i, &cp, &bytes);
        if (bytes <= 0) break;
        i += (size_t)bytes;
        if (t_is_letter(cp) || t_is_digit(cp)) {
            utf8_append(&b, cp);
            space = false;
        } else if (!space && b.len > 0) {
            buf_char(&b, ' ');
            space = true;
        }
    }
    free(lower);
    /* trim trailing space */
    while (b.len > 0 && b.data[b.len - 1] == ' ') b.len--;
    if (b.data) b.data[b.len] = '\0';
    return b.data ? b.data : xstrdup("");
}

double t_art_name_score(const char *want, const char *candidate)
{
    char *a = t_normalize_art_name(want);
    char *b = t_normalize_art_name(candidate);
    double result = 0;
    if (!*a || !*b) goto done;
    if (strcmp(a, b) == 0) { result = 1; goto done; }
    if (strstr(b, a) || strstr(a, b)) { result = 0.82; goto done; }
    StrVec aw = {0}, bw = {0};
    char *acopy = xstrdup(a), *bcopy = xstrdup(b);
    char *save = NULL;
    for (char *p = strtok_r(acopy, " ", &save); p; p = strtok_r(NULL, " ", &save)) VEC_APPEND(aw, xstrdup(p));
    save = NULL;
    for (char *p = strtok_r(bcopy, " ", &save); p; p = strtok_r(NULL, " ", &save)) VEC_APPEND(bw, xstrdup(p));
    int common = 0;
    bool *used = xcalloc(bw.count ? bw.count : 1, sizeof(bool));
    for (size_t i = 0; i < aw.count; ++i) {
        for (size_t j = 0; j < bw.count; ++j) {
            if (!used[j] && strcmp(aw.items[i], bw.items[j]) == 0) {
                used[j] = true; common++; break;
            }
        }
    }
    if (common > 0) {
        double denom = (double)(aw.count + bw.count - (size_t)common);
        if (denom > 0) result = (double)common / denom;
    }
    free(used);
    for (size_t i = 0; i < aw.count; ++i) free(aw.items[i]);
    for (size_t i = 0; i < bw.count; ++i) free(bw.items[i]);
    free(aw.items); free(bw.items); free(acopy); free(bcopy);
done:
    free(a); free(b);
    return result;
}

char *t_norm_match(const char *s)
{
    char *lower = t_lower_utf8(clean_space(s ? s : ""));
    Buffer b = {0};
    size_t len = strlen(lower), i = 0;
    while (i < len) {
        unsigned cp; int bytes;
        t_utf8_decode(lower + i, len - i, &cp, &bytes);
        if (bytes <= 0) break;
        i += (size_t)bytes;
        if (t_is_letter(cp) || t_is_digit(cp)) utf8_append(&b, cp);
    }
    free(lower);
    return b.data ? b.data : xstrdup("");
}

char *t_cache_id(const char *prefix, const char *value)
{
    const char *v = value ? value : "";
    size_t n = strlen(v);
    char *tmp = malloc(n + 1);
    for (size_t i = 0; i < n; ++i) tmp[i] = v[i] == '\x01' ? '\0' : v[i];
    char *hex = sha256_hex(tmp, n);
    free(tmp);
    char *out = xfmt("%s-%.32s", prefix, hex);
    free(hex);
    return out;
}

char *t_artist_cache_id(const char *name)
{
    char *trimmed = trim_dup(name ? name : "");
    char *lower = t_lower_utf8(trimmed);
    char *id = t_cache_id("art", lower);
    free(trimmed); free(lower);
    return id;
}

char *t_album_cache_id(const char *key) { return t_cache_id("alb", key ? key : ""); }
char *t_track_cache_id(const char *key) { return t_cache_id("trk", key ? key : ""); }

/* JSON output */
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

void t_json_indent(Buffer *b, int depth)
{
    for (int i = 0; i < depth; ++i) buf_cstr(b, "  ");
}

char *t_json_map_strings(const StringMap *m)
{
    Buffer b = {0};
    size_t count = 0;
    char **keys = map_sorted_keys(m, &count);
    buf_char(&b, '{');
    for (size_t i = 0; i < count; ++i) {
        if (i) buf_char(&b, ',');
        t_json_write_string(&b, keys[i]);
        buf_char(&b, ':');
        t_json_write_string(&b, (const char *)map_get(m, keys[i]));
    }
    buf_char(&b, '}');
    free(keys);
    return b.data ? b.data : xstrdup("{}");
}

/* StringMap helpers */
void map_set_cstr(StringMap *m, const char *key, const char *val) { map_set(m, key, (void *)xstrdup(val ? val : "")); }
const char *map_get_cstr(const StringMap *m, const char *key) { return (const char *)map_get(m, key); }
void map_set_bool(StringMap *m, const char *key, bool val) { map_set(m, key, val ? (void *)1 : NULL); }
bool map_get_bool(const StringMap *m, const char *key, bool *found)
{
    if (!map_has(m, key)) { if (found) *found = false; return false; }
    if (found) *found = true;
    return map_get(m, key) != NULL;
}
void map_set_owned(StringMap *m, const char *key, void *val) { map_set(m, key, val); }

/* Jellyfin base URL: trim whitespace/slashes, default to http:// when bare */
char *t_jellyfin_base_url(const char *url)
{
    char *trimmed = t_trim_chars(url ? url : "", " \t\r\n");
    char *base = trim_right_slashes(trimmed);
    free(trimmed);
    if (*base && !strstr(base, "://")) {
        char *tmp = xfmt("http://%s", base);
        free(base);
        base = tmp;
    }
    return base;
}

/* Last.fm URL/key helpers */
char *t_lastfm_artist_key(const char *name)
{
    char *cs = clean_space(name ? name : "");
    char *low = t_lower_utf8(cs);
    Buffer b = {0};
    buf_cstr(&b, "artist"); buf_char(&b, '\x01'); buf_cstr(&b, low);
    free(cs); free(low);
    return b.data ? b.data : xstrdup("");
}
char *t_lastfm_album_key(const char *credit, const char *album)
{
    char *cc = clean_space(credit ? credit : "");
    char *ca = clean_space(album ? album : "");
    char *lc = t_lower_utf8(cc), *la = t_lower_utf8(ca);
    Buffer b = {0};
    buf_cstr(&b, "album"); buf_char(&b, '\x01'); buf_cstr(&b, lc); buf_char(&b, '\x01'); buf_cstr(&b, la);
    free(cc); free(ca); free(lc); free(la);
    return b.data ? b.data : xstrdup("");
}
char *t_lastfm_track_key(const char *credit, const char *album, const char *track)
{
    char *cc = clean_space(credit ? credit : "");
    char *ca = clean_space(album ? album : "");
    char *ct = clean_space(track ? track : "");
    char *lc = t_lower_utf8(cc), *la = t_lower_utf8(ca), *lt = t_lower_utf8(ct);
    Buffer b = {0};
    buf_cstr(&b, "track"); buf_char(&b, '\x01'); buf_cstr(&b, lc); buf_char(&b, '\x01'); buf_cstr(&b, la); buf_char(&b, '\x01'); buf_cstr(&b, lt);
    free(cc); free(ca); free(ct); free(lc); free(la); free(lt);
    return b.data ? b.data : xstrdup("");
}
static char *lastfm_path_part(const char *value)
{
    char *cs = clean_space(value ? value : "");
    char *esc = url_query_escape(cs);
    free(cs);
    return esc;
}
char *t_lastfm_artist_url(const char *name)
{
    char *n = clean_space(name ? name : "");
    if (!*n) { free(n); return xstrdup(""); }
    char *p = lastfm_path_part(n);
    char *out = xfmt("https://www.last.fm/music/%s", p);
    free(n); free(p);
    return out;
}
char *t_lastfm_album_url(const char *artist, const char *album)
{
    char *a = clean_space(artist ? artist : "");
    char *b = clean_space(album ? album : "");
    if (!*a || !*b) { free(a); free(b); return xstrdup(""); }
    char *pa = lastfm_path_part(a), *pb = lastfm_path_part(b);
    char *out = xfmt("https://www.last.fm/music/%s/%s", pa, pb);
    free(a); free(b); free(pa); free(pb);
    return out;
}
char *t_lastfm_track_url(const char *artist, const char *album, const char *track)
{
    char *a = clean_space(artist ? artist : "");
    char *t = clean_space(track ? track : "");
    if (!*a || !*t) { free(a); free(t); return xstrdup(""); }
    char *al = clean_space(album ? album : "");
    char *pa = lastfm_path_part(a);
    char *pt = lastfm_path_part(t);
    char *out;
    if (*al) {
        char *pb = lastfm_path_part(al);
        out = xfmt("https://www.last.fm/music/%s/%s/%s", pa, pb, pt);
        free(pb);
    } else {
        out = xfmt("https://www.last.fm/music/%s/_/%s", pa, pt);
    }
    free(a); free(t); free(al); free(pa); free(pt);
    return out;
}

char *t_clean_tracklist_field(const char *value)
{
    if (!value) return xstrdup("");
    Buffer b = {0};
    for (const char *p = value; *p; ++p) {
        if (*p == '\r' || *p == '\n') buf_char(&b, ' ');
        else buf_char(&b, *p);
    }
    char *joined = b.data ? b.data : xstrdup("");
    char *out = clean_space(joined);
    free(joined);
    return out;
}

bool t_is_punct_or_symbol(unsigned c)
{
    if (c < 128) return !t_is_letter(c) && !t_is_digit(c) && c > 0x20;
    return false;
}
