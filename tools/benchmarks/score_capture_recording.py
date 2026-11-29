#!/usr/bin/env python3
"""Turn a MoonSR diagnostic recording into a scored capture set.

MoonSR's production path (Windows Graphics Capture -> upscaler -> present) can
record paired `in_NNNN.png` / `out_NNNN_real.png` frames.  This script maps each
captured input to the reference low-resolution frame that was on screen, then
builds the capture-set layout consumed by `moonsr_bench --capture-set`:

    native/frame_NNNN.png   reference ground truth for that input
    input/frame_NNNN.png    the actual captured input
    moonsr/frame_NNNN.png   the actual presented output

The mapping is by content, not by timing, so dropped or repeated capture frames
do not shift the comparison.  Output PSNR is computed later by the same metric
code used for the vendor frame exports.

Example:
    python tools/benchmarks/score_capture_recording.py \
        --recording benchmarks/output/moonsr_capture/boxes_720p \
        --reference-input benchmarks/output/sr_compare/captures_boxes_exp1/input \
        --reference-native benchmarks/output/sr_compare/captures_boxes_exp1/native \
        --out benchmarks/output/sr_compare/captures_boxes_capture
"""

import argparse
import csv
import math
import os
import shutil
import sys
from pathlib import Path

import numpy as np
from PIL import Image


def link_or_copy(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists():
        dst.unlink()
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def psnr_rgb(a: np.ndarray, b: np.ndarray) -> float:
    mse = float(np.mean((a.astype(np.float64) - b.astype(np.float64)) ** 2))
    return 99.0 if mse <= 0.0 else 10.0 * math.log10((255.0 * 255.0) / mse)


def thumb(path: Path, size=(160, 90)) -> np.ndarray:
    with Image.open(path) as image:
        return np.asarray(image.convert("L").resize(size, Image.BILINEAR), dtype=np.float32)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--recording", required=True, type=Path)
    parser.add_argument("--reference-input", required=True, type=Path)
    parser.add_argument("--reference-native", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--min-match-db", type=float, default=20.0)
    parser.add_argument("--skip-below-db", type=float, default=30.0,
                        help="drop frames whose input does not cleanly match a reference frame (default 30 dB)")
    args = parser.parse_args()

    reference = sorted(args.reference_input.glob("*.png"))
    native = sorted(args.reference_native.glob("*.png"))
    if not reference or len(reference) != len(native):
        raise SystemExit("reference input/native directories must be non-empty and have the same count")
    reference_thumbs = [thumb(path) for path in reference]

    recorded = []
    for input_path in sorted(args.recording.glob("in_*.png")):
        suffix = input_path.stem.split("_", 1)[1]
        out_path = args.recording / f"out_{suffix}_real.png"
        if not out_path.exists():
            continue
        recorded.append((suffix, input_path, out_path))
    if not recorded:
        raise SystemExit(f"no paired in_/out_*_real.png frames in {args.recording}")

    if args.out.exists():
        shutil.rmtree(args.out)

    rows = []
    skipped = 0
    with Image.open(recorded[0][1]) as first:
        input_size = first.size
    with Image.open(recorded[0][2]) as first:
        output_size = first.size
    with Image.open(native[0]) as first:
        native_size = first.size
    if output_size != native_size:
        raise SystemExit(f"output size {output_size} does not match native {native_size}")

    for suffix, input_path, out_path in recorded:
        image = Image.open(input_path).convert("RGB")
        if image.size != input_size:
            raise SystemExit(f"{input_path} changed size")
        captured = np.asarray(image, dtype=np.uint8)
        captured_thumb = thumb(input_path)

        candidates = sorted(
            range(len(reference)),
            key=lambda i: float(np.mean((reference_thumbs[i] - captured_thumb) ** 2)))[:4]
        scores = []
        for index in candidates:
            reference_pixels = np.asarray(Image.open(reference[index]).convert("RGB"), dtype=np.uint8)
            scores.append((psnr_rgb(captured, reference_pixels), index))
        match_psnr, best = max(scores)
        if match_psnr < args.skip_below_db:
            print(f"skip: {input_path.name} best match {reference[best].name} is only {match_psnr:.2f} dB")
            skipped += 1
            continue

        stem = f"frame_{int(suffix):04d}.png"
        link_or_copy(native[best], args.out / "native" / stem)
        link_or_copy(input_path, args.out / "input" / stem)
        link_or_copy(out_path, args.out / "moonsr" / stem)
        for side in ("motion", "depth"):
            source = args.reference_input.parent / side / f"frame_{best:04d}.bin"
            if source.is_file():
                link_or_copy(source, args.out / side / f"frame_{int(suffix):04d}.bin")
        rows.append({
            "recording_frame": int(suffix),
            "source_frame": best,
            "match_psnr": f"{match_psnr:.3f}",
            "input": input_path.name,
            "output": out_path.name,
        })
        if match_psnr < args.min_match_db:
            print(f"warning: {input_path.name} best match {reference[best].name} is only {match_psnr:.2f} dB")

    if not rows:
        raise SystemExit("no recorded frame matched a reference frame")
    export = args.reference_input.parent / "export.json"
    if export.is_file():
        link_or_copy(export, args.out / "export.json")
    with (args.out / "mapping.csv").open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)

    matches = [float(row["match_psnr"]) for row in rows]
    used = sorted({int(row["source_frame"]) for row in rows})
    print(f"capture set {args.out}")
    print(f"  {len(rows)} scored frames ({skipped} skipped), {len(used)}/{len(reference)} source frames used")
    print(f"  input {input_size[0]}x{input_size[1]}, output {output_size[0]}x{output_size[1]}")
    print(f"  input match PSNR min {min(matches):.2f} mean {sum(matches)/len(matches):.2f} dB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
