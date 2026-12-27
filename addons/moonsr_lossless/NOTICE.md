# Lossless Scaling support

This experimental MoonSR add-on uses D3D11 on the device already assigned to each stage.
It shares MoonSR's frame scheduling, capture, output and inter-GPU transfers. It does not launch
Lossless Scaling or read its profiles. Visual results and performance can differ from the standalone app.

## Installation and compatibility

Keep `MoonSR_Lossless.dll` beside `MoonSR.exe`. Install [Lossless Scaling](https://store.steampowered.com/app/993090/Lossless_Scaling/)
in a Steam library. Click **Integrate** under **Settings → Application → Lossless Scaling** while scaling
is stopped. Discovery is off by default. **Disconnect** removes the choices and disables discovery on
subsequent launches. If detection fails, set the environment variable `MOONSR_LOSSLESS_DLL`
to the full path to your local `Lossless.dll` before starting MoonSR. Restart after updating either app.

The add-on opens the file as data and checks SHA-256 digests of shader groups against the resources
tested from versions 3.3.0.0 and 3.2.2.0. It keeps compatible shaders in memory for the process lifetime.
It neither executes the vendor DLL's entry point nor exports its resources to disk. Missing or unrecognized
groups are omitted from the menus. Do not include the vendor DLL or extracted shaders in MoonSR packages.

## Settings

Under **Frame generation → Model**, select an LSFG model. MoonSR uses its own scheduler.

| Model | Timing |
| --- | --- |
| LSFG 1 | Fixed 2× |
| LSFG 2 and 2 Performance | Fixed 2×, 3× or 4× |
| LSFG 3.1, 3.1 Performance and 4 | Fixed 2–20× or Auto |

Flow scale ranges from 25% to 100%. The add-on increases it if needed to keep the shorter flow dimension
at least 128 pixels where possible. LSFG 4 accepts input dimensions of 128 through 4096 pixels each.
Placing upscaling first changes the size seen by frame generation and can increase GPU memory use.

Under **Upscaling → Scaler**, the **LS •** entries include LS1 Balanced and Performance, Anime4K
S/M/L/VL/UL, FSR and FSR Optimized, NIS (1× to 2×), Bicubic CAS, SGSR, Sharp Bilinear, xBR, Nearest
and Integer. Sharp Bilinear combines nearest and linear sampling passes. Integer forces whole-number
fit with nearest sampling. This integration targets SDR.

Use **Load order** for stage placement and GPU selection. A failed model or unsupported size falls back
within that stage to MoonFG or Lanczos-3 upscaling. Check the active model and scaler
in the session statistics.

## Verification

Build the MoonSR, moonsr_lossless_smoke and moonsr_testpattern targets. Run
`moonsr_lossless_smoke.exe --remote` for motion, scaling and available secondary adapter checks.
To test missing resources, point the environment variable at a nonexistent file and pass `--absent`.
For the interactive test run `./tests/lossless_live.ps1 -Bin <build>/bin` from the repository root.
It briefly displays a moving pattern in two load orders using a temporary profile.

## Source and licences

The add-on is GPL-3.0-only. See [LICENSE](LICENSE). Its interface lives in `src/gpu/lossless.h`
and the build target in `src/gpu/CMakeLists.txt`. Keep the corresponding source and build files
available with binary distributions.

- `third_party/graph.hpp` comes from [AreChen/LSFG4-VK](https://github.com/AreChen/LSFG4-VK/blob/3f3a5ea25c7eda994b8d4f4e6db0a000056dbd65/src/graph.hpp)
  under GPL-3.0-only. MoonSR executes the pass graph with its own D3D11 backend.
- The LSFG 3.1 implementation in `framegen.h` adapts the binding and pass layout from
  [Geocld/XStreamingDesktop](https://github.com/Geocld/XStreamingDesktop/blob/71a4fe212635644a81673422b638aacffcfbc668/native/video/lsfg.cpp)
  for multiple output phases, performance mode and MoonSR's stage device. See the MIT notices
  [XStreamingDesktop](third_party/LICENSE-XStreamingDesktop) and [lsfg-vk](third_party/LICENSE-lsfg-vk.md).
- `third_party/NIS_Config.h` comes from [NVIDIA Image Scaling](https://github.com/NVIDIAGameWorks/NVIDIAImageScaling/blob/35e13ba316c98eeecf16f37eae70ce88019911f6/NIS/NIS_Config.h)
  under the [MIT licence](third_party/LICENSE-NIS.txt).
