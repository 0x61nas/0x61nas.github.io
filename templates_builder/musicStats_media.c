#define _GNU_SOURCE
#include "musicStats.h"
#include <math.h>
#include <pthread.h>
#include <unistd.h>
#include "musicStats_words.h"

static void sleep_seconds(double seconds)
{
    if (seconds <= 0) return;
    struct timespec ts;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

typedef struct LinkRateGate {
    pthread_mutex_t mu;
    double next;
    double interval;
} LinkRateGate;

static LinkRateGate g_lb_gate = { .mu = PTHREAD_MUTEX_INITIALIZER, .interval = 0.1 };
static LinkRateGate g_discogs_gate = { .mu = PTHREAD_MUTEX_INITIALIZER, .interval = 1.0 };
static LinkRateGate g_mb_gate = { .mu = PTHREAD_MUTEX_INITIALIZER, .interval = 1.0 };
static LinkRateGate g_lastfm_gate = { .mu = PTHREAD_MUTEX_INITIALIZER, .interval = 0.5 };
static LinkRateGate g_audiodb_gate = { .mu = PTHREAD_MUTEX_INITIALIZER, .interval = 1.0 };
static LinkRateGate g_itunes_gate = { .mu = PTHREAD_MUTEX_INITIALIZER, .interval = 1.0 };

#define MUSICSTATS_LINK_BUDGET_SECONDS 15.0
#define MUSICSTATS_LINK_PROVIDER_FAILURES 1
#define MUSICSTATS_JELLYFIN_LIBRARY_THRESHOLD 2000
#define MUSICSTATS_GENRE_FALLBACK_BUDGET_SECONDS 10.0

static double link_mono_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void link_gate_wait(LinkRateGate *g)
{
    pthread_mutex_lock(&g->mu);
    double now = link_mono_now();
    double at = g->next > now ? g->next : now;
    g->next = at + g->interval;
    pthread_mutex_unlock(&g->mu);
    if (at > now) sleep_seconds(at - now);
}

static void link_gates_reset(void)
{
    LinkRateGate *gates[6] = { &g_lb_gate, &g_discogs_gate, &g_mb_gate, &g_lastfm_gate, &g_audiodb_gate, &g_itunes_gate };
    for (size_t i = 0; i < 6; ++i) {
        pthread_mutex_lock(&gates[i]->mu);
        gates[i]->next = 0;
        pthread_mutex_unlock(&gates[i]->mu);
    }
}

/* ========================================================================== */
/* Dynamic theme                                                              */
/* ========================================================================== */

static double norm_hue(double h)
{
    h = fmod(h, 360.0);
    if (h < 0) h += 360.0;
    return h;
}

static double clamp01(double v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
static double clamp_hsl(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

static double hue_to_rgb(double p, double q, double t)
{
    if (t < 0) t += 1;
    if (t > 1) t -= 1;
    if (t < 1.0 / 6.0) return p + (q - p) * 6 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6;
    return p;
}

static void hsl_to_rgb(double h, double s, double l, double *r, double *g, double *b)
{
    h = norm_hue(h) / 360.0;
    if (s == 0) { *r = *g = *b = l; return; }
    double q = l < 0.5 ? l * (1 + s) : l + s - l * s;
    double p = 2 * l - q;
    *r = hue_to_rgb(p, q, h + 1.0 / 3.0);
    *g = hue_to_rgb(p, q, h);
    *b = hue_to_rgb(p, q, h - 1.0 / 3.0);
}

static char *hsl_css(double h, double s, double l)
{
    return xfmt("hsl(%.1f %.1f%% %.1f%%)", norm_hue(h), clamp01(s) * 100.0, clamp_hsl(l, 0, 100));
}

static char *hsla_css(double h, double s, double l, double a)
{
    return xfmt("hsla(%.1f, %.1f%%, %.1f%%, %.2f)", norm_hue(h), clamp01(s) * 100.0, clamp_hsl(l, 0, 100), clamp01(a));
}

static char *hsl_hex(double h, double s, double l)
{
    double r, g, b;
    hsl_to_rgb(h, s, l, &r, &g, &b);
    return xfmt("#%02x%02x%02x", (int)round(r * 255.0), (int)round(g * 255.0), (int)round(b * 255.0));
}

static double linear_channel(double c)
{
    if (c <= 0.03928) return c / 12.92;
    return pow((c + 0.055) / 1.055, 2.4);
}

static char *ink_for(double h, double s, double l)
{
    double r, g, b;
    hsl_to_rgb(h, s, l, &r, &g, &b);
    double lum = 0.2126 * linear_channel(r) + 0.7152 * linear_channel(g) + 0.0722 * linear_channel(b);
    return xstrdup(lum > 0.25 ? "#04211e" : "#ffffff");
}

static char *artwork_theme_css(double hue, double sat, double hue2, double sat2)
{
    char *la = hsl_css(hue, sat, 39);
    char *la2 = hsl_css(hue2, sat2, 44);
    double ds = clamp_hsl(sat + 0.04, 0.40, 0.90);
    double ds2 = clamp_hsl(sat2 + 0.04, 0.40, 0.90);
    char *da = hsl_css(hue, ds, 64);
    char *da2 = hsl_css(hue2, ds2, 68);
    char *ink_l = ink_for(hue, sat, 39);
    char *ink_d = ink_for(hue, ds, 64);
    char *soft_l = hsla_css(hue, sat, 39, 0.10);
    char *soft_d = hsla_css(hue, ds, 64, 0.12);
    char *bg = hsl_css(hue, 0.20, 97.3);
    char *surface = hsl_css(hue, 0.18, 99.5);
    char *surface2 = hsl_css(hue, 0.18, 92.5);
    char *border = hsla_css(hue, 0.35, 15, 0.10);
    char *shadow_c = hsla_css(hue, 0.55, 8, 0.10);
    char *dbg = hsl_css(hue, 0.24, 5.5);
    char *dsurf = hsl_css(hue, 0.20, 9.0);
    char *dsurf2 = hsl_css(hue, 0.20, 14.0);
    char *dborder = hsla_css(hue, 0.60, 82, 0.16);
    char *light = xfmt(":root{--accent:%s;--accent-2:%s;--accent-ink:%s;--accent-soft:%s;--bg:%s;--surface:%s;--surface-2:%s;--border:%s;--shadow:0 16px 40px %s;--seg-0:%s;--seg-1:%s;}",
        la, la2, ink_l, soft_l, bg, surface, surface2, border, shadow_c, la, la2);
    char *dark = xfmt("@media (prefers-color-scheme: dark){:root{--accent:%s;--accent-2:%s;--accent-ink:%s;--accent-soft:%s;--bg:%s;--surface:%s;--surface-2:%s;--border:%s;--shadow:0 18px 50px rgba(0, 0, 0, 0.50);--seg-0:%s;--seg-1:%s;}}",
        da, da2, ink_d, soft_d, dbg, dsurf, dsurf2, dborder, da, da2);
    char *out = xfmt("%s\n%s\n", light, dark);
    free(la); free(la2); free(da); free(da2); free(ink_l); free(ink_d); free(soft_l); free(soft_d);
    free(bg); free(surface); free(surface2); free(border); free(shadow_c);
    free(dbg); free(dsurf); free(dsurf2); free(dborder); free(light); free(dark);
    return out;
}

void musicStats_apply_artwork_theme(MusicStatsPageData *page, ArtworkResult *result, const PlayVec *plays)
{
    (void)plays;
    size_t n = page->TopTracks.count;
    if (n > 12) n = 12;
    for (size_t i = 0; i < n; ++i) {
        TrackStat *play = &page->TopTracks.items[i];
        const char *path = NULL;
        if (result && play->AlbumKey) path = map_get_cstr(&result->LocalPaths, play->AlbumKey);
        if ((!path || !*path) && result && play->Key) path = map_get_cstr(&result->LocalPaths, play->Key);
        if (!path || !*path) path = play->Artwork;
        if (!path || !*path) continue;
        double hue, sat, hue2, sat2;
        if (!musicStats_extract_artwork_theme(path, &hue, &sat, &hue2, &sat2)) continue;
        free(page->ThemeCSS); page->ThemeCSS = artwork_theme_css(hue, sat, hue2, sat2);
        free(page->ThemeColorLight); page->ThemeColorLight = hsl_hex(hue, 0.20, 0.973);
        free(page->ThemeColorDark); page->ThemeColorDark = hsl_hex(hue, 0.22, 0.055);
        free(page->ThemeFrom); page->ThemeFrom = xfmt("%s — %s", t_safe(play->Name), t_safe(play->ArtistName));
        return;
    }
}

void musicStats_apply_year_review_theme(MusicStatsYearReview *review, const char *art_dir)
{
    if (!review || review->Empty) return;
    size_t n = review->TopTracks.count;
    if (n > 12) n = 12;
    for (size_t i = 0; i < n; ++i) {
        const char *image = review->TopTracks.items[i].image;
        if (!image || !*image) continue;
        char *path = NULL;
        if (starts_with(image, "http://") || starts_with(image, "https://") || image[0] == '/') {
            path = xstrdup(image);
        } else {
            char *base = t_path_base(image);
            path = t_path_join(art_dir ? art_dir : "", base);
            free(base);
        }
        double hue, sat, hue2, sat2;
        bool ok = musicStats_extract_artwork_theme(path, &hue, &sat, &hue2, &sat2);
        free(path);
        if (!ok) continue;
        free(review->ThemeCSS); review->ThemeCSS = artwork_theme_css(hue, sat, hue2, sat2);
        free(review->ThemeColorLight); review->ThemeColorLight = hsl_hex(hue, 0.20, 0.973);
        free(review->ThemeColorDark); review->ThemeColorDark = hsl_hex(hue, 0.22, 0.055);
        free(review->ThemeFrom);
        if (i == 0 && review->TopTrackName && *review->TopTrackName)
            review->ThemeFrom = xfmt("%s — %s", t_safe(review->TopTrackName), t_safe(review->TopTrackArtist));
        else
            review->ThemeFrom = xfmt("%s — %s", t_safe(review->TopTracks.items[i].title), t_safe(review->TopTracks.items[i].subtitle));
        return;
    }
}

/* ========================================================================== */
/* Last.fm                                                                    */
/* ========================================================================== */

StringMap *musicStats_cached_lastfm_link_map(const PlayVec *plays)
{
    StringMap *links = xcalloc(1, sizeof(StringMap));
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        if (p->ArtistLastFM && *p->ArtistLastFM) {
            char *k = t_lastfm_artist_key(p->ArtistCredit); map_set_cstr(links, k, p->ArtistLastFM); free(k);
            if (p->ArtistNames.count > 0) {
                char *kn = t_lastfm_artist_key(p->ArtistNames.items[0]); map_set_cstr(links, kn, p->ArtistLastFM); free(kn);
            }
        }
        if (p->AlbumLastFM && *p->AlbumLastFM) {
            char *k = t_lastfm_album_key(p->ArtistCredit, p->Release); map_set_cstr(links, k, p->AlbumLastFM); free(k);
        }
        if (p->TrackLastFM && *p->TrackLastFM) {
            char *k = t_lastfm_track_key(p->ArtistCredit, p->Release, p->Track); map_set_cstr(links, k, p->TrackLastFM); free(k);
        }
    }
    return links;
}

StringMap *musicStats_cached_lastfm_links(const PlayVec *plays)
{
    StringMap *known = xcalloc(1, sizeof(StringMap));
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        const char *artist_name = p->ArtistCredit;
        if (p->ArtistNames.count > 0) artist_name = p->ArtistNames.items[0];
        if (p->ArtistLastFM && *p->ArtistLastFM) map_set_bool(known, p->ArtistLastFM, true);
        else if (p->ArtistLastFMChecked) { char *u = t_lastfm_artist_url(artist_name); if (*u) map_set_bool(known, u, false); free(u); }
        if (p->AlbumLastFM && *p->AlbumLastFM) map_set_bool(known, p->AlbumLastFM, true);
        else if (p->AlbumLastFMChecked && p->Release && *p->Release) {
            char *u = t_lastfm_album_url(artist_name, p->Release); if (*u) map_set_bool(known, u, false); free(u);
        }
        if (p->TrackLastFM && *p->TrackLastFM) map_set_bool(known, p->TrackLastFM, true);
        else if (p->TrackLastFMChecked) {
            char *u = t_lastfm_track_url(artist_name, p->Release, p->Track); if (*u) map_set_bool(known, u, false); free(u);
        }
    }
    return known;
}

typedef struct LastfmCandidate {
    char *Kind;
    char *URL;
    char *CacheKey;
    char *Artist;
    char *Album;
    char *Track;
    char *Method;
} LastfmCandidate;
typedef struct LastfmCandidateVec { LastfmCandidate *items; size_t count, cap; } LastfmCandidateVec;

static void cand_free(LastfmCandidate c)
{
    free(c.Kind); free(c.URL); free(c.CacheKey); free(c.Artist); free(c.Album); free(c.Track); free(c.Method);
}

static void cand_push(LastfmCandidateVec *v, StringMap *seen, LastfmCandidate c)
{
    char *key = xfmt("%s\x01%s", c.Kind, c.URL);
    if (map_has(seen, key)) { free(key); cand_free(c); return; }
    map_set_bool(seen, key, true); free(key);
    if (v->count == v->cap) { v->cap = v->cap ? v->cap * 2 : 64; v->items = realloc(v->items, v->cap * sizeof(LastfmCandidate)); }
    v->items[v->count++] = c;
}

static LastfmCandidate make_artist_candidate(const char *name)
{
    char *cs = clean_space(name ? name : "");
    char *url = t_lastfm_artist_url(cs);
    LastfmCandidate c = {0};
    c.Kind = xstrdup("artist"); c.URL = url; c.CacheKey = t_lastfm_artist_key(cs);
    c.Artist = xstrdup(cs); c.Method = xstrdup("artist.getInfo");
    free(cs);
    return c;
}
static LastfmCandidate make_album_candidate_credit(const char *credit, const char *artist, const char *album)
{
    char *cc = clean_space(credit && *credit ? credit : (artist ? artist : ""));
    char *ca = clean_space(artist ? artist : "");
    char *cb = clean_space(album ? album : "");
    LastfmCandidate c = {0};
    c.Kind = xstrdup("album"); c.URL = t_lastfm_album_url(ca, cb); c.CacheKey = t_lastfm_album_key(cc, cb);
    c.Artist = xstrdup(ca); c.Album = xstrdup(cb); c.Method = xstrdup("album.getInfo");
    free(cc); free(ca); free(cb);
    return c;
}
static LastfmCandidate make_track_candidate_credit(const char *credit, const char *artist, const char *album, const char *track)
{
    char *cc = clean_space(credit && *credit ? credit : (artist ? artist : ""));
    char *ca = clean_space(artist ? artist : "");
    char *cb = clean_space(album ? album : "");
    char *ct = clean_space(track ? track : "");
    LastfmCandidate c = {0};
    c.Kind = xstrdup("track"); c.URL = t_lastfm_track_url(ca, cb, ct);
    c.CacheKey = t_lastfm_track_key(cc, cb, ct);
    c.Artist = xstrdup(ca); c.Track = xstrdup(ct);
    if (*cb) c.Album = xstrdup(cb);
    c.Method = xstrdup("track.getInfo");
    free(cc); free(ca); free(cb); free(ct);
    return c;
}

static void push_artist_candidate(LastfmCandidateVec *out, StringMap *seen, const char *name)
{
    char *n = clean_space(name ? name : "");
    if (*n) cand_push(out, seen, make_artist_candidate(n));
    free(n);
}

static void push_album_candidate(LastfmCandidateVec *out, StringMap *seen,
                                 const char *credit, const char *artist, const char *release)
{
    char *r = clean_space(release ? release : "");
    if (*r) cand_push(out, seen, make_album_candidate_credit(credit, artist, r));
    free(r);
}

static void push_track_candidate(LastfmCandidateVec *out, StringMap *seen,
                                 const char *credit, const char *artist, const char *release, const char *track)
{
    char *t = clean_space(track ? track : "");
    if (*t) cand_push(out, seen, make_track_candidate_credit(credit, artist, release, t));
    free(t);
}

static LastfmCandidateVec build_lastfm_candidates(MusicStatsPageData *page)
{
    LastfmCandidateVec out = {0};
    StringMap seen = {0};

    /* Featured content first: these links are the ones the page shows first, and
       they are also the candidates that should win a limited lookup budget. */
    for (size_t i = 0; i < page->TopArtists.count; ++i)
        push_artist_candidate(&out, &seen, page->TopArtists.items[i].Name);
    for (size_t i = 0; i < page->TopAlbums.count; ++i) {
        AlbumStat *a = &page->TopAlbums.items[i];
        push_artist_candidate(&out, &seen, a->ArtistName);
        push_album_candidate(&out, &seen, a->Artist, a->ArtistName, a->Release);
    }
    for (size_t i = 0; i < page->TopTracks.count; ++i) {
        TrackStat *t = &page->TopTracks.items[i];
        push_artist_candidate(&out, &seen, t->ArtistName);
        push_track_candidate(&out, &seen, t->Artist, t->ArtistName, t->Release, t->Name);
        push_album_candidate(&out, &seen, t->Artist, t->ArtistName, t->Release);
    }
    for (size_t i = 0; i < page->Recent.count; ++i) {
        PlayRow *r = &page->Recent.items[i];
        push_artist_candidate(&out, &seen, r->ArtistName);
        push_track_candidate(&out, &seen, r->Artist, r->ArtistName, r->Release, r->Track);
        push_album_candidate(&out, &seen, r->Artist, r->ArtistName, r->Release);
    }
    for (size_t i = 0; i < page->Repeats.count; ++i) {
        RepeatStat *r = &page->Repeats.items[i];
        push_artist_candidate(&out, &seen, r->ArtistName);
        push_track_candidate(&out, &seen, r->Artist, r->ArtistName, r->Release, r->Name);
        push_album_candidate(&out, &seen, r->Artist, r->ArtistName, r->Release);
    }

    /* Complete tables: resolved progressively across runs as previous results
       are cached. */
    for (size_t i = 0; i < page->AllTracks.count; ++i) {
        TrackStat *t = &page->AllTracks.items[i];
        push_track_candidate(&out, &seen, t->Artist, t->ArtistName, t->Release, t->Name);
        push_album_candidate(&out, &seen, t->Artist, t->ArtistName, t->Release);
        push_artist_candidate(&out, &seen, t->ArtistName);
    }
    for (size_t i = 0; i < page->AllAlbums.count; ++i) {
        AlbumStat *a = &page->AllAlbums.items[i];
        push_artist_candidate(&out, &seen, a->ArtistName);
        push_album_candidate(&out, &seen, a->Artist, a->ArtistName, a->Release);
    }
    for (size_t i = 0; i < page->AllArtists.count; ++i)
        push_artist_candidate(&out, &seen, page->AllArtists.items[i].Name);
    for (size_t i = 0; i < seen.cap; ++i) free(seen.entries[i].key);
    free(seen.entries);
    return out;
}

static char *html_title(const char *html)
{
    const char *lower = t_lower(html ? html : "");
    (void)lower; free((void *)lower);
    const char *h = html ? html : "";
    // case-insensitive search for <title
    const char *start = NULL;
    for (const char *p = h; *p; ++p) {
        if (*p == '<' && (p[1] == 't' || p[1] == 'T') && (p[2] == 'i' || p[2] == 'I') &&
            (p[3] == 't' || p[3] == 'T') && (p[4] == 'l' || p[4] == 'L') && (p[5] == 'e' || p[5] == 'E')) { start = p; break; }
    }
    if (!start) return xstrdup("");
    const char *gt = strchr(start, '>');
    if (!gt) return xstrdup("");
    gt++;
    size_t rest = strlen(gt);
    char *low_rest = t_lower(gt);
    const char *end = strstr(low_rest, "</title>");
    char *out;
    if (!end) out = xstrdup("");
    else { char *raw = xstrndup(gt, (size_t)(end - low_rest)); out = clean_space(raw); free(raw); }
    free(low_rest);
    (void)rest;
    return out;
}

static bool lastfm_check_api(MusicStatsHttp *hc, const char *key, const LastfmCandidate *c, bool *known, char **err)
{
    // Sorted query parameters like Go url.Values.Encode: album, api_key, artist, autocorrect, format, method, track
    Buffer q = {0};
    if (c->Album && *c->Album) { char *e = url_query_escape(c->Album); buf_fmt(&q, "album=%s&", e); free(e); }
    { char *e = url_query_escape(key); buf_fmt(&q, "api_key=%s&", e); free(e); }
    { char *e = url_query_escape(c->Artist ? c->Artist : ""); buf_fmt(&q, "artist=%s&", e); free(e); }
    buf_cstr(&q, "autocorrect=1&format=json&");
    { char *e = url_query_escape(c->Method); buf_fmt(&q, "method=%s&", e); free(e); }
    if (c->Track && *c->Track) { char *e = url_query_escape(c->Track); buf_fmt(&q, "track=%s", e); free(e); }
    else if (q.len > 0 && q.data[q.len - 1] == '&') q.data[--q.len] = '\0';
    char *url = xfmt("https://ws.audioscrobbler.com/2.0/?%s", q.data ? q.data : "");
    free(q.data);
    Buffer body = {0};
    int status = 0;
    char *e = NULL;
    bool ok_http = musicStats_http_get(hc, url, "application/json", NULL, "musicStats/0.5.0", false, &body, &status, NULL, &e);
    free(url);
    if (!ok_http && status == 0) { if (err) *err = e; else free(e); free(body.data); return false; }
    free(e);
    char *jerr = NULL;
    JVal *root = json_parse(body.data ? body.data : "", body.len, &jerr);
    free(body.data);
    if (!root) {
        if (err) *err = xfmt("decode Last.fm API response: %s", jerr ? jerr : "parse error");
        free(jerr);
        return false;
    }
    free(jerr);
    long long api_err = j_int(root, "error", 0);
    if (api_err != 0) {
        const char *msg = j_str(root, "message");
        musicStats_json_free(root);
        if (api_err == 6) { *known = true; return false; }
        if (err) *err = xfmt("Last.fm API: %s (error %lld)", msg, api_err);
        return false;
    }
    if (status < 200 || status >= 300) {
        musicStats_json_free(root);
        if (err) *err = xfmt("Last.fm API: HTTP %d", status);
        return false;
    }
    const char *field = c->Kind;
    const JVal *v = j_get(root, field);
    bool exists = v && v->type != J_NULL && !(v->type == J_OBJECT && v->len == 0) && !(v->type == J_STRING && !*j_str(root, field));
    musicStats_json_free(root);
    *known = true;
    return exists;
}

static bool lastfm_check_page(MusicStatsHttp *hc, const LastfmCandidate *c, bool *known, bool *blocked, char **err)
{
    *blocked = false;
    StringMap headers = {0};
    map_set_cstr(&headers, "Accept", "text/html,application/xhtml+xml,application/xml;q=0.9,image/avif,image/webp,*/*;q=0.8");
    map_set_cstr(&headers, "Accept-Language", "en-US,en;q=0.9");
    map_set_cstr(&headers, "Referer", "https://www.last.fm/");
    Buffer body = {0};
    int status = 0;
    char *e = NULL;
    bool ok = musicStats_http_get(hc, c->URL, NULL, &headers, "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36", false, &body, &status, NULL, &e);
    for (size_t i = 0; i < headers.cap; ++i) if (headers.entries[i].key) { free(headers.entries[i].key); if (headers.entries[i].val) free(headers.entries[i].val); }
    free(headers.entries);
    if (status == 0) {
        if (err) *err = e; else free(e);
        free(body.data);
        *known = false;
        *blocked = true;
        return false;
    }
    free(e);
    if (status == 404) { free(body.data); *known = true; return false; }
    if (status == 401 || status == 403 || status == 406 || status == 408 || status == 425 || status == 429 || status >= 500) {
        free(body.data);
        *known = false;
        *blocked = true;
        return false;
    }
    if (!ok && (status < 200 || status >= 300)) { free(body.data); if (err) *err = xfmt("Last.fm: HTTP %d", status); return false; }
    char *html = body.data ? body.data : xstrdup("");
    // body may contain NUL; use length; assume text
    char *title = html_title(html);
    bool exists = false;
    *known = false;
    if (strstr(title, "Client Challenge") || strstr(title, "Rate Limited") || strstr(title, "Access Denied") || strstr(title, "RateLimited")) {
        *known = false;
        *blocked = true;
    } else if (strstr(title, "Page Not Found") || strstr(title, "404 Not Found")) {
        *known = true; exists = false;
    } else if (strstr(html, "rel=\"canonical\"") || strstr(title, "Last.fm")) {
        *known = true; exists = true;
    }
    free(title);
    if (body.data) free(body.data);
    return exists;
}

static bool lastfm_check(MusicStatsHttp *hc, LastfmConfig *cfg, const LastfmCandidate *c, bool *known, bool *blocked, char **err)
{
    bool exists = false;
    *known = false;
    *blocked = false;
    if (cfg->APIKey && *cfg->APIKey) {
        char *e = NULL;
        exists = lastfm_check_api(hc, cfg->APIKey, c, known, &e);
        if (*known) { if (err) *err = e; else free(e); return exists; }
        free(e);
    }
    return lastfm_check_page(hc, c, known, blocked, err);
}

/* ========================================================================== */
/* External music links: ListenBrainz, Discogs, MusicBrainz, Last.fm          */
/* ========================================================================== */

static bool is_lastfm_url(const char *url)
{
    return url && (strstr(url, "//www.last.fm/") || strstr(url, "//last.fm/"));
}

/* Single-attempt JSON request for link providers. The caller tracks repeated
   provider failures, so a down or rate-limited provider is skipped quickly
   instead of retrying with long backoff for every candidate. Request-specific
   4xx answers do not count as a provider outage. */
static JVal *link_get_json(MusicStatsHttp *hc, const char *url, const StringMap *headers, bool *failed)
{
    Buffer body = {0};
    int status = 0;
    char *e = NULL;
    bool ok = musicStats_http_get(hc, url, "application/json", headers, "musicStats/0.5.0",
                            false, &body, &status, NULL, &e);
    if (!ok) {
        if (failed) {
            *failed = status == 0 || status == 401 || status == 403 || status == 408 ||
                      status == 425 || status == 429 || status >= 500;
        }
        free(e);
        free(body.data);
        return NULL;
    }
    free(e);
    char *jerr = NULL;
    JVal *root = json_parse(body.data ? body.data : "", body.len, &jerr);
    free(jerr);
    free(body.data);
    if (!root) {
        if (failed) *failed = true;
        return NULL;
    }
    return root;
}

static JVal *lb_recording_search(MusicStatsHttp *hc, const char *query, bool *failed)
{
    if (!query || !*query) return NULL;
    char *eq = url_query_escape(query);
    char *url = xfmt("https://labs.api.listenbrainz.org/recording-search/json?query=%s", eq);
    free(eq);
    JVal *root = NULL;
    link_gate_wait(&g_lb_gate);
    root = link_get_json(hc, url, NULL, failed);
    free(url);
    if (!root) return NULL;
    if (root->type != J_ARRAY) { musicStats_json_free(root); return NULL; }
    return root;
}

static char *lb_artist_url(MusicStatsHttp *hc, const LastfmCandidate *c, bool *failed)
{
    if (!c->Artist || !*c->Artist) return NULL;
    JVal *root = lb_recording_search(hc, c->Artist, failed);
    if (!root) return NULL;
    char *out = NULL;
    int tried = 0;
    for (size_t i = 0; i < j_len(root) && tried < 2; ++i) {
        const JVal *it = j_at(root, i);
        if (!it || it->type != J_OBJECT) continue;
        if (t_art_name_score(c->Artist, j_str(it, "artist_credit_name")) < 0.8) continue;
        const char *rid = j_str(it, "recording_mbid");
        if (!*rid) continue;
        tried++;
        char *eq = url_query_escape(rid);
        char *url = xfmt("https://api.listenbrainz.org/1/metadata/recording/?recording_mbids=%s&inc=artist", eq);
        free(eq);
        JVal *meta = NULL;
        link_gate_wait(&g_lb_gate);
        meta = link_get_json(hc, url, NULL, failed);
        free(url);
        if (!meta) break;
        const JVal *rec = j_get(meta, rid);
        if (!rec || rec->type != J_OBJECT) { musicStats_json_free(meta); continue; }
        const JVal *artists = j_get(j_get(rec, "artist"), "artists");
        double best = 0;
        for (size_t j = 0; j < j_len(artists); ++j) {
            const JVal *a = j_at(artists, j);
            if (!a || a->type != J_OBJECT) continue;
            const char *mbid = j_str(a, "artist_mbid");
            double score = t_art_name_score(c->Artist, j_str(a, "name"));
            if (!*mbid || score < 0.75 || score <= best) continue;
            best = score;
            free(out);
            out = xfmt("https://listenbrainz.org/artist/%s/", mbid);
        }
        musicStats_json_free(meta);
        if (out) break;
    }
    musicStats_json_free(root);
    return out;
}

static char *lb_release_url(MusicStatsHttp *hc, const LastfmCandidate *c, bool *failed)
{
    if (!c->Artist || !*c->Artist || !c->Album || !*c->Album) return NULL;
    char *raw = xfmt("%s %s", c->Artist, c->Album);
    char *query = clean_space(raw); free(raw);
    JVal *root = lb_recording_search(hc, query, failed); free(query);
    if (!root) return NULL;
    double best = 0;
    char *out = NULL;
    for (size_t i = 0; i < j_len(root); ++i) {
        const JVal *it = j_at(root, i);
        if (!it || it->type != J_OBJECT) continue;
        const char *mid = j_str(it, "release_mbid");
        if (!*mid) continue;
        double as = t_art_name_score(c->Artist, j_str(it, "artist_credit_name"));
        double rs = t_art_name_score(c->Album, j_str(it, "release_name"));
        if (as < 0.72 || rs < 0.72) continue;
        double score = 0.65 * rs + 0.35 * as;
        if (score <= best) continue;
        best = score;
        free(out);
        out = xfmt("https://listenbrainz.org/release/%s/", mid);
    }
    musicStats_json_free(root);
    return out;
}

static char *lb_track_url(MusicStatsHttp *hc, const LastfmCandidate *c, bool *failed)
{
    if (!c->Artist || !*c->Artist || !c->Track || !*c->Track) return NULL;
    char *raw = xfmt("%s %s", c->Artist, c->Track);
    char *query = clean_space(raw); free(raw);
    JVal *root = lb_recording_search(hc, query, failed); free(query);
    if (!root) return NULL;
    bool has_album = c->Album && *c->Album;
    double best = 0;
    char *out = NULL;
    for (size_t i = 0; i < j_len(root); ++i) {
        const JVal *it = j_at(root, i);
        if (!it || it->type != J_OBJECT) continue;
        const char *mid = j_str(it, "recording_mbid");
        if (!*mid) continue;
        double as = t_art_name_score(c->Artist, j_str(it, "artist_credit_name"));
        double ts = t_art_name_score(c->Track, j_str(it, "recording_name"));
        if (as < 0.72 || ts < 0.72) continue;
        double score;
        if (has_album) {
            double rs = t_art_name_score(c->Album, j_str(it, "release_name"));
            score = 0.55 * ts + 0.30 * as + 0.15 * rs;
        } else {
            score = 0.70 * ts + 0.30 * as;
        }
        if (score < 0.68 || score <= best) continue;
        best = score;
        free(out);
        out = xfmt("https://listenbrainz.org/track/%s/", mid);
    }
    musicStats_json_free(root);
    return out;
}

static char *listenbrainz_lookup(MusicStatsHttp *hc, const LastfmCandidate *c, bool *failed)
{
    if (strcmp(c->Kind, "artist") == 0) return lb_artist_url(hc, c, failed);
    if (strcmp(c->Kind, "album") == 0) return lb_release_url(hc, c, failed);
    if (strcmp(c->Kind, "track") == 0) return lb_track_url(hc, c, failed);
    return NULL;
}

static char *discogs_page_url(const char *uri)
{
    char *t = trim_dup(uri ? uri : "");
    if (!*t) { free(t); return NULL; }
    char *out;
    if (strncmp(t, "http://", 7) == 0 || strncmp(t, "https://", 8) == 0) out = xstrdup(t);
    else if (*t == '/') out = xfmt("https://www.discogs.com%s", t);
    else out = xfmt("https://www.discogs.com/%s", t);
    free(t);
    return out;
}

static char *discogs_lookup(MusicStatsHttp *hc, LastfmConfig *cfg, const LastfmCandidate *c, bool *failed)
{
    char *token = trim_dup(cfg->DiscogsToken ? cfg->DiscogsToken : "");
    if (!*token) { free(token); return NULL; }
    Buffer q = {0};
    if (strcmp(c->Kind, "artist") == 0) {
        if (!c->Artist || !*c->Artist) { free(token); return NULL; }
        char *e = url_query_escape(c->Artist); buf_fmt(&q, "q=%s&type=artist&per_page=5", e); free(e);
    } else if (strcmp(c->Kind, "album") == 0) {
        if (!c->Artist || !*c->Artist || !c->Album || !*c->Album) { free(token); return NULL; }
        char *ea = url_query_escape(c->Artist), *er = url_query_escape(c->Album);
        buf_fmt(&q, "artist=%s&release_title=%s&type=release&per_page=5", ea, er);
        free(ea); free(er);
    } else if (strcmp(c->Kind, "track") == 0) {
        if (!c->Artist || !*c->Artist || !c->Track || !*c->Track) { free(token); return NULL; }
        char *ea = url_query_escape(c->Artist), *et = url_query_escape(c->Track);
        buf_fmt(&q, "artist=%s&track=%s&type=release&per_page=5", ea, et);
        free(ea); free(et);
    } else { free(token); return NULL; }
    char *url = xfmt("https://api.discogs.com/database/search?%s", q.data ? q.data : "");
    free(q.data);
    StringMap headers = {0};
    char *auth = xfmt("Discogs token=%s", token); free(token);
    map_set_cstr(&headers, "Authorization", auth); free(auth);
    JVal *root = NULL;
    link_gate_wait(&g_discogs_gate);
    root = link_get_json(hc, url, &headers, failed);
    free(url);
    for (size_t i = 0; i < headers.cap; ++i) {
        if (headers.entries[i].key) { free(headers.entries[i].key); if (headers.entries[i].val) free(headers.entries[i].val); }
    }
    free(headers.entries);
    if (!root) return NULL;
    const JVal *results = j_get(root, "results");
    double best = 0;
    char *best_url = NULL;
    for (size_t i = 0; i < j_len(results); ++i) {
        const JVal *it = j_at(results, i);
        if (!it || it->type != J_OBJECT) continue;
        double score = 0;
        double artist_score = 1;
        double album_score = 1;
        if (strcmp(c->Kind, "artist") == 0) {
            score = t_art_name_score(c->Artist, j_str(it, "title"));
        } else {
            char *full = clean_space(j_str(it, "title"));
            char *artist = NULL;
            char *release = NULL;
            char *sep = strstr(full, " - ");
            if (sep) { *sep = '\0'; artist = trim_dup(full); release = xstrdup(sep + 3); }
            else { artist = xstrdup(""); release = xstrdup(full); }
            artist_score = t_art_name_score(c->Artist, artist);
            album_score = t_art_name_score(c->Album && *c->Album ? c->Album : c->Track, release);
            bool compare_album = c->Album && *c->Album;
            if (compare_album) score = 0.65 * album_score + 0.35 * artist_score;
            else score = artist_score;
            free(full); free(artist); free(release);
        }
        double min_score = 0.8;
        if (strcmp(c->Kind, "artist") != 0) {
            bool compare_album = c->Album && *c->Album;
            min_score = compare_album ? 0.65 : 0.8;
            if (artist_score < 0.72 || (compare_album && album_score < 0.55)) continue;
        }
        if (score < min_score || score <= best) continue;
        char *candidate = discogs_page_url(j_str(it, "uri"));
        if (!candidate) continue;
        best = score;
        free(best_url);
        best_url = candidate;
    }
    musicStats_json_free(root);
    return best_url;
}

static char *lucene_phrase(const char *s)
{
    Buffer b = {0};
    buf_char(&b, '"');
    for (const char *p = s ? s : ""; *p; ++p) {
        if (*p == '"' || *p == '\\') buf_char(&b, '\\');
        buf_char(&b, *p);
    }
    buf_char(&b, '"');
    return b.data ? b.data : xstrdup("\"\"");
}

static JVal *musicbrainz_search(MusicStatsHttp *hc, const char *entity, const char *query, bool *failed)
{
    char *eq = url_query_escape(query);
    char *url = xfmt("https://musicbrainz.org/ws/2/%s/?query=%s&fmt=json&limit=5", entity, eq);
    free(eq);
    JVal *root = NULL;
    link_gate_wait(&g_mb_gate);
    root = link_get_json(hc, url, NULL, failed);
    free(url);
    return root;
}

static char *mb_artist_credit(const JVal *item)
{
    const JVal *ac = j_get(item, "artist-credit");
    Buffer b = {0};
    for (size_t i = 0; i < j_len(ac); ++i) {
        const JVal *a = j_at(ac, i);
        if (!a || a->type != J_OBJECT) continue;
        buf_cstr(&b, j_str(a, "name"));
        buf_cstr(&b, j_str(a, "joinphrase"));
    }
    return b.data ? b.data : xstrdup("");
}

static char *mb_artist_url(MusicStatsHttp *hc, const LastfmCandidate *c, bool *failed)
{
    if (!c->Artist || !*c->Artist) return NULL;
    char *p = lucene_phrase(c->Artist);
    char *query = xfmt("artist:%s", p); free(p);
    JVal *root = musicbrainz_search(hc, "artist", query, failed); free(query);
    if (!root) return NULL;
    const JVal *items = j_get(root, "artists");
    double best = 0;
    char *out = NULL;
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        if (!it || it->type != J_OBJECT) continue;
        const char *id = j_str(it, "id");
        double score = t_art_name_score(c->Artist, j_str(it, "name"));
        if (!*id || score < 0.8 || score <= best) continue;
        best = score;
        free(out);
        out = xfmt("https://musicbrainz.org/artist/%s", id);
    }
    musicStats_json_free(root);
    return out;
}

static char *mb_release_url(MusicStatsHttp *hc, const LastfmCandidate *c, bool *failed)
{
    if (!c->Artist || !*c->Artist || !c->Album || !*c->Album) return NULL;
    char *pa = lucene_phrase(c->Artist), *pr = lucene_phrase(c->Album);
    char *query = xfmt("release:%s AND artist:%s", pr, pa); free(pa); free(pr);
    JVal *root = musicbrainz_search(hc, "release", query, failed); free(query);
    if (!root) return NULL;
    const JVal *items = j_get(root, "releases");
    double best = 0;
    char *out = NULL;
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        if (!it || it->type != J_OBJECT) continue;
        const char *id = j_str(it, "id");
        char *artist = mb_artist_credit(it);
        double as = t_art_name_score(c->Artist, artist);
        double rs = t_art_name_score(c->Album, j_str(it, "title"));
        free(artist);
        if (!*id || as < 0.72 || rs < 0.72) continue;
        double score = 0.65 * rs + 0.35 * as;
        if (score < 0.68 || score <= best) continue;
        best = score;
        free(out);
        out = xfmt("https://musicbrainz.org/release/%s", id);
    }
    musicStats_json_free(root);
    return out;
}

static char *mb_recording_url(MusicStatsHttp *hc, const LastfmCandidate *c, bool *failed)
{
    if (!c->Artist || !*c->Artist || !c->Track || !*c->Track) return NULL;
    char *pa = lucene_phrase(c->Artist), *pt = lucene_phrase(c->Track);
    char *query = xfmt("recording:%s AND artist:%s", pt, pa); free(pa); free(pt);
    JVal *root = musicbrainz_search(hc, "recording", query, failed); free(query);
    if (!root) return NULL;
    const JVal *items = j_get(root, "recordings");
    bool has_album = c->Album && *c->Album;
    double best = 0;
    char *out = NULL;
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        if (!it || it->type != J_OBJECT) continue;
        const char *id = j_str(it, "id");
        char *artist = mb_artist_credit(it);
        double as = t_art_name_score(c->Artist, artist);
        double ts = t_art_name_score(c->Track, j_str(it, "title"));
        free(artist);
        if (!*id || as < 0.72 || ts < 0.72) continue;
        double score;
        if (has_album) {
            double rs = 0;
            const JVal *rels = j_get(it, "releases");
            for (size_t j = 0; j < j_len(rels); ++j) {
                double s = t_art_name_score(c->Album, j_str(j_at(rels, j), "title"));
                if (s > rs) rs = s;
            }
            score = 0.55 * ts + 0.30 * as + 0.15 * rs;
        } else {
            score = 0.70 * ts + 0.30 * as;
        }
        if (score < 0.68 || score <= best) continue;
        best = score;
        free(out);
        out = xfmt("https://musicbrainz.org/recording/%s", id);
    }
    musicStats_json_free(root);
    return out;
}

static char *musicbrainz_lookup(MusicStatsHttp *hc, const LastfmCandidate *c, bool *failed)
{
    if (strcmp(c->Kind, "artist") == 0) return mb_artist_url(hc, c, failed);
    if (strcmp(c->Kind, "album") == 0) return mb_release_url(hc, c, failed);
    if (strcmp(c->Kind, "track") == 0) return mb_recording_url(hc, c, failed);
    return NULL;
}

static StringMap *build_lastfm_links(MusicStatsPageData *page, StringMap *resolved, StringMap *cached)
{
    StringMap *links = xcalloc(1, sizeof(StringMap));
    #define ADD_LINK(k, u) do { if ((u) && *(u)) map_set_cstr(links, (k), (u)); } while (0)
    #define PICK_LINK(K, CANON) do { \
        if (map_has((resolved), (CANON))) { const char *ru = map_get_cstr((resolved), (CANON)); ADD_LINK((K), ru); } \
        else { const char *cu = map_get_cstr((cached), (K)); ADD_LINK((K), cu); } } while (0)
    #define DO_ARTIST(NAME) do { \
        char *nm = clean_space((NAME) ? (NAME) : ""); \
        if (*nm) { char *k = t_lastfm_artist_key(nm); char *u = t_lastfm_artist_url(nm); PICK_LINK(k, u); free(u); free(k); } free(nm); } while (0)
    #define DO_ARTIST_ALIAS(CREDIT, NAME) do { \
        char *cr = clean_space((CREDIT) ? (CREDIT) : ""); char *nm = clean_space((NAME) ? (NAME) : ""); \
        if (*cr && *nm) { char *k = t_lastfm_artist_key(cr); char *u = t_lastfm_artist_url(nm); PICK_LINK(k, u); free(u); free(k); } free(cr); free(nm); } while (0)
    #define DO_ALBUM(CREDIT, NAME, REL) do { \
        char *cr = clean_space((CREDIT) ? (CREDIT) : ""); char *nm = clean_space((NAME) ? (NAME) : ""); char *rl = clean_space((REL) ? (REL) : ""); \
        if (*cr && *nm && *rl) { char *k = t_lastfm_album_key(cr, rl); char *u = t_lastfm_album_url(nm, rl); PICK_LINK(k, u); free(u); free(k); } free(cr); free(nm); free(rl); } while (0)
    #define DO_TRACK(CREDIT, NAME, REL, TRK) do { \
        char *cr = clean_space((CREDIT) ? (CREDIT) : ""); char *nm = clean_space((NAME) ? (NAME) : ""); char *tr = clean_space((TRK) ? (TRK) : ""); \
        if (*cr && *nm && *tr) { char *k = t_lastfm_track_key(cr, (REL), tr); char *u = t_lastfm_track_url(nm, (REL), tr); PICK_LINK(k, u); free(u); free(k); } free(cr); free(nm); free(tr); } while (0)
    for (size_t i = 0; i < page->AllArtists.count; ++i) DO_ARTIST(page->AllArtists.items[i].Name);
    for (size_t i = 0; i < page->AllAlbums.count; ++i) {
        AlbumStat *a = &page->AllAlbums.items[i];
        DO_ARTIST_ALIAS(a->Artist, a->ArtistName);
        DO_ALBUM(a->Artist, a->ArtistName, a->Release);
    }
    for (size_t i = 0; i < page->AllTracks.count; ++i) {
        TrackStat *t = &page->AllTracks.items[i];
        DO_ARTIST_ALIAS(t->Artist, t->ArtistName);
        DO_ALBUM(t->Artist, t->ArtistName, t->Release);
        DO_TRACK(t->Artist, t->ArtistName, t->Release, t->Name);
    }
    for (size_t i = 0; i < page->Recent.count; ++i) {
        PlayRow *r = &page->Recent.items[i];
        DO_ARTIST_ALIAS(r->Artist, r->ArtistName); DO_ALBUM(r->Artist, r->ArtistName, r->Release); DO_TRACK(r->Artist, r->ArtistName, r->Release, r->Track);
    }
    for (size_t i = 0; i < page->FullLog.count; ++i) {
        PlayRow *r = &page->FullLog.items[i];
        DO_ARTIST_ALIAS(r->Artist, r->ArtistName); DO_ALBUM(r->Artist, r->ArtistName, r->Release); DO_TRACK(r->Artist, r->ArtistName, r->Release, r->Track);
    }
    #undef ADD_LINK
    #undef PICK_LINK
    #undef DO_ARTIST
    #undef DO_ARTIST_ALIAS
    #undef DO_ALBUM
    #undef DO_TRACK
    return links;
}

static void set_resolved_link(StringMap *resolved, StringMap *known, const char *canon, const char *url)
{
    bool exists = url && *url;
    map_set_cstr(resolved, canon, exists ? url : "");
    map_set_bool(known, canon, exists);
}

typedef enum LinkOutcome {
    LINK_OUT_NONE = 0,
    LINK_OUT_VERIFIED_NEW,
    LINK_OUT_VERIFIED_LASTFM,
    LINK_OUT_CACHED,
    LINK_OUT_MISSING,
    LINK_OUT_UNKNOWN,
    LINK_OUT_SKIPPED
} LinkOutcome;

typedef struct LinkJob {
    LastfmCandidate *cand;
    char *cached;
    bool cached_is_lastfm;
    char *url;
    LinkOutcome outcome;
} LinkJob;

typedef enum LinkProvider {
    LINK_PROVIDER_LB = 0,
    LINK_PROVIDER_DISCOGS,
    LINK_PROVIDER_MB
} LinkProvider;

typedef struct LinkWork {
    MusicStatsHttp *hc;
    LastfmConfig *cfg;
    LinkJob *jobs;
    Progress *Prog;
    pthread_mutex_t mu;
    int consecutive_unknown;
    bool lastfm_blocked;
    bool provider_blocked[3];
    int provider_failures[3];
    double deadline;
} LinkWork;

static bool link_budget_exhausted(LinkWork *w)
{
    return w->deadline > 0 && link_mono_now() >= w->deadline;
}

static bool link_provider_is_blocked(LinkWork *w, LinkProvider p)
{
    pthread_mutex_lock(&w->mu);
    bool blocked = w->provider_blocked[p];
    pthread_mutex_unlock(&w->mu);
    return blocked;
}

static bool link_provider_record(LinkWork *w, LinkProvider p, bool failed)
{
    bool newly_blocked = false;
    pthread_mutex_lock(&w->mu);
    if (failed) {
        if (!w->provider_blocked[p]) {
            w->provider_failures[p]++;
            if (w->provider_failures[p] >= MUSICSTATS_LINK_PROVIDER_FAILURES) {
                w->provider_blocked[p] = true;
                newly_blocked = true;
            }
        }
    } else {
        w->provider_failures[p] = 0;
    }
    pthread_mutex_unlock(&w->mu);
    return newly_blocked;
}

static MusicStatsHttp link_http_copy(LinkWork *w)
{
    MusicStatsHttp h = { .timeout_secs = 30.0 };
    if (w->hc) h = *w->hc;
    if (w->deadline > 0) {
        double rem = w->deadline - link_mono_now();
        if (rem < 0.25) rem = 0.25;
        if (h.timeout_secs <= 0 || rem < h.timeout_secs) h.timeout_secs = rem;
    }
    return h;
}

static void link_job_run(LinkWork *w, LinkJob *job)
{
    LastfmConfig *cfg = w->cfg;
    LastfmCandidate *c = job->cand;
    if (link_budget_exhausted(w)) {
        job->outcome = LINK_OUT_SKIPPED;
        return;
    }
    char *url = NULL;
    bool failed = false;
    if (!link_provider_is_blocked(w, LINK_PROVIDER_LB)) {
        MusicStatsHttp lhc = link_http_copy(w);
        url = listenbrainz_lookup(&lhc, c, &failed);
        if (!url && failed && link_budget_exhausted(w)) {
            job->outcome = LINK_OUT_SKIPPED;
            return;
        }
        if (link_provider_record(w, LINK_PROVIDER_LB, failed) && !cfg->Quiet) {
            fprintf(stderr, "links: ListenBrainz unavailable; skipping its lookups for remaining links\n");
        }
    }
    if (!url && link_budget_exhausted(w)) {
        job->outcome = LINK_OUT_SKIPPED;
        return;
    }
    if (!url && !link_provider_is_blocked(w, LINK_PROVIDER_DISCOGS)) {
        failed = false;
        MusicStatsHttp lhc = link_http_copy(w);
        url = discogs_lookup(&lhc, cfg, c, &failed);
        if (!url && failed && link_budget_exhausted(w)) {
            job->outcome = LINK_OUT_SKIPPED;
            return;
        }
        if (link_provider_record(w, LINK_PROVIDER_DISCOGS, failed) && !cfg->Quiet) {
            fprintf(stderr, "links: Discogs unavailable; skipping its lookups for remaining links\n");
        }
    }
    if (!url && link_budget_exhausted(w)) {
        job->outcome = LINK_OUT_SKIPPED;
        return;
    }
    if (!url && !link_provider_is_blocked(w, LINK_PROVIDER_MB)) {
        failed = false;
        MusicStatsHttp lhc = link_http_copy(w);
        url = musicbrainz_lookup(&lhc, c, &failed);
        if (!url && failed && link_budget_exhausted(w)) {
            job->outcome = LINK_OUT_SKIPPED;
            return;
        }
        if (link_provider_record(w, LINK_PROVIDER_MB, failed) && !cfg->Quiet) {
            fprintf(stderr, "links: MusicBrainz unavailable; skipping its lookups for remaining links\n");
        }
    }
    if (url && *url) {
        job->url = url;
        job->outcome = LINK_OUT_VERIFIED_NEW;
        return;
    }
    free(url);
    if (job->cached && *job->cached && job->cached_is_lastfm && !cfg->Refresh) {
        job->url = xstrdup(job->cached);
        job->outcome = LINK_OUT_CACHED;
        return;
    }
    if (link_budget_exhausted(w)) {
        job->outcome = LINK_OUT_SKIPPED;
        return;
    }
    pthread_mutex_lock(&w->mu);
    bool blocked = w->lastfm_blocked;
    pthread_mutex_unlock(&w->mu);
    if (blocked) {
        job->outcome = LINK_OUT_SKIPPED;
        return;
    }
    link_gate_wait(&g_lastfm_gate);
    if (link_budget_exhausted(w)) {
        job->outcome = LINK_OUT_SKIPPED;
        return;
    }
    pthread_mutex_lock(&w->mu);
    blocked = w->lastfm_blocked;
    pthread_mutex_unlock(&w->mu);
    if (blocked) {
        job->outcome = LINK_OUT_SKIPPED;
        return;
    }
    bool known = false, page_blocked = false;
    char *e = NULL;
    MusicStatsHttp lhc = link_http_copy(w);
    bool exists = lastfm_check(&lhc, cfg, c, &known, &page_blocked, &e);
    bool budget_cut = link_budget_exhausted(w);
    if (e && !cfg->Quiet && !budget_cut) fprintf(stderr, "lastfm: %s: %s\n", c->URL, e);
    free(e);
    if (!known) {
        if (budget_cut) {
            job->outcome = LINK_OUT_SKIPPED;
            return;
        }
        bool announce = false;
        pthread_mutex_lock(&w->mu);
        w->consecutive_unknown++;
        if (page_blocked || w->consecutive_unknown >= 5) {
            if (!w->lastfm_blocked) {
                w->lastfm_blocked = true;
                announce = !cfg->Quiet;
            }
        }
        pthread_mutex_unlock(&w->mu);
        if (announce) {
            fprintf(stderr, "lastfm: rate limit or challenge; skipping Last.fm checks for remaining links and keeping other sources\n");
        }
        job->outcome = LINK_OUT_UNKNOWN;
        return;
    }
    pthread_mutex_lock(&w->mu);
    w->consecutive_unknown = 0;
    pthread_mutex_unlock(&w->mu);
    if (exists) {
        job->url = xstrdup(c->URL);
        job->outcome = LINK_OUT_VERIFIED_LASTFM;
    } else {
        job->outcome = LINK_OUT_MISSING;
    }
}

static void link_job_worker(void *ctx, size_t index)
{
    LinkWork *w = ctx;
    link_job_run(w, &w->jobs[index]);
    LastfmCandidate *c = w->jobs[index].cand;
    progress_advance(w->Prog, c && c->Artist && *c->Artist ? c->Artist : (c ? c->Track : NULL));
}

bool musicStats_resolve_lastfm(MusicStatsHttp *hc, LastfmConfig *cfg, MusicStatsPageData *page, LastfmResult *result)
{
    memset(result, 0, sizeof(*result));
    if (!cfg->Known) cfg->Known = xcalloc(1, sizeof(StringMap));
    if (!cfg->CachedLinks) cfg->CachedLinks = xcalloc(1, sizeof(StringMap));
    if (page->Empty) return true;
    link_gates_reset();
    LastfmCandidateVec cands = build_lastfm_candidates(page);
    StringMap resolved = {0};
    LinkJob *jobs = NULL;
    size_t job_count = 0, job_cap = 0;
    for (size_t i = 0; i < cands.count; ++i) {
        LastfmCandidate *c = &cands.items[i];
        const char *cached_raw = map_get_cstr(cfg->CachedLinks, c->CacheKey);
        char *cached = trim_dup(cached_raw ? cached_raw : "");
        bool cached_is_lastfm = is_lastfm_url(cached);
        if (cfg->Offline) {
            if (*cached) {
                set_resolved_link(&resolved, cfg->Known, c->URL, cached);
                result->Cached++;
            } else {
                map_set_cstr(&resolved, c->URL, "");
            }
            free(cached);
            continue;
        }
        bool found = false;
        bool known_cached = map_get_bool(cfg->Known, c->URL, &found);
        if (!cfg->Refresh && *cached && (!cached_is_lastfm || cfg->CacheVersion >= 4)) {
            set_resolved_link(&resolved, cfg->Known, c->URL, cached);
            result->Cached++;
            free(cached);
            continue;
        }
        if (!cfg->Refresh && !*cached && cfg->CacheVersion >= 4 && found && !known_cached) {
            map_set_cstr(&resolved, c->URL, "");
            result->Cached++;
            free(cached);
            continue;
        }
        if (job_count == job_cap) {
            job_cap = job_cap ? job_cap * 2 : 64;
            jobs = realloc(jobs, job_cap * sizeof(*jobs));
        }
        jobs[job_count++] = (LinkJob){ .cand = c, .cached = cached, .cached_is_lastfm = cached_is_lastfm };
    }
    if (job_count > 0) {
        Progress *prog = progress_start("links", job_count, cfg->Quiet);
        LinkWork work = {
            .hc = hc, .cfg = cfg, .jobs = jobs, .Prog = prog, .mu = PTHREAD_MUTEX_INITIALIZER,
            .deadline = link_mono_now() + MUSICSTATS_LINK_BUDGET_SECONDS,
        };
        int workers = cfg->Workers > 0 ? cfg->Workers : MUSICSTATS_DEFAULT_WORKERS;
        musicStats_parallel_for(job_count, workers, link_job_worker, &work);
        progress_finish(prog, NULL);
        pthread_mutex_destroy(&work.mu);
        for (size_t i = 0; i < job_count; ++i) {
            LinkJob *job = &jobs[i];
            switch (job->outcome) {
                case LINK_OUT_VERIFIED_NEW:
                case LINK_OUT_VERIFIED_LASTFM: result->Verified++; break;
                case LINK_OUT_CACHED: result->Cached++; break;
                case LINK_OUT_MISSING: result->Missing++; break;
                case LINK_OUT_UNKNOWN: result->Unknown++; break;
                case LINK_OUT_SKIPPED: result->Skipped++; break;
                case LINK_OUT_NONE: break;
            }
            if (job->outcome == LINK_OUT_VERIFIED_NEW || job->outcome == LINK_OUT_VERIFIED_LASTFM ||
                job->outcome == LINK_OUT_CACHED || job->outcome == LINK_OUT_MISSING) {
                set_resolved_link(&resolved, cfg->Known, job->cand->URL, job->url);
            }
            free(job->url);
            free(job->cached);
        }
        free(jobs);
    }
    for (size_t i = 0; i < cands.count; ++i) cand_free(cands.items[i]);
    free(cands.items);
    result->Links = *build_lastfm_links(page, &resolved, cfg->CachedLinks);
    if (!cfg->Quiet) {
        fprintf(stderr, "links: %zu links (%d verified, %d cached, %d missing, %d unknown, %d skipped)\n",
                map_count(&result->Links), result->Verified, result->Cached, result->Missing, result->Unknown, result->Skipped);
    }
    return true;
}

void musicStats_apply_lastfm(MusicStatsPageData *page, LastfmResult *result, const char *cache_path)
{
    page->LastFMEnabled = true;
    page->LastFMLinks = result->Links;
    page->LastFMLinkCount = (int)map_count(&result->Links);
    page->LastFMVerified = result->Verified;
    page->LastFMCached = result->Cached;
    page->LastFMMissing = result->Missing;
    page->LastFMUnknown = result->Unknown;
    if (cache_path && *cache_path) {
        const char *base = strrchr(cache_path, '/');
        free(page->LastFMCacheLabel);
        page->LastFMCacheLabel = xstrdup(base ? base + 1 : cache_path);
    }
}

/* ========================================================================== */
/* Lyrics                                                                     */
/* ========================================================================== */

static int cmp_word_ptr(const void *a, const void *b)
{
    const char *x = *(const char *const *)a, *y = *(const char *const *)b;
    return strcmp(x, y);
}
static bool in_common_words(const char *word)
{
    // binary search over sorted generated list
    char *key = (char *)word;
    return bsearch(&key, MUSICSTATS_COMMON_WORDS, MUSICSTATS_COMMON_WORDS_COUNT, sizeof(char *), cmp_word_ptr) != NULL;
}

static bool ends_with_cstr(const char *s, const char *suffix)
{
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && memcmp(s + n - m, suffix, m) == 0;
}

static bool is_common_english_word(const char *word)
{
    if (in_common_words(word)) return true;
    const char *suffixes[5] = {"ing", "ed", "es", "s", "ly"};
    size_t wl = strlen(word);
    for (int i = 0; i < 5; ++i) {
        const char *suf = suffixes[i];
        size_t sl = strlen(suf);
        if (wl < sl || (long)wl - (long)sl < 2 || !ends_with_cstr(word, suf)) continue;
        char *stem = xstrndup(word, wl - sl);
        bool ok = in_common_words(stem);
        if (!ok && (strcmp(suf, "ing") == 0 || strcmp(suf, "ed") == 0)) {
            char *e = xfmt("%se", stem);
            ok = in_common_words(e); free(e);
            size_t stl = strlen(stem);
            if (!ok && stl > 1 && stem[stl - 1] == stem[stl - 2]) {
                char *one = xstrndup(stem, stl - 1);
                ok = in_common_words(one); free(one);
            }
        }
        if (!ok && strcmp(suf, "es") == 0 && ends_with_cstr(stem, "i")) {
            char *y = xfmt("%sy", xstrndup(stem, strlen(stem) - 1));
            // avoid leak concerns; small
            ok = in_common_words(y); free(y);
        }
        free(stem);
        if (ok) return true;
    }
    return false;
}

static void utf8_append_cp(Buffer *b, unsigned cp)
{
    if (cp <= 0x7F) buf_char(b, (char)cp);
    else if (cp <= 0x7FF) { buf_char(b, (char)(0xC0 | (cp >> 6))); buf_char(b, (char)(0x80 | (cp & 0x3F))); }
    else if (cp <= 0xFFFF) { buf_char(b, (char)(0xE0 | (cp >> 12))); buf_char(b, (char)(0x80 | ((cp >> 6) & 0x3F))); buf_char(b, (char)(0x80 | (cp & 0x3F))); }
    else { buf_char(b, (char)(0xF0 | (cp >> 18))); buf_char(b, (char)(0x80 | ((cp >> 12) & 0x3F))); buf_char(b, (char)(0x80 | ((cp >> 6) & 0x3F))); buf_char(b, (char)(0x80 | (cp & 0x3F))); }
}

static const char *detect_script_utf8(const char *value)
{
    int latin = 0, arabic = 0, cyrillic = 0, greek = 0, hebrew = 0, deva = 0, han = 0, hira = 0, kata = 0, hangul = 0, thai = 0, other = 0;
    int total = 0;
    size_t len = strlen(value);
    for (size_t i = 0; i < len;) {
        unsigned cp; int bytes;
        t_utf8_decode(value + i, len - i, &cp, &bytes);
        if (bytes <= 0) break;
        i += (size_t)bytes;
        if (!t_is_letter(cp)) continue;
        total++;
        switch (t_script_kind(cp)) {
            case 1: latin++; break;
            case 2: arabic++; break;
            case 3: cyrillic++; break;
            case 4: greek++; break;
            case 5: hebrew++; break;
            case 6: deva++; break;
            case 7: han++; break;
            case 8: hira++; break;
            case 9: kata++; break;
            case 10: hangul++; break;
            case 11: thai++; break;
            default: other++; break;
        }
    }
    if (total == 0) return "";
    if (latin >= total * 3 / 5) return "en";
    if (han > 0 || hira > 0 || kata > 0) {
        if (hira > 0 || kata > 0) return "ja";
        return "zh";
    }
    const char *best = ""; int bestCount = 0;
    #define PICK(NAME, CNT) if ((CNT) > bestCount) { best = (NAME); bestCount = (CNT); }
    PICK("latin", latin); PICK("arabic", arabic); PICK("cyrillic", cyrillic); PICK("greek", greek);
    PICK("hebrew", hebrew); PICK("devanagari", deva); PICK("han", han); PICK("hiragana", hira);
    PICK("katakana", kata); PICK("hangul", hangul); PICK("thai", thai); PICK("other", other);
    #undef PICK
    if (strcmp(best, "arabic") == 0) return "ar";
    if (strcmp(best, "cyrillic") == 0) return "ru";
    if (strcmp(best, "greek") == 0) return "el";
    if (strcmp(best, "hebrew") == 0) return "he";
    if (strcmp(best, "devanagari") == 0) return "hi";
    if (strcmp(best, "hangul") == 0) return "ko";
    if (strcmp(best, "thai") == 0) return "th";
    return "und";
}

static unsigned latin_confusable(unsigned r)
{
    switch (r) {
        case 0x0430: return 'a'; case 0x0435: return 'e'; case 0x043E: return 'o'; case 0x0440: return 'p';
        case 0x0441: return 'c'; case 0x0443: return 'y'; case 0x0445: return 'x'; case 0x0456: return 'i';
        case 0x0458: return 'j'; case 0x0455: return 's'; case 0x0501: return 'd'; case 0x04BB: return 'h';
        case 0x04CF: return 'l'; case 0x0261: return 'g';
        case 0x03B1: return 'a'; case 0x03B5: return 'e'; case 0x03B9: return 'i'; case 0x03BA: return 'k';
        case 0x03BF: return 'o'; case 0x03C1: return 'p'; case 0x03C4: return 't'; case 0x03C5: return 'u';
        case 0x03C7: return 'x'; case 0x03BD: return 'v';
        default: return r;
    }
}

static char *normalize_lyric_word(const char *raw, const char **lang_out)
{
    *lang_out = "en";
    // replace U+2019 with ' and trim ' from both ends
    Buffer b = {0};
    size_t len = strlen(raw);
    for (size_t i = 0; i < len;) {
        unsigned cp; int bytes;
        t_utf8_decode(raw + i, len - i, &cp, &bytes);
        if (bytes <= 0) break;
        i += (size_t)bytes;
        if (cp == 0x2019) cp = '\'';
        utf8_append_cp(&b, cp);
    }
    char *s = b.data ? b.data : xstrdup("");
    size_t a = 0, z = strlen(s);
    while (a < z && (s[a] == '\'' || (unsigned char)s[a] == 0xE2)) {
        if ((unsigned char)s[a] == 0xE2 && a + 2 < z && (unsigned char)s[a+1] == 0x80 && (unsigned char)s[a+2] == 0x99) a += 3;
        else if (s[a] == '\'') a++;
        else break;
    }
    while (z > a) {
        if (s[z - 1] == '\'') { z--; continue; }
        if (z >= a + 3 && (unsigned char)s[z-3] == 0xE2 && (unsigned char)s[z-2] == 0x80 && (unsigned char)s[z-1] == 0x99) { z -= 3; continue; }
        break;
    }
    char *trimmed = xstrndup(s + a, z - a);
    free(s);
    char *value = t_lower_utf8(trimmed);
    free(trimmed);
    if (!*value) { free(value); return NULL; }
    const char *lang = detect_script_utf8(value);
    if (strcmp(lang, "en") == 0) {
        Buffer nb = {0};
        size_t vl = strlen(value);
        for (size_t i = 0; i < vl;) {
            unsigned cp; int bytes;
            t_utf8_decode(value + i, vl - i, &cp, &bytes);
            if (bytes <= 0) break;
            i += (size_t)bytes;
            utf8_append_cp(&nb, latin_confusable(cp));
        }
        free(value); value = nb.data ? nb.data : xstrdup("");
    } else if (strcmp(lang, "ar") == 0) {
        Buffer nb = {0};
        size_t vl = strlen(value);
        for (size_t i = 0; i < vl;) {
            unsigned cp; int bytes;
            t_utf8_decode(value + i, vl - i, &cp, &bytes);
            if (bytes <= 0) break;
            i += (size_t)bytes;
            if (cp == 0x0640) continue;
            if ((cp >= 0x0610 && cp <= 0x061A) || (cp >= 0x064B && cp <= 0x065F) || cp == 0x0670 || (cp >= 0x06D6 && cp <= 0x06ED)) continue;
            if (cp == 0x0622 || cp == 0x0623 || cp == 0x0625) cp = 0x0627;
            else if (cp == 0x0649) cp = 0x064A;
            utf8_append_cp(&nb, cp);
        }
        free(value); value = nb.data ? nb.data : xstrdup("");
    }
    int letters = 0;
    for (size_t i = 0, vl = strlen(value); i < vl;) {
        unsigned cp; int bytes;
        t_utf8_decode(value + i, vl - i, &cp, &bytes);
        if (bytes <= 0) break;
        i += (size_t)bytes;
        if (t_is_letter(cp)) letters++;
    }
    if (letters == 0 || (strcmp(lang, "en") == 0 && letters < 2)) { free(value); return NULL; }
    *lang_out = lang;
    return value;
}

static bool classify_lyric_line(const char *text, const char **tone)
{
    bool has_foreign = false, has_uncommon = false;
    size_t len = strlen(text);
    Buffer word = {0};
    bool any = false;
    for (size_t i = 0; i <= len;) {
        unsigned cp = 0; int bytes = 0;
        if (i < len) t_utf8_decode(text + i, len - i, &cp, &bytes);
        bool keep = false;
        if (i < len && bytes > 0) {
            keep = t_is_letter(cp) || t_is_digit(cp) || cp == '\'' || cp == 0x2019 || t_is_mark(cp);
        }
        if (keep) {
            if (word.len == 0) any = true;
            utf8_append_cp(&word, cp);
            i += (size_t)bytes;
            continue;
        }
        if (word.len > 0) {
            const char *lang = "en";
            char *w = normalize_lyric_word(word.data, &lang);
            if (w) {
                if (strcmp(lang, "en") != 0) has_foreign = true;
                else if (!is_common_english_word(w)) has_uncommon = true;
                free(w);
            }
            word.len = 0; if (word.data) word.data[0] = '\0';
        }
        if (i >= len) break;
        if (bytes <= 0) bytes = 1;
        i += (size_t)bytes;
    }
    free(word.data);
    if (has_foreign) *tone = "foreign";
    else if (has_uncommon) *tone = "featured";
    else *tone = "texture";
    (void)any;
    return true;
}

static double hash01(const char *s)
{
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        h ^= (uint32_t)*p;
        h *= 16777619u;
    }
    return (double)(h % 100000u) / 100000.0;
}

static char *line_cache_key(const char *text)
{
    char *cs = clean_space(text ? text : "");
    char *low = t_lower_utf8(cs);
    free(cs);
    return low;
}

static bool usable_lyric_line(const char *text)
{
    if (t_utf8_runes(text) > 96) return false;
    for (size_t i = 0, len = strlen(text); i < len;) {
        unsigned cp; int bytes;
        t_utf8_decode(text + i, len - i, &cp, &bytes);
        if (bytes <= 0) break;
        i += (size_t)bytes;
        if (t_is_letter(cp) || t_is_digit(cp)) return true;
    }
    return false;
}

typedef struct LyricTopTrack { char *Key; char *Name; char *Artist; char *Album; int Plays; double Duration; size_t Order; } LyricTopTrack;
typedef struct LyricTopTrackVec { LyricTopTrack *items; size_t count, cap; } LyricTopTrackVec;

static int cmp_lyric_top(const void *a, const void *b)
{
    const LyricTopTrack *x = a, *y = b;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    char *lx = t_lower_utf8(x->Name), *ly = t_lower_utf8(y->Name);
    int c = strcmp(lx, ly);
    free(lx); free(ly);
    if (c != 0) return c;
    return x->Order < y->Order ? -1 : (x->Order > y->Order ? 1 : 0);
}

static LyricTopTrackVec top_tracks_by_plays(const PlayVec *plays, int year)
{
    LyricTopTrackVec out = {0};
    StringMap idx = {0};
    size_t order = 0;
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        if (year > 0 && t_local_year(p->Played) != year) continue;
        LyricTopTrack *t = map_get(&idx, t_safe(p->TrackKey));
        if (!t) {
            t = xcalloc(1, sizeof(LyricTopTrack));
            t->Key = xstrdup(t_safe(p->TrackKey));
            t->Name = xstrdup(t_safe(p->Track));
            t->Artist = xstrdup(t_safe(p->ArtistCredit));
            t->Album = xstrdup(t_safe(p->Release));
            t->Order = order++;
            map_set(&idx, p->TrackKey, t);
            if (out.count == out.cap) { out.cap = out.cap ? out.cap * 2 : 128; out.items = realloc(out.items, out.cap * sizeof(LyricTopTrack)); }
            out.items[out.count++] = *t;
            // ensure the vector item is the canonical copy updated below
        }
        if (p->Duration >= 1 && p->Duration <= 3600 && p->Duration > t->Duration) t->Duration = p->Duration;
        t->Plays++;
    }
    // sync play counts from map pointers
    for (size_t i = 0; i < out.count; ++i) {
        LyricTopTrack *t = map_get(&idx, out.items[i].Key);
        if (t) { out.items[i].Plays = t->Plays; out.items[i].Duration = t->Duration; }
    }
    qsort(out.items, out.count, sizeof(LyricTopTrack), cmp_lyric_top);
    return out;
}

static bool fetch_jellyfin_lyrics(MusicStatsHttp *hc, LyricsConfig *cfg, const LyricTopTrack *track, LyricsRecord **out, char **err);

static void clone_lyrics_map(const StringMap *in, StringMap *out)
{
    if (!in) return;
    for (size_t i = 0; i < in->cap; ++i) {
        if (!in->entries[i].key) continue;
        LyricsRecord *r = in->entries[i].val;
        if (!r) continue;
        map_set(out, in->entries[i].key, r);
    }
}

static bool fetch_jellyfin_lyrics(MusicStatsHttp *hc, LyricsConfig *cfg, const LyricTopTrack *track, LyricsRecord **out, char **err)
{
    *out = NULL;
    char *base = t_jellyfin_base_url(cfg->JellyfinURL);
    if (!*base) { free(base); return true; }
    StringMap headers = {0};
    map_set_cstr(&headers, "X-Emby-Token", cfg->JellyfinKey ? cfg->JellyfinKey : "");
    char *item_id = NULL;
    char *fe = NULL;
    bool found = musicStats_jellyfin_find_audio_id(hc, base, &headers, track->Name, track->Artist, track->Album, true, &item_id, &fe);
    if (!found) { if (err) *err = fe; else free(fe); free(base); return false; }
    if (!item_id || !*item_id) { free(fe); free(item_id); free(base); return true; }
    char *esc = url_path_escape(item_id);
    char *lurl = xfmt("%s/Audio/%s/Lyrics", base, esc);
    JVal *lyrics_root = NULL;
    char *le = NULL;
    bool ok = musicStats_get_json_headers(hc, lurl, &headers, &lyrics_root, &le);
    if (!ok) {
        free(le); le = NULL;
        char *lurl2 = xfmt("%s/Items/%s/Lyrics", base, esc);
        JVal *fb = NULL;
        if (musicStats_get_json_headers(hc, lurl2, &headers, &fb, &le)) { lyrics_root = fb; ok = true; }
        free(lurl2);
    }
    free(lurl); free(esc);
    if (!ok) {
        if (err) *err = le; else free(le);
        free(item_id); free(base);
        return false;
    }
    free(le);
    const JVal *lines_arr = j_get(lyrics_root, "Lyrics");
    LyricsRecord *rec = xcalloc(1, sizeof(LyricsRecord));
    rec->TrackKey = xstrdup(t_safe(track->Key));
    rec->Track = xstrdup(t_safe(track->Name));
    rec->Artist = xstrdup(t_safe(track->Artist));
    rec->Album = xstrdup(t_safe(track->Album));
    rec->Source = xstrdup("Jellyfin");
    rec->SourceID = xstrdup(t_safe(item_id));
    rec->CheckedAt = t_now_time();
    for (size_t i = 0; i < j_len(lines_arr); ++i) {
        const JVal *line = j_at(lines_arr, i);
        const char *raw = j_str(line, "Text");
        char *text = clean_space(raw);
        if (*text) VEC_APPEND(rec->Lines, text); else free(text);
    }
    musicStats_json_free(lyrics_root);
    if (rec->Lines.count == 0) {
        free(rec->TrackKey); free(rec->Track); free(rec->Artist); free(rec->Album); free(rec->Source); free(rec->SourceID); free(rec->Lines.items); free(rec);
        rec = NULL;
    }
    *out = rec;
    free(item_id); free(base);
    return true;
}

bool musicStats_jellyfin_find_audio_id(MusicStatsHttp *hc, const char *base, const StringMap *headers,
                                 const char *track, const char *artist, const char *album,
                                 bool prefer_lyrics, char **id_out, char **err)
{
    *id_out = NULL;
    char *st = clean_space(track ? track : "");
    char *qst = url_query_escape(st); free(st);
    char *url = xfmt("%s/Items?Fields=Album%%2CArtists%%2CAlbumArtist%%2CHasLyrics&IncludeItemTypes=Audio&Limit=25&Recursive=true&searchTerm=%s", base, qst);
    free(qst);
    JVal *root = NULL;
    char *e = NULL;
    if (!musicStats_get_json_headers(hc, url, headers, &root, &e)) { free(url); if (err) *err = e; else free(e); return false; }
    free(url);
    const JVal *items = j_get(root, "Items");
    double best_score = 0;
    const JVal *best = NULL;
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        const char *id = j_str(it, "Id");
        const char *name = j_str(it, "Name");
        if (!*id || !*name) continue;
        const char *item_album = j_str(it, "Album");
        const char *aa = j_str(it, "AlbumArtist");
        char *jartist = NULL;
        if (*aa) jartist = xstrdup(aa);
        else {
            const JVal *artists = j_get(it, "Artists");
            const char *a0 = j_len(artists) ? j_string_value(j_at(artists, 0)) : "";
            jartist = xstrdup(a0 ? a0 : "");
        }
        double score = 0.72 * t_art_name_score(t_safe(track), name) +
            0.23 * t_art_name_score(t_safe(artist), jartist) +
            0.05 * t_art_name_score(t_safe(album), item_album);
        free(jartist);
        if (prefer_lyrics && j_bool(it, "HasLyrics", false)) score += 0.03;
        if (score < 0.62 || score <= best_score) continue;
        best_score = score;
        best = it;
    }
    if (best) *id_out = xstrdup(j_str(best, "Id"));
    musicStats_json_free(root);
    return true;
}

/* LRCLIB fallback: https://lrclib.net/docs */
#define LRCLIB_API_BASE "https://lrclib.net"
#define LRCLIB_USER_AGENT "musicStats/" MUSICSTATS_APP_VERSION " (https://github.com/0x61nas/0x61nas.github.io)"

static void lyrics_free_headers(StringMap *m)
{
    for (size_t i = 0; i < m->cap; ++i) {
        if (!m->entries[i].key) continue;
        free(m->entries[i].key);
        free(m->entries[i].val);
    }
    free(m->entries);
    memset(m, 0, sizeof(*m));
}

static void lrclib_add_lines(StrVec *out, const char *raw, bool synced)
{
    if (!raw || !*raw) return;
    char *copy = xstrdup(raw);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *p = line;
        if (synced) {
            for (;;) {
                while (*p == ' ' || *p == '\t' || *p == '\r') p++;
                if (*p != '[') break;
                char *end = strchr(p, ']');
                if (!end) break;
                p = end + 1;
            }
        }
        char *text = clean_space(p);
        if (*text) VEC_APPEND(*out, text); else free(text);
    }
    free(copy);
}

static LyricsRecord *lrclib_record_from_json(const JVal *obj, const LyricTopTrack *track)
{
    if (!obj || obj->type != J_OBJECT || j_bool(obj, "instrumental", false)) return NULL;
    const char *plain = j_str(obj, "plainLyrics");
    const char *synced = j_str(obj, "syncedLyrics");
    StrVec lines = {0};
    if (plain && *plain) lrclib_add_lines(&lines, plain, false);
    if (lines.count == 0 && synced && *synced) lrclib_add_lines(&lines, synced, true);
    if (lines.count == 0) { free(lines.items); return NULL; }
    LyricsRecord *rec = xcalloc(1, sizeof(LyricsRecord));
    rec->TrackKey = xstrdup(t_safe(track->Key));
    rec->Track = xstrdup(t_safe(track->Name));
    rec->Artist = xstrdup(t_safe(track->Artist));
    rec->Album = xstrdup(t_safe(track->Album));
    rec->Lines = lines;
    rec->Source = xstrdup("LRCLIB");
    long long id = j_int(obj, "id", 0);
    rec->SourceID = id > 0 ? xfmt("%lld", id) : xstrdup("");
    rec->CheckedAt = t_now_time();
    return rec;
}

static bool lrclib_request_json(MusicStatsHttp *hc, LyricsConfig *cfg, const char *url, JVal **out, char **err)
{
    *out = NULL;
    double retry_after = 0;
    for (int attempt = 0; attempt < 2; ++attempt) {
        Buffer body = {0};
        int status = 0;
        StringMap rh = {0};
        char *e = NULL;
        bool ok = musicStats_http_get(hc, url, "application/json", NULL, LRCLIB_USER_AGENT, false,
                                &body, &status, &rh, &e);
        const char *ra = map_get_cstr(&rh, "retry-after");
        if (ra && *ra) {
            char *end = NULL;
            long secs = strtol(ra, &end, 10);
            if (end != ra && secs > 0) retry_after = (double)secs;
        }
        lyrics_free_headers(&rh);
        if (ok) {
            char *jerr = NULL;
            JVal *root = json_parse(body.data ? body.data : "", body.len, &jerr);
            free(body.data);
            free(e);
            if (!root) {
                if (err) *err = xfmt("decode LRCLIB response: %s", jerr ? jerr : "parse error");
                free(jerr);
                return false;
            }
            free(jerr);
            *out = root;
            return true;
        }
        free(body.data);
        if (status == 404) { free(e); return true; }
        if (status == 429 || status == 503) {
            double delay = retry_after > 0 ? retry_after : 1.0;
            if (attempt == 0 && delay <= 30.0) {
                double jitter = delay * 0.3 * ((double)(rand() % 1000) / 1000.0);
                musicStats_sleep_seconds(delay + jitter);
                free(e);
                continue;
            }
            cfg->LrclibBlocked = true;
            if (err) *err = xfmt("LRCLIB rate limited (HTTP %d); skipping remaining tracks", status);
            else free(e);
            return false;
        }
        if (err) *err = e ? e : xfmt("LRCLIB HTTP %d", status);
        else free(e);
        return false;
    }
    if (err) *err = xstrdup("LRCLIB request failed");
    return false;
}

static char *lrclib_get_url(const LyricTopTrack *track)
{
    Buffer q = {0};
    char *e = url_query_escape(t_safe(track->Artist));
    buf_fmt(&q, "artist_name=%s", e); free(e);
    e = url_query_escape(t_safe(track->Name));
    buf_fmt(&q, "&track_name=%s", e); free(e);
    if (track->Album && *track->Album) {
        e = url_query_escape(track->Album);
        buf_fmt(&q, "&album_name=%s", e); free(e);
    }
    long secs = (long)llround(track->Duration);
    if (secs >= 1 && secs <= 3600) buf_fmt(&q, "&duration=%ld", secs);
    char *url = xfmt("%s/api/get?%s", LRCLIB_API_BASE, q.data ? q.data : "");
    free(q.data);
    return url;
}

static char *lrclib_search_url(const LyricTopTrack *track)
{
    Buffer q = {0};
    char *e = url_query_escape(t_safe(track->Name));
    buf_fmt(&q, "track_name=%s", e); free(e);
    if (track->Artist && *track->Artist) {
        e = url_query_escape(track->Artist);
        buf_fmt(&q, "&artist_name=%s", e); free(e);
    }
    char *url = xfmt("%s/api/search?%s", LRCLIB_API_BASE, q.data ? q.data : "");
    free(q.data);
    return url;
}

static const JVal *lrclib_pick_result(const JVal *arr, const LyricTopTrack *track)
{
    const JVal *best = NULL;
    double best_score = 0;
    for (size_t i = 0; i < j_len(arr); ++i) {
        const JVal *it = j_at(arr, i);
        if (!it || it->type != J_OBJECT || j_bool(it, "instrumental", false)) continue;
        const char *plain = j_str(it, "plainLyrics");
        const char *synced = j_str(it, "syncedLyrics");
        if (!(plain && *plain) && !(synced && *synced)) continue;
        const char *name = j_str(it, "trackName");
        if (!*name) name = j_str(it, "name");
        const char *artist = j_str(it, "artistName");
        double score = 0.7 * t_art_name_score(t_safe(track->Name), name) +
                       0.3 * t_art_name_score(t_safe(track->Artist), artist);
        double dur = j_num(it, "duration", 0);
        if (track->Duration >= 1 && dur >= 1) {
            double diff = fabs(dur - track->Duration);
            if (diff <= 2) score += 0.08;
            else if (diff > 15) score -= 0.08;
        }
        if (score < 0.55 || score <= best_score) continue;
        best_score = score;
        best = it;
    }
    return best;
}

static bool fetch_lrclib_lyrics(MusicStatsHttp *hc, LyricsConfig *cfg, const LyricTopTrack *track, LyricsRecord **out, char **err)
{
    *out = NULL;
    if (cfg->LrclibBlocked) {
        if (err) *err = xstrdup("LRCLIB rate limited; skipping remaining tracks");
        return false;
    }
    const char *name = track->Name ? track->Name : "";
    const char *artist = track->Artist ? track->Artist : "";
    if (!*name) return true;
    if (*artist) {
        char *url = lrclib_get_url(track);
        JVal *root = NULL;
        char *e = NULL;
        bool ok = lrclib_request_json(hc, cfg, url, &root, &e);
        free(url);
        if (!ok) { if (err) *err = e; else free(e); return false; }
        if (root) {
            LyricsRecord *rec = lrclib_record_from_json(root, track);
            musicStats_json_free(root);
            if (rec) { *out = rec; return true; }
        }
    }
    if (cfg->LrclibBlocked) {
        if (err) *err = xstrdup("LRCLIB rate limited; skipping remaining tracks");
        return false;
    }
    musicStats_sleep_seconds(0.35);
    char *url = lrclib_search_url(track);
    JVal *root = NULL;
    char *e = NULL;
    bool ok = lrclib_request_json(hc, cfg, url, &root, &e);
    free(url);
    if (!ok) { if (err) *err = e; else free(e); return false; }
    if (root) {
        const JVal *best = lrclib_pick_result(root, track);
        LyricsRecord *rec = best ? lrclib_record_from_json(best, track) : NULL;
        musicStats_json_free(root);
        *out = rec;
    }
    return true;
}

static bool build_lyric_songs(const LyricTopTrackVec *selected, StringMap *entries, int max_songs,
                              LyricSongVec *songs_out, int *distinct_out, int *plays_out, StrVec *sources_out)
{
    LyricSongVec songs = {0};
    StringMap distinct = {0};
    StringMap source_set = {0};
    int total_plays = 0;
    for (size_t ti = 0; ti < selected->count; ++ti) {
        if ((int)songs.count >= max_songs) break;
        const LyricTopTrack *track = &selected->items[ti];
        char *tid = t_track_cache_id(track->Key);
        LyricsRecord *rec = map_get(entries, tid);
        free(tid);
        if (!rec || rec->Lines.count == 0) continue;
        StrVec column = {0};
        char *previous = xstrdup("");
        for (size_t li = 0; li < rec->Lines.count; ++li) {
            char *text = clean_space(rec->Lines.items[li]);
            if (!usable_lyric_line(text)) { free(text); continue; }
            char *key = line_cache_key(text);
            if (strcmp(key, previous) == 0) { free(key); free(text); continue; }
            free(previous); previous = key;
            VEC_APPEND(column, text);
        }
        free(previous);
        if (column.count == 0) { free(column.items); continue; }
        LyricLineVec lines = {0};
        for (size_t index = 0; index < column.count; ++index) {
            const char *text = column.items[index];
            Buffer seed = {0};
            buf_fmt(&seed, "%zu", index);
            buf_char(&seed, '\0'); // placeholder replaced below
            // Build Go seed with real NULs including track key with NUL not 0x01
            seed.len = 0; if (seed.data) seed.data[0] = '\0';
            buf_fmt(&seed, "%zu", index);
            buf_char(&seed, 0);
            char *tk = xstrdup(t_safe(track->Key));
            for (char *p = tk; *p; ++p) if (*p == '\x01') *p = '\0';
            // append key bytes including embedded NULs up to replacing sentinel
            // xstrdup stops at NUL, so recover length from original key string
            free(tk);
            buf_cstr(&seed, text);
            buf_char(&seed, 0);
            size_t keylen = strlen(track->Key); // internal key has no NUL, only \x01
            for (size_t ki = 0; ki < keylen; ++ki) buf_char(&seed, track->Key[ki] == '\x01' ? '\0' : track->Key[ki]);
            Buffer is = {0};
            buf_append(&is, seed.data ? seed.data : "", seed.len);
            buf_cstr(&is, "i");
            double inset = hash01(is.data ? is.data : "") * 1.15;
            // hash01 uses strlen, so NUL would truncate! Implement length-aware hash.
            uint32_t h = 2166136261u;
            for (size_t z = 0; z < is.len; ++z) { h ^= (unsigned char)is.data[z]; h *= 16777619u; }
            inset = ((double)(h % 100000u) / 100000.0) * 1.15;
            free(is.data);
            if (t_utf8_runes(text) > 52) inset *= 0.35;
            Buffer ss = {0};
            buf_append(&ss, seed.data ? seed.data : "", seed.len);
            buf_cstr(&ss, "s");
            uint32_t hs = 2166136261u;
            for (size_t z = 0; z < ss.len; ++z) { hs ^= (unsigned char)ss.data[z]; hs *= 16777619u; }
            double scale = ((double)(hs % 100000u) / 100000.0);
            double sv = 0.93 + scale * 0.14;
            LyricLine line = {0};
            line.Text = xstrdup(text);
            const char *tone = "texture";
            classify_lyric_line(text, &tone);
            line.Tone = xstrdup(tone);
            line.Inset = round(inset * 100.0) / 100.0;
            line.Scale = round(sv * 100.0) / 100.0;
            VEC_APPEND(lines, line);
            char *lk = line_cache_key(text);
            map_set_bool(&distinct, lk, true);
            free(lk);
            free(seed.data); free(ss.data);
        }
        for (size_t ci = 0; ci < column.count; ++ci) free(column.items[ci]);
        free(column.items);
        LyricSong song = {0};
        song.Track = xstrdup(t_safe(rec->Track));
        song.Artist = xstrdup(t_safe(rec->Artist));
        song.Lines = lines;
        VEC_APPEND(songs, song);
        total_plays += track->Plays;
        if (rec->Source && *rec->Source) map_set_bool(&source_set, rec->Source, true);
    }
    if (songs.count == 0) {
        *songs_out = songs;
        if (distinct_out) *distinct_out = 0;
        if (plays_out) *plays_out = 0;
        return false;
    }
    size_t sc = 0;
    char **keys = map_sorted_keys(&source_set, &sc);
    for (size_t i = 0; i < sc; ++i) VEC_APPEND(*sources_out, xstrdup(keys[i]));
    free(keys);
    *songs_out = songs;
    if (distinct_out) *distinct_out = (int)map_count(&distinct);
    if (plays_out) *plays_out = total_plays;
    return true;
}

bool musicStats_resolve_lyrics(MusicStatsHttp *hc, LyricsConfig *cfg, const PlayVec *plays, StringMap *cached, LyricsResult *result)
{
    memset(result, 0, sizeof(*result));
    if (cfg->TopN < 1) cfg->TopN = 20;
    clone_lyrics_map(cached, &result->Entries);
    LyricTopTrackVec top = top_tracks_by_plays(plays, 0);
    if (top.count == 0) return true;
    bool can_fetch = !cfg->Offline;
    bool jf_configured = false;
    if (can_fetch) {
        char *ju = trim_dup(cfg->JellyfinURL ? cfg->JellyfinURL : "");
        char *jk = trim_dup(cfg->JellyfinKey ? cfg->JellyfinKey : "");
        jf_configured = *ju && *jk;
        free(ju); free(jk);
    }
    int attempts = 0, found = 0;
    int max_attempts = cfg->TopN * 3;
    size_t progress_total = top.count;
    if (progress_total > (size_t)max_attempts) progress_total = (size_t)max_attempts;
    Progress *prog = can_fetch ? progress_start("lyrics", progress_total, cfg->Quiet) : NULL;
    const double retry_after = 7 * 24 * 3600.0;
    for (size_t ti = 0; ti < top.count; ++ti) {
        if (found >= cfg->TopN || attempts >= max_attempts) break;
        LyricTopTrack *track = &top.items[ti];
        char *key = t_track_cache_id(track->Key);
        LyricsRecord *rec = map_get(&result->Entries, key);
        if (rec && rec->Lines.count > 0) { found++; attempts++; free(key); progress_set(prog, (size_t)attempts, track->Name); continue; }
        if (rec && rec->Missing && !cfg->Refresh && t_since_seconds(rec->CheckedAt) < retry_after) { attempts++; free(key); progress_set(prog, (size_t)attempts, track->Name); continue; }
        attempts++;
        progress_set(prog, (size_t)attempts, track->Name);
        if (!can_fetch) { free(key); continue; }
        LyricsRecord *fetched = NULL;
        bool jf_failed = false;
        if (jf_configured) {
            char *e = NULL;
            if (!fetch_jellyfin_lyrics(hc, cfg, track, &fetched, &e)) {
                jf_failed = true;
                if (!cfg->Quiet) fprintf(stderr, "lyrics: %s — %s: Jellyfin: %s\n", t_safe(track->Name), t_safe(track->Artist), e ? e : "error");
                free(e);
            }
        }
        bool lrclib_failed = false;
        if (!fetched) {
            bool was_blocked = cfg->LrclibBlocked;
            char *le = NULL;
            if (!fetch_lrclib_lyrics(hc, cfg, track, &fetched, &le)) {
                lrclib_failed = true;
                if (!was_blocked && !cfg->Quiet) fprintf(stderr, "lyrics: %s — %s: LRCLIB: %s\n", t_safe(track->Name), t_safe(track->Artist), le ? le : "error");
                free(le);
            }
            if (!cfg->LrclibBlocked) musicStats_sleep_seconds(0.35);
        }
        if (lrclib_failed) { free(key); continue; }
        if (!fetched || fetched->Lines.count == 0) {
            if (jf_failed) { free(key); continue; }
            LyricsRecord *miss = xcalloc(1, sizeof(LyricsRecord));
            miss->TrackKey = xstrdup(t_safe(track->Key));
            miss->Track = xstrdup(t_safe(track->Name));
            miss->Artist = xstrdup(t_safe(track->Artist));
            miss->Album = xstrdup(t_safe(track->Album));
            miss->Missing = true;
            miss->CheckedAt = t_now_time();
            map_set(&result->Entries, key, miss);
            free(key);
            continue;
        }
        map_set(&result->Entries, key, fetched);
        free(key);
        found++;
        progress_set(prog, (size_t)attempts, track->Name);
    }
    progress_finish(prog, NULL);
    LyricTopTrackVec selected = {0};
    for (size_t ti = 0; ti < top.count && (int)selected.count < cfg->TopN; ++ti) {
        LyricTopTrack *track = &top.items[ti];
        char *key = t_track_cache_id(track->Key);
        LyricsRecord *rec = map_get(&result->Entries, key);
        free(key);
        if (!rec || rec->Lines.count == 0) continue;
        if (selected.count == selected.cap) { selected.cap = selected.cap ? selected.cap * 2 : 32; selected.items = realloc(selected.items, selected.cap * sizeof(LyricTopTrack)); }
        selected.items[selected.count++] = *track;
    }
    if (selected.count == 0) { free(selected.items); return true; }
    LyricSongVec songs = {0};
    int distinct = 0, total_plays = 0;
    StrVec sources = {0};
    bool have = build_lyric_songs(&selected, &result->Entries, 6, &songs, &distinct, &total_plays, &sources);
    free(selected.items);
    if (have) {
        result->Songs = songs;
        result->Distinct = distinct;
        result->Plays = total_plays;
        result->Tracks = (int)songs.count;
        result->Sources = sources;
    }
    return true;
}

int musicStats_fetch_year_lyrics(MusicStatsHttp *hc, LyricsConfig *cfg, const PlayVec *plays, int year,
                           StringMap *entries, int max_songs)
{
    if (!hc || !cfg || !plays || !entries || max_songs < 1 || cfg->Offline) return 0;
    LyricTopTrackVec top = top_tracks_by_plays(plays, year);
    if (top.count == 0) { free(top.items); return 0; }
    bool jf_configured = false;
    char *ju = trim_dup(cfg->JellyfinURL ? cfg->JellyfinURL : "");
    char *jk = trim_dup(cfg->JellyfinKey ? cfg->JellyfinKey : "");
    jf_configured = *ju && *jk;
    free(ju); free(jk);
    int found = 0, fetched_new = 0, attempts = 0;
    int max_attempts = max_songs * 3;
    size_t progress_total = top.count;
    if (progress_total > (size_t)max_attempts) progress_total = (size_t)max_attempts;
    Progress *prog = progress_start("review lyrics", progress_total, cfg->Quiet);
    const double retry_after = 7 * 24 * 3600.0;
    for (size_t ti = 0; ti < top.count && found < max_songs && attempts < max_attempts; ++ti) {
        LyricTopTrack *track = &top.items[ti];
        char *key = t_track_cache_id(track->Key);
        LyricsRecord *rec = map_get(entries, key);
        if (rec && rec->Lines.count > 0) {
            found++;
            attempts++;
            free(key);
            progress_set(prog, (size_t)attempts, track->Name);
            continue;
        }
        if (rec && rec->Missing && !cfg->Refresh && t_since_seconds(rec->CheckedAt) < retry_after) {
            attempts++;
            free(key);
            progress_set(prog, (size_t)attempts, track->Name);
            continue;
        }
        attempts++;
        progress_set(prog, (size_t)attempts, track->Name);
        LyricsRecord *got = NULL;
        bool jf_failed = false;
        if (jf_configured) {
            char *e = NULL;
            if (!fetch_jellyfin_lyrics(hc, cfg, track, &got, &e)) {
                jf_failed = true;
                if (!cfg->Quiet) fprintf(stderr, "lyrics: %s — %s: Jellyfin: %s\n", t_safe(track->Name), t_safe(track->Artist), e ? e : "error");
                free(e);
            }
        }
        bool lrclib_failed = false;
        if (!got) {
            bool was_blocked = cfg->LrclibBlocked;
            char *le = NULL;
            if (!fetch_lrclib_lyrics(hc, cfg, track, &got, &le)) {
                lrclib_failed = true;
                if (!was_blocked && !cfg->Quiet) fprintf(stderr, "lyrics: %s — %s: LRCLIB: %s\n", t_safe(track->Name), t_safe(track->Artist), le ? le : "error");
                free(le);
            }
            if (!cfg->LrclibBlocked) musicStats_sleep_seconds(0.35);
        }
        if (lrclib_failed) { free(key); continue; }
        if (!got || got->Lines.count == 0) {
            if (jf_failed) { free(key); continue; }
            LyricsRecord *miss = xcalloc(1, sizeof(LyricsRecord));
            miss->TrackKey = xstrdup(t_safe(track->Key));
            miss->Track = xstrdup(t_safe(track->Name));
            miss->Artist = xstrdup(t_safe(track->Artist));
            miss->Album = xstrdup(t_safe(track->Album));
            miss->Missing = true;
            miss->CheckedAt = t_now_time();
            map_set(entries, key, miss);
            free(key);
            continue;
        }
        map_set(entries, key, got);
        free(key);
        found++;
        fetched_new++;
    }
    progress_finish(prog, NULL);
    free(top.items);
    return fetched_new;
}

void musicStats_apply_lyrics(MusicStatsPageData *page, LyricsResult *result)
{
    if (!page || result->Songs.count == 0) return;
    page->LyricSongs = result->Songs;
    page->LyricDistinct = result->Distinct;
    page->LyricPlays = result->Plays;
    page->LyricTracks = result->Tracks;
    page->LyricSources = result->Sources;
    for (size_t i = 0; i < result->Songs.count; ++i) page->LyricLinesShown += (int)result->Songs.items[i].Lines.count;
}

void musicStats_build_year_lyrics(const PlayVec *plays, int year, StringMap *cached, int max_songs,
                            LyricSongVec *songs_out, int *distinct_out)
{
    if (distinct_out) *distinct_out = 0;
    if (!songs_out) return;
    songs_out->count = 0;
    if (!plays || !cached || max_songs < 1) return;
    LyricTopTrackVec top = top_tracks_by_plays(plays, year);
    if (top.count == 0) { free(top.items); return; }
    LyricTopTrackVec selected = {0};
    for (size_t ti = 0; ti < top.count && (int)selected.count < max_songs; ++ti) {
        char *key = t_track_cache_id(top.items[ti].Key);
        LyricsRecord *rec = map_get(cached, key);
        free(key);
        if (!rec || rec->Lines.count == 0) continue;
        if (selected.count == selected.cap) {
            selected.cap = selected.cap ? selected.cap * 2 : 16;
            selected.items = realloc(selected.items, selected.cap * sizeof(LyricTopTrack));
        }
        selected.items[selected.count++] = top.items[ti];
    }
    free(top.items);
    if (selected.count == 0) { free(selected.items); return; }
    LyricSongVec songs = {0};
    int distinct = 0, total_plays = 0;
    StrVec sources = {0};
    bool have = build_lyric_songs(&selected, cached, max_songs, &songs, &distinct, &total_plays, &sources);
    free(selected.items);
    for (size_t i = 0; i < sources.count; ++i) free(sources.items[i]);
    free(sources.items);
    if (have) {
        *songs_out = songs;
        if (distinct_out) *distinct_out = distinct;
    }
}

/* ========================================================================== */
/* Genres                                                                     */
/* ========================================================================== */

typedef struct GenreTrack {
    char *TrackID;
    char *AlbumID;
    StrVec ArtistIDs;
    char *Key;
    char *AlbumKey;
    char *Name;
    char *Artist;
    char *ArtistID;
    char *Album;
    char *Release;
    int Plays;
} GenreTrack;
typedef struct GenreTrackVec { GenreTrack *items; size_t count, cap; } GenreTrackVec;

char *t_clean_genre_list_strs(char **items, size_t n, size_t *count_out)
{
    StringMap seen = {0};
    StrVec out = {0};
    if (count_out) *count_out = 0;
    for (size_t i = 0; i < n; ++i) {
        char *label = clean_space(items[i] ? items[i] : "");
        if (!*label) { free(label); continue; }
        char *key = t_lower_utf8(label);
        if (!map_has(&seen, key)) { map_set_bool(&seen, key, true); VEC_APPEND(out, label); }
        else free(label);
        free(key);
    }
    if (out.count == 0) {
        if (count_out) *count_out = 0;
        return NULL;
    }
    // Return array-compatible pointer? Function declared returning char*, but callers will use items helper.
    // For convenience we return the first string and expose count; actual genre code uses vectors directly.
    if (count_out) *count_out = out.count;
    return out.items[0];
}

static void clean_genre_vec(const StrVec *in, StrVec *out)
{
    StringMap seen = {0};
    for (size_t i = 0; i < in->count; ++i) {
        char *label = clean_space(in->items[i] ? in->items[i] : "");
        if (!*label) { free(label); continue; }
        char *key = t_lower_utf8(label);
        if (!map_has(&seen, key)) { map_set_bool(&seen, key, true); VEC_APPEND(*out, label); }
        else free(label);
        free(key);
    }
}

static void clean_genre_single(const char *raw, StrVec *out)
{
    StrVec in = {0};
    VEC_APPEND(in, (char *)raw);
    clean_genre_vec(&in, out);
    free(in.items);
}

static void genre_artist_ids(const StrVec *names, const char *fallback, StrVec *out)
{
    StringMap seen = {0};
    for (size_t i = 0; i < names->count; ++i) {
        char *tr = clean_space(names->items[i]);
        if (*tr) {
            char *id = t_artist_cache_id(tr);
            if (!map_has(&seen, id)) { map_set_bool(&seen, id, true); VEC_APPEND(*out, id); }
            else free(id);
        }
        free(tr);
    }
    if (out->count == 0 && fallback) {
        char *tr = clean_space(fallback);
        if (*tr) VEC_APPEND(*out, t_artist_cache_id(tr));
        free(tr);
    }
}

static int cmp_genre_track(const void *a, const void *b)
{
    const GenreTrack *x = a, *y = b;
    if (x->Plays != y->Plays) return y->Plays - x->Plays;
    char *lx = t_lower_utf8(x->Name), *ly = t_lower_utf8(y->Name);
    int c = strcmp(lx, ly);
    free(lx); free(ly);
    if (c != 0) return c;
    return strcmp(x->Artist, y->Artist);
}

static GenreTrackVec collect_genre_tracks(const PlayVec *plays)
{
    GenreTrackVec out = {0};
    StringMap idx = {0};
    for (size_t i = 0; i < plays->count; ++i) {
        const Play *p = &plays->items[i];
        GenreTrack *tr = map_get(&idx, p->TrackKey);
        if (!tr) {
            const char *artist = p->ArtistCredit;
            if (p->ArtistNames.count > 0 && p->ArtistNames.items[0] && *trim_dup(p->ArtistNames.items[0])) artist = p->ArtistNames.items[0];
            char *artist_clean = clean_space(artist);
            char *release = clean_space(p->Release ? p->Release : "");
            char *album = clean_space(p->Album ? p->Album : "");
            if (!*album) { free(album); album = xstrdup(release); }
            tr = xcalloc(1, sizeof(GenreTrack));
            tr->TrackID = t_track_cache_id(p->TrackKey);
            tr->AlbumID = t_album_cache_id(p->AlbumKey);
            genre_artist_ids(&p->ArtistNames, artist_clean, &tr->ArtistIDs);
            tr->Key = xstrdup(t_safe(p->TrackKey));
            tr->AlbumKey = xstrdup(t_safe(p->AlbumKey));
            tr->Name = xstrdup(t_safe(p->Track));
            tr->Artist = xstrdup(artist_clean);
            tr->ArtistID = tr->ArtistIDs.count ? xstrdup(tr->ArtistIDs.items[0]) : xstrdup("");
            tr->Album = album;
            tr->Release = release;
            free(artist_clean);
            map_set(&idx, p->TrackKey, tr);
            if (out.count == out.cap) { out.cap = out.cap ? out.cap * 2 : 128; out.items = realloc(out.items, out.cap * sizeof(GenreTrack)); }
            out.items[out.count++] = *tr;
        }
        tr->Plays++;
    }
    for (size_t i = 0; i < out.count; ++i) {
        GenreTrack *tr = map_get(&idx, out.items[i].Key);
        if (tr) out.items[i].Plays = tr->Plays;
    }
    qsort(out.items, out.count, sizeof(GenreTrack), cmp_genre_track);
    return out;
}

static GenreRecord *genre_record_make(const char *name, const StrVec *genres, const char *source, const char *source_id, bool missing)
{
    GenreRecord *r = xcalloc(1, sizeof(GenreRecord));
    r->Name = xstrdup(t_safe(name));
    r->Source = xstrdup(t_safe(source));
    r->SourceID = xstrdup(t_safe(source_id));
    r->Missing = missing;
    r->CheckedAt = t_now_time();
    if (genres) for (size_t i = 0; i < genres->count; ++i) VEC_APPEND(r->Genres, xstrdup(genres->items[i]));
    return r;
}

/* Jellyfin genres */
typedef struct JfGenreItem {
    char *ID, *Name, *Album, *AlbumArtist;
    StrVec Artists, Genres;
} JfGenreItem;
typedef struct JfGenreItemVec { JfGenreItem *items; size_t count, cap; } JfGenreItemVec;

static const char *jf_artist(const JfGenreItem *it)
{
    if (it->AlbumArtist && *it->AlbumArtist) return it->AlbumArtist;
    if (it->Artists.count > 0) return it->Artists.items[0];
    return "";
}

static bool jf_get_json(MusicStatsHttp *hc, const char *url, const StringMap *headers, JVal **out, char **err)
{
    Buffer body = {0};
    char *e = NULL;
    bool ok = musicStats_http_get(hc, url, "application/json", headers, "musicStats/0.5.0", false, &body, NULL, NULL, &e);
    if (!ok) {
        if (err) *err = e ? e : xstrdup("request failed");
        else free(e);
        free(body.data);
        return false;
    }
    free(e);
    char *jerr = NULL;
    JVal *root = json_parse(body.data ? body.data : "", body.len, &jerr);
    free(body.data);
    if (!root) {
        if (err) *err = xfmt("decode %s: %s", url, jerr ? jerr : "parse error");
        free(jerr);
        return false;
    }
    free(jerr);
    *out = root;
    return true;
}

static void jf_collect_items(const JVal *root, JfGenreItemVec *out)
{
    const JVal *items = j_get(root, "Items");
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        StrVec rawg = {0};
        const JVal *ga = j_get(it, "Genres");
        for (size_t j = 0; j < j_len(ga); ++j) { const char *s = j_string_value(j_at(ga, j)); if (s) VEC_APPEND(rawg, xstrdup(s)); }
        StrVec genres = {0};
        clean_genre_vec(&rawg, &genres);
        for (size_t j = 0; j < rawg.count; ++j) free(rawg.items[j]);
        free(rawg.items);
        if (genres.count == 0) continue;
        JfGenreItem item = {0};
        item.ID = xstrdup(j_str(it, "Id"));
        item.Name = xstrdup(j_str(it, "Name"));
        item.Album = xstrdup(j_str(it, "Album"));
        item.AlbumArtist = xstrdup(j_str(it, "AlbumArtist"));
        const JVal *aa = j_get(it, "Artists");
        for (size_t j = 0; j < j_len(aa); ++j) { const char *s = j_string_value(j_at(aa, j)); if (s) VEC_APPEND(item.Artists, xstrdup(s)); }
        item.Genres = genres;
        VEC_APPEND(*out, item);
    }
}

static void jf_free_item_fields(JfGenreItem *it)
{
    free(it->ID); free(it->Name); free(it->Album); free(it->AlbumArtist);
    for (size_t j = 0; j < it->Artists.count; ++j) free(it->Artists.items[j]);
    free(it->Artists.items);
    for (size_t j = 0; j < it->Genres.count; ++j) free(it->Genres.items[j]);
    free(it->Genres.items);
    memset(it, 0, sizeof(*it));
}

static void jf_free_items(JfGenreItemVec *items)
{
    for (size_t i = 0; i < items->count; ++i) jf_free_item_fields(&items->items[i]);
    free(items->items);
    items->items = NULL; items->count = 0; items->cap = 0;
}

typedef struct JfGenreLibrary {
    StringMap audioByTitle;
    StringMap albumByTitle;
    StringMap artistByName;
} JfGenreLibrary;

static JfGenreItem *jf_add_item(StringMap *index, JfGenreItem item)
{
    if (item.Genres.count == 0) { jf_free_item_fields(&item); return NULL; }
    char *key = t_normalize_art_name(item.Name);
    if (!*key) { free(key); jf_free_item_fields(&item); return NULL; }
    JfGenreItemVec *vec = map_get(index, key);
    if (!vec) { vec = xcalloc(1, sizeof(JfGenreItemVec)); map_set(index, key, vec); }
    free(key);
    if (vec->count == vec->cap) {
        vec->cap = vec->cap ? vec->cap * 2 : 8;
        vec->items = realloc(vec->items, vec->cap * sizeof(JfGenreItem));
    }
    vec->items[vec->count++] = item;
    return &vec->items[vec->count - 1];
}

static JVal *jf_get_page(MusicStatsHttp *hc, const char *base, const StringMap *headers,
                         const char *item_type, int start, int *raw_n, int *total_n, char **err)
{
    char *et = url_query_escape(item_type);
    char *u = xfmt("%s/Items?Fields=Genres%%2CAlbum%%2CArtists%%2CAlbumArtist&IncludeItemTypes=%s&Limit=1000&Recursive=true&StartIndex=%d",
                   base, et, start);
    free(et);
    JVal *root = NULL;
    bool ok = jf_get_json(hc, u, headers, &root, err);
    free(u);
    if (!ok) return NULL;
    *raw_n = (int)j_len(j_get(root, "Items"));
    *total_n = (int)j_int(root, "TotalRecordCount", 0);
    return root;
}

static bool fetch_jf_items(MusicStatsHttp *hc, const char *base, const StringMap *headers,
                           const char *item_type, JfGenreItemVec *out, char **err)
{
    int raw_first = 0, total = 0;
    JVal *root = jf_get_page(hc, base, headers, item_type, 0, &raw_first, &total, err);
    if (!root) return false;
    jf_collect_items(root, out);
    musicStats_json_free(root);
    if (raw_first <= 0 || total <= raw_first) return true;
    int step = raw_first;
    for (int start = step; start < total; start += step) {
        int rn = 0, tn = 0;
        JVal *r2 = jf_get_page(hc, base, headers, item_type, start, &rn, &tn, err);
        if (!r2) return false;
        jf_collect_items(r2, out);
        musicStats_json_free(r2);
    }
    StringMap seen = {0};
    size_t w = 0;
    for (size_t i = 0; i < out->count; ++i) {
        JfGenreItem *it = &out->items[i];
        if (it->ID && *it->ID) {
            if (map_has(&seen, it->ID)) { jf_free_item_fields(it); continue; }
            map_set_bool(&seen, it->ID, true);
        }
        out->items[w++] = *it;
    }
    out->count = w;
    for (size_t i = 0; i < seen.cap; ++i) free(seen.entries[i].key);
    free(seen.entries);
    return true;
}

static void free_header_map_local(StringMap *m)
{
    for (size_t i = 0; i < m->cap; ++i) {
        if (m->entries[i].key) free(m->entries[i].key);
        free(m->entries[i].val);
    }
    free(m->entries);
    memset(m, 0, sizeof(*m));
}

static void jf_free_library(JfGenreLibrary *lib)
{
    if (!lib) return;
    StringMap *maps[3] = { &lib->audioByTitle, &lib->albumByTitle, &lib->artistByName };
    for (size_t m = 0; m < 3; ++m) {
        for (size_t i = 0; i < maps[m]->cap; ++i) {
            if (!maps[m]->entries[i].key) continue;
            free(maps[m]->entries[i].key);
            JfGenreItemVec *vec = maps[m]->entries[i].val;
            if (vec) { jf_free_items(vec); free(vec); }
        }
        free(maps[m]->entries);
    }
    free(lib);
}

static JfGenreLibrary *fetch_jf_library(MusicStatsHttp *hc, GenreConfig *cfg, char **err)
{
    char *base = t_jellyfin_base_url(cfg->JellyfinURL ? cfg->JellyfinURL : "");
    if (!*base) { free(base); return NULL; }
    StringMap headers = {0};
    map_set_cstr(&headers, "X-Emby-Token", cfg->JellyfinKey ? cfg->JellyfinKey : "");
    JfGenreItemVec audio = {0}, albums = {0}, artists = {0};
    if (!fetch_jf_items(hc, base, &headers, "Audio", &audio, err)) {
        jf_free_items(&audio);
        free_header_map_local(&headers);
        free(base);
        return NULL;
    }
    char *ignored = NULL;
    fetch_jf_items(hc, base, &headers, "MusicAlbum", &albums, &ignored);
    free(ignored); ignored = NULL;
    fetch_jf_items(hc, base, &headers, "MusicArtist", &artists, &ignored);
    free(ignored);
    JfGenreLibrary *lib = xcalloc(1, sizeof(JfGenreLibrary));
    for (size_t i = 0; i < audio.count; ++i) jf_add_item(&lib->audioByTitle, audio.items[i]);
    for (size_t i = 0; i < albums.count; ++i) jf_add_item(&lib->albumByTitle, albums.items[i]);
    for (size_t i = 0; i < artists.count; ++i) jf_add_item(&lib->artistByName, artists.items[i]);
    free(audio.items); free(albums.items); free(artists.items);
    free_header_map_local(&headers);
    free(base);
    return lib;
}

static void jf_match_library(const JfGenreLibrary *lib, const GenreTrack *tr,
                             GenreRecord **track_out, GenreRecord **parent_out, const char **parent_kind)
{
    *track_out = NULL; *parent_out = NULL; *parent_kind = "";
    char *nt = t_normalize_art_name(tr->Name);
    JfGenreItemVec *vec = map_get(&lib->audioByTitle, nt);
    free(nt);
    double best = 0; JfGenreItem *best_item = NULL;
    if (vec) {
        for (size_t i = 0; i < vec->count; ++i) {
            JfGenreItem *it = &vec->items[i];
            if (it->Genres.count == 0) continue;
            double score = 0.72 * t_art_name_score(tr->Name, it->Name) +
                0.23 * t_art_name_score(tr->Artist, jf_artist(it)) +
                0.05 * t_art_name_score(tr->Release, it->Album);
            if (score < 0.62 || score <= best) continue;
            best = score; best_item = it;
        }
    }
    if (best_item) {
        *track_out = genre_record_make(tr->Name, &best_item->Genres, "Jellyfin", best_item->ID, false);
        return;
    }
    if (tr->Release && *tr->Release) {
        char *nr = t_normalize_art_name(tr->Release);
        vec = map_get(&lib->albumByTitle, nr);
        free(nr);
        best = 0; best_item = NULL;
        if (vec) {
            for (size_t i = 0; i < vec->count; ++i) {
                JfGenreItem *it = &vec->items[i];
                double score = 0.75 * t_art_name_score(tr->Release, it->Name) +
                    0.25 * t_art_name_score(tr->Artist, jf_artist(it));
                if (score < 0.6 || score <= best) continue;
                best = score; best_item = it;
            }
        }
        if (best_item) {
            *parent_out = genre_record_make(tr->Release, &best_item->Genres, "Jellyfin", best_item->ID, false);
            *track_out = genre_record_make(tr->Name, &best_item->Genres, "Jellyfin", best_item->ID, false);
            *parent_kind = "album";
            return;
        }
    }
    char *na = t_normalize_art_name(tr->Artist);
    vec = map_get(&lib->artistByName, na);
    free(na);
    best = 0; best_item = NULL;
    if (vec) {
        for (size_t i = 0; i < vec->count; ++i) {
            JfGenreItem *it = &vec->items[i];
            double score = t_art_name_score(tr->Artist, it->Name);
            if (score < 0.82 || score <= best) continue;
            best = score; best_item = it;
        }
    }
    if (best_item) {
        *parent_out = genre_record_make(tr->Artist, &best_item->Genres, "Jellyfin", best_item->ID, false);
        *track_out = genre_record_make(tr->Name, &best_item->Genres, "Jellyfin", best_item->ID, false);
        *parent_kind = "artist";
    }
}

static bool jf_search_items(MusicStatsHttp *hc, const char *base, const StringMap *headers,
                            const char *item_type, const char *term, JfGenreItemVec *out, char **err)
{
    if (!term || !*term) return true;
    char *et = url_query_escape(item_type);
    char *q = url_query_escape(term);
    char *u = xfmt("%s/Items?Fields=Genres%%2CAlbum%%2CArtists%%2CAlbumArtist&IncludeItemTypes=%s&Limit=50&Recursive=true&SearchTerm=%s", base, et, q);
    free(et); free(q);
    JVal *root = NULL;
    bool ok = jf_get_json(hc, u, headers, &root, err);
    free(u);
    if (!ok) return false;
    jf_collect_items(root, out);
    musicStats_json_free(root);
    return true;
}

static JfGenreItem *jf_pick_audio(JfGenreItemVec *items, const GenreTrack *tr)
{
    double best = 0;
    JfGenreItem *best_item = NULL;
    for (size_t i = 0; i < items->count; ++i) {
        JfGenreItem *it = &items->items[i];
        if (it->Genres.count == 0) continue;
        double score = 0.72 * t_art_name_score(tr->Name, it->Name) +
            0.23 * t_art_name_score(tr->Artist, jf_artist(it)) +
            0.05 * t_art_name_score(tr->Release, it->Album);
        if (score < 0.62 || score <= best) continue;
        best = score; best_item = it;
    }
    return best_item;
}

static JfGenreItem *jf_pick_album(JfGenreItemVec *items, const GenreTrack *tr)
{
    double best = 0;
    JfGenreItem *best_item = NULL;
    for (size_t i = 0; i < items->count; ++i) {
        JfGenreItem *it = &items->items[i];
        if (it->Genres.count == 0) continue;
        double score = 0.75 * t_art_name_score(tr->Release, it->Name) +
            0.25 * t_art_name_score(tr->Artist, jf_artist(it));
        if (score < 0.6 || score <= best) continue;
        best = score; best_item = it;
    }
    return best_item;
}

static JfGenreItem *jf_pick_artist(JfGenreItemVec *items, const GenreTrack *tr)
{
    double best = 0;
    JfGenreItem *best_item = NULL;
    for (size_t i = 0; i < items->count; ++i) {
        JfGenreItem *it = &items->items[i];
        if (it->Genres.count == 0) continue;
        double score = t_art_name_score(tr->Artist, it->Name);
        if (score < 0.82 || score <= best) continue;
        best = score; best_item = it;
    }
    return best_item;
}

typedef struct JfSearchTask {
    const GenreTrack *tr;
    int kind; /* 0 = audio, 1 = album, 2 = artist */
    bool matched;
    StrVec genres;
    char *source_id;
} JfSearchTask;

typedef struct JfSearchWork {
    MusicStatsHttp *hc;
    const char *base;
    const StringMap *headers;
    JfSearchTask *tasks;
    Progress *Prog;
    pthread_mutex_t mu;
    bool unavailable;
    char *err;
} JfSearchWork;

static void jf_search_task_worker(void *ctx, size_t index)
{
    JfSearchWork *w = ctx;
    JfSearchTask *t = &w->tasks[index];
    pthread_mutex_lock(&w->mu);
    bool blocked = w->unavailable;
    pthread_mutex_unlock(&w->mu);
    if (blocked) { progress_advance(w->Prog, NULL); return; }
    const GenreTrack *tr = t->tr;
    const char *term = t->kind == 0 ? tr->Name : t->kind == 1 ? tr->Release : tr->Artist;
    if (!term || !*term) { progress_advance(w->Prog, NULL); return; }
    const char *type = t->kind == 0 ? "Audio" : t->kind == 1 ? "MusicAlbum" : "MusicArtist";
    JfGenreItemVec items = {0};
    char *e = NULL;
    if (!jf_search_items(w->hc, w->base, w->headers, type, term, &items, &e)) {
        pthread_mutex_lock(&w->mu);
        if (!w->unavailable) {
            w->unavailable = true;
            w->err = e;
            e = NULL;
        }
        pthread_mutex_unlock(&w->mu);
        free(e);
        jf_free_items(&items);
        progress_advance(w->Prog, NULL);
        return;
    }
    JfGenreItem *best = t->kind == 0 ? jf_pick_audio(&items, tr) :
                        t->kind == 1 ? jf_pick_album(&items, tr) :
                                       jf_pick_artist(&items, tr);
    if (best) {
        t->matched = true;
        t->source_id = xstrdup(best->ID);
        for (size_t i = 0; i < best->Genres.count; ++i) VEC_APPEND(t->genres, xstrdup(best->Genres.items[i]));
    }
    jf_free_items(&items);
    progress_advance(w->Prog, term);
}

static void jf_result_clear(JfSearchTask *t)
{
    t->matched = false;
    for (size_t i = 0; i < t->genres.count; ++i) free(t->genres.items[i]);
    free(t->genres.items);
    t->genres.items = NULL; t->genres.count = 0; t->genres.cap = 0;
    free(t->source_id);
    t->source_id = NULL;
}

static void shallow_map_free(StringMap *m)
{
    for (size_t i = 0; i < m->cap; ++i) free(m->entries[i].key);
    free(m->entries);
    memset(m, 0, sizeof(*m));
}

static const char *jf_artist_group_key(const GenreTrack *tr)
{
    return (tr->ArtistID && *tr->ArtistID) ? tr->ArtistID : tr->Artist;
}

static void append_genre_track(GenreTrackVec *v, const GenreTrack *tr)
{
    if (v->count == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 32;
        v->items = realloc(v->items, v->cap * sizeof(GenreTrack));
    }
    v->items[v->count++] = *tr;
}

static void resolve_jellyfin_genres(MusicStatsHttp *hc, GenreConfig *cfg, const GenreTrackVec *needs,
                                    GenreCache *entries, GenreTrackVec *unresolved, int *jellyfin_count)
{
    char *base = t_jellyfin_base_url(cfg->JellyfinURL ? cfg->JellyfinURL : "");
    if (!*base) {
        free(base);
        for (size_t i = 0; i < needs->count; ++i) append_genre_track(unresolved, &needs->items[i]);
        return;
    }
    if (needs->count >= MUSICSTATS_JELLYFIN_LIBRARY_THRESHOLD) {
        char *jerr = NULL;
        JfGenreLibrary *lib = fetch_jf_library(hc, cfg, &jerr);
        if (lib) {
            Progress *libprog = progress_start("genres \xc2\xb7 Jellyfin library", needs->count, cfg->Quiet);
            for (size_t i = 0; i < needs->count; ++i) {
                const GenreTrack *tr = &needs->items[i];
                GenreRecord *track_rec = NULL, *parent = NULL; const char *parent_kind = "";
                jf_match_library(lib, tr, &track_rec, &parent, &parent_kind);
                progress_advance(libprog, tr->Name);
                if (track_rec && track_rec->Genres.count > 0) {
                    map_set(&entries->Tracks, tr->TrackID, track_rec);
                    if (strcmp(parent_kind, "album") == 0 && tr->AlbumID && *tr->AlbumID) map_set(&entries->Albums, tr->AlbumID, parent);
                    else if (strcmp(parent_kind, "artist") == 0 && tr->ArtistID && *tr->ArtistID) map_set(&entries->Artists, tr->ArtistID, parent);
                    (*jellyfin_count)++;
                    continue;
                }
                append_genre_track(unresolved, tr);
            }
            progress_finish(libprog, NULL);
            jf_free_library(lib);
        } else {
            if (!cfg->Quiet) fprintf(stderr, "genres: Jellyfin library: %s\n", jerr ? jerr : "error");
            for (size_t i = 0; i < needs->count; ++i) append_genre_track(unresolved, &needs->items[i]);
        }
        free(jerr);
        free(base);
        return;
    }
    StringMap headers = {0};
    map_set_cstr(&headers, "X-Emby-Token", cfg->JellyfinKey ? cfg->JellyfinKey : "");
    int workers = cfg->Workers > 0 ? cfg->Workers : MUSICSTATS_DEFAULT_WORKERS;
    JfSearchWork work = { .hc = hc, .base = base, .headers = &headers, .mu = PTHREAD_MUTEX_INITIALIZER };

    GenreTrackVec after_tracks = {0};
    JfSearchTask *tasks = xcalloc(needs->count ? needs->count : 1, sizeof(*tasks));
    for (size_t i = 0; i < needs->count; ++i) {
        tasks[i].tr = &needs->items[i];
        tasks[i].kind = 0;
    }
    work.tasks = tasks;
    Progress *jprog = progress_start("genres \xc2\xb7 Jellyfin tracks", needs->count, cfg->Quiet);
    work.Prog = jprog;
    musicStats_parallel_for(needs->count, workers, jf_search_task_worker, &work);
    progress_finish(jprog, NULL);
    for (size_t i = 0; i < needs->count; ++i) {
        const GenreTrack *tr = &needs->items[i];
        JfSearchTask *t = &tasks[i];
        if (t->matched) {
            GenreRecord *rec = genre_record_make(tr->Name, &t->genres, "Jellyfin", t->source_id, false);
            map_set(&entries->Tracks, tr->TrackID, rec);
            (*jellyfin_count)++;
        } else {
            append_genre_track(&after_tracks, tr);
        }
        jf_result_clear(t);
    }
    free(tasks);

    GenreTrackVec after_album = {0};
    if (!work.unavailable && after_tracks.count > 0) {
        GenreTrackVec album_reps = {0};
        StringMap seen = {0};
        for (size_t i = 0; i < after_tracks.count; ++i) {
            const GenreTrack *tr = &after_tracks.items[i];
            if (!tr->Release || !*tr->Release) continue;
            const char *key = (tr->AlbumID && *tr->AlbumID) ? tr->AlbumID : tr->Release;
            if (map_has(&seen, key)) continue;
            map_set_bool(&seen, key, true);
            append_genre_track(&album_reps, tr);
        }
        JfSearchTask *album_tasks = xcalloc(album_reps.count ? album_reps.count : 1, sizeof(*album_tasks));
        for (size_t i = 0; i < album_reps.count; ++i) {
            album_tasks[i].tr = &album_reps.items[i];
            album_tasks[i].kind = 1;
        }
        work.tasks = album_tasks;
        Progress *jprog = progress_start("genres \xc2\xb7 Jellyfin albums", album_reps.count, cfg->Quiet);
        work.Prog = jprog;
        musicStats_parallel_for(album_reps.count, workers, jf_search_task_worker, &work);
        progress_finish(jprog, NULL);
        StringMap album_match = {0};
        for (size_t i = 0; i < album_reps.count; ++i) {
            JfSearchTask *t = &album_tasks[i];
            if (!t->matched) continue;
            const GenreTrack *tr = t->tr;
            const char *key = (tr->AlbumID && *tr->AlbumID) ? tr->AlbumID : tr->Release;
            GenreRecord *parent = genre_record_make(tr->Release, &t->genres, "Jellyfin", t->source_id, false);
            map_set(&entries->Albums, key, parent);
            map_set(&album_match, key, t);
        }
        for (size_t i = 0; i < after_tracks.count; ++i) {
            const GenreTrack *tr = &after_tracks.items[i];
            const char *key = (tr->AlbumID && *tr->AlbumID) ? tr->AlbumID : (tr->Release ? tr->Release : "");
            JfSearchTask *t = map_get(&album_match, key);
            if (t) {
                GenreRecord *rec = genre_record_make(tr->Name, &t->genres, "Jellyfin", t->source_id, false);
                map_set(&entries->Tracks, tr->TrackID, rec);
                (*jellyfin_count)++;
            } else {
                append_genre_track(&after_album, tr);
            }
        }
        shallow_map_free(&album_match);
        for (size_t i = 0; i < album_reps.count; ++i) jf_result_clear(&album_tasks[i]);
        free(album_tasks);
        free(album_reps.items);
        shallow_map_free(&seen);
    } else {
        for (size_t i = 0; i < after_tracks.count; ++i) append_genre_track(&after_album, &after_tracks.items[i]);
    }
    free(after_tracks.items);

    if (!work.unavailable && after_album.count > 0) {
        GenreTrackVec artist_reps = {0};
        StringMap seen = {0};
        for (size_t i = 0; i < after_album.count; ++i) {
            const GenreTrack *tr = &after_album.items[i];
            if (!tr->Artist || !*tr->Artist) continue;
            const char *key = jf_artist_group_key(tr);
            if (map_has(&seen, key)) continue;
            map_set_bool(&seen, key, true);
            append_genre_track(&artist_reps, tr);
        }
        JfSearchTask *artist_tasks = xcalloc(artist_reps.count ? artist_reps.count : 1, sizeof(*artist_tasks));
        for (size_t i = 0; i < artist_reps.count; ++i) {
            artist_tasks[i].tr = &artist_reps.items[i];
            artist_tasks[i].kind = 2;
        }
        work.tasks = artist_tasks;
        Progress *jprog = progress_start("genres \xc2\xb7 Jellyfin artists", artist_reps.count, cfg->Quiet);
        work.Prog = jprog;
        musicStats_parallel_for(artist_reps.count, workers, jf_search_task_worker, &work);
        progress_finish(jprog, NULL);
        StringMap artist_match = {0};
        for (size_t i = 0; i < artist_reps.count; ++i) {
            JfSearchTask *t = &artist_tasks[i];
            if (!t->matched) continue;
            const GenreTrack *tr = t->tr;
            const char *key = jf_artist_group_key(tr);
            GenreRecord *parent = genre_record_make(tr->Artist, &t->genres, "Jellyfin", t->source_id, false);
            map_set(&entries->Artists, key, parent);
            map_set(&artist_match, key, t);
        }
        for (size_t i = 0; i < after_album.count; ++i) {
            const GenreTrack *tr = &after_album.items[i];
            const char *key = (tr->Artist && *tr->Artist) ? jf_artist_group_key(tr) : "";
            JfSearchTask *t = map_get(&artist_match, key);
            if (t) {
                GenreRecord *rec = genre_record_make(tr->Name, &t->genres, "Jellyfin", t->source_id, false);
                map_set(&entries->Tracks, tr->TrackID, rec);
                (*jellyfin_count)++;
            } else {
                append_genre_track(unresolved, tr);
            }
        }
        shallow_map_free(&artist_match);
        for (size_t i = 0; i < artist_reps.count; ++i) jf_result_clear(&artist_tasks[i]);
        free(artist_tasks);
        free(artist_reps.items);
        shallow_map_free(&seen);
    } else {
        for (size_t i = 0; i < after_album.count; ++i) append_genre_track(unresolved, &after_album.items[i]);
    }
    free(after_album.items);
    if (!cfg->Quiet && work.err) fprintf(stderr, "genres: Jellyfin: %s\n", work.err);
    free(work.err);
    pthread_mutex_destroy(&work.mu);
    free(base);
    for (size_t i = 0; i < headers.cap; ++i) {
        free(headers.entries[i].key);
        free(headers.entries[i].val);
    }
    free(headers.entries);
}

/* Genre fallback providers */
typedef struct GenreGate { pthread_mutex_t mu; StringMap until; } GenreGate;
static GenreGate genre_gate = { .mu = PTHREAD_MUTEX_INITIALIZER };

static double gate_remaining(const char *provider)
{
    pthread_mutex_lock(&genre_gate.mu);
    Time *until = map_get(&genre_gate.until, provider);
    double rem = 0;
    if (until) {
        rem = t_since_seconds(*until);
        // t_since_seconds past is positive; want until - now = -t_since_seconds
        rem = -rem;
        if (rem < 0) rem = 0;
    }
    pthread_mutex_unlock(&genre_gate.mu);
    return rem;
}
static void gate_cooldown(const char *provider, double delay)
{
    if (delay <= 0) return;
    if (delay > 30.0) delay = 30.0;
    Time now = t_now_time();
    Time until = t_add_seconds(now, delay);
    pthread_mutex_lock(&genre_gate.mu);
    Time *cur = map_get(&genre_gate.until, provider);
    if (!cur || time_less(*cur, until)) { Time *cp = xcalloc(1, sizeof(Time)); *cp = until; map_set(&genre_gate.until, provider, cp); }
    pthread_mutex_unlock(&genre_gate.mu);
}

static LinkRateGate *genre_provider_gate(const char *provider)
{
    if (provider && strcmp(provider, "iTunes") == 0) return &g_itunes_gate;
    return &g_audiodb_gate;
}

typedef struct GenreFetchResult { bool ok; bool transient; JVal *root; char *err; } GenreFetchResult;

static _Thread_local double t_genre_deadline = 0;

static bool genre_deadline_passed(void)
{
    return t_genre_deadline > 0 && link_mono_now() >= t_genre_deadline;
}

static GenreFetchResult genre_fetch_json(GenreConfig *cfg, const char *provider, const char *url)
{
    (void)cfg;
    GenreFetchResult out = {0};
    if (genre_deadline_passed()) {
        out.transient = true;
        out.err = xstrdup("genre lookup budget exhausted");
        return out;
    }
    double wait = gate_remaining(provider);
    if (wait > 0) { out.transient = true; out.err = xfmt("%s: genre provider cooling down (%.0fs remaining)", provider, wait); return out; }
    link_gate_wait(genre_provider_gate(provider));
    wait = gate_remaining(provider);
    if (wait > 0) { out.transient = true; out.err = xfmt("%s: genre provider cooling down (%.0fs remaining)", provider, wait); return out; }
    if (genre_deadline_passed()) {
        out.transient = true;
        out.err = xstrdup("genre lookup budget exhausted");
        return out;
    }
    MusicStatsHttp ghc = { .timeout_secs = 30.0 };
    if (t_genre_deadline > 0) {
        double rem = t_genre_deadline - link_mono_now();
        if (rem < 0.25) rem = 0.25;
        ghc.timeout_secs = rem;
    }
    Buffer body = {0};
    int status = 0;
    StringMap rh = {0};
    char *e = NULL;
    bool ok = musicStats_http_get(&ghc, url, "application/json", NULL, "musicStats/0.5.0", false, &body, &status, &rh, &e);
    if (!ok) {
        out.err = e ? e : xstrdup("request failed");
        bool provider_failure = status == 0 || status == 401 || status == 403 || status == 408 ||
                                status == 425 || status == 429 || status >= 500;
        out.transient = provider_failure;
        if (provider_failure) {
            double delay = 30.0;
            if (status == 429) {
                const char *ra = map_get_cstr(&rh, "retry-after");
                if (ra && *ra) { long v = atol(ra); if (v > 0) delay = (double)v; }
            }
            gate_cooldown(provider, delay);
        }
        free(body.data);
        return out;
    }
    free(e);
    char *jerr = NULL;
    JVal *root = json_parse(body.data ? body.data : "", body.len, &jerr);
    free(body.data);
    if (!root) {
        out.err = xfmt("decode %s: %s", url, jerr ? jerr : "parse error");
        out.transient = true;
        gate_cooldown(provider, 30.0);
        free(jerr);
        return out;
    }
    out.ok = true;
    out.root = root;
    return out;
}

typedef struct FallbackResult { StrVec genres; char *source; char *source_id; bool ok; bool transient; bool skipped; char *err; } FallbackResult;

static FallbackResult lookup_audiodb_artist(GenreConfig *cfg, const char *artist)
{
    FallbackResult out = {0};
    const char *k = cfg->AudioDBKey && *trim_dup(cfg->AudioDBKey) ? cfg->AudioDBKey : "123";
    char *ek = url_path_escape(k);
    char *qa = url_query_escape(artist);
    char *u = xfmt("https://www.theaudiodb.com/api/v1/json/%s/search.php?s=%s", ek, qa);
    free(ek); free(qa);
    GenreFetchResult fr = genre_fetch_json(cfg, "TheAudioDB", u);
    free(u);
    if (!fr.ok) { out.err = fr.err; out.transient = fr.transient; return out; }
    out.ok = true;
    const JVal *items = j_get(fr.root, "artists");
    double best = 0; const JVal *best_it = NULL;
    StrVec best_g = {0};
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        double score = t_art_name_score(artist, j_str(it, "strArtist"));
        if (score < 0.8 || score <= best) continue;
        StrVec g = {0};
        clean_genre_single(j_str(it, "strGenre"), &g);
        if (g.count == 0) clean_genre_single(j_str(it, "strStyle"), &g);
        if (g.count == 0) continue;
        best = score; best_it = it;
        for (size_t j = 0; j < best_g.count; ++j) free(best_g.items[j]);
        best_g = g;
    }
    if (best_it) {
        out.genres = best_g;
        out.source = xstrdup("TheAudioDB");
        out.source_id = xstrdup(j_str(best_it, "idArtist"));
    } else { free(best_g.items); }
    musicStats_json_free(fr.root);
    return out;
}

static FallbackResult lookup_audiodb_album(GenreConfig *cfg, const char *artist, const char *album)
{
    FallbackResult out = {0};
    const char *k = cfg->AudioDBKey && *trim_dup(cfg->AudioDBKey) ? cfg->AudioDBKey : "123";
    char *ek = url_path_escape(k);
    char *qa = url_query_escape(album);
    char *qs = url_query_escape(artist);
    char *u = xfmt("https://www.theaudiodb.com/api/v1/json/%s/searchalbum.php?a=%s&s=%s", ek, qa, qs);
    free(ek); free(qa); free(qs);
    GenreFetchResult fr = genre_fetch_json(cfg, "TheAudioDB", u);
    free(u);
    if (!fr.ok) { out.err = fr.err; out.transient = fr.transient; return out; }
    out.ok = true;
    const JVal *items = j_get(fr.root, "album");
    double best = 0; const JVal *best_it = NULL;
    StrVec best_g = {0};
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        double score = 0.75 * t_art_name_score(album, j_str(it, "strAlbum")) + 0.25 * t_art_name_score(artist, j_str(it, "strArtist"));
        if (score < 0.6 || score <= best) continue;
        StrVec g = {0};
        clean_genre_single(j_str(it, "strGenre"), &g);
        if (g.count == 0) continue;
        best = score; best_it = it;
        for (size_t j = 0; j < best_g.count; ++j) free(best_g.items[j]);
        best_g = g;
    }
    if (best_it) {
        out.genres = best_g; out.source = xstrdup("TheAudioDB"); out.source_id = xstrdup(j_str(best_it, "idAlbum"));
    } else { free(best_g.items); }
    musicStats_json_free(fr.root);
    return out;
}

static FallbackResult lookup_itunes_artist(GenreConfig *cfg, const char *artist)
{
    FallbackResult out = {0};
    char *q = url_query_escape(artist);
    char *u = xfmt("https://itunes.apple.com/search?entity=musicArtist&limit=5&term=%s", q);
    free(q);
    GenreFetchResult fr = genre_fetch_json(cfg, "iTunes", u);
    free(u);
    if (!fr.ok) { out.err = fr.err; out.transient = fr.transient; return out; }
    out.ok = true;
    const JVal *items = j_get(fr.root, "results");
    double best = 0; const JVal *best_it = NULL;
    StrVec best_g = {0};
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        double score = t_art_name_score(artist, j_str(it, "artistName"));
        StrVec g = {0};
        clean_genre_single(j_str(it, "primaryGenreName"), &g);
        if (score < 0.8 || score <= best || g.count == 0) { for (size_t j = 0; j < g.count; ++j) free(g.items[j]); free(g.items); continue; }
        best = score; best_it = it;
        for (size_t j = 0; j < best_g.count; ++j) free(best_g.items[j]);
        best_g = g;
    }
    if (best_it) {
        out.genres = best_g; out.source = xstrdup("iTunes");
        out.source_id = xfmt("%lld", j_int(best_it, "artistId", 0));
    } else { free(best_g.items); }
    musicStats_json_free(fr.root);
    return out;
}

static FallbackResult lookup_itunes_album(GenreConfig *cfg, const char *artist, const char *album)
{
    FallbackResult out = {0};
    char *term_raw = xfmt("%s %s", artist, album);
    char *term = clean_space(term_raw); free(term_raw);
    char *q = url_query_escape(term); free(term);
    char *u = xfmt("https://itunes.apple.com/search?entity=album&limit=5&term=%s", q);
    free(q);
    GenreFetchResult fr = genre_fetch_json(cfg, "iTunes", u);
    free(u);
    if (!fr.ok) { out.err = fr.err; out.transient = fr.transient; return out; }
    out.ok = true;
    const JVal *items = j_get(fr.root, "results");
    double best = 0; const JVal *best_it = NULL;
    StrVec best_g = {0};
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        char *candidate = xstrdup(j_str(it, "collectionName"));
        char *low = t_lower_utf8(candidate);
        char *single = strstr(low, " - single");
        if (single && single > low) *single = '\0';
        // apply same cut to original byte offset
        if (single && single > low) candidate[(size_t)(single - low)] = '\0';
        free(low);
        double score = 0.75 * t_art_name_score(album, candidate) + 0.25 * t_art_name_score(artist, j_str(it, "artistName"));
        free(candidate);
        StrVec g = {0};
        clean_genre_single(j_str(it, "primaryGenreName"), &g);
        if (score < 0.6 || score <= best || g.count == 0) { for (size_t j = 0; j < g.count; ++j) free(g.items[j]); free(g.items); continue; }
        best = score; best_it = it;
        for (size_t j = 0; j < best_g.count; ++j) free(best_g.items[j]);
        best_g = g;
    }
    if (best_it) {
        out.genres = best_g; out.source = xstrdup("iTunes");
        out.source_id = xfmt("%lld", j_int(best_it, "collectionId", 0));
    } else { free(best_g.items); }
    musicStats_json_free(fr.root);
    return out;
}

static FallbackResult lookup_fallback_artist(GenreConfig *cfg, const GenreTrack *tr)
{
    FallbackResult out = {0};
    FallbackResult a = lookup_audiodb_artist(cfg, tr->Artist);
    if (a.genres.count > 0) return a;
    FallbackResult it = lookup_itunes_artist(cfg, tr->Artist);
    if (it.genres.count > 0) { free(a.err); return it; }
    if (a.ok || it.ok) { free(a.err); free(it.err); return out; }
    if (a.err) { free(it.err); return a; }
    return it;
}

static FallbackResult lookup_fallback_album(GenreConfig *cfg, const GenreTrack *tr)
{
    FallbackResult out = {0};
    FallbackResult a = lookup_audiodb_album(cfg, tr->Artist, tr->Release);
    if (a.genres.count > 0) return a;
    FallbackResult it = lookup_itunes_album(cfg, tr->Artist, tr->Release);
    if (it.genres.count > 0) { free(a.err); return it; }
    if (a.ok || it.ok) { free(a.err); free(it.err); return out; }
    if (a.err) { free(it.err); return a; }
    return it;
}

typedef struct GenreTaskWork {
    GenreConfig *cfg;
    const GenreTrackVec *list;
    FallbackResult *results;
    Progress *Prog;
    double deadline;
} GenreTaskWork;

static void fallback_result_clear(FallbackResult *r)
{
    for (size_t i = 0; i < r->genres.count; ++i) free(r->genres.items[i]);
    free(r->genres.items);
    free(r->source);
    free(r->source_id);
    free(r->err);
    memset(r, 0, sizeof(*r));
}

static void genre_artist_task_worker(void *ctx, size_t index)
{
    GenreTaskWork *w = ctx;
    if (w->deadline > 0 && link_mono_now() >= w->deadline) {
        w->results[index].skipped = true;
        progress_advance(w->Prog, NULL);
        return;
    }
    t_genre_deadline = w->deadline;
    FallbackResult r = lookup_fallback_artist(w->cfg, &w->list->items[index]);
    t_genre_deadline = 0;
    if (r.genres.count == 0 && w->deadline > 0 && link_mono_now() >= w->deadline) r.skipped = true;
    w->results[index] = r;
    progress_advance(w->Prog, w->list->items[index].Artist);
}

static void genre_album_task_worker(void *ctx, size_t index)
{
    GenreTaskWork *w = ctx;
    if (w->deadline > 0 && link_mono_now() >= w->deadline) {
        w->results[index].skipped = true;
        progress_advance(w->Prog, NULL);
        return;
    }
    t_genre_deadline = w->deadline;
    FallbackResult r = lookup_fallback_album(w->cfg, &w->list->items[index]);
    t_genre_deadline = 0;
    if (r.genres.count == 0 && w->deadline > 0 && link_mono_now() >= w->deadline) r.skipped = true;
    w->results[index] = r;
    char *label = xfmt("%s \xe2\x80\x94 %s", t_safe(w->list->items[index].Artist), t_safe(w->list->items[index].Release));
    progress_advance(w->Prog, label);
    free(label);
}

static int genre_worker_count(const GenreConfig *cfg)
{
    return cfg->Workers > 0 ? cfg->Workers : MUSICSTATS_DEFAULT_WORKERS;
}

static void run_genre_artist_tasks(GenreConfig *cfg, GenreCache *entries, const GenreTrackVec *tasks,
                                   int *fallback_count, int *missing_count,
                                   double deadline, StringMap *skipped_artist_ids)
{
    // tasks sorted stable by plays desc; they are built in unresolved order; sort copy
    GenreTrackVec list = {0};
    for (size_t i = 0; i < tasks->count; ++i) {
        if (list.count == list.cap) { list.cap = list.cap ? list.cap * 2 : 16; list.items = realloc(list.items, list.cap * sizeof(GenreTrack)); }
        list.items[list.count++] = tasks->items[i];
    }
    if (list.count == 0) { free(list.items); return; }
    // stable insertion sort descending Plays
    for (size_t i = 1; i < list.count; ++i) {
        GenreTrack cur = list.items[i];
        size_t j = i;
        while (j > 0 && cur.Plays > list.items[j - 1].Plays) { list.items[j] = list.items[j - 1]; j--; }
        list.items[j] = cur;
    }
    FallbackResult *results = xcalloc(list.count, sizeof(*results));
    Progress *prog = progress_start("genres \xc2\xb7 artists", list.count, cfg->Quiet);
    GenreTaskWork work = { .cfg = cfg, .list = &list, .results = results, .Prog = prog, .deadline = deadline };
    musicStats_parallel_for(list.count, genre_worker_count(cfg), genre_artist_task_worker, &work);
    progress_finish(prog, NULL);
    for (size_t i = 0; i < list.count; ++i) {
        GenreTrack *tr = &list.items[i];
        FallbackResult r = results[i];
        if (r.skipped) {
            if (tr->ArtistID && *tr->ArtistID) map_set_bool(skipped_artist_ids, tr->ArtistID, true);
            fallback_result_clear(&r);
            continue;
        }
        if (!r.ok) {
            if (!cfg->Quiet && !r.transient && r.err) fprintf(stderr, "genres: %s: %s\n", t_safe(tr->Artist), r.err);
            free(r.err);
            continue;
        }
        GenreRecord *rec = genre_record_make(tr->Artist, &r.genres, r.source, r.source_id, r.genres.count == 0);
        map_set(&entries->Artists, tr->ArtistID, rec);
        fallback_result_clear(&r);
    }
    free(results);
    free(list.items);
    (void)fallback_count; (void)missing_count;
}

static void run_genre_album_tasks(GenreConfig *cfg, GenreCache *entries, const GenreTrackVec *tasks,
                                  double deadline, StringMap *skipped_album_ids)
{
    GenreTrackVec list = {0};
    for (size_t i = 0; i < tasks->count; ++i) {
        if (list.count == list.cap) { list.cap = list.cap ? list.cap * 2 : 16; list.items = realloc(list.items, list.cap * sizeof(GenreTrack)); }
        list.items[list.count++] = tasks->items[i];
    }
    if (list.count == 0) { free(list.items); return; }
    for (size_t i = 1; i < list.count; ++i) {
        GenreTrack cur = list.items[i];
        size_t j = i;
        while (j > 0 && cur.Plays > list.items[j - 1].Plays) { list.items[j] = list.items[j - 1]; j--; }
        list.items[j] = cur;
    }
    FallbackResult *results = xcalloc(list.count, sizeof(*results));
    Progress *prog = progress_start("genres \xc2\xb7 albums", list.count, cfg->Quiet);
    GenreTaskWork work = { .cfg = cfg, .list = &list, .results = results, .Prog = prog, .deadline = deadline };
    musicStats_parallel_for(list.count, genre_worker_count(cfg), genre_album_task_worker, &work);
    progress_finish(prog, NULL);
    for (size_t i = 0; i < list.count; ++i) {
        GenreTrack *tr = &list.items[i];
        FallbackResult r = results[i];
        if (r.skipped) {
            if (tr->AlbumID && *tr->AlbumID) map_set_bool(skipped_album_ids, tr->AlbumID, true);
            fallback_result_clear(&r);
            continue;
        }
        if (!r.ok) {
            if (!cfg->Quiet && !r.transient && r.err) fprintf(stderr, "genres: %s — %s: %s\n", t_safe(tr->Artist), t_safe(tr->Release), r.err);
            free(r.err);
            continue;
        }
        GenreRecord *rec = genre_record_make(tr->Release, &r.genres, r.source, r.source_id, r.genres.count == 0);
        map_set(&entries->Albums, tr->AlbumID, rec);
        fallback_result_clear(&r);
    }
    free(results);
    free(list.items);
}

GenreResult musicStats_resolve_genres(MusicStatsHttp *hc, GenreConfig *cfg, const PlayVec *plays, GenreCache *cached)
{
    GenreResult result = {0};
    result.Entries = musicStats_genre_clone(cached);
    GenreTrackVec tracks = collect_genre_tracks(plays);
    result.Total = (int)tracks.count;
    if (tracks.count == 0) return result;
    if (cfg->Offline) {
        for (size_t i = 0; i < tracks.count; ++i) {
            GenreTrack *tr = &tracks.items[i];
            StrVec g = {0};
            if (musicStats_genre_for(result.Entries, tr->TrackID, tr->AlbumID, &tr->ArtistIDs, &g, NULL, NULL)) result.Cached++;
            else result.Missing++;
            for (size_t j = 0; j < g.count; ++j) free(g.items[j]);
            free(g.items);
        }
        return result;
    }
    Time now = t_now_time();
    const double retry = 7 * 24 * 3600.0;
    GenreTrackVec needs = {0};
    for (size_t i = 0; i < tracks.count; ++i) {
        GenreTrack *tr = &tracks.items[i];
        GenreRecord *rec = map_get(&result.Entries->Tracks, tr->TrackID);
        if (musicStats_genre_fresh(rec, cfg->Refresh, retry)) {
            if (rec->Genres.count > 0) result.Cached++; else result.Missing++;
            continue;
        }
        if (!cfg->Refresh) {
            StrVec g = {0}; const char *src = "", *sid = "";
            if (musicStats_genre_for(result.Entries, "", tr->AlbumID, &tr->ArtistIDs, &g, &src, &sid)) {
                GenreRecord *nr = genre_record_make(tr->Name, &g, src, sid, false);
                nr->CheckedAt = now;
                map_set(&result.Entries->Tracks, tr->TrackID, nr);
                result.Cached++;
                for (size_t j = 0; j < g.count; ++j) free(g.items[j]);
                free(g.items);
                continue;
            }
            free(g.items);
        }
        if (needs.count == needs.cap) { needs.cap = needs.cap ? needs.cap * 2 : 64; needs.items = realloc(needs.items, needs.cap * sizeof(GenreTrack)); }
        needs.items[needs.count++] = *tr;
    }
    if (needs.count == 0) { free(needs.items); return result; }
    GenreTrackVec unresolved = {0};
    char *jellyfinURL = trim_dup(cfg->JellyfinURL ? cfg->JellyfinURL : "");
    char *jellyfinKey = trim_dup(cfg->JellyfinKey ? cfg->JellyfinKey : "");
    bool jellyfinConfigured = *jellyfinURL && *jellyfinKey;
    free(jellyfinURL);
    free(jellyfinKey);
    if (jellyfinConfigured) {
        resolve_jellyfin_genres(hc, cfg, &needs, result.Entries, &unresolved, &result.Jellyfin);
    } else {
        for (size_t i = 0; i < needs.count; ++i) append_genre_track(&unresolved, &needs.items[i]);
    }
    StringMap skipped_artists = {0}, skipped_albums = {0};
    double fallback_deadline = link_mono_now() + MUSICSTATS_GENRE_FALLBACK_BUDGET_SECONDS;
    if (unresolved.count > 0) {
        GenreTrackVec artist_tasks = {0};
        StringMap seen_artist = {0};
        for (size_t i = 0; i < unresolved.count; ++i) {
            GenreTrack *tr = &unresolved.items[i];
            GenreRecord *rec = map_get(&result.Entries->Artists, tr->ArtistID);
            if (musicStats_genre_fresh(rec, cfg->Refresh, retry)) continue;
            if (map_has(&seen_artist, tr->ArtistID)) continue;
            map_set_bool(&seen_artist, tr->ArtistID, true);
            if (artist_tasks.count == artist_tasks.cap) { artist_tasks.cap = artist_tasks.cap ? artist_tasks.cap * 2 : 32; artist_tasks.items = realloc(artist_tasks.items, artist_tasks.cap * sizeof(GenreTrack)); }
            artist_tasks.items[artist_tasks.count++] = *tr;
        }
        shallow_map_free(&seen_artist);
        if (artist_tasks.count > 0) {
            run_genre_artist_tasks(cfg, result.Entries, &artist_tasks, &result.Fallback, &result.Missing,
                                   fallback_deadline, &skipped_artists);
        }
        GenreTrackVec album_needs = {0};
        for (size_t i = 0; i < unresolved.count; ++i) {
            GenreTrack *tr = &unresolved.items[i];
            StrVec g = {0}; const char *src = "", *sid = "";
            if (musicStats_genre_for(result.Entries, "", tr->AlbumID, &tr->ArtistIDs, &g, &src, &sid)) {
                GenreRecord *nr = genre_record_make(tr->Name, &g, src, sid, false);
                nr->CheckedAt = now;
                map_set(&result.Entries->Tracks, tr->TrackID, nr);
                result.Fallback++;
                for (size_t j = 0; j < g.count; ++j) free(g.items[j]);
                free(g.items);
                continue;
            }
            free(g.items);
            if (album_needs.count == album_needs.cap) { album_needs.cap = album_needs.cap ? album_needs.cap * 2 : 32; album_needs.items = realloc(album_needs.items, album_needs.cap * sizeof(GenreTrack)); }
            album_needs.items[album_needs.count++] = *tr;
        }
        GenreTrackVec album_tasks = {0};
        StringMap seen_album = {0};
        for (size_t i = 0; i < album_needs.count; ++i) {
            GenreTrack *tr = &album_needs.items[i];
            if (!tr->Release || !*tr->Release) continue;
            GenreRecord *rec = map_get(&result.Entries->Albums, tr->AlbumID);
            if (musicStats_genre_fresh(rec, cfg->Refresh, retry)) continue;
            if (map_has(&seen_album, tr->AlbumID)) continue;
            map_set_bool(&seen_album, tr->AlbumID, true);
            if (album_tasks.count == album_tasks.cap) { album_tasks.cap = album_tasks.cap ? album_tasks.cap * 2 : 32; album_tasks.items = realloc(album_tasks.items, album_tasks.cap * sizeof(GenreTrack)); }
            album_tasks.items[album_tasks.count++] = *tr;
        }
        shallow_map_free(&seen_album);
        if (album_tasks.count > 0) {
            run_genre_album_tasks(cfg, result.Entries, &album_tasks, fallback_deadline, &skipped_albums);
        }
        free(album_tasks.items);
        free(album_needs.items);
        free(artist_tasks.items);
    }
    StringMap marked = {0};
    for (size_t i = 0; i < needs.count; ++i) {
        GenreTrack *tr = &needs.items[i];
        if (map_has(&marked, tr->TrackID)) continue;
        map_set_bool(&marked, tr->TrackID, true);
        GenreRecord *rec = map_get(&result.Entries->Tracks, tr->TrackID);
        if (rec && rec->Genres.count > 0) continue;
        StrVec g = {0}; const char *src = "", *sid = "";
        if (musicStats_genre_for(result.Entries, "", tr->AlbumID, &tr->ArtistIDs, &g, &src, &sid)) {
            GenreRecord *nr = genre_record_make(tr->Name, &g, src, sid, false);
            nr->CheckedAt = now;
            map_set(&result.Entries->Tracks, tr->TrackID, nr);
            if (src && strncasecmp(src, "jellyfin", 8) == 0) result.Jellyfin++;
            else result.Fallback++;
            for (size_t j = 0; j < g.count; ++j) free(g.items[j]);
            free(g.items);
            continue;
        }
        free(g.items);
        bool deferred = false;
        if (tr->AlbumID && *tr->AlbumID && map_has(&skipped_albums, tr->AlbumID)) deferred = true;
        for (size_t j = 0; !deferred && j < tr->ArtistIDs.count; ++j)
            if (map_has(&skipped_artists, tr->ArtistIDs.items[j])) deferred = true;
        if (deferred) {
            result.Missing++;
            continue;
        }
        GenreRecord *miss = xcalloc(1, sizeof(GenreRecord));
        miss->Name = xstrdup(t_safe(tr->Name));
        miss->Missing = true;
        miss->CheckedAt = now;
        map_set(&result.Entries->Tracks, tr->TrackID, miss);
        result.Missing++;
    }
    for (size_t i = 0; i < tracks.count; ++i) {
        GenreTrack *tr = &tracks.items[i];
        GenreRecord *rec = map_get(&result.Entries->Tracks, tr->TrackID);
        if (rec && rec->Missing) continue;
        StrVec g = {0};
        if (!musicStats_genre_for(result.Entries, tr->TrackID, tr->AlbumID, &tr->ArtistIDs, &g, NULL, NULL)) result.Unresolved++;
        for (size_t j = 0; j < g.count; ++j) free(g.items[j]);
        free(g.items);
    }
    shallow_map_free(&marked);
    shallow_map_free(&skipped_artists);
    shallow_map_free(&skipped_albums);
    free(unresolved.items);
    free(needs.items);
    return result;
}
