#!/usr/bin/env python3
"""Compare a baseline MoonSR capture-set column with its Category B depth variant.

Each scene is expected to have two comparison CSVs from `run_moonsr_offline.ps1`:

    comparison_sr_compare_<scene>_exp1.csv         baseline (moonsr)
    comparison_sr_compare_<scene>_exp1<suffix>.csv variant (default moonsr_depth)

The script prints per-scene deltas and writes a combined CSV.  It does not
invent a metric: every value comes from the same scorer that produced the
baseline table.

Example:
    python tools/benchmarks/compare_depth_variant.py \
        --scenes ui,lab,bistro_interior,forest
"""

import argparse
import csv
import sys
from pathlib import Path

METRICS = ("psnr_luma_db_mean", "ssim_mean", "flip_mean", "msssim_mean", "lpips_mean")


def read_rows(path: Path) -> dict[str, dict[str, str]]:
    with path.open(newline="", encoding="utf-8") as handle:
        return {row["variant"]: row for row in csv.DictReader(handle)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--scenes", default="ui,lab,bistro_interior,forest")
    parser.add_argument("--baseline", default="moonsr")
    parser.add_argument("--variant", default="moonsr_depth")
    parser.add_argument("--suffix", default="_depth",
                        help="comparison CSV suffix for the variant, e.g. _depth or _hf")
    parser.add_argument("--results", type=Path, default=None)
    parser.add_argument("--out", type=Path, default=None)
    args = parser.parse_args()

    root = Path(__file__).resolve().parents[2]
    results = args.results or (root / "benchmarks" / "output" / "results")
    out = args.out or (results / "depth_gate_comparison.csv")

    rows = []
    missing = []
    for scene in [s.strip() for s in args.scenes.split(",") if s.strip()]:
        base_path = results / f"comparison_sr_compare_{scene}_exp1.csv"
        depth_path = results / f"comparison_sr_compare_{scene}_exp1{args.suffix}.csv"
        if not base_path.is_file() or not depth_path.is_file():
            missing.append(scene)
            continue
        base = read_rows(base_path)
        depth = read_rows(depth_path)
        if args.baseline not in base or args.variant not in depth:
            missing.append(scene)
            continue
        entry = {"scene": scene}
        for metric in METRICS:
            b = float(base[args.baseline][metric])
            d = float(depth[args.variant][metric])
            entry[metric] = f"{b:.6f}"
            entry[f"{metric}_variant"] = f"{d:.6f}"
            entry[f"{metric}_delta"] = f"{d - b:+.6f}"
        rows.append(entry)

    if not rows:
        print("no paired baseline/depth comparison CSVs found", file=sys.stderr)
        return 1

    with out.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)

    print(f"{'scene':<18} {'PSNR base':>10} {'PSNR var':>11} {'dPSNR':>8} "
          f"{'dSSIM':>9} {'dFLIP':>9} {'dMS-SSIM':>9} {'dLPIPS':>9}")
    for row in rows:
        print(f"{row['scene']:<18} {float(row['psnr_luma_db_mean']):10.4f} "
              f"{float(row['psnr_luma_db_mean_variant']):11.4f} "
              f"{float(row['psnr_luma_db_mean_delta']):+8.4f} "
              f"{float(row['ssim_mean_delta']):+9.6f} "
              f"{float(row['flip_mean_delta']):+9.6f} "
              f"{float(row['msssim_mean_delta']):+9.6f} "
              f"{float(row['lpips_mean_delta']):+9.6f}")
    if missing:
        print(f"missing or incomplete: {', '.join(missing)}", file=sys.stderr)
    print(f"wrote {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
