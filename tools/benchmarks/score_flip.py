#!/usr/bin/env python3
"""Score a capture set with the official NVIDIA FLIP metric.

FLIP is the perceptual metric released by NVIDIA Research (`flip-evaluator`,
BSD-3-Clause).  The capture set is the same layout used by `moonsr_bench
--capture-set`:

    native/frame_NNNN.png     reference
    <variant>/frame_NNNN.png  test image

The script writes per-frame and summary CSVs under `<repo>/benchmarks/output/results`
and, when `--psnr-summary` is given, joins the mean PSNR/SSIM/flicker values from
the corresponding `capture_set_<tag>_summary.csv` into one comparison table.

Example:
    python -m pip install flip-evaluator
    python tools/benchmarks/score_flip.py \
        --capture-set benchmarks/output/sr_compare/captures_sponza_exp1 \
        --tag sr_compare_sponza_exp1
"""

import argparse
import csv
import math
import sys
from pathlib import Path

import numpy as np

try:
    import flip_evaluator as flip
except ImportError:
    raise SystemExit("flip-evaluator is required: python -m pip install flip-evaluator")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture-set", required=True, type=Path)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--results", type=Path, default=None)
    parser.add_argument("--ppd", type=float, default=67.0,
                        help="assumed pixels per degree of visual angle (default 67)")
    parser.add_argument("--psnr-summary", action="store_true",
                        help="join capture_set_<tag>_summary.csv into a combined comparison CSV")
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

    parameters = {"ppd": args.ppd}
    rows = []
    summary = []
    for variant in variants:
        frame_scores = []
        for frame in frames:
            test = args.capture_set / variant / frame.name
            if not test.exists():
                raise SystemExit(f"missing {test}")
            error_map, mean_error, used = flip.evaluate(
                str(frame), str(test), "LDR", applyMagma=False, parameters=parameters)
            frame_scores.append(mean_error)
            rows.append({
                "frame": frame.name,
                "variant": variant,
                "flip_mean": f"{mean_error:.6f}",
                "flip_max": f"{float(np.max(error_map)):.6f}",
            })
        values = np.asarray(frame_scores, dtype=np.float64)
        summary.append({
            "variant": variant,
            "frames": len(values),
            "flip_mean": f"{float(np.mean(values)):.6f}",
            "flip_median": f"{float(np.median(values)):.6f}",
            "flip_p95": f"{float(np.percentile(values, 95)):.6f}",
            "flip_max": f"{float(np.max(values)):.6f}",
        })
        print(f"{variant:<12} frames {len(values):4d}  FLIP mean {np.mean(values):.6f}  "
              f"p95 {np.percentile(values, 95):.6f}  max {np.max(values):.6f}")

    frame_csv = results / f"flip_frames_{args.tag}.csv"
    summary_csv = results / f"flip_summary_{args.tag}.csv"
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
        by_variant = {row["variant"]: row for row in summary}
        combined = []
        with psnr_csv.open(newline="", encoding="utf-8") as handle:
            for row in csv.DictReader(handle):
                flip_row = by_variant.get(row["variant"])
                if not flip_row:
                    continue
                combined.append({
                    "capture_set": row.get("capture_set", ""),
                    "variant": row["variant"],
                    "frames": row["frames"],
                    "psnr_luma_db_mean": row["psnr_luma_db_mean"],
                    "ssim_mean": row["ssim_mean"],
                    "flicker_mean": row["flicker_mean"],
                    "flip_mean": flip_row["flip_mean"],
                    "flip_p95": flip_row["flip_p95"],
                })
        combined_csv = results / f"comparison_{args.tag}.csv"
        with combined_csv.open("w", newline="", encoding="utf-8") as handle:
            writer = csv.DictWriter(handle, fieldnames=list(combined[0]))
            writer.writeheader()
            writer.writerows(combined)
        print(f"wrote {combined_csv}")
        print(f"\n{'variant':<12} {'PSNR':>8} {'SSIM':>8} {'flicker':>8} {'FLIP':>8}")
        for row in combined:
            print(f"{row['variant']:<12} {float(row['psnr_luma_db_mean']):8.3f} "
                  f"{float(row['ssim_mean']):8.5f} {float(row['flicker_mean']):8.3f} "
                  f"{float(row['flip_mean']):8.5f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
