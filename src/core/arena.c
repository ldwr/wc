#include "core/arena.h"

#define WC_ARENA_DEFAULT_CHUNK (64ULL * 1024ULL)

static usize align_up(usize val, usize align) {
    WC_ASSERT(align != 0 && (align & (align - 1)) == 0);
    return (val + (align - 1)) & ~(align - 1);
}

static WcArenaChunk *arena_new_chunk(usize cap) {
    WcArenaChunk *chunk = (WcArenaChunk *)malloc(sizeof(WcArenaChunk) + cap);
    if (chunk == nullptr) {
        WC_PANIC("out of memory allocating arena chunk");
    }
    chunk->next = nullptr;
    chunk->cap = cap;
    chunk->used = 0;
    return chunk;
}

void wc_arena_init(WcArena *arena, usize default_chunk_size) {
    arena->head = nullptr;
    arena->current = nullptr;
    arena->default_chunk_size =
        default_chunk_size > 0 ? default_chunk_size : WC_ARENA_DEFAULT_CHUNK;
    arena->total_allocated = 0;
}

void wc_arena_reset(WcArena *arena) {
    for (WcArenaChunk *c = arena->head; c != nullptr; c = c->next) {
        c->used = 0;
    }
    arena->current = arena->head;
    arena->total_allocated = 0;
}

void wc_arena_free(WcArena *arena) {
    WcArenaChunk *c = arena->head;
    while (c != nullptr) {
        WcArenaChunk *next = c->next;
        free(c);
        c = next;
    }
    arena->head = nullptr;
    arena->current = nullptr;
    arena->total_allocated = 0;
}

void *wc_arena_alloc_aligned(WcArena *arena, usize size, usize align) {
    if (size == 0) {
        size = 1;
    }
    if (align == 0) {
        align = 1;
    }

    if (arena->current != nullptr) {
        usize aligned_offset = align_up(arena->current->used, align);
        if (aligned_offset <= arena->current->cap && size <= arena->current->cap - aligned_offset) {
            void *ptr = arena->current->data + aligned_offset;
            arena->current->used = aligned_offset + size;
            arena->total_allocated += size;
            return ptr;
        }
        // Check if an already-allocated next chunk (after reset) fits.
        while (arena->current->next != nullptr) {
            arena->current = arena->current->next;
            aligned_offset = align_up(arena->current->used, align);
            if (aligned_offset <= arena->current->cap &&
                size <= arena->current->cap - aligned_offset) {
                void *ptr = arena->current->data + aligned_offset;
                arena->current->used = aligned_offset + size;
                arena->total_allocated += size;
                return ptr;
            }
        }
    }

    usize needed = size + (align - 1);
    usize chunk_cap = WC_MAX(arena->default_chunk_size, needed);
    WcArenaChunk *chunk = arena_new_chunk(chunk_cap);
    if (arena->head == nullptr) {
        arena->head = chunk;
    } else {
        arena->current->next = chunk;
    }
    arena->current = chunk;

    usize offset = align_up(0, align);
    void *ptr = chunk->data + offset;
    chunk->used = offset + size;
    arena->total_allocated += size;
    return ptr;
}

void *wc_arena_alloc_zero_aligned(WcArena *arena, usize size, usize align) {
    void *ptr = wc_arena_alloc_aligned(arena, size, align);
    memset(ptr, 0, size);
    return ptr;
}

WcStr wc_arena_str_copy(WcArena *arena, WcStr s) {
    char *dst = (char *)wc_arena_alloc_aligned(arena, s.len + 1, 1);
    if (s.len > 0) {
        memcpy(dst, s.data, s.len);
    }
    dst[s.len] = '\0';
    return (WcStr){.data = dst, .len = s.len};
}

const char *wc_arena_cstr_copy(WcArena *arena, WcStr s) {
    return wc_arena_str_copy(arena, s).data;
}

void wc_buf_init(WcBuf *buf) {
    buf->data = nullptr;
    buf->len = 0;
    buf->cap = 0;
}

void wc_buf_free(WcBuf *buf) {
    free(buf->data);
    buf->data = nullptr;
    buf->len = 0;
    buf->cap = 0;
}

void wc_buf_clear(WcBuf *buf) {
    buf->len = 0;
    if (buf->data != nullptr) {
        buf->data[0] = '\0';
    }
}

void wc_buf_reserve(WcBuf *buf, usize extra) {
    if (extra > SIZE_MAX - buf->len - 1) {
        WC_PANIC("buffer size overflow");
    }
    usize needed = buf->len + extra + 1;
    if (needed <= buf->cap) {
        return;
    }
    usize new_cap = buf->cap == 0 ? 128 : buf->cap;
    while (new_cap < needed) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = needed;
            break;
        }
        new_cap *= 2;
    }
    char *new_data = (char *)realloc(buf->data, new_cap);
    if (new_data == nullptr) {
        WC_PANIC("out of memory growing buffer");
    }
    buf->data = new_data;
    buf->cap = new_cap;
}

void wc_buf_push_char(WcBuf *buf, char c) {
    wc_buf_reserve(buf, 1);
    buf->data[buf->len++] = c;
    buf->data[buf->len] = '\0';
}

void wc_buf_push_bytes(WcBuf *buf, const void *data, usize len) {
    if (len == 0) {
        return;
    }
    wc_buf_reserve(buf, len);
    memcpy(buf->data + buf->len, data, len);
    buf->len += len;
    buf->data[buf->len] = '\0';
}

void wc_buf_push_str(WcBuf *buf, WcStr s) {
    wc_buf_push_bytes(buf, s.data, s.len);
}

void wc_buf_push_cstr(WcBuf *buf, const char *cstr) {
    if (cstr != nullptr) {
        wc_buf_push_bytes(buf, cstr, strlen(cstr));
    }
}

void wc_buf_printf(WcBuf *buf, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);

    usize avail = buf->cap > buf->len ? buf->cap - buf->len : 0;
    if (avail >= 64) {
        va_list copy;
        va_copy(copy, args);
        int n = vsnprintf(buf->data + buf->len, avail, fmt, args);
        va_end(args);
        if (n < 0) {
            va_end(copy);
            buf->data[buf->len] = '\0';
            return;
        }
        if ((usize)n < avail) {
            va_end(copy);
            buf->len += (usize)n;
            return;
        }
        wc_buf_reserve(buf, (usize)n);
        vsnprintf(buf->data + buf->len, (usize)n + 1, fmt, copy);
        va_end(copy);
        buf->len += (usize)n;
        return;
    }

    char stack_buf[256];
    va_list copy;
    va_copy(copy, args);
    int n = vsnprintf(stack_buf, sizeof(stack_buf), fmt, args);
    va_end(args);

    if (n < 0) {
        va_end(copy);
        return;
    }
    if ((usize)n < sizeof(stack_buf)) {
        va_end(copy);
        wc_buf_push_bytes(buf, stack_buf, (usize)n);
        return;
    }

    wc_buf_reserve(buf, (usize)n);
    vsnprintf(buf->data + buf->len, (usize)n + 1, fmt, copy);
    va_end(copy);
    buf->len += (usize)n;
}

void wc_buf_push_json_str(WcBuf *buf, WcStr s) {
    wc_buf_reserve(buf, s.len + 2);
    wc_buf_push_char(buf, '"');
    usize i = 0;
    while (i < s.len) {
        usize run_start = i;
        while (i < s.len) {
            u8 ch = (u8)s.data[i];
            if (ch < 0x20 || ch == '"' || ch == '\\') {
                break;
            }
            i++;
        }
        if (i > run_start) {
            wc_buf_push_bytes(buf, s.data + run_start, i - run_start);
        }
        if (i >= s.len) {
            break;
        }
        u8 esc = (u8)s.data[i++];
        switch (esc) {
        case '"':
            wc_buf_push_bytes(buf, "\\\"", 2);
            break;
        case '\\':
            wc_buf_push_bytes(buf, "\\\\", 2);
            break;
        case '\b':
            wc_buf_push_bytes(buf, "\\b", 2);
            break;
        case '\f':
            wc_buf_push_bytes(buf, "\\f", 2);
            break;
        case '\n':
            wc_buf_push_bytes(buf, "\\n", 2);
            break;
        case '\r':
            wc_buf_push_bytes(buf, "\\r", 2);
            break;
        case '\t':
            wc_buf_push_bytes(buf, "\\t", 2);
            break;
        default:
            wc_buf_printf(buf, "\\u%04x", (unsigned)esc);
            break;
        }
    }
    wc_buf_push_char(buf, '"');
}

WcStr wc_buf_as_str(const WcBuf *buf) {
    if (buf->data == nullptr) {
        return WC_STR_EMPTY;
    }
    return (WcStr){.data = buf->data, .len = buf->len};
}

const char *wc_buf_cstr(WcBuf *buf) {
    if (buf->data == nullptr) {
        return "";
    }
    buf->data[buf->len] = '\0';
    return buf->data;
}
