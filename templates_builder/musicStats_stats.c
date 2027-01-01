#define _GNU_SOURCE
#include "musicStats.h"

/* ========================================================================== */
/* Aggregation helpers                                                        */
/* ========================================================================== */

typedef struct ArtistAgg {
    char *Name;
    int Plays;
    double Time;
    StringMap Tracks;
    StringMap Albums;
} ArtistAgg;

typedef struct AlbumAgg {
    char *Name;
    char *Artist;
    char *ArtistName;
    char *Release;
    int Plays;
    double Time;
    StringMap Tracks;
} AlbumAgg;

typedef struct TrackAgg {
    char *Key;
    char *AlbumKey;
    char *Name;
    char *Artist;
    char *ArtistName;
    char *Album;
    char *Release;
    int Plays;
    double Time;
    Time First;
    Time Last;
    char *Source;
    char *SourceURL;
} TrackAgg;

typedef struct DayAgg {
    Time Date;
    int Plays;
    double Time;
    Time First;
    Time Last;
    StringMap Artists;
    StringMap Tracks;
    int NewArtists;
    int NewTracks;
} DayAgg;

typedef struct MonthAgg {
    Time Month;
    int Plays;
    double Time;
    StringMap Artists;
    StringMap Tracks;
} MonthAgg;

typedef struct ClientAgg {
    char *Name;
    int Plays;
    double Time;
} ClientAgg;

typedef struct BucketAgg {
    char *Label;
    int Plays;
    double Time;
} BucketAgg;

typedef struct TrackDayAgg {
    char *Key;
    char *Track;
    char *Artist;
    Time Date;
    int Plays;
} TrackDayAgg;

typedef struct ArtistDayAgg {
    char *Artist;
    Time Date;
    int Plays;
} ArtistDayAgg;

typedef struct RepeatAgg {
    StringMap Days;
    int RepeatDays;
    int RepeatPlays;
    Time BestDay;
    int BestDayPlays;
} RepeatAgg;

static bool t_is_zero(Time t) { return !t.valid; }

static char *utc_date_key(Time t)
{
    time_t s = (time_t)t.sec; struct tm tm; gmtime_r(&s, &tm);
    return xfmt("%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}
static int utc_wday(Time t)
{
    time_t s = (time_t)t.sec; struct tm tm; gmtime_r(&s, &tm);
    return tm.tm_wday;
}
static int utc_day(Time t)
{
    time_t s = (time_t)t.sec; struct tm tm; gmtime_r(&s, &tm);
    return tm.tm_mday;
}
static char *utc_heatday(Time t)
{
    static const char *WD[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
    static const char *MO[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    time_t s = (time_t)t.sec; struct tm tm; gmtime_r(&s, &tm);
    return xfmt("%s, %s %d, %d", WD[tm.tm_wday], MO[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900);
}

static void *agg_map_get_or_new(StringMap *m, const char *key, size_t size)
{
    void *v = map_get(m, key);
    if (v) return v;
    void *n = xcalloc(1, size);
    map_set(m, key, n);
    return n;
}

static void put_map_key(StringMap *m, const char *key)
{
    map_set_bool(m, key, true);
}

/* ========================================================================== */
/* Page construction                                                          */
/* ========================================================================== */

static int cmp_artist_stat(const void *a, const void *b)
{
    const ArtistStat *x = a, *y = b;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    if (x->Time != y->Time) return x->Time > y->Time ? -1 : 1;
    return strcmp(t_safe(x->Name), t_safe(y->Name));
}
static int cmp_album_stat(const void *a, const void *b)
{
    const AlbumStat *x = a, *y = b;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    if (x->Time != y->Time) return x->Time > y->Time ? -1 : 1;
    int c = strcmp(t_safe(x->Name), t_safe(y->Name));
    if (c != 0) return c;
    return strcmp(t_safe(x->Artist), t_safe(y->Artist));
}
static int cmp_track_stat(const void *a, const void *b)
{
    const TrackStat *x = a, *y = b;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    if (x->Time != y->Time) return x->Time > y->Time ? -1 : 1;
    return strcmp(t_safe(x->Name), t_safe(y->Name));
}
static int cmp_repeat_stat(const void *a, const void *b)
{
    const RepeatStat *x = a, *y = b;
    if (x->RepeatPlays != y->RepeatPlays) return y->RepeatPlays - x->RepeatPlays;
    if (x->RepeatDays != y->RepeatDays) return y->RepeatDays - x->RepeatDays;
    if (x->BestDayPlays != y->BestDayPlays) return y->BestDayPlays - x->BestDayPlays;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    if (x->Time != y->Time) return x->Time > y->Time ? -1 : 1;
    return strcmp(t_safe(x->Name), t_safe(y->Name));
}
static int cmp_client_stat(const void *a, const void *b)
{
    const ClientStat *x = a, *y = b;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    return strcmp(t_safe(x->Name), t_safe(y->Name));
}

static void limit_artists(ArtistStatVec *dst, ArtistStatVec *all, int n)
{
    size_t lim = (n < 0) ? 0 : (size_t)n;
    if (lim > all->count) lim = all->count;
    dst->items = all->items;
    dst->count = lim;
    dst->cap = 0;
}

static void build_buckets(BucketVec *out, BucketAgg *aggs, int n, const char *const *labels, const char *const *titles, int total)
{
    int max = 0;
    for (int i = 0; i < n; ++i) if (aggs[i].Plays > max) max = aggs[i].Plays;
    for (int i = 0; i < n; ++i) {
        Bucket b = {0};
        b.Label = xstrdup(t_safe(labels[i]));
        b.Plays = aggs[i].Plays;
        b.Time = aggs[i].Time;
        b.Share = t_percent((double)aggs[i].Plays, (double)total);
        b.Bar = t_percent((double)aggs[i].Plays, (double)max);
        b.ShowLabel = true;
        char *plays = t_num(aggs[i].Plays);
        char *dur = t_dur(aggs[i].Time);
        b.Title = xfmt("%s: %s plays · %s", t_safe(titles[i]), plays, dur);
        free(plays); free(dur);
        VEC_APPEND(*out, b);
    }
}

static void build_months_impl(MonthStatVec *out, StringMap *monthMap, Time startDate, Time endDate)
{
    if (map_count(monthMap) == 0) return;
    time_t s = (time_t)startDate.sec; struct tm stm; localtime_r(&s, &stm);
    time_t e = (time_t)endDate.sec; struct tm etm; localtime_r(&e, &etm);
    Time m = t_date_local(stm.tm_year + 1900, stm.tm_mon + 1, 1);
    Time endm = t_date_local(etm.tm_year + 1900, etm.tm_mon + 1, 1);
    int max = 0;
    while (!t_after(m, endm)) {
        char *key = t_month_key(m);
        MonthAgg *a = map_get(monthMap, key);
        MonthStat st = {0};
        st.Label = t_go_month(m);
        if (a) {
            st.Plays = a->Plays;
            st.Time = a->Time;
            st.Artists = (int)map_count(&a->Artists);
            st.Tracks = (int)map_count(&a->Tracks);
        }
        if (st.Plays > max) max = st.Plays;
        VEC_APPEND(*out, st);
        free(key);
        m = t_add_months(m, 1);
    }
    for (size_t i = 0; i < out->count; ++i) {
        MonthStat *st = &out->items[i];
        st->Bar = t_percent((double)st->Plays, (double)max);
        char *plays = t_num(st->Plays);
        char *dur = t_dur(st->Time);
        char *artists = t_num(st->Artists);
        char *tracks = t_num(st->Tracks);
        st->Title = xfmt("%s: %s plays · %s · %s artists · %s tracks", t_safe(st->Label), plays, dur, artists, tracks);
        free(plays); free(dur); free(artists); free(tracks);
    }
    for (size_t i = 0, j = out->count ? out->count - 1 : 0; i < j; ++i, --j) {
        MonthStat tmp = out->items[i]; out->items[i] = out->items[j]; out->items[j] = tmp;
    }
}

static void add_highlight(HighlightVec *out, const char *label, const char *value, char *detail, bool accent)
{
    Highlight h = {0};
    h.Label = xstrdup(t_safe(label));
    h.Value = xstrdup(t_safe(value));
    h.Detail = detail;
    h.Accent = accent;
    VEC_APPEND(*out, h);
}

static void build_kpis(MusicStatsPageData *page, Overview o, ArtistStatVec *artists)
{
    KPIVec *k = &page->KPIs;
    {
        char *v = t_num(o.Plays);
        char *f = t_float(o.AvgPlaysPerDay, 1);
        char *sub = xfmt("%s per day", f);
        KPI kp = { .Label = xstrdup("Plays"), .Value = xstrdup(v), .Sub = sub, .Accent = true }; VEC_APPEND(*k, kp);
        free(v); free(f);
    }
    {
        char *v = t_dur(o.TotalTime);
        char *f = t_dur(o.AvgTimePerDay);
        char *sub = xfmt("%s per day", f);
        KPI kp = { .Label = xstrdup("Listening time"), .Value = xstrdup(v), .Sub = sub, .Accent = true }; VEC_APPEND(*k, kp);
        free(v); free(f);
    }
    {
        char *v = t_num(o.UniqueArtists);
        char *p = t_float(t_percent((double)o.UniqueArtists, (double)o.Plays), 1);
        char *sub = xfmt("%s per 100 plays", p);
        KPI kp = { .Label = xstrdup("Artists"), .Value = xstrdup(v), .Sub = sub }; VEC_APPEND(*k, kp);
        free(v); free(p);
    }
    {
        char *v = t_num(o.UniqueTracks);
        char *sub = xfmt("%.2f plays per track", o.ReplayRate);
        KPI kp = { .Label = xstrdup("Tracks"), .Value = xstrdup(v), .Sub = sub }; VEC_APPEND(*k, kp);
        free(v);
    }
    {
        char *v = t_num(o.UniqueAlbums);
        KPI kp = { .Label = xstrdup("Albums"), .Value = xstrdup(v), .Sub = xstrdup("releases with at least one play") }; VEC_APPEND(*k, kp);
        free(v);
    }
    {
        char *v = t_num(o.DaysTracked);
        char *a = t_num(o.ActiveDays);
        char *sub = xfmt("%s active", a);
        KPI kp = { .Label = xstrdup("Days tracked"), .Value = xstrdup(v), .Sub = sub }; VEC_APPEND(*k, kp);
        free(v); free(a);
    }
    {
        char *v = t_float(o.AvgPlaysPerDay, 1);
        char *d = t_num(o.DaysTracked);
        char *sub = xfmt("over %s days", d);
        KPI kp = { .Label = xstrdup("Avg plays / day"), .Value = xstrdup(v), .Sub = sub }; VEC_APPEND(*k, kp);
        free(v); free(d);
    }
    {
        char *v = t_dur(o.AvgTimePerDay);
        char *d = t_num(o.DaysTracked);
        char *sub = xfmt("over %s days", d);
        KPI kp = { .Label = xstrdup("Avg listening / day"), .Value = xstrdup(v), .Sub = sub }; VEC_APPEND(*k, kp);
        free(v); free(d);
    }
    {
        char *v = t_trackdur(o.AvgTrackLength);
        KPI kp = { .Label = xstrdup("Avg track length"), .Value = xstrdup(v), .Sub = xstrdup("reported duration") }; VEC_APPEND(*k, kp);
        free(v);
    }
    {
        char *v = xfmt("%.2f×", o.ReplayRate);
        KPI kp = { .Label = xstrdup("Replay rate"), .Value = xstrdup(v), .Sub = xstrdup("plays per unique track") }; VEC_APPEND(*k, kp);
        free(v);
    }
    {
        char *v = t_pct(o.Top5ArtistShare);
        KPI kp = { .Label = xstrdup("Top 5 artists"), .Value = xstrdup(v), .Sub = xstrdup("of credited plays") }; VEC_APPEND(*k, kp);
        free(v);
    }
    if (artists->count > 0) {
        ArtistStat *a = &artists->items[0];
        char *plays = t_num(a->Plays);
        char *dur = t_dur(a->Time);
        char *sub = xfmt("%s plays · %s", plays, dur);
        KPI kp = { .Label = xstrdup("Top artist"), .Value = xstrdup(t_safe(a->Name)), .Sub = sub, .Small = true }; VEC_APPEND(*k, kp);
        free(plays); free(dur);
    }
}

static void make_play_row(PlayRow *r, const Play *p)
{
    *r = (PlayRow){0};
    r->Played = p->Played;
    r->Track = xstrdup(t_safe(p->Track));
    r->Artist = xstrdup(t_safe(p->ArtistCredit));
    r->ArtistName = xstrdup(p->ArtistNames.count > 0 ? t_safe(p->ArtistNames.items[0]) : t_safe(p->ArtistCredit));
    r->Album = (p->Release && *p->Release) ? xstrdup(p->Release) : xstrdup("—");
    r->Release = xstrdup(t_safe(p->Release));
    r->Client = xstrdup(t_safe(p->Client));
    r->Duration = p->Duration;
    r->URI = xstrdup(t_safe(p->URI));
    r->TrackKey = xstrdup(t_safe(p->TrackKey));
    r->AlbumKey = xstrdup(t_safe(p->AlbumKey));
    r->Source = xstrdup(t_safe(p->Source));
    r->SourceURL = xstrdup(t_safe(p->SourceURL));
}

static void build_recent(PlayRowVec *out, const PlayVec *plays, int n, bool reverse)
{
    (void)reverse;
    size_t lim = n < 0 ? 0 : (size_t)n;
    if (lim > plays->count) lim = plays->count;
    for (size_t i = 0; i < lim; ++i) {
        PlayRow r = {0};
        make_play_row(&r, &plays->items[plays->count - 1 - i]);
        VEC_APPEND(*out, r);
    }
}

static int build_on_this_day(OnThisDayYearVec *out, const PlayVec *plays, Time now)
{
    if (!now.valid) return 0;
    int todayYear = t_local_year(now), month = t_local_month(now), day = t_local_day(now);
    if (todayYear <= 0) return 0;
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        if (!p->Played.valid) continue;
        if (t_local_month(p->Played) != month || t_local_day(p->Played) != day) continue;
        int year = t_local_year(p->Played);
        if (year >= todayYear) continue;
        OnThisDayYear *yr = NULL;
        for (size_t g = 0; g < out->count; ++g) {
            if (out->items[g].Year == year) { yr = &out->items[g]; break; }
        }
        if (!yr) {
            OnThisDayYear item = {0};
            item.Year = year;
            item.YearsAgo = todayYear - year;
            item.Ago = xfmt("%d year%s ago", item.YearsAgo, item.YearsAgo == 1 ? "" : "s");
            VEC_APPEND(*out, item);
            yr = &out->items[out->count - 1];
        }
        yr->Plays++;
        yr->Time += p->Duration;
        PlayRow row = {0};
        make_play_row(&row, p);
        VEC_APPEND(yr->Rows, row);
    }
    int total = 0;
    for (size_t g = 0; g < out->count; ++g) {
        OnThisDayYear *yr = &out->items[g];
        StringMap tracks = {0}, artists = {0};
        for (size_t r = 0; r < yr->Rows.count; ++r) {
            PlayRow *row = &yr->Rows.items[r];
            if (*row->TrackKey) map_set_bool(&tracks, row->TrackKey, true);
            char *artistKey = t_lower_utf8(t_safe(row->Artist));
            if (*artistKey) map_set_bool(&artists, artistKey, true);
            free(artistKey);
        }
        yr->UniqueTracks = (int)map_count(&tracks);
        yr->UniqueArtists = (int)map_count(&artists);
        for (size_t k = 0; k < tracks.cap; ++k) free(tracks.entries[k].key);
        free(tracks.entries);
        for (size_t k = 0; k < artists.cap; ++k) free(artists.entries[k].key);
        free(artists.entries);
        total += yr->Plays;
    }
    for (size_t i = 1; i < out->count; ++i) {
        OnThisDayYear item = out->items[i];
        size_t j = i;
        while (j > 0 && out->items[j - 1].Year < item.Year) {
            out->items[j] = out->items[j - 1];
            --j;
        }
        out->items[j] = item;
    }
    return total;
}

static void streak_info(const MusicStatsDayStatVec *days, int *maxStreak, Time *maxStart, Time *maxEnd,
                        int *latestStreak, Time *latestStart, Time *latestEnd)
{
    *maxStreak = 0; *latestStreak = 0;
    MusicStatsDayStatVec active = {0};
    for (size_t i = 0; i < days->count; ++i) if (days->items[i].Plays > 0) VEC_APPEND(active, days->items[i]);
    if (active.count == 0) { free(active.items); return; }
    Time runStart = active.items[0].Date;
    int runLen = 1;
    for (size_t i = 1; i < active.count; ++i) {
        Time next = t_add_days(active.items[i - 1].Date, 1);
        if (t_compare_time(active.items[i].Date, next) == 0) { runLen++; continue; }
        if (runLen > *maxStreak) { *maxStreak = runLen; *maxStart = runStart; *maxEnd = active.items[i - 1].Date; }
        runStart = active.items[i].Date;
        runLen = 1;
    }
    if (runLen > *maxStreak) { *maxStreak = runLen; *maxStart = runStart; *maxEnd = active.items[active.count - 1].Date; }
    *latestStreak = runLen; *latestStart = runStart; *latestEnd = active.items[active.count - 1].Date;
    free(active.items);
}

static char *format_short_time(Time t)
{
    if (!t.valid) return xstrdup("—");
    return t_go_shorttime(t);
}

static const char *WEEKDAY_LABELS[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
static const char *WEEKDAY_FULL[7] = {"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};
static const char *DURATION_LABELS[6] = {"< 2 min", "2–3 min", "3–4 min", "4–5 min", "5–7 min", "7 min+"};

MusicStatsPageData *musicStats_build_page(PlayVec *plays, PageMeta *m, int topN, int recentN, bool fullLog, const char *title)
{
    musicStats_stable_sort_plays(plays);
    MusicStatsPageData *page = xcalloc(1, sizeof(MusicStatsPageData));
    page->Title = xstrdup(t_safe(title));
    page->Handle = xstrdup(t_safe(m->Handle));
    page->DID = xstrdup(t_safe(m->DID));
    page->Collection = xstrdup(t_safe(m->Collection));
    page->ATURI = xstrdup(t_safe(m->ATURI));
    page->PDS = xstrdup(t_safe(m->PDS));
    page->TZLabel = xstrdup(t_safe(m->TZLabel));
    page->GeneratedAt = m->GeneratedAt;
    page->RecordCount = m->RecordCount;
    page->Skipped = m->Skipped;
    page->InvalidDurations = m->InvalidDurations;
    page->Empty = plays->count == 0;
    page->Live = m->Live;
    page->StatusCollection = xstrdup(t_safe(m->StatusCollection));
    page->StatusRKey = xstrdup(t_safe(m->StatusRKey));
    char *qd = url_query_escape(t_safe(m->DID));
    char *qc = url_query_escape(t_safe(m->StatusCollection));
    char *qr = url_query_escape(t_safe(m->StatusRKey));
    page->LiveStatusURL = xfmt("/xrpc/com.atproto.repo.getRecord?repo=%s&collection=%s&rkey=%s", qd, qc, qr);
    page->StatusATURI = xfmt("at://%s/%s/%s", t_safe(m->DID), t_safe(m->StatusCollection), t_safe(m->StatusRKey));
    free(qd); free(qc); free(qr);
    if (!*page->Title) {
        if (*page->Handle) free(page->Title), page->Title = xfmt("%s's Listening stats", page->Handle);
        else free(page->Title), page->Title = xstrdup("Anas's listening stats");
    }
    if (page->Empty) return page;

    StringMap artistMap = {0}, albumMap = {0}, trackMap = {0}, dayMap = {0}, monthMap = {0}, clientMap = {0};
    StringMap trackDays = {0}, artistDays = {0};
    StringMap seenTracks = {0}, seenArtists = {0}, seenClients = {0};
    BucketAgg weekdayBuckets[7] = {0};
    BucketAgg hourBuckets[24] = {0};
    BucketAgg durationBuckets[6] = {0};
    for (int i = 0; i < 6; ++i) durationBuckets[i].Label = (char *)DURATION_LABELS[i];

    double totalTime = 0;
    int validDurationPlays = 0, creditedPlays = 0;
    Play longestPlay = {0}, shortestPlay = {0};

    for (size_t pi = 0; pi < plays->count; ++pi) {
        Play *p = &plays->items[pi];
        totalTime += p->Duration;
        if (p->Duration > 0) {
            validDurationPlays++;
            if (longestPlay.Duration == 0 || p->Duration > longestPlay.Duration) longestPlay = *p;
            if (shortestPlay.Duration == 0 || p->Duration < shortestPlay.Duration) shortestPlay = *p;
            int idx = t_duration_bucket_index(p->Duration);
            durationBuckets[idx].Plays++;
            durationBuckets[idx].Time += p->Duration;
        }
        char *dayKey = t_date_key(p->Played);
        DayAgg *day = map_get(&dayMap, dayKey);
        if (!day) {
            day = xcalloc(1, sizeof(DayAgg));
            day->Date = t_date_local(t_local_year(p->Played), t_local_month(p->Played), t_local_day(p->Played));
            map_set(&dayMap, dayKey, day);
        }
        day->Plays++;
        day->Time += p->Duration;
        if (!day->First.valid || t_before(p->Played, day->First)) day->First = p->Played;
        if (t_after(p->Played, day->Last)) day->Last = p->Played;
        put_map_key(&day->Tracks, t_safe(p->TrackKey));
        if (!map_has(&seenTracks, t_safe(p->TrackKey))) { day->NewTracks++; map_set_bool(&seenTracks, p->TrackKey, true); }

        for (size_t ai = 0; ai < p->ArtistNames.count; ++ai) {
            const char *name = p->ArtistNames.items[ai];
            char *key = t_lower_utf8(name);
            creditedPlays++;
            ArtistAgg *a = map_get(&artistMap, key);
            if (!a) {
                a = xcalloc(1, sizeof(ArtistAgg));
                a->Name = xstrdup(name);
                map_set(&artistMap, key, a);
            }
            a->Plays++;
            a->Time += p->Duration / (double)p->ArtistNames.count;
            map_set_bool(&a->Tracks, p->TrackKey, true);
            map_set_bool(&a->Albums, p->AlbumKey, true);
            map_set_bool(&day->Artists, key, true);
            if (!map_has(&seenArtists, key)) { day->NewArtists++; map_set_bool(&seenArtists, key, true); }
            char *adKey = xfmt("%s\x01%s", key, dayKey);
            ArtistDayAgg *ad = map_get(&artistDays, adKey);
            if (!ad) {
                ad = xcalloc(1, sizeof(ArtistDayAgg));
                ad->Artist = xstrdup(name);
                ad->Date = day->Date;
                map_set(&artistDays, adKey, ad);
            }
            ad->Plays++;
            free(adKey);
            free(key);
        }

        const char *artistName = p->ArtistCredit;
        if (p->ArtistNames.count > 0) artistName = p->ArtistNames.items[0];
        AlbumAgg *album = map_get(&albumMap, p->AlbumKey);
        if (!album) {
            album = xcalloc(1, sizeof(AlbumAgg));
            album->Name = xstrdup(t_safe(p->Album));
            album->Artist = xstrdup(t_safe(p->ArtistCredit));
            album->ArtistName = xstrdup(t_safe(artistName));
            album->Release = xstrdup(t_safe(p->Release));
            map_set(&albumMap, p->AlbumKey, album);
        }
        album->Plays++;
        album->Time += p->Duration;
        map_set_bool(&album->Tracks, p->TrackKey, true);

        TrackAgg *track = map_get(&trackMap, p->TrackKey);
        if (!track) {
            track = xcalloc(1, sizeof(TrackAgg));
            track->Key = xstrdup(t_safe(p->TrackKey));
            track->AlbumKey = xstrdup(t_safe(p->AlbumKey));
            track->Name = xstrdup(t_safe(p->Track));
            track->Artist = xstrdup(t_safe(p->ArtistCredit));
            track->ArtistName = xstrdup(t_safe(artistName));
            track->Album = xstrdup(t_safe(p->Album));
            track->Release = xstrdup(t_safe(p->Release));
            track->First = p->Played;
            track->Source = xstrdup(t_safe(p->Source));
            track->SourceURL = xstrdup(t_safe(p->SourceURL));
            map_set(&trackMap, p->TrackKey, track);
        }
        track->Plays++;
        track->Time += p->Duration;
        track->Last = p->Played;
        if ((!track->Source || !*track->Source) && p->Source && *p->Source) { free(track->Source); track->Source = xstrdup(p->Source); }
        if ((!track->SourceURL || !*track->SourceURL) && p->SourceURL && *p->SourceURL) { free(track->SourceURL); track->SourceURL = xstrdup(p->SourceURL); }

        char *tdKey = xfmt("%s\x01%s", t_safe(p->TrackKey), dayKey);
        TrackDayAgg *td = map_get(&trackDays, tdKey);
        if (!td) {
            td = xcalloc(1, sizeof(TrackDayAgg));
            td->Key = xstrdup(t_safe(p->TrackKey));
            td->Track = xstrdup(t_safe(p->Track));
            td->Artist = xstrdup(t_safe(p->ArtistCredit));
            td->Date = day->Date;
            map_set(&trackDays, tdKey, td);
        }
        td->Plays++;
        free(tdKey);

        int wd = ((t_local_wday(p->Played)) + 6) % 7;
        weekdayBuckets[wd].Plays++;
        weekdayBuckets[wd].Time += p->Duration;
        int hr = t_local_hour(p->Played);
        hourBuckets[hr].Plays++;
        hourBuckets[hr].Time += p->Duration;

        char *monthKey = t_month_key(p->Played);
        MonthAgg *month = map_get(&monthMap, monthKey);
        if (!month) {
            month = xcalloc(1, sizeof(MonthAgg));
            month->Month = t_date_local(t_local_year(p->Played), t_local_month(p->Played), 1);
            map_set(&monthMap, monthKey, month);
        }
        month->Plays++;
        month->Time += p->Duration;
        map_set_bool(&month->Tracks, p->TrackKey, true);
        for (size_t ai = 0; ai < p->ArtistNames.count; ++ai) {
            char *ak = t_lower_utf8(p->ArtistNames.items[ai]);
            map_set_bool(&month->Artists, ak, true);
            free(ak);
        }
        free(monthKey);

        char *clientKey = t_lower_utf8(p->Client);
        char *clientName = NULL;
        if (!map_has(&seenClients, clientKey)) {
            clientName = xstrdup(p->Client);
            map_set_cstr(&seenClients, clientKey, clientName);
            free(clientName);
        }
        ClientAgg *client = map_get(&clientMap, clientKey);
        if (!client) {
            client = xcalloc(1, sizeof(ClientAgg));
            client->Name = xstrdup(map_get_cstr(&seenClients, clientKey));
            map_set(&clientMap, clientKey, client);
        }
        client->Plays++;
        client->Time += p->Duration;
        free(clientKey);
        free(dayKey);
    }

    Time firstLocal = plays->items[0].Played;
    Time lastLocal = plays->items[plays->count - 1].Played;
    Time startDate = t_date_local(t_local_year(firstLocal), t_local_month(firstLocal), t_local_day(firstLocal));
    Time endDate = t_date_local(t_local_year(lastLocal), t_local_month(lastLocal), t_local_day(lastLocal));

    MusicStatsDayStatVec days = {0};
    for (Time d = startDate; !t_after(d, endDate); d = t_add_days(d, 1)) {
        char *key = t_date_key(d);
        DayAgg *agg = map_get(&dayMap, key);
        free(key);
        MusicStatsDayStat ds = {0};
        ds.Date = d;
        if (agg) {
            ds.Plays = agg->Plays;
            ds.Time = agg->Time;
            ds.Artists = (int)map_count(&agg->Artists);
            ds.Tracks = (int)map_count(&agg->Tracks);
            ds.NewArtists = agg->NewArtists;
            ds.NewTracks = agg->NewTracks;
            ds.First = agg->First;
            ds.Last = agg->Last;
        }
        VEC_APPEND(days, ds);
    }

    int maxDayPlays = 0;
    for (size_t i = 0; i < days.count; ++i) if (days.items[i].Plays > maxDayPlays) maxDayPlays = days.items[i].Plays;
    for (size_t i = 0; i < days.count; ++i) {
        MusicStatsDayStat *ds = &days.items[i];
        ds->Level = t_heat_level(ds->Plays, maxDayPlays);
        char *daystr = t_go_heatday(ds->Date);
        char *plays = t_num(ds->Plays);
        char *dur = t_dur(ds->Time);
        ds->Title = xfmt("%s · %s plays · %s", daystr, plays, dur);
        free(daystr); free(plays); free(dur);
    }

    StringMap dayLookup = {0};
    for (size_t i = 0; i < days.count; ++i) {
        char *k = t_date_key(days.items[i].Date);
        map_set(&dayLookup, k, &days.items[i]);
        free(k);
    }

    int firstYear = t_local_year(startDate);
    int lastYear = t_local_year(endDate);
    Time nowLocal = m->GeneratedAt;
    if (!nowLocal.valid) nowLocal = t_now_time();
    Time todayCivil = t_civil_utc(t_local_year(nowLocal), t_local_month(nowLocal), t_local_day(nowLocal));
    int defaultYear = t_local_year(nowLocal);
    if (defaultYear < firstYear || defaultYear > lastYear) defaultYear = lastYear;

    MusicStatsHeatYearVec heatYears = {0};
    for (int year = lastYear; year >= firstYear; --year) {
        Time start = t_civil_utc(year, 1, 1);
        Time end = t_civil_utc(year, 12, 31);
        MusicStatsHeatCellVec cells = {0};
        int yplays = 0, active = 0;
        int startWeekday = ((utc_wday(start)) + 6) % 7;
        for (int i = 0; i < startWeekday; ++i) { MusicStatsHeatCell c = {0}; c.Empty = true; VEC_APPEND(cells, c); }
        for (Time d = start; !t_after(d, end); d.sec += 86400) {
            if (t_after(d, todayCivil)) { MusicStatsHeatCell c = {0}; c.Empty = true; VEC_APPEND(cells, c); continue; }
            char *key = utc_date_key(d);
            MusicStatsDayStat *stat = map_get(&dayLookup, key);
            if (!stat) {
                MusicStatsHeatCell c = {0};
                char *hd = utc_heatday(d);
                c.Title = xfmt("%s · no plays", hd);
                free(hd);
                VEC_APPEND(cells, c);
                free(key);
                continue;
            }
            MusicStatsHeatCell c = {0};
            c.Date = key;
            c.Day = utc_day(d);
            c.Plays = stat->Plays;
            c.Time = stat->Time;
            c.Level = stat->Level;
            c.Title = xstrdup(t_safe(stat->Title));
            VEC_APPEND(cells, c);
            yplays += stat->Plays;
            if (stat->Plays > 0) active++;
        }
        while (cells.count % 7 != 0) { MusicStatsHeatCell c = {0}; c.Empty = true; VEC_APPEND(cells, c); }
        if (yplays == 0) {
            for (size_t i = 0; i < cells.count; ++i) free(cells.items[i].Date), free(cells.items[i].Title);
            free(cells.items);
            continue;
        }
        MusicStatsHeatYear hy = {0};
        hy.Year = year;
        hy.Cells = cells;
        hy.Weeks = (int)(cells.count / 7);
        hy.Plays = yplays;
        hy.Active = active;
        hy.Default = year == defaultYear;
        VEC_APPEND(heatYears, hy);
    }
    if (heatYears.count > 0) {
        bool hasDefault = false;
        for (size_t i = 0; i < heatYears.count; ++i) if (heatYears.items[i].Default) { hasDefault = true; break; }
        if (!hasDefault) heatYears.items[0].Default = true;
    }

    Overview ov = {0};
    ov.Plays = (int)plays->count;
    ov.TotalTime = totalTime;
    ov.UniqueArtists = (int)map_count(&artistMap);
    ov.UniqueTracks = (int)map_count(&trackMap);
    ov.UniqueAlbums = (int)map_count(&albumMap);
    ov.DaysTracked = (int)days.count;
    ov.FirstPlay = plays->items[0].Played;
    ov.LastPlay = plays->items[plays->count - 1].Played;
    for (size_t i = 0; i < days.count; ++i) if (days.items[i].Plays > 0) ov.ActiveDays++;
    if (ov.DaysTracked > 0) {
        ov.AvgPlaysPerDay = (double)ov.Plays / (double)ov.DaysTracked;
        ov.AvgTimePerDay = ov.TotalTime / (double)ov.DaysTracked;
    }
    if (validDurationPlays > 0) ov.AvgTrackLength = ov.TotalTime / (double)validDurationPlays;
    if (ov.UniqueTracks > 0) ov.ReplayRate = (double)ov.Plays / (double)ov.UniqueTracks;

    ArtistStatVec artists = {0};
    for (size_t i = 0; i < artistMap.cap; ++i) {
        if (!artistMap.entries[i].key) continue;
        ArtistAgg *a = artistMap.entries[i].val;
        ArtistStat st = {0};
        st.Name = xstrdup(t_safe(a->Name));
        st.Plays = a->Plays;
        st.Time = a->Time;
        st.Tracks = (int)map_count(&a->Tracks);
        st.Albums = (int)map_count(&a->Albums);
        VEC_APPEND(artists, st);
    }
    if (artists.count > 1) qsort(artists.items, artists.count, sizeof(ArtistStat), cmp_artist_stat);
    int maxArtistPlays = artists.count > 0 ? artists.items[0].Plays : 0;
    for (size_t i = 0; i < artists.count; ++i) {
        artists.items[i].Share = t_percent((double)artists.items[i].Plays, (double)creditedPlays);
        artists.items[i].TimeShare = t_percent(artists.items[i].Time, totalTime);
        artists.items[i].Bar = t_percent((double)artists.items[i].Plays, (double)maxArtistPlays);
    }
    int top5 = artists.count < 5 ? (int)artists.count : 5;
    int top5Plays = 0;
    for (int i = 0; i < top5; ++i) top5Plays += artists.items[i].Plays;
    ov.Top5ArtistShare = t_percent((double)top5Plays, (double)creditedPlays);

    AlbumStatVec albums = {0};
    for (size_t i = 0; i < albumMap.cap; ++i) {
        if (!albumMap.entries[i].key) continue;
        AlbumAgg *a = albumMap.entries[i].val;
        AlbumStat st = {0};
        st.Key = xstrdup(albumMap.entries[i].key);
        st.Name = xstrdup(t_safe(a->Name));
        st.Artist = xstrdup(t_safe(a->Artist));
        st.ArtistName = xstrdup(t_safe(a->ArtistName));
        st.Release = xstrdup(t_safe(a->Release));
        st.Plays = a->Plays;
        st.Time = a->Time;
        st.Tracks = (int)map_count(&a->Tracks);
        VEC_APPEND(albums, st);
    }
    if (albums.count > 1) qsort(albums.items, albums.count, sizeof(AlbumStat), cmp_album_stat);
    int maxAlbumPlays = albums.count > 0 ? albums.items[0].Plays : 0;
    for (size_t i = 0; i < albums.count; ++i) {
        albums.items[i].Share = t_percent((double)albums.items[i].Plays, (double)plays->count);
        albums.items[i].TimeShare = t_percent(albums.items[i].Time, totalTime);
        albums.items[i].Bar = t_percent((double)albums.items[i].Plays, (double)maxAlbumPlays);
    }

    TrackStatVec tracks = {0};
    for (size_t i = 0; i < trackMap.cap; ++i) {
        if (!trackMap.entries[i].key) continue;
        TrackAgg *t = trackMap.entries[i].val;
        TrackStat st = {0};
        st.Key = xstrdup(t_safe(t->Key));
        st.AlbumKey = xstrdup(t_safe(t->AlbumKey));
        st.Name = xstrdup(t_safe(t->Name));
        st.Artist = xstrdup(t_safe(t->Artist));
        st.ArtistName = xstrdup(t_safe(t->ArtistName));
        st.Album = xstrdup(t_safe(t->Album));
        st.Release = xstrdup(t_safe(t->Release));
        st.Plays = t->Plays;
        st.Time = t->Time;
        st.First = t->First;
        st.Last = t->Last;
        st.Source = xstrdup(t_safe(t->Source));
        st.SourceURL = xstrdup(t_safe(t->SourceURL));
        VEC_APPEND(tracks, st);
    }
    if (tracks.count > 1) qsort(tracks.items, tracks.count, sizeof(TrackStat), cmp_track_stat);
    int maxTrackPlays = tracks.count > 0 ? tracks.items[0].Plays : 0;
    for (size_t i = 0; i < tracks.count; ++i) {
        tracks.items[i].Share = t_percent((double)tracks.items[i].Plays, (double)plays->count);
        tracks.items[i].TimeShare = t_percent(tracks.items[i].Time, totalTime);
        tracks.items[i].Bar = t_percent((double)tracks.items[i].Plays, (double)maxTrackPlays);
    }

    BucketVec weekdays = {0}, hours = {0}, durations = {0};
    build_buckets(&weekdays, weekdayBuckets, 7, WEEKDAY_LABELS, WEEKDAY_FULL, (int)plays->count);
    {
        int max = 0;
        for (int i = 0; i < 24; ++i) if (hourBuckets[i].Plays > max) max = hourBuckets[i].Plays;
        for (int i = 0; i < 24; ++i) {
            Bucket b = {0};
            b.Label = xfmt("%02d", i);
            b.Plays = hourBuckets[i].Plays;
            b.Time = hourBuckets[i].Time;
            b.Share = t_percent((double)hourBuckets[i].Plays, (double)plays->count);
            b.Bar = t_percent((double)hourBuckets[i].Plays, (double)max);
            b.ShowLabel = (i % 3 == 0) || (i == 23);
            char *plays_s = t_num(hourBuckets[i].Plays);
            char *dur = t_dur(hourBuckets[i].Time);
            b.Title = xfmt("%02d:00–%02d:59: %s plays · %s", i, i, plays_s, dur);
            free(plays_s); free(dur);
            VEC_APPEND(hours, b);
        }
    }
    {
        int max = 0;
        for (int i = 0; i < 6; ++i) if (durationBuckets[i].Plays > max) max = durationBuckets[i].Plays;
        for (int i = 0; i < 6; ++i) {
            Bucket b = {0};
            b.Label = xstrdup(DURATION_LABELS[i]);
            b.Plays = durationBuckets[i].Plays;
            b.Time = durationBuckets[i].Time;
            b.Share = t_percent((double)durationBuckets[i].Plays, (double)validDurationPlays);
            b.Bar = t_percent((double)durationBuckets[i].Plays, (double)max);
            b.ShowLabel = true;
            char *plays_s = t_num(durationBuckets[i].Plays);
            char *dur = t_dur(durationBuckets[i].Time);
            b.Title = xfmt("%s: %s plays · %s", DURATION_LABELS[i], plays_s, dur);
            free(plays_s); free(dur);
            VEC_APPEND(durations, b);
        }
    }
    MonthStatVec months = {0};
    build_months_impl(&months, &monthMap, startDate, endDate);

    ClientStatVec clients = {0};
    for (size_t i = 0; i < clientMap.cap; ++i) {
        if (!clientMap.entries[i].key) continue;
        ClientAgg *c = clientMap.entries[i].val;
        ClientStat st = {0};
        st.Name = xstrdup(t_safe(c->Name));
        st.Plays = c->Plays;
        st.Time = c->Time;
        st.Share = t_percent((double)c->Plays, (double)plays->count);
        VEC_APPEND(clients, st);
    }
    if (clients.count > 1) qsort(clients.items, clients.count, sizeof(ClientStat), cmp_client_stat);
    for (size_t i = 0; i < clients.count; ++i) {
        clients.items[i].Color = (int)i > 5 ? 5 : (int)i;
    }
    ClientStatVec segments = {0};
    if (clients.count <= 6) {
        for (size_t i = 0; i < clients.count; ++i) { ClientStat c = clients.items[i]; c.Name = xstrdup(c.Name); VEC_APPEND(segments, c); }
    } else {
        for (size_t i = 0; i < 5; ++i) { ClientStat c = clients.items[i]; c.Name = xstrdup(c.Name); VEC_APPEND(segments, c); }
        ClientStat other = {0};
        other.Name = xfmt("Other (%zu clients)", clients.count - 5);
        other.Color = 5;
        for (size_t i = 5; i < clients.count; ++i) {
            other.Plays += clients.items[i].Plays;
            other.Time += clients.items[i].Time;
            other.Share += clients.items[i].Share;
        }
        VEC_APPEND(segments, other);
    }

    // Repeats
    RepeatStatVec repeats = {0};
    int total_repeat = 0;
    {
        StringMap byTrack = {0};
        for (size_t i = 0; i < trackDays.cap; ++i) {
            if (!trackDays.entries[i].key) continue;
            TrackDayAgg *day = trackDays.entries[i].val;
            RepeatAgg *agg = agg_map_get_or_new(&byTrack, day->Key, sizeof(RepeatAgg));
            char *dk = t_date_key(day->Date);
            put_map_key(&agg->Days, dk);
            free(dk);
            if (day->Plays > agg->BestDayPlays ||
                (day->Plays == agg->BestDayPlays && (t_is_zero(agg->BestDay) || t_before(day->Date, agg->BestDay)))) {
                agg->BestDay = day->Date;
                agg->BestDayPlays = day->Plays;
            }
            if (day->Plays > 1) { agg->RepeatDays++; agg->RepeatPlays += day->Plays - 1; }
        }
        for (size_t i = 0; i < byTrack.cap; ++i) {
            if (!byTrack.entries[i].key) continue;
            RepeatAgg *agg = byTrack.entries[i].val;
            TrackAgg *track = map_get(&trackMap, byTrack.entries[i].key);
            if (!track || agg->RepeatPlays == 0) continue;
            total_repeat += agg->RepeatPlays;
            RepeatStat r = {0};
            r.Key = xstrdup(t_safe(track->Key));
            r.AlbumKey = xstrdup(t_safe(track->AlbumKey));
            r.Name = xstrdup(t_safe(track->Name));
            r.Artist = xstrdup(t_safe(track->Artist));
            r.ArtistName = xstrdup(t_safe(track->ArtistName));
            r.Album = xstrdup(t_safe(track->Album));
            r.Release = xstrdup(t_safe(track->Release));
            r.Plays = track->Plays;
            r.Time = track->Time;
            r.Days = (int)map_count(&agg->Days);
            r.RepeatDays = agg->RepeatDays;
            r.RepeatPlays = agg->RepeatPlays;
            r.BestDayPlays = agg->BestDayPlays;
            r.First = track->First;
            r.Last = track->Last;
            r.BestDay = agg->BestDay;
            r.Source = xstrdup(t_safe(track->Source));
            r.SourceURL = xstrdup(t_safe(track->SourceURL));
            VEC_APPEND(repeats, r);
        }
        if (repeats.count > 1) qsort(repeats.items, repeats.count, sizeof(RepeatStat), cmp_repeat_stat);
        int max_repeat = repeats.count > 0 ? repeats.items[0].RepeatPlays : 0;
        for (size_t i = 0; i < repeats.count; ++i) repeats.items[i].Bar = t_percent((double)repeats.items[i].RepeatPlays, (double)max_repeat);
    }

    // Highlights
    HighlightVec highlights = {0};
    if (artists.count > 0) {
        ArtistStat *a = &artists.items[0];
        char *p = t_num(a->Plays);
        char *d = t_dur(a->Time);
        char *pc = t_pct(a->Share);
        char *detail = xfmt("%s plays · %s · %s of credited plays", p, d, pc);
        add_highlight(&highlights, "Top artist", a->Name, detail, true);
        free(p); free(d); free(pc);
    }
    if (tracks.count > 0) {
        TrackStat *t = &tracks.items[0];
        char *p = t_num(t->Plays);
        char *d = t_dur(t->Time);
        char *detail = xfmt("%s plays · %s · %s", p, d, t_safe(t->Artist));
        add_highlight(&highlights, "Top track", t->Name, detail, false);
        free(p); free(d);
    }
    MusicStatsDayStat busiestDay = {0}, busiestTimeDay = {0};
    for (size_t i = 0; i < days.count; ++i) {
        MusicStatsDayStat *d = &days.items[i];
        if (d->Plays > busiestDay.Plays || (d->Plays == busiestDay.Plays && d->Time > busiestDay.Time)) busiestDay = *d;
        if (d->Time > busiestTimeDay.Time || (d->Time == busiestTimeDay.Time && d->Plays > busiestTimeDay.Plays)) busiestTimeDay = *d;
    }
    if (busiestDay.Plays > 0) {
        char *p = t_num(busiestDay.Plays);
        char *v = xfmt("%s plays", p);
        char *day = t_go_day(busiestDay.Date);
        char *dur = t_dur(busiestDay.Time);
        char *detail = xfmt("%s · %s", day, dur);
        add_highlight(&highlights, "Busiest day", v, detail, false);
        free(p); free(v); free(day); free(dur);
    }
    if (busiestTimeDay.Time > 0) {
        char *v = t_dur(busiestTimeDay.Time);
        char *day = t_go_day(busiestTimeDay.Date);
        char *p = t_num(busiestTimeDay.Plays);
        char *detail = xfmt("%s · %s plays", day, p);
        add_highlight(&highlights, "Most listening in a day", v, detail, false);
        free(v); free(day); free(p);
    }
    Bucket peakWeekday = {0};
    for (size_t i = 0; i < weekdays.count; ++i) {
        Bucket *b = &weekdays.items[i];
        if (b->Plays > peakWeekday.Plays || (b->Plays == peakWeekday.Plays && b->Time > peakWeekday.Time)) { peakWeekday = *b; peakWeekday.Label = xstrdup(b->Label); peakWeekday.Title = xstrdup(b->Title); }
    }
    if (peakWeekday.Plays > 0) {
        int idx = -1;
        for (int i = 0; i < 7; ++i) if (strcmp(WEEKDAY_LABELS[i], peakWeekday.Label) == 0) idx = i;
        const char *name = idx >= 0 ? WEEKDAY_FULL[idx] : peakWeekday.Label;
        char *p = t_num(peakWeekday.Plays);
        char *d = t_dur(peakWeekday.Time);
        char *pc = t_pct(peakWeekday.Share);
        char *detail = xfmt("%s plays · %s · %s", p, d, pc);
        add_highlight(&highlights, "Peak weekday", name, detail, false);
        free(p); free(d); free(pc);
    }
    Bucket peakHour = {0};
    for (size_t i = 0; i < hours.count; ++i) {
        Bucket *b = &hours.items[i];
        if (b->Plays > peakHour.Plays || (b->Plays == peakHour.Plays && b->Time > peakHour.Time)) { peakHour = *b; peakHour.Label = xstrdup(b->Label); peakHour.Title = xstrdup(b->Title); }
    }
    if (peakHour.Plays > 0) {
        char *val = xfmt("%s:00", t_safe(peakHour.Label));
        char *p = t_num(peakHour.Plays);
        char *d = t_dur(peakHour.Time);
        char *pc = t_pct(peakHour.Share);
        char *detail = xfmt("%s plays · %s · %s", p, d, pc);
        add_highlight(&highlights, "Peak hour", val, detail, false);
        free(val); free(p); free(d); free(pc);
    }
    int maxStreak = 0, latestStreak = 0;
    Time maxStart = {0}, maxEnd = {0}, latestStart = {0}, latestEnd = {0};
    streak_info(&days, &maxStreak, &maxStart, &maxEnd, &latestStreak, &latestStart, &latestEnd);
    if (maxStreak > 0) {
        char *n = t_num(maxStreak);
        char *v = xfmt("%s days", n);
        char *s = t_go_monthday(maxStart), *e = t_go_monthday(maxEnd);
        char *detail = xfmt("%s – %s", s, e);
        add_highlight(&highlights, "Longest streak", v, detail, false);
        free(n); free(v); free(s); free(e);
    }
    if (latestStreak > 0 && latestStreak != maxStreak) {
        char *n = t_num(latestStreak);
        char *v = xfmt("%s days", n);
        char *s = t_go_monthday(latestStart), *e = t_go_monthday(latestEnd);
        char *detail = xfmt("%s – %s", s, e);
        add_highlight(&highlights, "Latest streak", v, detail, false);
        free(n); free(v); free(s); free(e);
    }
    double longestGap = 0;
    Time gapFrom = {0}, gapTo = {0};
    for (size_t i = 1; i < plays->count; ++i) {
        double g = (double)(plays->items[i].Played.sec - plays->items[i - 1].Played.sec) +
                   (double)(plays->items[i].Played.nsec - plays->items[i - 1].Played.nsec) / 1e9;
        if (g > longestGap) {
            longestGap = g;
            gapFrom = plays->items[i - 1].Played;
            gapTo = plays->items[i].Played;
        }
    }
    if (longestGap > 0) {
        char *v = t_dur(longestGap);
        char *from = format_short_time(gapFrom), *to = format_short_time(gapTo);
        char *detail = xfmt("%s → %s", from, to);
        add_highlight(&highlights, "Longest gap", v, detail, false);
        free(v); free(from); free(to);
    }
    if (plays->count > 0) {
        const double sessionGap = 30 * 60;
        Time start = plays->items[0].Played;
        int count = 1;
        double sessionTime = plays->items[0].Duration;
        Time last = plays->items[0].Played;
        Time bestStart = start; int bestCount = 1; double bestTime = sessionTime;
        for (size_t i = 1; i < plays->count; ++i) {
            double gap = (double)(plays->items[i].Played.sec - last.sec) + (double)(plays->items[i].Played.nsec - last.nsec) / 1e9;
            if (gap > sessionGap) { start = plays->items[i].Played; count = 0; sessionTime = 0; }
            count++;
            sessionTime += plays->items[i].Duration;
            last = plays->items[i].Played;
            if (count > bestCount || (count == bestCount && sessionTime > bestTime)) {
                bestStart = start; bestCount = count; bestTime = sessionTime;
            }
        }
        char *n = t_num(bestCount);
        char *v = xfmt("%s plays", n);
        char *day = t_go_day(bestStart);
        char *d = t_dur(bestTime);
        char *detail = xfmt("%s · %s of music", day, d);
        add_highlight(&highlights, "Longest session", v, detail, false);
        free(n); free(v); free(day); free(d);
    }
    TrackDayAgg *bestTrackDay = NULL;
    for (size_t i = 0; i < trackDays.cap; ++i) {
        if (!trackDays.entries[i].key) continue;
        TrackDayAgg *td = trackDays.entries[i].val;
        if (!bestTrackDay || td->Plays > bestTrackDay->Plays) bestTrackDay = td;
    }
    if (bestTrackDay && bestTrackDay->Plays > 0) {
        char *p = t_num(bestTrackDay->Plays);
        char *day = t_go_day(bestTrackDay->Date);
        char *detail = xfmt("%s plays on %s · %s", p, day, t_safe(bestTrackDay->Artist));
        add_highlight(&highlights, "Track of the day", bestTrackDay->Track, detail, false);
        free(p); free(day);
    }
    ArtistDayAgg *bestArtistDay = NULL;
    for (size_t i = 0; i < artistDays.cap; ++i) {
        if (!artistDays.entries[i].key) continue;
        ArtistDayAgg *ad = artistDays.entries[i].val;
        if (!bestArtistDay || ad->Plays > bestArtistDay->Plays) bestArtistDay = ad;
    }
    if (bestArtistDay && bestArtistDay->Plays > 0) {
        char *p = t_num(bestArtistDay->Plays);
        char *day = t_go_day(bestArtistDay->Date);
        char *detail = xfmt("%s plays on %s", p, day);
        add_highlight(&highlights, "Artist of the day", bestArtistDay->Artist, detail, false);
        free(p); free(day);
    }
    if (longestPlay.Duration > 0) {
        char *v = t_trackdur(longestPlay.Duration);
        char *detail = xfmt("%s · %s", t_safe(longestPlay.Track), t_safe(longestPlay.ArtistCredit));
        add_highlight(&highlights, "Longest track", v, detail, false);
        free(v);
    }
    if (shortestPlay.Duration > 0 && strcmp(t_safe(shortestPlay.URI), t_safe(longestPlay.URI)) != 0) {
        char *v = t_trackdur(shortestPlay.Duration);
        char *detail = xfmt("%s · %s", t_safe(shortestPlay.Track), t_safe(shortestPlay.ArtistCredit));
        add_highlight(&highlights, "Shortest track", v, detail, false);
        free(v);
    }

    page->Overview = ov;
    build_kpis(page, ov, &artists);
    limit_artists((ArtistStatVec *)&page->TopArtists, (ArtistStatVec *)&artists, topN);
    page->AllArtists = artists;
    size_t alim = topN < 0 ? 0 : (size_t)topN; if (alim > albums.count) alim = albums.count;
    page->TopAlbums.items = albums.items; page->TopAlbums.count = alim;
    page->AllAlbums = albums;
    size_t tlim = topN < 0 ? 0 : (size_t)topN; if (tlim > tracks.count) tlim = tracks.count;
    page->TopTracks.items = tracks.items; page->TopTracks.count = tlim;
    page->AllTracks = tracks;
    size_t rlim = topN < 0 ? 0 : (size_t)topN; if (rlim > repeats.count) rlim = repeats.count;
    page->Repeats.items = repeats.items; page->Repeats.count = rlim;
    page->AllRepeats = repeats;
    page->RepeatPlays = total_repeat;
    page->Days = days;
    page->HeatYears = heatYears;
    page->Weekdays = weekdays;
    page->Hours = hours;
    page->Months = months;
    page->Durations = durations;
    page->Clients = clients;
    page->ClientSegments = segments;
    page->Highlights = highlights;
    page->OnThisDayPlays = build_on_this_day(&page->OnThisDay, plays, m->GeneratedAt);
    build_recent(&page->Recent, plays, recentN, true);
    if (fullLog) {
        build_recent(&page->FullLog, plays, (int)plays->count, true);
        page->HasFullLog = page->FullLog.count > 0;
    }
    return page;
}

/* ========================================================================== */
/* Year in review                                                             */
/* ========================================================================== */

typedef struct TyrArtist {
    char *name;
    int plays;
    double secs;
    StringMap tracks;
    StringMap albums;
} TyrArtist;

typedef struct TyrAlbum {
    char *name;
    char *artist;
    char *release;
    char *image;
    int plays;
    double secs;
    StringMap tracks;
} TyrAlbum;

typedef struct TyrTrack {
    char *name;
    char *artist;
    char *album;
    char *release;
    char *image;
    char *source;
    char *source_url;
    int plays;
    int repeats;
    double secs;
} TyrTrack;

typedef struct TyrCountAgg {
    int plays;
    double secs;
} TyrCountAgg;

typedef struct TyrAgg {
    int plays;
    int credited_plays;
    int repeat_plays;
    double secs;
    StringMap artists;
    StringMap albums;
    StringMap tracks;
    StringMap days;
    StringMap day_stats;
    StringMap month_stats;
    StringMap client_stats;
    StringMap track_day_counts;
    int weekday_plays[7];
    int hour_plays[24];
    TyrArtist **artist_list;
    size_t artist_count;
    size_t artist_cap;
    TyrAlbum **album_list;
    size_t album_count;
    size_t album_cap;
    TyrTrack **track_list;
    size_t track_count;
    size_t track_cap;
} TyrAgg;

static TyrCountAgg *tyr_count_add(StringMap *m, const char *key, double secs)
{
    TyrCountAgg *c = map_get(m, key);
    if (!c) {
        c = xcalloc(1, sizeof(*c));
        map_set(m, key, c);
    }
    c->plays++;
    c->secs += secs;
    return c;
}

static char *tyr_image_url(const char *prefix, const char *file)
{
    char *f = trim_dup(t_safe(file));
    if (!*f) { free(f); return xstrdup(""); }
    if (starts_with(f, "http://") || starts_with(f, "https://") || f[0] == '/') return f;
    char *out = xfmt("%s%s", prefix ? prefix : "", f);
    free(f);
    return out;
}

static char *tyr_album_key(const Play *p)
{
    if (p->AlbumKey && *p->AlbumKey) return xstrdup(p->AlbumKey);
    char *album = t_lower_utf8(t_safe(p->Album));
    char *artist = t_lower_utf8(t_safe(p->ArtistCredit));
    char *key = xfmt("%s\x01%s", artist, album);
    free(album); free(artist);
    return key;
}

static char *tyr_track_key(const Play *p)
{
    if (p->TrackKey && *p->TrackKey) return xstrdup(p->TrackKey);
    char *track = t_lower_utf8(t_safe(p->Track));
    char *artist = t_lower_utf8(t_safe(p->ArtistCredit));
    char *key = xfmt("%s\x01%s", artist, track);
    free(track); free(artist);
    return key;
}

static char *tyr_play_artist(const Play *p)
{
    if (p->ArtistNames.count > 0 && p->ArtistNames.items[0] && *p->ArtistNames.items[0])
        return xstrdup(p->ArtistNames.items[0]);
    if (p->ArtistCredit && *p->ArtistCredit) return xstrdup(p->ArtistCredit);
    return xstrdup(t_safe(p->ArtistLastFM));
}

static void tyr_add_play(TyrAgg *agg, const Play *p, const char *art_prefix)
{
    agg->plays++;
    agg->secs += p->Duration;
    char *day = t_date_key(p->Played);
    map_set_bool(&agg->days, day, true);
    tyr_count_add(&agg->day_stats, day, p->Duration);
    char *month = t_month_key(p->Played);
    tyr_count_add(&agg->month_stats, month, p->Duration);
    free(month);
    if (p->Client && *p->Client) tyr_count_add(&agg->client_stats, p->Client, p->Duration);
    int wd = (t_local_wday(p->Played) + 6) % 7;
    if (wd >= 0 && wd < 7) agg->weekday_plays[wd]++;
    int hr = t_local_hour(p->Played);
    if (hr >= 0 && hr < 24) agg->hour_plays[hr]++;

    char *akey = tyr_album_key(p);
    TyrAlbum *album = map_get(&agg->albums, akey);
    if (!album) {
        album = xcalloc(1, sizeof(*album));
        album->name = xstrdup(t_safe(p->Album));
        album->artist = xstrdup(t_safe(p->ArtistCredit));
        album->release = xstrdup(t_safe(p->Release));
        album->image = tyr_image_url(art_prefix, p->ArtworkFile);
        map_set(&agg->albums, akey, album);
        if (agg->album_count == agg->album_cap) {
            agg->album_cap = agg->album_cap ? agg->album_cap * 2 : 16;
            agg->album_list = realloc(agg->album_list, agg->album_cap * sizeof(*agg->album_list));
        }
        agg->album_list[agg->album_count++] = album;
    } else {
        if ((!album->image || !*album->image) && p->ArtworkFile && *p->ArtworkFile) {
            free(album->image);
            album->image = tyr_image_url(art_prefix, p->ArtworkFile);
        }
        if ((!album->release || !*album->release) && p->Release && *p->Release) {
            free(album->release);
            album->release = xstrdup(p->Release);
        }
    }
    album->plays++;
    album->secs += p->Duration;

    char *tkey = tyr_track_key(p);
    map_set_bool(&album->tracks, tkey, true);
    TyrTrack *track = map_get(&agg->tracks, tkey);
    if (!track) {
        track = xcalloc(1, sizeof(*track));
        track->name = xstrdup(t_safe(p->Track));
        track->artist = xstrdup(t_safe(p->ArtistCredit));
        track->album = xstrdup(t_safe(p->Album));
        track->release = xstrdup(t_safe(p->Release));
        track->image = tyr_image_url(art_prefix, p->ArtworkFile);
        track->source = xstrdup(t_safe(p->Source));
        track->source_url = xstrdup(t_safe(p->SourceURL));
        map_set(&agg->tracks, tkey, track);
        if (agg->track_count == agg->track_cap) {
            agg->track_cap = agg->track_cap ? agg->track_cap * 2 : 32;
            agg->track_list = realloc(agg->track_list, agg->track_cap * sizeof(*agg->track_list));
        }
        agg->track_list[agg->track_count++] = track;
    } else {
        if ((!track->image || !*track->image) && p->ArtworkFile && *p->ArtworkFile) {
            free(track->image);
            track->image = tyr_image_url(art_prefix, p->ArtworkFile);
        }
        if ((!track->release || !*track->release) && p->Release && *p->Release) {
            free(track->release);
            track->release = xstrdup(p->Release);
        }
        if ((!track->source || !*track->source) && p->Source && *p->Source) {
            free(track->source);
            track->source = xstrdup(p->Source);
        }
        if ((!track->source_url || !*track->source_url) && p->SourceURL && *p->SourceURL) {
            free(track->source_url);
            track->source_url = xstrdup(p->SourceURL);
        }
    }
    track->plays++;
    track->secs += p->Duration;
    char *tdkey = xfmt("%s\x01%s", tkey, day);
    long long prev_day = 0;
    map_get_int(&agg->track_day_counts, tdkey, &prev_day);
    if (prev_day >= 1) {
        agg->repeat_plays++;
        track->repeats++;
    }
    map_set_int(&agg->track_day_counts, tdkey, prev_day + 1);
    free(tdkey);
    free(day);
    free(akey);
    free(tkey);

    size_t artist_n = p->ArtistNames.count;
    for (size_t i = 0; i < artist_n; ++i) {
        const char *name = p->ArtistNames.items[i];
        if (!name || !*name) continue;
        agg->credited_plays++;
        char *key = t_lower_utf8(name);
        TyrArtist *a = map_get(&agg->artists, key);
        if (!a) {
            a = xcalloc(1, sizeof(*a));
            a->name = xstrdup(name);
            map_set(&agg->artists, key, a);
            if (agg->artist_count == agg->artist_cap) {
                agg->artist_cap = agg->artist_cap ? agg->artist_cap * 2 : 16;
                agg->artist_list = realloc(agg->artist_list, agg->artist_cap * sizeof(*agg->artist_list));
            }
            agg->artist_list[agg->artist_count++] = a;
        }
        a->plays++;
        a->secs += p->Duration / (double)artist_n;
        char *tk = tyr_track_key(p);
        char *ak = tyr_album_key(p);
        map_set_bool(&a->tracks, tk, true);
        map_set_bool(&a->albums, ak, true);
        free(tk); free(ak);
        free(key);
    }
    if (artist_n == 0) {
        char *name = tyr_play_artist(p);
        if (*name) {
            agg->credited_plays++;
            char *key = t_lower_utf8(name);
            TyrArtist *a = map_get(&agg->artists, key);
            if (!a) {
                a = xcalloc(1, sizeof(*a));
                a->name = xstrdup(name);
                map_set(&agg->artists, key, a);
                if (agg->artist_count == agg->artist_cap) {
                    agg->artist_cap = agg->artist_cap ? agg->artist_cap * 2 : 16;
                    agg->artist_list = realloc(agg->artist_list, agg->artist_cap * sizeof(*agg->artist_list));
                }
                agg->artist_list[agg->artist_count++] = a;
            }
            a->plays++;
            a->secs += p->Duration;
            char *tk = tyr_track_key(p);
            char *ak = tyr_album_key(p);
            map_set_bool(&a->tracks, tk, true);
            map_set_bool(&a->albums, ak, true);
            free(tk); free(ak);
            free(key);
        }
        free(name);
    }
}

static int tyr_cmp_artist(const void *a, const void *b)
{
    const TyrArtist *x = *(TyrArtist * const *)a;
    const TyrArtist *y = *(TyrArtist * const *)b;
    if (x->plays != y->plays) return y->plays - x->plays;
    if (x->secs != y->secs) return (y->secs > x->secs) - (y->secs < x->secs);
    return strcmp(t_safe(x->name), t_safe(y->name));
}

static int tyr_cmp_album(const void *a, const void *b)
{
    const TyrAlbum *x = *(TyrAlbum * const *)a;
    const TyrAlbum *y = *(TyrAlbum * const *)b;
    if (x->plays != y->plays) return y->plays - x->plays;
    if (x->secs != y->secs) return (y->secs > x->secs) - (y->secs < x->secs);
    return strcmp(t_safe(x->name), t_safe(y->name));
}

static int tyr_cmp_track(const void *a, const void *b)
{
    const TyrTrack *x = *(TyrTrack * const *)a;
    const TyrTrack *y = *(TyrTrack * const *)b;
    if (x->plays != y->plays) return y->plays - x->plays;
    if (x->secs != y->secs) return (y->secs > x->secs) - (y->secs < x->secs);
    return strcmp(t_safe(x->name), t_safe(y->name));
}

static const char *TYR_MONTH_SHORT[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
static const char *TYR_MONTH_FULL[12] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};

static void tyr_add_stat(YearReviewStatVec *out, const char *label, const char *value, const char *detail)
{
    YearReviewStat s = {0};
    s.Label = xstrdup(t_safe(label));
    s.Value = xstrdup(t_safe(value));
    s.Detail = xstrdup(t_safe(detail));
    VEC_APPEND(*out, s);
}

static char *tyr_lookup_link(const MusicStatsPageData *page, char *key)
{
    const char *v = NULL;
    if (page && key) v = map_get_cstr(&page->LastFMLinks, key);
    char *out = xstrdup(v ? v : "");
    free(key);
    return out;
}

static char *tyr_artist_url(const MusicStatsPageData *page, const char *name)
{
    return tyr_lookup_link(page, t_lastfm_artist_key(t_safe(name)));
}

static char *tyr_album_url(const MusicStatsPageData *page, const char *artist, const char *release)
{
    return tyr_lookup_link(page, t_lastfm_album_key(t_safe(artist), t_safe(release)));
}

static char *tyr_track_url(const MusicStatsPageData *page, const char *source, const char *source_url,
                           const char *artist, const char *release, const char *track)
{
    if (t_equal_fold(t_safe(source), "youtube")) {
        char *u = trim_dup(t_safe(source_url));
        if (*u) return u;
        free(u);
    }
    return tyr_lookup_link(page, t_lastfm_track_key(t_safe(artist), t_safe(release), t_safe(track)));
}

static Time tyr_parse_day(const char *key)
{
    int y = 0, m = 0, d = 0;
    if (!key || sscanf(key, "%d-%d-%d", &y, &m, &d) != 3 || y <= 0) return (Time){0};
    return t_date_local(y, m, d);
}

static int tyr_cmp_key_ptr(const void *a, const void *b)
{
    const char *x = *(char * const *)a;
    const char *y = *(char * const *)b;
    return strcmp(t_safe(x), t_safe(y));
}

static void tyr_add_metric(YearReviewMetricVec *out, const char *label,
                           const char *current, const char *previous,
                           double cur_value, double prev_value)
{
    YearReviewMetric m = {0};
    m.label = xstrdup(t_safe(label));
    m.current = xstrdup(t_safe(current));
    m.previous = xstrdup(t_safe(previous));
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

static void tyr_add_first(YearReviewFirstVec *out, const char *label, const char *title,
                          char *subtitle, Time when)
{
    YearReviewFirst f = {0};
    f.label = xstrdup(t_safe(label));
    f.title = xstrdup(t_safe(title));
    f.subtitle = subtitle ? subtitle : xstrdup("");
    f.when = t_go_datetime(when);
    VEC_APPEND(*out, f);
}

static int tyr_cmp_play_ptr(const void *a, const void *b)
{
    const Play *pa = *(Play * const *)a;
    const Play *pb = *(Play * const *)b;
    return t_compare_time(pa->Played, pb->Played);
}

typedef struct TyrTrackHist {
    char *name;
    char *artist;
    char *album;
    char *release;
    char *image;
    char *source;
    char *source_url;
    int cur_plays;
    int prior_plays;
    int later_plays;
    int first_year;
    int last_year;
    int last_prior_year;
    unsigned cur_months;
} TyrTrackHist;

typedef struct TyrArtistHist {
    char *name;
    int cur_plays;
    int prior_plays;
    int later_plays;
    int first_year;
    int last_year;
    int last_prior_year;
} TyrArtistHist;

static int tyr_int_desc(int a, int b)
{
    return (a < b) - (a > b);
}

static void tyr_artist_hist_add(StringMap *map, const char *name, int y, int year)
{
    if (!name || !*name) return;
    char *key = t_lower_utf8(name);
    TyrArtistHist *a = map_get(map, key);
    if (!a) {
        a = xcalloc(1, sizeof(*a));
        a->name = xstrdup(name);
        map_set(map, key, a);
    }
    if (y < year) {
        a->prior_plays++;
        if (y > a->last_prior_year) a->last_prior_year = y;
    } else if (y == year) {
        a->cur_plays++;
    } else {
        a->later_plays++;
    }
    if (a->first_year == 0 || y < a->first_year) a->first_year = y;
    if (y > a->last_year) a->last_year = y;
    free(key);
}

static void tyr_collect_history(const PlayVec *plays, int year, const char *art_prefix,
                                StringMap *track_hist, StringMap *artist_hist)
{
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        int y = t_local_year(p->Played);
        char *tkey = tyr_track_key(p);
        TyrTrackHist *t = map_get(track_hist, tkey);
        if (!t) {
            t = xcalloc(1, sizeof(*t));
            t->name = xstrdup(t_safe(p->Track));
            t->artist = xstrdup(t_safe(p->ArtistCredit));
            t->album = xstrdup(t_safe(p->Album));
            t->release = xstrdup(t_safe(p->Release));
            t->image = tyr_image_url(art_prefix, p->ArtworkFile);
            t->source = xstrdup(t_safe(p->Source));
            t->source_url = xstrdup(t_safe(p->SourceURL));
            map_set(track_hist, tkey, t);
        } else {
            if ((!t->image || !*t->image) && p->ArtworkFile && *p->ArtworkFile) {
                free(t->image);
                t->image = tyr_image_url(art_prefix, p->ArtworkFile);
            }
            if ((!t->release || !*t->release) && p->Release && *p->Release) {
                free(t->release);
                t->release = xstrdup(p->Release);
            }
            if ((!t->source || !*t->source) && p->Source && *p->Source) {
                free(t->source);
                t->source = xstrdup(p->Source);
            }
            if ((!t->source_url || !*t->source_url) && p->SourceURL && *p->SourceURL) {
                free(t->source_url);
                t->source_url = xstrdup(p->SourceURL);
            }
        }
        if (y < year) {
            t->prior_plays++;
            if (y > t->last_prior_year) t->last_prior_year = y;
        } else if (y == year) {
            t->cur_plays++;
            int mo = t_local_month(p->Played);
            if (mo >= 1 && mo <= 12) t->cur_months |= 1u << (mo - 1);
        } else {
            t->later_plays++;
        }
        if (t->first_year == 0 || y < t->first_year) t->first_year = y;
        if (y > t->last_year) t->last_year = y;
        free(tkey);

        if (p->ArtistNames.count == 0) {
            char *name = tyr_play_artist(p);
            if (*name) tyr_artist_hist_add(artist_hist, name, y, year);
            free(name);
        } else {
            for (size_t j = 0; j < p->ArtistNames.count; ++j)
                tyr_artist_hist_add(artist_hist, p->ArtistNames.items[j], y, year);
        }
    }
}

static int tyr_cmp_artist_returning(const void *a, const void *b)
{
    const TyrArtistHist *x = *(TyrArtistHist * const *)a;
    const TyrArtistHist *y = *(TyrArtistHist * const *)b;
    int c = tyr_int_desc(x->cur_plays, y->cur_plays);
    if (c) return c;
    c = tyr_int_desc(x->prior_plays, y->prior_plays);
    if (c) return c;
    return strcmp(t_safe(x->name), t_safe(y->name));
}

static int tyr_cmp_artist_dropped(const void *a, const void *b)
{
    const TyrArtistHist *x = *(TyrArtistHist * const *)a;
    const TyrArtistHist *y = *(TyrArtistHist * const *)b;
    int c = tyr_int_desc(x->prior_plays, y->prior_plays);
    if (c) return c;
    c = tyr_int_desc(x->last_prior_year, y->last_prior_year);
    if (c) return c;
    return strcmp(t_safe(x->name), t_safe(y->name));
}

static int tyr_cmp_artist_staying(const void *a, const void *b)
{
    const TyrArtistHist *x = *(TyrArtistHist * const *)a;
    const TyrArtistHist *y = *(TyrArtistHist * const *)b;
    int c = tyr_int_desc(x->cur_plays, y->cur_plays);
    if (c) return c;
    c = tyr_int_desc(x->later_plays, y->later_plays);
    if (c) return c;
    return strcmp(t_safe(x->name), t_safe(y->name));
}

static int tyr_cmp_track_allyear(const void *a, const void *b)
{
    const TyrTrackHist *x = *(TyrTrackHist * const *)a;
    const TyrTrackHist *y = *(TyrTrackHist * const *)b;
    int c = tyr_int_desc(x->cur_plays, y->cur_plays);
    if (c) return c;
    c = strcmp(t_safe(x->name), t_safe(y->name));
    if (c) return c;
    return strcmp(t_safe(x->artist), t_safe(y->artist));
}

static int tyr_cmp_track_oneseason(const void *a, const void *b)
{
    return tyr_cmp_track_allyear(a, b);
}

static char *tyr_track_subtitle(const char *artist, const char *album)
{
    if (artist && *artist && album && *album) return xfmt("%s · %s", artist, album);
    if (artist && *artist) return xstrdup(artist);
    return xstrdup(t_safe(album));
}

static void tyr_add_hist_artist(YearReviewItemVec *out, const TyrArtistHist *a, int rank,
                                char *subtitle, char *detail, const MusicStatsPageData *page)
{
    YearReviewItem item = {0};
    item.rank = rank;
    item.title = xstrdup(t_safe(a->name));
    item.subtitle = subtitle;
    item.detail = detail;
    item.image = xstrdup("");
    item.url = tyr_artist_url(page, a->name);
    VEC_APPEND(*out, item);
}

static void tyr_add_hist_track(YearReviewItemVec *out, const TyrTrackHist *t, int rank,
                               char *subtitle, char *detail, const MusicStatsPageData *page)
{
    YearReviewItem item = {0};
    item.rank = rank;
    item.title = xstrdup(t_safe(t->name));
    item.subtitle = subtitle;
    item.detail = detail;
    item.image = xstrdup(t_safe(t->image));
    item.url = tyr_track_url(page, t->source, t->source_url, t->artist, t->release, t->name);
    VEC_APPEND(*out, item);
}

static void tyr_free_history(StringMap *tracks, StringMap *artists)
{
    for (size_t i = 0; i < tracks->cap; ++i) {
        free(tracks->entries[i].key);
        TyrTrackHist *t = tracks->entries[i].val;
        if (t) {
            free(t->name); free(t->artist); free(t->album); free(t->release);
            free(t->image); free(t->source); free(t->source_url);
            free(t);
        }
    }
    free(tracks->entries);
    for (size_t i = 0; i < artists->cap; ++i) {
        free(artists->entries[i].key);
        TyrArtistHist *a = artists->entries[i].val;
        if (a) { free(a->name); free(a); }
    }
    free(artists->entries);
}

MusicStatsYearReview *musicStats_build_year_review(const PlayVec *plays, const char *handle, int year,
                                       const char *tz_label, const char *art_prefix,
                                       const MusicStatsPageData *page)
{
    MusicStatsYearReview *r = xcalloc(1, sizeof(*r));
    r->Year = year;
    r->PreviousYear = year - 1;
    r->Handle = xstrdup(t_safe(handle));
    r->TZLabel = xstrdup(t_safe(tz_label));
    r->GeneratedAt = page && page->GeneratedAt.valid ? page->GeneratedAt : t_now_time();
    if (*r->Handle) r->Title = xfmt("%d in music · @%s", year, r->Handle);
    else r->Title = xfmt("%d in music", year);

    TyrAgg cur = {0}, prev = {0};
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        int y = t_local_year(p->Played);
        if (y == year) tyr_add_play(&cur, p, art_prefix);
        else if (y == year - 1) tyr_add_play(&prev, p, art_prefix);
    }

    r->Empty = cur.plays == 0;
    r->HasPrevious = prev.plays > 0;
    r->Plays = (size_t)cur.plays;
    r->Seconds = cur.secs;
    r->UniqueArtists = (int)map_count(&cur.artists);
    r->UniqueTracks = (int)map_count(&cur.tracks);
    r->UniqueAlbums = (int)map_count(&cur.albums);
    r->ActiveDays = (int)map_count(&cur.days);
    r->PreviousPlays = prev.plays;
    r->RepeatPlays = cur.repeat_plays;
    if (r->Empty) return r;

    {
        char *c = t_num(cur.plays), *p = t_num(prev.plays);
        tyr_add_metric(&r->Metrics, "Plays", c, p, cur.plays, prev.plays);
        free(c); free(p);
    }
    {
        char *c = t_dur(cur.secs), *p = t_dur(prev.secs);
        tyr_add_metric(&r->Metrics, "Listening time", c, p, cur.secs, prev.secs);
        free(c); free(p);
    }
    {
        int ca = (int)map_count(&cur.artists), pa = (int)map_count(&prev.artists);
        char *c = t_num(ca), *p = t_num(pa);
        tyr_add_metric(&r->Metrics, "Unique artists", c, p, ca, pa);
        free(c); free(p);
    }
    {
        int ct = (int)map_count(&cur.tracks), pt = (int)map_count(&prev.tracks);
        char *c = t_num(ct), *p = t_num(pt);
        tyr_add_metric(&r->Metrics, "Unique tracks", c, p, ct, pt);
        free(c); free(p);
    }
    {
        int ca = (int)map_count(&cur.albums), pa = (int)map_count(&prev.albums);
        char *c = t_num(ca), *p = t_num(pa);
        tyr_add_metric(&r->Metrics, "Unique albums", c, p, ca, pa);
        free(c); free(p);
    }
    {
        int cd = (int)map_count(&cur.days), pd = (int)map_count(&prev.days);
        char *c = t_num(cd), *p = t_num(pd);
        tyr_add_metric(&r->Metrics, "Active days", c, p, cd, pd);
        free(c); free(p);
    }

    const size_t limit = 8;
    if (cur.artist_list && cur.artist_count > 1) qsort(cur.artist_list, cur.artist_count, sizeof(*cur.artist_list), tyr_cmp_artist);
    for (size_t i = 0; i < cur.artist_count && i < limit; ++i) {
        TyrArtist *a = cur.artist_list[i];
        YearReviewItem item = {0};
        item.rank = (int)i + 1;
        item.title = xstrdup(t_safe(a->name));
        item.subtitle = xfmt("%zu track%s · %zu album%s", map_count(&a->tracks), map_count(&a->tracks) == 1 ? "" : "s",
                             map_count(&a->albums), map_count(&a->albums) == 1 ? "" : "s");
        char *plays_s = t_num(a->plays);
        char *dur = t_dur(a->secs);
        item.detail = xfmt("%s plays · %s", plays_s, dur);
        item.image = xstrdup("");
        item.url = tyr_artist_url(page, a->name);
        free(plays_s); free(dur);
        VEC_APPEND(r->TopArtists, item);
    }

    if (cur.album_list && cur.album_count > 1) qsort(cur.album_list, cur.album_count, sizeof(*cur.album_list), tyr_cmp_album);
    for (size_t i = 0; i < cur.album_count && i < limit; ++i) {
        TyrAlbum *a = cur.album_list[i];
        YearReviewItem item = {0};
        item.rank = (int)i + 1;
        item.title = xstrdup(t_safe(a->name));
        item.subtitle = xstrdup(t_safe(a->artist));
        char *plays_s = t_num(a->plays);
        char *dur = t_dur(a->secs);
        item.detail = xfmt("%s plays · %s", plays_s, dur);
        item.image = xstrdup(t_safe(a->image));
        item.url = tyr_album_url(page, a->artist, a->release);
        free(plays_s); free(dur);
        VEC_APPEND(r->TopAlbums, item);
    }

    if (cur.track_list && cur.track_count > 1) qsort(cur.track_list, cur.track_count, sizeof(*cur.track_list), tyr_cmp_track);
    for (size_t i = 0; i < cur.track_count && i < limit; ++i) {
        TyrTrack *t = cur.track_list[i];
        YearReviewItem item = {0};
        item.rank = (int)i + 1;
        item.title = xstrdup(t_safe(t->name));
        if (t->artist && *t->artist && t->album && *t->album) item.subtitle = xfmt("%s · %s", t->artist, t->album);
        else if (t->artist && *t->artist) item.subtitle = xstrdup(t->artist);
        else item.subtitle = xstrdup(t_safe(t->album));
        char *plays_s = t_num(t->plays);
        char *dur = t_dur(t->secs);
        item.detail = xfmt("%s plays · %s", plays_s, dur);
        item.image = xstrdup(t_safe(t->image));
        item.url = tyr_track_url(page, t->source, t->source_url, t->artist, t->release, t->name);
        free(plays_s); free(dur);
        VEC_APPEND(r->TopTracks, item);
    }
    if (cur.track_count > 0) {
        TyrTrack *top = cur.track_list[0];
        r->TopTrackName = xstrdup(t_safe(top->name));
        r->TopTrackArtist = xstrdup(t_safe(top->artist));
        r->TopTrackAlbum = xstrdup(t_safe(top->album));
        r->TopTrackRelease = xstrdup(t_safe(top->release));
        r->TopTrackImage = xstrdup(t_safe(top->image));
        r->TopTrackURL = tyr_track_url(page, top->source, top->source_url, top->artist, top->release, top->name);
        r->TopTrackArtistURL = tyr_artist_url(page, top->artist);
        r->TopTrackPlays = top->plays;
        r->TopTrackSeconds = top->secs;
    }

    /* Year-over-year and habit insights. */
    {
        StringMap track_hist = {0}, artist_hist = {0};
        tyr_collect_history(plays, year, art_prefix, &track_hist, &artist_hist);
        const size_t insight_limit = 5;
        TyrArtistHist **artists = xcalloc(artist_hist.count ? artist_hist.count : 1, sizeof(*artists));
        size_t an = 0;

        for (size_t i = 0; i < artist_hist.cap; ++i) {
            TyrArtistHist *a = artist_hist.entries[i].val;
            if (a && a->prior_plays > 0 && a->cur_plays > 0) artists[an++] = a;
        }
        if (an > 1) qsort(artists, an, sizeof(*artists), tyr_cmp_artist_returning);
        for (size_t i = 0; i < an && i < insight_limit; ++i) {
            TyrArtistHist *a = artists[i];
            char *cur = t_num(a->cur_plays), *before = t_num(a->prior_plays);
            char *sub = xfmt("first heard in %d · last before in %d", a->first_year, a->last_prior_year);
            char *detail = xfmt("%s plays in %d · %s before", cur, year, before);
            tyr_add_hist_artist(&r->ReturningArtists, a, (int)i + 1, sub, detail, page);
            free(cur); free(before);
        }

        an = 0;
        for (size_t i = 0; i < artist_hist.cap; ++i) {
            TyrArtistHist *a = artist_hist.entries[i].val;
            if (a && a->prior_plays >= 5 && a->cur_plays == 0) artists[an++] = a;
        }
        if (an > 1) qsort(artists, an, sizeof(*artists), tyr_cmp_artist_dropped);
        for (size_t i = 0; i < an && i < insight_limit; ++i) {
            TyrArtistHist *a = artists[i];
            char *before = t_num(a->prior_plays);
            char *sub = xfmt("last played in %d", a->last_prior_year);
            char *detail = xfmt("%s earlier plays · none in %d", before, year);
            tyr_add_hist_artist(&r->DroppedArtists, a, (int)i + 1, sub, detail, page);
            free(before);
        }

        an = 0;
        for (size_t i = 0; i < artist_hist.cap; ++i) {
            TyrArtistHist *a = artist_hist.entries[i].val;
            if (a && a->prior_plays == 0 && a->cur_plays > 0 && a->later_plays > 0) artists[an++] = a;
        }
        if (an > 1) qsort(artists, an, sizeof(*artists), tyr_cmp_artist_staying);
        for (size_t i = 0; i < an && i < insight_limit; ++i) {
            TyrArtistHist *a = artists[i];
            char *cur = t_num(a->cur_plays), *later = t_num(a->later_plays);
            char *sub = xfmt("first heard in %d · last played in %d", a->first_year, a->last_year);
            char *detail = xfmt("%s plays in %d · %s in later years", cur, year, later);
            tyr_add_hist_artist(&r->StayingArtists, a, (int)i + 1, sub, detail, page);
            free(cur); free(later);
        }
        free(artists);

        TyrTrackHist **tracks = xcalloc(track_hist.count ? track_hist.count : 1, sizeof(*tracks));
        size_t tn = 0;
        for (size_t i = 0; i < track_hist.cap; ++i) {
            TyrTrackHist *t = track_hist.entries[i].val;
            if (t && t->cur_plays > 0 && t->cur_months == 0xFFFu) tracks[tn++] = t;
        }
        if (tn > 1) qsort(tracks, tn, sizeof(*tracks), tyr_cmp_track_allyear);
        for (size_t i = 0; i < tn && i < insight_limit; ++i) {
            TyrTrackHist *t = tracks[i];
            char *plays_s = t_num(t->cur_plays);
            char *sub = tyr_track_subtitle(t->artist, t->album);
            char *detail = xfmt("%s plays · 12 of 12 months", plays_s);
            tyr_add_hist_track(&r->AllYearTracks, t, (int)i + 1, sub, detail, page);
            free(plays_s);
        }

        tn = 0;
        for (size_t i = 0; i < track_hist.cap; ++i) {
            TyrTrackHist *t = track_hist.entries[i].val;
            if (t && t->cur_plays >= 3 && t->prior_plays == 0 && t->later_plays == 0) tracks[tn++] = t;
        }
        if (tn > 1) qsort(tracks, tn, sizeof(*tracks), tyr_cmp_track_oneseason);
        for (size_t i = 0; i < tn && i < insight_limit; ++i) {
            TyrTrackHist *t = tracks[i];
            char *plays_s = t_num(t->cur_plays);
            char *sub = tyr_track_subtitle(t->artist, t->album);
            char *detail = xfmt("%s plays · only in %d", plays_s, year);
            tyr_add_hist_track(&r->OneSeasonTracks, t, (int)i + 1, sub, detail, page);
            free(plays_s);
        }
        free(tracks);
        tyr_free_history(&track_hist, &artist_hist);
    }

    /* Highlights for the year. */
    {
        const char *best_key = NULL;
        TyrCountAgg *best = NULL;
        for (size_t i = 0; i < cur.day_stats.cap; ++i) {
            const char *key = cur.day_stats.entries[i].key;
            TyrCountAgg *c = cur.day_stats.entries[i].val;
            if (!key || !c) continue;
            if (!best || c->plays > best->plays || (c->plays == best->plays && c->secs > best->secs)) { best = c; best_key = key; }
        }
        if (best && best_key) {
            Time day = tyr_parse_day(best_key);
            char *date = t_go_date(day);
            char *plays = t_num(best->plays);
            char *dur = t_dur(best->secs);
            char *detail = xfmt("%s plays · %s", plays, dur);
            tyr_add_stat(&r->Highlights, "Busiest day", date, detail);
            free(date); free(plays); free(dur); free(detail);
        }
    }
    {
        int best_m = 0;
        TyrCountAgg *best = NULL;
        for (int m = 1; m <= 12; ++m) {
            char *key = xfmt("%04d-%02d", year, m);
            TyrCountAgg *c = map_get(&cur.month_stats, key);
            free(key);
            if (c && (!best || c->plays > best->plays || (c->plays == best->plays && c->secs > best->secs))) { best = c; best_m = m; }
        }
        if (best && best_m > 0) {
            char *plays = t_num(best->plays);
            char *dur = t_dur(best->secs);
            char *detail = xfmt("%s plays · %s", plays, dur);
            tyr_add_stat(&r->Highlights, "Top month", TYR_MONTH_FULL[best_m - 1], detail);
            free(plays); free(dur); free(detail);
        }
    }
    {
        size_t n = map_count(&cur.day_stats);
        char **keys = xcalloc(n ? n : 1, sizeof(*keys));
        size_t kc = 0;
        for (size_t i = 0; i < cur.day_stats.cap; ++i) {
            if (cur.day_stats.entries[i].key && cur.day_stats.entries[i].val) keys[kc++] = cur.day_stats.entries[i].key;
        }
        if (kc > 1) qsort(keys, kc, sizeof(*keys), tyr_cmp_key_ptr);
        int best_len = 0, run = 0;
        Time best_start = {0}, best_end = {0}, run_start = {0}, prev_day = {0};
        for (size_t i = 0; i < kc; ++i) {
            Time d = tyr_parse_day(keys[i]);
            if (!d.valid) continue;
            if (run > 0 && t_compare_time(d, t_add_days(prev_day, 1)) == 0) run++;
            else { run = 1; run_start = d; }
            prev_day = d;
            if (run > best_len) { best_len = run; best_start = run_start; best_end = d; }
        }
        free(keys);
        if (best_len > 0) {
            char *val = xfmt("%d day%s", best_len, best_len == 1 ? "" : "s");
            char *start = t_go_date(best_start);
            char *end = t_go_date(best_end);
            char *detail = best_len == 1 ? xstrdup(start) : xfmt("%s – %s", start, end);
            tyr_add_stat(&r->Highlights, "Longest streak", val, detail);
            free(val); free(start); free(end); free(detail);
        }
    }
    {
        int best = 0, best_i = -1, total = 0;
        for (int i = 0; i < 7; ++i) {
            total += cur.weekday_plays[i];
            if (cur.weekday_plays[i] > best) { best = cur.weekday_plays[i]; best_i = i; }
        }
        if (best_i >= 0 && best > 0 && total > 0) {
            char *share = t_pct(t_percent((double)best, (double)total));
            char *plays = t_num(best);
            char *detail = xfmt("%s of plays · %s plays", share, plays);
            tyr_add_stat(&r->Highlights, "Peak weekday", WEEKDAY_FULL[best_i], detail);
            free(share); free(plays); free(detail);
        }
    }
    {
        int best = 0, best_i = -1, total = 0;
        for (int i = 0; i < 24; ++i) {
            total += cur.hour_plays[i];
            if (cur.hour_plays[i] > best) { best = cur.hour_plays[i]; best_i = i; }
        }
        if (best_i >= 0 && best > 0 && total > 0) {
            char *val = xfmt("%02d:00–%02d:00", best_i, (best_i + 1) % 24);
            char *share = t_pct(t_percent((double)best, (double)total));
            char *plays = t_num(best);
            char *detail = xfmt("%s of plays · %s plays", share, plays);
            tyr_add_stat(&r->Highlights, "Peak hour", val, detail);
            free(val); free(share); free(plays); free(detail);
        }
    }
    {
        const char *best_name = NULL;
        TyrCountAgg *best = NULL;
        for (size_t i = 0; i < cur.client_stats.cap; ++i) {
            const char *key = cur.client_stats.entries[i].key;
            TyrCountAgg *c = cur.client_stats.entries[i].val;
            if (!key || !c) continue;
            if (!best || c->plays > best->plays) { best = c; best_name = key; }
        }
        if (best && best_name) {
            char *share = t_pct(t_percent((double)best->plays, (double)cur.plays));
            char *plays = t_num(best->plays);
            char *detail = xfmt("%s plays · %s of plays", plays, share);
            tyr_add_stat(&r->Highlights, "Top client", best_name, detail);
            free(share); free(plays); free(detail);
        }
    }
    {
        char *v = t_num(cur.repeat_plays);
        tyr_add_stat(&r->Highlights, "Repeat plays", v, cur.repeat_plays == 1 ? "extra same-day play" : "extra same-day plays");
        free(v);
    }
    if (r->ActiveDays > 0) {
        char *avg = t_float((double)cur.plays / (double)r->ActiveDays, 1);
        char *val = xfmt("%s plays", avg);
        char *dur = t_dur(cur.secs / (double)r->ActiveDays);
        char *detail = xfmt("%s listening per active day", dur);
        tyr_add_stat(&r->Highlights, "Daily average", val, detail);
        free(avg); free(val); free(dur); free(detail);
    }
    if (cur.artist_count > 0 && cur.credited_plays > 0) {
        TyrArtist *top = cur.artist_list[0];
        char *share = t_pct(t_percent((double)top->plays, (double)cur.credited_plays));
        char *plays = t_num(top->plays);
        char *detail = xfmt("%s · %s plays", t_safe(top->name), plays);
        tyr_add_stat(&r->Highlights, "Top artist share", share, detail);
        free(share); free(plays); free(detail);
    }

    {
        int max_month = 0;
        TyrCountAgg *mc[12] = {0};
        StringMap month_tracks[12] = {0};
        for (size_t pi = 0; pi < plays->count; ++pi) {
            const Play *p = &plays->items[pi];
            if (t_local_year(p->Played) != year) continue;
            int mo = t_local_month(p->Played);
            if (mo < 1 || mo > 12) continue;
            char *tk = tyr_track_key(p);
            TyrCountAgg *tc = map_get(&month_tracks[mo - 1], tk);
            if (!tc) {
                tc = xcalloc(1, sizeof(*tc));
                map_set(&month_tracks[mo - 1], tk, tc);
            }
            tc->plays++;
            tc->secs += p->Duration;
            free(tk);
        }
        for (int m = 1; m <= 12; ++m) {
            char *key = xfmt("%04d-%02d", year, m);
            mc[m - 1] = map_get(&cur.month_stats, key);
            free(key);
            if (mc[m - 1] && mc[m - 1]->plays > max_month) max_month = mc[m - 1]->plays;
        }
        for (int m = 1; m <= 12; ++m) {
            YearReviewMonth item = {0};
            item.Label = xstrdup(TYR_MONTH_SHORT[m - 1]);
            item.Plays = mc[m - 1] ? mc[m - 1]->plays : 0;
            item.Seconds = mc[m - 1] ? mc[m - 1]->secs : 0;
            item.Bar = t_percent((double)item.Plays, (double)max_month);
            StringMap *mt = &month_tracks[m - 1];
            const char *best_key = NULL;
            TyrCountAgg *best = NULL;
            for (size_t k = 0; k < mt->cap; ++k) {
                const char *key = mt->entries[k].key;
                TyrCountAgg *c = mt->entries[k].val;
                if (!key || !c) continue;
                if (!best || c->plays > best->plays ||
                    (c->plays == best->plays && c->secs > best->secs)) {
                    best = c;
                    best_key = key;
                }
            }
            if (best && best_key) {
                TyrTrack *bt = map_get(&cur.tracks, best_key);
                if (bt) {
                    item.TopTrackName = xstrdup(t_safe(bt->name));
                    item.TopTrackArtist = xstrdup(t_safe(bt->artist));
                    item.TopTrackImage = xstrdup(t_safe(bt->image));
                    item.TopTrackURL = tyr_track_url(page, bt->source, bt->source_url,
                                                     bt->artist, bt->release, bt->name);
                    item.TopTrackPlays = best->plays;
                }
            }
            char *ps = t_num(item.Plays);
            char *dur = t_dur(item.Seconds);
            if (item.TopTrackName && *item.TopTrackName) {
                char *tp = t_num(item.TopTrackPlays);
                item.Title = xfmt("%s: %s plays · %s · top: %s (%s plays)",
                                  TYR_MONTH_FULL[m - 1], ps, dur, item.TopTrackName, tp);
                free(tp);
            } else {
                item.Title = xfmt("%s: %s plays · %s", TYR_MONTH_FULL[m - 1], ps, dur);
            }
            free(ps); free(dur);
            VEC_APPEND(r->Months, item);
        }
        for (int m = 0; m < 12; ++m) {
            for (size_t k = 0; k < month_tracks[m].cap; ++k) {
                free(month_tracks[m].entries[k].key);
                free(month_tracks[m].entries[k].val);
            }
            free(month_tracks[m].entries);
        }
    }

    /* Firsts: earliest event of the year and first discoveries. */
    StringMap seen_artists = {0}, seen_albums = {0}, seen_tracks = {0};
    Play **year_plays = xcalloc(plays->count ? plays->count : 1, sizeof(*year_plays));
    size_t year_count = 0;
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        int y = t_local_year(p->Played);
        if (y < year) {
            for (size_t j = 0; j < p->ArtistNames.count; ++j) {
                if (!p->ArtistNames.items[j] || !*p->ArtistNames.items[j]) continue;
                char *key = t_lower_utf8(p->ArtistNames.items[j]);
                map_set_bool(&seen_artists, key, true);
                free(key);
            }
            if (p->ArtistNames.count == 0) {
                char *name = tyr_play_artist(p);
                if (*name) {
                    char *key = t_lower_utf8(name);
                    map_set_bool(&seen_artists, key, true);
                    free(key);
                }
                free(name);
            }
            char *ak = tyr_album_key(p);
            char *tk = tyr_track_key(p);
            map_set_bool(&seen_albums, ak, true);
            map_set_bool(&seen_tracks, tk, true);
            free(ak); free(tk);
        } else if (y == year) {
            year_plays[year_count++] = (Play *)p;
        }
    }
    if (year_count > 1) qsort(year_plays, year_count, sizeof(*year_plays), tyr_cmp_play_ptr);
    {
        StringMap new_artists = {0}, new_albums = {0}, new_tracks = {0};
        for (size_t i = 0; i < year_count; ++i) {
            Play *p = year_plays[i];
            char *ak = tyr_album_key(p);
            if (!map_has(&seen_albums, ak) && !map_has(&new_albums, ak)) {
                map_set_bool(&new_albums, ak, true);
                r->NewAlbums++;
            }
            free(ak);
            char *tk = tyr_track_key(p);
            if (!map_has(&seen_tracks, tk) && !map_has(&new_tracks, tk)) {
                map_set_bool(&new_tracks, tk, true);
                r->NewTracks++;
            }
            free(tk);
            if (p->ArtistNames.count == 0) {
                char *name = tyr_play_artist(p);
                if (*name) {
                    char *key = t_lower_utf8(name);
                    if (!map_has(&seen_artists, key) && !map_has(&new_artists, key)) {
                        map_set_bool(&new_artists, key, true);
                        r->NewArtists++;
                    }
                    free(key);
                }
                free(name);
            } else {
                for (size_t j = 0; j < p->ArtistNames.count; ++j) {
                    const char *name = p->ArtistNames.items[j];
                    if (!name || !*name) continue;
                    char *key = t_lower_utf8(name);
                    if (!map_has(&seen_artists, key) && !map_has(&new_artists, key)) {
                        map_set_bool(&new_artists, key, true);
                        r->NewArtists++;
                    }
                    free(key);
                }
            }
        }
        char *na = t_num(r->NewArtists);
        char *nt = t_num(r->NewTracks);
        char *nal = t_num(r->NewAlbums);
        char *val = xfmt("%s artists", na);
        char *detail = xfmt("%s tracks · %s albums", nt, nal);
        tyr_add_stat(&r->Highlights, "New this year", val, detail);
        free(na); free(nt); free(nal); free(val); free(detail);
        for (size_t k = 0; k < new_artists.cap; ++k) free(new_artists.entries[k].key);
        free(new_artists.entries);
        for (size_t k = 0; k < new_albums.cap; ++k) free(new_albums.entries[k].key);
        free(new_albums.entries);
        for (size_t k = 0; k < new_tracks.cap; ++k) free(new_tracks.entries[k].key);
        free(new_tracks.entries);
    }
    if (year_count > 0) {
        Play *first = year_plays[0];
        char *artist = tyr_play_artist(first);
        char *subtitle;
        if (*artist && first->Album && *first->Album) subtitle = xfmt("%s · %s", artist, first->Album);
        else if (*artist) subtitle = xstrdup(artist);
        else subtitle = xstrdup(t_safe(first->Album));
        tyr_add_first(&r->Firsts, "First play", first->Track, subtitle, first->Played);
        free(artist);

        bool found_track = false, found_album = false, found_artist = false;
        for (size_t i = 0; i < year_count; ++i) {
            Play *p = year_plays[i];
            if (!found_track) {
                char *tk = tyr_track_key(p);
                if (!map_has(&seen_tracks, tk)) {
                    char *a = tyr_play_artist(p);
                    char *sub = xfmt("%s", *a ? a : "New track");
                    tyr_add_first(&r->Firsts, "First new track", p->Track, sub, p->Played);
                    free(a);
                    found_track = true;
                }
                free(tk);
            }
            if (!found_album) {
                char *ak = tyr_album_key(p);
                if (!map_has(&seen_albums, ak)) {
                    char *sub = xstrdup(t_safe(p->ArtistCredit));
                    tyr_add_first(&r->Firsts, "First new album", p->Album, sub, p->Played);
                    found_album = true;
                }
                free(ak);
            }
            if (!found_artist) {
                for (size_t j = 0; j < p->ArtistNames.count; ++j) {
                    const char *name = p->ArtistNames.items[j];
                    if (!name || !*name) continue;
                    char *key = t_lower_utf8(name);
                    bool fresh = !map_has(&seen_artists, key);
                    free(key);
                    if (fresh) {
                        char *sub = xfmt("first heard on %s", t_safe(p->Track));
                        tyr_add_first(&r->Firsts, "First new artist", name, sub, p->Played);
                        found_artist = true;
                        break;
                    }
                }
            }
            if (found_track && found_album && found_artist) break;
        }
    }
    free(year_plays);
    return r;
}
