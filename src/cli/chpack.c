/*
 * chpack - Channel Packer command line.
 *
 *   chpack -r ao.png -g rough.png -b metal.png -o orm.png
 *   chpack -r packed.png --ch g -o green_as_red.png
 *   chpack -r albedo.png --grey -a albedo.png --ch a -o out.png --format png16
 *
 * Run "chpack --help" for the full reference.
 */
#include "../core/cp_core.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

static const char *USAGE =
"chpack " CP_VERSION " - pack up to four images into the R, G, B and A channels of one image.\n"
"\n"
"USAGE\n"
"  chpack [-r SRC [slot options]] [-g SRC ...] [-b SRC ...] [-a SRC ...] -o OUT [options]\n"
"  chpack --info FILE [FILE...]\n"
"\n"
"SLOTS\n"
"  -r, -g, -b, -a SRC     Source image for that output channel. Use \"none\" for an\n"
"                         empty slot (it is filled with --fill). The same file may\n"
"                         be used in several slots; it is only loaded once.\n"
"\n"
"SLOT OPTIONS (apply to the most recent -r/-g/-b/-a)\n"
"  --ch CHANNELS          Source channels to use, any of r g b a (e.g. g, rgb, ga).\n"
"                         Default: rgb. For -a, default is a when the source has a\n"
"                         real (non-opaque) alpha channel, otherwise rgb.\n"
"  --grey[=W]             Greyscale filter: weighted luma of the chosen r/g/b.\n"
"                         If 'a' is also chosen, the result is multiplied by alpha\n"
"                         (the only time alpha ever multiplies anything).\n"
"                         W = 709 (default), 601 or avg.\n"
"  --combine MODE         How several channels merge when --grey is off:\n"
"                         avg (default), min, max, add. Alpha never multiplies here.\n"
"  --invert               Output 1 - value.\n"
"  --fill N               0-255 value used when the slot is empty or no channel is\n"
"                         chosen. Defaults: 0 for r/g/b, 255 for a.\n"
"\n"
"OUTPUT\n"
"  -o, --out FILE         Output path (.png or .tga).\n"
"  --format F             png8, png16 or tga. Default: from the extension (png8).\n"
"  --alpha MODE           auto (default: write alpha if the A slot has a source or\n"
"                         a fill other than 255), always, never.\n"
"  --size S               largest (default), smallest, r, g, b, a (match that slot)\n"
"                         or WIDTHxHEIGHT.\n"
"  --filter F             Resampling when sizes differ: auto (area when shrinking,\n"
"                         Mitchell when enlarging), nearest, bilinear, box,\n"
"                         catmull, mitchell, lanczos.\n"
"  -q, --quiet            Print nothing on success.\n"
"\n"
"Pixels are never premultiplied: a pixel with alpha 0 keeps its R, G and B data.\n";

typedef struct {
    const char *path;          /* NULL = not mentioned, "none" = explicitly empty */
    int set_ch; int ch[4];
    int set_grey; int grey; int weights;
    int set_combine; int combine;
    int set_invert;
    int set_fill; int fill;
} slot_args;

static int lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static int ieq(const char *a, const char *b) { while (*a && *b) { if (lower(*a) != lower(*b)) return 0; a++; b++; } return *a == *b; }

static int slot_index(const char *a)
{
    if (strcmp(a, "-r") == 0 || strcmp(a, "--red") == 0) return 0;
    if (strcmp(a, "-g") == 0 || strcmp(a, "--green") == 0) return 1;
    if (strcmp(a, "-b") == 0 || strcmp(a, "--blue") == 0) return 2;
    if (strcmp(a, "-a") == 0 || strcmp(a, "--alpha-src") == 0) return 3;
    return -1;
}

static int parse_weights(const char *v)
{
    if (!v || strcmp(v, "709") == 0) return CP_W_REC709;
    if (strcmp(v, "601") == 0) return CP_W_REC601;
    if (ieq(v, "avg") || ieq(v, "equal")) return CP_W_EQUAL;
    return -1;
}

static int die(const char *msg, const char *arg)
{
    if (arg) fprintf(stderr, "chpack: %s: %s\n", msg, arg);
    else fprintf(stderr, "chpack: %s\n", msg);
    fprintf(stderr, "Run 'chpack --help' for usage.\n");
    return 1;
}

static int run(int argc, char **argv)
{
    slot_args sa[4];
    memset(sa, 0, sizeof sa);
    const char *out = NULL;
    int fmt = -1, alpha_mode = CP_ALPHA_AUTO, quiet = 0, filter = CP_FILTER_AUTO;
    int size_mode = CP_SIZE_LARGEST, cw = 0, chh = 0;
    int cur = -1;

    if (argc < 2) { fputs(USAGE, stdout); return 1; }

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *next = i + 1 < argc ? argv[i + 1] : NULL;
        int si = slot_index(a);
        if (si >= 0) {
            if (!next) return die("missing source after", a);
            sa[si].path = next; cur = si; i++;
        } else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0 || strcmp(a, "/?") == 0) {
            fputs(USAGE, stdout); return 0;
        } else if (strcmp(a, "--version") == 0) {
            printf("chpack %s\n", CP_VERSION); return 0;
        } else if (strcmp(a, "--info") == 0) {
            int rc = 0;
            for (int k = i + 1; k < argc; k++) {
                char err[256], desc[256];
                cp_image *img = cp_load(argv[k], err, sizeof err);
                if (!img) { fprintf(stderr, "%s: %s\n", argv[k], err); rc = 2; continue; }
                cp_describe(img, desc, sizeof desc);
                printf("%s: %s%s\n", argv[k], desc, img->alpha_used ? "  (alpha used)" : "");
                cp_free(img);
            }
            return rc;
        } else if (strcmp(a, "--ch") == 0 || strcmp(a, "--channels") == 0) {
            if (cur < 0) return die("--ch must follow -r/-g/-b/-a", NULL);
            if (!next) return die("missing value for", a);
            memset(sa[cur].ch, 0, sizeof sa[cur].ch);
            if (ieq(next, "none")) next = "-";
            for (const char *p = next; *p; p++) {
                switch (lower(*p)) {
                case 'r': sa[cur].ch[0] = 1; break;
                case 'g': sa[cur].ch[1] = 1; break;
                case 'b': sa[cur].ch[2] = 1; break;
                case 'a': sa[cur].ch[3] = 1; break;
                case '-': break; /* "-" or "none": nothing ticked */
                default: return die("bad channel list (use r, g, b, a)", next);
                }
            }
            sa[cur].set_ch = 1; i++;
        } else if (strncmp(a, "--grey", 6) == 0 || strncmp(a, "--gray", 6) == 0) {
            if (cur < 0) return die("--grey must follow -r/-g/-b/-a", NULL);
            const char *v = a[6] == '=' ? a + 7 : (a[6] == 0 ? NULL : "?");
            int w = parse_weights(v);
            if (w < 0) return die("bad greyscale weights (709, 601, avg)", a);
            sa[cur].set_grey = 1; sa[cur].grey = 1; sa[cur].weights = w;
        } else if (strcmp(a, "--no-grey") == 0 || strcmp(a, "--no-gray") == 0) {
            if (cur < 0) return die("--no-grey must follow -r/-g/-b/-a", NULL);
            sa[cur].set_grey = 1; sa[cur].grey = 0; sa[cur].weights = 0;
        } else if (strcmp(a, "--combine") == 0) {
            if (cur < 0) return die("--combine must follow -r/-g/-b/-a", NULL);
            if (!next) return die("missing value for", a);
            int m = ieq(next, "avg") || ieq(next, "average") ? CP_COMBINE_AVG : ieq(next, "min") ? CP_COMBINE_MIN :
                    ieq(next, "max") ? CP_COMBINE_MAX : ieq(next, "add") ? CP_COMBINE_ADD : -1;
            if (m < 0) return die("bad combine mode (avg, min, max, add)", next);
            sa[cur].set_combine = 1; sa[cur].combine = m; i++;
        } else if (strcmp(a, "--invert") == 0) {
            if (cur < 0) return die("--invert must follow -r/-g/-b/-a", NULL);
            sa[cur].set_invert = 1;
        } else if (strcmp(a, "--fill") == 0) {
            if (cur < 0) return die("--fill must follow -r/-g/-b/-a", NULL);
            if (!next) return die("missing value for", a);
            char *end; long v = strtol(next, &end, 10);
            if (*end || v < 0 || v > 255) return die("--fill must be 0-255", next);
            sa[cur].set_fill = 1; sa[cur].fill = (int)v; i++;
        } else if (strcmp(a, "-o") == 0 || strcmp(a, "--out") == 0) {
            if (!next) return die("missing value for", a);
            out = next; i++;
        } else if (strcmp(a, "--format") == 0) {
            if (!next) return die("missing value for", a);
            fmt = ieq(next, "png8") || ieq(next, "png") ? CP_FMT_PNG8 : ieq(next, "png16") ? CP_FMT_PNG16 : ieq(next, "tga") ? CP_FMT_TGA : -2;
            if (fmt == -2) return die("bad format (png8, png16, tga)", next);
            i++;
        } else if (strcmp(a, "--alpha") == 0) {
            if (!next) return die("missing value for", a);
            alpha_mode = ieq(next, "auto") ? CP_ALPHA_AUTO : ieq(next, "always") ? CP_ALPHA_ALWAYS : ieq(next, "never") ? CP_ALPHA_NEVER : -1;
            if (alpha_mode < 0) return die("bad alpha mode (auto, always, never)", next);
            i++;
        } else if (strcmp(a, "--size") == 0) {
            if (!next) return die("missing value for", a);
            if (ieq(next, "largest")) size_mode = CP_SIZE_LARGEST;
            else if (ieq(next, "smallest")) size_mode = CP_SIZE_SMALLEST;
            else if (ieq(next, "r")) size_mode = CP_SIZE_SLOT_R;
            else if (ieq(next, "g")) size_mode = CP_SIZE_SLOT_G;
            else if (ieq(next, "b")) size_mode = CP_SIZE_SLOT_B;
            else if (ieq(next, "a")) size_mode = CP_SIZE_SLOT_A;
            else if (sscanf(next, "%dx%d", &cw, &chh) == 2 && cw > 0 && chh > 0 && cw <= 65536 && chh <= 65536) size_mode = CP_SIZE_CUSTOM;
            else return die("bad size (largest, smallest, r, g, b, a, WxH)", next);
            i++;
        } else if (strcmp(a, "--filter") == 0) {
            if (!next) return die("missing value for", a);
            filter = -1;
            for (int f = 0; f < CP_FILTER_COUNT; f++) if (ieq(next, cp_filter_names[f])) filter = f;
            if (ieq(next, "catmull-rom")) filter = CP_FILTER_CATMULL;
            if (ieq(next, "lanczos3")) filter = CP_FILTER_LANCZOS3;
            if (filter < 0) return die("bad filter", next);
            i++;
        } else if (strcmp(a, "-q") == 0 || strcmp(a, "--quiet") == 0) {
            quiet = 1;
        } else {
            return die("unknown argument", a);
        }
    }
    if (!out) return die("no output file (-o)", NULL);
    if (fmt < 0) fmt = cp_format_from_ext(out, CP_FMT_PNG8);
    else if (fmt == CP_FMT_PNG16 && cp_format_from_ext(out, CP_FMT_PNG16) == CP_FMT_TGA)
        return die("TGA cannot hold 16-bit data; use a .png output", out);

    /* load sources (each distinct path once) */
    cp_image *imgs[4] = { 0 };
    cp_pack_job job;
    memset(&job, 0, sizeof job);
    int rc = 0;
    for (int s = 0; s < 4; s++) {
        cp_slot_empty_defaults(&job.slot[s], s);
        if (!sa[s].path || ieq(sa[s].path, "none")) continue;
        for (int k = 0; k < s; k++)
            if (imgs[k] && sa[k].path && strcmp(sa[k].path, sa[s].path) == 0) { imgs[s] = imgs[k]; break; }
        if (!imgs[s]) {
            char err[256];
            imgs[s] = cp_load(sa[s].path, err, sizeof err);
            if (!imgs[s]) { fprintf(stderr, "chpack: %s: %s\n", sa[s].path, err); rc = 2; goto done; }
        }
        cp_slot_defaults(&job.slot[s], s, imgs[s]);
    }
    for (int s = 0; s < 4; s++) {
        cp_slot_opts *o = &job.slot[s];
        if (sa[s].set_ch) memcpy(o->use, sa[s].ch, sizeof o->use);
        if (sa[s].set_grey) { o->grey = sa[s].grey; o->weights = sa[s].weights; }
        if (sa[s].set_combine) o->combine = sa[s].combine;
        if (sa[s].set_invert) o->invert = 1;
        if (sa[s].set_fill) o->fill = sa[s].fill;
        job.src[s] = imgs[s];
    }
    job.size_mode = size_mode; job.custom_w = cw; job.custom_h = chh; job.filter = filter;

    int w, h;
    if (!cp_output_size(&job, &w, &h)) { rc = die("no source images; give at least one, or --size WxH", NULL); goto done; }

    float *planes[4] = { 0 };
    for (int c = 0; c < 4; c++) {
        planes[c] = (float *)malloc(sizeof(float) * (size_t)w * h);
        if (!planes[c]) { fprintf(stderr, "chpack: out of memory\n"); rc = 3; goto free_planes; }
    }
    if (!cp_pack(&job, w, h, planes)) { fprintf(stderr, "chpack: out of memory\n"); rc = 3; goto free_planes; }
    {
        int with_alpha = cp_should_write_alpha(&job, alpha_mode);
        char err[256];
        if (!cp_save(out, fmt, with_alpha, w, h, planes, err, sizeof err)) {
            fprintf(stderr, "chpack: %s: %s\n", out, err); rc = 3;
        } else if (!quiet) {
            static const char *fn[] = { "PNG 8-bit", "PNG 16-bit", "TGA" };
            printf("Wrote %s  (%dx%d %s, %s)\n", out, w, h, with_alpha ? "RGBA" : "RGB", fn[fmt]);
        }
    }
free_planes:
    for (int c = 0; c < 4; c++) free(planes[c]);
done:
    for (int s = 0; s < 4; s++) {
        int dup = 0;
        for (int k = 0; k < s; k++) if (imgs[k] == imgs[s]) dup = 1;
        if (!dup) cp_free(imgs[s]);
    }
    return rc;
}

#ifdef _WIN32
int main(void)
{
    int argc = 0;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    char **argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    for (int i = 0; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
        argv[i] = (char *)malloc((size_t)n);
        WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, argv[i], n, NULL, NULL);
    }
    SetConsoleOutputCP(CP_UTF8);
    int rc = run(argc, argv);
    LocalFree(wargv);
    return rc;
}
#else
int main(int argc, char **argv) { return run(argc, argv); }
#endif
