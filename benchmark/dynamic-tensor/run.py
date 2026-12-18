import argparse
import csv
import ctypes
import json
from collections import Counter
from hashlib import sha256
from importlib import import_module
from pathlib import Path
import random
from statistics import median, quantiles
import sys
from tempfile import TemporaryDirectory

directory = Path(__file__).resolve().parent
sys.path.insert(0, str(directory.parent))
fanout = import_module("fanout-selection.run")
benchmark = fanout.benchmark
build = fanout.build.parent / directory.name
archive = directory.parent / "results.csv"
event_digest = "d731bf11bb2e88d15ce0ee363eab87211ae9e8b0b7ad76f81766048b58516fbc"
seed = 5201
streams = 16
steps = 32
wide_sizes = (1024, 32768, 131072, 2228224, 4194304, 16777216, 134348800, 1073741824)
repetitions = {"decoder": 2, "cache": 16, "retained": 16, "release-first": 2, "allocate-first": 2}


def capture():
    import torch
    from transformers import DynamicCache, LlamaConfig, LlamaModel

    torch.set_num_threads(1)
    torch.manual_seed(seed)
    model = LlamaModel(LlamaConfig(vocab_size=1024, hidden_size=256, intermediate_size=512,
                                  num_hidden_layers=2, num_attention_heads=4, num_key_value_heads=2,
                                  max_position_embeddings=4096, attn_implementation="sdpa")).eval()
    tokens = torch.randint(0, 1024, (1, 128))
    single = tokens[:, :1]

    def generate(count):
        cache = DynamicCache()
        storages = [[] for _ in range(count)]
        for step in range(count):
            with torch.profiler.record_function(f"decoder-{step}"):
                result = model(tokens if not step else single, past_key_values=cache, use_cache=True)
                for tensor in cache.key_cache + cache.value_cache:
                    storage = tensor.untyped_storage()
                    storages[step].append((storage.data_ptr(), storage.nbytes()))
                    del storage
                del tensor, result
        with torch.profiler.record_function(f"decoder-{count}"):
            del cache
        return storages

    with TemporaryDirectory() as temporary, torch.inference_mode():
        generate(3)
        with torch.profiler.profile(activities=[torch.profiler.ProfilerActivity.CPU], profile_memory=True) as profile:
            storages = generate(steps)
        path = Path(temporary) / "profile.json"
        profile.export_chrome_trace(str(path))
        events = json.loads(path.read_text())["traceEvents"]
    phases = [event for event in events if event["name"].startswith("decoder-")]
    if len(phases) != steps + 1 or any(len(values) != 4 for values in storages):
        raise ValueError("Missing decoder steps or cache tensors")
    phase = 0
    cache_ids = set()
    live = {}
    entries = []
    serial = 0
    for event in events:
        if event["name"] != "[memory]":
            continue
        while phase < steps and event["ts"] >= phases[phase + 1]["ts"]:
            for pointer, size in storages[phase]:
                identity, length = live[pointer]
                if length != size:
                    raise ValueError("Cache storage mismatch")
                cache_ids.add(identity)
            phase += 1
        region = phases[phase]
        if not region["ts"] <= event["ts"] <= region["ts"] + region["dur"]:
            raise ValueError("Memory event outside a forward or drain")
        address, size = event["args"]["Addr"], event["args"]["Bytes"]
        if size > 0:
            if address in live:
                raise ValueError("Duplicate storage")
            serial += 1
            live[address] = (serial, size)
            entries.append([phase, serial, size, "temporary"])
        else:
            identity, length = live.pop(address)
            if length != -size:
                raise ValueError("Mismatched release")
            entries.append([phase, -identity, length, "temporary"])
    if live or len(cache_ids) != steps * 4:
        raise ValueError("Undrained storage or incomplete cache trace")
    for entry in entries:
        if abs(entry[1]) in cache_ids:
            entry[3] = "cache"
    return entries


def store_capture():
    entries = capture()
    build.mkdir(parents=True, exist_ok=True)
    with (build / "events.csv").open("x") as destination:
        writer = csv.writer(destination, lineterminator="\n")
        writer.writerows(entries)
    print(len(entries), "memory events", sha256((build / "events.csv").read_bytes()).hexdigest())


def compile_all():
    from concurrent.futures import ThreadPoolExecutor
    build.mkdir(parents=True, exist_ok=True)
    with ThreadPoolExecutor(max_workers=6) as pool:
        list(pool.map(lambda name: fanout.compile_case(name, directory, build), fanout.participants))


def read_capture():
    path = build / "events.csv"
    if sha256(path.read_bytes()).hexdigest() != event_digest:
        raise ValueError("Expected the archived decoder trace")
    with path.open() as source:
        return [(int(step), int(identity), int(length), role) for step, identity, length, role in csv.reader(source)]


def workload(name, entries):
    events = []
    if name in ("release-first", "allocate-first"):
        for step in range(129):
            for stream in range(streams):
                current = step * streams + stream + 1
                create = (step, stream, current, wide_sizes[(stream + step) % 8])
                release = (step, stream, streams - current, wide_sizes[(stream + step - 1) % 8])
                if step and (name == "release-first" or step == 128):
                    events.append(release)
                if step < 128:
                    events.append(create)
                if 0 < step < 128 and name == "allocate-first":
                    events.append(release)
    else:
        identities = {}
        for step, original, length, role in entries:
            if name != "decoder" and role != "cache":
                continue
            if original > 0:
                identities[original] = len(identities) * streams + 1
            elif name == "retained":
                step += 4
            for stream in range(streams):
                identity = identities[abs(original)] + stream
                events.append((step, stream, identity if original > 0 else -identity, length))
        events.sort(key=lambda event: (event[0], event[1]))
    return events


def describe(events):
    live = {}
    allocated = set()
    payload = peak = current = transferred = 0
    for step, stream, identity, length in events:
        if identity > 0:
            if identity in allocated or length < 4:
                raise ValueError((step, identity))
            allocated.add(identity)
            live[identity] = (stream, length, step)
            current += length
            peak = max(peak, current)
            payload += length
        else:
            owner, size, birth = live.pop(-identity)
            if size != length or owner != stream or birth > step:
                raise ValueError((step, identity))
            transferred += birth != step
            current -= length
    if live or allocated != set(range(1, len(events) // 2 + 1)):
        raise ValueError("Unbalanced tensor trace")
    return len(allocated), payload, peak, transferred


def prepare(entries):
    details = {}
    for name in repetitions:
        events = workload(name, entries)
        details[name] = describe(events)
        with (build / name).open("w") as output:
            phases = events[-1][0] + 1
            print(phases, len(events) // 2, file=output)
            generator = random.Random(seed)
            shifts = [0]
            for step in range(1, phases):
                forbidden = {shifts[step - delay] % 8 for delay in (1, 5) if step >= delay}
                shifts.append(generator.choice([value for value in range(16) if value % 8 not in forbidden]))
            print(*shifts, file=output)
            for entry in events:
                print(*entry, file=output)
    return details


def schedule():
    generator = random.Random(seed)
    scenarios = [(name, workers, assignment) for name in repetitions
                 for workers, assignment in [(1, "local"), (8, "local"), (8, "rotate"), (16, "rotate")]]
    for mode, trials in (("verify", 1), ("time", 7), ("latency", 3)):
        for trial in range(1, trials + 1):
            for name, workers, assignment in generator.sample(scenarios, len(scenarios)):
                for allocator in generator.sample(fanout.participants, len(fanout.participants)):
                    yield name, workers, assignment, allocator, mode, trial


def parameters(details, name, workers, assignment, allocator, mode, trial):
    objects, payload, *_ = details[name]
    cycles = 1 if mode == "verify" else repetitions[name]
    return dict(question="dynamic-tensor", execution="thread" if allocator in fanout.references else "process",
                experiment=f"{name}-{assignment}-{mode}", allocator=allocator, round=str(trial), seed=str(seed),
                workers_per_group=str(workers), limit_mebibytes="8192" if name.endswith("first") else "128",
                objects=str(objects * cycles), payload_bytes=str(payload * cycles), epoch=str(cycles),
                record_index_bits="32" if allocator in fanout.boxes or allocator == "nestedslotboxmalloc" else "")


def measure():
    details = prepare(read_capture())
    print(details, flush=True)
    excluded = set()
    with (build / "trials.csv").open("x") as output:
        writer = csv.DictWriter(output, fieldnames=benchmark.header, lineterminator="\n")
        writer.writeheader()
        for case in schedule():
            name, workers, assignment, allocator, mode, trial = case
            row = parameters(details, *case)
            if allocator == "nos-v" and name.endswith("first"):
                status = "unsupported"
            elif case[:4] in excluded:
                status = "screened-out"
            else:
                command = [build / allocator, workers, row["epoch"], row["limit_mebibytes"], mode, build / name, assignment]
                status, result = fanout.execute(allocator, command)
                if status == "success":
                    elapsed, wall, completed, failed, allocation, release = map(int, result.strip().split(","))
                    row.update(total_nanoseconds=elapsed, replacements=completed, failed_request_bytes=failed)
                    if failed:
                        status = "allocation-failed"
                    elif mode == "latency":
                        row.update(allocate_nanoseconds=allocation, release_nanoseconds=release)
                if mode == "verify" and status != "success":
                    excluded.add(case[:4])
            writer.writerow(dict(row, status=status))
            if mode == "time" and status == "success":
                writer.writerow(dict(row, status=status, experiment=f"{name}-{assignment}-wall", total_nanoseconds=wall))
            output.flush()
            print(*case, status, flush=True)


def event_row(index, step, identity, length, role):
    return dict(question="tensor-events", execution="thread", allocator="pytorch", round=str(index),
                workers_per_group="1", request_bytes=str(length), objects=str(abs(identity)),
                epoch=str(step), experiment=role, seed=str(seed), status="allocate" if identity > 0 else "release")


def archived(question):
    with archive.open() as source:
        for row in csv.DictReader(source):
            if row["question"] == question:
                yield row


def decode(rows):
    entries = []
    digest = sha256()
    for index, row in enumerate(rows, 1):
        step, identity, length = (int(row[key]) for key in ("epoch", "objects", "request_bytes"))
        role = row["experiment"]
        if row["status"] == "release":
            identity = -identity
        if not event_row(index, step, identity, length, role).items() <= row.items():
            raise ValueError(row)
        entries.append((step, identity, length, role))
        digest.update(f"{step},{identity},{length},{role}\n".encode())
    if digest.hexdigest() != event_digest:
        raise ValueError("Unexpected decoder event sequence")
    return entries


def restore_capture():
    entries = decode(archived("tensor-events"))
    build.mkdir(parents=True, exist_ok=True)
    with (build / "events.csv").open("x") as destination:
        csv.writer(destination, lineterminator="\n").writerows(entries)


def validate_owners(rows):
    from itertools import product
    owners = (1, 2, 4, 8, 16, 32, 64, 128, 192, 256)
    expected = set(product(range(1, 4), (4096, 262144), owners, ("paused", "joined", "returned"),
                           ("cxlalloc", "boxes-64")))
    for row in rows:
        length, count, trial = (int(row[key]) for key in ("request_bytes", "workers_per_group", "round"))
        state, allocator = row["experiment"], row["allocator"]
        expected.remove((trial, length, count, state, allocator))
        blocks = (512 << 10) // length
        groups = sum((len(range(rank, 256, count)) + blocks - 1) // blocks for rank in range(count))
        held = 0 if state == "returned" else 256
        requested = (128 << 20) // length - held
        outside = groups * blocks - held if allocator == "cxlalloc" and held else 0
        touched = int(row["touched_bytes"])
        if allocator == "cxlalloc" and touched != groups * (512 << 10):
            raise ValueError(row)
        reused = 0 if outside else touched // length - held
        if (row["execution"] != "thread" or row["limit_mebibytes"] != "128" or row["status"] != "success"
                or int(row["objects"]) != requested or int(row["payload_bytes"]) != (requested - outside) * length
                or int(row["reused_positions"]) != reused or touched % (512 << 10) or touched > 128 << 20):
            raise ValueError(row)
    if expected:
        raise ValueError("Incomplete owner observations")


def validate_trials(rows, entries):
    details = {name: describe(workload(name, entries)) for name in repetitions}
    excluded = set()
    count = 0
    for case in schedule():
        name, workers, assignment, allocator, mode, trial = case
        row = next(rows)
        expected = parameters(details, *case)
        if None in row or None in row.values() or not expected.items() <= row.items():
            raise ValueError(row)
        status = row["status"]
        if allocator == "nos-v" and name.endswith("first"):
            if status != "unsupported":
                raise ValueError(row)
        elif case[:4] in excluded:
            if status != "screened-out":
                raise ValueError(row)
        elif status in ("success", "allocation-failed"):
            completed, failed, expected_count = (int(row[key]) for key in ("replacements", "failed_request_bytes", "objects"))
            if int(row["total_nanoseconds"]) <= 0 or not 0 <= completed <= expected_count:
                raise ValueError(row)
            if (failed > 0) != (completed < expected_count) or (status == "success") != (failed == 0):
                raise ValueError(row)
            if mode == "latency" and not failed:
                if min(int(row[key]) for key in ("allocate_nanoseconds", "release_nanoseconds")) <= 0:
                    raise ValueError(row)
            elif mode == "time" and not failed:
                wall = next(rows)
                elapsed = int(wall["total_nanoseconds"])
                if elapsed < int(row["total_nanoseconds"]) or wall != dict(
                        row, experiment=f"{name}-{assignment}-wall", total_nanoseconds=str(elapsed)):
                    raise ValueError(wall)
        elif status != "timeout" and not status.startswith("exit-"):
            raise ValueError(row)
        if mode == "verify" and status != "success":
            excluded.add(case[:4])
        count += 1
    if next(rows, None) is not None:
        raise ValueError("Unexpected tensor trial")
    return count


def check(sections):
    def rows(name):
        question, records = next(sections)
        if question != name:
            raise ValueError(question)
        return csv.DictReader(records, fieldnames=benchmark.header)

    validate_owners(rows("owner-capacity"))
    entries = decode(rows("tensor-events"))
    trials = validate_trials(rows("dynamic-tensor"), entries)
    return len(entries), trials


def assemble():
    destination = build.parent / "results.csv"
    with destination.open("w") as output, archive.open() as original:
        writer = csv.DictWriter(output, fieldnames=benchmark.header, lineterminator="\n")
        writer.writeheader()
        for row in csv.DictReader(original):
            if row["question"] not in ("tensor-events", "dynamic-tensor", *benchmark.validation_questions):
                writer.writerow(row)
        for index, entry in enumerate(read_capture(), 1):
            writer.writerow(event_row(index, *entry))
        with (build / "trials.csv").open() as observations:
            writer.writerows(csv.DictReader(observations))
        original.seek(0)
        writer.writerows(row for row in csv.DictReader(original) if row["question"] in benchmark.validation_questions)
    benchmark.check(destination)


def summaries(rows):
    groups = {}
    for row in rows:
        name, assignment, mode = row["experiment"].rsplit("-", 2)
        key = name, int(row["workers_per_group"]), assignment, row["execution"], row["allocator"]
        samples = groups.setdefault(key, dict(time=[], wall=[], allocate=[], release=[], failures=[]))
        if row["status"] != "success":
            samples["failures"].append(row["status"])
        elif mode in ("time", "wall"):
            samples[mode].append(1000 * int(row["objects"]) / int(row["total_nanoseconds"]))
        elif mode == "latency":
            for action in ("allocate", "release"):
                samples[action].append(int(row[action + "_nanoseconds"]))
    for key, samples in groups.items():
        rates = samples["time"]
        if samples["failures"]:
            yield (*key, samples["failures"][0], len(rates), "", "", "", "", "", "")
            continue
        first, middle, last = quantiles(rates, method="inclusive")
        yield (*key, "success", len(rates), first, middle, last,
               median(samples["wall"]), median(samples["allocate"]), median(samples["release"]))


def report():
    rows = list(archived("dynamic-tensor"))
    validate_trials(iter(rows), decode(archived("tensor-events")))
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow("workload workers assignment execution allocator status completed_trials lower_quartile "
                    "million_pairs_per_second upper_quartile wall_rate allocation_p99_nanoseconds release_p99_nanoseconds".split())
    writer.writerows(sorted(summaries(rows), key=lambda row: (
        list(repetitions).index(row[0]), *row[1:4], -(row[8] or 0), row[4])))


def free_runs(layout, suffix):
    state = layout.copy()
    for start, length in suffix:
        state[start:start + length] = bytes(length)
    return [len(run) for box in range(0, len(state), 256)
            for run in state[box:box + 256].split(b'\1') if run]


def first_deficit(layout, placements, requests):
    def witness(count):
        runs = Counter(free_runs(layout, placements[count:]))
        demand = Counter(requests[count:])
        for size in range(1, max(demand) + 1):
            reserve = sum(length // size * number for length, number in runs.items())
            required = sum(length // size * number for length, number in demand.items())
            if reserve < required:
                return size, reserve, required

    if not witness(len(placements)):
        return ('',) * 10
    lower, upper = -1, len(placements)
    while upper - lower > 1:
        middle = (lower + upper) // 2
        if witness(middle):
            upper = middle
        else:
            lower = middle
    size, reserve, demand = witness(upper)
    excess = layout.count(0) - sum(requests[len(placements):])
    trigger = ("", "", "")
    losses = []
    layout = layout.copy()
    for index in range(len(placements), 0, -1):
        start, length = placements[index - 1]
        base = start // 256 * 256
        end = start + length
        left = layout[base:start].split(b'\1')[-1]
        right = layout[end:base + 256].split(b'\1')[0]
        if index == upper:
            trigger = len(left), length, len(right)
        run = len(left) + length + len(right)
        loss = run // size - len(left) // size - length // size - len(right) // size
        losses.extend([index] * loss)
        layout[start:end] = bytes(length)
    return upper, len(placements) - upper, size, reserve, demand, ' '.join(map(str, reversed(losses))), excess, *trigger


def serial_history(library, events, interleaved=False, evidence=None, gibibytes=8):
    from itertools import groupby

    logical, metadata = {8: (32 << 30, 659456), 64: (8 << 40, 5246976)}[gibibytes]
    usable = gibibytes << 30
    head = ctypes.create_string_buffer(metadata)
    allocate = library.nestedslotboxmalloc_allocate
    release = library.nestedslotboxmalloc_free
    if library.initialize_region(head, len(head), logical) or allocate(head, logical - usable) != usable:
        raise ValueError("Invalid reserved tail")
    live = {}
    layout = bytearray(usable >> 19)
    ctypes.c_ulong.in_dll(library, "candidate_probes").value = 0
    try:
        for cycle, group in groupby(events, key=lambda event: (event[0] + 1) // 2):
            batch = sorted(group, key=lambda event: event[1]) if interleaved else list(group)
            placements = []
            for position, (_, _, identity, length) in enumerate(batch):
                if identity < 0:
                    start, size = live.pop(-identity)
                    release(head, start << 19)
                    layout[start:start + size] = bytes(size)
                    continue
                offset = allocate(head, length)
                size = (length + 524287) >> 19
                if offset == 2**64 - 1:
                    requests = [(amount + 524287) >> 19 for _, _, key, amount in batch if key > 0]
                    for _, _, key, _ in batch[position:]:
                        if key < 0:
                            begin, width = live[-key]
                            layout[begin:begin + width] = bytes(width)
                    result = first_deficit(layout, placements, requests)
                    if evidence is not None:
                        changed = {abs(event[2]) for event in batch}
                        prefix = result[0]
                        cutoff = position
                        if prefix:
                            cutoff = [i for i, event in enumerate(batch) if event[2] > 0][prefix - 1]
                        evidence.update(placements=placements, requests=requests,
                                        survivors=sorted(live[key] for key in live.keys() - changed),
                                        pending_releases=sum(event[2] < 0 for event in batch[cutoff:]),
                                        transient_at_refusal=sum(event[2] < 0 for event in batch[position:]))
                    return cycle * 2, size, *result
                start = offset >> 19
                if offset % 524288 or start >= len(layout) or start % 256 + size > 256 or any(layout[start:start + size]):
                    raise ValueError("Invalid single-level placement")
                layout[start:start + size] = b'\1' * size
                live[identity] = start, size
                placements.append((start, size))
        if live:
            raise ValueError("Incomplete drain")
        return ('',) * 12
    finally:
        library.nestedslotboxmalloc_destroy(head)


def serial_library(temporary, policy, counted):
    import subprocess
    cluster = import_module('cluster.run')
    folder = Path(temporary) / policy
    cluster.experimental_header(folder, policy, counted)
    target = folder / (policy + '.so')
    subprocess.run(['cc', '-std=gnu11', '-O3', '-DNDEBUG', '-fPIC', '-shared', '-pthread',
                    '-DNESTEDSLOTBOXMALLOC_SLOTS_PER_NODE=256', '-I', folder, '-I../../include',
                    '-I../../../blockmalloc/include', 'records.c', '-o', target], cwd=cluster.directory, check=True)
    library = ctypes.CDLL(str(target))
    address, number = ctypes.c_void_p, ctypes.c_uint64
    library.initialize_region.argtypes = [address, number, number]
    library.nestedslotboxmalloc_allocate.argtypes = [address, number]
    library.nestedslotboxmalloc_allocate.restype = number
    library.nestedslotboxmalloc_free.argtypes = [address, number]
    library.nestedslotboxmalloc_free.restype = None
    library.nestedslotboxmalloc_destroy.argtypes = [address]
    library.nestedslotboxmalloc_destroy.restype = None
    return library


def placement_counts(across_parents=False):
    cluster = import_module('cluster.run')
    writer = csv.writer(sys.stdout, lineterminator='\n')
    writer.writerow(['streams', 'block', 'policy', 'objects', 'probes', 'refused_slots'])
    with TemporaryDirectory() as temporary:
        for policy in ('grouped', 'first-fit', 'sibling-best-fit'):
            library = serial_library(temporary, policy, True)
            counter = ctypes.c_ulong.in_dll(library, 'candidate_probes')
            cases = [(8, streams) for streams in (192, 216, 224, 232, 240, 244, 248)]
            if across_parents:
                cases = [(8, 192), (64, 1536)]
            for gibibytes, streams in cases:
                for block in (range(3601, 3613) if across_parents else cluster.placement_blocks):
                    trace, objects, _ = cluster.tensor_trace('mixed', streams, block)
                    events = [tuple(map(int, line.split())) for line in trace.splitlines()[2:]]
                    result = serial_history(library, events, gibibytes=gibibytes)
                    writer.writerow([streams, block, policy, objects, counter.value, result[1] or 0])


def capacity_margin(projection=False):
    import os
    cluster = import_module('cluster.run')
    if sys.platform == 'linux':
        os.sched_setaffinity(0, [min(os.sched_getaffinity(0))])
    writer = csv.writer(sys.stdout, lineterminator='\n')
    fields = ('streams pattern policy seed phase refused_slots prefix lead threshold reserve demand losses '
              'excess_slots left_slots placed_slots right_slots').split()
    if not projection:
        writer.writerow(fields)
    with TemporaryDirectory() as temporary:
        libraries = {policy: serial_library(temporary, policy, False) for policy in ('grouped', 'singleminimum')}
        for streams in (192, 216, 224, 232, 240, 244, 248):
            for pattern in ('mixed', 'unsplit'):
                for seed in cluster.placement_blocks:
                    trace, _, _ = cluster.tensor_trace(pattern, streams, seed)
                    events = [tuple(map(int, line.split())) for line in trace.splitlines()[2:]]
                    for policy, library in libraries.items():
                        for interleaved in ([False, True] if projection else [False]):
                            evidence = {} if projection else None
                            result = serial_history(library, events, interleaved, evidence)
                            row = [streams, pattern, policy, seed, *result]
                            if projection:
                                print(json.dumps(dict(zip(fields, row), interleaved=interleaved, **evidence)))
                            else:
                                writer.writerow(row)


def packing_certificate(holes, pending):
    from bisect import bisect_left, insort
    from ortools.linear_solver import pywraplp

    for order in (pending, sorted(pending, reverse=True)):
        available = sorted((length, index) for index, length in enumerate(holes))
        packing = [[] for length in holes]
        for size in order:
            position = bisect_left(available, (size,))
            if position == len(available):
                break
            length, index = available.pop(position)
            packing[index].append(size)
            insort(available, (length - size, index))
        else:
            return 'fits', packing

    demand, supply = Counter(pending), Counter(holes)
    maximum = max(holes)
    solver = pywraplp.Solver.CreateSolver('GLOP')
    weights = {size: solver.NumVar(0, 1, '') for size in demand}
    bounds = [solver.NumVar(0, maximum, '') for length in range(maximum + 1)]
    for length in range(1, maximum + 1):
        solver.Add(bounds[length] >= bounds[length - 1])
        for size in demand:
            if size <= length:
                solver.Add(bounds[length] >= bounds[length - size] + weights[size])
    solver.Maximize(sum(weights[size] * count for size, count in demand.items())
                    - sum(bounds[length] * count for length, count in supply.items()))
    if solver.Solve() != solver.OPTIMAL:
        raise ValueError('Weight search failed')
    integer = {size: round(1000000 * weight.solution_value()) for size, weight in weights.items()}
    limit = [0]
    for length in range(1, maximum + 1):
        limit.append(max([limit[-1]] + [limit[length - size] + weight
                                       for size, weight in integer.items() if size <= length]))
    if sum(limit[length] for length in holes) < sum(integer[size] for size in pending):
        return 'impossible', integer

    solver = pywraplp.Solver.CreateSolver('SCIP')
    remaining = [supply[length] for length in range(maximum + 1)]
    used = Counter()
    choices = {}
    for length in range(maximum, 0, -1):
        for size, count in demand.items():
            if size <= length:
                amount = solver.IntVar(0, count, '')
                choices[length, size] = amount
                remaining[length] -= amount
                remaining[length - size] += amount
                used[size] += amount
        solver.Add(remaining[length] >= 0)
    for size, count in demand.items():
        solver.Add(used[size] == count)
    if solver.Solve() not in (solver.FEASIBLE, solver.OPTIMAL):
        raise ValueError('No verified certificate')
    available = [[] for length in range(maximum + 1)]
    packing = [[] for length in holes]
    for index, length in enumerate(holes):
        available[length].append(index)
    for (length, size), amount in choices.items():
        for _ in range(round(amount.solution_value())):
            index = available[length].pop()
            packing[index].append(size)
            available[length - size].append(index)
    return 'fits', packing


def capacity_proof():
    cluster = import_module('cluster.run')
    for row in map(json.loads, sys.stdin):
        if row['interleaved'] or not row['phase']:
            continue
        prefix = row['prefix'] - 1
        layout = bytearray(64 * 256)
        for start, width in row['survivors'] + row['placements'][:prefix]:
            layout[start:start + width] = b'\1' * width
        holes = free_runs(layout, [])
        pending = row['requests'][prefix:]
        status, certificate = packing_certificate(holes, pending)
        result = dict(streams=row['streams'], seed=row['seed'], policy=row['policy'],
                      status=status, certificate=certificate)
        if status == 'fits':
            trace, _, _ = cluster.tensor_trace(row['pattern'], row['streams'], row['seed'])
            history = [(length + 524287) >> 19 for phase, stream, identity, length in
                       (map(int, line.split()) for line in trace.splitlines()[2:])
                       if phase < row['phase'] and identity > 0] + row['requests'][:prefix]
            histogram = Counter(history[-256:])
            size = pending[0]
            candidates = {length for length in holes if length >= size}
            recent = min(candidates, key=lambda length: (
                sum(count * (length // threshold - (length - size) // threshold)
                    for threshold, count in histogram.items()), length))
            result.update(shortest=min(candidates), recent=recent)
            for length in {recent, min(candidates)}:
                other = holes.copy()
                other[other.index(length)] -= size
                result[str(length)] = packing_certificate(other, pending[1:])
        print(json.dumps(result), flush=True)


def placement_comparison(study='placement'):
    import os
    import subprocess
    cluster = import_module('cluster.run')
    os.chdir(cluster.directory)
    writer = csv.writer(sys.stdout, lineterminator='\n')
    writer.writerow(['pattern', 'streams', 'block', 'policy', 'mode', *cluster.columns['tensorbudget'].split()])
    generator = random.Random(62031)
    mixed = [('mixed', count) for count in (192, 216, 224, 232, 240, 244, 248)]
    with TemporaryDirectory() as temporary:
        folder = Path(temporary)
        standard = cluster.build_tensor('slots256.matched', folder)
        policies = {name: (standard, name) for name in ('grouped', 'first-fit', 'sibling-best-fit')}
        if study == 'histogram':
            counted = cluster.build_tensor('slots256.matched.histogram', folder)
            policies = {'sibling-best-fit': (standard, 'sibling-best-fit'),
                        'counted-best-fit': (counted, 'sibling-best-fit'),
                        'live-weighted-fit': (counted, 'live-weighted-fit')}
        order = list(policies)
        trials = [
            (1, 8, mixed, cluster.placement_blocks, ('time',)),
            (8, 8, mixed + [('unsplit', 224), ('unsplit', 248)], range(1801, 1813), ('time', 'latency', 'audit'))
        ]
        parents = [(8, size, [('mixed', size * count) for count in (24, 30, 31)],
                    range(3601, 3613), ('time', 'latency', 'audit')) for size in (8, 64)]
        trials = {'placement': trials, 'parents': parents, 'histogram': trials + parents}[study]
        for workers, size, cases, blocks, modes in trials:
            for pattern, count in cases:
                for mode in modes:
                    generator.shuffle(order)
                    for index, block in enumerate(blocks):
                        case = ('tensorbudget', block, '', '', pattern, size, count, workers, 'rotate', mode)
                        arguments, metadata = cluster.tensor_input(case, folder)
                        start = index % len(order)
                        for policy in order[start:] + order[:start]:
                            executable, placement = policies[policy]
                            output = subprocess.check_output([executable, *map(str, arguments), placement],
                                                             text=True, timeout=30)
                            values = list(map(int, output.strip().split(',')))
                            writer.writerow([pattern, count, block, policy, mode, *metadata, *values])


if __name__ == "__main__":
    actions = dict(build=compile_all, capture=store_capture, restore=restore_capture, measure=measure,
                   archive=assemble, report=report)
    actions['capacity-margin'] = capacity_margin
    actions['capacity-proof'] = capacity_proof
    actions['projection'] = lambda: capacity_margin(projection=True)
    actions['placement-comparison'] = placement_comparison
    actions['placement-counts'] = placement_counts
    actions['parent-counts'] = lambda: placement_counts(across_parents=True)
    actions['parent-comparison'] = lambda: placement_comparison('parents')
    actions['histogram-comparison'] = lambda: placement_comparison('histogram')
    parser = argparse.ArgumentParser()
    parser.add_argument("action", choices=actions)
    actions[parser.parse_args().action]()
