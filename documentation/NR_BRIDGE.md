# MoonSR Neural Rendering runtimes

## MoonNR

MoonNR is the default when neural rendering is enabled. It runs on Direct3D 11
feature level 11_0 or higher with Shader Model 5 pixel shaders. Inference uses standard floating-point shader
operations and embedded weights. Select **DLSS 5** to use the existing bridge. It loads the installed NVIDIA, AMD, or Intel backend for the selected GPU.
Settings saved before a runtime selector existed default to MoonNR. Imported models remain available in
the **DLSS 5** option.

MoonNR keeps its quality preset separate from the DLSS 5 network selection. Old Runtime 0 profiles retain their
shader quality. Runtime 1 stays on the same backend under the DLSS 5 label, and retired Runtime 2 profiles open on MoonNR. The pass slider accepts
1–20 iterations. Each iteration processes the previous output on the selected GPU. The first pass crops the input
and the final pass applies picture adjustments once. More passes increase GPU cost and can exaggerate detail.

Choose the Neural rendering GPU in Load order before starting scaling. Auto follows the output monitor.
The main GPU handles capture, upscaling and presentation. Home and Neural rendering show the active neural GPU
once it has processed a frame. Keep MoonSR_NrHost.exe and MoonSR_NrBridge.dll beside MoonSR.exe for the **DLSS 5** option.

**Model** switches between **MoonNR v1** and **MoonNR v2** during scaling. Existing profiles and
Restore defaults use v1. MoonSR saves the choice in `Neural/MoonModel` separately from the DLSS 5
model. Start with Balanced and one pass. A second pass refines the first result. V2 reduces the
strength of later corrections to limit excessive contrast and sharpening.

**MoonNR v1** reads the current frame and predicts two luminance residuals for local detail and tone.
V1 samples surrounding light at 1 and 4.5 pixels. A wider 11.5-pixel sample on bright areas helps
roll off the center and edges of broad reflections together. Warm midtones get local contrast while darker
faces receive less correction. There is no geometry synthesis.

**MoonNR v2** estimates indirect light, tint and surface reflectance from three neighborhoods
around each sample. A 24 → 24 → 12 → 4 network trained on paired Cycles renders predicts the
change in diffuse lighting and the strength of the glossy contribution. The shader also checks
for bright ridges, samples nearby visible color along the local slope, and uses depth confidence
for contact shading. One estimate and one face mask serve every pass on the frame. The face
mask guides contour shading around existing features. No landmarks are moved.

A 36 → 32 → 24 → 3 network estimates highlight recovery, confidence and falloff.
It measures color, brightness and the direction of the brightness gradient in
three rings around the original pixel. Opposing samples guard against false
shadows beside silhouettes. Darkening requires evidence of nearby shade or
occlusion on the receiving surface. A separate estimate uses the location of bright areas and the
extent of a material, with relative depth where available, to shade curved surfaces.
All passes reuse the original estimates. This is a screen-space approximation. A lamp
outside the frame cannot be reconstructed reliably, and bright paint or lettering can
resemble a reflection. Neural Texture Upscaling still controls only texture detail.

For gameplay, v2 also measures the average color and variation in small regions of the
original frame. It uses those measurements to lift neutral surfaces in shade and deepen
warm, directly lit materials. The shading fades near black, bright skies and high-contrast
edges. Isolated skin-colored patches receive less facial shading.

Low-resolution draws measure lighting once per frame. At 1920 × 1080 the first
produces a 160 × 90 light grid. The second reads this grid at two radii to estimate
the ambient color, brightness, coverage of cool lights and wider lighting contrast.
It also measures the prevailing color cast and the share of smooth surfaces with
samples spread over a wider field. Both estimates use 40 × 23 RGBA16F grids.
All three grids are shared by all passes and contain no history.
The wider estimate helps separate sunlit pavement from warm metal in shadow.
Around a cool strip light, v2 brightens the core and reduces the surrounding glow.
In SDR a saturated channel can stay at its limit while other channels brighten.

The next draw estimates illumination at the receiving surface. It groups samples
with similar chromaticity and reduces the weight across reliable depth changes.
It also checks how much of the neighborhood is already dark before deepening folds.
When the same yellow cast appears on widely separated surfaces, the shader treats it
as diffuse illumination. This avoids darkening a whole landscape like isolated metal.
Two local sampling radii guide the transfer of light from a ridge to a nearby recess.
A 40 → 28 → 20 → 4 network uses 25 samples of the original light grid to estimate
diffuse RGB changes and a separate specular contribution. Training used independent
Cycles renders. The response falls off outside the training range and along silhouettes.
Every pass uses the same original estimates. The model works offline.

These are screen-space estimates. The stage has no access to game materials or
off-screen light sources.

**Neural Texture Upscaling** is optional and defaults to off for v2. An extra draw reads
8 × 8 neighborhoods and estimates three filter coefficients and a confidence value per
output pixel. The first pass uses these values to recover directional texture and checks
the original light grid for shallow detail on shadowed surfaces. Later passes refine
the lighting without applying the texture filter again. Turn the switch off if fine details
shimmer or compressed footage looks too sharp.

V2 tracks recent illumination changes on compatible surfaces. A moving shadow can
reduce the direct light while nearby points on the same surface keep their exposure.
The filter checks local color, depth confidence and motion, and discards history at cuts.
Moving occluders and painted details can still lead to incorrect shading.

The output size stays the same. Use the Upscaling page to change frame dimensions.
The switch persists as `Neural/NeuralTextureUpscaling` and has no effect on v1 or DLSS 5.

V2 requests motion and depth for real frames, even with frame generation off. It uses
the existing shared estimator and its settings when another stage already runs it.
For standalone v2, the estimator works at 25% flow scale. On a separate neural GPU,
the motion field, cut flag and current depth use the existing cross-adapter transport.

When depth is available, an extra draw on the light grid checks bright regions against
their surroundings. For each likely lamp, it samples relative inverse depth at the
light, at the receiving surface and at three points between them. Greater depth separation
weakens the reflected light. A nearer object in between can block it. The shader
adds a bounded amount of the visible light's color and reuses the result for all
passes. Camera motion supplies relative depth, so these distances have no physical
units. Stationary cameras, independent motion and scene cuts can leave no reliable
depth. The color-based estimate remains available in those cases and in split view.

V2 retains two small RGBA16F surfaces on the selected GPU, normally at one quarter of
the width and height. The illumination estimates also use paired light grids.
At the selected inference resolution two RG16F targets retain the original
luminance and first-pass tone estimate. At Balanced 1080p the pair uses about
8.9 MiB. Only the first pass updates this history. Later passes refine the
current frame without accumulating new history or sharpening previous frames.
Backward reprojection uses flow confidence, local lighting and
reflectance agreement to reject stale data. Without compatible flow, reuse is limited
to nearly unchanged samples in place. No future frame is needed. Generated frames
use a temporary estimate and leave the previous real capture available. Settings changes,
capture gaps, crop or format changes and explicit resets invalidate history. Shared scene cuts
disallow temporal blending. Only estimates are reused across frames, never final image pixels.

Lighting and reflections are screen-space approximations. Captured color cannot reveal hidden
objects, physical material parameters or off-screen lights. Bright paint can resemble a
reflection. Lower **Local tone** or select v1 if the simulated lighting is too strong.

**Enhance faces** under Appearance defaults to on. Turn it off to protect estimated faces while
enhancing the rest of the scene. This switch is independent of the DLSS 5 skin controls. MoonSR saves it
as `EnhanceFaces` in the Neural section and applies changes during scaling. Picture controls still apply.
Small, occluded or unusually lit faces can be missed. Similar colors and shapes can also be protected.

V2 always runs the face classifier. V1 runs it when face enhancement is off.
One small embedded network (87 inputs, 24 and 12 hidden units) examines
29 samples per mask cell. The classifier runs on the original crop once per frame. A filtered mask
attenuates both tone and detail in each pass. The grid uses one cell per 8 to 16 pixels on each axis.
No additional model, vendor runtime, CPU readback or temporal history is needed. The weights were trained
using labelled procedural heads and negative material renders. The optional training script
`tools/benchmarks/train_face_mask.py` expects those local NPZ datasets and PyTorch.

Composition adds bounded native-resolution detail, protects hard edges and preserves alpha.
V2 can also apply a small color shift in SDR. The SDR gain limit leaves one code of headroom for
colors below full scale. Low-contrast overlays can still change. The SDR
path accepts BGRA8 and RGBA8. The HDR path uses scRGB float, preserves signed RGB channels and keeps highlights above
SDR white. Picture adjustments apply when enabled.

**Balanced** uses up to 75% of the frame per axis for inference, **Quality** uses 100%, and **Performance** uses 50%.
Working resolution and NR Superlite multiply that scale. The inference texture is capped at 3840 × 2160 while
composition stays at the stage input size. The Neural rendering stage can run on a separate adapter through MoonSR's
existing frame transport. MoonSR bypasses MoonNR and reports the error if it cannot initialize or process a frame.

The 8 → 12 → 2 ReLU model was fitted to deterministic procedural examples of surfaces with simplified and enhanced
lighting. The training script creates the examples, reports held-out error, and exports the HLSL weights. To reproduce
the checked-in weights with Python 3 and NumPy, run `python tools/benchmarks/train_shader_nr.py --check`. To test the
runtime from a local build, run `moonsr_nr_engine_smoke --shader-fixture` for readback and GPU timings, or
`moonsr_nr_engine_smoke --shader 0 live` for window capture and presentation. `MOONSR_NR_SMOKE_ADAPTER` selects an adapter
by name. Set `MOONSR_NR_SMOKE_STAGE_ADAPTER` to exercise a separate Neural rendering GPU in the window test.
For v2 window tests run `moonsr_nr_engine_smoke --moonnr-v2 0 gaps` or
`moonsr_nr_engine_smoke --moonnr-v2 2 live`. In the CLI use
`--neural moonnr --nr-model v2 --nr-quality balanced --nr-passes 2 --nr-texture`.
Omit `--nr-texture` to disable texture reconstruction. The earlier `--neural shader` name still works.
The preview includes the v2 weights. The active texture model uses four high-resolution
CC0 scans from Poly Haven plus simulated changes in sampling, compression and lighting.
The [source manifest](../tools/benchmarks/moonnr_optics/expected.csv) identifies the
training, selection and validation maps and their SHA-256 hashes. To reproduce the texture
weights from the repository root, run the following commands with Python, PyTorch,
NumPy, Pillow and SciPy installed. Only the training data download needs a connection.

~~~powershell
.\tools\benchmarks\moonnr_optics\sources.ps1
python tools/benchmarks/train_moonnr_optics.py --data tools/benchmarks/moonnr_optics/data --output detail-retrained.hlsli
~~~

The scripts in `tools/benchmarks` can train them separately.
`train_moonnr_surface.py` and `train_moonnr_radiance.py` use independent paired Cycles NPZ files.
The latter expects two folders of numbered files containing `seed`, display-space `rgb`,
`diffuse`, `reference` and `material` arrays. It partitions by seed and skips evaluation-only
files. `train_shader_nr_texture.py` generates procedural data. Training requires NumPy,
PyTorch, Pillow and SciPy. Neither gameplay nor DLSS 5 output is used for training.

`train_moonnr_gloss.py` generates synthetic material patches with an attenuated or
broadened reflection, along with matte controls and occluding surfaces. The exported
weights are compiled into the pixel shader. Training tools are unnecessary at runtime.

```powershell
python tools/benchmarks/train_moonnr_radiance.py <closeups> <scenes> --output build/radiance
python tools/benchmarks/train_shader_nr_texture.py --output build/texture
python tools/benchmarks/train_moonnr_gloss.py --output build/shader_nr_gloss.hlsli
```

For v1 at 1080p Balanced on an RTX 5060, one and two passes measured 0.105 and 0.213 ms with
Enhance faces on. With protection enabled, they measured 0.134 and 0.245 ms. These median GPU
timestamps on a synthetic texture exclude capture, presentation, frame generation and adapter transfers.
Start with one pass. Additional passes can deepen shadows and emphasize fine texture. The GPU fixture
tests live face switching through three passes, background processing, alpha, gradients, motion, crop,
serial output, picture adjustments and scRGB. The v2 fixture also checks for clipping
on a cool strip light, then holds the image fixed while changing only the source depth,
occlusion, motion confidence and cut flag. Standalone v2 timings include the cost of
computing shared motion and depth when no other stage needs them.

## DLSS 5

With **DLSS 5** selected, MoonSR loads `MoonSR_NrBridge.dll` from the same folder as `MoonSR.exe`.
The bridge owns vendor runtime loading, motion guides where supported, shared-resource synchronization, model evaluation,
and the OptiScaler composition pass. MoonSR sends the image at the selected position in the load order. For
NVIDIA, MoonSR also sends the original Windows Graphics Capture image as the optical-flow guide when an earlier
stage has transformed a real capture.

With NVIDIA DLSS 5 and frame generation off, MoonSR allows up to two frames in flight. This lets
inference start while the previous frame waits for display. The wait before capture still bounds the
queue. Under sustained load the extra slot can add up to one queued frame. Switching to MoonNR,
disabling neural rendering or starting frame generation restores the usual one-frame limit.
Run `moonsr_gpu_smoke --present 2 --vsync --check-overlap` to exercise both transitions.

The C ABI is [moonsr_nr_bridge.h](../sdk/include/moonsr_nr_bridge.h), version 6, with compatibility for versions 4 and 5. The `MoonSR_NrBridge` target builds
the bridge and `NeuralRendering_nvngx.dll` from the sources in `addons/moonsr_nr_bridge/neural_rendering`; the MoonSR target
builds both beside the executable. The separate `MoonSR_NrBridgeTemplate` is an ABI example only.

The Neural rendering page selects the imported runtime file independently of its network hint (default,
Original A, or Fast B). It also sets 1–20 passes, 25–100% working resolution, style, model intensity, local
structure and tone, automatic skin detection and skin strength, and detail and colour transfer. Settings can
be edited during scaling. MoonSR applies them between frame schedules. Changing the runtime, network, number
of passes, working resolution, or Superlite preset can rebuild model resources. Fast is a hint and older runtimes may ignore it.
Later passes have independent model histories and use zero local tone, matching the reference multipass behavior.

When NVIDIA DLSS 5 runs two or more passes on a separate GPU, MoonSR can capture directly on
that GPU and calculate motion there. Only the enhanced image crosses back to the main GPU for
presentation. This keeps the requested pass count, model and working resolution. The main GPU
handles capture when upscaling precedes DLSS, a temporal upscaler is active, or frame generation,
anti-aliasing, Smart Parallax, split view or recording needs the original. If direct capture fails,
MoonSR falls back to capture on the main GPU.

To check live switching with separate GPUs, set the two smoke-test adapter variables above and run
`moonsr_nr_engine_smoke <model-id> 0 multipass-live`. Repeat with order 4 for upscaling before DLSS.

**NR Superlite** in Neural Rendering → Model and performance scales the selected Working resolution on each axis.
Choose Quality (75%), Balanced (67%), Performance (50%), or Ultra Performance (33%). Quality is the default.
For example, Balanced with a 50% Working resolution runs at 33.5% of the capture size per axis. The full-size original guides an edge-aware reconstruction
of the neural edit before composition. The model input uses a centre-weighted area average in approximate linear light to
retain small bright features. Reconstruction gives greater weight to samples whose colour matches the full-size original.
As the effective working size decreases, reconstruction preserves more of the original at edges the model input cannot represent.
On NVIDIA at very low working resolutions, the resolve uses the previous source frame to relax the colour match where
the image changes. This reduces variation in fine moving details as they cross the model's sampling grid.
With three or more NVIDIA passes, Superlite measures the first and final model outputs on the GPU and partially corrects
the accumulated brightness shift. Larger shifts receive a stronger correction. The GPU calculates the correction once per
frame and the resolve preserves the last pass's detail without additional model evaluations.
NVIDIA and AMDNR use the same composition shader.
With Intel, MoonSR downsamples on the GPU before the runtime's BGRA8 readback, invokes the runtime at 1.0× on that
smaller input, and reconstructs the difference between the runtime input and result after upload. The toggle defaults
to off. Version 5 bridges support Quality and version 6 adds the other presets.

Picture adjustments apply after neural composition at the selected neural stage. They use the reference Picture
pass: exposure, contrast, midtones, shadows, highlights, saturation, vibrance, temperature, tint and sharpening.
The controls update on the next captured frame without rebuilding the model. Disabling Picture keeps its values;
Reset picture restores neutral values without changing the enable switch or model settings.

The bridge uses the reference pipeline's NVIDIA Optical Flow implementation, model calls, shared D3D11/D3D12
fences, and pinned OptiScaler composition shader. It is an experimental community implementation, not an
NVIDIA-supported integration. Its first supported capture format is SDR BGRA8. When neural rendering follows frame
generation, each scheduled output supplies its own optical-flow guide. Motion history resets if the engine switches
between scheduled outputs and real captures. WGC dropping an intermediate frame preserves history when the remaining
captures are in order and at most 250 ms apart. Scene cuts, resizes, pauses and reordered timestamps still reset history.
When `MOONSR_NR_TRACE=1`, the bridge logs the working extent and cumulative history resets and scene cuts every 20 evaluations.
The NVIDIA SDR resolve can blend one previous raw model result in stationary source patches to reduce small frame-to-frame
changes. It uses the existing frame slots and skips the blend during a history reset or immediately after an appearance change.
The source and license notices are in `addons/moonsr_nr_bridge/neural_rendering/NOTICE.md` and that directory's `licenses/` folder.

## Required bridge behavior

- Export `MoonSR_NrBridge_GetApi` for ABI version 6. The bundled bridge also accepts ABI versions 4 and 5.
- Optionally export `MoonSR_NrBridge_UpdateSettings` to accept live settings on the processing thread. MoonSR
  recreates bridges that only expose the base ABI when their settings change.
- Accept MoonSR's D3D11 device and immediate context at creation.
- Process the supplied stage input, which may be upscaled or generated, and use `flowGuide` for motion.
- Return an enhanced texture from the supplied D3D11 device. If using motion history, use the supplied
  guide and reset history when the `reset` field is nonzero.
- Keep a returned texture alive until the next `Process` call or `Destroy`.
- Return a specific error string on initialization or processing failure. If Neural Rendering fails after a
  live change, MoonSR reports the error, bypasses the neural stage, and continues scaling.

MoonSR uses a model supplied by the user. For RTX 20, 30, and 40 series, select the patched FP16
`nvngx_dlssnr.dll`. If the file is beside `MoonSR.exe`, the Neural rendering page offers it under
**Local model file** for review and import. The bridge uses the imported model and the installed NVIDIA NGX core.

## Guided setup and import (1.0.1)

The Neural rendering page starts with a **Set up neural rendering** panel: one card per GPU with its status and next
step (NVIDIA: import `nvngx_dlssnr.dll`; AMD: import the AMDNR release zip or choose its `.dll` and `.pak`; Intel:
import the DLSS5_INTEL bundle and the user-converted weights). Supported cards: NVIDIA GeForce RTX, Radeon RX 7000 /
RX 9000 (and RDNA 3-class APUs, by PCI device ID in `nr::ClassifyAmd`), Intel Arc A/B (by name). Imports
(`src/app/nr_import.cpp`) read the zip directory first and reject unsafe paths, links, encryption and oversized
archives, extract only the needed files with Windows' own `tar.exe` into a temporary folder, and install into
`amd-nr` / `intel-nr` beside MoonSR.exe through a staging folder and renames (all or nothing). Nothing from an archive
is executed by the importer. After an AMD import, a child `MoonSR.exe --nr-probe-load <dll> LmxxfNrGetApi` loads the
runtime without calling it, to report load errors in plain language; Intel is checked from the DLL's export table.
Imported runtimes survive updates and are removed by the uninstaller. MoonSR never downloads them.

## AMDNR

The AMD path uses the lmxxf C ABI and character-mask mapping from the supplied AMDNR OptiScaler source.
MoonSR calls the runtime on its own Direct3D 12 queue on the GPU chosen for Neural rendering. It converts the SDR
capture to linear colour, queues HIP inference, and composes the result for the same captured frame.
The bridge uses AMDNR's colour-only frame path on Radeon RX 7000, RX 9000, and the RDNA 3-class APUs
supported by that runtime. RX 6000 support requires a different runtime.
The model supports up to three passes. Original selects the full network. The style and local-tone controls
are available on NVIDIA. The remaining supported controls and picture adjustments work during scaling.

Install the matching `LmxxfNrRuntime.dll` and `LmxxfNrRuntime.pak` from
[`AMDNR-v0.3.5.6.zip`](https://github.com/3zwr1/AMD-NR---OptiScaler/releases/tag/Alpha0.3.5.6) in `amd-nr` beside
`MoonSR.exe`. Keep any runtime DLL dependencies from that release beside the runtime and follow its GPU
and HIP driver requirements. On the **Load order** page choose the Radeon GPU for Neural rendering, then enable **Neural rendering**.
The AMD backend takes its model from the AMDNR pack. The MoonSR **Active model file** picker serves NVIDIA.

With a supported Radeon GPU, run `MoonSR_NrBridgeSmoke.exe --amd "path\to\LmxxfNrRuntime.dll"`
to exercise frame processing, live resolution changes, and picture adjustment. The pack must be beside that DLL.

## Intel (DLSS5_INTEL)

On an Intel GPU the bridge drives the DLSS5_INTEL runtime, `d5c_chain.dll` from
[github.com/geladons/DLSS5_INTEL](https://github.com/geladons/DLSS5_INTEL) (Apache-2.0, reference commit `7e8e039`).
That runtime runs the DLSS NR network on Vulkan cooperative matrices (`VK_KHR_cooperative_matrix`, XMX on Arc).
MoonSR bundles none of it: build `dlss5/chain` yourself (it needs the Vulkan SDK) or take `d5c_chain.dll` and its
`.spv` shaders from that project's release bundle, and supply your own weights.

Install into an `intel-nr` folder beside `MoonSR.exe`:

- `d5c_chain.dll`
- its compute shaders (`gemm.spv` and the rest of the `.spv` files)
- `dlssnr-logical.safetensors`: the weights in that project's logical layout, extracted from your own
  `nvngx_dlssnr.dll` (see its `docs/weights-format.md`; NVIDIA's data, never redistributed)

Then choose the Intel GPU for Neural rendering on the **Load order** page and enable **Neural rendering**. The bridge
(`addons/moonsr_nr_bridge/intel_model.cpp`) works like this:

- **One pass, one network.** Working resolution maps to the runtime's scale (33-100 %) and changes live.
- **Settings.** Intensity, local tone, local structure, skin, auto mask, style and colour strength go to the
  runtime's Phase 30 controls. Picture adjustments run afterwards in the bridge's D3D11 picture pass.
- **CPU data path.** The runtime's C ABI takes CPU buffers, so each frame is read back, processed and uploaded
  again. This is the only CPU readback in MoonSR's frame path. The call blocks the pipeline thread for the whole
  processing time.
- **Adapter selection.** `dlss5_create` cannot be given an adapter and prefers any discrete GPU. While the backend
  is active the bridge therefore sets `VK_LOADER_DRIVERS_SELECT=*igvk*`, so the Vulkan loader only offers Intel
  drivers. `MOONSR_INTEL_NR_DRIVERS` overrides the pattern; the previous value is restored afterwards.
- **Speed.** DLSS5_INTEL's own measurements: about 210 ms per frame at 960x576 and 550-770 ms at 1920x1088 on an
  Arc Pro B50. Use a low working resolution. MoonSR has not measured it (no Intel GPU on the development machine).

`MoonSR_IntelNrSmoke.exe` tests the bridge path with a stand-in runtime (`MoonSR_IntelNrFixture.dll`) on any GPU.

## Neural rendering on a different GPU

The **Load order** page sets a GPU per stage. The Upscaling GPU presents the result. When neural rendering
runs on a separate GPU, MoonSR copies inputs and motion guides only if they are on another device
(`src/engine/remote_stages.cpp`).

**NVIDIA (on any NVIDIA GPU in the PC, verified 2026-11-21/22 on an RTX 5060 + RTX A400, driver 621.14, Windows 11 build 26300).**
NVIDIA's NGX only creates features on the GPU of the process's oldest live D3D11/D3D12 device. On another NVIDIA GPU
`CreateFeature` returns `0xBAD00002` (`FAIL_PlatformError`). Windows Graphics Capture, the swapchain, RTSS, GPU priority
and the cross-adapter links were ruled out as causes. In `MoonSR.exe` the Direct2D UI device is the oldest device.

When NVIDIA neural rendering runs on a GPU other than the output monitor's GPU, it therefore runs in a helper
process, `MoonSR_NrHost.exe` (built with the bridge, shipped beside `MoonSR.exe`), whose first device is on the
neural rendering GPU:

- Frames reach the neural rendering GPU through `CrossAdapterLink` if needed, then through shared NT-handle textures
  and two shared D3D11 fences. Each frame costs one named-pipe round trip (protocol v6). The call returns when the
  helper has submitted the work, not when it has finished.
- The pipe DACL is limited to the current user, the client PID is checked and the pipe uses SQOS identification.
- The helper runs in a kill-on-close job object. Timeouts are 30 s for creation and the first frame, 2 s afterwards.
  If the helper dies or hangs, MoonSR releases GPU waits by signalling the shared fence from a D3D12 fence
  (`UINT64_MAX`) and reports an error that starts with "Neural rendering helper:".
- In-process NVIDIA neural rendering that is refused with `0xBAD00002` on its first frame falls back to the helper
  automatically (logged once).
- Helper log: `%LOCALAPPDATA%\MoonSR\moonsr_nrhost_<pid>.log`, one file per run. Nothing prunes them yet (see
  KNOWN_ISSUES.md).
- AMD and Intel neural rendering on another GPU stay in-process (`RemoteNeuralBridge`). That path is not verified on
  hardware (no supported AMD or Intel GPU here).

Smoke test: `MoonSR_NrBridgeSmoke --first-device <adapter> <model> <adapter>` creates a D3D11 device on the first
adapter, keeps it alive, and then processes one frame on the test adapter (last argument). Exit code 0 means the
driver refused as expected (or both adapters are the same and the frame succeeded); 3 means the driver no longer
refuses, so the helper may no longer be needed.

CLI results (6 s, 1280x720 test pattern, Lanczos), from the 2026-11-22 session:

| Run | Result |
|---|---|
| `--gpu-nr A400` | NR active, 87 frames processed, 0 errors |
| `--adapter A400` | 91 frames processed |
| `--gpu-up A400 --gpu-nr 5060` | 339 frames processed |
| everything on the 5060 | unchanged |

The A400 shows about 16 fps presented because of its own throughput. The per-frame cost of the helper path is not
measured. The helper path has not been tested in the GUI yet.
