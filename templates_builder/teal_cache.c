#define _GNU_SOURCE
#include "teal.h"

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

GenreCache *teal_genre_new(void)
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

bool teal_genres_load(const JVal *obj, GenreCache **out)
{
    if (!obj || obj->type != J_OBJECT) return false;
    GenreCache *c = teal_genre_new();
    parse_genre_map(j_get(obj, "artists"), &c->Artists);
    parse_genre_map(j_get(obj, "albums"), &c->Albums);
    parse_genre_map(j_get(obj, "tracks"), &c->Tracks);
    *out = c;
    return true;
}

GenreCache *teal_genre_normalize(GenreCache *c)
{
    if (!c) return teal_genre_new();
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

GenreCache *teal_genre_clone(const GenreCache *c)
{
    GenreCache *out = teal_genre_new();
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

bool teal_genre_fresh(const GenreRecord *rec, bool refresh, double retry_seconds)
{
    if (!rec || refresh) return false;
    if (rec->Genres.count > 0) return true;
    if (rec->Missing && (!rec->CheckedAt.valid || t_since_seconds(rec->CheckedAt) < retry_seconds)) return true;
    return false;
}

bool teal_genre_for(const GenreCache *c, const char *track_id, const char *album_id,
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

bool teal_lyrics_load_map(const JVal *obj, StringMap *out)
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
    m.URL = jd(o, "webpage_url");
    m.Thumb = jd(o, "thumbnail");
    m.Duration = j_num(o, "duration", 0);
    m.ID = jd(o, "id");
    m.Missing = j_bool(o, "missing", false);
    m.Error = jd(o, "error");
    m.CheckedAt = jtime(o, "checked_at");
    return m;
}

TealDataCache *teal_cache_new_empty(void)
{
    TealDataCache *c = xcalloc(1, sizeof(TealDataCache));
    c->Version = TEAL_DATA_CACHE_VERSION;
    c->Genres = teal_genre_new();
    return c;
}

static void parse_meta(const JVal *m, TealCacheMeta *out)
{
    if (!m || m->type != J_OBJECT) return;
    out->Handle = jd(m, "handle");
    out->DID = jd(m, "did");
    out->Collection = jd(m, "collection");
    out->PDS = jd(m, "pds");
    out->TZ = jd(m, "tz");
    out->StatusCollection = jd(m, "status_collection");
    out->StatusRKey = jd(m, "status_rkey");
    out->RecordCount = (int)j_int(m, "record_count", 0);
    out->Skipped = (int)j_int(m, "skipped", 0);
    out->InvalidDurations = (int)j_int(m, "invalid_durations", 0);
    out->SyncedAt = jtime(m, "synced_at");
    out->ToolkitMode = jd(m, "toolkit_mode");
    out->ToolkitImported = (int)j_int(m, "toolkit_imported", 0);
    out->RockskyScrobbleCount = (int)j_int(m, "rocksky_scrobble_count", 0);
}

StringMap *teal_known_from_cache(TealDataCache *c);

static void known_mark(StringMap *known, const char *u, bool exists)
{
    if (!u || !*u) return;
    bool found = false;
    bool cur = map_get_bool(known, u, &found);
    if (found && cur) return;
    map_set_bool(known, u, exists);
}

StringMap *teal_known_from_cache(TealDataCache *c)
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

static ArtistRecord *parse_artist(const JVal *o, const char *key)
{
    if (!o || o->type != J_OBJECT) return NULL;
    ArtistRecord *a = xcalloc(1, sizeof(ArtistRecord));
    a->ID = j_str(o, "id")[0] ? jd(o, "id") : xstrdup(key);
    a->Name = jd(o, "name");
    a->LastFM = jd(o, "lastFM");
    a->LastFMChecked = j_bool(o, "lastFMChecked", false);
    return a;
}

static AlbumRecord *parse_album(const JVal *o, const char *key)
{
    if (!o || o->type != J_OBJECT) return NULL;
    AlbumRecord *a = xcalloc(1, sizeof(AlbumRecord));
    a->ID = j_str(o, "id")[0] ? jd(o, "id") : xstrdup(key);
    a->Key = jd(o, "key");
    a->Name = jd(o, "name");
    a->ArtistCredit = jd(o, "artistCredit");
    a->ArtistName = jd(o, "artistName");
    a->Release = jd(o, "release");
    a->LastFM = jd(o, "lastFM");
    a->LastFMChecked = j_bool(o, "lastFMChecked", false);
    a->ArtworkFile = jd(o, "artworkFile");
    a->ArtworkSource = jd(o, "artworkSource");
    a->ArtworkSourceURL = jd(o, "artworkSourceURL");
    return a;
}

static TrackRecord *parse_track(const JVal *o, const char *key)
{
    if (!o || o->type != J_OBJECT) return NULL;
    TrackRecord *t = xcalloc(1, sizeof(TrackRecord));
    t->ID = j_str(o, "id")[0] ? jd(o, "id") : xstrdup(key);
    t->Key = jd(o, "key");
    t->Name = jd(o, "name");
    t->ArtistCredit = jd(o, "artistCredit");
    t->ArtistName = jd(o, "artistName");
    t->Release = jd(o, "release");
    t->AlbumID = jd(o, "album");
    const JVal *ids = j_get(o, "artists");
    for (size_t i = 0; i < j_len(ids); ++i) {
        const char *s = j_string_value(j_at(ids, i));
        if (s) VEC_APPEND(t->ArtistIDs, xstrdup(s));
    }
    t->LastFM = jd(o, "lastFM");
    t->LastFMChecked = j_bool(o, "lastFMChecked", false);
    t->Source = jd(o, "source");
    t->SourceURL = jd(o, "sourceURL");
    return t;
}

void teal_apply_youtube_cache(const StringMap *youtube, PlayVec *plays)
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

static void expand_cache(TealDataCache *file)
{
    TealDataCache *cache = teal_cache_new_empty();
    cache->Version = file->Version;
    cache->Meta = file->Meta;
    cache->Artists = file->Artists;
    cache->Albums = file->Albums;
    cache->Tracks = file->Tracks;
    cache->Lyrics = file->Lyrics;
    cache->YouTube = file->YouTube;
    cache->Genres = teal_genre_normalize(file->Genres);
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
    teal_apply_youtube_cache(&cache->YouTube, &cache->Plays);
    cache->Known = *teal_known_from_cache(cache);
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

static void parse_legacy_play(const JVal *o, Play *p)
{
    memset(p, 0, sizeof(*p));
    p->URI = j_str(o, "uri")[0] ? jd(o, "uri") : jd(o, "URI");
    p->Track = j_str(o, "track")[0] ? jd(o, "track") : jd(o, "Track");
    p->ArtistCredit = j_str(o, "artistCredit")[0] ? jd(o, "artistCredit") : jd(o, "ArtistCredit");
    p->Album = j_str(o, "album")[0] ? jd(o, "album") : jd(o, "Album");
    p->Release = j_str(o, "release")[0] ? jd(o, "release") : jd(o, "Release");
    p->Duration = j_num(o, "duration", j_num(o, "Duration", 0));
    p->Played = jtime(o, "played");
    if (!p->Played.valid) p->Played = jtime(o, "Played");
    p->Client = j_str(o, "client")[0] ? jd(o, "client") : jd(o, "Client");
    p->TrackKey = j_str(o, "trackKey")[0] ? jd(o, "trackKey") : jd(o, "TrackKey");
    p->AlbumKey = j_str(o, "albumKey")[0] ? jd(o, "albumKey") : jd(o, "AlbumKey");
    p->Source = j_str(o, "source")[0] ? jd(o, "source") : jd(o, "Source");
    p->SourceURL = j_str(o, "sourceURL")[0] ? jd(o, "sourceURL") : jd(o, "SourceURL");
    const JVal *an = j_get(o, "artistNames");
    if (!an) an = j_get(o, "ArtistNames");
    for (size_t i = 0; i < j_len(an); ++i) {
        const char *s = j_string_value(j_at(an, i));
        if (s) VEC_APPEND(p->ArtistNames, xstrdup(s));
    }
    const char *alf = j_str(o, "artistLastFM")[0] ? "artistLastFM" : (j_str(o, "artist_lastfm")[0] ? "artist_lastfm" : NULL);
    if (alf) p->ArtistLastFM = jd(o, alf);
    const char *alb = j_str(o, "albumLastFM")[0] ? "albumLastFM" : (j_str(o, "album_lastfm")[0] ? "album_lastfm" : NULL);
    if (alb) p->AlbumLastFM = jd(o, alb);
    const char *trk = j_str(o, "trackLastFM")[0] ? "trackLastFM" : (j_str(o, "track_lastfm")[0] ? "track_lastfm" : NULL);
    if (trk) p->TrackLastFM = jd(o, trk);
    p->ArtistLastFMChecked = j_bool(o, "artistLastFMChecked", j_bool(o, "artist_lastfm_checked", false));
    p->AlbumLastFMChecked = j_bool(o, "albumLastFMChecked", j_bool(o, "album_lastfm_checked", false));
    p->TrackLastFMChecked = j_bool(o, "trackLastFMChecked", j_bool(o, "track_lastfm_checked", false));
    const char *af = j_str(o, "artworkFile")[0] ? "artworkFile" : (j_str(o, "artwork_file")[0] ? "artwork_file" : NULL);
    if (af) p->ArtworkFile = jd(o, af);
    const char *as = j_str(o, "artworkSource")[0] ? "artworkSource" : (j_str(o, "artwork_source")[0] ? "artwork_source" : NULL);
    if (as) p->ArtworkSource = jd(o, as);
    const char *au = j_str(o, "artworkSourceURL")[0] ? "artworkSourceURL" : (j_str(o, "artwork_source_url")[0] ? "artwork_source_url" : NULL);
    if (au) p->ArtworkSourceURL = jd(o, au);
    if (!p->TrackKey) {
        char *t = t_lower(p->Track);
        char *a = t_lower(p->ArtistCredit);
        p->TrackKey = xfmt("%s\x01%s", t, a);
        free(t); free(a);
    }
    if (!p->AlbumKey) {
        char *al = t_lower(p->Album);
        char *a = t_lower(p->ArtistCredit);
        p->AlbumKey = xfmt("%s\x01%s", al, a);
        free(al); free(a);
    }
}

bool teal_cache_load(const char *path, TealDataCache **out, char **err)
{
    *out = teal_cache_new_empty();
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
    int version = (int)j_int(root, "version", 0);
    TealDataCache *file = teal_cache_new_empty();
    file->Version = version;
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
    teal_lyrics_load_map(j_get(root, "lyrics"), &file->Lyrics);
    const JVal *yt = j_get(root, "youtube");
    for (size_t i = 0; i < j_len(yt); ++i) {
        const char *key = NULL; const JVal *v = j_field_at(yt, i, &key);
        YtMeta *m = xcalloc(1, sizeof(YtMeta));
        *m = parse_yt_meta(v);
        map_set(&file->YouTube, key, m);
    }
    teal_genres_load(j_get(root, "genres"), &file->Genres);

    const JVal *plays = j_get(root, "plays");
    if (version >= TEAL_DATA_CACHE_VERSION) {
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
    } else {
        PlayVec legacy = {0};
        for (size_t i = 0; i < j_len(plays); ++i) {
            const JVal *o = j_at(plays, i);
            if (!o || o->type != J_OBJECT) continue;
            Play p; parse_legacy_play(o, &p);
            VEC_APPEND(legacy, p);
        }
        TealDataCache *built = teal_cache_build(file->Meta, &legacy, NULL, NULL, NULL, NULL);
        built->Version = version;
        *file = *built;
        free(built);
    }
    teal_json_free(root);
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

static void write_meta(Buffer *b, const TealCacheMeta *m)
{
    buf_cstr(b, "{\n");
    int n = 0;
    #define SEP() do { if (n++) buf_cstr(b, ",\n"); t_json_indent(b, 2); } while (0)
    if (str_nonempty(m->Handle)) { SEP(); jkv_str(b, "handle", m->Handle, false); }
    if (str_nonempty(m->DID)) { SEP(); jkv_str(b, "did", m->DID, false); }
    if (str_nonempty(m->Collection)) { SEP(); jkv_str(b, "collection", m->Collection, false); }
    if (str_nonempty(m->PDS)) { SEP(); jkv_str(b, "pds", m->PDS, false); }
    if (str_nonempty(m->TZ)) { SEP(); jkv_str(b, "tz", m->TZ, false); }
    if (str_nonempty(m->StatusCollection)) { SEP(); jkv_str(b, "status_collection", m->StatusCollection, false); }
    if (str_nonempty(m->StatusRKey)) { SEP(); jkv_str(b, "status_rkey", m->StatusRKey, false); }
    if (m->RecordCount) { SEP(); jkv_int(b, "record_count", m->RecordCount, false); }
    if (m->Skipped) { SEP(); jkv_int(b, "skipped", m->Skipped, false); }
    if (m->InvalidDurations) { SEP(); jkv_int(b, "invalid_durations", m->InvalidDurations, false); }
    if (m->SyncedAt.valid) { SEP(); js(b, "synced_at"); buf_cstr(b, ": "); char *iso = t_go_iso(m->SyncedAt); js(b, iso); free(iso); }
    if (str_nonempty(m->ToolkitMode)) { SEP(); jkv_str(b, "toolkit_mode", m->ToolkitMode, false); }
    if (m->ToolkitImported) { SEP(); jkv_int(b, "toolkit_imported", m->ToolkitImported, false); }
    if (m->RockskyScrobbleCount) { SEP(); jkv_int(b, "rocksky_scrobble_count", m->RockskyScrobbleCount, false); }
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

bool teal_cache_save(const char *path, TealDataCache *c, char **err)
{
    char *iso = NULL;
    Buffer b = {0};
    buf_cstr(&b, "{\n  \"version\": ");
    buf_fmt(&b, "%d,\n", TEAL_DATA_CACHE_VERSION);
    buf_cstr(&b, "  \"meta\": "); write_meta(&b, &c->Meta); buf_cstr(&b, ",\n");

    /* artists */
    buf_cstr(&b, "  \"artists\": {\n");
    size_t count = 0; char **keys = map_sorted_keys(&c->Artists, &count);
    for (size_t i = 0; i < count; ++i) {
        ArtistRecord *a = map_get(&c->Artists, keys[i]);
        t_json_indent(&b, 2); js(&b, keys[i]); buf_cstr(&b, ": {");
        int n = 0;
        #define FS() do { if (n++) buf_cstr(&b, ", "); } while (0)
        FS(); jkv_str(&b, "id", a->ID, false);
        FS(); jkv_str(&b, "name", a->Name, false);
        if (str_nonempty(a->LastFM)) { FS(); jkv_str(&b, "lastFM", a->LastFM, false); }
        if (a->LastFMChecked) { FS(); jkv_bool(&b, "lastFMChecked", true, false); }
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
        FS(); jkv_str(&b, "id", a->ID, false);
        FS(); jkv_str(&b, "key", a->Key, false);
        FS(); jkv_str(&b, "name", a->Name, false);
        FS(); jkv_str(&b, "artistCredit", a->ArtistCredit, false);
        FS(); jkv_str(&b, "artistName", a->ArtistName, false);
        if (str_nonempty(a->Release)) { FS(); jkv_str(&b, "release", a->Release, false); }
        if (str_nonempty(a->LastFM)) { FS(); jkv_str(&b, "lastFM", a->LastFM, false); }
        if (a->LastFMChecked) { FS(); jkv_bool(&b, "lastFMChecked", true, false); }
        if (str_nonempty(a->ArtworkFile)) { FS(); jkv_str(&b, "artworkFile", a->ArtworkFile, false); }
        if (str_nonempty(a->ArtworkSource)) { FS(); jkv_str(&b, "artworkSource", a->ArtworkSource, false); }
        if (str_nonempty(a->ArtworkSourceURL)) { FS(); jkv_str(&b, "artworkSourceURL", a->ArtworkSourceURL, false); }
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
        FS(); jkv_str(&b, "id", t->ID, false);
        FS(); jkv_str(&b, "key", t->Key, false);
        FS(); jkv_str(&b, "name", t->Name, false);
        FS(); jkv_str(&b, "artistCredit", t->ArtistCredit, false);
        FS(); jkv_str(&b, "artistName", t->ArtistName, false);
        if (str_nonempty(t->Release)) { FS(); jkv_str(&b, "release", t->Release, false); }
        FS(); jkv_str(&b, "album", t->AlbumID, false);
        if (t->ArtistIDs.count) {
            FS(); js(&b, "artists"); buf_cstr(&b, ": [");
            for (size_t j = 0; j < t->ArtistIDs.count; ++j) { if (j) buf_cstr(&b, ", "); js(&b, t->ArtistIDs.items[j]); }
            buf_char(&b, ']');
        }
        if (str_nonempty(t->LastFM)) { FS(); jkv_str(&b, "lastFM", t->LastFM, false); }
        if (t->LastFMChecked) { FS(); jkv_bool(&b, "lastFMChecked", true, false); }
        if (str_nonempty(t->Source)) { FS(); jkv_str(&b, "source", t->Source, false); }
        if (str_nonempty(t->SourceURL)) { FS(); jkv_str(&b, "sourceURL", t->SourceURL, false); }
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
        FS(); jkv_str(&b, "uri", p->URI, false);
        char *tid = t_track_cache_id(p->TrackKey); FS(); jkv_str(&b, "track", tid, false); free(tid);
        if (str_nonempty(p->AlbumKey)) { char *aid = t_album_cache_id(p->AlbumKey); FS(); jkv_str(&b, "album", aid, false); free(aid); }
        if (p->Duration > 0) {
            FS();
            if (p->Duration == (double)(long long)p->Duration) jkv_int(&b, "duration", (long long)p->Duration, false);
            else jkv_num(&b, "duration", p->Duration, false);
        }
        FS(); js(&b, "played"); buf_cstr(&b, ": "); char *iso = t_go_iso(p->Played); js(&b, iso); free(iso);
        if (str_nonempty(p->Client)) { FS(); jkv_str(&b, "client", p->Client, false); }
        #undef FS
        buf_char(&b, '}');
    }
    buf_cstr(&b, "\n  ],\n");

    buf_cstr(&b, "  \"lyrics\": {");
    keys = map_sorted_keys(&c->Lyrics, &count);
    for (size_t i = 0; i < count; ++i) {
        LyricsRecord *r = map_get(&c->Lyrics, keys[i]);
        char *iso = NULL;
        buf_cstr(&b, i ? ",\n    " : "\n    ");
        js(&b, keys[i]); buf_cstr(&b, ": {");
        int n = 0;
        #define FS() do { if (n++) buf_cstr(&b, ", "); } while (0)
        if (str_nonempty(r->TrackKey)) { FS(); jkv_str(&b, "trackKey", r->TrackKey, false); }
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
        if (r->CheckedAt.valid) { FS(); js(&b, "checkedAt"); buf_cstr(&b, ": "); iso = t_go_iso(r->CheckedAt); js(&b, iso); free(iso); }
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
        js(&b, keys[i]); buf_cstr(&b, ": {");
        int n = 0;
        #define FS() do { if (n++) buf_cstr(&b, ", "); } while (0)
        if (str_nonempty(m->URL)) { FS(); jkv_str(&b, "webpage_url", m->URL, false); }
        if (str_nonempty(m->Thumb)) { FS(); jkv_str(&b, "thumbnail", m->Thumb, false); }
        if (m->Duration) { FS(); jkv_num(&b, "duration", m->Duration, false); }
        if (str_nonempty(m->ID)) { FS(); jkv_str(&b, "id", m->ID, false); }
        if (m->Missing) { FS(); jkv_bool(&b, "missing", true, false); }
        if (str_nonempty(m->Error)) { FS(); jkv_str(&b, "error", m->Error, false); }
        if (m->CheckedAt.valid) { FS(); js(&b, "checked_at"); buf_cstr(&b, ": "); iso = t_go_iso(m->CheckedAt); js(&b, iso); free(iso); }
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
bool teal_artwork_cache_load(const char *dir, StringMap *entries, char **err)
{
    char *path = xfmt("%s/.cache.json", dir);
    size_t len = 0;
    char *text = t_read_file(path, &len);
    free(path);
    if (!text) return true;
    char *jerr = NULL;
    JVal *root = json_parse(text, len, &jerr);
    if (!root) { free(text); if (err) *err = xstrdup(jerr ? jerr : "parse error"); return false; }
    if ((int)j_int(root, "version", 0) != 1) { teal_json_free(root); free(text); return true; }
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
    teal_json_free(root);
    free(text);
    return true;
}

bool teal_artwork_cache_save(const char *dir, const StringMap *entries, char **err)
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

TealDataCache *teal_cache_build(TealCacheMeta meta, PlayVec *plays, StringMap *links, StringMap *known,
                            StringMap *artwork, TealDataCache *old)
{
    TealDataCache *out = teal_cache_new_empty();
    out->Meta = meta;
    out->Plays = *plays;
    if (old) {
        out->YouTube = old->YouTube;
        out->Genres = teal_genre_clone(old->Genres);
    }
    teal_apply_youtube_cache(&out->YouTube, &out->Plays);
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
    out->Known = *teal_known_from_cache(out);
    return out;
}

void teal_merge_cached_metadata(PlayVec *plays, const PlayVec *cached)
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

PlayVec *teal_merge_incremental_plays(const PlayVec *cached, const PlayVec *fresh)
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

void teal_store_artwork_metadata(PlayVec *plays, const StringMap *entries)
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

void teal_json_free(JVal *v)
{
    if (!v) return;
    if (v->type == J_STRING) free(v->string);
    if (v->type == J_ARRAY || v->type == J_OBJECT) {
        for (size_t i = 0; i < v->len; ++i) {
            if (v->type == J_OBJECT) free(v->keys[i]);
            teal_json_free(v->items[i]);
        }
        free(v->items);
        if (v->type == J_OBJECT) free(v->keys);
    }
    free(v);
}

void teal_cache_free(TealDataCache *c) { (void)c; }
void teal_page_free(TealPageData *p) { (void)p; }
