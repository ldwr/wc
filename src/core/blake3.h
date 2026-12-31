#ifndef WC_CORE_BLAKE3_H
#define WC_CORE_BLAKE3_H

#include "core/common.h"

#define WC_BLAKE3_OUT_LEN 32
#define WC_BLAKE3_BLOCK_LEN 64
#define WC_BLAKE3_CHUNK_LEN 1024

typedef struct WcHash256 {
    u8 bytes[WC_BLAKE3_OUT_LEN];
} WcHash256;

typedef struct WcBlake3ChunkState {
    u32 cv[8];
    u64 chunk_counter;
    u8 buf[WC_BLAKE3_BLOCK_LEN];
    u8 buf_len;
    u8 blocks_compressed;
    u8 flags;
} WcBlake3ChunkState;

typedef struct WcBlake3Hasher {
    u32 key_words[8];
    WcBlake3ChunkState chunk;
    u8 cv_stack_len;
    u8 cv_stack[54 * WC_BLAKE3_OUT_LEN];
} WcBlake3Hasher;

void wc_blake3_init(WcBlake3Hasher *self);
void wc_blake3_update(WcBlake3Hasher *self, const void *input, usize input_len);
void wc_blake3_final(const WcBlake3Hasher *self, u8 out[WC_BLAKE3_OUT_LEN]);

WcHash256 wc_blake3_hash(const void *input, usize input_len);
void wc_hash256_to_hex(WcHash256 hash, char out_hex[65]);
bool wc_hash256_eq(WcHash256 a, WcHash256 b);

#endif // WC_CORE_BLAKE3_H
