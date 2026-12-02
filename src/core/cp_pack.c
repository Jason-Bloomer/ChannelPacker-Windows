/*
 * Channel Packer - slot evaluation, resampling and the pack pipeline.
 *
 * HOW ONE OUTPUT CHANNEL ("slot") IS COMPUTED, per pixel, from its source:
 *
 *   ticked = the source channels whose boxes are ticked (R, G, B, A)
 *
 *   1. Greyscale ON and at least one of R/G/B ticked:
 *          v = weighted luma of the ticked R/G/B (weights renormalised so a
 *              grey source returns exactly its value; one channel ticked
 *              returns exactly that channel)
 *          if A is ticked:  v = v * A          <- the ONLY place alpha multiplies
 *
 *   2. Otherwise, if anything is ticked:
 *          v = combine(ticked channels)   combine = Average | Min | Max | Add
 *          (A takes part as a plain data value - it never multiplies here)
 *
 *   3. Nothing ticked, or no image in the slot:
 *          v = fill / 255
 *
 *   Invert (if on) then gives 1 - v for image-derived values.
 */
#include "cp_core.h"
#include "cp_internal.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>

static const float k_weights[3][3] = {
    { 0.2126f, 0.7152f, 0.0722f },   /* Rec. 709 / sRGB */
    { 0.299f,  0.587f,  0.114f  },   /* Rec. 601 */
    { 1.0f,    1.0f,    1.0f    },   /* equal (renormalised below) */
};

const char *cp_filter_names[CP_FILTER_COUNT] = {
    "auto", "nearest", "bilinear", "box", "catmull", "mitchell", "lanczos"
};

/* ----------------------------------------------------------- slot defaults */

void cp_slot_empty_defaults(cp_slot_opts *o, int slot)
{
    memset(o, 0, sizeof *o);
    o->use[0] = o->use[1] = o->use[2] = 1;
    o->weights = CP_W_REC709;
    o->combine = CP_COMBINE_AVG;
    o->fill = slot == CP_A ? 255 : 0;
}

void cp_slot_defaults(cp_slot_opts *o, int slot, const cp_image *src)
{
    int fill = o->fill;
    cp_slot_empty_defaults(o, slot);
    o->fill = fill;
    if (slot == CP_A && src && src->alpha_used) {
        o->use[0] = o->use[1] = o->use[2] = 0;
        o->use[3] = 1;
    }
}

void cp_slot_passthrough(cp_slot_opts *o, int slot)
{
    o->use[0] = o->use[1] = o->use[2] = o->use[3] = 0;
    o->use[slot] = 1;
    o->grey = 0;
    o->invert = 0;
}

/* --------------------------------------------------------------- extract */

void cp_extract(const cp_image *img, const cp_slot_opts *o, float *out)
{
    const int w = img->w, h = img->h;
    const int ur = o->use[0] != 0, ug = o->use[1] != 0, ub = o->use[2] != 0, ua = o->use[3] != 0;
    const int nrgb = ur + ug + ub;
    const int ntot = nrgb + ua;

    if (ntot == 0) {
        float v = o->fill / 255.0f;
        for (size_t i = 0, n = (size_t)w * h; i < n; i++) out[i] = v;
        return;
    }

    float wr = 0, wg = 0, wb = 0;
    const int greymode = o->grey && nrgb > 0;
    if (greymode) {
        int wi = (o->weights >= 0 && o->weights <= 2) ? o->weights : 0;
        wr = ur ? k_weights[wi][0] : 0.0f;
        wg = ug ? k_weights[wi][1] : 0.0f;
        wb = ub ? k_weights[wi][2] : 0.0f;
        float s = wr + wg + wb;
        wr /= s; wg /= s; wb /= s;
    }
    const int inv = o->invert != 0;
    const int mode = o->combine;

    float *row = (float *)malloc((size_t)w * 4 * sizeof(float));
    if (!row) { memset(out, 0, (size_t)w * h * sizeof(float)); return; }

    for (int y = 0; y < h; y++) {
        cp_row_to_float(img, y, row);
        float *dst = out + (size_t)y * w;
        for (int x = 0; x < w; x++) {
            const float *p = row + x * 4;
            float v;
            if (greymode) {
                v = wr * p[0] + wg * p[1] + wb * p[2];
                if (ua) v *= p[3];
            } else if (ntot == 1) {
                v = ur ? p[0] : ug ? p[1] : ub ? p[2] : p[3];
            } else {
                float acc;
                switch (mode) {
                case CP_COMBINE_MIN:
                    acc = 1e30f;
                    if (ur && p[0] < acc) acc = p[0];
                    if (ug && p[1] < acc) acc = p[1];
                    if (ub && p[2] < acc) acc = p[2];
                    if (ua && p[3] < acc) acc = p[3];
                    break;
                case CP_COMBINE_MAX:
                    acc = -1e30f;
                    if (ur && p[0] > acc) acc = p[0];
                    if (ug && p[1] > acc) acc = p[1];
                    if (ub && p[2] > acc) acc = p[2];
                    if (ua && p[3] > acc) acc = p[3];
                    break;
                case CP_COMBINE_ADD:
                    acc = (ur ? p[0] : 0) + (ug ? p[1] : 0) + (ub ? p[2] : 0) + (ua ? p[3] : 0);
                    break;
                default:
                    acc = ((ur ? p[0] : 0) + (ug ? p[1] : 0) + (ub ? p[2] : 0) + (ua ? p[3] : 0)) / (float)ntot;
                    break;
                }
                v = acc;
            }
            dst[x] = inv ? 1.0f - v : v;
        }
    }
    free(row);
}

/* ------------------------------------------------------------- resampling */

static float sinc(float x)
{
    if (fabsf(x) < 1e-6f) return 1.0f;
    x *= 3.14159265358979f;
    return sinf(x) / x;
}

static float cubic_bc(float x, float B, float C)
{
    x = fabsf(x);
    if (x < 1.0f)
        return ((12 - 9 * B - 6 * C) * x * x * x + (-18 + 12 * B + 6 * C) * x * x + (6 - 2 * B)) / 6.0f;
    if (x < 2.0f)
        return ((-B - 6 * C) * x * x * x + (6 * B + 30 * C) * x * x + (-12 * B - 48 * C) * x + (8 * B + 24 * C)) / 6.0f;
    return 0.0f;
}

static float filter_eval(int f, float x)
{
    switch (f) {
    case CP_FILTER_BILINEAR: x = fabsf(x); return x < 1.0f ? 1.0f - x : 0.0f;
    case CP_FILTER_CATMULL:  return cubic_bc(x, 0.0f, 0.5f);
    case CP_FILTER_MITCHELL: return cubic_bc(x, 1.0f / 3.0f, 1.0f / 3.0f);
    case CP_FILTER_LANCZOS3: return fabsf(x) < 3.0f ? sinc(x) * sinc(x / 3.0f) : 0.0f;
    default: return 0.0f;
    }
}

static float filter_support(int f)
{
    switch (f) {
    case CP_FILTER_BILINEAR: return 1.0f;
    case CP_FILTER_CATMULL:
    case CP_FILTER_MITCHELL: return 2.0f;
    case CP_FILTER_LANCZOS3: return 3.0f;
    default: return 0.5f;
    }
}

typedef struct { int first, count; float *w; } contrib_t;

/* Build per-destination-pixel weights for one axis. */
static contrib_t *build_contribs(int src, int dst, int f, float **pool)
{
    contrib_t *cs = (contrib_t *)malloc(sizeof(contrib_t) * (size_t)dst);
    const float scale = (float)dst / (float)src;
    const float fscale = scale < 1.0f ? scale : 1.0f;
    const float support = filter_support(f) / fscale;
    const int maxn = (int)ceilf(support * 2.0f) + 3;
    float *w = (float *)malloc(sizeof(float) * (size_t)maxn * dst);
    if (!cs || !w) { free(cs); free(w); return NULL; }
    *pool = w;

    for (int i = 0; i < dst; i++) {
        float *wi = w + (size_t)i * maxn;
        int first, count = 0;
        if (f == CP_FILTER_NEAREST) {
            int j = (int)floorf((i + 0.5f) / scale);
            if (j >= src) j = src - 1;
            first = j; wi[0] = 1.0f; count = 1;
        } else {
            const float center = (i + 0.5f) / scale - 0.5f;   /* in source pixel coords */
            first = (int)floorf(center - support);
            int last = (int)ceilf(center + support);
            if (last - first + 1 > maxn) last = first + maxn - 1;
            float total = 0.0f;
            for (int j = first; j <= last; j++) {
                float wt;
                if (f == CP_FILTER_BOX) {
                    /* exact coverage of source pixel j by the destination footprint */
                    const float hw = 0.5f / fscale;
                    float lo = (float)j - 0.5f, hi = (float)j + 0.5f;
                    float a = center - hw, b = center + hw;
                    float l = lo > a ? lo : a, r = hi < b ? hi : b;
                    wt = r > l ? r - l : 0.0f;
                } else {
                    wt = filter_eval(f, ((float)j - center) * fscale);
                }
                wi[count++] = wt;
                total += wt;
            }
            if (fabsf(total) < 1e-8f) {
                int j = (int)floorf(center + 0.5f);
                first = j; wi[0] = 1.0f; count = 1;
            } else {
                for (int k = 0; k < count; k++) wi[k] /= total;
            }
        }
        cs[i].first = first; cs[i].count = count; cs[i].w = wi;
    }
    return cs;
}

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static int axis_filter(int f, int src, int dst)
{
    if (f != CP_FILTER_AUTO) return f;
    return dst < src ? CP_FILTER_BOX : CP_FILTER_MITCHELL;
}

void cp_resize_plane(const float *src, int sw, int sh, float *dst, int dw, int dh, int filter)
{
    if (sw == dw && sh == dh) { memcpy(dst, src, sizeof(float) * (size_t)sw * sh); return; }

    float *poolx = NULL, *pooly = NULL;
    const int fx = axis_filter(filter, sw, dw), fy = axis_filter(filter, sh, dh);
    contrib_t *cx = sw == dw ? NULL : build_contribs(sw, dw, fx, &poolx);
    contrib_t *cy = sh == dh ? NULL : build_contribs(sh, dh, fy, &pooly);
    float *tmp = (float *)malloc(sizeof(float) * (size_t)dw * sh);
    if ((sw != dw && !cx) || (sh != dh && !cy) || !tmp) {
        free(cx); free(cy); free(poolx); free(pooly); free(tmp);
        memset(dst, 0, sizeof(float) * (size_t)dw * dh);
        return;
    }

    /* horizontal: src (sw x sh) -> tmp (dw x sh) */
    for (int y = 0; y < sh; y++) {
        const float *s = src + (size_t)y * sw;
        float *t = tmp + (size_t)y * dw;
        if (!cx) { memcpy(t, s, sizeof(float) * (size_t)sw); continue; }
        for (int x = 0; x < dw; x++) {
            const contrib_t *c = &cx[x];
            float acc = 0.0f;
            for (int k = 0; k < c->count; k++) acc += c->w[k] * s[clampi(c->first + k, 0, sw - 1)];
            t[x] = acc;
        }
    }
    /* vertical: tmp (dw x sh) -> dst (dw x dh) */
    if (!cy) {
        memcpy(dst, tmp, sizeof(float) * (size_t)dw * dh);
    } else {
        for (int y = 0; y < dh; y++) {
            const contrib_t *c = &cy[y];
            float *d = dst + (size_t)y * dw;
            for (int x = 0; x < dw; x++) d[x] = 0.0f;
            for (int k = 0; k < c->count; k++) {
                const float wk = c->w[k];
                const float *t = tmp + (size_t)clampi(c->first + k, 0, sh - 1) * dw;
                for (int x = 0; x < dw; x++) d[x] += wk * t[x];
            }
        }
    }
    free(cx); free(cy); free(poolx); free(pooly); free(tmp);
}

/* ---------------------------------------------------------------- packing */

int cp_output_size(const cp_pack_job *job, int *w, int *h)
{
    if (job->size_mode == CP_SIZE_CUSTOM) {
        if (job->custom_w > 0 && job->custom_h > 0) { *w = job->custom_w; *h = job->custom_h; return 1; }
        return 0;
    }
    if (job->size_mode >= CP_SIZE_SLOT_R && job->size_mode <= CP_SIZE_SLOT_A) {
        const cp_image *s = job->src[job->size_mode - CP_SIZE_SLOT_R];
        if (s) { *w = s->w; *h = s->h; return 1; }
        /* that slot is empty: fall through to "largest" */
    }
    int found = 0;
    double best = 0;
    for (int i = 0; i < 4; i++) {
        const cp_image *s = job->src[i];
        if (!s) continue;
        double area = (double)s->w * s->h;
        int better = !found || (job->size_mode == CP_SIZE_SMALLEST ? area < best : area > best);
        if (better) { best = area; *w = s->w; *h = s->h; found = 1; }
    }
    return found;
}

int cp_pack(const cp_pack_job *job, int w, int h, float *planes[4])
{
    const size_t n = (size_t)w * h;
    for (int s = 0; s < 4; s++) {
        const cp_image *img = job->src[s];
        float *out = planes[s];
        if (!img) {
            const float v = job->slot[s].fill / 255.0f;
            for (size_t i = 0; i < n; i++) out[i] = v;
            continue;
        }
        if (img->w == w && img->h == h) {
            cp_extract(img, &job->slot[s], out);
        } else {
            float *tmp = (float *)malloc(sizeof(float) * (size_t)img->w * img->h);
            if (!tmp) return 0;
            cp_extract(img, &job->slot[s], tmp);
            cp_resize_plane(tmp, img->w, img->h, out, w, h, job->filter);
            free(tmp);
        }
        for (size_t i = 0; i < n; i++) out[i] = out[i] < 0.0f ? 0.0f : (out[i] > 1.0f ? 1.0f : out[i]);
    }
    return 1;
}

int cp_should_write_alpha(const cp_pack_job *job, int alpha_mode)
{
    if (alpha_mode == CP_ALPHA_ALWAYS) return 1;
    if (alpha_mode == CP_ALPHA_NEVER) return 0;
    return job->src[3] != NULL || job->slot[3].fill != 255;
}
