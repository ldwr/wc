#include "core/intern.h"

static void interner_grow_slots(WcInterner *interner, usize new_cap) {
    WcInternSlot *new_slots = (WcInternSlot *)calloc(new_cap, sizeof(WcInternSlot));
    if (new_slots == nullptr) {
        WC_PANIC("out of memory growing interner table");
    }
    usize mask = new_cap - 1;
    for (usize i = 0; i < interner->slots_cap; i++) {
        WcInternSlot slot = interner->slots[i];
        if (slot.id == WC_SYM_NONE) {
            continue;
        }
        usize idx = (usize)slot.hash & mask;
        while (new_slots[idx].id != WC_SYM_NONE) {
            idx = (idx + 1) & mask;
        }
        new_slots[idx] = slot;
    }
    free(interner->slots);
    interner->slots = new_slots;
    interner->slots_cap = new_cap;
}

void wc_interner_init(WcInterner *interner) {
    wc_arena_init(&interner->arena, 64 * 1024);
    interner->strings_cap = 128;
    interner->strings = (WcStr *)calloc(interner->strings_cap, sizeof(WcStr));
    if (interner->strings == nullptr) {
        WC_PANIC("out of memory initializing interner");
    }
    interner->strings[0] = WC_STR_EMPTY;
    interner->count = 1; // index 0 reserved for WC_SYM_NONE
    interner->slots = nullptr;
    interner->slots_cap = 0;
    interner_grow_slots(interner, 256);
}

void wc_interner_free(WcInterner *interner) {
    wc_arena_free(&interner->arena);
    free(interner->strings);
    free(interner->slots);
    interner->strings = nullptr;
    interner->slots = nullptr;
    interner->count = 0;
    interner->strings_cap = 0;
    interner->slots_cap = 0;
}

WcSymId wc_intern(WcInterner *interner, WcStr s) {
    if ((interner->count + 1) * 10 >= interner->slots_cap * 7) {
        interner_grow_slots(interner, interner->slots_cap * 2);
    }

    u64 hash = wc_str_hash(s);
    usize mask = interner->slots_cap - 1;
    usize idx = (usize)hash & mask;

    for (;;) {
        WcInternSlot slot = interner->slots[idx];
        if (slot.id == WC_SYM_NONE) {
            break;
        }
        if (slot.hash == hash && wc_str_eq(interner->strings[slot.id], s)) {
            return slot.id;
        }
        idx = (idx + 1) & mask;
    }

    if (interner->count >= interner->strings_cap) {
        usize new_cap = interner->strings_cap * 2;
        WcStr *new_strings = (WcStr *)realloc(interner->strings, new_cap * sizeof(WcStr));
        if (new_strings == nullptr) {
            WC_PANIC("out of memory growing interner strings");
        }
        interner->strings = new_strings;
        interner->strings_cap = new_cap;
    }

    WcSymId id = (WcSymId)interner->count++;
    interner->strings[id] = wc_arena_str_copy(&interner->arena, s);
    interner->slots[idx] = (WcInternSlot){.hash = hash, .id = id};
    return id;
}

WcSymId wc_intern_cstr(WcInterner *interner, const char *cstr) {
    return wc_intern(interner, wc_str_from_cstr(cstr));
}

WcStr wc_intern_get(const WcInterner *interner, WcSymId id) {
    WC_ASSERT(id < interner->count);
    return interner->strings[id];
}
