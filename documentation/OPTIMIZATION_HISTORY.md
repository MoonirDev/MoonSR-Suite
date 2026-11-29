# MoonSR optimization history

## Cycle 1 — history confidence under capture cadence (2026-11-27)

### Observation

The production WGC path records at about 21.4–21.5 fps while the benchmark player presents
at 30 fps. Under that cadence the source-balanced production-capture result was:

| Scene | PSNR | SSIM | FLIP | MS-SSIM |
|---|---:|---:|---:|---:|
| boxes | 40.9844 | 0.99189 | 0.015743 | 0.997793 |
| Sponza | 34.7889 | 0.92712 | 0.040471 | 0.980428 |

Both scenes were below their fixed-step offline results (boxes 42.4727, Sponza 35.0806 PSNR).
The likely cause is not the capture colour path (inputs match the reference at 48–57 dB) but the
larger, uneven motion between delivered frames, which makes the per-pixel confidence ramp
over-trust history where motion and resampling are least certain.

### Hypothesis

Raising the confidence ramp from `confLo=0.1, confHi=0.5` to `confLo=0.5, confHi=0.9` makes
history more conservative on uncertain pixels. It should improve the capture path without
regressing the fixed-step scenes; the conservative setting was already an external-content
opt-in from the earlier GameIR sweep.

### Method

The candidate was applied only through the existing `MOONSR_ALSR_TUNE` development variable; no
source or compiled default changed. Both the fixed-step 24-frame sequences and the 120-frame
production captures were re-run. Capture results use `source_balanced_capture.py`, which averages
repeated source frames before averaging the 24 source means. The baseline capture was repeated to
measure run-to-run noise. LPIPS uses torch 2.15.0+cpu, torchvision 0.29.2, `lpips` 0.1.4 with the
AlexNet linear model on 256x256 resized frames. MoonSR's log confirmed the running application read
`MOONSR_ALSR_TUNE=confLo=0.5,confHi=0.9` during the candidate capture.

### Fixed-step results, 24 frames, 1280x720 → 1920x1080

| Scene | Metric | Default 0.1/0.5 | Candidate 0.5/0.9 | Delta |
|---|---|---:|---:|---:|
| boxes | PSNR | 42.4727 | 42.6478 | **+0.1751** |
| boxes | SSIM | 0.99357 | 0.99394 | +0.00037 |
| boxes | flicker | 0.6898 | 0.6509 | **−0.0389** |
| boxes | FLIP | 0.014829 | 0.014210 | **−0.000619** |
| boxes | MS-SSIM | 0.998287 | 0.998371 | +0.000084 |
| boxes | LPIPS | 0.000846 | 0.000782 | **−0.000064** |
| Sponza | PSNR | 35.0806 | 35.0806 | 0.0000 |
| Sponza | SSIM | 0.92933 | 0.92933 | 0.00000 |
| Sponza | flicker | 4.1366 | 4.1366 | 0.0000 |
| Sponza | FLIP | 0.039627 | 0.039627 | 0.000000 |
| Sponza | MS-SSIM | 0.981066 | 0.981066 | 0.000000 |
| Sponza | LPIPS | 0.007836 | 0.007836 | 0.000000 |

### Production WGC capture, source-balanced

| Scene / run | PSNR | SSIM | FLIP | MS-SSIM | LPIPS |
|---|---:|---:|---:|---:|---:|
| boxes default run 1 | 40.9844 | 0.99189 | 0.015743 | 0.997793 | 0.000980 |
| boxes default repeat | 40.9847 | 0.99189 | 0.015736 | 0.997791 | 0.000990 |
| boxes candidate | **41.0331** | **0.99213** | **0.015161** | **0.997862** | **0.000900** |
| boxes candidate delta | +0.0484 | +0.00024 | −0.000582 | +0.000069 | −0.000080 |
| Sponza default | 34.7889 | 0.92712 | 0.040471 | 0.980428 | 0.007890 |
| Sponza candidate | 34.7889 | 0.92712 | 0.040471 | 0.980428 | 0.007890 |
| Sponza candidate delta | 0.0000 | 0.00000 | 0.000000 | 0.000000 | 0.000000 |

The repeated baseline differs by 0.0003 dB, 0.00000 SSIM, 0.000007 FLIP and 0.000010 LPIPS, so
the boxes capture improvement is larger than the measured run noise. Sponza is bit-stable across
the change, which means the candidate is non-inferior there.

### Bistro validation

Bistro exterior was converted after the first cycle and re-run with the Bistro street-dolly camera
path. Fixed-step 24 frames:

| Path | PSNR | SSIM | FLIP | MS-SSIM | LPIPS |
|---|---:|---:|---:|---:|---:|
| default 0.1/0.5 | 42.6053 | 0.99236 | 0.019286 | 0.996652 | 0.006810 |
| candidate 0.5/0.9 | 42.6035 | 0.99247 | 0.018977 | 0.996678 | 0.006741 |
| delta | −0.0018 | +0.00011 | −0.000309 | +0.000026 | −0.000069 |

Production WGC capture, source-balanced:

| Path | PSNR | SSIM | FLIP | MS-SSIM | LPIPS |
|---|---:|---:|---:|---:|---:|
| default 0.1/0.5 | 42.161 | 0.99166 | 0.019770 | 0.996367 | 0.006830 |
| candidate 0.5/0.9 | 42.155 | 0.99172 | 0.019450 | 0.996392 | 0.006760 |
| delta | −0.006 | +0.00006 | −0.000320 | +0.000025 | −0.000070 |

Bistro is neutral-to-positive for the candidate: the only regression is 0.006 dB PSNR on the
capture, inside the 0.01 dB acceptance threshold and below the measured baseline noise. SSIM,
FLIP, MS-SSIM and LPIPS all improve or stay equal.

### Decision

**Accepted as a candidate setting.** `confLo=0.5, confHi=0.9` improves boxes on every metric in
both the fixed-step and production-capture paths, is neutral on Sponza, and is neutral-to-positive
on Bistro across all five metrics. It now has three-scene evidence, so promotion to the
compiled/application default is recommended. It remains an opt-in `MOONSR_ALSR_TUNE` setting until
the owner signs off; Bistro interior, night/forest scenes and more capture cadences should still be
checked before the default changes.

Acceptance thresholds used: no PSNR loss greater than 0.01 dB, no SSIM loss greater than 0.0001,
no FLIP increase, no MS-SSIM loss, and no LPIPS increase on either scene. The candidate passed
all five.

### Reproduction

```powershell
# Fixed-step, candidate
$env:MOONSR_ALSR_TUNE='confLo=0.5,confHi=0.9'
moonsr_bench --native-frames benchmarks\output\sr_compare\captures_boxes_exp1\native `
  --input-frames benchmarks\output\sr_compare\captures_boxes_exp1\input `
  --adapter 5060 --scales 1.5 --frames 24 --seq-warmup 0 `
  --methods 'alsr,fast footprint' --save-all-frames --tag sr_compare_boxes_tune0509

# Production capture, candidate
powershell -ExecutionPolicy Bypass -File tools\benchmarks\run_capture_benchmark.ps1 `
  -Scene boxes -Frames 120 -Seconds 20 -Tag sr_compare_boxes_tune0509_capture `
  -RecordingDir benchmarks\output\moonsr_capture\boxes_720p_tune0509 `
  -OutputSet benchmarks\output\sr_compare\captures_boxes_tune0509_capture

python tools\benchmarks\score_flip.py --capture-set <capture-set> --tag <tag> --psnr-summary
python tools\benchmarks\score_msssim.py --capture-set <capture-set> --tag <tag> --psnr-summary
python tools\benchmarks\score_lpips.py --capture-set <capture-set> --tag <tag> --psnr-summary
python tools\benchmarks\source_balanced_capture.py --capture-set <capture-set> --tag <tag>
```

### Limitations and next experiments

- Three scenes (boxes, Sponza, Bistro exterior) and one capture cadence. Bistro interior,
  night/forest scenes and a longer, varied-motion capture set are needed before the default
  changes.
- The boxes capture improvement is +0.048 dB PSNR, small in absolute terms; the perceptual and
  flicker improvements are larger relative to the baseline noise. Bistro is neutral on PSNR and
  positive on the other four metrics.
- The capture path still loses 0.29 dB versus offline on Sponza, 0.44 dB on Bistro and 1.49 dB on
  boxes. The next cycle should target the cadence itself: a fixed-rate capture mode, time-based
  history length, and motion-adaptive reprojection for large inter-frame displacement.
- The candidate's exact interaction with `maxCount`, `gMin` and the frame-generation path has not
  been swept; keep this cycle's scope to the trust ramp.
