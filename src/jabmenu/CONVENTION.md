# JAB GameDev Tools: shared context menu convention (protocol 1)

Every JAB tool puts its Explorer right-click commands under **one** shared entry, *JAB GameDev Tools*. No tool owns that entry. Whichever tool is installed first creates it, every later tool joins it, and the last tool to be uninstalled removes it. This works in any order, needs no admin rights, and leaves no duplicates or orphans.

```
Right-click a .png
  JAB GameDev Tools  ▸  Channel Packer  ▸  Open in Channel Packer
                                           Load into Red
                                           …
                        Some Other Tool ▸  …
                        Quick Thing          (a tool with one command appears directly)
```

C/C++ tools can use `jabmenu.c`/`jabmenu.h`, which implement everything below. Tools in other languages only need to write the same registry keys.

## Registry layout

Everything lives under `HKEY_CURRENT_USER\Software\Classes` (written below as `Classes\`). All names are case-insensitive.

### 1. The parent entry (one per file type, shared)

| Target | Key |
|---|---|
| a file extension, e.g. `.png` | `Classes\SystemFileAssociations\.png\shell\JAB.GameDevTools` |
| anything else: `Directory`, `Directory\Background`, `*` (all files), a ProgID | `Classes\<target>\shell\JAB.GameDevTools` |

Values:

| Name | Type | Data |
|---|---|---|
| `MUIVerb` | REG_SZ | `JAB GameDev Tools` |
| `Icon` | REG_SZ | full path of the shared icon (see 4), **not quoted** |
| `ExtendedSubCommandsKey` | REG_SZ | `JAB.GameDevTools\Menus\<slug>` |

The key name `JAB.GameDevTools` is fixed. Because every tool writes to the same key, two tools can never create two parents. A tool cannot create a duplicate even by accident.

**Slug** of a target: drop a leading `.`, replace `\`, `/`, `.` and `*` with `_`, and use `AllFiles` for `*`. Examples: `.png` → `png`, `.tar.gz` → `tar_gz`, `Directory\Background` → `Directory_Background`.

### 2. The per-file-type menu (which tools appear for that type)

`Classes\JAB.GameDevTools\Menus\<slug>`

| Name | Type | Data |
|---|---|---|
| `Target` | REG_SZ | the target exactly as used in 1 (`.png`, `Directory`…). The last tool out reads it to find the parent. |

Each tool registered for that type adds one subkey, `…\Menus\<slug>\shell\<ToolId>`. It has one of two forms:

- **Several commands** (submenu): `MUIVerb` = tool name, `Icon` = `C:\path\tool.exe,0`, and `ExtendedSubCommandsKey` = `JAB.GameDevTools\Tools\<ToolId>`.
- **One command** (shown directly): `MUIVerb` = command label, `Icon`, and a `command` subkey whose default value is the command line.

Explorer lists the tools in key-name order, which is alphabetical by `<ToolId>`.

### 3. The tool's own commands (shared by all its file types)

`Classes\JAB.GameDevTools\Tools\<ToolId>\shell\<NN>_<itemId>`, where `NN` = `01`, `02` and so on, which keeps the menu order.

| Name | Type | Data |
|---|---|---|
| `MUIVerb` | REG_SZ | the label |
| `CommandFlags` | REG_DWORD | `0x20` to draw a separator above the item (optional) |
| `command\` (default) | REG_SZ | `"C:\path\tool.exe" --args "%1"` |

### 4. Shared root and icon

`Classes\JAB.GameDevTools` holds `Protocol` (REG_DWORD) = `1` and `IconFile` (REG_SZ) = the icon path.

The icon is `%LOCALAPPDATA%\JAB GameDev Tools\jab.ico`, and every tool embeds a copy of the logo. When registering, a tool writes its copy only if that file is **missing or not a valid .ico**. An existing valid file is left alone, so the first tool's copy wins. Later tools also repair the icon if the user deletes it.

### IDs

`<ToolId>` and `<itemId>` use only `A–Z a–z 0–9 _ -`, up to 64 characters. A `<ToolId>` must be unique across all JAB tools and must never change, because it is how a tool finds its own entries on update and uninstall. Current IDs:

| ToolId | Tool |
|---|---|
| `ChannelPacker` | Channel Packer |

## Install (register): safe to run any number of times

For each target the tool supports:

1. Look at the parent key (1).
   - It exists, and its `ExtendedSubCommandsKey` = `JAB.GameDevTools\Menus\<slug>` and it has a `MUIVerb` → **join**: leave it as it is. Only rewrite `Icon` if the file it names no longer exists.
   - It is missing → **create** it with the three values.
   - It exists but is damaged (wrong or missing values) → delete it and create it again.
2. Set `Target` on `Menus\<slug>`, delete `Menus\<slug>\shell\<ToolId>`, and write it fresh (2).

Then:

3. Delete `Tools\<ToolId>` and rewrite it (3). For a one-command tool, only delete it.
4. Take the tool out of any `Menus\<slug>` that is **not** in its current target list. A newer version may support fewer file types. Clean up after each one as in uninstall step 2.
5. Write `Protocol`/`IconFile` and the icon file (4). Then call `SHChangeNotify(SHCNE_ASSOCCHANGED, …)`.

## Uninstall (unregister)

1. Delete `Tools\<ToolId>`.
2. For every subkey `<slug>` of `Menus`, delete `Menus\<slug>\shell\<ToolId>`. **If `Menus\<slug>\shell` now has no subkeys**, no tool is left for that file type, so:
   - read `Target`, then delete `Menus\<slug>`;
   - delete the parent key (1) only if its `ExtendedSubCommandsKey` still points at this menu;
   - delete `…\shell` and `SystemFileAssociations\.ext` if they are now completely empty, and leave them alone otherwise.
3. If `Menus` and `Tools` are now both empty, delete `Classes\JAB.GameDevTools`, the icon file, and its folder (if empty).
4. Call `SHChangeNotify(SHCNE_ASSOCCHANGED, …)`.

There are no reference counts. Whether a parent is in use depends only on whether its menu still has tool subkeys. If a tool's files are deleted without uninstalling, its entries stay, but the counts never go wrong. Reinstalling and then uninstalling that tool cleans them up.

## Notes

- **Windows 11:** these classic entries appear under *Show more options* (or Shift+Right-click). The compact Windows 11 menu needs a packaged app identity.
- **Separators** (`CommandFlags` 0x20) apply inside a tool's submenu. The parent entry never sets them.
- **Multiple selection:** Explorer runs the command once per selected file, and hides these entries when more than 15 files are selected. Tools that want all the files together should forward them to a single running instance, as Channel Packer does.
- **Migrating an older, un-nested entry:** delete the tool's old `…\shell\<OldVerb>` keys and old submenu key during registration (`jab_menu_remove_legacy`).
- **Testing:** `test/run_wine_tests.py` runs the whole protocol (several tools, every install/uninstall order, damaged parents, a deleted icon, file types dropped by an update) against `test/jabtool.exe`. It can also check a real tool.
