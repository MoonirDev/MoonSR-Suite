#!/usr/bin/env python3
"""Score a capture set with LPIPS (AlexNet, linear calibration).

LPIPS is evaluated on 256x256 resized RGB frames, the common protocol for
full-image comparison.  Both the reference and the test image use the same
resize, and the score is reported per frame and as a mean.  Lower is better.

Dependencies:
    python -m pip install torch torchvision --index-url https://download.pytorch.org/whl/cpu
    python -m pip install lpips

Example:
    python tools/benchmarks/score_lpips.py \
        --capture-set benchmarks/output/sr_compare/captures_sponza_exp1 \
        --tag sr_compare_sponza_exp1 --psnr-summary
"""

import argparse
import csv
import sys
from pathlib import Path

import numpy as np
from PIL import Image

try:
    import torch
    import lpips
except ImportError as error:
    raise SystemExit(
        "LPIPS needs torch and lpips: "
        "python -m pip install torch torchvision --index-url https://download.pytorch.org/whl/cpu; "
        "python -m pip install lpips") from error


def require_local_weights() -> None:
    """MoonSR never goes online, and torchvision would download missing AlexNet weights, so stop instead."""
    weights = Path(torch.hub.get_dir()) / "checkpoints" / "alexnet-owt-7be5be79.pth"
    if not weights.is_file():
        raise SystemExit(f"LPIPS needs AlexNet weights that you add yourself: {weights} was not found.")


def load(path: Path, size: int) -> torch.Tensor:
    with Image.open(path) as image:
        rgb = image.convert("RGB").resize((size, size), Image.Resampling.BILINEAR)
    array = np.asarray(rgb, dtype=np.float32) / 255.0
    tensor = torch.from_numpy(array).permute(2, 0, 1) * 2.0 - 1.0
    return tensor


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture-set", required=True, type=Path)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--results", type=Path, default=None)
    parser.add_argument("--size", type=int, default=256)
    parser.add_argument("--batch", type=int, default=8)
    parser.add_argument("--psnr-summary", action="store_true",
                        help="join PSNR/SSIM, FLIP, MS-SSIM and LPIPS into one comparison CSV")
    args = parser.parse_args()

    root = Path(__file__).resolve().parents[2]
    results = args.results or (root / "benchmarks" / "output" / "results")
    results.mkdir(parents=True, exist_ok=True)

    native = args.capture_set / "native"
    frames = sorted(native.glob("*.png"))
    if not frames:
        raise SystemExit(f"no native PNGs in {native}")
    variants = sorted(
        entry.name for entry in args.capture_set.iterdir()
        if entry.is_dir() and entry.name not in ("native", "input") and any(entry.glob("*.png")))
    if not variants:
        raise SystemExit(f"no variant PNG directories in {args.capture_set}")

    require_local_weights()
    model = lpips.LPIPS(net="alex", verbose=False)
    model.eval()
    rows = []
    summary = []
    with torch.no_grad():
        for variant in variants:
            scores = []
            for start in range(0, len(frames), args.batch):
                batch = frames[start:start + args.batch]
                refs = torch.stack([load(frame, args.size) for frame in batch])
                tests = torch.stack([load(args.capture_set / variant / frame.name, args.size)
                                     for frame in batch])
                values = model(refs, tests).reshape(-1).tolist()
                scores.extend(float(value) for value in values)
                for frame, value in zip(batch, values):
                    rows.append({"frame": frame.name, "variant": variant,
                                 "lpips": f"{float(value):.6f}"})
            values = np.asarray(scores, dtype=np.float64)
            summary.append({
                "variant": variant,
                "frames": len(values),
                "lpips_mean": f"{float(np.mean(values)):.6f}",
                "lpips_median": f"{float(np.median(values)):.6f}",
                "lpips_p95": f"{float(np.percentile(values, 95)):.6f}",
                "lpips_max": f"{float(np.max(values)):.6f}",
            })
            print(f"{variant:<12} frames {len(values):4d}  LPIPS mean {np.mean(values):.6f}  "
                  f"p95 {np.percentile(values, 95):.6f}  max {np.max(values):.6f}")

    frame_csv = results / f"lpips_frames_{args.tag}.csv"
    summary_csv = results / f"lpips_summary_{args.tag}.csv"
    for path, data in ((frame_csv, rows), (summary_csv, summary)):
        with path.open("w", newline="", encoding="utf-8") as handle:
            writer = csv.DictWriter(handle, fieldnames=list(data[0]))
            writer.writeheader()
            writer.writerows(data)
    print(f"wrote {frame_csv}")
    print(f"wrote {summary_csv}")

    if args.psnr_summary:
        psnr_csv = results / f"capture_set_{args.tag}_summary.csv"
        if not psnr_csv.exists():
            raise SystemExit(f"missing {psnr_csv}; run moonsr_bench --capture-set first")
        extra = {}
        for name, key in (("flip_summary", "flip_mean"), ("msssim_summary", "msssim_mean")):
            path = results / f"{name}_{args.tag}.csv"
            if path.exists():
                with path.open(newline="", encoding="utf-8") as handle:
                    for row in csv.DictReader(handle):
                        extra.setdefault(row["variant"], {})[key] = row[key]
        lpips_by_variant = {row["variant"]: row for row in summary}
        combined = []
        with psnr_csv.open(newline="", encoding="utf-8") as handle:
            for row in csv.DictReader(handle):
                if row["variant"] not in lpips_by_variant:
                    continue
                values = extra.get(row["variant"], {})
                combined.append({
                    "capture_set": row.get("capture_set", ""),
                    "variant": row["variant"],
                    "frames": row["frames"],
                    "psnr_luma_db_mean": row["psnr_luma_db_mean"],
                    "ssim_mean": row["ssim_mean"],
                    "flicker_mean": row["flicker_mean"],
                    "flip_mean": values.get("flip_mean", "nan"),
                    "msssim_mean": values.get("msssim_mean", "nan"),
                    "lpips_mean": lpips_by_variant[row["variant"]]["lpips_mean"],
                })
        combined_csv = results / f"comparison_{args.tag}.csv"
        with combined_csv.open("w", newline="", encoding="utf-8") as handle:
            writer = csv.DictWriter(handle, fieldnames=list(combined[0]))
            writer.writeheader()
            writer.writerows(combined)
        print(f"wrote {combined_csv}")
        print(f"\n{'variant':<12} {'PSNR':>8} {'SSIM':>8} {'FLIP':>8} {'MS-SSIM':>9} {'LPIPS':>8}")
        for row in combined:
            print(f"{row['variant']:<12} {float(row['psnr_luma_db_mean']):8.3f} "
                  f"{float(row['ssim_mean']):8.5f} {float(row['flip_mean']):8.5f} "
                  f"{float(row['msssim_mean']):9.6f} {float(row['lpips_mean']):8.5f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
