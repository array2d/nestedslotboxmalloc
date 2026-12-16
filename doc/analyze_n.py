from pathlib import Path
import csv


def placement(slots, request):
    width = 8
    while request > (slots - 1) * width:
        width *= slots
    return ((request + width - 1) // width) * width


def geometry(slots, index_bytes):
    inline_leaves = index_bytes * min(slots, 64) // 16
    leaves_per_page = 4 * (index_bytes + 2)
    groups = (slots - inline_leaves + leaves_per_page - 1) // leaves_per_page
    return [slots, index_bytes, 8 * slots, 8 * (slots - 1), slots // 4, (index_bytes + 2) * slots,
            inline_leaves, leaves_per_page, groups,
            *(placement(slots, request) for request in requests)]


requests = (23, 512, 513, 600, 4096, 32768)
with Path(__file__).with_name("n_analysis.csv").open("w", newline="") as destination:
    writer = csv.writer(destination, lineterminator="\n")
    writer.writerow(["slots", "index_bytes", "leaf_bytes", "maximum_leaf_request_bytes", "mask_pair_bytes", "record_bytes",
                     "inline_leaves", "leaves_per_page", "extra_records_for_all_leaves",
                     *(f"capacity_for_{request}_bytes" for request in requests)])
    for exponent in range(4, 11):
        for index_bytes in (4, 8):
            writer.writerow(geometry(1 << exponent, index_bytes))
