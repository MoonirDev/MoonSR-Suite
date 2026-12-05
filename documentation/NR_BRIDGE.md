# MoonSR Neural Rendering bridge

MoonSR loads `MoonSR_NrBridge.dll` from the same folder as `MoonSR.exe` when Neural Rendering is enabled.
The bridge owns vendor runtime loading, motion guides where supported, shared-resource synchronization, model evaluation,
and the OptiScaler composition pass. MoonSR sends the image at the selected position in the load order, plus
a phase-matched image as the optical-flow guide.

The C ABI is [moonsr_nr_bridge.h](../sdk/include/moonsr_nr_bridge.h), version 6. The `MoonSR_NrBridge` target builds
the bridge and `NeuralRendering_nvngx.dll` from the sources in `addons/moonsr_nr_bridge/neural_rendering`; the MoonSR target
builds both beside the executable. The separate `MoonSR_NrBridgeTemplate` is an ABI example only.

The Neural rendering page selects the imported runtime file independently of its network hint (default,
Original A, or Fast B). It also sets 1–20 passes, 25–100% working resolution, style, model intensity, local
structure and tone, automatic skin detection and skin strength, and detail and colour transfer. Settings can
be edited during scaling. MoonSR applies them between frame schedules. Changing the runtime, network, number
of passes, or working resolution rebuilds model resources. Fast is a hint and older runtimes may ignore it.
Later passes have independent model histories and use zero local tone, matching the reference multipass behavior.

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

The **Load order** page sets a GPU per stage. Neural rendering can run on a GPU other than the Upscaling GPU (the GPU
that captures and presents); each frame and its optical-flow guide are then copied to that GPU and the result copied
back (`src/engine/remote_stages.cpp`).

**NVIDIA (on any NVIDIA GPU in the PC, verified 2026-11-21/22 on an RTX 5060 + RTX A400, driver 621.14, Windows 11 build 26300).**
NVIDIA's NGX only creates features on the GPU of the process's oldest live D3D11/D3D12 device. On another NVIDIA GPU
`CreateFeature` returns `0xBAD00002` (`FAIL_PlatformError`). Windows Graphics Capture, the swapchain, RTSS, GPU priority
and the cross-adapter links were ruled out as causes. In `MoonSR.exe` the Direct2D UI device is the oldest device.

When NVIDIA neural rendering runs on a GPU other than the output monitor's GPU, it therefore runs in a helper
process, `MoonSR_NrHost.exe` (built with the bridge, shipped beside `MoonSR.exe`), whose first device is on the
neural rendering GPU:

- Frames reach the neural rendering GPU through `CrossAdapterLink` if needed, then through shared NT-handle textures
  and two shared D3D11 fences. Each frame costs one named-pipe round trip (protocol v4). The call returns when the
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
