import argparse
import csv
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import random
import re
import resource
import signal
import subprocess
import sys
import tempfile
import time
from uuid import uuid4

directory = Path(__file__).resolve().parent
allocator_header_sha256=hashlib.sha256((directory/'../../include/nestedslotboxmalloc/nestedslotboxmalloc.h').read_bytes()).hexdigest()
blockmalloc_commit='13dea18bdfa46e8e6c04d55e8255f8c2256bb70e'
baseline_digest='005374d8c77013a70f5d838184fc0ef9cc1be1a4d4470dc3ae0c4c4e5da18758'
widths = (16, 32, 64, 128, 256, 512, 1024)
columns = {
    'reclamation':'schedule retired_record survivors final_records',
    'serialized':'width chunk completed_epochs step request charge free_bytes largest_aligned_box_gap used_records peak_records records descending_fit ascending_fit one_extra_record_accepts',
    'address':'logical_gibibytes span objects target_bytes failed_epoch completed request used_records peak_records records',
    'concurrent':'width processes objects rounds rotate failed_epoch completed failing_workers request charge free_bytes largest_aligned_box_gap used_records peak_records records quiet_retry extra_record',
    'regions':'kind target objects requested_bytes live_bytes capacity_bytes consumed_bytes used_records peak_records completed elapsed_nanoseconds allocation_percentile_99 release_percentile_99 outcome failed_request partial_count epoch failed_index candidate_probes prefix_exclusions bitmap_searches child_creations replacement_percentile_99 replacement_percentile_999 metadata_bytes partition_misses closures scanned_readers reader_waits closure_nanoseconds registered_readers'
}
scales={'scale':(8,64,512),'extent':(1024,1536,1792)}
columns['pages']=columns['regions']+' body_bytes budget_bytes span_bytes resident_bytes container_available_bytes system_available_bytes'
patterns = [('stable',0,0),('rotation',0,1),('variable',2,1),('boundary',1,1),('fixed',3,0)]
peer_controls = {'tensorbuddy': ('binary-buddy', (64, 128)),
                 'tensorlightning64': ('lightning', (64,)), 'tensorlightning128': ('lightning', (128,))}
peer_models = ('slots64.matched', 'slots128.matched', 'slots256.matched', 'slots256.double',
               'flat64.coarse', 'flat64.wide', 'summary64.matched', 'summary64.wide', 'summary64.coarse',
               'trees1', 'trees64', 'sequential', 'cxlalloc')
shared_comparisons = ('tensorpeers', 'tensorcrossover')
cxlalloc_stages = ('tensorboundary', *shared_comparisons)
peer_stages = (*shared_comparisons, *peer_controls)
placement_stages = ('tensorplacement', 'tensorplacementfactors')
placement_blocks = range(1601, 1621)
placement_policies = ('recent', 'singleminimum', 'groupedlatest', 'grouped')
tensor_stages = ('tensor', 'tensorlarge', 'tensorbudget', 'tensorlevels', *placement_stages,
                 'tensorpressure', 'tensorgaps', 'tensorrecords', 'tensorboundary', *peer_stages)
tensor_kinds = ('tensor', 'tensorbudget', 'tensorgaps')
dependencies = directory / '../../build/benchmark-dependencies'
control_objects = {'binary-buddy': ['buddy'], 'lightning': ['allocator', 'log_disk', 'malloc', 'object_log']}
cxlalloc = dependencies / 'cxlalloc'
cxlalloc_header = cxlalloc / 'cxlalloc-static/include/cxlalloc.h'
cxlalloc_library = cxlalloc / 'target/release/libcxlalloc_static.a'
tensor_split_counts = {'unsplit': 0, 'onepair': 1, 'twopairs': 2}
tensor_matched = ['slots64.matched', 'slots128.matched', 'slots256.matched',
                  'summary64.matched', 'summary64.wide', 'summary64.coarse']
columns['tensor'] = ('workers body_mebibytes live_bytes objects phases trace_digest completed_phases '
                     'replaced_bytes reused_bytes quiet_retry elapsed_nanoseconds wall_nanoseconds '
                     'released failed_request allocation_percentile_99 release_percentile_99')
columns['tensorbudget'] = columns['tensor'].replace('completed_phases', 'metadata_bytes record_bytes record_capacity peak_records final_records completed_phases')
columns['tensorgaps'] = columns['tensorbudget'].replace('metadata_bytes', 'live_offsets metadata_bytes')
tensor_sources = ('../dynamic-tensor/main.cpp', '../common/workload.hpp', '../common/shared-memory.hpp',
                  '../common/boost-interprocess.hpp', '../fanout-selection/flat-bitmap/allocator.hpp',
                  '../allocation-through-release/nestedslotboxmalloc/allocator.hpp',
                  '../allocation-through-release/boost-tree-best-fit/allocator.hpp',
                  '../allocation-through-release/boost-sequential-fit/allocator.hpp')
tensor_sizes = tuple(2 * layers * heads * dimension * 2 * 128 for layers, heads, dimension in
                     ((24, 2, 64), (28, 2, 128), (28, 4, 128), (48, 8, 128)))


def tensor_budget_plan(studies, order, audit, timing):
    result = []
    generator = random.Random(order)
    for size, pattern, groups, names, controls in studies:
        for mode, blocks in [('audit', (audit,)), ('time', timing), ('latency', timing[:3])]:
            if size == 512 and mode == 'latency':
                continue
            for block in blocks:
                configurations = names + controls if mode == 'audit' else names
                cases = [('tensorbudget', block, f'{pattern}-{size}-{groups}-8-rotate-{mode}', name,
                          pattern, size, groups, 8, 'rotate', mode) for name in configurations]
                generator.shuffle(cases)
                result.extend(cases)
    return result


def tensor_placement_plan(stage):
    cases = [(256, pattern, groups, 8) for pattern in ('unsplit', 'mixed') for groups in (192, 216, 224, 232, 240)]
    cases += [(256, 'onepair', 192, 8), (256, 'onepair', 224, 8), (256, 'twopairs', 128, 8),
              (256, 'constant', 224, 8), (256, 'unsplit', 192, 1), (256, 'unsplit', 224, 4),
              (256, 'unsplit', 224, 16), (128, 'unsplit', 192, 8), (64, 'unsplit', 192, 8), (64, 'constant', 192, 8)]
    cases += [(256, f'{survival}-{order}-{fraction}', 224, 8)
              for fraction in (1, 3) for order in ('grouped', 'permuted', 'ascending', 'descending')
              for survival in ('pinned', 'rotating')]
    cases += [(256, pattern, groups, 8) for pattern in ('unsplit', 'mixed') for groups in (244, 248)]
    if stage == 'tensorplacementfactors':
        policies = placement_policies
        generator = random.Random(62029)
        trials = [(block, mode) for mode in ('time', 'audit') for block in placement_blocks]
    else:
        policies = ('grouped', 'recent', 'spread')
        generator = random.Random(5801001)
        trials = [(block, 'time') for block in range(1001, 1019)] + [(1019, 'audit')]
    count = len(policies)
    result, orders = [], {}
    for index, (block, mode) in enumerate(trials):
        generator.shuffle(cases)
        for case in cases:
            slots, pattern, groups, workers = case
            if index % count == 0:
                orders[case] = generator.sample(policies, count)
            for position in range(count):
                policy = orders[case][(position + index) % count]
                result.append(('tensorbudget', block, f'{pattern}-8-{groups}-{workers}-rotate-{mode}',
                               f'slots{slots}.matched.{policy}', pattern, 8, groups, workers, 'rotate', mode))
    return result


def tensor_boundary_plan():
    generator = random.Random(5801601)
    models = ['slots256.matched', 'cxlalloc', 'flat64.coarse']
    sizes = [524280, 524288, 524296]
    orders = {}
    cases = []
    for trial in range(16):
        mode = 'time' if trial < 15 else 'audit'
        generator.shuffle(sizes)
        for size in sizes:
            pattern = f'fixed-{size}'
            if trial % 3 == 0:
                orders[size] = generator.sample(models, 3)
            for position in range(3):
                name = orders[size][(trial + position) % 3]
                kind = 'tensor' if name == 'cxlalloc' else 'tensorbudget'
                cases.append((kind, trial, f'{pattern}-8-1024-8-rotate-{mode}', name,
                              pattern, 8, 1024, 8, 'rotate', mode))
    return cases


def tensor_peer_plan(stage):
    if stage == 'tensorcrossover':
        studies = [(f'split-{count}', streams) for streams in (128, 192, 224)
                   for count in range(0, streams + 1, streams // 4)]
        studies.extend((f'split-{count}', 192) for count in range(56, 96, 8))
        models, first_block, order = peer_models, 1501, 62028
    elif stage == 'tensorpeers':
        studies = [('mixed', count) for count in (64, 128, 192, 224)]
        studies += [(pattern, 192) for pattern in ('unsplit', 'split-24', 'split-48', 'split-96',
                                                   'split-144', 'onepair', 'twopairs')]
        models, first_block, order = peer_models, 1401, 62027
    else:
        model, sizes = peer_controls[stage]
        studies = [('mixed', count) for count in sizes]
        models, first_block, order = (model,), 1401, 62027
    generator = random.Random(order)
    orders = {(pattern, groups, mode): generator.sample(models, len(models))
              for pattern, groups in studies for mode in ('time', 'audit')}
    cases = []
    for index in range(len(peer_models)):
        for pattern, groups, mode in generator.sample(list(orders), len(orders)):
            names = orders[pattern, groups, mode]
            for position in range(len(names)):
                name = names[(position + index) % len(names)]
                kind = 'tensorbudget' if '.' in name else 'tensor'
                cases.append((kind, first_block + index, f'{pattern}-8-{groups}-8-rotate-{mode}', name,
                              pattern, 8, groups, 8, 'rotate', mode))
    return cases


def tensor_plan(stage):
    if stage in peer_stages:
        return tensor_peer_plan(stage)
    if stage == 'tensorboundary':
        return tensor_boundary_plan()
    if stage == 'tensorrecords':
        models = ['slots256.matched', 'slots256.double', 'slots128.matched', 'flat64.coarse']
        studies = [(8, 'twopairs', groups, models, []) for groups in (128, 144, *range(160, 169), 176, 180, 184, 188, 189, 190, 192)]
        studies += [(8, pattern, 192, models, []) for pattern in ('unsplit', 'onepair')]
        return tensor_budget_plan(studies, 58027, 200, range(201, 211))
    if stage in ('tensorpressure', 'tensorgaps'):
        generator = random.Random(5801501)
        targets = (192, 224, 240, 248)
        models = ['slots256.matched', 'flat64.coarse', 'summary64.matched', 'summary64.wide']
        kind = 'tensorbudget'
        if stage == 'tensorgaps':
            targets = (192, 224, 232, 236, *range(238, 253, 2))
            models = ['slots256.matched.gaps']
            kind = 'tensorgaps'
        cases = []
        for block in (*range(1301, 1309), 1325, 1326):
            for groups in generator.sample(targets, len(targets)):
                for mode in generator.sample(('time', 'audit'), 2):
                    for name in generator.sample(models, len(models)):
                        cases.append((kind, block, f'mixed-8-{groups}-8-rotate-{mode}',
                                      name, 'mixed', 8, groups, 8, 'rotate', mode))
        return cases
    if stage in placement_stages:
        return tensor_placement_plan(stage)
    studies = []
    if stage == 'tensorbudget':
        controls = [f'slots{width}.pool{amount}' for width in (64, 128, 256) for amount in (4, 8, 16)]
        for size, populations in ((8, (128, 192, 230, 232, 234, 236, 238, 240)), (64, (1536,)), (512, (12288,))):
            for groups in populations:
                studies.append((size, 'mixed', groups, tensor_matched, controls if size == 512 else []))
        return tensor_budget_plan(studies, 58023, 1, range(101, 106))
    if stage == 'tensorlevels':
        for size in (8, 64, 512):
            names = tensor_matched + ['slots256.double', f'flat{size * 8}.coarse', f'flat{size * 8}.wide']
            if size > 8:
                names += [f'summary{size * 8}.{grain}' for grain in ('wide', 'coarse')]
            targets = [(pattern, size * 24) for pattern in ('mixed', *tensor_split_counts)]
            if size == 8:
                targets += [(pattern, 128) for pattern in ('mixed', *tensor_split_counts)]
                targets += [('twopairs', 189), ('twopairs', 190), ('mixed', 238)]
            studies.extend((size, pattern, groups, names, []) for pattern, groups in targets)
        return tensor_budget_plan(studies, 58024, 200, range(201, 211))
    comparisons = ['trees1', 'trees64', 'sequential', 'flat', 'flat64', 'summary', 'summary64']
    configurations = [f'slots{width}' for width in widths] + comparisons
    if stage == 'tensor':
        for pattern in ('steady', 'shifted', 'smallfirst', 'largefirst', 'cache', 'mixed'):
            for groups in (128, 192, 230, 240):
                names = configurations + (['cacheflat', 'cacheflat64', 'cachesummary', 'cachesummary64'] if pattern == 'cache' else [])
                studies.append((pattern, 8, groups, 8, 'rotate', names))
        for workers, assignment in ((1, 'local'), (8, 'local'), (16, 'rotate')):
            studies.append(('mixed', 8, 192, workers, assignment, configurations))
    else:
        for size in (64, 512):
            for pattern in ('steady', 'shifted', 'mixed'):
                studies.append((pattern, size, size * 24, 8, 'rotate',
                                ['slots64', 'slots128', 'trees64', 'trees512', 'flat', 'flat64', 'summary', 'summary64']))
    result = []
    for pattern, size, groups, workers, assignment, names in studies:
        for mode, repeats in (('audit', 1), ('time', 5), ('latency', 3)):
            if stage == 'tensorlarge' and mode == 'latency':
                continue
            for block in range(1, 1 + (1 if stage == 'tensorlarge' else repeats)):
                cases = [('tensor', block, f'{pattern}-{size}-{groups}-{workers}-{assignment}-{mode}', name,
                          pattern, size, groups, workers, assignment, mode) for name in names]
                random.Random(58022 + len(result)).shuffle(cases)
                result.extend(cases)
    return result


def tensor_group(pattern, index, epoch, generator):
    if pattern == 'constant':
        return [4 << 20] * 8
    if pattern in tensor_split_counts:
        units = []
        for triple in range(2):
            split = generator.randint(1, 7)
            units.extend((split, 8 - split, 16) if triple < tensor_split_counts[pattern] else (8, 8, 8))
        first = generator.randint(1, 57)
        units.extend((first * 8, (58 - first) * 8))
        return [count * 65536 for count in units]
    if pattern in ('steady', 'shifted'):
        delta = int(pattern == 'shifted' and epoch > 0)
        return [(2048 + change) * 4096 * 2 for change in (-delta, delta)]
    if pattern == 'cache' or (pattern == 'mixed' and index % 2 == 0):
        small, medium, large, largest = tensor_sizes
        return ([largest, medium] + [small] * 3 if (epoch // 2) % 2 == 0 else
                [large] * 2 + [medium] * 3 + [small] * 5)
    batch = generator.choice((1, 2, 4, 8))
    tokens = 4096 // batch
    split = generator.randint(128, tokens - 128)
    sizes = [batch * length * 4096 * 2 for length in (split, tokens - split)]
    if pattern in ('smallfirst', 'largefirst'):
        sizes.sort(reverse=pattern == 'largefirst')
    return sizes


def tensor_stream_bytes(pattern):
    return int(pattern.split('-')[1]) if pattern.startswith('fixed-') else 32 << 20


def tensor_trace(pattern, groups, block):
    stream_bytes = tensor_stream_bytes(pattern)
    generator = random.Random(58022 + block)
    partial = pattern.startswith('split-')
    if partial:
        per_worker = int(pattern.split('-')[1]) // 8
        selector = random.Random(6202700 + block)
        selected = {stream for rank in range(8)
                    for stream in selector.sample(range(rank, groups, 8), groups // 8)[:per_worker]}
    controlled = pattern.startswith(('pinned-', 'rotating-'))
    if controlled:
        survival, order, fraction = pattern.split('-')
        replaced = int(fraction)
        generator = random.Random(310000 + block)
        width = groups // 4
        splits = [generator.randint(1, 57) for _ in range(width)]
    live = {}
    objects = 0
    rounds = 3 if pattern.startswith('fixed-') else 8 if groups < 4096 else 4
    phases = 2 * rounds + 2
    lines = [[] for _ in range(phases)]
    for epoch in range(rounds + 2):
        for index in range(groups):
            if 0 < epoch <= rounds:
                if controlled:
                    start = epoch - 1 if survival == 'rotating' else 0
                    if (index // width - start) % 4 >= replaced:
                        continue
                if (partial or pattern in ('mixed', 'constant') or pattern in tensor_split_counts) and index % 2 == 0 and (index // 2 + epoch) % 2:
                    continue
                if pattern in ('steady', 'shifted') and index // 16 % rounds != epoch - 1:
                    continue
            if epoch:
                for identity, size in live.pop(index):
                    lines[2 * epoch - 1].append(f'{2 * epoch - 1} {index} {-identity} {size}\n')
            if epoch <= rounds:
                if controlled:
                    split = splits[index % width]
                    sizes = [512 << 10] * 6 + [split << 19, (58 - split) << 19]
                elif pattern.startswith('fixed-'):
                    sizes = [stream_bytes]
                elif partial:
                    sizes = tensor_group('onepair' if index in selected else 'unsplit', index, epoch, generator)
                else:
                    sizes = tensor_group(pattern, index, epoch, generator)
                if sum(sizes) != stream_bytes:
                    raise ValueError('unexpected tensor group size')
                live[index] = []
                for size in sizes:
                    objects += 1
                    live[index].append((objects, size))
                    lines[2 * epoch].append(f'{2 * epoch} {index} {objects} {size}\n')
        if controlled and epoch <= rounds:
            allocations = lines[2 * epoch]
            if order == 'permuted':
                generator.shuffle(allocations)
            if order in ('ascending', 'descending'):
                allocations.sort(key=lambda event: int(event.split()[3]), reverse=order == 'descending')
    if live or sum(map(len, lines)) != 2 * objects:
        raise ValueError('unbalanced tensor history')
    header = f'{phases} {objects}\n' + ' '.join(map(str, range(phases))) + '\n'
    return (header + ''.join(''.join(phase) for phase in lines)).encode(), objects, phases


def tensor_input(case, temporary):
    _, block, _, _, pattern, size, groups, workers, assignment, mode = case
    trace = temporary / f'{pattern}-{groups}-{block}.events'
    if not trace.exists():
        contents, _, _ = tensor_trace(pattern, groups, block)
        trace.write_bytes(contents)
    with trace.open('rb') as source:
        phases, objects = map(int, source.readline().split())
    metadata = [workers, size * 1024, groups * tensor_stream_bytes(pattern), objects, phases, hashlib.sha256(trace.read_bytes()).hexdigest()]
    return [workers, 1, size * 1024, mode, trace, assignment], metadata


def build_tensor(name, temporary):
    output = temporary / name
    if output.exists():
        return output
    flags = ['-O3', '-march=native', '-DNDEBUG', '-pthread', '-Wall', '-Wextra', '-Werror',
             '-I../../include', '-I../../../blockmalloc/include']
    inputs = []
    adapter = Path('../allocation-through-release')
    name, _, budget = name.partition('.')
    budget, _, placement = budget.partition('.')
    if placement == 'histogram':
        flags.append('-DNESTEDSLOTBOXMALLOC_LIVE_HISTOGRAM')
    if placement == 'gaps':
        flags.append('-DTENSOR_GAPS')
    if placement in ('recent', 'spread', 'singleminimum', 'groupedlatest'):
        experimental_header(temporary, placement, False)
        flags.insert(0, '-I' + str(temporary))
    if budget:
        flags.append('-DTENSOR_BUDGET')
    if name.startswith('slots'):
        if budget in ('matched', 'double'):
            flags.append(f'-DTENSOR_MATCHED_BUDGET={2 if budget == "double" else 1}')
        elif budget:
            flags.append('-DTENSOR_RECORD_MEBIBYTES=' + str(int(budget.removeprefix('pool'))))
        adapter /= 'nestedslotboxmalloc'
        width = int(name[5:])
        flags += [f'-DNESTEDSLOTBOXMALLOC_SLOTS_PER_NODE={width}', f'-DBOX_FANOUT={width}']
        inputs.append(output.with_suffix('.o'))
        subprocess.run(['gcc', '-std=gnu11', *flags, '-c', 'records.c', '-o', inputs[0]], check=True, timeout=90)
    elif name in control_objects:
        adapter /= name
        flags += ['-iquote', str(dependencies / 'lightning/inc' if name == 'lightning' else dependencies)]
        inputs += [dependencies / 'objects' / (part + '.o') for part in control_objects[name]]
        inputs += ['-lrt', '-ldl']
    elif name == 'cxlalloc':
        adapter /= name
        flags += ['-iquote', str(cxlalloc_header.parent)]
        inputs += [cxlalloc_library, '-lrt', '-ldl']
    elif name.startswith('trees'):
        adapter /= 'boost-tree-best-fit'
        flags.append('-DTREE_REGIONS=' + name[5:])
    elif name == 'sequential':
        adapter /= 'boost-sequential-fit'
        flags.append('-DTENSOR_BOOST')
    elif bitmap := re.fullmatch(r'(cache)?(flat|summary)(64|512|4096)?', name):
        adapter = Path('../fanout-selection/flat-bitmap')
        unit = 524288 if name.startswith('cache') or budget == 'coarse' else 65536 if budget == 'wide' else 8192
        flags += ['-DBITMAP_REGIONS=' + (bitmap[3] or '1'),
                  '-DBITMAP_UNIT_BYTES=' + str(unit)]
        if 'summary' in name:
            flags.append('-DBITMAP_SUMMARY')
    else:
        raise ValueError(name)
    subprocess.run(['g++', '-std=gnu++17', *flags, '-DTENSOR_HISTORY', '-DUSE_THREADS=0', '-I', adapter,
                    '../dynamic-tensor/main.cpp', *inputs, '-o', output], check=True, timeout=120)
    return output


def plan(stage):
    if stage in tensor_stages:
        return tensor_plan(stage)
    if stage in scales:
        result=[]
        for size in scales[stage]:
            target=size*(768 if stage=='scale' else 960)
            configurations=[('slots64',0),('slots128',0)]+[(f'trees{count}',count) for count in (64,512,4096) if count<=size*8]
            if size==1792:configurations=configurations[1:]
            for block in range(1,4 if stage=='scale' else 2):
                cases=[('pages',block,f'pages{size}',name,count,7,1,8,0,target,2,size*1024,64)
                       for name,count in configurations]
                random.Random(66000+size+block).shuffle(cases)
                result.extend(cases)
        return result
    if stage=='reclamation':
        return [('reclamation',block,f'schedule{schedule}',64,schedule)
                for block in range(1,25) for schedule in range(8)]
    if stage=='smoke':
        return [('concurrent',0,'smoke',width,8,2048,2,1,0) for width in widths]+[('address',0,'logical',64)]
    if stage=='diagnose':
        result=[('serialized',0,'replay',width) for width in widths]
        for block in range(1,6):
            cases=[('concurrent',block,'rotation' if rotate else 'stable',width,workers,94720,16,rotate,0)
                   for width in widths for workers in (1,8) for rotate in (0,1)]
            random.Random(56000+block).shuffle(cases)
            result.extend(cases)
        return result
    if stage=='filter':
        result=[]
        randomizer=random.Random(58019)
        pairs=[(width,name,distribution,rotate) for width in (64,128)
               for name,distribution,rotate in [('fixed504',4,0),('fixed512',5,0),('fixed600',3,0),('rotation',0,1)]]
        starts={pair:randomizer.randrange(2) for pair in pairs}
        for block in range(1,14):
            mode='elapsed' if block<=10 else 'counts'
            randomizer.shuffle(pairs)
            for pair in pairs:
                width,name,distribution,rotate=pair
                first=(starts[pair]+block)%2
                for enabled in (first,1-first):
                    policy='apply' if enabled else 'ignore'
                    result.append(('regions',block,name+'-'+mode,f'slots{width}.{policy}',0,distribution,rotate,8,0,64,4,8,enabled))
        return result
    if stage=='paired':
        result=[]
        for mode,repeats in [('elapsed',10),('replacement',5)]:
            for block in range(1,repeats+1):
                randomizer=random.Random(65000+block+100*repeats)
                pairs=[(name,distribution,rotate,width) for width in (64,128)
                       for name,distribution,rotate in [('fixed504',4,0),('fixed512',5,0),('fixed600',3,0),
                                                        ('rotation',0,1),('variable',2,1),('boundary',1,1)]]
                randomizer.shuffle(pairs)
                for name,distribution,rotate,width in pairs:
                    order=['baseline','candidate']
                    if (block+distribution+width//64)%2:order.reverse()
                    result.extend(('regions',block,name+'-'+mode,f'slots{width}.{variant}',0,distribution,
                                   rotate,8,2 if mode=='replacement' else 0,64,4) for variant in order)
        return result
    if stage=='frontier':
        result=[]
        configurations=[('slots64',0),('slots128',0)]+[(f'trees{count}',count) for count in (512,1024,2048,4096)]
        for mode,repeats in [('elapsed',10),('replacement',5),('counts',3),('capacity',3)]:
            for block in range(1,repeats+1):
                cases=[('regions',block,f'rotation{target}-{mode}',configuration,partitions,0,1,8,
                        2 if mode=='replacement' else 0,target,32)
                       for target in (range(104,129,4) if mode=='capacity' else (64,96))
                       for configuration,partitions in configurations if mode!='counts' or partitions]
                random.Random(63000+block+100*repeats+int(mode=='capacity')).shuffle(cases)
                result.extend(cases)
        return result
    if stage=='readers':
        result=[]
        for mode,repeats in [('elapsed',10),('counts',3)]:
            for block in range(1,repeats+1):
                cases=[('regions',block,f'{name}.{readers}-{mode}',configuration,0,distribution,rotate,8,0,64,4,readers)
                       for name,distribution,rotate in [('fixed600',3,0),('fixed512',5,0),('rotation',0,1)]
                       for configuration in ('slots64.registered','slots128.registered','slots128.registeredcreate')
                       for readers in (8,16,32)]
                random.Random(64000+block+100*repeats).shuffle(cases)
                result.extend(cases)
        return result
    if stage=='search':
        result=[]
        for mode,repeats in [('elapsed',5),('latency',3),('counts',3)]:
            for block in range(1,repeats+1):
                cases=[('regions',block,f'{name}-{mode}',f'slots{width}.{policy}',0,distribution,rotate,8,int(mode=='latency'),64,4)
                       for name,distribution,rotate in [('fixed600',3,0),('fixed512',5,0),('fixed520',6,0),('rotation',0,1)]
                       for width in (64,128)
                       for policy in ('original','scan','create','order')]
                random.Random(62000+block+100*repeats+int(mode=='counts')).shuffle(cases)
                result.extend(cases)
        return result
    if stage=='sustained':
        result=[]
        for mode,repeats in [('elapsed',10),('latency',5)]:
            for block in range(1,repeats+1):
                cases=[('regions',block,f'rotation{target}-{mode}',configuration,partitions,0,1,8,int(mode=='latency'),target,32)
                       for target in (64,96)
                       for configuration,partitions in [('slots64',0),('slots128',0),('trees512',512),('trees1024',1024)]]
                random.Random(61000+block+100*int(mode=='latency')).shuffle(cases)
                result.extend(cases)
        return result
    if stage=='supplement':
        result=[]
        for subset in (patterns[1:2],patterns[:1]+patterns[2:]):
            for mode,repeats in [('elapsed',5),('latency',3)]:
                for block in range(1,repeats+1):
                    cases=[('regions',block,name+'-'+mode,'slots'+str(width) if width else 'trees'+str(regions),
                            regions,size,rotate,8,int(mode=='latency'),64,0)
                           for name,size,rotate in subset
                           for width,regions in [(width,0) for width in widths]+[(0,count) for count in (32,64,128,256,512,1024)]]
                    random.Random(58000+block+100*int(mode=='latency')).shuffle(cases)
                    result.extend(cases)
            if len(subset)==1:
                for block in range(1,6):
                    cases=[('concurrent',block,f'extra{extra:03d}',1024,8,94720,16,1,extra)
                           for extra in (0,1,7,8,16,64,256)]
                    random.Random(59000+block).shuffle(cases)
                    result.extend(cases)
        return result
    result=[]
    for mode,repeats in [('elapsed',5),('latency',3)]:
        for block in range(1,repeats+1):
            cases=[('regions',block,name+'-'+mode,regions,regions,size,rotate,8,int(mode=='latency'),64,0)
                   for name,size,rotate in patterns for regions in (0,8,16,32)]
            random.Random(57000+block+100*int(mode=='latency')).shuffle(cases)
            result.extend(cases)
    return result

ledger_columns='trial kind block workload configuration status rows elapsed_milliseconds throttled_periods throttled_microseconds cpu_microseconds memory_limit_hits oom_kills'.split()

def controller_directories(process=Path('/proc/self')):
    memberships={}
    for line in (process/'cgroup').read_text().splitlines():
        _,names,member=line.split(':',2)
        for name in names.split(','):
            memberships[name]=Path(member)
    required={'cpu','cpuacct','memory'}
    directories={}
    for line in (process/'mountinfo').read_text().splitlines():
        description,filesystem=line.split(' - ',1)
        kind,_,options=filesystem.split()[:3]
        if kind!='cgroup':
            continue
        root,mount=(Path(re.sub(r'\\([0-7]{3})',lambda match:chr(int(match[1],8)),field))
                    for field in description.split()[3:5])
        for name in required.intersection(options.split(','),memberships):
            member=memberships[name]
            if '..' in member.parts:
                continue
            candidate=mount/(member.relative_to(root) if member.is_relative_to(root) else member.relative_to('/'))
            processes=candidate/'cgroup.procs'
            if processes.is_file() and str(os.getpid()) in processes.read_text().split():
                directories[name]=candidate
    missing=required-directories.keys()
    if missing:
        raise RuntimeError('current process not found in cgroup v1 controllers: '+', '.join(sorted(missing)))
    return directories

def read_counts(path):
    return {name:int(value) for name,value in (line.split() for line in path.read_text().splitlines())}

def counters(groups):
    processor=read_counts(groups['cpu']/'cpu.stat')
    memory=groups['memory']
    return (processor['nr_throttled'],processor['throttled_time'],
            int((groups['cpuacct']/'cpuacct.usage').read_text()),
            int((memory/'memory.failcnt').read_text()),
            read_counts(memory/'memory.oom_control').get('oom_kill'))

def differences(before,after):
    if (before[-1] is None)!=(after[-1] is None):
        raise RuntimeError('memory.oom_control changed during the measurement')
    values=[end-start for start,end in zip(before,after) if end is not None]
    if min(values)<0:
        raise RuntimeError('cgroup v1 counter reset during the measurement')
    periods,throttle,usage,hits=values[:4]
    return periods,throttle//1000,usage//1000,hits,values[4] if len(values)==5 else None

def preflight(workers=8):
    if platform.system()!='Linux' or platform.machine() not in ('x86_64','aarch64'):
        raise RuntimeError('Linux x86_64 or aarch64 required')
    os.environ['CUDA_VISIBLE_DEVICES']=''
    if os.getenv('LD_PRELOAD') or os.getenv('LD_AUDIT'):
        raise RuntimeError('use uninstrumented image')
    groups=controller_directories()
    quota=int((groups['cpu']/'cpu.cfs_quota_us').read_text())
    period=int((groups['cpu']/'cpu.cfs_period_us').read_text())
    memory=int((groups['memory']/'memory.limit_in_bytes').read_text())
    allowed=sorted(os.sched_getaffinity(0))
    if period<=0 or (quota!=-1 and quota<workers*period) or len(allowed)<workers or allowed[workers-1]>=1024:
        raise RuntimeError(f'need at least {workers} allowed processors and sufficient cgroup v1 CPU time')
    if not (3<<30)<=memory<(1<<60):
        raise RuntimeError('need a finite cgroup v1 memory limit of at least 3 GiB')
    if memory-int((groups['memory']/'memory.usage_in_bytes').read_text()) < 2<<30:
        raise RuntimeError('less than 2 GiB of container memory left')
    if read_counts(groups['memory']/'memory.oom_control')['under_oom']:
        raise RuntimeError('memory controller is under pressure')
    observable=counters(groups)[-1] is not None
    processors=allowed[:workers]
    os.sched_setaffinity(0,processors)
    if set(os.sched_getaffinity(0))!=set(processors):
        raise RuntimeError('processor binding changed during preflight')
    return groups,{'architecture':platform.machine(),'linux_release':'.'.join(platform.release().split('.')[:2]),
            'cgroup_version':1,'oom_kills_observable':observable,
            'cpu_quota':quota/period if quota!=-1 else None,'allowed_count':len(allowed),'representative_processors':len(processors),
            'memory_limit_bytes':memory,'compiler':subprocess.check_output(['gcc','-dumpfullversion','-dumpversion'],text=True).strip(),
            'record_index_bits':32,'allocator_header_sha256':allocator_header_sha256,
            'blockmalloc_commit':blockmalloc_commit}

def experimental_header(temporary,policy,counted):
    source=(directory/'../../include/nestedslotboxmalloc/nestedslotboxmalloc.h').read_text()
    def change(anchor,replacement):
        nonlocal source
        if source.count(anchor)!=1:raise ValueError('allocator source changed')
        source=source.replace(anchor,replacement)
    if policy in ('recent', 'singleminimum'):
        change('spread ? 0 : nestedslotboxmalloc_search_group(usage.multiple)', '0')
        start=source.index('        if (head->placement == NESTEDSLOTBOXMALLOC_SPREAD) starts[0] = offset;')
        end=source.index('        nestedslotboxmalloc_record_change(context.access);',start)
        update = 'starts[0] = offset;' if policy == 'recent' else 'if (starts[0] > offset) starts[0] = offset;'
        source = source[:start] + '        ' + update + '\n' + source[end:]
    if policy == 'groupedlatest':
        change('if (starts[group] > offset) starts[group] = offset;', 'starts[group] = offset;')
    if policy in ('spread', 'first-fit', 'sibling-best-fit'):
        placement = policy.upper().replace('-', '_')
        change('head->placement = placement;', f'head->placement = NESTEDSLOTBOXMALLOC_{placement};')
    if policy=='reclamation':
        anchor='    unsigned attempt = 0;\n    while (!blockmalloc_mutex_try_lock'
        change(anchor,'    group = actor;\n'+anchor)
        anchor='    if (parent->level == 2 &&\n        atomic_load_explicit(&parent->child_run_bound[slot]'
        change(anchor,'    if (actor == 1 && schedule < 2 && parent->level == 2 && slot == 16 && preferred != slot) rendezvous();\n'+anchor)
        anchor='        empty = nestedslotboxmalloc_detach_child(context, box, slot);'
        change(anchor,'        if (actor && schedule >= 2 && schedule <= 4 && box->level == 2) rendezvous();\n'+anchor)
        anchor='    uint32_t readers = atomic_load_explicit(&context->head->registered_accesses, memory_order_seq_cst);'
        change(anchor,anchor+'\n    if (actor == 1 && (schedule == 5 || schedule == 6)) rendezvous();')
        anchor='            if (position - base >= width) break;'
        change(anchor,anchor+'\n            if (actor == 1 && schedule == 7 && reader == &context->head->access[2]) rendezvous();')
    if policy.startswith('registered'):
        enter=source.index('#ifdef __linux__',source.index('nestedslotboxmalloc_enter('))
        end=source.index('    uint32_t bit =',enter)
        source=source[:enter]+"""    unsigned group = active_reader;
    blockmalloc_mutex_lock(&head->access[group].lock, &head->failed);
"""+source[end:]
        if counted:
            anchor='    uint64_t width = nestedslotboxmalloc_slot_offset(parent->level, 1);'
            change(anchor,'    unsigned long started = observation_nanoseconds();\n    ++closures;\n'+anchor)
            anchor='        readers &= readers - 1;'
            change(anchor,'        ++scanned_readers;\n'+anchor)
            anchor='            if (position - base >= width) break;'
            change(anchor,anchor+'\n            ++reader_waits;')
            anchor='}\n\nstatic inline bool nestedslotboxmalloc_detach_child'
            change(anchor,'    closure_nanoseconds += observation_nanoseconds() - started;\n'+anchor)
    if policy=='registeredfilter':
        source='extern unsigned long long leaf_exclusion_mask;\n'+source
        change('available &= ~atomic_load_explicit(&excluded[first / 64], memory_order_relaxed);',
               'available &= ~(leaf_exclusion_mask & atomic_load_explicit(&excluded[first / 64], memory_order_relaxed));')
    if policy=='scan':
        change('uint8_t minimum = nestedslotboxmalloc_prefix_groups(usage.multiple);','uint8_t minimum = 0;')
    if policy=='order':
        anchor='    uint64_t changes = 0;'
        change(anchor,'    hint &= ~(8ull * NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE * NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE - 1);\n'+anchor)
    if policy in ('create','registeredcreate'):
        anchor='    unsigned preferred = nestedslotboxmalloc_slot_index(box->level, hint);'
        change(anchor,"""    if (box->level == 2 && nestedslotboxmalloc_next_slot(box->slots.free_mask, 0,
            NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE, memory_order_relaxed) < NESTEDSLOTBOXMALLOC_SLOTS_PER_NODE) {
        uint64_t fresh = nestedslotboxmalloc_create_child(context, box, usage);
        if (fresh != NESTEDSLOTBOXMALLOC_ALLOCATION_FAILURE) return fresh;
    }
"""+anchor)
    if counted:
        for anchor,field in [('uint8_t minimum_groups) {','candidate_probes'),
                             ('nestedslotboxmalloc_find_slot_run(const nestedslotboxmalloc_slots *slots, unsigned length) {','bitmap_searches')]:
            change(anchor,anchor+'\n    ++'+field+';')
        change('< minimum_groups) return false;', '< minimum_groups) { ++prefix_exclusions; return false; }')
        anchor='    nestedslotboxmalloc_publish_child(parent, slot);'
        change(anchor,'    ++child_creations;\n'+anchor)
    path=temporary/'nestedslotboxmalloc/nestedslotboxmalloc.h'
    path.parent.mkdir(parents=True,exist_ok=True)
    path.write_text(source)

def build(case, temporary):
    kind,_,workload,width=case[:4]
    if kind in tensor_kinds:return build_tensor(width, temporary)
    if kind=='pages':kind='regions'
    policy=''
    counted=workload.endswith('-counts')
    if kind=='regions':
        name,_,policy=str(width).partition('.')
        if policy in ('apply','ignore'):policy='registeredfilter'
        width=int(name[5:]) if name.startswith('slots') else 64
    executable=temporary/(kind+str(width)+policy+('counts' if counted else ''))
    if executable.exists():return executable
    flags=['-O3','-pthread','-I../../include','-I../../../blockmalloc/include','-Wall','-Wextra','-Werror']
    if kind=='regions':
        flags+=['-march=native','-DNDEBUG']
        record=temporary/f'records{width}.o'
        count_misses=counted and name.startswith('trees')
        driver=temporary/('partitions.o' if count_misses else 'regions.o')
        if not driver.exists():
            subprocess.run(['g++','-std=gnu++17',*flags,f'-DCOUNT_PARTITION_MISSES={int(count_misses)}','-c','regions.cpp','-o',driver],check=True,timeout=120)
        if policy=='baseline':
            flags[:0]=['-I'+str(temporary/'baseline'),'-DPAIRED_BASELINE']
        elif policy and policy!='candidate':
            experimental_header(temporary,policy,counted)
            flags.insert(0,'-I'+str(temporary))
        subprocess.run(['gcc','-std=gnu11',*flags,f'-DNESTEDSLOTBOXMALLOC_SLOTS_PER_NODE={width}',
                        '-c','records.c','-o',record],check=True,timeout=90)
        subprocess.run(['g++','-pthread',driver,record,'-o',executable],check=True,timeout=30)
    else:
        if kind=='reclamation':
            experimental_header(temporary,kind,False)
            flags.insert(0,'-I'+str(temporary))
        subprocess.run(['gcc','-std=c11','-D_DARWIN_C_SOURCE',*flags,f'-DNESTEDSLOTBOXMALLOC_SLOTS_PER_NODE={width}',
                        kind+'.c','-o',executable],check=True,timeout=90)
    return executable

def execute(command,limit):
    with tempfile.TemporaryFile() as output,subprocess.Popen(command,start_new_session=True,stdout=output) as process:
        try:
            process.wait(timeout=limit)
            status='success' if process.returncode==0 else 'exit-'+str(process.returncode)
        except subprocess.TimeoutExpired:
            status='timeout'
        finally:
            if process.poll()!=0:
                try:os.killpg(process.pid,signal.SIGKILL)
                except ProcessLookupError:pass
                process.wait()
        output.seek(0)
        return status, list(csv.reader(output.read().decode().splitlines()))

def source_digest(paths):
    return hashlib.sha256(b''.join(hashlib.sha256(path.read_bytes()).digest() for path in paths)).hexdigest()


def manifest(stage=None):
    paths=['run.py','accept.py','reclamation.c','regions.cpp','records.c','concurrent.c','placement.h','address.c','serialized.c',
           '../../include/nestedslotboxmalloc/nestedslotboxmalloc.h','../../../blockmalloc/include/blockmalloc/blockmalloc.h',
           '../../../blockmalloc/include/blockmalloc/lock.h']
    if stage in tensor_stages:
        paths.extend(tensor_sources)
    if stage in peer_controls:
        paths.append(f'../allocation-through-release/{peer_controls[stage][0]}/allocator.hpp')
    if stage in cxlalloc_stages:
        paths.append('../allocation-through-release/cxlalloc/allocator.hpp')
    return source_digest(directory/name for name in paths)

def prepare_baseline(include,temporary):
    header=Path('nestedslotboxmalloc/nestedslotboxmalloc.h')
    data=(include/header).read_bytes()
    if hashlib.sha256(data).hexdigest()!=baseline_digest:
        raise ValueError('baseline header differs from commit 181f680')
    target=temporary/'baseline'/header
    target.parent.mkdir(parents=True)
    target.write_bytes(data)

def available_memory(memory):
    container=int((memory/'memory.limit_in_bytes').read_text())-int((memory/'memory.usage_in_bytes').read_text())
    system=next(int(line.split()[1])*1024 for line in Path('/proc/meminfo').read_text().splitlines() if line.startswith('MemAvailable:'))
    return container,system

def memory_required(body_mebibytes):
    return (body_mebibytes<<20)+(body_mebibytes<<15)+(64<<30)

def page_rows(rows,available):
    result=[]
    for data,sample in zip(rows[::2],rows[1::2]):
        if sample[:2]!=['residency',data[columns['regions'].split().index('epoch')]]:raise ValueError('missing residency observation')
        result.append([*data,*sample[2:],*available])
    return result

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('stage',choices=('preflight','reclamation','smoke','diagnose','regions','supplement','sustained','search','frontier','readers','paired','filter',*tensor_stages,*scales))
    parser.add_argument('node',choices=('A','B','C'))
    parser.add_argument('--baseline-include',type=Path)
    args=parser.parse_args()
    if (args.stage=='paired')!=(args.baseline_include is not None):
        parser.error('only paired requires --baseline-include')
    if args.baseline_include:args.baseline_include=args.baseline_include.resolve()
    os.chdir(directory)
    resource.setrlimit(resource.RLIMIT_CORE,(0,0))
    groups,settings=preflight(16 if args.stage in ('tensor',*placement_stages) else 8)
    settings['manifest']=manifest(args.stage)
    if args.stage in peer_controls:
        control = peer_controls[args.stage][0]
        artifacts = [dependencies / 'objects' / (part + '.o') for part in control_objects[control]]
        headers = [dependencies / 'buddy_alloc.h'] if control == 'binary-buddy' else sorted((dependencies / 'lightning/inc').glob('*.h'))
        settings['control_sha256'] = source_digest([*headers, *artifacts])
    if args.stage in cxlalloc_stages:
        settings['cxlalloc_header_sha256']=hashlib.sha256(cxlalloc_header.read_bytes()).hexdigest()
        settings['cxlalloc_library_sha256']=hashlib.sha256(cxlalloc_library.read_bytes()).hexdigest()
    if args.stage=='paired':settings['baseline_header']=baseline_digest
    if args.stage=='preflight':
        cores=set()
        domains=set()
        for processor in os.sched_getaffinity(0):
            location=Path('/sys/devices/system/cpu')/f'cpu{processor}'
            topology=location/'topology'
            pair=[topology/'physical_package_id',topology/'core_id']
            if all(item.is_file() for item in pair):
                cores.add(tuple(int(item.read_text()) for item in pair))
            domains.update(node.name for node in location.glob('node[0-9]*'))
        settings['observed_core_count']=len(cores) or None
        settings['observed_numa_node_count']=len(domains) or None
        print(json.dumps(settings,sort_keys=True,indent=2))
        return
    if args.stage in ('regions','supplement','sustained','search','frontier','readers','paired','filter',*tensor_stages,*scales):
        macros=subprocess.check_output(['g++','-E','-dM','-include','boost/version.hpp','-x','c++','/dev/null'],text=True)
        settings['boost_version']=int(next(line for line in macros.splitlines() if line.startswith('#define BOOST_VERSION ')).split()[2])
    start=datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    name='nestedslotboxmalloc-'+args.node+'-'+args.stage+'-'+start+'-'+uuid4().hex[:12]
    target=Path(name)
    target.mkdir()
    settings.update({'stage':args.stage,'node':args.node,'start':start})
    (target/'environment.json').write_text(json.dumps(settings,sort_keys=True,indent=2)+'\n')
    cases=plan(args.stage)
    print(target,len(cases),'cases',flush=True)
    duration = 21600 if args.stage in scales else 2400
    deadline = time.monotonic() + (5400 if args.stage == 'tensorplacementfactors' else duration)
    recorded=0
    with tempfile.TemporaryDirectory(dir=directory) as temporary,(target/'runs.csv').open('w') as log:
        if args.stage=='paired':prepare_baseline(args.baseline_include,Path(temporary))
        ledger=csv.writer(log)
        ledger.writerow(ledger_columns)
        for index,case in enumerate(cases,1):
            if time.monotonic()>=deadline:break
            kind,block,workload,configuration=case[:4]
            executable=build(case,Path(temporary))
            parameters=case[4:]
            if kind in tensor_kinds:
                parameters,metadata=tensor_input(case,Path(temporary))
                if min(available_memory(groups['memory']))<memory_required(metadata[1]):
                    print('insufficient memory for next tensor history',flush=True)
                    break
            if kind=='pages':
                available=available_memory(groups['memory'])
                required=memory_required(case[-2])
                print('body MiB',case[-2],'required bytes',required,'container/system available bytes',*available,flush=True)
                if min(available)<required:
                    print('insufficient memory for next size',flush=True)
                    break
            started=time.monotonic()
            before=counters(groups)
            status,rows=execute([executable,*map(str,parameters)],max(1,min(2400 if kind=='pages' else 150,deadline-started)))
            if kind in tensor_kinds:rows=[[*metadata,*row] for row in rows]
            if kind=='pages':
                if status=='success' and len(rows)%2:raise ValueError('partial page observation')
                rows=page_rows(rows,available)
            elapsed=round((time.monotonic()-started)*1000)
            changes=differences(before,counters(groups))
            path=target/(kind+'.csv')
            exists=path.exists()
            with path.open('a') as data:
                writer=csv.writer(data)
                if not exists:writer.writerow(['trial',*columns[kind].split()])
                for row in rows:
                    if len(row)!=len(columns[kind].split()):raise ValueError('unexpected field count')
                    writer.writerow([index,*row])
            ledger.writerow([index,kind,block,workload,configuration,status,len(rows),elapsed,*changes])
            recorded=index
            log.flush()
            print(index,status,elapsed,'ms',flush=True)
            if changes[-1] or status!='success' or (kind in ('pages',*tensor_kinds) and changes[-2]):break
    print('results',target,flush=True)
    if not recorded:raise RuntimeError('no trial started')
    subprocess.run([sys.executable,'accept.py',target],check=True)

if __name__=='__main__':main()
