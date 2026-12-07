"""Pair the R259 releases on the four frozen mixed workloads."""

import argparse
import json
from pathlib import Path
import statistics
import sys


HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'r259_arena_split_optimization_20261207'))
from optimize_arena import (CASES, EVIDENCE, LONG_CASE, MUTABLE_PARAMETERS, ROOT, RUNNER,
                           load_arms, load_cases, order_blocks, paired, read, require, run_one,
                           save, set_cpu, sha, verify_runner, verify_source)


EVIDENCE_ROOT = EVIDENCE / 'dec07_r259_untracked_release'
ORIGINAL = EVIDENCE.parent / 'parity_writable_slots_for_wide_diverse_roots'
FINAL_SOURCE = EVIDENCE.parent / 'r259_untracked_growth_final'
ROLES = ('R259', 'cache_guard', 'untracked')
CONTRASTS = (('untracked', 'R259'), ('untracked', 'cache_guard'), ('cache_guard', 'R259'))
METRICS = ('ns_per_op', 'median_replay_ns_per_op', 'build_ns')


def release_arms():
    original = read(EVIDENCE / 'dec05_r259_zipf_guard_main/plan.json')['arms']['R259']
    patch = read(EVIDENCE_ROOT / 'patch-verification.json')
    arms = dict(R259=original, **load_arms(ROLES[1:]))
    require(sha(HERE / 'r259-untracked-growth.patch') == patch['patch_sha256'], 'release patch changed')
    require(verify_source(ORIGINAL) == patch['base_lock'] == original['source_lock'], 'R259 source changed')
    require(verify_source(FINAL_SOURCE) == patch['candidate_lock'] == arms['untracked']['source_lock'],
            'release source changed')
    verify_runner(original, RUNNER)
    for role in ROLES[1:]:
        for key in ('compiler', 'configuration', 'runner_sources_sha256', 'index_contract_sha256'):
            require(arms[role]['identity'][key] == original['identity'][key], f'{role}: different {key}')
    return arms


def describe(table, seed):
    ratios = {metric: {f'{a}/{b}': paired([r[a][metric] / r[b][metric] for r in table], seed + i * 10 + j)
                       for j, (a, b) in enumerate(CONTRASTS)} for i, metric in enumerate(METRICS)}
    medians = {role: {m: statistics.median(r[role][m] for r in table) for m in METRICS} for role in ROLES}
    return dict(ratios=ratios, medians=medians)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    parser.add_argument('--cpu', type=int, required=True)
    parser.add_argument('--seed', type=int, required=True)
    parser.add_argument('--blocks', type=int, default=12)
    args = parser.parse_args()
    require(args.blocks > 0, 'use a positive number of blocks')
    arms = release_arms()
    cases = load_cases(CASES)
    orders = {name: order_blocks(ROLES, args.blocks, args.seed + i) for i, name in enumerate(cases)}
    out = args.output.resolve()
    out.mkdir(parents=True)
    plan = out / 'plan.json'
    repeats = {name: 32 if name == LONG_CASE else 128 for name in cases}
    oracle_path = ROOT / 'sanitized/summary.json'
    oracle = read(oracle_path)['cases']
    save(plan, dict(cpu=args.cpu, seed=args.seed, blocks=args.blocks, arms=arms, cases=cases,
                    orders=orders, repeats=repeats, parameters=MUTABLE_PARAMETERS,
                    oracle_sha256=sha(oracle_path), driver_sha256=sha(Path(__file__))))
    set_cpu(args.cpu)
    results = {}
    for k, (name, cell) in enumerate(cases.items()):
        table = []
        log = out / f'{name}.jsonl'
        with log.open('x', encoding='utf-8') as stream:
            for i, order in enumerate(orders[name]):
                block = {}
                for j, role in enumerate(order):
                    record = run_one(arms[role]['executable'], out / 'raw' / name / f'{i:03d}' / str(j),
                                     cell, repeats[name])
                    require(record['signature'] == oracle[name], f'{name}/{i}/{role}: oracle differs')
                    block[role] = record
                    stream.write(json.dumps(dict(block=i, position=j, role=role, **record)) + '\n')
                    stream.flush()
                table.append(block)
                if (i + 1) % 4 == 0 or i + 1 == args.blocks:
                    print(f'CPU {args.cpu} {name}: {i+1}/{args.blocks}', flush=True)
        results[name] = dict(**describe(table, args.seed + k * 100), observations=len(table) * len(ROLES),
                             sample_sha256=sha(log), signature=oracle[name])
    save(out / 'summary.json', dict(plan_sha256=sha(plan), cases=results))


if __name__ == '__main__':
    main()
