# Third-party notices

## jxr2uhdr HDR comparison tooling

- Source: https://github.com/tfx2001/jxr2uhdr
- Reference commit: `4b7519195a52eee6b8f5316412e02ef738eb149d`.
- License: MIT, Copyright (c) 2026 tfx2001.
- Files: `tools/game_compare_hdr.py` adapts the fixed max-RGB Hable
  SDR-base formula and scRGB 80-nit / Ultra HDR 203-nit reference scaling
  from `jxr2uhdr-cli/src/tonemap.rs` and `encode.rs`.
- Adaptations: Python/NumPy implementation; explicit Rec.709-to-Rec.2020
  linear gamut conversion to preserve extended scRGB colors; one shared
  pair peak instead of independent percentile peaks; linear-light annotations,
  synthetic tests and local review reports. No Rust source or executable is
  bundled.

MIT License

Copyright (c) 2026 tfx2001

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

The optional imagecodecs dependency (BSD-3-Clause) supplies jxrlib (BSD)
and Google libultrahdr 2.0.2 (Apache-2.0 OR MIT), together with NumPy (BSD-3-Clause).
They are installed into the local Python environment and are not vendored or
included in NR Nexus add-on packages. Their original licenses remain with
the installed distributions. Sources: https://github.com/cgohlke/imagecodecs,
https://github.com/google/libultrahdr and https://numpy.org/.

## RenoDX and Lecram V8.5 RC10 source

- RenoDX: <https://github.com/clshortfuse/renodx>
- Public add-on source: <https://github.com/Yukikaze20170315/RenoDX-DLSS5-Generic/tree/v8.5dev>
- Preserved historical fork: <https://github.com/williamstosh/RenoDX-DLSS5-Generic/tree/v8.5dev>
- Imported commit: `9bb6c0fec57ecb28c77938f3feb8155433396d93`.
- License: MIT; the complete original license and
  `Copyright (c) 2025 Carlos Lopez Jr.` remain in [LICENSE](LICENSE).
- Files: the imported root C++ sources/headers, `shaders/`, and `ui/`.
  Original `Copyright (C) 2026` and SPDX notices are preserved as supplied.
- Initial migration changes: independent NR Nexus documentation, version header,
  version/build tooling, and the add-on version constant. Core rendering,
  shaders, hook behavior, runtime identity, and original copyright text are
  unchanged.

On 2026-10-23 all 95 baseline blobs matched the public `v8.5dev` source tree,
including its MIT LICENSE. The import message's shorter origin `3a6cfc6` is
preserved historical metadata; this repository does not claim to contain the
author's complete development history. The public mirror and exact imported
commit above are the verifiable source provenance.

## Integrated development and host compatibility

The integration retains the source changes developed from the imported RC10
baseline: Present SDR/HDR restoration policies, configuration migration,
native/translated frame-generation coordination, resource lifetime handling,
and associated shaders and focused tests. Original copyright and SPDX notices
remain intact. The independent version definition is the only adaptation to
the imported production snapshot's project version.

`host/renodx-compat.patch` applies to RenoDX commit
`374d07bf0e2fcef112ed1dfee98541bcf16487dd` (MIT, original copyright above).
It modifies `src/utils/directx.hpp` and `src/utils/vtable.hpp` to supply the
required canonical-object-identity and Detours transaction interfaces.
It also adds an optional per-add-on shader source root in `CMakeLists.txt`;
NR Nexus selects its `shaders/` directory to exclude local build and test artifacts.
The full host is not vendored. `host/lock.json` identifies its exact source and
the external dependency commits used by the independent setup/build scripts.

## GITC-Uplift research and local validation references

- Project: [GITC-Uplift](https://github.com/ghostinthecamera/GITC-Uplift).
- Author: Hussain Abdullah.
- Referenced source snapshot:
  [`e1681d14f5ce105f4a7d53d7d10e985cdef5f65e`](https://github.com/ghostinthecamera/GITC-Uplift/tree/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e).
- Related history reviewed:
  [`f949dcdea18756638499e37b4f7d7dbe944b80d7`](https://github.com/ghostinthecamera/GITC-Uplift/commit/f949dcdea18756638499e37b4f7d7dbe944b80d7)
  (310.9 support) and
  [`fb66565d892f0680a31036b92f5464036dd6f787`](https://github.com/ghostinthecamera/GITC-Uplift/commit/fb66565d892f0680a31036b92f5464036dd6f787)
  (per-pass network selection).
- License: [MIT at the referenced snapshot](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/LICENSE),
  `Copyright (c) 2026 Hussain Abdullah`.

**Technical ideas.** Uplift's published research and implementation informed
the DLSS NR 310.9.16 dual-model work: A/Legacy maps to preset 1 and B/Small FP8
to preset 2; the preset is supplied at Feature creation; later passes can
inherit the main model independently of appearance sharing. Feature recreation,
history reset and GPU retirement were also studied. The relevant sources are
its [README](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/README.md),
[`src/nr/feature.cpp`](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/src/nr/feature.cpp),
[`src/ui/settings.cpp`](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/src/ui/settings.cpp)
and [`src/nr/session.cpp`](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/src/nr/session.cpp).

**Distributed add-on implementation.** NR Nexus's
[dual-model change](https://github.com/williamstosh/RenoDX-DLSSNR-Nexus/commit/93a45834484f3683691856f602e68257e2b5bb0c)
implements model resolution and integration in `nr_model.hpp`, `dlssnr.hpp`
and `vulkan_path.hpp`, using its existing per-pass Feature/history slots and
per-handle GPU retirement. Those slots, the preset parameter key and the
retirement mechanism predate this change. No Uplift Feature/Session
implementation code was copied or adapted into that add-on change, and its
whole-pool retirement strategy was not adopted.

**Local validation tooling and limited code adaptation.** A separate,
unpublished validation probe referenced
[`src/nr/snippet.cpp`](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/src/nr/snippet.cpp)
for the 310.9.16 logging callback layout and signature, thread-local attribution
of Feature-creation messages, and native network-name parsing. Its small
network-name parser adapts the parsing logic in that file. This limited
local-tool adaptation is distinct from the add-on implementation above.
The probe is absent from the tracked source and release packages; private
callback access and runtime-confirmed network-name reporting are not shipped
NR Nexus features. No Uplift binaries or NVIDIA runtime/model files were
imported by this work.

Uplift's copyright and full MIT notice are retained below for the local parser
adaptation:

```text
MIT License

Copyright (c) 2026 Hussain Abdullah

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## External build and runtime dependencies

These projects are referenced by the compatible RenoDX host; their code,
SDK distributions, binaries, and models are **not vendored in this repository**:

| Dependency | Source and license information |
| --- | --- |
| ReShade | <https://github.com/crosire/reshade> (BSD-3-Clause; additional loader/runtime terms may apply) |
| Dear ImGui | <https://github.com/ocornut/imgui> (MIT) |
| Microsoft Detours | <https://github.com/microsoft/Detours> (MIT) |
| frozen | <https://github.com/serge-sans-paille/frozen> (Apache-2.0) |
| GTL | <https://github.com/greg7mdp/gtl> (Apache-2.0) |
| nlohmann/json | <https://github.com/nlohmann/json> (MIT) |
| NVIDIA Streamline | <https://github.com/NVIDIA-RTX/Streamline> (its upstream license and bundled third-party notices) |
| NVIDIA DLSS SDK/runtime | <https://github.com/NVIDIA/DLSS> (NVIDIA's applicable SDK/runtime terms) |

An add-on binary can incorporate dependency code even when this source-only
repository does not. Before distributing one, check the exact versions' licenses
and include the required copyright, license, and NOTICE files in the package.
The root MIT license does not relicense NVIDIA SDKs, runtime DLLs, or models.

## Vulkan software-test headers

`tools/setup-vulkan-headers.ps1` downloads the unmodified
[Khronos Vulkan-Headers v1.4.321](https://github.com/KhronosGroup/Vulkan-Headers/tree/v1.4.321)
archive pinned by commit and SHA-256 in `host/tools.lock.json`.
The headers are used by the offline Vulkan tests and remain in the local tool
directory with their original copyright and license files. They are not vendored
or included in add-on packages. The upstream
[license summary](https://github.com/KhronosGroup/Vulkan-Headers/blob/v1.4.321/LICENSE.md)
identifies Apache-2.0 and MIT; MIT-licensed files also offer Apache-2.0 except
for `parse_dependency.py`, which is MIT only.

## Binary package notices

The Windows x64 add-on incorporates Microsoft Detours and uses code from the
RenoDX, ReShade, Dear ImGui, nlohmann/json, Streamline and DLSS SDK headers.
`tools/package.ps1` obtains the applicable license texts from the commits in
`host/lock.json`, preserves additional header copyright notices and includes
them under `licenses/` alongside this notice and the original project license.
The package includes `dxgi.dll` at its root, an x64 full add-on build compiled from
[ReShade v6.9.1 source](https://github.com/crosire/reshade/tree/v6.9.1) under
the upstream BSD-3-Clause license. This is a project-built binary rather than an official prebuilt release; its `UNOFFICIAL` label is normal. `tools/setup-bundled-reshade.ps1` uses the
pinned inputs in `host/reshade-build.lock.json`. The archive includes the
source and build identity in `licenses/ReShade/SOURCE.json` and the exact
upstream runtime notices under `licenses/ReShade/Runtime/`. The archive preserves the original upstream x64 layer manifest as `Vulkan/ReShade64.json`; the same source receipt records its locked source path and SHA-256. The manual Vulkan installer uses the root `dxgi.dll` only to compare bytes against an already installed host, not to install the Vulkan layer. The main package
includes the redistributable NVIDIA DLSS SR DLL and the community-modified
NR DLL. The latter is copied unchanged from the release attachment pinned in
`host/dlssnr-runtime-lock.json`; it remains subject to its applicable terms and
is not covered by the NR Nexus MIT license.
`host_gui_dx12.hpp` recognizes the stock ReShade GUI pixel shader used by
both 6.8.0.2155 and the previously bundled 6.9.0 build
and transforms its output declaration at runtime to capture a separate UI layer
while preserving SDR blending on the original backbuffer. This adaptation uses
ReShade's BSD-3-Clause shader asset; no original or transformed shader blob is
distributed in the repository. The ReShade copyright and license above remain
applicable to that runtime derivative.
The temporal components bundle the redistributable runtime files and the
Apache-licensed Small depth graphs listed below.

## Menu interaction and visualization references

The menu also studied Uplift's [UI implementation](https://github.com/ghostinthecamera/GITC-Uplift/blob/e1681d14f5ce105f4a7d53d7d10e985cdef5f65e/src/ui/overlay.cpp)
and [Guide](https://github.com/ghostinthecamera/GITC-Uplift/wiki/Guide) for setting
hierarchy, conditional result controls and resource-state explanations. Its split-stage
pass scheduling was not adopted.

[Prism NR](https://github.com/ChefDavid0815/prism-nr/tree/9c0a3e90534f2a86a09f387e509c4bb099ce4a88)
(MIT, Copyright (c) 2026 ChefZC) was studied through its
[overlay implementation](https://github.com/ChefDavid0815/prism-nr/blob/9c0a3e90534f2a86a09f387e509c4bb099ce4a88/native/prism-core/src/overlay.cpp)
for measured-data visualization and compact status hierarchy. These are design
references only: no source, renderer, screenshots, fonts or other assets from
either project were copied into this menu change. NR Nexus retains its ReShade
ImGui backend and existing processing architecture.

## Temporal guides and independent frame-generation components

Dependency versions, original-file identities and the converted model identity
are pinned in `host/temporal-lock.json`. Setup downloads or reuses these exact
inputs; large SDK distributions, weight files and generated binaries remain
outside the source repository. Runtime/model files are included once in the
player package rather than downloaded by a game's rendering thread.

| Component | Exact source and terms | Distributed form and adaptation |
| --- | --- | --- |
| AMD FidelityFX SDK 1.1.4 | [Commit c6efa6bf7f2027b3ec94f28578bb5965eabb9e55](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/c6efa6bf7f2027b3ec94f28578bb5965eabb9e55), MIT, Copyright (C) 2024 Advanced Micro Devices, Inc. | Optical Flow 1.1.2 and Frame Interpolation/Swapchain 1.1.3 APIs; SDK code linked into `NR-Nexus/nexus-temporal.dll` and the unmodified official `amd_fidelityfx_dx12.dll` (packaged as `NR-Nexus/nexus-ffx-dx12.dll`). Nexus supplies resource, source-frame, guide and window adapters; the upstream algorithms are not rewritten. The Vulkan window target compiles the four pinned upstream swapchain sources unmodified. A local Vulkan dispatch shim and the required SDK format mappings in temporal/vk_sdk_formats.hpp preserve upstream MIT notices. The DX12 backend also preserves Microsoft's included MIT notice. |
| Intel XeSS Frame Generation (XeFG) and Xe Low Latency (XeLL) | [Intel XeSS SDK v3.0.2](https://github.com/intel/xess/releases/tag/v3.0.2), commit `8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0`. [Intel Simplified Software License (Version October 2022)](https://raw.githubusercontent.com/intel/xess/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/LICENSE.txt). Copyright (C) 2025 Intel Corporation. See Intel's [third-party programs notice](https://raw.githubusercontent.com/intel/xess/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/third-party-programs.txt). | Unmodified Windows x64 `NR-Nexus/libxess_fg.dll` (PE 1.3.1.78) and `NR-Nexus/libxell.dll` (PE 1.3.2.10). Nexus supplies the D3D12 presentation adapter and D3D11 bridge. The package includes both original texts as `licenses/temporal/IntelXeSS/LICENSE.txt` and `licenses/temporal/IntelXeSS/third-party-programs.txt`. |
| ONNX Runtime DirectML 1.24.4 | [Microsoft.ML.OnnxRuntime.DirectML NuGet](https://www.nuget.org/packages/Microsoft.ML.OnnxRuntime.DirectML/1.24.4), source commit `2d924974ef147392ced8409d36bd6d2e7fcc8a74`, MIT and included third-party notices. | Source research dependency for DA2. The Windows x64 `onnxruntime.dll` is excluded from the player archive. |
| Microsoft DirectML 1.15.4 | [Microsoft.AI.DirectML NuGet](https://www.nuget.org/packages/Microsoft.AI.DirectML/1.15.4). The binary uses the Microsoft DirectML Software License Terms; headers/build files use the separately supplied MIT license. | Source research dependency for DA2. `DirectML.dll` is excluded from the player archive. |
| WinPixEventRuntime 1.0.240308001 | [Official NuGet](https://www.nuget.org/packages/WinPixEventRuntime/1.0.240308001), MIT and included third-party notices. | Unmodified x64 `WinPixEventRuntime.dll` used by the FidelityFX backend. It is the same binary supplied in the pinned SDK. No PIX capture/debugger application is included. |
| Depth Anything V2 Small | [Source commit a561b849ebae10a6f5ef49e26c83cbbcd36c71bf](https://github.com/DepthAnything/Depth-Anything-V2/tree/a561b849ebae10a6f5ef49e26c83cbbcd36c71bf), [official Small weights](https://huggingface.co/depth-anything/Depth-Anything-V2-Small), Apache-2.0. | The official Small weights (SHA-256 `715fade13be8f229f8a70cc02066f656f2423a59effd0579197bbf57860e1378`) are converted by `tools/export-temporal-depth.py` to an intermediate fixed `1x3x294x518`, opset-17 FP32 ONNX graph. `tools/fuse-temporal-depth.py` produces the retained research graph, `depth-anything-v2-small-nexus.onnx`, by replacing 12 attention subgraphs with `com.microsoft.MultiHeadAttention` and reordering the corresponding QKV weights and biases. The research graph retains the original DINOv2 notice. The player archive excludes the graph and its runtime. No Base/Large/Giant weights are included; their different licenses are not covered by Small's Apache terms. |
| Microsoft Visual C++ x64 Release runtime 14.44.35211.0 | [Visual Studio 2022 distributable-code list](https://learn.microsoft.com/en-us/visualstudio/releases/2022/redistribution#visual-c-runtime-files) and the [Visual C++ Runtime 2015-2022 terms](https://visualstudio.microsoft.com/license-terms/vs2022-cruntime/). Redistribution is under the applicable Visual Studio license. | Four unmodified app-local files from `Microsoft.VC143.CRT`: `msvcp140.dll`, `msvcp140_1.dll`, `vcruntime140.dll`, `vcruntime140_1.dll`. The files stay in the bundled `NR-Nexus/` directory with their consumers. No compiler, SDK, debug CRT, installer or system-wide installation is included. |

Original texts and notices are retained under `third_party/temporal/` in the
source tree and `licenses/temporal/` in the binary package. Legal text is not
translated. PyTorch, torchvision, ONNX, OpenCV and their exporter environment
are build tools only; their binaries are not included in the player package.

The Direct3D 12 and Vulkan adapters in `sr/ffx_dx12.hpp`, `sr/ffx_vk.hpp`,
`sr/xess_dx12.hpp` and `sr/xess_vk.hpp` use local ABI declarations for
FidelityFX Upscale and XeSS Super Resolution. The Vulkan references are
the [FidelityFX API headers](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/c6efa6bf7f2027b3ec94f28578bb5965eabb9e55/ffx-api/include/ffx_api)
(`ffx_upscale.h`, `ffx_api_types.h` and `vk/ffx_api_vk.h`) and Intel's
[`xess.h`](https://github.com/intel/xess/blob/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/inc/xess/xess.h)
(Copyright (C) 2021 Intel Corporation) and
[`xess_vk.h`](https://github.com/intel/xess/blob/8fe81bdbbaf00b3c1b733fd0d830c333dc84e6f0/inc/xess/xess_vk.h)
(Copyright (C) 2023 Intel Corporation), under the respective SDK terms
above. The adapters read calls to the game's existing runtimes.

`tests/sr_ffx_vk_tests.cpp` checks the ABI against the pinned FidelityFX
SDK 1.1.4 headers. The optional native test in `tests/sr_vk_provider_cases.hpp`
uses the public Vulkan loader and version queries from
[AMD FSR SDK 2.4.0](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/tag/v2.4.0)
([SDK terms](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v2.4.0/Kits/FidelityFX/docs/license.md)).
The Vulkan loader and upscaler DLLs and the Intel XeSS-SR DLL are separate
local test inputs. The player package excludes these DLLs and game files.
The packaged FidelityFX DX12 runtime is listed above.

The standalone FSR 2 adapters in `sr/fsr2*.hpp` use local declarations of
the public x64 interfaces documented in [FSR 2.0.1](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/tree/v2.0.1/src/ffx-fsr2-api)
through [FSR 2.2.1](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/tree/v2.2.1/src/ffx-fsr2-api)
([MIT license](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/blob/v2.2.1/LICENSE.txt),
Copyright (c) 2022-2023 Advanced Micro Devices, Inc. All rights reserved.)
and AMD's [DX11 backend interface](https://github.com/GPUOpen-Effects/FidelityFX-FSR2-Unity-URP/blob/main/src/patch/0001-fsr-2.2-dx11-backend.patch)
([MIT license](https://github.com/GPUOpen-Effects/FidelityFX-FSR2-Unity-URP/blob/main/LICENSE),
Copyright (c) 2023 Advanced Micro Devices, Inc. All Rights Reserved.).
The Vulkan adapter in `sr/fsr2_vk.hpp` also references the public
[Vulkan backend interface and resource layout](https://github.com/GPUOpen-Effects/FidelityFX-FSR2/tree/v2.2.1/src/ffx-fsr2-api/vk)
in `ffx_fsr2_vk.h` and `ffx_fsr2_vk.cpp` from FSR 2.2.1.

The local Direct3D 11 declarations in `sr/fsr3_abi.hpp` and adapter in
`sr/fsr3_dx11.hpp` reference the FSR 3.1.2 context ABI in
[FidelityFX SDK 1.1.2](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/v1.1.2/sdk/include/FidelityFX/host/ffx_fsr3.h)
and the FSR 3.1.4 context ABI in
[FidelityFX SDK 1.1.4](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/blob/c6efa6bf7f2027b3ec94f28578bb5965eabb9e55/sdk/include/FidelityFX/host/ffx_fsr3upscaler.h).
The DX11 interface was checked against
[`ffx_dx11.h`](https://github.com/metarutaiga/FidelityFX-SDK-DX11/blob/2e7f534b589857587a34bc99f58c9a30d58c3e09/FidelityFX/host/backends/dx11/ffx_dx11.h)
and [`ffx_fsr3upscaler.h`](https://github.com/metarutaiga/FidelityFX-SDK-DX11/blob/2e7f534b589857587a34bc99f58c9a30d58c3e09/FidelityFX/host/ffx_fsr3upscaler.h)
from the third-party metarutaiga/FidelityFX-SDK-DX11 fork
(MIT, Copyright (C) 2024 Advanced Micro Devices, Inc.).

A separate Direct3D 11 port pairs FSR 3.1.2 with the shorter SDK 1.0.1
backend interface. The optional `tests/sr_fsr3_dx11_sdk.cpp` fixture includes
that port's `ffx_dx11.h` and `ffx_fsr3.h` and links locally supplied static
libraries into a test DLL. These headers, static libraries and the test DLL
are excluded from the player package.

These standalone FSR interfaces are interoperability references. Nexus
reads the game's descriptors and translates supported calls to DLSS.
No third-party backend implementation was copied into these adapters.
No standalone FSR 2 SDK source, shader bytecode, engine plug-in or game
assets are bundled.

### NVIDIA Maxine Video Frame Generation and Video Super Resolution

NR Nexus builds packaged with NVIDIA VFX include unmodified Windows x64
components of NVIDIA Maxine VFX 1.3.0.0 from NVIDIA's official
[`nvidia-vfx` 0.2.0.0 package](https://pypi.nvidia.com/nvidia-vfx/).
The source wheel is `nvidia_vfx-0.2.0.0-cp312-abi3-win_amd64.whl`. The package
includes `cudart64_12.dll`, `NVCVImage.dll`, `nvngxruntime.dll`,
`NVVideoEffects.dll`, and `nvVFXVideoFrameGeneration.dll` under
`NR-Nexus/nvidia-vfg/nvvfx/libs`. The VFG model weights are embedded in
the `MODEL_WEIGHT` PE resource of `nvVFXVideoFrameGeneration.dll`.
Video Super Resolution uses `NR-Nexus/nvngx_vsr.dll` version 1.8.3.0 from
the same wheel. These components are distributed only as part of NR Nexus
and remain subject to NVIDIA's own terms.

The five original documents from the wheel are retained under
`licenses/temporal/NVIDIA-VFG/`. They include the NVIDIA Software License
Agreement, Product-Specific Terms for NVIDIA AI Products, NVIDIA Open Model
License Agreements, `THIRD_PARTY.md`, and `ThirdPartyLicenses_VFX_SDK.txt`.

### NVIDIA DLSS Super Resolution runtime for DLSS SR and Nexus DLAA

The Windows package built from this source includes the unmodified x64
`NR-Nexus/nvngx_dlss.dll` from the
[NVIDIA DLSS SDK v310.9.16](https://github.com/NVIDIA/DLSS/tree/9981c6350dc58c0ce21f024fd65e31e851c31689).
Copyright NVIDIA Corporation. NVIDIA DLSS and NVIDIA NGX are NVIDIA technologies.
The binary is distributed only as part of NR Nexus, under the
[NVIDIA RTX SDKs License](https://github.com/NVIDIA/DLSS/blob/9981c6350dc58c0ce21f024fd65e31e851c31689/LICENSE.txt),
not under the project's MIT license; a copy is included in the package at
`licenses/temporal/NVIDIA-DLSS-SR/LICENSE.txt`. The community DLSS NR runtime
(`NR-Nexus/nvngx_dlssnr.dll`) is a distinct package component, not this SR DLL.

### Optional NVIDIA Optical Flow

Microsoft Direct3D 12 declarations from the NVIDIA Optical Flow SDK 5.0
[public interface headers](https://github.com/kibblerz/DLSS5-Reshade-AIO/tree/09301f5528e619e8b9ec17c257d167e2985f53b0/addon/include)
are adapted into an internal namespace in temporal/nvof.hpp. Exact upstream
header blobs are e6edbbd740d44610630c8c88e949df7504f1ea68 (Common) and
d250d5defd91670c8f62ad7a8b242c64216e38de (Direct3D 12). NVIDIA Corporation's
MIT copyright and permission notice are preserved in that source file.
Nexus loads the installed driver's nvofapi64.dll from Windows System32
only when selected. No NVIDIA Optical Flow SDK binary, model, or driver
is included in the source distribution or add-on package.

### Optional NVIDIA NVAPI flip metering, display settings, NGX feedback and compute

`temporal/driver_nvapi_input.hpp` adapts the flip metering V2 ABI, status
values, and three interface IDs; `temporal/standalone_vfg_display_vrr.hpp` uses the display, read-only foreground frame-limit profile, and device sleep status ABIs from NVIDIA's MIT-licensed public NVAPI
headers at commit `51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e`:
[`nvapi.h`](https://github.com/NVIDIA/nvapi/blob/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e/nvapi.h),
[`nvapi_lite_common.h`](https://github.com/NVIDIA/nvapi/blob/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e/nvapi_lite_common.h),
[`NvApiDriverSettings.h`](https://github.com/NVIDIA/nvapi/blob/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e/NvApiDriverSettings.h)
and [`nvapi_interface.h`](https://github.com/NVIDIA/nvapi/blob/51e5aae4bc40c3ccd3fb7d4dfd94256e7bfc496e/nvapi_interface.h).
`temporal/xefg_tensor_kernels.hpp` also uses the D3D12 texture and surface
descriptor ABI from these headers. `sr/driver.hpp` adapts the read-only
NGX override query and its per-process feedback structures to report DLSS
Super Resolution overrides. Nexus supplies the Windows loader and
the physical swap chain adapter.
The loader uses `nvapi64.dll` from the installed NVIDIA driver in Windows
System32. Neither the SDK static library nor the driver DLL is bundled.

```text
SPDX-FileCopyrightText: Copyright (c) 2019-2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
SPDX-License-Identifier: MIT

Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

### MFG Unlocker batch clock and XeFG Tensor Core kernels

`temporal/standalone_xefg_direct_clock.hpp` adapts batch clock and wait
margin logic from MFG Unlocker
[`source/native/xess/sdk_pacing_meter.h`](https://github.com/dashdogy/MFG-Unlocker/blob/d3cf74c23621671a1a5ca4ffbddeb8dc43d5f9f7/source/native/xess/sdk_pacing_meter.h)
at commit `d3cf74c23621671a1a5ca4ffbddeb8dc43d5f9f7`. Nexus binds this
timing logic to its verified source and readiness feedback for gating the
first generated frame. The adapted source retains the original notice.
The selectable Nexus software pacing path uses the MFG Unlocker v1.7.3
batch clock in `temporal/unlocker_pacing_meter.h`. Nexus connects the clock
to its staged output queue to time each generated frame and the following
base frame. The source is pinned to
[`753953773d4925bece82f92f191d0747b9973105`](https://github.com/dashdogy/MFG-Unlocker/blob/753953773d4925bece82f92f191d0747b9973105/source/native/xess/sdk_pacing_meter.h).
The optional XeFG accelerator uses the [CUDA kernels and parameter layout](https://github.com/dashdogy/MFG-Unlocker/tree/753953773d4925bece82f92f191d0747b9973105/source/native/xess/cuda)
from that same v1.7.3 revision in `shaders/xefg_tensor/`.
`temporal/xefg_tensor_kernels.hpp` adapts its layer fingerprints, launch
geometry and NVAPI call definitions. Nexus binds those kernels to its
own XeFG context and builds the optional GPU binary locally. The original
SDK supplies the model and weights. No Intel shader program or model data
from MFG Unlocker is included.

Both revisions carry the following [MIT license](https://github.com/dashdogy/MFG-Unlocker/blob/753953773d4925bece82f92f191d0747b9973105/LICENSE).

```text
MIT License

Copyright (c) 2026 Michael Robles

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### Optional Streamline presentation for XeFG

`temporal/xefg_streamline_host.hpp` and `temporal/xefg_streamline_provider.hpp`
implement a Nexus-owned Streamline session and consume the existing XeFG
output images. Design references include the [RenoDX MFG Unlock host](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/blob/83e1219f95a246db4fe5e43e78c8517b51ac53f4/src/addons/mfgunlock/sl_host.hpp)
([MIT](https://github.com/mavismmg/MFGAdaUnlock-RenoDx/blob/83e1219f95a246db4fe5e43e78c8517b51ac53f4/LICENSE), Copyright (c) 2026 ImDreamt),
the [MFG Unlocker provider](https://github.com/dashdogy/MFG-Unlocker/blob/753953773d4925bece82f92f191d0747b9973105/source/native/xess/d3d12_provider.cpp)
and the [DLSSG for SM86 architecture notes](https://github.com/sdli1995/dlssg_for_sm86/blob/cb1d61005d26d69d525da5f8d639ec9157a28d5c/docs/ARCHITECTURE.md).
No binary from these projects is required.

The Windows package includes the unmodified x64 production runtime from
[NVIDIA Streamline SDK 2.14.16](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16)
in `NR-Nexus/streamline/`: `sl.interposer.dll`, `sl.common.dll`,
`sl.dlss_g.dll`, `sl.pcl.dll`, `sl.reflex.dll`, and `nvngx_dlssg.dll`.
Streamline is covered by its MIT license; DLSS-G is provided only as part
of NR Nexus for compatible NVIDIA GPU systems under the NVIDIA RTX SDK
license, not under the project MIT license. The SDK's original license,
third-party, DLSS and Reflex notices are included alongside the DLLs.
`host/xefg-streamline-lock.json` pins the archive, DLLs and notices.
The package does not contain developer tooling or debug libraries.

The package also contains `NR-Nexus/xefg_cuda_layers.fatbin`,
device code compiled from the MIT-licensed CUDA source credited above
with the compiler identified in `host/xefg-tensor-lock.json`. The CUDA
Toolkit, driver, compiler and CUDA runtime DLLs are not included.
