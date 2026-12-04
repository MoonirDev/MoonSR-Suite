# Anti-aliasing shaders

The application uses a packed edge mask and `aa_resolve_ps.hlsl` for coverage and blending. The older
weights shader remains as the SMAA area research variant. Temporal adds an optional history resolve
with motion estimated on the AA GPU.

Spatial tier T1 (experimental): a pattern-based morphological filter, written from the published descriptions of MLAA
(Reshetov, Intel, 2009) and SMAA (Jimenez et al., 2011). No third-party shader code is used.

| File | Pass | Output |
|---|---|---|
| `aa_edge_ps.hlsl` | luma edge detection, local-contrast adaptation, thin-stroke and diagonal flags | RGBA8: R vertical edge, G horizontal edge, B thin stroke, A diagonal step |
| `aa_weights_ps.hlsl` | run-length search along each edge, coverage weight at the two ends; compiled again with `AA_DIRECTIONAL=1` for the 45° corner gate and with `AA_SMAA_AREA=1` for the research L/U/Z area lookup | RGBA8: R north, G south, B west, A east |
| `aa_temporal_ps.hlsl` | motion-cell reprojection, five-tap cross clamp, centre-mismatch guard, confidence/HUD/scene-cut, thin-stroke five-candidate vector refinement | final temporal image |
| `aa_stats_cs.hlsl` | hard-edge density on a 128x128 sample grid | two counters |

`aa_common.hlsli` holds the 96-byte `AaConstants` block (mirrored in `src/aa/aa_pass.cpp`) and the content clamp. The
filter runs at the resolution it receives: after upscaling (default) at output resolution, or before it at game
resolution. Spatial is the default; Directional is an experimental roofline-safe one-texel 45° corner gate (the
`AA_SMAA_AREA=1` L/U/Z area variant is compiled for comparison but not selected); Temporal is an experimental
T3a/T3b/T3c scaffold (motion-compensated history on real frames, edge-only vector refinement, Spatial fallback
otherwise) documented in
`documentation/research/aa_temporal.md`.

Reference implementations kept for comparison must stay outside this directory, under `tools/aa_lab/_reference/`
(git-ignored), and are never compiled into MoonSR.
