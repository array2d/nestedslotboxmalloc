import argparse
import csv
import os
from pathlib import Path
from tempfile import TemporaryFile
import random
import signal
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

directory = Path(__file__).resolve().parent
root = directory.parents[1]
sys.path.insert(0, str(directory.parent))
import run as benchmark

dependencies = root / "build/benchmark-dependencies"
build = root / "build/benchmark" / directory.name
widths = [16, 32, 64, 128, 256, 512, 1024]
boxes = [f"boxes-{width}" for width in widths]
bitmaps = [f"bitmap-{regions}" for regions in (1, 2, 4, 8, 16, 32)]
trees = [f"tree-{regions}" for regions in (2, 4, 8, 16, 32)]
references = list(benchmark.references)
participants = boxes + bitmaps + trees + list(benchmark.shared)[1:] + references
fields = ("implementation mode trial workers workload capacity batch epoch completed failure elapsed "
          "replacement_tail allocation_tail visits candidates words busy builds passes exhausted branches").split()


def instrument(target):
    header = Path("nestedslotboxmalloc/nestedslotboxmalloc.h")
    source = (root / "include" / header).read_text()
    changes = [
        ("#include <blockmalloc/blockmalloc.h>", "uint64_t search_totals[8];"),
        ("    if (box->level == usage.level) {", "    ++search_totals[0];"),
        ("    if ((!prefix || atomic_load_explicit(prefix,", "    ++search_totals[1];"),
        ("        uint64_t available = atomic_load_explicit(&slots->free_mask[word], memory_order_relaxed);\n        if (NESTEDSLOTBOXMALLOC_WORDS == 1)", "        ++search_totals[2];"),
        ("    unsigned end = word * 64 + __builtin_popcountll(available);", "    ++search_totals[2];"),
        ("    context->contended = true;\n    return false;\n}\n\nstatic inline uint8_t nestedslotboxmalloc_prefix_groups", "    ++search_totals[3];"),
        ("    nestedslotboxmalloc_publish_child(parent, slot);", "    ++search_totals[4];"),
        ("        offset = nestedslotboxmalloc_find_allocation(&context, context.nodes, 0, usage, hint, NULL);", "        ++search_totals[5];"),
        ("    return index;\n}\n\nstatic inline void nestedslotboxmalloc_return_record", "    search_totals[6] += index < 0;"),
        ("        if (!nestedslotboxmalloc_enter_open_child(context, box, slot,", "        ++search_totals[7];"),
    ]
    for anchor, statement in changes:
        if source.count(anchor) != 1:
            raise ValueError(anchor)
        source = source.replace(anchor, statement + "\n" + anchor)
    (target / header.parent).mkdir(parents=True, exist_ok=True)
    (target / header).write_text(source)


def compile_case(name, source=directory, output=build):
    counted = name.startswith("count-")
    case = name.removeprefix("count-").removeprefix("replay-")
    direct = case.startswith("path-")
    case = case.removeprefix("path-")
    allocator = case
    flags = ["-O3", "-march=native", "-DNDEBUG", "-pthread", "-I" + str(root / "build/dependencies/include")]
    if direct:
        flags.append("-DSINGLE_PATH")
    inputs = []
    if case in boxes or case == "nestedslotboxmalloc":
        allocator = "nestedslotboxmalloc"
        width = 64 if case == allocator else int(case.split("-")[1])
        flags.extend([f"-DNESTEDSLOTBOXMALLOC_SLOTS_PER_NODE={width}", f"-DBOX_FANOUT={width}"])
        if counted:
            flags.extend(["-DCOUNT_SEARCH", "-I" + str(build / "counters")])
        inputs.append(output / (name + ".o"))
        subprocess.run(["cc", "-std=c11", *flags, "-I", root / "include", "-c",
                        root / "src/nestedslotboxmalloc.c", "-o", inputs[0]], check=True)
    elif case in trees:
        allocator = "boost-tree-best-fit"
        flags.append("-DTREE_REGIONS=" + case.split("-")[1])
    elif case in bitmaps:
        allocator = "flat-bitmap"
        if name.startswith("replay-"):
            flags.append("-DREPLAY_BITMAP")
        flags.append("-DBITMAP_REGIONS=" + case.split("-")[1])
    else:
        inputs.extend(dependencies / "objects" / (item + ".o") for item in benchmark.shared.get(case, []))
        if case == "cxlalloc":
            inputs.append(dependencies / "cxlalloc/target/release/libcxlalloc_static.a")
    adapter = directory / allocator if case in bitmaps else directory.parent / benchmark.timing / allocator
    subprocess.run(["g++", "-std=gnu++17", *flags, "-Wall", "-Wextra", "-Werror",
                    f"-DUSE_THREADS={int(case in references)}", "-I", adapter, "-I", root / "include",
                    "-Ipackages/usr/include", "-iquote", "lightning/inc", "-iquote", "cxlalloc/cxlalloc-static/include",
                    "-iquote", ".", source / "main.cpp", *inputs, "-lrt", "-ldl", "-o", output / name],
                   cwd=dependencies, check=True)


def compile_all(names):
    build.mkdir(parents=True, exist_ok=True)
    instrument(build / "counters")
    with ThreadPoolExecutor(max_workers=6) as pool:
        list(pool.map(compile_case, names or participants + ["count-" + name for name in boxes]))


def execute(name, command):
    environment = os.environ.copy()
    environment.pop("LD_PRELOAD", None)
    if benchmark.references.get(name):
        environment["LD_PRELOAD"] = str(dependencies / benchmark.references[name])
    with TemporaryFile(mode="w+") as capture, subprocess.Popen(
            list(map(str, command)), env=environment, stdout=capture, start_new_session=True) as process:
        try:
            process.wait(timeout=30)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()
            status = "timeout"
        else:
            status = f"exit-{process.returncode}" if process.returncode else "success"
        if status != "success":
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            if name == "cxlalloc":
                for mapping in Path("/dev/shm").glob(f"slotbox-{process.pid}-*"):
                    mapping.unlink()
            return status, ""
        capture.seek(0)
        return status, capture.read()


def observe(name, mode, workers, workload, capacity, batch, epochs):
    if name == "nos-v" and workload in ("tensor", "wide"):
        return "unsupported", []
    binary = build / ("count-" + name if mode == "count" else name)
    command = [binary, workers, batch, epochs, workload, mode, capacity]
    status, output = execute(name, command)
    if status != "success":
        return status, []
    records = [list(map(int, line.split(","))) for line in output.splitlines()]
    for index, row in enumerate(records):
        if len(row) != 14 or row[0] != index or not 0 <= row[1] <= batch or row[3] < 1:
            raise ValueError((command, row))
        if row[2] and index != len(records) - 1 or bool(row[2]) != (row[1] < batch):
            raise ValueError((command, row))
    if records[-1][2]:
        return "allocation-failed", records
    if len(records) != epochs + 1:
        raise ValueError((command, output))
    return "success", records


def scenarios(suite):
    if suite == "screen":
        for workload in ("fixed", "stable", "rotation", "boundary", "tensor"):
            for workers in (1, 8, 16):
                yield workers, workload, 128, 64 if workload == "tensor" else 2048, 8
    elif suite == "pressure":
        for batch in (63232, 94720):
            for workload in ("stable", "rotation"):
                yield 8, workload, 128, batch, 16
    elif suite == "wide":
        for workers in (1, 8):
            yield workers, "wide", 8192, 16, 8


def schedule(suite):
    generator = random.Random(50031)
    tests = list(scenarios(suite))
    for mode, repetitions in [("verify", 1), ("time", 7), ("latency", 3), ("count", 3)]:
        names = boxes if mode == "count" else participants
        for trial in range(1, repetitions + 1):
            for case in generator.sample(tests, len(tests)):
                for name in generator.sample(names, len(names)):
                    yield (name, mode, trial, *case)


def measure(suite, destination):
    with destination.open("x") as output:
        writer = csv.writer(output, lineterminator="\n")
        writer.writerow(fields + ["status"])
        rejected = set()
        for name, mode, trial, workers, workload, capacity, batch, epochs in schedule(suite):
            case = name, workers, workload, capacity, batch
            if case in rejected:
                status, records = "screened-out", []
            else:
                status, records = observe(name, mode, workers, workload, capacity, batch, epochs)
                if mode == "verify" and (status.startswith("exit") or status == "timeout"):
                    rejected.add(case)
            for record in records or [[-1] + [0] * 13]:
                writer.writerow([name, mode, trial, workers, workload, capacity, batch, *record, status])
            output.flush()
            print(name, mode, trial, workers, workload, batch, status, flush=True)


suites = ("screen", "pressure", "wide")


def identity(suite, case):
    name, mode, trial, workers, workload, capacity, batch, epochs = case
    return dict(question="fanout-selection", execution="thread" if name in references else "process",
                allocator=name, round=str(trial), workers_per_group=str(workers), objects=str(batch),
                record_index_bits="32" if name in boxes or name == "nestedslotboxmalloc" else "",
                experiment=f"{suite}-{workload}-{mode}", limit_mebibytes=str(capacity), seed="50031")


def validate(rows):
    count = 0
    for suite in suites:
        rejected = set()
        for case in schedule(suite):
            name, mode, trial, workers, workload, capacity, batch, epochs = case
            expected = identity(suite, case)
            setting = name, workers, workload, batch
            status = ""
            for epoch in range(epochs + 1):
                row = next(rows)
                count += 1
                if None in row or None in row.values() or not expected.items() <= row.items():
                    raise ValueError((case, row))
                if epoch and status != row["status"]:
                    raise ValueError(row)
                status = row["status"]
                if status not in ("success", "allocation-failed"):
                    if status == "unsupported":
                        valid = name == "nos-v" and workload in ("tensor", "wide")
                    elif status == "screened-out":
                        valid = setting in rejected
                    else:
                        valid = status.startswith("exit-") or status == "timeout"
                        if mode == "verify":
                            rejected.add(setting)
                    if not valid or epoch or row["epoch"] != "-1" or int(row["replacements"]):
                        raise ValueError(row)
                    break
                if int(row["epoch"]) != epoch or int(row["total_nanoseconds"]) <= 0:
                    raise ValueError(row)
                completed = int(row["replacements"])
                if int(row["failed_request_bytes"]):
                    if status != "allocation-failed" or not 0 <= completed < batch:
                        raise ValueError(row)
                    break
                if completed != batch or epoch == epochs and status != "success":
                    raise ValueError(row)
                allocation = int(row["allocation_p99_nanoseconds"])
                replacement = int(row["replacement_p99_nanoseconds"])
                if (mode == "latency") != (0 < allocation <= replacement):
                    raise ValueError(row)
                if (mode == "count") != (int(row["placement_passes"]) >= completed):
                    raise ValueError(row)
    if next(rows, None) is not None:
        raise ValueError("Unexpected fanout samples")
    return count


def bitmap_cases():
    for name in bitmaps:
        for workers, workload, capacity, batch, epochs in scenarios("pressure"):
            if workload == "rotation":
                yield dict(question="bitmap-fragmentation", execution="process", experiment="serial-rotation",
                           allocator=name, round="1", workers_per_group="1", objects=str(batch),
                           limit_mebibytes=str(capacity), status="allocation-failed")


def bitmap_replay():
    build.mkdir(parents=True, exist_ok=True)
    with ThreadPoolExecutor(max_workers=6) as pool:
        list(pool.map(compile_case, ["replay-" + name for name in bitmaps]))
    with (build / "bitmap.csv").open("x") as output:
        writer = csv.DictWriter(output, fieldnames=benchmark.header, lineterminator="\n")
        writer.writeheader()
        for record in bitmap_cases():
            command = [build / ("replay-" + record["allocator"]), "1", record["objects"],
                       "16", "rotation", "replay", record["limit_mebibytes"]]
            lines = subprocess.check_output(command, text=True).splitlines()
            holes, = [line for line in lines if line.startswith("holes,")]
            _, free, longest = holes.split(",")
            epoch, completed, failure, *_ = lines[-1].split(",")
            record.update(epoch=epoch, replacements=completed, failed_request_bytes=failure,
                          free_bytes=free, longest_run_bytes=longest)
            writer.writerow(record)
    with (build / "bitmap.csv").open() as source:
        print(f"Verified {validate_bitmap(csv.DictReader(source))} serial bitmap diagnostics")


def validate_bitmap(rows):
    count = 0
    for expected in bitmap_cases():
        row = next(rows)
        if None in row or None in row.values() or not expected.items() <= row.items():
            raise ValueError(row)
        if not 1 <= int(row["epoch"]) <= 16 or not 0 <= int(row["replacements"]) < int(row["objects"]):
            raise ValueError(row)
        if not 0 < int(row["longest_run_bytes"]) < int(row["failed_request_bytes"]) <= int(row["free_bytes"]):
            raise ValueError(row)
        count += 1
    if next(rows, None) is not None:
        raise ValueError("Unexpected bitmap diagnostics")
    return count


def dense_layout(width, depth, index_bits):
    parents = width ** (depth - 2) if depth >= 2 else 0
    index_bytes = index_bits // 8
    inline = index_bytes * min(width, 64) // 16
    per_page = 4 * (index_bytes + 2)
    pages = (width - inline + per_page - 1) // per_page
    records = (parents - 1) // (width - 1) + parents * (1 + pages) if parents else 1
    size = (index_bytes + 2) * width
    for header, limit in [(2, 1 << 13), (4, 1 << 29), (8, 1 << 64)]:
        pool = (records * (size + header) + 7) & ~7
        if pool // (size + 2) < limit:
            return records, header, pool


def dense_check(width, depth):
    return 8 * width ** depth <= 128 << 20


def theoretical_cases():
    for width in widths:
        for index_bits in (32, 64):
            for depth in range(1, 60 // (width.bit_length() - 1) + 1):
                for trial in range(1, 4):
                    yield width, index_bits, depth, trial


def theoretical_identity(width, index_bits, depth, trial):
    capacity = 8 * width ** depth
    records, header, pool = dense_layout(width, depth, index_bits)
    return dict(dense_records=str(records), dense_record_header_bytes=str(header), dense_pool_bytes=str(pool),
                dense_indexable=str(int(records <= 1 << (index_bits - 1))), record_index_bits=str(index_bits),
                question="theoretical-head-only", execution="process", experiment=f"depth-{depth}-last-slot",
                allocator=f"boxes-{width}", round=str(trial), workers_per_group="1", objects=str(depth + 1),
                request_bytes="8", replacements="32768", logical_body_bytes=str(capacity),
                highest_offset=str(capacity - 8), status="success")


def validate_theoretical(rows):
    count = 0
    for case in theoretical_cases():
        row = next(rows)
        expected = theoretical_identity(*case)
        if None in row or None in row.values() or not expected.items() <= row.items():
            raise ValueError((case, row))
        width, index_bits, depth, trial = case
        if trial == 1 and dense_check(width, depth):
            if int(row["dense_objects"]) != width ** depth or not 0 <= int(row["short_pool_objects"]) < width ** depth:
                raise ValueError(row)
            if int(row["dense_head_bytes"]) - int(row["dense_pool_bytes"]) != int(row["head_bytes"]) - (4 << 20):
                raise ValueError(row)
        elif any(row[key] for key in ("dense_objects", "dense_head_bytes", "short_pool_objects")):
            raise ValueError(row)
        if int(row["head_bytes"]) <= 4 << 20 or int(row["total_nanoseconds"]) <= 0:
            raise ValueError(row)
        count += 1
    if next(rows, None) is not None:
        raise ValueError("Unexpected theoretical samples")
    return count


def compile_head_only(binary, width, index_bits):
    subprocess.run(["cc", "-std=c11", "-O3", "-march=native", "-DNDEBUG", "-pthread",
                    f"-DNESTEDSLOTBOXMALLOC_RECORD_INDEX_TYPE=int{index_bits}_t",
                    "-D_DARWIN_C_SOURCE", f"-DNESTEDSLOTBOXMALLOC_SLOTS_PER_NODE={width}",
                    "-I", root / "include", "-I", root / "build/dependencies/include",
                    root / "src/nestedslotboxmalloc.c",
                    directory.parent / "diagnostics/nestedslotboxmalloc/large-shared-memory.c",
                    "-o", binary], check=True)


def placement_cases(widths, action, columns):
    build.mkdir(parents=True, exist_ok=True)
    print(columns, flush=True)
    for width in widths:
        binary = build / f"{action}-{width}"
        compile_head_only(binary, width, 32)
        subprocess.run([binary, action], check=True)


def theoretical():
    build.mkdir(parents=True, exist_ok=True)
    with (build / "theoretical.csv").open("x") as output:
        writer = csv.DictWriter(output, fieldnames=benchmark.header, lineterminator="\n")
        writer.writeheader()
        for width, index_bits, depth, trial in theoretical_cases():
            binary = build / f"theoretical-{width}-{index_bits}"
            if depth == trial == 1:
                compile_head_only(binary, width, index_bits)
            result = subprocess.check_output([binary, "theoretical-head-only", str(depth)], text=True)
            capacity, head, last, elapsed = result.strip().split(",")
            record = theoretical_identity(width, index_bits, depth, trial)
            record.update(logical_body_bytes=capacity, head_bytes=head, highest_offset=last, total_nanoseconds=elapsed)
            if trial == 1 and dense_check(width, depth):
                command = [binary, "dense-head-only", str(depth), record["dense_pool_bytes"]]
                head, objects, short = subprocess.check_output(command, text=True).strip().split(",")
                record.update(dense_head_bytes=head, dense_objects=objects, short_pool_objects=short)
            writer.writerow(record)
    with (build / "theoretical.csv").open() as source:
        print(f"Verified {validate_theoretical(csv.DictReader(source))} theoretical Head-only trials")


repeat_blocks = 10


def repeat_schedule():
    tests = list(scenarios("screen"))
    for block in range(repeat_blocks + 1):
        generator = random.Random(54000 + block)
        for trial in range(1, 8 if block else 2):
            for case in generator.sample(tests, len(tests)):
                for name in generator.sample(participants, len(participants)):
                    yield block, (name, "time" if block else "verify", trial, *case)


def repeat_identity(block, case):
    row = identity("screen", case)
    row.update(question="fanout-repetition", epoch=str(block), seed=str(54000 + block))
    return row


def repeat_screen():
    rejected = set()
    with (build / "repetitions.csv").open("x") as output:
        writer = csv.DictWriter(output, fieldnames=benchmark.header, lineterminator="\n")
        writer.writeheader()
        for block, case in repeat_schedule():
            name, mode, trial, workers, workload, capacity, batch, epochs = case
            key = name, workers, workload
            row = repeat_identity(block, case)
            if key in rejected:
                status, records = "screened-out", []
            else:
                status, records = observe(name, mode, workers, workload, capacity, batch, epochs)
                if not block and status not in ("success", "unsupported"):
                    rejected.add(key)
            if records:
                row.update(total_nanoseconds=sum(item[3] for item in records[1:]),
                           replacements=sum(item[1] for item in records[1:]),
                           failed_request_bytes=records[-1][2])
            writer.writerow(dict(row, status=status))
            output.flush()
            print(block, trial, workers, workload, name, status, flush=True)


path_counters = benchmark.fanout_columns[4:]
path_seeds = {"calibrate": 54101, "predict": 54102, "baseline": 54103, "confirm": 54104}


def path_cases(stage):
    if stage == "calibrate":
        return [(32, 8 * 32 ** depth, 1) for depth in range(2, 6)] + [
            (512, 8 * 512 ** 3, words) for words in range(1, 8)]
    return [(width, 128 << 20, words) for width in (16, 64, 128, 256, 1024)
            for words in range(1, 1 + (width + 63) // 64) if stage != "baseline" or words == 1]


def path_schedule(stage):
    cases = path_cases(stage)
    generator = random.Random(path_seeds[stage])
    for trial in range(22):
        for width, capacity, words in generator.sample(cases, len(cases)):
            depth, span = 0, 8
            while span < capacity:
                depth += 1
                span *= width
            row = dict(question="fanout-path", experiment=stage, execution="process", workers_per_group="1",
                       allocator=f"boxes-{width}", round=str(trial), request_bytes="8", record_index_bits="32",
                       payload_bytes=str(capacity), logical_body_bytes=str(span), epoch=str(words),
                       replacements="65536" if trial else "1", status="success")
            if not trial:
                row.update(zip(path_counters, map(str, (depth - 1, 1, 2 * words, 0, 0, 1, 0, depth - 1))))
            yield row


def path_sample(rows):
    return {(int(row["allocator"].split("-")[1]), int(row["payload_bytes"]), int(row["epoch"])):
            int(row["allocate_nanoseconds"]) / int(row["replacements"]) for row in rows}


def path_slopes(rows):
    samples = path_sample(rows)
    def slope(values):
        center = (len(values) - 1) / 2
        return (sum((index - center) * value for index, value in enumerate(values)) /
                sum((index - center) ** 2 for index in range(len(values))))
    return tuple(slope([value for (size, _, _), value in sorted(samples.items()) if size == width])
                 for width in (32, 512))


def path_rounds(rows):
    from itertools import groupby
    for trial, group in groupby(rows, lambda row: row["round"]):
        if trial != "0":
            yield list(group)


def path_fit(rows):
    from statistics import median
    return tuple(map(median, zip(*(path_slopes(group) for group in path_rounds(rows)))))


def first_word_baselines(rows):
    from statistics import median
    samples = [path_sample(group) for group in path_rounds(rows)]
    return {width: median(sample[width, capacity, 1] - sample[64, capacity, 1] for sample in samples)
            for width, capacity, _ in path_cases("baseline")}


def measure_path(stage):
    if stage in ("predict", "confirm"):
        with (build / "calibrate.csv").open() as source:
            descent, scan = path_fit(csv.DictReader(source))
        print("Frozen descent, scan, predicted 256 minus 64 (ns)", descent, scan, 3 * scan - descent, flush=True)
    if stage == "confirm":
        with (build / "baseline.csv").open() as source:
            print("Frozen first-word differences (ns)", first_word_baselines(csv.DictReader(source)), flush=True)
    with (build / (stage + ".csv")).open("x") as output:
        writer = csv.DictWriter(output, fieldnames=benchmark.header, lineterminator="\n")
        writer.writeheader()
        for row in path_schedule(stage):
            name = row["allocator"]
            counted = row["round"] == "0"
            binary = build / (("count-path-" if counted else "path-") + name)
            command = [binary, row["payload_bytes"], row["epoch"], row["replacements"]]
            status, result = execute(name, command)
            if status != "success":
                raise RuntimeError((command, status))
            if counted:
                counters = result.strip().split(",")
                if counters != [row[key] for key in path_counters]:
                    raise ValueError((command, counters, row))
            else:
                row["allocate_nanoseconds"] = int(result)
            writer.writerow(row)


def validate_repetitions(rows):
    rejected = set()
    count = 0
    for block, case in repeat_schedule():
        name, mode, trial, workers, workload, capacity, batch, epochs = case
        row = next(rows)
        key = name, workers, workload
        expected = repeat_identity(block, case)
        if None in row or None in row.values() or not expected.items() <= row.items():
            raise ValueError(row)
        status = row["status"]
        if name == "nos-v" and workload == "tensor":
            if status != "unsupported":
                raise ValueError(row)
        elif key in rejected:
            if status != "screened-out":
                raise ValueError(row)
        elif status in ("success", "allocation-failed"):
            done, elapsed, failed = map(int, (row["replacements"], row["total_nanoseconds"], row["failed_request_bytes"]))
            if not 0 <= done <= batch * epochs or elapsed < 0 or done and not elapsed:
                raise ValueError(row)
            if (status == "success") != (done == batch * epochs) or (status == "success") != (failed == 0):
                raise ValueError(row)
        elif status != "timeout" and not status.startswith("exit-"):
            raise ValueError(row)
        if mode == "verify" and status != "success":
            rejected.add(key)
        count += 1
    if next(rows, None) is not None:
        raise ValueError("Unexpected repetition")
    return count


def validate_path(rows):
    count = 0
    for stage in path_seeds:
        for expected in path_schedule(stage):
            row = next(rows)
            if None in row or None in row.values() or not expected.items() <= row.items():
                raise ValueError(row)
            if row["round"] == "0":
                if row["allocate_nanoseconds"]:
                    raise ValueError(row)
            elif int(row["allocate_nanoseconds"]) <= 0 or any(row[key] for key in path_counters):
                raise ValueError(row)
            count += 1
    if next(rows, None) is not None:
        raise ValueError("Unexpected direct-path trial")
    return count


def archive_validation():
    destination = build.parent / "results.csv"
    with destination.open("w") as output, (directory.parent / "results.csv").open() as original:
        writer = csv.DictWriter(output, fieldnames=benchmark.header, lineterminator="\n")
        writer.writeheader()
        writer.writerows(row for row in csv.DictReader(original) if row["question"] not in benchmark.validation_questions)
        for filename in ("repetitions.csv", *(stage + ".csv" for stage in path_seeds)):
            with (build / filename).open() as source:
                writer.writerows(csv.DictReader(source))
    benchmark.check(destination)


def observations(question):
    with (directory.parent / "results.csv").open() as source:
        return [row for row in csv.DictReader(source) if row["question"] == question]


def repetition_results(rows):
    from collections import defaultdict
    from statistics import median
    samples = defaultdict(list)
    for row in rows:
        if row["status"] != "success" or row["epoch"] == "0":
            continue
        key = row["experiment"].split("-")[1], int(row["workers_per_group"]), int(row["epoch"]), row["allocator"]
        phase = "training" if int(row["round"]) <= 3 else "validation"
        samples[key, phase].append(1000 * int(row["replacements"]) / int(row["total_nanoseconds"]))
    results = {}
    for workers, workload, *_ in scenarios("screen"):
        for block in range(1, repeat_blocks + 1):
            case = workload, workers, block
            training, validation = {}, {}
            for name in participants:
                key = (*case, name)
                if name in boxes and len(samples[key, "training"]) == 3:
                    training[name] = median(samples[key, "training"])
                if len(samples[key, "validation"]) == 4:
                    validation[name] = median(samples[key, "validation"])
            selected = max(training, key=training.get, default=None)
            leader = max((name for name in boxes if name in validation), key=validation.get, default=None)
            results[case] = selected, leader, validation
    return results


def report_repetitions(results):
    from statistics import median, quantiles
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow("workload workers execution allocator completed_blocks selections leads lower median upper".split())
    for workers, workload, *_ in scenarios("screen"):
        cases = [results[workload, workers, block] for block in range(1, repeat_blocks + 1)]
        group = []
        for name in participants:
            values = [rates[name] for _, _, rates in cases if name in rates]
            quartiles = quantiles(values, method="inclusive") if len(values) == repeat_blocks else [""] * 3
            group.append(("thread" if name in references else "process", name, len(values),
                          sum(choice == name for choice, _, _ in cases), sum(best == name for _, best, _ in cases),
                          *quartiles))
        for row in sorted(group, key=lambda row: (row[0], -(row[6] or 0), row[1])):
            writer.writerow([workload, workers, *row])


def report_selection(results):
    from math import exp, log
    from statistics import mean, median, quantiles
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow("fixed block paired wins ties losses median_change_percent geometric_change_percent".split())
    for fixed in ("boxes-64", "boxes-256"):
        changes = []
        for block in range(1, repeat_blocks + 1):
            cases = [result for key, result in results.items() if key[2] == block]
            ratios = [rates[choice] / rates[fixed] for choice, _, rates in cases if choice in rates and fixed in rates]
            wins = sum(ratio > 1 for ratio in ratios)
            ties = ratios.count(1)
            complete = len(ratios) == len(cases)
            difference = 100 * (exp(mean(map(log, ratios))) - 1) if complete else ""
            writer.writerow([fixed, block, len(ratios), wins, ties, len(ratios) - wins - ties,
                             100 * (median(ratios) - 1) if complete else "", difference])
            if complete:
                changes.append(difference)
        if len(changes) == repeat_blocks:
            generator = random.Random(54011)
            bootstrap = [median(generator.choices(changes, k=repeat_blocks)) for _ in range(10000)]
            bounds = quantiles(bootstrap, n=40, method="inclusive")
            print(f"{fixed} median geometric change {median(changes):.3f}% "
                  f"95% block bootstrap [{bounds[0]:.3f}, {bounds[-1]:.3f}]", file=sys.stderr)


def report_path(rows, stage="predict"):
    from statistics import median, quantiles
    calibration = [row for row in rows if row["experiment"] == "calibrate"]
    descent, scan = path_fit(calibration)
    print("Descent, scan, predicted 256 minus 64 (ns)", descent, scan, 3 * scan - descent, file=sys.stderr)
    baseline = first_word_baselines(row for row in rows if row["experiment"] == "baseline")
    validation = [row for row in rows if row["experiment"] == stage]
    samples = [path_sample(group) for group in path_rounds(validation)]
    writer = csv.writer(sys.stdout, lineterminator="\n")
    columns = "slots depth words_per_search lower median upper prediction_vs_64 lower_delta median_delta upper_delta".split()
    writer.writerow(columns + (["first_word_prediction"] if stage == "confirm" else []))
    for key in path_cases("predict"):
        width, capacity, words = key
        depth = 0
        while 8 * width ** depth < capacity:
            depth += 1
        rates = [sample[key] for sample in samples]
        differences = [sample[key] - sample[64, capacity, 1] for sample in samples]
        record = [width, depth, words, *quantiles(rates, method="inclusive"),
                  (depth - 4) * descent + (words - 1) * scan, *quantiles(differences, method="inclusive")]
        if stage == "confirm":
            record.append(baseline[width] + (words - 1) * scan)
        writer.writerow(record)


def archive():
    destination = build.parent / "results.csv"
    with destination.open("w") as output, (directory.parent / "results.csv").open() as original:
        writer = csv.DictWriter(output, fieldnames=benchmark.header, lineterminator="\n")
        writer.writeheader()
        for row in csv.DictReader(original):
            if row["question"] not in benchmark.additional_questions:
                writer.writerow(row)
        for suite in suites:
            with (build / (suite + ".csv")).open() as observations:
                for row in csv.DictReader(observations):
                    case = [row[key] for key in fields[:7]] + [None]
                    record = identity(suite, case)
                    record.update(total_nanoseconds=row["elapsed"], replacements=row["completed"], status=row["status"])
                    record.update(zip(benchmark.fanout_columns, (row[key] for key in
                                      ["epoch", "failure", "replacement_tail", "allocation_tail", *fields[13:]])))
                    writer.writerow(record)
        for filename in ("theoretical.csv", "bitmap.csv"):
            with (build / filename).open() as observations:
                writer.writerows(csv.DictReader(observations))
        original.seek(0)
        writer.writerows(row for row in csv.DictReader(original) if row["question"] in benchmark.tensor_questions + benchmark.validation_questions)
    benchmark.check(destination)


def statistics(rows):
    from collections import defaultdict
    from statistics import median, quantiles
    from itertools import groupby

    results = defaultdict(dict)
    samples = defaultdict(list)
    identifier = ("experiment", "workers_per_group", "objects", "allocator", "round")
    for key, records in groupby(rows, lambda row: tuple(row[field] for field in identifier)):
        experiment, workers, objects, name, trial = key
        suite, workload, mode = experiment.split("-")
        scenario = suite, workload, int(workers), int(objects)
        measurements = list(records)
        final = measurements[-1]
        status = final["status"]
        summary = results[scenario].setdefault(name, {"completions": 0})
        if status != "success":
            if mode == "verify":
                summary["verification"] = status
            summary.setdefault("failure", status)
            if status == "allocation-failed":
                summary["first_failure"] = min(summary.get("first_failure", 100), int(final["epoch"]))
            continue
        epochs = measurements[1:]
        completed = sum(int(row["replacements"]) for row in epochs)
        if mode == "time":
            summary["completions"] += 1
            rate = completed * 1000 / sum(int(row["total_nanoseconds"]) for row in epochs)
            samples[scenario, name, "training" if int(trial) <= 3 else "validation"].append(rate)
        if mode == "latency":
            for field in benchmark.fanout_columns[2:4]:
                samples[scenario, name, field].append(median(int(row[field]) for row in epochs))
        if mode == "count":
            for field in benchmark.fanout_columns[4:]:
                samples[scenario, name, field].append(sum(int(row[field]) for row in epochs) / completed)
    for (scenario, name, metric), values in samples.items():
        summary = results[scenario][name]
        if "verification" in summary or len(values) != (4 if metric == "validation" else 3):
            continue
        if "failure" in summary and metric != "training":
            continue
        summary[metric] = median(values)
        if metric == "validation":
            summary["lower"], _, summary["upper"] = quantiles(values, n=4, method="inclusive")
    return results


def report():
    with (directory.parent / "results.csv").open() as source:
        results = statistics(row for row in csv.DictReader(source) if row["question"] == "fanout-selection")
    writer = csv.writer(sys.stdout, lineterminator="\n")
    metrics = ["failure", "first_failure", "completions", "training", "validation", "lower", "upper",
               *benchmark.fanout_columns[2:]]
    writer.writerow(["suite", "workload", "workers", "objects", "execution", "implementation",
                     "selected", "best_observed", *metrics])
    for scenario, group in sorted(results.items()):
        selected = max((name for name in boxes if "training" in group[name]),
                       key=lambda name: group[name]["training"], default=None)
        best = max((name for name in boxes if "validation" in group[name]),
                   key=lambda name: group[name]["validation"], default=None)
        for name in sorted(group, key=lambda key: (key in references, -group[key].get("validation", 0), key)):
            writer.writerow([*scenario, "thread" if name in references else "process", name,
                             int(name == selected), int(name == best), *(group[name].get(key, "") for key in metrics)])


if __name__ == "__main__":
    actions = {
        "build": lambda: compile_all([]),
        "path-build": lambda: compile_all([mode + name for name in boxes for mode in ("path-", "count-path-")]),
        "repeat": repeat_screen,
        **{stage: (lambda current=stage: measure_path(current)) for stage in path_seeds},
        "bitmap-replay": bitmap_replay,
        "theoretical": theoretical,
        "shape-distribution": lambda: placement_cases(widths, "tensor-shape-head-only",
            "fanout,stride,first_token_change,completed_pairs,last_complete_charge_bytes,rejected_bytes"),
        "companion-capacity": lambda: placement_cases((64, 128), "companion-capacity",
            "fanout,objects_424_bytes,objects_600_bytes"),
        "report": report,
        "repeat-report": lambda: report_repetitions(repetition_results(observations("fanout-repetition"))),
        "selection-report": lambda: report_selection(repetition_results(observations("fanout-repetition"))),
        "path-report": lambda: report_path(observations("fanout-path")),
        "confirmation-report": lambda: report_path(observations("fanout-path"), "confirm"),
        "archive-validation": archive_validation,
        "archive": archive,
    }
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=[*actions, *suites])
    action = parser.parse_args().action
    if action in suites:
        measure(action, build / (action + ".csv"))
    else:
        actions[action]()
