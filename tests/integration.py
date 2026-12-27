"""Exercise the installed CLI with independent pixel checks and isolated files."""
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

import numpy as np
from PIL import Image

exe = Path(sys.argv[1]).resolve()
fixtures = Path(__file__).parent / "fixtures"


def run(*args, status=0):
    p = subprocess.run([exe, *args], capture_output=True, timeout=60)
    if p.returncode != status:
        raise AssertionError((args, p.returncode, p.stdout, p.stderr))
    return p.stdout


def compare(a, b):
    with Image.open(a) as x, Image.open(b) as y:
        if x.mode == "P" or "transparency" in x.info:
            x = x.convert("RGBA")
        assert x.size == y.size and x.mode == y.mode and x.tobytes() == y.tobytes(), (a, b)


def test(root):
    src = root / "a b 'photo;$.png"
    enc, dst = root / "test.sbps", root / "out.png"
    rng = np.random.default_rng(443)
    pixels = rng.integers(0, 256, (47, 65, 4), dtype=np.uint8)
    gray = Image.fromarray(pixels[:, :, 0])
    rgb = Image.fromarray(pixels[:, :, :3])
    palette = rgb.quantize()
    palette.info["transparency"] = 1
    transparent = rgb.copy()
    transparent.info["transparency"] = (0, 0, 0)
    images = [gray, rgb, palette, transparent, Image.fromarray(pixels),
              Image.fromarray(pixels[:, :, :2]), Image.new("RGB", (1, 1)),
              Image.fromarray(rng.integers(0, 65536, (45, 56), dtype=np.uint16))]
    for image in images:
        image.save(src)
        before = src.read_bytes()
        run("encode", src, enc, "--verify")
        run("decode", enc, dst)
        compare(src, dst)
        assert src.read_bytes() == before

    # Pillow truncates RGB16 to RGB8. Check all 16-bit lanes directly
    # on a one-pixel tile that always selects raw storage.
    def chunk(name, payload):
        return (struct.pack(">I", len(payload)) + name + payload
                + struct.pack(">I", zlib.crc32(name + payload)))

    for channels, color in enumerate((0, 4, 2, 6), 1):
        raw = bytes(range(1, 2 * channels + 1))
        header = struct.pack(">IIBBBBB", 1, 1, 16, color, 0, 0, 0)
        src.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
                        + chunk(b"IDAT", zlib.compress(b"\0" + raw)) + chunk(b"IEND", b""))
        run("encode", src, enc)
        assert enc.read_bytes()[16:18] == bytes([channels, 16])
        assert enc.read_bytes()[48:] == raw
        run("decode", enc, dst)
        run("encode", dst, enc)
        assert enc.read_bytes()[48:] == raw
    src.write_bytes(src.read_bytes()[:36])
    run("encode", src, enc, status=2)

    # Read reference files from both legacy encoders and the current profile.
    y, x = np.mgrid[:256, :320]
    ramp = np.stack([x*255//319, y*255//255, (x+y)*255//574], -1).astype("uint8")
    for name in ("gradient-v2", "gradient-tiered-v2", "gradient-v3"):
        run("decode", fixtures / (name + ".sbps"), dst)
        assert np.array_equal(np.asarray(Image.open(dst)), ramp)
    run("encode", dst, enc)
    assert enc.read_bytes() == (fixtures / "gradient-v3.sbps").read_bytes()
    data = rgb.tobytes()
    enc.write_bytes(struct.pack("<4sIII", b"SBPR", *rgb.size, zlib.crc32(data)) + data)
    run("decode", enc, dst)
    assert Image.open(dst).tobytes() == data

    Image.fromarray(ramp).resize((535, 260)).save(src)
    original = src.read_bytes()
    sizes = []
    for mode in ["--fast", "--balanced", "--saliency", "--best"]:
        run("encode", src, enc, mode, "--threads", "2", "--verify")
        sizes.append(enc.stat().st_size)
        run("decode", enc, dst, "--threads", "2")
        compare(src, dst)
    assert sizes[1] <= sizes[0] and sizes[-1] == min(sizes)
    previous = enc.read_bytes()
    run("encode", src, enc, "--best", "--stats")
    assert previous == enc.read_bytes()
    run("roundtrip", src, "--best")
    run("encode", src, enc, root / "debug", "--progressive", "--saliency", "--verify")
    assert len(list((root / "debug").glob("*.png"))) == 4
    progressive = enc.read_bytes()
    run("preview", enc, dst, "1")
    first = np.asarray(Image.open(dst))
    assert first.shape == (260, 535, 3)
    tile = struct.unpack_from("<I", progressive, 28 + 34*17*3)[0]
    x0, y0 = tile % 5 * 128, tile // 5 * 128
    box = np.s_[y0:y0+128, x0:x0+128]
    assert np.array_equal(first[box], np.asarray(Image.open(src))[box])
    run("preview", enc, dst, "15")
    compare(src, dst)
    # The base layer can be viewed before any of the tile data arrives.
    prefix = 28 + ((535+15)//16)*((260+15)//16)*3
    enc.write_bytes(progressive[:prefix])
    run("preview", enc, dst)
    run("preview", enc, dst, "1", status=2)

    old = dst.read_bytes()
    for corrupt in (b"", b"garbage", previous[:12], previous[:len(previous)//2],
                    previous + b"extra", progressive[:prefix], previous[:-1]):
        enc.write_bytes(corrupt)
        run("decode", enc, dst, status=2)
        assert dst.read_bytes() == old
    for pos in (4, 12, 16, 18, 28, 32, 40, 44, len(previous)//2):
        bad = bytearray(previous)
        bad[pos] ^= 255
        enc.write_bytes(bad)
        run("decode", enc, dst, status=2)
        assert dst.read_bytes() == old
    for offset, value in ((4, 0), (8, 65536), (16, 5), (17, 12), (18, 2), (19, 2)):
        bad = bytearray(previous)
        struct.pack_into("<I" if offset < 16 else "B", bad, offset, value)
        struct.pack_into("<I", bad, 24, zlib.crc32(bad[:24]))
        enc.write_bytes(bad)
        run("decode", enc, dst, status=2)
        assert dst.read_bytes() == old
    run("encode", src, src, status=2)
    link = root / "alias"
    link.hardlink_to(src)
    run("encode", src, link, status=2)
    assert src.read_bytes() == original
    run("encode", root / "missing", dst, status=2)
    run("encode", enc, dst, status=2)
    assert dst.read_bytes() == old
    run("decode", enc, enc, status=2)
    run("encode", src, enc, "--threads", "0", status=2)
    run("roundtrip", src, "--bad", status=1)
    run(status=1)

    if "--photos" in sys.argv:
        for fmt in ("JPEG", "WEBP"):
            rgb.save(src, format=fmt, lossless=True)
            before = src.read_bytes()
            run("encode", src, enc, "--verify")
            run("decode", enc, dst)
            assert Image.open(dst).size == rgb.size and before == src.read_bytes()
            if fmt == "WEBP":
                assert Image.open(dst).convert("RGB").tobytes() == rgb.tobytes()


with tempfile.TemporaryDirectory() as directory:
    test(Path(directory))
print("Integration checks passed")
