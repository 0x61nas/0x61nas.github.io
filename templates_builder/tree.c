#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <errno.h>

#define NOB_IMPLEMENTATION
#define NOB_STRIP_PREFIX
#include "nob.h"

typedef struct Node {
    char *name;
    char *relpath;
    bool is_dir;
    struct Node *children;
    size_t child_count;
} Node;

typedef struct TreeEntry {
    char *name;
    char *relpath;
    char *prefix;
    bool is_dir;
} TreeEntry;

static void sb_append_html_escaped_buf(String_Builder *sb, const char *buf, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        switch (buf[i]) {
            case '&':  sb_append_cstr(sb, "&amp;");  break;
            case '<':  sb_append_cstr(sb, "&lt;");   break;
            case '>':  sb_append_cstr(sb, "&gt;");   break;
            case '"':  sb_append_cstr(sb, "&quot;"); break;
            case '\'': sb_append_cstr(sb, "&#39;");  break;
            default:   da_append(sb, buf[i]);
        }
    }
}

static void sb_append_url_escaped_buf(String_Builder *sb, const char *buf, size_t size)
{
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < size; ++i) {
        unsigned char c = (unsigned char)buf[i];
        bool unreserved =
            (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~' || c == '/';
        if (unreserved) {
            da_append(sb, c);
        } else {
            da_append(sb, '%');
            da_append(sb, hex[c >> 4]);
            da_append(sb, hex[c & 0x0F]);
        }
    }
}

typedef struct IgnoreList {
    char **items;
    size_t count;
} IgnoreList;

static bool ignore_contains(const IgnoreList *ignored, const char *relpath)
{
    for (size_t i = 0; i < ignored->count; ++i) {
        if (strcmp(ignored->items[i], relpath) == 0) return true;
    }
    return false;
}

static void free_ignore_list(IgnoreList *ignored)
{
    for (size_t i = 0; i < ignored->count; ++i) free(ignored->items[i]);
    free(ignored->items);
    ignored->items = NULL;
    ignored->count = 0;
}

static void collect_candidates(String_Builder *sb, const char *dirpath, const char *prefix)
{
    DIR *dir = opendir(dirpath);
    if (dir == NULL) return;

    struct dirent *d;
    while ((d = readdir(dir)) != NULL) {
        if (strcmp(d->d_name, ".") == 0 || strcmp(d->d_name, "..") == 0) continue;
        if (strcmp(d->d_name, ".git") == 0) continue;

        const char *relpath = prefix[0] ? temp_sprintf("%s/%s", prefix, d->d_name) : d->d_name;
        sb_append_cstr(sb, relpath);
        da_append(sb, '\0');

        const char *fullpath = temp_sprintf("%s/%s", dirpath, d->d_name);
        struct stat st;
        if (lstat(fullpath, &st) == 0 && S_ISDIR(st.st_mode)) {
            collect_candidates(sb, fullpath, relpath);
        }
    }
    closedir(dir);
}

static bool load_git_ignored(const char *root, IgnoreList *out)
{
    String_Builder candidates = {0};
    collect_candidates(&candidates, root, "");

    char tmpname[] = "/tmp/site-tree-ignore-XXXXXX";
    int fd = mkstemp(tmpname);
    if (fd < 0) {
        fprintf(stderr, "ERROR: could not create temporary file: %s\n", strerror(errno));
        free(candidates.items);
        return false;
    }
    size_t written = 0;
    while (written < candidates.count) {
        ssize_t n = write(fd, candidates.items + written, candidates.count - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            fprintf(stderr, "ERROR: could not write temporary file: %s\n", strerror(errno));
            close(fd);
            unlink(tmpname);
            free(candidates.items);
            return false;
        }
        written += (size_t)n;
    }
    close(fd);
    free(candidates.items);

    char outname[256];
    snprintf(outname, sizeof(outname), "/tmp/site-tree-ignore-out-%ld", (long)getpid());

    Nob_Cmd cmd = {0};
    nob_cmd_append(&cmd, "git", "-C", root, "check-ignore", "--no-index", "--stdin", "-z");
    Nob_Log_Level old_level = nob_minimal_log_level;
    nob_minimal_log_level = NOB_NO_LOGS;
    (void)nob_cmd_run(&cmd, .stdin_path = tmpname, .stdout_path = outname, .stderr_path = "/dev/null");
    nob_minimal_log_level = old_level;

    unlink(tmpname);

    String_Builder output = {0};
    if (!nob_read_entire_file(outname, &output)) {
        fprintf(stderr, "ERROR: could not read git check-ignore output\n");
        unlink(outname);
        return false;
    }
    unlink(outname);

    size_t start = 0;
    for (size_t i = 0; i < output.count; ++i) {
        if (output.items[i] != '\0') continue;
        size_t len = i - start;
        if (len > 0) {
            char *item = malloc(len + 1);
            if (item == NULL) {
                fprintf(stderr, "ERROR: out of memory\n");
                free(output.items);
                return false;
            }
            memcpy(item, output.items + start, len);
            item[len] = '\0';
            char **grown = realloc(out->items, (out->count + 1) * sizeof(*out->items));
            if (grown == NULL) {
                fprintf(stderr, "ERROR: out of memory\n");
                free(item);
                free(output.items);
                return false;
            }
            out->items = grown;
            out->items[out->count++] = item;
        }
        start = i + 1;
    }
    free(output.items);
    return true;
}

static void free_nodes(Node *nodes, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        free_nodes(nodes[i].children, nodes[i].child_count);
        free(nodes[i].name);
        free(nodes[i].relpath);
    }
    free(nodes);
}

static int compare_nodes(const void *a, const void *b)
{
    const Node *na = a;
    const Node *nb = b;
    if (na->is_dir != nb->is_dir) return na->is_dir ? -1 : 1;
    return strcmp(na->name, nb->name);
}

static bool collect_dir(const char *dirpath, const char *prefix, const IgnoreList *ignored, Node **out_nodes, size_t *out_count)
{
    DIR *dir = opendir(dirpath);
    if (dir == NULL) {
        fprintf(stderr, "ERROR: could not open directory %s: %s\n", dirpath, strerror(errno));
        return false;
    }

    Node *nodes = NULL;
    size_t count = 0;
    size_t capacity = 0;

    struct dirent *d;
    while ((d = readdir(dir)) != NULL) {
        if (strcmp(d->d_name, ".") == 0 || strcmp(d->d_name, "..") == 0) continue;
        if (strcmp(d->d_name, ".git") == 0) continue;

        const char *relpath = prefix[0] ? temp_sprintf("%s/%s", prefix, d->d_name) : d->d_name;
        if (ignore_contains(ignored, relpath)) continue;

        const char *fullpath = temp_sprintf("%s/%s", dirpath, d->d_name);
        struct stat st;
        if (lstat(fullpath, &st) != 0) {
            fprintf(stderr, "WARN: could not stat %s: %s\n", fullpath, strerror(errno));
            continue;
        }

        Node node = {0};
        node.name = strdup(d->d_name);
        node.relpath = strdup(relpath);
        if (node.name == NULL || node.relpath == NULL) {
            fprintf(stderr, "ERROR: out of memory\n");
            free(node.name);
            free(node.relpath);
            closedir(dir);
            free_nodes(nodes, count);
            return false;
        }
        node.is_dir = S_ISDIR(st.st_mode);

        if (node.is_dir) {
            if (!collect_dir(fullpath, relpath, ignored, &node.children, &node.child_count)) {
                free(node.name);
                free(node.relpath);
                closedir(dir);
                free_nodes(nodes, count);
                return false;
            }
        }

        if (count == capacity) {
            capacity = capacity == 0 ? 8 : capacity * 2;
            Node *grown = realloc(nodes, capacity * sizeof(*nodes));
            if (grown == NULL) {
                fprintf(stderr, "ERROR: out of memory\n");
                free(node.name);
                free(node.relpath);
                free_nodes(node.children, node.child_count);
                closedir(dir);
                free_nodes(nodes, count);
                return false;
            }
            nodes = grown;
        }
        nodes[count++] = node;
    }
    closedir(dir);

    qsort(nodes, count, sizeof(*nodes), compare_nodes);

    *out_nodes = nodes;
    *out_count = count;
    return true;
}

static bool flatten_nodes(const Node *nodes, size_t count, const char *prefix, TreeEntry **out, size_t *out_count, size_t *out_cap)
{
    for (size_t i = 0; i < count; ++i) {
        const Node *node = &nodes[i];
        bool last = i + 1 == count;
        const char *line_prefix = temp_sprintf("%s%s", prefix, last ? "└── " : "├── ");
        const char *child_prefix = temp_sprintf("%s%s", prefix, last ? "    " : "│   ");

        if (*out_count == *out_cap) {
            *out_cap = *out_cap == 0 ? 64 : *out_cap * 2;
            TreeEntry *grown = realloc(*out, *out_cap * sizeof(**out));
            if (grown == NULL) {
                fprintf(stderr, "ERROR: out of memory\n");
                return false;
            }
            *out = grown;
        }

        TreeEntry entry = {0};
        entry.name = node->name;
        entry.relpath = node->relpath;
        entry.prefix = strdup(line_prefix);
        entry.is_dir = node->is_dir;
        if (entry.prefix == NULL) {
            fprintf(stderr, "ERROR: out of memory\n");
            return false;
        }
        (*out)[(*out_count)++] = entry;

        if (node->is_dir) {
            if (!flatten_nodes(node->children, node->child_count, child_prefix, out, out_count, out_cap)) return false;
        }
    }
    return true;
}

static void render_entries(String_Builder *sb, const TreeEntry *entries, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        const TreeEntry *entry = &entries[i];
        sb_append_html_escaped_buf(sb, entry->prefix, strlen(entry->prefix));
        if (entry->is_dir) {
            sb_append_cstr(sb, "<span class=\"dir\">");
            sb_append_html_escaped_buf(sb, entry->name, strlen(entry->name));
            sb_append_cstr(sb, "/</span>\n");
        } else {
            sb_append_cstr(sb, "<a href=\"../");
            sb_append_url_escaped_buf(sb, entry->relpath, strlen(entry->relpath));
            sb_append_cstr(sb, "\">");
            sb_append_html_escaped_buf(sb, entry->name, strlen(entry->name));
            sb_append_cstr(sb, "</a>\n");
        }
    }
}

#define OUT(buf, size) sb_append_buf(sb, buf, size);
#define RENDER_TREE(entries, count) render_entries(sb, entries, count);

static void render_page(String_Builder *sb, const TreeEntry *entries, size_t entries_count)
{
#include "tree_page.h"
}

#undef RENDER_TREE
#undef OUT

int main(int argc, char *argv[])
{
    const char *root = argc > 1 ? argv[1] : ".";
    const char *out_dir = temp_sprintf("%s/tree", root);
    if (mkdir(out_dir, 0755) != 0 && errno != EEXIST) {
        fprintf(stderr, "ERROR: could not create %s: %s\n", out_dir, strerror(errno));
        return 1;
    }

    IgnoreList ignored = {0};
    if (!load_git_ignored(root, &ignored)) return 1;

    Node *nodes = NULL;
    size_t node_count = 0;
    if (!collect_dir(root, "", &ignored, &nodes, &node_count)) return 1;
    free_ignore_list(&ignored);

    TreeEntry *entries = NULL;
    size_t entries_count = 0;
    size_t entries_cap = 0;
    if (!flatten_nodes(nodes, node_count, "", &entries, &entries_count, &entries_cap)) return 1;

    String_Builder sb = {0};
    render_page(&sb, entries, entries_count);

    const char *output_path = temp_sprintf("%s/index.html", out_dir);
    if (!nob_write_entire_file(output_path, sb.items, sb.count)) return 1;

    printf("Generated %s with %zu entries\n", output_path, entries_count);
    return 0;
}
