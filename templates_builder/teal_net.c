#define _GNU_SOURCE
#include "teal.h"
#include <sys/types.h>
#include <sys/wait.h>
#include <dirent.h>

#define T_MAX_RESPONSE (16u << 20)
#define T_UA "tealstats/0.5.0"
#define T_BROWSER_UA "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"

static void sleep_seconds(double seconds)
{
    if (seconds <= 0) return;
    struct timespec ts;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

static char *shell_quote(const char *s)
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
        teal_json_free(root);
        if (out) return out;
    }
    char *snip = body_snippet(body ? body : "", len);
    char *out = xfmt("HTTP %d: %s", status, snip);
    free(snip);
    return out;
}

static bool http_get_inner(TealHttp *hc, const char *url, const char *accept, const StringMap *headers,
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
            sleep_seconds(delay);
        }
        retry_after = 0;
        char *body_path = xfmt("/tmp/tealstats-body-XXXXXX");
        int fd = mkstemp(body_path);
        if (fd < 0) { free(body_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        char *hdr_path = xfmt("/tmp/tealstats-hdr-XXXXXX");
        fd = mkstemp(hdr_path);
        if (fd < 0) { unlink(body_path); free(body_path); free(hdr_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        char *q_url = shell_quote(url);
        char *q_body = shell_quote(body_path);
        char *q_hdr = shell_quote(hdr_path);
        Buffer cmd = {0};
        buf_fmt(&cmd, "curl -sS -L --max-time %.3f -A %s -D %s -o %s -w '%%{http_code}'",
                timeout, shell_quote(user_agent && *user_agent ? user_agent : T_UA), q_hdr, q_body);
        if (accept && *accept) {
            char *hv = xfmt("Accept: %s", accept);
            char *qv = shell_quote(hv);
            buf_fmt(&cmd, " -H %s", qv);
            free(hv); free(qv);
        }
        if (headers) {
            for (size_t i = 0; i < headers->cap; ++i) {
                if (!headers->entries[i].key) continue;
                const char *val = (const char *)headers->entries[i].val;
                char *hv = xfmt("%s: %s", headers->entries[i].key, val ? val : "");
                char *qv = shell_quote(hv);
                buf_fmt(&cmd, " -H %s", qv);
                free(hv); free(qv);
            }
        }
        buf_fmt(&cmd, " -- %s", q_url);
        free(q_url); free(q_body); free(q_hdr);

        FILE *pipe = popen(cmd.data, "r");
        free(cmd.data);
        if (!pipe) {
            unlink(body_path); unlink(hdr_path);
            free(body_path); free(hdr_path);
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
            unlink(body_path); unlink(hdr_path);
            free(body_path); free(hdr_path);
            free(last_err);
            last_err = xfmt("GET %s failed: curl exit %d", url, exit_status);
            if (status_out) *status_out = 0;
            continue;
        }
        size_t body_len = 0;
        char *hdr_data = read_file_limited(hdr_path, 1 << 20, NULL);
        char *body_data = read_file_limited(body_path, T_MAX_RESPONSE, &body_len);
        unlink(body_path); unlink(hdr_path);
        free(body_path); free(hdr_path);
        StringMap rh = {0};
        parse_header_block(hdr_data, &rh, &retry_after);
        free(hdr_data);
        if (resp_headers) {
            for (size_t i = 0; i < rh.cap; ++i) {
                if (rh.entries[i].key) map_set_cstr(resp_headers, rh.entries[i].key, (const char *)rh.entries[i].val);
            }
        }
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

bool teal_http_get(TealHttp *hc, const char *url, const char *accept, const StringMap *headers,
                   const char *user_agent, bool retry, Buffer *body, int *status, StringMap *resp_headers, char **err)
{
    return http_get_inner(hc, url, accept, headers, user_agent, retry ? 4 : 1, body, status, resp_headers, err);
}

bool teal_http_post(TealHttp *hc, const char *url, const char *body_json, const StringMap *headers,
                    Buffer *resp, int *status_out, char **err)
{
    double timeout = (hc && hc->timeout_secs > 0) ? hc->timeout_secs : 30.0;
    double retry_after = 0;
    char *last_err = NULL;
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (attempt > 0) {
            double delay = (double)(1 << (attempt - 1));
            if (retry_after > 0) delay = retry_after;
            if (delay > 15.0) delay = 15.0;
            sleep_seconds(delay);
        }
        retry_after = 0;
        char *body_path = xfmt("/tmp/tealstats-post-XXXXXX");
        int fd = mkstemp(body_path);
        if (fd < 0) { free(body_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        if (body_json) {
            FILE *f = fopen(body_path, "wb");
            if (f) { fwrite(body_json, 1, strlen(body_json), f); fclose(f); }
        }
        char *resp_path = xfmt("/tmp/tealstats-resp-XXXXXX");
        fd = mkstemp(resp_path);
        if (fd < 0) { unlink(body_path); free(body_path); free(resp_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        char *hdr_path = xfmt("/tmp/tealstats-phdr-XXXXXX");
        fd = mkstemp(hdr_path);
        if (fd < 0) { unlink(body_path); unlink(resp_path); free(body_path); free(resp_path); free(hdr_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        Buffer cmd = {0};
        buf_fmt(&cmd, "curl -sS -L -X POST --max-time %.3f -A %s -D %s -o %s -w '%%{http_code}'",
                timeout, shell_quote(T_UA), shell_quote(hdr_path), shell_quote(resp_path));
        if (body_json) {
            char *data_arg = xfmt("@%s", body_path);
            buf_fmt(&cmd, " --data-binary %s -H %s", shell_quote(data_arg), shell_quote("Content-Type: application/json"));
            free(data_arg);
        }
        buf_fmt(&cmd, " -H %s", shell_quote("Accept: application/json"));
        if (headers) {
            for (size_t i = 0; i < headers->cap; ++i) {
                if (!headers->entries[i].key) continue;
                char *hv = xfmt("%s: %s", headers->entries[i].key, (const char *)headers->entries[i].val);
                buf_fmt(&cmd, " -H %s", shell_quote(hv));
                free(hv);
            }
        }
        buf_fmt(&cmd, " -- %s", shell_quote(url));
        FILE *pipe = popen(cmd.data, "r");
        free(cmd.data);
        if (!pipe) {
            unlink(body_path); unlink(resp_path); unlink(hdr_path);
            free(body_path); free(resp_path); free(hdr_path);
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
            unlink(body_path); unlink(resp_path); unlink(hdr_path);
            free(body_path); free(resp_path); free(hdr_path);
            free(last_err);
            last_err = xfmt("POST %s failed: curl exit %d", url, exit_status);
            continue;
        }
        size_t rlen = 0;
        char *rdata = read_file_limited(resp_path, T_MAX_RESPONSE, &rlen);
        char *hdata = read_file_limited(hdr_path, 1 << 20, NULL);
        unlink(body_path); unlink(resp_path); unlink(hdr_path);
        free(body_path); free(resp_path); free(hdr_path);
        StringMap rh = {0};
        parse_header_block(hdata, &rh, &retry_after);
        free(hdata);
        if (status_out) *status_out = code;
        if (code >= 200 && code < 300) {
            if (resp) { buf_append(resp, rdata ? rdata : "", rlen); }
            free(rdata); free(last_err);
            if (err) *err = NULL;
            return true;
        }
        char *api_err = api_error_message(code, rdata ? rdata : "", rlen);
        free(rdata);
        if (!retryable_status(code) || attempt == 3) {
            free(last_err);
            if (err) *err = api_err; else free(api_err);
            return false;
        }
        free(last_err);
        last_err = api_err;
    }
    if (err) *err = xfmt("POST %s failed after 4 attempts: %s", url, last_err ? last_err : "unknown error");
    else free(last_err);
    return false;
}

bool teal_get_json(TealHttp *hc, const char *url, const char *accept, const StringMap *headers, JVal **out, char **err)
{
    Buffer body = {0};
    char *e = NULL;
    if (!teal_http_get(hc, url, accept ? accept : "application/json", headers, T_UA, true, &body, NULL, NULL, &e)) {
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

bool teal_get_json_headers(TealHttp *hc, const char *url, const StringMap *headers, JVal **out, char **err)
{
    return teal_get_json(hc, url, "application/json", headers, out, err);
}

bool teal_get_json_no_retry(TealHttp *hc, const char *url, JVal **out, int *status, StringMap *rh, char **err)
{
    Buffer body = {0};
    int code = 0;
    StringMap headers = {0};
    char *e = NULL;
    bool ok = teal_http_get(hc, url, "application/json", NULL, T_UA, false, &body, &code, &headers, &e);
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

/* Identity */
void teal_parse_at_uri(const char *raw, char **repo, char **collection, char **err)
{
    *repo = NULL; *collection = NULL;
    char *t = trim_dup(raw ? raw : "");
    if (!starts_with(t, "at://")) {
        if (err) *err = xfmt("invalid AT-URI %q: must start with at://", t);
        free(t);
        return;
    }
    const char *rest = t + 5;
    const char *slash = strchr(rest, '/');
    if (!slash) {
        if (err) *err = xfmt("invalid AT-URI %q: expected at://repo/collection", t);
        free(t);
        return;
    }
    char *r = xstrndup(rest, (size_t)(slash - rest));
    char *rt = trim_dup(r); free(r);
    const char *rest2 = slash + 1;
    const char *slash2 = strchr(rest2, '/');
    char *c = slash2 ? xstrndup(rest2, (size_t)(slash2 - rest2)) : xstrdup(rest2);
    char *ct = trim_dup(c); free(c);
    if (!*rt || !*ct) {
        if (err) *err = xfmt("invalid AT-URI %q: expected at://repo/collection", t);
        free(t); free(rt); free(ct);
        return;
    }
    *repo = rt; *collection = ct;
    free(t);
}

static bool resolve_handle(TealHttp *hc, const char *handle, char **did, char **err)
{
    const char *bases[2] = {
        "https://public.api.bsky.app/xrpc/com.atproto.identity.resolveHandle",
        "https://bsky.social/xrpc/com.atproto.identity.resolveHandle"
    };
    char *last = NULL;
    for (int i = 0; i < 2; ++i) {
        char *q = url_query_escape(handle);
        char *u = xfmt("%s?handle=%s", bases[i], q);
        free(q);
        JVal *root = NULL;
        char *e = NULL;
        if (!teal_get_json(hc, u, NULL, NULL, &root, &e)) { free(u); free(last); last = e; continue; }
        const char *d = j_str(root, "did");
        if (starts_with(d, "did:")) { *did = xstrdup(d); teal_json_free(root); free(u); free(last); return true; }
        free(last);
        last = xfmt("unexpected DID %q", d);
        teal_json_free(root);
        free(u);
    }
    if (err) *err = xfmt("resolve handle %q: %s", handle, last ? last : "unknown error");
    free(last);
    return false;
}

static bool fetch_did_document(TealHttp *hc, const char *did, JVal **out, char **err)
{
    char *u = NULL;
    if (starts_with(did, "did:plc:")) {
        char *esc = url_path_escape(did);
        u = xfmt("https://plc.directory/%s", esc);
        free(esc);
    } else if (starts_with(did, "did:web:")) {
        const char *host = did + 8;
        if (!*host || strpbrk(host, "/?#")) {
            if (err) *err = xfmt("unsupported did:web identifier %q", did);
            return false;
        }
        u = xfmt("https://%s/.well-known/did.json", host);
    } else {
        if (err) *err = xfmt("unsupported DID method in %q", did);
        return false;
    }
    char *e = NULL;
    bool ok = teal_get_json(hc, u, NULL, NULL, out, &e);
    free(u);
    if (!ok) { if (err) *err = e; else free(e); return false; }
    return true;
}

static char *find_pds(const JVal *doc)
{
    const JVal *services = j_get(doc, "service");
    for (size_t i = 0; i < j_len(services); ++i) {
        const JVal *svc = j_at(services, i);
        const char *id = j_str(svc, "id");
        const char *type = j_str(svc, "type");
        const char *endpoint = j_str(svc, "serviceEndpoint");
        if ((ends_with(id, "#atproto_pds") || strcmp(type, "AtprotoPersonalDataServer") == 0) && endpoint[0]) {
            return xstrdup(endpoint);
        }
    }
    return xstrdup("");
}

bool teal_resolve_identity(TealHttp *hc, const char *repo, const char *pds_override,
                           char **did_out, char **handle_out, char **pds_out, char **err)
{
    char *repo_trim = trim_dup(repo ? repo : "");
    char *r = repo_trim[0] == '@' ? xstrdup(repo_trim + 1) : xstrdup(repo_trim);
    free(repo_trim);
    if (!*r) { free(r); if (err) *err = xstrdup("empty repo"); return false; }
    char *pds_ov = trim_right_slashes(pds_override ? pds_override : "");
    char *did = NULL, *handle = xstrdup("");
    if (starts_with(r, "did:")) {
        did = xstrdup(r);
    } else {
        free(handle); handle = xstrdup(r);
        char *e = NULL;
        if (!resolve_handle(hc, handle, &did, &e)) { free(r); free(handle); if (err) *err = e; else free(e); return false; }
    }
    free(r);
    JVal *doc = NULL;
    char *doc_err = NULL;
    if (!fetch_did_document(hc, did, &doc, &doc_err)) {
        if (!*pds_ov) {
            if (err) *err = xfmt("resolve DID document for %s: %s", did, doc_err ? doc_err : "error");
            free(did); free(handle); free(pds_ov); free(doc_err);
            return false;
        }
        if (did_out) *did_out = did; else free(did);
        if (handle_out) *handle_out = handle; else free(handle);
        if (pds_out) *pds_out = pds_ov; else free(pds_ov);
        free(doc_err);
        return true;
    }
    if (!*handle) {
        const JVal *aka = j_get(doc, "alsoKnownAs");
        for (size_t i = 0; i < j_len(aka); ++i) {
            const char *s = j_string_value(j_at(aka, i));
            if (s && starts_with(s, "at://")) { free(handle); handle = xstrdup(s + 5); break; }
        }
    }
    char *pds = *pds_ov ? xstrdup(pds_ov) : find_pds(doc);
    teal_json_free(doc);
    if (!*pds) {
        if (err) *err = xfmt("DID document for %s has no atproto PDS service", did);
        free(did); free(handle); free(pds); free(pds_ov); free(doc_err);
        return false;
    }
    char *clean_pds = trim_right_slashes(pds);
    free(pds);
    free(pds_ov);
    free(doc_err);
    if (did_out) *did_out = did; else free(did);
    if (handle_out) *handle_out = handle; else free(handle);
    if (pds_out) *pds_out = clean_pds; else free(clean_pds);
    return true;
}

/* Play fetching */
static char *clean_artists_join(const JVal *artists, StrVec *names_out)
{
    if (artists && artists->type == J_ARRAY) {
        StringMap seen = {0};
        for (size_t i = 0; i < artists->len; ++i) {
            const JVal *a = j_at(artists, i);
            const char *name_raw = j_str(a, "artistName");
            char *name = clean_space(name_raw);
            if (!*name) { free(name); continue; }
            char *low = t_lower_utf8(name);
            if (!map_has(&seen, low)) { map_set_bool(&seen, low, true); VEC_APPEND(*names_out, name); }
            else free(name);
            free(low);
        }
    }
    if (names_out->count == 0) VEC_APPEND(*names_out, xstrdup("Unknown artist"));
    StrVec *v = names_out;
    char *out;
    if (v->count == 0) out = xstrdup("Unknown artist");
    else if (v->count == 1) out = xstrdup(v->items[0]);
    else if (v->count == 2) out = xfmt("%s & %s", v->items[0], v->items[1]);
    else {
        Buffer b = {0};
        for (size_t i = 0; i + 1 < v->count; ++i) {
            if (i) buf_cstr(&b, ", ");
            buf_cstr(&b, v->items[i]);
        }
        buf_fmt(&b, " & %s", v->items[v->count - 1]);
        out = b.data ? b.data : xstrdup("");
    }
    return out;
}

void teal_stable_sort_plays(PlayVec *v);

bool teal_fetch_plays(TealHttp *hc, const char *pds, const char *repo, const char *collection,
                      int max_records, bool quiet, StringMap *stop_at,
                      PlayVec **plays_out, int *skipped_out, int *invalid_out, char **err)
{
    char *base = xfmt("%s/xrpc/com.atproto.repo.listRecords", trim_right_slashes(pds));
    PlayVec *plays = xcalloc(1, sizeof(PlayVec));
    int skipped = 0, invalid = 0;
    StringMap seen = {0};
    char *cursor = xstrdup("");
    bool done = false;
    for (int page = 0; !done; ++page) {
        char *q_repo = url_query_escape(repo);
        char *q_coll = url_query_escape(collection);
        Buffer u = {0};
        buf_fmt(&u, "%s?repo=%s&collection=%s&limit=%d", base, q_repo, q_coll, TEAL_RECORDS_PER_PAGE);
        if (*cursor) { char *qcur = url_query_escape(cursor); buf_fmt(&u, "&cursor=%s", qcur); free(qcur); }
        free(q_repo); free(q_coll);
        JVal *root = NULL;
        char *e = NULL;
        if (!teal_get_json(hc, u.data, NULL, NULL, &root, &e)) {
            if (err) *err = e; else free(e);
            free(u.data); free(base); free(cursor);
            return false;
        }
        free(u.data);
        const JVal *records = j_get(root, "records");
        size_t nrec = j_len(records);
        if (nrec == 0) { teal_json_free(root); break; }
        for (size_t i = 0; i < nrec; ++i) {
            const JVal *rec = j_at(records, i);
            const char *uri = j_str(rec, "uri");
            bool stop = false;
            if (uri[0]) {
                if (stop_at && map_has(stop_at, uri)) {
                    if (!quiet) fprintf(stderr, "incremental fetch: reached cached record after %zu new records\n", plays->count);
                    stop = true;
                } else if (map_has(&seen, uri)) {
                    continue;
                } else {
                    map_set_bool(&seen, uri, true);
                }
            }
            if (stop) { done = true; break; }
            const JVal *val = j_get(rec, "value");
            if (!val || val->type != J_OBJECT) { skipped++; continue; }
            const char *pt = j_str(val, "playedTime");
            char *pt_trim = trim_dup(pt);
            Time played = {0};
            bool ok_time = parse_time_rfc3339(pt_trim, &played);
            free(pt_trim);
            if (!ok_time) { skipped++; continue; }
            double duration = j_num(val, "duration", 0);
            if (duration <= 0 || duration > 86400) { invalid++; duration = 0; }
            Play p = {0};
            p.URI = xstrdup(uri);
            p.ArtistCredit = clean_artists_join(j_get(val, "artists"), &p.ArtistNames);
            char *track = clean_space(j_str(val, "trackName"));
            if (!*track) { free(track); track = xstrdup("(untitled)"); }
            p.Track = track;
            char *release = clean_space(j_str(val, "releaseName"));
            p.Release = release;
            p.Album = *release ? xstrdup(release) : xfmt("%s (single)", track);
            char *client = clean_space(j_str(val, "submissionClientAgent"));
            if (!*client) { free(client); client = xstrdup("Unknown client"); }
            p.Client = client;
            p.Duration = duration;
            p.Played = played;
            char *lt = t_lower_utf8(track);
            char *la = t_lower_utf8(p.ArtistCredit);
            char *lal = t_lower_utf8(p.Album);
            p.TrackKey = xfmt("%s\x01%s", lt, la);
            p.AlbumKey = xfmt("%s\x01%s", lal, la);
            free(lt); free(la); free(lal);
            VEC_APPEND(*plays, p);
            if (max_records > 0 && (int)plays->count >= max_records) { done = true; break; }
        }
        if (!quiet && (page % 5 == 0 || nrec < TEAL_RECORDS_PER_PAGE)) {
            fprintf(stderr, "fetched %zu records...\n", plays->count);
        }
        if (max_records > 0 && (int)plays->count >= max_records) break;
        const char *next = j_str(root, "cursor");
        if (!*next || strcmp(next, cursor) == 0) { done = true; }
        else { free(cursor); cursor = xstrdup(next); }
        teal_json_free(root);
    }
    free(base); free(cursor);
    teal_stable_sort_plays(plays);
    *plays_out = plays;
    if (skipped_out) *skipped_out = skipped;
    if (invalid_out) *invalid_out = invalid;
    return true;
}

void teal_stable_sort_plays(PlayVec *v)
{
    if (v->count < 2) return;
    Play *tmp = xcalloc(v->count, sizeof(Play));
    for (size_t width = 1; width < v->count; width *= 2) {
        for (size_t left = 0; left < v->count; left += 2 * width) {
            size_t mid = left + width < v->count ? left + width : v->count;
            size_t right = left + 2 * width < v->count ? left + 2 * width : v->count;
            size_t i = left, j = mid, k = left;
            while (i < mid && j < right) {
                if (time_less(v->items[j].Played, v->items[i].Played)) tmp[k++] = v->items[j++];
                else tmp[k++] = v->items[i++];
            }
            while (i < mid) tmp[k++] = v->items[i++];
            while (j < right) tmp[k++] = v->items[j++];
        }
        memcpy(v->items, tmp, v->count * sizeof(Play));
    }
    free(tmp);
}

bool teal_fetch_toolkit_use(TealHttp *hc, const char *pds, const char *repo, bool quiet,
                            ToolkitUseInfo *info, char **err)
{
    info->Mode = xstrdup("");
    info->RecordsImported = 0;
    char *base = xfmt("%s/xrpc/com.atproto.repo.listRecords", trim_right_slashes(pds));
    char *cursor = xstrdup("");
    int raw_count = 0;
    char *newest = xstrdup("");
    while (true) {
        char *q_repo = url_query_escape(repo);
        Buffer u = {0};
        buf_fmt(&u, "%s?repo=%s&collection=%s&limit=100", base, q_repo, TEAL_TOOLKIT_USE_COLL);
        free(q_repo);
        if (*cursor) { char *qc = url_query_escape(cursor); buf_fmt(&u, "&cursor=%s", qc); free(qc); }
        Buffer body = {0};
        int status = 0;
        char *e = NULL;
        bool ok = teal_http_get(hc, u.data, "application/json", NULL, T_UA, false, &body, &status, NULL, &e);
        free(u.data);
        if (!ok) {
            if (status == 400 || status == 404) { free(e); free(body.data); break; }
            if (err) *err = e; else free(e);
            free(body.data); free(base); free(cursor); free(newest);
            return false;
        }
        free(e);
        char *jerr = NULL;
        JVal *root = json_parse(body.data ? body.data : "", body.len, &jerr);
        free(body.data);
        if (!root) { free(jerr); break; }
        const JVal *records = j_get(root, "records");
        size_t nrec = j_len(records);
        for (size_t i = 0; i < nrec; ++i) {
            const JVal *rec = j_at(records, i);
            const JVal *val = j_get(rec, "value");
            const JVal *tool = j_get(val, "tool");
            if (!tool) continue;
            raw_count++;
            char *mode_t = clean_space(j_str(tool, "mode"));
            if (*mode_t) {
                const char *created = j_str(val, "createdAt");
                if (strcmp(created, newest) >= 0) {
                    free(newest); newest = xstrdup(created);
                    free(info->Mode); info->Mode = xstrdup(mode_t);
                    info->RecordsImported = (int)j_int(tool, "recordsImported", 0);
                }
            }
            free(mode_t);
        }
        const char *next = j_str(root, "cursor");
        bool stop = !*next || strcmp(next, cursor) == 0 || nrec == 0;
        if (!stop) { free(cursor); cursor = xstrdup(next); }
        teal_json_free(root);
        if (stop) break;
    }
    if (!quiet && raw_count > 0) {
        fprintf(stderr, "toolkit.use: mode=%s imported=%d records=%d\n", info->Mode, info->RecordsImported, raw_count);
    }
    free(base); free(cursor); free(newest);
    return true;
}

RockskyVec *teal_fetch_rocksky(TealHttp *hc, const char *pds, const char *repo, bool quiet, char **err)
{
    RockskyVec *out = xcalloc(1, sizeof(RockskyVec));
    char *base = xfmt("%s/xrpc/com.atproto.repo.listRecords", trim_right_slashes(pds));
    char *cursor = xstrdup("");
    while (true) {
        char *q_repo = url_query_escape(repo);
        Buffer u = {0};
        buf_fmt(&u, "%s?repo=%s&collection=%s&limit=100", base, q_repo, TEAL_ROCKSKY_SCROBBLE_COLL);
        free(q_repo);
        if (*cursor) { char *qc = url_query_escape(cursor); buf_fmt(&u, "&cursor=%s", qc); free(qc); }
        Buffer body = {0};
        int status = 0;
        char *e = NULL;
        bool ok = teal_http_get(hc, u.data, "application/json", NULL, T_UA, false, &body, &status, NULL, &e);
        if (!ok) {
            if (status == 400 || status == 404) { free(e); free(body.data); free(u.data); break; }
            if (err) *err = e; else free(e);
            free(body.data); free(u.data); free(base); free(cursor);
            return out;
        }
        free(e);
        char *jerr = NULL;
        JVal *root = json_parse(body.data ? body.data : "", body.len, &jerr);
        free(body.data); free(u.data);
        if (!root) { free(jerr); break; }
        const JVal *records = j_get(root, "records");
        size_t nrec = j_len(records);
        for (size_t i = 0; i < nrec; ++i) {
            const JVal *rec = j_at(records, i);
            const JVal *val = j_get(rec, "value");
            RockskyScrobble sc = {0};
            sc.URI = xstrdup(j_str(rec, "uri"));
            sc.Album = xstrdup(j_str(val, "album"));
            sc.Title = xstrdup(j_str(val, "title"));
            sc.Artist = xstrdup(j_str(val, "artist"));
            sc.Duration = j_num(val, "duration", 0);
            sc.CreatedAt = xstrdup(j_str(val, "createdAt"));
            sc.AlbumArtist = xstrdup(j_str(val, "albumArtist"));
            VEC_APPEND(*out, sc);
            if (!quiet && out->count > 0 && out->count % 500 == 0) {
                fprintf(stderr, "rocksky.scrobble: fetched %zu...\n", out->count);
            }
        }
        const char *next = j_str(root, "cursor");
        bool stop = !*next || strcmp(next, cursor) == 0 || nrec == 0;
        if (!stop) { free(cursor); cursor = xstrdup(next); }
        teal_json_free(root);
        if (stop) break;
    }
    if (!quiet) fprintf(stderr, "rocksky.scrobble: %zu records\n", out->count);
    free(base); free(cursor);
    return out;
}

void teal_mark_imported_plays(PlayVec *plays, const RockskyVec *scrobbles, const char *mode)
{
    if (!scrobbles || scrobbles->count == 0 || !mode || !*mode) return;
    StringMap idx = {0};
    for (size_t i = 0; i < scrobbles->count; ++i) {
        RockskyScrobble *sc = &scrobbles->items[i];
        char *t = t_norm_match(sc->Title);
        if (!*t) { free(t); continue; }
        const char *artist_candidates[2] = {sc->Artist, sc->AlbumArtist};
        for (int k = 0; k < 2; ++k) {
            char *a = t_norm_match(artist_candidates[k]);
            if (*a) { char *key = xfmt("%s\x01%s", t, a); map_set(&idx, key, sc); free(key); }
            free(a);
        }
        free(t);
    }
    for (size_t i = 0; i < plays->count; ++i) {
        Play *p = &plays->items[i];
        char *t = t_norm_match(p->Track);
        if (!*t) { free(t); continue; }
        RockskyScrobble *found = NULL;
        char *a = t_norm_match(p->ArtistCredit);
        char *key = xfmt("%s\x01%s", t, a); found = map_get(&idx, key); free(key); free(a);
        for (size_t j = 0; !found && j < p->ArtistNames.count; ++j) {
            a = t_norm_match(p->ArtistNames.items[j]);
            key = xfmt("%s\x01%s", t, a); found = map_get(&idx, key); free(key); free(a);
        }
        if (!found) { free(t); continue; }
        free(t);
        free(p->Source); p->Source = xstrdup(mode);
        if (p->Duration <= 0 && found->Duration > 0) p->Duration = found->Duration;
    }
}

/* yt-dlp enrichment */
static bool yt_dlp_lookup(const char *track, const char *artist, YtMeta *out, char **err)
{
    char *query = xfmt("ytsearch1:%s %s", track, artist);
    char *qq = shell_quote(query);
    char *cmd = xfmt("yt-dlp --no-playlist --skip-download --dump-json --no-warnings %s 2>/dev/null", qq);
    free(qq);
    FILE *pipe = popen(cmd, "r");
    free(cmd); free(query);
    if (!pipe) { if (err) *err = xstrdup("yt-dlp not found"); return false; }
    Buffer outb = {0};
    char chunk[8192]; size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), pipe)) > 0) buf_append(&outb, chunk, n);
    int st = pclose(pipe);
    if (st != 0 || outb.len == 0) {
        free(outb.data);
        if (err) *err = xstrdup("yt-dlp lookup failed");
        return false;
    }
    size_t len = outb.len;
    while (len > 0 && isspace((unsigned char)outb.data[len - 1])) len--;
    size_t start = 0;
    while (start < len && isspace((unsigned char)outb.data[start])) start++;
    char *jerr = NULL;
    JVal *root = json_parse(outb.data + start, len - start, &jerr);
    if (!root) {
        char *last_nl = strrchr(outb.data, '\n');
        if (last_nl) {
            free(jerr); jerr = NULL;
            root = json_parse(last_nl + 1, strlen(last_nl + 1), &jerr);
        }
    }
    free(outb.data);
    if (!root) { if (err) *err = xstrdup(jerr ? jerr : "parse yt-dlp output"); free(jerr); return false; }
    free(jerr);
    memset(out, 0, sizeof(*out));
    out->URL = xstrdup(j_str(root, "webpage_url"));
    out->Thumb = xstrdup(j_str(root, "thumbnail"));
    out->Duration = j_num(root, "duration", 0);
    out->ID = xstrdup(j_str(root, "id"));
    out->Missing = false;
    out->Error = xstrdup("");
    teal_json_free(root);
    return true;
}

StringMap *teal_enrich_youtube(TealHttp *hc, PlayVec *plays, StringMap *cache, bool quiet)
{
    (void)hc;
    StringMap *by_album = xcalloc(1, sizeof(StringMap));
    if (!cache) cache = xcalloc(1, sizeof(StringMap));
    int lookups = 0;
    for (size_t i = 0; i < plays->count; ++i) {
        Play *p = &plays->items[i];
        if (!t_equal_fold(p->Source, "youtube")) continue;
        YtMeta *m = map_get(cache, t_safe(p->TrackKey));
        bool found = m != NULL;
        if (!found && p->SourceURL && *p->SourceURL) {
            m = xcalloc(1, sizeof(YtMeta));
            m->URL = xstrdup(p->SourceURL);
            m->Thumb = xstrdup(t_equal_fold(p->ArtworkSource, "YouTube") ? t_safe(p->ArtworkSourceURL) : "");
            m->Duration = p->Duration;
            m->ID = xstrdup("");
            m->Error = xstrdup("");
            m->CheckedAt = t_now_time();
            map_set(cache, p->TrackKey, m);
            found = true;
        }
        if (!found) {
            YtMeta looked = {0};
            char *e = NULL;
            lookups++;
            if (!yt_dlp_lookup(p->Track, p->ArtistCredit, &looked, &e)) {
                m = xcalloc(1, sizeof(YtMeta));
                m->URL = xstrdup(""); m->Thumb = xstrdup(""); m->ID = xstrdup("");
                m->Missing = true; m->Error = xstrdup(t_safe(e)); m->CheckedAt = t_now_time();
                if (!quiet) fprintf(stderr, "yt-dlp: %s — %s: %s\n", p->Track, p->ArtistCredit, t_safe(e));
                free(e);
            } else {
                looked.CheckedAt = t_now_time();
                m = xcalloc(1, sizeof(YtMeta));
                *m = looked;
                if (!quiet && lookups % 10 == 0) fprintf(stderr, "yt-dlp: looked up %d tracks...\n", lookups);
            }
            map_set(cache, p->TrackKey, m);
        }
        if (m->Missing || !m->URL || !*m->URL) continue;
        if (!p->SourceURL || !*p->SourceURL) { free(p->SourceURL); p->SourceURL = xstrdup(m->URL); }
        if (p->Duration <= 0 && m->Duration > 0) p->Duration = m->Duration;
        map_set(by_album, p->AlbumKey, m);
    }
    if (!quiet && lookups > 0) fprintf(stderr, "yt-dlp: %d new lookups\n", lookups);
    return by_album;
}

/* ---------------- Artwork ---------------- */
static char *artwork_url(const char *prefix, const char *file)
{
    char *pref = trim_dup(prefix ? prefix : "");
    size_t n = strlen(pref);
    while (n > 0 && pref[n - 1] == '/') pref[--n] = '\0';
    while (pref[0] == '/') memmove(pref, pref + 1, strlen(pref));
    char *out = *pref ? xfmt("%s/%s", pref, file) : xstrdup(file);
    free(pref);
    return out;
}

static char *jellyfin_artist(const JVal *item)
{
    const char *aa = j_str(item, "AlbumArtist");
    if (*aa) return xstrdup(aa);
    const JVal *artists = j_get(item, "Artists");
    for (size_t i = 0; i < j_len(artists); ++i) {
        const char *s = j_string_value(j_at(artists, i));
        if (s && *s) return xstrdup(s);
    }
    return xstrdup("");
}

typedef struct ArtworkRequest {
    char *Key;
    char *Album;
    char *Track;
    char *Artist;
    bool IsTrack;
    int PlayCount;
    size_t Order;
} ArtworkRequest;
VEC_DECL(ArtworkRequestVec, ArtworkRequest);

static int cmp_artwork_request(const void *a, const void *b)
{
    const ArtworkRequest *x = a, *y = b;
    if (x->PlayCount != y->PlayCount) return y->PlayCount - x->PlayCount;
    int c = strcmp(t_safe(x->Album), t_safe(y->Album));
    if (c != 0) return c;
    return x->Order < y->Order ? -1 : (x->Order > y->Order ? 1 : 0);
}

static ArtworkRequestVec build_artwork_requests(const PlayVec *plays)
{
    StringMap byKey = {0};
    ArtworkRequestVec out = {0};
    size_t order = 0;
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        ArtworkRequest *agg = map_get(&byKey, p->AlbumKey);
        if (!agg) {
            agg = xcalloc(1, sizeof(ArtworkRequest));
            agg->Key = xstrdup(t_safe(p->AlbumKey));
            const char *artist = p->ArtistNames.count > 0 ? p->ArtistNames.items[0] : "";
            agg->Artist = xstrdup(artist);
            agg->Album = xstrdup(t_safe(p->Release));
            agg->Track = xstrdup(t_safe(p->Track));
            if (!*agg->Album) { free(agg->Album); agg->Album = xstrdup(t_safe(p->Track)); agg->IsTrack = true; }
            agg->Order = order++;
            map_set(&byKey, p->AlbumKey, agg);
            VEC_APPEND(out, *agg);
        }
        // find and increment by pointer stored in map; out item copy shares pointer? store pointer value in out.
        // Simpler: increment map pointer directly.
        agg->PlayCount++;
    }
    // Sync PlayCount from map into out copies by key.
    for (size_t i = 0; i < out.count; ++i) {
        ArtworkRequest *agg = map_get(&byKey, out.items[i].Key);
        if (agg) out.items[i].PlayCount = agg->PlayCount;
    }
    qsort(out.items, out.count, sizeof(ArtworkRequest), cmp_artwork_request);
    return out;
}

typedef struct ArtworkHit { char *URL; StringMap Headers; } ArtworkHit;

static char *art_display_name(ArtworkRequest *req)
{
    if (req->IsTrack) return xfmt("%s — %s", req->Track, req->Artist);
    return xfmt("%s — %s", req->Album, req->Artist);
}

static ArtworkHit lookup_youtube_artwork(ArtworkConfig *cfg, ArtworkRequest *req)
{
    ArtworkHit hit = {0};
    YtMeta *m = cfg->YouTube ? map_get(cfg->YouTube, req->Key) : NULL;
    if (m && m->Thumb && *m->Thumb) hit.URL = xstrdup(m->Thumb);
    return hit;
}

static ArtworkHit lookup_jellyfin_artwork(TealHttp *hc, ArtworkConfig *cfg, ArtworkRequest *req)
{
    ArtworkHit hit = {0};
    char *base = trim_right_slashes(cfg->JellyfinURL ? cfg->JellyfinURL : "");
    if (!*base) { free(base); return hit; }
    if (!strstr(base, "://")) { char *tmp = xfmt("https://%s", base); free(base); base = tmp; }
    StringMap headers = {0};
    map_set_cstr(&headers, "X-Emby-Token", cfg->JellyfinKey ? cfg->JellyfinKey : "");
    const char *item_type = req->IsTrack ? "Audio" : "MusicAlbum";
    const char *name = req->IsTrack ? req->Track : req->Album;
    char *term_raw = xfmt("%s %s", req->Artist, name);
    char *term = clean_space(term_raw); free(term_raw);
    char *qt = url_query_escape(term);
    char *url = xfmt("%s/Items?searchTerm=%s&IncludeItemTypes=%s&Recursive=true&Limit=12&Fields=AlbumPrimaryImageTag", base, qt, item_type);
    free(term); free(qt);
    JVal *root = NULL;
    char *e = NULL;
    if (!teal_get_json_headers(hc, url, &headers, &root, &e)) { free(e); free(url); free(base); return hit; }
    free(url);
    const JVal *items = j_get(root, "Items");
    double best = -1.0;
    char *best_id = xstrdup("");
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *item = j_at(items, i);
        const char *id = j_str(item, "Id");
        const char *iname = j_str(item, "Name");
        const char *ialbum = j_str(item, "Album");
        const char *candidate = req->IsTrack ? (*ialbum ? ialbum : iname) : iname;
        char *jartist = jellyfin_artist(item);
        double score = 0.75 * t_art_name_score(name, candidate) + 0.25 * t_art_name_score(req->Artist, jartist);
        free(jartist);
        if (score < 0.6 || score <= best) continue;
        const char *album_id = j_str(item, "AlbumId");
        const char *pick = id;
        if (req->IsTrack) {
            if (*album_id) pick = album_id;
            const char *apt = j_str(item, "AlbumPrimaryImageTag");
            const JVal *image_tags = j_get(item, "ImageTags");
            bool has_img = *apt || j_len(image_tags) > 0;
            if (!has_img && !*album_id) continue;
        } else {
            const JVal *image_tags = j_get(item, "ImageTags");
            const char *primary = image_tags ? j_str(image_tags, "Primary") : "";
            if (!*primary) continue;
        }
        if (!*pick) continue;
        best = score;
        free(best_id); best_id = xstrdup(pick);
    }
    teal_json_free(root);
    if (*best_id) {
        char *esc = url_path_escape(best_id);
        hit.URL = xfmt("%s/Items/%s/Images/Primary?maxWidth=400&maxHeight=400&quality=90", base, esc);
        free(esc);
        hit.Headers = headers;
    } else {
        for (size_t i = 0; i < headers.cap; ++i) if (headers.entries[i].key) { free(headers.entries[i].key); if (headers.entries[i].val) free(headers.entries[i].val); }
        free(headers.entries);
    }
    free(best_id); free(base);
    return hit;
}

static ArtworkHit lookup_audiodb(TealHttp *hc, ArtworkConfig *cfg, ArtworkRequest *req)
{
    ArtworkHit hit = {0};
    char *key = trim_dup(cfg->AudioDBKey ? cfg->AudioDBKey : "");
    if (!*key) { free(key); key = xstrdup("123"); }
    char *ekey = url_path_escape(key); free(key);
    if (req->IsTrack) {
        char *qs = url_query_escape(req->Artist);
        char *qt = url_query_escape(req->Track);
        char *url = xfmt("https://www.theaudiodb.com/api/v1/json/%s/searchtrack.php?s=%s&t=%s", ekey, qs, qt);
        free(qs); free(qt);
        JVal *root = NULL; char *e = NULL;
        if (!teal_get_json(hc, url, NULL, NULL, &root, &e)) { free(e); free(url); free(ekey); return hit; }
        free(url);
        const JVal *tracks = j_get(root, "track");
        double best = 0; char *best_url = xstrdup("");
        for (size_t i = 0; i < j_len(tracks); ++i) {
            const JVal *it = j_at(tracks, i);
            double score = 0.75 * t_art_name_score(req->Track, j_str(it, "strTrack")) + 0.25 * t_art_name_score(req->Artist, j_str(it, "strArtist"));
            if (score < 0.6 || score <= best) continue;
            const char *image = j_str(it, "strTrackThumb");
            if (!*image) image = j_str(it, "strAlbumThumb");
            if (!*image) continue;
            best = score; free(best_url); best_url = xstrdup(image);
        }
        teal_json_free(root);
        if (*best_url) hit.URL = best_url; else free(best_url);
        free(ekey);
        return hit;
    }
    char *qa = url_query_escape(req->Album);
    Buffer q = {0};
    buf_fmt(&q, "a=%s", qa); free(qa);
    if (*req->Artist) { char *qs = url_query_escape(req->Artist); buf_fmt(&q, "&s=%s", qs); free(qs); }
    char *url = xfmt("https://www.theaudiodb.com/api/v1/json/%s/searchalbum.php?%s", ekey, q.data ? q.data : "");
    free(q.data); free(ekey);
    JVal *root = NULL; char *e = NULL;
    if (!teal_get_json(hc, url, NULL, NULL, &root, &e)) { free(e); free(url); return hit; }
    free(url);
    const JVal *albums = j_get(root, "album");
    double best = 0; char *best_url = xstrdup("");
    for (size_t i = 0; i < j_len(albums); ++i) {
        const JVal *it = j_at(albums, i);
        double score = 0.75 * t_art_name_score(req->Album, j_str(it, "strAlbum")) + 0.25 * t_art_name_score(req->Artist, j_str(it, "strArtist"));
        if (score < 0.6 || score <= best) continue;
        const char *image = j_str(it, "strAlbumThumbHQ");
        if (!*image) image = j_str(it, "strAlbumThumb");
        if (!*image) continue;
        best = score; free(best_url); best_url = xstrdup(image);
    }
    teal_json_free(root);
    if (*best_url) hit.URL = best_url; else free(best_url);
    return hit;
}

static ArtworkHit lookup_discogs(TealHttp *hc, ArtworkConfig *cfg, ArtworkRequest *req)
{
    ArtworkHit hit = {0};
    char *token = trim_dup(cfg->DiscogsToken ? cfg->DiscogsToken : "");
    if (!*token) { free(token); return hit; }
    char *raw = xfmt("%s %s", req->Artist, req->Album);
    char *term = clean_space(raw); free(raw);
    char *q = url_query_escape(term); free(term);
    char *url = xfmt("https://api.discogs.com/database/search?q=%s&type=release&per_page=10", q);
    free(q);
    StringMap headers = {0};
    char *auth = xfmt("Discogs token=%s", token); free(token);
    map_set_cstr(&headers, "Authorization", auth); free(auth);
    JVal *root = NULL; char *e = NULL;
    if (!teal_get_json_headers(hc, url, &headers, &root, &e)) { free(e); free(url); return hit; }
    free(url);
    const JVal *results = j_get(root, "results");
    double best = 0; char *best_url = xstrdup("");
    for (size_t i = 0; i < j_len(results); ++i) {
        const JVal *it = j_at(results, i);
        char *title_full = xstrdup(j_str(it, "title"));
        char *title = title_full, *artist = xstrdup("");
        char *sep = strstr(title_full, " - ");
        if (sep) { *sep = '\0'; artist = trim_dup(title_full); title = trim_dup(sep + 3); }
        double score = 0.75 * t_art_name_score(req->Album, title) + 0.25 * t_art_name_score(req->Artist, artist);
        if (sep) { free(title); free(artist); } else free(artist);
        free(title_full);
        if (score < 0.6 || score <= best) continue;
        const char *image = j_str(it, "cover_image");
        if (!*image) image = j_str(it, "thumb");
        if (!*image) continue;
        best = score; free(best_url); best_url = xstrdup(image);
    }
    teal_json_free(root);
    if (*best_url) hit.URL = best_url; else free(best_url);
    return hit;
}

static ArtworkHit lookup_itunes(TealHttp *hc, ArtworkConfig *cfg, ArtworkRequest *req)
{
    (void)cfg;
    ArtworkHit hit = {0};
    const char *entity = req->IsTrack ? "song" : "album";
    char *raw = xfmt("%s %s", req->Artist, req->Album);
    char *term = clean_space(raw); free(raw);
    char *qt = url_query_escape(term); free(term);
    char *url = xfmt("https://itunes.apple.com/search?term=%s&entity=%s&limit=10", qt, entity);
    free(qt);
    JVal *root = NULL; char *e = NULL;
    if (!teal_get_json(hc, url, NULL, NULL, &root, &e)) { free(e); free(url); return hit; }
    free(url);
    const JVal *results = j_get(root, "results");
    double best = 0; char *best_url = xstrdup("");
    for (size_t i = 0; i < j_len(results); ++i) {
        const JVal *it = j_at(results, i);
        const char *candidate = j_str(it, "collectionName");
        if (req->IsTrack) { const char *tn = j_str(it, "trackName"); if (*tn) candidate = tn; }
        double score = 0.75 * t_art_name_score(req->Album, candidate) + 0.25 * t_art_name_score(req->Artist, j_str(it, "artistName"));
        const char *art100 = j_str(it, "artworkUrl100");
        if (score < 0.6 || score <= best || !*art100) continue;
        best = score; free(best_url);
        char *up = strstr(art100, "100x100bb");
        if (up) {
            size_t pre = (size_t)(up - art100);
            best_url = xfmt("%.*s400x400bb%s", (int)pre, art100, up + 9);
        } else best_url = xstrdup(art100);
    }
    teal_json_free(root);
    if (*best_url) hit.URL = best_url; else free(best_url);
    return hit;
}

static ArtworkHit lookup_deezer(TealHttp *hc, ArtworkConfig *cfg, ArtworkRequest *req)
{
    (void)cfg;
    ArtworkHit hit = {0};
    const char *kind = req->IsTrack ? "track" : "album";
    char *raw = xfmt("%s %s", req->Artist, req->Album);
    char *term = clean_space(raw); free(raw);
    char *qt = url_query_escape(term); free(term);
    char *url = xfmt("https://api.deezer.com/search/%s?q=%s&limit=10", kind, qt);
    free(qt);
    JVal *root = NULL; char *e = NULL;
    if (!teal_get_json(hc, url, NULL, NULL, &root, &e)) { free(e); free(url); return hit; }
    free(url);
    const JVal *data = j_get(root, "data");
    double best = 0; char *best_url = xstrdup("");
    for (size_t i = 0; i < j_len(data); ++i) {
        const JVal *it = j_at(data, i);
        const char *candidate = j_str(it, "title");
        const JVal *artist_obj = j_get(it, "artist");
        const char *artist = j_str(artist_obj, "name");
        const char *image = j_str(it, "cover_big");
        if (!*image) image = j_str(it, "cover_medium");
        const JVal *album_obj = j_get(it, "album");
        if (req->IsTrack && album_obj) {
            const char *at = j_str(album_obj, "title"); if (*at) candidate = at;
            const char *ab = j_str(album_obj, "cover_big");
            const char *am = j_str(album_obj, "cover_medium");
            if (*ab) image = ab; else if (*am) image = am;
        }
        double score = 0.75 * t_art_name_score(req->Album, candidate) + 0.25 * t_art_name_score(req->Artist, artist);
        if (score < 0.6 || score <= best || !*image) continue;
        best = score; free(best_url); best_url = xstrdup(image);
    }
    teal_json_free(root);
    if (*best_url) hit.URL = best_url; else free(best_url);
    return hit;
}

static bool image_extension(const char *data, size_t len, const char **ext)
{
    const unsigned char *p = (const unsigned char *)data;
    if (len >= 3 && p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) { *ext = ".jpg"; return true; }
    if (len >= 8 && p[0] == 0x89 && p[1] == 'P' && p[2] == 'N' && p[3] == 'G' && p[4] == 0x0D && p[5] == 0x0A && p[6] == 0x1A && p[7] == 0x0A) { *ext = ".png"; return true; }
    if (len >= 6 && (memcmp(p, "GIF87a", 6) == 0 || memcmp(p, "GIF89a", 6) == 0)) { *ext = ".gif"; return true; }
    if (len >= 12 && memcmp(p, "RIFF", 4) == 0 && memcmp(p + 8, "WEBP", 4) == 0) { *ext = ".webp"; return true; }
    return false;
}

static char *store_artwork(TealHttp *hc, ArtworkConfig *cfg, const char *key, ArtworkHit *hit, ArtworkEntry *old, char **err)
{
    Buffer body = {0};
    char *e = NULL;
    if (!teal_http_get(hc, hit->URL, "image/*,*/*;q=0.8", &hit->Headers, T_UA, true, &body, NULL, NULL, &e)) {
        if (err) *err = e; else free(e);
        free(body.data);
        return NULL;
    }
    if (body.len < 512) { free(body.data); if (err) *err = xstrdup("image response too small"); return NULL; }
    const char *ext = NULL;
    if (!image_extension(body.data, body.len, &ext)) { free(body.data); if (err) *err = xstrdup("response is not a supported image"); return NULL; }
    char *hex = t_cache_id("", key);
    // cacheID("", key) hashes key with sentinel->NUL; returns "-<hex>"
    char *name = xfmt("%.20s%s", hex + 1, ext);
    free(hex);
    char *path = xfmt("%s/%s", cfg->Dir, name);
    if (!t_write_atomic(path, body.data, body.len, &e)) { if (err) *err = e; else free(e); free(path); free(name); free(body.data); return NULL; }
    free(path);
    if (old && old->File && *old->File && strcmp(old->File, name) != 0) {
        char *oldp = xfmt("%s/%s", cfg->Dir, old->File);
        unlink(oldp); free(oldp);
    }
    free(body.data);
    return name;
}

bool teal_resolve_artwork(TealHttp *hc, ArtworkConfig *cfg, const PlayVec *plays,
                          ArtworkResult *result, char **err)
{
    memset(result, 0, sizeof(*result));
    const char *site = strrchr(cfg->Prefix ? cfg->Prefix : "", '/');
    char *dir_label = trim_dup(cfg->Prefix ? cfg->Prefix : "");
    size_t dl = strlen(dir_label);
    while (dl > 0 && (dir_label[dl - 1] == '/' || dir_label[dl - 1] == ' ')) dir_label[--dl] = '\0';
    char *tmp = trim_dup(dir_label);
    free(dir_label);
    dir_label = tmp;
    if (!*dir_label) { free(dir_label); dir_label = xstrdup(t_safe(cfg->Dir)); }
    result->DirLabel = dir_label;
    (void)site;
    ArtworkRequestVec requests = build_artwork_requests(plays);
    result->Total = (int)requests.count;
    if (requests.count == 0) return true;
    if (!cfg->Dir || !*cfg->Dir) { if (err) *err = xstrdup("empty artwork directory"); return false; }
    if (!t_mkdir_all(cfg->Dir)) { if (err) *err = xfmt("create artwork directory: %s", strerror(errno)); return false; }
    StringMap cache_entries = {0};
    char *ce = NULL;
    teal_artwork_cache_load(cfg->Dir, &cache_entries, &ce);
    free(ce);
    int num_providers = 0;
    if (cfg->YouTube && map_count(cfg->YouTube) > 0) num_providers++;
    num_providers += 4; /* AudioDB, iTunes, Deezer, Discogs conditional */
    if (!cfg->DiscogsToken || !*cfg->DiscogsToken) num_providers--;
    if (!cfg->Offline && num_providers == 0) { if (err) *err = xstrdup("no artwork providers configured"); return false; }
    bool changed = false;
    StringMap source_hits = {0};
    for (size_t i = 0; i < requests.count; ++i) {
        ArtworkRequest *req = &requests.items[i];
        bool is_youtube_req = cfg->YouTube && map_has(cfg->YouTube, req->Key);
        ArtworkEntry *entry = map_get(&cache_entries, req->Key);
        if (cfg->OnlyMissing && entry && entry->File && *entry->File) {
            char *local = xfmt("%s/%s", cfg->Dir, entry->File);
            bool exists = t_file_exists(local);
            free(local);
            if (exists) {
                map_set_cstr(&result->Files, req->Key, artwork_url(cfg->Prefix, entry->File));
                map_set_cstr(&result->LocalPaths, req->Key, xfmt("%s/%s", cfg->Dir, entry->File));
                map_set(&result->Entries, req->Key, entry);
                result->Cached++;
                if (entry->Source && *entry->Source) map_set_bool(&source_hits, entry->Source, true);
                continue;
            }
        }
        if (entry) {
            if (is_youtube_req && !t_equal_fold(entry->Source, "YouTube")) {
                free(entry->File); entry->File = xstrdup("");
                free(entry->Source); entry->Source = xstrdup("");
                free(entry->SourceURL); entry->SourceURL = xstrdup("");
                entry->Missing = false;
                changed = true;
            }
            if (entry->File && *entry->File) {
                char *local = xfmt("%s/%s", cfg->Dir, entry->File);
                bool exists = t_file_exists(local);
                free(local);
                if (exists) {
                    map_set_cstr(&result->Files, req->Key, artwork_url(cfg->Prefix, entry->File));
                    map_set_cstr(&result->LocalPaths, req->Key, xfmt("%s/%s", cfg->Dir, entry->File));
                    map_set(&result->Entries, req->Key, entry);
                    result->Cached++;
                    if (entry->Source && *entry->Source) map_set_bool(&source_hits, entry->Source, true);
                    continue;
                }
                free(entry->File); entry->File = xstrdup("");
                changed = true;
                if (cfg->Offline) { result->Missing++; continue; }
            }
            if (entry->Missing && !cfg->Refresh && !cfg->OnlyMissing && !is_youtube_req && t_since_seconds(entry->CheckedAt) < cfg->RetryAfter) {
                result->Missing++; continue;
            }
        }
        if (cfg->Offline) { result->Missing++; continue; }

        ArtworkHit hit = {0};
        const char *chosen_source = "";
        const char *provider_names[7];
        int np = 0;
        if (cfg->YouTube && map_count(cfg->YouTube) > 0) provider_names[np++] = "YouTube";
        provider_names[np++] = "TheAudioDB";
        if (cfg->DiscogsToken && *cfg->DiscogsToken) provider_names[np++] = "Discogs";
        provider_names[np++] = "iTunes";
        provider_names[np++] = "Deezer";
        if (cfg->JellyfinURL && *cfg->JellyfinURL && cfg->JellyfinKey && *cfg->JellyfinKey) provider_names[np++] = "Jellyfin";
        for (int pi = 0; pi < np; ++pi) {
            const char *pname = provider_names[pi];
            ArtworkHit candidate = {0};
            if (strcmp(pname, "YouTube") == 0) candidate = lookup_youtube_artwork(cfg, req);
            else if (strcmp(pname, "TheAudioDB") == 0) candidate = lookup_audiodb(hc, cfg, req);
            else if (strcmp(pname, "Discogs") == 0) candidate = lookup_discogs(hc, cfg, req);
            else if (strcmp(pname, "iTunes") == 0) candidate = lookup_itunes(hc, cfg, req);
            else if (strcmp(pname, "Deezer") == 0) candidate = lookup_deezer(hc, cfg, req);
            else if (strcmp(pname, "Jellyfin") == 0) candidate = lookup_jellyfin_artwork(hc, cfg, req);
            if (!candidate.URL || !*candidate.URL) {
                free(candidate.URL);
                continue;
            }
            ArtworkHit saved = hit;
            hit = candidate;
            char *serr = NULL;
            char *name = store_artwork(hc, cfg, req->Key, &hit, map_get(&cache_entries, req->Key), &serr);
            if (!name) {
                if (!cfg->Quiet) {
                    char *dn = art_display_name(req);
                    fprintf(stderr, "artwork: %s: %s: %s\n", dn, pname, serr ? serr : "error");
                    free(dn);
                }
                free(serr);
                free(hit.URL);
                hit = saved;
                continue;
            }
            free(saved.URL);
            chosen_source = pname;
            ArtworkEntry *ne = xcalloc(1, sizeof(ArtworkEntry));
            ne->File = name;
            ne->Source = xstrdup(pname);
            ne->SourceURL = xstrdup(hit.URL);
            ne->CheckedAt = t_now_time();
            map_set(&cache_entries, req->Key, ne);
            map_set_cstr(&result->Files, req->Key, artwork_url(cfg->Prefix, name));
            map_set_cstr(&result->LocalPaths, req->Key, xfmt("%s/%s", cfg->Dir, name));
            map_set(&result->Entries, req->Key, ne);
            result->Fetched++;
            map_set_bool(&source_hits, pname, true);
            changed = true;
            free(hit.URL);
            hit.URL = NULL;
            break;
        }
        if (hit.Headers.cap) {
            for (size_t x = 0; x < hit.Headers.cap; ++x) if (hit.Headers.entries[x].key) { free(hit.Headers.entries[x].key); if (hit.Headers.entries[x].val) free(hit.Headers.entries[x].val); }
            free(hit.Headers.entries);
        }
        if (!chosen_source || !*chosen_source) {
            ArtworkEntry *ne = xcalloc(1, sizeof(ArtworkEntry));
            ne->File = xstrdup(""); ne->Source = xstrdup(""); ne->SourceURL = xstrdup("");
            ne->Missing = true; ne->CheckedAt = t_now_time();
            map_set(&cache_entries, req->Key, ne);
            changed = true;
            result->Missing++;
            continue;
        }
        if (!cfg->Quiet && (result->Fetched % 5 == 0 || i + 1 == requests.count)) {
            fprintf(stderr, "artwork: %zu/%zu covers (%d new, %d cached, %d missing)\n",
                    i + 1, requests.count, result->Fetched, result->Cached, result->Missing);
        }
        if (!cfg->Quiet) sleep_seconds(0.1);
    }
    if (changed && !cfg->Offline) {
        char *serr = NULL;
        if (!teal_artwork_cache_save(cfg->Dir, &cache_entries, &serr) && !cfg->Quiet) {
            fprintf(stderr, "artwork: save cache: %s\n", serr ? serr : "error");
        }
        free(serr);
    }
    size_t sc = 0;
    char **skeys = map_sorted_keys(&source_hits, &sc);
    for (size_t i = 0; i < sc; ++i) VEC_APPEND(result->Sources, xstrdup(skeys[i]));
    free(skeys);
    if (!cfg->Quiet) {
        fprintf(stderr, "artwork: %d covers available (%d cached, %d new, %d missing)\n",
                (int)map_count(&result->Files), result->Cached, result->Fetched, result->Missing);
    }
    return true;
}

static const char *track_artwork_file(StringMap *files, const char *track_key, const char *album_key)
{
    const char *a = map_get_cstr(files, album_key ? album_key : "");
    if (a && *a) return a;
    return map_get_cstr(files, track_key ? track_key : "");
}

void teal_apply_artwork(TealPageData *page, ArtworkResult *result)
{
    page->ArtworkEnabled = true;
    free(page->ArtworkDirLabel); page->ArtworkDirLabel = xstrdup(t_safe(result->DirLabel));
    page->ArtworkCount = (int)map_count(&result->Files);
    page->ArtworkCached = result->Cached;
    page->ArtworkFetched = result->Fetched;
    page->ArtworkMissing = result->Missing;
    for (size_t i = 0; i < result->Sources.count; ++i) VEC_APPEND(page->ArtworkSources, xstrdup(result->Sources.items[i]));
    // Live artwork JSON (map key -> url), escaping \x01 as \u0000
    Buffer jb = {0};
    buf_char(&jb, '{');
    size_t count = 0; char **keys = map_sorted_keys(&result->Files, &count);
    for (size_t i = 0; i < count; ++i) {
        if (i) buf_char(&jb, ',');
        t_json_write_string(&jb, keys[i]);
        buf_char(&jb, ':');
        t_json_write_string(&jb, (const char *)map_get(&result->Files, keys[i]));
    }
    free(keys);
    buf_char(&jb, '}');
    free(page->LiveArtworkJSON);
    page->LiveArtworkJSON = jb.data ? jb.data : xstrdup("{}");
    for (size_t i = 0; i < page->TopAlbums.count; ++i) {
        AlbumStat *a = &page->TopAlbums.items[i];
        free(a->Artwork); a->Artwork = xstrdup(t_safe(map_get_cstr(&result->Files, a->Key)));
    }
    for (size_t i = 0; i < page->AllAlbums.count; ++i) {
        AlbumStat *a = &page->AllAlbums.items[i];
        free(a->Artwork); a->Artwork = xstrdup(t_safe(map_get_cstr(&result->Files, a->Key)));
    }
    #define SET_TRACK_ART(vec) for (size_t i = 0; i < (vec).count; ++i) { \
        __typeof__((vec).items[0]) *it = &(vec).items[i]; \
        free(it->Artwork); it->Artwork = xstrdup(t_safe(track_artwork_file(&result->Files, it->Key, it->AlbumKey))); }
    SET_TRACK_ART(page->TopTracks);
    SET_TRACK_ART(page->AllTracks);
    SET_TRACK_ART(page->Repeats);
    SET_TRACK_ART(page->AllRepeats);
    #undef SET_TRACK_ART
    for (size_t i = 0; i < page->Recent.count; ++i) {
        PlayRow *r = &page->Recent.items[i];
        free(r->Artwork); r->Artwork = xstrdup(t_safe(track_artwork_file(&result->Files, r->TrackKey, r->AlbumKey)));
    }
    for (size_t i = 0; i < page->FullLog.count; ++i) {
        PlayRow *r = &page->FullLog.items[i];
        free(r->Artwork); r->Artwork = xstrdup(t_safe(track_artwork_file(&result->Files, r->TrackKey, r->AlbumKey)));
    }
}
