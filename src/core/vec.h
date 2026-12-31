#ifndef WC_CORE_VEC_H
#define WC_CORE_VEC_H

#include "core/arena.h"
#include "core/common.h"

#define WC_VEC(T)                                                                                  \
    struct {                                                                                       \
        T *data;                                                                                   \
        usize len;                                                                                 \
        usize cap;                                                                                 \
    }

#define WC_VEC_INIT                                                                                \
    { .data = nullptr, .len = 0, .cap = 0 }

#define WC_VEC_RESERVE(v, extra)                                                                   \
    do {                                                                                           \
        usize _wc_need = (v)->len + (extra);                                                       \
        if (_wc_need > (v)->cap) {                                                                 \
            usize _wc_new_cap = (v)->cap == 0 ? 8 : (v)->cap;                                      \
            while (_wc_new_cap < _wc_need) {                                                       \
                _wc_new_cap *= 2;                                                                  \
            }                                                                                      \
            void *_wc_ptr = realloc((v)->data, _wc_new_cap * sizeof(*(v)->data));                  \
            if (_wc_ptr == nullptr) {                                                              \
                WC_PANIC("out of memory growing vector");                                          \
            }                                                                                      \
            (v)->data = _wc_ptr;                                                                   \
            (v)->cap = _wc_new_cap;                                                                \
        }                                                                                          \
    } while (0)

#define WC_VEC_PUSH(v, item)                                                                       \
    do {                                                                                           \
        WC_VEC_RESERVE((v), 1);                                                                    \
        (v)->data[(v)->len++] = (item);                                                            \
    } while (0)

#define WC_VEC_FREE(v)                                                                             \
    do {                                                                                           \
        free((v)->data);                                                                           \
        (v)->data = nullptr;                                                                       \
        (v)->len = 0;                                                                              \
        (v)->cap = 0;                                                                              \
    } while (0)

// Copy a temporary heap vector into an arena slice and free the heap vector.
#define WC_VEC_TO_ARENA(arena, v, T, out_ptr, out_len)                                             \
    do {                                                                                           \
        (out_len) = (v)->len;                                                                      \
        if ((v)->len > 0) {                                                                        \
            T *_wc_dst = WC_ARENA_ARRAY((arena), T, (v)->len);                                     \
            memcpy(_wc_dst, (v)->data, (v)->len * sizeof(T));                                      \
            (out_ptr) = _wc_dst;                                                                   \
        } else {                                                                                   \
            (out_ptr) = nullptr;                                                                   \
        }                                                                                          \
        WC_VEC_FREE((v));                                                                          \
    } while (0)

#endif // WC_CORE_VEC_H
