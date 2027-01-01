#include "atproto.h"
#include <unistd.h>

/* ---------------- AT Protocol paths and identity ---------------- */

static char *atproto_xrpc_url(const char *pds, const char *method)
{
    char *base = trim_right_slashes(pds ? pds : "");
    char *url = xfmt("%s/xrpc/%s", base, method ? method : "");
    free(base);
    return url;
}

void musicStats_parse_at_uri(const char *raw, char **repo, char **collection, char **err)
{
    *repo = NULL; *collection = NULL;
    char *t = trim_dup(raw ? raw : "");
    if (!starts_with(t, "at://")) {
        if (err) *err = xfmt("invalid AT-URI '%s': must start with at://", t);
        free(t);
        return;
    }
    const char *rest = t + 5;
    const char *slash = strchr(rest, '/');
    if (!slash) {
        if (err) *err = xfmt("invalid AT-URI '%s': expected at://repo/collection", t);
        free(t);
        return;
    }
    char *r = xstrndup(rest, (size_t)(slash - rest));
    char *rt = trim_dup(r); free(r);
    const char *rest2 = slash + 1;
    const char *slash2 = strchr(rest2, '/');
    char *c = slash2 ? xstrndup(rest2, (size_t)(slash2 - rest2)) : xstrdup(rest2);
    char *ct = trim_dup(c); free(c);
    if (!*rt || !*ct) {
        if (err) *err = xfmt("invalid AT-URI '%s': expected at://repo/collection", t);
        free(t); free(rt); free(ct);
        return;
    }
    *repo = rt; *collection = ct;
    free(t);
}

static bool resolve_handle(MusicStatsHttp *hc, const char *handle, char **did, char **err)
{
    const char *bases[2] = {
        "https://public.api.bsky.app/xrpc/com.atproto.identity.resolveHandle",
        "https://bsky.social/xrpc/com.atproto.identity.resolveHandle"
    };
    char *last = NULL;
    for (int i = 0; i < 2; ++i) {
        char *q = url_query_escape(handle);
        char *u = xfmt("%s?handle=%s", bases[i], q);
        free(q);
        JVal *root = NULL;
        char *e = NULL;
        if (!musicStats_get_json(hc, u, NULL, NULL, &root, &e)) { free(u); free(last); last = e; continue; }
        const char *d = j_str(root, "did");
        if (starts_with(d, "did:")) { *did = xstrdup(d); musicStats_json_free(root); free(u); free(last); return true; }
        free(last);
        last = xfmt("unexpected DID '%s'", d);
        musicStats_json_free(root);
        free(u);
    }
    if (err) *err = xfmt("resolve handle '%s': %s", handle, last ? last : "unknown error");
    free(last);
    return false;
}

static bool fetch_did_document(MusicStatsHttp *hc, const char *did, JVal **out, char **err)
{
    char *u = NULL;
    if (starts_with(did, "did:plc:")) {
        char *esc = url_path_escape(did);
        u = xfmt("https://plc.directory/%s", esc);
        free(esc);
    } else if (starts_with(did, "did:web:")) {
        const char *host = did + 8;
        if (!*host || strpbrk(host, "/?#")) {
            if (err) *err = xfmt("unsupported did:web identifier '%s'", did);
            return false;
        }
        u = xfmt("https://%s/.well-known/did.json", host);
    } else {
        if (err) *err = xfmt("unsupported DID method in '%s'", did);
        return false;
    }
    char *e = NULL;
    bool ok = musicStats_get_json(hc, u, NULL, NULL, out, &e);
    free(u);
    if (!ok) { if (err) *err = e; else free(e); return false; }
    return true;
}

static char *find_pds(const JVal *doc)
{
    const JVal *services = j_get(doc, "service");
    for (size_t i = 0; i < j_len(services); ++i) {
        const JVal *svc = j_at(services, i);
        const char *id = j_str(svc, "id");
        const char *type = j_str(svc, "type");
        const char *endpoint = j_str(svc, "serviceEndpoint");
        if ((ends_with(id, "#atproto_pds") || strcmp(type, "AtprotoPersonalDataServer") == 0) && endpoint[0]) {
            return xstrdup(endpoint);
        }
    }
    return xstrdup("");
}

bool musicStats_resolve_identity(MusicStatsHttp *hc, const char *repo, const char *pds_override,
                           char **did_out, char **handle_out, char **pds_out, char **err)
{
    char *repo_trim = trim_dup(repo ? repo : "");
    char *r = repo_trim[0] == '@' ? xstrdup(repo_trim + 1) : xstrdup(repo_trim);
    free(repo_trim);
    if (!*r) { free(r); if (err) *err = xstrdup("empty repo"); return false; }
    char *pds_ov = trim_right_slashes(pds_override ? pds_override : "");
    char *did = NULL, *handle = xstrdup("");
    if (starts_with(r, "did:")) {
        did = xstrdup(r);
    } else {
        free(handle); handle = xstrdup(r);
        char *e = NULL;
        if (!resolve_handle(hc, handle, &did, &e)) { free(r); free(handle); free(pds_ov); if (err) *err = e; else free(e); return false; }
    }
    free(r);
    JVal *doc = NULL;
    char *doc_err = NULL;
    if (!fetch_did_document(hc, did, &doc, &doc_err)) {
        if (!*pds_ov) {
            if (err) *err = xfmt("resolve DID document for %s: %s", did, doc_err ? doc_err : "error");
            free(did); free(handle); free(pds_ov); free(doc_err);
            return false;
        }
        if (did_out) *did_out = did; else free(did);
        if (handle_out) *handle_out = handle; else free(handle);
        if (pds_out) *pds_out = pds_ov; else free(pds_ov);
        free(doc_err);
        return true;
    }
    if (!*handle) {
        const JVal *aka = j_get(doc, "alsoKnownAs");
        for (size_t i = 0; i < j_len(aka); ++i) {
            const char *s = j_string_value(j_at(aka, i));
            if (s && starts_with(s, "at://")) { free(handle); handle = xstrdup(s + 5); break; }
        }
    }
    char *pds = *pds_ov ? xstrdup(pds_ov) : find_pds(doc);
    musicStats_json_free(doc);
    if (!*pds) {
        if (err) *err = xfmt("DID document for %s has no atproto PDS service", did);
        free(did); free(handle); free(pds); free(pds_ov); free(doc_err);
        return false;
    }
    char *clean_pds = trim_right_slashes(pds);
    free(pds);
    free(pds_ov);
    free(doc_err);
    if (did_out) *did_out = did; else free(did);
    if (handle_out) *handle_out = handle; else free(handle);
    if (pds_out) *pds_out = clean_pds; else free(clean_pds);
    return true;
}

char *atproto_handle_for_did(MusicStatsHttp *hc, const char *did)
{
    JVal *doc = NULL;
    char *e = NULL;
    if (!fetch_did_document(hc, did, &doc, &e)) { free(e); return xstrdup(""); }
    const JVal *aka = j_get(doc, "alsoKnownAs");
    char *out = xstrdup("");
    for (size_t i = 0; i < j_len(aka); ++i) {
        const char *s = j_string_value(j_at(aka, i));
        if (s && starts_with(s, "at://")) { free(out); out = xstrdup(s + 5); break; }
    }
    musicStats_json_free(doc);
    return out;
}

/* ---------------- sessions and authenticated calls ---------------- */

void at_session_free(AtSession *sess)
{
    if (!sess) return;
    free(sess->AccessJwt);
    free(sess->RefreshJwt);
    free(sess->Handle);
    free(sess->DID);
    memset(sess, 0, sizeof(*sess));
}

static void free_headers(StringMap *headers)
{
    for (size_t i = 0; i < headers->cap; ++i) {
        if (!headers->entries[i].key) continue;
        free(headers->entries[i].key);
        free(headers->entries[i].val);
    }
    free(headers->entries);
    memset(headers, 0, sizeof(*headers));
}

static JVal *post_for_json(MusicStatsHttp *hc, const char *url, const char *body,
                           const StringMap *headers, char **err)
{
    Buffer resp = {0};
    char *e = NULL;
    bool ok = musicStats_http_post(hc, url, body, headers, &resp, NULL, NULL, false, &e);
    if (!ok) {
        free(resp.data);
        if (err) *err = e ? e : xstrdup("request failed");
        else free(e);
        return NULL;
    }
    char *jerr = NULL;
    JVal *root = json_parse(resp.data ? resp.data : "", resp.len, &jerr);
    free(resp.data);
    if (!root) {
        if (err) *err = xfmt("decode response: %s", jerr ? jerr : "parse error");
        free(jerr);
        return NULL;
    }
    free(jerr);
    return root;
}

bool atproto_create_session(MusicStatsHttp *hc, const char *pds, const char *handle,
                            const char *password, AtSession *sess, char **err)
{
    char *endpoint = atproto_xrpc_url(pds, "com.atproto.server.createSession");
    Buffer body = {0};
    buf_cstr(&body, "{\"identifier\":");
    t_json_write_string(&body, handle);
    buf_cstr(&body, ",\"password\":");
    t_json_write_string(&body, password);
    buf_char(&body, '}');
    JVal *root = post_for_json(hc, endpoint, body.data, NULL, err);
    free(body.data);
    free(endpoint);
    if (!root) return false;
    at_session_free(sess);
    sess->AccessJwt = xstrdup(j_str(root, "accessJwt"));
    sess->RefreshJwt = xstrdup(j_str(root, "refreshJwt"));
    sess->Handle = xstrdup(j_str(root, "handle"));
    sess->DID = xstrdup(j_str(root, "did"));
    musicStats_json_free(root);
    if (!*sess->AccessJwt || !*sess->RefreshJwt) {
        if (err) *err = xstrdup("PDS returned no session tokens");
        at_session_free(sess);
        return false;
    }
    return true;
}

static bool atproto_refresh_session(MusicStatsHttp *hc, const char *pds, AtSession *sess, char **err)
{
    char *endpoint = atproto_xrpc_url(pds, "com.atproto.server.refreshSession");
    StringMap headers = {0};
    map_set_owned(&headers, "Authorization", xfmt("Bearer %s", sess->RefreshJwt ? sess->RefreshJwt : ""));
    JVal *root = post_for_json(hc, endpoint, NULL, &headers, err);
    free_headers(&headers);
    free(endpoint);
    if (!root) return false;
    const char *aj = j_str(root, "accessJwt");
    if (!*aj) { musicStats_json_free(root); if (err) *err = xstrdup("PDS returned no access token while refreshing session"); return false; }
    free(sess->AccessJwt); sess->AccessJwt = xstrdup(aj);
    const char *rj = j_str(root, "refreshJwt");
    if (*rj) { free(sess->RefreshJwt); sess->RefreshJwt = xstrdup(rj); }
    const char *hd = j_str(root, "handle");
    if (*hd) { free(sess->Handle); sess->Handle = xstrdup(hd); }
    const char *dd = j_str(root, "did");
    if (*dd) { free(sess->DID); sess->DID = xstrdup(dd); }
    musicStats_json_free(root);
    return true;
}

bool atproto_post_authed(MusicStatsHttp *hc, const char *pds, AtSession *sess,
                         const char *method, const char *body_json, char **err)
{
    char *url = atproto_xrpc_url(pds, method);
    char *last_err = NULL;
    for (int attempt = 0; attempt < 2; ++attempt) {
        StringMap headers = {0};
        map_set_owned(&headers, "Authorization", xfmt("Bearer %s", sess->AccessJwt ? sess->AccessJwt : ""));
        Buffer resp = {0};
        int status = 0;
        char *e = NULL;
        bool ok = musicStats_http_post(hc, url, body_json, &headers, &resp, &status, NULL, false, &e);
        free(resp.data);
        free_headers(&headers);
        if (ok) { free(url); free(last_err); return true; }
        free(last_err);
        last_err = e;
        if (status == 401 && attempt == 0) {
            char *rerr = NULL;
            if (!atproto_refresh_session(hc, pds, sess, &rerr)) {
                if (err) *err = xfmt("refresh session: %s", rerr ? rerr : "failed");
                free(rerr);
                free(last_err);
                free(url);
                return false;
            }
            continue;
        }
        break;
    }
    if (err) *err = last_err ? last_err : xstrdup("request failed");
    else free(last_err);
    free(url);
    return false;
}

/* ---------------- DAG-CBOR and CAR repo exports ---------------- */

typedef enum {
    CBOR_UINT,
    CBOR_NINT,
    CBOR_BYTES,
    CBOR_TEXT,
    CBOR_ARRAY,
    CBOR_MAP,
    CBOR_BOOL,
    CBOR_NULL,
    CBOR_FLOAT,
    CBOR_CID
} CborKind;

typedef struct CborVal CborVal;
typedef struct {
    CborVal *key;
    CborVal *value;
} CborPair;

struct CborVal {
    CborKind kind;
    bool boolean;
    uint64_t uint_value;
    double number;
    char *data;
    size_t data_len;
    CborVal **items;
    size_t item_count;
    CborPair *pairs;
    size_t pair_count;
};

static CborVal *cbor_new(CborKind kind)
{
    CborVal *v = xcalloc(1, sizeof(*v));
    v->kind = kind;
    return v;
}

static void cbor_free(CborVal *v)
{
    if (!v) return;
    if (v->kind == CBOR_BYTES || v->kind == CBOR_TEXT || v->kind == CBOR_CID) free(v->data);
    if (v->kind == CBOR_ARRAY) {
        for (size_t i = 0; i < v->item_count; ++i) cbor_free(v->items[i]);
        free(v->items);
    }
    if (v->kind == CBOR_MAP) {
        for (size_t i = 0; i < v->pair_count; ++i) {
            cbor_free(v->pairs[i].key);
            cbor_free(v->pairs[i].value);
        }
        free(v->pairs);
    }
    free(v);
}

static void cbor_fail(char **err, const char *msg)
{
    if (err && !*err) *err = xstrdup(msg);
}

static bool cbor_read_arg(const unsigned char *buf, size_t end, size_t *pos,
                          unsigned ai, uint64_t *out, char **err)
{
    if (ai < 24) { *out = ai; return true; }
    size_t n = 0;
    if (ai == 24) n = 1;
    else if (ai == 25) n = 2;
    else if (ai == 26) n = 4;
    else if (ai == 27) n = 8;
    else { cbor_fail(err, "unsupported CBOR length"); return false; }
    if (*pos > end || n > end - *pos) { cbor_fail(err, "truncated CBOR argument"); return false; }
    uint64_t v = 0;
    for (size_t i = 0; i < n; ++i) v = (v << 8) | (uint64_t)buf[*pos + i];
    *pos += n;
    *out = v;
    return true;
}

static double cbor_half_to_double(uint16_t h)
{
    int sign = (h >> 15) & 1;
    int exp = (h >> 10) & 0x1f;
    int frac = h & 0x3ff;
    double v;
    if (exp == 0) {
        if (frac == 0) return sign ? -0.0 : 0.0;
        v = ldexp((double)frac, -24);
    } else if (exp == 31) {
        if (frac) return NAN;
        return sign ? -INFINITY : INFINITY;
    } else {
        v = ldexp((double)(frac + 1024), exp - 25);
    }
    return sign ? -v : v;
}

static CborVal *cbor_parse_value(const unsigned char *buf, size_t end, size_t *pos, char **err)
{
    if (*pos >= end) { cbor_fail(err, "truncated CBOR value"); return NULL; }
    unsigned char ib = buf[(*pos)++];
    unsigned major = (unsigned)(ib >> 5);
    unsigned ai = (unsigned)(ib & 31);

    if (major == 7) {
        if (ai == 20) { CborVal *v = cbor_new(CBOR_BOOL); v->boolean = false; return v; }
        if (ai == 21) { CborVal *v = cbor_new(CBOR_BOOL); v->boolean = true; return v; }
        if (ai == 22) return cbor_new(CBOR_NULL);
        if (ai == 25 || ai == 26 || ai == 27) {
            size_t n = ai == 25 ? 2 : (ai == 26 ? 4 : 8);
            if (*pos > end || n > end - *pos) { cbor_fail(err, "truncated CBOR float"); return NULL; }
            uint64_t bits = 0;
            for (size_t i = 0; i < n; ++i) bits = (bits << 8) | (uint64_t)buf[*pos + i];
            *pos += n;
            CborVal *v = cbor_new(CBOR_FLOAT);
            if (ai == 25) v->number = cbor_half_to_double((uint16_t)bits);
            else if (ai == 26) {
                uint32_t b32 = (uint32_t)bits;
                float f;
                memcpy(&f, &b32, sizeof(f));
                v->number = (double)f;
            } else {
                uint64_t b64 = bits;
                double d;
                memcpy(&d, &b64, sizeof(d));
                v->number = d;
            }
            return v;
        }
        cbor_fail(err, "unsupported CBOR simple value");
        return NULL;
    }

    uint64_t arg = 0;
    if (!cbor_read_arg(buf, end, pos, ai, &arg, err)) return NULL;

    if (major == 0) {
        CborVal *v = cbor_new(CBOR_UINT);
        v->uint_value = arg;
        return v;
    }
    if (major == 1) {
        CborVal *v = cbor_new(CBOR_NINT);
        v->uint_value = arg;
        return v;
    }
    if (major == 2 || major == 3) {
        if (arg > (uint64_t)(end - *pos)) { cbor_fail(err, "truncated CBOR string"); return NULL; }
        CborVal *v = cbor_new(major == 2 ? CBOR_BYTES : CBOR_TEXT);
        v->data = xstrndup((const char *)(buf + *pos), (size_t)arg);
        v->data_len = (size_t)arg;
        *pos += (size_t)arg;
        return v;
    }
    if (major == 4) {
        if (arg > (uint64_t)(end - *pos)) { cbor_fail(err, "invalid CBOR array length"); return NULL; }
        CborVal *v = cbor_new(CBOR_ARRAY);
        v->items = arg ? xcalloc((size_t)arg, sizeof(CborVal *)) : NULL;
        for (uint64_t i = 0; i < arg; ++i) {
            CborVal *item = cbor_parse_value(buf, end, pos, err);
            if (!item) { cbor_free(v); return NULL; }
            v->items[v->item_count++] = item;
        }
        return v;
    }
    if (major == 5) {
        if (arg > (uint64_t)(end - *pos) / 2) { cbor_fail(err, "invalid CBOR map length"); return NULL; }
        CborVal *v = cbor_new(CBOR_MAP);
        v->pairs = arg ? xcalloc((size_t)arg, sizeof(CborPair)) : NULL;
        for (uint64_t i = 0; i < arg; ++i) {
            CborVal *key = cbor_parse_value(buf, end, pos, err);
            if (!key) { cbor_free(v); return NULL; }
            CborVal *value = cbor_parse_value(buf, end, pos, err);
            if (!value) { cbor_free(key); cbor_free(v); return NULL; }
            v->pairs[v->pair_count].key = key;
            v->pairs[v->pair_count].value = value;
            v->pair_count++;
        }
        return v;
    }
    if (major == 6) {
        CborVal *inner = cbor_parse_value(buf, end, pos, err);
        if (!inner) return NULL;
        if (arg != 42) {
            cbor_free(inner);
            cbor_fail(err, "unsupported CBOR tag");
            return NULL;
        }
        if (inner->kind != CBOR_BYTES || inner->data_len < 1 || (unsigned char)inner->data[0] != 0x00) {
            cbor_free(inner);
            cbor_fail(err, "invalid CBOR CID link");
            return NULL;
        }
        CborVal *v = cbor_new(CBOR_CID);
        v->data_len = inner->data_len - 1;
        v->data = xstrndup(inner->data + 1, v->data_len);
        cbor_free(inner);
        return v;
    }
    cbor_fail(err, "invalid CBOR major type");
    return NULL;
}

static const CborVal *cbor_map_get(const CborVal *map, const char *key)
{
    if (!map || map->kind != CBOR_MAP) return NULL;
    size_t n = strlen(key);
    for (size_t i = 0; i < map->pair_count; ++i) {
        const CborVal *k = map->pairs[i].key;
        if (k && k->kind == CBOR_TEXT && k->data_len == n && memcmp(k->data, key, n) == 0) {
            return map->pairs[i].value;
        }
    }
    return NULL;
}

static bool cbor_as_size(const CborVal *v, size_t *out)
{
    if (!v || v->kind != CBOR_UINT || v->uint_value > (uint64_t)SIZE_MAX) return false;
    *out = (size_t)v->uint_value;
    return true;
}

static bool cbor_cid_bytes(const CborVal *v, const unsigned char **data, size_t *len)
{
    if (!v || v->kind != CBOR_CID) return false;
    *data = (const unsigned char *)v->data;
    *len = v->data_len;
    return true;
}

static char *cid_to_hex(const unsigned char *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    char *out = malloc(len * 2 + 1);
    if (!out) { fprintf(stderr, "out of memory\n"); exit(1); }
    for (size_t i = 0; i < len; ++i) {
        out[i * 2] = hex[data[i] >> 4];
        out[i * 2 + 1] = hex[data[i] & 0x0f];
    }
    out[len * 2] = '\0';
    return out;
}

static void jval_append(JVal *v, char *key, JVal *item)
{
    if (v->len == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 8;
        v->items = realloc(v->items, v->cap * sizeof(JVal *));
        if (v->type == J_OBJECT) v->keys = realloc(v->keys, v->cap * sizeof(char *));
        if (!v->items || (v->type == J_OBJECT && !v->keys)) {
            fprintf(stderr, "out of memory\n");
            exit(1);
        }
    }
    if (v->type == J_OBJECT) v->keys[v->len] = key;
    v->items[v->len] = item;
    v->len++;
}

static char *cid_to_base32(const unsigned char *data, size_t len)
{
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz234567";
    size_t cap = 1 + ((len * 8 + 4) / 5);
    char *out = malloc(cap + 1);
    if (!out) { fprintf(stderr, "out of memory\n"); exit(1); }
    out[0] = 'b';
    size_t pos = 1;
    unsigned acc = 0;
    int bits = 0;
    for (size_t i = 0; i < len; ++i) {
        acc = (acc << 8) | data[i];
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            out[pos++] = alphabet[(acc >> bits) & 31];
        }
    }
    if (bits > 0) out[pos++] = alphabet[(acc << (5 - bits)) & 31];
    out[pos] = '\0';
    return out;
}

static JVal *cbor_to_jval(const CborVal *cb, char **err)
{
    if (!cb) return NULL;
    if (cb->kind == CBOR_CID) {
        JVal *v = xcalloc(1, sizeof(*v));
        v->type = J_OBJECT;
        char *cid = cid_to_base32((const unsigned char *)cb->data, cb->data_len);
        JVal *link = xcalloc(1, sizeof(*link));
        link->type = J_STRING;
        link->string = cid;
        link->slen = strlen(cid);
        jval_append(v, xstrdup("$link"), link);
        return v;
    }
    if (cb->kind == CBOR_UINT || cb->kind == CBOR_NINT || cb->kind == CBOR_FLOAT) {
        JVal *v = xcalloc(1, sizeof(*v));
        v->type = J_NUMBER;
        if (cb->kind == CBOR_UINT) v->number = (double)cb->uint_value;
        else if (cb->kind == CBOR_NINT) v->number = -1.0 - (double)cb->uint_value;
        else v->number = cb->number;
        return v;
    }
    if (cb->kind == CBOR_TEXT) {
        JVal *v = xcalloc(1, sizeof(*v));
        v->type = J_STRING;
        v->string = xstrndup(cb->data, cb->data_len);
        v->slen = cb->data_len;
        return v;
    }
    if (cb->kind == CBOR_BOOL) {
        JVal *v = xcalloc(1, sizeof(*v));
        v->type = J_BOOL;
        v->boolean = cb->boolean;
        return v;
    }
    if (cb->kind == CBOR_NULL) {
        JVal *v = xcalloc(1, sizeof(*v));
        v->type = J_NULL;
        return v;
    }
    if (cb->kind == CBOR_ARRAY) {
        JVal *v = xcalloc(1, sizeof(*v));
        v->type = J_ARRAY;
        for (size_t i = 0; i < cb->item_count; ++i) {
            JVal *item = cbor_to_jval(cb->items[i], err);
            if (!item) { musicStats_json_free(v); return NULL; }
            jval_append(v, NULL, item);
        }
        return v;
    }
    if (cb->kind == CBOR_MAP) {
        JVal *v = xcalloc(1, sizeof(*v));
        v->type = J_OBJECT;
        for (size_t i = 0; i < cb->pair_count; ++i) {
            const CborVal *ck = cb->pairs[i].key;
            if (!ck || ck->kind != CBOR_TEXT) {
                if (err && !*err) *err = xstrdup("record object has a non-text key");
                musicStats_json_free(v);
                return NULL;
            }
            char *key = xstrndup(ck->data, ck->data_len);
            JVal *item = cbor_to_jval(cb->pairs[i].value, err);
            if (!item) { free(key); musicStats_json_free(v); return NULL; }
            jval_append(v, key, item);
        }
        return v;
    }
    if (err && !*err) *err = xstrdup("record contains an unsupported CBOR value");
    return NULL;
}

typedef struct CarBlock {
    const unsigned char *body;
    size_t len;
} CarBlock;

static bool car_read_varint(const unsigned char *buf, size_t end, size_t *pos, uint64_t *out, char **err)
{
    uint64_t v = 0;
    int shift = 0;
    while (*pos < end && shift < 64) {
        unsigned char c = buf[(*pos)++];
        v |= (uint64_t)(c & 0x7f) << shift;
        if (!(c & 0x80)) { *out = v; return true; }
        shift += 7;
    }
    cbor_fail(err, "invalid CAR varint");
    return false;
}

static void free_key_map(StringMap *m)
{
    for (size_t i = 0; i < m->cap; ++i) {
        if (m->entries[i].key) free(m->entries[i].key);
    }
    free(m->entries);
    memset(m, 0, sizeof(*m));
}

static void free_block_map(StringMap *m)
{
    for (size_t i = 0; i < m->cap; ++i) {
        if (!m->entries[i].key) continue;
        free(m->entries[i].key);
        free(m->entries[i].val);
    }
    free(m->entries);
    memset(m, 0, sizeof(*m));
}

static bool car_parse_header(const unsigned char *car, size_t len, size_t *blocks_start,
                             char **root_hex, char **err)
{
    size_t pos = 0;
    uint64_t header_len = 0;
    if (!car_read_varint(car, len, &pos, &header_len, err)) return false;
    if (header_len == 0 || header_len > (uint64_t)(len - pos)) {
        cbor_fail(err, "invalid CAR header length");
        return false;
    }
    size_t header_end = pos + (size_t)header_len;
    size_t cpos = pos;
    CborVal *header = cbor_parse_value(car, header_end, &cpos, err);
    if (!header) return false;
    if (cpos != header_end) {
        cbor_free(header);
        cbor_fail(err, "trailing data in CAR header");
        return false;
    }
    const CborVal *version = cbor_map_get(header, "version");
    size_t vnum = 0;
    if (!cbor_as_size(version, &vnum) || vnum != 1) {
        cbor_free(header);
        cbor_fail(err, "unsupported CAR version");
        return false;
    }
    const CborVal *roots = cbor_map_get(header, "roots");
    if (!roots || roots->kind != CBOR_ARRAY || roots->item_count < 1) {
        cbor_free(header);
        cbor_fail(err, "CAR header has no root CID");
        return false;
    }
    const unsigned char *cid = NULL;
    size_t cid_len = 0;
    if (!cbor_cid_bytes(roots->items[0], &cid, &cid_len)) {
        cbor_free(header);
        cbor_fail(err, "CAR root is not a CID link");
        return false;
    }
    *root_hex = cid_to_hex(cid, cid_len);
    *blocks_start = header_end;
    cbor_free(header);
    return true;
}

static bool car_index_blocks(const unsigned char *car, size_t len, size_t start,
                             StringMap *blocks, char **err)
{
    size_t pos = start;
    while (pos < len) {
        uint64_t block_len = 0;
        if (!car_read_varint(car, len, &pos, &block_len, err)) return false;
        if (block_len == 0 || block_len > (uint64_t)(len - pos)) {
            cbor_fail(err, "invalid CAR block length");
            return false;
        }
        size_t block_start = pos;
        size_t block_end = pos + (size_t)block_len;
        size_t cpos = block_start;
        uint64_t ignored = 0, digest_len = 0;
        if (!car_read_varint(car, block_end, &cpos, &ignored, err) ||
            !car_read_varint(car, block_end, &cpos, &ignored, err) ||
            !car_read_varint(car, block_end, &cpos, &ignored, err) ||
            !car_read_varint(car, block_end, &cpos, &digest_len, err)) {
            return false;
        }
        if (digest_len > (uint64_t)(block_end - cpos)) {
            cbor_fail(err, "truncated CID in CAR block");
            return false;
        }
        cpos += (size_t)digest_len;
        char *hex = cid_to_hex(car + block_start, cpos - block_start);
        CarBlock *old = map_get(blocks, hex);
        if (old) free(old);
        CarBlock *block = xcalloc(1, sizeof(*block));
        block->body = car + cpos;
        block->len = block_end - cpos;
        map_set(blocks, hex, block);
        free(hex);
        pos = block_end;
    }
    return true;
}

typedef struct CarWalk {
    StringMap *blocks;
    StringMap *visited;
    const char *did;
    const char *collection;
    size_t collection_len;
    AtRepoRecordVec *records;
    char *err;
    size_t nodes;
    size_t keys;
} CarWalk;

static bool car_walk_fail(CarWalk *walk, char *msg)
{
    if (!walk->err) walk->err = msg;
    else free(msg);
    return false;
}

static bool car_record_from_entry(CarWalk *walk, const Buffer *key, const CborVal *vv)
{
    char *rkey = xstrndup(key->data + walk->collection_len + 1,
                          key->len - walk->collection_len - 1);
    const unsigned char *vcid = NULL;
    size_t vclen = 0;
    if (!cbor_cid_bytes(vv, &vcid, &vclen)) {
        free(rkey);
        return car_walk_fail(walk, xstrdup("record link is not a CID"));
    }
    char *vhex = cid_to_hex(vcid, vclen);
    CarBlock *rec_block = map_get(walk->blocks, vhex);
    free(vhex);
    if (!rec_block) {
        char *msg = xfmt("CAR is missing record block for %.16s", rkey);
        free(rkey);
        return car_walk_fail(walk, msg);
    }
    size_t rpos = 0;
    char *rerr = NULL;
    CborVal *rec_cbor = cbor_parse_value(rec_block->body, rec_block->len, &rpos, &rerr);
    if (!rec_cbor) {
        char *msg = xfmt("parse record %s: %s", rkey, rerr ? rerr : "error");
        free(rerr);
        free(rkey);
        return car_walk_fail(walk, msg);
    }
    if (rec_cbor->kind != CBOR_MAP) {
        cbor_free(rec_cbor);
        free(rkey);
        return true;
    }
    char *jerr = NULL;
    JVal *value = cbor_to_jval(rec_cbor, &jerr);
    cbor_free(rec_cbor);
    if (!value) {
        char *msg = xfmt("decode record %s: %s", rkey, jerr ? jerr : "error");
        free(jerr);
        free(rkey);
        return car_walk_fail(walk, msg);
    }
    AtRepoRecord rec = {0};
    rec.URI = xfmt("at://%s/%s/%s", walk->did, walk->collection, rkey);
    rec.RKey = rkey;
    rec.Value = value;
    VEC_APPEND(*walk->records, rec);
    return true;
}

static bool car_walk_node(CarWalk *walk, const char *node_hex)
{
    if (map_has(walk->visited, node_hex)) return true;
    map_set(walk->visited, node_hex, (void *)1);
    CarBlock *block = map_get(walk->blocks, node_hex);
    if (!block) return car_walk_fail(walk, xfmt("CAR is missing MST node %.16s", node_hex));

    size_t pos = 0;
    char *perr = NULL;
    CborVal *node = cbor_parse_value(block->body, block->len, &pos, &perr);
    if (!node) {
        char *msg = xfmt("parse MST node %.16s: %s", node_hex, perr ? perr : "error");
        free(perr);
        return car_walk_fail(walk, msg);
    }
    walk->nodes++;
    bool ok = true;
    if (node->kind != CBOR_MAP) {
        ok = car_walk_fail(walk, xstrdup("MST node is not a CBOR map"));
    } else {
        const CborVal *left = cbor_map_get(node, "l");
        if (left && left->kind != CBOR_NULL) {
            const unsigned char *lens = NULL;
            size_t llen = 0;
            if (!cbor_cid_bytes(left, &lens, &llen)) {
                ok = car_walk_fail(walk, xstrdup("MST left link is not a CID"));
            } else {
                char *lhex = cid_to_hex(lens, llen);
                ok = car_walk_node(walk, lhex);
                free(lhex);
            }
        }
        const CborVal *entries = ok ? cbor_map_get(node, "e") : NULL;
        if (ok && (!entries || entries->kind != CBOR_ARRAY)) {
            ok = car_walk_fail(walk, xstrdup("MST node has no entries array"));
        }
        Buffer prev = {0};
        for (size_t i = 0; ok && entries && i < entries->item_count; ++i) {
            const CborVal *ent = entries->items[i];
            const CborVal *pv = cbor_map_get(ent, "p");
            const CborVal *kv = cbor_map_get(ent, "k");
            const CborVal *vv = cbor_map_get(ent, "v");
            size_t prefix_len = 0;
            if (!cbor_as_size(pv, &prefix_len) || prefix_len > prev.len ||
                !kv || kv->kind != CBOR_BYTES || !vv || vv->kind != CBOR_CID) {
                ok = car_walk_fail(walk, xstrdup("invalid MST entry"));
                break;
            }
            Buffer key = {0};
            if (prefix_len) buf_append(&key, prev.data, prefix_len);
            if (kv->data_len) buf_append(&key, kv->data, kv->data_len);
            prev.len = 0;
            buf_append(&prev, key.data ? key.data : "", key.len);
            walk->keys++;

            if (key.len >= walk->collection_len + 1 &&
                memcmp(key.data, walk->collection, walk->collection_len) == 0 &&
                key.data[walk->collection_len] == '/') {
                ok = car_record_from_entry(walk, &key, vv);
            }
            if (ok) {
                const CborVal *right = cbor_map_get(ent, "t");
                if (right && right->kind != CBOR_NULL) {
                    const unsigned char *tcid = NULL;
                    size_t tclen = 0;
                    if (!cbor_cid_bytes(right, &tcid, &tclen)) {
                        ok = car_walk_fail(walk, xstrdup("MST right link is not a CID"));
                    } else {
                        char *thex = cid_to_hex(tcid, tclen);
                        ok = car_walk_node(walk, thex);
                        free(thex);
                    }
                }
            }
            free(key.data);
            if (!ok) break;
        }
        free(prev.data);
    }
    cbor_free(node);
    return ok;
}

static bool atproto_records_from_car(const unsigned char *car, size_t len, const char *did,
                                     const char *collection, bool quiet,
                                     AtRepoRecordVec *out, char **err)
{
    size_t blocks_start = 0;
    char *root_hex = NULL;
    if (!car_parse_header(car, len, &blocks_start, &root_hex, err)) return false;

    StringMap blocks = {0};
    if (!car_index_blocks(car, len, blocks_start, &blocks, err)) {
        free(root_hex);
        free_block_map(&blocks);
        return false;
    }

    CarBlock *commit_block = map_get(&blocks, root_hex);
    if (!commit_block) {
        cbor_fail(err, "CAR is missing the root commit block");
        free(root_hex);
        free_block_map(&blocks);
        return false;
    }
    size_t pos = 0;
    char *cerr = NULL;
    CborVal *commit = cbor_parse_value(commit_block->body, commit_block->len, &pos, &cerr);
    if (!commit) {
        if (err) *err = xfmt("parse repo commit: %s", cerr ? cerr : "error");
        free(cerr);
        free(root_hex);
        free_block_map(&blocks);
        return false;
    }
    const CborVal *data = cbor_map_get(commit, "data");
    const unsigned char *data_cid = NULL;
    size_t data_len = 0;
    if (!cbor_cid_bytes(data, &data_cid, &data_len)) {
        cbor_fail(err, "repo commit has no data CID");
        cbor_free(commit);
        free(root_hex);
        free_block_map(&blocks);
        return false;
    }
    char *data_hex = cid_to_hex(data_cid, data_len);
    cbor_free(commit);
    free(root_hex);

    StringMap visited = {0};
    CarWalk walk = {0};
    walk.blocks = &blocks;
    walk.visited = &visited;
    walk.did = did;
    walk.collection = collection;
    walk.collection_len = strlen(collection);
    walk.records = out;

    bool ok = car_walk_node(&walk, data_hex);
    if (!ok && err) *err = walk.err ? walk.err : xstrdup("CAR traversal failed");
    else free(walk.err);
    if (!quiet) {
        fprintf(stderr, "repo: parsed %zu MST nodes, %zu keys, %zu records in %s\n",
                walk.nodes, walk.keys, out->count, collection);
    }
    free(data_hex);
    free_key_map(&visited);
    free_block_map(&blocks);
    if (!ok) atproto_records_free(out);
    return ok;
}

static bool atproto_download_repo_car(MusicStatsHttp *hc, const char *pds, const char *did,
                                      Buffer *car_out, char **err)
{
    char *base = atproto_xrpc_url(pds, "com.atproto.sync.getRepo");
    char *qdid = url_query_escape(did);
    char *url = xfmt("%s?did=%s", base, qdid);
    free(base);
    free(qdid);
    Buffer body = {0};
    char *e = NULL;
    bool ok = musicStats_http_get(hc, url, "application/vnd.ipld.car", NULL, NULL, true,
                            &body, NULL, NULL, &e);
    free(url);
    if (!ok) {
        if (err) *err = e ? e : xstrdup("CAR request failed");
        else free(e);
        free(body.data);
        return false;
    }
    *car_out = body;
    return true;
}

static char *car_cache_dir(void)
{
    const char *override = getenv("MUSICSTATS_CAR_CACHE");
    if (override && *override) return xstrdup(override);
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && *xdg) return t_path_join(xdg, "musicStats");
    const char *home = getenv("HOME");
    if (home && *home) {
        char *cache = t_path_join(home, ".cache");
        char *dir = t_path_join(cache, "musicStats");
        free(cache);
        return dir;
    }
    return xstrdup("/tmp/musicStats-cache");
}

static void car_cache_paths(const char *did, char **car_out, char **rev_out)
{
    char *id = t_cache_id("repo", did ? did : "");
    char *dir = car_cache_dir();
    char *base = t_path_join(dir, id);
    free(id); free(dir);
    if (car_out) *car_out = xfmt("%s.car", base);
    if (rev_out) *rev_out = xfmt("%s.rev", base);
    free(base);
}

static char *fetch_repo_revision(MusicStatsHttp *hc, const char *pds, const char *did)
{
    char *base = atproto_xrpc_url(pds, "com.atproto.sync.getLatestCommit");
    char *qdid = url_query_escape(did);
    char *url = xfmt("%s?did=%s", base, qdid);
    free(base); free(qdid);
    JVal *root = NULL;
    char *e = NULL;
    bool ok = musicStats_get_json(hc, url, NULL, NULL, &root, &e);
    free(url);
    if (!ok) { free(e); return xstrdup(""); }
    const char *rev = j_str(root, "rev");
    if (!*rev) rev = j_str(root, "cid");
    char *out = xstrdup(rev);
    musicStats_json_free(root);
    return out;
}

static bool read_cached_car(const char *car_path, const char *rev_path, const char *rev, Buffer *out)
{
    size_t rlen = 0;
    char *saved = t_read_file(rev_path, &rlen);
    if (!saved) return false;
    char *trimmed = trim_dup(saved);
    free(saved);
    bool match = strcmp(trimmed, rev) == 0;
    free(trimmed);
    if (!match) return false;
    size_t clen = 0;
    char *data = t_read_file(car_path, &clen);
    if (!data) return false;
    if (clen == 0) { free(data); return false; }
    out->data = data;
    out->len = clen;
    out->cap = clen;
    return true;
}

static void store_cached_car(const char *car_path, const char *rev_path, const char *rev,
                             const Buffer *car, bool quiet)
{
    char *e = NULL;
    if (!t_write_atomic(car_path, car->data, car->len, &e)) {
        if (!quiet) fprintf(stderr, "repo: save CAR cache: %s\n", e ? e : "error");
        free(e);
        return;
    }
    free(e); e = NULL;
    if (!t_write_atomic(rev_path, rev, strlen(rev), &e)) {
        if (!quiet) fprintf(stderr, "repo: save CAR revision: %s\n", e ? e : "error");
        free(e);
    }
}

static void remove_car_cache(const char *did)
{
    char *car_path = NULL, *rev_path = NULL;
    car_cache_paths(did, &car_path, &rev_path);
    unlink(car_path);
    unlink(rev_path);
    free(car_path);
    free(rev_path);
}

static bool atproto_fetch_repo_car(MusicStatsHttp *hc, const char *pds, const char *did,
                                   bool allow_cache_read, bool quiet,
                                   Buffer *car_out, bool *from_cache, char **err)
{
    *from_cache = false;
    char *rev = fetch_repo_revision(hc, pds, did);
    char *car_path = NULL, *rev_path = NULL;
    if (*rev) car_cache_paths(did, &car_path, &rev_path);
    if (allow_cache_read && *rev && read_cached_car(car_path, rev_path, rev, car_out)) {
        *from_cache = true;
        free(rev); free(car_path); free(rev_path);
        return true;
    }
    if (!atproto_download_repo_car(hc, pds, did, car_out, err)) {
        free(rev); free(car_path); free(rev_path);
        return false;
    }
    if (*rev) store_cached_car(car_path, rev_path, rev, car_out, quiet);
    free(rev); free(car_path); free(rev_path);
    return true;
}

static JVal *jval_clone(const JVal *src)
{
    if (!src) return NULL;
    JVal *v = xcalloc(1, sizeof(*v));
    v->type = src->type;
    v->boolean = src->boolean;
    v->number = src->number;
    if (src->type == J_STRING) {
        v->string = xstrndup(src->string ? src->string : "", src->slen);
        v->slen = src->slen;
    } else if (src->type == J_ARRAY || src->type == J_OBJECT) {
        for (size_t i = 0; i < src->len; ++i) {
            char *key = src->type == J_OBJECT ? xstrdup(src->keys[i]) : NULL;
            JVal *item = jval_clone(src->items[i]);
            jval_append(v, key, item);
        }
    }
    return v;
}

static bool atproto_list_collection_records(MusicStatsHttp *hc, const char *pds, const char *did,
                                             const char *collection, bool quiet,
                                             AtRepoRecordVec *out, char **err)
{
    char *trimmed = trim_right_slashes(pds ? pds : "");
    char *base = xfmt("%s/xrpc/com.atproto.repo.listRecords", trimmed);
    free(trimmed);
    StringMap seen = {0};
    char *cursor = xstrdup("");
    bool ok = false;
    for (int page = 0;; ++page) {
        char *repo_e = url_query_escape(did);
        char *coll_e = url_query_escape(collection);
        Buffer q = {0};
        buf_fmt(&q, "repo=%s&collection=%s&limit=100", repo_e, coll_e);
        if (cursor[0]) {
            char *cur_e = url_query_escape(cursor);
            buf_fmt(&q, "&cursor=%s", cur_e);
            free(cur_e);
        }
        free(repo_e); free(coll_e);
        char *url = xfmt("%s?%s", base, q.data ? q.data : "");
        free(q.data);
        JVal *root = NULL;
        char *e = NULL;
        if (!musicStats_get_json(hc, url, NULL, NULL, &root, &e)) {
            free(url);
            if (err) *err = e ? e : xstrdup("request failed"); else free(e);
            goto done;
        }
        free(url);
        const JVal *records = j_get(root, "records");
        size_t n = j_len(records);
        if (n == 0) { musicStats_json_free(root); break; }
        for (size_t i = 0; i < n; ++i) {
            const JVal *rec = j_at(records, i);
            const char *uri = j_str(rec, "uri");
            if (*uri) {
                if (map_has(&seen, uri)) continue;
                map_set(&seen, uri, (void *)1);
            }
            const char *slash = strrchr(uri, '/');
            AtRepoRecord ar = {
                .URI = xstrdup(uri),
                .RKey = slash ? xstrdup(slash + 1) : xstrdup(""),
                .Value = jval_clone(j_get(rec, "value")),
            };
            VEC_APPEND(*out, ar);
        }
        if (!quiet && (page % 5 == 0 || n < 100)) {
            fprintf(stderr, "  %s: %zu records...\n", collection, out->count);
        }
        const char *next = j_str(root, "cursor");
        bool stop = !*next || strcmp(next, cursor) == 0;
        if (!stop) { free(cursor); cursor = xstrdup(next); }
        musicStats_json_free(root);
        if (stop) break;
    }
    ok = true;

done:
    free(base);
    free(cursor);
    for (size_t i = 0; i < seen.cap; ++i) free(seen.entries[i].key);
    free(seen.entries);
    if (!ok) atproto_records_free(out);
    return ok;
}

bool atproto_fetch_collection_records(MusicStatsHttp *hc, const char *pds, const char *did,
                                      const char *collection, bool quiet,
                                      AtRepoRecordVec *out, char **err)
{
    Buffer car = {0};
    bool from_cache = false;
    char *car_err = NULL;
    bool ok = false;
    bool fetched = atproto_fetch_repo_car(hc, pds, did, true, quiet, &car, &from_cache, &car_err);
    if (fetched) {
        if (!quiet) fprintf(stderr, "repo: %s CAR (%zu bytes)\n", from_cache ? "cached" : "downloaded", car.len);
        ok = atproto_records_from_car((const unsigned char *)car.data, car.len, did,
                                      collection, quiet, out, &car_err);
        if (!ok && from_cache) {
            free(car_err); car_err = NULL;
            remove_car_cache(did);
            free(car.data);
            memset(&car, 0, sizeof(car));
            fetched = atproto_fetch_repo_car(hc, pds, did, false, quiet, &car, &from_cache, &car_err);
            if (fetched) {
                if (!quiet) fprintf(stderr, "repo: downloaded CAR (%zu bytes)\n", car.len);
                ok = atproto_records_from_car((const unsigned char *)car.data, car.len, did,
                                              collection, quiet, out, &car_err);
            }
        }
        if (!ok) remove_car_cache(did);
        free(car.data);
    }
    if (ok) { free(car_err); return true; }
    if (!quiet) fprintf(stderr, "full fetch: CAR failed (%s); falling back to listRecords\n", car_err ? car_err : "error");
    free(car_err);
    AtRepoRecordVec fallback = {0};
    char *list_err = NULL;
    if (!atproto_list_collection_records(hc, pds, did, collection, quiet, &fallback, &list_err)) {
        if (err) *err = list_err; else free(list_err);
        return false;
    }
    atproto_records_free(out);
    *out = fallback;
    if (err) *err = NULL;
    return true;
}

void atproto_records_free(AtRepoRecordVec *records)
{
    if (!records) return;
    for (size_t i = 0; i < records->count; ++i) {
        free(records->items[i].URI);
        free(records->items[i].RKey);
        musicStats_json_free(records->items[i].Value);
    }
    free(records->items);
    memset(records, 0, sizeof(*records));
}

static int atproto_record_rkey_desc(const void *a, const void *b)
{
    const AtRepoRecord *ra = a;
    const AtRepoRecord *rb = b;
    return strcmp(rb->RKey ? rb->RKey : "", ra->RKey ? ra->RKey : "");
}

void atproto_records_sort_rkey_desc(AtRepoRecordVec *records)
{
    if (!records || records->count < 2) return;
    qsort(records->items, records->count, sizeof(AtRepoRecord), atproto_record_rkey_desc);
}
