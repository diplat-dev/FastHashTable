#include "fht.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static void fail_at(const char *expr, const char *file, int line) {
    fprintf(stderr, "%s:%d: failed: %s\n", file, line, expr);
    exit(1);
}

#define CHECK(expr) do { if (!(expr)) fail_at(#expr, __FILE__, __LINE__); } while (0)

static uint64_t key_for(uint64_t i) {
    return (i * UINT64_C(0x9e3779b97f4a7c15)) ^ (i >> 17);
}

static uint64_t value_for(uint64_t key) {
    return key ^ UINT64_C(0xa0761d6478bd642f);
}

static void basic_api_test(void) {
    fht_table table;
    uint64_t value = 0;
    uint64_t old_value = 0;
    int inserted = -1;

    CHECK(fht_init(&table, 0) == FHT_OK);
    CHECK(fht_size(&table) == 0);
    CHECK(fht_capacity(&table) == 0);
    CHECK(fht_lookup(&table, 1, &value) == FHT_NOT_FOUND);
    CHECK(fht_validate(&table) == FHT_OK);

    CHECK(fht_put(&table, 1, UINT64_MAX, &inserted) == FHT_OK);
    CHECK(inserted == 1);
    CHECK(fht_lookup(&table, 1, &value) == FHT_OK);
    CHECK(value == UINT64_MAX);

    CHECK(fht_put(&table, 1, 2, &inserted) == FHT_OK);
    CHECK(inserted == 0);
    CHECK(fht_lookup(&table, 1, &value) == FHT_OK);
    CHECK(value == 2);
    CHECK(fht_insert(&table, 1, 3) == FHT_ERR_EXISTS);
    CHECK(fht_update(&table, 1, 4) == FHT_OK);
    CHECK(fht_update(&table, 2, 4) == FHT_NOT_FOUND);
    CHECK(fht_lookup(&table, 1, &value) == FHT_OK);
    CHECK(value == 4);

    CHECK(fht_delete(&table, 1, &old_value) == FHT_OK);
    CHECK(old_value == 4);
    CHECK(fht_lookup(&table, 1, &value) == FHT_NOT_FOUND);
    CHECK(fht_delete(&table, 1, 0) == FHT_NOT_FOUND);
    CHECK(fht_insert(&table, 1, 5) == FHT_OK);
    CHECK(fht_lookup(&table, 1, &value) == FHT_OK);
    CHECK(value == 5);
    CHECK(fht_validate(&table) == FHT_OK);

    fht_deinit(&table);
}

static void full_range_test(void) {
    fht_table table;
    uint64_t value = 123;

    CHECK(fht_init(&table, 2) == FHT_OK);
    CHECK(fht_insert(&table, 0, UINT64_MAX) == FHT_OK);
    CHECK(fht_insert(&table, UINT64_MAX, 0) == FHT_OK);
    CHECK(fht_lookup(&table, 0, &value) == FHT_OK);
    CHECK(value == UINT64_MAX);
    CHECK(fht_lookup(&table, UINT64_MAX, &value) == FHT_OK);
    CHECK(value == 0);
    CHECK(fht_validate(&table) == FHT_OK);
    fht_deinit(&table);
}

static void resize_and_probe_test(void) {
    fht_table table;
    uint64_t i;

    CHECK(fht_init(&table, 16) == FHT_OK);
    for (i = 0; i < 20000; i += 1) {
        uint64_t key = key_for(i);
        CHECK(fht_insert(&table, key, value_for(key)) == FHT_OK);
    }
    CHECK(fht_size(&table) == 20000);
    CHECK(fht_capacity(&table) >= 32768);
    CHECK(fht_validate(&table) == FHT_OK);

    for (i = 0; i < 20000; i += 1) {
        uint64_t key = key_for(i);
        uint64_t value = 0;
        CHECK(fht_lookup(&table, key, &value) == FHT_OK);
        CHECK(value == value_for(key));
    }

    CHECK(fht_resize(&table, 131072) == FHT_OK);
    CHECK(fht_capacity(&table) >= 131072);
    for (i = 0; i < 20000; i += 1) {
        uint64_t key = key_for(i);
        uint64_t value = 0;
        CHECK(fht_lookup(&table, key, &value) == FHT_OK);
        CHECK(value == value_for(key));
    }
    CHECK(fht_validate(&table) == FHT_OK);
    fht_deinit(&table);
}

static void delete_reinsert_test(void) {
    fht_table table;
    uint64_t i;

    CHECK(fht_init(&table, 1024) == FHT_OK);
    for (i = 0; i < 4096; i += 1) {
        uint64_t key = i << 32;
        CHECK(fht_put(&table, key, i, 0) == FHT_OK);
    }
    for (i = 0; i < 4096; i += 2) {
        uint64_t old_value = 0;
        CHECK(fht_delete(&table, i << 32, &old_value) == FHT_OK);
        CHECK(old_value == i);
    }
    for (i = 1; i < 4096; i += 2) {
        uint64_t value = 0;
        CHECK(fht_lookup(&table, i << 32, &value) == FHT_OK);
        CHECK(value == i);
    }
    for (i = 0; i < 4096; i += 2) {
        uint64_t value = 0;
        CHECK(fht_lookup(&table, i << 32, &value) == FHT_NOT_FOUND);
    }
    for (i = 0; i < 4096; i += 2) {
        uint64_t key = i << 32;
        CHECK(fht_insert(&table, key, i + 1000000) == FHT_OK);
    }
    for (i = 0; i < 4096; i += 1) {
        uint64_t value = 0;
        CHECK(fht_lookup(&table, i << 32, &value) == FHT_OK);
        CHECK(value == (i & 1 ? i : i + 1000000));
    }
    CHECK(fht_validate(&table) == FHT_OK);
    fht_deinit(&table);
}

static void reserve_clear_create_test(void) {
    fht_table *table = fht_create(0);
    uint64_t i;

    CHECK(table != 0);
    CHECK(fht_reserve(table, 10000) == FHT_OK);
    CHECK(fht_capacity(table) >= 16384);
    for (i = 0; i < 10000; i += 1) {
        CHECK(fht_insert(table, i, i + 1) == FHT_OK);
    }
    fht_clear(table);
    CHECK(fht_size(table) == 0);
    CHECK(fht_capacity(table) >= 16384);
    for (i = 0; i < 10000; i += 1) {
        uint64_t value = 0;
        CHECK(fht_lookup(table, i, &value) == FHT_NOT_FOUND);
    }
    CHECK(fht_insert(table, 42, 99) == FHT_OK);
    CHECK(fht_validate(table) == FHT_OK);
    fht_destroy(table);
}

static void metrics_api_test(void) {
    fht_metrics metrics;
    fht_table table;
    uint64_t value = 0;

    CHECK(fht_init(&table, 16) == FHT_OK);
    fht_metrics_reset();
    CHECK(fht_insert(&table, 123, 456) == FHT_OK);
    CHECK(fht_lookup(&table, 123, &value) == FHT_OK);
    CHECK(value == 456);
    fht_metrics_snapshot(&metrics);
    CHECK(metrics.max_probe_groups <= metrics.probe_groups);
    fht_metrics_snapshot(0);
    fht_deinit(&table);
}

static void batch_lookup_test(void) {
    fht_table table;
    uint64_t keys[6] = {10, 20, 30, 40, 50, 60};
    uint64_t lookups[8] = {10, 20, 12345, 30, 60, 77777, 40, 50};
    uint64_t expected = 0;
    uint64_t actual;
    uint64_t i;

    CHECK(fht_init(&table, 16) == FHT_OK);
    for (i = 0; i < 6; i += 1) {
        CHECK(fht_insert(&table, keys[i], keys[i] + 1) == FHT_OK);
    }
    for (i = 0; i < 8; i += 1) {
        uint64_t value = 0;
        if (fht_lookup(&table, lookups[i], &value) == FHT_OK) {
            expected += value;
        } else {
            expected += UINT64_C(0x9e3779b97f4a7c15);
        }
    }
    actual = fht_lookup_batch_sum(&table, lookups, 8);
    CHECK(actual == expected);
    CHECK(fht_lookup_batch_sum(&table, 0, 8) == 0);
    fht_deinit(&table);
}

static void map_dense_test(void) {
    fht_item items[5] = {
        {100, UINT64_MAX},
        {102, 22},
        {104, 44},
        {107, 77},
        {108, 88},
    };
    uint64_t lookups[7] = {99, 100, 101, 102, 107, 108, 109};
    uint64_t values[7];
    uint8_t statuses[7];
    fht_config config = fht_default_config();
    fht_map map;
    uint64_t value = 0;
    uint64_t old_value = 0;
    int inserted = -1;

    config.mode = FHT_MODE_DENSE;
    CHECK(fht_map_build(&map, items, 5, &config) == FHT_OK);
    CHECK(fht_map_backend(&map) == FHT_BACKEND_DENSE);
    CHECK(fht_map_size(&map) == 5);
    CHECK(fht_map_validate(&map) == FHT_OK);
    CHECK(fht_map_lookup(&map, 100, &value) == FHT_OK);
    CHECK(value == UINT64_MAX);
    CHECK(fht_map_lookup(&map, 101, &value) == FHT_NOT_FOUND);
    CHECK(fht_map_lookup_prehashed(&map, 107, fht_hash_u64(107), &value) == FHT_OK);
    CHECK(value == 77);
    CHECK(fht_map_lookup_batch(&map, lookups, values, statuses, 7) == FHT_OK);
    CHECK(statuses[0] == FHT_NOT_FOUND);
    CHECK(statuses[1] == FHT_OK && values[1] == UINT64_MAX);
    CHECK(statuses[2] == FHT_NOT_FOUND);
    CHECK(statuses[3] == FHT_OK && values[3] == 22);
    CHECK(statuses[4] == FHT_OK && values[4] == 77);
    CHECK(statuses[5] == FHT_OK && values[5] == 88);
    CHECK(statuses[6] == FHT_NOT_FOUND);
    CHECK(fht_map_put(&map, 101, 11, &inserted) == FHT_OK);
    CHECK(inserted == 1);
    CHECK(fht_map_lookup(&map, 101, &value) == FHT_OK && value == 11);
    CHECK(fht_map_delete(&map, 102, &old_value) == FHT_OK && old_value == 22);
    CHECK(fht_map_lookup(&map, 102, &value) == FHT_NOT_FOUND);
    CHECK(fht_map_put(&map, 1000, 1, 0) == FHT_ERR_INVALID);
    CHECK(fht_map_validate(&map) == FHT_OK);
    fht_map_deinit(&map);
}

static void map_static_test(void) {
    fht_item items[6];
    fht_item dupes[2] = {{1, 10}, {1, 20}};
    fht_config config = fht_default_config();
    fht_map map;
    uint64_t keys[8];
    uint64_t values[8];
    uint8_t statuses[8];
    uint64_t value = 0;
    uint64_t i;

    for (i = 0; i < 6; i += 1) {
        items[i].key = key_for(i + 1000);
        items[i].value = value_for(items[i].key);
    }
    config.mode = FHT_MODE_STATIC;
    CHECK(fht_map_build(&map, items, 6, &config) == FHT_OK);
    CHECK(fht_map_backend(&map) == FHT_BACKEND_STATIC);
    CHECK(fht_map_validate(&map) == FHT_OK);
    for (i = 0; i < 6; i += 1) {
        CHECK(fht_map_lookup(&map, items[i].key, &value) == FHT_OK);
        CHECK(value == items[i].value);
        keys[i] = items[i].key;
    }
    keys[6] = 123;
    keys[7] = UINT64_MAX;
    CHECK(fht_map_lookup_batch(&map, keys, values, statuses, 8) == FHT_OK);
    for (i = 0; i < 6; i += 1) {
        CHECK(statuses[i] == FHT_OK && values[i] == items[i].value);
    }
    CHECK(statuses[6] == FHT_NOT_FOUND);
    CHECK(statuses[7] == FHT_NOT_FOUND);
    CHECK(fht_map_put(&map, items[0].key, 1, 0) == FHT_ERR_INVALID);
    fht_map_deinit(&map);

    CHECK(fht_map_build(&map, dupes, 2, &config) == FHT_ERR_EXISTS);
}

static void map_mutable_test(void) {
    fht_item items[4] = {{10, 100}, {20, 200}, {30, 300}, {40, 400}};
    fht_config config = fht_default_config();
    fht_map map;
    uint64_t value = 0;
    uint64_t old_value = 0;
    int inserted = -1;

    config.mode = FHT_MODE_MUTABLE;
    config.expected_size = 16;
    CHECK(fht_map_build(&map, items, 4, &config) == FHT_OK);
    CHECK(fht_map_backend(&map) == FHT_BACKEND_MUTABLE);
    CHECK(fht_map_lookup_prehashed(&map, 20, fht_hash_u64(20), &value) == FHT_OK);
    CHECK(value == 200);
    CHECK(fht_map_put(&map, 50, 500, &inserted) == FHT_OK && inserted == 1);
    CHECK(fht_map_put(&map, 50, 501, &inserted) == FHT_OK && inserted == 0);
    CHECK(fht_map_lookup(&map, 50, &value) == FHT_OK && value == 501);
    CHECK(fht_map_delete(&map, 30, &old_value) == FHT_OK && old_value == 300);
    CHECK(fht_map_lookup(&map, 30, &value) == FHT_NOT_FOUND);
    CHECK(fht_map_validate(&map) == FHT_OK);
    fht_map_deinit(&map);
}

static void map_auto_selection_test(void) {
    fht_item dense[16];
    fht_item sparse[16];
    fht_config config = fht_default_config();
    fht_map map;
    uint64_t i;

    config.mode = FHT_MODE_AUTO;
    config.workload = FHT_WORKLOAD_LOOKUP_THROUGHPUT;
    for (i = 0; i < 16; i += 1) {
        dense[i].key = i * 2u;
        dense[i].value = i + 1u;
        sparse[i].key = key_for(i + 1u);
        sparse[i].value = i + 11u;
    }
    CHECK(fht_map_build(&map, dense, 16, &config) == FHT_OK);
    CHECK(fht_map_backend(&map) == FHT_BACKEND_DENSE);
    fht_map_deinit(&map);

    CHECK(fht_map_build(&map, sparse, 16, &config) == FHT_OK);
    CHECK(fht_map_backend(&map) == FHT_BACKEND_STATIC);
    fht_map_deinit(&map);

    config.workload = FHT_WORKLOAD_MIXED;
    CHECK(fht_map_build(&map, sparse, 16, &config) == FHT_OK);
    CHECK(fht_map_backend(&map) == FHT_BACKEND_MUTABLE);
    fht_map_deinit(&map);
}

static void hardware_caps_test(void) {
    fht_hw_caps caps;
    fht_detect_hw(&caps);
    CHECK(caps.cache_line_size >= 32);
}

static void invalid_inputs_test(void) {
    fht_table table;
    uint64_t value = 0;

    CHECK(fht_init(0, 0) == FHT_ERR_INVALID);
    CHECK(fht_lookup(0, 1, &value) == FHT_ERR_INVALID);
    CHECK(fht_lookup(&table, 1, 0) == FHT_ERR_INVALID);
    CHECK(fht_lookup_batch(0, 0, 0, 0, 0) == FHT_ERR_INVALID);
    CHECK(fht_map_build(0, 0, 0, 0) == FHT_ERR_INVALID);
    CHECK(fht_map_lookup(0, 1, &value) == FHT_ERR_INVALID);
    CHECK(fht_delete(0, 1, 0) == FHT_ERR_INVALID);
    CHECK(fht_reserve(0, 1) == FHT_ERR_INVALID);
    CHECK(fht_resize(0, 1) == FHT_ERR_INVALID);
    CHECK(fht_validate(0) == FHT_ERR_INVALID);

    CHECK(fht_init(&table, UINT64_MAX) == FHT_ERR_OVERFLOW);
}

int main(void) {
    basic_api_test();
    full_range_test();
    resize_and_probe_test();
    delete_reinsert_test();
    reserve_clear_create_test();
    metrics_api_test();
    batch_lookup_test();
    map_dense_test();
    map_static_test();
    map_mutable_test();
    map_auto_selection_test();
    hardware_caps_test();
    invalid_inputs_test();
    return 0;
}
