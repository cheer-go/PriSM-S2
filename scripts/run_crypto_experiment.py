#!/usr/bin/env python3
"""External test harness. Only this process has BOTH fixture inputs and truth.

Each child receives a different private input file. No intermediate crypto
shares are reconstructed in normal party runs. Reported bounds are computed
from the parent's controlled fixture, explicitly marked as oracle diagnostics.
"""

import argparse
import csv
import json
import math
from pathlib import Path
import socket
import subprocess
import sys
import tempfile


AREA = 1 << 52
MASK = (1 << 64) - 1
NAMES = ["complete_inside", "complete_outside", "high_coverage", "low_coverage",
         "multi_round", "max_depth_rejection", "threshold_equal"]


def fixture(name):
    covered = {
        "complete_inside": AREA, "complete_outside": 0,
        "high_coverage": AREA * 7 // 8, "low_coverage": AREA // 2,
        "multi_round": AREA * 13 // 16, "max_depth_rejection": AREA * 13 // 16,
        "threshold_equal": AREA * 3 // 4,
    }
    base = name
    if name in ("custom_rho", "zero_depth", "near_threshold", "ot_empty", "independent_roots"):
        base = {"custom_rho": "multi_round", "zero_depth": "high_coverage",
                "near_threshold": "threshold_equal", "ot_empty": "complete_inside",
                "independent_roots": "high_coverage"}[name]
    if name == "area_weighting":
        return {1: [(AREA // 2, AREA)]}, 1, b"weighted", 0.5
    if base not in covered:
        raise ValueError("unknown scenario: " + name)
    end = covered[base]
    root = 2 if name == "independent_roots" else 1
    region = {root: [(0, end)]} if end else {}
    # Analytic constants, independent of protocol calculations.
    truth = {"complete_inside": 1.0, "complete_outside": 0.0, "high_coverage": 0.875,
             "low_coverage": 0.5, "multi_round": 0.8125,
             "max_depth_rejection": 0.8125, "threshold_equal": 0.75}[base]
    return region, root, b"" if name == "ot_empty" else b"traffic-data", truth


def oracle(region, root, rho, maximum):
    """Independent area-interval oracle; no crypto-party diagnostics are used."""
    def classify(begin, end):
        parts = region.get(root, [])
        if any(a <= begin and end <= b for a, b in parts):
            return "inside"
        if any(a <= end and begin <= b for a, b in parts):
            return "boundary"
        return "outside"

    coarse = classify(0, AREA)
    if coarse == "inside":
        return True, "complete_inside", 0, [(0, 1, 1, 1)]
    if coarse == "outside":
        return False, "complete_outside", 0, [(0, 1, 0, 0)]
    cells = [(0, AREA)]
    rounds = []
    previous = (0, 1)
    for depth in range(1, maximum + 1):
        next_cells = []
        for begin, end in cells:
            width = end - begin
            cuts = [0, width // 8, width // 4, width // 2, width] if depth == 1 else [
                0, width // 4, width // 2, width * 3 // 4, width]
            next_cells.extend((begin + cuts[i], begin + cuts[i + 1]) for i in range(4))
        cells = next_cells
        assert sum(b - a for a, b in cells) == AREA
        lower = sum(b - a for a, b in cells if classify(a, b) == "inside") / AREA
        upper = sum(b - a for a, b in cells if classify(a, b) != "outside") / AREA
        assert previous[0] <= lower <= upper <= previous[1]
        previous = (lower, upper)
        rounds.append((depth, len(cells), lower, upper))
        if lower >= rho:
            return True, "lower_bound_reached", depth, rounds
        if upper < rho:
            return False, "upper_bound_insufficient", depth, rounds
    return False, "max_depth_unresolved", maximum, rounds or [(0, 1, 0, 1)]


def run_pair(executable, region, root, data, rho, depth, level, component=False, mismatch=False):
    # Ephemeral loopback port is for two locally spawned processes. External
    # deployments can invoke prism_s2_party directly with an explicit address.
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    with tempfile.TemporaryDirectory(prefix="prism-s2-inputs-") as folder:
        directory = Path(folder)
        q_file = directory / "querier.private"
        r_file = directory / "responder.private"
        q_file.write_text("".join(f"{r} {a} {b}\n" for r, parts in region.items() for a, b in parts))
        r_file.write_text(f"{root}\n{data.hex()}\n")
        common = [str(executable), "--address", f"127.0.0.1:{port}", "--rho", repr(rho),
                  "--max-depth", str(depth), "--initial-level", str(level),
                  "--root-count", "2", "--payload-capacity", "256"]
        if component:
            common += ["--component-test", "1"]
        q_command = common + ["--role", "querier", "--input", str(q_file)]
        r_command = common + ["--role", "responder", "--input", str(r_file)]
        if mismatch:
            r_command[r_command.index("--rho") + 1] = "0.9"
        q_process = subprocess.Popen(q_command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        r_process = subprocess.Popen(r_command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            q_output, q_error = q_process.communicate(timeout=90)
            r_output, r_error = r_process.communicate(timeout=15)
        finally:
            # Only terminate child processes created by this invocation.
            for process in (q_process, r_process):
                if process.poll() is None:
                    process.kill()
                    process.communicate()
        if mismatch:
            assert q_process.returncode and r_process.returncode, "parameter mismatch was accepted"
            assert "parameters do not match" in q_error and "parameters do not match" in r_error
            return None, None
        if q_process.returncode or r_process.returncode:
            raise RuntimeError(f"Q exit={q_process.returncode}: {q_error}\n"
                               f"R exit={r_process.returncode}: {r_error}")
        q_result, r_result = json.loads(q_output), json.loads(r_output)
        assert q_result["bytes_sent"] == r_result["bytes_received"] > 0
        assert r_result["bytes_sent"] == q_result["bytes_received"] > 0
        return q_result, r_result


def check_components(q, r):
    q_labels = [q["opprf_local"][i:i + 2] for i in range(0, 4, 2)]
    outputs = [r["opprf_local"][i:i + 2] for i in range(0, 14, 2)]
    assert outputs[0] == q_labels[0] and outputs[1] == q_labels[1]
    assert outputs[0] == outputs[5] and outputs[4] == outputs[6]
    assert all(value not in q_labels for value in outputs[2:5])
    assert len({tuple(value) for value in outputs[2:5]}) == 3
    expected = [int(i % 2 == 0) for i in range(256)]
    assert [a ^ b for a, b in zip(q["equality_share"], r["equality_share"])] == expected
    assert [(a + b) & MASK for a, b in zip(q["arithmetic_share"], r["arithmetic_share"])] == expected
    total = (q["weighted_sum_share"][0] + r["weighted_sum_share"][0]) & MASK
    assert total == sum((17 + i * i) * expected[i] for i in range(256))
    sums = [(a + b) & MASK for a, b in zip(q["msb_input_share"], r["msb_input_share"])]
    assert [a ^ b for a, b in zip(q["msb_output_share"], r["msb_output_share"])] == [x >> 63 for x in sums]
    assert q["compare_equal"] == [1, 1] and q["compare_below"] == [0, 0]
    assert q["compare_above"] == [0, 1]
    assert r["compare_equal"] == r["compare_below"] == r["compare_above"] == []
    assert q["peqt_output"] == expected and r["peqt_output"] == []
    assert q["ot_ok"] and r["ot_ok"]
    # Local shares must not be an unmasked copy of the complete match vector.
    assert q["equality_share"] != expected and r["equality_share"] != expected
    assert all(x not in (0, 1) for x in q["arithmetic_share"])


def execute(args, name, csv_output):
    if name in ("components", "session_mismatch"):
        q, r = run_pair(args.party_executable, {}, 1, b"", 0.8, 4, 10,
                        component=name == "components", mismatch=name == "session_mismatch")
        if name == "components":
            check_components(q, r)
            print(f"PASS real components; measured application bytes="
                  f"{q['bytes_sent'] + r['bytes_sent']}")
        else:
            print("PASS both parties reject inconsistent public parameters")
        return
    region, root, data, exact = fixture(name)
    rho = args.rho if args.rho is not None else {
        "threshold_equal": 0.75, "custom_rho": 0.9,
        "near_threshold": math.nextafter(0.75, 1.0), "area_weighting": 0.5,
    }.get(name, 0.8)
    maximum = args.max_depth if args.max_depth is not None else {
        "max_depth_rejection": 2, "zero_depth": 0, "near_threshold": 2,
        "area_weighting": 1,
    }.get(name, 4)
    q, r = run_pair(args.party_executable, region, root, data, rho, maximum, args.initial_level)
    accepted, reason, depth, rounds = oracle(region, root, rho, maximum)
    assert (q["accepted"], q["reason"], q["depth"]) == (accepted, reason, depth), (name, q, reason)
    assert r["accepted"] is None and r["reason"] == "not_revealed" and r["data_hex"] is None
    assert q["data_hex"] == (data.hex() if accepted else None)
    if accepted:
        assert exact >= rho
    assert q["depth"] == r["depth"]
    assert all(key not in q and key not in r for key in (
        "lower", "upper", "matches", "counts", "weights", "reference_coverage", "p_cell_id"))
    for round_depth, cells, lower, upper in rounds:
        assert lower <= exact <= upper
        row = {
            "scenario": name, "report_view": "external_fixture_oracle",
            "geometry": "synthetic_geometry", "crypto": "real_semi_honest",
            "rho_req": rho, "d_max": maximum, "L0": args.initial_level,
            "fixture_seed": args.seed, "crypto_rng": "os_entropy",
            "accepted": int(accepted), "reason": reason, "final_depth": depth,
            "round_depth": round_depth, "cells": cells, "oracle_lower": lower,
            "oracle_upper": upper, "reference_coverage": exact, "bounds_contain_reference": 1,
            "data_present": int(q["data_hex"] is not None),
            "q_geometry_ms": q["geometry_ms"], "r_geometry_ms": r["geometry_ms"],
            "q_phase1_ms": q["phase1_ms"], "r_phase1_ms": r["phase1_ms"],
            "q_phase2_ms": q["phase2_ms"], "r_phase2_ms": r["phase2_ms"],
            "q_phase3_ms": q["phase3_ms"], "r_phase3_ms": r["phase3_ms"],
            "q_total_ms": q["total_ms"], "r_total_ms": r["total_ms"],
            "q_bytes_sent": q["bytes_sent"], "r_bytes_sent": r["bytes_sent"],
            "actual_application_bytes": q["bytes_sent"] + r["bytes_sent"],
            "q_peak_memory_bytes": q["peak_rss_bytes"],
            "r_peak_memory_bytes": r["peak_rss_bytes"],
            "peak_memory_bytes": max(q["peak_rss_bytes"], r["peak_rss_bytes"]),
            "peak_memory_scope": "party_process_invocation",
            "estimated_communication_bytes": "not_measured",
            "adaptive_stopping_leakage": "phase_and_stop_round_to_R",
        }
        if not csv_output:
            writer = csv.DictWriter(sys.stdout, fieldnames=row.keys())
            writer.writeheader()
            csv_output.append(writer)
        csv_output[0].writerow(row)


def main():
    parser = argparse.ArgumentParser(description="Two-process real-crypto PriSM-S2 experiment; synthetic geometry")
    parser.add_argument("--party-executable", type=Path, required=True)
    parser.add_argument("--scenario", default="all")
    parser.add_argument("--rho", type=float)
    parser.add_argument("--max-depth", type=int)
    parser.add_argument("--initial-level", type=int, default=10)
    parser.add_argument("--seed", type=int, default=1, help="fixture metadata only; cryptographic entropy is never seeded")
    parser.add_argument("--test")
    args = parser.parse_args()
    if args.rho is not None and (not math.isfinite(args.rho) or not 0 < args.rho <= 1):
        parser.error("rho must be finite and in (0,1]")
    if not 0 <= args.initial_level <= 30:
        parser.error("initial level must be in [0,30]")
    if args.max_depth is not None and not 0 <= args.max_depth <= min(25, 30 - args.initial_level):
        parser.error("invalid maximum depth")
    names = [args.test] if args.test else NAMES if args.scenario == "all" else [args.scenario]
    writer = []
    for name in names:
        execute(args, name, writer)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, RuntimeError, AssertionError, subprocess.TimeoutExpired) as error:
        print(f"experiment failed: {error}", file=sys.stderr)
        sys.exit(1)
