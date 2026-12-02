# Channel Packer

A free channel packer for Windows. Right-click images in Explorer, pick which channels of each image go into the R, G, B and A of a new image, and save.

It's built for game dev and 3D texture work: ORM / MRAO / mask maps, roughness → smoothness, pulling one channel out of an already-packed texture, or reshuffling channels between engines.

![Channel Packer](docs/screenshot.png)

- **One small exe, no installer required.** Native Win32 and fully static, with no .NET, runtimes or GPU requirements.
- **Right-click menu in Explorer** (per user, no admin rights needed), under **JAB GameDev Tools**: *Open in Channel Packer*, *Load into Red / Green / Blue / Alpha*.
- **Straight alpha, always.** Pixels are never premultiplied, so a fully transparent pixel keeps its R, G and B data through loading, resampling and saving.
- **8-bit and 16-bit.** 16-bit sources (height maps, for example) stay 16-bit through to a 16-bit PNG.
- **`chpack.exe`**, a command-line twin for batch scripts. The GUI can copy the exact command for the current setup.

## How a channel is built

Each output channel (a *slot*) has a source image and these options:

| Option | What it does |
|---|---|
| **Use R G B A** | Which channels of the *source* feed this output channel. |
| **Greyscale** | Weighted luminance of the ticked R/G/B (Rec. 709, Rec. 601 or equal weights). The weights are renormalised, so a grey source gives exactly its value. **If A is also ticked, the result is multiplied by alpha.** This is the only place alpha ever multiplies anything. |
| **Combine** | With Greyscale off and several channels ticked: Average, Minimum, Maximum or Add. Alpha takes part as plain data and never multiplies here. |
| **Invert** | `1 − value`, e.g. roughness ↔ smoothness/gloss. |
| **Fill if empty** | 0–255 value used when the slot has no image or no channel ticked. Defaults: 0 for RGB, 255 for alpha. |

Exactly one channel ticked → that channel is copied bit-exactly. Examples:

- **Extract a channel:** put a packed texture in the *Red* slot and tick only **G**. Red of the output is now the source's green.
- **Swizzle:** open one image on its own. All four slots get it, each passing its own channel straight through. Re-tick to reorder.
- **Colour image as a mask:** tick **Greyscale**. Tick **A** as well if transparent areas should count as black.

**Defaults when an image lands in an empty slot:** R, G and B ticked (exact for greyscale sources), Greyscale off, Combine = Average. The **Alpha** slot ticks only **A** when the source has real (non-opaque) alpha.

## Using it

### From Explorer
Click **Add to Explorer right-click menu** in the app, or run `install.cmd`. Then right-click any image → **JAB GameDev Tools** → **Channel Packer**:

| Menu item | Result |
|---|---|
| Open in Channel Packer | Several files fill the empty slots in name order. A single file into an empty window is spread across all four slots as a pass-through. |
| Load into Red / Green / Blue / Alpha | Puts the file in that slot. With several files selected, they spill into the following slots. |
| Open in new window | Same as *Open*, but in a fresh window. |

Everything goes into the window that's already open, so you can right-click your AO → *Load into Red*, your roughness → *Load into Green*, and so on.

Channel Packer shares the **JAB GameDev Tools** entry with the other JAB tools: whichever is installed first creates it, the rest add themselves to it, and it disappears when the last one is removed. Updating from 1.0 replaces the old top-level *Channel Packer* entry automatically.

> **Windows 11:** the classic-menu entries appear under **Show more options** (or Shift+Right-click). Putting them in the compact menu needs a packaged app identity, which a free single exe can't have.

### In the window
- Drop files on a slot card to load into that slot, or anywhere else to auto-assign.
- Click a thumbnail to browse; drag one thumbnail onto another card to **swap** slots, settings included.
- Each thumbnail shows **what that slot contributes**. The small inset is the source image.
- Preview modes: RGB, RGBA on a checkerboard, or each channel alone. The preview never affects the saved file.
- **Ctrl+S** saves again to the same file, **Ctrl+Shift+S** is Save As, **Ctrl+O** browses into the first empty slot, **F5** reloads sources.
- Sources **reload automatically** when you switch back to the window after editing them in another app.
- Different sizes are resampled per channel: Auto (area average when shrinking, Mitchell when enlarging), Nearest, Bilinear, Box, Catmull-Rom, Mitchell or Lanczos 3. Output size can be the largest or smallest source, match a slot, or a custom W×H.

### Command line
```
chpack -r ao.png -g roughness.png -b metallic.png -o orm.png
chpack -r packed.png --ch g -o green_into_red.png
chpack -g rough.png --grey --invert -a albedo.png --ch a -o out.png --format png16
chpack -r tex.png --ch b -g tex.png --ch a -b tex.png --ch r -a tex.png --ch g -o swizzled.png
chpack --info some.dds
```
Slot options (`--ch`, `--grey[=709|601|avg]`, `--combine avg|min|max|add`, `--invert`, `--fill N`) apply to the most recent `-r/-g/-b/-a`. Use `-a none --fill 128` for a constant channel. Output options: `--format png8|png16|tga`, `--alpha auto|always|never`, `--size largest|smallest|r|g|b|a|WxH`, `--filter …`. Run `chpack --help` for everything.

## Formats

**Read:** PNG (8/16-bit), TGA, JPEG, BMP, PSD (composite), GIF, HDR, PGM/PPM, PIC, and **DDS**: BC1–BC7 (including BC4/BC5/BC6H signed) plus the common uncompressed, 16-bit and float layouts. Anything else Windows can decode is picked up through the Windows Imaging Component: TIFF, JPEG XR, and WebP/HEIC/AVIF if those codecs are installed.
**Write:** PNG 8-bit, PNG 16-bit, TGA 8-bit (RGB or RGBA).

Notes: DDS reads the top mip of the first surface. Single-channel data (BC4, R8, R16…) loads as grey. Two-channel data (BC5, R8G8) lands in R and G. Signed formats are remapped from −1…1 to 0…1. Colour values are treated as plain data: no sRGB/linear conversion is ever applied, and HDR values are clamped to 0…1 on output.

## Install / uninstall

- **Portable:** just run `ChannelPacker.exe`. Use the *Add to Explorer right-click menu* button, which registers wherever the exe currently is. Settings live in `HKCU\Software\ChannelPacker`.
- **`install.cmd`** copies both exes to `%LOCALAPPDATA%\Programs\ChannelPacker`, adds the right-click menu and a Start menu shortcut, and puts `chpack` on your user PATH.
- **`uninstall.cmd`** reverses all of that.

## Building

Cross-compiles from Linux or WSL with MinGW-w64 (`sudo apt install mingw-w64`):

```
./build.sh        # build/ChannelPacker.exe, build/chpack.exe, and a native build/chpack for tests
./build.sh test   # ...then run the pixel-exact test suite (needs python3, numpy, Pillow, pypng)
```

The tests (`tests/run_tests.py`) check, among other things: colour surviving under zero alpha, channel extraction and swizzles, greyscale × alpha only when A is ticked, exact 16-bit round trips, resampling that never bleeds alpha into colour, DDS decoding and Unicode paths. They run against either build: `python3 tests/run_tests.py "wine build/chpack.exe"`.

Layout: `src/core` is portable C (loading, slot evaluation, resampling, writing), `src/gui` is the Win32 window and Explorer registration, `src/jabmenu` is the shared *JAB GameDev Tools* menu (see `src/jabmenu/CONVENTION.md`), and `src/cli` is `chpack`.

## License

MIT; see `LICENSE`. Third-party code: [stb_image / stb_image_write](https://github.com/nothings/stb) (MIT or public domain) and [bcdec](https://github.com/iOrange/bcdec) (MIT or Unlicense).
