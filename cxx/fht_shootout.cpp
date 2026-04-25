#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <unordered_map>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#if defined(FHT_SHOOTOUT_ANKERL)
#include "ankerl/unordered_dense.h"
#elif defined(FHT_SHOOTOUT_ROBIN_HOOD)
#include "robin_hood.h"
#elif defined(FHT_SHOOTOUT_SKA)
#include "flat_hash_map.hpp"
#endif

#ifndef FHT_BENCH_FULL_INSERTS
#define FHT_BENCH_FULL_INSERTS 1000000u
#endif

#ifndef FHT_BENCH_FULL_LOOKUPS
#define FHT_BENCH_FULL_LOOKUPS 5000000u
#endif

struct bench_stats {
    std::uint64_t min_ns;
    std::uint64_t median_ns;
    std::uint64_t p95_ns;
    std::uint64_t checksum;
    std::uint64_t ops;
};

struct bench_config {
    std::uint64_t inserts;
    std::uint64_t lookups;
    std::uint32_t iterations;
    std::uint32_t warmups;
};

static volatile std::uint64_t BENCH_SINK;

#if defined(FHT_SHOOTOUT_ANKERL)
using bench_map = ankerl::unordered_dense::map<std::uint64_t, std::uint64_t>;
#elif defined(FHT_SHOOTOUT_ROBIN_HOOD)
using bench_map = robin_hood::unordered_flat_map<std::uint64_t, std::uint64_t>;
#elif defined(FHT_SHOOTOUT_SKA)
using bench_map = ska::flat_hash_map<std::uint64_t, std::uint64_t>;
#else
using bench_map = std::unordered_map<std::uint64_t, std::uint64_t>;
#endif

static void prepare_benchmark_thread() {
    HANDLE process = GetCurrentProcess();
    HANDLE thread = GetCurrentThread();
    (void)SetPriorityClass(process, HIGH_PRIORITY_CLASS);
    (void)SetThreadPriority(thread, THREAD_PRIORITY_HIGHEST);
    if (SetThreadAffinityMask(thread, static_cast<DWORD_PTR>(1u)) == 0) {
        (void)SetThreadAffinityMask(thread, static_cast<DWORD_PTR>(2u));
    }
}

static std::uint64_t splitmix_next(std::uint64_t *state) {
    *state += UINT64_C(0x9e3779b97f4a7c15);
    std::uint64_t x = *state;
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static std::uint64_t value_for(std::uint64_t key) {
    return key ^ UINT64_C(0xa0761d6478bd642f);
}

static std::uint64_t next_power_of_two(std::uint64_t value) {
    std::uint64_t x = value <= 1 ? 1 : value - 1;
    x |= x >> 1;
    x |= x >> 2;
    x |= x >> 4;
    x |= x >> 8;
    x |= x >> 16;
    x |= x >> 32;
    return x + 1;
}

static std::uint64_t entries_for_load(const bench_config &cfg, std::uint32_t load_permille) {
    std::uint64_t capacity = next_power_of_two(cfg.inserts);
    if (capacity < 64) {
        capacity = 64;
    }
    std::uint64_t entries = (capacity * load_permille) / 1000u;
    return entries == 0 ? 1 : entries;
}

static std::uint64_t elapsed_ns(LARGE_INTEGER start, LARGE_INTEGER end, LARGE_INTEGER freq) {
    return static_cast<std::uint64_t>(
        (static_cast<std::uint64_t>(end.QuadPart - start.QuadPart) * UINT64_C(1000000000)) /
        static_cast<std::uint64_t>(freq.QuadPart));
}

static void stats_from_times(std::vector<std::uint64_t> &times, std::uint64_t checksum, std::uint64_t ops, bench_stats *out) {
    std::sort(times.begin(), times.end());
    out->min_ns = times.front();
    out->median_ns = (times.size() & 1u)
        ? times[times.size() / 2u]
        : times[times.size() / 2u - 1u] + ((times[times.size() / 2u] - times[times.size() / 2u - 1u]) / 2u);
    out->p95_ns = times[((times.size() - 1u) * 95u) / 100u];
    out->checksum = checksum;
    out->ops = ops;
}

static bench_config config_for_mode(bool quick) {
    if (quick) {
        return {100000u, 500000u, 3u, 1u};
    }
    return {FHT_BENCH_FULL_INSERTS, FHT_BENCH_FULL_LOOKUPS, 5u, 1u};
}

static bool bench_lookup_90(const bench_config &cfg, std::uint32_t load_permille, bool batch, bench_stats *stats) {
    std::uint64_t entry_count = entries_for_load(cfg, load_permille);
    std::vector<std::uint64_t> keys(entry_count);
    std::vector<std::uint64_t> lookups(cfg.lookups);
    std::vector<std::uint64_t> values(batch ? cfg.lookups : 0);
    std::vector<std::uint8_t> statuses(batch ? cfg.lookups : 0);
    std::vector<std::uint64_t> times;
    LARGE_INTEGER freq;
    std::uint64_t state = UINT64_C(0x123456789abcdef0);
    std::uint64_t checksum = 0;
    std::uint64_t miss_base = UINT64_C(0x8000000000000001);

    if (!QueryPerformanceFrequency(&freq)) {
        return false;
    }
    times.reserve(cfg.iterations);
    for (std::uint64_t i = 0; i < entry_count; i += 1) {
        keys[i] = splitmix_next(&state);
    }
    for (std::uint64_t i = 0; i < cfg.lookups; i += 1) {
        if ((i % 10u) == 0) {
            lookups[i] = miss_base + (i << 1);
        } else {
            lookups[i] = keys[(i * UINT64_C(11400714819323198485)) % entry_count];
        }
    }

    bench_map map;
    map.reserve(static_cast<std::size_t>(entry_count * 2u));
    for (std::uint64_t i = 0; i < entry_count; i += 1) {
        map.emplace(keys[i], value_for(keys[i]));
    }

    for (std::uint32_t round = 0; round < cfg.warmups + cfg.iterations; round += 1) {
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        std::uint64_t local = 0;
        QueryPerformanceCounter(&start);
        if (batch) {
            for (std::uint64_t i = 0; i < cfg.lookups; i += 1) {
                auto found = map.find(lookups[i]);
                if (found == map.end()) {
                    values[i] = 0;
                    statuses[i] = 5u;
                } else {
                    values[i] = found->second;
                    statuses[i] = 0u;
                }
            }
        } else {
            for (std::uint64_t i = 0; i < cfg.lookups; i += 1) {
                auto found = map.find(lookups[i]);
                if (found == map.end()) {
                    local ^= 5u;
                } else {
                    local ^= found->second;
                }
            }
        }
        QueryPerformanceCounter(&end);
        if (batch) {
            for (std::uint64_t i = 0; i < cfg.lookups; i += 1) {
                local ^= values[i] + static_cast<std::uint64_t>(statuses[i]);
            }
        }
        checksum += local + round;
        if (round >= cfg.warmups) {
            times.push_back(elapsed_ns(start, end, freq));
        }
    }

    stats_from_times(times, checksum, cfg.lookups, stats);
    BENCH_SINK ^= checksum;
    return true;
}

static bool parse_u32(const char *text, std::uint32_t *out) {
    char *end = nullptr;
    unsigned long value = std::strtoul(text, &end, 10);
    if (!text[0] || *end || value > UINT32_MAX) {
        return false;
    }
    *out = static_cast<std::uint32_t>(value);
    return true;
}

int main(int argc, char **argv) {
    bool quick;
    bool batch;
    std::uint32_t load_permille;
    bench_stats stats{};

    if (argc != 4) {
        return 2;
    }
    if (std::strcmp(argv[1], "quick") == 0) {
        quick = true;
    } else if (std::strcmp(argv[1], "full") == 0) {
        quick = false;
    } else {
        return 2;
    }
    if (std::strcmp(argv[2], "lookup-90") == 0) {
        batch = false;
    } else if (std::strcmp(argv[2], "batch-lookup-90") == 0) {
        batch = true;
    } else {
        return 2;
    }
    if (!parse_u32(argv[3], &load_permille) || load_permille == 0 || load_permille >= 1000) {
        return 2;
    }

    prepare_benchmark_thread();
    if (!bench_lookup_90(config_for_mode(quick), load_permille, batch, &stats)) {
        return 1;
    }
    std::printf("%llu %llu %llu %llu %llu 0 0 0 0 0 0 0 0 0 0\n",
        static_cast<unsigned long long>(stats.ops),
        static_cast<unsigned long long>(stats.min_ns),
        static_cast<unsigned long long>(stats.median_ns),
        static_cast<unsigned long long>(stats.p95_ns),
        static_cast<unsigned long long>(stats.checksum));
    return 0;
}
