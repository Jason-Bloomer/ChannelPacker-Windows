/* Test driver: simulates any JAB tool.
 *   jabtool reg   <ToolId> <Label> <exe> <items> <target> [target...]   (items = 1: single command)
 *   jabtool unreg <ToolId>
 *   jabtool is    <ToolId>          -> exit 0 if registered, 1 if not
 *   jabtool count                   -> prints the number of tools
 *   jabtool legacy <verb> <extrakey> <target> [target...]
 * Prints the JabMenuResult counters for "reg".
 */
#include "../jabmenu.h"
#include <stdio.h>
#include <wchar.h>

static unsigned char g_ico[1 << 20];  /* the logo, read from the file named by %JABICO% */
static size_t g_ico_size;

static void load_ico(void)
{
    wchar_t path[1024];
    if (!GetEnvironmentVariableW(L"JABICO", path, 1024)) return;
    FILE *f = _wfopen(path, L"rb");
    if (!f) return;
    g_ico_size = fread(g_ico, 1, sizeof g_ico, f);
    fclose(f);
}

int wmain(int argc, wchar_t **argv)
{
    if (argc >= 7 && !wcscmp(argv[1], L"reg")) {
        static const JabMenuItem items[] = {
            { L"first", L"First command", L"--first", 0 },
            { L"second", L"Second command", L"--second", 1 },
            { L"third", L"Third command", L"", 0 },
        };
        int n = _wtoi(argv[5]);
        if (n < 1 || n > 3) n = 3;
        const wchar_t *targets[32] = {0};
        for (int i = 6, j = 0; i < argc && j < 31; i++, j++) targets[j] = argv[i];
        JabTool t = { argv[2], argv[3], argv[4], NULL, targets, items, n };
        JabMenuResult r;
        load_ico();
        BOOL ok = jab_menu_register(&t, g_ico_size ? g_ico : NULL, g_ico_size, &r);
        printf("ok=%d joined=%d created=%d repaired=%d\n", ok, r.targets_joined, r.targets_created, r.targets_repaired);
        return ok ? 0 : 2;
    }
    if (argc == 3 && !wcscmp(argv[1], L"unreg")) return jab_menu_unregister(argv[2]) ? 0 : 2;
    if (argc == 3 && !wcscmp(argv[1], L"is")) return jab_menu_is_registered(argv[2]) ? 0 : 1;
    if (argc == 2 && !wcscmp(argv[1], L"count")) { printf("%d\n", jab_menu_tool_count()); return 0; }
    if (argc >= 5 && !wcscmp(argv[1], L"legacy")) {
        const wchar_t *targets[32] = {0};
        for (int i = 4, j = 0; i < argc && j < 31; i++, j++) targets[j] = argv[i];
        const wchar_t *extra[] = { argv[3], NULL };
        printf("%d\n", jab_menu_remove_legacy(argv[2], targets, extra));
        return 0;
    }
    fprintf(stderr, "bad arguments\n");
    return 3;
}
