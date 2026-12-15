import argparse
import csv
from itertools import product, zip_longest
import os
from pathlib import Path
import signal
from statistics import median, quantiles
import subprocess
from tempfile import NamedTemporaryFile

directory = Path(__file__).resolve().parent
root = directory.parent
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
phases = ("create", "verify", "release", "allocate", "write", "readback")
columns = ["question", "execution", "allocator", "round", "workers_per_group", "request_bytes",
           "retain_every", "objects", "allocate_nanoseconds", "write_nanoseconds",
           "verify_nanoseconds", "release_nanoseconds", "total_nanoseconds", "replacements", "reused_positions",
           "revision", "layout", "writer", "create_nanoseconds", "readback_nanoseconds",
           *(phase + "_minor_faults" for phase in phases)]


def schedule():
    workers = (1, 8, 16)
    requests = (0, 23, 600)
    for turn in range(12):
        order = participants[turn:] + participants[:turn]
        for group in range(3):
            for step in range(3):
                for execution, allocator in order:
                    yield (timing, execution, allocator, turn + 1, workers[(group + turn) % 3],
                           requests[(step + group + turn) % 3], "", "", "")
    for turn in range(3):
        for request in (23, 600):
            for stride in (0, 8, 64):
                for execution, allocator in participants[turn:] + participants[:turn]:
                    yield reuse, execution, allocator, turn + 1, 1, request, stride, "", ""
    for layouts in (("none", "prefix", "striped"), ("random",)):
        scenarios = list(product((23, 600, 4096), layouts, ("third", "producer")))
        allocators = list(shared)
        for turn in range(12):
            for position in range(len(scenarios)):
                scenario = (position + turn) % len(scenarios)
                request, layout, writer = scenarios[scenario]
                start = (turn // 2 + scenario) % len(allocators)
                order = allocators[start:] + allocators[:start]
                for allocator in (order[::-1] if turn % 2 else order):
                    yield reuse, "process", allocator, turn + 1, 1, request, "", layout, writer


def validate(row, expected):
    if len(row) != len(columns) or list(map(str, row[:7] + row[16:18])) != list(map(str, expected)):
        raise ValueError(row)
    objects, *durations, total, replacements, matches = row[7:15]
    revision, layout, writer, create, readback, *faults = row[15:]
    if int(objects) != 32768 or not 7 <= len(revision) <= 40 or any(c not in "0123456789abcdef" for c in revision):
        raise ValueError(row)
    if not writer and any(value != "" for value in [create, readback, *faults]):
        raise ValueError(row)
    if row[0] == timing:
        if replacements != "" or matches != "":
            raise ValueError(row)
    else:
        stride = int(row[6]) if not writer else (0 if layout == "none" else 8)
        count = 32768 - (32768 // stride if stride else 0)
        if int(replacements) != count or not 0 <= int(matches) <= count:
            raise ValueError(row)
        if not writer:
            if any([*durations, total]):
                raise ValueError(row)
            return
        if min(map(int, faults)) < 0:
            raise ValueError(row)
        durations.extend([create, readback])
    times = list(map(int, durations))
    if min(times) <= 0 or sum(times) != int(total):
        raise ValueError(row)


def check(path):
    for question in (timing, reuse):
        entries = {case.parent.name for case in (directory / question).glob("*/allocator.hpp") if case.is_file()}
        if entries != shared.keys() | references.keys():
            raise ValueError((question, entries))
    revisions = {}
    with path.open() as source:
        reader = csv.reader(source)
        if next(reader) != columns:
            raise ValueError("Unexpected columns")
        for row, expected in zip_longest(reader, schedule(), fillvalue=[]):
            validate(row, expected)
            if revisions.setdefault(bool(row[17]), row[15]) != row[15]:
                raise ValueError("Multiple source revisions within one experiment")
    print(f"Verified {sum(1 for _ in schedule())} observations")


def summarize(path):
    samples = {}
    with path.open() as source:
        for row in csv.DictReader(source):
            if row["writer"]:
                key = (row["writer"], int(row["request_bytes"]), row["layout"])
                operations = int(row["release_nanoseconds"]) + int(row["allocate_nanoseconds"])
                refill = operations + int(row["write_nanoseconds"])
                samples.setdefault(key, {}).setdefault(row["allocator"], []).append(
                    (operations, refill, int(row["total_nanoseconds"])))
    print("writer bytes layout | paired Cxlalloc time / Nested Slot Boxes time, median [Q1,Q3] wins | fastest refill")
    print("                     | release + allocation | with write | all six phases")
    for key, rows in sorted(samples.items()):
        print(*key, end="")
        for index in range(3):
            ratios = [other[index] / own[index] for own, other in zip(rows["nestedslotboxmalloc"], rows["cxlalloc"])]
            lower, middle, upper = quantiles(ratios, n=4, method="inclusive")
            print(f" | {middle:.2f} [{lower:.2f},{upper:.2f}] {sum(value > 1 for value in ratios)}/12", end="")
        print(" |", min(rows, key=lambda name: median(values[1] for values in rows[name])))


def executable(question, execution, allocator):
    return root / "build" / "benchmark" / question / allocator / execution


def build(dependencies):
    objects = dependencies / "objects"
    subprocess.run(["cc", "-std=c11", "-O3", "-march=native", "-DNDEBUG", "-pthread",
                    "-Iinclude", "-Ibuild/dependencies/include", "-c", "src/nestedslotboxmalloc.c",
                    "-o", objects / "nested.o"], cwd=root, check=True)
    for question in (timing, reuse):
        for execution, allocator in participants:
            target = executable(question, execution, allocator)
            target.parent.mkdir(parents=True, exist_ok=True)
            inputs = [objects / (name + ".o") for name in shared.get(allocator, ())]
            if allocator == "cxlalloc":
                inputs.append(dependencies / "cxlalloc/target/release/libcxlalloc_static.a")
            subprocess.run(["g++", "-std=gnu++17", "-O3", "-march=native", "-DNDEBUG", "-pthread",
                            "-Wall", "-Wextra", "-Werror", f"-DUSE_THREADS={int(execution == 'thread')}",
                            "-I", directory / question / allocator, "-I", root / "include",
                            "-I", root / "build/dependencies/include", "-Ipackages/usr/include",
                            "-iquote", "lightning/inc", "-iquote", "cxlalloc/cxlalloc-static/include",
                            "-iquote", ".", directory / question / "main.cpp", *inputs, "-lrt", "-ldl",
                            "-o", target], cwd=dependencies, check=True)


def observe(case, dependencies, revision):
    question, execution, allocator, turn, workers, request, stride, layout, writer = case
    arguments = (workers, request) if question == timing else (request, stride)
    if layout:
        arguments = (request, layout, writer, turn) if layout == "random" else (request, layout, writer)
    command = [executable(question, execution, allocator), *map(str, arguments)]
    environment = os.environ.copy()
    environment.pop("LD_PRELOAD", None)
    if execution == "thread" and references[allocator]:
        environment["LD_PRELOAD"] = str(dependencies / references[allocator])
    with subprocess.Popen(command, stdout=subprocess.PIPE, text=True, env=environment,
                          start_new_session=True) as process:
        try:
            output, _ = process.communicate(timeout=60)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGKILL)
            raise
        if process.returncode:
            raise RuntimeError((case, process.returncode))
    values = list(map(int, output.strip().split(",")))
    row = observation(case, revision, values)
    validate(row, case)
    return row


def observation(case, revision, values):
    objects, *measurements = values
    if case[-1]:
        replacements, matches, *measurements = measurements
        create, verify, release, allocate, write, readback = measurements[::2]
        return [*case[:7], objects, allocate, write, verify, release, sum(measurements[::2]),
                replacements, matches, revision, *case[7:], create, readback, *measurements[1::2]]
    if case[0] == timing:
        data = [*measurements, sum(measurements), "", ""]
    else:
        data = [*([""] * 5), *measurements]
    return [*case[:7], objects, *data, revision, *([""] * (len(columns) - 16))]


def measure(dependencies, destination):
    revision = subprocess.check_output(["git", "rev-parse", "--short=7", "HEAD"], cwd=root, text=True).strip()
    with NamedTemporaryFile("w", dir=directory, delete=False) as temporary:
        path = Path(temporary.name)
        try:
            writer = csv.writer(temporary, lineterminator="\n")
            writer.writerow(columns)
            for case in schedule():
                writer.writerow(observe(case, dependencies, revision))
            temporary.flush()
            check(path)
            path.chmod(0o644)
            path.replace(destination)
        finally:
            path.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=["build", "measure", "check", "summarize"])
    parser.add_argument("--dependencies", type=Path, default=root / "build/benchmark-dependencies")
    arguments = parser.parse_args()
    destination = directory / "results.csv"
    dependencies = arguments.dependencies.resolve()
    if arguments.action in ("check", "summarize"):
        check(destination)
        if arguments.action == "summarize":
            summarize(destination)
    elif arguments.action == "build":
        build(dependencies)
    else:
        measure(dependencies, destination)


if __name__ == "__main__":
    main()
