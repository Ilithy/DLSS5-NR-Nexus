"""State-gated Stray navigation ported from the successful Dead City runs."""
import math
from pathlib import Path
from statistics import median
import struct
import time

from PIL import Image, ImageStat

# At a normalized 1280×720, the masks isolate the focused menu controls and
# the stable landmarks in the Slot 1 save. Use references from the same scene,
# language, menu layout and display mode as the run.
REGIONS = {
    "start-game": (((595, 548, 687, 645), .98),),
    "slot": (((565, 109, 712, 143), .75), ((111, 418, 439, 434), .80)),
    "continue": (((231, 481, 322, 581), .78), ((565, 109, 712, 143), .75)),
    "gameplay": (((284, 194, 976, 588), .73),),
}


DEAD_CITY = "/Game/Map/_MainGame/02_DeadCity/DeadCity_ZONE"
INSIDE_WALL = "/Game/Map/_MainGame/01_InsideTheWall/InsideTheWall_ZONE"
SLOT2_SCENE = "inside-wall-slot-2"
SLOT2_IMAGES = {
    "start-game": "slot2-title.png",
    "left-focus": "slot2-left-focus.png",
    "middle-focus": "slot2-middle-focus.png",
    "continue": "slot2-continue.png",
    "gameplay": "slot2-actual-unpaused.png",
    "menu-prompts": "slot2-continue.png",
}
_SAVE_HEADING = REGIONS["slot"][0]
SLOT2_REGIONS = {
    "start-game": REGIONS["start-game"],
    "left-focus": (_SAVE_HEADING,),
    "middle-focus": (_SAVE_HEADING, ((470, 197, 548, 231), .80), ((471, 437, 523, 460), .80)),
    "continue": (((596, 481, 687, 581), .78), _SAVE_HEADING),
    # Side landmarks avoid the moving cats. The common A/B menu prompts in the
    # Continue reference also identify the overlay on the real paused negative.
    "gameplay": (((224, 144, 524, 337), .80), ((724, 160, 1043, 393), .80)),
    "menu-prompts": (((1059, 665, 1148, 700), .80), ((1163, 665, 1257, 700), .80)),
}
_CARD_COLUMNS = ((110, 439), (475, 805), (841, 1169))


def saved_zone(path):
    """The GVAS ZoneName identifies the reviewed save; pixels confirm gameplay."""
    data = Path(path).read_bytes()
    marker = b"\x09\x00\x00\x00ZoneName\x00\x0d\x00\x00\x00NameProperty\x00"
    offset = data.find(marker) + len(marker)
    if data[:4] != b"GVAS" or offset < len(marker) or offset + 13 > len(data):
        raise ValueError("Stray save lacks the supported GVAS ZoneName property")
    size, index, guid, length = struct.unpack_from("<IIBi", data, offset)
    value = data[offset + 13:offset + 13 + length]
    if index or guid or not 2 <= length <= 1024 or size != 4 + length or len(value) != length or value[-1] != 0:
        raise ValueError("Stray save ZoneName property is malformed")
    return value[:-1].decode("utf-8")


def image(path):
    with Image.open(path) as original:
        return original.convert("L").resize((1280, 720), Image.Resampling.LANCZOS)


def vector(frame, roi):
    data = frame.crop(roi).resize((64, 24), Image.Resampling.BILINEAR).tobytes()
    mean = sum(data) / len(data)
    centered = [value - mean for value in data]
    norm = math.sqrt(sum(value * value for value in centered))
    return [value / norm for value in centered] if norm > 1e-6 else centered


def scores(stage, frame, reference, *, regions=REGIONS):
    return [sum(left * right for left, right in zip(vector(frame, roi), expected))
            for (roi, _), expected in zip(regions[stage], reference, strict=True)]


def load_references(directory, *, regions=REGIONS, images=None):
    states = {}
    for stage, masks in regions.items():
        name = images[stage] if images is not None else stage + ".png"
        with image(Path(directory) / name) as reference:
            states[stage] = [vector(reference, roi) for roi, _ in masks]
        if not all(any(channel) for channel in states[stage]):
            raise ValueError("Missing structure in Stray reference: " + stage)
    return states


def matches(stage, frame, references, minimum=0, *, regions=REGIONS):
    result = scores(stage, frame, references[stage], regions=regions)
    return all(score >= max(minimum, threshold)
               for score, (_, threshold) in zip(result, regions[stage], strict=True)), result


def load_slot2_references(directory):
    return load_references(directory, regions=SLOT2_REGIONS, images=SLOT2_IMAGES)


def matches_slot2(stage, frame, references):
    qualified, result = matches(stage, frame, references, regions=SLOT2_REGIONS)
    if stage in ("left-focus", "middle-focus", "continue"):
        borders = [min(max(median(frame.crop((x0 + 20, y, x1 - 20, y + 1)).tobytes())
                           for y in range(top, bottom)) for top, bottom in ((239, 245), (425, 432)))
                   for x0, x1 in _CARD_COLUMNS]
        card = 0 if stage == "left-focus" else 1
        heading_dark, heading_light = frame.crop(_SAVE_HEADING[0]).getextrema()
        heading_contrast = heading_light - heading_dark
        focus_gap = borders[card] - max(border for index, border in enumerate(borders) if index != card)
        # Measure separation between all three borders on this frame's scale.
        qualified = qualified and focus_gap > .22 * heading_contrast
        result.extend(borders)
        if stage == "continue":
            # The matching Continue must have a filled highlight, not just bright text.
            fill = median(frame.crop((616, 493, 664, 514)).tobytes())
            surround = max(median(frame.crop(roi).tobytes())
                           for roi in ((598, 493, 610, 514), (672, 493, 683, 514)))
            qualified = qualified and fill - surround > .50 * heading_contrast
        else:
            button_roi, threshold = SLOT2_REGIONS["continue"][0]
            if card == 0:
                button_roi = REGIONS["continue"][0][0]
            button_score = sum(a * b for a, b in zip(vector(frame, button_roi), references["continue"][0], strict=True))
            qualified = qualified and button_score < threshold
            result.append(button_score)
    elif stage == "gameplay":
        prompts = scores("menu-prompts", frame, references["menu-prompts"], regions=SLOT2_REGIONS)
        qualified = qualified and all(score < threshold for score, (_, threshold)
                                      in zip(prompts, SLOT2_REGIONS["menu-prompts"], strict=True))
        result.extend(prompts)
    return qualified, result


def navigate_slot2(references, observe, press, record, seconds, *, tick=time.monotonic, sleep=time.sleep):
    """Prove each Stray menu step and the unpaused Slot 2 view before capture."""
    deadline = tick() + seconds
    previous_title = None
    for stage, button in (("start-game", "A"), ("left-focus", "RIGHT"), ("middle-focus", "A"),
                          ("continue", "A"), ("gameplay", None)):
        stable = 0
        while tick() < deadline:
            with observe() as frame:
                qualified, result = matches_slot2(stage, frame, references)
                if stage == "start-game" and qualified:
                    # Normalized correlation also matches during fade-in. Compare
                    # adjacent frames so a consistently dim title remains valid.
                    stats = ImageStat.Stat(frame.crop(SLOT2_REGIONS[stage][0][0]))
                    title = stats.mean[0], stats.stddev[0]
                    if previous_title and not all(math.isclose(a, b, rel_tol=.05)
                                                  for a, b in zip(previous_title, title)):
                        stable = 0
                    previous_title = title
                stable = stable + 1 if qualified else 0
                if stable >= 2:
                    record(stage, frame, result)
                    break
            sleep(.35)
        else:
            raise TimeoutError("Stray Slot 2 scene never confirmed: " + stage)
        if button is not None:
            press(button)


def navigate(references, observe, confirm, record, seconds, *, tick=time.monotonic, sleep=time.sleep):
    """Run the real entry's menu sequence; advance only on consecutive frame matches."""
    deadline = tick() + seconds
    previous, pressed_at = None, 0
    for stage in REGIONS:
        stable, retried_previous = 0, False
        while tick() < deadline:
            with observe() as frame:
                qualifies, result = matches(stage, frame, references)
                if stage == "slot" and scores("continue", frame, references["continue"])[0] >= .78:
                    qualifies = False
                stable = stable + 1 if qualifies else 0
                if stable >= 2:
                    record(stage, frame, result)
                    break
                if (not qualifies and previous and not retried_previous and tick() - pressed_at >= 3
                        and matches(previous, frame, references, minimum=.95)[0]):
                    # A confirmed unchanged prior screen may have missed its one
                    # key press. Never retry against an unknown/transitional screen.
                    confirm()
                    retried_previous = True
            sleep(.35)
        else:
            raise TimeoutError("Stray scene never confirmed: " + stage)
        if stage != "gameplay":
            confirm()
            pressed_at = tick()
        previous = stage
