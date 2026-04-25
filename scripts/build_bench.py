#!/usr/bin/env python3
from __future__ import annotations

import argparse
import csv
import json
import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from statistics import median


ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
REPORT = BUILD / "benchmark-report.txt"
REPORT_CSV = BUILD / "benchmark-results.csv"
REPORT_JSON = BUILD / "benchmark-results.json"
INCLUDE = ROOT / "include"
THIRD_PARTY = ROOT / "third_party"
METHODOLOGY = ROOT / "docs" / "benchmark-methodology.md"


@dataclass(frozen=True)
class Variant:
    name: str
    macros: dict[str, int]
    flags: tuple[str, ...] = ()
    opt: str = "-O3"
    cpu: str = "native"
    lto: bool = False
    pgo: bool = False


@dataclass
class BuildResult:
    name: str
    test_exe: Path | None
    bench_exe: Path | None
    ok: bool
    detail: str


@dataclass(frozen=True)
class ShootoutTarget:
    name: str
    macro: str | None
    include_dirs: tuple[Path, ...] = ()
    required_files: tuple[Path, ...] = ()
    note: str = ""


VARIANTS = [
    Variant("scalar16-splitmix-load875", {
        "FHT_GROUP_WIDTH": 16,
        "FHT_SIMD": 0,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }),
    Variant("sse16-splitmix-load875", {
        "FHT_GROUP_WIDTH": 16,
        "FHT_SIMD": 1,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }),
    Variant("avx2-16-splitmix-load875", {
        "FHT_GROUP_WIDTH": 16,
        "FHT_SIMD": 1,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",)),
    Variant("avx2-32-splitmix-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",)),
    Variant("avx2-32-rrmxmx-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 2,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",)),
    Variant("avx2-32-fastmix-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 3,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",)),
    Variant("avx2-32-splitmix-load750", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 3,
        "FHT_MAX_LOAD_DEN": 4,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",)),
    Variant("avx2-32-splitmix-load800", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 4,
        "FHT_MAX_LOAD_DEN": 5,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",)),
    Variant("avx2-32-splitmix-load850", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 17,
        "FHT_MAX_LOAD_DEN": 20,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",)),
    Variant("avx2-32-splitmix-tombstone8", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 8,
    }, ("-mavx2",)),
    Variant("avx2-32-splitmix-prefetch-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
        "FHT_PREFETCH_NEXT": 1,
    }, ("-mavx2",)),
    Variant("avx2-32-splitmix-O2-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",), "-O2"),
    Variant("avx2-32-splitmix-znver5-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",), "-O3", "znver5"),
    Variant("avx2-32-splitmix-lto-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",), "-O3", "native", True),
    Variant("avx2-32-splitmix-lto-packed-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
        "FHT_PACKED_SLOTS": 1,
    }, ("-mavx2",), "-O3", "native", True),
    Variant("avx2-32-splitmix-lto-batch16-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
        "FHT_BATCH_BLOCK": 16,
    }, ("-mavx2",), "-O3", "native", True),
    Variant("avx2-32-splitmix-lto-batch32-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
        "FHT_BATCH_BLOCK": 32,
    }, ("-mavx2",), "-O3", "native", True),
    Variant("avx2-32-splitmix-lto-batch64-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
        "FHT_BATCH_BLOCK": 64,
    }, ("-mavx2",), "-O3", "native", True),
    Variant("avx2-32-splitmix-lto-packed-batch64-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
        "FHT_PACKED_SLOTS": 1,
        "FHT_BATCH_BLOCK": 64,
    }, ("-mavx2",), "-O3", "native", True),
    Variant("avx512-64-splitmix-load875", {
        "FHT_GROUP_WIDTH": 64,
        "FHT_SIMD": 3,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx512bw", "-mavx512vl")),
]


INSTRUMENT_VARIANTS = [
    Variant("instrument-avx2-32-splitmix-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
        "FHT_INSTRUMENT": 1,
    }, ("-mavx2",)),
]


PGO_VARIANTS = [
    Variant("pgo-avx2-32-splitmix-load875", {
        "FHT_GROUP_WIDTH": 32,
        "FHT_SIMD": 2,
        "FHT_HASH_KIND": 1,
        "FHT_MAX_LOAD_NUM": 7,
        "FHT_MAX_LOAD_DEN": 8,
        "FHT_TOMBSTONE_REBUILD_DIV": 4,
    }, ("-mavx2",), "-O3", "native", False, True),
]


SHOOTOUT_TARGETS = [
    ShootoutTarget("shootout-msvc-unordered-map", None, note="MSVC/STL std::unordered_map."),
    ShootoutTarget(
        "shootout-ankerl-unordered-dense",
        "FHT_SHOOTOUT_ANKERL",
        (THIRD_PARTY / "ankerl",),
        (
            THIRD_PARTY / "ankerl" / "ankerl" / "unordered_dense.h",
            THIRD_PARTY / "ankerl" / "ankerl" / "stl.h",
        ),
        "Header-only ankerl::unordered_dense::map; run scripts/fetch_baselines.py to fetch it.",
    ),
    ShootoutTarget(
        "shootout-robin-hood-flat-map",
        "FHT_SHOOTOUT_ROBIN_HOOD",
        (THIRD_PARTY / "robin_hood",),
        (THIRD_PARTY / "robin_hood" / "robin_hood.h",),
        "Header-only robin_hood::unordered_flat_map; run scripts/fetch_baselines.py to fetch it.",
    ),
    ShootoutTarget(
        "shootout-ska-flat-hash-map",
        "FHT_SHOOTOUT_SKA",
        (THIRD_PARTY / "ska",),
        (THIRD_PARTY / "ska" / "flat_hash_map.hpp",),
        "Header-only ska::flat_hash_map; run scripts/fetch_baselines.py to fetch it.",
    ),
]


BENCH_CASES = [
    ("loop-floor", 875),
    ("hash-only", 875),
    ("direct-index-hot", 875),
    ("direct-index-90", 875),
    ("direct-index-chain-hot", 875),
    ("direct-index-chain", 875),
    ("tiny-lookup-90", 875),
    ("tiny-batch-lookup-90", 875),
    ("lookup-chain-hot", 875),
    ("lookup-chain", 875),
    ("insert-reserved", 500),
    ("insert-reserved", 700),
    ("insert-reserved", 800),
    ("insert-reserved", 875),
    ("lookup-90", 500),
    ("lookup-90", 700),
    ("lookup-90", 800),
    ("lookup-90", 875),
    ("lookup-90", 930),
    ("batch-lookup-90", 875),
    ("batch-lookup-90", 930),
    ("dense-map-lookup-90", 875),
    ("dense-map-batch-90", 875),
    ("static-map-lookup-90", 875),
    ("static-map-batch-90", 875),
    ("mutable-map-lookup-90", 875),
    ("mutable-map-batch-90", 875),
    ("auto-map-lookup-90", 875),
    ("auto-map-batch-90", 875),
    ("mixed", 800),
    ("mixed", 875),
    ("delete-lookup", 800),
    ("delete-lookup", 875),
    ("insert-resize", 875),
]


def run_command(cmd: list[str], *, cwd: Path = ROOT, timeout: int = 300) -> tuple[int, str]:
    completed = subprocess.run(
        cmd,
        cwd=cwd,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=timeout,
    )
    return completed.returncode, completed.stdout.strip()


def clang() -> str | None:
    return shutil.which("clang")


def clangxx() -> str | None:
    return shutil.which("clang++")


def llvm_profdata() -> str | None:
    return shutil.which("llvm-profdata")


def macro_flags(macros: dict[str, int]) -> list[str]:
    return [f"-D{name}={value}" for name, value in macros.items()]


def compile_exe(variant: Variant, kind: str, out: Path) -> tuple[int, str]:
    cc = clang()
    if not cc:
        return 1, "clang was not found on PATH"
    out.parent.mkdir(parents=True, exist_ok=True)
    sources = [ROOT / "c" / "fht.c"]
    defs = macro_flags(variant.macros)
    if kind == "test":
        sources.append(ROOT / "c" / "fht_test.c")
    elif kind == "bench":
        sources.append(ROOT / "c" / "fht_bench.c")
        defs.append("-DFHT_ENABLE_BENCH_INTERNALS=1")
    else:
        raise ValueError(kind)

    def make_cmd(target: Path, extra_flags: list[str] | None = None) -> list[str]:
        cmd = [
            cc,
            "-target",
            "x86_64-pc-windows-msvc",
            variant.opt,
            "-DNDEBUG",
            f"-march={variant.cpu}",
            "-fuse-ld=lld",
            "-I",
            str(INCLUDE),
            *defs,
            *variant.flags,
            *(extra_flags or []),
            *(str(source) for source in sources),
            "-o",
            str(target),
        ]
        if variant.lto:
            cmd.insert(4, "-flto")
        return cmd

    if variant.pgo and kind == "bench":
        profiler = llvm_profdata()
        if not profiler:
            return 1, "llvm-profdata was not found on PATH"
        profraw = out.parent / "fht_bench.profraw"
        profdata = out.parent / "fht_bench.profdata"
        train_exe = out.parent / "fht_bench_train.exe"
        code, output = run_command(make_cmd(train_exe, [f"-fprofile-instr-generate={profraw}"]), timeout=300)
        if code != 0:
            return code, f"PGO training compile failed: {output}"
        code, output = run_command([str(train_exe), "quick", "lookup-90", "875"], timeout=1200)
        if code != 0:
            return code, f"PGO training run failed: {output}"
        code, output = run_command([profiler, "merge", "-output", str(profdata), str(profraw)], timeout=300)
        if code != 0:
            return code, f"PGO profile merge failed: {output}"
        return run_command(make_cmd(out, [f"-fprofile-instr-use={profdata}"]), timeout=300)

    return run_command(make_cmd(out), timeout=300)


def compile_shootout(target: ShootoutTarget, out: Path) -> tuple[int, str]:
    cxx = clangxx()
    if not cxx:
        return 1, "clang++ was not found on PATH"
    missing = [path for path in target.required_files if not path.exists()]
    if missing:
        missing_text = ", ".join(str(path.relative_to(ROOT)) for path in missing)
        return 2, f"missing {missing_text}; {target.note}"
    out.parent.mkdir(parents=True, exist_ok=True)
    cmd = [
        cxx,
        "-target",
        "x86_64-pc-windows-msvc",
        "-O3",
        "-DNDEBUG",
        "-std=c++20",
        "-march=native",
        "-fuse-ld=lld",
        *(flag for include_dir in target.include_dirs for flag in ("-I", str(include_dir))),
        *( [f"-D{target.macro}=1"] if target.macro else [] ),
        str(ROOT / "cxx" / "fht_shootout.cpp"),
        "-o",
        str(out),
    ]
    return run_command(cmd, timeout=300)


def build_variant(variant: Variant) -> BuildResult:
    out_dir = BUILD / "variants" / variant.name
    test_exe = out_dir / "fht_test.exe"
    bench_exe = out_dir / "fht_bench.exe"

    code, output = compile_exe(variant, "test", test_exe)
    if code != 0:
        return BuildResult(variant.name, None, None, False, f"test compile failed: {output}")

    code, output = compile_exe(variant, "bench", bench_exe)
    if code != 0:
        return BuildResult(variant.name, test_exe, None, False, f"bench compile failed: {output}")

    return BuildResult(variant.name, test_exe, bench_exe, True, "built")


def run_test(result: BuildResult) -> tuple[bool, str]:
    assert result.test_exe is not None
    code, output = run_command([str(result.test_exe)], timeout=120)
    if code != 0:
        return False, output or f"exit {code}"
    return True, "ok"


def parse_bench_output(raw: str) -> dict[str, float | int]:
    parts = raw.strip().split()
    if len(parts) not in (5, 15):
        raise ValueError(f"unexpected benchmark output: {raw!r}")
    ops, min_ns, median_ns, p95_ns, checksum = (int(part) for part in parts[:5])
    stats: dict[str, float | int] = {
        "ops": ops,
        "min_ns": min_ns,
        "median_ns": median_ns,
        "p95_ns": p95_ns,
        "checksum": checksum,
        "min_ns_per_op": min_ns / ops,
        "median_ns_per_op": median_ns / ops,
        "p95_ns_per_op": p95_ns / ops,
    }
    metric_names = [
        "probe_groups",
        "max_probe_groups",
        "metadata_matches",
        "key_compares",
        "tombstone_hits",
        "resize_count",
        "lookup_calls",
        "insert_calls",
        "delete_calls",
        "update_calls",
    ]
    metric_values = [int(part) for part in parts[5:]] if len(parts) == 15 else [0] * len(metric_names)
    stats.update(dict(zip(metric_names, metric_values)))
    calls = max(1, int(stats["lookup_calls"]) + int(stats["insert_calls"]) + int(stats["delete_calls"]) + int(stats["update_calls"]))
    stats["probe_groups_per_call"] = int(stats["probe_groups"]) / calls
    stats["key_compares_per_call"] = int(stats["key_compares"]) / calls
    return stats


def run_bench(result: BuildResult, quick: bool, case_name: str, load: int) -> dict[str, float | int]:
    assert result.bench_exe is not None
    mode = "quick" if quick else "full"
    code, output = run_command([str(result.bench_exe), mode, case_name, str(load)], timeout=1200 if quick else 3600)
    if code != 0:
        raise RuntimeError(output or f"exit {code}")
    return parse_bench_output(output)


def aggregate_runs(runs: list[dict[str, float | int]]) -> dict[str, float | int]:
    if not runs:
        raise ValueError("cannot aggregate empty benchmark run list")
    numeric_keys = runs[0].keys()
    aggregate: dict[str, float | int] = {"runs": len(runs)}
    for key in numeric_keys:
        values = [run[key] for run in runs]
        if isinstance(values[0], float):
            aggregate[key] = float(median(float(value) for value in values))
        else:
            aggregate[key] = int(median(int(value) for value in values))
    aggregate["run_checksums"] = ",".join(str(run["checksum"]) for run in runs)
    return aggregate


def fmt_bench(stats: dict[str, float | int]) -> str:
    text = (
        f"min={stats['min_ns_per_op']:.3f} ns/op "
        f"median={stats['median_ns_per_op']:.3f} ns/op "
        f"p95={stats['p95_ns_per_op']:.3f} ns/op "
        f"checksum={stats['checksum']}"
    )
    if int(stats.get("probe_groups", 0)) != 0:
        text += (
            f" probes/call={stats['probe_groups_per_call']:.3f}"
            f" keycmp/call={stats['key_compares_per_call']:.3f}"
            f" max_probe={stats['max_probe_groups']}"
        )
    return text


def append_methodology_summary(report: list[str]) -> None:
    report.extend([
        "",
        "Methodology:",
        "- Workload matrix: ceiling, dense, static, mutable, lookup, batch, mixed, delete, resize, and latency families are reported separately.",
        "- Timed lookup regions exclude key generation, table construction, and operation stream generation.",
        "- Hot/tiny cases are cache-resident; full cases are memory/TLB-sensitive 1M-scale tables with 5M lookups.",
        "- Hit/miss mix: primary lookup cases use 90% successful lookups and 10% misses.",
        "- Dependent chain cases intentionally prevent memory-level parallelism; batch cases measure throughput from independent streams.",
        "- Mode selection: auto chooses dense for compact ranges, static for lookup-heavy arbitrary keys, and mutable for mixed/scalar-latency workloads.",
        f"- Full methodology: {METHODOLOGY}",
    ])


def case_family(case_name: str) -> str:
    if case_name == "insert-resize":
        return "resize"
    if case_name in ("loop-floor", "hash-only", "direct-index-hot", "direct-index-90", "tiny-lookup-90", "tiny-batch-lookup-90"):
        return "ceiling"
    if "chain" in case_name:
        return "latency"
    if case_name.startswith("dense-map") or case_name.startswith("auto-map"):
        return "dense"
    if case_name.startswith("static-map"):
        return "static"
    if case_name.startswith("mutable-map"):
        return "mutable"
    if case_name.startswith("batch"):
        return "batch"
    if case_name.startswith("insert"):
        return "insert"
    if case_name.startswith("lookup"):
        return "lookup"
    if case_name.startswith("delete"):
        return "delete"
    return case_name


def build_winners(results: dict[str, dict[tuple[str, int], dict[str, float | int]]]) -> dict[str, dict[str, object]]:
    winners: dict[str, dict[str, object]] = {}
    for variant, cases in results.items():
        for case, stats in cases.items():
            label = f"{case[0]}@{case[1] / 10:.1f}%"
            current = winners.get(label)
            score = float(stats["median_ns_per_op"])
            if current is None or score < float(current["median_ns_per_op"]):
                winners[label] = {
                    "case": case[0],
                    "load_permille": case[1],
                    "family": case_family(case[0]),
                    "variant": variant,
                    "median_ns_per_op": score,
                    "p95_ns_per_op": float(stats["p95_ns_per_op"]),
                }
    return winners


def write_machine_reports(
    *,
    mode: str,
    variants: list[Variant],
    builds: list[dict[str, object]],
    results: dict[str, dict[tuple[str, int], dict[str, float | int]]],
    run_results: dict[str, dict[tuple[str, int], list[dict[str, float | int]]]],
    winners: dict[str, dict[str, object]],
) -> None:
    rows: list[dict[str, object]] = []
    for variant, cases in results.items():
        for (case_name, load), stats in cases.items():
            row: dict[str, object] = {
                "variant": variant,
                "case": case_name,
                "load_permille": load,
                "load_percent": load / 10,
            }
            row.update(stats)
            rows.append(row)

    if rows:
        fieldnames = list(rows[0].keys())
        with REPORT_CSV.open("w", newline="", encoding="utf-8") as handle:
            writer = csv.DictWriter(handle, fieldnames=fieldnames)
            writer.writeheader()
            writer.writerows(rows)
    else:
        REPORT_CSV.write_text("", encoding="utf-8")

    payload = {
        "mode": mode,
        "methodology": str(METHODOLOGY),
        "variants": [
            {
                "name": variant.name,
                "macros": variant.macros,
                "flags": list(variant.flags),
                "opt": variant.opt,
                "cpu": variant.cpu,
                "lto": variant.lto,
                "pgo": variant.pgo,
            }
            for variant in variants
        ],
        "builds": builds,
        "results": rows,
        "runs": [
            {
                "variant": variant,
                "case": case_name,
                "load_permille": load,
                "run": index + 1,
                **run,
            }
            for variant, cases in run_results.items()
            for (case_name, load), runs in cases.items()
            for index, run in enumerate(runs)
        ],
        "winners": winners,
    }
    REPORT_JSON.write_text(json.dumps(payload, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description="Build, test, benchmark, and report FastHashTable variants.")
    parser.add_argument("--quick", action="store_true", help="use 100k inserts and 500k lookups instead of 1M/5M")
    parser.add_argument("--skip-bench", action="store_true", help="build and run correctness tests only")
    parser.add_argument("--variant", action="append", help="run only variants whose name contains this text")
    parser.add_argument("--case", action="append", help="run only benchmark cases whose name contains this text")
    parser.add_argument("--runs", type=int, default=1, help="repeat each benchmark case and aggregate medians")
    parser.add_argument("--instrument", action="store_true", help="include instrumentation variants that report probe counters")
    parser.add_argument("--pgo", action="store_true", help="include PGO variants; each PGO bench build trains on quick lookup-90@87.5%%")
    parser.add_argument("--shootout", action="store_true", help="include local competitor shootout adapters; unavailable third-party adapters are reported as skipped")
    args = parser.parse_args()

    if args.runs < 1:
        print("--runs must be at least 1", file=sys.stderr)
        return 2

    BUILD.mkdir(parents=True, exist_ok=True)
    available_variants = [
        *VARIANTS,
        *(INSTRUMENT_VARIANTS if args.instrument else []),
        *(PGO_VARIANTS if args.pgo else []),
    ]
    selected_variants = available_variants
    if args.variant:
        needles = tuple(args.variant)
        selected_variants = [variant for variant in available_variants if any(needle in variant.name for needle in needles)]
    if not selected_variants:
        print("no variants selected", file=sys.stderr)
        return 2
    selected_cases = BENCH_CASES
    if args.case:
        case_needles = tuple(args.case)
        selected_cases = [case for case in BENCH_CASES if any(needle in case[0] for needle in case_needles)]
    if not selected_cases:
        print("no benchmark cases selected", file=sys.stderr)
        return 2

    report: list[str] = [
        "FastHashTable build and benchmark report",
        f"Mode: {'quick' if args.quick else 'full'}",
        f"Runs per case: {args.runs}",
        "",
        "Variants:",
    ]

    built: list[BuildResult] = []
    build_records: list[dict[str, object]] = []
    for variant in selected_variants:
        result = build_variant(variant)
        report.append(f"- {variant.name}: {'ok' if result.ok else 'failed'} - {result.detail}")
        build_record: dict[str, object] = {
            "variant": variant.name,
            "built": result.ok,
            "detail": result.detail,
            "correctness": False,
        }
        if result.ok:
            test_ok, test_detail = run_test(result)
            report.append(f"  correctness: {'ok' if test_ok else 'failed'} - {test_detail}")
            build_record["correctness"] = test_ok
            build_record["correctness_detail"] = test_detail
            if test_ok:
                built.append(result)
        build_records.append(build_record)

    if args.shootout:
        for target in SHOOTOUT_TARGETS:
            report.append(f"- {target.name}: building competitor adapter")
            shootout_exe = BUILD / "shootout" / f"{target.name.removeprefix('shootout-')}.exe"
            code, output = compile_shootout(target, shootout_exe)
            build_record = {
                "variant": target.name,
                "built": code == 0,
                "detail": "built" if code == 0 else output,
                "correctness": None,
            }
            if code == 0:
                report.append("  correctness: skipped - competitor adapter")
                built.append(BuildResult(target.name, None, shootout_exe, True, "built"))
            else:
                report.append(f"  skipped: {output}")
            build_records.append(build_record)

    if not built:
        REPORT.write_text("\n".join(report) + "\n", encoding="utf-8")
        write_machine_reports(
            mode="quick" if args.quick else "full",
            variants=selected_variants,
            builds=build_records,
            results={},
            run_results={},
            winners={},
        )
        print("\n".join(report), file=sys.stderr)
        return 1

    all_results: dict[str, dict[tuple[str, int], dict[str, float | int]]] = {}
    all_runs: dict[str, dict[tuple[str, int], list[dict[str, float | int]]]] = {}
    winners: dict[str, dict[str, object]] = {}
    if not args.skip_bench:
        report.append("")
        report.append("Benchmarks:")
        for result in built:
            report.append(f"- {result.name}:")
            all_results[result.name] = {}
            all_runs[result.name] = {}
            if result.name.startswith("shootout-"):
                case_iter = [case for case in selected_cases if case[0] in ("lookup-90", "batch-lookup-90")]
            else:
                case_iter = selected_cases
            if not case_iter:
                report.append("  no supported benchmark cases selected")
            for case_name, load in case_iter:
                try:
                    runs = [run_bench(result, args.quick, case_name, load) for _ in range(args.runs)]
                    stats = aggregate_runs(runs)
                    all_results[result.name][(case_name, load)] = stats
                    all_runs[result.name][(case_name, load)] = runs
                    report.append(f"  {case_name}@{load / 10:.1f}%: {fmt_bench(stats)}")
                except Exception as exc:  # noqa: BLE001
                    report.append(f"  {case_name}@{load / 10:.1f}%: failed - {exc}")

        winners = build_winners(all_results)
        if winners:
            report.append("")
            report.append("Winners by case family:")
            for family in ("ceiling", "latency", "dense", "static", "mutable", "lookup", "batch", "mixed", "delete", "insert", "resize"):
                family_winners = [winner for winner in winners.values() if winner["family"] == family]
                if not family_winners:
                    continue
                report.append(f"- {family}:")
                for winner in sorted(family_winners, key=lambda item: (str(item["case"]), int(item["load_permille"]))):
                    report.append(
                        f"  {winner['case']}@{winner['load_permille'] / 10:.1f}%: "
                        f"{winner['variant']} median={winner['median_ns_per_op']:.3f} ns/op "
                        f"p95={winner['p95_ns_per_op']:.3f} ns/op"
                    )

            primary = winners.get("lookup-90@87.5%")
            if primary:
                report.append("")
                report.append(
                    f"Primary winner: {primary['variant']} by lookup-90@87.5% median "
                    f"({primary['median_ns_per_op']:.3f} ns/op)"
                )
            append_methodology_summary(report)
    else:
        report.append("")
        report.append("Benchmarks skipped.")

    write_machine_reports(
        mode="quick" if args.quick else "full",
        variants=selected_variants,
        builds=build_records,
        results=all_results,
        run_results=all_runs,
        winners=winners,
    )
    REPORT.write_text("\n".join(report) + "\n", encoding="utf-8")
    print("\n".join(report))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
