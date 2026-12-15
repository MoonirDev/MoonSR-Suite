# MoonSR Suite — Architecture

Status: Phase 2 (functional foundation). Sections marked *planned* describe agreed direction, not existing code.

## 1. Decisions

| # | Decision | Reason |
|---|---|---|
| A1 | C++20, MSVC, CMake + Ninja, static-library modules | Low overhead, native Windows APIs, each module replaceable |
| A2 | Direct3D 11 FL 11_0 + HLSL SM 5.0 is the mandatory baseline | Reaches GTX 10 / RX 400 / Intel UHD; Lossless Scaling proves D3D11 is sufficient. D3D12 / DirectML are optional paths added later |
| A3 | Windows Graphics Capture is the primary capture method; DXGI Desktop Duplication is the planned fallback | Per-window, GPU-only, no injection. DDA is whole-monitor and adapter-bound |
| A4 | No injection into game processes by default | Anti-cheat and stability risk. Engine data comes only through the optional integration bridge |
| A5 | Presentation from our own borderless window with a flip-model swapchain | We control pacing; AMD documents that hooked overlays break frame pacing |
| A6 | GPU per pipeline stage; Auto = adapter driving the output monitor | All-Auto runs on one GPU with no copies. The Upscaling GPU is the main device (capture, upscaling, presentation); Frame generation and Neural rendering on another GPU run through `engine/remote_stages.h` with `gpu/cross_adapter.h` copies. Optional matrix hardware for frame generation: `framegen/matrix_refine.h` (Vulkan on the same GPU, off by default). NVIDIA neural rendering on a GPU other than the output monitor's runs in the helper process `MoonSR_NrHost.exe`, because NGX only creates features on the GPU of the process's oldest D3D device (see NR_BRIDGE.md) (2026-11-22) |
| A7 | Engine runs on its own pipeline thread; UI talks only to `engine/engine.h` | UI can be replaced or moved out of process without touching the engine |
| A8 | Shaders compiled by `fxc` at build time and embedded | No runtime compiler dependency, no startup hitch, works on every FL 11_0 driver |
| A9 | Processing in gamma-encoded SDR for now | Matches what the capture delivers; HDR/linear path is planned work |
| A10 | Custom algorithms are clean-room. Third-party code only after a recorded licence check | See `RESEARCH.md` licence table |
| A11 | Multi-frame generation computes every intermediate frame from the original pair; never recursive | Avoids accumulated error (*planned*, Phase 4-5) |
| A12 | Auto frame generation: presents on a steady grid at 1/target; each generated slot is computed at its true phase between the two real frames; V-Sync-only refresh cap. Latency is preferred over even pacing: the hold-back uses a 75th-percentile arrival-lateness margin, late generated frames are presented late (not skipped), a slot is skipped only when presentation is more than one slot behind, real frames are never skipped | Owner's choice (2026-11-22): lower latency over perfectly even pacing. Implemented as `AutoPhaseScheduler` in `src/engine/frame_pacing.h`. Fixed mode keeps the integer-multiplier scheduler. Measured figures and known limits: BENCHMARKS.md "Frame generation Fixed/Auto modes (2026-11-22)" |

## 2. Modules

```
                 +----------------------------- app (UI) ------------------------------+
                 |  uses ONLY src/engine/engine.h                                     |
                 +---------------------------------+----------------------------------+
                                                   |
                 +---------------------------------v----------------------------------+
                 | engine   pipeline thread, state machine, stats, recovery           |
                 +----+---------------+----------------+----------------+-------------+
                      |               |                |                |
               +------v-----+  +------v-----+  +-------v------+  +------v------+
               | capture    |  | upscale    |  | framegen     |  | present     |
               | WGC (DDA*) |  | ScalePass  |  | (planned)    |  | window +    |
               +------+-----+  +------+-----+  +-------+------+  | swapchain   |
                      |               |                |         +------+------+
                      +---------------+--------+-------+----------------+
                                               |
                                        +------v------+        +-----------+
                                        | gpu         |        | shaders   |
                                        | adapters,   |        | (fxc ->   |
                                        | device,     |        |  headers) |
                                        | monitors    |        +-----------+
                                        +------+------+
                                               |
                                        +------v------+
                                        | core        |  types, log, time
                                        +-------------+
```

| Module | Path | Contract header | Owner | Status |
|---|---|---|---|---|
| core | `src/core` | `types.h`, `log.h` | lead | done |
| gpu | `src/gpu` | `gpu_device.h` | gpu-rendering-engineer | Phase 2 |
| capture | `src/capture` | `capture_source.h` | gpu-rendering-engineer | Phase 2 (WGC) |
| present | `src/present` | `presenter.h` | gpu-rendering-engineer | Phase 2 |
| upscale | `src/upscale` | `scale_pass.h` | lead (infra), upscaling-engineer (algorithms) | Phase 2-3 |
| cursor | `src/cursor` | `cursor_overlay.h` | gpu-rendering-engineer | done |
| engine | `src/engine` | `engine.h` | lead | Phase 2 |
| app | `src/app` | — | ui-engineer | Phase 2 |
| framegen | `src/framegen` | `frame_generator.h` | frame-generation-engineer | iteration 1 |
| relief | `src/relief` | `relief_pass.h` | upscaling-engineer | experimental |
| aa | `src/aa` | `aa_pass.h` | upscaling-engineer (algorithms), shader-engineer (HLSL) | experimental (spatial, Directional, Temporal T3a/T3b/T3c/T3d) |
| pacing | `src/pacing` | *planned* | gpu-rendering-engineer | Phase 4-5 |
| addon | `src/addon`, `sdk/` | *planned* C ABI | addon-developer | Phase 6 |
| profiles / config | `src/config` | *planned* | ui-engineer | Phase 2-3 |
| bench | `tools/bench`, `benchmarks/` | — | benchmark-specialist | Phase 3 |

Contract headers are owned by the lead. An implementer who needs a change reports it; they do not edit the header.

## 3. Threading model

| Thread | Owns | Notes |
|---|---|---|
| UI thread | windows of the app, user input | Calls `Engine` methods only. Never blocks on GPU work |
| Pipeline thread (one per running engine) | `GpuDevice` + immediate context, `ICaptureSource`, `Presenter` + output window, `ScalePass` | COM MTA. Pumps the output window's messages. All D3D immediate-context calls happen here |
| OS capture callback threads | nothing | WGC `FrameArrived` only signals an event |

The D3D11 device has multithread protection enabled because WGC uses it internally from other threads.

## 4. Frame data flow (current)

```
game window ──DWM──> WGC frame pool (BGRA8 texture, GPU)
   AcquireFrame(): newest frame wins, older ones counted as dropped
        │  texture + contentRect (client-area crop) + capture QPC timestamp
        ▼
   ScalePass::Render(): [scaler PS] ──(optional intermediate)──> [sharpen PS] ──> swapchain back buffer
        ▼
   Presenter::Present(): flip-model, interval 0 + tearing when allowed, else interval 1
        ▼
   ReleaseFrame()   (after Present so the OS cannot recycle the texture before the draw was submitted)
```

No CPU readback, no per-frame allocation. Each captured frame is presented once, immediately. A timeout (static game
image) presents nothing.

Software cursor mode (default): the scaler renders into a kept "scene" texture instead of the back buffer; each
present copies the scene to the back buffer and draws the cursor on top (`CursorOverlay`). When the game image is
static and the cursor moved, the scene is re-composited without a new capture frame.

Cursor confinement (`cursor_confine.h`) runs on its own thread next to the pipeline and a guard process, started by
`Engine` after initialisation and stopped first in `Engine::Stop` and `Teardown`. Executables opt in with
`Engine::RunHelperProcess`.

### Flow with frame generation (implemented, iteration 1)

`FrameGenerator::PushFrame` runs once per real frame: copy into a 2-deep history, luma pyramid, bidirectional
hierarchical block matching (8x8 blocks, zero-mean SSD + census cost), neighbour-consensus regularisation,
sub-block refinement, forward-backward consistency -> confidence, static-overlay (HUD) mask, scene-cut decision.
`Interpolate(t)` runs once per generated frame: splat both flow fields to time t, resolve, one pixel-shader pass
that warps both real frames and blends by visibility and confidence, falling back to a plain blend where
confidence is low and to the nearer real frame on a scene cut.

Engine scheduler: when real frame N arrives it is pushed, then M - 1 generated frames (t = k/M, each from the
original pair N-1, N) and finally frame N are presented one slot (frame time / M) apart. No frame is skipped for
being late and there is no frame-time cost limit (owner's decision, 2026-11-16): a slot that cannot be met is shown
as soon as it is ready and the rest of that frame's schedule shifts by the same amount. The effective multiplier is
limited only by the monitor refresh rate. When the GPU cannot keep up, frames are shown late (higher latency, and
capture drops real frames latest-wins); the status note says so.

### MoonSR temporal upscaling

The temporal scaler takes the frame generator's newest real frame and backward motion field.
It reprojects history, fills low-trust pixels with the single-frame seed, then performs area
back-projection. The history target and the final destination are written separately. With
sharpness enabled, a gamma intermediate feeds the final sharpening pass.

Generated frames use the same seed through `RenderSingle`. At sharpness 0 the seed writes
directly to the destination. With sharpening enabled it writes a temporary RGBA8 texture first.
The Spatial seed loads the 4×4 reconstruction window directly. It shares the same filter
arithmetic and 8-bit quantization between the generated-frame and history fallback shaders.
The seed variants and fused accumulation experiments are selectable through the offline
benchmark. Its history-protection trial stores reprojected lock lifetime, shading reference
and two luma samples in a ping-pong RGBA8 texture. The tiled registration variant keeps the
blur halo in compute group memory and writes directly to the reference texture. The
harness evaluates per-pass GPU timestamps, flow end-point error and edge-step evidence
outside the frame path. In experimental automatic sampling mode, a compute shader reduces
edge-step evidence from the captured input into a three-texel texture. The update shader
reads the first texel and uses area back-projection for uncertain input. The second records
the classifier's evidence and reset flag for benchmark scoring. The pooled trial keeps an
edge-count-weighted estimate in the third texel and restarts it on cuts. The adaptive-seed trial also
writes a pair of indirect draw arguments. The history fallback and `RenderSingle` submit
the existing MoonSR Spatial and covariance shaders with a zero instance count for the
inactive filter. A confirmed point model enables covariance. The padded adaptive trial
uses shared-memory back-projection and the same motion-gated point blend as the separate
passes. The footprint trial applies the sampling decision when predicting each source
sample, then uses the existing interpolated correction. The cached hull trial stores the
current colour alongside the source residual tile so neighbouring output pixels can reuse
the same anti-ringing samples. In the separate static-focus
trial the same state texture tracks frame agreement and controls the stationary seed blend.
Only benchmark scoring reads the state back.

Motion trials fit an affine displacement to adjacent refined cells and optionally
take a bounded per-pixel correction before the visibility test. HUD persistence
can keep a long-term color statistic alongside the overlay mask. These paths
remain benchmark options. The Lite trial skips the motion estimator and uses a
spatial seed and its preceding unfiltered value. At zero sharpness, the display
and next seed are written in the same draw.

### Smart parallax

Smart parallax runs at its position in Load order and on its selected GPU. Legacy three-stage orders keep their
existing relative order, with Smart parallax appended. The engine analyses the original capture once per real frame.
When Smart parallax comes before frame generation, its result feeds the generator. When it comes after, it processes
both real and generated frames. With frame generation enabled, that path blends the colour change along each safe
displacement segment. It uses the same blend on both frame types to limit changes in fine detail at phase boundaries.
When frame generation uses the same GPU and matching capture input, the generated phases can borrow its
half-resolution motion selection for height lookups in confidently tracked regions. Motion boundaries, scene
cuts and incompatible devices or inputs keep the coarse-flow path. HUD and edge checks retain their original
sampling positions.
The software cursor and frame counter are drawn after all stages. The engine creates
the pass only while enabled. Analysis stores two game-size height maps and half-size protection maps. Shading uses a
directional light and cavity darkening. Parallax adds a screen-position-driven colour lookup with an output-pixel
cap, a gradient limit, and protection checks along the sampling path.

One estimator analyses consecutive original captures before the load-order stages run. Frame generation,
temporal upscaling, Temporal AA and Smart parallax use the same bidirectional field, confidence, HUD mask,
and scene-cut result. A local resize reads the original field directly. Remote stages on the same adapter
reuse that adapter's transferred field, mask, and retained depth textures. The bundled NVIDIA bridge uses the
capture field across real and generated phases. Older bridges retain their original guide path.

Shared depth estimation runs when Motion depth or temporal upscaling is active. A robust projective fit
removes the dominant plane's motion. The residual estimates scene-relative inverse depth and independent motion.
The estimator reprojects reliable depth through turns, fades confidence when motion is unreliable, and clears
depth on cuts. Motion depth uses the fourth channel to fade in shading and displacement on surfaces
estimated to be closer than the fitted plane. Depth is relative to the scene. A static camera can preserve
an existing estimate but cannot establish one. When both the fitted plane and local flow are nearly stationary
and no measured depth is available, the shader favors detailed surfaces in the lower view and tapers the
effect near the screen borders. This can misclassify distant textures. Measured far surfaces remain protected.
For capture gaps over 250 ms and up to 750 ms without a motion pair, the same spatial estimate uses current
height and the existing HUD and exposure counters. A longer interruption resets history.
The material gate rejects faint ripples, and opposing height samples strengthen cavity shading in recesses.
Shading and Parallax remain available without depth. ALSR uses confident depth changes to reject
history when the previous sample is likely to belong to a nearer surface. The per-pixel motion pass writes
this history confidence alongside the original field used for later reconstruction.

Occlusion mapping uses the Motion depth tier's resources. The app saves it as mode 3 and the CLI
accepts `--relief pom`. Local detail energy and variation across a 5 by 5 neighbourhood control both
lighting and displacement, even before motion history exists. A small patch of texture can qualify in
an otherwise smooth scene. Low contrast in bright haze and deep shadows requires stronger evidence
of texture. Motion-aligned material masks smooth small changes in ray support. Strong boundaries,
moving objects and HUD masks still block displacement.

POM fades lighting and displacement with confidence in scene-relative inverse depth. It checks both
ray ends in the current and generated source frames. Without reliable translation the lower view
serves as a soft foreground estimate. This can miss close surfaces high in the view or include distant
ground. Screen color alone cannot establish physical distance, fog density or material properties.
Switching modes resets the stored material masks.

Apply traces signed height from +1 through the captured plane
at zero to -1. The screen position and estimated ground direction define a bounded ray in output pixels.
The shader brackets the first crossing at game-texel intervals and refines it inside the bracket. Small
projections blend into a centre-height estimate. Analysis stores the combined material and
HUD path mask in the otherwise unused change channel. Generated phases follow the frame generator's
aligned coordinates and colour weights, with protection at both source positions and in screen space.
If the POM shader cannot be created, the existing Motion depth shader remains available. Screen capture
provides no hidden colour, mesh, UVs, or true surface height. Fine ridges between probes may still be missed.

When the relief GPU differs from the main device, the original capture and the stage's colour input travel over
separate size-cached cross-adapter links. A return link supplies the relief result to the rest of the pipeline. The engine
leaves the input frame usable if a transfer or relief render fails. The links are released when the stage is disabled.

For generated frames, apply samples both real-frame height maps at their motion-warped positions when flow is
available, blending by display phase. It uses the stronger protection from the two frames, keeps HUD protection in
screen coordinates, and attenuates relief where motion is unreliable or discontinuous. The generated path uses
unwarped height blending when matching motion is unavailable.

### Anti-aliasing

Anti-aliasing is opt-in and defaults to Spatial, Balanced, and 70% strength. It runs after Upscaling and before
Smart parallax by default. The user can reorder the stages and choose the AA GPU independently. Older pipeline
orders gain the AA stage immediately before Smart parallax.

1. **Edge mask** (`aa_edge_ps.hlsl`). Packs the north and west edges, thin-stroke flag and diagonal flag into one
   byte per pixel. Edge detection uses a relative luma threshold and a dark-scene floor. Local contrast adaptation
   suppresses weaker edges around a strong step.
2. **Spatial resolve** (`aa_resolve_ps.hlsl`). Searches up to 8, 12 or 16 texels along edges (Performance, Balanced
   or Quality). Blends towards the neighbour across the strongest edge using the run's estimated coverage. Thin
   strokes are guarded by the edge mask and cross-edge colour tests. Directional uses one-sided coverage on
   sustained diagonals and the Spatial rule on shallow staircases.
3. **Temporal resolve** (`aa_temporal_ps.hlsl`). An optional third pass reprojects the previous resolved real frame.
   A five-tap colour clamp, centre-pixel agreement, motion confidence, the scene-cut flag and the optional HUD mask
   protect against ghosting. Edge-only refinement remains available for thin and low-confidence edges. The first real frame seeds history. Generated frames that reach this stage receive the Spatial resolve.

Temporal AA runs MotionEstimator on the AA GPU using the visible region of its stage input. This works before or
after Frame Generation, with Frame Generation off, and with Frame Generation assigned to another GPU. The same
motion implementation is used by frame generation and temporal upscaling. Each estimator analyses its own real
frame stream. See [Temporal anti-aliasing](research/aa_temporal.md).

AA preserves pixels outside the content rectangle. A retained output prevents cursor redraws from filtering the
same scene again. When both Smart parallax and AA operate on that scene, composition follows the configured order.

The `[AntiAliasing]` settings are applied live. The 128x128 statistics dispatch samples hard-edge density every four
filter calls and does not change strength. GPU timing reports the filter cost. Motion estimation and cross-adapter
transfers have their own cost. Edge and weight diagnostics are available through `moonsr_cli --aa-view`.

### Original plan (Phase 4-5), kept for reference

```
capture ─> frame history (N real frames, timestamps)
              ├─> motion estimation at reduced "flow scale" (once per real-frame pair, bidirectional)
              ├─> confidence / occlusion / HUD mask / scene-cut
              ├─> interpolate at t = k/M for k = 1..M-1, each from the ORIGINAL pair
              └─> upscale (real and generated frames)
pacing controller ─> presentation scheduler ─> Present at evenly spaced target times
```

Frame generation by interpolation requires holding back the newest real frame, so it adds latency by design. The
pacing module will measure and report this; the UI must show captured and displayed FPS separately.

## 5. Engine state machine

`Idle → Starting → Running ⇄ Recovering → Idle | Failed`

- `Start()` blocks until the pipeline is initialised or failed, and returns the error text.
- Device removed / reset, present failure, capture error, or output window invalidated (display change):
  full teardown and re-init, up to 5 attempts (`Recovering`), then `Failed`.
- Target window closed: clean stop to `Idle` with an explanatory message in `EngineStats::error`.

## 6. Shader contract

All scaling and filter pixel shaders include `shaders/common/scale_common.hlsli` and are drawn with the fullscreen
triangle `common/fullscreen_vs.hlsl`. The viewport selects the destination rectangle; `uv` spans it 0..1.

`cbuffer ScaleConstants (b0)` — 64 bytes, mirrored by `ScaleConstants` in `src/upscale/scale_pass.cpp`:

| Field | Meaning |
|---|---|
| `srcTexSize`, `srcTexelSize` | full source texture size and reciprocal |
| `srcRectOrigin`, `srcRectSize` | source region in texels (client-area crop) |
| `dstSize`, `dstInvSize` | destination rectangle size in pixels and reciprocal |
| `sharpness` | 0..1 |
| `param1..3` | shader specific, 0 = default |

`t0` source texture, `s0` linear clamp, `s1` point clamp. Samples must stay inside the source region.
Details and the shader table: `shaders/README.md`.

Anti-aliasing shaders do not use `ScaleConstants`. `aa_edge_ps.hlsl`, `aa_resolve_ps.hlsl` and `aa_temporal_ps.hlsl` read
`cbuffer AaConstants (b0)` — 64 bytes, mirrored by `AaConstants` in `src/aa/aa_pass.cpp` — with the full texture size
and texel size, the game-image rectangle, strength, the two edge thresholds, output scale (reserved), quality preset,
text/HUD protection flags and debug view. `aa_stats_cs.hlsl` reads `AaStatsConstants` (48 bytes) with the same
rectangle and thresholds plus the sample grid. All four are compiled by `fxc` at build time and embedded like every
other shader.

## 7. Addon framework (*planned*, Phase 6 — needs lead approval before it is frozen)

- Versioned C ABI (`sdk/include/moonsr_addon.h`): plain structs with a size field, function tables, no C++ types,
  no exceptions across the boundary.
- Categories: upscaler, frame generator, filter, capture method, presentation method, motion estimator, HUD
  detector, colour processing, game integration.
- Package = folder or archive with a manifest (id, version, author, API version, categories, GPU/API
  requirements, config schema, dependencies).
- Discovery by scanning the addons directory. Adding an addon never requires editing host code.
- Trust: untrusted by default, explicit user approval per addon, never elevated. In-process first for texture
  sharing performance; ABI designed so an addon can be moved out of process (shared NT handles) later.
- Host validates everything an addon returns and disables an addon that faults.

## 8. Game integration bridge (*planned*)

Optional shared-memory + shared-texture channel through which a cooperating game, mod or addon can publish motion
vectors, depth, jitter, exposure, reactive / HUD masks and frame timing. The universal capture path never depends
on it.

## 9. Error handling

- Every HRESULT is checked. Failures are logged with `MSR_LOG_*` and surfaced through return status plus an error
  string, never through exceptions across module boundaries.
- Capture and present report `DeviceLost` distinctly so the engine can recover.
- Log file: written by the app at startup (`InitLog`).

## Notice dismissal persistence

InfoBar keeps an in-memory list of exact dismissed messages. MainWindow loads it from the DismissedNotices settings section and wires a save callback after the close animation completes. Messages are hex-encoded UTF-16 to preserve INI-sensitive text. The Settings Restore notices button clears the list and section and relayouts the current page. Other settings sections are preserved.

## Final output screen capture

The presenter allows screen capture by default. WGC input capture uses CreateForWindow on the selected source HWND, rather than monitor capture, so capturing the final output externally does not feed that output into the input pipeline. MoonSR windows remain excluded from its own source enumeration. Game-only external capture sees the original game; display capture includes the processed output.
