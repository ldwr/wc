#ifndef WC_CORE_COMMON_H
#define WC_CORE_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WC_VERSION "0.1.0-dev"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t i8;
typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;
typedef size_t usize;
typedef ptrdiff_t isize;
typedef float f32;
typedef double f64;

#define WC_ARRAY_LEN(arr) (sizeof(arr) / sizeof((arr)[0]))
#define WC_MIN(a, b) ((a) < (b) ? (a) : (b))
#define WC_MAX(a, b) ((a) > (b) ? (a) : (b))

[[noreturn]] static inline void wc_panic_impl(const char *file, int line, const char *msg) {
    fprintf(stderr, "wc internal error (%s:%d): %s\n", file, line, msg);
    abort();
}

#define WC_PANIC(msg) wc_panic_impl(__FILE__, __LINE__, (msg))
#define WC_ASSERT(cond)                                                                            \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            wc_panic_impl(__FILE__, __LINE__, "assertion failed: " #cond);                         \
        }                                                                                          \
    } while (0)
#define WC_UNREACHABLE() wc_panic_impl(__FILE__, __LINE__, "unreachable code reached")

typedef struct WcStr {
    const char *data;
    usize len;
} WcStr;

#define WC_STR_LIT(lit) ((WcStr){.data = (lit), .len = sizeof(lit) - 1})
#define WC_STR_EMPTY ((WcStr){.data = "", .len = 0})

static inline WcStr wc_str_from_cstr(const char *cstr) {
    if (cstr == nullptr) {
        return WC_STR_EMPTY;
    }
    return (WcStr){.data = cstr, .len = strlen(cstr)};
}

static inline WcStr wc_str_slice(const char *data, usize start, usize end) {
    WC_ASSERT(start <= end);
    return (WcStr){.data = data + start, .len = end - start};
}

static inline bool wc_str_eq(WcStr a, WcStr b) {
    if (a.len != b.len) {
        return false;
    }
    if (a.len == 0) {
        return true;
    }
    return memcmp(a.data, b.data, a.len) == 0;
}

static inline bool wc_str_eq_cstr(WcStr a, const char *b) {
    return wc_str_eq(a, wc_str_from_cstr(b));
}

static inline u64 wc_hash_bytes(const void *data, usize len) {
    const u8 *p = (const u8 *)data;
    u64 h = 14695981039346656037ULL;
    for (usize i = 0; i < len; i++) {
        h ^= (u64)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static inline u64 wc_str_hash(WcStr s) {
    return wc_hash_bytes(s.data, s.len);
}

#endif // WC_CORE_COMMON_H
