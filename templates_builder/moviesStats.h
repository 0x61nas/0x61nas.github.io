#ifndef MOVIESSTATS_H
#define MOVIESSTATS_H

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <time.h>
#include <sys/stat.h>
#include <limits.h>
#include <unistd.h>

typedef struct {
    int64_t sec;
    int32_t nsec;
    bool valid;
} Time;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Buffer;

#define VEC_DECL(Name, Type) typedef struct { Type *items; size_t count; size_t cap; } Name
#define VEC_APPEND(vec, value) do { \
    if ((vec).count == (vec).cap) { \
        (vec).cap = (vec).cap ? (vec).cap * 2 : 8; \
        (vec).items = realloc((vec).items, (vec).cap * sizeof(*(vec).items)); \
        if ((vec).items == NULL) { fprintf(stderr, "out of memory\n"); exit(1); } \
    } \
    (vec).items[(vec).count++] = (value); \
} while (0)

typedef struct {
    char *key;
    void *val;
} MapEntry;

typedef struct {
    MapEntry *entries;
    size_t cap;
    size_t count;
} StringMap;

VEC_DECL(StrVec, char *);

typedef struct {
    char *id;
    char *name;
    char *profile_path;
} PersonMeta;
VEC_DECL(PersonVec, PersonMeta);

typedef struct {
    char *id;
    char *title;
    char *original_title;
    char *release_date;
    double runtime;
    StrVec genres;
    PersonVec people;
    char *poster_path;
    char *backdrop_path;
    double vote_average;
    char *overview;
    Time meta_checked_at;
    Time credits_checked_at;
    bool meta_missing;
    char *poster_file;
    char *poster_source_url;
    Time poster_checked_at;
    bool poster_missing;
} MovieMeta;

typedef struct {
    char *id;
    char *name;
    char *original_name;
    char *first_air_date;
    double episode_runtime;
    StrVec genres;
    PersonVec people;
    char *poster_path;
    char *backdrop_path;
    double vote_average;
    char *overview;
    int number_of_seasons;
    int number_of_episodes;
    Time meta_checked_at;
    Time credits_checked_at;
    bool meta_missing;
    char *poster_file;
    char *poster_source_url;
    Time poster_checked_at;
    bool poster_missing;
} ShowMeta;

typedef struct {
    char *key;
    char *show_id;
    int season;
    int episode;
    char *name;
    char *overview;
    char *air_date;
    double runtime;
    char *still_path;
    double vote_average;
    Time meta_checked_at;
    bool meta_missing;
} EpisodeMeta;

typedef struct {
    char *display_name;
    char *avatar_cid;
    char *avatar_mime;
    char *avatar_file;
    char *avatar_source_url;
    bool avatar_missing;
    Time avatar_checked_at;
    Time created_at;
    Time updated_at;
} ProfileRecord;

typedef struct {
    char *uri;
    char *subject_did;
    char *handle;
    Time created;
} FollowRecord;
VEC_DECL(FollowVec, FollowRecord);

typedef struct {
    char *uri;
    char *rkey;
    char *name;
    char *slug;
    char *description;
    bool is_default;
    Time created;
} ListRecord;
VEC_DECL(ListVec, ListRecord);

typedef struct {
    char *uri;
    char *list_rkey;
    char *media_id;
    char *kind;
    int season;
    int episode;
    Time created;
} ListItemRecord;
VEC_DECL(ListItemVec, ListItemRecord);

typedef struct {
    char *uri;
    char *movie_id;
    char *source;
    Time watched;
    Time created;
} MovieWatch;
VEC_DECL(MovieWatchVec, MovieWatch);

typedef struct {
    char *uri;
    char *show_id;
    char *source;
    int season;
    int episode;
    Time watched;
    Time created;
} EpisodeWatch;
VEC_DECL(EpisodeWatchVec, EpisodeWatch);

typedef struct {
    char *uri;
    char *kind;
    char *media_id;
    int season;
    int episode;
    int rating;
    Time created;
} RatingRecord;
VEC_DECL(RatingVec, RatingRecord);

typedef struct {
    char *handle;
    char *did;
    char *pds;
    char *tz;
    Time synced_at;
    int skipped;
    int estimated;
    StringMap collections;
    char *art_prefix;
} CacheMeta;

typedef struct {
    int version;
    CacheMeta meta;
    ProfileRecord profile;
    FollowVec follows;
    ListVec lists;
    MovieWatchVec movies;
    EpisodeWatchVec episodes;
    RatingVec ratings;
    ListItemVec list_items;
    StringMap movie_meta;
    StringMap show_meta;
    StringMap episode_meta;
    StringMap season_checked;
} DataCache;

typedef struct {
    char *name;
    char *accent;
    char *accent2;
    char *soft;
    char *line;
} PageTheme;

typedef struct {
    char *label;
    int value;
    double height;
    bool show_label;
    char *title;
} ChartBar;
VEC_DECL(ChartBarVec, ChartBar);

typedef struct {
    int rating;
    int count;
    double width;
} RatingBar;
VEC_DECL(RatingBarVec, RatingBar);

typedef struct {
    char *name;
    int count;
    double width;
} GenreBar;
VEC_DECL(GenreBarVec, GenreBar);

typedef struct {
    Time date;
    int movies;
    int episodes;
    int total;
    double minutes;
    int level;
    char *title;
} DayStat;
VEC_DECL(DayStatVec, DayStat);

typedef struct {
    bool empty;
    int level;
    char *title;
} HeatCell;
VEC_DECL(HeatCellVec, HeatCell);

typedef struct {
    int year;
    HeatCellVec cells;
    int weeks;
    int watches;
    int active;
    bool is_default;
} HeatYear;
VEC_DECL(HeatYearVec, HeatYear);

typedef struct {
    char *show_id;
    char *name;
    char *poster;
    char *url;
    char *initial;
    int episodes;
    int seasons;
    char *hours;
    char *genres;
    double vote;
    Time last;
    char *poster_file;
} ShowCard;
VEC_DECL(ShowCardVec, ShowCard);

typedef struct {
    char *movie_id;
    char *title;
    char *poster;
    char *url;
    char *initial;
    char *year;
    char *runtime;
    int watches;
    int rating;
    char *genres;
    Time last;
    char *poster_file;
} MovieCard;
VEC_DECL(MovieCardVec, MovieCard);

typedef struct {
    char *id;
    char *name;
    char *profile_path;
    char *photo;
    char *initial;
    char *url;
    int rank;
    int works;
    int movies;
    int shows;
    int watches;
} ArtistCard;
VEC_DECL(ArtistCardVec, ArtistCard);

typedef struct {
    char *title;
    char *subtitle;
    char *poster;
    char *url;
    char *initial;
    char *kind;
    int rating;
    Time when;
} RatedCard;
VEC_DECL(RatedCardVec, RatedCard);

typedef struct {
    char *kind;
    char *badge;
    char *title;
    char *subtitle;
    char *poster;
    char *url;
    char *initial;
    Time when;
    int rating;
} WatchItem;
VEC_DECL(WatchItemVec, WatchItem);

typedef struct {
    char *did;
    char *handle;
    Time created;
} FollowView;
VEC_DECL(FollowViewVec, FollowView);

typedef struct {
    char *media_id;
    char *kind;
    char *title;
    char *subtitle;
    char *poster;
    char *url;
    char *initial;
    Time created;
} ListItemView;
VEC_DECL(ListItemViewVec, ListItemView);

typedef struct {
    char *name;
    char *slug;
    char *description;
    bool is_default;
    Time created;
    ListItemViewVec items;
    int more;
} ListView;
VEC_DECL(ListViewVec, ListView);

typedef struct {
    char *app_name;
    char *app_version;
    char *title;

    char *handle;
    char *did;
    char *pds;
    char *display_name;
    char *initial;
    char *avatar_url;

    Time generated_at;
    Time now;
    char *tz_label;
    bool empty;
    PageTheme theme;

    Time synced_at;
    StringMap collections;
    char **collection_keys;
    size_t collection_key_count;
    int record_count;
    int skipped;
    int estimated;
    bool art_enabled;

    int movie_records;
    int unique_movies;
    int episode_records;
    int unique_shows;
    int unique_seasons;
    int re_watches;
    double movie_minutes;
    double episode_minutes;
    double total_minutes;
    int rating_count;
    double avg_rating;
    Time first_watch;
    Time last_watch;
    int days_watched;
    int list_count;
    int follow_count;

    ChartBarVec months;
    ChartBarVec years;
    ChartBarVec weekdays;
    ChartBarVec hours;
    RatingBarVec ratings;
    GenreBarVec genres;
    ChartBarVec genre_chart;
    DayStatVec days;
    HeatYearVec heat_years;

    ShowCardVec top_shows;
    MovieCardVec top_movies;
    ArtistCardVec top_artists;
    RatedCardVec top_rated;
    WatchItemVec recent;
    WatchItemVec log;

    ListViewVec lists;
    FollowViewVec follows;

    int review_year;
    char *review_url;
} PageData;

typedef struct {
    int top;
    int artist_top;
    int recent;
    bool full_log;
    char *title;
    Time now;
    char *tz_label;
    bool art_enabled;
} PageOptions;

typedef struct {
    char *label;
    char *current;
    char *previous;
    char *change;
    bool up;
    bool down;
} YearReviewMetric;
VEC_DECL(YearReviewMetricVec, YearReviewMetric);

typedef struct {
    int rank;
    char *title;
    char *subtitle;
    char *detail;
    char *image;
    char *url;
} YearReviewItem;
VEC_DECL(YearReviewItemVec, YearReviewItem);

typedef struct {
    char *label;
    char *title;
    char *subtitle;
    char *when;
} YearReviewFirst;
VEC_DECL(YearReviewFirstVec, YearReviewFirst);

typedef struct {
    int year;
    int previous_year;
    char *name;
    char *handle;
    char *tz_label;
    Time generated_at;
    bool empty;
    bool has_previous;
    int movie_watches;
    int episode_watches;
    int unique_films;
    int unique_shows;
    int active_days;
    int rating_count;
    double total_minutes;
    YearReviewMetricVec metrics;
    YearReviewItemVec top_films;
    YearReviewItemVec top_shows;
    YearReviewFirstVec firsts;
} MoviesStatsYearReview;

typedef struct MusicStatsHttp {
    double timeout_secs;
} MusicStatsHttp;
typedef MusicStatsHttp HttpClient;

typedef struct {
    MovieWatchVec movies;
    EpisodeWatchVec episodes;
    RatingVec ratings;
    FollowVec follows;
    ListVec lists;
    ListItemVec list_items;
    ProfileRecord profile;
    int estimated;
    int skipped;
} Fetched;

typedef struct {
    char *api;
    bool artwork;
    bool refresh;
    bool art_retry;
    bool quiet;
    char *out_dir;
    char *art_dir;
    char *prefix;
} EnrichOptions;

// Buffer and string helpers.
void buf_append(Buffer *b, const void *data, size_t len);
void buf_cstr(Buffer *b, const char *s);
void buf_char(Buffer *b, char c);
void buf_fmt(Buffer *b, const char *fmt, ...);
char *buf_to_cstr(Buffer *b);
void *xcalloc(size_t n, size_t size);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xfmt(const char *fmt, ...);
char *trim_dup(const char *s);
char *clean_space(const char *s);
char *trim_right_slashes(const char *s);
bool starts_with(const char *s, const char *prefix);
bool ends_with(const char *s, const char *suffix);

// Time, formatting and time zone helpers.
bool parse_time_rfc3339(const char *s, Time *out);
bool parse_duration_ns(const char *s, int64_t *out_ns);
bool time_less(Time a, Time b);
bool time_after(Time a, Time b);
bool time_equal(Time a, Time b);
bool tz_set_location(const char *name, char **err);
int tz_offset_at(Time t);
char *format_tz_offset(int offset);
char *format_date(Time t);
char *format_month(Time t);
char *format_datetime(Time t);
char *format_timeofday(Time t);
char *format_comma(long long n);
char *format_long(long long n);
char *format_duration(double minutes);
char *format_hours_func(double minutes);
char *format_fixed1(double value);
char *format_css_style(const char *prop, double pct);
char *format_rfc3339(Time t, const char *tz_name);

// Path, URL and hashing helpers.
char *url_path_escape(const char *s);
char *url_query_escape(const char *s);
char *path_dir(const char *path);
char *path_join(const char *a, const char *b);
char *path_abs(const char *path);
char *path_rel(const char *base, const char *target);
char *artwork_prefix(const char *output_dir, const char *art_dir);
char *uri_rkey(const char *uri);
char *extension_for_url(const char *raw);
char *extension_for_mime(const char *mime);
char *sha256_hex(const void *data, size_t len);
char *cache_key(const char *const *parts, size_t count);

// String maps.
void *map_get(const StringMap *m, const char *key);
bool map_has(const StringMap *m, const char *key);
void map_set(StringMap *m, const char *key, void *val);
void map_set_int(StringMap *m, const char *key, long long value);
bool map_get_int(const StringMap *m, const char *key, long long *out);
size_t map_count(const StringMap *m);
char **map_sorted_keys(const StringMap *m, size_t *count);

// JSON.
typedef enum {
    J_NULL,
    J_BOOL,
    J_NUMBER,
    J_STRING,
    J_ARRAY,
    J_OBJECT
} JType;

typedef struct JVal {
    JType type;
    bool boolean;
    double number;
    char *string;
    size_t slen;
    struct JVal **items;
    size_t len;
    size_t cap;
    char **keys;
} JVal;
JVal *json_parse(const char *text, size_t len, char **err);
const JVal *j_get(const JVal *obj, const char *key);
const char *j_str(const JVal *obj, const char *key);
double j_num(const JVal *obj, const char *key, double def);
long long j_int(const JVal *obj, const char *key, long long def);
bool j_bool(const JVal *obj, const char *key, bool def);
size_t j_len(const JVal *val);
const JVal *j_at(const JVal *val, size_t index);
const char *j_string_value(const JVal *val);
double j_number_value(const JVal *val);
const JVal *j_field_at(const JVal *obj, size_t index, const char **key);
void musicStats_json_free(JVal *v);

// Cache.
DataCache *cache_new_empty(void);
DataCache *cache_load(const char *path, char **err);
bool cache_save(const char *path, DataCache *cache, char **err);

// Networking and metadata.
bool http_fetch(HttpClient *hc, const char *url, const char *accept, Buffer *body,
                char **content_type, int *status, char **err);
bool fetch_collections(HttpClient *hc, const char *pds, const char *did, int max_records,
                       bool quiet, Fetched *fetched, StringMap *counts, int *skipped,
                       int *estimated, char **err);
void merge_fetched(DataCache *cache, Fetched *fetched);
bool enrich_cache(HttpClient *hc, DataCache *cache, EnrichOptions *opts, char **err);
void attach_artist_photos(HttpClient *hc, PageData *page, const char *prefix,
                          const char *art_dir, bool download);
bool dominant_hue(const char *path, int *hue_out);

// Progress bars with elapsed time and ETA.
typedef struct Progress Progress;
Progress *progress_start(const char *label, size_t total, bool quiet);
void progress_set(Progress *p, size_t current, const char *detail);
void progress_advance(Progress *p, const char *detail);
void progress_finish(Progress *p, const char *detail);

// Aggregation and rendering.
PageData *build_page(DataCache *cache, PageOptions *opts);
void apply_theme(PageData *page, const char *art_dir);
bool write_page(const char *path, PageData *page, char **err);
MoviesStatsYearReview *moviesStats_build_year_review(DataCache *cache, int year, const char *tz_label, const char *art_prefix);
bool write_year_review_page(const char *path, MoviesStatsYearReview *review, const char *back_url, char **err);

#endif
