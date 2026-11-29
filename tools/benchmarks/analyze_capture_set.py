#!/usr/bin/env python3
"""Per-frame FLIP/LPIPS heatmaps, worst-frame/region reports and temporal FLIP.

Runs on a capture set produced by SR_Compare or the MoonSR capture path:

    native/frame_NNNN.png
    <variant>/frame_NNNN.png

Outputs under benchmarks/output:
    heatmaps/<tag>/*.png
    results/analysis_<tag>_frames.csv
    results/analysis_<tag>_worst.csv
    results/analysis_<tag>_regions.csv
    results/analysis_<tag>_summary.csv
    reports/analysis_<tag>.html

Temporal FLIP is the FLIP between consecutive presented frames; the matching
GT temporal FLIP is reported alongside it, and the excess is the part not
explained by scene motion.  When the capture set contains motion/frame_NNNN.bin
(the self-contained copy made by make_capture_set.py), a second temporal pass
reprojects the previous output (and GT) through the exported RG16F UV motion
and reports motion-compensated temporal FLIP plus the valid-reprojection
coverage.  The direct (non-motion-compensated) columns remain for comparison.
When `--depth-reject <relative>` is given and the capture set contains
`depth/frame_NNNN.bin`, reprojected depth is compared with the current depth and
pixels whose surfaces disagree are excluded from the `_mcd` columns as well.

Example:
    python tools/benchmarks/analyze_capture_set.py \
        --capture-set benchmarks/output/sr_compare/captures_sr_compare_bistro_exterior_exp1 \
        --tag sr_compare_bistro_exterior_exp1
"""

import argparse
import csv
import json
import math
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image, ImageOps

try:
    import flip_evaluator as flip
    import lpips
    import torch
except ImportError as error:
    raise SystemExit(
        "analyze_capture_set needs flip-evaluator, torch, torchvision and lpips: "
        "python -m pip install flip-evaluator torch torchvision --index-url "
        "https://download.pytorch.org/whl/cpu; python -m pip install lpips") from error


def require_local_weights() -> None:
    """MoonSR never goes online, and torchvision would download missing AlexNet weights, so stop instead."""
    weights = Path(torch.hub.get_dir()) / "checkpoints" / "alexnet-owt-7be5be79.pth"
    if not weights.is_file():
        raise SystemExit(f"LPIPS needs AlexNet weights that you add yourself: {weights} was not found.")


def read_rgb(path: Path, size=None) -> np.ndarray:
    with Image.open(path) as image:
        image = image.convert("RGB")
        if size is not None:
            image = image.resize(size, Image.Resampling.BILINEAR)
        return np.asarray(image, dtype=np.float32) / 255.0


def colorize(values: np.ndarray, size) -> Image.Image:
    gray = Image.fromarray(np.uint8(np.clip(values, 0.0, 1.0) * 255.0), mode="L")
    gray = gray.resize(size, Image.Resampling.BILINEAR)
    return ImageOps.colorize(gray, black="#050510", mid="#d8a020", white="#ff3020")


def safe(name: str) -> str:
    return "".join(c if c.isalnum() or c in "._-" else "_" for c in name)


def psnr_luma(a: np.ndarray, b: np.ndarray) -> float:
    la = 0.2126 * a[:, :, 0] + 0.7152 * a[:, :, 1] + 0.0722 * a[:, :, 2]
    lb = 0.2126 * b[:, :, 0] + 0.7152 * b[:, :, 1] + 0.0722 * b[:, :, 2]
    mse = float(np.mean((la - lb) ** 2))
    return 99.0 if mse <= 0.0 else 10.0 * math.log10(1.0 / mse)


def load_motion(path: Path, render_width: int, render_height: int) -> np.ndarray | None:
    """Read SR_Compare's RG16F, render-resolution, current->previous UV motion."""
    expected = render_width * render_height * 2
    raw = np.fromfile(path, dtype=np.float16)
    if raw.size != expected:
        return None
    motion = raw.astype(np.float32).reshape(render_height, render_width, 2)
    # Malformed/non-finite exports are treated as absent, not as zero motion.
    if not np.isfinite(motion).all():
        return None
    return motion


def load_depth(path: Path, render_width: int, render_height: int) -> np.ndarray | None:
    """Read SR_Compare's R32F render-resolution depth (standard 0..1, near/far)."""
    expected = render_width * render_height
    raw = np.fromfile(path, dtype=np.float32)
    if raw.size != expected:
        return None
    depth = raw.reshape(render_height, render_width)
    if not np.isfinite(depth).all():
        return None
    return depth


def linearize_depth(depth: np.ndarray, near: float, far: float) -> np.ndarray:
    """Convert a standard D3D 0..1 depth buffer to positive view-space distance."""
    return near * far / np.maximum(far - depth * (far - near), 1.0e-6)


def depth_visibility(previous_depth: np.ndarray, current_depth: np.ndarray,
                     motion: np.ndarray, near: float, far: float,
                     relative_threshold: float, output_size=None) -> np.ndarray:
    """Reject reprojections whose previous depth disagrees with the current depth.

    Motion alone maps every pixel, including pixels that were occluded in the
    previous frame; their previous colour belongs to a different surface.
    Reprojecting the previous depth and comparing linear view distances (a
    relative test, so it behaves across the near/far range) marks those pixels
    as invalid.  The threshold is deliberately loose because bilinear motion
    and depth sampling at silhouettes mix surfaces.  ``output_size`` lets the
    test run on the downsampled metric grid while depth/motion stay at render
    resolution.
    """
    height, width = output_size if output_size else current_depth.shape[:2]
    render_height, render_width = motion.shape[:2]
    yy, xx = np.mgrid[0:height, 0:width]
    u = (xx.astype(np.float32) + 0.5) / float(width)
    v = (yy.astype(np.float32) + 0.5) / float(height)
    motion_sample = bilinear_sample(
        motion, u * float(render_width) - 0.5, v * float(render_height) - 0.5)
    previous_u = u + motion_sample[..., 0]
    previous_v = v + motion_sample[..., 1]
    inside = (
        np.isfinite(previous_u) & np.isfinite(previous_v)
        & (previous_u >= 0.0) & (previous_u <= 1.0)
        & (previous_v >= 0.0) & (previous_v <= 1.0)
    )
    previous_d = bilinear_sample(
        previous_depth, previous_u * float(render_width) - 0.5,
        previous_v * float(render_height) - 0.5)
    current_d = bilinear_sample(
        current_depth, u * float(render_width) - 0.5,
        v * float(render_height) - 0.5)
    previous_z = linearize_depth(previous_d, near, far)
    current_z = linearize_depth(current_d, near, far)
    relative = np.abs(previous_z - current_z) / np.maximum(current_z, 1.0e-3)
    return inside & np.isfinite(relative) & (relative <= relative_threshold)


def bilinear_sample(image: np.ndarray, x: np.ndarray, y: np.ndarray) -> np.ndarray:
    """Sample an HxW or HxWxC image at floating-point pixel coordinates."""
    height, width = image.shape[:2]
    x = np.clip(x, 0.0, float(width - 1))
    y = np.clip(y, 0.0, float(height - 1))
    x0 = np.floor(x).astype(np.int32)
    y0 = np.floor(y).astype(np.int32)
    x1 = np.minimum(x0 + 1, width - 1)
    y1 = np.minimum(y0 + 1, height - 1)
    fx = x - x0
    fy = y - y0
    if image.ndim == 3:
        fx = fx[..., None]
        fy = fy[..., None]
    return (
        (image[y0, x0] * (1.0 - fx) + image[y0, x1] * fx) * (1.0 - fy)
        + (image[y1, x0] * (1.0 - fx) + image[y1, x1] * fx) * fy
    )


def warp_previous(previous: np.ndarray, current: np.ndarray,
                  motion: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Reproject *previous* to *current* using backward UV motion.

    SR_Compare stores previousUV - currentUV at render resolution.  For every
    current display pixel, sample the motion field, add it to the current UV,
    and bilinearly fetch the previous image.  Pixels whose previous UV leaves
    the frame are filled with the current image and reported through the
    returned boolean mask; the caller excludes them from the FLIP mean.  This
    deliberately does not invent a depth test: disocclusion remains part of
    the temporal signal, and the GT temporal FLIP is measured with the same
    warp so the excess isolates the difference between output and reference.
    """
    height, width = previous.shape[:2]
    render_height, render_width = motion.shape[:2]
    yy, xx = np.mgrid[0:height, 0:width]
    u = (xx.astype(np.float32) + 0.5) / float(width)
    v = (yy.astype(np.float32) + 0.5) / float(height)
    motion_sample = bilinear_sample(
        motion, u * float(render_width) - 0.5, v * float(render_height) - 0.5)
    previous_u = u + motion_sample[..., 0]
    previous_v = v + motion_sample[..., 1]
    valid = (
        np.isfinite(previous_u) & np.isfinite(previous_v)
        & (previous_u >= 0.0) & (previous_u <= 1.0)
        & (previous_v >= 0.0) & (previous_v <= 1.0)
    )
    warped = bilinear_sample(previous, previous_u * float(width) - 0.5,
                             previous_v * float(height) - 0.5)
    warped[~valid] = current[~valid]
    return warped, valid


def save_rgb_u8(path: Path, image: np.ndarray) -> None:
    Image.fromarray(np.uint8(np.clip(image, 0.0, 1.0) * 255.0)).save(path)


def load_base_metrics(path: Path):
    rows = {}
    if not path.exists():
        return rows
    with path.open(newline="", encoding="utf-8") as handle:
        for row in csv.DictReader(handle):
            try:
                rows[(row["frame"], row["variant"])] = (
                    float(row["psnr_luma_db"]), float(row["ssim"]), float(row["flicker"]))
            except (KeyError, ValueError):
                continue
    return rows


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture-set", required=True, type=Path)
    parser.add_argument("--tag", required=True)
    parser.add_argument("--results", type=Path, default=None)
    parser.add_argument("--reports", type=Path, default=None)
    parser.add_argument("--heatmaps", type=Path, default=None)
    parser.add_argument("--heatmap-width", type=int, default=960)
    parser.add_argument("--heatmap-height", type=int, default=540)
    parser.add_argument("--motion-dir", type=Path, default=None,
                        help="directory containing frame_NNNN.bin motion vectors "
                             "(default: <capture-set>/motion)")
    parser.add_argument("--depth-dir", type=Path, default=None,
                        help="directory containing frame_NNNN.bin depth "
                             "(default: <capture-set>/depth)")
    parser.add_argument("--depth-reject", type=float, default=0.0,
                        help="relative reprojected-depth threshold for temporal "
                             "disocclusion rejection; 0 disables it (default 0)")
    parser.add_argument("--depth-near", type=float, default=0.1)
    parser.add_argument("--depth-far", type=float, default=1000.0)
    parser.add_argument("--grid", type=int, default=8)
    parser.add_argument("--ppd", type=float, default=67.0)
    args = parser.parse_args()

    root = Path(__file__).resolve().parents[2]
    results = args.results or (root / "benchmarks" / "output" / "results")
    reports = args.reports or (root / "benchmarks" / "output" / "reports")
    heatmaps = args.heatmaps or (root / "benchmarks" / "output" / "heatmaps" / args.tag)
    results.mkdir(parents=True, exist_ok=True)
    reports.mkdir(parents=True, exist_ok=True)
    heatmaps.mkdir(parents=True, exist_ok=True)

    native = args.capture_set / "native"
    frames = sorted(native.glob("*.png"))
    if not frames:
        raise SystemExit(f"no native PNGs in {native}")
    variants = sorted(
        entry.name for entry in args.capture_set.iterdir()
        if entry.is_dir() and entry.name not in ("native", "input") and any(entry.glob("*.png")))
    if not variants:
        raise SystemExit(f"no variant PNG directories in {args.capture_set}")

    base = load_base_metrics(results / f"capture_set_{args.tag}.csv")
    with Image.open(frames[0]) as first:
        full_width, full_height = first.size
    filters = {"ppd": args.ppd}
    require_local_weights()
    lpips_model = lpips.LPIPS(net="alex", spatial=True)
    lpips_model.eval()
    small = (480, 270)
    heat_size = (args.heatmap_width, args.heatmap_height)
    grid = max(2, args.grid)

    motion_dir = args.motion_dir or (args.capture_set / "motion")
    render_size = None
    metadata_path = args.capture_set / "export.json"
    if metadata_path.is_file():
        try:
            metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
            render_size = (int(metadata["renderWidth"]), int(metadata["renderHeight"]))
            if "cameraNear" in metadata:
                args.depth_near = float(metadata["cameraNear"])
            if "cameraFar" in metadata:
                args.depth_far = float(metadata["cameraFar"])
        except (KeyError, TypeError, ValueError, json.JSONDecodeError) as exc:
            print(f"warning: cannot parse {metadata_path}: {exc}; temporal MC disabled")
    motion_available = motion_dir.is_dir() and any(motion_dir.glob("frame_*.bin"))
    motion_enabled = bool(motion_available and render_size)
    if motion_available and not motion_enabled:
        print(f"warning: {motion_dir} has motion but export.json/render size is missing; "
              "temporal MC disabled")
    elif not motion_available:
        print(f"note: no motion directory at {motion_dir}; temporal MC columns will be n/a")

    depth_dir = args.depth_dir or (args.capture_set / "depth")
    depth_available = depth_dir.is_dir() and any(depth_dir.glob("frame_*.bin"))
    depth_enabled = bool(depth_available and render_size and args.depth_reject > 0.0)
    if args.depth_reject > 0.0 and depth_available and not depth_enabled:
        print(f"warning: {depth_dir} has depth but export.json/render size is missing; "
              "depth rejection disabled")
    elif args.depth_reject > 0.0 and not depth_available:
        print(f"note: no depth directory at {depth_dir}; depth rejection disabled")
    elif depth_enabled:
        print(f"depth rejection: relative threshold {args.depth_reject:g}, "
              f"near {args.depth_near:g}, far {args.depth_far:g}")

    frame_rows = []
    summary_rows = []
    worst_rows = []
    region_rows = []
    temp_context = tempfile.TemporaryDirectory(prefix="moonsr_mc_")
    temp_dir = Path(temp_context.name)

    for variant in variants:
        per_frame = []
        flip_maps = []
        prev_out = None
        prev_gt = None
        prev_depth = None
        for frame in frames:
            test_path = args.capture_set / variant / frame.name
            ref = read_rgb(frame)
            test = read_rgb(test_path)
            if ref.shape != test.shape:
                raise SystemExit(f"{test_path} size {test.shape} != native {ref.shape}")
            error_map, flip_mean, _ = flip.evaluate(
                str(frame), str(test_path), "LDR", applyMagma=False, parameters=filters)
            error_map = np.asarray(error_map, dtype=np.float32)[:, :, 0]
            flip_maps.append(np.asarray(Image.fromarray(error_map).resize((240, 135), Image.Resampling.BILINEAR)))

            ref_small = np.asarray(Image.fromarray(np.uint8(ref * 255)).resize(small, Image.Resampling.BILINEAR),
                                   dtype=np.float32) / 255.0
            test_small = np.asarray(Image.fromarray(np.uint8(test * 255)).resize(small, Image.Resampling.BILINEAR),
                                    dtype=np.float32) / 255.0
            ref_lp = np.asarray(Image.fromarray(np.uint8(ref * 255)).resize((256, 256), Image.Resampling.BILINEAR),
                                dtype=np.float32) / 255.0
            test_lp = np.asarray(Image.fromarray(np.uint8(test * 255)).resize((256, 256), Image.Resampling.BILINEAR),
                                 dtype=np.float32) / 255.0
            a = torch.from_numpy(ref_lp).permute(2, 0, 1).unsqueeze(0) * 2.0 - 1.0
            b = torch.from_numpy(test_lp).permute(2, 0, 1).unsqueeze(0) * 2.0 - 1.0
            with torch.no_grad():
                lpips_map = lpips_model(a, b)[0, 0].cpu().numpy()
            lpips_mean = float(np.mean(lpips_map))

            temporal = math.nan
            temporal_gt = math.nan
            excess = math.nan
            temporal_mc = math.nan
            temporal_gt_mc = math.nan
            excess_mc = math.nan
            temporal_mcd = math.nan
            temporal_gt_mcd = math.nan
            excess_mcd = math.nan
            mc_valid_fraction = math.nan
            mcd_valid_fraction = math.nan
            mc_available = 0
            current_depth = None
            if depth_enabled:
                current_depth = load_depth(
                    depth_dir / f"{frame.stem}.bin", render_size[0], render_size[1])
                if current_depth is None:
                    print(f"warning: cannot read depth {depth_dir / f'{frame.stem}.bin'}")
            if prev_out is not None:
                _, output_flip, _ = flip.evaluate(prev_out, test_small, "LDR", applyMagma=False,
                                                  parameters=filters)
                _, gt_flip, _ = flip.evaluate(prev_gt, ref_small, "LDR", applyMagma=False,
                                              parameters=filters)
                temporal = float(output_flip)
                temporal_gt = float(gt_flip)
                excess = max(0.0, temporal - temporal_gt)

                motion_path = motion_dir / f"{frame.stem}.bin"
                if motion_enabled and motion_path.is_file():
                    motion = load_motion(motion_path, render_size[0], render_size[1])
                    if motion is not None:
                        warped_out, valid_out = warp_previous(prev_out, test_small, motion)
                        warped_gt, valid_gt = warp_previous(prev_gt, ref_small, motion)
                        coverage = min(float(valid_out.mean()), float(valid_gt.mean()))
                        mc_valid_fraction = coverage
                        depth_ok = None
                        if depth_enabled and prev_depth is not None and current_depth is not None:
                            depth_ok = depth_visibility(
                                prev_depth, current_depth, motion, args.depth_near,
                                args.depth_far, args.depth_reject,
                                output_size=(test_small.shape[0], test_small.shape[1]))
                            mcd_valid_fraction = min(
                                float((valid_out & depth_ok).mean()),
                                float((valid_gt & depth_ok).mean()))
                        if coverage >= 0.01:
                            save_rgb_u8(temp_dir / "current_out.png", test_small)
                            save_rgb_u8(temp_dir / "warped_out.png", warped_out)
                            save_rgb_u8(temp_dir / "current_gt.png", ref_small)
                            save_rgb_u8(temp_dir / "warped_gt.png", warped_gt)
                            mc_error_map, _, _ = flip.evaluate(
                                str(temp_dir / "current_out.png"), str(temp_dir / "warped_out.png"),
                                "LDR", applyMagma=False, parameters=filters)
                            gt_mc_map, _, _ = flip.evaluate(
                                str(temp_dir / "current_gt.png"), str(temp_dir / "warped_gt.png"),
                                "LDR", applyMagma=False, parameters=filters)
                            mc_error_map = np.asarray(mc_error_map, dtype=np.float32)[:, :, 0]
                            gt_mc_map = np.asarray(gt_mc_map, dtype=np.float32)[:, :, 0]
                            if valid_out.any():
                                temporal_mc = float(np.mean(mc_error_map[valid_out]))
                            if valid_gt.any():
                                temporal_gt_mc = float(np.mean(gt_mc_map[valid_gt]))
                            if math.isfinite(temporal_mc) and math.isfinite(temporal_gt_mc):
                                excess_mc = max(0.0, temporal_mc - temporal_gt_mc)
                                mc_available = 1
                            if depth_ok is not None:
                                valid_out_mcd = valid_out & depth_ok
                                valid_gt_mcd = valid_gt & depth_ok
                                if valid_out_mcd.any():
                                    temporal_mcd = float(np.mean(mc_error_map[valid_out_mcd]))
                                if valid_gt_mcd.any():
                                    temporal_gt_mcd = float(np.mean(gt_mc_map[valid_gt_mcd]))
                                if math.isfinite(temporal_mcd) and math.isfinite(temporal_gt_mcd):
                                    excess_mcd = max(0.0, temporal_mcd - temporal_gt_mcd)
                            colorize(mc_error_map, heat_size).save(
                                heatmaps / f"flip_mc_{safe(variant)}_{frame.stem}.png")
            prev_out = test_small
            prev_gt = ref_small
            prev_depth = current_depth

            key = (frame.name, variant)
            psnr, ssim, flicker = base.get(key, (psnr_luma(ref, test), math.nan, math.nan))
            per_frame.append({
                "variant": variant,
                "frame": frame.name,
                "psnr_luma_db": psnr,
                "ssim": ssim,
                "flicker": flicker,
                "flip": float(flip_mean),
                "lpips": lpips_mean,
                "temporal_flip": temporal,
                "temporal_gt_flip": temporal_gt,
                "temporal_excess": excess,
                "mc_available": mc_available,
                "temporal_flip_mc": temporal_mc,
                "temporal_gt_flip_mc": temporal_gt_mc,
                "temporal_excess_mc": excess_mc,
                "mc_valid_fraction": mc_valid_fraction,
                "temporal_flip_mcd": temporal_mcd,
                "temporal_gt_flip_mcd": temporal_gt_mcd,
                "temporal_excess_mcd": excess_mcd,
                "mcd_valid_fraction": mcd_valid_fraction,
            })

            colorize(error_map, heat_size).save(heatmaps / f"flip_{safe(variant)}_{frame.stem}.png")
            colorize(lpips_map, heat_size).save(heatmaps / f"lpips_{safe(variant)}_{frame.stem}.png")

        frame_rows.extend(per_frame)
        valid = [r for r in per_frame if math.isfinite(r["temporal_excess"])]
        valid_mc = [r for r in per_frame if math.isfinite(r["temporal_excess_mc"])]
        valid_mcd = [r for r in per_frame if math.isfinite(r["temporal_excess_mcd"])]
        psnr_values = [r["psnr_luma_db"] for r in per_frame if math.isfinite(r["psnr_luma_db"])]
        ssim_values = [r["ssim"] for r in per_frame if math.isfinite(r["ssim"])]
        flip_values = [r["flip"] for r in per_frame]
        lpips_values = [r["lpips"] for r in per_frame]
        coverage_values = [r["mc_valid_fraction"] for r in per_frame
                           if math.isfinite(r["mc_valid_fraction"])]
        mcd_coverage_values = [r["mcd_valid_fraction"] for r in per_frame
                               if math.isfinite(r["mcd_valid_fraction"])]
        summary_rows.append({
            "variant": variant,
            "frames": len(per_frame),
            "psnr_mean": sum(psnr_values) / len(psnr_values) if psnr_values else "nan",
            "ssim_mean": sum(ssim_values) / len(ssim_values) if ssim_values else "nan",
            "flip_mean": sum(flip_values) / len(flip_values),
            "lpips_mean": sum(lpips_values) / len(lpips_values),
            "temporal_excess_mean": sum(r["temporal_excess"] for r in valid) / len(valid) if valid else "nan",
            "temporal_excess_peak": max((r["temporal_excess"] for r in valid), default="nan"),
            "temporal_excess_mc_mean": (sum(r["temporal_excess_mc"] for r in valid_mc) / len(valid_mc)
                                        if valid_mc else "nan"),
            "temporal_excess_mc_peak": max((r["temporal_excess_mc"] for r in valid_mc), default="nan"),
            "mc_valid_fraction_mean": (sum(coverage_values) / len(coverage_values)
                                       if coverage_values else "nan"),
            "temporal_excess_mcd_mean": (sum(r["temporal_excess_mcd"] for r in valid_mcd) / len(valid_mcd)
                                         if valid_mcd else "nan"),
            "temporal_excess_mcd_peak": max((r["temporal_excess_mcd"] for r in valid_mcd), default="nan"),
            "mcd_valid_fraction_mean": (sum(mcd_coverage_values) / len(mcd_coverage_values)
                                        if mcd_coverage_values else "nan"),
        })

        def add_worst(kind, key, reverse, artifact_kind="flip"):
            ordered = sorted((r for r in per_frame if math.isfinite(r[key])),
                             key=lambda r: r[key], reverse=reverse)
            for rank, row in enumerate(ordered[:5], 1):
                stem = Path(row["frame"]).stem
                if artifact_kind == "flip_mc":
                    artifact = f"flip_mc_{safe(variant)}_{stem}.png"
                elif artifact_kind == "lpips":
                    artifact = f"lpips_{safe(variant)}_{stem}.png"
                else:
                    artifact = f"flip_{safe(variant)}_{stem}.png"
                worst_rows.append({
                    "variant": variant, "kind": kind, "rank": rank, "frame": row["frame"],
                    "value": row[key], "psnr_luma_db": row["psnr_luma_db"], "flip": row["flip"],
                    "lpips": row["lpips"], "temporal_excess": row["temporal_excess"],
                    "temporal_excess_mc": row["temporal_excess_mc"],
                    "artifact": artifact,
                })

        add_worst("lowest_psnr", "psnr_luma_db", False)
        add_worst("highest_flip", "flip", True)
        add_worst("highest_lpips", "lpips", True, "lpips")
        add_worst("highest_temporal_excess", "temporal_excess", True)
        add_worst("highest_flip_mc", "temporal_flip_mc", True, "flip_mc")
        add_worst("highest_temporal_excess_mc", "temporal_excess_mc", True, "flip_mc")
        add_worst("highest_temporal_excess_mcd", "temporal_excess_mcd", True, "flip_mc")

        mean_map = np.mean(np.stack(flip_maps, axis=0), axis=0)
        mean_image = colorize(mean_map, heat_size)
        mean_image.save(heatmaps / f"flip_mean_{safe(variant)}.png")
        regions_dir = heatmaps / "regions"
        regions_dir.mkdir(parents=True, exist_ok=True)
        height, width = mean_map.shape
        cells = []
        for gy in range(grid):
            for gx in range(grid):
                x0, x1 = gx * width // grid, (gx + 1) * width // grid
                y0, y1 = gy * height // grid, (gy + 1) * height // grid
                cells.append((float(mean_map[y0:y1, x0:x1].mean()), gx, gy, x0, y0, x1, y1))
        scale_x = mean_image.width / float(full_width)
        scale_y = mean_image.height / float(full_height)
        for rank, (value, gx, gy, x0, y0, x1, y1) in enumerate(sorted(cells, reverse=True)[:3], 1):
            out_x0 = round(x0 * full_width / width)
            out_y0 = round(y0 * full_height / height)
            out_x1 = round(x1 * full_width / width)
            out_y1 = round(y1 * full_height / height)
            crop_box = (
                max(0, int(out_x0 * scale_x)),
                max(0, int(out_y0 * scale_y)),
                min(mean_image.width, int(out_x1 * scale_x)),
                min(mean_image.height, int(out_y1 * scale_y)),
            )
            artifact = f"regions/{safe(variant)}_r{rank}.png"
            region_image = mean_image.crop(crop_box).resize((480, 270), Image.Resampling.NEAREST)
            region_image.save(heatmaps / artifact)
            region_rows.append({
                "variant": variant, "rank": rank, "cell_x": gx, "cell_y": gy,
                "x0": out_x0, "y0": out_y0, "x1": out_x1, "y1": out_y1,
                "flip_mean": value, "frame": "sequence mean", "artifact": artifact,
            })
        print(f"{variant:<14} frames {len(per_frame):4d}  FLIP {summary_rows[-1]['flip_mean']:.5f}  "
              f"LPIPS {summary_rows[-1]['lpips_mean']:.5f}  "
              f"temporal excess {summary_rows[-1]['temporal_excess_mean']}  "
              f"MC excess {summary_rows[-1]['temporal_excess_mc_mean']}  "
              f"MC coverage {summary_rows[-1]['mc_valid_fraction_mean']}")

    def write_csv(name, rows):
        path = results / name
        with path.open("w", newline="", encoding="utf-8") as handle:
            writer = csv.DictWriter(handle, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)
        print(f"wrote {path}")

    write_csv(f"analysis_{args.tag}_frames.csv", frame_rows)
    write_csv(f"analysis_{args.tag}_worst.csv", worst_rows)
    write_csv(f"analysis_{args.tag}_regions.csv", region_rows)
    write_csv(f"analysis_{args.tag}_summary.csv", summary_rows)

    # HTML report. Heatmap paths are relative to the report directory.
    def esc(text):
        return (str(text).replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;"))

    html = [
        "<!doctype html><html><head><meta charset='utf-8'><title>MoonSR analysis " + esc(args.tag) + "</title>",
        "<style>body{font-family:Segoe UI,sans-serif;background:#12151b;color:#e8edf5;margin:24px}"
        "table{border-collapse:collapse;margin:12px 0}th,td{padding:6px 9px;border-bottom:1px solid #2a3240;text-align:right}"
        "th:first-child,td:first-child{text-align:left}th{color:#9fb0c6}img{width:480px;border:1px solid #2a3240;margin:4px}"
        "h2{margin-top:28px;color:#9fb0c6;font-size:16px}</style></head><body>",
        "<h1>MoonSR benchmark analysis</h1><p>Capture set: <code>" + esc(args.capture_set) + "</code><br>"
        "Tag: <code>" + esc(args.tag) + "</code></p>",
        "<h2>Summary</h2><table><tr><th>Variant</th><th>PSNR</th><th>SSIM</th><th>FLIP</th><th>LPIPS</th>"
        "<th>Temporal excess mean</th><th>Temporal excess peak</th>"
        "<th>MC excess mean</th><th>MC excess peak</th><th>MC coverage</th></tr>",
    ]
    for row in summary_rows:
        html.append("<tr><td>{}</td><td>{}</td><td>{}</td><td>{}</td><td>{}</td><td>{}</td>"
                    "<td>{}</td><td>{}</td><td>{}</td><td>{}</td></tr>".format(
                        esc(row["variant"]), row["psnr_mean"], row["ssim_mean"],
                        f"{row['flip_mean']:.5f}", f"{row['lpips_mean']:.5f}",
                        row["temporal_excess_mean"], row["temporal_excess_peak"],
                        row["temporal_excess_mc_mean"], row["temporal_excess_mc_peak"],
                        row["mc_valid_fraction_mean"]))
    html.append("</table>")

    html.append("<h2>Worst frames</h2><table><tr><th>Variant</th><th>Rank</th><th>Kind</th><th>Frame</th>"
                "<th>Value</th><th>PSNR</th><th>FLIP</th><th>LPIPS</th><th>MC excess</th>"
                "<th>Artifact</th></tr>")
    for row in worst_rows:
        artifact = f"../heatmaps/{args.tag}/{row['artifact']}"
        html.append("<tr><td>{}</td><td>{}</td><td>{}</td><td>{}</td><td>{:.5f}</td><td>{:.3f}</td>"
                    "<td>{:.5f}</td><td>{:.5f}</td><td>{}</td><td><a href='{}'>open</a></td></tr>".format(
                        esc(row["variant"]), row["rank"], esc(row["kind"]), esc(row["frame"]),
                        row["value"], row["psnr_luma_db"], row["flip"], row["lpips"],
                        row["temporal_excess_mc"], esc(artifact)))
    html.append("</table>")

    html.append("<h2>Worst regions (mean FLIP over the sequence)</h2><table><tr><th>Variant</th><th>Rank</th>"
                "<th>Grid cell</th><th>Output pixel rect</th><th>Mean FLIP</th><th>Crop</th></tr>")
    for row in region_rows:
        artifact = f"../heatmaps/{args.tag}/{row['artifact']}"
        html.append("<tr><td>{}</td><td>{}</td><td>({},{})</td><td>[{}:{}, {}:{}]</td>"
                    "<td>{:.6f}</td><td><a href='{}'>open</a></td></tr>".format(
                        esc(row["variant"]), row["rank"], row["cell_x"], row["cell_y"],
                        row["x0"], row["x1"], row["y0"], row["y1"], row["flip_mean"],
                        esc(artifact)))
    html.append("</table>")

    html.append("<h2>Heatmaps (worst FLIP frame per variant)</h2>")
    for variant in variants:
        worst = max((r for r in frame_rows if r["variant"] == variant), key=lambda r: r["flip"], default=None)
        if worst is None:
            continue
        stem = Path(worst["frame"]).stem
        rel = f"../heatmaps/{args.tag}/flip_{safe(variant)}_{stem}.png"
        html.append(f"<h3>{esc(variant)} — {esc(worst['frame'])} (FLIP {worst['flip']:.5f})</h3>")
        html.append(f"<img src='{esc(rel)}' alt='FLIP heatmap'>")
        lp = f"../heatmaps/{args.tag}/lpips_{safe(variant)}_{stem}.png"
        html.append(f"<img src='{esc(lp)}' alt='LPIPS heatmap'>")

    html.append("<h2>Motion-compensated temporal FLIP (worst frame per variant)</h2>")
    for variant in variants:
        worst_mc = max((r for r in frame_rows if r["variant"] == variant
                        and math.isfinite(r["temporal_flip_mc"])),
                       key=lambda r: r["temporal_flip_mc"], default=None)
        if worst_mc is None:
            continue
        stem = Path(worst_mc["frame"]).stem
        rel = f"../heatmaps/{args.tag}/flip_mc_{safe(variant)}_{stem}.png"
        html.append(f"<h3>{esc(variant)} — {esc(worst_mc['frame'])} "
                    f"(MC FLIP {worst_mc['temporal_flip_mc']:.5f}, "
                    f"GT {worst_mc['temporal_gt_flip_mc']:.5f})</h3>")
        html.append(f"<img src='{esc(rel)}' alt='motion-compensated temporal FLIP heatmap'>")
    html.append("</body></html>")
    report = reports / f"analysis_{args.tag}.html"
    report.write_text("\n".join(html), encoding="utf-8")
    print(f"wrote {report}")
    temp_context.cleanup()
    return 0


if __name__ == "__main__":
    sys.exit(main())
