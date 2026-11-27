#!/usr/bin/env python3
"""Exercise ordinary content-hash policy changes and Godot reimport behavior.

Only unique projects below --output-dir are changed. Existing projects and caches
are never used. Logs and the JSON result are retained, including after failure.
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import traceback
import zlib
from pathlib import Path

FIXTURES = Path(__file__).resolve().parent
PAYLOAD = bytes((0, 1, 2, 0, 255, 128, 64, 0, 10, 13))
XXH128_PAYLOAD = "fecb0ee81b5443b23c61cc94e2784318"
PROJECT = """config_version=5

[application]
config/name="Content hash integration"

[rendering]
renderer/rendering_method="gl_compatibility"
renderer/rendering_method.mobile="gl_compatibility"
"""
SVG = '<svg xmlns="http://www.w3.org/2000/svg" width="8" height="8"><path fill="#3584e4" d="M0 0h8v8H0z"/></svg>\n'


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def set_content_policy(project, algorithm, legacy):
    """Edit only the disposable project's two normal Project Settings values."""
    algorithms = {"md5": 0, "sha256": 2, "xxh128": 3}
    require(algorithm in algorithms, f"Unsupported fixture algorithm: {algorithm}")
    path = project / "project.godot"
    lines = path.read_text(encoding="utf-8").splitlines()
    header = "[filesystem]"
    if header not in lines:
        lines.extend(("", header))
    start = lines.index(header)
    end = next((index for index in range(start + 1, len(lines)) if lines[index].startswith("[")), len(lines))
    settings = {
        "content_hashing/algorithm": str(algorithms[algorithm]),
        "content_hashing/generate_legacy_md5": str(bool(legacy)).lower(),
    }
    for key, value in settings.items():
        existing = next((index for index in range(start + 1, end) if lines[index].startswith(key + "=")), None)
        if existing is None:
            lines.insert(end, f"{key}={value}")
            end += 1
        else:
            lines[existing] = f"{key}={value}"
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def write_png(path):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    pixels = b"\0" + bytes((53, 132, 228, 255)) * 2
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(pixels * 2))
        + chunk(b"IEND", b"")
    )


def assignments(path):
    values = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        match = re.fullmatch(r'([a-z_][a-z0-9_]*)=(?:"([^"]*)"|(\d+))', line.strip())
        if match:
            values[match[1]] = match[2] if match[2] is not None else int(match[3])
    return values


def import_records(project):
    records = []
    for source in (project / "sample.png", project / "sample.svg"):
        import_file = source.with_name(source.name + ".import")
        require(import_file.is_file(), f"Missing import metadata: {import_file}")
        metadata = import_file.read_text(encoding="utf-8")
        uid = re.search(r'^uid="([^"]+)"$', metadata, re.MULTILINE)
        require(uid is not None, f"Missing resource UID: {import_file}")
        remaps = sorted(re.findall(r'^path(?:\.[^=]+)?="([^"]+)"$', metadata, re.MULTILINE))
        require(remaps, f"Missing resource remap: {import_file}")
        match = re.search(r"^dest_files=(?:PackedStringArray\((.*)\)|\[(.*)\])$", metadata, re.MULTILINE)
        require(match is not None, f"No destination list in {import_file}")
        destinations = re.findall(r'"(res://[^"\n]+)"', match[1] if match[1] is not None else match[2])
        require(bool(destinations), f"Empty imported destination list: {import_file}")
        local_destinations = [project / item.removeprefix("res://") for item in destinations]
        # Importer suffixes may differ by enabled texture format. The manifest
        # stem is the source filename plus the stable MD5 of its resource path.
        stem = source.name + "-" + hashlib.md5(("res://" + source.name).encode()).hexdigest()
        records.append({
            "source": source,
            "import": import_file,
            "destinations": local_destinations,
            "base": project / ".godot/imported" / stem,
            "uid": uid[1],
            "remaps": remaps,
        })
    return records


def snapshot_imports(records, include_sidecars=False):
    paths = {item for record in records for item in (record["source"], record["import"], *record["destinations"])}
    if include_sidecars:
        paths.update(
            path
            for record in records
            for extension in (".hash", ".md5")
            if (path := Path(str(record["base"]) + extension)).is_file()
        )
    return {
        str(path): {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(), "mtime_ns": path.stat().st_mtime_ns}
        for path in sorted(paths)
    }


def unchanged(records, expected, label, include_sidecars=False):
    actual = snapshot_imports(records, include_sidecars)
    differences = [name for name in expected if expected[name] != actual.get(name)]
    require(actual == expected, f"{label} rewrote asset/import bytes or timestamps: {differences}")


class Integration:
    def __init__(self, args):
        self.args = args
        args.output_dir.mkdir(parents=True, exist_ok=True)
        self.root = Path(tempfile.mkdtemp(prefix="content-hashing-", dir=args.output_dir))
        self.steps = []
        self.commands = []
        self.project = self.root / "existing-project"
        self.project.mkdir()
        (self.project / "project.godot").write_text(PROJECT, encoding="utf-8")
        write_png(self.project / "sample.png")
        (self.project / "sample.svg").write_text(SVG, encoding="utf-8")

    def command(self, label, engine, project, *arguments, failure=False):
        command = [str(engine), "--headless", "--path", str(project), *arguments]
        if "--import" in arguments and "--quit-after" not in arguments:
            # The unmodified baseline can race its background editor startup on
            # immediate exit. Give both editors the same bounded drain period.
            command.extend(("--quit-after", "120"))
        log = self.root / f"{len(self.commands) + 1:02d}-{label}.log"
        item = {"label": label, "argv": command, "log": str(log)}
        self.commands.append(item)
        try:
            completed = subprocess.run(
                command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=self.args.timeout, check=False
            )
        except subprocess.TimeoutExpired as error:
            log.write_bytes(error.stdout or b"")
            item["timeout"] = self.args.timeout
            raise AssertionError(f"{label} exceeded {self.args.timeout}s; see {log}") from error
        log.write_bytes(completed.stdout)
        item["exit_code"] = completed.returncode
        require(
            0 <= completed.returncode <= 255,
            f"{label}: process crashed with exit {completed.returncode}; see {log}",
        )
        require((completed.returncode != 0) == failure, f"{label}: unexpected exit {completed.returncode}; see {log}")
        return completed.stdout.decode("utf-8", errors="replace")

    def passed(self, name):
        self.steps.append({"name": name, "status": "passed"})
        print(f"PASS {name}", flush=True)

    def inspect(self, project, mode="inspect"):
        report = self.root / f"api-{len(self.commands) + 1:02d}.json"
        self.command(
            mode,
            self.args.engine,
            project,
            "--script",
            str(FIXTURES / "feature_api.gd"),
            "--",
            mode,
            str(report),
            str(self.root / "runtime-packs"),
        )
        require(report.is_file(), f"Feature API did not write {report}")
        result = json.loads(report.read_text(encoding="utf-8"))
        require(not result["failures"], f"Feature API failures: {result['failures']}")
        return result

    def verify_manifests(self, records, algorithm, legacy):
        size = 64 if algorithm == "sha256" else 32
        result = self.inspect(self.project)
        expected = {entry["source"]: entry for entry in result["manifests"]}
        for record in records:
            manifest = assignments(Path(str(record["base"]) + ".hash"))
            require(manifest.get("version") == 1, "Unexpected import fingerprint format")
            require(manifest.get("algorithm") == algorithm, f"Incorrect algorithm for {record['source']}")
            reference = expected[record["source"].name]
            for field in ("source_hash", "dest_hash", "import_hash"):
                value = manifest.get(field, "")
                require(re.fullmatch(f"[0-9a-f]{{{size}}}", value) is not None, f"Invalid {field}: {manifest}")
                require(value == reference[field], f"Fingerprint does not match actual {field} bytes")
            if algorithm in ("md5", "sha256"):
                for field, paths in (
                    ("source_hash", [record["source"]]),
                    ("import_hash", [record["import"]]),
                    ("dest_hash", record["destinations"]),
                ):
                    digest = hashlib.new(algorithm)
                    for path in paths:
                        digest.update(path.read_bytes())
                    require(digest.hexdigest() == manifest[field], f"Independent {algorithm} mismatch: {field}")
            md5_path = Path(str(record["base"]) + ".md5")
            require(
                md5_path.exists() == (legacy or algorithm == "md5"), f"Incorrect legacy manifest policy: {md5_path}"
            )
            if md5_path.exists():
                md5 = assignments(md5_path)
                require(
                    md5.get("source_md5") == hashlib.md5(record["source"].read_bytes()).hexdigest(),
                    "Invalid legacy source MD5",
                )
                combined = hashlib.md5()
                for path in record["destinations"]:
                    combined.update(path.read_bytes())
                require(md5.get("dest_md5") == combined.hexdigest(), "Invalid legacy destination MD5")

    def import_policy(self, label, algorithm, legacy):
        set_content_policy(self.project, algorithm, legacy)
        self.command(label, self.args.engine, self.project, "--editor", "--import")

    def resources(self, engine, label):
        output = self.root / f"resources-{len(self.commands) + 1:02d}.json"
        self.command(
            label,
            engine,
            self.project,
            "--script",
            str(FIXTURES / "resources.gd"),
            "--",
            str(output),
            "sample.png",
            "sample.svg",
        )
        data = json.loads(output.read_text(encoding="utf-8"))
        require(not data["failures"], f"Resource loading failed: {data['failures']}")
        return {item["source"]: item for item in data["resources"]}

    def verify_resources(self, expected, label):
        actual = self.resources(self.args.engine, label)
        require(actual == expected, f"{label} changed resource pixels, dimensions, UIDs or remaps")

    def verify_warm(self, records, label):
        before = snapshot_imports(records, include_sidecars=True)
        self.command(label, self.args.engine, self.project, "--editor", "--import")
        unchanged(import_records(self.project), before, label, include_sidecars=True)

    def verify_pack(self, item):
        data = Path(item["path"]).read_bytes()
        magic, version = struct.unpack_from("<II", data)
        require(magic == 0x43504447 and version == item["version"], "Incorrect PCK magic/version")
        flags, file_base, directory = struct.unpack_from("<IQQ", data, 20)
        require(flags == 2 and 104 <= file_base <= directory < len(data), "Invalid plain PCK header ranges")
        if version == 5:
            require(struct.unpack_from("<I", data, 72)[0] == item["format_id"], "Incorrect V5 algorithm ID")
        require(struct.unpack_from("<I", data, directory)[0] == 1, "Expected exactly one PCK member")
        position = directory + 4
        path_size = struct.unpack_from("<I", data, position)[0]
        position += 4
        require(path_size <= 1024 and position + path_size <= len(data), "Invalid PCK path size")
        name = data[position : position + path_size].rstrip(b"\0").decode("utf-8")
        require(name == item["member"].removeprefix("res://"), "Incorrect PCK member name")
        position += path_size
        offset, length = struct.unpack_from("<QQ", data, position)
        position += 16
        size = 32 if item["algorithm"] == "sha256" else 16
        digest = data[position : position + size].hex()
        position += size
        require(struct.unpack_from("<I", data, position)[0] == 0, "Unexpected PCK member flags")
        require(position + 4 == len(data), "Unexpected PCK directory tail")
        require(
            data[file_base + offset : file_base + offset + length] == PAYLOAD and length == len(PAYLOAD),
            "PCK payload changed",
        )
        expected = (
            XXH128_PAYLOAD if item["algorithm"] == "xxh128" else hashlib.new(item["algorithm"], PAYLOAD).hexdigest()
        )
        require(digest == expected, f"Incorrect independent PCK {item['algorithm']} digest")

    def run(self):
        self.command("baseline-import", self.args.baseline, self.project, "--editor", "--import")
        records = import_records(self.project)
        original = snapshot_imports(records)
        original_resources = self.resources(self.args.baseline, "baseline-resource-load")
        for record in records:
            require(Path(str(record["base"]) + ".md5").is_file(), "Baseline did not create an MD5 manifest")
            require(not Path(str(record["base"]) + ".hash").exists(), "Baseline unexpectedly supports the new manifest")
        self.passed("Unmodified editor creates genuine legacy PNG/SVG import fixtures")

        self.import_policy("ordinary-import-xxh128-legacy", "xxh128", True)
        records = import_records(self.project)
        self.verify_manifests(records, "xxh128", True)
        self.verify_resources(original_resources, "xxh128-resource-load")
        self.verify_warm(records, "xxh128-warm-import")
        self.passed(
            "Normal policy change reimports valid XXH128 assets with stable pixels, UIDs and remaps; warm scan is stable"
        )

        self.command("baseline-reopen", self.args.baseline, self.project, "--editor", "--import")
        require(
            self.resources(self.args.baseline, "baseline-compatible-resource-load") == original_resources,
            "Unmodified editor could not load equivalent resources with compatibility MD5 enabled",
        )
        self.passed(
            "Unmodified editor loads compatible resources with correct pixels, UIDs and remaps; reimport is allowed"
        )

        for label, algorithm, legacy in (
            ("restore-feature-policy", "xxh128", True),
            ("disable-legacy", "xxh128", False),
            ("enable-legacy", "xxh128", True),
            ("switch-sha256", "sha256", False),
            ("switch-back-xxh128", "xxh128", True),
        ):
            self.import_policy(label, algorithm, legacy)
            records = import_records(self.project)
            self.verify_manifests(records, algorithm, legacy)
            self.verify_resources(original_resources, label + "-resource-load")
            self.verify_warm(records, label + "-warm-import")
        self.passed(
            "Ordinary imports apply SHA256/XXH128 and MD5 compatibility choices; resources remain valid and warm scans are stable"
        )

        source = self.project / "sample.svg"
        previous_source_time = source.stat().st_mtime_ns
        source.write_text(SVG.replace("#3584e4", "#e43584"), encoding="utf-8")
        # Godot's normal source observations use whole-second modification time.
        # Give this test-owned edit a distinct timestamp without a blocking wait.
        os.utime(
            source, ns=(source.stat().st_atime_ns, max(source.stat().st_mtime_ns, previous_source_time + 2_000_000_000))
        )
        self.command("ordinary-source-edit-import", self.args.engine, self.project, "--editor", "--import")
        records = import_records(self.project)
        self.verify_manifests(records, "xxh128", True)
        updated_resources = self.resources(self.args.engine, "updated-source-resource-load")
        require(updated_resources["sample.png"] == original_resources["sample.png"], "Unchanged PNG resource changed")
        require(
            updated_resources["sample.svg"]["uid"] == original_resources["sample.svg"]["uid"]
            and updated_resources["sample.svg"]["remaps"] == original_resources["sample.svg"]["remaps"],
            "A normal source edit changed its UID or remap",
        )
        require(
            updated_resources["sample.svg"]["pixel_sha256"] != original_resources["sample.svg"]["pixel_sha256"],
            "Changed SVG pixels were not reflected in the loaded resource",
        )
        require(
            any(
                hashlib.sha256(path.read_bytes()).hexdigest() != original[str(path)]["sha256"]
                for path in records[1]["destinations"]
            ),
            "Changed source was accepted without updating imported content",
        )
        self.passed("A normal source edit triggers dirty reimport with updated pixels and stable resource identity")

        missing = records[0]["destinations"][0]
        missing.unlink()
        self.command("ordinary-missing-output-import", self.args.engine, self.project, "--editor", "--import")
        require(missing.is_file(), "Missing imported output was not rebuilt")
        records = import_records(self.project)
        self.verify_manifests(records, "xxh128", True)
        self.verify_resources(updated_resources, "recovered-output-resource-load")
        self.verify_warm(records, "recovered-output-warm-import")
        self.passed("Normal missing-output reimport restores functional resources and subsequent warm scan is stable")

        fresh = self.root / "new-project"
        fresh.mkdir()
        (fresh / "project.godot").write_bytes(b"")
        self.command("new-project-defaults", self.args.engine, fresh, "--editor", "--import")
        settings = self.inspect(fresh)["settings"]
        require(
            settings == {"content": 3, "legacy_md5": False, "shader": 3}, f"Incorrect new-project defaults: {settings}"
        )
        self.passed("Actually empty new project persists XXH128 content/shader defaults with legacy MD5 disabled")

        for value in ("md5", "invalid"):
            self.command(
                "invalid-shader-cli",
                self.args.engine,
                self.project,
                "--editor",
                "--import",
                "--shader-cache-hash",
                value,
                failure=True,
            )
        self.passed("Invalid shader CLI algorithm choices fail with nonzero exit")

        api = self.inspect(self.project, "benchmark" if self.args.benchmark else "api")
        self.passed("GDScript canonical vectors, streaming, UTF-8, file/buffer parity and missing-file behavior")
        require(len(api["procedural_resources"]) == 2, "Expected binary and text procedural resource round trips")
        for resource in api["procedural_resources"]:
            saved = Path(resource["path"]).read_bytes()
            require(
                resource["hashes"]["0"] == hashlib.md5(saved).hexdigest(), "Procedural resource MD5 differs from Python"
            )
            require(
                resource["hashes"]["2"] == hashlib.sha256(saved).hexdigest(),
                "Procedural resource SHA256 differs from Python",
            )
        self.passed("Runtime ResourceSaver image .res/.tres round trips retain pixels and file/buffer hashes")
        if self.args.benchmark:
            benchmark_path = self.root / "benchmark.json"
            benchmark_path.write_text(json.dumps(api["benchmarks"], indent=2) + "\n", encoding="utf-8")
            self.steps.append({
                "name": "Warm hashing performance samples",
                "status": "measured",
                "report": str(benchmark_path),
            })
        for item in api["packs"]:
            self.verify_pack(item)
        self.passed(
            "Runtime default V4 and explicit XXH128/SHA256 V5 packs mount and match independent directory goldens"
        )
        legacy = next(item for item in api["packs"] if item["version"] == 4)
        self.command(
            "baseline-load-v4",
            self.args.baseline,
            self.project,
            "--script",
            str(FIXTURES / "baseline_pack.gd"),
            "--",
            legacy["path"],
            legacy["member"],
            PAYLOAD.hex(),
        )
        self.passed("Unmodified runtime loads feature-created default V4 PCK")

        mono = self.root / "mono-fixture"
        shutil.copytree(FIXTURES / "mono", mono)
        template = mono / "ContentHashSmoke.csproj.in"
        (mono / "ContentHashSmoke.csproj").write_text(
            template.read_text(encoding="utf-8").replace("@GODOT_SDK_VERSION@", self.args.godot_sdk_version),
            encoding="utf-8",
        )
        template.unlink()
        self.steps.append({
            "name": "C# generated API smoke",
            "status": "not_run",
            "reason": "Run the emitted fixture with matching rebuilt Mono editor and GodotSharp packages",
            "fixture": str(mono),
        })

    def report(self, status, error=None):
        result = {
            "status": status,
            "engine": str(self.args.engine),
            "baseline": str(self.args.baseline),
            "workspace": str(self.root),
            "steps": self.steps,
            "commands": self.commands,
        }
        if error is not None:
            result["error"] = error
        path = self.root / "report.json"
        path.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(f"Report: {path}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True, type=Path, help="Feature editor with the content hashing changes")
    parser.add_argument(
        "--baseline", required=True, type=Path, help="Unmodified editor built from the same starting commit"
    )
    parser.add_argument(
        "--output-dir", required=True, type=Path, help="Parent for a new unique disposable project workspace"
    )
    parser.add_argument("--timeout", type=int, default=180, help="Per-process timeout in seconds")
    parser.add_argument(
        "--benchmark", action="store_true", help="Record warm memory/file timings without performance assertions"
    )
    parser.add_argument(
        "--godot-sdk-version",
        default="4.8.0-beta",
        help="Matching rebuilt SDK package version for the emitted Mono fixture",
    )
    args = parser.parse_args()
    args.engine, args.baseline, args.output_dir = (
        args.engine.resolve(),
        args.baseline.resolve(),
        args.output_dir.resolve(),
    )
    for executable in (args.engine, args.baseline):
        if not executable.is_file():
            parser.error(f"Editor does not exist: {executable}")
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    integration = Integration(args)
    try:
        integration.run()
    except Exception as error:
        integration.report("failed", str(error))
        traceback.print_exc()
        return 1
    integration.report("passed_native_integration")
    return 0


if __name__ == "__main__":
    sys.exit(main())
