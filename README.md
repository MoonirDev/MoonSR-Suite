# MoonSR Suite

MoonSR scales a game or app window to your monitor resolution, generates intermediate frames, and applies
optional image effects. It uses Windows Graphics Capture and displays the result in a borderless window
without injecting code into the game. Lossless Scaling inspired the project.

**[Download for Windows](https://github.com/MoonirDev/MoonSR-Suite/releases/latest)** ·
[Getting started](#getting-started) · [Features](#features) · [Changelog](#changelog) ·
[Build from source](#build-from-source) · [Known issues](documentation/KNOWN_ISSUES.md)

**[v1.5.4](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.5.4)** adds live GPU timings,
frame transfer measurements and total latency to **Load order**.

## Getting started

You need Windows 10 or 11 and an NVIDIA, AMD, or Intel GPU with Direct3D 11 feature level 11_0
and Shader Model 5.0 support.

1. Download and run `MoonSR-Setup-<version>.exe` from the [latest release](https://github.com/MoonirDev/MoonSR-Suite/releases/latest).
   The installer runs offline for the current user. Windows SmartScreen may warn because the installer is unsigned.
2. Launch your game in a window. Choose an upscaler on the **Upscaling** page and start scaling the game window.
3. Use **Home** to compare the original capture with the processed image. Try one effect at a time
   and check its GPU cost on the **Benchmark** page.

**Cursor control** — Press Alt+Tab or Ctrl+Alt+S to release the cursor. You can turn off **Keep cursor in the
game window** under **Upscaling**.

**Screenshots and recording** — Capture the display to include MoonSR effects. Capturing just the game
window records the original image.

Under **Settings → Recording**, choose individual PNG frames (default), a lossless MOV,
or a smaller, lossy H.264 MP4. Both video formats are silent. MP4 samples up to 30 fps, skips samples
when the encoder falls behind, and pads odd dimensions to even pixels. **Encoding GPU** can follow the output
GPU (Auto), use software, or use a separate GPU. MP4 supports NVIDIA NVENC, AMD AMF and Intel Quick
Sync (oneVPL with a D3D11 hardware runtime reporting the selected adapter LUID). Lossless MOV uses NVENC
on supported NVIDIA cards and CPU PNG compression on AMD or Intel. The RX 6500 XT has no H.264 encoder.
For example, choose the integrated Radeon for MP4 and keep scaling on the RTX 5060. Frames still pass
through system memory. The selection applies to the next recording, including hotkey recordings. If hardware encoding cannot start,
MoonSR uses Windows Media Foundation for MP4 or PNG compression for MOV. Check the recording’s
`info.txt` for the encoder. Lossless H.264 requires a player that supports High 4:4:4 Predictive.
Set the duration from 1 to 600 seconds (default 10), then click **Start recording**
or press **Ctrl+Alt+R** while scaling. File size depends on image detail, resolution and frame rate.
Recording can slow playback. Use **Open recordings folder** to find the files and timing index.

### Using MoonSR v3

For a 1080p display, try a 1280 × 720 game window. For a 4K display, try 2560 × 1440.
Choose **Upscaling → Scaler → MoonSR v3** and set **Fit mode** to **Fit**.
At exactly 1.5× on both axes, V3 automatically refines edges. At 1:1 it skips temporal reconstruction.

Start with **Sharpness** at **0%** to see the upscaler's own output. Raise it gradually for crisper
edges. The slider applies extra sharpening after upscaling to both real and generated frames.
It leaves the reconstruction method and stored frame history unchanged.

Press **Home** to compare against the original capture. Check **Benchmark → Upscaling** for GPU cost.
V3 uses Direct3D 11 and needs no model download. The CLI accepts `--scaler moonsr-v3`.

### Updates, privacy, and removal

MoonSR works offline. It has no telemetry, accounts, automatic downloads, or update checks. Links open in your
browser. Third-party runtimes you import operate independently of MoonSR.

- **Update manually** through the releases link in **Settings → Application**. Close MoonSR and run the
  newer installer. It updates `%LOCALAPPDATA%\Programs\MoonSR` in place and keeps your settings, themes,
  and models in `%LOCALAPPDATA%\MoonSR`.
- **Uninstall** from Windows **Settings → Apps** or the Start menu. The uninstaller removes imported runtimes
  and asks whether to delete your settings. It keeps them by default.

## Features

| Stage | What you can adjust |
| --- | --- |
| Upscaling | Choose Nearest, Bilinear, Catmull-Rom, Lanczos-3, MoonSR Spatial, or temporal reconstruction with MoonSR v2 or v3. Adjust sharpening separately. |
| Frame generation | Set a fixed multiplier from 2× to 20× or use Auto to target a frame rate. Generated frames include HUD protection. With V-Sync off, output can exceed the display refresh rate. |
| Neural rendering | Use MoonNR for lighting and detail, or load your own compatible model under DLSS 5. |
| [Anti-aliasing](documentation/research/anti_aliasing.md) | Enable Spatial, Directional, or experimental Temporal AA. Temporal AA tracks real frames and uses Spatial AA on generated frames. |
| [Smart Parallax](documentation/research/screen_space_relief.md) | Add relief lighting with Shading, shift texture detail with Parallax, or use Motion depth for nearby rough surfaces. Occlusion mapping deepens nearby grooves, fades distant relief and suppresses faint detail in haze and shadows. |
| Display shaders | Stack and tune CRT Monitor, CRT TV, Handheld LCD, Game Boy Dot Matrix, Game Boy Pocket, Scanlines, Vibrance, Vignette, and Adaptive Sharpen. |

Use **Load order** to reorder stages and assign GPUs. Switching GPUs between stages requires a frame copy
and can cause dropped frames under load. Display shaders always run last on the presentation GPU at output
resolution. For emulators, capture the video area and enter the native resolution if the emulator already
scaled the picture.

While scaling, **Load order** refreshes the timing display about twice a second. The frame strips are
illustrations. Solid frames come from the game and dashed frames are generated. Frame generation shows
preparation per game frame and synthesis per generated frame separately. Smart parallax includes analysis
and application. A dash means there is no completed measurement.

Amber rows show actual frame transfers, including returns to the main GPU. Copy times use calibrated
GPU timestamps from the first source copy stripe through the last destination stripe. **CPU staging**
measures time in the staging call. **GPU wait** measures the receiving GPU's wait when copy clocks are
unavailable. Separate motion metadata and guide uploads are excluded.
**Total latency** measures game frame capture to the return of Present, including frame generation delay.
GPU work can overlap, so adding the individual times gives a different number. Game rendering and display
scan-out are outside this measurement.

MoonSR estimates motion and relative depth from captured images. It has no access to the game's motion vectors,
depth buffer, or camera jitter. Displayed FPS includes generated frames, so it doesn't measure input responsiveness.
See [benchmarks](documentation/BENCHMARKS.md) for test hardware, settings, and results.

### Lossless Scaling (experimental)

Install [Lossless Scaling on Steam](https://store.steampowered.com/app/993090/Lossless_Scaling/). With scaling stopped,
choose **Settings → Application → Lossless Scaling → Integrate**. Discovery is off by default.
MoonSR remembers your choice. Choose **Disconnect** to remove these options and stop future discovery.
Close the standalone app to avoid a conflict with the scaling hotkey. MoonSR reads compatible shaders from
your local installation and runs them inside its own capture and presentation pipeline.

1. Choose **Frame generation → Model** for LSFG 1, 2, 2 Performance, 3.1, 3.1 Performance or 4.
2. Choose **Upscaling → Scaler** for the **LS •** options, including LS1, Anime4K, FSR and NIS.
3. In **Load order**, move the two stages and assign each its own GPU as usual. Either choice works
   independently, so you can pair LSFG with a MoonSR scaler or use LS1 without frame generation.

Existing defaults remain unchanged. If choices are missing, check the installation and restart MoonSR.
See [compatibility and setup](addons/moonsr_lossless/NOTICE.md) for supported resources, limits and fallbacks.

### Neural rendering

- **MoonNR** is the default when you enable neural rendering. Choose Balanced, Quality, or Performance
  and run 1–20 passes. Each pass processes the previous result.
- **DLSS 5** is MoonSR's selector for imported runtimes. Supported options include NVIDIA `nvngx_dlssnr.dll`,
  AMDNR, and experimental DLSS5_INTEL. The Intel path is far from real time.
- **NR Superlite** reduces the model's working resolution on each axis and reconstructs the effect at full size.
  Choose Quality (75%), Balanced (67%), Performance (50%), or Ultra Performance (33%).

See the [neural rendering guide](documentation/NR_BRIDGE.md) for GPU compatibility and import instructions.

### Desktop and themes

The output stays above the game while other windows can cover it. MoonSR can close to the system tray.
Choose Windows 11 Light, Windows 11 Dark, Retro, or Retro Amber, or [import a custom theme](documentation/THEMES.md).
**Settings → Restore notices** brings back dismissed warnings and notices.

## Changelog

Each version links to its full GitHub release notes and installer. Dates use UTC.

[1.5](#15-series) · [1.4](#14-series) · [1.3](#13-series) · [1.2](#12-series) · [1.1](#11-series) · [1.0](#10-series)

### 1.5 series

#### [v1.5.4](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.5.4) — Live load order timings (2027-01-01)

- Follow game and generated frames from capture to display with resolution and frame rate indicators.
- See GPU processing times by stage and directional transfers between GPUs.
- Check total capture-to-Present latency, including the frame generation delay.

#### [v1.5.3](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.5.3) — Optional Lossless Scaling integration (2026-12-27)

- Choose **Settings → Application → Lossless Scaling → Integrate** to use compatible local models.
  Discovery is off by default. **Disconnect** removes the options.
- Select LSFG and upscalers independently with the existing load order and per-stage GPU controls.
- The built-in frame generation model is now called **MoonFG**.

#### [v1.5.2](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.5.2) — Frame recording (2026-12-17)

- Record 1–600 seconds of final output as PNG frames, lossless MOV or H.264 MP4.
- Choose a separate encoding GPU for MP4 with NVENC, AMF or Quick Sync, or use NVENC for lossless MOV.
- Save recording preferences for the Settings button and Ctrl+Alt+R.

#### [v1.5.1](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.5.1) — Sharpness hotfix (2026-12-15)

- Fixed an issue where raising Sharpness disabled V3 edge refinement at 1.5×.
- Updated the scaler description and setup instructions.

#### [v1.5.0](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.5.0) — MoonSR v3 (2026-12-15)

- Added MoonSR v3 to the scaler list, command line and GPU benchmark. V2 remains available.
- Added edge refinement at 1.5× with zero manual sharpening. V3 uses estimated motion and
  relative depth to decide where earlier frames can contribute detail.
- Removed the experimental label from Smart parallax and updated its help text. The effect is unchanged.

### 1.4 series

#### [v1.4.2](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.4.2) — Parallax occlusion mapping (2026-12-15)

- The new optional mode traces a short path through estimated surface height. A raised edge can hide
  part of a groove as the view changes. Existing Smart Parallax modes and saved settings remain available.
- Motion tracking steadies texture detail. The effect fades with estimated distance and reduces relief
  on smooth surfaces, in haze and in deep shadows.
- MoonSR estimates distance from camera movement. When the camera starts still, the effect favors the
  lower part of the picture. It can miss nearby walls or add relief to distant ground. If reflections
  shimmer, lower **Strength** or **Parallax amount**.

#### [v1.4.1](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.4.1) — Steadier thin lines in Temporal AA (2026-12-15)

- Temporal AA checks nearby pixels when a thin edge moves differently from the background.
  If two matches are too close to call, it uses the current frame’s Spatial AA result.
- In the [moving railing benchmark](documentation/BENCHMARKS.md#temporal-aa-in-v141), mean brightness
  error fell by one third on a one-pixel post moving two pixels per frame with zero estimated motion.
  The test detected no trail behind that post.

#### [v1.4.0](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.4.0) — MoonNR and faster DLSS 5 processing (2026-12-14)

- Added built-in MoonNR with three quality presets, 1–20 passes, and GPU status on Home and Neural rendering.
  Renamed the imported runtime option to DLSS 5 and preserved imported models and network settings.
- NVIDIA DLSS 5 can process the next frame while the previous one waits for display when frame generation is off.
  This can queue one extra frame. Compatible multipass setups can capture and estimate motion on the second GPU,
  sending only the enhanced image back.

### 1.3 series

#### [v1.3.6](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.3.6) — NVIDIA rendering stability (2026-12-12)

- Kept motion buffers allocated across capture gaps to avoid rebuilding cross-GPU transfers.
  Short submission stalls preserve detail history when capture motion continues. Actual capture breaks still reset it.

#### [v1.3.5](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.3.5) — Shared motion and depth (2026-12-12)

- Compatible stages now share one motion estimate per captured frame pair. Stages on the same GPU also reuse
  motion data, HUD masks, and depth.
- Smart Parallax and temporal upscaling share relative depth. The upscaler uses depth changes to discard
  old image data when a previously hidden surface comes into view.

#### [v1.3.4](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.3.4) — Display shaders (2026-12-12)

- Added a reorderable stack of nine individually adjustable effects, including two CRT modes with curvature controls.
  Existing single-effect settings migrate automatically.
- Shaders run last at output resolution. Load order shows the active count and links to the controls.

#### [v1.3.3](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.3.3) — Smart Parallax refinements (2026-12-12)

- Improved displacement on textured walls and floors. Reduced relief on smooth surfaces, strong reflections,
  and areas estimated to be farther away.
- Protected HUD elements earlier, matched relief height to the selected frame source, and split shader paths
  for processing before and after frame generation.

#### [v1.3.2](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.3.2) — NR Superlite (2026-12-05)

- Added Quality, Balanced, Performance, and Ultra Performance presets at 75%, 67%, 50%, and 33% of each
  working dimension. The full-size input guides reconstruction.
- Reduced NVIDIA multipass brightness drift and flicker in stationary areas. Neural rendering after frame
  generation now uses motion matched to the frame being processed.

#### [v1.3.1](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.3.1) — Independent Temporal AA (2026-12-04)

- Temporal AA can estimate motion on its own GPU with frame generation on or off. It preserves letterbox
  pixels and rejects stale history more reliably.
- Improved diagonal and shallow edges, reduced edge-mask memory, combined coverage and blending,
  and fixed the processing order of AA and Smart Parallax.

#### [v1.3.0](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.3.0) — Second-GPU frame generation and benchmarking (2026-12-01)

- Reduced motion-search cost above 50% flow scale when frame generation and upscaling use different GPUs.
  A slower second GPU can still cause uneven playback with V-Sync.
- Added per-GPU performance tests, wrapping interface text, and optional cursor confinement with a helper
  that releases the cursor if MoonSR stops responding.
- Introduced optional experimental matrix acceleration for motion analysis. It was slower than shaders
  on the RTX 5060 and RTX A400 in release testing.

### 1.2 series

#### [v1.2.3](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.2.3) — Cross-GPU transfer timing (2026-11-29)

- Requested a 1 ms Windows timer only while multiple GPUs are active to address intermittent transfer
  delays seen in benchmarks. Single-GPU operation stayed unchanged.

#### [v1.2.2](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.2.2) — MoonSR v2 (2026-11-29)

- Renamed the experimental temporal upscaler to MoonSR v2 and carried over saved selections.
- Optimized upscaling and motion estimation while preserving identical output in the release tests.
  The combined stages used 8–14% less GPU time across seven 720p-to-1080p replay clips on an RTX 5060.

#### [v1.2.1](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.2.1) — Temporal upscaling and window correction (2026-11-29)

- Improved stationary HUD text and edges, and sharpened games that already use temporal anti-aliasing.
- Added automatic correction for undersized game windows, leaving borderless and maximized windows alone.
- Implemented Directional and Temporal AA, with Spatial AA on generated frames. Added a Benchmark page
  and source-based upscaling test tools.

#### [v1.2.0](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.2.0) — Experimental anti-aliasing (2026-11-26)

- Added an optional Spatial AA stage after upscaling with per-GPU selection, quality, strength, and
  text and HUD protection. Home shows its status and GPU time.
- Added `moonsr_bench --aa-suite` and `--aa-sweep` for reference comparisons, settings sweeps,
  timing, and visual review.

### 1.1 series

#### [v1.1.4](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.1.4) — Neural rendering help (2026-11-25)

- Kept the About explanation visible after dismissing neural rendering notices.
  Replaced the restore switch with a **Restore notices** button.

#### [v1.1.3](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.1.3) — Persistent notices and recording (2026-11-25)

- Saved dismissed notices and warnings across restarts and added a way to restore them in Settings.
  Display capture can now include MoonSR's processed output.

#### [v1.1.2](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.1.2) — Smart Parallax edge fixes (2026-11-25)

- Reduced halos, false pauses caused by grain, and GPU time for height estimation. Improved motion reuse
  and HUD protection. Added an explanation when Motion depth falls back to Parallax.

#### [v1.1.1](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.1.1) — Dismissible notices (2026-11-24)

- Restored close buttons for notices, warnings, and errors in standard and Retro themes.
  Messages shrink and fade when visual effects are enabled.

#### [v1.1.0](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.1.0) — Smart Parallax and A/B comparison (2026-11-23)

- Introduced Shading, Parallax, and Motion depth with adjustable stage order and GPU selection.
  Improved handling of HUD boundaries, generated frames, dark scenes, and scene cuts.
- Added a Home comparison between raw capture and finished output.

### 1.0 series

#### [v1.0.2](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.0.2) — V-Sync and model compatibility (2026-11-23)

- Switched to three output buffers and fixed a frame-rate drop with neural rendering, frame generation,
  and V-Sync enabled together.
- Added hardware ID checks for RTX 20, 30, and 40 series cards and guided users toward the required
  FP16-patched model, including on professional RTX cards.

#### [v1.0.1](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.0.1) — Guided model setup (2026-11-22)

- Added per-GPU status, compatibility guidance, and validated NVIDIA, AMD, and Intel runtime imports.
- Added a manual update link in Settings. Updates keep imported runtimes and uninstalling removes them.

#### [v1.0.0](https://github.com/MoonirDev/MoonSR-Suite/releases/tag/v1.0.0) — First installer release (2026-11-22)

- Shipped the Windows installer, Fixed and Auto frame generation, uncapped output with V-Sync off,
  and neural rendering on a separate GPU.
- Added custom themes, a new logo, optional visual effects, tray support, and an output window that
  other apps can cover.
- Removed online learning, renamed the temporal upscaler to MoonSR, and added initial Smart Parallax settings.

## Build from source

Use Visual Studio with the C++ desktop workload (developed with Visual Studio 2026, MSVC 14.52; C++20), CMake
  3.24+, Ninja and the Windows SDK (for `fxc`). `tools\build.ps1` finds Visual Studio with `vswhere`.

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1                  # RelWithDebInfo into build\main
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -Config Debug
```

To build the installer (needs [Inno Setup 6](https://jrsoftware.org/isinfo.php)):

```powershell
powershell -ExecutionPolicy Bypass -File tools\make_installer.ps1   # Release build, then dist\MoonSR-Setup-<version>.exe
```

The version is set in one place: the root `CMakeLists.txt` (`project(MoonSR VERSION x.y.z)`).

Binaries are written to `build\main\bin`:

- `MoonSR.exe`: the application.
- `moonsr_cli.exe`: a scriptable driver.
- Test and benchmark tools: `moonsr_bench`, `moonsr_fgbench`, `moonsr_testpattern`, `moonsr_gpuload` and the smoke
  tests in `tests/`.

## Layout

| Path | Contents |
|---|---|
| `src/core`, `src/gpu`, `src/capture`, `src/present` | Types and logging; Direct3D devices and monitors; capture; output window |
| `src/upscale`, `src/framegen`, `src/neural` | Scalers and the MoonSR temporal upscaler; frame generation; MoonNR and vendor bridge host |
| `src/relief` | Smart parallax stage |
| `src/engine` | Pipeline thread. `engine.h` is the only API the UI uses |
| `src/app` | User interface |
| `shaders/` | HLSL, compiled with `fxc` at build time and embedded |
| `sdk/include` | C ABI for neural rendering bridges |
| `addons/moonsr_nr_bridge` | Neural rendering bridge (NVIDIA, AMD and Intel backends) |
| `tools/`, `tests/`, `benchmarks/` | Measurement tools, smoke tests, reference implementations |
| `installer/` | Inno Setup script for the Windows installer |
| `documentation/` | Architecture, benchmarks, known issues, research notes |

## Credits

- **MoonDev**: project owner. Defines the goals, tests on real games and makes the design decisions.
- **Claude** (Anthropic): wrote most of the code, shaders, tests and documentation with MoonDev, as an AI
  coding assistant in Claude Code. Commits it co-wrote carry a `Co-Authored-By: Claude` trailer.
- **ChatGPT Astra** (OpenAI): contributed code to MoonSR as an AI coding assistant.
- Third-party code and the projects it comes from are credited in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Licence

MoonSR is released under the [MIT licence](LICENSE).

The neural rendering bridge (`MoonSR_NrBridge.dll`, including OptiScaler code) and the optional
Lossless Scaling integration (`MoonSR_Lossless.dll`) are separate **GPL-3.0-only** add-ons loaded at run time.
MoonSR does not distribute Lossless Scaling or its models.
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) lists every third-party component and its licence.

MoonSR includes and downloads no NVIDIA, AMD or Intel runtime, model or weights. DLSS is a trademark of NVIDIA
Corporation. MoonSR is not affiliated with NVIDIA, AMD, Intel or Lossless Scaling.
