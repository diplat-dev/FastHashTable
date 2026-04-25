#!/usr/bin/env python3
from __future__ import annotations

import json
import hashlib
import urllib.request
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
THIRD_PARTY = ROOT / "third_party"
MANIFEST = THIRD_PARTY / "baseline-manifest.json"


BASELINES = [
    {
        "name": "ankerl-unordered-dense",
        "url": "https://raw.githubusercontent.com/martinus/unordered_dense/main/include/ankerl/unordered_dense.h",
        "path": THIRD_PARTY / "ankerl" / "ankerl" / "unordered_dense.h",
        "note": "Header-only ankerl::unordered_dense::map baseline.",
    },
    {
        "name": "ankerl-stl-compat",
        "url": "https://raw.githubusercontent.com/martinus/unordered_dense/main/include/ankerl/stl.h",
        "path": THIRD_PARTY / "ankerl" / "ankerl" / "stl.h",
        "note": "Companion compatibility header required by current ankerl::unordered_dense.",
    },
    {
        "name": "robin-hood-unordered-flat-map",
        "url": "https://raw.githubusercontent.com/martinus/robin-hood-hashing/master/src/include/robin_hood.h",
        "path": THIRD_PARTY / "robin_hood" / "robin_hood.h",
        "note": "Header-only robin_hood::unordered_flat_map baseline.",
    },
    {
        "name": "ska-flat-hash-map",
        "url": "https://raw.githubusercontent.com/skarupke/flat_hash_map/master/flat_hash_map.hpp",
        "path": THIRD_PARTY / "ska" / "flat_hash_map.hpp",
        "note": "Header-only ska::flat_hash_map baseline.",
    },
]


def fetch_one(entry: dict[str, object]) -> dict[str, object]:
    url = str(entry["url"])
    path = Path(entry["path"])
    path.parent.mkdir(parents=True, exist_ok=True)
    with urllib.request.urlopen(url, timeout=60) as response:
        data = response.read()
    path.write_bytes(data)
    return {
        "name": entry["name"],
        "url": url,
        "path": str(path.relative_to(ROOT)),
        "bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "note": entry["note"],
    }


def main() -> int:
    THIRD_PARTY.mkdir(parents=True, exist_ok=True)
    records = [fetch_one(entry) for entry in BASELINES]
    MANIFEST.write_text(json.dumps(records, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    for record in records:
        print(f"{record['name']}: {record['bytes']} bytes -> {record['path']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
