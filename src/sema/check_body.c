#include "core/vec.h"
#include "sema/sema_internal.h"

typedef enum WcInitState : u8 {
    WC_LOCAL_UNINIT = 0,
    WC_LOCAL_INIT = 1,
    WC_LOCAL_MOVED = 2,
} WcInitState;

typedef struct WcLocalVar {
    WcStr name;
    WcSemType *type;
    u32 scope_depth;
    bool is_mut;
    bool is_param;
    bool used;
    WcInitState init_state;
    WcSpan decl_span;
    WcSpan var_kw_span; // span of `var` keyword for `var` -> `var mut` fix-it
    WcSpan move_span;

    // Lexical borrow tracking
    u32 shared_borrows;
    bool mut_borrowed;
    WcSpan borrow_span;
    i32 borrowed_from; // index of local variable this ref borrows from, or -1
    bool borrow_is_mut;
} WcLocalVar;

typedef struct WcFnChecker {
    WcSemaCtx *ctx;
    WcSemModule *mod;
    WcSemType *ret_type;
    WcSemType *self_type;
    WcTypeParamScope tparams;
    WcStr sym_name;

    WcLocalVar *locals;
    usize local_count;
    usize local_cap;

    u32 scope_depth;
    u32 loop_depth;
    u32 defer_depth;
    u32 unsafe_depth;
    bool in_borrow_context; // true when evaluating `&expr`, `&mut expr`, or `{expr}` interp
} WcFnChecker;

static WcDiag *emit_diag_v(WcFnChecker *fc, WcDiagSeverity sev, const char *code, WcSpan span,
                           const char *fmt, va_list args) {
    char stack_buf[512];
    va_list copy;
    va_copy(copy, args);
    int n = vsnprintf(stack_buf, sizeof(stack_buf), fmt, args);

    WcDiag *d = nullptr;
    if (n >= 0 && (usize)n < sizeof(stack_buf)) {
        d = wc_diag_emit(fc->ctx->diags, sev, code, span, "%s", stack_buf);
    } else if (n > 0) {
        char *heap_buf = (char *)malloc((usize)n + 1);
        if (heap_buf == nullptr) {
            va_end(copy);
            WC_PANIC("out of memory formatting diagnostic");
        }
        vsnprintf(heap_buf, (usize)n + 1, fmt, copy);
        d = wc_diag_emit(fc->ctx->diags, sev, code, span, "%s", heap_buf);
        free(heap_buf);
    } else {
        d = wc_diag_emit(fc->ctx->diags, sev, code, span, "");
    }
    va_end(copy);

    if (fc->sym_name.len > 0) {
        wc_diag_set_symbol(fc->ctx->diags, d, fc->sym_name);
    }
    return d;
}

static WcDiag *emit_err(WcFnChecker *fc, const char *code, WcSpan span, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WcDiag *d = emit_diag_v(fc, WC_DIAG_ERROR, code, span, fmt, args);
    va_end(args);
    return d;
}

static WcDiag *emit_warn(WcFnChecker *fc, const char *code, WcSpan span, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    WcDiag *d = emit_diag_v(fc, WC_DIAG_WARNING, code, span, fmt, args);
    va_end(args);
    return d;
}

static i32 add_local(WcFnChecker *fc, WcStr name, WcSemType *type, bool is_mut, bool is_param,
                     WcInitState init_state, WcSpan decl_span, WcSpan var_kw_span) {
    if (fc->local_count >= fc->local_cap) {
        usize nc = fc->local_cap == 0 ? 16 : fc->local_cap * 2;
        WcLocalVar *grown = (WcLocalVar *)realloc(fc->locals, nc * sizeof(WcLocalVar));
        if (grown == nullptr) {
            WC_PANIC("out of memory growing locals table");
        }
        fc->locals = grown;
        fc->local_cap = nc;
    }
    i32 id = (i32)fc->local_count++;
    fc->locals[id] = (WcLocalVar){
        .name = name,
        .type = type,
        .scope_depth = fc->scope_depth,
        .is_mut = is_mut,
        .is_param = is_param,
        .used = is_param || (name.len > 0 && name.data[0] == '_'),
        .init_state = init_state,
        .decl_span = decl_span,
        .var_kw_span = var_kw_span,
        .borrowed_from = -1,
    };
    return id;
}

static i32 find_local(const WcFnChecker *fc, WcStr name) {
    for (isize i = (isize)fc->local_count - 1; i >= 0; i--) {
        if (wc_str_eq(fc->locals[i].name, name)) {
            return (i32)i;
        }
    }
    return -1;
}

static void push_scope(WcFnChecker *fc) {
    fc->scope_depth++;
}

static void pop_scope(WcFnChecker *fc) {
    while (fc->local_count > 0 && fc->locals[fc->local_count - 1].scope_depth == fc->scope_depth) {
        WcLocalVar *v = &fc->locals[fc->local_count - 1];
        // Release any lexical borrow held by this binding
        if (v->borrowed_from >= 0 && (usize)v->borrowed_from < fc->local_count) {
            WcLocalVar *target = &fc->locals[v->borrowed_from];
            if (v->borrow_is_mut) {
                target->mut_borrowed = false;
            } else if (target->shared_borrows > 0) {
                target->shared_borrows--;
            }
        }
        // Warn on unused non-`_` local variables
        if (!v->used && v->name.len > 0 && v->name.data[0] != '_' &&
            !wc_str_eq_cstr(v->name, "self")) {
            WcDiag *w = emit_warn(fc, "W0401", v->decl_span, "unused variable `%.*s`",
                                  (int)v->name.len, v->name.data);
            wc_diag_add_fixit(fc->ctx->diags, w, "prefix variable with `_`", "medium",
                              (WcDiagEdit){
                                  .file_id = v->decl_span.file_id,
                                  .start = v->decl_span.start,
                                  .end = v->decl_span.start,
                                  .replacement = WC_STR_LIT("_"),
                              });
        }
        fc->local_count--;
    }
    if (fc->scope_depth > 0) {
        fc->scope_depth--;
    }
}

static void add_mut_fixit_if_local(WcFnChecker *fc, WcDiag *d, const WcLocalVar *v) {
    if (v != nullptr && !v->is_param && v->var_kw_span.end > v->var_kw_span.start) {
        wc_diag_add_fixit(fc->ctx->diags, d, "declare variable as mutable", "high",
                          (WcDiagEdit){
                              .file_id = v->var_kw_span.file_id,
                              .start = v->var_kw_span.start,
                              .end = v->var_kw_span.end,
                              .replacement = WC_STR_LIT("var mut"),
                          });
    }
}

// Finds the root local variable index of a place expression (`x`, `x.f`, `x[i]`).
static i32 root_local_of_place(const WcFnChecker *fc, const WcExpr *e) {
    while (e != nullptr) {
        if (e->kind == WC_EXPR_PATH && e->path.segment_count == 1) {
            return find_local(fc, e->path.segments[0]);
        }
        if (e->kind == WC_EXPR_SELF) {
            return find_local(fc, WC_STR_LIT("self"));
        }
        if (e->kind == WC_EXPR_FIELD) {
            e = e->field.object;
            continue;
        }
        if (e->kind == WC_EXPR_INDEX) {
            e = e->index.object;
            continue;
        }
        if (e->kind == WC_EXPR_GROUP) {
            e = e->group.inner;
            continue;
        }
        break;
    }
    return -1;
}

// Checks whether an expression returns a reference to a local stack variable (escape analysis).
static i32 escaped_local_root(const WcFnChecker *fc, const WcExpr *e) {
    if (e == nullptr) return -1;
    if (e->kind == WC_EXPR_GROUP) {
        return escaped_local_root(fc, e->group.inner);
    }
    if (e->kind == WC_EXPR_UNARY &&
        (e->unary.op == WC_UNOP_REF || e->unary.op == WC_UNOP_REF_MUT)) {
        i32 root = root_local_of_place(fc, e->unary.operand);
        if (root >= 0) {
            const WcLocalVar *v = &fc->locals[root];
            // Returning `&param` when `param` is already `&T`/`&mut T` is fine;
            // returning `&local` (stack variable) escapes!
            if (!v->is_param || v->type->kind != WC_TY_REF) {
                return root;
            }
        }
        return -1;
    }
    if (e->kind == WC_EXPR_PATH && e->path.segment_count == 1) {
        i32 id = find_local(fc, e->path.segments[0]);
        if (id >= 0 && fc->locals[id].borrowed_from >= 0) {
            i32 target = fc->locals[id].borrowed_from;
            if (!fc->locals[target].is_param || fc->locals[target].type->kind != WC_TY_REF) {
                return target;
            }
        }
    }
    return -1;
}

// Recursively infers generic type arguments by matching `param_ty` against `arg_ty`.
static void infer_type_args(const WcSemType *param_ty, WcSemType *arg_ty, WcSemType **inferred,
                            usize count) {
    if (param_ty == nullptr || arg_ty == nullptr || arg_ty->kind == WC_TY_ERROR) return;
    if (param_ty->kind == WC_TY_PARAM) {
        if (param_ty->param.index < count && inferred[param_ty->param.index] == nullptr) {
            inferred[param_ty->param.index] = arg_ty;
        }
        return;
    }
    if (param_ty->kind == WC_TY_REF && arg_ty->kind == WC_TY_REF) {
        infer_type_args(param_ty->ref.inner, arg_ty->ref.inner, inferred, count);
    } else if (param_ty->kind == WC_TY_PTR && arg_ty->kind == WC_TY_PTR) {
        infer_type_args(param_ty->ptr.inner, arg_ty->ptr.inner, inferred, count);
    } else if (param_ty->kind == WC_TY_SLICE && arg_ty->kind == WC_TY_SLICE) {
        infer_type_args(param_ty->slice.elem, arg_ty->slice.elem, inferred, count);
    } else if (param_ty->kind == WC_TY_OPTION && arg_ty->kind == WC_TY_OPTION) {
        infer_type_args(param_ty->option.inner, arg_ty->option.inner, inferred, count);
    } else if (param_ty->kind == WC_TY_STRUCT && arg_ty->kind == WC_TY_STRUCT &&
               param_ty->strukt.def_id == arg_ty->strukt.def_id &&
               param_ty->strukt.type_arg_count == arg_ty->strukt.type_arg_count) {
        for (usize i = 0; i < param_ty->strukt.type_arg_count; i++) {
            infer_type_args(param_ty->strukt.type_args[i], arg_ty->strukt.type_args[i], inferred,
                            count);
        }
    }
}

static WcSemType *check_expr(WcFnChecker *fc, const WcExpr *e, WcSemType *expected);
static WcSemType *check_block(WcFnChecker *fc, const WcBlock *b, WcSemType *expected);
static void check_stmt(WcFnChecker *fc, const WcStmt *s);

static bool place_is_mutable(WcFnChecker *fc, const WcExpr *place, WcLocalVar **out_local) {
    if (out_local) *out_local = nullptr;
    if (place == nullptr) return false;

    if (place->kind == WC_EXPR_GROUP) {
        return place_is_mutable(fc, place->group.inner, out_local);
    }
    if (place->kind == WC_EXPR_PATH && place->path.segment_count == 1) {
        i32 id = find_local(fc, place->path.segments[0]);
        if (id >= 0) {
            WcLocalVar *v = &fc->locals[id];
            if (out_local) *out_local = v;
            if (v->is_mut) return true;
            if (v->type != nullptr && v->type->kind == WC_TY_REF && v->type->ref.is_mut) {
                return true;
            }
            return false;
        }
        return false;
    }
    if (place->kind == WC_EXPR_SELF) {
        i32 id = find_local(fc, WC_STR_LIT("self"));
        if (id >= 0) {
            WcLocalVar *v = &fc->locals[id];
            if (out_local) *out_local = v;
            if (v->is_mut) return true;
            if (v->type != nullptr && v->type->kind == WC_TY_REF && v->type->ref.is_mut) {
                return true;
            }
        }
        return false;
    }
    if (place->kind == WC_EXPR_UNARY && place->unary.op == WC_UNOP_DEREF) {
        WcSemType *op_ty = wc_sema_get_expr_type(fc->ctx, place->unary.operand);
        if (op_ty == nullptr) {
            op_ty = check_expr(fc, place->unary.operand, nullptr);
        }
        if (op_ty->kind == WC_TY_REF) return op_ty->ref.is_mut;
        if (op_ty->kind == WC_TY_PTR) return op_ty->ptr.is_mut;
        return false;
    }
    if (place->kind == WC_EXPR_FIELD) {
        WcSemType *obj_ty = wc_sema_get_expr_type(fc->ctx, place->field.object);
        if (obj_ty == nullptr) {
            bool saved = fc->in_borrow_context;
            fc->in_borrow_context = true;
            obj_ty = check_expr(fc, place->field.object, nullptr);
            fc->in_borrow_context = saved;
        }
        if (obj_ty->kind == WC_TY_REF) return obj_ty->ref.is_mut;
        if (obj_ty->kind == WC_TY_PTR) return obj_ty->ptr.is_mut;
        return place_is_mutable(fc, place->field.object, out_local);
    }
    if (place->kind == WC_EXPR_INDEX) {
        WcSemType *obj_ty = wc_sema_get_expr_type(fc->ctx, place->index.object);
        if (obj_ty == nullptr) {
            bool saved = fc->in_borrow_context;
            fc->in_borrow_context = true;
            obj_ty = check_expr(fc, place->index.object, nullptr);
            fc->in_borrow_context = saved;
        }
        if (obj_ty->kind == WC_TY_SLICE) return obj_ty->slice.is_mut;
        if (obj_ty->kind == WC_TY_PTR) return obj_ty->ptr.is_mut;
        if (obj_ty->kind == WC_TY_REF) {
            if (obj_ty->ref.inner->kind == WC_TY_SLICE) return obj_ty->ref.inner->slice.is_mut;
            return obj_ty->ref.is_mut;
        }
        return place_is_mutable(fc, place->index.object, out_local);
    }
    return true; // Temporary rvalue (e.g., `&mut arena.allocator()`) can be mutably borrowed
}

static void check_pattern_bind(WcFnChecker *fc, const WcPat *pat, WcSemType *scrut_ty,
                               bool unwrap_option) {
    WcTypeCtx *tc = &fc->ctx->types;
    if (pat == nullptr || scrut_ty == nullptr) return;

    switch (pat->kind) {
    case WC_PAT_ERROR:
    case WC_PAT_WILDCARD:
        return;

    case WC_PAT_BINDING: {
        // Matching an option `?T` with a binding arm (`val => ...`) unwraps to inner `T`.
        WcSemType *bind_ty = (unwrap_option && scrut_ty->kind == WC_TY_OPTION &&
                              scrut_ty->option.inner != nullptr)
                                 ? scrut_ty->option.inner
                                 : scrut_ty;
        add_local(fc, pat->binding.name, bind_ty, pat->binding.is_mut, false, WC_LOCAL_INIT,
                  pat->span, (WcSpan){0, 0, 0});
        return;
    }

    case WC_PAT_LITERAL: {
        WcSemType *lt = check_expr(fc, pat->literal.expr, scrut_ty);
        if (!wc_ty_can_assign(scrut_ty, lt)) {
            // Allow matching `u8` byte against `char` ASCII literal (e.g. `match src[pos] { '{' => ... }`)
            if (!(scrut_ty->kind == WC_TY_U8 && lt->kind == WC_TY_CHAR)) {
                emit_err(fc, "W0213", pat->span, "pattern type `%s` does not match scrutinee `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, lt),
                         wc_ty_to_arena_cstr(&fc->ctx->arena, scrut_ty));
            }
        }
        return;
    }

    case WC_PAT_RANGE: {
        WcSemType *st = check_expr(fc, pat->range.start, scrut_ty);
        WcSemType *et = check_expr(fc, pat->range.end, scrut_ty);
        if (!wc_ty_can_assign(scrut_ty, st) || !wc_ty_can_assign(scrut_ty, et)) {
            if (!(scrut_ty->kind == WC_TY_U8 && st->kind == WC_TY_CHAR && et->kind == WC_TY_CHAR)) {
                emit_err(fc, "W0213", pat->span, "range pattern does not match scrutinee type `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, scrut_ty));
            }
        }
        return;
    }

    case WC_PAT_OR:
        for (usize i = 0; i < pat->or_pat.alt_count; i++) {
            check_pattern_bind(fc, pat->or_pat.alts[i], scrut_ty, unwrap_option);
        }
        return;

    case WC_PAT_PATH: {
        // Handle `ok(v)` / `err(e)` on error unions
        if (pat->path.path.segment_count == 1) {
            WcStr name = pat->path.path.segments[0];
            if (wc_str_eq_cstr(name, "ok") && scrut_ty->kind == WC_TY_ERROR_UNION) {
                if (pat->path.arg_count == 1) {
                    check_pattern_bind(fc, pat->path.args[0], scrut_ty->error_union.ok_type, false);
                }
                return;
            }
            if (wc_str_eq_cstr(name, "err") && scrut_ty->kind == WC_TY_ERROR_UNION) {
                if (pat->path.arg_count == 1) {
                    check_pattern_bind(fc, pat->path.args[0], scrut_ty->error_union.err_type, false);
                }
                return;
            }
        }
        WcSemType *enum_ty = nullptr;
        WcSemVariant *variant = nullptr;
        WcSymbol *sym =
            wc_sema_lookup_path(fc->ctx, fc->mod, &pat->path.path, &enum_ty, &variant);
        if (sym == nullptr || variant == nullptr) {
            emit_err(fc, "W0213", pat->span, "unresolved enum variant in pattern");
            return;
        }
        if (scrut_ty->kind != WC_TY_ERROR && !wc_ty_eq(scrut_ty, enum_ty)) {
            emit_err(fc, "W0213", pat->span, "pattern variant `%s` does not match scrutinee `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, enum_ty),
                     wc_ty_to_arena_cstr(&fc->ctx->arena, scrut_ty));
        }
        for (usize i = 0; i < pat->path.arg_count; i++) {
            WcSemType *pt = i < variant->tuple_count ? variant->tuple_types[i] : tc->t_error;
            check_pattern_bind(fc, pat->path.args[i], pt, false);
        }
        return;
    }
    }
}

static void mark_pat_coverage(const WcPat *pat, const WcSemType *scrut_ty, bool *has_wildcard,
                              bool *covered_variants, bool *covered_true, bool *covered_false,
                              bool *covered_none, bool *covered_some, bool *covered_ok,
                              bool *covered_err) {
    if (pat == nullptr) return;
    switch (pat->kind) {
    case WC_PAT_WILDCARD:
        *has_wildcard = true;
        return;
    case WC_PAT_BINDING:
        if (scrut_ty->kind == WC_TY_OPTION) {
            *covered_some = true;
        } else {
            *has_wildcard = true;
        }
        return;
    case WC_PAT_OR:
        for (usize i = 0; i < pat->or_pat.alt_count; i++) {
            mark_pat_coverage(pat->or_pat.alts[i], scrut_ty, has_wildcard, covered_variants,
                              covered_true, covered_false, covered_none, covered_some, covered_ok,
                              covered_err);
        }
        return;
    case WC_PAT_LITERAL:
        if (pat->literal.expr->kind == WC_EXPR_BOOL) {
            if (pat->literal.expr->bool_val) *covered_true = true;
            else *covered_false = true;
        } else if (pat->literal.expr->kind == WC_EXPR_NONE) {
            *covered_none = true;
        }
        return;
    case WC_PAT_PATH:
        if (pat->path.path.segment_count == 1) {
            if (wc_str_eq_cstr(pat->path.path.segments[0], "ok")) *covered_ok = true;
            if (wc_str_eq_cstr(pat->path.path.segments[0], "err")) *covered_err = true;
        }
        if (scrut_ty->kind == WC_TY_ENUM && covered_variants != nullptr) {
            WcStr vname = pat->path.path.segment_count > 0
                              ? pat->path.path.segments[pat->path.path.segment_count - 1]
                              : WC_STR_EMPTY;
            for (usize i = 0; i < scrut_ty->enm.variant_count; i++) {
                if (wc_str_eq(scrut_ty->enm.variants[i].name, vname)) {
                    covered_variants[i] = true;
                }
            }
        }
        return;
    default:
        return;
    }
}

static WcSemType *check_call(WcFnChecker *fc, const WcExpr *e) {
    WcTypeCtx *tc = &fc->ctx->types;
    const WcExpr *callee = e->call.callee;

    // 1. Check same-call argument borrow aliasing (`swap(&mut a, &mut a)` or `f(&a, &mut a)`)
    typedef struct CallBorrow {
        i32 local_id;
        bool is_mut;
        WcSpan span;
    } CallBorrow;
    CallBorrow cborrows[32];
    usize cborrow_count = 0;

    for (usize i = 0; i < e->call.arg_count; i++) {
        const WcExpr *arg = e->call.args[i];
        if (arg->kind == WC_EXPR_UNARY &&
            (arg->unary.op == WC_UNOP_REF || arg->unary.op == WC_UNOP_REF_MUT)) {
            i32 lid = root_local_of_place(fc, arg->unary.operand);
            bool is_m = (arg->unary.op == WC_UNOP_REF_MUT);
            if (lid >= 0) {
                for (usize j = 0; j < cborrow_count; j++) {
                    if (cborrows[j].local_id == lid && (is_m || cborrows[j].is_mut)) {
                        WcDiag *d = emit_err(fc, "W0305", arg->span,
                                             "cannot borrow `%.*s` as %s because it is already "
                                             "borrowed in this call",
                                             (int)fc->locals[lid].name.len,
                                             fc->locals[lid].name.data,
                                             is_m ? "mutable" : "immutable");
                        wc_diag_add_related(fc->ctx->diags, d, cborrows[j].span,
                                            "first borrow occurs here");
                        break;
                    }
                }
                if (cborrow_count < 32) {
                    cborrows[cborrow_count++] =
                        (CallBorrow){.local_id = lid, .is_mut = is_m, .span = arg->span};
                }
            }
        }
    }

    // 2. Method call: `obj.method(args...)`
    if (callee->kind == WC_EXPR_FIELD) {
        bool saved_borrow = fc->in_borrow_context;
        fc->in_borrow_context = true;
        WcSemType *obj_ty = check_expr(fc, callee->field.object, nullptr);
        fc->in_borrow_context = saved_borrow;

        WcStr mname = callee->field.field;
        WcSemType *deref_ty = (obj_ty->kind == WC_TY_REF) ? obj_ty->ref.inner : obj_ty;

        // Built-in `str` and `String` convenience methods
        if (deref_ty->kind == WC_TY_STR ||
            (deref_ty->kind == WC_TY_STRUCT && deref_ty->strukt.def_id == fc->ctx->t_string->strukt.def_id)) {
            if (wc_str_eq_cstr(mname, "chars")) {
                return fc->ctx->t_char_iter;
            }
            if (wc_str_eq_cstr(mname, "lines")) {
                return fc->ctx->t_line_iter;
            }
            if (wc_str_eq_cstr(mname, "contains")) {
                if (e->call.arg_count != 1) {
                    emit_err(fc, "W0207", e->span, "`contains` expects 1 argument, found %zu",
                             e->call.arg_count);
                } else {
                    WcSemType *at = check_expr(fc, e->call.args[0], tc->t_str);
                    if (!wc_ty_can_assign(tc->t_str, at)) {
                        emit_err(fc, "W0206", e->call.args[0]->span,
                                 "expected `str`, found `%s`",
                                 wc_ty_to_arena_cstr(&fc->ctx->arena, at));
                    }
                }
                return tc->t_bool;
            }
        }

        if (deref_ty->kind == WC_TY_ERROR) {
            for (usize i = 0; i < e->call.arg_count; i++) check_expr(fc, e->call.args[i], nullptr);
            return tc->t_error;
        }

        WcDefId owner_def = WC_DEF_NONE;
        WcSemType **owner_gargs = nullptr;
        usize owner_garg_count = 0;
        if (deref_ty->kind == WC_TY_STRUCT) {
            owner_def = deref_ty->strukt.def_id;
            owner_gargs = deref_ty->strukt.type_args;
            owner_garg_count = deref_ty->strukt.type_arg_count;
        } else if (deref_ty->kind == WC_TY_ENUM) {
            owner_def = deref_ty->enm.def_id;
            owner_gargs = deref_ty->enm.type_args;
            owner_garg_count = deref_ty->enm.type_arg_count;
        }

        WcMethodEntry *method = wc_sema_find_method(fc->ctx, owner_def, mname);
        if (method == nullptr) {
            emit_err(fc, "W0208", callee->span, "no method named `%.*s` found for type `%s`",
                     (int)mname.len, mname.data, wc_ty_to_arena_cstr(&fc->ctx->arena, deref_ty));
            return tc->t_error;
        }
        wc_sema_check_visibility(fc->ctx, fc->mod, method->sym, callee->span);
        wc_map_put(&fc->ctx->expr_defs, (u64)(uintptr_t)e, method->sym);

        // Check receiver mutability for `&mut self`
        if (method->has_self && method->self_is_ref && method->self_is_mut) {
            WcLocalVar *rloc = nullptr;
            if (!place_is_mutable(fc, callee->field.object, &rloc)) {
                WcDiag *d = emit_err(fc, "W0302", callee->field.object->span,
                                     "cannot call `&mut self` method `%.*s` on immutable receiver",
                                     (int)mname.len, mname.data);
                add_mut_fixit_if_local(fc, d, rloc);
            }
        }

        WcSemType *mty = method->sym->type;
        if (owner_garg_count > 0) {
            mty = wc_ty_subst(tc, mty, owner_gargs, owner_garg_count);
        }
        usize expected_args =
            method->has_self && mty->fn.param_count > 0 ? mty->fn.param_count - 1 : mty->fn.param_count;
        usize param_offset = method->has_self ? 1 : 0;

        if (e->call.arg_count != expected_args) {
            emit_err(fc, "W0207", e->span, "method `%.*s` expects %zu argument(s), found %zu",
                     (int)mname.len, mname.data, expected_args, e->call.arg_count);
        }
        for (usize i = 0; i < e->call.arg_count; i++) {
            WcSemType *pt = (i + param_offset < mty->fn.param_count)
                                ? mty->fn.params[i + param_offset]
                                : nullptr;
            WcSemType *at = check_expr(fc, e->call.args[i], pt);
            if (pt != nullptr && !wc_ty_can_assign(pt, at)) {
                emit_err(fc, "W0206", e->call.args[i]->span,
                         "mismatched argument type: expected `%s`, found `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, pt),
                         wc_ty_to_arena_cstr(&fc->ctx->arena, at));
            }
        }
        return mty->fn.ret_type;
    }

    // 3. Enum variant constructor call: `ParseError::InvalidDigit(ch)`
    if (callee->kind == WC_EXPR_PATH) {
        WcSemType *enum_ty = nullptr;
        WcSemVariant *variant = nullptr;
        WcSymbol *psym = wc_sema_lookup_path(fc->ctx, fc->mod, &callee->path, &enum_ty, &variant);
        if (variant != nullptr && enum_ty != nullptr) {
            if (e->call.arg_count != variant->tuple_count) {
                emit_err(fc, "W0207", e->span,
                         "variant `%.*s` expects %zu payload argument(s), found %zu",
                         (int)variant->name.len, variant->name.data, variant->tuple_count,
                         e->call.arg_count);
            }
            for (usize i = 0; i < e->call.arg_count; i++) {
                WcSemType *pt = i < variant->tuple_count ? variant->tuple_types[i] : nullptr;
                WcSemType *at = check_expr(fc, e->call.args[i], pt);
                if (pt != nullptr && !wc_ty_can_assign(pt, at)) {
                    emit_err(fc, "W0206", e->call.args[i]->span,
                             "variant payload type mismatch: expected `%s`, found `%s`",
                             wc_ty_to_arena_cstr(&fc->ctx->arena, pt),
                             wc_ty_to_arena_cstr(&fc->ctx->arena, at));
                }
            }
            return enum_ty;
        }

        // Generic function or associated generic method call (`Vec[i64]::new()` or `swap(&mut a, &mut b)`)
        if (psym != nullptr && psym->kind == WC_SYM_FN && psym->type != nullptr &&
            psym->type->kind == WC_TY_FN) {
            wc_map_put(&fc->ctx->expr_defs, (u64)(uintptr_t)e, psym);
            if (psym->type->fn.is_extern && fc->unsafe_depth == 0) {
                emit_err(fc, "W0310", e->span,
                         "calling `extern` function `%.*s` requires an `unsafe` block",
                         (int)psym->name.len, psym->name.data);
            }

            WcSemType *fn_ty = psym->type;
            // Handle explicit generic args on path (e.g. `Vec[i64]::new()` or `swap[i64](...)`)
            if (callee->path.generic_arg_count > 0 && psym->generic_param_count > 0) {
                usize gcount = callee->path.generic_arg_count;
                WcSemType *gargs_stack[16];
                WcSemType **gargs =
                    gcount <= 16 ? gargs_stack : (WcSemType **)malloc(gcount * sizeof(WcSemType *));
                if (gargs == nullptr) WC_PANIC("out of memory checking generic call");
                for (usize g = 0; g < gcount; g++) {
                    gargs[g] = wc_sema_resolve_type(fc->ctx, fc->mod, callee->path.generic_args[g],
                                                    fc->tparams);
                }
                fn_ty = wc_ty_subst(tc, fn_ty, gargs, gcount);
                usize midx = wc_sema_record_mono(fc->ctx, psym->def_id, gargs, gcount, fn_ty);
                if (gargs != gargs_stack) free(gargs);
                if (midx != SIZE_MAX) {
                    wc_map_put(&fc->ctx->expr_monos, (u64)(uintptr_t)e,
                               (void *)(uintptr_t)(midx + 1));
                }
            } else if (psym->generic_param_count > 0) {
                // Infer generic args from call arguments!
                usize gcount = psym->generic_param_count;
                usize acount = e->call.arg_count;
                WcSemType *inferred_stack[16];
                WcSemType **inferred =
                    gcount <= 16 ? inferred_stack : (WcSemType **)calloc(gcount, sizeof(WcSemType *));
                if (inferred == nullptr) WC_PANIC("out of memory inferring generic args");
                if (inferred == inferred_stack) {
                    memset(inferred_stack, 0, gcount * sizeof(WcSemType *));
                }
                WcSemType *arg_types_stack[16];
                WcSemType **arg_types = nullptr;
                if (acount > 0) {
                    arg_types = acount <= 16 ? arg_types_stack
                                             : (WcSemType **)malloc(acount * sizeof(WcSemType *));
                    if (arg_types == nullptr) WC_PANIC("out of memory checking generic call args");
                }
                for (usize i = 0; i < acount; i++) {
                    arg_types[i] = wc_ty_default_lit(tc, check_expr(fc, e->call.args[i], nullptr));
                    if (i < fn_ty->fn.param_count) {
                        infer_type_args(fn_ty->fn.params[i], arg_types[i], inferred, gcount);
                    }
                }
                fn_ty = wc_ty_subst(tc, fn_ty, inferred, gcount);
                usize midx = wc_sema_record_mono(fc->ctx, psym->def_id, inferred, gcount, fn_ty);
                if (inferred != inferred_stack) free(inferred);
                if (midx != SIZE_MAX) {
                    wc_map_put(&fc->ctx->expr_monos, (u64)(uintptr_t)e,
                               (void *)(uintptr_t)(midx + 1));
                }
                if (acount != fn_ty->fn.param_count) {
                    emit_err(fc, "W0207", e->span, "function `%.*s` expects %zu argument(s), found %zu",
                             (int)psym->name.len, psym->name.data, fn_ty->fn.param_count, acount);
                }
                for (usize i = 0; i < acount && i < fn_ty->fn.param_count; i++) {
                    if (!wc_ty_can_assign(fn_ty->fn.params[i], arg_types[i])) {
                        emit_err(fc, "W0206", e->call.args[i]->span,
                                 "mismatched argument type: expected `%s`, found `%s`",
                                 wc_ty_to_arena_cstr(&fc->ctx->arena, fn_ty->fn.params[i]),
                                 wc_ty_to_arena_cstr(&fc->ctx->arena, arg_types[i]));
                    }
                }
                if (arg_types != nullptr && arg_types != arg_types_stack) free(arg_types);
                return fn_ty->fn.ret_type;
            }

            if (e->call.arg_count != fn_ty->fn.param_count) {
                emit_err(fc, "W0207", e->span, "function `%.*s` expects %zu argument(s), found %zu",
                         (int)psym->name.len, psym->name.data, fn_ty->fn.param_count,
                         e->call.arg_count);
            }
            for (usize i = 0; i < e->call.arg_count; i++) {
                WcSemType *pt = i < fn_ty->fn.param_count ? fn_ty->fn.params[i] : nullptr;
                WcSemType *at = check_expr(fc, e->call.args[i], pt);
                if (pt != nullptr && !wc_ty_can_assign(pt, at)) {
                    emit_err(fc, "W0206", e->call.args[i]->span,
                             "mismatched argument type: expected `%s`, found `%s`",
                             wc_ty_to_arena_cstr(&fc->ctx->arena, pt),
                             wc_ty_to_arena_cstr(&fc->ctx->arena, at));
                }
            }
            return fn_ty->fn.ret_type;
        }
    }

    // 4. Indirect function value call (`cb(1, 2)`)
    WcSemType *callee_ty = check_expr(fc, callee, nullptr);
    if (callee_ty->kind == WC_TY_ERROR) {
        for (usize i = 0; i < e->call.arg_count; i++) check_expr(fc, e->call.args[i], nullptr);
        return tc->t_error;
    }
    if (callee_ty->kind != WC_TY_FN) {
        emit_err(fc, "W0208", callee->span, "cannot call non-function type `%s`",
                 wc_ty_to_arena_cstr(&fc->ctx->arena, callee_ty));
        return tc->t_error;
    }
    if (callee_ty->fn.is_extern && fc->unsafe_depth == 0) {
        emit_err(fc, "W0310", e->span, "calling `extern` function requires an `unsafe` block");
    }
    if (e->call.arg_count != callee_ty->fn.param_count) {
        emit_err(fc, "W0207", e->span, "expected %zu argument(s), found %zu",
                 callee_ty->fn.param_count, e->call.arg_count);
    }
    for (usize i = 0; i < e->call.arg_count; i++) {
        WcSemType *pt = i < callee_ty->fn.param_count ? callee_ty->fn.params[i] : nullptr;
        WcSemType *at = check_expr(fc, e->call.args[i], pt);
        if (pt != nullptr && !wc_ty_can_assign(pt, at)) {
            emit_err(fc, "W0206", e->call.args[i]->span,
                     "mismatched argument type: expected `%s`, found `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, pt),
                     wc_ty_to_arena_cstr(&fc->ctx->arena, at));
        }
    }
    return callee_ty->fn.ret_type;
}

static WcSemType *check_expr(WcFnChecker *fc, const WcExpr *e, WcSemType *expected) {
    WcTypeCtx *tc = &fc->ctx->types;
    if (e == nullptr) return tc->t_error;

    WcSemType *result = tc->t_error;

    switch (e->kind) {
    case WC_EXPR_ERROR:
        result = tc->t_error;
        break;

    case WC_EXPR_INT:
        result = (expected != nullptr && wc_ty_is_int(expected)) ? expected : tc->t_int_lit;
        break;

    case WC_EXPR_FLOAT:
        result = (expected != nullptr && wc_ty_is_float(expected)) ? expected : tc->t_float_lit;
        break;

    case WC_EXPR_CHAR:
        result = tc->t_char;
        break;

    case WC_EXPR_STRING:
    case WC_EXPR_RAW_STRING:
        result = tc->t_str;
        break;

    case WC_EXPR_INTERP_STR: {
        // Interpolated expressions are borrowed for formatting (never moved!).
        bool saved = fc->in_borrow_context;
        fc->in_borrow_context = true;
        for (usize i = 0; i < e->interp.expr_count; i++) {
            (void)check_expr(fc, e->interp.exprs[i], nullptr);
        }
        fc->in_borrow_context = saved;
        result = tc->t_str;
        break;
    }

    case WC_EXPR_BOOL:
        result = tc->t_bool;
        break;

    case WC_EXPR_NONE:
        result = (expected != nullptr && expected->kind == WC_TY_OPTION) ? expected : tc->t_none_lit;
        break;

    case WC_EXPR_UNINIT:
        if (fc->unsafe_depth == 0) {
            emit_err(fc, "W0310", e->span, "`uninit` requires an `unsafe` block");
        }
        result = expected != nullptr ? expected : tc->t_error;
        break;

    case WC_EXPR_SELF: {
        i32 sid = find_local(fc, WC_STR_LIT("self"));
        if (sid < 0) {
            emit_err(fc, "W0204", e->span, "`self` is not in scope");
            result = tc->t_error;
        } else {
            fc->locals[sid].used = true;
            result = fc->locals[sid].type;
        }
        break;
    }

    case WC_EXPR_OK: {
        WcSemType *ok_expected =
            (expected != nullptr && expected->kind == WC_TY_ERROR_UNION)
                ? expected->error_union.ok_type
                : ((fc->ret_type != nullptr && fc->ret_type->kind == WC_TY_ERROR_UNION)
                       ? fc->ret_type->error_union.ok_type
                       : nullptr);
        WcSemType *val_ty = tc->t_void;
        if (e->result_val.value != nullptr) {
            val_ty = check_expr(fc, e->result_val.value, ok_expected);
        }
        WcSemType *err_ty =
            (expected != nullptr && expected->kind == WC_TY_ERROR_UNION)
                ? expected->error_union.err_type
                : ((fc->ret_type != nullptr && fc->ret_type->kind == WC_TY_ERROR_UNION)
                       ? fc->ret_type->error_union.err_type
                       : tc->t_std_error);
        result = wc_ty_error_union(tc, val_ty, err_ty);
        break;
    }

    case WC_EXPR_ERR: {
        WcSemType *err_expected =
            (expected != nullptr && expected->kind == WC_TY_ERROR_UNION)
                ? expected->error_union.err_type
                : ((fc->ret_type != nullptr && fc->ret_type->kind == WC_TY_ERROR_UNION)
                       ? fc->ret_type->error_union.err_type
                       : nullptr);
        WcSemType *et = check_expr(fc, e->result_val.value, err_expected);
        WcSemType *ok_ty =
            (expected != nullptr && expected->kind == WC_TY_ERROR_UNION)
                ? expected->error_union.ok_type
                : ((fc->ret_type != nullptr && fc->ret_type->kind == WC_TY_ERROR_UNION)
                       ? fc->ret_type->error_union.ok_type
                       : tc->t_never);
        result = wc_ty_error_union(tc, ok_ty, et);
        break;
    }

    case WC_EXPR_PATH: {
        // Single-segment local variable lookup first!
        if (e->path.segment_count == 1) {
            i32 lid = find_local(fc, e->path.segments[0]);
            if (lid >= 0) {
                WcLocalVar *v = &fc->locals[lid];
                v->used = true;
                if (v->init_state == WC_LOCAL_UNINIT) {
                    emit_err(fc, "W0301", e->span, "use of uninitialized variable `%.*s`",
                             (int)v->name.len, v->name.data);
                } else if (v->init_state == WC_LOCAL_MOVED) {
                    WcDiag *d = emit_err(fc, "W0304", e->span, "use of moved value `%.*s`",
                                         (int)v->name.len, v->name.data);
                    wc_diag_add_related(fc->ctx->diags, d, v->move_span, "value moved here");
                } else if (!fc->in_borrow_context && !wc_ty_is_copy(v->type)) {
                    if (v->shared_borrows > 0 || v->mut_borrowed) {
                        WcDiag *d = emit_err(fc, "W0305", e->span,
                                             "cannot move `%.*s` because it is borrowed",
                                             (int)v->name.len, v->name.data);
                        wc_diag_add_related(fc->ctx->diags, d, v->borrow_span,
                                            "borrow occurs here");
                    }
                    v->init_state = WC_LOCAL_MOVED;
                    v->move_span = e->span;
                }
                result = v->type;
                break;
            }
        }

        // Global / module / enum variant lookup
        WcSemType *enum_ty = nullptr;
        WcSemVariant *variant = nullptr;
        WcSymbol *sym = wc_sema_lookup_path(fc->ctx, fc->mod, &e->path, &enum_ty, &variant);
        if (variant != nullptr && enum_ty != nullptr) {
            if (variant->tuple_count > 0 || variant->struct_field_count > 0) {
                emit_err(fc, "W0207", e->span, "enum variant `%.*s` requires payload arguments",
                         (int)variant->name.len, variant->name.data);
            }
            result = enum_ty;
            break;
        }
        if (sym == nullptr) {
            WcStr last = e->path.segment_count > 0 ? e->path.segments[e->path.segment_count - 1]
                                                   : WC_STR_EMPTY;
            emit_err(fc, "W0200", e->span, "unresolved identifier `%.*s`", (int)last.len,
                     last.data);
            result = tc->t_error;
            break;
        }
        wc_map_put(&fc->ctx->expr_defs, (u64)(uintptr_t)e, sym);
        result = sym->type != nullptr ? sym->type : tc->t_error;
        break;
    }

    case WC_EXPR_UNARY: {
        switch (e->unary.op) {
        case WC_UNOP_NEG: {
            WcSemType *ot = check_expr(fc, e->unary.operand, expected);
            if (ot->kind != WC_TY_ERROR && !wc_ty_is_numeric(ot)) {
                emit_err(fc, "W0206", e->span, "cannot negate non-numeric type `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, ot));
            }
            result = ot;
            break;
        }
        case WC_UNOP_NOT: {
            WcSemType *ot = check_expr(fc, e->unary.operand, tc->t_bool);
            if (ot->kind != WC_TY_ERROR && ot->kind != WC_TY_BOOL) {
                emit_err(fc, "W0206", e->span, "logical `!` requires `bool`, found `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, ot));
            }
            result = tc->t_bool;
            break;
        }
        case WC_UNOP_BITNOT: {
            WcSemType *ot = check_expr(fc, e->unary.operand, expected);
            if (ot->kind != WC_TY_ERROR && !wc_ty_is_int(ot)) {
                emit_err(fc, "W0206", e->span, "bitwise `~` requires integer type, found `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, ot));
            }
            result = ot;
            break;
        }
        case WC_UNOP_REF:
        case WC_UNOP_REF_MUT: {
            bool is_mut = (e->unary.op == WC_UNOP_REF_MUT);
            bool saved = fc->in_borrow_context;
            fc->in_borrow_context = true;
            WcSemType *inner = check_expr(fc, e->unary.operand, nullptr);
            fc->in_borrow_context = saved;

            i32 lid = root_local_of_place(fc, e->unary.operand);
            if (is_mut) {
                WcLocalVar *v = nullptr;
                if (!place_is_mutable(fc, e->unary.operand, &v)) {
                    WcDiag *d = emit_err(fc, "W0302", e->span,
                                         "cannot borrow `%.*s` as mutable because it is not "
                                         "declared `mut`",
                                         v ? (int)v->name.len : 5,
                                         v ? v->name.data : "value");
                    add_mut_fixit_if_local(fc, d, v);
                }
            }
            if (lid >= 0) {
                WcLocalVar *v = &fc->locals[lid];
                if (is_mut && (v->mut_borrowed || v->shared_borrows > 0)) {
                    WcDiag *d = emit_err(fc, "W0305", e->span,
                                         "cannot borrow `%.*s` as mutable because it is already "
                                         "borrowed",
                                         (int)v->name.len, v->name.data);
                    wc_diag_add_related(fc->ctx->diags, d, v->borrow_span,
                                        "existing borrow occurs here");
                } else if (!is_mut && v->mut_borrowed) {
                    WcDiag *d = emit_err(fc, "W0305", e->span,
                                         "cannot borrow `%.*s` as immutable because it is also "
                                         "borrowed as mutable",
                                         (int)v->name.len, v->name.data);
                    wc_diag_add_related(fc->ctx->diags, d, v->borrow_span,
                                        "mutable borrow occurs here");
                }
            }
            result = wc_ty_ref(tc, inner, is_mut);
            break;
        }
        case WC_UNOP_DEREF: {
            bool saved = fc->in_borrow_context;
            fc->in_borrow_context = true;
            WcSemType *ot = check_expr(fc, e->unary.operand, nullptr);
            fc->in_borrow_context = saved;
            if (ot->kind == WC_TY_REF) {
                result = ot->ref.inner;
            } else if (ot->kind == WC_TY_PTR) {
                if (fc->unsafe_depth == 0) {
                    emit_err(fc, "W0310", e->span,
                             "dereferencing raw pointer `%s` requires an `unsafe` block",
                             wc_ty_to_arena_cstr(&fc->ctx->arena, ot));
                }
                result = ot->ptr.inner;
            } else if (ot->kind != WC_TY_ERROR) {
                emit_err(fc, "W0206", e->span, "cannot dereference type `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, ot));
            }
            break;
        }
        }
        break;
    }

    case WC_EXPR_BINARY: {
        WcBinOp op = e->binary.op;

        // Assignments (`=`, `+=`, etc.)
        if (op >= WC_BINOP_ASSIGN && op <= WC_BINOP_SHR_ASSIGN) {
            bool is_plain_assign = (op == WC_BINOP_ASSIGN);
            i32 lid = (e->binary.lhs->kind == WC_EXPR_PATH && e->binary.lhs->path.segment_count == 1)
                          ? find_local(fc, e->binary.lhs->path.segments[0])
                          : -1;
            bool first_init = (is_plain_assign && lid >= 0 &&
                               fc->locals[lid].init_state == WC_LOCAL_UNINIT);

            WcSemType *lhs_ty = nullptr;
            if (first_init) {
                lhs_ty = fc->locals[lid].type;
                fc->locals[lid].used = true;
            } else {
                bool saved = fc->in_borrow_context;
                fc->in_borrow_context = true;
                lhs_ty = check_expr(fc, e->binary.lhs, nullptr);
                fc->in_borrow_context = saved;

                WcLocalVar *v = nullptr;
                if (!place_is_mutable(fc, e->binary.lhs, &v)) {
                    if (v != nullptr) {
                        WcDiag *d = emit_err(fc, "W0302", e->binary.lhs->span,
                                             "cannot assign to immutable variable `%.*s`",
                                             (int)v->name.len, v->name.data);
                        add_mut_fixit_if_local(fc, d, v);
                    } else {
                        emit_err(fc, "W0303", e->binary.lhs->span,
                                 "cannot assign through immutable reference or slice");
                    }
                }
                i32 root = root_local_of_place(fc, e->binary.lhs);
                if (root >= 0 && (fc->locals[root].shared_borrows > 0 || fc->locals[root].mut_borrowed)) {
                    WcDiag *d = emit_err(fc, "W0305", e->binary.lhs->span,
                                         "cannot assign to `%.*s` because it is borrowed",
                                         (int)fc->locals[root].name.len,
                                         fc->locals[root].name.data);
                    wc_diag_add_related(fc->ctx->diags, d, fc->locals[root].borrow_span,
                                        "borrow occurs here");
                }
            }

            WcSemType *rhs_ty = check_expr(fc, e->binary.rhs, lhs_ty);
            if (!wc_ty_can_assign(lhs_ty, rhs_ty)) {
                emit_err(fc, "W0206", e->span, "cannot assign `%s` to `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, rhs_ty),
                         wc_ty_to_arena_cstr(&fc->ctx->arena, lhs_ty));
            }
            if (is_plain_assign && lid >= 0) {
                fc->locals[lid].init_state = WC_LOCAL_INIT;
            }
            result = tc->t_void;
            break;
        }

        // Logical `&&`, `||`
        if (op == WC_BINOP_AND || op == WC_BINOP_OR) {
            WcSemType *lt = check_expr(fc, e->binary.lhs, tc->t_bool);
            WcSemType *rt = check_expr(fc, e->binary.rhs, tc->t_bool);
            if (lt->kind != WC_TY_ERROR && lt->kind != WC_TY_BOOL) {
                emit_err(fc, "W0205", e->binary.lhs->span,
                         "logical operator requires `bool`, found `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, lt));
            }
            if (rt->kind != WC_TY_ERROR && rt->kind != WC_TY_BOOL) {
                emit_err(fc, "W0205", e->binary.rhs->span,
                         "logical operator requires `bool`, found `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, rt));
            }
            result = tc->t_bool;
            break;
        }

        // Comparisons (`==`, `!=`, `<`, `<=`, `>`, `>=`)
        if (op >= WC_BINOP_EQ && op <= WC_BINOP_GTE) {
            bool saved = fc->in_borrow_context;
            fc->in_borrow_context = true;
            WcSemType *lt = check_expr(fc, e->binary.lhs, nullptr);
            WcSemType *rt = check_expr(fc, e->binary.rhs, lt);
            fc->in_borrow_context = saved;
            if (wc_ty_unify(tc, lt, rt) == nullptr) {
                emit_err(fc, "W0206", e->span, "cannot compare `%s` and `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, lt),
                         wc_ty_to_arena_cstr(&fc->ctx->arena, rt));
            }
            result = tc->t_bool;
            break;
        }

        // Ranges (`..`, `..=`)
        if (op == WC_BINOP_RANGE || op == WC_BINOP_RANGE_EQ) {
            WcSemType *lt = check_expr(fc, e->binary.lhs, nullptr);
            WcSemType *rt = check_expr(fc, e->binary.rhs, lt);
            WcSemType *elem = wc_ty_unify(tc, lt, rt);
            if (elem == nullptr || (!wc_ty_is_int(elem) && elem->kind != WC_TY_ERROR)) {
                emit_err(fc, "W0206", e->span, "range bounds must be matching integers");
                elem = tc->t_i64;
            }
            // Represent range as a slice-like iterable of its element type for `for` loops
            result = wc_ty_slice(tc, wc_ty_default_lit(tc, elem), false);
            break;
        }

        // Arithmetic, wrapping arithmetic (`+%`, `-%`, `*%`), shifts & bitwise
        WcSemType *lt = check_expr(fc, e->binary.lhs, expected);
        WcSemType *rt = check_expr(fc, e->binary.rhs, lt);
        WcSemType *unified = wc_ty_unify(tc, lt, rt);
        if (unified == nullptr) {
            emit_err(fc, "W0206", e->span, "mismatched operand types `%s` and `%s` for `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, lt),
                     wc_ty_to_arena_cstr(&fc->ctx->arena, rt), wc_binop_str(op));
            result = tc->t_error;
        } else if ((op == WC_BINOP_WRAP_ADD || op == WC_BINOP_WRAP_SUB || op == WC_BINOP_WRAP_MUL ||
                    op == WC_BINOP_SHL || op == WC_BINOP_SHR || op == WC_BINOP_BITAND ||
                    op == WC_BINOP_BITXOR || op == WC_BINOP_BITOR) &&
                   unified->kind != WC_TY_ERROR && !wc_ty_is_int(unified)) {
            emit_err(fc, "W0206", e->span, "operator `%s` requires integer operands, found `%s`",
                     wc_binop_str(op), wc_ty_to_arena_cstr(&fc->ctx->arena, unified));
            result = tc->t_error;
        } else if (unified->kind != WC_TY_ERROR && !wc_ty_is_numeric(unified)) {
            emit_err(fc, "W0206", e->span, "operator `%s` requires numeric operands, found `%s`",
                     wc_binop_str(op), wc_ty_to_arena_cstr(&fc->ctx->arena, unified));
            result = tc->t_error;
        } else {
            result = unified;
        }
        break;
    }

    case WC_EXPR_CALL:
        result = check_call(fc, e);
        break;

    case WC_EXPR_FIELD: {
        bool saved = fc->in_borrow_context;
        fc->in_borrow_context = true;
        WcSemType *obj_ty = check_expr(fc, e->field.object, nullptr);
        fc->in_borrow_context = saved;

        WcSemType *base = (obj_ty->kind == WC_TY_REF) ? obj_ty->ref.inner : obj_ty;
        WcStr fname = e->field.field;
        if (base->kind == WC_TY_ERROR) {
            result = tc->t_error;
            break;
        }
        if ((base->kind == WC_TY_STR || base->kind == WC_TY_SLICE || base->kind == WC_TY_ARRAY) &&
            wc_str_eq_cstr(fname, "len")) {
            result = tc->t_usize;
            break;
        }
        if (base->kind == WC_TY_STRUCT) {
            bool found = false;
            const WcSymbol *owner_sym =
                (base->strukt.def_id != WC_DEF_NONE && base->strukt.def_id < fc->ctx->def_count)
                    ? fc->ctx->defs[base->strukt.def_id]
                    : nullptr;
            for (usize i = 0; i < base->strukt.field_count; i++) {
                if (wc_str_eq(base->strukt.fields[i].name, fname)) {
                    if (owner_sym != nullptr && !owner_sym->is_builtin &&
                        owner_sym->module_id != fc->mod->id && !base->strukt.fields[i].is_pub) {
                        emit_err(fc, "W0210", e->span, "field `%.*s` of struct `%s` is private",
                                 (int)fname.len, fname.data,
                                 wc_ty_to_arena_cstr(&fc->ctx->arena, base));
                    }
                    result = base->strukt.fields[i].type;
                    found = true;
                    break;
                }
            }
            if (!found) {
                emit_err(fc, "W0209", e->span, "no field `%.*s` on struct `%s`", (int)fname.len,
                         fname.data, wc_ty_to_arena_cstr(&fc->ctx->arena, base));
            }
            break;
        }
        emit_err(fc, "W0209", e->span, "cannot access field `%.*s` on type `%s`", (int)fname.len,
                 fname.data, wc_ty_to_arena_cstr(&fc->ctx->arena, base));
        break;
    }

    case WC_EXPR_INDEX: {
        bool saved = fc->in_borrow_context;
        fc->in_borrow_context = true;
        WcSemType *obj_ty = check_expr(fc, e->index.object, nullptr);
        fc->in_borrow_context = saved;

        WcSemType *idx_ty = check_expr(fc, e->index.index, tc->t_usize);
        if (idx_ty->kind != WC_TY_ERROR && !wc_ty_is_int(idx_ty)) {
            emit_err(fc, "W0206", e->index.index->span, "index must be an integer, found `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, idx_ty));
        }

        WcSemType *base = (obj_ty->kind == WC_TY_REF) ? obj_ty->ref.inner : obj_ty;
        if (base->kind == WC_TY_SLICE) {
            result = base->slice.elem;
        } else if (base->kind == WC_TY_ARRAY) {
            result = base->array.elem;
        } else if (base->kind == WC_TY_STR) {
            result = tc->t_u8;
        } else if (base->kind == WC_TY_PTR) {
            if (fc->unsafe_depth == 0) {
                emit_err(fc, "W0310", e->span,
                         "indexing raw pointer `%s` requires an `unsafe` block",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, base));
            }
            result = base->ptr.inner;
        } else if (base->kind != WC_TY_ERROR) {
            emit_err(fc, "W0206", e->span, "cannot index into type `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, base));
        }
        break;
    }

    case WC_EXPR_TRY: {
        WcSemType *op_ty = check_expr(fc, e->try_expr.operand, nullptr);
        if (op_ty->kind == WC_TY_ERROR) {
            result = tc->t_error;
            break;
        }
        if (op_ty->kind != WC_TY_ERROR_UNION) {
            emit_err(fc, "W0307", e->span, "`?` operator requires an error union, found `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, op_ty));
            result = tc->t_error;
            break;
        }
        if (fc->ret_type == nullptr || fc->ret_type->kind != WC_TY_ERROR_UNION) {
            emit_err(fc, "W0307", e->span,
                     "`?` operator can only be used inside a function returning an error union");
        } else {
            WcSemType *fn_err = fc->ret_type->error_union.err_type;
            WcSemType *op_err = op_ty->error_union.err_type;
            bool compat = wc_ty_eq(fn_err, op_err) || wc_ty_eq(fn_err, tc->t_std_error);
            if (!compat) {
                emit_err(fc, "W0307", e->span,
                         "cannot propagate error `%s` into function returning error `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, op_err),
                         wc_ty_to_arena_cstr(&fc->ctx->arena, fn_err));
            }
        }
        result = op_ty->error_union.ok_type;
        break;
    }

    case WC_EXPR_CAST: {
        (void)check_expr(fc, e->cast.expr, nullptr);
        result = wc_sema_resolve_type(fc->ctx, fc->mod, e->cast.target, fc->tparams);
        break;
    }

    case WC_EXPR_CATCH: {
        WcSemType *lhs_ty = check_expr(fc, e->catch_expr.lhs, nullptr);
        WcSemType *ok_ty = tc->t_error;
        WcSemType *err_ty = tc->t_std_error;
        if (lhs_ty->kind == WC_TY_ERROR_UNION) {
            ok_ty = lhs_ty->error_union.ok_type;
            err_ty = lhs_ty->error_union.err_type;
        } else if (lhs_ty->kind != WC_TY_ERROR) {
            emit_err(fc, "W0307", e->catch_expr.lhs->span,
                     "`catch` requires an error union, found `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, lhs_ty));
        }

        push_scope(fc);
        if (e->catch_expr.err_binding.len > 0) {
            add_local(fc, e->catch_expr.err_binding, err_ty, false, false, WC_LOCAL_INIT, e->span,
                      (WcSpan){0, 0, 0});
        }
        WcSemType *fb_ty = check_expr(fc, e->catch_expr.fallback, ok_ty);
        pop_scope(fc);

        WcSemType *unified = wc_ty_unify(tc, ok_ty, fb_ty);
        if (unified == nullptr) {
            emit_err(fc, "W0206", e->catch_expr.fallback->span,
                     "`catch` fallback type `%s` does not match `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, fb_ty),
                     wc_ty_to_arena_cstr(&fc->ctx->arena, ok_ty));
            result = ok_ty;
        } else {
            result = unified;
        }
        break;
    }

    case WC_EXPR_STRUCT_LIT: {
        WcType tmp_ast = {.kind = WC_TYPE_PATH, .span = e->struct_lit.path.span, .path = e->struct_lit.path};
        WcSemType *sty = wc_sema_resolve_type(fc->ctx, fc->mod, &tmp_ast, fc->tparams);
        if (sty->kind == WC_TY_ERROR) {
            for (usize i = 0; i < e->struct_lit.field_count; i++) {
                if (e->struct_lit.fields[i].value != nullptr) {
                    check_expr(fc, e->struct_lit.fields[i].value, nullptr);
                }
            }
            result = tc->t_error;
            break;
        }
        if (sty->kind != WC_TY_STRUCT) {
            emit_err(fc, "W0206", e->span, "`%s` is not a struct",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, sty));
            result = tc->t_error;
            break;
        }

        const WcSymbol *owner_sym =
            (sty->strukt.def_id != WC_DEF_NONE && sty->strukt.def_id < fc->ctx->def_count)
                ? fc->ctx->defs[sty->strukt.def_id]
                : nullptr;
        bool is_foreign_struct =
            (owner_sym != nullptr && !owner_sym->is_builtin && owner_sym->module_id != fc->mod->id);

        usize fcount = sty->strukt.field_count;
        bool inited_stack[32];
        bool *inited = nullptr;
        if (fcount > 0) {
            if (fcount <= 32) {
                memset(inited_stack, 0, fcount * sizeof(bool));
                inited = inited_stack;
            } else {
                inited = (bool *)calloc(fcount, sizeof(bool));
                if (inited == nullptr) WC_PANIC("out of memory checking struct literal");
            }
        }
        for (usize i = 0; i < e->struct_lit.field_count; i++) {
            const WcStructLitField *lf = &e->struct_lit.fields[i];
            isize fidx = -1;
            for (usize j = 0; j < fcount; j++) {
                if (wc_str_eq(sty->strukt.fields[j].name, lf->name)) {
                    fidx = (isize)j;
                    break;
                }
            }
            if (fidx < 0) {
                emit_err(fc, "W0209", lf->span, "struct `%s` has no field named `%.*s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, sty), (int)lf->name.len,
                         lf->name.data);
                continue;
            }
            if (is_foreign_struct && !sty->strukt.fields[fidx].is_pub) {
                emit_err(fc, "W0210", lf->span, "field `%.*s` of struct `%s` is private",
                         (int)lf->name.len, lf->name.data,
                         wc_ty_to_arena_cstr(&fc->ctx->arena, sty));
            }
            inited[fidx] = true;
            WcSemType *ft = sty->strukt.fields[fidx].type;
            WcSemType *vt = nullptr;
            if (lf->value != nullptr) {
                vt = check_expr(fc, lf->value, ft);
            } else {
                // Shorthand `Point { x, y }`
                i32 lid = find_local(fc, lf->name);
                if (lid < 0) {
                    emit_err(fc, "W0200", lf->span, "unresolved identifier `%.*s`",
                             (int)lf->name.len, lf->name.data);
                    vt = tc->t_error;
                } else {
                    fc->locals[lid].used = true;
                    vt = fc->locals[lid].type;
                }
            }
            if (!wc_ty_can_assign(ft, vt)) {
                emit_err(fc, "W0206", lf->span,
                         "field `%.*s` expects `%s`, found `%s`", (int)lf->name.len, lf->name.data,
                         wc_ty_to_arena_cstr(&fc->ctx->arena, ft),
                         wc_ty_to_arena_cstr(&fc->ctx->arena, vt));
            }
        }
        for (usize j = 0; j < fcount; j++) {
            if (!inited[j]) {
                emit_err(fc, "W0211", e->span, "missing field `%.*s` in initializer of `%s`",
                         (int)sty->strukt.fields[j].name.len, sty->strukt.fields[j].name.data,
                         wc_ty_to_arena_cstr(&fc->ctx->arena, sty));
            }
        }
        if (inited != nullptr && inited != inited_stack) {
            free(inited);
        }
        result = sty;
        break;
    }

    case WC_EXPR_ARRAY_LIT: {
        WcSemType *elem_exp = nullptr;
        if (expected != nullptr && expected->kind == WC_TY_ARRAY) elem_exp = expected->array.elem;
        else if (expected != nullptr && expected->kind == WC_TY_SLICE) elem_exp = expected->slice.elem;

        WcSemType *elem_ty = elem_exp;
        for (usize i = 0; i < e->array_lit.elem_count; i++) {
            WcSemType *et = check_expr(fc, e->array_lit.elems[i], elem_ty);
            if (elem_ty == nullptr) {
                elem_ty = et;
            } else {
                WcSemType *u = wc_ty_unify(tc, elem_ty, et);
                if (u == nullptr) {
                    emit_err(fc, "W0206", e->array_lit.elems[i]->span,
                             "array element type `%s` does not match `%s`",
                             wc_ty_to_arena_cstr(&fc->ctx->arena, et),
                             wc_ty_to_arena_cstr(&fc->ctx->arena, elem_ty));
                } else {
                    elem_ty = u;
                }
            }
        }
        result = wc_ty_array(tc, elem_ty != nullptr ? wc_ty_default_lit(tc, elem_ty) : tc->t_error,
                             e->array_lit.elem_count);
        break;
    }

    case WC_EXPR_GROUP:
        result = check_expr(fc, e->group.inner, expected);
        break;

    case WC_EXPR_BLOCK:
        result = check_block(fc, &e->block, expected);
        break;

    case WC_EXPR_UNSAFE_BLOCK:
        fc->unsafe_depth++;
        result = check_block(fc, &e->block, expected);
        fc->unsafe_depth--;
        break;

    case WC_EXPR_IF: {
        WcSemType *ct = check_expr(fc, e->if_expr.cond, tc->t_bool);
        if (ct->kind != WC_TY_ERROR && ct->kind != WC_TY_BOOL) {
            emit_err(fc, "W0205", e->if_expr.cond->span,
                     "`if` condition must be `bool`, found `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, ct));
        }

        if (e->if_expr.else_branch == nullptr) {
            (void)check_block(fc, &e->if_expr.then_block, expected);
            result = tc->t_void;
            break;
        }

        // Snapshot move states across branches so moving in one branch doesn't poison the other!
        usize saved_n = fc->local_count;
        WcInitState snap_stack[64];
        WcInitState after_then_stack[64];
        WcInitState *snap = nullptr;
        WcInitState *after_then = nullptr;
        if (saved_n > 0) {
            if (saved_n <= 64) {
                snap = snap_stack;
                after_then = after_then_stack;
            } else {
                snap = (WcInitState *)malloc(saved_n * sizeof(WcInitState));
                after_then = (WcInitState *)malloc(saved_n * sizeof(WcInitState));
                if (snap == nullptr || after_then == nullptr) {
                    free(snap);
                    free(after_then);
                    WC_PANIC("out of memory snapshotting move state");
                }
            }
            for (usize i = 0; i < saved_n; i++) snap[i] = fc->locals[i].init_state;
        }

        WcSemType *then_ty = check_block(fc, &e->if_expr.then_block, expected);

        for (usize i = 0; i < saved_n; i++) {
            after_then[i] = fc->locals[i].init_state;
            fc->locals[i].init_state = snap[i];
        }
        WcSemType *else_ty = check_expr(fc, e->if_expr.else_branch, expected);
        for (usize i = 0; i < saved_n; i++) {
            if (after_then[i] == WC_LOCAL_MOVED || fc->locals[i].init_state == WC_LOCAL_MOVED) {
                fc->locals[i].init_state = WC_LOCAL_MOVED;
            }
        }
        if (snap != nullptr && snap != snap_stack) {
            free(snap);
            free(after_then);
        }
        WcSemType *u = wc_ty_unify(tc, then_ty, else_ty);
        result = u != nullptr ? u : tc->t_void;
        break;
    }

    case WC_EXPR_MATCH: {
        bool saved_borrow = fc->in_borrow_context;
        fc->in_borrow_context = true;
        WcSemType *scrut_ty = check_expr(fc, e->match_expr.scrutinee, nullptr);
        fc->in_borrow_context = saved_borrow;

        bool has_wildcard = false;
        bool covered_true = false, covered_false = false;
        bool covered_none = false, covered_some = false;
        bool covered_ok = false, covered_err = false;
        bool cov_stack[64];
        bool *covered_variants = nullptr;
        if (scrut_ty->kind == WC_TY_ENUM && scrut_ty->enm.variant_count > 0) {
            usize vc = scrut_ty->enm.variant_count;
            if (vc <= 64) {
                memset(cov_stack, 0, vc * sizeof(bool));
                covered_variants = cov_stack;
            } else {
                covered_variants = (bool *)calloc(vc, sizeof(bool));
                if (covered_variants == nullptr) {
                    WC_PANIC("out of memory checking enum match coverage");
                }
            }
        }

        usize saved_n = fc->local_count;
        WcInitState snap_stack[64];
        WcInitState merged_stack[64];
        WcInitState *snap = nullptr;
        WcInitState *merged = nullptr;
        if (saved_n > 0 && e->match_expr.arm_count > 0) {
            if (saved_n <= 64) {
                snap = snap_stack;
                merged = merged_stack;
            } else {
                snap = (WcInitState *)malloc(saved_n * sizeof(WcInitState));
                merged = (WcInitState *)malloc(saved_n * sizeof(WcInitState));
                if (snap == nullptr || merged == nullptr) {
                    if (covered_variants != nullptr && covered_variants != cov_stack) {
                        free(covered_variants);
                    }
                    free(snap);
                    free(merged);
                    WC_PANIC("out of memory snapshotting match move state");
                }
            }
            for (usize i = 0; i < saved_n; i++) {
                snap[i] = fc->locals[i].init_state;
                merged[i] = snap[i];
            }
        }

        WcSemType *arm_ty = nullptr;
        for (usize i = 0; i < e->match_expr.arm_count; i++) {
            const WcMatchArm *arm = &e->match_expr.arms[i];
            for (usize k = 0; k < saved_n; k++) fc->locals[k].init_state = snap[k];

            push_scope(fc);
            check_pattern_bind(fc, arm->pat, scrut_ty, true);
            if (arm->guard != nullptr) {
                WcSemType *gt = check_expr(fc, arm->guard, tc->t_bool);
                if (gt->kind != WC_TY_ERROR && gt->kind != WC_TY_BOOL) {
                    emit_err(fc, "W0205", arm->guard->span,
                             "`match` guard must be `bool`, found `%s`",
                             wc_ty_to_arena_cstr(&fc->ctx->arena, gt));
                }
            } else {
                mark_pat_coverage(arm->pat, scrut_ty, &has_wildcard, covered_variants,
                                  &covered_true, &covered_false, &covered_none, &covered_some,
                                  &covered_ok, &covered_err);
            }
            WcSemType *bt = check_expr(fc, arm->body, expected != nullptr ? expected : arm_ty);
            pop_scope(fc);

            for (usize k = 0; k < saved_n; k++) {
                if (fc->locals[k].init_state == WC_LOCAL_MOVED) merged[k] = WC_LOCAL_MOVED;
            }

            if (arm_ty == nullptr) {
                arm_ty = bt;
            } else {
                WcSemType *u = wc_ty_unify(tc, arm_ty, bt);
                if (u == nullptr) {
                    emit_err(fc, "W0206", arm->body->span,
                             "`match` arm type `%s` does not match previous arm type `%s`",
                             wc_ty_to_arena_cstr(&fc->ctx->arena, bt),
                             wc_ty_to_arena_cstr(&fc->ctx->arena, arm_ty));
                } else {
                    arm_ty = u;
                }
            }
        }
        if (merged != nullptr) {
            for (usize k = 0; k < saved_n; k++) fc->locals[k].init_state = merged[k];
        }
        if (snap != nullptr && snap != snap_stack) {
            free(snap);
            free(merged);
        }

        // Exhaustiveness check!
        if (!has_wildcard && scrut_ty->kind != WC_TY_ERROR) {
            if (scrut_ty->kind == WC_TY_ENUM) {
                WcBuf missing;
                wc_buf_init(&missing);
                usize miss_count = 0;
                for (usize v = 0; v < scrut_ty->enm.variant_count; v++) {
                    if (!covered_variants[v]) {
                        if (miss_count > 0) wc_buf_push_cstr(&missing, ", ");
                        wc_buf_push_str(&missing, scrut_ty->enm.variants[v].name);
                        miss_count++;
                    }
                }
                if (miss_count > 0) {
                    emit_err(fc, "W0214", e->span,
                             "non-exhaustive `match` on enum `%s`: missing variant(s): %s",
                             wc_ty_to_arena_cstr(&fc->ctx->arena, scrut_ty),
                             wc_buf_cstr(&missing));
                }
                wc_buf_free(&missing);
            } else if (scrut_ty->kind == WC_TY_BOOL) {
                if (!covered_true || !covered_false) {
                    emit_err(fc, "W0214", e->span,
                             "non-exhaustive `match` on `bool`: missing `%s`",
                             !covered_true ? "true" : "false");
                }
            } else if (scrut_ty->kind == WC_TY_OPTION) {
                bool some_cov = covered_some || (scrut_ty->option.inner != nullptr &&
                                                 scrut_ty->option.inner->kind == WC_TY_BOOL &&
                                                 covered_true && covered_false);
                if (!covered_none || !some_cov) {
                    emit_err(fc, "W0214", e->span,
                             "non-exhaustive `match` on option `%s`: missing `%s`",
                             wc_ty_to_arena_cstr(&fc->ctx->arena, scrut_ty),
                             !covered_none ? "none" : "value binding or `_`");
                }
            } else if (scrut_ty->kind == WC_TY_ERROR_UNION) {
                if (!covered_ok || !covered_err) {
                    emit_err(fc, "W0214", e->span,
                             "non-exhaustive `match` on error union: missing `%s`",
                             !covered_ok ? "ok(...)" : "err(...)");
                }
            } else {
                emit_err(fc, "W0214", e->span,
                         "non-exhaustive `match` on `%s`: add a wildcard `_ => ...` arm",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, scrut_ty));
            }
        }

        if (covered_variants != nullptr && covered_variants != cov_stack) {
            free(covered_variants);
        }
        result = arm_ty != nullptr ? arm_ty : tc->t_void;
        break;
    }

    case WC_EXPR_RETURN: {
        WcSemType *ret_expected = fc->ret_type;
        if (e->result_val.value != nullptr) {
            i32 esc = escaped_local_root(fc, e->result_val.value);
            if (esc >= 0) {
                emit_err(fc, "W0306", e->result_val.value->span,
                         "cannot return reference to local variable `%.*s`",
                         (int)fc->locals[esc].name.len, fc->locals[esc].name.data);
            }
            WcSemType *val_ty = check_expr(fc, e->result_val.value, ret_expected);
            if (ret_expected != nullptr && ret_expected->kind == WC_TY_ERROR_UNION) {
                if (!wc_ty_can_assign(ret_expected, val_ty) &&
                    !wc_ty_can_assign(ret_expected->error_union.ok_type, val_ty)) {
                    emit_err(fc, "W0206", e->span,
                             "return type mismatch: expected `%s`, found `%s`",
                             wc_ty_to_arena_cstr(&fc->ctx->arena, ret_expected),
                             wc_ty_to_arena_cstr(&fc->ctx->arena, val_ty));
                }
            } else if (ret_expected != nullptr && !wc_ty_can_assign(ret_expected, val_ty)) {
                emit_err(fc, "W0206", e->span, "return type mismatch: expected `%s`, found `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, ret_expected),
                         wc_ty_to_arena_cstr(&fc->ctx->arena, val_ty));
            }
        }
        result = tc->t_never;
        break;
    }

    case WC_EXPR_BREAK:
        if (fc->loop_depth == 0) {
            emit_err(fc, "W0212", e->span,
                     fc->defer_depth > 0 ? "cannot `break` out of a `defer`/`errdefer` body"
                                         : "`break` outside of a loop");
        }
        if (e->result_val.value != nullptr) {
            (void)check_expr(fc, e->result_val.value, nullptr);
        }
        result = tc->t_never;
        break;

    case WC_EXPR_CONTINUE:
        if (fc->loop_depth == 0) {
            emit_err(fc, "W0212", e->span,
                     fc->defer_depth > 0 ? "cannot `continue` out of a `defer`/`errdefer` body"
                                         : "`continue` outside of a loop");
        }
        result = tc->t_never;
        break;
    }

    wc_map_put(&fc->ctx->expr_types, (u64)(uintptr_t)e, result);
    return result;
}

static void check_stmt(WcFnChecker *fc, const WcStmt *s) {
    WcTypeCtx *tc = &fc->ctx->types;
    if (s == nullptr) return;

    switch (s->kind) {
    case WC_STMT_ERROR:
        return;

    case WC_STMT_VAR: {
        WcSemType *declared =
            s->var_decl.type != nullptr
                ? wc_sema_resolve_type(fc->ctx, fc->mod, s->var_decl.type, fc->tparams)
                : nullptr;
        WcSemType *init_ty = nullptr;
        i32 borrowed_local = -1;
        bool borrow_is_mut = false;
        WcSpan borrow_span = s->span;

        if (s->var_decl.init != nullptr) {
            init_ty = check_expr(fc, s->var_decl.init, declared);
            if (declared != nullptr && !wc_ty_can_assign(declared, init_ty)) {
                emit_err(fc, "W0206", s->var_decl.init->span,
                         "cannot initialize `%s` with `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, declared),
                         wc_ty_to_arena_cstr(&fc->ctx->arena, init_ty));
            }
            // Track lexical borrow if initializing a reference binding (`var r = &x` / `var m = &mut x`)
            if (s->var_decl.init->kind == WC_EXPR_UNARY &&
                (s->var_decl.init->unary.op == WC_UNOP_REF ||
                 s->var_decl.init->unary.op == WC_UNOP_REF_MUT)) {
                borrowed_local = root_local_of_place(fc, s->var_decl.init->unary.operand);
                borrow_is_mut = (s->var_decl.init->unary.op == WC_UNOP_REF_MUT);
                borrow_span = s->var_decl.init->span;
            }
        }

        WcSemType *final_ty = declared != nullptr ? declared : wc_ty_default_lit(tc, init_ty);
        if (final_ty == nullptr) {
            emit_err(fc, "W0201", s->span,
                     "variable `%.*s` requires a type annotation or initializer",
                     (int)s->var_decl.name.len, s->var_decl.name.data);
            final_ty = tc->t_error;
        }

        WcSpan var_kw = {.file_id = s->span.file_id, .start = s->span.start, .end = s->span.start + 3};
        i32 new_id = add_local(fc, s->var_decl.name, final_ty, s->var_decl.is_mut, false,
                               s->var_decl.init != nullptr ? WC_LOCAL_INIT : WC_LOCAL_UNINIT,
                               s->span, var_kw);
        if (borrowed_local >= 0) {
            fc->locals[new_id].borrowed_from = borrowed_local;
            fc->locals[new_id].borrow_is_mut = borrow_is_mut;
            if (borrow_is_mut) {
                fc->locals[borrowed_local].mut_borrowed = true;
            } else {
                fc->locals[borrowed_local].shared_borrows++;
            }
            fc->locals[borrowed_local].borrow_span = borrow_span;
        }
        return;
    }

    case WC_STMT_CONST: {
        WcSemType *declared =
            s->const_decl.type != nullptr
                ? wc_sema_resolve_type(fc->ctx, fc->mod, s->const_decl.type, fc->tparams)
                : nullptr;
        WcSemType *init_ty = check_expr(fc, s->const_decl.init, declared);
        if (declared != nullptr && !wc_ty_can_assign(declared, init_ty)) {
            emit_err(fc, "W0206", s->const_decl.init->span,
                     "const `%.*s` expects `%s`, found `%s`", (int)s->const_decl.name.len,
                     s->const_decl.name.data, wc_ty_to_arena_cstr(&fc->ctx->arena, declared),
                     wc_ty_to_arena_cstr(&fc->ctx->arena, init_ty));
        }
        WcSemType *final_ty = declared != nullptr ? declared : wc_ty_default_lit(tc, init_ty);
        add_local(fc, s->const_decl.name, final_ty, false, false, WC_LOCAL_INIT, s->span,
                  (WcSpan){0, 0, 0});
        return;
    }

    case WC_STMT_RETURN: {
        WcSemType *ret_expected = fc->ret_type;
        if (s->ret.value != nullptr) {
            i32 esc = escaped_local_root(fc, s->ret.value);
            if (esc >= 0) {
                emit_err(fc, "W0306", s->ret.value->span,
                         "cannot return reference to local variable `%.*s`",
                         (int)fc->locals[esc].name.len, fc->locals[esc].name.data);
            }
            WcSemType *val_ty = check_expr(fc, s->ret.value, ret_expected);
            if (ret_expected != nullptr && ret_expected->kind == WC_TY_ERROR_UNION) {
                if (!wc_ty_can_assign(ret_expected, val_ty) &&
                    !wc_ty_can_assign(ret_expected->error_union.ok_type, val_ty)) {
                    emit_err(fc, "W0206", s->span,
                             "return type mismatch: expected `%s`, found `%s`",
                             wc_ty_to_arena_cstr(&fc->ctx->arena, ret_expected),
                             wc_ty_to_arena_cstr(&fc->ctx->arena, val_ty));
                }
            } else if (ret_expected != nullptr && !wc_ty_can_assign(ret_expected, val_ty)) {
                emit_err(fc, "W0206", s->span, "return type mismatch: expected `%s`, found `%s`",
                         wc_ty_to_arena_cstr(&fc->ctx->arena, ret_expected),
                         wc_ty_to_arena_cstr(&fc->ctx->arena, val_ty));
            }
        } else if (ret_expected != nullptr && ret_expected->kind != WC_TY_VOID &&
                   ret_expected->kind != WC_TY_ERROR) {
            emit_err(fc, "W0206", s->span, "expected return value of type `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, ret_expected));
        }
        return;
    }

    case WC_STMT_DEFER:
    case WC_STMT_ERRDEFER: {
        if (s->kind == WC_STMT_ERRDEFER &&
            (fc->ret_type == nullptr || fc->ret_type->kind != WC_TY_ERROR_UNION)) {
            emit_err(fc, "W0309", s->span,
                     "`errdefer` is only valid inside a function returning an error union");
        }
        // Defer runs at scope exit, so snapshot move state before checking defer body
        usize saved_n = fc->local_count;
        WcInitState snap_stack[64];
        WcInitState *snap = nullptr;
        if (saved_n > 0) {
            snap = saved_n <= 64 ? snap_stack
                                 : (WcInitState *)malloc(saved_n * sizeof(WcInitState));
            if (snap == nullptr) WC_PANIC("out of memory snapshotting defer move state");
            for (usize i = 0; i < saved_n; i++) snap[i] = fc->locals[i].init_state;
        }

        // Prevent `break`/`continue` from escaping out of a `defer`/`errdefer` body
        // while still allowing loops nested inside the defer body to break/continue locally.
        u32 saved_loop_depth = fc->loop_depth;
        fc->loop_depth = 0;
        fc->defer_depth++;
        (void)check_expr(fc, s->defer_stmt.body, nullptr);
        fc->defer_depth--;
        fc->loop_depth = saved_loop_depth;

        if (snap != nullptr) {
            for (usize i = 0; i < saved_n; i++) fc->locals[i].init_state = snap[i];
            if (snap != snap_stack) free(snap);
        }
        return;
    }

    case WC_STMT_WHILE: {
        WcSemType *ct = check_expr(fc, s->while_stmt.cond, tc->t_bool);
        if (ct->kind != WC_TY_ERROR && ct->kind != WC_TY_BOOL) {
            emit_err(fc, "W0205", s->while_stmt.cond->span,
                     "`while` condition must be `bool`, found `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, ct));
        }
        fc->loop_depth++;
        (void)check_block(fc, &s->while_stmt.body, nullptr);
        fc->loop_depth--;
        return;
    }

    case WC_STMT_FOR: {
        bool saved_borrow = fc->in_borrow_context;
        fc->in_borrow_context = true;
        WcSemType *iter_ty = check_expr(fc, s->for_stmt.iter, nullptr);
        fc->in_borrow_context = saved_borrow;

        WcSemType *elem_ty = tc->t_error;
        if (iter_ty->kind == WC_TY_SLICE) elem_ty = iter_ty->slice.elem;
        else if (iter_ty->kind == WC_TY_ARRAY) elem_ty = iter_ty->array.elem;
        else if (iter_ty->kind == WC_TY_STR) elem_ty = tc->t_u8;
        else if (iter_ty->kind == WC_TY_STRUCT &&
                 iter_ty->strukt.def_id == fc->ctx->t_char_iter->strukt.def_id) {
            elem_ty = tc->t_char;
        } else if (iter_ty->kind == WC_TY_STRUCT &&
                   iter_ty->strukt.def_id == fc->ctx->t_line_iter->strukt.def_id) {
            elem_ty = tc->t_str;
        } else if (iter_ty->kind != WC_TY_ERROR) {
            emit_err(fc, "W0206", s->for_stmt.iter->span, "cannot iterate over type `%s`",
                     wc_ty_to_arena_cstr(&fc->ctx->arena, iter_ty));
        }

        push_scope(fc);
        check_pattern_bind(fc, s->for_stmt.pat, elem_ty, false);
        fc->loop_depth++;
        (void)check_block(fc, &s->for_stmt.body, nullptr);
        fc->loop_depth--;
        pop_scope(fc);
        return;
    }

    case WC_STMT_LOOP:
        fc->loop_depth++;
        (void)check_block(fc, &s->loop_stmt.body, nullptr);
        fc->loop_depth--;
        return;

    case WC_STMT_BREAK:
        if (fc->loop_depth == 0) {
            emit_err(fc, "W0212", s->span,
                     fc->defer_depth > 0 ? "cannot `break` out of a `defer`/`errdefer` body"
                                         : "`break` outside of a loop");
        }
        if (s->break_stmt.value != nullptr) {
            (void)check_expr(fc, s->break_stmt.value, nullptr);
        }
        return;

    case WC_STMT_CONTINUE:
        if (fc->loop_depth == 0) {
            emit_err(fc, "W0212", s->span,
                     fc->defer_depth > 0 ? "cannot `continue` out of a `defer`/`errdefer` body"
                                         : "`continue` outside of a loop");
        }
        return;

    case WC_STMT_EXPR: {
        WcSemType *et = check_expr(fc, s->expr_stmt.expr, nullptr);
        // Unhandled error union as a bare statement!
        if (et->kind == WC_TY_ERROR_UNION) {
            WcDiag *d = emit_err(fc, "W0308", s->span,
                                 "unhandled error union of type `%s`: handle with `?` or `catch`",
                                 wc_ty_to_arena_cstr(&fc->ctx->arena, et));
            if (fc->ret_type != nullptr && fc->ret_type->kind == WC_TY_ERROR_UNION) {
                wc_diag_add_fixit(fc->ctx->diags, d, "propagate error with `?`", "high",
                                  (WcDiagEdit){
                                      .file_id = s->span.file_id,
                                      .start = s->span.end,
                                      .end = s->span.end,
                                      .replacement = WC_STR_LIT("?"),
                                  });
            }
        }
        return;
    }
    }
}

static WcSemType *check_block(WcFnChecker *fc, const WcBlock *b, WcSemType *expected) {
    WcTypeCtx *tc = &fc->ctx->types;
    push_scope(fc);
    WcSemType *last_ty = tc->t_void;
    for (usize i = 0; i < b->stmt_count; i++) {
        bool is_last = (i + 1 == b->stmt_count);
        if (is_last && b->stmts[i]->kind == WC_STMT_EXPR && expected != nullptr &&
            expected->kind != WC_TY_VOID) {
            last_ty = check_expr(fc, b->stmts[i]->expr_stmt.expr, expected);
        } else {
            check_stmt(fc, b->stmts[i]);
            if (is_last && b->stmts[i]->kind == WC_STMT_EXPR) {
                WcSemType *et = wc_sema_get_expr_type(fc->ctx, b->stmts[i]->expr_stmt.expr);
                if (et != nullptr) last_ty = et;
            }
        }
    }
    pop_scope(fc);
    return last_ty;
}

static bool block_always_returns(const WcBlock *b);

static bool expr_always_returns(const WcExpr *e) {
    if (e == nullptr) return false;
    switch (e->kind) {
    case WC_EXPR_RETURN:
        return true;
    case WC_EXPR_GROUP:
        return expr_always_returns(e->group.inner);
    case WC_EXPR_BLOCK:
    case WC_EXPR_UNSAFE_BLOCK:
        return block_always_returns(&e->block);
    case WC_EXPR_IF:
        return e->if_expr.else_branch != nullptr &&
               block_always_returns(&e->if_expr.then_block) &&
               expr_always_returns(e->if_expr.else_branch);
    case WC_EXPR_MATCH:
        if (e->match_expr.arm_count == 0) return false;
        for (usize i = 0; i < e->match_expr.arm_count; i++) {
            if (!expr_always_returns(e->match_expr.arms[i].body)) return false;
        }
        return true;
    default:
        return false;
    }
}

static bool block_always_returns(const WcBlock *b) {
    for (usize i = 0; i < b->stmt_count; i++) {
        const WcStmt *s = b->stmts[i];
        if (s->kind == WC_STMT_RETURN) return true;
        if (s->kind == WC_STMT_EXPR && expr_always_returns(s->expr_stmt.expr)) return true;
    }
    return false;
}

void wc_sema_check_fn_body(WcSemaCtx *ctx, WcSemModule *mod, const WcItem *fn_item,
                           WcSemType *fn_type, WcSemType *self_type, WcTypeParamScope tparams,
                           WcStr sym_name) {
    bool valid_fn_ty = (fn_type != nullptr && fn_type->kind == WC_TY_FN);
    WcFnChecker fc = {
        .ctx = ctx,
        .mod = mod,
        .ret_type = valid_fn_ty ? fn_type->fn.ret_type : ctx->types.t_void,
        .self_type = self_type,
        .tparams = tparams,
        .sym_name = sym_name,
    };

    push_scope(&fc);
    for (usize i = 0; i < fn_item->fn_decl.param_count; i++) {
        const WcParam *p = &fn_item->fn_decl.params[i];
        WcSemType *pt = (valid_fn_ty && i < fn_type->fn.param_count) ? fn_type->fn.params[i]
                                                                     : ctx->types.t_error;
        bool pmut = p->is_mut || p->self_mut;
        add_local(&fc, p->name, pt, pmut, true, WC_LOCAL_INIT, p->span, (WcSpan){0, 0, 0});
    }

    (void)check_block(&fc, &fn_item->fn_decl.body, nullptr);
    pop_scope(&fc);

    if (fc.ret_type != nullptr && fc.ret_type->kind != WC_TY_VOID &&
        fc.ret_type->kind != WC_TY_NEVER && fc.ret_type->kind != WC_TY_ERROR &&
        !block_always_returns(&fn_item->fn_decl.body)) {
        emit_err(&fc, "W0216", fn_item->span,
                 "not all control paths in `%.*s` return a value of type `%s`",
                 (int)fn_item->fn_decl.name.len, fn_item->fn_decl.name.data,
                 wc_ty_to_arena_cstr(&ctx->arena, fc.ret_type));
    }

    free(fc.locals);
}

void wc_sema_check_test_body(WcSemaCtx *ctx, WcSemModule *mod, const WcItem *test_item) {
    WcFnChecker fc = {
        .ctx = ctx,
        .mod = mod,
        .ret_type = ctx->types.t_void,
        .sym_name = test_item->test_decl.name,
    };
    (void)check_block(&fc, &test_item->test_decl.body, nullptr);
    free(fc.locals);
}

WcSemType *wc_sema_check_const_expr(WcSemaCtx *ctx, WcSemModule *mod, const WcExpr *expr,
                                    WcSemType *expected) {
    WcFnChecker fc = {
        .ctx = ctx,
        .mod = mod,
        .ret_type = ctx->types.t_void,
    };
    WcSemType *ty = check_expr(&fc, expr, expected);
    free(fc.locals);
    return ty;
}
