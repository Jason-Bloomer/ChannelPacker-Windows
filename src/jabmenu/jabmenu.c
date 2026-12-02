/*
 * jabmenu - shared "JAB GameDev Tools" context menu. See jabmenu.h and CONVENTION.md.
 *
 * Registry layout (all under HKCU\Software\Classes):
 *
 *   <shellkey(target)>\shell\JAB.GameDevTools            the parent entry, one per file type
 *       MUIVerb = "JAB GameDev Tools", Icon = <icon file>, ExtendedSubCommandsKey = JAB.GameDevTools\Menus\<slug>
 *   JAB.GameDevTools                                       Protocol = 1, IconFile = <icon file>
 *   JAB.GameDevTools\Menus\<slug>\shell\<ToolId>           which tools appear for that file type
 *       MUIVerb, Icon, and either ExtendedSubCommandsKey = JAB.GameDevTools\Tools\<ToolId> (submenu)
 *       or a "command" subkey (single-command tool)
 *   JAB.GameDevTools\Tools\<ToolId>\shell\<NN_item>\command  the tool's own commands, shared by all its file types
 *
 *   shellkey(".png") = SystemFileAssociations\.png;  any other target is used as is ("Directory", "*").
 *   slug(".png") = "png", slug("Directory\Background") = "Directory_Background", slug("*") = "AllFiles".
 *
 * Nothing is reference-counted: a parent is "in use" exactly while its Menus\<slug>\shell key has
 * subkeys, which is always true and cannot drift if a tool is deleted without uninstalling.
 */
#include "jabmenu.h"
#include <shlobj.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define CLASSES L"Software\\Classes\\"
#define KEYLEN 1024

/* --------------------------------------------------------------- registry */

static BOOL reg_set_str(const wchar_t *key, const wchar_t *name, const wchar_t *val)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return FALSE;
    LONG r = RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)val, (DWORD)((wcslen(val) + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

static BOOL reg_set_dword(const wchar_t *key, const wchar_t *name, DWORD v)
{
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return FALSE;
    LONG r = RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof v);
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}

static BOOL reg_get_str(const wchar_t *key, const wchar_t *name, wchar_t *out, DWORD cch)
{
    HKEY k;
    out[0] = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return FALSE;
    DWORD type = 0, bytes = (cch - 1) * sizeof(wchar_t);
    LONG r = RegQueryValueExW(k, name, NULL, &type, (BYTE *)out, &bytes);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) { out[0] = 0; return FALSE; }
    out[bytes / sizeof(wchar_t)] = 0;
    return TRUE;
}

static BOOL reg_exists(const wchar_t *key)
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &k) != ERROR_SUCCESS) return FALSE;
    RegCloseKey(k);
    return TRUE;
}

static DWORD reg_subkey_count(const wchar_t *key)
{
    HKEY k;
    DWORD n = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    RegQueryInfoKeyW(k, NULL, NULL, NULL, &n, NULL, NULL, NULL, NULL, NULL, NULL, NULL);
    RegCloseKey(k);
    return n;
}

static void reg_delete_tree(const wchar_t *key)
{
    RegDeleteTreeW(HKEY_CURRENT_USER, key);
    RegDeleteKeyW(HKEY_CURRENT_USER, key);
}

static void reg_delete_if_empty(const wchar_t *key)
{
    HKEY k;
    DWORD subkeys = 1, values = 1;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    RegQueryInfoKeyW(k, NULL, NULL, NULL, &subkeys, NULL, NULL, &values, NULL, NULL, NULL, NULL);
    RegCloseKey(k);
    if (subkeys == 0 && values == 0) RegDeleteKeyW(HKEY_CURRENT_USER, key);
}

static void fmt(wchar_t *dst, const wchar_t *f, ...)
{
    va_list ap;
    va_start(ap, f);
    _vsnwprintf(dst, KEYLEN - 1, f, ap);
    va_end(ap);
    dst[KEYLEN - 1] = 0;
}

/* --------------------------------------------------------------- naming */

static void shell_key_for(const wchar_t *target, wchar_t *out)   /* -> "Software\Classes\...\shell" */
{
    if (target[0] == L'.') fmt(out, CLASSES L"SystemFileAssociations\\%ls\\shell", target);
    else fmt(out, CLASSES L"%ls\\shell", target);
}

static void slug_for(const wchar_t *target, wchar_t *out)
{
    if (!wcscmp(target, L"*")) { wcscpy(out, L"AllFiles"); return; }
    size_t j = 0;
    for (const wchar_t *p = target; *p && j < 200; p++) {
        if (*p == L'.' && p == target) continue;
        out[j++] = (*p == L'\\' || *p == L'/' || *p == L'*' || *p == L'.') ? L'_' : *p;
    }
    out[j] = 0;
}

static BOOL valid_id(const wchar_t *id)
{
    if (!id || !id[0] || wcslen(id) > 64) return FALSE;
    for (const wchar_t *p = id; *p; p++)
        if (!((*p >= L'A' && *p <= L'Z') || (*p >= L'a' && *p <= L'z') || (*p >= L'0' && *p <= L'9') || *p == L'_' || *p == L'-'))
            return FALSE;
    return TRUE;
}

/* --------------------------------------------------------------- icon file */

static BOOL icon_path(wchar_t *out)
{
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (!n || n >= MAX_PATH) return FALSE;
    fmt(out, L"%ls\\JAB GameDev Tools\\jab.ico", base);
    return TRUE;
}

static BOOL ico_valid(const unsigned char *d, size_t n)
{
    if (!d || n < 22 || d[0] || d[1] || d[2] != 1 || d[3]) return FALSE;
    unsigned count = d[4] | (d[5] << 8);
    return count >= 1 && n >= 6 + 16 * (size_t)count;
}

static BOOL ico_file_valid(const wchar_t *path)
{
    unsigned char head[6];
    DWORD got = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    LARGE_INTEGER sz;
    BOOL ok = GetFileSizeEx(h, &sz) && ReadFile(h, head, 6, &got, NULL) && got == 6;
    CloseHandle(h);
    if (!ok || head[0] || head[1] || head[2] != 1 || head[3]) return FALSE;
    unsigned count = head[4] | (head[5] << 8);
    return count >= 1 && sz.QuadPart >= 6 + 16 * (LONGLONG)count;
}

static BOOL ensure_icon(const void *data, size_t size, wchar_t *path_out)
{
    if (!icon_path(path_out)) return FALSE;
    if (ico_file_valid(path_out)) return TRUE;  /* already there: the first tool's copy wins */
    if (!ico_valid(data, size)) return GetFileAttributesW(path_out) != INVALID_FILE_ATTRIBUTES;
    DeleteFileW(path_out);                      /* damaged or empty file */
    wchar_t dir[KEYLEN];
    wcscpy(dir, path_out);
    wchar_t *slash = wcsrchr(dir, L'\\');
    if (slash) *slash = 0;
    CreateDirectoryW(dir, NULL);
    HANDLE h = CreateFileW(path_out, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return GetFileAttributesW(path_out) != INVALID_FILE_ATTRIBUTES; /* raced another tool */
    DWORD w = 0;
    BOOL ok = WriteFile(h, data, (DWORD)size, &w, NULL) && w == size;
    CloseHandle(h);
    if (!ok) DeleteFileW(path_out);
    return ok;
}

/* --------------------------------------------------------------- register */

static void remove_from_menus(const wchar_t *tool_id, const wchar_t *const *keep_targets);

static BOOL write_command(const wchar_t *verb_key, const JabTool *t, const JabMenuItem *it)
{
    wchar_t key[KEYLEN], cmd[KEYLEN * 2];
    fmt(key, L"%ls\\command", verb_key);
    _snwprintf(cmd, KEYLEN * 2 - 1, L"\"%ls\" %ls%ls\"%%1\"", t->exe, it->args ? it->args : L"", (it->args && it->args[0]) ? L" " : L"");
    cmd[KEYLEN * 2 - 1] = 0;
    return reg_set_str(key, NULL, cmd);
}

BOOL jab_menu_register(const JabTool *t, const void *ico_data, size_t ico_size, JabMenuResult *res)
{
    JabMenuResult dummy;
    if (!res) res = &dummy;
    memset(res, 0, sizeof *res);
    if (!t || !valid_id(t->id) || !t->label || !t->exe || !t->targets || !t->items || t->item_count < 1) return FALSE;

    wchar_t key[KEYLEN], ico[KEYLEN], tool_icon[KEYLEN], val[KEYLEN];
    BOOL ok = TRUE;
    BOOL have_icon = ensure_icon(ico_data, ico_size, ico);
    if (t->icon) wcscpy(tool_icon, t->icon); else fmt(tool_icon, L"%ls,0", t->exe);

    ok &= reg_set_dword(CLASSES JAB_MENU_ROOT, L"Protocol", JAB_MENU_PROTOCOL);
    if (have_icon) reg_set_str(CLASSES JAB_MENU_ROOT, L"IconFile", ico);

    /* file types dropped by a newer version of the tool */
    remove_from_menus(t->id, t->targets);

    /* the tool's own commands (shared by all its file types) */
    const BOOL submenu = t->item_count > 1;
    fmt(key, CLASSES JAB_MENU_ROOT L"\\Tools\\%ls", t->id);
    if (!submenu) reg_delete_tree(key);
    if (submenu) {
        fmt(key, CLASSES JAB_MENU_ROOT L"\\Tools\\%ls", t->id);
        reg_delete_tree(key);  /* drop commands removed in a newer version of the tool */
        for (int i = 0; i < t->item_count; i++) {
            const JabMenuItem *it = &t->items[i];
            if (!valid_id(it->id) || !it->label) { ok = FALSE; continue; }
            fmt(key, CLASSES JAB_MENU_ROOT L"\\Tools\\%ls\\shell\\%02d_%ls", t->id, i + 1, it->id);
            ok &= reg_set_str(key, L"MUIVerb", it->label);
            if (it->separator_before) reg_set_dword(key, L"CommandFlags", 0x20 /* ECF_SEPARATORBEFORE */);
            ok &= write_command(key, t, it);
        }
    }

    for (const wchar_t *const *tg = t->targets; *tg; tg++) {
        wchar_t slug[256], shell[KEYLEN], parent[KEYLEN], menu[KEYLEN];
        slug_for(*tg, slug);
        shell_key_for(*tg, shell);
        fmt(parent, L"%ls\\" JAB_MENU_VERB, shell);
        fmt(menu, JAB_MENU_ROOT L"\\Menus\\%ls", slug);

        /* 1. the parent: join it if it is there and intact, create or repair it otherwise */
        BOOL exists = reg_exists(parent);
        BOOL intact = exists && reg_get_str(parent, L"ExtendedSubCommandsKey", val, KEYLEN) && !_wcsicmp(val, menu) &&
                      reg_get_str(parent, L"MUIVerb", val, KEYLEN) && val[0];
        if (intact) {
            res->targets_joined++;
            if (have_icon && (!reg_get_str(parent, L"Icon", val, KEYLEN) || GetFileAttributesW(val) == INVALID_FILE_ATTRIBUTES))
                reg_set_str(parent, L"Icon", ico);  /* icon file moved/missing: point at the current one */
        } else {
            if (exists) { reg_delete_tree(parent); res->targets_repaired++; } else res->targets_created++;
            ok &= reg_set_str(parent, L"MUIVerb", JAB_MENU_LABEL);
            ok &= reg_set_str(parent, L"ExtendedSubCommandsKey", menu);
            if (have_icon) reg_set_str(parent, L"Icon", ico);
        }

        /* 2. this tool's entry in that file type's menu (Target lets the last tool out find the parent) */
        fmt(key, CLASSES L"%ls", menu);
        reg_set_str(key, L"Target", *tg);
        fmt(key, CLASSES L"%ls\\shell\\%ls", menu, t->id);
        reg_delete_tree(key);
        ok &= reg_set_str(key, L"MUIVerb", submenu ? t->label : t->items[0].label);
        reg_set_str(key, L"Icon", tool_icon);
        if (submenu) {
            fmt(val, JAB_MENU_ROOT L"\\Tools\\%ls", t->id);
            ok &= reg_set_str(key, L"ExtendedSubCommandsKey", val);
        } else {
            ok &= write_command(key, t, &t->items[0]);
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return ok;
}

/* --------------------------------------------------------------- unregister */

/* Removes the parent from one file type, but only once no tool is left in it, and only if the
   parent is still ours (points at this menu). */
static void drop_menu_if_empty(const wchar_t *slug)
{
    wchar_t menu_rel[KEYLEN], menu[KEYLEN], menu_shell[KEYLEN], target[KEYLEN], shell[KEYLEN], parent[KEYLEN], val[KEYLEN];
    fmt(menu_rel, JAB_MENU_ROOT L"\\Menus\\%ls", slug);
    fmt(menu, CLASSES L"%ls", menu_rel);
    fmt(menu_shell, L"%ls\\shell", menu);
    if (reg_subkey_count(menu_shell) > 0) return;  /* other tools still use this file type */
    BOOL have_target = reg_get_str(menu, L"Target", target, KEYLEN) && target[0];
    reg_delete_tree(menu);
    if (!have_target) return;

    shell_key_for(target, shell);
    fmt(parent, L"%ls\\" JAB_MENU_VERB, shell);
    if (reg_get_str(parent, L"ExtendedSubCommandsKey", val, KEYLEN) && !_wcsicmp(val, menu_rel)) {
        reg_delete_tree(parent);
        reg_delete_if_empty(shell);                  /* ...\.png\shell, if we created it */
        if (target[0] == L'.') {
            wchar_t *s = wcsrchr(shell, L'\\');
            if (s) { *s = 0; reg_delete_if_empty(shell); }   /* ...\SystemFileAssociations\.png */
        }
    }
}

/* Takes the tool out of every file type's menu except those in keep_targets (NULL: all), and
   drops the parent wherever it was the last tool. */
static void remove_from_menus(const wchar_t *tool_id, const wchar_t *const *keep_targets)
{
    wchar_t key[KEYLEN], menus[KEYLEN], keep[256];
    static wchar_t slugs[512][128];
    fmt(menus, CLASSES JAB_MENU_ROOT L"\\Menus");
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, menus, 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    DWORD n = 0;
    for (DWORD i = 0; n < 512; i++) {
        DWORD len = 127;
        if (RegEnumKeyExW(k, i, slugs[n], &len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        n++;
    }
    RegCloseKey(k);
    for (DWORD i = 0; i < n; i++) {
        BOOL kept = FALSE;
        if (keep_targets)
            for (const wchar_t *const *tg = keep_targets; *tg && !kept; tg++) { slug_for(*tg, keep); kept = !_wcsicmp(keep, slugs[i]); }
        if (kept) continue;
        fmt(key, L"%ls\\%ls\\shell\\%ls", menus, slugs[i], tool_id);
        if (!reg_exists(key)) continue;
        reg_delete_tree(key);
        drop_menu_if_empty(slugs[i]);
    }
}

BOOL jab_menu_unregister(const wchar_t *tool_id)
{
    if (!valid_id(tool_id)) return FALSE;
    wchar_t key[KEYLEN], menus[KEYLEN];
    fmt(key, CLASSES JAB_MENU_ROOT L"\\Tools\\%ls", tool_id);
    reg_delete_tree(key);
    remove_from_menus(tool_id, NULL);

    /* last tool out: remove the shared root and the icon */
    fmt(menus, CLASSES JAB_MENU_ROOT L"\\Menus");
    fmt(key, CLASSES JAB_MENU_ROOT L"\\Tools");
    reg_delete_if_empty(key);
    reg_delete_if_empty(menus);
    if (!reg_exists(menus) && reg_subkey_count(key) == 0) {
        wchar_t ico[KEYLEN];
        reg_delete_tree(CLASSES JAB_MENU_ROOT);
        if (icon_path(ico)) {
            DeleteFileW(ico);
            wchar_t *s = wcsrchr(ico, L'\\');
            if (s) { *s = 0; RemoveDirectoryW(ico); }   /* only succeeds if empty */
        }
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return TRUE;
}

BOOL jab_menu_is_registered(const wchar_t *tool_id)
{
    if (!valid_id(tool_id)) return FALSE;
    wchar_t menus[KEYLEN], key[KEYLEN];
    fmt(menus, CLASSES JAB_MENU_ROOT L"\\Menus");
    HKEY k;
    BOOL found = FALSE;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, menus, 0, KEY_READ, &k) != ERROR_SUCCESS) return FALSE;
    wchar_t slug[128];
    for (DWORD i = 0; !found; i++) {
        DWORD len = 127;
        if (RegEnumKeyExW(k, i, slug, &len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        fmt(key, L"%ls\\%ls\\shell\\%ls", menus, slug, tool_id);
        found = reg_exists(key);
    }
    RegCloseKey(k);
    return found;
}

int jab_menu_tool_count(void)
{
    wchar_t menus[KEYLEN];
    fmt(menus, CLASSES JAB_MENU_ROOT L"\\Menus");
    wchar_t seen[256][72];
    int n = 0;
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, menus, 0, KEY_READ, &k) != ERROR_SUCCESS) return 0;
    wchar_t slug[128];
    for (DWORD i = 0;; i++) {
        DWORD len = 127;
        if (RegEnumKeyExW(k, i, slug, &len, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        wchar_t sk[KEYLEN];
        fmt(sk, L"%ls\\%ls\\shell", menus, slug);
        HKEY s;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, sk, 0, KEY_READ, &s) != ERROR_SUCCESS) continue;
        wchar_t tool[72];
        for (DWORD j = 0;; j++) {
            DWORD tl = 71;
            if (RegEnumKeyExW(s, j, tool, &tl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            int dup = 0;
            for (int q = 0; q < n; q++) if (!_wcsicmp(seen[q], tool)) dup = 1;
            if (!dup && n < 256) wcscpy(seen[n++], tool);
        }
        RegCloseKey(s);
    }
    RegCloseKey(k);
    return n;
}

int jab_menu_remove_legacy(const wchar_t *old_verb, const wchar_t *const *targets, const wchar_t *const *extra_keys)
{
    int removed = 0;
    wchar_t shell[KEYLEN], key[KEYLEN];
    if (old_verb && targets) {
        for (const wchar_t *const *tg = targets; *tg; tg++) {
            shell_key_for(*tg, shell);
            fmt(key, L"%ls\\%ls", shell, old_verb);
            if (reg_exists(key)) { reg_delete_tree(key); removed++; }
            reg_delete_if_empty(shell);
        }
    }
    if (extra_keys) {
        for (const wchar_t *const *e = extra_keys; *e; e++) {
            fmt(key, CLASSES L"%ls", *e);
            if (reg_exists(key)) { reg_delete_tree(key); removed++; }
        }
    }
    if (removed) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return removed;
}

const void *jab_menu_resource(HMODULE module, int id, size_t *size)
{
    HRSRC r = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    if (!r) return NULL;
    HGLOBAL g = LoadResource(module, r);
    if (!g) return NULL;
    if (size) *size = SizeofResource(module, r);
    return LockResource(g);
}
