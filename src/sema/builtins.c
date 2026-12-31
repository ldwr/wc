#include "sema/sema.h"

static WcSymbol *add_builtin_struct(WcSemaCtx *ctx, WcSemModule *mod, const char *name,
                                    bool is_copy) {
    WcSymbol *sym = wc_sema_add_symbol(ctx, mod, WC_SYM_STRUCT, wc_str_from_cstr(name), true, true,
                                       (WcSpan){0, 0, 0}, nullptr);
    WcSemType *ty = WC_ARENA_NEW(&ctx->arena, WcSemType);
    ty->kind = WC_TY_STRUCT;
    ty->strukt.def_id = sym->def_id;
    ty->strukt.name = sym->name;
    ty->strukt.is_copy = is_copy;
    sym->type = ty;
    return sym;
}

static WcSymbol *add_builtin_fn(WcSemaCtx *ctx, WcSemModule *mod, const char *name,
                                WcSemType **params, usize param_count, WcSemType *ret) {
    WcSymbol *sym = wc_sema_add_symbol(ctx, mod, WC_SYM_FN, wc_str_from_cstr(name), true, true,
                                       (WcSpan){0, 0, 0}, nullptr);
    sym->type = wc_ty_fn(&ctx->types, params, param_count, ret, false);
    return sym;
}

static void add_builtin_method(WcSemaCtx *ctx, WcSemModule *mod, WcSymbol *owner, const char *name,
                               WcSemType **params, usize param_count, WcSemType *ret,
                               bool has_self, bool self_is_ref, bool self_is_mut) {
    WcSymbol *sym = wc_sema_add_symbol(ctx, mod, WC_SYM_FN, wc_str_from_cstr(name), true, true,
                                       (WcSpan){0, 0, 0}, nullptr);
    sym->type = wc_ty_fn(&ctx->types, params, param_count, ret, false);
    wc_sema_add_method(ctx, owner->def_id, sym, has_self, self_is_ref, self_is_mut);
}

void wc_sema_register_builtins(WcSemaCtx *ctx) {
    WcTypeCtx *tc = &ctx->types;

    // 1. `std` root / prelude module
    WcSemModule *m_std = wc_sema_new_module(ctx, WC_STR_LIT("std"), WC_STR_EMPTY, 0, nullptr, true);
    WcSymbol *sym_err = add_builtin_struct(ctx, m_std, "Error", true);
    sym_err->type->strukt.name = WC_STR_LIT("std::Error");
    tc->t_std_error = sym_err->type;

    // Owned move type `String` (prelude)
    WcSymbol *sym_string = add_builtin_struct(ctx, m_std, "String", false);
    ctx->t_string = sym_string->type;

    // Iterators for `str.chars()` and `str.lines()`
    WcSymbol *sym_char_iter = add_builtin_struct(ctx, m_std, "CharIter", true);
    ctx->t_char_iter = sym_char_iter->type;
    WcSymbol *sym_line_iter = add_builtin_struct(ctx, m_std, "LineIter", true);
    ctx->t_line_iter = sym_line_iter->type;

    // 2. `std::mem`
    WcSemModule *m_mem =
        wc_sema_new_module(ctx, WC_STR_LIT("std::mem"), WC_STR_EMPTY, 0, nullptr, true);
    WcSymbol *sym_alloc = add_builtin_struct(ctx, m_mem, "Allocator", false);
    ctx->t_allocator = sym_alloc->type;

    WcSymbol *sym_arena = add_builtin_struct(ctx, m_mem, "Arena", false);
    ctx->t_arena = sym_arena->type;

    WcSemType *ref_mut_alloc = wc_ty_ref(tc, ctx->t_allocator, true);
    WcSemType *ref_mut_arena = wc_ty_ref(tc, ctx->t_arena, true);
    WcSemType *byte_slice_mut = wc_ty_slice(tc, tc->t_u8, true);

    // String::new(alloc: &mut Allocator) -> String, String.len(&self) -> usize, String.clone(&self, alloc) -> String
    {
        WcSemType *p_new[] = {ref_mut_alloc};
        add_builtin_method(ctx, m_std, sym_string, "new", p_new, 1, ctx->t_string, false, false,
                           false);
        WcSemType *p_self[] = {wc_ty_ref(tc, ctx->t_string, false)};
        add_builtin_method(ctx, m_std, sym_string, "as_str", p_self, 1, tc->t_str, true, true,
                           false);
        WcSemType *p_clone[] = {wc_ty_ref(tc, ctx->t_string, false), ref_mut_alloc};
        add_builtin_method(ctx, m_std, sym_string, "clone", p_clone, 2, ctx->t_string, true, true,
                           false);
    }

    // Arena::new() -> Arena, arena.free(&mut self), arena.allocator(&mut self) -> Allocator
    {
        add_builtin_method(ctx, m_mem, sym_arena, "new", nullptr, 0, ctx->t_arena, false, false,
                           false);
        WcSemType *p_free[] = {ref_mut_arena};
        add_builtin_method(ctx, m_mem, sym_arena, "free", p_free, 1, tc->t_void, true, true, true);
        add_builtin_method(ctx, m_mem, sym_arena, "allocator", p_free, 1, ctx->t_allocator, true,
                           true, true);
    }

    // Allocator.alloc_bytes(&mut self, n: usize) -> []mut u8!, Allocator.free_bytes(&mut self, buf: []mut u8)
    {
        WcSemType *p_alloc[] = {ref_mut_alloc, tc->t_usize};
        add_builtin_method(ctx, m_mem, sym_alloc, "alloc_bytes", p_alloc, 2,
                           wc_ty_error_union(tc, byte_slice_mut, tc->t_std_error), true, true,
                           true);
        WcSemType *p_free[] = {ref_mut_alloc, byte_slice_mut};
        add_builtin_method(ctx, m_mem, sym_alloc, "free_bytes", p_free, 2, tc->t_void, true, true,
                           true);
    }

    // 3. `std::io`
    WcSemModule *m_io =
        wc_sema_new_module(ctx, WC_STR_LIT("std::io"), WC_STR_EMPTY, 0, nullptr, true);
    WcSymbol *sym_io_err = add_builtin_struct(ctx, m_io, "Error", true);
    sym_io_err->type->strukt.name = WC_STR_LIT("std::io::Error");
    ctx->t_io_error = sym_io_err->type;

    {
        WcSemType *p_str[] = {tc->t_str};
        add_builtin_fn(ctx, m_io, "print", p_str, 1, tc->t_void);
        add_builtin_fn(ctx, m_io, "eprint", p_str, 1, tc->t_void);
        add_builtin_fn(ctx, m_io, "write", p_str, 1,
                       wc_ty_error_union(tc, tc->t_void, ctx->t_io_error));
        WcSemType *p_read[] = {wc_ty_ref(tc, ctx->t_string, true)};
        add_builtin_fn(ctx, m_io, "read_line", p_read, 1,
                       wc_ty_error_union(tc, tc->t_usize, ctx->t_io_error));
    }

    // 4. `std::fs`
    WcSemModule *m_fs =
        wc_sema_new_module(ctx, WC_STR_LIT("std::fs"), WC_STR_EMPTY, 0, nullptr, true);
    WcSymbol *sym_file = add_builtin_struct(ctx, m_fs, "File", false);
    ctx->t_file = sym_file->type;

    {
        WcSemType *p_open[] = {tc->t_str};
        add_builtin_fn(ctx, m_fs, "open", p_open, 1,
                       wc_ty_error_union(tc, ctx->t_file, ctx->t_io_error));

        WcSemType *ref_mut_file = wc_ty_ref(tc, ctx->t_file, true);
        WcSemType *p_close[] = {ref_mut_file};
        add_builtin_method(ctx, m_fs, sym_file, "close", p_close, 1, tc->t_void, true, true, true);

        WcSemType *p_rstr[] = {ref_mut_file, byte_slice_mut};
        add_builtin_method(ctx, m_fs, sym_file, "read_to_str", p_rstr, 2,
                           wc_ty_error_union(tc, tc->t_str, ctx->t_io_error), true, true, true);

        WcSemType *p_rall[] = {ref_mut_file, ref_mut_alloc};
        add_builtin_method(ctx, m_fs, sym_file, "read_all", p_rall, 2,
                           wc_ty_error_union(tc, ctx->t_string, ctx->t_io_error), true, true, true);
    }

    // 5. `std::math`
    WcSemModule *m_math =
        wc_sema_new_module(ctx, WC_STR_LIT("std::math"), WC_STR_EMPTY, 0, nullptr, true);
    {
        WcSemType *p_f64[] = {tc->t_f64};
        add_builtin_fn(ctx, m_math, "sqrt", p_f64, 1, tc->t_f64);
        add_builtin_fn(ctx, m_math, "abs", p_f64, 1, tc->t_f64);
    }
}
