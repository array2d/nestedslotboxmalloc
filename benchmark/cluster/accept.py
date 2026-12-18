from collections import Counter,defaultdict
from hashlib import sha256
from io import BytesIO
from pathlib import Path
from statistics import median
import csv
import json
import re
import sys
import tarfile
import run

def require(condition):
    if not condition:
        raise ValueError('result violates the frozen experiment protocol')

def read(path):
    with path.open() as source:
        return list(csv.DictReader(source))

def digest(path):
    return sha256(path.read_bytes()).hexdigest()

def check_gaps(key, values, snapshot):
    failure = values['failed_request']
    if not failure:
        require(snapshot == '-')
        return
    rank, *entries = snapshot.split()
    offsets = dict(tuple(map(int, entry.split(':'))) for entry in entries)
    require(len(offsets) == len(entries))
    completed = values['completed_phases']
    live, refused = {}, {}
    for event in run.tensor_trace(*key)[0].splitlines()[2:]:
        step, stream, identity, length = map(int, event.split())
        if step > completed:
            break
        if identity < 0:
            del live[-identity]
            continue
        worker = (stream + step) % values['workers']
        if step == completed and identity not in offsets:
            refused.setdefault(worker, length)
            continue
        require(worker not in refused)
        live[identity] = length
    require(live.keys() == offsets.keys() and refused and int(rank) == min(refused) and refused[int(rank)] == failure)
    unit = 1 << 19
    ends = [0] * (values['body_mebibytes'] // 128)
    gaps = []
    for identity, offset in sorted(offsets.items(), key=lambda pair: pair[1]):
        require(0 <= offset < values['body_mebibytes'] << 20 and offset % unit == 0)
        box, start = divmod(offset // unit, 256)
        end = start + (live[identity] + unit - 1) // unit
        require(ends[box] <= start and end <= 256)
        gaps.append(start - ends[box])
        ends[box] = end
    gaps.extend(256 - end for end in ends)
    needed = (failure + unit - 1) // unit
    values.update(free_slots=sum(gaps), largest_gap=max(gaps), needed=needed,
                  cause='总量不足' if sum(gaps) < needed else '盒内连续段不足' if max(gaps) < needed else '存在可用段')


def check_tensor(case, row, cache):
    _, block, _, _, pattern, size, groups, workers, _, mode = case
    key = pattern, groups, block
    if key not in cache:
        trace, objects, phases = run.tensor_trace(*key)
        counts = [0] * phases
        released = [0] * phases
        requested = [set() for _ in range(phases)]
        for event in trace.splitlines()[2:]:
            step, _, identity, length = map(int, event.split())
            if identity > 0:
                requested[step].add(length)
                if step: counts[step] += length
            else:
                released[step] += 1
        cache[key] = sha256(trace).hexdigest(), objects, phases, counts, released, requested
    digest_value, objects, phases, counts, released, requested = cache[key]
    require(row['trace_digest'] == digest_value)
    values = {k: int(v) for k, v in row.items() if k not in ('trace_digest', 'live_offsets')}
    require(min(values.values()) >= 0)
    require([values[k] for k in ('workers', 'body_mebibytes', 'live_bytes', 'objects', 'phases')] ==
            [workers, size * 1024, groups * run.tensor_stream_bytes(pattern), objects, phases])
    if case[0] in ('tensorbudget', 'tensorgaps'):
        name, budget = case[3].split('.')[:2]
        total = values['metadata_bytes']
        available = values['record_bytes']
        capacity = values['record_capacity']
        peak = values['peak_records']
        final = values['final_records']
        expected = (size << 11) * 40 + 4096
        if name.startswith('slots'):
            require(0 < total - available < 65536)
            if budget in ('matched', 'double'):
                require(total == expected * (2 if budget == 'double' else 1))
            else:
                require(available == int(budget.removeprefix('pool')) << 20)
            width = int(name[5:]) * 6
            header = 2 if available // (width + 2) < 8192 else 4
            require(1 <= final <= peak <= capacity == available // (width + header))
        else:
            divisor = {'matched': 1, 'wide': 8, 'coarse': 64}[budget]
            partitions = int(name.removeprefix('summary').removeprefix('flat'))
            word_bytes = 40 if name.startswith('summary') else 16
            require(total == (size << 11) * word_bytes // divisor + partitions * 64)
            require(available == capacity == peak == final == 0)
    completed = values['completed_phases']
    failure = values['failed_request']
    require((not failure and completed == phases) or (0 <= completed < phases and failure in requested[completed]))
    require(values['released'] == sum(released[:completed]))
    require(0 < values['elapsed_nanoseconds'] <= values['wall_nanoseconds'])
    require(values['reused_bytes'] <= values['replaced_bytes'] ==
            (sum(counts[:completed]) if mode == 'audit' else 0))
    if case[0] == 'tensorgaps':
        check_gaps(key, values, row['live_offsets'])
    require(values['quiet_retry'] <= int(bool(failure) and (mode == 'audit' or case[0] == 'tensorgaps')))
    for column in ('allocation_percentile_99', 'release_percentile_99'):
        require(bool(values[column]) == (mode == 'latency' and not failure))
    return values


def paired_measurements(modes, trials):
    timing, audit = ({row['block']: row for row in modes[mode] if not row['failed_request']}
                     for mode in ('time', 'audit'))
    paired = len(timing.keys() & audit.keys())
    rate = median(row['released'] * 1000 / row['wall_nanoseconds'] for row in timing.values()) if paired == trials else 0
    return paired, len(timing), len(audit), rate


def pressure_report(samples):
    lines = ['## 同种子混合张量复验', '',
             '每组十个种子。两种模式独立执行，配对要求相同种子的计时和载荷校验均完成。'
             '按目标占用升序，组内按配对完成数、完整吞吐降序。吞吐保留阶段等待，只统计十对全部完成的配置。', '',
             '|目标 MiB|配置|配对完成 ↓|计时完成|校验完成|百万对每秒 ↓|',
             '|---:|---|---:|---:|---:|---:|']
    entries = []
    for (_, _, target, _, _, name), modes in samples.items():
        paired, timed, audited, rate = paired_measurements(modes, 10)
        entries.append(((target, -paired, -rate, name),
                        [target, name, f'{paired}/10', f'{timed}/10', f'{audited}/10', f'{rate:.3f}' if rate else '—']))
    return lines + ['|' + '|'.join(map(str, row)) + '|' for _, row in sorted(entries)] + ['']


def gap_report(samples):
    lines = ['## 拒绝后的空闲分布', '',
             '按目标占用和模式升序。每个种子独立执行。选取报告失败的最低进程编号，在所有进程停稳后、单次重试前重建布局。'
             '单槽为 512 KiB，每盒 256 槽，空闲段不能跨盒合并。快照只描述停稳时刻。', '',
             '|目标 MiB ↑|模式|批数|完成|总量不足|盒内连续段不足|存在可用段|重试成功|',
             '|---:|---|---:|---:|---:|---:|---:|---:|']
    details = []
    for (_, _, target, *_), modes in sorted(samples.items()):
        for mode, rows in sorted(modes.items()):
            failures = [row for row in rows if row['failed_request']]
            counts = Counter(row['cause'] for row in failures)
            summary = [target, mode, len(rows), len(rows) - len(failures), counts['总量不足'],
                       counts['盒内连续段不足'], counts['存在可用段'], sum(row['quiet_retry'] for row in failures)]
            lines.append('|' + '|'.join(map(str, summary)) + '|')
            for row in failures:
                details.append([target, mode, row['block'], row['trial'], row['completed_phases'], row['failed_request'],
                                row['needed'], row['free_slots'], row['largest_gap'], row['final_records'],
                                row['record_capacity'], row['quiet_retry']])
    lines += ['', '|目标 MiB ↑|模式|种子|批次|已完成阶段|请求字节|所需槽|空闲槽|最大连续槽|已用记录|记录容量|重试成功|',
              '|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|']
    return lines + ['|' + '|'.join(map(str, row)) + '|' for row in sorted(details)] + ['']


def boundary_report(samples):
    lines = ['## 512 KiB 分界', '',
             '按请求字节升序，组内按包含阶段间隔的吞吐中位数降序。每次 8 进程共 4,096 对。'
             '仅展示 15 次计时和一次载荷校验全部完成的吞吐。Cxlalloc 的 8 GiB 是初始映射参数，不能当成固定容量上限。', '',
             '|字节 ↑|配置|计时完成|校验完成|百万对每秒 ↓|', '|---:|---|---:|---:|---:|']
    entries = []
    for (_, pattern, *_, name), modes in samples.items():
        size = run.tensor_stream_bytes(pattern)
        timing = [row for row in modes['time'] if not row['failed_request']]
        valid = sum(not row['failed_request'] for row in modes['audit'])
        rate = median(row['released'] * 1000 / row['wall_nanoseconds'] for row in timing) if len(timing) == 15 and valid else 0
        entries.append(((size, -rate, name), [size, name, f'{len(timing)}/15', valid, f'{rate:.3f}' if rate else '—']))
    return lines + ['|' + '|'.join(map(str, row)) + '|' for _, row in sorted(entries)] + ['']


def peer_report(samples):
    trials = len(run.peer_models)
    lines = ['## 同种子共享分配器对照', '',
             '按满载拆分组数和目标占用递增，混合尺寸单列。组内按完整配对数、吞吐中位数降序。'
             f'每对使用同一种子的计时和载荷校验，只有 {trials} 对全部完成才报告含同步等待的吞吐。'
             '不同实现的管理区、对齐开销和扩展行为可能不同，Cxlalloc 的初始映射不代表容量上限。', '',
             '|轨迹|目标 MiB|拆分组数 ↑|配置|完整配对 ↓|计时完成|校验完成|百万对每秒 ↓|',
             '|---|---:|---:|---|---:|---:|---:|---:|']
    entries = []
    for (_, pattern, target, _, _, name), modes in samples.items():
        paired, timed, audited, rate = paired_measurements(modes, trials)
        split = -1
        if pattern in run.tensor_split_counts:
            split = target // 32 * run.tensor_split_counts[pattern]
        if pattern.startswith('split-'):
            split = int(pattern.split('-')[1])
        entries.append(((split, target, -paired, -rate, name),
                        [pattern, target, split if split >= 0 else '—', name, f'{paired}/{trials}',
                         timed, audited, f'{rate:.3f}' if rate else '—']))
    return lines + ['|' + '|'.join(map(str, row)) + '|' for _, row in sorted(entries)] + ['']


def placement_factor_report(samples):
    trials = len(run.placement_blocks)
    completed = defaultdict(set)
    rates = defaultdict(dict)
    details = []
    for (_, pattern, target, workers, _, name), modes in samples.items():
        width, _, policy = name.split('.')
        case = int(width[5:]), target, workers, pattern
        timing = {row['block']: row['released'] / row['wall_nanoseconds']
                  for row in modes['time'] if not row['failed_request']}
        completed[policy].update((case, block) for block in timing)
        paired, timed, audited, _ = paired_measurements(modes, trials)
        if paired == trials:
            rates[policy][case] = timing
        details.append((case, -timed, policy, audited, paired))
    total = len(details) * trials // len(run.placement_policies)
    lines = ['## 搜索起点与释放更新', '',
             f'每种策略在相同的 {total} 个输入上独立计时和校验。按计时完成数降序。', '',
             '|策略|计时完成 ↓|全部配对完成的配置|', '|---|---:|---:|']
    for policy in sorted(run.placement_policies, key=lambda name: (-len(completed[name]), name)):
        lines.append(f'|{policy}|{len(completed[policy])}|{len(rates[policy])}|')
    lines += ['', '按计时净增降序。吞吐比用含阶段等待的计时，只保留双方计时和校验全部完成的配置。'
              '先取同种子比值的中位数，再跨配置取中位数。', '',
              '|甲 / 乙|净增 ↓|仅甲完成|仅乙完成|双方完成|双方拒绝|可比配置|吞吐比|',
              '|---|---:|---:|---:|---:|---:|---:|---:|']
    comparisons = []
    for left, right in [('grouped', 'singleminimum'), ('groupedlatest', 'recent'),
                        ('singleminimum', 'recent'), ('grouped', 'groupedlatest')]:
        first, second = completed[left], completed[right]
        common = rates[left].keys() & rates[right].keys()
        ratios = [median(rates[left][case][block] / rates[right][case][block] for block in run.placement_blocks)
                  for case in common]
        ratio = f'{median(ratios):.3f}' if ratios else '—'
        gain = len(first) - len(second)
        comparisons.append((-gain, f'|{left} / {right}|{gain}|{len(first - second)}|{len(second - first)}|'
                                   f'{len(first & second)}|{total - len(first | second)}|{len(common)}|{ratio}|'))
    lines.extend(row for _, row in sorted(comparisons))
    interaction = (len(completed['grouped']) - len(completed['singleminimum'])
                   - len(completed['groupedlatest']) + len(completed['recent']))
    lines += ['', f'采用较小地址时的分组净增减去采用最近地址时的分组净增为 {interaction} 次。', '',
              f'按槽数、目标占用、进程数和轨迹升序，组内按计时完成数降序。每项分母为 {trials}。', '',
              '|槽数 ↑|目标 MiB ↑|进程 ↑|轨迹|策略|计时完成 ↓|校验完成|同种子均完成|',
              '|---:|---:|---:|---|---|---:|---:|---:|']
    for case, negative_count, policy, audited, paired in sorted(details):
        lines.append('|' + '|'.join(map(str, (*case, policy, -negative_count, audited, paired))) + '|')
    return lines + ['']


def tensor_report(samples, stage):
    if stage == 'tensorplacementfactors':
        return placement_factor_report(samples)
    if stage in run.peer_stages:
        return peer_report(samples)
    if stage == 'tensorgaps':
        return gap_report(samples)
    if stage == 'tensorboundary':
        return boundary_report(samples)
    if stage == 'tensorpressure':
        return pressure_report(samples)
    clock = 'wall_nanoseconds' if stage in ('tensorlevels', 'tensorplacement', 'tensorrecords') else 'elapsed_nanoseconds'
    gaps = '保留阶段间隔。' if clock == 'wall_nanoseconds' else '去除阶段间隔。'
    lines = ['## 多进程张量分配回放', '',
             '每行是一个配置。按容量、轨迹、占用、进程和交接方式分组，组内按完整计时批次数和吞吐中位数降序。'
             f'吞吐单位为每秒申请释放对数，含初填和清空，{gaps}'
             '旧字节覆盖为校验批中各轮新请求与上轮刚释放区间的交集占比。'
             '只有完整通过对应模式的所有批次才报告该项。容量拒绝保留在分母中。', '',
             '|可用 GiB|轨迹|目标 MiB|进程|交接|配置|校验|计时完成 ↓|对数每秒 ↓|旧字节覆盖|申请第 99 百分位 ns|释放第 99 百分位 ns|',
             '|---:|---|---:|---:|---|---|---:|---:|---:|---:|---:|---:|']
    entries = []
    trials = {'tensor': 5, 'tensorlarge': 1, 'tensorbudget': 5, 'tensorlevels': 10, 'tensorplacement': 18, 'tensorrecords': 10}[stage]
    for key, modes in samples.items():
        audit, timing, latency = (modes[m] for m in ('audit', 'time', 'latency'))
        rates = [r['released'] * 1e9 / r[clock] for r in timing if not r['failed_request']]
        valid = bool(audit and not audit[0]['failed_request'])
        rate = round(median(rates)) if len(rates) == trials and (stage != 'tensorrecords' or valid) else 0
        reuse = f"{audit[0]['reused_bytes'] / audit[0]['replaced_bytes']:.2%}" if valid else '—'
        tails = [median(r[k] for r in latency) if len(latency) == 3 and all(not r['failed_request'] for r in latency)
                 else '—' for k in ('allocation_percentile_99', 'release_percentile_99')]
        completion = f'{len(rates)}/{trials}' if timing else '—'
        entries.append(((*key[:-1], -len(rates), -rate, key[-1]),
                        [*key, int(valid), completion, rate or '—', reuse, *tails]))
    for _, entry in sorted(entries):
        lines.append('|' + '|'.join(map(str, entry)) + '|')
    return lines + ['']


def inspect(folder):
    require(not folder.is_symlink())
    settings=json.loads((folder/'environment.json').read_text())
    require(set(settings) <= set('architecture linux_release cgroup_version oom_kills_observable cpu_quota allowed_count representative_processors memory_limit_bytes compiler record_index_bits allocator_header_sha256 blockmalloc_commit stage node start manifest boost_version baseline_header cxlalloc_header_sha256 cxlalloc_library_sha256 control_sha256'.split()))
    stage=settings['stage']
    require(stage in ('reclamation','smoke','diagnose','regions','supplement','sustained','search','frontier','readers','paired','filter',*run.tensor_stages,*run.scales) and settings['node'] in ('A','B','C'))
    require(re.fullmatch('nestedslotboxmalloc-'+settings['node']+'-'+stage+r'-\d{8}T\d{6}Z-[a-f0-9]{12}',folder.name))
    require(settings['manifest']==run.manifest(stage))
    require(settings['allocator_header_sha256']==run.allocator_header_sha256)
    if stage in run.peer_controls:
        require(re.fullmatch('[a-f0-9]{64}',settings['control_sha256']))
    if stage in run.cxlalloc_stages:
        for dependency in ('cxlalloc_header_sha256','cxlalloc_library_sha256'):
            require(re.fullmatch('[a-f0-9]{64}',settings[dependency]))
    if stage=='paired':require(settings['baseline_header']==run.baseline_digest)
    require(settings['blockmalloc_commit']=='781d8ce8b378bc73c83332b0e9c89ea77a2581a0')
    processors=16 if stage in ('tensor',*run.placement_stages) else 8
    require(settings['cpu_quota'] is None or settings['cpu_quota']>=processors)
    require(settings['cgroup_version']==1 and type(settings['oom_kills_observable']) is bool)
    require((3<<30)<=settings['memory_limit_bytes']<(1<<60) and settings['allowed_count']>=processors and settings['representative_processors']==processors)
    schedule=run.plan(stage)
    ledger=read(folder/'runs.csv')
    require(0<len(ledger)<=len(schedule))
    require(list(ledger[0])==run.ledger_columns)
    files=[folder/'environment.json',folder/'runs.csv']
    results=defaultdict(list)
    for kind in sorted({case[0] for case in schedule}):
        path=folder/(kind+'.csv')
        if not path.exists():continue
        files.append(path)
        for row in read(path):
            require(list(row)==['trial',*run.columns[kind].split()])
            number=int(row['trial'])
            require(1<=number<=len(ledger) and schedule[number-1][0]==kind)
            for key,value in row.items():
                if key not in ('outcome','kind','trace_digest','live_offsets'):int(value)
            results[number].append(row)
    complete=len(ledger)==len(schedule)
    groups=defaultdict(Counter)
    speeds=defaultdict(list)
    tails=defaultdict(list)
    releases=defaultdict(list)
    replacements=defaultdict(list)
    spaces=defaultdict(list)
    overhead={}
    probes=defaultdict(list)
    capacities=Counter()
    addresses=[]
    tensor_samples=defaultdict(lambda: defaultdict(list))
    tensor_inputs={}
    page_samples=defaultdict(list)
    page_failures=[]
    page_budgets={}
    throttled=limit_hits=killed=0
    for number,entry in enumerate(ledger,1):
        kind,block,workload,configuration,*arguments=schedule[number-1]
        require([entry[k] for k in ('trial','kind','block','workload','configuration')]==list(map(str,(number,kind,block,workload,configuration))))
        require(re.fullmatch(r'success|timeout|exit--?[0-9]+',entry['status']))
        require((entry['oom_kills']!='')==settings['oom_kills_observable'])
        deaths=int(entry['oom_kills']) if settings['oom_kills_observable'] else None
        require(all(int(entry[column])>=0 for column in run.ledger_columns[6:-1]))
        if deaths is not None:
            require(deaths>=0)
            killed+=deaths
        limit_hits+=int(entry['memory_limit_hits'])
        rows=results[number]
        require(len(rows)==int(entry['rows']))
        if int(entry['throttled_periods']) or int(entry['throttled_microseconds']):throttled+=1
        if entry['status']!='success' or deaths:
            if kind=='pages':page_failures.append((number,configuration,'mapping-error' if entry['status']=='exit-70' else entry['status'],0,0))
            complete=False
            continue
        if kind in run.tensor_kinds:
            require(len(rows)==1)
            pattern,size,groups_count,workers,assignment,mode=arguments
            values=check_tensor(schedule[number-1],rows[0],tensor_inputs)
            values['block']=block
            target=values['live_bytes'] >> 20
            tensor_samples[(size,pattern,target,workers,assignment,configuration)][mode].append(values)
            if int(entry['memory_limit_hits']):complete=False
            continue
        if kind=='reclamation':
            require(len(rows)==1 and int(rows[0]['schedule'])==arguments[0])
            require(int(rows[0]['retired_record'])>0 and rows[0]['survivors']=='16' and rows[0]['final_records']=='1')
            continue
        if kind in ('regions','pages'):
            measured,target,rounds=arguments[4:7]
            expected=[(size,0) for size in (0,32,64,96) if size<target and kind=='regions']
            expected+=[(target,epoch) for epoch in range(1,rounds+1)] if rounds else [(target,0)]
            require(rows and all(row['outcome']=='complete' for row in rows[:-1]))
            final=rows[-1]
            require(final['outcome'] in ('complete','fill-failed','replace-failed'))
            if final['outcome']=='fill-failed' and int(final['target'])==target:
                expected[len(rows)-1]=(target,0)
            require([(int(r['target']),int(r['epoch'])) for r in rows]==expected[:len(rows)])
            require(all(r['kind']==('epoch' if int(r['epoch']) else 'replacement') for r in rows))
            key=workload.split('-')[0],configuration
            counted=workload.endswith('-counts')
            partitions=arguments[0]
            if kind=='pages':
                body=arguments[7]<<20
                budget=page_budgets.setdefault(body,int(final['budget_bytes']))
                prefix=budget-body-(arguments[8]<<20)
                require(0<prefix<65536)
                if not partitions:require(budget-body==int(final['metadata_bytes']))
                if final['outcome']!='complete':
                    page_failures.append((number,configuration,final['outcome'],final['failed_request'],final['partial_count']))
                span=0
                if not partitions:
                    span=8
                    while span<body:span*=int(configuration[5:])
                batches=(target+254)//255
                key=body>>30,configuration
                page_samples[key]
                for row in rows:
                    require(int(row['objects'])==64*batches and int(row['requested_bytes'])==batches*255<<20)
                    require(int(row['body_bytes'])==body and int(row['budget_bytes'])==budget and int(row['span_bytes'])==span)
                    require(run.memory_required(arguments[7])<=int(row['container_available_bytes'])<=settings['memory_limit_bytes'])
                    require(run.memory_required(arguments[7])<=int(row['system_available_bytes']))
                    resident=int(row['resident_bytes'])
                    require(resident%4096==0 and 0<resident<=((budget+4095)//4096)*4096)
                    require(int(row['consumed_bytes'])<=budget)
                    if resident<int(row['live_bytes']):
                        page_failures.append((number,configuration,'residency-shortfall',0,row['epoch']))
                        complete=False
                if int(entry['memory_limit_hits']):complete=False
            for row in rows:
                require(int(row['metadata_bytes'])>0)
                require(int(row['prefix_exclusions'])<=int(row['candidate_probes']))
                require(not int(row['partition_misses']) or (counted and partitions))
                if stage in ('readers','filter'):
                    require(int(row['registered_readers'])==arguments[7])
                    require(int(row['scanned_readers'])==int(row['closures'])*(arguments[7]-1))
                    require(bool(int(row['closures']))==bool(int(row['closure_nanoseconds'])))
                if not counted or stage not in ('readers','filter'):
                    require(not any(int(row[c]) for c in ('closures','scanned_readers','reader_waits','closure_nanoseconds')))
                if not counted or partitions:
                    require(not any(int(row[c]) for c in ('candidate_probes','prefix_exclusions','bitmap_searches','child_creations')))
                if measured==2 and int(row['epoch']) and row['outcome']=='complete':
                    require(int(row['replacement_percentile_999'])>=int(row['replacement_percentile_99'])>0)
                else:
                    require(row['replacement_percentile_99']==row['replacement_percentile_999']=='0')
            capacity=workload.endswith('-capacity')
            overhead[key]=int(final['metadata_bytes'])
            if not counted and not capacity:
                (tails if measured else speeds)[key]
            if final['outcome']!='complete':
                require(int(final['failed_request'])>0 and 0<=int(final['failed_index'])<int(final['objects']))
                continue
            require(len(rows)==len(expected))
            window=rows[-(rounds or 1):]
            require(all(int(r['completed'])>0 and int(r['elapsed_nanoseconds'])>0 for r in window))
            if rounds:
                require(all(r['objects']==r['completed'] for r in window))
                samples=window if measured else [final]
                require(all(int(r['consumed_bytes'])>=int(r['live_bytes'])==int(r['requested_bytes'])>0 for r in samples))
                if not measured:
                    require(all(r['live_bytes']==r['capacity_bytes']==r['consumed_bytes']=='0' for r in window[:-1]))
            operations=sum(int(r['completed']) for r in window)
            if kind=='pages':
                elapsed=sum(int(r['elapsed_nanoseconds']) for r in window)
                page_samples[key].append((operations*1e9/elapsed,int(final['live_bytes']),int(final['consumed_bytes']),
                                          max(int(r['resident_bytes']) for r in window)))
                continue
            if capacity:
                capacities[configuration,target]+=1
            elif counted:
                if configuration=='slots128.original' and workload=='fixed600-counts':
                    require(int(final['candidate_probes'])>0)
                if stage=='readers' and workload.startswith('fixed600.') and configuration.startswith('slots128.'):
                    require(sum(int(r['closures']) for r in window)>0)
                fields=['partition_misses'] if partitions else ['closures','scanned_readers','reader_waits','closure_nanoseconds']
                if stage=='filter':
                    require(int(final['candidate_probes'])>0)
                    fields=['candidate_probes','prefix_exclusions','closures','scanned_readers']
                probes[key].append([sum(int(r[field]) for r in window)/operations for field in fields])
            elif measured:
                if measured==1:
                    require(all(int(r['allocation_percentile_99'])>0 and int(r['release_percentile_99'])>0 for r in window))
                fields=('allocation_percentile_99','release_percentile_99') if measured==1 else ('replacement_percentile_99','replacement_percentile_999')
                tails[key].append(median(int(r[fields[0]]) for r in window))
                (releases if measured==1 else replacements)[key].append(median(int(r[fields[1]]) for r in window))
                spaces[key].append(max(int(r['consumed_bytes']) for r in window))
            else:
                speeds[key].append(operations*1000/sum(int(r['elapsed_nanoseconds']) for r in window))
            continue
        for row in rows:
            require(0<int(row['used_records'])<=int(row['peak_records'])<=int(row['records']))
        if kind=='address':
            require([int(row['logical_gibibytes']) for row in rows]==[8,64,512,2048])
            addresses=rows
            continue
        require(all(int(row['width'])==configuration for row in rows))
        if kind=='serialized':
            require([int(row['chunk']) for row in rows]==[11840,8,1])
            continue
        require(len(rows)==1)
        row={k:int(v) for k,v in rows[0].items()}
        require([row[k] for k in ('processes','objects','rounds','rotate')]==arguments[:4])
        if stage=='supplement':require(row['records']==682+arguments[4])
        group=groups[(workload,arguments[0],configuration)]
        if not row['request']:
            require(row['failed_epoch']==-1 and row['completed']==row['objects'] and row['failing_workers']==0)
            group['complete']+=1
        else:
            require(0<=row['failed_epoch']<=row['rounds'] and row['failing_workers']>0)
            if row['quiet_retry']==1:group['quiet']+=1
            elif row['largest_aligned_box_gap']<row['charge']:
                require(row['extra_record']==0)
                group['gap']+=1
            elif row['extra_record']==1 and row['used_records']==row['records']:group['record']+=1
            else:group['unknown']+=1
    observation=f'内存不足终止计数增量为 {killed}。' if settings['oom_kills_observable'] else '内核未提供内存不足终止计数，需核对作业退出原因。'
    quota='未设置时间上限' if settings['cpu_quota'] is None else str(settings['cpu_quota'])
    lines=['# 嵌套槽盒集群实验结果','',folder.name,'',
           f'容器处理器配额为 {quota}，实验绑定 {processors} 个逻辑处理器。','',
           f'已记录 {len(ledger)}/{len(schedule)} 次独立程序调用，其中 {throttled} 次观测到处理器限流。分配失败计入分母。未完成的执行不能用于性能结论。','',
           f'cgroup v1 在测量窗口内记录了 {limit_hits} 次内存触限。'+observation,'',
           '执行矩阵完整。' if complete else '**执行矩阵不完整，仅用于诊断。**','',
           '源码清单 SHA-256 为 '+settings['manifest']+'。','']
    if stage=='tensorbudget':
        lines+=['## 独立轨迹与记录池复验','',
                'matched 固定数据区和索引总字节。摘要位图的 matched、wide、coarse 单位依次为 8、64、512 KiB。'
                '后两者索引更小，申请向上取整。pool4、pool8、pool16 仅按原初填轨迹独立校验，数字为记录池 MiB。'
                '计时和延迟使用新种子。拒绝时 final_records 为停稳后重试前的记录占用。','']
    if stage=='tensorlevels':
        lines+=['## 跨层与等分区对照','',
                '每流保留 32 MiB。unsplit、onepair、twopairs 每流八个对象，其中小于 512 KiB 的对象对分别有零、一、两对。'
                'flat 直接搜索空闲位，summary 维护区间摘要。wide 和 coarse 的粒度分别是 64 和 512 KiB。'
                'double 将 256 槽的管理区加倍，仅用于诊断。每组十次计时，容量拒绝保留。','']
    if stage=='tensorrecords':
        lines+=['## 管理区容量与必要下界','',
                '256 槽下，每流 32 MiB，每流拆分 p 对，g 流至少需要 1 + ⌈g/4⌉ + pg 条记录。'
                '下界只说明必要条件，实际布局可能需要更多记录。按目标占用和拆分对数递增。'
                '下表统计所有模式，后续吞吐表要求载荷校验和十次计时全部完成。','',
                '|目标 MiB ↑|流数|每流拆分对|必要下界|容量|拒绝批数 / 已跑批数|拒绝时记录已满|',
                '|---:|---:|---:|---:|---:|---:|---:|']
        bounds=[]
        for (_,pattern,target,_,_,name),modes in tensor_samples.items():
            if name!='slots256.matched':continue
            streams=target//32
            pairs=run.tensor_split_counts[pattern]
            rows=[row for group in modes.values() for row in group]
            failures=[row for row in rows if row['failed_request']]
            full=sum(row['final_records']==row['record_capacity'] for row in failures)
            bounds.append([target,streams,pairs,1+(streams+3)//4+pairs*streams,rows[0]['record_capacity'],f'{len(failures)}/{len(rows)}',full])
        lines+=['|'+'|'.join(map(str,row))+'|' for row in sorted(bounds)]+['']
    if tensor_samples and (complete or stage != 'tensorplacementfactors'):
        lines += tensor_report(tensor_samples, stage)
    if stage=='reclamation':
        lines+=['','## 受控回收交错','','按调度编号递增。成功要求到达暂停点、16 个存活对象逐字节不变、回收后仅根记录存活。','','|编号|交错|成功次数|','|---:|---|---:|']
        labels=['兄弟入口关闭后改用旧记录','兄弟入口以不同记录重开','同组两叶先左后右','同组两叶先右后左','同组两叶同时放行','扫描快照后注册','已注册但尚未发布保护','扫描命中已发布保护']
        successes=Counter(r['workload'] for r in ledger if r['status']=='success')
        for index,label in enumerate(labels):
            lines.append(f'|{index}|{label}|{successes["schedule"+str(index)]}/24|')
    if groups:
        lines+=['## 进程内与跨进程的分配结果','','按负载、进程数、槽数递增排列。失败类型描述工作进程停稳后的状态。','',
                '|负载|进程|槽数|完成|静止重试成功|连续区间不足|放开一条记录成功|待解释|','|---|---:|---:|---:|---:|---:|---:|---:|']
        for key,values in sorted(groups.items()):
            lines.append('|'+'|'.join(map(str,[*key,*(values[column] for column in ('complete','quiet','gap','record','unknown'))]))+'|')
        if stage=='diagnose':
            lines+=['','定序回放详见 serialized.csv。多进程失败以最先报告失败的请求为样本，停稳前其他进程可能已改变布局。']
    if addresses:
        lines+=['','## 仅元数据的理论地址空间测试','','按逻辑容量递增排列，不代表实际读写。','','|逻辑容量 GiB|对象数|失败轮次，−1 代表完成|峰值记录|','|---:|---:|---:|---:|']
        for row in addresses:lines.append('|'+'|'.join(row[field] for field in ('logical_gibibytes','objects','failed_epoch','peak_records'))+'|')
    if stage in run.scales:
        repeats=3 if stage=='scale' else 1
        lines+=['','## 跨进程逐页替换','','可用 Body 递增，同容量内按完整组每秒替换数降序。每批八进程，初填后两轮。每 4 KiB 写入并验证一个标记，另核对末字节。驻留列为两轮末 mincore 统计的整个映射较大值，包含已释放但仍驻留的页。占用为末轮分配器计费，容量单位 GiB。缺批不汇总速率。单次压力点仅用于验证容量。','',
                '|可用 Body|配置|完成|每秒替换数|存活请求|占用|映射驻留|','|---:|---|---:|---:|---:|---:|---:|']
        summaries=[]
        for (size,name),samples in page_samples.items():
            values=[median(column) for column in zip(*samples)] if len(samples)==repeats else []
            summaries.append((size,-values[0] if values else 0,name,len(samples),values))
        for size,_,name,count,values in sorted(summaries):
            metrics=[f'{values[0]:.1f}']+[f'{v/(1<<30):.3f}' for v in values[1:]] if values else ['—']*4
            lines.append('|'+'|'.join([str(size),name,f'{count}/{repeats}',*metrics])+'|')
        if page_failures:
            lines+=['','按试验编号递增列出异常和拒绝。','','|试验|配置|原因|拒绝字节|部分完成数或驻留不足轮次|','|---:|---|---|---:|---:|']
            lines+=['|'+'|'.join(map(str,row))+'|' for row in page_failures]
    if stage=='paired':
        lines+=['','## 同负载的新旧实现对照','','每组十个计时区组、五个独立延迟区组，每批四轮。速率为每批全部替换数除以总计时，单位为百万次替换每秒。整次替换延迟按轮求分位数，再在批内和批间依次取中位数。各负载组内按吞吐降序。缺批不报告中位数。','',
                '|负载|配置|计时完成|吞吐|延迟完成|第 99 百分位纳秒|第 99.9 百分位纳秒|峰值占用字节|',
                '|---|---|---:|---:|---:|---:|---:|---:|']
        for key,values in sorted(speeds.items(),key=lambda item:(item[0][0],-median(item[1]) if len(item[1])==10 else 0,item[0][1])):
            row=[*key,f'{len(values)}/10',f'{median(values):.3f}' if len(values)==10 else '—',f'{len(tails[key])}/5']
            row+=[median(group[key]) if len(group[key])==5 else '—' for group in (tails,replacements,spaces)]
            lines.append('|'+'|'.join(map(str,row))+'|')
    if stage in ('frontier','readers','filter'):
        lines+=['','## 独立计时与诊断批次','','按负载分组，组内完整十批的吞吐中位数降序。速率单位为百万次替换每秒。计数按每批总数除以替换数，再取三批中位数。未完成批次不计入中位数，缺批的指标留空。','']
        if stage=='frontier':
            lines+=['每批连续 32 轮。整次替换从检查旧对象前至写完新对象后独立计时，按每轮分位数取批内中位数，再跨五批取中位数。占用为每批轮末峰值的中位数，初始开销包含分区对齐尾部。跨区次数按首次分区未命中后额外访问的分区数统计。','',
                    '|负载|配置|计时完成|吞吐|延迟完成|整次第 99 百分位纳秒|整次第 99.9 百分位纳秒|占用字节|初始开销字节|诊断完成|跨区次数|',
                    '|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|']
        elif stage=='filter':
            lines+=['每组只切换是否使用已读取的排除位。同一扇出的两种模式共用计时程序，另用一个程序收集计数。八条访问记录全部活动，每批连续四轮。','',
                    '|负载|配置|计时完成|吞吐|诊断完成|候选探测|前缀排除|关闭次数|扫描记录数|',
                    '|---|---|---:|---:|---:|---:|---:|---:|---:|']
        else:
            lines+=['负载名称末尾为已注册记录数。固定 8 个活动记录，额外记录均处于空闲状态。每批连续 4 轮。关闭耗时包含扫描、可能的等待与插桩成本。','',
                    '|负载|配置|计时完成|吞吐|诊断完成|关闭次数|扫描记录数|等待次数|关闭纳秒|',
                    '|---|---|---:|---:|---:|---:|---:|---:|---:|']
        for key,values in sorted(speeds.items(),key=lambda item:(item[0][0].split('.')[0],int(item[0][0].partition('.')[2] or 0),-median(item[1]) if len(item[1])==10 else 0,item[0][1])):
            row=[*key,f'{len(values)}/10',f'{median(values):.3f}' if len(values)==10 else '—']
            if stage=='frontier':
                row+=[f'{len(tails[key])}/5']+[median(group[key]) if len(group[key])==5 else '—' for group in (tails,replacements,spaces)]+[overhead[key]]
            diagnostic=probes[key]
            if stage=='frontier' and key[1].startswith('slots'):
                row+=['—','—']
            else:
                row+=[f'{len(diagnostic)}/3']
                row+=[f'{median(column):.6f}' for column in zip(*diagnostic)] if len(diagnostic)==3 else ['—']*(1 if stage=='frontier' else 4)
            lines.append('|'+'|'.join(map(str,row))+'|')
        if stage=='frontier':
            lines+=['','## 额外负载的完成批数','','目标按 MiB 递增，每点三批，最高全通过点仅限本次网格。每批独立建池，依次经过 32、64、96 MiB 预热后填充至目标并轮换 32 轮。','',
                    '|配置|104|108|112|116|120|124|128|','|---|---:|---:|---:|---:|---:|---:|---:|']
            for name in sorted({case[3] for case in schedule},key=lambda name:(name[:5],int(name[5:]))):
                lines.append('|'+name+'|'+'|'.join(str(capacities[name,size]) for size in range(104,129,4))+'|')
    if stage in ('regions','supplement','sustained','search'):
        timing_count,latency_count=(10,5) if stage=='sustained' else (5,3)
        if stage=='search':
            lines+=['','固定 512、520、600 字节和混合轮换各做四轮。original 为原版，scan 关闭入口前缀排除，order 从叶组首个位置开始，create 优先尝试新叶。独立计数批只用于分析候选、排除、位图搜索和新建数量。']
        if stage=='sustained':
            lines+=['','每批在同一映射内连续替换 32 轮，速率按全部完成数除以总计时时长。延迟为每轮第 99 百分位的批内中位数，再跨批取中位数。只统计完整批。计时批只在末轮或失败时核对空间，中间轮的空间零值表示未采样。']
        lines+=['','## 同预算下的替换实验' ,'','按负载分组，组内按完整计时批次的吞吐中位数降序排列。slots 表示槽数，trees 表示树分区数，0 表示 64 槽。时间和延迟来自不同进程组。','',
                '|负载|配置|完成轮数|百万次替换每秒|延迟轮数|分配延迟第 99 百分位中位数，纳秒|释放延迟第 99 百分位中位数，纳秒|','|---|---:|---:|---:|---:|---:|---:|']
        for key in sorted(set(speeds)|set(tails),key=lambda k:(k[0],-median(speeds[k]) if len(speeds[k])==timing_count else 0,k[1])):
            a,b=speeds[key],tails[key]
            lines.append('|'+'|'.join(map(str,[*key,f'{len(a)}/{timing_count}',f'{median(a):.3f}' if len(a)==timing_count else '—',f'{len(b)}/{latency_count}',median(b) if len(b)==latency_count else '—',median(releases[key]) if len(b)==latency_count else '—']))+'|')
    for path in files:require(path.is_file() and not path.is_symlink())
    report=Path(folder.name+'.md')
    archive=Path(folder.name+'.tar.gz')
    checksum=Path(folder.name+'.sha256')
    require(not any(p.exists() for p in (report,archive,checksum)))
    report.write_text('\n'.join(lines)+'\n')
    with tarfile.open(archive,'x:gz') as package:
        for path in [*files,report]:
            data=path.read_bytes()
            info=tarfile.TarInfo(path.name)
            info.size=len(data)
            package.addfile(info,BytesIO(data))
    checksum.write_text(''.join(digest(p)+'  '+p.name+'\n' for p in (report,archive)))
    print('complete' if complete else 'partial',report,archive,checksum)

if __name__=='__main__':inspect(Path(sys.argv[1]))
