#!/usr/bin/env python3
"""Generate a game-like camera path for the SR_Compare scenes (60 fps player movement).

The 24-frame dolly paths in make_bistro_camera_path.py move smoothly in one direction.  Real play
mixes motion types, and each stresses a different part of a temporal upscaler.  This path chains
them, at frame rate 60:

  walk     walk forward at --speed m/s with a small head bob (vertical sinusoid, 2 steps/s)
  turn     an eased look turn of --turn degrees (fast yaw, disocclusion at the screen edge)
  stop     the camera holds still (history accumulation, no new subpixel samples)
  strafe   an eased sideways step with a slight yaw back (parallax)

Phase lengths scale with --frames (default 120: 40 walk, 24 turn, 24 stop, 32 strafe).
Start poses come from make_bistro_camera_path.PRESETS so the camera starts inside each scene.

Example:
    python tools/benchmarks/make_game_camera_path.py --preset interior --frames 120 \
        --out benchmarks/output/sr_compare/camera_paths/game_interior_120.json
"""

import argparse
import json
import math
from pathlib import Path

from make_bistro_camera_path import PRESETS

FPS = 60.0


def normalize(v):
    n = math.sqrt(sum(c * c for c in v))
    return tuple(c / n for c in v)


def ease(t):
    return t * t * (3.0 - 2.0 * t)


def rotate_yaw(v, angle):
    c, s = math.cos(angle), math.sin(angle)
    return (c * v[0] + s * v[2], v[1], -s * v[0] + c * v[2])


def build(preset, frames, speed, turn_deg, strafe_m, bob_m):
    p = PRESETS[preset]
    start = p["start"]
    forward0 = normalize(p["forward"])
    flat = normalize((forward0[0], 0.0, forward0[2]))
    right = (-flat[2], 0.0, flat[0])
    n_walk = round(frames * 40 / 120)
    n_turn = round(frames * 24 / 120)
    n_stop = round(frames * 24 / 120)
    n_strafe = frames - n_walk - n_turn - n_stop
    turn = math.radians(turn_deg)
    path = []
    pos = list(start)
    yaw = 0.0
    step = speed / FPS
    for i in range(frames):
        t = i / FPS
        if i < n_walk:
            pos = [pos[k] + flat[k] * step for k in range(3)]
            bob = bob_m * math.sin(2.0 * math.pi * 2.0 * t)
        elif i < n_walk + n_turn:
            u = (i - n_walk + 1) / n_turn
            yaw = turn * ease(u)
            bob = 0.0
        elif i < n_walk + n_turn + n_stop:
            bob = 0.0
        else:
            u = (i - n_walk - n_turn - n_stop + 1) / n_strafe
            side = rotate_yaw(right, yaw)
            offset = strafe_m * ease(u) - strafe_m * ease(max(0.0, u - 1.0 / n_strafe))
            pos = [pos[k] + side[k] * offset for k in range(3)]
            yaw = turn * (1.0 - 0.25 * ease(u))
            bob = 0.0
        fwd = normalize(rotate_yaw(forward0, yaw))
        path.append({
            "position": [round(pos[0], 6), round(pos[1] + bob, 6), round(pos[2], 6)],
            "forward": [round(c, 6) for c in fwd],
            "up": [0.0, 1.0, 0.0],
        })
    return path


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--preset", required=True, choices=sorted(PRESETS))
    ap.add_argument("--frames", type=int, default=120)
    ap.add_argument("--speed", type=float, default=1.4, help="walk speed, m/s (default 1.4)")
    ap.add_argument("--turn", type=float, default=35.0, help="look turn, degrees (default 35)")
    ap.add_argument("--strafe", type=float, default=0.6, help="strafe distance, m (default 0.6)")
    ap.add_argument("--bob", type=float, default=0.015, help="head-bob amplitude, m (default 0.015)")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    if a.frames < 40:
        raise SystemExit("--frames must be at least 40")
    path = build(a.preset, a.frames, a.speed, a.turn, a.strafe, a.bob)
    out = Path(a.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(path, indent=1), encoding="utf-8")
    print(f"wrote {len(path)} poses to {out}")


if __name__ == "__main__":
    main()
