#include "fht.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#ifndef FHT_BENCH_FULL_INSERTS
#define FHT_BENCH_FULL_INSERTS 1000000u
#endif

#ifndef FHT_BENCH_FULL_LOOKUPS
#define FHT_BENCH_FULL_LOOKUPS 5000000u
#endif

int fht_bench_put_no_grow(fht_table *table, uint64_t key, uint64_t value);

typedef struct bench_stats {
    uint64_t min_ns;
    uint64_t median_ns;
    uint64_t p95_ns;
    uint64_t checksum;
    uint64_t ops;
    fht_metrics metrics;
} bench_stats;

typedef struct bench_config {
    uint64_t inserts;
    uint64_t lookups;
    uint32_t iterations;
    uint32_t warmups;
} bench_config;

static volatile uint64_t BENCH_SINK;

static void prepare_benchmark_thread(void) {
    HANDLE process = GetCurrentProcess();
    HANDLE thread = GetCurrentThread();
    DWORD_PTR affinity = (DWORD_PTR)1u;
    (void)SetPriorityClass(process, HIGH_PRIORITY_CLASS);
    (void)SetThreadPriority(thread, THREAD_PRIORITY_HIGHEST);
    if (SetThreadAffinityMask(thread, affinity) == 0) {
        (void)SetThreadAffinityMask(thread, (DWORD_PTR)2u);
    }
}

static uint64_t splitmix_next(uint64_t *state) {
    uint64_t x;
    *state += UINT64_C(0x9e3779b97f4a7c15);
    x = *state;
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static uint64_t value_for(uint64_t key) {
    return key ^ UINT64_C(0xa0761d6478bd642f);
}

static uint64_t hash_key_bench(uint64_t key) {
    uint64_t x = key + UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static uint64_t next_power_of_two(uint64_t value) {
    uint64_t x = value <= 1 ? 1 : value - 1;
    x |= x >> 1;
    x |= x >> 2;
    x |= x >> 4;
    x |= x >> 8;
    x |= x >> 16;
    x |= x >> 32;
    return x + 1;
}

static uint64_t load_capacity_for_scale(const bench_config *cfg) {
    uint64_t capacity = next_power_of_two(cfg->inserts);
    return capacity < 64 ? 64 : capacity;
}

static uint64_t entries_for_load(const bench_config *cfg, uint32_t load_permille) {
    uint64_t capacity = load_capacity_for_scale(cfg);
    uint64_t entries = (capacity * load_permille) / 1000u;
    return entries == 0 ? 1 : entries;
}

static void sort_u64(uint64_t *values, uint32_t count) {
    uint32_t i;
    for (i = 1; i < count; i += 1) {
        uint64_t key = values[i];
        uint32_t j = i;
        while (j > 0 && values[j - 1] > key) {
            values[j] = values[j - 1];
            j -= 1;
        }
        values[j] = key;
    }
}

static uint64_t elapsed_ns(LARGE_INTEGER start, LARGE_INTEGER end, LARGE_INTEGER freq) {
    return (uint64_t)(((uint64_t)(end.QuadPart - start.QuadPart) * UINT64_C(1000000000)) / (uint64_t)freq.QuadPart);
}

static void stats_from_times(uint64_t *times, uint32_t count, uint64_t checksum, uint64_t ops, bench_stats *out) {
    sort_u64(times, count);
    out->min_ns = times[0];
    out->median_ns = (count & 1u)
        ? times[count / 2u]
        : times[count / 2u - 1u] + ((times[count / 2u] - times[count / 2u - 1u]) / 2u);
    out->p95_ns = times[((count - 1u) * 95u) / 100u];
    out->checksum = checksum;
    out->ops = ops;
    fht_metrics_snapshot(&out->metrics);
}

static int generate_insert_keys(uint64_t *keys, uint64_t count) {
    uint64_t i;
    for (i = 0; i < count; i += 1) {
        keys[i] = i << 1;
    }
    return 1;
}

static int generate_sparse_insert_keys(uint64_t *keys, uint64_t count) {
    uint64_t i;
    uint64_t state = UINT64_C(0x123456789abcdef0);
    for (i = 0; i < count; i += 1) {
        keys[i] = splitmix_next(&state);
    }
    return 1;
}

static int generate_lookup_keys(uint64_t *lookups, const uint64_t *inserted, uint64_t inserted_count, uint64_t lookup_count) {
    uint64_t i;
    uint64_t miss_base = UINT64_C(0x8000000000000001);
    for (i = 0; i < lookup_count; i += 1) {
        if ((i % 10u) == 0) {
            lookups[i] = miss_base + (i << 1);
        } else {
            lookups[i] = inserted[(i * UINT64_C(11400714819323198485)) % inserted_count];
        }
    }
    return 1;
}

static void fill_items_from_keys(fht_item *items, const uint64_t *keys, uint64_t count) {
    uint64_t i;
    for (i = 0; i < count; i += 1) {
        items[i].key = keys[i];
        items[i].value = value_for(keys[i]);
    }
}

static int fill_table_exact(fht_table *table, const uint64_t *keys, uint64_t count, uint64_t capacity) {
    uint64_t i;
    if (fht_init(table, capacity) != FHT_OK) {
        return 0;
    }
    for (i = 0; i < count; i += 1) {
        if (fht_bench_put_no_grow(table, keys[i], value_for(keys[i])) != FHT_OK) {
            return 0;
        }
    }
    return fht_validate(table) == FHT_OK;
}

static int fill_table_values(fht_table *table, const uint64_t *keys, const uint64_t *values, uint64_t count, uint64_t capacity) {
    uint64_t i;
    if (fht_init(table, capacity) != FHT_OK) {
        return 0;
    }
    for (i = 0; i < count; i += 1) {
        if (fht_bench_put_no_grow(table, keys[i], values[i]) != FHT_OK) {
            return 0;
        }
    }
    return fht_validate(table) == FHT_OK;
}

static int bench_insert_reserved(const bench_config *cfg, uint32_t load_permille, bench_stats *stats) {
    uint64_t entry_count = entries_for_load(cfg, load_permille);
    uint64_t capacity = load_capacity_for_scale(cfg);
    uint64_t *keys = (uint64_t *)malloc((size_t)entry_count * sizeof(uint64_t));
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;
    fht_table table;

    if (!keys || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    generate_insert_keys(keys, entry_count);
    if (fht_init(&table, capacity) != FHT_OK) {
        return 0;
    }

    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        uint64_t i;
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        fht_clear(&table);

        if (round >= cfg->warmups) {
            fht_metrics_reset();
        }
        QueryPerformanceCounter(&start);
        for (i = 0; i < entry_count; i += 1) {
            if (fht_bench_put_no_grow(&table, keys[i], value_for(keys[i])) != FHT_OK) {
                return 0;
            }
        }
        QueryPerformanceCounter(&end);
        {
            uint64_t value = 0;
            if (fht_lookup(&table, keys[entry_count / 2u], &value) != FHT_OK) {
                return 0;
            }
            checksum += table.size + table.capacity + value + (uint64_t)round;
        }

        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
    }

    stats_from_times(times, cfg->iterations, checksum, entry_count, stats);
    BENCH_SINK ^= checksum;
    fht_deinit(&table);
    free(keys);
    free(times);
    return 1;
}

static int bench_insert_resize(const bench_config *cfg, bench_stats *stats) {
    uint64_t *keys = (uint64_t *)malloc((size_t)cfg->inserts * sizeof(uint64_t));
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;

    if (!keys || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    generate_insert_keys(keys, cfg->inserts);

    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        uint64_t i;
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        fht_table table;
        if (fht_init(&table, 0) != FHT_OK) {
            return 0;
        }
        if (round >= cfg->warmups) {
            fht_metrics_reset();
        }
        QueryPerformanceCounter(&start);
        for (i = 0; i < cfg->inserts; i += 1) {
            if (fht_put(&table, keys[i], value_for(keys[i]), 0) != FHT_OK) {
                return 0;
            }
        }
        QueryPerformanceCounter(&end);
        checksum += table.size + table.capacity + (uint64_t)round;
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
        fht_deinit(&table);
    }

    stats_from_times(times, cfg->iterations, checksum, cfg->inserts, stats);
    BENCH_SINK ^= checksum;
    free(keys);
    free(times);
    return 1;
}

static int bench_lookup_90(const bench_config *cfg, uint32_t load_permille, bench_stats *stats) {
    uint64_t entry_count = entries_for_load(cfg, load_permille);
    uint64_t capacity = load_capacity_for_scale(cfg);
    uint64_t *keys = (uint64_t *)malloc((size_t)entry_count * sizeof(uint64_t));
    uint64_t *lookups = (uint64_t *)malloc((size_t)cfg->lookups * sizeof(uint64_t));
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;
    fht_table table;

    if (!keys || !lookups || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    generate_insert_keys(keys, entry_count);
    generate_lookup_keys(lookups, keys, entry_count, cfg->lookups);
    if (!fill_table_exact(&table, keys, entry_count, capacity)) {
        return 0;
    }

    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        uint64_t i;
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        uint64_t local = 0;

        if (round >= cfg->warmups) {
            fht_metrics_reset();
        }
        QueryPerformanceCounter(&start);
        for (i = 0; i < cfg->lookups; i += 1) {
            uint64_t value = 0;
            int status = fht_lookup(&table, lookups[i], &value);
            local ^= value + (uint64_t)status;
        }
        QueryPerformanceCounter(&end);
        checksum += local + (uint64_t)round;
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
    }

    stats_from_times(times, cfg->iterations, checksum, cfg->lookups, stats);
    BENCH_SINK ^= checksum;
    fht_deinit(&table);
    free(keys);
    free(lookups);
    free(times);
    return 1;
}

static int bench_batch_lookup_90(const bench_config *cfg, uint32_t load_permille, bench_stats *stats) {
    uint64_t entry_count = entries_for_load(cfg, load_permille);
    uint64_t capacity = load_capacity_for_scale(cfg);
    uint64_t *keys = (uint64_t *)malloc((size_t)entry_count * sizeof(uint64_t));
    uint64_t *lookups = (uint64_t *)malloc((size_t)cfg->lookups * sizeof(uint64_t));
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;
    fht_table table;

    if (!keys || !lookups || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    generate_insert_keys(keys, entry_count);
    generate_lookup_keys(lookups, keys, entry_count, cfg->lookups);
    if (!fill_table_exact(&table, keys, entry_count, capacity)) {
        return 0;
    }

    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        LARGE_INTEGER start;
        LARGE_INTEGER end;

        if (round >= cfg->warmups) {
            fht_metrics_reset();
        }
        QueryPerformanceCounter(&start);
        checksum += fht_lookup_batch_sum(&table, lookups, cfg->lookups) + (uint64_t)round;
        QueryPerformanceCounter(&end);
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
    }

    stats_from_times(times, cfg->iterations, checksum, cfg->lookups, stats);
    BENCH_SINK ^= checksum;
    fht_deinit(&table);
    free(keys);
    free(lookups);
    free(times);
    return 1;
}

static int bench_map_lookup_90(const bench_config *cfg, uint32_t load_permille, bench_stats *stats, uint32_t mode, int sparse_keys, int batch) {
    uint64_t entry_count = entries_for_load(cfg, load_permille);
    uint64_t *keys = (uint64_t *)malloc((size_t)entry_count * sizeof(uint64_t));
    fht_item *items = (fht_item *)malloc((size_t)entry_count * sizeof(fht_item));
    uint64_t *lookups = (uint64_t *)malloc((size_t)cfg->lookups * sizeof(uint64_t));
    uint64_t *values = batch ? (uint64_t *)malloc((size_t)cfg->lookups * sizeof(uint64_t)) : 0;
    uint8_t *statuses = batch ? (uint8_t *)malloc((size_t)cfg->lookups) : 0;
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;
    fht_config config = fht_default_config();
    fht_map map;

    if (!keys || !items || !lookups || !times || (batch && (!values || !statuses)) || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    if (sparse_keys) {
        generate_sparse_insert_keys(keys, entry_count);
    } else {
        generate_insert_keys(keys, entry_count);
    }
    fill_items_from_keys(items, keys, entry_count);
    generate_lookup_keys(lookups, keys, entry_count, cfg->lookups);
    config.mode = mode;
    config.workload = FHT_WORKLOAD_LOOKUP_THROUGHPUT;
    config.expected_size = entry_count;
    if (fht_map_build(&map, items, entry_count, &config) != FHT_OK) {
        return 0;
    }

    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        uint64_t local = 0;
        uint64_t i;

        if (round >= cfg->warmups) {
            fht_metrics_reset();
        }
        QueryPerformanceCounter(&start);
        if (batch) {
            if (fht_map_lookup_batch(&map, lookups, values, statuses, cfg->lookups) != FHT_OK) {
                return 0;
            }
        } else {
            for (i = 0; i < cfg->lookups; i += 1) {
                uint64_t value = 0;
                int status = fht_map_lookup(&map, lookups[i], &value);
                local ^= value + (uint64_t)status;
            }
        }
        QueryPerformanceCounter(&end);
        if (batch) {
            for (i = 0; i < cfg->lookups; i += 1) {
                local ^= values[i] + (uint64_t)statuses[i];
            }
        }
        checksum += local + (uint64_t)round + (uint64_t)fht_map_backend(&map);
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
    }

    stats_from_times(times, cfg->iterations, checksum, cfg->lookups, stats);
    BENCH_SINK ^= checksum;
    fht_map_deinit(&map);
    free(keys);
    free(items);
    free(lookups);
    free(values);
    free(statuses);
    free(times);
    return 1;
}

static int bench_direct_index_90(const bench_config *cfg, uint32_t load_permille, bench_stats *stats, int hot) {
    uint64_t entry_count = hot ? 4096u : entries_for_load(cfg, load_permille);
    uint64_t lookup_count = cfg->lookups;
    uint64_t *values = (uint64_t *)malloc((size_t)entry_count * sizeof(uint64_t));
    uint64_t *lookups = (uint64_t *)malloc((size_t)lookup_count * sizeof(uint64_t));
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;
    uint64_t i;

    if (!values || !lookups || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    for (i = 0; i < entry_count; i += 1) {
        values[i] = value_for(i << 1);
    }
    for (i = 0; i < lookup_count; i += 1) {
        if ((i % 10u) == 0) {
            lookups[i] = (entry_count << 1) + 1u + (i << 1);
        } else {
            lookups[i] = ((i * UINT64_C(11400714819323198485)) % entry_count) << 1;
        }
    }

    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        uint64_t local = 0;

        QueryPerformanceCounter(&start);
        for (i = 0; i < lookup_count; i += 1) {
            uint64_t key = lookups[i];
            uint64_t index = key >> 1;
            if ((key & 1u) == 0 && index < entry_count) {
                local += values[index];
            } else {
                local += UINT64_C(0x9e3779b97f4a7c15);
            }
        }
        QueryPerformanceCounter(&end);
        checksum += local + (uint64_t)round;
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
    }

    stats_from_times(times, cfg->iterations, checksum, lookup_count, stats);
    BENCH_SINK ^= checksum;
    free(values);
    free(lookups);
    free(times);
    return 1;
}

static int bench_direct_index_chain(const bench_config *cfg, bench_stats *stats, int hot) {
    uint64_t entry_count = hot ? 4096u : load_capacity_for_scale(cfg);
    uint64_t mask = entry_count - 1u;
    uint64_t *next = (uint64_t *)malloc((size_t)entry_count * sizeof(uint64_t));
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;
    uint64_t i;

    if (!next || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    for (i = 0; i < entry_count; i += 1) {
        next[i] = (i * UINT64_C(11400714819323198485) + UINT64_C(1)) & mask;
    }

    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        uint64_t index = (uint64_t)round & mask;
        uint64_t local = 0;

        QueryPerformanceCounter(&start);
        for (i = 0; i < cfg->lookups; i += 1) {
            index = next[index];
            local += value_for(index << 1);
        }
        QueryPerformanceCounter(&end);
        checksum += local + index + (uint64_t)round;
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
    }

    stats_from_times(times, cfg->iterations, checksum, cfg->lookups, stats);
    BENCH_SINK ^= checksum;
    free(next);
    free(times);
    return 1;
}

static int bench_lookup_chain(const bench_config *cfg, uint32_t load_permille, bench_stats *stats, int hot) {
    uint64_t entry_count = hot ? 4096u : entries_for_load(cfg, load_permille);
    uint64_t capacity = hot ? next_power_of_two(entry_count * 2u) : load_capacity_for_scale(cfg);
    uint64_t *keys = (uint64_t *)malloc((size_t)entry_count * sizeof(uint64_t));
    uint64_t *values = (uint64_t *)malloc((size_t)entry_count * sizeof(uint64_t));
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;
    fht_table table;
    uint64_t i;

    if (!keys || !values || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    generate_insert_keys(keys, entry_count);
    for (i = 0; i < entry_count; i += 1) {
        uint64_t next_index = (i * UINT64_C(11400714819323198485) + UINT64_C(1)) % entry_count;
        values[i] = keys[next_index];
    }
    if (!fill_table_values(&table, keys, values, entry_count, capacity)) {
        return 0;
    }

    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        uint64_t key = keys[(uint64_t)round % entry_count];
        uint64_t local = 0;

        if (round >= cfg->warmups) {
            fht_metrics_reset();
        }
        QueryPerformanceCounter(&start);
        for (i = 0; i < cfg->lookups; i += 1) {
            uint64_t next_key = 0;
            if (fht_lookup(&table, key, &next_key) != FHT_OK) {
                return 0;
            }
            key = next_key;
            local += key;
        }
        QueryPerformanceCounter(&end);
        checksum += local + key + (uint64_t)round;
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
    }

    stats_from_times(times, cfg->iterations, checksum, cfg->lookups, stats);
    BENCH_SINK ^= checksum;
    fht_deinit(&table);
    free(keys);
    free(values);
    free(times);
    return 1;
}

static int bench_tiny_lookup_90(const bench_config *cfg, uint32_t load_permille, bench_stats *stats) {
    bench_config tiny = *cfg;
    (void)load_permille;
    tiny.inserts = 4096u;
    return bench_lookup_90(&tiny, 500, stats);
}

static int bench_tiny_batch_lookup_90(const bench_config *cfg, uint32_t load_permille, bench_stats *stats) {
    bench_config tiny = *cfg;
    (void)load_permille;
    tiny.inserts = 4096u;
    return bench_batch_lookup_90(&tiny, 500, stats);
}

static int bench_loop_floor(const bench_config *cfg, bench_stats *stats) {
    uint64_t *lookups = (uint64_t *)malloc((size_t)cfg->lookups * sizeof(uint64_t));
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;
    uint64_t i;

    if (!lookups || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    generate_insert_keys(lookups, cfg->lookups);
    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        uint64_t local = 0;
        QueryPerformanceCounter(&start);
        for (i = 0; i < cfg->lookups; i += 1) {
            local += lookups[i];
        }
        QueryPerformanceCounter(&end);
        checksum += local + (uint64_t)round;
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
    }
    stats_from_times(times, cfg->iterations, checksum, cfg->lookups, stats);
    BENCH_SINK ^= checksum;
    free(lookups);
    free(times);
    return 1;
}

static int bench_hash_only(const bench_config *cfg, bench_stats *stats) {
    uint64_t *lookups = (uint64_t *)malloc((size_t)cfg->lookups * sizeof(uint64_t));
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;
    uint64_t i;

    if (!lookups || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    generate_insert_keys(lookups, cfg->lookups);
    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        uint64_t local = 0;
        QueryPerformanceCounter(&start);
        for (i = 0; i < cfg->lookups; i += 1) {
            local += hash_key_bench(lookups[i]);
        }
        QueryPerformanceCounter(&end);
        checksum += local + (uint64_t)round;
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
    }
    stats_from_times(times, cfg->iterations, checksum, cfg->lookups, stats);
    BENCH_SINK ^= checksum;
    free(lookups);
    free(times);
    return 1;
}

static int bench_delete_lookup(const bench_config *cfg, uint32_t load_permille, bench_stats *stats) {
    uint64_t entry_count = entries_for_load(cfg, load_permille);
    uint64_t capacity = load_capacity_for_scale(cfg);
    uint64_t *keys = (uint64_t *)malloc((size_t)entry_count * sizeof(uint64_t));
    uint64_t *lookups = (uint64_t *)malloc((size_t)cfg->lookups * sizeof(uint64_t));
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;

    if (!keys || !lookups || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    generate_insert_keys(keys, entry_count);
    generate_lookup_keys(lookups, keys, entry_count, cfg->lookups);

    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        uint64_t i;
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        uint64_t local = 0;
        fht_table table;
        if (!fill_table_exact(&table, keys, entry_count, capacity)) {
            return 0;
        }
        for (i = 0; i < entry_count; i += 4) {
            if (round >= cfg->warmups && i == 0) {
                fht_metrics_reset();
            }
            if (fht_delete(&table, keys[i], 0) != FHT_OK) {
                return 0;
            }
        }

        QueryPerformanceCounter(&start);
        for (i = 0; i < cfg->lookups; i += 1) {
            uint64_t value = 0;
            int status = fht_lookup(&table, lookups[i], &value);
            local ^= value + (uint64_t)status;
        }
        QueryPerformanceCounter(&end);
        checksum += local + table.tombstones + (uint64_t)round;
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
        fht_deinit(&table);
    }

    stats_from_times(times, cfg->iterations, checksum, cfg->lookups, stats);
    BENCH_SINK ^= checksum;
    free(keys);
    free(lookups);
    free(times);
    return 1;
}

static int bench_mixed(const bench_config *cfg, uint32_t load_permille, bench_stats *stats) {
    uint64_t op_count = cfg->lookups;
    uint64_t base_count = entries_for_load(cfg, load_permille);
    uint64_t capacity = load_capacity_for_scale(cfg);
    uint64_t insert_op_count = (op_count / 5u) + 1u;
    uint64_t total_keys = base_count + insert_op_count;
    uint64_t *keys = (uint64_t *)malloc((size_t)total_keys * sizeof(uint64_t));
    uint64_t *ops = (uint64_t *)malloc((size_t)op_count * sizeof(uint64_t));
    uint8_t *is_insert = (uint8_t *)malloc((size_t)op_count);
    uint64_t *times = (uint64_t *)malloc((size_t)cfg->iterations * sizeof(uint64_t));
    uint64_t collected = 0;
    uint64_t checksum = 0;
    uint32_t round;
    LARGE_INTEGER freq;
    uint64_t i;
    uint64_t insert_cursor = base_count;

    if (!keys || !ops || !is_insert || !times || !QueryPerformanceFrequency(&freq)) {
        return 0;
    }
    generate_insert_keys(keys, total_keys);
    for (i = 0; i < op_count; i += 1) {
        is_insert[i] = (uint8_t)((i % 5u) == 0);
        if (is_insert[i] && insert_cursor < total_keys) {
            ops[i] = keys[insert_cursor++];
        } else {
            ops[i] = keys[(i * UINT64_C(11995408973635179863)) % base_count];
        }
    }

    for (round = 0; round < cfg->warmups + cfg->iterations; round += 1) {
        LARGE_INTEGER start;
        LARGE_INTEGER end;
        uint64_t local = 0;
        fht_table table;
        if (!fill_table_exact(&table, keys, base_count, capacity)) {
            return 0;
        }
        if (round >= cfg->warmups) {
            fht_metrics_reset();
        }

        QueryPerformanceCounter(&start);
        for (i = 0; i < op_count; i += 1) {
            if (is_insert[i]) {
                local ^= (uint64_t)fht_put(&table, ops[i], value_for(ops[i]), 0);
            } else {
                uint64_t value = 0;
                int status = fht_lookup(&table, ops[i], &value);
                local ^= value + (uint64_t)status;
            }
        }
        QueryPerformanceCounter(&end);
        checksum += local + table.size + (uint64_t)round;
        if (round >= cfg->warmups) {
            times[collected++] = elapsed_ns(start, end, freq);
        }
        fht_deinit(&table);
    }

    stats_from_times(times, cfg->iterations, checksum, op_count, stats);
    BENCH_SINK ^= checksum;
    free(keys);
    free(ops);
    free(is_insert);
    free(times);
    return 1;
}

static int parse_u32(const char *text, uint32_t *out) {
    char *end = 0;
    unsigned long value = strtoul(text, &end, 10);
    if (!text[0] || *end || value > UINT32_MAX) {
        return 0;
    }
    *out = (uint32_t)value;
    return 1;
}

static bench_config config_for_mode(int quick) {
    bench_config cfg;
    if (quick) {
        cfg.inserts = 100000u;
        cfg.lookups = 500000u;
        cfg.iterations = 3;
        cfg.warmups = 1;
    } else {
        cfg.inserts = FHT_BENCH_FULL_INSERTS;
        cfg.lookups = FHT_BENCH_FULL_LOOKUPS;
        cfg.iterations = 5;
        cfg.warmups = 1;
    }
    return cfg;
}

int main(int argc, char **argv) {
    int quick = 0;
    const char *case_name;
    uint32_t load_permille;
    bench_config cfg;
    bench_stats stats;
    int ok = 0;

    if (argc != 4) {
        fprintf(stderr, "usage: fht_bench.exe <quick|full> <case> <load-permille>\n");
        return 2;
    }
    if (strcmp(argv[1], "quick") == 0) {
        quick = 1;
    } else if (strcmp(argv[1], "full") == 0) {
        quick = 0;
    } else {
        return 2;
    }
    case_name = argv[2];
    if (!parse_u32(argv[3], &load_permille) || load_permille == 0 || load_permille >= 1000) {
        return 2;
    }

    cfg = config_for_mode(quick);
    memset(&stats, 0, sizeof(stats));
    prepare_benchmark_thread();

    if (strcmp(case_name, "insert-reserved") == 0) {
        ok = bench_insert_reserved(&cfg, load_permille, &stats);
    } else if (strcmp(case_name, "insert-resize") == 0) {
        ok = bench_insert_resize(&cfg, &stats);
    } else if (strcmp(case_name, "lookup-90") == 0) {
        ok = bench_lookup_90(&cfg, load_permille, &stats);
    } else if (strcmp(case_name, "batch-lookup-90") == 0) {
        ok = bench_batch_lookup_90(&cfg, load_permille, &stats);
    } else if (strcmp(case_name, "dense-map-lookup-90") == 0) {
        ok = bench_map_lookup_90(&cfg, load_permille, &stats, FHT_MODE_DENSE, 0, 0);
    } else if (strcmp(case_name, "dense-map-batch-90") == 0) {
        ok = bench_map_lookup_90(&cfg, load_permille, &stats, FHT_MODE_DENSE, 0, 1);
    } else if (strcmp(case_name, "static-map-lookup-90") == 0) {
        ok = bench_map_lookup_90(&cfg, load_permille, &stats, FHT_MODE_STATIC, 1, 0);
    } else if (strcmp(case_name, "static-map-batch-90") == 0) {
        ok = bench_map_lookup_90(&cfg, load_permille, &stats, FHT_MODE_STATIC, 1, 1);
    } else if (strcmp(case_name, "mutable-map-lookup-90") == 0) {
        ok = bench_map_lookup_90(&cfg, load_permille, &stats, FHT_MODE_MUTABLE, 1, 0);
    } else if (strcmp(case_name, "mutable-map-batch-90") == 0) {
        ok = bench_map_lookup_90(&cfg, load_permille, &stats, FHT_MODE_MUTABLE, 1, 1);
    } else if (strcmp(case_name, "auto-map-lookup-90") == 0) {
        ok = bench_map_lookup_90(&cfg, load_permille, &stats, FHT_MODE_AUTO, 0, 0);
    } else if (strcmp(case_name, "auto-map-batch-90") == 0) {
        ok = bench_map_lookup_90(&cfg, load_permille, &stats, FHT_MODE_AUTO, 0, 1);
    } else if (strcmp(case_name, "direct-index-90") == 0) {
        ok = bench_direct_index_90(&cfg, load_permille, &stats, 0);
    } else if (strcmp(case_name, "direct-index-hot") == 0) {
        ok = bench_direct_index_90(&cfg, load_permille, &stats, 1);
    } else if (strcmp(case_name, "direct-index-chain") == 0) {
        ok = bench_direct_index_chain(&cfg, &stats, 0);
    } else if (strcmp(case_name, "direct-index-chain-hot") == 0) {
        ok = bench_direct_index_chain(&cfg, &stats, 1);
    } else if (strcmp(case_name, "tiny-lookup-90") == 0) {
        ok = bench_tiny_lookup_90(&cfg, load_permille, &stats);
    } else if (strcmp(case_name, "tiny-batch-lookup-90") == 0) {
        ok = bench_tiny_batch_lookup_90(&cfg, load_permille, &stats);
    } else if (strcmp(case_name, "lookup-chain") == 0) {
        ok = bench_lookup_chain(&cfg, load_permille, &stats, 0);
    } else if (strcmp(case_name, "lookup-chain-hot") == 0) {
        ok = bench_lookup_chain(&cfg, load_permille, &stats, 1);
    } else if (strcmp(case_name, "loop-floor") == 0) {
        ok = bench_loop_floor(&cfg, &stats);
    } else if (strcmp(case_name, "hash-only") == 0) {
        ok = bench_hash_only(&cfg, &stats);
    } else if (strcmp(case_name, "delete-lookup") == 0) {
        ok = bench_delete_lookup(&cfg, load_permille, &stats);
    } else if (strcmp(case_name, "mixed") == 0) {
        ok = bench_mixed(&cfg, load_permille, &stats);
    } else {
        return 2;
    }

    if (!ok) {
        return 1;
    }

    printf("%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n",
        (unsigned long long)stats.ops,
        (unsigned long long)stats.min_ns,
        (unsigned long long)stats.median_ns,
        (unsigned long long)stats.p95_ns,
        (unsigned long long)stats.checksum,
        (unsigned long long)stats.metrics.probe_groups,
        (unsigned long long)stats.metrics.max_probe_groups,
        (unsigned long long)stats.metrics.metadata_matches,
        (unsigned long long)stats.metrics.key_compares,
        (unsigned long long)stats.metrics.tombstone_hits,
        (unsigned long long)stats.metrics.resize_count,
        (unsigned long long)stats.metrics.lookup_calls,
        (unsigned long long)stats.metrics.insert_calls,
        (unsigned long long)stats.metrics.delete_calls,
        (unsigned long long)stats.metrics.update_calls);
    return 0;
}
