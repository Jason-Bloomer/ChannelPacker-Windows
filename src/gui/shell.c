/*
 * Channel Packer - Explorer context menu registration (per user, no admin).
 *
 * Channel Packer lives under the shared "JAB GameDev Tools" entry (see src/jabmenu/ and
 * CONVENTION.md), which every JAB tool creates if it is missing and joins if it is there:
 *
 *   Right-click an image
 *     JAB GameDev Tools  >  Channel Packer  >  Open in Channel Packer   "exe" --auto "%1"
 *                                              ----
 *                                              Load into Red            "exe" --slot r "%1"
 *                                              Load into Green          "exe" --slot g "%1"
 *                                              Load into Blue           "exe" --slot b "%1"
 *                                              Load into Alpha          "exe" --slot a "%1"
 *                                              ----
 *                                              Open in new window       "exe" --new --auto "%1"
 *
 * Registering also removes the un-nested "Channel Packer" entry written by version 1.0.
 * When several files are selected, Explorer starts one process per file; the running window
 * collects them (see main.c, single instance).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "shell.h"
#include "../jabmenu/jabmenu.h"

#define IDR_JAB_ICO 101   /* RCDATA in res/app.rc */
#define TOOL_ID L"ChannelPacker"

const wchar_t *const g_image_exts[] = {
    L".png", L".tga", L".jpg", L".jpeg", L".bmp", L".psd", L".gif", L".hdr", L".dds",
    L".tif", L".tiff", L".pgm", L".ppm", L".pnm", L".webp", L".jxr", NULL
};

static const JabMenuItem k_items[] = {
    { L"open",  L"Open in Channel Packer", L"--auto",       0 },
    { L"red",   L"Load into Red",          L"--slot r",     1 },
    { L"green", L"Load into Green",        L"--slot g",     0 },
    { L"blue",  L"Load into Blue",         L"--slot b",     0 },
    { L"alpha", L"Load into Alpha",        L"--slot a",     0 },
    { L"new",   L"Open in new window",     L"--new --auto", 1 },
};

static void remove_v10_menu(void)
{
    static const wchar_t *const extra[] = { L"ChannelPacker.Menu", NULL };
    jab_menu_remove_legacy(L"ChannelPacker", g_image_exts, extra);
}

int shell_register(const wchar_t *exe)
{
    JabTool t = { TOOL_ID, L"Channel Packer", exe, NULL, g_image_exts, k_items, (int)(sizeof k_items / sizeof k_items[0]) };
    size_t ico_size = 0;
    const void *ico = jab_menu_resource(GetModuleHandleW(NULL), IDR_JAB_ICO, &ico_size);
    remove_v10_menu();
    return jab_menu_register(&t, ico, ico_size, NULL);
}

int shell_unregister(void)
{
    remove_v10_menu();
    return jab_menu_unregister(TOOL_ID);
}

int shell_is_registered(void)
{
    return jab_menu_is_registered(TOOL_ID);
}
