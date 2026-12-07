"""Pair the released index with two same-binary controls on Words Hotspot."""

import argparse
import json
from pathlib import Path
import statistics
import sys


HERE = Path(__file__).resolve().parent
RELEASE_DIR = HERE.parent / 'r259_untracked_growth_final_20261207'
sys.path.insert(0, str(RELEASE_DIR))
from measure_final import EVIDENCE, EVIDENCE_ROOT, FINAL_SOURCE, release_arms
from optimize_arena import ROOT, CASES, MUTABLE_PARAMETERS, load_cases, order_blocks, paired, read, require, run_one, save, set_cpu, sha
from measure import cpu_topology


CASE = CASES[-1]
ROLES = ('cache_guard', 'cache_guard_repeat', 'untracked')
METRICS = ('ns_per_op', 'median_replay_ns_per_op', 'build_ns')
REPEATS = 128


def verify_current_release():
    manifest_path = RELEASE_DIR / 'release.json'
    manifest = read(manifest_path)
    workspace = HERE.parents[2]
    active = release_arms()
    require(manifest['status'] == 'current' and manifest['version'] == FINAL_SOURCE.name and
            manifest['source']['source_lock'] == active['untracked']['source_lock'], 'different current release')
    require(manifest['supersedes_cache_guard_lock'] == active['cache_guard']['source_lock'], 'different baseline')
    binary = manifest['performance_tested_binary']
    require((workspace / binary['path']).resolve() == Path(active['untracked']['executable']).resolve(),
            'current release runner path differs')
    for key in ('performance_tested_binary', 'patch', 'report', 'results'):
        entry = manifest[key]
        require(sha(workspace / entry['path']) == entry['sha256'], f'published {key} hash changed')
    return dict(cache_guard=active['cache_guard'], cache_guard_repeat=active['cache_guard'],
                untracked=active['untracked']), sha(manifest_path)


def ratios(blocks, metric):
    return {
        'untracked/combined': [b['untracked'][metric] / statistics.mean((b['cache_guard'][metric],
                                b['cache_guard_repeat'][metric])) for b in blocks],
        'untracked/cache_guard': [b['untracked'][metric] / b['cache_guard'][metric] for b in blocks],
        'untracked/cache_guard_repeat': [b['untracked'][metric] / b['cache_guard_repeat'][metric] for b in blocks],
        'cache_guard_repeat/cache_guard': [b['cache_guard_repeat'][metric] / b['cache_guard'][metric] for b in blocks],
    }


def describe(blocks, seed):
    result = {m: {key: paired(values, seed + i * 100 + j)
                  for j, (key, values) in enumerate(ratios(blocks, m).items())}
              for i, m in enumerate(METRICS)}
    medians = {a: {m: statistics.median(b[a][m] for b in blocks) for m in METRICS} for a in ROLES}
    return dict(ratios=result, medians=medians)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--cpu', type=int, required=True, choices=(11, 12))
    parser.add_argument('--seed', type=int, required=True)
    parser.add_argument('--blocks', type=int, default=72)
    args = parser.parse_args()
    require(args.blocks > 0, 'use a positive number of blocks')
    arms, release_hash = verify_current_release()
    cell = load_cases((CASE,))[CASE]
    before = EVIDENCE_ROOT / f'direct_cpu{args.cpu}' / 'plan.json'
    previous = read(before)
    require(previous['cases'][CASE] == cell and previous['repeats'][CASE] == REPEATS and
            previous['arms']['cache_guard'] == arms['cache_guard'] and previous['arms']['untracked'] == arms['untracked'],
            'prior timing cell or build differs')
    oracle_path = ROOT / 'sanitized' / 'summary.json'
    signature = read(oracle_path)['cases'][CASE]
    orders = order_blocks(ROLES, args.blocks, args.seed)
    topology = cpu_topology([{'cpu': args.cpu}])
    require(str(args.cpu) in topology, 'missing CPU topology')
    out = args.output.resolve()
    out.mkdir(parents=True)
    plan = out / 'plan.json'
    save(plan, dict(cpu=args.cpu, topology=topology, seed=args.seed, blocks=args.blocks, orders=orders,
                    repeats=REPEATS, case=cell, arms=arms, parameters=MUTABLE_PARAMETERS,
                    release_manifest_sha256=release_hash, previous_plan_sha256=sha(before),
                    oracle_sha256=sha(oracle_path), driver_sha256=sha(Path(__file__)),
                    primary_metric='ns_per_op', primary_contrast='untracked/combined', inspected_slowdown_pct=0.5))
    set_cpu(args.cpu)
    table = []
    log = out / 'samples.jsonl'
    with log.open('x', encoding='utf-8') as stream:
        for i, order in enumerate(orders):
            block = {}
            for j, role in enumerate(order):
                result = run_one(arms[role]['executable'], out / 'raw' / f'{i:03}' / str(j), cell, REPEATS)
                require(result['signature'] == signature, f'{i}/{role}: oracle mismatch')
                block[role] = result
                stream.write(json.dumps(dict(block=i, position=j, role=role, **result)) + '\n')
                stream.flush()
            table.append(block)
            if (i + 1) % 12 == 0 or i + 1 == args.blocks:
                print(f'CPU {args.cpu}: {i+1}/{args.blocks} Words Hotspot blocks', flush=True)
    save(out / 'summary.json', dict(**describe(table, args.seed), signature=signature,
         observations=len(table) * len(ROLES), plan_sha256=sha(plan), sample_sha256=sha(log)))


if __name__ == '__main__':
    main()
