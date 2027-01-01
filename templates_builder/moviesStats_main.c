#define _GNU_SOURCE
#include "moviesStats.h"
#include "common_atproto.h"
#include <unistd.h>

#define FLAG_IMPLEMENTATION
#include "flag.h"
#include "cli_flags.h"

#define APP_NAME "moviesStats"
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
    int year_review_mode;
} CliOptions;

static int parse_year_review_mode(const char *s)
{
    if (!s || !*s || strcmp(s, "auto") == 0) return 0;
    if (strcmp(s, "force") == 0) return 1;
    if (strcmp(s, "off") == 0) return 2;
    return -1;
}

static void print_usage(void *ctx, FILE *f)
{
    cli_print_usage(ctx, f);
}

static void set_default_string(char **value)
{
    if (!*value) *value = "";
}

// Returns 0 on success, 2 for usage errors, 3 for -h/-help.
static int parse_args(int argc, char **argv, CliOptions *o)
{
    void *ctx = flag_c_new(APP_NAME);
    bool help = false, short_help = false;
    uint64_t top = 15, artists = 10, recent = 30, max_records = 0;
    char *timeout_str = NULL;
    char *tz_flag = NULL;
    char *year_review_flag = NULL;

    flag_c_str_var(ctx, &o->at, "at", NULL, "AT-URI, e.g. at://did:plc:.../xyz.opnshelf.movie");
    flag_c_str_var(ctx, &o->repo, "repo", DEFAULT_REPO, "Repo DID or handle");
    flag_c_str_var(ctx, &o->pds, "pds", NULL, "PDS base URL (resolved from the DID document when empty)");
    flag_c_str_var(ctx, &o->api, "api", DEFAULT_API, "Opnshelf metadata API base URL");
    flag_c_str_var(ctx, &o->out, "out", "index.html", "Output HTML file");
    flag_c_str_var(ctx, &tz_flag, "tz", NULL, "IANA time zone for display and daily buckets (default \"Local\")");
    flag_c_str_var(ctx, &o->title, "title", NULL, "Page title");
    flag_c_uint64_var(ctx, &top, "top", 15, "Number of rows/cards in top lists");
    flag_c_uint64_var(ctx, &artists, "artists", 10, "Number of most-watched artists to show");
    flag_c_uint64_var(ctx, &recent, "recent", 30, "Number of recent watches to show");
    flag_c_bool_var(ctx, &o->full_log, "full-log", false, "Include every watch in a collapsible table");
    flag_c_uint64_var(ctx, &max_records, "max-records", 0, "Maximum records to fetch per collection (0 = all)");
    flag_c_str_var(ctx, &timeout_str, "timeout", "30s", "Per-request HTTP timeout (for example 30s, 2m)");
    flag_c_bool_var(ctx, &o->quiet, "quiet", false, "Suppress progress output");
    flag_c_bool_var(ctx, &o->version, "version", false, "Print version and exit");
    flag_c_bool_var(ctx, &o->offline, "offline", false, "Render from the JSON cache without fetching records");
    flag_c_str_var(ctx, &o->cache, "cache", NULL, "JSON data cache file (default <output dir>/cache.json)");
    flag_c_bool_var(ctx, &o->artwork, "artwork", true, "Download and cache posters");
    flag_c_str_var(ctx, &o->artwork_dir, "artwork-dir", NULL, "Artwork cache directory (default <output dir>/artwork)");
    flag_c_bool_var(ctx, &o->artwork_refresh, "artwork-refresh", false, "Re-check posters that were previously marked missing");
    flag_c_bool_var(ctx, &o->metadata_refresh, "metadata-refresh", false, "Re-fetch every TMDB metadata record");
    flag_c_bool_var(ctx, &o->dynamic_theme, "dynamic-theme", true, "Pick a Gruvbox accent from the top poster's dominant hue");
    flag_c_str_var(ctx, &year_review_flag, "year-review", "auto", "Year in review: auto (once in December), force (generate now), or off");
    flag_c_bool_var(ctx, &help, "help", false, "Show this help message and exit");
    flag_c_bool_var(ctx, &short_help, "h", false, "Short form of -help");

    CliBoolFlag bools[] = {
        {"full-log", &o->full_log}, {"quiet", &o->quiet}, {"version", &o->version},
        {"offline", &o->offline}, {"artwork", &o->artwork},
        {"artwork-refresh", &o->artwork_refresh}, {"metadata-refresh", &o->metadata_refresh},
        {"dynamic-theme", &o->dynamic_theme}, {"help", &help}, {"h", &short_help},
    };
    static const char *const value_flags[] = {
        "at", "repo", "pds", "api", "out", "tz", "title", "top", "artists",
        "recent", "max-records", "timeout", "cache", "artwork-dir", "year-review",
    };
    char *parse_err = NULL;
    bool ok = cli_flag_parse(ctx, argc > 0 ? argc - 1 : 0, argv + 1,
                             bools, sizeof(bools) / sizeof(bools[0]),
                             value_flags, sizeof(value_flags) / sizeof(value_flags[0]),
                             &parse_err);
    if (!ok) {
        char *msg = parse_err ? parse_err : cli_flag_error_text(ctx);
        fprintf(stderr, "%s: %s\n", APP_NAME, msg);
        free(msg);
        print_usage(ctx, stderr);
        flag_c_free(ctx);
        return 2;
    }
    if (help || short_help) {
        print_usage(ctx, stdout);
        flag_c_free(ctx);
        return 3;
    }
    if (top > INT_MAX || artists > INT_MAX || recent > INT_MAX || max_records > INT_MAX) {
        fprintf(stderr, "%s: numeric flag value is too large\n", APP_NAME);
        flag_c_free(ctx);
        return 2;
    }
    {
        int mode = parse_year_review_mode(year_review_flag ? year_review_flag : "auto");
        if (mode < 0) {
            fprintf(stderr, "%s: invalid value \"%s\" for flag -year-review (use auto, force, or off)\n", APP_NAME, year_review_flag ? year_review_flag : "");
            flag_c_free(ctx);
            return 2;
        }
        o->year_review_mode = mode;
    }
    o->top = (int)top;
    o->artists = (int)artists;
    o->recent = (int)recent;
    o->max_records = (int)max_records;
    if (!parse_duration_ns(timeout_str, &o->timeout_ns)) {
        fprintf(stderr, "%s: invalid value \"%s\" for flag -timeout: parse error\n", APP_NAME, timeout_str);
        flag_c_free(ctx);
        return 2;
    }
    set_default_string(&o->at);
    set_default_string(&o->pds);
    set_default_string(&o->title);
    set_default_string(&o->cache);
    set_default_string(&o->artwork_dir);
    o->tz_set = tz_flag != NULL;
    o->tz = tz_flag ? tz_flag : "Local";
    flag_c_free(ctx);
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
            atproto_parse_at_uri(o->at, &at_repo, &at_coll, &at_err);
            if (at_err) {
                fprintf(stderr, "%s: %s\n", APP_NAME, at_err);
                free(at_err); free(at_repo); free(at_coll); free(repo); free(at_trim); free(prefix); free(tz_name);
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
        if (!atproto_resolve_identity(&hc, repo, o->pds, &did, &handle, &pds, &id_err)) {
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

    Time now;
    if (o->offline) {
        now = cache->meta.synced_at;
        if (!now.valid) now = (Time){ .sec = 0, .nsec = 0, .valid = true };
    } else {
        now = time_now();
    }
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
    time_t now_sec = (time_t)now.sec;
    struct tm now_tm;
    localtime_r(&now_sec, &now_tm);
    int review_year = now_tm.tm_year + 1900;
    char *year_str = xfmt("%d", review_year);
    char *review_dir = path_join(out_dir, year_str);
    char *review_path = path_join(review_dir, "index.html");
    bool review_exists = access(review_path, F_OK) == 0;
    bool generate_review = false;
    if (o->year_review_mode == 1) generate_review = true;
    else if (o->year_review_mode == 0) generate_review = now_tm.tm_mon + 1 == 12 && !review_exists;
    bool link_review = generate_review || review_exists;

    PageData *page = build_page(cache, &popts);
    if (link_review) {
        page->review_year = review_year;
        page->review_url = xfmt("%d/", review_year);
    }
    attach_artist_photos(&hc, page, cache->meta.art_prefix, art_dir, !o->offline && o->artwork);
    if (o->dynamic_theme && !page->empty) apply_theme(page, art_dir);

    char *write_err = NULL;
    if (!write_page(o->out, page, &write_err)) {
        fprintf(stderr, "%s: %s\n", APP_NAME, write_err ? write_err : "write failed");
        free(write_err); free(year_str); free(review_dir); free(review_path);
        free(tz_label); free(prefix); free(tz_name);
        free(cache_path); free(out_dir); free(art_dir);
        return 1;
    }
    if (!o->quiet) {
        fprintf(stderr, "wrote %s (%d movies, %d episodes, %d ratings)\n",
                o->out, (int)cache->movies.count, (int)cache->episodes.count, (int)cache->ratings.count);
    }
    if (generate_review) {
        char *review_prefix = artwork_prefix(review_dir, art_dir);
        MoviesStatsYearReview *review = moviesStats_build_year_review(cache, review_year, tz_label, review_prefix, now);
        const char *base = strrchr(o->out, '/');
        base = base ? base + 1 : o->out;
        char *back_url = xfmt("../%s", base);
        char *review_err = NULL;
        if (!write_year_review_page(review_path, review, back_url, &review_err)) {
            fprintf(stderr, "%s: %s\n", APP_NAME, review_err ? review_err : "write review failed");
            free(review_err); free(back_url); free(review_prefix);
            free(year_str); free(review_dir); free(review_path);
            free(tz_label); free(prefix); free(tz_name); free(cache_path); free(out_dir); free(art_dir);
            return 1;
        }
        if (!o->quiet) {
            fprintf(stderr, "wrote %s (%d films, %d episodes, %d ratings)\n",
                    review_path, review->movie_watches, review->episode_watches, review->rating_count);
        }
        free(back_url); free(review_prefix);
    }
    free(year_str); free(review_dir); free(review_path);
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
