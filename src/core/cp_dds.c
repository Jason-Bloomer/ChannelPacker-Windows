/*
 * Channel Packer - DDS loader (top mip of the first surface).
 *
 * Block compressed: BC1-BC7 (incl. BC4/BC5/BC6H signed variants) via bcdec.
 * Uncompressed: legacy RGB/luminance/alpha masks (8-32 bpp), and DX10 R8,
 * R8G8, R8G8B8A8, B8G8R8A/X8, R10G10B10A2, B5G6R5, B5G5R5A1, B4G4R4A4,
 * R16, R16G16, R16G16B16A16 (UNORM), R16/R16G16B16A16 FLOAT, R32/R32G32B32
 * /R32G32B32A32 FLOAT.
 *
 * Single channel data (BC4, R8, R16, luminance...) is replicated into R, G
 * and B so it behaves like a greyscale image in every slot. Two channel data
 * (BC5, R8G8...) lands in R and G with B = 0. Signed formats are remapped
 * from -1..1 to 0..1. sRGB variants are loaded as stored (no conversion).
 */
#include "cp_core.h"
#include "cp_internal.h"

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>

#define BCDEC_IMPLEMENTATION
#define BCDEC_BC4BC5_PRECISE
#define BCDEC_STATIC
#include "../../third_party/bcdec.h"

static uint32_t rd32(const unsigned char *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
#define FOURCC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

static float half_to_float(uint16_t h)
{
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 0x1F, m = h & 0x3FF, bits;
    if (e == 0) {
        if (m == 0) bits = s;
        else { /* subnormal */
            e = 127 - 15 + 1;
            while (!(m & 0x400)) { m <<= 1; e--; }
            m &= 0x3FF;
            bits = s | (e << 23) | (m << 13);
        }
    } else if (e == 31) bits = s | 0x7F800000u | (m << 13);
    else bits = s | ((e + 127 - 15) << 23) | (m << 13);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

enum {
    K_NONE, K_BC1, K_BC2, K_BC3, K_BC4, K_BC4S, K_BC5, K_BC5S, K_BC6H, K_BC6HS, K_BC7,
    K_MASK, K_RGBA16, K_RGBA16F, K_R16F, K_RG16F, K_RGBA32F, K_RGB32F, K_R32F, K_RG32F
};

typedef struct { uint32_t bpp, m[4]; int lum, alpha_only; } maskfmt;

static int mask_shift(uint32_t m) { int s = 0; if (!m) return 0; while (!(m & 1)) { m >>= 1; s++; } return s; }
static int mask_bits(uint32_t m) { int b = 0; m >>= mask_shift(m); while (m & 1) { m >>= 1; b++; } return b; }

static int dxgi_kind(uint32_t fmt, maskfmt *mf, const char **name)
{
    memset(mf, 0, sizeof *mf);
#define M(n, b, r, g, bl, a) do { *name = n; mf->bpp = b; mf->m[0] = r; mf->m[1] = g; mf->m[2] = bl; mf->m[3] = a; return K_MASK; } while (0)
    switch (fmt) {
    case 70: case 71: case 72: *name = "BC1"; return K_BC1;
    case 73: case 74: case 75: *name = "BC2"; return K_BC2;
    case 76: case 77: case 78: *name = "BC3"; return K_BC3;
    case 79: case 80: *name = "BC4"; return K_BC4;
    case 81: *name = "BC4 signed"; return K_BC4S;
    case 82: case 83: *name = "BC5"; return K_BC5;
    case 84: *name = "BC5 signed"; return K_BC5S;
    case 94: case 95: *name = "BC6H"; return K_BC6H;
    case 96: *name = "BC6H signed"; return K_BC6HS;
    case 97: case 98: case 99: *name = "BC7"; return K_BC7;
    case 27: case 28: case 29: case 30: M("RGBA8", 32, 0xFF, 0xFF00, 0xFF0000, 0xFF000000u);
    case 87: case 90: case 91: M("BGRA8", 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000u);
    case 88: case 92: case 93: M("BGRX8", 32, 0xFF0000, 0xFF00, 0xFF, 0);
    case 24: case 25: M("RGB10A2", 32, 0x3FF, 0xFFC00, 0x3FF00000, 0xC0000000u);
    case 85: M("B5G6R5", 16, 0xF800, 0x7E0, 0x1F, 0);
    case 86: M("B5G5R5A1", 16, 0x7C00, 0x3E0, 0x1F, 0x8000);
    case 115: M("B4G4R4A4", 16, 0xF00, 0xF0, 0xF, 0xF000);
    case 60: case 61: mf->lum = 1; M("R8", 8, 0xFF, 0, 0, 0);
    case 65: mf->alpha_only = 1; M("A8", 8, 0, 0, 0, 0xFF);
    case 48: case 49: M("R8G8", 16, 0xFF, 0xFF00, 0, 0);
    case 53: case 56: mf->lum = 1; M("R16", 16, 0xFFFF, 0, 0, 0);
    case 33: case 35: M("R16G16", 32, 0xFFFF, 0xFFFF0000u, 0, 0);
    case 9: case 11: *name = "RGBA16"; return K_RGBA16;
    case 10: *name = "RGBA16F"; return K_RGBA16F;
    case 54: *name = "R16F"; return K_R16F;
    case 34: *name = "RG16F"; return K_RG16F;
    case 2: *name = "RGBA32F"; return K_RGBA32F;
    case 6: *name = "RGB32F"; return K_RGB32F;
    case 41: *name = "R32F"; return K_R32F;
    case 16: *name = "RG32F"; return K_RG32F;
    }
#undef M
    *name = "?";
    return K_NONE;
}

cp_image *cp_load_dds_mem(const unsigned char *buf, size_t len, char *err, int errlen)
{
    if (len < 128) { cp_seterr(err, errlen, "DDS: file truncated"); return NULL; }
    const unsigned char *hd = buf + 4;
    const int h = (int)rd32(hd + 8), w = (int)rd32(hd + 12);
    const uint32_t pf_flags = rd32(hd + 76), fourcc = rd32(hd + 80), bitcount = rd32(hd + 84);
    size_t off = 128;
    maskfmt mf;
    memset(&mf, 0, sizeof mf);
    const char *name = "?";
    int kind = K_NONE;

    if (w <= 0 || h <= 0 || w > 65536 || h > 65536) { cp_seterr(err, errlen, "DDS: bad dimensions"); return NULL; }

    if (pf_flags & 0x4) { /* DDPF_FOURCC */
        switch (fourcc) {
        case FOURCC('D', 'X', 'T', '1'): kind = K_BC1; name = "BC1"; break;
        case FOURCC('D', 'X', 'T', '2'): case FOURCC('D', 'X', 'T', '3'): kind = K_BC2; name = "BC2"; break;
        case FOURCC('D', 'X', 'T', '4'): case FOURCC('D', 'X', 'T', '5'): kind = K_BC3; name = "BC3"; break;
        case FOURCC('A', 'T', 'I', '1'): case FOURCC('B', 'C', '4', 'U'): kind = K_BC4; name = "BC4"; break;
        case FOURCC('B', 'C', '4', 'S'): kind = K_BC4S; name = "BC4 signed"; break;
        case FOURCC('A', 'T', 'I', '2'): case FOURCC('B', 'C', '5', 'U'): kind = K_BC5; name = "BC5"; break;
        case FOURCC('B', 'C', '5', 'S'): kind = K_BC5S; name = "BC5 signed"; break;
        case 36:  kind = K_RGBA16; name = "RGBA16"; break;
        case 111: kind = K_R16F; name = "R16F"; break;
        case 112: kind = K_RG16F; name = "RG16F"; break;
        case 113: kind = K_RGBA16F; name = "RGBA16F"; break;
        case 114: kind = K_R32F; name = "R32F"; break;
        case 115: kind = K_RG32F; name = "RG32F"; break;
        case 116: kind = K_RGBA32F; name = "RGBA32F"; break;
        case FOURCC('D', 'X', '1', '0'):
            if (len < 148) { cp_seterr(err, errlen, "DDS: file truncated"); return NULL; }
            kind = dxgi_kind(rd32(buf + 128), &mf, &name);
            off = 148;
            break;
        }
        if (kind == K_NONE) { cp_seterr(err, errlen, "DDS: unsupported compressed format"); return NULL; }
    } else {
        /* legacy uncompressed with bit masks */
        kind = K_MASK; name = "uncompressed";
        mf.bpp = bitcount;
        mf.m[0] = rd32(hd + 88); mf.m[1] = rd32(hd + 92); mf.m[2] = rd32(hd + 96);
        mf.m[3] = (pf_flags & 0x3) ? rd32(hd + 100) : 0;  /* ALPHAPIXELS or ALPHA */
        if (pf_flags & 0x20000) { mf.lum = 1; mf.m[1] = mf.m[2] = 0; name = "luminance"; }
        if ((pf_flags & 0x2) && !(pf_flags & 0x40) && !(pf_flags & 0x20000)) { mf.alpha_only = 1; name = "alpha"; }
        if (bitcount != 8 && bitcount != 16 && bitcount != 24 && bitcount != 32) { cp_seterr(err, errlen, "DDS: unsupported bit depth"); return NULL; }
    }

    const unsigned char *src = buf + off;
    const size_t avail = len - off;
    const int bw = (w + 3) / 4, bh = (h + 3) / 4;
    cp_image *img = NULL;

    if (kind >= K_BC1 && kind <= K_BC7) {
        const int bsize = (kind == K_BC1 || kind == K_BC4 || kind == K_BC4S) ? 8 : 16;
        if ((size_t)bw * bh * bsize > avail) { cp_seterr(err, errlen, "DDS: file truncated"); return NULL; }
        const int is_float = (kind == K_BC4 || kind == K_BC4S || kind == K_BC5 || kind == K_BC5S || kind == K_BC6H || kind == K_BC6HS);
        img = cp_alloc(w, h, is_float ? CP_F32 : CP_U8);
        if (!img) { cp_seterr(err, errlen, "Out of memory"); return NULL; }
        for (int by = 0; by < bh; by++) {
            for (int bx = 0; bx < bw; bx++) {
                const unsigned char *blk = src + ((size_t)by * bw + bx) * bsize;
                unsigned char rgba8[64];
                float fl[48];
                switch (kind) {
                case K_BC1: bcdec_bc1(blk, rgba8, 16); break;
                case K_BC2: bcdec_bc2(blk, rgba8, 16); break;
                case K_BC3: bcdec_bc3(blk, rgba8, 16); break;
                case K_BC7: bcdec_bc7(blk, rgba8, 16); break;
                case K_BC4: case K_BC4S: bcdec_bc4_float(blk, fl, 4, kind == K_BC4S); break;
                case K_BC5: case K_BC5S: bcdec_bc5_float(blk, fl, 8, kind == K_BC5S); break;
                default: bcdec_bc6h_float(blk, fl, 12, kind == K_BC6HS); break;
                }
                for (int py = 0; py < 4; py++) {
                    int y = by * 4 + py;
                    if (y >= h) break;
                    for (int px = 0; px < 4; px++) {
                        int x = bx * 4 + px;
                        if (x >= w) break;
                        size_t di = ((size_t)y * w + x) * 4;
                        int si = py * 4 + px;
                        if (!is_float) {
                            memcpy((uint8_t *)img->data + di, rgba8 + si * 4, 4);
                        } else {
                            float *d = (float *)img->data + di;
                            if (kind == K_BC4 || kind == K_BC4S) {
                                float v = fl[si]; if (kind == K_BC4S) v = v * 0.5f + 0.5f;
                                d[0] = d[1] = d[2] = v; d[3] = 1.0f;
                            } else if (kind == K_BC5 || kind == K_BC5S) {
                                float r = fl[si * 2], g = fl[si * 2 + 1];
                                if (kind == K_BC5S) { r = r * 0.5f + 0.5f; g = g * 0.5f + 0.5f; }
                                d[0] = r; d[1] = g; d[2] = 0.0f; d[3] = 1.0f;
                            } else {
                                d[0] = fl[si * 3]; d[1] = fl[si * 3 + 1]; d[2] = fl[si * 3 + 2]; d[3] = 1.0f;
                            }
                        }
                    }
                }
            }
        }
        img->src_bits = kind == K_BC6H || kind == K_BC6HS ? 16 : 8;
        img->src_channels = (kind == K_BC4 || kind == K_BC4S) ? 1 : (kind == K_BC5 || kind == K_BC5S || kind == K_BC6H || kind == K_BC6HS) ? 3 : 4;
        if (kind == K_BC6H || kind == K_BC6HS) img->src_bits = 16;
    } else if (kind == K_MASK) {
        const size_t bpp = mf.bpp / 8;
        if ((size_t)w * h * bpp > avail) { cp_seterr(err, errlen, "DDS: file truncated"); return NULL; }
        int wide = 0;
        for (int c = 0; c < 4; c++) if (mask_bits(mf.m[c]) > 8) wide = 1;
        img = cp_alloc(w, h, wide ? CP_U16 : CP_U8);
        if (!img) { cp_seterr(err, errlen, "Out of memory"); return NULL; }
        const uint32_t outmax = wide ? 65535u : 255u;
        int sh[4], mx[4];
        for (int c = 0; c < 4; c++) { sh[c] = mask_shift(mf.m[c]); mx[c] = mf.m[c] ? (int)((mf.m[c] >> sh[c])) : 0; }
        for (size_t i = 0, n = (size_t)w * h; i < n; i++) {
            const unsigned char *p = src + i * bpp;
            uint32_t v = 0;
            for (size_t b = 0; b < bpp; b++) v |= (uint32_t)p[b] << (8 * b);
            uint32_t ch[4];
            for (int c = 0; c < 4; c++) {
                if (!mf.m[c]) { ch[c] = c == 3 ? outmax : 0; continue; }
                uint32_t raw = (v & mf.m[c]) >> sh[c];
                ch[c] = (uint32_t)(((uint64_t)raw * outmax * 2 + (uint64_t)mx[c]) / ((uint64_t)mx[c] * 2));
            }
            if (mf.lum) ch[1] = ch[2] = ch[0];
            if (mf.alpha_only) ch[0] = ch[1] = ch[2] = ch[3];
            if (wide) { uint16_t *d = (uint16_t *)img->data + i * 4; for (int c = 0; c < 4; c++) d[c] = (uint16_t)ch[c]; }
            else      { uint8_t  *d = (uint8_t *)img->data + i * 4;  for (int c = 0; c < 4; c++) d[c] = (uint8_t)ch[c]; }
        }
        int maxbits = 0;
        for (int c = 0; c < 4; c++) if (mask_bits(mf.m[c]) > maxbits) maxbits = mask_bits(mf.m[c]);
        img->src_bits = maxbits;
        img->src_channels = (mf.lum || mf.alpha_only) ? (mf.m[3] && !mf.alpha_only ? 2 : 1) : (mf.m[3] ? 4 : 3);
    } else {
        /* wide / float uncompressed */
        int comps, bytes_pc, isf;
        switch (kind) {
        case K_RGBA16:  comps = 4; bytes_pc = 2; isf = 0; break;
        case K_RGBA16F: comps = 4; bytes_pc = 2; isf = 1; break;
        case K_R16F:    comps = 1; bytes_pc = 2; isf = 1; break;
        case K_RG16F:   comps = 2; bytes_pc = 2; isf = 1; break;
        case K_RGBA32F: comps = 4; bytes_pc = 4; isf = 1; break;
        case K_RGB32F:  comps = 3; bytes_pc = 4; isf = 1; break;
        case K_RG32F:   comps = 2; bytes_pc = 4; isf = 1; break;
        default:        comps = 1; bytes_pc = 4; isf = 1; break; /* R32F */
        }
        const size_t stride = (size_t)comps * bytes_pc;
        if ((size_t)w * h * stride > avail) { cp_seterr(err, errlen, "DDS: file truncated"); return NULL; }
        img = cp_alloc(w, h, isf ? CP_F32 : CP_U16);
        if (!img) { cp_seterr(err, errlen, "Out of memory"); return NULL; }
        for (size_t i = 0, n = (size_t)w * h; i < n; i++) {
            const unsigned char *p = src + i * stride;
            float f[4] = { 0, 0, 0, 1 };
            uint16_t u[4] = { 0, 0, 0, 65535 };
            for (int c = 0; c < comps; c++) {
                const unsigned char *q = p + c * bytes_pc;
                if (!isf) u[c] = (uint16_t)(q[0] | (q[1] << 8));
                else if (bytes_pc == 2) f[c] = half_to_float((uint16_t)(q[0] | (q[1] << 8)));
                else { uint32_t b = rd32(q); memcpy(&f[c], &b, 4); }
            }
            if (comps == 1) { f[1] = f[2] = f[0]; u[1] = u[2] = u[0]; }
            if (isf) memcpy((float *)img->data + i * 4, f, sizeof f);
            else     memcpy((uint16_t *)img->data + i * 4, u, sizeof u);
        }
        img->src_bits = bytes_pc * 8;
        img->src_channels = comps == 1 ? 1 : comps == 4 ? 4 : 3;
    }

    snprintf(img->format, sizeof img->format, "DDS %s", name);
    return img;
}
