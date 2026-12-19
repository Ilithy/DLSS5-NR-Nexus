"""Join NVIDIA PCL and Streamline markers to decoded, corrected display events."""

from bisect import bisect_left, bisect_right
from collections import Counter, defaultdict
from math import ceil
from statistics import mean, median


def _distribution(values):
    values = sorted(values)
    n = len(values)
    return dict(n=n, mean_ms=mean(values) if n else None, p50_ms=median(values) if n else None,
                p95_ms=values[ceil(.95 * n) - 1] if n else None, p99_ms=values[ceil(.99 * n) - 1] if n else None)


def _cadence(stamps, scale):
    # Keep presentation order. Sorting corrected timestamps would conceal inversions.
    valid = all(stamps) and all(a < b for a, b in zip(stamps, stamps[1:]))
    gaps = [(b - a) * scale for a, b in zip(stamps, stamps[1:])] if valid else []
    worst = sorted(gaps, reverse=True)[:ceil(.01 * len(gaps))]
    return dict(_distribution(gaps), count=len(stamps), fps=1000 / mean(gaps) if gaps else None,
                one_percent_low=1000 / mean(worst) if worst else None)


def _screen(frame):
    if frame.get("screen_basis") in ("sync_dpc", "nvidia_flip_request"):
        stamp = frame.get("screen_corrected")
        if stamp and stamp >= frame["native"]:
            return stamp
    return None


def _outputs(frames, batches, oob, multiplier, rejected):
    # Marker 22 gives a count, not a display receipt. Each 11/12 pair must contain
    # a single same-thread DXGI Present already linked to a native display event.
    by_thread = defaultdict(list)
    for frame in frames:
        by_thread[frame["tid"]].append(frame)
    stamps = {tid: [f["native"] for f in rows] for tid, rows in by_thread.items()}
    groups, claimed = {}, {}
    reused = set()
    for token, batch in batches.items():
        if len(batch) != 1:
            rejected["ambiguous_batch"] += len(batch)
            continue
        event = batch[0]
        tid, qpc, count = event["tid"], event["qpc"], event["properties"].get("Value")
        if not isinstance(count, int) or count < 1 or (multiplier is not None and multiplier != count):
            rejected["unexpected_count"] += 1
            continue
        markers = oob[token]
        if (len(markers) != 2 * count or markers[0]["qpc"] < qpc
                or any(e["tid"] != tid or e["properties"]["Marker"] != 11 + i % 2
                       for i, e in enumerate(markers))):
            rejected["invalid_oob_pairs"] += 1
            continue
        native = stamps.get(tid, [])
        scans, chains, outputs = [], set(), []
        for start, end in zip(markers[::2], markers[1::2]):
            a, b = start["qpc"], end["qpc"]
            i = bisect_left(native, a)
            if bisect_right(native, b) != i + 1:
                rejected["missing_or_ambiguous_output"] += 1
                break
            frame = by_thread[tid][i]
            if not a <= (frame.get("dxgi_start") or 0) <= frame["native"] <= (frame.get("dxgi_end") or 0) <= b:
                rejected["unmatched_dxgi"] += 1
                break
            scan = _screen(frame)
            if scan is None or (scans and scan <= scans[-1]):
                rejected["unknown_or_reversed_screen"] += 1
                break
            chains.add(frame.get("swapchain"))
            scans.append(scan)
            outputs.append((tid, i))
        else:
            if len(chains) != 1 or not all(chains):
                rejected["mixed_swapchains"] += 1
                continue
            for output in outputs:
                if output in claimed:
                    reused.update((token, claimed[output]))
                claimed[output] = token
            groups[token] = dict(token=token, batch_qpc=qpc, screens=scans)
    for token in reused:
        rejected["reused_output"] += 1
        del groups[token]
    return groups


_STAGES = ("simulation", "simulation_end", "submit", "submit_end", "present", "present_end")
_HOST = ("SleepBeginQpc", "SleepEndQpc", "SubmitStartQpc", "ProxyPresentBeginQpc", "ProxyPresentEndQpc")
_SPANS = (
    ("simulation", "simulation", "simulation_end"),
    ("submit", "submit", "submit_end"),
    ("present", "present", "present_end"),
    ("simulation_to_submit", "simulation", "submit"),
    ("simulation_to_base", "simulation", "base"),
    ("submit_to_base", "submit", "base"),
    ("present_to_first", "present", "first"),
    ("present_to_base", "present", "base"),
    ("present_to_batch", "present", "batch"),
    ("oob_submit", "oob_start", "oob_end"),
    ("batch_to_first", "batch", "first"),
    ("batch_to_base", "batch", "base"),
    ("first_to_base", "first", "base"),
    ("sleep", "SleepBeginQpc", "SleepEndQpc"),
    ("sleep_end_to_submit", "SleepEndQpc", "SubmitStartQpc"),
    ("sleep_end_to_base", "SleepEndQpc", "base"),
    ("proxy_present", "ProxyPresentBeginQpc", "ProxyPresentEndQpc"),
    ("proxy_to_base", "ProxyPresentBeginQpc", "base"),
)


def _timeline(group, stages, hosts, scale, rejected):
    """Only use unique stage markers. The async writer can start before proxy return."""
    times = {}
    for i, name in enumerate(_STAGES):
        if len(stages[i]) == 1:
            times[name] = stages[i][0]
        elif stages[i]:
            rejected["ambiguous_" + name] += 1
    ordered = list(times.values())
    if any(a > b for a, b in zip(ordered, ordered[1:])):
        rejected["reversed_stages"] += 1
        times.clear()
    if len(stages[9]) == len(stages[10]) == 1:
        times.update(oob_start=stages[9][0], oob_end=stages[10][0])
    if len(hosts) == 1:
        host = hosts[0]
        times.update({k: host[k] for k in _HOST if host.get(k)})
        group.update(epoch=host.get("Epoch"), sequence=host.get("Sequence"), early_reflex=host.get("EarlyReflex"))
    elif hosts:
        rejected["ambiguous_host"] += 1
    times.update(batch=group["batch_qpc"], first=group["screens"][0], base=group["screens"][-1])
    group["qpc"] = times
    spans = {}
    for key, first, last in _SPANS:
        if first in times and last in times:
            if times[last] >= times[first]:
                spans[key] = (times[last] - times[first]) * scale
            else:
                rejected["reversed_" + key] += 1
    group["ms"] = spans


def _routed_probes(senders, route, pings, hosts, groups):
    """Join only the private thread stream with explicit DEV delivery receipts."""
    threads = [target for _, msg, target in senders if target and msg is None]
    if (len(senders) != 2 or len(threads) != 1
            or not any(msg and target is None for _, msg, target in senders)):
        return {}

    echoes = {token: (q, tid) for q, token, tid in pings}
    calls = Counter(e["properties"].get("Token") for e in route if e["name"] == "StreamlineLatencyPing")
    sources = Counter((h.get("Epoch"), h.get("Sequence")) for rows in hosts.values() for h in rows)
    found = {}
    posts, removals = [], []
    for e in sorted(route, key=lambda row: row["qpc"]):
        if e["name"] == "PCLStatsInput":
            posts.append(e["qpc"])
            continue
        if e["name"] == "StreamlineWindowInput":
            removals.append(e)
            continue

        # Only a private call closes this interval. A game M8 can occur in
        # the middle, and two queued messages have no per-message identity.
        sent = posts[0] if len(posts) == 1 else None
        taken = removals[0] if len(removals) == 1 else None
        posts, removals = [], []
        p = e["properties"]
        token = p.get("Token")
        group = groups.get(token)
        if (sent is None or not taken or not group or calls[token] != 1
                or token not in echoes or len(hosts[token]) != 1 or p.get("Result") != 0):
            continue
        echo, tid = echoes[token]
        removal = taken["properties"]
        source = removal.get("Epoch"), removal.get("PingSource")
        host = hosts[token][0]
        stamps = group["qpc"]
        if (removal.get("PingThread") != threads[0] or removal.get("Message") != 0
                or not all(source) or source != (p.get("Epoch"), p.get("Sequence"))
                or source != (group["epoch"], group["sequence"]) or sources[source] != 1
                or not host.get("Confirmed") or host.get("Result") != 0 or host.get("Reported") != len(group["screens"])
                or tid != e["tid"] or not sent < taken["qpc"] < echo <= e["qpc"] < group["batch_qpc"]
                or "simulation" not in stamps or "simulation_end" not in stamps
                or not stamps["simulation"] <= echo <= e["qpc"] <= stamps["simulation_end"]):
            continue
        found[token] = dict(input_qpc=sent, ping_thread=threads[0], removed_qpc=taken["qpc"])
    return found


def analyze(frames, events, pcl, periods, hz, *, multiplier=None):
    """Reduce one PID/HWND and one QPC trace after the caller checks identity and ETW loss.

    frames are uniquely attributed native presents with DXGI bounds and corrected
    screen QPC. events and pcl use the decoded TraceLogging shape (name, pid,
    tid, qpc, properties). Periods use half-open QPC bounds start/end. Select
    latency by marker 8, output batches by marker 22 and display cadence by
    native Present. Last-in-batch is the SL base position, not a pixel test.
    With two senders, only a verified private thread route can supply latency
    samples. Game echoes remain in the totals and are not directly comparable.
    """
    if hz <= 0:
        raise ValueError("QPC frequency must be positive")
    scale = 1000 / hz
    frames = sorted(frames, key=lambda row: row["native"])
    inputs, pings, route, game_posts = [], [], [], []
    batches, oob, hosts = defaultdict(list), defaultdict(list), defaultdict(list)
    stages = defaultdict(lambda: defaultdict(list))
    pids, senders = set(), set()
    for e in sorted(pcl, key=lambda row: row["qpc"]):
        pids.add(e["pid"])
        p = e["properties"]
        marker = p.get("Marker")
        if e["name"] == "PCLStatsInput":
            inputs.append(e["qpc"])
            senders.add((e["tid"], p.get("MsgId"), p.get("IdThread")))
            if p.get("IdThread"):
                route.append(e)
            elif p.get("MsgId"):
                game_posts.append(e["qpc"])
        elif marker == 8:
            pings.append((e["qpc"], p["FrameID"], e["tid"]))
        elif marker == 22:
            batches[p["FrameID"]].append(e)
        elif marker in (11, 12):
            oob[p["FrameID"]].append(e)
        elif marker in (0, 1, 2, 3, 4, 5, 9, 10):
            stages[p["FrameID"]][marker].append(e["qpc"])
    for e in events:
        if e["name"] == "StandaloneXeFGStreamline":
            pids.add(e["pid"])
            hosts[e["properties"]["Token"]].append(e["properties"])
        elif (e["name"] == "StreamlineLatencyPing"
              or (e["name"] == "StreamlineWindowInput" and e["properties"].get("PingThread"))):
            pids.add(e["pid"])
            route.append(e)
    if len(pids) > 1:
        raise ValueError("Mixed PCL or Streamline processes")

    rejected = Counter()
    groups = _outputs(frames, batches, oob, multiplier, rejected)
    for token, group in groups.items():
        _timeline(group, stages[token], hosts[token], scale, rejected)

    # PCLStatsInput has no FrameID. Never pick the closest sender.
    private = _routed_probes(senders, route, pings, hosts, groups)
    samples = []
    previous = -1
    ping_counts = Counter(token for _, token, _ in pings)
    for ping, token, _ in pings:
        i = bisect_right(inputs, previous)
        previous = ping
        group = groups.get(token)
        routed = private.get(token)
        if len(senders) > 1 and not routed:
            rejected["multiple_input_senders"] += 1
        elif ping_counts[token] != 1:
            rejected["ambiguous_ping"] += 1
        elif not routed and bisect_left(inputs, ping) != i + 1:
            rejected["missing_or_ambiguous_input"] += 1
        elif not group or ping >= group["batch_qpc"]:
            rejected["no_subsequent_group"] += 1
        else:
            sent = routed["input_qpc"] if routed else inputs[i]
            samples.append(dict(token=token, input_qpc=sent, ping_qpc=ping,
                                input_to_ping=(ping - sent) * scale,
                                input_to_outputs=[(q - sent) * scale for q in group["screens"]],
                                input_to_base=(group["screens"][-1] - sent) * scale,
                                ping_to_base=(group["screens"][-1] - ping) * scale))
            if routed:
                samples[-1].update(routed)
                # Describe competing sends without reassigning the private probe.
                first = bisect_right(game_posts, sent)
                count = bisect_left(game_posts, ping) - first
                samples[-1].update(intervening_game_inputs=count,
                                   game_input_delta_ms=(game_posts[first] - sent) * scale if count == 1 else None)

    windows = {}
    for period in periods:
        name, lo, hi = period["name"], period["start"], period["end"]
        if name in windows or hi <= lo:
            raise ValueError("Periods require unique names and increasing bounds")
        active = [e for rows in batches.values() for e in rows if lo <= e["qpc"] < hi]
        matched = [g for g in groups.values() if lo <= g["batch_qpc"] < hi]
        linked = [s for s in samples if lo <= s["ping_qpc"] < hi]
        base = [groups[t]["screens"][-1] if t in groups else None
                for t in (e["properties"]["FrameID"] for e in active)]
        window = dict(batches=len(active), groups=len(matched), linked=len(linked),
                      multipliers=dict(Counter(str(len(g["screens"])) for g in matched)),
                      inputs=bisect_left(inputs, hi) - bisect_left(inputs, lo),
                      pings=sum(lo <= q < hi for q, _, _ in pings),
                      display=_cadence([_screen(f) for f in frames if lo <= f["native"] < hi], scale),
                      base=_cadence(base, scale))
        for key, _, _ in _SPANS:
            window[key] = _distribution(g["ms"][key] for g in matched if key in g["ms"])
        for key in ("input_to_ping", "input_to_base", "ping_to_base"):
            window[key] = _distribution(s[key] for s in linked)
        window["input_to_outputs"] = {
            str(size): [_distribution(s["input_to_outputs"][i] for s in linked if len(s["input_to_outputs"]) == size)
                        for i in range(size)]
            for size in sorted({len(s["input_to_outputs"]) for s in linked})}
        windows[name] = window
    counts = dict(inputs=len(inputs), pings=len(pings), linked=len(samples), groups=len(groups),
                  batches=sum(map(len, batches.values())), unbatched_oob_tokens=len(oob.keys() - batches.keys()))
    return dict(qpc_frequency=hz, counts=counts, rejected=dict(rejected), periods=windows,
                groups=list(groups.values()), samples=samples)
