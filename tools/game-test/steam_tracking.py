"""Read fresh Steam launch progress and AppID ownership records."""
import os
from pathlib import Path
import re


def log_start(steam_exe, name="gameprocess_log.txt"):
    logfile = Path(steam_exe).parent / "logs" / name
    with logfile.open("rb") as stream:
        identity = os.fstat(stream.fileno())
    return dict(path=str(logfile), file_id=[identity.st_dev, identity.st_ino],
                offset=identity.st_size)


def log_delta(marker):
    """Return only complete rows added to the original log during this launch."""
    with Path(marker["path"]).open("rb") as stream:
        info = os.fstat(stream.fileno())
        size = info.st_size - marker["offset"]
        if ([info.st_dev, info.st_ino] != marker["file_id"] or not 0 <= size <= 1 << 20):
            raise RuntimeError("Steam log rotated or exceeded its startup window")
        stream.seek(marker["offset"])
        data = stream.read(size)
    return data[:data.rfind(b"\n") + 1].decode("utf-8", "replace")


def launch_progress(marker, steam, app_id, nonce):
    """A launch action can hold protection, but never identifies a process."""
    request = re.compile(r'^ExecCommandLine:\s+"?"?' + re.escape(str(steam))
                         + r'"?\s+-applaunch\s+' + re.escape(app_id) + r'(?=[\s"]|$)', re.I)
    argument = re.compile(r'(?<!\S)(?:"' + re.escape(nonce) + r'"|' + re.escape(nonce)
                          + r')(?=\s|"?$)', re.I)
    action = re.compile(r'^GameAction \[AppID ' + re.escape(app_id)
                        + r', ActionID (\d+)\] : LaunchApp changed task to (\w+) with ".*"$')
    requested = False
    progress = None
    for line in log_delta(marker).splitlines():
        row = line.partition("] ")[2].strip()
        if command := request.match(row):
            if requested:
                raise RuntimeError("Concurrent Steam requests for this AppID")
            args = row[command.end():].lstrip()
            requested = argument.match(args) is not None and len(argument.findall(args)) == 1
        elif requested and (event := action.match(row)):
            if progress and progress["action_id"] != event[1]:
                raise RuntimeError("Ambiguous Steam LaunchApp action")
            progress = dict(action_id=event[1], task=event[2])
    if requested and progress is None:
        return dict(action_id=None, task="AwaitingAction")
    return progress


def new_tracking_record(marker, app_id, pid, required_argument):
    """Only a complete row appended to the same log after this request counts."""
    with Path(marker["path"]).open("rb") as stream:
        identity = os.fstat(stream.fileno())
        if ([identity.st_dev, identity.st_ino] != marker["file_id"]
                or identity.st_size < marker["offset"]):
            raise RuntimeError("Steam process log rotated during the startup window")
        stream.seek(marker["offset"])
        records = stream.read(1024 * 1024).splitlines(keepends=True)
    exact = re.compile(r"\bAppID " + re.escape(app_id) + r" adding PID " + str(pid)
                       + r" as a tracked process(?:\s|$)")
    argument = re.compile(r'(?<![^\s"])' + re.escape(required_argument) + r'(?=[\s"]|$)',
                          re.IGNORECASE)
    for block in records:
        if not block.endswith(b"\n"):
            break
        line = block.decode("utf-8", errors="replace").rstrip("\r\n")
        if exact.search(line) and argument.search(line):
            return line
    return None
