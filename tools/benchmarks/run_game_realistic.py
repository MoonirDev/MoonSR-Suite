#!/usr/bin/env python3
"""Game-realistic replay: the input is SR_Compare's own 720p TAA output (what a window capture sees).

Reference: 1080p, 200% SSAA, same camera path and effects. FSR 3.1 gets engine data (720p render), so it is
a Category A vendor column, not an input-matched one. SR_Compare compare mode has no bloom, and the scenes
have no HUD, so this is still a renderer, not a shipped game. MoonSR variants run with fixed settings.
"""
import argparse, csv, os, shutil, subprocess
from pathlib import Path
import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
ap = argparse.ArgumentParser()
ap.add_argument("--bench", required=True)
ap.add_argument("--sr-compare", default=str(ROOT.parent / "sr_compare/build/app/Release/sr_compare.exe"))
ap.add_argument("--frames", type=int, default=120)
a = ap.parse_args()
SCENES = {"bistro_interior": "interior", "bistro_exterior": "exterior", "forest": "forest"}
TUNES = {"nodetail": "seedFitHi=0,seedTexturedMax=0,detailTrust=0", "off": "seedFitHi=0,seedTexturedMax=0", "frame": "seedFitHi=0", "pixel": "seedFitLo=0.05,seedFitHi=0.2"}
OUT = ROOT / "benchmarks/output/sr_compare"
luma = lambda p: np.asarray(Image.open(p).convert("RGB")).astype(np.float64) @ [0.299, 0.587, 0.114]

for scene, preset in SCENES.items():
    base = OUT / f"game_real_{scene}"
    if not (base / "native").exists():
        path = OUT / f"camera_paths/game_{preset}_120.json"
        for name, size, scale, ups in (("lr", "1280x720", "1.0", "taa"), ("hr", "1920x1080", "0.6667", "fsr3")):
            subprocess.run([a.sr_compare, "compare", "--scene", scene, "--frames", str(a.frames), "--motion-blur",
                            "--camera-path", str(path), "--output", size, "--render-scale", scale, "--upscalers", ups,
                            "--gt-ssaa", "--export-frames", str(base / name)], check=True, stdout=subprocess.DEVNULL)
        (base / "input").mkdir(); (base / "fsr3").mkdir(); (base / "native.tmp").mkdir()
        for i in range(a.frames):
            f = f"frame_{i:04d}"
            shutil.copy(base / f"lr/{f}_TAA.png", base / f"input/{f}.png")
            shutil.copy(base / f"hr/{f}_gt.png", base / f"native.tmp/{f}.png")
            shutil.copy(base / f"hr/{f}_FSR3_1.png", base / f"fsr3/{f}.png")
        (base / "native.tmp").rename(base / "native")
    ph = [("walk", 0, 40), ("turn", 40, 64), ("stop", 64, 88), ("strafe", 88, 120)]
    err = [luma(base / f"fsr3/frame_{i:04d}.png") - luma(base / f"native/frame_{i:04d}.png") for i in range(a.frames)]
    ps = [10 * np.log10(65025 / np.mean(e * e)) for e in err]
    fl = [np.mean(abs(y - x)) for x, y in zip(err, err[1:])]
    row = lambda p, f: " ".join(f"{n} {np.mean(p[s:e]):.3f}" for n, s, e in ph) + f" | all {np.mean(p):.3f} flicker {np.mean(f):.3f}"
    n = [luma(base / f"native/frame_{i:04d}.png") for i in range(a.frames)]
    def bicubic(i):
        im = Image.open(base / f"input/frame_{i:04d}.png").convert("RGB").resize((1920, 1080), Image.BICUBIC)
        return np.asarray(im).astype(np.float64) @ [0.299, 0.587, 0.114]
    be = [bicubic(i) - n[i] for i in range(a.frames)]
    print(scene, "bicubic", row([10 * np.log10(65025 / np.mean(e * e)) for e in be],
                                [np.mean(abs(y - x)) for x, y in zip(be, be[1:])]), flush=True)
    print(scene, "FSR3.1", row(ps, fl), flush=True)
    for name, tune in TUNES.items():
        tag = f"game_real_{scene}_{name}"
        subprocess.run([a.bench, "--native-frames", str(base / "native"), "--input-frames", str(base / "input"),
                        "--adapter", "5060", "--scales", "1.5", "--frames", str(a.frames), "--seq-warmup", "0",
                        "--methods", "alsr,seed spatial,catmull-rom,lanczos-3", "--out-dir", str(OUT / "game_real_results"), "--tag", tag],
                       check=True, stdout=subprocess.DEVNULL, env={**os.environ, "MOONSR_ALSR_TUNE": tune})
        fs = list(csv.DictReader(open(OUT / f"game_real_results/results/temporal_frames_t_{tag}.csv")))
        for m in dict.fromkeys(r["method"] for r in fs):
            R = [r for r in fs if r["method"] == m]
            print(scene, name, m, row([float(r["psnr_luma_db"]) for r in R], [float(r["flicker"]) for r in R if r["flicker"] not in ("", "nan")]),
                  "hybrid frames", sum(r.get("seed_model") == "4" for r in R), flush=True)
