#define _GNU_SOURCE
#include "musicStats.h"
#include "common_atproto.h"
#include <glob.h>
#include <unistd.h>
#include <libgen.h>
#define FLAG_IMPLEMENTATION
#include "flag.h"
#include "cli_flags.h"

#define APP_NAME "musicStats"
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

/* ---------------- flag and duration helpers ---------------- */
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

enum {
    YEAR_REVIEW_AUTO = 0,
    YEAR_REVIEW_FORCE = 1,
    YEAR_REVIEW_OFF = 2,
    YEAR_REVIEW_ARCHIVE = 3,
    YEAR_REVIEW_YEAR = 4,
};

typedef struct YearList { int *items; size_t count, cap; } YearList;

static void year_list_add(YearList *list, int year)
{
    if (!list || year <= 0) return;
    for (size_t i = 0; i < list->count; ++i) if (list->items[i] == year) return;
    if (list->count == list->cap) {
        list->cap = list->cap ? list->cap * 2 : 16;
        list->items = realloc(list->items, list->cap * sizeof(int));
        if (!list->items) { fprintf(stderr, "out of memory\n"); exit(1); }
    }
    list->items[list->count++] = year;
}

static int cmp_year_desc(const void *a, const void *b)
{
    int x = *(const int *)a, y = *(const int *)b;
    return (y > x) - (y < x);
}

static bool year_list_has(const YearList *list, int year)
{
    for (size_t i = 0; i < list->count; ++i) if (list->items[i] == year) return true;
    return false;
}

static void collect_play_years(const PlayVec *plays, YearList *out)
{
    if (!plays) return;
    for (size_t i = 0; i < plays->count; ++i) {
        int year = t_local_year(plays->items[i].Played);
        if (year > 0) year_list_add(out, year);
    }
}

static void collect_existing_review_years(const char *out_dir, YearList *out)
{
    char *base = xstrdup(out_dir && *out_dir ? out_dir : ".");
    char *pattern = t_path_join(base, "[0-9][0-9][0-9][0-9]/index.html");
    free(base);
    glob_t g;
    memset(&g, 0, sizeof(g));
    int gr = glob(pattern, 0, NULL, &g);
    free(pattern);
    if (gr == 0) {
        for (size_t i = 0; i < g.gl_pathc; ++i) {
            const char *path = g.gl_pathv[i];
            const char *slash = strrchr(path, '/');
            if (!slash || strcmp(slash + 1, "index.html") != 0) continue;
            const char *ys = slash;
            while (ys > path && ys[-1] != '/') ys--;
            if (slash - ys != 4) continue;
            bool digits = true;
            for (int k = 0; k < 4; ++k) if (!isdigit((unsigned char)ys[k])) digits = false;
            if (!digits) continue;
            int year = (ys[0] - '0') * 1000 + (ys[1] - '0') * 100 + (ys[2] - '0') * 10 + (ys[3] - '0');
            year_list_add(out, year);
        }
    }
    globfree(&g);
}

static int parse_year_review_mode(const char *s, int *target_year)
{
    if (target_year) *target_year = 0;
    if (!s || !*s || strcmp(s, "auto") == 0) return YEAR_REVIEW_AUTO;
    if (strcmp(s, "force") == 0) return YEAR_REVIEW_FORCE;
    if (strcmp(s, "off") == 0) return YEAR_REVIEW_OFF;
    if (strcmp(s, "archive") == 0 || strcmp(s, "all") == 0) return YEAR_REVIEW_ARCHIVE;
    if (strlen(s) == 4) {
        bool digits = true;
        for (int i = 0; i < 4; ++i) if (!isdigit((unsigned char)s[i])) digits = false;
        if (digits) {
            int year = (s[0] - '0') * 1000 + (s[1] - '0') * 100 + (s[2] - '0') * 10 + (s[3] - '0');
            if (year >= 1900 && year <= 9999) {
                if (target_year) *target_year = year;
                return YEAR_REVIEW_YEAR;
            }
        }
    }
    return -1;
}

static void print_usage(void *ctx, FILE *stream, bool main_cmd)
{
    cli_print_usage(ctx, stream);
    if (main_cmd) {
        fprintf(stream, "\nSubcommands:\n"
                        "    fix-durations    Repair missing play durations from a Spotify export\n"
                        "    export-playlists Export or update generated playlists on Jellyfin\n");
    }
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

static int cmp_double_asc(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

typedef struct MsSamples {
    double *Items;
    size_t Count, Cap;
} MsSamples;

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
    StringMap samples = {0};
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
            MsSamples *s = map_get(&samples, id);
            if (!s) {
                s = xcalloc(1, sizeof(MsSamples));
                map_set(&samples, id, s);
            }
            if (s->Count == s->Cap) {
                s->Cap = s->Cap ? s->Cap * 2 : 4;
                s->Items = realloc(s->Items, s->Cap * sizeof(double));
            }
            s->Items[s->Count++] = ms;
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
    for (size_t i = 0; i < samples.cap; ++i) {
        if (!samples.entries[i].key) continue;
        MsSamples *s = samples.entries[i].val;
        qsort(s->Items, s->Count, sizeof(double), cmp_double_asc);
        size_t idx = 0;
        if (s->Count <= 2) idx = s->Count - 1;
        else idx = (size_t)((double)(s->Count - 1) * 0.9);
        long long seconds = (long long)llround(s->Items[idx] / 1000.0);
        if (seconds > 0 && seconds <= 86400) map_set(&secs, samples.entries[i].key, (void *)(intptr_t)seconds);
        free(s->Items);
        free(s);
    }
    free(samples.entries);
    *tracks_out = secs;
    stats->Tracks = (int)map_count(tracks_out);
    if (!quiet) fprintf(stderr, "spotify: typical durations for %d tracks ready\n", stats->Tracks);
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


static bool apply_writes_batch(HttpClient *hc, const char *pds, const char *repo,
                               AtSession *sess, const char *collection,
                               const DurationFix *fixes, int start, int end, char **err)
{
    Buffer body = {0};
    buf_cstr(&body, "{\"repo\":");
    t_json_write_string(&body, repo);
    // fm.teal.feed.play is a public lexicon, but PDS hosts may not know it.
    // Disable server-side validation so applyWrites does not reject the
    // record type with "Unknown lexicon type".
    buf_cstr(&body, ",\"validate\":false,\"writes\":[");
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
    bool ok = atproto_post_authed(hc, pds, sess, "com.atproto.repo.applyWrites", body.data, err);
    free(body.data);
    return ok;
}

static bool update_cache_durations(const char *cachePath, const DurationFix *fixes,
                                   int nfixes, bool cacheOnly, bool quiet,
                                   int *updated_out, char **err_out)
{
    if (updated_out) *updated_out = 0;
    if (!t_file_exists(cachePath)) {
        if (cacheOnly) {
            if (err_out) *err_out = xfmt("cache file not found: %s", cachePath);
            return false;
        }
        if (!quiet) fprintf(stderr, "cache: %s not found, skipping local cache update\n", cachePath);
        return true;
    }
    MusicStatsDataCache *cd = NULL;
    char *cerr = NULL;
    if (!musicStats_cache_load(cachePath, &cd, &cerr)) {
        if (cacheOnly) {
            if (err_out) *err_out = xfmt("cache: update %s: %s", cachePath, cerr ? cerr : "error");
            free(cerr);
            return false;
        }
        if (!quiet) fprintf(stderr, "cache: update %s: %s\n", cachePath, cerr ? cerr : "error");
        free(cerr);
        return true;
    }
    if (!quiet) fprintf(stderr, "cache: updating durations in %s\n", cachePath);
    StringMap playByURI = {0};
    for (size_t pi = 0; pi < cd->Plays.count; ++pi) {
        const char *u = t_safe(cd->Plays.items[pi].URI);
        if (*u) map_set(&playByURI, u, (void *)(intptr_t)(pi + 1));
    }
    int upd = 0, invalid = 0;
    for (int fi = 0; fi < nfixes; ++fi) {
        void *slot = map_get(&playByURI, fixes[fi].URI);
        if (!slot) continue;
        size_t pi = (size_t)((intptr_t)slot - 1);
        Play *p = &cd->Plays.items[pi];
        double duration = (double)fixes[fi].Duration;
        if (p->Duration == duration) continue;
        if (!(p->Duration > 0 && p->Duration <= 86400)) invalid++;
        p->Duration = duration;
        upd++;
    }
    for (size_t i = 0; i < playByURI.cap; ++i) free(playByURI.entries[i].key);
    free(playByURI.entries);
    if (upd == 0) return true;
    cd->Meta.InvalidDurations -= invalid;
    if (cd->Meta.InvalidDurations < 0) cd->Meta.InvalidDurations = 0;
    cd->Meta.SyncedAt = t_now_time();
    char *sverr = NULL;
    if (!musicStats_cache_save(cachePath, cd, &sverr)) {
        if (cacheOnly) {
            if (err_out) *err_out = xfmt("cache: update %s: %s", cachePath, sverr ? sverr : "error");
            free(sverr);
            return false;
        }
        if (!quiet) fprintf(stderr, "cache: update %s: %s\n", cachePath, sverr ? sverr : "error");
        free(sverr);
        return true;
    }
    if (updated_out) *updated_out = upd;
    if (!quiet) fprintf(stderr, "cache: updated durations in %s\n", cachePath);
    return true;
}

static bool run_fix_durations(int argc, char **argv, char **err_out)
{
    void *ctx = flag_c_new("musicStats fix-durations");
    bool help = false, short_help = false;
    char *spotifyDirFlag = NULL, *handleFlag = NULL, *appPasswordFlag = NULL;
    char *repoFlag = NULL, *collFlag = NULL, *pdsFlag = NULL, *cachePath = NULL;
    bool dryRun = false, cacheOnly = false, quiet = false;
    uint64_t batchSizeParsed = 200, workersParsed = 8;
    int batchSize = 200;
    char *timeoutStr = NULL;
    double timeout = DEFAULT_HTTP_TIMEOUT;

    flag_c_str_var(ctx, &spotifyDirFlag, "spotify-dir", NULL, "Spotify export directory (or SPOTIFY_EXPORT_DIR / SPOTIFY_DIR)");
    flag_c_str_var(ctx, &handleFlag, "handle", NULL, "AT Protocol handle for login (or BSKY_HANDLE / ATP_HANDLE)");
    flag_c_str_var(ctx, &appPasswordFlag, "app-password", NULL, "AT Protocol app password for login (or BSKY_APP_PASSWORD / ATP_APP_PASSWORD)");
    flag_c_str_var(ctx, &repoFlag, "repo", DEFAULT_REPO, "Repo DID or handle");
    flag_c_str_var(ctx, &collFlag, "collection", DEFAULT_COLLECTION, "Collection NSID");
    flag_c_str_var(ctx, &pdsFlag, "pds", NULL, "PDS base URL (resolved from the DID document when empty)");
    flag_c_str_var(ctx, &cachePath, "cache", "cache.json", "JSON data cache file to update");
    flag_c_bool_var(ctx, &dryRun, "dry-run", false, "Show matches without logging in or writing records");
    flag_c_bool_var(ctx, &cacheOnly, "cache-only", false, "Update cache.json only without logging in or writing records to the PDS");
    flag_c_uint64_var(ctx, &batchSizeParsed, "batch-size", 200, "Records per applyWrites batch (1-200)");
    flag_c_uint64_var(ctx, &workersParsed, "workers", 8, "Worker count (accepted for compatibility; updates run sequentially)");
    flag_c_str_var(ctx, &timeoutStr, "timeout", "30s", "Per-request HTTP timeout (for example 30s, 2m)");
    flag_c_bool_var(ctx, &quiet, "quiet", false, "Suppress progress output");
    flag_c_bool_var(ctx, &help, "help", false, "Show this help message and exit");
    flag_c_bool_var(ctx, &short_help, "h", false, "Short form of -help");

    CliBoolFlag bools[] = {
        {"dry-run", &dryRun}, {"cache-only", &cacheOnly}, {"quiet", &quiet}, {"help", &help}, {"h", &short_help},
    };
    static const char *const value_flags[] = {
        "spotify-dir", "handle", "app-password", "repo", "collection", "pds",
        "cache", "batch-size", "workers", "timeout",
    };
    char *parse_err = NULL;
    bool ok = cli_flag_parse(ctx, argc > 0 ? argc - 1 : 0, argv + 1,
                             bools, sizeof(bools) / sizeof(bools[0]),
                             value_flags, sizeof(value_flags) / sizeof(value_flags[0]),
                             &parse_err);
    if (!ok) {
        char *msg = parse_err ? parse_err : cli_flag_error_text(ctx);
        if (err_out) *err_out = msg; else free(msg);
        flag_c_free(ctx);
        return false;
    }
    if (help || short_help) {
        print_usage(ctx, stdout, false);
        flag_c_free(ctx);
        exit(0);
    }
    flag_c_free(ctx);
    if (!spotifyDirFlag) spotifyDirFlag = env_first("SPOTIFY_EXPORT_DIR", "SPOTIFY_DIR");
    if (!handleFlag) handleFlag = env_first("BSKY_HANDLE", "ATP_HANDLE");
    if (!appPasswordFlag) appPasswordFlag = env_first("BSKY_APP_PASSWORD", "ATP_APP_PASSWORD");
    if (!pdsFlag) pdsFlag = "";
    char *spotifyDir = spotifyDirFlag;
    char *handle = handleFlag;
    char *appPassword = appPasswordFlag;
    if (!parse_duration_seconds(timeoutStr, &timeout)) {
        if (err_out) *err_out = xfmt("invalid value \"%s\" for flag -timeout: parse error", timeoutStr);
        return false;
    }
    if (batchSizeParsed < 1 || batchSizeParsed > 200) { if (err_out) *err_out = xstrdup("-batch-size must be between 1 and 200"); return false; }
    if (workersParsed < 1 || workersParsed > INT_MAX) { if (err_out) *err_out = xstrdup("-workers must be at least 1"); return false; }
    batchSize = (int)batchSizeParsed;
    char *dir = trim_alloc(spotifyDir);
    if (!*dir) { if (err_out) *err_out = xstrdup("missing -spotify-dir (or SPOTIFY_EXPORT_DIR)"); free(dir); return false; }
    if (timeout <= 0) { if (err_out) *err_out = xstrdup("-timeout must be greater than zero"); free(dir); return false; }
    char *collection = trim_alloc(collFlag);
    if (!*collection) { if (err_out) *err_out = xstrdup("-collection must not be empty"); free(dir); free(collection); return false; }
    char *handleTrim = trim_alloc(handle);
    char *passTrim = trim_alloc(appPassword);
    if (!dryRun && !cacheOnly) {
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

    HttpClient hc = { .timeout_secs = timeout };
    char *identifier = xstrdup(*handleTrim ? handleTrim : "");
    if (!*identifier) { free(identifier); identifier = trim_alloc(repoFlag); }
    if (!*identifier) { if (err_out) *err_out = xstrdup("missing -handle or -repo"); return false; }
    char *did = NULL, *resolvedHandle = NULL, *pds = NULL, *iderr = NULL;
    if (!atproto_resolve_identity(&hc, identifier, pdsFlag, &did, &resolvedHandle, &pds, &iderr)) {
        if (err_out) *err_out = iderr ? iderr : xstrdup("resolve identity failed");
        return false;
    }
    if (!quiet) {
        if (cacheOnly) fprintf(stderr, "repo: %s on %s (cache-only: no login, no PDS writes)\n", did, pds);
        else if (resolvedHandle && *resolvedHandle) fprintf(stderr, "using @%s (%s) on %s\n", resolvedHandle, did, pds);
        else fprintf(stderr, "using %s on %s\n", did, pds);
    }

    AtRepoRecordVec records = {0};
    char *rerr = NULL;
    if (!atproto_fetch_collection_records(&hc, pds, did, collection, quiet, &records, &rerr)) {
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
        char *rkey = xstrdup(records.items[ri].RKey ? records.items[ri].RKey : "");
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

    if (!cacheOnly) {
        AtSession sess = {0};
        char *serr = NULL;
        if (!atproto_create_session(&hc, pds, *handleTrim ? handleTrim : handle, passTrim, &sess, &serr)) {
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
                at_session_free(&sess);
                return false;
            }
            updated += e - s;
            int batchDone = updated / batchSize;
            if (!quiet && (batchDone % 10 == 0 || updated >= nfixes)) {
                fprintf(stderr, "fix-durations: updated %d/%d records\n", updated, nfixes);
            }
        }
        at_session_free(&sess);
    }
    int cacheUpdated = 0;
    if (!update_cache_durations(cachePath, fixes, nfixes, cacheOnly, quiet, &cacheUpdated, err_out)) {
        return false;
    }
    if (!quiet) {
        if (cacheOnly) {
            if (cacheUpdated > 0) fprintf(stderr, "fix-durations: updated %d durations in %s (not pushed to PDS)\n", cacheUpdated, cachePath);
            else fprintf(stderr, "fix-durations: no durations needed updating in %s (not pushed to PDS)\n", cachePath);
        } else {
            fprintf(stderr, "fix-durations: updated %d records\n", nfixes);
        }
    }
    return true;
}

static bool run_export_playlists(int argc, char **argv, char **err_out)
{
    void *ctx = flag_c_new("musicStats export-playlists");
    bool help = false, short_help = false, quiet = false, refresh = false, dry_run = false;
    char *jellyfinURLFlag = NULL, *jellyfinKeyFlag = NULL;
    char *outFlag = NULL, *playlistsDirFlag = NULL, *timeoutStr = NULL;
    char *playlistIncludeFlag = NULL, *playlistExcludeFlag = NULL;
    bool latestDaylistOnly = false;
    flag_c_str_var(ctx, &jellyfinURLFlag, "jellyfin-url", NULL, "Jellyfin base URL (or JELLYFIN_URL)");
    flag_c_str_var(ctx, &jellyfinKeyFlag, "jellyfin-api-key", NULL, "Jellyfin API key (or JELLYFIN_API_KEY / JELLYFIN_TOKEN)");
    flag_c_str_var(ctx, &outFlag, "out", "index.html", "Main page path; its directory is scanned for year playlists");
    flag_c_str_var(ctx, &playlistsDirFlag, "playlists-dir", NULL, "Playlist directory (default <output dir>/playlists)");
    flag_c_str_var(ctx, &playlistIncludeFlag, "playlist-include", NULL, "Only export playlists whose path or title matches comma-separated glob patterns");
    flag_c_str_var(ctx, &playlistExcludeFlag, "playlist-exclude", NULL, "Skip playlists whose path or title matches comma-separated glob patterns");
    flag_c_bool_var(ctx, &latestDaylistOnly, "latest-daylist-only", false, "Export only the newest dated Daylist");
    flag_c_str_var(ctx, &timeoutStr, "timeout", "30s", "Per-request HTTP timeout (for example 30s, 2m)");
    flag_c_bool_var(ctx, &refresh, "refresh", false, "Force update existing Jellyfin playlists even when unchanged");
    flag_c_bool_var(ctx, &dry_run, "dry-run", false, "Show planned Jellyfin playlist changes without writing");
    flag_c_bool_var(ctx, &quiet, "quiet", false, "Suppress progress output");
    flag_c_bool_var(ctx, &help, "help", false, "Show this help message and exit");
    flag_c_bool_var(ctx, &short_help, "h", false, "Short form of -help");

    CliBoolFlag bools[] = {
        {"refresh", &refresh}, {"dry-run", &dry_run}, {"latest-daylist-only", &latestDaylistOnly}, {"quiet", &quiet},
        {"help", &help}, {"h", &short_help},
    };
    static const char *const value_flags[] = {
        "jellyfin-url", "jellyfin-api-key", "out", "playlists-dir", "playlist-include", "playlist-exclude", "timeout",
    };
    char *parse_err = NULL;
    bool ok = cli_flag_parse(ctx, argc > 0 ? argc - 1 : 0, argv + 1,
                             bools, sizeof(bools) / sizeof(bools[0]),
                             value_flags, sizeof(value_flags) / sizeof(value_flags[0]),
                             &parse_err);
    if (!ok) {
        char *msg = parse_err ? parse_err : cli_flag_error_text(ctx);
        if (err_out) *err_out = msg; else free(msg);
        flag_c_free(ctx);
        return false;
    }
    if (help || short_help) {
        print_usage(ctx, stdout, false);
        flag_c_free(ctx);
        exit(0);
    }
    flag_c_free(ctx);
    char *jellyfinURL = jellyfinURLFlag ? jellyfinURLFlag : env_or("JELLYFIN_URL", "");
    char *jellyfinKey = jellyfinKeyFlag ? jellyfinKeyFlag : env_first("JELLYFIN_API_KEY", "JELLYFIN_TOKEN");
    double timeout = DEFAULT_HTTP_TIMEOUT;
    if (!parse_duration_seconds(timeoutStr, &timeout)) {
        if (err_out) *err_out = xfmt("invalid value \"%s\" for flag -timeout: parse error", timeoutStr);
        return false;
    }
    if (timeout <= 0) { if (err_out) *err_out = xstrdup("-timeout must be greater than zero"); return false; }
    char *outDir = path_dir(outFlag && *outFlag ? outFlag : "index.html");
    char *playlistsDir = trim_alloc(playlistsDirFlag ? playlistsDirFlag : "");
    if (!*playlistsDir) { free(playlistsDir); playlistsDir = t_path_join(outDir, "playlists"); }
    HttpClient hc = { .timeout_secs = timeout };
    PlaylistExportConfig ecfg = {0};
    ecfg.URL = jellyfinURL;
    ecfg.Key = jellyfinKey;
    ecfg.OutDir = outDir;
    ecfg.PlaylistsDir = playlistsDir;
    ecfg.Include = playlistIncludeFlag;
    ecfg.Exclude = playlistExcludeFlag;
    ecfg.LatestDaylistOnly = latestDaylistOnly;
    ecfg.Refresh = refresh;
    ecfg.DryRun = dry_run;
    ecfg.Quiet = quiet;
    PlaylistExportResult result = {0};
    char *eerr = NULL;
    bool okExport = musicStats_export_jellyfin_playlists(&hc, &ecfg, &result, &eerr);
    if (!okExport) {
        if (err_out) *err_out = eerr ? eerr : xstrdup("export playlists failed");
        else free(eerr);
    } else if (!quiet) {
        fprintf(stderr, "export-playlists: %s%d created, %d updated, %d unchanged, %d skipped, %d removed, %d protected; %d tracks found, %d missing\n",
                dry_run ? "dry-run: " : "",
                result.Created, result.Updated, result.Unchanged, result.Skipped, result.Removed, result.Protected,
                result.Found, result.Missing);
    }
    free(outDir); free(playlistsDir);
    return okExport;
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

static bool run_main(int argc, char **argv, char **err_out)
{
    void *ctx = flag_c_new(APP_NAME);
    bool help = false, short_help = false;
    char *atFlag = NULL, *repoFlag = NULL, *collFlag = NULL, *pdsFlag = NULL;
    char *outFlag = NULL, *tzFlag = NULL, *titleFlag = NULL;
    uint64_t topParsed = 15, recentParsed = 30, maxParsed = 0, lyricsTopParsed = 20;
    uint64_t workersParsed = MUSICSTATS_DEFAULT_WORKERS;
    int topFlag = 15, recentFlag = 30, maxFlag = 0, lyricsTopFlag = 20, workersFlag = MUSICSTATS_DEFAULT_WORKERS;
    bool fullLogFlag = false, incremental = true, fullFetch = false, quietFlag = false, versionFlag = false;
    bool liveFlag = true;
    char *statusCollFlag = NULL, *statusRKeyFlag = NULL;
    bool offlineFlag = false;
    char *cacheFlag = NULL;
    bool lastfmFlag = true, lastfmRefresh = false;
    char *lastfmKeyFlag = NULL;
    bool artworkFlag = true, artworkRefresh = false, tryMissigArt = false, tryMissingArt = false, dynamicTheme = true;
    char *artworkDirFlag = NULL;
    char *jellyfinURLFlag = NULL, *jellyfinKeyFlag = NULL;
    bool lyricsFlag = true, lyricsRefresh = false, playlistsFlag = true, daylistRefresh = false, daylistRebuild = false, genreRefresh = false, youtubeFlag = false;
    bool exportPlaylistsFlag = false, exportRefreshFlag = false, exportDryRunFlag = false;
    char *playlistsDirF = NULL, *playlistIncludeF = NULL, *playlistExcludeF = NULL;
    bool latestDaylistOnlyFlag = false;
    char *audioDBKeyFlag = NULL, *discogsTokenFlag = NULL;
    char *yearReviewFlag = NULL;
    char *timeoutStr = NULL;
    double timeoutFlag = DEFAULT_HTTP_TIMEOUT;

    flag_c_str_var(ctx, &atFlag, "at", NULL, "AT-URI, e.g. at://did:plc:.../fm.teal.feed.play");
    flag_c_str_var(ctx, &repoFlag, "repo", DEFAULT_REPO, "Repo DID or handle");
    flag_c_str_var(ctx, &collFlag, "collection", DEFAULT_COLLECTION, "Collection NSID");
    flag_c_str_var(ctx, &pdsFlag, "pds", NULL, "PDS base URL (resolved from the DID document when empty)");
    flag_c_str_var(ctx, &outFlag, "out", "index.html", "Output HTML file");
    flag_c_str_var(ctx, &tzFlag, "tz", NULL, "IANA time zone for display and daily buckets (default \"Local\"; offline uses cached time zone)");
    flag_c_str_var(ctx, &titleFlag, "title", NULL, "Page title (default: automatic)");
    flag_c_uint64_var(ctx, &topParsed, "top", 15, "Rows in the top artist/album/track lists");
    flag_c_uint64_var(ctx, &recentParsed, "recent", 30, "Recent plays shown in the table");
    flag_c_bool_var(ctx, &fullLogFlag, "full-log", false, "Write every play to a separate searchable play log page");
    flag_c_uint64_var(ctx, &maxParsed, "max-records", 0, "Maximum records to fetch; 0 means all");
    flag_c_bool_var(ctx, &incremental, "incremental", true, "Only fetch records newer than the cached plays");
    flag_c_bool_var(ctx, &fullFetch, "full-fetch", false, "Ignore the incremental shortcut and read the whole collection");
    flag_c_str_var(ctx, &timeoutStr, "timeout", "30s", "Per-request HTTP timeout (for example 30s, 2m)");
    flag_c_uint64_var(ctx, &workersParsed, "workers", MUSICSTATS_DEFAULT_WORKERS, "Parallel workers for artwork and external link lookups (1-64)");
    flag_c_bool_var(ctx, &quietFlag, "quiet", false, "Suppress progress output");
    flag_c_bool_var(ctx, &versionFlag, "version", false, "Print the version and exit");
    flag_c_bool_var(ctx, &liveFlag, "live", true, "Include the live now-playing widget");
    flag_c_str_var(ctx, &statusCollFlag, "status-collection", NULL, "Collection holding the now-playing record (default fm.teal.actor.status)");
    flag_c_str_var(ctx, &statusRKeyFlag, "status-rkey", NULL, "Record key of the now-playing record (default self)");
    flag_c_bool_var(ctx, &offlineFlag, "offline", false, "Generate from the JSON cache without fetching the AT collection");
    flag_c_str_var(ctx, &cacheFlag, "cache", NULL, "JSON data cache file (default <output dir>/cache.json)");
    flag_c_bool_var(ctx, &lastfmFlag, "lastfm", true, "Link artist, album, and track names to music sites (ListenBrainz, Discogs, MusicBrainz, Last.fm)");
    flag_c_str_var(ctx, &lastfmKeyFlag, "lastfm-api-key", NULL, "Last.fm API key for the final fallback (or LASTFM_API_KEY / LASTFM_KEY)");
    flag_c_bool_var(ctx, &lastfmRefresh, "lastfm-refresh", false, "Re-check every cached external music link");
    flag_c_bool_var(ctx, &artworkFlag, "artwork", true, "Fetch and cache album/track covers");
    flag_c_str_var(ctx, &artworkDirFlag, "artwork-dir", NULL, "Artwork cache directory (default <output dir>/artwork)");
    flag_c_bool_var(ctx, &artworkRefresh, "artwork-refresh", false, "Re-check covers that were previously marked missing");
    flag_c_bool_var(ctx, &tryMissigArt, "try-missig-art", false, "Retry only missing covers now (alias: -try-missing-art)");
    flag_c_bool_var(ctx, &tryMissingArt, "try-missing-art", false, "Alias for -try-missig-art");
    flag_c_bool_var(ctx, &dynamicTheme, "dynamic-theme", true, "Derive theme colors from the first track with artwork on each page and playlist");
    flag_c_str_var(ctx, &jellyfinURLFlag, "jellyfin-url", NULL, "Jellyfin base URL for artwork fallback (or JELLYFIN_URL)");
    flag_c_str_var(ctx, &jellyfinKeyFlag, "jellyfin-api-key", NULL, "Jellyfin API key (or JELLYFIN_API_KEY / JELLYFIN_TOKEN)");
    flag_c_bool_var(ctx, &lyricsFlag, "lyrics", true, "Build the page-wide lyric backdrop from Jellyfin lyrics, with LRCLIB fallback");
    flag_c_uint64_var(ctx, &lyricsTopParsed, "lyrics-top", 20, "Number of top tracks to read lyrics from");
    flag_c_bool_var(ctx, &lyricsRefresh, "lyrics-refresh", false, "Re-fetch cached lyrics");
    flag_c_bool_var(ctx, &playlistsFlag, "playlists", true, "Generate static playlist pages under <output dir>/playlists");
    flag_c_bool_var(ctx, &exportPlaylistsFlag, "export-playlists", false, "Export or update generated playlists on Jellyfin after generation");
    flag_c_bool_var(ctx, &exportRefreshFlag, "refresh", false, "With -export-playlists, force update existing Jellyfin playlists even when unchanged");
    flag_c_bool_var(ctx, &exportDryRunFlag, "dry-run", false, "With -export-playlists, show planned changes without writing to Jellyfin");
    flag_c_str_var(ctx, &playlistsDirF, "playlists-dir", NULL, "Playlist output directory (default <output dir>/playlists)");
    flag_c_str_var(ctx, &playlistIncludeF, "playlist-include", NULL, "With -export-playlists, only export playlists whose path or title matches comma-separated glob patterns");
    flag_c_str_var(ctx, &playlistExcludeF, "playlist-exclude", NULL, "With -export-playlists, skip playlists whose path or title matches comma-separated glob patterns");
    flag_c_bool_var(ctx, &latestDaylistOnlyFlag, "latest-daylist-only", false, "With -export-playlists, export only the newest dated Daylist");
    flag_c_bool_var(ctx, &daylistRefresh, "daylist-refresh", false, "Regenerate today's Daylist page and tracks.txt");
    flag_c_bool_var(ctx, &daylistRebuild, "daylist-rebuild-all", false, "Generate or overwrite Daylists for every active historical date");
    flag_c_bool_var(ctx, &genreRefresh, "genre-refresh", false, "Re-check cached genre metadata (online runs)");
    flag_c_bool_var(ctx, &youtubeFlag, "youtube", false, "Look up YouTube-imported tracks with yt-dlp");
    flag_c_str_var(ctx, &audioDBKeyFlag, "audiodb-key", NULL, "TheAudioDB API key (or THEAUDIODB_API_KEY; default 123)");
    flag_c_str_var(ctx, &discogsTokenFlag, "discogs-token", NULL, "Discogs token (or DISCOGS_TOKEN); used for links and artwork, skipped when empty");
    flag_c_str_var(ctx, &yearReviewFlag, "year-review", "auto", "Year in review: auto, force, off, archive/all, or a year (for example 2025)");
    flag_c_bool_var(ctx, &help, "help", false, "Show this help message and exit");
    flag_c_bool_var(ctx, &short_help, "h", false, "Short form of -help");

    CliBoolFlag bools[] = {
        {"full-log", &fullLogFlag}, {"incremental", &incremental}, {"full-fetch", &fullFetch},
        {"quiet", &quietFlag}, {"version", &versionFlag}, {"live", &liveFlag},
        {"offline", &offlineFlag}, {"lastfm", &lastfmFlag}, {"lastfm-refresh", &lastfmRefresh},
        {"artwork", &artworkFlag}, {"artwork-refresh", &artworkRefresh},
        {"try-missig-art", &tryMissigArt}, {"try-missing-art", &tryMissingArt},
        {"dynamic-theme", &dynamicTheme}, {"lyrics", &lyricsFlag},
        {"lyrics-refresh", &lyricsRefresh}, {"playlists", &playlistsFlag},
        {"export-playlists", &exportPlaylistsFlag}, {"refresh", &exportRefreshFlag}, {"dry-run", &exportDryRunFlag},
        {"latest-daylist-only", &latestDaylistOnlyFlag},
        {"daylist-refresh", &daylistRefresh}, {"daylist-rebuild-all", &daylistRebuild},
        {"genre-refresh", &genreRefresh}, {"youtube", &youtubeFlag},
        {"help", &help}, {"h", &short_help},
    };
    static const char *const value_flags[] = {
        "at", "repo", "collection", "pds", "out", "tz", "title", "top", "recent",
        "max-records", "timeout", "workers", "status-collection", "status-rkey", "cache",
        "lastfm-api-key", "artwork-dir", "jellyfin-url", "jellyfin-api-key",
        "lyrics-top", "playlists-dir", "playlist-include", "playlist-exclude", "audiodb-key", "discogs-token", "year-review",
    };
    char *parse_err = NULL;
    bool ok = cli_flag_parse(ctx, argc > 0 ? argc - 1 : 0, argv + 1,
                             bools, sizeof(bools) / sizeof(bools[0]),
                             value_flags, sizeof(value_flags) / sizeof(value_flags[0]),
                             &parse_err);
    if (!ok) {
        char *msg = parse_err ? parse_err : cli_flag_error_text(ctx);
        if (err_out) *err_out = msg; else free(msg);
        flag_c_free(ctx);
        return false;
    }
    if (help || short_help) {
        print_usage(ctx, stdout, true);
        flag_c_free(ctx);
        exit(0);
    }
    flag_c_free(ctx);
    if (versionFlag) { printf("%s %s\n", APP_NAME, APP_VERSION); return true; }
    int targetReviewYear = 0;
    int yearReviewMode = parse_year_review_mode(yearReviewFlag ? yearReviewFlag : "auto", &targetReviewYear);
    if (yearReviewMode < 0) {
        if (err_out) *err_out = xfmt("invalid value \"%s\" for flag -year-review (use auto, force, off, archive/all, or a year)", t_safe(yearReviewFlag));
        return false;
    }
    char *lastfmAPIKey = lastfmKeyFlag ? lastfmKeyFlag : env_first("LASTFM_API_KEY", "LASTFM_KEY");
    char *jellyfinURL = jellyfinURLFlag ? jellyfinURLFlag : env_or("JELLYFIN_URL", "");
    char *jellyfinKey = jellyfinKeyFlag ? jellyfinKeyFlag : env_first("JELLYFIN_API_KEY", "JELLYFIN_TOKEN");
    char *audioDBKey = audioDBKeyFlag ? audioDBKeyFlag : env_or("THEAUDIODB_API_KEY", "123");
    char *discogsToken = discogsTokenFlag ? discogsTokenFlag : env_or("DISCOGS_TOKEN", "");
    if (!parse_duration_seconds(timeoutStr, &timeoutFlag)) {
        if (err_out) *err_out = xfmt("invalid value \"%s\" for flag -timeout: parse error", timeoutStr);
        return false;
    }
    bool tryMissing = tryMissigArt || tryMissingArt;
    if (tryMissing && offlineFlag) { if (err_out) *err_out = xstrdup("-try-missig-art cannot be used with -offline"); return false; }
    if (tryMissing && !artworkFlag) { if (err_out) *err_out = xstrdup("-try-missig-art requires -artwork=true"); return false; }
    if (tryMissing && !quietFlag) {
        char *ju = trim_alloc(jellyfinURL), *jk = trim_alloc(jellyfinKey);
        if (!*ju || !*jk) fprintf(stderr, "try-missig-art: Jellyfin is not configured; retrying with online sources only\n");
        free(ju); free(jk);
    }
    if (topParsed < 1 || topParsed > INT_MAX) { if (err_out) *err_out = xstrdup("-top must be at least 1"); return false; }
    if (recentParsed > INT_MAX) { if (err_out) *err_out = xstrdup("-recent must be zero or greater"); return false; }
    if (maxParsed > INT_MAX) { if (err_out) *err_out = xstrdup("-max-records must be zero or greater"); return false; }
    if (lyricsTopParsed < 1 || lyricsTopParsed > INT_MAX) { if (err_out) *err_out = xstrdup("-lyrics-top must be at least 1"); return false; }
    if (workersParsed < 1 || workersParsed > 64) { if (err_out) *err_out = xstrdup("-workers must be between 1 and 64"); return false; }
    topFlag = (int)topParsed;
    recentFlag = (int)recentParsed;
    maxFlag = (int)maxParsed;
    lyricsTopFlag = (int)lyricsTopParsed;
    workersFlag = (int)workersParsed;
    if (!playlistsFlag && (daylistRefresh || daylistRebuild)) { if (err_out) *err_out = xstrdup("-daylist-refresh and -daylist-rebuild-all require -playlists=true"); return false; }
    if (exportRefreshFlag && !exportPlaylistsFlag) { if (err_out) *err_out = xstrdup("-refresh requires -export-playlists"); return false; }
    if (exportDryRunFlag && !exportPlaylistsFlag) { if (err_out) *err_out = xstrdup("-dry-run requires -export-playlists"); return false; }
    if ((playlistIncludeF || playlistExcludeF || latestDaylistOnlyFlag) && !exportPlaylistsFlag) { if (err_out) *err_out = xstrdup("-playlist-include, -playlist-exclude, and -latest-daylist-only require -export-playlists"); return false; }
    if (exportPlaylistsFlag) {
        char *ju = trim_alloc(jellyfinURL), *jk = trim_alloc(jellyfinKey);
        if (!*ju || !*jk) {
            free(ju); free(jk);
            if (err_out) *err_out = xstrdup("-export-playlists requires -jellyfin-url and -jellyfin-api-key (or JELLYFIN_URL and JELLYFIN_API_KEY)");
            return false;
        }
        free(ju); free(jk);
    }
    if (timeoutFlag <= 0) { if (err_out) *err_out = xstrdup("-timeout must be greater than zero"); return false; }
    if (!titleFlag) titleFlag = "";
    if (!pdsFlag) pdsFlag = "";

    char *cachePath = trim_alloc(cacheFlag);
    if (!*cachePath) {
        char *od = path_dir(outFlag);
        char *cp = t_path_join(od, "cache.json");
        free(od); free(cachePath);
        cachePath = cp;
    }
    MusicStatsDataCache *data = NULL;
    char *cacheErr = NULL;
    bool cacheOk = musicStats_cache_load(cachePath, &data, &cacheErr);
    if (!cacheOk) {
        if (offlineFlag) {
            if (err_out) *err_out = xfmt("load -cache %c%s%c: %s", '"', cachePath, '"', cacheErr ? cacheErr : "error");
            return false;
        }
        bool missingCache = access(cachePath, F_OK) != 0 && errno == ENOENT;
        if (!quietFlag && !missingCache) fprintf(stderr, "warning: ignoring cache %s: %s\n", cachePath, cacheErr ? cacheErr : "error");
        data = musicStats_cache_new_empty();
        free(cacheErr);
        cacheErr = NULL;
    }
    PlayVec cachedPlays = data->Plays;

    char *tzName = NULL;
    if (offlineFlag && !tzFlag && data->Meta.TZ && *data->Meta.TZ) tzName = xstrdup(data->Meta.TZ);
    else tzName = xstrdup(tzFlag ? tzFlag : "Local");
    char *tzErr = NULL;
    if (!tz_set_location(tzName, &tzErr)) {
        if (err_out) *err_out = xfmt("invalid -tz %c%s%c: %s", '"', tzName, '"', tzErr ? tzErr : "unknown time zone");
        return false;
    }

    char *liveCollection = trim_alloc(statusCollFlag ? statusCollFlag : DEFAULT_STATUS_COLL);
    char *liveRKey = trim_alloc(statusRKeyFlag ? statusRKeyFlag : DEFAULT_STATUS_RKEY);
    if (offlineFlag) {
        if (!statusCollFlag && data->Meta.StatusCollection && *data->Meta.StatusCollection) {
            free(liveCollection); liveCollection = trim_alloc(data->Meta.StatusCollection);
        }
        if (!statusRKeyFlag && data->Meta.StatusRKey && *data->Meta.StatusRKey) {
            free(liveRKey); liveRKey = trim_alloc(data->Meta.StatusRKey);
        }
    }
    if (liveFlag && (!*liveCollection || !*liveRKey)) {
        if (err_out) *err_out = xstrdup("-status-collection and -status-rkey must not be empty when -live is set");
        return false;
    }

    HttpClient hc = { .timeout_secs = timeoutFlag };
    char *did = NULL, *handle = NULL, *pds = NULL, *collection = NULL;
    PlayVec plays = {0};
    int skipped = 0, invalidDurations = 0;
    ToolkitUseInfo toolkitInfo = {0};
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
            atproto_parse_at_uri(atTrim, &ar, &ac, &aerr);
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
        if (!atproto_resolve_identity(&hc, rt, pdsFlag, &did, &handle, &pds, &iderr)) {
            if (err_out) *err_out = iderr ? iderr : xstrdup("identity resolution failed");
            return false;
        }
        if (!quietFlag) fprintf(stderr, "using PDS %s\n", pds);
        bool useIncremental = incremental && !fullFetch && cacheOk && data->Version == MUSICSTATS_DATA_CACHE_VERSION && cachedPlays.count > 0 &&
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
        if (!musicStats_fetch_plays(&hc, pds, did, collection, maxFlag, quietFlag, useIncremental ? &stopAt : NULL, &fetched, &fskipped, &finvalid, &ferr)) {
            if (err_out) *err_out = ferr ? ferr : xstrdup("fetch plays failed");
            return false;
        }
        musicStats_merge_cached_metadata(fetched, &cachedPlays);
        if (useIncremental) {
            PlayVec *merged = musicStats_merge_incremental_plays(&cachedPlays, fetched);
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
        if (!musicStats_fetch_toolkit_use(&hc, pds, did, quietFlag, &toolkitInfo, &terr) && terr && !quietFlag) {
            fprintf(stderr, "toolkit.use: %s\n", terr);
        }
        free(terr); terr = NULL;
        musicStats_apply_youtube_cache(&data->YouTube, &plays);
        if (youtubeFlag && toolkitInfo.Mode && t_equal_fold(toolkitInfo.Mode, "youtube")) {
            ytMetaByAlbum = musicStats_enrich_youtube(&hc, &plays, &data->YouTube, quietFlag);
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
        data->Plays = plays;
        free(toolkitMode); toolkitMode = xstrdup(toolkitInfo.Mode ? toolkitInfo.Mode : "");
        toolkitImported = toolkitInfo.RecordsImported;
    }
    (void)toolkitMode; (void)toolkitImported;

    Time now;
    if (offlineFlag) {
        now = data->Meta.SyncedAt;
        if (!now.valid) now = data->GeneratedAt;
        if (!now.valid) now = (Time){ .sec = 0, .nsec = 0, .valid = true };
    } else {
        now = t_now_time();
    }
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

    MusicStatsPageData *page = musicStats_build_page(&plays, &m, topFlag, recentFlag, fullLogFlag, titleFlag);
    StringMap lastfmLinks = {0}, lastfmKnown = {0};
    bool haveLastfm = false;
    StringMap artworkEntries = {0};
    StringMap *lyricsEntries = &data->Lyrics;
    GenreCache *genreEntries = data->Genres;
    char *outDir = path_dir(outFlag);
    char *artDir = trim_alloc(artworkDirFlag);
    if (!*artDir) { free(artDir); artDir = t_path_join(outDir, "artwork"); }
    char *playlistsDir = trim_alloc(playlistsDirF);
    if (!*playlistsDir) { free(playlistsDir); playlistsDir = t_path_join(outDir, "playlists"); }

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
        cfg.Workers = workersFlag;
        ArtworkResult result = {0};
        char *aerr = NULL;
        if (!musicStats_resolve_artwork(&hc, &cfg, &plays, &result, &aerr)) {
            if (!quietFlag) fprintf(stderr, "artwork: %s\n", aerr ? aerr : "error");
            free(aerr);
        } else {
            musicStats_apply_artwork(page, &result);
            musicStats_store_artwork_metadata(&plays, &result.Entries);
            artworkEntries = result.Entries;
            if (dynamicTheme) musicStats_apply_artwork_theme(page, &result, &plays);
        }
    }
    LyricsResult lyricsResult = {0};
    LyricsConfig lyricsCfg = {0};
    if (lyricsFlag && !page->Empty) {
        lyricsCfg.JellyfinURL = jellyfinURL;
        lyricsCfg.JellyfinKey = jellyfinKey;
        lyricsCfg.TopN = lyricsTopFlag;
        lyricsCfg.Offline = offlineFlag;
        lyricsCfg.Refresh = lyricsRefresh && !offlineFlag;
        lyricsCfg.Quiet = quietFlag;
        if (musicStats_resolve_lyrics(&hc, &lyricsCfg, &plays, &data->Lyrics, &lyricsResult)) {
            musicStats_apply_lyrics(page, &lyricsResult);
            lyricsEntries = &lyricsResult.Entries;
            if (!quietFlag && lyricsResult.Songs.count > 0) {
                int shown = 0;
                for (size_t i = 0; i < lyricsResult.Songs.count; ++i) shown += (int)lyricsResult.Songs.items[i].Lines.count;
                fprintf(stderr, "lyrics: %d distinct lines from %zu songs across %d plays (%d shown in %zu columns)\n",
                        lyricsResult.Distinct, lyricsResult.Songs.count, lyricsResult.Plays, shown, lyricsResult.Songs.count);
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
        StringMap *cached = musicStats_cached_lastfm_links(&plays);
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
        cfg.DiscogsToken = discogsToken;
        cfg.Known = &known;
        cfg.CachedLinks = musicStats_cached_lastfm_link_map(&plays);
        cfg.Offline = offlineFlag;
        cfg.Refresh = lastfmRefresh && !offlineFlag;
        cfg.Quiet = quietFlag;
        cfg.CacheVersion = data->Version;
        cfg.Workers = workersFlag;
        LastfmResult result = {0};
        if (musicStats_resolve_lastfm(&hc, &cfg, page, &result)) {
            musicStats_apply_lastfm(page, &result, cachePath);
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
        gcfg.Workers = workersFlag;
        GenreResult gres = musicStats_resolve_genres(&hc, &gcfg, &plays, data->Genres);
        genreEntries = gres.Entries ? gres.Entries : musicStats_genre_new();
        if (!quietFlag) {
            fprintf(stderr, "genres: %d tracks (%d cached, %d Jellyfin, %d fallback, %d missing)\n",
                    gres.Total, gres.Cached, gres.Jellyfin, gres.Fallback, gres.Missing);
        }
    }
    if (!genreEntries) genreEntries = musicStats_genre_new();
    if (playlistsFlag && !page->Empty) {
        PlaylistConfig pcfg = {0};
        pcfg.OutputPath = xstrdup(outFlag);
        pcfg.Dir = xstrdup(playlistsDir);
        pcfg.ArtworkDir = xstrdup(artDir);
        pcfg.Now = now;
        pcfg.RefreshToday = daylistRefresh;
        pcfg.RebuildAll = daylistRebuild;
        pcfg.Genres = genreEntries;
        pcfg.ArtworkEntries = artworkEntries;
        pcfg.LastFMLinks = page->LastFMLinks;
        pcfg.DynamicTheme = dynamicTheme;
        PlaylistSummaryVec summaries = {0}, artistPlaylists = {0}, genrePlaylists = {0};
        DaylistLinkVec daylistArchive = {0};
        char *dirLabel = NULL;
        char *perr2 = NULL;
        if (!musicStats_generate_playlists(&plays, &pcfg, &summaries, &artistPlaylists, &genrePlaylists, &daylistArchive, &dirLabel, &perr2)) {
            if (err_out) *err_out = perr2 ? perr2 : xstrdup("generate playlists failed");
            return false;
        }
        page->PlaylistsEnabled = true;
        page->Playlists = summaries;
        page->ArtistPlaylists = artistPlaylists;
        page->GenrePlaylists = genrePlaylists;
        page->DaylistArchive = daylistArchive;
        if (!quietFlag) {
            fprintf(stderr, "wrote playlists under %s (%zu playlists, %zu artist playlists, %zu genre mixes)\n",
                    t_safe(dirLabel), summaries.count, artistPlaylists.count, genrePlaylists.count);
        }
    }
    int reviewYear = t_local_year(now);
    YearList reviewYears = {0};
    YearList archiveYears = {0};
    collect_existing_review_years(outDir, &archiveYears);
    if (yearReviewMode == YEAR_REVIEW_FORCE || yearReviewMode == YEAR_REVIEW_ARCHIVE) {
        collect_play_years(&plays, &reviewYears);
        if (reviewYear > 0) year_list_add(&reviewYears, reviewYear);
    } else if (yearReviewMode == YEAR_REVIEW_YEAR) {
        year_list_add(&reviewYears, targetReviewYear);
    } else if (yearReviewMode == YEAR_REVIEW_AUTO && reviewYear > 0) {
        char *ys = xfmt("%d", reviewYear);
        char *yd = t_path_join(outDir, ys);
        char *yp = t_path_join(yd, "index.html");
        bool exists = t_file_exists(yp);
        free(ys); free(yd); free(yp);
        if (t_local_month(now) == 12 && !exists) {
            collect_play_years(&plays, &reviewYears);
            year_list_add(&reviewYears, reviewYear);
        }
    }
    for (size_t i = 0; i < reviewYears.count; ++i) year_list_add(&archiveYears, reviewYears.items[i]);
    if (reviewYears.count > 1) qsort(reviewYears.items, reviewYears.count, sizeof(int), cmp_year_desc);
    if (archiveYears.count > 1) qsort(archiveYears.items, archiveYears.count, sizeof(int), cmp_year_desc);
    int linkedReviewYear = 0;
    if (yearReviewMode == YEAR_REVIEW_YEAR && targetReviewYear > 0) linkedReviewYear = targetReviewYear;
    else if (reviewYear > 0 && year_list_has(&archiveYears, reviewYear)) linkedReviewYear = reviewYear;
    else if (archiveYears.count > 0) linkedReviewYear = archiveYears.items[0];
    if (linkedReviewYear > 0) {
        page->ReviewYear = linkedReviewYear;
        page->ReviewURL = xfmt("%d/", linkedReviewYear);
    }
    bool generateLog = fullLogFlag && !page->Empty;
    if (generateLog) {
        page->HasLog = true;
        page->LogURL = xstrdup("log/");
    }
    char *werr = NULL;
    if (!musicStats_write_page(outFlag, page, &werr)) {
        if (err_out) *err_out = werr ? werr : xstrdup("write page failed");
        free(reviewYears.items); free(archiveYears.items);
        return false;
    }
    if (!quietFlag) fprintf(stderr, "wrote %s (%zu plays)\n", outFlag, plays.count);
    for (size_t ri = 0; ri < reviewYears.count; ++ri) {
        int year = reviewYears.items[ri];
        char *yearStr = xfmt("%d", year);
        char *reviewDir = t_path_join(outDir, yearStr);
        char *reviewPath = t_path_join(reviewDir, "index.html");
        char *reviewPrefix = artwork_prefix(reviewDir, artDir);
        MusicStatsYearReview *review = musicStats_build_year_review(&plays, handle, year, tzLabel, reviewPrefix, page);
        if (dynamicTheme) musicStats_apply_year_review_theme(review, artDir);
        if (lyricsFlag && !page->Empty) {
            int fetched = musicStats_fetch_year_lyrics(&hc, &lyricsCfg, &plays, year, lyricsEntries, 4);
            if (!quietFlag && fetched > 0)
                fprintf(stderr, "lyrics: fetched %d track%s for %d\n", fetched, fetched == 1 ? "" : "s", year);
        }
        musicStats_build_year_lyrics(&plays, year, lyricsEntries, 4, &review->LyricSongs, NULL);
        for (size_t yi = 0; yi < archiveYears.count; ++yi) {
            YearReviewLink link = {0};
            link.Year = archiveYears.items[yi];
            link.Class = xstrdup(link.Year == year ? "current" : "year-link");
            VEC_APPEND(review->ArchiveYears, link);
        }
        char *base = t_path_base(outFlag);
        char *backURL = xfmt("../%s", base);
        if (!review->Empty) {
            int playlistTracks = 0;
            double playlistSeconds = 0;
            char *yerr = NULL;
            if (!musicStats_generate_year_playlist(&plays, year, reviewDir, outFlag, artDir,
                                             &artworkEntries, &page->LastFMLinks, dynamicTheme,
                                             now, &playlistTracks, &playlistSeconds, &yerr)) {
                if (err_out) *err_out = yerr ? yerr : xstrdup("generate year playlist failed");
                else free(yerr);
                free(base); free(backURL); free(reviewPrefix);
                free(yearStr); free(reviewDir); free(reviewPath);
                free(reviewYears.items); free(archiveYears.items);
                return false;
            }
            review->HasPlaylist = playlistTracks > 0;
            review->PlaylistTracks = playlistTracks;
            review->PlaylistSeconds = playlistSeconds;
            if (!quietFlag) {
                char *playlistPath = t_path_join(reviewDir, "playlist/index.html");
                fprintf(stderr, "wrote %s (%d tracks)\n", playlistPath, playlistTracks);
                free(playlistPath);
            }
        }
        char *rerr = NULL;
        if (!musicStats_write_year_review(reviewPath, review, backURL, &rerr)) {
            if (err_out) *err_out = rerr ? rerr : xstrdup("write year in review failed");
            free(base); free(backURL); free(reviewPrefix);
            free(yearStr); free(reviewDir); free(reviewPath);
            free(reviewYears.items); free(archiveYears.items);
            return false;
        }
        if (!quietFlag) fprintf(stderr, "wrote %s (%d plays, %d artists)\n", reviewPath, (int)review->Plays, review->UniqueArtists);
        free(base); free(backURL); free(reviewPrefix); free(yearStr); free(reviewDir); free(reviewPath);
    }
    if (!offlineFlag) {
        MusicStatsDataCache *built = musicStats_cache_build(data->Meta, &plays,
                                                haveLastfm ? &lastfmLinks : NULL,
                                                haveLastfm ? &lastfmKnown : NULL,
                                                &artworkEntries, data);
        built->Lyrics = *lyricsEntries;
        built->Genres = genreEntries;
        char *sverr = NULL;
        if (!musicStats_cache_save(cachePath, built, &sverr)) {
            if (!quietFlag) fprintf(stderr, "cache: %s\n", sverr ? sverr : "save failed");
            free(sverr);
        }
        data = built;
    }
    if (exportPlaylistsFlag) {
        PlaylistExportConfig ecfg = {0};
        ecfg.URL = jellyfinURL;
        ecfg.Key = jellyfinKey;
        ecfg.OutDir = outDir;
        ecfg.PlaylistsDir = playlistsDir;
        ecfg.Include = playlistIncludeF;
        ecfg.Exclude = playlistExcludeF;
        ecfg.LatestDaylistOnly = latestDaylistOnlyFlag;
        ecfg.Refresh = exportRefreshFlag;
        ecfg.DryRun = exportDryRunFlag;
        ecfg.Quiet = quietFlag;
        PlaylistExportResult eres = {0};
        char *eerr = NULL;
        if (!musicStats_export_jellyfin_playlists(&hc, &ecfg, &eres, &eerr)) {
            if (err_out) *err_out = eerr ? eerr : xstrdup("export playlists failed");
            else free(eerr);
            return false;
        }
        if (!quietFlag) {
            fprintf(stderr, "export-playlists: %s%d created, %d updated, %d unchanged, %d skipped, %d removed, %d protected; %d tracks found, %d missing\n",
                    exportDryRunFlag ? "dry-run: " : "",
                    eres.Created, eres.Updated, eres.Unchanged, eres.Skipped, eres.Removed, eres.Protected,
                    eres.Found, eres.Missing);
        }
    }
    if (generateLog) {
        char *logDir = t_path_join(outDir, "log");
        char *logPath = t_path_join(logDir, "index.html");
        char *logArtPrefix = artwork_prefix(logDir, artDir);
        char *base = t_path_base(outFlag);
        char *backURL = xfmt("../%s", base);
        char *lerr = NULL;
        if (!musicStats_write_log_page(logPath, page, backURL, logArtPrefix, artDir, dynamicTheme, &lerr)) {
            if (err_out) *err_out = lerr ? lerr : xstrdup("write play log failed");
            free(base); free(backURL); free(logArtPrefix); free(logDir); free(logPath);
            return false;
        }
        if (!quietFlag) fprintf(stderr, "wrote %s (%zu plays)\n", logPath, page->FullLog.count);
        free(base); free(backURL); free(logArtPrefix); free(logDir); free(logPath);
    }
    if (offlineFlag && data->LegacySchema) {
        char *sverr = NULL;
        if (!musicStats_cache_save(cachePath, data, &sverr)) {
            if (!quietFlag) fprintf(stderr, "cache: %s\n", sverr ? sverr : "save failed");
            free(sverr);
        } else if (!quietFlag) {
            fprintf(stderr, "cache: upgraded %s to schema %s\n", cachePath, MUSICSTATS_DATA_CACHE_SCHEMA);
        }
    }
    free(reviewYears.items); free(archiveYears.items);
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
    if (argc > 1 && strcmp(argv[1], "export-playlists") == 0) {
        if (!run_export_playlists(argc - 1, argv + 1, &err)) {
            fprintf(stderr, "%s export-playlists: %s\n", APP_NAME, err ? err : "error");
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
