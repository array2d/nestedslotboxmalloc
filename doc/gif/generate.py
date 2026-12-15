from dataclasses import dataclass, replace
from functools import cache
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont


@dataclass(frozen=True)
class Arena:
    entrance: str = "Absent"
    objects: str = ""
    lock: str = "None"
    protected: str = "None"
    bound: str = "Inactive"


empty = Arena()
leaf = Arena("Open", "A", bound="61 slots")
pair = replace(leaf, objects="AB")
triple = replace(pair, objects="ABC")
fragmented = replace(pair, bound="Unknown")
vacant = replace(fragmented, objects="B", protected="488")
closed = replace(vacant, entrance="Closed")
detached = Arena(objects="B")
reused = Arena("Open", "BD", bound="63 slots")

scenarios = {
    "malloc/allocate-in-leaf": ("malloc(8)   /   C", [
        (pair, "An existing leaf has room", "A occupies leaf slots 61 to 63. B occupies root slots 62 and 63.",
         "C requests one 8-byte slot. The first candidate has space."),
        (replace(pair, protected="0", lock="Leaf"), "Take the leaf lock on the first try",
         "Protect offset 0, check the open entrance and lock only this leaf.",
         "The bitmap confirms 61 free slots. Choose the highest one, slot 60."),
        (triple, "Return offset 480", "Claim slot 60, mark its start and unlock. C starts at 60 × 8 = 480.",
         "A and B stay in place. No child creation or retry was needed."),
    ]),
    "malloc/create-leaf": ("malloc(23)   /   A", [
        (empty, "Start with an empty root", "The root has 64 free slots of 512 bytes and no child boxes.",
         "A requests 23 bytes. Three 8-byte slots reserve 24 bytes."),
        (replace(empty, protected="0", lock="Root"), "Select root slot 0",
         "The request needs a leaf. Lock the root and choose its lowest free slot.",
         "The leaf fits in the root record. No pool checkout is needed."),
        (replace(leaf, entrance="Building", protected="0", lock="Root"), "Initialize before publication",
         "Claim slots 61 to 63 and mark start 61. The free prefix has 61 slots.",
         "The entrance is still closed. Other traversals cannot see this leaf."),
        (leaf, "Publish the leaf and return 488",
         "Reserve slot 0, set the child bit, open the entrance and unlock the root.",
         "A starts at 0 × 512 + 61 × 8 = 488 bytes."),
    ]),
    "malloc/allocate-root-run": ("malloc(600)   /   B", [
        (leaf, "A occupies a leaf under root slot 0",
         "B needs 600 bytes. That would take 75 small slots, above the limit of 63.",
         "Choose the root level. Two 512-byte slots will hold the request."),
        (replace(leaf, protected="488", lock="Root"), "Recheck the run under the root lock",
         "Root slots 62 and 63 form the highest available two-slot run.",
         "Slot 0 already contains a child. Its leaf lock stays available."),
        (pair, "Return offset 31,744", "Mark start 62, claim both slots and unlock the root.",
         "B starts at 62 × 512 = 31,744. Its capacity is 1,024 bytes."),
    ]),
    "malloc/reuse-root-slot": ("malloc(8)   /   D", [
        (detached, "Root slot 0 is available again",
         "B still occupies slots 62 and 63. An earlier release removed the leaf.",
         "D requests 8 bytes. No previous leaf state is valid."),
        (replace(detached, lock="Root", protected="488"), "Select the returned slot",
         "Lock the root and confirm that slot 0 is free.",
         "Use the inline space for a new leaf with fresh bitmaps."),
        (replace(reused, entrance="Building", lock="Root", protected="488"), "Initialize D in slot 63",
         "Set start 63 and leave slots 0 to 62 free. The bound is now 63.",
         "Keep the entrance closed until the new leaf is ready."),
        (reused, "Return offset 504", "Publish the child in slot 0 and unlock the root.",
         "D starts at 63 × 8 = 504. B retains its original offset and capacity."),
    ]),
    "free/release-from-leaf": ("free(480)   /   C", [
        (triple, "C and A share a leaf", "C starts at 480, immediately before A at 488. B is in the root.",
         "The application has finished using C and releases only that object."),
        (replace(triple, protected="480", lock="Leaf"), "Find the next object boundary",
         "Protect 480, follow root slot 0 and lock the leaf. C starts in slot 60.",
         "A starts in slot 61, so C occupies exactly one slot."),
        (fragmented, "Return one slot and keep the leaf",
         "Invalidate the prefix bound, clear start 60, restore slot 60 and unlock.",
         "A remains live. The entrance stays open and no parent lock is taken."),
    ]),
    "free/release-last-object": ("free(488)   /   A", [
        (fragmented, "A is the only object in this leaf",
         "Root slot 0 contains the leaf. B lives directly in root slots 62 and 63.",
         "The caller has finished using A and supplies its start offset, 488."),
        (replace(fragmented, protected="488", lock="Leaf"), "Find the end of A",
         "Protect offset 488, follow the open entrance and lock only the leaf.",
         "A starts in slot 61 and runs to the box boundary, covering three slots."),
        (vacant, "Unlock the empty leaf", "Clear start 61, restore free bits 61 to 63 and release the leaf lock.",
         "All 64 slots are free. Allocators skip an empty non-root box."),
        (closed, "Close the entrance before detaching",
         "Keep root slot 0 reserved. Check the other registered access records.",
         "Wait for traversals inside [0, 512) to leave. Neither box lock is held."),
        (replace(closed, lock="Root"), "Take the parent lock",
         "The interval is clear. Lock the root to remove its child link.",
         "The leaf is inline, so its storage stays inside the root record."),
        (detached, "Return slot 0 to the root", "Clear the child bit, restore root slot 0 and unlock.",
         "B remains live at 31,744. The root itself is never reclaimed."),
    ]),
    "free/release-root-run": ("free(31744)   /   B", [
        (reused, "B occupies two root slots", "D lives in a leaf under slot 0. B starts at root slot 62.",
         "The caller releases B by its offset of 31,744 bytes."),
        (replace(reused, protected="31744", lock="Root"), "Lock the root and find the boundary",
         "Slot 62 has no child. Its start bit identifies B in the root.",
         "B ends at the box boundary, so the run spans slots 62 and 63."),
        (replace(reused, objects="D"), "Restore both root slots",
         "Clear start 62, mark slots 62 and 63 free and unlock the root.",
         "Root slot 0 still holds its leaf. D stays at offset 504."),
    ]),
}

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
    objects = steps[0][0].objects + steps[-1][0].objects
    sizes = {"A": "23 (24)", "B": "600 (1024)", "C": "8 (8)", "D": "8 (8)"}
    legend = "     ".join(f"{key} {size}" for key, size in sizes.items() if key in objects)
    label(1070, 461, legend, 18, orange, True, "rm", 385)
    panel(24, 512, 1096, 628, ink)
    label(48, 548, first, 23, "white", True, width=1024)
    label(48, 590, second, 22, "#C6E2FF", width=1024)
    return image


def generate(path, name, steps):
    frames = []
    durations = []
    for index in range(len(steps)):
        for tick in range(1, 9):
            frames.append(draw_frame(name, steps, index, tick / 8).quantize(128))
            durations.append(110 if tick < 8 else 3950)
    output = Path(__file__).parent / (path + ".gif")
    output.parent.mkdir(exist_ok=True)
    frames[0].save(output, save_all=True,
                   append_images=frames[1:], duration=durations, loop=0, optimize=True)


if __name__ == "__main__":
    for path, (name, steps) in scenarios.items():
        generate(path, name, steps)
