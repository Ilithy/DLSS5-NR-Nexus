# NR Nexus — User Guide / 玩家指南

[English](#english) · [简体中文](#简体中文) · [README](../README.md)

## English

Start with installation, profiles and picture comparisons, then combine up to four NR passes, independent sizes and result edits as needed. **Experimental** marks trial paths with special conditions. **Not supported yet** marks unavailable combinations. [Latest stable downloads and release details](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest)

Images are reviewed offscreen previews with example states and numbers. See each feature's text for supported paths and usage.

<a id="contents"></a>
### Contents

- [Install, upgrade and uninstall](#en-install) · [Quick start and common goals](#en-start) · [Estimated guides and independent FG](#en-estimated-guides-and-fg)
- [Quality](#en-quality) · [Multi-Pass and two-pass example](#en-multipass) · [Profiles](#en-presets) · [Diagnostics and monitor](#en-diagnostics) · [Advanced page](#en-advanced)
- [Parameter reference](#en-parameters)
- [Troubleshooting and reset](#en-status)
- [Advanced diagnostics and special compatibility](#en-compatibility)
- [中文目录](#zh-contents) · [Back to README](../README.md)

<a id="en-install"></a>
### Install, upgrade and uninstall

Use Windows x64 and check the [GPU and driver requirements](../README.md#en-gpu). The main ZIP includes NR Nexus and a full Add-on build of ReShade 6.9.1 compiled from upstream source. The startup banner may show `UNOFFICIAL` for that build. Use full Add-on ReShade only in single-player environments that permit modifications.

#### Install ReShade and NR Nexus

**NR Nexus Manager (development builds only).** Extract the full ZIP and open `NR-Nexus-Manager.exe`. The published v1.8.0 ZIP does not include the Manager.

- **Choose the game.** The library and local version list work offline. For Steam games, **Steam launch options…** shows the library folder and the Windows entries declared by the publisher. An entry may be a launcher, not the game itself. Viewing or selecting it does not start the game or select an installation target. If the Manager cannot identify a supported game mode, select the actual game executable yourself.
- **Review ReShade and the destination.** A verified compatible Full Add-on host can be reused offline. If it is missing, the Manager offers the matching official Full Add-on Setup. It checks the pinned SHA-256 and Windows Authenticode trust before opening that file; if Windows does not trust it, stop and leave Windows protections in place. The official installer manages its own game files and any shared Vulkan layer. When it finishes, return to the Manager to recheck the host before confirming Nexus installation. Existing OptiScaler or other loaders keep their names and locations. If a compatible host cannot be verified alongside them, or the target needs administrator permission, the Manager stops without changing those files. First-time Vulkan setup on a clean Windows system and a conflict-free DirectX install through to in-game loading still await end-to-end verification.
- **Upgrade or remove Nexus.** For recognized older files, review the explicit backup-and-upgrade prompt. Uninstalling from the Manager restores original files that have not since been edited and removes its own unchanged additions; it leaves existing ReShade and player edits in place. A backup needed to recover an original is retained. Launch the game normally to confirm the add-on actually loads.
- **Compare versions.** **Versions** shows the Manager’s package version separately from each registered game’s installed add-on. **Compare manual installation…** can check an add-on without a management record. If the record cannot be read, the Manager shows the reason; missing or conflicting add-on version data is shown as unknown. **Check latest release** fetches official release notes and compares all rows using the same release rules as the in-game update notice. It does not download or replace software. To update the Manager, open the official release page, download and extract a full ZIP that includes it, close the old Manager and open the new one. Game records are retained; changing the Manager alone does not upgrade any game.

1. Close the game, back up existing add-ons, ReShade settings and DLLs, and download the [latest stable Windows x64 main ZIP](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest#release-assets). Find the actual game EXE; it may be under `Binaries/Win64`.
2. **DX11 or DX12.** If you have no ReShade or other DXGI loader, place the bundled ReShade 6.9.1 full Add-on DLL (`dxgi.dll`) beside the game EXE. If you already use a ReShade version older than 6.9.1, back up and replace the ReShade DLL the game actually loads with the DLL from this ZIP, keeping the installed filename. Do not overwrite OptiScaler or another loader; update only the ReShade DLL in that chain. If your full Add-on ReShade is already 6.9.1 or newer, keep it. For **Vulkan (x64, new installation entry in development builds)**, extract the entire ZIP to a working directory and double-click `Vulkan/Install.cmd`. Select the actual Vulkan game EXE (for Baldur's Gate 3, `bg3.exe` rather than the launcher or DX11 EXE), review the proposed paths and confirm. The installer reuses a verified compatible ReShade layer and preserves existing settings. If a compatible layer is absent or needs repair, first run the [official ReShade full Add-on installer](https://reshade.me/), select the actual game EXE and Vulkan, and complete its setup. The official installer uses its own ReShade binary, not the source-built DLL supplied in this ZIP. Re-run the Nexus installation afterward. Nexus does not register, overwrite or unregister shared Vulkan layers. For files matching the published NR Nexus v0.9.0, v1.7.0 or v1.8.0 archives by relative path and SHA-256, review the listed replacements and type UPGRADE to confirm the upgrade. The installer keeps the original files for restoration on uninstall. Resolve any reported conflicts with other or unrecognized components yourself; the installer does not overwrite them automatically. Start the game as usual. Use `Vulkan/Uninstall.cmd` for the selected game's installation; borrowed ReShade hosts and user edits are preserved. Vulkan installation does not require copying or renaming the root `dxgi.dll`.
3. Copy the complete Nexus add-on together: `renodx-dlss5.addon64` and the whole `NR-Nexus/` folder go in ReShade’s active Add-on directory. It usually sits next to the game EXE; use `AddonPath` if configured. Keep the folder layout and bundled licenses, and leave the game’s own DLLs in place.
   - **Optional in development builds.** To [reorder Present NR](#en-present), the ZIP already places `NR Nexus.fx` in `reshade-shaders/Shaders/`. If **Settings → Effect search paths** does not include that folder (for example, a fresh DLL-only install may search only the game directory), move the file to a listed folder or use the Nexus installer. Keep only one copy in the search paths.
4. Open **Home → Add-ons → NR Nexus**. Turn on **Optical flow estimation** for missing motion, Nexus DLAA or frame generation that needs estimates. **Version & about/Diagnostics** lists the loaded version and runtime. **F11** shows active NR and FG status. [Quick start](#en-start)

For an offline copy, open `NR-Nexus-Guide·玩家指南.html` from the extracted ZIP.

If RHI manages the installation, use its controls for backup or restore and check the actual EXE and `AddonPath`. Remove duplicate NR add-ons from the active directory. [RHI guide](https://github.com/RankFTW/RHI/blob/main/docs/DETAILED_GUIDE.md)

#### Update and maintenance

- **Built-in update checks and downloads (v0.6.4 and later)**

  1. Open **Version & about** in NR Nexus. In the classic layout, it is at the bottom of the panel. In the modern layout, it is under **Advanced → Development & maintenance**. Check manually and view the current version, latest stable version, publication time (UTC) and a formatted preview of the release notes. You can also view the original Markdown or open the release page.
  2. Automatic checks are on by default at game startup. Startup checks are skipped for 24 hours after a successful check or 1 hour after a failed check. Turning the option off affects future automatic requests. You can still check manually.
  3. When an update is available, download the ZIP and follow its progress. The ZIP keeps its original release filename and goes into the folder the current Add-on is loaded from by default. You can choose another folder. An existing ZIP with the same name and size is reused. You can retry a failed download. If the game is forced to close, you can remove any leftover `.nr-nexus.part` files manually. After the download completes, follow the steps below to install the update manually.
- **Upgrade.** Exit the game and back up the current add-on, companion files and settings. Update `renodx-dlss5.addon64` and the complete companion folder from the same package together. Preserve the existing game SR DLL, configuration and licenses. Keep the NVIDIA NR runtime and follow step 5 if Unified DLSS SR or Nexus DLAA needs the bundled SR DLL. Check beside the EXE, in custom `AddonPath` locations and in other tools' managed folders to avoid loading two versions. Restart and verify the loaded add-on and runtime versions.
- **Uninstall/restore:** Close the game and remove only the NR Nexus Add-on you installed. Back up or retain the independent library and per-game profiles; see [storage locations](#en-profile-details). Remove the runtime only if you added it and no other component needs it. Restore replaced files from backup; use the corresponding restore/uninstall controls for RHI-managed files. For rollback, restore matching Add-on and configuration backups, leaving other mods' files intact.

![Built-in update checks and downloads](images/ui/updates.webp)

*Example interface from 0.7.0-dev.1. The remote version, folders and release notes are demonstration data. The current download folder and the completed file's folder can be opened separately.*

<a id="en-start"></a>
### Quick start

1. Open ReShade, select **NR Nexus → Quality** and enable **Neural Rendering**. **F6** toggles NR for comparison.
2. A compatible fresh empty configuration attempts to start with **Balanced: Present, B, one pass at 67%**; existing settings are retained. Check the selected profile and actual parameters, then compare the picture. For manual troubleshooting, save your current setup and use **one pass, Auto and Upscaled**, keeping look and advanced compatibility defaults. This troubleshooting route requires compatible DLSS SR or DLAA output.
3. Return to gameplay and read the top status. If waiting, runtime or resource issues appear, click through to **Diagnostics** and follow the reason.
4. Compare the same scene stationary and moving. **Model styling** changes generation; **Adjust NR's look** controls its resulting light, colour and detail.
5. Save favourite settings to a **custom profile**; use **F11** for watching NR GPU cost while playing.

The modern layout has **Quality**, **Multi-Pass**, **Frame generation**, **Diagnostics** and **Advanced**. In the classic layout, look for the same-named sections. **Manage profiles** opens a separate window from Quality. Expand all/Collapse all affects the current page or pass's advanced groups. Ordinary edits save automatically. Let the picture settle after changing models, pass count, location or size.

<a id="en-scenarios"></a>
#### Start with your goal

| Goal | Where to start |
| --- | --- |
| Combine independent looks | Follow the [two-pass example](#en-two-pass-example) for models, looks and results. |
| Reduce NR cost | Reduce passes, then compare [working resolution](#en-resolution); use [GPU A/B](#en-gpu-ab). |
| Keep and switch favourites | Create a [custom profile](#en-presets), then export files or copy share text. |
| Replace FSR/XeSS with DLSS, or adjust native DLSS | [Set up Unified DLSS SR](#en-unified-sr). |
| Upscale a game without a built-in upscaler or reduce blur at the same resolution | [Set up NVIDIA RTX VSR](#en-video-sr). |
| Add FG to a game without active FG | [Turn on independent frame generation](#en-estimated-guides-and-fg). |
| Smooth edges at the current output resolution | [Use Nexus DLAA](#en-estimated-guides-and-fg). |
| Use the game's own FG or another FG tool | Keep its settings; check the NR route and FG status in [Diagnostics](#en-diagnostics). |
| Use NR when the game provides no usable motion or depth | [Set Present depth and motion to Optional](#en-estimated-guides-and-fg). |
| Fix darkening, colour or halos | Tune Darken, Colour, limits or halo suppression in [result edits](#en-results). |
| Start again | [Restore defaults](#en-reset), then enable the effects you want individually. |

<a id="en-unified-sr"></a>
#### Replace FSR or XeSS with DLSS, or adjust native DLSS

**Off by default.** Follow the [installation instructions for your version](#en-install). In **Quality → Processing & compatibility**, enable **Unified DLSS SR**. Leave FSR or XeSS selected in the game. On supported paths, DLSS performs the upscaling and writes the image the game reads next. Native DLSS uses the same settings on the game's existing call. NR can stay off.

- **DLSS SR preset** chooses a model hint. **Auto** keeps the original choice. Pick **J**, **K**, **L** or **M** to request a specific preset.
- **Last DLSS SR call** shows the source and actual input and output sizes. **At creation** shows the preset and mode sent to DLSS. For pending changes, reselect the upscaler in the game or restart the game.
- Check **NGX preset report** for the preset NGX reported when it created this DLSS feature. **Driver override** applies to the game process. For example, you might request K and see the driver apply M. If the preset is unconfirmed, some games include `[SuperSampling] Override Reported: ModelPreset` in their own log. Values 10–13 correspond to J–M. `Applied: Yes` means the override took effect.

![Per-mode render ratio and DLSS preset feedback](images/ui/dlss-sr.webp)

**Set a render ratio**

1. Leave **Unified ratio** off to adjust one mode. Under **Game mode to edit**, choose the mode selected in the game, for example **Balanced**. The selector only chooses which saved ratio to edit.
2. Set **Render ratio (Balanced)** to **66.67%**. At 3840×2160 this requests about 2560×1440 instead of the 1920×1080 you get at 50%. The percentage applies to each dimension. Pick **Game default** to clear this mode, or set a **Custom ratio** from 33.33% to 100%. The DLSS model preset is independent.
3. To share one value across supported modes, turn on **Unified ratio** and set **Global render ratio**. Turn it off to restore your individual ratios. Upgrading from an older build keeps your former mode as the editing selection. Set a ratio to start overriding sizes.
4. Reselect upscaling in the game or restart it so the game asks for sizes again. Check **Last DLSS SR call** for the actual input and output. **Game mode in use** appears when the game identifies a mode at initialization. A game can choose a different mode if two recommendations coincide. When replacing XeSS or FSR, **At creation** can show a different DLSS mode because Nexus matches it to the actual input size.

The game decides how to use a recommendation. Nexus keeps the SDK’s dynamic resolution limits, including when you use one ratio for all modes. An out-of-range request keeps the original size. Some games cache sizes or use their own scale. When the actual input differs from a known target, **Target render size** shows the requested size. **Last size query** can also show the original and returned recommendation for that mode and output.

- **DLSS SR version** identifies the runtime used by the last successful super resolution call. For FSR/XeSS replacement and optical flow DLAA, Nexus looks in `NR-Nexus/` first when starting its own NGX session. A game that has already initialized NGX can keep its runtime. The NVIDIA driver may prioritize an over-the-air (OTA) update. **Not reported** means Nexus could not confirm the active version.

**FSR 2 compatibility.** Nexus supports recognized public DX11 and DX12 interfaces for standalone FSR 2.0, 2.1 and 2.2. Starting with v1.4.1, the Unreal Engine-specific DX11 path is retired. For DLSS replacement in **The Bridge Curse: Road to Salvation**, use DX12.

**What games actually rendered.** The output stayed at 3840×2160. The DX12 checks below used the new ratio controls. Earlier checks on Vulkan and DX11 show how those games handled size recommendations.

| Game and API | What changed with Unified DLSS SR |
| --- | --- |
| **The Witcher 3**, DX12 | With XeSS Balanced selected, changing only Balanced to 66.67% raised the DLSS input from 1920×1080 to 2560×1440. Native DLSS Balanced used 1920×1080 at 50% and 2560×1440 with a unified 66.67% ratio. |
| **The Bridge Curse**, DX12 | Setting just the FSR 2 Quality ratio to 50% changed input from 2560×1440 to 1920×1080. DLSS, NR and independent XeSS-FG ran together. |
| **Baldur’s Gate 3**, Vulkan | Performance changed native DLSS input from 2560×1440 to 1920×1080. With XeSS selected, DLSS took over but the game kept rendering at 1280×720 even with Quality requested. |
| **Luto**, DX12 | In the title scene, native DLSS used 2562×1441 by default. Setting Quality to 50% or 75% gave 1920×1080 or 2880×1620. With FidelityFX Upscale selected, DLSS took over but the game kept rendering at 2560×1440 after receiving the 50% recommendation. |
| **Stray** with Luma, DX11 | DLSS replaced the FSR 3.1.2 upscaler. Both this path and native DLSS used a full 4K input with Performance requested. |

Nexus recognizes specific FSR 3.1.2 and 3.1.4 SDK interfaces on DX11. Vulkan FidelityFX Upscale and standalone FSR 2 still need in-game checks. DX11 XeSS replacement is unavailable.

At startup, with unsupported variants or when required inputs such as depth are missing, the game can keep its original upscaler. Ray Reconstruction and frame generation have separate controls.

<a id="en-video-sr"></a>
#### Upscale the finished game image or reduce blur with RTX VSR

**Off by default.** The official main ZIP includes NVIDIA RTX Video Super Resolution (VSR). On a compatible RTX GPU, you can use it with NR, DLSS SR, frame generation and optical flow estimation all off. It processes the finished frame, including text, menus and the game's HUD.

1. Open **Quality → Processing & compatibility → NVIDIA RTX VSR**.
2. Select **Fit window or screen** to enlarge the game image while preserving its aspect ratio. Both the width and height of the window or screen must exceed the game's output size. Otherwise VSR reduces blur at the original resolution. **Deblur only** always keeps that resolution.
3. For **1920×1080 → 3840×2160**, choose 1080p in the game and use a 4K window or screen. Restart the game after enabling VSR or changing output modes. Check **VSR output** for the actual dimensions. Some games still send 4K after you lower the internal render scale. In that case VSR processes **4K → 4K**.

**Vulkan windows (experimental).** If the game still sends 4K, try **Vulkan input scale** under **Fit window or screen**. The default **100%** keeps the game's choice. **50%** requests a 1080p frame for a 4K window. Restart and check the result. Also set the game to 1080p to reduce its rendering work. This setting affects the finished frame, so text and HUD elements can lose detail. Return to **100%** if the game ignores the size or menus stop lining up.

![Vulkan at 50% input scale with VSR upscaling from 1080p to 4K between two Present NR passes](images/ui/video-sr.webp)

You can adjust these controls while playing.

| Control | What to try |
| --- | --- |
| **VSR quality** | Start at the default **2**. Same-resolution 4K deblur has a high GPU cost. On RTX 5090 D, quality 2 / 50% development measurements were about 2.82 ms for 4K deblur versus 0.61 ms for 1080p-to-4K upscaling (different inputs, model time only). Try **1** or disable deblur if GPU headroom is limited. The four settings select standard levels 1–4 for upscaling and Deblur levels 12–15 at the same size. |
| **VSR strength** | Starts at **50%**. Raise it for sharper outlines or lower it if fine textures shimmer, text looks too sharp or film grain stands out. At **0%** the model still runs. To reduce GPU load, lower VSR quality. |
| **NR passes before VSR** | Set all NR passes to **Present**. The default **0** runs VSR first. With two passes, **1** runs NR → VSR → NR, and **2** runs VSR last. Values up to **4** are saved and capped at the current pass count. |

**VSR output** shows the passes that ran on either side of VSR. Hover over the result for the number of base frames accepted for this output. The count excludes generated frames and does not measure physical display refreshes. Switch VSR off to compare with ordinary scaling. Restart with VSR off to return to the game's original output path.

With NVIDIA frame generation on DX11 or DX12, you can keep the **F11** monitor and ReShade FPS counter visible. Check the active multiplier in **F11**. These overlays are processed with the game image, so small text may shimmer during camera movement.

In some exclusive fullscreen games, menu clicks can land away from the cursor after upscaling. Use the keyboard or a controller to navigate, or select **Deblur only** and restart to keep the original dimensions.

**Compatibility.** VSR uses DX11 Bridge, DX12 or Vulkan through DXGI. Game and frame generation combinations are still being tested. On Vulkan, the native AMD FSR frame generation path owns the output and cannot run VSR. If VSR stays unattached after a restart, try with frame generation off. Check the companion files if the component is unavailable. During warm-up or when VSR is busy, fails or cannot use the current format, Nexus tries ordinary scaling.

<a id="en-estimated-guides-and-fg"></a>
#### Estimate missing inputs or turn on independent frame generation

Use [Optical flow estimation](#en-present) to supply missing motion or run Nexus DLAA. It starts off when your configuration has no saved choice.

- **Estimate inputs for NR.** In **NR Nexus → Quality → Processing & compatibility**, select **Present** as the NR processing location, and set **Depth and motion → Optional** (the default). This helps games without native upscaling use Present NR. On compatible DX11 Bridge, DX12 and Vulkan paths, Nexus prefers matching game data and can fill in missing motion and depth separately. See [Location and Present](#en-present) for the depth options. In **Diagnostics → Resources & compatibility → Depth and motion**, check how often the game data, neutral inputs and estimates were used.
- **Turn on independent frame generation.** Open **NR Nexus → Frame generation** and enable **Independent frame generation**. Choose AMD FSR or, on eligible DX11 Bridge and DX12 windows, Intel XeSS-FG or [NVIDIA VFG](#en-nvidia-vfg). VFG can run with optical flow estimation off. New profiles select **NVIDIA DLSS MFG** with the **XeSS-FG** model on compatible DX11 Bridge, DX12 and Vulkan windows. If this engine is unavailable, choose an engine supported by your system, such as AMD FSR on Vulkan. Restart after enabling it for a window created without it or switching engines. Then check **Current owner**, **Current window** and **FG engine → This window**. The feature starts off and can run with NR off. With the default Nexus FG input, existing game or external frame generation retains control. [Frame generation controls](#en-frame-generation)
- **Smooth edges with Nexus DLAA.** Under **Quality → Processing & compatibility**, turn on **DLAA (Estimated Motion)** for a compatible game after disabling other temporal upscaling and DLAA. Nexus DLAA starts off and uses the current output resolution. It can run with NR and independent FG off. Use the bundled DLSS SR DLL described under [installation](#en-install).

### Everyday controls

<a id="en-quality"></a>
#### Quality: model, location and look

![Quality page: core quality and processing](images/ui/quality.webp)

*Interface example; see [adaptive resolution](#en-resolution) and [x2 edit reuse](#en-edit-reuse).*

Compare off/on with **Neural Rendering/F6**. **Auto** is the base model default before applying a profile. Compatible runtime **310.9.16.0** supports **A (Legacy)/B (Small FP8)** for comparing appearance and cost.

The F6 toggle and six quick profiles stay at the top, followed by three always-visible sections. **Core quality** orders model, strength, working resolution/scale and upsampling, with current Pass 1 size evidence. **Processing & compatibility** contains **Hook point** (processing location), depth/motion and HUD options for Present, and collapsed low-frequency HDR options. The [Frame generation tab](#en-frame-generation) groups FG controls. **Appearance & result** keeps common model styling controls visible, with the four advanced result groups available to expand as needed.

Choose a location for your goal: **Upscaled**, after DLSS upscaling, is useful for initial look comparisons. **Render** runs before DLSS upscaling to compare smaller inputs; **Present** processes the finished game frame at presentation. With Ray Reconstruction, Render uses the compatible Upscaled route. Present defaults to Keep the HUD; compare UI correction or Upscaled if HUD elements still change.

**Style, Local tone, Model structure and Character/skin** shape generation; **Adjust NR's look** shapes its result. Use both together. See [parameter reference](#en-parameters) for defaults.

<a id="en-frame-generation"></a>
#### Frame generation: inspect the selected engine and the current window

Use **Frame generation** as its own tab. It separates saved settings from the engine actually attached to this window. Changing the attached engine, or enabling frame generation for a window that was created without it, requires a game restart. The warning stays on the relevant control until the setting is reverted or the new window adopts it. If a game or OptiScaler already owns presentation, **Provide inputs to external FG** controls only Nexus’s contribution on a supported route. **External frame input submitted** confirms the handoff, while the external generator’s use of the input and actual display remain unconfirmed.

**Driver G-SYNC, Driver V-Sync and Driver FPS limit .** On NVIDIA hardware, these controls are available for every frame generation engine and change the current game’s NVIDIA driver profile, leaving global driver settings unchanged. If the profile contains multiple executables, those executables share these settings. G-SYNC offers Enabled and Disabled. Enabled lets the game use G-SYNC when it is enabled for your display; it does not enable G-SYNC system-wide. V-Sync offers Global, App controlled, Force off, Force on and Fast Sync. The driver FPS limit offers Global, Off, VRR cap and Custom (20–1000 FPS). Global removes the game-specific override and restores the driver's default, normally inherited from the global setting unless NVIDIA has predefined a value for this game. For DLSS MFG, try enabling G-SYNC on a compatible display and driver V-Sync, then set a suitable driver FPS limit for your display. Restart the game if the new settings have not taken effect. The separate Nexus FPS limits for standalone XeSS-FG and standalone VFG remain unchanged.

**Menus and pre-rendered cutscenes.** Nexus independent frame generation can also work in these scenes when estimated optical flow can use the frames the game presents. This was observed in Mafia: Definitive Edition. Press **F11** to check whether frame generation is active in your scene.

**Checking HDR brightness (development builds).** Put Lilium HDR Analysis after [Present NR](#en-present) and your brightness and black-level adjustments to measure their combined result. To inspect the input to NR, put the meter immediately above **NR Nexus**. NR can then process the meter text too. The reading describes the image at that point in the effects list, before later overlays or generated frames.

New profiles select **NVIDIA DLSS MFG** with the **XeSS-FG** model. Existing saved choices stay in effect. Choose another supported engine if DLSS MFG is unavailable; on Vulkan, the alternative is **AMD FSR**, which needs optical flow estimation. The **DLSS-G** and **XeSS-FG** models in NVIDIA DLSS MFG can use matching motion and depth from the game’s upscaler or let Nexus estimate them when needed. Independent frame generation starts off.

**NVIDIA DLSS MFG.** Select it under **FG engine**, then choose **DLSS-G** or **XeSS-FG** as the model. Both models support 2×–6× where the GPU, driver and DLSS-G runtime allow it; the default is 3× (two extra frames per rendered frame). Restart after selecting the engine or model. Once the output is active, compatible DX11 Bridge, DX12 and Vulkan paths can change **FG multiplier** during play. DX11 Bridge and Vulkan use **Nexus FG**; DX12 also supports the game inputs below. **This window** shows the last confirmed model and rate. It may show a pending change or briefly display only base frames during the switch.

**NVIDIA VFG with Streamline.** This model supports compatible DX11 Bridge, DX12 and Vulkan paths with **Nexus FG**. Turn off the game’s frame generation. Choose **Nexus FG** for **FG input**, **NVIDIA DLSS MFG** for **FG engine** and **NVIDIA VFG** for **NVIDIA DLSS MFG model**. Enable frame generation and restart. Once active, you can manually change **FG multiplier** during play within the supported range (2×–6×).

VFG uses only two consecutive color frames. You can leave optical flow and depth estimation off. For Streamline pacing, Nexus tags two fixed 1×1 placeholder textures for motion and depth. **NVIDIA VFG model** sets the quality for both this mode and the [standalone NVIDIA VFG engine](#en-nvidia-vfg). Choose the standalone engine for dynamic multipliers, scRGB HDR, Nexus pacing or NVIDIA driver pacing.

If the driver caps total output at 116 FPS and you reach that cap at a full 3×, the game renders about 39 FPS (116 ÷ 3). If controls feel sluggish, try 2× in the same scene and compare responsiveness.

**NVIDIA Reflex and input latency.** With **Nexus FG** and the bundled Streamline output, Nexus can use Reflex even in games without a built-in Reflex option. When a game polls Windows input on a separate thread, Nexus can automatically move that poll later while rendering is already waiting. Standalone NVIDIA VFG can also use its existing frame pacing wait for this adjustment. When the game controls Streamline output, it keeps its own Reflex timing. When Nexus takes over output, it handles the wait and keeps the game's latency probes separate from its own. Avoid enabling a second Reflex injector or stacking FPS limits.

In compatible games, the NVIDIA **Alt+R** overlay and FrameView can show an estimate of PC latency. Nexus can use a few separate camera movements to refine which frame picked up the input. Depending on the model and the data available, Nexus checks motion vectors or compares a small area in consecutive game frames. The reading can rise by one base frame as the estimate settles, even when the camera responds faster. Generated frames can appear before the corresponding game frame. When both the game and Nexus report latency, the tools can mix their samples. A missing reading or 0 ms means the tool has no usable sample. Compare camera response in the same scene at the same base and output frame rates.

**Recommended starting settings**

On a G-SYNC display, turn on G-SYNC and V-Sync in the NVIDIA driver. Set a frame cap slightly below the display refresh rate: try 116 FPS at 120 Hz. Use one frame limiter. The Nexus **Frame generation** tab can override these driver settings for the current game.

1. **No built-in upscaling.** For a DX11 game, first check the [official Luma game list](https://github.com/Filoppi/Luma-Framework/wiki/Mods-List). If a compatible Luma mod gives that game DLSS, enable it and try the next setup. Otherwise, in **Quality**, enable **NVIDIA optical flow estimation** and turn on NR with **Hook point** set to **Present**. Use **NVIDIA RTX VSR** to upscale a lower-resolution game image; enable **Deblur only** selectively because 4K deblur is GPU-intensive. In **Frame generation**, set **FG input** to **Nexus FG**, set **FG engine** to **NVIDIA DLSS MFG**, and choose **NVIDIA VFG** as the model. Optical flow is for NR here, not for VFG.
2. **Upscaling, but no built-in frame generation.** If the game uses a supported FSR or XeSS mode, leave it selected in the game and enable **DLSS Super Resolution** in Nexus. If the game already runs DLSS, keep it. In **Quality**, turn on NR and set **Hook point** to **Present**. In **Frame generation**, select **Nexus FG** for **FG input**, **NVIDIA DLSS MFG** for **FG engine**, and **XeSS-FG** for the model.
3. **Compatible built-in frame generation (DX12).** Enable frame generation in the game. In Nexus, turn on NR and set **Hook point** to **Present**. In **Frame generation**, pick the matching game option under **FG input** (for example, **DLSS-G**), set **FG engine** to **NVIDIA DLSS MFG**, and choose **XeSS-FG** as the model. Leave optical flow estimation off if the game provides the inputs.

Turn on **Frame generation** in Nexus, then restart after changing its input, engine, model or the VSR output mode. Check **This window** and **F11** to see what is active.

**Use a game's built-in frame generation with another engine (DX12).** **FG input** tells Nexus where to get motion and depth. **FG engine** chooses which engine creates the extra frames. Existing profiles use **Nexus FG**: leave the game's own frame generation off for this mode.

1. For native input, turn on the game's frame generation. In Nexus, choose **Intel XeSS-FG** or **NVIDIA DLSS MFG** (DLSS-G or XeSS-FG model) as the engine and select the matching input: **DLSS-G** (Streamline 2), **FSR FG** (FidelityFX API), **FSR 3.0 FG** (older SDK) or **XeSS-FG**. The list depends on the detected interface and selected engine.
2. Turn on **Frame generation**, set **FG multiplier** and restart to apply the selected engine and input. The two multipliers do not stack, and optical flow estimation is unnecessary for this input. With **NVIDIA DLSS MFG** and compatible **DLSS-G** input, either model can use the game's own Streamline output and retain game-controlled Reflex. The DLSS-G model keeps the game's original generation and lets Nexus control the multiplier; the XeSS-FG model uses Intel to generate the extra frames. With other supported inputs, NVIDIA DLSS MFG uses Nexus's bundled Streamline output. With **standalone Intel XeSS-FG** and DLSS-G input, the game keeps its Streamline session and Nexus uses another pacing mode.
3. Check **This window** for the input and engine in use. With no matching motion and depth after handover, Nexus shows base frames only. To switch back, choose **Nexus FG**, turn off the game's frame generation and restart.

All four game inputs have been tested with Intel XeSS-FG at 3× on DX12. DX11 and Vulkan accept only **Nexus FG** as input. AMD FSR and NVIDIA VFG engines also require **Nexus FG**.

For **DLSS-G → Intel XeSS-FG**, **Use XeLL instead of Reflex (experimental)** is off by default. To try it, enable the option and NVIDIA Reflex in the game, then restart. PC latency reporting still works. In the Witcher 3 comparison, XeLL did not reduce measured latency. XeLL doesn't use Reflex Boost, and games that set their own Reflex FPS cap keep the original Reflex wait.

**The Witcher 3.** If enabling the game's XeSS-FG leaves you with the original image and no extra frames, choose **XeSS-FG** as the input and **Intel XeSS-FG** as the engine in Nexus. Enable frame generation in Nexus and restart the game.

**Using the game’s motion and depth.** With estimation off, select Intel XeSS-FG or AMD FSR on DirectX and turn on **Independent frame generation**. A saved choice from an older build may need to be turned on again. Only frames with matching game motion and depth are eligible. Enable estimation if you want Nexus to fill gaps. On earlier releases, turn on estimation first for these engines. NVIDIA VFG uses two consecutive color frames and needs neither input.

On DX12, Nexus automatically matches the game’s motion and depth to the main view. If post-processing hides the connection, Nexus checks whether the scene images match. It can briefly reuse a recent match for the same source, rather than compare every frame. With estimation off, an unconfirmed match leaves you with the original game frame.

In **The Bridge Curse: Road to Salvation** on DX12, DLSS replaced FSR 2, NR used the game’s motion and depth, and independent Intel XeSS-FG (XeMFG) displayed generated frames using those inputs. Independent XeSS-FG also displayed generated frames using game motion and depth in **Sword and Fairy 7** on DX12 and **Stray** with Luma on DX11.

If extra frames are missing, check **This window** and **Motion vectors**. Use windowed or borderless mode for XeSS-FG. In exclusive fullscreen, Nexus keeps the base frames. Even with in-game FG off, a game plug-in may still control presentation. For example, The Witcher 3 can keep its DLSS-G plug-in attached. Leave only one frame generator in control.

**FG output FPS limit** sets one ceiling for base and generated frames together on independent AMD FSR, Intel XeSS-FG and NVIDIA VFG. At 4×, delivering 104 FPS takes 26 game frames per second. You can leave the game's limiter off. AMD FSR inserts at most one frame per base frame. Slow rendering or late generated frames can lower the displayed rate. Press Enter to save. Saving **0** clears the Nexus limit. Until you save a value, an older XeLL limit applies only to XeSS-FG. **Current output limit** shows which limiter is active when confirmed. The window’s measured FPS is shown separately.

**Frame pacing** controls who schedules Intel XeSS-FG output. The NVIDIA Control Panel’s **Max Frame Rate** applies separately through the game’s driver profile. At 2×, Nexus handles the frame queue. The separate experimental 2× timing switch keeps its saved value and applies after restarting the game.

At 3× and above in a compatible NVIDIA DX11 Bridge or DX12 window, **Prefer NVIDIA driver** tries driver pacing first. The Intel SDK can pace a batch the driver declines. If the SDK cannot resume direct presentation after a multiplier change, Nexus can receive and present its generated frames. Choose **Intel SDK** or **NVIDIA driver** to require that particular pacing path. If it is unavailable, the game continues with base frames. **Current pacing** shows who handled the latest confirmed interpolation on this output. Returning to 2× preserves your higher-multiplier preference.

You can also select **Nexus pacing** at 3× and above. Intel generates the interpolated frames, and Nexus schedules each one and the following game frame individually.

**FG multiplier** shows the choices for the selected engine. AMD FSR uses 2×, standalone Intel XeSS-FG uses 2×–6×, and NVIDIA VFG uses 2×–8×, subject to compatibility. NVIDIA DLSS MFG uses the range above. With standalone Intel XeSS-FG on DX11 Bridge or DX12, change the rate during play without changing input; Auto can also choose 5× or 6×. DX11 Bridge uses Nexus FG; DX12 also supports the four game inputs listed above. **This window** shows the last confirmed output; the game may briefly show only base frames or resume the earlier rate if the new rate is refused. Restart to change engines.

For **XeSS-FG**, set the frame rate limit in your graphics driver or RTSS to **3–4 FPS below your display’s refresh rate** and **enable VSync**. For a 120 Hz display, that is 116–117 FPS. Selecting **Prefer NVIDIA driver** or **NVIDIA driver** also allows driver pacing with in-game VSync on. F11 shows which provider handled the latest confirmed interpolation.

For the **standalone NVIDIA VFG engine**, turn off in-game VSync. With the default **Nexus pacing**, use Nexus’s **FG output FPS limit** instead of a driver or RTSS cap. If you enable **Prefer NVIDIA driver**, use NVIDIA Control Panel’s **Max Frame Rate** if you want a cap, and set the Nexus limit to 0. The Nexus limit counts base and generated frames together; 0 adds no Nexus cap.

In **F11**, the FG cell shows the XeSS-FG multiplier and its latest confirmed pacing owner. For VFG, it shows the mode once the current output has accepted a generated frame in that mode. **Pending confirmation** appears while a new mode is awaiting its first attributable submission.

**DX11 copy ordering (experimental)** is a separate switch, off by default. It changes when generated frames are copied for display. It applies with experimental pacing on DX11 Bridge at independent XeSS-FG 2×, with VSync and the legacy XeLL limit off. It can remove a long copy wait; pacing and camera response vary by game. Restart after changing it.

**XeSS-FG display queue priority** applies to independent XeSS-FG 2× with asynchronous presentation. **Normal priority** is the default. The choice is saved per game and applies after restart. If High is unavailable, Nexus tries Normal. Without a separate display queue, it uses the original XeSS-FG queue. High improved interval consistency in *The Bridge Curse: Road to Salvation* (DX11) and worsened it in *Stray* in testing.

The Intel engine needs compatible camera and motion inputs for the current game frame. When depth alone is missing, it uses a fixed depth plane. The game continues to show its base frames if another required input is unavailable. Opening Home or F11 is supported only when the window can also supply the separate host interface layer. Game compatibility and HDR interface output are still being validated.

**AMD FSR frame pacing** tunes the timing of Nexus’s own FSR output. Vulkan provides **Pacing safety margin** (default **0.1 ms**, range 0–1) and **Pacing variance factor** (default **0.1**, range 0–1). DX11 and DX12 also offer **Allow hybrid sleep** (off), **Hybrid spin** (2 timer units, range 0–10, used with hybrid sleep) and **Use fence event waits** (off). While FSR is running, changes wait until it stops. Turn it off and on, or restart the game if required for the window, then check **Applied to this window**.

**F11** labels its FPS readout by source. With Nexus in control, **Submitted FPS** counts base and generated frames accepted on the current presentation chain. A dash means the first sample is pending. Zero means a valid interval contained no new submissions. For external XeFG, such as OptiScaler, an available Intel report supplies the submitted rate. **Game FPS** uses the game's frame rate. For XeSS-FG display timing, see **Displayed frame intervals** below.

With independent XeSS-FG, **F11** and **Frame generation** show **Displayed frame intervals** when Windows provides enough feedback while the panel is open. P50 and P95 use adjacent display timestamps from base and generated frames.

If controls feel slow at a high multiplier, try a lower multiplier at the same FPS limit. This gives the game more opportunities to sample input if the GPU can render the extra base frames.

<a id="en-nvidia-vfg"></a>
##### NVIDIA VFG

The standalone NVIDIA VFG engine uses two consecutive color frames to generate intermediate frames in the original game window. It works with optical flow estimation turned off. On Windows x64, compatible DirectX 12 and DX11 Bridge windows use the same NVIDIA Ada or Blackwell GPU for rendering and presentation. Supported single-sample formats are 8-bit RGBA8 or BGRA8 for SDR, 10-bit RGB10A2 for SDR or HDR10, and FP16 scRGB for HDR.

1. [Install the main ZIP](#en-install) and keep `nvidia-vfg/nvvfx/libs` inside the matching companion folder beside the add-on. The runtime and model are included. VFG needs no separate SDK or manual path.
2. In **NR Nexus → Frame generation**, select **NVIDIA VFG** as the engine (`NRIndependentFGBackend=2`), enable **Independent frame generation**, and restart the game.
3. Choose **FG multiplier** (`NRIndependentVFGMultiplier`, default **2×**) and **NVIDIA VFG model** (`NRIndependentVFGModel`), with **Low (0)**, **Medium (1, default)** or **High (2)**. Initial runtime validation covers 2×–4×. Check **This window** for the active settings.

**Dynamic multiplier.** Select **Dynamic** in the VFG or XeSS-FG multiplier row. Each backend remembers its own maximum and fixed choice; neither automatically chooses below **2×**. Leave **Target output FPS** at **Auto** or enter a value. The target guides multiplier selection unless you turn on **Use target as Nexus cap**, which defaults to off for each backend. Auto links only to a verified output reference. If a driver limit is already configured or confirmed in use, Nexus does not add a linked limit. The original independent limit is saved and returns when you turn off linkage or select a fixed multiplier. Leave linkage off when limiting FPS in the driver or RTSS. **This window** shows the confirmed multiplier or reports when only game frames are being delivered. XeSS-FG uses its existing 2× route at 2× and the chosen high-multiplier pacing at higher settings. Select a fixed multiplier to exit.

**Frame pacing** defaults to **Nexus pacing**. At 3× and above, **Prefer NVIDIA driver** lets the driver handle pacing when available. At 2×, Nexus handles pacing without changing your preference for higher multipliers. NVIDIA VFG generates the frames with either option. When the driver accepts a group, it spaces its flips; Nexus keeps the selected output limit and falls back to Nexus pacing when needed. Check the **FG** row in the detailed F11 monitor for the latest confirmed pacing provider. This option does not set the NVIDIA Control Panel’s Max Frame Rate.

VFG interpolates HDR frames in 10-bit PQ. For scRGB, Nexus converts the inputs to PQ and converts the generated frames back to FP16 scRGB for presentation. The game's base frames retain their original HDR signal and continue to display if VFG components are missing or a frame cannot be generated. HDR10 interpolation has been observed in games on both DirectX 12 and DX11 Bridge. scRGB has been verified in a DirectX 12 test window.

At 4K with multiple NR passes, VFG can display more frames while reducing the game's base frame rate and making base frames reach the screen later. If motion looks uneven or controls feel slower, try a lower multiplier and compare it with independent frame generation off in the same scene.

**Advanced SDK override.** To use a separate SDK installation, set an absolute path to the SDK root or the directory containing `nvvfx`. Nexus checks the `NR_NEXUS_VFG_SDK_DIR` launch environment variable first, then `NRIndependentVFGSdkDirectory` under `[RenoDX.DLSS5]` in the game's `ReShade.ini`. With neither override set, it uses the bundled runtime.

<a id="en-multipass"></a>
#### Multi-Pass: combine up to four passes

![Full Multi-Pass page](images/ui/multipass.webp)

The **1–4** pass count includes Pass 1; each result feeds the next:

Input → Pass 1 model + result edits → Pass 2 model + result edits → … → Output

Click a node to edit it. Pass 1 shares Quality settings. Passes 2–4 can inherit the main model, while look and result settings independently inherit Pass 1, rather than the previous pass. Working resolution can inherit the base resolution; only Stage's **Same as previous** follows the previous pass. Use the same model with different looks, or different models with shared result edits. More passes add GPU work and accumulate colour/halo changes; start with two.

The Multi-Pass page separates the **Execution chain** overview from a prominent **Editing Pass N** heading, with **Run settings**, **Appearance & inheritance** and result groups. Nodes show the configured stage, resolved model and working-resolution scale. Actual working dimensions appear beside each pass's controls, or show Pending confirmation when current data is unavailable. **Expand all / Collapse all** affects advanced groups on the page or current pass; common settings stay visible, and each pass retains its own disclosure choices. Expand **Temporal stability** to adjust how NR smooths its changes, even while result adjustment is off.

<a id="en-two-pass-example"></a>
##### Example: Natural base plus Cinematic second pass

1. Save your current setup. Enable compatible game DLSS SR/DLAA, set Quality to **Upscaled** at **100%**, then use **two passes**. Set Pass 2 to **Same as previous** stage and inherit base resolution.
2. Select **Pass 1**, model **A**, **Natural**. Enable its **Adjust NR's look** and tune Highlights.
3. Select **Pass 2**, model **B**; disable **Same as pass 1** look and **inherit Pass 1 result settings**.
4. Choose **Cinematic**, enable this pass's **Adjust NR's look**, then tune detail or halo suppression. Both passes now have their own generated style and output edits.
5. Enable only the inheritance you want. For example, share the look while retaining Pass 2 result edits; **Inherit main model** controls the model separately.
6. Let the image settle. Compare F6 off/on and one/two passes, inspecting faces, foliage, bright edges and movement, then save a custom profile.

A/B requires 310.9.16.0; other compatible runtimes can use two passes of one model. Disabling inheritance reveals that pass's **saved independent values**, without copying current Pass 1 edits. Re-enabling inheritance or reducing passes retains those values.

##### Per-pass location

To process before and after upscaling, try **Render A → game DLSS SR/DLAA → Upscaled B** on supported DX11 Bridge/DX12 paths:

1. Enable compatible game DLSS SR/DLAA, set Quality's location to **Render** and use **two passes**.
2. Choose A for Pass 1, then **Upscaled** stage and model B for Pass 2. Set their looks and results as desired.
3. If other passes must change with your selection, review the full-chain preview before confirming. Cancel keeps the old chain; use the offered Undo after applying if needed.
4. Return to gameplay and confirm actual stages, sizes and status in Diagnostics before comparing with F6. This supported chain can work with native DLSS FG/MFG or XeFG, subject to current resources and routing.

Passes 2–4 offer **Same as previous/Render/Upscaled/Present**. Stages can only move forward; an ordered chain must still meet the [compatibility table](#en-paths), so it does not permit arbitrary three-stage combinations. Disabled passes retain their settings; if their stages conflict when re-enabled, review the necessary stage changes and confirm before applying.

<a id="en-resolution"></a>
##### Independent working resolution

Run a pass at a smaller size and reconstruct to output to trade detail against cost, keeping game DLSS resolution unchanged.

1. In **Quality** or **Pass 1**, set the base to 100/67/58/50%, or fine-tune with **33–100%**.
2. Select Pass 2–4 and choose **Fixed scale** and the desired scale under **Working resolution**; **Follow input** is also available. A Present pair also lets you click a matching scale button on Pass 2 to set fixed mode and scale together.
3. Compare **Pass 1 100% → Pass 2 67%** with both at 100%, holding models, looks and results constant.
4. Read actual size and diagnostic GPU cost; inspect edges, detail and motion.

Inherit base uses Quality/Pass 1, **not the previous pass's scale**. Follow input uses available guides, falling back to saved scale without them. Upsampling is shared. For two Present + FG passes at 67%, set the base scale to 67% and Pass 2 to inherit the base. If an older setup has Pass 2 fixed at 100%, after choosing the base scale or two passes, click **Let other passes inherit base resolution** in the confirmation dialog to apply the changes together. Cancel leaves settings unchanged; Undo/Redo reverses or reapplies the whole action. Alternatively, first set Pass 2 to inherit the base and then change the base scale; the saved independent scale is retained.

DX11/DX12 support separate sizes across Render/Upscaled and two different-sized passes within Render or Upscaled. Ordinary Present pairs with matching actual sizes (for example, both fixed at 50%) can be used with FG; different sizes require an explicit confirmed FG Off declaration, and unknown or enabled FG is rejected. Three or more in one stage require equal actual sizes. Pre-FG pairs with different sizes and Vulkan independent sizes are **not supported yet**; see [compatibility](#en-paths).

<a id="en-presets"></a>
#### Profiles: save, switch and share

Quality provides six per-game **Profile Slots**: three official and three custom, plus a shared **profile library**. Slots are saved per game for quick switching. The library is shared across games on this PC: save one or several carefully tuned configurations, then import and apply with one click in another game. It also supports backups and sharing.

| Goal | Action |
| --- | --- |
| Use a profile | Left-click a populated Slot to apply its managed NR settings. |
| Save current settings | Left-click an empty custom Slot and save current settings; later edits to that selected profile autosave. Watch save status. |
| Use official starting points | Choose Lite/Balanced/Max or copy an official profile while creating a custom Slot. |
| Name or replace custom content | Right-click to rename, copy an official template, import or clear; also available in Manage profiles. |
| Restore official settings | Right-click and confirm Restore official defaults; each official Slot stores separate personal changes. |
| Undo | Use the offered Undo profile operation; imports have separate Undo last import. |
| Manage more files | Open Manage profiles, search/select a file, then view, rename, copy or delete. |

Official starting points are **Lite: Render, B, one pass at 75%; Balanced: Present, B, one pass at 67%; Max: Present A → Present B, two passes at 100%**. Max uses **Cinematic** style on Pass 1 and the default style on Pass 2, with character masking enabled on both passes and skin values **0.80 / 0.50**. Tune them further to taste. Compatible new empty configurations can start with Balanced automatically; existing settings are retained.

**Save/export:** Select Save profile and enter a name; the default scope is Quality + Multi-Pass. Save profile to library writes locally; Copy share text copies it. For another file, expand Export file, choose a path and select Export profile file. Replacement requires confirmation. Direct Slot export uses its saved content, including official-Slot personal changes.

**Import/apply:** In another game, select a saved library configuration, click Preview selected preset, review the differences and click Confirm and apply preset. For external profiles, use Import profile to choose JSON or paste share text. Alternatively store in a custom Slot and select it later. Confirm replacements and full-backup scope.

![Save profile](images/ui/presets.webp)

*Offscreen production UI examples of profile saving and the F11 monitor. Enter a name to save, export or copy share text; monitor values are synthetic.*

Slot edits autosave; independent library files need explicit saving. Drag/resize the window; X or Esc while focused and not editing closes it. Session drafts remain; closing does not save or apply an import.

For garbled Chinese, use the **keyboard button** by the field title or right-click **Assisted input…**. Apply in the Windows editor, then save normally. The keyboard graphic in area instructions is illustrative. See [advanced reference](#en-profile-details) and [troubleshooting](#en-status) for file scope, save errors and missing glyphs.

<a id="en-diagnostics"></a>
#### Diagnostics and runtime monitor

Read NR status, reasons, dimensions, GPU cost and reporting here. Address status issues first, then compare performance; expand **Detailed diagnostics** for more.

##### F11 persistent performance HUD

- **F11** toggles it; rebind under **Advanced → Hotkeys & screenshots**. The monitor title shows the actual binding. It starts hidden on first use, then remembers this game's latest visibility choice across launches. **Advanced → Runtime monitor** controls whether it remains visible after closing the main menu.
- **F8** cycles Compact, Details, Compact + Trends and Details + Trends; it can also be rebound or unbound. Conflicts are reported without suppressing game or Steam input.
- It accepts no gameplay mouse/keyboard input. Press **Home** to open ReShade, then move, resize or lock position/size. Dragging saves a custom position.
- **Compact/Details** show NR state, GPU cost, FPS and FG status; Details adds pass costs and issues. Changing the view or trends fits content once. Manual resizing retains your size preference; **Fit to content** recalculates it on demand. The pass chain shows stage, configured model and actual size. Either view can show optional **Trends** for the last **10/30/60 seconds**; select FPS, frame interval (ms), NR GPU or individual pass GPU curves.
- Changing hook point, pass count, model or working ratio starts a new trend segment while retaining earlier valid history. Gaps remain empty and old GPU samples are never presented as current for the new configuration.
- The **Game FPS** number in F11 includes generated frames when Nexus owns the output or a current third-party XeFG count is available. Hover to see its source. The FPS trend still uses game **Present** cadence, not the SDK total. Frame-interval curves use actual callback intervals with ImGui cadence as a fallback. GPU curves use completed timing samples in **50 ms** buckets that preserve peaks and leave missing data empty.
- Under **Advanced → Runtime monitor**, set **background opacity from 0–100%, default 80%**. Only backgrounds fade; text and graphs stay clear. The monitor's **Position** menu shares nine anchors, custom placement, Fit to content and reset with Advanced; Advanced also offers horizontal/vertical offsets in UI pixels. Dragging switches back to a custom position.

Across stages, NR GPU shows a **reference sum** only when every stage group has recent valid samples with matching configuration, device, source, display conditions and queue. Each stage group's total span is counted once, including its shared work. This describes recent cost rather than same-frame end-to-end latency. Otherwise, read individual pass data; missing measurements and passes that did not run are shown separately.

F6 confirms the switch immediately; status then updates to checking, running, submitted to FG or a specific reason. Let gameplay run briefly for waiting/no-data states, then inspect the reason if persistent. With an unknown FG multiplier, read FG activity and NR route separately.

<a id="en-gpu-ab"></a>
##### GPU A/B: compare one pass's resolution cost

1. Keep scene, camera, models, passes, FG and game settings constant; let the picture settle.
2. Select **Capture baseline** in Diagnostics' **Manual GPU comparison** section and wait.
3. Change only one pass's size, such as Pass 2 100% → 67%, then let it settle.
4. Select **Capture comparison**, holding scene and settings constant.
5. Inspect that pass's and stage's cost change alongside picture quality. **Clear comparison** starts again.

**Negative B−A costs less GPU time; positive costs more.** Percentages are relative to baseline. Large variation or small differences yield no clear recommendation. Check detail, motion and overall FPS in gameplay. The tool displays comparisons without changing sizes, saving profiles or uploading.

Each collection has a short settling period and **10-second** limit. Check NR activity after a timeout. Raw timing details are in [advanced GPU diagnostics](#en-gpu-details).

##### Reports and privacy

Select **I encountered an issue…**, type and reproduction steps. Continue with text alone or generate diagnostics, preview files and save a local ZIP. Screenshots are excluded by default. Text preview shows **64 KiB**; open the staged file for full review. Exports are redacted; check personal information and image content before sharing.

Local saving, uploading to displayed temporary hosts, including public summary/link and preparing an Issue are separate choices. **Prepare GitHub Issue** opens a browser draft for your review/submission; no GitHub Token is stored. Anyone holding an upload link can download attachments. Deliberately saved ZIPs remain. Copy Markdown to a blank Issue if browser prefill fails.

<a id="en-advanced"></a>
#### Advanced: interface, keys and capture

Choose **15 languages** and seven themes—**Cyber Neon, Nexus Dark, Fluent Light, Midnight OLED, Neon Violet, Tactical Amber and Aurora Glass**—as well as keys and capture settings here. Themes affect the add-on interface only.

Settings are grouped into **Hotkeys & screenshots, Runtime monitor, Interface & notifications, Game fixes & compatibility, and Development & maintenance**. Monitor visibility and placement are under Runtime monitor; notification placement and preview are under Interface & notifications.

![Theme examples](images/ui/themes.webp)

*The image shows the base theme examples; use the in-app theme selector for the current theme list.*

**F5** captures NR off/on, normally under **DLSS5 Screenshots** in ReShade's base directory. Mixed-stage chains do not yet support same-frame final-image comparisons; use F6 or model buffers. See [capture reference](#en-capture).

With explicitly identified NR OFF/ON screenshots, the separate [in-game comparison tool](GAME_COMPARISONS.md#english) creates a labeled static image and a local interactive preview. It does not change the game or capture feature. Candidates require human review before publication.

Keep compatibility defaults for normal picture tuning. For specific HDR, depth, motion or Present issues, read [advanced compatibility](#en-compatibility).

<a id="en-parameters"></a>
### Parameter reference

The tables list individual setting defaults. Initial Balanced setup overrides model, location and scale with **B/Present/67%**; other profiles and existing settings may also override individual defaults. Model styling changes generation and resets history; result edits shape generated changes in real time.

#### NR strength and models

| Control | Default / options | What it does and when to use it |
| --- | --- | --- |
| Neural Rendering | On; Off / On | Turns NR on or off. Default toggle key: **F6**. Use this for an NR-off comparison; setting a strength to zero is a different operation. |
| Model strength | **1.00**, range **0–2** | Sent to the model before result adjustment. Changes reset NR history. For values above 1, compare the picture; response varies by model/runtime. |

| Choice | Resolution of the request |
| --- | --- |
| **Auto** (default) | On the exactly identified **DLSS NR 310.9.16.0** runtime, resolves to **B**. Other runtimes retain their compatible automatic/runtime default; Auto does not always mean A. |
| **A — Legacy** | Requests preset 1. Its detail, structure and colour may differ from B. |
| **B — Small FP8** | Requests preset 2, enabled only for the identified 310.9.16.0 runtime. Compare its appearance and measured GPU cost with A; neither model is best for all scenes. |

Selection is unavailable before runtime identification. Incompatible saved B falls back to A while retaining the choice. Legacy preset 3 is a Custom compatibility entry and resolves to A on the dual-model runtime.

<a id="en-region-mask"></a>
#### Region mask

Region mask lets you tune NR intensity, tone and structure separately, or gradually reduce NR in the distance to keep the original picture there. It is separate from Character mask, which identifies people. Find it at **Quality → Appearance & result → Model styling → Region mask**. Every pass on Multi-Pass has the same controls, after model appearance and before result adjustment. The switch applies to all passes; Pass 1 shares Quality's settings, while later passes can inherit or use independent values. Changes apply live without restarting the game; NR keeps running when the mask is off. A compatible NR runtime and processing path are required.

Current builds ignore the old diagnostic setting `NRControlMaskUseCoreContext=1` and fix existing processing history blocking NR when switching back to Upscaled or using stages per pass. There is no need to delete the key; update the addon and restart the game.

**Motion attenuation** is grouped alongside the depth controls inside Region mask settings, with no additional submenu. Enabling it reveals Motion fade start / end; turning it off hides those controls and preserves their values. It uses less NR in faster moving areas, including movement caused by turning the camera. It is off by default, with start / end at **16 / 160 pixels per frame**, measured at the pass's working reference size. Below the start, R is kept; at the end, R reaches 0. Raise the start to keep NR during small movements, or raise the end for a gentler transition. Adaptive sizing keeps each pass's manual upper limit as the motion reference. Adjust to the picture after changing manual working resolution or frame rate.

Motion and depth fades can run together; overlapping areas use the stronger fade. G, B, Character mask and Blend mode keep their own settings. Each pass can inherit Pass 1 or set its own motion switch and range. Turning motion attenuation off restores that pass's other region settings. If motion or depth input is unavailable, only that automatic rule is skipped. Selection follows motion vectors and includes both camera and object movement.

| Control | Default / options | What it does |
| --- | --- | --- |
| Mask mode | **Uniform control** | Uses the RGB settings across the picture. Full-frame mask fixes all three channels at 1. Depth fade gradually reduces red in the distance; G and B remain independently adjustable. |
| Blend mode | **Replace** / Average / Minimum / Maximum | Replace (0) uses the control mask instead of the automatic Character mask. Modes 1 / 2 / 3 combine the blue structure value with the Character mask by average / minimum / maximum. With Character mask off, these three modes usually look the same. Red intensity and green tone remain separate. |
| R / G / B | **1 / 1 / 1**, each **0–1** | R is red: how much of the NR result is used. G is green: scales the local tone input. B is blue: scales the structure input. G at 0 can retain style colour grading; B also depends on Character mask and blend mode. |
| Fade start / Fade end | Exact depth **0.999900 / 0.999950** | Keeps the selected NR intensity before the start, fades smoothly between start and end, and keeps the original picture beyond the end. A fixed 0–100 range scale makes depths close to 1 easier to adjust; this is not a distance percentage or metres. |

Start with **Far scenery**. If nearby ground loses NR, move Fade start right. Move Fade end right to widen the soft transition. Editing one endpoint never moves the other, and start remains below end. Click Far scenery again to restore only the depth range while keeping RGB and blend choices. **Sky / far plane** uses `0.999990 / 1.000000` to fade only near the game's far depth limit; this selects depth rather than detecting semantic sky.

Expand **Exact depth values** to see six decimal places, and **Ctrl-click a number** to enter normalized game depth. Near / Far depth edit the same two endpoints as Fade start / Fade end. All four changed rows have a reset button on the right that restores that endpoint. If the other endpoint prevents an individual reset, use Far scenery to restore the pair.

Without usable game depth, the depth fade leaves NR strength unchanged.

New defaults initialize missing values and migrate the exact old `0.7 / 0.9` defaults. Startup, profile selection and imports use the same migration rule; other valid custom ranges are preserved. If a saved custom range fades NR too early, select Far scenery explicitly. Games have different depth distributions, so adjust the starting point to the picture. Rectangle test patterns have been removed from the player menu.

#### Model styling

| Control | Default / range or choices | Meaning and dependency |
| --- | --- | --- |
| Style | **Default** / Natural / Cinematic | Default leaves the style choice to the runtime. Natural and Cinematic explicitly request those looks. Names are not quality rankings. |
| Local tone | **1**, **0–2** | How strongly the model changes local brightness and contrast. |
| Model structure | **1**, **0–2** | Structure synthesized by the model. With Character mask and Independent skin both on, the value actually sent is capped at **1**, while the stored value remains unchanged. |
| Character / skin | **stock**, displayed as **1** with Independent skin; editable **0–1** | Only effective with Character mask on. Zero requests the least skin reworking; it is not a neutral midpoint. |
| Character mask | **Off** | Asks the runtime to identify people so skin steering can apply. It can also affect other parts of the image. |
| Independent skin | **On**, global | With Character mask, sends stock skin as 1 and caps sent structure at 1 in all passes. With it off, stock skin follows Structure. Even with it on, reducing Structure can still affect faces through the model itself. |
| UI correction | **Off** | Runtime model UI correction. Try it when HUD elements are affected. Present's Keep the HUD is a separate, default-on setting. |

<a id="en-present"></a>
#### Location and Present

| Choice | Input / applicability |
| --- | --- |
| **Render** | NR processes the game colour before DLSS upscales it, using game depth and motion at render resolution. Can reduce cost. With Ray Reconstruction, NR stays on the compatible Upscaled path because the pre-RR input is still noisy. |
| **Upscaled** (default) | NR processes the game's DLSS output, before later game processing and HUD. Requires usable intercepted DLSS resources. |
| **Present** | Processes the game frame after game post-processing and HUD. Check the active route in Diagnostics. |

**ReShade effect order (development builds).** On compatible direct outputs, ordinary Present NR runs before the first ReShade effect by default. Independent frame generation keeps the same order.

1. Enable NR and select **Present** in the add-on. For the default order, leave **NR Nexus** unchecked in ReShade's **Home** effects list. The default also works without `NR Nexus.fx`.
2. To choose a position, [install the marker](#en-install), reload effects, drag **NR Nexus** to the desired position on **Home**, then check it. Effects above it feed NR. Effects below it receive the result of the entire Present group. Unchecking the marker restores the default order and leaves NR enabled.
3. Keep effects that share data together. For example, try **iMMERSE Launchpad → MXAO → NR Nexus → HDR adjustments → Lilium HDR Analysis**. Leave Launchpad above effects that use its normals or motion. Nexus keeps its own depth and motion sources.

The marker only moves NR in the ordinary ReShade list. Game shaders and other add-ons such as RenoDX and Luma keep their own callbacks. If another add-on runs the whole list early and then replaces the image, an analyzer in that list will miss the final edit. For HDR tuning, keep Lilium after all the color effects you want to measure.

Native Pre-FG, a separately scaled VSR output and Vulkan VSR use their own processing stages. Same-size DX11/DX12 VSR can move with NR when the companion can write the result back to the game buffer.

Compatible Pre-FG enhances game frames before FG. When it succeeds, it takes precedence over the ordinary Present frame policy.

The add-on reports locations available through the actual input path. Standalone Streamline fallback runs after DLSS; Render requires a native pre-SR entry. Ray Reconstruction retains compatible Upscaled processing.

| Control | Default / options or range | Use |
| --- | --- | --- |
| Independent frame generation | **Off** / On | Nexus can insert frames between game frames in a compatible window, even with NR off. Turn it on and restart the game. An existing FG provider stays in control. Interpolation can add input lag. |
| DLAA (Estimated Motion) | **Off** / On | Runs NVIDIA DLAA at the current output size using Nexus optical flow, including with NR and independent FG off. Requires the DLSS Super Resolution runtime. Use it in games without temporal upscaling or DLAA. |
| Depth and motion | **Optional** / Required / Never | Optional prefers matching game depth and motion and can fill in missing inputs. Required needs valid game motion vectors for the current frame. If only depth is missing, Required uses a fixed plane. Never uses neutral depth and motion for Present NR. |
| FG input | **Nexus FG** / DLSS-G / FSR FG / FSR 3.0 FG / XeSS-FG | Use Nexus FG for independent generation, or choose a detected DX12 game input and restart. [Input and engine](#en-frame-generation) |
| FG engine | **NVIDIA DLSS MFG** / Intel XeSS-FG / NVIDIA VFG / AMD FSR | New profiles select DLSS MFG with the **XeSS-FG** model. Select a supported engine and restart; Vulkan also offers AMD FSR. Intel can run without OptiScaler. VFG and AMD FSR require Nexus FG input. [NVIDIA VFG setup](#en-nvidia-vfg) |
| XeSS-FG: Tensor Core acceleration / Streamline pacing | **Off** (experimental) | Enable **Tensor Core acceleration** for supported Intel XeSS-FG paths on NVIDIA RTX, including the XeSS-FG model when NVIDIA DLSS MFG keeps the game's own Streamline output. **Streamline pacing** is a separate option for standalone Intel XeSS-FG. Change the option in **Frame generation**, then restart. All required components for these Nexus options are in the main Windows ZIP. |
| Motion estimator | **NVIDIA Optical Flow** / AMD FidelityFX | Select the estimator if game motion is unavailable. AMD works across compatible GPUs. Settings are kept for both estimators. **Motion vectors** shows the confirmed source separately for NR and independent FG. |
| NVOF analysis size | **Compatible (960 pixels)** / Half source / Original source / Custom source scale / Fixed width | Nexus may scale both axes to fit device limits. Actual grid and size appear in Motion settings. Preset (**Quality** / Balanced / Performance), supported output grids (**4 × 4** by default), and temporal hints (**on**) are separate. |
| AMD analysis detail | Standard / **Fine** | Selects the grid when analysis size is **Use preset**: 960 × 544 Standard or 1280 × 720 Fine for full 4K. Larger grids can cost more GPU time and do not improve every scene. Diagnostics shows the actual grid. |
| AMD analysis size / width | Use preset / Half source / **Original source** / Custom source scale / Fixed width | Use preset follows the selected Standard or Fine grid. Half and Original analyze the active source area at half or original dimensions, aligned to 8 pixels. The custom percentage slider previews locally and applies once released or confirmed; each axis is at least 64 pixels. Fixed width accepts 64–16384 pixels, or 0 for the selected preset; the source is never deliberately enlarged. These are Nexus sampling policies, not AMD SDK quality modes. A failed custom allocation falls back to the compatible Standard grid. After AMD motion delivery, Motion settings shows the actual grid and Diagnostics also shows the source crop. Changing size rebuilds only the estimator when safe; output and NR resolution stay unchanged. |
| AMD flow refinement | **Standard refinement** / High quality | With **AMD FidelityFX** selected, choose **High quality** to search for more motion matches at the same analysis size. It may take more GPU time. Frames use **Standard refinement** at the same size while high-quality shaders are being prepared or when the enhanced search cannot start. Once the search starts, the frame keeps verified refinements in eligible areas and the base result everywhere else. Old presets and custom slots restore **Standard refinement** if they lack this setting. The status shows whether high quality is active, preparing, or using standard refinement. Hover over the status to see the reason for a fallback in refinement or analysis size. **Motion vectors** reports what NR, independent FG and DLAA use when confirmed, and what was submitted to external FFX. Local work counts are available in **Diagnostics**. |
| Keep the HUD | **On** | Uses model UI correction for the presented frame. If HUD elements still change, compare Upscaled instead. |
| Frame encoding | **Auto** / SDR / HDR10 / scRGB | Auto uses swapchain colour-space evidence. Override only for incorrect declarations. |
| HDR paper white | **0**, **0–1000 nits** | Zero follows a loaded, tone-mapping RenoDX HDR mod's game brightness, otherwise Windows SDR content brightness. A positive value overrides it. |
| FG frame processing policy (Generated frames / Present Frames) | **Every frame (Every present, `NRPresentFrames=0`)** / Game frames (Game frames only, `NRPresentFrames=1`) | Every frame retains compatibility by enhancing each output that reaches ordinary Present. Game frames skips repeats when the captured input has not changed. Without identification evidence, permitted neutral depth/motion can still lead to per-present processing. Change game or third-party FG in its own settings, or see [Nexus independent FG](#en-estimated-guides-and-fg). |
| Frame generation detection | **Auto** / Stable timing / Legacy timing | Auto uses the declared multiplier when available, otherwise stable cadence. Stable timing ignores declarations. Legacy timing is a compatibility fallback. |

**Optical flow estimation** is saved separately from presets. Turning it off stops estimation and hides estimator and **DLAA (Estimated Motion)** controls. For independent FG, see [how each engine uses game inputs](#en-frame-generation).

With estimation off, Present NR still uses valid game guides where supported. **Optional** uses zero motion or fixed-plane depth for missing inputs. **Required** needs usable game motion; eligible paths can supply fixed-plane depth when only depth is missing.

Motion settings list **NVIDIA Optical Flow** first. **NVOF** is the short label for its analysis size, source scale, input width, output grid, temporal hints and quality preset. Saved selections and device compatibility rules still apply.


Valid game depth takes priority. When depth is the only missing input, eligible frames use a fixed plane over the whole active area. Older saved depth-estimator settings have no effect.

Every frame remains the default. When a usable Render/Upscaled or Pre-FG entry exists, NR can enhance the game frame before the normal downstream handoff. Scenes served only at final presentation retain every-present compatibility. Game frames and x2 are separate choices; selecting Game frames does not enable edit reuse. Old INIs without `NRPresentFrames` still load `0`, and explicit `0/1` keep their meanings. Partial shared presets without this key keep the current choice; an explicit `0` in a Full preset restores Every frame. Older versions use the same key and values on rollback.

#### Base resolution and upsampling

| Preset | Per-axis scale | Meaning |
| --- | --- | --- |
| **100%** (default) | **100%** | Uses the full reference size. Does not enable DLAA or change the game's DLSS setting. |
| 67% | **67%** | Reduced NR working size. |
| 58% | **58%** | Further reduced NR working size. |
| 50% | **50%** | Half width and height: roughly one quarter of the reference pixel count. Read GPU cost separately. |
| Follow input | Per-axis minimum of valid guides and reference size | Without valid guides, uses the saved scale. Selecting Follow input preserves that scale and does not change the game's DLSS mode. |

Scale applies to width and height; 50% is about one quarter of the pixels. Render uses the available render region, Upscaled the DLSS output region and Present the presented frame. Follow input disables the slider while retaining its value. Read current actual size in settings and history in Diagnostics.

**Foveated NR** is available from v1.0.0 and off by default. Enable it to preserve more detail in a chosen area and reduce NR work toward the edges. The spatial controls are separate from working resolution.

- **Center position X / Y** moves the high-detail area. The default position is **56%** from the left and **43%** from the top.
- **Center area size** uses the default width and height at **100%**. Making it larger preserves detail over more of the image and increases NR GPU time.
- **Transition width** controls how gradually sampling density drops toward the edges. It defaults to **11%** of each image dimension.
- **Peripheral sampling density** adjusts the outside area separately. **100%** keeps the default density. Lower values trade edge detail for less NR GPU work.

The available ranges for position, size and transition width adjust to keep the layout inside the image. Changing one leaves the other values in place. **Restore default spatial layout** resets all layout values and leaves Foveated NR enabled.

Select Classic upsampling. It uses native motion and depth on eligible paths and can be combined with fixed or adaptive resolution on DX12 and the DX11 bridge. After SR on DX12 and the DX11 bridge is eligible for one SDR pass or two consecutive SDR passes at the same working resolution. Compatible HDR uses one pass with Display and Feed v1. DX12 covers relative linear FP16, scRGB and HDR10 (PQ); choose Display explicitly for scRGB or HDR10. Vulkan After SR uses one compatible SDR pass. Direct DX12 frame-generation inputs use one compatible SDR pass; external XeFG also supports a single HDR10 backbuffer with native guides, Display and Feed v1. Other configurations use the regular layout. F11 detail shows the completed layout beside its actual model size.

Game testing verified Foveated NR at a fixed 67% scale in The Witcher 3 (DX12) and Stray (DX11 bridge) with one relative-linear FP16 After SR pass. The Witcher 3's native DLSS-G consumed the edited HDR10 scene at full output resolution after NR's After SR pass. A separate run verified a single HDR10 backbuffer feeding external XeFG at 4×. Same-resolution SDR two-pass passed offline software checks. The real AMD FSR SDK also received the full edited SDR base frames in a separate off-screen test. Vulkan SDR After SR passed an off-screen GPU test with the NVIDIA NR runtime. Human review of motion and HDR appearance is still pending.

<a id="en-adaptive-resolution"></a>

**Adaptive resolution**: Enable it in Core quality, then set **Target output FPS** and **Minimum relative scale**. Defaults are **60 FPS / 67%**, with ranges of **30–360 FPS / 33–100%**. The target includes generated frames. Each pass's manual resolution is its upper limit, and the minimum is relative to that limit. For example, a 2560×1440 upper limit at 67% gives approximately 1715×965, subject to existing stage limits. Drag the slider or enter an exact target, such as **116**, in the number box. While automatic sizing is on, working resolution and scale show read-only actual values; hover for the saved manual upper limit. Turning it off restores manual editing.

The top summary shows FPS / NR GPU / FG / NR resolution, with labels above values and wrapping in narrow panels. NR resolution shows Pass 1's current working scale. Hover for its dimensions and the reference size at that hook point. Other values provide their source and multiplier calculation on hover. Resolution controls keep a compact automatic status, while important pause and error states stay visible. The add-on estimates FPS internally, without an extra FPS program. Frame caps and other workloads can prevent reaching the target. Your game, FG and frame-cap settings still apply.

Adaptive sizing supports one processing stage on native DX12, including compatible same-size XeFG / native FG chains. Cross-stage chains, FG chains with different sizes retain manual resolution; Vulkan uses full output resolution. Automatic sizing pauses without a reliable output-rate source and keeps a legal size. Dynamic FG also needs matching game-frame counts; while those are unavailable, it pauses quality trials and collects samples, and estimated output FPS can still be shown. Editing settings and GPU A/B comparisons pause it. Compare detail and transitions while moving the camera, and check the displayed FPS when using frame caps.

Eligible native DX11 Bridge post-SR outputs use the same adaptive switch. Third-party D3D12 SR outputs continue through the D3D12 path. Existing configurations with automatic sizing enabled start adjusting once a reliable output and ready levels are available. Turning it off restores the saved manual upper limit. Bridge Render and ordinary DX11 Present retain manual sizing. Experimental features work in ordinary builds without a diagnostic control channel.

**How adaptive resolution changes levels.** When reliable FPS for the current output stays below target, NR lowers its resolution by one available level at a time. After the new level delivers a complete result and warms up, fresh FPS samples guide the next decision. Reaching the target stops the descent. At exactly the target, NR holds its current level. If FPS stays below target at the minimum, NR holds that level and reports that FPS is below target.

NR tries one level higher only when output FPS stays far enough above target. It keeps the higher level if FPS consistently meets the target after warmup and returns to the previous lower level if FPS stays below target. Under the same conditions, retrying that step also requires the lower level's stable FPS to be clearly higher than before the failed raise. If the target, actual workload or output measurement changes, NR collects fresh stable samples before deciding whether to raise. Output FPS drives level changes. NR GPU timing is diagnostic. Dynamic image quality and smoothness during level changes still await manual in-game review.

FPS samples belong to the current output. The ordinary path reports an Application Present submission estimate, while FG paths prefer the matching SDK's output counts. Sampling waits if output ownership is unknown. Unrelated outputs or FG requests leave valid comparisons running when the measurement and its conditions stay the same. The last confirmed healthy level stays in use while a new level is being prepared or awaiting delivery. Changing a bound mask's blend mode retains compatible prepared levels and starts fresh sampling. Without reliable game-frame tags, native FG pauses fixed-multiplier estimates or dynamic trials. Measured SDK output FPS for the same output remains visible. Vulkan retains the automatic-size selection and reports that its current path does not support it.

**Level count and preparation**: Choose Default or 2–15 levels, including the manual upper limit. Default retains the original cache capacity: up to four levels for one color and one output, usually two for two colors; rotating outputs consume corresponding capacity. An explicit count prepares the complete collection for the required colors and outputs, subject to available video memory. The number of distinct sizes depends on the minimum scale and rounding: a 67% minimum allows up to eight levels, while 33% allows up to fifteen. A higher selection never duplicates identical sizes. More levels give smaller steps and increase initial preparation time and video-memory use.

Initial preparation proceeds in several steps; frames that NR cannot process yet keep the game's image. Enabling automatic sizing or changing the count or size range reuses compatible levels and prepares missing sizes before automatic adjustment begins. Individual preparation steps can still briefly stall. If capacity is insufficient, the selection is kept and adjustment pauses; reduce the count to prepare again. Target FPS, style, blend strength and existing mask thresholds retain compatible allocations. A temporary pause no longer discards admitted levels merely because they have been idle for five seconds. A genuinely replaced source or changed resource contract can still require preparation.

**Preparation mode**: Preparation mode offers Prepare all levels (the default) and On-demand (experimental). Preparing all levels uses more VRAM for smooth switching once ready. On-demand retains the levels needed for current output, the requested target and recovery, reducing simultaneous residency; preparing a cold level can still cause a pause. Both modes retain your selected level count and minimum scale. Changing preparation mode retries the budget check after a capacity pause. While a target is being prepared, a legal ready size remains in use.

**Resource strategy** is saved with quality settings, shared presets and profile slots. The default follows your preparation mode. The other three experimental choices apply where supported; the UI shows the effective strategy and fallback reason while keeping your level count and minimum scale.

| Resource strategy | Purpose and tradeoff |
| --- | --- |
| Follow preparation mode | Use the saved Prepare all levels or ordinary On-demand mode. This is the upgrade default. |
| Retain compatible model | Try to keep a healthy model with enough capacity when retargeting a standby level, reducing model creation while still preparing new work surfaces. |
| Upper-capacity reuse | Create standby models at the manual upper capacity and process the actual selected grid. This may reduce recreation and use more VRAM. |
| Upper-capacity on-demand | Prepare an upper-capacity standby model only for a cold request, reducing unused allocations at the cost of a possible first-switch pause. Saved separately from ordinary On-demand. |

Alternate strategies currently target Runtime 310.9.16.0, FP16 Upscaled and a single model B pass. Capacity reuse also requires one output and a supported complete level set. Other groups fall back to their saved preparation mode. Choosing the default restores ordinary resource management. Older versions ignore the new shared-preset extension; reverting to v0.6.0 keeps existing profile-slot contents and leaves the new strategy inactive.

An allocation failure during preparation stops new levels, retains a safe available image and reclaims unused standby resources. Re-enabling waits until resources left by that failed preparation can be safely released before preparing again. The option to retain resources when NR is turned off still controls normal shutdown behavior.

| Upsampling choice | Behaviour below output size |
| --- | --- |
| **Auto** (default) | Automatic edge-aware reconstruction of NR's change, preserving full-resolution detail underneath. |
| Edge-aware | Reconstructs the NR edit along image edges. |
| Classic | Shows the lower-resolution NR pixels more directly; they may look blocky. |
| Edge-aware (area input) | Averages input pixels before NR and reconstructs the edit afterward. Can change the model's look; entering or leaving this mode resets NR history. |

Upsampling is shared, reconstructing NR below output size. Inspect detail and stability after lowering scale.

<a id="en-results"></a>
#### Result edits and temporal stability

**Adjust NR's look** defaults off. Enable it to control the model's light, colour and detail changes. It edits **model-introduced changes**, rather than global game brightness/saturation. Usually 1 retains a component and 0 removes it; 0 in brightness/colour limits instead means unlimited.

![Result editor](images/ui/results.webp)

*NR temporal stabilization can stay on when Adjust NR’s look is off. It uses the motion data already available for the frame.*

| Group / control | Default | Range | Meaning |
| --- | --- | --- | --- |
| Result adjustment strength | **1** | **0–2** | Overall scale of the NR edit before limits; 0 removes that edit, 1 keeps its scale, 2 doubles its scale. |
| Basic: Brightening | **1** | **0–2** | Amount of the model's brightening retained. |
| Basic: Darkening | **1** | **0–2** | Amount of darkening retained, including unwanted dark halos. |
| Basic: Colour | **1** | **0–2** | Scale of the model's saturation change; 0 keeps game saturation. |
| Basic: Hue shift | **1** | **0–2** | Scale of the model's tint change; 0 keeps game hues. |
| Basic: Shadows / Midtones / Highlights | **1 each** | **0–2 each** | Scale of the change in each tonal range of the image fed to the model. |
| Limits: Max brightening / Max darkening | **0 each** | **0–4 stops each** | Soft ceiling/floor on brightness changes. **0 means no limit**, not no effect. |
| Limits: Max colour change | **0** | **0–2 stops** | Soft colour-change limit; **0 means no limit**. |
| Detail: Large-scale tone / Fine detail | **1 each** | **0–2 each** | Scale broad lighting changes or small-scale changes separately. Fine detail reshapes output; Model structure changes synthesis. |
| Detail radius | **1%** | **0.25–4%** | Boundary between broad and fine change, relative to image height. A larger radius can reach wider halos. |
| Halo suppression | **0** | **0–1** | Reduces dark halos next to bright objects while retaining broad surface darkening and intended shadows. |
| Halo next to dark objects | **0** | **0–1** | Reduces the dark skirt on the brighter side of dark objects, which can accumulate with extra passes. |

To reduce NR's effect in dark areas, enable **Adjust NR's look**, start with **Shadows at 0.5**, and leave Midtones and Highlights at 1. Lower Shadows toward 0 as needed. It reduces both brightness and colour changes in that range; very dark areas can retain model changes even at 0, so this does not fully disable NR there. The model still runs as usual.

Expand **Temporal stability** in the result editor. It smooths the changes made by NR, even when **Adjust NR's look** is off. Older builds show separate **Detail stability** and **Stabilize** controls instead.

| Temporal control | Default / options | Use |
| --- | --- | --- |
| NR temporal stabilization | **Auto**, **Optical flow accumulation**, **Optical flow accumulation+**, **Off** (default) | **Auto** uses regular accumulation when the current frame has valid game motion or ready AMD/NVIDIA estimated optical flow. It skips history for frames without matching motion and leaves the estimator switch unchanged. **+** favors consistent changes over weak, short-lived ones. Saved choices are kept. |
| Response time | **80 ms** on fresh installs; **10–250 ms** | Higher values keep the changes steadier but react more slowly to new lighting. |
| Also before upscaling | **Off** on fresh installs | When stabilization is enabled, it applies by default to compatible Upscaled and Present paths. Turn this on to use it at Render too. |

NR uses the game's motion for the current frame when available, or reuses AMD or NVIDIA optical flow already prepared for that frame. While temporal stability waits for motion or builds history after a cut or a change to the setup, NR still uses the current frame. An amber notice means a previously working history has lost matching motion for more than two seconds. Ordinary optical-flow confidence controls how much history is used. Unmatched areas use the current NR result, and newly revealed areas keep their own protection.

Upgrading converts saved settings to the new controls without selecting **+** automatically. The old **Static** mode now follows usable motion and uses the current result when motion is missing. Partial presets that lack enough information keep the current mode; the preview shows why.

#### Inheritance and history

| Passes 2–4 control | Default | What is inherited |
| --- | --- | --- |
| Stage | **Same as previous** | The preceding pass's requested stage; independent of model, styling and results. |
| Working resolution | **Inherit base resolution**; local scale **100%** | Base values (not the preceding pass) / Follow input / fixed scale **33–100%**. Independent of Stage, model, styling and result inheritance. |
| NR model: Inherit Main Model / A / B | **Inherit Main Model** | The main model selection, including Auto resolution and fallback. Independent of the other inheritance switches. |
| Use Pass 1 mask settings | **On** | Uses Pass 1's mask mode, blend mode, RGB and depth thresholds by default. Turn it off to tune these values for this pass. |
| Same as pass 1 | **On** | Model steering only: Style, Local tone, Model structure, Character / skin, Character mask, UI correction. It does not inherit model choice, model strength, HDR transfer, Color or result settings. Independent skin remains a chain-wide setting. |
| Use Pass 1 look & stability | **On** | Inherits result adjustments and temporal settings from Pass 1. Turn it off to edit this pass's stored values. Stabilization follows the stage where this pass actually runs. Upsampling remains shared. |

Passes 2–4 retain model strength (1, 0–2), HDR transfer (1, 0–1) and Color strength (1, 0–1), even with look inheritance. HDR controls depend on source; Independent skin is shared. Chained history defaults on; off resets extra passes every frame and can flicker, for diagnosis only.

#### Interface and general settings

| Setting | Default / options | Scope |
| --- | --- | --- |
| Interface theme | Fresh installation: **Cyber Neon**; also Nexus Dark / Fluent Light / Midnight OLED / Neon Violet / Tactical Amber / Aurora Glass | Changes NR Nexus interface colours only, saved for this game. Does not grade the game image or change NR quality. Existing configurations without a theme retain Nexus Dark. |
| Restore default theme | Cyber Neon | Restores only the theme. Advanced and full resets also restore Cyber Neon; Quality and Multi-Pass page resets keep the theme. |
| Language | **Auto**, or one of 15 languages | English, German, French, Spanish, Italian, Portuguese (Brazil), Russian, Bulgarian, Slovenian, Turkish, Thai, Japanese, Korean, Chinese (Simplified), Chinese (Traditional). Auto follows ReShade's language, which follows Windows unless selected there; an unmatched language falls back to English. Choices remain readable in English. ReShade loads fonts for its own language; if the add-on detects missing glyphs, it stays in English and warns in `ReShade.log`. Select the corresponding language in ReShade too, and check any custom font override. |
| Notifications | **On** | Controls gameplay activation/failure/health notices. Turning it off retains the overlay status and Diagnostics. |
| On-screen notification position | Nine anchors, horizontal/vertical offsets, preview and reset | Adjust under **Interface & notifications**. Existing percentage-based custom placement is preserved; choosing an anchor enables pixel offsets. |
| Developer view | **Off** (modern view) | Switches to the classic flat layout, with technical/raw English controls. Same underlying settings. Use the same button to return. |
| Restore all defaults | Confirm restore / Cancel | Restores this game's managed NR, compatibility, hotkey, interface and diagnostic settings. The confirmation dialog can also restore all official profiles or clear all custom profiles; both options start off. |
| Version & about | Readout | Shows the add-on version, loaded NR runtime version and game executable name. Runtime and add-on versions are independent. |

<a id="en-capture"></a>
#### Keys and capture

| Control | Default / choices or range | Use |
| --- | --- | --- |
| Toggle NR / Screenshot | **F6 / F5** | Click to rebind, then press a keyboard key. Esc or another click cancels. The two actions cannot use the same key; mouse/gamepad bindings are not accepted. |
| Cycle official profiles | **F9 recommended; off by default** | Separate switch for cycling Lite, Balanced and Max. If the key duplicates another enabled NR Nexus action, profile cycling is disabled until rebound. |
| Cycle custom profiles | **F10 recommended; off by default** | Separate switch for cycling saved, available custom Slots; empty or unavailable Slots are skipped. Duplicate NR Nexus bindings disable cycling until rebound. |
| Capture source | **Auto** / Final presentation / Evaluated model buffers | Auto captures final presentation unless a separate helper window is explicitly identified. Model buffers show the last evaluated pass's input/output **before** result shaping, transfer, game tone mapping and UI; they are not the displayed game frame. |
| File format | **PNG** / JPEG / PNG + JPEG | PNG is lossless; JPEG is sized for sharing. HDR captures retain HDR and need an appropriate viewer. |
| Comparison layout | **Pair** / Pair + side by side | Optional extra side-by-side file: off left, on right. |
| JPEG quality | **95**, **80–100** | Only shown for JPEG output. The size-fitting process may reduce quality; it does not reduce resolution. |
| JPEG size limit | **10 MB**, **0–50 MB** | Only shown for JPEG output. Zero disables the limit; check export status for oversized images. |
| Take a screenshot now | Action + status | Same capture request as the screenshot key; wait for completion/status. |

Use **F11** for monitor visibility and **F8** for mode cycling. F9/F10 are independent and off by default. Resolve conflicts with games, ReShade, Steam and other add-ons.

Final presentation captures the same frame before and after Present NR, without the ReShade overlay, then restores location; **mixed-stage chains do not yet support it**. Model buffers show the last evaluated pass before result edits, game tone mapping and UI, useful for model inspection. Compare motion by moving in gameplay.

<a id="en-status"></a>
### Troubleshooting and recovery

| Problem | Action |
| --- | --- |
| NR Nexus missing from Add-ons | Follow [installation](#en-install) to confirm full Add-on/API 18 support, then check the actual EXE, `AddonPath` and `ReShade.log`. Move old or duplicate NR Add-ons out of active directories. |
| No visible change after enabling | Compare the same gameplay scene with F6. Check that NR is running and model strength and any enabled result-adjustment strength are not zero; Render/Upscaled also need compatible DLSS SR/DLAA. Follow [Quick start](#en-start) to check a single pass before restoring your combination. |
| NR off | Enable Neural Rendering or press F6. |
| Starting/waiting for DLSS | Return to gameplay briefly. Render/Upscaled need compatible DLSS SR/DLAA; read persistent reasons. |
| Missing runtime/unsupported GPU | Check DLL search locations and runtime in [installation](#en-install), then [GPU compatibility](../README.md#en-gpu). |
| Partly active/skipping/failure | Expand the reason; after fixing it, Reset NR feature and clear failure latch rebuilds runtime state. |
| B unavailable | Check for loaded 310.9.16.0; use Auto/A with other compatible versions. |
| Grey result sliders | Enable result edits, disable extra-pass result inheritance or read the unavailable reason. |
| Skin/structure limited | Enable Character mask; Independent skin limits the Structure value sent. See reference. |
| Size combination unavailable | Use compatible pass count/location or restore base-size inheritance. |
| No/expired GPU time | Check NR activity and timer controls, then wait. Missing means no current measurement. |
| Unknown FG multiplier/fallback | Read FG activity and NR route separately; check resources/fallback reasons. |
| Independent FG in *The Bridge Curse* (DX12) hides the RTSS overlay and the game crashes shortly after launch | Close the game and update the active ReShade DLL to the full Add-on ReShade 6.9.1 included in the main ZIP. The [ReShade 6.9.0 fix](https://reshade.me/releases/10394-6-9) is included. Check the version and loaded path in the first line of `ReShade.log`. In the ReShade 6.9.0 test with RTSS 7.3.7, the overlay worked in DX12 without a game profile. If it is missing in DX11 even with FG off, use DX12. If you must stay on 6.8.0, add `TBC-Win64-Shipping.exe` in RTSS and set `D3D11on12=0` under `[RendererDirect3D12]` in `Profiles\tbc-win64-shipping.exe.cfg`. Leave Global unchanged. |
| Profile save failure | Resolve permissions/storage and retry; switching waits for saving. Stop concurrent editing and exit/reload for conflicts. |
| Garbled Chinese/boxes | Use assisted input for garbling; check ReShade language/custom font for boxes. |
| Capture busy/failed | Wait, then read status, path and log; mixed-stage chains use F6 or buffers. |
| XeFG highlight flicker | Classified as a XeFG-side issue, not an NR Nexus add-on defect. Compare with XeFG off and report reproduction steps to the XeFG provider. |

<a id="en-reset"></a>
#### Restoring safe defaults

Save favourites and export a backup if needed. Use a page's **Restore defaults** to retune it, or confirm **Advanced → Restore all defaults** for a fresh start.

Quality restores base NR/Pass 1, Multi-Pass restores count/Passes 2–4 and Advanced restores compatibility, keys and interface. Resets detach the current Slot. “Restore all official profiles” and “Clear all custom profiles” start unchecked each time: select them to restore the three latest official recipes or delete the saved contents of all three custom slots. Full reset restores Cyber Neon while preserving library files and other games. See [retained support exceptions](#en-reset-details).

Reset NR feature rebuilds runtime state; Restore defaults resets saved settings; Restore official defaults affects the selected official profile.

<a id="en-compatibility"></a>
### Advanced diagnostics and special compatibility

Use this for specific issues. Record old values and compare one change at a time; follow unavailable reasons.

<a id="en-edit-reuse"></a>
#### x2 edit reuse (experimental)

When reuse is available, NR generates a new edit every two base frames and reprojects it onto the current image between refreshes to reduce GPU work. Pixels keep their current color where occlusion, color changes or image boundaries invalidate reprojection. **x2 is the NR edit refresh interval, separate from the FG output multiplier.** This feature is off by default.

Under the working-resolution controls in **Quality → Core quality**, enable **x2 edit reuse (experimental)** without restarting. Turn it off to restore regular NR. Present follows the selected frame policy. The toggle is saved with quality profiles and shared presets. The existing `NREditReuse` key under `[RenoDX.DLSS5]` remains supported.

Under **Processing & compatibility → Hook point**, choose Upscaled (after SR) or Render (before SR) for eligible single-pass and same-hook multi-pass D3D12 configurations. Reuse follows the actual model request, which may be A, B or Auto resolving to a supported model. With Render, the game's SR still runs on every base frame. Ray Reconstruction uses the compatible Upscaled path.

Reuse requires NR Runtime 310.9.16.0, writable HDR color for the current frame, matching depth and motion vectors, and both jitter offsets. Each offset may be up to half a render pixel. Motion vectors must exclude jitter. Compatible full-resolution passes at the same hook point can use temporal stabilization while keeping the x2 refresh interval. When a lower working size or a group that can reuse only its final result still meets the x2 requirements, x2 takes priority and pauses accumulation for that group or tier. Single-pass Upscaled can reuse at a lower resolution with standard bilinear upsampling and neutral spatial shaping. It runs every frame when it needs lower-resolution Look transport. Mixed hook points and bound Region masks also run every frame. Adaptive resolution keeps its usual preparation and tier changes.

The same reuse rules cover eligible DX11 post-SR outputs, including third-party D3D12 outputs and shared native DX11 Bridge outputs. The native Bridge copies back after GPU processing completes. Missing jitter retains regular per-frame NR; incomplete delivery keeps the game image, with a refresh on recovery.

Enable **Adaptive resolution** and **x2** together to request the combination. Compatible upper sizes can keep reusing, and a real level change starts with a refresh. Lower-tier reuse in native D3D12 Upscaled requires a ready working size, one model B pass, full-frame FP16, bilinear upsampling, neutral spatial result adjustments, and FG-off evidence for the same output. If FPS data goes stale, a valid active lower size keeps its size and reuse cadence while automatic sizing waits for fresh samples. Lower tiers can fall back to per-frame processing when reuse conditions are missing. Native Bridge adaptive lower tiers use per-frame NR.

Native DLSS FG **Pre-FG Present x2** uses the same switch. Select Present and enable Pre-FG processing. Paths that identify the game frame, receive all required inputs, and use a compatible upper working size can refresh and reuse edits. Later MFG outputs for that frame can use a complete, still-valid result, including one produced by per-frame NR. Missing input evidence keeps the existing Pre-FG fallback. The Witcher 3 still has blocked early color handoff and late content-version paths. Ordinary Present keeps its default Every present policy. Dynamic quality and subjective smoothness in these combinations still need in-game review.

**Ordinary D3D12 Present x2** uses one NR pass at a fixed full-frame working resolution. With FG off, choose **Present** under **Processing & compatibility → Hook point** and **Game frames** (`NRPresentFrames=1`) under **FG advanced settings → FG frame processing policy**. The game must copy the complete SR image from the verified source for that frame to the current FP16 scRGB backbuffer. If the source cannot be verified, the game image is kept. Ordinary HDR10/PQ also keeps the game image. Select **Every frame** (`NRPresentFrames=0`) to restore processing on each present.

Render and Upscaled use FP16 scRGB. Eligible fixed-resolution Upscaled x2 works with native DLSS Frame Generation and uses the same Quality switch. NR writes back to the game's SR output, and the game feeds FG through its usual path. XeFG Present x2 uses one pass and a single backbuffer, with FP16 scRGB or HDR10/PQ under its existing conditions. Open the monitor with the default shortcut **F11** to see the x2 request, its effective state, and why NR is running every frame or keeping the original image.

In The Witcher 3, two 4K Upscaled passes with FG off have been tested in game. The standard v0.6.0 candidate also verified 4K single-pass Upscaled refresh and reuse with native DLSS FG on. Offline tests cover same-resolution multi-pass behavior when only the FG declaration changes. Multi-pass with FG on, mixed working resolutions and multi-pass Render still need in-game testing. Ordinary scRGB Present has been tested offline on real hardware with the NVIDIA Runtime and still needs in-game validation. Edit reuse was observed with a single HDR10/PQ XeFG backbuffer in a static Witcher 3 scene. The frame-rate benefit still needs validation. If you notice ghosting, brightness jumps or stutter, turn off x2 to compare per-frame NR.

<a id="en-paths"></a>
#### Compatible combinations

| Combination | Current scope |
| --- | --- |
| DX11/DX12 Render → Upscaled | Supports per-pass model/look/results with native DLSS FG/MFG or XeFG; requires compatible DLSS SR/DLAA. Stage hand-offs add synchronisation cost. |
| Independent sizes | 0.2.0 supports across Render/Upscaled and two passes within Render or Upscaled; three or more in one stage need equal actual sizes. |
| Ordinary Present different-sized pair | 0.2.0 requires confirmed FG off; excludes Pre-FG, mixed Present and unknown/enabled FG. DX11 adds synchronisation cost. |
| Native Pre-FG different-sized pair | **Not supported yet.** Use equal sizes or supported Render/Upscaled chains. |
| Upscaled → Present | **Experimental**, off by default: native DX12 with DLSS SR/DLAA, exactly two Upscaled → Present passes, RR and FG off. Requires current-frame source, submission and queue proof; excludes Pre-FG, XeFG and automatic FG fallback. Prefer supported combinations for normal use. |
| Upscaled → Pre-FG, Render → Present, three-stage chain | **Not supported yet.** DX11 mixed Present chains are unavailable too. |
| Ray Reconstruction | Render automatically uses compatible Upscaled routing. |
| Vulkan | Upscaled uses full output size. Full-size Present is available in compatible windows. Mixed stages and independent sizes remain unavailable. |

<a id="en-native-prefg-resolution"></a>
Native Pre-FG different-sized pairs remain **BLOCKED / NO-GO**, unavailable for player setups; keep the experiment off. This is separate from supported Render → Upscaled with FG.

Dual models, different-sized pairs and mixed stages have targeted GPU/automated coverage; Witcher 3 DX12 HDR has short Render → Upscaled A/B-combination gameplay checks. 0.2.0 layout/monitor have offscreen interface checks; game input, long-term stability and quality need checking per game.

#### Present depth, motion and FG

[Depth and motion controls](#en-present) also apply to compatible ordinary Present in games without DLSS. Neutral inputs carry less motion information, so compare them while moving the camera. Diagnostics shows the active route. Legacy DLSS-G Pre-FG uses its FG inputs; use the game or FG tool to configure an existing FG provider.

**Shared dual-pass processing (experimental).** With native DLSS Frame Generation on DX12 HDR10, set both passes to **Present** and leave **Pre-FG** on **Auto**. When NR Nexus identifies the same scene and verifies how the game blends its HUD, it runs both passes once on the HUD-free image. It uses that result for frame generation and restores the HUD, including translucent elements, on the displayed game frame. This reduces four model calls per game frame to two. During the initial check or if the images cannot be matched, processing stays separate.

<a id="en-xefg-colors"></a>
#### XeFG: single backbuffer and dual-chain selection

**Quality → Processing & compatibility → Present → FG advanced settings → XeFG single-color processing** is enabled by default. With **XeFG + Present, AUTO UI Mode and UI Composition off**, NR processes only the backbuffer including its HUD: 1 Pass makes one model call and 2 Pass makes two. The model, working resolution and selected pass count stay unchanged. This avoids one full NR chain compared with processing both HUD-less and backbuffer colors; actual FPS depends on the game and settings.

The upgrade switches this option on once for existing configurations, retaining other quality settings. If single-color processing introduces a HUD or frame-generation compatibility issue in a game, disable it and **restart the game** to restore the previous dual-chain processing of available HUD-less and backbuffer inputs. Your later manual selection is saved. Toggling NR itself needs no restart.

UI Composition and other UI Modes retain their existing compatibility routes without forced HUD-less omission. Enabling UI Composition in OptiScaler uses the dual chain when XeFG actually consumes HUD-less input, supplying two NR-processed scene colors; XeFG still performs UI composition. The add-on does not automatically edit `OptiScaler.ini`, and routing follows the state actually enabled in the SDK. To prioritize single-backbuffer performance, you can disable UI Composition in the game or OptiScaler XeFG settings and restart the game. Render/Upscaled and native DLSS FG policies are unchanged. Single-backbuffer NR still processes the HUD; it does not reconstruct UI after a single NR evaluation.

**Check the actual route:** In the game directory’s `ReShade.log`, `last_nr_route` in a `DLSS5 FG interval` entry describes the last frame actually processed: `single_backbuffer` means one color chain; `dual_chain` means two. `last_nr_route_reason=ui_composition` identifies the UI Composition compatibility route, `manual_dual` a manual dual-chain selection, `ui_mode` the current UI Mode route, and `single_color_default` the default single-color policy. `not_processed` means that frame was not processed; check its reason. `single_hudless_composed` is the existing HUD-less processing and composition route. The HUD-less/backbuffer and model-call counters under `nr_service` total the whole log interval; color-chain and Pass counts are separate.

<a id="en-gpu-details"></a>
#### Deeper GPU cost readings

**NR cost meter** defaults on; **GPU stage profiling** defaults off in Detailed diagnostics. DX12/DX11 Bridge show per-pass location, configured model, working/output size and GPU cost, plus Encode, model evaluation (NGX), Resolve and stage total.

GPU time describes NR work; monitor FPS prefers the internal output rate, with its current source available on hover. See the [performance HUD](#en-diagnostics) above for the cross-stage **reference sum** and individual pass data. FG, CPU limits and caps affect overall FPS; compare smoothness in gameplay. Without reliable bottleneck evidence, a without-NR FPS estimate stays hidden. Look is included in Resolve, and NGX includes boundary operations. Readings must be fresh, completed and match settings. Model labels reflect compatibility-resolved configuration; internal runtime networks offer no readback.

GPU A/B collects 16 valid samples, with a 1-second settling period at start/rebuild and 10-second timeout. It shows median, variation and B−A, accepting one pass's actual size change. Keep scene, location, models, FG, HDR and other settings constant; recapture after changes during collection or a scene change.

Use the **measured GPU A/B comparison** above to compare configuration cost. The old fixed-pixel Faster predictor has been removed. **NR edit trace** defaults off, D3D12-only, logging changes to logs/CSV for diagnosis.

<a id="en-profile-details"></a>
#### Profile files and text input

- Shared library: `%LOCALAPPDATA%\NR Nexus\Presets\`; per-game Slots: `%LOCALAPPDATA%\NR Nexus\Profiles\<32hex-id>\slots.json`. Exit normally before backup/migration.
- **Quality** includes base model/look/results, Pass 1 location/size and upsampling. **Quality + Multi-Pass** adds enabled passes. **Full backup** adds disabled passes and allowed compatibility/general fields. Slot management also includes depth and motion (`NRPresentGuides`): it is an explicit official recipe field restored as Optional; older custom snapshots that lack it keep the current value. Prefer Quality for cross-game sharing; review full-backup compatibility and restart for startup hook changes.
- Only allowed settings/metadata are exported, excluding logs, screenshots, saves, report-upload settings and other add-ons. Files are validated/applied locally. Use ordinary local directories; network paths, reparse points and hard links are rejected.
- Clearing Slots keeps running settings and library files; library deletion requires confirmation. Damaged, read-only or future-format data is protected; back up and resolve reported issues.
- Name/author/source game each allow 128 UTF-8 bytes; description 2048. Chinese reaches limits sooner. Apply assisted text back to the form, then save; Enter in single-line editors does not apply, Esc first cancels composition.

Format tools: [PRESET_FORMAT](PRESET_FORMAT.md).

#### SDR/HDR, depth and motion reference

Change these for wrong encoding, HDR brightness or motion direction. Usually keep **HDR/encoding Auto, game depth flag, motion X/Y=1 and chained history on**. Reset Advanced defaults to rule out custom values, then test individually.

| Control | Default; choices / range | Applies to |
| --- | --- | --- |
| HDR mode | **Auto**; Classic (manual), Anchored (manual), Display (fixed) | Source preparation and transfer back to HDR. Auto is the normal starting point. |
| Proxy anchor | **4 nits**; **0.5–32** | Shown for Anchored/Display; calibrated absolute HDR. Relative HDR uses its source's scaling path. |
| Source encoding | **Auto** · SDR / relative, Linear, PQ / 10,000 nits | Override an incorrect source declaration. In development builds, Vulkan Present Auto recognizes declared HDR10 (PQ, BT.2020) and scRGB even with HDR brightness protection off. |
| Linear unit | **0** · **0–10000 nits** | Nits per linear unit. At **0**, Auto uses known units such as 80 nits for scRGB. Uncalibrated linear sources use relative scaling. Enter a positive value to specify the unit manually. |
| Primaries | **Auto**; BT.709, BT.2020, AP1 (ACEScg) | Advisory label only; this setting does not perform gamut conversion. |
| PQ calibration | **1**; **0.005–16** | PQ source gain. Existing migrated configurations can retain a different value. |
| Paper white | **203 nits**; **80–1000** | PQ HDR bridge anchor; ignored by SDR. |
| Scene white scale | **2.5375**; **0.005–16** | Float-HDR/classic source scaling; PQ uses its paper white/calibration controls. |
| Dark pedestal removal | **Auto**; Always, Smooth Auto | Float HDR: Auto avoids removal on relative brightness sources; Always forces it; Smooth Auto tapers the Auto boundary. |
| HDR transfer | **1**; **0–1** | Float-HDR dark-pedestal removal amount, or transfer amount on other HDR paths. Disabled on SDR and when relative-HDR Auto leaves nothing to remove; the tooltip gives the reason. |
| Color | **1**; **0–1** | Fraction of the neural change on float HDR. Separate from the result Colour control. |
| Chroma clamp | **1 stop**; **0.25–2** | Bounds chroma transfer around the luma gain. |
| Neural transfer | **Bounded ratio**; Consistent (curve-aware) | Display-codec HDR transfer. Both feed the same model input; Consistent compensates for the proxy curve. |
| HDR brightness protection (development builds) | **1** · **0–1** | Each pass at the same processing location uses the HDR image from before the first pass to protect highlights and near-black tones and limit cumulative brightness shifts. Lower it for stronger lighting changes. Set it to **0** to disable this protection. SDR is unaffected. |
| Style highlight guard | **0** · **0–2 stops** | Separately limits how much Natural and Cinematic can darken highlights on the Display codec. **0** and **2** leave this extra limit off. |
| Near-black colour guard | **On** | Divisor-family HDR transfer; prevents near-black neural colour noise from being amplified. |
| Brightness source | **Auto**; v1 (frame meter), v2 (game exposure) | Relative HDR only. Auto uses game exposure when usable evidence exists, otherwise frame metering. |
| Normalization | **Stable**; Off (raw per-frame), Slew | Relative autoscaled sources; calibrated absolute sources use fixed units. |
| Brighten / Darken speed | **4 / 0.5 stops/s**; **0.1–64 / 0.05–16** | Stable normalization; faster attack, slower relaxation. |
| Hold through black, re-prime on cuts | **On** | Stable normalization only. Holds scaling through black/loading frames and re-primes on usable scene-cut evidence. |
| Slew | **0.020 stops/frame**; **0–0.5** | Shown for Slew mode; zero behaves as Off. |
| Depth | **Use game NGX flag**; Force normal, Force inverted | Override only incorrect depth convention declarations. |
| Motion scale X / Y | **1 each**; **−2 to 2 each** | Multiplies game motion vectors; negative flips an axis. |
| Chained history | **On** | Separate temporal history per pass. Off resets extra passes every frame; diagnostic use only. |

#### Specialist Present diagnostics

P0 Present diagnostics reproduces specific defects. Normally retain **SDR restore Off, HDR pedestal Off, bypasses off, model UI/guides Inherit and extra captures off**. For dark bands/text boxes, restore SDR restore Off first.

| Control | Options / normal starting value | Boundary |
| --- | --- | --- |
| Present restore scope | Confirmed fresh configuration: **Final Present and pre-FG**; or Final Present only | Existing configurations without scope keys can show inherited behaviour: existing SDR routing and HDR final Present only. The owner/service readout identifies the effective domain. Future/read-only configurations disable edits. |
| Present SDR restore | **Off (recommended)** for new/migrated normal configurations; Legacy (inherit), Legacy Auto, Legacy Every block, Legacy Smooth | SDR Present only, when its policy is active and writable. Explicit diagnostic selections can be retained. Off avoids legacy block subtraction that can produce dark bands/text boxes. |
| Present HDR pedestal | **Off (recommended)**; Legacy, Legacy Smooth | Only when the HDR policy and domain are active; observe the reason/read-only status. |
| Bypass HDR pedestal | **Off**, session only | Bypasses application while retaining measurement/history; not saved. |
| Bypass SDR restore / Bypass host look | **Off** | Isolate restoration or host result adjustments and temporal stabilization. Host-look bypass retains model input sampling. |
| Present model UI | **Inherit**; Force off, Force on | Overrides final model UI flag in Present passes; changes reset history. |
| Present diagnostic guides | **Inherit**; Require real, Neutral | Require real declines without matching guides. |
| Capture stage planes | **Off** | Extra same-frame diagnostic data per capture, including raw float planes. |
| HDR capture mode | **CommitCore**; ModelTrace (ROI) | Raw diagnostic capture rather than a normal screenshot. Default ROI is x/y **0/0**, width/height **256/128**. |

ROI, single HDR, 120 HDR Present and P0 capture produce extra data and can drop frames; use when needed. Coordinates must be nonnegative and sizes positive; HDR needs an active HDR route. Wait for completion; HDR sequences can be cancelled.

<a id="en-reset-details"></a>
For troubleshooting, close the game and set `EnableHooks=0` under `[RenoDX.DLSS5]` in `ReShade.ini`, then restart in **safe mode**. The Nexus menu remains available, while the game uses its own rendering and upscaler, including FSR 2 on DX11. Normal startup is unchanged.

Full reset retains support policies EnableHooks/DX11Source/ForeignNr, exception NRSdrBlackRestore and unknown keys; check these separately for a specific issue. Review [privacy](#en-diagnostics) before sharing reports.

[English contents](#contents) · [中文目录](#zh-contents) · [Back to README](../README.md)

## 简体中文

从安装、选方案和比较画面开始，再按需组合最多四层 NR、独立尺寸和结果编辑。**实验性**表示有特殊条件的试用路径，**暂不支持**表示不可用组合。[最新正式版下载及版本说明](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest)

配图来自已审核的开发界面离屏预览，状态和数字为界面示例；各功能的安装包支持范围见正文。

<a id="zh-contents"></a>
### 目录

- [安装、升级与卸载](#zh-install) · [快速上手与常用场景](#zh-start) · [输入估算与独立补帧](#zh-estimated-guides-and-fg)
- [画质](#zh-quality) · [叠层与两层实例](#zh-multipass) · [方案管理](#zh-presets) · [诊断与监视器](#zh-diagnostics) · [高级页](#zh-advanced)
- [参数参考](#zh-parameters)
- [常见问题与恢复默认](#zh-status)
- [高级诊断与特殊兼容性](#zh-compatibility)
- [English contents](#contents) · [返回 README](../README.md)

<a id="zh-install"></a>
### 安装、升级与卸载

需要 Windows x64。请核对[显卡与驱动要求](../README.md#zh-gpu)。主包包含 NR Nexus 和从上游源码构建的 ReShade 6.9.1 完整 Add-on 版，自编版本启动时可能显示 `UNOFFICIAL`。仅用于允许修改的单机环境。

#### 安装 ReShade 和 NR Nexus

**NR Nexus 管理器（仅开发版）。** 请完整解压 ZIP 后打开 `NR-Nexus-Manager.exe`。已发布的 v1.8.0 ZIP 不含管理器。

- **选游戏。** 游戏库和本机版本列表都可离线查看。选中 Steam 游戏后，点**查看 Steam 启动项…**可看到游戏库文件夹和发行商声明的 Windows 启动项。这可能是启动器，不一定是游戏程序；查看或选中不会启动游戏，也不会选定安装目标。若管理器无法识别支持的游戏模式，请手选实际游戏 EXE。
- **核对 ReShade 和目标目录。** 已核验兼容的完整 Add-on 宿主可离线沿用。缺少宿主时，管理器提供匹配的官方完整 Add-on 安装入口；打开安装器前会核对固定 SHA-256 和 Windows Authenticode 信任结果。如果 Windows 不信任该文件，请停止，保留系统防护。官方安装器自行管理其游戏文件及 Vulkan 共享层。完成后回到管理器复核宿主，再确认安装 Nexus。已有 OptiScaler 等加载器会保留原名和位置；若无法核验与之共存的兼容宿主，或目标文件需要管理员权限，管理器会停止，不改动这些文件。干净 Windows 上的 Vulkan 首装、以及无冲突 DirectX 游戏从安装到实际加载的完整流程仍待验证。
- **升级或移除 Nexus。** 对已识别的旧版文件，请查看“备份并升级”提示再确认。用管理器卸载时，安装后未被另行修改的旧文件恢复原件，由管理器新增且未变的文件会移除；已有 ReShade 和玩家后续改动保留。仍有恢复用途的原件备份会保留。文件安装完成后，请正常启动游戏，确认实际加载。
- **对比版本。** **版本管理**分别显示管理器自身的主包版本和各已登记游戏的插件版本。手动安装可点**对比手动安装…**。记录无法读取会显示原因；插件版本信息缺失或冲突时显示未知。点**检查最新正式版**才查询官方发布说明，并沿用插件内更新提示的同一规则逐项比较。查询不会下载或替换软件。要更新管理器，请从官方发布页下载并解压包含管理器的完整 ZIP，关闭旧管理器，再打开新版。原游戏记录沿用，仅更换管理器不会升级游戏里的插件。

1. 关闭游戏，备份已有插件、ReShade 配置和 DLL。下载 [最新正式版 Windows x64 主包](https://github.com/williamstosh/DLSS5-NR-Nexus/releases/latest#release-assets)，找到游戏实际运行的 EXE，可能在 `Binaries/Win64` 等子目录。
2. **DX11／DX12。** 首次安装且没有 ReShade 或其他 DXGI 加载器时，把包内的 ReShade 6.9.1 完整 Add-on 版（`dxgi.dll`）放到游戏 EXE 旁。已有 ReShade 但低于 6.9.1 时，先备份实际加载的 ReShade DLL，再用主包里的 DLL 更新，保留原先的文件名。不要覆盖 OptiScaler 或其他加载器，只更新链路中的 ReShade DLL。已使用 6.9.1 或更新的完整 Add-on 版则无需替换。 **Vulkan（x64，开发版新增安装入口）** 将完整 ZIP 解压到一个工作目录，双击 `Vulkan/Install.cmd`。选择实际的 Vulkan 游戏 EXE（如《博德之门 3》选择 `bg3.exe`，而非启动器或 DX11 版），核对安装预览后确认。安装器复用已核实兼容的 ReShade 层并保留现有设置。缺少兼容层或需要修复时，请先运行 [ReShade 官方完整 Add-on 安装器](https://reshade.me/)，选择实际游戏 EXE 和 Vulkan，完成安装后再运行 Nexus 安装入口。官方安装器使用自带 ReShade DLL，并非此 ZIP 中的自编 DLL。Nexus 不注册、覆盖或注销共享 Vulkan 层。对于相对路径与 SHA-256 均匹配 NR Nexus v0.9.0、v1.7.0 或 v1.8.0 正式发行包的文件，请核对列出的替换文件，输入 UPGRADE 明确确认升级；安装器保留原文件，卸载时可恢复旧版本。若提示其他或无法识别的组件存在冲突，请自行处理，安装器不会自动覆盖。安装后正常启动游戏；卸载指定游戏时双击 `Vulkan/Uninstall.cmd`，保留借用的 ReShade 宿主及玩家后续改动。Vulkan 无需复制或改名根目录的 `dxgi.dll`。
3. 安装或升级 Nexus 时整套一起复制：把 `renodx-dlss5.addon64` 和整个 `NR-Nexus/` 放进 ReShade 实际加载插件的目录，通常在游戏 EXE 旁；设了 `AddonPath` 时以该路径为准。保持包内目录结构和许可文件，不替换游戏自带 DLL。
   - **开发版可选。** 如需[调整 Present NR 顺序](#zh-present)，主包已将 `NR Nexus.fx` 放在 `reshade-shaders/Shaders/`。若 ReShade **设置 → 特效搜索路径**没有包含该目录（例如首次只复制 DLL 时可能只搜索游戏目录），将文件移到所列目录之一，或使用 Nexus 安装器。搜索路径内只保留一份。
4. 按 **Home → Add-ons → NR Nexus** 打开菜单。需要补足运动矢量、使用 Nexus DLAA 或依赖估算的补帧时，开启**光流估算**。到**版本与关于／诊断**核对版本及 Runtime，按 **F11** 查看 NR 和补帧状态。[快速上手](#zh-start)

需要离线查看时，可打开主包中的 `NR-Nexus-Guide·玩家指南.html`。

由 RHI 管理安装时，使用其备份或恢复功能，并核对实际游戏 EXE 与 `AddonPath`。将重复的 NR 插件移出生效目录。[RHI 指南](https://github.com/RankFTW/RHI/blob/main/docs/DETAILED_GUIDE.md)

#### 更新与维护

- **内置更新检查和下载（v0.6.4 及以后版本）**

  1. 在 NR Nexus 打开**版本与关于**，经典布局在面板底部，现代布局在**高级 → 开发与维护**。在这里手动检查新版，查看当前版本、最新正式版、发布时间（UTC）和基础排版的发布说明。也可查看原始 Markdown 或打开发行页。
  2. 默认在游戏启动时自动检查。检查成功后 24 小时内、失败后 1 小时内，再启动时会跳过自动检查。关闭此选项只影响后续自动请求，仍可手动检查。
  3. 有新版时，从这里下载 ZIP 并查看进度。ZIP 保留发行文件名，默认保存到当前插件所在的 Add-on 目录，也可自选文件夹。同名且大小一致的 ZIP 会直接复用，下载失败可重试。强制退出后留下的 `.nr-nexus.part` 文件可手动清理。下载完成后，按下方升级步骤手动安装。
- **升级。** 退出游戏，备份现有插件、配套文件和设置。一起更换 `renodx-dlss5.addon64` 与同一安装包内的整个配套文件夹。保留已有游戏 SR DLL、NVIDIA NR Runtime、配置及许可。使用统一 DLSS 超分或 Nexus DLAA 时，按第 5 步核对 SR DLL。检查 EXE 旁、自定义 `AddonPath` 和其他工具管理目录，避免同时加载两个版本。重启后核对实际加载的插件和 Runtime 版本。
- **卸载／恢复：** 关闭游戏，仅移除本次安装的 NR Nexus Add-on；独立的方案库与每游戏方案需自行备份或保留，见[存储位置](#zh-profile-details)。只有本次添加且无其他组件使用时才移除 Runtime；被替换文件用备份恢复，RHI 管理的文件优先通过对应恢复／卸载功能处理。需要回退时同时恢复匹配的插件与配置，不删除其他模组的文件。

![内置更新检查与下载](images/ui/updates-zh.webp)

*0.7.0-dev.1 开发界面示例；远端版本、目录和发布说明为演示内容。下载目录与已完成文件的保存位置可分别打开。*

<a id="zh-start"></a>
### 快速上手

1. 打开 ReShade 覆盖层，选择 **NR Nexus → 画质**，开启 **Neural Rendering**。默认 **F6** 可比较 NR 关／开。
2. 全新且兼容的空配置会尝试采用**均衡 Balanced：Present、B、1 层、67%**；已有配置保留。先查看选中的方案和实际参数，直接比较画面。需要手动排查时，再保存当前方案并改用 **1 层、Auto 模型、Upscaled（超分后）**，保留外观和高级兼容默认值；这条排查路径需要兼容的 DLSS SR 或 DLAA 输出。
3. 回到正常游玩画面，查看顶部状态；若提示等待、缺少运行时或资源，点击状态进入**诊断**，按提示处理。
4. 比较同一场景的静止和移动画面。想改变生成风格，调整**模型风格**；想控制生成后的亮暗、颜色和细节，开启**调整 NR 的外观**。
5. 将喜欢的配置存入**自定义方案**；按 **F11** 边玩边看 NR GPU 开销。

现代布局有**画质、叠层、补帧、诊断、高级**五个页签，经典布局可找同名分区。**管理方案**从画质页打开。全部展开／收起作用于本页或当前 Pass 的高级分组。一般参数会自动保存。更换模型、层数、位置或尺寸后，等画面稳定再比较。

<a id="zh-scenarios"></a>
#### 从你的目标开始

| 想做什么 | 从哪里开始 |
| --- | --- |
| 混搭两种独立外观 | 按[两层实例](#zh-two-pass-example)分别设置模型、外观和结果。 |
| 降低 NR 开销 | 先减少层数，再比较[工作分辨率](#zh-resolution)；使用 [GPU A/B](#zh-gpu-ab)。 |
| 保留并切换喜欢的设置 | 创建[自定义方案](#zh-presets)，需要分享时导出文件或复制分享文本。 |
| 将 FSR／XeSS 换成 DLSS，或调整原生 DLSS | [开启统一 DLSS 超分](#zh-unified-sr)。 |
| 给没有自带超分的游戏放大画面，或在原分辨率下去模糊 | [设置 NVIDIA RTX VSR](#zh-video-sr)。 |
| 给没有启用补帧的游戏加补帧 | [开启独立帧生成](#zh-estimated-guides-and-fg)。 |
| 在当前输出分辨率平滑边缘 | [使用 Nexus DLAA](#zh-estimated-guides-and-fg)。 |
| 沿用游戏或其他工具的补帧 | 保留原有设置，在[诊断](#zh-diagnostics)查看 NR 路径和补帧状态。 |
| 游戏没有可用的运动矢量或深度，仍想使用 NR | [将 Present 的「深度与运动」设为「可选」](#zh-estimated-guides-and-fg)。 |
| 画面过暗、过艳或有光晕 | 调[结果编辑](#zh-results)的压暗、颜色、限制或光晕抑制。 |
| 调乱后重新开始 | 使用[恢复默认](#zh-reset)，再逐项启用需要的效果。 |

<a id="zh-unified-sr"></a>
#### 用 DLSS 替换 FSR／XeSS，或调整游戏原生 DLSS

**默认关闭。** 先按[相应版本的安装说明](#zh-install)放好配套文件，再到**画质 → 处理与兼容性**开启**统一 DLSS 超分**。游戏内仍选 FSR 或 XeSS。在支持的路径上，DLSS 会接管超分，将结果写入游戏后续读取的图像。原生 DLSS 沿用游戏原来的调用，共用同一套设置。关闭 NR 也能使用。

- **DLSS 超分预设**用于选择模型。**自动**保留原选项，也可以指定 **J、K、L 或 M**。
- **上次超分**显示来源及实际输入、输出分辨率。**创建时的设置**显示交给 DLSS 的预设和档位。若提示等待生效，请在游戏内重新选择超分方式，或重启游戏。
- **NGX 报告的预设**显示 NGX 创建当前 DLSS 功能时报告的预设。**驱动已覆盖**针对整个游戏进程，例如请求 K 时，驱动可能实际指定 M。若预设未确认，部分游戏会在自己的日志中记录 `[SuperSampling] Override Reported: ModelPreset`。数值 10–13 对应 J–M，`Applied: Yes` 表示覆盖已生效。

![逐档渲染比例与 DLSS 预设反馈](images/ui/dlss-sr-zh.webp)

**设置渲染比例**

1. 只改一个档位时，保持**统一比例**关闭。在**编辑游戏档位**里选游戏正在使用的档位，例如**平衡**。这里选的是要编辑的比例，游戏内的选项不会跟着切换。
2. 把**渲染比例（平衡）**设为 **66.67%**。比例分别作用于宽和高。以 3840×2160 输出为例，50% 对应 1920×1080，66.67% 对应约 2560×1440。选**游戏默认**可取消这一档的修改，也可在 33.33% 到 100% 之间设置**自定义比例**。DLSS 模型预设单独设置。
3. 如需所有受支持档位共用一个比例，打开**统一比例**并设置**全局渲染比例**。关闭后恢复之前保存的各档比例。从旧版升级时，原档位仅用来选中编辑对象，需设置比例才会生效。
4. 在游戏里重新选择超分方式或重启，让游戏重新查询尺寸。看**上次超分**核对实际输入和输出。游戏在初始化时提供了档位信息，才会显示**游戏当前档位**。两个档位的建议尺寸相同时，游戏可能改用另一个档位。接管 XeSS 或 FSR 时，Nexus 会按实际输入尺寸匹配 DLSS 档位，因此**创建时的设置**可能与游戏档位不同。

游戏自行决定是否采纳建议尺寸。逐档和统一设置都会保留组件给出的动态分辨率上下限，目标超出范围时沿用原建议。有些游戏会缓存尺寸或自行计算比例。如果能确定目标且实际输入与之不同，面板会显示**目标渲染分辨率**。有对应记录时，还能在**上次尺寸查询**中查看该档位和输出分辨率下的原建议值与返回值。

- **DLSS 超分版本**显示上次成功执行超分时使用的运行库版本。接管 FSR／XeSS 和使用光流 DLAA 时，Nexus 自行初始化 NGX 会优先在 `NR-Nexus/` 中查找。游戏已初始化 NGX 时可能沿用游戏的运行库，NVIDIA 驱动也可能优先使用在线更新（OTA）的版本。显示**未报告**表示 Nexus 无法确认实际运行版本。

**FSR 2 兼容范围。** 支持独立版 FSR 2.0、2.1 和 2.2 已适配的公开 DX11、DX12 接口。v1.4.1 移除了虚幻引擎专用的 DX11 接法。《女鬼桥：开魂路》要用 DLSS 替换 FSR 2，请选 DX12。

**游戏实际采用的渲染分辨率。** 以下实测均保持 3840×2160 输出。表中的 DX12 场景使用新的比例设置验证，Vulkan 和 DX11 列出此前开发版实测的建议尺寸采纳情况。

| 游戏与接口 | 开启统一 DLSS 超分后的效果 |
| --- | --- |
| 《巫师 3》DX12 | 游戏内选 XeSS 平衡档，只把平衡调至 66.67%，DLSS 实际输入从 1920×1080 变为 2560×1440。原生 DLSS 平衡档设为 50% 时输入 1920×1080，开启 66.67% 的统一比例后为 2560×1440。 |
| 《女鬼桥：开魂路》DX12 | 只把 FSR 2 画质档设为 50%，输入从 2560×1440 改为 1920×1080。DLSS、NR 和独立 XeSS-FG 同时运行。 |
| 《博德之门 3》Vulkan | 性能档将原生 DLSS 的输入从 2560×1440 改为 1920×1080。游戏内选择 XeSS 时，DLSS 接管超分，但请求画质档后游戏仍以 1280×720 渲染。 |
| 《Luto》DX12 | 标题场景的原生 DLSS 默认输入 2562×1441。把画质档设为 50% 或 75% 时，实际输入分别为 1920×1080 和 2880×1620。游戏内选 FidelityFX Upscale 时，DLSS 接管了超分，但游戏收到 50% 的建议后仍以 2560×1440 渲染。 |
| 使用 Luma 的《迷失》DX11 | DLSS 接管了 FSR 3.1.2 超分。请求性能档后，这条路径和原生 DLSS 均收到完整的 4K 输入。 |

Nexus 适配了 DX11 下特定的 FSR 3.1.2 和 3.1.4 SDK 接口。Vulkan 下的 FidelityFX Upscale 和独立版 FSR 2 仍待游戏实测。DX11 暂不支持接管 XeSS。

游戏启动期间、遇到未适配的变体或缺少深度等必要输入时，游戏可继续使用原超分。光线重建和补帧各有独立设置。

<a id="zh-video-sr"></a>
#### 用 RTX VSR 放大游戏最终画面或去模糊

**默认关闭。** 官方主包已附带 NVIDIA RTX 视频超分辨率（VSR）。在兼容的 RTX 显卡上，关闭 NR、DLSS 超分、补帧和光流估算也能单独使用。VSR 会处理最终画面，包括文字、菜单和游戏 HUD。

1. 核对 [VSR 可选组件](#zh-install)，打开**画质 → 处理与兼容性 → NVIDIA RTX VSR**。
2. 选择**适配窗口或全屏**，按原宽高比放大画面。窗口或屏幕的宽和高都要大于游戏输出尺寸，否则 VSR 会在原分辨率下去模糊。选择**仅去模糊**则始终保持原分辨率。
3. 要实现 **1920×1080 → 3840×2160**，在游戏里选择 1080p，并使用 4K 窗口或屏幕。开启 VSR 或切换输出模式后重启游戏，在 **VSR 输出**查看实际尺寸。有些游戏降低内部渲染比例后仍输出 4K，这时 VSR 处理的就是 **4K → 4K**。

**Vulkan 窗口（实验性）。** 如果游戏仍输出 4K，可在**适配窗口或全屏**下调整 **Vulkan 输入比例**。默认 **100%** 保留游戏的选择，**50%** 则为 4K 窗口请求 1080p 画面。重启后查看实际尺寸。要减少游戏本身的渲染开销，游戏内的分辨率也要设为 1080p。这个选项会影响完整画面，文字和 HUD 可能损失细节。若游戏忽略请求或菜单点击错位，请恢复 **100%**。

![Vulkan 输入比例为 50%，VSR 在两层 Present NR 之间将 1080p 放大到 4K](images/ui/video-sr-zh.webp)

以下选项可在游戏中随时调整。

| 选项 | 调整建议 |
| --- | --- |
| **VSR 画质** | 默认 **2 档**。4K 原分辨率去模糊开销较高。RTX 5090 D 开发候选测试中，2 档／50% 的 4K 去模糊约 2.82 ms，1080p 放大至 4K 约 0.61 ms（不同输入，仅模型耗时）。GPU 余量不足时可先试 **1 档**或关闭去模糊。四档在放大时对应标准超分 1–4，在同分辨率下对应 Deblur 去模糊 12–15。 |
| **VSR 强度** | 默认 **50%**。想让轮廓更清晰可调高。细纹闪烁、文字过锐或颗粒明显时可调低。设为 **0%** 时模型仍会运行。要降低 GPU 负载，请调低 VSR 画质档位。 |
| **VSR 前的 NR 次数** | 将所有 NR 层设为 **Present**。默认 **0** 表示先执行 VSR。以两层为例，选 **1** 时依次运行 NR → VSR → NR，选 **2** 时最后执行 VSR。最多可设为 **4**，保存的值超过实际层数时按当前层数执行。 |

**VSR 输出**会显示 VSR 前后实际执行的 NR 次数。将鼠标悬停在结果上，可查看当前输出已接收的基础帧数。该计数不含生成帧，也不衡量屏幕实际刷新次数。关闭 VSR 可与普通缩放对比。保持关闭并重启游戏，可恢复游戏原有的输出路径。

在 DX11 或 DX12 游戏中使用 NVIDIA 补帧时，可以保留 **F11** 监控和 ReShade 帧率计数器，在 **F11** 中查看实际补帧倍率。这些叠层会与游戏画面一起处理，转动镜头时小字可能闪烁。

部分游戏在独占全屏下放大画面后，菜单点击位置可能与光标错开。可用键盘或手柄操作，或选择**仅去模糊**并重启游戏，保留原始尺寸。

**兼容性。** VSR 可用于 DX11 Bridge、DX12 和通过 DXGI 输出的 Vulkan，具体游戏与补帧组合仍在验证。Vulkan 原生 AMD FSR 补帧会接管输出，无法同时使用 VSR。重启后仍提示未接入时，可先关闭补帧再试。若提示组件不可用，请检查配套文件。VSR 正在准备、暂时繁忙、处理失败或不支持当前格式时，Nexus 会尝试普通缩放。

<a id="zh-estimated-guides-and-fg"></a>
#### 使用估算输入或开启独立帧生成

需要补足运动矢量或使用 Nexus DLAA 时，开启[光流估算](#zh-present)。配置中没有保存此项时，默认关闭。

- **为 NR 估算缺失输入。** 在 **NR Nexus → 画质 → 处理与兼容性**将 NR 处理位置选为 **Present**，再将 **深度与运动**设为**可选**（默认）。这让没有原生超分技术的兼容游戏也能用上 Present NR。在兼容的 DX11 Bridge、DX12 和 Vulkan 路径上，Nexus 优先使用与当前帧匹配的游戏数据，也可分别补足缺失的运动和深度。深度档位见[处理位置与 Present](#zh-present)。到 **诊断 → 资源与兼容性 → 深度与运动**可查看游戏数据、中性输入和估算各用了多少帧。
- **开启独立补帧。** 打开 **NR Nexus → 补帧**，开启**独立帧生成**。可选 AMD FSR；兼容的 DX11 Bridge 和 DX12 窗口也可选 Intel XeSS-FG 或 [NVIDIA VFG](#zh-nvidia-vfg)。VFG 无需开启光流估算。新配置默认选 **NVIDIA DLSS MFG** 的 **XeSS-FG** 模型，适用于兼容的 DX11 Bridge、DX12 和 Vulkan 窗口。此引擎不可用时，请改选系统支持的引擎，例如 Vulkan 下的 AMD FSR。为原先未启用补帧的窗口开启，或更换后端时，需重启游戏。随后查看**当前呈现者**、**当前窗口**和**补帧引擎 → 本局**。独立补帧默认关闭，关闭 NR 时也能使用。使用默认的 Nexus FG 输入时，已有的游戏或外部补帧继续负责出画。[补帧控件](#zh-frame-generation)
- **用 Nexus DLAA 平滑边缘。** 在兼容游戏中关闭其他时域超分和 DLAA，再到 **画质 → 处理与兼容性**开启 **DLAA（估算运动）**。它默认关闭，以当前输出分辨率处理，关掉 NR 和独立补帧也能使用。按[安装步骤](#zh-install)准备随包的 DLSS SR DLL。

### 日常操作

<a id="zh-quality"></a>
#### 画质：模型、位置与外观

![画质页的核心画质与处理入口](images/ui/quality-zh.webp)

*界面示意；详见[自适应分辨率](#zh-resolution)和[隔帧编辑复用](#zh-edit-reuse)。*

用 **Neural Rendering／F6** 比较关／开。**Auto** 是未应用方案时的基础模型默认值；兼容的 **310.9.16.0** 运行时支持 **A（Legacy）／B（Small FP8）**，可比较两者外观和成本。

顶部保留 F6 开关与六个快速方案，画质页分为三个常开区：**核心画质**按模型、强度、工作分辨率／比例与上采样排列，并显示第 1 层当前尺寸证据；**处理与兼容性**包含**介入点（Hook point，即处理位置）**，Present 下显示深度／运动与 HUD 选项，低频 HDR 选项折叠，FG 控件归[补帧](#zh-frame-generation)页；**外观与结果**常显模型风格等常用控件，结果的四个高级分组继续按需展开。

按用途选择位置：**Upscaled** 在 DLSS 超分后处理，适合先比较 NR 外观。**Render** 在 DLSS 放大前处理，可比较较小输入的成本；**Present** 在送显阶段处理游戏已完成的画面。Ray Reconstruction 开启时，Render 使用兼容的 Upscaled 路径。Present 默认保留 HUD，仍受影响时可比较 UI 修正或改用 Upscaled。

**风格、局部色调、模型结构、人物／皮肤**决定模型生成的外观；**调整 NR 的外观**塑造它生成的结果，两组控件可配合使用。各项默认值见[参数参考](#zh-parameters)。

<a id="zh-frame-generation"></a>
#### 补帧：查看所选引擎和当前窗口

使用独立**补帧**页签，分开显示已保存的设置与当前窗口实际接入的引擎。更换引擎，或窗口创建时未装配补帧而现在开启，需要重启游戏。对应控件会持续提示，改回当前值或新窗口采用设置后才撤下。若游戏或 OptiScaler 已经负责出画，**向外部补帧提供输入**只控制 Nexus 在可用路径上的供帧。**已向外部补帧提交输入**表示 Nexus 已经提交，外部补帧方是否使用、生成画面是否实际显示仍未确认。

**驱动 G-SYNC、驱动垂直同步和驱动帧率限制。** NVIDIA 显卡上，所有补帧后端均可在补帧页调整这三项设置，写入当前游戏的 NVIDIA 驱动配置，不修改驱动全局设置。若配置包含多个可执行文件，这些文件共享这三项设置。G-SYNC 可选开启和关闭；开启允许游戏在显示器已启用 G-SYNC 时使用该功能，不会为系统全局启用 G-SYNC。垂直同步可选继承全局、由应用程序控制、强制关闭、强制开启或快速同步。驱动帧率限制可选继承全局、关闭、VRR 上限或自定义（20–1000 FPS）。选择继承全局会移除游戏专用的覆盖值，恢复驱动默认值：通常继承全局设置；若 NVIDIA 已为此游戏预设了默认值，则恢复该默认值。使用 DLSS MFG 时，建议在兼容显示器上开启 G-SYNC 和驱动垂直同步，并根据显示器设置合适的驱动帧率上限。如设置未生效，请重启游戏。独立 XeSS-FG 和独立 VFG 原有的 Nexus 帧率限制保持独立，不会被驱动限帧替代。

**菜单和预渲染过场。** 在兼容的呈现路径中，独立补帧可用估算光流处理菜单和预渲染过场。《Mafia: Definitive Edition》的菜单和预渲染过场已实测可补帧；可按 **F11** 查看当前场景的补帧状态。

**核对 HDR 亮度（开发版）。** 把 Lilium HDR Analysis 放在 [Present NR](#zh-present) 和亮度、黑位调整之后，可以测量这些处理叠加后的结果。要看 NR 的输入，把仪表移到 **NR Nexus** 正上方，此时 NR 也可能处理仪表文字。读数对应列表中该位置的画面，后续叠层和生成帧不在测量范围内。

新配置默认选 **NVIDIA DLSS MFG** 的 **XeSS-FG** 模型，已保存的选择不变。DLSS MFG 不可用时请选择其他兼容引擎；Vulkan 下可选择 **AMD FSR**，需要开启光流估算。NVIDIA DLSS MFG 的 **DLSS-G** 和 **XeSS-FG** 模型可以使用游戏超分提供的同帧运动矢量和深度，缺少输入时可开启估算。独立补帧默认关闭。

**NVIDIA DLSS MFG。** 在**补帧引擎**选 NVIDIA DLSS MFG，再选 **DLSS-G** 或 **XeSS-FG** 模型。显卡、驱动和 DLSS-G 运行库支持时，两者均可选 2×–6×，默认 3×（每帧插两张）。改选引擎或模型后重启游戏；输出生效后，可在兼容的 DX11 Bridge、DX12 和 Vulkan 路径中直接调整**补帧倍率**。DX11 Bridge 和 Vulkan 使用 **Nexus FG**，DX12 也支持下文的游戏原生输入。**本局**显示已确认的模型和倍率；切换中可能显示待确认，或短暂只显示基础帧。

**用 Streamline 为 NVIDIA VFG 排帧。** 此模型支持兼容的 DX11 Bridge、DX12 和 Vulkan 路径，使用 **Nexus FG** 输入。先关闭游戏内补帧。将**补帧输入**设为 **Nexus FG**，**补帧引擎**选 **NVIDIA DLSS MFG**，再将 **NVIDIA DLSS MFG 模型**设为 **NVIDIA VFG**。开启补帧并重启游戏。生效后，可在游戏中手动调整**补帧倍率**，可选范围由设备决定（2×–6×）。

VFG 只用相邻两张颜色帧生成插帧，无需开启光流或深度估算。Nexus 使用自带的 Streamline 排帧，并为运动矢量和深度分别标记一张固定的 1×1 占位纹理。**NVIDIA VFG 模型**控制画质，此设置与[独立 NVIDIA VFG 引擎](#zh-nvidia-vfg)共用。需要动态倍率、scRGB HDR、Nexus 排帧或 NVIDIA 驱动排帧时，选择独立引擎。

例如，驱动将总输出限制在 116 FPS，完整 3× 补帧达到这个上限时，游戏基础帧率约为 39 FPS（116 ÷ 3）。如果操作感觉迟缓，可在同一场景降到 2×，对比操作响应。

**NVIDIA Reflex 与输入延迟。** 选择 **Nexus FG** 并使用内置 Streamline 输出时，即使游戏没有自带的 Reflex 选项，Nexus 也可以使用 Reflex。若游戏在独立线程上读取 Windows 输入，Nexus 可利用渲染本来就要等待的时间，自动让游戏稍晚采样。独立 NVIDIA VFG 也可利用排帧时已有的等待进行这项调整。由游戏控制 Streamline 输出时，保留游戏的 Reflex 调度。由 Nexus 接管输出时，等待也交给 Nexus，游戏和 Nexus 各自处理延迟探针。请避免同时开启其他 Reflex 注入工具或叠加多处限帧。

在兼容游戏中，可通过 NVIDIA **Alt+R** 叠层或 FrameView 查看 PC 延迟估计值。Nexus 可以根据几次间隔开的镜头移动校准输入对应的帧。根据模型和可用数据，Nexus 会参考运动矢量，或对比相邻游戏帧中一小块画面的变化。即使转镜响应更快，校准后的读数也可能增加一个基础帧的时间。插帧可能早于对应的游戏帧显示。游戏和 Nexus 同时报告延迟时，统计工具可能混用两边的样本。读数缺失或显示 0 毫秒时，工具没有可用样本。比较转镜响应时，请保持场景、基础帧率和输出帧率相同。

**开发者推荐设置**

显示器支持 G-SYNC 时，在 NVIDIA 驱动中开启 G-SYNC 和垂直同步，帧率上限设在刷新率稍下方，例如 120 Hz 屏幕可先试 116 FPS。只开启一处限帧。也可在 Nexus 的「补帧」页为当前游戏单独调整这三项驱动设置。

1. **游戏没有原生超分。** DX11 游戏先查 [Luma 官方游戏列表](https://github.com/Filoppi/Luma-Framework/wiki/Mods-List)。如果有能为该游戏提供 DLSS 的兼容插件，先开启 DLSS，再按下一种方案设置。没有的话，在「画质」开启 **NVIDIA 光流估算**和 **NR**，把「介入点」选成**呈现（Present）**。开启 **NVIDIA RTX VSR** 可放大低分辨率画面；按需选择**仅去模糊**，注意 4K 去模糊开销较高。到「补帧」把「补帧输入」选成 **Nexus FG**，「补帧引擎」选成 **NVIDIA DLSS MFG**，「模型」选成 **NVIDIA VFG**。这里的光流供 NR 使用，VFG 本身不需要光流。
2. **游戏有超分，但没有自带补帧。** 游戏使用支持的 FSR 或 XeSS 时，保留游戏里的选项，在 Nexus 开启 **DLSS 超分**。如果已在使用 DLSS，就继续沿用。在「画质」开启 **NR**，把「介入点」选成**呈现（Present）**。到「补帧」把「补帧输入」选成 **Nexus FG**，「补帧引擎」选成 **NVIDIA DLSS MFG**，「模型」选成 **XeSS-FG**。
3. **游戏有兼容的原生补帧（DX12）。** 先在游戏内开启补帧。在 Nexus 开启 **NR**，把「介入点」选成**呈现（Present）**。到「补帧」，在「补帧输入」选择与游戏对应的选项（例如 **DLSS-G**），把「补帧引擎」选成 **NVIDIA DLSS MFG**，「模型」选成 **XeSS-FG**。直接使用游戏提供的输入，无需光流估算。

在 Nexus 打开「补帧」开关。更改补帧输入、引擎、模型或 VSR 输出模式后重启游戏，再通过「本局」和 **F11** 查看是否生效。

**给游戏自带的补帧换引擎（DX12）。** **补帧输入**决定从哪里取运动矢量和深度，**补帧引擎**决定由谁生成插帧。旧配置默认使用 **Nexus FG**，这种模式请关闭游戏内补帧。

1. 要使用原生输入，先在游戏内开启补帧。到 Nexus 选择 **Intel XeSS-FG** 或 **NVIDIA DLSS MFG**（DLSS-G 或 XeSS-FG 模型）作为引擎，再选对应的输入：**DLSS-G**（Streamline 2）、**FSR FG**（FidelityFX API）、**FSR 3.0 FG**（旧版 SDK）或 **XeSS-FG**。可选项取决于识别到的游戏接口和所选引擎。
2. 开启**补帧**、选择**补帧倍率**，重启以应用所选引擎与输入。两边的倍率不叠加，此类输入无需光流估算。**NVIDIA DLSS MFG** 接兼容的游戏原生 **DLSS-G** 时，两种模型均可沿用游戏的 Streamline 和由游戏控制的 Reflex。选 DLSS-G 模型会保留游戏原有生成，倍率由 Nexus 控制；选 XeSS-FG 模型才改用 Intel 生成插帧。其他已支持输入使用 Nexus 自带的 Streamline 输出。**独立 Intel XeSS-FG** 接 DLSS-G 时，Streamline 保持由游戏使用，Nexus 走其他排帧方式。
3. 查看**本局**显示的实际输入和引擎。接管后，如果当帧缺少匹配的运动矢量和深度，就只显示基础帧。要换回原来的模式，选择 **Nexus FG**，关闭游戏内补帧并重启。

DX12 下，四种游戏原生输入均已实测 Intel XeSS-FG 3×。DX11 和 Vulkan 仅支持 **Nexus FG** 输入；使用 AMD FSR 或 NVIDIA VFG 引擎时，输入也只能是 **Nexus FG**。

使用 **DLSS-G → Intel XeSS-FG** 时，**用 XeLL 替代 Reflex（实验性）**默认关闭。要体验此选项，请打开它，同时在游戏里开启 NVIDIA Reflex，然后重启游戏。PC 延迟统计照常。《巫师 3》对照实测未观察到延迟下降。XeLL 不使用 Reflex Boost；游戏通过 Reflex 自行限帧时，仍由 Reflex 等待。

**《巫师3》**：如果打开游戏自带的 XeSS-FG 后只剩原画、没有插帧，请在 Nexus 中将补帧输入选为 **XeSS-FG**，引擎选为 **Intel XeSS-FG**，开启补帧并重启游戏。

**使用游戏的运动矢量和深度。** 使用 DirectX 时，先关闭估算，再选 Intel XeSS-FG 或 AMD FSR，开启**独立帧生成**。旧版保存的开关可能需要重新开启。此时只有运动矢量和深度都与画面匹配的帧才能补帧。希望 Nexus 补足缺失输入时，开启估算。早期发行版使用这两种引擎时，请先开启估算。NVIDIA VFG 使用前后两张颜色图，无需运动矢量和深度。

DX12 下，Nexus 会自动将游戏提供的运动矢量和深度与主画面匹配。如果后处理让对应关系难以追踪，Nexus 会核对场景画面是否匹配。对同一来源，近期的匹配结果可短时间复用，无需逐帧比图。关闭估算后，匹配无法确认时只显示游戏原帧。

《女鬼桥：开魂路》在 DX12 下已由 DLSS 接管 FSR 2，NR 使用了游戏提供的运动矢量和深度，独立 Intel XeSS-FG（XeMFG）也用这两项输入生成并显示了插帧。在 DX12 的《仙剑奇侠传七》和 DX11 使用 Luma 的《迷失》中，独立 XeSS-FG 也已用游戏的运动矢量和深度生成并显示插帧。

如果没有补帧，请查看**当前窗口**和**运动矢量**。使用 XeSS-FG 时请选窗口或无边框模式，独占全屏时 Nexus 保留基础帧。即使关闭了游戏内补帧，游戏插件仍可能负责出画。例如《巫师 3》的 DLSS-G 插件可能继续占用交换链。请只让一个补帧引擎负责出画。

**补帧输出上限（FPS）**设置基础帧和生成帧的合计上限，适用于独立 AMD FSR、Intel XeSS-FG 和 NVIDIA VFG。选 4× 并填 104 FPS，每秒 26 张游戏基础帧即可供满，游戏自带的限帧可以关闭。AMD FSR 每张基础帧最多补一张。渲染跟不上或插帧晚到时，实际出屏帧率会更低。按 Enter 保存，保存 **0** 可解除 Nexus 限帧。在这里保存数值前，旧 XeLL 上限仍只适用于 XeSS-FG。**本局输出上限**在确认后显示实际限帧方，窗口实测帧率另行显示。

**帧队列方案**用于选择谁为 Intel XeSS-FG 排帧。NVIDIA 控制面板的**最大帧速率**由游戏的驱动配置单独控制。2× 由 Nexus 排帧。独立的 2× 实验性择时开关保留原有设置，修改后重启游戏生效。

在兼容的 NVIDIA DX11 Bridge 或 DX12 窗口下，3× 及以上可选择 **NVIDIA 驱动优先**。驱动拒绝某一批时，Intel SDK 可接手排帧。切换倍率后，如果 SDK 无法恢复直接送显，Nexus 可接收并呈现 SDK 生成的帧。单选 **Intel SDK** 或 **NVIDIA 驱动** 会指定该排帧方；所选路径不可用时，游戏继续显示基础帧。下方的**当前排帧方**显示最近一批实际提交插帧的归属。切回 2× 会保留高倍率偏好。

3× 及以上还可选择 **Nexus 排帧**。Intel 负责生成插帧，Nexus 为每张插帧和随后的游戏基础帧逐张安排送显。

**补帧倍率**按所选引擎显示。AMD FSR 固定 2×，独立 Intel XeSS-FG 可选 2×–6×，NVIDIA VFG 可选 2×–8×；实际可用档位取决于兼容性。NVIDIA DLSS MFG 的倍率见上文。独立 Intel XeSS-FG 在 DX11 Bridge 和 DX12 可在游玩中切换倍率，无需更改补帧输入，自动倍率也能选择 5×、6×。DX11 Bridge 使用 Nexus FG，DX12 也支持上面列出的四种游戏输入。**本局**显示最近确认的输出；切换中可能短暂只显示基础帧，新档被拒绝时可恢复上一个倍率。更换引擎仍需重启。

使用 **XeSS-FG** 时，建议在显卡驱动或 RTSS 中将帧率上限设为**比显示器刷新率低 3–4 FPS**，并**开启垂直同步**，以获得最佳体验。例如，120 Hz 显示器可设为 116–117 FPS。选择 **NVIDIA 驱动优先**或 **NVIDIA 驱动**时，开启游戏内垂直同步也会尝试驱动排帧。按 F11 可查看最近一批已确认的插帧实际由谁排帧。

使用**独立 NVIDIA VFG 引擎**时，建议关闭游戏内垂直同步。默认使用 **Nexus 排帧**，用 Nexus 的 **补帧输出上限（FPS）** 限帧，不用驱动或 RTSS 限帧。开启 **NVIDIA 驱动优先** 时，如需限帧，用 NVIDIA 控制面板的「最大帧率」，Nexus 上限填 0。Nexus 上限按基础帧和插帧合计，填 0 表示 Nexus 不限帧。

**F11** 的补帧栏显示 XeSS-FG 倍率和最近确认的排帧方。使用 VFG 时，当前窗口成功接纳该档第一张插帧后显示生效倍率。新档仍在等待可归属的插帧时显示**待确认**。

**DX11 拷贝排序（实验性）**有独立开关，默认关闭。对启用实验性送显的 DX11 Bridge 独立 XeSS-FG 2×，在关闭游戏垂直同步且旧版 XeLL 上限未启用时，它会调整拷贝排队时机，可减少部分游戏的复制长等待。帧节奏和转镜手感因游戏而异，修改后重启。

**XeSS-FG 送显队列优先级**用于开启异步送显的独立 XeSS-FG 2×。默认**常规**，按游戏保存，重启生效。高优先级不可用时尝试常规；独立队列不可用时沿用原队列。实测《女鬼桥：开魂路》（DX11）的间隔更均匀，《迷失》的间隔波动则增大。

Intel 引擎需要与当前游戏帧匹配的相机和运动输入。仅缺深度时使用固定平面。其他必要输入缺失时，游戏继续显示基础帧。开启 Home 或 F11 时，还需要窗口能提供独立的宿主界面图层。游戏兼容性与 HDR 界面输出仍在验证。

**AMD FSR 帧节奏**调节 Nexus 自有 FSR 的出画时机。Vulkan 可调**帧节奏预留时间**（默认 **0.1 毫秒**，可调 0–1）和**帧节奏波动系数**（默认 **0.1**，可调 0–1）。DX11 和 DX12 另可调**允许混合休眠**（默认关）、**混合忙等**（默认 2 个计时器单位，可调 0–10，启用混合休眠后生效）、**通过栅栏事件等待**（默认关）。FSR 运行中修改，待它停止后应用。关闭再开启，或按窗口要求重启游戏，然后查看是否**已应用于当前窗口**。

**F11** 按取数来源标注帧率。Nexus 接管时，**提交帧率**统计当前呈现链接纳的基础帧和插帧。首个样本到来前显示横线，有效采样期间未接纳新帧则显示 0。使用 OptiScaler 等外部 XeFG 时，有 Intel 回报就显示它的提交帧率。**游戏帧率**使用游戏自身的帧率。XeSS-FG 的显示时间可看下方的**实显帧间隔**。

使用独立 XeSS-FG 时，打开 **F11** 或**补帧**页并取得足够的 Windows 显示反馈后，可以查看**实显帧间隔**。P50 和 P95 根据基础帧和插帧的相邻出屏时间计算。

高倍率下若觉得操作迟缓，可保持输出帧率上限不变，试着调低倍率。只要显卡能渲染更多基础帧，游戏就有更多机会响应输入。

<a id="zh-nvidia-vfg"></a>
##### NVIDIA VFG

独立 NVIDIA VFG 引擎用相邻两张颜色帧生成中间画面，并在游戏原窗口呈现，关闭光流估算也可运行。适用于 Windows x64 下兼容的 DirectX 12 和 DX11 Bridge 窗口，游戏渲染和呈现须使用同一块 NVIDIA Ada 或 Blackwell GPU。支持的单采样格式包括 8 位 RGBA8 或 BGRA8 SDR、10 位 RGB10A2 SDR 或 HDR10，以及 FP16 scRGB HDR。

1. 按[安装说明](#zh-install)放好主包，在插件旁对应版本的配套文件夹内保留 `nvidia-vfg/nvvfx/libs` 目录结构。主包已带运行库和模型，不用另装 SDK 或手填路径。
2. 在 **NR Nexus → 补帧**选择 **NVIDIA VFG** 引擎（`NRIndependentFGBackend=2`），开启**独立帧生成**，然后重启游戏。
3. 设置**补帧倍率**（`NRIndependentVFGMultiplier`，默认 **2×**）和 **NVIDIA VFG 模型**（`NRIndependentVFGModel`）。模型可选**低（0）**、**中（1，默认）**或**高（2）**。首轮运行验证覆盖 2×–4×。在**本局**查看实际生效的设置。

**动态倍率。** 在 VFG 或 XeSS-FG 的**补帧倍率**中选择**动态**。两个后端各自记住最高倍率和固定档，最低自动选择 **2×**。**目标输出帧率**可手填，也可留为**自动**。它只影响选档，开启**同时用作 Nexus 限帧**才会联动限帧。各后端的开关默认关闭。自动只采用已确认的输出参考。驱动已配置或确认正在限帧时，Nexus 不会叠加联动限帧。原独立上限会保留，关掉联动或返回固定倍率后继续使用。用驱动或 RTSS 限帧时，请关闭联动。**本局**显示已确认的倍率，也会提示暂时只交付基础帧。XeSS-FG 在 2× 沿用原 2× 路径，更高倍率沿用所选高倍排帧方案。选择固定档即可退出动态。

**帧队列方案**默认用 **Nexus 排帧**。3× 及更高倍率可选择 **NVIDIA 驱动优先**，条件允许时由驱动接管。2× 由 Nexus 排帧，原有高倍率偏好不变。两种方式都由 NVIDIA VFG 生成插帧。驱动接管时由驱动安排同组画面的送显间距；Nexus 仍遵循所设输出上限，驱动无法接管时恢复自身排帧。F11 详细模式的**帧生成**栏显示最近一次插帧由谁负责排帧。该选项不会改变 NVIDIA 控制面板里的「最大帧率」。

VFG 使用 10 位 PQ 生成 HDR 中间帧。在 scRGB 模式下，Nexus 将输入转换为 PQ，再将生成帧转换回 FP16 scRGB 呈现。游戏基础帧保留原始 HDR 信号，缺少 VFG 组件或某一帧无法生成时仍继续显示。HDR10 插帧已在 DirectX 12 和 DX11 Bridge 游戏中观察到实际出屏。scRGB 已在 DirectX 12 测试窗口验证。

在 4K 多 Pass NR 下，VFG 可能让屏幕显示更多帧，同时降低游戏基础帧率并推迟游戏帧出屏。若画面不够连贯或操作变迟缓，可尝试降低倍率，并在同一场景与关闭独立帧生成时对照。

**高级 SDK 路径覆盖。** 使用另行安装的 SDK 时，填写 SDK 根目录或 `nvvfx` 所在父目录的绝对路径。Nexus 优先使用游戏启动环境变量 `NR_NEXUS_VFG_SDK_DIR`，其次是游戏的 `ReShade.ini` 中 `[RenoDX.DLSS5]` 下的 `NRIndependentVFGSdkDirectory`，两项均未设置时使用包内运行时。

<a id="zh-multipass"></a>
#### 叠层：组合最多四层

![叠层页完整界面](images/ui/multipass-zh.webp)

叠层数 **1–4** 包含第 1 层，后一层处理前一层的结果：

输入 → 第 1 层模型＋结果编辑 → 第 2 层模型＋结果编辑 → … → 输出

点击节点选择要编辑的层。第 1 层与画质页共用设置；第 2–4 层的模型可继承主模型，外观和结果则分别独立选择继承第 1 层，均不是继承上一层。工作分辨率可继承基础分辨率；只有 Stage 的“与上一层相同”跟随上一 Pass。可以同模型不同外观，也可以不同模型共享结果编辑。增加层数会增加 GPU 工作并叠加颜色和光晕变化，建议从两层开始。

叠层页分为**执行链**总览和醒目的**正在编辑 Pass N**，编辑区按**运行设置、外观与继承、结果**分组。节点显示配置阶段、解析模型和工作分辨率比例；各层实际工作尺寸紧邻参数，没有当前有效数据时显示“待确认”。**全部展开／全部收起**作用于本页或当前 Pass 的高级分组，常用设置始终可见；切换 Pass 会保留各层的折叠选择。展开**时域稳定**即可调整 NR 改变量的平滑方式，关闭结果调整时也可使用。

<a id="zh-two-pass-example"></a>
##### 实例：自然底层＋电影感第二层

1. 先保存当前方案。开启游戏兼容的 DLSS SR／DLAA，将画质页位置设为 **Upscaled**，基础尺寸设为 **100%**，在叠层页将层数设为 **2**；第 2 层阶段选“与上一层相同”、尺寸继承基础。
2. 选择**第 1 层**，模型选 **A**，风格选**自然**。开启本层**调整 NR 的外观**，按喜好调整高光。
3. 选择**第 2 层**，模型选 **B**，关闭**继承第 1 层外观**和**继承第 1 层结果设置**。
4. 为第 2 层选**电影感**，开启本层**调整 NR 的外观**，再调细节或光晕抑制。两层现在各有自己的生成风格和输出编辑。
5. 想共享一部分时，只重新开启对应继承。例如共享外观，保留第 2 层独立结果；**继承主模型**则只控制模型。
6. 等画面稳定，比较 F6 关／开及一层／两层，检查脸部、植被、亮边和运动，满意后保存自定义方案。

A/B 示例需要 310.9.16.0，其他兼容运行时也可使用同模型两层组合。关闭继承显示该层**已保存的独立值**，不会自动复制第 1 层编辑；重新继承或减少层数会保留独立值，之后可继续使用。

##### 逐层处理位置

想在超分前后分别处理，可在支持的 DX11 Bridge／DX12 路径尝试 **Render A → 游戏 DLSS SR／DLAA → Upscaled B**：

1. 开启游戏兼容的 DLSS SR／DLAA，将画质页处理位置设为 **Render**，叠层数设为 **2**。
2. 第 1 层选 A；第 2 层阶段选 **Upscaled**、模型选 B，按需分别设置外观与结果。
3. 若变更会连带调整其他层，检查整链预览后确认；取消保留原链，应用后可使用提供的撤销。
4. 回到游戏，确认诊断中的实际阶段、尺寸和运行状态，再用 F6 比较。该受支持链可与原生 DLSS FG／MFG 或 XeFG 协同，仍需满足当前资源和路径条件。

第 2–4 层可选**与上一层相同／Render／Upscaled／Present**。阶段只能向后排列；顺序合法仍须满足[兼容性表](#zh-paths)，不能据此任意组合三阶段。停用的层保留各自设置；重新启用时若阶段冲突，会先预览必要的阶段调整，确认后生效。

<a id="zh-resolution"></a>
##### 独立工作分辨率

用较小尺寸运行某一层，再重建到输出尺寸，可在细节与成本间取舍，游戏 DLSS 分辨率保持不变。

1. 在**画质**或**第 1 层**设基础分辨率：100／67／58／50%，或用 **33–100%** 滑条微调。
2. 选择第 2–4 层，在**工作分辨率**中选择**固定比例**及所需比例；也可选**跟随输入**。Present 双层也可直接点击第 2 层的同尺寸比例按钮，一次设置固定模式和比例。
3. 比如比较 **第 1 层 100% → 第 2 层 67%** 与两层 100%，保持其余模型、外观和结果相同。
4. 查看尺寸区的实际尺寸及诊断 GPU 开销，检查边缘、细节和移动画面。

“继承基础”取画质页／第 1 层，**不是上一层比例**。“跟随输入”使用可用引导尺寸，缺少引导时用保存比例；上采样全链共享。要在 Present + FG 使用两层 67%，将基础比例设为 67%，第 2 层设为继承基础。若旧设置的第 2 层固定为 100%，选择基础比例或两层后，在确认框中点击“让其他层继承基础分辨率”，即可统一应用；取消不会更改设置，撤销／重做作用于整次操作。也可先手动将第 2 层设为继承基础，再更改基础比例；独立比例的保存值会保留。

DX11／DX12 支持跨 Render／Upscaled 阶段独立尺寸，以及同一 Render 或 Upscaled 阶段的两层不同尺寸。普通 Present 两层实际尺寸相同时（例如均固定为 50%）可配合 FG；尺寸不同时需插件明确确认 FG 已关闭，未知或开启时会拒绝。同阶段三层以上要求实际工作尺寸一致。Pre-FG 两层不同尺寸与 Vulkan 独立尺寸**暂不支持**，详见[兼容性表](#zh-paths)。

<a id="zh-presets"></a>
#### 方案管理：保存、切换与分享

画质页提供每游戏六个 **Profile／Slot（快速方案／槽位）**：三个官方槽和三个自定义槽，以及共享**方案库**。槽位按游戏保存，用于随手切换；方案库在本机的不同游戏间共享，可保存一套或多套精调配置，换游戏后导入并一键应用复用，也能备份和分享。

| 想做什么 | 操作 |
| --- | --- |
| 使用已有方案 | 左键点击有内容的槽位，应用它管理的 NR 设置。 |
| 保存当前设置 | 左键空自定义槽，选“将当前设置保存为此方案”；之后编辑选中方案会自动保存，留意保存状态。 |
| 从官方方案开始 | 选择轻量／均衡／极致，或创建自定义方案时选“从官方方案复制”。 |
| 命名或更换自定义内容 | 右键自定义槽，选重命名、从官方复制、导入或清空；也可进入“管理方案”。 |
| 恢复官方设置 | 右键官方槽，确认“恢复官方默认”；各官方槽分别保存个人修改。 |
| 撤销 | 使用可用的“撤销方案操作”；导入还有独立的“撤销上次导入”。 |
| 管理更多文件 | 点“管理方案”，搜索并选中文件，再查看、重命名、复制或删除。 |

官方起点为**轻量：Render、B、1 层、75%；均衡：Present、B、1 层、67%；极致：Present A → Present B、2 层，均为 100%**。极致第 1 层使用**电影感**、第 2 层使用默认风格；两层分别启用角色遮罩，角色／皮肤为 **0.80／0.50**。名称便于选择，可继续调整；兼容的新建空配置可自动采用均衡，已有设置保留。

**保存／导出：** 在方案库点“保存方案”，输入名称；默认范围“画质＋叠层”。点“保存方案到方案库”写入本地，或“复制分享文本”。另存时展开“导出文件”，选路径后再点“导出方案文件”；覆盖须确认。槽位直接导出使用其已保存内容，包括官方槽的个人修改。

**导入／应用：** 换游戏后在方案库选中已保存配置，点“预览所选方案”，检查差异后点“确认并应用方案”。外部方案用“导入方案”选择 JSON 文件或粘贴分享文本；也可先存入自定义槽，再选择该槽应用。覆盖已有内容及导入完整备份需确认。

![保存方案](images/ui/presets-zh.webp)

*方案保存与 F11 监视器的生产 UI 离屏示例。填写名称后可保存、导出文件或复制分享文本；监视器数值为合成数据。*

槽位编辑自动保存，独立库文件需主动保存。窗口可拖缩，X 或窗口有焦点且未编辑文字时按 Esc 关闭；会话草稿保留，关闭不会自动保存或应用导入。

中文输入异常时，点字段标题旁**键盘按钮**，或右键文字框选**辅助输入…**，在 Windows 编辑窗输入后点“应用”，再按原流程保存。区域提示中的键盘图形仅作说明。文件范围、保存异常及缺字处理见[高级参考](#zh-profile-details)和[常见问题](#zh-status)。

<a id="zh-diagnostics"></a>
#### 诊断与运行监视器

诊断集中显示 NR 状态、原因、工作尺寸、GPU 开销和反馈入口。先解决状态问题，再比较性能；需要细节时展开**详细诊断**。

##### F11 常驻性能 HUD

- **F11** 显示／隐藏，在**高级 → 快捷键与截图**可改绑定，监视器标题显示实际按键。首次默认隐藏；之后按本游戏记住最近的显示选择，下次启动自动恢复。关闭主菜单后是否常驻由**高级 → 运行时监视器**控制。
- **F8** 默认循环精简、详细、精简＋趋势、详细＋趋势四种模式；可改绑或取消。F8 与宿主快捷键冲突时会提示，不会屏蔽游戏或 Steam 输入。
- 游戏中不接收鼠标或键盘输入；按 **Home** 打开 ReShade 主菜单后可拖动、缩放、锁定位置与尺寸。拖动后记忆自定义位置。
- **精简／详细（Compact／Details）**显示 NR 状态、GPU 开销、帧率和 FG 状态；详细视图增加逐层开销与异常。切换视图或趋势时自动适应一次，手动缩放后保留尺寸偏好；也可主动点击**适应内容**。逐层链显示渲染、超分后、呈现等位置、模型配置和实际尺寸。两种视图均可选开**趋势（Trends）**，查看最近 **10／30／60 秒**，并选择帧率、帧间隔（ms）、NR GPU 或各 Pass GPU 曲线。
- Nexus 接管输出、或当前窗口取得有效的第三方 XeFG 计数时，F11 的**游戏帧率**数值包含插帧；悬停可看来源。帧率趋势仍用游戏 **Present** 的节奏，不使用 SDK 总数。帧间隔曲线保留实际回调间隔，缺少时可回退到 ImGui 节奏；GPU 曲线使用已完成的计时样本，以 **50 ms** 分桶并保留峰值，缺测时留空。
- 切换介入点、Pass 数量、模型或工作比例时，趋势会记录新的配置代次并保留前一段有效历史；无效区间显示为空缺，不把旧 GPU 样本当作当前配置。
- **高级 → 运行时监视器**可设置 **0–100% 背景不透明度，默认 80%**；仅背景变淡，文字和曲线保持清晰。监视器内的**位置**菜单与高级页共用九宫格、自定义、适应内容和重置操作；高级页还可用水平／垂直偏移微调（UI 像素）。拖动会切回自定义位置。

跨阶段的 NR GPU 仅在所有阶段组都有近期有效样本，且配置、设备、来源、显示条件与队列一致时显示 **参考合计**。每个阶段组的总耗时只计一次，包含组内共用开销；它是近期成本参考，并非同一帧的端到端延迟。条件不足时查看独立 Pass 数据；缺测与未运行分别显示。

F6 立即提示开关操作，随后状态更新为正在检查、正常运行、已提交至 FG 或具体原因。等待／暂无时让游戏正常运行片刻，持续存在再查看原因。FG 倍率未知时，分别看 FG 活动和 NR 路径。

<a id="zh-gpu-ab"></a>
##### GPU A/B：比较一层分辨率的成本

1. 固定场景、视角、模型、层数、FG 与游戏设置，等画面稳定。
2. 在诊断的**手动 GPU 对比**区点**采集基线**，等待完成。
3. 只改一层尺寸，例如第 2 层 100% → 67%，等画面稳定。
4. 点**采集对照**，采集期间保持场景和设置不变。
5. 查看该层及阶段的耗时变化，同时检查画面。重来可点**清除对比**。

**B−A 为负更省 GPU 时间，为正更费**，百分比相对基线。波动大或差异小时会提示缺少明确结论。降低尺寸后的细节、运动效果和整体帧率仍需在游戏中比较。工具只显示比较，不自动改尺寸、保存方案或上传。

每次采集有短暂稳定期，最多 **10 秒**；超时先检查 NR 活动。原始计时说明集中在[高级 GPU 诊断](#zh-gpu-details)。

##### 反馈与隐私

点**我遇到了问题…**填类型和复现步骤，可仅反馈文字，也可生成诊断、预览文件并保存本地 ZIP。截图默认不含。文本预览最多 **64 KiB**，完整内容可打开暂存文件。导出会脱敏，分享前仍请检查个人信息和图片内容。

本地保存、向界面列出的临时托管方上传、附公开摘要／链接及准备 Issue 分别选择。**准备 GitHub Issue**打开浏览器草稿，由你检查提交，插件不保存 GitHub Token。持有上传链接者可下载附件，主动保存的 ZIP 会保留。浏览器预填失败可复制 Markdown 到空白 Issue。

<a id="zh-advanced"></a>
#### 高级页：界面、按键与截图

在这里选 **15 种语言**和七套主题：**Cyber Neon、Nexus Dark、Fluent Light、Midnight OLED、Neon Violet、Tactical Amber、Aurora Glass**，修改按键和截图设置。主题只影响插件界面。

设置分为**快捷键与截图、运行时监视器、界面与通知、游戏修正与兼容性、开发与维护**。常驻显示与监视器定位在运行时监视器中；提示定位与预览在界面与通知中。

![主题示意](images/ui/themes-zh.webp)

*配图展示基础主题示意；当前可用主题以界面中的主题选择器为准。*

默认 **F5** 截取 NR 关／开对比，通常存入 ReShade 基础目录 **DLSS5 Screenshots**。跨阶段链暂不支持同帧最终画面对比，使用 F6 比较或模型缓冲捕获。完整选项见[截图参考](#zh-capture)。

已有明确 NR OFF／ON 截图时，可用独立的[实机画面对比工具](GAME_COMPARISONS.md#简体中文)生成带标签的静态图与本地拖动预览。此工具不改变游戏或截图功能，候选须人工审核后才可公开。

普通调色保留高级兼容默认值；有具体 HDR、深度、运动或 Present 问题时再查[高级兼容性](#zh-compatibility)。

<a id="zh-parameters"></a>
### 参数参考

下表为单项默认值；首次采用 Balanced 时将模型、位置与比例覆盖为 **B／Present／67%**，其他方案和已有配置也可覆盖单项默认。模型风格改变生成过程并重置历史；结果编辑实时塑造生成的变化。

#### NR 强度与模型

| 控件 | 默认／选项 | 用途与条件 |
| --- | --- | --- |
| Neural Rendering | **开**；关／开 | 开关 NR，默认快捷键 **F6**。比较 NR 开关请用此项；强度归零是另一种操作。 |
| 模型强度 | **1.00**，**0–2** | 在结果调整之前传给模型；改动重置 NR 历史。大于 1 的效果随模型／运行时变化，请比较实际画面。 |

| 选项 | 请求如何解析 |
| --- | --- |
| **Auto／自动**（默认） | 精确识别为 **DLSS NR 310.9.16.0** 时解析为 **B**；其他运行时保留兼容的自动／运行时默认行为，不能一概认为 Auto=A。 |
| **A — Legacy** | 请求预设 1，细节、结构和颜色可能与 B 不同。 |
| **B — Small FP8** | 请求预设 2，仅对已识别的 310.9.16.0 启用；与 A 比较外观及实测 GPU 开销，按喜欢的效果选择。 |

运行时未识别时模型选择不可用。不兼容的已保存 B 会回退 A 并保留选择。旧预设 3 仅作“自定义”兼容项，在双模型运行时解析为 A。

<a id="zh-region-mask"></a>
#### 区域遮罩（ControlMask）

区域遮罩可以分别调节 NR 的应用量、色调和结构，也可以让 NR 在远处逐渐减弱，保留原画面。它与用于识别人物的“角色遮罩”分别设置。入口在**画质 → 外观与结果 → 模型风格 → 区域遮罩**；叠层页的每一层也都有同一组设置，位于模型外观之后、结果调整之前。开关作用于全部层，Pass 1 与画质页共用设置，后续层可继承或独立调整。开关和参数即时生效，无需重启游戏；关闭遮罩后仍继续运行 NR。需要兼容的 NR 运行时和处理路径。

当前版本会忽略旧诊断配置 `NRControlMaskUseCoreContext=1`，并修复已有处理历史在切回 Upscaled 或逐层处理时阻止 NR 继续运行的问题。无需手动删除此键；更新插件并重启游戏后生效。

**运动衰减**位于区域遮罩设置内，与深度衰减分组排列，无需再展开子菜单；开启后显示运动淡出起点／终点，关闭时收起并保留数值。运动越快的区域使用越少的 NR，包含转动相机产生的画面运动。默认关闭，起点／终点为 **16／160 像素／帧**，按该层工作画面的参考尺寸计量：低于起点保留 R，达到终点时 R 降至 0。提高起点可让轻微运动继续保留 NR，提高终点可让过渡更缓。自动调整分辨率时，运动阈值保持各层手动上限的参考尺度；手动尺寸或帧率改变后，可按画面重新调节。

运动衰减可以和深度衰减同时使用，重叠区域采用较强的衰减，G、B、角色遮罩和混合模式保持各自设置。每层可继承 Pass 1，或独立设置运动开关与范围。关闭运动衰减便恢复该层原有区域设置；缺少有效运动或深度输入时，只跳过对应自动规则。它按运动矢量选取区域，不区分相机运动与移动物体。

| 控件 | 默认／选项 | 用途 |
| --- | --- | --- |
| 遮罩模式 | **全画面自定义** | 统一使用 RGB 设置；“全画面标准遮罩”固定三个通道为 1；“按深度衰减”只在远处逐渐减弱红色通道，G／B 仍可独立调整。 |
| 混合模式 | **替换**／平均／取较小值／取较大值 | 替换（0）使用区域遮罩代替自动角色遮罩；其余三项（1／2／3）将蓝色结构值与角色遮罩按平均／最小／最大组合。角色遮罩关闭时，后三项通常没有区别；它们不改变红色强度或绿色色调的组合方式。 |
| R／G／B | **1／1／1**，各 **0–1** | R 为红色通道，控制 NR 结果应用量；G 为绿色通道，缩放局部色调输入；B 为蓝色通道，缩放结构输入。G 降到 0 仍可能保留风格调色，B 的效果还取决于角色遮罩与混合模式。 |
| 淡出起点／淡出终点 | 精确深度 **0.999900／0.999950** | 起点之前保留选定的 NR 强度，起点到终点之间平滑减弱，终点之后保留原画面。两个控件采用固定的 0–100 范围刻度，让接近 1 的深度更容易调节；刻度不是距离百分比或米数。 |

调节时先选**远景起步**：若近处地面也失去 NR，将“淡出起点”向右移；再把“淡出终点”向右移可扩大柔和过渡。修改一个端点不会推动另一个，起点始终小于终点。调乱后再次点击“远景起步”，即可只恢复深度范围，保留 RGB 和混合选择。**仅远平面**使用 `0.999990／1.000000`，只在非常接近游戏远深度极限处淡出；它按深度选择区域，不识别语义天空。

展开**精确深度值**可查看六位小数，并按住 **Ctrl 单击数值**输入归一化游戏深度。“近景深度／远景深度”与“淡出起点／淡出终点”编辑的是同一对端点。四行数值修改后均可用右侧恢复按钮重置该项；若另一端限制了单项恢复，可点“远景起步”恢复整个范围。

缺少可用的游戏深度时，深度衰减不会改变 NR 强度。

新默认值只用于初始化及迁移精确旧默认 `0.7／0.9`；启动、应用方案或导入时均采用同一迁移规则，其他有效自定义范围保留。若已保存的自定义值让 NR 过早淡出，请主动选择“远景起步”。不同游戏的深度分布不同，起步值仍需按画面调整。矩形测试图案已从玩家菜单移除。

#### 模型风格

| 控件 | 默认／范围或选项 | 含义与依赖 |
| --- | --- | --- |
| 风格（Style） | **Default**／Natural／Cinematic | Default 由运行时选择；其他两项显式请求对应风格。名称不是画质等级。 |
| 局部色调（Local tone） | **1**，**0–2** | 模型重塑局部亮度与对比度的强度。 |
| 模型结构 | **1**，**0–2** | 模型合成的结构。人物遮罩与独立皮肤同时开启时，实际传入值上限为 **1**，保存值保留。 |
| 人物／皮肤（Character / skin） | **stock／原始值**；独立皮肤时显示 **1**，可调 **0–1** | 仅人物遮罩开启时有效。0 表示最少皮肤重塑，不是中性中点。 |
| 人物遮罩（Character mask） | **关** | 让运行时识别人，使皮肤参数作用于相关区域；也可能影响其他画面部分。 |
| 独立皮肤（Independent skin） | **开**，全链共用 | 配合人物遮罩，将 stock 皮肤传为 1、实际结构封顶 1。关闭时 stock 皮肤跟随结构；即使开启，结构低于 1 仍可能通过模型本身影响脸部。 |
| UI 修正（UI correction） | **关** | 运行时模型 UI 修正；HUD 被影响时可比较。与 Present 默认开启的“保留 HUD”分开。 |

<a id="zh-present"></a>
#### 处理位置与 Present

| 选项 | 输入与适用性 |
| --- | --- |
| **Render** | 在 DLSS 放大之前处理游戏颜色，使用渲染尺寸的深度和运动矢量，可能降低成本。使用 Ray Reconstruction 时，因重建前输入仍有噪声，保持兼容的 Upscaled 路径。 |
| **Upscaled**（默认） | 在游戏 DLSS 输出之后、后续游戏处理与 HUD 之前运行。依赖可用的被截获 DLSS 资源。 |
| **Present** | 处理游戏后处理与 HUD 完成后的画面。实际生效的路径可在诊断页查看。 |

**调整 ReShade 特效顺序（开发版）。** 在兼容的直接输出上，普通 Present NR 默认在第一个 ReShade 特效之前执行。开关独立补帧保持同一顺序。

1. 在插件中开启 NR 并选择 **Present**。要用默认顺序，保持 ReShade **主页**特效列表里的 **NR Nexus** 未勾选即可。没有 `NR Nexus.fx` 也能使用默认顺序。
2. 需要自选位置时，[安装标记文件](#zh-install)并重新加载特效，在**主页**先将 **NR Nexus** 拖到需要的位置，再勾选。排在它上方的效果先处理画面，排在下方的效果读取整组 Present NR 的输出。取消勾选会恢复默认顺序，NR 仍然开启。
3. 建议把共享数据的效果放在一起。例如 **iMMERSE Launchpad → MXAO → NR Nexus → HDR 调整 → Lilium HDR Analysis**。Launchpad 要放在使用其法线或运动数据的效果上方。Nexus 继续使用自己的深度和运动来源。

这个标记只调整普通 ReShade 列表中的 NR 位置。游戏着色器和 RenoDX、Luma 等插件的回调保持原有顺序。如果其他插件提前执行完整特效列表，又替换了画面，列表里的分析器就看不到后续处理。调节 HDR 时，建议把 Lilium 放在所有要测量的颜色效果之后。

原生 Pre-FG、单独放大输出的 VSR 和 Vulkan VSR 有各自的处理阶段。DX11／DX12 同尺寸 VSR 在配套组件可以把结果写回游戏缓冲区时随 NR 一起移动。

兼容的 Pre-FG 先增强游戏帧再交给 FG，成功时优先于普通 Present 的帧处理策略。

插件按实际入口提示可用位置：独立 Streamline 回退在 DLSS 输出后运行，Render 需要原生 SR 前置入口；Ray Reconstruction 继续采用兼容的 Upscaled 处理。

| 控件 | 默认／选项或范围 | 用途 |
| --- | --- | --- |
| 独立帧生成 | **关** / 开 | 在兼容窗口中，Nexus 可在游戏帧之间插帧，关闭 NR 也能使用。开启后重启游戏。已有帧生成插件或游戏自身的 FG 时，仍由它们负责出画。插帧可能增加操作延迟。 |
| DLAA（估算运动） | **关** / 开 | 在当前输出尺寸运行 NVIDIA DLAA，使用 Nexus 光流。关闭 NR 和独立补帧时也可单独使用。需要 DLSS Super Resolution 运行时。适合未使用时域超分或 DLAA 的游戏。 |
| 深度与运动 | **Optional／可选**；Required／必需；Never／从不 | 可选模式优先使用匹配的游戏深度和运动，也可补足缺项。必需模式要求当前帧有有效的游戏运动矢量。若只缺深度，就用固定平面补足。从不模式为 Present NR 使用中性深度和运动。 |
| 补帧输入 | **Nexus FG**／DLSS-G／FSR FG／FSR 3.0 FG／XeSS-FG | 独立补帧用 Nexus FG。要更换游戏的补帧引擎，选已识别的 DX12 游戏输入后重启。[输入与引擎](#zh-frame-generation) |
| 补帧引擎 | **NVIDIA DLSS MFG**／Intel XeSS-FG／NVIDIA VFG／AMD FSR | 新配置默认选 DLSS MFG 的 **XeSS-FG** 模型。选择兼容引擎后重启；Vulkan 也可选 AMD FSR。Intel 无需 OptiScaler。VFG 和 AMD FSR 仅支持 Nexus FG 输入。[NVIDIA VFG 设置](#zh-nvidia-vfg) |
| XeSS-FG：Tensor Core 加速／Streamline 排帧 | 默认**关**（实验性） | 在兼容 NVIDIA RTX 电脑上，**Tensor Core 加速**可用于支持的 Intel XeSS-FG 路径，包括沿用游戏 Streamline 输出的 NVIDIA DLSS MFG XeSS-FG 模型。**Streamline 排帧**是独立 Intel XeSS-FG 可单独开启的选项。在**补帧**页修改对应设置后重启，Nexus 所需文件都在 Windows 主包内。 |
| 运动估算器 | **NVIDIA光流**／AMD光流 | 游戏运动矢量不可用时选择估算器。AMD 适用于兼容显卡。菜单分别保存各估算器的设置；**运动矢量**分开显示 NR 和独立补帧已确认的来源。 |
| NVIDIA光流分析尺寸 | **兼容（960 像素）**／源画面一半／源画面原尺寸／自定义源比例／固定宽度 | Nexus 按设备限制等比调整；实际尺寸和网格见运动设置。档位（**画质**／均衡／性能）、支持的输出网格（默认 **4×4**）和时序提示（默认**开**）可分别选择。 |
| AMD 分析精细度 | 标准／**精细** | 分析尺寸设为**使用预设**时，此项决定网格，完整 4K 为标准 960 × 544、精细 1280 × 720。较大网格可能更耗 GPU，不一定改善每个场景；诊断页显示实际网格。 |
| AMD 分析尺寸／宽度 | 使用预设／源画面一半／**源画面原尺寸**／自定义源比例／固定宽度 | 「使用预设」沿用所选的标准或精细网格。按源比例时，以有效源区域的宽高一半或原尺寸分析并对齐到 8 像素；自定义百分比滑块仅在松开或确认时应用，每轴至少 64 像素；固定宽度可输入 64–16384，0 沿用所选预设，不主动放大源图。这些是 Nexus 的取样策略，不是 AMD SDK 的质量开关。所选网格分配失败时回退兼容的标准网格。实际交付 AMD 运动后，可在运动设置查看实际网格，在诊断查看网格和源裁切。只在资源安全时重建估算器，不改变输出或 NR 分辨率。 |
| AMD 光流细化 | **常规**／高质量 | 选择 **AMD FidelityFX** 后，可设为**高质量**，在相同分析尺寸下搜索更多运动匹配，可能增加 GPU 用时。高质量着色器正在准备或无法开始高质量搜索时，该帧在同一分析尺寸使用**常规**细化。搜索开始后，有充分匹配依据的位置保留细化，其余位置沿用基础结果。旧预设和自定义槽缺少此项时恢复**常规**。状态会显示高质量已生效、正在准备或当前使用常规细化。细化档或分析尺寸回退时，悬停在状态上可查看原因。**运动矢量**分别显示 NR、独立帧生成和 DLAA 已确认的运动来源，以及提交给外部 FFX 的输入。局部工作量可在**诊断**中查看。 |
| 保留 HUD | **开** | 请求模型修正已经包含 HUD 的呈现帧，HUD 仍有变化时可改用 Upscaled。 |
| 帧编码 | **Auto**／SDR／HDR10／scRGB | Auto 根据交换链色彩空间证据判断，只有错误声明时才覆盖。 |
| HDR 纸白 | **0**，**0–1000 nits** | 0 跟随已加载且进行色调映射的 RenoDX HDR Mod 的游戏亮度，否则用 Windows SDR 内容亮度；正数覆盖。 |
| FG 帧处理策略（Generated frames／Present Frames） | **每帧（Every present，`NRPresentFrames=0`）**／游戏帧（Game frames only，`NRPresentFrames=1`） | 每帧保留逐呈现兼容，增强入口实际收到的每次输出。游戏帧在捕获输入未更新时跳过重复处理；缺少识别线索且允许中性深度／运动时，仍可能逐呈现。游戏或第三方补帧仍在原处设置；Nexus 独立补帧见[开启方法](#zh-estimated-guides-and-fg)。 |
| 帧生成检测 | **Auto**；Stable timing／稳定时序；Legacy timing／旧版时序 | Auto 优先读取声明倍率，缺失则稳定时序估计；稳定时序忽略声明；旧版时序用于兼容。 |

**光流估算**独立于预设保存。关闭时 Nexus 停止估算，隐藏估算器与 **DLAA（估算运动）**。各独立补帧引擎的输入要求见[补帧设置](#zh-frame-generation)。

关闭估算后，Present NR 在适用路径仍可使用当前帧的有效游戏引导。**可选**在缺运动时使用零运动、缺深度时使用固定平面。**必需**仍要求有效当前帧游戏运动，支持此情形的路径只缺深度时可用固定平面。

运动设置将**NVIDIA光流**列在**AMD光流**之前；NVIDIA 光流的分析尺寸、源比例、宽度、输出网格、时序提示和档位均以「NVIDIA光流」开头。已保存设置和设备兼容规则仍然有效。


有效的游戏深度优先。只缺深度时，符合其余条件的帧使用覆盖整个有效区的固定平面。旧配置保存的估深选项不再生效。

每帧仍是默认值。已有可用的 Render／Upscaled 或 Pre-FG 入口时，可先增强游戏帧，再由原有后续流程交付；只有最终呈现可用的场景继续保留每帧兼容。游戏帧选项与 x2 分别设置，不会自动开启隔帧复用。旧 INI 缺少 `NRPresentFrames` 时仍取 `0`，显式 `0/1` 按原义读取。部分共享预设不含此键时保留当前选择，Full 预设中的显式 `0` 可恢复每帧；退回旧版也沿用相同键和值。

#### 基础分辨率与上采样

| 预设 | 单轴比例 | 含义 |
| --- | --- | --- |
| **100%**（默认） | **100%** | 完整比例基准尺寸，不会选择 DLAA 或更改游戏 DLSS 设置。 |
| 67% | **67%** | 降低 NR 工作分辨率。 |
| 58% | **58%** | 进一步降低尺寸。 |
| 50% | **50%** | 宽高各半，约为基准像素数四分之一，GPU 成本另看测量。 |
| Follow input／跟随输入 | 有效 Guide 与参考尺寸逐轴取较小值 | 缺少有效 Guide 时使用先前保存的比例；选择跟随不会改写该比例，也不会更改游戏 DLSS 模式。 |

比例作用于宽高，50% 约四分之一像素。Render 基准为可用渲染区域，Upscaled 为 DLSS 输出区域，Present 为呈现帧。跟随输入时禁用比例滑条，保留其保存值。设置区显示已确认的实际尺寸，历史在诊断页。

**中心画质优先**从 v1.0.0 起可用，默认关闭。开启后可在画面中指定一个区域保留更多细节，减少外围的 NR 处理开销。空间布局与工作分辨率分开调整。

- **中心横向位置／中心纵向位置**移动高细节区域。横向默认距画面左边缘 **56%**，纵向默认距上边缘 **43%**。
- **中心区域大小**在 **100%** 时使用默认宽高。调大可在更广的区域保留细节，也会增加 NR 的 GPU 耗时。
- **过渡宽度**控制采样密度向外围降低的快慢，默认占画面各轴尺寸的 **11%**。
- **外围采样密度**单独调整外围区域。**100%** 为默认密度，调低会减少边缘细节和 NR 的 GPU 开销。

位置、大小和过渡宽度的可调范围随当前布局变化，使布局保持在画面内。调整一项时，其余值不变。选择**恢复默认空间布局**可还原所有布局参数，功能继续开启。

上采样选「经典」。兼容路径需要原生运动和深度。DX12 和 DX11 桥接可同时使用固定或自适应分辨率。DX12 和 DX11 桥接的超分后路径适用于 SDR 单 Pass，或相同工作分辨率的连续双 Pass。兼容的 HDR 路径使用单 Pass、「显示」色彩处理和 Feed v1。DX12 覆盖相对线性 FP16、scRGB 和 HDR10（PQ），scRGB 或 HDR10 请明确选择「显示」。Vulkan 超分后使用兼容的 SDR 单 Pass。DX12 直接在补帧输入接入时使用兼容的 SDR 单 Pass；外部 XeFG 也可用单张 HDR10 底帧，需要原生引导、「显示」色彩处理与 Feed v1。其他配置沿用常规布局。F11 详细视图可看到已完成帧的布局和实际送模尺寸。

《巫师 3》（DX12）和《Stray》（DX11 桥接）均已实机验证在固定 67% 工作分辨率下开启「中心画质优先」，使用相对线性 FP16 的超分后单 Pass。《巫师 3》的原生 DLSS-G 已实际读取超分后 NR 编辑的完整尺寸 HDR10 场景色。另一轮实机验证了外部 XeFG 在 4× 下使用空间编辑的 HDR10 单底帧。同工作分辨率的 SDR 双 Pass 通过了离线软件验证。另一次离屏测试中，真正的 AMD FSR SDK 收到了完整的 SDR 空间编辑底帧。Vulkan SDR 超分后已使用 NVIDIA NR 运行库通过显卡离屏验证。动态画面和 HDR 观感还需人工对照。

<a id="zh-adaptive-resolution"></a>

**自适应分辨率**：在核心画质中开启后，设置**目标输出 FPS**和**最低相对比例**，默认分别为 **60 FPS／67%**，范围为 **30–360 FPS／33–100%**。目标包含生成帧；各层手动分辨率作为上限，最低比例相对于各自上限计算。例如上限为 2560×1440，最低 67% 约为 1715×965，仍须满足原有阶段尺寸限制。目标既可拖动滑条，也可直接在数字框输入，例如 **116**。自动运行时，工作分辨率和比例显示只读的实际值；保存的手动上限可悬停查看，关闭自动后恢复原手动编辑。

顶栏依次显示「帧率／NR GPU／帧生成／NR 分辨率」，标签在上、数值在下，窄面板自动换行。NR 分辨率显示第 1 层当前实际工作比例。悬停可查看实际尺寸及对应介入点的基准，其他数值可查看来源和倍率计算方法。分辨率区保留紧凑自动状态，关键暂停／错误仍直接显示。估算在插件内完成，无需额外安装或运行帧率程序。限帧或其他负载可能使目标无法达到，游戏、FG 和限帧仍按玩家设置运行。

自适应分辨率面向原生 DX12 的单个处理阶段，包括兼容的 XeFG／原生 FG 同尺寸链。跨阶段链和 FG 异尺寸继续使用手动分辨率；Vulkan 使用全输出尺寸。缺少可靠帧率来源时暂停自动并保留合法尺寸。动态 FG 还需匹配的游戏帧计数；信息不足时暂停试探并等待采样，估算输出帧率仍可显示。更改设置或 GPU A/B 对比期间暂停自动。建议在游戏中比较转动视角时的细节和切档观感；使用限帧时，也可核对显示的帧率。

符合条件的原生 DX11 Bridge 超分后输出可使用同一个自适应开关；第三方工具提供的 D3D12 SR 输出仍沿 D3D12 路径工作。已经开启自动的旧配置会在取得可靠输出和可用档位后开始调节，关闭自动即可恢复保存的手动上限。Bridge 的渲染介入点和普通 DX11 Present 仍沿手动设置处理。实验功能可在普通构建中使用，无需诊断控制通道。

**如何升降档。** 当前画面的可靠输出 FPS 持续低于目标时，NR 每次只降到相邻的可用档位。新档完整交付并暖机后，按新的帧率样本判断。达到目标就停止降档，恰好等于目标时保持当前档。仍然欠帧就继续逐档降低，最低档仍欠帧时保持最低档并显示未达目标。

只有输出 FPS 持续高出目标且有足够余量时，才试升一档。高档暖机后能稳定守住目标就保留，持续欠帧则回到原低档。同样条件下，重试还要求低档的稳定帧率明显高于上次试升前的水平。目标、实际负载或输出统计方式变化后，先重新收集稳定样本，再评估是否试升。NR GPU 耗时只用于诊断，升降档依据输出 FPS。动态画质和切档流畅度仍待实机人工验收。

帧率采样对应当前画面。普通路径标为「应用 Present 提交节奏估算」，FG 路径优先使用对应 SDK 的输出计数。无法确认归属时等待采样。有效计数和比较条件不变时，其他画面或无关 FG 请求不会打断调节。等待新档准备或交付时，继续使用上一次确认的健康档位。修改已绑定遮罩的混合方式会保留兼容的已准备档位，并重新采样。原生 FG 缺可靠游戏帧标签时，固定倍率估算或动态试档会暂停，同画面的 SDK 实测帧率仍可显示。Vulkan 保留自动选项的选择，并提示当前路径不支持自动尺寸。

**档位数量与准备**：可选择「默认」或 2–15 档，数量包含手动上限。「默认」沿用原缓存容量：单颜色、单输出最多 4 档，双颜色通常 2 档，轮换输出会占用相应容量。显式选择档数时按所需颜色和输出准备完整集合，并检查实际显存余量。可用的不同尺寸取决于最低比例和取整：例如最低 67% 的完整范围最多 8 档，最低 33% 最多 15 档；选择更多也不会重复相同尺寸。更多档位带来更细的步距，同时增加首次准备时间和显存使用。

首次准备分步进行，尚不能处理的帧保留游戏原画。开启、修改档数或尺寸范围后，复用兼容档位并准备缺少的尺寸，所选档位全部就绪后再自动调节；单次准备仍可能短暂卡顿。容量不足时保留选择并暂停，可减少档数后重新准备。调整目标 FPS、风格、混合强度或已有遮罩阈值会保留兼容分配。短时暂停不因闲置五秒而丢弃已接纳的档位；真实换源或资源合同变化仍可能需要重新准备。

**预备方式**：「预备方式」可选择默认的「全档预备」或「按需备档（实验）」。全档预备用更多显存换取就绪后的顺畅切换；按需备档只保留当前、请求和回退所需的档位，降低同时驻留的开销，准备新的冷档仍可能卡顿。两种方式保留你选择的档数和最低比例。容量不足而暂停时，改变预备方式会重新检查预算；等待所需档位时继续使用合法的已就绪尺寸。

**资源策略**，随画质设置、共享预设和方案槽保存。默认沿用原预备方式；三个实验选项只在适用时生效，界面显示实际策略和回退原因，保留所选档数和最低比例。

| 资源策略 | 用途与取舍 |
| --- | --- |
| 沿用预备方式 | 使用已保存的全档预备或普通按需备档，旧配置默认选此项。 |
| 保留兼容模型 | 重配备用档时尝试保留容量足够的健康模型，减少模型重建；仍需准备新工作面。 |
| 上限容量复用 | 用手动上限容量创建备用模型，再按当前档位处理；可能减少重建，也可能占用更多显存。 |
| 上限容量按需准备 | 需要冷档时才准备上限容量备用模型，减少未用备用分配，首次切换可能停顿。与普通按需备档分别保存。 |

备用策略当前主要用于 Runtime 310.9.16.0 的 FP16 超分后单层模型 B；容量复用还要求单输出和可支持的完整档位集合。超出范围时按该组原预备方式工作。回到默认策略可恢复原资源管理方式。旧版读取新共享预设时忽略策略扩展；退回 v0.6.0 后，方案槽保留原有内容，仅新策略不生效。

准备中的资源分配失败会停止新增档位，保留安全可用的画面并回收未使用的备用资源；重新开启须等这次失败遗留的资源可以安全释放后再准备。「关闭 NR 时保留资源」仍控制正常关闭时的行为。

| 上采样选项 | NR 低于输出尺寸时的行为 |
| --- | --- |
| **Auto**（默认） | 自动按边缘重建 NR 改变量，保留下层全分辨率细节。 |
| Edge-aware／边缘感知 | 沿图像边缘重建 NR 改变量。 |
| Classic／经典 | 更直接显示 NR 的低分辨率像素，可能块状。 |
| Edge-aware (area input)／边缘感知（区域输入） | NR 前对输入像素平均，之后重建改变量；可能改变模型外观，进入或离开此模式重置 NR 历史。 |

上采样全链共享，NR 尺寸低于输出时用于重建。降低比例后检查细节和稳定性。

<a id="zh-results"></a>
#### 结果编辑与时序稳定

**调整 NR 的外观**默认关闭；开启后控制模型带来的亮暗、颜色和细节变化。它编辑的是**模型改变量**，不是全局游戏亮度／饱和度。通常 1 保留分量、0 去掉分量；亮度／颜色“限制”的 0 则表示不限。

![结果编辑器](images/ui/results-zh.webp)

*关闭「调整 NR 的外观」后，仍可使用「NR 时域稳定」。它会复用当前帧已有的运动数据。*

| 分组／控件 | 默认 | 范围 | 含义 |
| --- | --- | --- | --- |
| 结果调整强度 | **1** | **0–2** | 在限制之前缩放 NR 改变量；0 去除改变量，1 保留尺度，2 加倍尺度。 |
| 基础：提亮 | **1** | **0–2** | 保留多少模型提亮。 |
| 基础：压暗 | **1** | **0–2** | 保留多少模型压暗，也包括不需要的暗晕。 |
| 基础：颜色（Colour） | **1** | **0–2** | 模型饱和度改变量；0 保留游戏饱和度。 |
| 基础：色相偏移 | **1** | **0–2** | 模型色调改变量；0 保留游戏色相。 |
| 基础：阴影／中间调／高光 | **各 1** | **各 0–2** | 按送入模型的图像明暗区域缩放改变量。 |
| 限制：最大提亮／最大压暗 | **各 0** | **各 0–4 档** | 亮度变化的柔性上／下限；**0 表示不限**，不是没有效果。 |
| 限制：最大颜色变化 | **0** | **0–2 档** | 柔性颜色变化限制，**0 表示不限**。 |
| 细节：大范围色调／精细细节 | **各 1** | **各 0–2** | 分别缩放宽广照明与小尺度变化。精细细节重塑输出，模型结构改变模型合成。 |
| 细节半径 | **1%** | **0.25–4%** | 大范围与精细变化的分界，以图像高度为基准；增大可触及更宽光晕。 |
| 光晕抑制 | **0** | **0–1** | 减少亮物体旁的暗晕，保留大范围表面压暗与预期阴影。 |
| 暗物体旁的光晕 | **0** | **0–1** | 减少暗物体较亮一侧的暗裙边，该问题可能随叠层累积。 |

想减少暗部的 NR 效果，可开启**调整 NR 的外观**，先将**阴影设为 0.5**，中间调与高光保持 1，再按画面需要降至 0。阴影参数同时缩减该区域的亮暗和颜色变化；极暗处仍可能保留模型变化，设为 0 也不等于在暗部完全关闭 NR。模型仍照常运行。

在结果编辑区展开**时域稳定**。它平滑的是 NR 带来的变化，关闭**调整 NR 的外观**后仍可使用。旧版界面会分别显示**细节稳定**和**稳定**。

| 时域控件 | 默认／选项 | 用途 |
| --- | --- | --- |
| NR 时域稳定 | **自动**、**光流累积**、**光流累积+**、**关**（默认） | 本帧有有效的游戏运动矢量或已就绪的 AMD／NVIDIA 估算光流时，**自动**使用普通光流累积；缺少匹配的运动数据时只用当前帧。估算开关维持原设置。**累积+**更倾向于保留持续的变化。已保存的选择会保留。 |
| 响应时间 | 全新安装为 **80 ms**；**10–250 ms** | 越长越稳，但响应新光照也越慢。 |
| 也用于超分前 | 全新安装默认**关** | 时域稳定开启时，默认用于兼容的超分后和 Present 路径；打开本选项后，Render 阶段也可使用。 |

NR 优先使用与当前帧对应的游戏运动，也能复用已为本帧准备好的 AMD 或 NVIDIA 光流。等待运动，或切镜、切换设置后重新建立历史时，NR 仍处理当前帧。黄色提示表示原本生效的时域稳定已连续超过两秒缺少可用运动。光流的普通置信度只影响历史占比。无法可靠匹配的区域使用当前 NR 结果，新显露区域仍有独立保护。

升级会将旧设置转换为新控件，不会自动选用**累积+**。旧版**静态**模式现在也会跟随可用运动；缺少运动时使用当前帧结果。部分旧预设如果缺少判断模式所需的信息，保留当前模式，并在预览中说明原因。

#### 逐层继承与历史

| 第 2–4 层控件 | 默认 | 继承内容 |
| --- | --- | --- |
| 阶段 | **与上一层相同** | 上一层请求的阶段；与模型、外观和结果独立。 |
| 工作分辨率 | **继承基础分辨率**；独立比例 **100%** | 继承基础值（非上一层）／Follow input／固定比例；固定比例 **33–100%**，不受 Stage、模型、外观或结果继承控制。 |
| NR 模型：继承主模型／A／B | **继承主模型** | 主模型选择，包括自动解析与回退；与另外两种继承独立。 |
| 遮罩设置继承（Use Pass 1 mask settings） | **开** | 默认使用 Pass 1 的遮罩模式、混合模式、RGB 和深度阈值。关闭后可为此 Pass 分别设置这些值。 |
| 继承第 1 层外观（Same as pass 1） | **开** | 仅模型风格参数：风格、局部色调、模型结构、人物／皮肤、人物遮罩、UI 修正。不继承模型选择、模型强度、HDR 传递、Color 或结果。独立皮肤仍是全链设置。 |
| 继承 Pass 1 的结果与时域设置 | **开** | 继承 Pass 1 的结果调整和时域设置。关闭后可编辑本层保存的独立值。时域稳定按本层实际执行的阶段应用；上采样仍全链共用。 |

即使继承外观，第 2–4 层仍有各自模型强度（1，0–2）、HDR 传递（1，0–1）、Color 强度（1，0–1）；HDR 项受来源限制，独立皮肤全链共用。链式历史默认开；关闭让额外层每帧重置，可能闪烁，仅供诊断。

#### 界面与通用设置

| 设置 | 默认／选项 | 作用范围 |
| --- | --- | --- |
| 界面主题 | 全新安装 **Cyber Neon**；另有 Nexus Dark／Fluent Light／Midnight OLED／Neon Violet／Tactical Amber／Aurora Glass | 只改变 NR Nexus 界面颜色，按游戏保存，不改变游戏调色或 NR 画质。已有配置缺少主题项时保留 Nexus Dark。 |
| 恢复默认主题 | Cyber Neon | 仅恢复主题；高级页恢复与全量恢复也将主题恢复为 Cyber Neon，画质／叠层页恢复不改主题。 |
| 语言 | **Auto** 或 15 种语言 | 英、德、法、西、意、葡萄牙语（巴西）、俄、保加利亚、斯洛文尼亚、土耳其、泰、日、韩、简中、繁中。Auto 跟随 ReShade 的语言，后者未手动选择时跟随 Windows；未匹配的语言回退英文。选择名称保留英文便于找回。ReShade 为自身语言加载字体；插件检测到缺字会保持英文并在 `ReShade.log` 警告，需同时在 ReShade 选择对应语言，并检查自定义字体覆盖。 |
| 通知 | **开** | 控制游戏内启用／失败／健康提示；关闭仍可看覆盖层状态和诊断。 |
| 屏幕通知位置 | 九宫格、水平／垂直偏移、预览与重置 | 在**界面与通知**中调整。旧配置的百分比自定义位置原样保留；选择九宫格后使用像素偏移。 |
| 开发者视图 | **关**，默认现代视图 | 切换经典平铺布局，含英文技术／原始控件，共用同一配置，同一按钮可返回。 |
| 恢复全部默认 | 确认恢复／取消 | 恢复本游戏受管理的 NR、兼容性、快捷键、界面及诊断设置；弹窗可选恢复全部官方方案或清空全部自定义方案，两个选项默认关闭。 |
| 版本与关于 | 只读 | 显示插件版本、已加载 NR 运行时版本、游戏可执行文件名；插件与运行时版本独立。 |

<a id="zh-capture"></a>
#### 快捷键与截图

| 控件 | 默认／选项或范围 | 用途 |
| --- | --- | --- |
| NR 开关／截图 | **F6／F5** | 点击后按键重新绑定，Esc 或再次点击取消；两项不能重键，不接受鼠标／手柄键。 |
| 官方方案轮换 | **推荐 F9；默认关闭** | 独立开关；在 Lite、Balanced、Max 间轮换。与 NR Nexus 内部其他已启用动作重复绑定时停用，重新绑定后恢复。 |
| 自定义方案轮换 | **推荐 F10；默认关闭** | 独立开关；轮换已保存且可用的自定义 Slot，跳过空槽或不可用槽。NR Nexus 内部重复绑定时停用，重新绑定后恢复。 |
| 捕获来源 | **Auto**／Final presentation／Evaluated model buffers | Auto 默认捕获最终呈现，除非明确识别独立辅助窗口。模型缓冲捕获最后求值层的输入／输出，位于结果、传递、游戏色调映射和 UI **之前**，不是显示帧。 |
| 文件格式 | **PNG**／JPEG／PNG + JPEG | PNG 无损，JPEG 适合分享；HDR 保留 HDR，需合适查看器。 |
| 比较布局 | **Pair／成对**；Pair + side by side／另加并排 | 并排额外文件为左关、右开。 |
| JPEG 质量 | **95**，**80–100** | 仅 JPEG 输出显示；为适配体积可能降低质量，不缩分辨率。 |
| JPEG 体积上限 | **10 MB**，**0–50 MB** | 仅 JPEG 输出显示；0 不限，过大时检查导出状态。 |
| 立即截图 | 操作与状态 | 与快捷键同一请求，等待完成状态。 |

另有 **F11** 监视器显示／隐藏键和 **F8** 模式循环键。F9／F10 独立且默认关闭。游戏、ReShade、Steam 和其他插件的重键需自行调整。

最终呈现捕获同一帧 Present NR 前后的画面，不含 ReShade 覆盖层，之后恢复处理位置；**跨阶段链暂不支持**。模型缓冲是最后求值层在结果编辑、游戏色调映射和 UI 前的输入／输出，适合排查模型；动态效果还需实际移动视角比较。

<a id="zh-status"></a>
### 常见问题与恢复

| 问题 | 操作 |
| --- | --- |
| Add-ons 中没有 NR Nexus | 按[安装步骤](#zh-install)确认 ReShade 支持完整 Add-on／API 18，再核对实际 EXE、`AddonPath` 和 `ReShade.log`；移出生效目录内的旧版或重复 NR Add-on。 |
| 开启后看不出变化 | 先用 F6 在同一游玩场景比较，检查状态是否正在运行、模型强度或已开启的结果调整强度是否为 0；Render／Upscaled 还需兼容 DLSS SR／DLAA。先按[快速上手](#zh-start)排查单层设置，再恢复自己的组合。 |
| NR 关闭 | 开启 Neural Rendering 或按 F6。 |
| 启动／等待 DLSS | 回到游玩画面稍候，Render／Upscaled 需兼容 DLSS SR／DLAA；持续等待看诊断原因。 |
| 缺运行时／不支持 GPU | 按[安装步骤](#zh-install)检查 DLL 搜索位置、Runtime 和[显卡兼容性](../README.md#zh-gpu)。 |
| 部分运行／跳过／失败 | 展开原因，处理后用“重置 NR Feature 并清除失败锁存”重建运行状态。 |
| B 不可选 | 检查是否加载 310.9.16.0；其他兼容版本用 Auto／A。 |
| 结果滑块灰色 | 开启结果调整，额外层关闭结果继承，或查看不可用原因。 |
| 皮肤／结构受限 | 开启人物遮罩；独立皮肤会限制传入模型的结构值，见参数表。 |
| 尺寸组合不可用 | 按兼容性表改层数／位置，或恢复基础分辨率继承。 |
| GPU 时间暂无／过期 | 检查 NR 活动和计时开关，等待新读数；暂无是缺少当前测量。 |
| FG 倍率未知／回退 | 分开看 FG 活动与 NR 路径，检查资源和回退原因。 |
| 《女鬼桥》（DX12）开启独立补帧后，RTSS 监控叠层不显示，游戏启动不久就崩溃 | 退出游戏，用主包的 ReShade 6.9.1 完整 Add-on 版更新实际加载的 DLL；它保留了 [ReShade 6.9.0 的修复](https://reshade.me/releases/10394-6-9)。重启后在 `ReShade.log` 首行核对版本和路径。此前实测 ReShade 6.9.0 在 DX12 下配合 RTSS 7.3.7 无需单独配置此游戏。若在 DX11 下关闭补帧仍看不到叠层，请切换到 DX12。必须沿用 6.8.0 时，可在 RTSS 中添加 `TBC-Win64-Shipping.exe`，在 `Profiles\tbc-win64-shipping.exe.cfg` 的 `[RendererDirect3D12]` 段设置 `D3D11on12=0`，保留 Global 不变。 |
| 方案保存失败 | 解决权限／存储错误后重试，保存成功前不会继续切换；冲突时停止并发编辑，正常退出重载。 |
| 中文乱码／方框 | 乱码用辅助输入；方框同时检查 ReShade 语言及自定义字体。 |
| 截图繁忙／失败 | 等完成，检查状态、路径和日志；跨阶段链用 F6 或模型缓冲。 |
| XeFG 高亮瞬闪 | 归类为 XeFG 侧问题，不列为 NR Nexus 插件缺陷；可比较关闭 XeFG 的表现，并向 XeFG 提供方反馈复现步骤。 |

<a id="zh-reset"></a>
#### 恢复安全默认值

先保存喜欢的方案，需要时导出备份。只想重调一页用该页**恢复默认**；全面重来用**高级 → 恢复全部默认**并确认。

画质页恢复基础 NR／第 1 层设置；叠层页恢复层数与第 2–4 层；高级页恢复兼容、按键与界面。恢复操作解除当前槽关联。确认弹窗中的“恢复全部官方方案”和“清空全部自定义方案”每次默认均不勾选；只有勾选后才分别恢复三套最新版官方配方或删除三个自定义槽的保存内容。全部恢复将主题改回 Cyber Neon，保留独立库和其他游戏。保留的支持例外见[高级说明](#zh-reset-details)。

“重置 NR Feature”重建运行状态；“恢复默认”重置保存设置；“恢复官方默认”只恢复所选官方方案。

<a id="zh-compatibility"></a>
### 高级诊断与特殊兼容性

遇到具体问题时查本节。修改前记录旧值，一次对比一项；显示不适用时按原因处理。

<a id="zh-edit-reuse"></a>
#### 隔帧编辑复用 x2（实验）

符合复用条件时，NR 每两个基础帧重新生成一次编辑，中间帧把编辑随运动应用到当前画面，以降低 GPU 开销。遮挡、颜色变化或越界导致重投影失效时，对应像素保留当前原色。**x2 是 NR 编辑的刷新间隔，与 FG 的输出倍率分别设置。** 此功能默认关闭。

在**画质 → 核心画质**的工作分辨率设置下方，打开**隔帧编辑复用 x2（实验）**，无需重启。关闭后恢复常规 NR，Present 按所选帧处理策略运行。开关随画质方案和共享预设保存。已有 `[RenoDX.DLSS5]` 配置键 `NREditReuse` 继续有效。

在**处理与兼容性 → 介入点**选择**超分后（Upscaled）**或**渲染（Render）**，可对符合条件的单层及同介入点多层组合启用 x2。模型按实际请求判断，可用 A、B 或解析为受支持模型的 Auto。Render 仍在每个基础帧运行原有 SR，Ray Reconstruction 走兼容的 Upscaled 路径。

复用需要 NR Runtime 310.9.16.0、可写的当帧 HDR 颜色和匹配的深度、运动矢量及两轴 jitter 偏移。每轴偏移最大半个渲染像素，运动矢量须排除 jitter。同介入点的全尺寸 Pass 在兼容组合下可同时使用时域稳定和 x2。较低工作尺寸或只能复用整组最后结果的组合，若仍符合 x2 条件，则优先隔帧复用，整组或本档暂停累积。低分辨率的单层 Upscaled 使用普通双线性缩放、且空间结果调整为中性时也可复用；需要低格 Look 传输时则逐帧处理。跨介入点或实际绑定区域遮罩时继续逐帧处理，自适应分辨率准备与切档沿用原处理流程。

符合上述条件的 DX11 SR 后输出也适用同一复用规则，包括第三方提供的 D3D12 输出，以及原生 DX11 Bridge 的共享输出。原生 Bridge 完成 GPU 处理后才向游戏回拷；缺少 jitter 时按原设置逐帧处理，交付未完成时保留游戏原画，恢复后先刷新。

同开**自适应分辨率**和 **x2** 即请求组合。合格的上限尺寸可继续复用，实际换档后先刷新。原生 DX12 超分后的低档复用需要可用的已备档、单层模型 B、全幅 FP16、双线性缩放、空间结果调整为中性，以及同一输出的 FG 关闭凭据。FPS 暂时缺测时，已合法生效的低档保留尺寸和复用节奏，自动调档等待新样本。组合条件不齐时，低档可按原路径逐帧处理。原生 Bridge 的自适应低档按逐帧处理。

原生 DLSS FG 的 **Pre-FG Present x2** 也使用同一开关。选择 Present 并启用 Pre-FG 处理后，可在帧身份可靠、游戏提供完整输入、实际使用兼容上限尺寸的路径刷新／复用。同帧后续 MFG 可以沿用仍有效的完整结果，包括逐帧生成的结果。缺少可靠输入时沿用普通 Pre-FG 退路。《巫师 3》的早侧颜色交接及晚侧整组内容版本仍有阻塞。普通 Present 保留默认「每帧」。这些组合的动态画质和主观流畅度留待人工验收。

**普通 D3D12 Present x2**使用单层和固定全幅工作尺寸。FG 关闭时，在**处理与兼容性 → 介入点**选**呈现（Present）**，再在 **FG 高级设置 → FG 帧处理策略**选**游戏帧**（Game frames，`NRPresentFrames=1`）。游戏须把已确认的同帧 SR 图像整幅复制到当前 FP16 scRGB Backbuffer。无法确认同帧来源时保留原画，普通 HDR10/PQ 也保留原画。选择**每帧**（`NRPresentFrames=0`）可恢复按呈现帧处理。

Render／Upscaled 使用 FP16 scRGB。符合上述条件的固定尺寸 Upscaled x2 可与原生 DLSS FG 同时运行，继续使用画质页的同一个开关。NR 在游戏 SR 输出上写回编辑，游戏随后按原流程交给 FG。XeFG 的 Present x2 使用单层和单 Backbuffer，可在既有条件下使用 FP16 scRGB 或 HDR10/PQ。可用默认快捷键 **F11** 打开监视器，查看 x2 请求、生效状态，以及逐帧处理或保留原画的原因。

《巫师 3》已实机验证关闭 FG 的 4K 双层 Upscaled。使用 v0.6.0 普通构建候选也验证了原生 DLSS FG 开启时的 4K 单层 Upscaled 刷新与复用。同尺寸多层随 FG 声明变化的验证来自离线测试。开启 FG 的多层实机、异尺寸实机和多层 Render 仍待验。普通 scRGB Present 已用真实 GPU 和 NVIDIA Runtime 离线验证，游戏内表现仍待验收。XeFG 单 Backbuffer 的 HDR10/PQ 已在《巫师 3》静态场景确认隔帧调用，其帧率收益仍待验证。若在自己的场景看到拖影、明暗跳变或感到卡顿，可关闭 x2 比较逐帧效果。

<a id="zh-paths"></a>
#### 可用组合

| 组合 | 当前范围 |
| --- | --- |
| DX11／DX12 Render → Upscaled | 支持逐层模型／外观／结果，可与原生 DLSS FG／MFG 或 XeFG 并用；需兼容 DLSS SR／DLAA，跨阶段交接有额外同步成本。 |
| 独立尺寸 | 0.2.0 支持跨 Render／Upscaled，以及同一 Render 或 Upscaled 的两层；同阶段三层以上实际尺寸一致。 |
| 普通 Present 两层不同尺寸 | 0.2.0 需确认 FG 关闭，排除 Pre-FG、混合 Present 和未知／开启的 FG；DX11 增加同步成本。 |
| 原生 Pre-FG 两层不同尺寸 | **暂不支持**，使用同尺寸或已支持的 Render／Upscaled 链。 |
| Upscaled → Present | **实验性**，默认关闭；仅原生 DX12、DLSS SR／DLAA、两层 Upscaled → Present，关闭 RR 与 FG。还需当前帧来源、提交和队列证明；排除 Pre-FG、XeFG 和自动 FG 回退。常规使用优先上方组合。 |
| Upscaled → Pre-FG、Render → Present、三阶段链 | **暂不支持**，DX11 跨 Present 混合链也不支持。 |
| Ray Reconstruction | Render 自动使用兼容的 Upscaled 路径。 |
| Vulkan | Upscaled 使用完整输出尺寸。兼容窗口也支持完整输出尺寸的 Present。混合阶段与独立尺寸暂不支持。 |

<a id="zh-native-prefg-resolution"></a>
原生 Pre-FG 两层不同尺寸保持 **BLOCKED／NO-GO**，不可用于玩家配置，保留默认关闭；它与已支持的 Render → Upscaled 配合 FG 是不同组合。

双模型、两层不同尺寸和混合阶段已有定向 GPU／自动化覆盖，巫师3 DX12 HDR 的 Render → Upscaled 有短时 A/B 组合实测。0.2.0 新布局／监视器已做离屏界面检查，真实游戏输入、长期稳定性和画质需按游戏确认。

#### Present 深度、运动与 FG

没有启用 DLSS 的游戏也可在兼容的普通 Present 路径使用[深度与运动设置](#zh-present)。中性输入的运动信息较少，建议转动镜头比较。诊断可查看当前路径。旧 DLSS-G Pre-FG 沿用自身提供的数据；已有的 FG 仍通过游戏或相应工具设置。

**两路画面共用双 Pass 结果（实验功能）。** 在 DX12 HDR10 下使用原生 DLSS 帧生成时，将两个 Pass 都设为 **Present**，**Pre-FG** 保持**自动**。NR Nexus 确认两路来自同一场景，并验证游戏的 HUD 混合方式后，只对无 HUD 画面执行一组双 Pass。补帧使用这份结果，显示的游戏帧在此基础上合回原有 HUD，包括半透明部分。每张游戏帧的模型调用由四次减至两次。首次校准期间或无法匹配时，两路仍各自处理。

<a id="zh-xefg-colors"></a>
#### XeFG：单层 Backbuffer 与双链选择

默认开启**画质 → 处理与兼容性 → Present → FG 高级设置 → XeFG 单颜色处理**。在 **XeFG + Present、UI Mode 为 AUTO、UI Composition 关闭**时，仅对包含 HUD 的 Backbuffer 执行 NR；1 Pass 执行一次模型调用，2 Pass 执行两次，模型、工作分辨率及所选 Pass 数不变。相比同时处理 HUDLess 和 Backbuffer 的双链，减少一条完整 NR 链的开销，实际 FPS 仍随游戏和设置变化。

升级时会一次性将旧配置的此项切到开启，其他画质参数保持原值。若单颜色模式在某游戏出现新增的 HUD 或帧生成兼容问题，关闭此项并**重启游戏**，恢复可用 HUDLess 与 Backbuffer 的原双链处理；之后的手动选择会保存。仅切换 NR 开关无需重启。

启用 UI Composition 或使用其他 UI Mode 时沿用既有兼容路由，不强制省略 HUDLess。OptiScaler 开启 UI Composition 且 XeFG 实际消费 HUDLess 时会使用双链，让两路场景颜色都经过 NR；UI 合成仍由 XeFG 完成。插件不自动修改 `OptiScaler.ini`，路由依据 SDK 实际启用状态。若优先使用单层性能，可自行在游戏或 OptiScaler 的 XeFG 设置中关闭 UI Composition，并重启游戏。此设置不改变 Render／Upscaled 或原生 DLSS FG 的策略。单层 Backbuffer 仍处理 HUD，并非单次 NR 后重组 UI 的功能。

**确认实际路径：** 游戏目录的 `ReShade.log` 中，`DLSS5 FG interval` 日志的 `last_nr_route` 表示该条记录最后一帧实际处理：`single_backbuffer` 为单层，`dual_chain` 为双链。`last_nr_route_reason=ui_composition` 表示 UI Composition 需要该兼容路径，`manual_dual` 表示手动保留双链，`ui_mode` 表示当前 UI Mode 路由；`single_color_default` 表示默认单层策略生效。`not_processed` 表示该帧未处理，应结合原因查看；`single_hudless_composed` 是既有 HUDLess 处理后合成路径。`nr_service` 中的 HUDLess／Backbuffer 和模型调用数则是整个日志区间的累计值，链数与 Pass 数分别计量。

<a id="zh-gpu-details"></a>
#### 深入查看 GPU 成本

**NR 开销计量**默认开，**GPU 分阶段计时**默认关，可在详细诊断开启。DX12／DX11 Bridge 支持查看各层位置、模型配置、工作／输出尺寸和 GPU 耗时，及 Encode、模型求值（NGX）、Resolve、阶段总耗时。

GPU 时间描述 NR 工作；监视器帧率优先采用内置输出FPS，悬停可查看当前来源。跨阶段的 **参考合计**与独立 Pass 数据见上方[性能 HUD](#zh-diagnostics)说明。FG、CPU 瓶颈和限帧影响整体 FPS，整体流畅度在游戏中比较；目前不显示缺少可靠瓶颈依据的“无 NR FPS”估算。Look 已含于 Resolve，NGX 含边界操作；读数须新鲜、已完成且匹配当前配置。模型标签是兼容规则解析后的配置，运行时内部网络不提供回读。

GPU A/B 每组收集 16 有效样本，开始／重建后 1 秒稳定期、10 秒超时；显示中位数、波动和 B−A，只接受一层实际尺寸变化。场景、位置、模型、FG、HDR 和其他设置保持相同；采集中改设置或换场景需重新采集。

比较配置开销使用上方的 **GPU A/B 实测**。旧固定像素模型的 Faster 预测入口已撤下。**NR edit trace**默认关，仅 D3D12，以日志／CSV 记录改变量供排查。

<a id="zh-profile-details"></a>
#### 方案文件与文字输入

- 共享库默认 `%LOCALAPPDATA%\NR Nexus\Presets\`；槽位按游戏存于 `%LOCALAPPDATA%\NR Nexus\Profiles\<32hex-id>\slots.json`。备份／迁移前正常退出。
- **画质**含基础模型、外观、结果、第 1 层位置／尺寸及上采样；**画质＋叠层**加启用层；**完整备份**含停用层与允许的兼容／通用字段。Slot 管理范围还包括深度与运动（`NRPresentGuides`）：它是官方 recipe 的明确字段，恢复官方方案时设为 Optional；旧 Custom 快照缺少该字段时保留当前值。跨游戏优先分享画质范围；完整备份需检查兼容值，启动期 Hook 策略改后需重启。
- 只导出允许设置及元数据，不含日志、截图、存档、报告上传设置或其他 Add-on 配置。文件在本机验证和应用；用普通本地目录，网络路径、重解析点和硬链接会被拒绝。
- 清空槽位保留当前运行配置和库文件；删除库文件须确认。损坏、只读或未来格式数据受保护，先备份并解决提示问题。
- 名称／作者／来源游戏各限 128 UTF-8 字节，描述 2048 字节，中文较早到上限。辅助输入点“应用”返回表单再保存；单行窗 Enter 不应用，Esc 优先取消输入法组合。

格式工具参考 [PRESET_FORMAT](PRESET_FORMAT.md)。

#### SDR／HDR、深度与运动参数

来源编码错误、HDR 亮度异常或运动方向有误时才改对应项。通常保持 **HDR／编码 Auto、深度用游戏标志、运动 X/Y=1、链式历史开**；可先恢复高级页默认排除自定义值，再逐项测试。

| 控件 | 默认；选项／范围 | 生效条件与用途 |
| --- | --- | --- |
| HDR 模式 | **Auto**；Classic（手动）、Anchored（手动）、Display（固定） | HDR 输入准备及传回流程，通常从 Auto 开始。 |
| 代理锚点 | **4 nits**；**0.5–32** | Anchored／Display 显示，用于绝对校准 HDR；相对 HDR 用对应来源缩放路径。 |
| 来源编码 | **Auto**，SDR／相对、Linear、PQ／10000 nits | 来源声明有误时可手动选择。开发版的 Vulkan Present 在 Auto 下能识别声明的 HDR10（PQ、BT.2020）与 scRGB，关闭 HDR 亮度保护后仍会识别。 |
| 线性单位 | **0**，**0–10000 nits** | 线性值 1.0 对应的亮度。设为 **0** 时，Auto 优先使用已知单位，如 scRGB 的 80 nit，未校准的线性来源使用相对缩放。设为正值可手动指定。 |
| 原色 | **Auto**；BT.709、BT.2020、AP1（ACEScg） | 仅提示标签，不执行色域转换。 |
| PQ 校准 | **1**；**0.005–16** | PQ 来源增益，旧迁移配置可能保留不同值。 |
| 纸白 | **203 nits**；**80–1000** | PQ HDR 桥接锚点，SDR 忽略。 |
| 场景白色比例 | **2.5375**；**0.005–16** | 浮点 HDR／经典来源缩放，PQ 使用纸白／校准。 |
| 暗部底值去除 | **Auto**；Always、Smooth Auto | 浮点 HDR：Auto 避免对相对亮度来源去除，Always 强制，Smooth Auto 平滑自动边界。 |
| HDR 传递 | **1**；**0–1** | 浮点 HDR 的暗部底值去除量，或其他 HDR 路径的传递量。SDR 或相对 HDR 自动策略无可去除量时禁用，原因见提示。 |
| 颜色强度（Color） | **1**；**0–1** | 浮点 HDR 的神经改变量比例，与结果 Colour 控件不同。 |
| 色度限制 | **1 档**；**0.25–2** | 限制亮度增益两侧的色度传递。 |
| 神经传递 | **Bounded ratio**；Consistent（曲线感知） | Display 编解码 HDR 传递；模型输入相同，Consistent 补偿代理曲线。 |
| HDR 亮度保护（开发版） | **1**，**0–1** | 同一处理位置的各个 Pass 都以第一遍之前的 HDR 原图为准，保护高光和近黑细节，限制多遍叠加带来的亮度偏移。想保留更强的光照变化可以调低，设为 **0** 关闭此项。SDR 不受影响。 |
| 风格高光保护 | **0**，**0–2 档** | 使用 Display 编解码时，可另行限制 Natural／Cinematic 风格压暗高光的幅度。**0** 和 **2** 都不加这层限制。 |
| 近黑颜色保护 | **开** | 除数类 HDR 传递，防止近黑模型色噪被放大。 |
| 亮度来源 | **Auto**；v1（帧计量）、v2（游戏曝光） | 仅相对 HDR，Auto 有可用证据时用游戏曝光，否则帧计量。 |
| 归一化 | **Stable／稳定**；Off（逐帧原值）、Slew | 相对自动缩放来源；绝对校准来源用固定单位。 |
| 提亮／压暗速度 | **4／0.5 档/秒**；**0.1–64／0.05–16** | Stable 模式，快速响应变亮、缓慢放松。 |
| 黑场保持／切镜重新初始化 | **开** | 仅 Stable，黑场／加载时保持缩放，有可用切镜证据时重置基准。 |
| Slew 步长 | **0.020 档/帧**；**0–0.5** | 仅 Slew 显示，0 相当于 Off。 |
| 深度 | **使用游戏 NGX 标志**；强制正向／反向 | 仅覆盖错误声明。 |
| 运动比例 X／Y | **各 1**；**各 −2 到 2** | 缩放游戏运动矢量，负值翻转轴。 |
| 链式历史 | **开** | 每层保留独立历史；关则额外层每帧重置，仅供诊断。 |

#### Present 专用诊断

P0 Present diagnostics 用于复现具体缺陷。日常保留 **SDR 恢复 Off、HDR 底值 Off、绕过关、模型 UI／引导继承、额外捕获关**；暗带／文本框问题先恢复 SDR 恢复 Off。

| 控件 | 选项／通常初值 | 边界 |
| --- | --- | --- |
| Present 恢复范围 | 确认全新配置为**最终 Present 与 pre-FG**；或仅最终 Present | 已有配置缺少范围键时可能显示继承：保持已有 SDR 行为、HDR 仅最终 Present；owner／service 说明有效域。未来版本／只读配置禁止编辑。 |
| Present SDR 恢复 | 新配置／正常迁移为 **Off（推荐）**；Legacy（继承）、Legacy Auto、Legacy Every block、Legacy Smooth | 仅策略有效且可写的 SDR Present；已有显式诊断选择可保留。Off 避免旧逐块扣除引起暗带／文本框。 |
| Present HDR 底值 | **Off（推荐）**；Legacy、Legacy Smooth | 仅 HDR 策略及域有效时，查看原因和只读状态。 |
| 绕过 HDR 底值 | **关**，仅会话 | 保留测量与历史，只跳过应用，不保存。 |
| 绕过 SDR 恢复／宿主外观 | **关** | 单独排查恢复、宿主结果调整或时域稳定。绕过宿主外观仍保留模型输入采样。 |
| Present 模型 UI | **Inherit／继承**；强制关／开 | 覆盖 Present 各层最终模型 UI 标志，改动重置历史。 |
| Present 诊断引导 | **Inherit／继承**；要求真实／中性 | 要求真实时，缺少匹配资源即拒绝。 |
| 捕获阶段平面 | **关** | 截图额外保存同帧诊断数据，含原始浮点平面。 |
| HDR 捕获模式 | **CommitCore**；ModelTrace（ROI） | 原始诊断捕获，不是普通截图；默认 ROI x/y 为 **0/0**，宽高 **256/128**。 |

ROI、单次 HDR、120 次 HDR Present 和 P0 捕获生成额外数据，可能掉帧，按需使用。坐标非负、尺寸正，HDR 捕获需活动 HDR 路径；等状态完成，可取消 HDR 序列。

<a id="zh-reset-details"></a>
排查兼容问题时，先关闭游戏，在 `ReShade.ini` 的 `[RenoDX.DLSS5]` 下设置 `EnableHooks=0`，再启动游戏进入**安全模式**。Nexus 菜单仍可打开，游戏继续使用自己的渲染和超分，DX11 下也保留游戏原有的 FSR 2。正常启动不受影响。

全部恢复保留启动支持策略 EnableHooks／DX11Source／ForeignNr、兼容例外 NRSdrBlackRestore 和未识别键，需按具体故障单独检查。分享报告前按[隐私说明](#zh-diagnostics)复查。

[中文目录](#zh-contents) · [English contents](#contents) · [返回 README](../README.md)
