#ifndef WC_CORE_ARENA_H
#define WC_CORE_ARENA_H

#include "core/common.h"

#include <stdarg.h>

typedef struct WcArenaChunk {
    struct WcArenaChunk *next;
    usize cap;
    usize used;
    alignas(16) u8 data[];
} WcArenaChunk;

typedef struct WcArena {
    WcArenaChunk *head;
    WcArenaChunk *current;
    usize default_chunk_size;
    usize total_allocated;
} WcArena;

void wc_arena_init(WcArena *arena, usize default_chunk_size);
void wc_arena_reset(WcArena *arena);
void wc_arena_free(WcArena *arena);

void *wc_arena_alloc_aligned(WcArena *arena, usize size, usize align);
void *wc_arena_alloc_zero_aligned(WcArena *arena, usize size, usize align);

WcStr wc_arena_str_copy(WcArena *arena, WcStr s);
const char *wc_arena_cstr_copy(WcArena *arena, WcStr s);

#define WC_ARENA_NEW(arena, T) ((T *)wc_arena_alloc_zero_aligned((arena), sizeof(T), alignof(T)))
#define WC_ARENA_ARRAY(arena, T, count)                                                            \
    ((T *)wc_arena_alloc_zero_aligned((arena), sizeof(T) * (count), alignof(T)))

// Growable byte / string buffer (heap-backed, convenient for formatting & JSON emission).
typedef struct WcBuf {
    char *data;
    usize len;
    usize cap;
} WcBuf;

void wc_buf_init(WcBuf *buf);
void wc_buf_free(WcBuf *buf);
void wc_buf_clear(WcBuf *buf);
void wc_buf_reserve(WcBuf *buf, usize extra);
void wc_buf_push_char(WcBuf *buf, char c);
void wc_buf_push_bytes(WcBuf *buf, const void *data, usize len);
void wc_buf_push_str(WcBuf *buf, WcStr s);
void wc_buf_push_cstr(WcBuf *buf, const char *cstr);
void wc_buf_printf(WcBuf *buf, const char *fmt, ...);
void wc_buf_push_json_str(WcBuf *buf, WcStr s);
WcStr wc_buf_as_str(const WcBuf *buf);
const char *wc_buf_cstr(WcBuf *buf);

#endif // WC_CORE_ARENA_H
