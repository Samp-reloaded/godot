#!/usr/bin/env python3
"""Benchmark native content hashes over generated PNG/GLB assets, without speed gates.

Uses only Python's standard library. Each run creates an isolated child below
--output-dir and retains fixtures, raw samples, commands, logs and MR-ready tables.
"""

from __future__ import annotations

import argparse
import csv
import datetime
import hashlib
import json
import math
import os
import platform
import struct
import subprocess
import sys
import tempfile
import time
import traceback
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SCRIPT = Path(__file__).with_suffix(".gd")
SIZES = (
    ("5KiB", 5 * 1024),
    ("50KiB", 50 * 1024),
    ("100KiB", 100 * 1024),
    ("1MiB", 1024 * 1024),
    ("10MiB", 10 * 1024 * 1024),
)
ALGORITHMS = ("md5", "sha256", "xxh128")
PROJECT = 'config_version=5\n\n[application]\nconfig/name="Content hash asset benchmark"\n'


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def sha256_file(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while block := stream.read(1024 * 1024):
            digest.update(block)
    return digest.hexdigest()


def png_chunk(kind, payload):
    return struct.pack(">I", len(payload)) + kind + payload + struct.pack(">I", zlib.crc32(kind + payload))


def stored_zlib(raw):
    """Emit deterministic DEFLATE stored blocks, making image bytes dominate file size."""
    result = bytearray(b"\x78\x01")
    for offset in range(0, len(raw), 65535):
        block = raw[offset : offset + 65535]
        final = offset + len(block) == len(raw)
        result.extend(struct.pack("<BHH", int(final), len(block), len(block) ^ 0xFFFF))
        result.extend(block)
    result.extend(struct.pack(">I", zlib.adler32(raw)))
    return bytes(result)


def png_size(width, height):
    raw_size = height * (width * 4 + 1)
    return 63 + raw_size + 5 * math.ceil(raw_size / 65535)


def make_png(path, target):
    side = math.sqrt(target / 4)
    candidates = []
    for width in range(max(2, int(side / 1.5)), int(side * 1.5) + 1):
        height = max(1, (target - 80) // (width * 4 + 1))
        while height and png_size(width, height) > target - 12:
            height -= 1
        if height:
            gap = target - png_size(width, height)
            candidates.append((gap, abs(math.log(width / height)), width, height))
    _, _, width, height = min(candidates)
    pixels = hashlib.shake_256(f"godot-hash-png-v1:{target}".encode()).digest(width * height * 4)
    raw = bytearray()
    for row in range(height):
        raw.append(0)
        raw.extend(pixels[row * width * 4 : (row + 1) * width * 4])
    image = bytearray(b"\x89PNG\r\n\x1a\n")
    image.extend(png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)))
    image.extend(png_chunk(b"IDAT", stored_zlib(raw)))
    image.extend(png_chunk(b"IEND", b""))
    require(len(image) == png_size(width, height), "PNG size formula differs from encoded PNG")
    padding = target - len(image) - 12
    require(padding >= 0, "PNG ancillary padding would be negative")
    image[-12:-12] = png_chunk(b"raNd", hashlib.shake_256(b"godot-hash-png-padding-v1").digest(padding))
    require(len(image) == target, "PNG target size mismatch")
    path.write_bytes(image)
    validate_png(image, pixels, width, height)
    return {
        "width": width,
        "height": height,
        "pixel_bytes": len(pixels),
        "pixel_sha256": hashlib.sha256(pixels).hexdigest(),
        "padding_bytes": padding,
        "payload_bytes": len(pixels),
        "payload_ratio": len(pixels) / target,
        "description": "Procedural RGBA8 texture, stored DEFLATE blocks, small ancillary alignment chunk",
    }


def validate_png(data, pixels, width, height):
    require(data[:8] == b"\x89PNG\r\n\x1a\n", "Invalid PNG signature")
    offset, compressed = 8, bytearray()
    while offset < len(data):
        size = struct.unpack_from(">I", data, offset)[0]
        kind = data[offset + 4 : offset + 8]
        payload = data[offset + 8 : offset + 8 + size]
        checksum = struct.unpack_from(">I", data, offset + 8 + size)[0]
        require(zlib.crc32(kind + payload) == checksum, "PNG chunk CRC mismatch")
        if kind == b"IDAT":
            compressed.extend(payload)
        offset += 12 + size
    require(offset == len(data), "PNG chunk ranges exceed file")
    decoded = zlib.decompress(compressed)
    expected = b"".join(b"\0" + pixels[y * width * 4 : (y + 1) * width * 4] for y in range(height))
    require(decoded == expected, "PNG pixel round trip failed")


def glb_layout(binary_size):
    vertices = max(9, binary_size // 56)
    while vertices >= 9 and (binary_size - 32 * vertices) % 12:
        vertices -= 1
    triangles = (binary_size - 32 * vertices) // 12
    require(vertices >= 9 and triangles > 0, "Cannot fit grid mesh into GLB")
    indices_offset = 32 * vertices
    document = {
        "asset": {"version": "2.0", "generator": "Godot native hashing benchmark v1"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": "Grid"}],
        "meshes": [
            {"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "mode": 4}]}
        ],
        "buffers": [{"byteLength": binary_size}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": 0, "byteLength": vertices * 12, "target": 34962},
            {"buffer": 0, "byteOffset": vertices * 12, "byteLength": vertices * 12, "target": 34962},
            {"buffer": 0, "byteOffset": vertices * 24, "byteLength": vertices * 8, "target": 34962},
            {"buffer": 0, "byteOffset": indices_offset, "byteLength": triangles * 12, "target": 34963},
        ],
        "accessors": [
            {
                "bufferView": 0,
                "componentType": 5126,
                "count": vertices,
                "type": "VEC3",
                "min": [-1, -1, 0],
                "max": [1, 1, 0],
            },
            {"bufferView": 1, "componentType": 5126, "count": vertices, "type": "VEC3"},
            {"bufferView": 2, "componentType": 5126, "count": vertices, "type": "VEC2"},
            {"bufferView": 3, "componentType": 5125, "count": triangles * 3, "type": "SCALAR"},
        ],
    }
    encoded = json.dumps(document, separators=(",", ":"), sort_keys=True).encode()
    padding = (-len(encoded)) % 4
    return document, encoded + b" " * padding, vertices, triangles, padding


def make_glb(path, target):
    binary_size = (target - 1200) // 4 * 4
    seen = set()
    while binary_size not in seen:
        seen.add(binary_size)
        document, encoded, vertices, triangles, padding = glb_layout(binary_size)
        candidate = target - 28 - len(encoded)
        if candidate == binary_size:
            break
        binary_size = candidate
    else:
        raise AssertionError("GLB exact-size layout did not converge")
    width = math.isqrt(vertices)
    height = math.ceil(vertices / width)
    full_rows = vertices // width
    cells = (width - 1) * (full_rows - 1)
    require(cells > 0, "GLB mesh requires at least one complete grid cell")
    binary = bytearray(binary_size)
    for index in range(vertices):
        u, v = (index % width) / (width - 1), (index // width) / (height - 1)
        struct.pack_into("<3f", binary, index * 12, u * 2 - 1, v * 2 - 1, 0)
        struct.pack_into("<3f", binary, vertices * 12 + index * 12, 0, 0, 1)
        struct.pack_into("<2f", binary, vertices * 24 + index * 8, u, v)
    for triangle in range(triangles):
        cell = (triangle // 2) % cells
        origin = (cell // (width - 1)) * width + cell % (width - 1)
        face = (
            (origin, origin + 1, origin + width)
            if triangle % 2 == 0
            else (origin + 1, origin + width + 1, origin + width)
        )
        struct.pack_into("<3I", binary, vertices * 32 + triangle * 12, *face)
    data = (
        struct.pack("<III", 0x46546C67, 2, target)
        + struct.pack("<II", len(encoded), 0x4E4F534A)
        + encoded
        + struct.pack("<II", len(binary), 0x004E4942)
        + binary
    )
    require(len(data) == target, "GLB target size mismatch")
    path.write_bytes(data)
    validate_glb(data, document, vertices, triangles)
    return {
        "vertex_count": vertices,
        "triangle_count": triangles,
        "binary_bytes": binary_size,
        "padding_bytes": padding,
        "payload_bytes": binary_size,
        "payload_ratio": binary_size / target,
        "description": "Procedural indexed grid mesh with position, normal, UV and uint32 triangle index buffers",
    }


def validate_glb(data, expected_document, vertices, triangles):
    require(struct.unpack_from("<III", data) == (0x46546C67, 2, len(data)), "Invalid GLB header")
    json_size, json_type = struct.unpack_from("<II", data, 12)
    require(json_type == 0x4E4F534A and json_size % 4 == 0, "Invalid GLB JSON chunk")
    document = json.loads(data[20 : 20 + json_size])
    require(document == expected_document, "GLB JSON round trip failed")
    binary_size, binary_type = struct.unpack_from("<II", data, 20 + json_size)
    require(binary_type == 0x004E4942, "Invalid GLB BIN chunk")
    binary = memoryview(data)[28 + json_size :]
    require(binary_size == len(binary) == document["buffers"][0]["byteLength"], "Invalid GLB BIN length")
    indices_offset = vertices * 32
    require(indices_offset + triangles * 12 == binary_size, "GLB BIN has unused padding")
    require(
        all(value < vertices for (value,) in struct.iter_unpack("<I", binary[indices_offset:])),
        "GLB index exceeds vertex count",
    )


def run_command(arguments, timeout=30, environment=None):
    flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
    return subprocess.run(
        arguments,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
        env=environment,
        creationflags=flags,
        check=False,
    )


def git_output(*arguments):
    result = run_command(["git", "-C", str(ROOT), *arguments])
    return result.stdout.strip() if result.returncode == 0 else "unavailable"


def system_metadata():
    cpu = platform.processor()
    if os.name == "nt":
        import winreg

        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DESCRIPTION\System\CentralProcessor\0") as key:
            cpu = winreg.QueryValueEx(key, "ProcessorNameString")[0].strip()
    metadata = {
        "os": platform.platform(),
        "machine": platform.machine(),
        "cpu": cpu,
        "logical_cpu_count": os.cpu_count(),
        "python": sys.version,
        "executable": sys.executable,
        "python_implementation": platform.python_implementation(),
        "environment": {
            name: os.environ[name] for name in ("PROCESSOR_IDENTIFIER", "NUMBER_OF_PROCESSORS") if name in os.environ
        },
        "affinity_or_power_changes": False,
    }
    if hasattr(os, "sched_getaffinity"):
        metadata["process_cpu_affinity"] = sorted(os.sched_getaffinity(0))
    if os.name == "nt":
        power = run_command(["powercfg", "/getactivescheme"])
        metadata["active_power_scheme"] = power.stdout.strip()
    return metadata


def generate_fixtures(workspace):
    project = workspace / "project"
    assets = project / "assets"
    assets.mkdir(parents=True)
    (project / "project.godot").write_text(PROJECT, encoding="utf-8")
    samples = []
    for size_name, target in SIZES:
        for kind, generator in (("png", make_png), ("glb", make_glb)):
            sample_id = f"{kind}_{size_name}"
            path = assets / f"{sample_id}.{kind}"
            detail = generator(path, target)
            data = path.read_bytes()
            samples.append({
                "id": sample_id,
                "kind": kind,
                "size_label": size_name,
                "target_bytes": target,
                "actual_bytes": len(data),
                "path": str(path.resolve()),
                "md5": hashlib.md5(data).hexdigest(),
                "sha256": hashlib.sha256(data).hexdigest(),
                **detail,
            })
    return project, samples


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def verify_engine_results(results, config):
    require(results.get("schema_version") == 1, "Unknown native benchmark result schema")
    require(results.get("correctness", {}).get("passed") is True, "Native correctness checks failed")
    cases = results.get("cases", [])
    samples = {sample["id"]: sample for sample in config["samples"]}
    validated = results.get("fixture_validation", [])
    require(len(validated) == len(samples), "Native asset loaders did not validate every fixture")
    require({entry["sample_id"] for entry in validated} == set(samples), "Native fixture identifiers differ")
    require(all(entry["passed"] for entry in validated), "Native PNG/GLB loader validation failed")
    observed = set()
    for case in cases:
        sample = samples[case["sample_id"]]
        variant = case.get("variant", "single")
        key = (case["sample_id"], case["mode"], case["algorithm"], variant)
        require(key not in observed, f"Repeated benchmark case: {key}")
        observed.add(key)
        require(case["bytes"] == sample["actual_bytes"], f"Incorrect byte count for {key}")
        require(len(case["samples_ns_per_op"]) == config["samples_per_case"], f"Missing samples for {key}")
        require(case["median_ns"] > 0, f"Nonpositive elapsed time for {key}")
        if case["algorithm"] in ("md5", "sha256"):
            require(case["digest"] == sample[case["algorithm"]], f"Independent Python digest mismatch: {key}")
        if variant == "separate_md5_calls":
            require(case["legacy_md5_digest"] == sample["md5"], f"Independent legacy MD5 mismatch: {key}")
    expected = {
        (sample_id, mode, algorithm, "single")
        for sample_id in samples
        for mode in ("buffer", "warm_file")
        for algorithm in ALGORITHMS
    }
    if config["include_dual_md5"]:
        expected |= {
            (sample_id, mode, algorithm, "separate_md5_calls")
            for sample_id in samples
            for mode in ("buffer", "warm_file")
            for algorithm in ("sha256", "xxh128")
        }
    require(observed == expected, f"Native benchmark missing/unexpected cases: {observed ^ expected}")


def write_csv(path, cases):
    columns = (
        "sample_id",
        "kind",
        "mode",
        "variant",
        "algorithm",
        "bytes",
        "iterations_per_sample",
        "median_ns",
        "p10_ns",
        "p90_ns",
        "min_ns",
        "max_ns",
        "throughput_mib_s",
        "digest",
    )
    with path.open("w", encoding="utf-8", newline="") as stream:
        writer = csv.DictWriter(stream, fieldnames=columns, extrasaction="ignore")
        writer.writeheader()
        for case in cases:
            writer.writerow({"variant": "single", **case})


def write_markdown(path, report):
    metadata, config, results = report["metadata"], report["config"], report["results"]
    version = results["engine_version"]
    lines = [
        "# Native content-hash asset benchmark",
        "",
        f"CPU: {metadata['system']['cpu']}; OS: {metadata['system']['os']}.",
        f"Engine: `{version.get('string', version)}`; source commit: `{metadata['git_commit']}`.",
        f"Executable SHA-256: `{metadata['engine_sha256']}`.",
        f"Build: {metadata['build_description']}.",
        "",
        f"Each case: {config['samples_per_case']} timed blocks, adaptive iterations targeting "
        f"{config['target_sample_ms']} ms/block after {config['warmup_ms']} ms warm-up. "
        "Values are median microseconds per complete public API call; brackets contain p10–p90.",
        "File runs use warmed OS/filesystem caches; these are not cold-I/O or editor-startup measurements. "
        "Buffer calls return native digest bytes; file calls include the public API's hexadecimal result. "
        "No affinity, power settings or speed pass/fail thresholds were changed.",
        "",
        "| Asset | Size | Bytes | Pixel/mesh payload | Padding |",
        "|---|---:|---:|---:|---:|",
    ]
    for sample in config["samples"]:
        lines.append(
            f"| {sample['kind'].upper()} | {sample['size_label']} | {sample['actual_bytes']} | "
            f"{sample['payload_ratio']:.2%} | {sample['padding_bytes']} B |"
        )
    lines += [
        "",
        "PNGs contain generated RGBA8 pixels in stored DEFLATE blocks, with only a small ancillary "
        "alignment chunk. GLBs contain actual grid vertices, normals, UVs and triangle indices; "
        "their BIN chunks contain no unused filler. JSON has at most three alignment spaces. "
        "All files exactly match the listed binary KiB/MiB sizes and are structurally checked in Python "
        "and loaded by Godot before timing.",
        "",
    ]
    lookup = {
        (case["sample_id"], case["mode"], case["algorithm"], case.get("variant", "single")): case
        for case in results["cases"]
    }
    for mode, label in (("buffer", "Memory buffers"), ("warm_file", "Warmed files")):
        lines += [
            f"## {label}",
            "",
            "| Asset | Size | MD5 µs [p10–p90] | SHA256 µs [p10–p90] | "
            "XXH128 µs [p10–p90] | XXH128 MiB/s | SHA256 / XXH128 |",
            "|---|---:|---:|---:|---:|---:|---:|",
        ]
        for sample in config["samples"]:
            cases = [lookup[sample["id"], mode, algorithm, "single"] for algorithm in ALGORITHMS]
            timings = [
                f"{case['median_ns'] / 1000:.3f} [{case['p10_ns'] / 1000:.3f}–{case['p90_ns'] / 1000:.3f}]"
                for case in cases
            ]
            ratio = cases[1]["median_ns"] / cases[2]["median_ns"]
            lines.append(
                f"| {sample['kind'].upper()} | {sample['size_label']} | "
                + " | ".join(timings)
                + f" | {cases[2]['throughput_mib_s']:.1f} | {ratio:.2f}× |"
            )
        lines.append("")
    if config["include_dual_md5"]:
        lines += [
            "## Optional compatibility calls",
            "",
            "These cases call the selected algorithm and MD5 separately. "
            "They do not measure the engine's fused single-read internal helper.",
            "",
            "| Asset | Size | API | SHA256 + MD5 µs | XXH128 + MD5 µs |",
            "|---|---:|---|---:|---:|",
        ]
        for sample in config["samples"]:
            for mode in ("buffer", "warm_file"):
                sha = lookup[sample["id"], mode, "sha256", "separate_md5_calls"]
                xxh = lookup[sample["id"], mode, "xxh128", "separate_md5_calls"]
                lines.append(
                    f"| {sample['kind'].upper()} | {sample['size_label']} | {mode} | "
                    f"{sha['median_ns'] / 1000:.3f} | {xxh['median_ns'] / 1000:.3f} |"
                )
        lines.append("")
    lines += [
        "Raw timed samples, iteration counts, input checksums, engine identity and the exact command "
        "are retained in `report.json`; flat results are in `results.csv`. "
        "MD5/SHA256 are checked independently with Python; XXH128 empty/ASCII vectors and file/buffer "
        "parity are checked by the native script. Performance is informational, without a speed gate.",
        "",
    ]
    path.write_text("\n".join(lines), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True, type=Path)
    parser.add_argument("--output-dir", required=True, type=Path)
    parser.add_argument("--build-description", default="Not supplied; executable identity is recorded below")
    parser.add_argument("--warmup-ms", type=int, default=100)
    parser.add_argument("--sample-ms", type=int, default=25)
    parser.add_argument("--samples", type=int, default=7)
    parser.add_argument("--max-iterations", type=int, default=100000)
    parser.add_argument("--timeout", type=int, default=600)
    parser.add_argument("--dual-md5", action="store_true")
    parser.add_argument("--prepare-only", action="store_true", help="Generate/check fixtures without launching Godot")
    args = parser.parse_args()
    require(args.engine.is_file(), f"Engine executable missing: {args.engine}")
    require(
        args.warmup_ms >= 0 and args.sample_ms > 0 and args.samples >= 3 and args.max_iterations > 0,
        "Invalid measurement parameters",
    )
    args.output_dir.mkdir(parents=True, exist_ok=True)
    workspace = Path(tempfile.mkdtemp(prefix="assets-", dir=args.output_dir)).resolve()
    report = {"status": "preparing", "workspace": str(workspace)}
    try:
        project, samples = generate_fixtures(workspace)
        config = {
            "samples": samples,
            "warmup_ms": args.warmup_ms,
            "target_sample_ms": args.sample_ms,
            "samples_per_case": args.samples,
            "max_iterations": args.max_iterations,
            "include_dual_md5": args.dual_md5,
        }
        engine = args.engine.resolve()
        command = [
            str(engine),
            "--headless",
            "--path",
            str(project),
            "--script",
            str(SCRIPT),
            "--",
            str(workspace / "config.json"),
            str(workspace / "native-results.json"),
        ]
        metadata = {
            "utc_started": datetime.datetime.now(datetime.timezone.utc).isoformat(),
            "system": system_metadata(),
            "git_commit": git_output("rev-parse", "HEAD"),
            "git_status": git_output("status", "--short"),
            "git_diff_sha256": hashlib.sha256(git_output("diff", "HEAD", "--binary").encode()).hexdigest(),
            "engine_path": str(engine),
            "engine_sha256": sha256_file(engine),
            "engine_size": engine.stat().st_size,
            "engine_mtime_ns": engine.stat().st_mtime_ns,
            "build_description": args.build_description,
            "runner_sha256": sha256_file(Path(__file__)),
            "native_script_sha256": sha256_file(SCRIPT),
            "command": command,
            "command_display": subprocess.list2cmdline(command),
            "python_argv": sys.argv,
            "fixture_generation": "Deterministic procedural data, no external assets or downloads",
        }
        report.update(metadata=metadata, config=config, status="prepared")
        write_json(workspace / "config.json", config)
        write_json(workspace / "report.json", report)
        if args.prepare_only:
            print(json.dumps({"status": "prepared", "workspace": str(workspace), "fixtures": len(samples)}))
            return 0
        environment = os.environ.copy()
        for name in ("APPDATA", "LOCALAPPDATA", "TEMP", "TMP"):
            directory = workspace / "environment" / name.lower()
            directory.mkdir(parents=True)
            environment[name] = str(directory)
        started = time.perf_counter()
        native = run_command(command, args.timeout, environment)
        (workspace / "engine.log").write_text(native.stdout + native.stderr, encoding="utf-8")
        report["wall_seconds"] = time.perf_counter() - started
        report["engine_exit_code"] = native.returncode
        require(native.returncode == 0, f"Native benchmark exited {native.returncode}; see engine.log")
        results = json.loads((workspace / "native-results.json").read_text(encoding="utf-8"))
        verify_engine_results(results, config)
        engine_commit = str(results["engine_version"].get("hash", ""))
        metadata["engine_commit"] = engine_commit
        require(
            len(engine_commit) >= 7 and metadata["git_commit"].startswith(engine_commit),
            f"Engine commit {engine_commit!r} differs from source commit {metadata['git_commit']!r}",
        )
        require(sha256_file(engine) == metadata["engine_sha256"], "Engine executable changed during measurement")
        report.update(status="passed", results=results)
        report["metadata"]["utc_finished"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        write_json(workspace / "report.json", report)
        write_csv(workspace / "results.csv", results["cases"])
        write_markdown(workspace / "results.md", report)
        print(json.dumps({"status": "passed", "workspace": str(workspace), "cases": len(results["cases"])}))
        return 0
    except Exception:
        report.update(status="failed", error=traceback.format_exc())
        write_json(workspace / "report.json", report)
        print(f"Benchmark failed; retained {workspace}\n{report['error']}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
