#!/usr/bin/env python3
"""Real S2 + two-process real crypto on the uploaded METR-LA CSV files."""

import argparse
from collections import Counter, defaultdict
import csv
from datetime import datetime
import hashlib
import json
import math
import os
import platform
from pathlib import Path
import socket
import statistics
import subprocess
import sys
import shlex
import threading
import time

SCALE = 1 << 52
QUERIES = {
    "west": [(34.055, -118.52), (34.060, -118.43), (34.100, -118.40),
             (34.130, -118.44), (34.180, -118.42), (34.200, -118.51)],
    "central": [(34.070, -118.39), (34.080, -118.30), (34.120, -118.27),
                (34.150, -118.32), (34.200, -118.29), (34.205, -118.39)],
    "east": [(34.050, -118.285), (34.045, -118.20), (34.090, -118.185),
             (34.140, -118.23), (34.180, -118.205), (34.170, -118.285)],
}

NETWORK_PROFILES = {
    "localhost": {"rtt_ms": 0.0, "bandwidth_mbps": None},
    "lan": {"rtt_ms": 0.0, "bandwidth_mbps": None},
    "wan20": {"rtt_ms": 20.0, "bandwidth_mbps": 100.0},
    "wan50": {"rtt_ms": 50.0, "bandwidth_mbps": 100.0},
    "wan100": {"rtt_ms": 100.0, "bandwidth_mbps": 100.0},
    "limited10": {"rtt_ms": 50.0, "bandwidth_mbps": 10.0},
}


def write_csv(path, rows, fieldnames=None):
    if not rows and fieldnames is None:
        return
    if fieldnames is None:
        fieldnames = list(rows[0])
    with path.open("w", newline="") as target:
        writer = csv.DictWriter(target, fieldnames=fieldnames)
        writer.writeheader()
        writer.writerows(rows)


def measure_tcp_rtt():
    """Measure one-byte TCP echo RTT inside the current network namespace."""
    ready = threading.Event()
    port_holder = []
    failure = []

    def serve():
        try:
            with socket.socket() as server:
                server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                server.bind(("127.0.0.1", 0))
                server.listen(1)
                port_holder.append(server.getsockname()[1])
                ready.set()
                with server.accept()[0] as peer:
                    peer.recv(1)
                    peer.sendall(b"x")
        except Exception as error:  # pragma: no cover - only used for environment errors
            failure.append(error)
            ready.set()

    thread = threading.Thread(target=serve, daemon=True)
    thread.start()
    if not ready.wait(5) or failure:
        raise RuntimeError(f"cannot start RTT probe: {failure}")
    with socket.create_connection(("127.0.0.1", port_holder[0]), timeout=5) as client:
        # Exclude TCP three-way handshake time: measure the application echo
        # RTT after the connection is established.
        start = time.perf_counter()
        client.sendall(b"x")
        if client.recv(1) != b"x":
            raise RuntimeError("RTT probe received an invalid echo")
    thread.join(timeout=5)
    return (time.perf_counter() - start) * 1000


def reexec_in_network_namespace(args):
    """Re-execute the complete experiment in an isolated user/network namespace."""
    if args.network_profile in {"localhost", "lan"} or args.network_inner:
        return
    profile = NETWORK_PROFILES[args.network_profile]
    # For this loopback setup, the qdisc adds one delay per request/response
    # exchange. Therefore RTT/2 produces approximately the configured echo RTT.
    delay = profile["rtt_ms"] / 2.0
    qdisc = f"tc qdisc replace dev lo root netem delay {delay:g}ms"
    if profile["bandwidth_mbps"] is not None:
        qdisc += f" rate {profile['bandwidth_mbps']:g}mbit"
    command = [sys.executable, str(Path(__file__).resolve()), *sys.argv[1:], "--network-inner"]
    shell = "set -eu; ip link set lo up; " + qdisc + "; exec " + shlex.join(command)
    os.environ["PRISM_NETWORK_NAMESPACE"] = args.network_profile
    # Do not request --mount-proc: some Ubuntu containers permit a user/network
    # namespace but deny a new proc mount. The experiment does not need one.
    os.execvp("unshare", ["unshare", "-Urn", "bash", "-c", shell])


def audit_dataset(locations_path, traffic_path, sample_count, output):
    with locations_path.open(newline="", encoding="utf-8-sig") as stream:
        sensors = list(csv.DictReader(stream))
    ids = [s["sensor_id"] for s in sensors]
    if len(set(ids)) != len(ids):
        raise ValueError("duplicate sensor ids in coordinates")
    for s in sensors:
        if not (-90 <= float(s["latitude"]) <= 90 and -180 <= float(s["longitude"]) <= 180):
            raise ValueError("invalid coordinates")
    chosen = []
    total = zeros = count = 0
    minimum, maximum = math.inf, -math.inf
    step_counts = Counter()
    previous = first = last = None
    with traffic_path.open(newline="", encoding="utf-8-sig") as stream:
        reader = csv.reader(stream)
        outer, header = next(reader), next(reader)
        if header[0] != "datetime" or len(header) != len(outer):
            raise ValueError("unexpected two-row METR-LA header")
        column_ids = header[1:]
        if len(set(column_ids)) != len(column_ids) or set(ids) != set(column_ids):
            raise ValueError("coordinate and traffic sensor IDs do not match exactly")
        columns = {sensor_id: column_ids.index(sensor_id) + 1 for sensor_id in ids}
        for row in reader:
            if len(row) != len(header):
                raise ValueError("traffic row width mismatch")
            timestamp = datetime.strptime(row[0], "%Y/%m/%d %H:%M")
            if first is None:
                first = row[0]
            last = row[0]
            if previous is not None:
                step_counts[str(int((timestamp - previous).total_seconds()))] += 1
            previous = timestamp
            values = [float(value) for value in row[1:]]
            if not all(math.isfinite(value) for value in values):
                raise ValueError("nonfinite traffic value")
            zeros += sum(x == 0 for x in values)
            minimum, maximum = min(minimum, min(values)), max(maximum, max(values))
            total += len(values)
            if count < sample_count:
                chosen.append(row)
            count += 1
    if len(chosen) != sample_count:
        raise ValueError("not enough timestamp rows")
    samples, payloads = [], {}
    for s in sensors:
        sensor_id = s["sensor_id"]
        values = [float(row[columns[sensor_id]]) for row in chosen]
        timestamps = [row[0] for row in chosen]
        payloads[sensor_id] = json.dumps({"sensor_id": sensor_id, "timestamps": timestamps,
                                       "traffic_values": values}, separators=(",", ":")).encode()
        for row, value in zip(chosen, values):
            samples.append({"sensor_id": sensor_id, "timestamp": row[0],
                            "raw_csv_value": row[columns[sensor_id]], "numeric_value": value})
    write_csv(output / "selected_traffic_samples.csv", samples)
    digest = lambda path: hashlib.sha256(path.read_bytes()).hexdigest()
    audit = {"sensors": len(sensors), "time_rows": count, "numeric_values": total,
             "first_timestamp": first, "last_timestamp": last, "interval_seconds_counts": dict(step_counts),
             "minimum": minimum, "maximum": maximum, "zero_values": zeros,
             "missing_values": 0, "units": "not_declared_by_csv", "zeros_policy": "preserve_without_imputation",
             "traffic_sha256": digest(traffic_path), "locations_sha256": digest(locations_path),
             "traffic_path": str(traffic_path.resolve()), "locations_path": str(locations_path.resolve()),
             "samples_per_payload": sample_count, "selected_first_timestamp": chosen[0][0],
             "selected_last_timestamp": chosen[-1][0], "timestamp_timezone": "not_declared_by_csv",
             "sensor_ids_in_same_order": ids == column_ids}
    return sensors, payloads, audit


def expected_result(rounds, threshold, maximum):
    first = rounds[0]
    if int(first["inside"]) == 1:
        return True, "complete_inside", 0
    if int(first["outside"]) == 1:
        return False, "complete_outside", 0
    for row in rounds[1:maximum + 1]:
        if int(row["raw_lower_units"]) >= threshold:
            return True, "lower_bound_reached", int(row["depth"])
        if int(row["raw_upper_units"]) < threshold:
            return False, "upper_bound_insufficient", int(row["depth"])
    return False, "max_depth_unresolved", maximum


def run_pair(party, q_input, r_input, rho, maximum, level, capacity, payload_capacity, *, mode=None):
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    common = [str(party), "--address", f"127.0.0.1:{port}", "--rho", repr(rho),
              "--max-depth", str(maximum), "--initial-level", str(level),
              "--root-count", str(capacity), "--payload-capacity", str(payload_capacity),
              "--prepared-geometry", "s2"]
    if mode is not None:
        common += ["--refinement-mode", mode]
    start = time.perf_counter()
    q = subprocess.Popen(common + ["--role", "querier", "--input", str(q_input)],
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    r = subprocess.Popen(common + ["--role", "responder", "--input", str(r_input)],
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        qo, qe = q.communicate(timeout=180)
        ro, re = r.communicate(timeout=20)
    finally:
        for process in (q, r):
            if process.poll() is None:
                process.kill()
                process.communicate()
    wall_ms = (time.perf_counter() - start) * 1000
    if q.returncode or r.returncode:
        raise RuntimeError(f"Q exit={q.returncode}: {qe}\nR exit={r.returncode}: {re}")
    q_result, r_result = json.loads(qo), json.loads(ro)
    if not (q_result["bytes_sent"] == r_result["bytes_received"] > 0 and
            r_result["bytes_sent"] == q_result["bytes_received"] > 0):
        raise RuntimeError("two-party communication counters disagree")
    return q_result, r_result, wall_ms


def summarize(rows, output):
    summaries = []
    for query in QUERIES:
        group = [row for row in rows if row["query_id"] == query]
        if not group:
            continue
        reasons = Counter(row["reason"] for row in group)
        latencies = sorted(float(row["q_total_ms"]) for row in group)
        summaries.append({
            "query_id": query, "runs": len(group), "unique_sensors": len({r["sensor_id"] for r in group}),
            "accepted_runs": sum(int(r["accepted"]) for r in group),
            "acceptance_rate": statistics.mean(int(r["accepted"]) for r in group),
            **{reason + "_runs": reasons[reason] for reason in ["complete_inside", "complete_outside",
               "lower_bound_reached", "upper_bound_insufficient", "max_depth_unresolved"]},
            "mean_depth": statistics.mean(int(r["depth"]) for r in group),
            "mean_q_ms": statistics.mean(latencies), "median_q_ms": statistics.median(latencies),
            "p95_q_ms": latencies[math.ceil(len(latencies) * 0.95) - 1],
            "mean_r_ms": statistics.mean(float(r["r_total_ms"]) for r in group),
            "mean_wall_ms": statistics.mean(float(r["wall_ms"]) for r in group),
            "mean_actual_bytes": statistics.mean(int(r["actual_application_bytes"]) for r in group),
            "total_actual_bytes": sum(int(r["actual_application_bytes"]) for r in group),
            "mean_peak_memory_bytes": statistics.mean(int(r["peak_memory_bytes"]) for r in group),
            "max_peak_memory_bytes": max(int(r["peak_memory_bytes"]) for r in group),
            "payload_mismatches": sum(not int(r["payload_verified"]) for r in group),
            "oracle_mismatches": sum(not int(r["decision_matches_oracle"]) for r in group),
        })
    write_csv(output / "summary.csv", summaries)
    groups = defaultdict(list)
    for row in rows:
        groups[(row["query_id"], row["reason"], row["depth"])].append(row)
    grouped = []
    for (query, reason, depth), group in sorted(groups.items()):
        grouped.append({"query_id": query, "reason": reason, "depth": depth, "runs": len(group),
                        "mean_q_ms": statistics.mean(float(r["q_total_ms"]) for r in group),
                        "mean_actual_bytes": statistics.mean(int(r["actual_application_bytes"]) for r in group)})
    write_csv(output / "summary_by_decision.csv", grouped)
    return summaries


def write_map(sensors, rows, output):
    colors = {"west": "#2563eb", "central": "#d97706", "east": "#059669"}
    def point(lat, lon):
        return 65 + (float(lon) + 118.55) / 0.39 * 920, 620 - (float(lat) - 34.03) / 0.21 * 560
    svg = ['<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 1050 720">',
           '<rect width="1050" height="720" fill="white"/>',
           '<text x="45" y="28" font-size="19">METR-LA sensor locations and fixed query polygons</text>']
    for query, vertices in QUERIES.items():
        points = ' '.join(f"{x:.2f},{y:.2f}" for x, y in (point(*vertex) for vertex in vertices))
        svg.append(f'<polygon points="{points}" fill="{colors[query]}" fill-opacity="0.08" '
                   f'stroke="{colors[query]}" stroke-width="2"><title>{query}</title></polygon>')
    for sensor in sensors:
        x, y = point(sensor["latitude"], sensor["longitude"])
        svg.append(f'<circle cx="{x:.2f}" cy="{y:.2f}" r="3" fill="#334155">'
                   f'<title>sensor {sensor["sensor_id"]}</title></circle>')
    svg += ['<text x="45" y="675" font-size="14">Longitude / latitude display; protocol geometry uses spherical S2 polygons.</text>',
            '<text x="45" y="698" font-size="14">Blue: west; orange: central; green: east. Hover over a point for sensor ID.</text>', '</svg>']
    (output / "sensor_query_map.svg").write_text('\n'.join(svg) + '\n')


def main():
    parser = argparse.ArgumentParser()
    project = Path(__file__).resolve().parents[1]
    parser.add_argument("--project", type=Path, default=project)
    parser.add_argument("--output", type=Path, default=project / "experiment_results" / "metr_la_s2")
    parser.add_argument("--repeats", type=int, default=3)
    parser.add_argument("--limit", type=int)
    parser.add_argument("--rho", type=float, default=0.8)
    parser.add_argument("--max-depth", type=int, default=4)
    parser.add_argument("--initial-level", type=int, default=12)
    parser.add_argument("--samples", type=int, default=24)
    parser.add_argument("--public-roots", type=int, default=128)
    parser.add_argument("--prepare-only", action="store_true")
    parser.add_argument("--resume", action="store_true")
    parser.add_argument("--network-profile", choices=sorted(NETWORK_PROFILES), default="localhost")
    parser.add_argument("--network-inner", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    reexec_in_network_namespace(args)
    if not (0 < args.rho <= 1 and math.isfinite(args.rho) and 0 <= args.max_depth <= 4 and
            0 <= args.initial_level <= 16 and args.repeats > 0 and args.samples > 0 and
            args.public_roots > 0 and (args.limit is None or args.limit > 0)):
        parser.error("invalid experiment parameters")
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    raw_path = output / "raw_runs.csv"
    old_config = None
    if raw_path.exists():
        if not args.resume:
            raise ValueError("results already exist; use --resume or a new --output directory")
        old_config = json.loads((output / "experiment_config.json").read_text())
    prepared = output / "prepared"
    prepared.mkdir(exist_ok=True)
    sensors, payloads, audit = audit_dataset(args.project / "graph_sensor_locations.csv",
                                           args.project / "metr-la.csv", args.samples, output)
    (output / "dataset_audit.json").write_text(json.dumps(audit, indent=2) + '\n')
    (prepared / "sensors.txt").write_text(''.join(f"{s['sensor_id']} {s['latitude']} {s['longitude']}\n" for s in sensors))
    vertices = [{"query_id": q, "vertex_index": i, "latitude": lat, "longitude": lon}
                for q, polygon in QUERIES.items() for i, (lat, lon) in enumerate(polygon)]
    write_csv(output / "query_vertices.csv", vertices)
    (prepared / "vertices.txt").write_text(''.join(f"{r['query_id']} {r['latitude']} {r['longitude']}\n" for r in vertices))
    start = time.perf_counter()
    result = subprocess.run([str(args.project / "build/prism_s2_geography"), str(prepared / "sensors.txt"),
                             str(prepared / "vertices.txt"), str(prepared), str(args.initial_level), str(args.max_depth)],
                            check=True, text=True, capture_output=True)
    geometry_metadata = json.loads(result.stdout)
    geometry_wall_ms = (time.perf_counter() - start) * 1000
    if geometry_metadata["minimum_public_roots"] > args.public_roots:
        raise ValueError("fixed public root capacity too small; explicitly increase --public-roots")
    payload_capacity = max(2048, 1 << (max(len(p) for p in payloads.values()) - 1).bit_length())
    for s in sensors:
        r_geom = prepared / (s["sensor_id"] + ".rgeom")
        (prepared / (s["sensor_id"] + ".rprivate")).write_text(payloads[s["sensor_id"]].hex() + '\n' + r_geom.read_text())
    with (prepared / "geometry_oracle.csv").open(newline='') as source:
        oracle_rows = list(csv.DictReader(source))
    oracle = defaultdict(list)
    for row in oracle_rows:
        oracle[(row["query_id"], row["sensor_id"])].append(row)
    config = {"mode": "S2_geometry/real_semi_honest_crypto", "rho_req": args.rho,
              "max_depth": args.max_depth, "initial_level": args.initial_level, "repeats": args.repeats,
              "samples_per_payload": args.samples, "public_root_capacity": args.public_roots,
              "public_payload_capacity": payload_capacity, "query_vertices": vertices,
              "geometry_preprocessing_wall_ms": geometry_wall_ms, "geometry_metadata": geometry_metadata,
              "cell_area_error_sr": 2e-14, "fixed_point_scale": SCALE, "crypto_rng": "OS_entropy",
              "network": {"profile": args.network_profile,
                          "measured_rtt_ms": measure_tcp_rtt(),
                          "configured_rtt_ms": NETWORK_PROFILES[args.network_profile]["rtt_ms"],
                          "configured_bandwidth_mbps": NETWORK_PROFILES[args.network_profile]["bandwidth_mbps"],
                          "isolation": "user_network_namespace" if args.network_profile not in {"localhost", "lan"} else "host_namespace"},
              "build_type": "Debug", "limit": args.limit,
              "platform": platform.platform(), "python_version": platform.python_version(),
              "party_sha256": hashlib.sha256((args.project / "build/prism_s2_party").read_bytes()).hexdigest(),
              "geography_sha256": hashlib.sha256((args.project / "build/prism_s2_geography").read_bytes()).hexdigest(),
              "traffic_sha256": audit["traffic_sha256"], "locations_sha256": audit["locations_sha256"],
              "timing_scope": "party online includes crypto preprocessing; offline S2 separately measured"}
    if old_config is not None:
        for key, value in config.items():
            if key not in {"geometry_preprocessing_wall_ms", "geometry_metadata"} and old_config.get(key) != value:
                raise ValueError(f"resume configuration differs: {key}")
    (output / "experiment_config.json").write_text(json.dumps(config, indent=2) + '\n')
    print(f"Prepared {len(sensors)} sensors, {len(QUERIES)} S2 queries; max query roots="
          f"{geometry_metadata['minimum_public_roots']}; payload capacity={payload_capacity}", flush=True)
    if args.prepare_only:
        return
    rows = []
    if raw_path.exists():
        with raw_path.open(newline='') as source:
            rows = list(csv.DictReader(source))
    completed = {(r["query_id"], r["sensor_id"], int(r["repeat"])) for r in rows}
    selected = sensors[:args.limit] if args.limit is not None else sensors
    total_runs = len(selected) * len(QUERIES) * args.repeats
    threshold = math.ceil(math.ldexp(args.rho, 52))
    stream = None
    try:
        for query in QUERIES:
            for sensor in selected:
                sensor_id = sensor["sensor_id"]
                rounds = oracle[(query, sensor_id)]
                expected = expected_result(rounds, threshold, args.max_depth)
                for repeat in range(1, args.repeats + 1):
                    if (query, sensor_id, repeat) in completed:
                        continue
                    q, r, wall = run_pair(args.project / "build/prism_s2_party", prepared / (query + ".qgeom"),
                                         prepared / (sensor_id + ".rprivate"), args.rho, args.max_depth,
                                         args.initial_level, args.public_roots, payload_capacity)
                    actual = (q["accepted"], q["reason"], q["depth"])
                    if actual != expected:
                        raise RuntimeError(f"{query}/{sensor_id} differs from oracle: {actual} != {expected}")
                    payload_ok = q["data_hex"] == (payloads[sensor_id].hex() if q["accepted"] else None)
                    if not payload_ok or r["accepted"] is not None:
                        raise RuntimeError("OT payload or visibility violation")
                    final = rounds[q["depth"]]
                    if q["accepted"] and float(final["reference_coverage"]) + float(final["reference_error"]) < args.rho:
                        raise RuntimeError("accepted below independent reference interval")
                    row = {"query_id": query, "sensor_id": sensor_id, "repeat": repeat,
                           "geometry": "S2_0.10.0", "crypto": "real_semi_honest", "rho_req": args.rho,
                           "L0": args.initial_level, "d_max": args.max_depth,
                           "latitude": sensor["latitude"], "longitude": sensor["longitude"],
                           "accepted": int(q["accepted"]), "reason": q["reason"], "depth": q["depth"],
                           "oracle_lower": final["lower"], "oracle_upper": final["upper"],
                           "reference_coverage": final["reference_coverage"], "reference_error": final["reference_error"],
                           "payload_bytes": len(payloads[sensor_id]), "payload_capacity": payload_capacity,
                           "traffic_samples": args.samples, "payload_verified": int(payload_ok), "decision_matches_oracle": 1,
                           "q_total_ms": q["total_ms"], "r_total_ms": r["total_ms"], "wall_ms": wall,
                           **{f"{role}_{stage}_ms": party[stage + "_ms"] for role, party in [("q", q), ("r", r)]
                              for stage in ["geometry", "phase1", "phase2", "phase3"]},
                           "q_bytes_sent": q["bytes_sent"], "r_bytes_sent": r["bytes_sent"],
                           "actual_application_bytes": q["bytes_sent"] + r["bytes_sent"],
                           "q_peak_memory_bytes": q["peak_rss_bytes"],
                           "r_peak_memory_bytes": r["peak_rss_bytes"],
                           "peak_memory_bytes": max(q["peak_rss_bytes"], r["peak_rss_bytes"]),
                           "peak_memory_scope": "party_process_invocation",
                           "network_profile": args.network_profile,
                           "network_rtt_ms": config["network"]["measured_rtt_ms"],
                           "estimated_communication_bytes": "not_measured"}
                    if stream is None:
                        stream = raw_path.open('a', newline='')
                        writer = csv.DictWriter(stream, fieldnames=list(row))
                        if not rows:
                            writer.writeheader()
                    writer.writerow(row)
                    stream.flush()
                    rows.append(row)
                    if len(rows) % 25 == 0 or len(rows) == total_runs:
                        print(f"Completed {len(rows)}/{total_runs}; {query}/{sensor_id}; "
                              f"decision={q['reason']} depth={q['depth']}", flush=True)
    finally:
        if stream:
            stream.close()
    summaries = summarize(rows, output)
    write_map(sensors, rows, output)
    accepted_samples = []
    for query in QUERIES:
        accepted_ids = {r["sensor_id"] for r in rows if r["query_id"] == query and int(r["accepted"])}
        for sensor_id in sorted(accepted_ids):
            payload = json.loads(payloads[sensor_id])
            for timestamp, value in zip(payload["timestamps"], payload["traffic_values"]):
                accepted_samples.append({"query_id": query, "sensor_id": sensor_id,
                                         "timestamp": timestamp, "traffic_value": value})
    write_csv(output / "accepted_traffic_results.csv", accepted_samples,
              ["query_id", "sensor_id", "timestamp", "traffic_value"])
    print(json.dumps(summaries, indent=2), flush=True)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"dataset experiment failed: {error}", file=sys.stderr)
        sys.exit(1)
