#!/usr/bin/env python3
"""Check ordinary texture-atlas grouped reimport after hash policy changes.

Creates a unique disposable project under --output-dir. Keeps all engine logs,
the project, and report.json for inspection; does not use an existing project.
"""

import argparse
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import traceback
import zlib
from pathlib import Path

from run import set_content_policy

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
        remaps = sorted(re.findall(r'^path(?:\.[^=]+)?="([^"]+)"$', text, re.MULTILINE))
        require(remaps, f"Missing remap in {metadata}")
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
            "remaps": remaps,
        })
    return result


def snapshot(items, include_sidecars=False):
    paths = {path for item in items for path in (item["source"], item["import"], *item["destinations"])}
    if include_sidecars:
        paths.update(
            path
            for item in items
            for suffix in (".hash", ".md5")
            if (path := Path(str(item["base"]) + suffix)).is_file()
        )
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

    def import_policy(self, label, algorithm, legacy):
        set_content_policy(self.project, algorithm, legacy)
        self.command(label, self.args.engine, "--editor", "--import")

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
        actual = snapshot(records(self.project), include_sidecars=True)
        require(actual == expected, f"{label} changed group asset/output/import bytes or timestamps")

    def resources(self, engine, label):
        report = self.root / f"resources-{len(self.commands) + 1:02d}.json"
        self.command(label, engine, "--script", str(FIXTURES.parent / "resources.gd"), "--", str(report), *NAMES)
        result = json.loads(report.read_text(encoding="utf-8"))
        require(not result["failures"], f"Group resource inspection failed: {result['failures']}")
        require(len(result["resources"]) == len(NAMES), "A grouped resource was not loaded")
        return {item["source"]: item for item in result["resources"]}

    def verify_identity(self, expected, engine, label):
        current = self.resources(engine, label)
        for name in NAMES:
            require(current[name]["uid"] == expected[name]["uid"], f"Grouped UID changed: {name}")
            require(current[name]["remaps"] == expected[name]["remaps"], f"Grouped remap changed: {name}")
            if name != "atlas.png":
                require(current[name] == expected[name], f"Grouped member pixels or dimensions changed: {name}")

    def verify_warm(self, label):
        before = snapshot(records(self.project), include_sidecars=True)
        self.command(label, self.args.engine, "--editor", "--import")
        self.unchanged(before, label)

    def run(self):
        self.command("baseline-group-import", self.args.baseline, "--editor", "--import")
        original = records(self.project)
        original_resources = self.resources(self.args.baseline, "baseline-group-resource-load")
        self.passed("Baseline generated real grouped TextureAtlas resources and stable UIDs")

        self.import_policy("ordinary-group-xxh128-import", "xxh128", True)
        self.verify(True)
        self.verify_identity(original_resources, self.args.engine, "xxh128-group-resource-load")
        self.verify_warm("xxh128-group-warm-import")
        self.passed(
            "Normal policy change produces valid grouped XXH128 resources with stable member pixels, UIDs and remaps"
        )

        self.command("baseline-reopen-group", self.args.baseline, "--editor", "--import")
        self.verify_identity(original_resources, self.args.baseline, "baseline-compatible-group-load")
        self.passed("Unmodified editor can load compatible grouped resources; normal reimport is allowed")

        for label, algorithm, legacy in (
            ("restore-feature-group-policy", "xxh128", True),
            ("disable-group-legacy-md5", "xxh128", False),
            ("enable-group-legacy-md5", "xxh128", True),
            ("switch-group-sha256", "sha256", False),
            ("switch-group-back-xxh128", "xxh128", True),
        ):
            self.import_policy(label, algorithm, legacy)
            self.verify(legacy)
            self.verify_identity(original_resources, self.args.engine, label + "-resource-load")
            self.verify_warm(label + "-warm-import")
        self.passed(
            "Ordinary grouped imports apply algorithm and MD5 choices; loaded resources stay valid and warm scans are stable"
        )

        # A changed member must invoke the real grouped importer, which rewrites
        # both member .import files before their metadata fingerprints are read.
        old_uids = {item["source"].name: item["uid"] for item in original}
        changed = self.project / "part_a.png"
        previous_time = changed.stat().st_mtime_ns
        write_png(changed, (40, 230, 120, 255))
        os.utime(
            changed, ns=(changed.stat().st_atime_ns, max(changed.stat().st_mtime_ns, previous_time + 2_000_000_000))
        )
        self.command("feature-real-group-reimport", self.args.engine, "--editor", "--import")
        current = records(self.project)
        for item in current:
            require(item["uid"] == old_uids[item["source"].name], "Actual group import changed an existing UID")
            require(
                item["remaps"] == next(old["remaps"] for old in original if old["source"] == item["source"]),
                "Actual group import changed an existing remap",
            )
        self.verify(True)
        updated = self.resources(self.args.engine, "updated-group-resource-load")
        require(
            updated["part_a.png"]["pixel_sha256"] != original_resources["part_a.png"]["pixel_sha256"],
            "Changed group member retained stale pixels",
        )
        require(
            updated["part_b.png"] == original_resources["part_b.png"],
            "Unchanged group member lost its content or identity",
        )
        self.verify_warm("feature-warm-group-reopen")
        self.passed("Normal source edit rebuilds functional grouped outputs and warm reopen is stable")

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
