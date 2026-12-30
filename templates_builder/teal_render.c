#include "teal.h"

/* ---------- output helpers ---------- */
static void teal_html_esc(Buffer *out, const char *s)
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

static void teal_out_esc(Buffer *out, const char *s) { teal_html_esc(out, s); }

static void teal_out_esc_free(Buffer *out, char *s)
{
    teal_html_esc(out, s);
    free(s);
}

static void teal_out_raw(Buffer *out, const char *s) { if (s) buf_cstr(out, s); }

static void teal_out_ll(Buffer *out, long long v) { buf_fmt(out, "%lld", v); }
static void teal_out_num(Buffer *out, long long v) { char *s = t_num(v); buf_cstr(out, s); free(s); }
static void teal_out_dur(Buffer *out, double v) { char *s = t_dur(v); buf_cstr(out, s); free(s); }
static void teal_out_trackdur(Buffer *out, double v) { char *s = t_trackdur(v); buf_cstr(out, s); free(s); }
static void teal_out_pct(Buffer *out, double v) { char *s = t_pct(v); buf_cstr(out, s); free(s); }
static void teal_out_cssw(Buffer *out, double v) { char *s = t_css_w(v); buf_cstr(out, s); free(s); }
static void teal_out_cssh(Buffer *out, double v) { char *s = t_css_h(v); buf_cstr(out, s); free(s); }
static void teal_out_f2(Buffer *out, double v) { buf_fmt(out, "%.2f", v); }

static const char *teal_map_link(const StringMap *m, char *key)
{
    const char *v = map_get_cstr(m, key);
    free(key);
    return v ? v : "";
}

static char *teal_lastfm_artist(const TealPageData *p, const char *name)
{
    char *k = t_lastfm_artist_key(name);
    const char *v = teal_map_link(&p->LastFMLinks, k);
    return xstrdup(v);
}

static char *teal_lastfm_album(const TealPageData *p, const char *artist, const char *release)
{
    char *k = t_lastfm_album_key(artist, release);
    const char *v = teal_map_link(&p->LastFMLinks, k);
    return xstrdup(v);
}

static char *teal_lastfm_track(const TealPageData *p, const char *artist, const char *release, const char *track)
{
    char *k = t_lastfm_track_key(artist, release, track);
    const char *v = teal_map_link(&p->LastFMLinks, k);
    return xstrdup(v);
}

static char *teal_track_url(const TealPageData *p, const char *source, const char *source_url,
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
    const char *v = teal_map_link(&p->LastFMLinks, k);
    return xstrdup(v);
}

bool teal_render_page(TealPageData *p, Buffer *out)
{
#define OUT(data, size) buf_append((out), (data), (size))
#define PCT buf_char((out), '%')
#include "tealstats_page.h"
#undef PCT
#undef OUT
    return true;
}

bool teal_write_page(const char *path, TealPageData *page, char **err)
{
    Buffer out = {0};
    if (!teal_render_page(page, &out)) {
        if (err) *err = xstrdup("render page failed");
        free(out.data);
        return false;
    }
    bool ok = t_write_atomic(path, out.data ? out.data : "", out.len, err);
    free(out.data);
    return ok;
}

bool teal_write_year_review(const char *path, TealYearReview *review, const char *back_url, char **err)
{
    TealYearReview *r = review;
    (void)review;
    Buffer buf = {0};
    Buffer *out = &buf;
#define OUT(data, size) buf_append(out, (data), (size))
#define PCT buf_char(out, '%')
#include "teal_review_page.h"
#undef PCT
#undef OUT
    bool ok = t_write_atomic(path, out->data ? out->data : "", out->len, err);
    free(out->data);
    return ok;
}

bool teal_render_playlist_page(Playlist *pl, Buffer *out)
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

char *teal_format_tracklist(const char *title, const PlaylistTrackVec *tracks)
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
