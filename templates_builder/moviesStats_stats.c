#define _GNU_SOURCE
#include "moviesStats.h"

static const char *short_months_s[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
static const char *long_months_s[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
static const char *short_days_s[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char *long_days_s[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};

static void oom(void)
{
    fprintf(stderr, "out of memory\n");
    exit(1);
}

static char *art_url(const char *prefix, const char *file)
{
    char *f = trim_dup(file);
    if (f[0] == '\0') { free(f); return xstrdup(""); }
    if (starts_with(f, "http://") || starts_with(f, "https://") || f[0] == '/') return f;
    char *out = xfmt("%s%s", prefix ? prefix : "", f);
    free(f);
    return out;
}

static char *initial_of(const char *s)
{
    char *trimmed = trim_dup(s);
    if (trimmed[0] == '\0') { free(trimmed); return xstrdup("?"); }
    unsigned char c = (unsigned char)trimmed[0];
    char *out;
    if (c >= 'a' && c <= 'z') out = xfmt("%c", c - 'a' + 'A');
    else {
        int len = 1;
        if (c >= 0xC0 && c < 0xE0) len = 2;
        else if (c >= 0xE0 && c < 0xF0) len = 3;
        else if (c >= 0xF0) len = 4;
        out = xstrndup(trimmed, (size_t)len);
    }
    free(trimmed);
    return out;
}

static char *year_of(const char *date)
{
    char *trimmed = trim_dup(date);
    size_t n = strlen(trimmed);
    char *out = n >= 4 ? xstrndup(trimmed, 4) : xstrdup("");
    free(trimmed);
    return out;
}

static char *first_genre(const StrVec *genres)
{
    if (genres->count == 0) return xstrdup("");
    return xstrdup(genres->items[0]);
}

static char *join_genres(const StrVec *genres)
{
    Buffer b = {0};
    for (size_t i = 0; i < genres->count; ++i) {
        if (i > 0) buf_cstr(&b, " · ");
        buf_cstr(&b, genres->items[i]);
    }
    return b.data ? b.data : xstrdup("");
}

static char *join_nonempty(const char *a, const char *b)
{
    char *ta = trim_dup(a);
    char *tb = trim_dup(b);
    char *out;
    if (ta[0] && tb[0]) out = xfmt("%s · %s", a, b);
    else if (ta[0]) out = xstrdup(a);
    else if (tb[0]) out = xstrdup(b);
    else out = xstrdup("");
    free(ta); free(tb);
    return out;
}

static char *title_case(const char *s)
{
    char *trimmed = trim_dup(s);
    if (trimmed[0] == '\0') { free(trimmed); return xstrdup(""); }
    unsigned char c = (unsigned char)trimmed[0];
    if (c >= 'a' && c <= 'z') trimmed[0] = (char)(c - 'a' + 'A');
    return trimmed;
}

static char *personalise_list_description(const char *description)
{
    char *t = trim_dup(description ? description : "");
    char *out;
    if (strcmp(t, "Items you want to watch") == 0) out = xstrdup("Items I want to watch");
    else if (strcmp(t, "Your favorite items") == 0) out = xstrdup("My favorite items");
    else out = xstrdup(description ? description : "");
    free(t);
    return out;
}

static char *rating_lookup_key(const char *kind, const char *media_id, int season, int episode)
{
    if (strcmp(kind, "episode") == 0 || strcmp(kind, "season") == 0) {
        return xfmt("%s|%s|%d|%d", kind, media_id, season, episode);
    }
    return xfmt("%s|%s", kind, media_id);
}

static char *episode_key_str(const char *show_id, int season, int episode)
{
    return xfmt("%s/%d/%d", show_id, season, episode);
}

static char *season_key_str(const char *show_id, int season)
{
    return xfmt("%s/%d", show_id, season);
}

static char *tmdb_movie_url(const char *id)
{
    char *esc = url_path_escape(id);
    char *out = xfmt("https://www.themoviedb.org/movie/%s", esc);
    free(esc);
    return out;
}

static char *tmdb_show_url(const char *id)
{
    char *esc = url_path_escape(id);
    char *out = xfmt("https://www.themoviedb.org/tv/%s", esc);
    free(esc);
    return out;
}

static char *local_date_key(Time when)
{
    time_t sec = (time_t)when.sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    return xfmt("%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

static Time local_day_start(Time when)
{
    time_t sec = (time_t)when.sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    tm.tm_hour = 0; tm.tm_min = 0; tm.tm_sec = 0; tm.tm_isdst = -1;
    time_t day = mktime(&tm);
    return (Time){ .sec = (int64_t)day, .nsec = 0, .valid = true };
}

static int64_t civil_daynumber(int y, int m, int d)
{
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    time_t sec = timegm(&tm);
    return (int64_t)(sec / 86400);
}

static char *format_civil_date(int64_t daynum, bool with_weekday)
{
    time_t sec = (time_t)(daynum * 86400);
    struct tm tm;
    gmtime_r(&sec, &tm);
    if (with_weekday) {
        return xfmt("%s, %s %d, %d", short_days_s[tm.tm_wday], short_months_s[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900);
    }
    return xfmt("%s %d, %d", short_months_s[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900);
}

static char *civil_date_key(int64_t daynum)
{
    time_t sec = (time_t)(daynum * 86400);
    struct tm tm;
    gmtime_r(&sec, &tm);
    return xfmt("%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

static double bar_height(int value, int max)
{
    if (value <= 0 || max <= 0) return 0;
    double height = (double)value / (double)max * 100.0;
    if (height < 2) height = 2;
    if (height > 100) height = 100;
    return round(height * 10.0) / 10.0;
}

static int percentile(const int *sorted, size_t n, double p)
{
    if (n == 0) return 0;
    long index = (long)ceil(p * (double)n) - 1;
    if (index < 0) index = 0;
    if (index >= (long)n) index = (long)n - 1;
    return sorted[index];
}

static int daily_level(int count, int p50, int p75, int p90)
{
    if (count <= 0) return 0;
    if (count <= p50) return 1;
    if (count <= p75) return 2;
    if (count <= p90) return 3;
    return 4;
}

static RatingRecord *rating_for(StringMap *rating_by_key, const char *kind, const char *media_id, int season, int episode)
{
    char *key = rating_lookup_key(kind, media_id, season, episode);
    RatingRecord *r = map_get(rating_by_key, key);
    free(key);
    return r;
}

static char *lower_str(const char *s)
{
    char *out = xstrdup(s ? s : "");
    for (char *p = out; *p; ++p) *p = (char)tolower((unsigned char)*p);
    return out;
}

typedef struct {
    char *id;
    int episodes;
    StringMap seasons;
    Time last;
    double minutes;
} ShowAgg;

typedef struct {
    char *id;
    char *name;
    char *profile_path;
    StringMap works;
    int movies;
    int shows;
    int watches;
} ArtistAgg;

static RatedCard rated_card_for(DataCache *cache, const char *prefix, RatingRecord *r)
{
    RatedCard card = {0};
    card.kind = title_case(r->kind);
    card.rating = r->rating;
    card.when = r->created;
    card.url = tmdb_show_url(r->media_id);
    char *poster_file = xstrdup("");
    if (strcmp(r->kind, "movie") == 0) {
        free(card.url);
        card.url = tmdb_movie_url(r->media_id);
        card.title = xfmt("Movie %s", r->media_id);
        MovieMeta *m = map_get(&cache->movie_meta, r->media_id);
        if (m) {
            if (m->title[0]) { free(card.title); card.title = xstrdup(m->title); }
            free(poster_file); poster_file = xstrdup(m->poster_file);
            char *yr = year_of(m->release_date);
            char *dur = format_duration(m->runtime);
            free(card.subtitle);
            card.subtitle = join_nonempty(yr, dur);
            free(yr); free(dur);
        }
    } else if (strcmp(r->kind, "show") == 0) {
        card.title = xfmt("Show %s", r->media_id);
        card.subtitle = xstrdup("Series");
        ShowMeta *m = map_get(&cache->show_meta, r->media_id);
        if (m) {
            if (m->name[0]) { free(card.title); card.title = xstrdup(m->name); }
            free(poster_file); poster_file = xstrdup(m->poster_file);
            char *yr = year_of(m->first_air_date);
            char *fg = first_genre(&m->genres);
            free(card.subtitle);
            card.subtitle = join_nonempty(yr, fg);
            free(yr); free(fg);
        }
    } else if (strcmp(r->kind, "season") == 0) {
        card.title = xfmt("Show %s", r->media_id);
        free(card.kind);
        card.kind = xfmt("Season %d", r->season);
        free(card.url);
        card.url = tmdb_show_url(r->media_id);
        ShowMeta *m = map_get(&cache->show_meta, r->media_id);
        if (m) {
            if (m->name[0]) { free(card.title); card.title = xstrdup(m->name); }
            free(poster_file); poster_file = xstrdup(m->poster_file);
            char *yr = year_of(m->first_air_date);
            char *fg = first_genre(&m->genres);
            free(card.subtitle);
            card.subtitle = join_nonempty(yr, fg);
            free(yr); free(fg);
        }
    } else if (strcmp(r->kind, "episode") == 0) {
        card.title = xfmt("Show %s", r->media_id);
        free(card.subtitle);
        card.subtitle = xfmt("S%02dE%02d", r->season, r->episode);
        char *ek = episode_key_str(r->media_id, r->season, r->episode);
        EpisodeMeta *ep = map_get(&cache->episode_meta, ek);
        if (ep && ep->name[0]) {
            char *sub = xfmt("%s · %s", card.subtitle, ep->name);
            free(card.subtitle);
            card.subtitle = sub;
        }
        free(ek);
        ShowMeta *m = map_get(&cache->show_meta, r->media_id);
        if (m) {
            if (m->name[0]) { free(card.title); card.title = xstrdup(m->name); }
            free(poster_file); poster_file = xstrdup(m->poster_file);
        }
    }
    card.poster = art_url(prefix, poster_file);
    free(poster_file);
    card.initial = initial_of(card.title);
    return card;
}

static ListItemView list_item_view_for(DataCache *cache, const char *prefix, ListItemRecord *item)
{
    ListItemView view = {0};
    view.media_id = xstrdup(item->media_id);
    view.kind = title_case(item->kind);
    view.created = item->created;
    view.url = tmdb_show_url(item->media_id);
    char *poster_file = xstrdup("");
    if (strcmp(item->kind, "movie") == 0) {
        free(view.url); view.url = tmdb_movie_url(item->media_id);
        view.title = xfmt("Movie %s", item->media_id);
        MovieMeta *m = map_get(&cache->movie_meta, item->media_id);
        if (m) {
            if (m->title[0]) { free(view.title); view.title = xstrdup(m->title); }
            free(poster_file); poster_file = xstrdup(m->poster_file);
            char *yr = year_of(m->release_date);
            char *dur = format_duration(m->runtime);
            view.subtitle = join_nonempty(yr, dur);
            free(yr); free(dur);
        }
    } else if (strcmp(item->kind, "show") == 0) {
        view.title = xfmt("Show %s", item->media_id);
        ShowMeta *m = map_get(&cache->show_meta, item->media_id);
        if (m) {
            if (m->name[0]) { free(view.title); view.title = xstrdup(m->name); }
            free(poster_file); poster_file = xstrdup(m->poster_file);
            char *yr = year_of(m->first_air_date);
            char *fg = first_genre(&m->genres);
            view.subtitle = join_nonempty(yr, fg);
            free(yr); free(fg);
        }
    } else if (strcmp(item->kind, "season") == 0) {
        view.title = xfmt("Show %s", item->media_id);
        free(view.kind);
        view.kind = xfmt("Season %d", item->season);
        ShowMeta *m = map_get(&cache->show_meta, item->media_id);
        if (m) {
            if (m->name[0]) { free(view.title); view.title = xstrdup(m->name); }
            free(poster_file); poster_file = xstrdup(m->poster_file);
            char *yr = year_of(m->first_air_date);
            char *fg = first_genre(&m->genres);
            view.subtitle = join_nonempty(yr, fg);
            free(yr); free(fg);
        }
    } else if (strcmp(item->kind, "episode") == 0) {
        view.title = xfmt("Show %s", item->media_id);
        free(view.kind);
        view.kind = xfmt("S%02dE%02d", item->season, item->episode);
        char *ek = episode_key_str(item->media_id, item->season, item->episode);
        EpisodeMeta *ep = map_get(&cache->episode_meta, ek);
        if (ep && ep->name[0]) view.subtitle = xstrdup(ep->name);
        free(ek);
        ShowMeta *m = map_get(&cache->show_meta, item->media_id);
        if (m) {
            if (m->name[0]) { free(view.title); view.title = xstrdup(m->name); }
            free(poster_file); poster_file = xstrdup(m->poster_file);
        }
    }
    view.poster = art_url(prefix, poster_file);
    free(poster_file);
    view.initial = initial_of(view.title);
    return view;
}

typedef struct {
    int year;
    int watches;
    int active;
} YearAgg;

typedef struct {
    char *name;
    int count;
} GenreCount;

typedef struct {
    ShowAgg **items;
    size_t count;
    size_t cap;
} ShowAggVec;

typedef struct {
    ArtistAgg **items;
    size_t count;
    size_t cap;
} ArtistAggVec;

typedef struct {
    RatingRecord **items;
    size_t count;
    size_t cap;
} RatingPtrVec;

typedef struct {
    DayStat **items;
    size_t count;
    size_t cap;
} DayStatPtrVec;

static void add_activity(Time when, StringMap *months, StringMap *years, int weekdays[7], int hours[24])
{
    time_t sec = (time_t)when.sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    char *mk = xfmt("%04d-%02d", tm.tm_year + 1900, tm.tm_mon + 1);
    long long v = 0;
    map_get_int(months, mk, &v);
    map_set_int(months, mk, v + 1);
    free(mk);
    char *yk = xfmt("%04d", tm.tm_year + 1900);
    v = 0;
    map_get_int(years, yk, &v);
    map_set_int(years, yk, v + 1);
    free(yk);
    weekdays[tm.tm_wday]++;
    hours[tm.tm_hour]++;
}

static int cmp_int_asc(const void *a, const void *b)
{
    int ia = *(const int *)a;
    int ib = *(const int *)b;
    return (ia > ib) - (ia < ib);
}

static int cmp_genre_count(const void *a, const void *b)
{
    const GenreCount *ga = a;
    const GenreCount *gb = b;
    if (ga->count != gb->count) return gb->count - ga->count;
    return strcmp(ga->name, gb->name);
}

static void add_artist(StringMap *artists, PersonMeta *person, const char *work_key, bool is_movie, int watches)
{
    char *tid = trim_dup(person->id);
    char *tname = trim_dup(person->name);
    if (tid[0] == '\0' || tname[0] == '\0') { free(tid); free(tname); return; }
    free(tid); free(tname);
    ArtistAgg *agg = map_get(artists, person->id);
    if (agg == NULL) {
        agg = xcalloc(1, sizeof(ArtistAgg));
        agg->id = xstrdup(person->id);
        agg->name = xstrdup(person->name);
        agg->profile_path = xstrdup(person->profile_path);
        map_set(artists, person->id, agg);
    }
    if (agg->profile_path[0] == '\0' && person->profile_path[0] != '\0') {
        free(agg->profile_path);
        agg->profile_path = xstrdup(person->profile_path);
    }
    map_set(&agg->works, work_key, (void *)1);
    if (is_movie) agg->movies++;
    else agg->shows++;
    agg->watches += watches;
}

static char *format_local_daystat_date(Time t)
{
    time_t sec = (time_t)t.sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    return xfmt("%s, %s %d, %d", short_days_s[tm.tm_wday], short_months_s[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900);
}

PageData *build_page(DataCache *cache, PageOptions *opts)
{
    PageData *page = xcalloc(1, sizeof(PageData));
    char *prefix = trim_dup(cache->meta.art_prefix);
    char *prefix_use;
    if (prefix[0] == '\0') {
        free(prefix);
        prefix_use = xstrdup("artwork/");
    } else if (!ends_with(prefix, "/")) {
        prefix_use = xfmt("%s/", prefix);
        free(prefix);
    } else {
        prefix_use = prefix;
    }

    page->app_name = xstrdup("moviesStats");
    page->app_version = xstrdup("0.1.0");
    page->handle = xstrdup(cache->meta.handle);
    page->did = xstrdup(cache->meta.did);
    page->pds = trim_right_slashes(cache->meta.pds);
    page->display_name = xstrdup(cache->profile.display_name);
    char *avatar = art_url(prefix_use, cache->profile.avatar_file);
    page->avatar_url = avatar;
    Time now = opts->now;
    if (!now.valid) {
        now = (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
    }
    page->now = now;
    page->generated_at = opts->now.valid ? opts->now : now;
    page->tz_label = xstrdup(opts->tz_label ? opts->tz_label : "");
    page->theme.name = xstrdup("Gruvbox yellow");
    page->theme.accent = xstrdup("#fabd2f");
    page->theme.accent2 = xstrdup("#83a598");
    page->theme.soft = xstrdup("#fabd2f24");
    page->theme.line = xstrdup("#fabd2f66");
    page->synced_at = cache->meta.synced_at;
    page->collections = cache->meta.collections;
    page->skipped = cache->meta.skipped;
    page->estimated = cache->meta.estimated;
    page->art_enabled = opts->art_enabled;

    {
        size_t n = 0;
        char **keys = map_sorted_keys(&page->collections, &n);
        for (size_t i = 0; i < n; ++i) {
            long long count = 0;
            map_get_int(&page->collections, keys[i], &count);
            page->record_count += (int)count;
        }
        free(keys);
        page->collection_keys = map_sorted_keys(&page->collections, &page->collection_key_count);
    }

    if (page->display_name[0] == '\0') {
        free(page->display_name);
        page->display_name = xstrdup(page->handle);
    }
    if (page->display_name[0] == '\0') {
        free(page->display_name);
        page->display_name = xstrdup("Opnshelf");
    }
    page->initial = initial_of(page->display_name);
    char *trimmed_title = trim_dup(opts->title ? opts->title : "");
    if (trimmed_title[0] != '\0') {
        page->title = xstrdup(opts->title);
    } else {
        page->title = xfmt("%s · moviesStats", page->display_name);
    }
    free(trimmed_title);

    page->movie_records = (int)cache->movies.count;
    page->episode_records = (int)cache->episodes.count;
    page->rating_count = (int)cache->ratings.count;
    page->list_count = (int)cache->lists.count;
    page->follow_count = (int)cache->follows.count;

    for (size_t i = 0; i < cache->follows.count; ++i) {
        FollowRecord *f = &cache->follows.items[i];
        FollowView fv = {
            .did = xstrdup(f->subject_did),
            .handle = xstrdup(f->handle),
            .created = f->created,
        };
        VEC_APPEND(page->follows, fv);
    }

    StringMap rating_by_key = {0};
    for (size_t i = 0; i < cache->ratings.count; ++i) {
        RatingRecord *r = &cache->ratings.items[i];
        char *key = rating_lookup_key(r->kind, r->media_id, r->season, r->episode);
        RatingRecord *old = map_get(&rating_by_key, key);
        if (old == NULL || time_less(old->created, r->created)) {
            map_set(&rating_by_key, key, r);
        }
        free(key);
    }

    for (size_t li = 0; li < cache->lists.count; ++li) {
        ListRecord *list = &cache->lists.items[li];
        char *rkey = list->rkey[0] ? xstrdup(list->rkey) : uri_rkey(list->uri);
        ListItemRecord **items = NULL;
        size_t item_n = 0, item_cap = 0;
        for (size_t i = 0; i < cache->list_items.count; ++i) {
            ListItemRecord *it = &cache->list_items.items[i];
            if (strcmp(it->list_rkey, rkey) != 0) continue;
            if (item_n == item_cap) {
                item_cap = item_cap ? item_cap * 2 : 8;
                items = realloc(items, item_cap * sizeof(*items));
                if (items == NULL) oom();
            }
            items[item_n++] = it;
        }
        for (size_t i = 1; i < item_n; ++i) {
            ListItemRecord *key = items[i];
            size_t j = i;
            while (j > 0 && time_after(key->created, items[j - 1]->created)) {
                items[j] = items[j - 1];
                j--;
            }
            items[j] = key;
        }
        ListView view = {0};
        view.name = xstrdup(list->name);
        view.slug = xstrdup(list->slug);
        view.description = personalise_list_description(list->description);
        view.is_default = list->is_default;
        view.created = list->created;
        const size_t list_item_limit = 24;
        for (size_t i = 0; i < item_n; ++i) {
            if (i >= list_item_limit) {
                view.more = (int)(item_n - list_item_limit);
                break;
            }
            ListItemView iv = list_item_view_for(cache, prefix_use, items[i]);
            VEC_APPEND(view.items, iv);
        }
        VEC_APPEND(page->lists, view);
        free(items);
        free(rkey);
    }

    StringMap movie_counts = {0};
    StringMap movie_last = {0};
    StringMap movie_seen = {0};
    for (size_t i = 0; i < cache->movies.count; ++i) {
        MovieWatch *w = &cache->movies.items[i];
        long long count = 0;
        map_get_int(&movie_counts, w->movie_id, &count);
        map_set_int(&movie_counts, w->movie_id, count + 1);
        Time *last = map_get(&movie_last, w->movie_id);
        if (last == NULL) {
            last = xcalloc(1, sizeof(Time));
            *last = w->watched;
            map_set(&movie_last, w->movie_id, last);
        } else if (time_after(w->watched, *last)) {
            *last = w->watched;
        }
        map_set(&movie_seen, w->movie_id, (void *)1);
    }

    StringMap shows = {0};
    StringMap episode_seen = {0};
    StringMap season_seen = {0};
    int rewatch_episodes = 0;
    StringMap days = {0};
    StringMap daily = {0};
    Time first_watch = {0}, last_watch = {0};

    for (size_t i = 0; i < cache->movies.count; ++i) {
        MovieWatch *w = &cache->movies.items[i];
        char *dk = local_date_key(w->watched);
        map_set(&days, dk, (void *)1);
        free(dk);
        if (!first_watch.valid || time_less(w->watched, first_watch)) first_watch = w->watched;
        if (time_after(w->watched, last_watch)) last_watch = w->watched;
        double minutes = 0;
        MovieMeta *meta = map_get(&cache->movie_meta, w->movie_id);
        if (meta) minutes = meta->runtime;
        page->movie_minutes += minutes;
        char *dk2 = local_date_key(w->watched);
        DayStat *day = map_get(&daily, dk2);
        if (day == NULL) {
            day = xcalloc(1, sizeof(DayStat));
            day->date = local_day_start(w->watched);
            map_set(&daily, dk2, day);
        }
        free(dk2);
        day->movies++;
        day->minutes += minutes;
    }

    for (size_t i = 0; i < cache->episodes.count; ++i) {
        EpisodeWatch *e = &cache->episodes.items[i];
        char *dk = local_date_key(e->watched);
        map_set(&days, dk, (void *)1);
        free(dk);
        if (!first_watch.valid || time_less(e->watched, first_watch)) first_watch = e->watched;
        if (time_after(e->watched, last_watch)) last_watch = e->watched;
        char *ek = episode_key_str(e->show_id, e->season, e->episode);
        if (map_has(&episode_seen, ek)) rewatch_episodes++;
        map_set(&episode_seen, ek, (void *)1);
        char *sk = season_key_str(e->show_id, e->season);
        map_set(&season_seen, sk, (void *)1);
        free(sk);

        ShowAgg *agg = map_get(&shows, e->show_id);
        if (agg == NULL) {
            agg = xcalloc(1, sizeof(ShowAgg));
            agg->id = xstrdup(e->show_id);
            map_set(&shows, e->show_id, agg);
        }
        agg->episodes++;
        char *ss = xfmt("%d", e->season);
        map_set(&agg->seasons, ss, (void *)1);
        free(ss);
        if (time_after(e->watched, agg->last)) agg->last = e->watched;
        double minutes = 0;
        EpisodeMeta *em = map_get(&cache->episode_meta, ek);
        free(ek);
        if (em) minutes = em->runtime;
        if (minutes <= 0) {
            ShowMeta *sm = map_get(&cache->show_meta, e->show_id);
            if (sm) minutes = sm->episode_runtime;
        }
        agg->minutes += minutes;
        page->episode_minutes += minutes;
        char *dk2 = local_date_key(e->watched);
        DayStat *day = map_get(&daily, dk2);
        if (day == NULL) {
            day = xcalloc(1, sizeof(DayStat));
            day->date = local_day_start(e->watched);
            map_set(&daily, dk2, day);
        }
        free(dk2);
        day->episodes++;
        day->minutes += minutes;
    }

    page->unique_movies = (int)map_count(&movie_seen);
    page->unique_shows = (int)map_count(&shows);
    page->unique_seasons = (int)map_count(&season_seen);
    page->re_watches = (page->movie_records - page->unique_movies) + rewatch_episodes;
    page->total_minutes = page->movie_minutes + page->episode_minutes;
    page->days_watched = (int)map_count(&days);
    page->first_watch = first_watch;
    page->last_watch = last_watch;
    page->empty = page->movie_records == 0 && page->episode_records == 0 && page->rating_count == 0;

    if (page->rating_count > 0) {
        long long total = 0;
        for (size_t i = 0; i < cache->ratings.count; ++i) total += cache->ratings.items[i].rating;
        page->avg_rating = (double)total / (double)page->rating_count;
    }

    // Activity charts
    StringMap month_counts = {0};
    StringMap year_counts = {0};
    int weekday_counts[7] = {0};
    int hour_counts[24] = {0};
    for (size_t i = 0; i < cache->movies.count; ++i) add_activity(cache->movies.items[i].watched, &month_counts, &year_counts, weekday_counts, hour_counts);
    for (size_t i = 0; i < cache->episodes.count; ++i) add_activity(cache->episodes.items[i].watched, &month_counts, &year_counts, weekday_counts, hour_counts);

    time_t now_sec = (time_t)now.sec;
    struct tm now_tm;
    localtime_r(&now_sec, &now_tm);
    int now_year = now_tm.tm_year + 1900;
    int now_month = now_tm.tm_mon + 1;
    int now_day = now_tm.tm_mday;

    int total_months = now_year * 12 + (now_month - 1) - 23;
    int start_year = total_months / 12;
    int start_month = total_months % 12;
    if (start_month < 0) { start_month += 12; start_year--; }
    int month_max = 0;
    for (int i = 0; i < 24; ++i) {
        int y = start_year + (start_month + i) / 12;
        int m = (start_month + i) % 12 + 1;
        char *key = xfmt("%04d-%02d", y, m);
        long long count = 0;
        map_get_int(&month_counts, key, &count);
        if ((int)count > month_max) month_max = (int)count;
        free(key);
    }
    for (int i = 0; i < 24; ++i) {
        int y = start_year + (start_month + i) / 12;
        int m = (start_month + i) % 12 + 1;
        char *key = xfmt("%04d-%02d", y, m);
        long long count = 0;
        map_get_int(&month_counts, key, &count);
        free(key);
        ChartBar bar = {
            .label = xstrdup(short_months_s[m - 1]),
            .value = (int)count,
            .height = bar_height((int)count, month_max),
            .show_label = (i % 3 == 0) || (i == 23),
            .title = xfmt("%s %d · %d watches", long_months_s[m - 1], y, (int)count),
        };
        VEC_APPEND(page->months, bar);
    }

    if (year_counts.count > 0) {
        size_t n = 0;
        char **keys = map_sorted_keys(&year_counts, &n);
        int first_year = 0, last_year = 0, year_max = 0;
        for (size_t i = 0; i < n; ++i) {
            int y = atoi(keys[i]);
            long long count = 0;
            map_get_int(&year_counts, keys[i], &count);
            if (first_year == 0 || y < first_year) first_year = y;
            if (y > last_year) last_year = y;
            if ((int)count > year_max) year_max = (int)count;
        }
        for (int y = first_year; y <= last_year; ++y) {
            char *key = xfmt("%d", y);
            long long count = 0;
            map_get_int(&year_counts, key, &count);
            ChartBar bar = {
                .label = xstrdup(key),
                .value = (int)count,
                .height = bar_height((int)count, year_max),
                .show_label = true,
                .title = xfmt("%s · %d watches", key, (int)count),
            };
            free(key);
            VEC_APPEND(page->years, bar);
        }
        free(keys);
    }

    int weekday_max = 0;
    for (int i = 0; i < 7; ++i) if (weekday_counts[i] > weekday_max) weekday_max = weekday_counts[i];
    const int weekday_order[7] = {1, 2, 3, 4, 5, 6, 0};
    for (int i = 0; i < 7; ++i) {
        int day = weekday_order[i];
        int count = weekday_counts[day];
        ChartBar bar = {
            .label = xstrdup(short_days_s[day]),
            .value = count,
            .height = bar_height(count, weekday_max),
            .show_label = true,
            .title = xfmt("%s · %d watches", long_days_s[day], count),
        };
        VEC_APPEND(page->weekdays, bar);
    }

    int hour_max = 0;
    for (int i = 0; i < 24; ++i) if (hour_counts[i] > hour_max) hour_max = hour_counts[i];
    for (int hour = 0; hour < 24; ++hour) {
        int count = hour_counts[hour];
        ChartBar bar = {
            .label = xfmt("%02d", hour),
            .value = count,
            .height = bar_height(count, hour_max),
            .show_label = hour % 3 == 0,
            .title = xfmt("%02d:00 · %d watches", hour, count),
        };
        VEC_APPEND(page->hours, bar);
    }

    if (first_watch.valid && last_watch.valid) {
        DayStatPtrVec active = {0};
        size_t dn = 0;
        for (size_t i = 0; i < daily.cap; ++i) {
            if (daily.entries[i].key != NULL) {
                (void)dn;
                DayStat *stat = daily.entries[i].val;
                if (active.count == active.cap) {
                    active.cap = active.cap ? active.cap * 2 : 8;
                    active.items = realloc(active.items, active.cap * sizeof(*active.items));
                    if (active.items == NULL) oom();
                }
                active.items[active.count++] = stat;
            }
        }
        for (size_t i = 1; i < active.count; ++i) {
            DayStat *key = active.items[i];
            size_t j = i;
            while (j > 0 && time_less(key->date, active.items[j - 1]->date)) {
                active.items[j] = active.items[j - 1];
                j--;
            }
            active.items[j] = key;
        }
        int *percentiles = malloc((active.count ? active.count : 1) * sizeof(int));
        if (percentiles == NULL) oom();
        for (size_t i = 0; i < active.count; ++i) {
            active.items[i]->total = active.items[i]->movies + active.items[i]->episodes;
            percentiles[i] = active.items[i]->total;
        }
        qsort(percentiles, active.count, sizeof(int), cmp_int_asc);
        int p50 = percentile(percentiles, active.count, 0.50);
        int p75 = percentile(percentiles, active.count, 0.75);
        int p90 = percentile(percentiles, active.count, 0.90);
        free(percentiles);
        for (size_t i = 0; i < active.count; ++i) {
            DayStat *stat = active.items[i];
            stat->level = daily_level(stat->total, p50, p75, p90);
            const char *noun = stat->total == 1 ? "watch" : "watches";
            char *d = format_duration(stat->minutes);
            char *day = format_local_daystat_date(stat->date);
            stat->title = xfmt("%s · %d %s · %s", day, stat->total, noun, d);
            free(d); free(day);
            DayStat copy = *stat;
            VEC_APPEND(page->days, copy);
        }

        YearAgg *year_aggs = NULL;
        size_t year_agg_n = 0, year_agg_cap = 0;
        for (size_t i = 0; i < daily.cap; ++i) {
            if (daily.entries[i].key == NULL) continue;
            DayStat *stat = daily.entries[i].val;
            time_t s = (time_t)stat->date.sec;
            struct tm tm;
            localtime_r(&s, &tm);
            int y = tm.tm_year + 1900;
            YearAgg *agg = NULL;
            for (size_t j = 0; j < year_agg_n; ++j) if (year_aggs[j].year == y) { agg = &year_aggs[j]; break; }
            if (agg == NULL) {
                if (year_agg_n == year_agg_cap) {
                    year_agg_cap = year_agg_cap ? year_agg_cap * 2 : 8;
                    year_aggs = realloc(year_aggs, year_agg_cap * sizeof(*year_aggs));
                    if (year_aggs == NULL) oom();
                }
                agg = &year_aggs[year_agg_n++];
                memset(agg, 0, sizeof(*agg));
                agg->year = y;
            }
            agg->watches += stat->total;
            agg->active++;
        }

        time_t fsec = (time_t)first_watch.sec;
        struct tm ftm;
        localtime_r(&fsec, &ftm);
        int first_year = ftm.tm_year + 1900;
        time_t lsec = (time_t)last_watch.sec;
        struct tm ltm;
        localtime_r(&lsec, &ltm);
        int last_year = ltm.tm_year + 1900;
        int default_year = now_year;
        bool has_default = false;
        for (size_t j = 0; j < year_agg_n; ++j) if (year_aggs[j].year == default_year) has_default = true;
        if (!has_default) default_year = last_year;
        int64_t today_daynum = civil_daynumber(now_year, now_month, now_day);

        for (int year = last_year; year >= first_year; --year) {
            YearAgg *agg = NULL;
            for (size_t j = 0; j < year_agg_n; ++j) if (year_aggs[j].year == year) { agg = &year_aggs[j]; break; }
            if (agg == NULL) continue;
            HeatCellVec cells = {0};
            int64_t start_dn = civil_daynumber(year, 1, 1);
            int64_t end_dn = civil_daynumber(year, 12, 31);
            time_t start_sec = (time_t)(start_dn * 86400);
            struct tm start_tm;
            gmtime_r(&start_sec, &start_tm);
            int empty_prefix = (start_tm.tm_wday + 6) % 7;
            for (int i = 0; i < empty_prefix; ++i) {
                HeatCell cell = { .empty = true };
                VEC_APPEND(cells, cell);
            }
            for (int64_t dn = start_dn; dn <= end_dn; ++dn) {
                if (year == now_year && dn > today_daynum) {
                    HeatCell cell = { .empty = true };
                    VEC_APPEND(cells, cell);
                    continue;
                }
                char *key = civil_date_key(dn);
                DayStat *stat = map_get(&daily, key);
                free(key);
                if (stat != NULL) {
                    HeatCell cell = { .empty = false, .level = stat->level, .title = xstrdup(stat->title) };
                    VEC_APPEND(cells, cell);
                } else {
                    char *d = format_civil_date(dn, true);
                    HeatCell cell = { .empty = false, .level = 0, .title = xfmt("%s · no watches", d) };
                    free(d);
                    VEC_APPEND(cells, cell);
                }
            }
            while (cells.count % 7 != 0) {
                HeatCell cell = { .empty = true };
                VEC_APPEND(cells, cell);
            }
            HeatYear hy = {
                .year = year,
                .cells = cells,
                .weeks = (int)(cells.count / 7),
                .watches = agg->watches,
                .active = agg->active,
                .is_default = year == default_year,
            };
            VEC_APPEND(page->heat_years, hy);
        }
        free(year_aggs);
        free(active.items);
    }

    // Ratings distribution
    int rating_counts[11] = {0};
    for (size_t i = 0; i < cache->ratings.count; ++i) {
        int r = cache->ratings.items[i].rating;
        if (r >= 1 && r <= 10) rating_counts[r]++;
    }
    int rating_max = 0;
    for (int r = 1; r <= 10; ++r) if (rating_counts[r] > rating_max) rating_max = rating_counts[r];
    for (int r = 1; r <= 10; ++r) {
        RatingBar bar = { .rating = r, .count = rating_counts[r], .width = bar_height(rating_counts[r], rating_max) };
        VEC_APPEND(page->ratings, bar);
    }

    // Genre breakdown
    StringMap genre_counts = {0};
    for (size_t i = 0; i < cache->movies.count; ++i) {
        MovieMeta *m = map_get(&cache->movie_meta, cache->movies.items[i].movie_id);
        if (m == NULL) continue;
        for (size_t j = 0; j < m->genres.count; ++j) {
            long long v = 0;
            map_get_int(&genre_counts, m->genres.items[j], &v);
            map_set_int(&genre_counts, m->genres.items[j], v + 1);
        }
    }
    for (size_t i = 0; i < cache->episodes.count; ++i) {
        ShowMeta *m = map_get(&cache->show_meta, cache->episodes.items[i].show_id);
        if (m == NULL) continue;
        for (size_t j = 0; j < m->genres.count; ++j) {
            long long v = 0;
            map_get_int(&genre_counts, m->genres.items[j], &v);
            map_set_int(&genre_counts, m->genres.items[j], v + 1);
        }
    }
    GenreCount *genre_list = malloc((genre_counts.count ? genre_counts.count : 1) * sizeof(GenreCount));
    if (genre_list == NULL) oom();
    size_t genre_n = 0;
    for (size_t i = 0; i < genre_counts.cap; ++i) {
        if (genre_counts.entries[i].key == NULL) continue;
        long long v = 0;
        map_get_int(&genre_counts, genre_counts.entries[i].key, &v);
        genre_list[genre_n].name = genre_counts.entries[i].key;
        genre_list[genre_n].count = (int)v;
        genre_n++;
    }
    qsort(genre_list, genre_n, sizeof(GenreCount), cmp_genre_count);
    int genre_max = genre_n > 0 ? genre_list[0].count : 0;
    for (size_t i = 0; i < genre_n && i < 12; ++i) {
        GenreBar bar = {
            .name = xstrdup(genre_list[i].name),
            .count = genre_list[i].count,
            .width = bar_height(genre_list[i].count, genre_max),
        };
        VEC_APPEND(page->genres, bar);
    }
    for (size_t i = 0; i < genre_n && i < 12; ++i) {
        char *label;
        if (strlen(genre_list[i].name) > 7) {
            char *cut = xstrndup(genre_list[i].name, 6);
            char *trimmed = trim_dup(cut);
            label = xfmt("%s…", trimmed);
            free(cut); free(trimmed);
        } else {
            label = xstrdup(genre_list[i].name);
        }
        ChartBar bar = {
            .label = label,
            .value = genre_list[i].count,
            .height = bar_height(genre_list[i].count, genre_max),
            .show_label = true,
            .title = xfmt("%s · %d watches", genre_list[i].name, genre_list[i].count),
        };
        VEC_APPEND(page->genre_chart, bar);
    }
    free(genre_list);

    // Top shows
    ShowAggVec show_list = {0};
    for (size_t i = 0; i < shows.cap; ++i) {
        if (shows.entries[i].key == NULL) continue;
        ShowAgg *agg = shows.entries[i].val;
        if (show_list.count == show_list.cap) {
            show_list.cap = show_list.cap ? show_list.cap * 2 : 8;
            show_list.items = realloc(show_list.items, show_list.cap * sizeof(*show_list.items));
            if (show_list.items == NULL) oom();
        }
        show_list.items[show_list.count++] = agg;
    }
    for (size_t i = 1; i < show_list.count; ++i) {
        ShowAgg *key = show_list.items[i];
        size_t j = i;
        while (j > 0) {
            ShowAgg *prev = show_list.items[j - 1];
            bool better = false;
            if (key->episodes != prev->episodes) better = key->episodes > prev->episodes;
            else better = time_after(key->last, prev->last);
            if (!better) break;
            show_list.items[j] = prev;
            j--;
        }
        show_list.items[j] = key;
    }
    for (size_t i = 0; i < show_list.count && (int)i < opts->top; ++i) {
        ShowAgg *agg = show_list.items[i];
        ShowCard card = {0};
        card.show_id = xstrdup(agg->id);
        card.name = xfmt("Show %s", agg->id);
        card.url = tmdb_show_url(agg->id);
        card.episodes = agg->episodes;
        card.seasons = (int)map_count(&agg->seasons);
        card.hours = format_duration(agg->minutes);
        card.last = agg->last;
        ShowMeta *meta = map_get(&cache->show_meta, agg->id);
        if (meta != NULL) {
            char *tn = trim_dup(meta->name);
            if (tn[0] != '\0') { free(card.name); card.name = xstrdup(meta->name); }
            free(tn);
            card.poster = art_url(prefix_use, meta->poster_file);
            card.poster_file = xstrdup(meta->poster_file);
            card.genres = join_genres(&meta->genres);
            card.vote = meta->vote_average;
        } else {
            card.poster = xstrdup("");
            card.poster_file = xstrdup("");
            card.genres = xstrdup("");
        }
        card.initial = initial_of(card.name);
        VEC_APPEND(page->top_shows, card);
    }
    free(show_list.items);

    // Top movies
    {
        size_t mn = 0;
        char **movie_ids = map_sorted_keys(&movie_counts, &mn);
        for (size_t i = 1; i < mn; ++i) {
            char *key = movie_ids[i];
            long long kc = 0;
            map_get_int(&movie_counts, key, &kc);
            RatingRecord *kr = rating_for(&rating_by_key, "movie", key, 0, 0);
            Time *klt = map_get(&movie_last, key);
            size_t j = i;
            while (j > 0) {
                char *prev = movie_ids[j - 1];
                long long pc = 0;
                map_get_int(&movie_counts, prev, &pc);
                RatingRecord *pr = rating_for(&rating_by_key, "movie", prev, 0, 0);
                Time *plt = map_get(&movie_last, prev);
                bool better = false;
                if (kc != pc) better = kc > pc;
                else {
                    int kri = kr ? kr->rating : 0;
                    int pri = pr ? pr->rating : 0;
                    if (kri != pri) better = kri > pri;
                    else {
                        Time kt = klt ? *klt : (Time){0};
                        Time pt = plt ? *plt : (Time){0};
                        better = time_after(kt, pt);
                    }
                }
                if (!better) break;
                movie_ids[j] = prev;
                j--;
            }
            movie_ids[j] = key;
        }
        for (size_t i = 0; i < mn && (int)i < opts->top; ++i) {
            const char *id = movie_ids[i];
            long long count = 0;
            map_get_int(&movie_counts, id, &count);
            Time *lt = map_get(&movie_last, id);
            MovieCard card = {0};
            card.movie_id = xstrdup(id);
            card.title = xfmt("Movie %s", id);
            card.url = tmdb_movie_url(id);
            card.watches = (int)count;
            card.last = lt ? *lt : (Time){0};
            MovieMeta *meta = map_get(&cache->movie_meta, id);
            if (meta != NULL) {
                char *tn = trim_dup(meta->title);
                if (tn[0] != '\0') { free(card.title); card.title = xstrdup(meta->title); }
                free(tn);
                card.poster = art_url(prefix_use, meta->poster_file);
                card.poster_file = xstrdup(meta->poster_file);
                card.year = year_of(meta->release_date);
                card.runtime = format_duration(meta->runtime);
                card.genres = join_genres(&meta->genres);
            } else {
                card.poster = xstrdup("");
                card.poster_file = xstrdup("");
                card.year = xstrdup("");
                card.runtime = xstrdup("");
                card.genres = xstrdup("");
            }
            RatingRecord *rr = rating_for(&rating_by_key, "movie", id, 0, 0);
            if (rr) card.rating = rr->rating;
            card.initial = initial_of(card.title);
            VEC_APPEND(page->top_movies, card);
        }
        free(movie_ids);
    }

    // Most watched artists
    StringMap artists = {0};
    {
        size_t mn = 0;
        char **movie_ids = map_sorted_keys(&movie_counts, &mn);
        for (size_t i = 0; i < mn; ++i) {
            long long count = 0;
            map_get_int(&movie_counts, movie_ids[i], &count);
            MovieMeta *meta = map_get(&cache->movie_meta, movie_ids[i]);
            if (meta == NULL) continue;
            char *work = xfmt("movie:%s", movie_ids[i]);
            for (size_t j = 0; j < meta->people.count; ++j) {
                add_artist(&artists, &meta->people.items[j], work, true, (int)count);
            }
            free(work);
        }
        free(movie_ids);
        size_t sn = 0;
        char **show_ids = map_sorted_keys(&shows, &sn);
        for (size_t i = 0; i < sn; ++i) {
            ShowAgg *agg = map_get(&shows, show_ids[i]);
            ShowMeta *meta = map_get(&cache->show_meta, show_ids[i]);
            if (meta == NULL) continue;
            char *work = xfmt("show:%s", show_ids[i]);
            for (size_t j = 0; j < meta->people.count; ++j) {
                add_artist(&artists, &meta->people.items[j], work, false, agg->episodes);
            }
            free(work);
        }
        free(show_ids);
        ArtistAggVec artist_list = {0};
        for (size_t i = 0; i < artists.cap; ++i) {
            if (artists.entries[i].key == NULL) continue;
            ArtistAgg *agg = artists.entries[i].val;
            if (artist_list.count == artist_list.cap) {
                artist_list.cap = artist_list.cap ? artist_list.cap * 2 : 8;
                artist_list.items = realloc(artist_list.items, artist_list.cap * sizeof(*artist_list.items));
                if (artist_list.items == NULL) oom();
            }
            artist_list.items[artist_list.count++] = agg;
        }
        for (size_t i = 1; i < artist_list.count; ++i) {
            ArtistAgg *key = artist_list.items[i];
            size_t j = i;
            while (j > 0) {
                ArtistAgg *prev = artist_list.items[j - 1];
                size_t kw = map_count(&key->works), pw = map_count(&prev->works);
                bool better = false;
                if (kw != pw) better = kw > pw;
                else if (key->watches != prev->watches) better = key->watches > prev->watches;
                else {
                    char *kl = lower_str(key->name);
                    char *pl = lower_str(prev->name);
                    better = strcmp(kl, pl) < 0;
                    free(kl); free(pl);
                }
                if (!better) break;
                artist_list.items[j] = prev;
                j--;
            }
            artist_list.items[j] = key;
        }
        int artist_limit = opts->artist_top <= 0 ? 10 : opts->artist_top;
        for (size_t i = 0; i < artist_list.count && (int)i < artist_limit; ++i) {
            ArtistAgg *agg = artist_list.items[i];
            ArtistCard card = {0};
            card.id = xstrdup(agg->id);
            card.name = xstrdup(agg->name);
            card.profile_path = xstrdup(agg->profile_path);
            card.photo = xstrdup("");
            card.rank = (int)i + 1;
            card.works = (int)map_count(&agg->works);
            card.movies = agg->movies;
            card.shows = agg->shows;
            card.watches = agg->watches;
            char *esc = url_path_escape(card.id);
            card.url = xfmt("https://www.themoviedb.org/person/%s", esc);
            free(esc);
            card.initial = initial_of(card.name);
            VEC_APPEND(page->top_artists, card);
        }
        free(artist_list.items);
    }

    // Highest rated
    {
        RatingPtrVec deduped = {0};
        for (size_t i = 0; i < rating_by_key.cap; ++i) {
            if (rating_by_key.entries[i].key == NULL) continue;
            RatingRecord *r = rating_by_key.entries[i].val;
            if (deduped.count == deduped.cap) {
                deduped.cap = deduped.cap ? deduped.cap * 2 : 8;
                deduped.items = realloc(deduped.items, deduped.cap * sizeof(*deduped.items));
                if (deduped.items == NULL) oom();
            }
            deduped.items[deduped.count++] = r;
        }
        for (size_t i = 1; i < deduped.count; ++i) {
            RatingRecord *key = deduped.items[i];
            size_t j = i;
            while (j > 0) {
                RatingRecord *prev = deduped.items[j - 1];
                bool better;
                if (key->rating != prev->rating) better = key->rating > prev->rating;
                else better = time_after(key->created, prev->created);
                if (!better) break;
                deduped.items[j] = prev;
                j--;
            }
            deduped.items[j] = key;
        }
        for (size_t i = 0; i < deduped.count && (int)i < opts->top; ++i) {
            RatedCard card = rated_card_for(cache, prefix_use, deduped.items[i]);
            VEC_APPEND(page->top_rated, card);
        }
        free(deduped.items);
    }

    // Recent and full log
    {
        WatchItemVec all = {0};
        for (size_t i = 0; i < cache->movies.count; ++i) {
            MovieWatch *w = &cache->movies.items[i];
            MovieMeta *meta = map_get(&cache->movie_meta, w->movie_id);
            WatchItem item = {0};
            item.kind = xstrdup("movie");
            item.badge = xstrdup("MOVIE");
            item.title = xfmt("Movie %s", w->movie_id);
            item.url = tmdb_movie_url(w->movie_id);
            item.when = w->watched;
            item.subtitle = xstrdup("");
            item.poster = xstrdup("");
            if (meta != NULL) {
                char *tt = trim_dup(meta->title);
                if (tt[0] != '\0') { free(item.title); item.title = xstrdup(meta->title); }
                free(tt);
                free(item.poster); item.poster = art_url(prefix_use, meta->poster_file);
                char *yr = year_of(meta->release_date);
                char *dur = format_duration(meta->runtime);
                free(item.subtitle); item.subtitle = join_nonempty(yr, dur);
                free(yr); free(dur);
            }
            RatingRecord *rr = rating_for(&rating_by_key, "movie", w->movie_id, 0, 0);
            if (rr) item.rating = rr->rating;
            item.initial = initial_of(item.title);
            VEC_APPEND(all, item);
        }
        for (size_t i = 0; i < cache->episodes.count; ++i) {
            EpisodeWatch *e = &cache->episodes.items[i];
            ShowMeta *meta = map_get(&cache->show_meta, e->show_id);
            char *ek = episode_key_str(e->show_id, e->season, e->episode);
            EpisodeMeta *ep_meta = map_get(&cache->episode_meta, ek);
            WatchItem item = {0};
            item.kind = xstrdup("episode");
            item.badge = xfmt("S%02dE%02d", e->season, e->episode);
            item.title = xfmt("Show %s", e->show_id);
            item.url = tmdb_show_url(e->show_id);
            item.when = e->watched;
            item.subtitle = xstrdup("");
            item.poster = xstrdup("");
            if (meta != NULL) {
                char *tn = trim_dup(meta->name);
                if (tn[0] != '\0') { free(item.title); item.title = xstrdup(meta->name); }
                free(tn);
                free(item.poster); item.poster = art_url(prefix_use, meta->poster_file);
            }
            if (ep_meta != NULL) {
                char *tn = trim_dup(ep_meta->name);
                if (tn[0] != '\0') { free(item.subtitle); item.subtitle = xstrdup(ep_meta->name); }
                free(tn);
            }
            RatingRecord *rr = rating_for(&rating_by_key, "episode", e->show_id, e->season, e->episode);
            if (rr == NULL) rr = rating_for(&rating_by_key, "show", e->show_id, 0, 0);
            if (rr) item.rating = rr->rating;
            item.initial = initial_of(item.title);
            VEC_APPEND(all, item);
        }
        for (size_t i = 1; i < all.count; ++i) {
            WatchItem key = all.items[i];
            size_t j = i;
            while (j > 0 && time_after(key.when, all.items[j - 1].when)) {
                all.items[j] = all.items[j - 1];
                j--;
            }
            all.items[j] = key;
        }
        if (opts->recent > 0 && (int)all.count > opts->recent) {
            for (size_t i = 0; i < (size_t)opts->recent; ++i) VEC_APPEND(page->recent, all.items[i]);
        } else {
            page->recent = all;
        }
        if (opts->full_log) {
            for (size_t i = 0; i < all.count; ++i) VEC_APPEND(page->log, all.items[i]);
        }
    }

    free(prefix_use);
    return page;
}

static void set_theme(PageTheme *theme, const char *name, const char *accent, const char *accent2)
{
    free(theme->name); free(theme->accent); free(theme->accent2); free(theme->soft); free(theme->line);
    theme->name = xstrdup(name);
    theme->accent = xstrdup(accent);
    theme->accent2 = xstrdup(accent2);
    theme->soft = xfmt("%s24", accent);
    theme->line = xfmt("%s66", accent);
}

void apply_theme(PageData *page, const char *art_dir)
{
    const char *candidates[1024];
    size_t candidate_n = 0;
    for (size_t i = 0; i < page->top_shows.count && candidate_n < 1024; ++i) {
        if (page->top_shows.items[i].poster_file[0]) candidates[candidate_n++] = page->top_shows.items[i].poster_file;
    }
    for (size_t i = 0; i < page->top_movies.count && candidate_n < 1024; ++i) {
        if (page->top_movies.items[i].poster_file[0]) candidates[candidate_n++] = page->top_movies.items[i].poster_file;
    }
    struct { const char *name; int hue; const char *color; const char *partner; } accents[] = {
        {"Gruvbox red", 6, "#fb4934", "#fabd2f"},
        {"Gruvbox orange", 27, "#fe8019", "#fabd2f"},
        {"Gruvbox yellow", 44, "#fabd2f", "#83a598"},
        {"Gruvbox green", 61, "#b8bb26", "#83a598"},
        {"Gruvbox aqua", 89, "#8ec07c", "#fabd2f"},
        {"Gruvbox blue", 122, "#83a598", "#fabd2f"},
        {"Gruvbox purple", 345, "#d3869b", "#b8bb26"},
    };
    for (size_t i = 0; i < candidate_n; ++i) {
        char *path = path_join(art_dir, candidates[i]);
        int hue = 0;
        bool ok = dominant_hue(path, &hue);
        free(path);
        if (!ok) continue;
        size_t best = 0;
        int best_distance = 360;
        for (size_t j = 0; j < sizeof(accents) / sizeof(accents[0]); ++j) {
            int distance = hue - accents[j].hue;
            if (distance < 0) distance = -distance;
            if (distance > 180) distance = 360 - distance;
            if (distance < best_distance) {
                best = j;
                best_distance = distance;
            }
        }
        set_theme(&page->theme, accents[best].name, accents[best].color, accents[best].partner);
        return;
    }
}

/* ========================================================================== */
/* Year in review                                                             */
/* ========================================================================== */

static const char *moviesStats_review_safe(const char *s)
{
    return s ? s : "";
}

static Time moviesStats_review_now(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        return (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
    }
    return (Time){ .sec = (int64_t)ts.tv_sec, .nsec = (int32_t)ts.tv_nsec, .valid = true };
}

/* ========================================================================== */

typedef struct MoviesStatsMovieYr {
    char *id;
    int watches;
    double minutes;
    Time last;
} MoviesStatsMovieYr;

typedef struct MoviesStatsShowYr {
    char *id;
    int episodes;
    double minutes;
    StringMap seasons;
    Time last;
} MoviesStatsShowYr;

typedef struct MoviesStatsYearAgg {
    int movie_watches;
    int episode_watches;
    int rating_count;
    double minutes;
    StringMap movies;
    StringMap shows;
    StringMap days;
} MoviesStatsYearAgg;

static int moviesStats_local_year(Time when)
{
    time_t sec = (time_t)when.sec;
    struct tm tm;
    localtime_r(&sec, &tm);
    return tm.tm_year + 1900;
}

static void moviesStats_add_day(MoviesStatsYearAgg *agg, Time when)
{
    char *key = local_date_key(when);
    map_set(&agg->days, key, (void *)1);
    free(key);
}

static void moviesStats_add_movie_watch(MoviesStatsYearAgg *agg, DataCache *cache, MovieWatch *w)
{
    agg->movie_watches++;
    MovieMeta *meta = map_get(&cache->movie_meta, w->movie_id);
    double minutes = meta ? meta->runtime : 0;
    agg->minutes += minutes;
    moviesStats_add_day(agg, w->watched);
    MoviesStatsMovieYr *m = map_get(&agg->movies, w->movie_id);
    if (!m) {
        m = xcalloc(1, sizeof(*m));
        m->id = xstrdup(moviesStats_review_safe(w->movie_id));
        map_set(&agg->movies, w->movie_id, m);
    }
    m->watches++;
    m->minutes += minutes;
    if (!m->last.valid || time_after(w->watched, m->last)) m->last = w->watched;
}

static void moviesStats_add_episode_watch(MoviesStatsYearAgg *agg, DataCache *cache, EpisodeWatch *e)
{
    agg->episode_watches++;
    char *ek = episode_key_str(e->show_id, e->season, e->episode);
    EpisodeMeta *em = map_get(&cache->episode_meta, ek);
    free(ek);
    double minutes = em ? em->runtime : 0;
    if (minutes <= 0) {
        ShowMeta *sm = map_get(&cache->show_meta, e->show_id);
        if (sm) minutes = sm->episode_runtime;
    }
    agg->minutes += minutes;
    moviesStats_add_day(agg, e->watched);
    MoviesStatsShowYr *s = map_get(&agg->shows, e->show_id);
    if (!s) {
        s = xcalloc(1, sizeof(*s));
        s->id = xstrdup(moviesStats_review_safe(e->show_id));
        map_set(&agg->shows, e->show_id, s);
    }
    s->episodes++;
    s->minutes += minutes;
    char *season = xfmt("%d", e->season);
    map_set(&s->seasons, season, (void *)1);
    free(season);
    if (!s->last.valid || time_after(e->watched, s->last)) s->last = e->watched;
}

static int moviesStats_cmp_movie_yr(const void *a, const void *b)
{
    const MoviesStatsMovieYr *x = *(MoviesStatsMovieYr * const *)a;
    const MoviesStatsMovieYr *y = *(MoviesStatsMovieYr * const *)b;
    if (x->watches != y->watches) return y->watches - x->watches;
    if (x->minutes != y->minutes) return (y->minutes > x->minutes) - (y->minutes < x->minutes);
    if (time_after(x->last, y->last)) return -1;
    if (time_less(x->last, y->last)) return 1;
    return strcmp(moviesStats_review_safe(x->id), moviesStats_review_safe(y->id));
}

static int moviesStats_cmp_show_yr(const void *a, const void *b)
{
    const MoviesStatsShowYr *x = *(MoviesStatsShowYr * const *)a;
    const MoviesStatsShowYr *y = *(MoviesStatsShowYr * const *)b;
    if (x->episodes != y->episodes) return y->episodes - x->episodes;
    if (x->minutes != y->minutes) return (y->minutes > x->minutes) - (y->minutes < x->minutes);
    if (time_after(x->last, y->last)) return -1;
    if (time_less(x->last, y->last)) return 1;
    return strcmp(moviesStats_review_safe(x->id), moviesStats_review_safe(y->id));
}

static void moviesStats_add_review_metric(YearReviewMetricVec *out, const char *label,
                                  const char *current, const char *previous,
                                  double cur_value, double prev_value)
{
    YearReviewMetric m = {0};
    m.label = xstrdup(moviesStats_review_safe(label));
    m.current = xstrdup(moviesStats_review_safe(current));
    m.previous = xstrdup(moviesStats_review_safe(previous));
    if (prev_value <= 0) {
        m.change = xstrdup(cur_value > 0 ? "New this year" : "—");
        m.up = cur_value > 0;
    } else {
        double pct = ((double)cur_value - (double)prev_value) / (double)prev_value * 100.0;
        if (fabs(pct) < 0.05) m.change = xstrdup("No change");
        else m.change = xfmt("%+.1f%%", pct);
        m.up = pct > 0.05;
        m.down = pct < -0.05;
    }
    VEC_APPEND(*out, m);
}

static void moviesStats_add_review_first(YearReviewFirstVec *out, const char *label, const char *title,
                                 char *subtitle, Time when)
{
    YearReviewFirst f = {0};
    f.label = xstrdup(moviesStats_review_safe(label));
    f.title = xstrdup(moviesStats_review_safe(title));
    f.subtitle = subtitle ? subtitle : xstrdup("");
    f.when = format_datetime(when);
    VEC_APPEND(*out, f);
}

static char *moviesStats_movie_review_title(const DataCache *cache, const char *id)
{
    MovieMeta *m = map_get(&cache->movie_meta, id);
    if (m && m->title && *m->title) return xstrdup(m->title);
    return xfmt("Movie %s", moviesStats_review_safe(id));
}

static char *moviesStats_show_review_title(const DataCache *cache, const char *id)
{
    ShowMeta *m = map_get(&cache->show_meta, id);
    if (m && m->name && *m->name) return xstrdup(m->name);
    return xfmt("Show %s", moviesStats_review_safe(id));
}

MoviesStatsYearReview *moviesStats_build_year_review(DataCache *cache, int year, const char *tz_label, const char *art_prefix, Time generated_at)
{
    MoviesStatsYearReview *r = xcalloc(1, sizeof(*r));
    r->year = year;
    r->previous_year = year - 1;
    r->tz_label = xstrdup(moviesStats_review_safe(tz_label));
    r->generated_at = generated_at.valid ? generated_at : moviesStats_review_now();
    r->handle = xstrdup(moviesStats_review_safe(cache->meta.handle));
    if (cache->profile.display_name && *cache->profile.display_name) r->name = xstrdup(cache->profile.display_name);
    else if (*r->handle) r->name = xstrdup(r->handle);
    else r->name = xstrdup("Opnshelf");

    MoviesStatsYearAgg cur = {0}, prev = {0};
    for (size_t i = 0; i < cache->movies.count; ++i) {
        MovieWatch *w = &cache->movies.items[i];
        int y = moviesStats_local_year(w->watched);
        if (y == year) moviesStats_add_movie_watch(&cur, cache, w);
        else if (y == year - 1) moviesStats_add_movie_watch(&prev, cache, w);
    }
    for (size_t i = 0; i < cache->episodes.count; ++i) {
        EpisodeWatch *e = &cache->episodes.items[i];
        int y = moviesStats_local_year(e->watched);
        if (y == year) moviesStats_add_episode_watch(&cur, cache, e);
        else if (y == year - 1) moviesStats_add_episode_watch(&prev, cache, e);
    }
    RatingRecord *first_rating = NULL;
    for (size_t i = 0; i < cache->ratings.count; ++i) {
        RatingRecord *rating = &cache->ratings.items[i];
        int y = moviesStats_local_year(rating->created);
        if (y == year) {
            cur.rating_count++;
            if (!first_rating || time_less(rating->created, first_rating->created)) first_rating = rating;
        } else if (y == year - 1) {
            prev.rating_count++;
        }
    }

    r->movie_watches = cur.movie_watches;
    r->episode_watches = cur.episode_watches;
    r->unique_films = (int)map_count(&cur.movies);
    r->unique_shows = (int)map_count(&cur.shows);
    r->active_days = (int)map_count(&cur.days);
    r->rating_count = cur.rating_count;
    r->total_minutes = cur.minutes;
    r->empty = cur.movie_watches == 0 && cur.episode_watches == 0 && cur.rating_count == 0;
    r->has_previous = prev.movie_watches > 0 || prev.episode_watches > 0 || prev.rating_count > 0;
    if (r->empty) return r;

    {
        char *c = format_comma(cur.movie_watches), *p = format_comma(prev.movie_watches);
        moviesStats_add_review_metric(&r->metrics, "Films watched", c, p, cur.movie_watches, prev.movie_watches);
        free(c); free(p);
    }
    {
        char *c = format_comma(cur.episode_watches), *p = format_comma(prev.episode_watches);
        moviesStats_add_review_metric(&r->metrics, "Episodes watched", c, p, cur.episode_watches, prev.episode_watches);
        free(c); free(p);
    }
    {
        char *c = format_hours_func(cur.minutes), *p = format_hours_func(prev.minutes);
        moviesStats_add_review_metric(&r->metrics, "Watch time", c, p, cur.minutes, prev.minutes);
        free(c); free(p);
    }
    {
        int ca = (int)map_count(&cur.movies), pa = (int)map_count(&prev.movies);
        char *c = format_comma(ca), *p = format_comma(pa);
        moviesStats_add_review_metric(&r->metrics, "Unique films", c, p, ca, pa);
        free(c); free(p);
    }
    {
        int ca = (int)map_count(&cur.shows), pa = (int)map_count(&prev.shows);
        char *c = format_comma(ca), *p = format_comma(pa);
        moviesStats_add_review_metric(&r->metrics, "Unique shows", c, p, ca, pa);
        free(c); free(p);
    }
    {
        int ca = (int)map_count(&cur.days), pa = (int)map_count(&prev.days);
        char *c = format_comma(ca), *p = format_comma(pa);
        moviesStats_add_review_metric(&r->metrics, "Active days", c, p, ca, pa);
        free(c); free(p);
    }
    {
        char *c = format_comma(cur.rating_count), *p = format_comma(prev.rating_count);
        moviesStats_add_review_metric(&r->metrics, "Ratings", c, p, cur.rating_count, prev.rating_count);
        free(c); free(p);
    }

    const size_t limit = 5;
    size_t mn = map_count(&cur.movies);
    MoviesStatsMovieYr **movies = xcalloc(mn ? mn : 1, sizeof(*movies));
    size_t mi = 0;
    for (size_t i = 0; i < cur.movies.cap; ++i) {
        if (cur.movies.entries[i].key && cur.movies.entries[i].val) movies[mi++] = cur.movies.entries[i].val;
    }
    if (mi > 1) qsort(movies, mi, sizeof(*movies), moviesStats_cmp_movie_yr);
    for (size_t i = 0; i < mi && i < limit; ++i) {
        MoviesStatsMovieYr *m = movies[i];
        MovieMeta *meta = map_get(&cache->movie_meta, m->id);
        YearReviewItem item = {0};
        item.rank = (int)i + 1;
        item.title = moviesStats_movie_review_title(cache, m->id);
        if (meta) {
            char *yr = year_of(meta->release_date);
            char *dur = format_duration(meta->runtime);
            item.subtitle = join_nonempty(yr, dur);
            free(yr); free(dur);
            item.image = art_url(art_prefix, meta->poster_file);
        } else {
            item.subtitle = xstrdup("");
            item.image = xstrdup("");
        }
        char *dur = format_duration(m->minutes);
        char *dur_use = *dur ? dur : xstrdup("0m");
        item.detail = xfmt("%d watch%s · %s", m->watches, m->watches == 1 ? "" : "es", dur_use);
        if (dur_use != dur) free(dur_use);
        free(dur);
        item.url = tmdb_movie_url(m->id);
        VEC_APPEND(r->top_films, item);
    }
    free(movies);

    size_t sn = map_count(&cur.shows);
    MoviesStatsShowYr **shows = xcalloc(sn ? sn : 1, sizeof(*shows));
    size_t si = 0;
    for (size_t i = 0; i < cur.shows.cap; ++i) {
        if (cur.shows.entries[i].key && cur.shows.entries[i].val) shows[si++] = cur.shows.entries[i].val;
    }
    if (si > 1) qsort(shows, si, sizeof(*shows), moviesStats_cmp_show_yr);
    for (size_t i = 0; i < si && i < limit; ++i) {
        MoviesStatsShowYr *s = shows[i];
        ShowMeta *meta = map_get(&cache->show_meta, s->id);
        YearReviewItem item = {0};
        item.rank = (int)i + 1;
        item.title = moviesStats_show_review_title(cache, s->id);
        if (meta) {
            char *yr = year_of(meta->first_air_date);
            char *fg = first_genre(&meta->genres);
            item.subtitle = join_nonempty(yr, fg);
            free(yr); free(fg);
            item.image = art_url(art_prefix, meta->poster_file);
        } else {
            item.subtitle = xstrdup("");
            item.image = xstrdup("");
        }
        char *dur = format_duration(s->minutes);
        char *dur_use = *dur ? dur : xstrdup("0m");
        item.detail = xfmt("%d episode%s · %zu season%s · %s", s->episodes, s->episodes == 1 ? "" : "s",
                           map_count(&s->seasons), map_count(&s->seasons) == 1 ? "" : "s", dur_use);
        if (dur_use != dur) free(dur_use);
        free(dur);
        item.url = tmdb_show_url(s->id);
        VEC_APPEND(r->top_shows, item);
    }
    free(shows);

    /* Firsts: earliest event of the year and first discoveries. */
    MovieWatch *first_movie = NULL;
    EpisodeWatch *first_episode = NULL;
    for (size_t i = 0; i < cache->movies.count; ++i) {
        MovieWatch *w = &cache->movies.items[i];
        if (moviesStats_local_year(w->watched) != year) continue;
        if (!first_movie || time_less(w->watched, first_movie->watched)) first_movie = w;
    }
    for (size_t i = 0; i < cache->episodes.count; ++i) {
        EpisodeWatch *e = &cache->episodes.items[i];
        if (moviesStats_local_year(e->watched) != year) continue;
        if (!first_episode || time_less(e->watched, first_episode->watched)) first_episode = e;
    }
    Time first_time = {0};
    bool has_first = false;
    if (first_movie) { first_time = first_movie->watched; has_first = true; }
    if (first_episode && (!has_first || time_less(first_episode->watched, first_time))) {
        first_time = first_episode->watched;
        has_first = true;
    }
    if (has_first) {
        bool is_episode = first_episode && time_equal(first_episode->watched, first_time);
        if (is_episode) {
            char *title = moviesStats_show_review_title(cache, first_episode->show_id);
            char *ek = episode_key_str(first_episode->show_id, first_episode->season, first_episode->episode);
            EpisodeMeta *em = map_get(&cache->episode_meta, ek);
            free(ek);
            char *sub;
            if (em && em->name && *em->name) sub = xfmt("S%02dE%02d · %s", first_episode->season, first_episode->episode, em->name);
            else sub = xfmt("S%02dE%02d", first_episode->season, first_episode->episode);
            moviesStats_add_review_first(&r->firsts, "First watch", title, sub, first_time);
            free(title);
        } else {
            char *title = moviesStats_movie_review_title(cache, first_movie->movie_id);
            char *sub = xstrdup("film");
            moviesStats_add_review_first(&r->firsts, "First watch", title, sub, first_time);
            free(title);
        }
    }

    StringMap seen_movies_before = {0}, seen_shows_before = {0};
    for (size_t i = 0; i < cache->movies.count; ++i) {
        MovieWatch *w = &cache->movies.items[i];
        if (moviesStats_local_year(w->watched) < year) map_set(&seen_movies_before, w->movie_id, (void *)1);
    }
    for (size_t i = 0; i < cache->episodes.count; ++i) {
        EpisodeWatch *e = &cache->episodes.items[i];
        if (moviesStats_local_year(e->watched) < year) map_set(&seen_shows_before, e->show_id, (void *)1);
    }

    MovieWatch *new_movie = NULL;
    for (size_t i = 0; i < cache->movies.count; ++i) {
        MovieWatch *w = &cache->movies.items[i];
        if (moviesStats_local_year(w->watched) != year) continue;
        if (map_has(&seen_movies_before, w->movie_id)) continue;
        if (!new_movie || time_less(w->watched, new_movie->watched)) new_movie = w;
    }
    if (new_movie) {
        char *title = moviesStats_movie_review_title(cache, new_movie->movie_id);
        char *sub = xstrdup("first watch");
        moviesStats_add_review_first(&r->firsts, "First new film", title, sub, new_movie->watched);
        free(title);
    }

    EpisodeWatch *new_show = NULL;
    for (size_t i = 0; i < cache->episodes.count; ++i) {
        EpisodeWatch *e = &cache->episodes.items[i];
        if (moviesStats_local_year(e->watched) != year) continue;
        if (map_has(&seen_shows_before, e->show_id)) continue;
        if (!new_show || time_less(e->watched, new_show->watched)) new_show = e;
    }
    if (new_show) {
        char *title = moviesStats_show_review_title(cache, new_show->show_id);
        char *sub = xfmt("S%02dE%02d", new_show->season, new_show->episode);
        moviesStats_add_review_first(&r->firsts, "First new show", title, sub, new_show->watched);
        free(title);
    }

    if (first_rating) {
        RatedCard card = rated_card_for(cache, art_prefix, first_rating);
        char *sub = xfmt("%d/10 · %s", first_rating->rating, moviesStats_review_safe(card.kind));
        moviesStats_add_review_first(&r->firsts, "First rating", card.title, sub, first_rating->created);
    }
    return r;
}
