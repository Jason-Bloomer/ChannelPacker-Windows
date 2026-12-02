/*
 * Channel Packer - Win32 GUI.
 *
 * Four slot cards (output R, G, B, A), each with its own source image and
 * options, a live output preview, and output settings. Single instance: when
 * Explorer launches one process per selected file, the extra processes hand
 * their file to the running window and exit.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../core/cp_core.h"
#include "shell.h"

#define APP_CLASS   L"ChannelPackerWnd"
#define APP_TITLE   L"Channel Packer"
#define REG_KEY     L"Software\\ChannelPacker"
#define MUTEX_NAME  L"Local\\ChannelPacker.SingleInstance"
#define COPYDATA_ID 0x43504B31u
#define PROXY_MAX   1024
#define PV_MAX      768
#define TIMER_BURST 1
#define BURST_MS    500
#define MAX_PATHW   1024

/* -------------------------------------------------------------- control IDs */

enum { /* per-slot, offset from SLOT_ID(s) */
    SC_BROWSE, SC_CLEAR, SC_USE_LBL, SC_CH_R, SC_CH_G, SC_CH_B, SC_CH_A,
    SC_GREY, SC_WEIGHTS, SC_COMBINE_LBL, SC_COMBINE, SC_INVERT, SC_FILL_LBL, SC_FILL, SC_FILL_UD,
    SC_COUNT
};
#define SLOT_ID(s) (1000 + (s) * 32)

enum { /* global */
    GC_VIEW, GC_SIZE_LBL, GC_SIZE, GC_CUSTOM_LBL, GC_CW, GC_X_LBL, GC_CH, GC_FILTER_LBL, GC_FILTER,
    GC_FORMAT_LBL, GC_FORMAT, GC_ALPHA_LBL, GC_ALPHA, GC_SAVEAS, GC_SAVE, GC_COPYCMD, GC_CLEARALL,
    GC_SHELL, GC_COUNT
};
#define GLOBAL_ID(i) (2000 + (i))

enum { ACC_SAVE = 3000, ACC_SAVEAS, ACC_RELOAD, ACC_OPEN };

/* ------------------------------------------------------------------ state */

typedef struct Entry {
    wchar_t   path[MAX_PATHW];
    FILETIME  mtime;
    cp_image *img, *proxy;
    BYTE     *dib;          /* proxy as 24-bit BGR, alpha ignored (source inset) */
    int       refs;
    wchar_t   info[256];
} Entry;

typedef struct Slot {
    Entry        *e;
    cp_slot_opts  o;
    int           touched;  /* user changed options while empty: keep them on load */
    HWND          c[SC_COUNT];
    RECT          card, hdr, thumb, name, info;
} Slot;

static HINSTANCE g_inst;
static HWND      g_hwnd, g_tip;
static UINT      g_dpi = 96;
static HFONT     g_font, g_fontBold, g_fontHdr, g_fontSmall;
static HBRUSH    g_brCard, g_brBg;
static Slot      g_s[4];
static HWND      g_c[GC_COUNT];
static RECT      g_pvCard, g_pvRect, g_setCard, g_statusRect, g_outTitle, g_setTitle;
static int       g_syncing;

static struct { int size_mode, cw, ch, filter, fmt, alpha, view; } g_cfg = {
    CP_SIZE_LARGEST, 2048, 2048, CP_FILTER_AUTO, CP_FMT_PNG8, CP_ALPHA_AUTO, 0
};

static int    g_outW, g_outH, g_pvW, g_pvH;
static float *g_pv[4];
static BYTE  *g_slotDib[4], *g_outDib;
static wchar_t g_lastSave[MAX_PATHW];
static wchar_t g_status[512], g_status2[512];

static int   g_press = -1, g_dragging, g_dropTarget = -1;
static POINT g_pressPt;

typedef struct { wchar_t slot; wchar_t *path; } Pending;
static Pending  g_pending[64];
static int      g_npending;
static wchar_t  g_ptPath[MAX_PATHW];   /* last single file spread over all four slots... */
static DWORD    g_ptTick;              /* ...and when, so late multi-select arrivals can re-flow */

static const COLORREF k_chColor[4] = { RGB(214, 51, 64), RGB(38, 158, 84), RGB(40, 104, 230), RGB(96, 104, 114) };
static const wchar_t *k_chName[4] = { L"Red", L"Green", L"Blue", L"Alpha" };
static const wchar_t *k_chLetter[4] = { L"R", L"G", L"B", L"A" };

static int S(int v) { return MulDiv(v, (int)g_dpi, 96); }

static void update_preview(void);
static void sync_slot_controls(int s);

/* ----------------------------------------------------------------- strings */

static void w2u(const wchar_t *w, char *u, int n) { if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, u, n, NULL, NULL)) u[0] = 0; }
static void u2w(const char *u, wchar_t *w, int n) { if (!MultiByteToWideChar(CP_UTF8, 0, u, -1, w, n)) w[0] = 0; }

static void wcopy(wchar_t *dst, size_t n, const wchar_t *src)
{
    if (!n) return;
    wcsncpy(dst, src, n - 1);
    dst[n - 1] = 0;
}

static void errbox(const wchar_t *what, const wchar_t *path, const char *err)
{
    wchar_t werr[300], msg[1600];
    u2w(err, werr, 300);
    _snwprintf(msg, 1599, L"%ls\n\n%ls\n\n%ls", what, path ? path : L"", werr);
    msg[1599] = 0;
    MessageBoxW(g_hwnd, msg, APP_TITLE, MB_OK | MB_ICONWARNING);
}

/* ----------------------------------------------------------------- entries */

static Entry *g_entries[8];

static int file_mtime(const wchar_t *path, FILETIME *ft)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &d)) return 0;
    *ft = d.ftLastWriteTime;
    return 1;
}

static void entry_build_dib(Entry *e)
{
    const cp_image *p = e->proxy;
    int stride = (p->w * 3 + 3) & ~3;
    free(e->dib);
    e->dib = (BYTE *)malloc((size_t)stride * p->h);
    if (!e->dib) return;
    const float *f = (const float *)p->data;
    for (int y = 0; y < p->h; y++) {
        BYTE *row = e->dib + (size_t)y * stride;
        for (int x = 0; x < p->w; x++) {
            const float *px = f + ((size_t)y * p->w + x) * 4;
            for (int c = 0; c < 3; c++) {
                float v = px[2 - c];
                row[x * 3 + c] = (BYTE)(v <= 0 ? 0 : v >= 1 ? 255 : (int)(v * 255.0f + 0.5f));
            }
        }
    }
}

/* Load (or reload) the files behind an entry. Returns 0 and fills err on failure. */
static int entry_load_files(Entry *e, char *err, int errlen)
{
    char upath[MAX_PATHW * 3];
    w2u(e->path, upath, sizeof upath);
    cp_image *img = cp_load(upath, err, errlen);
    if (!img) return 0;
    cp_image *proxy = cp_make_proxy(img, PROXY_MAX);
    if (!proxy) { cp_free(img); snprintf(err, (size_t)errlen, "Out of memory"); return 0; }
    cp_free(e->img); cp_free(e->proxy);
    e->img = img; e->proxy = proxy;
    file_mtime(e->path, &e->mtime);
    char desc[256];
    cp_describe(img, desc, sizeof desc);
    u2w(desc, e->info, 256);
    entry_build_dib(e);
    return 1;
}

static Entry *entry_get(const wchar_t *path, char *err, int errlen)
{
    wchar_t full[MAX_PATHW];
    if (!GetFullPathNameW(path, MAX_PATHW, full, NULL)) wcopy(full, MAX_PATHW, path);
    for (int i = 0; i < 8; i++)
        if (g_entries[i] && _wcsicmp(g_entries[i]->path, full) == 0) { g_entries[i]->refs++; return g_entries[i]; }
    int slot = -1;
    for (int i = 0; i < 8; i++) if (!g_entries[i]) { slot = i; break; }
    if (slot < 0) { snprintf(err, (size_t)errlen, "Too many open images"); return NULL; }
    Entry *e = (Entry *)calloc(1, sizeof(Entry));
    if (!e) { snprintf(err, (size_t)errlen, "Out of memory"); return NULL; }
    wcopy(e->path, MAX_PATHW, full);
    HCURSOR old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    int ok = entry_load_files(e, err, errlen);
    SetCursor(old);
    if (!ok) { free(e); return NULL; }
    e->refs = 1;
    g_entries[slot] = e;
    return e;
}

static void entry_release(Entry *e)
{
    if (!e || --e->refs > 0) return;
    for (int i = 0; i < 8; i++) if (g_entries[i] == e) g_entries[i] = NULL;
    cp_free(e->img); cp_free(e->proxy); free(e->dib); free(e);
}

/* Reload entries whose file changed on disk (or all of them when force). */
static void reload_changed(int force)
{
    int any = 0;
    for (int i = 0; i < 8; i++) {
        Entry *e = g_entries[i];
        if (!e) continue;
        FILETIME ft;
        if (!file_mtime(e->path, &ft)) continue;
        if (!force && CompareFileTime(&ft, &e->mtime) == 0) continue;
        char err[256];
        if (entry_load_files(e, err, sizeof err)) any = 1;
    }
    if (any || force) {
        if (any) _snwprintf(g_status2, 511, L"Reloaded changed source files.");
        update_preview();
    }
}

/* ------------------------------------------------------------------- slots */

enum { LOAD_KEEP = 0, LOAD_PASSTHROUGH = 1 };

static void slot_set_entry(int s, Entry *e, int mode)
{
    Slot *sl = &g_s[s];
    int was_empty = sl->e == NULL;
    entry_release(sl->e);
    sl->e = e;
    if (mode == LOAD_PASSTHROUGH) { cp_slot_passthrough(&sl->o, s); sl->touched = 0; }
    else if (was_empty && !sl->touched) cp_slot_defaults(&sl->o, s, e->img);
    sync_slot_controls(s);
}

static int load_into(int s, const wchar_t *path, int mode)
{
    char err[256] = "";
    Entry *e = entry_get(path, err, sizeof err);
    if (!e) { errbox(L"Could not load image:", path, err); return 0; }
    slot_set_entry(s, e, mode);
    return 1;
}

static void slot_clear(int s)
{
    Slot *sl = &g_s[s];
    int fill = sl->o.fill;
    entry_release(sl->e);
    sl->e = NULL;
    cp_slot_empty_defaults(&sl->o, s);
    sl->o.fill = fill;
    sl->touched = 0;
    sync_slot_controls(s);
}

static void slot_swap(int a, int b)
{
    Entry *te = g_s[a].e; cp_slot_opts to = g_s[a].o; int tt = g_s[a].touched;
    g_s[a].e = g_s[b].e; g_s[a].o = g_s[b].o; g_s[a].touched = g_s[b].touched;
    g_s[b].e = te; g_s[b].o = to; g_s[b].touched = tt;
    sync_slot_controls(a);
    sync_slot_controls(b);
}

static int all_empty(void) { for (int s = 0; s < 4; s++) if (g_s[s].e) return 0; return 1; }

static int cmp_wstr(const void *a, const void *b) { return StrCmpLogicalW(*(const wchar_t *const *)a, *(const wchar_t *const *)b); }

/* Files that arrived without an explicit slot: one file into an empty window goes into
   all four slots as a pass-through (ready for swizzling); otherwise fill empty slots in order. */
static int is_recent_passthrough(void)
{
    if (!g_ptTick || GetTickCount() - g_ptTick > 4000) return 0;
    for (int s = 0; s < 4; s++) if (!g_s[s].e || _wcsicmp(g_s[s].e->path, g_ptPath) != 0) return 0;
    return 1;
}

static void assign_auto(wchar_t **files, int n)
{
    if (n <= 0) return;
    /* A multi-select from Explorer arrives as one process per file. If the first file arrived
       alone and was spread over all four slots moments ago, undo that and treat them together. */
    if (is_recent_passthrough()) {
        wchar_t *all[65];
        all[0] = g_ptPath;
        for (int i = 0; i < n && i < 64; i++) all[i + 1] = files[i];
        int total = n < 64 ? n + 1 : 65;
        g_ptTick = 0;
        for (int s = 0; s < 4; s++) slot_clear(s);
        wchar_t keep[MAX_PATHW];
        wcopy(keep, MAX_PATHW, g_ptPath);
        all[0] = keep;
        assign_auto(all, total);
        return;
    }
    qsort(files, (size_t)n, sizeof *files, cmp_wstr);
    if (n == 1 && all_empty()) {
        char err[256] = "";
        Entry *e = entry_get(files[0], err, sizeof err);
        if (!e) { errbox(L"Could not load image:", files[0], err); return; }
        for (int s = 0; s < 4; s++) {
            if (s > 0) e->refs++;
            slot_set_entry(s, e, LOAD_PASSTHROUGH);
        }
        wcopy(g_ptPath, MAX_PATHW, e->path);
        g_ptTick = GetTickCount();
        if (!g_ptTick) g_ptTick = 1;
        _snwprintf(g_status2, 511, L"One image: each channel passes straight through. Untick / tick source channels to swizzle.");
        return;
    }
    int next_replace = 0, skipped = 0;
    for (int i = 0; i < n; i++) {
        int target = -1;
        for (int s = 0; s < 4; s++) if (!g_s[s].e) { target = s; break; }
        if (target < 0) {
            if (next_replace >= 4) { skipped++; continue; }
            target = next_replace++;
            _snwprintf(g_status2, 511, L"All slots were full: replaced %ls.", k_chName[target]);
        }
        load_into(target, files[i], LOAD_KEEP);
    }
    if (skipped) _snwprintf(g_status2, 511, L"%d extra file(s) ignored - there are only four channels.", skipped);
}

static void flush_pending(void)
{
    KillTimer(g_hwnd, TIMER_BURST);
    Pending batch[64];
    int n = g_npending;
    memcpy(batch, g_pending, sizeof(Pending) * (size_t)n);
    g_npending = 0;

    /* explicit "Load into X": several files for one channel spill into the following channels */
    static const wchar_t letters[4] = { L'r', L'g', L'b', L'a' };
    for (int t = 0; t < 4; t++) {
        wchar_t *files[64];
        int k = 0;
        for (int i = 0; i < n; i++) if (batch[i].slot == letters[t]) files[k++] = batch[i].path;
        if (!k) continue;
        qsort(files, (size_t)k, sizeof *files, cmp_wstr);
        for (int i = 0; i < k && t + i < 4; i++) load_into(t + i, files[i], LOAD_KEEP);
        g_ptTick = 0;
    }
    wchar_t *autos[64];
    int na = 0;
    for (int i = 0; i < n; i++) if (batch[i].slot == L'*') autos[na++] = batch[i].path;
    assign_auto(autos, na);

    for (int i = 0; i < n; i++) free(batch[i].path);
    update_preview();
}

/* Payload: "<slot>\n<path>\n<path>..." where slot is r/g/b/a or * for auto.
   Everything is collected for a moment, because Explorer starts one process per selected file. */
static void handle_files(const wchar_t *payload)
{
    wchar_t slotc = payload[0];
    if (slotc != L'r' && slotc != L'g' && slotc != L'b' && slotc != L'a') slotc = L'*';
    const wchar_t *p = wcschr(payload, L'\n');
    while (p && *p) {
        p++;
        const wchar_t *end = wcschr(p, L'\n');
        size_t len = end ? (size_t)(end - p) : wcslen(p);
        if (len > 0 && len < MAX_PATHW && g_npending < 64) {
            wchar_t *path = (wchar_t *)malloc((len + 1) * sizeof(wchar_t));
            if (path) {
                wmemcpy(path, p, len); path[len] = 0;
                g_pending[g_npending].slot = slotc;
                g_pending[g_npending].path = path;
                g_npending++;
            }
        }
        p = end;
    }
    if (g_npending) SetTimer(g_hwnd, TIMER_BURST, BURST_MS, NULL);
}

/* ------------------------------------------------------------------ preview */

static void build_job(cp_pack_job *job, int proxies)
{
    memset(job, 0, sizeof *job);
    for (int s = 0; s < 4; s++) {
        job->src[s] = g_s[s].e ? (proxies ? g_s[s].e->proxy : g_s[s].e->img) : NULL;
        job->slot[s] = g_s[s].o;
    }
    job->size_mode = g_cfg.size_mode;
    job->custom_w = g_cfg.cw;
    job->custom_h = g_cfg.ch;
    job->filter = g_cfg.filter;
}

static inline BYTE q8(float v) { return (BYTE)(v <= 0 ? 0 : v >= 1 ? 255 : (int)(v * 255.0f + 0.5f)); }

static void build_dibs(void)
{
    int stride = (g_pvW * 3 + 3) & ~3;
    size_t sz = (size_t)stride * g_pvH;
    for (int s = 0; s < 4; s++) {
        free(g_slotDib[s]);
        g_slotDib[s] = (BYTE *)malloc(sz);
        if (!g_slotDib[s]) continue;
        for (int y = 0; y < g_pvH; y++) {
            BYTE *row = g_slotDib[s] + (size_t)y * stride;
            const float *src = g_pv[s] + (size_t)y * g_pvW;
            for (int x = 0; x < g_pvW; x++) row[x * 3] = row[x * 3 + 1] = row[x * 3 + 2] = q8(src[x]);
        }
    }
    free(g_outDib);
    g_outDib = (BYTE *)malloc(sz);
    if (!g_outDib) return;
    const int view = g_cfg.view;
    const int cell = 8 > g_pvW / 32 ? 8 : g_pvW / 32;
    for (int y = 0; y < g_pvH; y++) {
        BYTE *row = g_outDib + (size_t)y * stride;
        for (int x = 0; x < g_pvW; x++) {
            size_t i = (size_t)y * g_pvW + x;
            float r = g_pv[0][i], g = g_pv[1][i], b = g_pv[2][i], a = g_pv[3][i];
            switch (view) {
            case 1: { /* RGBA over checkerboard */
                float ck = (((x / cell) + (y / cell)) & 1) ? 0.80f : 0.62f;
                r = r * a + ck * (1 - a); g = g * a + ck * (1 - a); b = b * a + ck * (1 - a);
            } break;
            case 2: g = b = r; break;
            case 3: r = b = g; break;
            case 4: r = g = b; break;
            case 5: r = g = b = a; break;
            default: break;
            }
            row[x * 3] = q8(b); row[x * 3 + 1] = q8(g); row[x * 3 + 2] = q8(r);
        }
    }
}

static void update_status(void)
{
    static const wchar_t *fmtname[] = { L"PNG 8-bit", L"PNG 16-bit", L"TGA 8-bit" };
    if (!g_outW) { _snwprintf(g_status, 511, L"No output yet - add a source image, or choose a custom size."); return; }
    cp_pack_job job;
    build_job(&job, 0);
    int wa = cp_should_write_alpha(&job, g_cfg.alpha);
    wchar_t resampled[64] = L"";
    for (int s = 0; s < 4; s++) {
        if (g_s[s].e && (g_s[s].e->img->w != g_outW || g_s[s].e->img->h != g_outH)) {
            wcscat(resampled, resampled[0] ? L", " : L"");
            wcscat(resampled, k_chLetter[s]);
        }
    }
    _snwprintf(g_status, 511, L"Output: %d \x00D7 %d  \x00B7  %ls  \x00B7  %ls%ls%ls", g_outW, g_outH,
               wa ? L"RGBA" : L"RGB (no alpha)", fmtname[g_cfg.fmt],
               resampled[0] ? L"\nResampled to fit: " : L"", resampled);
    g_status[511] = 0;
}

static void update_preview(void)
{
    cp_pack_job full, prox;
    build_job(&full, 0);
    build_job(&prox, 1);
    int ow, oh;
    if (!cp_output_size(&full, &ow, &oh)) {
        g_outW = g_outH = g_pvW = g_pvH = 0;
    } else {
        g_outW = ow; g_outH = oh;
        int pw = ow, ph = oh;
        if (pw > PV_MAX || ph > PV_MAX) {
            if (pw >= ph) { ph = (int)((double)ph * PV_MAX / pw + 0.5); pw = PV_MAX; }
            else          { pw = (int)((double)pw * PV_MAX / ph + 0.5); ph = PV_MAX; }
        }
        if (pw < 1) pw = 1;
        if (ph < 1) ph = 1;
        int ok = 1;
        if (pw != g_pvW || ph != g_pvH || !g_pv[0]) {
            for (int c = 0; c < 4; c++) {
                free(g_pv[c]);
                g_pv[c] = (float *)malloc(sizeof(float) * (size_t)pw * ph);
                if (!g_pv[c]) ok = 0;
            }
        }
        g_pvW = pw; g_pvH = ph;
        if (ok && cp_pack(&prox, pw, ph, g_pv)) build_dibs();
        else g_pvW = g_pvH = 0;
    }
    update_status();
    EnableWindow(g_c[GC_SAVE], g_lastSave[0] && g_outW);
    EnableWindow(g_c[GC_SAVEAS], g_outW > 0);
    InvalidateRect(g_hwnd, NULL, FALSE);
}

/* ------------------------------------------------------------------ saving */

static void default_save_name(wchar_t *out, size_t n)
{
    const wchar_t *ext = g_cfg.fmt == CP_FMT_TGA ? L".tga" : L".png";
    for (int s = 0; s < 4; s++) {
        if (!g_s[s].e) continue;
        wchar_t base[MAX_PATHW];
        wcopy(base, MAX_PATHW, g_s[s].e->path);
        PathRemoveExtensionW(base);
        _snwprintf(out, n - 1, L"%ls_packed%ls", base, ext);
        out[n - 1] = 0;
        return;
    }
    _snwprintf(out, n - 1, L"packed%ls", ext);
    out[n - 1] = 0;
}

static int do_save_to(const wchar_t *path)
{
    cp_pack_job job;
    build_job(&job, 0);
    int w, h;
    if (!cp_output_size(&job, &w, &h)) return 0;
    char upath[MAX_PATHW * 3], err[256] = "";
    w2u(path, upath, sizeof upath);
    int fmt = cp_format_from_ext(upath, g_cfg.fmt);
    if (fmt == CP_FMT_TGA && g_cfg.fmt == CP_FMT_PNG16) {
        MessageBoxW(g_hwnd, L"TGA cannot hold 16-bit data. Saving as 8-bit TGA.", APP_TITLE, MB_OK | MB_ICONINFORMATION);
    }

    HCURSOR old = SetCursor(LoadCursor(NULL, IDC_WAIT));
    _snwprintf(g_status2, 511, L"Saving\x2026");
    InvalidateRect(g_hwnd, &g_statusRect, FALSE);
    UpdateWindow(g_hwnd);

    float *planes[4] = { 0 };
    int ok = 1;
    for (int c = 0; c < 4; c++) if (!(planes[c] = (float *)malloc(sizeof(float) * (size_t)w * h))) ok = 0;
    if (!ok) snprintf(err, sizeof err, "Out of memory for a %dx%d image", w, h);
    if (ok && !cp_pack(&job, w, h, planes)) { ok = 0; snprintf(err, sizeof err, "Out of memory"); }
    if (ok) ok = cp_save(upath, fmt, cp_should_write_alpha(&job, g_cfg.alpha), w, h, planes, err, sizeof err);
    for (int c = 0; c < 4; c++) free(planes[c]);
    SetCursor(old);

    if (!ok) { g_status2[0] = 0; errbox(L"Could not save:", path, err); return 0; }
    wcopy(g_lastSave, MAX_PATHW, path);
    _snwprintf(g_status2, 511, L"Saved %ls", PathFindFileNameW(path));
    SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, path, NULL);
    update_preview();
    return 1;
}

static void do_save(int ask)
{
    if (!g_outW) return;
    if (!ask && g_lastSave[0]) { do_save_to(g_lastSave); return; }
    wchar_t file[MAX_PATHW];
    if (g_lastSave[0]) wcopy(file, MAX_PATHW, g_lastSave);
    else default_save_name(file, MAX_PATHW);
    OPENFILENAMEW ofn = { 0 };
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"PNG image (*.png)\0*.png\0TGA image (*.tga)\0*.tga\0";
    ofn.nFilterIndex = g_cfg.fmt == CP_FMT_TGA ? 2 : 1;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATHW;
    ofn.lpstrDefExt = g_cfg.fmt == CP_FMT_TGA ? L"tga" : L"png";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (!GetSaveFileNameW(&ofn)) return;
    /* make the format combo follow the chosen extension */
    const wchar_t *ext = PathFindExtensionW(file);
    if (_wcsicmp(ext, L".tga") == 0 && g_cfg.fmt != CP_FMT_TGA) { g_cfg.fmt = CP_FMT_TGA; ComboBox_SetCurSel(g_c[GC_FORMAT], g_cfg.fmt); }
    else if (_wcsicmp(ext, L".png") == 0 && g_cfg.fmt == CP_FMT_TGA) { g_cfg.fmt = CP_FMT_PNG8; ComboBox_SetCurSel(g_c[GC_FORMAT], g_cfg.fmt); }
    do_save_to(file);
}

/* ------------------------------------------------------------ command line */

static void append(wchar_t *buf, size_t n, const wchar_t *fmt, ...)
{
    size_t len = wcslen(buf);
    if (len >= n - 1) return;
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf + len, n - len - 1, fmt, ap);
    va_end(ap);
    buf[n - 1] = 0;
}

static void copy_command_line(void)
{
    static wchar_t cmd[8192];
    wchar_t exe[MAX_PATHW], cli[MAX_PATHW];
    GetModuleFileNameW(NULL, exe, MAX_PATHW);
    wcopy(cli, MAX_PATHW, exe);
    PathRemoveFileSpecW(cli);
    PathAppendW(cli, L"chpack.exe");
    cmd[0] = 0;
    if (PathFileExistsW(cli)) append(cmd, 8192, L"\"%ls\"", cli);
    else append(cmd, 8192, L"chpack");

    static const wchar_t *flag[4] = { L"-r", L"-g", L"-b", L"-a" };
    static const wchar_t *wn[3] = { L"709", L"601", L"avg" };
    static const wchar_t *cn[4] = { L"avg", L"min", L"max", L"add" };
    for (int s = 0; s < 4; s++) {
        const cp_slot_opts *o = &g_s[s].o;
        int def_fill = s == 3 ? 255 : 0;
        if (!g_s[s].e) {
            if (o->fill != def_fill) append(cmd, 8192, L" %ls none --fill %d", flag[s], o->fill);
            continue;
        }
        append(cmd, 8192, L" %ls \"%ls\" --ch ", flag[s], g_s[s].e->path);
        int any = 0;
        for (int c = 0; c < 4; c++) if (o->use[c]) { append(cmd, 8192, L"%lc", L"rgba"[c]); any = 1; }
        if (!any) append(cmd, 8192, L"none");
        if (o->grey) append(cmd, 8192, L" --grey=%ls", wn[o->weights]);
        else if (o->combine != CP_COMBINE_AVG) append(cmd, 8192, L" --combine %ls", cn[o->combine]);
        if (o->invert) append(cmd, 8192, L" --invert");
        if (o->fill != def_fill) append(cmd, 8192, L" --fill %d", o->fill);
    }
    static const wchar_t *fmts[] = { L"png8", L"png16", L"tga" };
    static const wchar_t *alphas[] = { L"auto", L"always", L"never" };
    static const wchar_t *sizes[] = { L"largest", L"smallest", L"r", L"g", L"b", L"a" };
    wchar_t out[MAX_PATHW];
    if (g_lastSave[0]) wcopy(out, MAX_PATHW, g_lastSave); else default_save_name(out, MAX_PATHW);
    append(cmd, 8192, L" -o \"%ls\" --format %ls", out, fmts[g_cfg.fmt]);
    if (g_cfg.alpha != CP_ALPHA_AUTO) append(cmd, 8192, L" --alpha %ls", alphas[g_cfg.alpha]);
    if (g_cfg.size_mode == CP_SIZE_CUSTOM) append(cmd, 8192, L" --size %dx%d", g_cfg.cw, g_cfg.ch);
    else if (g_cfg.size_mode != CP_SIZE_LARGEST) append(cmd, 8192, L" --size %ls", sizes[g_cfg.size_mode]);
    if (g_cfg.filter != CP_FILTER_AUTO) {
        wchar_t fw[32]; u2w(cp_filter_names[g_cfg.filter], fw, 32);
        append(cmd, 8192, L" --filter %ls", fw);
    }

    if (!OpenClipboard(g_hwnd)) return;
    EmptyClipboard();
    size_t bytes = (wcslen(cmd) + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (h) {
        memcpy(GlobalLock(h), cmd, bytes);
        GlobalUnlock(h);
        if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
    }
    CloseClipboard();
    _snwprintf(g_status2, 511, L"Command line copied to the clipboard.");
    InvalidateRect(g_hwnd, &g_statusRect, FALSE);
}

/* ---------------------------------------------------------------- browsing */

static void browse(int s)
{
    static wchar_t buf[32768];
    buf[0] = 0;
    wchar_t dir[MAX_PATHW] = L"";
    for (int k = 0; k < 4; k++) {
        const Entry *e = g_s[(s + k) % 4].e;
        if (e) { wcopy(dir, MAX_PATHW, e->path); PathRemoveFileSpecW(dir); break; }
    }
    OPENFILENAMEW ofn = { 0 };
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter =
        L"Images\0*.png;*.tga;*.jpg;*.jpeg;*.bmp;*.psd;*.gif;*.hdr;*.dds;*.tif;*.tiff;*.pgm;*.ppm;*.pnm;*.pic;*.webp;*.jxr;*.wdp\0"
        L"All files (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 32768;
    ofn.lpstrInitialDir = dir[0] ? dir : NULL;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_ALLOWMULTISELECT;
    wchar_t title[64];
    _snwprintf(title, 63, L"Source for %ls", k_chName[s]); title[63] = 0;
    ofn.lpstrTitle = title;
    if (!GetOpenFileNameW(&ofn)) return;

    /* single file: buf = path; multiple: dir \0 name \0 name \0\0 -> fill from this slot onwards */
    const wchar_t *first = buf + wcslen(buf) + 1;
    if (!*first) {
        load_into(s, buf, LOAD_KEEP);
    } else {
        int t = s;
        for (const wchar_t *n = first; *n && t < 4; n += wcslen(n) + 1, t++) {
            wchar_t path[MAX_PATHW];
            wcopy(path, MAX_PATHW, buf);
            PathAppendW(path, n);
            load_into(t, path, LOAD_KEEP);
        }
    }
    update_preview();
}

/* -------------------------------------------------------------- controls */

static HWND mk(const wchar_t *cls, const wchar_t *text, DWORD style, int id, DWORD exstyle)
{
    HWND h = CreateWindowExW(exstyle, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10,
                             g_hwnd, (HMENU)(INT_PTR)id, g_inst, NULL);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_font, FALSE);
    return h;
}

static void tip(HWND ctl, const wchar_t *text)
{
    TOOLINFOW ti = { 0 };
    ti.cbSize = sizeof ti;
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = g_hwnd;
    ti.uId = (UINT_PTR)ctl;
    ti.lpszText = (LPWSTR)text;
    SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
}

static void combo_fill(HWND cb, const wchar_t *const *items, int n, int sel)
{
    for (int i = 0; i < n; i++) ComboBox_AddString(cb, items[i]);
    ComboBox_SetCurSel(cb, sel);
}

static void create_controls(void)
{
    g_tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, g_hwnd, NULL, g_inst, NULL);
    SendMessageW(g_tip, TTM_SETMAXTIPWIDTH, 0, S(340));
    SendMessageW(g_tip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 20000);

    static const wchar_t *weights[] = { L"Rec. 709", L"Rec. 601", L"Equal" };
    static const wchar_t *combine[] = { L"Average", L"Minimum", L"Maximum", L"Add" };
    for (int s = 0; s < 4; s++) {
        Slot *sl = &g_s[s];
        int id = SLOT_ID(s);
        sl->c[SC_BROWSE] = mk(L"BUTTON", L"Browse\x2026", BS_PUSHBUTTON | WS_TABSTOP, id + SC_BROWSE, 0);
        sl->c[SC_CLEAR] = mk(L"BUTTON", L"Clear", BS_PUSHBUTTON | WS_TABSTOP, id + SC_CLEAR, 0);
        sl->c[SC_USE_LBL] = mk(L"STATIC", L"Use", SS_LEFT, id + SC_USE_LBL, 0);
        for (int c = 0; c < 4; c++)
            sl->c[SC_CH_R + c] = mk(L"BUTTON", k_chLetter[c], BS_AUTOCHECKBOX | WS_TABSTOP, id + SC_CH_R + c, 0);
        sl->c[SC_GREY] = mk(L"BUTTON", L"Greyscale", BS_AUTOCHECKBOX | WS_TABSTOP, id + SC_GREY, 0);
        sl->c[SC_WEIGHTS] = mk(L"COMBOBOX", NULL, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, id + SC_WEIGHTS, 0);
        combo_fill(sl->c[SC_WEIGHTS], weights, 3, 0);
        sl->c[SC_COMBINE_LBL] = mk(L"STATIC", L"Combine", SS_LEFT, id + SC_COMBINE_LBL, 0);
        sl->c[SC_COMBINE] = mk(L"COMBOBOX", NULL, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, id + SC_COMBINE, 0);
        combo_fill(sl->c[SC_COMBINE], combine, 4, 0);
        sl->c[SC_INVERT] = mk(L"BUTTON", L"Invert", BS_AUTOCHECKBOX | WS_TABSTOP, id + SC_INVERT, 0);
        sl->c[SC_FILL_LBL] = mk(L"STATIC", L"Fill if empty", SS_LEFT, id + SC_FILL_LBL, 0);
        sl->c[SC_FILL] = mk(L"EDIT", L"0", ES_NUMBER | ES_CENTER | WS_TABSTOP, id + SC_FILL, WS_EX_CLIENTEDGE);
        SendMessageW(sl->c[SC_FILL], EM_SETLIMITTEXT, 3, 0);
        sl->c[SC_FILL_UD] = mk(UPDOWN_CLASSW, NULL, UDS_SETBUDDYINT | UDS_ARROWKEYS | UDS_NOTHOUSANDS, id + SC_FILL_UD, 0);
        SendMessageW(sl->c[SC_FILL_UD], UDM_SETBUDDY, (WPARAM)sl->c[SC_FILL], 0);
        SendMessageW(sl->c[SC_FILL_UD], UDM_SETRANGE32, 0, 255);

        tip(sl->c[SC_BROWSE], L"Choose the source image for this output channel. You can also drop files on the card, or click the thumbnail.");
        tip(sl->c[SC_CLEAR], L"Remove the source. The channel is then filled with the 'Fill if empty' value.");
        for (int c = 0; c < 3; c++)
            tip(sl->c[SC_CH_R + c], L"Source channels feeding this output channel.\n\nOne ticked: that channel is copied exactly.\nSeveral ticked: merged with Greyscale or Combine.\nNone ticked: the fill value is used.");
        tip(sl->c[SC_CH_A], L"Source alpha as data.\n\nWith Greyscale on, a ticked A multiplies the greyscale result (luma \x00D7 alpha). This is the only place alpha ever multiplies anything.\n\nWith Greyscale off, A takes part in Combine like any other channel.");
        tip(sl->c[SC_GREY], L"Greyscale filter: weighted luminance of the ticked R/G/B (weights renormalised, so a grey source gives exactly its value). If A is also ticked, the result is multiplied by alpha.");
        tip(sl->c[SC_WEIGHTS], L"Luminance weights for the greyscale filter.\nRec. 709: 0.2126 / 0.7152 / 0.0722 (sRGB)\nRec. 601: 0.299 / 0.587 / 0.114\nEqual: plain average");
        tip(sl->c[SC_COMBINE], L"How several ticked channels are merged when Greyscale is off. Alpha never multiplies here.");
        tip(sl->c[SC_INVERT], L"Output 1 \x2212 value (e.g. roughness \x2194 smoothness/gloss).");
        tip(sl->c[SC_FILL], L"0\x2013" L"255 value written when the slot has no image or no channel ticked.");
    }

    static const wchar_t *views[] = { L"RGB", L"RGBA on checker", L"Red only", L"Green only", L"Blue only", L"Alpha only" };
    static const wchar_t *sizes[] = { L"Largest source", L"Smallest source", L"Match Red", L"Match Green", L"Match Blue", L"Match Alpha", L"Custom" };
    static const wchar_t *filters[] = { L"Auto (area / Mitchell)", L"Nearest", L"Bilinear", L"Box (area)", L"Catmull-Rom", L"Mitchell", L"Lanczos 3" };
    static const wchar_t *fmts[] = { L"PNG 8-bit", L"PNG 16-bit", L"TGA 8-bit" };
    static const wchar_t *alphas[] = { L"Auto", L"Always", L"Never (RGB only)" };

    g_c[GC_VIEW] = mk(L"COMBOBOX", NULL, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, GLOBAL_ID(GC_VIEW), 0);
    combo_fill(g_c[GC_VIEW], views, 6, g_cfg.view);
    g_c[GC_SIZE_LBL] = mk(L"STATIC", L"Size", SS_LEFT, GLOBAL_ID(GC_SIZE_LBL), 0);
    g_c[GC_SIZE] = mk(L"COMBOBOX", NULL, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, GLOBAL_ID(GC_SIZE), 0);
    combo_fill(g_c[GC_SIZE], sizes, 7, g_cfg.size_mode);
    g_c[GC_CUSTOM_LBL] = mk(L"STATIC", L"Custom", SS_LEFT, GLOBAL_ID(GC_CUSTOM_LBL), 0);
    wchar_t num[16];
    _snwprintf(num, 15, L"%d", g_cfg.cw); num[15] = 0;
    g_c[GC_CW] = mk(L"EDIT", num, ES_NUMBER | ES_CENTER | WS_TABSTOP, GLOBAL_ID(GC_CW), WS_EX_CLIENTEDGE);
    g_c[GC_X_LBL] = mk(L"STATIC", L"\x00D7", SS_CENTER, GLOBAL_ID(GC_X_LBL), 0);
    _snwprintf(num, 15, L"%d", g_cfg.ch); num[15] = 0;
    g_c[GC_CH] = mk(L"EDIT", num, ES_NUMBER | ES_CENTER | WS_TABSTOP, GLOBAL_ID(GC_CH), WS_EX_CLIENTEDGE);
    SendMessageW(g_c[GC_CW], EM_SETLIMITTEXT, 5, 0);
    SendMessageW(g_c[GC_CH], EM_SETLIMITTEXT, 5, 0);
    g_c[GC_FILTER_LBL] = mk(L"STATIC", L"Resample", SS_LEFT, GLOBAL_ID(GC_FILTER_LBL), 0);
    g_c[GC_FILTER] = mk(L"COMBOBOX", NULL, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, GLOBAL_ID(GC_FILTER), 0);
    combo_fill(g_c[GC_FILTER], filters, 7, g_cfg.filter);
    g_c[GC_FORMAT_LBL] = mk(L"STATIC", L"Format", SS_LEFT, GLOBAL_ID(GC_FORMAT_LBL), 0);
    g_c[GC_FORMAT] = mk(L"COMBOBOX", NULL, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, GLOBAL_ID(GC_FORMAT), 0);
    combo_fill(g_c[GC_FORMAT], fmts, 3, g_cfg.fmt);
    g_c[GC_ALPHA_LBL] = mk(L"STATIC", L"Alpha", SS_LEFT, GLOBAL_ID(GC_ALPHA_LBL), 0);
    g_c[GC_ALPHA] = mk(L"COMBOBOX", NULL, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, GLOBAL_ID(GC_ALPHA), 0);
    combo_fill(g_c[GC_ALPHA], alphas, 3, g_cfg.alpha);
    g_c[GC_SAVEAS] = mk(L"BUTTON", L"Save As\x2026", BS_DEFPUSHBUTTON | WS_TABSTOP, GLOBAL_ID(GC_SAVEAS), 0);
    g_c[GC_SAVE] = mk(L"BUTTON", L"Save", BS_PUSHBUTTON | WS_TABSTOP, GLOBAL_ID(GC_SAVE), 0);
    g_c[GC_COPYCMD] = mk(L"BUTTON", L"Copy command", BS_PUSHBUTTON | WS_TABSTOP, GLOBAL_ID(GC_COPYCMD), 0);
    g_c[GC_CLEARALL] = mk(L"BUTTON", L"Clear all", BS_PUSHBUTTON | WS_TABSTOP, GLOBAL_ID(GC_CLEARALL), 0);
    g_c[GC_SHELL] = mk(L"BUTTON", L"", BS_PUSHBUTTON | WS_TABSTOP, GLOBAL_ID(GC_SHELL), 0);
    SetWindowTextW(g_c[GC_SHELL], shell_is_registered() ? L"Remove from Explorer menu" : L"Add to Explorer right-click menu");

    tip(g_c[GC_VIEW], L"What the preview shows. The saved file is never affected by this.");
    tip(g_c[GC_SIZE], L"Output resolution. Sources of other sizes are resampled channel by channel (alpha never affects colour while resampling).");
    tip(g_c[GC_FILTER], L"Resampling filter used when a source size differs from the output.\nAuto: area average when shrinking, Mitchell when enlarging.\nNearest keeps hard edges for ID / mask maps.");
    tip(g_c[GC_FORMAT], L"PNG 16-bit keeps full precision from 16-bit sources (height maps etc).");
    tip(g_c[GC_ALPHA], L"Auto writes an alpha channel when the Alpha slot has an image or a fill other than 255.\nPixels are never premultiplied: fully transparent pixels keep their RGB data.");
    tip(g_c[GC_SAVE], L"Save again to the last file (Ctrl+S).");
    tip(g_c[GC_SAVEAS], L"Save to a new file (Ctrl+Shift+S).");
    tip(g_c[GC_COPYCMD], L"Copy an equivalent chpack command line, for batch scripts.");
    tip(g_c[GC_SHELL], L"Adds Channel Packer to the 'JAB GameDev Tools' submenu in the right-click menu of image files (current user only, no admin rights needed). On Windows 11 it is under 'Show more options'.");
}

static void sync_slot_controls(int s)
{
    Slot *sl = &g_s[s];
    g_syncing++;
    for (int c = 0; c < 4; c++) Button_SetCheck(sl->c[SC_CH_R + c], sl->o.use[c] ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(sl->c[SC_GREY], sl->o.grey ? BST_CHECKED : BST_UNCHECKED);
    ComboBox_SetCurSel(sl->c[SC_WEIGHTS], sl->o.weights);
    ComboBox_SetCurSel(sl->c[SC_COMBINE], sl->o.combine);
    Button_SetCheck(sl->c[SC_INVERT], sl->o.invert ? BST_CHECKED : BST_UNCHECKED);
    wchar_t num[8];
    _snwprintf(num, 7, L"%d", sl->o.fill); num[7] = 0;
    wchar_t cur[8];
    GetWindowTextW(sl->c[SC_FILL], cur, 8);
    if (wcscmp(cur, num) != 0) SetWindowTextW(sl->c[SC_FILL], num);
    EnableWindow(sl->c[SC_WEIGHTS], sl->o.grey);
    EnableWindow(sl->c[SC_COMBINE], !sl->o.grey);
    EnableWindow(sl->c[SC_COMBINE_LBL], !sl->o.grey);
    EnableWindow(sl->c[SC_CLEAR], sl->e != NULL);
    g_syncing--;
}

static void sync_global_controls(void)
{
    int custom = g_cfg.size_mode == CP_SIZE_CUSTOM;
    EnableWindow(g_c[GC_CW], custom);
    EnableWindow(g_c[GC_CH], custom);
    EnableWindow(g_c[GC_CUSTOM_LBL], custom);
    EnableWindow(g_c[GC_X_LBL], custom);
}

/* ------------------------------------------------------------------ layout */

static void place(HWND h, int x, int y, int w, int hgt) { SetWindowPos(h, NULL, x, y, w, hgt, SWP_NOZORDER | SWP_NOACTIVATE); }

static void layout(void)
{
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    const int W = rc.right, H = rc.bottom;
    const int m = S(12), gap = S(10), pad = S(10), row = S(24), rg = S(6);
    const int hdrH = S(30), bottomMin = S(370);
    const int cardW = (W - 2 * m - 3 * gap) / 4;
    const int fixed = hdrH + pad + S(6) + S(18) + S(16) + S(8) + (row + 2 + rg + S(2)) + (row + rg) + 3 * (row + rg + S(2)) + pad - rg - S(2);
    int thumbH = (cardW - 2 * pad) * 58 / 100;
    int maxThumb = H - 2 * m - gap - bottomMin - fixed;
    if (thumbH > maxThumb) thumbH = maxThumb;
    if (thumbH > S(230)) thumbH = S(230);
    if (thumbH < S(64)) thumbH = S(64);
    const int iw = cardW - 2 * pad;
    const int lblW = S(84);

    HDWP dwp = BeginDeferWindowPos(80);
#define DPLACE(h, x, y, w, hh) (dwp = DeferWindowPos(dwp, (h), NULL, (x), (y), (w), (hh), SWP_NOZORDER | SWP_NOACTIVATE))
    int cardBottom = 0;
    for (int s = 0; s < 4; s++) {
        Slot *sl = &g_s[s];
        const int x = m + s * (cardW + gap), ix = x + pad;
        int y = m;
        SetRect(&sl->hdr, x, y, x + cardW, y + hdrH);
        y += hdrH + pad;
        SetRect(&sl->thumb, ix, y, ix + iw, y + thumbH);
        y += thumbH + S(6);
        SetRect(&sl->name, ix, y, ix + iw, y + S(18)); y += S(18);
        SetRect(&sl->info, ix, y, ix + iw, y + S(16)); y += S(16) + S(8);
        const int bw = (iw - S(6)) / 2;
        DPLACE(sl->c[SC_BROWSE], ix, y, bw, row + 2);
        DPLACE(sl->c[SC_CLEAR], ix + bw + S(6), y, iw - bw - S(6), row + 2);
        y += row + 2 + rg + S(2);
        const int uw = S(34), cw4 = (iw - uw) / 4;
        DPLACE(sl->c[SC_USE_LBL], ix, y + S(4), uw, S(18));
        for (int c = 0; c < 4; c++) DPLACE(sl->c[SC_CH_R + c], ix + uw + c * cw4, y, cw4, row);
        y += row + rg;
        DPLACE(sl->c[SC_GREY], ix, y, lblW, row);
        DPLACE(sl->c[SC_WEIGHTS], ix + lblW, y, iw - lblW, S(200));
        y += row + rg + S(2);
        DPLACE(sl->c[SC_COMBINE_LBL], ix + S(17), y + S(4), lblW - S(17), S(18));
        DPLACE(sl->c[SC_COMBINE], ix + lblW, y, iw - lblW, S(200));
        y += row + rg + S(2);
        DPLACE(sl->c[SC_INVERT], ix, y, lblW - S(4), row);
        const int ew = S(42), udw = S(18);
        const int fx = ix + iw - ew - udw;
        DPLACE(sl->c[SC_FILL_LBL], ix + lblW, y + S(4), fx - (ix + lblW) - S(4), S(18));
        DPLACE(sl->c[SC_FILL], fx, y, ew, row);
        DPLACE(sl->c[SC_FILL_UD], fx + ew, y, udw, row);
        y += row + pad;
        SetRect(&sl->card, x, m, x + cardW, y);
        cardBottom = y;
    }

    const int setW = S(300);
    const int by = cardBottom + gap;
    int bh = H - m - by;
    if (bh < S(200)) bh = S(200);
    SetRect(&g_pvCard, m, by, W - m - setW - gap, by + bh);
    SetRect(&g_setCard, W - m - setW, by, W - m, by + bh);
    SetRect(&g_outTitle, g_pvCard.left + pad, by + pad, g_pvCard.right - pad - S(170), by + pad + S(24));
    DPLACE(g_c[GC_VIEW], g_pvCard.right - pad - S(160), by + pad, S(160), S(220));
    SetRect(&g_pvRect, g_pvCard.left + pad, by + pad + S(32), g_pvCard.right - pad, g_pvCard.bottom - pad);

    const int sx = g_setCard.left + pad, sw = setW - 2 * pad, lw = S(72), fx = sx + lw, fw = sw - lw;
    int y = by + pad;
    SetRect(&g_setTitle, sx, y, sx + sw, y + S(24));
    y += S(32);
    DPLACE(g_c[GC_SIZE_LBL], sx, y + S(4), lw, S(18));
    DPLACE(g_c[GC_SIZE], fx, y, fw, S(240));
    y += row + S(8);
    DPLACE(g_c[GC_CUSTOM_LBL], sx, y + S(4), lw, S(18));
    const int ew = (fw - S(20)) / 2;
    DPLACE(g_c[GC_CW], fx, y, ew, row);
    DPLACE(g_c[GC_X_LBL], fx + ew, y + S(4), S(20), S(18));
    DPLACE(g_c[GC_CH], fx + ew + S(20), y, fw - ew - S(20), row);
    y += row + S(8);
    DPLACE(g_c[GC_FILTER_LBL], sx, y + S(4), lw, S(18));
    DPLACE(g_c[GC_FILTER], fx, y, fw, S(240));
    y += row + S(8);
    DPLACE(g_c[GC_FORMAT_LBL], sx, y + S(4), lw, S(18));
    DPLACE(g_c[GC_FORMAT], fx, y, fw, S(200));
    y += row + S(8);
    DPLACE(g_c[GC_ALPHA_LBL], sx, y + S(4), lw, S(18));
    DPLACE(g_c[GC_ALPHA], fx, y, fw, S(200));
    y += row + S(14);
    const int hb = (sw - S(8)) / 2;
    DPLACE(g_c[GC_SAVEAS], sx, y, hb, S(30));
    DPLACE(g_c[GC_SAVE], sx + hb + S(8), y, sw - hb - S(8), S(30));
    y += S(30) + S(8);
    DPLACE(g_c[GC_COPYCMD], sx, y, hb, S(26));
    DPLACE(g_c[GC_CLEARALL], sx + hb + S(8), y, sw - hb - S(8), S(26));
    y += S(26) + S(8);
    DPLACE(g_c[GC_SHELL], sx, y, sw, S(26));
    y += S(26) + S(10);
    SetRect(&g_statusRect, sx, y, sx + sw, g_setCard.bottom - pad);
#undef DPLACE
    if (dwp) EndDeferWindowPos(dwp);
    InvalidateRect(g_hwnd, NULL, FALSE);
}

static void min_client(int *w, int *h) { *w = S(940); *h = S(720); }

/* ----------------------------------------------------------------- painting */

static void fit_rect(const RECT *box, int w, int h, RECT *out)
{
    int bw = box->right - box->left, bh = box->bottom - box->top;
    if (w <= 0 || h <= 0 || bw <= 0 || bh <= 0) { *out = *box; return; }
    int dw = bw, dh = (int)((double)h * bw / w);
    if (dh > bh) { dh = bh; dw = (int)((double)w * bh / h); }
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    out->left = box->left + (bw - dw) / 2;
    out->top = box->top + (bh - dh) / 2;
    out->right = out->left + dw;
    out->bottom = out->top + dh;
}

static void draw_dib(HDC dc, const RECT *r, const BYTE *bits, int w, int h)
{
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;
    int dw = r->right - r->left, dh = r->bottom - r->top;
    /* HALFTONE when shrinking, nearest when enlarging (keeps pixels crisp for small textures) */
    SetStretchBltMode(dc, (dw < w || dh < h) ? HALFTONE : COLORONCOLOR);
    SetBrushOrgEx(dc, 0, 0, NULL);
    StretchDIBits(dc, r->left, r->top, dw, dh, 0, 0, w, h, bits, &bi, DIB_RGB_COLORS, SRCCOPY);
}

static void fill(HDC dc, const RECT *r, COLORREF c)
{
    SetDCBrushColor(dc, c);
    FillRect(dc, r, (HBRUSH)GetStockObject(DC_BRUSH));
}

static void frame(HDC dc, const RECT *r, COLORREF c, int width)
{
    for (int i = 0; i < width; i++) {
        RECT f = { r->left + i, r->top + i, r->right - i, r->bottom - i };
        SetDCBrushColor(dc, c);
        FrameRect(dc, &f, (HBRUSH)GetStockObject(DC_BRUSH));
    }
}

static void text(HDC dc, const wchar_t *t, const RECT *r, HFONT f, COLORREF c, UINT flags)
{
    SelectObject(dc, f);
    SetTextColor(dc, c);
    RECT rr = *r;
    DrawTextW(dc, t, -1, &rr, flags | DT_NOPREFIX);
}

/* Multi-line text centred both ways (DT_VCENTER only works for single lines). */
static void text_vcenter(HDC dc, const wchar_t *t, const RECT *r, HFONT f, COLORREF c)
{
    SelectObject(dc, f);
    RECT m = *r;
    DrawTextW(dc, t, -1, &m, DT_CENTER | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
    int th = m.bottom - m.top;
    RECT o = *r;
    o.top = r->top + ((r->bottom - r->top) - th) / 2;
    o.bottom = o.top + th;
    text(dc, t, &o, f, c, DT_CENTER | DT_WORDBREAK);
}

static void slot_summary(int s, wchar_t *buf, size_t n)
{
    const Slot *sl = &g_s[s];
    const cp_slot_opts *o = &sl->o;
    if (!sl->e) { _snwprintf(buf, n - 1, L"empty \x00B7 fill %d", o->fill); buf[n - 1] = 0; return; }
    wchar_t ch[8] = L"";
    int nrgb = 0, cnt = 0;
    for (int c = 0; c < 4; c++) if (o->use[c]) { wcscat(ch, k_chLetter[c]); cnt++; if (c < 3) nrgb++; }
    static const wchar_t *cn[4] = { L"avg", L"min", L"max", L"add" };
    if (!cnt) _snwprintf(buf, n - 1, L"fill %d", o->fill);
    else if (o->grey && nrgb) _snwprintf(buf, n - 1, L"%lsgrey(%.*ls)%ls", o->invert ? L"1\x2212" : L"", nrgb, ch, o->use[3] ? L"\x00D7" L"A" : L"");
    else if (cnt == 1) _snwprintf(buf, n - 1, L"\x2190 %ls%ls", o->invert ? L"1\x2212" : L"", ch);
    else _snwprintf(buf, n - 1, L"%ls%ls(%ls)", o->invert ? L"1\x2212" : L"", cn[o->combine], ch);
    buf[n - 1] = 0;
}

static void paint_slot(HDC dc, int s)
{
    Slot *sl = &g_s[s];
    fill(dc, &sl->card, RGB(255, 255, 255));
    frame(dc, &sl->card, RGB(222, 222, 226), 1);
    fill(dc, &sl->hdr, k_chColor[s]);

    RECT t = sl->hdr;
    t.left += S(10); t.right -= S(10);
    wchar_t title[32];
    _snwprintf(title, 31, L"%ls  %ls", k_chLetter[s], k_chName[s]); title[31] = 0;
    SetBkMode(dc, TRANSPARENT);
    text(dc, title, &t, g_fontHdr, RGB(255, 255, 255), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    wchar_t sum[64];
    slot_summary(s, sum, 64);
    text(dc, sum, &t, g_fontSmall, RGB(255, 255, 255), DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    /* thumbnail = what this slot contributes (at output aspect) */
    fill(dc, &sl->thumb, RGB(236, 236, 239));
    if (g_pvW > 0 && g_slotDib[s]) {
        RECT d;
        fit_rect(&sl->thumb, g_pvW, g_pvH, &d);
        draw_dib(dc, &d, g_slotDib[s], g_pvW, g_pvH);
    } else {
        int v = sl->o.fill;
        fill(dc, &sl->thumb, RGB(v, v, v));
    }
    if (!sl->e) {
        int v = sl->o.fill;
        COLORREF tc = v > 140 ? RGB(40, 40, 40) : RGB(235, 235, 235);
        text_vcenter(dc, L"Drop an image here\nor click to browse", &sl->thumb, g_font, tc);
    } else if (sl->e->dib) {
        /* source inset (RGB, alpha ignored) bottom-right */
        const cp_image *p = sl->e->proxy;
        int tw = sl->thumb.right - sl->thumb.left, th = sl->thumb.bottom - sl->thumb.top;
        RECT box = { sl->thumb.right - tw * 30 / 100 - S(6), sl->thumb.bottom - th * 36 / 100 - S(6), sl->thumb.right - S(6), sl->thumb.bottom - S(6) };
        RECT d;
        fit_rect(&box, p->w, p->h, &d);
        RECT bd = { d.left - S(2), d.top - S(2), d.right + S(2), d.bottom + S(2) };
        fill(dc, &bd, RGB(255, 255, 255));
        draw_dib(dc, &d, sl->e->dib, p->w, p->h);
    }
    frame(dc, &sl->thumb, RGB(210, 210, 216), 1);
    if (g_dragging && g_dropTarget == s && g_press != s) frame(dc, &sl->card, RGB(255, 170, 0), S(3));
    if (g_dragging && g_press == s) frame(dc, &sl->thumb, RGB(255, 170, 0), S(2));

    if (sl->e) {
        text(dc, PathFindFileNameW(sl->e->path), &sl->name, g_fontBold, RGB(30, 30, 34), DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        text(dc, sl->e->info, &sl->info, g_fontSmall, RGB(110, 110, 118), DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else {
        text(dc, L"No image", &sl->name, g_fontBold, RGB(150, 150, 156), DT_LEFT | DT_SINGLELINE);
        text(dc, s == 3 ? L"Alpha defaults to 255 (opaque)" : L"Filled with the value below", &sl->info, g_fontSmall, RGB(140, 140, 146), DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
}

static void paint(HDC dc)
{
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    fill(dc, &rc, RGB(243, 243, 246));
    SetBkMode(dc, TRANSPARENT);
    for (int s = 0; s < 4; s++) paint_slot(dc, s);

    /* preview card */
    fill(dc, &g_pvCard, RGB(255, 255, 255));
    frame(dc, &g_pvCard, RGB(222, 222, 226), 1);
    wchar_t t[96];
    if (g_outW) _snwprintf(t, 95, L"Output preview   %d \x00D7 %d", g_outW, g_outH);
    else _snwprintf(t, 95, L"Output preview");
    t[95] = 0;
    text(dc, t, &g_outTitle, g_fontHdr, RGB(30, 30, 34), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    fill(dc, &g_pvRect, RGB(236, 236, 239));
    if (g_pvW > 0 && g_outDib) {
        RECT d;
        fit_rect(&g_pvRect, g_pvW, g_pvH, &d);
        draw_dib(dc, &d, g_outDib, g_pvW, g_pvH);
        frame(dc, &d, RGB(200, 200, 206), 1);
    } else {
        text_vcenter(dc, L"Drop up to four images anywhere in this window\n\nor right-click images in Explorer \x2192 JAB GameDev Tools \x2192 Channel Packer",
                     &g_pvRect, g_font, RGB(130, 130, 138));
    }

    /* settings card */
    fill(dc, &g_setCard, RGB(255, 255, 255));
    frame(dc, &g_setCard, RGB(222, 222, 226), 1);
    text(dc, L"Output", &g_setTitle, g_fontHdr, RGB(30, 30, 34), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT st = g_statusRect;
    text(dc, g_status, &st, g_fontSmall, RGB(70, 70, 78), DT_LEFT | DT_WORDBREAK);
    RECT st2 = st;
    DrawTextW(dc, g_status, -1, &st2, DT_LEFT | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
    st.top = st2.bottom + S(6);
    if (g_status2[0]) text(dc, g_status2, &st, g_fontSmall, RGB(30, 120, 60), DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);
}

/* --------------------------------------------------------------- settings */

static DWORD reg_get(HKEY k, const wchar_t *name, DWORD def)
{
    DWORD v, sz = sizeof v, type;
    if (RegQueryValueExW(k, name, NULL, &type, (BYTE *)&v, &sz) == ERROR_SUCCESS && type == REG_DWORD) return v;
    return def;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void settings_load(WINDOWPLACEMENT *wp, int *have_wp)
{
    HKEY k;
    *have_wp = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    g_cfg.size_mode = clampi((int)reg_get(k, L"SizeMode", (DWORD)g_cfg.size_mode), 0, CP_SIZE_CUSTOM);
    g_cfg.cw = clampi((int)reg_get(k, L"CustomW", (DWORD)g_cfg.cw), 1, 65536);
    g_cfg.ch = clampi((int)reg_get(k, L"CustomH", (DWORD)g_cfg.ch), 1, 65536);
    g_cfg.filter = clampi((int)reg_get(k, L"Filter", (DWORD)g_cfg.filter), 0, CP_FILTER_COUNT - 1);
    g_cfg.fmt = clampi((int)reg_get(k, L"Format", (DWORD)g_cfg.fmt), 0, CP_FMT_COUNT - 1);
    g_cfg.alpha = clampi((int)reg_get(k, L"AlphaMode", (DWORD)g_cfg.alpha), 0, 2);
    g_cfg.view = clampi((int)reg_get(k, L"View", (DWORD)g_cfg.view), 0, 5);
    DWORD sz = sizeof *wp, type;
    if (RegQueryValueExW(k, L"Placement", NULL, &type, (BYTE *)wp, &sz) == ERROR_SUCCESS && type == REG_BINARY &&
        sz == sizeof *wp && wp->length == sizeof *wp)
        *have_wp = 1;
    RegCloseKey(k);
}

static void settings_save(void)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    DWORD v;
#define PUT(name, val) (v = (DWORD)(val), RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof v))
    PUT(L"SizeMode", g_cfg.size_mode); PUT(L"CustomW", g_cfg.cw); PUT(L"CustomH", g_cfg.ch);
    PUT(L"Filter", g_cfg.filter); PUT(L"Format", g_cfg.fmt); PUT(L"AlphaMode", g_cfg.alpha); PUT(L"View", g_cfg.view);
#undef PUT
    WINDOWPLACEMENT wp = { sizeof wp };
    if (GetWindowPlacement(g_hwnd, &wp)) RegSetValueExW(k, L"Placement", 0, REG_BINARY, (const BYTE *)&wp, sizeof wp);
    RegCloseKey(k);
}

/* ------------------------------------------------------------------ fonts */

static void make_fonts(void)
{
    if (g_font) DeleteObject(g_font);
    if (g_fontBold) DeleteObject(g_fontBold);
    if (g_fontHdr) DeleteObject(g_fontHdr);
    if (g_fontSmall) DeleteObject(g_fontSmall);
    NONCLIENTMETRICSW ncm = { sizeof ncm };
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    LOGFONTW lf = ncm.lfMessageFont;
    lf.lfHeight = -MulDiv(9, (int)g_dpi, 72);
    lf.lfQuality = CLEARTYPE_QUALITY;
    g_font = CreateFontIndirectW(&lf);
    lf.lfWeight = FW_SEMIBOLD;
    g_fontBold = CreateFontIndirectW(&lf);
    lf.lfHeight = -MulDiv(10, (int)g_dpi, 72);
    lf.lfWeight = FW_BOLD;
    g_fontHdr = CreateFontIndirectW(&lf);
    lf.lfHeight = -MulDiv(8, (int)g_dpi, 72);
    lf.lfWeight = FW_NORMAL;
    g_fontSmall = CreateFontIndirectW(&lf);
}

static BOOL CALLBACK set_font_cb(HWND h, LPARAM lp) { SendMessageW(h, WM_SETFONT, (WPARAM)lp, TRUE); return TRUE; }

/* ---------------------------------------------------------------- hit test */

static int slot_at(POINT pt)
{
    for (int s = 0; s < 4; s++) if (PtInRect(&g_s[s].card, pt)) return s;
    return -1;
}

static int thumb_at(POINT pt)
{
    for (int s = 0; s < 4; s++) if (PtInRect(&g_s[s].thumb, pt)) return s;
    return -1;
}

/* ---------------------------------------------------------------- commands */

static int read_int(HWND edit, int lo, int hi, int def)
{
    wchar_t b[16];
    GetWindowTextW(edit, b, 16);
    if (!b[0]) return def;
    return clampi(_wtoi(b), lo, hi);
}

static void on_command(int id, int code)
{
    if (id >= SLOT_ID(0) && id < SLOT_ID(4)) {
        const int s = (id - SLOT_ID(0)) / 32, c = (id - SLOT_ID(0)) % 32;
        Slot *sl = &g_s[s];
        if (g_syncing) return;
        int changed = 0;
        switch (c) {
        case SC_BROWSE: if (code == BN_CLICKED) browse(s); return;
        case SC_CLEAR: if (code == BN_CLICKED) { slot_clear(s); update_preview(); } return;
        case SC_CH_R: case SC_CH_G: case SC_CH_B: case SC_CH_A:
            if (code == BN_CLICKED) { sl->o.use[c - SC_CH_R] = Button_GetCheck(sl->c[c]) == BST_CHECKED; changed = 1; }
            break;
        case SC_GREY:
            if (code == BN_CLICKED) { sl->o.grey = Button_GetCheck(sl->c[c]) == BST_CHECKED; changed = 1; }
            break;
        case SC_INVERT:
            if (code == BN_CLICKED) { sl->o.invert = Button_GetCheck(sl->c[c]) == BST_CHECKED; changed = 1; }
            break;
        case SC_WEIGHTS:
            if (code == CBN_SELCHANGE) { sl->o.weights = ComboBox_GetCurSel(sl->c[c]); changed = 1; }
            break;
        case SC_COMBINE:
            if (code == CBN_SELCHANGE) { sl->o.combine = ComboBox_GetCurSel(sl->c[c]); changed = 1; }
            break;
        case SC_FILL:
            if (code == EN_CHANGE) { int v = read_int(sl->c[c], 0, 255, sl->o.fill); if (v != sl->o.fill) { sl->o.fill = v; changed = 1; } }
            break;
        }
        if (changed) {
            if (!sl->e) sl->touched = 1;
            sync_slot_controls(s);
            update_preview();
        }
        return;
    }
    switch (id) {
    case GLOBAL_ID(GC_VIEW):
        if (code == CBN_SELCHANGE) { g_cfg.view = ComboBox_GetCurSel(g_c[GC_VIEW]); update_preview(); }
        break;
    case GLOBAL_ID(GC_SIZE):
        if (code == CBN_SELCHANGE) { g_cfg.size_mode = ComboBox_GetCurSel(g_c[GC_SIZE]); sync_global_controls(); update_preview(); }
        break;
    case GLOBAL_ID(GC_CW): case GLOBAL_ID(GC_CH):
        if (code == EN_CHANGE && !g_syncing) {
            g_cfg.cw = read_int(g_c[GC_CW], 1, 65536, g_cfg.cw);
            g_cfg.ch = read_int(g_c[GC_CH], 1, 65536, g_cfg.ch);
            if (g_cfg.size_mode == CP_SIZE_CUSTOM) update_preview();
        }
        break;
    case GLOBAL_ID(GC_FILTER):
        if (code == CBN_SELCHANGE) { g_cfg.filter = ComboBox_GetCurSel(g_c[GC_FILTER]); update_preview(); }
        break;
    case GLOBAL_ID(GC_FORMAT):
        if (code == CBN_SELCHANGE) {
            g_cfg.fmt = ComboBox_GetCurSel(g_c[GC_FORMAT]);
            /* keep the remembered file's extension in step with the format */
            if (g_lastSave[0]) {
                const wchar_t *ext = PathFindExtensionW(g_lastSave);
                int is_tga = _wcsicmp(ext, L".tga") == 0;
                if (is_tga != (g_cfg.fmt == CP_FMT_TGA)) {
                    PathRenameExtensionW(g_lastSave, g_cfg.fmt == CP_FMT_TGA ? L".tga" : L".png");
                }
            }
            update_preview();
        }
        break;
    case GLOBAL_ID(GC_ALPHA):
        if (code == CBN_SELCHANGE) { g_cfg.alpha = ComboBox_GetCurSel(g_c[GC_ALPHA]); update_preview(); }
        break;
    case GLOBAL_ID(GC_SAVEAS): case ACC_SAVEAS: do_save(1); break;
    case GLOBAL_ID(GC_SAVE): case ACC_SAVE: do_save(0); break;
    case GLOBAL_ID(GC_COPYCMD): copy_command_line(); break;
    case GLOBAL_ID(GC_CLEARALL):
        for (int s = 0; s < 4; s++) {
            slot_clear(s);
            g_s[s].o.fill = s == 3 ? 255 : 0;
            sync_slot_controls(s);
        }
        g_lastSave[0] = 0;
        g_status2[0] = 0;
        update_preview();
        break;
    case GLOBAL_ID(GC_SHELL): {
        wchar_t exe[MAX_PATHW];
        GetModuleFileNameW(NULL, exe, MAX_PATHW);
        if (shell_is_registered()) {
            shell_unregister();
            _snwprintf(g_status2, 511, L"Removed from the Explorer right-click menu.");
        } else if (shell_register(exe)) {
            _snwprintf(g_status2, 511, L"Added to JAB GameDev Tools in the right-click menu of image files.");
        } else {
            MessageBoxW(g_hwnd, L"Could not write the registry keys.", APP_TITLE, MB_OK | MB_ICONWARNING);
        }
        SetWindowTextW(g_c[GC_SHELL], shell_is_registered() ? L"Remove from Explorer menu" : L"Add to Explorer right-click menu");
        InvalidateRect(g_hwnd, &g_statusRect, FALSE);
    } break;
    case ACC_RELOAD: reload_changed(1); break;
    case ACC_OPEN: {
        int s = 0;
        for (int k = 0; k < 4; k++) if (!g_s[k].e) { s = k; break; }
        browse(s);
    } break;
    }
}

/* --------------------------------------------------------------- window proc */

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = h;
        g_dpi = GetDpiForWindow(h);
        if (!g_dpi) g_dpi = 96;
        make_fonts();
        g_brCard = CreateSolidBrush(RGB(255, 255, 255));
        g_brBg = CreateSolidBrush(RGB(243, 243, 246));
        for (int s = 0; s < 4; s++) cp_slot_empty_defaults(&g_s[s].o, s);
        create_controls();
        for (int s = 0; s < 4; s++) sync_slot_controls(s);
        sync_global_controls();
        DragAcceptFiles(h, TRUE);
        /* allow drag & drop from a non-elevated Explorer even if we run elevated */
        ChangeWindowMessageFilterEx(h, WM_DROPFILES, MSGFLT_ALLOW, NULL);
        ChangeWindowMessageFilterEx(h, WM_COPYDATA, MSGFLT_ALLOW, NULL);
        ChangeWindowMessageFilterEx(h, 0x0049 /* WM_COPYGLOBALDATA */, MSGFLT_ALLOW, NULL);
        return 0;
    }
    case WM_SIZE:
        layout();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        int cw, ch;
        min_client(&cw, &ch);
        RECT r = { 0, 0, cw, ch };
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, g_dpi);
        mm->ptMinTrackSize.x = r.right - r.left;
        mm->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        make_fonts();
        EnumChildWindows(h, set_font_cb, (LPARAM)g_font);
        SendMessageW(g_tip, TTM_SETMAXTIPWIDTH, 0, S(340));
        const RECT *r = (const RECT *)lp;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right > 0 ? rc.right : 1, rc.bottom > 0 ? rc.bottom : 1);
        HGDIOBJ oldbmp = SelectObject(mem, bmp);
        HGDIOBJ oldfont = SelectObject(mem, g_font);
        paint(mem);
        BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top,
               mem, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        SelectObject(mem, oldfont);
        SelectObject(mem, oldbmp);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC dc = (HDC)wp;
        SetBkColor(dc, RGB(255, 255, 255));
        SetTextColor(dc, IsWindowEnabled((HWND)lp) ? RGB(30, 30, 34) : RGB(150, 150, 156));
        return (LRESULT)g_brCard;
    }
    case WM_COMMAND:
        on_command(LOWORD(wp), HIWORD(wp));
        return 0;
    case WM_TIMER:
        if (wp == TIMER_BURST) flush_pending();
        return 0;
    case WM_COPYDATA: {
        const COPYDATASTRUCT *cd = (const COPYDATASTRUCT *)lp;
        if (cd->dwData != COPYDATA_ID || !cd->lpData || cd->cbData < sizeof(wchar_t) * 2) return FALSE;
        size_t n = cd->cbData / sizeof(wchar_t);
        wchar_t *buf = (wchar_t *)malloc((n + 1) * sizeof(wchar_t));
        if (!buf) return FALSE;
        memcpy(buf, cd->lpData, n * sizeof(wchar_t));
        buf[n] = 0;
        handle_files(buf);
        free(buf);
        return TRUE;
    }
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        POINT pt;
        DragQueryPoint(drop, &pt);
        UINT n = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
        int s = slot_at(pt);
        wchar_t path[MAX_PATHW];
        if (s >= 0) {
            for (UINT i = 0; i < n && s < 4; i++, s++)
                if (DragQueryFileW(drop, i, path, MAX_PATHW)) load_into(s, path, LOAD_KEEP);
            update_preview();
        } else {
            wchar_t *files[64];
            int k = 0;
            for (UINT i = 0; i < n && k < 64; i++)
                if (DragQueryFileW(drop, i, path, MAX_PATHW)) files[k++] = _wcsdup(path);
            assign_auto(files, k);
            for (int i = 0; i < k; i++) free(files[i]);
            update_preview();
        }
        DragFinish(drop);
        SetForegroundWindow(h);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int s = thumb_at(pt);
        if (s >= 0) { g_press = s; g_pressPt = pt; g_dragging = 0; SetCapture(h); }
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (g_press >= 0) {
            if (!g_dragging && g_s[g_press].e &&
                (abs(pt.x - g_pressPt.x) > GetSystemMetrics(SM_CXDRAG) || abs(pt.y - g_pressPt.y) > GetSystemMetrics(SM_CYDRAG)))
                g_dragging = 1;
            if (g_dragging) {
                int t = slot_at(pt);
                if (t != g_dropTarget) { g_dropTarget = t; InvalidateRect(h, NULL, FALSE); }
                SetCursor(LoadCursor(NULL, t >= 0 && t != g_press ? IDC_SIZEALL : IDC_NO));
            }
        } else {
            SetCursor(LoadCursor(NULL, thumb_at(pt) >= 0 ? IDC_HAND : IDC_ARROW));
        }
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && (HWND)wp == h) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            SetCursor(LoadCursor(NULL, (g_dragging || thumb_at(pt) < 0) ? IDC_ARROW : IDC_HAND));
            return TRUE;
        }
        break;
    case WM_LBUTTONUP: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int pressed = g_press, dragging = g_dragging, target = g_dropTarget;
        g_press = -1; g_dragging = 0; g_dropTarget = -1;
        ReleaseCapture();
        if (pressed >= 0) {
            if (dragging) {
                if (target >= 0 && target != pressed) {
                    slot_swap(pressed, target);
                    _snwprintf(g_status2, 511, L"Swapped %ls and %ls.", k_chName[pressed], k_chName[target]);
                    update_preview();
                } else {
                    InvalidateRect(h, NULL, FALSE);
                }
            } else if (thumb_at(pt) == pressed) {
                browse(pressed);
            }
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g_press >= 0 && (HWND)lp != h) { g_press = -1; g_dragging = 0; g_dropTarget = -1; InvalidateRect(h, NULL, FALSE); }
        return 0;
    case WM_ACTIVATEAPP:
        if (wp) reload_changed(0);   /* pick up edits made in other apps while we were in the background */
        return 0;
    case WM_CLOSE:
        settings_save();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        for (int s = 0; s < 4; s++) { entry_release(g_s[s].e); g_s[s].e = NULL; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* -------------------------------------------------------------------- main */

typedef struct { wchar_t slot; wchar_t *paths[64]; int n; } FileGroup;

static int send_to_existing(FileGroup *groups, int ngroups)
{
    HWND target = NULL;
    for (int i = 0; i < 100 && !target; i++) {   /* the first instance may still be creating its window */
        target = FindWindowW(APP_CLASS, NULL);
        if (!target) Sleep(50);
    }
    if (!target) return 0;
    for (int g = 0; g < ngroups; g++) {
        if (!groups[g].n) continue;
        size_t len = 2;
        for (int i = 0; i < groups[g].n; i++) len += wcslen(groups[g].paths[i]) + 1;
        wchar_t *buf = (wchar_t *)calloc(len + 1, sizeof(wchar_t));
        if (!buf) continue;
        buf[0] = groups[g].slot;
        for (int i = 0; i < groups[g].n; i++) { wcscat(buf, L"\n"); wcscat(buf, groups[g].paths[i]); }
        COPYDATASTRUCT cd = { COPYDATA_ID, (DWORD)((wcslen(buf) + 1) * sizeof(wchar_t)), buf };
        DWORD_PTR res;
        SendMessageTimeoutW(target, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 15000, &res);
        free(buf);
    }
    if (IsIconic(target)) ShowWindow(target, SW_RESTORE);
    SetForegroundWindow(target);
    return 1;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show)
{
    (void)prev; (void)cmdline;
    g_inst = inst;

    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    FileGroup groups[5];
    memset(groups, 0, sizeof groups);
    int ngroups = 1, force_new = 0, quiet = 0;
    groups[0].slot = L'*';
    wchar_t cur = L'*';
    enum { NONE, REG, UNREG } action = NONE;

    for (int i = 1; i < argc; i++) {
        const wchar_t *a = argv[i];
        if (!_wcsicmp(a, L"--register")) action = REG;
        else if (!_wcsicmp(a, L"--unregister")) action = UNREG;
        else if (!_wcsicmp(a, L"--quiet")) quiet = 1;
        else if (!_wcsicmp(a, L"--new")) force_new = 1;
        else if (!_wcsicmp(a, L"--auto")) cur = L'*';
        else if (!_wcsicmp(a, L"--slot") && i + 1 < argc) {
            wchar_t c = (wchar_t)towlower(argv[++i][0]);
            cur = (c == L'r' || c == L'g' || c == L'b' || c == L'a') ? c : L'*';
        } else {
            int g;
            for (g = 0; g < ngroups; g++) if (groups[g].slot == cur) break;
            if (g == ngroups && ngroups < 5) groups[ngroups++].slot = cur;
            if (g < 5 && groups[g].n < 64) groups[g].paths[groups[g].n++] = argv[i];
        }
    }

    if (action != NONE) {
        wchar_t exe[MAX_PATHW];
        GetModuleFileNameW(NULL, exe, MAX_PATHW);
        int ok = action == REG ? shell_register(exe) : shell_unregister();
        if (!quiet)
            MessageBoxW(NULL, action == REG
                ? (ok ? L"Channel Packer was added to the right-click menu of image files, under \"JAB GameDev Tools\".\n\nOn Windows 11 it is under \"Show more options\"." : L"Could not write the registry keys.")
                : L"Channel Packer was removed from the right-click menu.",
                APP_TITLE, MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONWARNING));
        LocalFree(argv);
        return ok ? 0 : 1;
    }

    HANDLE mutex = CreateMutexW(NULL, FALSE, MUTEX_NAME);
    if (!force_new && mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (send_to_existing(groups, ngroups)) { LocalFree(argv); return 0; }
    }

    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_STANDARD_CLASSES | ICC_UPDOWN_CLASS | ICC_TAB_CLASSES };
    InitCommonControlsEx(&icc);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    WINDOWPLACEMENT wpl;
    int have_wp;
    settings_load(&wpl, &have_wp);

    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = APP_CLASS;
    RegisterClassExW(&wc);

    HWND h = CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_ACCEPTFILES, APP_CLASS, APP_TITLE,
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, 1200, 880, NULL, NULL, inst, NULL);
    if (!h) { LocalFree(argv); return 1; }

    if (have_wp) {
        if (wpl.showCmd == SW_SHOWMINIMIZED) wpl.showCmd = SW_SHOWNORMAL;
        SetWindowPlacement(h, &wpl);
    } else {
        /* first run: size for this monitor's DPI, centred, clamped to the work area */
        MONITORINFO mi = { sizeof mi };
        GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi);
        RECT r = { 0, 0, S(1180), S(860) };
        AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_CONTROLPARENT, g_dpi);
        int ww = r.right - r.left, wh = r.bottom - r.top;
        int aw = mi.rcWork.right - mi.rcWork.left, ah = mi.rcWork.bottom - mi.rcWork.top;
        if (ww > aw) ww = aw;
        if (wh > ah) wh = ah;
        SetWindowPos(h, NULL, mi.rcWork.left + (aw - ww) / 2, mi.rcWork.top + (ah - wh) / 2, ww, wh, SWP_NOZORDER);
        ShowWindow(h, show);
    }
    if (have_wp) ShowWindow(h, wpl.showCmd == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOW);
    UpdateWindow(h);

    /* our own command-line files */
    for (int g = 0; g < ngroups; g++) {
        if (!groups[g].n) continue;
        size_t len = 2;
        for (int i = 0; i < groups[g].n; i++) len += wcslen(groups[g].paths[i]) + 1;
        wchar_t *buf = (wchar_t *)calloc(len + 1, sizeof(wchar_t));
        if (!buf) continue;
        buf[0] = groups[g].slot;
        for (int i = 0; i < groups[g].n; i++) { wcscat(buf, L"\n"); wcscat(buf, groups[g].paths[i]); }
        handle_files(buf);
        free(buf);
    }
    LocalFree(argv);
    update_preview();

    ACCEL acc[] = {
        { FCONTROL | FVIRTKEY, 'S', ACC_SAVE },
        { FCONTROL | FSHIFT | FVIRTKEY, 'S', ACC_SAVEAS },
        { FVIRTKEY, VK_F5, ACC_RELOAD },
        { FCONTROL | FVIRTKEY, 'O', ACC_OPEN },
    };
    HACCEL hacc = CreateAcceleratorTableW(acc, (int)(sizeof acc / sizeof acc[0]));

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (TranslateAcceleratorW(h, hacc, &m)) continue;
        if (IsDialogMessageW(h, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    DestroyAcceleratorTable(hacc);
    if (mutex) CloseHandle(mutex);
    return (int)m.wParam;
}
