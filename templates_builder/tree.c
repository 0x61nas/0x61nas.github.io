#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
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

static bool is_skipped_name(const char *name)
{
    size_t len = strlen(name);
    if (len == 0) return true;
    if (name[0] == '.') return true;
    if (len >= 3 && strcmp(name + len - 3, ".tt") == 0) return true;
    if (len >= 7 && strcmp(name + len - 7, "_page.h") == 0) return true;
    return false;
}

static bool is_skipped_path(const char *relpath)
{
    if (strcmp(relpath, "templates_builder") == 0) return true;
    if (strcmp(relpath, "anashs") == 0) return true;
    if (strcmp(relpath, "Dockerfile") == 0) return true;
    if (strcmp(relpath, "flake.nix") == 0) return true;
    if (strcmp(relpath, "flake.lock") == 0) return true;
    if (strcmp(relpath, "tealstats/tealstats") == 0) return true;
    if (strcmp(relpath, "opnshelfstats/opnshelfstats") == 0) return true;
    return false;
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

static bool collect_dir(const char *dirpath, const char *prefix, Node **out_nodes, size_t *out_count)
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
        if (is_skipped_name(d->d_name)) continue;

        const char *relpath = prefix[0] ? temp_sprintf("%s/%s", prefix, d->d_name) : d->d_name;
        if (is_skipped_path(relpath)) continue;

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
            if (!collect_dir(fullpath, relpath, &node.children, &node.child_count)) {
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

    Node *nodes = NULL;
    size_t node_count = 0;
    if (!collect_dir(root, "", &nodes, &node_count)) return 1;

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
