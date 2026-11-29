#!/usr/bin/env python3
"""Play a low-resolution PNG sequence in a fixed 1:1 window for capture tests.

This exists so MoonSR's real Windows Graphics Capture path can be exercised on
a known sequence: the window content is exactly one PNG at a time, the client
area is the input resolution, and the window title is stable for
`MoonSR.exe --test-source`.

Playback is ping-pong (0..N-1, N-2..1) so a short sequence can run for a long
time without a hard loop cut.  Every displayed frame is still one of the
original files, so recorded captures can be mapped back to a ground truth.

Example:
    python tools/benchmarks/lr_player.py \
        --frames-dir benchmarks/output/sr_compare/captures_boxes_exp1/input \
        --title "SR Compare LR Player" --fps 30
"""

import argparse
import ctypes
import sys
import tkinter as tk
from pathlib import Path

from PIL import Image, ImageTk


def enable_dpi_awareness() -> None:
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(2)  # PER_MONITOR_AWARE
    except Exception:
        try:
            ctypes.windll.user32.SetProcessDPIAware()
        except Exception:
            pass


def ping_pong(count: int):
    while True:
        for index in range(count):
            yield index
        for index in range(count - 2, 0, -1):
            yield index


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--frames-dir", required=True, type=Path)
    parser.add_argument("--title", default="SR Compare LR Player")
    parser.add_argument("--fps", type=float, default=30.0)
    parser.add_argument("--x", type=int, default=60)
    parser.add_argument("--y", type=int, default=60)
    args = parser.parse_args()

    files = sorted(args.frames_dir.glob("*.png"))
    if not files:
        print(f"error: no PNGs in {args.frames_dir}", file=sys.stderr)
        return 1
    sizes = {Image.open(path).size for path in files}
    if len(sizes) != 1:
        print(f"error: frames have mixed sizes: {sorted(sizes)}", file=sys.stderr)
        return 1
    width, height = sizes.pop()

    enable_dpi_awareness()
    root = tk.Tk()
    root.title(args.title)
    root.resizable(False, False)
    # geometry sets the client area, so WGC captures exactly width x height.
    root.geometry(f"{width}x{height}+{args.x}+{args.y}")
    root.configure(bg="black")
    label = tk.Label(root, borderwidth=0, highlightthickness=0, bg="black")
    label.pack(fill="both", expand=True)

    images = []
    for path in files:
        image = Image.open(path).convert("RGB")
        if image.size != (width, height):
            raise SystemExit(f"{path} is {image.size}, expected {(width, height)}")
        images.append(ImageTk.PhotoImage(image))

    frames = ping_pong(len(images))
    delay = max(1, int(round(1000.0 / max(1.0, args.fps))))

    def tick() -> None:
        label.configure(image=images[next(frames)])
        root.after(delay, tick)

    tick()
    print(f"player: {len(images)} frames, {width}x{height}, {args.fps:g} fps, title '{args.title}'", flush=True)
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
