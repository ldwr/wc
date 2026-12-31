#ifndef WC_CORE_MAP_H
#define WC_CORE_MAP_H

#include "core/common.h"

typedef struct WcMapEntry {
    u64 key;
    void *value;
    u8 state; // 0 = empty, 1 = occupied, 2 = tombstone
} WcMapEntry;

typedef struct WcMap {
    WcMapEntry *entries;
    usize cap;
    usize len;
    usize tombstones;
} WcMap;

void wc_map_init(WcMap *map);
void wc_map_free(WcMap *map);
void wc_map_clear(WcMap *map);

bool wc_map_put(WcMap *map, u64 key, void *value);
bool wc_map_get(const WcMap *map, u64 key, void **out_value);
bool wc_map_has(const WcMap *map, u64 key);
bool wc_map_remove(WcMap *map, u64 key);

#endif // WC_CORE_MAP_H
