#ifndef _HTTP_THE_HEADER
#define _HTTP_THE_HEADER

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>

#define CRLF \r\n
#define HTTP_METHODS_NUM 8
#define HTTP_VERSIONS_NUM 2
#define HSE(s) { (uint8_t*)(s), sizeof(s) - 1 }
#define HTTP_RES_MAX_HEADERS 8
#define HTTP_RES_HEAD_BUF_SIZE 1024
#define HTTP_BODY_CHUNK_SIZE 4096


struct HttpStringEntry {
    uint8_t* str;
    uint32_t len;
};

enum HttpMethod {
    HTTP_METHODS_OPTIONS,
    HTTP_METHODS_GET,
    HTTP_METHODS_HEAD,
    HTTP_METHODS_POST,
    HTTP_METHODS_PUT,
    HTTP_METHODS_DELETE,
    HTTP_METHODS_TRACE,
    HTTP_METHODS_CONNECT,
};

enum HttpVersion {
    HTTP_1_1,
    HTTP_2_2,
};

struct HttpMimeEntry {
    struct HttpStringEntry ext;
    struct HttpStringEntry mime;
};

struct HttpMsg {
    struct HttpStringEntry part_1; // Method field for request, Version field for response
    struct HttpStringEntry part_2; // Path field for request, Code field for response
    struct HttpStringEntry part_3; // Version field for request, Reason field for response
    uint8_t* next; // the haders and the body
};

struct HttpReq {
    struct HttpStringEntry method;
    struct HttpStringEntry target;
    struct HttpStringEntry version;
    uint8_t* next; // the haders and the body
};

struct HttpRes {
    struct HttpStringEntry version;
    struct HttpStringEntry code;
    struct HttpStringEntry reason;
    uint8_t* next; // the haders and the body
};

struct HttpHeader {
    struct HttpStringEntry name;
    struct HttpStringEntry value;
};

struct HttpResBuilder {
    struct HttpRes res;
    struct HttpHeader headers[HTTP_RES_MAX_HEADERS];
    size_t headers_len;
};

const struct HttpStringEntry HTTP_METHODS[HTTP_METHODS_NUM] = { { "OPTIONS", 7 }, { "GET", 3 }, { "HEAD", 4 }, { "POST" , 4 },
                                                         { "PUT", 3},{ "DELETE", 6}, { "TRACE", 5}, { "CONNECT", 7} };
const struct HttpStringEntry HTTP_VERSIONS[HTTP_VERSIONS_NUM] = { HSE("HTTP/1.1"), HSE("HTTP/2.2"), };

static const struct HttpStringEntry HTTP_RES_VERSION = HSE("HTTP/1.1");
static const struct HttpStringEntry HTTP_SPACE = HSE(" ");
static const struct HttpStringEntry HTTP_CRLF = HSE("\r\n");
static const struct HttpStringEntry HTTP_HEADER_SEP = HSE(": ");
static const struct HttpStringEntry HTTP_HEADER_LOCATION = HSE("Location");
static const struct HttpStringEntry HTTP_HEADER_DATE = HSE("Date");
static const struct HttpStringEntry HTTP_HEADER_CONTENT_TYPE = HSE("Content-Type");
static const struct HttpStringEntry HTTP_HEADER_CONTENT_LENGTH = HSE("Content-Length");
static const struct HttpStringEntry HTTP_HEADER_CONNECTION = HSE("Connection");
static const struct HttpStringEntry HTTP_HEADER_CLOSE = HSE("close");

static const struct HttpStringEntry HTTP_CODE_OK = HSE("200");
static const struct HttpStringEntry HTTP_REASON_OK = HSE("OK");
static const struct HttpStringEntry HTTP_CODE_MOVED_PERMANENTLY = HSE("301");
static const struct HttpStringEntry HTTP_REASON_MOVED_PERMANENTLY = HSE("Moved Permanently");
static const struct HttpStringEntry HTTP_CODE_BAD_REQUEST = HSE("400");
static const struct HttpStringEntry HTTP_REASON_BAD_REQUEST = HSE("Bad Request");
static const struct HttpStringEntry HTTP_CODE_FORBIDDEN = HSE("403");
static const struct HttpStringEntry HTTP_REASON_FORBIDDEN = HSE("Forbidden");
static const struct HttpStringEntry HTTP_CODE_NOT_FOUND = HSE("404");
static const struct HttpStringEntry HTTP_REASON_NOT_FOUND = HSE("Not Found");
static const struct HttpStringEntry HTTP_CODE_METHOD_NOT_ALLOWED = HSE("405");
static const struct HttpStringEntry HTTP_REASON_METHOD_NOT_ALLOWED = HSE("Method Not Allowed");
static const struct HttpStringEntry HTTP_CODE_SERVER_ERROR = HSE("500");
static const struct HttpStringEntry HTTP_REASON_SERVER_ERROR = HSE("Internal Server Error");

static const struct HttpStringEntry HTTP_BODY_BAD_REQUEST = HSE("Bad Request");
static const struct HttpStringEntry HTTP_BODY_FORBIDDEN = HSE("Forbidden");
static const struct HttpStringEntry HTTP_BODY_NOT_FOUND = HSE("Not Found");
static const struct HttpStringEntry HTTP_BODY_METHOD_NOT_ALLOWED = HSE("Method Not Allowed");
static const struct HttpStringEntry HTTP_BODY_SERVER_ERROR = HSE("Internal Server Error");

static const struct HttpStringEntry HTTP_MIME_DEFAULT = HSE("application/octet-stream");
static const struct HttpStringEntry HTTP_MIME_TEXT_PLAIN = HSE("text/plain; charset=utf-8");
static const struct HttpMimeEntry HTTP_MIME_TYPES[] = {
    { HSE("html"), HSE("text/html; charset=utf-8") },
    { HSE("htm"),  HSE("text/html; charset=utf-8") },
    { HSE("css"),  HSE("text/css; charset=utf-8") },
    { HSE("js"),   HSE("text/javascript; charset=utf-8") },
    { HSE("json"), HSE("application/json; charset=utf-8") },
    { HSE("txt"),  HSE("text/plain; charset=utf-8") },
    { HSE("csv"),  HSE("text/csv; charset=utf-8") },
    { HSE("xml"),  HSE("application/xml; charset=utf-8") },
    { HSE("png"),  HSE("image/png") },
    { HSE("jpg"),  HSE("image/jpeg") },
    { HSE("jpeg"), HSE("image/jpeg") },
    { HSE("gif"),  HSE("image/gif") },
    { HSE("svg"),  HSE("image/svg+xml") },
    { HSE("webp"), HSE("image/webp") },
    { HSE("ico"),  HSE("image/x-icon") },
    { HSE("mp3"),  HSE("audio/mpeg") },
    { HSE("wav"),  HSE("audio/wav") },
    { HSE("mp4"),  HSE("video/mp4") },
    { HSE("webm"), HSE("video/webm") },
    { HSE("pdf"),  HSE("application/pdf") },
    { HSE("wasm"), HSE("application/wasm") },
};

bool _http_parse_msg(const char* buf, struct HttpMsg* msg) {
    assert(msg->part_1.len == 0);
    assert(msg->part_2.len == 0);
    assert(msg->part_3.len == 0);
    size_t offset = 0;
    msg->part_1.str = buf;
    while (buf[offset + 1] != EOF && buf[offset++] != ' ') msg->part_1.len++;
    if (msg->part_1.len == 0 || buf[offset] == ' ' || buf[offset] == '\r' || buf[offset] == '\n') return true;
    msg->part_2.str = &buf[offset];
    while (buf[offset + 1] != EOF && buf[offset++] != ' ') msg->part_2.len++;
    if (msg->part_2.len == 0 || buf[offset] == ' ' || buf[offset] == '\r' || buf[offset] == '\n') return true;
    msg->part_3.str = &buf[offset];
    while (buf[offset + 1] != EOF && buf[offset++] != '\r') msg->part_3.len++;
    if (msg->part_2.len == 0 || buf[offset] != '\n') return true;
    msg->next = &buf[offset];

    return false;
}

bool http_parse_req(const char* buf, struct HttpReq* req) {
    if (_http_parse_msg(buf, (struct HttpMsg*) req)) return true; // TODO(anas): set an err flag?
    return false;
}

static bool http_str_eq_ci(const struct HttpStringEntry a, const struct HttpStringEntry b) {
    if (a.len != b.len) return false;
    for (uint32_t i = 0; i < a.len; i++) {
        uint8_t ca = a.str[i];
        uint8_t cb = b.str[i];
        if (ca >= 'A' && ca <= 'Z') ca = (uint8_t)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (uint8_t)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

static struct HttpStringEntry http_mime_of(const struct HttpStringEntry path) {
    uint32_t seg_start = 0;
    for (uint32_t i = 0; i < path.len; i++)
        if (path.str[i] == '/') seg_start = i + 1;

    uint32_t dot = path.len;
    for (uint32_t i = path.len; i > seg_start; i--)
        if (path.str[i - 1] == '.') { dot = i; break; }

    if (dot == path.len || dot == seg_start + 1) return HTTP_MIME_DEFAULT;

    const struct HttpStringEntry ext = { &path.str[dot], path.len - dot };
    for (size_t i = 0; i < sizeof(HTTP_MIME_TYPES) / sizeof(HTTP_MIME_TYPES[0]); i++)
        if (http_str_eq_ci(ext, HTTP_MIME_TYPES[i].ext)) return HTTP_MIME_TYPES[i].mime;

    return HTTP_MIME_DEFAULT;
}

static void http_res_builder_init(struct HttpResBuilder* b) {
    b->res.version = HTTP_RES_VERSION;
    b->res.code = HTTP_CODE_OK;
    b->res.reason = HTTP_REASON_OK;
    b->res.next = NULL;
    b->headers_len = 0;
}

static void http_res_set_status(struct HttpResBuilder* b, const struct HttpStringEntry code, const struct HttpStringEntry reason) {
    b->res.code = code;
    b->res.reason = reason;
}

static bool http_res_add_header(struct HttpResBuilder* b, const struct HttpStringEntry name, const struct HttpStringEntry value) {
    if (b->headers_len >= HTTP_RES_MAX_HEADERS) return false;
    b->headers[b->headers_len].name = name;
    b->headers[b->headers_len].value = value;
    b->headers_len++;
    return true;
}

static void http_res_append(uint8_t* dst, size_t* off, const size_t cap, const uint8_t* src, const size_t len) {
    for (size_t i = 0; i < len && *off + i < cap; i++) dst[(*off)++] = src[i];
}

static size_t http_uint_to_str(uint8_t* dst, uint64_t n) {
    uint8_t tmp[32];
    size_t len = 0;
    if (n == 0) { dst[0] = '0'; return 1; }
    while (n > 0) { tmp[len++] = (uint8_t)('0' + (n % 10)); n /= 10; }
    for (size_t i = 0; i < len; i++) dst[i] = tmp[len - 1 - i];
    return len;
}

static bool http_write_all(const int fd, const uint8_t* buf, size_t len) {
    while (len > 0) {
        const ssize_t n = write(fd, buf, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        buf += n;
        len -= (size_t)n;
    }
    return true;
}

static bool http_res_write_head(const int fd, const struct HttpResBuilder* b, const size_t body_len) {
    uint8_t head[HTTP_RES_HEAD_BUF_SIZE];
    size_t off = 0;

    http_res_append(head, &off, sizeof(head), b->res.version.str, b->res.version.len);
    http_res_append(head, &off, sizeof(head), HTTP_SPACE.str, HTTP_SPACE.len);
    http_res_append(head, &off, sizeof(head), b->res.code.str, b->res.code.len);
    http_res_append(head, &off, sizeof(head), HTTP_SPACE.str, HTTP_SPACE.len);
    http_res_append(head, &off, sizeof(head), b->res.reason.str, b->res.reason.len);
    http_res_append(head, &off, sizeof(head), HTTP_CRLF.str, HTTP_CRLF.len);

    for (size_t i = 0; i < b->headers_len; i++) {
        http_res_append(head, &off, sizeof(head), b->headers[i].name.str, b->headers[i].name.len);
        http_res_append(head, &off, sizeof(head), HTTP_HEADER_SEP.str, HTTP_HEADER_SEP.len);
        http_res_append(head, &off, sizeof(head), b->headers[i].value.str, b->headers[i].value.len);
        http_res_append(head, &off, sizeof(head), HTTP_CRLF.str, HTTP_CRLF.len);
    }

    http_res_append(head, &off, sizeof(head), HTTP_HEADER_CONTENT_LENGTH.str, HTTP_HEADER_CONTENT_LENGTH.len);
    http_res_append(head, &off, sizeof(head), HTTP_HEADER_SEP.str, HTTP_HEADER_SEP.len);
    uint8_t len_str[32];
    const size_t len_str_len = http_uint_to_str(len_str, body_len);
    http_res_append(head, &off, sizeof(head), len_str, len_str_len);
    http_res_append(head, &off, sizeof(head), HTTP_CRLF.str, HTTP_CRLF.len);

    http_res_append(head, &off, sizeof(head), HTTP_HEADER_CONNECTION.str, HTTP_HEADER_CONNECTION.len);
    http_res_append(head, &off, sizeof(head), HTTP_HEADER_SEP.str, HTTP_HEADER_SEP.len);
    http_res_append(head, &off, sizeof(head), HTTP_HEADER_CLOSE.str, HTTP_HEADER_CLOSE.len);
    http_res_append(head, &off, sizeof(head), HTTP_CRLF.str, HTTP_CRLF.len);
    http_res_append(head, &off, sizeof(head), HTTP_CRLF.str, HTTP_CRLF.len);

    return http_write_all(fd, head, off);
}

static bool http_res_send_memory(const int fd, const struct HttpResBuilder* b, const uint8_t* body, const size_t body_len) {
    if (!http_res_write_head(fd, b, body_len)) return false;
    return http_write_all(fd, body, body_len);
}

static bool http_res_send_file(const int fd, const struct HttpResBuilder* b, const int file_fd, size_t body_len) {
    if (!http_res_write_head(fd, b, body_len)) return false;
    uint8_t chunk[HTTP_BODY_CHUNK_SIZE];
    while (body_len > 0) {
        const size_t want = body_len < sizeof(chunk) ? body_len : sizeof(chunk);
        const ssize_t n = read(file_fd, chunk, want);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        if (!http_write_all(fd, chunk, (size_t)n)) return false;
        body_len -= (size_t)n;
    }
    return true;
}

static bool http_res_send_memory_with_status(const int fd, const struct HttpStringEntry code, const struct HttpStringEntry reason, const struct HttpStringEntry mime, const uint8_t* body, const size_t body_len) {
    struct HttpResBuilder b = {0};
    http_res_builder_init(&b);
    http_res_set_status(&b, code, reason);
    http_res_add_header(&b, HTTP_HEADER_CONTENT_TYPE, mime);
    return http_res_send_memory(fd, &b, body, body_len);
}

static void http_res_send_error(const int fd, const struct HttpStringEntry code, const struct HttpStringEntry reason, const struct HttpStringEntry body) {
    http_res_send_memory_with_status(fd, code, reason, HTTP_MIME_TEXT_PLAIN, body.str, body.len);
}

#endif // _HTTP_THE_HEADER
