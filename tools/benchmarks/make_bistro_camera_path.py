#!/usr/bin/env python3
"""Generate a deterministic camera path for the SR_Compare scenes.

SR_Compare's default orbit is centred on the procedural room (origin), which is
not representative for the asset scenes.  Presets are provided for the Bistro
exterior/interior, the stylized forest, and the synthetic particle and UI
stress scenes.

  exterior  the street start pose (-11.2, 4.6, 12.0) looking down -Z; dollies
            6 m with a small lateral sway and yaw.
  interior  the cafe pose (3.0, 1.7, 2.0) looking down -Z; stays clear of the
            tables and pans/straightens with a small lateral sway.
  forest    a 6 m dolly down the tree corridor at (0, 1.7, 12.0).
  particles a 3 m dolly through the smoke/rain volume at (0, 1.7, 6.0).
  ui        a near-static pan facing the HUD wall at (0, 1.9, 4.0).
  lab       a 0.4 m dolly facing the synthetic test chart at (0, 2.0, 2.0).

Example:
    python tools/benchmarks/make_bistro_camera_path.py --preset exterior \
        --out benchmarks/output/sr_compare/camera_paths/bistro_exterior_24.json
"""

import argparse
import json
import math
from pathlib import Path

# Keep these in sync with renderer/scene/SceneRegistry.cpp initialCameraPose().
PRESETS = {
    "exterior": {
        "start": (-11.2, 4.6, 12.0),
        "forward": (0.198, -0.015, -0.980),
        "distance": 6.0,
        "sway": 0.35,
        "yaw": 0.10,
    },
    "interior": {
        "start": (3.0, 1.7, 2.0),
        "forward": (0.0, -0.03, -1.0),
        "distance": 0.0,
        "sway": 0.18,
        "yaw": 0.06,
    },
    "forest": {
        "start": (0.0, 1.7, 12.0),
        "forward": (0.0, -0.02, -1.0),
        "distance": 6.0,
        "sway": 0.22,
        "yaw": 0.05,
    },
    "particles": {
        "start": (0.0, 1.7, 6.0),
        "forward": (0.0, -0.02, -1.0),
        "distance": 3.0,
        "sway": 0.25,
        "yaw": 0.06,
    },
    "ui": {
        "start": (0.0, 1.9, 4.0),
        "forward": (0.0, -0.02, -1.0),
        "distance": 0.0,
        "sway": 0.08,
        "yaw": 0.025,
    },
    "lab": {
        "start": (0.0, 2.0, 2.0),
        "forward": (0.0, 0.0, -1.0),
        "distance": 0.4,
        "sway": 0.10,
        "yaw": 0.02,
    },
}


def normalize(v):
    n = math.sqrt(sum(c * c for c in v))
    return tuple(c / n for c in v)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--preset", choices=sorted(PRESETS), default="exterior")
    parser.add_argument("--frames", type=int, default=24)
    parser.add_argument("--distance", type=float, default=None)
    parser.add_argument("--sway", type=float, default=None)
    parser.add_argument("--yaw", type=float, default=None)
    args = parser.parse_args()

    preset = PRESETS[args.preset]
    start = preset["start"]
    forward = normalize(preset["forward"])
    distance = preset["distance"] if args.distance is None else args.distance
    sway = preset["sway"] if args.sway is None else args.sway
    yaw = preset["yaw"] if args.yaw is None else args.yaw
    right = normalize((-forward[2], 0.0, forward[0]))
    up = (0.0, 1.0, 0.0)
    keys = []
    for i in range(args.frames):
        t = i / max(1, args.frames - 1)
        angle = 2.0 * math.pi * t
        offset = tuple(
            forward[c] * distance * t
            + right[c] * sway * math.sin(angle)
            + up[c] * 0.10 * math.sin(2.0 * angle)
            for c in range(3)
        )
        position = tuple(start[c] + offset[c] for c in range(3))
        direction = normalize(tuple(
            forward[c]
            + right[c] * yaw * math.cos(angle)
            + up[c] * -0.02 * math.sin(2.0 * angle)
            for c in range(3)
        ))
        keys.append({
            "position": [round(v, 6) for v in position],
            "forward": [round(v, 6) for v in direction],
            "up": [round(v, 6) for v in up],
        })

    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("w", encoding="utf-8") as handle:
        json.dump(keys, handle, indent=1)
        handle.write("\n")
    print(f"wrote {args.out} ({len(keys)} keys, {args.preset})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
