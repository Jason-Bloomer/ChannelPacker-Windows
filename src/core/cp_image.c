/*
 * Channel Packer - image loading, saving and analysis.
 */
#include "cp_core.h"
#include "cp_internal.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS (1 << 16)
#define STB_IMAGE_IMPLEMENTATION
#include "../../third_party/stb_image.h"

#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../third_party/stb_image_write.h"

/* ------------------------------------------------------------- file I/O */

FILE *cp_fopen(const char *path, const char *mode)
{
#ifdef _WIN32
    wchar_t wpath[4096], wmode[16];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 4096)) return NULL;
    if (!MultiByteToWideChar(CP_UTF8, 0, mode, -1, wmode, 16)) return NULL;
    return _wfopen(wpath, wmode);
#else
    return fopen(path, mode);
#endif
}

static unsigned char *read_file(const char *path, size_t *out_len, char *err, int errlen)
{
    FILE *f = cp_fopen(path, "rb");
    if (!f) { cp_seterr(err, errlen, "Cannot open file"); return NULL; }
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); cp_seterr(err, errlen, "Cannot read file"); return NULL; }
    long long len;
#ifdef _WIN32
    len = _ftelli64(f);
#else
    len = ftell(f);
#endif
    fseek(f, 0, SEEK_SET);
    if (len <= 0 || len > 0x7FFFFFFFLL) { fclose(f); cp_seterr(err, errlen, len <= 0 ? "File is empty" : "File is larger than 2 GB"); return NULL; }
    unsigned char *buf = (unsigned char *)malloc((size_t)len);
    if (!buf) { fclose(f); cp_seterr(err, errlen, "Out of memory"); return NULL; }
    size_t got = fread(buf, 1, (size_t)len, f);
    fclose(f);
    if (got != (size_t)len) { free(buf); cp_seterr(err, errlen, "Cannot read file"); return NULL; }
    *out_len = (size_t)len;
    return buf;
}

void cp_seterr(char *err, int errlen, const char *msg)
{
    if (err && errlen > 0) { strncpy(err, msg, (size_t)errlen - 1); err[errlen - 1] = 0; }
}

/* --------------------------------------------------------- pixel access */

void cp_row_to_float(const cp_image *img, int y, float *row)
{
    size_t n = (size_t)img->w * 4, base = (size_t)y * n;
    switch (img->type) {
    case CP_U8: {
        const uint8_t *p = (const uint8_t *)img->data + base;
        for (size_t i = 0; i < n; i++) row[i] = p[i] * (1.0f / 255.0f);
    } break;
    case CP_U16: {
        const uint16_t *p = (const uint16_t *)img->data + base;
        for (size_t i = 0; i < n; i++) row[i] = p[i] * (1.0f / 65535.0f);
    } break;
    default: memcpy(row, (const float *)img->data + base, n * sizeof(float)); break;
    }
}

cp_image *cp_alloc(int w, int h, cp_type type)
{
    size_t bpc = type == CP_U8 ? 1 : type == CP_U16 ? 2 : 4;
    cp_image *img = (cp_image *)calloc(1, sizeof(cp_image));
    if (!img) return NULL;
    img->data = malloc((size_t)w * h * 4 * bpc);
    if (!img->data) { free(img); return NULL; }
    img->w = w; img->h = h; img->type = type;
    return img;
}

void cp_free(cp_image *img)
{
    if (!img) return;
    free(img->data);
    free(img);
}

void cp_analyze(cp_image *img)
{
    size_t n = (size_t)img->w * img->h;
    int alpha_used = 0, grey = 1;
    if (img->type == CP_U8) {
        const uint8_t *p = (const uint8_t *)img->data;
        for (size_t i = 0; i < n && (grey || !alpha_used); i++, p += 4) {
            if (p[3] != 255) alpha_used = 1;
            if (p[0] != p[1] || p[1] != p[2]) grey = 0;
        }
    } else if (img->type == CP_U16) {
        const uint16_t *p = (const uint16_t *)img->data;
        for (size_t i = 0; i < n && (grey || !alpha_used); i++, p += 4) {
            if (p[3] != 65535) alpha_used = 1;
            if (p[0] != p[1] || p[1] != p[2]) grey = 0;
        }
    } else {
        const float *p = (const float *)img->data;
        for (size_t i = 0; i < n && (grey || !alpha_used); i++, p += 4) {
            if (p[3] < 1.0f) alpha_used = 1;
            if (p[0] != p[1] || p[1] != p[2]) grey = 0;
        }
    }
    img->has_alpha = (img->src_channels == 2 || img->src_channels == 4);
    img->alpha_used = img->has_alpha && alpha_used;
    img->is_grey = grey;
}

/* ------------------------------------------------------------- loading */

static const char *sniff_format(const unsigned char *b, size_t len)
{
    if (len >= 8 && memcmp(b, "\x89PNG", 4) == 0) return "PNG";
    if (len >= 3 && b[0] == 0xFF && b[1] == 0xD8) return "JPEG";
    if (len >= 2 && b[0] == 'B' && b[1] == 'M') return "BMP";
    if (len >= 4 && memcmp(b, "8BPS", 4) == 0) return "PSD";
    if (len >= 4 && memcmp(b, "GIF8", 4) == 0) return "GIF";
    if (len >= 2 && b[0] == '#' && b[1] == '?') return "HDR";
    if (len >= 2 && b[0] == 'P' && (b[1] == '5' || b[1] == '6')) return "PNM";
    if (len >= 4 && b[0] == 0x53 && b[1] == 0x80 && b[2] == 0xF6 && b[3] == 0x34) return "PIC";
    return "TGA";
}

static cp_image *load_stb(const unsigned char *buf, size_t len, char *err, int errlen)
{
    int x, y, comp, n;
    if (!stbi_info_from_memory(buf, (int)len, &x, &y, &comp)) {
        cp_seterr(err, errlen, stbi_failure_reason() ? stbi_failure_reason() : "Unsupported image format");
        return NULL;
    }
    cp_image *img = (cp_image *)calloc(1, sizeof(cp_image));
    if (!img) { cp_seterr(err, errlen, "Out of memory"); return NULL; }

    if (stbi_is_hdr_from_memory(buf, (int)len)) {
        img->data = stbi_loadf_from_memory(buf, (int)len, &x, &y, &n, 4);
        img->type = CP_F32; img->src_bits = 32;
    } else if (stbi_is_16_bit_from_memory(buf, (int)len)) {
        img->data = stbi_load_16_from_memory(buf, (int)len, &x, &y, &n, 4);
        img->type = CP_U16; img->src_bits = 16;
    } else {
        img->data = stbi_load_from_memory(buf, (int)len, &x, &y, &n, 4);
        img->type = CP_U8; img->src_bits = 8;
    }
    if (!img->data) {
        cp_seterr(err, errlen, stbi_failure_reason() ? stbi_failure_reason() : "Decode failed");
        free(img);
        return NULL;
    }
    img->w = x; img->h = y;
    img->src_channels = comp;
    snprintf(img->format, sizeof img->format, "%s", sniff_format(buf, len));
    return img;
}

cp_image *cp_load(const char *path, char *err, int errlen)
{
    char e1[256] = "";
    size_t len = 0;
    cp_image *img = NULL;
    unsigned char *buf = read_file(path, &len, e1, sizeof e1);
    int readable = buf != NULL;
    (void)readable;
    if (buf) {
        if (len >= 4 && memcmp(buf, "DDS ", 4) == 0)
            img = cp_load_dds_mem(buf, len, e1, sizeof e1);
        else
            img = load_stb(buf, len, e1, sizeof e1);
        free(buf);
    }
#ifdef _WIN32
    if (!img && readable) {
        /* Let Windows Imaging Component try: TIFF, JPEG XR, WebP/HEIC/AVIF (with codecs), etc. */
        char e2[256] = "";
        img = cp_load_wic(path, e2, sizeof e2);
    }
#endif
    if (!img) { cp_seterr(err, errlen, e1[0] ? e1 : "Unsupported image format"); return NULL; }
    cp_analyze(img);
    return img;
}

cp_image *cp_make_proxy(const cp_image *img, int max_side)
{
    int pw = img->w, ph = img->h;
    if (pw > max_side || ph > max_side) {
        if (pw >= ph) { ph = (int)((double)ph * max_side / pw + 0.5); pw = max_side; }
        else          { pw = (int)((double)pw * max_side / ph + 0.5); ph = max_side; }
        if (pw < 1) pw = 1;
        if (ph < 1) ph = 1;
    }
    cp_image *p = cp_alloc(pw, ph, CP_F32);
    if (!p) return NULL;
    p->src_channels = img->src_channels; p->src_bits = img->src_bits;
    p->has_alpha = img->has_alpha; p->alpha_used = img->alpha_used; p->is_grey = img->is_grey;
    memcpy(p->format, img->format, sizeof p->format);

    size_t sn = (size_t)img->w * img->h, dn = (size_t)pw * ph;
    float *dst = (float *)p->data;
    if (pw == img->w && ph == img->h) {
        for (int y = 0; y < img->h; y++) cp_row_to_float(img, y, dst + (size_t)y * img->w * 4);
        return p;
    }
    /* De-interleave, resample each channel on its own (alpha-safe), re-interleave. */
    float *plane = (float *)malloc(sn * sizeof(float));
    float *row = (float *)malloc((size_t)img->w * 4 * sizeof(float));
    float *small = (float *)malloc(dn * sizeof(float));
    if (!plane || !row || !small) { free(plane); free(row); free(small); cp_free(p); return NULL; }
    for (int c = 0; c < 4; c++) {
        for (int y = 0; y < img->h; y++) {
            cp_row_to_float(img, y, row);
            float *pl = plane + (size_t)y * img->w;
            for (int x = 0; x < img->w; x++) pl[x] = row[x * 4 + c];
        }
        cp_resize_plane(plane, img->w, img->h, small, pw, ph, CP_FILTER_BOX);
        for (size_t i = 0; i < dn; i++) dst[i * 4 + c] = small[i];
    }
    free(plane); free(row); free(small);
    return p;
}

void cp_describe(const cp_image *img, char *buf, int buflen)
{
    const char *ch;
    switch (img->src_channels) {
    case 1: ch = "Grey"; break;
    case 2: ch = img->alpha_used ? "Grey+Alpha" : "Grey+Alpha (opaque)"; break;
    case 3: ch = "RGB"; break;
    default: ch = img->alpha_used ? "RGBA" : "RGBA (opaque)"; break;
    }
    char bits[16];
    if (img->type == CP_F32 && img->src_bits >= 16) snprintf(bits, sizeof bits, "%s", img->src_bits == 16 ? "half" : "float");
    else snprintf(bits, sizeof bits, "%d-bit", img->src_bits);
    snprintf(buf, (size_t)buflen, "%s  %d\xC3\x97%d  %s %s  %s", img->format, img->w, img->h, ch, bits,
             img->is_grey ? "grey" : "colour");
}

/* --------------------------------------------------------------- saving */

typedef struct { unsigned char *p; size_t len, cap; int fail; } membuf;

static void mb_write(void *ctx, void *data, int size)
{
    membuf *m = (membuf *)ctx;
    if (m->fail || size <= 0) return;
    if (m->len + (size_t)size > m->cap) {
        size_t nc = m->cap ? m->cap * 2 : 1 << 16;
        while (nc < m->len + (size_t)size) nc *= 2;
        unsigned char *np = (unsigned char *)realloc(m->p, nc);
        if (!np) { m->fail = 1; return; }
        m->p = np; m->cap = nc;
    }
    memcpy(m->p + m->len, data, (size_t)size);
    m->len += (size_t)size;
}

static uint32_t crc_table[256];
static void crc_init(void)
{
    static int done = 0;
    if (done) return;
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
    done = 1;
}
static uint32_t crc_update(uint32_t crc, const unsigned char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) crc = crc_table[(crc ^ b[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}
static void put32(unsigned char *p, uint32_t v) { p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }

static void png_chunk(membuf *m, const char *type, const unsigned char *data, size_t len)
{
    unsigned char hdr[8];
    put32(hdr, (uint32_t)len);
    memcpy(hdr + 4, type, 4);
    mb_write(m, hdr, 8);
    if (len) mb_write(m, (void *)data, (int)len);
    uint32_t crc = crc_update(0xFFFFFFFFu, (const unsigned char *)type, 4);
    crc = crc_update(crc, data, len) ^ 0xFFFFFFFFu;
    unsigned char c[4];
    put32(c, crc);
    mb_write(m, c, 4);
}

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    return pb <= pc ? b : c;
}

/* 16-bit PNG (stb_image_write only does 8-bit). Adaptive per-row filtering. */
static int encode_png16(membuf *m, int w, int h, int n, const uint16_t *px)
{
    crc_init();
    size_t rowbytes = (size_t)w * n * 2, bpp = (size_t)n * 2;
    unsigned char *filt = (unsigned char *)malloc((rowbytes + 1) * h);
    unsigned char *prev = (unsigned char *)calloc(rowbytes, 1);
    unsigned char *cur = (unsigned char *)malloc(rowbytes);
    unsigned char *cand = (unsigned char *)malloc(rowbytes * 5);
    if (!filt || !prev || !cur || !cand) { free(filt); free(prev); free(cur); free(cand); return 0; }

    for (int y = 0; y < h; y++) {
        const uint16_t *s = px + (size_t)y * w * n;
        for (size_t i = 0; i < (size_t)w * n; i++) { cur[i * 2] = (unsigned char)(s[i] >> 8); cur[i * 2 + 1] = (unsigned char)s[i]; }
        size_t best = 0; unsigned long long best_sum = ~0ULL;
        for (int f = 0; f < 5; f++) {
            unsigned char *o = cand + rowbytes * f;
            unsigned long long sum = 0;
            for (size_t i = 0; i < rowbytes; i++) {
                int a = i >= bpp ? cur[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0, x = cur[i], v;
                switch (f) {
                case 0: v = x; break;
                case 1: v = x - a; break;
                case 2: v = x - b; break;
                case 3: v = x - ((a + b) >> 1); break;
                default: v = x - paeth(a, b, c); break;
                }
                o[i] = (unsigned char)v;
                sum += (unsigned)abs((signed char)o[i]);
            }
            if (sum < best_sum) { best_sum = sum; best = (size_t)f; }
        }
        unsigned char *dst = filt + (rowbytes + 1) * y;
        dst[0] = (unsigned char)best;
        memcpy(dst + 1, cand + rowbytes * best, rowbytes);
        memcpy(prev, cur, rowbytes);
    }
    free(prev); free(cur); free(cand);

    int zlen = 0;
    unsigned char *z = stbi_zlib_compress(filt, (int)((rowbytes + 1) * h), &zlen, 8);
    free(filt);
    if (!z) return 0;

    static const unsigned char sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    mb_write(m, (void *)sig, 8);
    unsigned char ihdr[13];
    put32(ihdr, (uint32_t)w); put32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 16; ihdr[9] = n == 4 ? 6 : 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
    png_chunk(m, "IHDR", ihdr, 13);
    png_chunk(m, "IDAT", z, (size_t)zlen);
    png_chunk(m, "IEND", NULL, 0);
    STBIW_FREE(z);
    return !m->fail;
}

static inline float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

int cp_save(const char *path, int fmt, int with_alpha, int w, int h,
            float *const planes[4], char *err, int errlen)
{
    int n = with_alpha ? 4 : 3;
    size_t count = (size_t)w * h;
    membuf m = { 0 };
    int ok = 0;

    if (fmt == CP_FMT_PNG16) {
        uint16_t *px = (uint16_t *)malloc(count * n * sizeof(uint16_t));
        if (!px) { cp_seterr(err, errlen, "Out of memory"); return 0; }
        for (size_t i = 0; i < count; i++)
            for (int c = 0; c < n; c++) px[i * n + c] = (uint16_t)(clamp01(planes[c][i]) * 65535.0f + 0.5f);
        ok = encode_png16(&m, w, h, n, px);
        free(px);
    } else {
        unsigned char *px = (unsigned char *)malloc(count * n);
        if (!px) { cp_seterr(err, errlen, "Out of memory"); return 0; }
        for (size_t i = 0; i < count; i++)
            for (int c = 0; c < n; c++) px[i * n + c] = (unsigned char)(clamp01(planes[c][i]) * 255.0f + 0.5f);
        if (fmt == CP_FMT_TGA) ok = stbi_write_tga_to_func(mb_write, &m, w, h, n, px);
        else                   ok = stbi_write_png_to_func(mb_write, &m, w, h, n, px, w * n);
        free(px);
    }
    if (!ok || m.fail) { free(m.p); cp_seterr(err, errlen, "Encoding failed (out of memory?)"); return 0; }

    FILE *f = cp_fopen(path, "wb");
    if (!f) { free(m.p); cp_seterr(err, errlen, "Cannot create output file"); return 0; }
    size_t wrote = fwrite(m.p, 1, m.len, f);
    int closed = fclose(f);
    free(m.p);
    if (wrote != m.len || closed != 0) { cp_seterr(err, errlen, "Write failed (disk full?)"); return 0; }
    return 1;
}

int cp_format_from_ext(const char *path, int fallback)
{
    const char *dot = strrchr(path, '.');
    if (!dot) return fallback;
    char ext[8] = { 0 };
    for (int i = 0; i < 7 && dot[i + 1]; i++) ext[i] = (char)((dot[i + 1] >= 'A' && dot[i + 1] <= 'Z') ? dot[i + 1] + 32 : dot[i + 1]);
    if (strcmp(ext, "tga") == 0) return CP_FMT_TGA;
    if (strcmp(ext, "png") == 0) return fallback == CP_FMT_PNG16 ? CP_FMT_PNG16 : CP_FMT_PNG8;
    return fallback;
}
