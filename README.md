<h1 align="center"><img src="docs/images/logo.svg" alt="NR-Nexus" width="680"></h1>

<!-- github-badges:start -->
<p align="center">
  <a href="https://github.com/williamstosh/DLSS5-NR-Nexus"><img src="https://img.shields.io/github/stars/williamstosh/DLSS5-NR-Nexus?style=for-the-badge&amp;logo=github&amp;label=Stars&amp;color=007ec6" alt="Star NR Nexus on GitHub"></a>
  <a href="https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest"><img src="https://img.shields.io/github/v/release/williamstosh/DLSS5-NR-Nexus?style=for-the-badge&amp;logo=github&amp;label=Release&amp;color=007ec6" alt="Download the latest NR Nexus release"></a>
  <a href="docs/USER_GUIDE.md#en-paths"><img src="https://img.shields.io/badge/API-DX11%20%C2%B7%20DX12%20%C2%B7%20Vulkan-007ec6?style=for-the-badge" alt="Supported graphics APIs: DX11, DX12 and Vulkan"></a>
  <a href="https://discord.com/channels/1408098019194310818/1543796222475767918/threads/1571133175827271833"><img src="https://img.shields.io/badge/Join%20us-on%20Discord-5865F2?style=for-the-badge&amp;logo=discord&amp;logoColor=white" alt="Open the NR Nexus discussion on Discord"></a>
</p>
<!-- github-badges:end -->

[English](#english) · [简体中文](#简体中文)

[Download latest stable / 下载最新正式版](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest)

## English

NR Nexus brings NVIDIA DLSS Neural Rendering (DLSSNR) image enhancement to compatible games through
[ReShade](https://reshade.me/), built on [RenoDX](https://github.com/clshortfuse/renodx).
Build a sequential chain of up to four NR passes, with an independent model, look and result editor for each layer.
The add-on performs no denoising.

<a id="en-index"></a>

**Quick index:** [In-game images](#en-comparisons) · [Features](#en-features) · [Interface](#en-interface) · [Download, install and use](#en-install) · [Compatibility](#en-compatibility) · [Feedback](#en-feedback) · [User Guide](docs/USER_GUIDE.md#en-start) · [Developer build](#en-build) · [Origins and license](#en-sources)

<a id="en-comparisons"></a>
### In-game Comparisons

The full NR ON images below use Ultra HDR. Compatible browsers, system HDR settings and displays can present HDR; other environments show the embedded SDR image. Click an image to compare the same scene with the OFF/ON slider; Ctrl/Cmd-click opens it in a new tab. Browse more scenes in the [comparison gallery](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/).

<!-- game-compare:en:start -->

The Witcher 3 — Novigrad · Hierarch Square

[![The Witcher 3 — Novigrad · Hierarch Square — Interactive Comparison](docs/compare/assets/3-30347b3fdd/scene-35e7d20e1c/becc86134f6282d0/revisions/f981db53b9bdfc60/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-35e7d20e1c%2Fbecc86134f6282d0)

The Witcher 3 — Velen · Crookback Bog

[![The Witcher 3 — Velen · Crookback Bog — Interactive Comparison](docs/compare/assets/3-30347b3fdd/scene-4d71462ab3/9d0c90e0d157a5f5/revisions/4a669953bd50b99f/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-4d71462ab3%2F9d0c90e0d157a5f5)

<!-- game-compare:en:end -->

<a id="en-features"></a>
### What makes Nexus different

| Feature | What you can use it for |
| --- | --- |
| **DLSS Neural Rendering (NR)** | Tune lighting, colour and detail in compatible games. Apply NR before upscaling (**Render**), after it (**Upscaled**) or to the final image (**Present**). Present can work in games without native temporal upscaling; when game motion is missing, optional NVIDIA or AMD optical flow can estimate it. [Processing options](docs/USER_GUIDE.md#en-present) · [Compatibility](#en-compatibility) |
| **Frame generation: add it or replace the game's engine** | **Add frame generation with Nexus FG.** It can add frames to games without built-in frame generation, even with NR off. New profiles select NVIDIA DLSS MFG with the XeSS-FG model; frame generation still starts off. Choose a compatible engine for your system. Standalone Intel XeSS-FG and NVIDIA DLSS MFG offer up to 6×, with in-game rate switching on supported paths. On compatible RTX systems, DLSS MFG uses Streamline to pace DLSS-G or XeSS-FG on DX11 Bridge, DX12 and Vulkan. For games without native upscaling, **NVIDIA VFG** uses Nexus FG color frames without optical flow or depth estimation. This third DLSS MFG model runs on compatible DX11 Bridge, DX12 and Vulkan paths. **Replace built-in frame generation on DX12.** Keep the game's DLSS-G (Streamline 2), FSR FG, FSR 3.0 FG or XeSS-FG input and let Intel XeSS-FG or NVIDIA DLSS MFG generate the extra frames. The two multipliers do not stack, and you do not need optical flow estimation. [Inputs, engines and setup](docs/USER_GUIDE.md#en-frame-generation) · [v1.7.0 VFG game measurements](docs/releases/v1.7.0.md#validation) |
| **DLSS Super Resolution** | Keep the original upscaler selected in the game and replace supported FSR or XeSS with DLSS, or adjust native DLSS. Choose a model preset, set a render ratio per game quality mode or use one ratio for all, and check the actual render size and DLSS version. [Supported inputs and settings](docs/USER_GUIDE.md#en-unified-sr) |
| **Multi-pass NR and A/B models** | Set up to four passes on supported paths. Choose the model, look and result controls for each pass, or inherit settings from Pass 1. For example, use a Natural base and add a Cinematic second pass. A compatible NR runtime lets you mix A and B models. [Two-pass example](docs/USER_GUIDE.md#en-two-pass-example) |
| **Local picture controls** | Use Foveated NR to preserve more detail in a chosen area. Region masks can soften the NR effect in distant or fast-moving areas. [Working resolution and Foveated NR](docs/USER_GUIDE.md#en-resolution) · [Region masks](docs/USER_GUIDE.md#en-region-mask) |
| **NVIDIA RTX Video Super Resolution (VSR)** | On a compatible RTX system, upscale the finished game image to a larger window or screen, or reduce blur at the original resolution. Games need no built-in upscaler. Run VSR alone or between two Present NR passes. [Setup and output sizes](docs/USER_GUIDE.md#en-video-sr) |
| **Optical-flow DLAA** | Smooth edges at the game's output resolution without upscaling. On compatible paths, turn off other temporal upscalers or DLAA and let Nexus estimate motion. [How to enable it](docs/USER_GUIDE.md#en-estimated-guides-and-fg) |
| **Reflex with Nexus FG** | DLSS MFG can use Reflex even if the game has no Reflex setting. In compatible games, sampling input later can make camera turns respond faster at the same frame rate. [Input latency and measurement](docs/USER_GUIDE.md#en-frame-generation) |
| **Working resolution per NR pass** | For example, run Pass 1 at 100% and Pass 2 at 67% to reduce the cost of the second pass without changing the game's render resolution. [Working resolution](docs/USER_GUIDE.md#en-resolution) · [x2 edit reuse (experimental, off by default)](docs/USER_GUIDE.md#en-edit-reuse) |
| **Adaptive NR resolution and dynamic FG multiplier** | Set a target output FPS for compatible NR paths and let Nexus adjust working resolution. For independent Intel XeSS-FG or NVIDIA VFG, the dynamic multiplier can also use a target FPS to pick a multiplier. [Adaptive resolution](docs/USER_GUIDE.md#en-adaptive-resolution) · [Dynamic multiplier](docs/USER_GUIDE.md#en-frame-generation) |
| **Performance monitor and GPU A/B** | Press **F11** to see FPS, NR GPU cost, per-pass information and frame generation status. Press **F8** to switch views. Use GPU A/B to compare the cost of the same pass at two different working resolutions. [Monitor](docs/USER_GUIDE.md#en-diagnostics) · [GPU A/B](docs/USER_GUIDE.md#en-gpu-ab) |
| **Presets and a shared library** | Start with Lite, Balanced or Max. Save your setup in one of three custom slots per game, or use the shared library to apply it in other games and export it to share. [Profiles](docs/USER_GUIDE.md#en-presets) |

**Recommended starting settings**

On a G-SYNC display, turn on G-SYNC and V-Sync in the NVIDIA driver. Set a frame cap slightly below the display refresh rate: try 116 FPS at 120 Hz. Use one frame limiter. The Nexus **Frame generation** tab can override these driver settings for the current game.

1. **No built-in upscaling.** For a DX11 game, first check the [official Luma game list](https://github.com/Filoppi/Luma-Framework/wiki/Mods-List). If a compatible Luma mod gives that game DLSS, enable it and try the next setup. Otherwise, in **Quality**, enable **NVIDIA optical flow estimation** and turn on NR with **Hook point** set to **Present**. Use **NVIDIA RTX VSR** to upscale a lower-resolution game image, or choose **Deblur only** to keep its size. In **Frame generation**, set **FG input** to **Nexus FG**, set **FG engine** to **NVIDIA DLSS MFG**, and choose **NVIDIA VFG** as the model. Optical flow is for NR here, not for VFG.
2. **Upscaling, but no built-in frame generation.** If the game uses a supported FSR or XeSS mode, leave it selected in the game and enable **DLSS Super Resolution** in Nexus. If the game already runs DLSS, keep it. In **Quality**, turn on NR and set **Hook point** to **Present**. In **Frame generation**, select **Nexus FG** for **FG input**, **NVIDIA DLSS MFG** for **FG engine**, and **XeSS-FG** for the model.
3. **Compatible built-in frame generation (DX12).** Enable frame generation in the game. In Nexus, turn on NR and set **Hook point** to **Present**. In **Frame generation**, pick the matching game option under **FG input** (for example, **DLSS-G**), set **FG engine** to **NVIDIA DLSS MFG**, and choose **XeSS-FG** as the model. Leave optical flow estimation off if the game provides the inputs.

Turn on **Frame generation** in Nexus, then restart after changing its input, engine, model or the VSR output mode. Check **This window** and **F11** to see what is active.

<a id="en-interface"></a>

### Interface

The interface offers **15 languages and seven themes**, with automatic ReShade language selection. See the [User Guide](docs/USER_GUIDE.md#en-start) for controls and parameters.

![NR Nexus interface overview](docs/images/ui/overview.webp)

*Top left: model and working resolution; bottom left: F11 runtime monitor; right: Multi-Pass with independent look/result editing. Offscreen excerpts of the v0.2.0 production UI; monitor values are synthetic.*

<a id="en-install"></a>
### Download, install and use

**[Download the latest Windows x64 main ZIP](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest#release-assets)**

Choose the Windows x64 installation ZIP under **Assets** on the release page.

**Requirements.** Use Windows x64. The main ZIP includes NR Nexus and a full Add-on build of ReShade 6.9.1 compiled from upstream source. The ReShade startup banner may show `UNOFFICIAL` for that build.

**NR Nexus Manager (new in development builds).** If your extracted ZIP includes `NR-Nexus-Manager.exe`, open it, choose an installed game or browse to its actual game executable, and select the graphics API you normally use. Review the proposed action before continuing. If ReShade is missing, use the matching official Full Add-on Setup. NR Nexus checks the pinned SHA-256 and Windows Authenticode signature before opening the downloaded installer. If Windows refuses it, stop; leave Windows protection unchanged. Complete the official installer yourself and return to NR Nexus Manager to recheck the host. The official installer manages its own game files and, for Vulkan, the shared layer. NR Nexus reuses verified compatible hosts and preserves user settings during its own file operations; it never renames or replaces OptiScaler or another existing loader. If a loader is present, an independently verified compatible ReShade host is required. If the selected game files require administrator permissions, NR Nexus Manager shows the affected paths and stops without elevating itself or changing files. You can also use the manual instructions below. This entry is not included in the published v1.8.0 ZIP. In **Versions**, review the local versions of registered games, or use **Compare manual installation…** to inspect a manually installed add-on. **Check latest release** queries the official release and notes only when requested. If a newer version is available, open the official release page, download its complete ZIP and extract it yourself. Launch its Manager (when included); existing management records remain available. Checking versions does not download or replace installed files.

1. Close the game and find its actual EXE, which may be in a subfolder such as `Binaries/Win64`. Back up the existing installation and settings.
2. **DX11 or DX12.** If you have no ReShade or other DXGI loader, place the bundled ReShade 6.9.1 full Add-on DLL (`dxgi.dll`) beside the game EXE. If you already use a ReShade version older than 6.9.1, back up and replace the ReShade DLL the game actually loads with the DLL from this ZIP, keeping the installed filename. Do not overwrite OptiScaler or another loader; update only the ReShade DLL in that chain. If your full Add-on ReShade is already 6.9.1 or newer, keep it. For **Vulkan (x64, new installation entry in development builds)**, extract the whole ZIP to a working directory and run `Vulkan/Install.cmd`. Select the actual Vulkan game EXE and review the proposed installation. `Vulkan/Uninstall.cmd` reverses the selected game's installation. A compatible existing ReShade layer is reused. If missing or incompatible, first install or repair it with the [official full Add-on installer](https://reshade.me/) and select Vulkan. Do not copy or rename the root `dxgi.dll` for Vulkan. [ReShade setup and naming](docs/USER_GUIDE.md#en-install)
3. Copy the complete Nexus add-on together: `renodx-dlss5.addon64` and the whole `NR-Nexus/` folder go in ReShade’s active Add-on directory. It usually sits next to the game EXE; use `AddonPath` if configured. Keep the folder layout and bundled licenses, and leave the game’s own DLLs in place.
4. Start the game and open ReShade, usually with **Home**. Under **Add-ons → NR Nexus**, enable **Optical flow estimation** only for features that need it; NVIDIA VFG works with it off. Press **F11** to check NR and frame-generation status. [Installation troubleshooting](docs/USER_GUIDE.md#en-status)

**RTSS overlay:** ReShade 6.9.0 fixed issues in the D3D11-on-D3D12 path; 6.9.1 keeps those fixes. In *The Bridge Curse* on DX12, we verified the RTSS 7.3.7 overlay worked with frame generation after upgrading to 6.9.0, and the previous startup crash did not recur. [ReShade 6.9 changelog](https://reshade.me/releases/10394-6-9)

Use full Add-on ReShade only in single-player environments that permit modifications. Install a single NR add-on for the game and keep the bundled license files.

**Upgrade.** Close the game, back up the current installation, and replace the add-on and the matching companion folder together. Keep existing game SR files. If your configuration has no saved value for optical-flow estimation, it starts off. Enable it for optical-flow DLAA or an FG path that requires estimated motion.
For built-in update checks and downloads in **v0.6.4 and later**, see the [User Guide](docs/USER_GUIDE.md#en-install).
**Uninstall:** close the game and remove the add-on or restore the previous version.
Keep unrelated DLSS/FG files, ReShade presets, configuration and saves.

#### Quick Controls

| Default key | Use |
| --- | --- |
| **Home** (usually) | Open/close ReShade; find NR Nexus under Add-ons. |
| **F5** | Save NR off/on comparison screenshots; use F6 to compare the final image with mixed-stage chains. |
| **F6** | Toggle Neural Rendering to compare the picture in the same scene. |
| **F8** | Cycle the monitor through Compact, Details, Compact + Trends and Details + Trends. |
| **F9** (off by default) | Once enabled, cycle through the Lite, Balanced and Max official profiles. |
| **F10** (off by default) | Once enabled, cycle through saved, available custom profiles, skipping empty or unavailable slots. |
| **F11** | Show/hide the runtime monitor to watch FPS and NR cost while playing. |

All keys can be changed: adjust the menu key in **ReShade settings**, and the others under **NR Nexus → Advanced → Hotkeys & screenshots**; enable each profile-cycling action there to use F9/F10. Rebind as needed if they conflict with the game or other tools. See [detailed controls](docs/USER_GUIDE.md#en-capture).

#### Quick Start

Spend five minutes in one fixed scene: try profiles, then change one setting at a time. These steps use default keys; use your own bindings if changed.

1. **Enable NR.** Open **NR Nexus → Quality**, enable **Neural Rendering**, then return to gameplay to check status and appearance. Compare off/on with **F6**. A compatible fresh configuration starts with **Balanced**; existing settings remain. If nothing changes, check [status and troubleshooting](docs/USER_GUIDE.md#en-status).
2. **Try the three official profiles.** The first three of the six slots at the top of Quality are official starting points: **Lite** uses Render/B/one pass at 75%, before game upscaling; **Balanced** uses Present/B/one pass at 67% on the final game frame; **Max** uses Present/A → B/two passes at 100%, combining two models and usually costing more GPU time. Left-click to switch and compare the same scene. Read the reason for greyed-out profiles; Lite needs compatible DLSS SR/DLAA. Official slots also retain personal edits; right-click **Restore official defaults** to try the original recipe again.
3. **Tune what matters to you.** Return to Balanced. In Quality, compare **model A/B** with a runtime identified as **310.9.16.0** that contains the corresponding models. Use **Hook point** for Render before upscaling, Upscaled after upscaling or Present on the final image; the first two need compatible DLSS SR/DLAA. Try changing **working scale from 67% to 50%**, comparing detail and cost. **Style** changes the generated look; enable **Adjust NR's look** to tune light, colour and detail. To explore layering, select Max, open **Multi-Pass** and click Pass 1/2 to inspect each model and look. Each pass processes the previous result; see the [two-pass example](docs/USER_GUIDE.md#en-two-pass-example) for inheritance and independent editing.
4. **Save a personal profile.** The last three slots are custom profiles for this game. Left-click an empty slot and choose **Save current settings to this slot**; later edits to the selected profile save automatically. Left-click a populated slot to apply it; right-click to rename or clear it. Save one or several tuned configurations through **Manage profiles → Profile library** for reuse across games. In another game, select a library profile, click **Preview selected preset**, review the differences and click **Confirm and apply preset**. [Profile controls](docs/USER_GUIDE.md#en-presets)
5. **Watch performance.** Press **F11** for the monitor and **F8** to change views or trends. Compare NR GPU cost and smoothness before and after switching profiles. More passes and larger working sizes usually cost more GPU time; choose your preferred balance. See [GPU A/B](docs/USER_GUIDE.md#en-gpu-ab) for closer per-pass comparisons, and the key table above for quick controls.

<a id="en-compatibility"></a>
### Compatibility and known limits

<a id="en-gpu"></a>
#### GPU and runtime compatibility

Choose an NR runtime for your GPU before installing Nexus. This series-level overview still depends on the particular runtime, driver, game and graphics API.

| GPU series | Runtime choice |
| --- | --- |
| **GeForce RTX 50** | Native NVIDIA runtime, within [NVIDIA's official hardware support](https://www.nvidia.com/en-us/geforce/news/dlss-5-3d-guided-neural-rendering/). |
| **GeForce RTX 40/30/20** | Try a community compatibility runtime, preferably on DX11/DX12. |
| **AMD/Intel** | No project-confirmed replacement for the NVIDIA NR DLL. |

[openNR](https://github.com/clshortfuse/openNR) supplies compatibility code for RTX 20/30/40. It is a **source build tool** using a user-supplied NVIDIA DLL and distributes no NVIDIA DLLs. The [RTX 30 optimization project](https://github.com/lmxxf/DLSS5-RTX-3080-laptop) targets only **Preset 2/Small**, which does not establish full A/B, multi-pass, FG or Vulkan support; its integration packages are not Nexus installation packages.

In principle, a community runtime that preserves the NGX interfaces and behavior Nexus needs can use the existing add-on without changes. Check the actual models, stages and combinations. Architecture code and series labels do not establish validation for every GPU and game. This project has [limited runtime and automated validation](docs/USER_GUIDE.md#en-paths), rather than a complete RTX 20/30/40/50 matrix; openNR also makes no CUDA/Vulkan backend compatibility claim.

#### Graphics APIs and feature combinations

| Setup | What to know when choosing |
| --- | --- |
| **DX12/DX11 Bridge** | Offers Render/Upscaled and compatible Present paths. See [Multi-Pass](docs/USER_GUIDE.md#en-multipass) for per-pass stage and working-resolution combinations. |
| **Vulkan** | Upscaled on DLSS output runs at full output size. Compatible windows also support full-size Present. |
| **DLSS Ray Reconstruction** | When Render is selected, NR processes the RR output at Upscaled. |
| **Present** | Includes the game's HUD; NR can also affect menus and maps. |
| **Models A/B** | B requires the specifically recognized **310.9.16.0** runtime. An incompatible saved B choice falls back to A while retaining the saved choice. |

- Independent working resolution supports selected DX11/DX12 combinations. Three or more passes in one stage still
  require matching working sizes; consult [Multi-Pass](docs/USER_GUIDE.md#en-multipass) before configuring them.
- Language display depends on ReShade's loaded font; see [Advanced](docs/USER_GUIDE.md#en-advanced) for missing glyphs.

- Compatible games without DLSS can use Present NR with estimated or neutral inputs. Two differently sized passes require FG off. Native Pre-FG with two differently sized passes is unsupported; Upscaled → Present is a limited experiment, disabled by default. See the [full compatibility table](docs/USER_GUIDE.md#en-paths).

See [Release Notes](https://github.com/williamstosh/RenoDX-DLSSNR-Nexus/releases) for version-specific changes.

<a id="en-feedback"></a>
### Feedback

[Report a problem](https://github.com/williamstosh/RenoDX-DLSSNR-Nexus/issues) with the game/API, GPU/driver,
add-on and runtime versions, processing location, models/pass count, FG setup, SDR/HDR mode and reproduction steps.

**I'm having issues...** previews diagnostics and saves a local ZIP, excluding screenshots by default.
Text/JSON are automatically redacted; review attachments for private paths, secrets and personal image content
before sharing. Diagnostic packages are optional, and local saving does not upload them.

**Upload & copy link** uploads to a third party after separate consent; anyone with the link can download it.
**Prepare GitHub Issue** opens a browser draft for you to review and submit. Including a summary or report link
requires separate consent. See [Diagnostics and reports](docs/USER_GUIDE.md#en-diagnostics).

<a id="en-build"></a>
### Developer build

For developers: use Windows x64, Git, PowerShell 7, Visual Studio 2022's C++
tools **including CMake**, **MSVC 14.44**, and **Windows SDK 10.0.26100.0**.
The shader toolchain needs FXC from that SDK, DXC 1.9.2602 or later and Slang
2026.14.1 or later. The setup command below obtains the pinned DXC/Slang builds
and copies the SDK's FXC; downloads and SHA-256 values are in
[host/tools.lock.json](host/tools.lock.json).

```powershell
git clone --branch dev https://github.com/williamstosh/RenoDX-DLSSNR-Nexus.git
cd RenoDX-DLSSNR-Nexus
pwsh ./tools/setup-build-tools.ps1
pwsh ./tools/setup-host.ps1
pwsh ./tools/setup-vulkan-headers.ps1
pwsh ./tools/setup-temporal.ps1
pwsh ./tools/build.ps1 -ToolRoot .local/shader-tools -Configuration Release
```

On the development branch, use a D-drive checkout for the fixed temporal dependency preparation.
[host/temporal-lock.json](host/temporal-lock.json) pins the frame generation and optical flow inputs.
The output is **`build/Release/renodx-dlss5.addon64`**. This checkout places the companion DLL and assets in **`build/Release/NR-Nexus/`**.

The experimental XeSS-FG options for Tensor Core acceleration and Streamline pacing on NVIDIA RTX are off by default. The Windows ZIP already includes both. The following steps are for local builds. Standard XeSS-FG uses the bundled Intel runtime and needs neither component. From your source checkout, run the setup for the mode you want. Tensor builds `xefg_cuda_layers.fatbin` locally from the project's CUDA source. Streamline extracts the **NVIDIA Streamline SDK 2.14.16** runtime (including DLSS-G and Reflex) and preserves its notices. To use an existing official Streamline ZIP, pass `-Archive <path>`.

```powershell
pwsh ./tools/setup-xefg-tensor.ps1
pwsh ./tools/setup-xefg-streamline.ps1
pwsh ./tools/stage-xefg-options.ps1 -Tensor -Streamline
pwsh ./tools/stage-xefg-options.ps1 -Tensor -Streamline -VerifyOnly
```

For just one component, run its setup and pass only its switch to both staging commands. Omitting a switch leaves any previously staged files in place. If setup or staging reports a conflicting file, back it up and move it out of the indicated directory before repeating the steps. This checkout stages `NR-Nexus/xefg_cuda_layers.fatbin` and `NR-Nexus/streamline/`. A Windows ZIP built from this checkout includes both verified components directly from their setup directories. No separate staging step is needed for packaging.

For the first local Windows x64 package, install x64 CPython **3.12.14** and MSVC **14.44.35207** with the SDK above. With that Python on `PATH`, build and stage the pinned full Add-on ReShade, then create the ZIP. Use `-DlssNrArchivePath` to reuse a matching NR source archive.

The example includes NVIDIA VFG and VSR using the same optional NVIDIA VFX wheel as the tag build. The packager checks the wheel's SHA-256 against [host/nvidia-vfg-lock.json](host/nvidia-vfg-lock.json). Omit the wheel download and `-NvidiaVfgWheelPath` to package without both components.

```powershell
pwsh ./tools/setup-bundled-reshade.ps1 -PythonExe (Get-Command python.exe).Source
$nrArchive = 'tmp/release-package/dlssnr-runtime.zip'
if (-not (Test-Path -LiteralPath $nrArchive)) {
    New-Item -ItemType Directory -Path (Split-Path -Parent $nrArchive) -Force | Out-Null
    $nr = (Get-Content -Raw host/dlssnr-runtime-lock.json | ConvertFrom-Json).archive
    Invoke-WebRequest -Uri $nr.url -OutFile $nrArchive
}
$wheel = (Get-Content -Raw host/nvidia-vfg-lock.json | ConvertFrom-Json).wheel
$wheelPath = Join-Path (Split-Path -Parent $nrArchive) $wheel.filename
if (-not (Test-Path -LiteralPath $wheelPath)) {
    Invoke-WebRequest -Uri $wheel.url -OutFile $wheelPath
}
pwsh ./tools/package.ps1 -DlssNrArchivePath $nrArchive -NvidiaVfgWheelPath $wheelPath
```

For a local build without a ZIP, the wheel is optional at compile time. To stage VSR, extract `nvvfx/libs/nvngx_vsr.dll` from that wheel under `.local/temporal/nvidia-vfx-python-<wheel.version>/`, preserving the subfolders. Rerun `tools/build.ps1` as above. It checks the DLL's SHA-256 before copying it to `build/Release/NR-Nexus/`.

The setup command writes `.local/reshade-package/stage`. Reuse that stage when packaging again with the same ReShade lock. If the lock changes, run setup with a fresh `-WorkDirectory` and pass its `stage` subfolder to `tools/package.ps1` via `-ReShadePackageDirectory`. Keep companion files in their package layout when testing. The package includes the FG provider. DA2 is retained for source research only. `tools/setup-temporal.ps1 -IncludeDa2ResearchInputs` prepares its separately pinned test inputs.

Run software regressions with `pwsh ./tools/run-tests.ps1 -Suite all -SoftwareOnly`.
Vulkan tests prepare pinned, SHA-256-checked public headers under `.local/`.
`SoftwareOnly` compiles this native GPU case without running it; omit that switch
to execute it. Software tests need no NGX SDK library; explicit native NGX cases
require the SDK library and runtime paths. For the D3D11 final Present color
regression, use the opt-in suite `dx11-present-native` with
`-NativeReShadeHostPath`, `-NativeNgxSdkLibraryDirectory`, `-NativeNgxRuntimePath` and
`-NativeNgxProjectIdPath`. Use a separate, project-owned full ReShade Add-on
DLL, not a game installation.

For an offscreen view of the production menu, run `pwsh ./tools/preview-ui.ps1`
with a Python containing NumPy/Pillow (`-PythonExecutable <python.exe>`).
Open `artifacts/ui-snapshots/latest/index.html` locally. Quick/Full previews,
scene selection and checked documentation-image updates share the same ImGui
capture source; see the [snapshot workflow](docs/UI_SNAPSHOTS.md).

[host/lock.json](host/lock.json) pins RenoDX and its dependencies;
[host/renodx-compat.patch](host/renodx-compat.patch) supplies the required host
interfaces. Setup fetches these public sources and links this checkout as
`src/addons/dlss5`; an arbitrary upstream checkout is not a substitute.

Shader discovery is limited to this project's `shaders/` directory; place new
shaders there as well. Historical bytecode under `tmp/`, `build/` or other
directories is excluded from the add-on's shader inputs. Root changes refresh
that target's generated shader cache; repeated configuration preserves incremental outputs.
After building, run
`pwsh ./tests/run-shader-input-tests.ps1` to check input isolation, incremental
updates and old-cache migration; no game or NVIDIA Runtime is required.
If an older host reports a `CMakeLists.txt` compatibility-input mismatch, apply the new build entry from
the project root:

```powershell
git -C .local/renodx apply --include=CMakeLists.txt (Resolve-Path host/renodx-compat.patch)
```

Replace `.local/renodx` for a custom host location. Newly initialized hosts
already include this change.

Setup creates new directories and refuses overwrites. On an initialized
checkout, reuse the prepared host/tools and rerun the build. Existing shader
tools can be supplied with `-ToolRoot <shader-tool-directory>`. For a different
host location, use setup's `-HostRoot <new-directory>` and build's
`-RenodxRoot <same-directory>`. Vendor SDK/runtime terms still apply; runtime
DLLs, models and game assets are obtained separately.

<a id="automated-builds-and-releases"></a>

#### Versions and releases

[version.h](version.h) defines the add-on version; Git commits identify the source.
`dev.N` and optional `rc.N` identify pre-releases. Use the [latest stable release](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest) for installation;
see [Release Notes](https://github.com/williamstosh/RenoDX-DLSSNR-Nexus/releases) for earlier stable and pre-release feature changes.
[CI](.github/workflows/ci.yml) checks source version and diff formatting on branches and PRs; full software release preflight runs locally. Version tags trigger the
[release workflow](.github/workflows/release.yml). It verifies a successful branch check on the identical source tree, builds cleanly from the tag, checks the version, development-diagnostic isolation, package and DLL/ZIP SHA-256, and prepares a release draft.
After extracting the Windows ZIP, open `NR-Nexus-Guide·玩家指南.html` in your browser. It includes this README and the User Guide in English and Chinese, with images embedded. Online comparisons and downloads still need a connection. Find the licenses in `licenses/` and the package version in `NR-Nexus/VERSION.txt`.

<a id="en-sources"></a>
### Origins, thanks and license

NR Nexus builds on [RenoDX](https://github.com/clshortfuse/renodx), Lecram's
[V8.5 RC10 public add-on source](https://github.com/Yukikaze20170315/RenoDX-DLSS5-Generic/tree/v8.5dev)
and their contributors. The
[imported source commit](https://github.com/williamstosh/RenoDX-DLSS5-Generic/commit/9bb6c0fec57ecb28c77938f3feb8155433396d93)
and [historical fork](https://github.com/williamstosh/RenoDX-DLSS5-Generic)
remain available for provenance. Nexus continues development on this foundation with per-pass models/look/results, cross-stage chains, independent working resolution, profiles and the monitor.

Thanks to **Hussain Abdullah**, author of
[GITC-Uplift](https://github.com/ghostinthecamera/GITC-Uplift), whose published
DLSS NR model-selection research informed NR Nexus's dual-model implementation.
See the [reference scope and provenance](THIRD_PARTY_NOTICES.md#gitc-uplift-research-and-local-validation-references).

This is an unofficial independent project, without endorsement from NVIDIA,
RenoDX's authors or Lecram. The original [MIT license](LICENSE), copyright and
[third-party notices](THIRD_PARTY_NOTICES.md) are preserved. The MIT license
does not relicense third-party SDKs, runtimes or models.

## 简体中文

NR Nexus 通过 [ReShade](https://reshade.me/) 为兼容游戏提供 NVIDIA DLSS Neural Rendering
（DLSSNR）画面增强，基于 [RenoDX](https://github.com/clshortfuse/renodx) 开发。
将最多四层 NR 串成顺序处理链，为每层独立选择模型、调整外观和编辑结果，组合你想要的画面。
插件不执行降噪。

<a id="zh-index"></a>

**快速索引：** [实机画面](#zh-comparisons) · [核心特色](#zh-features) · [菜单界面](#zh-interface) · [下载、安装与使用](#zh-install) · [兼容性](#zh-compatibility) · [问题反馈](#zh-feedback) · [玩家指南](docs/USER_GUIDE.md#zh-start) · [开发者构建](#zh-build) · [来源与许可](#zh-sources)

<a id="zh-comparisons"></a>
### 游戏实机画面对比

下方为完整 NR ON 的 Ultra HDR 图片；兼容的浏览器、系统 HDR 设置和显示器可呈现 HDR，不支持时显示内置 SDR 画面。点击图片进入同场景 OFF／ON 滑块对比；也可 Ctrl／Cmd+点击在新标签页打开。更多场景见[实机对比图库](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/)。

<!-- game-compare:zh:start -->

巫师3 — 诺维格瑞 · 教主广场

[![巫师3 — 诺维格瑞 · 教主广场 — 左右拖动查看对比](docs/compare/assets/3-30347b3fdd/scene-35e7d20e1c/becc86134f6282d0/revisions/f981db53b9bdfc60/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-35e7d20e1c%2Fbecc86134f6282d0)

巫师3 — 威伦 · 驼背泥沼

[![巫师3 — 威伦 · 驼背泥沼 — 左右拖动查看对比](docs/compare/assets/3-30347b3fdd/scene-4d71462ab3/9d0c90e0d157a5f5/revisions/4a669953bd50b99f/readme.jpg)](https://williamstosh.github.io/DLSS5-NR-Nexus/compare/#scene=3-30347b3fdd%2Fscene-4d71462ab3%2F9d0c90e0d157a5f5)

<!-- game-compare:zh:end -->

<a id="zh-features"></a>
### 核心特色

| 能力 | 玩家用途 |
| --- | --- |
| **DLSS 神经渲染（NR）** | 在兼容游戏中调整光影、色彩和细节。可在超分前（**Render**）、超分后（**Upscaled**）或最终画面（**Present**）处理。没有原生时域超分的游戏也可尝试 Present；缺少游戏运动数据时，可用 NVIDIA 或 AMD 光流估算。[处理位置与设置](docs/USER_GUIDE.md#zh-present) · [兼容性](#zh-compatibility) |
| **补帧：为游戏添加，或替换原有引擎** | **用 Nexus FG 添加补帧。** 游戏没有自带补帧也能用，且可以单独开启，不用开 NR。新配置默认选 NVIDIA DLSS MFG 的 XeSS-FG 模型，补帧仍默认关闭。可按硬件兼容性更换引擎。独立 Intel XeSS-FG 和 NVIDIA DLSS MFG 均可选最高 6×，兼容路径支持游戏内切换倍率。兼容 RTX 电脑上的 DLSS MFG 支持 DX11 Bridge、DX12 和 Vulkan，可选 DLSS-G 或 XeSS-FG 模型，均由 Streamline 排帧。第三种 DLSS MFG 模型 **NVIDIA VFG** 适合没有原生超分的兼容游戏，使用 Nexus FG 提供的颜色帧，无需估算光流或深度。此模型支持兼容的 DX11 Bridge、DX12 和 Vulkan 路径。 **替换 DX12 游戏的原生补帧。** 沿用游戏的 DLSS-G（Streamline 2）、FSR FG、FSR 3.0 FG 或 XeSS-FG 输入，改由 Intel XeSS-FG 或 NVIDIA DLSS MFG 插帧。两套补帧不会叠加，无需开启光流估算。[输入、引擎与设置](docs/USER_GUIDE.md#zh-frame-generation) · [v1.7.0 VFG 实测](docs/releases/v1.7.0.md#验证情况) |
| **DLSS 超分** | 游戏内保留原超分选项，可将支持的 FSR 或 XeSS 超分换成 DLSS，也可调整原生 DLSS。可选模型预设，按游戏画质档位分别设置渲染比例，或让各档共用一个比例，并查看实际渲染分辨率与 DLSS 版本。[支持范围与操作](docs/USER_GUIDE.md#zh-unified-sr) |
| **NR 叠层与 A／B 模型** | 兼容路径最多支持四层。每层可独立选择模型、外观和结果调整，也可沿用第 1 层设置。例如，先用自然风格打底，再叠一层电影风格。兼容的 NR 运行库可混用 A／B 模型。[两层示例](docs/USER_GUIDE.md#zh-two-pass-example) |
| **局部画质控制** | 用「中心画质优先」在选定区域保留更多细节，也可用区域遮罩减弱远处或快速移动区域的 NR 效果。[工作分辨率与中心画质优先](docs/USER_GUIDE.md#zh-resolution) · [区域遮罩](docs/USER_GUIDE.md#zh-region-mask) |
| **NVIDIA RTX 视频超分辨率（VSR）** | 在兼容的 RTX 显卡上，即使游戏没有自带超分，也能将最终画面放大到更大的窗口或全屏，或在原分辨率下去模糊。VSR 可单独使用，也可插在两层 Present NR 之间。[设置与输出尺寸](docs/USER_GUIDE.md#zh-video-sr) |
| **光流 DLAA** | 在游戏输出分辨率下平滑边缘，不做超分。在兼容路径上关闭其他时域超分或 DLAA，再由 Nexus 估算运动进行抗锯齿。[开启方法](docs/USER_GUIDE.md#zh-estimated-guides-and-fg) |
| **Nexus FG 与 Reflex** | DLSS MFG 可以在游戏没有自带 Reflex 选项时使用 Reflex。对兼容的游戏，稍晚采样输入可以让转镜在相同帧率下响应更快。[输入延迟与测量](docs/USER_GUIDE.md#zh-frame-generation) |
| **逐层调整 NR 工作分辨率** | 例如第 1 层保持 100%，第 2 层设为 67%，减少第二层的开销，不改变游戏自身的渲染分辨率。[工作分辨率](docs/USER_GUIDE.md#zh-resolution) · [隔帧复用（实验，默认关）](docs/USER_GUIDE.md#zh-edit-reuse) |
| **NR 自适应分辨率和补帧动态倍率** | 在兼容路径上，设定目标输出帧率后可自动调整 NR 工作分辨率。独立 Intel XeSS-FG 或 NVIDIA VFG 也可按目标帧率自动选择补帧倍率。[自适应分辨率](docs/USER_GUIDE.md#zh-adaptive-resolution) · [动态倍率](docs/USER_GUIDE.md#zh-frame-generation) |
| **性能监视和 GPU A/B** | 按 **F11** 查看帧率、NR GPU 开销、逐层信息和补帧状态，按 **F8** 切换视图。用 GPU A/B 比较同一层在两种工作分辨率下的开销。[监视器](docs/USER_GUIDE.md#zh-diagnostics) · [GPU A/B](docs/USER_GUIDE.md#zh-gpu-ab) |
| **预设与共享方案库** | 可从轻量、均衡或极致起步。每个游戏有三个自定义槽；也可将方案存入共享方案库，在其他游戏直接应用，或导出分享。[方案管理](docs/USER_GUIDE.md#zh-presets) |

**开发者推荐设置**

显示器支持 G-SYNC 时，在 NVIDIA 驱动中开启 G-SYNC 和垂直同步，帧率上限设在刷新率稍下方，例如 120 Hz 屏幕可先试 116 FPS。只开启一处限帧。也可在 Nexus 的「补帧」页为当前游戏单独调整这三项驱动设置。

1. **游戏没有原生超分。** DX11 游戏先查 [Luma 官方游戏列表](https://github.com/Filoppi/Luma-Framework/wiki/Mods-List)。如果有能为该游戏提供 DLSS 的兼容插件，先开启 DLSS，再按下一种方案设置。没有的话，在「画质」开启 **NVIDIA 光流估算**和 **NR**，把「介入点」选成**呈现（Present）**。开启 **NVIDIA RTX VSR** 可放大低分辨率画面；只想减轻模糊就选**仅去模糊**。到「补帧」把「补帧输入」选成 **Nexus FG**，「补帧引擎」选成 **NVIDIA DLSS MFG**，「模型」选成 **NVIDIA VFG**。这里的光流供 NR 使用，VFG 本身不需要光流。
2. **游戏有超分，但没有自带补帧。** 游戏使用支持的 FSR 或 XeSS 时，保留游戏里的选项，在 Nexus 开启 **DLSS 超分**。如果已在使用 DLSS，就继续沿用。在「画质」开启 **NR**，把「介入点」选成**呈现（Present）**。到「补帧」把「补帧输入」选成 **Nexus FG**，「补帧引擎」选成 **NVIDIA DLSS MFG**，「模型」选成 **XeSS-FG**。
3. **游戏有兼容的原生补帧（DX12）。** 先在游戏内开启补帧。在 Nexus 开启 **NR**，把「介入点」选成**呈现（Present）**。到「补帧」，在「补帧输入」选择与游戏对应的选项（例如 **DLSS-G**），把「补帧引擎」选成 **NVIDIA DLSS MFG**，「模型」选成 **XeSS-FG**。直接使用游戏提供的输入，无需光流估算。

在 Nexus 打开「补帧」开关。更改补帧输入、引擎、模型或 VSR 输出模式后重启游戏，再通过「本局」和 **F11** 查看是否生效。

<a id="zh-interface"></a>

### 菜单界面

界面支持 **15 种语言、七套主题**，可跟随 ReShade 语言；详细操作与参数见[玩家指南](docs/USER_GUIDE.md#zh-start)。

![NR Nexus 界面总览](docs/images/ui/overview-zh.webp)

*左上：模型与工作分辨率；左下：F11 运行监视器；右侧：叠层与独立外观／结果编辑。v0.2.0 生产 UI 离屏示例，监视器数值为合成数据。*

<a id="zh-install"></a>
### 下载、安装与使用

**[下载最新正式版 Windows x64 主包](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest#release-assets)**

在版本页面的 **Assets** 列表选择 Windows x64 安装 ZIP。

**运行条件。** 需要 Windows x64。主包包含 NR Nexus 和从上游源码构建的 ReShade 6.9.1 完整 Add-on 版。自编 ReShade 启动时可能显示 `UNOFFICIAL`，属正常现象。

**NR Nexus 管理器（开发版新增）。** 如果解压后的 ZIP 包含 `NR-Nexus-Manager.exe`，打开它，选择已安装的游戏或手动浏览至实际游戏 EXE，再选平时使用的图形 API，核对操作预览后继续。缺少 ReShade 宿主时，使用匹配版本的官方完整 Add-on 安装器。NR Nexus 在打开下载的安装器前核对固定 SHA-256 与 Windows Authenticode 签名，若 Windows 拒绝，请停止并保持系统防护不变。请亲自完成官方安装，再回到 NR Nexus 管理器重新核对宿主。官方安装器自行管理游戏文件及 Vulkan 共享层。NR Nexus 自身的文件操作会沿用已核验兼容的宿主、保留玩家设置，不重命名或替换 OptiScaler 等已有加载器；若存在其他加载器，须已有经独立核验的兼容 ReShade 宿主才可沿用。如果选中的游戏文件需要管理员权限，NR Nexus 管理器会显示涉及路径并停止，不自行提权或改动文件。也可按下方步骤手动安装。已发布的 v1.8.0 ZIP 尚无此入口。 在**版本管理**中查看已登记游戏的本机版本，或使用**对比手动安装…**核对手动安装的插件版本。点击**检查最新正式版**后才联网查询官方版本及发布说明。如有新版，请打开官方发布页，自行下载完整 ZIP 并解压，再运行新版内的管理器（如有）；已有管理记录继续保留。版本查询不会下载或替换已安装的文件。

1. 关闭游戏，找到实际游戏 EXE，可能在 `Binaries/Win64` 等子目录。备份已有安装及设置。
2. **DX11／DX12。** 首次安装且没有 ReShade 或其他 DXGI 加载器时，把包内的 ReShade 6.9.1 完整 Add-on 版（`dxgi.dll`）放到游戏 EXE 旁。已有 ReShade 但低于 6.9.1 时，先备份实际加载的 ReShade DLL，再用主包里的 DLL 更新，保留原先的文件名。不要覆盖 OptiScaler 或其他加载器，只更新链路中的 ReShade DLL。已使用 6.9.1 或更新的完整 Add-on 版则无需替换。 **Vulkan（x64，开发版新增安装入口）** 将完整 ZIP 解压到一个工作目录，双击 `Vulkan/Install.cmd`，选择实际的 Vulkan 游戏 EXE 并核对安装预览。卸载时使用 `Vulkan/Uninstall.cmd` 选择游戏。兼容的已有 ReShade 层会复用；如缺少或不兼容，先用 [ReShade 官方完整 Add-on 安装器](https://reshade.me/) 选择 Vulkan 安装或修复。Vulkan 无需复制或改名主包根目录的 `dxgi.dll`。[ReShade 安装及命名](docs/USER_GUIDE.md#zh-install)
3. 安装或升级 Nexus 时整套一起复制：把 `renodx-dlss5.addon64` 和整个 `NR-Nexus/` 放进 ReShade 实际加载插件的目录，通常在游戏 EXE 旁；设了 `AddonPath` 时以该路径为准。保持包内目录结构和许可文件，不替换游戏自带 DLL。
4. 启动游戏并打开 ReShade（通常按 **Home**），在 **Add-ons → NR Nexus** 只在功能需要估算运动时开启**光流估算**；NVIDIA VFG 可关闭光流使用。按 **F11** 查看 NR 与补帧状态。[安装排查](docs/USER_GUIDE.md#zh-status)

**RTSS 监控叠层：** ReShade 6.9.0 修正了 D3D11-on-D3D12 兼容问题，6.9.1 保留了这些修复。《女鬼桥》DX12 实测从旧版升级至 6.9.0 后，开启补帧时 RTSS 7.3.7 叠层可正常显示，原有启动崩溃未再出现。[ReShade 6.9 更新记录](https://reshade.me/releases/10394-6-9)

完整 Add-on ReShade 仅用于允许修改的单机环境。同一游戏只保留一套生效的 NR 插件，并保留随包的 `licenses/` 文件夹。

**升级。** 关闭游戏并备份当前安装，一起替换插件与同版本的整个配套文件夹。保留游戏原有 SR 文件。旧配置没有保存光流估算选项时，升级后默认关。光流 DLAA 或使用估算运动的补帧路径才需要开启。**v0.6.4 及以后版本**提供内置更新检查和下载，见[玩家指南](docs/USER_GUIDE.md#zh-install)。
**卸载：** 关闭游戏，移除插件或恢复旧版。
保留无关的 DLSS／FG 文件、ReShade 预设、配置和存档。

#### 常用快捷键

| 按键（默认绑定） | 用途 |
| --- | --- |
| **Home**（通常） | 打开／关闭 ReShade 菜单，在 Add-ons 中进入 NR Nexus。 |
| **F5** | 保存 NR 关／开对比截图；跨阶段链请用 F6 比较最终画面。 |
| **F6** | 开关 Neural Rendering，在同一场景比较画面。 |
| **F8** | 循环监视器的精简、详细、精简＋趋势、详细＋趋势四种显示模式。 |
| **F9**（默认关闭） | 启用后轮换轻量、均衡、极致三套官方方案。 |
| **F10**（默认关闭） | 启用后轮换已保存且可用的自定义方案，跳过空槽或不可用槽。 |
| **F11** | 显示／隐藏运行监视器，游玩时查看帧率与 NR 开销。 |

所有按键均可修改：菜单键在 **ReShade 设置**中调整，其余在 **NR Nexus → 高级 → 快捷键与截图**中调整；F9／F10 还需分别开启方案轮换。可能与游戏或其他工具重键，请按需更改；[详细说明](docs/USER_GUIDE.md#zh-capture)。

#### 5 分钟快速上手

选一个固定场景，先体验方案，再一次改一项。以下按默认按键说明；改过绑定时使用你自己的按键。

1. **开启 NR。** 打开 **NR Nexus → 画质**，开启 **Neural Rendering**，回到游戏看状态和画面；用 **F6** 比较关／开。全新兼容配置默认采用**均衡**，已有设置会保留。没有变化时先看[状态与排查](docs/USER_GUIDE.md#zh-status)。
2. **试三个官方方案。** 画质页顶部六槽中，前三个是官方起点：**轻量**为 Render／B／单层 75%，在游戏放大前处理；**均衡**为 Present／B／单层 67%，处理最终游戏画面；**极致**为 Present／A → B／双层 100%，叠加两种模型，通常更费 GPU。左键切换，在同一场景比较，灰色方案先查看原因；轻量需要兼容的 DLSS SR／DLAA。官方槽也会记住个人修改，想重试原配方时右键选**恢复官方默认**。
3. **调整自己在意的部分。** 回到均衡，在画质页比较**模型 A／B**（需要识别为 **310.9.16.0** 且包含相应模型的 Runtime）；在**介入点（处理位置）**选择超分前 Render、超分后 Upscaled 或最终画面 Present，前两者需要兼容 DLSS SR／DLAA。先试把**工作比例 67% 改为 50%**，比较细节与成本。**风格**改变模型生成的观感；开启**调整 NR 的外观**后可调亮暗、颜色和细节。想体验叠层，可切到极致，打开**叠层**并点击第 1／2 层分别查看模型和外观；每层依次处理前层结果，继承与独立编辑见[两层实例](docs/USER_GUIDE.md#zh-two-pass-example)。
4. **保存个人方案。** 后三个槽是本游戏的自定义槽。左键空槽，选**将当前设置保存为此方案**；之后编辑该选中方案会自动保存。已有内容的槽左键应用，右键可重命名或清空。想跨游戏复用一套或多套精调配置，用**管理方案 → 方案库**保存；换游戏后选中库内方案，点**预览所选方案**，检查差异后点**确认并应用方案**即可。[方案操作](docs/USER_GUIDE.md#zh-presets)
5. **观察性能。** 按 **F11** 显示监视器，用 **F8** 切换视图或趋势，比较切换方案前后的 NR GPU 开销与流畅度。层数越多、工作尺寸越大通常越费 GPU；挑选自己能接受的画质与成本。更细的逐层成本比较见[GPU A/B](docs/USER_GUIDE.md#zh-gpu-ab)，快捷键用途见上表。

<a id="zh-compatibility"></a>
### 兼容性与已知限制

<a id="zh-gpu"></a>
#### 显卡与 Runtime 兼容性

先按显卡选择 NR Runtime，再安装 Nexus。以下为系列级速查，兼容性仍取决于具体 Runtime、驱动、游戏及图形 API。

| 显卡系列 | Runtime 选择 |
| --- | --- |
| **GeForce RTX 50** | 原生 NVIDIA Runtime，属于 [NVIDIA 官方硬件支持范围](https://www.nvidia.com/en-us/geforce/news/dlss-5-3d-guided-neural-rendering/)。 |
| **GeForce RTX 40／30／20** | 可尝试社区兼容 Runtime，优先 DX11／DX12。 |
| **AMD／Intel** | 暂无本项目确认可替换 NVIDIA NR DLL 的方案。 |

[openNR](https://github.com/clshortfuse/openNR) 为 RTX 20／30／40 提供兼容代码，是使用自备 NVIDIA DLL 的**源码构建工具**，不分发 NVIDIA DLL；[RTX 30 优化项目](https://github.com/lmxxf/DLSS5-RTX-3080-laptop)目前仅针对 **Preset 2／Small**，不能据此推断完整 A/B、多 Pass、FG 或 Vulkan 支持，其整合包也并非 Nexus 安装包。

只要社区 Runtime 保持 Nexus 所需的 NGX 接口和行为兼容，原则上可沿用现有插件主体；实际仍须确认模型、处理位置和功能组合。上游架构代码与系列标签不是全型号、全游戏验证。本项目已有[限定范围的运行与自动化验证](docs/USER_GUIDE.md#zh-paths)，尚未完成 RTX 20／30／40／50 全系列兼容矩阵；openNR 也未声明其 CUDA／Vulkan 后端兼容。

#### 图形 API 与功能组合

| 使用情况 | 选择时需要了解 |
| --- | --- |
| **DX12／DX11 Bridge** | 提供 Render／Upscaled 及兼容的 Present 路径；逐层阶段与工作分辨率的可选组合见[叠层指南](docs/USER_GUIDE.md#zh-multipass)。 |
| **Vulkan** | DLSS 输出的 Upscaled 路径使用完整输出尺寸；兼容的 Vulkan 窗口也支持完整尺寸的 Present。 |
| **DLSS Ray Reconstruction** | 选择 Render 时，NR 在 Upscaled 位置处理 RR 输出。 |
| **Present** | 处理的画面包含游戏 HUD；菜单和地图也可能受到 NR 影响。 |
| **A/B 模型** | B 需要精确识别的 **310.9.16.0** Runtime；不兼容运行时上的已保存 B 选择会回退 A，原选择保留。 |

- 独立工作分辨率仅支持部分 DX11／DX12 组合；同阶段三层以上仍需相同工作尺寸。设置前参阅[叠层指南](docs/USER_GUIDE.md#zh-multipass)。
- 语言显示依赖 ReShade 已加载的字体；缺字处理见[高级设置](docs/USER_GUIDE.md#zh-advanced)。

- 兼容的无 DLSS 游戏可在 Present NR 使用估算或中性的深度和运动数据；两层不同尺寸需确认 FG 关闭。原生 Pre-FG 两层异尺寸暂不支持，Upscaled → Present 默认关闭，属于受限实验。见[完整兼容表](docs/USER_GUIDE.md#zh-paths)。

各版本变化见 [Release Notes](https://github.com/williamstosh/RenoDX-DLSSNR-Nexus/releases)。

<a id="zh-feedback"></a>
### 问题反馈

[反馈问题](https://github.com/williamstosh/RenoDX-DLSSNR-Nexus/issues)时，请提供游戏／API、显卡／驱动、
插件与 Runtime 版本、处理位置、模型／层数、FG 配置、SDR/HDR 模式及复现步骤。

**我遇到了问题...** 可预览诊断并保存本地 ZIP，截图默认排除。文本／JSON 会自动脱敏；
分享前仍请检查附件中的私人路径、密钥和图像个人信息。诊断包为可选项，本地保存不会上传。

**Upload & copy link** 经单独同意后向第三方上传，持有链接者均可下载。
**准备 GitHub Issue** 打开浏览器草稿，由你检查并提交；附带摘要或报告链接分别征求同意。
详见[诊断与报告](docs/USER_GUIDE.md#zh-diagnostics)。

<a id="zh-build"></a>
### 开发者构建

开发者需准备 Windows x64、Git、PowerShell 7、Visual Studio 2022 C++ 工具
（**含 CMake**）、**MSVC 14.44** 和 **Windows SDK 10.0.26100.0**。
着色器工具链需要该 SDK 的 FXC、DXC 1.9.2602 或更新版本，以及 Slang 2026.14.1
或更新版本。下列初始化命令获取固定版本的 DXC／Slang 并复制 SDK 的 FXC；
下载地址及 SHA-256 固定于 [host/tools.lock.json](host/tools.lock.json)。

```powershell
git clone --branch dev https://github.com/williamstosh/RenoDX-DLSSNR-Nexus.git
cd RenoDX-DLSSNR-Nexus
pwsh ./tools/setup-build-tools.ps1
pwsh ./tools/setup-host.ps1
pwsh ./tools/setup-vulkan-headers.ps1
pwsh ./tools/setup-temporal.ps1
pwsh ./tools/build.ps1 -ToolRoot .local/shader-tools -Configuration Release
```

开发分支在 D 盘目录准备时域依赖。[host/temporal-lock.json](host/temporal-lock.json) 固定帧生成、估算和深度模型版本。
当前源码的产物为 **`build/Release/renodx-dlss5.addon64`**，配套 DLL 和资源位于 **`build/Release/NR-Nexus/`**。

面向 NVIDIA RTX 的 XeSS-FG 实验功能包括 Tensor Core 加速和 Streamline 排帧。两项默认关闭，所需组件已随 Windows 主包提供。下列步骤用于本地构建。普通 XeSS-FG 使用随包的 Intel 运行库，两者都不需要。在相应版本的源码目录按所需功能准备。Tensor 脚本从项目 CUDA 源码在本地编译 `xefg_cuda_layers.fatbin`。Streamline 脚本从 **NVIDIA Streamline SDK 2.14.16** 提取运行库（含 DLSS-G 和 Reflex）并保留许可文件。若已有官方 Streamline ZIP，可用 `-Archive <路径>` 指定。

```powershell
pwsh ./tools/setup-xefg-tensor.ps1
pwsh ./tools/setup-xefg-streamline.ps1
pwsh ./tools/stage-xefg-options.ps1 -Tensor -Streamline
pwsh ./tools/stage-xefg-options.ps1 -Tensor -Streamline -VerifyOnly
```

只使用一个组件时，运行对应的准备脚本，并在后两条命令里只保留对应的功能开关。省略开关会保留上次已放入的文件。如准备或部署时提示文件冲突，请先备份并移走报错的旧文件，再重新执行。当前源码会将组件放在 `NR-Nexus/xefg_cuda_layers.fatbin` 和 `NR-Nexus/streamline/`。从当前源码制作 Windows ZIP 时，打包脚本直接读取准备脚本核验过的两项组件，无需先手动放入构建目录。

首次本地打包 Windows x64 安装 ZIP 时，除上述 SDK 外还需 x64 CPython **3.12.14** 和 MSVC **14.44.35207**。将该版本的 Python 加入 `PATH`，先从源码构建并暂存锁定的完整 Add-on ReShade，再打包。已有相同的 NR 源归档时，可用 `-DlssNrArchivePath` 指定，无需重下。

下面的示例与按 Tag 构建时使用同一个可选 NVIDIA VFX wheel，同时打包 NVIDIA VFG 和 VSR。打包脚本按 [host/nvidia-vfg-lock.json](host/nvidia-vfg-lock.json) 核对 wheel 的 SHA-256。若无需这两个组件，可省略 wheel 下载步骤和 `-NvidiaVfgWheelPath` 参数。

```powershell
pwsh ./tools/setup-bundled-reshade.ps1 -PythonExe (Get-Command python.exe).Source
$nrArchive = 'tmp/release-package/dlssnr-runtime.zip'
if (-not (Test-Path -LiteralPath $nrArchive)) {
    New-Item -ItemType Directory -Path (Split-Path -Parent $nrArchive) -Force | Out-Null
    $nr = (Get-Content -Raw host/dlssnr-runtime-lock.json | ConvertFrom-Json).archive
    Invoke-WebRequest -Uri $nr.url -OutFile $nrArchive
}
$wheel = (Get-Content -Raw host/nvidia-vfg-lock.json | ConvertFrom-Json).wheel
$wheelPath = Join-Path (Split-Path -Parent $nrArchive) $wheel.filename
if (-not (Test-Path -LiteralPath $wheelPath)) {
    Invoke-WebRequest -Uri $wheel.url -OutFile $wheelPath
}
pwsh ./tools/package.ps1 -DlssNrArchivePath $nrArchive -NvidiaVfgWheelPath $wheelPath
```

只在本地编译时无需 wheel。如要直接在构建目录部署 VSR，请从上述 wheel 中将 `nvvfx/libs/nvngx_vsr.dll` 按原有子目录解压到 `.local/temporal/nvidia-vfx-python-<wheel.version>/`，再按前文命令运行 `tools/build.ps1`。脚本核对 DLL 的 SHA-256 后，将它放入 `build/Release/NR-Nexus/`。

准备命令将产物放在 `.local/reshade-package/stage`。ReShade 锁定输入相同时，后续打包可复用该目录。锁定输入变化时，可用 `-WorkDirectory` 指定新目录运行准备命令，再通过 `-ReShadePackageDirectory` 将其 `stage` 子目录传给 `tools/package.ps1`。测试时保持包内伴随文件布局。包内含 FG 组件。DA2 仅保留源码供研究，可用 `tools/setup-temporal.ps1 -IncludeDa2ResearchInputs` 准备独立锁定的测试输入。

软件回归入口为 `pwsh ./tools/run-tests.ps1 -Suite all -SoftwareOnly`。
Vulkan 测试会在 `.local/` 准备固定且校验 SHA-256 的公开头文件；`SoftwareOnly`
只编译该原生 GPU 用例，省略此开关才能运行。软件测试不需要 NGX SDK 库，
显式原生 NGX 用例才需要指定 SDK 库及 Runtime。D3D11 最终 Present 画面回归用例
`dx11-present-native` 需显式选择，并指定 `-NativeReShadeHostPath`、
`-NativeNgxSdkLibraryDirectory`、`-NativeNgxRuntimePath` 和 `-NativeNgxProjectIdPath`；
请使用项目内独立的 ReShade 完整 Add-on DLL，不直接使用游戏内安装文件。

开发时可用 `pwsh ./tools/preview-ui.ps1` 离屏查看生产菜单，Python 需 NumPy／Pillow
（可传 `-PythonExecutable <python.exe>`）。直接打开 `artifacts/ui-snapshots/latest/index.html`。
Quick／Full、指定场景及经检查的文档配图更新共用真实 ImGui 捕获，见[快照工作流](docs/UI_SNAPSHOTS.md)。

[host/lock.json](host/lock.json) 固定 RenoDX 宿主及依赖，
[host/renodx-compat.patch](host/renodx-compat.patch) 补齐所需宿主接口。
初始化获取这些公开源码，并将本仓库链接为 `src/addons/dlss5`；
任意上游检出不能直接替代兼容宿主。

构建只从本项目的 `shaders/` 发现着色器输入，新增 Shader 也应放在该目录。
`tmp/`、`build/` 和其他目录中的历史字节码不会参与插件着色器构建。
首次接管或更换输入根时会自动重建该目标的生成 Shader 缓存，同根重配保留增量产物。
完成构建后，可运行 `pwsh ./tests/run-shader-input-tests.ps1` 检查输入隔离、增量更新和旧缓存迁移；无需游戏或 NVIDIA Runtime。
若旧宿主在构建时提示 `CMakeLists.txt` 兼容输入不匹配，可从项目根目录补上新增的构建入口：

```powershell
git -C .local/renodx apply --include=CMakeLists.txt (Resolve-Path host/renodx-compat.patch)
```

自定义宿主位置时替换命令中的 `.local/renodx`；新初始化的宿主已包含该改动。

初始化仅创建新目录，拒绝覆盖。已初始化的检出复用现有宿主／工具，只需重新构建；
也可用 `-ToolRoot <shader-tool-directory>` 指定现有着色器工具。
自定义宿主位置时，向初始化传 `-HostRoot <new-directory>`，向构建传
`-RenodxRoot <same-directory>`。厂商 SDK／Runtime 仍适用各自许可，
Runtime DLL、模型和游戏资源另行获取。

<a id="自动构建与发布"></a>

#### 版本与发布

[version.h](version.h) 定义插件版本，Git Commit 标识源码。`dev.N` 和可选的 `rc.N` 为预发布版本；
安装以[最新正式版](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest)为准；较早正式版与预发布的功能变化统一查阅 [Release Notes](https://github.com/williamstosh/RenoDX-DLSSNR-Nexus/releases)。
[CI](.github/workflows/ci.yml) 在分支和 PR 上检查源码版本与改动格式，完整软件发布预检在本地完成。版本 Tag 触发[发布工作流](.github/workflows/release.yml)，核对同一完整源码树的分支检查后，按 Tag 干净构建，检查版本、开发诊断隔离、安装包及 DLL／ZIP SHA-256，再准备发布草稿。
解压 Windows 主包后，双击 `NR-Nexus-Guide·玩家指南.html`，即可离线阅读中英文 README 和玩家指南，配图已内嵌。在线对比和下载仍需联网。许可文件在 `licenses/`，版本记录在 `NR-Nexus/VERSION.txt`。

<a id="zh-sources"></a>
### 来源、致谢与许可证

NR Nexus 基于 [RenoDX](https://github.com/clshortfuse/renodx)、
Lecram [V8.5 RC10 公开插件源码](https://github.com/Yukikaze20170315/RenoDX-DLSS5-Generic/tree/v8.5dev)
及其贡献者的工作开发。
[导入源码提交](https://github.com/williamstosh/RenoDX-DLSS5-Generic/commit/9bb6c0fec57ecb28c77938f3feb8155433396d93)
及[历史 fork](https://github.com/williamstosh/RenoDX-DLSS5-Generic)保留为来源依据。Nexus 在此基础上继续开发逐层模型／外观／结果、跨阶段链、独立工作分辨率、方案管理与监视器等功能。

感谢 [GITC-Uplift](https://github.com/ghostinthecamera/GITC-Uplift) 作者
**Hussain Abdullah**，其公开的 DLSS NR 模型选择研究为 NR Nexus 的双模型实现提供了技术参考。
详细来源与参考范围见[第三方声明](THIRD_PARTY_NOTICES.md#gitc-uplift-research-and-local-validation-references)。

本项目是非官方独立项目，未获 NVIDIA、RenoDX 作者或 Lecram 背书。
原始 [MIT 许可](LICENSE)、版权及[第三方声明](THIRD_PARTY_NOTICES.md)保留原文；
MIT 许可不改变第三方 SDK、Runtime 或模型的许可条件。
