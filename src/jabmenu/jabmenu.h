/*
 * jabmenu - shared "JAB GameDev Tools" Explorer context menu for every JAB tool.
 *
 * Each tool calls jab_menu_register() on install and jab_menu_unregister() on removal. The
 * shared parent entry is created by whichever tool registers first, joined by every later one,
 * and removed by whichever tool is last to leave a file type. See CONVENTION.md for the exact
 * registry layout, so tools written in other languages can follow it.
 *
 *   Right-click a .png
 *     JAB GameDev Tools  >  Channel Packer  >  Open in Channel Packer
 *                                              Load into Red ...
 *                           Other Tool          (single-command tools appear directly)
 *
 * Per user (HKCU\Software\Classes), no admin rights. Plain Win32 C, works from C and C++.
 */
#ifndef JAB_MENU_H
#define JAB_MENU_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#define JAB_MENU_PROTOCOL 1                       /* bump only for incompatible layout changes */
#define JAB_MENU_ROOT     L"JAB.GameDevTools"     /* HKCU\Software\Classes\<root> */
#define JAB_MENU_VERB     L"JAB.GameDevTools"     /* parent verb key name on each file type */
#define JAB_MENU_LABEL    L"JAB GameDev Tools"

typedef struct JabMenuItem {
    const wchar_t *id;     /* registry-safe, unique within the tool: "open", "red" ... */
    const wchar_t *label;  /* menu text: "Load into Red" */
    const wchar_t *args;   /* command-line arguments before the file: L"--slot r" -> "exe" --slot r "%1" */
    int separator_before;  /* draw a separator line above this item (ignored for single-command tools) */
} JabMenuItem;

typedef struct JabTool {
    const wchar_t *id;                 /* registry-safe, unique across all JAB tools: L"ChannelPacker" */
    const wchar_t *label;              /* L"Channel Packer" */
    const wchar_t *exe;                /* absolute path of the tool's executable */
    const wchar_t *icon;               /* icon for the tool's own entry, e.g. L"C:\\...\\tool.exe,0" (NULL: exe,0) */
    const wchar_t *const *targets;     /* NULL-terminated: L".png", L".tga", L"Directory", L"Directory\\Background", L"*" */
    const JabMenuItem *items;          /* 1 item: shown directly under the parent; more: the tool gets its own submenu */
    int item_count;
} JabTool;

typedef struct JabMenuResult {
    int targets_joined;   /* file types where the parent already existed and this tool was added to it */
    int targets_created;  /* file types where this tool created the parent */
    int targets_repaired; /* parent existed but was damaged / pointed elsewhere and was rewritten */
    int legacy_removed;   /* registry keys of an older, un-nested layout removed (see jab_menu_remove_legacy) */
} JabMenuResult;

/* Adds (or refreshes) the tool under "JAB GameDev Tools" for each target. Creates the shared
   parent and its icon only where missing. ico_data/ico_size: the logo as .ico file bytes (written
   once to %LOCALAPPDATA%\JAB GameDev Tools\jab.ico if that file does not exist yet); may be NULL if
   the icon is already there. Safe to call repeatedly. Returns TRUE on success. */
BOOL jab_menu_register(const JabTool *tool, const void *ico_data, size_t ico_size, JabMenuResult *result);

/* Removes the tool from every file type. Where no other tool remains, the parent entry is
   removed too; when no tool remains anywhere, the shared keys and icon file are deleted. */
BOOL jab_menu_unregister(const wchar_t *tool_id);

/* TRUE if the tool currently has entries under the shared menu. */
BOOL jab_menu_is_registered(const wchar_t *tool_id);

/* Number of distinct tools currently registered under the shared menu (any file type). */
int jab_menu_tool_count(void);

/* Helper for migrating from a tool's own old top-level entry: deletes
   HKCU\Software\Classes\<target-shell-key>\shell\<old_verb> for each target, plus the given
   extra keys (relative to HKCU\Software\Classes, e.g. an old ExtendedSubCommandsKey). */
int jab_menu_remove_legacy(const wchar_t *old_verb, const wchar_t *const *targets, const wchar_t *const *extra_keys);

/* Loads an RCDATA resource (e.g. the embedded jab.ico) from a module. */
const void *jab_menu_resource(HMODULE module, int id, size_t *size);

#ifdef __cplusplus
}
#endif
#endif
