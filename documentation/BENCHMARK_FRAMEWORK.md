# MoonSR upscaling benchmark framework

Status: framework baseline with vendor, offline MoonSR and production-capture runs, 2026-11-27.
Branch: `benchmark/upscaling-framework`. The benchmark binaries were built from this working tree;
the final bench source fingerprint and commit are recorded in Measurement identity below. The earlier
GameIR/trust measurements used `45088b12cfd7822d`; the default 108/108 matrix and 3/3 replay were
bit-identical to `c9f3e979a2e20b8d`.

## Selected framework: SR_Compare

[SR_Compare](https://github.com/Tyuwwe/SR_Compare) is the best fit among the candidates:

- MIT-licensed original source; third-party SDKs and assets keep their own licences.
- Vulkan renderer with deterministic fixed-camera bench, fixed frame count, GPU timing,
  frame-time/FPS statistics, VRAM reporting, CSV export, and live PSNR/SSIM in compare mode.
- Deferred PBR renderer with clustered lights, CSM/spot shadows, GTAO, SSR/planar reflections,
  volumetric fog, HDR, transparency, glTF animation/skinning, motion vectors, depth, LOD and
  occlusion culling.
- Scenes: built-in `boxes`, `ssrlab`, Sponza, Bistro exterior, Bistro interior (converted from the
  source FBX), Bistro night (exterior geometry with a night preset), a CC0 stylized forest, a
  synthetic transparent-particle stress scene, a synthetic UI/text stress scene, and a synthetic
  reconstruction chart (Siemens star, checkerboards, zone plate, line pitches, text, gradients).
- Upscalers: TAA, FSR 1/2/3.1, XeSS, DLSS 4.5 presets K/L/M (requires a free NVIDIA Developer
  application id), Arm NSS, SGSR 1/2. DLSS and XeSS are closed DLLs; FSR is MIT.
- 200% SSAA ground truth at native display resolution.

Rejected or deferred:

- A new renderer from scratch would duplicate SR_Compare's deterministic scene, motion-vector,
  depth, vendor-SDK and metric plumbing.
- NVIDIA Streamline/Sample and the DLSS SDK are integration vehicles, not a renderer.
- Unigine/3DMark offer quick deterministic synthetic scenes but no matched LR/GT/vendor capture
  pipeline and limited frame export.
- GameIR remains the offline game-engine GT dataset, not a vendor integration framework.

## Two benchmark categories

**Category A — production capture comparison.** MoonSR consumes only composited low-resolution
frames through its window-capture path. Vendor upscalers use their engine integrations. This is
the primary product-facing number.

**Category B - controlled reconstruction research.** MoonSR experimental paths may receive
engine depth, motion vectors, exposure and reactive masks. Results from Category B are not
presented as production capture results.

The first Category B input is depth-guided history rejection. `AlsrDepthInput` carries
source-resolution current/previous R32F depth, near/far planes, a relative threshold and a
reversed-Z flag. When both views are supplied, `alsr_depth_gate_ps.hlsl` copies the image-based
motion field and zeroes confidence where the reprojected previous depth is nearer than the current
depth (the moving-foreground-over-revealed-background case). Reproject reads that gated copy; the
original motion field still drives the area/update passes and debug views. Point sampling of the
previous depth avoids mixing both surfaces at silhouettes. The production WGC path supplies no
depth, so this path remains opt-in and offline.

## Existing MoonSR pipeline

The repository already has:

- `moonsr_bench --temporal`: deterministic 1080p synthetic matrix, nine sequences, two scales,
  point/area input, PSNR/SSIM/flicker, per-pass GPU timing, CSV/JSON.
- `moonsr_bench --native-frames`: recorded native sequences with area-downsampled input (HD2
  aligned replay).
- `moonsr_bench --capture-set`: matched `input/`, `native/`, `moonsr/` and optional
  `dlss/`, `fsr/`, `xess/` PNG sets.
- GameIR external dataset check: 32-frame `dynamic_town01/00` sequence, 1920x1440 native,
  area-downsampled 1.5x/2x; the candidate trails Seed Spatial by 0.7393/0.6934 dB, and trust
  threshold tuning narrows that gap at the cost of thin_pan area.

## SR_Compare integration path

1. Build SR_Compare with FSR, XeSS and TAA first; add DLSS once an NVIDIA Developer application
   id is available. Use `boxes` for the first deterministic run, then Sponza and Bistro.
2. Add a capture adapter that saves synchronized low-resolution input, native/SSAA ground truth,
   depth, motion vectors and vendor outputs for a fixed camera path. SR_Compare currently saves
   a final-frame screenshot; a frame-sequence export is required and is the first integration
   patch.
3. Feed the low-resolution sequence to MoonSR's production capture path for Category A, and to
   the offline `--capture-set` scorer for quick iteration.
4. Add Category B inputs (depth/motion/exposure/reactive) behind an explicit experimental flag.
5. Import the SR_Compare CSV/JSON and generated images into
   `benchmarks/output/sr_compare/<scene>/` and keep MoonSR results alongside them.

## Build state and blockers

- SR_Compare checkout: `sr_compare` next to the MoonSR checkout (separate
  clone, not committed to MoonSR). Its scene/integration work is on local branch
  `benchmark/upscaling-framework` (`cb1e9bf`, `fdcbf11`, `22b138e`); the text diffs are mirrored
  under `tools/benchmarks/patches/`.
- SDKs fetched: FSR 1.1.4 host components, FSR 3.1.6 via SDK 2.4.0 `ffx_upscale` provider
  (headers + signed Vulkan DLLs), XeSS 3.0.2, Streamline 2.14.16, SDL3, ImGui, cgltf, stb.
- Vulkan SDK 1.4.363.0 installed at `C:\VulkanSDK\1.4.363.0`; CMake found it and compiled the
  shaders with `glslc`/`glslangValidator`.
- Configured with `SR_WITH_DLSS=OFF`, `SR_WITH_SGSR=OFF`, `SR_WITH_NSS=OFF`; FSR and XeSS are
  enabled. The GUI required a local guard around `sl_dlss` so it links without Streamline; the
  patch is in the external checkout.
- Build succeeded: `build/app/Release/sr_compare.exe`.
- `sr_compare viewer --list-upscalers` reports: `fsr1`, `fsr2`, `fsr3legacy`, `fsr3`, `taa`,
  `xess`; `fsr3` is the SDK 2.4.0 FSR 3.1.6 provider.
- Streamline is now **2.14.16** (`include/sl_version.h` 2.14/16) and the SR_Compare tree rebuilds
  with DLSS still off. DLSS remains disabled until an NVIDIA Developer application id is supplied
  and the DLSS plugin is built. Sponza is fetched from the Khronos glTF sample assets. The Bistro
  archive is downloaded, extracted and converted; see the Bistro asset section below. `boxes`
  needs no external assets.
- The MoonSR application is D3D11 with a window-capture pipeline; SR_Compare is Vulkan. Direct
  in-framework MoonSR integration needs a Vulkan plugin or an interop bridge, so the first
  milestone uses SR_Compare for synchronized LR/GT/vendor generation and MoonSR offline scoring.

### Bistro asset

The NVIDIA Bistro archive (894,377,473 bytes) was downloaded, extracted to
`..\sr_compare\assets\bistro_src\Bistro_v5_2` (1.6 GB, 633 textures), and converted with
SR_Compare's `scripts/convert_bistro_v2.py` under Blender 5.3.0. The converter rebuilds Principled
baseColor/normal/ORM/emissive links, flips the DirectX normal G channel, neutralizes empty ORM AO,
injects occlusion, and applies Bistro's glass/alpha rules instead of a generic FBX export.

Output: `..\sr_compare\assets\bistro\BistroExterior.gltf`, 0.92 GB, 409 files, 406 images,
132 materials, 132 normal maps, 131 ORM/occlusion links, 8 BLEND and 10 MASK materials, 1 KHR
punctual light. The conversion report flagged 131 expected ORM PNGs as missing from the exporter
and `normal_pngs_flipped: 0`, so the normal G-flip still needs a visual check; the scene otherwise
loads and renders.

Smoke test, 2 frames, 1280x720 → 1920x1080 with 200% SSAA GT: TAA 33.49 dB / 0.9852. The
24-frame vendor matrix and MoonSR rows are reported below.

The first 24-frame pass used SR_Compare's generic orbit around the procedural room origin, which is
not aligned with the Bistro street: the view ended in a near-static, heavily fogged frame with a
72 dB final PSNR. That pass is superseded. `tools/benchmarks/make_bistro_camera_path.py` now writes a
24-key street dolly starting at the registry's Bistro pose (`-11.2, 4.6, 12.0`), moving 6 m along
the street with a small lateral sway and yaw. The golden-hour preset's volumetric fog is kept: with
`--no-volfog` the street is almost black because the preset relies on the fog for scattering, so
the fog is part of the asset's lighting, not a scoring artifact. The reported matrix uses the
Bistro path and fog.

24 frames, 1280x720 → 1920x1080, Bistro exterior street dolly:

| Method | PSNR | SSIM | FLIP | MS-SSIM | LPIPS |
|---|---:|---:|---:|---:|---:|
| FSR 3.1 | **43.425** | **0.99310** | 0.01957 | **0.996982** | 0.007031 |
| XeSS | 43.332 | 0.99246 | 0.02395 | 0.996796 | 0.007109 |
| FSR 1 (unjittered) | 43.144 | 0.99270 | 0.01920 | 0.996829 | **0.006110** |
| Seed Lanczos-3 | 42.956 | 0.99274 | 0.01831 | 0.996754 | 0.006530 |
| FSR 2 | 42.955 | 0.99203 | 0.02019 | 0.996674 | 0.006431 |
| Seed Spatial | 42.751 | 0.99273 | **0.01823** | 0.996764 | 0.006510 |
| MoonSR | 42.605 | 0.99236 | 0.01929 | 0.996652 | 0.006810 |
| TAA | 41.064 | 0.99050 | 0.02266 | 0.995940 | 0.008472 |

Bistro is the hardest scene for the temporal candidate to date: FSR 3.1, XeSS and input-matched
FSR 1 all lead MoonSR, and Seed Spatial/Lanczos are also ahead on PSNR. MoonSR is above TAA and
close to FSR 2, but 0.54 dB below FSR 1, so Milestone 1 is not met on Bistro. LPIPS puts FSR 1
first (0.00611); FLIP puts Seed Spatial first (0.01823), with MoonSR 0.01929 between FSR 1 and
FSR 3.1. The jittered FSR 1 pass scored better than the unjittered one on this scene, so the table
uses the input-matched unjittered result. The dense golden-hour fog lowers contrast, but disabling
it makes the street nearly black, so it stays enabled.

The Bistro row was also re-run with FSR 3.1.6: PSNR moved from 43.4199 to 43.4254 (+0.0055 dB),
FLIP stayed 0.019570, MS-SSIM 0.996981 -> 0.996982 and LPIPS 0.007031. The current capture set is
`captures_sr_compare_bistro_exterior_fsr316`; `captures_sr_compare_bistro_exterior_exp1` holds the
3.1.4 baseline for regression comparison.

Bistro production WGC capture, 120 recorded frames, source-balanced:

| Path | PSNR | SSIM | FLIP | MS-SSIM | LPIPS |
|---|---:|---:|---:|---:|---:|
| Offline fixed-step | 42.605 | 0.99236 | 0.01929 | 0.996652 | 0.00681 |
| Production WGC capture | 42.161 | 0.99166 | 0.01977 | 0.996367 | 0.00683 |
| FSR 1 vendor, same GT | 43.144 | 0.99270 | 0.01920 | 0.996829 | 0.00611 |

The production path loses 0.44 dB PSNR, 0.00070 SSIM, 0.00048 FLIP, 0.00029 MS-SSIM and 0.00002
LPIPS versus offline. The capture is 0.98 dB below input-matched FSR 1 on Bistro. The `0.5/0.9` candidate
improves the Bistro capture to 42.155 PSNR / 0.99172 SSIM / 0.01945 FLIP / 0.996392 MS-SSIM /
0.00676 LPIPS (neutral PSNR, better perceptual and temporal metrics); see
`documentation/OPTIMIZATION_HISTORY.md`.

Bistro interior production WGC capture, 120 recorded frames (24/24 sources, input match 56.91 dB):

| Path | PSNR | SSIM | FLIP | MS-SSIM | LPIPS |
|---|---:|---:|---:|---:|---:|
| Offline fixed-step | 30.178 | 0.89255 | 0.06028 | 0.965968 | 0.00728 |
| Production WGC capture | 30.075 | 0.89011 | 0.06125 | 0.965244 | 0.00748 |
| FSR 1 vendor, same GT | 30.170 | 0.89546 | 0.05847 | 0.965981 | 0.00709 |

The interior production path loses 0.103 dB PSNR, 0.00244 SSIM, 0.00097 FLIP, 0.00072 MS-SSIM and
0.00020 LPIPS versus offline. It is 0.095 dB below input-matched FSR 1 by PSNR but behind on SSIM,
FLIP, MS-SSIM and LPIPS, so the interior capture is a near-tie in PSNR and not parity overall.

Bistro night production WGC capture, 120 recorded frames (24/24 sources):

| Path | PSNR | SSIM | FLIP | MS-SSIM | LPIPS |
|---|---:|---:|---:|---:|---:|
| Offline fixed-step | 35.068 | 0.98978 | 0.01393 | 0.994930 | 0.01153 |
| Production WGC capture | 34.796 | 0.98894 | 0.01456 | 0.994770 | 0.01145 |
| FSR 1 vendor, same GT | 34.992 | 0.98960 | 0.01439 | 0.994880 | 0.01197 |

Night loses 0.272 dB PSNR and 0.00084 SSIM versus offline, and 0.196 dB versus FSR 1. It is also
behind FSR 1 on FLIP and MS-SSIM, but ahead on LPIPS (0.01145 vs 0.01197). The capture effect is
larger than on interior, so night is not a parity result either; the LPIPS lead is reported rather
than used to claim parity.

Forest, particles, UI and lab production WGC captures, 120 recorded frames each (24/24 sources,
source-balanced):

| Scene | Path | PSNR | SSIM | FLIP | MS-SSIM | LPIPS |
|---|---|---:|---:|---:|---:|---:|
| Forest | Offline fixed-step | 36.121 | 0.96940 | 0.03881 | 0.988157 | 0.00505 |
| Forest | Production WGC | 35.774 | 0.96711 | 0.04001 | 0.987481 | 0.00529 |
| Forest | FSR 1 vendor | 36.163 | 0.96952 | 0.03855 | 0.988206 | 0.00436 |
| Particles | Offline fixed-step | 39.429 | 0.99012 | 0.01767 | 0.996038 | 0.00266 |
| Particles | Production WGC | 39.185 | 0.98954 | 0.01848 | 0.995756 | 0.00272 |
| Particles | FSR 1 vendor | 39.634 | 0.99053 | 0.01965 | 0.996072 | 0.00273 |
| UI/text | Offline fixed-step | 31.112 | 0.98626 | 0.02109 | 0.995494 | 0.00378 |
| UI/text | Production WGC | 30.981 | 0.98553 | 0.02269 | 0.995253 | 0.00352 |
| UI/text | FSR 1 vendor | 32.067 | 0.98588 | 0.02250 | 0.996032 | 0.00267 |
| Lab chart | Offline fixed-step | 23.602 | 0.90487 | 0.03123 | 0.972435 | 0.01173 |
| Lab chart | Production WGC | 23.683 | 0.90537 | 0.03139 | 0.973117 | 0.01075 |
| Lab chart | FSR 1 vendor | 23.664 | 0.90863 | 0.02999 | 0.973021 | 0.01151 |

Forest production loses 0.346 dB / 0.00229 SSIM versus offline and 0.389 dB versus FSR 1, worse on
every metric. Particles loses 0.244 dB versus offline and 0.449 dB versus FSR 1, but its production
FLIP (0.01848) beats FSR 1 (0.01965) and LPIPS is effectively tied (0.00272 vs 0.00273); PSNR and
SSIM remain behind. UI production is now **31.220** (offline 31.528) and 0.847 dB below FSR 1 after
the sparse-text seed selector described below cut the deficit from 1.086 dB; it is not parity yet.
Lab production is **23.678**, 0.014 dB above FSR 1 on PSNR; it also beats FSR 1 on MS-SSIM (0.973108
vs 0.973021) and LPIPS (0.01077 vs 0.01151), while trailing on SSIM and FLIP. Production MC
coverage/excess is 0.979/0.000227 (night), 0.988/0.000500 (forest), 0.977/0.000273 (particles),
0.987/0.000435 (UI), 0.947/0.000473 (interior) and 0.994/0.000018 (lab). These production MC
numbers treat consecutive recorded frames as consecutive; the ping-pong reversals make a small
number of pairs inconsistent, so they are approximate and the offline fixed-step MC table remains
the primary temporal comparison.

Across the nine production captures, MoonSR is within 0.1 dB of input-matched FSR 1 on Sponza and
Bistro interior, within 0.2 dB on night, and 0.014 dB above on the lab chart; after the sparse-text
seed selector it is 0.847 dB behind on UI, and still behind on boxes, Bistro exterior, forest and
particles. No matched in-game capture establishes vendor parity yet; the offline and production
tables are kept separate for that reason.

### High-frequency history fallback, 2026-11-27

The UI and lab deficits came from history being kept on low-motion, high-detail content. The reproject
pass now measures the 3x3 luma range and, on low-motion scenes, rejects history in the
`0.10..0.45` band (upper cutoff `0.80`) in favour of the single-frame seed. The scene gate uses the
smoothed `FramePairInfo.meanMotionPx`: full fallback below 6 px, fully off above 8 px. The defaults
are enabled (`detailTrust=1`) and can be overridden with `MOONSR_ALSR_TUNE`.

| Scene | PSNR base | PSNR fallback | dPSNR | dSSIM | dFLIP | dMS-SSIM | dLPIPS |
|---|---:|---:|---:|---:|---:|---:|---:|
| UI/text | 31.1123 | 31.5280 | +0.4157 | +0.00091 | +0.000221 | +0.000246 | -0.000271 |
| Lab chart | 23.6021 | 23.7967 | +0.1946 | +0.00288 | -0.000813 | +0.001175 | -0.000986 |
| Particles | 39.429 | 39.429 | 0.000 | 0.00000 | 0.000000 | 0.000000 | 0.000000 |
| Forest | 36.1207 | 36.1207 | 0.000 | 0.00000 | 0.000000 | 0.000000 | 0.000000 |
| Bistro interior | 30.1776 | 30.1776 | 0.000 | 0.00000 | 0.000000 | 0.000000 | 0.000000 |
| Bistro night | 35.068 | 35.068 | 0.000 | 0.00000 | 0.000000 | 0.000000 | 0.000000 |

UI gains 0.42 dB and 0.00027 LPIPS; the lab chart gains 0.19 dB and now beats input-matched FSR 1 on
PSNR (23.797 vs 23.664), MS-SSIM (0.973610 vs 0.973021) and LPIPS (0.010748 vs 0.011509), while
still trailing FSR 1 on SSIM and FLIP.

Production WGC rerun with the fallback enabled (same 120-frame captures, source-balanced): UI rises
from 30.662 to **30.981** (+0.319 dB), lab from 23.513 to **23.683** (+0.170 dB), while interior
(30.075) and forest (35.774) stay within 0.012 dB of their prior captures. Lab production now beats
FSR 1 on PSNR (23.683 vs 23.664), MS-SSIM (0.973117 vs 0.973021) and LPIPS (0.01075 vs 0.01151);
UI production is still 1.086 dB below FSR 1. The four higher-motion scenes are unchanged at the
printed precision in the offline runs, so the fallback is a targeted UI/lab fix rather than a global
quality trade.

A follow-up diagnostic on the single-frame seed found the remaining UI headroom is seed selection,
not history: `Seed Covariance` scores **32.048** on UI offline and **32.041** on the UI production
set, versus 31.728/31.719 for `Seed Spatial` and 31.528/30.981 for the current fallback. On the lab
chart the same covariance seed drops to 23.075 versus 23.703 for Spatial, so a per-scene or per-pixel
seed choice is required; simply switching the global seed would trade UI for lab.

### Sparse-text seed selection, 2026-11-28

The frame generator already classifies 4x4 cells as textured when their source std dev exceeds 4
levels for the scene-cut statistic. `FramePairInfo.texturedFraction` now exposes that count
(both flow directions, normalised by the cell count; `statsValid` marks a completed readback). UI
measures 0.105 and the lab chart 0.278, so the upscaler can choose a seed per frame without a second
GPU reduction:

- smoothed `texturedFraction < 0.15` **and** smoothed `meanMotionPx < 6` selects the hybrid seed;
- otherwise the requested seed (Spatial by default) is unchanged.

The hybrid seed evaluates the Spatial and Covariance reconstructions and blends 70% covariance /
30% Spatial (`seedBlend=0.70`). Pure covariance scores slightly lower on UI and raises flicker,
FLIP and LPIPS; the blend is the better point on both axes. The gate is smoothed over four pairs,
so a frame cannot alternate seeds. All three constants are exposed through `MOONSR_ALSR_TUNE`
(`seedTexturedMax`, `seedMotionMax`, `seedBlend`), and the bench CSV records
`pair_textured_fraction`, `pair_mean_motion_px` and `seed_model` (0 Spatial, 4 Hybrid).

Matched offline 24-frame A/B (selector off -> on, same frames and seeds):

| Scene | PSNR off | PSNR on | dPSNR | Flicker off | Flicker on | Seed-blend ms off/on |
|---|---:|---:|---:|---:|---:|---:|
| UI/text | 31.528 | **31.789** | +0.261 | 1.264 | 1.272 | 0.092 / 0.199 |
| Lab chart | 23.797 | 23.797 | 0.000 | 7.266 | 7.266 | 0.055 / 0.055 |
| Particles | 39.429 | 39.429 | 0.000 | 0.770 | 0.770 | — |
| Forest | 36.121 | 36.121 | 0.000 | 2.163 | 2.163 | — |
| Bistro interior | 30.178 | 30.178 | 0.000 | 5.368 | 5.368 | — |
| Bistro night | 35.068 | 35.068 | 0.000 | 0.899 | 0.899 | — |

The pure covariance seed reached 31.763 offline on UI but with flicker 1.312; the 70% blend gains
another 0.026 dB and lowers flicker to 1.272. The lab chart and the four higher-motion scenes do not
enter the gate, so their output is bit-identical. The only cost is the extra seed evaluation on
sparse-text frames: the seed-blend pass rises from 0.092 to 0.199 ms at 720p -> 1080p on the RTX 5060.

Production WGC A/B on the same 120-frame UI capture set (source-balanced; off capture reproduces the
prior 30.981 baseline):

| Scene | Selector | PSNR | SSIM | FLIP | MS-SSIM | LPIPS |
|---|---|---:|---:|---:|---:|---:|
| UI/text | off | 30.979 | 0.98552 | 0.02266 | 0.995247 | 0.003526 |
| UI/text | hybrid | **31.220** | **0.98586** | 0.02359 | 0.995180 | 0.003643 |
| Lab chart | off (prior) | 23.683 | 0.90537 | 0.03139 | 0.973117 | 0.01075 |
| Lab chart | hybrid | 23.678 | 0.90510 | 0.03141 | 0.973108 | 0.01077 |

UI gains 0.24 dB in the reproducible production capture, but FLIP (+0.00094), MS-SSIM (-0.000067)
and LPIPS (+0.00012) regress slightly. One earlier production run reached 31.71, but two fresh runs
reproduce 31.22, so the earlier value is treated as an outlier (the app process was reused across
captures). The matched offline A/B remains the conservative quality attribution: +0.261 dB with
flicker 1.264 -> 1.272. UI remains 0.847 dB below input-matched FSR 1 (32.067) and 1.935 dB below
FSR 3.1 (33.155); the previous FSR 1 deficit was 1.086 dB. The lab chart's small production deltas
are capture-to-capture noise; the matched offline A/B is exactly unchanged.

### Category B depth gate, 2026-11-27

The optional depth input was run on the same 24-frame capture sets with the same seed and threshold
0.2. Positive dPSNR is better; negative dFLIP/dLPIPS is better.

| Scene | PSNR base | PSNR depth | dPSNR | dSSIM | dFLIP | dMS-SSIM | dLPIPS |
|---|---:|---:|---:|---:|---:|---:|---:|
| UI/text | 31.1123 | 31.1127 | +0.0004 | +0.000000 | -0.000001 | +0.000000 | -0.000001 |
| Lab chart | 23.6021 | 23.6020 | -0.0001 | -0.000020 | +0.000003 | -0.000004 | -0.000003 |
| Bistro interior | 30.1776 | 30.1734 | -0.0042 | +0.000140 | -0.000080 | +0.000059 | -0.000014 |
| Forest | 36.1207 | 36.1174 | -0.0033 | +0.000020 | -0.000190 | +0.000012 | -0.000021 |

The gate is effectively neutral on UI and the lab chart, where true disocclusion is rare. On Bistro
interior and forest it trades about 0.004 dB PSNR for slightly better SSIM, FLIP, MS-SSIM and
LPIPS (forest: FLIP -0.00019, LPIPS -0.000021). Forest's motion-compensated temporal excess also
drops from 0.000593 to 0.000535 (peak 0.001106 to 0.000937), so the gain is temporal stability as
well as perceptual; interior's MC excess is a near-tie (0.001899 to 0.001912). That is a
stability/detail trade rather than a PSNR win; the implementation is kept opt-in and the production
capture path still supplies no depth. The GPU self-test constructs alternating near/far depth and
asserts that the gate changes the output versus no depth and is deterministic across runs
(`[PASS] temporal: Category B depth gate rejects history, changes the output and stays deterministic`).

### Remaining scene classes, 2026-11-27

Six scenes were added to close the missing-scene gap. Five are game-like environments; the sixth
is a synthetic reconstruction chart. All use the same 24-frame, 1280x720 -> 1920x1080, 200% SSAA
GT pipeline and the same FSR 3.1.6 / XeSS 3.0.2 plugins.

| Scene | Method | PSNR | SSIM | FLIP | MS-SSIM | LPIPS |
|---|---|---:|---:|---:|---:|---:|
| Bistro interior | XeSS | **31.133** | 0.89851 | 0.05900 | **0.969568** | 0.00749 |
| Bistro interior | FSR 3.1 | 30.922 | **0.90029** | **0.05807** | 0.969228 | 0.00726 |
| Bistro interior | Seed Spatial | 30.235 | 0.89585 | 0.05907 | 0.965995 | 0.00724 |
| Bistro interior | FSR 2 | 30.192 | 0.89469 | 0.05908 | 0.967354 | 0.00735 |
| Bistro interior | MoonSR | 30.178 | 0.89255 | 0.06028 | 0.965968 | 0.00728 |
| Bistro interior | FSR 1 | 30.170 | 0.89546 | 0.05847 | 0.965981 | **0.00709** |
| Bistro interior | TAA | 29.717 | 0.89254 | 0.06044 | 0.966194 | 0.00928 |
| Bistro night | XeSS | **35.660** | **0.99035** | 0.01820 | **0.994985** | 0.01330 |
| Bistro night | FSR 2 | 35.311 | 0.98957 | 0.01504 | 0.994980 | 0.01252 |
| Bistro night | Seed Spatial | 35.239 | 0.98998 | **0.01288** | 0.994858 | 0.01165 |
| Bistro night | MoonSR | 35.068 | 0.98978 | 0.01393 | 0.994930 | **0.01153** |
| Bistro night | FSR 1 | 34.992 | 0.98960 | 0.01439 | 0.994880 | 0.01197 |
| Bistro night | FSR 3.1 | 34.052 | 0.98970 | 0.01498 | 0.994372 | 0.01658 |
| Bistro night | TAA | 31.923 | 0.98582 | 0.01864 | 0.992134 | 0.02040 |
| Forest | XeSS | **36.307** | 0.96946 | 0.03860 | **0.988474** | 0.00491 |
| Forest | FSR 1 | 36.163 | 0.96952 | 0.03855 | 0.988206 | **0.00436** |
| Forest | FSR 3.1 | 36.160 | 0.96861 | 0.04140 | 0.988269 | 0.00489 |
| Forest | MoonSR | 36.121 | 0.96940 | 0.03881 | 0.988157 | 0.00505 |
| Forest | Seed Spatial | 36.117 | **0.96971** | **0.03652** | 0.988200 | 0.00466 |
| Forest | FSR 2 | 35.967 | 0.96722 | 0.04072 | 0.988369 | **0.00398** |
| Forest | TAA | 35.223 | 0.96124 | 0.04570 | 0.985822 | 0.00568 |
| Particles/transparency | FSR 1 | **39.634** | **0.99053** | 0.01965 | 0.996072 | 0.00273 |
| Particles/transparency | XeSS | 39.587 | 0.99004 | 0.01868 | 0.995877 | 0.00282 |
| Particles/transparency | FSR 3.1 | 39.519 | 0.98979 | 0.02024 | 0.995788 | 0.00284 |
| Particles/transparency | Seed Spatial | 39.464 | 0.99039 | **0.01576** | **0.996140** | **0.00262** |
| Particles/transparency | MoonSR | 39.429 | 0.99012 | 0.01767 | 0.996038 | 0.00266 |
| Particles/transparency | FSR 2 | 38.812 | 0.98866 | 0.02163 | 0.995383 | 0.00300 |
| Particles/transparency | TAA | 37.466 | 0.98532 | 0.02529 | 0.994162 | 0.00419 |
| UI/text | FSR 3.1 | **33.155** | 0.99017 | 0.02434 | **0.997139** | 0.00295 |
| UI/text | XeSS | 33.058 | **0.99022** | 0.02142 | 0.997016 | 0.00312 |
| UI/text | FSR 2 | 32.206 | 0.98805 | 0.02468 | 0.996499 | 0.00319 |
| UI/text | FSR 1 | 32.067 | 0.98588 | 0.02250 | 0.996032 | **0.00267** |
| UI/text | Seed Spatial | 31.728 | 0.98666 | **0.02025** | 0.995731 | 0.00334 |
| UI/text | MoonSR | 31.528 | 0.98717 | 0.02131 | 0.995740 | 0.00351 |
| UI/text | TAA | 29.655 | 0.98017 | 0.03099 | 0.993454 | 0.00544 |
| Lab chart | MoonSR | **23.797** | 0.90775 | 0.03042 | **0.973610** | **0.01075** |
| Lab chart | Seed Spatial | 23.703 | **0.90913** | 0.03093 | 0.973125 | 0.01214 |
| Lab chart | FSR 1 | 23.664 | 0.90863 | **0.02999** | 0.973021 | 0.01151 |
| Lab chart | FSR 2 | 23.631 | 0.90614 | 0.03176 | 0.972405 | 0.01285 |
| Lab chart | FSR 3.1 | 23.136 | 0.89848 | 0.03513 | 0.969618 | 0.01482 |
| Lab chart | XeSS | 23.054 | 0.89579 | 0.03507 | 0.968575 | 0.01517 |
| Lab chart | TAA | 22.782 | 0.89211 | 0.03721 | 0.967047 | 0.01677 |

Motion-compensated temporal excess (`temporal_excess_mc_mean`, lower is better) from the same capture
sets:

| Scene | FSR 1 | FSR 2 | FSR 3.1 | TAA | XeSS | MC coverage |
|---|---:|---:|---:|---:|---:|---:|
| Bistro interior | 0.004301 | 0.001782 | 0.000565 | 0.000542 | 0.000295 | 0.972 |
| Bistro night | 0.000589 | 0.000232 | 0.000123 | 0.000071 | 0.000142 | 0.995 |
| Forest | 0.001203 | 0.000877 | 0.000116 | 0.000020 | 0.000439 | 0.9995 |
| Particles/transparency | 0.001365 | 0.000790 | 0.000445 | 0.000509 | 0.000346 | 0.998 |
| UI/text | 0.001583 | 0.000299 | 0.000434 | 0.000212 | 0.000088 | 0.999 |
| Lab chart | 0.000000 | 0.000038 | 0.000000 | 0.000000 | 0.000000 | 1.000 |

MoonSR's offline rows (same capture sets, real ScalePass shaders, Seed Spatial as the
single-frame ablation):

| Scene | MoonSR PSNR / SSIM / FLIP / LPIPS | Seed Spatial PSNR / SSIM / FLIP / LPIPS |
|---|---|---|
| Bistro interior | 30.178 / 0.89255 / 0.06028 / 0.00728 | 30.235 / 0.89585 / 0.05907 / 0.00724 |
| Bistro night | 35.068 / 0.98978 / 0.01393 / 0.01153 | 35.239 / 0.98998 / 0.01288 / 0.01165 |
| Forest | 36.121 / 0.96940 / 0.03881 / 0.00505 | 36.117 / 0.96971 / 0.03652 / 0.00466 |
| Particles/transparency | 39.429 / 0.99012 / 0.01767 / 0.00266 | 39.464 / 0.99039 / 0.01576 / 0.00262 |
| UI/text | 31.528 / 0.98717 / 0.02131 / 0.00351 | 31.728 / 0.98666 / 0.02025 / 0.00334 |
| Lab chart | 23.797 / 0.90775 / 0.03042 / 0.01075 | 23.703 / 0.90913 / 0.03093 / 0.01214 |

The new scenes confirm that MoonSR is competitive with FSR 1 on interior (30.18 vs 30.17 dB),
night (35.07 vs 34.99), forest (36.12 vs 36.16) and particles (39.43 vs 39.63), and leads LPIPS
on the night scene (0.01153 vs FSR 1's 0.01197). It trails XeSS by 0.96 dB on interior and 0.19 dB
on forest, and on night it is fourth by PSNR behind XeSS, FSR 2 and its own Seed Spatial ablation.
On particles, MoonSR is fifth by PSNR but second by FLIP and LPIPS behind Seed Spatial. The
temporal path does not beat Seed Spatial by PSNR on interior, night, particles or UI (forest is a
0.004 dB tie, and the lab chart is now above Seed), so the temporal gain remains scene-dependent;
both rows stay visible instead of reporting only the better one. The UI/text scene is still the
clearest weakness (31.53 dB, 0.54 below FSR 1 and 1.63 below FSR 3.1), but the fallback cut the
deficit by 0.42 dB. On the synthetic lab chart MoonSR is now 0.13 dB above FSR 1 and 0.09 dB above
its Seed Spatial ablation, so the chart no longer reproduces the earlier failure.

Scene construction and limitations:

- **Bistro interior** is converted from `BistroInterior.fbx` with the existing Blender
  `scripts/convert_bistro_v2.py`; the source DDS set is staged as a PNG cache because Blender
  5.3's DDS loader leaves some images without a size. The final glTF has 71 materials, 213
  images and 4 authored point lights. The point-light intensities are scaled by 0.001 because
  the FBX values are authored for a different unit system; the interior preset disables the
  exterior sun/fog and uses a low IBL fill. Capture set:
  `captures_sr_compare_bistro_interior_exp1`.
- **Bistro night** reuses the exterior geometry with a night preset (dim cool moon, low IBL, cool
  fog, warm practical lights). It is rendered with manual exposure 16, because the night scene
  would otherwise be nearly black. Capture set: `captures_sr_compare_bistro_night_exp1`.
- **Forest** uses a CC0 jungle-tree GLB (Grab3D) instanced 108 times with deterministic
  positions/scales/rotations in Blender. The trees are static; the scene moves only the camera.
  This is a synthetic stylized forest, not a game forest asset. Capture set:
  `captures_sr_compare_forest_exp1`.
- **Particles/transparency** is a synthetic glTF with smoke, rain, sparks, glass panels and
  emissive fixtures. Particle nodes carry deterministic glTF translation animations, so motion
  vectors include object motion as well as camera motion. Capture set:
  `captures_sr_compare_particles_exp1`.
- **UI/text** is a synthetic emissive-geometry HUD: title, small text rows, minimap, crosshair,
  health/energy bars and icons. The text is geometry rather than a composited post-upscale HUD,
  so every upscaler sees the same text edges. Capture set: `captures_sr_compare_ui_exp1`.
- **Lab** is a single emissive quad carrying a 2048x1024 chart generated by
  `scripts/make_lab_scene.py`: Siemens star, nested checkerboards, zone plate, 1-8 px line pitches,
  slanted edge, text at 6-30 px, gradients, colour patches, repeated patterns and noise. No
  lighting, fog or tone-map excursion is used. Capture set: `captures_sr_compare_lab_exp1`.

The new scenes are evidence for scene-class coverage, not a claim that every vendor handles
transparency or UI identically. In particular the forest has no animated foliage and the UI scene
does not model a post-upscale HUD composition path; both are documented follow-ups rather than
silent substitutions. All six new scenes now have both offline fixed-step and production WGC
captures.

Scene-class coverage against the benchmark brief:

| Class | Implemented | Gaps |
|---|---|---|
| A urban | Bistro exterior and interior (buildings, signs, glass, reflections, tables), boxes | no vehicles, pedestrians, power lines or fences |
| B forest | stylized forest, 108 instanced trees, camera path | static foliage, no dense grass or moving branches |
| C high-speed | Sponza fast camera move, boxes with two animated boxes | no fast vehicles or sudden direction changes |
| D night | Bistro night (practical lights, cool fog, wet look) | no neon signs or HDR highlights; SDR export |
| E particles | synthetic smoke, rain, sparks, glass, emissive fixtures | no fire, snow or water simulation |
| F UI/text | synthetic HUD, minimap, crosshair, small text geometry | no post-upscale HUD composition path |
| G synthetic lab | SR_Compare `lab` test chart plus `moonsr_bench --temporal`, `--aa`, `--aa-suite`, `--relief`, `--motion-depth` | vendor and MoonSR chart rows measured; synthetic MoonSR-only suites still outside SR_Compare |

The gaps are listed rather than filled by renaming an existing scene; for example the stylized
forest is not presented as a dense game forest, and the UI geometry is not presented as a
composited HUD.

Bistro performance, SR_Compare bench at 1280x720 → 1920x1080, 60 frames / 10 warm-up:

| Algorithm | Upscale ms | Frame ms | FPS |
|---|---:|---:|---:|
| FSR 1 | 0.133 | 3.28 | 305.0 |
| TAA | 0.152 | 3.31 | 302.4 |
| FSR 2 | 0.527 | 3.68 | 272.0 |
| FSR 3 | 0.581 | 3.73 | 268.0 |
| XeSS | 1.411 | 4.57 | 218.8 |

MoonSR's own temporal bench reports 0.856 ms GPU time for the Bistro sequence (Seed Spatial 0.163,
Seed Lanczos 0.553). The two timing methods are not directly interchangeable; the vendor numbers
come from SR_Compare's isolated upscale pass and MoonSR's from its bench pass timestamps. Vendor
CSV: `..\sr_compare\build\bench_bistro_720p.csv`.

### First vendor performance baseline

`sr_compare bench --scene boxes --upscalers taa,fsr1,fsr2,fsr3,xess --frames 120 --warmup 30
--output 1920x1080 --render-scale 0.6667 --out build/bench_boxes_720p.csv`

720p → 1080p, RTX 5060, boxes scene:

| Algorithm | Upscale pass ms | Frame ms | FPS | 1% low FPS |
|---|---:|---:|---:|---:|
| TAA | 0.1555 | 1.0513 | 951.2 | 699.5 |
| FSR 1 | 0.1388 | 1.0148 | 985.4 | 761.6 |
| FSR 2 | 0.5778 | 1.4792 | 676.0 | 572.1 |
| FSR 3 | 0.6299 | 1.5460 | 646.8 | 502.9 |
| XeSS | 1.535 | 2.47 | 404.2 | 325.2 |

The CSV is `sr_compare\build\bench_boxes_720p.csv`.
The box scene is a small procedural scene, so these are framework/vendor plumbing numbers, not
a final game-workload budget.

### First vendor quality baseline

`SR_METRIC_STDOUT=1 sr_compare compare --scene boxes --upscalers ... --frames 120 --output
1920x1080 --render-scale 0.6667 --gt-ssaa --screenshot ...`

720p → 1080p, boxes, 200% SSAA ground truth, final-frame luma PSNR/SSIM:

| Algorithm | PSNR | SSIM |
|---|---:|---:|
| TAA | 40.63 | 0.9930 |
| FSR 1 | 44.11 | 0.9958 |
| FSR 2 | 41.71 | 0.9933 |
| FSR 3.1 | 42.62 | 0.9946 |
| XeSS | **44.21** | 0.9957 |

Compare mode truncates to four columns, so FSR2 and XeSS were measured in separate runs. The
FSR 3.1 timing row is from the 3.1.4 host-component baseline; the quality tables below were
refreshed with 3.1.6, but the performance baseline has not yet been re-timed. The run also reports
Vulkan validation warnings about a clear image missing `VK_IMAGE_USAGE_TRANSFER_DST_BIT`; the
metrics and screenshots are produced, but the clear-path warning should be fixed before treating
the sequence export as production-ready.

The boxes scene is easy for all algorithms; these numbers validate the vendor integration, not
the final game-like quality ranking. Sponza and Bistro are measured in the sections below.

### Synchronized export and same-domain scoring

SR_Compare was extended with `--export-frames <dir>`: per frame it writes the low-resolution
color as PNG (tonemapped with the LR exposure), the native/SSAA ground truth as PNG, the LR depth
as raw R32F `.bin`, the LR motion vectors as raw RG16F `.bin`, and an `export.json` with
dimensions/formats. The export supports per-algorithm frames in the same directory, e.g.
`frame_0007_FSR3_1.png`. The vendor runs used a fixed `--exposure 1.0` so every sequence shares
one exposure and tonemap.

`tools/benchmarks/make_capture_set.py` assembles those flat exports into the capture-set layout:
`native/`, `input/`, `motion/` (RG16F), `depth/` (R32F), `export.json`, and one directory per
algorithm with identical frame names. MoonSR's bench then scores every directory through the same
luma PSNR/SSIM/flicker code. Duplicate method labels across the two SR_Compare passes are
byte-compared; when separate Vulkan submissions differ by only isolated low-LSB rounding (at most
5e-4 of channels and a maximum channel delta of 8), the first copy is kept with a warning. Any
larger difference still aborts the capture-set assembly. `motion/` and `depth/` are side data and
are skipped by the variant scanner.

```powershell
python tools\benchmarks\make_capture_set.py `
  --out benchmarks\output\sr_compare\captures_boxes_exp1 `
  --gt-export benchmarks\output\sr_compare\boxes_exp1_unjittered `
  --vendor-dir benchmarks\output\sr_compare\boxes_exp1_vendor_fsr `
  --vendor-dir benchmarks\output\sr_compare\boxes_exp1_vendor_xess

moonsr_bench --capture-set benchmarks\output\sr_compare\captures_boxes_exp1 `
  --tag sr_compare_boxes_exp1
```

The vendor metrics printed by SR_Compare itself use its internal buffers and differ from this
PNG-domain pass by about 1–3 dB, so the console numbers are not mixed into the comparison below.
Within the table every algorithm, including MoonSR, is scored on the same 8-bit tonemapped LR
and GT frames with the same metric code.

The temporal bench can emit the same capture-set layout directly with `--save-all-frames`. For a
recorded sequence it writes `native/`, `input/`, and one directory per method under
`benchmarks/output/captures/<tag>/<sequence>_<scale>x_<mode>/`, so the offline MoonSR rows can also
be scored with FLIP and compared frame by frame:

```powershell
moonsr_bench --native-frames benchmarks\output\sr_compare\captures_boxes_exp1\native `
  --input-frames benchmarks\output\sr_compare\captures_boxes_exp1\input `
  --adapter 5060 --scales 1.5 --frames 24 --seq-warmup 0 `
  --methods 'seed spatial,seed lanczos-3,alsr,fast footprint' `
  --save-all-frames --tag sr_compare_boxes_exp1_saved
```

`tools/benchmarks/run_moonsr_offline.ps1 -Scene <scene>` wraps the whole step: it runs the
recorded-sequence bench, copies the MoonSR and Seed Spatial outputs into the capture set as
`moonsr/` and `seed_spatial/`, then re-scores PSNR/SSIM, FLIP, MS-SSIM, LPIPS and the temporal
analysis with the vendor columns. `-DepthReject <relative>` enables both the optional `_mcd`
analysis columns and the Category B history gate; the latter is selected for a separate comparison
run with `-OnlyMoonSR -MethodName moonsr_depth -OutputTag <tag>_depth`, which leaves the baseline
`moonsr/` column in place. The bench flags are
`--depth-frames <capture-set>\depth --depth-reject 0.2 [--depth-near 0.1 --depth-far 1000]`.

24 frames, 1280x720 → 1920x1080, boxes (mean over frames; FSR1 unjittered is the input-matched
spatial reference):

| Method | PSNR | SSIM | Flicker |
|---|---:|---:|---:|
| FSR 1 (unjittered) | **43.9661** | 0.99504 | 0.6079 |
| FSR 1 (jittered) | 43.9743 | 0.99511 | 0.6097 |
| XeSS | 43.2085 | 0.99438 | 0.6972 |
| Seed Spatial | 43.1360 | 0.99468 | 0.5670 |
| Seed Lanczos-3 | 43.1350 | 0.99450 | 0.5730 |
| MoonSR | 42.4730 | 0.99357 | 0.6900 |
| Fast/Pooled footprint | 42.4750 | 0.99357 | 0.6900 |
| FSR 2 | 41.5220 | 0.99247 | 0.8281 |
| FSR 3.1 | 41.0318 | 0.99242 | 0.8366 |
| TAA | 39.3968 | 0.99028 | 1.0405 |

The boxes vendor matrix was rerun on 2026-11-27 with the SDK 2.4.0 `ffx_upscale` provider pinned to
FSR 3.1.6. The FSR 3.1 row changed by only 0.0011 dB PSNR (41.0318 versus 41.0307 for 3.1.4); FLIP
(0.021014), MS-SSIM (0.997535) and LPIPS (0.002451) are unchanged at the reported precision. The
capture set is `benchmarks/output/sr_compare/captures_sr_compare_boxes_fsr316` and the comparison
CSV is `benchmarks/output/results/comparison_sr_compare_boxes_fsr316.csv`.

24 frames, 1280x720 → 1920x1080, Sponza:

| Method | PSNR | SSIM | Flicker |
|---|---:|---:|---:|
| Seed Lanczos-3 | **35.2750** | 0.93067 | 4.0720 |
| MoonSR | 35.0810 | 0.92933 | 4.1370 |
| Seed Spatial | 35.0810 | 0.92933 | 4.1370 |
| FSR 1 (unjittered) | 34.8814 | 0.92883 | 4.2440 |
| FSR 1 (jittered) | 34.8522 | 0.92856 | 4.2562 |
| TAA | 33.5518 | 0.91584 | 5.1072 |
| XeSS | 33.5234 | 0.89099 | 5.4440 |
| FSR 3.1 | 33.5162 | 0.91253 | 5.1919 |
| FSR 2 | 33.0621 | 0.91375 | 5.4318 |
| Fast/Pooled footprint | 35.0510 | 0.92957 | 4.1460 |

The Sponza vendor matrix was re-run with FSR 3.1.6 as well, so every column in the Sponza table
now comes from the same capture set. PSNR for FSR 3.1 moved from 33.5151 to 33.5162 (+0.0011 dB),
SSIM from 0.91252 to 0.91253 and flicker from 5.1921 to 5.1919; FLIP stayed 0.053039. The fresh
FSR 1 column also updates its MS-SSIM/LPIPS values (0.981147/0.007805) from the earlier table.
The capture set is `captures_sr_compare_sponza_fsr316`.

Interpretation:

- On **Sponza**, offline MoonSR is 0.20 dB above input-matched FSR1 and 1.5-2.0 dB above TAA/
  FSR2/FSR3.1/XeSS; FLIP and LPIPS are near-ties (0.03963 vs 0.04032 and 0.007836 vs 0.007805). This
  is the first sample where Milestone 1 (surpass conventional spatial upscalers) is met offline; the
  production capture is 0.06 dB below FSR1 after source balancing, so Milestone 1 is not yet met
  end-to-end.
- On **boxes**, offline MoonSR is 1.49 dB below FSR1 and 0.74 dB below XeSS, while above FSR2/
  FSR3/TAA; the production capture is 2.99 dB below FSR1. FLIP reverses the vendor order (MoonSR
  0.01483 and its capture 0.01574 beat FSR1 0.01688 and XeSS 0.01707), but LPIPS does not
  (MoonSR 0.000846 vs FSR1 0.000706). Seed Spatial closes most of the PSNR gap (0.83 dB below
  FSR1) and leads both FLIP and LPIPS, so the temporal path is not the limiting factor on this
  easy, high-contrast scene.
- On **Bistro exterior**, FSR 3.1 (43.43), XeSS (43.33) and FSR 1 (43.14) lead MoonSR (42.61
  offline, 42.16 capture); MoonSR is above TAA and close to FSR 2. Milestone 1 is not met on
  Bistro, and the production capture is 0.98 dB below FSR 1. LPIPS puts FSR 1 first; FLIP prefers
  Seed Spatial.
- The ranking is scene-dependent, so no vendor-parity claim is made. XeSS has the lowest Sponza
  SSIM despite a mid-table PSNR, which is a reminder that one metric is not sufficient.

### Perceptual checks (FLIP, MS-SSIM and LPIPS)

The official NVIDIA `flip-evaluator` 1.7 (BSD-3-Clause) scores the same exported frames in LDR
mode at the default 67 pixels per degree; lower is better. `tools/benchmarks/score_flip.py` writes
per-frame and summary CSVs and joins them with the PSNR/SSIM table.

| Scene | Method | FLIP mean |
|---|---|---:|
| boxes | Seed Spatial | **0.01308** |
| boxes | Seed Lanczos-3 | 0.01308 |
| boxes | MoonSR | 0.01483 |
| boxes | Fast/Pooled footprint | 0.01483 |
| boxes | MoonSR production capture (source-balanced) | 0.01574 |
| boxes | FSR 1 (unjittered) | 0.01688 |
| boxes | XeSS | 0.01707 |
| boxes | FSR 2 | 0.02031 |
| boxes | FSR 3.1 | 0.02101 |
| boxes | TAA | 0.02605 |
| Sponza | Seed Lanczos-3 | **0.03941** |
| Sponza | MoonSR | 0.03963 |
| Sponza | Seed Spatial | 0.03963 |
| Sponza | Fast/Pooled footprint | 0.03975 |
| Sponza | FSR 1 (unjittered) | 0.04032 |
| Sponza | MoonSR production capture (source-balanced) | 0.04047 |
| Sponza | FSR 2 | 0.05074 |
| Sponza | TAA | 0.05101 |
| Sponza | XeSS | 0.05196 |
| Sponza | FSR 3.1 | 0.05304 |

The metric agrees with PSNR on Sponza (MoonSR offline beats FSR 1; the capture is a near-tie) but
disagrees on boxes: offline MoonSR is 0.01483 versus FSR 1's 0.01688, and even the production
capture (0.01574) beats every vendor method, despite MoonSR's lower PSNR/SSIM there. The boxes
PSNR gap is therefore concentrated in small structural errors that FLIP weights less, not in a
wholesale perceptual loss. This is why both metric families are reported.

MS-SSIM is computed by `tools/benchmarks/score_msssim.py` on the luma plane: 11-tap Gaussian
window (sigma 1.5), five scales with 2x2 average downsampling, standard weights, higher is better.
It uses the same capture-set layout and can join the combined CSV. A boxes frame was validated
against `pytorch-msssim` 1.0.0: 0.998769 versus 0.998796 for the same luma pair.

| Scene | Method | MS-SSIM |
|---|---|---:|
| boxes | FSR 1 (unjittered) | **0.998591** |
| boxes | Seed Spatial | 0.998536 |
| boxes | Seed Lanczos-3 | 0.998498 |
| boxes | MoonSR | 0.998287 |
| boxes | XeSS | 0.998234 |
| boxes | FSR 2 | 0.997984 |
| boxes | MoonSR production capture (source-balanced) | 0.997793 |
| boxes | FSR 3.1 | 0.997535 |
| boxes | TAA | 0.996502 |
| Sponza | Seed Lanczos-3 | **0.981265** |
| Sponza | FSR 1 (unjittered) | 0.981147 |
| Sponza | MoonSR | 0.981066 |
| Sponza | Seed Spatial | 0.981066 |
| Sponza | MoonSR production capture (source-balanced) | 0.980428 |
| Sponza | FSR 2 | 0.972408 |
| Sponza | TAA | 0.971204 |
| Sponza | FSR 3.1 | 0.970107 |
| Sponza | XeSS | 0.966320 |

MS-SSIM puts FSR 1 (0.981147) and MoonSR (0.981066) within 8.1e-5 of each other on Sponza, so
they are effectively tied; FSR 1 leads on boxes, and the production capture is slightly behind on
Sponza.

LPIPS uses the AlexNet linear model (`lpips` 0.1.4, torch 2.15.0+cpu, torchvision 0.29.2) on
256x256 resized RGB frames; lower is better. `tools/benchmarks/score_lpips.py` writes per-frame and
summary CSVs and joins all five metrics.

| Scene | Method | LPIPS |
|---|---|---:|
| boxes | Seed Lanczos-3 | **0.000679** |
| boxes | Seed Spatial | 0.000687 |
| boxes | FSR 1 (unjittered) | 0.000706 |
| boxes | MoonSR | 0.000846 |
| boxes | FSR 2 | 0.000970 |
| boxes | MoonSR production capture (source-balanced) | 0.000980 |
| boxes | XeSS | 0.001148 |
| boxes | FSR 3.1 | 0.002451 |
| boxes | TAA | 0.002670 |
| Sponza | FSR 1 (unjittered) | **0.007805** |
| Sponza | Seed Lanczos-3 | 0.007806 |
| Sponza | MoonSR | 0.007836 |
| Sponza | MoonSR production capture (source-balanced) | 0.007890 |
| Sponza | FSR 2 | 0.017060 |
| Sponza | XeSS | 0.018121 |
| Sponza | FSR 3.1 | 0.018447 |
| Sponza | TAA | 0.018967 |

LPIPS puts FSR 1, Seed Lanczos-3 and MoonSR within 3.1e-5 of each other on Sponza (0.007805,
0.007806 and 0.007836), so the three are effectively tied there; FSR 1 leads clearly on boxes. On
boxes FLIP favours MoonSR while LPIPS favours FSR 1, so the two perceptual metrics disagree; both
are reported rather than selecting the more flattering one.

The optimization cycle that uses all five metrics is documented in
`documentation/OPTIMIZATION_HISTORY.md`.

`tools/benchmarks/analyze_capture_set.py` adds the artifact pass: per-frame FLIP and LPIPS spatial
heatmaps, worst-frame rankings, worst 8x8 regions in output pixels, and temporal FLIP. Temporal
FLIP is the FLIP between consecutive presented frames; the matching GT temporal FLIP is reported
beside it and `temporal_excess = max(0, output_temporal_flip - gt_temporal_flip)` isolates the part
not explained by scene motion.

When the capture set contains `motion/frame_NNNN.bin` (copied from SR_Compare's RG16F
current->previous UV export), the analyzer also reprojects the previous output and GT through the
motion field and reports `temporal_flip_mc`, `temporal_gt_flip_mc`,
`temporal_excess_mc = max(0, temporal_flip_mc - temporal_gt_flip_mc)` and
`mc_valid_fraction`. FLIP is evaluated only over pixels whose previous UV stays inside the frame;
the mean is taken over that valid mask, so low-coverage frames cannot look artificially good. The
mask is reported per frame and as `mc_valid_fraction_mean` in the summary. This is an explicit
motion-compensated temporal signal; it does not yet reject internal disocclusions with depth.
Outputs:

- `benchmarks/output/heatmaps/<tag>/flip_*.png`, `lpips_*.png`, `flip_mc_*.png`
- `benchmarks/output/heatmaps/<tag>/flip_mean_*.png`, `regions/*.png`
- `benchmarks/output/results/analysis_<tag>_{frames,worst,regions,summary}.csv`
- `benchmarks/output/reports/analysis_<tag>.html`

The Benchmark page runs this pass as part of **Full benchmark**. The **Worst artifact** combo is
populated from the matching worst/regions CSVs and **Open artifact** opens the selected heatmap or
region crop; **Open analysis report** opens the HTML report.

`make_capture_set.py` copies `motion/*.bin`, `depth/*.bin` and `export.json` into the capture set.
The vendor runner passes `--ignore-duplicate fsr1` because FSR1 is intentionally replaced by the
unjittered reference after assembly, so its two jittered cross-pass renders need not match.

First motion-compensated pass (24 frames; `temporal_excess_mc_mean`, lower is better):

| Scene | Variant | MC excess mean | MC coverage |
|---|---|---:|---:|
| boxes | FSR 1 | 0.000360 | 0.863 |
| boxes | FSR 2 | 0.000368 | 0.863 |
| boxes | FSR 3.1 | 0.000410 | 0.863 |
| boxes | TAA | 0.000000 | 0.863 |
| boxes | XeSS | 0.000166 | 0.863 |
| Sponza | FSR 1 | 0.001778 | 0.416 |
| Sponza | FSR 2 | 0.003073 | 0.416 |
| Sponza | FSR 3.1 | 0.001413 | 0.416 |
| Sponza | TAA | 0.002850 | 0.416 |
| Sponza | XeSS | 0.002989 | 0.416 |
| Bistro exterior | FSR 1 | 0.000000 | 0.995 |
| Bistro exterior | FSR 2 | 0.000056 | 0.995 |
| Bistro exterior | FSR 3.1 | 0.000068 | 0.995 |
| Bistro exterior | TAA | 0.000046 | 0.995 |
| Bistro exterior | XeSS | 0.000099 | 0.995 |

Sponza's low coverage is real for this fast camera move: many previous-frame coordinates leave the
frame, so only the valid subset contributes. TAA's zero excess means its MC FLIP was at or below
the GT MC FLIP on every sampled frame; it is not a claim of perfect temporal reconstruction.
Depth rejection (`_mcd`) is applied in the analysis only: MoonSR's production capture path still
has no depth input, so the depth-tested columns are a Category B measurement aid, not evidence that
the production upscaler consumed depth. With a 0.1 relative threshold the depth-tested pass keeps
99.1-99.3% of the motion-valid pixels on particles/UI, 96.0% on night, 90.7% on interior and 80.5%
on forest; the lower forest/interior coverage is depth discontinuity at foliage and glass
silhouettes. MoonSR's excess moves from 0.001899 to 0.001975 (interior), 0.000064 to 0.000030
(night), 0.000593 to 0.000623 (forest), 0.000606 to 0.000608 (particles) and 0.001097 to 0.001033
(UI). The ranking is unchanged, so the depth pass is reported as a validity guard rather than a
score booster.

Limitations: temporal vendor upscalers receive engine jitter while MoonSR's production path
receives only composited frames; FSR1 (spatial, input-matched) is the cleanest reference. The
vendor frames are 8-bit SDR PNGs, so HDR/highlight behavior is not represented yet.

The `--export-frames` patch lives in the external SR_Compare checkout; a copy is saved at
`tools/benchmarks/patches/sr_compare_export.patch`. Apply it in the SR_Compare checkout with
`git apply` before rebuilding. The scene changes (night/interior presets, forest/particles/UI/lab
generators and Bistro PNG staging) are in `tools/benchmarks/patches/sr_compare_scenes.patch`, and
the camera near/far export metadata update is in
`tools/benchmarks/patches/sr_compare_export_metadata.patch`. The local SR_Compare clone is on
branch `benchmark/upscaling-framework` with those changes committed; generated scene assets remain
git-ignored and are rebuilt by the scripts in `sr_compare/scripts/`. `--input-frames` and
`--capture-set` are in MoonSR's `tools/bench`.

### Category A production capture: WGC → MoonSR → present

The offline `--input-frames` path is an approximation of Category A. The actual production path
was exercised with a test-only hook on the real app:

1. `tools/benchmarks/lr_player.py` shows the exported 1280x720 LR PNGs 1:1 in a window titled
   `SR Compare LR Player`, at 30 fps, ping-ponging so a 24-frame sequence runs continuously
   without a hard loop cut.
2. `MoonSR.exe` is started with `--test-autostart --test-source "SR Compare LR Player"`,
   the ALSR scaler, frame generation off, cursor/counter off, sharpness 0, and the new
   `--test-record <dir> --test-record-frames 120` hook. The engine captures the player window
   with Windows Graphics Capture, upscales to the 1920x1080 output, presents, and the diagnostic
   recorder saves paired `in_*.png` (captured source) and `out_*_real.png` (presented output).
3. `tools/benchmarks/score_capture_recording.py` matches every captured input to the reference
   LR frame by content (not timing), drops torn/partial captures below 30 dB match, and builds a
   capture set with the matching GT and the real output. The shared scorer then computes the
   metrics.

The whole flow is automated by
`tools/benchmarks/run_capture_benchmark.ps1 -Scene boxes|sponza|bistro|bistro_interior|bistro_night|forest|particles|ui|lab`;
it starts the player, runs the MoonSR test capture, stops the player, assembles the capture set,
scores it, and prints the raw and source-balanced summary CSV paths. The runner now rejects a
recording that produced less than 90% of the requested frames, so a GPU-memory failure cannot be
scored silently as a one-frame result. The matching motion/depth/export
metadata are copied
into the production set, so the runner also computes FLIP, MS-SSIM, LPIPS and the temporal analysis
instead of only PSNR/SSIM. Depth rejection is not applied to production recordings: their frames are
matched by content and may repeat or reverse with ping-pong playback, so the exported motion/depth
pair does not describe the recorded frame order. The script was validated end-to-end on boxes
(60 frames, 40.7194 dB mean, input match
50.54 dB mean).

Boxes, 120 recorded frames, capture ran at 21.4 fps:

| Path | PSNR | SSIM | Flicker | FLIP | Notes |
|---|---:|---:|---:|---:|---|
| Production WGC capture, raw frame mean | 41.1060 | 0.99204 | 0.7882 | 0.01572 | min 39.3901, final 39.8428 |
| Production WGC capture, source-balanced | 40.9842 | 0.99189 | — | 0.01574 | repeats averaged per source first |
| Offline input-frames | 42.4730 | 0.99357 | 0.6900 | — | fixed one frame per source |
| FSR 1 vendor, same GT | 43.9743 | 0.99511 | 0.6097 | 0.01693 | input-matched spatial reference |
| XeSS vendor, same GT | 43.2085 | 0.99438 | 0.6972 | 0.01707 | temporal, engine jitter |

Sponza, 119 scored frames (one torn capture skipped), capture ran at 21.5 fps:

| Path | PSNR | SSIM | Flicker | FLIP | Notes |
|---|---:|---:|---:|---:|---|
| Production WGC capture, raw frame mean | 35.0649 | 0.93078 | 4.2987 | 0.03941 | min 24.0277, final 43.8374 |
| Production WGC capture, source-balanced | 34.7890 | 0.92712 | — | 0.04047 | repeats averaged per source first |
| Offline input-frames | 35.0810 | 0.92933 | 4.1370 | — | fixed one frame per source |
| FSR 1 vendor, same GT | 34.8522 | 0.92856 | 4.2562 | 0.04057 | input-matched spatial reference |
| XeSS vendor, same GT | 33.5234 | 0.89099 | 5.4440 | 0.05196 | temporal, engine jitter |

The WGC capture does not deliver exactly one frame per source: latest-wins and the ping-pong
player repeat some source frames and skip others. Raw frame averaging therefore over-weights the
frames that happened to be captured more often. `tools/benchmarks/source_balanced_capture.py`
averages each source frame's repeats first and then averages the 24 source means; those are the
rows used for comparison. The correction is small on boxes (0.12 dB) and larger on Sponza
(0.28 dB), and it changes the conclusion.

Captured inputs match the reference LR frames at 48–57 dB, so the colour path is close but not
bit-exact. The recorder deliberately stalls the pipeline on every frame and WGC uses latest-wins,
so the capture cadence (21.4–21.5 fps) is below the player's 30 fps and motion steps are uneven.
Against the offline path, source-balanced PSNR drops by 1.49 dB on boxes and 0.29 dB on Sponza.
Against input-matched FSR 1, the production capture is 2.99 dB below on boxes and 0.06 dB below on
Sponza — effectively tied on Sponza, so the offline +0.20 dB result does not survive the capture
path yet. FLIP tells a more favourable story: the capture's 0.01574 on boxes is better than FSR 1's
0.01693, and Sponza's 0.04047 is essentially equal to FSR 1's 0.04057, despite the PSNR/SSIM
losses. The PSNR loss is therefore concentrated in small structural errors that FLIP weights less,
not in a wholesale perceptual collapse.

This is a real production-path result, not a synthetic vendor run: it exercises WGC capture, ALSR
history, the scale pass and presentation. The cadence sensitivity is a concrete optimization target
and a reason to add a fixed-rate capture mode for benchmark runs.

The first optimization cycle against this path is documented in
`documentation/OPTIMIZATION_HISTORY.md`. Candidate `confLo=0.5, confHi=0.9` improved the boxes
production capture by +0.048 dB PSNR, +0.00024 SSIM, −0.00058 FLIP, +0.000069 MS-SSIM and
−0.000080 LPIPS, was neutral on Sponza, and also improved fixed-step boxes by +0.175 dB. A repeated baseline capture
differed by only 0.0003 dB, so the capture effect is above run noise. Bistro validation passed
(neutral PSNR, better perceptual and temporal metrics). The candidate remains opt-in; the
application default stays `0.1/0.5` pending owner approval and more scenes/cadences.

### MoonSR benchmark page

The application now has a dedicated **Benchmark** navigation page (`src/app/benchmark.*`,
`pages.cpp`, `main_window.cpp`). It is wired to the same capture-set CLI and CSVs used by the
scripts, rather than adding a second scoring implementation:

- **Quick benchmark** runs `moonsr_bench.exe --capture-set <selected> --out-dir
  benchmarks/output --tag gui_quick_<timestamp>`. The page then loads
  `capture_set_<tag>_summary.csv`.
- **Full benchmark** runs the same capture-set pass, then `score_flip.py`, `score_msssim.py`,
  `score_lpips.py --psnr-summary` and `analyze_capture_set.py --depth-reject 0.1` for the selected
  set. It loads `comparison_<tag>.csv` and writes the heatmap/worst-frame analysis.
- **Open analysis report** opens `reports/analysis_<tag>.html` for the loaded full result.
- **Worst artifact** lists rank-1 worst frames/regions from the matching `analysis_<tag>_worst.csv`
  and `analysis_<tag>_regions.csv`; **Open artifact** opens the selected heatmap or region crop,
  and **Open full frame** opens the variant output frame behind that entry when the comparison CSV
  lets the page resolve its capture set.
- **Compare upscalers** loads the newest comparison associated with the selected capture set, or
  the newest history entry.
- **History** lists `comparison_*.csv` and `capture_set_*_summary.csv` under
  `benchmarks/output/results`, newest first, and reloads the selected one.
- **Export HTML report** writes a self-contained table plus a copy of the CSV to
  `benchmarks/output/reports/`, then opens it (except in automated test mode).
- **Refresh** re-scans capture sets and result history, so files generated by the external
  scripts appear without restarting MoonSR.
- New result rows carry a `capture_set` column, so history shows which native/input/method set a
  run scored instead of only its tag.

The page detects `moonsr_bench.exe` beside the application or in `build/alsr-m0-verify/bin`. If it
is missing, the page explains that a developer checkout/build is required and disables the run
buttons; normal scaling is unaffected. Results are displayed as one row per variant (PSNR, SSIM,
flicker, FLIP, MS-SSIM, LPIPS) plus a summary card.

Automated test hooks:

```powershell
MoonSR.exe --test-page benchmark --test-benchmark quick
MoonSR.exe --test-page benchmark --test-benchmark full
MoonSR.exe --test-page benchmark --test-benchmark export
```

A quick run was verified to produce
`capture_set_gui_quick_..._summary.csv` results and the full run produced a comparison CSV with
all five metrics. A rendered screenshot of the page is saved at `build/benchmark_gui_full.png`
during the verification run. The artifact-link pass was verified with
`comparison_sr_compare_sponza_fsr316.csv`: the page listed **35** rank-1 worst-frame/region
entries and every resolved heatmap/crop file existed (`build/benchmark_gui_artifacts.png`).
Capture and vendor-matrix generation remain script-driven; the page consumes their capture sets
and does not invoke SR_Compare itself.

### Measurement identity

- MoonSR branch `benchmark/upscaling-framework`, benchmark code commits through `7ce23d5`. The
  working tree also carries owner changes in CMake, shaders and `alsr_upscaler.cpp`; those were
  present in the build, so the source fingerprint is the authoritative identity below rather than
  the commit alone. The bench source fingerprint is `206d2369bde40877` (96 files) from
  `build/alsr-m0-verify`, verified with `--selftest` (0 failures).
- GPU: NVIDIA GeForce RTX 5060, 8 GB, driver 621.14. CPU: AMD Ryzen 9 7900X. OS build 26300.
- SR_Compare: FSR 1.1.4 for FSR1/FSR2, FSR 3.1.6 via SDK 2.4.0 `ffx_upscale` provider,
  FSR 3.1.4 legacy retained as `fsr3legacy`, XeSS 3.0.2, Streamline 2.14.16 staged, TAA; DLSS,
  SGSR and NSS disabled; Vulkan SDK 1.4.363.0.
- Perceptual metrics: NVIDIA `flip-evaluator` 1.7, LDR mode, 67 ppd; dependency-light MS-SSIM
  (luma, five scales, 11-tap Gaussian sigma 1.5); LPIPS 0.1.4 with torch 2.15.0+cpu,
  torchvision 0.29.2 and the AlexNet linear model on 256x256 resized frames.
- MoonSR settings for the capture run: ALSR (`MoonSR (experimental)`), application defaults,
  frame generation off, sharpness 0, cursor and frame counter off.
- Resolution: 1280x720 input, 1920x1080 output, 200% SSAA ground truth.
- Capture: Windows Graphics Capture, SDR 8-bit, diagnostic recorder at 120 output frames.

### SDK version audit, 2026-11-27

Official upstream checks:

| Component | Upstream latest | SR_Compare checkout |
|---|---|---|
| Intel XeSS | **3.0.2** (2026-07-24) | 3.0.2 |
| AMD FidelityFX SDK | **2.4.0** (2026-10-28), FSR Upscaling 4.1.2 / FSR 3.1.6 | 1.1.4 for FSR1/2, 2.4.0 `ffx_upscale` provider for FSR 3.1.6; legacy 3.1.4 retained |
| NVIDIA Streamline | **2.14.16** (2026-10-16) | 2.14.16 staged, DLSS not built |

XeSS is current and Streamline is now staged at 2.14.16; DLSS still requires an NVIDIA Developer
application id and the DLSS plugin build. The reproducible version pin is saved at
`tools/benchmarks/patches/sr_compare_streamline_21416.patch`.

The FSR SDK 2.4.0 was integrated as a separate `upscalers/fsrapi` plugin because its
`Kits/FidelityFX/...` layout replaced the 1.1.4 host API with the `ffx_upscale`/`ffx_api`
provider architecture and no longer ships FSR1/FSR2. The new plugin loads the signed
`amd_fidelityfx_loader_vk.dll` and `amd_fidelityfx_upscaler_vk.dll`, pins the context to the
**FSR 3.1.6** provider, and registers as `fsr3`; FSR1/FSR2 remain on the 1.1.4 components, and the
old 3.1.4 implementation is still available as `fsr3legacy`. The provider reports `3.1.6` and
33.7 MiB at 1280x720 -> 1920x1080. FSR 4.1.2 is present in the same signed package but is not used:
it is limited to Radeon RX 9000/RX 6000 and specific Ryzen AI hardware, so the RTX 5060 reference
must be measured on 3.1.6. The headers and DLLs are fetched by
`python scripts/fetch_sdks.py --only fsr_api`; the reproducible source changes are saved at
`tools/benchmarks/patches/sr_compare_fsr316_provider.patch`. The plugin also enables the
shaderInt16, shaderFloat16 and `VK_KHR_compute_shader_derivatives` device features that the 3.1.6
SPIR-V declares.

`sr_compare viewer --list-upscalers` now reports `fsr1`, `fsr2`, `fsr3legacy`, `fsr3`, `taa`,
`xess`. On the boxes smoke set the new 3.1.6 output matched the 3.1.4 column to a mean absolute
difference of 0.0017/255 over eight frames, which is consistent with a version upgrade rather than
a different algorithm. Khronos validation reports storage-image format-mismatch warnings for
several FSR3.1.6 internal/shared resources (for example `rw_dilated_motion_vectors` declares Rg32f
while the provider allocates R16G16); the rendered output is unaffected and the warning is recorded
as an upstream provider/validation limitation rather than suppressed. The metrics are produced
despite it.

### Per-pixel two-tone seed selection, 2026-11-28

The frame-level gate above picks one seed for the whole frame, so mixed frames (a HUD over a 3D
scene) cannot benefit. The hybrid seed now weights covariance per pixel by a **two-tone measure**
of the 4x4 source patch that Spatial already loads: `spread = mean 4 (l - min)(max - l) / range^2`.
It is 0 when every sample sits at one of two levels (text, line art, hard edges) and about 0.67 for
a uniform spread (gradients, zone plates, photographic texture). Weight =
`seedBlend * (1 - smoothstep(seedFitLo, seedFitHi, spread))`; patches with a luma range at or below
`seedFlatRange` keep Spatial and skip the covariance solve (`[branch]`). Defaults: 0.05 / 0.2 /
0.06, `seedBlend` 0.70. The hybrid then runs on every frame after four measured pairs (the frame
gate remains as a fallback when `seedFitHi <= seedFitLo`).

Rejected first: weighting by the covariance fit's own R^2 on its 16 training centres. Normal and
inverted ramps both mixed UI and lab pixels (UI fell back to 31.54-31.56 dB, or lab to 23.61), so
fit quality does not separate the two classes.

Offline 24-frame A/B, 1.5x, RTX 5060 (driver 621.14), `moonsr_bench --native-frames --input-frames
--methods alsr --frames 24 --seq-warmup 0`; selector off = `MOONSR_ALSR_TUNE=seedFitHi=0,seedTexturedMax=0`,
frame gate = `seedFitHi=0`:

| Scene | Off | Frame gate | Per-pixel | dPSNR vs off | Flicker off / per-pixel |
|---|---:|---:|---:|---:|---:|
| UI/text | 31.528 | 31.789 | 31.781 | +0.253 | 1.264 / 1.271 |
| Lab chart | 23.805 | 23.805 | 23.805 | 0.000 | 7.439 / 7.440 |
| Particles | 39.383 | 39.383 | **39.475** | +0.092 | 0.756 / 0.755 |
| Forest | 36.064 | 36.064 | 36.068 | +0.004 | 2.190 / 2.189 |
| Bistro interior | 30.188 | 30.188 | 30.193 | +0.005 | 5.138 / 5.137 |
| Bistro night | 36.090 | 36.090 | **36.162** | +0.072 | 0.797 / 0.796 |
| Sponza | 35.359 | 35.359 | 35.363 | +0.004 | 4.215 / 4.214 |
| Boxes | 42.203 | 42.203 | **42.326** | +0.123 | 0.662 / 0.659 |
| Bistro exterior | 43.259 | 43.259 | 43.305 | +0.046 | 0.611 / 0.610 |

The frame gate only ever fired on UI; the per-pixel selector keeps almost all of that gain and adds
gains on five scenes the gate never entered. A looser 0.1/0.3 ramp gained slightly more on these
scenes (UI 31.788, particles 39.484, boxes 42.357) but cost more on synthetic area input (below).

Synthetic 1080p matrix (`--temporal --seq-size 1920x1080 --frames 24 --seq-ss 2 --methods alsr`, 36
cases) versus the previous default: aliased (point) mean +0.107 dB, no loss, thin_pan +0.94 / +0.69 dB
with error flicker -3.66 / -4.30 levels, rot_zoom +0.12 / +0.06 dB. Area mean -0.012 dB; losses
thin_pan 2x -0.133 dB (flicker +1.04 of 37.5), thin_pan 1.5x -0.031 (+0.28), hud_pan 2x -0.028,
rot_zoom 1.5x -0.006; still is bit-identical. Ramp sweep on the losing cases: 0.1/0.3 thin 1.5x area
-0.078, hud 2x area -0.054; 0.12/0.35 worse; 0.05/0.2 is the least-loss point tested. `seedFlatRange`
0.1-0.2 did not change the thin_pan area loss and 0.3 made it worse (2x: -0.174 dB).

Correction: the first ramp runs used `seedTexturedMax=1`, which still gated frames out. thin_pan 2x
area has textured fraction 1.0, so the hybrid was off for all 24 frames and its "no loss" result was
not a test. With the hybrid active (seed_model 4), every ramp loses 0.13-0.16 dB there.

Cost, four alternating sweeps on UI, Bistro exterior and forest (24 frames, medians): end-to-end GPU
time off / frame gate / per-pixel 0.7489-0.7535 / 0.7495-0.7551 / 0.7491-0.7526 ms (UI), 0.7395-0.7411 /
0.7382-0.7434 / 0.7385-0.7417 ms (exterior), 0.7720-0.7766 / 0.7727-0.7750 / 0.7710-0.7753 ms (forest);
the seed-blend pass mean stayed 0.069-0.10 ms in all three. No increase was measured, with
seed_model confirming the hybrid was active on 19 of 24 frames. This conflicts with the 0.092 -> 0.199 ms
seed-blend cost recorded above for the frame gate on UI; the conflict is unresolved, so the cost gate
stays open.
`moonsr_bench --selftest` and `moonsr_fgbench --selftest` pass (0 failures); `git diff --check` clean.

Limitations: the ramp and measure were chosen on these same scenes, with no held-out content;
offline replay of the capture sets, not the production WGC path (not rerun for the
per-pixel default); no vendor output in this A/B; thin_pan area remains a measured regression.

### Game-realistic replay: selector rejected as default, temporal path trails bicubic, 2026-11-28

`run_game_realistic.py` feeds MoonSR SR_Compare's own 720p TAA output (motion blur and lens effects on)
over a 120-frame walk/turn/stop/strafe path; reference 1080p 200% SSAA. Luma PSNR dB / error flicker,
all 120 frames, RTX 5060 (621.14). These camera paths and this input were not used for tuning.

| Scene | Bicubic | Catmull-Rom | Seed Spatial | MoonSR off | Frame gate | Per-pixel | FSR 3.1 |
|---|---:|---:|---:|---:|---:|---:|---:|
| Bistro interior | 32.092 / 2.896 | 32.101 / 2.879 | 31.960 / 2.910 | 31.939 / 2.945 | 31.939 | 31.940 | 33.025 / 2.652 |
| Bistro exterior | 38.486 / 0.802 | 38.503 / 0.817 | 38.380 / 0.820 | 38.236 / 0.867 | 38.291 | 38.237 | 39.875 / 0.805 |
| Forest | 36.995 / 1.173 | 36.873 / 1.185 | 36.817 / 1.197 | 36.747 / 1.228 | 36.747 | 36.748 | 38.189 / 1.011 |

- The per-pixel selector gains 0.001 dB here, loses on thin_pan area and its cost is unresolved, so its
  default is off again (`seedFitLo`/`seedFitHi` = 0).
- MoonSR is below bicubic by 0.15-0.25 dB, with more error flicker, in all three scenes. It is also
  below its own single-frame seed. `detailTrust=0` is worse, so the detail fallback is not the cause.
- Largest deficits to FSR 3.1 are while walking: 1.4 / 3.5 / 2.3 dB (off).

Limitations: FSR gets engine motion and jitter; a capture cannot. PSNR against SSAA favours soft output.
No HUD, bloom or XeSS; three scenes from one renderer, not shipped games; offline, not the WGC path.

### Clean-set rerun, gMin sweep and benchmark audit, 2026-11-28

Correction: in the per-pixel selector table above only UI used a clean `exp1` set. The other eight rows
replayed the first 24 frames of WGC recordings (`*_scriptcheck`, `*_capture`), which traverse the 24-frame
clip in steps of mostly -1 and +1 and occasionally repeat a frame. Rerun on the clean sets (24 unique
frames; off / per-pixel / gMin 0.5 / gMin 0.6, PSNR dB):

| Scene | Off | Per-pixel | gMin 0.5 | gMin 0.6 |
|---|---:|---:|---:|---:|
| UI/text (frame gate 31.789) | 31.528 | 31.781 | 31.776 (gate on) | 31.761 (gate on) |
| Lab | 23.797 | 23.796 | 23.830 | 23.856 |
| Particles | 39.429 | 39.509 | 39.409 | 39.368 |
| Forest | 36.121 | 36.126 | 36.181 | 36.182 |
| Bistro interior | 30.178 | 30.182 | 30.137 | 30.069 |
| Bistro night | 35.068 | 35.116 | 35.046 | 35.012 |
| Bistro exterior | 42.605 | 42.639 | 42.660 | 42.642 |
| Sponza | 35.081 | 35.085 | 35.081 | 35.081 |
| Boxes | 42.473 | 42.606 | 42.525 | 42.563 |

- `gMin` is the base per-frame weight of new samples (default 0.3375 at stability 0.85). On the TAA replay, 0.6 gave
  interior 31.939 -> 31.995 and forest 36.747 -> 36.808 (used for selection), and held-out exterior
  38.291 -> 38.353, flicker 0.866 -> 0.843. All three stay below bicubic (32.092 / 36.995 / 38.486).
- Rejected as a global default: on the synthetic matrix 0.6 has mean +0.173 dB but 10 of 36 cases lose,
  worst -0.601 dB (pan_slow 1.5x aliased), and 12 raise flicker; 0.5 loses up to -0.344 dB. On the clean
  sets 0.6 loses on UI, particles, interior and night.
- Disabling history (`confLo=2`) recovers the Spatial seed's score exactly or nearly so; Spatial itself is below bicubic
  here. So accumulation costs about 0.02-0.07 dB on interior and forest and the seed most of the rest.
- Sponza cannot test temporal quality: `gMin` and disabling history leave its output hash unchanged
  (capture set), with estimated motion near 100 px per frame. History is never used there.
- `MoonSR.exe --test-theme-selftest <output file>` passes.

### Fast footprint regression, gMin gate and milestone status, 2026-11-28

Measured on the main checkout's uncommitted working tree (`build/alsr-m0-verify`, HEAD 70c187b plus local edits),
not this branch, which has an older Fast footprint. RTX 5060, driver 621.14; `--selftest` 0 failures.

- Full matrix (36 cases, 1080p, 24 frames, ss 2): Fast == Pooled output hash 36/36. Against the default: area
  mean +0.309 dB, no loss, flicker at most +0.039; aliased mean +0.279 dB, one loss (-0.009 dB, 2x particles).
- TAA replay: Fast +0.032 / +0.036 / +0.005 dB (interior / exterior / forest), still below bicubic.
- Paired timing, 4 sweeps, 720p -> 1080p, end-to-end min-max: interior default 0.701-0.707, Pooled 0.728-0.752,
  Fast 0.719-0.761 ms; forest 0.740-0.747, 0.748-0.781, 0.729-0.762 ms. Fast reprojection 0.177 vs 0.184 and
  0.163 vs 0.181 ms. Interior Fast is above default in every sweep, so the "no net increase" gate is NOT met there.
  Methods ran in a fixed order within a sweep.
- Gating `gMin` on the sampling label is rejected: TAA frames are unknown (0) on 283 of 360 frames and aliased
  scene_cut 1.5x (-0.563 dB at 0.6) is unknown on 24/24, so the label cannot separate them.

| Milestone | Status from this evidence |
|---|---|
| M0 instrumentation | Harness passes its self-test; vendor reference gate not met |
| M1 seed | Open: Spatial trails bicubic on TAA input |
| M2 thin features | Fast footprint improves the matrix; per-pixel hybrid loses on thin_pan area |
| M3 detection | Open: unknown on most TAA frames |
| M4 to M7 | Not re-measured in this pass; earlier labels stand |
| Cost gate | Open: Fast exceeds default on interior; hybrid seed-pass conflict unresolved |
| Vendor parity | Open: no matched real-game captures |

### Timing-pass defect and true seed-selector cost, 2026-11-28

The timing pass queued all frames without waiting, so the generator's asynchronous pair statistics never arrived and
statistics-driven gates stayed closed. Control build: hybrid seed on 0 of 24 timed frames for every setting, although
the scored frames used it. The warm-up replay now finishes each frame, and the bench prints the hybrid count of
the timed frames. This invalidates every earlier "no increase" / "cost-neutral" selector statement in this file;
`seed_model` in the CSV describes the scoring pass, not the timed one. `gpu_ms` is Render only (the estimator
is `gpu_motion_ms`); text above calling it end-to-end is wrong.

Render ms, medians of 6 runs in rotated order (RTX 5060, 621.14, 720p -> 1080p), seed-blend in brackets:

| Scene | Off | Frame gate | Per-pixel |
|---|---:|---:|---:|
| UI | 0.7554 (0.0922) | 0.7963 (0.1366), 24/24 hybrid | 0.7722 (0.1111), 24/24 |
| Boxes | 0.7927 (0.1360) | 0.7929 (0.1365), 0/24 | 0.8226 (0.1676), 24/24 |

Bistro exterior (game replay) was too noisy to use: off 0.735-0.886, frame 0.772-0.922, pixel 0.745-0.895 ms.

Both selectors add cost when active, so neither meets the no-net-increase gate. Both are now opt-in
(`seedTexturedMax` default 0; use 0.15 for the frame gate). The default loses the frame gate's +0.261 dB on UI and
+0.055 dB on the exterior replay. The main checkout's harness has the same timing loop, so its Fast footprint
timings need re-measuring with this fix before any cost decision.

Seeds on the TAA replay (single-frame, dB / flicker): Covariance 32.148 / 2.854 (interior) and 36.868 / 1.171 (forest)
against Catmull-Rom 32.101 / 2.879 and 36.873 / 1.185, Spatial 31.960 / 2.910 and 36.817 / 1.197. Temporal Lanczos-3
with gMin 0.6: 32.036 / 36.815. The run timed out before the exterior and the clean sets.

### Fast footprint cost redone; single-frame covariance beats the temporal path, 2026-11-28

Fast footprint, fixed timing pass, scratch copy of the main working tree, 6 rotated sweeps, Render only,
per-sweep Fast minus default: UI +0.0053 ms (six of six higher), HD2 replay (720p -> 1080p) +0.0094 ms (six of six
higher, 0.6295 -> 0.6386). TAA interior (one default sweep at 0.684, the rest near 0.90) and forest are too noisy.
The strict "no net increase" gate is not met on the two usable workloads; the sampling pass is 0.010 ms.

Luma PSNR dB / error flicker, RTX 5060, clean sets (24 frames) and TAA replay (120 frames), selectors off:

| Scene | MoonSR temporal | Catmull-Rom | Covariance, single frame |
|---|---:|---:|---:|
| TAA interior | 31.939 / 2.945 | 32.101 / 2.879 | 32.148 / 2.854 |
| TAA forest | 36.747 / 1.228 | 36.873 / 1.185 | 36.868 / 1.171 |
| TAA exterior | 38.236 / 0.867 | 38.503 / 0.817 | 38.499 / 0.811 |
| UI | 31.528 / 1.264 | 32.003 / 1.226 | 32.048 / 1.221 |
| Lab | 23.797 / 7.266 | 23.420 / 7.612 | 23.075 / 7.995 |
| Particles | 39.429 / 0.770 | 39.879 / 0.689 | 40.009 / 0.667 |
| Forest | 36.121 / 2.163 | 36.145 / 2.102 | 36.215 / 2.090 |
| Bistro interior | 30.178 / 5.368 | 30.598 / 5.147 | 30.832 / 5.075 |
| Bistro night | 35.068 / 0.899 | 35.527 / 0.803 | 35.731 / 0.789 |
| Bistro exterior | 42.605 / 0.694 | 43.061 / 0.627 | 43.380 / 0.619 |
| Boxes | 42.473 / 0.690 | 43.251 / 0.558 | 43.777 / 0.538 |

Covariance beats the temporal path on 10 of 11 sets with less flicker, and Catmull-Rom on 8 of 11. It took
0.164-0.165 ms (one 0.376 sample) without the 0.42-0.44 ms estimator, against
0.73-1.00 ms Render plus the estimator. Catmull-Rom beats the temporal path on 10 of 11 at 0.062 ms.

Limits: one renderer, PSNR/flicker only, no perceptual metrics or viewing in this pass; lab loses 0.72 dB. The
synthetic matrix still favours temporal accumulation on aliased pans; it was not rerun for this seed. No vendor
output. Existing covariance-seed results on synthetic area still content were poor (-1.59 to -2.79 dB, M1 log).

### Covariance withdrawn as a direction; Spatial is the robust single-frame baseline, 2026-11-28

Synthetic matrix (36 cases, 1080p, 24 frames, ss 2), mean PSNR: area MoonSR 35.696, Spatial 35.770, Catmull-Rom
34.843, Covariance 33.658; aliased 33.081, 33.148, 33.403, 33.523. Covariance beats MoonSR on 2 of 18 area and 13 of
18 aliased cases; Spatial on 10 and 10. MoonSR still wins clearly on 2x aliased pan_slow/pan_medium (+1.2 dB over Spatial)
and area pan_slow/pan_medium (about +0.8 to +1.6 dB), and loses badly on particles (area -2.7 / -3.2 dB).

Perceptual, first 24 frames (TAA sets: walk phase only), FLIP / LPIPS, lower is better:

| Set | MoonSR | Catmull-Rom | Spatial | Covariance |
|---|---:|---:|---:|---:|
| TAA interior | .0682 / .01368 | .0647 / .01306 | .0645 / .01295 | .0656 / .01387 |
| TAA exterior | .0314 / .01879 | .0294 / .01825 | .0293 / .01829 | .0293 / .01842 |
| TAA forest | .0509 / .00919 | .0489 / .00866 | .0484 / .00841 | .0493 / .00963 |
| UI | .0213 / .00351 | .0213 / .00327 | .0203 / .00334 | .0215 / .00343 |
| Lab | .0304 / .01075 | .0324 / .01268 | .0309 / .01214 | .0361 / .01376 |
| Boxes | .0148 / .00085 | .0132 / .00068 | .0131 / .00069 | .0131 / .00077 |

Covariance has worse LPIPS than Spatial on 6 of 6 sets, so its PSNR lead on the game-like sets does not carry over.
Spatial beats the temporal path on FLIP and LPIPS in 5 of 6 sets (lab is the exception). The largest verified defects
of the temporal path are particles and the walk phase, where it is below its own seed. No viewing by the owner yet.

### History-trust sweep for particles: not adopted, 2026-11-28

Fifteen settings were screened on synthetic particles, pan_slow and hud_pan (tune keys only). Candidates frozen for
validation: `tau0=0.5`, and `tau0=0.5,confLo=0.3,confHi=0.8`. More aggressive combinations gained up to +2.05 dB on
particles (area 1.5x) but lost up to 0.17 dB on hud_pan / pan_slow and were not validated further.

| Check (against off) | tau0=0.5 | + conf 0.3/0.8 |
|---|---|---|
| Synthetic matrix mean | +0.064 dB | +0.121 dB |
| Losses > 0.01 dB of 36 | 2, worst -0.143 (thin_pan 1.5x area) | 6, worst -0.161 (same) |
| Flicker up > 0.01 | 2 | 3 |
| TAA interior / exterior / forest | +0.004 / +0.036 / +0.014 | +0.010 / +0.054 / +0.024 |
| Clean set particles | -0.009 | -0.037 |
| Clean set boxes / night | +0.015 / -0.012 | +0.118 / -0.050 |
| Render, 6 rotated sweeps, UI / boxes | +0.036 / +0.003 ms | +0.057 / +0.024 ms |

Not adopted: the particle gain does not appear on the rendered particle scene, TAA scenes remain below Catmull-Rom,
and the cost gate fails because rejected history runs the seed on more pixels. Any fix of this kind
needs a cheaper seed or savings elsewhere first. The screening sequences also appear in the matrix, so the matrix
mean is not independent; the TAA and clean sets are.

### Milestones re-measured against their exit criteria (alsr_v2.md 3.4), 2026-11-28

7 sequences x 2 scales x 2 inputs (28 cases), 1080p, 24 frames, ss 2, this branch. Methods ran in fixed order, so
no cost conclusion is drawn. Corrects the M0 row and the "no footprint code" statement above: this branch has Fast
footprint without the later area-gain and layer-gate additions (here +0.047 dB mean, no loss over 0.05 dB).

| Milestone | Result | Status |
|---|---|---|
| M0 | Harness works; no vendor reference on the synthetic sequences in this pass | Not met as written |
| M1 | Static: Covariance +0.54 (1.5x aliased) and Directional +0.16 / +0.15 (area) beat the default | Not met |
| M2 | Thin features below the best seed in all four cases (area 1.5x/2x: Spatial +0.29 / +0.46) | Not met |
| M3 | Detector unknown on most frames; no vendor reference | Not met |
| M4 | Static focus +0.60 dB on one of four still cases (flicker +0.03); start_stop rounds to 0.00 | Partial |
| M5 | Affine rot_zoom rounds to 0.00, HUD region 0.00 to -0.04 dB; HUD persistence changes only thin_pan, with flicker +1.32 / +1.45 aliased | No gain |
| M6 | Pixel refine at most +0.01 dB | No gain |
| M7 | Lite tracks the Spatial seed; no A400 / iGPU per-tier table | Not met |

HUD-region PSNR (aliased 1.5x/2x, area 1.5x/2x): MoonSR 23.28 / 26.18 / 27.63 / 29.24, Lite 24.73 / 27.31 /
29.61 / 30.92. The single-frame Lite path is 1.1-2.0 dB better inside the HUD, so temporal HUD handling is a verified defect.

### HUD defect traced to layer-separated seed compositing, 2026-11-28

`MOONSR_ALSR_TUNE=variant=4096` skips the layer-separated seed in `alsr_seedblend_ps.hlsl`. It was picked on hud_pan and
pan_medium from seven settings, then validated unchanged. Not the default.

HUD region, hud_pan (aliased 1.5x / 2x, area 1.5x / 2x): PSNR 23.28 / 26.18 / 27.63 / 29.24 -> 24.62 / 27.05 / 29.22 /
30.27 dB; flicker 2.54 / 3.28 / 2.86 / 3.28 -> 2.52 / 3.12 / 2.62 / 3.00. Whole frame +0.51 / +0.17 / +0.48 / +0.18 dB.
Still 0.1-0.65 dB below the Spatial seed inside the HUD, with more HUD flicker than it (1.54-2.42).

| Check (against off) | no layer | no layer + tau0=0.5 |
|---|---|---|
| Synthetic matrix mean (36) | +0.083 dB | +0.147 dB |
| Losses > 0.01 dB | 2: thin_pan aliased -0.158 (2x), -0.137 (1.5x); flicker +1.94, +1.22 | 3, worst -0.160 |
| TAA interior / exterior / forest | -0.003 / +0.037 / +0.005 | +0.002 / +0.072 / +0.019 |
| UI / particles / boxes | +0.033 / +0.013 / +0.002 | +0.030 / +0.005 / +0.018 |
| Bistro interior / night (clean) | 0.000 / 0.000 | -0.014 / -0.012 |
| HD2 replay 1.5x area | 33.869 -> 33.895 dB, flicker 0.787 -> 0.785 | not run |
| Render UI / boxes / particles, 6 rotated runs | -0.019 / -0.011 / -0.010 ms | +0.011 / -0.008 / +0.017 ms |

"No layer" lowers Render on all three scenes; adding tau0 exceeds the gate on two. Timings on hud_pan / pan_medium swung between
two clock states (about 0.63 and 0.90 ms) and are not used, nor is any other interval that wide. An earlier
whole-mask test (flag 2048) is a different change: it raises HUD flicker. HD2 timing is a single run.

### Fast footprint plus the HUD change, 2026-11-28

This branch's (older) Fast footprint with `variant=4096`. Render only, 6 rotated runs, paired median against off (RTX 5060):

| Workload | HUD change | Fast | Both |
|---|---:|---:|---:|
| UI | -0.0194 | -0.0028 | -0.0241 |
| Boxes | -0.0097 | -0.0259 | -0.0347 |
| Particles | -0.0096 | -0.0015 | -0.0125 |
| Lab | -0.0048 | -0.0202 | -0.0260 |
| HD2 replay | -0.0073 | -0.0042 | -0.0120 |

"Both" is lower than off in 30 of 30 paired runs. Synthetic matrix mean: HUD change +0.083, Fast +0.074, both +0.159 dB; both loses
only on aliased thin_pan (-0.028 at 1.5x, -0.098 at 2x; flicker +0.88 / +1.56), HUD region +0.72 to +1.60 dB.
On the TAA replay and the timed sets Fast gives the same printed scores as the default, so the gain there is the HUD change only.
Fast's cost here differs from the +0.005 / +0.009 ms measured on the main checkout, which carries other
footprint code (cause not isolated); the result applies to this branch's version only.

Made the branch default on the owner's instruction (2026-11-28); the owner then judged the test build "Looks better" (game and settings not recorded). All 36 matrix outputs equal the
measured candidate by hash; `--methods "separate history"` with `MOONSR_ALSR_TUNE=variant=0` reproduces the previous
default by hash in 36 of 36. Measured at sharpness 0 only. Setting `variant` in the tune replaces the whole flag word,
so add 4096 to keep the HUD change. Both self-tests and the theme self-test pass.

### HUD stair-steps and halos over a still camera, 2026-11-28

Owner report with Cyberpunk 2077 screenshots: image much better, HUD edges stair-stepped against MoonSR Spatial. (Two shots at different
in-game times; game settings not recorded.) Reproduced with a synthetic HUD drawn natively at 720p and 1080p over a Cyberpunk
frame with +-0.25 px jitter and noise of 3 levels, sharpness 0.5. Identical frames do not show it; history off removes
it; `margin=0` removes it. Cause: back-projection over-fits still pixels within the 0.25 overshoot margin. The old default
had it too, and the flag 4096 HUD change did not address it.

Fix (update pass, flag 524288, now default): the margin fades to zero below 0.25-0.75 source px of motion.
Still camera: broken text and halos gone, HUD change per frame 0.27 -> 0.23 (Spatial 0.25), HUD PSNR 23.19 -> 23.28 dB.
Moving camera: halos reduced, not all removed. Absolute HUD PSNR is low because the font rasterises differently at the two sizes.

Against the previous default: matrix mean +0.016 dB, 2 losses over 0.01 (thin_pan area -0.145 at 1.5x with flicker +0.26, -0.026 at
2x), pan_slow -0.009; TAA +0.039 / +0.027 / +0.030; clean sets -0.005 (lab) to +0.028 (boxes). Render +0.0022 / +0.0030 /
+0.0015 ms (UI / boxes / particles). Blanket `margin=0` was rejected: matrix mean -0.226 dB, worst -2.18. `alsr_area_tile_cs`
(opt-in modes) does not have the change. The vendor comparison in Cyberpunk is still to be run.

## Next tasks

1. Interior, night, forest, particles and UI/text matrices and their production captures are now
   measured (2026-11-27). Next: add animated foliage to the forest scene, model a post-upscale HUD
   composition path for the UI scene, and add a fixed-rate capture mode.
2. Keep FSR 3.1.6 (`fsr3`, SDK 2.4.0 provider) as the default vendor column. Add DLSS once the
   NVIDIA Developer application id is available; add FSR 4.1.2 only as an explicit opt-in on
   supported Radeon hardware, and revisit the upstream 3.1.6 shared-resource validation warnings
   with AMD before claiming a clean-validation integration.
3. Motion-compensated temporal FLIP (`temporal_flip_mc`, `temporal_excess_mc`, coverage), per-frame
   heatmaps and GUI worst-artifact links now run through `analyze_capture_set.py` and the Benchmark
   page. Depth-based disocclusion rejection (`--depth-reject`, `_mcd` columns) is implemented in the
   analysis and UI, and the same depth now drives the opt-in Category B history gate
   (`--depth-frames`). Next: expose the depth gate toggle in the Benchmark page and add per-region
   frame navigation.
4. Add a fixed-rate capture mode (paced player or capture-side throttling) so recorder stalls and
   WGC latest-wins do not confound production-capture quality with cadence changes.
5. The initial Benchmark page now covers Quick/Full scoring, Compare Upscalers, History and HTML
   export. Add the remaining GUI actions (Generate Reference Dataset, Analyze Reconstruction
   Quality, Analyze Temporal Stability) and optional in-app capture/matrix orchestration; SR_Compare
   remains an external tool.
6. Cycle 1 now has three-scene evidence and recommends promoting `0.5/0.9`; after owner sign-off,
   run the next cycle on time-based history length and motion-adaptive reprojection for the 21 fps
   capture cadence.
7. The per-pixel two-tone seed selector was tried as the default and reverted (2026-11-28): UI
   +0.253 dB offline and gains on particles, boxes, night and exterior; cost unresolved. Next: find why the
   temporal path trails its own seed and bicubic on TAA-resolved input, then rerun the
   production WGC captures with it, and fix the thin_pan area regression (-0.133 dB at 2x).
   Earlier: the sparse-text seed selector is implemented: UI production rose from 30.979 to 31.220 and is
   now 0.847 dB below FSR 1 (was 1.086), at a small FLIP/LPIPS cost. The matched offline A/B is
   +0.261 dB; the lab chart and the four higher-motion scenes are bit-identical. Remaining UI
   headroom is spatial, not temporal: Seed Spatial scores 31.728 against FSR 1 32.067, so the next
   step is a better single-frame text reconstruction or a lower hybrid blend for the production
   temporal path.

### Cyberpunk 2077 owner captures (2026-11-29, build 67c90ea): the captured window is squeezed

Six owner PNGs (native, DLSS, FSR 2.1, XeSS, 720p off, MoonSR). They give no parity score: the 720p and MoonSR
captures have a different view direction from the other four (and the weapon holstered), and traffic, animated
signs and time of day differ.

The "1280x720" game window has a visible client area of 1280x709, so MoonSR's output was 1920x1064. Resampling 720 rows
to 709 leaves a sharpness beat of 11 cycles per height, blurriest at the centre row. Amplitude over noise in the
720p capture: 22.9 (top half 17.9, bottom half 20.3), phase as predicted. Column control and unsqueezed
native/DLSS/FSR/XeSS controls: 0.5-3.0. The same images deliberately squeezed: 9-20. The resample happens before MoonSR
receives the frame.

Offline cost, RTX 5060, 1280x704 -> 1920x1056, 24 frames, luma PSNR of MoonSR, clean -> squeezed:
Cyberpunk native still, box-downsampled 33.212 -> 31.341; TAA replays interior 32.737 -> 32.884,
exterior 39.504 -> 39.551, forest 37.647 -> 37.556. Clean and squeezed use different references (the squeezed
reference is the native image resampled to 1064 rows), so small differences are not meaningful. Crisp content
loses detail; the soft TAA replays show no clear loss.

In-game DLSS, FSR and XeSS draw the HUD at output resolution. MoonSR receives a HUD already rendered at 720p, with
broken one-pixel lines in the input, so native HUD sharpness is not recoverable from a single still capture.

Follow-up (build 277e154, "Correct game window size" on): the client area measured 1280x720, MoonSR filled all 1080
rows, and the squeeze signature in the 720p capture fell from 22.9 to 0.03 times noise (halves 17.9/20.3 to 1.5/1.7).
Squeezing the corrected capture on purpose brings it back (21.8). The new captures are from another location, so they
add no vendor score.

The correction is always on since 2026-11-29 (owner's decision; no setting).

HUD correlation with the native capture (best alignment, corrected): MoonSR quest text 0.883, hotkeys 0.907, X key
0.832, E key 0.846; Catmull-Rom of the corrected input 0.877 / 0.912 / 0.842 / 0.845; uncorrected MoonSR 0.892 / 0.865 /
0.788 / 0.813. The in-game upscalers score 0.988-1.000 because they draw the HUD at 1080p.

### TAA replay constant sweep (2026-11-29, 1280x704 -> 1920x1056, RTX 5060, 24 frames, change in luma PSNR)

21 one-at-a-time changes on frames 30-53 (interior / exterior / forest). Only margin=0 (+0.049 mean), gMin=0.8 (+0.043),
margin=0.1 (+0.036) and boostLo=0.2,boostHi=0.6 (+0.026) exceeded +0.02 dB mean. Combinations checked on frames 90-113, which were not used
for selection:

| Change | Frames 30-53 | Frames 90-113 |
|---|---:|---:|
| gMin=0.8 | +0.043 | -0.048 |
| margin=0 | +0.049 | +0.047 |
| gMin=0.8, margin=0 | +0.099 | +0.022 |
| gMin=0.8, margin=0.1 | +0.069 | -0.012 |
| gMin=0.8, margin=0, boostLo=0.2, boostHi=0.6 | +0.106 | +0.029 |
| Catmull-Rom | +0.128 | +0.076 |

No change adopted: gMin reverses on the held-out frames, and margin=0 costs 0.226 dB on the synthetic matrix (measured
earlier). Constant tuning does not close the gap to Catmull-Rom.

Perceptual check of the same held-out frames (90-113), build 894b836: LPIPS (AlexNet, CPU, every fourth frame from 3, lower is
better) and mean absolute Laplacian of luma (sharpness):

| Scene | Catmull-Rom | MoonSR | Seed Spatial | Sharpness CR / MoonSR / Spatial / native |
|---|---:|---:|---:|---|
| Interior | 0.09578 | 0.09170 | 0.08812 | 2.613 / 2.598 / 3.002 / 3.809 |
| Exterior | 0.02661 | 0.02655 | 0.02350 | 0.654 / 0.722 / 0.730 / 0.782 |
| Forest | 0.03720 | 0.03577 | 0.03555 | 1.370 / 1.370 / 1.540 / 1.612 |

MoonSR is perceptually ahead of Catmull-Rom (marginally on exterior) and behind its own single-frame seed on all three
scenes: the history softens TAA-resolved input. Six frames per scene; three rendered scenes.

### Sharper history kernel on prefiltered input (2026-11-29, opt-in flag 128)

Resampling the history with Catmull-Rom every frame softens it. Flag 128 uses the Keys kernel with a = -0.75. Ungated it
gains on area and TAA input but loses up to 0.325 dB on aliased input. alsr_sampling_cs now chooses the kernel once per frame: a
goes from -0.75 to -0.5 as the pooled edge concentration rises from 0.76 to 0.79. PooledFootprintFast only. Set
MOONSR_ALSR_TUNE=variant=528512 to enable it; the default output is unchanged (per-frame PSNR of all 36 matrix cases identical).

- Synthetic matrix, 36 cases: mean +0.0556 dB, worst -0.010, best +0.332; mean flicker -0.0175, worst +0.006.
- TAA frames 90-113 (interior / exterior / forest): PSNR -0.009 / -0.001 / -0.019 dB, flicker +0.002 / 0.000 / +0.003,
  LPIPS -0.00172 / -0.00064 / -0.00076. Frames 30-53 (ungated, same a): LPIPS -0.00313 / -0.00082 / -0.00158.
- Scenes not used for the choice: lab +0.021 dB, flicker -0.015, LPIPS -0.00131; ui, particles, night, exterior,
  interior, forest (aliased exp1 sets) no change.
- Render, RTX 5060, 8 rotated runs, paired median against build 894b836 (min..max): ui +0.0013 (+0.0004..+0.0045), interior
  +0.0010 (-0.0010..+0.1986, one outlier), forest +0.0004 (+0.0001..+0.0037) ms. Reproject +0.0016..+0.0022 ms.
  The "off" build pays the same texture fetch.

Limits: the 0.76-0.79 thresholds were read from the matrix and the three TAA scenes, so those are not independent of the
gate. No real-game footage. An earlier run of the gated build used the old binary and was discarded.

**Default since 2026-11-29 (owner's decision).** The host clears flag 128 for every accumulation mode other than
PooledFootprintFast, so the research paths keep Catmull-Rom. Per-frame PSNR, SSIM and flicker on 16 matrix cases (384
frames per method): the new default equals the opt-in result; Separate history and Pooled footprint equal the previous
build; variant=528384 reproduces the previous default.

Helldivers 2 aligned replay (24 native frames, box-downsampled to 720p, concentration 0.739), previous -> new default: PSNR
32.196 -> 32.189, SSIM 0.94997 -> 0.94988, flicker 0.7851 -> 0.7947, LPIPS 0.03870 -> 0.03786 (11 frames). Seed Spatial:
32.365, 0.95410, 0.6979, 0.03685. A trade, not a clear gain; MoonSR stays behind its Spatial stage on this clip.

### Exact-output optimization of MoonSR v2 and the motion estimator (2026-11-29, branch perf/upscaler, base d60bfb9)

Every change keeps the output bit for bit. FNV-1a of all output frames, base against new:
RTX 5060 147/147 (7 recorded clips, 36 synthetic cases, 96 research-variant cases, 8 at 1440p); RTX A400 15/15; Radeon
iGPU 15/15. Frame generation, every saved PNG: RTX A400 1,981 (performance 0.25 / 0.5 / 0.75 / 1, balanced 0.5 / 1,
quality 0.5) and Radeon 566 (performance and quality 0.5), none different.

Time, RTX 5060, driver 32.0.16.2114, 1280x720 -> 1920x1080, 8 alternating runs, medians (paired median in brackets), ms:

| Clip | Render | Motion estimator |
|---|---|---|
| TAA interior | 0.7239 -> 0.6132 (-0.1112) | 0.4196 -> 0.3941 (-0.0254) |
| TAA exterior | 0.7255 -> 0.6103 (-0.1150) | 0.4147 -> 0.3719 (-0.0431) |
| TAA forest | 0.7145 -> 0.5934 (-0.1210) | 0.4153 -> 0.3816 (-0.0360) |
| Helldivers 2 | 0.6224 -> 0.6025 (-0.0198) | 0.4148 -> 0.3547 (-0.0603) |
| UI | 0.7358 -> 0.6289 (-0.1068) | 0.4291 -> 0.3906 (-0.0376) |
| Lab chart | 0.6199 -> 0.5685 (-0.0514) | 0.4100 -> 0.3709 (-0.0400) |
| Particles | 0.7511 -> 0.6373 (-0.1135) | 0.4371 -> 0.4073 (-0.0298) |

The Helldivers 2 Render pairs range from -0.268 to +0.220 (the GPU clock changed between some runs); its median is less
certain than the others. Isolated passes: no game was running.

What changed: alsr_motion skips candidates whose penalties alone reach the best score, loads each RGBA32F cell once, and
skips the overlay search and the unchanged test where they cannot change the result; alsr_prep skips the overlay test
where the evidence ends at 0 either way; fg_hudmask works in stages and stops when a group must be 0; fg_motionfrac
fetches each texel once; fg_regularize skips candidates equal to the block's own vector.

Tried, exact, but not faster (not kept): gathers for the 2x2 clamp and for the seed, a gated update, a 3x3 range shared
between residual and update, cached weights in alsr_cellrefine, skipping HUD fetches in search / regularize / refine,
reading motion candidates from the local cell array.
