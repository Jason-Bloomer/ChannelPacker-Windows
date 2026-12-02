#!/usr/bin/env python3
"""Registry-level tests of the JAB GameDev Tools shared menu under Wine.

    python3 run_wine_tests.py <jabtool.exe> [ChannelPacker.exe]

Simulates several tools registering/unregistering in different orders and checks that the parent
is created once per file type, joined (never duplicated) by later tools, and removed only by the
last tool to leave. With ChannelPacker.exe, also checks migration from its old un-nested entry.
Needs wine64 and a prefix in WINEPREFIX.
"""
import os, re, subprocess, sys, tempfile

WINE = os.environ.get("WINE", "/usr/lib/wine/wine64")
PREFIX = os.environ["WINEPREFIX"]
C = "HKEY_CURRENT_USER\\Software\\Classes"
ICON = os.path.join(PREFIX, "drive_c/users", os.environ.get("WINEUSER", "root"), "AppData/Local/JAB GameDev Tools/jab.ico")
FAILS = []


def run(*args, check=True):
    p = subprocess.run([WINE, *args], capture_output=True, text=True, errors="replace")
    if check and p.returncode not in (0, 1):
        raise RuntimeError(f"{args}: rc={p.returncode} {p.stdout} {p.stderr}")
    return p


def wineserver_wait():
    subprocess.run(["wineserver", "-w"], env=os.environ)


def classes():
    """HKCU\\Software\\Classes as {lowercased key: {value name: data}} (the key path is relative to Classes)."""
    wineserver_wait()
    with tempfile.TemporaryDirectory() as d:
        out = os.path.join(d, "c.reg")
        run("reg", "export", "HKCU\\Software\\Classes", "Z:" + out.replace("/", "\\"), "/y")
        raw = open(out, "rb").read()
    text = raw.decode("utf-16") if raw[:2] in (b"\xff\xfe", b"\xfe\xff") else raw.decode("utf-8", "replace")
    keys, cur = {}, None
    for line in text.splitlines():
        if line.startswith("[") and line.endswith("]"):
            path = line[1:-1]
            rel = path[len(C):].lstrip("\\") if path.startswith(C) else path
            cur = keys.setdefault(rel.lower(), {})
        elif cur is not None and "=" in line:
            name, val = line.split("=", 1)
            name = "" if name == "@" else name.strip('"')
            if val.startswith('"'):
                val = val[1:-1].replace('\\\\', '\\').replace('\\"', '"')
            elif val.startswith("dword:"):
                val = int(val[6:], 16)
            cur[name] = val
    return keys


def check(name, cond, detail=""):
    print(("  PASS  " if cond else "  FAIL  ") + name + ("" if cond else f"   {detail}"))
    if not cond:
        FAILS.append(name)


def jab(*a):
    return run(TOOL, *a)


def parent(k, target):
    base = f"systemfileassociations\\{target}" if target.startswith(".") else target
    return k.get(f"{base}\\shell\\jab.gamedevtools".lower())


def parents_named_jab(k, target):
    """Every verb under the target whose display name is 'JAB GameDev Tools' (to catch duplicates)."""
    base = (f"systemfileassociations\\{target}" if target.startswith(".") else target).lower() + "\\shell\\"
    return [p for p, v in k.items() if p.startswith(base) and p.count("\\") == base.count("\\") and v.get("MUIVerb") == "JAB GameDev Tools"]


def menu_tools(k, slug):
    pre = f"jab.gamedevtools\\menus\\{slug}\\shell\\".lower()
    return sorted(p[len(pre):] for p in k if p.startswith(pre) and "\\" not in p[len(pre):])


def clean():
    for key in ["JAB.GameDevTools", "ChannelPacker.Menu"]:
        run("reg", "delete", f"HKCU\\Software\\Classes\\{key}", "/f", check=False)
    for t in [".png", ".tga", ".fbx", ".jpg", ".psd", ".dds", ".obj"] + [".jpeg", ".bmp", ".gif", ".hdr", ".tif", ".tiff", ".pgm", ".ppm", ".pnm", ".webp", ".jxr"]:
        run("reg", "delete", f"HKCU\\Software\\Classes\\SystemFileAssociations\\{t}", "/f", check=False)
    run("reg", "delete", "HKCU\\Software\\Classes\\Directory\\shell\\JAB.GameDevTools", "/f", check=False)
    if os.path.exists(ICON):
        os.remove(ICON)


TOOL = sys.argv[1]
JABICO_HOST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "jab.ico")
os.environ["JABICO"] = "Z:" + os.path.abspath(JABICO_HOST).replace("/", "\\")
CP = sys.argv[2] if len(sys.argv) > 2 else None
EXE_A = "C:\\Tools\\ToolA.exe"
EXE_B = "C:\\Tools\\Tool B\\ToolB.exe"

print("== fresh install, first tool creates the parent")
clean()
r = jab("reg", "ToolA", "Tool A", EXE_A, "3", ".png", ".tga")
check("register succeeds", r.returncode == 0, r.stdout + r.stderr)
check("two parents created, none joined", "joined=0 created=2" in r.stdout, r.stdout)
k = classes()
p = parent(k, ".png")
check("parent on .png", p is not None and p.get("MUIVerb") == "JAB GameDev Tools", p)
check("parent points at the png menu", p and p.get("ExtendedSubCommandsKey") == "JAB.GameDevTools\\Menus\\png", p)
check("parent icon is the shared jab.ico", p and p.get("Icon", "").endswith("\\JAB GameDev Tools\\jab.ico"), p)
check("icon file written", os.path.exists(ICON) and open(ICON, "rb").read() == open(JABICO_HOST, "rb").read())
check("tool listed in png menu", menu_tools(k, "png") == ["toola"], menu_tools(k, "png"))
ta = k.get("jab.gamedevtools\\menus\\png\\shell\\toola", {})
check("tool entry is a submenu", ta.get("ExtendedSubCommandsKey") == "JAB.GameDevTools\\Tools\\ToolA" and ta.get("MUIVerb") == "Tool A", ta)
cmd = k.get("jab.gamedevtools\\tools\\toola\\shell\\01_first\\command", {}).get("")
check("command line", cmd == '"C:\\Tools\\ToolA.exe" --first "%1"', cmd)
cmd3 = k.get("jab.gamedevtools\\tools\\toola\\shell\\03_third\\command", {}).get("")
check("command without arguments", cmd3 == '"C:\\Tools\\ToolA.exe" "%1"', cmd3)
check("separator flag", k.get("jab.gamedevtools\\tools\\toola\\shell\\02_second", {}).get("CommandFlags") == 0x20)
check("menu remembers its target", k.get("jab.gamedevtools\\menus\\png", {}).get("Target") == ".png")
check("is_registered(ToolA)", jab("is", "ToolA").returncode == 0)
check("is_registered(ToolB) is false", jab("is", "ToolB").returncode == 1)

print("== second tool joins existing parents, creates missing ones")
r = jab("reg", "ToolB", "Tool B", EXE_B, "1", ".png", ".fbx", "Directory")
check("joined .png, created .fbx + Directory", "joined=1 created=2 repaired=0" in r.stdout, r.stdout)
k = classes()
check("exactly one JAB parent on .png", len(parents_named_jab(k, ".png")) == 1, parents_named_jab(k, ".png"))
check("png menu has both tools", menu_tools(k, "png") == ["toola", "toolb"], menu_tools(k, "png"))
check("fbx menu has only ToolB", menu_tools(k, "fbx") == ["toolb"], menu_tools(k, "fbx"))
check("Directory parent", parent(k, "Directory") is not None and parent(k, "Directory").get("ExtendedSubCommandsKey") == "JAB.GameDevTools\\Menus\\Directory")
tb = k.get("jab.gamedevtools\\menus\\png\\shell\\toolb", {})
check("single-command tool appears directly", tb.get("MUIVerb") == "First command" and "ExtendedSubCommandsKey" not in tb, tb)
cmd = k.get("jab.gamedevtools\\menus\\png\\shell\\toolb\\command", {}).get("")
check("single-command line with spaces in path", cmd == '"C:\\Tools\\Tool B\\ToolB.exe" --first "%1"', cmd)
check("tool count = 2", jab("count").stdout.strip() == "2")

print("== registering again is idempotent")
before = classes()
r = jab("reg", "ToolA", "Tool A", EXE_A, "3", ".png", ".tga")
check("re-register joins only", "joined=2 created=0 repaired=0" in r.stdout, r.stdout)
check("registry unchanged", classes() == before)

print("== damaged parent is repaired, a foreign verb is left alone")
run("reg", "add", "HKCU\\Software\\Classes\\SystemFileAssociations\\.tga\\shell\\JAB.GameDevTools", "/v", "ExtendedSubCommandsKey", "/d", "Somewhere.Else", "/f")
run("reg", "add", "HKCU\\Software\\Classes\\SystemFileAssociations\\.tga\\shell\\SomeoneElse", "/v", "MUIVerb", "/d", "Other app", "/f")
r = jab("reg", "ToolA", "Tool A", EXE_A, "3", ".png", ".tga")
check("repair reported", "repaired=1" in r.stdout, r.stdout)
k = classes()
check("tga parent fixed", parent(k, ".tga").get("ExtendedSubCommandsKey") == "JAB.GameDevTools\\Menus\\tga")

print("== icon file deleted by the user is recreated by the next tool")
os.remove(ICON)
jab("reg", "ToolB", "Tool B", EXE_B, "1", ".png", ".fbx", "Directory")
check("icon recreated", os.path.exists(ICON))

print("== a newer version drops a file type")
jab("reg", "ToolA", "Tool A", EXE_A, "3", ".png")
k = classes()
check("tga parent gone (ToolA was alone there)", parent(k, ".tga") is None)
check("tga menu gone", "jab.gamedevtools\\menus\\tga" not in k)
check("foreign verb on .tga untouched", k.get("systemfileassociations\\.tga\\shell\\someoneelse", {}).get("MUIVerb") == "Other app")
check("png still has both", menu_tools(k, "png") == ["toola", "toolb"])
jab("reg", "ToolA", "Tool A", EXE_A, "3", ".png", ".tga")

print("== first tool leaves: shared parent stays for the other")
jab("unreg", "ToolA")
k = classes()
check("png parent still there", parent(k, ".png") is not None)
check("png menu only ToolB", menu_tools(k, "png") == ["toolb"], menu_tools(k, "png"))
check("ToolA commands gone", not any(p.startswith("jab.gamedevtools\\tools\\toola") for p in k))
check("tga parent removed (no tools left there)", parent(k, ".tga") is None)
check("icon kept", os.path.exists(ICON))
check("is_registered(ToolA) false", jab("is", "ToolA").returncode == 1)
jab("unreg", "ToolA")
check("unregistering twice is harmless", parent(classes(), ".png") is not None)

print("== last tool leaves: everything shared is removed")
jab("unreg", "ToolB")
k = classes()
check("no JAB keys left", not any(p.startswith("jab.gamedevtools") for p in k), [p for p in k if p.startswith("jab")])
check("no parents left", all(parent(k, t) is None for t in [".png", ".tga", ".fbx", "Directory"]))
check("empty .png/.fbx association keys tidied", "systemfileassociations\\.fbx" not in k and "systemfileassociations\\.png" not in k)
check("foreign verb still untouched", k.get("systemfileassociations\\.tga\\shell\\someoneelse", {}).get("MUIVerb") == "Other app")
check("icon removed", not os.path.exists(ICON))

print("== order independence: B first, then A, remove B first")
clean()
jab("reg", "ToolB", "Tool B", EXE_B, "1", ".png")
r = jab("reg", "ToolA", "Tool A", EXE_A, "3", ".png")
check("A joins B's parent", "joined=1 created=0" in r.stdout, r.stdout)
jab("unreg", "ToolB")
k = classes()
check("A still reachable", menu_tools(k, "png") == ["toola"] and parent(k, ".png") is not None)
jab("unreg", "ToolA")
check("all gone", not any(p.startswith("jab.gamedevtools") for p in classes()))

if CP:
    print("== Channel Packer: migration from the 1.0 layout")
    clean()
    exts = [".png", ".tga", ".jpg", ".jpeg", ".bmp", ".psd", ".gif", ".hdr", ".dds", ".tif", ".tiff", ".pgm", ".ppm", ".pnm", ".webp", ".jxr"]
    for e in exts:
        key = f"HKCU\\Software\\Classes\\SystemFileAssociations\\{e}\\shell\\ChannelPacker"
        run("reg", "add", key, "/v", "MUIVerb", "/d", "Channel Packer", "/f")
        run("reg", "add", key, "/v", "ExtendedSubCommandsKey", "/d", "ChannelPacker.Menu", "/f")
    run("reg", "add", "HKCU\\Software\\Classes\\ChannelPacker.Menu\\shell\\01open\\command", "/ve", "/d", "x", "/f")
    jab("reg", "ToolB", "Tool B", EXE_B, "1", ".png", ".fbx")          # another JAB tool is already installed
    open(ICON, "wb").write(b"\0\0\1\0\0\0")                          # ...and the shared icon got damaged
    run(CP, "--register", "--quiet")
    k = classes()
    old = [p for p in k if p.startswith("systemfileassociations") and p.endswith("\\shell\\channelpacker")]
    check("old ChannelPacker verbs removed", not old, old)
    check("old ChannelPacker.Menu removed", not any(p.startswith("channelpacker.menu") for p in k))
    check("one JAB parent on .png", len(parents_named_jab(k, ".png")) == 1)
    check("png menu: ChannelPacker joined ToolB", menu_tools(k, "png") == ["channelpacker", "toolb"], menu_tools(k, "png"))
    check("parent on every image type", all(parent(k, e) is not None for e in exts))
    cpm = k.get("jab.gamedevtools\\menus\\psd\\shell\\channelpacker", {})
    check("Channel Packer submenu", cpm.get("MUIVerb") == "Channel Packer" and cpm.get("ExtendedSubCommandsKey") == "JAB.GameDevTools\\Tools\\ChannelPacker", cpm)
    check("Channel Packer icon is its exe", cpm.get("Icon", "").lower().endswith("channelpacker.exe,0"), cpm)
    items = sorted(p.split("\\")[-1] for p in k if p.startswith("jab.gamedevtools\\tools\\channelpacker\\shell\\") and p.count("\\") == 4)
    check("six commands", items == ["01_open", "02_red", "03_green", "04_blue", "05_alpha", "06_new"], items)
    cmd = k.get("jab.gamedevtools\\tools\\channelpacker\\shell\\02_red\\command", {}).get("", "")
    check("Load into Red command", cmd.lower().endswith('channelpacker.exe" --slot r "%1"'), cmd)
    check("damaged shared icon replaced from the embedded resource", os.path.exists(ICON) and open(ICON, "rb").read() == open(JABICO_HOST, "rb").read(), os.path.getsize(ICON) if os.path.exists(ICON) else None)
    run(CP, "--unregister", "--quiet")
    k = classes()
    check("after removal: ToolB keeps its .png parent", parent(k, ".png") is not None and menu_tools(k, "png") == ["toolb"])
    check("after removal: .psd parent gone", parent(k, ".psd") is None)
    jab("unreg", "ToolB")
    check("after removal of both: clean", not any(p.startswith("jab.gamedevtools") for p in classes()))

print()
print("FAILED: " + ", ".join(FAILS) if FAILS else "All registry tests passed.")
sys.exit(1 if FAILS else 0)
