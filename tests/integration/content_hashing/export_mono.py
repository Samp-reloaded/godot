#!/usr/bin/env python3
"""Export and execute a disposable C# project using rebuilt Mono binaries.

Requires a working source smoke fixture, feature Mono editor/release template,
an unmodified baseline editor, and matching rebuilt local Godot NuGet packages.
The test records headless export behavior, not GPU shader baking performance.
"""

import argparse
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import traceback
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROBE = b"abc"
PROBE_XXH128 = "06b05ab6733a618578af5f94892f3950"


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def set_setting(text, section, key, value):
    header = f"[{section}]"
    lines = text.splitlines()
    try:
        start = lines.index(header)
    except ValueError:
        return text.rstrip() + f"\n\n{header}\n{key}={value}\n"
    end = next((index for index in range(start + 1, len(lines)) if lines[index].startswith("[")), len(lines))
    existing = next((index for index in range(start + 1, end) if lines[index].startswith(key + "=")), None)
    if existing is None:
        lines.insert(end, f"{key}={value}")
    else:
        lines[existing] = f"{key}={value}"
    return "\n".join(lines) + "\n"


def inspect_pack(path, expected_version):
    data = path.read_bytes()
    require(len(data) >= 108, f"Truncated exported PCK: {path}")
    magic, version = struct.unpack_from("<II", data)
    require(magic == 0x43504447 and version == expected_version, f"Incorrect PCK format: {path}")
    flags, file_base, directory = struct.unpack_from("<IQQ", data, 20)
    require(flags == 2 and 104 <= file_base <= directory <= len(data) - 4, "Invalid exported PCK header ranges")
    wire_id = struct.unpack_from("<I", data, 72)[0] if version == 5 else 0
    require(wire_id == (2 if version == 5 else 0), "Exported PCK algorithm ID is incorrect")
    count = struct.unpack_from("<I", data, directory)[0]
    require(0 < count < 10000, "Unexpected exported PCK member count")
    position = directory + 4
    found = None
    for _ in range(count):
        require(position + 4 <= len(data), "Truncated PCK member name size")
        name_size = struct.unpack_from("<I", data, position)[0]
        position += 4
        require(name_size <= 65536 and position + name_size + 36 <= len(data), "Invalid exported PCK member")
        name = data[position : position + name_size].rstrip(b"\0").decode("utf-8")
        position += name_size
        offset, length = struct.unpack_from("<QQ", data, position)
        position += 16
        digest = data[position : position + 16].hex()
        position += 16
        member_flags = struct.unpack_from("<I", data, position)[0]
        position += 4
        require(member_flags == 0, "Expected plain, complete exported members")
        require(file_base + offset + length <= directory, f"PCK member exceeds its payload region: {name}")
        if name == "literalprobe.txt":
            require(found is None, "Duplicate exported probe")
            payload = data[file_base + offset : file_base + offset + length]
            require(payload == PROBE, "Exported literal probe payload changed")
            expected = PROBE_XXH128 if version == 5 else hashlib.md5(PROBE).hexdigest()
            require(digest == expected, "Exported literal probe digest differs from its independent vector")
            found = {"name": name, "length": length, "digest": digest, "payload_hex": payload.hex()}
    require(found is not None, "include_filter did not export literalprobe.txt")
    require(position == len(data), "Unexpected exported PCK directory tail")
    return {
        "path": str(path),
        "version": version,
        "wire_algorithm_id": wire_id,
        "member_count": count,
        "bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "probe": found,
    }


class ExportIntegration:
    def __init__(self, args):
        self.args = args
        args.output_dir.mkdir(parents=True, exist_ok=True)
        self.root = Path(tempfile.mkdtemp(prefix="mono-export-", dir=args.output_dir))
        self.project = self.root / "source-project"
        shutil.copytree(args.fixture, self.project, ignore=shutil.ignore_patterns(".godot", "bin", "obj"))
        require((self.project / "ContentHashSmoke.csproj").is_file(), "The fixture needs ContentHashSmoke.csproj")
        require((self.project / "Smoke.cs").is_file(), "The fixture needs Smoke.cs")
        # Normal release templates intentionally ignore --script. Add an explicit
        # fixture-only user argument so the actual exported application invokes
        # an external policy probe without changing the template's build flags.
        smoke = self.project / "Smoke.cs"
        source = smoke.read_text(encoding="utf-8")
        anchor = "\t\ttry\n\t\t{\n"
        require(source.count(anchor) == 1, "Cannot insert the disposable export probe into this fixture")
        probe = """\t\t\tvar exportArguments = Godot.OS.GetCmdlineUserArgs();
\t\t\tif (exportArguments.Length == 4 && exportArguments[0] == "--export-policy")
\t\t\t{
\t\t\t\tusing var probeScript = GD.Load<GDScript>(exportArguments[1]);
\t\t\t\tCheck(probeScript != null, "Cannot load the external policy probe.");
\t\t\t\tusing var probeValue = probeScript!.New();
\t\t\t\tusing var probeInstance = probeValue.AsGodotObject();
\t\t\t\tCheck(probeInstance != null, "Cannot instantiate the external policy probe.");
\t\t\t\tvar accepted = probeInstance!.Call("inspect", exportArguments[2], int.Parse(exportArguments[3])).AsBool();
\t\t\t\tGetTree().Quit(accepted ? 0 : 1);
\t\t\t\treturn;
\t\t\t}
"""
        smoke.write_text(source.replace(anchor, anchor + probe), encoding="utf-8")
        project_file = self.project / "project.godot"
        text = project_file.read_text(encoding="utf-8")
        text = set_setting(text, "filesystem", "content_hashing/algorithm", "3")
        text = set_setting(text, "filesystem", "content_hashing/generate_legacy_md5", "false")
        text = set_setting(text, "rendering", "shader_compiler/shader_cache/hash_algorithm", "3")
        project_file.write_text(text, encoding="utf-8")
        (self.project / "literalprobe.txt").write_bytes(PROBE)
        shutil.copyfile(args.nuget_config, self.project / "NuGet.Config")
        self.env = os.environ.copy()
        self.env.update({
            "NUGET_PACKAGES": str(args.nuget_packages),
            "DOTNET_CLI_HOME": str(args.dotnet_home),
            "RestoreConfigFile": str(args.nuget_config),
            "DOTNET_NOLOGO": "1",
        })
        temporary = self.root / "tmp"
        temporary.mkdir()
        self.env.update({"TEMP": str(temporary), "TMP": str(temporary), "TMPDIR": str(temporary)})
        self.steps = []
        self.commands = []
        self.packs = []

    def command(self, label, command, cwd=None, marker=None):
        command = [str(item) for item in command]
        log = self.root / f"{len(self.commands) + 1:02d}-{label}.log"
        record = {"label": label, "argv": command, "cwd": str(cwd or self.project), "log": str(log)}
        self.commands.append(record)
        started = time.monotonic()
        process = subprocess.Popen(
            command,
            cwd=cwd or self.project,
            env=self.env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            creationflags=subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0,
        )
        try:
            output, _ = process.communicate(timeout=self.args.timeout)
        except subprocess.TimeoutExpired:
            if os.name == "nt":
                subprocess.run(
                    ["taskkill", "/PID", str(process.pid), "/T", "/F"],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                    check=False,
                    creationflags=subprocess.CREATE_NO_WINDOW,
                )
            else:
                process.kill()
            output, _ = process.communicate()
            log.write_bytes(output)
            record["timeout_seconds"] = self.args.timeout
            raise AssertionError(f"{label} exceeded {self.args.timeout}s; see {log}") from None
        log.write_bytes(output)
        record.update({"exit_code": process.returncode, "elapsed_seconds": time.monotonic() - started})
        require(0 <= process.returncode <= 255, f"{label} crashed ({process.returncode}); see {log}")
        require(process.returncode == 0, f"{label} failed ({process.returncode}); see {log}")
        decoded = output.decode("utf-8", errors="replace")
        if marker is not None:
            require(marker in decoded, f"{label} did not produce {marker}; see {log}")
        return decoded

    def passed(self, name):
        self.steps.append({"name": name, "status": "passed"})
        print("PASS " + name, flush=True)

    def preset(self, name, mode):
        template = self.args.template.as_posix()
        text = f'''[preset.0]
name="{name}"
platform="Windows Desktop"
runnable=true
advanced_options=true
custom_features=""
export_filter="all_resources"
include_filter="*.txt"
exclude_filter=""
export_path=""
script_export_mode=2

[preset.0.options]
custom_template/debug=""
custom_template/release="{template}"
binary_format/architecture="x86_64"
binary_format/embed_pck=false
application/modify_resources=false
dotnet/include_debug_symbols=false
dotnet/embed_build_outputs=false
pack/content_hash_mode={mode}
shader_baker/cache_hash_algorithm=1
'''
        (self.project / "export_presets.cfg").write_text(text, encoding="utf-8")

    def policy(self, executable, label, expected_shader, project=None):
        output = self.root / f"{label}.json"
        command = [executable, "--headless"]
        if project is not None:
            command += ["--path", project]
            command += ["--script", HERE / "export_policy.gd", "--", output, str(expected_shader)]
        else:
            command += ["--", "--export-policy", HERE / "export_policy_resource.gd", output, str(expected_shader)]
        self.command(label, command, cwd=project or executable.parent, marker="CONTENT_HASH_EXPORT_POLICY_OK")
        result = json.loads(output.read_text(encoding="utf-8"))
        require(
            result == {"content": 3, "legacy_md5": False, "shader": expected_shader}, f"Wrong {label} policy: {result}"
        )
        return result

    def run(self):
        solutions = list(self.project.glob("*.sln")) + list(self.project.glob("*.slnx"))
        if not solutions:
            self.command("create-solution", ["dotnet", "new", "sln", "--name", "ContentHashSmoke", "--format", "sln"])
            self.command("add-project", ["dotnet", "sln", "ContentHashSmoke.sln", "add", "ContentHashSmoke.csproj"])
        self.command(
            "feature-import",
            [self.args.engine, "--headless", "--path", self.project, "--editor", "--import", "--quit-after", "120"],
        )
        source_bytes = (self.project / "project.godot").read_bytes()
        self.source_policy = self.policy(self.args.engine, "source-policy-before", 3, self.project)
        self.passed("Disposable Mono project keeps explicit XXH128 content/shader policy")

        for name, mode, version in (("XXH128", 0, 5), ("Legacy", 1, 4)):
            self.preset(name, mode)
            directory = self.root / name.lower()
            directory.mkdir()
            executable = directory / f"ContentHash{name}.exe"
            self.command(
                "export-" + name.lower(),
                [self.args.engine, "--headless", "--path", self.project, "--export-release", name, executable],
            )
            pack = executable.with_suffix(".pck")
            require(executable.is_file() and pack.is_file(), f"Missing actual {name} release export")
            self.packs.append(inspect_pack(pack, version))
            self.passed(f"Actual Mono release export emits PCK V{version} with correct probe digest")
            self.command(
                "run-" + name.lower(), [executable, "--headless"], cwd=directory, marker="CONTENT_HASH_CSHARP_OK"
            )
            self.passed(f"Exported {name} release executable runs generated C# hash/PCK bindings")
            self.policy(executable, "exported-policy-" + name.lower(), 2)
            self.passed(f"Exported {name} shader policy follows SHA256 preset while content stays XXH128")
            require(
                (self.project / "project.godot").read_bytes() == source_bytes,
                f"{name} export rewrote the source project's settings",
            )
            self.policy(self.args.engine, "source-policy-after-" + name.lower(), 3, self.project)

        baseline_project = self.root / "baseline-project"
        baseline_project.mkdir()
        (baseline_project / "project.godot").write_text(
            'config_version=5\n[application]\nconfig/name="Legacy export probe"\n', encoding="utf-8"
        )
        self.command(
            "baseline-import",
            [
                self.args.baseline,
                "--headless",
                "--path",
                baseline_project,
                "--editor",
                "--import",
                "--quit-after",
                "120",
            ],
            cwd=baseline_project,
        )
        self.command(
            "baseline-load-exported-v4",
            [
                self.args.baseline,
                "--headless",
                "--path",
                baseline_project,
                "--script",
                HERE / "baseline_pack.gd",
                "--",
                self.root / "legacy/ContentHashLegacy.pck",
                "res://literalprobe.txt",
                PROBE.hex(),
            ],
            cwd=baseline_project,
            marker="CONTENT_HASH_BASELINE_PACK_OK",
        )
        self.passed("Unmodified non-Mono runtime mounts actual legacy-mode export and reads its probe")

    def report(self, status, error=None):
        result = {
            "status": status,
            "workspace": str(self.root),
            "engine": str(self.args.engine),
            "template": str(self.args.template),
            "baseline": str(self.args.baseline),
            "steps": self.steps,
            "packs": self.packs,
            "commands": self.commands,
            "shader_baking": {
                "status": "not_measured",
                "reason": "Headless GL-compatibility export checks serialized policy only; no GPU shader bake or performance claim",
            },
            "environment": {
                key: self.env[key] for key in ("NUGET_PACKAGES", "DOTNET_CLI_HOME", "RestoreConfigFile", "TEMP")
            },
        }
        if error is not None:
            result["error"] = error
        output = self.root / "report.json"
        output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print("Report: " + str(output), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in (
        "engine",
        "template",
        "baseline",
        "fixture",
        "output-dir",
        "nuget-packages",
        "dotnet-home",
        "nuget-config",
    ):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--timeout", type=int, default=180)
    args = parser.parse_args()
    for name, value in vars(args).items():
        if isinstance(value, Path):
            setattr(args, name, value.resolve())
    for name in ("engine", "template", "baseline", "nuget_config"):
        if not getattr(args, name).is_file():
            parser.error(f"Missing {name}: {getattr(args, name)}")
    if not args.fixture.is_dir() or args.timeout <= 0:
        parser.error("An existing fixture and positive timeout are required")
    integration = ExportIntegration(args)
    try:
        integration.run()
    except Exception as error:
        integration.report("failed", str(error))
        traceback.print_exc()
        return 1
    integration.report("passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
