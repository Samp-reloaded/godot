# Content hashing integration checks

## Extending the hashing implementation

`core/crypto/hashing_algorithm.cpp` owns the immutable algorithm registry. Each
provider describes its streaming context factory, lifecycle, fast buffer hash,
canonical name, digest size and stable content-format ID. `HashingContext` and
`ContentHash` use the same registry. SHA1 remains available to hash APIs but has
no content-format ID and is rejected by content policy and serialized manifests.

Adding an algorithm requires an appended `HashType`, a provider and a new stable
format ID, plus explicit format/policy compatibility review and reference updates.
Existing IDs and digest encodings must never be reused. Format-specific limits,
such as Metal digest storage, must be reviewed before accepting the new type.
Registration does not enable an algorithm for signatures, HMAC or encryption.

Migration passes the saved and requested algorithms independently to
`ContentHash::hash_files_pair()`. It verifies the saved digest before publishing
the requested one, using the same ordered file stream and optional legacy MD5.
The full supported algorithm-pair matrix is covered by native tests; import and
export migration do not need a separate MD5-to-XXH128 implementation.

## Running the integration checks

Build a feature editor and an unmodified editor from the same starting commit.
The baseline must still use MD5 imports and PCK V4. Run from any directory:

```powershell
python tests/integration/content_hashing/run.py --engine <feature-editor.exe> --baseline <baseline-editor.exe> --output-dir <scratch-directory>
```

The runner creates a unique child directory and retains its projects, commands,
logs and `report.json`. It never opens a real project or deletes a cache. Python's
standard library is sufficient. Each engine invocation has a 180-second timeout;
`--timeout` overrides it. Native integration success exits zero. Any failed
assertion or unexpected engine exit returns nonzero and retains the failed state.

Import runs append `--quit-after 120` for both editors. This gives background
editor startup a bounded drain period: immediate `--import` exit also showed a
shutdown race in the unmodified baseline. Crash/signal exit codes are rejected,
including in scenarios that expect an ordinary command failure.

The checks use real PNG/SVG imports created by the baseline editor. They compare
every source, `.import` and imported output byte hash and nanosecond timestamp
through MD5 to XXH128 migration, old-editor reopening, legacy MD5 disable/enable,
and SHA256 to XXH128 round trips. On Windows a read handle denying replacement
forces primary-manifest publication to fail; the CLI must return nonzero and
retain that asset's previous primary manifest and legacy MD5. This test is
reported as skipped on other systems. Source changes with restored timestamps
and missing imported output must trigger real reimport rather than accepting a
new fingerprint for stale data.

The runner also checks persisted defaults for an actually empty new project,
invalid CLI arguments, GDScript hash bindings, canonical empty/ASCII/binary
vectors, UTF-8 and file/buffer parity. Runtime-created default V4 and explicit
XXH128/SHA256 V5 packs are mounted and read. Python independently parses their
headers/directories and checks payload ranges and fixed digest goldens. The
unmodified runtime must load the feature editor's default V4 pack.

Procedural images are created at runtime and saved through `ResourceSaver` in
both `.res` and `.tres` form. The runner checks their actual file/buffer hashes,
independently verifies MD5/SHA256 in Python, and reloads each resource through
`ResourceLoader` to compare every pixel byte.

Add `--benchmark` to record three elapsed-time samples per hashing case in
`benchmark.json`: MD5/SHA256/XXH128 over a warmed 1 MiB buffer, SHA256+MD5 and
XXH128+MD5 buffer calls, and warmed 8 MiB file hashing. This measures public APIs;
the dual buffer cases make separate calls and do not measure the fused internal
file reader. Timings have no pass/fail speed threshold. Shader startup/cache
timing requires a separate run with a real GPU renderer; this headless harness
does not measure shader compilation or claim startup performance improvement.

## C# smoke fixture

The runner emits `<workspace>/mono-fixture`; it records this check as `not_run`.
Supply `--godot-sdk-version` if the rebuilt package version differs from
`4.8.0-beta`. Build and run that fixture using the feature Mono editor and its
matching rebuilt local SDK/GodotSharp packages, not a stock package with the
same version number:

```powershell
dotnet build <workspace>/mono-fixture/ContentHashSmoke.csproj --source <rebuilt-local-nupkgs-directory>
& <feature-mono-editor.exe> --headless --path <workspace>/mono-fixture
```

A passing run prints `CONTENT_HASH_CSHARP_OK` and exits zero. The fixture checks
generated enum/static/file/PCK bindings and the manual string extensions. It
creates only a unique `user://content-hash-smoke/<guid>` directory. Native
integration success does not claim that this separate managed gate passed.

## Windows GPU shader-cache checks

Run the GPU fixture separately for each driver supported by both executables:

```powershell
python tests/integration/content_hashing/shader_gpu.py --engine <feature-editor.exe> --baseline <baseline-editor.exe> --output-dir <scratch-directory> --driver vulkan
python tests/integration/content_hashing/shader_gpu.py --engine <feature-editor.exe> --baseline <baseline-editor.exe> --output-dir <scratch-directory> --driver opengl3
python tests/integration/content_hashing/shader_gpu.py --engine <feature-editor.exe> --baseline <baseline-editor.exe> --output-dir <scratch-directory> --driver d3d12
```

The standard-library Windows runner creates a private desktop and passes it
explicitly to native `CreateProcessW`. It never calls `SwitchDesktop`. All test
windows and any native error dialogs remain on that inactive desktop, away from
the user's applications. A hidden owner and `SW_HIDE` startup flag are also used.
The runner enumerates the private desktop to verify that test windows were
created there; it does not capture the desktop, control a running game, or open
a user's project. `APPDATA`, `LOCALAPPDATA`, `TEMP` and `TMP` are redirected into
the unique scratch workspace.

The fixture uses the Mobile renderer for Vulkan/D3D12 and the Compatibility
renderer for OpenGL. It renders a generated red/blue shader into a SubViewport,
checks actual GPU pixel values and a PNG round trip, then verifies SHA256 legacy
cache promotion, a stable XXH128 warm run, and recovery after corrupting only
its own XXH128 cache files. RenderingDevice runs also verify read-only baked
legacy caches while a file deliberately blocks the writable user-cache path.
That last case intentionally logs the inability to create a user cache.

The feature editor must contain the verbose cache-hit/source-compilation
instrumentation. Missing instrumentation fails the checks instead of counting
an unobserved compiler as zero. Legacy and warm runs must report actual native
cache hits with zero source compilations. Warm runs must not rewrite the cache.
OpenGL program binaries may be regenerated with different bytes by the driver;
recovery therefore checks the cache format, GPU output, and a subsequent stable
warm run rather than requiring byte-identical regenerated binaries.

If the baseline does not support a driver, use a driver-enabled feature editor
as `--baseline` for that run. The seed project explicitly selects SHA256. Such
a run verifies SHA256-to-XXH128 migration on that driver, and is distinguished
from the separate unmodified-editor compatibility gate by the recorded engine
paths. Mono editors require their matching GodotSharp assemblies and native
driver dependencies alongside the executable.

Every engine invocation has a 120-second timeout, configurable with `--timeout`.
Each run retains engine logs, GPU results, cache files, and `report.json` in a
unique child directory. Failed assertions return nonzero. These runs verify
cache correctness and reuse; their wall-clock times are not a controlled
startup-performance benchmark, and Windows results do not validate Metal.

## Cold command-line migration

Run migration with a fresh editor profile and without a shutdown drain period:

```powershell
python tests/integration/content_hashing/cold_cli.py --engine <feature-editor.exe> --baseline <baseline-editor.exe> --output-dir <scratch-directory> --iterations 5
```

Each iteration isolates the editor profile and temporary directories, imports a
project with the baseline, then runs the feature editor's ordinary `--import`
migration. It verifies a clean exit, unchanged asset/output bytes and timestamps,
and independently checks the new manifest and compatible MD5. The final warm
`--import` must also exit successfully. Only the baseline uses the drain period
described above.

## Mono release exports

After building the C# smoke fixture, exercise real exports and release runtimes:

```powershell
python tests/integration/content_hashing/export_mono.py --engine <feature-mono-editor.exe> --template <feature-mono-release-template.exe> --baseline <baseline-editor.exe> --fixture <built-mono-fixture> --output-dir <scratch-directory> --nuget-packages <isolated-nuget-cache> --dotnet-home <isolated-dotnet-home> --nuget-config <local-feed-nuget-config>
```

The runner exports project-default V5/XXH128 and legacy V4 packs, independently
checks their payload digests, runs both release applications and checks the
effective exported shader policy while preserving the source project's settings.
The baseline must mount the exported V4 pack. This headless gate checks policy
propagation and managed release bindings; native GPU shader baking requires its
own platform checks.

## Asset hashing benchmarks

Generate deterministic PNG textures and GLB meshes of exactly 5, 50 and 100 KiB,
1 MiB and 10 MiB, then compare native MD5, SHA256 and XXH128:

```powershell
python tests/integration/content_hashing/benchmark.py --engine <feature-editor.exe> --output-dir <scratch-directory> --build-description "Windows x86_64 Mono editor, MSVC, dev_mode=yes, optimize=speed_trace"
```

The runner validates the file structures independently in Python and loads every
asset with Godot before timing. Almost all file bytes contain actual pixel or
mesh data. It measures both preloaded buffers and warmed files, with adaptive
iterations, warm-up and seven timed blocks per case. The output includes raw
samples, median/p10/p90 timings, throughput, fixture checksums, CPU/OS, executable
identity and build description in `report.json`, `results.csv` and an MR-ready
`results.md` table. Keep these outputs together when publishing measurements.

Use `--prepare-only` to generate fixtures without running the engine. Optional
`--dual-md5` cases compare separate SHA256/XXH128 and MD5 API calls; these do not
measure the internal fused reader. Timing does not include texture/model decode,
cold disk I/O, import, editor startup or shader compilation. Results have no
fixed performance threshold and should be remeasured for the target build and
hardware.
