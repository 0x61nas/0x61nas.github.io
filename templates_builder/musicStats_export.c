#define _GNU_SOURCE
#include "musicStats.h"
#include <dirent.h>
#include <fnmatch.h>

/* ========================================================================== */
/* Jellyfin playlist export                                                   */
/* ========================================================================== */

typedef struct ExportTrack {
    char *Name;
    char *Artist;
    char *Album;
} ExportTrack;

typedef struct ExportTrackVec {
    ExportTrack *items;
    size_t count, cap;
} ExportTrackVec;

typedef struct ExportPlaylist {
    char *Dir;
    char *Title;
    ExportTrackVec Tracks;
} ExportPlaylist;

typedef struct ExportLibItem {
    char *ID;
    char *Name;
    char *BaseName;
    char *Artist;
    char *Album;
} ExportLibItem;

typedef struct ExportLibItemVec {
    ExportLibItem *items;
    size_t count, cap;
} ExportLibItemVec;

typedef struct ExportLibIndexVec {
    size_t *items;
    size_t count, cap;
} ExportLibIndexVec;

typedef struct ExportAudioLibrary {
    ExportLibItemVec items;
    StringMap by_title; /* normalized title -> ExportLibIndexVec* */
    StringMap by_token; /* normalized title token -> ExportLibIndexVec* */
} ExportAudioLibrary;

typedef struct ExportContext {
    MusicStatsHttp *hc;
    const char *base;
    const StringMap *headers;
    const char *user_id;
    const StringMap *existing;
    const StringMap *existing_by_id;
    StringMap *manifest;
    StringMap *next_manifest;
    const char *manifest_path;
    StringMap *seen;
    StringMap *match_cache;
    const ExportAudioLibrary *library;
    bool refresh;
    bool dry_run;
    bool quiet;
    PlaylistExportResult *result;
} ExportContext;

static char *ex_trim(const char *s, size_t n)
{
    while (n > 0 && isspace((unsigned char)*s)) { s++; n--; }
    while (n > 0 && isspace((unsigned char)s[n - 1])) n--;
    return xstrndup(s, n);
}

static void export_track_vec_append(ExportTrackVec *v, ExportTrack t)
{
    if (v->count == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 16;
        v->items = realloc(v->items, v->cap * sizeof(*v->items));
        if (!v->items) { fprintf(stderr, "out of memory\n"); exit(1); }
    }
    v->items[v->count++] = t;
}

static void export_track_vec_free(ExportTrackVec *v)
{
    for (size_t i = 0; i < v->count; ++i) {
        free(v->items[i].Name);
        free(v->items[i].Artist);
        free(v->items[i].Album);
    }
    free(v->items);
}

static void export_playlist_free(ExportPlaylist *pl)
{
    free(pl->Dir);
    free(pl->Title);
    export_track_vec_free(&pl->Tracks);
    memset(pl, 0, sizeof(*pl));
}

static void split_track_row(const char *line, const char *sep, size_t seplen, char **name, char **artist, char **album)
{
    const char *p = line;
    if (strncmp(p, sep, seplen) == 0) p += seplen;
    char *fields[3] = { NULL, NULL, NULL };
    for (int i = 0; i < 3; ++i) {
        const char *hit = i < 2 ? strstr(p, sep) : NULL;
        if (hit) {
            fields[i] = ex_trim(p, (size_t)(hit - p));
            p = hit + seplen;
        } else {
            fields[i] = ex_trim(p, strlen(p));
            p += strlen(p);
        }
    }
    *name = fields[0];
    *artist = fields[1];
    *album = fields[2];
}

static bool parse_tracklist_file(const char *path, ExportPlaylist *out, char **err)
{
    size_t len = 0;
    char *data = t_read_file(path, &len);
    if (!data) {
        if (err) *err = xfmt("read %s: %s", path, strerror(errno));
        return false;
    }
    char *copy = xstrndup(data, len);
    free(data);
    out->Dir = path_dir(path);
    char sep[8] = {0};
    size_t seplen = 0;
    bool have_header = false;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        size_t ll = strlen(line);
        while (ll > 0 && line[ll - 1] == '\r') line[--ll] = '\0';
        char *trimmed = ex_trim(line, ll);
        if (!*trimmed) { free(trimmed); continue; }
        if (trimmed[0] == '#') {
            if (!out->Title) out->Title = ex_trim(trimmed + 1, strlen(trimmed + 1));
            free(trimmed);
            continue;
        }
        if (!have_header) {
            unsigned cp = 0;
            int bytes = 0;
            t_utf8_decode(trimmed, strlen(trimmed), &cp, &bytes);
            if (bytes <= 0 || bytes >= (int)sizeof(sep)) {
                if (err) *err = xfmt("parse %s: invalid track row separator", path);
                free(trimmed); free(copy);
                return false;
            }
            memcpy(sep, trimmed, (size_t)bytes);
            sep[bytes] = '\0';
            seplen = (size_t)bytes;
            char *hn = NULL, *ha = NULL, *hb = NULL;
            split_track_row(trimmed, sep, seplen, &hn, &ha, &hb);
            bool is_header = strcmp(hn, "Track") == 0 && strcmp(ha, "Artist") == 0 && strcmp(hb, "Album") == 0;
            free(hn); free(ha); free(hb); free(trimmed);
            if (!is_header) {
                if (err) *err = xfmt("parse %s: missing Track | Artist | Album header row", path);
                free(copy);
                return false;
            }
            have_header = true;
            continue;
        }
        char *name = NULL, *artist = NULL, *album = NULL;
        split_track_row(trimmed, sep, seplen, &name, &artist, &album);
        free(trimmed);
        if (!*name) { free(name); free(artist); free(album); continue; }
        ExportTrack tr = { .Name = name, .Artist = artist, .Album = album };
        export_track_vec_append(&out->Tracks, tr);
    }
    free(copy);
    if (!have_header) {
        if (err) *err = xfmt("parse %s: missing Track | Artist | Album header row", path);
        return false;
    }
    if (!out->Title) out->Title = t_path_base(out->Dir);
    return true;
}

static int cmp_str_ptr(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void collect_tracks_files(const char *dir, StrVec *files)
{
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char *path = t_path_join(dir, de->d_name);
        struct stat st;
        if (lstat(path, &st) != 0) { free(path); continue; }
        if (S_ISDIR(st.st_mode)) collect_tracks_files(path, files);
        else if (S_ISREG(st.st_mode) && strcmp(de->d_name, "tracks.txt") == 0) {
            VEC_APPEND(*files, path);
            path = NULL;
        }
        free(path);
    }
    closedir(d);
}

static bool export_glob_match(const char *pattern, const char *text)
{
    if (!pattern || !*pattern || !text) return false;
    char *p = t_lower_utf8(pattern), *s = t_lower_utf8(text);
    bool hit = fnmatch(p, s, 0) == 0;
    free(p); free(s);
    return hit;
}

static bool export_pattern_list_match(const char *patterns, const char *rel, const char *dir, const char *title)
{
    if (!patterns || !*patterns) return false;
    char *copy = xstrdup(patterns);
    char *save = NULL;
    bool hit = false;
    for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char *pat = ex_trim(tok, strlen(tok));
        if (*pat) {
            if (export_glob_match(pat, rel) ||
                (dir && *dir && export_glob_match(pat, dir)) ||
                (title && *title && export_glob_match(pat, title))) {
                hit = true;
                free(pat);
                break;
            }
        }
        free(pat);
    }
    free(copy);
    return hit;
}

static char *export_tracks_title(const char *path)
{
    size_t len = 0;
    char *data = t_read_file(path, &len);
    if (!data) return xstrdup("");
    const char *p = data;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    char *title = xstrdup("");
    if (*p == '#') {
        p++;
        const char *end = p;
        while (*end && *end != '\n' && *end != '\r') end++;
        free(title);
        title = ex_trim(p, (size_t)(end - p));
    }
    free(data);
    return title;
}

static char *export_file_rel(const char *path, const char *playlists_dir, const char *out_dir)
{
    char *rel = NULL;
    if (playlists_dir && *playlists_dir) rel = t_rel_url(playlists_dir, path);
    if (!rel || !*rel || strncmp(rel, "..", 2) == 0) {
        free(rel);
        rel = (out_dir && *out_dir) ? t_rel_url(out_dir, path) : xstrdup("");
    }
    return rel;
}

static char *export_rel_dir(const char *rel)
{
    const char *slash = rel ? strrchr(rel, '/') : NULL;
    return slash ? xstrndup(rel, (size_t)(slash - rel)) : xstrdup("");
}

static bool export_daylist_date_for_rel(const char *rel, char *date, size_t cap)
{
    if (!rel || strncmp(rel, "daylist/", 8) != 0) return false;
    const char *p = rel + 8;
    if (strlen(p) < 11 || cap < 11) return false;
    for (int i = 0; i < 10; ++i) {
        if (i == 4 || i == 7) { if (p[i] != '-') return false; }
        else if (!isdigit((unsigned char)p[i])) return false;
    }
    if (p[10] != '/') return false;
    memcpy(date, p, 10);
    date[10] = '\0';
    return true;
}

static void collect_year_files(const char *out_dir, StrVec *files)
{
    DIR *d = opendir(out_dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        if (strlen(name) != 4) continue;
        bool digits = true;
        for (int i = 0; i < 4; ++i) if (!isdigit((unsigned char)name[i])) digits = false;
        if (!digits) continue;
        char *ydir = t_path_join(out_dir, name);
        struct stat st;
        if (lstat(ydir, &st) != 0 || !S_ISDIR(st.st_mode)) { free(ydir); continue; }
        char *pdir = t_path_join(ydir, "playlist");
        char *tpath = t_path_join(pdir, "tracks.txt");
        if (lstat(tpath, &st) == 0 && S_ISREG(st.st_mode)) {
            VEC_APPEND(*files, tpath);
            tpath = NULL;
        }
        free(tpath); free(pdir); free(ydir);
    }
    closedir(d);
}

static void free_string_map(StringMap *m)
{
    for (size_t i = 0; i < m->cap; ++i) {
        if (!m->entries[i].key) continue;
        free(m->entries[i].key);
        free(m->entries[i].val);
    }
    free(m->entries);
    memset(m, 0, sizeof(*m));
}

static bool manifest_load(const char *path, StringMap *out, char **err)
{
    if (!t_file_exists(path)) return true;
    size_t len = 0;
    char *data = t_read_file(path, &len);
    if (!data) {
        if (err) *err = xfmt("read %s: %s", path, strerror(errno));
        return false;
    }
    char *jerr = NULL;
    JVal *root = json_parse(data, len, &jerr);
    free(data);
    if (!root) {
        if (err) *err = xfmt("parse %s: %s", path, jerr ? jerr : "invalid JSON");
        free(jerr);
        return false;
    }
    free(jerr);
    const JVal *playlists = j_get(root, "playlists");
    int version = (int)j_int(root, "version", 0);
    if (version != 1 || !playlists || playlists->type != J_OBJECT) {
        if (err) *err = xfmt("read %s: unsupported playlist manifest", path);
        musicStats_json_free(root);
        return false;
    }
    for (size_t i = 0; i < j_len(playlists); ++i) {
        const char *key = NULL;
        const JVal *v = j_field_at(playlists, i, &key);
        const char *id = j_string_value(v);
        if (!key || !*key || !id || !*id) {
            if (err) *err = xfmt("read %s: playlist manifest entry is invalid", path);
            musicStats_json_free(root);
            return false;
        }
        char *nk = t_lower_utf8(key);
        map_set_cstr(out, nk, id);
        free(nk);
    }
    musicStats_json_free(root);
    return true;
}

static bool manifest_save(const char *path, const StringMap *manifest, char **err)
{
    Buffer b = {0};
    buf_cstr(&b, "{\n  \"version\": 1,\n  \"playlists\": {");
    size_t count = 0;
    char **keys = map_sorted_keys(manifest, &count);
    for (size_t i = 0; i < count; ++i) {
        if (i) buf_cstr(&b, ",");
        buf_cstr(&b, "\n    ");
        t_json_write_string(&b, keys[i]);
        buf_cstr(&b, ": ");
        t_json_write_string(&b, (const char *)map_get(manifest, keys[i]));
    }
    if (count) buf_char(&b, '\n');
    buf_cstr(&b, "  }\n}\n");
    free(keys);
    char *werr = NULL;
    bool ok = t_write_atomic(path, b.data, b.len, &werr);
    if (!ok) {
        if (err) *err = xfmt("write %s: %s", path, werr ? werr : "failed");
        else free(werr);
    }
    free(b.data);
    return ok;
}

static bool export_manifest_checkpoint(const ExportContext *ctx, char **err)
{
    if (!ctx || !ctx->manifest_path || !*ctx->manifest_path || ctx->dry_run) return true;
    StringMap merged = {0};
    for (size_t i = 0; i < ctx->manifest->cap; ++i) {
        if (!ctx->manifest->entries[i].key) continue;
        map_set_cstr(&merged, ctx->manifest->entries[i].key, (const char *)ctx->manifest->entries[i].val);
    }
    for (size_t i = 0; i < ctx->next_manifest->cap; ++i) {
        if (!ctx->next_manifest->entries[i].key) continue;
        map_set_cstr(&merged, ctx->next_manifest->entries[i].key, (const char *)ctx->next_manifest->entries[i].val);
    }
    bool ok = manifest_save(ctx->manifest_path, &merged, err);
    free_string_map(&merged);
    return ok;
}

static bool jf_get_json(MusicStatsHttp *hc, const char *url, const StringMap *headers, JVal **out, char **err)
{
    char *e = NULL;
    bool ok = musicStats_get_json_headers(hc, url, headers, out, &e);
    if (!ok) {
        if (err) *err = e ? e : xstrdup("Jellyfin request failed");
        else free(e);
        return false;
    }
    return true;
}

static char *jf_user_id(MusicStatsHttp *hc, const char *base, const StringMap *headers, char **err)
{
    char *last_err = NULL;
    char *url = xfmt("%s/Users/Me", base);
    JVal *root = NULL;
    char *e = NULL;
    if (jf_get_json(hc, url, headers, &root, &e)) {
        char *id = trim_dup(j_str(root, "Id"));
        musicStats_json_free(root);
        free(url);
        if (*id) return id;
        free(id);
    } else {
        last_err = e;
        free(url);
    }
    url = xfmt("%s/Users", base);
    root = NULL;
    e = NULL;
    if (jf_get_json(hc, url, headers, &root, &e)) {
        char *id = j_len(root) > 0 ? trim_dup(j_str(j_at(root, 0), "Id")) : xstrdup("");
        musicStats_json_free(root);
        if (*id) { free(url); free(last_err); return id; }
        free(id);
    } else {
        free(last_err);
        last_err = e;
    }
    free(url);
    if (err) *err = last_err ? xfmt("resolve Jellyfin user: %s", last_err) : xstrdup("resolve Jellyfin user: no user found");
    free(last_err);
    return NULL;
}

static bool jf_list_playlists(MusicStatsHttp *hc, const char *base, const StringMap *headers, const char *user_id,
                              StringMap *by_name, StringMap *by_id, char **err)
{
    char *uid = url_query_escape(user_id);
    char *url = xfmt("%s/Items?IncludeItemTypes=Playlist&Recursive=true&Limit=1000&userId=%s", base, uid);
    JVal *root = NULL;
    char *e = NULL;
    bool ok = jf_get_json(hc, url, headers, &root, &e);
    free(url); free(uid);
    if (!ok) {
        if (err) *err = xfmt("list Jellyfin playlists: %s", e ? e : "request failed");
        free(e);
        return false;
    }
    const JVal *items = j_get(root, "Items");
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        const char *name = j_str(it, "Name");
        const char *id = j_str(it, "Id");
        if (!*name || !*id) continue;
        char *key = t_lower_utf8(name);
        map_set_cstr(by_name, key, id);
        map_set_cstr(by_id, id, name);
        free(key);
    }
    musicStats_json_free(root);
    return true;
}

static char *join_ids(const StrVec *ids)
{
    Buffer b = {0};
    for (size_t i = 0; i < ids->count; ++i) {
        if (i) buf_char(&b, ',');
        buf_cstr(&b, ids->items[i] ? ids->items[i] : "");
    }
    return b.data ? b.data : xstrdup("");
}

static bool strvec_contains(const StrVec *v, const char *s)
{
    for (size_t i = 0; i < v->count; ++i) {
        if (v->items[i] && strcmp(v->items[i], s) == 0) return true;
    }
    return false;
}

static bool strvec_is_same(const StrVec *a, const StrVec *b)
{
    if (a->count != b->count) return false;
    for (size_t i = 0; i < a->count; ++i) {
        if (!a->items[i] || !b->items[i] || strcmp(a->items[i], b->items[i]) != 0) return false;
    }
    return true;
}

static void free_strvec_strings(StrVec *v)
{
    for (size_t i = 0; i < v->count; ++i) free(v->items[i]);
    free(v->items);
    memset(v, 0, sizeof(*v));
}

static const char *const export_edition_words[] = {
    "remaster", "remastered", "remastering", "master", "mastered",
    "version", "edit", "edited", "mix", "mixed", "remix", "remixed",
    "live", "acoustic", "instrumental", "demo", "deluxe", "bonus",
    "explicit", "clean", "mono", "stereo", "extended", "radio",
    "single", "album", "original", "soundtrack", "anniversary",
    "edition", "session", "sessions", "unplugged", "karaoke", "cover",
    "reissue", "rerecorded", NULL
};

static bool export_edition_token(const char *tok)
{
    if (!tok || !*tok) return false;
    size_t len = strlen(tok);
    if (len == 4) {
        bool digits = true;
        for (size_t i = 0; i < len; ++i) if (!isdigit((unsigned char)tok[i])) { digits = false; break; }
        if (digits) return true;
    }
    for (size_t i = 0; export_edition_words[i]; ++i) {
        if (strcmp(tok, export_edition_words[i]) == 0) return true;
    }
    return false;
}

static bool export_edition_text(const char *s)
{
    char *n = t_normalize_art_name(s ? s : "");
    bool found = false;
    char *save = NULL;
    for (char *tok = strtok_r(n, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
        if (export_edition_token(tok)) { found = true; break; }
    }
    free(n);
    return found;
}

/* Base title without remaster, version, edition, or feature suffixes. */
static char *export_base_title(const char *s)
{
    const char *src = t_safe(s);
    Buffer b = {0};
    for (const char *p = src; *p; ) {
        if (*p == '(' || *p == '[' || *p == '{') {
            char close = *p == '(' ? ')' : (*p == '[' ? ']' : '}');
            const char *end = strchr(p + 1, close);
            if (end) {
                char *inner = xstrndup(p + 1, (size_t)(end - p - 1));
                bool drop = export_edition_text(inner);
                free(inner);
                if (drop) { p = end + 1; continue; }
            }
        }
        buf_char(&b, *p++);
    }
    char *plain = b.data ? b.data : xstrdup("");
    char *dash = strstr(plain, " - ");
    if (dash && dash != plain && export_edition_text(dash + 3)) *dash = '\0';
    char *norm = t_normalize_art_name(plain);
    free(plain);
    StrVec toks = {0};
    char *copy = xstrdup(norm);
    char *save = NULL;
    for (char *tok = strtok_r(copy, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) VEC_APPEND(toks, xstrdup(tok));
    free(copy);
    size_t keep = toks.count;
    for (size_t i = 0; i < keep; ++i) {
        if (strcmp(toks.items[i], "feat") == 0 || strcmp(toks.items[i], "ft") == 0 ||
            strcmp(toks.items[i], "featuring") == 0) { keep = i; break; }
    }
    while (keep > 0 && export_edition_token(toks.items[keep - 1])) keep--;
    Buffer out = {0};
    for (size_t i = 0; i < keep; ++i) {
        if (i) buf_char(&out, ' ');
        buf_cstr(&out, toks.items[i]);
    }
    char *result = (out.data && out.len > 0) ? out.data : NULL;
    if (!result) { free(out.data); result = xstrdup(norm); }
    for (size_t i = 0; i < toks.count; ++i) free(toks.items[i]);
    free(toks.items);
    free(norm);
    return result;
}

static void export_index_add(StringMap *map, const char *key, size_t idx)
{
    if (!key || !*key) return;
    ExportLibIndexVec *vec = map_get(map, key);
    if (!vec) {
        vec = xcalloc(1, sizeof(*vec));
        map_set(map, key, vec);
    }
    if (vec->count == vec->cap) {
        vec->cap = vec->cap ? vec->cap * 2 : 8;
        vec->items = realloc(vec->items, vec->cap * sizeof(*vec->items));
        if (!vec->items) { fprintf(stderr, "out of memory\n"); exit(1); }
    }
    vec->items[vec->count++] = idx;
}

static void export_library_add(ExportAudioLibrary *lib, const JVal *it, StringMap *seen)
{
    const char *id = j_str(it, "Id");
    const char *name = j_str(it, "Name");
    if (!*id || !*name) return;
    if (map_has(seen, id)) return;
    map_set_bool(seen, id, true);
    const char *aa = j_str(it, "AlbumArtist");
    char *artist = NULL;
    if (*aa) {
        artist = xstrdup(aa);
    } else {
        const JVal *artists = j_get(it, "Artists");
        const char *a0 = j_len(artists) ? j_string_value(j_at(artists, 0)) : "";
        artist = xstrdup(a0 ? a0 : "");
    }
    if (lib->items.count == lib->items.cap) {
        lib->items.cap = lib->items.cap ? lib->items.cap * 2 : 64;
        lib->items.items = realloc(lib->items.items, lib->items.cap * sizeof(*lib->items.items));
        if (!lib->items.items) { fprintf(stderr, "out of memory\n"); exit(1); }
    }
    size_t idx = lib->items.count;
    ExportLibItem item = {
        .ID = xstrdup(id),
        .Name = xstrdup(name),
        .BaseName = export_base_title(name),
        .Artist = artist,
        .Album = xstrdup(j_str(it, "Album")),
    };
    lib->items.items[lib->items.count++] = item;
    char *nt = t_normalize_art_name(name);
    export_index_add(&lib->by_title, nt, idx);
    char *copy = xstrdup(nt);
    StrVec tokens = {0};
    char *save = NULL;
    for (char *tok = strtok_r(copy, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) VEC_APPEND(tokens, xstrdup(tok));
    for (size_t i = 0; i < tokens.count; ++i) {
        bool dup = false;
        for (size_t j = 0; j < i; ++j) if (strcmp(tokens.items[i], tokens.items[j]) == 0) { dup = true; break; }
        if (!dup) export_index_add(&lib->by_token, tokens.items[i], idx);
    }
    for (size_t i = 0; i < tokens.count; ++i) free(tokens.items[i]);
    free(tokens.items);
    free(copy);
    free(nt);
}

static void export_library_free(ExportAudioLibrary *lib);

static bool export_library_fetch(MusicStatsHttp *hc, const char *base, const StringMap *headers,
                                 ExportAudioLibrary *lib, char **err)
{
    StringMap seen = {0};
    int start = 0;
    for (;;) {
        char *url = xfmt("%s/Items?Fields=Album%%2CArtists%%2CAlbumArtist&IncludeItemTypes=Audio&Recursive=true&Limit=1000&StartIndex=%d",
                           base, start);
        JVal *root = NULL;
        char *e = NULL;
        bool ok = jf_get_json(hc, url, headers, &root, &e);
        free(url);
        if (!ok) {
            if (err) *err = xfmt("read Jellyfin audio library: %s", e ? e : "request failed");
            free(e);
            for (size_t i = 0; i < seen.cap; ++i) free(seen.entries[i].key);
            free(seen.entries);
            export_library_free(lib);
            return false;
        }
        const JVal *items = j_get(root, "Items");
        size_t n = j_len(items);
        for (size_t i = 0; i < n; ++i) export_library_add(lib, j_at(items, i), &seen);
        int total = (int)j_int(root, "TotalRecordCount", 0);
        musicStats_json_free(root);
        if (n == 0) break;
        start += (int)n;
        if (total > 0 && start >= total) break;
    }
    for (size_t i = 0; i < seen.cap; ++i) free(seen.entries[i].key);
    free(seen.entries);
    return true;
}

static void export_index_map_free(StringMap *map)
{
    for (size_t i = 0; i < map->cap; ++i) {
        if (!map->entries[i].key) continue;
        free(map->entries[i].key);
        ExportLibIndexVec *vec = map->entries[i].val;
        if (vec) {
            free(vec->items);
            free(vec);
        }
    }
    free(map->entries);
    memset(map, 0, sizeof(*map));
}

static void export_library_free(ExportAudioLibrary *lib)
{
    if (!lib) return;
    for (size_t i = 0; i < lib->items.count; ++i) {
        free(lib->items.items[i].ID);
        free(lib->items.items[i].Name);
        free(lib->items.items[i].BaseName);
        free(lib->items.items[i].Artist);
        free(lib->items.items[i].Album);
    }
    free(lib->items.items);
    export_index_map_free(&lib->by_title);
    export_index_map_free(&lib->by_token);
    memset(lib, 0, sizeof(*lib));
}

static void export_match_consider(const ExportAudioLibrary *lib, const ExportTrack *tr, const char *qbase,
                                  size_t idx, StringMap *seen, double *best, const ExportLibItem **best_item)
{
    if (idx >= lib->items.count) return;
    const ExportLibItem *it = &lib->items.items[idx];
    if (map_has(seen, it->ID)) return;
    map_set_bool(seen, it->ID, true);
    double title_score = t_art_name_score(t_safe(tr->Name), it->Name);
    if (qbase && *qbase && it->BaseName && *it->BaseName) {
        double base_score = t_art_name_score(qbase, it->BaseName);
        if (base_score > title_score) title_score = base_score;
    }
    if (title_score < 0.472) return;
    double score = 0.72 * title_score +
        0.23 * t_art_name_score(t_safe(tr->Artist), it->Artist) +
        0.05 * t_art_name_score(t_safe(tr->Album), it->Album);
    if (score < 0.62 || score <= *best) return;
    *best = score;
    *best_item = it;
}

static bool export_library_match(const ExportAudioLibrary *lib, const ExportTrack *tr, char **id_out)
{
    *id_out = NULL;
    if (!lib || lib->items.count == 0) return false;
    char *nt = t_normalize_art_name(tr->Name);
    char *qbase = export_base_title(tr->Name);
    StringMap seen = {0};
    double best = 0;
    const ExportLibItem *best_item = NULL;
    ExportLibIndexVec *vec = map_get(&lib->by_title, nt);
    if (vec) {
        for (size_t i = 0; i < vec->count; ++i)
            export_match_consider(lib, tr, qbase, vec->items[i], &seen, &best, &best_item);
    }
    char *copy = xstrdup(nt);
    char *save = NULL;
    for (char *tok = strtok_r(copy, " ", &save); tok; tok = strtok_r(NULL, " ", &save)) {
        vec = map_get(&lib->by_token, tok);
        if (!vec) continue;
        for (size_t i = 0; i < vec->count; ++i)
            export_match_consider(lib, tr, qbase, vec->items[i], &seen, &best, &best_item);
    }
    free(copy);
    free(qbase);
    free(nt);
    for (size_t i = 0; i < seen.cap; ++i) free(seen.entries[i].key);
    free(seen.entries);
    if (!best_item) return false;
    *id_out = xstrdup(best_item->ID);
    return true;
}

static bool jf_get_playlist_entries(MusicStatsHttp *hc, const char *base, const StringMap *headers, const char *playlist_id,
                                    const char *user_id, StrVec *item_ids, StrVec *entry_ids, char **err)
{
    char *esc = url_path_escape(playlist_id);
    char *uid = url_query_escape(user_id);
    char *url = xfmt("%s/Playlists/%s/Items?userId=%s&Limit=1000", base, esc, uid);
    JVal *root = NULL;
    char *e = NULL;
    bool ok = jf_get_json(hc, url, headers, &root, &e);
    free(url); free(uid); free(esc);
    if (!ok) {
        if (err) *err = xfmt("read Jellyfin playlist %s: %s", playlist_id, e ? e : "request failed");
        free(e);
        return false;
    }
    const JVal *items = j_get(root, "Items");
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        const char *iid = j_str(it, "Id");
        const char *eid = j_str(it, "PlaylistItemId");
        if (!*iid || !*eid) {
            if (err) *err = xfmt("read Jellyfin playlist %s: entry has no item id or playlist entry id", playlist_id);
            musicStats_json_free(root);
            return false;
        }
        VEC_APPEND(*item_ids, trim_dup(iid));
        VEC_APPEND(*entry_ids, trim_dup(eid));
    }
    musicStats_json_free(root);
    return true;
}

static bool jf_playlist_items_call(MusicStatsHttp *hc, const char *base, const StringMap *headers, const char *playlist_id,
                                   const char *user_id, const char *param, const StrVec *ids, bool remove, char **err)
{
    if (ids->count == 0) return true;
    char *joined = join_ids(ids);
    char *esc = url_path_escape(playlist_id);
    char *q = url_query_escape(joined);
    char *uid = url_query_escape(user_id);
    char *url = xfmt("%s/Playlists/%s/Items?%s=%s&userId=%s", base, esc, param, q, uid);
    Buffer resp = {0};
    char *e = NULL;
    bool ok = remove ? musicStats_http_delete(hc, url, headers, &resp, NULL, NULL, false, &e)
                     : musicStats_http_post(hc, url, NULL, headers, &resp, NULL, NULL, false, &e);
    if (!ok) {
        if (err) *err = xfmt("%s Jellyfin playlist %s: %s", remove ? "clear" : "add items to", playlist_id, e ? e : "request failed");
        free(e);
    }
    free(resp.data); free(url); free(uid); free(q); free(esc); free(joined);
    return ok;
}

static bool jf_delete_playlist(MusicStatsHttp *hc, const char *base, const StringMap *headers, const char *playlist_id, char **err)
{
    char *esc = url_path_escape(playlist_id);
    char *url = xfmt("%s/Items/%s", base, esc);
    Buffer resp = {0};
    int status = 0;
    char *e = NULL;
    bool ok = musicStats_http_delete(hc, url, headers, &resp, &status, NULL, false, &e);
    if (!ok && status == 404) {
        ok = true;
        free(e);
        e = NULL;
    }
    if (!ok) {
        if (err) *err = xfmt("delete Jellyfin playlist %s: %s", playlist_id, e ? e : "request failed");
        free(e);
    }
    free(resp.data);
    free(url);
    free(esc);
    return ok;
}

static bool jf_create_playlist(MusicStatsHttp *hc, const char *base, const StringMap *headers, const char *user_id,
                               const char *name, const StrVec *item_ids, char **id_out, char **err)
{
    if (id_out) *id_out = NULL;
    Buffer body = {0};
    buf_cstr(&body, "{\"Name\":");
    t_json_write_string(&body, name);
    buf_cstr(&body, ",\"Ids\":[");
    for (size_t i = 0; i < item_ids->count; ++i) {
        if (i) buf_char(&body, ',');
        t_json_write_string(&body, item_ids->items[i] ? item_ids->items[i] : "");
    }
    buf_cstr(&body, "],\"MediaType\":\"Audio\",\"UserId\":");
    t_json_write_string(&body, user_id);
    buf_char(&body, '}');
    char *url = xfmt("%s/Playlists", base);
    Buffer resp = {0};
    char *e = NULL;
    bool ok = musicStats_http_post(hc, url, body.data ? body.data : "", headers, &resp, NULL, NULL, false, &e);
    if (!ok) {
        if (err) *err = xfmt("create Jellyfin playlist %s: %s", name, e ? e : "request failed");
        free(e);
    } else {
        char *id = xstrdup("");
        if (resp.data && resp.len > 0) {
            char *jerr = NULL;
            JVal *root = json_parse(resp.data, resp.len, &jerr);
            if (root) {
                char *got = trim_dup(j_str(root, "Id"));
                free(id);
                id = got;
                musicStats_json_free(root);
            }
            free(jerr);
        }
        if (!*id) {
            if (err) *err = xfmt("create Jellyfin playlist %s: response has no playlist id", name);
            free(id);
            ok = false;
        } else if (id_out) {
            *id_out = id;
        } else {
            free(id);
        }
    }
    free(resp.data); free(url); free(body.data);
    return ok;
}

static bool write_missing_file(const ExportPlaylist *pl, const ExportTrackVec *missing, char **err)
{
    PlaylistTrackVec vec = {0};
    for (size_t i = 0; i < missing->count; ++i) {
        PlaylistTrack t = {0};
        t.Name = missing->items[i].Name;
        t.Artist = missing->items[i].Artist;
        t.Album = missing->items[i].Album;
        VEC_APPEND(vec, t);
    }
    char *text = musicStats_format_tracklist(pl->Title, &vec);
    char *path = t_path_join(pl->Dir, "missing-traks.txt");
    char *werr = NULL;
    bool ok = t_write_atomic(path, text, strlen(text), &werr);
    if (!ok) {
        if (err) *err = xfmt("write %s: %s", path, werr ? werr : "failed");
        else free(werr);
    }
    free(vec.items);
    free(text);
    free(path);
    return ok;
}

static bool export_one_playlist(ExportContext *ctx, const char *path, char **err)
{
    ExportPlaylist pl = {0};
    char *name_key = NULL;
    StrVec found = {0}, cur_items = {0}, cur_entries = {0};
    ExportTrackVec missing = {0};
    bool ok = false;
    if (!parse_tracklist_file(path, &pl, err)) goto cleanup;
    for (size_t ti = 0; ti < pl.Tracks.count; ++ti) {
        ExportTrack *tr = &pl.Tracks.items[ti];
        char *lk = t_lower_utf8(tr->Name);
        char *la = t_lower_utf8(tr->Artist);
        char *lb = t_lower_utf8(tr->Album);
        char *cache_key = xfmt("%s\x1f%s\x1f%s", lk, la, lb);
        free(lk); free(la); free(lb);
        char *mid = map_get(ctx->match_cache, cache_key);
        if (!mid) {
            char *id = NULL;
            if (!export_library_match(ctx->library, tr, &id)) {
                char *serr = NULL;
                if (!musicStats_jellyfin_find_audio_id(ctx->hc, ctx->base, ctx->headers, tr->Name, tr->Artist, tr->Album,
                                                 false, &id, &serr)) {
                    if (err) *err = xfmt("search Jellyfin for %s: %s", t_safe(tr->Name), serr ? serr : "request failed");
                    free(serr); free(id); free(cache_key);
                    goto cleanup;
                }
                free(serr);
            }
            mid = id ? id : xstrdup("");
            map_set(ctx->match_cache, cache_key, mid);
        }
        free(cache_key);
        if (*mid) {
            ctx->result->Found++;
            if (!strvec_contains(&found, mid)) VEC_APPEND(found, mid);
        } else {
            ctx->result->Missing++;
            export_track_vec_append(&missing, *tr);
        }
    }
    if (ctx->dry_run) {
        if (!ctx->quiet) {
            for (size_t mi = 0; mi < missing.count; ++mi) {
                ExportTrack *mt = &missing.items[mi];
                fprintf(stderr, "export-playlists: dry-run: missing in %s: %s - %s (%s)\n",
                        t_safe(pl.Title), t_safe(mt->Name), t_safe(mt->Artist), t_safe(mt->Album));
            }
        }
    } else if (!write_missing_file(&pl, &missing, err)) {
        goto cleanup;
    }

    name_key = t_lower_utf8(pl.Title);
    map_set_cstr(ctx->seen, name_key, "1");
    const char *existing_id = map_get_cstr(ctx->existing, name_key);
    const char *owned_id = map_get_cstr(ctx->manifest, name_key);
    bool owned = owned_id && *owned_id && map_has(ctx->existing_by_id, owned_id) &&
                 (!existing_id || !*existing_id || strcmp(existing_id, owned_id) == 0);
    const char *action = "skipped";
    if (owned) {
        bool changed = false;
        if (!jf_get_playlist_entries(ctx->hc, ctx->base, ctx->headers, owned_id, ctx->user_id,
                                     &cur_items, &cur_entries, err)) goto cleanup;
        if (!ctx->refresh && strvec_is_same(&cur_items, &found)) {
            action = "unchanged";
            ctx->result->Unchanged++;
        } else if (ctx->dry_run) {
            action = "would update";
            ctx->result->Updated++;
        } else {
            if (!jf_playlist_items_call(ctx->hc, ctx->base, ctx->headers, owned_id, ctx->user_id,
                                        "Ids", &found, false, err)) goto cleanup;
            if (!jf_playlist_items_call(ctx->hc, ctx->base, ctx->headers, owned_id, ctx->user_id,
                                        "EntryIds", &cur_entries, true, err)) goto cleanup;
            action = "updated";
            ctx->result->Updated++;
            changed = true;
        }
        map_set_cstr(ctx->next_manifest, name_key, owned_id);
        if (changed && !export_manifest_checkpoint(ctx, err)) goto cleanup;
    } else if (existing_id && *existing_id) {
        action = "protected";
        ctx->result->Protected++;
    } else if (found.count > 0) {
        if (ctx->dry_run) {
            action = "would create";
            ctx->result->Created++;
        } else {
            char *new_id = NULL;
            if (!jf_create_playlist(ctx->hc, ctx->base, ctx->headers, ctx->user_id, pl.Title, &found, &new_id, err)) goto cleanup;
            map_set_cstr(ctx->next_manifest, name_key, new_id);
            free(new_id);
            if (!export_manifest_checkpoint(ctx, err)) goto cleanup;
            action = "created";
            ctx->result->Created++;
        }
    } else {
        ctx->result->Skipped++;
    }
    if (!ctx->quiet) {
        const char *prefix = ctx->dry_run ? "dry-run: " : "";
        if (strcmp(action, "protected") == 0) {
            fprintf(stderr, "export-playlists: %sprotected %s (Jellyfin playlist with this name is not in the manifest)\n",
                    prefix, t_safe(pl.Title));
        } else {
            fprintf(stderr, "export-playlists: %s%s %s (%zu found, %zu missing)\n",
                    prefix, action, t_safe(pl.Title), found.count, missing.count);
        }
    }
    ok = true;

cleanup:
    free(name_key);
    free(found.items);
    free(missing.items);
    free_strvec_strings(&cur_items);
    free_strvec_strings(&cur_entries);
    export_playlist_free(&pl);
    return ok;
}

bool musicStats_export_jellyfin_playlists(MusicStatsHttp *hc, const PlaylistExportConfig *cfg,
                                    PlaylistExportResult *result, char **err)
{
    PlaylistExportResult local = {0};
    if (result) *result = local;
    char *base = t_jellyfin_base_url(cfg && cfg->URL ? cfg->URL : "");
    if (!*base) {
        free(base);
        if (err) *err = xstrdup("Jellyfin URL is not configured (use -jellyfin-url or JELLYFIN_URL)");
        return false;
    }
    char *key = trim_dup(cfg && cfg->Key ? cfg->Key : "");
    if (!*key) {
        free(key); free(base);
        if (err) *err = xstrdup("Jellyfin API key is not configured (use -jellyfin-api-key or JELLYFIN_API_KEY)");
        return false;
    }
    StringMap headers = {0};
    map_set_cstr(&headers, "X-Emby-Token", key);
    free(key);
    bool quiet = cfg && cfg->Quiet;

    StrVec files = {0};
    if (cfg && cfg->PlaylistsDir && *cfg->PlaylistsDir) collect_tracks_files(cfg->PlaylistsDir, &files);
    if (cfg && cfg->OutDir && *cfg->OutDir) collect_year_files(cfg->OutDir, &files);
    if (files.count > 1) qsort(files.items, files.count, sizeof(char *), cmp_str_ptr);
    size_t w = 0;
    for (size_t i = 0; i < files.count; ++i) {
        if (w > 0 && strcmp(files.items[w - 1], files.items[i]) == 0) { free(files.items[i]); continue; }
        files.items[w++] = files.items[i];
    }
    files.count = w;

    const char *out_dir = cfg && cfg->OutDir && *cfg->OutDir ? cfg->OutDir : ".";
    bool filter_active = cfg && ((cfg->Include && *cfg->Include) || (cfg->Exclude && *cfg->Exclude) || cfg->LatestDaylistOnly);
    size_t filtered = 0;
    if (filter_active && files.count > 0) {
        char latest_daylist[11] = {0};
        if (cfg->LatestDaylistOnly) {
            for (size_t i = 0; i < files.count; ++i) {
                char *rel = export_file_rel(files.items[i], cfg->PlaylistsDir, out_dir);
                char date[11] = {0};
                if (export_daylist_date_for_rel(rel, date, sizeof(date)) && strcmp(date, latest_daylist) > 0) {
                    memcpy(latest_daylist, date, sizeof(date));
                }
                free(rel);
            }
        }
        size_t keep = 0;
        for (size_t i = 0; i < files.count; ++i) {
            char *rel = export_file_rel(files.items[i], cfg->PlaylistsDir, out_dir);
            char *dir = export_rel_dir(rel);
            char *title = export_tracks_title(files.items[i]);
            char date[11] = {0};
            bool skip = false;
            if (cfg->LatestDaylistOnly && export_daylist_date_for_rel(rel, date, sizeof(date)) &&
                latest_daylist[0] && strcmp(date, latest_daylist) < 0) {
                skip = true;
            }
            if (!skip && export_pattern_list_match(cfg->Exclude, rel, dir, title)) skip = true;
            if (!skip && cfg->Include && *cfg->Include &&
                !export_pattern_list_match(cfg->Include, rel, dir, title)) skip = true;
            free(rel); free(dir); free(title);
            if (skip) {
                filtered++;
                free(files.items[i]);
                continue;
            }
            files.items[keep++] = files.items[i];
        }
        files.count = keep;
        if (filtered && !quiet) fprintf(stderr, "export-playlists: filters skipped %zu playlists\n", filtered);
    }

    bool ok = false;
    char *user_id = NULL;
    StringMap existing = {0}, existing_by_id = {0}, match_cache = {0};
    StringMap manifest = {0}, next_manifest = {0}, seen = {0};
    ExportAudioLibrary library = {0};
    char *manifest_path = t_path_join(out_dir, "jellyfin-playlists.json");
    if (!manifest_load(manifest_path, &manifest, err)) goto cleanup;
    if (files.count == 0 && map_count(&manifest) == 0) {
        if (!quiet) fprintf(stderr, filter_active ? "export-playlists: no playlist tracks.txt files match the filters\n" : "export-playlists: no playlist tracks.txt files found\n");
        ok = true;
        goto cleanup;
    }
    user_id = jf_user_id(hc, base, &headers, err);
    if (!user_id) goto cleanup;
    if (!jf_list_playlists(hc, base, &headers, user_id, &existing, &existing_by_id, err)) goto cleanup;
    if (files.count > 0) {
        char *lib_err = NULL;
        if (!export_library_fetch(hc, base, &headers, &library, &lib_err)) {
            if (!quiet) fprintf(stderr, "export-playlists: Jellyfin library: %s\n", lib_err ? lib_err : "error");
        }
        free(lib_err);
    }
    ExportContext ctx = {
        .hc = hc, .base = base, .headers = &headers, .user_id = user_id,
        .existing = &existing, .existing_by_id = &existing_by_id,
        .manifest = &manifest, .next_manifest = &next_manifest, .manifest_path = manifest_path, .seen = &seen,
        .match_cache = &match_cache, .library = library.items.count ? &library : NULL,
        .refresh = cfg && cfg->Refresh, .dry_run = cfg && cfg->DryRun,
        .quiet = quiet, .result = &local,
    };
    bool dry_run = cfg && cfg->DryRun;
    for (size_t i = 0; i < files.count; ++i) {
        if (!export_one_playlist(&ctx, files.items[i], err)) goto cleanup;
    }
    size_t stale_count = 0;
    char **stale_keys = map_sorted_keys(&manifest, &stale_count);
    bool removed_ok = true;
    for (size_t i = 0; i < stale_count; ++i) {
        const char *key = stale_keys[i];
        if (map_has(&seen, key)) continue;
        const char *id = map_get_cstr(&manifest, key);
        if (!id || !*id || !map_has(&existing_by_id, id)) continue;
        if (dry_run) {
            local.Removed++;
            if (!quiet) fprintf(stderr, "export-playlists: dry-run: would remove %s\n", t_safe(key));
            continue;
        }
        if (!jf_delete_playlist(hc, base, &headers, id, err)) {
            removed_ok = false;
            break;
        }
        local.Removed++;
        if (!quiet) fprintf(stderr, "export-playlists: removed %s\n", t_safe(key));
    }
    free(stale_keys);
    if (!removed_ok) goto cleanup;
    if (!dry_run && !manifest_save(manifest_path, &next_manifest, err)) goto cleanup;
    ok = true;

cleanup:
    export_library_free(&library);
    free(manifest_path);
    free(user_id);
    free_string_map(&existing);
    free_string_map(&existing_by_id);
    free_string_map(&manifest);
    free_string_map(&next_manifest);
    free_string_map(&seen);
    free_string_map(&match_cache);
    free_string_map(&headers);
    for (size_t i = 0; i < files.count; ++i) free(files.items[i]);
    free(files.items);
    free(base);
    if (ok && result) *result = local;
    return ok;
}
