# Neural blend prototype for frame generation (2026-11-29): rejected

Question: can a tiny original network on matrix cores improve generated frames within the RTX A400's budget?
Stop rule, set before any result: at most 1.5 ms per generated 1080p frame on the A400; at least +0.3 dB mean over held-out
GAME sets with no test set below -0.1 dB; training only on MoonSR's own rendered scenes.

## Cost of one 3x3x16x16 float16 layer (Vulkan, GPU timestamps; plain shader not tuned)

| GPU | 960x540 plain | 960x540 cooperative matrix | 480x270 plain | 480x270 cooperative matrix |
|---|---:|---:|---:|---:|
| RTX A400 | 7.755 ms | 0.704 ms | 1.958 ms | 0.183 ms |
| RTX 5060 | 1.087 ms | 0.103 ms | 0.281 ms | 0.029 ms |
| Radeon iGPU | 19.513 ms | not available | 4.950 ms | not available |

Largest output difference between the two 0.014 of a peak of 2.7. WaveMMA (D3D12) is not reported by any of the three.
The network below is seven layer equivalents, about 1.3 ms on the A400 by these figures (estimate: not built, no interop).
Without matrix cores it would cost about 14 ms there, so there is no shader version of such a network at this budget.

## Quality

Network: 13,888 parameters, 480x270, inputs from MoonSR (warped frames' luma difference, generated luma, confidence, blend
share, motion); output one mask per pixel mixing the generated frame with either warped real frame, so it cannot invent
detail. Trained 20 minutes on 12 CPU threads, 4,352 crops of four rendered scenes (Sponza and boxes were left out:
discontinuous frames, decided from training data only). Two seeds. t = 0.5, 70% flow, last checkpoint, PSNR change:

| Held-out set | n | Seed 1 | Seed 2 |
|---|---:|---:|---:|
| Helldivers 2 (game) | 11 | -0.072 | -0.101 |
| ATLYSS (game) | 11 | +0.069 | +0.113 |
| CARLA (engine data set) | 15 | -0.146 | -0.105 |
| Forest (rendered) | 16 | +0.177 | +0.182 |
| Particles (rendered) | 16 | +0.573 | +0.556 |

Mean of the first three: -0.050 and -0.031 dB. **Fails the rule** on the mean and on the worst set. It helps content like
its training scenes and slightly harms games. Upper bound for any such mask with perfect knowledge, per pixel / per 8x8
block: Helldivers 2 +1.83 / +0.45, ATLYSS +2.90 / +1.88, CARLA +2.45 / +0.72 dB.

What would have to change first: varied game training data that may be used for this, and more training than a CPU
allows. Not tested: larger networks, perceptual metrics, temporal stability, other phases, AMD and Intel hardware.
