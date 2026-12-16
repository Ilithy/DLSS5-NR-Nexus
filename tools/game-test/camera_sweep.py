"""Capture a bounded large turn and reversal using the protected game runner."""
from pathlib import Path
import sys
import time

import desktop
import runner
from static_capture import context, read
from stray_scene import SLOT2_SCENE


def verify_scene(out, owner):
    target = read(out / "target.json")
    steam_scene = target.get("steam_scene")
    if not steam_scene:
        # The fixed Witcher 3 smoke only releases capture after its exact save.
        if target.get("game") == "witcher3" and target.get("scenario") == "smoke":
            return
        raise ValueError("Camera capture requires an already verified gameplay scene")
    if steam_scene not in ("continue", "dead-city", SLOT2_SCENE, "hammerhead-05", "continue-103", "day-00", "continue-save"):
        raise ValueError("Camera capture needs a confirmed gameplay scene, not a window or title probe")
    scene = read(out / "scene.json")
    identity = scene["identity"]
    if any(owner.get(key) != identity.get(key) for key in ("pid", "hwnd", "created", "path")):
        raise RuntimeError("Camera scene does not belong to this capture window")
    if steam_scene == "continue":
        api = {"bridge-curse-dx11": "d3d11", "bridge-curse-dx12": "d3d12"}.get(target.get("game"))
        if api and scene.get("api") == api and scene.get("evidence") == "known_checkpoint":
            return
    elif steam_scene == SLOT2_SCENE:
        if (target.get("game") == "stray" and scene.get("scene") == SLOT2_SCENE and scene.get("slot") == 2
                and target.get("save_sha256") and scene.get("saved_file_sha256") == target["save_sha256"]):
            return
    elif scene.get("scene") == steam_scene:
        return
    raise RuntimeError("Camera capture has no matching confirmed saved scene")


def capture(run, *, now=time.monotonic, sleep=time.sleep):
    out, owner, _, remaining = context(run, __file__, static_budget=False)
    if remaining < 8:
        raise TimeoutError("Camera capture needs at least eight seconds left in the protected hold")
    verify_scene(out, owner)
    deadline = now() + remaining - 2
    directory = out / runner.output_lifecycle.CAPTURE_REVIEW
    directory.mkdir(exist_ok=True)
    if directory.resolve(strict=True).parent != out:
        raise ValueError("Camera review directory must stay inside this run")
    snapshots, inputs = [], []

    def check():
        if now() >= deadline or (out / "capture-cancel.json").is_file():
            raise RuntimeError("Protected camera capture cancelled or past its own deadline")
        desktop.require_foreground(owner, "camera sweep")

    def snapshot(label):
        check()
        filename = "camera-" + label + ".jpg"
        before = time.perf_counter_ns()
        metrics = desktop.capture(owner, directory / filename, activate=False)
        snapshots.append(dict(file=filename, qpc_before_ns=before, qpc_after_ns=time.perf_counter_ns(),
                              metrics=metrics))

    def turn(dx):
        for _ in range(3):
            check()
            before = time.perf_counter_ns()
            desktop.move_camera(owner, dx, 0)
            inputs.append(dict(dx=dx, qpc_before_ns=before, qpc_after_ns=time.perf_counter_ns()))
            sleep(.07)

    snapshot("before")
    turn(180)
    snapshot("turned")
    turn(-180)
    snapshot("reversed")
    check()
    runner.dump(out / "camera-sweep.json", dict(identity=owner, images=snapshots, inputs=inputs))
    runner.dump(out / "capture-complete.json", {"pid": owner["pid"], "completed": True})


if __name__ == "__main__":
    capture(Path(sys.argv[1]))
