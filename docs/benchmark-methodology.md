# FastHashTable Benchmark Methodology

FastHashTable is measured as a hardware-limit lab, not as a single generic container. The benchmark report separates dense/direct indexing, frozen/static arbitrary-key lookup, mutable lookup, batch throughput, mixed workloads, deletes, resize behavior, and dependent latency.

## Workload Matrix

| Family | Cases | What It Means |
| --- | --- | --- |
| Ceiling | `loop-floor`, `hash-only`, `direct-index-*`, `tiny-*` | Hardware and benchmark overhead floors. These are not all general hash-table claims. |
| Dense | `dense-map-*`, `auto-map-*` | Compact integer-like keys using range/stride indexing plus presence metadata. This is the legitimate near-1 ns contract. |
| Static | `static-map-*` | Build-once arbitrary keys with no delete/resize contract after construction. |
| Mutable | `mutable-map-*`, `lookup-*`, `batch-lookup-*` | General arbitrary-key dynamic table with insert/update/delete compatibility. |
| Mixed/Delete/Resize | `mixed`, `delete-lookup`, `insert-resize` | Mutation behavior and tombstone/resize costs. |
| Latency | `*-chain*` | Dependent lookup chain where each result controls the next access. This defeats memory-level parallelism and exposes true latency. |

## Measurement Rules

- Timed regions exclude key generation, table construction, and operation stream generation unless the case name explicitly says insert or resize.
- Each process pins the benchmark thread and requests high priority on Windows.
- `--runs N` repeats every full benchmark process and reports median-of-medians plus p95.
- Correctness tests are mandatory for FastHashTable variants before benchmark execution.
- CSV and JSON include per-run checksums so suspicious compiler elimination or benchmark drift is visible.

## Hot vs Cold

Hot cases fit the active data set into low-level cache and show best-case core throughput. Full cases use 1M-scale tables and 5M lookups; these are cache/TLB/memory dominated. A sub-1 ns hot result does not imply sub-1 ns full random lookup.

## Hit vs Miss

The main lookup stream is 90% successful and 10% missing. This exercises both the found path and empty/probe termination path. Dense maps also include holes through the same status/value batch API.

## Dependent Latency vs Throughput

Independent lookup streams let the CPU overlap cache misses. Dependent chain cases intentionally prevent that overlap. Throughput numbers are the right metric for batch APIs and analytics-style lookup streams; chain numbers are the right metric for pointer-chasing or one lookup feeding the next.

## Mode Selection Rules

- `FHT_MODE_DENSE`: use for compact integer-like keys. The dense backend detects a stride, so keys such as `0,2,4,...` do not waste every other slot.
- `FHT_MODE_STATIC`: use for arbitrary keys when the table is built once and then looked up repeatedly.
- `FHT_MODE_MUTABLE`: use for arbitrary keys when inserts, updates, deletes, tombstones, and resize behavior matter.
- `FHT_MODE_AUTO`: chooses dense when the key range is compact enough for the memory budget, mutable for mixed/scalar-latency workloads, and static for lookup-throughput arbitrary-key workloads.

## External Baselines

- `std::unordered_map` is built locally through the MSVC STL adapter.
- `ankerl::unordered_dense`, `robin_hood::unordered_flat_map`, and `ska::flat_hash_map` are header-only adapters. Run `python .\scripts\fetch_baselines.py` to fetch headers into the Git-ignored `third_party` directory; `third_party\baseline-manifest.json` records source URLs, byte counts, and SHA-256 content hashes.
- Fetched third-party files remain under their upstream licenses and are not part of the MIT-licensed FastHashTable source tree.

## Caveats

- Dense/direct modes are different contracts than arbitrary-key hash maps.
- Full random lookup is limited by memory latency, TLB behavior, prefetchability, and memory-level parallelism.
- Wider SIMD is not automatically faster; the harness reports measured winners instead of assuming AVX-512 wins.
- Windows scheduling and boost behavior can still move full-scale results; use `--runs 3` or higher for publishable comparisons.
