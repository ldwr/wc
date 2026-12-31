#include "core/blake3.h"

static constexpr u32 BLAKE3_IV[8] = {
    0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
    0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U,
};

static constexpr u8 MSG_PERM[16] = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};

enum : u8 {
    FLAG_CHUNK_START = 1 << 0,
    FLAG_CHUNK_END = 1 << 1,
    FLAG_PARENT = 1 << 2,
    FLAG_ROOT = 1 << 3,
};

static inline u32 rotr32(u32 x, u32 n) {
    return (x >> n) | (x << (32 - n));
}

static inline u32 load_le32(const u8 *src) {
    return ((u32)src[0]) | ((u32)src[1] << 8) | ((u32)src[2] << 16) | ((u32)src[3] << 24);
}

static inline void store_le32(u8 *dst, u32 w) {
    dst[0] = (u8)(w & 0xFFU);
    dst[1] = (u8)((w >> 8) & 0xFFU);
    dst[2] = (u8)((w >> 16) & 0xFFU);
    dst[3] = (u8)((w >> 24) & 0xFFU);
}

static inline void g_fn(u32 state[16], usize a, usize b, usize c, usize d, u32 mx, u32 my) {
    state[a] = state[a] + state[b] + mx;
    state[d] = rotr32(state[d] ^ state[a], 16);
    state[c] = state[c] + state[d];
    state[b] = rotr32(state[b] ^ state[c], 12);
    state[a] = state[a] + state[b] + my;
    state[d] = rotr32(state[d] ^ state[a], 8);
    state[c] = state[c] + state[d];
    state[b] = rotr32(state[b] ^ state[c], 7);
}

static void round_fn(u32 state[16], const u32 m[16]) {
    g_fn(state, 0, 4, 8, 12, m[0], m[1]);
    g_fn(state, 1, 5, 9, 13, m[2], m[3]);
    g_fn(state, 2, 6, 10, 14, m[4], m[5]);
    g_fn(state, 3, 7, 11, 15, m[6], m[7]);
    g_fn(state, 0, 5, 10, 15, m[8], m[9]);
    g_fn(state, 1, 6, 11, 12, m[10], m[11]);
    g_fn(state, 2, 7, 8, 13, m[12], m[13]);
    g_fn(state, 3, 4, 9, 14, m[14], m[15]);
}

static void permute_msg(u32 m[16]) {
    u32 tmp[16];
    for (usize i = 0; i < 16; i++) {
        tmp[i] = m[MSG_PERM[i]];
    }
    memcpy(m, tmp, sizeof(tmp));
}

static void compress(const u32 cv[8], const u8 block[WC_BLAKE3_BLOCK_LEN], u8 block_len,
                     u64 counter, u8 flags, u32 out[16]) {
    u32 m[16];
    for (usize i = 0; i < 16; i++) {
        m[i] = load_le32(block + i * 4);
    }

    u32 state[16] = {
        cv[0],         cv[1],         cv[2],         cv[3],
        cv[4],         cv[5],         cv[6],         cv[7],
        BLAKE3_IV[0],  BLAKE3_IV[1],  BLAKE3_IV[2],  BLAKE3_IV[3],
        (u32)counter,  (u32)(counter >> 32), (u32)block_len, (u32)flags,
    };

    for (usize r = 0; r < 7; r++) {
        round_fn(state, m);
        if (r < 6) {
            permute_msg(m);
        }
    }

    for (usize i = 0; i < 8; i++) {
        state[i] ^= state[i + 8];
        state[i + 8] ^= cv[i];
    }
    memcpy(out, state, sizeof(state));
}

typedef struct Blake3Output {
    u32 input_cv[8];
    u8 block[WC_BLAKE3_BLOCK_LEN];
    u8 block_len;
    u64 counter;
    u8 flags;
} Blake3Output;

static void output_chaining_value(const Blake3Output *o, u8 out_cv[32]) {
    u32 words[16];
    compress(o->input_cv, o->block, o->block_len, o->counter, o->flags, words);
    for (usize i = 0; i < 8; i++) {
        store_le32(out_cv + i * 4, words[i]);
    }
}

static void output_root_bytes(const Blake3Output *o, u8 out[WC_BLAKE3_OUT_LEN]) {
    u32 words[16];
    compress(o->input_cv, o->block, o->block_len, 0, (u8)(o->flags | FLAG_ROOT), words);
    for (usize i = 0; i < 8; i++) {
        store_le32(out + i * 4, words[i]);
    }
}

static void chunk_state_init(WcBlake3ChunkState *cs, const u32 key[8], u64 chunk_counter,
                             u8 flags) {
    memcpy(cs->cv, key, sizeof(cs->cv));
    cs->chunk_counter = chunk_counter;
    memset(cs->buf, 0, sizeof(cs->buf));
    cs->buf_len = 0;
    cs->blocks_compressed = 0;
    cs->flags = flags;
}

static usize chunk_state_len(const WcBlake3ChunkState *cs) {
    return (usize)WC_BLAKE3_BLOCK_LEN * (usize)cs->blocks_compressed + (usize)cs->buf_len;
}

static u8 chunk_state_start_flag(const WcBlake3ChunkState *cs) {
    return cs->blocks_compressed == 0 ? FLAG_CHUNK_START : 0;
}

static void chunk_state_update(WcBlake3ChunkState *cs, const u8 *input, usize input_len) {
    while (input_len > 0) {
        if (cs->buf_len == WC_BLAKE3_BLOCK_LEN) {
            u32 words[16];
            u8 flags = (u8)(cs->flags | chunk_state_start_flag(cs));
            compress(cs->cv, cs->buf, WC_BLAKE3_BLOCK_LEN, cs->chunk_counter, flags, words);
            memcpy(cs->cv, words, sizeof(cs->cv));
            cs->blocks_compressed++;
            memset(cs->buf, 0, sizeof(cs->buf));
            cs->buf_len = 0;
        }
        usize take = WC_MIN((usize)(WC_BLAKE3_BLOCK_LEN - cs->buf_len), input_len);
        memcpy(cs->buf + cs->buf_len, input, take);
        cs->buf_len = (u8)(cs->buf_len + take);
        input += take;
        input_len -= take;
    }
}

static Blake3Output chunk_state_output(const WcBlake3ChunkState *cs) {
    Blake3Output o;
    memcpy(o.input_cv, cs->cv, sizeof(o.input_cv));
    memcpy(o.block, cs->buf, sizeof(o.block));
    o.block_len = cs->buf_len;
    o.counter = cs->chunk_counter;
    o.flags = (u8)(cs->flags | chunk_state_start_flag(cs) | FLAG_CHUNK_END);
    return o;
}

static Blake3Output parent_output(const u8 left_cv[32], const u8 right_cv[32],
                                  const u32 key[8], u8 flags) {
    Blake3Output o;
    memcpy(o.input_cv, key, sizeof(o.input_cv));
    memcpy(o.block, left_cv, 32);
    memcpy(o.block + 32, right_cv, 32);
    o.block_len = WC_BLAKE3_BLOCK_LEN;
    o.counter = 0;
    o.flags = (u8)(flags | FLAG_PARENT);
    return o;
}

static void hasher_push_cv(WcBlake3Hasher *self, const u8 new_cv[32], u64 total_chunks) {
    u8 cv[32];
    memcpy(cv, new_cv, 32);
    while ((total_chunks & 1ULL) == 0) {
        self->cv_stack_len--;
        const u8 *left = self->cv_stack + (usize)self->cv_stack_len * 32;
        Blake3Output parent = parent_output(left, cv, self->key_words, 0);
        output_chaining_value(&parent, cv);
        total_chunks >>= 1;
    }
    memcpy(self->cv_stack + (usize)self->cv_stack_len * 32, cv, 32);
    self->cv_stack_len++;
}

void wc_blake3_init(WcBlake3Hasher *self) {
    memcpy(self->key_words, BLAKE3_IV, sizeof(self->key_words));
    chunk_state_init(&self->chunk, self->key_words, 0, 0);
    self->cv_stack_len = 0;
}

void wc_blake3_update(WcBlake3Hasher *self, const void *input, usize input_len) {
    const u8 *p = (const u8 *)input;
    while (input_len > 0) {
        if (chunk_state_len(&self->chunk) == WC_BLAKE3_CHUNK_LEN) {
            Blake3Output out = chunk_state_output(&self->chunk);
            u8 cv[32];
            output_chaining_value(&out, cv);
            u64 total_chunks = self->chunk.chunk_counter + 1;
            hasher_push_cv(self, cv, total_chunks);
            chunk_state_init(&self->chunk, self->key_words, total_chunks, 0);
        }
        usize want = WC_BLAKE3_CHUNK_LEN - chunk_state_len(&self->chunk);
        usize take = WC_MIN(want, input_len);
        chunk_state_update(&self->chunk, p, take);
        p += take;
        input_len -= take;
    }
}

void wc_blake3_final(const WcBlake3Hasher *self, u8 out[WC_BLAKE3_OUT_LEN]) {
    Blake3Output current = chunk_state_output(&self->chunk);
    usize remaining = self->cv_stack_len;
    while (remaining > 0) {
        remaining--;
        u8 right_cv[32];
        output_chaining_value(&current, right_cv);
        const u8 *left_cv = self->cv_stack + remaining * 32;
        current = parent_output(left_cv, right_cv, self->key_words, 0);
    }
    output_root_bytes(&current, out);
}

WcHash256 wc_blake3_hash(const void *input, usize input_len) {
    WcBlake3Hasher hasher;
    wc_blake3_init(&hasher);
    wc_blake3_update(&hasher, input, input_len);
    WcHash256 result;
    wc_blake3_final(&hasher, result.bytes);
    return result;
}

void wc_hash256_to_hex(WcHash256 hash, char out_hex[65]) {
    static constexpr char HEX[] = "0123456789abcdef";
    for (usize i = 0; i < WC_BLAKE3_OUT_LEN; i++) {
        out_hex[i * 2] = HEX[hash.bytes[i] >> 4];
        out_hex[i * 2 + 1] = HEX[hash.bytes[i] & 0x0FU];
    }
    out_hex[64] = '\0';
}

bool wc_hash256_eq(WcHash256 a, WcHash256 b) {
    return memcmp(a.bytes, b.bytes, WC_BLAKE3_OUT_LEN) == 0;
}
