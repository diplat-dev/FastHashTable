# FastHashTable

FastHashTable is an experimental C/LLVM benchmark lab for very fast
`uint64_t -> uint64_t` lookup on Windows x64. It is designed to measure several
map contracts honestly instead of forcing every workload through one generic
hash table shape.

The project currently includes:

- A SwissTable-style mutable hash table with separate control bytes, grouped
  probing, 7-bit hash fingerprints, tombstones, and scalar/SSE2/AVX2/AVX-512BW
  probe variants.
- A dense/range backend for compact integer-like keys. This is the legitimate
  near-1 ns path when the key contract allows direct indexing.
- A frozen/static backend for build-once arbitrary keys with no delete or resize
  branches in the lookup contract.
- Batch lookup APIs for throughput-oriented callers.
- Runtime hardware detection for AVX2, AVX-512BW, BMI, LZCNT, and cache-line
  size.
- A benchmark harness that emits text, CSV, and JSON reports and records winner
  tables by workload.
- Optional local shootout adapters for `std::unordered_map`,
  `ankerl::unordered_dense`, `robin_hood::unordered_flat_map`, and
  `ska::flat_hash_map`.

This is a benchmark and optimization lab first. The API is intentionally
experimental and may change when measurement justifies a faster contract.

## Requirements

- Windows x64.
- Python 3.
- `clang` and `clang++` on `PATH`.
- LLVM `lld` support through `-fuse-ld=lld`.
- A Visual Studio/MSVC toolchain environment capable of linking
  `x86_64-pc-windows-msvc` targets.
- Optional: `llvm-profdata` for PGO variants.
- Optional: network access to fetch header-only third-party baselines.

## Quick Start

Build all selected variants and run correctness tests:

```bat
build.bat --skip-bench
```

Run a quick benchmark smoke test:

```bat
build.bat --quick --variant avx2-32-splitmix-lto-packed-batch64
```

Run a focused benchmark with repeated measurements:

```bat
build.bat --quick --runs 3 --variant avx2-32-splitmix-lto-packed-batch64 --case lookup-90
```

Run the full primary benchmark scale:

```bat
build.bat
```

Benchmark reports are generated under `build\`:

```text
build\benchmark-report.txt
build\benchmark-results.csv
build\benchmark-results.json
```

`build\` is generated output and is intentionally ignored by Git.

## Benchmark Snapshot

Representative full-scale results from the Ryzen AI 9 HX 370 tuning run:

| Case | Median |
| --- | ---: |
| `direct-index-hot` | `0.359 ns/op` |
| `direct-index-90` | `0.527 ns/op` |
| `direct-index-chain-hot` | `1.017 ns/op` |
| `batch-lookup-90@87.5%` | `13.993 ns/op` |
| `lookup-90@87.5%` | `21.281 ns/op` |

Representative external baseline results from the same shootout run:

| Baseline | `lookup-90@87.5%` median |
| --- | ---: |
| FastHashTable `avx2-32-splitmix-lto-packed-batch64` | `21.281 ns/op` |
| `ankerl::unordered_dense` | `23.272 ns/op` |
| `robin_hood::unordered_flat_map` | `24.708 ns/op` |
| `ska::flat_hash_map` | `28.513 ns/op` |
| `std::unordered_map` | `62.862 ns/op` |

These numbers are local benchmark results, not portable guarantees. The
sub-1 ns direct-index cases are dense-key throughput ceilings; the arbitrary-key
hash-table cases are memory and TLB sensitive at full scale.

## External Baselines

The public source tree does not vendor third-party baseline headers. To fetch
the optional header-only competitors locally:

```bat
python .\scripts\fetch_baselines.py
```

Then include the shootout adapters:

```bat
build.bat --quick --variant avx2-32-splitmix-lto-packed-batch64 --case lookup-90 --shootout
```

Fetched files are written to `third_party\`, which is ignored by Git. Those
files remain under their upstream licenses.

## Project Layout

```text
c\                         C implementation and benchmark/test drivers
cxx\                       C++ competitor shootout adapter
docs\benchmark-methodology.md
include\fht.h              Public experimental C API
scripts\build_bench.py     Build, test, benchmark, and report harness
scripts\fetch_baselines.py Optional third-party header fetcher
build.bat                  Windows batch entry point
build.ps1                  PowerShell entry point
```

## API Surface

The experimental API is declared in `include\fht.h`.

Core mutable table operations:

- `fht_init`, `fht_create`, `fht_deinit`, `fht_destroy`
- `fht_reserve`, `fht_resize`, `fht_clear`
- `fht_insert`, `fht_update`, `fht_put`
- `fht_lookup`, `fht_lookup_prehashed`, `fht_lookup_batch`
- `fht_delete`, `fht_size`, `fht_capacity`, `fht_validate`
- `fht_metrics_reset`, `fht_metrics_snapshot`

Hardware-limit map operations:

- `fht_config`, `fht_default_config`, `fht_config_init`
- `fht_map_build`, `fht_map_deinit`
- `fht_map_lookup`, `fht_map_lookup_prehashed`, `fht_map_lookup_batch`
- `fht_map_put`, `fht_map_delete`
- `fht_map_backend`, `fht_map_size`, `fht_map_validate`
- `fht_detect_hw`

Lookup functions return explicit status codes such as `FHT_OK` and
`FHT_NOT_FOUND`, so every `uint64_t` value, including `0` and `UINT64_MAX`, can
be stored unambiguously.

## Mode Selection

- `FHT_MODE_DENSE`: compact integer-like keys. Uses direct range indexing plus
  presence metadata. This is the fastest contract when the key shape allows it.
- `FHT_MODE_STATIC`: arbitrary keys built once and queried many times.
- `FHT_MODE_MUTABLE`: arbitrary keys with inserts, updates, deletes,
  tombstones, and resize behavior.
- `FHT_MODE_AUTO`: selects dense for compact ranges, mutable for mixed/scalar
  latency workloads, and static for lookup-throughput arbitrary-key workloads.

## Benchmark Methodology

See `docs\benchmark-methodology.md` for the full methodology story, including
the workload matrix, caveats, hot versus cold behavior, hit/miss mix,
dependent latency versus throughput, and mode-selection rules.

The short version:

- Timed lookup regions exclude key generation and table construction.
- Correctness tests are mandatory for FastHashTable variants before
  benchmarking.
- Full lookup cases use 1M-scale tables and 5M lookup operations.
- Primary lookup streams use a 90% hit / 10% miss mix.
- Dense/direct-index numbers are not general hash-table claims.
- Batch throughput and dependent latency are reported separately.
- The harness reports measured winners instead of assuming the widest SIMD path
  wins.

## Variant Knobs

The build harness compiles variants using macros such as:

- `FHT_GROUP_WIDTH`: `16`, `32`, or `64`
- `FHT_SIMD`: scalar, SSE2, AVX2, or AVX-512BW probing
- `FHT_HASH_KIND`: splitmix, rrmxmx-style, or fast multiply finalizer
- `FHT_MAX_LOAD_NUM` / `FHT_MAX_LOAD_DEN`: insert growth threshold
- `FHT_TOMBSTONE_REBUILD_DIV`: tombstone rebuild threshold
- `FHT_PREFETCH_NEXT`: prefetch the next control group during probing
- `FHT_INSTRUMENT`: enable probe instrumentation counters
- `FHT_PACKED_SLOTS`: store key/value pairs interleaved
- `FHT_BATCH_BLOCK`: prehash/prefetch block size for batch lookup

The harness also has opt-in compiler sweeps for LTO, explicit `znver5`, `-O2`,
and PGO.

## Cleaning Generated Files

Generated outputs can be removed at any time:

```powershell
Remove-Item -LiteralPath .\build, .\third_party -Recurse -Force
```

The next build or fetch command will recreate what it needs.

## License

FastHashTable is released under the MIT License. See `LICENSE`.
