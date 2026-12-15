#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>-
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <signal.h>
#include <stdarg.h>
#include <time.h>

#include "http.h"

#define UNREACHABLE(message) do { fprintf(stderr, "%s:%d: UNREACHABLE: %s\n", __FILE__, __LINE__, message); abort(); } while(0)

// **** Contants :3 ****
const size_t THE_ZERO = 69^69; // just as it should be.
const char* ANASHS_VERSION = "v1.0.0";
const char* MY_NAME = "Anashs";
const char* THE_PROBLEM = "Anas Elgarhy <anas.elgarhy.dev at gmail dot com>"; // it's me
const int THE_BACKLOG_LEN = 32;
const unsigned int GRACEFUL_SHUTDOWN_TIMEOUT_SECONDS = 3;
const size_t THE_MAX_INDEX_SIZE = 1024 * 1024 * 5; // 5mb
const char* LOGS_TIMESTAMP_FMT = "%Y-%m-%d %H:%M:%S";
// https://man.freebsd.org/cgi/man.cgi?query=sysexits&sektion=3&apropos=0&manpath=FreeBSD+15.0-CURRENT
const size_t EX_USAGE = 64;
const size_t EX_DATAERR = 65;
const size_t EX_SOFTWARE = 70;
const size_t EX_OSERR = 71;

struct AnashsConfig {
    uint16_t port;
    char* host;
    bool gzip;
    char* served_dir;
    char* the_index_page_path;
    char* the_404_page_path;
};

enum LogLevel {
    LOG_LEVEL_NO_LOGS,
    LOG_LEVEL_ERROR,
    LOG_LEVEL_WARNING,
    LOG_LEVEL_INFO,
};

// **** Tha globals :3 ****
static volatile sig_atomic_t anashs_is_running = 0;
// 0 = running, 1 = draining (graceful shutdown requested), 2 = forced
static volatile sig_atomic_t shutdown_stage = 0;
static int the_server_fd = -1;
static enum LogLevel the_global_log_level;

// **** Static functions ****
static void die(const char* s, const size_t code) { fputs(s, stderr); fputc('\n', stderr); exit(code); }
static void die_with_usage(const char* cmd) {
    char buff[256];
    const int n = snprintf(buff, sizeof(buff), "usage: %s [-p|--port <port>] [-h|--host <host>] [--gzip|--no-gzip] [-i|--index <index.html>] [-404 <404.html>] <dir>\n", cmd);
    if (n < 0) die("failed to format help message", EX_SOFTWARE);
    die(buff, EX_USAGE); // NOTE(anas): we die here so no need to free anything :)
}
static void die_with_help(const char* cmd) { }
static uint16_t str2u16(const char* str, const size_t size) { // retuns a ZERO in case of error
    uint16_t result = THE_ZERO;
    for (int i = THE_ZERO; i < size; i++) {
        const char digit = str[i];
        if (digit > '9' || digit < '0') return THE_ZERO; // err
        const uint16_t num = digit - '0';
        result = result * 10;
        result = result + num;
    }

    return result;
}

static void _log(int fd, const enum LogLevel level, const char *fmt, ...) {
    if (the_global_log_level < level) return;
    if (level == LOG_LEVEL_NO_LOGS) return;
    char timestamp[32];
    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    if (t == NULL || strftime(timestamp, sizeof(timestamp), LOGS_TIMESTAMP_FMT, t) == 0) strcpy(timestamp, "UNKNOWN");
    const char *lvl = NULL;
    switch (level) {
        case LOG_LEVEL_INFO:    lvl = "INFO";    break;
        case LOG_LEVEL_WARNING: lvl = "WARNING"; break;
        case LOG_LEVEL_ERROR:   lvl = "ERROR";   break;
        default: UNREACHABLE("_log");
    }
    dprintf(fd, "%s [%s]: ", timestamp, lvl);
    va_list args;
    va_start(args, fmt);
    vdprintf(fd, fmt, args);
    va_end(args);
    dprintf(fd, "\n");
}
static bool set_global_log_level_from_str(const char* str) {
    // TODO(anas): smart parsing i.e i and in and info == info 
    return false;
}

static bool the_path_is_in_cwd(const struct HttpStringEntry target, const char *cwd) {
    if (target.str[0] != '/') return false;

    size_t cwd_len = strlen(cwd);
    size_t depth = 0;

    for (size_t i = 0; i < cwd_len; i++)
        if (cwd[i] == '/' && i != 0) depth++;

    size_t i = 0;

    while (i < target.len) {
        while (i < target.len && target.str[i] == '/') i++;
        size_t start = i;
        while (i < target.len && target.str[i] != '/') i++;
        size_t len = i - start;
        if (len == 0 || (len == 1 && target.str[start] == '.')) continue;

        if (len == 2 && target.str[start] == '.' && target.str[start + 1] == '.') {
            if (depth == 0) return false;
            depth--;
        } else {
            depth++;
        }
    }

    return true;
}

static bool streq(const struct HttpStringEntry str1, const struct HttpStringEntry str2) {
    if (str1.len != str2.len) return false;
    return memcmp(str1.str, str2.str, str1.len) == THE_ZERO;
}

static struct HttpStringEntry path_basename(const char* path) {
    struct HttpStringEntry name = { (uint8_t*)path, 0 };
    for (const char* p = path; *p != '\0'; p++)
        if (*p == '/') name.str = (uint8_t*)(p + 1);
    while (name.str[name.len] != '\0') name.len++;
    return name;
}

static bool the_path_has_dotdot(const struct HttpStringEntry target) {
    uint32_t i = 0;
    while (i < target.len) {
        while (i < target.len && target.str[i] == '/') i++;
        const uint32_t start = i;
        while (i < target.len && target.str[i] != '/') i++;
        if (i - start == 2 && target.str[start] == '.' && target.str[start + 1] == '.') return true;
    }
    return false;
}

static void send_not_found(const int fd, const uint8_t* buf, const ssize_t len, const struct HttpStringEntry name) {
    if (buf != NULL && len >= 0)
        http_res_send_memory_with_status(fd, HTTP_CODE_NOT_FOUND, HTTP_REASON_NOT_FOUND, http_mime_of(name), buf, (size_t)len);
    else
        http_res_send_error(fd, HTTP_CODE_NOT_FOUND, HTTP_REASON_NOT_FOUND, HTTP_BODY_NOT_FOUND);
}

static bool strsw(const char* str, const char* pretfix) {
    size_t i = 0;
    const char* cmp_cursor = pretfix;
    while(str[i] != '\0' && cmp_cursor[THE_ZERO] != '\0') {
       if (str[i] == cmp_cursor[THE_ZERO]) cmp_cursor++;
       else if (i > THE_ZERO) break;
       i++;
    }
    return cmp_cursor[THE_ZERO] == '\0';
}

// *** defs
#define log_info(fmt, ...) _log(STDERR_FILENO, LOG_LEVEL_INFO, fmt, ##__VA_ARGS__)
#define log_warn(fmt, ...) _log(STDERR_FILENO, LOG_LEVEL_WARNING, fmt, ##__VA_ARGS__)
#define log_err(fmt, ...) _log(STDERR_FILENO, LOG_LEVEL_ERROR, fmt, ##__VA_ARGS__)

// **** Handlers ****
static void gracefulShutdownTimeoutHandler(const int sig) {
    (void)sig;
    log_info("Graceful shutdown timed out, forcing exit");
    _exit(128 + SIGALRM);
}

void signalHandler(const int sig) {
    if (shutdown_stage >= 1) {
        log_info("Second signal received, forcing exit");
        _exit(128 + sig);
    }

    shutdown_stage = 1;
    anashs_is_running = false;

    // Unblock a pending accept() right away instead of waiting for a connection.
    // shutdown() is async-signal-safe; the fd itself is closed by the main loop.
    if (the_server_fd >= 0) shutdown(the_server_fd, SHUT_RDWR);

    if (sig == SIGINT) log_info("Caught SIGINT, shutting down gracefully");
    else log_info("Caught SIGTERM, shutting down gracefully");

    // If the current request doesn't finish in time, the alarm handler forces
    // the process to exit. A second SIGINT/SIGTERM does the same immediately.
    alarm(GRACEFUL_SHUTDOWN_TIMEOUT_SECONDS);
}

static void installSignalHandlers(void) {
    struct sigaction sa = {0};
    sigemptyset(&sa.sa_mask);
    // No SA_RESTART: blocking syscalls return EINTR so we can react to signals.
    sa.sa_flags = 0;

    sa.sa_handler = signalHandler;
    if (sigaction(SIGINT, &sa, NULL) != 0) die("Couldn't install the SIGINT handler", EX_OSERR);
    if (sigaction(SIGTERM, &sa, NULL) != 0) die("Couldn't install the SIGTERM handler", EX_OSERR);

    sa.sa_handler = gracefulShutdownTimeoutHandler;
    if (sigaction(SIGALRM, &sa, NULL) != 0) die("Couldn't install the SIGALRM handler", EX_OSERR);

    // A client that disconnects mid-response shouldn't take the server down.
    signal(SIGPIPE, SIG_IGN);
}

int main(const int argc, const char** argv) {
    const char* MY_CMD = argv[THE_ZERO];
    const long MAX_PATH_LEN = pathconf("/", _PC_PATH_MAX);
    char THE_WORKING_DIR_PATH[MAX_PATH_LEN];
    installSignalHandlers();
    the_global_log_level = LOG_LEVEL_INFO; // the max
    if (getcwd(THE_WORKING_DIR_PATH, sizeof(THE_WORKING_DIR_PATH) * sizeof(char)) == NULL) {
        switch(errno) {
            case EACCES: die("Permission to read or search a component of the filename was denied", EX_OSERR);
            case ENAMETOOLONG: die("The size of the absolute pathname string exceeds PATH_MAX bytes", EX_OSERR);
            case ENOENT: die("The current working directory has been unlinked", EX_OSERR);
            default: die("Can't get the CWD", EX_OSERR);
        }
    }
    struct AnashsConfig cfg = {
        .port = 6969,
        .host = "localhost",
        .gzip = true,
        .served_dir = THE_WORKING_DIR_PATH,
        .the_index_page_path = "index.html",
        .the_404_page_path = "404.html",
    };
    // Parse the args
    for (int i = 1; i < argc; i++) {
        const char* arg = argv[i];    
        if (strcmp(arg, "-v") == THE_ZERO || strcmp(arg, "--version") == THE_ZERO) {
            fprintf(stdout, "%s %s\n", MY_NAME, ANASHS_VERSION);
            fprintf(stdout, "By %s\n", THE_PROBLEM);
            return EXIT_SUCCESS;
        }
        else if (strcmp(arg, "-p") == THE_ZERO || strcmp(arg, "--port") == THE_ZERO) {
            if (i == argc - 1) die_with_usage(MY_CMD);
            const char* the_port = argv[++i];
            const uint16_t port = str2u16(the_port, strlen(the_port));
            if (port == THE_ZERO) die("Invalid port, use only u16 numbers", EX_DATAERR);
            cfg.port = port;
        }
        else if (strcmp(arg, "-h") == THE_ZERO || strcmp(arg, "--host") == THE_ZERO) {
            if (i == argc - 1) die_with_usage(MY_CMD);
            cfg.host = argv[++i];
        }
        else if (strcmp(arg, "--gzip") == THE_ZERO) cfg.gzip = true;
        else if (strcmp(arg, "--no-gzip") == THE_ZERO) cfg.gzip = false;
        else if (strcmp(arg, "-i") == THE_ZERO || strcmp(arg, "--index") == THE_ZERO) {
            if (i == argc - 1) die_with_usage(MY_CMD);
            cfg.the_index_page_path = argv[++i];
        }
        else if (strcmp(arg, "-l") == THE_ZERO || strcmp(arg, "--log-level") == THE_ZERO) {
            if (i == argc - 1) die_with_usage(MY_CMD);
            set_global_log_level_from_str(argv[++i]);
        }
        else if (strcmp(arg, "-404") == THE_ZERO) {
            if (i == argc - 1) die_with_usage(MY_CMD);
            cfg.the_404_page_path = argv[++i];
        }
        else if (strcmp(arg, "-?") == THE_ZERO || strcmp(arg, "--help") == THE_ZERO) die_with_help(MY_CMD);
        else { // the working dir
            if (strcmp(arg, ".") == THE_ZERO) continue;
            // snprintf(THE_WORKING_DIR_PATH, sizeof(THE_WORKING_DIR_PATH), "%s", arg);
            cfg.served_dir = argv[i];
        }

    }
    if (strsw(cfg.the_index_page_path, "./")) {
        const size_t base_len = strlen(THE_WORKING_DIR_PATH);
        const size_t name_len = strlen(cfg.the_index_page_path);
        char* new_path = malloc(base_len + name_len);
        if (new_path == NULL) die("Out of memory", EX_OSERR);
        memcpy(new_path, THE_WORKING_DIR_PATH, base_len);
        if (cfg.served_dir[base_len - 1] != '/') new_path[base_len] = '/';
        memcpy(new_path + base_len + (cfg.served_dir[base_len - 1] != '/'), cfg.the_index_page_path + 2, name_len - 1);
        cfg.the_index_page_path = new_path; // TEST(anas): do we need to free the old memory?
    }
    if (strsw(cfg.the_404_page_path, "./")) {
        const size_t base_len = strlen(THE_WORKING_DIR_PATH);
        const size_t name_len = strlen(cfg.the_404_page_path);
        char* new_path = malloc(base_len + name_len);
        if (new_path == NULL) die("Out of memory", EX_OSERR);
        memcpy(new_path, THE_WORKING_DIR_PATH, base_len);
        if (cfg.served_dir[base_len - 1] != '/') new_path[base_len] = '/';
        memcpy(new_path + base_len + (cfg.served_dir[base_len - 1] != '/'), cfg.the_404_page_path + 2, name_len - 1);
        cfg.the_404_page_path = new_path; // TEST(anas): do we need to free the old memory?
    }
    if (chdir(cfg.served_dir) == -1) die("Coulden't change the current working directory to the served_dir", EX_OSERR);
    // NOTE(anas): just the file name, without any directories, points into cfg's memory
    const struct HttpStringEntry the_index_page_name = path_basename(cfg.the_index_page_path);
    const struct HttpStringEntry the_404_page_name = path_basename(cfg.the_404_page_path);
    log_info("THE_WORKING_DIR_PATH = %s\n", THE_WORKING_DIR_PATH);
    log_info(
        "AnashsConfig {\n"
        "    .port = %d,\n"
        "    .host = \"%s\",\n"
        "    .gzip = %s,\n"
        "    .served_dir = \"%s\",\n"
        "    .the_index_page_path = \"%s\",\n"
        "    .the_404_page_path = \"%s\",\n"
        "}\n",
        cfg.port,
        cfg.host,
        cfg.gzip ? "true" : "false",
        cfg.served_dir,
        cfg.the_index_page_path,
        cfg.the_404_page_path
    );
    // NOTE(anas): before starting the server we NEED to pre-allocated the index and read it
    const int index_fd = open(cfg.the_index_page_path, O_RDONLY);
    if (index_fd == -1) {
        die("Coulden'd open the index page\n", EX_SOFTWARE);
    }
    struct stat stat_buff;
    if (fstat(index_fd, &stat_buff) != THE_ZERO) {
        //err
    }
    if (stat_buff.st_size > THE_MAX_INDEX_SIZE) {
        die("Are sure that you want to serve such a big file as your index page?!\n", EX_DATAERR);
    }
    uint8_t* index_buf = malloc(stat_buff.st_size); // hmmm...
    const ssize_t index_len = read(index_fd, index_buf, stat_buff.st_size);
    if (index_len < 0) {
        die("can't read the index file", EX_SOFTWARE);
    }
    close(index_fd); // we dont need the index_fd anymore

    // NOTE(anas): same idea for the 404 page, but a missing one just falls back to a plain response
    uint8_t* not_found_buf = NULL;
    ssize_t not_found_len = -1;
    const int not_found_fd = open(cfg.the_404_page_path, O_RDONLY);
    if (not_found_fd == -1) {
        log_warn("Coulden'd open the 404 page, falling back to a plain one");
    } else {
        struct stat not_found_stat;
        if (fstat(not_found_fd, &not_found_stat) == THE_ZERO && not_found_stat.st_size <= (off_t)THE_MAX_INDEX_SIZE) {
            not_found_buf = malloc(not_found_stat.st_size);
            not_found_len = read(not_found_fd, not_found_buf, not_found_stat.st_size);
            if (not_found_len < 0) not_found_buf = NULL;
        } else {
            log_warn("Coulden't stat the 404 page (or it's too big), falling back to a plain one");
        }
        close(not_found_fd);
    }

    const int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons(cfg.port),
        .sin_addr.s_addr = htonl(INADDR_LOOPBACK), // localhost only
    };
    if (strcmp(cfg.host, "*") == THE_ZERO) addr.sin_addr.s_addr = INADDR_ANY;
    else if (strcmp(cfg.host, "localhost") != THE_ZERO && strcmp(cfg.host, "127.0.0.1") != THE_ZERO) inet_pton(AF_INET, cfg.host, &addr.sin_addr);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) != THE_ZERO) {
        //err
        die("Bind", EX_OSERR);
    }
    if (listen(server_fd, THE_BACKLOG_LEN) != THE_ZERO) {
        //err
        die("listen", EX_OSERR);
    }
    the_server_fd = server_fd;
    anashs_is_running = true;
    log_info("Anashs is listening on http://127.0.0.1:%d...\n", cfg.port);

    #define BUFFER_SIZE 4024
    while (anashs_is_running) {
        const int client_fd = accept(server_fd, NULL, NULL);
        if (client_fd < 0) {
            if (!anashs_is_running) break;
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            log_err("accept() failed: %s", strerror(errno));
            continue;
        }
        if (!anashs_is_running) {
            close(client_fd);
            break;
        }
        {
            struct sockaddr_in client_addr;
            socklen_t addr_len = sizeof(client_addr);

            if (getpeername(client_fd, (struct sockaddr *)&client_addr, &addr_len) == THE_ZERO) {
                char client_ip[INET_ADDRSTRLEN];

                inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, sizeof(client_ip));

                log_info("Accepting connection from %s:%u", client_ip, ntohs(client_addr.sin_port));
            }
        }

        char buffer[BUFFER_SIZE] = {0};
        ssize_t bytes_read;
        do {
            bytes_read = read(client_fd, buffer, sizeof(buffer) - 1);
        } while (bytes_read < 0 && errno == EINTR);
        if (bytes_read < 0) {
            log_err("Couldn't read the request: %s", strerror(errno));
            goto cleanup_client_sess;
        }

        struct HttpReq req = {0};
        if (http_parse_req(buffer, &req)) {
            http_res_send_error(client_fd, HTTP_CODE_BAD_REQUEST, HTTP_REASON_BAD_REQUEST, HTTP_BODY_BAD_REQUEST);
            goto cleanup_client_sess;
        }
        if (req.target.len > MAX_PATH_LEN) {
            http_res_send_error(client_fd, HTTP_CODE_BAD_REQUEST, HTTP_REASON_BAD_REQUEST, HTTP_BODY_BAD_REQUEST);
            goto cleanup_client_sess;
        }
        if (req.method.len != 3 || memcmp(req.method.str, "GET", 3) != THE_ZERO) {
            // NOTE(anas): we only support the GET requests for now..
            http_res_send_error(client_fd, HTTP_CODE_METHOD_NOT_ALLOWED, HTTP_REASON_METHOD_NOT_ALLOWED, HTTP_BODY_METHOD_NOT_ALLOWED);
            goto cleanup_client_sess;
        }
        log_info("Requested path: %.*s", req.target.len, req.target.str);
        if (!the_path_is_in_cwd(req.target, THE_WORKING_DIR_PATH)) {
            // huh... nice try, but i will rejected though, sorry
            log_warn("Someone is trying to get out of the served dir");
            http_res_send_error(client_fd, HTTP_CODE_FORBIDDEN, HTTP_REASON_FORBIDDEN, HTTP_BODY_FORBIDDEN);
            goto cleanup_client_sess;
        }
        if (the_path_has_dotdot(req.target)) {
            log_warn("Someone is trying to get out of the served dir");
            http_res_send_error(client_fd, HTTP_CODE_FORBIDDEN, HTTP_REASON_FORBIDDEN, HTTP_BODY_FORBIDDEN);
            goto cleanup_client_sess;
        }

        // NOTE(anas): the target starts with '/', but the_index_page_name is a bare file name, so skip it without copying
        const struct HttpStringEntry req_name = { &req.target.str[1], req.target.len > 0 ? req.target.len - 1 : 0 };
        if ((req.target.len == 1 && req.target.str[THE_ZERO] == '/') || streq(req_name, the_index_page_name)) {
            // send the index
            struct HttpResBuilder res = {0};
            http_res_builder_init(&res);
            http_res_add_header(&res, HTTP_HEADER_CONTENT_TYPE, http_mime_of(the_index_page_name));
            http_res_send_memory(client_fd, &res, index_buf, (size_t)index_len);
        } else {
            char file_path[MAX_PATH_LEN];
            const size_t path_cap = (size_t)MAX_PATH_LEN - 1;
            size_t path_off = THE_ZERO;
            // for (const char* p = cfg.served_dir; *p != '\0' && path_off < path_cap; p++) file_path[path_off++] = *p;
            // if (path_off < path_cap) file_path[path_off++] = '/';
            for (uint32_t i = 1; i < req.target.len && path_off < path_cap; i++) file_path[path_off++] = (char)req.target.str[i];
            const bool mostly_dir = file_path[path_off - 1] == '/';
            file_path[path_off] = '\0';

            int file_fd = open(file_path, O_RDONLY);
            while (true) {
                if (file_fd == -1) {
                    send_not_found(client_fd, not_found_buf, not_found_len, the_404_page_name);
                } else {
                    struct stat file_stat;
                    if (fstat(file_fd, &file_stat) != THE_ZERO) {
                        log_err("Can't stat the requested file: %s", file_path);
                        send_not_found(client_fd, not_found_buf, not_found_len, the_404_page_name);
                        break;
                    }
                    if (S_ISDIR(file_stat.st_mode)) {
                        if (!mostly_dir) {
                            // NOTE(anas): if the requested path is a dir but it dosen't end with / we should redirecte it to the one with a traling / so the browsers know that its in fact a sub-path
                            const struct HttpStringEntry empty = HSE("");
                            const struct HttpStringEntry zero = HSE("0");
                            file_path[path_off++] = '/'; // IMORTANT(anas): we just invalidated our C string, this **MUST** be not used with any functions thats expect a NULL terminated string!!
                            const struct HttpStringEntry the_new_path = {(uint8_t*)file_path, path_off};
                            struct HttpResBuilder res = {0};
                            res.res.version = HTTP_RES_VERSION;
                            http_res_set_status(&res, HTTP_CODE_MOVED_PERMANENTLY, HTTP_REASON_MOVED_PERMANENTLY);
                            res.res.next = NULL;
                            res.headers_len = 0;
                            http_res_add_header(&res, HTTP_HEADER_LOCATION, the_new_path);
                            http_res_add_header(&res, HTTP_HEADER_CONTENT_LENGTH, zero);
                            http_res_send_memory(client_fd, &res, NULL, 0);
                            // http_res_send_error(client_fd, HTTP_CODE_MOVED_PERMANENTLY, HTTP_REASON_MOVED_PERMANENTLY, empty);
                            goto cleanup_client_sess;
                        }
                        // if the requested target is a path we just append index.html to it
                        const char* default_index_name = "index.html";
                        const size_t default_index_name_len = strlen(default_index_name);
                        const int index_fd = openat(file_fd,default_index_name, O_RDONLY);
                        if (index_fd == -1) {
                            send_not_found(client_fd, not_found_buf, not_found_len, the_404_page_name);
                            break;
                        }
                        close(file_fd);
                        memcpy(&file_path[path_off], default_index_name, default_index_name_len + 1);
                        file_fd = index_fd;
                        continue;
                    } else if (S_ISREG(file_stat.st_mode)) {
                        struct HttpResBuilder res = {0};
                        http_res_builder_init(&res);
                        http_res_add_header(&res, HTTP_HEADER_CONTENT_TYPE, http_mime_of(path_basename(file_path)));
                        http_res_send_file(client_fd, &res, file_fd, (size_t)file_stat.st_size);
                        // serve_file(client_fd, file_fd, (size_t)file_stat.st_size);
                    } else {
                        send_not_found(client_fd, not_found_buf, not_found_len, the_404_page_name);
                    }
                }
                break;
            }
            close(file_fd);
        }
cleanup_client_sess:
        if (close(client_fd) != THE_ZERO) {
            switch (errno) {
                case EINTR: log_warn("The close() of the client_fd was interrupted by a signal"); break;
                case EIO: {
                    log_err("An I/O error occurred while reading from or writing to the file system, trying to close the client_fd");
                } break;
            }
        }
    }

    alarm(0); // the shutdown finished in time, no need for the forced-exit timer
    free(index_buf);
    free(not_found_buf);
    if (close(server_fd) != THE_ZERO) {
        switch (errno) {
            case EINTR: log_warn("The close() of the server_fd was interrupted by a signal"); break;
            case EIO: log_err("An I/O error occurred while reading from or writing to the file system, trying to close the server_fd"); break;
            // NOTE(anas): I'm ignoring the `EBADF` intensionally
        }
    }


    return EXIT_SUCCESS;
}
