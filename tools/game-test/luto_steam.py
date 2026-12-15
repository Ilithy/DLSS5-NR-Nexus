"""Bind the Steam bootstrapper and the Shipping process to one Luto request."""
from pathlib import Path
import re
import subprocess

import desktop
import runner
import steam_tracking


def require_same_user(*processes):
    """The runner, Steam and the game must use the same Windows SID and session."""
    pids = [item["pid"] for item in processes]
    if not pids or not all(type(pid) is int and pid > 0 for pid in pids):
        raise ValueError("Expected actual Windows PIDs")
    command = """$ErrorActionPreference='Stop'
$sid = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
$session = [Diagnostics.Process]::GetCurrentProcess().SessionId
foreach ($idToCheck in @(%s)) {
    $row = Get-CimInstance Win32_Process -Filter "ProcessId=$idToCheck"
    if ($null -eq $row -or $row.SessionId -ne $session) { exit 1 }
    $owner = Invoke-CimMethod -InputObject $row -MethodName GetOwnerSid
    if ($owner.ReturnValue -ne 0 -or $owner.Sid -ne $sid) { exit 1 }
}""" % ",".join(map(str, pids))
    subprocess.run(runner.PS + [command], capture_output=True, timeout=15, check=True,
                   creationflags=subprocess.CREATE_NO_WINDOW)
    if not all(desktop.same_process(item) for item in processes):
        raise RuntimeError("Process identity changed during the Windows account check")


def broker(cfg):
    if runner.process_inventory(cfg["luto_launcher"]) or runner.process_inventory(cfg["executable"]):
        raise RuntimeError("Existing Luto process cannot be adopted")
    clients = runner.process_inventory(cfg["steam"])
    if len(clients) != 1 or Path(clients[0].get("ExecutablePath") or "") != Path(cfg["steam"]):
        raise RuntimeError("Expected the single registered Steam client")
    pid = clients[0]["ProcessId"]
    info = desktop.process_metrics(pid)
    if not info:
        raise RuntimeError("Steam client disappeared")
    client = dict(pid=pid, created=info["created"], path=clients[0]["ExecutablePath"])
    require_same_user(client)
    return client


def registrations(text, launcher, executable, nonce):
    """Reject duplicate registrations, incomplete records and unrelated launches."""
    pattern = re.compile(r'^\[[^\]]+\] AppID 1729740 adding PID (\d+) as a tracked process "(.*)"$')
    records = {}
    for line in text.splitlines():
        row = pattern.fullmatch(line)
        if not row:
            continue
        for path in (launcher, executable):
            match = re.fullmatch(r'(?:"' + re.escape(path) + r'"|' + re.escape(path) + r')(?:\s+(.*))?',
                                 row[2], re.I)
            if match:
                if path in records:
                    raise RuntimeError("Ambiguous Luto Steam registration")
                records[path] = (int(row[1]), match[1] or "")
    if len(records) != 2:
        return None
    outer, child = records[launcher], records[executable]
    from steam_game import has_flag
    if outer[0] == child[0] or not any(has_flag(args, nonce) for _, args in (outer, child)):
        return None
    return outer[0], child[0]


def find_owned(cfg, launch):
    client = launch["luto_broker"]
    bootstrap, exe = cfg["luto_launcher"], cfg["executable"]
    ids = registrations(steam_tracking.log_delta(launch["steam_log"]), bootstrap, exe, launch["nonce"])
    if not ids or client["pid"] in ids:
        return None
    outer, pid = ids
    leaf, info = runner.steam_launch_parent(pid)
    if (not leaf or not info or leaf["ParentProcessId"] != outer
            or Path(leaf.get("ExecutablePath") or "") != Path(exe) or info["created"] < launch["after"]):
        return None
    parent, birth = runner.steam_launch_parent(outer)
    # The UE bootstrapper may exit before the second log record is flushed.
    # A live launcher additionally has to descend from the original Steam client.
    if parent is not None:
        if (not birth or parent["ParentProcessId"] != client["pid"]
                or Path(parent.get("ExecutablePath") or "") != Path(bootstrap)
                or not launch["after"] <= birth["created"] < info["created"]):
            return None
    elif desktop.process_metrics(outer):
        return None
    owner = dict(pid=pid, created=info["created"], path=leaf["ExecutablePath"], hwnd=0,
                 steam_broker=client, steam_appid=cfg["app_id"], steam_launcher=outer,
                 launcher_created=birth["created"] if birth else None)
    require_same_user(client, owner)
    return owner | dict(termination_authorized=True)
