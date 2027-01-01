#define _GNU_SOURCE
#include "moviesStats.h"
#include "common_atproto.h"
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

#define TMDB_IMAGE_BASE "https://image.tmdb.org/t/p/w500"
#define MAX_RESPONSE_BYTES (16u << 20)
#define APP_USER_AGENT "moviesStats/0.1.0"

static const char *all_collections[] = {
    "xyz.opnshelf.episode",
    "xyz.opnshelf.follow",
    "xyz.opnshelf.list",
    "xyz.opnshelf.list.item",
    "xyz.opnshelf.movie",
    "xyz.opnshelf.profile",
    "xyz.opnshelf.rating",
};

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

static char *art_url(const char *prefix, const char *file)
{
    char *f = trim_dup(file);
    if (f[0] == '\0') { free(f); return xstrdup(""); }
    if (starts_with(f, "http://") || starts_with(f, "https://") || f[0] == '/') return f;
    char *out = xfmt("%s%s", prefix ? prefix : "", f);
    free(f);
    return out;
}

static char *shell_quote(const char *s)
{
    Buffer b = {0};
    buf_char(&b, '\'');
    for (const char *p = s ? s : ""; *p; ++p) {
        if (*p == '\'') buf_cstr(&b, "'\\''");
        else buf_char(&b, *p);
    }
    buf_char(&b, '\'');
    return b.data;
}

static char *read_file_limited(const char *path, size_t limit, bool *ok, size_t *out_len)
{
    if (out_len) *out_len = 0;
    FILE *f = fopen(path, "rb");
    if (f == NULL) { if (ok) *ok = false; return xstrdup(""); }
    Buffer b = {0};
    char chunk[8192];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) {
        if (b.len + n > limit) n = limit - b.len;
        if (n > 0) buf_append(&b, chunk, n);
        if (b.len >= limit) break;
    }
    fclose(f);
    if (ok) *ok = true;
    if (out_len) *out_len = b.len;
    return b.data ? b.data : xstrdup("");
}

static bool retryable_status(int status)
{
    return status == 408 || status == 429 || status == 500 ||
           status == 502 || status == 503 || status == 504;
}

static void sleep_seconds(double seconds)
{
    if (seconds <= 0) return;
    struct timespec ts;
    ts.tv_sec = (time_t)seconds;
    ts.tv_nsec = (long)((seconds - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

static void parse_headers(const char *headers, char **content_type, double *retry_after)
{
    *content_type = xstrdup("");
    *retry_after = 0;
    char *copy = xstrdup(headers ? headers : "");
    char *save = NULL;
    for (char *line = strtok_r(copy, "\r\n", &save); line != NULL; line = strtok_r(NULL, "\r\n", &save)) {
        char *colon = strchr(line, ':');
        if (colon == NULL) continue;
        *colon = '\0';
        char *name = trim_dup(line);
        char *value = trim_dup(colon + 1);
        for (char *p = name; *p; ++p) *p = (char)tolower((unsigned char)*p);
        if (strcmp(name, "content-type") == 0) {
            free(*content_type);
            *content_type = xstrdup(value);
        } else if (strcmp(name, "retry-after") == 0) {
            char *endp = NULL;
            long secs = strtol(value, &endp, 10);
            if (endp != NULL && *endp == '\0' && secs >= 0) {
                *retry_after = (double)secs;
            } else {
                struct tm tm;
                memset(&tm, 0, sizeof(tm));
                if (strptime(value, "%a, %d %b %Y %H:%M:%S GMT", &tm) != NULL) {
                    time_t when = timegm(&tm);
                    double delta = difftime(when, time(NULL));
                    if (delta > 0) *retry_after = delta;
                }
            }
        }
        free(name);
        free(value);
    }
    free(copy);
}

static char *body_snippet(const char *body)
{
    char *s = trim_dup(body ? body : "");
    if (s[0] == '\0') {
        free(s);
        return xstrdup("(empty response)");
    }
    if (strlen(s) > 300) {
        char *cut = xfmt("%.300s...", s);
        free(s);
        return cut;
    }
    return s;
}

static bool api_error_message(int status, const char *body, char **err)
{
    char *jerr = NULL;
    JVal *root = json_parse(body ? body : "", body ? strlen(body) : 0, &jerr);
    free(jerr);
    if (root != NULL) {
        const char *name = j_str(root, "error");
        const char *msg = j_str(root, "message");
        if (name[0] || msg[0]) {
            if (name[0] && msg[0]) *err = xfmt("HTTP %d: %s: %s", status, name, msg);
            else if (name[0]) *err = xfmt("HTTP %d: %s", status, name);
            else *err = xfmt("HTTP %d: %s", status, msg);
            return true;
        }
    }
    char *snip = body_snippet(body);
    *err = xfmt("HTTP %d: %s", status, snip);
    free(snip);
    return true;
}

bool http_fetch(HttpClient *hc, const char *url, const char *accept, Buffer *body,
                char **content_type, int *status, char **err)
{
    double timeout = (hc && hc->timeout_secs > 0) ? hc->timeout_secs : 30.0;
    double retry_after = 0;
    char *last_err = NULL;
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (attempt > 0) {
            double delay = (double)(1 << (attempt - 1));
            if (retry_after > 0) delay = retry_after;
            if (delay > 15.0) delay = 15.0;
            sleep_seconds(delay);
        }
        retry_after = 0;

        char *body_path = xfmt("/tmp/moviesStats-body-XXXXXX");
        int fd = mkstemp(body_path);
        if (fd < 0) { free(body_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);
        char *hdr_path = xfmt("/tmp/moviesStats-hdr-XXXXXX");
        fd = mkstemp(hdr_path);
        if (fd < 0) { unlink(body_path); free(body_path); free(hdr_path); if (err) *err = xstrdup(strerror(errno)); return false; }
        close(fd);

        char *q_url = shell_quote(url);
        char *q_body = shell_quote(body_path);
        char *q_hdr = shell_quote(hdr_path);
        Buffer cmd = {0};
        buf_fmt(&cmd, "curl -sS -L --max-time %.3f -A '%s' -D %s -o %s -w '%%{http_code}'",
                timeout, APP_USER_AGENT, q_hdr, q_body);
        if (accept != NULL && accept[0]) {
            Buffer hv = {0};
            buf_fmt(&hv, "Accept: %s", accept);
            char *q_accept = shell_quote(hv.data ? hv.data : "");
            buf_fmt(&cmd, " -H %s", q_accept);
            free(q_accept);
            free(hv.data);
        }
        buf_fmt(&cmd, " -- %s", q_url);
        free(q_url);
        free(q_body);
        free(q_hdr);

        FILE *pipe = popen(cmd.data, "r");
        free(cmd.data);
        if (pipe == NULL) {
            unlink(body_path); unlink(hdr_path);
            free(body_path); free(hdr_path);
            if (err) *err = xfmt("could not run curl: %s", strerror(errno));
            return false;
        }
        char status_text[64] = {0};
        size_t got = fread(status_text, 1, sizeof(status_text) - 1, pipe);
        status_text[got] = '\0';
        int exit_status = pclose(pipe);
        int code = atoi(status_text);
        if (exit_status != 0) {
            unlink(body_path); unlink(hdr_path);
            free(body_path); free(hdr_path);
            free(last_err);
            last_err = xfmt("GET %s failed: curl exit %d", url, exit_status);
            continue;
        }
        bool ok = false;
        size_t body_len = 0;
        char *hdr_data = read_file_limited(hdr_path, 1 << 20, &ok, NULL);
        char *body_data = read_file_limited(body_path, MAX_RESPONSE_BYTES, &ok, &body_len);
        unlink(body_path); unlink(hdr_path);
        free(body_path); free(hdr_path);
        char *ct = NULL;
        parse_headers(hdr_data, &ct, &retry_after);
        free(hdr_data);

        if (code >= 200 && code < 300) {
            if (body != NULL) {
                body->len = 0;
                buf_append(body, body_data, body_len);
            }
            if (content_type) *content_type = ct; else free(ct);
            if (status) *status = code;
            if (err) *err = NULL;
            free(body_data);
            free(last_err);
            return true;
        }

        char *api_err = NULL;
        api_error_message(code, body_data, &api_err);
        free(body_data);
        free(ct);
        if (!retryable_status(code)) {
            if (err) *err = api_err; else free(api_err);
            free(last_err);
            if (status) *status = code;
            return false;
        }
        free(last_err);
        last_err = api_err;
        if (status) *status = code;
    }
    if (err) *err = xfmt("GET %s failed after 4 attempts: %s", url, last_err ? last_err : "unknown error");
    else free(last_err);
    return false;
}

static JVal *movies_http_get_json(HttpClient *hc, const char *url, char **err)
{
    Buffer body = {0};
    char *ct = NULL;
    int status = 0;
    if (!http_fetch(hc, url, "application/json", &body, &ct, &status, err)) {
        free(body.data);
        free(ct);
        return NULL;
    }
    free(ct);
    char *jerr = NULL;
    JVal *root = json_parse(body.data ? body.data : "", body.len, &jerr);
    if (root == NULL) {
        char *snip = body_snippet(body.data);
        if (err) *err = xfmt("decode %s: %s (response: %s)", url, jerr ? jerr : "invalid JSON", snip);
        free(jerr);
        free(snip);
    }
    free(body.data);
    return root;
}

static void stable_sort_movies(MovieWatchVec *v)
{
    for (size_t i = 1; i < v->count; ++i) {
        MovieWatch key = v->items[i];
        size_t j = i;
        while (j > 0 && time_less(key.watched, v->items[j - 1].watched)) {
            v->items[j] = v->items[j - 1];
            j--;
        }
        v->items[j] = key;
    }
}

static void stable_sort_episodes(EpisodeWatchVec *v)
{
    for (size_t i = 1; i < v->count; ++i) {
        EpisodeWatch key = v->items[i];
        size_t j = i;
        while (j > 0 && time_less(key.watched, v->items[j - 1].watched)) {
            v->items[j] = v->items[j - 1];
            j--;
        }
        v->items[j] = key;
    }
}

static void stable_sort_ratings(RatingVec *v)
{
    for (size_t i = 1; i < v->count; ++i) {
        RatingRecord key = v->items[i];
        size_t j = i;
        while (j > 0 && time_less(key.created, v->items[j - 1].created)) {
            v->items[j] = v->items[j - 1];
            j--;
        }
        v->items[j] = key;
    }
}

static void stable_sort_follows(FollowVec *v)
{
    for (size_t i = 1; i < v->count; ++i) {
        FollowRecord key = v->items[i];
        size_t j = i;
        while (j > 0 && time_less(key.created, v->items[j - 1].created)) {
            v->items[j] = v->items[j - 1];
            j--;
        }
        v->items[j] = key;
    }
}

static void stable_sort_lists(ListVec *v)
{
    for (size_t i = 1; i < v->count; ++i) {
        ListRecord key = v->items[i];
        size_t j = i;
        while (j > 0 && time_less(key.created, v->items[j - 1].created)) {
            v->items[j] = v->items[j - 1];
            j--;
        }
        v->items[j] = key;
    }
}

static void stable_sort_list_items(ListItemVec *v)
{
    for (size_t i = 1; i < v->count; ++i) {
        ListItemRecord key = v->items[i];
        size_t j = i;
        while (j > 0 && time_less(key.created, v->items[j - 1].created)) {
            v->items[j] = v->items[j - 1];
            j--;
        }
        v->items[j] = key;
    }
}

static char *lower_dup(const char *s)
{
    char *out = xstrdup(s ? s : "");
    for (char *p = out; *p; ++p) *p = (char)tolower((unsigned char)*p);
    return out;
}

bool fetch_collections(HttpClient *hc, const char *pds, const char *did, int max_records,
                       bool quiet, Fetched *fetched, StringMap *counts, int *skipped,
                       int *estimated, char **err)
{
    (void)skipped;
    (void)estimated;
    size_t collection_count = sizeof(all_collections) / sizeof(all_collections[0]);
    Progress *prog = progress_start("fetch", collection_count, quiet);
    for (size_t ci = 0; ci < collection_count; ++ci) {
        const char *collection = all_collections[ci];
        progress_set(prog, ci, collection);
        AtRepoRecordVec records = {0};
        char *e = NULL;
        if (!atproto_fetch_collection_records(hc, pds, did, collection, quiet, &records, &e)) {
            if (err) *err = xfmt("fetch %s: %s", collection, e ? e : "request failed");
            else free(e);
            atproto_records_free(&records);
            progress_finish(prog, NULL);
            return false;
        }
        atproto_records_sort_rkey_desc(&records);
        size_t record_count = records.count;
        if (max_records > 0 && record_count > (size_t)max_records) record_count = (size_t)max_records;
        map_set_int(counts, collection, (long long)record_count);
        for (size_t i = 0; i < record_count; ++i) {
            const AtRepoRecord *rec = &records.items[i];
            const JVal *v = rec->Value;
            const char *uri = rec->URI ? rec->URI : "";
            if (strcmp(collection, "xyz.opnshelf.movie") == 0) {
                const char *movie_id = j_str(v, "movieId");
                char *tr = trim_dup(movie_id);
                if (v == NULL || v->type != J_OBJECT || tr[0] == '\0') {
                    free(tr);
                    fetched->skipped++;
                    continue;
                }
                free(tr);
                Time created = {0}, watched = {0};
                parse_time_rfc3339(j_str(v, "createdAt"), &created);
                bool ok = parse_time_rfc3339(j_str(v, "watchedAt"), &watched);
                if (!ok) { watched = created; fetched->estimated++; }
                if (!watched.valid) { fetched->skipped++; continue; }
                MovieWatch m = {
                    .uri = xstrdup(uri),
                    .movie_id = clean_space(movie_id),
                    .source = clean_space(j_str(v, "source")),
                    .watched = watched,
                    .created = created,
                };
                VEC_APPEND(fetched->movies, m);
            } else if (strcmp(collection, "xyz.opnshelf.episode") == 0) {
                const char *show_id = j_str(v, "showId");
                char *tr = trim_dup(show_id);
                long long ep = j_int(v, "episodeNumber", 0);
                if (v == NULL || v->type != J_OBJECT || tr[0] == '\0' || ep <= 0) {
                    free(tr); fetched->skipped++; continue;
                }
                free(tr);
                Time created = {0}, watched = {0};
                parse_time_rfc3339(j_str(v, "createdAt"), &created);
                bool ok = parse_time_rfc3339(j_str(v, "watchedAt"), &watched);
                if (!ok) { watched = created; fetched->estimated++; }
                if (!watched.valid) { fetched->skipped++; continue; }
                EpisodeWatch ew = {
                    .uri = xstrdup(uri),
                    .show_id = clean_space(show_id),
                    .source = clean_space(j_str(v, "source")),
                    .season = (int)j_int(v, "seasonNumber", 0),
                    .episode = (int)ep,
                    .watched = watched,
                    .created = created,
                };
                VEC_APPEND(fetched->episodes, ew);
            } else if (strcmp(collection, "xyz.opnshelf.rating") == 0) {
                const char *media_id = j_str(v, "mediaId");
                char *tr = trim_dup(media_id);
                long long rating = j_int(v, "rating", 0);
                if (v == NULL || v->type != J_OBJECT || tr[0] == '\0' || rating < 1 || rating > 10) {
                    free(tr); fetched->skipped++; continue;
                }
                free(tr);
                char *kind = lower_dup(clean_space(j_str(v, "mediaType")));
                if (strcmp(kind, "movie") != 0 && strcmp(kind, "show") != 0 &&
                    strcmp(kind, "season") != 0 && strcmp(kind, "episode") != 0) {
                    free(kind); fetched->skipped++; continue;
                }
                Time created = {0};
                parse_time_rfc3339(j_str(v, "createdAt"), &created);
                if (!created.valid) { free(kind); fetched->skipped++; continue; }
                RatingRecord r = {
                    .uri = xstrdup(uri),
                    .kind = kind,
                    .media_id = clean_space(media_id),
                    .season = (int)j_int(v, "seasonNumber", 0),
                    .episode = (int)j_int(v, "episodeNumber", 0),
                    .rating = (int)rating,
                    .created = created,
                };
                VEC_APPEND(fetched->ratings, r);
            } else if (strcmp(collection, "xyz.opnshelf.follow") == 0) {
                const char *subject = j_str(v, "subjectDid");
                char *tr = trim_dup(subject);
                if (v == NULL || v->type != J_OBJECT || !starts_with(tr, "did:")) {
                    free(tr); fetched->skipped++; continue;
                }
                free(tr);
                Time created = {0};
                parse_time_rfc3339(j_str(v, "createdAt"), &created);
                FollowRecord f = {
                    .uri = xstrdup(uri),
                    .subject_did = clean_space(subject),
                    .handle = xstrdup(""),
                    .created = created,
                };
                VEC_APPEND(fetched->follows, f);
            } else if (strcmp(collection, "xyz.opnshelf.list") == 0) {
                char *name = clean_space(j_str(v, "name"));
                if (v == NULL || v->type != J_OBJECT || name[0] == '\0') {
                    free(name); fetched->skipped++; continue;
                }
                Time created = {0};
                parse_time_rfc3339(j_str(v, "createdAt"), &created);
                ListRecord l = {
                    .uri = xstrdup(uri),
                    .rkey = uri_rkey(uri),
                    .name = name,
                    .slug = clean_space(j_str(v, "slug")),
                    .description = clean_space(j_str(v, "description")),
                    .is_default = j_bool(v, "isDefault", false),
                    .created = created,
                };
                VEC_APPEND(fetched->lists, l);
            } else if (strcmp(collection, "xyz.opnshelf.list.item") == 0) {
                const char *media_id = j_str(v, "mediaId");
                const char *list_rkey = j_str(v, "listRkey");
                char *tm = trim_dup(media_id);
                char *tl = trim_dup(list_rkey);
                if (v == NULL || v->type != J_OBJECT || tm[0] == '\0' || tl[0] == '\0') {
                    free(tm); free(tl); fetched->skipped++; continue;
                }
                free(tm); free(tl);
                char *kind = lower_dup(clean_space(j_str(v, "mediaType")));
                if (strcmp(kind, "movie") != 0 && strcmp(kind, "show") != 0 &&
                    strcmp(kind, "season") != 0 && strcmp(kind, "episode") != 0) {
                    free(kind); fetched->skipped++; continue;
                }
                Time created = {0};
                parse_time_rfc3339(j_str(v, "createdAt"), &created);
                ListItemRecord li = {
                    .uri = xstrdup(uri),
                    .list_rkey = clean_space(list_rkey),
                    .media_id = clean_space(media_id),
                    .kind = kind,
                    .season = (int)j_int(v, "seasonNumber", 0),
                    .episode = (int)j_int(v, "episodeNumber", 0),
                    .created = created,
                };
                VEC_APPEND(fetched->list_items, li);
            } else if (strcmp(collection, "xyz.opnshelf.profile") == 0) {
                if (v == NULL || v->type != J_OBJECT) {
                    fetched->skipped++;
                    continue;
                }
                Time created = {0}, updated = {0};
                parse_time_rfc3339(j_str(v, "createdAt"), &created);
                parse_time_rfc3339(j_str(v, "updatedAt"), &updated);
                char *avatar_cid = xstrdup("");
                char *avatar_mime = xstrdup("");
                const JVal *avatar = j_get(v, "avatar");
                if (avatar != NULL && avatar->type == J_OBJECT) {
                    const JVal *ref = j_get(avatar, "ref");
                    free(avatar_cid);
                    avatar_cid = clean_space(j_str(ref, "$link"));
                    free(avatar_mime);
                    avatar_mime = clean_space(j_str(avatar, "mimeType"));
                }
                ProfileRecord p = {
                    .display_name = clean_space(j_str(v, "displayName")),
                    .avatar_cid = avatar_cid,
                    .avatar_mime = avatar_mime,
                    .avatar_file = xstrdup(""),
                    .avatar_source_url = xstrdup(""),
                    .created_at = created,
                    .updated_at = updated,
                };
                fetched->profile = p;
            }
        }
        atproto_records_free(&records);
        progress_advance(prog, collection);
    }
    progress_finish(prog, NULL);

    if (!quiet) {
        fprintf(stderr, "fetched %zu movies, %zu episodes, %zu ratings, %zu list items, %zu follows, %zu lists\n",
                fetched->movies.count, fetched->episodes.count, fetched->ratings.count,
                fetched->list_items.count, fetched->follows.count, fetched->lists.count);
    }

    stable_sort_list_items(&fetched->list_items);
    stable_sort_movies(&fetched->movies);
    stable_sort_episodes(&fetched->episodes);
    stable_sort_ratings(&fetched->ratings);
    stable_sort_follows(&fetched->follows);
    stable_sort_lists(&fetched->lists);
    return true;
}

void merge_fetched(DataCache *cache, Fetched *fetched)
{
    cache->version = 1;
    cache->movies = fetched->movies;
    cache->episodes = fetched->episodes;
    cache->ratings = fetched->ratings;
    cache->follows = fetched->follows;
    cache->lists = fetched->lists;
    cache->list_items = fetched->list_items;
    if (fetched->profile.display_name[0] != '\0' || fetched->profile.created_at.valid) {
        ProfileRecord old = cache->profile;
        cache->profile = fetched->profile;
        cache->profile.avatar_file = old.avatar_file;
        cache->profile.avatar_source_url = old.avatar_source_url;
        cache->profile.avatar_missing = old.avatar_missing;
        cache->profile.avatar_checked_at = old.avatar_checked_at;
    }
}

// ---------------------------------------------------------------------------
// Metadata enrichment and artwork
// ---------------------------------------------------------------------------

static bool write_file_atomic(const char *path, const char *data, size_t len, const char **err_out)
{
    char *dir = path_dir(path);
    if (!mkdir_p(dir)) {
        if (err_out) *err_out = xstrdup(strerror(errno));
        free(dir);
        return false;
    }
    char *tmpl = path_join(dir, ".moviesStats-XXXXXX");
    int fd = mkstemp(tmpl);
    if (fd < 0) {
        if (err_out) *err_out = xstrdup(strerror(errno));
        free(dir); free(tmpl);
        return false;
    }
    bool ok = true;
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, data + written, len - written);
        if (n < 0) { ok = false; break; }
        written += (size_t)n;
    }
    if (ok && fchmod(fd, 0644) != 0) ok = false;
    close(fd);
    if (ok && rename(tmpl, path) != 0) ok = false;
    if (!ok) {
        if (err_out) *err_out = xstrdup(strerror(errno));
        unlink(tmpl);
    }
    free(dir);
    free(tmpl);
    return ok;
}

static bool should_fetch(Time checked_at, bool missing, bool refresh)
{
    if (refresh) return true;
    if (!checked_at.valid) return true;
    if (!missing) return false;
    time_t now = time(NULL);
    double diff = difftime(now, (time_t)checked_at.sec);
    return diff > 7.0 * 24.0 * 3600.0;
}

static void add_credit_people(const JVal *credits, PersonVec *people)
{
    if (credits == NULL) return;
    StringMap seen = {0};
    const JVal *cast = j_get(credits, "cast");
    const JVal *crew = j_get(credits, "crew");
    for (int pass = 0; pass < 2; ++pass) {
        const JVal *arr = pass == 0 ? cast : crew;
        size_t n = j_len(arr);
        for (size_t i = 0; i < n; ++i) {
            const JVal *c = j_at(arr, i);
            long long id = j_int(c, "id", 0);
            if (id == 0) continue;
            char *name = clean_space(j_str(c, "name"));
            if (name[0] == '\0') { free(name); continue; }
            if (pass == 1) {
                char *job = lower_dup(clean_space(j_str(c, "job")));
                bool ok = strcmp(job, "director") == 0 || strcmp(job, "creator") == 0;
                free(job);
                if (!ok) { free(name); continue; }
            }
            char *idstr = xfmt("%lld", id);
            if (map_has(&seen, idstr)) { free(idstr); free(name); continue; }
            map_set(&seen, idstr, (void *)1);
            PersonMeta p = {
                .id = idstr,
                .name = name,
                .profile_path = clean_space(j_str(c, "profile_path")),
            };
            VEC_APPEND(*people, p);
        }
    }
}

static MovieMeta *fetch_movie_meta(HttpClient *hc, const char *api, const char *id, char **err)
{
    char *esc = url_path_escape(id);
    char *url = xfmt("%s/movies/tmdb/%s", api, esc);
    free(esc);
    JVal *out = movies_http_get_json(hc, url, err);
    free(url);
    if (out == NULL) return NULL;
    MovieMeta *m = xcalloc(1, sizeof(MovieMeta));
    m->id = xstrdup(id);
    m->title = clean_space(j_str(out, "title"));
    m->original_title = clean_space(j_str(out, "original_title"));
    m->release_date = clean_space(j_str(out, "release_date"));
    m->runtime = j_num(out, "runtime", 0);
    m->poster_path = clean_space(j_str(out, "poster_path"));
    m->backdrop_path = clean_space(j_str(out, "backdrop_path"));
    m->vote_average = j_num(out, "vote_average", 0);
    m->overview = clean_space(j_str(out, "overview"));
    m->credits_checked_at = (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
    add_credit_people(j_get(out, "credits"), &m->people);
    const JVal *genres = j_get(out, "genres");
    for (size_t i = 0; i < j_len(genres); ++i) {
        char *g = clean_space(j_str(j_at(genres, i), "name"));
        if (g[0]) VEC_APPEND(m->genres, g);
        else free(g);
    }
    if (m->title[0] == '\0') {
        free(m->title);
        m->title = xfmt("Movie %s", id);
    }
    return m;
}

static ShowMeta *fetch_show_meta(HttpClient *hc, const char *api, const char *id, char **err)
{
    char *esc = url_path_escape(id);
    char *url = xfmt("%s/shows/tmdb/%s", api, esc);
    free(esc);
    JVal *out = movies_http_get_json(hc, url, err);
    free(url);
    if (out == NULL) return NULL;
    ShowMeta *m = xcalloc(1, sizeof(ShowMeta));
    m->id = xstrdup(id);
    m->name = clean_space(j_str(out, "name"));
    m->original_name = clean_space(j_str(out, "original_name"));
    m->first_air_date = clean_space(j_str(out, "first_air_date"));
    m->poster_path = clean_space(j_str(out, "poster_path"));
    m->backdrop_path = clean_space(j_str(out, "backdrop_path"));
    m->vote_average = j_num(out, "vote_average", 0);
    m->overview = clean_space(j_str(out, "overview"));
    m->number_of_seasons = (int)j_int(out, "number_of_seasons", 0);
    m->number_of_episodes = (int)j_int(out, "number_of_episodes", 0);
    m->credits_checked_at = (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
    const JVal *ert = j_get(out, "episode_run_time");
    if (j_len(ert) > 0) m->episode_runtime = j_number_value(j_at(ert, 0));
    add_credit_people(j_get(out, "credits"), &m->people);
    const JVal *genres = j_get(out, "genres");
    for (size_t i = 0; i < j_len(genres); ++i) {
        char *g = clean_space(j_str(j_at(genres, i), "name"));
        if (g[0]) VEC_APPEND(m->genres, g);
        else free(g);
    }
    if (m->name[0] == '\0') {
        free(m->name);
        m->name = xfmt("Show %s", id);
    }
    return m;
}

static bool fetch_season(HttpClient *hc, const char *api, DataCache *cache,
                         const char *show_id, int season, bool refresh)
{
    char *esc = url_path_escape(show_id);
    char *url = xfmt("%s/shows/tmdb/%s/season/%d", api, esc, season);
    free(esc);
    char *e = NULL;
    JVal *out = movies_http_get_json(hc, url, &e);
    free(url);
    if (out == NULL) { free(e); return false; }
    Time now = { .sec = time(NULL), .nsec = 0, .valid = true };
    const JVal *episodes = j_get(out, "episodes");
    for (size_t i = 0; i < j_len(episodes); ++i) {
        const JVal *ep = j_at(episodes, i);
        int epnum = (int)j_int(ep, "episode_number", 0);
        if (epnum <= 0) continue;
        char *key = xfmt("%s/%d/%d", show_id, season, epnum);
        EpisodeMeta *meta = map_get(&cache->episode_meta, key);
        if (meta == NULL) {
            meta = xcalloc(1, sizeof(EpisodeMeta));
            meta->key = xstrdup(key);
            meta->show_id = xstrdup(show_id);
            meta->season = season;
            meta->episode = epnum;
            map_set(&cache->episode_meta, key, meta);
        }
        if (!refresh && meta->meta_checked_at.valid && !meta->meta_missing) {
            free(key);
            continue;
        }
        free(meta->name); meta->name = clean_space(j_str(ep, "name"));
        free(meta->overview); meta->overview = clean_space(j_str(ep, "overview"));
        free(meta->air_date); meta->air_date = clean_space(j_str(ep, "air_date"));
        meta->runtime = j_num(ep, "runtime", 0);
        free(meta->still_path); meta->still_path = clean_space(j_str(ep, "still_path"));
        meta->vote_average = j_num(ep, "vote_average", 0);
        meta->meta_checked_at = now;
        meta->meta_missing = false;
        free(key);
    }
    return true;
}

static bool download_artwork_named(HttpClient *hc, EnrichOptions *opts, const char *key,
                                   const char *raw_url, const char *ext,
                                   char **out_file, char **out_src, char **err)
{
    if (out_src) *out_src = xstrdup(raw_url);
    if (out_file) *out_file = xstrdup("");
    if (!opts->artwork) return true;
    const char *parts[1] = { key };
    char *hash = cache_key(parts, 1);
    char *file = xfmt("%s%s", hash, ext ? ext : ".jpg");
    free(hash);
    char *dest = path_join(opts->art_dir, file);
    struct stat st;
    if (stat(dest, &st) == 0 && st.st_size > 0) {
        free(dest);
        if (out_file) { free(*out_file); *out_file = file; } else free(file);
        return true;
    }
    free(dest);

    Buffer body = {0};
    char *ct = NULL;
    int status = 0;
    char *e = NULL;
    if (!http_fetch(hc, raw_url, "image/*,*/*;q=0.8", &body, &ct, &status, &e)) {
        if (err) *err = e ? e : xstrdup("download failed");
        else free(e);
        free(ct); free(body.data); free(file);
        return false;
    }
    if (body.len < 512) {
        if (err) *err = xfmt("image too small (%zu bytes)", body.len);
        free(ct); free(body.data); free(file);
        return false;
    }
    if (ct != NULL && ct[0] != '\0' && !starts_with(ct, "image/") &&
        !starts_with(ct, "application/octet-stream")) {
        if (err) *err = xfmt("unexpected content type \"%s\"", ct);
        free(ct); free(body.data); free(file);
        return false;
    }
    free(ct);
    if (!mkdir_p(opts->art_dir)) {
        if (err) *err = xstrdup(strerror(errno));
        free(body.data); free(file);
        return false;
    }
    dest = path_join(opts->art_dir, file);
    const char *werr = NULL;
    bool ok = write_file_atomic(dest, body.data ? body.data : "", body.len, &werr);
    free(dest);
    free(body.data);
    if (!ok) {
        if (err) *err = xstrdup(werr ? werr : "write failed");
        free(file);
        return false;
    }
    if (out_file) { free(*out_file); *out_file = file; } else free(file);
    return true;
}

static bool enrich_profile(HttpClient *hc, DataCache *cache, EnrichOptions *opts)
{
    ProfileRecord *p = &cache->profile;
    char *cid = trim_dup(p->avatar_cid);
    char *pds = trim_dup(cache->meta.pds);
    if (cid[0] == '\0' || pds[0] == '\0') {
        free(cid); free(pds);
        return true;
    }
    free(cid);
    if (!should_fetch(p->avatar_checked_at, p->avatar_missing, opts->art_retry || opts->refresh)) {
        free(pds);
        return true;
    }
    size_t pn = strlen(pds);
    while (pn > 0 && pds[pn - 1] == '/') pds[--pn] = '\0';
    char *did_e = url_query_escape(cache->meta.did);
    char *cid_e = url_query_escape(p->avatar_cid);
    char *blob_url = xfmt("%s/xrpc/com.atproto.sync.getBlob?did=%s&cid=%s", pds, did_e, cid_e);
    free(pds); free(did_e); free(cid_e);
    char *ext = extension_for_mime(p->avatar_mime);
    char *key = xfmt("avatar-%s", cache->meta.did);
    char *file = NULL, *src = NULL, *e = NULL;
    bool ok = download_artwork_named(hc, opts, key, blob_url, ext, &file, &src, &e);
    free(key); free(ext); free(src); free(e);
    p->avatar_checked_at = (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
    if (!ok) {
        free(file);
        p->avatar_missing = true;
        free(blob_url);
        return false;
    }
    free(p->avatar_file);
    p->avatar_file = file ? file : xstrdup("");
    free(p->avatar_source_url);
    p->avatar_source_url = blob_url;
    p->avatar_missing = false;
    return true;
}

bool enrich_cache(HttpClient *hc, DataCache *cache, EnrichOptions *opts, char **err)
{
    if (opts->api == NULL || opts->api[0] == '\0') return true;
    if (opts->artwork) {
        if (!mkdir_p(opts->art_dir)) opts->artwork = false;
    }
    opts->prefix = artwork_prefix(opts->out_dir, opts->art_dir);
    free(cache->meta.art_prefix);
    cache->meta.art_prefix = xstrdup(opts->prefix);

    StringMap movie_ids = {0};
    StringMap show_ids = {0};
    StringMap season_keys = {0};
    for (size_t i = 0; i < cache->movies.count; ++i) map_set(&movie_ids, cache->movies.items[i].movie_id, (void *)1);
    for (size_t i = 0; i < cache->episodes.count; ++i) {
        EpisodeWatch *e = &cache->episodes.items[i];
        map_set(&show_ids, e->show_id, (void *)1);
        char *sk = xfmt("%s/%d", e->show_id, e->season);
        map_set(&season_keys, sk, (void *)1);
        free(sk);
    }
    for (size_t i = 0; i < cache->ratings.count; ++i) {
        RatingRecord *r = &cache->ratings.items[i];
        if (strcmp(r->kind, "movie") == 0) {
            map_set(&movie_ids, r->media_id, (void *)1);
        } else if (strcmp(r->kind, "show") == 0) {
            map_set(&show_ids, r->media_id, (void *)1);
        } else if (strcmp(r->kind, "season") == 0) {
            map_set(&show_ids, r->media_id, (void *)1);
            if (r->season > 0) {
                char *sk = xfmt("%s/%d", r->media_id, r->season);
                map_set(&season_keys, sk, (void *)1);
                free(sk);
            }
        } else if (strcmp(r->kind, "episode") == 0) {
            map_set(&show_ids, r->media_id, (void *)1);
            if (r->season > 0 && r->episode > 0) {
                char *sk = xfmt("%s/%d", r->media_id, r->season);
                map_set(&season_keys, sk, (void *)1);
                free(sk);
            }
        }
    }
    for (size_t i = 0; i < cache->list_items.count; ++i) {
        ListItemRecord *li = &cache->list_items.items[i];
        if (strcmp(li->kind, "movie") == 0) {
            map_set(&movie_ids, li->media_id, (void *)1);
        } else if (strcmp(li->kind, "show") == 0 || strcmp(li->kind, "season") == 0 ||
                   strcmp(li->kind, "episode") == 0) {
            map_set(&show_ids, li->media_id, (void *)1);
        }
    }

    size_t movie_n = 0, show_n = 0, season_n = 0;
    char **movie_keys = map_sorted_keys(&movie_ids, &movie_n);
    char **show_keys = map_sorted_keys(&show_ids, &show_n);
    char **season_list = map_sorted_keys(&season_keys, &season_n);
    size_t total = movie_n + show_n + season_n;
    int failures = 0;
    Progress *prog = progress_start("metadata", total, opts->quiet);

#define PROGRESS(label) progress_advance(prog, label)

    for (size_t i = 0; i < movie_n; ++i) {
        const char *id = movie_keys[i];
        MovieMeta *meta = map_get(&cache->movie_meta, id);
        if (meta == NULL) {
            meta = xcalloc(1, sizeof(MovieMeta));
            meta->id = xstrdup(id);
            map_set(&cache->movie_meta, id, meta);
        }
        if (should_fetch(meta->meta_checked_at, meta->meta_missing, opts->refresh) ||
            (!meta->credits_checked_at.valid && !meta->meta_missing)) {
            char *e = NULL;
            MovieMeta *fetched = fetch_movie_meta(hc, opts->api, id, &e);
            if (fetched == NULL) {
                meta->meta_missing = true;
                failures++;
                free(e);
            } else {
                fetched->poster_file = meta->poster_file;
                fetched->poster_source_url = meta->poster_source_url;
                fetched->poster_checked_at = meta->poster_checked_at;
                fetched->poster_missing = meta->poster_missing;
                *meta = *fetched;
            }
            meta->meta_checked_at = (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
        }
        char *poster_path = trim_dup(meta->poster_path);
        if (opts->artwork && should_fetch(meta->poster_checked_at, meta->poster_missing, opts->art_retry || opts->refresh) &&
            poster_path[0] != '\0') {
            char *key = xfmt("movie-%s", id);
            char *raw = xfmt("%s%s", TMDB_IMAGE_BASE, meta->poster_path);
            char *ext = extension_for_url(raw);
            char *file = NULL, *src = NULL, *e = NULL;
            bool ok = download_artwork_named(hc, opts, key, raw, ext, &file, &src, &e);
            free(key); free(raw); free(ext); free(e);
            if (!ok) {
                free(file); free(src);
                meta->poster_missing = true;
            } else {
                free(meta->poster_file); meta->poster_file = file ? file : xstrdup("");
                free(meta->poster_source_url); meta->poster_source_url = src ? src : xstrdup("");
                meta->poster_missing = false;
            }
            meta->poster_checked_at = (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
        }
        free(poster_path);
        char *label = xfmt("movie %s", id);
        PROGRESS(label);
        free(label);
    }

    for (size_t i = 0; i < show_n; ++i) {
        const char *id = show_keys[i];
        ShowMeta *meta = map_get(&cache->show_meta, id);
        if (meta == NULL) {
            meta = xcalloc(1, sizeof(ShowMeta));
            meta->id = xstrdup(id);
            map_set(&cache->show_meta, id, meta);
        }
        if (should_fetch(meta->meta_checked_at, meta->meta_missing, opts->refresh) ||
            (!meta->credits_checked_at.valid && !meta->meta_missing)) {
            char *e = NULL;
            ShowMeta *fetched = fetch_show_meta(hc, opts->api, id, &e);
            if (fetched == NULL) {
                meta->meta_missing = true;
                failures++;
                free(e);
            } else {
                fetched->poster_file = meta->poster_file;
                fetched->poster_source_url = meta->poster_source_url;
                fetched->poster_checked_at = meta->poster_checked_at;
                fetched->poster_missing = meta->poster_missing;
                *meta = *fetched;
            }
            meta->meta_checked_at = (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
        }
        char *poster_path = trim_dup(meta->poster_path);
        if (opts->artwork && should_fetch(meta->poster_checked_at, meta->poster_missing, opts->art_retry || opts->refresh) &&
            poster_path[0] != '\0') {
            char *key = xfmt("show-%s", id);
            char *raw = xfmt("%s%s", TMDB_IMAGE_BASE, meta->poster_path);
            char *ext = extension_for_url(raw);
            char *file = NULL, *src = NULL, *e = NULL;
            bool ok = download_artwork_named(hc, opts, key, raw, ext, &file, &src, &e);
            free(key); free(raw); free(ext); free(e);
            if (!ok) {
                free(file); free(src);
                meta->poster_missing = true;
            } else {
                free(meta->poster_file); meta->poster_file = file ? file : xstrdup("");
                free(meta->poster_source_url); meta->poster_source_url = src ? src : xstrdup("");
                meta->poster_missing = false;
            }
            meta->poster_checked_at = (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
        }
        free(poster_path);
        char *label = xfmt("show %s", id);
        PROGRESS(label);
        free(label);
    }

    for (size_t i = 0; i < season_n; ++i) {
        const char *key = season_list[i];
        const char *slash = strrchr(key, '/');
        if (slash == NULL || slash == key) { progress_advance(prog, "season"); continue; }
        char *show_id = xstrndup(key, (size_t)(slash - key));
        char *num_str = xstrdup(slash + 1);
        char *endp = NULL;
        long season = strtol(num_str, &endp, 10);
        if (endp == num_str || *endp != '\0') {
            free(show_id); free(num_str);
            progress_advance(prog, "season");
            continue;
        }
        free(num_str);
        Time *checked = map_get(&cache->season_checked, key);
        if (!opts->refresh && checked != NULL && checked->valid) {
            free(show_id);
            progress_advance(prog, "cached season");
            continue;
        }
        bool ok = fetch_season(hc, opts->api, cache, show_id, (int)season, opts->refresh);
        if (ok) {
            if (checked == NULL) {
                checked = xcalloc(1, sizeof(Time));
                map_set(&cache->season_checked, key, checked);
            }
            *checked = (Time){ .sec = time(NULL), .nsec = 0, .valid = true };
        } else {
            failures++;
        }
        char *label = xfmt("show %s season %ld", show_id, season);
        PROGRESS(label);
        free(label);
        free(show_id);
    }
    progress_finish(prog, NULL);

    if (!enrich_profile(hc, cache, opts)) failures++;
    for (size_t i = 0; i < cache->follows.count; ++i) {
        FollowRecord *f = &cache->follows.items[i];
        char *trimmed = trim_dup(f->handle);
        if (trimmed[0] == '\0') {
            free(f->handle);
            f->handle = atproto_handle_for_did(hc, f->subject_did);
        }
        free(trimmed);
    }
    stable_sort_follows(&cache->follows);

    free(movie_keys);
    free(show_keys);
    free(season_list);
#undef PROGRESS
    if (failures > 0) {
        if (err) *err = xfmt("%d metadata lookups failed", failures);
        return false;
    }
    return true;
}

static void download_artist_photo(HttpClient *hc, ArtistCard *artist, EnrichOptions *opts)
{
    char *profile_path = trim_dup(artist->profile_path);
    if (profile_path[0] == '\0') { free(profile_path); return; }
    char *key = xfmt("person-%s", artist->id);
    char *ext = extension_for_url(profile_path);
    const char *parts[1] = { key };
    char *hash = cache_key(parts, 1);
    char *file = xfmt("%s%s", hash, ext);
    free(hash);
    char *dest = path_join(opts->art_dir, file);
    struct stat st;
    if (stat(dest, &st) == 0 && st.st_size > 0) {
        free(artist->photo);
        artist->photo = art_url(opts->prefix, file);
        free(dest); free(file); free(key); free(ext); free(profile_path);
        return;
    }
    free(dest);
    if (!opts->artwork) {
        free(file); free(key); free(ext); free(profile_path);
        return;
    }
    char *raw = xfmt("%s%s", TMDB_IMAGE_BASE, profile_path);
    char *out_file = NULL, *out_src = NULL, *e = NULL;
    EnrichOptions local = *opts;
    local.artwork = true;
    bool ok = download_artwork_named(hc, &local, key, raw, ext, &out_file, &out_src, &e);
    free(raw); free(out_src); free(e);
    if (ok && out_file && out_file[0]) {
        free(artist->photo);
        artist->photo = art_url(opts->prefix, out_file);
    }
    free(out_file); free(file); free(key); free(ext); free(profile_path);
}

void attach_artist_photos(HttpClient *hc, PageData *page, const char *prefix,
                          const char *art_dir, bool download)
{
    EnrichOptions opts = {0};
    opts.artwork = download;
    opts.art_dir = (char *)art_dir;
    opts.prefix = (char *)prefix;
    for (size_t i = 0; i < page->top_artists.count; ++i) {
        ArtistCard *artist = &page->top_artists.items[i];
        char *profile_path = trim_dup(artist->profile_path);
        if (profile_path[0] == '\0') { free(profile_path); continue; }
        free(profile_path);
        download_artist_photo(hc, artist, &opts);
    }
}
