#include "fht.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <malloc.h>
#include <intrin.h>
#endif

#if defined(FHT_SIMD) && FHT_SIMD != 0
#include <immintrin.h>
#endif

#ifndef FHT_GROUP_WIDTH
#define FHT_GROUP_WIDTH 16
#endif

#ifndef FHT_SIMD
#define FHT_SIMD 0
#endif

#ifndef FHT_HASH_KIND
#define FHT_HASH_KIND 1
#endif

#ifndef FHT_MAX_LOAD_NUM
#define FHT_MAX_LOAD_NUM 7
#endif

#ifndef FHT_MAX_LOAD_DEN
#define FHT_MAX_LOAD_DEN 8
#endif

#ifndef FHT_TOMBSTONE_REBUILD_DIV
#define FHT_TOMBSTONE_REBUILD_DIV 4
#endif

#ifndef FHT_INSTRUMENT
#define FHT_INSTRUMENT 0
#endif

#ifndef FHT_PREFETCH_NEXT
#define FHT_PREFETCH_NEXT 0
#endif

#ifndef FHT_PACKED_SLOTS
#define FHT_PACKED_SLOTS 0
#endif

#ifndef FHT_BATCH_PREFETCH_DISTANCE
#define FHT_BATCH_PREFETCH_DISTANCE 32
#endif

#ifndef FHT_BATCH_BLOCK
#define FHT_BATCH_BLOCK 16
#endif

#if FHT_BATCH_BLOCK < 1 || FHT_BATCH_BLOCK > 64
#error "FHT_BATCH_BLOCK must be between 1 and 64"
#endif

#if FHT_GROUP_WIDTH != 16 && FHT_GROUP_WIDTH != 32 && FHT_GROUP_WIDTH != 64
#error "FHT_GROUP_WIDTH must be 16, 32, or 64"
#endif

#if FHT_SIMD == 1 && FHT_GROUP_WIDTH != 16
#error "FHT_SIMD=1 requires FHT_GROUP_WIDTH=16"
#endif

#if FHT_SIMD == 2 && FHT_GROUP_WIDTH != 32
#error "FHT_SIMD=2 requires FHT_GROUP_WIDTH=32"
#endif

#if FHT_SIMD == 3 && FHT_GROUP_WIDTH != 64
#error "FHT_SIMD=3 requires FHT_GROUP_WIDTH=64"
#endif

#if FHT_MAX_LOAD_DEN == 0 || FHT_MAX_LOAD_NUM == 0 || FHT_MAX_LOAD_NUM > FHT_MAX_LOAD_DEN
#error "invalid FHT_MAX_LOAD_NUM/FHT_MAX_LOAD_DEN"
#endif

#define FHT_CTRL_EMPTY ((uint8_t)0x80u)
#define FHT_CTRL_DELETED ((uint8_t)0xfeu)
#define FHT_FULL_MASK ((uint8_t)0x80u)
#define FHT_NO_SLOT UINT64_MAX
#define FHT_ALIGNMENT 64u
#define FHT_DENSE_AUTO_RANGE_FACTOR 4u
#define FHT_STATIC_LOAD_DEN 2u

typedef struct fht_slot_result {
    uint64_t index;
    int found;
    int was_deleted;
} fht_slot_result;

typedef struct fht_lookup_masks {
    uint64_t matches;
    uint64_t empty;
} fht_lookup_masks;

typedef struct fht_insert_masks {
    uint64_t matches;
    uint64_t empty;
    uint64_t deleted;
} fht_insert_masks;

#if FHT_INSTRUMENT
static fht_metrics FHT_METRICS;

#define FHT_METRIC_ADD(field, value) (FHT_METRICS.field += (uint64_t)(value))
#define FHT_METRIC_MAX(field, value) do { \
        uint64_t fht_metric_value__ = (uint64_t)(value); \
        if (FHT_METRICS.field < fht_metric_value__) { \
            FHT_METRICS.field = fht_metric_value__; \
        } \
    } while (0)
#else
#define FHT_METRIC_ADD(field, value) ((void)0)
#define FHT_METRIC_MAX(field, value) ((void)0)
#endif

static uint32_t fht_popcount(uint64_t mask) {
    return (uint32_t)__builtin_popcountll(mask);
}

static void *fht_alloc_aligned(size_t size) {
    if (size == 0) {
        return 0;
    }
#if defined(_WIN32)
    return _aligned_malloc(size, FHT_ALIGNMENT);
#else
    void *ptr = 0;
    if (posix_memalign(&ptr, FHT_ALIGNMENT, size) != 0) {
        return 0;
    }
    return ptr;
#endif
}

static void fht_free_aligned(void *ptr) {
    if (!ptr) {
        return;
    }
#if defined(_WIN32)
    _aligned_free(ptr);
#else
    free(ptr);
#endif
}

static uint64_t fht_key_at(const fht_table *table, uint64_t index) {
#if FHT_PACKED_SLOTS
    return table->slots[index * 2u];
#else
    return table->keys[index];
#endif
}

static uint64_t fht_value_at(const fht_table *table, uint64_t index) {
#if FHT_PACKED_SLOTS
    return table->slots[index * 2u + 1u];
#else
    return table->values[index];
#endif
}

static void fht_set_key_at(fht_table *table, uint64_t index, uint64_t key) {
#if FHT_PACKED_SLOTS
    table->slots[index * 2u] = key;
#else
    table->keys[index] = key;
#endif
}

static void fht_set_value_at(fht_table *table, uint64_t index, uint64_t value) {
#if FHT_PACKED_SLOTS
    table->slots[index * 2u + 1u] = value;
#else
    table->values[index] = value;
#endif
}

static uint64_t fht_mix_splitmix(uint64_t x) {
    x += UINT64_C(0x9e3779b97f4a7c15);
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static uint64_t fht_mix_rrmxmx(uint64_t x) {
    x ^= (x << 49) | (x >> 15);
    x ^= (x << 24) | (x >> 40);
    x *= UINT64_C(0x9fb21c651e98df25);
    x ^= x >> 35;
    x *= UINT64_C(0x9fb21c651e98df25);
    return x ^ (x >> 28);
}

static uint64_t fht_mix_fast(uint64_t x) {
    x ^= x >> 32;
    x *= UINT64_C(0xd6e8feb86659fd93);
    x ^= x >> 32;
    x *= UINT64_C(0xd6e8feb86659fd93);
    return x ^ (x >> 32);
}

static uint64_t fht_hash_key(uint64_t key) {
#if FHT_HASH_KIND == 2
    return fht_mix_rrmxmx(key);
#elif FHT_HASH_KIND == 3
    return fht_mix_fast(key);
#else
    return fht_mix_splitmix(key);
#endif
}

static uint8_t fht_fingerprint(uint64_t hash) {
    return (uint8_t)(hash & 0x7fu);
}

static uint64_t fht_probe_start(uint64_t hash, uint64_t mask) {
    return (hash >> 7) & mask;
}

static uint64_t fht_max_load_for_capacity(uint64_t capacity) {
    uint64_t max_load;
    if (capacity == 0) {
        return 0;
    }
    max_load = (capacity / FHT_MAX_LOAD_DEN) * FHT_MAX_LOAD_NUM +
        ((capacity % FHT_MAX_LOAD_DEN) * FHT_MAX_LOAD_NUM) / FHT_MAX_LOAD_DEN;
    if (max_load >= capacity) {
        max_load = capacity - 1;
    }
    if (max_load == 0) {
        max_load = 1;
    }
    return max_load;
}

static int fht_add_overflow_u64(uint64_t a, uint64_t b, uint64_t *out) {
    if (a > UINT64_MAX - b) {
        return 1;
    }
    *out = a + b;
    return 0;
}

static int fht_mul_overflow_size(uint64_t a, size_t b, size_t *out) {
    if (a > (uint64_t)(SIZE_MAX / b)) {
        return 1;
    }
    *out = (size_t)a * b;
    return 0;
}

static int fht_next_power_of_two(uint64_t min_value, uint64_t *out) {
    uint64_t x;
    if (min_value <= 1) {
        *out = 1;
        return FHT_OK;
    }
    if (min_value > (UINT64_C(1) << 63)) {
        return FHT_ERR_OVERFLOW;
    }
    x = min_value - 1;
    x |= x >> 1;
    x |= x >> 2;
    x |= x >> 4;
    x |= x >> 8;
    x |= x >> 16;
    x |= x >> 32;
    *out = x + 1;
    return FHT_OK;
}

static int fht_normalize_capacity(uint64_t requested, uint64_t *out) {
    uint64_t min_capacity = requested;
    int status;
    if (min_capacity == 0) {
        *out = 0;
        return FHT_OK;
    }
    if (min_capacity < FHT_GROUP_WIDTH) {
        min_capacity = FHT_GROUP_WIDTH;
    }
    status = fht_next_power_of_two(min_capacity, out);
    if (status != FHT_OK) {
        return status;
    }
    if (*out < FHT_GROUP_WIDTH) {
        return FHT_ERR_OVERFLOW;
    }
    return FHT_OK;
}

static int fht_capacity_for_size(uint64_t size, uint64_t requested, uint64_t *out) {
    uint64_t capacity;
    int status = fht_normalize_capacity(requested, &capacity);
    if (status != FHT_OK) {
        return status;
    }
    if (size == 0 && capacity == 0) {
        *out = 0;
        return FHT_OK;
    }
    if (capacity == 0) {
        capacity = FHT_GROUP_WIDTH;
    }
    while (fht_max_load_for_capacity(capacity) < size) {
        if (capacity > (UINT64_MAX / 2u)) {
            return FHT_ERR_OVERFLOW;
        }
        capacity *= 2u;
    }
    *out = capacity;
    return FHT_OK;
}

static int fht_allocate_arrays(fht_table *table, uint64_t capacity) {
    size_t ctrl_bytes;
    size_t data_bytes;
    size_t slot_bytes;
    uint64_t ctrl_count;

    memset(table, 0, sizeof(*table));
    if (capacity == 0) {
        return FHT_OK;
    }
    if (fht_add_overflow_u64(capacity, FHT_GROUP_WIDTH, &ctrl_count)) {
        return FHT_ERR_OVERFLOW;
    }
    if (ctrl_count > (uint64_t)SIZE_MAX) {
        return FHT_ERR_OVERFLOW;
    }
    ctrl_bytes = (size_t)ctrl_count;
    if (fht_mul_overflow_size(capacity, sizeof(uint64_t), &data_bytes)) {
        return FHT_ERR_OVERFLOW;
    }

    if (fht_mul_overflow_size(capacity, sizeof(uint64_t) * 2u, &slot_bytes)) {
        return FHT_ERR_OVERFLOW;
    }

    table->ctrl = (uint8_t *)fht_alloc_aligned(ctrl_bytes);
#if FHT_PACKED_SLOTS
    table->slots = (uint64_t *)fht_alloc_aligned(slot_bytes);
#else
    table->keys = (uint64_t *)fht_alloc_aligned(data_bytes);
    table->values = (uint64_t *)fht_alloc_aligned(data_bytes);
#endif
    if (!table->ctrl
#if FHT_PACKED_SLOTS
        || !table->slots
#else
        || !table->keys || !table->values
#endif
    ) {
        fht_deinit(table);
        return FHT_ERR_OOM;
    }
    memset(table->ctrl, FHT_CTRL_EMPTY, ctrl_bytes);
    table->capacity = capacity;
    return FHT_OK;
}

static void fht_set_ctrl(fht_table *table, uint64_t index, uint8_t value) {
    table->ctrl[index] = value;
    if (index < FHT_GROUP_WIDTH) {
        table->ctrl[table->capacity + index] = value;
    }
}

static fht_lookup_masks fht_match_lookup_group(const uint8_t *ctrl, uint8_t fingerprint) {
    fht_lookup_masks masks;
#if FHT_SIMD == 3
    __m512i bytes = _mm512_loadu_si512((const void *)ctrl);
    masks.matches = (uint64_t)_mm512_cmpeq_epi8_mask(bytes, _mm512_set1_epi8((char)fingerprint));
    masks.empty = (uint64_t)_mm512_cmpeq_epi8_mask(bytes, _mm512_set1_epi8((char)FHT_CTRL_EMPTY));
#elif FHT_SIMD == 2
    __m256i bytes = _mm256_loadu_si256((const __m256i *)(const void *)ctrl);
    masks.matches = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(bytes, _mm256_set1_epi8((char)fingerprint)));
    masks.empty = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(bytes, _mm256_set1_epi8((char)FHT_CTRL_EMPTY)));
#elif FHT_SIMD == 1
    __m128i bytes = _mm_loadu_si128((const __m128i *)(const void *)ctrl);
    masks.matches = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, _mm_set1_epi8((char)fingerprint)));
    masks.empty = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, _mm_set1_epi8((char)FHT_CTRL_EMPTY)));
#else
    uint32_t i;
    masks.matches = 0;
    masks.empty = 0;
    for (i = 0; i < FHT_GROUP_WIDTH; i += 1) {
        if (ctrl[i] == fingerprint) {
            masks.matches |= UINT64_C(1) << i;
        } else if (ctrl[i] == FHT_CTRL_EMPTY) {
            masks.empty |= UINT64_C(1) << i;
        }
    }
#endif
    return masks;
}

static fht_insert_masks fht_match_insert_group(const uint8_t *ctrl, uint8_t fingerprint) {
    fht_insert_masks masks;
#if FHT_SIMD == 3
    __m512i bytes = _mm512_loadu_si512((const void *)ctrl);
    masks.matches = (uint64_t)_mm512_cmpeq_epi8_mask(bytes, _mm512_set1_epi8((char)fingerprint));
    masks.empty = (uint64_t)_mm512_cmpeq_epi8_mask(bytes, _mm512_set1_epi8((char)FHT_CTRL_EMPTY));
    masks.deleted = (uint64_t)_mm512_cmpeq_epi8_mask(bytes, _mm512_set1_epi8((char)FHT_CTRL_DELETED));
#elif FHT_SIMD == 2
    __m256i bytes = _mm256_loadu_si256((const __m256i *)(const void *)ctrl);
    masks.matches = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(bytes, _mm256_set1_epi8((char)fingerprint)));
    masks.empty = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(bytes, _mm256_set1_epi8((char)FHT_CTRL_EMPTY)));
    masks.deleted = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(bytes, _mm256_set1_epi8((char)FHT_CTRL_DELETED)));
#elif FHT_SIMD == 1
    __m128i bytes = _mm_loadu_si128((const __m128i *)(const void *)ctrl);
    masks.matches = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, _mm_set1_epi8((char)fingerprint)));
    masks.empty = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, _mm_set1_epi8((char)FHT_CTRL_EMPTY)));
    masks.deleted = (uint32_t)_mm_movemask_epi8(_mm_cmpeq_epi8(bytes, _mm_set1_epi8((char)FHT_CTRL_DELETED)));
#else
    uint32_t i;
    masks.matches = 0;
    masks.empty = 0;
    masks.deleted = 0;
    for (i = 0; i < FHT_GROUP_WIDTH; i += 1) {
        if (ctrl[i] == fingerprint) {
            masks.matches |= UINT64_C(1) << i;
        } else if (ctrl[i] == FHT_CTRL_EMPTY) {
            masks.empty |= UINT64_C(1) << i;
        } else if (ctrl[i] == FHT_CTRL_DELETED) {
            masks.deleted |= UINT64_C(1) << i;
        }
    }
#endif
    return masks;
}

static uint32_t fht_first_set(uint64_t mask) {
    return (uint32_t)__builtin_ctzll(mask);
}

static void fht_prefetch_next_group(const fht_table *table, uint64_t group, uint64_t mask) {
#if FHT_PREFETCH_NEXT
    uint64_t next_group = (group + FHT_GROUP_WIDTH) & mask;
    __builtin_prefetch(table->ctrl + next_group, 0, 1);
#else
    (void)table;
    (void)group;
    (void)mask;
#endif
}

static fht_slot_result fht_find_existing_slot_hashed(const fht_table *table, uint64_t key, uint64_t hash) {
    uint8_t fingerprint = fht_fingerprint(hash);
    uint64_t mask = table->capacity - 1u;
    uint64_t group = fht_probe_start(hash, mask);
    uint64_t groups = 0;

    for (;;) {
        const uint8_t *ctrl = table->ctrl + group;
        fht_lookup_masks masks;
        uint64_t matches;

        groups += 1;
        fht_prefetch_next_group(table, group, mask);
        masks = fht_match_lookup_group(ctrl, fingerprint);
        matches = masks.matches;
        FHT_METRIC_ADD(metadata_matches, fht_popcount(matches));

        while (matches != 0) {
            uint32_t offset = fht_first_set(matches);
            uint64_t index = (group + offset) & mask;
            FHT_METRIC_ADD(key_compares, 1);
            if (fht_key_at(table, index) == key) {
                fht_slot_result result = { index, 1, 0 };
                FHT_METRIC_ADD(probe_groups, groups);
                FHT_METRIC_MAX(max_probe_groups, groups);
                return result;
            }
            matches &= matches - 1u;
        }

        if (masks.empty != 0) {
            fht_slot_result result = { (group + fht_first_set(masks.empty)) & mask, 0, 0 };
            FHT_METRIC_ADD(probe_groups, groups);
            FHT_METRIC_MAX(max_probe_groups, groups);
            return result;
        }

        group = (group + FHT_GROUP_WIDTH) & mask;
    }
}

static fht_slot_result fht_find_existing_slot(const fht_table *table, uint64_t key) {
    return fht_find_existing_slot_hashed(table, key, fht_hash_key(key));
}

static fht_slot_result fht_find_insert_slot(const fht_table *table, uint64_t key) {
    uint64_t hash = fht_hash_key(key);
    uint8_t fingerprint = fht_fingerprint(hash);
    uint64_t mask = table->capacity - 1u;
    uint64_t group = fht_probe_start(hash, mask);
    uint64_t first_deleted = FHT_NO_SLOT;
    uint64_t groups = 0;

    for (;;) {
        const uint8_t *ctrl = table->ctrl + group;
        fht_insert_masks masks;
        uint64_t matches;

        groups += 1;
        fht_prefetch_next_group(table, group, mask);
        masks = fht_match_insert_group(ctrl, fingerprint);
        matches = masks.matches;
        FHT_METRIC_ADD(metadata_matches, fht_popcount(matches));
        FHT_METRIC_ADD(tombstone_hits, fht_popcount(masks.deleted));

        while (matches != 0) {
            uint32_t offset = fht_first_set(matches);
            uint64_t index = (group + offset) & mask;
            FHT_METRIC_ADD(key_compares, 1);
            if (fht_key_at(table, index) == key) {
                fht_slot_result result = { index, 1, 0 };
                FHT_METRIC_ADD(probe_groups, groups);
                FHT_METRIC_MAX(max_probe_groups, groups);
                return result;
            }
            matches &= matches - 1u;
        }

        if (first_deleted == FHT_NO_SLOT && masks.deleted != 0) {
            first_deleted = (group + fht_first_set(masks.deleted)) & mask;
        }

        if (masks.empty != 0) {
            if (first_deleted != FHT_NO_SLOT) {
                fht_slot_result result = { first_deleted, 0, 1 };
                FHT_METRIC_ADD(probe_groups, groups);
                FHT_METRIC_MAX(max_probe_groups, groups);
                return result;
            } else {
                fht_slot_result result = { (group + fht_first_set(masks.empty)) & mask, 0, 0 };
                FHT_METRIC_ADD(probe_groups, groups);
                FHT_METRIC_MAX(max_probe_groups, groups);
                return result;
            }
        }

        group = (group + FHT_GROUP_WIDTH) & mask;
    }
}

static void fht_insert_at(fht_table *table, uint64_t index, uint64_t key, uint64_t value, int was_deleted) {
    uint64_t hash = fht_hash_key(key);
    fht_set_key_at(table, index, key);
    fht_set_value_at(table, index, value);
    fht_set_ctrl(table, index, fht_fingerprint(hash));
    table->size += 1;
    if (was_deleted) {
        table->tombstones -= 1;
    }
}

static int fht_rehash(fht_table *table, uint64_t requested_capacity) {
    fht_table fresh;
    uint64_t capacity;
    uint64_t i;
    int status = fht_capacity_for_size(table->size, requested_capacity, &capacity);
    if (status != FHT_OK) {
        return status;
    }
    status = fht_allocate_arrays(&fresh, capacity);
    if (status != FHT_OK) {
        return status;
    }

    for (i = 0; i < table->capacity; i += 1) {
        if ((table->ctrl[i] & FHT_FULL_MASK) == 0) {
            fht_slot_result slot = fht_find_insert_slot(&fresh, fht_key_at(table, i));
            fht_insert_at(&fresh, slot.index, fht_key_at(table, i), fht_value_at(table, i), 0);
        }
    }

    FHT_METRIC_ADD(resize_count, 1);
    fht_deinit(table);
    *table = fresh;
    return FHT_OK;
}

static int fht_ensure_insert_room(fht_table *table) {
    uint64_t required;
    uint64_t max_load;

    if (table->capacity == 0) {
        return fht_rehash(table, FHT_GROUP_WIDTH);
    }

    required = table->size + 1u;
    max_load = fht_max_load_for_capacity(table->capacity);
    if (required > max_load) {
        if (table->capacity > (UINT64_MAX / 2u)) {
            return FHT_ERR_OVERFLOW;
        }
        return fht_rehash(table, table->capacity * 2u);
    }

    if (table->tombstones > 0 &&
        table->tombstones > table->capacity / FHT_TOMBSTONE_REBUILD_DIV &&
        table->tombstones > table->size / 2u) {
        return fht_rehash(table, table->capacity);
    }

    return FHT_OK;
}

int fht_init(fht_table *table, uint64_t initial_capacity) {
    uint64_t capacity;
    int status;
    if (!table) {
        return FHT_ERR_INVALID;
    }
    status = fht_capacity_for_size(0, initial_capacity, &capacity);
    if (status != FHT_OK) {
        memset(table, 0, sizeof(*table));
        return status;
    }
    return fht_allocate_arrays(table, capacity);
}

fht_table *fht_create(uint64_t initial_capacity) {
    fht_table *table = (fht_table *)malloc(sizeof(*table));
    if (!table) {
        return 0;
    }
    if (fht_init(table, initial_capacity) != FHT_OK) {
        free(table);
        return 0;
    }
    return table;
}

void fht_deinit(fht_table *table) {
    if (!table) {
        return;
    }
    fht_free_aligned(table->ctrl);
#if FHT_PACKED_SLOTS
    fht_free_aligned(table->slots);
#else
    fht_free_aligned(table->keys);
    fht_free_aligned(table->values);
#endif
    memset(table, 0, sizeof(*table));
}

void fht_destroy(fht_table *table) {
    if (!table) {
        return;
    }
    fht_deinit(table);
    free(table);
}

int fht_reserve(fht_table *table, uint64_t additional) {
    uint64_t needed;
    uint64_t capacity;
    int status;
    if (!table) {
        return FHT_ERR_INVALID;
    }
    if (fht_add_overflow_u64(table->size, additional, &needed)) {
        return FHT_ERR_OVERFLOW;
    }
    if (table->capacity != 0 && fht_max_load_for_capacity(table->capacity) >= needed) {
        return FHT_OK;
    }
    status = fht_capacity_for_size(needed, needed, &capacity);
    if (status != FHT_OK) {
        return status;
    }
    return fht_rehash(table, capacity);
}

int fht_resize(fht_table *table, uint64_t min_capacity) {
    if (!table) {
        return FHT_ERR_INVALID;
    }
    return fht_rehash(table, min_capacity);
}

void fht_clear(fht_table *table) {
    uint64_t ctrl_count;
    if (!table || table->capacity == 0) {
        return;
    }
    ctrl_count = table->capacity + FHT_GROUP_WIDTH;
    memset(table->ctrl, FHT_CTRL_EMPTY, (size_t)ctrl_count);
    table->size = 0;
    table->tombstones = 0;
}

int fht_put(fht_table *table, uint64_t key, uint64_t value, int *inserted) {
    int status;
    if (!table) {
        return FHT_ERR_INVALID;
    }
    FHT_METRIC_ADD(insert_calls, 1);
    for (;;) {
        fht_slot_result slot;
        status = fht_ensure_insert_room(table);
        if (status != FHT_OK) {
            return status;
        }
        slot = fht_find_insert_slot(table, key);
        if (slot.found) {
            fht_set_value_at(table, slot.index, value);
            if (inserted) {
                *inserted = 0;
            }
            return FHT_OK;
        }
        if (table->size + 1u <= fht_max_load_for_capacity(table->capacity)) {
            fht_insert_at(table, slot.index, key, value, slot.was_deleted);
            if (inserted) {
                *inserted = 1;
            }
            return FHT_OK;
        }
    }
}

int fht_insert(fht_table *table, uint64_t key, uint64_t value) {
    int inserted = 0;
    int status = fht_put(table, key, value, &inserted);
    if (status != FHT_OK) {
        return status;
    }
    return inserted ? FHT_OK : FHT_ERR_EXISTS;
}

int fht_update(fht_table *table, uint64_t key, uint64_t value) {
    fht_slot_result slot;
    if (!table || table->capacity == 0) {
        return table ? FHT_NOT_FOUND : FHT_ERR_INVALID;
    }
    FHT_METRIC_ADD(update_calls, 1);
    slot = fht_find_existing_slot(table, key);
    if (!slot.found) {
        return FHT_NOT_FOUND;
    }
    fht_set_value_at(table, slot.index, value);
    return FHT_OK;
}

int fht_lookup(const fht_table *table, uint64_t key, uint64_t *out_value) {
    fht_slot_result slot;
    if (!table || !out_value) {
        return FHT_ERR_INVALID;
    }
    if (table->capacity == 0) {
        return FHT_NOT_FOUND;
    }
    FHT_METRIC_ADD(lookup_calls, 1);
    slot = fht_find_existing_slot(table, key);
    if (!slot.found) {
        return FHT_NOT_FOUND;
    }
    *out_value = fht_value_at(table, slot.index);
    return FHT_OK;
}

uint64_t fht_hash_u64(uint64_t key) {
    return fht_hash_key(key);
}

int fht_lookup_prehashed(const fht_table *table, uint64_t key, uint64_t hash, uint64_t *out_value) {
    fht_slot_result slot;
    if (!table || !out_value) {
        return FHT_ERR_INVALID;
    }
    if (table->capacity == 0) {
        return FHT_NOT_FOUND;
    }
    FHT_METRIC_ADD(lookup_calls, 1);
    slot = fht_find_existing_slot_hashed(table, key, hash);
    if (!slot.found) {
        return FHT_NOT_FOUND;
    }
    *out_value = fht_value_at(table, slot.index);
    return FHT_OK;
}

int fht_lookup_batch(const fht_table *table, const uint64_t *keys, uint64_t *values, uint8_t *statuses, uint64_t count) {
    uint64_t base;
    if (!table || !keys || !values || !statuses) {
        return FHT_ERR_INVALID;
    }
    if (table->capacity == 0) {
        memset(statuses, FHT_NOT_FOUND, (size_t)count);
        memset(values, 0, (size_t)count * sizeof(uint64_t));
        return FHT_OK;
    }
    FHT_METRIC_ADD(lookup_calls, count);
    for (base = 0; base < count; base += FHT_BATCH_BLOCK) {
        uint64_t hashes[FHT_BATCH_BLOCK];
        uint32_t block_count = (uint32_t)((count - base) < FHT_BATCH_BLOCK ? (count - base) : FHT_BATCH_BLOCK);
        uint32_t j;
        for (j = 0; j < block_count; j += 1) {
            uint64_t hash = fht_hash_key(keys[base + j]);
            uint64_t group = fht_probe_start(hash, table->capacity - 1u);
            hashes[j] = hash;
            __builtin_prefetch(table->ctrl + group, 0, 1);
        }
        for (j = 0; j < block_count; j += 1) {
            fht_slot_result slot = fht_find_existing_slot_hashed(table, keys[base + j], hashes[j]);
            if (slot.found) {
                values[base + j] = fht_value_at(table, slot.index);
                statuses[base + j] = FHT_OK;
            } else {
                values[base + j] = 0;
                statuses[base + j] = FHT_NOT_FOUND;
            }
        }
    }
    return FHT_OK;
}

uint64_t fht_lookup_batch_sum(const fht_table *table, const uint64_t *keys, uint64_t count) {
    uint64_t base;
    uint64_t checksum = 0;
    if (!table || !keys || table->capacity == 0) {
        return 0;
    }
    FHT_METRIC_ADD(lookup_calls, count);
    for (base = 0; base < count; base += FHT_BATCH_BLOCK) {
        uint64_t hashes[FHT_BATCH_BLOCK];
        uint32_t block_count = (uint32_t)((count - base) < FHT_BATCH_BLOCK ? (count - base) : FHT_BATCH_BLOCK);
        uint32_t j;
        for (j = 0; j < block_count; j += 1) {
            uint64_t hash = fht_hash_key(keys[base + j]);
            uint64_t group = fht_probe_start(hash, table->capacity - 1u);
            hashes[j] = hash;
            __builtin_prefetch(table->ctrl + group, 0, 1);
        }
        for (j = 0; j < block_count; j += 1) {
            fht_slot_result slot = fht_find_existing_slot_hashed(table, keys[base + j], hashes[j]);
            checksum += slot.found ? fht_value_at(table, slot.index) : UINT64_C(0x9e3779b97f4a7c15);
        }
    }
    return checksum;
}

int fht_delete(fht_table *table, uint64_t key, uint64_t *old_value) {
    fht_slot_result slot;
    if (!table) {
        return FHT_ERR_INVALID;
    }
    if (table->capacity == 0) {
        return FHT_NOT_FOUND;
    }
    FHT_METRIC_ADD(delete_calls, 1);
    slot = fht_find_existing_slot(table, key);
    if (!slot.found) {
        return FHT_NOT_FOUND;
    }
    if (old_value) {
        *old_value = fht_value_at(table, slot.index);
    }
    fht_set_ctrl(table, slot.index, FHT_CTRL_DELETED);
    table->size -= 1;
    table->tombstones += 1;
    return FHT_OK;
}

uint64_t fht_size(const fht_table *table) {
    return table ? table->size : 0;
}

uint64_t fht_capacity(const fht_table *table) {
    return table ? table->capacity : 0;
}

int fht_validate(const fht_table *table) {
    uint64_t full = 0;
    uint64_t deleted = 0;
    uint64_t i;
    if (!table) {
        return FHT_ERR_INVALID;
    }
    if (table->capacity == 0) {
        return (!table->ctrl && !table->keys && !table->values && !table->slots && table->size == 0 && table->tombstones == 0)
            ? FHT_OK
            : FHT_ERR_INVALID;
    }
#if FHT_PACKED_SLOTS
    if (!table->ctrl || !table->slots) {
        return FHT_ERR_INVALID;
    }
#else
    if (!table->ctrl || !table->keys || !table->values) {
        return FHT_ERR_INVALID;
    }
#endif
    if ((table->capacity & (table->capacity - 1u)) != 0 || table->capacity < FHT_GROUP_WIDTH) {
        return FHT_ERR_INVALID;
    }
    for (i = 0; i < table->capacity; i += 1) {
        uint8_t ctrl = table->ctrl[i];
        if (i < FHT_GROUP_WIDTH && table->ctrl[table->capacity + i] != ctrl) {
            return FHT_ERR_INVALID;
        }
        if ((ctrl & FHT_FULL_MASK) == 0) {
            uint64_t value = 0;
            if (fht_lookup(table, fht_key_at(table, i), &value) != FHT_OK || value != fht_value_at(table, i)) {
                return FHT_ERR_INVALID;
            }
            full += 1;
        } else if (ctrl == FHT_CTRL_DELETED) {
            deleted += 1;
        } else if (ctrl != FHT_CTRL_EMPTY) {
            return FHT_ERR_INVALID;
        }
    }
    if (full != table->size || deleted != table->tombstones) {
        return FHT_ERR_INVALID;
    }
    return FHT_OK;
}

void fht_metrics_reset(void) {
#if FHT_INSTRUMENT
    memset(&FHT_METRICS, 0, sizeof(FHT_METRICS));
#endif
}

void fht_metrics_snapshot(fht_metrics *out_metrics) {
    if (!out_metrics) {
        return;
    }
    memset(out_metrics, 0, sizeof(*out_metrics));
#if FHT_INSTRUMENT
    *out_metrics = FHT_METRICS;
#endif
}

fht_config fht_default_config(void) {
    fht_config config;
    fht_config_init(&config);
    return config;
}

void fht_config_init(fht_config *config) {
    if (!config) {
        return;
    }
    memset(config, 0, sizeof(*config));
    config->mode = FHT_MODE_AUTO;
    config->workload = FHT_WORKLOAD_LOOKUP_THROUGHPUT;
    config->hash_policy = FHT_HASH_DEFAULT;
    config->max_memory = UINT64_C(0);
    config->expected_size = UINT64_C(0);
}

void fht_detect_hw(fht_hw_caps *out_caps) {
    if (!out_caps) {
        return;
    }
    memset(out_caps, 0, sizeof(*out_caps));
    out_caps->cache_line_size = 64u;
#if defined(_WIN32) && (defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__))
    {
        int regs[4] = {0, 0, 0, 0};
        int max_leaf;
        int osxsave;
        int avx;
        unsigned __int64 xcr0 = 0;
        __cpuidex(regs, 0, 0);
        max_leaf = regs[0];
        if (max_leaf >= 1) {
            __cpuidex(regs, 1, 0);
            osxsave = (regs[2] & (1 << 27)) != 0;
            avx = (regs[2] & (1 << 28)) != 0;
            if (osxsave) {
                xcr0 = _xgetbv(0);
            }
            if (max_leaf >= 7) {
                int regs7[4] = {0, 0, 0, 0};
                __cpuidex(regs7, 7, 0);
                if (avx && ((xcr0 & 0x6u) == 0x6u)) {
                    out_caps->has_avx2 = (uint32_t)((regs7[1] & (1 << 5)) != 0);
                }
                if (avx && ((xcr0 & 0xe6u) == 0xe6u)) {
                    out_caps->has_avx512bw = (uint32_t)(((regs7[1] & (1 << 16)) != 0) && ((regs7[1] & (1 << 30)) != 0));
                }
                out_caps->has_bmi1 = (uint32_t)((regs7[1] & (1 << 3)) != 0);
                out_caps->has_bmi2 = (uint32_t)((regs7[1] & (1 << 8)) != 0);
            }
        }
        __cpuidex(regs, (int)0x80000000u, 0);
        if ((uint32_t)regs[0] >= 0x80000001u) {
            __cpuidex(regs, (int)0x80000001u, 0);
            out_caps->has_lzcnt = (uint32_t)((regs[2] & (1 << 5)) != 0);
        }
    }
#endif
}

static uint64_t fht_gcd_u64(uint64_t a, uint64_t b) {
    while (b != 0) {
        uint64_t r = a % b;
        a = b;
        b = r;
    }
    return a;
}

static int fht_map_dense_range(const fht_item *items, uint64_t count, uint64_t *out_min, uint64_t *out_range, uint64_t *out_stride) {
    uint64_t i;
    uint64_t min_key;
    uint64_t max_key;
    uint64_t stride = 0;
    if (count == 0) {
        *out_min = 0;
        *out_range = 0;
        *out_stride = 1;
        return FHT_OK;
    }
    min_key = items[0].key;
    max_key = items[0].key;
    for (i = 1; i < count; i += 1) {
        if (items[i].key < min_key) {
            min_key = items[i].key;
        }
        if (items[i].key > max_key) {
            max_key = items[i].key;
        }
    }
    if (max_key - min_key == UINT64_MAX) {
        return FHT_ERR_OVERFLOW;
    }
    for (i = 0; i < count; i += 1) {
        uint64_t offset = items[i].key - min_key;
        if (offset != 0) {
            stride = stride == 0 ? offset : fht_gcd_u64(stride, offset);
        }
    }
    if (stride == 0) {
        stride = 1;
    }
    *out_min = min_key;
    *out_stride = stride;
    *out_range = ((max_key - min_key) / stride) + 1u;
    return FHT_OK;
}

static int fht_map_dense_bytes(uint64_t range, uint64_t *out_bytes) {
    size_t value_bytes;
    uint64_t bytes;
    if (range == 0) {
        *out_bytes = 0;
        return FHT_OK;
    }
    if (range > (uint64_t)SIZE_MAX) {
        return FHT_ERR_OVERFLOW;
    }
    if (fht_mul_overflow_size(range, sizeof(uint64_t), &value_bytes)) {
        return FHT_ERR_OVERFLOW;
    }
    if ((uint64_t)value_bytes > UINT64_MAX - range) {
        return FHT_ERR_OVERFLOW;
    }
    bytes = (uint64_t)value_bytes + range;
    *out_bytes = bytes;
    return FHT_OK;
}

static int fht_map_dense_allowed(uint64_t count, uint64_t range, uint64_t dense_bytes, const fht_config *config) {
    uint64_t max_memory = config->max_memory;
    if (count == 0) {
        return 0;
    }
    if (max_memory != 0 && dense_bytes > max_memory) {
        return 0;
    }
    if (count > UINT64_MAX / FHT_DENSE_AUTO_RANGE_FACTOR) {
        return 0;
    }
    return range <= count * FHT_DENSE_AUTO_RANGE_FACTOR;
}

static int fht_is_power_of_two_u64(uint64_t value) {
    return value != 0 && (value & (value - 1u)) == 0;
}

static int fht_dense_index_for_key(const fht_map *map, uint64_t key, uint64_t *out_index) {
    uint64_t delta;
    uint64_t index;
    if (key < map->min_key) {
        return 0;
    }
    delta = key - map->min_key;
    if ((map->flags & FHT_MAP_FLAG_DENSE_POWER2_STRIDE) != 0) {
        if ((delta & (map->dense_stride - 1u)) != 0) {
            return 0;
        }
        index = delta >> map->dense_shift;
    } else {
        if ((delta % map->dense_stride) != 0) {
            return 0;
        }
        index = delta / map->dense_stride;
    }
    if (index >= map->range) {
        return 0;
    }
    *out_index = index;
    return 1;
}

static int fht_map_build_dense(fht_map *map, const fht_item *items, uint64_t count, const fht_config *config) {
    uint64_t min_key = 0;
    uint64_t range = 0;
    uint64_t stride = 1;
    uint64_t bytes = 0;
    size_t value_bytes = 0;
    uint64_t i;
    int status = fht_map_dense_range(items, count, &min_key, &range, &stride);
    if (status != FHT_OK) {
        return status;
    }
    status = fht_map_dense_bytes(range, &bytes);
    if (status != FHT_OK) {
        return status;
    }
    if (config->max_memory != 0 && bytes > config->max_memory) {
        return FHT_ERR_OOM;
    }
    if (range > (uint64_t)SIZE_MAX || fht_mul_overflow_size(range, sizeof(uint64_t), &value_bytes)) {
        return FHT_ERR_OVERFLOW;
    }
    map->dense_present = (uint8_t *)fht_alloc_aligned((size_t)range);
    map->dense_values = (uint64_t *)fht_alloc_aligned(value_bytes);
    if ((range != 0 && !map->dense_present) || (range != 0 && !map->dense_values)) {
        fht_map_deinit(map);
        return FHT_ERR_OOM;
    }
    if (range != 0) {
        memset(map->dense_present, 0, (size_t)range);
    }
    for (i = 0; i < count; i += 1) {
        uint64_t index = (items[i].key - min_key) / stride;
        if (map->dense_present[index]) {
            fht_map_deinit(map);
            return FHT_ERR_EXISTS;
        }
        map->dense_present[index] = 1u;
        map->dense_values[index] = items[i].value;
    }
    map->backend = FHT_BACKEND_DENSE;
    map->config = *config;
    map->size = count;
    map->min_key = min_key;
    map->range = range;
    map->dense_stride = stride;
    if (fht_is_power_of_two_u64(stride)) {
        map->flags |= FHT_MAP_FLAG_DENSE_POWER2_STRIDE;
        map->dense_shift = fht_first_set(stride);
    }
    return FHT_OK;
}

static int fht_map_build_table(fht_map *map, const fht_item *items, uint64_t count, const fht_config *config, uint32_t backend) {
    uint64_t requested = count;
    uint64_t i;
    int status;
    if (backend == FHT_BACKEND_STATIC) {
        if (count > UINT64_MAX / FHT_STATIC_LOAD_DEN) {
            return FHT_ERR_OVERFLOW;
        }
        requested = count * FHT_STATIC_LOAD_DEN;
    } else if (config->expected_size > requested) {
        requested = config->expected_size;
    }
    status = fht_init(&map->table, requested);
    if (status != FHT_OK) {
        return status;
    }
    for (i = 0; i < count; i += 1) {
        status = fht_insert(&map->table, items[i].key, items[i].value);
        if (status != FHT_OK) {
            fht_map_deinit(map);
            return status;
        }
    }
    map->backend = backend;
    map->config = *config;
    map->size = count;
    return FHT_OK;
}

int fht_map_build(fht_map *map, const fht_item *items, uint64_t count, const fht_config *config) {
    fht_config local_config;
    uint32_t mode;
    if (!map || (!items && count != 0)) {
        return FHT_ERR_INVALID;
    }
    if (config) {
        local_config = *config;
    } else {
        fht_config_init(&local_config);
    }
    if (local_config.mode > FHT_MODE_MUTABLE) {
        return FHT_ERR_INVALID;
    }
    memset(map, 0, sizeof(*map));
    mode = local_config.mode;
    if (mode == FHT_MODE_AUTO) {
        uint64_t min_key = 0;
        uint64_t range = 0;
        uint64_t stride = 1;
        uint64_t dense_bytes = 0;
        int dense_status = fht_map_dense_range(items, count, &min_key, &range, &stride);
        (void)min_key;
        (void)stride;
        if (dense_status == FHT_OK && fht_map_dense_bytes(range, &dense_bytes) == FHT_OK &&
            fht_map_dense_allowed(count, range, dense_bytes, &local_config)) {
            mode = FHT_MODE_DENSE;
        } else if (local_config.workload == FHT_WORKLOAD_MIXED || local_config.workload == FHT_WORKLOAD_SCALAR_LATENCY) {
            mode = FHT_MODE_MUTABLE;
        } else {
            mode = FHT_MODE_STATIC;
        }
    }
    if (mode == FHT_MODE_DENSE) {
        return fht_map_build_dense(map, items, count, &local_config);
    }
    if (mode == FHT_MODE_STATIC) {
        return fht_map_build_table(map, items, count, &local_config, FHT_BACKEND_STATIC);
    }
    if (mode == FHT_MODE_MUTABLE) {
        return fht_map_build_table(map, items, count, &local_config, FHT_BACKEND_MUTABLE);
    }
    return FHT_ERR_INVALID;
}

void fht_map_deinit(fht_map *map) {
    if (!map) {
        return;
    }
    fht_free_aligned(map->dense_present);
    fht_free_aligned(map->dense_values);
    fht_deinit(&map->table);
    memset(map, 0, sizeof(*map));
}

uint32_t fht_map_backend(const fht_map *map) {
    return map ? map->backend : FHT_BACKEND_NONE;
}

uint64_t fht_map_size(const fht_map *map) {
    return map ? map->size : 0;
}

int fht_map_lookup(const fht_map *map, uint64_t key, uint64_t *out_value) {
    uint64_t index;
    if (!map || !out_value) {
        return FHT_ERR_INVALID;
    }
    if (map->backend == FHT_BACKEND_DENSE) {
        if (!fht_dense_index_for_key(map, key, &index) || !map->dense_present[index]) {
            return FHT_NOT_FOUND;
        }
        *out_value = map->dense_values[index];
        return FHT_OK;
    }
    if (map->backend == FHT_BACKEND_STATIC || map->backend == FHT_BACKEND_MUTABLE) {
        return fht_lookup(&map->table, key, out_value);
    }
    return FHT_ERR_INVALID;
}

int fht_map_lookup_prehashed(const fht_map *map, uint64_t key, uint64_t hash, uint64_t *out_value) {
    uint64_t index;
    if (!map || !out_value) {
        return FHT_ERR_INVALID;
    }
    if (map->backend == FHT_BACKEND_DENSE) {
        (void)hash;
        if (!fht_dense_index_for_key(map, key, &index) || !map->dense_present[index]) {
            return FHT_NOT_FOUND;
        }
        *out_value = map->dense_values[index];
        return FHT_OK;
    }
    if (map->backend == FHT_BACKEND_STATIC || map->backend == FHT_BACKEND_MUTABLE) {
        return fht_lookup_prehashed(&map->table, key, hash, out_value);
    }
    return FHT_ERR_INVALID;
}

int fht_map_lookup_batch(const fht_map *map, const uint64_t *keys, uint64_t *values, uint8_t *statuses, uint64_t count) {
    uint64_t i;
    if (!map || !keys || !values || !statuses) {
        return FHT_ERR_INVALID;
    }
    if (map->backend == FHT_BACKEND_DENSE) {
        for (i = 0; i < count; i += 1) {
            uint64_t key = keys[i];
            uint64_t index;
            if (fht_dense_index_for_key(map, key, &index) && map->dense_present[index]) {
                values[i] = map->dense_values[index];
                statuses[i] = FHT_OK;
                continue;
            }
            values[i] = 0;
            statuses[i] = FHT_NOT_FOUND;
        }
        return FHT_OK;
    }
    if (map->backend == FHT_BACKEND_STATIC || map->backend == FHT_BACKEND_MUTABLE) {
        return fht_lookup_batch(&map->table, keys, values, statuses, count);
    }
    return FHT_ERR_INVALID;
}

int fht_map_put(fht_map *map, uint64_t key, uint64_t value, int *inserted) {
    int local_inserted = 0;
    int status;
    if (!map) {
        return FHT_ERR_INVALID;
    }
    if (map->backend == FHT_BACKEND_DENSE) {
        uint64_t index;
        if (!fht_dense_index_for_key(map, key, &index)) {
            return FHT_ERR_INVALID;
        }
        local_inserted = map->dense_present[index] ? 0 : 1;
        map->dense_present[index] = 1u;
        map->dense_values[index] = value;
        map->size += (uint64_t)local_inserted;
        if (inserted) {
            *inserted = local_inserted;
        }
        return FHT_OK;
    }
    if (map->backend != FHT_BACKEND_MUTABLE) {
        return FHT_ERR_INVALID;
    }
    status = fht_put(&map->table, key, value, &local_inserted);
    if (status == FHT_OK) {
        map->size = map->table.size;
        if (inserted) {
            *inserted = local_inserted;
        }
    }
    return status;
}

int fht_map_delete(fht_map *map, uint64_t key, uint64_t *old_value) {
    if (!map) {
        return FHT_ERR_INVALID;
    }
    if (map->backend == FHT_BACKEND_DENSE) {
        uint64_t index;
        if (!fht_dense_index_for_key(map, key, &index) || !map->dense_present[index]) {
            return FHT_NOT_FOUND;
        }
        if (old_value) {
            *old_value = map->dense_values[index];
        }
        map->dense_present[index] = 0u;
        map->size -= 1u;
        return FHT_OK;
    }
    if (map->backend != FHT_BACKEND_MUTABLE) {
        return FHT_ERR_INVALID;
    }
    {
        int status = fht_delete(&map->table, key, old_value);
        if (status == FHT_OK) {
            map->size = map->table.size;
        }
        return status;
    }
}

int fht_map_validate(const fht_map *map) {
    if (!map) {
        return FHT_ERR_INVALID;
    }
    if (map->backend == FHT_BACKEND_DENSE) {
        uint64_t i;
        uint64_t count = 0;
        if (map->range != 0 && (!map->dense_present || !map->dense_values)) {
            return FHT_ERR_INVALID;
        }
        for (i = 0; i < map->range; i += 1) {
            count += map->dense_present[i] ? 1u : 0u;
        }
        return count == map->size ? FHT_OK : FHT_ERR_INVALID;
    }
    if (map->backend == FHT_BACKEND_STATIC || map->backend == FHT_BACKEND_MUTABLE) {
        if (map->size != map->table.size) {
            return FHT_ERR_INVALID;
        }
        return fht_validate(&map->table);
    }
    return map->backend == FHT_BACKEND_NONE ? FHT_OK : FHT_ERR_INVALID;
}

#ifdef FHT_ENABLE_BENCH_INTERNALS
int fht_bench_put_no_grow(fht_table *table, uint64_t key, uint64_t value) {
    fht_slot_result slot;
    if (!table) {
        return FHT_ERR_INVALID;
    }
    if (table->capacity == 0) {
        return FHT_ERR_INVALID;
    }
    FHT_METRIC_ADD(insert_calls, 1);
    slot = fht_find_insert_slot(table, key);
    if (slot.found) {
        fht_set_value_at(table, slot.index, value);
        return FHT_OK;
    }
    fht_insert_at(table, slot.index, key, value, slot.was_deleted);
    return FHT_OK;
}
#endif
