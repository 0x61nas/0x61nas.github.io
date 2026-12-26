#ifndef CLI_FLAGS_H
#define CLI_FLAGS_H

typedef struct CliBoolFlag {
    const char *name;
    bool *value;
} CliBoolFlag;

static bool cli_parse_bool_text(const char *s, bool *out)
{
    if (!s) return false;
    if (strcmp(s, "1") == 0 || strcmp(s, "t") == 0 || strcmp(s, "T") == 0 ||
        strcmp(s, "true") == 0 || strcmp(s, "TRUE") == 0 || strcmp(s, "True") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(s, "0") == 0 || strcmp(s, "f") == 0 || strcmp(s, "F") == 0 ||
        strcmp(s, "false") == 0 || strcmp(s, "FALSE") == 0 || strcmp(s, "False") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static bool cli_name_in(const char *name, size_t len, const char *const *names, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        if (strlen(names[i]) == len && strncmp(name, names[i], len) == 0) return true;
    }
    return false;
}

// Parse args (without the program name) with a flag.h context.
// Boolean flags accept the usual -name and -name=true forms, plus -name=false.
static bool cli_flag_parse(void *ctx, int argc, char **argv,
                           const CliBoolFlag *bools, size_t nbools,
                           const char *const *value_flags, size_t nvalue_flags,
                           char **err)
{
    if (err) *err = NULL;
    char **clean = malloc((size_t)(argc > 0 ? argc : 1) * sizeof(*clean));
    if (!clean) {
        if (err) *err = xstrdup("out of memory");
        return false;
    }
    int count = 0;
    for (int i = 0; i < argc; ++i) {
        char *arg = argv[i];
        if (arg[0] != '-' || arg[1] == '\0') {
            for (; i < argc; ++i) clean[count++] = argv[i];
            break;
        }
        if (strcmp(arg, "--") == 0) {
            for (; i < argc; ++i) clean[count++] = argv[i];
            break;
        }
        if (arg[1] == '-' && arg[2] != '\0') arg += 1;
        const char *body = arg + 1;
        bool ignored = false;
        if (*body == '/') {
            ignored = true;
            body++;
        }
        const char *eq = strchr(body, '=');
        size_t nlen = eq ? (size_t)(eq - body) : strlen(body);
        const CliBoolFlag *bf = NULL;
        for (size_t j = 0; j < nbools; ++j) {
            if (strlen(bools[j].name) == nlen && strncmp(body, bools[j].name, nlen) == 0) {
                bf = &bools[j];
                break;
            }
        }
        if (bf) {
            bool val = true;
            if (eq && !cli_parse_bool_text(eq + 1, &val)) {
                if (err) *err = xfmt("invalid value \"%s\" for flag -%s: parse error", eq + 1, bf->name);
                free(clean);
                return false;
            }
            if (!ignored) *bf->value = val;
            continue;
        }
        clean[count++] = arg;
        if (!eq && cli_name_in(body, nlen, value_flags, nvalue_flags)) {
            if (i + 1 >= argc) {
                if (err) *err = xfmt("flag needs an argument: -%.*s", (int)nlen, body);
                free(clean);
                return false;
            }
            clean[count++] = argv[++i];
        }
    }
    bool ok = flag_c_parse(ctx, count, clean);
    free(clean);
    return ok;
}

static char *cli_flag_error_text(void *ctx)
{
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) return xstrdup("invalid flags");
    flag_c_print_error(ctx, f);
    fclose(f);
    if (buf && len > 0 && buf[len - 1] == '\n') buf[len - 1] = '\0';
    return buf ? buf : xstrdup("invalid flags");
}

static void cli_print_usage(void *ctx, FILE *stream)
{
    fprintf(stream, "Usage of %s:\n", flag_c_program_name(ctx));
    flag_c_print_options(ctx, stream);
    fprintf(stream, "\nBoolean options that default to true can be disabled with -name=false.\n");
}

#endif
