#!/usr/bin/env python3
"""Summarize the C++17 synthetic variable-experiment CSV."""

import argparse
import csv
import math
import platform
import statistics
from collections import defaultdict
from pathlib import Path


def f(row, name):
    return float(row[name])


def summary(values):
    if not values:
        return ("not_measured",) * 5
    mean = statistics.fmean(values)
    std = statistics.stdev(values) if len(values) > 1 else 0.0
    return mean, std, min(values), max(values), len(values)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("csv", type=Path)
    parser.add_argument("--summary", type=Path)
    parser.add_argument("--report", type=Path)
    args = parser.parse_args()
    rows = list(csv.DictReader(args.csv.open(newline="")))
    if not rows:
        raise SystemExit("empty experiment CSV")
    groups = defaultdict(list)
    for row in rows:
        if row["warmup"] == "0":
            groups[(row["experiment_name"], row["variable"], row["variable_value"])].append(row)
    summary_rows = []
    for (experiment, variable, value), group in sorted(groups.items()):
        total = summary([f(r, "total_ms") for r in group])
        phase1 = summary([f(r, "phase1_ms") for r in group])
        phase2 = summary([f(r, "phase2_ms") for r in group])
        phase3 = summary([f(r, "phase3_ms") for r in group])
        memory = summary([int(r["peak_memory_bytes"]) for r in group
                          if r["peak_memory_bytes"].isdigit()])
        accepted = statistics.fmean(int(r["accepted"]) for r in group)
        phase2_nodes = statistics.fmean(
            int(r["phase2_nodes"]) / int(r["completed_nodes"])
            if int(r["completed_nodes"]) else 0.0 for r in group
        )
        summary_rows.append({
            "experiment_name": experiment, "variable": variable, "variable_value": value,
            "runs": total[4], "accepted_rate": accepted,
            "phase2_entry_rate": phase2_nodes,
            "mean_total_ms": total[0], "std_total_ms": total[1], "min_total_ms": total[2], "max_total_ms": total[3],
            "mean_phase1_ms": phase1[0], "mean_phase2_ms": phase2[0], "mean_phase3_ms": phase3[0],
            "mean_peak_memory_bytes": memory[0], "std_peak_memory_bytes": memory[1],
            "mean_refinement_level": statistics.fmean(int(r["refinement_level"]) for r in group),
            "mean_lower_bound": statistics.fmean(f(r, "lower_bound") for r in group),
            "mean_upper_bound": statistics.fmean(f(r, "upper_bound") for r in group),
            "mean_boundary_count": statistics.fmean(int(r["boundary_count"]) for r in group),
        })
    summary_path = args.summary or args.csv.with_name("summary.csv")
    with summary_path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=list(summary_rows[0]))
        writer.writeheader()
        writer.writerows(summary_rows)
    report_path = args.report or args.csv.with_suffix(".md")
    lines = ["# PriSM-S2 变量对比实验", "", f"- 原始记录：`{args.csv}`",
             f"- 运行环境：{platform.platform()}，Python {platform.python_version()}",
             "- 几何：synthetic_geometry；密码组件：mock_crypto。mock 时间不是密码协议性能。",
             "- mock 的通信为 `not_applicable_mock`；峰值内存是 Linux `ru_maxrss`，范围为本次实验进程 invocation。网络 RTT/带宽仍为 `not_measured`。", ""]
    lines += ["## 汇总", "", "| 实验 | 变量 | 值 | 次数 | 接受率 | 进入 Phase 2 | 总时间均值±标准差(ms) | 峰值 RSS 均值±标准差(MiB) | 平均细化层级 | 平均边界数 |", "|---|---|---:|---:|---:|---:|---:|---:|---:|---:|"]
    for row in summary_rows:
        memory_mean = row['mean_peak_memory_bytes'] / (1024 * 1024)
        memory_std = row['std_peak_memory_bytes'] / (1024 * 1024)
        lines.append(f"| {row['experiment_name']} | {row['variable']} | {row['variable_value']} | {row['runs']} | {row['accepted_rate']:.3f} | {row['phase2_entry_rate']:.3f} | {row['mean_total_ms']:.4f} ± {row['std_total_ms']:.4f} | {memory_mean:.2f} ± {memory_std:.2f} | {row['mean_refinement_level']:.2f} | {row['mean_boundary_count']:.2f} |")
    lines += ["", "## 解释与限制", "", "- `N` 实验在当前单实例模拟器中重复执行 N 个相同形态的 P；因此它测量控制器批量规模趋势，不是 207 个真实 S2 会话的通信性能。", "- synthetic query 使用面积区间表示，形状名用于可控对照标签；它不等同于真实球面多边形顶点几何。", "- 改变 `initial_s2_level` 会改变空间表示粒度；不能声称所有行使用同一个 P。", "- `fixed_max_depth`、`coarse_only` 和 `exact_geometry` 是明文几何/消融对照，`adaptive_refinement` 才复用现有协议模拟器。", "- 覆盖率边界由面积加权计算，未使用 epsilon 放宽阈值；每个 adaptive 结果都应满足 `lower_bound <= exact_coverage <= upper_bound`。", "- mock 没有 socket，因此通信量为 `not_applicable_mock`；峰值内存已通过 Linux `ru_maxrss` 测量。网络 RTT 和带宽不属于该 mock 进程实验。"]
    report_path.write_text("\n".join(lines) + "\n")
    print(f"wrote {summary_path}")
    print(f"wrote {report_path}")


if __name__ == "__main__":
    main()