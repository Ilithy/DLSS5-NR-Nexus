"""Reuse the protected runner for Steam games with an evidenced launch path."""
import argparse
from contextlib import ExitStack
import ctypes
from pathlib import Path
import json
import os
import re
import secrets
import subprocess
import sys
import time
from datetime import datetime, timezone
import winreg

import desktop
import normal_process
import runner
import stray_scene
import ffxv_scene
import steam_tracking
import virtual_controller
import bridge_curse_scene


PROFILES = {
    "cyberpunk2077": {
        "app_id": "1091500", "install_dir": "Cyberpunk 2077", "exe": "bin/x64/Cyberpunk2077.exe",
        "scenes": ("window",),
    },
    "luto": {
        "app_id": "1729740", "install_dir": "Luto", "exe": "Luto/Binaries/Win64/Luto-Win64-Shipping.exe",
        "save_dir": "Luto/Saved/SaveGames", "save_glob": "*.sav", "scenes": ("main-title",),
    },
    "ffxv": {
        "app_id": "637650", "install_dir": "FINAL FANTASY XV", "exe": "ffxv_s.exe",
        "direct_steam_environment": True, "direct_window_prefix": "FINAL FANTASY XV",
        "scenes": ("window", "hammerhead-05"),
    },
    **{
        "bridge-curse-" + api: {
            "app_id": "1611430", "install_dir": "TheBridgeCurse",
            "exe": "TBC/Binaries/Win64/TBC-Win64-Shipping.exe",
            "save_dir": "TBC/Saved/SaveGames", "save_glob": "*.sav",
            "direct_steam_environment": True, "steam_arguments": ("-" + api,),
            "scenes": ("window", "continue"),
        } for api in ("dx11", "dx12")
    },
    "bg3-vulkan": {
        "app_id": "1086940", "install_dir": "Baldurs Gate 3", "exe": "bin/bg3.exe",
        "scenes": ("window", "continue-save"),
    },
    "mhr": {
        "app_id": "1446780", "install_dir": "MonsterHunterRise", "exe": "MonsterHunterRise.exe",
        "scenes": ("window", "title-probe"), "installed_mod": "renodx-mhrise.addon64",
    },
    "mafia-de": {
        "app_id": "1030840", "install_dir": "Mafia Definitive Edition",
        "exe": "mafiadefinitiveedition.exe", "direct_steam_environment": True,
        "direct_window_titles": ("mafia: definitive edition", "mafia definitive edition",
                                 "《四海兄弟: 最终版》"),
        "scenes": ("window",),
    },
    "forest": {
        "app_id": "1326470", "install_dir": "Sons Of The Forest", "exe": "SonsOfTheForest.exe",
        "scenes": ("window", "day-00"),
    },
    "pal7": {
        "app_id": "1543030", "install_dir": "仙剑奇侠传七",
        "exe": "Pal7/Binaries/Win64/Pal7-Win64-Shipping.exe",
        "save_dir": "Pal7/Saved/steam", "save_glob": "*/*.sav",
        "scenes": ("window", "continue-103"),
    },
    "stray": {
        "app_id": "1332010", "install_dir": "Stray",
        "exe": "Hk_project/Binaries/Win64/Stray-Win64-Shipping.exe",
        "save_dir": "Hk_project/Saved/SaveGames",
        "scenes": ("window", "dead-city", stray_scene.SLOT2_SCENE),
    },
}
MODULES = (
    "renodx-dlss5.addon64",
    "NR-Nexus/nexus-temporal.dll",
    "NR-Nexus/nexus-ffx-dx12.dll",
    "NR-Nexus/nvngx_dlss.dll",
)
FILETIME_EPOCH = 116444736000000000
# Limit unattended Steam preparation. The parent still protects the files
# after this point, even if the Steam action outlives the worker.
STEAM_PREPARATION_LIMIT = 300


def discover_install(steam, profile):
    libraries = [steam]
    index = steam / "steamapps/libraryfolders.vdf"
    if index.is_file():
        libraries += [Path(item.replace("\\\\", "\\")) for item in
                      re.findall(r'"path"\s+"([^"]+)"', index.read_text(encoding="utf-8-sig"))]
    matches = []
    for library in dict.fromkeys(path.resolve() for path in libraries):
        manifest = library / "steamapps" / ("appmanifest_" + profile["app_id"] + ".acf")
        if not manifest.is_file():
            continue
        fields = dict(re.findall(r'"(appid|installdir|buildid)"\s+"([^"]+)"',
                                 manifest.read_text(encoding="utf-8-sig")))
        if (fields.get("appid") != profile["app_id"]
                or fields.get("installdir") != profile["install_dir"]):
            raise RuntimeError("Unexpected Steam app manifest: " + str(manifest))
        install = (library / "steamapps/common" / profile["install_dir"]).resolve(strict=True)
        exe = (install / profile["exe"]).resolve(strict=True)
        if not exe.is_file() or not exe.is_relative_to(install):
            raise ValueError("Steam executable escaped its install directory")
        matches.append((install, exe, manifest, fields.get("buildid")))
    if len(matches) != 1:
        raise RuntimeError("Expected exactly one installed copy of this Steam game")
    return matches[0]


def has_flag(command, flag):
    return len(re.findall(r'(?<!\S)(?:"' + re.escape(flag) + r'"|' + re.escape(flag) + r')(?=\s|$)',
                          command or "")) == 1


def find_owned(cfg, launch):
    """The launch nonce, real Windows creation time and executable identify the child."""
    if cfg.get("luto_launcher"):
        import luto_steam
        return luto_steam.find_owned(cfg, launch)
    if launch.get("bg3_broker"):
        import bg3_steam
        return bg3_steam.find_owned(cfg, launch)
    exe = Path(cfg["executable"])
    candidates = []
    nonce = launch.get("nonce")
    required_argument = nonce or launch["required_argument"]
    for row in runner.process_inventory(exe):
        if (not row.get("ExecutablePath") or Path(row["ExecutablePath"]) != exe
                or not has_flag((row.get("CommandLine") or "").casefold(), required_argument.casefold())):
            continue
        pid = row["ProcessId"]
        leaf, identity = runner.steam_launch_parent(pid)
        if (not leaf or not identity or identity["created"] < launch["after"]
                or not leaf.get("ExecutablePath") or Path(leaf["ExecutablePath"]) != exe
                or not has_flag((leaf.get("CommandLine") or "").casefold(), required_argument.casefold())):
            continue
        owner = dict(pid=pid, created=identity["created"], path=str(exe), hwnd=0,
                     termination_authorized=True)
        if not nonce:
            record = steam_tracking.new_tracking_record(launch["steam_log"], cfg["app_id"], pid,
                                                        required_argument)
            if record is None:
                continue
            owner["steam_tracking_record"] = record
        if desktop.same_process(owner):
            candidates.append(owner)
    if len(candidates) > 1:
        raise RuntimeError("More than one game process carried the exact launch nonce")
    return candidates[0] if candidates else None


def bound_windows(owner):
    return [window for window in desktop.windows(owner["path"])
            if window["pid"] == owner["pid"] and window["created"] == owner["created"]
            and Path(window["path"]) == Path(owner["path"])]


def direct_window_matches(title, cfg):
    options = cfg.get("direct_window_titles")
    if options:
        return title.replace("\u200b", "").strip().casefold() in options
    return title.upper().startswith(cfg.get("direct_window_prefix", ""))


def mhr_title_text(text):
    visible = re.sub(r"[^\w]", "", text.casefold())
    name = any(w in visible for w in ("monsterhunterrise", "怪物猎人", "怪物獵人"))
    prompt = any(w in visible for w in ("pressanykey", "pressanybutton", "按任意键", "按任意鍵"))
    return name and prompt


def preparation_seconds(out, now):
    """Exclude only a recorded Steam preparation from the parent's run budget."""
    receipt = out / "startup-pending.json"
    if not receipt.is_file():
        return 0
    preparation = json.loads(receipt.read_text(encoding="utf-8")).get("steam_preparation")
    if not preparation:
        return 0
    elapsed = preparation.get("resumed", now) - preparation["started"]
    return min(STEAM_PREPARATION_LIMIT, max(0, elapsed))


def wait_for_launch_process(cfg, out, launch, *, recovery=False):
    """Worker and watchdog share the same startup and Steam handoff deadlines."""
    deadline = launch["deadline"]
    marker = launch.get("steam_console")
    preparation = launch.get("steam_preparation")
    intervention = False
    while True:
        try:
            owner = find_owned(cfg, launch)
            now = time.monotonic()
            if owner is None and now < deadline:
                time.sleep(min(.35, deadline - now))
                continue
            if not marker or (preparation and "resumed" in preparation):
                return owner, deadline
            if owner is None:
                progress = steam_tracking.launch_progress(marker, cfg["steam"], cfg["app_id"], launch["nonce"])
                if preparation and (not progress or (preparation["action_id"] is not None
                                                     and progress["action_id"] != preparation["action_id"])):
                    raise RuntimeError("Lost the pending Steam launch action")
                if not progress or progress["task"] in ("Failed", "Canceled"):
                    return None, deadline
                changed = not preparation or preparation["task"] != progress["task"]
                if changed:
                    preparation = dict(started=deadline - cfg["startup_timeout"], **progress)
                    launch["steam_preparation"] = preparation
                if progress["task"] != "Completed":
                    if changed:
                        runner.dump(out / "startup-pending.json", launch)
                    if now - preparation["started"] >= STEAM_PREPARATION_LIMIT:
                        raise TimeoutError("Steam launch is still pending at " + progress["task"])
                    time.sleep(.35)
                    continue
            if preparation:
                # Completed can precede the real child of a launcher. Give the
                # process/window its normal budget once, across worker failure.
                preparation.update(resumed=now, handoff="owned_process" if owner else "Completed")
                deadline = launch["deadline"] = now + cfg["startup_timeout"]
                runner.dump(out / "startup-pending.json", launch)
                if owner is None:
                    continue
            return owner, deadline
        except (OSError, RuntimeError, subprocess.SubprocessError, ValueError) as error:
            if not recovery or not marker:
                raise
            # An unreadable log, ambiguous action or expired worker budget is
            # not proof that Steam has stopped preparing the game.
            if not intervention:
                intervention = True
                try:
                    print("HUMAN_INTERVENTION_REQUIRED=" + str(out), flush=True)
                except OSError:
                    pass  # A disconnected supervisor cannot release protection.
                try:
                    runner.dump(out / "steam-intervention-required.json", dict(
                        time=runner.stamp(), error=str(error), state="waiting_with_original_file_locks_held"))
                except OSError:
                    pass
            time.sleep(2)


def recover_launch(cfg, out, existing):
    # Parent watchdog can see a Steam child that appeared after the worker stopped.
    # Use only an existing receipt for the actual request and the same nonce proof.
    if existing or not (out / "startup-pending.json").is_file():
        return existing
    launch = json.loads((out / "startup-pending.json").read_text(encoding="utf-8"))
    if launch.get("direct_child"):
        # We cannot reconstruct the original launch handle after an interruption
        # before the owned-process receipt. The parent keeps its protection.
        return None
    owner, _ = wait_for_launch_process(cfg, out, launch, recovery=True)
    if owner:
        windows = bound_windows(owner)
        return owner | windows[0] if len(windows) == 1 else owner
    return None


class SteamSession(runner.Session):
    prepared_controller = None

    def launch_direct_steam_game(self):
        self.launch_started = time.monotonic()
        deadline = self.launch_started + self.cfg["startup_timeout"]
        # Bind the original process handle and use only a child-local Steam app environment.
        expected_steam = Path(self.cfg["steam"])
        steam = [row for row in runner.process_inventory(expected_steam)
                 if row.get("ExecutablePath") and Path(row["ExecutablePath"]) == expected_steam]
        if len(steam) != 1:
            raise RuntimeError("Direct Steam launch requires its exact already running client")
        executable = Path(self.cfg["executable"])
        argv = [str(executable), *self.cfg.get("steam_args", ())]
        runner.dump(self.out / "startup-pending.json", dict(time=runner.stamp(), command=argv,
                    deadline=deadline, direct_child=True))
        env = os.environ | dict(SteamAppId=self.cfg["app_id"], SteamGameId=self.cfg["app_id"])
        self.steam_game_child = subprocess.Popen(argv, cwd=executable.parent, env=env,
                                                creationflags=subprocess.CREATE_NO_WINDOW)
        pid = self.steam_game_child.pid
        actual = desktop.process_path(pid)
        identity = desktop.process_metrics(pid)
        if not actual or Path(actual) != executable or not identity:
            raise RuntimeError("The directly launched PID did not map the configured game executable")
        self.window = dict(pid=pid, created=identity["created"], path=str(executable), hwnd=0,
                           termination_authorized=True)
        if not desktop.same_process(self.window):
            self.window = None
            raise RuntimeError("Directly launched process identity changed before binding")
        runner.dump(self.out / "owned-process.json", self.window)
        self.event("steam_direct_child_bound", **self.window)
        while time.monotonic() < deadline and self.steam_game_child.poll() is None:
            matches = [window for window in bound_windows(self.window)
                       if direct_window_matches(window["title"], self.cfg)]
            if len(matches) > 1:
                raise RuntimeError("Multiple render windows for this directly launched process")
            if matches and desktop.window_alive(matches[0]):
                self.window = self.window | matches[0]
                runner.dump(self.out / "owned-process.json", self.window)
                self.status["startup"] = "steam_direct_child_and_window_confirmed"
                self.event("window", **self.window)
                return
            time.sleep(.4)
        raise TimeoutError("The owned Steam game did not open its verified window")

    def launch(self):
        if runner.process_inventory(self.cfg["executable"]):
            raise RuntimeError("Target already running before Steam request")
        if self.cfg.get("controller_prepare"):
            controller_path = Path(self.cfg["controller_path"])
            if runner.sha(controller_path) != virtual_controller.VERIFIED_PREPARE_SHA256:
                raise RuntimeError("Qualified prepare/bind controller changed after preflight")
            self.prepared_controller = virtual_controller.BoundController(
                {"path": self.cfg["executable"]}, controller_path, self.out)
            self.prepared_controller.prepare()
        if self.cfg.get("direct_steam_environment"):
            self.launch_direct_steam_game()
            return
        deadline = time.monotonic() + self.cfg["startup_timeout"]
        if self.cfg.get("bg3_launcher"):
            import bg3_steam

            related = (self.cfg["bg3_launcher"], str(Path(self.cfg["executable"]).with_name("bg3_dx11.exe")))
            if any(runner.process_inventory(path) for path in related):
                raise RuntimeError("BG3 launcher or DirectX process is already running")
            self.bg3_before_logs = set(Path(self.cfg["executable"]).parent.glob("network.*.log"))
            argv = [self.cfg["steam"], "-applaunch", self.cfg["app_id"]]
            proof = dict(bg3_broker=bg3_steam.log_start(self.cfg["steam"]))
        elif self.cfg.get("steam_uri"):
            argv = [self.cfg["steam"], self.cfg["steam_uri"]]
            proof = dict(steam_log=steam_tracking.log_start(self.cfg["steam"]),
                         required_argument=self.cfg["required_argument"])
        else:
            flag = "-NRNexusGameplayDiag=" + secrets.token_hex(12)
            argv = [self.cfg["steam"], "-applaunch", self.cfg["app_id"], flag, *self.cfg["steam_args"]]
            proof = dict(nonce=flag, steam_console=steam_tracking.log_start(self.cfg["steam"], "console_log.txt"))
            if self.cfg.get("luto_launcher"):
                import luto_steam
                proof.update(luto_broker=luto_steam.broker(self.cfg),
                             steam_log=steam_tracking.log_start(self.cfg["steam"]))
        launch = dict(time=runner.stamp(), command=argv, deadline=deadline,
                      after=time.time_ns() // 100 + FILETIME_EPOCH, **proof)
        runner.dump(self.out / "startup-pending.json", launch)
        subprocess.Popen(argv, cwd=self.out, creationflags=subprocess.CREATE_NO_WINDOW)
        self.window, deadline = wait_for_launch_process(self.cfg, self.out, launch)
        if self.window is not None:
            runner.dump(self.out / "owned-process.json", self.window)
            self.event("steam_launch_bound", **self.window)
            while time.monotonic() < deadline:
                if not desktop.same_process(self.window):
                    raise RuntimeError("Owned game exited before its first usable window")
                windows = bound_windows(self.window)
                if self.cfg.get("pal7_engine_log"):
                    windows = self.pal7_render_windows(windows)
                if self.cfg.get("game") == "forest":
                    windows = [window for window in windows if window["title"] == "SonsOfTheForest"]
                if self.cfg.get("bg3_launcher"):
                    windows = [window for window in windows if self.bg3_window_title(window)]
                if self.cfg.get("game") == "mhr":
                    windows = [window for window in windows if window["title"].strip() == "Monster Hunter Rise"]
                if self.cfg.get("luto_launcher"):
                    windows = [window for window in windows if window["title"].strip().casefold() == "luto"
                               and desktop.window_alive(window)]
                if len(windows) > 1:
                    raise RuntimeError("Multiple windows belong to this game; refusing input")
                if windows:
                    self.window.update(windows[0])
                    runner.dump(self.out / "owned-process.json", self.window)
                    self.status["startup"] = ("steam_luto_registration_and_window_confirmed"
                                              if self.cfg.get("luto_launcher") else
                                              "steam_bg3_ancestry_and_window_confirmed"
                                              if self.cfg.get("bg3_launcher") else
                                              "steam_app_tracking_and_window_confirmed" if self.cfg.get("steam_uri")
                                              else "steam_nonce_and_window_confirmed")
                    self.event("window", **self.window)
                    return
                time.sleep(.35)
        raise TimeoutError("Steam did not produce the exact game process and a window")

    def pal7_render_windows(self, windows):
        import pal7_scene

        title = Path(self.cfg["install"]).name
        matches = [window for window in windows
                   if window["title"] == title and desktop.window_alive(window)]
        if not matches:
            return []
        try:
            with Path(self.cfg["pal7_engine_log"]).open("rb") as stream:
                stream.seek(max(0, os.fstat(stream.fileno()).st_size - 2_500_000))
                log = stream.read(2_500_000).decode("utf-8", "replace")
        except FileNotFoundError:
            return []
        started = datetime.fromtimestamp((self.window["created"] - FILETIME_EPOCH) / 1e7)
        return matches if pal7_scene.login_ready(log, started) else []

    def pal7_continue(self):
        import pal7_scene

        save = Path(self.cfg["save_path"])
        template = Path(self.cfg["reference_image"])
        if runner.sha(template) != self.cfg["reference_sha256"]:
            raise RuntimeError("PAL7 reference changed after preflight")
        deadline = time.monotonic() + self.cfg["load_timeout"]
        scratch = self.out / "pal7-latest-menu.png"
        engine = Path(self.cfg["pal7_engine_log"])
        with pal7_scene.reference_image(template) as reference:
            while time.monotonic() < deadline:
                desktop.capture(self.window, scratch, activate=False)
                with pal7_scene.Image.open(scratch) as image:
                    found = pal7_scene.locate_continue(image, reference)
                if found is not None:
                    break
                time.sleep(.35)
            else:
                raise TimeoutError("The owned PAL7 window did not show the verified 4K Continue menu")
        if (pal7_scene.latest_continue_save(Path(self.cfg["pal7_save_root"])) != save
                or runner.sha(save) != self.cfg["save_sha256"]):
            raise RuntimeError("PAL7 Continue save changed after preflight")
        x, y, scores = found
        with engine.open("rb") as stream:
            initial = os.fstat(stream.fileno())
            offset = stream.seek(0, os.SEEK_END)
            self.event("pal7_continue", point=[x, y], scores=scores, log_offset=offset,
                       image_sha256=runner.sha(scratch))
            desktop.click(self.window, x, y, activate=False)
            while time.monotonic() < deadline:
                desktop.require_foreground(self.window, "PAL7 save confirmation")
                current = engine.stat()
                count = current.st_size - offset
                if (current.st_dev, current.st_ino) != (initial.st_dev, initial.st_ino) or count < 0:
                    raise RuntimeError("PAL7 log rotated or truncated during Continue")
                if count > 2_500_000:
                    raise RuntimeError("PAL7 log exceeded the bounded scene window")
                stream.seek(offset)
                fresh = stream.read(count).decode("utf-8", "replace").rpartition("\n")[0]
                if pal7_scene.loaded_save_103(fresh):
                    self.status["save_load"] = "pal7_save_103_level_001_confirmed"
                    runner.dump(self.out / "scene.json", dict(time=runner.stamp(), scene="continue-103",
                        save="103.sav", saved_file_sha256=self.cfg["save_sha256"], identity=self.window,
                        observed_map="Level_001", game_log_bytes_after_click=count))
                    return
                time.sleep(.25)
        raise TimeoutError("No scene receipt after the verified PAL7 Continue click")

    def forest_day_00(self):
        import forest_scene

        directory = Path(self.cfg["reference_dir"])
        references = forest_scene.load_references(directory)
        for name, digest in self.cfg["reference_sha256"].items():
            if runner.sha(directory / (name + ".png")) != digest:
                raise RuntimeError("Forest reference changed after preflight: " + name)
        scratch = self.out / "forest-latest.png"
        save_root = Path(self.cfg["forest_save_root"])
        log = Path(self.cfg["forest_engine_log"])
        before_click = None

        def observe():
            desktop.capture(self.window, scratch, activate=False)
            with forest_scene.Image.open(scratch) as image:
                return forest_scene.normalize(image) if image.size == forest_scene.SIZE else forest_scene.Image.new("L", (1, 1))

        def click(stage, x, y):
            nonlocal before_click
            if stage == "saves":
                actual = {str(p): runner.sha(p) for p in forest_scene.save_inputs(save_root)}
                if actual != self.cfg["forest_save_sha256"]:
                    raise RuntimeError("The verified Forest Day 00 save changed after preflight")
                stat = log.stat()
                before_click = (stat.st_dev, stat.st_ino, stat.st_size)
            desktop.click(self.window, x, y, activate=False)
            self.event("forest_input", state=stage, point=[x, y])

        def loaded():
            with log.open("rb") as stream:
                stat = os.fstat(stream.fileno())
                dev, ino, offset = before_click
                count = stat.st_size - offset
                if (stat.st_dev, stat.st_ino) != (dev, ino) or not 0 <= count <= 2_500_000:
                    raise RuntimeError("Forest Player.log changed identity or exceeded the scene window")
                stream.seek(offset)
                return forest_scene.loaded_since_click(stream.read(count).decode("utf-8", "replace"))

        def record(stage, image, scores):
            image.save(self.out / ("forest-" + stage + ".png"))
            self.event("forest_scene", state=stage, scores=scores)

        scene = forest_scene.navigate(references, observe, click, record, loaded,
                                      time.monotonic() + self.cfg["load_timeout"])
        self.status["save_load"] = "forest_day_00_visual_and_log_confirmed"
        runner.dump(self.out / "scene.json", dict(time=runner.stamp(), identity=self.window,
                    save_sha256=self.cfg["forest_save_sha256"], **scene))

    @staticmethod
    def bg3_window_title(window):
        title = window["title"].casefold()
        return title.startswith("baldur") and "(vulkan)" in title

    def bg3_continue(self):
        import bg3_scene

        save = Path(self.cfg["save_path"])
        profile = Path(self.cfg["bg3_profiles"])
        expected = self.cfg["bg3_save_name"]
        started = False
        needs_focus = True
        previous = None
        image = self.out / "bg3-latest-menu.png"
        observing = time.monotonic()
        deadline = observing + self.cfg["load_timeout"]
        stable_since = None
        while time.monotonic() < deadline:
            if needs_focus:
                # BG3 can rebuild the Vulkan swapchain on the same HWND about
                # five seconds after binding. Observe without taking focus or
                # reading pixels, including when ReShade is not installed.
                hwnd = self.window["hwnd"]
                if not self.refresh_startup_window():
                    stable_since = None
                elif not self.bg3_window_title(self.window):
                    raise RuntimeError("Recreated BG3 window is not the bound Vulkan renderer")
                elif desktop.u.IsHungAppWindow(self.window["hwnd"]):
                    stable_since = None
                elif stable_since is None or self.window["hwnd"] != hwnd:
                    stable_since = time.monotonic()
                now = time.monotonic()
                if now >= deadline:
                    continue
                if stable_since is None or now - stable_since < 6:
                    time.sleep(min(.25, deadline - now))
                    continue
                self.event("bg3_startup_window_stable", hwnd=self.window["hwnd"], pid=self.window["pid"],
                           elapsed_ms=round((now - observing) * 1000), stable_ms=round((now - stable_since) * 1000))
            try:
                if needs_focus:
                    self.activate(startup_observation=True)
                    needs_focus = False
                desktop.capture(self.window, image, activate=False)
            except desktop.WindowDestroyed:
                if started:
                    raise
                needs_focus = True
                stable_since = None
                previous = None
                continue
            except RuntimeError as error:
                if not started and not needs_focus:
                    foreground = desktop.u.GetForegroundWindow()
                    pid = ctypes.c_ulong()
                    if foreground:
                        desktop.u.GetWindowThreadProcessId(foreground, ctypes.byref(pid))
                    self.event("bg3_startup_capture_failed", hwnd=self.window["hwnd"], pid=self.window["pid"],
                               foreground_hwnd=int(foreground or 0), foreground_pid=pid.value, error=str(error))
                raise
            proc = subprocess.run([self.cfg["ocr_executable"], str(image)], cwd=self.out,
                                  capture_output=True, check=True, timeout=8)
            observation = json.loads(proc.stdout.decode("utf-8-sig"))
            if not started and bg3_scene.choose(observation["lines"], "title", ""):
                desktop.key(self.window, "ENTER", seconds=.18, activate=False)
                started = True
                previous = None
                self.event("bg3_title_started")
                time.sleep(.9)
                continue
            decision = bg3_scene.choose(observation["lines"], "main", "", continue_target_proven=True)
            if decision and decision[0] == "continue":
                x, y = bg3_scene.point(decision[1])
                if previous and abs(previous[0] - x) <= 12 and abs(previous[1] - y) <= 12:
                    runner.dump(self.out / "bg3-menu.json", observation)
                    break
                previous = (x, y)
            else:
                previous = None
            time.sleep(.55)
        else:
            raise TimeoutError("No unique BG3 Continue in two stable verified menu observations")
        target, _ = bg3_scene.latest_story_save(profile, expected)
        if target != save or runner.sha(save) != self.cfg["save_sha256"]:
            raise RuntimeError("BG3 expected Continue save changed after preflight")
        logs = [path for path in Path(self.cfg["executable"]).parent.glob("network.*.log")
                if path not in self.bg3_before_logs
                and path.stat().st_mtime_ns // 100 + FILETIME_EPOCH >= self.window["created"]]
        if len(logs) != 1:
            raise RuntimeError("Expected one newly created network log for the owned BG3 renderer")
        log = logs[0]
        with log.open("rb") as stream:
            initial = os.fstat(stream.fileno())
            if initial.st_size > 1 << 20:
                raise RuntimeError("BG3 new network log already exceeds the startup bound")
            prefix = stream.read(initial.st_size)
            if len(prefix) != initial.st_size:
                raise RuntimeError("BG3 network-log offset changed before Continue")
            desktop.click(self.window, x, y, activate=False)
            self.event("bg3_continue", point=[x, y], log_name=log.name, offset=len(prefix))
            finish = time.monotonic() + 46
            while time.monotonic() < finish:
                desktop.require_foreground(self.window, "BG3 exact Continue confirmation")
                current = log.stat()
                if (current.st_dev, current.st_ino) != (initial.st_dev, initial.st_ino):
                    raise RuntimeError("BG3 network log changed identity during Continue")
                stream.seek(0)
                raw = stream.read((1 << 21) + 1)
                if len(raw) > (1 << 21) or not raw.startswith(prefix):
                    raise RuntimeError("BG3 network log prefix changed during Continue or exceeded the guard")
                suffix = raw[len(prefix):].rpartition(b"\n")[0]
                if bg3_scene.loaded_exact_target(suffix, expected, require_running=True):
                    self.status["save_load"] = "bg3_exact_save_and_both_running_confirmed"
                    runner.dump(self.out / "scene.json", dict(time=runner.stamp(), scene="continue-save",
                        save_name=expected, save_sha256=self.cfg["save_sha256"], identity=self.window,
                        network_log=log.name, log_offset=len(prefix), server_running=True, client_running=True))
                    return
                time.sleep(.3)
        raise TimeoutError("BG3 did not confirm the expected save and both Running transitions")

    def mhr_title_probe(self):
        helper = Path(self.cfg["controller_path"])
        if runner.sha(helper) != virtual_controller.VERIFIED_SHA256:
            raise RuntimeError("Qualified title controller changed after preflight")
        deadline = time.monotonic() + self.cfg["load_timeout"]
        while time.monotonic() < deadline:
            reading = self.observe("mhr-title")
            if mhr_title_text(reading["text"]):
                break
            time.sleep(.55)
        else:
            raise TimeoutError("The owned Monster Hunter Rise window did not show the verified title prompt")
        self.evidence("mhr-title")
        pad = virtual_controller.BoundController(self.window, helper, self.out)
        try:
            pad.attach()
            pad.press("A")
        finally:
            pad.close()
        runner.dump(self.out / "scene.json", dict(time=runner.stamp(), identity=self.window,
                    scene="title-probe", controller_a_readback=True))
        self.status["functionality"] = "title_and_controller_readback_only"

    def verify_module(self):
        # Candidate matching and module loading are separate evidence; neither
        # implies that NR or FG ran. Companions can load later, in the collector.
        required = runner.expected_addon_path(self.cfg, MODULES[0])
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            if not desktop.same_process(self.window):
                raise RuntimeError("Game exited before module verification")
            if runner.addon_mapping_matches(self.cfg, desktop.modules(self.window), required):
                digest = runner.sha(required)
                if digest != self.cfg["addon_sha256"]:
                    raise RuntimeError("Installed add-on changed after preflight")
                runner.dump(self.out / "loaded-module.json",
                            dict(time=runner.stamp(), path=str(required), sha256=digest, pid=self.window["pid"]))
                self.status["mod_load"] = "mapped_path_and_disk_sha_confirmed"
                return
            time.sleep(.35)
        raise TimeoutError("Expected add-on never mapped into this process")

    def ffxv_05(self):
        save = Path(self.cfg["save_path"])
        graphics = Path(self.cfg["graphics_path"])
        helper = Path(self.cfg["controller_path"])
        for path, digest in ((save, self.cfg["save_sha256"]), (graphics, self.cfg["graphics_sha256"]),
                             (helper, virtual_controller.VERIFIED_SHA256)):
            if runner.sha(path) != digest:
                raise RuntimeError("Qualified FF XV input changed after preflight: " + path.name)
        references = ffxv_scene.load_references(self.cfg["reference_dir"])
        controller = virtual_controller.BoundController(self.window, helper, self.out)
        try:
            # Match the observed runner's 170-second run and 12-second exit reserve
            # for scene entry. An explicitly requested collector has its own budget.
            ffxv_scene.navigate(self.window, self.out, references, controller,
                                self.launch_started + 158, self.event, self.verify_module)
        finally:
            controller.close()
        self.status["save_load"] = "ffxv_slot_05_hammerhead_confirmed"
        runner.dump(self.out / "scene.json", dict(time=runner.stamp(), scene="hammerhead-05",
                    slot=5, saved_file_sha256=self.cfg["save_sha256"], identity=self.window))

    def smoke(self):
        # BG3 observes and may rebind its initial Vulkan HWND before any input.
        if self.cfg["steam_scene"] != "continue-save":
            self.activate()
        if self.cfg["steam_scene"] == "main-title":
            import luto_scene

            review = self.out / runner.output_lifecycle.CAPTURE_REVIEW
            review.mkdir(exist_ok=True)
            receipt = luto_scene.confirm_owned_title(self, time.monotonic() + self.cfg["load_timeout"])
            (self.out / "luto-title-before.png").rename(review / "luto-title-before.png")
            runner.dump(self.out / "scene.json", dict(time=runner.stamp(), **receipt))
            self.verify_module()
            self.capture_hold()
            luto_scene.confirm_owned_title(self, time.monotonic() + 12, phase="after")
            (self.out / "luto-title-after.png").rename(review / "luto-title-after.png")
            self.status["functionality"] = "luto_title_confirmed_at_both_boundaries"
            return
        if self.cfg["steam_scene"] == "continue":
            fsr2 = self.cfg.get("bridge_curse_fsr2", False)
            directory = Path(self.cfg["reference_dir"])
            if fsr2:
                for name, digest in self.cfg["reference_sha256"].items():
                    if runner.sha(directory / name) != digest:
                        raise RuntimeError("Bridge Curse reference changed after preflight: " + name)
            scene = bridge_curse_scene.navigate(
                self.window, self.out, bridge_curse_scene.load_references(directory, fsr2=fsr2),
                time.monotonic() + self.cfg["load_timeout"], self.event, fsr2=fsr2)
            self.status["save_load"] = "bridge_curse_checkpoint_confirmed"
            if fsr2 or self.cfg.get("capture_script"):
                scene["api"] = bridge_curse_scene.present_api(self.window)
                scene["expected_api"] = "d3d" + self.cfg["steam_args"][0][-2:]
            runner.dump(self.out / "scene.json", dict(time=runner.stamp(), identity=self.window, **scene))
            if fsr2 and scene["api"] != scene["expected_api"]:
                raise RuntimeError("Bridge Curse Present API missing or unexpected: " + str(scene["api"]))
        if self.cfg["steam_scene"] == "continue-save":
            self.bg3_continue()
        if self.cfg["steam_scene"] == "day-00":
            self.forest_day_00()
        if self.cfg["steam_scene"] == "continue-103":
            self.pal7_continue()
        if self.cfg["steam_scene"] == "hammerhead-05":
            self.ffxv_05()
        if self.cfg["steam_scene"] in ("dead-city", stray_scene.SLOT2_SCENE):
            self.stray_save_scene()
        else:
            self.verify_module()
            if self.cfg["steam_scene"] == "title-probe":
                self.mhr_title_probe()
            self.capture_hold()
        if self.cfg["steam_scene"] != "title-probe":
            self.status["functionality"] = "game_entry_only_or_caller_capture"

    def stray_save_scene(self):
        scene = self.cfg["steam_scene"]
        slot2 = scene == stray_scene.SLOT2_SCENE
        slot = 2 if slot2 else 1
        if runner.sha(Path(self.cfg["save_path"])) != self.cfg["save_sha256"]:
            raise RuntimeError(f"Stray Slot {slot} changed after preflight")
        load_references = stray_scene.load_slot2_references if slot2 else stray_scene.load_references
        references = load_references(self.cfg["reference_dir"])
        scratch = self.out / "latest.png"
        images = self.out
        if slot2:
            images = self.out / runner.output_lifecycle.CAPTURE_REVIEW
            images.mkdir(exist_ok=True)

        def observe():
            desktop.require_foreground(self.window, "Stray menu observation")
            desktop.capture(self.window, scratch, activate=False)
            return stray_scene.image(scratch)

        def confirm():
            desktop.key(self.window, "ENTER", seconds=.12, activate=False)

        def record(stage, frame, result):
            frame.save(images / ("navigation-" + stage + ".png"))
            self.event("stray_navigation", state=stage, scores=result)

        with ExitStack() as input_lifetime:
            controller = None
            if self.cfg["navigation_input"] == "controller":
                controller = self.prepared_controller
                if controller is None:
                    path = Path(self.cfg["controller_path"])
                    if runner.sha(path) != virtual_controller.VERIFIED_SHA256:
                        raise RuntimeError("Qualified controller helper changed after preflight")
                    controller = virtual_controller.BoundController(self.window, path, self.out)
                    input_lifetime.callback(controller.close)
                else:
                    controller.owner = self.window
                controller.attach()
            self.event("stray_navigation_input", backend=self.cfg["navigation_input"])
            if slot2:
                stray_scene.navigate_slot2(references, observe, controller.press, record, self.cfg["load_timeout"])
                self.status["save_load"] = "stray_inside_wall_slot_2_visual_match"
            else:
                action = (lambda: controller.press("A")) if controller else confirm
                stray_scene.navigate(references, observe, action, record, self.cfg["load_timeout"])
                input_lifetime.close()
                self.status["save_load"] = "stray_dead_city_slot_1_visual_match"

            runner.dump(self.out / "scene.json", dict(time=runner.stamp(), scene=scene,
                slot=slot, saved_file_sha256=self.cfg["save_sha256"], identity=self.window))
            self.verify_module()
            # Keep Slot 2's controller attached through capture, as in the
            # confirmed run. Detaching can pause Stray after the world check.
            self.capture_hold()

    def shutdown(self):
        try:
            self.shutdown_game()
        finally:
            if self.prepared_controller is not None:
                self.prepared_controller.close()

    def shutdown_game(self):
        if not self.window:
            self.status["safe_exit"] = "no_owned_window"
            return
        if not desktop.same_process(self.window):
            self.status["safe_exit"] = "unexpected_exit"
            raise RuntimeError("Owned game disappeared before an exit request")
        if self.automation_input_blocked:
            self.status["safe_exit"] = "protected_recovery_required_no_game_input"
            return
        window = self.window if self.window.get('hwnd') else None
        # PAL7 can still be freeing D3D12 resources after its window and
        # add-ons have shut down. Keep ownership and file locks until exit.
        grace = 45 if self.cfg.get("pal7_engine_log") else 15
        method = desktop.close_owned_or_terminate(self.window, window=window, timeout=grace)
        self.status["safe_exit"] = method
        self.event("steam_exit", method=method)
        if method != "normal_exit_confirmed":
            raise RuntimeError("No normal game exit: " + method)


def input_profile(args):
    local = runner.ROOT / ".local/game-test"
    helper = args.controller_path or local / "xinput-readback.exe"
    controller_refs = args.reference_dir or local / "stray-reference-pad"
    keyboard_refs = args.reference_dir or local / "stray-reference"
    choose_pad = args.input_mode == "controller" or (
        args.input_mode == "auto" and (args.controller_path or (helper.is_file() and controller_refs.is_dir())))
    if not choose_pad:
        return dict(navigation_input="keyboard", reference_dir=str(keyboard_refs.resolve(strict=True)),
                    navigation_input_reason=("explicit_keyboard" if args.input_mode == "keyboard"
                                             else "verified_controller_inputs_not_configured"))
    helper = helper.resolve(strict=True)
    helper_sha = runner.sha(helper)
    if (helper.drive.upper() != "D:" or helper_sha not in
            (virtual_controller.VERIFIED_SHA256, virtual_controller.VERIFIED_PREPARE_SHA256)):
        raise ValueError("Use the qualified local D: XInput helper")
    return dict(navigation_input="controller", controller_path=str(helper),
                controller_prepare=helper_sha == virtual_controller.VERIFIED_PREPARE_SHA256,
                navigation_input_reason="qualified_local_helper_and_references_selected",
                reference_dir=str(controller_refs.resolve(strict=True)))


def configure_ffxv(cfg, args):
    if args.launch_arg:
        raise ValueError("The verified FF XV direct launch uses its installed EXE without extra arguments")
    cfg.update(direct_steam_environment=True, startup_timeout=54,
               run_timeout=170 + args.capture_seconds)
    if args.scene != "hammerhead-05":
        return
    if args.input_mode == "keyboard":
        raise ValueError("The verified FF XV Slot 05 route uses the qualified virtual controller")
    local = runner.ROOT / ".local/game-test"
    reference_dir = (args.reference_dir or local / "ffxv-reference").resolve(strict=True)
    helper = (args.controller_path or local / "xinput-readback.exe").resolve(strict=True)
    if helper.drive.upper() != "D:" or runner.sha(helper) != virtual_controller.VERIFIED_SHA256:
        raise ValueError("Use the qualified local D: XInput helper")
    ffxv_scene.load_references(reference_dir)
    docs = Path(os.environ["USERPROFILE"]) / "Documents/My Games/FINAL FANTASY XV/Steam"
    save, graphics = ffxv_scene.resolve_05(reference_dir, docs, runner.sha)
    cfg.update(reference_dir=str(reference_dir), controller_path=str(helper),
               navigation_input="controller", save_path=str(save), save_sha256=runner.sha(save),
               graphics_path=str(graphics), graphics_sha256=runner.sha(graphics))
    cfg["lock_files"].extend(str(path) for path in (save, graphics, helper))


def resolve_target(args):
    profile = PROFILES[args.game]
    if args.scene not in profile["scenes"]:
        raise ValueError("Unsupported scene for " + args.game)
    fsr2 = getattr(args, "bridge_curse_fsr2", False)
    if fsr2 and (args.scene != "continue" or not args.game.startswith("bridge-curse-")):
        raise ValueError("--bridge-curse-fsr2 requires the Bridge Curse continue scene")
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as key:
        steam = Path(winreg.QueryValueEx(key, "SteamPath")[0]).resolve(strict=True)
    if not (steam / "steam.exe").is_file():
        raise FileNotFoundError("Registered Steam executable missing")
    install, exe, manifest, build_id = discover_install(steam, profile)
    binary = exe.parent
    protected = [str(path) for path in sorted(binary.glob("*.ini"))]
    savedir = (Path(os.environ["LOCALAPPDATA"]) / profile["save_dir"]
               if profile.get("save_dir") else None)
    save_glob = profile.get("save_glob", "*/Slots/Slot_*/Data.sav")
    saves = sorted(savedir.glob(save_glob)) if savedir is not None and savedir.is_dir() else []
    protected += [str(path) for path in saves]
    primary = MODULES[0]
    external = getattr(args, 'external_addon_path', None)
    if external is not None:
        if args.game != 'bg3-vulkan' or args.candidate_dir or not external.is_absolute():
            raise ValueError("External add-on requires a standalone absolute BG3 Vulkan fixture")
        from guard import _plain_path
        external = _plain_path(external, file=True)
        external = external.resolve(strict=True)
        if (external.name != primary or not external.is_relative_to(runner.ROOT / 'tmp')
                or not external.is_file()):
            raise ValueError("External add-on must be inside the repository tmp directory")
    if not args.candidate_dir and not (binary / primary).is_file() and profile.get("installed_mod"):
        primary = profile["installed_mod"]
    modules = (primary, *MODULES[1:])
    expected = {}
    for relative in modules:
        path = binary / relative
        if relative == primary or path.is_file():
            expected[relative] = runner.sha(path)
            protected.append(str(path))
    if args.candidate_dir:
        declared = args.candidate_dir.resolve(strict=True)
        for relative in modules:
            path = declared / relative
            if relative == primary or path.is_file():
                if relative not in expected or runner.sha(path) != expected[relative]:
                    raise ValueError("Selected candidate is not installed: " + relative)
    if external is not None:
        expected[primary] = runner.sha(external)
        protected.append(str(external))
        for relative in MODULES[1:]:
            path = _plain_path(external.parent / relative, file=True)
            expected.pop(relative, None)
            expected[str(path)] = runner.sha(path)
            protected.append(str(path))
    cfg = dict(game=args.game, platform="steam", steam_scene=args.scene, app_id=profile["app_id"],
               control_backend="desktop", scenario="smoke", executable=str(exe), install=str(install),
               steam=str(steam / "steam.exe"), steam_args=args.launch_arg, steam_build_id=build_id,
               manifest_sha256=runner.sha(manifest), lock_files=protected,
               logs=["ReShade.log", "OptiScaler.log", "RenoDX-DLSS5-crash.log"],
               required_module=primary, addon_sha256=expected[primary], module_sha256=expected,
               candidate_dir=str(args.candidate_dir.resolve()) if args.candidate_dir else None,
               startup_timeout=65, load_timeout=70, capture_hold_seconds=args.capture_seconds,
               run_timeout=175 + args.capture_seconds)
    if external is not None:
        cfg['external_addon_path'] = str(external)
    if profile.get("steam_uri"):
        if args.launch_arg:
            raise ValueError("This Steam launch option is fixed; app arguments are not added to its URI")
        cfg.update(steam_uri=profile["steam_uri"], required_argument=profile["required_argument"])
        cfg["steam_tracking_log"] = steam_tracking.log_start(cfg["steam"])["path"]
    if profile.get("steam_arguments"):
        if args.launch_arg:
            raise ValueError("The Bridge Curse profile supplies its fixed renderer argument")
        cfg["steam_args"] = list(profile["steam_arguments"])
        settings = Path(os.environ["LOCALAPPDATA"]) / "TBC/Saved/Config/WindowsNoEditor"
        cfg["lock_files"].extend(str(path) for path in sorted(settings.glob("*.ini")))
        if savedir is not None:
            cloud_index = savedir / "steam_autocloud.vdf"
            if cloud_index.is_file():
                cfg["lock_files"].append(str(cloud_index))
    if args.scene == "continue":
        references = args.reference_dir or runner.ROOT / ".local/game-test/bridge-curse-reference"
        templates = bridge_curse_scene.load_references(references, fsr2=fsr2)
        if fsr2:
            if not saves:
                raise ValueError("Bridge Curse FSR 2.0 requires an existing protected checkpoint")
            cfg.update(bridge_curse_fsr2=True, reference_sha256={
                name + ".png": runner.sha(references / (name + ".png")) for name in templates})
        cfg["reference_dir"] = str(references.resolve())
    if args.scene in ("dead-city", stray_scene.SLOT2_SCENE):
        slot2 = args.scene == stray_scene.SLOT2_SCENE
        if slot2 and args.reference_dir is None:
            raise ValueError("Stray Slot 2 requires --reference-dir with the matching slot2-*.png images")
        cfg.update(input_profile(args))
        if slot2 and (cfg["navigation_input"] != "controller" or Path(cfg["reference_dir"]).drive.upper() != "D:"):
            raise ValueError("Stray Slot 2 requires the qualified controller and matching local D: references")
        if cfg.get("controller_path"):
            cfg["lock_files"].append(cfg["controller_path"])
        load_references = stray_scene.load_slot2_references if slot2 else stray_scene.load_references
        load_references(cfg["reference_dir"])
        slot, zone = (2, stray_scene.INSIDE_WALL) if slot2 else (1, stray_scene.DEAD_CITY)
        matching_saves = [path for path in saves if path.parent.name == f"Slot_{slot}"]
        if len(matching_saves) != 1:
            raise ValueError(f"Stray requires a unique installed Steam Slot {slot} save")
        save = matching_saves[0]
        if stray_scene.saved_zone(save) != zone:
            raise ValueError(f"Stray Slot {slot} does not point to the selected scene")
        cfg.update(save_path=str(save), save_sha256=runner.sha(save))
    if profile.get("direct_steam_environment"):
        cfg.update(direct_steam_environment=True, direct_window_prefix=profile.get("direct_window_prefix", ""),
                   direct_window_titles=profile.get("direct_window_titles", ()))
    if args.game == "ffxv":
        configure_ffxv(cfg, args)
    if args.game == "cyberpunk2077":
        if args.launch_arg:
            raise ValueError("Cyberpunk 2077 uses the installed Steam launch options")
        game_dir = Path("CD Projekt Red/Cyberpunk 2077")
        settings = Path(os.environ["LOCALAPPDATA"]) / game_dir / "UserSettings.json"
        save_tree = Path(os.environ["USERPROFILE"]) / "Saved Games" / game_dir
        if not settings.is_file() or not save_tree.is_dir():
            raise ValueError("Cyberpunk 2077 settings or save directory missing")
        cfg["lock_files"].append(str(settings))
        cfg["lock_files"].extend(str(path) for path in sorted(save_tree.rglob("*")) if path.is_file())
    if args.game == "luto":
        if args.launch_arg:
            raise ValueError("Luto main-title uses the installed Steam launch options")
        launcher = (install / "Luto.exe").resolve(strict=True)
        if not launcher.is_file() or launcher.parent != install:
            raise ValueError("Unexpected Luto bootstrapper")
        settings = savedir.parent / "Config/Windows"
        if not saves or not all((settings / name).is_file() for name in ("GameUserSettings.ini", "Engine.ini")):
            raise ValueError("Luto requires existing user saves and configuration")
        cfg.update(luto_launcher=str(launcher), luto_settings=str(settings))
        cfg["lock_files"].extend(str(path) for path in sorted(settings.glob("*.ini")))
        cfg["lock_files"].extend(str(path) for path in sorted(savedir.iterdir())
                                 if path.is_file() and path not in saves)
    if args.game == "bg3-vulkan":
        import bg3_scene
        import bg3_steam

        if args.launch_arg:
            raise ValueError("The verified BG3 launch relies on the already configured Steam options")
        launcher = (install / "Launcher/LariLauncher.exe").resolve(strict=True)
        if not launcher.is_file() or not launcher.is_relative_to(install):
            raise ValueError("BG3 registered launcher escaped its Steam installation")
        data = Path(os.environ["LOCALAPPDATA"]) / "Larian Studios/Baldur's Gate 3"
        profiles = data / "PlayerProfiles"
        graphics = (data / "graphicSettings.lsx").resolve(strict=True)
        cfg.update(bg3_launcher=str(launcher), bg3_profiles=str(profiles),
                   bg3_steam_logs={name: value["path"] for name, value in bg3_steam.log_start(cfg["steam"]).items()},
                   startup_timeout=55, load_timeout=66, run_timeout=198 + args.capture_seconds)
        cfg["lock_files"].append(str(graphics))
        saves = sorted(profiles.glob("*/Savegames/Story/*/*.lsv"))
        if args.scene == "continue-save":
            selected = args.save_name
            local = None
            if not selected:
                path = runner.ROOT / ".local/game-test/bg3-vulkan.json"
                local = json.loads(path.read_text(encoding="utf-8-sig"))
                selected = local["save_name"]
            target, saves = bg3_scene.latest_story_save(profiles, selected)
            digest = runner.sha(target)
            if local and digest != local["save_sha256"].lower():
                raise ValueError("BG3 local exact Continue save hash changed")
            cfg.update(bg3_save_name=selected, save_path=str(target), save_sha256=digest,
                       navigation_input="keyboard-and-mouse")
        cfg["lock_files"].extend(str(path) for path in saves)
    if args.game == "mhr":
        saves = sorted((steam / "userdata").glob("*/1446780/remote/win64_save/*.bin"))
        if not saves:
            raise ValueError("Expected Monster Hunter Rise Steam save files")
        cfg["lock_files"].extend(str(path) for path in saves)
        cfg.update(startup_timeout=45, load_timeout=65, run_timeout=132 + args.capture_seconds)
        if args.scene == "title-probe":
            if args.input_mode == "keyboard":
                raise ValueError("The verified Monster Hunter Rise title probe uses the virtual controller")
            helper = (args.controller_path or runner.ROOT / ".local/game-test/xinput-readback.exe").resolve(strict=True)
            if helper.drive.upper() != "D:" or runner.sha(helper) != virtual_controller.VERIFIED_SHA256:
                raise ValueError("Use the qualified local D: XInput helper")
            cfg.update(controller_path=str(helper), navigation_input="controller")
            cfg["lock_files"].append(str(helper))
    if args.game == "mafia-de":
        if args.launch_arg:
            raise ValueError("The verified Mafia direct launch uses its installed EXE without extra arguments")
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER,
                            r"Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders") as key:
            documents = Path(os.path.expandvars(winreg.QueryValueEx(key, "Personal")[0]))
        profile_path = documents / "My Games/Mafia Definitive Edition"
        saves = sorted(path for path in profile_path.rglob("*") if path.is_file()
                       and path.suffix.casefold() in (".sav", ".pf", ".cfg", ".vdf"))
        if not any(path.suffix.casefold() == ".sav" for path in saves):
            raise ValueError("Mafia's installed player-save files are missing")
        modules = [binary / name for name in ("dxgi.dll", "renodx-mafiade.addon64", "nvngx_dlssnr.dll")
                   if (binary / name).is_file()]
        cfg["lock_files"].extend(str(path) for path in [*saves, *modules])
        cfg.update(startup_timeout=55, run_timeout=90 + args.capture_seconds)
    if args.game == "forest":
        import forest_scene

        source = Path(os.environ["USERPROFILE"]) / "AppData/LocalLow/Endnight/SonsOfTheForest"
        settings = source / "SonsGameSettings.cfg"
        save_tree = source / "Saves"
        saves = sorted(path for path in save_tree.rglob("*") if path.is_file())
        if not settings.is_file() or not saves:
            raise ValueError("Forest installed settings or protected save tree missing")
        cfg["lock_files"].extend(str(path) for path in [settings, *saves])
        cfg.update(forest_save_root=str(save_tree), forest_engine_log=str(source / "Player.log"),
                   load_timeout=115, run_timeout=205 + args.capture_seconds)
        if args.scene == "day-00":
            targets = forest_scene.save_inputs(save_tree)
            directory = (args.reference_dir or runner.ROOT / ".local/game-test/forest-reference").resolve(strict=True)
            if directory.drive.upper() != "D:":
                raise ValueError("Forest references must be local to D:")
            forest_scene.load_references(directory)
            cfg.update(reference_dir=str(directory), reference_sha256={
                           name: runner.sha(directory / (name + ".png")) for name in forest_scene.REGIONS},
                       forest_save_sha256={str(path): runner.sha(path) for path in targets},
                       navigation_input="mouse")
    if args.game == "pal7":
        import pal7_scene

        source = Path(os.environ["LOCALAPPDATA"]) / "Pal7/Saved"
        config = source / "Config/WindowsNoEditor/GameUserSettings.ini"
        cfg.update(pal7_engine_log=str(source / "Logs/Pal7.log"), startup_timeout=70)
        if config.is_file():
            cfg["lock_files"].append(str(config))
        if args.scene == "continue-103":
            save = pal7_scene.latest_continue_save(savedir)
            reference_dir = args.reference_dir or runner.ROOT / ".local/game-test/pal7-reference"
            reference = (reference_dir / pal7_scene.CONTINUE_IMAGE).resolve(strict=True)
            if reference.drive.upper() != "D:":
                raise ValueError("PAL7 reference must be local to D:")
            with pal7_scene.reference_image(reference):
                pass
            cfg.update(pal7_save_root=str(savedir), save_path=str(save), save_sha256=runner.sha(save),
                       reference_image=str(reference), reference_sha256=runner.sha(reference),
                       navigation_input="mouse")
    if args.capture_script:
        script = runner.capture_script_path(args.capture_script)
        cfg.update(capture_script=str(script), capture_script_sha256=runner.sha(script))
    return cfg


def verify_write_scope(output):
    root = runner.ROOT.resolve(strict=True)
    tmp = (root / "tmp").resolve(strict=True)
    if root.drive.upper() != "D:" or tmp.parent != root:
        raise ValueError("Expected the actual project tmp directory on D:")
    if not output.resolve().is_relative_to(tmp):
        raise ValueError("Output must remain in this project's D: tmp directory")
    actual = ctypes.create_unicode_buffer(32768)
    length = ctypes.windll.kernel32.GetTempPathW(len(actual), actual)
    for value in (actual.value, *(os.environ.get(key) for key in ("TEMP", "TMP", "TMPDIR"))):
        if not value or not Path(value).resolve(strict=True).is_relative_to(tmp):
            raise ValueError("The task or Windows temporary directory is outside project tmp")
    if not 0 < length < len(actual) or not Path.cwd().resolve().is_relative_to(root):
        raise ValueError("Python cwd or actual Windows temporary path is unverified")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--game", required=True, choices=PROFILES)
    parser.add_argument("--scene", default="window")
    parser.add_argument("--save-name", help="Exact existing BG3 Continue save directory name (otherwise local profile)")
    parser.add_argument("--reference-dir", type=Path)
    parser.add_argument("--bridge-curse-fsr2", action="store_true")
    parser.add_argument("--input-mode", choices=("auto", "controller", "keyboard"), default="auto")
    parser.add_argument("--controller-path", type=Path)
    parser.add_argument("--launch-arg", action="append", default=[])
    parser.add_argument("--candidate-dir", type=Path, help="Require files to match this installed candidate")
    parser.add_argument("--external-addon-path", type=Path, help="Verify an explicitly configured BG3 Vulkan add-on fixture")
    parser.add_argument("--output-root", type=Path, default=runner.ROOT / "tmp/game-test")
    parser.add_argument("--capture-script", type=Path)
    parser.add_argument("--capture-seconds", type=int, default=0)
    parser.add_argument("--preflight", action="store_true")
    args = parser.parse_args()
    if bool(args.capture_script) != bool(args.capture_seconds) or not (
            args.capture_seconds == 0 or 10 <= args.capture_seconds <= 360):
        parser.error("Provide --capture-script and --capture-seconds (10-360) together")
    if args.scene not in ("dead-city", stray_scene.SLOT2_SCENE, "hammerhead-05", "title-probe") and (args.input_mode != "auto" or args.controller_path):
        parser.error("Controller options require a matching game navigation or title-probe scene")
    if args.controller_path and args.input_mode == "keyboard":
        parser.error("--controller-path requires controller or auto input")
    if args.save_name is not None and (args.game, args.scene) != ("bg3-vulkan", "continue-save"):
        parser.error("--save-name applies to BG3 continue-save only")
    if not args.preflight and PROFILES[args.game].get("steam_uri"):
        parser.error("Steam URI entry is preflight-only until launch-request ownership can be verified")
    verify_write_scope(args.output_root)
    context = normal_process.require_normal_context()
    if args.preflight:
        cfg = resolve_target(args)
        cfg.update(filesystem_context=context, capture_outputs=runner.output_lifecycle.game_capture_layout())
        print(json.dumps(cfg, ensure_ascii=False, indent=2))
        return 0
    with runner.runner_lock():
        cfg = resolve_target(args)
        cfg.update(filesystem_context=context)
        if runner.process_inventory(cfg["executable"]):
            raise RuntimeError("An existing game session cannot be adopted")
        output = runner.local_output_root(args.output_root)
        if (args.game, args.scene) in (("bg3-vulkan", "continue-save"), ("mhr", "title-probe"),
                                      ("luto", "main-title")):
            cfg["ocr_executable"] = runner.prepare_ocr(cfg, output)
        out = output / (datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-" + secrets.token_hex(3))
        return runner.run_trials(cfg, out, retries=0)


if __name__ == "__main__":
    sys.exit(main())
