# Temporal anti-aliasing: motion, history and resolve

Status: **T3a/T3b/T3c/T3d** (2026-11-28). Temporal is selectable as an experimental mode. It accumulates
motion-compensated history on real frames, refines thin/low-confidence edges with a five-candidate search, and uses
the explicit spatial fallback on generated frames (keeping the last real history) or when no local motion field is
available. It is **not** the default and is not claimed to be DLAA-class. This note defines the contract, the pipeline,
the measurements and the remaining real-capture/product work. It complements `anti_aliasing.md`
(spatial/Directional) and `aa_benchmark.md` (automated evaluation).

Author role: graphics engineer. Repository state: unreleased work after MoonSR 1.2.0.

## MoonSR 1.3.1

Temporal now owns its motion estimator on the AA GPU and analyses real frames at the AA stage input.
This supports custom placement and Frame Generation on or off. Presets use quarter-resolution flow
for Performance/Balanced and half-resolution flow for Quality. Balanced and Quality add subpixel
refinement. The edge-only refinement below still helps with motion that differs from the local cell.
Generated frames that reach AA use Spatial. The filter seeds history on its first accepted real frame
and preserves letterbox pixels. The implementation notes below record earlier T3 milestones.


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
   curr -> prev vector `v` from slice 1, and fetch history at `p + v * sourceScale`. The sign is the one the temporal
   upscaler uses: slice 1 points from the newest pixel to its previous position, so add it. `sourceScale` maps frame
   pixels to the stage's input pixels (1 before upscaling, the upscale factor after it).
3. **Neighbourhood clamp.** Clamp the history colour to the min/max of a five-tap cross around the current spatial
   output. This is the first anti-ghosting guard. A second guard compares the raw history with the centre pixel and
   drops the weight when they differ by a large amount; a one-texel stem carries little of its colour in a small box,
   so the box clamp alone can accept a background history value.
4. **Confidence.** History weight starts at 0.85 on a static, confident pixel. Multiply by the cell confidence and
   (1 - residual), reduce on a large clamp or centre difference, and set to zero inside the static HUD mask or on a
   scene cut. If the field is missing or the frame is generated, the spatial result is shown.
5. **History.** Write the resolved colour as the next history. On `Reset` (scene cut, resize, device recovery) clear
   the history and start from the spatial output.
6. **No recursive generated frames.** Temporal accumulation applies only to real frames. A generated frame at phase t
   has no true previous displayed frame; using the real-pair field would ghost. Generated frames run the spatial pass
   only and leave the history from the last real frame untouched, which is exactly what the next real frame's pair
   motion expects. The status text says when this happens.

### 3.1 Per-pixel refinement (T3c, implemented)

The cell field is 8 px. T3c refines the vector with a **five-candidate cardinal cross** (centre plus the four direct
neighbours) around the cell vector. It is restricted to **thin-stroke pixels** (the B flag) and to low-confidence
edges; broad confident edges keep the cell vector, because searching every zoom/rotation edge was 2-3x over the cost
budget. Each candidate is scored by a **five-tap luma match** (centre plus four neighbours) between the current spatial
result and the reprojected history; the candidate is used only if it reduces the error by more than 0.03. If the cell
vector already matches (error below 0.06), the search is skipped. This follows the observation in the design: a
one-pixel railing can be one texel off the block vector, and a local colour match can recover it without a full
per-pixel optical flow.

The search radius is one texel, so it corrects a cell-vector miss, not arbitrary motion. The first 3x3/full-edge
version was measured at 0.425/0.787 ms on the moving zoom (spatial-only 0.315/0.582); the thin-only five-candidate
version is 0.412/0.751 ms. The frame generator's `preciseMotion` refinement and the temporal upscaler's reprojection
remain the references for a later, larger search.

## 4. Contract

The AA contract is `src/aa/aa_pass.h` (lead-owned). The temporal tier has an optional motion input; it does not change
the off/spatial path.

```cpp
struct AaMotionInput {
    ID3D11ShaderResourceView* flow = nullptr; // Texture2DArray RGBA32F, slice 1 = curr -> prev, frame pixels
    Size cells{};                             // motion grid
    float cellSizePx = 0.0f;                  // frame pixels per cell
    Size frameSize{};                         // frame resolution the field was measured at
    float stageScale = 1.0f;                  // stage pixels per frame pixel (applied to the vector)
    ID3D11ShaderResourceView* staticMask = nullptr; // R8 full-resolution HUD mask (optional)
    ID3D11ShaderResourceView* stats = nullptr;      // Buffer<uint>, element sceneCutIndex is non-zero on a cut
    uint32_t sceneCutIndex = 0;
    bool sceneCut = false;                    // CPU fallback when the GPU stats buffer is unavailable
    // false = generated: spatial result, no history update. Pass non-null; nullptr means missing motion on a real
    // frame and invalidates history.
    bool realFrame = true;
};
```

`AaPass::Apply` takes a `const AaMotionInput*` (default nullptr). The engine builds it once per pending frame when the
mode is Temporal. The field is passed only when:

- the AA device is the main device, which owns the local frame generator (cross-GPU fields cannot be bound);
- the frame is real and has already been pushed/analysed; generated frames get `realFrame = false`;
- the generator reports `MotionFieldView::valid`.

If the input is null or `flow` is null on a real frame, Temporal falls back to Spatial and invalidates history. A
generated frame keeps the history. The spatial and Directional modes never bind or sample the field. The engine uses
the generator as a motion estimator when neither frame generation nor Moon ALSR already created it; a remote
generator is a deliberate fallback case, not copied.

## 5. Placement

Temporal accumulation runs where the history is displayed, normally after upscaling and after frame generation, at
output resolution, before Smart parallax and presentation overlays. The UI still places AA after upscaling by default.
If the user moves AA before upscaling, the history is at game resolution and the vector is not scaled; the engine
derives `stageScale` from the content rectangle and the generator's frame size, so this works but has not been
reviewed visually. The temporal stage changes the A/B compare: the left side remains the raw capture, the right side
is the accumulated output.

Generated frames are the difficult case. The frame generator's field describes the real pair, not the displayed
generated phases. **T3d decision: explicit spatial fallback.** A generated frame passes a non-null `AaMotionInput` with
`realFrame=false`; Temporal writes the spatial result, leaves the last real history untouched, and does not increment
the accumulated-frame count. `nullptr` is reserved for a real frame with a missing field, which invalidates history; a
generated frame must not use it. The engine already sets `realFrame = p.real`. The T3d gate plays real → real →
generated → real and compares the final real result with a real → real → real reference: the outputs must match
exactly, the generated frame must match the Spatial pass, and the history count must stay 2 on the generated frame and
become 3 on the next real frame. A per-phase field is deferred until the generator exposes a phase vector contract.

## 6. Cost budget

Target on the RTX 5060 at 1080p output:

| Part | Estimate |
|---|---|
| Reprojection + five-tap clamp + blend | 0.05-0.10 ms |
| Cell-field sampling and confidence | included |
| Per-pixel edge-only refinement | 0.10-0.30 ms |
| History copy / resolve | 0.02-0.05 ms |
| **Total first tier (no refinement)** | **<= 0.15 ms** |
| **With refinement** | **<= 0.45 ms** |

Measured on the RTX 5060, Balanced, 0.70, synthetic busy frame, zero motion (so the temporal pass itself runs):
T3a/T3b measured **0.230 ms at 1080p and 0.446 ms at 1440p**; T3c raises this to **0.290 ms at 1080p and 0.566 ms at
1440p** for the whole AA stage including the statistics dispatch. That is inside the 0.3 / 0.6 ms stage budget, but the
1440p figure is close to the bound and the timing image is static, so the early-out path is taken. Moving measurements:
the railing is 0.234/0.407 ms, the edge-dense zoom is 0.412/0.751 ms (spatial-only 0.307/0.568), and the temporal
delta on the zoom is 0.105/0.183 ms. A live 1280x720 test pattern reported 0.211 ms with Temporal and T3c in effect. A
wider search radius or a busier edge field needs a lower-cost match before it can be enabled.

Memory: one history texture at the destination format and one spatial-result texture at output resolution (~16 MB
together at 1080p BGRA8), plus the spatial intermediates. They are created on resize, not per frame.

## 7. Test plan and T3a/T3b/T3c results

The static suite cannot score temporal quality; its Temporal candidates are marked ineligible. `moonsr_bench --aa
--aa-mode temporal` runs moving checks at 640x360. The gates compare the temporal output with the Spatial pass on the
same frames, excluding an 8 px border where reprojection clamps at the image edge. The rigid-transform and stop/start
rows count a pixel as changed only beyond a 2/255 difference, because bilinear history sampling leaves one-level
rounding; the exact-pan, mismatch and HUD rows are exact.

| Check | Result (2026-11-28) | Gate |
|---|---|---|
| Static sequence, frame-to-frame change after settling | mean 0.000, max 0 | mean <= 0.05, max <= 1 |
| Exact 4 px pan, temporal vs spatial | mean 0.000, max 0, changed 0.00 % | mean <= 1.5, max <= 24, changed <= 5 % |
| 4 px motion with zero vectors (ghost guard) | mean 0.015, max 7, changed 0.29 % | mean <= 0.5, max <= 8, changed <= 1 % |
| Scene cut | max 0 (spatial result) | max <= 1 |
| Generated frame | max 0 (spatial result) | max <= 1 |
| Generated policy: real → generated → real | final real max 0; history 2 → 3; generated spatial max 0 | exact reference + history preserved |
| No motion | max 0, `modeInEffect = Spatial`, reason set, history 0 | exact spatial + reason |
| Stop/start: pan, 4-frame hold, resume | mean 0.000, max 0 | mean <= 0.5, max <= 8, changed <= 1 % |
| Rigid zoom 0.5 %/frame, 8 frames | mean 0.307, max 7, changed 4.40 % | mean <= 2.5, max <= 40, changed <= 8 % |
| Rigid rotation 0.23°/frame, 8 frames | mean 0.389, max 7, changed 5.19 % | mean <= 2.5, max <= 40, changed <= 8 % |
| Static 1-px rule + glyphs over a 4 px pan | protected max 0; 4 px band mean 0.002, max 7 | protected max <= 1, mean <= 0.05; band mean <= 0.5, max <= 16 |
| Unmasked 1-px railing, +3 vs +4 px/frame | band mean 0.030, max 7, changed 0.85 %, **116 refined pixels** | band mean <= 0.5, max <= 16, changed <= 5 %, refined > 0 |

The 4 px mismatch case is the important T3a gate: it proves the clamp plus centre test reject a stale history rather
than dragging a visible trail. T3b adds the rigid transform, stop/start and static-overlay cases. The static-overlay
case found two implementation details: the pass already had no pixel sampler bound for the temporal textures, and the
generator mask is 0/255, not 0/1. The pass now binds a linear sampler at s0 and a point sampler at s1; history uses
linear, the one-pixel HUD mask uses point. The test mask now uses 0/255 and the protected pixels match the spatial
pass exactly.

T3c adds the unmasked railing row: the background moves +4 px/frame, the railing +3, and the field is uniformly +4.
The refinement debug view (`AaDebugView::TemporalRefine`) reports 116 refined pixels on the 640x360 railing frame after
the thin-stroke restriction (the earlier full-edge 3x3 version reported 2,965 but was too expensive). The temporal
result stays on the spatial result in a 9-px band (mean 0.030, max 7) and leaves no trail. The checks remain synthetic;
real-capture thin-feature motion and owner crops are still open. A temporal filter can score well and look smeared.

Moving cost at the two budgets (whole AA stage, moving sequence, timestamp median):

| Sequence | 1080p | 1440p | Note |
|---|---:|---:|---|
| Railing, temporal | **0.234 ms** | **0.407 ms** | within 0.3 / 0.6 |
| Zoom, temporal | 0.412 ms | 0.751 ms | edge-dense stress |
| Zoom, spatial only | 0.307 ms | 0.568 ms | same scene without Temporal |
| Zoom, temporal delta | **0.105 ms** | **0.183 ms** | T3c + resolve; gate 0.12 / 0.20 |
| Zoom, temporal Performance | 0.375 ms | 0.714 ms | still over 0.6 |

The edge-dense zoom whole stage is over the 0.6 ms bound at 1440p, but Spatial alone is already 0.568 ms on that scene;
the remaining 0.18 ms is the temporal resolve and the thin-only T3c search, not the old 3x3/full-edge refinement. The
railing and the static busy frame meet the budget; the zoom is recorded as a stress case. Performance quality lowers the
zoom to 0.714 ms and still does not meet 0.6, and even Spatial exceeds the 0.3 ms 1080p bound on this scene. **Quality
decision: no automatic quality drop** (consistent with D12). Temporal stays at the user-selected quality; the edge-dense
stress is reported, and the user can disable Temporal or accept the cost. A content-adaptive quality switch would need
the owner's product decision.

## 8. Milestones

- **T3a (contract + history + same-GPU field): done (experimental).** Optional `AaMotionInput`, destination-format
  history, reproducible clamp/centre blend, same-GPU `FrameGenerator::MotionField()`, generated-frame and cross-GPU
  fallbacks, scene-cut reset, stats reason and the moving gates. `--aa-mode temporal` passes all checks.
- **T3b (moving coverage): done for synthetic gates.** Added rigid zoom/rotation, stop/start and a static 1-px
  rule/glyph overlay over a pan. The exact cell field passes all of them; the static mask is now sampled with a point
  filter and the protected pixels are exact. Real captures still need the owner's review.
- **T3c (refinement): done (experimental).** Thin/low-confidence, five-candidate cardinal search, five-tap luma
  match, large-base-error early out, edge-mask gate and `TemporalRefine` debug view. The unmasked railing gate passes
  with 116 refined pixels and no trail. Moving railing 0.234/0.407 ms; edge-dense zoom 0.412/0.751 ms with a
  0.105/0.183 ms temporal delta over Spatial. The whole zoom stage is spatial-bound; the static and railing cases meet
  the budget. A larger search or a busier edge field needs a cheaper match before it is enabled.
- **T3d (generated policy): done for the explicit spatial fallback; product review open.** Generated frames pass
  `realFrame=false`, return the spatial result, leave the real history untouched and do not increment the history
  count. The real → generated → real gate matches the skipped-generated reference exactly. A per-phase vector contract
  is deferred, as are owner A/B review and the default go/no-go.

T3a/T3b/T3c and the T3d spatial fallback are experimental. Temporal is not the default and the UI note says so.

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

- `AaMotionInput` in `src/aa/aa_pass.h`, including `frameSize`, `stageScale`, scene-cut stats and `realFrame`.
- Temporal pass in `shaders/aa/aa_temporal_ps.hlsl`: slice-1 reprojection, five-tap cross clamp, centre-mismatch guard,
  confidence, residual, HUD mask and GPU scene-cut buffer. The pixel shader binds a linear sampler (history) and a point
  sampler (one-pixel HUD mask); without the sampler binding, sampling was undefined. T3c adds the thin/low-confidence
  five-candidate refinement, the five-tap luma match, the large-base-error early out and the `TemporalRefine` debug
  view.
- Destination-format history and spatial-result targets in `src/aa/aa_pass.cpp`; history copy, reset on settings,
  resize, scene cut and missing motion; stats reason and accumulated-frame count.
- Engine wiring in `src/engine/engine.cpp`: the generator is kept alive as a local motion source when Temporal is
  selected, `MotionField()` is passed only for real frames on the main device with a valid field, and generated
  frames keep history. Cross-GPU and remote-generator cases fall back.
- T3d generated-frame policy: a generated frame passes a non-null `AaMotionInput` with `realFrame=false`; the pass
  returns the spatial result, leaves the last real history untouched and does not increment `historyFrames`. The gate
  plays real → real → generated → real, compares the final real output with a real → real → real reference (max 0),
  checks the generated frame against Spatial (max 0) and checks history 2 → 3. The per-phase field contract is
  deferred.
- UI: Temporal is selectable as **Temporal (experimental)** with a note explaining the real-frame and fallback rules;
  the Home summary shows "Temporal (spatial fallback)" when the pass is not accumulating.
- Budget decision: no automatic quality drop. The railing and static busy frame meet 0.3/0.6; the edge-dense zoom is
  spatial-bound (Spatial 0.307/0.568) and is reported as a stress case. Performance Temporal is 0.375/0.714, still over
  0.6; the user can disable Temporal or accept the cost. A content-adaptive quality switch is a product decision.
- Tests: `moonsr_bench --aa --aa-mode temporal` runs the moving gates above, including rigid zoom/rotation, stop/start,
  the static overlay and the unmasked railing; the railing debug count proves the refinement. The static suite marks
  Temporal ineligible. Live `moonsr_cli --aa temporal` reported
  `in effect temporal`, 0.211 ms, 366 captured / 365 presented, 0 dropped, clean Idle on the 1280x720 test pattern.
- The spatial result, Directional tier and 70 % default are unchanged.
