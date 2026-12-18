#!/usr/bin/env python3
"""Independently audit saved dataset sessions and write the Chinese result report."""

import argparse
from collections import Counter, defaultdict
import csv
import hashlib
import json
import math
from pathlib import Path
import statistics

from run_dataset_experiment import expected_result, write_csv


def read_csv(path):
    with path.open(newline='') as stream:
        return list(csv.DictReader(stream))


def main():
    parser = argparse.ArgumentParser()
    project = Path(__file__).resolve().parents[1]
    parser.add_argument('--output', type=Path, default=project / 'experiment_results/metr_la_s2')
    args = parser.parse_args()
    output = args.output
    config = json.loads((output / 'experiment_config.json').read_text())
    audit = json.loads((output / 'dataset_audit.json').read_text())
    rows = read_csv(output / 'raw_runs.csv')
    mapping = read_csv(output / 'prepared/sensor_s2_cells.csv')
    oracle = defaultdict(list)
    for row in read_csv(output / 'prepared/geometry_oracle.csv'):
        oracle[row['query_id'], row['sensor_id']].append(row)
    query_ids = list(dict.fromkeys(v['query_id'] for v in config['query_vertices']))
    sensors = [r['sensor_id'] for r in mapping][:config['limit']]
    required = {(q, s, repeat) for q in query_ids for s in sensors
                for repeat in range(1, config['repeats'] + 1)}
    actual = [(r['query_id'], r['sensor_id'], int(r['repeat'])) for r in rows]
    assert len(actual) == len(required) and set(actual) == required, 'missing or duplicate sessions'
    threshold = math.ceil(math.ldexp(config['rho_req'], 52))
    repeated = defaultdict(set)
    for r in rows:
        key = r['query_id'], r['sensor_id']
        expected = expected_result(oracle[key], threshold, config['max_depth'])
        assert (bool(int(r['accepted'])), r['reason'], int(r['depth'])) == expected
        assert int(r['payload_verified']) == int(r['decision_matches_oracle']) == 1
        assert int(r['actual_application_bytes']) == int(r['q_bytes_sent']) + int(r['r_bytes_sent']) > 0
        assert int(r['traffic_samples']) == config['samples_per_payload']
        assert all(math.isfinite(float(r[k])) and float(r[k]) >= 0
                   for k in ('q_total_ms', 'r_total_ms', 'wall_ms'))
        repeated[key].add((r['accepted'], r['reason'], r['depth'], r['actual_application_bytes']))
    assert all(len(values) == 1 for values in repeated.values()), 'unstable decisions or message sizes'
    max_partition_error = 0
    for rounds in oracle.values():
        low, high = 0, 1
        for d, r in enumerate(rounds):
            assert int(r['depth']) == d and int(r['cells']) == 4**d
            assert int(r['inside']) + int(r['boundary']) + int(r['outside']) == 4**d
            lower, upper = float(r['lower']), float(r['upper'])
            assert low <= lower <= upper <= high
            reference, error = float(r['reference_coverage']), float(r['reference_error'])
            assert lower <= reference + error and reference - error <= upper
            partition_error = abs(float(r['partition_area_sr']) - float(r['p_area_sr']))
            assert partition_error <= (4**d + 1) * config['cell_area_error_sr']
            max_partition_error = max(max_partition_error, partition_error)
            low, high = lower, upper
    unique = [r for r in rows if int(r['repeat']) == 1]
    below_reference = [r for r in unique if int(r['accepted']) and
                       float(r['reference_coverage']) + float(r['reference_error']) < config['rho_req']]
    above_reference_rejected = [r for r in unique if not int(r['accepted']) and
                               float(r['reference_coverage']) - float(r['reference_error']) >= config['rho_req']]
    assert not below_reference
    accepted = {(r['query_id'], r['sensor_id']) for r in unique if int(r['accepted'])}
    traffic = read_csv(output / 'accepted_traffic_results.csv')
    expected_samples = {(q, s, r['timestamp']) for r in read_csv(output / 'selected_traffic_samples.csv')
                        for q, s in accepted if s == r['sensor_id']}
    actual_samples = [(r['query_id'], r['sensor_id'], r['timestamp']) for r in traffic]
    assert len(actual_samples) == len(expected_samples) and set(actual_samples) == expected_samples
    original_values = {(r['sensor_id'], r['timestamp']): float(r['numeric_value'])
                       for r in read_csv(output / 'selected_traffic_samples.csv')}
    assert all(float(r['traffic_value']) == original_values[r['sensor_id'], r['timestamp']] for r in traffic)
    traffic_summary = []
    for q in query_ids:
        values = [float(r['traffic_value']) for r in traffic if r['query_id'] == q]
        if values:
            traffic_summary.append({'query_id': q, 'accepted_sensor_count': sum(a == q for a, _ in accepted),
                                    'sample_count': len(values), 'mean_traffic_value': statistics.mean(values),
                                    'minimum': min(values), 'maximum': max(values),
                                    'zero_samples': sum(v == 0 for v in values), 'units': 'not_declared_by_csv'})
    write_csv(output / 'accepted_traffic_summary.csv', traffic_summary)
    validation = {'sessions': len(rows), 'unique_query_sensor_pairs': len(unique),
                  'accepted_pairs': len(accepted), 'accepted_traffic_samples': len(traffic),
                  'decisions_and_payloads_verified': True, 'repeated_decisions_and_bytes_stable': True,
                  'max_partition_area_difference_sr': max_partition_error,
                  'accepted_below_reference_interval': len(below_reference),
                  'rejected_above_reference_interval': len(above_reference_rejected),
                  'reference_is_numeric_not_exact': True}
    (output / 'validation.json').write_text(json.dumps(validation, indent=2) + '\n')
    table = ['| 区域 | 接受传感器/总数 | 接受率 | Q平均耗时 ms | Q P95 ms | 平均实际通信 KiB |',
             '| --- | ---: | ---: | ---: | ---: | ---: |']
    summaries = read_csv(output / 'summary.csv')
    for r in summaries:
        q = r['query_id']
        count = sum(a == q for a, _ in accepted)
        table.append(f"| {q} | {count}/{len(sensors)} | {100*float(r['acceptance_rate']):.2f}% | "
                     f"{float(r['mean_q_ms']):.2f} | {float(r['p95_q_ms']):.2f} | "
                     f"{float(r['mean_actual_bytes'])/1024:.2f} |")
    reasons = Counter(r['reason'] for r in unique)
    details = '\n'.join(f'- `{name}`：{count} 个传感器/区域组合。' for name, count in sorted(reasons.items()))
    examples = []
    for accept in (1, 0):
        candidates = [r for r in unique if int(r['accepted']) == accept]
        if not candidates:
            examples.append(f"- {'接受' if accept else '拒绝'}例：本次样本没有该类决策。")
            continue
        r = max(candidates, key=lambda r: int(r['depth']))
        examples.append(f"- {'接受' if accept else '拒绝'}例：{r['query_id']} / sensor {r['sensor_id']}，"
                        f"深度 {r['depth']}，`{r['reason']}`；外部覆盖界 "
                        f"[{float(r['oracle_lower']):.8f}, {float(r['oracle_upper']):.8f}]，"
                        f"独立数值参考 {float(r['reference_coverage']):.8f} "
                        f"± {float(r['reference_error']):.2g}。")
    report = f"""# METR-LA 多区域实验结果

已完成 {len(rows):,} 次真实双进程密码协议会话：{len(sensors)} 个传感器 × 3 个固定不规则球面查询区域 × {config['repeats']} 次重复。采用 Google S2 0.10.0，rho={config['rho_req']}、L0={config['initial_level']}、d_max={config['max_depth']}。每次会话均检查协议决策、OT 载荷和两端字节计数。

{chr(10).join(table)}

耗时为 Debug 项目构建下的 localhost TCP 冷启动会话，每次包含真实 base OT 和扩展；表中 Q 耗时不含进程启动和离线 S2，后者总计 {config['geometry_preprocessing_wall_ms']:.2f} ms（整个数据集）。S2 依赖为 Release。P95 使用 nearest-rank，按每区域 {len(sensors)*config['repeats']} 次会话计算。通信为双方实际应用层发送之和，不含 TCP/IP 头。不能用这组数据代表 WAN 或论文优化实现的性能。

## 数据范围

完整交通 CSV 已审计：{audit['time_rows']:,} 行时间、{audit['numeric_values']:,} 个数值，{audit['first_timestamp']} 至 {audit['last_timestamp']}；零值 {audit['zero_values']:,}，保留且未插补。ID 与地理表一一匹配。CSV 没有声明量纲和时间区。

实际 OT 数据选择每个传感器最早连续 {config['samples_per_payload']} 条，即 {audit['selected_first_timestamp']} 至 {audit['selected_last_timestamp']}。每次 JSON 载荷统一填充到 {config['public_payload_capacity']} 字节容量。共接受 {len(accepted)} 个传感器/区域组合，去除重复会话后输出 {len(traffic):,} 条区域交通记录；不同区域之间不去重，涉及 {len({s for _, s in accepted})} 个不同传感器。没有传输整个四个月时间序列。

## 决策与验证

以下按 {len(unique)} 个组合计数，已去除重复会话：

{details}

{chr(10).join(examples)}

所有会话与独立外部几何界的协议决策一致，接受数据逐字节一致，拒绝返回空结果；三次重复的决策、停止深度和通信大小一致。所有深度的分区面积差最大 {max_partition_error:.3g} sr，累计覆盖界单调收紧。相对于数值参考区间，接受却低于阈值的组合为 {len(below_reference)}，拒绝却高于阈值的组合为 {len(above_reference_rejected)}。

最大深度未决的组合数见上述决策统计；该分支也由合成回归覆盖。真实双方进程还报告 Linux `ru_maxrss` 峰值内存，范围是单次 party process invocation；网络配置和实测 RTT 记录在 `experiment_config.json` 与 `raw_runs.csv`。本实验不构成密码或几何数值误差的安全证明。oracle 与私有预处理文件属于外部实验记录，未向正常 Q 输出。

## 文件与复现

- [逐次原始记录](raw_runs.csv)、[每区域汇总](summary.csv)、[按原因和深度汇总](summary_by_decision.csv)。
- [接受交通数据](accepted_traffic_results.csv)、[交通数值汇总](accepted_traffic_summary.csv)、[实际载荷样本](selected_traffic_samples.csv)。
- [查询顶点](query_vertices.csv)、[传感器和区域地图](sensor_query_map.svg)、[实际 S2 网格](prepared/sensor_s2_cells.csv)。
- [全表审计](dataset_audit.json)、[运行配置及二进制哈希](experiment_config.json)、[独立验证结果](validation.json)、[每轮几何参考](prepared/geometry_oracle.csv)。
- [机器环境](environment.json)、[源码校验清单](source_manifest.json)、[执行日志](execution.log)、[结果文件校验清单](SHA256SUMS)。

在项目根目录执行 `python3 scripts/run_dataset_experiment.py --output experiment_results/metr_la_s2_new` 可重新测量；执行 `python3 scripts/analyze_dataset_results.py --output experiment_results/metr_la_s2_new` 可验证新目录并生成报告。构建说明见仓库根目录的 README.md。
"""
    (output / 'RESULTS.md').write_text(report)
    paths = [p for p in output.rglob('*') if p.is_file() and p.name != 'SHA256SUMS']
    (output / 'SHA256SUMS').write_text(''.join(f"{hashlib.sha256(p.read_bytes()).hexdigest()}  "
                                            f"{p.relative_to(output)}\n" for p in sorted(paths)))
    print(json.dumps(validation, indent=2))


if __name__ == '__main__':
    main()
