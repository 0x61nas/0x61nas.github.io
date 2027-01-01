#define _GNU_SOURCE
#include "moviesStats.h"
#include <unistd.h>

DataCache *cache_new_empty(void)
{
    DataCache *c = xcalloc(1, sizeof(DataCache));
    c->version = 1;
    return c;
}

static char *jdup(const JVal *obj, const char *key)
{
    return xstrdup(j_str(obj, key));
}

static Time jtime(const JVal *obj, const char *key)
{
    Time t = {0};
    const char *s = j_str(obj, key);
    if (s && s[0]) parse_time_rfc3339(s, &t);
    return t;
}

static void parse_people(const JVal *arr, PersonVec *out)
{
    if (arr == NULL) return;
    size_t n = j_len(arr);
    for (size_t i = 0; i < n; ++i) {
        const JVal *p = j_at(arr, i);
        if (p == NULL) continue;
        PersonMeta person = {
            .id = jdup(p, "id"),
            .name = jdup(p, "name"),
            .profile_path = jdup(p, "profile_path"),
        };
        VEC_APPEND(*out, person);
    }
}

static void parse_genres(const JVal *arr, StrVec *out)
{
    if (arr == NULL) return;
    size_t n = j_len(arr);
    for (size_t i = 0; i < n; ++i) {
        const JVal *g = j_at(arr, i);
        const char *s = j_string_value(g);
        if (s) VEC_APPEND(*out, xstrdup(s));
    }
}

static MovieMeta *parse_movie_meta(const JVal *v)
{
    MovieMeta *m = xcalloc(1, sizeof(MovieMeta));
    if (v == NULL || v->type != J_OBJECT) return m;
    m->id = jdup(v, "id");
    m->title = jdup(v, "title");
    m->original_title = jdup(v, "original_title");
    m->release_date = jdup(v, "release_date");
    m->runtime = j_num(v, "runtime", 0);
    parse_genres(j_get(v, "genres"), &m->genres);
    parse_people(j_get(v, "people"), &m->people);
    m->poster_path = jdup(v, "poster_path");
    m->backdrop_path = jdup(v, "backdrop_path");
    m->vote_average = j_num(v, "vote_average", 0);
    m->overview = jdup(v, "overview");
    m->meta_checked_at = jtime(v, "meta_checked_at");
    m->credits_checked_at = jtime(v, "credits_checked_at");
    m->meta_missing = j_bool(v, "meta_missing", false);
    m->poster_file = jdup(v, "poster_file");
    m->poster_source_url = jdup(v, "poster_source_url");
    m->poster_checked_at = jtime(v, "poster_checked_at");
    m->poster_missing = j_bool(v, "poster_missing", false);
    return m;
}

static ShowMeta *parse_show_meta(const JVal *v)
{
    ShowMeta *m = xcalloc(1, sizeof(ShowMeta));
    if (v == NULL || v->type != J_OBJECT) return m;
    m->id = jdup(v, "id");
    m->name = jdup(v, "name");
    m->original_name = jdup(v, "original_name");
    m->first_air_date = jdup(v, "first_air_date");
    m->episode_runtime = j_num(v, "episode_runtime", 0);
    parse_genres(j_get(v, "genres"), &m->genres);
    parse_people(j_get(v, "people"), &m->people);
    m->poster_path = jdup(v, "poster_path");
    m->backdrop_path = jdup(v, "backdrop_path");
    m->vote_average = j_num(v, "vote_average", 0);
    m->overview = jdup(v, "overview");
    m->number_of_seasons = (int)j_int(v, "number_of_seasons", 0);
    m->number_of_episodes = (int)j_int(v, "number_of_episodes", 0);
    m->meta_checked_at = jtime(v, "meta_checked_at");
    m->credits_checked_at = jtime(v, "credits_checked_at");
    m->meta_missing = j_bool(v, "meta_missing", false);
    m->poster_file = jdup(v, "poster_file");
    m->poster_source_url = jdup(v, "poster_source_url");
    m->poster_checked_at = jtime(v, "poster_checked_at");
    m->poster_missing = j_bool(v, "poster_missing", false);
    return m;
}

static EpisodeMeta *parse_episode_meta(const JVal *v)
{
    EpisodeMeta *m = xcalloc(1, sizeof(EpisodeMeta));
    if (v == NULL || v->type != J_OBJECT) return m;
    m->key = jdup(v, "key");
    m->show_id = jdup(v, "show_id");
    m->season = (int)j_int(v, "season", 0);
    m->episode = (int)j_int(v, "episode", 0);
    m->name = jdup(v, "name");
    m->overview = jdup(v, "overview");
    m->air_date = jdup(v, "air_date");
    m->runtime = j_num(v, "runtime", 0);
    m->still_path = jdup(v, "still_path");
    m->vote_average = j_num(v, "vote_average", 0);
    m->meta_checked_at = jtime(v, "meta_checked_at");
    m->meta_missing = j_bool(v, "meta_missing", false);
    return m;
}

DataCache *cache_load(const char *path, char **err)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        if (err) *err = xfmt("%s", strerror(errno));
        return cache_new_empty();
    }
    Buffer buf = {0};
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) buf_append(&buf, chunk, n);
    fclose(f);

    char *jerr = NULL;
    JVal *root = json_parse(buf.data ? buf.data : "", buf.len, &jerr);
    free(buf.data);
    if (root == NULL) {
        if (err) *err = xfmt("decode JSON: %s", jerr ? jerr : "invalid JSON");
        return cache_new_empty();
    }

    DataCache *c = cache_new_empty();
    c->version = (int)j_int(root, "version", 1);
    if (c->version == 0) c->version = 1;

    const JVal *meta = j_get(root, "meta");
    c->meta.handle = jdup(meta, "handle");
    c->meta.did = jdup(meta, "did");
    c->meta.pds = jdup(meta, "pds");
    c->meta.tz = jdup(meta, "tz");
    c->meta.synced_at = jtime(meta, "synced_at");
    c->meta.skipped = (int)j_int(meta, "skipped", 0);
    c->meta.estimated = (int)j_int(meta, "estimated_watched_at", 0);
    const JVal *collections = j_get(meta, "collections");
    if (collections != NULL) {
        for (size_t i = 0; i < j_len(collections); ++i) {
            const char *key = NULL;
            const JVal *val = j_field_at(collections, i, &key);
            if (key == NULL || val == NULL) continue;
            map_set_int(&c->meta.collections, key, j_int(collections, key, (long long)j_number_value(val)));
        }
    }
    c->meta.art_prefix = jdup(meta, "art_prefix");

    const JVal *profile = j_get(root, "profile");
    c->profile.display_name = jdup(profile, "display_name");
    c->profile.avatar_cid = jdup(profile, "avatar_cid");
    c->profile.avatar_mime = jdup(profile, "avatar_mime");
    c->profile.avatar_file = jdup(profile, "avatar_file");
    c->profile.avatar_source_url = jdup(profile, "avatar_source_url");
    c->profile.avatar_missing = j_bool(profile, "avatar_missing", false);
    c->profile.avatar_checked_at = jtime(profile, "avatar_checked_at");
    c->profile.created_at = jtime(profile, "created_at");
    c->profile.updated_at = jtime(profile, "updated_at");

    const JVal *follows = j_get(root, "follows");
    for (size_t i = 0; i < j_len(follows); ++i) {
        const JVal *v = j_at(follows, i);
        FollowRecord r = {
            .uri = jdup(v, "uri"),
            .subject_did = jdup(v, "subject_did"),
            .handle = jdup(v, "handle"),
            .created = jtime(v, "created"),
        };
        VEC_APPEND(c->follows, r);
    }

    const JVal *lists = j_get(root, "lists");
    for (size_t i = 0; i < j_len(lists); ++i) {
        const JVal *v = j_at(lists, i);
        ListRecord r = {
            .uri = jdup(v, "uri"),
            .rkey = jdup(v, "rkey"),
            .name = jdup(v, "name"),
            .slug = jdup(v, "slug"),
            .description = jdup(v, "description"),
            .is_default = j_bool(v, "is_default", false),
            .created = jtime(v, "created"),
        };
        VEC_APPEND(c->lists, r);
    }

    const JVal *movies = j_get(root, "movies");
    for (size_t i = 0; i < j_len(movies); ++i) {
        const JVal *v = j_at(movies, i);
        MovieWatch r = {
            .uri = jdup(v, "uri"),
            .movie_id = jdup(v, "movie_id"),
            .source = jdup(v, "source"),
            .watched = jtime(v, "watched"),
            .created = jtime(v, "created"),
        };
        VEC_APPEND(c->movies, r);
    }

    const JVal *episodes = j_get(root, "episodes");
    for (size_t i = 0; i < j_len(episodes); ++i) {
        const JVal *v = j_at(episodes, i);
        EpisodeWatch r = {
            .uri = jdup(v, "uri"),
            .show_id = jdup(v, "show_id"),
            .source = jdup(v, "source"),
            .season = (int)j_int(v, "season", 0),
            .episode = (int)j_int(v, "episode", 0),
            .watched = jtime(v, "watched"),
            .created = jtime(v, "created"),
        };
        VEC_APPEND(c->episodes, r);
    }

    const JVal *ratings = j_get(root, "ratings");
    for (size_t i = 0; i < j_len(ratings); ++i) {
        const JVal *v = j_at(ratings, i);
        RatingRecord r = {
            .uri = jdup(v, "uri"),
            .kind = jdup(v, "media_type"),
            .media_id = jdup(v, "media_id"),
            .season = (int)j_int(v, "season", 0),
            .episode = (int)j_int(v, "episode", 0),
            .rating = (int)j_int(v, "rating", 0),
            .created = jtime(v, "created"),
        };
        VEC_APPEND(c->ratings, r);
    }

    const JVal *items = j_get(root, "list_items");
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *v = j_at(items, i);
        ListItemRecord r = {
            .uri = jdup(v, "uri"),
            .list_rkey = jdup(v, "list_rkey"),
            .media_id = jdup(v, "media_id"),
            .kind = jdup(v, "media_type"),
            .season = (int)j_int(v, "season", 0),
            .episode = (int)j_int(v, "episode", 0),
            .created = jtime(v, "created"),
        };
        VEC_APPEND(c->list_items, r);
    }

    const JVal *movie_meta = j_get(root, "movie_meta");
    for (size_t i = 0; i < j_len(movie_meta); ++i) {
        const char *key = NULL;
        const JVal *v = j_field_at(movie_meta, i, &key);
        if (key == NULL) continue;
        map_set(&c->movie_meta, key, parse_movie_meta(v));
    }
    const JVal *show_meta = j_get(root, "show_meta");
    for (size_t i = 0; i < j_len(show_meta); ++i) {
        const char *key = NULL;
        const JVal *v = j_field_at(show_meta, i, &key);
        if (key == NULL) continue;
        map_set(&c->show_meta, key, parse_show_meta(v));
    }
    const JVal *episode_meta = j_get(root, "episode_meta");
    for (size_t i = 0; i < j_len(episode_meta); ++i) {
        const char *key = NULL;
        const JVal *v = j_field_at(episode_meta, i, &key);
        if (key == NULL) continue;
        map_set(&c->episode_meta, key, parse_episode_meta(v));
    }
    const JVal *season_checked = j_get(root, "season_checked");
    for (size_t i = 0; i < j_len(season_checked); ++i) {
        const char *key = NULL;
        const JVal *v = j_field_at(season_checked, i, &key);
        if (key == NULL) continue;
        Time *t = xcalloc(1, sizeof(Time));
        const char *s = j_string_value(v);
        if (s && s[0]) parse_time_rfc3339(s, t);
        map_set(&c->season_checked, key, t);
    }
    return c;
}

// ---------------------------------------------------------------------------
// Cache JSON writer
// ---------------------------------------------------------------------------

static bool json_utf8_cont(unsigned char c)
{
    return (c & 0xC0) == 0x80;
}

static void json_escape_append(Buffer *b, const char *s)
{
    if (s == NULL) s = "";
    buf_char(b, '"');
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        unsigned char c = *p;
        if (c == '"') { buf_cstr(b, "\\\""); p++; }
        else if (c == '\\') { buf_cstr(b, "\\\\"); p++; }
        else if (c == '\n') { buf_cstr(b, "\\n"); p++; }
        else if (c == '\r') { buf_cstr(b, "\\r"); p++; }
        else if (c == '\t') { buf_cstr(b, "\\t"); p++; }
        else if (c == '\b') { buf_cstr(b, "\\u0008"); p++; }
        else if (c == '\f') { buf_cstr(b, "\\u000c"); p++; }
        else if (c == '<') { buf_cstr(b, "\\u003c"); p++; }
        else if (c == '>') { buf_cstr(b, "\\u003e"); p++; }
        else if (c == '&') { buf_cstr(b, "\\u0026"); p++; }
        else if (c < 0x20) { buf_fmt(b, "\\u%04x", c); p++; }
        else if (c == 0xE2 && p[1] == 0x80 && (p[2] == 0xA8 || p[2] == 0xA9)) {
            buf_fmt(b, "\\u%04x", p[2] == 0xA8 ? 0x2028 : 0x2029);
            p += 3;
        } else if (c < 0x80) {
            buf_char(b, (char)c);
            p++;
        } else {
            size_t extra = 0;
            if ((c & 0xE0) == 0xC0) extra = 1;
            else if ((c & 0xF0) == 0xE0) extra = 2;
            else if ((c & 0xF8) == 0xF0) extra = 3;
            bool ok = extra > 0;
            for (size_t i = 1; ok && i <= extra; ++i) {
                if (!json_utf8_cont(p[i])) ok = false;
            }
            if (!ok) {
                buf_cstr(b, "\\ufffd");
                p++;
            } else {
                buf_append(b, p, extra + 1);
                p += extra + 1;
            }
        }
    }
    buf_char(b, '"');
}

typedef struct {
    Buffer b;
    int depth;
    bool first[64];
} JW;

static void jw_indent(JW *w)
{
    for (int i = 0; i < w->depth; ++i) buf_cstr(&w->b, "  ");
}

static void jw_open_obj(JW *w)
{
    buf_char(&w->b, '{');
    w->depth++;
    w->first[w->depth] = true;
}

static void jw_close_obj(JW *w)
{
    bool had = !w->first[w->depth];
    w->depth--;
    if (had) {
        buf_char(&w->b, '\n');
        jw_indent(w);
    }
    buf_char(&w->b, '}');
}

static void jw_open_arr(JW *w)
{
    buf_char(&w->b, '[');
    w->depth++;
    w->first[w->depth] = true;
}

static void jw_close_arr(JW *w)
{
    bool had = !w->first[w->depth];
    w->depth--;
    if (had) {
        buf_char(&w->b, '\n');
        jw_indent(w);
    }
    buf_char(&w->b, ']');
}

static void jw_key(JW *w, const char *key)
{
    if (!w->first[w->depth]) buf_char(&w->b, ',');
    buf_char(&w->b, '\n');
    jw_indent(w);
    w->first[w->depth] = false;
    json_escape_append(&w->b, key);
    buf_cstr(&w->b, ": ");
}

static void jw_arr_prefix(JW *w)
{
    if (!w->first[w->depth]) buf_char(&w->b, ',');
    buf_char(&w->b, '\n');
    jw_indent(w);
    w->first[w->depth] = false;
}

static void field_str(JW *w, const char *key, const char *val, bool omit_empty)
{
    if (omit_empty && (val == NULL || val[0] == '\0')) return;
    jw_key(w, key);
    json_escape_append(&w->b, val ? val : "");
}

static void field_int(JW *w, const char *key, long long val, bool omit_zero)
{
    if (omit_zero && val == 0) return;
    jw_key(w, key);
    buf_fmt(&w->b, "%lld", val);
}

static void field_double(JW *w, const char *key, double val, bool omit_zero)
{
    if (omit_zero && val == 0) return;
    jw_key(w, key);
    if (val == (double)(long long)val && fabs(val) < 1e15) {
        buf_fmt(&w->b, "%lld", (long long)val);
    } else {
        char tmp[64];
        snprintf(tmp, sizeof(tmp), "%.15g", val);
        buf_cstr(&w->b, tmp);
    }
}

static void field_bool(JW *w, const char *key, bool val, bool omit_false)
{
    if (omit_false && !val) return;
    jw_key(w, key);
    buf_cstr(&w->b, val ? "true" : "false");
}

static void field_time(JW *w, const char *key, Time t, bool omit_zero, const char *tz)
{
    if (omit_zero && !t.valid) return;
    jw_key(w, key);
    char *s = format_rfc3339(t, tz);
    json_escape_append(&w->b, s);
    free(s);
}

static void write_people(JW *w, const char *key, const PersonVec *people)
{
    if (people->count == 0) return;
    jw_key(w, key);
    jw_open_arr(w);
    for (size_t i = 0; i < people->count; ++i) {
        const PersonMeta *p = &people->items[i];
        jw_arr_prefix(w);
        jw_open_obj(w);
        field_str(w, "id", p->id, false);
        field_str(w, "name", p->name, false);
        field_str(w, "profile_path", p->profile_path, true);
        jw_close_obj(w);
    }
    jw_close_arr(w);
}

static void write_genres(JW *w, const char *key, const StrVec *genres)
{
    if (genres->count == 0) return;
    jw_key(w, key);
    jw_open_arr(w);
    for (size_t i = 0; i < genres->count; ++i) {
        jw_arr_prefix(w);
        json_escape_append(&w->b, genres->items[i]);
    }
    jw_close_arr(w);
}

static void write_movie_meta_obj(JW *w, const MovieMeta *m, const char *tz)
{
    jw_open_obj(w);
    field_str(w, "id", m->id, false);
    field_str(w, "title", m->title, false);
    field_str(w, "original_title", m->original_title, true);
    field_str(w, "release_date", m->release_date, true);
    field_double(w, "runtime", m->runtime, true);
    write_genres(w, "genres", &m->genres);
    write_people(w, "people", &m->people);
    field_str(w, "poster_path", m->poster_path, true);
    field_str(w, "backdrop_path", m->backdrop_path, true);
    field_double(w, "vote_average", m->vote_average, true);
    field_str(w, "overview", m->overview, true);
    field_time(w, "meta_checked_at", m->meta_checked_at, true, tz);
    field_time(w, "credits_checked_at", m->credits_checked_at, true, tz);
    field_bool(w, "meta_missing", m->meta_missing, true);
    field_str(w, "poster_file", m->poster_file, true);
    field_str(w, "poster_source_url", m->poster_source_url, true);
    field_time(w, "poster_checked_at", m->poster_checked_at, true, tz);
    field_bool(w, "poster_missing", m->poster_missing, true);
    jw_close_obj(w);
}

static void write_show_meta_obj(JW *w, const ShowMeta *m, const char *tz)
{
    jw_open_obj(w);
    field_str(w, "id", m->id, false);
    field_str(w, "name", m->name, false);
    field_str(w, "original_name", m->original_name, true);
    field_str(w, "first_air_date", m->first_air_date, true);
    field_double(w, "episode_runtime", m->episode_runtime, true);
    write_genres(w, "genres", &m->genres);
    write_people(w, "people", &m->people);
    field_str(w, "poster_path", m->poster_path, true);
    field_str(w, "backdrop_path", m->backdrop_path, true);
    field_double(w, "vote_average", m->vote_average, true);
    field_str(w, "overview", m->overview, true);
    field_int(w, "number_of_seasons", m->number_of_seasons, true);
    field_int(w, "number_of_episodes", m->number_of_episodes, true);
    field_time(w, "meta_checked_at", m->meta_checked_at, true, tz);
    field_time(w, "credits_checked_at", m->credits_checked_at, true, tz);
    field_bool(w, "meta_missing", m->meta_missing, true);
    field_str(w, "poster_file", m->poster_file, true);
    field_str(w, "poster_source_url", m->poster_source_url, true);
    field_time(w, "poster_checked_at", m->poster_checked_at, true, tz);
    field_bool(w, "poster_missing", m->poster_missing, true);
    jw_close_obj(w);
}

static void write_episode_meta_obj(JW *w, const EpisodeMeta *m, const char *tz)
{
    jw_open_obj(w);
    field_str(w, "key", m->key, false);
    field_str(w, "show_id", m->show_id, false);
    field_int(w, "season", m->season, false);
    field_int(w, "episode", m->episode, false);
    field_str(w, "name", m->name, true);
    field_str(w, "overview", m->overview, true);
    field_str(w, "air_date", m->air_date, true);
    field_double(w, "runtime", m->runtime, true);
    field_str(w, "still_path", m->still_path, true);
    field_double(w, "vote_average", m->vote_average, true);
    field_time(w, "meta_checked_at", m->meta_checked_at, true, tz);
    field_bool(w, "meta_missing", m->meta_missing, true);
    jw_close_obj(w);
}

static bool mkdir_p(const char *path)
{
    if (path == NULL || path[0] == '\0' || strcmp(path, ".") == 0) return true;
    char *copy = xstrdup(path);
    size_t n = strlen(copy);
    while (n > 1 && copy[n - 1] == '/') copy[--n] = '\0';
    for (char *p = copy + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(copy, 0755) != 0 && errno != EEXIST) { free(copy); return false; }
            *p = '/';
        }
    }
    if (mkdir(copy, 0755) != 0 && errno != EEXIST) { free(copy); return false; }
    free(copy);
    return true;
}

bool cache_save(const char *path, DataCache *cache, char **err)
{
    JW w = {0};
    const char *tz = cache->meta.tz;
    jw_open_obj(&w);
    field_int(&w, "version", 1, false);

    jw_key(&w, "meta");
    jw_open_obj(&w);
    field_str(&w, "handle", cache->meta.handle, true);
    field_str(&w, "did", cache->meta.did, false);
    field_str(&w, "pds", cache->meta.pds, true);
    field_str(&w, "tz", cache->meta.tz, true);
    field_time(&w, "synced_at", cache->meta.synced_at, false, tz);
    field_int(&w, "skipped", cache->meta.skipped, false);
    field_int(&w, "estimated_watched_at", cache->meta.estimated, false);
    if (cache->meta.collections.count > 0) {
        jw_key(&w, "collections");
        jw_open_obj(&w);
        size_t n = 0;
        char **keys = map_sorted_keys(&cache->meta.collections, &n);
        for (size_t i = 0; i < n; ++i) {
            long long val = 0;
            map_get_int(&cache->meta.collections, keys[i], &val);
            jw_key(&w, keys[i]);
            buf_fmt(&w.b, "%lld", val);
        }
        free(keys);
        jw_close_obj(&w);
    }
    field_str(&w, "art_prefix", cache->meta.art_prefix, true);
    jw_close_obj(&w);

    jw_key(&w, "profile");
    jw_open_obj(&w);
    field_str(&w, "display_name", cache->profile.display_name, true);
    field_str(&w, "avatar_cid", cache->profile.avatar_cid, true);
    field_str(&w, "avatar_mime", cache->profile.avatar_mime, true);
    field_str(&w, "avatar_file", cache->profile.avatar_file, true);
    field_str(&w, "avatar_source_url", cache->profile.avatar_source_url, true);
    field_bool(&w, "avatar_missing", cache->profile.avatar_missing, true);
    field_time(&w, "avatar_checked_at", cache->profile.avatar_checked_at, true, tz);
    field_time(&w, "created_at", cache->profile.created_at, true, tz);
    field_time(&w, "updated_at", cache->profile.updated_at, true, tz);
    jw_close_obj(&w);

    jw_key(&w, "follows");
    if (cache->follows.count == 0) buf_cstr(&w.b, "null");
    else {
        jw_open_arr(&w);
        for (size_t i = 0; i < cache->follows.count; ++i) {
            const FollowRecord *r = &cache->follows.items[i];
            jw_arr_prefix(&w);
            jw_open_obj(&w);
            field_str(&w, "uri", r->uri, false);
            field_str(&w, "subject_did", r->subject_did, false);
            field_str(&w, "handle", r->handle, true);
            field_time(&w, "created", r->created, false, tz);
            jw_close_obj(&w);
        }
        jw_close_arr(&w);
    }

    jw_key(&w, "lists");
    if (cache->lists.count == 0) buf_cstr(&w.b, "null");
    else {
        jw_open_arr(&w);
        for (size_t i = 0; i < cache->lists.count; ++i) {
            const ListRecord *r = &cache->lists.items[i];
            jw_arr_prefix(&w);
            jw_open_obj(&w);
            field_str(&w, "uri", r->uri, false);
            field_str(&w, "rkey", r->rkey, true);
            field_str(&w, "name", r->name, false);
            field_str(&w, "slug", r->slug, false);
            field_str(&w, "description", r->description, true);
            field_bool(&w, "is_default", r->is_default, false);
            field_time(&w, "created", r->created, false, tz);
            jw_close_obj(&w);
        }
        jw_close_arr(&w);
    }

    jw_key(&w, "movies");
    if (cache->movies.count == 0) buf_cstr(&w.b, "null");
    else {
        jw_open_arr(&w);
        for (size_t i = 0; i < cache->movies.count; ++i) {
            const MovieWatch *r = &cache->movies.items[i];
            jw_arr_prefix(&w);
            jw_open_obj(&w);
            field_str(&w, "uri", r->uri, false);
            field_str(&w, "movie_id", r->movie_id, false);
            field_str(&w, "source", r->source, true);
            field_time(&w, "watched", r->watched, false, tz);
            field_time(&w, "created", r->created, false, tz);
            jw_close_obj(&w);
        }
        jw_close_arr(&w);
    }

    jw_key(&w, "episodes");
    if (cache->episodes.count == 0) buf_cstr(&w.b, "null");
    else {
        jw_open_arr(&w);
        for (size_t i = 0; i < cache->episodes.count; ++i) {
            const EpisodeWatch *r = &cache->episodes.items[i];
            jw_arr_prefix(&w);
            jw_open_obj(&w);
            field_str(&w, "uri", r->uri, false);
            field_str(&w, "show_id", r->show_id, false);
            field_str(&w, "source", r->source, true);
            field_int(&w, "season", r->season, false);
            field_int(&w, "episode", r->episode, false);
            field_time(&w, "watched", r->watched, false, tz);
            field_time(&w, "created", r->created, false, tz);
            jw_close_obj(&w);
        }
        jw_close_arr(&w);
    }

    jw_key(&w, "ratings");
    if (cache->ratings.count == 0) buf_cstr(&w.b, "null");
    else {
        jw_open_arr(&w);
        for (size_t i = 0; i < cache->ratings.count; ++i) {
            const RatingRecord *r = &cache->ratings.items[i];
            jw_arr_prefix(&w);
            jw_open_obj(&w);
            field_str(&w, "uri", r->uri, false);
            field_str(&w, "media_type", r->kind, false);
            field_str(&w, "media_id", r->media_id, false);
            field_int(&w, "season", r->season, true);
            field_int(&w, "episode", r->episode, true);
            field_int(&w, "rating", r->rating, false);
            field_time(&w, "created", r->created, false, tz);
            jw_close_obj(&w);
        }
        jw_close_arr(&w);
    }

    jw_key(&w, "list_items");
    if (cache->list_items.count == 0) buf_cstr(&w.b, "null");
    else {
        jw_open_arr(&w);
        for (size_t i = 0; i < cache->list_items.count; ++i) {
            const ListItemRecord *r = &cache->list_items.items[i];
            jw_arr_prefix(&w);
            jw_open_obj(&w);
            field_str(&w, "uri", r->uri, false);
            field_str(&w, "list_rkey", r->list_rkey, false);
            field_str(&w, "media_id", r->media_id, false);
            field_str(&w, "media_type", r->kind, false);
            field_int(&w, "season", r->season, true);
            field_int(&w, "episode", r->episode, true);
            field_time(&w, "created", r->created, false, tz);
            jw_close_obj(&w);
        }
        jw_close_arr(&w);
    }

    jw_key(&w, "movie_meta");
    jw_open_obj(&w);
    {
        size_t n = 0;
        char **keys = map_sorted_keys(&cache->movie_meta, &n);
        for (size_t i = 0; i < n; ++i) {
            MovieMeta *m = map_get(&cache->movie_meta, keys[i]);
            jw_key(&w, keys[i]);
            if (m) write_movie_meta_obj(&w, m, tz);
            else buf_cstr(&w.b, "null");
        }
        free(keys);
    }
    jw_close_obj(&w);

    jw_key(&w, "show_meta");
    jw_open_obj(&w);
    {
        size_t n = 0;
        char **keys = map_sorted_keys(&cache->show_meta, &n);
        for (size_t i = 0; i < n; ++i) {
            ShowMeta *m = map_get(&cache->show_meta, keys[i]);
            jw_key(&w, keys[i]);
            if (m) write_show_meta_obj(&w, m, tz);
            else buf_cstr(&w.b, "null");
        }
        free(keys);
    }
    jw_close_obj(&w);

    jw_key(&w, "episode_meta");
    jw_open_obj(&w);
    {
        size_t n = 0;
        char **keys = map_sorted_keys(&cache->episode_meta, &n);
        for (size_t i = 0; i < n; ++i) {
            EpisodeMeta *m = map_get(&cache->episode_meta, keys[i]);
            jw_key(&w, keys[i]);
            if (m) write_episode_meta_obj(&w, m, tz);
            else buf_cstr(&w.b, "null");
        }
        free(keys);
    }
    jw_close_obj(&w);

    if (cache->season_checked.count > 0) {
        jw_key(&w, "season_checked");
        jw_open_obj(&w);
        size_t n = 0;
        char **keys = map_sorted_keys(&cache->season_checked, &n);
        for (size_t i = 0; i < n; ++i) {
            Time *t = map_get(&cache->season_checked, keys[i]);
            jw_key(&w, keys[i]);
            char *s = format_rfc3339(t ? *t : (Time){0}, tz);
            json_escape_append(&w.b, s);
            free(s);
        }
        free(keys);
        jw_close_obj(&w);
    }

    jw_close_obj(&w);
    buf_char(&w.b, '\n');

    char *dir = path_dir(path);
    if (!mkdir_p(dir)) {
        if (err) *err = xfmt("%s", strerror(errno));
        free(dir);
        free(w.b.data);
        return false;
    }
    char *tmpl = path_join(dir, ".moviesStats-cache-XXXXXX");
    int fd = mkstemp(tmpl);
    if (fd < 0) {
        if (err) *err = xfmt("%s", strerror(errno));
        free(dir);
        free(tmpl);
        free(w.b.data);
        return false;
    }
    bool ok = true;
    size_t written = 0;
    while (written < w.b.len) {
        ssize_t n = write(fd, w.b.data + written, w.b.len - written);
        if (n < 0) { ok = false; break; }
        written += (size_t)n;
    }
    if (ok && fchmod(fd, 0644) != 0) ok = false;
    close(fd);
    if (ok && rename(tmpl, path) != 0) ok = false;
    if (!ok) {
        if (err) *err = xfmt("%s", strerror(errno));
        unlink(tmpl);
    }
    free(dir);
    free(tmpl);
    free(w.b.data);
    return ok;
}
