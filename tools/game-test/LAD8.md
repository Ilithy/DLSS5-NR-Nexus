# 如龙8 Xbox DX12：手动 02 槽位

已确认本次测试拥有实际 `LikeADragon8.exe` 和前台 HWND 的调用者，可直接使用：

    from lad8_scene import run_manual_02
    state = run_manual_02(owned_window, run_directory, exit_reserve_deadline)

`run_directory` 是本轮 D 盘项目 `tmp/` 中的目录，`exit_reserve_deadline` 是调用者用 `time.monotonic()` 给出的、已留出采集或退出余量的截止时间。调用者继续持有进程与原件保护。路径依次确认 4K 简中标题、主菜单的「继续」、02 存档行的数字和选中边框、同档读档确认及已知世界，再写本轮 `scene.json`。原实机键序为 Enter、E、E、↑、E；如果进入菜单时选中了其他选项，先朝已识别的目标移一格，等画面明确显示选中位置已移动，再发下一键。确认框已经选中「是」时无需再按↑。02 未出现在已识别的可见列表里、选中项不唯一或移动未生效，就不按确认。未验证这条手柄键序。

参考图默认来自私有 `.local/game-test/lad8-reference/`，也可传 `reference_dir`。若需在标题按键前复核模块，传已有的 `before_title_action` 回调。启动、候选保护和恢复由上层调用方负责：Xbox 激活返回的进程未验证为实际游戏进程或它的父链；当前没有独立的 Xbox 启动器，也不接管玩家已经打开的游戏。

## 离线核对

有同次实机的六张归一化证据图（`title.png`、`main.png`、`slot.png`、`no.png`、`yes.png`、`world.png`）时，可离线跑同一个步骤判断：

    python -B tools/game-test/lad8_scene.py --replay-dir <archived-stage-frames> --preview --reference-dir .local/game-test/lad8-reference

JSON 的 `actions` 是离线应当发出的按键，实际不会向任何游戏发送输入。导航已通过历史真实画面回放；回放每阶段只用一帧，适用于已选好「继续」和 02 的原路径。起始选中项变化另由定向测试覆盖，新导航等待受保护实机验证。历史在 f43 进场约 76.57 秒（标题后约 9.69 秒），恢复已由该局原回执核对。

在仓库根目录，用 Pillow、NumPy 及已保存的客户端图运行：

    python -B tools/game-test/lad8_scene.py --image <4k-client.png> --reference-dir <approved-local-refs> --state slot
    python -B tools/game-test/lad8_scene.py --image <880x495-past-preview.png> --preview --reference-dir <approved-local-refs> --state world

识别状态为 title（标题提示）、main（主菜单）、slot（同一 02 存档行）、no/yes（读档确认焦点）、world（已验证的固定游戏画面）。输入是 3840×2160 的游戏客户端画面，或显式使用 --preview 传历史工具保留的 880×495 缩图，不套其他 UI 布局或任意游戏场景。普通状态的 scores 是局部相关系数；确认态依次输出弹框背景相关、问题文字的最佳相关，以及 Yes、No 的金色焦点比例。匹配退出 0，无匹配退出 1，无法读取或几何不符退出 2。

参考图使用历史 f43 游戏流程的同一套 880×495 RGB 文件，按所需场景提供 title-prompt.png、main-menu.png、manual-slot-02.png、confirm-read-02.png、yes-highlight.png、stationary-world.png。确认 No 沿用两张参考图（Yes 的问题字样、No 的背景对照记录）；确认 Yes 只用 Yes 参考图。流程应在打开确认弹框前独立核 02。保留参考图在获准的本机 D 盘位置，由 --reference-dir 明确传入；不将玩家截图和存档提交到仓库。复用原 LANCZOS 缩放；单图诊断仍沿用三处存档区域，导航另核槽位数字和实际选中项。确认态识别简中问题文字及实际选中的按钮，且另一个按钮不能也亮。半透明弹框后面的场景只记录分数，不影响确认。

原 f43 Xbox 实机通过 DEV 变更 Nexus 设置。图像识别成功仅说明现场阶段，NR 执行和实际上屏仍由对应采集器核对。
