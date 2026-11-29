#!/usr/bin/env python3
"""Score a capture set with multi-scale SSIM (MS-SSIM).

This is a dependency-light reference implementation on the luma plane: an
11-tap Gaussian window (sigma 1.5), five scales with 2x2 average downsampling,
and the standard MS-SSIM weights.  It matches the shared PSNR/SSIM scorer's
choice of luma, so the numbers can sit next to the existing metrics.

Input layout is the same as `moonsr_bench --capture-set`:

    native/frame_NNNN.png     reference
    <variant>/frame_NNNN.png  test image

Example:
    python tools/benchmarks/score_msssim.py \
        --capture-set benchmarks/output/sr_compare/captures_sponza_exp1 \
        --tag sr_compare_sponza_exp1 --psnr-summary
"""

import argparse
import csv
import sys
from pathlib import Path

import numpy as np
from PIL import Image

WEIGHTS = (0.0448, 0.2856, 0.3001, 0.2363, 0.1333)
# Luma is normalized to [0, 1], so L = 1 in the standard constants.
C1 = 0.01 ** 2
C2 = 0.03 ** 2


def gaussian_kernel(size: int = 11, sigma: float = 1.5) -> np.ndarray:
    x = np.arange(size, dtype=np.float64) - (size - 1) / 2.0
    k = np.exp(-(x * x) / (2.0 * sigma * sigma))
    return (k / k.sum()).astype(np.float32)


KERNEL = gaussian_kernel()


def blur(image: np.ndarray) -> np.ndarray:
    pad = KERNEL.size // 2
    rows = np.pad(image, ((pad, pad), (0, 0)), mode="reflect")
    horizontal = np.zeros_like(image, dtype=np.float32)
    for i, weight in enumerate(KERNEL):
        horizontal += weight * rows[i:i + image.shape[0], :]
    cols = np.pad(horizontal, ((0, 0), (pad, pad)), mode="reflect")
    out = np.zeros_like(image, dtype=np.float32)
    for i, weight in enumerate(KERNEL):
        out += weight * cols[:, i:i + image.shape[1]]
    return out


def luma(path: Path) -> np.ndarray:
    with Image.open(path) as image:
        rgb = np.asarray(image.convert("RGB"), dtype=np.float32) / 255.0
    return 0.2126 * rgb[:, :, 0] + 0.7152 * rgb[:, :, 1] + 0.0722 * rgb[:, :, 2]


def downsample(image: np.ndarray) -> np.ndarray:
    h = image.shape[0] // 2 * 2
    w = image.shape[1] // 2 * 2
    cropped = image[:h, :w]
    return cropped.reshape(h // 2, 2, w // 2, 2).mean(axis=(1, 3))


def ms_ssim(reference: np.ndarray, test: np.ndarray) -> float:
    if reference.shape != test.shape:
        raise ValueError(f"shape mismatch {reference.shape} vs {test.shape}")
    values = []
    a = reference.astype(np.float32)
    b = test.astype(np.float32)
    for scale in range(5):
        mu_a = blur(a)
        mu_b = blur(b)
        aa = blur(a * a) - mu_a * mu_a
        bb = blur(b * b) - mu_b * mu_b
        ab = blur(a * b) - mu_a * mu_b
        cs = (2.0 * ab + C2) / (aa + bb + C2)
        if scale == 4:
            ssim = ((2.0 * mu_a * mu_b + C1) * (2.0 * ab + C2)) / (
                (mu_a * mu_a + mu_b * mu_b + C1) * (aa + bb + C2))
            values.append(float(np.mean(ssim)) ** WEIGHTS[scale])
            break
        values.append(float(np.mean(cs)) ** WEIGHTS[scale])
        a = downsample(a)
        b = downsample(b)
    return float(np.prod(values))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture-set", required=True, type=Path)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--results", type=Path, default=None)
    parser.add_argument("--psnr-summary", action="store_true",
                        help="join the PSNR/SSIM, FLIP and MS-SSIM summaries")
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

    rows = []
    summary = []
    for variant in variants:
        scores = []
        for frame in frames:
            test = args.capture_set / variant / frame.name
            if not test.exists():
                raise SystemExit(f"missing {test}")
            value = ms_ssim(luma(frame), luma(test))
            scores.append(value)
            rows.append({"frame": frame.name, "variant": variant, "msssim": f"{value:.6f}"})
        values = np.asarray(scores, dtype=np.float64)
        summary.append({
            "variant": variant,
            "frames": len(values),
            "msssim_mean": f"{float(np.mean(values)):.6f}",
            "msssim_min": f"{float(np.min(values)):.6f}",
        })
        print(f"{variant:<12} frames {len(values):4d}  MS-SSIM mean {np.mean(values):.6f}  "
              f"min {np.min(values):.6f}")

    frame_csv = results / f"msssim_frames_{args.tag}.csv"
    summary_csv = results / f"msssim_summary_{args.tag}.csv"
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
        flip_csv = results / f"flip_summary_{args.tag}.csv"
        flip = {}
        if flip_csv.exists():
            with flip_csv.open(newline="", encoding="utf-8") as handle:
                flip = {row["variant"]: row for row in csv.DictReader(handle)}
        msssim = {row["variant"]: row for row in summary}
        combined = []
        with psnr_csv.open(newline="", encoding="utf-8") as handle:
            for row in csv.DictReader(handle):
                extra = msssim.get(row["variant"])
                if not extra:
                    continue
                combined.append({
                    "capture_set": row.get("capture_set", ""),
                    "variant": row["variant"],
                    "frames": row["frames"],
                    "psnr_luma_db_mean": row["psnr_luma_db_mean"],
                    "ssim_mean": row["ssim_mean"],
                    "flicker_mean": row["flicker_mean"],
                    "flip_mean": flip.get(row["variant"], {}).get("flip_mean", "nan"),
                    "msssim_mean": extra["msssim_mean"],
                })
        combined_csv = results / f"comparison_{args.tag}.csv"
        with combined_csv.open("w", newline="", encoding="utf-8") as handle:
            writer = csv.DictWriter(handle, fieldnames=list(combined[0]))
            writer.writeheader()
            writer.writerows(combined)
        print(f"wrote {combined_csv}")
        print(f"\n{'variant':<12} {'PSNR':>8} {'SSIM':>8} {'flicker':>8} {'FLIP':>8} {'MS-SSIM':>9}")
        for row in combined:
            print(f"{row['variant']:<12} {float(row['psnr_luma_db_mean']):8.3f} "
                  f"{float(row['ssim_mean']):8.5f} {float(row['flicker_mean']):8.3f} "
                  f"{float(row['flip_mean']):8.5f} {float(row['msssim_mean']):9.6f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
