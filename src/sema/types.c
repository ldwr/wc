#include "sema/types.h"

static_assert(WC_TY_I8 < WC_TY_USIZE && WC_TY_USIZE + 1 == WC_TY_F32 &&
                  WC_TY_F32 + 1 == WC_TY_F64 && WC_TY_F64 + 1 == WC_TY_INT_LIT &&
                  WC_TY_INT_LIT + 1 == WC_TY_FLOAT_LIT && WC_TY_FLOAT_LIT + 1 == WC_TY_NONE_LIT,
              "WcSemTypeKind numeric and primitive ordering invariant broken");

static WcSemType *make_prim(WcArena *arena, WcSemTypeKind kind) {
    WcSemType *t = WC_ARENA_NEW(arena, WcSemType);
    t->kind = kind;
    return t;
}

void wc_type_ctx_init(WcTypeCtx *ctx, WcArena *arena) {
    ctx->arena = arena;
    ctx->t_error = make_prim(arena, WC_TY_ERROR);
    ctx->t_void = make_prim(arena, WC_TY_VOID);
    ctx->t_never = make_prim(arena, WC_TY_NEVER);
    ctx->t_bool = make_prim(arena, WC_TY_BOOL);
    ctx->t_char = make_prim(arena, WC_TY_CHAR);
    ctx->t_str = make_prim(arena, WC_TY_STR);
    ctx->t_i8 = make_prim(arena, WC_TY_I8);
    ctx->t_i16 = make_prim(arena, WC_TY_I16);
    ctx->t_i32 = make_prim(arena, WC_TY_I32);
    ctx->t_i64 = make_prim(arena, WC_TY_I64);
    ctx->t_isize = make_prim(arena, WC_TY_ISIZE);
    ctx->t_u8 = make_prim(arena, WC_TY_U8);
    ctx->t_u16 = make_prim(arena, WC_TY_U16);
    ctx->t_u32 = make_prim(arena, WC_TY_U32);
    ctx->t_u64 = make_prim(arena, WC_TY_U64);
    ctx->t_usize = make_prim(arena, WC_TY_USIZE);
    ctx->t_f32 = make_prim(arena, WC_TY_F32);
    ctx->t_f64 = make_prim(arena, WC_TY_F64);
    ctx->t_int_lit = make_prim(arena, WC_TY_INT_LIT);
    ctx->t_float_lit = make_prim(arena, WC_TY_FLOAT_LIT);
    ctx->t_none_lit = make_prim(arena, WC_TY_NONE_LIT);

    ctx->t_std_error = WC_ARENA_NEW(arena, WcSemType);
    ctx->t_std_error->kind = WC_TY_STRUCT;
    ctx->t_std_error->strukt.def_id = WC_DEF_NONE;
    ctx->t_std_error->strukt.name = WC_STR_LIT("std::Error");
    ctx->t_std_error->strukt.is_copy = true;
}

WcSemType *wc_ty_ref(WcTypeCtx *ctx, WcSemType *inner, bool is_mut) {
    WcSemType *t = WC_ARENA_NEW(ctx->arena, WcSemType);
    t->kind = WC_TY_REF;
    t->ref.is_mut = is_mut;
    t->ref.inner = inner;
    return t;
}

WcSemType *wc_ty_ptr(WcTypeCtx *ctx, WcSemType *inner, bool is_mut) {
    WcSemType *t = WC_ARENA_NEW(ctx->arena, WcSemType);
    t->kind = WC_TY_PTR;
    t->ptr.is_mut = is_mut;
    t->ptr.inner = inner;
    return t;
}

WcSemType *wc_ty_slice(WcTypeCtx *ctx, WcSemType *elem, bool is_mut) {
    WcSemType *t = WC_ARENA_NEW(ctx->arena, WcSemType);
    t->kind = WC_TY_SLICE;
    t->slice.is_mut = is_mut;
    t->slice.elem = elem;
    return t;
}

WcSemType *wc_ty_array(WcTypeCtx *ctx, WcSemType *elem, u64 len) {
    WcSemType *t = WC_ARENA_NEW(ctx->arena, WcSemType);
    t->kind = WC_TY_ARRAY;
    t->array.elem = elem;
    t->array.len = len;
    return t;
}

WcSemType *wc_ty_option(WcTypeCtx *ctx, WcSemType *inner) {
    WcSemType *t = WC_ARENA_NEW(ctx->arena, WcSemType);
    t->kind = WC_TY_OPTION;
    t->option.inner = inner;
    return t;
}

WcSemType *wc_ty_error_union(WcTypeCtx *ctx, WcSemType *ok_type, WcSemType *err_type) {
    WcSemType *t = WC_ARENA_NEW(ctx->arena, WcSemType);
    t->kind = WC_TY_ERROR_UNION;
    t->error_union.ok_type = ok_type != nullptr ? ok_type : ctx->t_void;
    t->error_union.err_type = err_type != nullptr ? err_type : ctx->t_std_error;
    return t;
}

WcSemType *wc_ty_fn(WcTypeCtx *ctx, WcSemType **params, usize param_count, WcSemType *ret_type,
                    bool is_extern) {
    WcSemType *t = WC_ARENA_NEW(ctx->arena, WcSemType);
    t->kind = WC_TY_FN;
    if (param_count > 0) {
        t->fn.params = WC_ARENA_ARRAY(ctx->arena, WcSemType *, param_count);
        memcpy(t->fn.params, params, param_count * sizeof(WcSemType *));
    }
    t->fn.param_count = param_count;
    t->fn.ret_type = ret_type != nullptr ? ret_type : ctx->t_void;
    t->fn.is_extern = is_extern;
    return t;
}

WcSemType *wc_ty_param(WcTypeCtx *ctx, WcStr name, u32 index) {
    WcSemType *t = WC_ARENA_NEW(ctx->arena, WcSemType);
    t->kind = WC_TY_PARAM;
    t->param.name = name;
    t->param.index = index;
    return t;
}

WcSemType *wc_ty_subst(WcTypeCtx *ctx, WcSemType *t, WcSemType **args, usize arg_count) {
    if (t == nullptr || arg_count == 0 || t->kind <= WC_TY_NONE_LIT) {
        return t;
    }
    switch (t->kind) {
    case WC_TY_PARAM:
        if (t->param.index < arg_count && args[t->param.index] != nullptr) {
            return args[t->param.index];
        }
        return t;
    case WC_TY_REF: {
        WcSemType *inner = wc_ty_subst(ctx, t->ref.inner, args, arg_count);
        return inner == t->ref.inner ? t : wc_ty_ref(ctx, inner, t->ref.is_mut);
    }
    case WC_TY_PTR: {
        WcSemType *inner = wc_ty_subst(ctx, t->ptr.inner, args, arg_count);
        return inner == t->ptr.inner ? t : wc_ty_ptr(ctx, inner, t->ptr.is_mut);
    }
    case WC_TY_SLICE: {
        WcSemType *elem = wc_ty_subst(ctx, t->slice.elem, args, arg_count);
        return elem == t->slice.elem ? t : wc_ty_slice(ctx, elem, t->slice.is_mut);
    }
    case WC_TY_ARRAY: {
        WcSemType *elem = wc_ty_subst(ctx, t->array.elem, args, arg_count);
        return elem == t->array.elem ? t : wc_ty_array(ctx, elem, t->array.len);
    }
    case WC_TY_OPTION: {
        WcSemType *inner = wc_ty_subst(ctx, t->option.inner, args, arg_count);
        return inner == t->option.inner ? t : wc_ty_option(ctx, inner);
    }
    case WC_TY_ERROR_UNION: {
        WcSemType *ok_t = wc_ty_subst(ctx, t->error_union.ok_type, args, arg_count);
        WcSemType *err_t = wc_ty_subst(ctx, t->error_union.err_type, args, arg_count);
        if (ok_t == t->error_union.ok_type && err_t == t->error_union.err_type) {
            return t;
        }
        return wc_ty_error_union(ctx, ok_t, err_t);
    }
    case WC_TY_FN: {
        WcSemType *ret = wc_ty_subst(ctx, t->fn.ret_type, args, arg_count);
        bool changed = (ret != t->fn.ret_type);
        WcSemType *pstack[16];
        WcSemType **np = nullptr;
        if (t->fn.param_count > 0) {
            np = t->fn.param_count <= 16
                     ? pstack
                     : WC_ARENA_ARRAY(ctx->arena, WcSemType *, t->fn.param_count);
            for (usize i = 0; i < t->fn.param_count; i++) {
                np[i] = wc_ty_subst(ctx, t->fn.params[i], args, arg_count);
                if (np[i] != t->fn.params[i]) {
                    changed = true;
                }
            }
        }
        if (!changed) {
            return t;
        }
        return wc_ty_fn(ctx, np, t->fn.param_count, ret, t->fn.is_extern);
    }
    case WC_TY_STRUCT: {
        if (t->strukt.type_arg_count == 0) {
            return t;
        }
        WcSemType *copy = WC_ARENA_NEW(ctx->arena, WcSemType);
        *copy = *t;
        copy->strukt.type_args = WC_ARENA_ARRAY(ctx->arena, WcSemType *, t->strukt.type_arg_count);
        for (usize i = 0; i < t->strukt.type_arg_count; i++) {
            copy->strukt.type_args[i] = wc_ty_subst(ctx, t->strukt.type_args[i], args, arg_count);
        }
        if (t->strukt.field_count > 0) {
            copy->strukt.fields = WC_ARENA_ARRAY(ctx->arena, WcSemField, t->strukt.field_count);
            bool all_copy = true;
            for (usize i = 0; i < t->strukt.field_count; i++) {
                copy->strukt.fields[i] = t->strukt.fields[i];
                copy->strukt.fields[i].type =
                    wc_ty_subst(ctx, t->strukt.fields[i].type, args, arg_count);
                if (!wc_ty_is_copy(copy->strukt.fields[i].type)) {
                    all_copy = false;
                }
            }
            copy->strukt.is_copy = all_copy;
        }
        return copy;
    }
    case WC_TY_ENUM: {
        if (t->enm.type_arg_count == 0) {
            return t;
        }
        WcSemType *copy = WC_ARENA_NEW(ctx->arena, WcSemType);
        *copy = *t;
        copy->enm.type_args = WC_ARENA_ARRAY(ctx->arena, WcSemType *, t->enm.type_arg_count);
        for (usize i = 0; i < t->enm.type_arg_count; i++) {
            copy->enm.type_args[i] = wc_ty_subst(ctx, t->enm.type_args[i], args, arg_count);
        }
        if (t->enm.variant_count > 0) {
            copy->enm.variants = WC_ARENA_ARRAY(ctx->arena, WcSemVariant, t->enm.variant_count);
            bool all_copy = true;
            for (usize v = 0; v < t->enm.variant_count; v++) {
                copy->enm.variants[v] = t->enm.variants[v];
                if (t->enm.variants[v].tuple_count > 0) {
                    usize tc = t->enm.variants[v].tuple_count;
                    copy->enm.variants[v].tuple_types = WC_ARENA_ARRAY(ctx->arena, WcSemType *, tc);
                    for (usize k = 0; k < tc; k++) {
                        WcSemType *st = wc_ty_subst(ctx, t->enm.variants[v].tuple_types[k], args,
                                                    arg_count);
                        copy->enm.variants[v].tuple_types[k] = st;
                        if (!wc_ty_is_copy(st)) {
                            all_copy = false;
                        }
                    }
                }
                if (t->enm.variants[v].struct_field_count > 0) {
                    usize sfc = t->enm.variants[v].struct_field_count;
                    copy->enm.variants[v].struct_fields =
                        WC_ARENA_ARRAY(ctx->arena, WcSemField, sfc);
                    for (usize k = 0; k < sfc; k++) {
                        copy->enm.variants[v].struct_fields[k] = t->enm.variants[v].struct_fields[k];
                        WcSemType *st = wc_ty_subst(
                            ctx, t->enm.variants[v].struct_fields[k].type, args, arg_count);
                        copy->enm.variants[v].struct_fields[k].type = st;
                        if (!wc_ty_is_copy(st)) {
                            all_copy = false;
                        }
                    }
                }
            }
            copy->enm.is_copy = all_copy;
        }
        return copy;
    }
    default:
        return t;
    }
}

bool wc_ty_is_int(const WcSemType *t) {
    if (t == nullptr) return false;
    return (t->kind >= WC_TY_I8 && t->kind <= WC_TY_USIZE) || t->kind == WC_TY_INT_LIT;
}

bool wc_ty_is_float(const WcSemType *t) {
    if (t == nullptr) return false;
    return t->kind == WC_TY_F32 || t->kind == WC_TY_F64 || t->kind == WC_TY_FLOAT_LIT;
}

bool wc_ty_is_numeric(const WcSemType *t) {
    return t != nullptr && t->kind >= WC_TY_I8 && t->kind <= WC_TY_FLOAT_LIT;
}

bool wc_ty_is_copy(const WcSemType *t) {
    if (t == nullptr) return true;
    switch (t->kind) {
    case WC_TY_ERROR:
    case WC_TY_VOID:
    case WC_TY_NEVER:
    case WC_TY_BOOL:
    case WC_TY_CHAR:
    case WC_TY_STR:
    case WC_TY_I8:
    case WC_TY_I16:
    case WC_TY_I32:
    case WC_TY_I64:
    case WC_TY_ISIZE:
    case WC_TY_U8:
    case WC_TY_U16:
    case WC_TY_U32:
    case WC_TY_U64:
    case WC_TY_USIZE:
    case WC_TY_F32:
    case WC_TY_F64:
    case WC_TY_INT_LIT:
    case WC_TY_FLOAT_LIT:
    case WC_TY_NONE_LIT:
    case WC_TY_PTR:
    case WC_TY_FN:
    case WC_TY_SLICE:
        return true;
    case WC_TY_REF:
        // Shared borrows (&T) are copy; exclusive borrows (&mut T) are non-copy / move!
        return !t->ref.is_mut;
    case WC_TY_ARRAY:
        return wc_ty_is_copy(t->array.elem);
    case WC_TY_OPTION:
        return wc_ty_is_copy(t->option.inner);
    case WC_TY_ERROR_UNION:
        return wc_ty_is_copy(t->error_union.ok_type) && wc_ty_is_copy(t->error_union.err_type);
    case WC_TY_STRUCT:
        return t->strukt.is_copy;
    case WC_TY_ENUM:
        return t->enm.is_copy;
    case WC_TY_TRAIT:
    case WC_TY_PARAM:
        return false; // Conservative: generic T is treated as potentially non-copy (move)!
    }
    return true;
}

WcSemType *wc_ty_default_lit(WcTypeCtx *ctx, WcSemType *t) {
    if (t == nullptr) return ctx->t_error;
    if (t->kind == WC_TY_INT_LIT) return ctx->t_i64;
    if (t->kind == WC_TY_FLOAT_LIT) return ctx->t_f64;
    return t;
}

bool wc_ty_eq(const WcSemType *a, const WcSemType *b) {
    if (a == b) return true;
    if (a == nullptr || b == nullptr) return false;
    WcSemTypeKind ak = a->kind;
    WcSemTypeKind bk = b->kind;
    if (ak == WC_TY_ERROR || bk == WC_TY_ERROR) return true;
    if (ak != bk) return false;
    // Fast path: all primitive and literal kinds have no payload.
    if (ak <= WC_TY_NONE_LIT) return true;

    switch (ak) {
    case WC_TY_REF:
        return a->ref.is_mut == b->ref.is_mut && wc_ty_eq(a->ref.inner, b->ref.inner);
    case WC_TY_PTR:
        return a->ptr.is_mut == b->ptr.is_mut && wc_ty_eq(a->ptr.inner, b->ptr.inner);
    case WC_TY_SLICE:
        return a->slice.is_mut == b->slice.is_mut && wc_ty_eq(a->slice.elem, b->slice.elem);
    case WC_TY_ARRAY:
        return a->array.len == b->array.len && wc_ty_eq(a->array.elem, b->array.elem);
    case WC_TY_OPTION:
        return wc_ty_eq(a->option.inner, b->option.inner);
    case WC_TY_ERROR_UNION:
        return wc_ty_eq(a->error_union.ok_type, b->error_union.ok_type) &&
               wc_ty_eq(a->error_union.err_type, b->error_union.err_type);
    case WC_TY_FN:
        if (a->fn.param_count != b->fn.param_count) return false;
        if (!wc_ty_eq(a->fn.ret_type, b->fn.ret_type)) return false;
        for (usize i = 0; i < a->fn.param_count; i++) {
            if (!wc_ty_eq(a->fn.params[i], b->fn.params[i])) return false;
        }
        return true;
    case WC_TY_STRUCT:
        if (a->strukt.def_id != b->strukt.def_id) return false;
        if (a->strukt.def_id == WC_DEF_NONE && !wc_str_eq(a->strukt.name, b->strukt.name)) {
            return false;
        }
        if (a->strukt.type_arg_count != b->strukt.type_arg_count) return false;
        for (usize i = 0; i < a->strukt.type_arg_count; i++) {
            if (!wc_ty_eq(a->strukt.type_args[i], b->strukt.type_args[i])) return false;
        }
        return true;
    case WC_TY_ENUM:
        if (a->enm.def_id != b->enm.def_id) return false;
        if (a->enm.def_id == WC_DEF_NONE && !wc_str_eq(a->enm.name, b->enm.name)) {
            return false;
        }
        if (a->enm.type_arg_count != b->enm.type_arg_count) return false;
        for (usize i = 0; i < a->enm.type_arg_count; i++) {
            if (!wc_ty_eq(a->enm.type_args[i], b->enm.type_args[i])) return false;
        }
        return true;
    case WC_TY_TRAIT:
        return a->trait.def_id == b->trait.def_id;
    case WC_TY_PARAM:
        return a->param.index == b->param.index && wc_str_eq(a->param.name, b->param.name);
    default:
        return true;
    }
}

bool wc_ty_can_assign(const WcSemType *expected, const WcSemType *actual) {
    if (expected == actual) return true;
    if (expected == nullptr || actual == nullptr) return true;
    WcSemTypeKind ek = expected->kind;
    WcSemTypeKind ak = actual->kind;
    if (ek == WC_TY_ERROR || ak == WC_TY_ERROR || ak == WC_TY_NEVER) return true;

    // Fast path when kinds match
    if (ek == ak) {
        if (ek <= WC_TY_NONE_LIT) return true;
        if (wc_ty_eq(expected, actual)) return true;
        if (ek == WC_TY_REF) {
            // &mut T coerces to &T
            return !expected->ref.is_mut && actual->ref.is_mut &&
                   wc_ty_eq(expected->ref.inner, actual->ref.inner);
        }
        if (ek == WC_TY_SLICE) {
            // []mut T coerces to []T
            return !expected->slice.is_mut && wc_ty_eq(expected->slice.elem, actual->slice.elem);
        }
        if (ek == WC_TY_ERROR_UNION) {
            // Error union coercion: any error `E` converts to `std::Error`
            if (wc_ty_can_assign(expected->error_union.ok_type, actual->error_union.ok_type)) {
                const WcSemType *ee = expected->error_union.err_type;
                const WcSemType *ae = actual->error_union.err_type;
                if (wc_ty_eq(ee, ae)) {
                    return true;
                }
                if (ee != nullptr && ee->kind == WC_TY_STRUCT &&
                    wc_str_eq_cstr(ee->strukt.name, "std::Error")) {
                    return true;
                }
            }
            return false;
        }
        if (ek == WC_TY_OPTION) {
            // e.g. ?T -> ??T
            return wc_ty_can_assign(expected->option.inner, actual);
        }
        return false;
    }

    // Integer & float literal coercion
    if (ak == WC_TY_INT_LIT && wc_ty_is_int(expected)) return true;
    if (ak == WC_TY_FLOAT_LIT && wc_ty_is_float(expected)) return true;
    if (ek == WC_TY_INT_LIT && wc_ty_is_int(actual)) return true;
    if (ek == WC_TY_FLOAT_LIT && wc_ty_is_float(actual)) return true;

    // Option coercions: `none` -> ?T and `T` -> ?T
    if (ek == WC_TY_OPTION) {
        if (ak == WC_TY_NONE_LIT) return true;
        return wc_ty_can_assign(expected->option.inner, actual);
    }

    // [N]T coerces to []T
    if (ek == WC_TY_SLICE && !expected->slice.is_mut && ak == WC_TY_ARRAY) {
        return wc_ty_eq(expected->slice.elem, actual->array.elem);
    }

    return false;
}

WcSemType *wc_ty_unify(WcTypeCtx *ctx, WcSemType *a, WcSemType *b) {
    if (a == nullptr || a->kind == WC_TY_ERROR) return b != nullptr ? b : ctx->t_error;
    if (b == nullptr || b->kind == WC_TY_ERROR) return a;
    if (a == b) return a;
    if (a->kind == WC_TY_NEVER) return b;
    if (b->kind == WC_TY_NEVER) return a;
    if (wc_ty_eq(a, b)) return a;
    if (a->kind == WC_TY_INT_LIT && wc_ty_is_int(b)) return b;
    if (b->kind == WC_TY_INT_LIT && wc_ty_is_int(a)) return a;
    if (a->kind == WC_TY_FLOAT_LIT && wc_ty_is_float(b)) return b;
    if (b->kind == WC_TY_FLOAT_LIT && wc_ty_is_float(a)) return a;
    if (a->kind == WC_TY_NONE_LIT && b->kind == WC_TY_OPTION) return b;
    if (b->kind == WC_TY_NONE_LIT && a->kind == WC_TY_OPTION) return a;
    if (a->kind == WC_TY_OPTION && wc_ty_can_assign(a->option.inner, b)) return a;
    if (b->kind == WC_TY_OPTION && wc_ty_can_assign(b->option.inner, a)) return b;
    return nullptr;
}

void wc_ty_format(const WcSemType *t, WcBuf *out) {
    if (t == nullptr) {
        wc_buf_push_cstr(out, "<null>");
        return;
    }
    switch (t->kind) {
    case WC_TY_ERROR: wc_buf_push_cstr(out, "<error>"); break;
    case WC_TY_VOID: wc_buf_push_cstr(out, "void"); break;
    case WC_TY_NEVER: wc_buf_push_cstr(out, "never"); break;
    case WC_TY_BOOL: wc_buf_push_cstr(out, "bool"); break;
    case WC_TY_CHAR: wc_buf_push_cstr(out, "char"); break;
    case WC_TY_STR: wc_buf_push_cstr(out, "str"); break;
    case WC_TY_I8: wc_buf_push_cstr(out, "i8"); break;
    case WC_TY_I16: wc_buf_push_cstr(out, "i16"); break;
    case WC_TY_I32: wc_buf_push_cstr(out, "i32"); break;
    case WC_TY_I64: wc_buf_push_cstr(out, "i64"); break;
    case WC_TY_ISIZE: wc_buf_push_cstr(out, "isize"); break;
    case WC_TY_U8: wc_buf_push_cstr(out, "u8"); break;
    case WC_TY_U16: wc_buf_push_cstr(out, "u16"); break;
    case WC_TY_U32: wc_buf_push_cstr(out, "u32"); break;
    case WC_TY_U64: wc_buf_push_cstr(out, "u64"); break;
    case WC_TY_USIZE: wc_buf_push_cstr(out, "usize"); break;
    case WC_TY_F32: wc_buf_push_cstr(out, "f32"); break;
    case WC_TY_F64: wc_buf_push_cstr(out, "f64"); break;
    case WC_TY_INT_LIT: wc_buf_push_cstr(out, "{integer}"); break;
    case WC_TY_FLOAT_LIT: wc_buf_push_cstr(out, "{float}"); break;
    case WC_TY_NONE_LIT: wc_buf_push_cstr(out, "none"); break;
    case WC_TY_REF:
        wc_buf_push_cstr(out, t->ref.is_mut ? "&mut " : "&");
        wc_ty_format(t->ref.inner, out);
        break;
    case WC_TY_PTR:
        wc_buf_push_cstr(out, t->ptr.is_mut ? "*mut " : "*");
        wc_ty_format(t->ptr.inner, out);
        break;
    case WC_TY_SLICE:
        wc_buf_push_cstr(out, t->slice.is_mut ? "[]mut " : "[]");
        wc_ty_format(t->slice.elem, out);
        break;
    case WC_TY_ARRAY:
        wc_buf_printf(out, "[%llu]", (unsigned long long)t->array.len);
        wc_ty_format(t->array.elem, out);
        break;
    case WC_TY_OPTION:
        wc_buf_push_char(out, '?');
        wc_ty_format(t->option.inner, out);
        break;
    case WC_TY_ERROR_UNION:
        if (t->error_union.ok_type != nullptr && t->error_union.ok_type->kind != WC_TY_VOID) {
            wc_ty_format(t->error_union.ok_type, out);
        }
        wc_buf_push_char(out, '!');
        if (t->error_union.err_type != nullptr &&
            !(t->error_union.err_type->kind == WC_TY_STRUCT &&
              wc_str_eq_cstr(t->error_union.err_type->strukt.name, "std::Error"))) {
            wc_ty_format(t->error_union.err_type, out);
        }
        break;
    case WC_TY_FN:
        wc_buf_push_cstr(out, "fn(");
        for (usize i = 0; i < t->fn.param_count; i++) {
            if (i > 0) wc_buf_push_cstr(out, ", ");
            wc_ty_format(t->fn.params[i], out);
        }
        wc_buf_push_char(out, ')');
        if (t->fn.ret_type != nullptr && t->fn.ret_type->kind != WC_TY_VOID) {
            wc_buf_push_cstr(out, " -> ");
            wc_ty_format(t->fn.ret_type, out);
        }
        break;
    case WC_TY_STRUCT:
        wc_buf_push_str(out, t->strukt.name);
        if (t->strukt.type_arg_count > 0) {
            wc_buf_push_char(out, '[');
            for (usize i = 0; i < t->strukt.type_arg_count; i++) {
                if (i > 0) wc_buf_push_cstr(out, ", ");
                wc_ty_format(t->strukt.type_args[i], out);
            }
            wc_buf_push_char(out, ']');
        }
        break;
    case WC_TY_ENUM:
        wc_buf_push_str(out, t->enm.name);
        if (t->enm.type_arg_count > 0) {
            wc_buf_push_char(out, '[');
            for (usize i = 0; i < t->enm.type_arg_count; i++) {
                if (i > 0) wc_buf_push_cstr(out, ", ");
                wc_ty_format(t->enm.type_args[i], out);
            }
            wc_buf_push_char(out, ']');
        }
        break;
    case WC_TY_TRAIT:
        wc_buf_push_str(out, t->trait.name);
        break;
    case WC_TY_PARAM:
        wc_buf_push_str(out, t->param.name);
        break;
    }
}

const char *wc_ty_to_arena_cstr(WcArena *arena, const WcSemType *t) {
    WcBuf buf;
    wc_buf_init(&buf);
    wc_ty_format(t, &buf);
    const char *res = wc_arena_cstr_copy(arena, wc_buf_as_str(&buf));
    wc_buf_free(&buf);
    return res;
}
