#!/usr/bin/env python3
"""Verify and summarize the current simulator binary's validation artifacts."""

import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import subprocess
from prepare_simulator_code import validate_register_map


def sha256(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def summarize(args):
    root = Path(__file__).resolve().parents[1]
    output = args.output.resolve()
    simulator = root / 'simulator'
    binary = simulator / 'bin/frontend_w16'
    binary_sha = sha256(binary)
    samples = []
    for path in sorted((output / 'real_samples').glob('*/SAMPLE_DONE.json')):
        item = json.loads(path.read_text())
        if item['binary_sha256'] != binary_sha:
            raise RuntimeError('Stale validation binary: ' + str(path))
        register_map = Path('/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422/points') / item['point'] / 'registers.tsv'
        item['register_map_sha256'] = validate_register_map(register_map)
        for result in item['results'].values():
            core = json.loads(Path(result['result_json']).read_text())[-1]['roi']['cores'][0]
            if core != result['stats']:
                raise RuntimeError('Modified stats: ' + result['result_json'])
            fe = core['frontend']
            if sum(fe['rename_histogram']) != core['cycles']:
                raise RuntimeError('Incomplete cycle histogram')
            if sum(i * n for i, n in enumerate(fe['rename_histogram'])) != fe['renamed_instructions']:
                raise RuntimeError('Incomplete instruction histogram')
        samples.append(item)
    if len(samples) != 8:
        raise RuntimeError('Expected all eight workload samples')
    micro = json.loads((output / 'microbench/VALIDATED.json').read_text())
    if micro.get('binary_sha256') != binary_sha:
        raise RuntimeError('Microbench validation used a different binary')
    if len(micro['results']) != 11:
        raise RuntimeError('Expected all synthetic validations')
    regression = args.regression_log.resolve().read_text()
    matches = re.findall(r'All tests passed \((\d+) assertions in (\d+) test cases\)', regression)
    if len(matches) != 1 or 'FAILED:' in regression or 'make: ***' in regression:
        raise RuntimeError('Regression log does not prove successful C++ completion')
    python_counts = [int(x) for x in re.findall(r'Ran (\d+) tests', regression)]
    if len(python_counts) != 2 or python_counts[0] != 228 or python_counts[1] < 32:
        raise RuntimeError('Missing upstream/project Python regression results')
    snapshot = output / 'snapshot'
    snapshot.mkdir(exist_ok=True)
    patch = subprocess.check_output(['git', '-C', str(simulator), 'diff', '--binary'])
    (snapshot / 'upstream.patch').write_bytes(patch)
    source_sha = {}
    tracked = subprocess.check_output(['git', '-C', str(simulator), 'diff', '--name-only'], text=True).splitlines()
    new = subprocess.check_output(['git', '-C', str(simulator), 'ls-files', '--others', '--exclude-standard'], text=True).splitlines()
    import shutil
    for relative in sorted(set(tracked + new)):
        source = simulator / relative
        if source.is_file():
            target = snapshot / 'simulator' / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, target)
            source_sha[relative] = sha256(source)
    shutil.copy2(binary, snapshot / 'frontend_w16')
    for relative in ['scripts/prepare_simulator_code.py', 'scripts/run_simulator_sample.py',
                     'scripts/validate_simulator.py', 'scripts/summarize_simulator_validation.py',
                     'tests/test_simulator_metadata.py', 'slurm/simulator.sbatch']:
        target = snapshot / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(root / relative, target)
        source_sha['../' + relative] = sha256(root / relative)
    receipt = {'completed_utc': datetime.now(timezone.utc).isoformat(), 'binary_sha256': binary_sha,
               'upstream': json.loads((simulator / 'UPSTREAM.json').read_text()),
               'cpp_assertions': int(matches[0][0]), 'cpp_test_cases': int(matches[0][1]),
               'python_upstream_tests': python_counts[0], 'python_project_tests': python_counts[1],
               'microbench_cases': len(micro['results']), 'real_workloads': len(samples), 'real_policy_runs': len(samples) * 3,
               'sample_scope': '100K warmup + 1M measured prefix instructions per workload; not full ROI',
               'regression_log': str(args.regression_log.resolve()), 'source_sha256': source_sha,
               'patch_sha256': sha256(snapshot / 'upstream.patch'), 'limitations': [
                   'checkpointed gshare, not TAGE-SC', 'correct-path stall model; no wrong-path execution',
                   'static instruction-length map', 'no Berti/Bingo; upstream DRAM configuration',
                   'single Jcache path, not 2-path', 'stall counters overlap; not top-down slot fractions']}
    (output / 'VERIFIED.json').write_text(json.dumps(receipt, indent=2) + '\n')
    lines = ['# 解耦前端与 Jcache 验证报告', '',
             f'上游：`ChampSim/ChampSim@{receipt["upstream"]["commit"][:12]}`。',
             f'二进制 SHA256：`{binary_sha}`。', '',
             '## 实现与验证', '',
             f'- C++：{receipt["cpp_test_cases"]} 个测试、{receipt["cpp_assertions"]} 条断言通过。',
             f'- 上游 Python {python_counts[0]} 项、本项目 Python {python_counts[1]} 项通过。',
             '- 11 个微基准配置通过：taken 吞吐、理想上游回归、随机分支、稳定反向、REP、BTB 容量。',
             '- 原 8 个程序各 3 种配置均完成 100K 预热＋1M 前缀指令测量；供指直方图和周期/指令计数相符。', '',
             '## 微基准', '', '| 配置 | IPC |', '| --- | ---: |']
    for name, core in micro['results'].items():
        lines.append(f'| {name} | {core["ipc"]:.4f} |')
    lines += ['', '## 真实 trace 功能样本', '',
              '以下是前缀验证，不是原 SimPoint ROI，不能作为 benchmark 加权性能结论。', '',
              '| 程序 | K=1 IPC | K=2 IPC | Jcache IPC | Jcache 重命名供指 |',
              '| --- | ---: | ---: | ---: | ---: |']
    for sample in samples:
        r = sample['results']
        name = r['jcache']['benchmark']
        lines.append(f'| {name} | {r["baseline_k1"]["ipc"]:.4f} | {r["baseline_k2"]["ipc"]:.4f} | '
                     f'{r["jcache"]["ipc"]:.4f} | {r["jcache"]["rename_supply"]:.4f} |')
    lines += ['', '## 当前模型范围', '',
              '已实现独立 BPU、24 项 FTQ、IFU、FDIP、译码/执行重定向、历史/RAS 恢复与有限容量 Jcache。',
              'Jcache 为 2K 项、4 路、每项最多 16 条指令/5 taken，从提交流训练。', '',
              '方向预测器为 gshare；TAGE-SC、Berti/Bingo、方案中的 DDR5 配置和 2-path 尚未接入。',
              '模型不执行错误路径；静态指令长度理想可知。停顿计数存在重叠，不能相加当作 Top-down 分类。',
              'IPC 与重命名供指分别统计。源码、补丁、二进制快照见 `snapshot/`。', '']
    (output / 'report_zh.md').write_text('\n'.join(lines))
    print(json.dumps({k: receipt[k] for k in ['cpp_test_cases', 'cpp_assertions', 'real_workloads', 'real_policy_runs', 'binary_sha256']}, indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, default=Path('results/simulator'))
    parser.add_argument('--regression-log', type=Path, required=True)
    summarize(parser.parse_args())
