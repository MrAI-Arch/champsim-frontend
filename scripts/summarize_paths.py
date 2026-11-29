"""Summarize common-anchor top-2 coverage; never relabel lengths as cycle throughput."""

from collections import defaultdict
from datetime import datetime, timezone
import math

from offline_common import atomic_json, completed_summary

POLICIES = ['oracle', 'online']
SCALARS = ['window_length_sum', 'first_block_sum', 'stable_opportunity_sum']
COUNTERS = [
    'top1_full_hits', 'top2_full_hits', 'top2_budget_full_hits',
    'top1_correct_prefix_sum', 'top2_correct_prefix_sum', 'top2_budget_correct_prefix_sum',
    'top1_opportunity_sum', 'top2_opportunity_sum', 'top2_budget_opportunity_sum',
    'top1_storage_slots_sum', 'top2_storage_slots_sum', 'top2_unshared_storage_slots_sum',
    'top2_common_prefix_slots_sum', 'second_path_only_hits',
]


def aggregate_paths(scope, completed):
    commands = {row['id']: row for row in scope['commands']}
    totals = defaultdict(lambda: defaultdict(float))
    all_mass = defaultdict(int)
    for command in commands.values():
        all_mass[command['benchmark']] += command['command_instructions']
    for point, summary in completed:
        target = totals[point['benchmark']]
        mass = commands[point['command_id']]['command_instructions'] * point['weight_within_command']
        scale = mass / summary['instructions']
        target['completed_points'] += 1
        target['retained_mass'] += mass
        target['anchors'] += summary['anchors'] * scale
        for name in SCALARS:
            target[name] += summary[name] * scale
        for policy in POLICIES:
            for counter in COUNTERS:
                name = policy + '_' + counter
                target[name] += summary[name] * scale
            for name in ['two_paths_available_fraction', 'cold_fraction']:
                target[policy + '_' + name + '_mass'] += summary[policy + '_' + name] * summary['anchors'] * scale
        for name in ['windows_with_unstable_fraction', 'windows_multiple_unstable_fraction']:
            target[name + '_mass'] += summary[name] * summary['anchors'] * scale
    rows = []
    for benchmark in sorted(all_mass):
        target = totals[benchmark]
        anchors = target['anchors']
        row = {
            'benchmark': benchmark, 'completed_points': int(target['completed_points']),
            'retained_mass_fraction': target['retained_mass'] / all_mass[benchmark],
            'omitted_mass_fraction': max(0., 1 - target['retained_mass'] / all_mass[benchmark]),
            'estimated_anchors': anchors,
        }
        for name in SCALARS:
            row[name.replace('_sum', '_mean')] = target[name] / anchors if anchors else 0.
        for policy in POLICIES:
            for counter in COUNTERS:
                if counter.endswith('_hits'):
                    name = counter.replace('_hits', '_coverage')
                else:
                    name = counter.replace('_sum', '_mean')
                row[policy + '_' + name] = target[policy + '_' + counter] / anchors if anchors else 0.
            for name in ['two_paths_available_fraction', 'cold_fraction']:
                row[policy + '_' + name] = target[policy + '_' + name + '_mass'] / anchors if anchors else 0.
            top1 = row[policy + '_top1_correct_prefix_mean']
            top2 = row[policy + '_top2_correct_prefix_mean']
            row[policy + '_prefix_gain_ratio'] = top2 / top1 if top1 else 0.
        for name in ['windows_with_unstable_fraction', 'windows_multiple_unstable_fraction']:
            row[name] = target[name + '_mass'] / anchors if anchors else 0.
        rows.append(row)
    return rows


def plot_paths(run, rows):
    try:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
    except ImportError:
        return 'matplotlib unavailable; CSV and Markdown results are complete.'
    rows = [row for row in rows if row['completed_points']]
    if not rows:
        return 'No completed points to plot.'
    names = [row['benchmark'] for row in rows]
    locations = list(range(len(rows)))
    for kind, title, ylabel, keys, labels in [
        ('coverage', 'Online whole-path coverage, learned only from completed past windows',
         'Fraction of common-anchor windows covered',
         ['online_top1_full_coverage', 'online_top2_full_coverage', 'online_top2_budget_full_coverage'],
         ['Top-1 <=16 slots', 'Top-2 <=32 slots, prefix shared', 'Top-2 <=16 unique slots']),
        ('prefix', 'Correct-path prefix opportunity; no timing or bandwidth model',
         'Correct instruction prefix / common anchor',
         ['online_top1_correct_prefix_mean', 'online_top2_correct_prefix_mean', 'online_top2_budget_correct_prefix_mean'],
         ['Top-1', 'Top-2', 'Top-2, equal storage']),
        ('storage', 'Storage of selected online paths, weighted by lookup frequency',
         'Instruction slots / common anchor',
         ['online_top1_storage_slots_mean', 'online_top2_unshared_storage_slots_mean', 'online_top2_storage_slots_mean'],
         ['Top-1', 'Top-2, no prefix sharing', 'Top-2, prefix shared']),
    ]:
        fig, ax = plt.subplots(figsize=(max(8, len(rows) * 1.2), 4.8))
        width = .25
        for index, (key, label) in enumerate(zip(keys, labels)):
            ax.bar([x + (index - 1) * width for x in locations], [row[key] for row in rows], width, label=label)
        ax.set_xticks(locations, names, rotation=35, ha='right')
        ax.set_ylabel(ylabel)
        ax.set_title(title, fontsize=10)
        if kind == 'coverage':
            ax.set_ylim(0, 1.02)
        ax.legend(frameon=False, fontsize=8)
        fig.tight_layout()
        fig.savefig(run / ('fig_top2_' + kind + '.png'), dpi=160)
        plt.close(fig)
    return 'Rendered fig_top2_coverage.png, fig_top2_prefix.png, fig_top2_storage.png.'


def summarize_paths(run, scope, config):
    from summarize import write_csv
    completed, failed, unfinished, points = [], [], [], []
    for point in scope['points']:
        summary = completed_summary(run, point, config)
        if summary is None:
            (failed if (run / 'points' / point['id'] / 'FAILED.json').exists() else unfinished).append(point['id'])
            continue
        completed.append((point, summary))
        points.append({'id': point['id'], 'benchmark': point['benchmark'],
                       'original_weight': point['weight_within_command'], **summary})
    rows = aggregate_paths(scope, completed)
    write_csv(run / 'all_summary.csv', points)
    write_csv(run / 'benchmark_summary.csv', rows)
    status = {
        'generated_utc': datetime.now(timezone.utc).isoformat(),
        'experiment': config['experiment'], 'total': len(scope['points']), 'complete': len(completed),
        'failed': len(failed), 'incomplete': len(unfinished),
        'failed_points': failed, 'incomplete_points': unfinished, 'benchmark_results': rows,
        'limitations': config['limitations'], 'plots': plot_paths(run, rows),
    }
    atomic_json(run / 'status.json', status)
    lines = ['# Top-1 / top-2 path profiling', '',
             f"Completed: {len(completed)}/{len(scope['points'])}; failed: {len(failed)}; unfinished: {len(unfinished)}.", '',
             '**Lengths below are correct instructions per common anchor, not instructions/cycle or IPC.**', '',
             '## Online paths: past completed windows only', '',
             '| Benchmark | Points | Retained mass | Top-1 coverage | Top-2 coverage | Top-1 prefix | Top-2 prefix | Equal-storage top-2 prefix |',
             '| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |']
    for row in rows:
        lines.append('| {} | {} | {:.2%} | {:.2%} | {:.2%} | {:.3f} | {:.3f} | {:.3f} |'.format(
            row['benchmark'], row['completed_points'], row['retained_mass_fraction'],
            row['online_top1_full_coverage'], row['online_top2_full_coverage'],
            row['online_top1_correct_prefix_mean'], row['online_top2_correct_prefix_mean'],
            row['online_top2_budget_correct_prefix_mean']))
    lines += ['', '## In-sample oracle: measured-window frequency ranking', '',
              '| Benchmark | Top-1 coverage | Top-2 coverage | Top-1 prefix | Top-2 prefix | Top-2 unique slots |',
              '| --- | ---: | ---: | ---: | ---: | ---: |']
    for row in rows:
        lines.append('| {} | {:.2%} | {:.2%} | {:.3f} | {:.3f} | {:.3f} |'.format(
            row['benchmark'], row['oracle_top1_full_coverage'], row['oracle_top2_full_coverage'],
            row['oracle_top1_correct_prefix_mean'], row['oracle_top2_correct_prefix_mean'],
            row['oracle_top2_storage_slots_mean']))
    lines += ['', 'Weights use original command instruction counts and point weights, then weight each anchor by '
              'its occurrence density. Missing instruction mass is reported without redistribution.', '',
              'All policies use the same nonoverlapping ordinary fetch-block starts. Their lookahead path windows '
              'overlap and cannot be counted as separate cycles. A window crosses unstable conditionals, stores at '
              'most 16 instructions and 5 taken branches, and stops at indirect control flow, return, or interval end.', '',
              'Top-2 stores two complete observed paths. It is not guaranteed to cover all outcomes of multiple '
              'conditional branches. Equal storage shares the common prefix and splits remaining 16 unique slots '
              'evenly between the suffixes; odd and unused slots go to the primary path first.', '',
              *['- ' + text for text in config['limitations']], '', status['plots'], '']
    (run / 'report.md').write_text('\n'.join(lines))
    print('Top-2 profiling complete {complete}/{total}; failed {failed}; unfinished {incomplete}'.format(**status))
    print(run / 'report.md')
    return status
