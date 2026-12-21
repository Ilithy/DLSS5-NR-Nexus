# 本地实机测试入口

入口的旧实机、当前验证状态和用时口径见 [实机证据与选型](EVIDENCE.md)。

## 按游戏选择入口

采用 `-applaunch` 和本次随机标识启动时，须能读取 Steam 的 `console_log.txt`。启动到期时若 Steam 仍在处理同一请求，worker 和 watchdog 单独计算准备时间，最多自动等待 300 秒。查看 `startup-pending.json` 的 `steam_preparation`。超限或已识别请求的归属不明时，父进程保持文件保护、继续复核并提示 `HUMAN_INTERVENTION_REQUIRED`，见 `steam-intervention-required.json`。若日志持续不可读且无法核实子进程，保护会持续到人工介入，请勿终止 runner。日志中的操作进度不能作为游戏进程归属凭据。直接创建子进程的入口沿用原时限。

- **赛博朋克 2077 Steam**：`./tools/game-test/run-steam-game.ps1 -Game cyberpunk2077 -Scene window -Preflight`。
  沿用 Steam 中已有的 `--launcher-skip`，不改启动项。保护现有 UserSettings.json、存档目录内文件和游戏程序目录下的 INI 及插件。
  去掉 `-Preflight` 后核验窗口及插件加载，不操作菜单或读档。需要继续观察启动时，配合 `-CaptureScript` 和 `-CaptureSeconds`。
  已实测预检、窗口及插件加载、启动采集、正常退出与文件恢复核验。若 REDEngine 报告队列新出现本次进程的崩溃目录，结果记为失败，`crashes` 仅记录目录名。
- **巫师3 Steam／DX12**：继续使用下文的 `tools/run-game-test.ps1` 或 `tools/run-fg-acceptance.ps1`。
  支持精确存档、脚本桥进场、指定时段自动采集和受保护退出。
- **Stray Steam／DX11**：使用 [run-steam-game.ps1](run-steam-game.ps1)。它将原先成功的
  Steam 直发启动参数和死城视觉导航迁入同一套保护／采集流程。`window` 验证本次实际启动、
  前台窗口和模块绑定，不操作菜单。`dead-city` 进入死城一档，`inside-wall-slot-2` 进入墙内二档。
  两个场景都确认主界面、存档卡、继续和实际游戏画面后放行采集。任何一次只操作确认属于本轮的游戏。
- **女鬼桥 Steam／DX11、DX12** 可用 `./tools/game-test/run-steam-game.ps1 -Game bridge-curse-dx12 -Scene window`，DX11 选 `-Game bridge-curse-dx11`。
  要求 Steam 已运行。runner 从同一已核对的 Steam 安装直接创建游戏进程，固定传入 `-dx11` 或 `-dx12`，按子进程身份保护启动、窗口和退出。
  `-Preflight` 可先检查安装和候选；`-Scene continue -ReferenceDirectory <本地 D 盘参考图目录>`
  用同一 3840×2160 场景的 `content-screen.png`、`main-menu.png`、`checkpoint.png` 确认警告页、继续和进档。
  普通进档也支持 1920×1080 客户区，使用同一套参考图，按客户区换算点击位置。检查点按门框、走廊壁灯和地砖匹配，避开左柱、近处反光和右下角图标。连续两帧相关度均须达到 0.90，且画面亮度、前台归属检查通过。
  光标移到“继续”后，须在原启动时限内持续两秒确认主菜单才能点击，画面变化会重新确认。异尺寸显示可能只选中菜单项。点击后三秒仍连续确认主菜单且首行红色选中条始终可见时，才补一次 Enter。
  参考图与当前游戏语言和 HDR／SDR 模式对应。runner 仅在核对本次进程、可见对话框与已知存档保护警告的完整匹配条件后确认，
  跨进程子控件文字读取有超时上限。无法识别时保留现场并停止输入，配置和存档保护持续至退出恢复。
  可在 `-Scene continue` 追加 `-BridgeCurseFsr2`，同目录另需 `settings-menu.png`、`graphics-menu.png`、`fsr-on.png` 和 `resume-menu.png`。
  四张图分别对应游戏设定页、画面设定页、选中且开启 AMD FSR 2.0 的行、退出后高亮设定的主菜单。
  脚本只在识别到关闭且焦点在首行时下移六行，复核焦点与开关后才按一次 D。已开启时跳过调整，保留当前质量档，不改写 Engine.ini。
  进档后 `scene.json` 的 `fsr2` 记录菜单初态、终态和是否按键调整。`api` 取自本局 ReShade.log 已呈现帧的 NR-VERDICT，缺失或与请求不符时停止采集。
  超分实际调用、替换与交付需另查采集回执。进档和菜单截图仅作对应场景与选项的证据。
  `python -B tools/game-test/test_bridge_curse_scene.py` 离线检查匹配和拒绝分支。DX11、DX12 均已验证 1080p → 4K 进档与恢复，DX12 也验证了原生 1080p 和未知弹窗停止。可选菜单流程及已知警告的自动确认待实机复核。
  进档后可传 `-CaptureScript` 和 `-CaptureSeconds` 启动采集。
- **最终幻想 XV Steam**：`./tools/game-test/run-steam-game.ps1 -Game ffxv -Scene hammerhead-05 -Preflight`。
  复用已实机用过的游戏直启和手柄进 05 存档流程。需要通过本地存档、配置、参考图和手柄工具预检。`window` 仅检查窗口入口；迁入版尚待正式实机验证。
- **仙剑奇侠传 7 Steam／DX12**：`./tools/game-test/run-steam-game.ps1 -Game pal7 -Scene continue-103 -Preflight`。
  `window` 核验实际主窗口；`continue-103` 用 4K 菜单模板确认「继续」，核对 103 号存档加载到 Level_001，然后可采集。
  `continue-103` 已完成中文安装路径下的 4K 实机采集、正常退出及受保护恢复。见 [PAL7 运行方法及旧 110 对照](PAL7.md)。
- **森林之子 Steam／DX11**：`./tools/game-test/run-steam-game.ps1 -Game forest -Scene day-00 -Preflight`。
  窗口或 4K 简中 Day 00 现场均可选；保护原档，逐阶段点击后，用现场图与新增 Unity 日志一起确认进场。见 [森林之子入口](FOREST.md)。固定 Steam 确权组合首次实机待验。
- **四海兄弟：最终版 Steam／DX11**：`./tools/game-test/run-steam-game.ps1 -Game mafia-de -Scene window -Preflight`。
  复用已证直启、主窗口和公共采集，保护实际存档及配置；要求 Steam 已运行。`window` 不发任何菜单输入。可附加现有采集脚本；迁入组合首次完整实机待验。
- **博德之门 3 Steam／Vulkan**：`./tools/game-test/run-steam-game.ps1 -Game bg3-vulkan -Scene continue-save -Preflight`。
  `window` 核验实际 Vulkan 窗口，`continue-save` 使用两次相同「继续」识别及指定存档进入 Running 的日志确认。已实测载档、自动采集与恢复，详见 [BG3 入口与实机状态](BG3.md)。
  `continue-save` 在原超时内先被动观察同一 Vulkan 窗口连续 6 秒未挂起，再激活并读屏，避开启动时的交换链重建。此步骤不依赖插件日志。
- **如龙 8 Xbox／4K**：见 [如龙 8 手动 02 存档入口](LAD8.md)。已有受保护进程可复用分阶段载档校验；按实际菜单与存档选中项移动，历史画面回放通过，新导航待实机验证。独立 Xbox 启动入口仍待确权验证。
- **怪物猎人：崛起 Steam／DX12**：`./tools/game-test/run-steam-game.ps1 -Game mhr -Scene window -Preflight`。
  `title-probe` 可自动识别真实标题并读回一次虚拟手柄 A；这是输入验证，暂未验按键实际推进到菜单或进档。没有安装 Nexus 时，窗口预检可核当前已安装的游戏 RenoDX add-on，不会安装或替换任何东西。
- **Luto Steam／DX12**：`./tools/game-test/run-steam-game.ps1 -Game luto -Scene main-title -Preflight`。
  [Luto 标题采集入口](LUTO.md)已实机核验 Steam 双注册、启动归属、采集前后主菜单、正常退出及恢复。未接入自动进档。
- 新场景优先扩展现有入口、参数或独立采集脚本。游戏导航优先采用已经验证的虚拟手柄，
  保留证明更可靠的专用入口（例如巫师3脚本桥）。Nexus 业务设置走 DEV 命令；
  菜单导航输入和 Nexus 配置操作是两件事。

### Stray 示例

在仓库根目录运行。通常保持当前 Steam 会话，关闭正在游玩的 Stray；无需打开 Steam 属性、
预先改启动选项或直接启动游戏 EXE。先跑无启动的预检，确认实际 Steam 库、游戏路径、
候选哈希和采集脚本。

```powershell
./tools/game-test/run-steam-game.ps1 -Game stray -Scene window -Preflight
./tools/game-test/run-steam-game.ps1 -Game stray -Scene dead-city
```

- 参考图默认读取私有 `.local/game-test/stray-reference/`，也可传 `-ReferenceDirectory`。
  放同一布局下已确认的 `start-game.png`、`slot.png`、`continue.png`、`gameplay.png`；
  `dead-city` 对应玩家本地的死城 Slot 1。换语言、布局或存档后需要对应参考图；
  验识失败时停止导航，不靠盲按重试。项目不分发游戏截图或存档。
- `-CandidateDirectory` 可选，核对该候选与游戏实际安装的 add-on／候选自带 companion
  一致；省略时记录当前安装。包路径与游戏中已映射的模块路径分开取证。
- `-LaunchArgument @('-novsync')` 按本次测量条件可选；默认沿用当前设置。
  `-OutputRoot` 只接受本项目 D 盘 `tmp/` 下的输出路径。
- `-CaptureScript <path> -CaptureSeconds <10..360>` 自动启动同一受保护采集壳；
  脚本得到本轮目录，读取 `target.json`、`owned-process.json` 和 `capture-ready.json`，
  持续核对同一 PID、FILETIME、实际前台。采集成功时写同一 PID 的
  `capture-complete.json`（`completed: true`）并以 0 退出；两个条件同时满足才确认完成。
  功能是否执行、真实上屏、帧率／帧节奏均以实际采集和所选指标为准。
- Stray 默认优先已有真机读回的虚拟手柄。使用本机已配置的、与 4807 Stray /
  FFXV 05 实机一致的 XInput helper（私有 `.local/game-test/xinput-readback.exe`）
  及 `stray-reference-pad/` 菜单模板；可通过 `-ControllerPath` 和 `-ReferenceDirectory`
  显式指定。工具不安装 ViGEmBus，也不分发其驱动。进入下一画面前会核对同一
  XInput 槽的按下、松开和归中；进场后先结束本轮设备，再按原采集流程继续。
- 显式要求手柄（`-InputMode controller`）时，缺依赖在预检失败；auto 仅在手柄私有
  输入尚未配置时选已验证的键盘路线，结果会记录实际导航方式。已尝试连接但读回失败
  时当轮停止，不继续盲发按键。11 月 24 日 4807 已用 A 三次进死城并采集和退出；
  该局自动制图失败。原始导航／采集、后续离线图、迁入代码的软件回归分别记录。
- 物理手柄与虚拟手柄并存时，可用 `-ControllerPath` 显式指定已核定的两段式 helper。它在游戏还未启动时识别本次虚拟槽，
  然后只绑定本次游戏已确权的前台窗口并送键。默认 helper 和菜单验证保持原样。

墙内二档使用 `-Scene inside-wall-slot-2 -ReferenceDirectory <本地 D 盘参考图目录>`。目录提供同一场景与菜单布局实拍的
`slot2-title.png`、`slot2-left-focus.png`、`slot2-middle-focus.png`、`slot2-continue.png`、`slot2-actual-unpaused.png`。
预检核对唯一的 `Slot_2/Data.sav`、墙内 `ZoneName` 和原档 SHA-256。主菜单淡入时，需连续两帧匹配「开始游戏」，且该区域灰度均值、标准差的相对变化均不超过 5%，才按一次 A。虚拟手柄从左卡移到中卡，确认中卡的「继续」后加载。
同一前台窗口连续两次匹配墙内世界地标且无菜单提示后才放行，手柄保持连接至采集结束。
画面归一化至 1280×720 后，左侧地标识别区从 x=224 开始，与左上角 NR Nexus HUD 覆盖区（x=0–215）相隔 8 像素。
`scene.json` 记录档位、存档散列和窗口身份，`capture-review/` 保留导航实拍，可沿用 `camera_sweep.py`。
已在 Steam DX11 实机验证墙内二档自动进场、采集、退出和存档复核。

## NVIDIA Alt+R PC 延迟取证

只读 Alt+R 的采集脚本应在已放行的采集轮次调用
`nvidia_pc_latency.capture(run, window, "alt-r-observed-0", spec=target.get("pc_latency_roi"))`，
不用全画幅截图接口。`phase` 可用 `initial`、`toggled` 或 `observed`；显示或切换 NVIDIA
叠加层仍由原用例处理。4K 横向布局的默认物理像素区域为 `[2420,28,3070,70]`（650×42）。
其它布局在本轮目标提供物理客户区尺寸、DPI 和左／上／右／下坐标，例如
`{"pc_latency_roi":{"client_size":[3840,2160],"dpi":96,"box":[2420,28,3070,70]}}`。
所选区域应包含完整标签、数值、单位；中文界面显示短标签「延迟」时，也保留相邻的 NVIDIA FG OVR。
尺寸或指定 DPI 对不上时，只写明原因的回执，不截图。

每样本只保留 `capture-review/alt-r-*.png` 的原尺寸无损小图和配对 JSON（运行 ID、QPC 起止、
实际窗口与采集区域、图像哈希）。优先直接拷贝区域；回退至 Pillow 时也只在内存裁剪。
运行结束后按公共采集流程复核和结案。NR 画质、游戏场景等原有全图证据照常采集。

需要读数时，复用 [WinRT OCR](build-ocr.ps1) 生成的本地工具：

```powershell
python -B tools/game-test/nvidia_pc_latency.py <运行目录> --ocr <本地 OCR.exe>
```

输出按阶段给出可读样本数、PC 延迟中位数及每份回执；找不到有效标签或单位、显示 N/A、布局不符时留空。
这是 NVIDIA 叠加层的「PC 延迟」，和 ETW 按输入／扫屏重建的 PCL 分开记录。

### Reflex / PCL 同窗归约

[reflex_timing.py](reflex_timing.py) 在离线分析时调用 `analyze(frames, events, pcl, periods, hz, multiplier=3)`，省略倍率可按每组实际张数统计。先按采集回执核对同一 ETL、PID、HWND、QPC 频率与无丢事件。传入按目标窗口和提交序号唯一关联的 `frames`（`tid/native/dxgi_start/dxgi_end/swapchain/screen_corrected/screen_basis`），Nexus 和 NVIDIA PCL 完整解码的 `events`、`pcl`（`pid/tid/qpc/name/properties`），以及 `name/start/end` 表示的左闭右开 QPC 窗口。校正依据为 `sync_dpc` 或 `nvidia_flip_request`，不以原始 MMIO 时间代替缺失值。运行 `python -B tools/game-test/test_reflex_timing.py` 验证合成样本。

`periods` 按窗口名给出统计。每个 Marker 22 批次须有同线程同 FrameID 的 11/12 对，各自夹住唯一 DXGI 提交并逐相确认校正显示时间。按 Marker 8 划窗。单发送者下，前次回传至本次之间只有一个 PCLStatsInput 且能关联同帧后续批次时计入 `linked`。按实际倍率查看 `input_to_outputs`，`input_to_base` 以 Streamline 组末为基础帧位置。`groups/samples/rejected` 分别保留帧组、有效样本和排除原因。输入事件是 PCL 软件探针，标记区间反映调用点，是否包含实际游戏模拟需独立验证。帧组时序不能确认像素内容、面板发光或鼠标响应。

游戏和 Nexus 同时运行 PCL 时，`inputs` 和 `pings` 包括双方。只有一方按窗口消息 `MsgId` 发送、另一方按线程 `IdThread` 发送，且 DEV 记录能逐次确认私有通知取走、同代同源回送和主机成功交付，才将私有样本计入 `linked`。这类 `samples` 另有目标线程 `ping_thread` 和窗口取走时刻 `removed_qpc`。游戏回送、缺少回执或无法区分来源的探针不计入。两个时钟各有自己的模拟起点，跨来源比较需先核清帧归属。

在这些已核实的双路样本中，`intervening_game_inputs` 统计私有发送之后、私有 Marker 8 之前的游戏 `MsgId` 发送次数。恰有一次时，`game_input_delta_ms` 给出游戏发送比私有发送晚多少毫秒，其余情况为 `null`。这两项只描述发送时序，不能据此确认 FrameView 的配对方式，也不改变 `input_qpc` 或延迟统计。

`base` 和 `display` 分别按 Marker 22 和原生 Present 归窗，以校正显示间隔计算帧率和 1% Low（最慢 1% 间隔均值的倒数）。缺失、重复或倒序时该窗口对应节奏留空。毫秒分布给出样本数、均值、中位数和最近秩 P95/P99，缺测值为 `null`。

DEV 的 `NRNexusXeFGGpu` 提供者还可核对下列输入事件。采集方式与下文 Streamline 阶段计时相同。普通构建不需要开启这些事件。

- `StreamlineWindowInput` 记录窗口线程已取走的消息。`Message=0` 时，非零 `Token` 标识调度唤醒，非零 `PingThread` 标识窗口已取走从私有 PCL 线程转来的通知。`PollBeginQpc` 是这次处理在锁内检查等待条件前的 QPC，事件时间是处理结束时刻，差值包含等待与少量记账开销。`SubmittedOnRemove` 和 `Submitted` 分别是进入和离开这次处理时已开始提交的最大源序号。255 和 256 分别是原始输入通知和按键按下消息，不记录键值或鼠标数据。直接由窗口接收时，`Message` 非零且等于 `PingId` 才是 PCL 探针。`Started / Completed / Submitted` 是生产者的源序号，分别对应提前开始等待、分离线程成功唤醒并标记、开始提交。`Trial` 是最近探测的源，`Lead` 为 0 未定、1 独立完成等待、2 独立提交、3 未见进展或 4 仅观察到下一次等待开始。`MotionVotes` 的 +2／−2 表示两次动作的运动矢量或相邻基础画面的颜色变化分别支持后一帧／首个可用帧，单次或无结论时沿用生产者的进度判断。
- `StreamlineInputMotion` 记录已完成回读的运动幅度，按 `Epoch`、输入源 `Pair` 和源序号 `Sequence` 区分两张候选画面。单次输入比较 `Pair`、`Pair+1`。连续输入结束后，以末次输入为 `Pair`，比较 `Pair+1`、`Pair+2`。`LastInput` 表示最近输入可对应的最早源，`Metric=0` 时 `Magnitude` 是半精度归一化运动幅度的原始位，`Metric=1` 时是统一到 10 位范围的 RGB 差值，均为采样区域的中位数。`GuideValid` 表示同一源是否另有可用的运动矢量，`GuideMagnitude` 使用与 `Metric=0` 相同的单位。直接模型在两次 RGB 差值均小于 16 且同源引导均有效时才改用这一对引导，`Metric` 仍描述主采样。`MotionVotes` 为处理该次回读后的值。该事件不包含原始图像或输入载荷。
- 以相同 `Epoch` 及 `PingSource` 对应 `StreamlineLatencyPing.Sequence`，确认 `Result=0` 后，再按 `Token` 核对 PCL 的 Marker 8 和呈现批次。不要从窗口通知或运动采样推断哪些像素已经响应输入。

## 通用大转镜采集

《女鬼桥》DX11 和 DX12 的 `continue` 均须在同一窗口确认实际 API 与存档检查点。指定采集脚本时，即使未启用 FSR 2，`scene.json` 也会分别记录本次 Present 日志中的 `api` 和启动参数指定的 `expected_api`。转镜采集要求实测 API 与目标一致。已进入自带验收脚本核准的世界场景时，可直接用 `-CaptureScript tools/game-test/camera_sweep.py`。例如：

```powershell
./tools/game-test/run-steam-game.ps1 -Game stray -Scene dead-city -CaptureScript tools/game-test/camera_sweep.py -CaptureSeconds 15
```

同一前台窗口内采集起始、三次 +180 鼠标增量后的转镜、三次 -180 反转后三张图，同时记录每次输入的 QPC。沿用巫师3已实际采集过的相对移动序列；此通用版已做软件验证，首次跟随场景实机待验。目录只保留三张检查图和回执；该工具不启动 ETW、不报告帧率或显示延迟。窗口／标题场景拒绝发移动。

## 巫师3测试入口

本入口支持 Steam／巫师3 DX12。自动启动先用 OCR 确认片头／标题主菜单，再通过游戏脚本桥精确加载存档及正常退出；runner 在受保护会话中临时部署本仓库的 source-only bridge Mod，使用 -net -debugscripts 与本机 loopback 调试端口通信。现有存档／配置保护、进程归属、崩溃检查、恢复流程继续复用。它不是通用游戏驱动，不包含悟空无人选档。

客户端连接 `127.0.0.1:37001`；已验证的游戏调试服务监听 `0.0.0.0:37001`，外部可达范围取决于现有防火墙设置。调试服务随本次所属游戏进程退出而结束。

默认 smoke／menu／calibrate 在启动阶段构建并使用 OCR，选档和退出不以鼠标或键盘导航。标题确认保留“读取游戏／退出游戏／新游戏”组合；脚本后端遇到浮层遮挡“新游戏”时，也接受“读取游戏／退出游戏／游戏模组”及“更新亮点”或“制作人员”的组合，随后仍核对脚本桥回执。未知界面和普通暂停菜单不会仅凭桥能响应就算标题就绪。

Smoke 必须每轮传 -Save 和当前存档文件名；游戏通过 ListSavedGames 按唯一完整文件名载入，runner 先核对该存档 SHA-256，再连续两次确认 GetLoadGameProgress 非错误且玩家对象有效，才记为游戏态就绪。菜单退出调用游戏 API 并等待所属进程退出。首次启动观察／输入及 CaptureScript 采集边界均核对 HWND、PID、创建时间、路径和真实前台。确定性脚本错误立即失败，不拖到整段超时；默认自动重试为 0。

《巫师 3》脚本 smoke 在进档稳定后、采集前查询一次游戏当前的超分和补帧状态。仅当游戏公开脚本包含所需查询函数且未预装同名桥时，runner 才把只读 [查询脚本](mods/NRNXTestUpscaler.ws) 加入本次临时桥，随桥一起校验和移除。`target.json` 中 `witcher_upscaler_probe` 表示是否启用查询。
`game-upscaler.json` 的 `enabled` 记录游戏报告的 DLSS、FSR、XeSS、TAA、RR、各自的补帧和 PT／RT 开关，`fsr_version` 保留游戏报告的版本或空串，`graphics_aa_mode` 为 Graphics 菜单返回值。用 `request_id` 关联 `events.jsonl` 中的桥接回执。游戏所选的入口和 Nexus 接管后实际执行的超分分别核对。

片头跳过只使用实际识别到的“跳过”提示及现有 Space 输入；没有提示时继续在原预算内等待，不安装或依赖强制跳过片头的 Mod。

两个 PowerShell 入口接受 `-CaptureScript 指向 tools/ 或 tmp/ 下的 Python 脚本`，同时指定非零 `-CaptureHoldSeconds`。入口在安装前校验参数，普通桌面上下文重启保留该绝对路径。runner 预检记录脚本 SHA256，在 `CAPTURE_READY` 后复核并仅启动一次，调用形式为同一 Python 的 `-B <脚本> <本次运行目录>`，输出写 `automatic-capture.log`。该选项不能与 `ManualImeSession` 或 `InstallOnly` 搭配。

采集器读取 capture-ready.json 的 automatic_foreground=true 和本次 owned-process.json，核对唯一进程／窗口身份并自动激活。动态采样与转镜期间持续核验前台和几何，失焦即停止，不在采样中反复激活。收到 capture-cancel.json 应停止输入；采集脚本退出前应先等本轮子采集器结束，失败时也一样。异常写 capture-failed.json，成功收尾才写匹配 PID 的 capture-complete.json。使用 CaptureScript 时还必须由父进程观察到脚本零码退出并写 capture-script-result.json，worker 才允许请求正常退出。提前完成、失败／损坏凭据或超时不能释放门禁。父进程已经观察到采集脚本自行退出时，失败仍记失败；确认游戏退出并恢复后可清理中间件，保留诊断和待复核原件。取消后的强制或未确认退出仍保留待处理产物。恢复前先结束采集器和 worker，文件保护保持到本次游戏退出并恢复完成。

静态阶段采证使用 `-CaptureScript tools/game-test/static_capture.py`（入口会解析为绝对路径）。采集器直接采用 runner 传入的本次目录，核对 `target.json` 哈希、脚本哈希和 owner／ready 身份，不限定 case 目录名。先生成本轮目标副本，原目标不改：

```powershell
& $pythonPath -B ./tools/game-test/static_capture.py --prepare-target $targetPath `
    --output-target "$taskRoot/target.json" --hold-seconds 600 `
    --exit-reserve-seconds 60 --stage-timeout-seconds 60
```

新准备的目标默认使用开发脚本接口，`--development-control` 保留兼容。ReShade／NR Nexus 界面的功能操作和参数切换调用与生产 UI 相同的业务入口，不通过 OCR／Computer Use 点按钮；缺少命令或开发接口时报告不可执行，不回退 UI。仅验收该界面的玩家点击流程时使用 `--ui-validation`，目标同时记录 `static_capture.ui_validation=true` 和 `dev_control=false`。游戏界面和启动过场沿用各自已验证流程。接口客户端 `tools/dev_control.py` 只依赖 Python 标准库，连接 `\\.\pipe\nr-nexus-dev-<pid>`；每帧为 4 字节小端长度和最多 64 KiB 的 UTF-8 JSON。连接等待、OVERLAPPED 读写、部分帧和确认往返共用有界 deadline。客户端核对管道服务 PID，并在请求前后核对 `owned-process.json.created` 的原始 Windows FILETIME；`--process-created` 使用该整数的十进制字符串，不转换成 Unix 时间。接口需由开发候选显式启用；本说明不授予安装或游戏启动权限。

对重建／重启验收，使用 DEV `set NRIndependentFGBackend` 走补帧引擎菜单的持久化入口（0 AMD FSR、1 Intel XeSS-FG、2 NVIDIA VFG、3 NVIDIA DLSS MFG）。回执 `state.settings` 是已保存的下次选择，当前输出须看已安装的引擎和交付。受保护实机结束前恢复原设置。

定位状态超时时，可在同一命令附加 `--journal <新的本地JSONL路径>`，保留带UTC时间的请求、每次回执和最终异常栈。`status()` 会在原deadline内重试 `runtime_busy`／`configuration_changed`；最终超时不能单独解释为管道没有回复。请求记录表示客户端准备发送，不等于服务端已接收；按回执与异常位置区分忙碌重试、连接等待及读写阶段。Python采集器可直接复用 `Client(..., journal=callback)`；日志只保存本地，不覆盖已有文件或改变请求／确认语义。

开发候选使用 `tools/build.ps1 -ToolRoot <既有工具目录> -Configuration Release -DevControl -BuildDirectory build/dev-control`；该开关不能使用普通 `build` 输出目录。普通构建显式设置 `NR_NEXUS_DEV_CONTROL=OFF`，开发目录与普通目录的 DLL 分别核对哈希和实际加载身份。无面板／绘制请求时接口仍由选定 ReShade 帧回调执行。只读配置状态不建立 GPU 完成证据；区域遮罩的 `resolved_masks` 也只表示逐层解析参数。

```powershell
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 status
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 set NRHookPoint 1
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 set NRDLSSMFGMultiplier 4
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 reset-nr
```

`reset-nr`（Python：`Client.reset_nr()`，协议：`reset_nr`）调用现有“Reset NR feature and clear failure latch”按钮使用的 `RecreateFeatures()`，不修改画质设置。需要包含此命令的 DEV 候选；旧候选的 `invalid_operation` 是未执行，不能用同值赋值、切换其他设置或按钮代替。回执表示业务入口已执行，后续模型创建、新锚点、刷新／复用和 GPU 完成仍须分别观察。结果未知时只查询原请求回执，不重复发送 Reset。

独立 FG 同窗口对照可用 `Client.set("NRIndependentFG", 0)` 关闭、`Client.set("NRIndependentFG", 1)` 开启，均调用正式的设置事务。先用开启配置启动一次，确认已建立所需窗口所有权；热切只改变生成请求，不将状态回执当成 FG 实际生成或显示。首次冷启动没有接管的窗口不会被事后热切替换。

NVIDIA VFG 倍率可用 `Client.set("NRIndependentVFGMultiplier", 3)` 调整。该命令使用正式菜单的倍率设置，读取 `nvidia_vfg.multiplier`、模型及呈现代次确认实际生效。在已确认进档的公共 Steam runner 中，`-CaptureScript tools/game-test/vfg_capture.py -CaptureSeconds 80` 默认记录 3×、B-only、2×、4× 的同窗 ETL、设置回执和转镜输入。定向复验可在受保护部署配置的 `vfg_capture.multipliers` 中只指定所需顺序，例如 `[0, 2]`。同步采样可提供 `vfg_capture.pixel_sampler` 和 `pixel_sampler_sha256`，并在 `runtime_sha256` 指定应映射的候选文件。ETL 关闭后用 [VFG 离线逐相时序](EVIDENCE.md#nvidia-vfg-原窗离线逐相时序) 关联物理接纳和显示。

同窗 4× 限帧对照可在受保护部署配置中添加 `"vfg_capture": {"multipliers": [4], "cap_fps": 90}`，并保留本次已有的运行件校验和像素采样配置。采集器通过正式设置的 DEV 入口先设 `NRIndependentFGOutputFps=0`，接着只把该值切到 90。旧版 DEV 若无此设置会报告缺失。选择低于本次 4× 自然吞吐的上限，保持原测试场景、双 Pass、Medium、HDR 和同步设置。已有两个约 4.4 秒像素臂的 ETL 用时约 10.5 秒，脚本另留 12 秒停采及收尾余量。只采本对时可为已进档的 capture hold 预留约 30–40 秒，首次实测仍沿用已验证的时段预算。

用同一 ETL 做逐相归约。用 `vfg-cap-stage.json` 的 `baseline_start_qpc` 在 `vfg-stages.json` 中定位 4×／0 对照臂，再用限帧回执自身的起止 QPC 定位限帧臂。限帧像素样本在 `capture-review/vfg-4-cap-<FPS>/`。`output_fps_setting_held` 记录保存设置读回，`same_presenter_generation` 检查两臂首尾的呈现代。另用 ETL 核对实际物理链、接纳与实显，用运行回执归因于主动限帧等待或容量返忙。

同一局比较多个倍率时，传入 `"multipliers": [2, 3], "cap_fps_by_multiplier": {"2": [116, 70], "3": [130, 110]}`。每档先采 0 上限，再依次采该档指定的上限。`vfg-cap-stages.json` 保留所有有限档的时间窗、实际读回和对应同倍率 0 上限起点。
若已有同场 ETL 大小可作依据，可用 `trace_limit_mib` 单独设置本次跟踪文件的大小上限（MiB）。回执记录实际申请值。准备磁盘空间时应分别计入游戏原件备份、ETL 和选用的转镜原始图像。按原 ETL 的丢失计数和采集起止核验各次结果。

跟踪启动前，`vfg-trace-intent.json` 记录进程、会话和 ETL 路径。每次停止前都要重新核对游戏身份、唯一会话名、查询返回的根目录及完整 ETL 路径。若 `logman query` 返回 `0x80071068`，在原有四次查询额度内复查，核实会话前不停止跟踪。若 `logman stop` 返回 `0x80071068` 或返回成功后仍查到同一会话，单次收尾最多再试两次。仅查询返回 `0x80300002`（会话已不存在）后写入 `vfg-trace-closed.json`，其中 `stop_codes` 保存各次停止返回码。采集脚本退出时若缺少对应的关闭回执，父级按同一规则复核和收尾。仍无法确认时，`guard-complete.json` 的 `collectors_stopped` 为 `false`，保留备份并核对 `trace_stop_error` 和 `vfg-etw-*.log`。

启用像素采样时，采集器在既有采样时间内先留转镜前画面。每个方向的第一笔输入与后续同方向输入间隔 450 ms，供首响应归因。`vfg-stages.json` 的 `missing_pre_turn_frame` 表示本段仍保留转镜输入和 ETL，像素样本缺少可用于首响应对照的转镜前画面。

空间取样对照用同一 DEV 接口提交 `set NRLookUpsample 2`（经典）和 `set NRFoveatedEnabled true|false`。
`set NRFoveatedCenterSize 150` 可单独调大中心宽高（默认 100）；`NRFoveatedCenterX`、`NRFoveatedCenterY` 分别从画面左、上边缘计量（默认 56／43），`NRFoveatedTransitionWidth` 是过渡宽度占画面轴长的百分比（默认 11），三者按实际能放下的范围校验。`NRFoveatedOuterDensity` 为独立的相对外围密度（默认 100）。保持 `NRResolutionScale` 不变即可对照同一全局档。
修改回执会返回相应的设置值。用 `status --spatial` 在现有状态响应中读取空间细节；`state.stages[].completion` 中的
`current` 为真才有已完成证据；`passes[]` 的 `global_work_size`（全局档尺寸）和 `width/height`（实际模型尺寸）独立，
`spatial_layout=center` 表示中心优先，`regular` 表示未请求空间取样，`path/guides/resource/size/retry` 表示对应回退。
同一已完成记录带原始时间戳时才给 `gpu_total_us`，否则为 `null`；它是 NR 整链 GPU 时间，不是屏幕帧时间。

候选需要同版本 temporal companion 时，见同一冻结目录的 `NR-Nexus/nexus-temporal.dll`。验收 manifest 可选 `candidate_temporal_companion.sha256`（该文件的 SHA-256）；只允许 `-RestoreInstallation` 且原位置已有该文件。原文件先备份到 D，哈希相同则直接复用。部署和退出恢复各自持有独占文件句柄完成原件核验、写入和哈希校验；部署断写时先还原，外部同期变化则保留当前文件和 D 备份。日志收集失败仍会做恢复，并在回执标记失败。未提供此项时沿用已安装版本。

在线更新使用 `Client.online_update(action, ...)` 或 `tools/dev_control.py ... online-update <action> [JSON值]`。`status` 读取更新快照，`check`、`download`、`choose_directory`、`open_directory`、`open_release` 调用玩家面板相同的正式业务入口；`auto_check` 接受布尔 `enabled`，`download_directory` 接受绝对目录 `directory`。命令请求受理与检查／下载完成分开查看，使用 `update.busy`、`check_state`、`download_state`、错误和 `completed_path` 跟踪结果。它不受 NR 开关或画质事务限制，设置由独立帧回调保存到 `[RenoDX.DLSS5.Update]`；DEV 只提供脚本通道，普通构建共用更新功能。

Mafia 单 Pass Upscaled 的恢复诊断使用独立请求 `inline-restore-roi <绝对目录>`，协议操作为 `inline_restore_roi`，字段为 `output_directory`。它只布防一次求值，不提交画质设置或切换接入点。目标目录须为 D 盘本项目 `tmp/mafia-same-frame-roi/<capture_id>/` 下尚未创建的批次目录，`capture_id` 使用英文字母、数字、连字符或下划线，最长 96 个字符。请求接受时冻结目录；目录无效或写盘失败会报告失败，不使用游戏截图目录。

这条诊断的状态、API、取样插点和热路径判断全部受 `NR_NEXUS_DEV_CONTROL` 编译条件保护。普通发布构建关闭该选项，保留原有结构、函数签名和调用路径；开发构建才包含采集能力。认领一次合格求值后新增四次 `CopyTextureRegion` 和八次复制前后的资源状态转换，净原码为 175,392 字节；READBACK 还包含行填充与堆分配对齐。它复用已有求值、提交与完成证明，不新增模型调用或渲染线程等待。实机 GPU 拷贝耗时及帧时影响尚未测量。

```powershell
# 仅在另行授权并核实 PID／创建时间的实机窗口中执行。
$taskRoiDirectory = [IO.Path]::GetFullPath((Join-Path $PWD 'tmp/mafia-same-frame-roi/indoor-001'))
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 `
    inline-restore-roi $taskRoiDirectory
& $pythonPath -B ./tools/dev_control.py --pid 42 --process-created 123 status
```

保持原室内机位、K 请求、HDR Proxy 和 NR On；采集合同固定为 3840×2160、legacy codec 2、RGBA16 UNORM、单 Pass Upscaled。三张颜色面 `original`／`post_resolve`／`post_restore` 的 ROI 为 `[1936,2088)×[1106,1154)`；`restore_blocks` 为块坐标 `[60,66)×[34,37)` 的真实 RGBA32F 统计。四份同名 `.raw` 共 175,392 字节，均为小端紧密行；`capture.meta.txt` 记录同次求值序号、recording、实际恢复参数与提交完成凭据。请求接收与最终落盘分开查看：用 `status` 中的 `state.inline_restore_roi` 跟踪结果，最终核对 `written`、侧车 `capture_valid=1`、四面齐全及 GPU 完成、输出写回、桥接回拷记录。失败或缺面不从下一帧补齐；连接结果不明时仍只查询原请求回执，不重复布防。请求设有 30 秒期限，并沿用已有提交完成检查的有界失败处理。

后续分析先确认目标轮廓确实位于 `post_restore`，再用实际块统计按恢复 Shader 插值，比较恢复前后 RGB 扣减和跨门槛位置。当前诊断入口不改变恢复算法；只有同帧数据满足判据才能归因。该入口不新增 NR 开关、双 Pass 或 Present 对照要求。

开发状态还包含输出 FPS 的来源、有效窗口、generation、FPS／MAD 及请求／观测倍率；无效或过期测量为 null。
`adaptive_caches` 分开报告物理槽、逻辑尺寸、Feature 的 Create 容量与就绪状态。Python 客户端的
`adaptive_feature_experiment(0|1|2|3)` 专用于默认关闭的容量实验，不是 INI 设置：分别请求关闭、已有容量复用、
三槽上限容量、上限容量按需准备。模式 3 只准备控制器当前请求的候选；首次请求的冷 Create 仍在前台。
请求只在 NR OFF、真实资源已释放且配置空闲时接受；实验取证应临时使用现有
`NRDisableRelease=1` 和 `NRWorksetFreePolicy=0`，结束恢复原值。DEV 的 `set NRDisableRelease 1` 复用正式配置校验和保存路径；策略接受后仍须等待 `disabled_resources_released=true`，接口不制造资源释放证明。模式请求不等于实际准入，仍须检查槽、容量和 GPU 完成。

Bridge 两档接入使用独立的 DEV 请求：`Client.bridge_adaptive_experiment(True|False)`，
协议为 `{"id":"bridge-enable-1","op":"bridge_adaptive_experiment","enabled":true}`。
开启和关闭都要求 NR OFF、资源已释放、配置空闲；它不写 INI，也不替用户改动其他设置。
`state.experiments.bridge_adaptive_experiment` 与 `identity.experiments` 返回请求开关，
`bridge_adaptive_evidence=requested_enabled_not_activation` 标明尚不能据此判断执行。
实际每源仍只接纳两档全预备、Upscaled 单 Pass、可信 FG Off、x2 Off 和有效来源代际；
接口不会制造 FG Off 或 snippet 初始化成功。关闭流程先沿现有 NR OFF 收尾，待释放凭据成立后请求 false；
释放未完成时保持原请求状态。该通道仅编入 `NR_NEXUS_DEV_CONTROL` 开发候选，普通 Publishing 不含入口，
不是玩家兼容开关；`status`／原 ID 回执查询及同一 deadline 的规则与其他开发请求相同。

内部两档 x2 接线复用 `Client.edit_reuse_adaptive_experiment(True|False)`，协议为
`{"id":"edit-reuse-enable-1","op":"edit_reuse_adaptive_experiment","enabled":true}`。
它沿用上述双向 OFF／释放／配置空闲门禁，仅改变 DEV 实验请求；启动配置 `NREditReuse`、默认值和生产准入不变。
该组合仍限原生 D3D12 Upscaled、FG Off、单 Pass／单输出和两个完整预备档。
`state.edit_reuse` 返回请求开关和进程级刷新／复用／回退计数；`adaptive_caches` 中的 `source_frame`、`trial`、
`sampling` 分别反映源序号、试档状态和已完成采样。统计有效时 `median_us`／`mad_us` 是每源完整 NR 链成本，
x2 先平均相邻两源再统计；未满窗口或过期时为 null。请求、计数、已完成成本和实际档位须分别判断。
输出 FPS 沿用真实 `Present cadence estimate` 或 `XeFG SDK output estimate`，两者均不报告显示器扫描完成。

固定100% Upscaled与FG On的DEV实验使用`Client.edit_reuse_fg_experiment(True|False)`，协议为
`{"id":"edit-fg-1","op":"edit_reuse_fg_experiment","enabled":true}`，同样要求NR OFF、资源已释放及配置空闲。
它默认关闭，不写INI；仅在真实SR成功后的单Pass路径接纳已观察的FG On环境，保持原尺寸、颜色、运动、历史及提交保护。
`state.edit_reuse.fg_environment`的provider为1（native DLSS FG）、2（XeFG）或0（未观察），context／generation用于缓存切换失效，
不是源到FG的像素交接证明。`state.edit_reuse.sources`按source／pass报告源序号、尺寸、锚点代次及复用状态，
明确属于录制状态；须与GPU完成、实际FG输出及同帧作用证据分别核验。原XeFG单Backbuffer Present路径与Off两档实验保持各自准入。

从关闭切换到开启该DEV实验时，会同时准备一次`state.edit_reuse.fg_observation`有界观察；相同请求或重复开启不重置它。
采集稳态时可调用 `Client.fg_execution_observation("arm")`，在 NR 运行中重新准备独立的观察代次。该操作只重置诊断快照。
`stop` 封存当前观察，`status` 读取同一快照。若含缓存回执的状态超过管道限制，`events_in_status_without_receipt=true` 表示完整事件可从无回执的状态查询读取。
独立观察从下一次实际成功的 SR 开始，最多覆盖四次成功 SR、64 个事件。它将 `source_success` 与录制了 NR 写回的 `sr_copyback_recorded` 分开记录。Present 路径也能从成功 SR 开始。
旧实验的观察从首个合格 SR 写回开始，保留原来的四源帧窗口。停止后可读取已封存的快照。
记录区分SR写回、native FG调用与返回、XeFG实际转发Tag及Proxy Present；返回事件用`call_id`关联本轮入口。
`xefg_constants` 按原 SDK context、epoch 和 Present ID 记录实传 `frame_time_ms` 及返回码，保留零值及失败调用。
`sr_queue_submission` 按 list ID 和录制代次匹配已观察的 SR 写回，记录原生队列和列表接口、批次位置、reservation index、首笔标志及该批 Signal 的 fence、value 和结果。
该事件的 `execute_entry_ns` 和 `execute_return_ns` 围绕 CPU 调用 `ExecuteOrdered`。当 `forward_calls` 大于 1 时，同一段覆盖多个真实转发调用。Signal 结果用于定位提交，GPU 退休另取队列证据。
`api_return_ns`采样在实际调用返回后，`observed_ns`是随后记录事件的时刻。native的`environment_generation`仅是已观察的FG环境修订代次。
资源的规范身份或录制身份不可用时明确标记，未读到的FrameID为`null`；可读FrameID只表示SDK参数读取成功，尚未证明它与SR序号对应。
native颜色记录包含Backbuffer、HUDLess、UI及UIAlpha的身份。XeFG区域声明和无有效列表契约的Tag不会被当作可解引用的命令列表。
录制的 `reshade_base` 仅在宿主成功解包已知 ReShade 代理时出现在状态中，值为原生命令列表接口地址。资源规范身份另用 IUnknown，Streamline 接口面保持独立。
这些CPU观察不包含GPU完成或像素交接结论，首个SR帧之前的Tag前缀也未覆盖。源／FG环境代次变化会停止观察；缺少返回或未读到颜色角色时保留缺口，不根据临近时刻关联来源。
离线关联使用 `python tools/game-test/fg_timing.py --trace trace.json --observation observation.json --output timing.json`。
`observation.json` 保存 `Client.fg_execution_observation('status')` 的完整 JSON 回执，包含 `state.pid` 和 `state.edit_reuse.fg_observation`。工具核对进程身份后关联提交；溢出、缺字段和无法唯一关联的结果保留为未知。SDK 区间末次启用状态与完整区间的状态覆盖分别记录，缺状态样本时不估算整窗 SDK 帧率或倍率。
`NRGpuTimers=1` 的 DEV 版在 `NRNexusXeFGGpu` 提供者启用时记录 `Dx11NrBridgeGpuStages`。该事件来自已完成的单次命令列表读回，保存同帧来源、桥返回围栏及值、GPU 时钟校准，以及整个 NR 链和各遍 Evaluate 的原始时戳。用 `SourceGeneration / SourceSequence` 关联同窗 `Dx11ApplicationPresent`，用桥返回围栏值和实际等待对象核对 DXGI 侧。Evaluate 区间含驱动调度和该遍标记之间的工作，实际颜色写回与扫描另取凭据。

核对 DX11 Present NR 共享纹理时，用 `build-filtered-reader.ps1` 构建读取器，执行 `read-vfg-etl.exe <etl> <pid> <新建的输出.xml>`。普通 HDR 路径在提交 DX11 回写后发出 `StandaloneXeFGNrCopy11`，其中 `DirectHdrCommit` 表示最后一次编码直接写入桥的共享输出。结合 `Completed`、`OutputReady`、`PassMask` 核对，并在原始 ETL 中按桥返回围栏关联 GPU 时戳。视频处理路径在 `Dx11ApplicationPresent` 中用 `SharedVideoOutput` 标记视频处理直接写入当前帧槽的共享纹理，用 `SharedVideoHandoff` 标记后续特效写回该槽后直接交给消费者。需要再复制到物理窗口时，只有前者为真。事件反映录制及交接方式，GPU 完成和实际显示仍分别检查。

在 `StandaloneVfgDx12Work` 中，`WorkerBeginQpc` 到 `InputReadyQpc` 表示工作线程开始到观察到输入围栏完成，包含等待、唤醒与通知开销。`InputReadyQpc` 到 `BoundAtQpc` 为输入绑定区间。零值表示未观测到。按源帧去重，避免对多次插帧或与其他线程重叠的区间重复计时。

`NRGpuTimers=1` 也发布 DX12 独立 XeFG 的 `Dx12NrPresentGpuStages`。用 `SourceGeneration / SourceSequence` 关联 `StandaloneXeFGDx12NrWrite.Epoch / Sequence`；GPU Begin/End 及 `TotalUs / EvaluateUs / EvaluationMask` 来自同一已完成的 NR 列表。GPU 时钟跨度含期间调度，并非所有 kernel 的独占 GPU 时间。

如果专门调查原游戏 Reflex API，可在未接管 Reflex 时（包括保留游戏原生补帧且 Nexus 选择自身输入的对照）同时开启 DEV 提供者 `NRNexusXeFGGpu` 和 `NRNexusGameReflexObservationControl`（`{170EC09D-DE31-4F42-85F1-8B8579381706}`，级别 5）后观察 `slReflexSleep`。`NativeFgReflexObservationAttached` 记录实际钩子安装数和时间；安装前的调用不可观察。用 `NativeFgReflexGameSleep.FrameToken` 关联游戏标记；仅出现 `OriginalSleepBeginQpc / OriginalSleepEndQpc` 的记录才代表本次直接透传，返回结果及 CPU 调用耗时与物理基础帧扫描分别计算。`NativeFgReflexGameOptions` 只记录观察后实际经过的设置。 对实际 pre-FG 链另有最多两次 `NativeFgReflexDriverSleepStatus`，从同一游戏命令列表的 D3D12 设备只读当前 NVAPI sleep 状态；只在 `NvapiResult=0` 时解释返回字段，与游戏 Ping8 和实际扫描各自独立。既有低延迟转接行为保持原流向。被动观察会使 Sleep 与 SetOptions 竞争同一把锁；常规 GPU/出屏性能采集不要开启这个观察提供者。专门对照请分别重启两臂，避免同一已安装 detour 的进程混用。

排查启动期的 `DXGI_ERROR_INVALID_CALL` 时，从首次 Present 前开启同一提供者。对同一 `Receiver`，用 `StandaloneXeFGRelayStatus` 的 `Generation / Attempt` 关联 `Dx11ApplicationPresent`，用 `Epoch / Sequence / PresentId` 关联导引和 Intel 回执。若出现 `StandaloneXeFGRelaySourceRejected`，对照同名的 `Previous` 字段核对倒序、重复或切换时钟。新前端按缓冲代次和应用尝试号核序，旧前端两项均为零时仍按逻辑源号核序。此事件只覆盖应用源顺序检查。

在 DEV 版采集同一提供者的 `StandaloneXeFG*` 事件时，按同进程、同窗口、`Epoch / Sequence` 和非零 `SrCapture` 关联本次 SR 的运动与深度。用 `NrEvaluate` 的 `Accepted / NativeMotion / NativeDepth` 和 `BoundMotion / BoundDepth` 核对各遍 NGX 调用的实际绑定。DX11 另核 `NrCopy11` 的 `TwinMotion / TwinDepth`、`BridgeFence / BridgeValue`、`ApplicationColor` 和桥 GPU 完成记录。DX12 用 `Dx12Source` 的 `SrCapture`、`SnapshotMotion / SnapshotDepth` 对照私有快照与实际 NR 绑定。`SrQueue / PresentQueue` 不同须核对 `GameWaited`（游戏已有 Signal / Wait）与 `PrivateOrdered`（消费前私有快照已完成或已安排队列同步）。`OrderedAssociation` 表示同窗有序关联。`SrOutput` 与 `FinalCopySource` 不同还要看 `SrReadTransition`，它只证明读状态转换，不能判定后处理的逐像素来源。用 `GuideSource` 的 `SrMotion / SrDepth` 追溯原始输入，并用 `ColorVersion`、`InputMotion / InputDepth` 和导引围栏与 `GuideAccepted` 对齐。后者记录 Intel 接纳的资源、运动比例、有效尺寸、抖动、深度方向和重置。前者的 `NativeOnly=1` 表示使用原生专用适配器，`EstimationAllowedSources` 为该上下文重置后允许估算的源累计数，不能换算成估算调用次数。`CameraDecision` 中仅在 `CameraValid` 时解读 `CameraDomain`，0 为场景相机，1 为原生 SR 输入配近似相机，2 为估算输入配虚拟相机。`ReadStage / FitCode` 保留相机读取结果。按 `PresentId` 继续核对 Intel 回执和实际显示事件，资源接纳本身不计上屏。

启用游戏原生补帧输入时，用同一 DEV 提供者在应用 Present 观察 `NativeFgGuideInput`（已选输入、最近一次 Streamline 模式请求／转发、当前实际前端）、`NativeFgGuidePacket`（交付前的同帧资源与参数；无 token 用 UINT64_MAX）、`NativeFgGuideSubmit`（本帧是否重置、读取提交与各自预热完成情况）及 `NativeFgGuideDelivery`（已提交的 M/D 和读取栅栏）。以 `Frontend / Epoch / Sequence` 关联后续 `StandaloneXeFGNrEvaluate` 和 `StandaloneXeFGDx12Source`，再核对插帧与实际扫描。仅有输入请求或抓取事件不计交付。FFX 路径的 `NativeFgFfxConfigure` 记录游戏意图、转发与实际返回，`NativeFgFfxPrepare` 和 `NativeFgFfxState` 对照 API 实例、帧 ID、资源声明、列表追踪及创建上限。旧 FSR 3.0 的 `NativeFgFsr30State` 对照实际 DX12 后端、创建／接管的上下文、开关与同帧 Upscale 已交付资源。游戏原生 XeSS-FG 入口的 `NativeFgXeState` 记录开关请求与转发、SDK 返回、原生资源标记、常量及 Present ID 回调累计值。`StandaloneXeFGIngressPrepare` 对照提交时的补帧资格、基础帧与可选层格式、无 HUD 和 UI 实际来源。`NativeFgNrAdmission` 记录游戏原生 DLSS-G 的 Present NR 首个准入或拒绝结果、显示输出归属和已记录 Pass，无需打开改变处理路径的实验选项。ETW 同线程的 NativeFgNrInputFrame 区分 NGX 和 SDK 观察到的帧标识，NativeFgTagConflict 列出冲突项的有效性和各实际资源匹配。ReShade 日志的 `XeFG input bind / receiver / destroy` 关联游戏上下文及其交换链交接与销毁返回。`NativeFgExplicitQueues` 记录最近一次 DXGI ResizeBuffers1 的队列、节点和返回码，`NativeFgPresentOwner` 用于对照该窗口当前背缓注册、源帧序号、独占送显资格和有效 Present。

`Dx12ApplicationPresent` 用同一计时提供者记录各 DX12 独立前端的游戏 Present。以 `SourceEpoch/SourceSequence` 关联输出，`SlotBeginQpc→SlotReadyQpc` 包含颜色和 GUI 槽位的读者等待，`ClosedColorQpc→GuideResolvedQpc` 是应用源帧处理回调，`GuideResolvedQpc→OwnerEnterQpc` 是输出后端准备；`OwnerEnterQpc→OwnerReturnQpc` 则是后端 Present 调用。重试复用旧输入时准备字段为零。

同一提供者的 `StandaloneXeFGDx12GuideDecision` 在每个应用源首次由独立 FG 或 Present NR 查询 DX12 导引时记录一次。按 `Frontend / Epoch / Sequence` 关联后续交付。非零 `SrCapture` 是实际选中的捕获；拒绝时 `Candidate` 仅指同设备最新捕获，`Reason` 给出该候选首个缺失条件。先比较 `WindowEvaluations / WindowCaptures` 和 `SrHandle / SrGeneration / SrSequence`，再检查 `ReaderForwarded / ObservedSignals / GameWaited`、`SrReadTransition`、`BufferWrites / SubmittedWrites`、`FullCopy / OrderedCapture`。时间字段 `WindowBeginNs / WindowEndNs / LastSrNs / CapturedNs / ReaderSubmittedNs` 使用进程单调时钟，零为未观察到，提交时间取自 CPU 获得私有读票时。此事件发生在实际消费之前，继续用 `NrEvaluate / Dx12Source / GuideAccepted` 核对绑定与接纳。

如需核对实际交给 Intel 的运动和深度，在 DEV 测试中同时以 5 级启用 `NRNexusXeFGGpu` 和 `NRNexusXeFGGuideSampleControl`（`{01A278D6-0A16-7368-AC90-395E0C450105}`）。后者只控制采样。对零偏移、同尺寸 3840×2160 的原生输入，前者在标记命令的围栏完成后发出 `StandaloneXeFGGuidePixels`。以 `Epoch / Sequence / ColorVersion / Context / PresentId` 以及资源和围栏与 `GuideAccepted` 匹配。`Pixels` 依次是从 (1376,1096) 起 64×16 的归一化运动、标记运动和标记深度，分别用小端 FP16 双通道、双通道、单通道紧密排列。运动乘 `ScaleX / ScaleY` 后与相邻底帧的反向位移对照。没有样本时先检查格式、范围和采集窗口。此开关与估算路径已有的 `NR_NEXUS_DEV_XEFG_GUIDE_SAMPLES=1` 和 `OnlyNowGuidePixels` 相互独立。

`Association=direct` 表示同一资源或直接复制，`ordered_postprocess` 表示游戏对 SR 输出有读取记录且后处理按序提交。
DX12 在直达或明确复制关系不可用时会自动匹配主视图，不需要单视图设置。结合同一来源的资源代、提交和队列顺序及异步画面样本，近期仍匹配的样本可短时复用。
跨队列关联核对 `SrBatchEnd < MatchedSignal < CopyBatchBegin`、`GameWaited=1`、`OrderedCapture=SrCapture` 和 `Dx12Source.CrossQueueScene`。同队列且无整图复制时，核对 `BufferGeneration`、`ApplicationAttempt`、`ReaderForwarded` 和历史命名的 `Dx12Source.SingleViewSameQueue`。
场景关联与实际读写分列。判断图像来源时，另用受控的 SR 输出图案与成像结果。

`ReaderReused=1` 表示本次读票沿用已退役捕获槽的分配器、拷贝列表及私有纹理。该值只统计存储复用，本次提交仍须核对独立的 `ReaderForwarded` 和捕获序号。

若 `Reason=missing_sr_read_transition`，对照 `SrReturnedState`（交还游戏的 DX12 状态）、`WatchedNative / WatchedAlias`（原生地址与调用方地址）、`GameReadResource`（应用读取所用的资源接口地址）和 `GameStateBefore / GameStateAfter / GameBarrierFlags`。后面三项在普通转换时为 D3D12 状态和标志，在增强转换时将 UAV 前态换算为普通状态，后态为原始 AccessAfter，`UINT_MAX` 表示未观察到或不适用。SDK 自身恢复和单独的 split BEGIN 均不计入游戏读取。

`GameReadKind` 的 0 至 3 依次表示未观察到、普通转换、增强转换和游戏整图读取复制。`GameReadRecordedEarly` 表示工作线程提前录制读取，`GameReadOrdered` 才确认它按序提交。若为 `unordered_sr_read`，对照 `SrList / GameReadList / GameCopyList` 及两队同步，检查读取是否在 SR 之后且在最终复制之前提交。同一录制内多次从不同来源整图覆盖后备缓冲时，非直接关联以 `conflicting_copies` 拒绝。

游戏原生 Streamline 所有者上的自有 XeSS 录制，使用 DEV 的同一个 5 级 `NRNexusXeFGGpu` 提供者读取 `GameNativeXeFgPhaseCpu`。在同一个 SDK 工作线程内按实际 QPC 次序，将 `Phase / Count` 的记录与原始 NVIDIA PCL 的 Present 区间匹配；`List / Recording` 区分复用的命令列表。阶段字段依次为源几何校验、源槽取得、拷贝前登记、M/D/场景拷贝、HUD 拷贝、GPU 依赖、Intel CPU 录制及 HUD CPU 合成，零代表未执行。`BeginCycles / SnapshotCycles` 是本线程实际 CPU 周期，按原始计数比较，不当作 QPC 时长。`DescribeTicks / TrackTicks / BarrierTicks / CopyCallTicks` 是源快照各段合计的 QPC ticks，依次为纹理描述与按需分配、提交登记、状态屏障调用、实际 `CopyTextureRegion` API 返回耗时；并非拷贝已由 GPU 完成。这里的 `Generated` 只记录该相位命令已录制，GPU 提交/完成与真实扫描须另对同源凭据。

同一提供者的 `GameNativeXeFgPhaseGpu` 每四个有效源采样一次。事件仅在原游戏命令录制已退役并取到真实队列时发布，以 `Frame / Phase` 对应 Nexus 记录的同一 Intel 生成源，游戏无需提供 SDK Frame ID；`Begin → Snapshots → Model → Hud → Tail` 是实际队列 GPU 时间戳，`CopiedReal` 标注本相是否额外写回基础画面。

开启 DEV 的 `NRGpuTimers=1` 与同一 ETW 提供者时，`NativePreFgNrGpuStages` 记录游戏原生 FG 第 1 相借用命令列表上的已完成 NR 链。以 `List / Recording` 对齐 `GameNativeXeFgPhaseCpu`，再用同一队列的校准时间对照首相 GPU 时间戳。仅带实际 Evaluate 位的 `EvaluateUs` 有效；该耗时包含 GPU 调度，并非 NVIDIA 内部 kernel 独占时间。

在 DEV 版使用同一 `NRNexusXeFGGpu` 提供者可采集 `StandaloneVfgDx12Present`。按进程、线程、`PhysicalSwapChain`、`WindowGeneration` 和提交 QPC 区间关联同次 DXGI Present，再使用该物理链的显示事件确认实际翻转。`SourceEpoch / SourceSequence` 标识右端基础帧，`ReferenceSequence` 标识生成图的左端，`Phase=0` 表示基础帧，生成图的目标相位是 `Phase / Multiplier`。`ImageReadyQpc` 记录生成图已可读的时点，`CopyFence / CopyFenceValue` 用于关联背缓复制退休。`OnlinePixelWitnessAvailable=false` 表示该构建没有实时像素见证，缺字段保留为未知。像素见证缺失时仍可用唯一的 DXGI 与显示事件分别核对接纳和实显。判断图像内容须另有同图像素，缺显示事件则实显状态未知。

在同一 DEV 会话中，`StandaloneVfgDynamicGroup` 记录每个动态源组真正承诺的倍率、请求代、真实物理成功掩码和驱动排帧掩码；`BasePresentOrdinal` 为末 B 的实际提交号（零为缺少可归属序号，是否接纳看掩码与返回）。`Preparation`、`RefusedModes` 与 `BaseResult` 用于区别暖机、拒绝和仅基础帧。`StandaloneVfgDynamicWindow` 记录已结的两段同工况统计，`AcceptedFps`、基础帧龄和间隔均以唯一物理接纳为代理；实扫仍从同窗 Present ordinal 关联显示事件。普通构建不需要打开采集。

XeFG Auto 使用同一 `NRNexusXeFGGpu` 提供者的 `StandaloneXeFGDynamicGroup`。用同进程、`Owner / SourceEpoch / SourceSequence / PresentId` 识别本源和冻结的 `Intent / Committed`。掩码第零位是 B，第 1 位开始为实际 I；`CompleteRange=false` 表示尚无完整归属，不能把缺槽当漏帧。逐相 QPC 数组的零表示未观测；与已有 `StandaloneXeFGRelayPresent`／`StandaloneXeFGOutputPresent` 的实际原窗和调用 QPC 关联，再核同次显示事件。由 Intel SDK 报的提交数继续读取 `StandaloneXeFGRelayStatus`，不是该掩码。F11 的当前倍率和排帧方以同源真实提交为依据，与可见扫描分列。

`NexusLimit` 是本源使用的现有限额，`DriverProfileHint` 是只读线索，`ExternalLimit` 才是从独立原生返回确认的外限。软件 gate 已装或实际软件计时不表示驱动外限存在。`GoalSource` 区分手填软目标、已确认外限、现有 Nexus 限额和刷新参考。`Decision / NextIntent / NextDesired` 记录这个源被处理后真正发出的变更或闭窗决策；旧意图晚到仍保原身份。普通构建和决策不依赖该事件。

同一 DEV 提供者还可核对 XeSS-FG 的两项可选能力。按相同进程、窗口、源代次和序列关联。

- `StandaloneXeFGTensor` 的 `Launches` 和 `SubmittedLaunches` 分别在命令列表正常关闭、底层队列接收返回后累计。按同一上下文计算增量，遇到重建须分段。结合 `Fallbacks`、真实围栏和输出像素判断，提交数不能替代 GPU 完成时间。
- `StandaloneXeFGOutputPresent.IngressBase` 为真时，2× 的 I 已进入快照，完整组已确认，实际基础帧使用同源入站颜色。`HandoffQpc` 取这次 I 的回调，`Sequence` 仍为组尾 B 的序号。用 Intel `ProxyPresent` 和 `DxgiPresent` 的 `PresentMonFrameId` 独立核对迟到的 B，不能再把它计作一次物理送显。
- Streamline 的 `StandaloneXeFGOutputPresent.PresentEnterQpc / PresentReturnQpc` 包含会话提交和输入退役。要测 NVIDIA 代理本次真实调用，使用 `StandaloneXeFGStreamline.ProxyPresentBeginQpc / ProxyPresentEndQpc`。没有实际调用时两值均为零。
- `StandaloneXeFGSdkPaceSpan` 在 DEV 版的已验证 Intel 运行库接入中记录未安装独立驱动控制器时，Intel 内部排帧调用自身的 `BeginQpc / EndQpc`。按生产线程与生成相位关联虚拟接收者的回调，区分 SDK 的同步等待、快照准备和 Streamline 的物理送显。此事件不修改排帧，不记录玩家输入。
- `StandaloneXeFGStagedSourceUnavailable` 记录暂缓接收下一源的原因。按 `Output` 对齐已有快照／输出事件，用 `Confirmed / Enqueued / Submitted` 区分 SDK 回调未齐与已入队；`Pending` 是仍在软件输出队列或送显调用中的图像数。它不表示物理画面已上屏。
- DEV 的 `PresentColourBypass.Reason` 区分普通 Present 未执行 NR 的原因，例如缺少 SDK 交接、写入权撤回或本帧由原生补帧处理。配合同线程基础帧事件判断。退出时在 ReShade.log 的 `Streamline output close` 核对私有 SL 关闭前是否仍有 NR 工作待退役，游戏持有 DLSS 时同时核对最后一次释放；`Streamline output creation failed at` 给出私有 SL 失败阶段、SL 返回值及 HRESULT。
- `StandaloneXeFGStreamline.Reported` 是相邻两次 SL 状态查询间的报告数，包含基础帧。`Confirmed` 要求代理 Present 成功、SL 状态和数量匹配，且同组相位全部由提供方记录。重置前后该报告数可能与同一令牌下的实际调用次数不同。逐组核对时，按 `Token` 关联 NVIDIA 标记和同线程的底层 DXGI Present，再按目标窗口与提交序号确认实际翻转。
- `NativeDLSSG=1` 表示 NGX 原生求值。`NativeDLSSG=0` 时，`ColorOnly=1` 表示 VFG 颜色输入，`ColorOnly=0` 表示 XeFG 路径。VFG 的 `PackedOutput=1` 表示直接从输出缓冲区读取。游戏已启用 Reflex 且私有 SL 负责等待时，`NativeFgOutputReflex` 登记让出等待的游戏帧，实际等待见同段的私有 SL 区间。DEV 版在 ReShade.log 中以 `Streamline output:` 记录私有输出 SDK 启动和运行信息，普通消息及警告/错误各限前 128 条。用 `RecordedMask / Evaluations / Rejected / Incomplete` 检查提供方。Auto 的 `StreamlinePresented` 单独记录这组报告数，不填造逐相 DXGI 时间。`EarlyReflex` 标记提前开始的 Reflex 区间。`SleepBeginQpc / SleepEndQpc` 记录同一令牌的 Reflex 等待区间，`SubmitStartQpc` 记录渲染提交标记时刻。只比较有效非零值，按 QPC 频率换算。这些事件无法给出游戏采样时刻或端到端延迟。系统侧送显分析另核对实际翻转及驱动延时。

原窗备图的同一 DEV 提供者还记录 `StandaloneVfgOutputPrepare`（开始选择、取得背缓和录制槽、探针自身、录制颜色/GUI、Close、Execute、信号返回的 CPU QPC），以及实际尝试 Present 的 `StandaloneVfgOutputChoice`。提前备图时这两次选择可不同。`FrameGpuStages` 的 `StageGroup=4` 是 VFG 原窗输出列表：同一进程、源代/序号、已认证的复制围栏及值匹配后，`(Gpu1−Gpu0)/Frequency` 为色彩复制/解包，`(Gpu2−Gpu1)/Frequency` 为后续 GUI 区间（须核 `HasGui`）。GPU 原始刻度通过该事件的 CPU/GPU 校准点换算；仅在槽复用且其围栏已完成时读数，不等待 GPU。缺样、无法匹配或回退围栏另记；CPU 的 Execute/Signal 返回、GPU 执行结束与实际翻转分别计量。

用 `SourceArrivalQpc` 和 `Preparation` 对齐源帧进入原窗与派发结果。`InputFence / InputFenceValue` 标识同组最终色输入，`ImageFence / ImageFenceValue` 标识生成图的 CUDA 信号，`ImageFenceCompletedAtPresent` 记录交图时观测到的完成值。`Phase=0` 的 `PhaseCloseQpc` 记结组时刻，`PhaseCloseReason` 区分真实帧接纳、真实帧失败、逐相处理完毕、期限已到、无可用时隙和输出失败。`PhaseDeadlineFromArrivalUs` 与 `PhaseTargetFromArrivalUs` 分别记录该组期限和最近所查相位的目标。

`ProductPlayoutPreferredAdvanceUs` 记录可读插帧利用前一基础帧的物理提交时间择时时，比原名义最早提交时刻提前的微秒数。正值随该次物理调用记录。实际换图提前量需再按相同画面的扫描时刻计算。旧轨迹的 `UsedRollingPlan` 继续按原字段解读。

`LastWaitPhase` 和 `LastPhaseWaitWakeQpc` 标记呈现线程最后一次相位等待返回。归约中的 `worker_phases` 以同进程、同代和同一输入围栏及值关联，保留 SDK 提交、输出可读、相位发布和退休 QPC，即使工作线程在 B 提交后才完成。历史记录若含端点检查时点，仍按原字段解读。时点为零或缺值表示该点未观察。GPU 输入完成仍用围栏观测或 GPU 事件核对。

`BasePreparedQpc` 标记真实帧复制提交完成的 CPU 观测时间。结合 `BaseTargetFromArrivalUs`、`BasePacingWaitUs`、物理调用与显示时间，可以区分备图成本、尾相等待和显示队列耗时。允许撕裂时，`PhaseFeedbackOrdinal` 或 `PreviousPhaseReportedOrdinal` 表示原交换链已报告显示的前驱 Present ID。`PreviousPhaseReportedQpc` 是 CPU 读到该回报的时间，`BaseFeedbackProbes` 记录检查次数。`DeferredForPredecessorMask` 和 `SkippedForPredecessorMask` 标记已知前驱仍排队时的后相延候及跳过。实际显示时间仍以同 ETL 匹配的显示记录为准。

`InputReadyAtCloseQpc` 记录工作线程此前看到输入围栏达标的时点，零值表示缺少该观察。比较 `InputFenceCompletedAtClose` 与本组 `InputFenceValue` 可判断结组时输入围栏是否已达标，`UINT64_MAX` 表示设备移除。相位掩码的第 `i` 位对应时相 `i`。`ConsideredPhaseMask` 和 `RemainingPhaseMaskAtClose` 记录检查过和结组时尚未处理完的相位，`SubmittedPhaseMaskAtClose` 与 `ReadyPhaseMaskAtClose` 分别记录 CUDA 已接纳提交和图已可读。只有历史端点比较路径提供 `DuplicatePhaseMaskAtClose`，缺值保留为未知。`AcceptedPhaseMask` 记录物理接纳，`BusyPhaseMask` 记录复制或 Present 返忙。先返忙再接纳时，两项可同时置位。`WorkerFinishedAtClose` 标明生成任务是否已结，`LatePacingUs` 记录超出名义窗口后未换来插帧的等待和 B 超过源周期的主动等待。用同次采集的显示事件定位漏显。

离线归约已封存的 x64 VFG ETL 时，可显式传入过滤读取器，避免将整份跟踪展开为 XML。从 D 盘仓库根用 PowerShell 7 执行。构建使用 MSVC 14.44／Windows SDK 26100，可执行文件保存在 `.local/game-test/`，构建临时文件留在本仓库 `tmp/` 并按测试生命周期收尾。

```powershell
./tools/game-test/build-filtered-reader.ps1
$reader = (Resolve-Path .local/game-test/read-vfg-etl.exe).Path
& $pythonPath -B tools/game-test/fg_timing.py --vfg-etl $etl --vfg-pid $gamePid `
    --vfg-receipt $captureReceipt --vfg-etl-reader $reader --output $summary
```

将 `$etl` 和 `$captureReceipt` 指向同一场的原件，`$gamePid` 使用回执 PID，`$summary` 指向 D 盘任务目录。需要关联显示事件时可加 `--presentmon $presentmonPath`，PresentMon 同样直接读原 ETL。过滤读取器保留真实会话头、目标 PID 的 VFG 事件与 DXGI Present 42／43、55／56 的原始 QPC。也可用 `read-vfg-etl.exe <etl> <pid> <新建的输出.xml>` 单独排查。读取或解码失败返回非零，输入 ETL 只读。

`--cadence cadence.json` 接收同一 PID 的分窗记录：`phases` 每项包含 `name`、`start.ns`、`end.ns` 和 `sdk_intervals` 原日志行；相邻成功 SR 的 GPU 成本另由 `--benchmark` 读取。配合 `--service present-service.json` 时，分窗文件还须保留 `service_export.name`（原始 `control-mask-<pid>-<stamp>-<capture>.json` 文件名）及 `service_export.sha256`，工具先核对来源与内容再统计私有服务。与分窗文件同目录的 `<name>-display.csv` 可提供 PresentMon 显示事件；工具按同一 PID 及各交换链分组，显示间隔只使用 Present 与重建 displayed 时间都落在同一 QPC 窗的事件；`displayed_events_outside_phase` 单列排除的跨阶段事件。显示事件不标识逐张生成帧或物理扫描。
开始计时前先核对目标阶段的实际 NR 接受计数持续增长；x2 窗还须有实际刷新和复用增量。设置已应用的窗口可能仍在等待运行时切换，只有 SR 旁路的样本不纳入该阶段的 NR 性能对照。跨阶段对照先停止并导出前一份 benchmark；每份最多 16 个阶段标记（含初始 `unmarked`），转镜与静止窗口分批保存。
原受保护 `run-fg-acceptance.ps1` 入口的 `-XeFgGpuCapture` 可配合单 Pass A、Upscaled／Present 和 `-CaptureScript` 采集同场对照；四个 GPU 诊断键由安装事务备份并恢复。已安装 XeFGUnlock 时，`-XeFgExtensionLogging` 只打开该扩展的日志，配置也纳入同一事务，保留原倍率和节奏设置。记录启用配置与实际分支回执时仍须分开判断。

专用输出验证构建同时定义`NR_NEXUS_DEV_CONTROL`与`NR_NEXUS_TEST_FG_OUTPUT_PROBE`时，
`state.edit_reuse.fg_output_probe`报告实际SDK诊断调用回执：XeFG按真实模块／context调用仅显示生成帧及生成帧标记，
native在游戏本次已知版本的On选项中加入官方生成帧显示标志，保留调用方对象和其他字段。
局部识别图案独立于SDK显示诊断，普通DEV构建通过`fg_output_marker`的`action=arm|stop|status`显式控制；开启实验本身不启动标记。
标记最多覆盖128个合格源帧及3秒，区分刷新／复用；支持完成写回后的RGBA16F scRGB和RGB10A2 HDR10/PQ，保留alpha、ROI外画面及原缓存锚点。
源或FG环境变化、时间／帧数到限和资源准备失败均停止本次标记；关闭实验也会停止。它使用工作集的实际提交与退休，正式构建不包含此入口。
此专用构建的`fg_observation.events`仅序列化前16项并报告`serialized_event_limit`，给SDK回执保留管道空间；完整事件数量仍单独记录。
原 DEV 操作可显式传 `mode=foveated`，只给当前原生 DLSS-G 游戏的本机超分后 FP16 空间单 Pass 写回加标记。标记对应 SR 基础帧序号，与下方真实 SDK 读回配对；空间回退时无标记。原有 x2 操作不变。
SDK成功和标记录制不等于屏幕像素确认，XeFG生成失败还可能显示应用帧。软件像素验证沿用
`tools/run-tests.ps1 -Suite fg-native -NativeCase nr-fg-output-marker -SoftwareOnly -UiPreview None`，使用当前生成的shader；不运行游戏或模型。

统一 DLSS SR 的 DEV 核验沿用 `tools/dev_control.py` 的 `Client`。用 `set` 可单独提交
`NRUnifiedDLSSSR`（布尔）、`NRDLSSSRPreset`（0 或 10–13）、`NRDLSSSRQuality`（0–7 的编辑对象）、`NRDLSSSRUnifiedRatio`（布尔）、`NRDLSSSRGlobalRatio` 或各档 `NRDLSSSRRatio…`。比例值为万分数，0 沿用游戏，3333–10000 可指定。
在写入回执的 `state.settings` 读回本项。`client.sr_output_marker()` 只读，返回上述保存值 `settings`、`sr` 的来源、创建编号、
创建参数、实际输入／输出尺寸和执行计数，`driver` 的进程级覆盖反馈，以及 `upscaled_nr` 的本阶段累计计数。
`sr.runtime.available` 为真时读取实际版本号 `major.minor.patch`。`evidence` 为 1、2、3 时分别来自 NGX 同步加载报告、回调所在映像、特性模块，0 缺失、4 冲突。
`size_queries` 按 DLSS、FSR、XeSS 分列，逐档原值、返回值、边界和作用范围见[离线工具说明](../offline/README.md)。游戏可缓存、遍历或忽略建议。核实 `sr.render_confirmed`，再比较相同场景中成功调用的 `sr.render_width/height` 与 `sr.output_width/height`。
`ffx_queries.first` 保存进程内前 16 次有效的外层 FFX 查询。按 `mode`、`seen_create` 和 `calls` 区分初始推荐值与每帧范围查询，`ratio_modes`／`size_modes` 按原档累计。游戏可能在关闭某超分时仍为菜单查询其所有档位。
DEV 的 ReShade 日志中，`NexusVkDepthRoot` 按设备与 SR 输出尺寸统计同尺寸 DLSS MFG 窗口（`mfg_windows`）及已取得、尚未送显的图像（`acquired`）；`sr/motion/depth` 分别记录尺寸、Vulkan 格式、ReShade 用途掩码和本次录制内观察到的布局（-1 表示未知）。用于定位原生 M/D 缺失，实际消费以送显回执为准。

`vk_rejections.sites` 按来源、原因和资源保留最先出现的 32 组 Vulkan 转入失败及计数，`last` 是最近一次。重点核对 `reason`、`sdk`、`render`、`output`。资源 0–5 依次是颜色、运动、深度、曝光、遮罩、输出，−1 表示未指向单一资源。实际成功数仍看对应的 Provider 和 SR 增量。
`sr.game_mode` 来自游戏在原生 DLSS 创建或 XeSS 初始化时提供的档位，编号与 `by_mode` 对应。−1 表示未知，不能用查询频率推定。`sr.create_quality` 和 `sr.create_preset` 是 DLSS 创建时的档位和模型提示，可能与游戏档位或驱动最终选择不同。
`sr.ngx_preset` 是同次创建的 NGX Core 回调报告，`ngx_preset_override` 标明该回调是否确认已覆盖。仅在成功执行后使用。游戏管理的回调、缺失或冲突的报告保留 −1。
驱动值 −1 表示未确认，`ambiguous` 表示与 RR 共用的字段不能单独归属 SR。`reported_preset`、
`reported_mode` 和 `reported_ratio` 保留驱动原始字段。用 `sr.successes` 的增量核对执行，
再核对驱动是否有效、无歧义及相应覆盖标志。重建后 `driver.evaluated` 可能清零，不能单凭该位排除覆盖。
`driver.dll_loaded` 和 `driver.dll_selected` 分别表示驱动报告已加载和选用 SR 运行库。两者均为进程反馈，所选文件版本还要核对 `sr.runtime`。
对照 `ffx`、`fsr2`、`fsr3_dx11.combined`、`fsr3_dx11.upscaler`、`xess` 或 `xess_vk` 的相邻快照，`installed` 为本进程装钩成功次数，`created` 为超分创建或初始化成功次数。
`calls` 为外层超分调用，`forwarded` 为原实现，`attempted` 为尝试交给 DLSS，
`replaced` 为接管成功，`failed` 为接管失败。`ffx.seen_create`、`ffx.seen_dispatch` 覆盖所有描述符类型的
外层调用，`last_create_type` 和 `last_dispatch_type` 记录最近类型。计数可在一次调用执行中采到，须留意采样边界。

旧 FSR 2 的 `fsr2.dx11_interfaces`／`dx12_interfaces` 表示已确认的 SDK 后端。
`raw_delta` 为游戏传入值，`frame_ms` 为提交给 DLSS 的毫秒值。对照同一上下文的连续帧间隔识别秒制。
DEV 的 LastGasp 日志用 `[dx11]` 记录 NGX 创建、释放、换链和桥设备事件。按 PID 与退出标记分段，
即使进程返回 0 也须检查其后的异常记录。切换窗口模式不能充当设备销毁凭据。

DX12 独立 XeFG 从 `StandaloneXeFGDx12GuideDecision` 核对当前导引的来源、前端及提交顺序；
用 `Association`、`SrCapture`、`SrQueue`、`PresentQueue`、`MatchedSignal` 和 `OrderedScene` 区分同队列渲染、直接复制或游戏队列交接。
另查同源的 NR 完成、Intel 标记及显示事件。3× 需为同一源的两次插值及一次基础帧找到独立显示凭据。
对照 OptiScaler 时，`[XeFG] InterpolationCount` 和 `NRIndependentXeFGFrames` 都填插帧数，3× 均填 2。
还要核对 SDK 实际接受的数量和每组呈现顺序，记录降档。XeLL 标记成功与显示成功分开判断。

要核对游戏是否使用超分及 NR 写回，先采无图案的画面，再分别开启两个短窗口。
`client.sr_output_marker("arm", stage="sr")` 在 DLSS 成功后标记原游戏输出。DX11 在立即上下文
将 RGB 局部写回，允许关闭 NR。DX12 和 Vulkan 在单 Pass Upscaled 的 NR 读入前写回。Vulkan 仅支持游戏提交的内联路径，需要可写的原始输出视图。
`stage="nr"` 标记模型执行成功、即将写回的末级 NR 颜色，适用于 DX11／DX12／Vulkan 单 Pass Upscaled，
以及独立 FG 的单 Pass Present。后者要求已选中当前原生输入，只标记应用底帧。
使用整幅有效输出，线性支持 RGBA16F 和 R11G11B10F，SDR 支持 RGBA8 和 RGB10A2，PQ 支持 RGB10A2。
线性 SR／NR 标记用黑色 0 和按本次 NGX 预曝光缩放的白色 1，预曝光缺失或无效时按 1 处理。
若线性标记局部过曝，可在 SR 和 NR 两次 `arm` 时传相同的 `linear_white_scale=0.125`（命令行 `--linear-white-scale 0.125`）。
白点倍率范围为 1/4096 至 1，默认每次为 1，按 `marker.linear_white_scale` 核对。仅调低标记白点，保持像素判定标准、独立 FG 标记及 PQ、SDR 亮度不变。
DX11 直接标记要求 D3D11.1 立即上下文及 ClearView，DX12 标记要求工作纹理支持对应类型的 UAV 读写。
两窗均最多 128 个标记或 3 秒，调用 `client.sr_output_marker("stop")` 后保留最后状态，再采干净画面。
图案起点默认为有效宽度的 1/4、高度的 1/3。高光裁剪时可在两窗使用同一组非负整数像素原点，
例如 `client.sr_output_marker("arm", stage="sr", x=600, y=900)`。命令行沿用进程身份参数，
在 `tools/dev_control.py` 后传 `--pid <PID> --process-created <FILETIME> sr-output-marker arm --stage sr --x 600 --y 900`，
用 `sr-output-marker status` 或 `sr-output-marker stop` 查询或停止。坐标必须成对，越界时返回
`marker_out_of_bounds`，Present 按实际应用底帧尺寸在录制时检查。有效输出变小导致越界会停止写入。采样以 `marker.recorded > 0` 后
`marker.roi` 的 `x,y,width,height` 为准。图案为 8×4 格，每格 16×16 像素。每行低位在左，
SR 四行是 `B3 4E D6 99`，NR 为反码。`marker` 中 `recorded`、`nr_accepted`、`native_pairs`、`nr_copies`
分别统计标记录制、NR 接纳、接纳时实绑本次原生运动及深度、NR 写回录制。DX11 的 `bridge_copies`
单独统计桥回写应用纹理，原始资源与桥内的 DX12 副本地址可不同。
按 `token`、`api` 和 `source_generation` 核对 SR 来源。`output` 是 SR 输出，`application_color` 是实际回写对象。
DX12 Upscaled 记录直接使用的资源接口地址，DX11 和 Present 的原始资源使用 IUnknown 身份，
跨窗口不要只按地址配对。`format` 和 `hdr_mode` 是标记纹理格式与编码。
若 `present_nr` 为真，用 `sr_capture`、`epoch`、`temporal_sequence`
对齐 Present 选源及 NR 事件。屏幕前后对照和 GPU 完成另取证。判断底帧与生成帧上屏还需要结合
XeFG 的 PresentId、输出事件及 DXGI／DxgKrnl 显示记录。上方 WARP 用例覆盖标记像素和模拟调用。

**VSR 同一帧输入与输出**。在 DEV 构建中调用
`client.sr_output_marker("video_capture", output_directory=str(run_directory))`，
传入本轮受保护的 D 盘项目 `tmp/` 下已有目录。命令行对应
`sr-output-marker video_capture "<本轮目录>"` 和 `sr-output-marker video_status`，沿用进程身份参数。
按回执中的 `capture.capture_id` 轮询 `client.sr_output_marker("video_status")["capture"]`。
每次请求只读一帧，30 秒内等待录制、提交与 Present 接受。非阻塞重试沿用原帧。
`status=failed` 时读 `reason`，仅 `status=saved` 时使用 `directory` 指向的独立子目录。

`input.raw` 是本帧进入视频处理前的完整颜色，`output.raw` 是所有视频和 NR 阶段结束后的底帧。
两者可不同尺寸，按行紧排，不做色调映射。按 `metadata.json` 中 `input`、`output` 各自的
`width`、`height`、`format`（DXGI 枚举）、`row_bytes` 和顶层 `color_space` 解码 RGBA8、BGRA8、RGB10A2 或 RGBA16F。
按 `api`、`buffer_generation`、`application_attempt`、`slot` 配对。仅 `model.state=active` 表示本帧实际采用 VSR，
`model.level` 与 `sdk_result` 记录请求档位和 SDK 返回值，`nr_before`、`nr_after` 记录实际执行的 Pass 数。
`nr_motion` 标记实际写色时使用的运动来源（`native`、`nvof`、`amd`、`neutral`），`none` 表示没有相应记录。
`guide_width` 和 `guide_height` 为 NR 实际引导网格。只有已提交 VSR 再等待光流时 `deferred_wait` 才为真，实际重叠时长需要 GPU 计时。
成功文件要求精确 GPU 围栏完成且 Present 返回 S_OK。屏幕可见性、插帧和性能需另行测量。
原始文件随本轮游戏测试产物统一收尾，性能测量期间不要发起采集。

普通DEV另有一次性`fg_consumer_capture`：`action=arm`要求当前NR开启、native FG环境和Upscaled入口，
提供绝对`output_directory`、1–80位ASCII字母数字／下划线／连字符的`capture_id`及`roi={x,y,width,height}`（最多256×192）；`action=status`读取终态。
它在真实NGX调用前捕获typed主颜色（优先HUDLess），返回后捕获typed `OutputInterpolated`，两者独立记录格式和尺寸。
只有实际录制、单次提交、Fence完成和读回写入证明齐备才导出有效raw；metadata区分API返回、GPU完成、插帧有效标志及展示状态。
当前读回不核验插帧有效标志或展示，`written`只表示这两块实际资源的ROI已完成复制。定向验证入口为`-NativeCase fg-consumer-capture -SoftwareOnly`。

同一DEV实验的native Upscaled单颜色、单Pass、固定尺寸路径可通过现有`NRControlMaskGpuCapture*`入口记录完整刷新／复用链GPU耗时，
导出的`scope=native_upscaled_inline_chain`与原ControlMask、XeFG service计时分开；逐帧基线也须开启实验并关闭`NREditReuse`。
按相同来源／代次的相邻刷新与复用比较成本，不能把NR调用次数减半直接当成总链成本减半。

DEV 两档 x2 另可接纳与当前 D3D12 源、真实来源链与 XeFG proxy 的嵌套 Present 关联及 context 代次绑定的成功
`SetEnabled(false)`。它保持原生 FG 声明不变；Unknown 自身不能准入。`state.edit_reuse.xefg_off_sources`
报告凭据及 provider 匹配情况；`source_link_reason` 独立说明来源关联状态，`reason` 说明关闭凭据状态。
设备接口查询结果与最近登记来源 Present 的线程 ID／SDK 嵌套深度也单独记录；这些字段本身不构成来源或 Off 凭据。
设备类型按返回对象实际支持的接口识别，GetDevice 请求结果与 D3D11／D3D12 QueryInterface 结果分开记录。
`returned_device_request` 为 11、12 或 0，说明被探测对象来自哪个 getter，0 表示未取得对象；GetDevice11 失败或为空时才改用 GetDevice12 返回对象。
未解包的规范 IUnknown 身份用于核对返回对象与接口是否一致，已知 ReShade 解包后的身份用于既有来源匹配；两种身份不能混用。未知与双接口对象不能自动取得 D3D12 准入。
`state.edit_reuse.xefg_device_observation` 在实验启用时独立报告唯一 SDK context 的设备诊断，即使尚无 SR 来源；它不提供 Off 或来源关联凭据，多 context 时沿用歧义状态。
DEV 的 `state.edit_reuse.xefg_off_events` 在同一实验启用时返回最多 32 条有序事件，以及 `last_sequence`、`overwritten`；关闭实验时为 null。记录仅覆盖 SetEnabled 调用边界和有效来源关联的建立／撤销，不逐帧追加。`declaration` 配对调用，`observed_ns` 是记录提交时间，END 的 `sdk_return_ns` 是 SDK 返回后相邻语句取得的单调时钟采样点，用于区分该采样点前后以及凭据提交后的撤销。BEGIN 的代次／来源交换链是调用准备时快照，END 的代次是提交后状态，两者的 `source` 均保留调用前来源观察；采样点与实际函数返回间的极窄时间差不作函数体内归因。
撤销事件保留被撤销来源身份，`link_generation` 为撤销后的代次；`source_entry` 给出触发 Present 的线程、方法、参数、SDK 嵌套深度和调用地址，非 Present 触发时显式为未观察。地址须结合本次进程模块范围离线解释。环形记录是只读诊断，溢出由计数说明，不参与 Off 准入或恢复旧凭据。
D3D12 可观察来源调用 proxy 或 proxy 调用唯一登记来源；内外调用都成功后才能建立关联，同设备及 proxy 自身不能替代嵌套证据。
共享方法钩子命中的未登记外层不充当来源，实际登记来源及 SDK proxy 仍须完整匹配。
SDK FPS 必须来自同一个 context 且当前观测为 Off。重建或重新关联会清掉旧编辑与成对测量。
公开配置请求或倍率 1 都不能代替关闭回执；可用已配置的 FG 快捷键触发实际 SDK 调用。
离屏原生 NGX 夹具无 Present 循环，其串行吞吐或合成 FPS 不可替代上述来源。

可信 FG Off 可以来自成功的 Streamline `SetOptions(eOff)`，或绑定当前 XeFG context／proxy、
D3D11 设备和源代次的成功 `SetEnabled(false)`。XeFG 路径要求关闭调用前后均能观察到同一个已创建来源；
重新启用、重建、来源变化或失败／在途调用撤销旧回执。默认 `enabled=false` 与配置请求不提供此证明。
`Bridge Adaptive XeFG Off receipt` 日志报告接纳及缺失原因；它不改写 `identity.fg` 中的 Streamline 声明。
实际游戏返回的身份和回调顺序仍须现场核实，不能以软件 SDK 替身的成功代替。

`set` 一次提交一个现有 INI key 和 JSON 类型值。返回 `confirmation_required` 时默认停止；只有明确使用 `--confirm`，或阶段请求显式写入 `confirmation_required=true`，才将服务返回的完整 `identity` 和 `changes` 原样携带到新请求，由服务复核提案。服务复用菜单的配置缓存／持久化提交语义，受保护 runner 在退出时恢复原文件。不能把接口配置当作临时无副作用事务。`status` 遇到 `available=false` 且原因为 `runtime_busy`／`configuration_changed` 时，只在同一 deadline 内重试读取。连接失败或 `outcome_unknown` 后仅以 `status(query_id=<原请求ID>)` 查询 `receipt`，不会自动重放设置；deadline 内没有明确回执则抛出 `OutcomeUnknown`，可另用 `--query-id <原请求ID> status` 核查。

collector 在每个 active 阶段先读状态，仅在 NR 关闭时请求 `NeuralUplift=true`，再设置 `NRHookPoint`（0 Upscaled／1 Render／2 Present）、所需 `NRPasses` 及第 2–4 层的 `NRPassNStage`（1 Render／2 Upscaled／3 Present，0 为继承）。依赖改动与危险阶段确认由服务生成提案，不在客户端复制菜单规则。接口模式的多层请求须提供从 Pass1 开始连续完整的 `expected_plan`；省略时为单层 Pass1。请求、实际 `changes` 和回执 `state.settings` 写入 `static-events.json`，随后仍等待当前完整计划和新序列的成功 `last_nr_evaluate`，才记录 `stage_observed`。赋值只提供配置证据，API 成功单独记为 API 证据；GPU 完成只读取 snapshot 的 `completion.current`，collector 不由配置或 API 成功推导 GPU 完成或图像质量。

目标副本可进一步设置 `static_capture.stages`，按顺序自动执行三至四个阶段，免去外部脚本逐次写入 control 文件。例如：

```json
{
  "dev_control": true,
  "stages": [
    {"label":"baseline","expected_stage":"Upscaled","expected_plan":{"1":"Upscaled"}},
    {"label":"render","expected_stage":"Render","expected_plan":{"1":"Render"}},
    {"label":"present","expected_stage":"Present","expected_plan":{"1":"Present"},"confirmation_required":true}
  ]
}
```

将这些字段合并进目标已有的 `static_capture` 预算对象；阶段 label 必须唯一。全部阶段观察完毕后自动进入 cleanup，请求 `NeuralUplift=false`，记录 `applied`／`unchanged` 回执及实际关闭状态。接口模式随后读取新的 status，要求 `settings.NeuralUplift=false`、来自真实 overlay 事件的 `overlay_open=false`，再等 cleanup 开始后新增 OFF 日志并采集截图，以 `API_OBSERVED_OVERLAY_CLOSED` 记录关板证据，无需外部写入手工完成文件。overlay 仍打开时持续等待至有界清理截止，不自动发送 Home 键。`disabled_resources_released` 单独记录，不由 OFF 或 API 回执推导 GPU 资源释放。父进程观察到采集脚本零码退出的完成门禁保留；显式玩家 UI 验收模式仍要求主代理观察画面后填写 overlay closed／`nr_off`。`static-control.json` 的手工阶段请求、取消与完成入口保留。少量菜单开关、确认框和 overlay 开关的实机 smoke 仍由主代理按当次授权验收。

在已获授权的原受保护入口同时使用 `-TargetPath "$taskRoot/target.json" -CaptureHoldSeconds 600`。副本按原目标启动／载档预算加退出预留派生 `run_timeout`；启动120＋载档120＋采集600＋退出60秒时为900秒，原默认420秒不足。`static_capture` 专用字段记录本轮预算，collector 拒绝 Hold 与副本不一致或 overall 不足；从 ready 时间扣除已耗时间，以 Hold 减退出预留得到采证截止时间。候选、备份范围和输入／确认路线在启动前备齐，运行中只做约定阶段及进度核验，长日志和源码归因放到退出后；只安排本轮必要的三个阶段，有结果立即收尾。

仅在显式玩家 UI 流程验收模式（`--ui-validation`）中，主代理原子写入本次 `static-control.json`，例如 `{"pid":42,"label":"render","expected_stage":"Render","expected_pass":1,"expected_plan":{"1":"Render","2":"Upscaled"},"confirmation_required":false}`（PID 取本次 ready，Pass 默认1）。等 `static-progress.json` 的 `state=awaiting_stage`、`pending_label=render` 后操作；需要确认的 UI 先实际完成确认，再在同一请求写 `confirmation_completed=true`。`expected_plan` 核对整个当前请求／有效计划；只指定 `expected_pass` 时仅核对该层，其他层不推导。Render＋Upscaled 的双层请求观察Pass1；同阶段双层周期日志常保留最后一层，Present双层应指定 `expected_pass=2`、两层Present及 `confirmation_required=true`。输入由主代理复用 `desktop.click(window,x,y,activate=False)`／`desktop.key(window,name,activate=False)`：window 来自已核对的本次 owner／ready，操作前检查取消／失败凭据和前台，坐标来自刚观察的原图，并把动作与观察时间写入本次 journal。现有 click 按下120ms、key 默认200ms，均在 finally 释放。旧的带 case 路径临时 action 脚本和一次 CUA 点击记录不能充当切换成功。collector 不自动点坐标；只有请求后的完整新增日志、超过请求前基线的序号、按首次观察区间核对的 age_ms，以及当前有效计划和成功 `last_nr_evaluate` 一致才记录 `stage_observed`。规划、旧 Evaluate、点击和未完成确认均不足；API 回执不提供 GPU 完成或视觉验收结论。

实机脚本的键盘输入统一调用 `desktop.key`，默认持键 200 ms，down/up 分开发送，finally 释放，沿用目标窗口身份和前台校验；不以短促桌面按键替代。Mafia 的“继续游戏”仍使用已验证的持续虚拟手柄。Home 输入后必须读取真实 overlay 状态和画面，未出现菜单时保留输入回执并定位，不能仅凭输入调用成功或重复按键记为通过。

键名不区分大小写，按 Windows Scan 1 的物理位置命名：A–Z、0–9、F1–F24、导航键、普通/小键盘 Enter、Tab/Space/Backspace、左右 Ctrl/Alt/Shift/Win、菜单键、锁定键，以及标点和小键盘数字/运算/小数。常用别名包括 `RETURN`、`ESCAPE`、`PGUP/PGDN`、`CTRL/ALT/SHIFT`（左侧）、`ALTGR`（右 Alt）、`KP_0`–`KP_9`、`KP_ENTER` 和 `PRTSC`。标点可用 US 位置名称（如 `SEMICOLON`）或未按 Shift 的符号；这不是任意字符输入，实际字符受布局、IME 和锁定状态影响。

导航区、右 Ctrl/Alt、小键盘 Enter/Divide、Win/菜单与 PrintScreen 使用 E0 扩展标志；小键盘数字、左右 Shift 和锁定键沿用各自普通扫描码。PrintScreen 使用 Windows 定义的 E0 37，不拼接原始 PS/2 序列；Pause/Break 的 E1/组合语义不适用此单键持键入口，明确拒绝。未登记的厂商/Fn/媒体键及组合宏不作支持声明。映射依据 [Microsoft 键盘输入文档](https://learn.microsoft.com/windows/win32/inputdev/about-keyboard-input#scan-codes) 与 [KEYBDINPUT](https://learn.microsoft.com/windows/win32/api/winuser/ns-winuser-keybdinput)。

明确验收玩家 UI 点击步骤且已获授权时，主代理动作可复用同一身份检查；下面的坐标和观察时间来自刚捕获的原图，完成点击后仍等待 collector 的实际阶段回执：

```python
run, window, _, _ = static_capture.context(run_directory, Path('tools/game-test/static_capture.py'))
if any((run / name).exists() for name in ('capture-cancel.json', 'capture-failed.json')):
    raise RuntimeError('Protected capture is stopping')
progress = static_capture.read(run / 'static-progress.json')
if progress['state'] != 'awaiting_stage' or progress['seconds_remaining'] <= 0:
    raise RuntimeError('Static stage input window is closed')
desktop.require_foreground(window, 'static input')
started = stamp()
desktop.click(window, observed_x, observed_y, activate=False)
with (run / 'actions.jsonl').open('a', encoding='utf-8') as journal:
    journal.write(json.dumps(dict(started=started, finished=stamp(), action='click',
        observed_at=observed_at, x=observed_x, y=observed_y, stage_result='pending')) + '\n')
```

首次控制接管前的等待受总采证截止时间约束；600秒总采集、60秒退出预留时，初次请求须在 ready 后540秒前到达，已耗时间始终扣除。首个实际阶段请求到来后，每阶段执行和阶段成功后等待下一请求均限60秒；重复 control 不延长窗口。阶段无进展即记 `functionalOutcome=Blocked`，停止接受新阶段并进入最多60秒的清理窗口；总采证预算到期也如此，清理仍不得越过总600秒。正常完成时先写同 PID 的 `{"completed":true}` 请求清理，等 `state=cleanup` 后实际关闭面板、关闭 NR，再补 `overlay_closed=true,nr_off=true`。`overlay_closed` 是主代理对实际画面的确认，不由 Home 按键推断。collector 要求清理开始后新增且最新的 NR OFF 日志，并留一张 `addon-menu-cleanup.png`，才写完成凭据并零码退出；缺证、取消、失焦、身份变化和清理超时仍失败。`static-progress.json` 分别记录当前窗口和总采集预算余量；`static-complete.json` 保留 `Blocked`／`Observed`／`NotTested`，runner 的启动／退出成功不把 `Blocked` 变为功能通过。

自动采集失败时，worker 保持输入封锁；父进程确认采集器停止后，脚本后端先核对所属进程及调试桥监听归属，
尝试现有游戏脚本 Exit 并等待退出。桥不可用或退出超时才保留所属进程终止兜底；`protected-script-exit.json`
与 `recovery.json` 分别记录尝试和实际方法。失败采集仍记失败，Manual IME 行为不变，原文件保护持续到退出恢复。

回归覆盖后台激活、最小化恢复、身份变化拒绝、失败门禁、脚本单次启动、完成与退出顺序及保护恢复。单测属于 MOCK／本地文件合同；独立 Windows 窗口探针验证前台 API 路径，IN_GAME／VISUAL 和长时稳定性另行验收。

旧桌面选档曾依赖唯一时间戳、焦点和鼠标输入；默认脚本流程不再调用这段路径。游戏桥按存档文件名加载，并将游戏引擎状态与本地存档哈希分别记录。采集前的进程响应检查仍执行；它不替代画面、视觉效果或性能验收。

## 本地配置与依赖

将 `target.example.json` 复制到仓库根 `.local/game-test/witcher3-steam.json`，填入原有的 `default_save`、`expected_hdr_monitor` 和 `performance_target_fps`。该目录被 Git 忽略；不要提交实际存档标识、显示器身份或运行凭据。已有本地配置无需重新生成。

`--target`／`-TargetPath` 指定该文件。适配器仍限于巫师3 Steam；换配置不表示支持其他游戏。`--output-root`／`-OutputRoot` 只接受本仓库 `tmp/` 或 `artifacts/` 下的目录；工作区互斥锁不随输出目录改变。

多显示环境可同时配置 `expected_hdr_adapter_luid`（查询返回的16位十六进制字符串）和 `expected_hdr_target_id`（JSON uint32 整数）。入口只接受唯一匹配该身份的 active 对象，并继续核对 `expected_hdr_monitor` 精确名称与 HDR enabled；不按同名对象的顺序猜测。仅配置一个字段、身份缺失／不匹配、重复身份或 HDR 未启用均在安装前拒绝。两字段省略或均为 null 时，保留原有“恰好一个 active 输出”的检查。先只读确认物理输出映射，再填写本地配置；该选择不会改变系统显示设置。

需要 Python 3（含 Pillow）、PowerShell 7、已登录的 Steam，以及供启动识别和采集使用的可交互 Windows 桌面。通过 -Python 明确传入解释器，不依赖 WindowsApps 占位命令。自动启动使用入口构建的 OCR 工具；HDR 查询工具使用 MSVC 14.44／SDK 26100，不随源码分发其生成 EXE。

Windows 入口在替换安装文件前只读核对 `LocalAppData` 与已存在的 `NR Nexus` 目录的最终句柄路径，并检查当前进程的 Windows 包身份。合成写入只在本仓库验证过的 `tmp/normal-process/` 内执行，核对实际文件句柄路径后清除该次探针。发现 AppData 路径重定向或包身份时，整个入口从当前用户的普通桌面上下文重新运行。备份、游戏启动、存档保护和恢复处于同一上下文。验证失败会拒绝安装，插件仍使用原来的保存路径，启动输出仍实时转发给采集流程。

已经运行的平台客户端可能保留旧启动环境；首次切换前须正常退出并从普通桌面环境重启 Steam，不接管已有游戏。预设仍保存到普通 `%LOCALAPPDATA%\NR Nexus\Presets`。在仓库根目录使用上文指定的 Python 执行 `-B tools/game-test/normal_process.py --probe` 可单独排查（正常返回0，重定向返回2，检查失败返回1）。直接调用 `runner.py` 遇到重定向会拒绝启动，应改用上述 PowerShell 入口。

测试尚未安装 Nexus 的游戏时，可以使用 ReShade 已有的 `[INSTALL] BasePath` 指向独立 D 盘测试目录，在该目录存放测试版 ReShade
配置与候选。要让 DEV 候选的早期异常日志和自动初始化的档位也留在 D 盘，在该 DEV add-on 同目录预建普通目录
`nr-nexus-dev-isolated-output`。没有该目录的 DEV 和普通构建沿用现有路径；非法 DEV 目录不会回退写入玩家路径。该目录不重定向
游戏存档、Steam 或 ReShade 自身的文件。只在原文件受保护、完成恢复可核验时临时设置 BasePath；定向测试为
`tools/run-tests.ps1 -Suite lastgasp -DevControlMode Off|On`（两种模式分别执行）。
发生异常时按本轮 PID 核对 `RenoDX-DLSS5-crash.log` 的 `[crash]` 和 `[stack]`。普通构建最多记录 16 帧，DEV 最多记录 48 帧。DEV 在达到帧数上限或行长不足时追加 `(truncated)`。同时核对退出时刻和模块注销顺序，栈顶模块只标识出错位置。

## 不启动游戏的回归

在仓库根运行，`$pythonPath` 为已核验的解释器绝对路径：

```powershell
& $pythonPath -B -m unittest discover -s tools/game-test -p 'test_*.py' -v
```

只验证静态采集合同可使用独立 CPU／MOCK 入口；窗口 API、进程和输入均为替身：

```powershell
& $pythonPath -B -m unittest discover -s tools/game-test -p test_static_capture.py -v
& $pythonPath -B -m unittest discover -s tests -p test_dev_control.py -v
```

单测包含真实 Windows 文件共享锁检查和 mock 编排检查，不启动游戏。符号链接用例可能因系统权限跳过。

真实 Windows 后台／最小化激活探针使用两个短命独立测试窗口，不启动游戏、不发送键鼠输入：

```powershell
& $pythonPath -B ./tools/game-test/probe_foreground.py --output-root tmp/automatic-foreground-probe
```

普通桌面上下文可通过 `normal_process.py --run <Python绝对路径> -B <probe_foreground.py绝对路径> --output-root <本仓库tmp绝对路径>` 运行同一探针。核对 result.json 的各场景和 cleanup，不能将请求激活当作实际成功。

NR 编辑复用静态对照使用 PowerShell 入口的 `-NrEditReuse 0|1`（逐帧基线／x2候选）。
它要求 `-RestoreInstallation -NrPreset 2 -NrPasses 1 -NrHookPoint 2 -BlockOptionalHudless -XeFGUiComposition 0`，
要求实际输出为 FP16 scRGB 或10位 HDR10/PQ；不能与 ControlMask case、SR-only 或 InstallOnly 混用。
两组都临时关闭自适应、Look、Detail stability、ControlMask 和 UI 校正，固定100%尺寸并要求真实 guides；
除缓存开关外设置相同，实际设置写入 receipt，沿原备份和完整恢复流程。
可用受保护 `-CaptureScript` 采集静态日志／画面；实际 SDK 状态、NR Evaluate 频率和动态画质分别判断。
先从运行日志核对实际颜色格式与 `hdr` 契约；系统 HDR 开启不能替代实际格式核验。PQ 须为 format24／hdr2，
且实际颜色合同为 PQ／BT.2020／10000 nit／Encoding4；合同不符回到逐帧 NR。以 `NR edit reuse` 和服务 Evaluate
频率确认缓存生效，不能把配置开关或 runner 的启动／退出通过当作功能通过。

## 后续获授权的实机入口

下列步骤会写本地输出；完整入口还会临时替换游戏文件并启动游戏。执行前核对进程、候选 manifest、目标安装和存档，并取得本轮实机授权。

每轮实机按以下顺序处理限帧与同步，帧率收益、隔帧编辑和自适应验证使用同一口径；若场景本身需要限帧，记录所需上限及理由：

1. 启动前记录游戏保存配置中的 `LimitFPS`、`VSync` 与相关同步选项，备份原文件、哈希和时间。复用已有本地 NVAPI DRS 工具的 `Inspect`，按实际游戏可执行文件核对全局与游戏配置的有效值、显式覆盖／继承来源和查询时间；旧快照只作历史证据。
2. 临时解除游戏上限（巫师3直接 wrapper 显式传 `-UncapGameFps -RestoreInstallation`，将 `LimitFPS` 设为 `0`），关闭游戏 VSync，并用既有 `Off` 操作仅添加目标游戏的驱动限帧／VSync 关闭覆盖，保留全局及其他游戏。`-UncapGameFps` 只处理游戏限帧，不操作驱动或 VSync。原工具限定的游戏与原值不匹配时先核实，不套用其他场次的恢复值。
3. 修改后以新的 `Inspect` 核实 DRS 有效值和来源；在本次运行的可用游戏状态／日志中核实读取值，再记录暖机后的真实 SDK 输出统计和帧间隔。配置写入、API 返回或历史快照不能代替运行时生效证据；没有可观测读取值时明确记为未确认。仍贴近上限时保留实际状态，不自行更改其他同步设置或将该场记为无约束性能对照。
4. 正常退出后恢复原游戏文件并校验哈希及时间；执行既有 `Restore`，删除本轮临时驱动覆盖以恢复原继承。原本为显式值的场景须先确认工具支持按本轮备份精确恢复，不能用删除覆盖代替。再做新的 `Inspect`，核对原值、继承状态以及全局／其他配置未变。驱动恢复须单独核验，`-RestoreInstallation` 不负责它。

输出 FPS 受限时保持不变，不能据此判定隔帧无收益或自适应无作用。分别报告完整 NR 链 GPU 耗时、刷新／复用帧节奏与同一来源的输出 FPS；已测局部 GPU 降耗仍有效，但不能直接换算整机帧率收益。缺少当场驱动快照时，后续读到的限帧只能作为解释线索，不回填旧场次的因果或性能结论。

所有 smoke 游戏验收每轮都要显式指定本轮存档文件名（PowerShell 入口 -Save，Python 入口 --save）。入口会在启动前核验文件存在并记录存档身份；不使用 target 配置中的默认存档。

```powershell
# 仅构建并查询显示状态；不改变 Windows HDR。
& ./tools/game-test/hdr-state.ps1 -Command query

# 本轮要求完整恢复原安装；必须显式传入恢复开关。
& $pythonPath -B ./tools/game-test/fg_acceptance.py `
    --candidate-manifest $candidateManifest `
    --game-binary-directory $gameBinaryDirectory `
    --target .local/game-test/witcher3-steam.json `
    --save $saveName `
    --python $pythonPath `
    --output-root artifacts/game-tests `
    --hdr-tool tmp/hdr-state/hdr-state.exe `
    --restore-installation
```

`--restore-installation` 只透传 wrapper 原有的 `-RestoreInstallation`，使其在游戏退出后恢复原 DLL 和完整配置；原存档保护及恢复校验由既有 runner 承担。进程仍存活时保留 `restore_pending`，不能将该状态报告为已恢复。默认留装分支仍为旧逻辑，因此本轮禁止省略该开关。

直接 wrapper 入口可省略 -Python；工具会优先使用仓库的 .local/game-compare-venv/Scripts/python.exe，并忽略 WindowsApps 占位符，也可显式用 -Python $pythonPath -TargetPath 指定目标配置。-OutputRoot 指定输出目录，-RestoreInstallation 控制完整恢复。普通 smoke／menu／calibrate 入口为 tools/run-game-test.ps1，继续接受原 -Game/-Platform/-Scenario/-Save/-CaptureHoldSeconds/-Retries/-Preflight 参数，需要自动采集时附加 -CaptureScript 指向 tools/ 或 tmp/ 下的 Python 脚本。-Preflight 解析目标并打印本地配置；默认脚本后端不构建 OCR，也不启动或安装游戏。

在线更新偏好落盘验收使用 `tools/run-fg-acceptance.ps1 -UpdatePreferencesPath <本仓库 tmp/ 或 artifacts/ 下的 JSON> -RestoreInstallation`，并传入本轮正常游戏测试参数。JSON 包含 `AutoCheck`、`DownloadDirectory` 和 `NextAutoCheckUtc`。ReShade 在原路径保存本轮临时 `ReShade.ini`，原件备份、存档及其他受保护配置持只读共享锁。游戏和崩溃报告器退出后，`acceptance-*/receipt.json` 的 `update_preferences.test_configuration` 记录保存后的更新段和整份临时配置 SHA-256，随后 wrapper 恢复并校验原文件。

`-IsolateOverlayKey` 将本轮 ReShade 叠加层热键临时切到 F7，并在结束后恢复。游戏菜单、存档和退出由脚本桥处理；采集脚本需要开关叠加层时使用对应热键，并在完成采集前确认面板已关闭。

IME 等交互专项可在 `menu` 场景显式传 `-CaptureHoldSeconds 900`，只进入主菜单、核验实际加载插件并等待，不加载存档；`smoke` 仍在载档后等待。范围为 0 或 10–900 秒，默认不变；同步在本地目标副本中给 `run_timeout` 留足启动、采集和退出时间。完成后向本次 `capture-ready.json` 的同一 PID 写入 `capture-complete.json`，内容为 `{"pid": <本次PID>, "completed": true}`；超时仍记为未完成验收。发送前必须取消未提交组合、关闭原生编辑窗及 ReShade 叠加层，并核对实际游戏画面，随后由既有菜单退出流程收尾，保护持续到退出恢复完成。

由用户操作的 IME 验收须额外传 `-ManualImeSession -Scenario menu -RestoreInstallation`，不自动重试。此模式到期只请求介入并继续保护，不向游戏发退出按键；即使工作线程／看门狗失败，恢复路径也保持文件锁等待用户退出，不强退游戏。完成输入后先关闭编辑窗及叠加层，写入上述完成信号，再由用户从游戏菜单正常退出。实际退出、插件 detach 日志、崩溃检查及原文件恢复仍分别验证；提前退出或没有完成信号不记为通过。无人处理时保护会一直保持到所属游戏进程退出，不能关闭保护器进程代替收尾。

自动验收先走正常退出；失败或宽限到期后，仅结束本轮启动、且在操作句柄上核过 EXE、PID 和创建时间的测试进程，不用先证明崩溃。确认进程退出和本轮采集收尾后才解除文件保护。ManualImeSession 不走此兜底。

人工模式启动后不执行 OCR、截图、激活窗口或按键；程序仅确认本次进程／DX12 路径和实际加载模块后等待。用户负责进入主菜单并操作界面；自动记录的进程路径不等于已确认主菜单。非人工 menu／smoke 由脚本桥处理，不执行 OCR 菜单导航。脚本桥使用 [Rusty Witcher 3 Debugger](https://github.com/SpontanCombust/rusty_witcher_debugger) v0.8.0 CLI；将 rw3d_cli.exe 放在被忽略的 .local/game-test/rw3d_cli.exe，SHA-256 必须为 0f04cccc69a9d833d59006fc9a7ff57b6342ac0c7a5b4c985d9379fbc07adf4c。不自动下载或随项目分发；runner 每个脚本请求调用一次 CLI，并记录退出码及回执。冻结 worker 快照包含 runner、desktop、guard、normal_process、桥接客户端及脚本 Mod；依赖导入回归不启动游戏。

双模型定向验证可向直接 wrapper 传 `-NrRuntimePath <310.9.16-DLL>`、
`-NrPreset 0|1|2|3`、`-NrPass2Preset 0|1|2` 和 `-NrPasses 1..4`。
逐层阶段定向验证可额外传 `-NrHookPoint 0|1|2`、`-NrPass2Stage 0..3`、
`-NrPass3Stage 0..3`、`-NrPass4Stage 0..3`；省略保留原 wrapper 的 Present 选择。
例如 `-NrHookPoint 1 -NrPass2Stage 2 -NrPasses 2 -NrPreset 1 -NrPass2Preset 2`
请求 Render A → 游戏 SR → Upscaled B。Stage 参数同样只允许完整恢复的受保护会话，
不能与 `-InstallOnly` 合用；新增参数不授权恢复已暂停的无人流程。
《巫师 3》定向超分测试使用 `tools/run-fg-acceptance.ps1 -RestoreInstallation -SrOnly`，另传候选、目标目录、存档和采集脚本。
该组合在备份后临时请求关闭游戏的 RR、DLSS FG、XeFG 和 FSR FG，默认保持 HDR、分辨率和游戏原来的超分设置。
`-SrProvider Game` 为默认值。指定 `FSR`、`XeSS` 或 `DLSS` 时，切换游戏的超分入口并选择该入口的质量档。
例如 `-SrProvider XeSS -UnifiedSr -SrPreset 11 -SrQuality 3 -SrRatioPercent 66.67` 请求由 Nexus 用 DLSS SR 接管 XeSS，采用 K 预设，只将游戏的质量档改为输出宽高的 2/3。实际查询档位以 SDK 的原始枚举为准。
`-UnifiedSr` 核验并部署候选的 `NR-Nexus/nvngx_dlss.dll`，沿用伴件的备份与恢复流程，保留游戏根目录的同名文件。实际采用的运行库由 NGX 和驱动选择，核对 `sr.runtime`。
`-UnifiedSr:$false` 可显式关闭统一入口做对照。预设值 0／10／11／12／13 分别为继承、J、K、L、M。
`-SrQuality` 只选要编辑的游戏档位，0–7 分别为未选择、性能、平衡、质量、超级性能、超级质量、原生抗锯齿／DLAA、超级质量+。指定 1–7 和 `-SrRatioPercent` 时使用按档模式。传 `-SrUnifiedRatio -SrRatioPercent 50` 才把所有有效档位统一为 50%。比例接受 33.33–100，最多两位小数，0 恢复游戏默认。未传选项保留原设置。
退出后核对 `receipt.json` 的 `sr_test` 请求和游戏配置恢复哈希。实际执行者、设置生效值以及游戏使用的输出需另查运行回执。

在上述任一超分入口追加 `-StandaloneXeFg3x -NrHookPoint 2 -NrPasses 1`，冷启动时开启单 Pass Present NR 和 Nexus 独立 XeFG 固定 3×。
仅用游戏的运动与深度，关闭估算和动态倍率。即便游戏内补帧关闭，DLSS-G 插件仍可能参与交换链创建。核对启动日志的 `outcome` 和显示事件，游戏仍持有交换链时独立后端让行。该选项不能与 `-StartNrDisabled` 或独立 VFG 同用。
候选清单须提供 `candidate_temporal_companion.sha256`。候选和已安装的 `NR-Nexus/` 中均需有伴件、`libxess_fg.dll` 和 `libxell.dll`。
入口按仓库锁定哈希核对候选 Intel DLL，已安装的同字节文件直接复用，其他版本在备份后临时替换并恢复。查看 `standalone_xefg_3x.intel_runtime`，再核对实际加载路径、原生输入标记与插帧显示。

DEV 版的 `ReShade.log` 在独立 XeFG DX12 接收器切换全屏时记录 `Independent XeFG fullscreen`。`requested` 是游戏请求，`actual` 是物理交换链返回的独占状态，`set_result` 和 `query_result` 分别是设置和读回结果，无法读回时显示 `unavailable`。
如记录 `Independent XeFG replacement context` 且 `retained_factory=description-or-device`，查看 `retained_rejection` 定位接收器重建时被拒的条件。
其中 `sdk-request` 对比 SDK 创建请求，`physical-output` 对比物理交换链实况。若有差异，`field`、`expected` 和 `observed` 分别是首个不匹配字段、已保留的值和本次读取的值。

同场若配置了 OptiScaler，可追加 `-DisableOptiScalerFg` 仅临时关闭其 `[FrameGen] Enabled`，不隔离其他 add-on、设置或文件。这个覆盖必须与 `-RestoreInstallation` 同用；工具在已验证的原文件备份上生成测试设置，退出后核对并恢复。

《巫师 3》的独立 NVIDIA VFG 诊断可在 `run-fg-acceptance.ps1` 追加 `-RestoreInstallation -NvidiaVfgSdkDirectory <已安装的 SDK 根目录> -NvidiaVfgMultiplier 2`。临时配置选择 NVIDIA VFG 和指定倍率，关闭光流与深度估算。模型档用 `-NvidiaVfgModel` 选择，0、1、2 分别为 Low、Medium、High，默认 Medium。可组合 `-StartNrDisabled -SrOnly -DisableOptiScalerFg`，关闭 Nexus NR、游戏帧生成和 OptiScaler 帧生成，保留游戏原超分及 OptiScaler 其余配置。按显示容量需要，可加 `-NvidiaVfgSourceFps 30` 暂调游戏基础帧上限。`receipt.json` 的 `nvidia_vfg_test` 记录请求档。

DEV `status.nvidia_vfg` 记录当前窗口的倍率、模型和呈现代。按同一呈现代比较 `prepared_sources`、`scheduled_pairs` 和 `generated_presents_accepted` 的增量，分别核对源帧准备、分组进入生成和插帧提交。独立 VFG 统计物理交换链接纳的插帧。VFG 走 Streamline 时，统计提供方记录且 SL 确认提交的插帧，底层调用次数和翻转需另行核验。`preparation` 和 `application_present_flags` 用于解释入队条件。

实际 HDR 以该窗口的 DXGI 格式和色彩空间为准。画面内容和显示时刻由对应捕获判定。
同源逐 Pass／链尾对照的《巫师3》FP16 补证可用 `-LookReplaySourceResolution 1920x1080`，须配合受保护的 `-CaptureScript`、`-SrOnly -DisableOptiScalerFg -RestoreInstallation -NrHookPoint 0 -NrPasses 2 -NrPass2Stage 0 -NrCodecMode 3 -NrFeedMode 1`。仅暂调游戏内分辨率和两层 NR 设置，保留无边框和 Windows HDR；实际颜色格式、可读辅助面及逐帧尺寸由 DEV 录制清单核对。结束恢复本次配置；并发新值保留并留证。

实测目标是游戏自己的 DLSS-G 时，使用 `-PassThroughOptiScalerFg -RestoreInstallation` 临时把 OptiScaler 的补帧输入和输出都设为 `NoFG`。只关 `Enabled` 会保留其已选的 DLSS-G 输入拦截。此模式保留 OptiScaler 的 DLL 和其他设置，退出后按原哈希恢复 INI；用实际 SDK 回执确认游戏启用了原生 DLSS-G。DEV 的 `fg_consumer_capture` 用 `native_receiver` 返回当次已登记的唯一句柄及代次；`armed` 表示等待实际消费。读取完成后以原始 SDK 采样中的 `feature_handle`、API 返回及 GPU 回执核对。
`-TelemetrySeconds 1` 可为短场景临时请求逐秒性能／阶段遥测，沿用完整恢复保护；默认不覆盖游戏现有值。

固定场景的 XeFG 编辑复用成本对照可在同一候选下分别使用 `-NrEditReuse 0|1 -StartNrDisabled -XeFgGpuCapture -GpuTimers`，并通过既有 `-ControlMaskGpuSamples/-ControlMaskGpuSeconds/-ControlMaskGpuWarmupSeconds` 限定采样。采集器确认场景后开启 NR，等待 `control-mask-*.json` 的 `xefg_single_backbuffer_service` 终态，再关闭 NR 和退出；有效记录包含原色暂存至最终写回的 GPU 成本、刷新／复用身份及基础帧 Service 入口间隔。后者与 ReShade Present 入口间隔、XeFG SDK 输出帧计数均分别报告，不作为屏幕 scanout 测量。游戏和驱动限帧／同步按本节前置与恢复步骤处理；上述覆盖只允许完整恢复的测试会话，工具参数默认均不启用，测量窗口内不截图。
仅指定的键会临时变化；Runtime 先核对版本和 SHA-256，与已安装文件相同则直接复用，
不同才备份替换并在退出后恢复。恢复哈希核验完成且游戏／CrashReporter 已退出时自动删除冗余二进制备份，保留版本、哈希及回执；恢复未完成时继续保护备份。必须同时使用 `-RestoreInstallation`，不以创建
参数日志代替实际网络确认或画质／性能验收。

实机采集优先走公共 runner。启动前登记本轮输出，沿用采集器既有的启动条件；正常收尾与剩余磁盘空间无关。

采集脚本把派生预览、解码副本和重复写出的临时帧等中间件写入 runner 传入的 `<本轮目录>/capture-work/`；回执、归约结果及复核仍需的原始采集和必要样本放在该目录外。自动脚本及其子采集器和后处理结束，游戏退出，原件恢复核验完成后，runner 自动清理 `capture-work/`、导航截图与已恢复的冗余备份，并在 `artifact-lifecycle.json` 记录释放清单及错误。配置副本与故障样本保留。中断或缺少上述任一凭据时保留本轮目录，Python 与 PowerShell 的容量维护都不会代清。对于 FG 验收，子运行放在本轮 wrapper 的 `game-runs/`；内层只写自己的收尾凭据，外层核实真实安装／INI 已恢复后才触发释放。控制器异常退出但上述凭据随后齐备时，用 `cleanup_artifacts.py --root <准确运行目录> --finish-recovered` 续完同一轮；不依赖历史迁移。文件锁等释放错误单独记为 `captureWorkCleanupStatus=ReleasePending`，解除后可用同一命令重试，测试结论保持不变。

确需专用游戏控制器时，从 `tools/offline/output_lifecycle.py` 复用 `open_game_capture(repo, run_dir)`；先登记再备份或启动，按 `CAPTURE_WORK` 放中间件。归约／预览消费者完成后，同一控制器凭真实停采、游戏退出和原件恢复结果调用 `finish_game_capture(run_dir, outcome, collectors_stopped=..., game_exited=..., originals_restored=...)`。目录外的本轮冗余文件须逐项传入 `disposables`；需保留的样本用 `retained` 或放在工作目录外。不要把唯一可复核证据放进 `capture-work/`。已有采集器若必须沿用旧路径，可用 `review_only` 登记本轮确切文件名，包含游戏退出后由后处理生成并供复核读取的文件；新采集直接使用上述两个目录。支持入口的预检在 `capture_outputs` 显示共同布局，旁路独立脚本须先登记本轮并接回恢复，不能靠容量维护接管。

用于复核、结案后无需继续保留的原始采集写入本轮的 `capture-review/`，仍有长期价值的原件和样本另留在该目录外。实机收尾将此批记录为 `AwaitingReview`。复核结论确认后，原实施者在结案时执行以下命令；同一个结案动作释放该批暂留原件并更新原回执。失败记录为 `ReleasePending`，未完成恢复的运行拒绝结案。

~~~powershell
& $pythonPath -B ./tools/game-test/cleanup_artifacts.py --root "$runDirectory" --close-reviewed
~~~

原实施者负责停采、恢复及清理，审阅者确认需保留的原始证据及样本。任务协调者在结案时核对该回执；原实施者中断或清理仍待处理时，续接或安排接手，保留仍用于恢复与复核的文件。

Full／Acceptance 与 Standard 同样收尾；确需完整原始数据时，启动前显式设 `NR_NEXUS_TEST_KEEP_RAW=1`。tmp/ 与 artifacts/ 的默认 10 GiB 共享软预算（`NR_NEXUS_TEST_BUDGET_BYTES`）只负责其余已登记测试产物的额外收缩，设为 0 不影响正常收尾。受保护的验收 wrapper 仅收尾本轮输出，避免在临时部署期间遍历历史。

看门狗发现持续窗口无响应或整轮超时时，会先结束采集器及 worker，在游戏恢复前用独立进程保存 `hang-evidence/game.dmp` 和结果清单。转储通过 Windows DbgHelp 捕获线程栈、线程信息及模块，不包含完整进程内存；工具核对所属 PID、创建时间和路径，默认限时20秒。证据仅留本地，失败或超时仍继续原有受保护恢复，结果不会因此转为通过。

画面停止但窗口仍响应时，窗口无响应检查可能不触发。可在本次受保护会话仍存活时，从另一个终端保存一次转储；`$runDirectory` 必须指向本次 runner 输出，输出目录必须尚不存在。此命令不操作游戏输入、不结束游戏，也不释放原 runner 的保护：

```powershell
& $pythonPath -B ./tools/game-test/hang_evidence.py `
    --process "$runDirectory/owned-process.json" --output "$runDirectory/hang-evidence-manual"
```

启动异常需要在进程退出前预先附加。已获本轮采证授权时，可在所属进程文件出现后立即运行以下独立观察器；它重新核对 PID、创建时间和路径，最多观察180秒，在首个 `C00000FD` 或任意第二次机会异常暂停期间采集一次，再继续原异常并解除附加，不操作游戏输入或关闭游戏：

```powershell
& $pythonPath -B ./tools/game-test/startup_evidence.py `
    --process "$runDirectory/owned-process.json" --output "$runDirectory/startup-evidence" `
    --stop-file "$runDirectory/stop-startup-evidence.json" --timeout 180 --capture-timeout 20 `
    --module-seeds "$runDirectory/module-seeds.json"
```

输出目录须为新目录，解释器和目标须为原生 Windows x64。可省略 `--module-seeds`；指定时文件为 JSON 数组，每项含 `module`（绝对路径或模块文件名）、`sha256`、`timestamp`、`size_of_image`、`rva`，数值可写十六进制字符串。只有磁盘 SHA256、磁盘及运行模块 PE 时间戳／映像大小均匹配才读取对应一页，绝对路径种子还要求运行路径一致。采集保存异常记录、对应线程 CONTEXT、完整虚拟内存元数据和非映像可执行分配的可读区域（含同一 AllocationBase 的区域头，原始页总计上限16MiB、每分配256KiB），并复用普通栈／模块转储。普通转储无 ExceptionStream，首发异常以侧车为准；AllocationBase 本身不标识分配者。

`state.json` 的 `observing` 同时确认初始附加断点已处理且 `kill_on_exit=false`。无需继续观察时创建 stop 文件，等观察器退出并确认 `state=detached` 后再开始 UI 采集。附加会改变时序及异常派发；附加前退出、未出现目标异常、读取失败或预算截断均按实际状态记录，不视为复现通过。仅异常暂停期间读取页面，不改系统 WER。定向离线验证为 `python -B -m unittest discover -s tools/game-test -p test_startup_evidence.py -v`，包含一个自有无窗口 CPU 进程的真实附加、合成异常穿透和解除附加。

连续录制自动核验各原帧哈希，生成不超过 1280×720 的 WebP 回看预览并核验解码帧数／时间间隔；保留预览、摘要、录制记录及首尾原图，自动释放其余原帧。转换失败则保留整段原帧及错误记录。预览只用于采样回看；原分辨率画质分析或完整原帧专项须在启动前显式 KEEP_RAW。

已授权的历史游戏产物清理可运行 `python tools/game-test/cleanup_artifacts.py --root artifacts`，只接入有完整 guard／恢复／退出证据的旧运行；游戏或 CrashReporter 仍在运行时拒绝执行。

生产路径使用 owned backend。旧诊断参数 `-ControlMaskUseCoreContext`／`--control-mask-use-core-context` 保留名称，但在安装和游戏启动前明确拒绝；不再通过游戏入口启用 P0 Core 借用。depth-far 游戏 case 使用 Present 路径。P0 Core 诊断改用离线 `tools/run-tests.ps1 -Suite fg-native -NativeCase control-mask-safety`；真实 NGX 单阶段诊断可选 `control-mask-native-ngx-toggle`，沿用该入口要求的 SDK／Runtime／ProjectID 参数。
`-ControlMaskAutoMask 0|1` 与 `-ControlMaskBlendMode 0..3` 可在同一受保护 case 上覆盖对应测试参数；省略保留 case 默认值。无显式 case 时提前拒绝，receipt 记录请求值，实际采用仍须核对运行日志。
`fg_acceptance.py` 可用 `--capture-script <tools/ 或 tmp/ 下的 Python 脚本>` 将 capture-ready 阶段委托给受保护 runner 启动的采样流程；`--start-nr-disabled` 使该流程从 NR OFF 开始，并且必须与采样脚本同时指定。省略时保持原有静态采集。

ControlMaskDepthNear 和 ControlMaskDepthFar 须成对指定，仅用于 depth-far case，并满足 0 <= Near < Far <= 1。Python入口参数为 --control-mask-depth-near 与 --control-mask-depth-far；receipt 记录请求值，首次 ControlMask active 日志也记录实际采用的深度范围。

需要同帧模型／遮罩定位时，PowerShell 包装器可显式传 `-ModelDiagnosticCapture`：本轮截图键临时改为 F10，捕获来源为 Evaluated model buffers，并开启可选诊断平面；整个 ReShade.ini 仍按原流程备份和恢复。F5 在巫师 3 同时会快存，诊断采集不使用它。成功执行遮罩的 Inline 最后求值层可随同帧模型输入／输出导出 `control_mask`，远景模式另导出本次实际 Depth Subrect 的 `control_mask_depth`。仅在有模型诊断请求且开启平面时读回；一般场景图、API 成功或请求参数不能代替这些 GPU 数据。

完整 FG 入口的 NR 开关对照需要 DEV 接口，使用 `NeuralUplift=true/false/true` 的配置提交、回执和状态读回；普通候选缺少接口时不执行该对照，也不回退 F6。`--check-addon-menu` 仅验证玩家菜单开关，是显式 UI 验收例外。入口保持原 HDR 显示条件检查、移动及退出流程；显示器名称和性能目标来自本地 target。测试通过仅覆盖相应保护与编排合同，截图仍需单独判断。

性能对照前核对原 `NRPresentBlockHudless` 值：入口省略 `--block-optional-hudless` 时临时设为 `0`，传入时临时设为 `1`。应与既有验收条件一致，分别记录两个颜色面和单面路由，不能将不同路由的 FPS 直接比较；完整恢复开关会在退出后恢复原值。

XeFG A/B/C 可复用同一候选和目标配置：默认 `--nr-hook-point 2` 运行 Present，`--block-optional-hudless` 仅把 AUTO Present 固定为 Backbuffer 单颜色，`--nr-hook-point 0` 选择 Upscaled 对照。可用 `--nr-passes 1|2` 在受保护会话里临时指定 Pass 数；省略时保留原配置值。每轮均显式使用 `--restore-installation`；`--gpu-timers` 开启逐颜色／Pass GPU Timer，`--telemetry-seconds 1` 记录逐秒实际 Evaluate 计数。比较时保持模型 Preset、工作分辨率、Pass 数及 HDR 条件一致；结果会分别保留应用／显示 FPS、FG 服务 Evaluate 计数、遥测和 GPU Timer 行，视觉质量仍须独立人工判断。

需要固定本轮 NR 的 HDR 颜色合同，可在 `run-fg-acceptance.ps1 -RestoreInstallation` 加 `-NrCodecMode 3 -NrFeedMode 1`（显示色彩处理／Feed v1）。两项独立可选，省略保留用户设置，不能用于留装。入口在启动前设置临时 `ReShade.ini`，退出后按原保护流程恢复；`receipt.json` 的 `nr_color_test` 是请求，实际 PQ／色彩曲线及 Feed 以 `ReShade.log` 的 `frame contract` 为准。

单颜色适用条件还要求 UI Composition 关闭。`--xefg-ui-composition 0|1`（PowerShell：`-XeFGUiComposition 0|1`）仅在完整恢复的受保护会话中，临时修改 `OptiScaler.ini` 已有 `[XeFG] UIComposition`；省略保留用户值，非 AUTO 或启用 UI Composition 时可能保留双链。原文件先备份，退出后整文件校验恢复，不修改 SDK 行为。入口会给临时 NR 策略写入迁移标记，使明确的单／双链测试选择不被一次性升级覆盖；生产迁移由配置测试单独验证。纯合成变换检查为 `tests/run-fg-acceptance-config-tests.ps1`。

XeFG SDK 隔离候选使用 `--nr-off-control --disable-xefg-sdk-detours`，并且必须同时使用 `--start-nr-disabled`（PowerShell：`-StartNrDisabled -DisableXeFGSdkDetours`）和 `--restore-installation`。该开关在启动前决定，整个会话不安装 Nexus 的 XeFG SDK 导出／Swapchain Detour；不在运行中的 Context 上拆卸 Hook，也不通过关闭 XeFG 伪造视觉成功。隔离分支只验证候选加载、NR Evaluate=0、退出和恢复；SDK 资源／UI Composition 到达情况标记为不可观测，`routing_passed=null`，必须另做相同场景的动态人工对照。

正常 Detour 分支的 `ReShade.log` 可用有限样本 `resource_contract` 和 `ui_composition_contract` 核对：原始／转发 Tag、Present ID、有效期、尺寸、资源是否替换、底层 SDK 返回值及实际应用状态。日志中的 SDK 成功、配置值或 `ui_composition=1` 只证明调用／状态契约，不能替代小地图透影和连续运动画质验收。

逐窗口 Evaluate 必须读取 telemetry 的 nr[evals=…]，不能取 nr_stage[evals=…] 累计值。前者用于匹配本窗口的应用帧数和 NR On／Off，后者仅为阶段累计诊断；修正解析后可用已保存的完整日志重新验证，保留修正前派生结果和原始会话记录，不必重新启动游戏。


The Steam runner distinguishes a verified fresh test window from evidence that
its particular Steam request created the process. Normal tests and menu exit
can use the former, including when Steam forwards through a resident broker.
Forced exit requires a known ancestry from the actual launcher to the game,
with their Windows creation times, recorded in the atomic process receipt.
If ancestry is unavailable and normal exit fails, the runner retains protection
until exit. If startup never binds a window, an early-launcher exit or empty
scan cannot release protection before the configured startup deadline.
