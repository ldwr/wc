#ifndef WC_CORE_INTERN_H
#define WC_CORE_INTERN_H

#include "core/arena.h"
#include "core/common.h"

typedef u32 WcSymId;
#define WC_SYM_NONE ((WcSymId)0)

typedef struct WcInternSlot {
    u64 hash;
    WcSymId id; // 0 = empty
} WcInternSlot;

typedef struct WcInterner {
    WcArena arena;
    WcStr *strings; // 1-indexed (strings[0] is empty)
    usize count;
    usize strings_cap;
    WcInternSlot *slots;
    usize slots_cap;
} WcInterner;

void wc_interner_init(WcInterner *interner);
void wc_interner_free(WcInterner *interner);

WcSymId wc_intern(WcInterner *interner, WcStr s);
WcSymId wc_intern_cstr(WcInterner *interner, const char *cstr);
WcStr wc_intern_get(const WcInterner *interner, WcSymId id);

#endif // WC_CORE_INTERN_H
