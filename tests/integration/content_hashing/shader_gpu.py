import argparse
import ctypes
import hashlib
import json
import msvcrt
import os
import shutil
import subprocess
import time
from ctypes import wintypes
from pathlib import Path

CASE_ROOT = None
FEATURE_ENGINE = None
BASELINE_ENGINE = None
SCRIPT = """extends SceneTree

func _initialize():
    call_deferred("run_probe")

func run_probe():
    var viewport = SubViewport.new()
    viewport.size = Vector2i(32, 32)
    viewport.transparent_bg = false
    viewport.render_target_update_mode = SubViewport.UPDATE_ALWAYS
    root.add_child(viewport)
    var rectangle = ColorRect.new()
    rectangle.size = Vector2(32, 32)
    var shader = Shader.new()
    shader.code = "shader_type canvas_item; render_mode unshaded; void fragment() { if (UV.x < 0.5) { COLOR = vec4(1.0, 0.0, 0.0, 1.0); } else { COLOR = vec4(0.0, 0.0, 1.0, 1.0); } }"
    var material = ShaderMaterial.new()
    material.shader = shader
    rectangle.material = material
    viewport.add_child(rectangle)
    for frame in range(12):
        await process_frame
        RenderingServer.force_draw(false)
    var image = viewport.get_texture().get_image()
    var left = image.get_pixel(8, 16)
    var right = image.get_pixel(24, 16)
    var rendered = left.r > 0.99 and left.g < 0.01 and left.b < 0.01 and right.r < 0.01 and right.g < 0.01 and right.b > 0.99
    var png_path = "user://gpu-probe.png"
    var save_error = image.save_png(png_path)
    var reloaded = Image.load_from_file(png_path)
    var roundtrip = save_error == OK and reloaded != null and image.get_data() == reloaded.get_data()
    var digest = HashingContext.new()
    digest.start(HashingContext.HASH_SHA256)
    digest.update(image.get_data())
    var result = {"rendered": rendered, "png_roundtrip": roundtrip, "left": [left.r, left.g, left.b, left.a], "right": [right.r, right.g, right.b, right.a], "pixel_sha256": digest.finish().hex_encode(), "driver": RenderingServer.get_current_rendering_driver_name(), "method": RenderingServer.get_current_rendering_method(), "adapter": RenderingServer.get_video_adapter_name(), "api": RenderingServer.get_video_adapter_api_version(), "user_path": ProjectSettings.globalize_path("user://")}
    var arguments = OS.get_cmdline_user_args()
    var result_path = arguments[0] if arguments.size() > 0 else "user://gpu-result.json"
    var result_file = FileAccess.open(result_path, FileAccess.WRITE)
    result_file.store_string(JSON.stringify(result, "  "))
    result_file.close()
    print("GPU_PROBE=" + JSON.stringify(result))
    viewport.queue_free()
    await process_frame
    quit(0 if rendered and roundtrip else 41)
"""

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
user32.CreateDesktopW.argtypes = [
    wintypes.LPCWSTR,
    wintypes.LPCWSTR,
    ctypes.c_void_p,
    wintypes.DWORD,
    wintypes.DWORD,
    ctypes.c_void_p,
]
user32.CreateDesktopW.restype = wintypes.HANDLE
user32.SetThreadDesktop.argtypes = [wintypes.HANDLE]
user32.SetThreadDesktop.restype = wintypes.BOOL
user32.GetThreadDesktop.argtypes = [wintypes.DWORD]
user32.GetThreadDesktop.restype = wintypes.HANDLE
user32.CloseDesktop.argtypes = [wintypes.HANDLE]
user32.CloseDesktop.restype = wintypes.BOOL
user32.CreateWindowExW.argtypes = [
    wintypes.DWORD,
    wintypes.LPCWSTR,
    wintypes.LPCWSTR,
    wintypes.DWORD,
    ctypes.c_int,
    ctypes.c_int,
    ctypes.c_int,
    ctypes.c_int,
    wintypes.HWND,
    wintypes.HMENU,
    wintypes.HINSTANCE,
    ctypes.c_void_p,
]
user32.CreateWindowExW.restype = wintypes.HWND
user32.DestroyWindow.argtypes = [wintypes.HWND]
user32.DestroyWindow.restype = wintypes.BOOL
user32.PeekMessageW.argtypes = [
    ctypes.POINTER(wintypes.MSG),
    wintypes.HWND,
    wintypes.UINT,
    wintypes.UINT,
    wintypes.UINT,
]
user32.TranslateMessage.argtypes = [ctypes.POINTER(wintypes.MSG)]
user32.DispatchMessageW.argtypes = [ctypes.POINTER(wintypes.MSG)]
kernel32.GetCurrentThreadId.restype = wintypes.DWORD
user32.GetForegroundWindow.restype = wintypes.HWND


class StartupInfo(ctypes.Structure):
    _fields_ = [
        ("cb", wintypes.DWORD),
        ("lpReserved", wintypes.LPWSTR),
        ("lpDesktop", wintypes.LPWSTR),
        ("lpTitle", wintypes.LPWSTR),
        ("dwX", wintypes.DWORD),
        ("dwY", wintypes.DWORD),
        ("dwXSize", wintypes.DWORD),
        ("dwYSize", wintypes.DWORD),
        ("dwXCountChars", wintypes.DWORD),
        ("dwYCountChars", wintypes.DWORD),
        ("dwFillAttribute", wintypes.DWORD),
        ("dwFlags", wintypes.DWORD),
        ("wShowWindow", wintypes.WORD),
        ("cbReserved2", wintypes.WORD),
        ("lpReserved2", ctypes.c_void_p),
        ("hStdInput", wintypes.HANDLE),
        ("hStdOutput", wintypes.HANDLE),
        ("hStdError", wintypes.HANDLE),
    ]


class ProcessInfo(ctypes.Structure):
    _fields_ = [
        ("hProcess", wintypes.HANDLE),
        ("hThread", wintypes.HANDLE),
        ("dwProcessId", wintypes.DWORD),
        ("dwThreadId", wintypes.DWORD),
    ]


kernel32.CreateProcessW.argtypes = [
    wintypes.LPCWSTR,
    wintypes.LPWSTR,
    ctypes.c_void_p,
    ctypes.c_void_p,
    wintypes.BOOL,
    wintypes.DWORD,
    ctypes.c_void_p,
    wintypes.LPCWSTR,
    ctypes.POINTER(StartupInfo),
    ctypes.POINTER(ProcessInfo),
]
kernel32.CreateProcessW.restype = wintypes.BOOL
kernel32.GetExitCodeProcess.argtypes = [wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD)]
kernel32.GetExitCodeProcess.restype = wintypes.BOOL
kernel32.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
kernel32.ResumeThread.argtypes = [wintypes.HANDLE]
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
user32.GetUserObjectInformationW.argtypes = [
    wintypes.HANDLE,
    ctypes.c_int,
    ctypes.c_void_p,
    wintypes.DWORD,
    ctypes.POINTER(wintypes.DWORD),
]
user32.GetUserObjectInformationW.restype = wintypes.BOOL
WINDOW_CALLBACK = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
user32.EnumDesktopWindows.argtypes = [wintypes.HANDLE, WINDOW_CALLBACK, wintypes.LPARAM]
user32.EnumDesktopWindows.restype = wintypes.BOOL
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.IsWindowVisible.argtypes = [wintypes.HWND]
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]


class NativeChild:
    def __init__(self, args, cwd, env, desktop, out, err, null):
        startup = StartupInfo()
        startup.cb = ctypes.sizeof(startup)
        startup.lpDesktop = "WinSta0\\" + desktop.name
        startup.dwFlags = 0x101  # STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW.
        startup.wShowWindow = 0
        for field, file in [("hStdInput", null), ("hStdOutput", out), ("hStdError", err)]:
            handle = msvcrt.get_osfhandle(file.fileno())
            os.set_handle_inheritable(handle, True)
            setattr(startup, field, handle)
        self.info = ProcessInfo()
        command = ctypes.create_unicode_buffer(subprocess.list2cmdline(args))
        environment = ctypes.create_unicode_buffer(
            "\0".join(key + "=" + value for key, value in sorted(env.items())) + "\0\0"
        )
        flags = 0x08000000 | 0x400 | 0x4  # CREATE_NO_WINDOW | UNICODE_ENVIRONMENT | SUSPENDED.
        if not kernel32.CreateProcessW(
            args[0],
            command,
            None,
            None,
            True,
            flags,
            environment,
            str(cwd),
            ctypes.byref(startup),
            ctypes.byref(self.info),
        ):
            raise ctypes.WinError(ctypes.get_last_error())
        # The desktop is supplied to native CreateProcessW, not Python's partial
        # STARTUPINFO wrapper. A suspended thread may not yet have a USER desktop.
        thread_desktop = user32.GetThreadDesktop(self.info.dwThreadId)
        name = ctypes.create_unicode_buffer(256)
        needed = wintypes.DWORD()
        if (
            thread_desktop
            and user32.GetUserObjectInformationW(thread_desktop, 2, name, ctypes.sizeof(name), ctypes.byref(needed))
            and name.value != desktop.name
        ):
            kernel32.TerminateProcess(self.info.hProcess, 42)
            kernel32.CloseHandle(self.info.hThread)
            kernel32.CloseHandle(self.info.hProcess)
            raise RuntimeError("The child unexpectedly belongs to another desktop: " + name.value)
        self.desktop_name = desktop.name
        self.pid = self.info.dwProcessId
        self.isolation = desktop
        self.private_desktop_windows_seen = set()
        self.visible_test_windows_seen = set()
        self.desktop_verified_after_init = False
        kernel32.ResumeThread(self.info.hThread)
        kernel32.CloseHandle(self.info.hThread)

    def poll(self):
        @WINDOW_CALLBACK
        def observe(window, _):
            owner_pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(window, ctypes.byref(owner_pid))
            if owner_pid.value == self.pid:
                self.private_desktop_windows_seen.add(int(window))
                if user32.IsWindowVisible(window):
                    self.visible_test_windows_seen.add(int(window))
                    user32.ShowWindow(window, 0)
            return True

        user32.EnumDesktopWindows(self.isolation.desktop, observe, 0)
        thread_desktop = user32.GetThreadDesktop(self.info.dwThreadId)
        if thread_desktop:
            name = ctypes.create_unicode_buffer(256)
            needed = wintypes.DWORD()
            if user32.GetUserObjectInformationW(thread_desktop, 2, name, ctypes.sizeof(name), ctypes.byref(needed)):
                if name.value != self.desktop_name:
                    self.kill()
                    raise RuntimeError("The test process left its isolated desktop: " + name.value)
                self.desktop_verified_after_init = True
        code = wintypes.DWORD()
        if not kernel32.GetExitCodeProcess(self.info.hProcess, ctypes.byref(code)):
            raise ctypes.WinError(ctypes.get_last_error())
        return None if code.value == 259 else code.value

    def kill(self):
        kernel32.TerminateProcess(self.info.hProcess, 43)

    def wait(self, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            code = self.poll()
            if code is not None:
                kernel32.CloseHandle(self.info.hProcess)
                return code
            time.sleep(0.01)
        raise TimeoutError("Test child did not exit.")


class IsolatedDesktop:
    def __enter__(self):
        self.original = user32.GetThreadDesktop(kernel32.GetCurrentThreadId())
        self.foreground_before = int(user32.GetForegroundWindow() or 0)
        self.name = "GodotHashGpu_" + str(os.getpid())
        self.desktop = user32.CreateDesktopW(self.name, None, None, 0, 0x1FF, None)
        if not self.desktop:
            raise ctypes.WinError(ctypes.get_last_error())
        if not user32.SetThreadDesktop(self.desktop):
            user32.CloseDesktop(self.desktop)
            raise ctypes.WinError(ctypes.get_last_error())
        # Never call SwitchDesktop. All child GUI and any driver/error dialogs stay
        # on this inactive desktop; the owner itself also has no WS_VISIBLE style.
        self.owner = user32.CreateWindowExW(
            0x08000080, "STATIC", "Godot hash GPU hidden owner", 0x88000000, 0, 0, 64, 64, None, None, None, None
        )
        if not self.owner:
            raise ctypes.WinError(ctypes.get_last_error())
        return self

    def pump(self):
        message = wintypes.MSG()
        while user32.PeekMessageW(ctypes.byref(message), None, 0, 0, 1):
            user32.TranslateMessage(ctypes.byref(message))
            user32.DispatchMessageW(ctypes.byref(message))

    def __exit__(self, *_):
        user32.DestroyWindow(self.owner)
        user32.SetThreadDesktop(self.original)
        user32.CloseDesktop(self.desktop)


def file_snapshot(cache):
    if not cache.is_dir():
        return {}
    return {
        path.relative_to(cache).as_posix(): {
            "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
            "size": path.stat().st_size,
            "mtime_ns": path.stat().st_mtime_ns,
        }
        for path in sorted(cache.rglob("*.cache"))
    }


def setup_project(backend, user_name=None):
    project = CASE_ROOT / "projects" / backend
    project.mkdir(parents=True, exist_ok=True)
    custom_name = user_name or ("probe-" + backend)
    project.joinpath("probe.gd").write_text(SCRIPT, encoding="utf-8", newline="\n")
    project.joinpath("project.godot").write_text(
        f'''config_version=5

[application]
config/name="Hash GPU fixture {backend}"
config/use_custom_user_dir=true
config/custom_user_dir_name="{custom_name}"

[display]
window/size/viewport_width=64
window/size/viewport_height=64
window/size/window_width_override=64
window/size/window_height_override=64
window/size/no_focus=true
window/size/borderless=true

[rendering]
shader_compiler/shader_cache/enabled=true
shader_compiler/shader_cache/hash_algorithm=2
''',
        encoding="utf-8",
        newline="\n",
    )
    return project, CASE_ROOT / "appdata" / custom_name


def execute(desktop, backend, stage, feature, project, extra=None, timeout=120):
    run = CASE_ROOT / "runs" / backend / stage
    run.mkdir(parents=True, exist_ok=True)
    result_path = run / "result.json"
    executable = FEATURE_ENGINE if feature else BASELINE_ENGINE
    method = "gl_compatibility" if backend == "opengl3" else "mobile"
    driver = backend
    args = [
        str(executable),
        "--path",
        str(project),
        "--script",
        "res://probe.gd",
        "--display-driver",
        "windows",
        "--rendering-driver",
        driver,
        "--rendering-method",
        method,
        "--audio-driver",
        "Dummy",
        "--single-window",
        "--wid",
        str(int(desktop.owner)),
        "--disable-render-loop",
        "--disable-crash-handler",
        "--verbose",
    ]
    if extra:
        args += extra
    args += ["--", str(result_path)]
    env = os.environ.copy()
    for variable, name in [("APPDATA", "appdata"), ("LOCALAPPDATA", "localappdata"), ("TEMP", "temp"), ("TMP", "temp")]:
        folder = CASE_ROOT / name
        folder.mkdir(exist_ok=True)
        env[variable] = str(folder)
    start = time.monotonic()
    timed_out = False
    with (
        run.joinpath("stdout.log").open("wb") as out,
        run.joinpath("stderr.log").open("wb") as err,
        open(os.devnull, "rb") as null,
    ):
        child = NativeChild(args, project, env, desktop, out, err, null)
        while child.poll() is None:
            desktop.pump()
            if time.monotonic() - start > timeout:
                timed_out = True
                child.kill()
                break
            time.sleep(0.02)
        code = child.wait(timeout=10)
    stdout = run.joinpath("stdout.log").read_text(encoding="utf-8", errors="replace")
    stderr = run.joinpath("stderr.log").read_text(encoding="utf-8", errors="replace")
    entry = {
        "stage": stage,
        "backend": backend,
        "exit_code": code,
        "timed_out": timed_out,
        "elapsed_seconds": round(time.monotonic() - start, 3),
        "inactive_desktop": desktop.name,
        "startup_desktop_native_explicit": True,
        "private_desktop_test_windows_observed": len(child.private_desktop_windows_seen),
        "visible_within_inactive_desktop_before_hide": len(child.visible_test_windows_seen),
        "switch_desktop_called": False,
        "result": json.loads(result_path.read_text()) if result_path.exists() else None,
        "cache_miss_lines": stdout.count("Shader cache miss"),
        "source_compilation_entries": stdout.count("Shader source compilation:"),
        "primary_cache_hits": stdout.count("Shader cache primary hit:"),
        "stderr_tail": stderr[-2500:],
    }
    run.joinpath("summary.json").write_text(json.dumps(entry, indent=2), encoding="utf-8")
    print(json.dumps(entry), flush=True)
    return entry


def main():
    global CASE_ROOT, FEATURE_ENGINE, BASELINE_ENGINE
    parser = argparse.ArgumentParser()
    parser.add_argument(
        "--engine", type=Path, required=True, help="Feature editor executable with verbose cache instrumentation."
    )
    parser.add_argument(
        "--baseline", type=Path, required=True, help="Baseline editor executable supporting the requested GPU driver."
    )
    parser.add_argument(
        "--output-dir", type=Path, required=True, help="Scratch directory; each invocation creates a unique child."
    )
    parser.add_argument("--driver", choices=["vulkan", "opengl3", "d3d12"], required=True)
    parser.add_argument("--timeout", type=float, default=120, help="Timeout in seconds for each engine process.")
    args = parser.parse_args()
    FEATURE_ENGINE = args.engine.resolve(strict=True)
    BASELINE_ENGINE = args.baseline.resolve(strict=True)
    CASE_ROOT = args.output_dir.resolve() / (time.strftime("%Y%m%d-%H%M%S") + "-" + str(os.getpid()))
    CASE_ROOT.mkdir(parents=True, exist_ok=False)
    report = {
        "isolation": "Inactive Windows desktop, never switched; hidden owner; STARTF_USESHOWWINDOW=SW_HIDE; no screenshots or user application control",
        "engine": str(FEATURE_ENGINE),
        "baseline": str(BASELINE_ENGINE),
        "driver": args.driver,
        "runs": [],
        "checks": [],
    }

    def check(name, passed, **details):
        report["checks"].append({"name": name, "passed": bool(passed), **details})

    def valid_run(run):
        return (
            run["exit_code"] == 0
            and run["result"]
            and run["result"]["rendered"]
            and run["result"]["png_roundtrip"]
            and run["result"]["driver"] == args.driver
        )

    with IsolatedDesktop() as desktop:
        for backend in [args.driver]:
            project, user = setup_project(backend)
            cache_root = user / "shader_cache"
            baseline = execute(desktop, backend, "baseline-sha256", False, project, timeout=args.timeout)
            report["runs"].append(baseline)
            check("baseline GPU pixels and PNG roundtrip", valid_run(baseline))
            if not valid_run(baseline):
                continue
            baseline_files = file_snapshot(cache_root)
            check("baseline generated SHA256 caches", len(baseline_files) > 0, count=len(baseline_files))
            sha256_warm = execute(
                desktop,
                backend,
                "feature-sha256-warm",
                True,
                project,
                ["--shader-cache-hash", "sha256"],
                timeout=args.timeout,
            )
            report["runs"].append(sha256_warm)
            check(
                "SHA256 policy reuses the existing namespace through normal cache loading",
                valid_run(sha256_warm)
                and sha256_warm["primary_cache_hits"] > 0
                and sha256_warm["source_compilation_entries"] == 0
                and file_snapshot(cache_root) == baseline_files,
                primary_hits=sha256_warm["primary_cache_hits"],
                source_compilations=sha256_warm["source_compilation_entries"],
            )
            cold = execute(
                desktop,
                backend,
                "feature-xxh128-cold",
                True,
                project,
                ["--shader-cache-hash", "xxh128"],
                timeout=args.timeout,
            )
            report["runs"].append(cold)
            cold_files = file_snapshot(cache_root)
            selected = {path: meta for path, meta in cold_files.items() if "/xxh128/" in path}
            sha256_unchanged = all(cold_files.get(path) == meta for path, meta in baseline_files.items())
            check(
                "XXH128 namespace miss uses normal source compilation",
                valid_run(cold) and cold["source_compilation_entries"] > 0,
                source_compilations=cold["source_compilation_entries"],
            )
            check(
                "XXH128 cache publication preserves original caches and pixels",
                len(selected) > 0
                and sha256_unchanged
                and cold["result"]
                and cold["result"]["pixel_sha256"] == baseline["result"]["pixel_sha256"],
                selected_files=len(selected),
                sha256_files_unchanged=sha256_unchanged,
            )
            warm = execute(
                desktop,
                backend,
                "feature-xxh128-warm",
                True,
                project,
                ["--shader-cache-hash", "xxh128"],
                timeout=args.timeout,
            )
            report["runs"].append(warm)
            warm_files = file_snapshot(cache_root)
            check(
                "warm XXH128 native cache hits without source compilation",
                valid_run(warm) and warm["primary_cache_hits"] > 0 and warm["source_compilation_entries"] == 0,
                primary_hits=warm["primary_cache_hits"],
                source_compilations=warm["source_compilation_entries"],
            )
            check(
                "warm cache and pixels unchanged",
                all(warm_files.get(path) == meta for path, meta in selected.items())
                and warm["result"]
                and cold["result"]
                and warm["result"]["pixel_sha256"] == cold["result"]["pixel_sha256"],
            )
            if selected:
                for path in selected:
                    cache_root.joinpath(path).write_bytes(b"BAD")
                corrupt = execute(
                    desktop,
                    backend,
                    "feature-corrupt-primary-recompile",
                    True,
                    project,
                    ["--shader-cache-hash", "xxh128"],
                    timeout=args.timeout,
                )
                report["runs"].append(corrupt)
                restored = file_snapshot(cache_root)
                magic = b"GLSC" if backend == "opengl3" else b"GDSC"
                restored_valid = all(
                    (cache_root / path).read_bytes()[:4] == magic and restored.get(path, {}).get("size", 0) > 12
                    for path in selected
                )
                check(
                    "corrupt primary uses normal compilation and cache saving",
                    valid_run(corrupt)
                    and corrupt["source_compilation_entries"] > 0
                    and restored_valid
                    and corrupt["result"]["pixel_sha256"] == baseline["result"]["pixel_sha256"],
                    source_compilations=corrupt["source_compilation_entries"],
                    restored_valid_format=restored_valid,
                    recovered_binary_byte_identity=all(
                        restored.get(path, {}).get("sha256") == meta["sha256"] for path, meta in selected.items()
                    ),
                )
                recovered_warm = execute(
                    desktop,
                    backend,
                    "feature-recovered-cache-warm",
                    True,
                    project,
                    ["--shader-cache-hash", "xxh128"],
                    timeout=args.timeout,
                )
                report["runs"].append(recovered_warm)
                recovered_warm_files = file_snapshot(cache_root)
                check(
                    "recovered cache is warm without rewriting or compilation",
                    valid_run(recovered_warm)
                    and recovered_warm["primary_cache_hits"] > 0
                    and recovered_warm["source_compilation_entries"] == 0
                    and all(
                        recovered_warm_files.get(path) == meta for path, meta in restored.items() if "/xxh128/" in path
                    )
                    and recovered_warm["result"]["pixel_sha256"] == baseline["result"]["pixel_sha256"],
                )
            if backend != "opengl3" and selected:
                baked = project / ".godot" / "shader_cache"
                for path in selected:
                    target = baked / path
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(cache_root / path, target)
                baked_before = file_snapshot(baked)
                _, blocked_user = setup_project(backend, "probe-" + backend + "-baked")
                blocked_user.mkdir(parents=True, exist_ok=True)
                blocked_user.joinpath("shader_cache").write_text(
                    "A file deliberately blocks the writable cache directory."
                )
                baked_run = execute(
                    desktop,
                    backend,
                    "feature-baked-xxh128-no-user-cache",
                    True,
                    project,
                    ["--shader-cache-hash", "xxh128"],
                    timeout=args.timeout,
                )
                report["runs"].append(baked_run)
                check(
                    "selected read-only baked cache works without a writable user cache",
                    valid_run(baked_run)
                    and baked_run["primary_cache_hits"] > 0
                    and baked_run["source_compilation_entries"] == 0
                    and file_snapshot(baked) == baked_before
                    and baked_run["result"]["pixel_sha256"] == baseline["result"]["pixel_sha256"]
                    and blocked_user.joinpath("shader_cache").is_file(),
                    primary_hits=baked_run["primary_cache_hits"],
                    source_compilations=baked_run["source_compilation_entries"],
                )
        report["foreground_before"] = desktop.foreground_before
    report["foreground_after"] = int(user32.GetForegroundWindow() or 0)
    check(
        "test windows observed only on the never-activated private desktop",
        all(
            run["private_desktop_test_windows_observed"] > 0
            and run["startup_desktop_native_explicit"]
            and not run["switch_desktop_called"]
            for run in report["runs"]
        ),
    )
    report["case_root"] = str(CASE_ROOT)
    report["passed"] = all(item["passed"] for item in report["checks"])
    CASE_ROOT.joinpath("report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(
        json.dumps({"report": str(CASE_ROOT / "report.json"), "passed": report["passed"], "checks": report["checks"]}),
        flush=True,
    )
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
