import csv
from itertools import groupby, product, zip_longest
import os
from pathlib import Path
import random
import re
import subprocess
import uuid

question = "shared-lifetime"
pair = ("cxlalloc", "nestedslotboxmalloc")
allocators = ("binary-buddy", "boost-sequential-fit", "boost-tree-best-fit", *pair, "lightning")
sizes = {"mixed": (8128, 8365056), "512": (16384, 8388608), "600": (13952, 8371200), "4096": (2048, 8388608)}
layouts = ("prefix", "random")
columns = ("experiment survival seed limit_mebibytes status payload_bytes survivor_fingerprint "
           "live_page_bytes touched_bytes peak_bytes write_minor_faults rewrite_nanoseconds rewrite_minor_faults").split()


def schedule():
    for experiment, seeds, participants, distributions in [
            ("paired", range(101, 133), pair, layouts),
            ("six", range(301, 313), allocators, ("random",))]:
        for seed in seeds:
            generator = random.Random(seed)
            cases = list(product(sizes, distributions))
            generator.shuffle(cases)
            for workload, layout in cases:
                for name in generator.sample(participants, len(participants)):
                    yield experiment, name, workload, layout, seed, 0
    for seeds, limits, order in [(range(101, 113), (32, 64, 128), 87341), (range(121, 133), (32, 128), 192718)]:
        cases = list(product(sorted(allocators), layouts, seeds, limits))
        random.Random(order).shuffle(cases)
        for name, layout, seed, limit in cases:
            yield "budget", name, "mixed", layout, seed, limit
    cases = list(product(reversed(pair), ("4096", "mixed"), layouts, range(113, 133)))
    random.Random(13711).shuffle(cases)
    for name, workload, layout, seed in cases:
        yield "rewrite", name, workload, layout, seed, 128


def observe(case, executable):
    experiment, name, workload, layout, seed, limit = case
    identity = "lifetime-" + uuid.uuid4().hex
    command = [str(executable(question, "process", name)), workload, layout, str(seed),
               experiment if limit else "timing", str(limit)]
    if limit:
        command = ["systemd-run", "--user", "--pipe", "--wait", "--collect", "--property=MemoryAccounting=yes",
                   f"--property=MemoryMax={limit}M", "--property=MemorySwapMax=0", "--property=OOMPolicy=kill",
                   "--property=RuntimeMaxSec=60", "--setenv=LIFETIME_NAME=" + identity, *command]
    environment = dict(os.environ, LIFETIME_NAME=identity, LC_ALL="C")
    environment.pop("LD_PRELOAD", None)
    try:
        result = subprocess.run(command, text=True, capture_output=True, timeout=75, env=environment)
    finally:
        for segment in Path("/dev/shm").glob(identity + "-*"):
            segment.unlink()
    outcome = re.search(r"Finished with result: (\S+)", result.stderr)
    status = outcome[1] if limit and outcome else "success"
    if (limit and not outcome) or (result.returncode and status != "oom-kill"):
        raise RuntimeError((case, result.stderr))
    return status, list(csv.reader(result.stdout.splitlines()))


def rows(case, status, observations):
    experiment, name, workload, layout, seed, limit = case
    request = 0 if workload == "mixed" else workload
    for observation in observations or [[]]:
        if not observation:
            yield [question, "process", name, "", "", request, 64, *([""] * 8),
                   experiment, layout, seed, limit or "", status, *([""] * 8)]
            continue
        step, objects, replacements, payload, fingerprint, live, touched, matches, release, allocate, write, verify, *extra = observation
        total = sum(map(int, (release, allocate, write, verify)))
        yield [question, "process", name, step, "", request, 64, objects, allocate, write, verify, release,
               total, replacements, matches, experiment, layout, seed, limit or "", status, payload, fingerprint,
               live, touched, *(extra if experiment == "budget" else [""]), *(extra if experiment == "rewrite" else [""] * 3)]


def archive():
    for seed in range(101, 133):
        for name in pair:
            yield "macos", name, "mixed", "random", seed, 0


def trial(row):
    return (row["experiment"], row["allocator"], "mixed" if row["request_bytes"] == "0" else row["request_bytes"],
            row["survival"], int(row["seed"]), int(row["limit_mebibytes"] or 0))


def check(reader, header):
    fingerprints = {}
    count = 0
    groups = groupby(csv.DictReader(reader, fieldnames=header), key=trial)
    for expected, group in zip_longest([*archive(), *schedule()], groups):
        if not group or group[0] != expected:
            raise ValueError((expected, group and group[0]))
        experiment, name, workload, layout, seed, limit = expected
        objects, payload = sizes[workload]
        records = list(group[1])
        count += len(records)
        status = records[0]["status"]
        previous = peak = 0
        if status == "oom-kill":
            if experiment != "budget" or len(records) > 9:
                raise ValueError(expected)
        elif status != "success" or len(records) != 9:
            raise ValueError(expected)
        for step, row in enumerate(records):
            if (None in row or None in row.values() or row["status"] != status or row["question"] != question
                    or row["execution"] != "process" or row["workers_per_group"] or row["retain_every"] != "64"):
                raise ValueError(row)
            if not row["round"] and status == "oom-kill" and len(records) == 1:
                if any(row[field] for field in header[7:15] + columns[5:]):
                    raise ValueError(row)
                continue
            phases = [int(row[field]) for field in header[8:12]]
            replacements = objects * (64 - step) // 64
            live, touched = int(row["live_page_bytes"]), int(row["touched_bytes"])
            page = 16384 if experiment == "macos" else 4096
            trace = workload, layout, seed, step
            fingerprint = int(row["survivor_fingerprint"])
            if (int(row["round"]) != step or int(row["objects"]) != objects or int(row["payload_bytes"]) != payload
                    or int(row["replacements"]) != replacements or not 0 <= int(row["reused_positions"]) <= (replacements if step else 0)
                    or sum(phases) != int(row["total_nanoseconds"]) or min(phases[:3]) <= 0
                    or (phases[3] <= 0 if step else phases[3] != 0)
                    or not payload <= live <= touched or touched < previous or live % page or touched % page
                    or fingerprints.setdefault(trace, fingerprint) != fingerprint):
                raise ValueError(row)
            previous = touched
            if experiment == "budget":
                if not peak <= int(row["peak_bytes"]):
                    raise ValueError(row)
                peak = int(row["peak_bytes"])
            elif row["peak_bytes"]:
                raise ValueError(row)
            if experiment == "rewrite":
                if min(int(row[field]) for field in columns[-3:]) < 0 or not int(row["rewrite_nanoseconds"]):
                    raise ValueError(row)
            elif any(row[field] for field in columns[-3:]):
                raise ValueError(row)
    return count


def first_survivors(layout, seed):
    indices = list(range(2048))
    if layout == "random":
        state = [seed]
        for index in range(1, 624):
            last = state[-1]
            state.append((1812433253 * (last ^ (last >> 30)) + index) % 2**32)
        generator = random.Random()
        generator.setstate((3, tuple([*state, 624]), None))
        for first in range(32):
            remaining = len(indices) - first
            mask = (1 << (remaining - 1).bit_length()) - 1
            selected = generator.getrandbits(32) & mask
            while selected >= remaining:
                selected = generator.getrandbits(32) & mask
            index = first + selected
            indices[first], indices[index] = indices[index], indices[first]
    return set(indices[:32])


def report(path):
    from collections import defaultdict
    from statistics import median, quantiles
    samples = defaultdict(list)
    with path.open() as source:
        observations = (row for row in csv.DictReader(source) if row["question"] == question)
        for (experiment, name, workload, layout, seed, limit), rows_for_trial in groupby(observations, trial):
            records = list(rows_for_trial)
            group = samples[experiment, workload, layout, name]
            if experiment == "budget":
                group.append((limit, seed, records[0]["status"], [int(row["peak_bytes"]) for row in records if row["round"]]))
                continue
            if experiment == "paired" and name == "cxlalloc" and workload == "4096":
                survivors = first_survivors(layout, seed)
                fingerprint = 14695981039346656037
                for index in range(2048):
                    fingerprint = ((fingerprint ^ (index in survivors)) * 1099511628211) % 2**64
                if fingerprint != int(records[1]["survivor_fingerprint"]):
                    raise ValueError(("survivors", layout, seed))
                pinned = len({index // 128 for index in survivors})
                bound = (2048 - 32 + pinned * 128) * 4096
                samples["model", layout].append((bound, int(records[1]["touched_bytes"])))
            def total(field):
                return sum(int(row[field]) for row in records[1:])
            count = total("replacements")
            if experiment == "rewrite":
                group.append((total("write_nanoseconds") / count, total("rewrite_nanoseconds") / count,
                              total("write_minor_faults"), total("rewrite_minor_faults")))
            else:
                group.append(((total("total_nanoseconds") - total("verify_nanoseconds")) / count,
                              total("total_nanoseconds") / count, int(records[-1]["touched_bytes"]) / 2**20,
                              *(total(phase + "_nanoseconds") / count for phase in ("release", "allocate", "write"))))

    def middle(group):
        return [round(median(column), 5) for column in zip(*group)]

    for name in sorted(allocators):
        for layout in layouts:
            budget = samples["budget", "mixed", layout, name]
            print("budget", name, layout, [(size, sum(status == "success" for limit, _, status, _ in budget
                                                     if limit == size)) for size in (32, 64, 128)])
            for start in (101, 121):
                trajectories = [[peak / 2**20 for peak in peaks] for limit, seed, status, peaks in budget
                                if limit == 128 and start <= seed < start + 12 and status == "success"]
                print("peak", start, middle(trajectories))
    for layout in layouts:
        model = samples["model", layout]
        print("first-refill matches", layout, sum(bound == measured for bound, measured in model), len(model))
    for workload in ("512", "600", "4096", "mixed"):
        for name in sorted(allocators, key=lambda item: middle(samples["six", workload, "random", item])[0]):
            group = samples["six", workload, "random", name]
            print("six", workload, name, middle(group), quantiles([row[0] for row in group], method="inclusive"))
        for layout in layouts:
            for experiment in ("paired", "macos", "rewrite"):
                left, right = [samples[experiment, workload, layout, name] for name in reversed(pair)]
                if not left:
                    continue
                print(experiment, workload, layout, middle(left), middle(right))
                if experiment != "rewrite":
                    savings = sorted(100 * (1 - first[0] / second[0]) for first, second in zip(left, right))
                    print("wins", sum(value > 0 for value in savings), "savings", median(savings), savings[9], savings[22],
                          "with checks", median(100 * (1 - first[1] / second[1]) for first, second in zip(left, right)))
