#include "core/map.h"

enum : u8 {
    MAP_EMPTY = 0,
    MAP_OCCUPIED = 1,
    MAP_TOMBSTONE = 2,
};

static inline u64 mix64(u64 x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

static void map_rehash(WcMap *map, usize new_cap) {
    WcMapEntry *new_entries = (WcMapEntry *)calloc(new_cap, sizeof(WcMapEntry));
    if (new_entries == nullptr) {
        WC_PANIC("out of memory resizing map");
    }
    usize mask = new_cap - 1;
    for (usize i = 0; i < map->cap; i++) {
        if (map->entries[i].state != MAP_OCCUPIED) {
            continue;
        }
        usize idx = (usize)mix64(map->entries[i].key) & mask;
        while (new_entries[idx].state == MAP_OCCUPIED) {
            idx = (idx + 1) & mask;
        }
        new_entries[idx] = map->entries[i];
    }
    free(map->entries);
    map->entries = new_entries;
    map->cap = new_cap;
    map->tombstones = 0;
}

void wc_map_init(WcMap *map) {
    map->entries = nullptr;
    map->cap = 0;
    map->len = 0;
    map->tombstones = 0;
}

void wc_map_free(WcMap *map) {
    free(map->entries);
    map->entries = nullptr;
    map->cap = 0;
    map->len = 0;
    map->tombstones = 0;
}

void wc_map_clear(WcMap *map) {
    if (map->entries != nullptr) {
        memset(map->entries, 0, map->cap * sizeof(WcMapEntry));
    }
    map->len = 0;
    map->tombstones = 0;
}

bool wc_map_put(WcMap *map, u64 key, void *value) {
    if (map->cap == 0) {
        map_rehash(map, 16);
    } else if ((map->len + map->tombstones + 1) * 10 >= map->cap * 7) {
        usize next_cap = map->len * 2 >= map->cap ? map->cap * 2 : map->cap;
        map_rehash(map, next_cap);
    }

    usize mask = map->cap - 1;
    usize idx = (usize)mix64(key) & mask;
    usize first_tomb = SIZE_MAX;

    for (;;) {
        WcMapEntry *e = &map->entries[idx];
        if (e->state == MAP_EMPTY) {
            usize target = first_tomb != SIZE_MAX ? first_tomb : idx;
            if (first_tomb != SIZE_MAX) {
                map->tombstones--;
            }
            map->entries[target] = (WcMapEntry){
                .key = key,
                .value = value,
                .state = MAP_OCCUPIED,
            };
            map->len++;
            return true;
        }
        if (e->state == MAP_TOMBSTONE) {
            if (first_tomb == SIZE_MAX) {
                first_tomb = idx;
            }
        } else if (e->key == key) {
            e->value = value;
            return false;
        }
        idx = (idx + 1) & mask;
    }
}

bool wc_map_get(const WcMap *map, u64 key, void **out_value) {
    if (map->len == 0) {
        return false;
    }
    usize mask = map->cap - 1;
    usize idx = (usize)mix64(key) & mask;
    for (;;) {
        const WcMapEntry *e = &map->entries[idx];
        if (e->state == MAP_EMPTY) {
            return false;
        }
        if (e->state == MAP_OCCUPIED && e->key == key) {
            if (out_value != nullptr) {
                *out_value = e->value;
            }
            return true;
        }
        idx = (idx + 1) & mask;
    }
}

bool wc_map_has(const WcMap *map, u64 key) {
    return wc_map_get(map, key, nullptr);
}

bool wc_map_remove(WcMap *map, u64 key) {
    if (map->len == 0) {
        return false;
    }
    usize mask = map->cap - 1;
    usize idx = (usize)mix64(key) & mask;
    for (;;) {
        WcMapEntry *e = &map->entries[idx];
        if (e->state == MAP_EMPTY) {
            return false;
        }
        if (e->state == MAP_OCCUPIED && e->key == key) {
            e->state = MAP_TOMBSTONE;
            e->value = nullptr;
            map->len--;
            map->tombstones++;
            return true;
        }
        idx = (idx + 1) & mask;
    }
}
