#define _GNU_SOURCE
#include "musicStats.h"

static char *jdup_bytes(const char *s, size_t n)
{
    char *out = malloc(n + 1);
    if (!out) { fprintf(stderr, "out of memory\n"); exit(1); }
    for (size_t i = 0; i < n; ++i) out[i] = s[i] == '\0' ? '\x01' : s[i];
    out[n] = '\0';
    return out;
}

static char *jd(const JVal *o, const char *key)
{
    const JVal *v = j_get(o, key);
    if (!v || v->type != J_STRING) return xstrdup("");
    return jdup_bytes(v->string ? v->string : "", v->slen);
}

static Time jtime(const JVal *o, const char *key)
{
    Time t = {0};
    const char *s = j_str(o, key);
    if (s && *s) parse_time_rfc3339(s, &t);
    return t;
}

GenreCache *musicStats_genre_new(void)
{
    GenreCache *c = xcalloc(1, sizeof(GenreCache));
    return c;
}

static GenreRecord *parse_genre_record(const JVal *o)
{
    if (!o || o->type != J_OBJECT) return NULL;
    GenreRecord *r = xcalloc(1, sizeof(GenreRecord));
    r->Name = jd(o, "name");
    const JVal *genres = j_get(o, "genres");
    for (size_t i = 0; i < j_len(genres); ++i) {
        const char *s = j_string_value(j_at(genres, i));
        if (s) VEC_APPEND(r->Genres, xstrdup(s));
    }
    r->Source = jd(o, "source");
    r->SourceID = jd(o, "sourceId");
    r->Missing = j_bool(o, "missing", false);
    r->CheckedAt = jtime(o, "checkedAt");
    return r;
}

static void parse_genre_map(const JVal *obj, StringMap *out)
{
    if (!obj || obj->type != J_OBJECT) return;
    for (size_t i = 0; i < obj->len; ++i) {
        const char *key = NULL;
        const JVal *v = j_field_at(obj, i, &key);
        GenreRecord *r = parse_genre_record(v);
        if (r) map_set(out, key, r);
    }
}

bool musicStats_genres_load(const JVal *obj, GenreCache **out)
{
    if (!obj || obj->type != J_OBJECT) return false;
    GenreCache *c = musicStats_genre_new();
    parse_genre_map(j_get(obj, "artists"), &c->Artists);
    parse_genre_map(j_get(obj, "albums"), &c->Albums);
    parse_genre_map(j_get(obj, "tracks"), &c->Tracks);
    *out = c;
    return true;
}

GenreCache *musicStats_genre_normalize(GenreCache *c)
{
    if (!c) return musicStats_genre_new();
    return c;
}

static GenreRecord *genre_record_clone(const GenreRecord *r)
{
    if (!r) return NULL;
    GenreRecord *cp = xcalloc(1, sizeof(GenreRecord));
    *cp = *r;
    cp->Name = xstrdup(t_safe(r->Name));
    cp->Source = xstrdup(t_safe(r->Source));
    cp->SourceID = xstrdup(t_safe(r->SourceID));
    cp->Genres.count = 0; cp->Genres.cap = 0; cp->Genres.items = NULL;
    for (size_t i = 0; i < r->Genres.count; ++i) VEC_APPEND(cp->Genres, xstrdup(r->Genres.items[i]));
    return cp;
}

GenreCache *musicStats_genre_clone(const GenreCache *c)
{
    GenreCache *out = musicStats_genre_new();
    if (!c) return out;
    const StringMap *maps[3] = {&c->Artists, &c->Albums, &c->Tracks};
    StringMap *dsts[3] = {&out->Artists, &out->Albums, &out->Tracks};
    for (int m = 0; m < 3; ++m) {
        for (size_t i = 0; i < maps[m]->cap; ++i) {
            if (!maps[m]->entries[i].key) continue;
            GenreRecord *rec = maps[m]->entries[i].val;
            if (!rec) continue;
            map_set(dsts[m], maps[m]->entries[i].key, genre_record_clone(rec));
        }
    }
    return out;
}

bool musicStats_genre_fresh(const GenreRecord *rec, bool refresh, double retry_seconds)
{
    if (!rec || refresh) return false;
    if (rec->Genres.count > 0) return true;
    if (rec->Missing && (!rec->CheckedAt.valid || t_since_seconds(rec->CheckedAt) < retry_seconds)) return true;
    return false;
}

bool musicStats_genre_for(const GenreCache *c, const char *track_id, const char *album_id,
                    const StrVec *artist_ids, StrVec *out, const char **source, const char **source_id)
{
    if (!c) return false;
    const GenreRecord *rec = NULL;
    if (track_id && *track_id) rec = map_get(&c->Tracks, track_id);
    if (rec && rec->Genres.count > 0) goto found;
    rec = NULL;
    if (album_id && *album_id) rec = map_get(&c->Albums, album_id);
    if (rec && rec->Genres.count > 0) goto found;
    rec = NULL;
    if (artist_ids) {
        for (size_t i = 0; i < artist_ids->count; ++i) {
            rec = map_get(&c->Artists, artist_ids->items[i]);
            if (rec && rec->Genres.count > 0) goto found;
        }
    }
    return false;
found:
    if (out) {
        out->count = 0; out->cap = 0; out->items = NULL;
        for (size_t i = 0; i < rec->Genres.count; ++i) VEC_APPEND(*out, xstrdup(rec->Genres.items[i]));
    }
    if (source) *source = rec->Source;
    if (source_id) *source_id = rec->SourceID;
    return true;
}

static LyricsRecord *parse_lyrics_record(const JVal *o)
{
    if (!o || o->type != J_OBJECT) return NULL;
    LyricsRecord *r = xcalloc(1, sizeof(LyricsRecord));
    r->TrackKey = jd(o, "trackKey");
    r->Track = jd(o, "track");
    r->Artist = jd(o, "artist");
    r->Album = jd(o, "album");
    const JVal *lines = j_get(o, "lines");
    for (size_t i = 0; i < j_len(lines); ++i) {
        const char *s = j_string_value(j_at(lines, i));
        if (s) VEC_APPEND(r->Lines, xstrdup(s));
    }
    r->Source = jd(o, "source");
    r->SourceID = jd(o, "sourceId");
    r->Missing = j_bool(o, "missing", false);
    r->CheckedAt = jtime(o, "checkedAt");
    return r;
}

bool musicStats_lyrics_load_map(const JVal *obj, StringMap *out)
{
    if (!obj || obj->type != J_OBJECT) return false;
    for (size_t i = 0; i < obj->len; ++i) {
        const char *key = NULL;
        const JVal *v = j_field_at(obj, i, &key);
        LyricsRecord *r = parse_lyrics_record(v);
        if (r) map_set(out, key, r);
    }
    return true;
}

static YtMeta parse_yt_meta(const JVal *o)
{
    YtMeta m = {0};
    if (!o || o->type != J_OBJECT) { m.URL = xstrdup(""); m.Thumb = xstrdup(""); m.ID = xstrdup(""); m.Error = xstrdup(""); return m; }
    m.URL = jd(o, "url");
    m.Thumb = jd(o, "thumbnail");
    m.Duration = j_num(o, "duration", 0);
    m.ID = jd(o, "id");
    m.Missing = j_bool(o, "missing", false);
    m.Error = jd(o, "error");
    m.CheckedAt = jtime(o, "checkedAt");
    return m;
}

MusicStatsDataCache *musicStats_cache_new_empty(void)
{
    MusicStatsDataCache *c = xcalloc(1, sizeof(MusicStatsDataCache));
    c->Version = MUSICSTATS_DATA_CACHE_VERSION;
    c->Genres = musicStats_genre_new();
    return c;
}

static void parse_meta(const JVal *m, MusicStatsCacheMeta *out)
{
    if (!m || m->type != J_OBJECT) return;
    out->Handle = jd(m, "handle");
    out->DID = jd(m, "did");
    out->Collection = jd(m, "collection");
    out->PDS = jd(m, "pds");
    out->TZ = jd(m, "timezone");
    out->StatusCollection = jd(m, "statusCollection");
    out->StatusRKey = jd(m, "statusRKey");
    out->RecordCount = (int)j_int(m, "recordCount", 0);
    out->Skipped = (int)j_int(m, "skippedRecords", 0);
    out->InvalidDurations = (int)j_int(m, "invalidDurations", 0);
    out->SyncedAt = jtime(m, "syncedAt");
    const JVal *toolkit = j_get(m, "toolkit");
    out->ToolkitMode = jd(toolkit, "mode");
    out->ToolkitImported = (int)j_int(toolkit, "imported", 0);
}

StringMap *musicStats_known_from_cache(MusicStatsDataCache *c);

static void known_mark(StringMap *known, const char *u, bool exists)
{
    if (!u || !*u) return;
    bool found = false;
    bool cur = map_get_bool(known, u, &found);
    if (found && cur) return;
    map_set_bool(known, u, exists);
}

StringMap *musicStats_known_from_cache(MusicStatsDataCache *c)
{
    StringMap *known = xcalloc(1, sizeof(StringMap));
    for (size_t i = 0; i < c->Artists.cap; ++i) {
        ArtistRecord *a = c->Artists.entries[i].key ? c->Artists.entries[i].val : NULL;
        if (!a) continue;
        if (a->LastFM && *a->LastFM) known_mark(known, a->LastFM, true);
        else if (a->LastFMChecked) { char *u = t_lastfm_artist_url(a->Name); known_mark(known, u, false); free(u); }
    }
    for (size_t i = 0; i < c->Albums.cap; ++i) {
        AlbumRecord *a = c->Albums.entries[i].key ? c->Albums.entries[i].val : NULL;
        if (!a) continue;
        if (a->LastFM && *a->LastFM) known_mark(known, a->LastFM, true);
        else if (a->LastFMChecked && a->Release && *a->Release) {
            char *u = t_lastfm_album_url(a->ArtistName, a->Release); known_mark(known, u, false); free(u);
        }
    }
    for (size_t i = 0; i < c->Tracks.cap; ++i) {
        TrackRecord *t = c->Tracks.entries[i].key ? c->Tracks.entries[i].val : NULL;
        if (!t) continue;
        if (t->LastFM && *t->LastFM) known_mark(known, t->LastFM, true);
        else if (t->LastFMChecked) {
            char *u = t_lastfm_track_url(t->ArtistName, t->Release, t->Name); known_mark(known, u, false); free(u);
        }
    }
    return known;
}

static char *cache_record_key(const char *name, const char *credit)
{
    char *a = t_lower_utf8(t_safe(name));
    char *b = t_lower_utf8(t_safe(credit));
    char *out = xfmt("%s\x01%s", a, b);
    free(a); free(b);
    return out;
}

static ArtistRecord *parse_artist(const JVal *o, const char *key)
{
    if (!o || o->type != J_OBJECT) return NULL;
    ArtistRecord *a = xcalloc(1, sizeof(ArtistRecord));
    a->ID = xstrdup(key);
    a->Name = jd(o, "name");
    a->LastFM = jd(o, "url");
    a->LastFMChecked = j_bool(o, "urlChecked", false);
    return a;
}

static AlbumRecord *parse_album(const JVal *o, const char *key)
{
    if (!o || o->type != J_OBJECT) return NULL;
    AlbumRecord *a = xcalloc(1, sizeof(AlbumRecord));
    a->ID = xstrdup(key);
    a->Name = jd(o, "name");
    a->ArtistCredit = jd(o, "artistCredit");
    a->ArtistName = jd(o, "artistName");
    a->Release = jd(o, "release");
    a->Key = cache_record_key(a->Name, a->ArtistCredit);
    a->LastFM = jd(o, "url");
    a->LastFMChecked = j_bool(o, "urlChecked", false);
    const JVal *art = j_get(o, "artwork");
    a->ArtworkFile = jd(art, "file");
    a->ArtworkSource = jd(art, "source");
    a->ArtworkSourceURL = jd(art, "sourceUrl");
    return a;
}

static TrackRecord *parse_track(const JVal *o, const char *key)
{
    if (!o || o->type != J_OBJECT) return NULL;
    TrackRecord *t = xcalloc(1, sizeof(TrackRecord));
    t->ID = xstrdup(key);
    t->Name = jd(o, "name");
    t->ArtistCredit = jd(o, "artistCredit");
    t->ArtistName = jd(o, "artistName");
    t->Release = jd(o, "release");
    t->Key = cache_record_key(t->Name, t->ArtistCredit);
    t->AlbumID = jd(o, "album");
    const JVal *ids = j_get(o, "artists");
    for (size_t i = 0; i < j_len(ids); ++i) {
        const char *s = j_string_value(j_at(ids, i));
        if (s) VEC_APPEND(t->ArtistIDs, xstrdup(s));
    }
    t->LastFM = jd(o, "url");
    t->LastFMChecked = j_bool(o, "urlChecked", false);
    t->Source = jd(o, "source");
    t->SourceURL = jd(o, "sourceUrl");
    return t;
}

void musicStats_apply_youtube_cache(const StringMap *youtube, PlayVec *plays)
{
    if (!youtube || !plays) return;
    for (size_t i = 0; i < plays->count; ++i) {
        Play *p = &plays->items[i];
        if (!t_equal_fold(p->Source, "youtube")) continue;
        if (!p->TrackKey || !*p->TrackKey) continue;
        YtMeta *m = map_get(youtube, p->TrackKey);
        if (!m || m->Missing) continue;
        if ((!p->SourceURL || !*p->SourceURL) && m->URL && *m->URL) {
            free(p->SourceURL);
            p->SourceURL = xstrdup(m->URL);
        }
        if (p->Duration <= 0 && m->Duration > 0) p->Duration = m->Duration;
    }
}

typedef struct CachedPlay {
    char *URI;
    char *TrackID;
    char *AlbumID;
    Time Played;
    char *Client;
    double Duration;
} CachedPlay;

static void expand_cache(MusicStatsDataCache *file)
{
    MusicStatsDataCache *cache = musicStats_cache_new_empty();
    cache->Version = file->Version;
    cache->GeneratedAt = file->GeneratedAt;
    cache->Meta = file->Meta;
    cache->Artists = file->Artists;
    cache->Albums = file->Albums;
    cache->Tracks = file->Tracks;
    cache->Lyrics = file->Lyrics;
    cache->YouTube = file->YouTube;
    cache->Genres = musicStats_genre_normalize(file->Genres);
    for (size_t i = 0; i < file->Plays.count; ++i) {
        Play p0 = file->Plays.items[i];
        TrackRecord *track = p0.TrackID ? map_get(&cache->Tracks, p0.TrackID) : NULL;
        if (!track) continue;
        Play play = {0};
        play.URI = xstrdup(t_safe(p0.URI));
        play.Track = xstrdup(t_safe(track->Name));
        play.ArtistCredit = xstrdup(t_safe(track->ArtistCredit));
        play.Duration = p0.Duration;
        play.Played = p0.Played;
        play.Client = xstrdup(t_safe(p0.Client));
        play.TrackKey = xstrdup(t_safe(track->Key));
        play.Release = xstrdup(t_safe(track->Release));
        play.TrackLastFM = xstrdup(t_safe(track->LastFM));
        play.TrackLastFMChecked = track->LastFMChecked;
        play.Source = xstrdup(t_safe(track->Source));
        play.SourceURL = xstrdup(t_safe(track->SourceURL));
        for (size_t j = 0; j < track->ArtistIDs.count; ++j) {
            ArtistRecord *ar = map_get(&cache->Artists, track->ArtistIDs.items[j]);
            if (ar) VEC_APPEND(play.ArtistNames, xstrdup(ar->Name));
        }
        if (play.ArtistNames.count == 0 && track->ArtistName && *track->ArtistName) {
            VEC_APPEND(play.ArtistNames, xstrdup(track->ArtistName));
        }
        if (track->ArtistIDs.count > 0) {
            ArtistRecord *ar = map_get(&cache->Artists, track->ArtistIDs.items[0]);
            if (ar) { play.ArtistLastFM = xstrdup(t_safe(ar->LastFM)); play.ArtistLastFMChecked = ar->LastFMChecked; }
        }
        const char *album_id = (p0.AlbumID && *p0.AlbumID) ? p0.AlbumID : track->AlbumID;
        AlbumRecord *album = album_id && *album_id ? map_get(&cache->Albums, album_id) : NULL;
        if (album) {
            play.Album = xstrdup(t_safe(album->Name));
            free(play.Release); play.Release = xstrdup(t_safe(album->Release));
            play.AlbumKey = xstrdup(t_safe(album->Key));
            play.AlbumLastFM = xstrdup(t_safe(album->LastFM));
            play.AlbumLastFMChecked = album->LastFMChecked;
            play.ArtworkFile = xstrdup(t_safe(album->ArtworkFile));
            play.ArtworkSource = xstrdup(t_safe(album->ArtworkSource));
            play.ArtworkSourceURL = xstrdup(t_safe(album->ArtworkSourceURL));
        } else {
            AlbumRecord *ta = track->AlbumID && *track->AlbumID ? map_get(&cache->Albums, track->AlbumID) : NULL;
            if (ta) {
                play.Album = xstrdup(t_safe(ta->Name));
                free(play.Release); play.Release = xstrdup(t_safe(ta->Release));
                play.AlbumKey = xstrdup(t_safe(ta->Key));
                play.AlbumLastFM = xstrdup(t_safe(ta->LastFM));
                play.AlbumLastFMChecked = ta->LastFMChecked;
                play.ArtworkFile = xstrdup(t_safe(ta->ArtworkFile));
                play.ArtworkSource = xstrdup(t_safe(ta->ArtworkSource));
                play.ArtworkSourceURL = xstrdup(t_safe(ta->ArtworkSourceURL));
            } else {
                play.Album = xstrdup(t_safe(track->Name));
                play.AlbumKey = xstrdup(t_safe(track->Key));
            }
        }
        if (!play.Album) play.Album = xstrdup("");
        VEC_APPEND(cache->Plays, play);
    }
    musicStats_apply_youtube_cache(&cache->YouTube, &cache->Plays);
    cache->Known = *musicStats_known_from_cache(cache);
    file->Plays.count = 0;
    file->Artists = (StringMap){0};
    file->Albums = (StringMap){0};
    file->Tracks = (StringMap){0};
    file->Lyrics = (StringMap){0};
    file->YouTube = (StringMap){0};
    file->Genres = NULL;
    /* Move cache content into file. */
    *file = *cache;
    free(cache);
}

bool musicStats_cache_load(const char *path, MusicStatsDataCache **out, char **err)
{
    *out = musicStats_cache_new_empty();
    size_t len = 0;
    char *text = t_read_file(path, &len);
    if (!text) {
        if (err) *err = xfmt("open %s: %s", path, strerror(errno));
        return false;
    }
    char *jerr = NULL;
    JVal *root = json_parse(text, len, &jerr);
    if (!root) {
        if (err) *err = xfmt("decode JSON: %s", jerr ? jerr : "parse error");
        free(text);
        return false;
    }
    const char *schema = j_str(root, "schema");
    int version = (int)j_int(root, "version", 0);
    bool legacy = strcmp(schema, MUSICSTATS_LEGACY_DATA_CACHE_SCHEMA) == 0;
    bool schema_ok = strcmp(schema, MUSICSTATS_DATA_CACHE_SCHEMA) == 0 || legacy;
    if (!schema_ok || version != MUSICSTATS_DATA_CACHE_VERSION) {
        if (err) *err = xfmt("unsupported cache header %c%s%c v%d; expected %c%s%c or %c%s%c v%d (remove the old cache and run online once)",
                             '"', schema, '"', version, '"', MUSICSTATS_DATA_CACHE_SCHEMA, '"', '"', MUSICSTATS_LEGACY_DATA_CACHE_SCHEMA, '"', MUSICSTATS_DATA_CACHE_VERSION);
        json_free(root);
        free(text);
        return false;
    }
    MusicStatsDataCache *file = musicStats_cache_new_empty();
    file->Version = version;
    file->GeneratedAt = jtime(root, "generatedAt");
    parse_meta(j_get(root, "meta"), &file->Meta);

    const JVal *artists = j_get(root, "artists");
    for (size_t i = 0; i < j_len(artists); ++i) {
        const char *key = NULL; const JVal *v = j_field_at(artists, i, &key);
        ArtistRecord *a = parse_artist(v, key); if (a) map_set(&file->Artists, key, a);
    }
    const JVal *albums = j_get(root, "albums");
    for (size_t i = 0; i < j_len(albums); ++i) {
        const char *key = NULL; const JVal *v = j_field_at(albums, i, &key);
        AlbumRecord *a = parse_album(v, key); if (a) map_set(&file->Albums, key, a);
    }
    const JVal *tracks = j_get(root, "tracks");
    for (size_t i = 0; i < j_len(tracks); ++i) {
        const char *key = NULL; const JVal *v = j_field_at(tracks, i, &key);
        TrackRecord *t = parse_track(v, key); if (t) map_set(&file->Tracks, key, t);
    }
    musicStats_lyrics_load_map(j_get(root, "lyrics"), &file->Lyrics);
    const JVal *yt = j_get(root, "youtube");
    for (size_t i = 0; i < j_len(yt); ++i) {
        const char *key = NULL; const JVal *v = j_field_at(yt, i, &key);
        YtMeta *m = xcalloc(1, sizeof(YtMeta));
        *m = parse_yt_meta(v);
        TrackRecord *tr = map_get(&file->Tracks, key);
        const char *internal_key = tr && tr->Key && *tr->Key ? tr->Key : key;
        map_set(&file->YouTube, internal_key, m);
    }
    musicStats_genres_load(j_get(root, "genres"), &file->Genres);

    const JVal *plays = j_get(root, "plays");
    for (size_t i = 0; i < j_len(plays); ++i) {
        const JVal *o = j_at(plays, i);
        if (!o || o->type != J_OBJECT) continue;
        Play cp = {0};
        cp.TrackID = jd(o, "track");
        cp.AlbumID = jd(o, "album");
        cp.URI = jd(o, "uri");
        cp.Client = jd(o, "client");
        cp.Duration = j_num(o, "duration", 0);
        cp.Played = jtime(o, "played");
        VEC_APPEND(file->Plays, cp);
    }
    expand_cache(file);
    file->LegacySchema = legacy;
    json_free(root);
    free(text);
    *out = file;
    return true;
}

/* Save helpers */
static void js(Buffer *b, const char *s) { t_json_write_string(b, s ? s : ""); }
static void jkv_str(Buffer *b, const char *k, const char *v, bool comma) { js(b, k); buf_cstr(b, ": "); js(b, v); if (comma) buf_char(b, ','); }
static void jkv_int(Buffer *b, const char *k, long long v, bool comma) { js(b, k); buf_fmt(b, ": %lld", v); if (comma) buf_char(b, ','); }
static void jkv_bool(Buffer *b, const char *k, bool v, bool comma) { js(b, k); buf_cstr(b, v ? ": true" : ": false"); if (comma) buf_char(b, ','); }
static void jkv_num(Buffer *b, const char *k, double v, bool comma)
{
    js(b, k); buf_cstr(b, ": ");
    if (isnan(v) || isinf(v)) buf_cstr(b, "0");
    else {
        char tmp[64]; snprintf(tmp, sizeof(tmp), "%.15g", v);
        buf_cstr(b, tmp);
    }
    if (comma) buf_char(b, ',');
}

static bool str_nonempty(const char *s) { return s && *s; }

static void write_time_value(Buffer *b, Time t)
{
    if (!t.valid) { buf_cstr(b, "null"); return; }
    char *iso = t_go_iso(t);
    js(b, iso);
    free(iso);
}

static void jkv_time(Buffer *b, const char *k, Time t, bool comma)
{
    js(b, k); buf_cstr(b, ": ");
    write_time_value(b, t);
    if (comma) buf_char(b, ',');
}

static void write_meta(Buffer *b, const MusicStatsCacheMeta *m)
{
    buf_cstr(b, "{\n");
    int n = 0;
    #define SEP() do { if (n++) buf_cstr(b, ",\n"); t_json_indent(b, 2); } while (0)
    SEP(); jkv_str(b, "handle", t_safe(m->Handle), false);
    SEP(); jkv_str(b, "did", t_safe(m->DID), false);
    SEP(); jkv_str(b, "collection", t_safe(m->Collection), false);
    SEP(); jkv_str(b, "pds", t_safe(m->PDS), false);
    SEP(); jkv_str(b, "timezone", t_safe(m->TZ), false);
    SEP(); jkv_str(b, "statusCollection", t_safe(m->StatusCollection), false);
    SEP(); jkv_str(b, "statusRKey", t_safe(m->StatusRKey), false);
    SEP(); jkv_int(b, "recordCount", m->RecordCount, false);
    SEP(); jkv_int(b, "skippedRecords", m->Skipped, false);
    SEP(); jkv_int(b, "invalidDurations", m->InvalidDurations, false);
    SEP(); jkv_time(b, "syncedAt", m->SyncedAt, false);
    SEP(); buf_cstr(b, "\"toolkit\": {");
    jkv_str(b, "mode", t_safe(m->ToolkitMode), true);
    jkv_int(b, "imported", m->ToolkitImported, false);
    buf_char(b, '}');
    #undef SEP
    buf_cstr(b, "\n  }");
}

static void write_genre_record(Buffer *b, const GenreRecord *r)
{
    buf_cstr(b, "{");
    int n = 0;
    #define FSEP() do { if (n++) buf_cstr(b, ", "); } while (0)
    if (str_nonempty(r->Name)) { FSEP(); jkv_str(b, "name", r->Name, false); }
    if (r->Genres.count) {
        FSEP(); js(b, "genres"); buf_cstr(b, ": [");
        for (size_t i = 0; i < r->Genres.count; ++i) { if (i) buf_cstr(b, ", "); js(b, r->Genres.items[i]); }
        buf_char(b, ']');
    }
    if (str_nonempty(r->Source)) { FSEP(); jkv_str(b, "source", r->Source, false); }
    if (str_nonempty(r->SourceID)) { FSEP(); jkv_str(b, "sourceId", r->SourceID, false); }
    if (r->Missing) { FSEP(); jkv_bool(b, "missing", true, false); }
    if (r->CheckedAt.valid) { FSEP(); js(b, "checkedAt"); buf_cstr(b, ": "); char *iso = t_go_iso(r->CheckedAt); js(b, iso); free(iso); }
    #undef FSEP
    buf_char(b, '}');
}

static void write_genre_map(Buffer *b, const StringMap *m, int depth)
{
    size_t count = 0;
    char **keys = map_sorted_keys(m, &count);
    if (count == 0) { buf_cstr(b, "{}"); free(keys); return; }
    buf_cstr(b, "{\n");
    for (size_t i = 0; i < count; ++i) {
        t_json_indent(b, depth + 1); js(b, keys[i]); buf_cstr(b, ": ");
        write_genre_record(b, (GenreRecord *)map_get(m, keys[i]));
        if (i + 1 < count) buf_char(b, ',');
        buf_char(b, '\n');
    }
    t_json_indent(b, depth); buf_char(b, '}');
    free(keys);
}

/* Precomputed statistics */
static void write_overview_obj(Buffer *b, const Overview *o)
{
    buf_cstr(b, "{");
    int n = 0;
    #define FS() do { if (n++) buf_cstr(b, ", "); } while (0)
    FS(); jkv_int(b, "plays", o->Plays, false);
    FS(); jkv_num(b, "totalTime", o->TotalTime, false);
    FS(); jkv_int(b, "uniqueArtists", o->UniqueArtists, false);
    FS(); jkv_int(b, "uniqueTracks", o->UniqueTracks, false);
    FS(); jkv_int(b, "uniqueAlbums", o->UniqueAlbums, false);
    FS(); jkv_int(b, "daysTracked", o->DaysTracked, false);
    FS(); jkv_int(b, "activeDays", o->ActiveDays, false);
    FS(); jkv_num(b, "avgPlaysPerDay", o->AvgPlaysPerDay, false);
    FS(); jkv_num(b, "avgTimePerDay", o->AvgTimePerDay, false);
    FS(); jkv_num(b, "avgTrackLength", o->AvgTrackLength, false);
    FS(); jkv_num(b, "replayRate", o->ReplayRate, false);
    FS(); jkv_num(b, "top5ArtistShare", o->Top5ArtistShare, false);
    FS(); jkv_time(b, "firstPlay", o->FirstPlay, false);
    FS(); jkv_time(b, "lastPlay", o->LastPlay, false);
    #undef FS
    buf_char(b, '}');
}

static void write_kpis(Buffer *b, const KPIVec *v)
{
    buf_char(b, '[');
    for (size_t i = 0; i < v->count; ++i) {
        const KPI *k = &v->items[i];
        if (i) buf_cstr(b, ", ");
        buf_char(b, '{');
        int n = 0;
        #define FS() do { if (n++) buf_cstr(b, ", "); } while (0)
        FS(); jkv_str(b, "label", t_safe(k->Label), false);
        FS(); jkv_str(b, "value", t_safe(k->Value), false);
        FS(); jkv_str(b, "sub", t_safe(k->Sub), false);
        FS(); jkv_bool(b, "accent", k->Accent, false);
        FS(); jkv_bool(b, "small", k->Small, false);
        #undef FS
        buf_char(b, '}');
    }
    buf_char(b, ']');
}

static void write_highlights(Buffer *b, const HighlightVec *v)
{
    buf_char(b, '[');
    for (size_t i = 0; i < v->count; ++i) {
        const Highlight *h = &v->items[i];
        if (i) buf_cstr(b, ", ");
        buf_char(b, '{');
        int n = 0;
        #define FS() do { if (n++) buf_cstr(b, ", "); } while (0)
        FS(); jkv_str(b, "label", t_safe(h->Label), false);
        FS(); jkv_str(b, "value", t_safe(h->Value), false);
        FS(); jkv_str(b, "detail", t_safe(h->Detail), false);
        FS(); jkv_bool(b, "accent", h->Accent, false);
        #undef FS
        buf_char(b, '}');
    }
    buf_char(b, ']');
}

static void write_buckets(Buffer *b, const BucketVec *v)
{
    buf_char(b, '[');
    for (size_t i = 0; i < v->count; ++i) {
        const Bucket *x = &v->items[i];
        if (i) buf_cstr(b, ", ");
        buf_char(b, '{');
        int n = 0;
        #define FS() do { if (n++) buf_cstr(b, ", "); } while (0)
        FS(); jkv_str(b, "label", t_safe(x->Label), false);
        FS(); jkv_int(b, "plays", x->Plays, false);
        FS(); jkv_num(b, "time", x->Time, false);
        FS(); jkv_num(b, "share", x->Share, false);
        FS(); jkv_num(b, "bar", x->Bar, false);
        FS(); jkv_str(b, "title", t_safe(x->Title), false);
        #undef FS
        buf_char(b, '}');
    }
    buf_char(b, ']');
}

static void write_clients(Buffer *b, const ClientStatVec *v, bool segments)
{
    buf_char(b, '[');
    for (size_t i = 0; i < v->count; ++i) {
        const ClientStat *x = &v->items[i];
        if (i) buf_cstr(b, ", ");
        buf_char(b, '{');
        int n = 0;
        #define FS() do { if (n++) buf_cstr(b, ", "); } while (0)
        FS(); jkv_str(b, "name", t_safe(x->Name), false);
        FS(); jkv_int(b, "plays", x->Plays, false);
        FS(); jkv_num(b, "time", x->Time, false);
        FS(); jkv_num(b, "share", x->Share, false);
        FS(); jkv_int(b, "color", x->Color, false);
        if (segments) { FS(); jkv_bool(b, "segment", true, false); }
        #undef FS
        buf_char(b, '}');
    }
    buf_char(b, ']');
}

static void write_months(Buffer *b, const MonthStatVec *v)
{
    buf_char(b, '[');
    for (size_t i = 0; i < v->count; ++i) {
        const MonthStat *x = &v->items[i];
        if (i) buf_cstr(b, ", ");
        buf_char(b, '{');
        int n = 0;
        #define FS() do { if (n++) buf_cstr(b, ", "); } while (0)
        FS(); jkv_str(b, "label", t_safe(x->Label), false);
        FS(); jkv_int(b, "plays", x->Plays, false);
        FS(); jkv_num(b, "time", x->Time, false);
        FS(); jkv_int(b, "artistCount", x->Artists, false);
        FS(); jkv_int(b, "trackCount", x->Tracks, false);
        FS(); jkv_num(b, "bar", x->Bar, false);
        FS(); jkv_str(b, "title", t_safe(x->Title), false);
        #undef FS
        buf_char(b, '}');
    }
    buf_char(b, ']');
}

static void write_days(Buffer *b, const MusicStatsDayStatVec *v)
{
    buf_char(b, '[');
    for (size_t i = 0; i < v->count; ++i) {
        const MusicStatsDayStat *x = &v->items[i];
        if (i) buf_cstr(b, ", ");
        buf_char(b, '{');
        int n = 0;
        #define FS() do { if (n++) buf_cstr(b, ", "); } while (0)
        char *day = t_date_key(x->Date);
        FS(); jkv_str(b, "date", day, false); free(day);
        FS(); jkv_int(b, "plays", x->Plays, false);
        FS(); jkv_num(b, "time", x->Time, false);
        FS(); jkv_int(b, "artistCount", x->Artists, false);
        FS(); jkv_int(b, "trackCount", x->Tracks, false);
        FS(); jkv_int(b, "newArtistCount", x->NewArtists, false);
        FS(); jkv_int(b, "newTrackCount", x->NewTracks, false);
        FS(); jkv_time(b, "first", x->First, false);
        FS(); jkv_time(b, "last", x->Last, false);
        FS(); jkv_int(b, "level", x->Level, false);
        FS(); jkv_str(b, "title", t_safe(x->Title), false);
        #undef FS
        buf_char(b, '}');
    }
    buf_char(b, ']');
}

static void write_heatmap(Buffer *b, const MusicStatsHeatYearVec *v)
{
    buf_char(b, '[');
    for (size_t i = 0; i < v->count; ++i) {
        const MusicStatsHeatYear *y = &v->items[i];
        if (i) buf_cstr(b, ", ");
        buf_char(b, '{');
        int n = 0;
        #define FS() do { if (n++) buf_cstr(b, ", "); } while (0)
        FS(); jkv_int(b, "year", y->Year, false);
        FS(); jkv_int(b, "weeks", y->Weeks, false);
        FS(); jkv_int(b, "plays", y->Plays, false);
        FS(); jkv_int(b, "activeDays", y->Active, false);
        FS(); jkv_bool(b, "isDefault", y->Default, false);
        FS(); js(b, "cells"); buf_cstr(b, ": [");
        for (size_t j = 0; j < y->Cells.count; ++j) {
            const MusicStatsHeatCell *c = &y->Cells.items[j];
            if (j) buf_cstr(b, ", ");
            if (c->Empty) { buf_cstr(b, "null"); continue; }
            buf_char(b, '{');
            int m = 0;
            #define CS() do { if (m++) buf_cstr(b, ", "); } while (0)
            CS(); jkv_str(b, "date", t_safe(c->Date), false);
            CS(); jkv_int(b, "day", c->Day, false);
            CS(); jkv_int(b, "plays", c->Plays, false);
            CS(); jkv_num(b, "time", c->Time, false);
            CS(); jkv_int(b, "level", c->Level, false);
            CS(); jkv_str(b, "title", t_safe(c->Title), false);
            #undef CS
            buf_char(b, '}');
        }
        buf_char(b, ']');
        #undef FS
        buf_char(b, '}');
    }
    buf_char(b, ']');
}

static void write_repeats(Buffer *b, const RepeatStatVec *v)
{
    buf_char(b, '[');
    for (size_t i = 0; i < v->count; ++i) {
        const RepeatStat *x = &v->items[i];
        if (i) buf_cstr(b, ", ");
        buf_char(b, '{');
        int n = 0;
        #define FS() do { if (n++) buf_cstr(b, ", "); } while (0)
        char *tid = t_track_cache_id(x->Key);
        FS(); jkv_str(b, "track", tid, false); free(tid);
        FS(); jkv_int(b, "plays", x->Plays, false);
        FS(); jkv_num(b, "time", x->Time, false);
        FS(); jkv_int(b, "dayCount", x->Days, false);
        FS(); jkv_int(b, "repeatDays", x->RepeatDays, false);
        FS(); jkv_int(b, "repeatPlays", x->RepeatPlays, false);
        FS(); jkv_int(b, "bestDayPlays", x->BestDayPlays, false);
        FS(); jkv_time(b, "first", x->First, false);
        FS(); jkv_time(b, "last", x->Last, false);
        FS(); jkv_time(b, "bestDay", x->BestDay, false);
        FS(); jkv_num(b, "bar", x->Bar, false);
        #undef FS
        buf_char(b, '}');
    }
    buf_char(b, ']');
}

static void write_stats(Buffer *b, const MusicStatsPageData *p)
{
    buf_cstr(b, "{\n    \"overview\": "); write_overview_obj(b, &p->Overview);
    buf_cstr(b, ",\n    \"kpis\": "); write_kpis(b, &p->KPIs);
    buf_cstr(b, ",\n    \"rankings\": {\n      \"artists\": [");
    for (size_t i = 0; i < p->AllArtists.count; ++i) {
        if (i) buf_cstr(b, ", ");
        char *id = t_artist_cache_id(p->AllArtists.items[i].Name);
        js(b, id); free(id);
    }
    buf_cstr(b, "],\n      \"albums\": [");
    for (size_t i = 0; i < p->AllAlbums.count; ++i) {
        if (i) buf_cstr(b, ", ");
        char *id = t_album_cache_id(p->AllAlbums.items[i].Key);
        js(b, id); free(id);
    }
    buf_cstr(b, "],\n      \"tracks\": [");
    for (size_t i = 0; i < p->AllTracks.count; ++i) {
        if (i) buf_cstr(b, ", ");
        char *id = t_track_cache_id(p->AllTracks.items[i].Key);
        js(b, id); free(id);
    }
    buf_cstr(b, "]\n    }");
    buf_cstr(b, ",\n    \"repeats\": "); write_repeats(b, &p->AllRepeats);
    buf_cstr(b, ",\n    \"repeatPlays\": "); buf_fmt(b, "%d", p->RepeatPlays);
    buf_cstr(b, ",\n    \"days\": "); write_days(b, &p->Days);
    buf_cstr(b, ",\n    \"heatmap\": "); write_heatmap(b, &p->HeatYears);
    buf_cstr(b, ",\n    \"weekdays\": "); write_buckets(b, &p->Weekdays);
    buf_cstr(b, ",\n    \"hours\": "); write_buckets(b, &p->Hours);
    buf_cstr(b, ",\n    \"months\": "); write_months(b, &p->Months);
    buf_cstr(b, ",\n    \"durations\": "); write_buckets(b, &p->Durations);
    buf_cstr(b, ",\n    \"clients\": "); write_clients(b, &p->Clients, false);
    buf_cstr(b, ",\n    \"clientSegments\": "); write_clients(b, &p->ClientSegments, true);
    buf_cstr(b, ",\n    \"highlights\": "); write_highlights(b, &p->Highlights);
    buf_cstr(b, "\n  }");
}

bool musicStats_cache_save(const char *path, MusicStatsDataCache *c, char **err)
{
    Time generatedAt = c->GeneratedAt;
    if (!generatedAt.valid) generatedAt = c->Meta.SyncedAt;
    if (!generatedAt.valid) generatedAt = t_now_time();
    MusicStatsPageData *sp = NULL;
    if (c->Plays.count) {
        if (str_nonempty(c->Meta.TZ)) tz_set_location(c->Meta.TZ, NULL);
        PageMeta pm = {0};
        pm.Handle = c->Meta.Handle;
        pm.DID = c->Meta.DID;
        pm.Collection = c->Meta.Collection;
        pm.PDS = c->Meta.PDS;
        pm.TZLabel = c->Meta.TZ;
        pm.GeneratedAt = generatedAt;
        pm.RecordCount = c->Meta.RecordCount;
        pm.Skipped = c->Meta.Skipped;
        pm.InvalidDurations = c->Meta.InvalidDurations;
        pm.StatusCollection = c->Meta.StatusCollection;
        pm.StatusRKey = c->Meta.StatusRKey;
        sp = musicStats_build_page(&c->Plays, &pm, 0, 0, false, "stats");
    }
    StringMap artistStats = {0}, albumStats = {0}, trackStats = {0};
    StringMap artistRank = {0}, albumRank = {0}, trackRank = {0};
    if (sp) {
        for (size_t i = 0; i < sp->AllArtists.count; ++i) {
            char *id = t_artist_cache_id(sp->AllArtists.items[i].Name);
            map_set(&artistStats, id, &sp->AllArtists.items[i]);
            map_set_int(&artistRank, id, (long long)i + 1);
            free(id);
        }
        for (size_t i = 0; i < sp->AllAlbums.count; ++i) {
            char *id = t_album_cache_id(sp->AllAlbums.items[i].Key);
            map_set(&albumStats, id, &sp->AllAlbums.items[i]);
            map_set_int(&albumRank, id, (long long)i + 1);
            free(id);
        }
        for (size_t i = 0; i < sp->AllTracks.count; ++i) {
            char *id = t_track_cache_id(sp->AllTracks.items[i].Key);
            map_set(&trackStats, id, &sp->AllTracks.items[i]);
            map_set_int(&trackRank, id, (long long)i + 1);
            free(id);
        }
    }

    Buffer b = {0};
    buf_cstr(&b, "{\n  \"schema\": "); js(&b, MUSICSTATS_DATA_CACHE_SCHEMA);
    buf_fmt(&b, ",\n  \"version\": %d,\n  \"generatedAt\": ", MUSICSTATS_DATA_CACHE_VERSION);
    write_time_value(&b, generatedAt);
    buf_cstr(&b, ",\n  \"meta\": "); write_meta(&b, &c->Meta); buf_cstr(&b, ",\n");
    buf_cstr(&b, "  \"stats\": ");
    if (sp) write_stats(&b, sp);
    else {
        MusicStatsPageData empty = {0};
        write_stats(&b, &empty);
    }
    buf_cstr(&b, ",\n");

    /* artists */
    buf_cstr(&b, "  \"artists\": {\n");
    size_t count = 0; char **keys = map_sorted_keys(&c->Artists, &count);
    for (size_t i = 0; i < count; ++i) {
        ArtistRecord *a = map_get(&c->Artists, keys[i]);
        t_json_indent(&b, 2); js(&b, keys[i]); buf_cstr(&b, ": {");
        int n = 0;
        #define FS() do { if (n++) buf_cstr(&b, ", "); } while (0)
        FS(); jkv_str(&b, "name", t_safe(a->Name), false);
        if (str_nonempty(a->LastFM)) { FS(); jkv_str(&b, "url", a->LastFM, false); }
        if (a->LastFMChecked) { FS(); jkv_bool(&b, "urlChecked", true, false); }
        if (sp) {
            ArtistStat *st = map_get(&artistStats, keys[i]);
            if (st) {
                long long rank = 0; map_get_int(&artistRank, keys[i], &rank);
                FS(); jkv_int(&b, "plays", st->Plays, false);
                FS(); jkv_num(&b, "time", st->Time, false);
                FS(); jkv_int(&b, "trackCount", st->Tracks, false);
                FS(); jkv_int(&b, "albumCount", st->Albums, false);
                FS(); jkv_num(&b, "share", st->Share, false);
                FS(); jkv_num(&b, "timeShare", st->TimeShare, false);
                FS(); jkv_num(&b, "bar", st->Bar, false);
                FS(); jkv_int(&b, "rank", rank, false);
            }
        }
        #undef FS
        buf_cstr(&b, "}");
        if (i + 1 < count) buf_char(&b, ',');
        buf_char(&b, '\n');
    }
    free(keys); buf_cstr(&b, "  },\n");

    buf_cstr(&b, "  \"albums\": {\n");
    keys = map_sorted_keys(&c->Albums, &count);
    for (size_t i = 0; i < count; ++i) {
        AlbumRecord *a = map_get(&c->Albums, keys[i]);
        t_json_indent(&b, 2); js(&b, keys[i]); buf_cstr(&b, ": {");
        int n = 0;
        #define FS() do { if (n++) buf_cstr(&b, ", "); } while (0)
        FS(); jkv_str(&b, "name", t_safe(a->Name), false);
        FS(); jkv_str(&b, "artistCredit", t_safe(a->ArtistCredit), false);
        FS(); jkv_str(&b, "artistName", t_safe(a->ArtistName), false);
        if (str_nonempty(a->Release)) { FS(); jkv_str(&b, "release", a->Release, false); }
        if (str_nonempty(a->LastFM)) { FS(); jkv_str(&b, "url", a->LastFM, false); }
        if (a->LastFMChecked) { FS(); jkv_bool(&b, "urlChecked", true, false); }
        if (str_nonempty(a->ArtworkFile) || str_nonempty(a->ArtworkSource) || str_nonempty(a->ArtworkSourceURL)) {
            FS(); js(&b, "artwork"); buf_cstr(&b, ": {");
            int m = 0;
            if (str_nonempty(a->ArtworkFile)) { if (m++) buf_cstr(&b, ", "); jkv_str(&b, "file", a->ArtworkFile, false); }
            if (str_nonempty(a->ArtworkSource)) { if (m++) buf_cstr(&b, ", "); jkv_str(&b, "source", a->ArtworkSource, false); }
            if (str_nonempty(a->ArtworkSourceURL)) { if (m++) buf_cstr(&b, ", "); jkv_str(&b, "sourceUrl", a->ArtworkSourceURL, false); }
            buf_char(&b, '}');
        }
        if (sp) {
            AlbumStat *st = map_get(&albumStats, keys[i]);
            if (st) {
                long long rank = 0; map_get_int(&albumRank, keys[i], &rank);
                FS(); jkv_int(&b, "plays", st->Plays, false);
                FS(); jkv_num(&b, "time", st->Time, false);
                FS(); jkv_int(&b, "trackCount", st->Tracks, false);
                FS(); jkv_num(&b, "share", st->Share, false);
                FS(); jkv_num(&b, "timeShare", st->TimeShare, false);
                FS(); jkv_num(&b, "bar", st->Bar, false);
                FS(); jkv_int(&b, "rank", rank, false);
            }
        }
        #undef FS
        buf_cstr(&b, "}");
        if (i + 1 < count) buf_char(&b, ',');
        buf_char(&b, '\n');
    }
    free(keys); buf_cstr(&b, "  },\n");

    buf_cstr(&b, "  \"tracks\": {\n");
    keys = map_sorted_keys(&c->Tracks, &count);
    for (size_t i = 0; i < count; ++i) {
        TrackRecord *t = map_get(&c->Tracks, keys[i]);
        t_json_indent(&b, 2); js(&b, keys[i]); buf_cstr(&b, ": {");
        int n = 0;
        #define FS() do { if (n++) buf_cstr(&b, ", "); } while (0)
        FS(); jkv_str(&b, "name", t_safe(t->Name), false);
        FS(); jkv_str(&b, "artistCredit", t_safe(t->ArtistCredit), false);
        FS(); jkv_str(&b, "artistName", t_safe(t->ArtistName), false);
        if (str_nonempty(t->Release)) { FS(); jkv_str(&b, "release", t->Release, false); }
        FS(); jkv_str(&b, "album", t_safe(t->AlbumID), false);
        if (t->ArtistIDs.count) {
            FS(); js(&b, "artists"); buf_cstr(&b, ": [");
            for (size_t j = 0; j < t->ArtistIDs.count; ++j) { if (j) buf_cstr(&b, ", "); js(&b, t->ArtistIDs.items[j]); }
            buf_char(&b, ']');
        }
        if (str_nonempty(t->LastFM)) { FS(); jkv_str(&b, "url", t->LastFM, false); }
        if (t->LastFMChecked) { FS(); jkv_bool(&b, "urlChecked", true, false); }
        if (str_nonempty(t->Source)) { FS(); jkv_str(&b, "source", t->Source, false); }
        if (str_nonempty(t->SourceURL)) { FS(); jkv_str(&b, "sourceUrl", t->SourceURL, false); }
        if (sp) {
            TrackStat *st = map_get(&trackStats, keys[i]);
            if (st) {
                long long rank = 0; map_get_int(&trackRank, keys[i], &rank);
                FS(); jkv_int(&b, "plays", st->Plays, false);
                FS(); jkv_num(&b, "time", st->Time, false);
                FS(); jkv_time(&b, "first", st->First, false);
                FS(); jkv_time(&b, "last", st->Last, false);
                FS(); jkv_num(&b, "share", st->Share, false);
                FS(); jkv_num(&b, "timeShare", st->TimeShare, false);
                FS(); jkv_num(&b, "bar", st->Bar, false);
                FS(); jkv_int(&b, "rank", rank, false);
            }
        }
        #undef FS
        buf_cstr(&b, "}");
        if (i + 1 < count) buf_char(&b, ',');
        buf_char(&b, '\n');
    }
    free(keys); buf_cstr(&b, "  },\n");

    buf_cstr(&b, "  \"plays\": [");
    for (size_t i = 0; i < c->Plays.count; ++i) {
        Play *p = &c->Plays.items[i];
        buf_cstr(&b, i ? ",\n    {" : "\n    {");
        int n = 0;
        #define FS() do { if (n++) buf_cstr(&b, ", "); } while (0)
        FS(); jkv_str(&b, "uri", t_safe(p->URI), false);
        char *tid = t_track_cache_id(p->TrackKey); FS(); jkv_str(&b, "track", tid, false); free(tid);
        if (str_nonempty(p->AlbumKey)) { char *aid = t_album_cache_id(p->AlbumKey); FS(); jkv_str(&b, "album", aid, false); free(aid); }
        if (p->Duration > 0) {
            FS();
            if (p->Duration == (double)(long long)p->Duration) jkv_int(&b, "duration", (long long)p->Duration, false);
            else jkv_num(&b, "duration", p->Duration, false);
        }
        FS(); jkv_time(&b, "played", p->Played, false);
        if (str_nonempty(p->Client)) { FS(); jkv_str(&b, "client", p->Client, false); }
        #undef FS
        buf_char(&b, '}');
    }
    buf_cstr(&b, "\n  ],\n");

    buf_cstr(&b, "  \"lyrics\": {");
    keys = map_sorted_keys(&c->Lyrics, &count);
    for (size_t i = 0; i < count; ++i) {
        LyricsRecord *r = map_get(&c->Lyrics, keys[i]);
        buf_cstr(&b, i ? ",\n    " : "\n    ");
        js(&b, keys[i]); buf_cstr(&b, ": {");
        int n = 0;
        #define FS() do { if (n++) buf_cstr(&b, ", "); } while (0)
        if (str_nonempty(r->Track)) { FS(); jkv_str(&b, "track", r->Track, false); }
        if (str_nonempty(r->Artist)) { FS(); jkv_str(&b, "artist", r->Artist, false); }
        if (str_nonempty(r->Album)) { FS(); jkv_str(&b, "album", r->Album, false); }
        if (r->Lines.count) {
            FS(); js(&b, "lines"); buf_cstr(&b, ": [");
            for (size_t j = 0; j < r->Lines.count; ++j) { if (j) buf_cstr(&b, ", "); js(&b, r->Lines.items[j]); }
            buf_char(&b, ']');
        }
        if (str_nonempty(r->Source)) { FS(); jkv_str(&b, "source", r->Source, false); }
        if (str_nonempty(r->SourceID)) { FS(); jkv_str(&b, "sourceId", r->SourceID, false); }
        if (r->Missing) { FS(); jkv_bool(&b, "missing", true, false); }
        if (r->CheckedAt.valid) { FS(); jkv_time(&b, "checkedAt", r->CheckedAt, false); }
        if (n == 0) { js(&b, "track"); buf_cstr(&b, ": \"\""); }
        #undef FS
        buf_char(&b, '}');
    }
    free(keys);
    buf_cstr(&b, count ? "\n  },\n" : "},\n");

    buf_cstr(&b, "  \"youtube\": {");
    keys = map_sorted_keys(&c->YouTube, &count);
    for (size_t i = 0; i < count; ++i) {
        YtMeta *m = map_get(&c->YouTube, keys[i]);
        buf_cstr(&b, i ? ",\n    " : "\n    ");
        char *tid = t_track_cache_id(keys[i]);
        js(&b, tid); buf_cstr(&b, ": {");
        free(tid);
        int n = 0;
        #define FS() do { if (n++) buf_cstr(&b, ", "); } while (0)
        if (str_nonempty(m->URL)) { FS(); jkv_str(&b, "url", m->URL, false); }
        if (str_nonempty(m->Thumb)) { FS(); jkv_str(&b, "thumbnail", m->Thumb, false); }
        if (m->Duration) { FS(); jkv_num(&b, "duration", m->Duration, false); }
        if (str_nonempty(m->ID)) { FS(); jkv_str(&b, "id", m->ID, false); }
        if (m->Missing) { FS(); jkv_bool(&b, "missing", true, false); }
        if (str_nonempty(m->Error)) { FS(); jkv_str(&b, "error", m->Error, false); }
        if (m->CheckedAt.valid) { FS(); jkv_time(&b, "checkedAt", m->CheckedAt, false); }
        #undef FS
        buf_char(&b, '}');
    }
    free(keys);
    buf_cstr(&b, count ? "\n  },\n" : "},\n");

    buf_cstr(&b, "  \"genres\": {\n");
    buf_cstr(&b, "    \"artists\": "); write_genre_map(&b, &c->Genres->Artists, 2); buf_cstr(&b, ",\n");
    buf_cstr(&b, "    \"albums\": "); write_genre_map(&b, &c->Genres->Albums, 2); buf_cstr(&b, ",\n");
    buf_cstr(&b, "    \"tracks\": "); write_genre_map(&b, &c->Genres->Tracks, 2); buf_cstr(&b, "\n  }\n}\n");

    char *werr = NULL;
    bool ok = t_write_atomic(path, b.data, b.len, &werr);
    if (!ok && err) *err = werr;
    free(b.data);
    return ok;
}

/* Artwork .cache.json */
bool musicStats_artwork_cache_load(const char *dir, StringMap *entries, char **err)
{
    char *path = xfmt("%s/.cache.json", dir);
    size_t len = 0;
    char *text = t_read_file(path, &len);
    free(path);
    if (!text) return true;
    char *jerr = NULL;
    JVal *root = json_parse(text, len, &jerr);
    if (!root) { free(text); if (err) *err = xstrdup(jerr ? jerr : "parse error"); return false; }
    if ((int)j_int(root, "version", 0) != 1) { json_free(root); free(text); return true; }
    const JVal *obj = j_get(root, "entries");
    for (size_t i = 0; i < j_len(obj); ++i) {
        const char *key = NULL; const JVal *v = j_field_at(obj, i, &key);
        if (!v || v->type != J_OBJECT) continue;
        ArtworkEntry *e = xcalloc(1, sizeof(ArtworkEntry));
        e->File = jd(v, "file");
        e->Source = jd(v, "source");
        e->SourceURL = jd(v, "source_url");
        e->Missing = j_bool(v, "missing", false);
        e->CheckedAt = jtime(v, "checked_at");
        map_set(entries, key, e);
    }
    json_free(root);
    free(text);
    return true;
}

bool musicStats_artwork_cache_save(const char *dir, const StringMap *entries, char **err)
{
    Buffer b = {0};
    buf_cstr(&b, "{\n  \"version\": 1,\n  \"entries\": {");
    size_t count = 0; char **keys = map_sorted_keys(entries, &count);
    for (size_t i = 0; i < count; ++i) {
        ArtworkEntry *e = map_get(entries, keys[i]);
        buf_cstr(&b, i ? ",\n    " : "\n    ");
        js(&b, keys[i]); buf_cstr(&b, ": {");
        int n = 0;
        #define FS() do { if (n++) buf_cstr(&b, ", "); } while (0)
        if (str_nonempty(e->File)) { FS(); jkv_str(&b, "file", e->File, false); }
        if (str_nonempty(e->Source)) { FS(); jkv_str(&b, "source", e->Source, false); }
        if (str_nonempty(e->SourceURL)) { FS(); jkv_str(&b, "source_url", e->SourceURL, false); }
        if (e->Missing) { FS(); jkv_bool(&b, "missing", true, false); }
        if (e->CheckedAt.valid) { FS(); js(&b, "checked_at"); buf_cstr(&b, ": "); char *iso = t_go_iso(e->CheckedAt); js(&b, iso); free(iso); }
        #undef FS
        buf_char(&b, '}');
    }
    free(keys);
    buf_cstr(&b, count ? "\n  }\n}\n" : "}\n}\n");
    char *path = xfmt("%s/.cache.json", dir);
    bool ok = t_write_atomic(path, b.data, b.len, err);
    free(path); free(b.data);
    return ok;
}

/* Build cache and merges */
static void apply_artist_link(ArtistRecord *rec, StringMap *links, StringMap *known)
{
    if (!links && !known) return;
    if (links) {
        char *k = t_lastfm_artist_key(rec->Name);
        const char *u = map_get_cstr(links, k);
        free(k);
        if (u && *u) { free(rec->LastFM); rec->LastFM = xstrdup(u); rec->LastFMChecked = true; return; }
    }
    if (known) {
        char *u = t_lastfm_artist_url(rec->Name);
        if (map_has(known, u)) { free(rec->LastFM); rec->LastFM = xstrdup(""); rec->LastFMChecked = true; }
        free(u);
    }
}

static void apply_album_link(AlbumRecord *rec, StringMap *links, StringMap *known)
{
    if (!links && !known) return;
    if (links) {
        char *k = t_lastfm_album_key(rec->ArtistCredit, rec->Release);
        const char *u = map_get_cstr(links, k);
        free(k);
        if (u && *u) { free(rec->LastFM); rec->LastFM = xstrdup(u); rec->LastFMChecked = true; return; }
    }
    if (known && rec->Release && *rec->Release) {
        char *u = t_lastfm_album_url(rec->ArtistName, rec->Release);
        if (map_has(known, u)) { free(rec->LastFM); rec->LastFM = xstrdup(""); rec->LastFMChecked = true; }
        free(u);
    }
}

static void apply_track_link(TrackRecord *rec, StringMap *links, StringMap *known)
{
    if (!links && !known) return;
    if (links) {
        char *k = t_lastfm_track_key(rec->ArtistCredit, rec->Release, rec->Name);
        const char *u = map_get_cstr(links, k);
        free(k);
        if (u && *u) { free(rec->LastFM); rec->LastFM = xstrdup(u); rec->LastFMChecked = true; return; }
    }
    if (known) {
        char *u = t_lastfm_track_url(rec->ArtistName, rec->Release, rec->Name);
        if (map_has(known, u)) { free(rec->LastFM); rec->LastFM = xstrdup(""); rec->LastFMChecked = true; }
        free(u);
    }
}

static void apply_album_artwork(AlbumRecord *rec, StringMap *artwork, Play *p)
{
    if (artwork) {
        ArtworkEntry *e = map_get(artwork, rec->Key);
        if (e && str_nonempty(e->File)) {
            free(rec->ArtworkFile); rec->ArtworkFile = xstrdup(e->File);
            free(rec->ArtworkSource); rec->ArtworkSource = xstrdup(t_safe(e->Source));
            free(rec->ArtworkSourceURL); rec->ArtworkSourceURL = xstrdup(t_safe(e->SourceURL));
        } else {
            free(rec->ArtworkFile); rec->ArtworkFile = xstrdup("");
            free(rec->ArtworkSource); rec->ArtworkSource = xstrdup("");
            free(rec->ArtworkSourceURL); rec->ArtworkSourceURL = xstrdup("");
        }
        return;
    }
    if (!str_nonempty(rec->ArtworkFile) && str_nonempty(p->ArtworkFile)) {
        free(rec->ArtworkFile); rec->ArtworkFile = xstrdup(p->ArtworkFile);
        free(rec->ArtworkSource); rec->ArtworkSource = xstrdup(t_safe(p->ArtworkSource));
        free(rec->ArtworkSourceURL); rec->ArtworkSourceURL = xstrdup(t_safe(p->ArtworkSourceURL));
    }
}

MusicStatsDataCache *musicStats_cache_build(MusicStatsCacheMeta meta, PlayVec *plays, StringMap *links, StringMap *known,
                            StringMap *artwork, MusicStatsDataCache *old)
{
    MusicStatsDataCache *out = musicStats_cache_new_empty();
    out->Meta = meta;
    out->Plays = *plays;
    if (old) {
        out->YouTube = old->YouTube;
        out->Genres = musicStats_genre_clone(old->Genres);
    }
    musicStats_apply_youtube_cache(&out->YouTube, &out->Plays);
    for (size_t pi = 0; pi < plays->count; ++pi) {
        Play *p = &plays->items[pi];
        const char *firstArtist = p->ArtistCredit;
        if (p->ArtistNames.count > 0) firstArtist = p->ArtistNames.items[0];
        StrVec artist_ids = {0};
        for (size_t i = 0; i < p->ArtistNames.count; ++i) {
            char *id = t_artist_cache_id(p->ArtistNames.items[i]);
            VEC_APPEND(artist_ids, id);
            ArtistRecord *rec = map_get(&out->Artists, id);
            if (!rec) {
                rec = xcalloc(1, sizeof(ArtistRecord));
                rec->ID = xstrdup(id);
                rec->Name = xstrdup(p->ArtistNames.items[i]);
                rec->LastFM = xstrdup("");
                if (old) {
                    ArtistRecord *prev = map_get(&old->Artists, id);
                    if (prev) { free(rec->LastFM); rec->LastFM = xstrdup(t_safe(prev->LastFM)); rec->LastFMChecked = prev->LastFMChecked; }
                    else if (i == 0) { rec->LastFM = xstrdup(t_safe(p->ArtistLastFM)); rec->LastFMChecked = p->ArtistLastFMChecked; }
                } else if (i == 0) { rec->LastFM = xstrdup(t_safe(p->ArtistLastFM)); rec->LastFMChecked = p->ArtistLastFMChecked; }
                map_set(&out->Artists, id, rec);
            }
            apply_artist_link(rec, links, known);
        }
        char *album_id = t_album_cache_id(p->AlbumKey);
        AlbumRecord *album = map_get(&out->Albums, album_id);
        if (!album) {
            album = xcalloc(1, sizeof(AlbumRecord));
            album->ID = xstrdup(album_id);
            album->Key = xstrdup(t_safe(p->AlbumKey));
            album->Name = xstrdup(t_safe(p->Album));
            album->ArtistCredit = xstrdup(t_safe(p->ArtistCredit));
            album->ArtistName = xstrdup(t_safe(firstArtist));
            album->Release = xstrdup(t_safe(p->Release));
            album->LastFM = xstrdup("");
            album->ArtworkFile = xstrdup(""); album->ArtworkSource = xstrdup(""); album->ArtworkSourceURL = xstrdup("");
            AlbumRecord *prev = old ? map_get(&old->Albums, album_id) : NULL;
            if (prev) {
                album->LastFM = xstrdup(t_safe(prev->LastFM)); album->LastFMChecked = prev->LastFMChecked;
                album->ArtworkFile = xstrdup(t_safe(prev->ArtworkFile)); album->ArtworkSource = xstrdup(t_safe(prev->ArtworkSource)); album->ArtworkSourceURL = xstrdup(t_safe(prev->ArtworkSourceURL));
            } else {
                album->LastFM = xstrdup(t_safe(p->AlbumLastFM)); album->LastFMChecked = p->AlbumLastFMChecked;
                album->ArtworkFile = xstrdup(t_safe(p->ArtworkFile)); album->ArtworkSource = xstrdup(t_safe(p->ArtworkSource)); album->ArtworkSourceURL = xstrdup(t_safe(p->ArtworkSourceURL));
            }
            map_set(&out->Albums, album_id, album);
        }
        apply_album_link(album, links, known);
        apply_album_artwork(album, artwork, p);

        char *track_id = t_track_cache_id(p->TrackKey);
        TrackRecord *track = map_get(&out->Tracks, track_id);
        if (!track) {
            track = xcalloc(1, sizeof(TrackRecord));
            track->ID = xstrdup(track_id);
            track->Key = xstrdup(t_safe(p->TrackKey));
            track->Name = xstrdup(t_safe(p->Track));
            track->ArtistCredit = xstrdup(t_safe(p->ArtistCredit));
            track->ArtistName = xstrdup(t_safe(firstArtist));
            track->Release = xstrdup(t_safe(p->Release));
            track->AlbumID = xstrdup(album_id);
            track->ArtistIDs = artist_ids;
            track->Source = xstrdup(t_safe(p->Source));
            track->SourceURL = xstrdup(t_safe(p->SourceURL));
            track->LastFM = xstrdup("");
            TrackRecord *prev = old ? map_get(&old->Tracks, track_id) : NULL;
            if (prev) {
                track->LastFM = xstrdup(t_safe(prev->LastFM)); track->LastFMChecked = prev->LastFMChecked;
                if (!str_nonempty(track->Source)) { free(track->Source); track->Source = xstrdup(t_safe(prev->Source)); }
                if (!str_nonempty(track->SourceURL)) { free(track->SourceURL); track->SourceURL = xstrdup(t_safe(prev->SourceURL)); }
            } else {
                track->LastFM = xstrdup(t_safe(p->TrackLastFM)); track->LastFMChecked = p->TrackLastFMChecked;
            }
            map_set(&out->Tracks, track_id, track);
        } else {
            if (!str_nonempty(track->Source) && str_nonempty(p->Source)) { free(track->Source); track->Source = xstrdup(p->Source); }
            if (!str_nonempty(track->SourceURL) && str_nonempty(p->SourceURL)) { free(track->SourceURL); track->SourceURL = xstrdup(p->SourceURL); }
            free(artist_ids.items);
        }
        apply_track_link(track, links, known);
        free(track_id);
        free(album_id);
    }
    // p->Track etc are left as-is; metadata on plays is updated by caller on save. Keep LastFM fields on plays? expand does not need them.
    out->Known = *musicStats_known_from_cache(out);
    return out;
}

void musicStats_merge_cached_metadata(PlayVec *plays, const PlayVec *cached)
{
    if (!cached || cached->count == 0) return;
    StringMap byArtist = {0}, byAlbum = {0}, byTrack = {0};
    for (size_t i = 0; i < cached->count; ++i) {
        Play *p = &cached->items[i];
        if (p->ArtistNames.count > 0) {
            char *low = t_lower(p->ArtistNames.items[0]);
            map_set(&byArtist, low, p); free(low);
        }
        if (str_nonempty(p->AlbumKey)) map_set(&byAlbum, p->AlbumKey, p);
        if (str_nonempty(p->TrackKey)) map_set(&byTrack, p->TrackKey, p);
    }
    for (size_t i = 0; i < plays->count; ++i) {
        Play *p = &plays->items[i];
        if (p->ArtistNames.count > 0) {
            char *low = t_lower(p->ArtistNames.items[0]);
            Play *old = map_get(&byArtist, low);
            free(low);
            if (old) {
                if (!str_nonempty(p->ArtistLastFM) && str_nonempty(old->ArtistLastFM)) { free(p->ArtistLastFM); p->ArtistLastFM = xstrdup(old->ArtistLastFM); }
                if (!p->ArtistLastFMChecked) p->ArtistLastFMChecked = old->ArtistLastFMChecked;
            }
        }
        Play *old = map_get(&byAlbum, t_safe(p->AlbumKey));
        if (old) {
            if (!str_nonempty(p->AlbumLastFM) && str_nonempty(old->AlbumLastFM)) { free(p->AlbumLastFM); p->AlbumLastFM = xstrdup(old->AlbumLastFM); }
            if (!p->AlbumLastFMChecked) p->AlbumLastFMChecked = old->AlbumLastFMChecked;
            if (!str_nonempty(p->ArtworkFile)) { free(p->ArtworkFile); p->ArtworkFile = xstrdup(t_safe(old->ArtworkFile)); }
            if (!str_nonempty(p->ArtworkSource)) { free(p->ArtworkSource); p->ArtworkSource = xstrdup(t_safe(old->ArtworkSource)); }
            if (!str_nonempty(p->ArtworkSourceURL)) { free(p->ArtworkSourceURL); p->ArtworkSourceURL = xstrdup(t_safe(old->ArtworkSourceURL)); }
        }
        old = map_get(&byTrack, t_safe(p->TrackKey));
        if (old) {
            if (!str_nonempty(p->TrackLastFM) && str_nonempty(old->TrackLastFM)) { free(p->TrackLastFM); p->TrackLastFM = xstrdup(old->TrackLastFM); }
            if (!p->TrackLastFMChecked) p->TrackLastFMChecked = old->TrackLastFMChecked;
            if (!str_nonempty(p->Source) && str_nonempty(old->Source)) { free(p->Source); p->Source = xstrdup(old->Source); }
            if (!str_nonempty(p->SourceURL) && str_nonempty(old->SourceURL)) { free(p->SourceURL); p->SourceURL = xstrdup(old->SourceURL); }
        }
    }
}

PlayVec *musicStats_merge_incremental_plays(const PlayVec *cached, const PlayVec *fresh)
{
    PlayVec *out = xcalloc(1, sizeof(PlayVec));
    StringMap freshByURI = {0};
    for (size_t i = 0; i < fresh->count; ++i) if (str_nonempty(fresh->items[i].URI)) map_set(&freshByURI, fresh->items[i].URI, &fresh->items[i]);
    for (size_t i = 0; i < cached->count; ++i) {
        if (str_nonempty(cached->items[i].URI) && map_has(&freshByURI, cached->items[i].URI)) continue;
        VEC_APPEND(*out, cached->items[i]);
    }
    for (size_t i = 0; i < fresh->count; ++i) {
        VEC_APPEND(*out, fresh->items[i]);
    }
    // stable insertion sort by Played
    for (size_t i = 1; i < out->count; ++i) {
        Play cur = out->items[i];
        size_t j = i;
        while (j > 0 && time_less(cur.Played, out->items[j - 1].Played)) {
            out->items[j] = out->items[j - 1]; j--;
        }
        out->items[j] = cur;
    }
    return out;
}

void musicStats_store_artwork_metadata(PlayVec *plays, const StringMap *entries)
{
    for (size_t i = 0; i < plays->count; ++i) {
        Play *p = &plays->items[i];
        ArtworkEntry *e = map_get(entries, t_safe(p->AlbumKey));
        if (!e || !str_nonempty(e->File)) continue;
        free(p->ArtworkFile); p->ArtworkFile = xstrdup(e->File);
        free(p->ArtworkSource); p->ArtworkSource = xstrdup(t_safe(e->Source));
        free(p->ArtworkSourceURL); p->ArtworkSourceURL = xstrdup(t_safe(e->SourceURL));
    }
}

void musicStats_cache_free(MusicStatsDataCache *c) { (void)c; }
void musicStats_page_free(MusicStatsPageData *p) { (void)p; }
