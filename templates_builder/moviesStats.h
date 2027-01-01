#ifndef MOVIESSTATS_H
#define MOVIESSTATS_H

#include "common.h"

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

// Aggregation and rendering.
PageData *build_page(DataCache *cache, PageOptions *opts);
void apply_theme(PageData *page, const char *art_dir);
bool write_page(const char *path, PageData *page, char **err);
MoviesStatsYearReview *moviesStats_build_year_review(DataCache *cache, int year, const char *tz_label, const char *art_prefix, Time generated_at);
bool write_year_review_page(const char *path, MoviesStatsYearReview *review, const char *back_url, char **err);

#endif
