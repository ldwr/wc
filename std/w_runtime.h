#ifndef W_RUNTIME_H
#define W_RUNTIME_H

#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// --- Core W Primitive Aliases ---
typedef uint8_t w_u8;
typedef uint16_t w_u16;
typedef uint32_t w_u32;
typedef uint64_t w_u64;
typedef int8_t w_i8;
typedef int16_t w_i16;
typedef int32_t w_i32;
typedef int64_t w_i64;
typedef size_t w_usize;
typedef ptrdiff_t w_isize;
typedef float w_f32;
typedef double w_f64;
typedef uint32_t w_char;

typedef struct w_str {
    const uint8_t *ptr;
    size_t len;
} w_str;

static inline w_str w_str_lit(const char *s, size_t len) {
    return (w_str){.ptr = (const uint8_t *)s, .len = len};
}

static inline bool w_str_eq(w_str a, w_str b) {
    if (a.len != b.len) return false;
    if (a.len == 0) return true;
    return memcmp(a.ptr, b.ptr, a.len) == 0;
}

static inline bool w_str_contains(w_str hay, w_str needle) {
    if (needle.len == 0) return true;
    if (needle.len > hay.len) return false;
    for (size_t i = 0; i + needle.len <= hay.len; i++) {
        if (memcmp(hay.ptr + i, needle.ptr, needle.len) == 0) {
            return true;
        }
    }
    return false;
}

// --- Branch Prediction & Cold Trap Hints ---
#if defined(__GNUC__) || defined(__clang__)
#define W_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define W_COLD __attribute__((cold))
#else
#define W_UNLIKELY(x) (x)
#define W_COLD
#endif

// --- Traps & ReleaseSafe Overflow Checking ---
[[noreturn]] static inline W_COLD void w_trap(const char *msg) {
    fprintf(stderr, "w runtime trap: %s\n", msg);
    abort();
}

[[noreturn]] static inline W_COLD void w_trap_oob(size_t idx, size_t len) {
    fprintf(stderr, "w runtime trap: index %zu out of bounds (len %zu)\n", idx, len);
    abort();
}

static inline size_t w_bounds_check(size_t idx, size_t len) {
    if (W_UNLIKELY(idx >= len)) {
        w_trap_oob(idx, len);
    }
    return idx;
}

#define W_DEF_SAFE_ARITH(SUFFIX, TYPE)                                                             \
    static inline TYPE w_add_##SUFFIX(TYPE a, TYPE b) {                                            \
        TYPE r;                                                                                    \
        if (W_UNLIKELY(__builtin_add_overflow(a, b, &r))) w_trap("integer overflow on addition");  \
        return r;                                                                                  \
    }                                                                                              \
    static inline TYPE w_sub_##SUFFIX(TYPE a, TYPE b) {                                            \
        TYPE r;                                                                                    \
        if (W_UNLIKELY(__builtin_sub_overflow(a, b, &r)))                                          \
            w_trap("integer overflow on subtraction");                                             \
        return r;                                                                                  \
    }                                                                                              \
    static inline TYPE w_mul_##SUFFIX(TYPE a, TYPE b) {                                            \
        TYPE r;                                                                                    \
        if (W_UNLIKELY(__builtin_mul_overflow(a, b, &r)))                                          \
            w_trap("integer overflow on multiplication");                                          \
        return r;                                                                                  \
    }

W_DEF_SAFE_ARITH(i8, int8_t)
W_DEF_SAFE_ARITH(i16, int16_t)
W_DEF_SAFE_ARITH(i32, int32_t)
W_DEF_SAFE_ARITH(i64, int64_t)
W_DEF_SAFE_ARITH(isize, ptrdiff_t)
W_DEF_SAFE_ARITH(u8, uint8_t)
W_DEF_SAFE_ARITH(u16, uint16_t)
W_DEF_SAFE_ARITH(u32, uint32_t)
W_DEF_SAFE_ARITH(u64, uint64_t)
W_DEF_SAFE_ARITH(usize, size_t)

// --- std::Error & std::io::Error ---
typedef struct w_Error {
    int32_t code;
    w_str message;
} w_Error;

typedef w_Error w_io_Error;

static inline w_Error w_err_make(int32_t code, const char *msg) {
    return (w_Error){.code = code, .message = w_str_lit(msg, strlen(msg))};
}

// --- Built-in Slice of u8 ---
typedef struct w_slice_u8 {
    uint8_t *ptr;
    size_t len;
} w_slice_u8;

typedef struct w_eu_void_err {
    bool is_err;
    w_Error err;
} w_eu_void_err;

typedef struct w_eu_usize_err {
    bool is_err;
    size_t ok;
    w_Error err;
} w_eu_usize_err;

typedef struct w_eu_str_err {
    bool is_err;
    w_str ok;
    w_Error err;
} w_eu_str_err;

typedef struct w_eu_slice_u8_err {
    bool is_err;
    w_slice_u8 ok;
    w_Error err;
} w_eu_slice_u8_err;

// --- std::mem::Allocator & std::mem::Arena ---
typedef struct w_Allocator {
    void *ctx;
    void *(*alloc_fn)(void *ctx, size_t size);
    void (*free_fn)(void *ctx, void *ptr, size_t size);
} w_Allocator;

typedef struct w_ArenaChunk {
    struct w_ArenaChunk *next;
    size_t cap;
    size_t used;
    uint8_t data[];
} w_ArenaChunk;

typedef struct w_Arena {
    w_ArenaChunk *head;
    w_ArenaChunk *current;
} w_Arena;

static inline void *w_arena_alloc_cb(void *ctx, size_t size) {
    w_Arena *a = (w_Arena *)ctx;
    if (size == 0) size = 1;
    size_t aligned = (size + 7U) & ~7U;
    if (a->current != nullptr && a->current->used + aligned <= a->current->cap) {
        void *p = a->current->data + a->current->used;
        a->current->used += aligned;
        return p;
    }
    size_t cap = aligned > 65536U ? aligned : 65536U;
    w_ArenaChunk *c = (w_ArenaChunk *)malloc(sizeof(w_ArenaChunk) + cap);
    if (W_UNLIKELY(!c)) w_trap("out of memory in Arena");
    c->next = nullptr;
    c->cap = cap;
    c->used = aligned;
    if (!a->head) {
        a->head = c;
    } else {
        a->current->next = c;
    }
    a->current = c;
    return c->data;
}

static inline void w_arena_free_cb(void *ctx, void *ptr, size_t size) {
    (void)ctx;
    (void)ptr;
    (void)size;
}

static inline w_Arena w_Arena_new(void) {
    return (w_Arena){.head = nullptr, .current = nullptr};
}

static inline w_Allocator w_Arena_allocator(w_Arena *a) {
    return (w_Allocator){.ctx = a, .alloc_fn = w_arena_alloc_cb, .free_fn = w_arena_free_cb};
}

static inline void w_Arena_free(w_Arena *a) {
    w_ArenaChunk *c = a->head;
    while (c != nullptr) {
        w_ArenaChunk *next = c->next;
        free(c);
        c = next;
    }
    a->head = nullptr;
    a->current = nullptr;
}

static inline w_eu_slice_u8_err w_Allocator_alloc_bytes(w_Allocator *alloc, size_t n) {
    uint8_t *p = (uint8_t *)alloc->alloc_fn(alloc->ctx, n);
    if (!p) {
        return (w_eu_slice_u8_err){.is_err = true, .err = w_err_make(12, "out of memory")};
    }
    return (w_eu_slice_u8_err){.is_err = false, .ok = {.ptr = p, .len = n}};
}

static inline void w_Allocator_free_bytes(w_Allocator *alloc, w_slice_u8 buf) {
    if (alloc->free_fn) {
        alloc->free_fn(alloc->ctx, buf.ptr, buf.len);
    }
}

// --- std::String ---
typedef struct w_String {
    w_Allocator alloc;
    uint8_t *ptr;
    size_t len;
    size_t cap;
} w_String;

static inline w_String w_String_new(w_Allocator *alloc) {
    return (w_String){.alloc = *alloc, .ptr = nullptr, .len = 0, .cap = 0};
}

static inline void w_String_push_bytes(w_String *s, const uint8_t *data, size_t n) {
    if (n == 0) return;
    if (s->len + n > s->cap) {
        size_t ncap = s->cap == 0 ? 64 : s->cap * 2;
        while (ncap < s->len + n) ncap *= 2;
        uint8_t *np = (uint8_t *)s->alloc.alloc_fn(s->alloc.ctx, ncap);
        if (s->len > 0 && s->ptr != nullptr) {
            memcpy(np, s->ptr, s->len);
        }
        s->ptr = np;
        s->cap = ncap;
    }
    memcpy(s->ptr + s->len, data, n);
    s->len += n;
}

static inline w_str w_String_as_str(const w_String *s) {
    return (w_str){.ptr = s->ptr, .len = s->len};
}

static inline w_String w_String_clone(const w_String *s, w_Allocator *alloc) {
    w_String out = w_String_new(alloc);
    w_String_push_bytes(&out, s->ptr, s->len);
    return out;
}

typedef struct w_eu_String_err {
    bool is_err;
    w_String ok;
    w_Error err;
} w_eu_String_err;

// --- Iterators (`str.chars()`, `str.lines()`) ---
typedef struct w_CharIter {
    w_str src;
    size_t pos;
} w_CharIter;

static inline w_CharIter w_str_chars(w_str s) {
    return (w_CharIter){.src = s, .pos = 0};
}

static inline bool w_CharIter_next(w_CharIter *it, w_char *out) {
    if (it->pos >= it->src.len) return false;
    *out = (w_char)it->src.ptr[it->pos++];
    return true;
}

typedef struct w_LineIter {
    w_str src;
    size_t pos;
} w_LineIter;

static inline w_LineIter w_str_lines(w_str s) {
    return (w_LineIter){.src = s, .pos = 0};
}

static inline w_LineIter w_String_lines(const w_String *s) {
    return w_str_lines(w_String_as_str(s));
}

static inline bool w_LineIter_next(w_LineIter *it, w_str *out) {
    if (it->pos >= it->src.len) return false;
    size_t start = it->pos;
    while (it->pos < it->src.len && it->src.ptr[it->pos] != '\n') {
        it->pos++;
    }
    size_t end = it->pos;
    if (it->pos < it->src.len && it->src.ptr[it->pos] == '\n') {
        it->pos++;
    }
    if (end > start && it->src.ptr[end - 1] == '\r') {
        end--;
    }
    *out = (w_str){.ptr = it->src.ptr + start, .len = end - start};
    return true;
}

// --- std::io ---
static inline void w_io_print(w_str s) {
    if (s.len > 0) fwrite(s.ptr, 1, s.len, stdout);
    fputc('\n', stdout);
}

static inline void w_io_eprint(w_str s) {
    if (s.len > 0) fwrite(s.ptr, 1, s.len, stderr);
    fputc('\n', stderr);
}

static inline w_eu_void_err w_io_write(w_str s) {
    if (s.len > 0 && fwrite(s.ptr, 1, s.len, stdout) != s.len) {
        return (w_eu_void_err){.is_err = true, .err = w_err_make(1, "stdout write failed")};
    }
    fflush(stdout);
    return (w_eu_void_err){.is_err = false};
}

static inline w_eu_usize_err w_io_read_line(w_String *out) {
    int ch = 0;
    size_t count = 0;
    while ((ch = fgetc(stdin)) != EOF) {
        if (ch == '\n') break;
        if (ch == '\r') continue;
        uint8_t b = (uint8_t)ch;
        w_String_push_bytes(out, &b, 1);
        count++;
    }
    if (ferror(stdin)) {
        return (w_eu_usize_err){.is_err = true, .err = w_err_make(2, "stdin read failed")};
    }
    return (w_eu_usize_err){.is_err = false, .ok = count};
}

// --- std::fs ---
typedef struct w_File {
    FILE *fp;
} w_File;

typedef struct w_eu_File_err {
    bool is_err;
    w_File ok;
    w_Error err;
} w_eu_File_err;

static inline w_eu_File_err w_fs_open(w_str path) {
    char *cpath = (char *)malloc(path.len + 1);
    if (W_UNLIKELY(!cpath)) w_trap("out of memory");
    memcpy(cpath, path.ptr, path.len);
    cpath[path.len] = '\0';
    FILE *fp = fopen(cpath, "rb");
    free(cpath);
    if (!fp) {
        return (w_eu_File_err){.is_err = true, .err = w_err_make(2, "failed to open file")};
    }
    return (w_eu_File_err){.is_err = false, .ok = {.fp = fp}};
}

static inline void w_File_close(w_File *f) {
    if (f->fp != nullptr) {
        fclose(f->fp);
        f->fp = nullptr;
    }
}

static inline w_eu_str_err w_File_read_to_str(w_File *f, w_slice_u8 buf) {
    if (!f->fp) {
        return (w_eu_str_err){.is_err = true, .err = w_err_make(3, "file is closed")};
    }
    size_t n = fread(buf.ptr, 1, buf.len, f->fp);
    return (w_eu_str_err){.is_err = false, .ok = {.ptr = buf.ptr, .len = n}};
}

static inline w_eu_String_err w_File_read_all(w_File *f, w_Allocator *alloc) {
    if (!f->fp) {
        return (w_eu_String_err){.is_err = true, .err = w_err_make(3, "file is closed")};
    }
    w_String out = w_String_new(alloc);
    uint8_t chunk[4096];
    for (;;) {
        size_t n = fread(chunk, 1, sizeof(chunk), f->fp);
        if (n > 0) w_String_push_bytes(&out, chunk, n);
        if (n < sizeof(chunk)) break;
    }
    return (w_eu_String_err){.is_err = false, .ok = out};
}

// --- std::math ---
static inline double w_math_sqrt(double x) { return sqrt(x); }
static inline double w_math_abs(double x) { return fabs(x); }

// --- std::fmt (Zero-Leak Ring-Buffered String Interpolation Scratch) ---
#define W_FMT_RING_SLOTS 16
#define W_FMT_INLINE_CAP 256

typedef struct w_FmtSlot {
    char inline_buf[W_FMT_INLINE_CAP];
    char *heap_buf;
    size_t heap_cap;
} w_FmtSlot;

typedef struct w_FmtBuf {
    w_FmtSlot *slot;
    char *data;
    size_t len;
    size_t cap;
} w_FmtBuf;

static inline w_FmtSlot *w_fmt_next_slot(void) {
    static w_FmtSlot ring[W_FMT_RING_SLOTS];
    static size_t cursor = 0;
    w_FmtSlot *s = &ring[cursor];
    cursor = (cursor + 1U) % W_FMT_RING_SLOTS;
    return s;
}

static inline void w_fmt_init(w_FmtBuf *b) {
    b->slot = w_fmt_next_slot();
    b->len = 0;
    if (b->slot->heap_buf != nullptr) {
        b->data = b->slot->heap_buf;
        b->cap = b->slot->heap_cap;
    } else {
        b->data = b->slot->inline_buf;
        b->cap = W_FMT_INLINE_CAP;
    }
    b->data[0] = '\0';
}

static inline void w_fmt_push_bytes(w_FmtBuf *b, const void *p, size_t n) {
    if (n == 0 || p == nullptr) return;
    if (W_UNLIKELY(n > SIZE_MAX - b->len - 1)) w_trap("fmt buffer size overflow");
    size_t needed = b->len + n + 1;
    if (W_UNLIKELY(needed > b->cap)) {
        size_t nc = b->cap >= W_FMT_INLINE_CAP ? b->cap : W_FMT_INLINE_CAP;
        while (nc < needed) {
            if (nc > SIZE_MAX / 2) {
                nc = needed;
                break;
            }
            nc *= 2;
        }
        char *nb = (char *)malloc(nc);
        if (W_UNLIKELY(!nb)) w_trap("out of memory in fmt");
        if (b->len > 0) memcpy(nb, b->data, b->len);
        memcpy(nb + b->len, p, n);
        free(b->slot->heap_buf);
        b->slot->heap_buf = nb;
        b->slot->heap_cap = nc;
        b->data = nb;
        b->cap = nc;
        b->len += n;
        b->data[b->len] = '\0';
        return;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static inline void w_fmt_str(w_FmtBuf *b, w_str s) { w_fmt_push_bytes(b, s.ptr, s.len); }
static inline void w_fmt_String(w_FmtBuf *b, w_String s) { w_fmt_push_bytes(b, s.ptr, s.len); }
static inline void w_fmt_i64(w_FmtBuf *b, int64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%" PRId64, v);
    if (n > 0) {
        size_t wn = (size_t)n < sizeof(tmp) ? (size_t)n : sizeof(tmp) - 1;
        w_fmt_push_bytes(b, tmp, wn);
    }
}
static inline void w_fmt_u64(w_FmtBuf *b, uint64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "%" PRIu64, v);
    if (n > 0) {
        size_t wn = (size_t)n < sizeof(tmp) ? (size_t)n : sizeof(tmp) - 1;
        w_fmt_push_bytes(b, tmp, wn);
    }
}
static inline void w_fmt_f64(w_FmtBuf *b, double v) {
    char tmp[64];
    int n = snprintf(tmp, sizeof(tmp), "%g", v);
    if (n > 0) {
        size_t wn = (size_t)n < sizeof(tmp) ? (size_t)n : sizeof(tmp) - 1;
        w_fmt_push_bytes(b, tmp, wn);
    }
}
static inline void w_fmt_bool(w_FmtBuf *b, bool v) {
    const char *s = v ? "true" : "false";
    w_fmt_push_bytes(b, s, v ? 4U : 5U);
}
static inline void w_fmt_char(w_FmtBuf *b, w_char c) {
    char tmp[4];
    if (c < 0x80U) {
        tmp[0] = (char)c;
        w_fmt_push_bytes(b, tmp, 1U);
    } else if (c < 0x800U) {
        tmp[0] = (char)(0xC0U | (c >> 6));
        tmp[1] = (char)(0x80U | (c & 0x3FU));
        w_fmt_push_bytes(b, tmp, 2U);
    } else if (c < 0x10000U) {
        tmp[0] = (char)(0xE0U | (c >> 12));
        tmp[1] = (char)(0x80U | ((c >> 6) & 0x3FU));
        tmp[2] = (char)(0x80U | (c & 0x3FU));
        w_fmt_push_bytes(b, tmp, 3U);
    } else if (c <= 0x10FFFFU) {
        tmp[0] = (char)(0xF0U | (c >> 18));
        tmp[1] = (char)(0x80U | ((c >> 12) & 0x3FU));
        tmp[2] = (char)(0x80U | ((c >> 6) & 0x3FU));
        tmp[3] = (char)(0x80U | (c & 0x3FU));
        w_fmt_push_bytes(b, tmp, 4U);
    } else {
        tmp[0] = '?';
        w_fmt_push_bytes(b, tmp, 1U);
    }
}
static inline void w_fmt_err(w_FmtBuf *b, w_Error e) {
    if (e.message.len > 0) {
        w_fmt_str(b, e.message);
    } else {
        w_fmt_i64(b, e.code);
    }
}
static inline w_str w_fmt_finish(w_FmtBuf *b) {
    return (w_str){.ptr = (const uint8_t *)b->data, .len = b->len};
}

#endif // W_RUNTIME_H
