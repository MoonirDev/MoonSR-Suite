# Temporal anti-aliasing: motion, history and resolve

Status: design and contract milestone (2026-11-26). The Temporal mode is **not shipped**: the app still falls back to
the spatial filter and says so. This note defines the inputs, the first implementation steps and the measurements
required before it can be offered. It complements `anti_aliasing.md` (spatial/Directional) and
`aa_benchmark.md` (automated evaluation).

Author role: graphics engineer. Repository state: unreleased work after MoonSR 1.2.0.

## 1. Why temporal

The spatial and Directional tiers reconstruct coverage inside one frame. They cannot remove the shimmer of a
sub-pixel edge that moves: each frame sees a different sampling phase, and a single-frame filter cannot know what the
previous frame saw. Temporal anti-aliasing (TAA) accumulates several samples per pixel over time, reprojects the
history with motion, and resolves an edge that is smoother than any one frame. DLAA-class quality is temporal; no
purely spatial filter can match it on moving content.

The capture path gives us no jitter and no engine motion vectors. We must reuse MoonSR's own motion estimation and
accept that it is coarser than an engine's per-pixel vector buffer. This is a research tier: the first goal is a
prototype that is honest about ghosting, not a claim of DLAA parity.

## 2. Inputs and what is missing

Available:

- `MotionFieldView` from the frame generator (`src/framegen/frame_generator.h`): a `Texture2DArray` RGBA32F, one texel
  per motion cell. Slice 0 is prev -> curr, slice 1 is curr -> prev; xy is the displacement in frame pixels, z is
  confidence, w is the normalized residual. `cellSizePx` is the frame pixels per cell (8 px at the default flow scale
  0.5). The generator runs once per real frame.
- An independent `alsrMotion` estimator when frame generation is off but MoonSR temporal upscaling is on.
- `staticMask` (full-resolution R8 HUD mask) when HUD protection is on, and a scene-cut flag in a GPU buffer.
- The temporal upscaler already demonstrates reprojection and history handling; its motion is the same cell field.

Missing:

- Per-pixel motion vectors and a velocity buffer at output resolution.
- Sub-pixel jitter (the game owns its projection).
- Depth.
- Guaranteed motion during rotation-only camera movement: the block field is valid, but a cell cannot follow a
  one-pixel railing or a glyph stem. This is the ghosting risk.

## 3. Proposed pipeline (first working tier)

1. **Spatial resolve.** Run the existing spatial or Directional pass to produce the current-frame resolved image. The
   temporal stage does not replace the spatial edge model; it accumulates its output.
2. **Reprojection.** For each output pixel `p`, sample the cell field at `p / (cellSizePx * sourceScale)`, take the
   curr -> prev vector `v`, and fetch history at `p - v * sourceScale`. `sourceScale` maps frame pixels to the stage's
   input pixels (1 before upscaling, the upscale factor after it).
3. **Neighbourhood clamp.** Clamp the history colour to the min/max of the current spatial output's 3x3 (or 5x5)
   neighbourhood in a luma/chroma space. This is the single most important anti-ghosting guard.
4. **Confidence.** History weight starts at about 0.85 on a static, confident pixel. Multiply by the cell confidence
   and (1 - residual), reduce on low confidence, on a scene cut, inside the static HUD mask, and on a large clamp
   difference. If the pixel is moving or the confidence is low, fall back to the spatial output.
5. **History.** Write the resolved colour as the next history. On `Reset` (scene cut, resize, device recovery) clear
   the history and start from the spatial output.
6. **No recursive generated frames.** For a first tier, temporal accumulation applies only to real frames. A
   generated frame at phase t has no true previous displayed frame; using the real-pair field would ghost. The
   engine can skip temporal on generated frames and run only the spatial pass there, or extend the contract to a
   per-phase field later. This must be explicit in the statistics.

### 3.1 Per-pixel refinement (next step, not first tier)

The cell field is 8 px. Around edges and thin features, refine the vector with a small local search on the current
and previous luma (e.g. a 5x5 search in a 3-pixel radius around the cell vector), only where the spatial edge mask is
active. This is the "own motion estimation to aid temporal AA" step. It costs roughly 0.1-0.3 ms at 1080p if limited
to edge pixels; a full-frame search is too expensive. The frame generator's `preciseMotion` refinement and the
temporal upscaler's reprojection are the reference implementations to reuse.

## 4. Contract proposal

The AA contract is `src/aa/aa_pass.h` (lead-owned). The temporal tier needs an optional motion input; it must not
change the off/spatial path.

```cpp
struct AaMotionInput {
    ID3D11ShaderResourceView* flow = nullptr; // Texture2DArray RGBA32F, slice 1 = curr -> prev, frame pixels
    Size cells{};                             // motion grid
    float cellSizePx = 0.0f;                  // frame pixels per cell
    float sourceScale = 1.0f;                 // stage input pixels per frame pixel
    ID3D11ShaderResourceView* staticMask = nullptr; // R8 full-resolution HUD mask (optional)
    ID3D11ShaderResourceView* sceneCut = nullptr;   // Buffer<uint>, element sceneCutIndex (optional)
    uint32_t sceneCutIndex = 0;
};
```

`AaPass::Apply` would take a `const AaMotionInput*` (default nullptr). The engine passes it only when:

- the AA device is the device that owns the motion field (cross-GPU fields cannot be bound);
- the frame is a real frame, or a generated frame has a well-defined per-phase vector (not in the first tier);
- the mode is Temporal.

If the input is null, Temporal falls back to spatial and the reason says why. The spatial and Directional modes must
not bind or sample the field.

## 5. Placement

Temporal accumulation should run where the history is displayed, i.e. after upscaling and after frame generation, at
output resolution, before Smart parallax and presentation overlays. The UI already places AA after upscaling by
default. If the user moves AA before upscaling, the history is at game resolution and the vectors are not scaled;
this is allowed but must be documented. The temporal stage changes the A/B compare: the left side remains the raw
capture, the right side is the accumulated output.

Generated frames are the difficult case. The frame generator's field describes the real pair, not the displayed
generated phases. A first tier should run temporal only on real frames; generated frames use the spatial output and
the history is not updated from them. The status text must say so. A later tier can carry a per-phase field.

## 6. Cost budget

Target on the RTX 5060 at 1080p output:

| Part | Estimate |
|---|---|
| Reprojection + 3x3 clamp + blend | 0.05-0.10 ms |
| Cell-field sampling and confidence | included |
| Per-pixel edge-only refinement | 0.10-0.30 ms |
| History copy / resolve | 0.02-0.05 ms |
| **Total first tier (no refinement)** | **<= 0.15 ms** |
| **With refinement** | **<= 0.45 ms** |

The budget is <= 0.3 ms at 1080p and <= 0.6 ms at 1440p for the whole AA stage. The first tier has room; the
refinement must be measured before it is enabled.

Memory: one history BGRA8 at output resolution (8 MB at 1080p), one optional refined-motion RG16F at a reduced
resolution, and the spatial intermediates already allocated. All are created on resize, not per frame.

## 7. Test plan

The static suite cannot score temporal quality. Add a moving sequence set to `moonsr_bench`:

| Sequence | Content | Metric |
|---|---|---|
| pan | a slanted edge translates by 0.25/0.5/1 px per frame | GT PSNR/SSIM, ghosting on the edge, flicker |
| rotation/zoom | a grid and a text block | edge stability, text ghosting |
| stop/start | motion stops and resumes | history lag, snap-back |
| thin feature | 1-px railing over a moving background | ghost length, peak error |
| HUD | static overlay over a pan | HUD pixel change |
| scene cut | unrelated frames | reset, no blend across the cut |

Metrics: per-frame PSNR/SSIM against the supersampled reference, temporal variance of a static pixel, ghosting
energy in a 4-px band around moving thin features, and the existing text/checker gates. The owner still reviews the
crops; a temporal filter can score well and look smeared.

## 8. Milestones

- **T3a (contract + history):** add the optional motion input, allocate history, run a reprojection/clamp/blend that
  is a no-op when the field is null. Ship behind an experimental mode only when a moving-sequence test exists.
- **T3b (cell field):** connect `fg->MotionField()` on the same GPU, scale for the stage position, run real frames
  only; measure ghosting on the thin-feature sequence.
- **T3c (refinement):** edge-only per-pixel search around the cell vector; bound the cost and ghosting.
- **T3d (product):** generated-frame policy, HUD mask, UI text, A/B review, owner go/no-go.

This note is the beginning of T3; none of T3a-T3d is shipped. The Temporal item stays "not built yet" in the UI and
falls back to spatial.

## 9. Risks

- **Ghosting on thin features** is the main failure; the cell field cannot follow a one-pixel stem. Refinement and a
  conservative fallback are mandatory.
- **HUD**: the static mask must be applied or text will smear. The mask is optional in the current motion view.
- **Generated frames**: a wrong per-phase vector is worse than no temporal; skip them in the first tier.
- **Motion during rotation-only play**: the field is valid but coarse; history can lag on thin geometry.
- **No jitter**: the temporal resolve has no new sub-pixel samples on a still camera; it can only stabilize, not
  supersample. It cannot reach DLAA quality without camera motion or jitter.
- **Cross-GPU**: the motion SRV belongs to the frame generator's device. Temporal must fall back when the AA stage
  runs elsewhere; copying the field is not worth it for a prototype.

## 10. What is implemented now

- The temporal design and contract above.
- The spatial and Directional modes are the current working tiers; Temporal still falls back and reports why.
- The benchmark suite is ready to grow the moving-sequence tests; the static tests are not a temporal claim.
