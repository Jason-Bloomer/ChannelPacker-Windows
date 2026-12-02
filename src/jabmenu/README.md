# JABMenu: the shared "JAB GameDev Tools" right-click menu

A drop-in C module that every JAB tool uses to put its Explorer commands under one shared **JAB GameDev Tools** entry, with the JAB logo. The first tool installed creates the entry, the others join it, and the last one uninstalled removes it. It is per user, needs no admin rights, and never creates duplicates.

| File | |
|---|---|
| `jabmenu.h`, `jabmenu.c` | The module: plain Win32 C, works from C or C++. Link `advapi32` and `shell32`. |
| `jab.ico` | The logo (16–128 px). Embed it in each tool as `RCDATA`. |
| `CONVENTION.md` | The exact registry protocol, for tools not written in C. |
| `test/` | `jabtool.c` simulates any tool. `run_wine_tests.py` runs the multi-tool test suite. |

## Using it in a tool

```c
#include "jabmenu.h"

// app.rc:   101 RCDATA "jab.ico"

static const wchar_t *const targets[] = { L".png", L".tga", L".psd", NULL };
static const JabMenuItem items[] = {
    { L"open", L"Open in My Tool", L"",        0 },
    { L"fix",  L"Fix it",          L"--fix",   1 },   // 1 = separator above
};

BOOL install(const wchar_t *exe_path)
{
    JabTool t = { L"MyTool", L"My Tool", exe_path, NULL, targets, items, 2 };
    size_t n; const void *ico = jab_menu_resource(GetModuleHandleW(NULL), 101, &n);
    return jab_menu_register(&t, ico, n, NULL);
}

BOOL uninstall(void) { return jab_menu_unregister(L"MyTool"); }
```

A tool with a single item appears directly under *JAB GameDev Tools*. A tool with two or more items gets its own submenu. Command lines are `"exe" <args> "%1"`.

## Testing

```
x86_64-w64-mingw32-gcc -O2 -municode -o test/jabtool.exe test/jabtool.c jabmenu.c -ladvapi32 -lshell32
WINEPREFIX=... python3 test/run_wine_tests.py test/jabtool.exe [path\to\RealTool.exe]
```
