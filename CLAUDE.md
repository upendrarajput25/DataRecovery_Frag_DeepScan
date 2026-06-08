# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

A Windows-only (x64) C++17 console application for forensic deep-scan data recovery. It carves both **continuous** and **heavily fragmented** files off raw physical drives, logical volumes, or disk image files. The overriding design priority is **recovery rate (up to 100%)**; performance is secondary; **bounded memory** (RAM never scales with disk size) is non-negotiable. See `ARCHITECTURE.md` for the full design contract and `prompt.md` for the original requirements.

> **Doc drift:** `ARCHITECTURE.md` is marked "Phase 1 — design only" and its phase roadmap describes most code as "Pending." This is stale — the engine, all 25 plugins, the CLI, and the test suite are fully implemented. Trust the code over the roadmap, but treat the design principles (sections 1–7) as the binding contract.

## Build & test

The project is Windows/MSVC only. `CMakeLists.txt` raises a `FATAL_ERROR` on non-Windows platforms (it uses `CreateFileW`, `\\.\PhysicalDriveN`, OVERLAPPED I/O). There is no way to build or run on Linux/macOS.

```bat
REM One-shot build of both Debug and Release (auto-detects VS2019 via vswhere):
build_windows.bat
REM Outputs:
REM   build_debug\bin\Debug\DataRecoveryDeepScan.exe
REM   build_release\bin\Release\DataRecoveryDeepScan.exe
```

Manual CMake (mirrors CI — uses the NMake generator to avoid MSBuild PATH quirks; run from a `vcvars64` shell):

```bat
cmake -S . -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release -DDATARECOVERY_WARNINGS_AS_ERRORS=ON
cmake --build build --config Release
ctest --test-dir build --build-config Release --output-on-failure
```

Tests are a single executable (`DataRecoveryTests`) using a tiny home-grown framework in `tests/test_main.cpp` — **no GoogleTest/Catch**. To add a test, write a `DR_TEST(name) { ... }` block with `DR_REQUIRE` / `DR_REQUIRE_EQ` assertions; it self-registers via a static initializer. To run one case, there is no filter flag — run `DataRecoveryTests.exe` and read the per-case output, or temporarily comment out others.

CI (`.gitlab-ci.yml`) runs Debug and Release on GitLab SaaS Windows runners, both with `WARNINGS_AS_ERRORS=ON`. Keep the build warning-clean (`/W4` plus many promoted warnings) or the pipeline fails.

### Key CMake options

- `DATARECOVERY_CXX20=ON` — build against C++20 (`std::span`) instead of C++17 (hand-rolled `Span`).
- `DATARECOVERY_ENABLE_AVX2=ON` (default) — permit AVX2 intrinsics; actual use is gated at runtime via CPUID (`src/utils/CpuId.cpp`).
- `DATARECOVERY_BUILD_PLUGINS_AS_DLL=OFF` (default) — all 25 plugins compile into one static lib (`DataRecovery_plugins_static`) linked with `/WHOLEARCHIVE` so the self-registration static initializers survive `/OPT:REF`. The `ON` path (DLL-per-plugin) is stubbed, not implemented.

## Architecture (the parts that span files)

Dependency direction is strictly **downward**: App → Orchestration → (I/O · Plugin · State) → Utilities. The plugin layer never calls the engine.

**The two-stage pipeline** — one unified entry point `DeepScanEngine::DeepScan(opts, callback)` (`src/core/DeepScanEngine.cpp`, declared in `include/DataRecovery/core/DeepScanEngine.h`):

- **Stage 1 — `CarverStage1`** (`src/recovery/`): sequential, near-disk-bandwidth scan in `block_size` chunks. Per block: zero-block elimination (SIMD all-zero test → mark USED, skip) → signature scan → continuous files stream straight to disk; files whose header is found but body isn't contiguous become entries in `FragmentedFilesList` with their first block marked USED. Embarrassingly parallel by block range.
- **Stage 2 — `FragmentAssemblerStage2`** (`src/recovery/`): for each fragmented file, **bi-directional proximity search** over `BlockTracker.unused_ranges()` (must be ascending — enforced before Stage 2). Searches outward from the first block (nearest candidates first), validates each candidate via the file's parser, widens the search band (`delta *= 2`) on misses, and gives up (saves `.partial`) only when the whole disk is exhausted. One worker per fragmented file via `ThreadPool`.

**The plugin system is the core extension point.** Every file type is one `IFilePlugin` (in `src/plugins/<type>/<Type>Plugin.cpp`, header in `include/DataRecovery/plugins/<type>/`). A plugin exposes:
- `IFileCarver` (Stage 1): fast `detect(bytes, offset)` over raw bytes returning a `DetectResult` with a **confidence score, not a boolean**.
- `IFileParser` (Stage 2): structural `validate_fragment(...)` returning a `Validation` with status `Accept | Reject | Maybe` + confidence. `Maybe` is what enables high fragmented-recovery rates — a fragment wrong in isolation can be accepted once neighbours arrive. Parser state lives in a per-file `ParserContext` the plugin subclasses.

Interfaces are in `include/DataRecovery/plugin/` (`IFilePlugin.h`, `IFileCarver.h`, `IFileParser.h`, `Common.h` for the shared structs like `Signature`/`Validation`/`DetectResult`).

**Confidence-over-boolean (principle P1)** runs through the whole design: carvers and parsers report scores; Stage 2 can override Stage 1; nothing is discarded merely because validation "looks wrong."

**Single source of truth for USED blocks (P6):** one `BlockTracker` (`src/recovery/BlockTracker.cpp`), backed by a **sorted interval set, not a bitmap** — memory is O(distinct used regions), not O(disk size). All readers/writers consult it. Snapshots persist for resume.

**Memory discipline (P2):** recovered file bodies are **never buffered** — on `Accept` the engine streams the block to disk via `OutputWriter` and forgets it. The only bounded large consumer is the byte-capped `LRUCache` (`include/DataRecovery/io/LRUCache.h`, default 256 MiB) plus in-flight parser contexts.

**Shared format walkers** in `src/plugins/_shared/` (`ZipWalker`, `RiffWalker`, `IsoBmffWalker`) are reused across related plugins (docx/xlsx/pptx/zip; webp/avi/wav; mp4/mov). They are internal helpers, **not** part of the plugin ABI.

## Adding a new file-type plugin

This must require **zero edits to engine code** (principle P3). Procedure:

1. Create `src/plugins/<type>/<Type>Plugin.cpp` (+ header under `include/DataRecovery/plugins/<type>/`) implementing `IFilePlugin`, `IFileCarver`, `IFileParser`. Put the class definitions in namespace `DataRecovery::plugins::<type>`. Use `PdfPlugin.cpp` (simple, text-ish) and `Mp4Plugin.cpp` (complex, container) as the two reference templates.
2. At file scope **inside the plugin namespace**, add `DATARECOVERY_REGISTER_PLUGIN(<Type>Plugin)` — a static initializer that registers the plugin with `PluginManager` before `main()`. (Use `DATARECOVERY_REGISTER_PLUGIN_NAMED` if the unqualified name would collide.)
3. Add the `.cpp` to `DR_PHASE4_PLUGIN_SOURCES` (and the header to `DR_BUILTIN_PLUGIN_HEADERS`) in `src/plugins/CMakeLists.txt`.
4. Build. The `/WHOLEARCHIVE` link option keeps the registration symbol alive.

The `plugin_registry_has_25` test asserts all 25 expected `type_id`s are registered — update it if you intentionally change the built-in set.

## Conventions

- **Namespace:** everything is under `DataRecovery` (sub-namespaces `DataRecovery::app`, `DataRecovery::plugins::<type>`). Macros, ABI symbols, and CMake variables use the `DATARECOVERY_` / `DR_` prefix.
- **Types:** code uses `byte` and `ByteView` (the `Span`/`std::span` alias) from `include/DataRecovery/utils/Common.h` rather than raw `char*`/`size_t` pairs. Functions return a `Status` enum, not exceptions, on the engine paths.
- **Logging:** the `Logger` (`src/utils/Logger.cpp`) is **always on in both Debug and Release** (principle P7 — no silent failure). It writes `LOG_YYYYMMDD_HHMMSS.log`, rotates at 5 MiB, keeps at most 2 files. Use the `DATARECOVERY_LOG_*` macros (lazy-formatted).
- **Progress:** `DeepScan()` must fire one final callback at exactly `100.0` at the end of the scan, even if periodic reporting is off — this is a hard requirement, don't remove it.
- **Determinism (P5):** same input + same thread count + same seed → same recovered set. Don't introduce unseeded randomness or order-dependent parallelism into the recovery path.
