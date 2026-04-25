#ifndef FHT_H
#define FHT_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FHT_OK 0
#define FHT_ERR_INVALID 1
#define FHT_ERR_OOM 2
#define FHT_ERR_OVERFLOW 3
#define FHT_ERR_EXISTS 4
#define FHT_NOT_FOUND 5

#define FHT_MODE_AUTO 0u
#define FHT_MODE_DENSE 1u
#define FHT_MODE_STATIC 2u
#define FHT_MODE_MUTABLE 3u

#define FHT_WORKLOAD_DEFAULT 0u
#define FHT_WORKLOAD_LOOKUP_THROUGHPUT 1u
#define FHT_WORKLOAD_SCALAR_LATENCY 2u
#define FHT_WORKLOAD_MIXED 3u

#define FHT_HASH_DEFAULT 0u
#define FHT_HASH_SPLITMIX 1u
#define FHT_HASH_RRMXMX 2u
#define FHT_HASH_FAST 3u

#define FHT_BACKEND_NONE 0u
#define FHT_BACKEND_DENSE 1u
#define FHT_BACKEND_STATIC 2u
#define FHT_BACKEND_MUTABLE 3u

#define FHT_MAP_FLAG_DENSE_POWER2_STRIDE 1u

typedef struct fht_table {
    uint8_t *ctrl;
    uint64_t *keys;
    uint64_t *values;
    uint64_t *slots;
    uint64_t capacity;
    uint64_t size;
    uint64_t tombstones;
} fht_table;

typedef struct fht_metrics {
    uint64_t probe_groups;
    uint64_t max_probe_groups;
    uint64_t metadata_matches;
    uint64_t key_compares;
    uint64_t tombstone_hits;
    uint64_t resize_count;
    uint64_t lookup_calls;
    uint64_t insert_calls;
    uint64_t delete_calls;
    uint64_t update_calls;
} fht_metrics;

typedef struct fht_config {
    uint32_t mode;
    uint32_t workload;
    uint32_t hash_policy;
    uint32_t reserved;
    uint64_t max_memory;
    uint64_t expected_size;
} fht_config;

typedef struct fht_item {
    uint64_t key;
    uint64_t value;
} fht_item;

typedef struct fht_hw_caps {
    uint32_t cache_line_size;
    uint32_t has_avx2;
    uint32_t has_avx512bw;
    uint32_t has_bmi1;
    uint32_t has_bmi2;
    uint32_t has_lzcnt;
} fht_hw_caps;

typedef struct fht_map {
    uint32_t backend;
    uint32_t flags;
    uint32_t dense_shift;
    uint32_t reserved;
    fht_config config;
    uint64_t size;
    uint64_t min_key;
    uint64_t range;
    uint64_t dense_stride;
    uint8_t *dense_present;
    uint64_t *dense_values;
    fht_table table;
} fht_map;

int fht_init(fht_table *table, uint64_t initial_capacity);
fht_table *fht_create(uint64_t initial_capacity);
void fht_deinit(fht_table *table);
void fht_destroy(fht_table *table);

int fht_reserve(fht_table *table, uint64_t additional);
int fht_resize(fht_table *table, uint64_t min_capacity);
void fht_clear(fht_table *table);

int fht_insert(fht_table *table, uint64_t key, uint64_t value);
int fht_update(fht_table *table, uint64_t key, uint64_t value);
int fht_put(fht_table *table, uint64_t key, uint64_t value, int *inserted);
int fht_lookup(const fht_table *table, uint64_t key, uint64_t *out_value);
uint64_t fht_hash_u64(uint64_t key);
int fht_lookup_prehashed(const fht_table *table, uint64_t key, uint64_t hash, uint64_t *out_value);
int fht_lookup_batch(const fht_table *table, const uint64_t *keys, uint64_t *values, uint8_t *statuses, uint64_t count);
uint64_t fht_lookup_batch_sum(const fht_table *table, const uint64_t *keys, uint64_t count);
int fht_delete(fht_table *table, uint64_t key, uint64_t *old_value);

uint64_t fht_size(const fht_table *table);
uint64_t fht_capacity(const fht_table *table);
int fht_validate(const fht_table *table);
void fht_metrics_reset(void);
void fht_metrics_snapshot(fht_metrics *out_metrics);

fht_config fht_default_config(void);
void fht_config_init(fht_config *config);
void fht_detect_hw(fht_hw_caps *out_caps);

int fht_map_build(fht_map *map, const fht_item *items, uint64_t count, const fht_config *config);
void fht_map_deinit(fht_map *map);
uint32_t fht_map_backend(const fht_map *map);
uint64_t fht_map_size(const fht_map *map);
int fht_map_lookup(const fht_map *map, uint64_t key, uint64_t *out_value);
int fht_map_lookup_prehashed(const fht_map *map, uint64_t key, uint64_t hash, uint64_t *out_value);
int fht_map_lookup_batch(const fht_map *map, const uint64_t *keys, uint64_t *values, uint8_t *statuses, uint64_t count);
int fht_map_put(fht_map *map, uint64_t key, uint64_t value, int *inserted);
int fht_map_delete(fht_map *map, uint64_t key, uint64_t *old_value);
int fht_map_validate(const fht_map *map);

#ifdef __cplusplus
}
#endif

#endif
