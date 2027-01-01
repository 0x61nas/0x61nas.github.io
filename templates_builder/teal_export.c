#define _GNU_SOURCE
#include "teal.h"
#include <dirent.h>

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
    char *Path;
    char *Dir;
    char *Title;
    ExportTrackVec Tracks;
} ExportPlaylist;

typedef struct ExportMatch {
    char *ID;
} ExportMatch;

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

static void export_playlist_free(ExportPlaylist *pl)
{
    if (!pl) return;
    free(pl->Path);
    free(pl->Dir);
    free(pl->Title);
    for (size_t i = 0; i < pl->Tracks.count; ++i) {
        free(pl->Tracks.items[i].Name);
        free(pl->Tracks.items[i].Artist);
        free(pl->Tracks.items[i].Album);
    }
    free(pl->Tracks.items);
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
    char *dir = path_dir(path);
    out->Path = xstrdup(path);
    out->Dir = dir;
    out->Title = xstrdup("");
    bool have_sep = false;
    char sep[8] = {0};
    size_t seplen = 0;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        size_t ll = strlen(line);
        while (ll > 0 && line[ll - 1] == '\r') line[--ll] = '\0';
        char *trimmed = ex_trim(line, ll);
        if (!*trimmed) { free(trimmed); continue; }
        if (trimmed[0] == '#') {
            if (!*out->Title) {
                char *t = ex_trim(trimmed + 1, strlen(trimmed + 1));
                free(out->Title);
                out->Title = t;
            }
            free(trimmed);
            continue;
        }
        if (!have_sep) {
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
            have_sep = true;
            char *hn = NULL, *ha = NULL, *hb = NULL;
            split_track_row(trimmed, sep, seplen, &hn, &ha, &hb);
            bool is_header = strcmp(hn, "Track") == 0 && strcmp(ha, "Artist") == 0;
            free(hn); free(ha); free(hb);
            free(trimmed);
            if (is_header) continue;
            trimmed = ex_trim(line, ll);
        }
        char *name = NULL, *artist = NULL, *album = NULL;
        split_track_row(trimmed, sep, seplen, &name, &artist, &album);
        free(trimmed);
        if (!*name) { free(name); free(artist); free(album); continue; }
        ExportTrack tr = { .Name = name, .Artist = artist, .Album = album };
        export_track_vec_append(&out->Tracks, tr);
    }
    free(copy);
    if (!*out->Title) {
        char *d = path_dir(path);
        char *b = t_path_base(d);
        free(d);
        free(out->Title);
        out->Title = b;
    }
    return true;
}

static int cmp_str_ptr(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static bool export_collect_files(const char *dir, StrVec *files)
{
    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char *path = t_path_join(dir, de->d_name);
        struct stat st;
        if (lstat(path, &st) != 0) { free(path); continue; }
        if (S_ISLNK(st.st_mode)) { free(path); continue; }
        if (S_ISDIR(st.st_mode)) {
            export_collect_files(path, files);
        } else if (S_ISREG(st.st_mode) && strcmp(de->d_name, "tracks.txt") == 0) {
            VEC_APPEND(*files, path);
            path = NULL;
        }
        free(path);
    }
    closedir(d);
    return true;
}

static void export_collect_year_files(const char *out_dir, StrVec *files)
{
    if (!out_dir || !*out_dir) return;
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
        if (lstat(ydir, &st) != 0 || !S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) { free(ydir); continue; }
        char *pdir = t_path_join(ydir, "playlist");
        char *tpath = t_path_join(pdir, "tracks.txt");
        if (lstat(tpath, &st) == 0 && S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode)) {
            VEC_APPEND(*files, tpath);
            tpath = NULL;
        }
        free(tpath); free(pdir); free(ydir);
    }
    closedir(d);
}

static void free_rate_map(StringMap *m)
{
    for (size_t i = 0; i < m->cap; ++i) {
        if (!m->entries[i].key) continue;
        free(m->entries[i].key);
        free(m->entries[i].val);
    }
    free(m->entries);
    memset(m, 0, sizeof(*m));
}

static bool jf_http_json(TealHttp *hc, const char *url, const StringMap *headers, JVal **out, char **err)
{
    char *e = NULL;
    bool ok = teal_get_json_headers(hc, url, headers, out, &e);
    if (!ok) {
        if (err) *err = e ? e : xstrdup("Jellyfin request failed");
        else free(e);
        return false;
    }
    return true;
}

static char *jf_user_id(TealHttp *hc, const char *base, const StringMap *headers)
{
    char *url = xfmt("%s/Users/Me", base);
    JVal *root = NULL;
    char *e = NULL;
    if (jf_http_json(hc, url, headers, &root, &e)) {
        char *id = trim_dup(j_str(root, "Id"));
        teal_json_free(root);
        free(url); free(e);
        if (*id) return id;
        free(id);
    } else {
        free(e); e = NULL;
        free(url);
    }
    url = xfmt("%s/Users", base);
    root = NULL;
    char *id = xstrdup("");
    if (jf_http_json(hc, url, headers, &root, &e)) {
        const JVal *first = j_len(root) ? j_at(root, 0) : j_get(root, "Items");
        if (first && first->type == J_ARRAY && j_len(first)) first = j_at(first, 0);
        const char *uid = first ? j_str(first, "Id") : "";
        if (*uid) { free(id); id = trim_dup(uid); }
        teal_json_free(root);
    }
    free(e);
    free(url);
    return id;
}

static bool jf_list_playlists(TealHttp *hc, const char *base, const StringMap *headers, const char *user_id,
                              StringMap *by_name, char **err)
{
    int start = 0;
    char *uid_q = url_query_escape(user_id ? user_id : "");
    for (;;) {
        char *url = xfmt("%s/Items?IncludeItemTypes=Playlist&Recursive=true&StartIndex=%d&Limit=200&userId=%s",
                         base, start, uid_q);
        JVal *root = NULL;
        char *e = NULL;
        if (!jf_http_json(hc, url, headers, &root, &e)) {
            free(url); free(uid_q);
            if (err) *err = xfmt("list Jellyfin playlists: %s", e ? e : "request failed");
            free(e);
            return false;
        }
        free(url);
        const JVal *items = j_get(root, "Items");
        size_t n = j_len(items);
        for (size_t i = 0; i < n; ++i) {
            const JVal *it = j_at(items, i);
            const char *name = j_str(it, "Name");
            const char *id = j_str(it, "Id");
            if (!*name || !*id) continue;
            char *key = t_lower_utf8(name);
            map_set_cstr(by_name, key, id);
            free(key);
        }
        int total = (int)j_int(root, "TotalRecordCount", 0);
        teal_json_free(root);
        if (n == 0) break;
        start += (int)n;
        if (total > 0 ? start >= total : n < 200) break;
    }
    free(uid_q);
    return true;
}

static bool jf_search_track(TealHttp *hc, const char *base, const StringMap *headers, const ExportTrack *tr,
                            char **id_out, char **err)
{
    *id_out = NULL;
    char *st = clean_space(tr->Name);
    char *qst = url_query_escape(st);
    free(st);
    char *url = xfmt("%s/Items?Fields=Album%%2CArtists%%2CAlbumArtist&IncludeItemTypes=Audio&Limit=25&Recursive=true&searchTerm=%s",
                     base, qst);
    free(qst);
    JVal *root = NULL;
    char *e = NULL;
    if (!jf_http_json(hc, url, headers, &root, &e)) {
        free(url);
        if (err) *err = xfmt("search Jellyfin for %s: %s", t_safe(tr->Name), e ? e : "request failed");
        free(e);
        return false;
    }
    free(url);
    const JVal *items = j_get(root, "Items");
    double best_score = 0;
    const JVal *best = NULL;
    for (size_t i = 0; i < j_len(items); ++i) {
        const JVal *it = j_at(items, i);
        const char *id = j_str(it, "Id");
        const char *name = j_str(it, "Name");
        if (!*id || !*name) continue;
        const char *album = j_str(it, "Album");
        const char *aa = j_str(it, "AlbumArtist");
        char *jartist = NULL;
        if (*aa) jartist = xstrdup(aa);
        else {
            const JVal *artists = j_get(it, "Artists");
            const char *a0 = j_len(artists) ? j_string_value(j_at(artists, 0)) : "";
            jartist = xstrdup(a0 ? a0 : "");
        }
        double score = 0.72 * t_art_name_score(tr->Name, name) +
            0.23 * t_art_name_score(tr->Artist, jartist) +
            0.05 * t_art_name_score(tr->Album, album);
        free(jartist);
        if (score < 0.62 || score <= best_score) continue;
        best_score = score;
        best = it;
    }
    if (best) *id_out = trim_dup(j_str(best, "Id"));
    teal_json_free(root);
    return true;
}

static char *join_ids(const StrVec *ids, const char *sep)
{
    Buffer b = {0};
    for (size_t i = 0; i < ids->count; ++i) {
        if (i) buf_cstr(&b, sep);
        buf_cstr(&b, ids->items[i] ? ids->items[i] : "");
    }
    return b.data ? b.data : xstrdup("");
}

static bool jf_get_playlist_entries(TealHttp *hc, const char *base, const StringMap *headers, const char *playlist_id,
                                    const char *user_id, StrVec *item_ids, StrVec *entry_ids, char **err)
{
    char *esc = url_path_escape(playlist_id);
    char *uid_q = url_query_escape(user_id ? user_id : "");
    int start = 0;
    bool ok = true;
    for (;;) {
        char *url = xfmt("%s/Playlists/%s/Items?userId=%s&StartIndex=%d&Limit=200", base, esc, uid_q, start);
        JVal *root = NULL;
        char *e = NULL;
        if (!jf_http_json(hc, url, headers, &root, &e)) {
            if (err) *err = xfmt("read Jellyfin playlist %s: %s", playlist_id, e ? e : "request failed");
            free(e); free(url);
            ok = false;
            break;
        }
        free(url);
        const JVal *items = j_get(root, "Items");
        size_t n = j_len(items);
        for (size_t i = 0; i < n; ++i) {
            const JVal *it = j_at(items, i);
            const char *iid = j_str(it, "Id");
            const char *eid = j_str(it, "PlaylistItemId");
            if (*iid) VEC_APPEND(*item_ids, trim_dup(iid));
            if (*eid) VEC_APPEND(*entry_ids, trim_dup(eid));
        }
        int total = (int)j_int(root, "TotalRecordCount", 0);
        teal_json_free(root);
        if (n == 0) break;
        start += (int)n;
        if (total > 0 ? start >= total : n < 200) break;
    }
    free(esc); free(uid_q);
    return ok;
}

static bool jf_delete_entries(TealHttp *hc, const char *base, const StringMap *headers, const char *playlist_id,
                              const char *user_id, const StrVec *entry_ids, char **err)
{
    if (entry_ids->count == 0) return true;
    char *joined = join_ids(entry_ids, ",");
    char *esc = url_path_escape(playlist_id);
    char *q = url_query_escape(joined);
    char *uid_q = url_query_escape(user_id ? user_id : "");
    char *url = xfmt("%s/Playlists/%s/Items?EntryIds=%s&userId=%s", base, esc, q, uid_q);
    Buffer resp = {0};
    char *e = NULL;
    bool ok = teal_http_delete(hc, url, headers, &resp, NULL, NULL, false, &e);
    if (!ok) {
        if (err) *err = xfmt("clear Jellyfin playlist %s: %s", playlist_id, e ? e : "request failed");
        free(e);
    }
    free(resp.data); free(url); free(uid_q); free(q); free(esc); free(joined);
    return ok;
}

static bool jf_add_items(TealHttp *hc, const char *base, const StringMap *headers, const char *playlist_id,
                         const char *user_id, const StrVec *item_ids, char **err)
{
    if (item_ids->count == 0) return true;
    char *joined = join_ids(item_ids, ",");
    char *esc = url_path_escape(playlist_id);
    char *q = url_query_escape(joined);
    char *uid_q = url_query_escape(user_id ? user_id : "");
    char *url = xfmt("%s/Playlists/%s/Items?Ids=%s&userId=%s", base, esc, q, uid_q);
    Buffer resp = {0};
    char *e = NULL;
    bool ok = teal_http_post(hc, url, NULL, headers, &resp, NULL, NULL, false, &e);
    if (!ok) {
        if (err) *err = xfmt("add items to Jellyfin playlist %s: %s", playlist_id, e ? e : "request failed");
        free(e);
    }
    free(resp.data); free(url); free(uid_q); free(q); free(esc); free(joined);
    return ok;
}

static bool jf_create_playlist(TealHttp *hc, const char *base, const StringMap *headers, const char *user_id,
                               const char *name, const StrVec *item_ids, char **err)
{
    char *joined = join_ids(item_ids, ",");
    Buffer body = {0};
    buf_cstr(&body, "{\"Name\":");
    t_json_write_string(&body, name);
    buf_cstr(&body, ",\"Ids\":[");
    for (size_t i = 0; i < item_ids->count; ++i) {
        if (i) buf_char(&body, ',');
        t_json_write_string(&body, item_ids->items[i] ? item_ids->items[i] : "");
    }
    buf_cstr(&body, "],\"MediaType\":\"Audio\"");
    if (user_id && *user_id) {
        buf_cstr(&body, ",\"UserId\":");
        t_json_write_string(&body, user_id);
    }
    buf_char(&body, '}');
    char *qname = url_query_escape(name);
    char *qids = url_query_escape(joined);
    char *quid = url_query_escape(user_id ? user_id : "");
    char *url = xfmt("%s/Playlists?name=%s&ids=%s&userId=%s&mediaType=Audio", base, qname, qids, quid);
    Buffer resp = {0};
    char *e = NULL;
    bool ok = teal_http_post(hc, url, body.data ? body.data : "", headers, &resp, NULL, NULL, false, &e);
    if (!ok) {
        if (err) *err = xfmt("create Jellyfin playlist %s: %s", name, e ? e : "request failed");
        free(e);
    }
    free(resp.data); free(url); free(quid); free(qids); free(qname);
    free(body.data); free(joined);
    return ok;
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

static bool write_missing_file(const ExportPlaylist *pl, const ExportTrackVec *missing, char **err)
{
    PlaylistTrackVec vec = {0};
    for (size_t i = 0; i < missing->count; ++i) {
        PlaylistTrack t = {0};
        t.Name = xstrdup(missing->items[i].Name ? missing->items[i].Name : "");
        t.Artist = xstrdup(missing->items[i].Artist ? missing->items[i].Artist : "");
        t.Album = xstrdup(missing->items[i].Album ? missing->items[i].Album : "");
        VEC_APPEND(vec, t);
    }
    char *text = teal_format_tracklist(pl->Title, &vec);
    char *path = t_path_join(pl->Dir, "missing-traks.txt");
    char *werr = NULL;
    bool ok = t_write_atomic(path, text, strlen(text), &werr);
    if (!ok && err) *err = werr ? xfmt("write %s: %s", path, werr) : xstrdup("write missing-traks.txt failed");
    else free(werr);
    free(path); free(text);
    for (size_t i = 0; i < vec.count; ++i) {
        free(vec.items[i].Name);
        free(vec.items[i].Artist);
        free(vec.items[i].Album);
    }
    free(vec.items);
    return ok;
}

bool teal_export_jellyfin_playlists(TealHttp *hc, const PlaylistExportConfig *cfg,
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
    if (cfg && cfg->PlaylistsDir && *cfg->PlaylistsDir) export_collect_files(cfg->PlaylistsDir, &files);
    if (cfg && cfg->OutDir && *cfg->OutDir) export_collect_year_files(cfg->OutDir, &files);
    bool ok = false;
    char *user_id = NULL;
    StringMap existing = {0};
    StringMap match_cache = {0};
    if (files.count > 1) qsort(files.items, files.count, sizeof(char *), cmp_str_ptr);
    size_t w = 0;
    for (size_t i = 0; i < files.count; ++i) {
        if (w > 0 && strcmp(files.items[w - 1], files.items[i]) == 0) { free(files.items[i]); continue; }
        files.items[w++] = files.items[i];
    }
    files.count = w;
    if (files.count == 0) {
        if (!quiet) fprintf(stderr, "export-playlists: no playlist tracks.txt files found\n");
        ok = true;
        goto cleanup;
    }

    user_id = jf_user_id(hc, base, &headers);
    if (!jf_list_playlists(hc, base, &headers, user_id, &existing, err)) goto cleanup;

    for (size_t fi = 0; fi < files.count; ++fi) {
        ExportPlaylist pl = {0};
        char *perr = NULL;
        if (!parse_tracklist_file(files.items[fi], &pl, &perr)) {
            if (err) *err = perr;
            else free(perr);
            export_playlist_free(&pl);
            goto cleanup;
        }
        StrVec found = {0};
        ExportTrackVec missing = {0};
        StringMap seen_ids = {0};
        for (size_t ti = 0; ti < pl.Tracks.count; ++ti) {
            ExportTrack *tr = &pl.Tracks.items[ti];
            char *lk = t_lower_utf8(tr->Name ? tr->Name : "");
            char *la = t_lower_utf8(tr->Artist ? tr->Artist : "");
            char *lb = t_lower_utf8(tr->Album ? tr->Album : "");
            char *cache_key = xfmt("%s\x1f%s\x1f%s", lk, la, lb);
            free(lk); free(la); free(lb);
            ExportMatch *m = map_get(&match_cache, cache_key);
            if (!m) {
                m = xcalloc(1, sizeof(ExportMatch));
                char *mid = NULL;
                char *serr = NULL;
                if (!jf_search_track(hc, base, &headers, tr, &mid, &serr)) {
                    if (err) *err = serr;
                    else free(serr);
                    free(cache_key); free(m); free(mid);
                    free_strvec_strings(&found);
                    for (size_t k = 0; k < missing.count; ++k) {
                        free(missing.items[k].Name); free(missing.items[k].Artist); free(missing.items[k].Album);
                    }
                    free(missing.items);
                    for (size_t k = 0; k < seen_ids.cap; ++k) free(seen_ids.entries[k].key);
                    free(seen_ids.entries);
                    export_playlist_free(&pl);
                    goto cleanup;
                }
                m->ID = mid ? mid : xstrdup("");
                map_set(&match_cache, cache_key, m);
            }
            free(cache_key);
            local.Tracks++;
            if (m->ID && *m->ID) {
                local.Found++;
                if (!map_has(&seen_ids, m->ID)) {
                    map_set_bool(&seen_ids, m->ID, true);
                    VEC_APPEND(found, xstrdup(m->ID));
                }
            } else {
                local.Missing++;
                ExportTrack cp = {
                    .Name = xstrdup(tr->Name ? tr->Name : ""),
                    .Artist = xstrdup(tr->Artist ? tr->Artist : ""),
                    .Album = xstrdup(tr->Album ? tr->Album : ""),
                };
                export_track_vec_append(&missing, cp);
            }
        }
        for (size_t k = 0; k < seen_ids.cap; ++k) free(seen_ids.entries[k].key);
        free(seen_ids.entries);

        char *werr = NULL;
        if (!write_missing_file(&pl, &missing, &werr)) {
            if (err) *err = werr;
            else free(werr);
            free_strvec_strings(&found);
            for (size_t k = 0; k < missing.count; ++k) {
                free(missing.items[k].Name); free(missing.items[k].Artist); free(missing.items[k].Album);
            }
            free(missing.items);
            export_playlist_free(&pl);
            goto cleanup;
        }
        local.Playlists++;

        char *name_key = t_lower_utf8(pl.Title ? pl.Title : "");
        const char *existing_id = map_get_cstr(&existing, name_key);
        char *playlist_id = existing_id && *existing_id ? xstrdup(existing_id) : NULL;
        free(name_key);
        bool updated = false, created = false, unchanged = false, skipped = false;
        if (playlist_id) {
            StrVec cur_items = {0}, cur_entries = {0};
            char *gerr = NULL;
            if (!jf_get_playlist_entries(hc, base, &headers, playlist_id, user_id, &cur_items, &cur_entries, &gerr)) {
                if (err) *err = gerr;
                else free(gerr);
                free_strvec_strings(&cur_items);
                free_strvec_strings(&cur_entries);
                free(playlist_id);
                free_strvec_strings(&found);
                for (size_t k = 0; k < missing.count; ++k) {
                    free(missing.items[k].Name); free(missing.items[k].Artist); free(missing.items[k].Album);
                }
                free(missing.items);
                export_playlist_free(&pl);
                goto cleanup;
            }
            if (strvec_is_same(&cur_items, &found)) {
                unchanged = true;
            } else {
                char *uerr = NULL;
                if (!jf_delete_entries(hc, base, &headers, playlist_id, user_id, &cur_entries, &uerr) ||
                    !jf_add_items(hc, base, &headers, playlist_id, user_id, &found, &uerr)) {
                    if (err) *err = uerr;
                    else free(uerr);
                    free_strvec_strings(&cur_items);
                    free_strvec_strings(&cur_entries);
                    free(playlist_id);
                    free_strvec_strings(&found);
                    for (size_t k = 0; k < missing.count; ++k) {
                        free(missing.items[k].Name); free(missing.items[k].Artist); free(missing.items[k].Album);
                    }
                    free(missing.items);
                    export_playlist_free(&pl);
                    goto cleanup;
                }
                updated = true;
            }
            free_strvec_strings(&cur_items);
            free_strvec_strings(&cur_entries);
        } else if (found.count > 0) {
            char *cerr = NULL;
            if (!jf_create_playlist(hc, base, &headers, user_id, pl.Title, &found, &cerr)) {
                if (err) *err = cerr;
                else free(cerr);
                free(playlist_id);
                free_strvec_strings(&found);
                for (size_t k = 0; k < missing.count; ++k) {
                    free(missing.items[k].Name); free(missing.items[k].Artist); free(missing.items[k].Album);
                }
                free(missing.items);
                export_playlist_free(&pl);
                goto cleanup;
            }
            created = true;
        } else {
            skipped = true;
        }
        if (created) local.Created++;
        else if (updated) local.Updated++;
        else if (unchanged) local.Unchanged++;
        else if (skipped) local.Skipped++;

        if (!quiet) {
            const char *action = created ? "created" : updated ? "updated" : unchanged ? "unchanged" : "skipped";
            fprintf(stderr, "export-playlists: %s %s (%zu found, %zu missing)\n",
                    action, t_safe(pl.Title), found.count, missing.count);
        }
        free(playlist_id);
        free_strvec_strings(&found);
        for (size_t k = 0; k < missing.count; ++k) {
            free(missing.items[k].Name); free(missing.items[k].Artist); free(missing.items[k].Album);
        }
        free(missing.items);
        export_playlist_free(&pl);
    }
    ok = true;

cleanup:
    free(user_id);
    free_rate_map(&existing);
    for (size_t i = 0; i < match_cache.cap; ++i) {
        if (!match_cache.entries[i].key) continue;
        free(match_cache.entries[i].key);
        ExportMatch *m = match_cache.entries[i].val;
        if (m) { free(m->ID); free(m); }
    }
    free(match_cache.entries);
    for (size_t i = 0; i < files.count; ++i) free(files.items[i]);
    free(files.items);
    for (size_t i = 0; i < headers.cap; ++i) {
        if (!headers.entries[i].key) continue;
        free(headers.entries[i].key);
        free(headers.entries[i].val);
    }
    free(headers.entries);
    free(base);
    if (ok && result) *result = local;
    return ok;
}
