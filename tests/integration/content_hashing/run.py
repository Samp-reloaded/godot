#!/usr/bin/env python3
"""Exercise content-hash migration against feature and unmodified Godot editors.

Only unique projects below --output-dir are changed. Existing projects and caches
are never used. Logs and the JSON result are retained, including after failure.
"""

import argparse
import ctypes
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
from contextlib import contextmanager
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
        })
    return records


def snapshot_imports(records):
    paths = {item for record in records for item in (record["source"], record["import"], *record["destinations"])}
    return {
        str(path): {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(), "mtime_ns": path.stat().st_mtime_ns}
        for path in sorted(paths)
    }


def unchanged(records, expected, label):
    actual = snapshot_imports(records)
    differences = [name for name in expected if expected[name] != actual.get(name)]
    require(actual == expected, f"{label} rewrote asset/import bytes or timestamps: {differences}")


@contextmanager
def prevent_replacement(path):
    """Deny replacement of one manifest on Windows without changing its bytes."""
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    create = kernel.CreateFileW
    create.argtypes = (
        ctypes.c_wchar_p,
        ctypes.c_uint32,
        ctypes.c_uint32,
        ctypes.c_void_p,
        ctypes.c_uint32,
        ctypes.c_uint32,
        ctypes.c_void_p,
    )
    create.restype = ctypes.c_void_p
    close = kernel.CloseHandle
    close.argtypes = (ctypes.c_void_p,)
    close.restype = ctypes.c_int
    handle = create(str(path), 0x80000000, 1, None, 3, 0x80, None)
    if handle == ctypes.c_void_p(-1).value:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        yield
    finally:
        close(handle)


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

    def migrate(self, label, algorithm, legacy, failure=False):
        return self.command(
            label,
            self.args.engine,
            self.project,
            "--editor",
            "--import",
            "--migrate-content-hashes",
            algorithm,
            "--legacy-content-md5",
            "enabled" if legacy else "disabled",
            failure=failure,
        )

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
        for record in records:
            require(Path(str(record["base"]) + ".md5").is_file(), "Baseline did not create an MD5 manifest")
            require(not Path(str(record["base"]) + ".hash").exists(), "Baseline unexpectedly supports the new manifest")
        self.passed("Unmodified editor creates genuine legacy PNG/SVG import fixtures")

        self.migrate("migrate-xxh128-legacy", "xxh128", True)
        self.verify_manifests(records, "xxh128", True)
        unchanged(records, original, "MD5 to XXH128 migration")
        self.passed("MD5 to XXH128 preserves all imported bytes, metadata and timestamps")

        self.command("baseline-reopen", self.args.baseline, self.project, "--editor", "--import")
        unchanged(records, original, "Opening with the unmodified editor")
        self.verify_manifests(records, "xxh128", True)
        self.passed("Unmodified editor reopens dual-hash project without reimporting assets")

        if os.name == "nt":
            locked = Path(str(records[0]["base"]) + ".hash")
            previous = locked.read_bytes()
            with prevent_replacement(locked):
                self.migrate("locked-primary-migration", "xxh128", False, failure=True)
                require(locked.read_bytes() == previous, "Failed publication changed the primary manifest")
                require(
                    Path(str(records[0]["base"]) + ".md5").is_file(),
                    "Legacy MD5 was removed before primary publication",
                )
            unchanged(records, original, "Failed fingerprint publication")
            self.passed("Failed primary publication returns nonzero and retains its legacy MD5")
        else:
            self.steps.append({
                "name": "Locked primary publication",
                "status": "skipped",
                "reason": "Requires Windows sharing semantics",
            })

        self.migrate("disable-legacy", "xxh128", False)
        self.verify_manifests(records, "xxh128", False)
        unchanged(records, original, "Disabling legacy hashes")
        self.passed("Disabling legacy hashing publishes valid primary fingerprints then removes MD5")

        self.migrate("enable-legacy", "xxh128", True)
        self.verify_manifests(records, "xxh128", True)
        unchanged(records, original, "Enabling legacy hashes")
        self.passed("Enabling legacy hashing regenerates MD5 without reimport")

        self.migrate("migrate-sha256", "sha256", False)
        self.verify_manifests(records, "sha256", False)
        unchanged(records, original, "XXH128 to SHA256 migration")
        self.migrate("migrate-back-xxh128", "xxh128", True)
        self.verify_manifests(records, "xxh128", True)
        unchanged(records, original, "SHA256 to XXH128 migration")
        self.passed("SHA256 and XXH128 fingerprints migrate in both directions without reimport")

        source = self.project / "sample.svg"
        stamp = source.stat()
        source.write_text(SVG.replace("#3584e4", "#e43584"), encoding="utf-8")
        os.utime(source, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
        self.migrate("timestamp-restored-source", "sha256", True)
        self.verify_manifests(records, "sha256", True)
        require(
            any(
                hashlib.sha256(path.read_bytes()).hexdigest() != original[str(path)]["sha256"]
                for path in records[1]["destinations"]
            ),
            "Changed source was accepted without updating imported content",
        )
        self.passed("Explicit migration detects source changes despite restored timestamps")

        missing = records[0]["destinations"][0]
        missing.unlink()
        self.migrate("missing-imported-output", "xxh128", True)
        require(missing.is_file(), "Missing imported output was not rebuilt")
        self.verify_manifests(records, "xxh128", True)
        self.passed("Migration rebuilds missing imported output rather than blessing it")

        fresh = self.root / "new-project"
        fresh.mkdir()
        (fresh / "project.godot").write_bytes(b"")
        self.command("new-project-defaults", self.args.engine, fresh, "--editor", "--import")
        settings = self.inspect(fresh)["settings"]
        require(
            settings == {"content": 3, "legacy_md5": False, "shader": 3}, f"Incorrect new-project defaults: {settings}"
        )
        self.passed("Actually empty new project persists XXH128 content/shader defaults with legacy MD5 disabled")

        for option, value in (
            ("--migrate-content-hashes", "sha1"),
            ("--migrate-content-hashes", "invalid"),
            ("--legacy-content-md5", "invalid"),
            ("--shader-cache-hash", "md5"),
        ):
            self.command(
                "invalid-cli", self.args.engine, self.project, "--editor", "--import", option, value, failure=True
            )
        self.passed("Invalid content/legacy/shader CLI choices fail with nonzero exit")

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
