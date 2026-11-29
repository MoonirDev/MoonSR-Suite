#!/usr/bin/env python3
"""Source-balance a production-capture result for comparison with one-frame-per-source runs.

A WGC capture run does not necessarily record every source frame the same number of times:
latest-wins and the ping-pong player produce a different sample count per source frame.  The
vendor exports contain exactly one frame per source.  This script joins the capture-set per-frame
scores with `mapping.csv`, averages each source frame's repeats first, and then averages the 24
source means.  That removes the sampling bias from the capture result.

Example:
    python tools/benchmarks/source_balanced_capture.py \
        --capture-set benchmarks/output/sr_compare/captures_boxes_capture \
        --tag sr_compare_boxes_capture
"""

import argparse
import csv
import sys
from collections import defaultdict
from pathlib import Path


def frame_number(name: str) -> int:
    return int(Path(name).stem.split("_")[1])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture-set", required=True, type=Path)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--results", type=Path, default=None)
    args = parser.parse_args()

    root = Path(__file__).resolve().parents[2]
    results = args.results or (root / "benchmarks" / "output" / "results")

    mapping = {}
    with (args.capture_set / "mapping.csv").open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            mapping[int(row["recording_frame"])] = int(row["source_frame"])
    if not mapping:
        raise SystemExit("mapping.csv is empty")

    psnr_rows = defaultdict(dict)
    with (results / f"capture_set_{args.tag}.csv").open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            recording = frame_number(row["frame"])
            if recording not in mapping:
                continue
            psnr_rows[row["variant"]][recording] = (
                float(row["psnr_luma_db"]), float(row["ssim"]), row["flicker"])

    flip_rows = defaultdict(dict)
    flip_csv = results / f"flip_frames_{args.tag}.csv"
    if flip_csv.exists():
        with flip_csv.open(newline="", encoding="utf-8") as handle:
            for row in csv.DictReader(handle):
                recording = frame_number(row["frame"])
                if recording not in mapping:
                    continue
                flip_rows[row["variant"]][recording] = float(row["flip_mean"])

    msssim_rows = defaultdict(dict)
    msssim_csv = results / f"msssim_frames_{args.tag}.csv"
    if msssim_csv.exists():
        with msssim_csv.open(newline="", encoding="utf-8") as handle:
            for row in csv.DictReader(handle):
                recording = frame_number(row["frame"])
                if recording not in mapping:
                    continue
                msssim_rows[row["variant"]][recording] = float(row["msssim"])

    lpips_rows = defaultdict(dict)
    lpips_csv = results / f"lpips_frames_{args.tag}.csv"
    if lpips_csv.exists():
        with lpips_csv.open(newline="", encoding="utf-8") as handle:
            for row in csv.DictReader(handle):
                recording = frame_number(row["frame"])
                if recording not in mapping:
                    continue
                lpips_rows[row["variant"]][recording] = float(row["lpips"])

    summary = []
    for variant in sorted(psnr_rows):
        by_source = defaultdict(list)
        for recording, (psnr, ssim, flicker) in psnr_rows[variant].items():
            by_source[mapping[recording]].append((psnr, ssim, flicker))
        source_psnr = [sum(v[0] for v in values) / len(values) for values in by_source.values()]
        source_ssim = [sum(v[1] for v in values) / len(values) for values in by_source.values()]
        source_flip = []
        if variant in flip_rows:
            flip_by_source = defaultdict(list)
            for recording, value in flip_rows[variant].items():
                flip_by_source[mapping[recording]].append(value)
            source_flip = [sum(values) / len(values) for values in flip_by_source.values()]
        source_msssim = []
        if variant in msssim_rows:
            msssim_by_source = defaultdict(list)
            for recording, value in msssim_rows[variant].items():
                msssim_by_source[mapping[recording]].append(value)
            source_msssim = [sum(values) / len(values) for values in msssim_by_source.values()]
        source_lpips = []
        if variant in lpips_rows:
            lpips_by_source = defaultdict(list)
            for recording, value in lpips_rows[variant].items():
                lpips_by_source[mapping[recording]].append(value)
            source_lpips = [sum(values) / len(values) for values in lpips_by_source.values()]

        summary.append({
            "variant": variant,
            "sources": len(by_source),
            "recorded_frames": len(psnr_rows[variant]),
            "frames_per_source_min": min(len(v) for v in by_source.values()),
            "frames_per_source_max": max(len(v) for v in by_source.values()),
            "psnr_luma_db_source_mean": f"{sum(source_psnr) / len(source_psnr):.4f}",
            "ssim_source_mean": f"{sum(source_ssim) / len(source_ssim):.5f}",
            "flip_source_mean": (f"{sum(source_flip) / len(source_flip):.6f}" if source_flip else "nan"),
            "msssim_source_mean": (f"{sum(source_msssim) / len(source_msssim):.6f}" if source_msssim else "nan"),
            "lpips_source_mean": (f"{sum(source_lpips) / len(source_lpips):.6f}" if source_lpips else "nan"),
        })

    csv_path = results / f"source_balanced_{args.tag}.csv"
    with csv_path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=list(summary[0]))
        writer.writeheader()
        writer.writerows(summary)
    print(f"wrote {csv_path}")
    print(f"\n{'variant':<12} {'sources':>7} {'frames':>7} {'PSNR':>8} {'SSIM':>8} {'FLIP':>8} {'MS-SSIM':>9} {'LPIPS':>8}")
    for row in summary:
        print(f"{row['variant']:<12} {row['sources']:7d} {row['recorded_frames']:7d} "
              f"{float(row['psnr_luma_db_source_mean']):8.3f} {float(row['ssim_source_mean']):8.5f} "
              f"{float(row['flip_source_mean']):8.5f} {float(row['msssim_source_mean']):9.6f} "
              f"{float(row['lpips_source_mean']):8.5f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
