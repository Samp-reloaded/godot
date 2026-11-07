#!/usr/bin/env python3
"""Check real texture-atlas grouped import and content-hash migration.

Creates a unique disposable project under --output-dir. Keeps all engine logs,
the project, and report.json for inspection; does not use an existing project.
"""

import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
import tempfile
import traceback
import zlib
from pathlib import Path

FIXTURES = Path(__file__).resolve().parent / "group"
NAMES = ("part_a.png", "part_b.png", "atlas.png")
PROJECT = """config_version=5

[application]
config/name="Grouped content hash integration"

[rendering]
renderer/rendering_method="gl_compatibility"
renderer/rendering_method.mobile="gl_compatibility"
"""
ATLAS_IMPORT = """[remap]
importer="texture_atlas"
type="Texture2D"
group_file="res://atlas.png"

[deps]
source_file="res://{name}"

[params]
atlas_file="res://atlas.png"
import_mode=0
crop_to_region=false
trim_alpha_border_from_region=true
"""


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def write_png(path, color):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    pixels = (b"\0" + bytes(color) * 4) * 4
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 6, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(pixels))
        + chunk(b"IEND", b"")
    )


def records(project):
    result = []
    for name in NAMES:
        source = project / name
        metadata = project / (name + ".import")
        text = metadata.read_text(encoding="utf-8")
        uid = re.search(r'^uid="([^"]+)"$', text, re.MULTILINE)
        require(uid is not None, f"Missing UID in {metadata}")
        listing = re.search(r"^dest_files=(?:PackedStringArray\((.*)\)|\[(.*)\])$", text, re.MULTILINE)
        require(listing is not None, f"Missing destinations in {metadata}")
        paths = re.findall(r'"(res://[^"\n]+)"', listing[1] if listing[1] is not None else listing[2])
        require(bool(paths), f"Empty destinations in {metadata}")
        if name != "atlas.png":
            require('importer="texture_atlas"' in text, "Fixture did not use grouped atlas importer")
            require('group_file="res://atlas.png"' in text, "Fixture lost group binding")
            require(all(path.endswith(".res") for path in paths), "Grouped outputs must be atlas resources")
        base = project / ".godot/imported" / (name + "-" + hashlib.md5(("res://" + name).encode()).hexdigest())
        result.append({
            "source": source,
            "import": metadata,
            "destinations": [project / path.removeprefix("res://") for path in paths],
            "base": base,
            "uid": uid[1],
        })
    return result


def snapshot(items):
    paths = {path for item in items for path in (item["source"], item["import"], *item["destinations"])}
    return {
        str(path): {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(), "mtime_ns": path.stat().st_mtime_ns}
        for path in sorted(paths)
    }


class GroupIntegration:
    def __init__(self, args):
        self.args = args
        args.output_dir.mkdir(parents=True, exist_ok=True)
        self.root = Path(tempfile.mkdtemp(prefix="group-content-hashing-", dir=args.output_dir))
        self.project = self.root / "project"
        self.project.mkdir()
        (self.project / "project.godot").write_text(PROJECT, encoding="utf-8")
        for name, color in zip(NAMES, ((40, 120, 230, 255), (230, 120, 40, 255), (0, 0, 0, 255))):
            write_png(self.project / name, color)
            if name != "atlas.png":
                (self.project / (name + ".import")).write_text(ATLAS_IMPORT.format(name=name), encoding="utf-8")
        self.commands = []
        self.steps = []

    def command(self, label, engine, *arguments):
        argv = [str(engine), "--headless", "--path", str(self.project), *arguments]
        # Atlas resources reference the generated atlas texture, so both editors
        # need time to finish their asynchronous editor preview loads before
        # shutdown. Immediate --import exit can race those loads in the baseline.
        if "--editor" in arguments and "--import" in arguments:
            argv.extend(("--quit-after", "120"))
        log = self.root / f"{len(self.commands) + 1:02d}-{label}.log"
        item = {"label": label, "argv": argv, "log": str(log)}
        self.commands.append(item)
        try:
            completed = subprocess.run(
                argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=self.args.timeout
            )
        except subprocess.TimeoutExpired as error:
            log.write_bytes(error.stdout or b"")
            raise AssertionError(f"{label} timed out; see {log}") from error
        log.write_bytes(completed.stdout)
        item["exit_code"] = completed.returncode
        require(completed.returncode == 0, f"{label} exited {completed.returncode}; see {log}")

    def passed(self, label):
        self.steps.append({"name": label, "status": "passed"})
        print(f"PASS {label}", flush=True)

    def migrate(self, label, legacy):
        self.command(
            label,
            self.args.engine,
            "--editor",
            "--import",
            "--migrate-content-hashes",
            "xxh128",
            "--legacy-content-md5",
            "enabled" if legacy else "disabled",
        )

    def verify(self, legacy):
        report = self.root / f"verify-{len(self.commands) + 1:02d}.json"
        self.command(
            "verify-group-digests", self.args.engine, "--script", str(FIXTURES / "verify.gd"), "--", str(report)
        )
        data = json.loads(report.read_text(encoding="utf-8"))
        require(not data["failures"], f"Grouped hash verification failed: {data['failures']}")
        for item in records(self.project):
            require(Path(str(item["base"]) + ".md5").exists() == legacy, "Legacy MD5 policy not applied to group")

    def unchanged(self, expected, label):
        actual = snapshot(records(self.project))
        require(actual == expected, f"{label} changed group asset/output/import bytes or timestamps")

    def run(self):
        self.command("baseline-group-import", self.args.baseline, "--editor", "--import")
        original = records(self.project)
        before = snapshot(original)
        self.passed("Baseline generated real grouped TextureAtlas resources and stable UIDs")

        self.migrate("migrate-group-to-xxh128", True)
        self.unchanged(before, "Algorithm migration")
        self.verify(True)
        require(
            not (self.project / ".godot/editor/filesystem_cache10").exists(), "Stale legacy filesystem cache retained"
        )
        self.passed("Grouped MD5 to XXH128 migration preserves every asset/output/metadata byte and timestamp")

        self.command("baseline-reopen-group", self.args.baseline, "--editor", "--import")
        self.unchanged(before, "Old editor reopening")
        self.passed("Unmodified editor reuses migrated group without reimport")

        self.migrate("disable-group-legacy-md5", False)
        self.unchanged(before, "Disabling compatibility")
        self.verify(False)
        self.migrate("enable-group-legacy-md5", True)
        self.unchanged(before, "Enabling compatibility")
        self.verify(True)
        self.passed("Grouped legacy MD5 on/off/on changes only fingerprint sidecars")

        # A changed member must invoke the real grouped importer, which rewrites
        # both member .import files before their metadata fingerprints are read.
        old_uids = {item["source"].name: item["uid"] for item in original}
        write_png(self.project / "part_a.png", (40, 230, 120, 255))
        self.command("feature-real-group-reimport", self.args.engine, "--editor", "--import")
        current = records(self.project)
        for item in current:
            require(item["uid"] == old_uids[item["source"].name], "Actual group import changed an existing UID")
            if item["source"].name != "atlas.png":
                require(
                    item["import"].stat().st_mtime_ns != before[str(item["import"])]["mtime_ns"],
                    "Grouped importer did not rewrite both members",
                )
        self.verify(True)
        after_import = snapshot(current)
        self.command("feature-warm-group-reopen", self.args.engine, "--editor", "--import")
        self.unchanged(after_import, "Warm feature editor reopening")
        self.passed("Real grouped reimport publishes hashes of closed metadata streams and warm reopen is stable")

    def report(self, status, error=None):
        result = {"status": status, "workspace": str(self.root), "steps": self.steps, "commands": self.commands}
        if error is not None:
            result["error"] = str(error)
        path = self.root / "report.json"
        path.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(f"Report: {path}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True, type=Path)
    parser.add_argument("--baseline", required=True, type=Path)
    parser.add_argument("--output-dir", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=180)
    args = parser.parse_args()
    args.engine, args.baseline, args.output_dir = (
        path.resolve() for path in (args.engine, args.baseline, args.output_dir)
    )
    for executable in (args.engine, args.baseline):
        if not executable.is_file():
            parser.error(f"Missing editor: {executable}")
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    integration = GroupIntegration(args)
    try:
        integration.run()
    except Exception as error:
        integration.report("failed", error)
        traceback.print_exc()
        return 1
    integration.report("passed_grouped_import_integration")
    return 0


if __name__ == "__main__":
    sys.exit(main())
