#ifndef COMMON_H
#define COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <time.h>
#include <sys/stat.h>
#include <limits.h>
#include <unistd.h>

typedef struct {
    int64_t sec;
    int32_t nsec;
    bool valid;
} Time;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Buffer;

#define VEC_DECL(Name, Type) typedef struct { Type *items; size_t count; size_t cap; } Name
#define VEC_APPEND(vec, value) do { \
    if ((vec).count == (vec).cap) { \
        (vec).cap = (vec).cap ? (vec).cap * 2 : 8; \
        (vec).items = realloc((vec).items, (vec).cap * sizeof(*(vec).items)); \
        if ((vec).items == NULL) { fprintf(stderr, "out of memory\n"); exit(1); } \
    } \
    (vec).items[(vec).count++] = (value); \
} while (0)

typedef struct {
    char *key;
    void *val;
} MapEntry;

typedef struct {
    MapEntry *entries;
    size_t cap;
    size_t count;
} StringMap;

VEC_DECL(StrVec, char *);

typedef struct {
    char *label;
    char *current;
    char *previous;
    char *change;
    bool up;
    bool down;
} YearReviewMetric;
VEC_DECL(YearReviewMetricVec, YearReviewMetric);

typedef struct {
    int rank;
    char *title;
    char *subtitle;
    char *detail;
    char *image;
    char *url;
} YearReviewItem;
VEC_DECL(YearReviewItemVec, YearReviewItem);

typedef struct {
    char *label;
    char *title;
    char *subtitle;
    char *when;
} YearReviewFirst;
VEC_DECL(YearReviewFirstVec, YearReviewFirst);

typedef struct HttpClient {
    double timeout_secs;
} HttpClient;

// Buffer and string helpers.
void buf_append(Buffer *b, const void *data, size_t len);
void buf_cstr(Buffer *b, const char *s);
void buf_char(Buffer *b, char c);
void buf_fmt(Buffer *b, const char *fmt, ...);
char *buf_to_cstr(Buffer *b);
void *xcalloc(size_t n, size_t size);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xfmt(const char *fmt, ...);
char *trim_dup(const char *s);
char *clean_space(const char *s);
char *trim_right_slashes(const char *s);
bool starts_with(const char *s, const char *prefix);
bool ends_with(const char *s, const char *suffix);

// Time, formatting and time zone helpers.
bool parse_time_rfc3339(const char *s, Time *out);
bool parse_duration_ns(const char *s, int64_t *out_ns);
bool time_less(Time a, Time b);
bool time_after(Time a, Time b);
bool time_equal(Time a, Time b);
bool tz_set_location(const char *name, char **err);
int tz_offset_at(Time t);
char *format_tz_offset(int offset);
char *format_date(Time t);
char *format_month(Time t);
char *format_datetime(Time t);
char *format_timeofday(Time t);
char *format_comma(long long n);
char *format_long(long long n);
char *format_duration(double minutes);
char *format_hours_func(double minutes);
char *format_fixed1(double value);
char *format_css_style(const char *prop, double pct);
char *format_rfc3339(Time t, const char *tz_name);

// Path, URL and hashing helpers.
char *url_path_escape(const char *s);
char *url_query_escape(const char *s);
char *path_dir(const char *path);
char *path_join(const char *a, const char *b);
char *t_path_join(const char *a, const char *b);
char *path_abs(const char *path);
char *path_rel(const char *base, const char *target);
char *t_read_file(const char *path, size_t *len_out);
bool t_write_atomic(const char *path, const void *data, size_t len, char **err);
bool t_mkdir_all(const char *path);
char *t_cache_id(const char *prefix, const char *value);
char *artwork_prefix(const char *output_dir, const char *art_dir);
char *uri_rkey(const char *uri);
char *extension_for_url(const char *raw);
char *extension_for_mime(const char *mime);
char *sha256_hex(const void *data, size_t len);
char *cache_key(const char *const *parts, size_t count);

// String maps.
void *map_get(const StringMap *m, const char *key);
bool map_has(const StringMap *m, const char *key);
void map_set(StringMap *m, const char *key, void *val);
void map_set_int(StringMap *m, const char *key, long long value);
bool map_get_int(const StringMap *m, const char *key, long long *out);
size_t map_count(const StringMap *m);
char **map_sorted_keys(const StringMap *m, size_t *count);
void map_set_cstr(StringMap *m, const char *key, const char *val);
const char *map_get_cstr(const StringMap *m, const char *key);
void map_set_bool(StringMap *m, const char *key, bool val);
bool map_get_bool(const StringMap *m, const char *key, bool *found);
void map_set_owned(StringMap *m, const char *key, void *val);

// JSON.
typedef enum {
    J_NULL,
    J_BOOL,
    J_NUMBER,
    J_STRING,
    J_ARRAY,
    J_OBJECT
} JType;

typedef struct JVal {
    JType type;
    bool boolean;
    double number;
    char *string;
    size_t slen;
    struct JVal **items;
    size_t len;
    size_t cap;
    char **keys;
} JVal;
JVal *json_parse(const char *text, size_t len, char **err);
const JVal *j_get(const JVal *obj, const char *key);
const char *j_str(const JVal *obj, const char *key);
double j_num(const JVal *obj, const char *key, double def);
long long j_int(const JVal *obj, const char *key, long long def);
bool j_bool(const JVal *obj, const char *key, bool def);
size_t j_len(const JVal *val);
const JVal *j_at(const JVal *val, size_t index);
const char *j_string_value(const JVal *val);
double j_number_value(const JVal *val);
const JVal *j_field_at(const JVal *obj, size_t index, const char **key);
void json_free(JVal *v);
void t_json_write_string(Buffer *b, const char *s);

// Image helpers.
bool dominant_hue(const char *path, int *hue_out);
bool extract_artwork_theme(const char *path, double *hue_out, double *sat_out, double *hue2_out, double *sat2_out);

// HTTP and shell helpers.
void http_sleep_seconds(double seconds);
char *http_shell_quote(const char *s);
bool http_get(HttpClient *hc, const char *url, const char *accept, const StringMap *headers,
              const char *user_agent, bool retry, Buffer *body, int *status, StringMap *resp_headers, char **err);
bool http_post(HttpClient *hc, const char *url, const char *body_json, const StringMap *headers,
               Buffer *resp, int *status_out, StringMap *resp_headers, bool retry_rate_limit, char **err);
bool http_delete(HttpClient *hc, const char *url, const StringMap *headers,
                 Buffer *resp, int *status_out, StringMap *resp_headers, bool retry_rate_limit, char **err);
bool http_get_json(HttpClient *hc, const char *url, const char *accept, const StringMap *headers, JVal **out, char **err);
bool http_get_json_headers(HttpClient *hc, const char *url, const StringMap *headers, JVal **out, char **err);
bool http_get_json_no_retry(HttpClient *hc, const char *url, JVal **out, int *status, StringMap *rh, char **err);

// Progress bars with elapsed time and ETA.
typedef struct Progress Progress;
Progress *progress_start(const char *label, size_t total, bool quiet);
void progress_set(Progress *p, size_t current, const char *detail);
void progress_advance(Progress *p, const char *detail);
void progress_finish(Progress *p, const char *detail);

#endif
