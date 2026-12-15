from pathlib import Path
import csv


def placement(slots, request):
    width = 8
    while request > (slots - 1) * width:
        width *= slots
    return ((request + width - 1) // width) * width


def geometry(slots):
    inline_leaves = min(slots // 4, 16)
    groups = (slots - inline_leaves + 23) // 24
    return [slots, 8 * slots, 8 * (slots - 1), slots // 4, 6 * slots, inline_leaves, groups,
            *(placement(slots, request) for request in requests)]


requests = (23, 512, 513, 600, 4096, 32768)
with Path(__file__).with_name("n_analysis.csv").open("w", newline="") as destination:
    writer = csv.writer(destination, lineterminator="\n")
    writer.writerow(["slots", "leaf_bytes", "maximum_leaf_request_bytes", "mask_pair_bytes", "record_bytes",
                     "inline_leaves", "extra_records_for_all_leaves",
                     *(f"capacity_for_{request}_bytes" for request in requests)])
    for exponent in range(4, 11):
        writer.writerow(geometry(1 << exponent))
