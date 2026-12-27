# Third-party code and licences

MoonSR's own code is MIT-licensed (see [LICENSE](LICENSE)). The parts below keep their own licences.

## GPL-3.0-only: neural rendering bridge

| Path | Origin | Licence |
|---|---|---|
| `addons/moonsr_nr_bridge/` | MoonSR's neural rendering bridge. Built as the separate `MoonSR_NrBridge.dll`, which `MoonSR.exe` loads at run time through the C ABI in `sdk/include/moonsr_nr_bridge.h`. It compiles the GPL sources below, so it is GPL-3.0-only. | GPL-3.0-only, [LICENSE](addons/moonsr_nr_bridge/LICENSE) |
| `addons/moonsr_nr_bridge/neural_rendering/` | Subset of the Neural Rendering addon by FriedSnowman ([ls-addon-manager](https://github.com/FriedSnowman/ls-addon-manager), `addons/NeuralRendering`); includes `third_party/optiscaler/dlssnr.hlsl` from [OptiScaler_DLSSNR](https://github.com/Dagherbou/OptiScaler_DLSSNR) at `9737616` and a modified extraction of its forwarder (`src/model_forwarder.cpp`). Details in its [NOTICE](addons/moonsr_nr_bridge/neural_rendering/NOTICE.md). | GPL-3.0-only, [LICENSE](addons/moonsr_nr_bridge/neural_rendering/LICENSE); [OptiScaler GPL-3.0](addons/moonsr_nr_bridge/neural_rendering/licenses/OptiScaler-GPL-3.0.txt), [RenoDX attribution](addons/moonsr_nr_bridge/neural_rendering/licenses/RenoDX_ATTRIBUTION.txt) |

Anyone distributing `MoonSR_NrBridge.dll` must also offer its corresponding source (the `addons/moonsr_nr_bridge/`
folder and the build files), as GPL-3.0 requires.

## Lossless Scaling integration

`MoonSR_Lossless.dll` is a separate GPL-3.0-only add-on. Include its corresponding source and build files
when distributing the binary. Its [notice](addons/moonsr_lossless/NOTICE.md) identifies the LSFG4-VK graph,
XStreamingDesktop and lsfg-vk references, and NVIDIA Image Scaling configuration code.
See the [GPL text](addons/moonsr_lossless/LICENSE) and [MIT notices](addons/moonsr_lossless/third_party/).
Lossless Scaling resources come from the user's own installation and are excluded from MoonSR packages.

## MIT

| Path | Origin |
|---|---|
| `addons/moonsr_nr_bridge/third_party/eam/real_frame.h` | Addon SDK header of [ls-addon-manager](https://github.com/FriedSnowman/ls-addon-manager) (`manager/sdk/include/eam`), by Echo-Storm on FrankBarretta's [LosslessProxy](https://github.com/FrankBarretta/LosslessProxy); [LICENSE](addons/moonsr_nr_bridge/third_party/eam/LICENSE) |
| `src/diag/third_party/amf/` | AMD [AMF v1.4.35](https://github.com/GPUOpen-LibrariesAndSDKs/AMF/tree/ba07d1b3c7c7ee0d846125cffc1d6d78a020c45a) public headers, [MIT and standards notice](src/diag/third_party/amf/LICENSE.txt) |
| `src/diag/third_party/vpl/` | Intel [oneVPL v2.13.0](https://github.com/intel/libvpl/tree/5f6bd8a1e753c8f63a3fd8b36894d6968b808a6d) Windows dispatcher (restricted to Windows driver store discovery) and API headers, [MIT](src/diag/third_party/vpl/LICENSE) |
| `src/diag/third_party/nvEncodeAPI.h` | NVIDIA NVENC API header from [nv-codec-headers n12.2.72.0](https://github.com/FFmpeg/nv-codec-headers/tree/c69278340ab1d5559c7d7bf0edf615dc33ddbba7), MIT license in header |
| `addons/moonsr_nr_bridge/neural_rendering/third_party/nvof/` | NVIDIA Optical Flow SDK headers, via [video2dlssnr](https://github.com/DaniilSokolyuk/video2dlssnr) at `9e1bbfa`; NVIDIA's MIT notice is in each header; [video2dlssnr MIT](addons/moonsr_nr_bridge/neural_rendering/licenses/video2dlssnr-MIT.txt) |
| `addons/moonsr_nr_bridge/third_party/amd_nr/` | C ABI headers of lmxxf's AMDNR runtime (Copyright Kien), as used by [AMD-NR---OptiScaler](https://github.com/3zwr1/AMD-NR---OptiScaler); [LICENSE.lmxxf](addons/moonsr_nr_bridge/third_party/amd_nr/LICENSE.lmxxf) |
| `tools/benchmarks/patches/sr_compare_*.patch` | Changes to [SR_Compare](https://github.com/Tyuwwe/SR_Compare) (Copyright (c) 2026 Tyuwwe), which the benchmark uses as a separate program; the patches quote parts of its source; [MIT](tools/benchmarks/patches/LICENSE.SR_Compare) |

## Referenced, not included

- Vulkan headers and glslc ([Vulkan SDK](https://vulkan.lunarg.com/)): optional, used only to build frame generation's hardware
  acceleration. Nothing from the SDK is included; `vulkan-1.dll` comes with the graphics driver.
- [DLSS5_INTEL](https://github.com/geladons/DLSS5_INTEL) (Apache-2.0): the Intel backend calls its `d5c_chain.dll`
  through function signatures declared in `addons/moonsr_nr_bridge/intel_model.h`. No code from it is included.
- Vendor runtimes and models (NVIDIA `nvngx_dlssnr.dll`, AMDNR `LmxxfNrRuntime`, DLSS5_INTEL weights) are supplied
  by the user and are never included or downloaded.
