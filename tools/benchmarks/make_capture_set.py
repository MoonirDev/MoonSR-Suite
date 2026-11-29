#!/usr/bin/env python3
"""Assemble a MoonSR capture set from SR_Compare --export-frames output.

The capture set layout is what `moonsr_bench --capture-set <dir>` expects:

    native/frame_NNNN.png     ground truth, same filenames as every variant
    input/frame_NNNN.png      low-resolution input, same filenames
    motion/frame_NNNN.bin     optional RG16F render-res motion vectors
    depth/frame_NNNN.bin      optional R32F render-res depth (near 0.1, far 1000)
    export.json               optional SR_Compare render/display metadata
    <variant>/frame_NNNN.png  upscaler output, one directory per method

SR_Compare writes a flat directory with the method encoded in the filename,
for example `frame_0007_FSR3_1.png`.  This script hard-links (or copies) the
GT/LR frames and every method into the capture-set layout.  Duplicate labels
across vendor directories must be byte-identical, or differ only by isolated
low-LSB GPU rounding (a tolerance used because Vulkan does not promise bitwise
reproducibility across separate process runs); otherwise the script fails so a
mismatched comparison cannot be scored silently.

Example:
    python tools/benchmarks/make_capture_set.py \
        --out benchmarks/output/sr_compare/captures_sponza_exp1 \
        --gt-export benchmarks/output/sr_compare/sponza_exp1_unjittered \
        --vendor-dir benchmarks/output/sr_compare/sponza_exp1_vendor_fsr \
        --vendor-dir benchmarks/output/sr_compare/sponza_exp1_vendor_xess
"""

import argparse
import hashlib
import os
import re
import shutil
import sys
from pathlib import Path

FRAME_RE = re.compile(r"^frame_(\d+)_([A-Za-z0-9_]+)\.png$")
# Duplicate PNGs from two SR_Compare passes may differ by a handful of low-LSB
# pixels (independent GPU submissions are not required to be bitwise equal).
# Anything larger is treated as a real mismatch.
MAX_DUPLICATE_CHANNEL_DELTA = 8
MAX_DUPLICATE_CHANGED_FRACTION = 5e-4


def link_or_copy(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if dst.exists():
        dst.unlink()
    try:
        os.link(src, dst)
    except OSError:
        shutil.copy2(src, dst)


def digest(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def near_duplicate_png(a: Path, b: Path) -> tuple[bool, str]:
    """Return (allowed, detail) for two same-label PNGs.

    Byte equality is checked first by the caller.  This function is only for
    the fallback comparison and deliberately allows just isolated low-LSB
    differences; missing Pillow/numpy is treated as a hard mismatch.
    """
    try:
        from PIL import Image
        import numpy as np
    except ImportError as exc:
        return False, f"pixel tolerance unavailable ({exc})"

    try:
        with Image.open(a) as ia, Image.open(b) as ib:
            if ia.size != ib.size or ia.mode != ib.mode:
                return False, f"size/mode {ia.size}/{ia.mode} vs {ib.size}/{ib.mode}"
            da = np.asarray(ia.convert("RGB"), dtype=np.int16)
            db = np.asarray(ib.convert("RGB"), dtype=np.int16)
    except Exception as exc:  # noqa: BLE001 - report the actual decoder error
        return False, f"cannot decode ({exc})"

    delta = np.abs(da - db)
    max_delta = int(delta.max())
    changed = int(np.count_nonzero(delta))
    fraction = changed / max(1, delta.size)
    allowed = (
        max_delta <= MAX_DUPLICATE_CHANNEL_DELTA
        and fraction <= MAX_DUPLICATE_CHANGED_FRACTION
    )
    return allowed, (
        f"max_delta={max_delta} changed={changed}/{delta.size} "
        f"fraction={fraction:.3g}"
    )


def collect(export: Path, prefix: str) -> dict[int, Path]:
    frames: dict[int, Path] = {}
    for path in sorted(export.glob(f"frame_*_{prefix}.png")):
        match = FRAME_RE.match(path.name)
        if not match:
            continue
        index = int(match.group(1))
        if index in frames:
            raise SystemExit(f"duplicate {prefix} frame {index} in {export}")
        frames[index] = path
    return frames


def collect_vendors(directory: Path) -> dict[str, dict[int, Path]]:
    by_label: dict[str, dict[int, Path]] = {}
    for path in sorted(directory.glob("frame_*.png")):
        match = FRAME_RE.match(path.name)
        if not match:
            continue
        label = match.group(2)
        if label in ("gt", "lr"):
            continue
        index = int(match.group(1))
        frames = by_label.setdefault(label, {})
        if index in frames:
            raise SystemExit(f"duplicate {label} frame {index} in {directory}")
        frames[index] = path
    return by_label


def collect_bin(export: Path, suffix: str) -> dict[int, Path]:
    files: dict[int, Path] = {}
    for path in sorted(export.glob(f"frame_*_{suffix}.bin")):
        match = re.match(rf"^frame_(\d+)_{re.escape(suffix)}\.bin$", path.name)
        if not match:
            continue
        index = int(match.group(1))
        if index in files:
            raise SystemExit(f"duplicate {suffix} frame {index} in {export}")
        files[index] = path
    return files


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--gt-export", required=True, type=Path)
    parser.add_argument("--vendor-dir", action="append", default=[], type=Path)
    parser.add_argument("--ignore-duplicate", action="append", default=[], metavar="LABEL",
                        help="do not require this label to match across vendor dirs "
                             "(e.g. fsr1, which the vendor runner replaces with its "
                             "unjittered reference)")
    args = parser.parse_args()
    ignored_duplicates = {label.lower() for label in args.ignore_duplicate}

    gt = collect(args.gt_export, "gt")
    lr = collect(args.gt_export, "lr")
    if not gt or not lr:
        raise SystemExit(f"{args.gt_export} must contain frame_*_gt.png and frame_*_lr.png")
    if sorted(gt) != sorted(lr):
        raise SystemExit("GT and LR frame indices differ")

    variants: dict[str, dict[int, Path]] = {}
    for directory in args.vendor_dir:
        for label, frames in collect_vendors(directory).items():
            name = label.lower()
            if name in variants:
                if sorted(variants[name]) != sorted(frames):
                    raise SystemExit(f"variant {name} has different frame sets in multiple directories")
                if name in ignored_duplicates:
                    print(f"note: ignoring cross-pass differences for {name}; "
                          "the caller supplies the authoritative copy")
                    continue
                for index, path in frames.items():
                    if digest(path) == digest(variants[name][index]):
                        continue
                    allowed, detail = near_duplicate_png(variants[name][index], path)
                    if not allowed:
                        raise SystemExit(
                            f"variant {name} frame {index} differs between "
                            f"vendor directories ({detail})"
                        )
                    print(
                        f"warning: variant {name} frame {index} has benign "
                        f"duplicate differences ({detail}); keeping the first"
                    )
                continue
            variants[name] = frames

    if not variants:
        raise SystemExit("no vendor directories supplied")

    out = args.out
    if out.exists():
        shutil.rmtree(out)

    for index in sorted(gt):
        name = f"frame_{index:04d}.png"
        link_or_copy(gt[index], out / "native" / name)
        link_or_copy(lr[index], out / "input" / name)

    # Motion vectors make motion-compensated temporal scoring possible.  They
    # are exported next to the flat SR_Compare PNGs; keep the capture set
    # self-contained so the GUI and analyzer do not need the vendor directory.
    motion = collect_bin(args.gt_export, "motion")
    if motion:
        if sorted(motion) != sorted(gt):
            missing = sorted(set(gt) - set(motion))
            extra = sorted(set(motion) - set(gt))
            raise SystemExit(f"motion frame mismatch; missing={missing} extra={extra}")
        for index, path in motion.items():
            link_or_copy(path, out / "motion" / f"frame_{index:04d}.bin")
        meta = args.gt_export / "export.json"
        if meta.is_file():
            link_or_copy(meta, out / "export.json")

    # Depth is exported alongside the motion vectors; the analyzer uses it for
    # optional depth-based disocclusion rejection in the temporal pass.
    depth = collect_bin(args.gt_export, "depth")
    if depth:
        if sorted(depth) != sorted(gt):
            missing = sorted(set(gt) - set(depth))
            extra = sorted(set(depth) - set(gt))
            raise SystemExit(f"depth frame mismatch; missing={missing} extra={extra}")
        for index, path in depth.items():
            link_or_copy(path, out / "depth" / f"frame_{index:04d}.bin")
        meta = args.gt_export / "export.json"
        if meta.is_file() and not (out / "export.json").is_file():
            link_or_copy(meta, out / "export.json")

    for variant, frames in sorted(variants.items()):
        if sorted(frames) != sorted(gt):
            missing = sorted(set(gt) - set(frames))
            extra = sorted(set(frames) - set(gt))
            raise SystemExit(f"variant {variant} frame mismatch; missing={missing} extra={extra}")
        for index, path in frames.items():
            link_or_copy(path, out / variant / f"frame_{index:04d}.png")

    print(f"capture set {out}")
    print(f"  native {len(gt)} frames, input {len(lr)} frames")
    if motion:
        print(f"  motion {len(motion)} frames + export.json")
    if depth:
        print(f"  depth {len(depth)} frames")
    for variant, frames in sorted(variants.items()):
        print(f"  {variant:<12} {len(frames)} frames")
    return 0


if __name__ == "__main__":
    sys.exit(main())
