#define _GNU_SOURCE
#include "musicStats.h"
#include <sys/wait.h>

#define T_MAX_RESPONSE (128u << 20)
#define T_UA "musicStats/0.5.0"

void musicStats_sleep_seconds(double seconds)
{
    if (seconds <= 0) return;
    struct timespec ts;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

char *musicStats_shell_quote(const char *s)
{
    Buffer b = {0};
    buf_char(&b, '\'');
    for (const char *p = s ? s : ""; *p; ++p) {
        if (*p == '\'') buf_cstr(&b, "'\\''");
        else buf_char(&b, *p);
    }
    buf_char(&b, '\'');
    return b.data ? b.data : xstrdup("''");
}

static char *read_file_limited(const char *path, size_t limit, size_t *out_len)
{
    if (out_len) *out_len = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buffer b = {0};
    char chunk[65536];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        if (b.len + n > limit) n = limit - b.len;
        if (n > 0) buf_append(&b, chunk, n);
        if (b.len >= limit) break;
    }
    fclose(f);
    if (out_len) *out_len = b.len;
    return b.data ? b.data : xstrdup("");
}

static char *read_curl_error(const char *path, int wait_status)
{
    int code = WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : wait_status;
    char *text = read_file_limited(path, 4096, NULL);
    char *out = NULL;
    if (text) {
        char *t = trim_dup(text);
        free(text);
        if (*t) {
            char *nl = strpbrk(t, "\r\n");
            if (nl) *nl = '\0';
            out = xfmt("curl exit %d: %s", code, t);
        } else {
            out = xfmt("curl exit %d", code);
        }
        free(t);
    } else {
        out = xfmt("curl exit %d", code);
    }
    return out;
}

static bool retryable_status(int s)
{
    return s == 408 || s == 429 || s == 500 || s == 502 || s == 503 || s == 504;
}

static double parse_retry_after(const char *value)
{
    char *v = trim_dup(value ? value : "");
    if (!*v) { free(v); return 0; }
    char *end = NULL;
    long secs = strtol(v, &end, 10);
    if (end && *end == '\0') {
        free(v);
        return secs >= 0 ? (double)secs : 0;
    }
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    double out = 0;
    if (strptime(v, "%a, %d %b %Y %H:%M:%S GMT", &tm) != NULL) {
        time_t when = timegm(&tm);
        double d = difftime(when, time(NULL));
        if (d > 0) out = d;
    }
    free(v);
    return out;
}

static void parse_header_block(const char *data, StringMap *out, double *retry_after)
{
    if (!data || !out) return;
    char *copy = xstrdup(data);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\r\n", &save); line; line = strtok_r(NULL, "\r\n", &save)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        *colon = '\0';
        char *name = trim_dup(line);
        for (char *p = name; *p; ++p) *p = (char)tolower((unsigned char)*p);
        char *value = trim_dup(colon + 1);
        map_set_cstr(out, name, value);
        if (retry_after && strcmp(name, "retry-after") == 0) *retry_after = parse_retry_after(value);
        free(name); free(value);
    }
    free(copy);
}

static void free_header_map(StringMap *m)
{
    for (size_t i = 0; i < m->cap; ++i) {
        if (!m->entries[i].key) continue;
        free(m->entries[i].key);
        free(m->entries[i].val);
    }
    free(m->entries);
    memset(m, 0, sizeof(*m));
}

static void copy_header_map(StringMap *dst, const StringMap *src)
{
    if (!dst) return;
    for (size_t i = 0; i < src->cap; ++i) {
        if (src->entries[i].key) map_set_cstr(dst, src->entries[i].key, (const char *)src->entries[i].val);
    }
}

static char *body_snippet(const char *body, size_t len)
{
    size_t n = len;
    while (n > 0 && isspace((unsigned char)body[n - 1])) n--;
    size_t start = 0;
    while (start < n && isspace((unsigned char)body[start])) start++;
    if (start >= n) return xstrdup("(empty response)");
    size_t take = n - start;
    if (take > 300) return xfmt("%.300s...", body + start);
    return xstrndup(body + start, take);
}

static char *api_error_message(int status, const char *body, size_t len)
{
    char *jerr = NULL;
    JVal *root = json_parse(body ? body : "", len, &jerr);
    free(jerr);
    if (root) {
        const char *name = j_str(root, "error");
        const char *msg = j_str(root, "message");
        char *out = NULL;
        if (name[0] || msg[0]) {
            if (name[0] && msg[0]) out = xfmt("HTTP %d: %s: %s", status, name, msg);
            else if (name[0]) out = xfmt("HTTP %d: %s", status, name);
            else out = xfmt("HTTP %d: %s", status, msg);
        }
        musicStats_json_free(root);
        if (out) return out;
    }
    char *snip = body_snippet(body ? body : "", len);
    char *out = xfmt("HTTP %d: %s", status, snip);
    free(snip);
    return out;
}

static bool http_get_inner(MusicStatsHttp *hc, const char *url, const char *accept, const StringMap *headers,
                           const char *user_agent, int attempts, Buffer *body, int *status_out,
                           StringMap *resp_headers, char **err)
{
    double timeout = (hc && hc->timeout_secs > 0) ? hc->timeout_secs : 30.0;
    double retry_after = 0;
    char *last_err = NULL;
    if (body) { body->len = 0; if (body->data) body->data[0] = '\0'; }
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (attempt > 0) {
            double delay = (double)(1 << (attempt - 1));
            if (retry_after > 0) delay = retry_after;
            if (delay > 15.0) delay = 15.0;
            musicStats_sleep_seconds(delay);
        }
        retry_after = 0;
        char *body_path = xfmt("/tmp/musicStats-body-XXXXXX");
        int fd = mkstemp(body_path);
        if (fd < 0) { free(body_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        char *hdr_path = xfmt("/tmp/musicStats-hdr-XXXXXX");
        fd = mkstemp(hdr_path);
        if (fd < 0) { unlink(body_path); free(body_path); free(hdr_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        char *err_path = xfmt("/tmp/musicStats-curl-XXXXXX");
        fd = mkstemp(err_path);
        if (fd < 0) { unlink(body_path); unlink(hdr_path); free(body_path); free(hdr_path); free(err_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        char *q_url = musicStats_shell_quote(url);
        char *q_body = musicStats_shell_quote(body_path);
        char *q_hdr = musicStats_shell_quote(hdr_path);
        char *q_err = musicStats_shell_quote(err_path);
        Buffer cmd = {0};
        buf_fmt(&cmd, "curl -sS -L --max-time %.3f -A %s -D %s -o %s -w '%%{http_code}'",
                timeout, musicStats_shell_quote(user_agent && *user_agent ? user_agent : T_UA), q_hdr, q_body);
        if (accept && *accept) {
            char *hv = xfmt("Accept: %s", accept);
            char *qv = musicStats_shell_quote(hv);
            buf_fmt(&cmd, " -H %s", qv);
            free(hv); free(qv);
        }
        if (headers) {
            for (size_t i = 0; i < headers->cap; ++i) {
                if (!headers->entries[i].key) continue;
                const char *val = (const char *)headers->entries[i].val;
                char *hv = xfmt("%s: %s", headers->entries[i].key, val ? val : "");
                char *qv = musicStats_shell_quote(hv);
                buf_fmt(&cmd, " -H %s", qv);
                free(hv); free(qv);
            }
        }
        buf_fmt(&cmd, " -- %s 2> %s", q_url, q_err);
        free(q_url); free(q_body); free(q_hdr); free(q_err);

        FILE *pipe = popen(cmd.data, "r");
        free(cmd.data);
        if (!pipe) {
            unlink(body_path); unlink(hdr_path); unlink(err_path);
            free(body_path); free(hdr_path); free(err_path);
            if (err) *err = xfmt("could not run curl: %s", strerror(errno));
            free(last_err);
            return false;
        }
        char status_text[64] = {0};
        size_t got = fread(status_text, 1, sizeof(status_text) - 1, pipe);
        status_text[got] = '\0';
        int exit_status = pclose(pipe);
        int code = atoi(status_text);
        if (exit_status != 0) {
            char *cerr = read_curl_error(err_path, exit_status);
            unlink(body_path); unlink(hdr_path); unlink(err_path);
            free(body_path); free(hdr_path); free(err_path);
            free(last_err);
            last_err = xfmt("GET %s failed: %s", url, cerr);
            free(cerr);
            if (status_out) *status_out = 0;
            continue;
        }
        size_t body_len = 0;
        char *hdr_data = read_file_limited(hdr_path, 1 << 20, NULL);
        char *body_data = read_file_limited(body_path, T_MAX_RESPONSE, &body_len);
        unlink(body_path); unlink(hdr_path); unlink(err_path);
        free(body_path); free(hdr_path); free(err_path);
        StringMap rh = {0};
        parse_header_block(hdr_data, &rh, &retry_after);
        free(hdr_data);
        copy_header_map(resp_headers, &rh);
        free_header_map(&rh);
        if (status_out) *status_out = code;
        bool ok_status = code >= 200 && code < 300;
        if (ok_status) {
            if (body) buf_append(body, body_data ? body_data : "", body_len);
            free(body_data);
            free(last_err);
            if (err) *err = NULL;
            return true;
        }
        if (body) buf_append(body, body_data ? body_data : "", body_len);
        char *api_err = api_error_message(code, body_data ? body_data : "", body_len);
        free(body_data);
        if (!retryable_status(code) || attempt == attempts - 1) {
            free(last_err);
            if (err) *err = api_err; else free(api_err);
            return false;
        }
        free(last_err);
        last_err = api_err;
    }
    if (err) *err = xfmt("GET %s failed after %d attempts: %s", url, attempts, last_err ? last_err : "unknown error");
    else free(last_err);
    return false;
}

bool musicStats_http_get(MusicStatsHttp *hc, const char *url, const char *accept, const StringMap *headers,
                   const char *user_agent, bool retry, Buffer *body, int *status, StringMap *resp_headers, char **err)
{
    return http_get_inner(hc, url, accept, headers, user_agent, retry ? 4 : 1, body, status, resp_headers, err);
}

static bool http_write_inner(const char *method, MusicStatsHttp *hc, const char *url, const char *body_json, const StringMap *headers,
                             Buffer *resp, int *status_out, StringMap *resp_headers, bool retry_rate_limit, char **err)
{
    double timeout = (hc && hc->timeout_secs > 0) ? hc->timeout_secs : 30.0;
    double retry_after = 0;
    char *last_err = NULL;
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (attempt > 0) {
            double delay = (double)(1 << (attempt - 1));
            if (retry_after > 0) delay = retry_after;
            if (delay > 15.0) delay = 15.0;
            musicStats_sleep_seconds(delay);
        }
        retry_after = 0;
        char *body_path = xfmt("/tmp/musicStats-post-XXXXXX");
        int fd = mkstemp(body_path);
        if (fd < 0) { free(body_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        if (body_json) {
            FILE *f = fopen(body_path, "wb");
            if (f) { fwrite(body_json, 1, strlen(body_json), f); fclose(f); }
        }
        char *resp_path = xfmt("/tmp/musicStats-resp-XXXXXX");
        fd = mkstemp(resp_path);
        if (fd < 0) { unlink(body_path); free(body_path); free(resp_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        char *hdr_path = xfmt("/tmp/musicStats-phdr-XXXXXX");
        fd = mkstemp(hdr_path);
        if (fd < 0) { unlink(body_path); unlink(resp_path); free(body_path); free(resp_path); free(hdr_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        char *err_path = xfmt("/tmp/musicStats-pcurl-XXXXXX");
        fd = mkstemp(err_path);
        if (fd < 0) { unlink(body_path); unlink(resp_path); unlink(hdr_path); free(body_path); free(resp_path); free(hdr_path); free(err_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        Buffer cmd = {0};
        buf_fmt(&cmd, "curl -sS -L -X %s --max-time %.3f -A %s -D %s -o %s -w '%%{http_code}'",
                method, timeout, musicStats_shell_quote(T_UA), musicStats_shell_quote(hdr_path), musicStats_shell_quote(resp_path));
        if (body_json) {
            char *data_arg = xfmt("@%s", body_path);
            buf_fmt(&cmd, " --data-binary %s -H %s", musicStats_shell_quote(data_arg), musicStats_shell_quote("Content-Type: application/json"));
            free(data_arg);
        }
        buf_fmt(&cmd, " -H %s", musicStats_shell_quote("Accept: application/json"));
        if (headers) {
            for (size_t i = 0; i < headers->cap; ++i) {
                if (!headers->entries[i].key) continue;
                char *hv = xfmt("%s: %s", headers->entries[i].key, (const char *)headers->entries[i].val);
                buf_fmt(&cmd, " -H %s", musicStats_shell_quote(hv));
                free(hv);
            }
        }
        char *q_err = musicStats_shell_quote(err_path);
        buf_fmt(&cmd, " -- %s 2> %s", musicStats_shell_quote(url), q_err);
        free(q_err);
        FILE *pipe = popen(cmd.data, "r");
        free(cmd.data);
        if (!pipe) {
            unlink(body_path); unlink(resp_path); unlink(hdr_path); unlink(err_path);
            free(body_path); free(resp_path); free(hdr_path); free(err_path);
            if (err) *err = xfmt("could not run curl: %s", strerror(errno));
            free(last_err);
            return false;
        }
        char status_text[64] = {0};
        size_t got = fread(status_text, 1, sizeof(status_text) - 1, pipe);
        status_text[got] = '\0';
        int exit_status = pclose(pipe);
        int code = atoi(status_text);
        if (exit_status != 0) {
            char *cerr = read_curl_error(err_path, exit_status);
            unlink(body_path); unlink(resp_path); unlink(hdr_path); unlink(err_path);
            free(body_path); free(resp_path); free(hdr_path); free(err_path);
            free(last_err);
            last_err = xfmt("%s %s failed: %s", method, url, cerr);
            free(cerr);
            continue;
        }
        size_t rlen = 0;
        char *rdata = read_file_limited(resp_path, T_MAX_RESPONSE, &rlen);
        char *hdata = read_file_limited(hdr_path, 1 << 20, NULL);
        unlink(body_path); unlink(resp_path); unlink(hdr_path); unlink(err_path);
        free(body_path); free(resp_path); free(hdr_path); free(err_path);
        StringMap rh = {0};
        parse_header_block(hdata, &rh, &retry_after);
        free(hdata);
        if (status_out) *status_out = code;
        if (code >= 200 && code < 300) {
            copy_header_map(resp_headers, &rh);
            free_header_map(&rh);
            if (resp) { buf_append(resp, rdata ? rdata : "", rlen); }
            free(rdata); free(last_err);
            if (err) *err = NULL;
            return true;
        }
        char *api_err = api_error_message(code, rdata ? rdata : "", rlen);
        free(rdata);
        bool retry = retryable_status(code) && attempt < 3 && (code != 429 || retry_rate_limit);
        if (!retry) {
            copy_header_map(resp_headers, &rh);
            free_header_map(&rh);
            free(last_err);
            if (err) *err = api_err; else free(api_err);
            return false;
        }
        free_header_map(&rh);
        free(last_err);
        last_err = api_err;
    }
    if (err) *err = xfmt("%s %s failed after 4 attempts: %s", method, url, last_err ? last_err : "unknown error");
    else free(last_err);
    return false;
}

bool musicStats_http_post(MusicStatsHttp *hc, const char *url, const char *body_json, const StringMap *headers,
                    Buffer *resp, int *status_out, StringMap *resp_headers, bool retry_rate_limit, char **err)
{
    return http_write_inner("POST", hc, url, body_json, headers, resp, status_out, resp_headers, retry_rate_limit, err);
}

bool musicStats_http_delete(MusicStatsHttp *hc, const char *url, const StringMap *headers,
                      Buffer *resp, int *status_out, StringMap *resp_headers, bool retry_rate_limit, char **err)
{
    return http_write_inner("DELETE", hc, url, NULL, headers, resp, status_out, resp_headers, retry_rate_limit, err);
}

bool musicStats_get_json(MusicStatsHttp *hc, const char *url, const char *accept, const StringMap *headers, JVal **out, char **err)
{
    Buffer body = {0};
    char *e = NULL;
    if (!musicStats_http_get(hc, url, accept ? accept : "application/json", headers, T_UA, true, &body, NULL, NULL, &e)) {
        if (err) *err = e; else free(e);
        free(body.data);
        return false;
    }
    char *jerr = NULL;
    JVal *root = json_parse(body.data ? body.data : "", body.len, &jerr);
    if (!root) {
        if (err) *err = xfmt("decode %s: %s", url, jerr ? jerr : "parse error");
        free(jerr); free(body.data);
        return false;
    }
    free(body.data);
    *out = root;
    return true;
}

bool musicStats_get_json_headers(MusicStatsHttp *hc, const char *url, const StringMap *headers, JVal **out, char **err)
{
    return musicStats_get_json(hc, url, "application/json", headers, out, err);
}

bool musicStats_get_json_no_retry(MusicStatsHttp *hc, const char *url, JVal **out, int *status, StringMap *rh, char **err)
{
    Buffer body = {0};
    int code = 0;
    StringMap headers = {0};
    char *e = NULL;
    bool ok = musicStats_http_get(hc, url, "application/json", NULL, T_UA, false, &body, &code, &headers, &e);
    if (rh) *rh = headers;
    else {
        for (size_t i = 0; i < headers.cap; ++i) if (headers.entries[i].key) { free(headers.entries[i].key); if (headers.entries[i].val) free(headers.entries[i].val); }
        free(headers.entries);
    }
    if (status) *status = code;
    if (!ok) {
        if (err) *err = e; else free(e);
        free(body.data);
        return false;
    }
    char *jerr = NULL;
    JVal *root = json_parse(body.data ? body.data : "", body.len, &jerr);
    free(body.data);
    free(e);
    if (!root) {
        if (err) *err = xfmt("decode %s: %s", url, jerr ? jerr : "parse error");
        free(jerr);
        return false;
    }
    free(jerr);
    *out = root;
    return true;
}
