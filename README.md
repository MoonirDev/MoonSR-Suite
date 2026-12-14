# MoonSR Suite

**Version 1.3.4**

MoonSR brings upscaling, frame generation, and neural rendering (plus more to come) to any game, program or window.
It then shows the result in a borderless window at monitor resolution. It runs on Windows 10/11 and works across 
GPU vendors (NVIDIA, AMD, Intel). Lossless Scaling inspired the design. MoonSR does not inject anything into the 
game process.

It is an experimental personal project. Quality and speed claims come only from the measurements in
[documentation/BENCHMARKS.md](documentation/BENCHMARKS.md), with the hardware and settings stated there.

## Features

- **Shaders** applies an ordered stack of effects to the final SDR image. Add, reorder, and tune CRT Monitor or CRT TV with adjustable curvature, Handheld LCD, Game Boy Dot Matrix, Game Boy Pocket, Scanlines, Vibrance, Vignette, and Adaptive Sharpen. The stack runs at the end of **Load order** on the presentation GPU.
- **Screenshots and recording:** screen capture can include the final scaled image. Capture the display to include MoonSR processing; capturing the game alone records its original image.

- **Notices:** closed notices and warnings stay dismissed across restarts. Restore them with the Restore notices button in Settings.

- **Capture:** Windows Graphics Capture of any window, with the cursor drawn in software.
- **Cursor:** stays inside a windowed game while it is in front, so it cannot slide off it in menus (Alt+Tab or Ctrl+Alt+S
  frees it; can be turned off on the Upscaling page; limits in [KNOWN_ISSUES](documentation/KNOWN_ISSUES.md)).
- **Upscaling:** Nearest, Bilinear, Catmull-Rom, Lanczos-3, MoonSR Spatial (edge-adaptive) and MoonSR v2
  (temporal reconstruction from estimated motion), plus sharpening.
- **Frame generation:** Fixed mode (2X to 20X) or Auto mode (type a target frame rate; MoonSR generates as many
  frames as needed, placing each at its true time between real frames). With V-Sync off it is not capped to the
  display's refresh rate. Motion is estimated from the captured frames only. HUD protection applies to generated
  frames.
- **Neural rendering (optional):** [MoonNR](documentation/NR_BRIDGE.md) uses a built-in Direct3D 11 shader model
  for local lighting and detail. Select a quality preset and 1–20 passes. Select **DLSS 5** on the
  Neural rendering page to use separately installed model files on supported cards:
  - NVIDIA: your DLSS Neural Rendering model (`nvngx_dlssnr.dll`).
  - AMD: the AMDNR runtime.
  - Intel: the DLSS5_INTEL runtime (experimental and far from real time).

  **NR Superlite** reduces the model's working resolution on each axis and reconstructs the neural effect at full size.
  Choose Quality (75%), Balanced (67%), Performance (50%), or Ultra Performance (33%).

  See [documentation/NR_BRIDGE.md](documentation/NR_BRIDGE.md).
- **Frame generation hardware acceleration (experimental, off by default):** runs part of the motion analysis on NVIDIA tensor
  cores, AMD matrix cores or Intel XMX cores, with shaders as the fallback. A bar on the page shows when it is really in use. It
  is slower than the shaders on the two NVIDIA GPUs tested, and untested on AMD and Intel.
- **GPU per stage:** on the Load order page, each stage (neural rendering, frame generation, upscaling,
  anti-aliasing, Smart parallax) can run on
  its own GPU; frames are copied between GPUs where consecutive stages differ. NVIDIA neural rendering on a second GPU
  runs in a small helper process (`MoonSR_NrHost.exe`).
- **Smart parallax (experimental):** adds surface relief to textured parts of the captured picture. Shading adds
  highlights and shadows. Parallax also shifts surface detail by up to 3 output pixels. Motion depth reuses compatible
  frame-generation motion and uses Parallax when that motion is unavailable. See the
  [Smart parallax design](documentation/research/screen_space_relief.md).
- **Anti-aliasing (experimental):** a spatial filter that finds the ends of hard edge runs and reconstructs their
  coverage, leaving straight edges, text, HUD strokes and fine texture alone. **Spatial** is the default; **Directional**
  is a roofline-safe 45-degree corner gate (top eligible in the synthetic suite); **Temporal** is an experimental
  motion-compensated history tier on real frames.
  It is off by default,
  sits after upscaling in Load order, and can run on its own GPU. A ground-truth benchmark (`moonsr_bench --aa-suite` /
  `--aa-sweep`) ranks settings and writes a visual review pack. See the
  [anti-aliasing design note](documentation/research/anti_aliasing.md).
- **Benchmark:** measures what each feature costs on the GPU you choose, in milliseconds and as a share of that GPU at your
  target frame rate: upscaling between common resolutions, frame generation (and how many frames per second the GPU can
  generate), each neural rendering pass, anti-aliasing and Smart parallax. Results can be copied or saved as CSV.
- **Themes:** Windows 11 Light, Windows 11 Dark, Terminal and Amber Terminal, plus your own `.moontheme` files
  ([documentation/THEMES.md](documentation/THEMES.md)). Optional transparency, glow and animations.
- **Notices and warnings:** close them with the × button. They briefly shrink and fade when visual effects are on.
- **Output window:** stays directly above the game, so other windows can be placed over it. MoonSR can close to the
  system tray.
- **Scheduling:** MoonSR runs at the realtime GPU scheduling class, so its work goes ahead of the game's on a busy
  GPU.

Displayed frame rate includes generated frames. It is not the game's frame rate and does not reflect input
responsiveness.

## Install

Download `MoonSR-Setup-<version>.exe` and run it. It installs for the current Windows user into
`%LOCALAPPDATA%\Programs\MoonSR` without an administrator prompt and needs no internet connection or extra runtime.

- **Updating:** run the newer installer. It updates the existing installation in place; your settings, themes and
  models in `%LOCALAPPDATA%\MoonSR` are kept. Close MoonSR first (the installer asks if it is running).
- **Uninstalling:** Windows Settings > Apps > MoonSR, or the uninstaller in the Start menu. It removes the program
  and any neural rendering runtimes you imported through MoonSR, and asks whether to also delete your settings
  (default: keep them).
- The installer is not code-signed yet, so Windows SmartScreen may warn the first time.

### No internet connection, ever

MoonSR never connects to the internet: no update checks, telemetry, analytics, downloads or accounts. It will not
gain any such feature. Links in the app (for example to this page) open in your own web browser; MoonSR itself sends
nothing. Neural rendering runtimes you install yourself (NVIDIA, AMD or Intel) are third-party software that MoonSR
loads but does not control.

**Updates are manual.** Settings > Application has a link that opens the releases page in your browser; download
the newer installer and run it. Your settings are kept.

## Requirements

- Windows 10 or 11. A Direct3D 11 GPU (feature level 11_0, Shader Model 5.0).
- To build: Visual Studio with the C++ desktop workload (developed with Visual Studio 2026, MSVC 14.52; C++20), CMake
  3.24+, Ninja and the Windows SDK (for `fxc`). `tools\build.ps1` finds Visual Studio with `vswhere`.
  Optional: the Vulkan SDK 1.3.290+ for frame generation's hardware acceleration.

## Build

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

## Releases

- **1.4.0** (2026-12-14) adds MoonNR, a built-in Direct3D 11 neural renderer with its own quality
  presets and up to 20 passes. The optional model-based runtime is labeled DLSS 5. NVIDIA DLSS 5 can now
  overlap inference with presentation and capture directly on a separate neural GPU for multipass rendering.
- **1.3.6** (2026-12-12) keeps NVIDIA neural motion buffers allocated across capture gaps and preserves detail history
  through submission stalls when capture remains continuous. Reduces cross-GPU stalls with FP16 neural rendering.
- **1.3.5** (2026-12-12) shares one motion estimate per capture pair across Frame Generation, MoonSR upscaling,
  Temporal AA, Smart Parallax, and the bundled NVIDIA bridge when compatible. Smart Parallax and MoonSR upscaling
  also reuse relative depth estimated from capture motion.

- **1.3.4** (2026-12-12). Smart Parallax improves surface displacement, filters strong highlights and distant surfaces, and protects the HUD earlier.
- **1.3.2** (2026-12-05). NR Superlite adds four quality presets that scale the selected Working resolution. It uses
  the full-size input to guide reconstruction. On NVIDIA, Superlite also reduces accumulated brightness shifts
  at three or more passes, and Neural Rendering uses a frame-matched motion guide to reduce flicker.

- **1.3.1** (2026-12-04). Temporal anti-aliasing estimates motion independently of Frame Generation and runs on its
  selected GPU. Directional AA handles both diagonal slopes. The AA filter combines coverage and blending into one
  pass and preserves letterbox pixels. Custom load orders now apply Smart parallax and AA in the selected order.

- **1.3.0** (2026-12-01): frame generation on a second GPU is faster above 50% flow scale (RTX 5060 + RTX A400, 1080p, 70%: about
  67 to 97 generated frames per second in a benchmark; with V-Sync it can still be choppy, see the known issues). New performance
  test on the Benchmark page. Subtext wraps; the Retro themes are now Terminal and Amber Terminal. The cursor stays inside the game window while scaling. Adds experimental hardware
  acceleration for frame generation (tensor, matrix or XMX cores), off by default: it is slower than the shaders on the two
  GPUs tested. None of this has been measured in games by the final build.
- **1.2.3** (2026-11-29): fixes a delay of up to about 15 ms per frame that could occur under some conditions when a
  stage runs on another GPU. Measured in a transfer benchmark; how often it
  happens in games is not known.
- **1.2.2** (2026-11-29): MoonSR (experimental) is now called MoonSR v2; saved settings carry over. MoonSR v2 and its
  motion estimation, which frame generation also uses, take 8 to 14% less GPU time on an RTX 5060 in the measured clips
  (720p to 1080p), with identical output.

- **1.2.1** (2026-11-29): improves the MoonSR temporal upscaler (experimental): cleaner HUD text and edges, fewer
  stair-steps on still HUD elements, and a sharper picture on smooth (TAA-style) games. MoonSR now corrects game windows
  that Windows squeezes below their resolution, which blurred the picture. Anti-aliasing: the Directional mode protects
  shallow rooflines and the experimental Temporal mode works on real frames. Adds a Benchmark page for developers. The
  upscaler does not match DLSS, FSR 4 or XeSS 2; results and limits are in
  [BENCHMARK_FRAMEWORK.md](documentation/BENCHMARK_FRAMEWORK.md).

- **1.2.0** (2026-11-26): adds the experimental Anti-aliasing stage to Load order (after upscaling by default) with
  its own page, Home status, per-stage GPU and text/HUD/thin-line protection. The spatial filter is a pattern-based
  morphological pass that only touches staircase ends; a 4 px texture keeps its contrast and high-pass energy. The
  source tree also gains a ground-truth benchmark suite and automated settings sweep (`moonsr_bench --aa-suite` /
  `--aa-sweep`) with a visual review pack, measured on Helldivers 2, Black Mesa and ATLYSS. Anti-aliasing stays off by
  default.

- **1.1.4** (2026-11-25): Added a permanent explanation under About in the Neural rendering tab. Replaced the Settings switch for restoring dismissed notices with a button.

- **1.1.3** (2026-11-25): Notices and warnings stay closed across restarts, with a Settings button to restore them and the closing animations kept. Screenshots and screen recordings can now include the final scaled image.

- **1.1.2** (2026-11-25): improves Smart parallax around edges and during frame generation, reduces false pauses
  from grain, and explains when Motion depth falls back to Parallax.
- **1.1.1** (2026-11-24): restores the close button on notices and warnings, including the short closing animation.
- **1.1.0** (2026-11-23): adds experimental Smart parallax with Shading, Parallax and Motion depth. Smart parallax
  can move in Load order and run on a GPU of its own. Motion depth works with frame generation off. Home adds an
  A/B comparison of the raw capture and the finished image.
- **1.0.2** (2026-11-22): fixes. Frame generation with neural rendering and V-Sync on no longer drops to about 95 fps
  (60 fps game, 2X: now 120 fps, the same as with V-Sync off); the output window uses three buffers. The neural
  rendering setup now requires the FP16-patched model on RTX 20, 30 and 40 series cards (identified by hardware ID,
  including professional RTX cards) and explains it when the standard model is selected.
- **1.0.1** (2026-11-22): guided neural rendering setup on the Neural rendering page (status per GPU, the next step for
  each, and Import buttons for `nvngx_dlssnr.dll`, the AMDNR release zip or files, and the DLSS5_INTEL bundle and
  weights); clearer supported-card wording; an Updates row in Settings with a link to the releases page; uninstalling
  now also removes runtimes imported through MoonSR.
- **1.0.0** (2026-11-22): first versioned release with an installer. Frame generation Fixed (2X-20X) and Auto
  (target frame rate) modes; no refresh-rate cap with V-Sync off; neural rendering on a GPU other than the one driving the monitor; themes with custom
  theme import; new logo; close to tray; groundwork for Smart parallax; output window that other windows can cover; online learning removed and the
  temporal upscaler renamed MoonSR.

## Layout

| Path | Contents |
|---|---|
| `src/core`, `src/gpu`, `src/capture`, `src/present` | Types and logging; Direct3D devices and monitors; capture; output window |
| `src/upscale`, `src/framegen`, `src/neural` | Scalers and the MoonSR temporal upscaler; frame generation; host side of the neural rendering bridge |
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

The exception is the neural rendering bridge (`addons/moonsr_nr_bridge/`, including the `neural_rendering/`
sources it compiles). It contains OptiScaler code and is therefore **GPL-3.0-only**. It builds as the separate `MoonSR_NrBridge.dll`, which MoonSR loads at run time.
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) lists every third-party component and its licence.

MoonSR includes and downloads no NVIDIA, AMD or Intel runtime, model or weights. DLSS is a trademark of NVIDIA
Corporation. MoonSR is not affiliated with NVIDIA, AMD, Intel or Lossless Scaling.
