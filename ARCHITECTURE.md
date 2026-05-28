# DataRecovery Forensic Deep Scan & Data Recovery — Architecture

**Status:** Phase 1 — design only. No implementation in this document.
**Target:** Windows x64, Visual Studio 2019, C++17 (C++20 opt-in), CMake.

This document is the contract for everything that follows. The recovery rate
goal (up to 100%) drives every architectural decision; performance is
secondary; memory-bounded operation is non-negotiable.

---

## 1. Design Principles

| # | Principle | Consequence |
|---|-----------|-------------|
| P1 | **Recovery first.** Never discard data because validation is "probably wrong." | Parsers report a confidence score, not a boolean. Stage 2 can override Stage 1 decisions. |
| P2 | **Bounded memory.** Total RAM never scales with disk size. | LRU cache is byte-capped; recovered files stream to disk on validation; bitmaps are interval-encoded. |
| P3 | **Pluggable everything.** A new file type means new files, never edits to the engine. | Engine talks only to `IFilePlugin`. Plugins self-register via static initializer (built-in) or `DataRecoveryCreatePlugin` export (DLL). |
| P4 | **Stage 1 must be cheap; Stage 2 may be expensive.** Stage 1 is sequential, near disk-bandwidth speed. Stage 2 is per-file, search-heavy. | Different threading models, different I/O patterns, different cache profiles. |
| P5 | **Determinism over cleverness.** Same input → same recovered set. | All randomness, ordering, and parallelism is reproducible given a seed and thread count. |
| P6 | **Single source of truth for "USED" blocks.** | One `BlockTracker`, all readers/writers consult it before reading or writing. |
| P7 | **No silent failure.** Every block that yields nothing recoverable is logged with reason. | Logger is always-on, in Debug *and* Release. |

---

## 2. Layered Architecture

```
┌─────────────────────────────────────────────────────────────────────┐
│                     APPLICATION LAYER                               │
│   main.cpp · ConsoleUI · ArgParser   (renders progress, ETA, etc.)  │
└──────────────────────────────┬──────────────────────────────────────┘
                               │ ProgressCallback
┌──────────────────────────────▼──────────────────────────────────────┐
│                    ORCHESTRATION LAYER                              │
│              DeepScanEngine::DeepScan()                             │
│  ┌─────────────────────────┬───────────────────────────────────┐    │
│  │   CarverStage1          │   FragmentAssemblerStage2         │    │
│  │   (continuous)          │   (proximity-based fragmented)    │    │
│  └─────────────────────────┴───────────────────────────────────┘    │
└──────────┬─────────────────┬───────────────────┬────────────────────┘
           │                 │                   │
┌──────────▼──────┐  ┌───────▼────────┐  ┌───────▼────────────────┐
│   I/O LAYER     │  │  PLUGIN LAYER  │  │   STATE LAYER          │
│                 │  │                │  │                        │
│  DiskReader     │  │ PluginManager  │  │  BlockTracker          │
│  LRUCache       │  │ IFilePlugin    │  │  FragmentedFilesList   │
│  BlockSize      │  │ IFileCarver    │  │  OutputWriter          │
│   Detector      │  │ IFileParser    │  │  ProgressReporter      │
│  AsyncReader    │  │ Signature      │  │                        │
│   (overlapped)  │  │  Scanner       │  │                        │
└──────────┬──────┘  └───────┬────────┘  └────────────────────────┘
           │                 │
┌──────────▼─────────────────▼───────────────────────────────────────┐
│                    UTILITY LAYER                                    │
│   Logger · ThreadPool · SystemTime · CpuId · ErrorCodes · Span      │
└─────────────────────────────────────────────────────────────────────┘
```

Direction of dependency is strictly **downward**. The plugin layer never
calls the orchestration layer; the orchestration layer never reaches into
the I/O layer except through small, typed handles.

---

## 3. Module Reference

### 3.1 I/O Layer

#### `DiskReader`
Thin RAII wrapper around `CreateFileW` for three input flavours:

| Input form                    | Win32 path                     |
|-------------------------------|--------------------------------|
| Physical drive (e.g. drive 0) | `\\.\PhysicalDrive0`           |
| Logical volume (e.g. C:)      | `\\.\C:`                       |
| Disk image file               | `D:\path\to\image.dd`          |

Opened with `FILE_SHARE_READ | FILE_SHARE_WRITE`,
`OPEN_EXISTING`, and `FILE_FLAG_NO_BUFFERING | FILE_FLAG_RANDOM_ACCESS`.
Sector-aligned reads only; the cache layer above handles unaligned
sub-block requests.

Key methods (implementation in Phase 2):
```
Open(path) / Close()
GetTotalSize() -> uint64_t
GetSectorSize() -> uint32_t       (IOCTL_DISK_GET_DRIVE_GEOMETRY_EX)
GetGeometry()                     (heads, cylinders, sectors)
ReadAt(offset, dst, len) -> bytes_read       // synchronous
ReadAtAsync(offset, dst, len, OVERLAPPED&)   // overlapped I/O
```

#### `LRUCache<Block>`
Block-keyed LRU keyed by `(block_id, block_size)`. Backed by a doubly
linked list + `unordered_map` for O(1) get/put. Capacity is **bytes**, not
entries — so one cache works for whatever block size the detector picks.
Default cap: 256 MiB, configurable on the CLI.

Thread-safety: `std::shared_mutex`. Reads share, evictions take the
exclusive lock. Pinned blocks (Stage 2 fragment candidates) cannot be
evicted while a parser holds them.

#### `BlockSizeDetector`
Auto-detects the optimal carving block size by:
1. Reading `N` (~64 MiB) from a few sample regions of the device.
2. For each candidate size in `{512, 1024, 2048, 4096, 8192, 16384,
   32768, 65536}`, counting how many distinct file headers (delegated to
   `PluginManager::scanForAnyHeader`) fall on size-aligned offsets.
3. Picking the size that maximises aligned-hit density and matches the
   reported sector size as a floor.

Heuristic only — the user can override with `--block-size`.

#### `AsyncReader` (Stage 1 streaming)
Wraps an array of OVERLAPPED requests so Stage 1 can keep the disk
queue full while parsers run on previously-read blocks. Uses
`GetOverlappedResult` with completion events and a small ring buffer.

---

### 3.2 Plugin Layer

This is the heart of the design. Adding the 26th file type must require
zero edits to engine code.

#### Interfaces

```
IFilePlugin                     // describes a file type
  ├─ const char*  type_id()              // "pdf", "mp4", ...
  ├─ const char*  default_extension()    // ".pdf"
  ├─ Signatures   signatures()           // headers + footers + offsets
  ├─ Capabilities capabilities()         // CONTINUOUS | FRAGMENTED | BOTH
  ├─ unique_ptr<IFileCarver>  make_carver()
  └─ unique_ptr<IFileParser>  make_parser()

IFileCarver                     // Stage 1: fast, sees raw bytes
  ├─ DetectResult detect(span<const byte> buf, uint64_t abs_offset)
  ├─ size_t       header_min_size()      // bytes required to confirm
  └─ optional<uint64_t> predict_size(span<const byte> hdr)  // if known

IFileParser                     // Stage 2: structural, can be slow
  ├─ Validation validate_fragment(span<const byte> candidate,
  │                                ParserContext& ctx)
  ├─ bool       is_complete(ParserContext& ctx)
  ├─ Hint       predict_next(ParserContext& ctx)   // "expects 4 KiB at +X"
  └─ void       reset(ParserContext& ctx)
```

`ParserContext` is per-file recovery state: how many fragments accepted
so far, current logical offset inside the file, partially-consumed
checksum/CRC accumulators, etc. The parser owns it; the engine stores it
opaquely.

`Validation` returns a confidence score in `[0.0, 1.0]` plus a status:
`ACCEPT`, `REJECT`, `MAYBE` (re-evaluate after more fragments). This is
what makes 100% recovery achievable on heavily fragmented files —
fragments that look wrong in isolation can still be accepted if they
become consistent once neighbouring fragments arrive.

#### `PluginManager`

```
register(unique_ptr<IFilePlugin>)
load_dll(path)                          // calls DataRecoveryCreatePlugin export
plugins_for_signature(span<const byte>) -> vector<IFilePlugin*>
plugin_by_type(string_view)             -> IFilePlugin*
all_plugins()                           -> range
```

**Built-in plugins** register themselves via a `DATARECOVERY_REGISTER_PLUGIN`
macro that places a static initialiser in an inline namespace. The
linker keeps them because each plugin TU is referenced from a generated
`builtin_plugins.cpp`.

**External plugins** are DLLs exporting a single C ABI function:

```c
extern "C" __declspec(dllexport)
DataRecovery::IFilePlugin* DataRecoveryCreatePlugin(uint32_t DataRecovery_abi_version);
```

The manager scans `<exe-dir>/plugins/*.dll`, loads each, and verifies
ABI compatibility before registering.

#### `SignatureScanner`
SIMD-accelerated multi-pattern matcher used by every carver. Two modes:

- **AVX2 path** — packs up to 32 bytes per cycle through `_mm256_cmpeq_epi8`
  + `_mm256_movemask_epi8`, then verifies hits with the full pattern.
- **Scalar fallback** — Boyer-Moore-Horspool. Selected at runtime via
  CPUID.

The scanner is stateless and reentrant: every Stage 1 worker thread holds
its own instance.

---

### 3.3 State Layer

#### `BlockTracker` — single source of truth for USED/UNUSED
Backed by a **sorted interval set** (red-black-tree-backed, like
`std::set<Range>`), not a flat bitmap. Reasoning: a 4 TB disk at 4 KiB
blocks is 1 GB of bitmap; an interval set typically uses MiBs because
"used" regions tend to be large and contiguous (especially after Stage 1
zero-block elimination collapses huge null swaths into one interval).

Operations:
```
mark_used(range)            // O(log n) merge
is_used(block_id) -> bool
unused_ranges() -> sorted vector<Range>     // ascending — Stage 2 input
unused_count() / total_count()
```

A snapshot can be persisted to `state/blocktracker.bin` so a scan can be
resumed.

#### `FragmentedFilesList`
Holds the in-progress files identified by Stage 1 but not completed.

Per entry:
```
file_id                 monotonic uint64
type_id                 e.g. "mp4"
plugin                  IFilePlugin*
first_block             uint64 (already marked USED)
header_size             bytes
declared_total_size     optional<uint64>   // if known from header
parser_context          opaque, owned here
partial_path            "C:\out\<id>_<type>.partial"
fragments_accepted      vector<{abs_offset, length, logical_offset}>
state                   IN_PROGRESS | COMPLETE | OVERWRITTEN_PARTIAL
```

The list is the **only** thing handed to Stage 2; Stage 2 is otherwise
stateless.

#### `OutputWriter`
Streams bytes to a per-file `HANDLE` opened with `FILE_FLAG_SEQUENTIAL_SCAN`.
On `IFileParser::is_complete == true`, the partial file is renamed to its
final name. On scan abort, partial files are left in place with a
`.partial` extension.

#### `ProgressReporter`
Threaded periodic dispatcher (default: 4 Hz). Aggregates:
- `blocks_processed`, `total_blocks` → progress %
- `files_recovered_complete`, `files_recovered_partial`
- `bytes_streamed`, `bytes_per_second_ema`
- `eta_seconds` = `(total_blocks - blocks_processed) / blocks_per_second_ema`
- `current_phase` ∈ { Detect, Stage1, Stage2, Finalise }

Calls `ProgressCallback(const ProgressInfo&)` on a dedicated thread so
the UI cannot stall the engine. **At end of `DeepScan()`, the engine
forces one final callback with `progress = 100.0`** as required.

---

### 3.4 Orchestration Layer

#### `DeepScanEngine::DeepScan(opts, ProgressCallback)`

Single unified entry point. Pseudo-flow:

```
DeepScan(opts, cb):
    Logger::init(opts.log_dir)

    disk = DiskReader::open(opts.input_path)
    block_size = BlockSizeDetector::detect(disk, plugin_manager)
    cache = LRUCache(opts.cache_bytes)
    tracker = BlockTracker(disk.total_blocks(block_size))
    frag_list = FragmentedFilesList()
    progress = ProgressReporter(cb, tracker)

    // -------- Stage 1 --------
    progress.set_phase(Stage1)
    CarverStage1(disk, cache, tracker, frag_list,
                 plugin_manager, output_writer, progress).run()

    // -------- Stage 2 --------
    progress.set_phase(Stage2)
    FragmentAssemblerStage2(disk, cache, tracker, frag_list,
                            plugin_manager, output_writer, progress).run()

    // -------- Finalise --------
    progress.set_phase(Finalise)
    output_writer.flush_all()
    progress.force_complete()       // <-- mandatory 100% callback
    Logger::flush()
```

#### `CarverStage1` (Stage 1 — continuous + zero elimination)

For each contiguous range of disk in `block_size` chunks:
1. **Read** through `LRUCache` (read-ahead is async).
2. **Zero-block test** — SIMD `_mm256_testz_si256` over the whole block;
   if all zero, `tracker.mark_used(block)` and skip.
3. **Signature scan** — `SignatureScanner` runs all registered carver
   patterns over the block.
4. For each carver hit:
   - If the carver predicts a known size and the bytes immediately
     following are intact and `IFileParser::is_complete` returns true →
     **continuous file**: stream to `OutputWriter`, mark all its blocks
     USED, log success, update progress.
   - Otherwise → **fragmented candidate**: stream the header bytes to a
     `.partial` file, push an entry into `FragmentedFilesList`, mark
     the first block USED.
5. Update progress callback as blocks are marked USED.

Stage 1 is **embarrassingly parallel by block range**. The engine
splits the device into `N` contiguous spans (one per worker thread);
each thread owns its own `SignatureScanner` and a slice of the cache.
The `BlockTracker` and `FragmentedFilesList` are the only shared
structures, both lock-protected. `OutputWriter` is per-file and
single-producer.

#### `FragmentAssemblerStage2` (Stage 2 — proximity search)

Inputs: `FragmentedFilesList`, `BlockTracker.unused_ranges()` (sorted
ascending — this ordering is enforced before Stage 2 starts).

Per fragmented file `F` with first block `b0` and current logical size
`s`:

```
delta = block_size                    // expand outward
last_progress = now()

while not F.parser.is_complete():
    upward   = unused_ranges ∩ [b0 - delta, b0)         // descending
    downward = unused_ranges ∩ [b0 + s,  b0 + s + delta) // ascending

    # Try the *nearest* candidates first.
    for candidate in interleave(upward, downward):
        block = read_through_cache(candidate)
        if is_zero(block): continue        # never a fragment payload

        v = F.plugin.parser.validate_fragment(block, F.ctx)

        if v.status == ACCEPT:
            output_writer.append(F, block, v.logical_offset)
            tracker.mark_used(candidate)
            s += block_size
            last_progress = now()
            break                           # restart proximity scan
        elif v.status == MAYBE:
            F.ctx.stash(candidate, block)   # might be accepted later

    else:
        # Both directions in this band yielded nothing.
        if delta < disk.size():
            delta *= 2                       # widen and retry
            continue
        else:
            mark_overwritten(F)              # save as .partial, stop
            break
```

Multi-threading: each fragmented file is handled by one worker
(parsers are stateful and not generally reentrant on the same context).
Multiple files run concurrently, bounded by `ThreadPool` size. Reads go
through the shared `LRUCache`; writes through per-file `OutputWriter`s.

The "interleave nearest" iteration above is what gives the bi-directional
proximity search its real-world recovery rate: on most filesystems,
fragments of the same file live within a few cylinder groups of each
other, so the nearest unused candidates dominate the hit rate.

---

### 3.5 Utilities

#### `Logger`
- **Always on** in Debug *and* Release.
- Singleton, lazy-initialised, thread-safe (`std::mutex` over a
  `std::ofstream` + a fixed-size async ring; the I/O thread drains it).
- File naming: `LOG_YYYYMMDD_HHMMSS.log`. Timestamp source is local
  system time at `Logger::init()` time.
- **Rotation:** when the active file exceeds **5 MiB**, it is closed and
  a new one opened (with a fresh timestamp). At all times **at most 2
  log files** are kept on disk; older ones are deleted.
- Levels: `TRACE | DEBUG | INFO | WARN | ERROR | CRITICAL`. Default
  Release threshold: `INFO`. Debug: `DEBUG`.
- Macros (`DATARECOVERY_LOG_INFO(fmt, ...)`) capture file/line/function and
  format lazily so disabled levels cost ~1 atomic load.

#### `ThreadPool`
Stock fixed-size pool with a lock-free MPMC queue (or `moodycamel`-style
chunked queue, decided in Phase 4). Default size: `hardware_concurrency()`.
Workers steal nothing — Stage 1 partitions explicitly, Stage 2 enqueues
one task per fragmented file.

#### `SystemTime / CpuId / Span / ErrorCodes`
Small free-function utilities. `Span` is `std::span` on C++20 builds and
a hand-rolled view on C++17.

---

## 4. Pluggable Architecture — How a New File Type Is Added

Adding a hypothetical `.DataRecovery` file type:

1. Create `src/plugins/DataRecovery/DataRecoveryPlugin.cpp` implementing `IFilePlugin`,
   `IFileCarver`, `IFileParser`.
2. Append `DataRecovery` to `DATARECOVERY_PLUGIN_NAMES` in the top-level `CMakeLists.txt`.
3. Drop `DATARECOVERY_REGISTER_PLUGIN(DataRecoveryPlugin)` at file scope inside the .cpp.
4. Build.

That is the **entire** procedure. No engine source is touched. For an
external (DLL) plugin, replace step 2 with: build a separate DLL that
exports `DataRecoveryCreatePlugin` and drop it next to the executable.

---

## 5. The 25 Built-in File Types

Each plugin owns exactly one Stage 1 carver and one Stage 2 parser. The
table below summarises the strategy; full per-type design is delivered
incrementally in Phases 2–4.

| #  | Type  | Header signature                          | Footer / End marker     | Container       | Stage 1 carver focus                              | Stage 2 parser strategy                                                    |
|----|-------|-------------------------------------------|-------------------------|-----------------|--------------------------------------------------|----------------------------------------------------------------------------|
| 1  | pdf   | `%PDF-1.`                                 | `%%EOF`                 | linear          | header + locate first xref                       | walk xref table, validate object/stream offsets, accept by reachability    |
| 2  | docx  | `PK\x03\x04` + `word/document.xml`        | `PK\x05\x06`            | ZIP (OOXML)     | ZIP LFH whose path begins `word/`                | ZIP central directory walker + OOXML schema sniff                          |
| 3  | xlsx  | `PK\x03\x04` + `xl/workbook.xml`          | `PK\x05\x06`            | ZIP (OOXML)     | ZIP LFH whose path begins `xl/`                  | as docx, distinct content paths                                            |
| 4  | pptx  | `PK\x03\x04` + `ppt/presentation.xml`     | `PK\x05\x06`            | ZIP (OOXML)     | ZIP LFH whose path begins `ppt/`                 | as docx, distinct content paths                                            |
| 5  | csv   | n/a (text)                                | n/a                     | text            | delimiter density + line-length consistency      | column-count stability across N lines, encoding sniff (UTF-8 / cp1252)     |
| 6  | jpg   | `FF D8 FF` + APP marker                   | `FF D9`                 | JFIF/EXIF       | SOI marker at offset 0                           | walk markers (APP/DQT/DHT/SOS), entropy-coded scan well-formed             |
| 7  | png   | `89 50 4E 47 0D 0A 1A 0A`                 | `IEND` chunk            | chunked         | magic at offset 0                                | walk chunks (`IHDR…IEND`), per-chunk CRC32                                 |
| 8  | gif   | `GIF87a` / `GIF89a`                       | `0x3B`                  | blocks          | magic at offset 0                                | LSD + GCT + image descriptors + LZW sub-block sizes                        |
| 9  | webp  | `RIFF????WEBP`                            | RIFF length closes      | RIFF            | RIFF + `WEBP` FourCC                             | RIFF chunk walker, VP8/VP8L/VP8X validation                                |
| 10 | svg   | `<?xml` or `<svg`                         | `</svg>`                | XML             | XML decl or `<svg` token                         | XML well-formedness + SVG namespace check                                  |
| 11 | mp4   | `....ftyp` at offset 4                    | n/a (atom-bounded)      | ISO BMFF atoms  | `ftyp` box                                       | walk boxes (`moov`, `mdat`, `trak`); validate box sizes recursively        |
| 12 | mov   | `....ftyp` / `....moov`                   | n/a (atom-bounded)      | ISO BMFF atoms  | `ftyp` or `moov`                                 | as mp4, with mov-specific atom set                                         |
| 13 | avi   | `RIFF????AVI `                            | RIFF length closes      | RIFF            | RIFF + `AVI ` FourCC                             | RIFF walker (`hdrl`, `movi`, `idx1`)                                       |
| 14 | mp3   | `ID3` or `FF Fx`                          | n/a (frame-based)       | frame stream    | ID3v2 tag or MPEG sync word                      | walk frames, validate frame headers + bitrate consistency                  |
| 15 | wav   | `RIFF????WAVE`                            | RIFF length closes      | RIFF            | RIFF + `WAVE` FourCC                             | `fmt ` + `data` chunk validation                                           |
| 16 | html  | `<!DOCTYPE html` / `<html`                | `</html>`               | text            | doctype or `<html` token                         | tag-balanced parse, well-known tag whitelist                               |
| 17 | css   | n/a (text)                                | n/a                     | text            | selector + `{` density heuristic                 | tokenizer + balanced braces + at-rule sanity                               |
| 18 | js    | n/a (text)                                | n/a                     | text            | keyword/identifier density                       | lightweight tokenizer + balanced delimiters; fallback: UTF-8 + ASCII ratio |
| 19 | json  | `{` or `[` (after whitespace)             | matching `}` / `]`      | text            | first non-WS = `{` or `[`                        | recursive-descent parse to EOF                                             |
| 20 | py    | n/a (text)                                | n/a                     | text            | `def` / `import` / `class` density               | indentation consistency + valid Python tokens; reject mixed tabs/spaces    |
| 21 | zip   | `PK\x03\x04`                              | `PK\x05\x06` (EOCD)     | archive         | LFH magic                                        | walk LFH → CDFH → EOCD; per-file CRC32 if present                          |
| 22 | rar   | `Rar!\x1A\x07\x00` (v4) / `…\x07\x01\x00` | n/a                     | archive         | magic at offset 0                                | walk archive headers, per-header CRC                                       |
| 23 | exe   | `MZ` + later `PE\x00\x00`                 | n/a                     | PE              | DOS stub + PE offset sanity                      | walk DOS/COFF/optional/section headers; sections referencable              |
| 24 | iso   | `CD001` at sector 16 (offset 0x8000)      | n/a                     | ISO 9660        | volume descriptor magic                          | walk volume descriptors → path table → directory records                   |
| 25 | msi   | `D0 CF 11 E0 A1 B1 1A E1`                 | n/a                     | OLE Compound    | OLECF magic                                      | walk FAT/MiniFAT, validate sector chain integrity                          |

For ZIP-based formats (docx/xlsx/pptx/zip), a single shared `ZipWalker`
helper lives in `src/plugins/_shared/`; the four plugins differ only in
which content paths they look for.

For RIFF-based formats (webp/avi/wav), a shared `RiffWalker` helper
serves all three.

For ISO-BMFF (mp4/mov), a shared `IsoBmffWalker` serves both.

These helpers are not part of the public plugin ABI — they are internal
utilities to keep the plugin code small.

---

## 6. Memory Strategy

| Concern                            | Strategy                                                                                              |
|------------------------------------|-------------------------------------------------------------------------------------------------------|
| Per-block buffers                  | Pooled, sized = `block_size`, never grow. Pool returns to free-list, no allocation in the hot loop.   |
| Read-ahead                         | `LRUCache` with a fixed byte budget (default 256 MiB, CLI-configurable).                              |
| Recovered file body                | **Never buffered.** Parsers say ACCEPT → engine streams the block to disk and forgets it.             |
| BlockTracker                       | Sorted interval set, *not* a bitmap. Memory ≈ O(number of distinct used regions), not O(disk size).   |
| FragmentedFilesList per-file state | Bounded: header bytes (KiB) + parser context (KiB-MiB depending on type) + fragment index (∝ count).  |
| Logger                             | Async ring buffer; producers never block. Drained by a single I/O thread.                             |
| SIMD scratch                       | Stack-allocated AVX2 registers, no heap.                                                              |

Worst-case steady-state RAM is dominated by the LRU cache plus the sum of
parser contexts for currently in-flight fragmented files. Both are
bounded.

---

## 7. Threading Strategy

| Stage / Component         | Thread model                                                                                       |
|---------------------------|----------------------------------------------------------------------------------------------------|
| `DiskReader` async path   | I/O completes on system thread pool via `OVERLAPPED`; engine threads only wait/poll.               |
| `LRUCache`                | `shared_mutex`; lookups parallel, eviction exclusive. Pinned blocks survive eviction.              |
| `CarverStage1`            | Disk partitioned into N spans (N = `hardware_concurrency`); one worker per span.                   |
| `BlockTracker` writes     | Mutex-protected merges. Writes are rare relative to reads; reads use a copy-on-write snapshot.     |
| `FragmentAssemblerStage2` | One task per fragmented file in `ThreadPool`. Parser context is single-threaded per file.          |
| `Logger`                  | Single drain thread; producers are wait-free for normal levels.                                    |
| `ProgressReporter`        | Dedicated reporter thread; UI callback invoked only on this thread.                                |
| `OutputWriter`            | Per-file handle; appends are single-producer; no cross-thread coordination needed.                 |

Lock ordering, top-down, to prevent deadlock: `ProgressReporter` → `BlockTracker` → `LRUCache` → `Logger`. No engine code holds two of these at once.

---

## 8. Class Hierarchy (UML-ish, textual)

```
namespace DataRecovery {

  // ---------------- utilities ----------------
  class Logger;                      // singleton, thread-safe, rotating
  class ThreadPool;
  template<class T> class Span;      // C++17 fallback for std::span

  // ---------------- I/O ----------------
  class DiskReader;
  class AsyncReader;                 // owns OVERLAPPED ring
  template<class K, class V> class LRUCache;
  class BlockSizeDetector;

  // ---------------- plugins ----------------
  struct Signature { vector<byte> pattern; vector<byte> mask; size_t offset; };
  struct Signatures { vector<Signature> headers, footers; };
  struct DetectResult   { bool hit; double confidence; size_t consumed; };
  struct Validation     { enum Status { ACCEPT, REJECT, MAYBE }; Status status; double confidence; size_t logical_offset; };
  struct ParserContext  { /* opaque, owned by file */ };

  class IFileCarver { public: virtual ~IFileCarver() = 0; /* ... */ };
  class IFileParser { public: virtual ~IFileParser() = 0; /* ... */ };
  class IFilePlugin { public: virtual ~IFilePlugin() = 0; /* ... */ };

  class PluginManager;
  class SignatureScanner;            // SIMD-accelerated multi-pattern

  // ---------------- state ----------------
  class BlockTracker;                // interval set
  class FragmentedFilesList;
  class OutputWriter;                // streams to disk; no buffering of bodies
  class ProgressReporter;            // ETA + callback

  // ---------------- orchestration ----------------
  class CarverStage1;
  class FragmentAssemblerStage2;
  class DeepScanEngine;              // owns DeepScan(opts, cb)

  // ---------------- application ----------------
  class ConsoleUI;
  class ArgParser;

  // ---------------- 25 built-in plugins ----------------
  // src/plugins/<type>/<Type>Plugin.{h,cpp}
  //   Pdf, Docx, Xlsx, Pptx, Csv,
  //   Jpg, Png, Gif, Webp, Svg,
  //   Mp4, Mov, Avi, Mp3, Wav,
  //   Html, Css, Js, Json, Py,
  //   Zip, Rar, Exe, Iso, Msi
  // All inherit IFilePlugin, register via DATARECOVERY_REGISTER_PLUGIN.

} // namespace DataRecovery
```

---

## 9. Project Layout

```
D:\DataRecovery_Frag_DeepScan_Recovery\
├─ CMakeLists.txt
├─ ARCHITECTURE.md          (this file)
├─ README.md                (Phase 5)
├─ include\
│  └─ DataRecovery\
│     ├─ utils\             Logger.h, ThreadPool.h, Span.h, ...
│     ├─ io\                DiskReader.h, LRUCache.h, BlockSizeDetector.h, ...
│     ├─ plugin\            IFilePlugin.h, IFileCarver.h, IFileParser.h, PluginManager.h, ...
│     ├─ recovery\          BlockTracker.h, CarverStage1.h, FragmentAssemblerStage2.h, ...
│     └─ core\              DeepScanEngine.h
├─ src\
│  ├─ utils\
│  ├─ io\
│  ├─ plugin\
│  ├─ recovery\
│  ├─ core\
│  ├─ app\                  main.cpp, ConsoleUI.cpp, ArgParser.cpp
│  └─ plugins\
│     ├─ _shared\           ZipWalker, RiffWalker, IsoBmffWalker
│     ├─ pdf\  docx\  xlsx\  pptx\  csv\
│     ├─ jpg\  png\   gif\   webp\  svg\
│     ├─ mp4\  mov\   avi\   mp3\   wav\
│     ├─ html\ css\   js\    json\  py\
│     └─ zip\  rar\   exe\   iso\   msi\
└─ tests\                   (Phase 6 — gated by DATARECOVERY_BUILD_TESTS)
```

---

## 10. Phase Roadmap

| Phase | Deliverables                                                                                            | Status                |
|-------|---------------------------------------------------------------------------------------------------------|-----------------------|
| **1** | `CMakeLists.txt`, `ARCHITECTURE.md`                                                                     | **Complete (this PR)**|
| 2     | `Logger`, `DiskReader` (Win32), `LRUCache`, `IFilePlugin` + `PluginManager`, two reference plugins (`pdf`, `mp4`) | Pending approval |
| 3     | `BlockSizeDetector`, `BlockTracker`, `CarverStage1`, zero-block elimination, Stage 1 progress wiring     | Pending              |
| 4     | `FragmentAssemblerStage2`, bi-directional proximity search, `ThreadPool`, the remaining 23 plugins       | Pending              |
| 5     | `ConsoleUI`, `ArgParser`, `DeepScan()` integration, ETA polish, `main.cpp`                               | Pending              |
| 6     | Tests, log-rotation verification, end-to-end recovery on synthetic fragmented images                     | Pending              |

---

## 11. Open Items for Phase 2 Kick-off

These are the design questions that have been deferred to Phase 2 because
they require code, not architecture:

1. Exact LRU cache capacity policy (auto-tune from physical RAM vs. fixed default).
2. Whether the `OutputWriter` should fsync per fragment or per N fragments.
3. `ParserContext` serialisation format for pause/resume of long scans.
4. Whether AVX-512 is worth a third codepath (low priority — AVX2 covers >95% of target hardware).

None of these block Phase 2 implementation; they will be resolved as the
relevant code is written.
