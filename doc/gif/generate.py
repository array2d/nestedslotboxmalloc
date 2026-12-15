from dataclasses import dataclass, replace
from functools import cache
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


@dataclass(frozen=True)
class Arena:
    entrance: str = "Absent"
    objects: str = ""
    lock: str = "None"
    protected: str = "0"
    bound: str = "Inactive"


empty = Arena()
building = replace(empty, entrance="Building", lock="Root")
initialized = replace(building, objects="A", bound="61 slots")
published = replace(initialized, entrance="Open", lock="None", protected="None")
two_objects = replace(published, objects="AB")
three_objects = replace(two_objects, objects="ABC")
fragmented = replace(two_objects, bound="Unknown")
vacant = replace(fragmented, objects="B", protected="488")
closing = replace(vacant, entrance="Closed")
detached = replace(closing, entrance="Absent", bound="Inactive", protected="None")
reused = replace(detached, entrance="Open", bound="63 slots", objects="BD")

allocation = [
    (empty, "Size the request", "A needs 23 bytes. Three 8-byte slots reserve 24 bytes.",
     "Borrow a shared access record and protect the initial offset."),
    (building, "Choose root slot 0", "No leaf is open. Take the root lock and select the lowest free slot.",
     "The first leaf fits inside the root record. Its entrance stays closed."),
    (initialized, "Initialize the unpublished leaf", "Place A at the high end. Clear free bits 61 to 63 and mark start 61.",
     "The free prefix contains 61 slots. No other traversal can enter yet."),
    (published, "Publish the child", "Reserve root slot 0, set its child bit and open the entrance.",
     "Unlock the root. A starts at 0 × 512 + 61 × 8 = 488 bytes."),
    (replace(published, lock="Root", protected="488"), "Choose a wider slot for B", "B needs 600 bytes. That takes 75 small slots, above the limit of 63.",
     "Lock the root and find two adjacent 512-byte slots."),
    (two_objects, "Place B in the root", "Root slots 62 and 63 reserve 1,024 bytes. Only slot 62 starts B.",
     "Unlock the root. B starts at 62 × 512 = 31,744 bytes."),
    (replace(two_objects, lock="Leaf", protected="0"), "Try the open leaf for C", "C needs 8 bytes. The prefix bound allows a one-slot request.",
     "Protect slot 0 and check the entrance. Skip the leaf if its lock is busy."),
    (three_objects, "Return offset 480", "Claim slot 60 under the leaf lock. Publish its start and unlock.",
     "60 slots remain free. The one-word bound of 61 is still safe."),
]

release = [
    (replace(three_objects, protected="480"), "Locate C by its offset", "The caller has finished using C. Protect 480 and read root slot 0.",
     "Follow the open entrance to leaf slot 60 without locking the root."),
    (replace(three_objects, protected="480", lock="Leaf"), "Find the end of C", "Wait for the leaf lock. Start 61 marks the next object, A.",
     "C spans [60, 61), so release exactly one slot."),
    (fragmented, "Keep a nonempty leaf", "Invalidate the prefix bound, clear start 60 and restore free bit 60.",
     "Unlock the leaf. A remains live, so the root stays untouched."),
    (replace(fragmented, protected="488", lock="Leaf"), "Release the last object", "Protect offset 488 and lock the leaf. A runs from slot 61 to the end.",
     "Clear start 61 and restore free bits 61 to 63."),
    (vacant, "Unlock the empty leaf", "All 64 slots are free. Allocators skip this empty non-root box.",
     "Only an empty box requires walking back to its parent."),
    (closing, "Close the entrance and wait", "Root slot 0 is still reserved. Check the other registered records.",
     "Wait for other traversals inside [0, 512). Neither box lock is held."),
    (replace(closing, lock="Root"), "Detach under the root lock", "Other traversals have left. Lock the root and remove the child link.",
     "The leaf is inline, so the root keeps its pool record."),
    (detached, "Restore root slot 0", "The slot is free again. Unlock the root and return the access record.",
     "B still owns its two slots. Reclamation never moves application data."),
    (reused, "Reuse the interval", "A later 8-byte request builds a fresh leaf with D in slot 63.",
     "D starts at 504. A released offset no longer identifies a live object."),
]

ink, muted, blue, orange = "#102C48", "#48637C", "#1759AC", "#A44012"
teal, gold = "#007567", "#FFA84B"
object_colors = {"A": orange, "B": "#743617", "C": teal, "D": teal, "Leaf": blue}
font_directory = Path("/System/Library/Fonts/Supplemental")


@cache
def font(size, bold):
    if font_directory.exists():
        return ImageFont.truetype(str(font_directory / ("Arial Bold.ttf" if bold else "Arial.ttf")), size)
    return ImageFont.truetype("DejaVuSans-Bold.ttf" if bold else "DejaVuSans.ttf", size)


def draw_frame(name, steps, index, progress):
    arena, title, first, second = steps[index]
    image = Image.new("RGB", (1120, 650), "#F6F9FC")
    draw = ImageDraw.Draw(image)

    def label(x, y, value, size=21, color=ink, bold=False, anchor="lm", width=1060):
        face = font(size, bold)
        assert draw.textlength(value, face) <= width, value
        draw.text((x, y), value, font=face, fill=color, anchor=anchor)

    def panel(x, y, right, bottom, color, radius=12):
        draw.rounded_rectangle((x, y, right, bottom), radius, color)

    draw.rectangle((0, 0, 1120, 92), ink)
    label(32, 30, "NESTED SLOT BOXES     /     " + name, 18, "#A9D5FF", True)
    label(32, 63, title, 30, "white", True)
    label(1086, 48, f"{index + 1:02}  /  {len(steps):02}", 25, "white", True, "rm")
    draw.rectangle((0, 88, 1120 * (index + progress) / len(steps), 93), gold)
    panel(24, 114, 405, 492, "#E3EFFF")
    panel(421, 114, 1096, 492, "#FFF0DD")
    label(46, 149, "HEAD", 27, blue, True)
    label(382, 149, "nodehead", 20, blue, True, "rm")
    label(445, 149, "BODY", 27, orange, True)
    label(1072, 149, "nodebody   /   32 KiB", 20, orange, True, "rm")
    values = [("Box lock", arena.lock), ("Protected offset", arena.protected),
              ("Leaf entrance", arena.entrance), ("Prefix bound", arena.bound)]
    for row, (field, value) in enumerate(values):
        y = 205 + row * 53
        panel(39, y - 22, 390, y + 22, "white", 7)
        label(52, y, field, 20, muted)
        label(377, y, value, 20, orange if value in ("Root", "Leaf", "Closed") else blue, True, "rm")

    starts = [str(slot) for slot, key in [(60, "C"), (61, "A"), (63, "D")] if key in arena.objects]
    free = 64 - sum(count for key, count in [("A", 3), ("C", 1), ("D", 1)] if key in arena.objects)
    leaf_present = arena.entrance != "Absent"
    label(49, 422, "Leaf starts", 19, muted)
    label(378, 422, ", ".join(starts) or "None", 21, blue, True, "rm")
    label(49, 458, "Free leaf slots", 19, muted)
    label(378, 458, str(free) if leaf_present else "Inactive", 21, blue, True, "rm")

    previous = steps[max(0, index - 1)][0]
    def occupants(state, level):
        if level == "Root":
            root = {62: "B", 63: "B"} if "B" in state.objects else {}
            if state.entrance != "Absent":
                root[0] = "Leaf"
            return root
        return {slot: key for slot, key in ((60, "C"), (61, "A"), (62, "A"), (63, "A"), (63, "D"))
                if key in state.objects}

    def slots(level, y, active):
        members = occupants(arena, level)
        previous_members = occupants(previous, level)
        for column, number in enumerate([0, 1, "...", 59, 60, 61, 62, 63]):
            x = 445 + 79 * column
            key = members.get(number)
            panel(x, y, x + 73, y + 65, object_colors.get(key, "white" if active else "#EADFCF"), 6)
            color = "white" if key else muted
            label(x + 36, y + 18, str(number), 17, color, False, "mm")
            label(x + 36, y + 44, key or ("free" if active and number != "..." else ""), 19, color, True, "mm")
            if previous_members.get(number) != key or (level == "Root" and number == 0 and previous.entrance != arena.entrance):
                draw.line((x + 3, y + 62, x + 3 + 67 * progress, y + 62), gold, 5)
        if arena.lock == level:
            draw.rounded_rectangle((439, y - 6, 1077, y + 71), 10, outline=blue, width=3)

    label(445, 198, "Root   /   64 × 512 bytes", 21, orange, True)
    slots("Root", 222, True)
    if arena.entrance == "Open":
        draw.line((481, 291, 481, 335, 502, 335), blue, 3)
        draw.polygon([(500, 328), (512, 335), (500, 342)], blue)
        draw.ellipse((476, 291 + int(progress * 36), 486, 301 + int(progress * 36)), blue)
    elif leaf_present:
        draw.line((481, 291, 481, 335), muted, 3)
        draw.line((462, 335, 500, 335), orange, 6)
    label(527, 335, "Slot 0   /   64 × 8 bytes" if leaf_present else "Slot 0   /   no child", 21, orange, True)
    slots("Leaf", 363, leaf_present)
    label(445, 461, "Requested (occupied) bytes", 17, muted)
    label(1070, 461, "A 23 (24)     B 600 (1024)     C, D 8 (8)", 18, orange, True, "rm")
    panel(24, 512, 1096, 628, ink)
    label(48, 548, first, 23, "white", True, width=1024)
    label(48, 590, second, 22, "#C6E2FF", width=1024)
    return image


def generate(name, steps):
    frames = []
    durations = []
    for index in range(len(steps)):
        for tick in range(1, 9):
            frames.append(draw_frame(name, steps, index, tick / 8).quantize(128))
            durations.append(110 if tick < 8 else 3950)
    frames[0].save(Path(__file__).with_name(name + ".gif"), save_all=True,
                   append_images=frames[1:], duration=durations, loop=0, optimize=True)


if __name__ == "__main__":
    generate("malloc", allocation)
    generate("free", release)
