#ifndef WC_SEMA_TYPES_H
#define WC_SEMA_TYPES_H

#include "core/arena.h"
#include "core/common.h"

typedef u32 WcDefId;
#define WC_DEF_NONE ((WcDefId)0)

typedef struct WcSemType WcSemType;

typedef enum WcSemTypeKind : u8 {
    WC_TY_ERROR = 0, // poison type (suppresses cascading errors)
    WC_TY_VOID,
    WC_TY_NEVER,
    WC_TY_BOOL,
    WC_TY_CHAR,
    WC_TY_STR,
    WC_TY_I8,
    WC_TY_I16,
    WC_TY_I32,
    WC_TY_I64,
    WC_TY_ISIZE,
    WC_TY_U8,
    WC_TY_U16,
    WC_TY_U32,
    WC_TY_U64,
    WC_TY_USIZE,
    WC_TY_F32,
    WC_TY_F64,
    WC_TY_INT_LIT,   // untyped integer literal (converts to any int, defaults to i64)
    WC_TY_FLOAT_LIT, // untyped float literal (converts to f32/f64, defaults to f64)
    WC_TY_NONE_LIT,  // `none` literal (converts to any ?T)
    WC_TY_REF,       // &T, &mut T
    WC_TY_PTR,       // *T, *mut T
    WC_TY_SLICE,     // []T, []mut T
    WC_TY_ARRAY,     // [N]T
    WC_TY_OPTION,    // ?T
    WC_TY_ERROR_UNION, // T!E
    WC_TY_FN,        // fn(params...) -> ret
    WC_TY_STRUCT,    // nominal struct (possibly generic instantiation)
    WC_TY_ENUM,      // nominal tagged enum (possibly generic instantiation)
    WC_TY_TRAIT,     // trait interface type
    WC_TY_PARAM,     // generic type parameter T
} WcSemTypeKind;

typedef struct WcSemField {
    WcStr name;
    WcSemType *type;
    bool is_pub;
} WcSemField;

typedef struct WcSemVariant {
    WcStr name;
    WcSemType **tuple_types;
    usize tuple_count;
    WcSemField *struct_fields;
    usize struct_field_count;
} WcSemVariant;

struct WcSemType {
    WcSemTypeKind kind;
    union {
        struct {
            bool is_mut;
            WcSemType *inner;
        } ref;
        struct {
            bool is_mut;
            WcSemType *inner;
        } ptr;
        struct {
            bool is_mut;
            WcSemType *elem;
        } slice;
        struct {
            u64 len;
            WcSemType *elem;
        } array;
        struct {
            WcSemType *inner;
        } option;
        struct {
            WcSemType *ok_type;
            WcSemType *err_type;
        } error_union;
        struct {
            WcSemType **params;
            usize param_count;
            WcSemType *ret_type;
            bool is_extern;
        } fn;
        struct {
            WcDefId def_id;
            WcStr name;
            WcSemType **type_args;
            usize type_arg_count;
            WcSemField *fields;
            usize field_count;
            bool is_copy;
        } strukt;
        struct {
            WcDefId def_id;
            WcStr name;
            WcSemType **type_args;
            usize type_arg_count;
            WcSemVariant *variants;
            usize variant_count;
            bool is_copy;
        } enm;
        struct {
            WcDefId def_id;
            WcStr name;
        } trait;
        struct {
            WcStr name;
            u32 index;
        } param;
    };
};

// Shared singleton primitive & builtin type pool.
typedef struct WcTypeCtx {
    WcArena *arena;
    WcSemType *t_error;
    WcSemType *t_void;
    WcSemType *t_never;
    WcSemType *t_bool;
    WcSemType *t_char;
    WcSemType *t_str;
    WcSemType *t_i8;
    WcSemType *t_i16;
    WcSemType *t_i32;
    WcSemType *t_i64;
    WcSemType *t_isize;
    WcSemType *t_u8;
    WcSemType *t_u16;
    WcSemType *t_u32;
    WcSemType *t_u64;
    WcSemType *t_usize;
    WcSemType *t_f32;
    WcSemType *t_f64;
    WcSemType *t_int_lit;
    WcSemType *t_float_lit;
    WcSemType *t_none_lit;
    WcSemType *t_std_error; // std::Error
} WcTypeCtx;

void wc_type_ctx_init(WcTypeCtx *ctx, WcArena *arena);

WcSemType *wc_ty_ref(WcTypeCtx *ctx, WcSemType *inner, bool is_mut);
WcSemType *wc_ty_ptr(WcTypeCtx *ctx, WcSemType *inner, bool is_mut);
WcSemType *wc_ty_slice(WcTypeCtx *ctx, WcSemType *elem, bool is_mut);
WcSemType *wc_ty_array(WcTypeCtx *ctx, WcSemType *elem, u64 len);
WcSemType *wc_ty_option(WcTypeCtx *ctx, WcSemType *inner);
WcSemType *wc_ty_error_union(WcTypeCtx *ctx, WcSemType *ok_type, WcSemType *err_type);
WcSemType *wc_ty_fn(WcTypeCtx *ctx, WcSemType **params, usize param_count, WcSemType *ret_type,
                    bool is_extern);
WcSemType *wc_ty_param(WcTypeCtx *ctx, WcStr name, u32 index);

// Substitutes WC_TY_PARAM indices with `args[index]`.
WcSemType *wc_ty_subst(WcTypeCtx *ctx, WcSemType *t, WcSemType **args, usize arg_count);

bool wc_ty_is_int(const WcSemType *t);
bool wc_ty_is_float(const WcSemType *t);
bool wc_ty_is_numeric(const WcSemType *t);
bool wc_ty_is_copy(const WcSemType *t);

// Resolves literal types (`int_lit` -> `i64`, `float_lit` -> `f64`).
WcSemType *wc_ty_default_lit(WcTypeCtx *ctx, WcSemType *t);

bool wc_ty_eq(const WcSemType *a, const WcSemType *b);
bool wc_ty_can_assign(const WcSemType *expected, const WcSemType *actual);
WcSemType *wc_ty_unify(WcTypeCtx *ctx, WcSemType *a, WcSemType *b);

void wc_ty_format(const WcSemType *t, WcBuf *out);
const char *wc_ty_to_arena_cstr(WcArena *arena, const WcSemType *t);

#endif // WC_SEMA_TYPES_H
