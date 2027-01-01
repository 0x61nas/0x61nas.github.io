#include "musicStats.h"
#include <dirent.h>
#include "musicStats_playlist_css.h"

/* ========================================================================== */
/* Playlists                                                                  */
/* ========================================================================== */


#define ON_REPEAT_WINDOW_DAYS 30
#define ON_REPEAT_LIMIT 60
#define REPEAT_REWIND_LIMIT 60
#define DAYLIST_LIMIT 50
#define GENRE_MIX_LIMIT 12
#define GENRE_MIX_TRACK_LIMIT 50
#define ARTIST_PLAYLIST_LIMIT 3
#define ARTIST_PLAYLIST_TRACK_LIMIT 50
#define YEAR_PLAYLIST_LIMIT 50

typedef struct PtdVec { PlaylistTrackData *items; size_t count, cap; } PtdVec;

static PlaylistTrackData new_ptd(const Play *p)
{
    PlaylistTrackData d = {0};
    const char *artist = p->ArtistCredit ? p->ArtistCredit : "";
    char *artist_trim = trim_dup(artist);
    if (!*artist_trim) {
        free(artist_trim);
        if (p->ArtistNames.count > 0) artist_trim = xstrdup(p->ArtistNames.items[0] ? p->ArtistNames.items[0] : "");
        else artist_trim = xstrdup("Unknown artist");
    }
    char *artist_name = xstrdup(artist_trim);
    if (p->ArtistNames.count > 0) {
        char *a0 = trim_dup(p->ArtistNames.items[0] ? p->ArtistNames.items[0] : "");
        if (*a0) { free(artist_name); artist_name = xstrdup(a0); }
        free(a0);
    }
    char *release = trim_dup(p->Release ? p->Release : "");
    char *album = trim_dup(p->Album ? p->Album : "");
    if (!*album) { free(album); album = xstrdup(release); }
    d.Key = xstrdup(p->TrackKey ? p->TrackKey : "");
    d.AlbumKey = xstrdup(p->AlbumKey ? p->AlbumKey : "");
    d.Name = xstrdup(p->Track ? p->Track : "");
    d.Artist = artist_trim;
    d.ArtistName = artist_name;
    for (size_t i = 0; i < p->ArtistNames.count; ++i) VEC_APPEND(d.ArtistNames, xstrdup(p->ArtistNames.items[i] ? p->ArtistNames.items[i] : ""));
    d.Album = album;
    d.Release = release;
    d.Source = xstrdup(p->Source ? p->Source : "");
    d.SourceURL = xstrdup(p->SourceURL ? p->SourceURL : "");
    d.TrackLastFM = xstrdup(p->TrackLastFM ? p->TrackLastFM : "");
    if (p->Duration > 0 && p->Duration <= 86400) d.Duration = p->Duration;
    return d;
}

static PlaylistTrackData *playlist_accumulator(StringMap *accs, const Play *p)
{
    PlaylistTrackData *d = map_get(accs, p->TrackKey);
    if (!d) {
        d = xcalloc(1, sizeof(PlaylistTrackData));
        *d = new_ptd(p);
        map_set(accs, p->TrackKey, d);
    }
    if ((!d->Source || !*d->Source) && p->Source && *p->Source) { free(d->Source); d->Source = xstrdup(p->Source); }
    if ((!d->SourceURL || !*d->SourceURL) && p->SourceURL && *p->SourceURL) { free(d->SourceURL); d->SourceURL = xstrdup(p->SourceURL); }
    if ((!d->TrackLastFM || !*d->TrackLastFM) && p->TrackLastFM && *p->TrackLastFM) { free(d->TrackLastFM); d->TrackLastFM = xstrdup(p->TrackLastFM); }
    if (d->ArtistNames.count == 0 && p->ArtistNames.count > 0) {
        for (size_t i = 0; i < p->ArtistNames.count; ++i) VEC_APPEND(d->ArtistNames, xstrdup(p->ArtistNames.items[i] ? p->ArtistNames.items[i] : ""));
    }
    if ((!d->Album || !*d->Album) && p->Album && *p->Album) { free(d->Album); d->Album = xstrdup(p->Album); }
    if ((!d->Release || !*d->Release) && p->Release && *p->Release) { free(d->Release); d->Release = xstrdup(p->Release); }
    return d;
}

static void note_play_length(PlaylistTrackData *d, const Play *p)
{
    if (p->Duration <= 0 || p->Duration > 86400) return;
    if (!d->Last.valid || t_after(p->Played, d->Last)) d->Duration = p->Duration;
}

static void add_play_to_data(PlaylistTrackData *d, const Play *p)
{
    d->Plays++;
    d->Time += p->Duration;
    note_play_length(d, p);
    if (!d->Last.valid || t_after(p->Played, d->Last)) d->Last = p->Played;
    char *key = t_date_key(p->Played);
    map_set_bool(&d->Days, key, true);
    free(key);
}

static Time latest_play_time(const PlayVec *plays)
{
    Time latest = {0};
    for (size_t i = 0; i < plays->count; ++i) {
        if (t_after(plays->items[i].Played, latest)) latest = plays->items[i].Played;
    }
    return latest;
}

static int cmp_ptd_onrepeat(const void *a, const void *b)
{
    const PlaylistTrackData *x = a, *y = b;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    int dx = (int)map_count(&x->Days), dy = (int)map_count(&y->Days);
    if (dx != dy) return dy - dx;
    if (x->Time != y->Time) return x->Time > y->Time ? -1 : 1;
    int lc = t_compare_time(x->Last, y->Last);
    if (lc != 0) return lc > 0 ? -1 : 1;
    char *lx = t_lower_utf8(x->Name), *ly = t_lower_utf8(y->Name);
    int c = strcmp(lx, ly);
    free(lx); free(ly);
    if (c != 0) return c;
    return strcmp(x->Artist ? x->Artist : "", y->Artist ? y->Artist : "");
}

static PtdVec build_on_repeat(const PlayVec *plays, Time anchor, int limit)
{
    if (limit <= 0) limit = ON_REPEAT_LIMIT;
    if (!anchor.valid) anchor = latest_play_time(plays);
    PtdVec out = {0};
    if (!anchor.valid) return out;
    Time cutoff = t_add_seconds(anchor, -(double)ON_REPEAT_WINDOW_DAYS * 86400.0);
    StringMap accs = {0};
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        if (t_before(p->Played, cutoff) || t_after(p->Played, anchor)) continue;
        PlaylistTrackData *d = playlist_accumulator(&accs, p);
        add_play_to_data(d, p);
    }
    for (size_t i = 0; i < accs.cap; ++i) {
        if (!accs.entries[i].key) continue;
        PlaylistTrackData *d = accs.entries[i].val;
        d->Detail = xfmt("%d plays in 30 days · %d repeat days", d->Plays, (int)map_count(&d->Days));
        VEC_APPEND(out, *d);
    }
    if (out.count > 1) qsort(out.items, out.count, sizeof(PlaylistTrackData), cmp_ptd_onrepeat);
    if ((int)out.count > limit) out.count = (size_t)limit;
    return out;
}

static PtdVec build_repeat_rewind(const PlayVec *plays, Time anchor, int limit)
{
    if (limit <= 0) limit = REPEAT_REWIND_LIMIT;
    if (!anchor.valid) anchor = latest_play_time(plays);
    PtdVec out = {0};
    if (!anchor.valid) return out;
    Time cutoff = t_add_seconds(anchor, -(double)ON_REPEAT_WINDOW_DAYS * 86400.0);
    StringMap recent = {0};
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        if (!t_before(p->Played, cutoff) && !t_after(p->Played, anchor)) map_set_bool(&recent, p->TrackKey, true);
    }
    StringMap accs = {0};
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        if (!t_before(p->Played, cutoff) || t_after(p->Played, anchor)) continue;
        if (map_has(&recent, p->TrackKey)) continue;
        PlaylistTrackData *d = playlist_accumulator(&accs, p);
        add_play_to_data(d, p);
    }
    for (size_t i = 0; i < accs.cap; ++i) {
        if (!accs.entries[i].key) continue;
        PlaylistTrackData *d = accs.entries[i].val;
        d->Detail = xfmt("%d all-time plays · %d repeat days", d->Plays, (int)map_count(&d->Days));
        VEC_APPEND(out, *d);
    }
    if (out.count > 1) qsort(out.items, out.count, sizeof(PlaylistTrackData), cmp_ptd_onrepeat);
    if ((int)out.count > limit) out.count = (size_t)limit;
    return out;
}

static void daylist_daypart(int hour, const char **key, const char **label)
{
    if (hour >= 5 && hour < 12) { *key = "morning"; *label = "Morning"; }
    else if (hour >= 12 && hour < 17) { *key = "afternoon"; *label = "Afternoon"; }
    else if (hour >= 17 && hour < 22) { *key = "evening"; *label = "Evening"; }
    else { *key = "late-night"; *label = "Late Night"; }
}

typedef struct DaylistContext { char *DateKey; char *Weekday; int Hour; char *Part; char *Label; } DaylistContext;

typedef struct DayAggWrap { PlaylistTrackData *track; int prior; double totalSec; } DayAggWrap;

static int cmp_ptd_daylist(const void *a, const void *b)
{
    const PlaylistTrackData *x = a, *y = b;
    if (x->Score != y->Score) return x->Score > y->Score ? -1 : 1;
    if (x->DayPlays != y->DayPlays) return y->DayPlays - x->DayPlays;
    if (x->SameWeekdayDaypart != y->SameWeekdayDaypart) return y->SameWeekdayDaypart - x->SameWeekdayDaypart;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    if (x->Time != y->Time) return x->Time > y->Time ? -1 : 1;
    char *lx = t_lower_utf8(x->Name), *ly = t_lower_utf8(y->Name);
    int c = strcmp(lx, ly);
    free(lx); free(ly);
    if (c != 0) return c;
    return strcmp(x->Artist ? x->Artist : "", y->Artist ? y->Artist : "");
}

static PtdVec build_daylist(const PlayVec *plays, Time date, Time now, int limit, DaylistContext *ctx)
{
    if (limit <= 0) limit = DAYLIST_LIMIT;
    memset(ctx, 0, sizeof(*ctx));
    Time dateStart = t_date_local(t_local_year(date), t_local_month(date), t_local_day(date));
    Time dateEnd = t_add_days(dateStart, 1);
    ctx->DateKey = t_date_key(dateStart);
    ctx->Weekday = t_go_weekday(dateStart);
    int weekday_num = t_local_wday(dateStart);
    StringMap accs = {0};
    int anchor_hour = 0; bool have_anchor = false;
    Time latest_prior = {0}, latest_day = {0};
    Time recent_cutoff = t_add_seconds(dateStart, -30.0 * 86400.0);
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        if (now.valid && t_after(p->Played, now)) continue;
        if (!t_before(p->Played, dateStart) && t_before(p->Played, dateEnd)) {
            DayAggWrap *a = map_get(&accs, p->TrackKey);
            if (!a) { a = xcalloc(1, sizeof(DayAggWrap)); a->track = xcalloc(1, sizeof(PlaylistTrackData)); *a->track = new_ptd(p); map_set(&accs, p->TrackKey, a); }
            a->track->DayPlays++;
            a->totalSec += p->Duration;
            note_play_length(a->track, p);
            if (!a->track->Last.valid || t_after(p->Played, a->track->Last)) a->track->Last = p->Played;
            char *dk = t_date_key(p->Played); map_set_bool(&a->track->Days, dk, true); free(dk);
            if (!latest_day.valid || t_after(p->Played, latest_day)) {
                latest_day = p->Played;
                anchor_hour = t_local_hour(p->Played);
                have_anchor = true;
            }
            continue;
        }
        if (!t_before(p->Played, dateStart)) continue;
        if (!latest_prior.valid || t_after(p->Played, latest_prior)) latest_prior = p->Played;
    }
    if (!have_anchor && now.valid) {
        if (t_local_year(now) == t_local_year(dateStart) && t_yday(now) == t_yday(dateStart)) {
            anchor_hour = t_local_hour(now);
            have_anchor = true;
        }
    }
    if (!have_anchor && latest_prior.valid) {
        anchor_hour = t_local_hour(latest_prior);
        have_anchor = true;
    }
    if (!have_anchor) anchor_hour = 12;
    const char *part_key, *part_label;
    daylist_daypart(anchor_hour, &part_key, &part_label);
    ctx->Hour = anchor_hour;
    ctx->Part = xstrdup(part_label);
    ctx->Label = xfmt("%s %s", ctx->Weekday, part_label);
    char *anchor_part = xstrdup(part_key);

    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        if (now.valid && t_after(p->Played, now)) continue;
        if (!t_before(p->Played, dateStart)) continue;
        DayAggWrap *a = map_get(&accs, p->TrackKey);
        if (!a) { a = xcalloc(1, sizeof(DayAggWrap)); a->track = xcalloc(1, sizeof(PlaylistTrackData)); *a->track = new_ptd(p); map_set(&accs, p->TrackKey, a); }
        a->prior++;
        a->totalSec += p->Duration;
        note_play_length(a->track, p);
        if (!a->track->Last.valid || t_after(p->Played, a->track->Last)) a->track->Last = p->Played;
        char *dk = t_date_key(p->Played); map_set_bool(&a->track->Days, dk, true); free(dk);
        const char *ppk, *ppl;
        daylist_daypart(t_local_hour(p->Played), &ppk, &ppl);
        bool same_weekday = t_local_wday(p->Played) == weekday_num;
        bool same_part = strcmp(ppk, anchor_part) == 0;
        if (same_weekday && same_part) a->track->SameWeekdayDaypart++;
        if (same_weekday) a->track->SameWeekday++;
        if (same_part) a->track->SameDaypart++;
        if (!t_before(p->Played, recent_cutoff)) a->track->Recent++;
    }
    PtdVec out = {0};
    for (size_t i = 0; i < accs.cap; ++i) {
        if (!accs.entries[i].key) continue;
        DayAggWrap *a = accs.entries[i].val;
        PlaylistTrackData *d = a->track;
        d->Plays = d->DayPlays + a->prior;
        d->Time = a->totalSec;
        if (!d->Last.valid) d->Last = latest_prior;
        d->PriorPlays = a->prior;
        #define SCORECAP(v, c) ((double)((v) > (c) ? (c) : (v)))
        d->Score = 18.0 * (double)d->DayPlays +
            4.0 * SCORECAP(d->SameWeekdayDaypart, 6) +
            1.5 * SCORECAP(d->SameWeekday, 10) +
            1.5 * SCORECAP(d->SameDaypart, 10) +
            2.2 * SCORECAP(d->Recent, 8) +
            0.08 * sqrt((double)a->prior);
        #undef SCORECAP
        d->ContextPlays = d->SameWeekdayDaypart;
        if (d->ContextPlays == 0) d->ContextPlays = d->SameWeekday;
        if (d->ContextPlays == 0) d->ContextPlays = d->SameDaypart;
        if (d->ContextPlays == 0) d->ContextPlays = d->Recent;
        if (d->DayPlays > 0 && d->ContextPlays > 0) d->Detail = xfmt("%d on this day · %d context plays", d->DayPlays, d->ContextPlays);
        else if (d->DayPlays > 0) d->Detail = xfmt("%d plays on this day", d->DayPlays);
        else d->Detail = xfmt("%d context plays", d->ContextPlays);
        VEC_APPEND(out, *d);
    }
    free(anchor_part);
    if (out.count > 1) qsort(out.items, out.count, sizeof(PlaylistTrackData), cmp_ptd_daylist);
    if ((int)out.count > limit) out.count = (size_t)limit;
    return out;
}

static void genre_artist_ids_p(const StrVec *names, const char *fallback, StrVec *out)
{
    StringMap seen = {0};
    for (size_t i = 0; i < names->count; ++i) {
        char *name = trim_dup(names->items[i] ? names->items[i] : "");
        if (!*name) { free(name); continue; }
        char *id = t_artist_cache_id(name);
        if (!map_has(&seen, id)) { map_set_bool(&seen, id, true); VEC_APPEND(*out, id); }
        else free(id);
        free(name);
    }
    if (out->count == 0 && fallback) {
        char *fb = trim_dup(fallback);
        if (*fb) VEC_APPEND(*out, t_artist_cache_id(fb));
        free(fb);
    }
}

typedef struct GenrePlaylistData {
    char *Name;
    char *Slug;
    char *Description;
    int TrackCount;
    double TotalTime;
    PtdVec Tracks;
} GenrePlaylistData;
typedef struct GenrePlaylistDataVec { GenrePlaylistData *items; size_t count, cap; } GenrePlaylistDataVec;

static int cmp_ptd_genre_track(const void *a, const void *b)
{
    const PlaylistTrackData *x = a, *y = b;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    if (x->Time != y->Time) return x->Time > y->Time ? -1 : 1;
    int lc = t_compare_time(x->Last, y->Last);
    if (lc != 0) return lc > 0 ? -1 : 1;
    char *lx = t_lower_utf8(x->Name), *ly = t_lower_utf8(y->Name);
    int c = strcmp(lx, ly);
    free(lx); free(ly);
    if (c != 0) return c;
    return strcmp(x->Artist ? x->Artist : "", y->Artist ? y->Artist : "");
}

static char *unique_playlist_slug(const char *name, const char *fallback, StringMap *used_slugs)
{
    char *norm = t_normalize_art_name(name ? name : "");
    char *slug;
    if (!*norm) { free(norm); slug = xstrdup(fallback); }
    else {
        for (char *p = norm; *p; ++p) if (*p == ' ') *p = '-';
        slug = xstrdup(norm);
        free(norm);
    }
    if (map_has(used_slugs, slug)) {
        char *base = xstrdup(slug);
        for (int n = 2; ; ++n) {
            char *cand = xfmt("%s-%d", base, n);
            if (!map_has(used_slugs, cand)) { free(slug); slug = cand; break; }
            free(cand);
        }
        free(base);
    }
    map_set_bool(used_slugs, slug, true);
    return slug;
}

typedef struct ArtistPlaylistData {
    char *Name;
    char *Slug;
    char *Description;
    int TrackCount;
    double TotalTime;
    PtdVec Tracks;
} ArtistPlaylistData;
typedef struct ArtistPlaylistDataVec { ArtistPlaylistData *items; size_t count, cap; } ArtistPlaylistDataVec;

typedef struct ArtistMixAgg { char *name; StringMap tracks; int plays; double time; } ArtistMixAgg;

static int cmp_artist_mix_agg(const void *a, const void *b)
{
    const ArtistMixAgg *x = *(ArtistMixAgg *const *)a, *y = *(ArtistMixAgg *const *)b;
    if (x->plays != y->plays) return y->plays - x->plays;
    if (x->time != y->time) return x->time > y->time ? -1 : 1;
    char *lx = t_lower_utf8(x->name), *ly = t_lower_utf8(y->name);
    int c = strcmp(lx, ly);
    free(lx); free(ly);
    return c;
}

static ArtistPlaylistDataVec build_artist_playlists(const PlayVec *plays, int max_artists, int track_limit)
{
    ArtistPlaylistDataVec out = {0};
    if (plays->count == 0) return out;
    if (max_artists <= 0) max_artists = ARTIST_PLAYLIST_LIMIT;
    if (track_limit <= 0) track_limit = ARTIST_PLAYLIST_TRACK_LIMIT;
    StringMap all = {0}, by_artist = {0};
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        PlaylistTrackData *d = playlist_accumulator(&all, p);
        add_play_to_data(d, p);
        size_t n = p->ArtistNames.count;
        if (n == 0) continue;
        for (size_t ai = 0; ai < n; ++ai) {
            const char *name = p->ArtistNames.items[ai] ? p->ArtistNames.items[ai] : "";
            char *key = t_lower_utf8(name);
            if (!*key) { free(key); continue; }
            ArtistMixAgg *a = map_get(&by_artist, key);
            if (!a) {
                a = xcalloc(1, sizeof(ArtistMixAgg));
                a->name = xstrdup(name);
                map_set(&by_artist, key, a);
            }
            a->plays++;
            a->time += p->Duration / (double)n;
            if (p->TrackKey) map_set_bool(&a->tracks, p->TrackKey, true);
            free(key);
        }
    }
    ArtistMixAgg **list = NULL; size_t lc = 0, lcap = 0;
    for (size_t i = 0; i < by_artist.cap; ++i) {
        if (!by_artist.entries[i].key) continue;
        ArtistMixAgg *a = by_artist.entries[i].val;
        if (!a->name || !*a->name || map_count(&a->tracks) == 0) continue;
        if (lc == lcap) { lcap = lcap ? lcap * 2 : 16; list = realloc(list, lcap * sizeof(ArtistMixAgg *)); }
        list[lc++] = a;
    }
    if (lc > 1) qsort(list, lc, sizeof(ArtistMixAgg *), cmp_artist_mix_agg);
    if ((int)lc > max_artists) lc = (size_t)max_artists;
    StringMap used_slugs = {0};
    for (size_t ai = 0; ai < lc; ++ai) {
        ArtistMixAgg *a = list[ai];
        PtdVec tracks = {0};
        for (size_t i = 0; i < a->tracks.cap; ++i) {
            if (!a->tracks.entries[i].key) continue;
            PlaylistTrackData *d = map_get(&all, a->tracks.entries[i].key);
            if (d) VEC_APPEND(tracks, *d);
        }
        if (tracks.count > 1) qsort(tracks.items, tracks.count, sizeof(PlaylistTrackData), cmp_ptd_genre_track);
        if ((int)tracks.count > track_limit) tracks.count = (size_t)track_limit;
        if (tracks.count == 0) continue;
        for (size_t i = 0; i < tracks.count; ++i) {
            char *dur = t_dur(tracks.items[i].Time);
            tracks.items[i].Detail = xfmt("%d plays · %s listened", tracks.items[i].Plays, dur);
            free(dur);
        }
        ArtistPlaylistData ad = {0};
        ad.Name = xstrdup(a->name);
        ad.Slug = unique_playlist_slug(a->name, "artist", &used_slugs);
        ad.Description = xfmt("Essential tracks by %s from your listening history, ranked by plays and listening time.", a->name);
        ad.TrackCount = (int)tracks.count;
        double total = 0;
        for (size_t i = 0; i < tracks.count; ++i) total += tracks.items[i].Time;
        ad.TotalTime = total;
        ad.Tracks = tracks;
        VEC_APPEND(out, ad);
    }
    free(list);
    return out;
}

typedef struct GenreAgg { char *name; StringMap tracks; int plays; double time; } GenreAgg;

static int cmp_genre_agg(const void *a, const void *b)
{
    const GenreAgg *x = *(GenreAgg *const *)a, *y = *(GenreAgg *const *)b;
    if (x->time != y->time) return x->time > y->time ? -1 : 1;
    if (x->plays != y->plays) return y->plays - x->plays;
    char *lx = t_lower_utf8(x->name), *ly = t_lower_utf8(y->name);
    int c = strcmp(lx, ly);
    free(lx); free(ly);
    return c;
}

static GenrePlaylistDataVec build_genre_mixes(const PlayVec *plays, GenreCache *genres, int max_genres, int track_limit)
{
    GenrePlaylistDataVec out = {0};
    if (!genres || plays->count == 0) return out;
    if (max_genres <= 0) max_genres = GENRE_MIX_LIMIT;
    if (track_limit <= 0) track_limit = GENRE_MIX_TRACK_LIMIT;
    StringMap all = {0};
    for (size_t i = 0; i < plays->count; ++i) {
        PlaylistTrackData *d = playlist_accumulator(&all, &plays->items[i]);
        add_play_to_data(d, &plays->items[i]);
    }
    StringMap by_genre = {0};
    for (size_t i = 0; i < all.cap; ++i) {
        if (!all.entries[i].key) continue;
        const char *key = all.entries[i].key;
        PlaylistTrackData *d = all.entries[i].val;
        StrVec artist_ids = {0};
        genre_artist_ids_p(&d->ArtistNames, d->ArtistName, &artist_ids);
        char *tid = t_track_cache_id(key);
        char *aid = t_album_cache_id(d->AlbumKey);
        StrVec raw_labels = {0};
        musicStats_genre_for(genres, tid, aid, &artist_ids, &raw_labels, NULL, NULL);
        free(tid); free(aid);
        StringMap seen_label = {0};
        StrVec labels = {0};
        for (size_t li = 0; li < raw_labels.count; ++li) {
            char *label = clean_space(raw_labels.items[li] ? raw_labels.items[li] : "");
            if (*label) {
                char *lk = t_lower_utf8(label);
                if (!map_has(&seen_label, lk)) { map_set_bool(&seen_label, lk, true); VEC_APPEND(labels, label); }
                else free(label);
                free(lk);
            } else free(label);
            free(raw_labels.items[li]);
        }
        free(raw_labels.items);
        for (size_t li = 0; li < labels.count; ++li) {
            char *label = labels.items[li];
            char *lower = t_lower_utf8(label);
            GenreAgg *g = map_get(&by_genre, lower);
            if (!g) {
                g = xcalloc(1, sizeof(GenreAgg));
                g->name = xstrdup(label);
                map_set(&by_genre, lower, g);
            }
            if (!map_has(&g->tracks, key)) {
                PlaylistTrackData *cp = xcalloc(1, sizeof(PlaylistTrackData));
                *cp = *d;
                map_set(&g->tracks, key, cp);
                g->plays += d->Plays;
                g->time += d->Time;
            }
            free(lower);
            free(label);
        }
        free(labels.items);
        for (size_t ai = 0; ai < artist_ids.count; ++ai) free(artist_ids.items[ai]);
        free(artist_ids.items);
    }
    GenreAgg **list = NULL; size_t lc = 0, lcap = 0;
    for (size_t i = 0; i < by_genre.cap; ++i) {
        if (!by_genre.entries[i].key) continue;
        GenreAgg *g = by_genre.entries[i].val;
        if (map_count(&g->tracks) == 0) continue;
        if (lc == lcap) { lcap = lcap ? lcap * 2 : 32; list = realloc(list, lcap * sizeof(GenreAgg *)); }
        list[lc++] = g;
    }
    if (lc > 1) qsort(list, lc, sizeof(GenreAgg *), cmp_genre_agg);
    if ((int)lc > max_genres) lc = (size_t)max_genres;
    StringMap used_slugs = {0};
    for (size_t gi = 0; gi < lc; ++gi) {
        GenreAgg *g = list[gi];
        PtdVec tracks = {0};
        for (size_t i = 0; i < g->tracks.cap; ++i) {
            if (!g->tracks.entries[i].key) continue;
            PlaylistTrackData *d = g->tracks.entries[i].val;
            d->Detail = xfmt("%d total plays", d->Plays);
            VEC_APPEND(tracks, *d);
        }
        if (tracks.count > 1) qsort(tracks.items, tracks.count, sizeof(PlaylistTrackData), cmp_ptd_genre_track);
        if ((int)tracks.count > track_limit) tracks.count = (size_t)track_limit;
        char *slug = unique_playlist_slug(g->name, "genre", &used_slugs);
        GenrePlaylistData gd = {0};
        gd.Name = xstrdup(g->name);
        gd.Slug = slug;
        gd.Description = xfmt("Top tracks tagged %s by plays and listening time.", g->name);
        gd.TrackCount = (int)tracks.count;
        double total = 0;
        for (size_t i = 0; i < tracks.count; ++i) total += tracks.items[i].Time;
        gd.TotalTime = total;
        gd.Tracks = tracks;
        VEC_APPEND(out, gd);
    }
    free(list);
    return out;
}

static const char *artwork_file_for_entries(const StringMap *entries, const char *album_key, const char *track_key)
{
    if (!entries) return NULL;
    ArtworkEntry *e = map_get(entries, album_key ? album_key : "");
    if (e && e->File && *e->File) return e->File;
    e = map_get(entries, track_key ? track_key : "");
    if (e && e->File && *e->File) return e->File;
    return NULL;
}

static char *playlist_artwork_url(const char *page_dir, const char *art_dir, const StringMap *entries, const char *album_key, const char *track_key)
{
    const char *file = artwork_file_for_entries(entries, album_key, track_key);
    if (!file) return xstrdup("");
    char *ad = trim_dup(art_dir ? art_dir : "");
    if (!*ad) { free(ad); return xstrdup(""); }
    char *target = t_path_join(ad, file);
    char *rel = t_rel_url(page_dir, target);
    free(ad); free(target);
    return rel;
}

static char *playlist_track_url(const PlaylistTrackData *d, const StringMap *links)
{
    if (t_equal_fold(d->Source, "youtube")) {
        char *u = trim_dup(d->SourceURL ? d->SourceURL : "");
        if (*u) return u;
        free(u);
    }
    char *lf = trim_dup(d->TrackLastFM ? d->TrackLastFM : "");
    if (*lf) return lf;
    free(lf);
    if (links) {
        const char *artists[2] = {d->ArtistName, d->Artist};
        for (int i = 0; i < 2; ++i) {
            char *k = t_lastfm_track_key(artists[i], d->Release, d->Name);
            const char *u = map_get_cstr(links, k);
            free(k);
            if (u && *u) return xstrdup(u);
        }
    }
    return xstrdup("");
}

static PlaylistTrackVec convert_playlist_tracks(const PtdVec *data, const char *page_dir, const char *art_dir,
                                                const StringMap *entries, const StringMap *links)
{
    PlaylistTrackVec out = {0};
    for (size_t i = 0; i < data->count; ++i) {
        const PlaylistTrackData *d = &data->items[i];
        PlaylistTrack t = {0};
        t.Rank = (int)i + 1;
        t.Name = xstrdup(d->Name ? d->Name : "");
        t.Artist = xstrdup(d->Artist ? d->Artist : "");
        t.Album = xstrdup(d->Album ? d->Album : "");
        t.URL = playlist_track_url(d, links);
        t.Artwork = playlist_artwork_url(page_dir, art_dir, entries, d->AlbumKey, d->Key);
        t.Plays = d->Plays;
        t.Length = d->Duration;
        t.LengthLabel = t_dur(d->Duration);
        t.Detail = xstrdup(d->Detail ? d->Detail : "");
        t.Last = d->Last;
        t.LastLabel = t_go_date(d->Last);
        VEC_APPEND(out, t);
    }
    return out;
}

static Playlist make_playlist(const char *kind, const char *slug, const char *title, const char *heading,
                              const char *eyebrow, const char *description, const PtdVec *data,
                              const char *page_path, const char *link_dir, PlaylistConfig *cfg)
{
    Playlist pl = {0};
    char *page_dir = path_dir(page_path);
    const char *ld = (link_dir && *link_dir) ? link_dir : page_dir;
    pl.Tracks = convert_playlist_tracks(data, ld, cfg->ArtworkDir, &cfg->ArtworkEntries, &cfg->LastFMLinks);
    double total = 0; bool has_art = false;
    for (size_t i = 0; i < pl.Tracks.count; ++i) {
        total += pl.Tracks.items[i].Length;
        if (pl.Tracks.items[i].Artwork && *pl.Tracks.items[i].Artwork) has_art = true;
    }
    pl.Kind = xstrdup(kind);
    pl.Slug = xstrdup(slug);
    pl.Title = xstrdup(title);
    pl.Heading = xstrdup(heading);
    pl.Eyebrow = xstrdup(eyebrow);
    pl.Description = xstrdup(description);
    pl.TrackCount = (int)pl.Tracks.count;
    pl.TotalTime = total;
    pl.TotalTimeText = t_dur(total);
    pl.GeneratedText = t_go_datetime(cfg->Now);
    char *join = t_path_join(cfg->Dir, "playlist.css");
    pl.CSSPath = t_rel_url(ld, join);
    free(join);
    pl.HomeURL = (cfg->OutputPath && *cfg->OutputPath) ? t_rel_url(ld, cfg->OutputPath) : xstrdup("");
    pl.RawTracksURL = xstrdup("tracks.txt");
    pl.HasArtwork = has_art;
    if (cfg && cfg->DynamicTheme) {
        for (size_t i = 0; i < data->count; ++i) {
            const PlaylistTrackData *d = &data->items[i];
            const char *file = artwork_file_for_entries(&cfg->ArtworkEntries, d->AlbumKey, d->Key);
            if (!file || !*file) continue;
            char *path = (cfg->ArtworkDir && *cfg->ArtworkDir) ? t_path_join(cfg->ArtworkDir, file) : xstrdup(file);
            bool ok = musicStats_theme_from_artwork(path, d->Name, d->Artist,
                                                    &pl.ThemeCSS, &pl.ThemeColorLight,
                                                    &pl.ThemeColorDark, &pl.ThemeFrom);
            free(path);
            if (ok) break;
        }
    }
    free(page_dir);
    return pl;
}

static PlaylistSummary summarize_playlist(Playlist *pl, const char *out_dir, const char *page_path,
                                          const char *tracks_path, const PtdVec *data, PlaylistConfig *cfg)
{
    PlaylistSummary s = {0};
    s.Title = xstrdup(pl->Title ? pl->Title : "");
    s.Eyebrow = xstrdup(pl->Eyebrow ? pl->Eyebrow : "");
    s.Description = xstrdup(pl->Description ? pl->Description : "");
    s.URL = t_rel_url(out_dir, page_path);
    s.TracksURL = t_rel_url(out_dir, tracks_path);
    s.TrackCount = pl->TrackCount;
    s.TotalTime = pl->TotalTime;
    for (size_t i = 0; i < data->count && i < 3; ++i) {
        char *nm = clean_space(data->items[i].Name ? data->items[i].Name : "");
        if (*nm) VEC_APPEND(s.Preview, nm); else free(nm);
    }
    for (size_t i = 0; i < data->count; ++i) {
        char *art = playlist_artwork_url(out_dir, cfg->ArtworkDir, &cfg->ArtworkEntries, data->items[i].AlbumKey, data->items[i].Key);
        if (*art) { s.Artwork = art; break; }
        free(art);
    }
    if (!s.Artwork) s.Artwork = xstrdup("");
    return s;
}

static bool write_playlist_page_impl(Playlist *pl, const char *page_path, char **err)
{
    Buffer buf = {0};
    if (!musicStats_render_playlist_page(pl, &buf)) { if (err) *err = xstrdup("render playlist template"); free(buf.data); return false; }
    if (!t_write_atomic(page_path, buf.data ? buf.data : "", buf.len, err)) { free(buf.data); return false; }
    free(buf.data);
    char *page_dir = path_dir(page_path);
    char *tracks_path = t_path_join(page_dir, "tracks.txt");
    free(page_dir);
    char *tl = musicStats_format_tracklist(pl->Title, &pl->Tracks);
    bool ok = t_write_atomic(tracks_path, tl, strlen(tl), err);
    free(tl); free(tracks_path);
    return ok;
}

static int cmp_ptd_year_track(const void *a, const void *b)
{
    const PlaylistTrackData *x = a, *y = b;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    if (x->Time != y->Time) return x->Time > y->Time ? -1 : 1;
    int lc = t_compare_time(x->Last, y->Last);
    if (lc != 0) return lc > 0 ? -1 : 1;
    char *lx = t_lower_utf8(x->Name), *ly = t_lower_utf8(y->Name);
    int c = strcmp(lx, ly);
    free(lx); free(ly);
    if (c != 0) return c;
    return strcmp(x->Artist ? x->Artist : "", y->Artist ? y->Artist : "");
}

static PtdVec build_year_playlist_tracks(const PlayVec *plays, int year, int limit)
{
    PtdVec out = {0};
    if (!plays || year <= 0) return out;
    if (limit <= 0) limit = YEAR_PLAYLIST_LIMIT;
    StringMap accs = {0};
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        if (t_local_year(p->Played) != year) continue;
        PlaylistTrackData *d = playlist_accumulator(&accs, p);
        add_play_to_data(d, p);
    }
    for (size_t i = 0; i < accs.cap; ++i) {
        if (!accs.entries[i].key) continue;
        PlaylistTrackData *d = accs.entries[i].val;
        d->Detail = xfmt("%d plays in %d · %d repeat days", d->Plays, year, (int)map_count(&d->Days));
        VEC_APPEND(out, *d);
    }
    if (out.count > 1) qsort(out.items, out.count, sizeof(PlaylistTrackData), cmp_ptd_year_track);
    if ((int)out.count > limit) out.count = (size_t)limit;
    return out;
}

bool musicStats_generate_year_playlist(const PlayVec *plays, int year, const char *review_dir,
                                 const char *output_path, const char *artwork_dir,
                                 const StringMap *artwork_entries, const StringMap *lastfm_links,
                                 bool dynamic_theme, Time now, int *track_count_out,
                                 double *total_time_out, char **err)
{
    if (track_count_out) *track_count_out = 0;
    if (total_time_out) *total_time_out = 0;
    if (!review_dir || !*review_dir) {
        if (err) *err = xstrdup("empty year review directory");
        return false;
    }
    char *review_abs = path_abs(review_dir);
    char *play_dir = t_path_join(review_abs, "playlist");
    if (!t_mkdir_all(play_dir)) {
        if (err) *err = xfmt("create year playlist directory: %s", strerror(errno));
        free(play_dir); free(review_abs);
        return false;
    }
    char *css_path = t_path_join(play_dir, "playlist.css");
    char *werr = NULL;
    if (!t_write_atomic(css_path, musicStats_playlist_css, musicStats_playlist_css_len, &werr)) {
        if (err) *err = xfmt("write year playlist stylesheet: %s", werr ? werr : "unknown");
        free(werr); free(css_path); free(play_dir); free(review_abs);
        return false;
    }
    free(css_path);
    char *page_path = t_path_join(play_dir, "index.html");
    PtdVec data = build_year_playlist_tracks(plays, year, YEAR_PLAYLIST_LIMIT);
    char *title = xfmt("%d in music", year);
    char *eyebrow = xfmt("Year in Review · %d", year);
    char *desc = xfmt("The most-played tracks of %d, ranked by plays and listening time.", year);
    PlaylistConfig cfg = {0};
    cfg.OutputPath = output_path && *output_path ? path_abs(output_path) : xstrdup("");
    cfg.Dir = xstrdup(play_dir);
    cfg.ArtworkDir = artwork_dir && *artwork_dir ? path_abs(artwork_dir) : xstrdup("");
    cfg.Now = now.valid ? now : t_now_time();
    if (artwork_entries) cfg.ArtworkEntries = *artwork_entries;
    if (lastfm_links) cfg.LastFMLinks = *lastfm_links;
    cfg.DynamicTheme = dynamic_theme;
    Playlist pl = make_playlist("year", "year", title, title, eyebrow, desc, &data, page_path, "", &cfg);
    bool ok = write_playlist_page_impl(&pl, page_path, err);
    if (ok) {
        if (track_count_out) *track_count_out = pl.TrackCount;
        if (total_time_out) *total_time_out = pl.TotalTime;
    }
    free(title); free(eyebrow); free(desc);
    free(cfg.OutputPath); free(cfg.Dir); free(cfg.ArtworkDir);
    free(page_path); free(play_dir); free(review_abs);
    return ok;
}

static bool ensure_relative_symlink_impl(const char *link_path, const char *target, char **err)
{
    char *abs_link = path_abs(link_path);
    char *abs_target = path_abs(target);
    bool same = strcmp(abs_link, abs_target) == 0;
    if (!same) {
        char *dir = path_dir(abs_link);
        char *rel = path_rel(dir, abs_target);
        char *tgt;
        if (!rel || !*rel) { free(rel); tgt = xstrdup(abs_target); }
        else tgt = rel;
        for (char *p = tgt; *p; ++p) if (*p == '\\') *p = '/';
        char *ldir = path_dir(abs_link);
        t_mkdir_all(ldir);
        char *tmp = xfmt("%s/.musicStats-link-XXXXXX", ldir);
        int fd = mkstemp(tmp);
        if (fd < 0) {
            if (err) *err = xfmt("create temp link: %s", strerror(errno));
            free(tmp); free(ldir); free(tgt); free(dir); free(abs_link); free(abs_target);
            return false;
        }
        close(fd);
        unlink(tmp);
        if (symlink(tgt, tmp) != 0) {
            if (err) *err = xfmt("symlink %s -> %s: %s", abs_link, tgt, strerror(errno));
            free(tmp); free(ldir); free(tgt); free(dir); free(abs_link); free(abs_target);
            return false;
        }
        if (rename(tmp, abs_link) != 0) {
            if (err) *err = xfmt("rename symlink %s: %s", abs_link, strerror(errno));
            unlink(tmp);
            free(tmp); free(ldir); free(tgt); free(dir); free(abs_link); free(abs_target);
            return false;
        }
        free(tmp); free(ldir); free(tgt); free(dir);
    }
    free(abs_link); free(abs_target);
    return true;
}

static bool update_symlink_atomic_impl(const char *link_path, const char *target, char **err)
{
    char *dir = path_dir(link_path);
    t_mkdir_all(dir);
    char *tmp = xfmt("%s/.musicStats-link-XXXXXX", dir);
    int fd = mkstemp(tmp);
    if (fd < 0) { if (err) *err = xfmt("create temp link: %s", strerror(errno)); free(tmp); free(dir); return false; }
    close(fd);
    unlink(tmp);
    if (symlink(target, tmp) != 0) {
        if (err) *err = xfmt("symlink: %s", strerror(errno));
        free(tmp); free(dir); return false;
    }
    if (rename(tmp, link_path) != 0) {
        if (err) *err = xfmt("rename symlink: %s", strerror(errno));
        unlink(tmp); free(tmp); free(dir); return false;
    }
    free(tmp); free(dir);
    return true;
}

static bool parse_date_key_local(const char *key, Time *out)
{
    int y, m, d;
    if (!key || strlen(key) != 10) return false;
    if (sscanf(key, "%4d-%2d-%2d", &y, &m, &d) != 3) return false;
    if (key[4] != '-' || key[7] != '-') return false;
    struct tm tm; memset(&tm, 0, sizeof(tm));
    tm.tm_year = y - 1900; tm.tm_mon = m - 1; tm.tm_mday = d;
    tm.tm_isdst = -1;
    time_t sec = mktime(&tm);
    struct tm check; localtime_r(&sec, &check);
    if (check.tm_year != y - 1900 || check.tm_mon != m - 1 || check.tm_mday != d) return false;
    *out = (Time){ .sec = (int64_t)sec, .nsec = 0, .valid = true };
    return true;
}

static int cmp_cstr(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static char **existing_daylist_dates(const char *daylist_dir, size_t *count_out)
{
    *count_out = 0;
    DIR *dir = opendir(daylist_dir);
    if (!dir) return NULL;
    StrVec names = {0};
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        const char *name = de->d_name;
        if (strlen(name) != 10) continue;
        Time dt;
        if (!parse_date_key_local(name, &dt)) continue;
        char *ip = t_path_join(daylist_dir, name);
        char *ix = t_path_join(ip, "index.html");
        bool exists = t_file_exists(ix);
        free(ip); free(ix);
        if (exists) VEC_APPEND(names, xstrdup(name));
    }
    closedir(dir);
    if (names.count > 1) qsort(names.items, names.count, sizeof(char *), cmp_cstr);
    *count_out = names.count;
    return names.items;
}

bool musicStats_generate_playlists(const PlayVec *plays, PlaylistConfig *cfg, PlaylistSummaryVec *summaries,
                             PlaylistSummaryVec *artist_playlists, PlaylistSummaryVec *genre_playlists,
                             DaylistLinkVec *daylist_archive, char **dir_label, char **err)
{
    PlaylistSummaryVec local_summaries = {0}, local_artists = {0}, local_genres = {0};
    DaylistLinkVec local_archive = {0};
    if (!cfg->Now.valid) cfg->Now = t_now_time();
    char *out_dir;
    if (cfg->OutputPath && *cfg->OutputPath) {
        char *ap = path_abs(cfg->OutputPath);
        free(cfg->OutputPath);
        cfg->OutputPath = ap;
        out_dir = path_dir(cfg->OutputPath);
    } else {
        out_dir = xstrdup("");
    }
    char *play_dir = path_abs(cfg->Dir ? cfg->Dir : "");
    free(cfg->Dir); cfg->Dir = xstrdup(play_dir);
    if (cfg->ArtworkDir && *cfg->ArtworkDir) { char *aa = path_abs(cfg->ArtworkDir); free(cfg->ArtworkDir); cfg->ArtworkDir = aa; }
    if (dir_label) *dir_label = xstrdup(play_dir);
    char *werr = NULL;
    char *today_key = NULL, *latest_key = NULL, *recent_date = NULL;
    char *daylist_dir = NULL;
    if (!t_mkdir_all(play_dir)) { if (err) *err = xfmt("create playlists directory: %s", strerror(errno)); free(out_dir); free(play_dir); return false; }
    char *css_path = t_path_join(play_dir, "playlist.css");
    if (!t_write_atomic(css_path, musicStats_playlist_css, musicStats_playlist_css_len, &werr)) {
        if (err) *err = xfmt("write playlist stylesheet: %s", werr ? werr : "unknown");
        free(werr); free(css_path); free(out_dir); free(play_dir); return false;
    }
    free(css_path);
    bool ok = false;
    Time anchor = latest_play_time(plays);
    recent_date = anchor.valid ? t_go_date(anchor) : xstrdup("");

    #define WRITE_SUMMARY(KIND, SLUG, TITLE, HEADING, EYEBROW, DESC, DATA, PAGE_PATH, DEST) do { \
        char *ld = path_dir(PAGE_PATH); \
        Playlist pl = make_playlist(KIND, SLUG, TITLE, HEADING, EYEBROW, DESC, &(DATA), PAGE_PATH, "", cfg); \
        char *tracks_path = t_path_join(ld, "tracks.txt"); \
        PlaylistSummary sum = summarize_playlist(&pl, out_dir, PAGE_PATH, tracks_path, &(DATA), cfg); \
        if (!write_playlist_page_impl(&pl, PAGE_PATH, &werr)) { \
            if (err) *err = werr ? werr : xstrdup("write playlist failed"); else free(werr); \
            free(tracks_path); free(ld); goto cleanup; \
        } \
        VEC_APPEND(DEST, sum); \
        free(tracks_path); free(ld); \
    } while (0)

    char *on_repeat_desc = recent_date[0] ? xfmt("The most repeated tracks from the last 30 days of listening, through %s.", recent_date)
                                           : xstrdup("The most repeated tracks from the last 30 days of listening.");
    PtdVec on_repeat_data = build_on_repeat(plays, anchor, ON_REPEAT_LIMIT);
    char *on_repeat_dir = t_path_join(play_dir, "on-repeat");
    char *on_repeat_path = t_path_join(on_repeat_dir, "index.html");
    WRITE_SUMMARY("on-repeat", "on-repeat", "On Repeat", "On Repeat", "Playlist · Last 30 days", on_repeat_desc, on_repeat_data, on_repeat_path, local_summaries);
    free(on_repeat_path); free(on_repeat_dir); free(on_repeat_desc);

    PtdVec rewind_data = build_repeat_rewind(plays, anchor, REPEAT_REWIND_LIMIT);
    char *rewind_dir = t_path_join(play_dir, "repeat-rewind");
    char *rewind_path = t_path_join(rewind_dir, "index.html");
    WRITE_SUMMARY("repeat-rewind", "repeat-rewind", "Repeat Rewind", "Repeat Rewind", "Playlist · Past favorites",
                  "Past favorites ranked across your listening history before the last 30 days.", rewind_data, rewind_path, local_summaries);
    free(rewind_path); free(rewind_dir);

    daylist_dir = t_path_join(play_dir, "daylist");
    if (!t_mkdir_all(daylist_dir)) { if (err) *err = xfmt("create daylist directory: %s", strerror(errno)); goto cleanup; }
    {
        char *css = t_path_join(daylist_dir, "playlist.css");
        if (!t_write_atomic(css, musicStats_playlist_css, musicStats_playlist_css_len, &werr)) {
            if (err) *err = xfmt("write daylist stylesheet: %s", werr ? werr : "unknown");
            free(werr); werr = NULL; free(css); goto cleanup;
        }
        free(css);
    }
    if (cfg->OutputPath && *cfg->OutputPath) {
        char *home = t_path_join(play_dir, "home.html");
        if (!ensure_relative_symlink_impl(home, cfg->OutputPath, &werr)) { if (err) *err = xfmt("link playlist home: %s", werr ? werr : "unknown"); free(werr); werr = NULL; free(home); goto cleanup; }
        free(home);
        char *dhome = t_path_join(daylist_dir, "home.html");
        if (!ensure_relative_symlink_impl(dhome, cfg->OutputPath, &werr)) { if (err) *err = xfmt("link daylist home: %s", werr ? werr : "unknown"); free(werr); werr = NULL; free(dhome); goto cleanup; }
        free(dhome);
    }
    if (cfg->ArtworkDir && *cfg->ArtworkDir) {
        char *art_alias = t_path_join(play_dir, "artwork");
        if (!ensure_relative_symlink_impl(art_alias, cfg->ArtworkDir, &werr)) { if (err) *err = xfmt("link playlist artwork: %s", werr ? werr : "unknown"); free(werr); werr = NULL; free(art_alias); goto cleanup; }
        char *dart = t_path_join(daylist_dir, "artwork");
        if (!ensure_relative_symlink_impl(dart, art_alias, &werr)) { if (err) *err = xfmt("link daylist artwork: %s", werr ? werr : "unknown"); free(werr); werr = NULL; free(dart); free(art_alias); goto cleanup; }
        free(dart); free(art_alias);
    }
    {
        Time today = t_date_local(t_local_year(cfg->Now), t_local_month(cfg->Now), t_local_day(cfg->Now));
        today_key = t_date_key(today);
    }
    StrVec dates = {0};
    if (cfg->RebuildAll) {
        StringMap seen = {0};
        for (size_t i = 0; i < plays->count; ++i) {
            if (t_after(plays->items[i].Played, cfg->Now)) continue;
            char *k = t_date_key(plays->items[i].Played);
            if (!map_has(&seen, k)) { map_set_bool(&seen, k, true); VEC_APPEND(dates, k); }
            else free(k);
        }
        if (!map_has(&seen, today_key)) VEC_APPEND(dates, xstrdup(today_key));
        if (dates.count > 1) qsort(dates.items, dates.count, sizeof(char *), cmp_cstr);
    } else {
        char *tdir = t_path_join(daylist_dir, today_key);
        char *tpage = t_path_join(tdir, "index.html");
        bool exists = t_file_exists(tpage);
        free(tdir); free(tpage);
        if (!exists || cfg->RefreshToday) VEC_APPEND(dates, xstrdup(today_key));
    }
    for (size_t di = 0; di < dates.count; ++di) {
        const char *key = dates.items[di];
        Time date;
        if (!parse_date_key_local(key, &date)) continue;
        DaylistContext dctx;
        PtdVec data = build_daylist(plays, date, cfg->Now, DAYLIST_LIMIT, &dctx);
        char *date_s = t_go_date(date);
        char *title = xfmt("Daylist — %s · %s", dctx.Label, date_s);
        char *eyebrow = xfmt("Daylist · %s", key);
        char *part_lower = t_lower_utf8(dctx.Part);
        char *desc = xfmt("A contextual mix for %s %s, blending that day's plays with tracks you favor at this weekday and time of day.", dctx.Weekday, part_lower);
        char *pdir = t_path_join(daylist_dir, key);
        char *ppath = t_path_join(pdir, "index.html");
        PlaylistConfig day_cfg = *cfg;
        if (cfg->ArtworkDir && *cfg->ArtworkDir) day_cfg.ArtworkDir = t_path_join(play_dir, "artwork");
        else day_cfg.ArtworkDir = xstrdup("");
        Playlist pl = make_playlist("daylist", "daylist", title, dctx.Label, eyebrow, desc, &data, ppath, daylist_dir, &day_cfg);
        if (cfg->OutputPath && *cfg->OutputPath) { free(pl.HomeURL); pl.HomeURL = xstrdup("../home.html"); }
        free(pl.DateKey); pl.DateKey = xstrdup(key);
        if (!write_playlist_page_impl(&pl, ppath, &werr)) {
            if (err) *err = werr ? werr : xstrdup("write playlist failed"); else free(werr); werr = NULL;
            free(part_lower); free(desc); free(eyebrow); free(title); free(date_s); free(ppath); free(pdir); free(day_cfg.ArtworkDir);
            free(dates.items); goto cleanup;
        }
        free(part_lower); free(desc); free(eyebrow); free(title); free(date_s); free(ppath); free(pdir); free(day_cfg.ArtworkDir);
    }
    free(dates.items);

    size_t ndates = 0;
    char **existing = existing_daylist_dates(daylist_dir, &ndates);
    latest_key = ndates > 0 ? xstrdup(existing[ndates - 1]) : xstrdup("");
    for (size_t i = 0; i < ndates; ++i) free(existing[i]);
    free(existing);
    if (*latest_key) {
        char *target = t_path_join(latest_key, "index.html");
        char *link = t_path_join(daylist_dir, "index.html");
        if (!update_symlink_atomic_impl(link, target, &werr)) {
            if (err) *err = xfmt("update daylist latest symlink: %s", werr ? werr : "unknown");
            free(werr); werr = NULL; free(link); free(target); goto cleanup;
        }
        free(link); free(target);
        char *latest_tracks = t_path_join(latest_key, "tracks.txt");
        char *lt_full = t_path_join(daylist_dir, latest_tracks);
        if (t_file_exists(lt_full)) {
            char *tlink = t_path_join(daylist_dir, "tracks.txt");
            if (!update_symlink_atomic_impl(tlink, latest_tracks, &werr)) {
                if (err) *err = xfmt("update daylist tracklist symlink: %s", werr ? werr : "unknown");
                free(werr); werr = NULL; free(tlink); free(lt_full); free(latest_tracks); goto cleanup;
            }
            free(tlink);
        }
        free(lt_full); free(latest_tracks);
    }
    if (*latest_key) {
        Time date;
        if (parse_date_key_local(latest_key, &date)) {
            DaylistContext dctx;
            PtdVec data = build_daylist(plays, date, cfg->Now, DAYLIST_LIMIT, &dctx);
            char *date_s = t_go_date(date);
            char *title = xfmt("Daylist — %s · %s", dctx.Label, date_s);
            char *part_lower = t_lower_utf8(dctx.Part);
            char *desc = xfmt("A contextual mix for %s %s, blending that day's plays with tracks you favor at this weekday and time of day.", dctx.Weekday, part_lower);
            char *page_dir = t_path_join(daylist_dir, latest_key);
            char *pp = t_path_join(page_dir, "index.html");
            Playlist pl = make_playlist("daylist", "daylist", title, dctx.Label, "", desc, &data, pp, "", cfg);
            free(pl.Eyebrow);
            pl.Eyebrow = xfmt("Daylist · %s", latest_key);
            char *idx_link = t_path_join(daylist_dir, "index.html");
            char *tr_link = t_path_join(daylist_dir, "tracks.txt");
            PlaylistSummary sum = summarize_playlist(&pl, out_dir, idx_link, tr_link, &data, cfg);
            VEC_APPEND(local_summaries, sum);
            free(idx_link); free(tr_link); free(pp); free(page_dir);
            free(part_lower); free(desc); free(title); free(date_s);
            size_t ent_count = 0;
            char **edates = existing_daylist_dates(daylist_dir, &ent_count);
            for (size_t i = 0; i < ent_count; ++i) {
                Time dt;
                if (!parse_date_key_local(edates[i], &dt)) continue;
                char *label_date = t_go_date(dt);
                char *wd = t_go_weekday(dt);
                char *mon3 = xstrndup(wd, 3);
                DaylistLink dl = {0};
                dl.Date = xstrdup(edates[i]);
                dl.Label = xfmt("%s · %s", mon3, label_date);
                char *dp = t_path_join(daylist_dir, edates[i]);
                char *ip = t_path_join(dp, "index.html");
                dl.URL = t_rel_url(out_dir, ip);
                free(dp); free(ip); free(mon3); free(wd); free(label_date);
                VEC_APPEND(local_archive, dl);
            }
            for (size_t i = 0; i < ent_count; ++i) free(edates[i]);
            free(edates);
            if (local_archive.count > 1) {
                for (size_t i = 1; i < local_archive.count; ++i) {
                    DaylistLink cur = local_archive.items[i]; size_t j = i;
                    while (j > 0 && strcmp(cur.Date, local_archive.items[j - 1].Date) > 0) { local_archive.items[j] = local_archive.items[j - 1]; j--; }
                    local_archive.items[j] = cur;
                }
            }
        }
    }
    ArtistPlaylistDataVec artist_mixes = build_artist_playlists(plays, ARTIST_PLAYLIST_LIMIT, ARTIST_PLAYLIST_TRACK_LIMIT);
    for (size_t i = 0; i < artist_mixes.count; ++i) {
        ArtistPlaylistData *am = &artist_mixes.items[i];
        char *adir = t_path_join(play_dir, "artist");
        char *sdir = t_path_join(adir, am->Slug);
        char *pp = t_path_join(sdir, "index.html");
        char *title = xfmt("This Is %s", am->Name);
        WRITE_SUMMARY("artist", am->Slug, title, title, "Artist Playlist", am->Description, am->Tracks, pp, local_artists);
        free(title); free(pp); free(sdir); free(adir);
    }
    GenrePlaylistDataVec mixes = build_genre_mixes(plays, cfg->Genres, GENRE_MIX_LIMIT, GENRE_MIX_TRACK_LIMIT);
    for (size_t i = 0; i < mixes.count; ++i) {
        GenrePlaylistData *gm = &mixes.items[i];
        char *gdir = t_path_join(play_dir, "genre");
        char *sdir = t_path_join(gdir, gm->Slug);
        char *pp = t_path_join(sdir, "index.html");
        char *title = xfmt("%s Mix", gm->Name);
        WRITE_SUMMARY("genre", gm->Slug, title, gm->Name, "Genre Mix", gm->Description, gm->Tracks, pp, local_genres);
        free(title); free(pp); free(sdir); free(gdir);
    }
    ok = true;
cleanup:
    free(today_key);
    free(latest_key);
    free(recent_date);
    free(daylist_dir);
    free(play_dir);
    free(out_dir);
    if (ok) {
        if (summaries) *summaries = local_summaries;
        if (artist_playlists) *artist_playlists = local_artists;
        if (genre_playlists) *genre_playlists = local_genres;
        if (daylist_archive) *daylist_archive = local_archive;
    }
    return ok;
    #undef WRITE_SUMMARY
}
