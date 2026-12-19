# 博德之门 3 Steam／Vulkan

```powershell
./tools/game-test/run-steam-game.ps1 -Game bg3-vulkan -Scene window -Preflight
./tools/game-test/run-steam-game.ps1 -Game bg3-vulkan -Scene continue-save -Preflight
./tools/game-test/run-steam-game.ps1 -Game bg3-vulkan -Scene continue-save
```

- 沿用现有 Steam `--skip-launcher` 启动配置，不写 Steam 设置，也不直启 `bg3.exe`。实际退出前仍核对本轮 Steam 请求、唯一 Steam Action、`LariLauncher`→Vulkan 的 Win32 父链、PID 和创建时间。
- `continue-save` 从本地 `.local/game-test/bg3-vulkan.json` 读取 `save_name`（Story 下完整存档目录名）和 `save_sha256`，或由 `-SaveName` 明确指定最新的存档目录名。原档须是唯一最新的剧情存档；已存在的图形配置和实际存档受保护。
- 菜单按原实机：只在实际提示上按一次 Enter，同一「继续」控件连续两次稳定识别后点击一次。随后只看该局点击后新增日志，指定档进入 LoadLevel 再到服务端和客户端 Running。等到真场景才放行 `-CaptureScript`。
- 已在独立帧生成测试中实测 Steam 绑定、Vulkan 菜单、指定存档进场、自动采集和恢复。启动时可能在同一窗口上重建交换链。首次读屏前会在原超时内确认窗口连续 6 秒未挂起，激活后仍逐次核对前台。不会在 DX11、启动参数弹框或未知菜单上发送替代输入。

## 离线保留的历史识别入口

日志输入应从调用方确认属于本局的偏移开始。OCR 的 selected 只确认目标行和唯一载入按钮同屏，选中高亮须另行确认。已有两张实机主菜单图的「载入游戏」OCR 带误识字符，精确匹配会停下；当时实机通过的是已独立确认目标后选「继续」。

    python -B tools/game-test/bg3_scene.py menu <existing-ocr-json> --state main
    python -B tools/game-test/bg3_scene.py menu <existing-ocr-json> --state load --target-title "<exact visible save name>"
    python -B tools/game-test/bg3_scene.py menu <existing-ocr-json> --state selected --target-title "<exact visible save name>"
    python -B tools/game-test/bg3_scene.py scene <network-session-log-or-suffix> --target-id "<exact save request ID>" --offset <start-byte>

Output is a JSON match receipt; 0 means matched and 1 means the target was not found, and 2 means the input or arguments were invalid. Input and output stay with the invoking task. The commands read saved OCR rows or a fresh, single-session network log segment. They never start a process, select a window, press a key or adjust settings. The Python entry points can be reused by a launcher which already has verified task ownership. For live input, the historical driver also required the same action and a stable point within 12 px across two successive OCR samples, plus its foreground check. The offline helper checks one sample at a time.

The default main-menu route opens Load Game to pick the exact save. Pass --continue-target-proven only if the current Continue choice was verified independently. With the menu and save strings kept in the invoking task, no player's save identifier is recorded in the source. The network check requires the exact requested ID then the LoadSession to LoadLevel transition in the same suffix; it detects an unexpected request and does not establish frame generation, NR or final presentation.

Evidence: the earlier BG3 Vulkan regression flow kept bg3_exact_save_menu.py with run-bg3-estimation-toggle-off.py in temporary task artifacts. Its cited windows reached the exact scene and collected receipts, but the retained Steam process records, including the inspected 16 Vulkan guide/estimation results, did not qualify the task-owned termination path. This is the reusable recognition only. The software tests exercise exact save choice, ambiguous menus, and the log ordering. Neither the historical results nor these tests establish a new unattended launcher.

## Actual Vulkan After-SR source

For a DEV source qualification, use After SR and temporarily enable the existing
edit trace (NREditTrace=1). Read the fresh post-load Vulkan SR source contract
record. It reports the observed Vulkan view and resource formats, the flags from
the same DLSS feature's Create call, and the route's content classification.
A flags read failure is explicit (flags_known=0); do not interpret it as SDR.
The swapchain or Windows display HDR mode is a separate record. The source
record precedes NR execution and does not claim any model call or presentation.
