#define _GNU_SOURCE
#include "moviesStats.h"

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wstringop-overflow"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#include "stb_image.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

static void rgb_to_hsv(double r, double g, double b, double *hue, double *sat, double *val)
{
    double max = r > g ? (r > b ? r : b) : (g > b ? g : b);
    double min = r < g ? (r < b ? r : b) : (g < b ? g : b);
    double delta = max - min;
    *val = max;
    *sat = max > 0 ? delta / max : 0;
    *hue = 0;
    if (delta == 0) return;
    if (max == r) {
        *hue = fmod((g - b) / delta, 6.0);
    } else if (max == g) {
        *hue = (b - r) / delta + 2.0;
    } else {
        *hue = (r - g) / delta + 4.0;
    }
    *hue *= 60.0;
    if (*hue < 0) *hue += 360.0;
}

bool dominant_hue(const char *path, int *hue_out)
{
    if (path == NULL) return false;
    FILE *f = fopen(path, "rb");
    if (f == NULL) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long size = ftell(f);
    if (size <= 0) { fclose(f); return false; }
    rewind(f);
    unsigned char *data = malloc((size_t)size);
    if (data == NULL) { fclose(f); return false; }
    if (fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data);
        fclose(f);
        return false;
    }
    fclose(f);
    int w = 0, h = 0, comp = 0;
    unsigned char *pixels = stbi_load_from_memory(data, (int)size, &w, &h, &comp, 4);
    free(data);
    if (pixels == NULL || w <= 0 || h <= 0) {
        if (pixels) stbi_image_free(pixels);
        return false;
    }
    int step = 1;
    if (w > 96) step = w / 96;
    if (step < 1) step = 1;
    double weights[24];
    memset(weights, 0, sizeof(weights));
    for (int y = 0; y < h; y += step) {
        for (int x = 0; x < w; x += step) {
            const unsigned char *p = pixels + ((size_t)y * (size_t)w + (size_t)x) * 4;
            double a = p[3] / 255.0;
            double r = (p[0] / 255.0) * a;
            double g = (p[1] / 255.0) * a;
            double b = (p[2] / 255.0) * a;
            double hue, sat, val;
            rgb_to_hsv(r, g, b, &hue, &sat, &val);
            if (sat < 0.24 || val < 0.18 || val > 0.96) continue;
            int bin = ((int)(hue / 15.0)) % 24;
            if (bin < 0) bin += 24;
            weights[bin] += sat * (0.4 + val);
        }
    }
    stbi_image_free(pixels);
    int best = -1;
    double best_weight = 0;
    double total = 0;
    for (int bin = 0; bin < 24; ++bin) {
        total += weights[bin];
        if (weights[bin] > best_weight) {
            best = bin;
            best_weight = weights[bin];
        }
    }
    if (best < 0 || total < 1.0) return false;
    *hue_out = best * 15 + 7;
    return true;
}

static double th_max(double a, double b) { return a > b ? a : b; }
static double th_min(double a, double b) { return a < b ? a : b; }
static double th_hue_dist(double a, double b)
{
    double d = fmod(fabs(a - b), 360.0);
    if (d > 180.0) d = 360.0 - d;
    return d;
}

bool musicStats_extract_artwork_theme(const char *path, double *hue_out, double *sat_out, double *hue2_out, double *sat2_out)
{
    if (!path || !*path) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
    long size = ftell(f);
    if (size <= 0) { fclose(f); return false; }
    rewind(f);
    unsigned char *data = malloc((size_t)size);
    if (!data) { fclose(f); return false; }
    if (fread(data, 1, (size_t)size, f) != (size_t)size) { free(data); fclose(f); return false; }
    fclose(f);
    int w = 0, h = 0, comp = 0;
    unsigned char *pixels = stbi_load_from_memory(data, (int)size, &w, &h, &comp, 4);
    free(data);
    if (!pixels || w <= 0 || h <= 0) { if (pixels) stbi_image_free(pixels); return false; }
    int largest = w > h ? w : h;
    int step = largest > 96 ? (largest + 95) / 96 : 1;
    double bw[36] = {0}, bs[36] = {0};
    double total_weight = 0;
    int samples = 0;
    for (int y = 0; y < h; y += step) {
        for (int x = 0; x < w; x += step) {
            const unsigned char *p = pixels + ((size_t)y * (size_t)w + (size_t)x) * 4;
            double r = p[0] / 255.0, g = p[1] / 255.0, b = p[2] / 255.0;
            double maxc = th_max(r, th_max(g, b));
            double minc = th_min(r, th_min(g, b));
            double l = (maxc + minc) / 2.0;
            double hh = 0, s = 0;
            if (maxc != minc) {
                double d = maxc - minc;
                s = l > 0.5 ? d / (2.0 - maxc - minc) : d / (maxc + minc);
                if (maxc == r) { hh = (g - b) / d; if (g < b) hh += 6.0; }
                else if (maxc == g) hh = (b - r) / d + 2.0;
                else hh = (r - g) / d + 4.0;
                hh *= 60.0;
                if (isnan(hh)) hh = 0;
            }
            if (s < 0.20 || l < 0.10 || l > 0.90) continue;
            double weight = s * (1.0 - 0.7 * fabs(l - 0.5));
            if (weight < 0.03) continue;
            int idx = ((int)(hh / 10.0)) % 36;
            if (idx < 0) idx += 36;
            bw[idx] += weight;
            bs[idx] += s * weight;
            total_weight += weight;
            samples++;
        }
    }
    stbi_image_free(pixels);
    if (samples < 20 || total_weight <= 0) return false;
    int primary = -1;
    for (int i = 0; i < 36; ++i) if (primary < 0 || bw[i] > bw[primary]) primary = i;
    if (primary < 0 || bw[primary] < total_weight * 0.04) return false;
    double hue = ((double)primary + 0.5) * 10.0;
    double sat = bs[primary] / bw[primary];
    if (sat < 0.45) sat = 0.45;
    if (sat > 0.82) sat = 0.82;
    int secondary = -1;
    for (int i = 0; i < 36; ++i) {
        if (i == primary || bw[i] <= 0) continue;
        double ch = ((double)i + 0.5) * 10.0;
        if (th_hue_dist(ch, hue) < 35.0) continue;
        if (secondary < 0 || bw[i] > bw[secondary]) secondary = i;
    }
    double hue2 = fmod(hue + 28.0, 360.0);
    double sat2 = sat * 0.9;
    if (sat2 < 0.40) sat2 = 0.40;
    if (sat2 > 0.80) sat2 = 0.80;
    if (secondary >= 0 && bw[secondary] >= total_weight * 0.03) {
        hue2 = ((double)secondary + 0.5) * 10.0;
        sat2 = bs[secondary] / bw[secondary];
        if (sat2 < 0.40) sat2 = 0.40;
        if (sat2 > 0.80) sat2 = 0.80;
    }
    *hue_out = hue; *sat_out = sat; *hue2_out = hue2; *sat2_out = sat2;
    return true;
}
