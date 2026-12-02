#!/usr/bin/env python3
"""
Pixel-exact tests for the Channel Packer core, driven through the chpack CLI.

    python3 tests/run_tests.py build/chpack            # native build
    python3 tests/run_tests.py "wine build/chpack.exe" # Windows build under Wine

Needs: numpy, Pillow, pypng.
"""
import os, shlex, struct, subprocess, sys, tempfile
import numpy as np
from PIL import Image
import png  # pypng, for 16-bit RGBA which Pillow down-converts

CHPACK = shlex.split(sys.argv[1] if len(sys.argv) > 1 else "build/chpack")
TMP = tempfile.mkdtemp(prefix="chpack_tests_")
rng = np.random.default_rng(1234)
failures = []


def P(name):
    return os.path.join(TMP, name)


def run(*args, expect=0):
    r = subprocess.run(CHPACK + [str(a) for a in args], capture_output=True, text=True)
    if r.returncode != expect:
        raise AssertionError(f"exit {r.returncode} (wanted {expect})\n{r.stdout}\n{r.stderr}")
    return r


def save(arr, name, mode=None):
    path = P(name)
    Image.fromarray(arr, mode).save(path) if mode else Image.fromarray(arr).save(path)
    return path


def load(path):
    im = Image.open(path)
    return np.array(im), im.mode


def load16(path):
    w, h, rows, info = png.Reader(filename=path).read()
    a = np.vstack([np.array(r, dtype=np.uint16) for r in rows])
    planes = info["planes"]
    return a.reshape(h, w, planes), info["bitdepth"]


def test(fn):
    try:
        fn()
        print(f"  PASS  {fn.__name__}")
    except Exception as e:  # noqa
        print(f"  FAIL  {fn.__name__}: {e}")
        failures.append(fn.__name__)
    return fn


# --------------------------------------------------------------- fixtures
H, W = 37, 53  # odd sizes on purpose
packed = rng.integers(0, 256, (H, W, 4), dtype=np.uint8)
packed[::3, :, 3] = 0           # lots of fully transparent pixels...
packed[::3, :, 0:3] = rng.integers(1, 256, (len(range(0, H, 3)), W, 3), dtype=np.uint8)  # ...carrying colour
PACKED = save(packed, "packed.png", "RGBA")

grey = rng.integers(0, 256, (H, W), dtype=np.uint8)
GREY = save(grey, "grey.png", "L")

luma709 = np.array([0.2126, 0.7152, 0.0722])


# ------------------------------------------------------------------ tests
@test
def passthrough_keeps_colour_under_zero_alpha():
    out = P("pass.png")
    run("-r", PACKED, "--ch", "r", "-g", PACKED, "--ch", "g", "-b", PACKED, "--ch", "b", "-a", PACKED, "--ch", "a", "-o", out, "-q")
    got, mode = load(out)
    assert mode == "RGBA", mode
    assert np.array_equal(got, packed), "pixels changed"
    z = packed[..., 3] == 0
    assert z.any() and got[z][:, :3].any(), "no colour under alpha 0"


@test
def alpha_slot_defaults_to_source_alpha():
    out = P("adef.png")
    run("-r", PACKED, "--ch", "r", "-a", PACKED, "-o", out, "-q")
    got, _ = load(out)
    assert np.array_equal(got[..., 3], packed[..., 3])


@test
def extract_green_into_red():
    out = P("g2r.png")
    run("-r", PACKED, "--ch", "g", "-o", out, "-q")
    got, mode = load(out)
    assert mode == "RGB", f"alpha should be omitted, got {mode}"
    assert np.array_equal(got[..., 0], packed[..., 1])
    assert not got[..., 1:].any()


@test
def swizzle_bgra():
    out = P("swz.png")
    run("-r", PACKED, "--ch", "b", "-g", PACKED, "--ch", "a", "-b", PACKED, "--ch", "r", "-a", PACKED, "--ch", "g", "-o", out, "-q")
    got, _ = load(out)
    assert np.array_equal(got, packed[..., [2, 3, 0, 1]])


@test
def greyscale_multiplies_alpha_only_when_a_ticked():
    out1, out2 = P("gA.png"), P("gnoA.png")
    run("-r", PACKED, "--ch", "rgba", "--grey", "-o", out1, "-q")
    run("-r", PACKED, "--grey", "-o", out2, "-q")
    f = packed.astype(np.float64) / 255
    l = (f[..., :3] * luma709).sum(-1)
    want1 = np.round(l * f[..., 3] * 255)
    want2 = np.round(l * 255)
    g1, _ = load(out1); g2, _ = load(out2)
    assert np.abs(g1[..., 0].astype(int) - want1).max() <= 1, "greyscale*alpha wrong"
    assert np.abs(g2[..., 0].astype(int) - want2).max() <= 1, "greyscale without A wrong"
    z = packed[..., 3] == 0
    assert not g1[z][:, 0].any(), "alpha-0 pixels should be 0 when multiplied"
    assert g2[z][:, 0].any(), "alpha must NOT multiply when A is unticked"


@test
def greyscale_601_and_equal():
    for wname, wts in (("601", [0.299, 0.587, 0.114]), ("avg", [1 / 3, 1 / 3, 1 / 3])):
        out = P(f"g{wname}.png")
        run("-g", PACKED, f"--grey={wname}", "-o", out, "-q")
        got, _ = load(out)
        want = np.round((packed[..., :3].astype(np.float64) / 255 * wts).sum(-1) * 255)
        assert np.abs(got[..., 1].astype(int) - want).max() <= 1, wname


@test
def greyscale_single_channel_is_exact():
    out = P("g1.png")
    run("-b", PACKED, "--ch", "g", "--grey", "-o", out, "-q")
    got, _ = load(out)
    assert np.array_equal(got[..., 2], packed[..., 1])


@test
def grey_source_default_is_exact():
    out = P("gs.png")
    run("-r", GREY, "-g", GREY, "--grey", "-b", GREY, "--grey=601", "-o", out, "-q")
    got, _ = load(out)
    for c in range(3):
        assert np.array_equal(got[..., c], grey), f"channel {c}"


@test
def combine_modes():
    f = packed[..., :3].astype(np.float64)
    for mode, want in (("min", f.min(-1)), ("max", f.max(-1)), ("avg", np.round(f.mean(-1))), ("add", np.minimum(f.sum(-1), 255))):
        out = P(f"c_{mode}.png")
        run("-r", PACKED, "--combine", mode, "-o", out, "-q")
        got, _ = load(out)
        assert np.abs(got[..., 0].astype(int) - want).max() <= 1, mode


@test
def combine_with_alpha_does_not_multiply():
    out = P("cmaxa.png")
    run("-r", PACKED, "--ch", "ga", "--combine", "max", "-o", out, "-q")
    got, _ = load(out)
    assert np.array_equal(got[..., 0], np.maximum(packed[..., 1], packed[..., 3]))


@test
def invert():
    out = P("inv.png")
    run("-g", PACKED, "--ch", "r", "--invert", "-o", out, "-q")
    got, _ = load(out)
    assert np.array_equal(got[..., 1], 255 - packed[..., 0])


@test
def fills_and_alpha_modes():
    out = P("fill.png")
    run("-r", "none", "--fill", "10", "-g", GREY, "-b", "none", "--fill", "200", "-a", "none", "--fill", "128", "-o", out, "-q")
    got, mode = load(out)
    assert mode == "RGBA"
    assert (got[..., 0] == 10).all() and (got[..., 2] == 200).all() and (got[..., 3] == 128).all()
    out2 = P("fill2.png")
    run("-r", GREY, "-o", out2, "--alpha", "always", "-q")
    got2, mode2 = load(out2)
    assert mode2 == "RGBA" and (got2[..., 3] == 255).all()
    out3 = P("fill3.png")
    run("-r", GREY, "-a", PACKED, "-o", out3, "--alpha", "never", "-q")
    _, mode3 = load(out3)
    assert mode3 == "RGB"


@test
def nothing_ticked_uses_fill():
    out = P("none.png")
    run("-r", PACKED, "--ch", "none", "--fill", "77", "--invert", "-o", out, "-q")
    got, _ = load(out)
    assert (got[..., 0] == 77).all(), "fill must not be inverted"


@test
def sixteen_bit_roundtrip():
    h16 = rng.integers(0, 65536, (H, W), dtype=np.uint16)
    src = P("h16.png")
    png.from_array(h16.tolist(), "L;16").save(src)
    out = P("h16_out.png")
    run("-r", src, "-g", src, "--ch", "r", "-b", GREY, "--format", "png16", "-o", out, "-q")
    got, depth = load16(out)
    assert depth == 16 and got.shape[2] == 3, (depth, got.shape)
    assert np.array_equal(got[..., 0], h16) and np.array_equal(got[..., 1], h16)
    assert np.array_equal(got[..., 2], grey.astype(np.uint16) * 257), "8-bit -> 16-bit must be exact x257"


@test
def sixteen_bit_rgba_keeps_colour_under_zero_alpha():
    out = P("p16.png")
    run("-r", PACKED, "--ch", "r", "-g", PACKED, "--ch", "g", "-b", PACKED, "--ch", "b", "-a", PACKED, "--ch", "a", "--format", "png16", "-o", out, "-q")
    got, depth = load16(out)
    assert depth == 16 and got.shape[2] == 4
    assert np.array_equal(got, packed.astype(np.uint16) * 257)


@test
def tga_output():
    out = P("out.tga")
    run("-r", PACKED, "--ch", "r", "-g", PACKED, "--ch", "g", "-b", PACKED, "--ch", "b", "-a", PACKED, "--ch", "a", "-o", out, "-q")
    got, mode = load(out)
    assert mode == "RGBA" and np.array_equal(got, packed)


@test
def tga_input():
    src = P("in.tga")
    Image.fromarray(packed, "RGBA").save(src)
    out = P("tga_in.png")
    run("-r", src, "--ch", "a", "-o", out, "-q")
    got, _ = load(out)
    assert np.array_equal(got[..., 0], packed[..., 3])


@test
def resize_box_and_nearest():
    chk = np.zeros((8, 8), np.uint8)
    chk[::2, ::2] = 255; chk[1::2, 1::2] = 255
    big = save(chk, "chk8.png", "L")
    small = save(np.full((2, 2), 100, np.uint8), "s2.png", "L")
    out = P("rs.png")
    run("-r", big, "-g", small, "--size", "2x2", "--filter", "box", "-o", out, "-q")
    got, _ = load(out)
    assert got.shape[:2] == (2, 2)
    assert (np.abs(got[..., 0].astype(int) - 128) <= 1).all(), got[..., 0]
    assert (got[..., 1] == 100).all()
    out2 = P("rs2.png")
    run("-r", small, "-g", big, "--filter", "nearest", "-o", out2, "-q")  # largest -> 8x8
    got2, _ = load(out2)
    assert got2.shape[:2] == (8, 8) and (got2[..., 0] == 100).all() and np.array_equal(got2[..., 1], chk)
    out3 = P("rs3.png")
    run("-r", small, "-g", big, "--size", "smallest", "-o", out3, "-q")
    assert load(out3)[0].shape[:2] == (2, 2)
    out4 = P("rs4.png")
    run("-r", small, "-g", big, "--size", "r", "-o", out4, "-q")
    assert load(out4)[0].shape[:2] == (2, 2)


@test
def resize_filters_preserve_constant_and_range():
    const = save(np.full((13, 9), 173, np.uint8), "const.png", "L")
    for f in ("auto", "bilinear", "box", "catmull", "mitchell", "lanczos"):
        for size in ("40x31", "5x4"):
            out = P(f"f_{f}_{size}.png")
            run("-r", const, "--size", size, "--filter", f, "-o", out, "-q")
            got, _ = load(out)
            assert (got[..., 0] == 173).all(), (f, size, np.unique(got[..., 0]))


@test
def resize_does_not_bleed_alpha_into_colour():
    # half the pixels transparent-with-red, half opaque-with-red: red must stay 255 after resize
    src = np.zeros((16, 16, 4), np.uint8)
    src[..., 0] = 255
    src[:, :8, 3] = 0
    src[:, 8:, 3] = 255
    p = save(src, "bleed.png", "RGBA")
    out = P("bleed_out.png")
    run("-r", p, "--ch", "r", "-a", p, "--ch", "a", "--size", "5x5", "--filter", "mitchell", "-o", out, "-q")
    got, _ = load(out)
    assert (got[..., 0] == 255).all(), "colour was weighted by alpha during resampling"


@test
def same_file_in_every_slot_and_unicode_path():
    upath = P("tëxture_ñame_日本.png")
    Image.fromarray(packed, "RGBA").save(upath)
    out = P("ünicode_out.png")
    run("-r", upath, "--ch", "a", "-g", upath, "--ch", "b", "-b", upath, "--ch", "g", "-a", upath, "--ch", "r", "-o", out, "-q")
    got, _ = load(out)
    assert np.array_equal(got, packed[..., [3, 2, 1, 0]])


@test
def errors_are_reported():
    run("-r", P("does_not_exist.png"), "-o", P("x.png"), expect=2)
    run("-o", P("x.png"), expect=1)
    run("-r", GREY, "--format", "png16", "-o", P("x.tga"), expect=1)
    bad = P("bad.png")
    open(bad, "wb").write(b"not an image at all")
    run("-r", bad, "-o", P("x.png"), expect=2)


# ------------------------------------------------------------------- DDS
def dds_header(w, h, pf_flags, fourcc=b"\0\0\0\0", bits=0, masks=(0, 0, 0, 0), dx10=None):
    hdr = struct.pack("<4sIIIIIII44x", b"DDS ", 124, 0x1007, h, w, 0, 0, 1)
    pf = struct.pack("<II4sIIIII", 32, pf_flags, fourcc, bits, *masks)
    caps = struct.pack("<IIII4x", 0x1000, 0, 0, 0)
    out = hdr + pf + caps
    assert len(out) == 128
    if dx10 is not None:
        out += struct.pack("<IIIII", dx10, 3, 0, 1, 0)
    return out


@test
def dds_uncompressed_variants():
    # legacy BGRA8 masks
    p1 = P("bgra.dds")
    open(p1, "wb").write(dds_header(W, H, 0x41, bits=32, masks=(0xFF0000, 0xFF00, 0xFF, 0xFF000000)) + packed[..., [2, 1, 0, 3]].tobytes())
    # DX10 R8G8B8A8
    p2 = P("rgba_dx10.dds")
    open(p2, "wb").write(dds_header(W, H, 0x4, fourcc=b"DX10", dx10=28) + packed.tobytes())
    for p in (p1, p2):
        out = P(os.path.basename(p) + ".png")
        run("-r", p, "--ch", "r", "-g", p, "--ch", "g", "-b", p, "--ch", "b", "-a", p, "--ch", "a", "-o", out, "-q")
        got, _ = load(out)
        assert np.array_equal(got, packed), p
    # R16 UNORM (DX10 56) replicated as grey, 16-bit exact
    h16 = rng.integers(0, 65536, (H, W), dtype=np.uint16)
    p3 = P("r16.dds")
    open(p3, "wb").write(dds_header(W, H, 0x4, fourcc=b"DX10", dx10=56) + h16.astype("<u2").tobytes())
    out = P("r16.png")
    run("-g", p3, "--format", "png16", "-o", out, "-q")  # default rgb average of replicated grey == value
    got, _ = load16(out)
    assert np.array_equal(got[..., 1], h16)


@test
def dds_block_compressed():
    # BC1: c0 = pure red (0xF800), c1 = pure blue (0x001F); indices: row0 all 0, row1 all 1, row2 all 2, row3 all 3
    blk = struct.pack("<HHI", 0xF800, 0x001F, 0b11111111101010100101010100000000)
    p = P("bc1.dds")
    open(p, "wb").write(dds_header(4, 4, 0x4, fourcc=b"DXT1") + blk)
    out = P("bc1.png")
    run("-r", p, "--ch", "r", "-b", p, "--ch", "b", "-o", out, "-q")
    got, _ = load(out)
    assert list(got[:, 0, 0]) == [255, 0, 170, 85], got[:, 0, 0]
    assert list(got[:, 0, 2]) == [0, 255, 85, 170], got[:, 0, 2]
    # BC4: endpoints 255 and 0 (8-value mode), all indices 0 -> 255 everywhere
    blk4 = bytes([255, 0]) + bytes(6)
    p4 = P("bc4.dds")
    open(p4, "wb").write(dds_header(4, 4, 0x4, fourcc=b"ATI1") + blk4)
    out4 = P("bc4.png")
    run("-g", p4, "-o", out4, "-q")
    got4, _ = load(out4)
    assert (got4[..., 1] == 255).all()


@test
def info_command():
    r = run("--info", PACKED, GREY)
    assert "RGBA" in r.stdout and "alpha used" in r.stdout and "Grey" in r.stdout, r.stdout


print(f"\n{len(failures)} failure(s)" if failures else "\nAll tests passed.")
sys.exit(1 if failures else 0)
