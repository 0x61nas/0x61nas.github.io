#define _GNU_SOURCE
#include "common.h"

// ---------------------------------------------------------------------------
// Buffers and strings
// ---------------------------------------------------------------------------

static void oom(void)
{
    fprintf(stderr, "out of memory\n");
    exit(1);
}

void *xcalloc(size_t n, size_t size)
{
    void *p = calloc(n, size);
    if (p == NULL && n != 0 && size != 0) oom();
    return p;
}

char *xstrdup(const char *s)
{
    if (s == NULL) s = "";
    size_t n = strlen(s);
    char *copy = malloc(n + 1);
    if (copy == NULL) oom();
    memcpy(copy, s, n + 1);
    return copy;
}

char *xstrndup(const char *s, size_t n)
{
    char *copy = malloc(n + 1);
    if (copy == NULL) oom();
    memcpy(copy, s, n);
    copy[n] = '\0';
    return copy;
}

char *xfmt(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    char *out = malloc((size_t)n + 1);
    if (out == NULL) oom();
    vsnprintf(out, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return out;
}

static void buf_reserve(Buffer *b, size_t extra)
{
    if (b->len + extra + 1 <= b->cap) return;
    size_t cap = b->cap ? b->cap : 64;
    while (cap < b->len + extra + 1) cap *= 2;
    b->data = realloc(b->data, cap);
    if (b->data == NULL) oom();
    b->cap = cap;
}

void buf_append(Buffer *b, const void *data, size_t len)
{
    buf_reserve(b, len);
    if (len) memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = '\0';
}

void buf_cstr(Buffer *b, const char *s)
{
    if (s) buf_append(b, s, strlen(s));
}

void buf_char(Buffer *b, char c)
{
    buf_append(b, &c, 1);
}

void buf_fmt(Buffer *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    buf_reserve(b, (size_t)n);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    b->len += (size_t)n;
}

char *buf_to_cstr(Buffer *b)
{
    if (b->data == NULL) return xstrdup("");
    return xstrndup(b->data, b->len);
}

static bool is_ascii_space(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

char *trim_dup(const char *s)
{
    if (s == NULL) return xstrdup("");
    const char *start = s;
    while (*start && is_ascii_space((unsigned char)*start)) start++;
    const char *end = start + strlen(start);
    while (end > start && is_ascii_space((unsigned char)end[-1])) end--;
    return xstrndup(start, (size_t)(end - start));
}

char *clean_space(const char *s)
{
    if (s == NULL) return xstrdup("");
    Buffer b = {0};
    const char *p = s;
    while (*p) {
        while (*p && is_ascii_space((unsigned char)*p)) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !is_ascii_space((unsigned char)*p)) p++;
        if (b.len > 0) buf_char(&b, ' ');
        buf_append(&b, start, (size_t)(p - start));
    }
    if (b.data == NULL) return xstrdup("");
    return b.data;
}

char *trim_right_slashes(const char *s)
{
    if (s == NULL) return xstrdup("");
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == '/') n--;
    return xstrndup(s, n);
}

bool starts_with(const char *s, const char *prefix)
{
    if (!s || !prefix) return false;
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

bool ends_with(const char *s, const char *suffix)
{
    if (!s || !suffix) return false;
    size_t n = strlen(s);
    size_t m = strlen(suffix);
    if (m > n) return false;
    return memcmp(s + n - m, suffix, m) == 0;
}

// ---------------------------------------------------------------------------
// Time parsing and formatting
// ---------------------------------------------------------------------------

static bool parse_digits(const char *s, int n, int *out)
{
    int value = 0;
    for (int i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        value = value * 10 + (s[i] - '0');
    }
    *out = value;
    return true;
}

static bool is_leap_year(int y)
{
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static int days_in_month(int y, int m)
{
    static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 0;
    if (m == 2 && is_leap_year(y)) return 29;
    return days[m - 1];
}

bool parse_time_rfc3339(const char *s, Time *out)
{
    memset(out, 0, sizeof(*out));
    if (s == NULL) return false;
    size_t len = strlen(s);
    if (len < 20) return false;

    int year, month, day, hour, minute, second;
    if (!parse_digits(s, 4, &year)) return false;
    if (s[4] != '-') return false;
    if (!parse_digits(s + 5, 2, &month)) return false;
    if (s[7] != '-') return false;
    if (!parse_digits(s + 8, 2, &day)) return false;
    if (s[10] != 'T') return false;
    if (!parse_digits(s + 11, 2, &hour)) return false;
    if (s[13] != ':') return false;
    if (!parse_digits(s + 14, 2, &minute)) return false;
    if (s[16] != ':') return false;
    if (!parse_digits(s + 17, 2, &second)) return false;

    size_t pos = 19;
    int nsec = 0;
    if (pos < len && s[pos] == '.') {
        pos++;
        int digits = 0;
        long value = 0;
        while (pos < len && s[pos] >= '0' && s[pos] <= '9') {
            if (digits < 9) value = value * 10 + (s[pos] - '0');
            digits++;
            pos++;
        }
        if (digits == 0) return false;
        if (digits > 9) {
            int extra = digits - 9;
            (void)extra;
        }
        int scale = 9 - digits;
        if (scale < 0) scale = 0;
        for (int i = 0; i < scale; ++i) value *= 10;
        nsec = (int)value;
    }

    int offset = 0;
    if (pos < len && s[pos] == 'Z') {
        pos++;
        offset = 0;
    } else if (pos < len && (s[pos] == '+' || s[pos] == '-')) {
        int sign = s[pos] == '-' ? -1 : 1;
        pos++;
        int oh, om;
        if (pos + 5 > len) return false;
        if (!parse_digits(s + pos, 2, &oh)) return false;
        if (s[pos + 2] != ':') return false;
        if (!parse_digits(s + pos + 3, 2, &om)) return false;
        if (oh > 23 || om > 59) return false;
        offset = sign * (oh * 3600 + om * 60);
        pos += 5;
    } else {
        return false;
    }
    if (pos != len) return false;

    if (month < 1 || month > 12) return false;
    if (day < 1 || day > days_in_month(year, month)) return false;
    if (hour > 23 || minute > 59 || second > 60) return false;
    if (second == 60) second = 59;

    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_sec = second;
    time_t sec = timegm(&tm);
    sec -= offset;

    if (year == 1 && month == 1 && day == 1 && hour == 0 && minute == 0 && second == 0 && nsec == 0) {
        return false;
    }

    out->sec = (int64_t)sec;
    out->nsec = nsec;
    out->valid = true;
    return true;
}

bool parse_duration_ns(const char *s, int64_t *out_ns)
{
    if (s == NULL || *s == '\0') return false;
    const char *p = s;
    int sign = 1;
    if (*p == '+' || *p == '-') {
        if (*p == '-') sign = -1;
        p++;
    }
    if (*p == '\0') return false;
    double total = 0;
    bool any = false;
    while (*p) {
        any = true;
        const char *num_start = p;
        bool digits = false;
        while (*p >= '0' && *p <= '9') { p++; digits = true; }
        if (*p == '.') {
            p++;
            while (*p >= '0' && *p <= '9') { p++; digits = true; }
        }
        if (!digits) return false;
        char *num_str = xstrndup(num_start, (size_t)(p - num_start));
        char *endp = NULL;
        double value = strtod(num_str, &endp);
        if (endp == NULL || *endp != '\0') { free(num_str); return false; }
        free(num_str);

        double unit = 0;
        if (strncmp(p, "ns", 2) == 0) { unit = 1.0; p += 2; }
        else if (strncmp(p, "us", 2) == 0) { unit = 1e3; p += 2; }
        else if ((unsigned char)p[0] == 0xC2 && (unsigned char)p[1] == 0xB5 && p[2] == 's') { unit = 1e3; p += 3; }
        else if ((unsigned char)p[0] == 0xCE && (unsigned char)p[1] == 0xBC && p[2] == 's') { unit = 1e3; p += 3; }
        else if (strncmp(p, "ms", 2) == 0) { unit = 1e6; p += 2; }
        else if (*p == 's') { unit = 1e9; p += 1; }
        else if (*p == 'm') { unit = 60e9; p += 1; }
        else if (*p == 'h') { unit = 3600e9; p += 1; }
        else return false;
        total += value * unit;
    }
    if (!any) return false;
    if (total > 9e18) return false;
    *out_ns = (int64_t)(total * sign);
    return true;
}

bool time_less(Time a, Time b)
{
    if (a.valid != b.valid) return !a.valid;
    if (a.sec != b.sec) return a.sec < b.sec;
    return a.nsec < b.nsec;
}

bool time_after(Time a, Time b)
{
    return time_less(b, a);
}

bool time_equal(Time a, Time b)
{
    return a.valid == b.valid && a.sec == b.sec && a.nsec == b.nsec;
}

bool tz_set_location(const char *name, char **err)
{
    if (name == NULL) name = "";
    char *trimmed = trim_dup(name);
    if (trimmed[0] == '\0' || strcmp(trimmed, "UTC") == 0) {
        setenv("TZ", "UTC0", 1);
        tzset();
        free(trimmed);
        return true;
    }
    if (strcmp(trimmed, "Local") == 0) {
        tzset();
        free(trimmed);
        return true;
    }
    if (strstr(trimmed, "..") != NULL || trimmed[0] == '/') {
        if (err) *err = xfmt("invalid -tz \"%s\": unknown time zone %s", name, trimmed);
        free(trimmed);
        return false;
    }
    const char *roots[] = {"/usr/share/zoneinfo/", "/usr/share/lib/zoneinfo/", "/etc/zoneinfo/"};
    bool found = false;
    for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); ++i) {
        char *path = xfmt("%s%s", roots[i], trimmed);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) found = true;
        free(path);
        if (found) break;
    }
    if (!found) {
        if (err) *err = xfmt("invalid -tz \"%s\": unknown time zone %s", name, trimmed);
        free(trimmed);
        return false;
    }
    setenv("TZ", trimmed, 1);
    tzset();
    free(trimmed);
    return true;
}

int tz_offset_at(Time t)
{
    if (!t.valid) return 0;
    time_t sec = (time_t)t.sec;
    struct tm tm_local;
    if (localtime_r(&sec, &tm_local) == NULL) return 0;
    struct tm copy = tm_local;
    time_t as_utc = timegm(&copy);
    return (int)(as_utc - sec);
}

char *format_tz_offset(int offset)
{
    char sign = '+';
    if (offset < 0) {
        sign = '-';
        offset = -offset;
    }
    return xfmt("%c%02d:%02d", sign, offset / 3600, (offset % 3600) / 60);
}

static const char *short_months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
static const char *long_months[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};

char *format_date(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t sec = (time_t)t.sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    return xfmt("%s %d, %d", short_months[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900);
}

char *format_month(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t sec = (time_t)t.sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    return xfmt("%s %d", long_months[tm.tm_mon], tm.tm_year + 1900);
}

char *format_datetime(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t sec = (time_t)t.sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    return xfmt("%s %d, %d · %02d:%02d", short_months[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900, tm.tm_hour, tm.tm_min);
}

char *format_timeofday(Time t)
{
    if (!t.valid) return xstrdup("—");
    time_t sec = (time_t)t.sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    return xfmt("%02d:%02d", tm.tm_hour, tm.tm_min);
}

char *format_long(long long n)
{
    return xfmt("%lld", n);
}

char *format_comma(long long n)
{
    bool negative = n < 0;
    unsigned long long value = negative ? (unsigned long long)(-(n + 1)) + 1ULL : (unsigned long long)n;
    char digits[32];
    int len = snprintf(digits, sizeof(digits), "%llu", value);
    Buffer b = {0};
    if (negative) buf_char(&b, '-');
    for (int i = 0; i < len; ++i) {
        if (i > 0 && (len - i) % 3 == 0) buf_char(&b, ',');
        buf_char(&b, digits[i]);
    }
    if (b.data == NULL) return xstrdup("0");
    return b.data;
}

char *format_duration(double minutes)
{
    if (minutes <= 0) return xstrdup("");
    long long total = (long long)round(minutes);
    long long hours = total / 60;
    long long mins = total % 60;
    if (hours == 0) return xfmt("%lldm", mins);
    if (mins == 0) return xfmt("%lldh", hours);
    return xfmt("%lldh %lldm", hours, mins);
}

char *format_hours_func(double minutes)
{
    long long hours = (long long)round(minutes / 60.0);
    char *c = format_comma(hours);
    char *out = xfmt("%s h", c);
    free(c);
    return out;
}

char *format_fixed1(double value)
{
    return xfmt("%.1f", value);
}

char *format_css_style(const char *prop, double pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return xfmt("%s:%.2f%%", prop, pct);
}

char *format_rfc3339(Time t, const char *tz_name)
{
    (void)tz_name;
    if (!t.valid) return xstrdup("0001-01-01T00:00:00Z");
    time_t sec = (time_t)t.sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    int offset = tz_offset_at(t);
    char zone[16];
    if (offset == 0) {
        snprintf(zone, sizeof(zone), "Z");
    } else {
        char *z = format_tz_offset(offset);
        snprintf(zone, sizeof(zone), "%s", z);
        free(z);
    }
    Buffer b = {0};
    buf_fmt(&b, "%04d-%02d-%02dT%02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    if (t.nsec != 0) {
        char frac[16];
        snprintf(frac, sizeof(frac), "%09d", t.nsec);
        int n = 9;
        while (n > 0 && frac[n - 1] == '0') n--;
        buf_char(&b, '.');
        buf_append(&b, frac, (size_t)n);
    }
    buf_cstr(&b, zone);
    return b.data;
}

// ---------------------------------------------------------------------------
// Path, URL and hashing helpers
// ---------------------------------------------------------------------------

static bool is_unreserved(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}

static char *escape_url(const char *s, bool query)
{
    if (s == NULL) s = "";
    Buffer b = {0};
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        unsigned char c = *p;
        if (is_unreserved(c)) {
            buf_char(&b, (char)c);
        } else if (query && c == ' ') {
            buf_char(&b, '+');
        } else if (!query && (c == '!' || c == '$' || c == '&' || c == '\'' || c == '(' || c == ')' ||
                              c == '*' || c == '+' || c == ',' || c == ';' || c == '=' || c == ':' || c == '@')) {
            buf_char(&b, (char)c);
        } else {
            buf_fmt(&b, "%%%02X", c);
        }
    }
    return b.data ? b.data : xstrdup("");
}

char *url_path_escape(const char *s)
{
    return escape_url(s, false);
}

char *url_query_escape(const char *s)
{
    return escape_url(s, true);
}

static char *path_clean_str(const char *path)
{
    if (path == NULL) path = "";
    bool absolute = path[0] == '/';
    char *copy = xstrdup(path);
    char **parts = NULL;
    size_t nparts = 0, capparts = 0;
    char *p = copy;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        char *start = p;
        while (*p && *p != '/') p++;
        if (*p) *p++ = '\0';
        if (strcmp(start, ".") == 0) continue;
        if (strcmp(start, "..") == 0) {
            if (nparts > 0 && strcmp(parts[nparts - 1], "..") != 0) {
                nparts--;
                continue;
            }
            if (absolute) continue;
        }
        if (nparts == capparts) {
            capparts = capparts ? capparts * 2 : 8;
            parts = realloc(parts, capparts * sizeof(char *));
            if (parts == NULL) oom();
        }
        parts[nparts++] = start;
    }
    Buffer b = {0};
    if (absolute) buf_char(&b, '/');
    for (size_t i = 0; i < nparts; ++i) {
        if (i > 0) buf_char(&b, '/');
        buf_cstr(&b, parts[i]);
    }
    if (b.len == 0) {
        buf_cstr(&b, absolute ? "/" : ".");
    }
    free(parts);
    free(copy);
    return b.data;
}

char *path_dir(const char *path)
{
    if (path == NULL || path[0] == '\0') return xstrdup(".");
    char *clean = path_clean_str(path);
    size_t n = strlen(clean);
    if (strcmp(clean, "/") == 0) return clean;
    while (n > 1 && clean[n - 1] == '/') n--;
    char *slash = NULL;
    for (size_t i = 0; i < n; ++i) {
        if (clean[i] == '/') slash = clean + i;
    }
    if (slash == NULL) {
        free(clean);
        return xstrdup(".");
    }
    size_t len = (size_t)(slash - clean);
    if (len == 0) len = 1;
    char *out = xstrndup(clean, len);
    free(clean);
    return out;
}

char *path_join(const char *a, const char *b)
{
    if (a == NULL) a = "";
    if (b == NULL) b = "";
    if (a[0] == '\0') return path_clean_str(b);
    if (b[0] == '\0') return path_clean_str(a);
    char *joined = xfmt("%s/%s", a, b);
    char *clean = path_clean_str(joined);
    free(joined);
    return clean;
}

char *path_abs(const char *path)
{
    if (path == NULL) path = "";
    if (path[0] == '/') return path_clean_str(path);
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) == NULL) cwd[0] = '\0';
    char *joined = xfmt("%s/%s", cwd, path);
    char *clean = path_clean_str(joined);
    free(joined);
    return clean;
}

static char **path_parts(const char *path, size_t *count)
{
    char *copy = xstrdup(path);
    char **parts = NULL;
    size_t n = 0, cap = 0;
    char *p = copy;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        char *start = p;
        while (*p && *p != '/') p++;
        if (*p) *p++ = '\0';
        if (n == cap) {
            cap = cap ? cap * 2 : 8;
            parts = realloc(parts, cap * sizeof(char *));
            if (parts == NULL) oom();
        }
        parts[n++] = xstrdup(start);
    }
    free(copy);
    *count = n;
    return parts;
}

char *path_rel(const char *base, const char *target)
{
    if (base == NULL || target == NULL) return xstrdup("");
    char *bclean = path_clean_str(base);
    char *tclean = path_clean_str(target);
    bool babs = bclean[0] == '/';
    bool tabs = tclean[0] == '/';
    if (babs != tabs) {
        free(bclean);
        free(tclean);
        return xstrdup("");
    }
    size_t bn = 0, tn = 0;
    char **bp = path_parts(bclean, &bn);
    char **tp = path_parts(tclean, &tn);
    size_t common = 0;
    while (common < bn && common < tn && strcmp(bp[common], tp[common]) == 0) common++;
    Buffer b = {0};
    for (size_t i = common; i < bn; ++i) {
        if (b.len > 0) buf_char(&b, '/');
        buf_cstr(&b, "..");
    }
    for (size_t i = common; i < tn; ++i) {
        if (b.len > 0) buf_char(&b, '/');
        buf_cstr(&b, tp[i]);
    }
    for (size_t i = 0; i < bn; ++i) free(bp[i]);
    for (size_t i = 0; i < tn; ++i) free(tp[i]);
    free(bp); free(tp);
    free(bclean); free(tclean);
    if (b.len == 0) buf_cstr(&b, ".");
    return b.data;
}

char *artwork_prefix(const char *output_dir, const char *art_dir)
{
    char *abs_out = path_abs(output_dir);
    char *abs_art = path_abs(art_dir);
    char *rel = path_rel(abs_out, abs_art);
    free(abs_out);
    free(abs_art);
    if (rel[0] == '\0') {
        char *trimmed = trim_right_slashes(art_dir);
        char *out = xfmt("%s/", trimmed);
        free(trimmed);
        free(rel);
        return out;
    }
    if (strcmp(rel, ".") == 0) {
        free(rel);
        return xstrdup("");
    }
    char *trimmed = trim_right_slashes(rel);
    char *out = xfmt("%s/", trimmed);
    free(trimmed);
    free(rel);
    return out;
}

char *uri_rkey(const char *uri)
{
    char *trimmed = trim_dup(uri);
    char *slash = strrchr(trimmed, '/');
    char *out;
    if (slash == NULL) out = xstrdup("");
    else out = xstrdup(slash + 1);
    free(trimmed);
    return out;
}

char *extension_for_url(const char *raw)
{
    char *path = xstrdup(raw ? raw : "");
    char *cut = strpbrk(path, "?#");
    if (cut) *cut = '\0';
    char *slash = strrchr(path, '/');
    char *base = slash ? slash + 1 : path;
    char *dot = strrchr(base, '.');
    char *ext = xstrdup("");
    if (dot) {
        char *low = xstrdup(dot);
        for (char *p = low; *p; ++p) *p = (char)tolower((unsigned char)*p);
        free(ext);
        if (strcmp(low, ".jpg") == 0 || strcmp(low, ".jpeg") == 0) ext = xstrdup(".jpg");
        else if (strcmp(low, ".png") == 0) ext = xstrdup(".png");
        else if (strcmp(low, ".webp") == 0) ext = xstrdup(".webp");
        else if (strcmp(low, ".gif") == 0) ext = xstrdup(".gif");
        else ext = xstrdup(".jpg");
        free(low);
    } else {
        free(ext);
        ext = xstrdup(".jpg");
    }
    free(path);
    return ext;
}

char *extension_for_mime(const char *mime)
{
    char *m = trim_dup(mime);
    for (char *p = m; *p; ++p) *p = (char)tolower((unsigned char)*p);
    char *out;
    if (strcmp(m, "image/png") == 0) out = xstrdup(".png");
    else if (strcmp(m, "image/webp") == 0) out = xstrdup(".webp");
    else if (strcmp(m, "image/gif") == 0) out = xstrdup(".gif");
    else out = xstrdup(".jpg");
    free(m);
    return out;
}

// ---------------------------------------------------------------------------
// SHA-256
// ---------------------------------------------------------------------------

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t data[64];
    size_t datalen;
} Sha256;

static const uint32_t sha_k[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

static uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

static void sha_transform(Sha256 *ctx, const uint8_t data[64])
{
    uint32_t m[64];
    for (int i = 0; i < 16; ++i) {
        m[i] = ((uint32_t)data[i * 4] << 24) | ((uint32_t)data[i * 4 + 1] << 16) |
               ((uint32_t)data[i * 4 + 2] << 8) | (uint32_t)data[i * 4 + 3];
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr(m[i - 15], 7) ^ rotr(m[i - 15], 18) ^ (m[i - 15] >> 3);
        uint32_t s1 = rotr(m[i - 2], 17) ^ rotr(m[i - 2], 19) ^ (m[i - 2] >> 10);
        m[i] = m[i - 16] + s0 + m[i - 7] + s1;
    }
    uint32_t a = ctx->state[0], b = ctx->state[1], c = ctx->state[2], d = ctx->state[3];
    uint32_t e = ctx->state[4], f = ctx->state[5], g = ctx->state[6], h = ctx->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t temp1 = h + s1 + ch + sha_k[i] + m[i];
        uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = s0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha_init(Sha256 *ctx)
{
    ctx->datalen = 0;
    ctx->bitlen = 0;
    ctx->state[0] = 0x6a09e667; ctx->state[1] = 0xbb67ae85;
    ctx->state[2] = 0x3c6ef372; ctx->state[3] = 0xa54ff53a;
    ctx->state[4] = 0x510e527f; ctx->state[5] = 0x9b05688c;
    ctx->state[6] = 0x1f83d9ab; ctx->state[7] = 0x5be0cd19;
}

static void sha_update(Sha256 *ctx, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        ctx->data[ctx->datalen++] = data[i];
        if (ctx->datalen == 64) {
            sha_transform(ctx, ctx->data);
            ctx->bitlen += 512;
            ctx->datalen = 0;
        }
    }
}

static void sha_final(Sha256 *ctx, uint8_t hash[32])
{
    size_t i = ctx->datalen;
    if (ctx->datalen < 56) {
        ctx->data[i++] = 0x80;
        while (i < 56) ctx->data[i++] = 0x00;
    } else {
        ctx->data[i++] = 0x80;
        while (i < 64) ctx->data[i++] = 0x00;
        sha_transform(ctx, ctx->data);
        memset(ctx->data, 0, 56);
    }
    ctx->bitlen += (uint64_t)ctx->datalen * 8;
    ctx->data[63] = (uint8_t)(ctx->bitlen);
    ctx->data[62] = (uint8_t)(ctx->bitlen >> 8);
    ctx->data[61] = (uint8_t)(ctx->bitlen >> 16);
    ctx->data[60] = (uint8_t)(ctx->bitlen >> 24);
    ctx->data[59] = (uint8_t)(ctx->bitlen >> 32);
    ctx->data[58] = (uint8_t)(ctx->bitlen >> 40);
    ctx->data[57] = (uint8_t)(ctx->bitlen >> 48);
    ctx->data[56] = (uint8_t)(ctx->bitlen >> 56);
    sha_transform(ctx, ctx->data);
    for (i = 0; i < 4; ++i) {
        for (int j = 0; j < 8; ++j) {
            hash[j * 4 + i] = (uint8_t)(ctx->state[j] >> (24 - i * 8));
        }
    }
}

char *sha256_hex(const void *data, size_t len)
{
    Sha256 ctx;
    sha_init(&ctx);
    sha_update(&ctx, (const uint8_t *)data, len);
    uint8_t digest[32];
    sha_final(&ctx, digest);
    static const char hex[] = "0123456789abcdef";
    char *out = malloc(65);
    if (out == NULL) oom();
    for (int i = 0; i < 32; ++i) {
        out[i * 2] = hex[digest[i] >> 4];
        out[i * 2 + 1] = hex[digest[i] & 15];
    }
    out[64] = '\0';
    return out;
}

char *cache_key(const char *const *parts, size_t count)
{
    Buffer b = {0};
    for (size_t i = 0; i < count; ++i) {
        buf_cstr(&b, parts[i] ? parts[i] : "");
        buf_char(&b, '\0');
    }
    char *hex = sha256_hex(b.data ? b.data : "", b.len);
    free(b.data);
    char *out = xstrndup(hex, 20);
    free(hex);
    return out;
}

// ---------------------------------------------------------------------------
// String maps
// ---------------------------------------------------------------------------

static uint64_t hash_str(const char *s)
{
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
    }
    return h;
}

static void map_grow(StringMap *m)
{
    size_t newcap = m->cap ? m->cap * 2 : 16;
    MapEntry *entries = xcalloc(newcap, sizeof(MapEntry));
    for (size_t i = 0; i < m->cap; ++i) {
        if (m->entries[i].key == NULL) continue;
        size_t idx = (size_t)(hash_str(m->entries[i].key) & (newcap - 1));
        while (entries[idx].key != NULL) idx = (idx + 1) & (newcap - 1);
        entries[idx] = m->entries[i];
    }
    free(m->entries);
    m->entries = entries;
    m->cap = newcap;
}

static MapEntry *map_find_slot(const StringMap *m, const char *key)
{
    if (m->cap == 0) return NULL;
    size_t idx = (size_t)(hash_str(key) & (m->cap - 1));
    while (m->entries[idx].key != NULL) {
        if (strcmp(m->entries[idx].key, key) == 0) return &m->entries[idx];
        idx = (idx + 1) & (m->cap - 1);
    }
    return NULL;
}

void *map_get(const StringMap *m, const char *key)
{
    MapEntry *e = map_find_slot(m, key);
    return e ? e->val : NULL;
}

bool map_has(const StringMap *m, const char *key)
{
    return map_find_slot(m, key) != NULL;
}

void map_set(StringMap *m, const char *key, void *val)
{
    if (m->cap == 0 || (m->count + 1) * 10 >= m->cap * 7) map_grow(m);
    size_t idx = (size_t)(hash_str(key) & (m->cap - 1));
    while (m->entries[idx].key != NULL) {
        if (strcmp(m->entries[idx].key, key) == 0) {
            m->entries[idx].val = val;
            return;
        }
        idx = (idx + 1) & (m->cap - 1);
    }
    m->entries[idx].key = xstrdup(key);
    m->entries[idx].val = val;
    m->count++;
}

void map_set_int(StringMap *m, const char *key, long long value)
{
    long long *slot = malloc(sizeof(long long));
    if (slot == NULL) oom();
    *slot = value;
    map_set(m, key, slot);
}

bool map_get_int(const StringMap *m, const char *key, long long *out)
{
    long long *slot = map_get(m, key);
    if (slot == NULL) return false;
    if (out) *out = *slot;
    return true;
}

size_t map_count(const StringMap *m)
{
    return m->count;
}

static int cmp_str_ptr(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

char **map_sorted_keys(const StringMap *m, size_t *count)
{
    char **keys = malloc((m->count ? m->count : 1) * sizeof(char *));
    if (keys == NULL) oom();
    size_t n = 0;
    for (size_t i = 0; i < m->cap; ++i) {
        if (m->entries[i].key != NULL) keys[n++] = m->entries[i].key;
    }
    qsort(keys, n, sizeof(char *), cmp_str_ptr);
    *count = n;
    return keys;
}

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

char *t_path_join(const char *a, const char *b) { return path_join(a, b); }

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
    char *tmp = xfmt("%s/.stats-XXXXXX", dir);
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
