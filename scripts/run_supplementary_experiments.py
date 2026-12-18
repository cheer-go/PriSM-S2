#!/usr/bin/env python3
"""Run and audit the supplementary PriSM-S2 experiments.

Experiment A is an offline audit of the real-S2 geometry oracle.  Experiment B
reruns the real two-process protocol on the same prepared boundary cases with
adaptive and fixed-round stopping.  The script deliberately keeps the oracle
outside both party processes.
"""

import argparse
from collections import Counter, defaultdict
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import platform
import socket
import statistics
import subprocess
import sys
import time


PROJECT = Path(__file__).resolve().parents[1]
ARCHIVE = PROJECT / "experiment_results" / "variable_experiments_archive"
BASELINE = ARCHIVE / "baseline_metr_la_s2"
SCALE = 1 << 52
RHO = 0.8
MAX_DEPTH = 4
L0 = 12


def read_csv(path):
    with path.open(newline="") as stream:
        return list(csv.DictReader(stream))


def write_csv(path, rows, fieldnames=None):
    if fieldnames is None:
        fieldnames = list(rows[0]) if rows else []
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=fieldnames)
        writer.writeheader()
        writer.writerows(rows)


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def reference_status(coverage, error, rho=RHO):
    if coverage - error >= rho:
        return "reference_above_threshold"
    if coverage + error < rho:
        return "reference_below_threshold"
    return "reference_indeterminate"


def decide(rounds, weighted, rho=RHO):
    """Apply the same conservative stopping rule to one oracle sequence."""
    for row in sorted(rounds, key=lambda item: int(item["depth"])):
        cells = int(row["cells"])
        inside = int(row["inside"])
        boundary = int(row["boundary"])
        if weighted:
            lower, upper = float(row["lower"]), float(row["upper"])
        else:
            lower = inside / cells
            upper = (inside + boundary) / cells
        if lower >= rho:
            return {"decision": "accepted", "reason": "lower_bound_reached",
                    "depth": int(row["depth"])}
        if upper < rho:
            return {"decision": "rejected", "reason": "upper_bound_insufficient",
                    "depth": int(row["depth"])}
    return {"decision": "rejected", "reason": "unresolved_at_max_depth",
            "depth": max(int(row["depth"]) for row in rounds)}


def error_class(result, status):
    if status == "reference_indeterminate":
        return "reference_indeterminate"
    expected = status == "reference_above_threshold"
    if result["decision"] == "accepted":
        return "correct_accept" if expected else "false_accept"
    if result["reason"] == "unresolved_at_max_depth":
        return "unresolved"
    return "correct_reject" if not expected else "deterministic_false_reject"


def load_historical_oracle():
    oracle = defaultdict(list)
    for row in read_csv(BASELINE / "prepared" / "geometry_oracle.csv"):
        oracle[row["query_id"], row["sensor_id"]].append(row)
    return oracle


def load_historical_repeats():
    grouped = defaultdict(set)
    rows = read_csv(BASELINE / "raw_runs.csv")
    for row in rows:
        grouped[row["query_id"], row["sensor_id"]].add(
            (row["accepted"], row["reason"], row["depth"]))
    return rows, grouped


def case_rows_from_oracle(oracle, source):
    cases, rounds = [], []
    for (query_id, sensor_id), sequence in sorted(oracle.items()):
        sequence = sorted(sequence, key=lambda row: int(row["depth"]))
        reference = float(sequence[0]["reference_coverage"])
        error = float(sequence[0]["reference_error"])
        status = reference_status(reference, error)
        area = decide(sequence, True)
        count = decide(sequence, False)
        case_id = f"{source}:{query_id}:{sensor_id}"
        common = {
            "case_id": case_id, "source": source, "query_id": query_id,
            "sensor_id": sensor_id, "L0": L0, "rho": RHO,
            "d_max": MAX_DEPTH, "reference_coverage": reference,
            "reference_error": error, "reference_status": status,
        }
        cases.append({**common,
                      "area_decision": area["decision"], "area_reason": area["reason"],
                      "area_depth": area["depth"],
                      "count_decision": count["decision"], "count_reason": count["reason"],
                      "count_depth": count["depth"],
                      "decision_disagrees": int(area != count),
                      "area_error_class": error_class(area, status),
                      "count_error_class": error_class(count, status),
                      "reference_distance": abs(reference - RHO)})
        for row in sequence:
            cells = int(row["cells"])
            inside = int(row["inside"])
            boundary = int(row["boundary"])
            rounds.append({
                **common, "depth": row["depth"], "cells": cells,
                "inside": inside, "boundary": boundary,
                "outside": int(row["outside"]),
                "area_lower": row["lower"], "area_upper": row["upper"],
                "count_lower": inside / cells,
                "count_upper": (inside + boundary) / cells,
                "p_area_sr": row["p_area_sr"],
                "partition_area_sr": row["partition_area_sr"],
                "reference_coverage": reference, "reference_error": error,
            })
    return cases, rounds


def summarize_area(cases, rounds, source):
    def count_class(field, value):
        return sum(row[field] == value for row in cases if row["source"] == source)

    selected = [row for row in cases if row["source"] == source]
    selected_rounds = [row for row in rounds if row["source"] == source]
    differences = []
    for row in selected_rounds:
        differences.append(max(abs(float(row["area_lower"]) - float(row["count_lower"])),
                               abs(float(row["area_upper"]) - float(row["count_upper"]))))
    return {
        "source": source,
        "combinations": len(selected),
        "round_rows": len(selected_rounds),
        "reference_above_threshold": count_class("reference_status", "reference_above_threshold"),
        "reference_below_threshold": count_class("reference_status", "reference_below_threshold"),
        "reference_indeterminate": count_class("reference_status", "reference_indeterminate"),
        "decision_disagreements": sum(int(row["decision_disagrees"]) for row in selected),
        "area_false_accept": count_class("area_error_class", "false_accept"),
        "area_deterministic_false_reject": count_class("area_error_class", "deterministic_false_reject"),
        "area_unresolved": count_class("area_error_class", "unresolved"),
        "count_false_accept": count_class("count_error_class", "false_accept"),
        "count_deterministic_false_reject": count_class("count_error_class", "deterministic_false_reject"),
        "count_unresolved": count_class("count_error_class", "unresolved"),
        "rounds_with_weight_difference": sum(value > 0 for value in differences),
        "max_abs_bound_difference": max(differences) if differences else 0,
        "min_reference_distance": min((float(row["reference_distance"]) for row in selected), default=None),
    }


def run_area(output, generate_search=True):
    area_dir = output / "area_weighted_vs_count"
    area_dir.mkdir(parents=True, exist_ok=True)
    oracle = load_historical_oracle()
    raw_rows, repeat_groups = load_historical_repeats()
    historical_cases, historical_rounds = case_rows_from_oracle(oracle, "historical_baseline")

    # The historical raw runs are a required replay check, not new protocol runs.
    raw_stable = all(len(values) == 1 for values in repeat_groups.values())
    raw_keys = {(row["query_id"], row["sensor_id"], row["repeat"]) for row in raw_rows}
    expected_keys = {(q, s, str(repeat)) for q, s in oracle for repeat in (1, 2, 3)}
    replay_validation = {
        "historical_combinations": len(oracle),
        "historical_sessions": len(raw_rows),
        "raw_repeat_decisions_stable": raw_stable,
        "raw_session_set_complete": raw_keys == expected_keys,
        "historical_summary": summarize_area(historical_cases, historical_rounds, "historical_baseline"),
    }

    new_cases, new_rounds = [], []
    search_config = None
    if generate_search:
        new_cases, new_rounds, search_config = generate_s2_search(output / "s2_boundary_search")

    cases = historical_cases + new_cases
    rounds = historical_rounds + new_rounds
    write_csv(area_dir / "area_cases.csv", cases)
    write_csv(area_dir / "area_rounds.csv", rounds)
    summaries = [summarize_area(cases, rounds, source)
                 for source in sorted({row["source"] for row in cases})]
    write_csv(area_dir / "area_summary.csv", summaries)
    replay_validation["new_s2_search"] = search_config
    replay_validation["combined_summary"] = summaries
    (area_dir / "validation.json").write_text(json.dumps(replay_validation, indent=2) + "\n")
    return replay_validation


def generate_s2_search(search_dir):
    """Generate reproducible real-S2 polygon variants and audit them offline."""
    input_dir = search_dir / "inputs"
    prepared = search_dir / "prepared"
    input_dir.mkdir(parents=True, exist_ok=True)
    prepared.mkdir(parents=True, exist_ok=True)
    scales = [0.60, 0.75, 0.90, 1.00, 1.10, 1.25, 1.40]
    source_vertices = BASELINE / "prepared" / "vertices.txt"
    source_sensors = PROJECT / "graph_sensor_locations.csv"
    vertices = defaultdict(list)
    for line in source_vertices.read_text().splitlines():
        name, lat, lon = line.split()
        vertices[name].append((float(lat), float(lon)))
    with (input_dir / "vertices.txt").open("w") as stream:
        for name, points in sorted(vertices.items()):
            center_lat = sum(point[0] for point in points) / len(points)
            center_lon = sum(point[1] for point in points) / len(points)
            for scale in scales:
                variant = f"{name}_s{int(scale * 100):03d}"
                for lat, lon in points:
                    stream.write(f"{variant} {center_lat + scale * (lat - center_lat):.9f} "
                                 f"{center_lon + scale * (lon - center_lon):.9f}\n")
    with source_sensors.open(newline="") as source, (input_dir / "sensors.txt").open("w") as target:
        for row in csv.DictReader(source):
            target.write(f"{row['sensor_id']} {row['latitude']} {row['longitude']}\n")
    command = [str(PROJECT / "build/prism_s2_geography"), str(input_dir / "sensors.txt"),
               str(input_dir / "vertices.txt"), str(prepared), str(L0), str(MAX_DEPTH)]
    result = subprocess.run(command, check=True, text=True, capture_output=True)
    oracle = defaultdict(list)
    for row in read_csv(prepared / "geometry_oracle.csv"):
        oracle[row["query_id"], row["sensor_id"]].append(row)
    cases, rounds = case_rows_from_oracle(oracle, "new_s2_search")
    write_csv(search_dir / "area_new_cases.csv", cases)
    write_csv(search_dir / "area_new_rounds.csv", rounds)
    summary = summarize_area(cases, rounds, "new_s2_search")
    write_csv(search_dir / "area_new_summary.csv", [summary])
    config = {
        "source": "generated_real_s2_polygon_variants",
        "L0": L0, "d_max": MAX_DEPTH, "rho": RHO, "scales": scales,
        "sensor_count": len(read_csv(source_sensors)),
        "command": command, "geography_stdout": result.stdout.strip(),
        "vertices_sha256": sha256(input_dir / "vertices.txt"),
        "sensors_sha256": sha256(input_dir / "sensors.txt"),
        "summary": summary,
    }
    (search_dir / "config.json").write_text(json.dumps(config, indent=2) + "\n")
    return cases, rounds, config


def percentile(values, p=0.95):
    values = sorted(values)
    if not values:
        return None
    return values[max(0, math.ceil(len(values) * p) - 1)]


def pair_run_row(case, repeat, mode, q, r, wall, expected_hex, execution_order):
    accepted = bool(q["accepted"])
    payload_ok = q["data_hex"] == (expected_hex if accepted else None)
    return {
        "case_id": case["case_id"], "query_id": case["query_id"],
        "sensor_id": case["sensor_id"], "repeat": repeat, "mode": mode,
        "network_profile": "localhost", "status": "ok",
        "accepted": int(accepted), "reason": q["reason"],
        "first_decision_depth": "" if q.get("first_decision_depth") is None else q["first_decision_depth"],
        "executed_depth": q["depth"], "payload_verified": int(payload_ok),
        "q_payload_ot_calls": q.get("payload_ot_calls", "not_reported"),
        "r_payload_ot_calls": r.get("payload_ot_calls", "not_reported"),
        "q_total_ms": q["total_ms"], "r_total_ms": r["total_ms"], "wall_ms": wall,
        "q_geometry_ms": q["geometry_ms"], "r_geometry_ms": r["geometry_ms"],
        "q_phase1_ms": q["phase1_ms"], "r_phase1_ms": r["phase1_ms"],
        "q_phase2_ms": q["phase2_ms"], "r_phase2_ms": r["phase2_ms"],
        "q_phase3_ms": q["phase3_ms"], "r_phase3_ms": r["phase3_ms"],
        "q_bytes_sent": q["bytes_sent"], "r_bytes_sent": r["bytes_sent"],
        "actual_application_bytes": int(q["bytes_sent"]) + int(r["bytes_sent"]),
        "q_peak_memory_bytes": q.get("peak_rss_bytes", "not_reported"),
        "r_peak_memory_bytes": r.get("peak_rss_bytes", "not_reported"),
        "execution_order": execution_order,
        "error": "",
    }


def run_mismatched_modes(party, q_input, r_input, capacity, payload_capacity):
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    common = [str(party), "--address", f"127.0.0.1:{port}", "--rho", str(RHO),
              "--max-depth", str(MAX_DEPTH), "--initial-level", str(L0),
              "--root-count", str(capacity), "--payload-capacity", str(payload_capacity),
              "--prepared-geometry", "s2"]
    q_command = common + ["--refinement-mode", "adaptive", "--role", "querier", "--input", str(q_input)]
    r_command = common + ["--refinement-mode", "fixed_rounds", "--role", "responder", "--input", str(r_input)]
    q = subprocess.Popen(q_command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    r = subprocess.Popen(r_command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        q.communicate(timeout=30)
        r.communicate(timeout=30)
    finally:
        for process in (q, r):
            if process.poll() is None:
                process.kill()
                process.communicate()
    return q.returncode != 0 or r.returncode != 0


def run_refinement(output, repetitions=3, limit=None):
    from run_dataset_experiment import run_pair

    refinement = output / "adaptive_vs_fixed_rounds"
    refinement.mkdir(parents=True, exist_ok=True)
    oracle = load_historical_oracle()
    raw_rows, _ = load_historical_repeats()
    raw_by_case = {(row["query_id"], row["sensor_id"]): row for row in raw_rows}
    boundary = []
    for key, rows in sorted(oracle.items()):
        depth_zero = next(row for row in rows if int(row["depth"]) == 0)
        if int(depth_zero["boundary"]) > 0:
            q, s = key
            boundary.append({"case_id": f"boundary:{q}:{s}", "query_id": q,
                             "sensor_id": s, "original_reason": raw_by_case[key]["reason"],
                             "original_depth": raw_by_case[key]["depth"]})
    if limit is not None:
        boundary = boundary[:limit]
    prepared = BASELINE / "prepared"
    party = PROJECT / "build" / "prism_s2_party"
    rows = []
    mismatch_check = run_mismatched_modes(party, prepared / f"{boundary[0]['query_id']}.qgeom",
                                          prepared / f"{boundary[0]['sensor_id']}.rprivate", 128, 2048) if boundary else False
    execution_order = 0
    for index, case in enumerate(boundary):
        q_input = prepared / f"{case['query_id']}.qgeom"
        r_input = prepared / f"{case['sensor_id']}.rprivate"
        expected_hex = r_input.read_text().splitlines()[0].strip()
        for repeat in range(1, repetitions + 1):
            modes = ["adaptive", "fixed_rounds"] if (index + repeat) % 2 else ["fixed_rounds", "adaptive"]
            for mode in modes:
                execution_order += 1
                try:
                    q, r, wall = run_pair(party, q_input, r_input, RHO, MAX_DEPTH,
                                          L0, 128, 2048, mode=mode)
                    rows.append(pair_run_row(case, repeat, mode, q, r, wall,
                                             expected_hex, execution_order))
                except Exception as error:
                    rows.append({"case_id": case["case_id"], "query_id": case["query_id"],
                                 "sensor_id": case["sensor_id"], "repeat": repeat,
                                 "mode": mode, "network_profile": "localhost", "status": "failed",
                                 "accepted": "", "reason": "", "first_decision_depth": "",
                                 "executed_depth": "", "payload_verified": "", "q_payload_ot_calls": "",
                                 "r_payload_ot_calls": "", "q_total_ms": "", "r_total_ms": "",
                                 "wall_ms": "", "q_geometry_ms": "", "r_geometry_ms": "",
                                 "q_phase1_ms": "", "r_phase1_ms": "", "q_phase2_ms": "",
                                 "r_phase2_ms": "", "q_phase3_ms": "", "r_phase3_ms": "",
                                 "q_bytes_sent": "", "r_bytes_sent": "",
                                 "actual_application_bytes": "", "q_peak_memory_bytes": "",
                                 "r_peak_memory_bytes": "", "execution_order": execution_order,
                                 "error": str(error)})
                if len(rows) % 20 == 0:
                    print(f"refinement completed {len(rows)} records", flush=True)
    write_csv(refinement / "refinement_runs.csv", rows)
    by_key = defaultdict(dict)
    for row in rows:
        by_key[(row["case_id"], row["repeat"])][row["mode"]] = row
    pairs = []
    for key, modes in sorted(by_key.items()):
        adaptive, fixed = modes.get("adaptive"), modes.get("fixed_rounds")
        pair = {"case_id": key[0], "repeat": key[1], "status": "paired" if adaptive and fixed and
                adaptive["status"] == fixed["status"] == "ok" else "invalid"}
        if adaptive and fixed and adaptive["status"] == fixed["status"] == "ok":
            pair.update({
                "decision_matches": int(adaptive["accepted"] == fixed["accepted"] and
                                         adaptive["reason"] == fixed["reason"]),
                "payload_matches": int(int(adaptive["payload_verified"]) ==
                                         int(fixed["payload_verified"]) == 1),
                "adaptive_first_decision_depth": adaptive["first_decision_depth"],
                "fixed_first_decision_depth": fixed["first_decision_depth"],
                "adaptive_executed_depth": adaptive["executed_depth"],
                "fixed_executed_depth": fixed["executed_depth"],
                "delta_q_total_ms_fixed_minus_adaptive": float(fixed["q_total_ms"]) - float(adaptive["q_total_ms"]),
                "delta_q_phase2_ms_fixed_minus_adaptive": float(fixed["q_phase2_ms"]) - float(adaptive["q_phase2_ms"]),
                "delta_wall_ms_fixed_minus_adaptive": float(fixed["wall_ms"]) - float(adaptive["wall_ms"]),
                "delta_bytes_fixed_minus_adaptive": int(fixed["actual_application_bytes"]) - int(adaptive["actual_application_bytes"]),
            })
        else:
            pair.update({"decision_matches": "", "payload_matches": "", "adaptive_first_decision_depth": "",
                         "fixed_first_decision_depth": "", "adaptive_executed_depth": "",
                         "fixed_executed_depth": "", "delta_q_total_ms_fixed_minus_adaptive": "",
                         "delta_q_phase2_ms_fixed_minus_adaptive": "", "delta_wall_ms_fixed_minus_adaptive": "",
                         "delta_bytes_fixed_minus_adaptive": ""})
        pairs.append(pair)
    write_csv(refinement / "refinement_pairs.csv", pairs)

    valid = [row for row in rows if row["status"] == "ok"]
    summary = []
    for mode in ("adaptive", "fixed_rounds"):
        group = [row for row in valid if row["mode"] == mode]
        for label, subset in [("all_boundary", group)]:
            summary.append({"group": label, "mode": mode, "runs": len(subset),
                            "failed_runs": sum(row["mode"] == mode and row["status"] != "ok" for row in rows),
                            "mean_q_total_ms": statistics.mean(float(row["q_total_ms"]) for row in subset) if subset else None,
                            "median_q_total_ms": statistics.median(float(row["q_total_ms"]) for row in subset) if subset else None,
                            "p95_q_total_ms": percentile([float(row["q_total_ms"]) for row in subset]),
                            "mean_q_phase2_ms": statistics.mean(float(row["q_phase2_ms"]) for row in subset) if subset else None,
                            "mean_actual_bytes": statistics.mean(int(row["actual_application_bytes"]) for row in subset) if subset else None,
                            "mean_executed_depth": statistics.mean(int(row["executed_depth"]) for row in subset) if subset else None,
                            "mean_first_decision_depth": statistics.mean(int(row["first_decision_depth"]) for row in subset if row["first_decision_depth"] != "") if any(row["first_decision_depth"] != "" for row in subset) else None})
    valid_pairs = [row for row in pairs if row["status"] == "paired"]
    summary.append({"group": "paired_differences", "mode": "fixed_minus_adaptive", "runs": len(valid_pairs),
                    "failed_runs": len(pairs) - len(valid_pairs),
                    "mean_q_total_ms": statistics.mean(float(row["delta_q_total_ms_fixed_minus_adaptive"]) for row in valid_pairs) if valid_pairs else None,
                    "median_q_total_ms": statistics.median(float(row["delta_q_total_ms_fixed_minus_adaptive"]) for row in valid_pairs) if valid_pairs else None,
                    "p95_q_total_ms": percentile([float(row["delta_q_total_ms_fixed_minus_adaptive"]) for row in valid_pairs]),
                    "mean_q_phase2_ms": statistics.mean(float(row["delta_q_phase2_ms_fixed_minus_adaptive"]) for row in valid_pairs) if valid_pairs else None,
                    "mean_actual_bytes": statistics.mean(int(row["delta_bytes_fixed_minus_adaptive"]) for row in valid_pairs) if valid_pairs else None,
                    "mean_executed_depth": None, "mean_first_decision_depth": None})
    write_csv(refinement / "refinement_summary.csv", summary)
    validation = {
        "boundary_cases_selected": len(boundary), "repetitions": repetitions,
        "expected_runs": len(boundary) * repetitions * 2,
        "actual_runs": len(rows), "successful_runs": len(valid),
        "failed_runs": len(rows) - len(valid), "paired_records": len(valid_pairs),
        "decision_mismatches": sum(not int(row["decision_matches"]) for row in valid_pairs),
        "payload_mismatches": sum(not int(row["payload_matches"]) for row in valid_pairs),
        "payload_ot_call_violations": sum(int(row.get("q_payload_ot_calls", 0)) != 1 or
                                           int(row.get("r_payload_ot_calls", 0)) != 1
                                           for row in valid),
        "mode_mismatch_rejected": mismatch_check,
        "source_raw_boundary_cases": "baseline_metr_la_s2/prepared",
    }
    (refinement / "validation.json").write_text(json.dumps(validation, indent=2) + "\n")
    return validation


def write_readme(output, area_validation, refinement_validation, command_line):
    text = f"""# PriSM-S2 补充实验

本目录由 `scripts/run_supplementary_experiments.py` 生成，对应任务说明 `prism-s2-supplementary-experiments.md`。

## 实验 A：面积加权 vs. 网格计数

- `area_weighted_vs_count/area_cases.csv`：历史 621 个真实 S2 组合及新增搜索夹具的一行决策记录。
- `area_weighted_vs_count/area_rounds.csv`：每个深度的 inside/boundary/outside、面积界和计数界。
- `area_weighted_vs_count/area_summary.csv`：分来源汇总。
- `s2_boundary_search/`：新增真实 S2 多边形缩放搜索的输入、prepared 几何和结果。

历史基线复算：{area_validation['historical_combinations']} 个组合，原始重复稳定={area_validation['raw_repeat_decisions_stable']}，面积/计数结论分歧={area_validation['historical_summary']['decision_disagreements']}。

## 实验 B：自适应停止 vs. 固定轮次

- `adaptive_vs_fixed_rounds/refinement_runs.csv`：每个 Q/R 模式的原始会话记录。
- `adaptive_vs_fixed_rounds/refinement_pairs.csv`：同一组合和重复编号的配对差值。
- `adaptive_vs_fixed_rounds/refinement_summary.csv`：耗时、Phase 2、通信和执行深度汇总。
- `adaptive_vs_fixed_rounds/validation.json`：失败、配对、决策、OT 次数和模式不匹配检查。

边界组合数={refinement_validation['boundary_cases_selected']}，期望运行={refinement_validation['expected_runs']}，成功={refinement_validation['successful_runs']}，失败={refinement_validation['failed_runs']}，有效配对={refinement_validation['paired_records']}。

## 口径

- A 使用真实 S2 几何 oracle 的离线参考；oracle 不进入 Q/R。
- B 使用真实双进程协议、localhost TCP、L0=12、rho=0.8、d_max=4、公开容量 128、载荷容量 2048；每次只执行一次数据 OT。
- `fixed_rounds` 只改变边界细化停止策略；它仍逐轮执行 1..d_max，不跳到末层，不用空消息填充。
- socket 字节是实际应用层发送字节，不包含 TCP/IP 头；时间为协议进程内部在线时间，wall 另外包含进程启动开销。
- 固定轮次会改变停止轮次泄露，仅作为性能对照，不表示隐私泄露特征相同。

## 执行命令

```text
{command_line}
```
"""
    (output / "README.md").write_text(text)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path,
                        default=PROJECT / "experiment_results" / "supplementary" / "20261215")
    parser.add_argument("--skip-area-search", action="store_true")
    parser.add_argument("--skip-refinement", action="store_true")
    parser.add_argument("--refinement-limit", type=int)
    parser.add_argument("--repetitions", type=int, default=3)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    area_validation = run_area(args.output, not args.skip_area_search)
    refinement_validation = {"boundary_cases_selected": 0, "expected_runs": 0,
                             "successful_runs": 0, "failed_runs": 0, "paired_records": 0}
    if not args.skip_refinement:
        refinement_validation = run_refinement(args.output, args.repetitions, args.refinement_limit)
    config = {
        "script": str(Path(__file__).resolve()), "project": str(PROJECT),
        "platform": platform.platform(), "python": sys.version,
        "rho": RHO, "L0": L0, "d_max": MAX_DEPTH,
        "command": " ".join(sys.argv), "area": area_validation,
        "refinement": refinement_validation,
    }
    (args.output / "config.json").write_text(json.dumps(config, indent=2, default=str) + "\n")
    write_readme(args.output, area_validation, refinement_validation, " ".join(sys.argv))
    print(json.dumps({"output": str(args.output), "area": area_validation,
                      "refinement": refinement_validation}, indent=2, default=str))


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.SubprocessError, ValueError, KeyError) as error:
        print(f"supplementary experiments failed: {error}", file=sys.stderr)
        sys.exit(1)