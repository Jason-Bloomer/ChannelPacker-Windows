/*
 * Channel Packer - portable core
 *
 * Everything in here is platform independent C99 (apart from the optional
 * WIC fallback loader, which is compiled only on Windows). The GUI and the
 * command line tool both sit on top of this API, so a pack made in one is
 * bit-for-bit identical to the same pack made in the other.
 *
 * ALPHA POLICY
 *   Nothing in this library ever premultiplies, un-premultiplies, or
 *   otherwise lets alpha touch the colour channels. Pixels with alpha = 0
 *   keep their RGB data through loading, resampling and saving. The only
 *   place alpha multiplies anything is the per-slot greyscale filter, and
 *   only when that slot has its source "A" channel ticked.
 */
#ifndef CP_CORE_H
#define CP_CORE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CP_VERSION "1.0.0"

/* ---------------------------------------------------------------- images */

typedef enum { CP_U8 = 0, CP_U16 = 1, CP_F32 = 2 } cp_type;

typedef struct cp_image {
    int      w, h;
    cp_type  type;          /* storage type of data[] */
    void    *data;          /* w*h*4 interleaved RGBA, straight (never premultiplied) */
    int      src_channels;  /* channels in the file: 1=grey 2=grey+alpha 3=RGB 4=RGBA */
    int      src_bits;      /* bits per channel in the file (8, 16, 32 float...) */
    int      has_alpha;     /* file carries an alpha channel */
    int      alpha_used;    /* ...and at least one pixel is not fully opaque */
    int      is_grey;       /* R == G == B for every pixel */
    char     format[24];    /* "PNG", "TGA", "DDS BC7", ... */
} cp_image;

/* Load any supported file. path is UTF-8. Returns NULL and fills err on failure. */
cp_image *cp_load(const char *path_utf8, char *err, int errlen);
void      cp_free(cp_image *img);

/* Downscaled copy (aspect kept, longest side <= max_side) for previews.
   Always returns CP_F32 storage. Returns a deep copy if already small. */
cp_image *cp_make_proxy(const cp_image *img, int max_side);

/* Human readable one-liner: "2048 x 2048  RGBA 8-bit  colour" */
void cp_describe(const cp_image *img, char *buf, int buflen);

/* -------------------------------------------------------------- slot ops */

enum { CP_R = 0, CP_G = 1, CP_B = 2, CP_A = 3 };

enum { CP_W_REC709 = 0, CP_W_REC601 = 1, CP_W_EQUAL = 2 };
enum { CP_COMBINE_AVG = 0, CP_COMBINE_MIN = 1, CP_COMBINE_MAX = 2, CP_COMBINE_ADD = 3 };

typedef struct cp_slot_opts {
    int use[4];     /* which SOURCE channels feed this output channel (R,G,B,A) */
    int grey;       /* greyscale filter: weighted luma of ticked R/G/B, x A if A ticked */
    int weights;    /* CP_W_* used by the greyscale filter */
    int combine;    /* CP_COMBINE_* used when grey is off and >1 channel ticked */
    int invert;     /* v = 1 - v (applied to image-derived values, not to fill) */
    int fill;       /* 0..255 value written when the slot has no image */
} cp_slot_opts;

/* Defaults for a slot that just received an image.
   - R/G/B ticked (so greyscale sources give exactly their value), A unticked,
   - except: the Alpha slot ticks only A when the source has a real alpha channel. */
void cp_slot_defaults(cp_slot_opts *o, int slot, const cp_image *src);
/* Pass-through: tick only the source channel matching this slot. */
void cp_slot_passthrough(cp_slot_opts *o, int slot);
/* Default for an empty slot (fill 0 for RGB, 255 for alpha). */
void cp_slot_empty_defaults(cp_slot_opts *o, int slot);

/* Evaluate one slot over a whole image -> float plane of img->w * img->h. */
void cp_extract(const cp_image *img, const cp_slot_opts *o, float *out);

/* ----------------------------------------------------------- resampling */

enum {
    CP_FILTER_AUTO = 0,   /* area average when shrinking, Mitchell when enlarging */
    CP_FILTER_NEAREST,
    CP_FILTER_BILINEAR,
    CP_FILTER_BOX,
    CP_FILTER_CATMULL,
    CP_FILTER_MITCHELL,
    CP_FILTER_LANCZOS3,
    CP_FILTER_COUNT
};
extern const char *cp_filter_names[CP_FILTER_COUNT];   /* "auto", "nearest", ... */

/* Resample a single float plane. Never mixes channels, so it is alpha-safe. */
void cp_resize_plane(const float *src, int sw, int sh, float *dst, int dw, int dh, int filter);

/* ------------------------------------------------------------- packing */

enum {
    CP_SIZE_LARGEST = 0, CP_SIZE_SMALLEST,
    CP_SIZE_SLOT_R, CP_SIZE_SLOT_G, CP_SIZE_SLOT_B, CP_SIZE_SLOT_A,
    CP_SIZE_CUSTOM
};

typedef struct cp_pack_job {
    const cp_image *src[4];   /* NULL = empty slot (uses fill) */
    cp_slot_opts    slot[4];
    int             size_mode;
    int             custom_w, custom_h;
    int             filter;
} cp_pack_job;

/* Work out the output size. Returns 0 when it cannot (no sources & no custom size). */
int cp_output_size(const cp_pack_job *job, int *w, int *h);

/* Run the pack into four planes of w*h floats (caller allocates), clamped 0..1. */
int cp_pack(const cp_pack_job *job, int w, int h, float *planes[4]);

/* -------------------------------------------------------------- saving */

enum { CP_FMT_PNG8 = 0, CP_FMT_PNG16, CP_FMT_TGA, CP_FMT_COUNT };
enum { CP_ALPHA_AUTO = 0, CP_ALPHA_ALWAYS, CP_ALPHA_NEVER };

/* Resolve CP_ALPHA_AUTO: alpha is written when the A slot has an image or a fill other than 255. */
int cp_should_write_alpha(const cp_pack_job *job, int alpha_mode);

/* Save four planes. with_alpha=0 writes RGB only. path is UTF-8. */
int cp_save(const char *path_utf8, int fmt, int with_alpha, int w, int h,
            float *const planes[4], char *err, int errlen);

/* Pick a format from a file extension (".tga" -> TGA, otherwise PNG8). */
int cp_format_from_ext(const char *path_utf8, int fallback);

/* -------------------------------------------------------------- utils */

/* fopen that accepts UTF-8 on Windows. */
#include <stdio.h>
FILE *cp_fopen(const char *path_utf8, const char *mode);

#ifdef __cplusplus
}
#endif
#endif
