#define _GNU_SOURCE
#include "opnshelf.h"
#include <unistd.h>

#define APP_NAME "opnshelfstats"
#define APP_VERSION "0.1.0"
#define DEFAULT_REPO "did:plc:3bccblko4lpuzhhpootcbhqm"
#define DEFAULT_API "https://api.opnshelf.xyz"

typedef struct {
    char *at;
    char *repo;
    char *pds;
    char *api;
    char *out;
    char *tz;
    char *title;
    int top;
    int artists;
    int recent;
    bool full_log;
    int max_records;
    int64_t timeout_ns;
    bool quiet;
    bool version;
    bool offline;
    char *cache;
    bool artwork;
    char *artwork_dir;
    bool artwork_refresh;
    bool metadata_refresh;
    bool dynamic_theme;
    bool tz_set;
} CliOptions;

static void print_usage(FILE *f)
{
    fprintf(f,
        "Usage of %s:\n"
        "  -api string\n"
        "    \tOpnshelf metadata API base URL (default \"%s\")\n"
        "  -artists int\n"
        "    \tnumber of most-watched artists to show (default 10)\n"
        "  -artwork\n"
        "    \tdownload and cache posters (default true)\n"
        "  -artwork-dir string\n"
        "    \tartwork cache directory (default: <output dir>/artwork)\n"
        "  -artwork-refresh\n"
        "    \tre-check posters that were previously marked missing\n"
        "  -at string\n"
        "    \tAT-URI, e.g. at://did:plc:.../xyz.opnshelf.movie\n"
        "  -cache string\n"
        "    \tJSON data cache file (default: <output dir>/cache.json)\n"
        "  -dynamic-theme\n"
        "    \tpick a Gruvbox accent from the top poster's dominant hue (default true)\n"
        "  -full-log\n"
        "    \tinclude every watch in a collapsible table\n"
        "  -max-records int\n"
        "    \tmaximum records to fetch per collection (0 = all)\n"
        "  -metadata-refresh\n"
        "    \tre-fetch every TMDB metadata record\n"
        "  -offline\n"
        "    \tgenerate from the JSON cache without fetching records\n"
        "  -out string\n"
        "    \toutput HTML file (default \"index.html\")\n"
        "  -pds string\n"
        "    \tPDS base URL (resolved from the DID document when empty)\n"
        "  -quiet\n"
        "    \tsuppress progress output\n"
        "  -recent int\n"
        "    \tnumber of recent watches to show (default 30)\n"
        "  -repo string\n"
        "    \trepo DID or handle (default \"%s\")\n"
        "  -timeout duration\n"
        "    \tper-request HTTP timeout (default 30s)\n"
        "  -title string\n"
        "    \tpage title\n"
        "  -top int\n"
        "    \tnumber of rows in top lists (default 15)\n"
        "  -tz string\n"
        "    \tIANA time zone for display and daily buckets (default \"Local\")\n"
        "  -version\n"
        "    \tprint version and exit\n",
        APP_NAME, DEFAULT_API, DEFAULT_REPO);
}

static bool parse_bool_value(const char *s, bool *out)
{
    if (strcmp(s, "1") == 0 || strcmp(s, "t") == 0 || strcmp(s, "T") == 0 ||
        strcmp(s, "true") == 0 || strcmp(s, "TRUE") == 0 || strcmp(s, "True") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(s, "0") == 0 || strcmp(s, "f") == 0 || strcmp(s, "F") == 0 ||
        strcmp(s, "false") == 0 || strcmp(s, "FALSE") == 0 || strcmp(s, "False") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool parse_int_value(const char *s, int *out)
{
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 0);
    if (end == s || *end != '\0' || errno == ERANGE || v < INT_MIN || v > INT_MAX) return false;
    *out = (int)v;
    return true;
}

static bool parse_flag_value(const char *name, const char *value, CliOptions *o, char **err)
{
    if (strcmp(name, "at") == 0) { free(o->at); o->at = xstrdup(value); return true; }
    if (strcmp(name, "repo") == 0) { free(o->repo); o->repo = xstrdup(value); return true; }
    if (strcmp(name, "pds") == 0) { free(o->pds); o->pds = xstrdup(value); return true; }
    if (strcmp(name, "api") == 0) { free(o->api); o->api = xstrdup(value); return true; }
    if (strcmp(name, "out") == 0) { free(o->out); o->out = xstrdup(value); return true; }
    if (strcmp(name, "tz") == 0) { free(o->tz); o->tz = xstrdup(value); o->tz_set = true; return true; }
    if (strcmp(name, "title") == 0) { free(o->title); o->title = xstrdup(value); return true; }
    if (strcmp(name, "cache") == 0) { free(o->cache); o->cache = xstrdup(value); return true; }
    if (strcmp(name, "artwork-dir") == 0) { free(o->artwork_dir); o->artwork_dir = xstrdup(value); return true; }
    if (strcmp(name, "top") == 0) {
        if (!parse_int_value(value, &o->top)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "artists") == 0) {
        if (!parse_int_value(value, &o->artists)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "recent") == 0) {
        if (!parse_int_value(value, &o->recent)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "max-records") == 0) {
        if (!parse_int_value(value, &o->max_records)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "full-log") == 0) {
        if (!parse_bool_value(value, &o->full_log)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "quiet") == 0) {
        if (!parse_bool_value(value, &o->quiet)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "version") == 0) {
        if (!parse_bool_value(value, &o->version)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "offline") == 0) {
        if (!parse_bool_value(value, &o->offline)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "artwork") == 0) {
        if (!parse_bool_value(value, &o->artwork)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "artwork-refresh") == 0) {
        if (!parse_bool_value(value, &o->artwork_refresh)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "metadata-refresh") == 0) {
        if (!parse_bool_value(value, &o->metadata_refresh)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "dynamic-theme") == 0) {
        if (!parse_bool_value(value, &o->dynamic_theme)) { *err = xfmt("parse error"); return false; }
        return true;
    }
    if (strcmp(name, "timeout") == 0) {
        int64_t ns = 0;
        if (!parse_duration_ns(value, &ns)) { *err = xfmt("time: invalid duration %s", value); return false; }
        o->timeout_ns = ns;
        return true;
    }
    *err = xfmt("flag provided but not defined: -%s", name);
    return false;
}

static bool is_bool_flag(const char *name)
{
    return strcmp(name, "full-log") == 0 || strcmp(name, "quiet") == 0 ||
           strcmp(name, "version") == 0 || strcmp(name, "offline") == 0 ||
           strcmp(name, "artwork") == 0 || strcmp(name, "artwork-refresh") == 0 ||
           strcmp(name, "metadata-refresh") == 0 || strcmp(name, "dynamic-theme") == 0;
}

static bool is_string_flag(const char *name)
{
    return strcmp(name, "at") == 0 || strcmp(name, "repo") == 0 || strcmp(name, "pds") == 0 ||
           strcmp(name, "api") == 0 || strcmp(name, "out") == 0 || strcmp(name, "tz") == 0 ||
           strcmp(name, "title") == 0 || strcmp(name, "cache") == 0 ||
           strcmp(name, "artwork-dir") == 0 || strcmp(name, "timeout") == 0;
}

static bool is_int_flag(const char *name)
{
    return strcmp(name, "top") == 0 || strcmp(name, "artists") == 0 ||
           strcmp(name, "recent") == 0 || strcmp(name, "max-records") == 0;
}

// Returns 0 on success, 2 for usage errors, 3 for -h/-help.
static int parse_args(int argc, char **argv, CliOptions *o)
{
    o->at = xstrdup("");
    o->repo = xstrdup(DEFAULT_REPO);
    o->pds = xstrdup("");
    o->api = xstrdup(DEFAULT_API);
    o->out = xstrdup("index.html");
    o->tz = xstrdup("Local");
    o->title = xstrdup("");
    o->top = 15;
    o->artists = 10;
    o->recent = 30;
    o->full_log = false;
    o->max_records = 0;
    o->timeout_ns = 30LL * 1000000000LL;
    o->quiet = false;
    o->version = false;
    o->offline = false;
    o->cache = xstrdup("");
    o->artwork = true;
    o->artwork_dir = xstrdup("");
    o->artwork_refresh = false;
    o->metadata_refresh = false;
    o->dynamic_theme = true;
    o->tz_set = false;

    for (int i = 1; i < argc; ++i) {
        char *arg = argv[i];
        if (arg[0] != '-' || arg[1] == '\0') break;
        char *name = arg + 1;
        if (*name == '-') name++;
        if (*name == '\0') break;
        char *eq = strchr(name, '=');
        char *name_copy = eq ? xstrndup(name, (size_t)(eq - name)) : xstrdup(name);
        if (strcmp(name_copy, "h") == 0 || strcmp(name_copy, "help") == 0) {
            free(name_copy);
            print_usage(stderr);
            return 3;
        }
        bool known = is_bool_flag(name_copy) || is_string_flag(name_copy) || is_int_flag(name_copy);
        if (!known) {
            fprintf(stderr, "flag provided but not defined: -%s\n", name_copy);
            free(name_copy);
            print_usage(stderr);
            return 2;
        }
        const char *value = NULL;
        char *value_alloc = NULL;
        if (is_bool_flag(name_copy)) {
            if (eq) {
                value = eq + 1;
            } else {
                value = "true";
            }
        } else if (eq) {
            value = eq + 1;
        } else {
            if (i + 1 >= argc) {
                fprintf(stderr, "flag needs an argument: -%s\n", name_copy);
                free(name_copy);
                print_usage(stderr);
                return 2;
            }
            value = argv[++i];
        }
        char *err = NULL;
        if (!parse_flag_value(name_copy, value, o, &err)) {
            if (err && starts_with(err, "flag provided")) {
                fprintf(stderr, "%s\n", err);
                print_usage(stderr);
            } else if (is_int_flag(name_copy)) {
                fprintf(stderr, "invalid value \"%s\" for flag -%s: parse error\n", value, name_copy);
                print_usage(stderr);
            } else if (strcmp(name_copy, "timeout") == 0) {
                fprintf(stderr, "invalid value \"%s\" for flag -timeout: %s\n", value, err ? err : "parse error");
                print_usage(stderr);
            } else {
                fprintf(stderr, "invalid value \"%s\" for flag -%s: parse error\n", value, name_copy);
                print_usage(stderr);
            }
            free(err);
            free(value_alloc);
            free(name_copy);
            return 2;
        }
        free(name_copy);
    }
    return 0;
}

static Time time_now(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
    }
    return (Time){ .sec = (int64_t)ts.tv_sec, .nsec = (int32_t)ts.tv_nsec, .valid = true };
}

static bool parse_at_uri(const char *raw, char **repo_out, char **collection_out, char **err)
{
    char *trimmed = trim_dup(raw);
    if (!starts_with(trimmed, "at://")) {
        if (err) *err = xfmt("invalid AT-URI \"%s\": must start with at://", trimmed);
        free(trimmed);
        return false;
    }
    const char *rest = trimmed + 5;
    const char *slash = strchr(rest, '/');
    if (slash == NULL) {
        if (err) *err = xfmt("invalid AT-URI \"%s\": expected at://repo/collection", trimmed);
        free(trimmed);
        return false;
    }
    char *raw0 = xstrndup(rest, (size_t)(slash - rest));
    char *p0 = trim_dup(raw0);
    free(raw0);
    const char *second = slash + 1;
    const char *slash2 = strchr(second, '/');
    size_t len1 = slash2 ? (size_t)(slash2 - second) : strlen(second);
    char *raw1 = xstrndup(second, len1);
    char *p1 = trim_dup(raw1);
    free(raw1);
    if (p0[0] == '\0' || p1[0] == '\0') {
        if (err) *err = xfmt("invalid AT-URI \"%s\": expected at://repo/collection", trimmed);
        free(p0); free(p1); free(trimmed);
        return false;
    }
    if (repo_out) *repo_out = xstrdup(p0);
    if (collection_out) *collection_out = xstrdup(p1);
    free(p0); free(p1); free(trimmed);
    return true;
}

static char *zone_name_at(Time t)
{
    time_t sec = (time_t)t.sec;
    struct tm tm;
    if (localtime_r(&sec, &tm) == NULL) return xstrdup("UTC");
    char buf[64];
    if (strftime(buf, sizeof(buf), "%Z", &tm) == 0) return xstrdup("UTC");
    return xstrdup(buf);
}

static int run(CliOptions *o)
{
    if (o->version) {
        printf("%s %s\n", APP_NAME, APP_VERSION);
        return 0;
    }
    if (o->top < 1) { fprintf(stderr, "%s: -top must be at least 1\n", APP_NAME); return 1; }
    if (o->artists < 1) { fprintf(stderr, "%s: -artists must be at least 1\n", APP_NAME); return 1; }
    if (o->recent < 0) { fprintf(stderr, "%s: -recent must be zero or greater\n", APP_NAME); return 1; }
    if (o->max_records < 0) { fprintf(stderr, "%s: -max-records must be zero or greater\n", APP_NAME); return 1; }
    if (o->timeout_ns <= 0) { fprintf(stderr, "%s: -timeout must be greater than zero\n", APP_NAME); return 1; }

    char *cache_flag = trim_dup(o->cache);
    char *out_dir = path_dir(o->out);
    char *cache_path;
    if (cache_flag[0] == '\0') cache_path = path_join(out_dir, "cache.json");
    else cache_path = xstrdup(cache_flag);
    free(cache_flag);

    char *cache_err = NULL;
    DataCache *cache = cache_load(cache_path, &cache_err);
    if (cache_err != NULL) {
        if (o->offline) {
            fprintf(stderr, "%s: load -cache \"%s\": %s\n", APP_NAME, cache_path, cache_err);
            free(cache_err); free(cache_path); free(out_dir);
            return 1;
        }
        free(cache_err);
        cache = cache_new_empty();
    }

    char *tz_name = xstrdup(o->tz);
    char *cache_tz = trim_dup(cache->meta.tz);
    if (o->offline && !o->tz_set && cache_tz[0] != '\0') {
        free(tz_name);
        tz_name = xstrdup(cache_tz);
    }
    free(cache_tz);
    char *tz_err = NULL;
    if (!tz_set_location(tz_name, &tz_err)) {
        fprintf(stderr, "%s: %s\n", APP_NAME, tz_err ? tz_err : "invalid -tz");
        free(tz_err); free(tz_name); free(cache_path); free(out_dir);
        return 1;
    }

    HttpClient hc = { .timeout_secs = (double)o->timeout_ns / 1e9 };

    char *art_dir_flag = trim_dup(o->artwork_dir);
    char *art_dir;
    if (art_dir_flag[0] == '\0') art_dir = path_join(out_dir, "artwork");
    else art_dir = xstrdup(art_dir_flag);
    free(art_dir_flag);

    char *prefix = artwork_prefix(out_dir, art_dir);
    free(cache->meta.art_prefix);
    cache->meta.art_prefix = xstrdup(prefix);

    if (o->offline) {
        char *did_trim = trim_dup(cache->meta.did);
        if (did_trim[0] == '\0') {
            fprintf(stderr, "%s: -offline cache \"%s\" has no repo metadata; run once without -offline first\n", APP_NAME, cache_path);
            free(did_trim); free(prefix); free(tz_name); free(cache_path); free(out_dir); free(art_dir);
            return 1;
        }
        free(did_trim);
        if (!o->quiet) {
            char *synced = format_rfc3339(cache->meta.synced_at, tz_name);
            fprintf(stderr, "using cached records for %s (synced %s)\n", cache->meta.did, synced);
            free(synced);
        }
    } else {
        char *repo = trim_dup(o->repo);
        char *at_trim = trim_dup(o->at);
        if (at_trim[0] != '\0') {
            char *at_repo = NULL;
            char *at_coll = NULL;
            char *at_err = NULL;
            if (!parse_at_uri(o->at, &at_repo, &at_coll, &at_err)) {
                fprintf(stderr, "%s: %s\n", APP_NAME, at_err ? at_err : "invalid AT-URI");
                free(at_err); free(repo); free(at_trim); free(prefix); free(tz_name);
                free(cache_path); free(out_dir); free(art_dir);
                return 1;
            }
            free(repo);
            repo = at_repo;
            free(at_coll);
        }
        free(at_trim);
        if (repo[0] == '\0') {
            fprintf(stderr, "%s: repo must not be empty\n", APP_NAME);
            free(repo); free(prefix); free(tz_name); free(cache_path); free(out_dir); free(art_dir);
            return 1;
        }
        char *did = NULL, *handle = NULL, *pds = NULL, *id_err = NULL;
        if (!resolve_identity(&hc, repo, o->pds, &did, &handle, &pds, &id_err)) {
            fprintf(stderr, "%s: %s\n", APP_NAME, id_err ? id_err : "identity resolution failed");
            free(id_err); free(repo); free(prefix); free(tz_name); free(cache_path); free(out_dir); free(art_dir);
            return 1;
        }
        free(repo);
        if (!o->quiet) fprintf(stderr, "using PDS %s\n", pds);

        Fetched fetched = {0};
        StringMap counts = {0};
        int skipped = 0, estimated = 0;
        char *fetch_err = NULL;
        if (!fetch_collections(&hc, pds, did, o->max_records, o->quiet, &fetched, &counts, &skipped, &estimated, &fetch_err)) {
            fprintf(stderr, "%s: %s\n", APP_NAME, fetch_err ? fetch_err : "fetch failed");
            free(fetch_err); free(did); free(handle); free(pds);
            free(prefix); free(tz_name); free(cache_path); free(out_dir); free(art_dir);
            return 1;
        }
        merge_fetched(cache, &fetched);

        // Replace metadata, matching the original generator.
        free(cache->meta.handle); free(cache->meta.did); free(cache->meta.pds);
        free(cache->meta.tz); free(cache->meta.art_prefix);
        memset(&cache->meta, 0, sizeof(cache->meta));
        cache->meta.handle = xstrdup(handle);
        cache->meta.did = xstrdup(did);
        cache->meta.pds = xstrdup(pds);
        cache->meta.tz = xstrdup(tz_name);
        cache->meta.synced_at = time_now();
        cache->meta.skipped = fetched.skipped;
        cache->meta.estimated = fetched.estimated;
        cache->meta.collections = counts;
        cache->meta.art_prefix = xstrdup("");
        cache->version = 1;

        EnrichOptions eopts = {0};
        char *api_trim = trim_dup(o->api);
        eopts.api = trim_right_slashes(api_trim);
        free(api_trim);
        eopts.artwork = o->artwork;
        eopts.refresh = o->metadata_refresh;
        eopts.art_retry = o->artwork_refresh;
        eopts.quiet = o->quiet;
        eopts.out_dir = out_dir;
        eopts.art_dir = art_dir;
        char *enrich_err = NULL;
        if (!enrich_cache(&hc, cache, &eopts, &enrich_err)) {
            if (!o->quiet) fprintf(stderr, "metadata: %s\n", enrich_err ? enrich_err : "failed");
        }
        free(enrich_err);
        free(eopts.api);

        char *save_err = NULL;
        if (!cache_save(cache_path, cache, &save_err)) {
            if (!o->quiet) fprintf(stderr, "cache: %s\n", save_err ? save_err : "save failed");
        }
        free(save_err);
        free(did); free(handle); free(pds);
        free(prefix);
        prefix = xstrdup(cache->meta.art_prefix);
    }

    Time now = time_now();
    char *zone = zone_name_at(now);
    int offset = tz_offset_at(now);
    char *off = format_tz_offset(offset);
    char *tz_label = xfmt("%s (UTC%s)", zone, off);
    free(zone); free(off);

    PageOptions popts = {
        .top = o->top,
        .artist_top = o->artists,
        .recent = o->recent,
        .full_log = o->full_log,
        .title = o->title,
        .now = now,
        .tz_label = tz_label,
        .art_enabled = o->artwork || o->offline,
    };
    PageData *page = build_page(cache, &popts);
    attach_artist_photos(&hc, page, cache->meta.art_prefix, art_dir, !o->offline && o->artwork);
    if (o->dynamic_theme && !page->empty) apply_theme(page, art_dir);

    char *write_err = NULL;
    if (!write_page(o->out, page, &write_err)) {
        fprintf(stderr, "%s: %s\n", APP_NAME, write_err ? write_err : "write failed");
        free(write_err); free(tz_label); free(prefix); free(tz_name);
        free(cache_path); free(out_dir); free(art_dir);
        return 1;
    }
    if (!o->quiet) {
        fprintf(stderr, "wrote %s (%d movies, %d episodes, %d ratings)\n",
                o->out, (int)cache->movies.count, (int)cache->episodes.count, (int)cache->ratings.count);
    }
    free(tz_label); free(prefix); free(tz_name); free(cache_path); free(out_dir); free(art_dir);
    return 0;
}

int main(int argc, char **argv)
{
    CliOptions o = {0};
    int parsed = parse_args(argc, argv, &o);
    if (parsed == 3) return 0;
    if (parsed != 0) return parsed;
    return run(&o);
}
