#!/usr/bin/env python3
"""Check ordinary headless settings-switch imports with cold editor caches.

The unmodified editor seeds genuine legacy imports with its bounded startup drain.
The feature editor never receives an additional --quit-after argument: this checks
the normal --import exit path, including cold documentation-cache initialization.
Only unique fixtures below --output-dir are changed; all logs survive failures.
"""

import argparse
import ctypes
import hashlib
import json
import os
import re
import subprocess
import tempfile
import time
from pathlib import Path

from run import PROJECT, SVG, assignments, import_records, set_content_policy, snapshot_imports, write_png


def fingerprint(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while chunk := stream.read(1024 * 1024):
            digest.update(chunk)
    return digest.hexdigest()


class ColdCliIntegration:
    def __init__(self, args):
        self.args = args
        args.output_dir.mkdir(parents=True, exist_ok=True)
        self.root = Path(tempfile.mkdtemp(prefix="cold-cli-", dir=args.output_dir))
        self.report = {
            "engine": str(args.engine),
            "engine_sha256": fingerprint(args.engine),
            "baseline": str(args.baseline),
            "baseline_sha256": fingerprint(args.baseline),
            "iterations": args.iterations,
            "workspace": str(self.root),
            "commands": [],
            "checks": [],
            "status": "running",
        }
        self.save_report()

    def save_report(self):
        (self.root / "report.json").write_text(json.dumps(self.report, indent=2) + "\n", encoding="utf-8")

    def check(self, name, condition, detail=""):
        self.report["checks"].append({"name": name, "passed": bool(condition), "detail": detail})
        self.save_report()
        print(f"{'PASS' if condition else 'FAIL'} {name}" + (f": {detail}" if detail else ""), flush=True)

    def command(self, label, engine, project, arguments, environment):
        command = [str(engine), "--headless", "--path", str(project), *arguments]
        log = self.root / f"{len(self.report['commands']) + 1:02d}-{label}.log"
        item = {"label": label, "argv": command, "log": str(log)}
        started = time.perf_counter()
        try:
            completed = subprocess.run(
                command,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                env=environment,
                timeout=self.args.timeout,
                check=False,
                creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0,
            )
            item["exit_code"] = completed.returncode
            # Windows access violations are positive process codes, not Python exceptions.
            item["crashed"] = not 0 <= completed.returncode <= 255
            log.write_bytes(completed.stdout)
        except subprocess.TimeoutExpired as error:
            item["timeout"] = self.args.timeout
            log.write_bytes(error.stdout or b"")
        item["seconds"] = round(time.perf_counter() - started, 3)
        self.report["commands"].append(item)
        self.save_report()
        success = item.get("exit_code") == 0 and not item.get("crashed", False)
        self.check(label, success, f"exit={item.get('exit_code', 'timeout')}; {item['seconds']}s; log={log}")
        return success

    def verify_outputs(self, label, project, previous_records, before, warm=False):
        try:
            records = import_records(project)
            unchanged = (
                snapshot_imports(records, include_sidecars=True) == before
                if warm
                else all(
                    hashlib.sha256(record["source"].read_bytes()).hexdigest() == before[str(record["source"])]["sha256"]
                    for record in records
                )
            )
            identity_stable = all(
                current["uid"] == previous["uid"] and current["remaps"] == previous["remaps"]
                for current, previous in zip(records, previous_records, strict=True)
            )
            outputs_present = all(
                path.is_file() and path.stat().st_size > 0 for record in records for path in record["destinations"]
            )
            manifests_valid = True
            legacy_valid = True
            for record in records:
                manifest = assignments(Path(str(record["base"]) + ".hash"))
                manifests_valid &= manifest.get("version") == 1 and manifest.get("algorithm") == "xxh128"
                for name in ("source_hash", "dest_hash", "import_hash"):
                    manifests_valid &= re.fullmatch(r"[0-9a-f]{32}", manifest.get(name, "")) is not None
                legacy = assignments(Path(str(record["base"]) + ".md5"))
                legacy_valid &= legacy.get("source_md5") == hashlib.md5(record["source"].read_bytes()).hexdigest()
                destination_hash = hashlib.md5()
                for destination in record["destinations"]:
                    destination_hash.update(destination.read_bytes())
                legacy_valid &= legacy.get("dest_md5") == destination_hash.hexdigest()
        except (OSError, ValueError, AssertionError) as error:
            self.check(f"{label}: inspect imported data", False, str(error))
            return
        self.check(f"{label}: {'warm import/output/sidecars stable' if warm else 'source content retained'}", unchanged)
        self.check(f"{label}: imported UIDs/remaps retained and outputs exist", identity_stable and outputs_present)
        self.check(f"{label}: versioned XXH128 fingerprints", manifests_valid)
        self.check(f"{label}: current legacy MD5 fingerprints", legacy_valid)

    def run(self):
        print(f"Report directory: {self.root}", flush=True)
        for index in range(1, self.args.iterations + 1):
            fixture = self.root / f"fixture-{index:02d}"
            project = fixture / "project"
            project.mkdir(parents=True)
            (project / "project.godot").write_text(PROJECT, encoding="utf-8")
            write_png(project / "sample.png")
            (project / "sample.svg").write_text(SVG, encoding="utf-8")
            environment = os.environ.copy()
            for variable, relative in (
                ("APPDATA", "AppData/Roaming"),
                ("LOCALAPPDATA", "AppData/Local"),
                ("TEMP", "AppData/Temp"),
                ("TMP", "AppData/Temp"),
            ):
                directory = fixture / relative
                directory.mkdir(parents=True, exist_ok=True)
                environment[variable] = str(directory)
            if not self.command(
                f"baseline-{index:02d}",
                self.args.baseline,
                project,
                ["--import", "--quit-after", "120"],
                environment,
            ):
                continue
            try:
                records = import_records(project)
                before = snapshot_imports(records)
            except (OSError, AssertionError) as error:
                self.check(f"baseline-{index:02d}: legacy import fixture", False, str(error))
                continue
            set_content_policy(project, "xxh128", True)
            self.command(
                f"cold-settings-import-{index:02d}",
                self.args.engine,
                project,
                ["--import"],
                environment,
            )
            self.verify_outputs(f"cold-settings-import-{index:02d}", project, records, before)
            if index == 1:
                warm_before = snapshot_imports(import_records(project), include_sidecars=True)
                self.command("warm-import", self.args.engine, project, ["--import"], environment)
                self.verify_outputs("warm-import", project, records, warm_before, warm=True)
        expected_commands = self.args.iterations * 2 + 1
        passed = len(self.report["commands"]) == expected_commands and all(
            item["passed"] for item in self.report["checks"]
        )
        self.report["status"] = "passed" if passed else "failed"
        self.save_report()
        print(f"Report: {self.root / 'report.json'}", flush=True)
        return 0 if passed else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--engine", required=True, type=Path, help="Feature editor executable")
    parser.add_argument("--baseline", required=True, type=Path, help="Unmodified editor from the same base revision")
    parser.add_argument("--output-dir", required=True, type=Path, help="Parent directory for unique test fixtures")
    parser.add_argument("--iterations", type=int, default=5, help="Number of isolated cold fixtures (default: 5)")
    parser.add_argument("--timeout", type=float, default=90, help="Timeout in seconds for each editor process")
    args = parser.parse_args()
    if args.iterations < 1 or args.timeout <= 0:
        parser.error("--iterations and --timeout must be positive")
    args.engine = args.engine.resolve()
    args.baseline = args.baseline.resolve()
    args.output_dir = args.output_dir.resolve()
    if not args.engine.is_file() or not args.baseline.is_file():
        parser.error("--engine and --baseline must identify existing editor executables")
    if os.name == "nt":
        # Keep child failures non-interactive without changing persistent system settings.
        ctypes.windll.kernel32.SetErrorMode(0x0001 | 0x0002)
    return ColdCliIntegration(args).run()


if __name__ == "__main__":
    raise SystemExit(main())
