#include "teal.h"
#include <glob.h>
#include <unistd.h>
#include <libgen.h>

#define APP_NAME "tealstats"
#define APP_VERSION "0.5.0"
#define DEFAULT_REPO "did:plc:3bccblko4lpuzhhpootcbhqm"
#define DEFAULT_COLLECTION "fm.teal.feed.play"
#define DEFAULT_STATUS_COLL "fm.teal.actor.status"
#define DEFAULT_STATUS_RKEY "self"
#define DEFAULT_HTTP_TIMEOUT 30.0

/* ---------------- dotenv ---------------- */
static char *trim_alloc(const char *s)
{
    if (!s) return xstrdup("");
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n-1] == ' ' || s[n-1] == '\t' || s[n-1] == '\r' || s[n-1] == '\n')) n--;
    return xstrndup(s, n);
}

static void load_dotenv(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) >= 0) {
        char *t = trim_alloc(line);
        if (!*t || t[0] == '#') { free(t); continue; }
        if (strncmp(t, "export ", 7) == 0) {
            char *t2 = trim_alloc(t + 7);
            free(t); t = t2;
        }
        char *eq = strchr(t, '=');
        if (!eq) { free(t); continue; }
        *eq = '\0';
        char *key = trim_alloc(t);
        if ((unsigned char)key[0] == 0xEF && (unsigned char)key[1] == 0xBB && (unsigned char)key[2] == 0xBF) {
            memmove(key, key + 3, strlen(key + 3) + 1);
        }
        if (!*key) { free(key); free(t); continue; }
        if (getenv(key)) { free(key); free(t); continue; }
        char *val = trim_alloc(eq + 1);
        size_t vl = strlen(val);
        if (vl >= 2 && ((val[0] == '"' && val[vl-1] == '"') || (val[0] == '\'' && val[vl-1] == '\''))) {
            char *nv = xstrndup(val + 1, vl - 2);
            free(val); val = nv;
        }
        setenv(key, val, 1);
        free(key); free(val); free(t);
    }
    free(line);
    fclose(f);
}

static char *env_or(const char *key, const char *fallback)
{
    const char *v = getenv(key);
    if (v) {
        char *t = trim_alloc(v);
        if (*t) return t;
        free(t);
    }
    return xstrdup(fallback ? fallback : "");
}

static char *env_first(const char *k1, const char *k2)
{
    const char *keys[2] = {k1, k2};
    for (int i = 0; i < 2; ++i) {
        if (!keys[i]) continue;
        const char *v = getenv(keys[i]);
        if (v) {
            char *t = trim_alloc(v);
            if (*t) return t;
            free(t);
        }
    }
    return xstrdup("");
}

/* ---------------- flag parsing ---------------- */
typedef enum { F_STR, F_INT, F_BOOL, F_DUR } FType;
typedef struct FlagDef {
    const char *name;
    FType type;
    void *ptr;
    bool set;
} FlagDef;

static bool parse_bool_value(const char *s, bool *out)
{
    if (!strcmp(s, "1") || !strcmp(s, "t") || !strcmp(s, "T") || !strcmp(s, "true") || !strcmp(s, "TRUE") || !strcmp(s, "True")) { *out = true; return true; }
    if (!strcmp(s, "0") || !strcmp(s, "f") || !strcmp(s, "F") || !strcmp(s, "false") || !strcmp(s, "FALSE") || !strcmp(s, "False")) { *out = false; return true; }
    return false;
}

static bool parse_duration_seconds(const char *s, double *out)
{
    if (!s || !*s) return false;
    if (!strcmp(s, "0")) { *out = 0; return true; }
    const char *p = s;
    double total = 0;
    bool any = false;
    while (*p) {
        char *end = NULL;
        double v = strtod(p, &end);
        if (end == p) return false;
        if (*end == ' ' ) end++;
        double mult = 0;
        if (strncmp(end, "ns", 2) == 0) { mult = 1e-9; end += 2; }
        else if (strncmp(end, "us", 2) == 0 || strncmp(end, "\xC2\xB5s", 3) == 0) { mult = 1e-6; end += (end[0] == 'u' ? 2 : 3); }
        else if (strncmp(end, "ms", 2) == 0) { mult = 1e-3; end += 2; }
        else if (*end == 's') { mult = 1; end += 1; }
        else if (*end == 'm') { mult = 60; end += 1; }
        else if (*end == 'h') { mult = 3600; end += 1; }
        else return false;
        total += v * mult;
        any = true;
        p = end;
    }
    if (!any) return false;
    *out = total;
    return true;
}

static bool parse_flags(int argc, char **argv, FlagDef *defs, size_t ndefs, int *start_out, char **err)
{
    int start = 1;
    if (argc > 1 && strcmp(argv[1], "--") == 0) start = 2;
    for (int i = start; i < argc; ++i) {
        const char *arg = argv[i];
        if (strcmp(arg, "--") == 0) break;
        if (arg[0] != '-' || arg[1] == '\0') break;
        const char *name = arg + 1;
        if (*name == '-') name++;
        const char *eq = strchr(name, '=');
        char *nm = eq ? xstrndup(name, (size_t)(eq - name)) : xstrdup(name);
        FlagDef *def = NULL;
        for (size_t j = 0; j < ndefs; ++j) {
            if (strcmp(defs[j].name, nm) == 0) { def = &defs[j]; break; }
        }
        if (!def) {
            if (strcmp(nm, "h") == 0 || strcmp(nm, "help") == 0) {
                fprintf(stderr, "Usage of %s:\n", APP_NAME);
                for (size_t j = 0; j < ndefs; ++j) fprintf(stderr, "  -%s\n", defs[j].name);
                free(nm);
                exit(0);
            }
            if (err) *err = xfmt("flag provided but not defined: -%s", nm);
            free(nm);
            return false;
        }
        def->set = true;
        if (def->type == F_BOOL) {
            bool val = true;
            if (eq) {
                if (!parse_bool_value(eq + 1, &val)) {
                    if (err) *err = xfmt("invalid boolean value %c%s%c for -%s: parse error", '"', eq + 1, '"', nm);
                    free(nm); return false;
                }
            }
            *(bool *)def->ptr = val;
            free(nm);
            continue;
        }
        const char *valstr = NULL;
        if (eq) valstr = eq + 1;
        else {
            if (i + 1 >= argc) {
                if (err) *err = xfmt("flag needs an argument: -%s", nm);
                free(nm); return false;
            }
            valstr = argv[++i];
        }
        if (def->type == F_STR) {
            char *s = xstrdup(valstr);
            free(*(char **)def->ptr);
            *(char **)def->ptr = s;
        } else if (def->type == F_INT) {
            char *end = NULL;
            long long v = strtoll(valstr, &end, 10);
            if (!end || *end != '\0' || end == valstr) {
                if (err) *err = xfmt("invalid value %c%s%c for flag -%s: parse error", '"', valstr, '"', nm);
                free(nm); return false;
            }
            *(int *)def->ptr = (int)v;
        } else if (def->type == F_DUR) {
            double secs = 0;
            if (!parse_duration_seconds(valstr, &secs)) {
                if (err) *err = xfmt("invalid value %c%s%c for flag -%s: parse error", '"', valstr, '"', nm);
                free(nm); return false;
            }
            *(double *)def->ptr = secs;
        }
        free(nm);
    }
    if (start_out) *start_out = start;
    return true;
}

/* ---------------- fix-durations helpers ---------------- */
typedef struct FixStats {
    int Files, SpotifyEntries, SpotifySkipped, Tracks;
    int RecordsListed, SpotifyOrigin, AlreadyValid, MissingDuration, Matched, Unmatched;
} FixStats;

static char *spotify_track_id(const char *raw)
{
    if (!raw) return xstrdup("");
    char *t = trim_alloc(raw);
    if (!*t) { free(t); return xstrdup(""); }
    if (strncmp(t, "spotify:track:", 14) == 0) {
        char *id = trim_alloc(t + 14);
        size_t n = strlen(id);
        size_t a = 0, b = n;
        while (a < b && strchr("/?&", id[a])) a++;
        while (b > a && strchr("/?&", id[b-1])) b--;
        char *out = xstrndup(id + a, b - a);
        free(id); free(t);
        return out;
    }
    free(t);
    // URL form
    const char *host_start = NULL, *path_start = NULL;
    const char *p = strstr(raw, "://");
    if (p) {
        host_start = p + 3;
        const char *slash = strchr(host_start, '/');
        path_start = slash ? slash : host_start + strlen(host_start);
        size_t hl = (size_t)(path_start - host_start);
        char *host = xstrndup(host_start, hl);
        char *low = t_lower(host);
        bool has = strstr(low, "spotify.com") != NULL;
        free(host); free(low);
        if (!has) return xstrdup("");
    } else return xstrdup("");
    char *path = xstrndup(path_start, strlen(path_start));
    // cut query/fragment
    char *q = strpbrk(path, "?#");
    if (q) *q = '\0';
    size_t n = strlen(path), a = 0, b = n;
    while (a < b && path[a] == '/') a++;
    while (b > a && path[b-1] == '/') b--;
    char *clean = xstrndup(path + a, b - a);
    free(path);
    // split on '/'
    char *save = NULL;
    char *part = strtok_r(clean, "/", &save);
    int idx = 0;
    char *result = xstrdup("");
    while (part) {
        if (strcmp(part, "track") == 0) {
            char *next = strtok_r(NULL, "/", &save);
            if (next) { free(result); result = trim_alloc(next); }
            break;
        }
        (void)idx++;
        part = strtok_r(NULL, "/", &save);
    }
    free(clean);
    return result;
}

static int cmp_cstr_ptrs(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* proper loader with per-file prints and quiet flag */
static bool load_spotify_durations_q(const char *dir, FixStats *stats, StringMap *tracks_out, bool quiet, char **err)
{
    const char *patterns[2] = {"Streaming_History_Audio_*.json", "Streaming_History_Video_*.json"};
    StrVec files = {0};
    for (int pi = 0; pi < 2; ++pi) {
        char *pat = t_path_join(dir, patterns[pi]);
        glob_t g; memset(&g, 0, sizeof(g));
        int r = glob(pat, 0, NULL, &g);
        if (r == 0) for (size_t i = 0; i < g.gl_pathc; ++i) VEC_APPEND(files, xstrdup(g.gl_pathv[i]));
        globfree(&g); free(pat);
    }
    if (files.count == 0) {
        if (err) *err = xfmt("no Spotify Streaming_History_*.json files in %c%s%c", '"', dir, '"');
        free(files.items);
        return false;
    }
    if (files.count > 1) qsort(files.items, files.count, sizeof(char *), cmp_cstr_ptrs);
    stats->Files = (int)files.count;
    StringMap max_ms = {0};
    bool ok = true;
    for (size_t fi = 0; fi < files.count; ++fi) {
        size_t len = 0;
        char *data = t_read_file(files.items[fi], &len);
        if (!data) { if (err) *err = xfmt("open %s: %s", files.items[fi], strerror(errno)); ok = false; break; }
        char *jerr = NULL;
        JVal *root = json_parse(data, len, &jerr);
        free(data);
        if (!root) { if (err) *err = xfmt("parse %s: %s", files.items[fi], jerr ? jerr : "invalid JSON"); free(jerr); ok = false; break; }
        free(jerr);
        int entries = 0, skipped = 0;
        size_t n = j_len(root);
        for (size_t i = 0; i < n; ++i) {
            const JVal *e = j_at(root, i);
            if (!e || e->type != J_OBJECT) continue;
            double ms = j_num(e, "ms_played", 0);
            char *id = spotify_track_id(j_str(e, "spotify_track_uri"));
            if (!*id || ms <= 0 || ms > 86400.0 * 1000.0) { skipped++; free(id); continue; }
            entries++;
            double *ex = map_get(&max_ms, id);
            if (!ex) { ex = xcalloc(1, sizeof(double)); *ex = ms; map_set(&max_ms, id, ex); }
            else if (ms > *ex) *ex = ms;
            free(id);
        }
        stats->SpotifyEntries += entries;
        stats->SpotifySkipped += skipped;
        if (!quiet) {
            const char *base = strrchr(files.items[fi], '/');
            fprintf(stderr, "spotify: read %s (%d entries)\n", base ? base + 1 : files.items[fi], entries);
        }
        free(root);
    }
    if (!ok) {
        for (size_t i = 0; i < files.count; ++i) free(files.items[i]);
        free(files.items);
        return false;
    }
    StringMap secs = {0};
    for (size_t i = 0; i < max_ms.cap; ++i) {
        if (!max_ms.entries[i].key) continue;
        double *ms = max_ms.entries[i].val;
        long long seconds = (long long)llround(*ms / 1000.0);
        if (seconds > 0 && seconds <= 86400) map_set(&secs, max_ms.entries[i].key, (void *)(intptr_t)seconds);
    }
    *tracks_out = secs;
    stats->Tracks = (int)map_count(tracks_out);
    if (!quiet) fprintf(stderr, "spotify: longest durations for %d tracks ready\n", stats->Tracks);
    for (size_t i = 0; i < files.count; ++i) free(files.items[i]);
    free(files.items);
    return true;
}

static void jval_ensure_cap(JVal *v)
{
    if (v->len == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 4;
        v->items = realloc(v->items, v->cap * sizeof(JVal *));
        if (v->type == J_OBJECT) v->keys = realloc(v->keys, v->cap * sizeof(char *));
    }
}

static void jval_set_duration(JVal *obj, double seconds)
{
    if (!obj || obj->type != J_OBJECT) return;
    for (size_t i = 0; i < obj->len; ++i) {
        if (obj->keys[i] && strcmp(obj->keys[i], "duration") == 0) {
            JVal *v = obj->items[i];
            v->type = J_NUMBER;
            v->number = seconds;
            return;
        }
    }
    jval_ensure_cap(obj);
    JVal *v = xcalloc(1, sizeof(JVal));
    v->type = J_NUMBER;
    v->number = seconds;
    obj->keys[obj->len] = xstrdup("duration");
    obj->items[obj->len] = v;
    obj->len++;
}

static void json_write_jval(Buffer *b, const JVal *v)
{
    if (!v) { buf_cstr(b, "null"); return; }
    switch (v->type) {
        case J_NULL: buf_cstr(b, "null"); break;
        case J_BOOL: buf_cstr(b, v->boolean ? "true" : "false"); break;
        case J_NUMBER: {
            double d = v->number;
            if (isnan(d) || isinf(d)) { buf_cstr(b, "0"); break; }
            if (d == floor(d) && fabs(d) < 1e15) buf_fmt(b, "%.0f", d);
            else {
                char tmp[64];
                snprintf(tmp, sizeof(tmp), "%.15g", d);
                double back = strtod(tmp, NULL);
                if (back != d) snprintf(tmp, sizeof(tmp), "%.17g", d);
                buf_cstr(b, tmp);
            }
            break;
        }
        case J_STRING: t_json_write_string(b, v->string ? v->string : ""); break;
        case J_ARRAY:
            buf_char(b, '[');
            for (size_t i = 0; i < v->len; ++i) { if (i) buf_char(b, ','); json_write_jval(b, v->items[i]); }
            buf_char(b, ']');
            break;
        case J_OBJECT:
            buf_char(b, '{');
            for (size_t i = 0; i < v->len; ++i) {
                if (i) buf_char(b, ',');
                t_json_write_string(b, v->keys[i] ? v->keys[i] : "");
                buf_char(b, ':');
                json_write_jval(b, v->items[i]);
            }
            buf_char(b, '}');
            break;
    }
}

static bool record_duration_seconds(const JVal *obj, double *out)
{
    const JVal *v = j_get(obj, "duration");
    if (!v || v->type == J_NULL) return false;
    if (v->type == J_NUMBER) { *out = v->number; return true; }
    return false;
}

static char *rkey_from_uri(const char *uri)
{
    if (!uri) return xstrdup("");
    char *t = trim_alloc(uri);
    char *slash = strrchr(t, '/');
    if (!slash || slash[1] == '\0') { free(t); return xstrdup(""); }
    char *out = xstrdup(slash + 1);
    free(t);
    return out;
}

typedef struct RawRecord { char *URI; JVal *Value; } RawRecord;
typedef struct RawRecordVec { RawRecord *items; size_t count, cap; } RawRecordVec;

static bool list_raw_records(TealHttp *hc, const char *pds, const char *repo, const char *collection, bool quiet, RawRecordVec *out, char **err)
{
    char *basepds = trim_alloc(pds);
    size_t bl = strlen(basepds);
    while (bl > 0 && basepds[bl-1] == '/') basepds[--bl] = '\0';
    char *base = xfmt("%s/xrpc/com.atproto.repo.listRecords", basepds);
    free(basepds);
    StringMap seen = {0};
    char *cursor = xstrdup("");
    bool ok = true;
    for (int page = 0; ; ++page) {
        char *qrepo = url_query_escape(repo);
        char *qcoll = url_query_escape(collection);
        Buffer url = {0};
        buf_fmt(&url, "%s?repo=%s&collection=%s&limit=100", base, qrepo, qcoll);
        free(qrepo); free(qcoll);
        if (*cursor) { char *qc = url_query_escape(cursor); buf_fmt(&url, "&cursor=%s", qc); free(qc); }
        JVal *resp = NULL;
        char *e = NULL;
        if (!teal_get_json(hc, url.data ? url.data : base, "application/json", NULL, &resp, &e)) {
            if (err) *err = xfmt("GET %s: %s", url.data ? url.data : base, e ? e : "request failed");
            free(e); free(url.data);
            ok = false; break;
        }
        free(url.data);
        const JVal *records = j_get(resp, "records");
        size_t n = j_len(records);
        for (size_t i = 0; i < n; ++i) {
            const JVal *rec = j_at(records, i);
            if (!rec || rec->type != J_OBJECT) continue;
            const char *uri = j_str(rec, "uri");
            bool dup = false;
            if (*uri) {
                if (map_has(&seen, uri)) dup = true;
                else map_set_bool(&seen, uri, true);
            }
            if (dup) continue;
            const JVal *val = j_get(rec, "value");
            // deep copy value by serializing and reparsing
            Buffer vb = {0};
            json_write_jval(&vb, val);
            char *jerr = NULL;
            JVal *copy = json_parse(vb.data ? vb.data : "null", vb.len, &jerr);
            free(vb.data); free(jerr);
            RawRecord rr = {0};
            rr.URI = xstrdup(uri);
            rr.Value = copy;
            if (out->count == out->cap) { out->cap = out->cap ? out->cap * 2 : 256; out->items = realloc(out->items, out->cap * sizeof(RawRecord)); }
            out->items[out->count++] = rr;
        }
        if (!quiet && (page % 25 == 0 || n < 100)) {
            fprintf(stderr, "records: listed %zu...\n", out->count);
        }
        const char *next = j_str(resp, "cursor");
        bool done = !*next || strcmp(next, cursor) == 0 || n == 0;
        if (!done) { free(cursor); cursor = xstrdup(next); }
        teal_json_free(resp);
        if (done) break;
    }
    free(cursor); free(base);
    return ok;
}

typedef struct AtSession { char *AccessJwt; char *RefreshJwt; char *Handle; char *DID; } AtSession;

static bool create_at_session(TealHttp *hc, const char *pds, const char *handle, const char *password, AtSession *sess, char **err)
{
    char *bp = trim_alloc(pds);
    size_t bl = strlen(bp);
    while (bl > 0 && bp[bl-1] == '/') bp[--bl] = '\0';
    char *endpoint = xfmt("%s/xrpc/com.atproto.server.createSession", bp);
    free(bp);
    Buffer body = {0};
    buf_cstr(&body, "{\"identifier\":");
    t_json_write_string(&body, handle);
    buf_cstr(&body, ",\"password\":");
    t_json_write_string(&body, password);
    buf_char(&body, '}');
    Buffer resp = {0};
    int status = 0;
    char *e = NULL;
    bool ok = teal_http_post(hc, endpoint, body.data, NULL, &resp, &status, &e);
    free(body.data); free(endpoint);
    if (!ok) { if (err) *err = e ? e : xstrdup("request failed"); else free(e); free(resp.data); return false; }
    char *jerr = NULL;
    JVal *root = json_parse(resp.data ? resp.data : "", resp.len, &jerr);
    free(resp.data);
    if (!root) { if (err) *err = xfmt("decode response: %s", jerr ? jerr : "parse error"); free(jerr); return false; }
    free(jerr);
    sess->AccessJwt = xstrdup(j_str(root, "accessJwt"));
    sess->RefreshJwt = xstrdup(j_str(root, "refreshJwt"));
    sess->Handle = xstrdup(j_str(root, "handle"));
    sess->DID = xstrdup(j_str(root, "did"));
    teal_json_free(root);
    if (!*sess->AccessJwt || !*sess->RefreshJwt) {
        if (err) *err = xstrdup("PDS returned no session tokens");
        return false;
    }
    return true;
}

static bool refresh_at_session(TealHttp *hc, const char *pds, AtSession *sess, char **err)
{
    char *bp = trim_alloc(pds);
    size_t bl = strlen(bp);
    while (bl > 0 && bp[bl-1] == '/') bp[--bl] = '\0';
    char *endpoint = xfmt("%s/xrpc/com.atproto.server.refreshSession", bp);
    free(bp);
    StringMap headers = {0};
    char *auth = xfmt("Bearer %s", sess->RefreshJwt);
    map_set_cstr(&headers, "Authorization", auth);
    Buffer resp = {0};
    int status = 0;
    char *e = NULL;
    bool ok = teal_http_post(hc, endpoint, NULL, &headers, &resp, &status, &e);
    free(auth); free(endpoint);
    if (!ok) { if (err) *err = e ? e : xstrdup("request failed"); else free(e); free(resp.data); return false; }
    char *jerr = NULL;
    JVal *root = json_parse(resp.data ? resp.data : "", resp.len, &jerr);
    free(resp.data);
    if (!root) { if (err) *err = xfmt("decode response: %s", jerr ? jerr : "parse error"); free(jerr); return false; }
    free(jerr);
    const char *aj = j_str(root, "accessJwt");
    if (!*aj) { teal_json_free(root); if (err) *err = xstrdup("PDS returned no access token while refreshing session"); return false; }
    free(sess->AccessJwt); sess->AccessJwt = xstrdup(aj);
    const char *rj = j_str(root, "refreshJwt");
    if (*rj) { free(sess->RefreshJwt); sess->RefreshJwt = xstrdup(rj); }
    const char *hd = j_str(root, "handle");
    if (*hd) { free(sess->Handle); sess->Handle = xstrdup(hd); }
    const char *dd = j_str(root, "did");
    if (*dd) { free(sess->DID); sess->DID = xstrdup(dd); }
    teal_json_free(root);
    return true;
}

static bool apply_writes_batch(TealHttp *hc, const char *pds, const char *repo,
                               AtSession *sess, const char *collection,
                               const DurationFix *fixes, int start, int end, char **err)
{
    char *bp = trim_alloc(pds);
    size_t bl = strlen(bp);
    while (bl > 0 && bp[bl-1] == '/') bp[--bl] = '\0';
    char *endpoint = xfmt("%s/xrpc/com.atproto.repo.applyWrites", bp);
    free(bp);
    Buffer body = {0};
    buf_cstr(&body, "{\"repo\":");
    t_json_write_string(&body, repo);
    buf_cstr(&body, ",\"validate\":true,\"writes\":[");
    for (int i = start; i < end; ++i) {
        if (i > start) buf_char(&body, ',');
        buf_cstr(&body, "{\"$type\":\"com.atproto.repo.applyWrites#update\",\"collection\":");
        t_json_write_string(&body, collection);
        buf_cstr(&body, ",\"rkey\":");
        t_json_write_string(&body, fixes[i].RKey);
        buf_cstr(&body, ",\"value\":");
        json_write_jval(&body, fixes[i].Value);
        buf_char(&body, '}');
    }
    buf_cstr(&body, "]}");
    char *last_err = NULL;
    for (int attempt = 0; attempt < 2; ++attempt) {
        StringMap headers = {0};
        char *auth = xfmt("Bearer %s", sess->AccessJwt);
        map_set_cstr(&headers, "Authorization", auth);
        Buffer resp = {0};
        int status = 0;
        char *e = NULL;
        bool ok = teal_http_post(hc, endpoint, body.data, &headers, &resp, &status, &e);
        free(resp.data); free(auth);
        for (size_t hi = 0; hi < headers.cap; ++hi) {
            if (headers.entries[hi].key) { free(headers.entries[hi].key); if (headers.entries[hi].val) free(headers.entries[hi].val); }
        }
        free(headers.entries);
        if (ok) { free(body.data); free(endpoint); return true; }
        free(last_err);
        last_err = e;
        if (status == 401 && attempt == 0) {
            char *rerr = NULL;
            if (!refresh_at_session(hc, pds, sess, &rerr)) {
                if (err) *err = xfmt("refresh session: %s", rerr ? rerr : "failed");
                free(rerr); free(last_err); free(body.data); free(endpoint);
                return false;
            }
            continue;
        }
        break;
    }
    if (err) *err = last_err ? last_err : xstrdup("request failed");
    else free(last_err);
    free(body.data); free(endpoint);
    return false;
}

static bool run_fix_durations(int argc, char **argv, char **err_out)
{
    char *spotifyDir = env_first("SPOTIFY_EXPORT_DIR", "SPOTIFY_DIR");
    char *handle = env_first("BSKY_HANDLE", "ATP_HANDLE");
    char *appPassword = env_first("BSKY_APP_PASSWORD", "ATP_APP_PASSWORD");
    char *repoFlag = xstrdup(DEFAULT_REPO);
    char *collFlag = xstrdup(DEFAULT_COLLECTION);
    char *pdsFlag = xstrdup("");
    char *cachePath = xstrdup("cache.json");
    bool dryRun = false, quiet = false;
    int batchSize = 200, workers = 8;
    double timeout = DEFAULT_HTTP_TIMEOUT;
    FlagDef defs[] = {
        {"spotify-dir", F_STR, &spotifyDir, false},
        {"handle", F_STR, &handle, false},
        {"app-password", F_STR, &appPassword, false},
        {"repo", F_STR, &repoFlag, false},
        {"collection", F_STR, &collFlag, false},
        {"pds", F_STR, &pdsFlag, false},
        {"cache", F_STR, &cachePath, false},
        {"dry-run", F_BOOL, &dryRun, false},
        {"batch-size", F_INT, &batchSize, false},
        {"workers", F_INT, &workers, false},
        {"timeout", F_DUR, &timeout, false},
        {"quiet", F_BOOL, &quiet, false},
    };
    char *perr = NULL;
    int start = 1;
    if (!parse_flags(argc, argv, defs, sizeof(defs)/sizeof(defs[0]), &start, &perr)) {
        if (err_out) *err_out = perr;
        return false;
    }
    char *dir = trim_alloc(spotifyDir);
    if (!*dir) { if (err_out) *err_out = xstrdup("missing -spotify-dir (or SPOTIFY_EXPORT_DIR)"); free(dir); return false; }
    if (timeout <= 0) { if (err_out) *err_out = xstrdup("-timeout must be greater than zero"); free(dir); return false; }
    if (batchSize < 1 || batchSize > 200) { if (err_out) *err_out = xstrdup("-batch-size must be between 1 and 200"); free(dir); return false; }
    if (workers < 1) { if (err_out) *err_out = xstrdup("-workers must be at least 1"); free(dir); return false; }
    char *collection = trim_alloc(collFlag);
    if (!*collection) { if (err_out) *err_out = xstrdup("-collection must not be empty"); free(dir); free(collection); return false; }
    char *handleTrim = trim_alloc(handle);
    char *passTrim = trim_alloc(appPassword);
    if (!dryRun) {
        if (!*handleTrim) { if (err_out) *err_out = xstrdup("missing -handle (or BSKY_HANDLE) for applying updates"); free(dir); free(collection); free(handleTrim); free(passTrim); return false; }
        if (!*passTrim) { if (err_out) *err_out = xstrdup("missing -app-password (or BSKY_APP_PASSWORD) for applying updates"); free(dir); free(collection); free(handleTrim); free(passTrim); return false; }
    }
    FixStats stats = {0};
    StringMap trackDurations = {0};
    char *lerr = NULL;
    if (!load_spotify_durations_q(dir, &stats, &trackDurations, quiet, &lerr)) {
        if (err_out) *err_out = lerr;
        return false;
    }

    TealHttp hc = { .timeout_secs = timeout };
    char *identifier = xstrdup(*handleTrim ? handleTrim : "");
    if (!*identifier) { free(identifier); identifier = trim_alloc(repoFlag); }
    if (!*identifier) { if (err_out) *err_out = xstrdup("missing -handle or -repo"); return false; }
    char *did = NULL, *resolvedHandle = NULL, *pds = NULL, *iderr = NULL;
    if (!teal_resolve_identity(&hc, identifier, pdsFlag, &did, &resolvedHandle, &pds, &iderr)) {
        if (err_out) *err_out = iderr ? iderr : xstrdup("resolve identity failed");
        return false;
    }
    if (!quiet) {
        if (resolvedHandle && *resolvedHandle) fprintf(stderr, "using @%s (%s) on %s\n", resolvedHandle, did, pds);
        else fprintf(stderr, "using %s on %s\n", did, pds);
    }

    RawRecordVec records = {0};
    char *rerr = NULL;
    if (!list_raw_records(&hc, pds, did, collection, quiet, &records, &rerr)) {
        if (err_out) *err_out = rerr;
        return false;
    }
    stats.RecordsListed = (int)records.count;

    DurationFix *fixes = NULL;
    int nfixes = 0, fixcap = 0;
    for (size_t ri = 0; ri < records.count; ++ri) {
        JVal *obj = records.items[ri].Value;
        if (!obj || obj->type != J_OBJECT) continue;
        char *trackID = spotify_track_id(j_str(obj, "originUri"));
        if (!*trackID) { free(trackID); continue; }
        stats.SpotifyOrigin++;
        double d = 0;
        if (record_duration_seconds(obj, &d) && d > 0 && d <= 86400) {
            stats.AlreadyValid++;
            free(trackID);
            continue;
        }
        stats.MissingDuration++;
        bool found = false;
        intptr_t secs = (intptr_t)map_get(&trackDurations, trackID);
        (void)found;
        if (secs == 0) {
            // distinguish absent from zero via map_has
            if (!map_has(&trackDurations, trackID)) { stats.Unmatched++; free(trackID); continue; }
        }
        char *rkey = rkey_from_uri(records.items[ri].URI);
        if (!*rkey) { stats.Unmatched++; free(trackID); free(rkey); continue; }
        jval_set_duration(obj, (double)secs);
        DurationFix f = {0};
        f.URI = xstrdup(records.items[ri].URI);
        f.RKey = rkey;
        f.TrackName = xstrdup(j_str(obj, "trackName"));
        f.TrackID = trackID;
        f.Duration = (int64_t)secs;
        f.Value = obj;
        if (nfixes == fixcap) { fixcap = fixcap ? fixcap * 2 : 64; fixes = realloc(fixes, (size_t)fixcap * sizeof(DurationFix)); }
        fixes[nfixes++] = f;
        stats.Matched++;
    }

    if (!quiet || dryRun) {
        fprintf(stderr, "spotify: %d entries from %d files, %d tracks (%d entries skipped)\n", stats.SpotifyEntries, stats.Files, stats.Tracks, stats.SpotifySkipped);
        fprintf(stderr, "records: %d listed, %d spotify-origin, %d already valid, %d missing/invalid, %d matched, %d unmatched\n",
                stats.RecordsListed, stats.SpotifyOrigin, stats.AlreadyValid, stats.MissingDuration, stats.Matched, stats.Unmatched);
        int sample = nfixes > 10 ? 10 : nfixes;
        for (int i = 0; i < sample; ++i) {
            fprintf(stderr, "  %s — %s → %llds\n", fixes[i].TrackID, t_safe(fixes[i].TrackName), (long long)fixes[i].Duration);
        }
    }
    if (nfixes == 0) {
        if (!quiet || dryRun) fprintf(stderr, "fix-durations: nothing to update\n");
        return true;
    }
    if (dryRun) {
        fprintf(stderr, "fix-durations: dry run, would update %d records\n", nfixes);
        return true;
    }

    AtSession sess = {0};
    char *serr = NULL;
    if (!create_at_session(&hc, pds, *handleTrim ? handleTrim : handle, passTrim, &sess, &serr)) {
        if (err_out) *err_out = xfmt("login: %s", serr ? serr : "failed");
        return false;
    }
    if (sess.DID && *sess.DID) { free(did); did = xstrdup(sess.DID); }
    if (!quiet) {
        const char *who = (sess.Handle && *sess.Handle) ? sess.Handle : ((resolvedHandle && *resolvedHandle) ? resolvedHandle : did);
        fprintf(stderr, "logged in as %s\n", who);
    }
    int totalBatches = (nfixes + batchSize - 1) / batchSize;
    int updated = 0;
    for (int batch = 0; batch < totalBatches; ++batch) {
        int s = batch * batchSize;
        int e = s + batchSize;
        if (e > nfixes) e = nfixes;
        char *berr = NULL;
        if (!apply_writes_batch(&hc, pds, did, &sess, collection, fixes, s, e, &berr)) {
            if (err_out) *err_out = xfmt("update records %d-%d: %s", s + 1, e, berr ? berr : "failed");
            free(berr);
            return false;
        }
        updated += e - s;
        int batchDone = updated / batchSize;
        if (!quiet && (batchDone % 10 == 0 || updated >= nfixes)) {
            fprintf(stderr, "fix-durations: updated %d/%d records\n", updated, nfixes);
        }
    }
    char *cerr = NULL;
    if (!t_file_exists(cachePath)) {
        if (!quiet) fprintf(stderr, "cache: %s not found, skipping local cache update\n", cachePath);
    } else {
        TealDataCache *cd = NULL;
        if (!teal_cache_load(cachePath, &cd, &cerr)) {
            if (!quiet) fprintf(stderr, "cache: update %s: %s\n", cachePath, cerr ? cerr : "error");
            free(cerr);
        } else {
            int upd = 0;
            for (int fi = 0; fi < nfixes; ++fi) {
                for (size_t pi = 0; pi < cd->Plays.count; ++pi) {
                    if (strcmp(t_safe(cd->Plays.items[pi].URI), fixes[fi].URI) == 0) {
                        cd->Plays.items[pi].Duration = (double)fixes[fi].Duration;
                        upd++;
                    }
                }
            }
            if (upd > 0) {
                cd->Meta.InvalidDurations -= upd;
                if (cd->Meta.InvalidDurations < 0) cd->Meta.InvalidDurations = 0;
                cd->Meta.SyncedAt = t_now_time();
                char *sverr = NULL;
                if (!teal_cache_save(cachePath, cd, &sverr)) {
                    if (!quiet) fprintf(stderr, "cache: update %s: %s\n", cachePath, sverr ? sverr : "error");
                    free(sverr);
                } else if (!quiet) {
                    fprintf(stderr, "cache: updated durations in %s\n", cachePath);
                }
            }
        }
    }
    if (!quiet) fprintf(stderr, "fix-durations: updated %d records\n", nfixes);
    return true;
}

/* ---------------- main run ---------------- */
static char *tz_label_now(Time now)
{
    time_t s = (time_t)now.sec;
    struct tm tm;
    localtime_r(&s, &tm);
    char zone[64] = {0};
    strftime(zone, sizeof(zone), "%Z", &tm);
    int offset = tz_offset_at(now);
    char *off = t_format_offset(offset);
    char *out = xfmt("%s (UTC%s)", zone[0] ? zone : "UTC", off);
    free(off);
    return out;
}

static bool flag_was_set(const FlagDef *defs, size_t n, const char *name)
{
    for (size_t i = 0; i < n; ++i) if (strcmp(defs[i].name, name) == 0) return defs[i].set;
    return false;
}

static bool run_main(int argc, char **argv, char **err_out)
{
    char *atFlag = xstrdup("");
    char *repoFlag = xstrdup(DEFAULT_REPO);
    char *collFlag = xstrdup(DEFAULT_COLLECTION);
    char *pdsFlag = xstrdup("");
    char *outFlag = xstrdup("index.html");
    char *tzFlag = xstrdup("Local");
    char *titleFlag = xstrdup("");
    int topFlag = 15, recentFlag = 30, maxFlag = 0, lyricsTopFlag = 20;
    bool fullLogFlag = false, incremental = true, fullFetch = false, quietFlag = false, versionFlag = false;
    bool liveFlag = true;
    char *statusColl = xstrdup(DEFAULT_STATUS_COLL);
    char *statusRKey = xstrdup(DEFAULT_STATUS_RKEY);
    bool offlineFlag = false;
    char *cacheFlag = xstrdup("");
    bool lastfmFlag = true, lastfmRefresh = false;
    char *lastfmAPIKey = env_first("LASTFM_API_KEY", "LASTFM_KEY");
    bool artworkFlag = true, artworkRefresh = false, tryMissigArt = false, tryMissingArt = false, dynamicTheme = true;
    char *artworkDirFlag = xstrdup("");
    char *jellyfinURL = env_or("JELLYFIN_URL", "");
    char *jellyfinKey = env_first("JELLYFIN_API_KEY", "JELLYFIN_TOKEN");
    bool lyricsFlag = true, lyricsRefresh = false, playlistsFlag = true, daylistRefresh = false, daylistRebuild = false, genreRefresh = false, youtubeFlag = false;
    char *playlistsDirF = xstrdup("");
    char *audioDBKey = env_or("THEAUDIODB_API_KEY", "123");
    char *discogsToken = env_or("DISCOGS_TOKEN", "");
    double timeoutFlag = DEFAULT_HTTP_TIMEOUT;
    FlagDef defs[] = {
        {"at", F_STR, &atFlag, false},
        {"repo", F_STR, &repoFlag, false},
        {"collection", F_STR, &collFlag, false},
        {"pds", F_STR, &pdsFlag, false},
        {"out", F_STR, &outFlag, false},
        {"tz", F_STR, &tzFlag, false},
        {"title", F_STR, &titleFlag, false},
        {"top", F_INT, &topFlag, false},
        {"recent", F_INT, &recentFlag, false},
        {"full-log", F_BOOL, &fullLogFlag, false},
        {"max-records", F_INT, &maxFlag, false},
        {"incremental", F_BOOL, &incremental, false},
        {"full-fetch", F_BOOL, &fullFetch, false},
        {"timeout", F_DUR, &timeoutFlag, false},
        {"quiet", F_BOOL, &quietFlag, false},
        {"version", F_BOOL, &versionFlag, false},
        {"live", F_BOOL, &liveFlag, false},
        {"status-collection", F_STR, &statusColl, false},
        {"status-rkey", F_STR, &statusRKey, false},
        {"offline", F_BOOL, &offlineFlag, false},
        {"cache", F_STR, &cacheFlag, false},
        {"lastfm", F_BOOL, &lastfmFlag, false},
        {"lastfm-api-key", F_STR, &lastfmAPIKey, false},
        {"lastfm-refresh", F_BOOL, &lastfmRefresh, false},
        {"artwork", F_BOOL, &artworkFlag, false},
        {"artwork-dir", F_STR, &artworkDirFlag, false},
        {"artwork-refresh", F_BOOL, &artworkRefresh, false},
        {"try-missig-art", F_BOOL, &tryMissigArt, false},
        {"try-missing-art", F_BOOL, &tryMissingArt, false},
        {"dynamic-theme", F_BOOL, &dynamicTheme, false},
        {"jellyfin-url", F_STR, &jellyfinURL, false},
        {"jellyfin-api-key", F_STR, &jellyfinKey, false},
        {"lyrics", F_BOOL, &lyricsFlag, false},
        {"lyrics-top", F_INT, &lyricsTopFlag, false},
        {"lyrics-refresh", F_BOOL, &lyricsRefresh, false},
        {"playlists", F_BOOL, &playlistsFlag, false},
        {"playlists-dir", F_STR, &playlistsDirF, false},
        {"daylist-refresh", F_BOOL, &daylistRefresh, false},
        {"daylist-rebuild-all", F_BOOL, &daylistRebuild, false},
        {"genre-refresh", F_BOOL, &genreRefresh, false},
        {"youtube", F_BOOL, &youtubeFlag, false},
        {"audiodb-key", F_STR, &audioDBKey, false},
        {"discogs-token", F_STR, &discogsToken, false},
    };
    char *perr = NULL;
    int start = 1;
    if (!parse_flags(argc, argv, defs, sizeof(defs)/sizeof(defs[0]), &start, &perr)) {
        if (err_out) *err_out = perr;
        return false;
    }
    bool tryMissing = tryMissigArt || tryMissingArt;
    #define WAS_SET(nm) flag_was_set(defs, sizeof(defs)/sizeof(defs[0]), nm)
    if (versionFlag) { printf("%s %s\n", APP_NAME, APP_VERSION); return true; }
    if (tryMissing && offlineFlag) { if (err_out) *err_out = xstrdup("-try-missig-art cannot be used with -offline"); return false; }
    if (tryMissing && !artworkFlag) { if (err_out) *err_out = xstrdup("-try-missig-art requires -artwork=true"); return false; }
    if (tryMissing && !quietFlag) {
        char *ju = trim_alloc(jellyfinURL), *jk = trim_alloc(jellyfinKey);
        if (!*ju || !*jk) fprintf(stderr, "try-missig-art: Jellyfin is not configured; retrying with online sources only\n");
        free(ju); free(jk);
    }
    if (topFlag < 1) { if (err_out) *err_out = xstrdup("-top must be at least 1"); return false; }
    if (recentFlag < 0) { if (err_out) *err_out = xstrdup("-recent must be zero or greater"); return false; }
    if (maxFlag < 0) { if (err_out) *err_out = xstrdup("-max-records must be zero or greater"); return false; }
    if (lyricsTopFlag < 1) { if (err_out) *err_out = xstrdup("-lyrics-top must be at least 1"); return false; }
    if (!playlistsFlag && (daylistRefresh || daylistRebuild)) { if (err_out) *err_out = xstrdup("-daylist-refresh and -daylist-rebuild-all require -playlists=true"); return false; }
    if (timeoutFlag <= 0) { if (err_out) *err_out = xstrdup("-timeout must be greater than zero"); return false; }

    char *cachePath = trim_alloc(cacheFlag);
    if (!*cachePath) {
        char *od = path_dir(outFlag);
        char *cp = t_path_join(od, "cache.json");
        free(od); free(cachePath);
        cachePath = cp;
    }
    TealDataCache *data = NULL;
    char *cacheErr = NULL;
    bool cacheOk = teal_cache_load(cachePath, &data, &cacheErr);
    if (!cacheOk) {
        if (offlineFlag) {
            if (err_out) *err_out = xfmt("load -cache %c%s%c: %s", '"', cachePath, '"', cacheErr ? cacheErr : "error");
            return false;
        }
        if (!quietFlag) fprintf(stderr, "warning: ignoring cache %s: %s\n", cachePath, cacheErr ? cacheErr : "error");
        data = teal_cache_new_empty();
        free(cacheErr);
        cacheErr = NULL;
    }
    PlayVec cachedPlays = data->Plays;

    char *tzName = NULL;
    if (offlineFlag && !WAS_SET("tz") && data->Meta.TZ && *data->Meta.TZ) tzName = xstrdup(data->Meta.TZ);
    else tzName = xstrdup(tzFlag);
    char *tzErr = NULL;
    if (!tz_set_location(tzName, &tzErr)) {
        if (err_out) *err_out = xfmt("invalid -tz %c%s%c: %s", '"', tzName, '"', tzErr ? tzErr : "unknown time zone");
        return false;
    }

    char *liveCollection = trim_alloc(statusColl);
    char *liveRKey = trim_alloc(statusRKey);
    if (offlineFlag) {
        if (!WAS_SET("status-collection") && data->Meta.StatusCollection && *data->Meta.StatusCollection) {
            free(liveCollection); liveCollection = trim_alloc(data->Meta.StatusCollection);
        }
        if (!WAS_SET("status-rkey") && data->Meta.StatusRKey && *data->Meta.StatusRKey) {
            free(liveRKey); liveRKey = trim_alloc(data->Meta.StatusRKey);
        }
    }
    if (liveFlag && (!*liveCollection || !*liveRKey)) {
        if (err_out) *err_out = xstrdup("-status-collection and -status-rkey must not be empty when -live is set");
        return false;
    }

    TealHttp hc = { .timeout_secs = timeoutFlag };
    char *did = NULL, *handle = NULL, *pds = NULL, *collection = NULL;
    PlayVec plays = {0};
    int skipped = 0, invalidDurations = 0;
    ToolkitUseInfo toolkitInfo = {0};
    RockskyVec *rockskyItems = NULL;
    StringMap *ytMetaByAlbum = NULL;
    char *toolkitMode = xstrdup("");
    int toolkitImported = 0;

    if (offlineFlag) {
        char *mdid = trim_alloc(data->Meta.DID), *mcol = trim_alloc(data->Meta.Collection);
        if (!*mdid || !*mcol) {
            if (err_out) *err_out = xfmt("-offline cache %c%s%c has no repo metadata; run once without -offline first", '"', cachePath, '"');
            return false;
        }
        free(mdid); free(mcol);
        did = xstrdup(data->Meta.DID ? data->Meta.DID : "");
        handle = xstrdup(data->Meta.Handle ? data->Meta.Handle : "");
        pds = xstrdup(data->Meta.PDS ? data->Meta.PDS : "");
        collection = xstrdup(data->Meta.Collection ? data->Meta.Collection : "");
        plays = data->Plays;
        skipped = data->Meta.Skipped;
        invalidDurations = data->Meta.InvalidDurations;
        if (!quietFlag) {
            char *iso = t_go_iso(data->Meta.SyncedAt);
            fprintf(stderr, "using %zu cached plays from %s (synced %s)\n", plays.count, cachePath, iso);
            free(iso);
        }
    } else {
        char *repo = xstrdup(repoFlag);
        collection = xstrdup(collFlag);
        char *atTrim = trim_alloc(atFlag);
        if (*atTrim) {
            char *ar = NULL, *ac = NULL, *aerr = NULL;
            teal_parse_at_uri(atTrim, &ar, &ac, &aerr);
            if (aerr) {
                if (err_out) *err_out = aerr;
                return false;
            }
            free(repo); repo = xstrdup(ar ? ar : "");
            free(collection); collection = xstrdup(ac ? ac : "");
            free(ar); free(ac);
        }
        char *rt = trim_alloc(repo), *ct = trim_alloc(collection);
        if (!*rt || !*ct) { if (err_out) *err_out = xstrdup("repo and collection must not be empty"); return false; }
        char *iderr = NULL;
        if (!teal_resolve_identity(&hc, rt, pdsFlag, &did, &handle, &pds, &iderr)) {
            if (err_out) *err_out = iderr ? iderr : xstrdup("identity resolution failed");
            return false;
        }
        if (!quietFlag) fprintf(stderr, "using PDS %s\n", pds);
        bool useIncremental = incremental && !fullFetch && cacheOk && data->Version == 3 && cachedPlays.count > 0 &&
            t_equal_fold(data->Meta.DID ? data->Meta.DID : "", did) && strcmp(data->Meta.Collection ? data->Meta.Collection : "", ct) == 0;
        if (useIncremental && !quietFlag) {
            char *iso = t_go_iso(data->Meta.SyncedAt);
            fprintf(stderr, "incremental fetch: using %zu cached plays from %s (synced %s)\n", cachedPlays.count, cachePath, iso);
            free(iso);
        } else if (incremental && !fullFetch && !quietFlag) {
            fprintf(stderr, "incremental fetch unavailable for this cache; fetching the full collection\n");
        }
        StringMap stopAt = {0};
        if (useIncremental) {
            for (size_t i = 0; i < cachedPlays.count; ++i) {
                if (cachedPlays.items[i].URI && *cachedPlays.items[i].URI) map_set_bool(&stopAt, cachedPlays.items[i].URI, true);
            }
        }
        PlayVec *fetched = NULL;
        int fskipped = 0, finvalid = 0;
        char *ferr = NULL;
        if (!teal_fetch_plays(&hc, pds, did, collection, maxFlag, quietFlag, useIncremental ? &stopAt : NULL, &fetched, &fskipped, &finvalid, &ferr)) {
            if (err_out) *err_out = ferr ? ferr : xstrdup("fetch plays failed");
            return false;
        }
        teal_merge_cached_metadata(fetched, &cachedPlays);
        if (useIncremental) {
            PlayVec *merged = teal_merge_incremental_plays(&cachedPlays, fetched);
            plays = *merged;
            skipped = fskipped + data->Meta.Skipped;
            invalidDurations = finvalid + data->Meta.InvalidDurations;
            if (!quietFlag) fprintf(stderr, "incremental fetch: %zu new records, %zu total plays\n", fetched->count, plays.count);
        } else {
            plays = *fetched;
            skipped = fskipped;
            invalidDurations = finvalid;
        }

        char *terr = NULL;
        if (!teal_fetch_toolkit_use(&hc, pds, did, quietFlag, &toolkitInfo, &terr) && terr && !quietFlag) {
            fprintf(stderr, "toolkit.use: %s\n", terr);
        }
        free(terr); terr = NULL;
        char *rerr = NULL;
        rockskyItems = teal_fetch_rocksky(&hc, pds, did, quietFlag, &rerr);
        if (rerr && !quietFlag) fprintf(stderr, "rocksky.scrobble: %s\n", rerr);
        free(rerr);
        if (rockskyItems && rockskyItems->count > 0 && toolkitInfo.Mode && *toolkitInfo.Mode) {
            teal_mark_imported_plays(&plays, rockskyItems, toolkitInfo.Mode);
        }
        teal_apply_youtube_cache(&data->YouTube, &plays);
        if (youtubeFlag && toolkitInfo.Mode && t_equal_fold(toolkitInfo.Mode, "youtube")) {
            ytMetaByAlbum = teal_enrich_youtube(&hc, &plays, &data->YouTube, quietFlag);
        }
        free(data->Meta.Handle); data->Meta.Handle = xstrdup(t_safe(handle));
        free(data->Meta.DID); data->Meta.DID = xstrdup(t_safe(did));
        free(data->Meta.Collection); data->Meta.Collection = xstrdup(t_safe(collection));
        free(data->Meta.PDS); data->Meta.PDS = xstrdup(t_safe(pds));
        free(data->Meta.TZ); data->Meta.TZ = xstrdup(tzName);
        data->Meta.RecordCount = (int)plays.count;
        data->Meta.Skipped = skipped;
        data->Meta.InvalidDurations = invalidDurations;
        free(data->Meta.StatusCollection); data->Meta.StatusCollection = xstrdup(liveCollection);
        free(data->Meta.StatusRKey); data->Meta.StatusRKey = xstrdup(liveRKey);
        data->Meta.SyncedAt = t_now_time();
        free(data->Meta.ToolkitMode); data->Meta.ToolkitMode = xstrdup(toolkitInfo.Mode ? toolkitInfo.Mode : "");
        data->Meta.ToolkitImported = toolkitInfo.RecordsImported;
        data->Meta.RockskyScrobbleCount = rockskyItems ? (int)rockskyItems->count : 0;
        data->Plays = plays;
        free(toolkitMode); toolkitMode = xstrdup(toolkitInfo.Mode ? toolkitInfo.Mode : "");
        toolkitImported = toolkitInfo.RecordsImported;
    }
    (void)toolkitMode; (void)toolkitImported;

    Time now = t_now_time();
    char *tzLabel = tz_label_now(now);
    PageMeta m = {0};
    m.Handle = handle;
    m.DID = did;
    m.Collection = collection;
    m.ATURI = xfmt("at://%s/%s", t_safe(did), t_safe(collection));
    m.PDS = pds;
    m.TZLabel = tzLabel;
    m.GeneratedAt = now;
    m.RecordCount = (int)plays.count;
    m.Skipped = skipped;
    m.InvalidDurations = invalidDurations;
    m.Live = liveFlag;
    m.StatusCollection = liveCollection;
    m.StatusRKey = liveRKey;

    TealPageData *page = teal_build_page(&plays, &m, topFlag, recentFlag, fullLogFlag, titleFlag);
    StringMap lastfmLinks = {0}, lastfmKnown = {0};
    bool haveLastfm = false;
    StringMap artworkEntries = {0};
    StringMap *lyricsEntries = &data->Lyrics;
    GenreCache *genreEntries = data->Genres;
    char *outDir = path_dir(outFlag);
    char *artDir = trim_alloc(artworkDirFlag);
    if (!*artDir) { free(artDir); artDir = t_path_join(outDir, "artwork"); }

    if (artworkFlag && !page->Empty) {
        char *absOutDir = path_abs(outDir);
        char *absArtDir = path_abs(artDir);
        ArtworkConfig cfg = {0};
        cfg.Dir = absArtDir;
        cfg.Prefix = t_rel_url(absOutDir, absArtDir);
        cfg.JellyfinURL = jellyfinURL;
        cfg.JellyfinKey = jellyfinKey;
        cfg.AudioDBKey = audioDBKey;
        cfg.DiscogsToken = discogsToken;
        cfg.YouTube = ytMetaByAlbum;
        cfg.Refresh = (artworkRefresh || tryMissing) && !offlineFlag;
        cfg.OnlyMissing = tryMissing;
        cfg.Offline = offlineFlag;
        cfg.RetryAfter = 7.0 * 86400.0;
        cfg.Quiet = quietFlag;
        ArtworkResult result = {0};
        char *aerr = NULL;
        if (!teal_resolve_artwork(&hc, &cfg, &plays, &result, &aerr)) {
            if (!quietFlag) fprintf(stderr, "artwork: %s\n", aerr ? aerr : "error");
            free(aerr);
        } else {
            teal_apply_artwork(page, &result);
            teal_store_artwork_metadata(&plays, &result.Entries);
            artworkEntries = result.Entries;
            if (dynamicTheme) teal_apply_artwork_theme(page, &result, &plays);
        }
    }
    if (lyricsFlag && !page->Empty) {
        LyricsConfig cfg = {0};
        cfg.JellyfinURL = jellyfinURL;
        cfg.JellyfinKey = jellyfinKey;
        cfg.TopN = lyricsTopFlag;
        cfg.Offline = offlineFlag;
        cfg.Refresh = lyricsRefresh && !offlineFlag;
        cfg.Quiet = quietFlag;
        LyricsResult result = {0};
        if (teal_resolve_lyrics(&hc, &cfg, &plays, &data->Lyrics, &result)) {
            teal_apply_lyrics(page, &result);
            lyricsEntries = &result.Entries;
            if (!quietFlag && result.Songs.count > 0) {
                int shown = 0;
                for (size_t i = 0; i < result.Songs.count; ++i) shown += (int)result.Songs.items[i].Lines.count;
                fprintf(stderr, "lyrics: %d distinct lines from %zu songs across %d plays (%d shown in %zu columns)\n",
                        result.Distinct, result.Songs.count, result.Plays, shown, result.Songs.count);
            }
        }
    }
    if (lastfmFlag && !page->Empty) {
        StringMap known = {0};
        for (size_t i = 0; i < data->Known.cap; ++i) {
            if (!data->Known.entries[i].key) continue;
            bool found = false;
            bool val = map_get_bool(&data->Known, data->Known.entries[i].key, &found);
            if (found) map_set_bool(&known, data->Known.entries[i].key, val);
        }
        StringMap *cached = teal_cached_lastfm_links(&plays);
        for (size_t i = 0; i < cached->cap; ++i) {
            if (!cached->entries[i].key) continue;
            bool found = false;
            bool val = map_get_bool(cached, cached->entries[i].key, &found);
            if (found) {
                bool kfound = false;
                map_get_bool(&known, cached->entries[i].key, &kfound);
                if (!kfound || val) map_set_bool(&known, cached->entries[i].key, val);
            }
        }
        LastfmConfig cfg = {0};
        cfg.APIKey = lastfmAPIKey;
        cfg.Known = &known;
        cfg.CachedLinks = teal_cached_lastfm_link_map(&plays);
        cfg.Offline = offlineFlag;
        cfg.Refresh = lastfmRefresh && !offlineFlag;
        cfg.Quiet = quietFlag;
        LastfmResult result = {0};
        if (teal_resolve_lastfm(&hc, &cfg, page, &result)) {
            teal_apply_lastfm(page, &result, cachePath);
            lastfmLinks = result.Links;
            lastfmKnown = known;
            haveLastfm = true;
        }
    }
    if (playlistsFlag && !page->Empty) {
        GenreConfig gcfg = {0};
        gcfg.JellyfinURL = jellyfinURL;
        gcfg.JellyfinKey = jellyfinKey;
        gcfg.AudioDBKey = audioDBKey;
        gcfg.Offline = offlineFlag;
        gcfg.Refresh = genreRefresh && !offlineFlag;
        gcfg.Quiet = quietFlag;
        GenreResult gres = teal_resolve_genres(&hc, &gcfg, &plays, data->Genres);
        genreEntries = gres.Entries ? gres.Entries : teal_genre_new();
        if (!quietFlag) {
            fprintf(stderr, "genres: %d tracks (%d cached, %d Jellyfin, %d fallback, %d missing)\n",
                    gres.Total, gres.Cached, gres.Jellyfin, gres.Fallback, gres.Missing);
        }
    }
    if (!genreEntries) genreEntries = teal_genre_new();
    if (!offlineFlag) {
        TealDataCache *built = teal_cache_build(data->Meta, &plays,
                                                haveLastfm ? &lastfmLinks : NULL,
                                                haveLastfm ? &lastfmKnown : NULL,
                                                &artworkEntries, data);
        built->Lyrics = *lyricsEntries;
        built->Genres = genreEntries;
        char *sverr = NULL;
        if (!teal_cache_save(cachePath, built, &sverr)) {
            if (!quietFlag) fprintf(stderr, "cache: %s\n", sverr ? sverr : "save failed");
            free(sverr);
        }
        data = built;
    }
    if (playlistsFlag && !page->Empty) {
        char *playlistsDir = trim_alloc(playlistsDirF);
        if (!*playlistsDir) { free(playlistsDir); playlistsDir = t_path_join(outDir, "playlists"); }
        PlaylistConfig pcfg = {0};
        pcfg.OutputPath = xstrdup(outFlag);
        pcfg.Dir = playlistsDir;
        pcfg.ArtworkDir = xstrdup(artDir);
        pcfg.Now = now;
        pcfg.RefreshToday = daylistRefresh;
        pcfg.RebuildAll = daylistRebuild;
        pcfg.Genres = genreEntries;
        pcfg.ArtworkEntries = artworkEntries;
        pcfg.LastFMLinks = page->LastFMLinks;
        PlaylistSummaryVec summaries = {0}, genrePlaylists = {0};
        DaylistLinkVec daylistArchive = {0};
        char *dirLabel = NULL;
        char *perr2 = NULL;
        if (!teal_generate_playlists(&plays, &pcfg, &summaries, &genrePlaylists, &daylistArchive, &dirLabel, &perr2)) {
            if (err_out) *err_out = perr2 ? perr2 : xstrdup("generate playlists failed");
            return false;
        }
        page->PlaylistsEnabled = true;
        page->Playlists = summaries;
        page->GenrePlaylists = genrePlaylists;
        page->DaylistArchive = daylistArchive;
        if (!quietFlag) {
            fprintf(stderr, "wrote playlists under %s (%zu playlists, %zu genre mixes)\n", t_safe(dirLabel), summaries.count, genrePlaylists.count);
        }
    }
    char *werr = NULL;
    if (!teal_write_page(outFlag, page, &werr)) {
        if (err_out) *err_out = werr ? werr : xstrdup("write page failed");
        return false;
    }
    if (!quietFlag) fprintf(stderr, "wrote %s (%zu plays)\n", outFlag, plays.count);
    return true;
}

int main(int argc, char **argv)
{
    load_dotenv(".env");
    char *err = NULL;
    if (argc > 1 && strcmp(argv[1], "fix-durations") == 0) {
        if (!run_fix_durations(argc - 1, argv + 1, &err)) {
            fprintf(stderr, "%s fix-durations: %s\n", APP_NAME, err ? err : "error");
            return 1;
        }
        return 0;
    }
    if (!run_main(argc, argv, &err)) {
        fprintf(stderr, "%s: %s\n", APP_NAME, err ? err : "error");
        return 1;
    }
    return 0;
}
