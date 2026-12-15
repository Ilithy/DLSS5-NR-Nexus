# Luto：验证标题菜单采集边界

## Steam 自动入口

    ./tools/game-test/run-steam-game.ps1 -Game luto -Scene main-title -Preflight
    ./tools/game-test/run-steam-game.ps1 -Game luto -Scene main-title -CaptureScript <capture.py> -CaptureSeconds 90

预检核对 Steam 清单、已安装的 add-on、现有存档和配置。正式运行使用唯一已登录的 Steam 客户端，不接受额外游戏参数。公共入口只读取现有安装，持有原存档和 INI 的备份与只读共享锁。运行前须退出已有游戏和启动器。

启动时记录 Steam 日志位置及本次随机参数，只接受同一 AppID 新增的 `Luto.exe` 与 `Luto-Win64-Shipping.exe` 两条唯一注册记录。核实请求参数、Shipping 的实际路径、创建时间和父 PID。若启动器仍在运行，还核对其创建时间及 Steam 父进程。Steam、游戏和工具须同用户、同 Windows 会话。身份不明时禁止输入或结束进程。

主窗口标题须为 `Luto`。采集器只在主菜单四项识别和 add-on 实际加载通过后调用一次，结束时须停留在同一主菜单。核对 `luto-title-before-receipt.json` 和 `luto-title-after-receipt.json`，原图在 `capture-review/`，按[公共流程](README.md)复核收尾。未指定采集器时只验证两端主菜单和加载。

2026-12-15 已在 Steam 实机核验启动归属、主菜单两端识别、add-on 加载、自动采集、正常退出及文件恢复。超分后端的实际执行和输出须另核运行回执。

## 接入已确权的会话

已有本次测试确权的 `Luto-Win64-Shipping.exe` 和前台 HWND 时，调用公共 OCR 会话来验证采集边界：

    from luto_scene import confirm_owned_title
    confirm_owned_title(session, deadline, phase="before")
    # Run the existing caller's bounded capture.
    confirm_owned_title(session, deadline, phase="after")

`deadline` 以 `time.monotonic()` 为时钟，在上层采集和退出预算内传入。该函数保存同一窗口的实际 OCR 与图，并写标题回执，不向游戏发键、改配置或替上层退出。

## 离线核旧证

    python -B tools/game-test/luto_scene.py --before <existing-ocr.json>
    python -B tools/game-test/luto_scene.py --before <before-ocr.json> --after <after-ocr.json>

输入是项目现有 OCR 工具的 JSON（含 lines，每行含 text、words）。忽略空格和英文大小写，要求在同一语言同时读到「新游戏／选项／制作团队／退出到桌面」或原英文对应四项。匹配退出 0，无匹配退出 1，输入读取/格式异常退出 2。给两份输入时确认的是采集两端的画面，中间行为仍看实际采集回执。

2026-12-05 的原现场用这四项识别确认主菜单，核完实际运行库后采集，再用同一规则验证末端。固定工具复用标题识别和已确权窗口的采集边界检查；尚无确认有效的自动进档或转镜路径。沿用现有 OCR/采集器与 DEV 配置接口；标题匹配不是玩法或上屏证据，不用于此前暂停的菜单三角调查。
