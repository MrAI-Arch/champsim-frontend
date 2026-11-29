#!/usr/bin/env python3
"""Aggregate ideal supply through instruction-weighted cycle counts, never mean IPC."""

import argparse
from collections import defaultdict
import csv
from datetime import datetime, timezone
import json
from pathlib import Path

from offline_common import atomic_json, completed_summary

REASONS = ['unstable_cond', 'indirect', 'return', 'other_branch', 'taken_cap', 'width', 'eof']
SUPPLY = ['supply_1taken', 'supply_2taken', 'supply_tc_ideal']
CYCLES = ['cycles_1taken', 'cycles_2taken', 'cycles_tc_ideal']


def write_csv(path, rows):
    if not rows:
        return
    with Path(path).open('w', newline='') as stream:
        writer = csv.DictWriter(stream, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def aggregate(scope, config, completed):
    commands = {row['id']: row for row in scope['commands']}
    totals = defaultdict(lambda: defaultdict(float))
    benchmark_instructions = defaultdict(int)
    for command in commands.values():
        benchmark_instructions[command['benchmark']] += command['command_instructions']
    for point, summary in completed:
        target = totals[point['benchmark']]
        command = commands[point['command_id']]
        # Weight is the original point fraction of the command's full instruction mass.
        mass = command['command_instructions'] * point['weight_within_command']
        target['points'] += 1
        target['retained_instructions'] += mass
        for metric in CYCLES:
            target[metric] += mass * summary[metric] / summary['instructions']
        target['tc_instruction_mass'] += mass * summary['tc_instr_frac']
        target['hot_benefit_mass'] += mass * summary['hot_total_benefit'] / summary['instructions']
        target['eligible_candidate_mass'] += mass * summary['eligible_candidates'] / summary['instructions']
        for reason in REASONS:
            target['reason_mass_' + reason] += (mass * summary['eligible_candidates'] /
                                                summary['instructions'] * summary['reason_' + reason])
        for capacity in [512, 1024, 2048, 4096]:
            target['benefit_' + str(capacity)] += (mass * summary['hot_total_benefit'] /
                                                   summary['instructions'] * summary['coverage_at_' + str(capacity)])
    rows = []
    for benchmark in sorted(benchmark_instructions):
        target = totals[benchmark]
        retained = target['retained_instructions']
        total = benchmark_instructions[benchmark]
        row = {
            'benchmark': benchmark, 'completed_points': int(target['points']),
            'full_command_instructions': total, 'retained_instruction_mass': retained,
            'retained_mass_fraction': retained / total,
            'omitted_mass_fraction': max(0., 1 - retained / total),
        }
        for supply, cycles in zip(SUPPLY, CYCLES):
            row[supply] = retained / target[cycles] if target[cycles] else 0.
            row[supply.replace('supply_', 'utilization_')] = row[supply] / config['width']
        row['tc_vs_1taken'] = target[CYCLES[0]] / target[CYCLES[2]] if target[CYCLES[2]] else 0.
        row['tc_vs_2taken'] = target[CYCLES[1]] / target[CYCLES[2]] if target[CYCLES[2]] else 0.
        row['tc_instruction_fraction'] = target['tc_instruction_mass'] / retained if retained else 0.
        for reason in REASONS:
            row['reason_' + reason] = (target['reason_mass_' + reason] / target['eligible_candidate_mass']
                                       if target['eligible_candidate_mass'] else 0.)
        for capacity in [512, 1024, 2048, 4096]:
            row['hot_benefit_coverage_' + str(capacity)] = (
                target['benefit_' + str(capacity)] / target['hot_benefit_mass']
                if target['hot_benefit_mass'] else 0.)
        rows.append(row)
    return rows


def make_plots(run, rows):
    try:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
    except ImportError:
        return 'matplotlib unavailable; install requirements.txt to render PNG plots.'
    rows = [row for row in rows if row['completed_points']]
    if not rows:
        return 'No completed points to plot.'
    names = [row['benchmark'] for row in rows]
    x = list(range(len(rows)))
    width = .25
    fig, ax = plt.subplots(figsize=(max(8, len(rows) * 1.15), 4.5))
    for index, (metric, label) in enumerate(zip(SUPPLY, ['1 taken', '2 taken', 'Ideal trace cache'])):
        ax.bar([value + (index - 1) * width for value in x], [row[metric] for row in rows], width, label=label)
    ax.set_xticks(x, names, rotation=35, ha='right')
    ax.set_ylabel('Ideal instructions / cycle')
    ax.set_title('Perfect prediction, no cache misses; completed original instruction mass')
    ax.legend(frameon=False)
    fig.tight_layout()
    fig.savefig(run / 'fig_supply.png', dpi=160)
    plt.close(fig)

    fig, ax = plt.subplots(figsize=(max(8, len(rows) * 1.15), 4.5))
    bottom = [0.] * len(rows)
    for reason in REASONS:
        values = [row['reason_' + reason] for row in rows]
        if max(values) == 0:
            continue
        ax.bar(x, values, bottom=bottom, label=reason)
        bottom = [left + right for left, right in zip(bottom, values)]
    ax.set_xticks(x, names, rotation=35, ha='right')
    ax.set_ylim(0, 1)
    ax.set_ylabel('Eligible candidate fraction')
    ax.set_title('Candidate ending reasons')
    ax.legend(frameon=False, bbox_to_anchor=(1.02, 1), loc='upper left')
    fig.tight_layout()
    fig.savefig(run / 'fig_end_reason.png', dpi=160)
    plt.close(fig)

    fig, ax = plt.subplots(figsize=(7, 4.5))
    capacities = [512, 1024, 2048, 4096]
    for row in rows:
        ax.plot(capacities, [row['hot_benefit_coverage_' + str(c)] for c in capacities], marker='o', label=row['benchmark'])
    ax.set_xscale('log', base=2)
    ax.axvline(2048, color='gray', linewidth=.8, linestyle='--')
    ax.set_ylim(0, 1.02)
    ax.set_xlabel('Ranked ideal trace entries per point')
    ax.set_ylabel('Hot candidate benefit coverage')
    ax.set_title('Ideal capacity coverage; no LRU or conflict model')
    ax.legend(frameon=False, fontsize=8)
    fig.tight_layout()
    fig.savefig(run / 'fig_capacity.png', dpi=160)
    plt.close(fig)
    return 'Rendered fig_supply.png, fig_end_reason.png, fig_capacity.png.'


def summarize(run):
    run = Path(run).resolve()
    scope = json.loads((run / 'scope.json').read_text())
    config = json.loads((run / 'config.json').read_text())
    if config.get('experiment') == 'top2_path_coverage':
        from summarize_paths import summarize_paths
        return summarize_paths(run, scope, config)
    completed, failed, incomplete, points = [], [], [], []
    for point in scope['points']:
        summary = completed_summary(run, point, config)
        if summary is None:
            if (run / 'points' / point['id'] / 'FAILED.json').is_file():
                failed.append(point['id'])
            else:
                incomplete.append(point['id'])
            continue
        completed.append((point, summary))
        points.append({'id': point['id'], 'command_id': point['command_id'],
                       'benchmark': point['benchmark'], 'original_weight': point['weight_within_command'], **summary})
    rows = aggregate(scope, config, completed)
    write_csv(run / 'all_summary.csv', points)
    write_csv(run / 'benchmark_summary.csv', rows)
    status = {'generated_utc': datetime.now(timezone.utc).isoformat(),
              'total': len(scope['points']), 'complete': len(completed),
              'failed': len(failed), 'incomplete': len(incomplete),
              'failed_points': failed, 'incomplete_points': incomplete,
              'benchmark_results': rows, 'limitations': config['limitations']}
    status['plots'] = make_plots(run, rows)
    atomic_json(run / 'status.json', status)
    lines = ['# Offline frontend supply report', '',
             f"Completed: {len(completed)}/{len(scope['points'])}; failed: {len(failed)}; unfinished: {len(incomplete)}.", '',
             'Perfect prediction, no cache misses. Results are instruction-supply bounds, not timing-model IPC.', '',
             '| Benchmark | Points | Retained mass | 1-taken | 2-taken | Ideal TC | TC / 2-taken |',
             '| --- | ---: | ---: | ---: | ---: | ---: | ---: |']
    for row in rows:
        lines.append('| {} | {} | {:.2%} | {:.3f} | {:.3f} | {:.3f} | {:.3f}x |'.format(
            row['benchmark'], row['completed_points'], row['retained_mass_fraction'],
            row['supply_1taken'], row['supply_2taken'], row['supply_tc_ideal'], row['tc_vs_2taken']))
    lines += ['', 'Each benchmark uses the original command instruction counts and SimPoint weights. '
              'Supply equals retained instruction mass divided by weighted fetch cycles. '
              'Omitted mass includes unselected phases, invalid recordings, and incomplete jobs; it is not redistributed.', '',
              'Capacity coverage weights per-point ranked hot-candidate benefit. It is an oracle capacity estimate, '
              'not a finite-cache supply prediction. There is no full-program or frontend-bound classification claim.', '',
              *['- ' + limitation for limitation in config['limitations']], '', status['plots'], '']
    (run / 'report.md').write_text('\n'.join(lines))
    print('Complete {complete}/{total}; failed {failed}; unfinished {incomplete}'.format(**status))
    print(run / 'report.md')
    return status


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('run', type=Path)
    arguments = parser.parse_args()
    summarize(arguments.run)
