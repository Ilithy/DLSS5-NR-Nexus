# 仙剑奇侠传 7：固定启动与 103 号存档

在仓库根运行：

```powershell
./tools/game-test/run-steam-game.ps1 -Game pal7 -Scene window -Preflight
./tools/game-test/run-steam-game.ps1 -Game pal7 -Scene continue-103 -Preflight
./tools/game-test/run-steam-game.ps1 -Game pal7 -Scene continue-103
```

- 游戏按当前 Steam 安装启动。本次请求给游戏传独有标记，确认 PID、创建时间和实际主窗口；启动过渡窗口不会接收操作。
- 使用本机已确认的 3840×2160 简中 `continue-4k.png`，默认目录 `.local/game-test/pal7-reference/`，也可用 `-ReferenceDirectory` 指定 D 盘目录。保留玩家当前分辨率与设置；不同布局需要另行验证。
- `103.sav` 须唯一且是当前账户最新的编号存档。三个菜单字形匹配后只点击一次「继续」，随后从点击前的实际日志位置开始找 103 和 Level_001。该路径有已验证的鼠标输入，手柄进档未验证。
- 需要采集时传 `-CaptureScript` 和 `-CaptureSeconds`；继承公共候选校验、场景确认、前台、进程退出和原文件核对流程。若不传采集脚本，只检查进场。
- Steam DX12 的 `continue-103` 已实机核对中文路径、4K 菜单识别、103 号存档与 Level_001、采集回执、正常退出和恢复。引擎可能在窗口关闭后继续释放 D3D12 资源，实测退出约 18 秒。该游戏保留 45 秒正常退出时间，期间持续保护进程和文件，超时后的受保护终止仍记为失败。

## 离线核对旧 110 号场景

Run from the repository root with the same Python/Pillow/NumPy environment used by the previous recorder:

    python -B tools/game-test/pal7_scene.py --image <captured-4k-client-image> --reference <verified-4k-title-image>
    python -B tools/game-test/pal7_scene.py --log <isolated-session-log-suffix>
    python -B tools/game-test/pal7_scene.py --log <game-log> --offset <start-byte-of-this-session>

All three commands only read files. They print a JSON receipt and return 0 on a match or 1 when it was not found. Unreadable input or invalid arguments return 2. The log input must belong to a single session, starting before the save request; an old whole log can contain an unrelated successful load. The result certifies the menu shape or the logged scene, not game process ownership, NR output or the final display path. An input owner can reuse the Python functions without copying the former runner.

The menu matcher is specific to the observed 3840×2160 client layout. It checks the Continue glyph and both of its neighbors at the original offsets, with all three scores at least 0.90. Use the actual PAL7 title frame from the successful old pixel flow as reference (recorded reference SHA-256 c8e7bf7cce2ff9efae04a3847cf2794d4be7eb95267a98b3776a3170f2343897), or an independently confirmed frame from the same layout and language. The three scores are shape similarity, not probabilities. No screenshots or saves are checked into Git.

Evidence: the earlier DX12 pixel workflow at tmp/v090-regression-owner-probe/pixel-prep/run-pal7-fixed-continue-pixels.py used this same menu location and confirmed save 110 followed by map 1001. That run used a protected fixed test state and captured DXGI writebacks after entering the scene. The current reusable helper has software tests; its output on a given old log still depends on using the correct session boundary. The historical Steam acceptance used AppID/PID/creation records without a task-to-launch binding, so this tool has no launch, input or exit actions. It also contains no deployment or DEV setting changes.
