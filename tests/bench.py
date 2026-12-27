#!/usr/bin/env python3
"""Benchmark the CLI on PNGs. Timings include process startup and file I/O."""
import argparse
import csv
import io
import statistics
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from shutil import which

from PIL import Image


def measure(args, rss, runs):
    durations, peaks = [], []
    for _ in range(runs):
        command = ["/usr/bin/time", "-f", "%M", "-o", rss, *args] if rss else args
        start = time.perf_counter()
        subprocess.run(command, check=True, timeout=600, stdout=subprocess.DEVNULL)
        durations.append((time.perf_counter() - start) * 1000)
        if rss:
            peaks.append(int(rss.read_text()))
    return round(statistics.median(durations), 2), max(peaks, default="")


def map_size(container):
    total = 0
    with container.open("rb") as f:
        magic, w, h = struct.unpack("<4sII", f.read(12))
        if magic != b"SBP3":
            raise ValueError("Expected SBP3")
        f.seek(28)
        for y in range(0, h, 512):
            for x in range(0, w, 512):
                _, mode, tiers, payload, _ = struct.unpack("<5I", f.read(20))
                total += tiers
                blocks = ((min(512, w-x)+31)//32) * ((min(512, h-y)+31)//32)
                f.seek(tiers + payload + (blocks if mode == 2 else 0), 1)
    return total


def baselines(image, source, root):
    # Use identical RGB input for every external encoder. Verify every result.
    if image.mode != "RGB":
        return
    for level in (1, 6, 9):
        png = io.BytesIO()
        image.save(png, format="PNG", compress_level=level)
        if Image.open(png).tobytes() != image.tobytes():
            raise ValueError("PNG mismatch")
        yield f"png-{level}", png.tell()
    if not which("ffmpeg"):
        print("FFmpeg unavailable, skipping external codecs", file=sys.stderr)
        return
    codecs = {"jpegls": [], "libjxl": ["-distance", "0"], "qoi": [],
              "libwebp": ["-lossless", "1"]}
    for codec, flags in codecs.items():
        cmd = ["ffmpeg", "-loglevel", "error", "-y", "-i"]
        path = root / (codec + ".bin")
        try:
            subprocess.run([*cmd, source, "-frames:v", "1", "-c:v", codec, *flags,
                            "-f", "image2", path], check=True, timeout=120)
            decoded = subprocess.check_output([*cmd, path, "-frames:v", "1", "-f", "rawvideo",
                                               "-pix_fmt", "rgb24", "-"], timeout=120)
        except subprocess.CalledProcessError:
            print(f"Skipping unavailable or failed {codec}", file=sys.stderr)
            continue
        if decoded != image.tobytes():
            raise ValueError(f"{codec} pixel mismatch")
        yield codec, path.stat().st_size


def benchmark(args, root):
    files = args.images or sorted(Path(__file__).parent.glob("*.png"))
    if not files or args.runs < 1:
        raise SystemExit("Provide PNGs and at least one run")
    out = csv.writer(sys.stdout)
    out.writerow(["image", "codec", "bytes", "bpp", "map_bytes", "encode_ms", "decode_ms",
                  "encode_peak_KiB", "decode_peak_KiB"])
    encoded, decoded = root / "out.sbps", root / "out.png"
    rss = root / "rss" if args.rss else None
    for path in files:
        with Image.open(path) as image:
            if image.mode == "P" or "transparency" in image.info:
                image = image.convert("RGBA" if "transparency" in image.info else "RGB")
            elif image.mode == "1":
                image = image.convert("L")
            def row(codec, size, *metrics):
                out.writerow([path.name, codec, size, round(8*size/(image.width*image.height), 4),
                              *metrics])
            if args.external:
                for codec, size in baselines(image, path, root):
                    row(codec, size, "", "", "", "", "")
            for mode in ("fast", "balanced", "saliency", "best"):
                threads = ["--threads", str(args.threads)]
                enc, mem = measure([args.exe, "encode", path, encoded, "--"+mode, *threads],
                                   rss, args.runs)
                dec, peak = measure([args.exe, "decode", encoded, decoded, *threads], rss, args.runs)
                with Image.open(decoded) as actual:
                    if (image.mode, image.size, image.tobytes()) != (
                            actual.mode, actual.size, actual.tobytes()):
                        raise ValueError(f"{path} {mode} mismatch")
                row(mode, encoded.stat().st_size, map_size(encoded), enc, dec, mem, peak)


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("exe")
parser.add_argument("images", type=Path, nargs="*")
parser.add_argument("--runs", type=int, default=1)
parser.add_argument("--threads", type=int, default=1)
parser.add_argument("--rss", action="store_true", help="measure peak RSS with GNU time")
parser.add_argument("--external", action="store_true", help="include Pillow and FFmpeg baselines")
with tempfile.TemporaryDirectory() as tmp:
    benchmark(parser.parse_args(), Path(tmp))
