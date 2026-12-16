import csv
import os
from pathlib import Path
from statistics import median
import subprocess
import uuid

question = "process-handoff"
experiments = ("elapsed", "median", "percentile-99", "percentile-99.9")


def schedule(allocators):
    for repeat in range(6):
        for request in (0, 600):
            for workers in (1, 2, 4, 8, 16):
                for index in (0, 1, 5, 2, 4, 3):
                    yield allocators[(index + repeat) % 6], repeat + 1, workers, request


def sample(program, workers, request, measure):
    identity = "handoff-" + uuid.uuid4().hex
    command = ["systemd-run", "--user", "--pipe", "--wait", "--collect", "--quiet",
               "--property=MemoryAccounting=yes", "--property=MemoryMax=512M",
               "--property=MemorySwapMax=0", "--property=OOMPolicy=kill",
               "--property=RuntimeMaxSec=45", "--property=LimitCORE=0",
               "--setenv=LIFETIME_NAME=" + identity, str(program.resolve()), str(workers),
               str(request), str(int(measure))]
    environment = os.environ.copy()
    environment.pop("LD_PRELOAD", None)
    try:
        result = subprocess.run(command, text=True, check=True, capture_output=True,
                                env=environment, timeout=60)
    finally:
        for segment in Path("/dev/shm").glob(identity + "-*"):
            segment.unlink()
    return list(map(int, result.stdout.strip().split(",")))


def rows(case, observations):
    allocator, repeat, workers, request = case
    elapsed, peak = observations[0]
    _, measured_peak, *times = observations[1]
    for index, experiment in enumerate(experiments):
        allocation, release = (times[index - 1], times[index + 2]) if index else ("", "")
        yield [question, "process", allocator, repeat, workers, request, "", 2048,
               allocation, "", "", release, "" if index else elapsed, 16384, "",
               experiment, "", "", 512, "success", "", "", "", "",
               measured_peak if index else peak, "", "", ""]


def measure(allocators, program):
    for case in schedule(allocators):
        allocator, repeat, workers, request = case
        observations = {}
        for measure_latency in ((False, True) if repeat % 2 else (True, False)):
            observations[measure_latency] = sample(program(allocator), workers, request, measure_latency)
        yield from rows(case, observations)


def check(source, allocators):
    count = 0
    for case in schedule(allocators):
        group = [next(source) for _ in experiments]
        times = [[int(row[column]) for row in group[1:]] for column in (8, 11)]
        values = [[int(group[0][12]), int(group[0][24])], [0, int(group[1][24]), *times[0], *times[1]]]
        if (any(series != sorted(series) or min(series) <= 0 for series in times)
                or min(values[0]) <= 0 or values[1][1] <= 0
                or group != [list(map(str, row)) for row in rows(case, values)]):
            raise ValueError(case)
        count += len(group)
    if next(source, None) is not None:
        raise ValueError("Unexpected observations after process handoff")
    return count


def report(path):
    with path.open() as source:
        groups = {}
        for row in csv.DictReader(source):
            if row["question"] == question:
                key = int(row["request_bytes"]), int(row["workers_per_group"]), row["allocator"]
                groups.setdefault(key, []).append(row)
    rates = []
    for (request, workers, allocator), records in groups.items():
        samples = [row for row in records if row["experiment"] == "elapsed"]
        elapsed = median(int(row["total_nanoseconds"]) for row in samples)
        rate = 1000 * int(samples[0]["replacements"]) / elapsed
        peak = median(int(row["peak_bytes"]) for row in samples) / 2**20
        times = [median(int(row[field]) for row in records if row["experiment"] == experiment)
                 for field in ("allocate_nanoseconds", "release_nanoseconds") for experiment in experiments[1:]]
        rates.append((request, workers, -rate, allocator, peak, times))
    print("process-handoff bytes workers allocator million_replacements_per_second peak_MiB allocation_ns release_ns")
    for request, workers, negative_rate, allocator, peak, times in sorted(rates):
        print(request, workers, allocator, round(-negative_rate, 3), round(peak, 2), *times)
