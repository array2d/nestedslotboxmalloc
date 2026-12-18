import argparse
import csv
from hashlib import sha256
from importlib import import_module
from itertools import groupby
import os
from pathlib import Path
import signal
import sys
import subprocess
from tempfile import NamedTemporaryFile

directory = Path(__file__).resolve().parent
root = directory.parent
sys.path.insert(0, str(directory / "shared-lifetime"))
import study
handoff = import_module("process-handoff.run")
research_archives = {
    "fixed-slab-handoff": "02195f80c52854d02e39a62803a3e6f61edc8728f3f95f254c957fd70433f717",
    "shared-region-pressure": "a2da98d808bf88be8e6e2747d4b109f1577e698b5873ae79e196320df399941c",
}
timing = "allocation-through-release"
reuse = "released-offset-reuse"
shared = {
    "nestedslotboxmalloc": ["nested"],
    "binary-buddy": ["buddy"],
    "cxlalloc": [],
    "lightning": ["allocator", "log_disk", "malloc", "object_log"],
    "boost-tree-best-fit": [],
    "boost-sequential-fit": [],
    "nos-v": ["backbone", "slab"],
}
libraries = Path("packages/usr/lib/x86_64-linux-gnu")
references = {
    "nestedslotboxmalloc": None,
    "glibc-malloc": None,
    "gperftools-tcmalloc": libraries / "libtcmalloc_minimal.so.4",
    "microsoft-mimalloc": Path("mimalloc/build/libmimalloc.so.3.7"),
    "jemalloc": libraries / "libjemalloc.so.2",
}
participants = [("process", name) for name in shared] + [("thread", name) for name in references]
cache_token_counts = tuple(1 << exponent for exponent in range(7, 21))
cache_element_bytes = 2
qwen_key_or_value_bytes = {
    tokens * 2 * 256 * cache_element_bytes for tokens in (1, 16, 32, 64, *cache_token_counts)
}
deepseek_window_tokens = 128
deepseek_shared_key_value_bytes = {
    (deepseek_window_tokens + compressed) * 512 * cache_element_bytes
    for tokens in cache_token_counts for compressed in (0, tokens // 4, tokens // 128)
}
key_value_cache_body_sizes = sorted(qwen_key_or_value_bytes | deepseek_shared_key_value_bytes)
columns = ["question", "execution", "allocator", "round", "workers_per_group", "request_bytes",
           "retain_every", "objects", "allocate_nanoseconds", "write_nanoseconds",
           "verify_nanoseconds", "release_nanoseconds", "total_nanoseconds", "replacements", "reused_positions"]


fanout_columns = ("epoch failed_request_bytes replacement_p99_nanoseconds allocation_p99_nanoseconds "
                  "box_visits candidate_checks bitmap_words busy_locks child_links placement_passes "
                  "pool_failures open_children").split()
supplementary_archives = {
    "decoder-followup": "40dc26573e0ba6543548782afb7262c33aa4de3aed9471fc31d77fdee826b517",
    "pressure-offsets": "5d2d53193d9c31c868c0911d72546df46302aabd25eedc33b4068e553311e069",
    "region-search": "a251859f6226f3a890a119d2f3dd2638d046d3edca08b4f153cb47d7e82a32e9",
    "tensor-histogram": "cd2fb45f6aab02572cd39f97dbc0af1c64e0e7ffc7e6c6254dfbd585ca6a513a",
    "tensor-parents": "c0df75c49babba64b66e36c23db841e8b735097aabe76a638da4eb6d6d8ca81d",
    "tensor-placement": "8eb935f88012be1f6848dac0a837ecfdef9b96c8becb4b407d1bc5602f32830b",
}
replay_questions = (*supplementary_archives, "owner-capacity", "tensor-events", "dynamic-tensor")
validation_questions = ("fanout-repetition", "fanout-path")
additional_questions = ("fanout-selection", "theoretical-head-only", "bitmap-fragmentation",
                        *replay_questions, *validation_questions)
additional_columns = fanout_columns + (
    "logical_body_bytes head_bytes highest_offset record_index_bits dense_records dense_record_header_bytes dense_pool_bytes "
    "dense_indexable dense_head_bytes dense_objects short_pool_objects free_bytes longest_run_bytes").split()
header = columns + study.columns + additional_columns
padding = [""] * len(additional_columns)


def original_lines(source):
    suffix = "," * len(padding) + "\n"
    for line in source:
        if line.partition(",")[0] in additional_questions:
            yield line
        elif line.endswith(suffix):
            yield line[:-len(suffix)] + "\n"
        else:
            raise ValueError("Unexpected fields in legacy observations")


def object_count(request):
    return min(32768, max(1, (128 << 20) // request)) if request else 32768


def key_value_cache_cases():
    for request in key_value_cache_body_sizes:
        for allocator in shared:
            if allocator == "nos-v" and request > 524288:
                continue
            yield timing, "process", allocator, 1, 1, request, ""


def schedule():
    workers = (1, 8, 16)
    requests = (0, 23, 600)
    for turn in range(12):
        order = participants[turn:] + participants[:turn]
        for group in range(3):
            for step in range(3):
                for execution, allocator in order:
                    yield (timing, execution, allocator, turn + 1, workers[(group + turn) % 3],
                           requests[(step + group + turn) % 3], "")
    for turn in range(3):
        for request in (23, 600):
            for stride in (0, 8, 64):
                for execution, allocator in participants[turn:] + participants[:turn]:
                    yield reuse, execution, allocator, turn + 1, 1, request, stride
    yield from key_value_cache_cases()


def validate(row, expected):
    if (len(row) != len(columns) or list(map(str, row[:7])) != list(map(str, expected))
            or int(row[7]) != object_count(expected[5])):
        raise ValueError(row)
    if row[0] == timing:
        phases = list(map(int, row[8:12]))
        if min(phases) <= 0 or sum(phases) != int(row[12]) or row[13:] != ["", ""]:
            raise ValueError(row)
    else:
        stride = int(row[6])
        count = 32768 - (32768 // stride if stride else 0)
        if row[8:13] != [""] * 5 or int(row[13]) != count or not 0 <= int(row[14]) <= count:
            raise ValueError(row)


def check(path):
    for question in (timing, reuse):
        entries = {case.parent.name for case in (directory / question).glob("*/allocator.hpp") if case.is_file()}
        if entries != shared.keys() | references.keys():
            raise ValueError((question, entries))
    entries = {case.parent.name for case in (directory / study.question).glob("*/allocator.hpp") if case.is_file()}
    if entries != set(study.allocators):
        raise ValueError(entries)
    with path.open() as source:
        if next(csv.reader(source)) != header:
            raise ValueError("Unexpected columns")
        lines = original_lines(source)
        reader = csv.reader(lines)
        for expected in schedule():
            row = next(reader)
            if row[len(columns):] != [""] * len(study.columns):
                raise ValueError(row)
            validate(row[:len(columns)], expected)
        sections = groupby(lines, lambda line: line.partition(",")[0])
        lifetime, records = next(sections)
        if lifetime != study.question:
            raise ValueError(lifetime)
        count = study.check(records, columns + study.columns)
        question, records = next(sections)
        if question != handoff.question:
            raise ValueError(question)
        concurrent = handoff.check(csv.reader(records), study.allocators)
        archived = 0
        for name, digest in research_archives.items():
            question, records = next(sections)
            data = "".join(records)
            if question != name or sha256(data.encode()).hexdigest() != digest:
                raise ValueError(f"Changed {name} archive")
            archived += data.count("\n")
        question, records = next(sections)
        if question != "fanout-selection":
            raise ValueError(question)
        fanout = import_module("fanout-selection.run")
        epochs = fanout.validate(csv.DictReader(records, fieldnames=header))
        question, records = next(sections)
        if question != "theoretical-head-only":
            raise ValueError(question)
        theoretical = fanout.validate_theoretical(csv.DictReader(records, fieldnames=header))
        question, records = next(sections)
        if question != "bitmap-fragmentation":
            raise ValueError(question)
        diagnostics = fanout.validate_bitmap(csv.DictReader(records, fieldnames=header))
        supplementary_count = 0
        for expected, digest in supplementary_archives.items():
            question, records = next(sections)
            placement = "".join(records)
            if question != expected or sha256(placement.encode()).hexdigest() != digest:
                raise ValueError(f"Changed {expected} archive")
            supplementary_count += placement.count("\n")
        events, trials = import_module("dynamic-tensor.run").check(sections)
        counts = []
        for expected, validate_section in zip(validation_questions, (fanout.validate_repetitions, fanout.validate_path)):
            question, records = next(sections)
            if question != expected:
                raise ValueError(question)
            counts.append(validate_section(csv.DictReader(records, fieldnames=header)))
        if next(sections, None) is not None:
            raise ValueError("Unexpected observations")
    print(f"Verified {sum(1 for _ in schedule())} original, {count} shared-lifetime, "
          f"{concurrent} handoff, {archived} archived, {epochs} fanout observations, "
          f"{theoretical} theoretical Head-only trials, {diagnostics} serial bitmap diagnostics, "
          f"{supplementary_count} supplementary observations, 360 ownership observations, {events} decoder events, {trials} tensor trials, "
          f"{counts[0]} fanout repeat trials and {counts[1]} direct-path observations")


def executable(question, execution, allocator):
    return root / "build" / "benchmark" / question / allocator / execution


def build(dependencies, selected):
    objects = dependencies / "objects"
    subprocess.run(["cc", "-std=c11", "-O3", "-march=native", "-DNDEBUG", "-pthread",
                    "-Iinclude", "-Ibuild/dependencies/include", "-c", "src/nestedslotboxmalloc.c",
                    "-o", objects / "nested.o"], cwd=root, check=True)
    for question in ([selected] if selected else [timing, reuse, study.question, handoff.question]):
        adapters = study.question if question == handoff.question else question
        group = [("process", name) for name in study.allocators] if adapters == study.question else participants
        for execution, allocator in group:
            target = executable(question, execution, allocator)
            target.parent.mkdir(parents=True, exist_ok=True)
            inputs = [objects / (name + ".o") for name in shared.get(allocator, ())]
            if allocator == "cxlalloc":
                inputs.append(dependencies / "cxlalloc/target/release/libcxlalloc_static.a")
            subprocess.run(["g++", "-std=gnu++17", "-O3", "-march=native", "-DNDEBUG", "-pthread",
                            "-Wall", "-Wextra", "-Werror", f"-DUSE_THREADS={int(execution == 'thread')}",
                            "-I", directory / adapters / allocator, "-I", root / "include",
                            "-I", root / "build/dependencies/include", "-Ipackages/usr/include",
                            "-iquote", "lightning/inc", "-iquote", "cxlalloc/cxlalloc-static/include",
                            "-iquote", ".", directory / question / "main.cpp", *inputs, "-lrt", "-ldl",
                            "-o", target], cwd=dependencies, check=True)


def observe(case, dependencies):
    question, execution, allocator, turn, workers, request, stride = case
    arguments = (workers, request, object_count(request)) if question == timing else (request, stride)
    command = [executable(question, execution, allocator), *map(str, arguments)]
    environment = os.environ.copy()
    environment.pop("LD_PRELOAD", None)
    if execution == "thread" and references[allocator]:
        environment["LD_PRELOAD"] = str(dependencies / references[allocator])
    with subprocess.Popen(command, stdout=subprocess.PIPE, text=True, env=environment,
                          start_new_session=True) as process:
        try:
            output, _ = process.communicate(timeout=30)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            raise
        if process.returncode:
            raise RuntimeError((case, process.returncode))
    objects, *values = map(int, output.strip().split(","))
    if question == timing:
        row = [*case, objects, *values, sum(values), "", ""]
    else:
        row = [*case, objects, *([""] * 5), *values]
    validate(row, case)
    return row


def measure(dependencies, destination, selected):
    with NamedTemporaryFile("w", dir=destination.parent, delete=False) as temporary:
        path = Path(temporary.name)
        try:
            writer = csv.writer(temporary, lineterminator="\n")
            writer.writerow(header)
            with (directory / "results.csv").open() as archived:
                reader = csv.reader(archived)
                next(reader)
                for case in schedule():
                    original = next(reader)
                    writer.writerow(original if selected else observe(case, dependencies) + [""] * len(study.columns) + padding)
                for _ in study.archive():
                    for _ in range(9):
                        writer.writerow(next(reader))
                sections = groupby(reader, lambda row: row[0])
                previous = {name: list(records) for name, records in sections
                            if name in additional_questions or name in research_archives or selected and name != selected}
            if selected == handoff.question:
                writer.writerows(previous[study.question])
            else:
                for case in study.schedule():
                    writer.writerows(row + padding for row in study.rows(case, *study.observe(case, executable)))
                    temporary.flush()
            if selected == study.question:
                writer.writerows(previous[handoff.question])
            else:
                writer.writerows(row + padding for row in handoff.measure(
                    study.allocators, lambda name: executable(handoff.question, "process", name)))
            for name in (*research_archives, *additional_questions):
                writer.writerows(previous[name])
            temporary.flush()
            check(path)
            path.chmod(0o644)
            path.replace(destination)
        finally:
            path.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=["build", "measure", "check", "report"])
    parser.add_argument("--dependencies", type=Path, default=root / "build/benchmark-dependencies")
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--lifetime-only", dest="selected", action="store_const", const=study.question)
    selection.add_argument("--handoff-only", dest="selected", action="store_const", const=handoff.question)
    arguments = parser.parse_args()
    destination = directory / "results.csv"
    dependencies = arguments.dependencies.resolve()
    if arguments.action in ("check", "report"):
        check(destination)
        if arguments.action == "report":
            study.report(destination)
            handoff.report(destination)
    elif arguments.action == "build":
        build(dependencies, arguments.selected)
    else:
        measure(dependencies, root / "build/benchmark/results.csv", arguments.selected)


if __name__ == "__main__":
    main()
