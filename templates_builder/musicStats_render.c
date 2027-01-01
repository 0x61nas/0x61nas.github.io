#include "musicStats.h"

/* ---------- output helpers ---------- */
static void musicStats_html_esc(Buffer *out, const char *s)
{
    if (!s) return;
    for (const char *p = s; *p; ++p) {
        switch (*p) {
            case '&': buf_cstr(out, "&amp;"); break;
            case '<': buf_cstr(out, "&lt;"); break;
            case '>': buf_cstr(out, "&gt;"); break;
            case '"': buf_cstr(out, "&#34;"); break;
            case '\'': buf_cstr(out, "&#39;"); break;
            case '+': buf_cstr(out, "&#43;"); break;
            default: buf_char(out, *p); break;
        }
    }
}

static void musicStats_out_esc(Buffer *out, const char *s) { musicStats_html_esc(out, s); }

static void musicStats_out_esc_free(Buffer *out, char *s)
{
    musicStats_html_esc(out, s);
    free(s);
}

static void musicStats_out_raw(Buffer *out, const char *s) { if (s) buf_cstr(out, s); }

static void musicStats_out_ll(Buffer *out, long long v) { buf_fmt(out, "%lld", v); }
static void musicStats_out_num(Buffer *out, long long v) { char *s = t_num(v); buf_cstr(out, s); free(s); }
static void musicStats_out_dur(Buffer *out, double v) { char *s = t_dur(v); buf_cstr(out, s); free(s); }
static void musicStats_out_trackdur(Buffer *out, double v) { char *s = t_trackdur(v); buf_cstr(out, s); free(s); }
static void musicStats_out_pct(Buffer *out, double v) { char *s = t_pct(v); buf_cstr(out, s); free(s); }
static void musicStats_out_cssw(Buffer *out, double v) { char *s = t_css_w(v); buf_cstr(out, s); free(s); }
static void musicStats_out_cssh(Buffer *out, double v) { char *s = t_css_h(v); buf_cstr(out, s); free(s); }
static void musicStats_out_f2(Buffer *out, double v) { buf_fmt(out, "%.2f", v); }

static const char *musicStats_map_link(const StringMap *m, char *key)
{
    const char *v = map_get_cstr(m, key);
    free(key);
    return v ? v : "";
}

static char *musicStats_lastfm_artist(const MusicStatsPageData *p, const char *name)
{
    char *k = t_lastfm_artist_key(name);
    const char *v = musicStats_map_link(&p->LastFMLinks, k);
    return xstrdup(v);
}

static char *musicStats_lastfm_album(const MusicStatsPageData *p, const char *artist, const char *release)
{
    char *k = t_lastfm_album_key(artist, release);
    const char *v = musicStats_map_link(&p->LastFMLinks, k);
    return xstrdup(v);
}

static char *musicStats_lastfm_track(const MusicStatsPageData *p, const char *artist, const char *release, const char *track)
{
    char *k = t_lastfm_track_key(artist, release, track);
    const char *v = musicStats_map_link(&p->LastFMLinks, k);
    return xstrdup(v);
}

static char *musicStats_track_url(const MusicStatsPageData *p, const char *source, const char *source_url,
                            const char *artist, const char *release, const char *track)
{
    if (t_equal_fold(source ? source : "", "youtube")) {
        char *u = trim_dup(source_url ? source_url : "");
        if (*u) {
            // Return the untrimmed sourceURL like the Go generator.
            free(u);
            return xstrdup(source_url ? source_url : "");
        }
        free(u);
    }
    char *k = t_lastfm_track_key(artist, release, track);
    const char *v = musicStats_map_link(&p->LastFMLinks, k);
    return xstrdup(v);
}

bool musicStats_render_page(MusicStatsPageData *p, Buffer *out)
{
#define OUT(data, size) buf_append((out), (data), (size))
#define PCT buf_char((out), '%')
#include "musicStats_page.h"
#undef PCT
#undef OUT
    return true;
}

bool musicStats_write_page(const char *path, MusicStatsPageData *page, char **err)
{
    Buffer out = {0};
    if (!musicStats_render_page(page, &out)) {
        if (err) *err = xstrdup("render page failed");
        free(out.data);
        return false;
    }
    bool ok = t_write_atomic(path, out.data ? out.data : "", out.len, err);
    free(out.data);
    return ok;
}

static int cmp_str_ptr(const void *a, const void *b)
{
    const char *x = *(const char *const *)a;
    const char *y = *(const char *const *)b;
    return strcmp(t_safe(x), t_safe(y));
}

static MusicStatsLogPage build_log_page(MusicStatsPageData *page, const char *back_url, const char *art_prefix,
                                        const char *art_dir, bool dynamic_theme)
{
    MusicStatsLogPage log = {0};
    log.Source = page;
    log.BackURL = xstrdup(t_safe(back_url));
    log.Count = (int)page->FullLog.count;
    if (dynamic_theme) {
        for (size_t i = 0; i < page->FullLog.count; ++i) {
            const PlayRow *r = &page->FullLog.items[i];
            if (!r->Artwork || !*r->Artwork) continue;
            char *base = t_path_base(r->Artwork);
            char *path = (art_dir && *art_dir) ? t_path_join(art_dir, base) : xstrdup(base);
            bool ok = musicStats_theme_from_artwork(path, r->Track, r->ArtistName,
                                                    &log.ThemeCSS, &log.ThemeColorLight,
                                                    &log.ThemeColorDark, &log.ThemeFrom);
            free(base); free(path);
            if (ok) break;
        }
    }
    Buffer b = {0};
    buf_char(&b, '[');
    StringMap seenYears = {0}, seenArtists = {0};
    for (size_t i = 0; i < page->FullLog.count; ++i) {
        const PlayRow *r = &page->FullLog.items[i];
        if (i) buf_char(&b, ',');
        char *year = xfmt("%d", t_local_year(r->Played));
        char *date = t_go_datetime(r->Played);
        char *art = NULL;
        if (r->Artwork && *r->Artwork) {
            char *base = t_path_base(r->Artwork);
            art = xfmt("%s%s", t_safe(art_prefix), base);
            free(base);
        } else {
            art = xstrdup("");
        }
        char *track_url = musicStats_track_url(page, r->Source, r->SourceURL, r->Artist, r->Release, r->Track);
        char *artist_url = musicStats_lastfm_artist(page, r->Artist);
        char *album_url = musicStats_lastfm_album(page, r->Artist, r->Release);
        buf_char(&b, '[');
        t_json_write_string(&b, year); buf_char(&b, ',');
        t_json_write_string(&b, date); buf_char(&b, ',');
        t_json_write_string(&b, r->Track); buf_char(&b, ',');
        t_json_write_string(&b, r->Artist); buf_char(&b, ',');
        t_json_write_string(&b, r->Album); buf_char(&b, ',');
        buf_fmt(&b, "%.0f", r->Duration > 0 ? r->Duration : 0); buf_char(&b, ',');
        t_json_write_string(&b, art); buf_char(&b, ',');
        t_json_write_string(&b, track_url); buf_char(&b, ',');
        t_json_write_string(&b, artist_url); buf_char(&b, ',');
        t_json_write_string(&b, album_url); buf_char(&b, ',');
        t_json_write_string(&b, r->Client);
        buf_char(&b, ']');
        if (!map_has(&seenYears, year)) {
            map_set_bool(&seenYears, year, true);
            VEC_APPEND(log.Years, xstrdup(year));
        }
        if (r->Artist && *r->Artist && !map_has(&seenArtists, r->Artist)) {
            map_set_bool(&seenArtists, r->Artist, true);
            VEC_APPEND(log.Artists, xstrdup(r->Artist));
        }
        free(year); free(date); free(art); free(track_url); free(artist_url); free(album_url);
    }
    buf_char(&b, ']');
    log.DataJSON = b.data ? b.data : xstrdup("[]");
    if (log.Artists.count > 1) qsort(log.Artists.items, log.Artists.count, sizeof(char *), cmp_str_ptr);
    for (size_t k = 0; k < seenYears.cap; ++k) free(seenYears.entries[k].key);
    free(seenYears.entries);
    for (size_t k = 0; k < seenArtists.cap; ++k) free(seenArtists.entries[k].key);
    free(seenArtists.entries);
    return log;
}

bool musicStats_write_log_page(const char *path, MusicStatsPageData *page, const char *back_url, const char *art_prefix,
                               const char *art_dir, bool dynamic_theme, char **err)
{
    MusicStatsLogPage lp = build_log_page(page, back_url, art_prefix, art_dir, dynamic_theme);
    MusicStatsPageData *p = page;
    MusicStatsLogPage *log = &lp;
    Buffer buf = {0};
    Buffer *out = &buf;
#define OUT(data, size) buf_append(out, (data), (size))
#define PCT buf_char(out, '%')
#include "musicStats_log_page.h"
#undef PCT
#undef OUT
    bool ok = t_write_atomic(path, buf.data ? buf.data : "", buf.len, err);
    free(buf.data);
    free(lp.DataJSON);
    free(lp.BackURL);
    free(lp.ThemeCSS);
    free(lp.ThemeColorLight);
    free(lp.ThemeColorDark);
    free(lp.ThemeFrom);
    for (size_t i = 0; i < lp.Years.count; ++i) free(lp.Years.items[i]);
    free(lp.Years.items);
    for (size_t i = 0; i < lp.Artists.count; ++i) free(lp.Artists.items[i]);
    free(lp.Artists.items);
    return ok;
}

bool musicStats_write_year_review(const char *path, MusicStatsYearReview *review, const char *back_url, char **err)
{
    MusicStatsYearReview *r = review;
    (void)review;
    Buffer buf = {0};
    Buffer *out = &buf;
#define OUT(data, size) buf_append(out, (data), (size))
#define PCT buf_char(out, '%')
#include "musicStats_review_page.h"
#undef PCT
#undef OUT
    bool ok = t_write_atomic(path, out->data ? out->data : "", out->len, err);
    free(out->data);
    return ok;
}

bool musicStats_render_playlist_page(Playlist *pl, Buffer *out)
{
#define OUT(data, size) buf_append((out), (data), (size))
#define PCT buf_char((out), '%')
#include "playlist_page.h"
#undef PCT
#undef OUT
    return true;
}

/* ---------- plain text tracklist ---------- */
static char *tl_clean_field(const char *s)
{
    if (!s) return xstrdup("");
    Buffer b = {0};
    for (const char *p = s; *p; ++p) {
        if (*p == '\r' || *p == '\n') buf_char(&b, ' ');
        else buf_char(&b, *p);
    }
    char *tmp = b.data ? b.data : xstrdup("");
    char *out = clean_space(tmp);
    free(tmp);
    return out;
}

static void utf8_encode(unsigned cp, char out[5])
{
    if (cp < 0x80) { out[0] = (char)cp; out[1] = 0; }
    else if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        out[2] = 0;
    } else if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        out[3] = 0;
    } else {
        out[0] = (char)(0xF0 | (cp >> 18));
        out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char)(0x80 | (cp & 0x3F));
        out[4] = 0;
    }
}

static void tl_add_used(StringMap *used, const char *s)
{
    if (!s) return;
    size_t len = strlen(s), i = 0;
    while (i < len) {
        unsigned cp; int bytes;
        t_utf8_decode(s + i, len - i, &cp, &bytes);
        if (bytes <= 0) break;
        char key[8] = {0};
        memcpy(key, s + i, (size_t)bytes < 7 ? (size_t)bytes : 7);
        map_set_bool(used, key, true);
        i += (size_t)bytes;
    }
}

static bool tl_is_used(const StringMap *used, unsigned cp)
{
    char u[5]; utf8_encode(cp, u);
    return map_has(used, u);
}

static unsigned tl_choose_sep(const char *title, const PlaylistTrackVec *tracks)
{
    StringMap used = {0};
    tl_add_used(&used, title);
    for (size_t i = 0; i < tracks->count; ++i) {
        const PlaylistTrack *t = &tracks->items[i];
        char *n = tl_clean_field(t->Name);
        char *a = tl_clean_field(t->Artist);
        char *b = tl_clean_field(t->Album);
        tl_add_used(&used, n);
        tl_add_used(&used, a);
        tl_add_used(&used, b);
        free(n); free(a); free(b);
    }
    static const unsigned preferred[] = {
        '|','~','^',';',':',',','!','?','@','$','%','&','*','+','=',
        '/','\\','<','>','_','-',0xA6,0xA7,0xB1,0xA4,0x2022,0x2021,0x2020,0xAC,
        '`','"','\'','[',']','(',')','{','}'
    };
    for (size_t i = 0; i < sizeof(preferred)/sizeof(preferred[0]); ++i) {
        if (!tl_is_used(&used, preferred[i])) return preferred[i];
    }
    for (unsigned cp = 0x21; cp <= 0x7e; ++cp) {
        if (t_is_letter(cp) || t_is_digit(cp)) continue;
        if (!tl_is_used(&used, cp)) return cp;
    }
    for (unsigned cp = 0xa1; cp <= 0x10FFFF; ++cp) {
        if (cp >= 0xD800 && cp <= 0xDFFF) continue;
        if (!t_is_punct_or_symbol(cp)) continue;
        if (!tl_is_used(&used, cp)) return cp;
    }
    return '|';
}

static void tl_row(Buffer *out, const char *sep, const char *a, const char *b, const char *c)
{
    buf_cstr(out, sep);
    buf_char(out, ' ');
    buf_cstr(out, a ? a : "");
    buf_cstr(out, " ");
    buf_cstr(out, sep);
    buf_char(out, ' ');
    buf_cstr(out, b ? b : "");
    buf_cstr(out, " ");
    buf_cstr(out, sep);
    buf_char(out, ' ');
    buf_cstr(out, c ? c : "");
}

char *musicStats_format_tracklist(const char *title, const PlaylistTrackVec *tracks)
{
    char *clean_title = tl_clean_field(title);
    if (!*clean_title) { free(clean_title); clean_title = xstrdup("Playlist"); }
    unsigned sep_cp = tl_choose_sep(clean_title, tracks);
    char sep[5]; utf8_encode(sep_cp, sep);
    Buffer out = {0};
    buf_cstr(&out, "# ");
    buf_cstr(&out, clean_title);
    buf_char(&out, '\n');
    tl_row(&out, sep, "Track", "Artist", "Album");
    for (size_t i = 0; i < tracks->count; ++i) {
        const PlaylistTrack *t = &tracks->items[i];
        char *n = tl_clean_field(t->Name);
        if (!*n) { free(n); continue; }
        char *a = tl_clean_field(t->Artist);
        char *b = tl_clean_field(t->Album);
        buf_char(&out, '\n');
        tl_row(&out, sep, n, a, b);
        free(n); free(a); free(b);
    }
    buf_char(&out, '\n');
    free(clean_title);
    return out.data ? out.data : xstrdup("");
}
