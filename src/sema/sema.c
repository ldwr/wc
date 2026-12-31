#include "sema/sema_internal.h"
#include "core/vec.h"
#include "parse/parser.h"

static WcStr dirname_of(WcArena *arena, WcStr path) {
    usize last_sep = SIZE_MAX;
    for (usize i = 0; i < path.len; i++) {
        if (path.data[i] == '/' || path.data[i] == '\\') {
            last_sep = i;
        }
    }
    if (last_sep == SIZE_MAX) {
        return WC_STR_LIT(".");
    }
    return wc_arena_str_copy(arena, (WcStr){.data = path.data, .len = last_sep});
}

static WcStr module_name_from_path(WcArena *arena, WcStr path) {
    usize start = 0;
    for (usize i = 0; i < path.len; i++) {
        if (path.data[i] == '/' || path.data[i] == '\\') {
            start = i + 1;
        }
    }
    usize end = path.len;
    if (end >= start + 2 && path.data[end - 2] == '.' && path.data[end - 1] == 'w') {
        end -= 2;
    }
    return wc_arena_str_copy(arena, (WcStr){.data = path.data + start, .len = end - start});
}

void wc_sema_init(WcSemaCtx *ctx, WcSourceMgr *sources, WcDiagEngine *diags) {
    memset(ctx, 0, sizeof(*ctx));
    wc_arena_init(&ctx->arena, 128 * 1024);
    ctx->sources = sources;
    ctx->diags = diags;
    wc_type_ctx_init(&ctx->types, &ctx->arena);
    wc_map_init(&ctx->method_map);
    wc_map_init(&ctx->expr_types);
    wc_map_init(&ctx->expr_defs);
    wc_map_init(&ctx->expr_monos);

    // Reserve DefId 0 as WC_DEF_NONE
    ctx->def_cap = 64;
    ctx->defs = (WcSymbol **)calloc(ctx->def_cap, sizeof(WcSymbol *));
    ctx->def_count = 1;

    wc_sema_register_builtins(ctx);
}

void wc_sema_free(WcSemaCtx *ctx) {
    for (usize i = 0; i < ctx->module_count; i++) {
        free(ctx->modules[i]->symbols);
        wc_map_free(&ctx->modules[i]->symbol_map);
        free(ctx->modules[i]->imports);
    }
    free(ctx->modules);
    free(ctx->defs);
    free(ctx->methods);
    wc_map_free(&ctx->method_map);
    free(ctx->monos);
    wc_map_free(&ctx->expr_types);
    wc_map_free(&ctx->expr_defs);
    wc_map_free(&ctx->expr_monos);
    wc_arena_free(&ctx->arena);
    memset(ctx, 0, sizeof(*ctx));
}

WcSemModule *wc_sema_new_module(WcSemaCtx *ctx, WcStr name, WcStr dir_path, u32 file_id,
                                const WcModule *ast, bool is_builtin) {
    if (ctx->module_count >= ctx->module_cap) {
        usize nc = ctx->module_cap == 0 ? 16 : ctx->module_cap * 2;
        ctx->modules = (WcSemModule **)realloc(ctx->modules, nc * sizeof(WcSemModule *));
        ctx->module_cap = nc;
    }
    WcSemModule *mod = WC_ARENA_NEW(&ctx->arena, WcSemModule);
    mod->id = (u32)ctx->module_count;
    mod->name = wc_arena_str_copy(&ctx->arena, name);
    mod->dir_path = wc_arena_str_copy(&ctx->arena, dir_path);
    mod->file_id = file_id;
    mod->ast = ast;
    mod->is_builtin = is_builtin;
    mod->indexed = is_builtin;
    mod->checked = is_builtin;
    wc_map_init(&mod->symbol_map);
    ctx->modules[ctx->module_count++] = mod;
    return mod;
}

WcSymbol *wc_sema_add_symbol(WcSemaCtx *ctx, WcSemModule *mod, WcSymKind kind, WcStr name,
                             bool is_pub, bool is_builtin, WcSpan span, const WcItem *ast_item) {
    if (ctx->def_count >= ctx->def_cap) {
        usize nc = ctx->def_cap * 2;
        ctx->defs = (WcSymbol **)realloc(ctx->defs, nc * sizeof(WcSymbol *));
        ctx->def_cap = nc;
    }
    WcSymbol *sym = WC_ARENA_NEW(&ctx->arena, WcSymbol);
    sym->def_id = (WcDefId)ctx->def_count++;
    sym->kind = kind;
    sym->name = wc_arena_str_copy(&ctx->arena, name);

    WcBuf qbuf;
    wc_buf_init(&qbuf);
    wc_buf_push_str(&qbuf, mod->name);
    wc_buf_push_cstr(&qbuf, "::");
    wc_buf_push_str(&qbuf, name);
    sym->qualified_name = wc_arena_str_copy(&ctx->arena, wc_buf_as_str(&qbuf));
    wc_buf_free(&qbuf);

    sym->module_id = mod->id;
    sym->is_pub = is_pub;
    sym->is_builtin = is_builtin;
    sym->span = span;
    sym->ast_item = ast_item;
    ctx->defs[sym->def_id] = sym;

    if (mod->symbol_count >= mod->symbol_cap) {
        usize nc = mod->symbol_cap == 0 ? 16 : mod->symbol_cap * 2;
        mod->symbols = (WcSymbol **)realloc(mod->symbols, nc * sizeof(WcSymbol *));
        mod->symbol_cap = nc;
    }
    mod->symbols[mod->symbol_count++] = sym;
    wc_map_put(&mod->symbol_map, wc_str_hash(sym->name), sym);
    return sym;
}

static void add_import_binding(WcSemModule *mod, WcStr local_name, WcSymbol *sym) {
    if (mod->import_count >= mod->import_cap) {
        usize nc = mod->import_cap == 0 ? 8 : mod->import_cap * 2;
        mod->imports = (WcImportBinding *)realloc(mod->imports, nc * sizeof(WcImportBinding));
        mod->import_cap = nc;
    }
    mod->imports[mod->import_count++] = (WcImportBinding){.local_name = local_name, .sym = sym};
}

static inline u64 method_key(WcDefId target_def_id, WcStr name) {
    return ((u64)target_def_id * 1099511628211ULL) ^ wc_str_hash(name);
}

void wc_sema_add_method(WcSemaCtx *ctx, WcDefId target_def_id, WcSymbol *fn_sym, bool has_self,
                        bool self_is_ref, bool self_is_mut) {
    if (ctx->method_count >= ctx->method_cap) {
        usize nc = ctx->method_cap == 0 ? 32 : ctx->method_cap * 2;
        ctx->methods = (WcMethodEntry *)realloc(ctx->methods, nc * sizeof(WcMethodEntry));
        ctx->method_cap = nc;
    }
    usize idx = ctx->method_count++;
    ctx->methods[idx] = (WcMethodEntry){
        .target_def_id = target_def_id,
        .name = fn_sym->name,
        .sym = fn_sym,
        .has_self = has_self,
        .self_is_ref = self_is_ref,
        .self_is_mut = self_is_mut,
    };
    wc_map_put(&ctx->method_map, method_key(target_def_id, fn_sym->name),
               (void *)(uintptr_t)(idx + 1));
}

WcSymbol *wc_sema_find_in_module(const WcSemModule *mod, WcStr name) {
    if (mod == nullptr) return nullptr;
    void *hit = nullptr;
    if (wc_map_get(&mod->symbol_map, wc_str_hash(name), &hit)) {
        WcSymbol *sym = (WcSymbol *)hit;
        if (wc_str_eq(sym->name, name)) {
            return sym;
        }
    }
    // Fallback only on a 64-bit hash collision
    for (usize i = 0; i < mod->symbol_count; i++) {
        if (wc_str_eq(mod->symbols[i]->name, name)) {
            return mod->symbols[i];
        }
    }
    return nullptr;
}

WcSemModule *wc_sema_find_module(const WcSemaCtx *ctx, WcStr name) {
    for (usize i = 0; i < ctx->module_count; i++) {
        if (wc_str_eq(ctx->modules[i]->name, name)) {
            return ctx->modules[i];
        }
    }
    return nullptr;
}

WcMethodEntry *wc_sema_find_method(const WcSemaCtx *ctx, WcDefId target_def_id, WcStr name) {
    void *hit = nullptr;
    if (wc_map_get(&ctx->method_map, method_key(target_def_id, name), &hit)) {
        usize idx = (usize)(uintptr_t)hit - 1;
        if (idx < ctx->method_count && ctx->methods[idx].target_def_id == target_def_id &&
            wc_str_eq(ctx->methods[idx].name, name)) {
            return &ctx->methods[idx];
        }
    }
    for (usize i = 0; i < ctx->method_count; i++) {
        if (ctx->methods[i].target_def_id == target_def_id &&
            wc_str_eq(ctx->methods[i].name, name)) {
            return &ctx->methods[i];
        }
    }
    return nullptr;
}

static bool type_has_param(const WcSemType *t) {
    if (t == nullptr) return false;
    switch (t->kind) {
    case WC_TY_PARAM: return true;
    case WC_TY_REF: return type_has_param(t->ref.inner);
    case WC_TY_PTR: return type_has_param(t->ptr.inner);
    case WC_TY_SLICE: return type_has_param(t->slice.elem);
    case WC_TY_ARRAY: return type_has_param(t->array.elem);
    case WC_TY_OPTION: return type_has_param(t->option.inner);
    case WC_TY_ERROR_UNION:
        return type_has_param(t->error_union.ok_type) || type_has_param(t->error_union.err_type);
    case WC_TY_STRUCT:
        for (usize i = 0; i < t->strukt.type_arg_count; i++) {
            if (type_has_param(t->strukt.type_args[i])) return true;
        }
        return false;
    case WC_TY_ENUM:
        for (usize i = 0; i < t->enm.type_arg_count; i++) {
            if (type_has_param(t->enm.type_args[i])) return true;
        }
        return false;
    default:
        return false;
    }
}

usize wc_sema_record_mono(WcSemaCtx *ctx, WcDefId def_id, WcSemType **args, usize arg_count,
                          WcSemType *inst_type) {
    // Only record fully concrete instantiations (skip template-internal `Vec[T]`!)
    for (usize i = 0; i < arg_count; i++) {
        if (args[i] == nullptr || args[i]->kind == WC_TY_ERROR || type_has_param(args[i])) {
            return SIZE_MAX;
        }
    }
    for (usize i = 0; i < ctx->mono_count; i++) {
        WcMonoInstance *m = &ctx->monos[i];
        if (m->generic_def_id != def_id || m->type_arg_count != arg_count) {
            continue;
        }
        bool same = true;
        for (usize j = 0; j < arg_count; j++) {
            if (!wc_ty_eq(m->type_args[j], args[j])) {
                same = false;
                break;
            }
        }
        if (same) return i;
    }
    if (ctx->mono_count >= ctx->mono_cap) {
        usize nc = ctx->mono_cap == 0 ? 16 : ctx->mono_cap * 2;
        ctx->monos = (WcMonoInstance *)realloc(ctx->monos, nc * sizeof(WcMonoInstance));
        ctx->mono_cap = nc;
    }
    WcSemType **copied = nullptr;
    if (arg_count > 0) {
        copied = WC_ARENA_ARRAY(&ctx->arena, WcSemType *, arg_count);
        memcpy(copied, args, arg_count * sizeof(WcSemType *));
    }
    usize idx = ctx->mono_count++;
    ctx->monos[idx] = (WcMonoInstance){
        .generic_def_id = def_id,
        .type_args = copied,
        .type_arg_count = arg_count,
        .instantiated_type = inst_type,
    };
    return idx;
}

void wc_sema_check_visibility(WcSemaCtx *ctx, const WcSemModule *from_mod, const WcSymbol *sym,
                              WcSpan use_span) {
    if (sym == nullptr || sym->is_pub || sym->is_builtin || sym->module_id == from_mod->id) {
        return;
    }
    WcDiag *d = wc_diag_emit(ctx->diags, WC_DIAG_ERROR, "W0210", use_span,
                             "symbol `%.*s` is private to its module",
                             (int)sym->name.len, sym->name.data);
    wc_diag_add_related(ctx->diags, d, sym->span, "defined as private here");
    wc_diag_add_fixit(ctx->diags, d, "mark symbol as `pub`", "high",
                      (WcDiagEdit){
                          .file_id = sym->span.file_id,
                          .start = sym->span.start,
                          .end = sym->span.start,
                          .replacement = WC_STR_LIT("pub "),
                      });
}

// Forward declarations for recursive module loading/indexing
static void index_module(WcSemaCtx *ctx, WcSemModule *mod);

static WcSemModule *load_or_find_module(WcSemaCtx *ctx, const WcSemModule *from_mod,
                                        const WcStr *segments, usize seg_count) {
    WcBuf mod_name;
    wc_buf_init(&mod_name);
    for (usize i = 0; i < seg_count; i++) {
        if (i > 0) wc_buf_push_cstr(&mod_name, "::");
        wc_buf_push_str(&mod_name, segments[i]);
    }
    WcSemModule *existing = wc_sema_find_module(ctx, wc_buf_as_str(&mod_name));
    if (existing != nullptr) {
        wc_buf_free(&mod_name);
        return existing;
    }

    // Try loading `<from_mod->dir_path>/<seg0>/<seg1>.w`
    WcBuf rel_path;
    wc_buf_init(&rel_path);
    if (from_mod != nullptr && from_mod->dir_path.len > 0) {
        wc_buf_push_str(&rel_path, from_mod->dir_path);
        wc_buf_push_char(&rel_path, '/');
    }
    for (usize i = 0; i < seg_count; i++) {
        if (i > 0) wc_buf_push_char(&rel_path, '/');
        wc_buf_push_str(&rel_path, segments[i]);
    }
    wc_buf_push_cstr(&rel_path, ".w");

    u32 fid = 0;
    if (!wc_source_mgr_load(ctx->sources, wc_buf_cstr(&rel_path), &fid)) {
        wc_buf_free(&rel_path);
        wc_buf_free(&mod_name);
        return nullptr;
    }

    const WcSourceFile *sf = wc_source_mgr_get(ctx->sources, fid);
    WcModule *ast = wc_parse_file(&ctx->arena, sf, ctx->diags);
    WcStr dir = dirname_of(&ctx->arena, sf->path);
    WcSemModule *loaded = wc_sema_new_module(ctx, wc_buf_as_str(&mod_name), dir, fid, ast, false);
    wc_buf_free(&rel_path);
    wc_buf_free(&mod_name);

    index_module(ctx, loaded);
    return loaded;
}

static WcSymbol *make_module_symbol(WcSemaCtx *ctx, WcSemModule *owner_mod, WcSemModule *target) {
    WcSymbol *sym = WC_ARENA_NEW(&ctx->arena, WcSymbol);
    sym->def_id = WC_DEF_NONE;
    sym->kind = WC_SYM_MODULE;
    sym->name = target->name;
    sym->qualified_name = target->name;
    sym->module_id = owner_mod->id;
    sym->is_pub = true;
    sym->is_builtin = target->is_builtin;
    sym->target_mod = target;
    return sym;
}

static void resolve_imports(WcSemaCtx *ctx, WcSemModule *mod) {
    if (mod->ast == nullptr) return;
    for (usize i = 0; i < mod->ast->item_count; i++) {
        const WcItem *item = mod->ast->items[i];
        if (item->kind != WC_ITEM_IMPORT || item->import_decl.segment_count == 0) {
            continue;
        }
        const WcStr *segs = item->import_decl.segments;
        usize nseg = item->import_decl.segment_count;

        WcSemModule *target = load_or_find_module(ctx, mod, segs, nseg);
        if (target != nullptr) {
            if (item->import_decl.selective_count > 0) {
                for (usize j = 0; j < item->import_decl.selective_count; j++) {
                    WcStr sname = item->import_decl.selective[j];
                    WcSymbol *sym = wc_sema_find_in_module(target, sname);
                    if (sym == nullptr) {
                        wc_diag_emit(ctx->diags, WC_DIAG_ERROR, "W0202", item->span,
                                     "symbol `%.*s` not found in module `%.*s`", (int)sname.len,
                                     sname.data, (int)target->name.len, target->name.data);
                    } else {
                        wc_sema_check_visibility(ctx, mod, sym, item->span);
                        add_import_binding(mod, sname, sym);
                    }
                }
            } else {
                WcStr local = item->import_decl.alias.len > 0 ? item->import_decl.alias
                                                              : segs[nseg - 1];
                add_import_binding(mod, local, make_module_symbol(ctx, mod, target));
            }
            continue;
        }

        // Otherwise check if `a::b::Item` imports a single item `Item` from module `a::b`!
        if (nseg >= 2 && item->import_decl.selective_count == 0) {
            WcSemModule *parent = load_or_find_module(ctx, mod, segs, nseg - 1);
            if (parent != nullptr) {
                WcStr item_name = segs[nseg - 1];
                WcSymbol *sym = wc_sema_find_in_module(parent, item_name);
                if (sym != nullptr) {
                    wc_sema_check_visibility(ctx, mod, sym, item->span);
                    WcStr local = item->import_decl.alias.len > 0 ? item->import_decl.alias
                                                                  : item_name;
                    add_import_binding(mod, local, sym);
                    continue;
                }
            }
        }

        WcBuf path_buf;
        wc_buf_init(&path_buf);
        for (usize j = 0; j < nseg; j++) {
            if (j > 0) wc_buf_push_cstr(&path_buf, "::");
            wc_buf_push_str(&path_buf, segs[j]);
        }
        wc_diag_emit(ctx->diags, WC_DIAG_ERROR, "W0203", item->span,
                     "unresolved import `%s`", wc_buf_cstr(&path_buf));
        wc_buf_free(&path_buf);
    }
}

WcSymbol *wc_sema_lookup_name(WcSemaCtx *ctx, WcSemModule *mod, WcStr name, WcSpan use_span) {
    // 1. Local module symbols
    WcSymbol *local = wc_sema_find_in_module(mod, name);
    if (local != nullptr) return local;

    // 2. Module imports
    for (usize i = 0; i < mod->import_count; i++) {
        if (wc_str_eq(mod->imports[i].local_name, name)) {
            WcSymbol *sym = mod->imports[i].sym;
            if (sym->kind != WC_SYM_MODULE) {
                wc_sema_check_visibility(ctx, mod, sym, use_span);
            }
            return sym;
        }
    }

    // 3. Prelude (`std` root module: String, Error)
    WcSemModule *m_std = wc_sema_find_module(ctx, WC_STR_LIT("std"));
    if (m_std != nullptr) {
        WcSymbol *pre = wc_sema_find_in_module(m_std, name);
        if (pre != nullptr) return pre;
    }

    return nullptr;
}

WcSymbol *wc_sema_lookup_path(WcSemaCtx *ctx, WcSemModule *mod, const WcPath *path,
                              WcSemType **out_enum_ty, WcSemVariant **out_variant) {
    if (out_enum_ty != nullptr) *out_enum_ty = nullptr;
    if (out_variant != nullptr) *out_variant = nullptr;
    if (path->segment_count == 0) return nullptr;

    WcSymbol *sym = wc_sema_lookup_name(ctx, mod, path->segments[0], path->span);
    if (sym == nullptr) {
        // Also allow fully-qualified `std::...` paths if `std` was not explicitly imported
        if (path->segment_count >= 2) {
            WcSemModule *direct = load_or_find_module(ctx, mod, path->segments, path->segment_count - 1);
            if (direct != nullptr) {
                WcSymbol *found = wc_sema_find_in_module(direct, path->segments[path->segment_count - 1]);
                if (found != nullptr) {
                    wc_sema_check_visibility(ctx, mod, found, path->span);
                    return found;
                }
            }
        }
        return nullptr;
    }

    for (usize i = 1; i < path->segment_count; i++) {
        WcStr seg = path->segments[i];
        if (sym->kind == WC_SYM_MODULE && sym->target_mod != nullptr) {
            WcSymbol *next = wc_sema_find_in_module(sym->target_mod, seg);
            if (next == nullptr) return nullptr;
            wc_sema_check_visibility(ctx, mod, next, path->span);
            sym = next;
        } else if (sym->kind == WC_SYM_ENUM && sym->type != nullptr &&
                   sym->type->kind == WC_TY_ENUM && i + 1 == path->segment_count) {
            for (usize v = 0; v < sym->type->enm.variant_count; v++) {
                if (wc_str_eq(sym->type->enm.variants[v].name, seg)) {
                    if (out_enum_ty != nullptr) *out_enum_ty = sym->type;
                    if (out_variant != nullptr) *out_variant = &sym->type->enm.variants[v];
                    return sym;
                }
            }
            // Fall through: could be an associated method on the enum!
            WcMethodEntry *m = wc_sema_find_method(ctx, sym->def_id, seg);
            if (m != nullptr) {
                wc_sema_check_visibility(ctx, mod, m->sym, path->span);
                return m->sym;
            }
            return nullptr;
        } else if ((sym->kind == WC_SYM_STRUCT || sym->kind == WC_SYM_ENUM) &&
                   i + 1 == path->segment_count) {
            WcMethodEntry *m = wc_sema_find_method(ctx, sym->def_id, seg);
            if (m != nullptr) {
                wc_sema_check_visibility(ctx, mod, m->sym, path->span);
                return m->sym;
            }
            return nullptr;
        } else {
            return nullptr;
        }
    }

    return sym;
}

static WcSemType *resolve_primitive_name(WcTypeCtx *tc, WcStr name) {
    if (wc_str_eq_cstr(name, "void")) return tc->t_void;
    if (wc_str_eq_cstr(name, "never")) return tc->t_never;
    if (wc_str_eq_cstr(name, "bool")) return tc->t_bool;
    if (wc_str_eq_cstr(name, "char")) return tc->t_char;
    if (wc_str_eq_cstr(name, "str")) return tc->t_str;
    if (wc_str_eq_cstr(name, "i8")) return tc->t_i8;
    if (wc_str_eq_cstr(name, "i16")) return tc->t_i16;
    if (wc_str_eq_cstr(name, "i32")) return tc->t_i32;
    if (wc_str_eq_cstr(name, "i64")) return tc->t_i64;
    if (wc_str_eq_cstr(name, "isize")) return tc->t_isize;
    if (wc_str_eq_cstr(name, "u8")) return tc->t_u8;
    if (wc_str_eq_cstr(name, "u16")) return tc->t_u16;
    if (wc_str_eq_cstr(name, "u32")) return tc->t_u32;
    if (wc_str_eq_cstr(name, "u64")) return tc->t_u64;
    if (wc_str_eq_cstr(name, "usize")) return tc->t_usize;
    if (wc_str_eq_cstr(name, "f32")) return tc->t_f32;
    if (wc_str_eq_cstr(name, "f64")) return tc->t_f64;
    return nullptr;
}

WcSemType *wc_sema_resolve_type(WcSemaCtx *ctx, WcSemModule *mod, const WcType *ast_ty,
                                WcTypeParamScope tparams) {
    WcTypeCtx *tc = &ctx->types;
    if (ast_ty == nullptr) {
        return tc->t_void;
    }

    switch (ast_ty->kind) {
    case WC_TYPE_ERROR:
        return tc->t_error;

    case WC_TYPE_REF:
        return wc_ty_ref(tc, wc_sema_resolve_type(ctx, mod, ast_ty->ref.inner, tparams),
                         ast_ty->ref.is_mut);

    case WC_TYPE_PTR:
        return wc_ty_ptr(tc, wc_sema_resolve_type(ctx, mod, ast_ty->ptr.inner, tparams),
                         ast_ty->ptr.is_mut);

    case WC_TYPE_SLICE:
        return wc_ty_slice(tc, wc_sema_resolve_type(ctx, mod, ast_ty->slice.elem, tparams),
                           ast_ty->slice.is_mut);

    case WC_TYPE_ARRAY: {
        WcSemType *elem = wc_sema_resolve_type(ctx, mod, ast_ty->array.elem, tparams);
        u64 len = 0;
        if (ast_ty->array.len_expr != nullptr && ast_ty->array.len_expr->kind == WC_EXPR_INT) {
            len = strtoull(wc_arena_cstr_copy(&ctx->arena, ast_ty->array.len_expr->lit), nullptr, 0);
        }
        return wc_ty_array(tc, elem, len);
    }

    case WC_TYPE_OPTION:
        return wc_ty_option(tc, wc_sema_resolve_type(ctx, mod, ast_ty->option.inner, tparams));

    case WC_TYPE_ERROR_UNION: {
        WcSemType *ok_t = ast_ty->error_union.ok_type != nullptr
                              ? wc_sema_resolve_type(ctx, mod, ast_ty->error_union.ok_type, tparams)
                              : tc->t_void;
        WcSemType *err_t =
            ast_ty->error_union.err_type != nullptr
                ? wc_sema_resolve_type(ctx, mod, ast_ty->error_union.err_type, tparams)
                : tc->t_std_error;
        return wc_ty_error_union(tc, ok_t, err_t);
    }

    case WC_TYPE_FN: {
        WcSemType **params = nullptr;
        if (ast_ty->fn_type.param_count > 0) {
            params = WC_ARENA_ARRAY(&ctx->arena, WcSemType *, ast_ty->fn_type.param_count);
            for (usize i = 0; i < ast_ty->fn_type.param_count; i++) {
                params[i] = wc_sema_resolve_type(ctx, mod, ast_ty->fn_type.params[i], tparams);
            }
        }
        WcSemType *ret = ast_ty->fn_type.ret_type != nullptr
                             ? wc_sema_resolve_type(ctx, mod, ast_ty->fn_type.ret_type, tparams)
                             : tc->t_void;
        return wc_ty_fn(tc, params, ast_ty->fn_type.param_count, ret, false);
    }

    case WC_TYPE_PATH: {
        if (ast_ty->path.segment_count == 1) {
            WcStr name = ast_ty->path.segments[0];
            // Check generic type parameters in scope first
            for (usize i = 0; i < tparams.count; i++) {
                if (wc_str_eq(tparams.names[i], name)) {
                    return wc_ty_param(tc, name, (u32)i);
                }
            }
            // Check primitive types
            WcSemType *prim = resolve_primitive_name(tc, name);
            if (prim != nullptr) {
                return prim;
            }
        }

        WcSymbol *sym = wc_sema_lookup_path(ctx, mod, &ast_ty->path, nullptr, nullptr);
        if (sym == nullptr) {
            WcStr last = ast_ty->path.segment_count > 0
                             ? ast_ty->path.segments[ast_ty->path.segment_count - 1]
                             : WC_STR_EMPTY;
            wc_diag_emit(ctx->diags, WC_DIAG_ERROR, "W0201", ast_ty->span,
                         "unknown type `%.*s`", (int)last.len, last.data);
            return tc->t_error;
        }
        if (sym->kind != WC_SYM_STRUCT && sym->kind != WC_SYM_ENUM &&
            sym->kind != WC_SYM_TRAIT && sym->kind != WC_SYM_TYPE_ALIAS) {
            wc_diag_emit(ctx->diags, WC_DIAG_ERROR, "W0201", ast_ty->span,
                         "`%.*s` is not a type", (int)sym->name.len, sym->name.data);
            return tc->t_error;
        }

        WcSemType *base = sym->type != nullptr ? sym->type : tc->t_error;
        if (ast_ty->path.generic_arg_count > 0) {
            if (sym->generic_param_count != ast_ty->path.generic_arg_count) {
                wc_diag_emit(ctx->diags, WC_DIAG_ERROR, "W0215", ast_ty->span,
                             "type `%.*s` expects %zu generic argument(s), found %zu",
                             (int)sym->name.len, sym->name.data, sym->generic_param_count,
                             ast_ty->path.generic_arg_count);
                return tc->t_error;
            }
            WcSemType **gargs =
                WC_ARENA_ARRAY(&ctx->arena, WcSemType *, ast_ty->path.generic_arg_count);
            for (usize i = 0; i < ast_ty->path.generic_arg_count; i++) {
                gargs[i] = wc_sema_resolve_type(ctx, mod, ast_ty->path.generic_args[i], tparams);
            }
            WcSemType *inst = wc_ty_subst(tc, base, gargs, ast_ty->path.generic_arg_count);
            if (inst->kind == WC_TY_STRUCT) {
                inst->strukt.type_args = gargs;
                inst->strukt.type_arg_count = ast_ty->path.generic_arg_count;
            } else if (inst->kind == WC_TY_ENUM) {
                inst->enm.type_args = gargs;
                inst->enm.type_arg_count = ast_ty->path.generic_arg_count;
            }
            wc_sema_record_mono(ctx, sym->def_id, gargs, ast_ty->path.generic_arg_count, inst);
            return inst;
        }
        return base;
    }
    }
    return tc->t_error;
}

static WcSemType *resolve_fn_signature(WcSemaCtx *ctx, WcSemModule *mod, const WcItem *item,
                                       WcSemType *self_type, WcTypeParamScope tparams,
                                       bool *out_has_self, bool *out_self_ref,
                                       bool *out_self_mut) {
    WcTypeCtx *tc = &ctx->types;
    usize pcount = item->fn_decl.param_count;
    WcSemType **ptypes = pcount > 0 ? WC_ARENA_ARRAY(&ctx->arena, WcSemType *, pcount) : nullptr;

    if (out_has_self) *out_has_self = false;
    if (out_self_ref) *out_self_ref = false;
    if (out_self_mut) *out_self_mut = false;

    for (usize i = 0; i < pcount; i++) {
        const WcParam *p = &item->fn_decl.params[i];
        if (p->is_self) {
            if (out_has_self) *out_has_self = true;
            if (p->type != nullptr) {
                ptypes[i] = wc_sema_resolve_type(ctx, mod, p->type, tparams);
                if (ptypes[i]->kind == WC_TY_REF) {
                    if (out_self_ref) *out_self_ref = true;
                    if (out_self_mut) *out_self_mut = ptypes[i]->ref.is_mut;
                }
            } else if (self_type != nullptr) {
                if (p->self_ref) {
                    ptypes[i] = wc_ty_ref(tc, self_type, p->self_mut);
                    if (out_self_ref) *out_self_ref = true;
                    if (out_self_mut) *out_self_mut = p->self_mut;
                } else {
                    ptypes[i] = self_type;
                }
            } else {
                wc_diag_emit(ctx->diags, WC_DIAG_ERROR, "W0204", p->span,
                             "`self` parameter is only valid inside `impl` or `trait` methods");
                ptypes[i] = tc->t_error;
            }
        } else {
            ptypes[i] = wc_sema_resolve_type(ctx, mod, p->type, tparams);
        }
    }

    WcSemType *ret = item->fn_decl.ret_type != nullptr
                         ? wc_sema_resolve_type(ctx, mod, item->fn_decl.ret_type, tparams)
                         : tc->t_void;
    return wc_ty_fn(tc, ptypes, pcount, ret, item->fn_decl.extern_abi.len > 0);
}

static void index_module(WcSemaCtx *ctx, WcSemModule *mod) {
    if (mod->indexed || mod->ast == nullptr) return;
    mod->indexed = true;

    // Step 1: Resolve imports first so imported types/modules are visible in signatures.
    resolve_imports(ctx, mod);

    // Step 2: Register all top-level item names (order-independent!).
    for (usize i = 0; i < mod->ast->item_count; i++) {
        const WcItem *item = mod->ast->items[i];
        switch (item->kind) {
        case WC_ITEM_STRUCT: {
            WcSymbol *sym = wc_sema_add_symbol(ctx, mod, WC_SYM_STRUCT, item->struct_decl.name,
                                               item->is_pub, false, item->span, item);
            sym->generic_params = item->struct_decl.generic_params;
            sym->generic_param_count = item->struct_decl.generic_param_count;
            WcSemType *ty = WC_ARENA_NEW(&ctx->arena, WcSemType);
            ty->kind = WC_TY_STRUCT;
            ty->strukt.def_id = sym->def_id;
            ty->strukt.name = sym->name;
            ty->strukt.is_copy = true;
            if (sym->generic_param_count > 0) {
                ty->strukt.type_args =
                    WC_ARENA_ARRAY(&ctx->arena, WcSemType *, sym->generic_param_count);
                ty->strukt.type_arg_count = sym->generic_param_count;
                for (usize g = 0; g < sym->generic_param_count; g++) {
                    ty->strukt.type_args[g] =
                        wc_ty_param(&ctx->types, sym->generic_params[g], (u32)g);
                }
            }
            sym->type = ty;
            break;
        }
        case WC_ITEM_ENUM: {
            WcSymbol *sym = wc_sema_add_symbol(ctx, mod, WC_SYM_ENUM, item->enum_decl.name,
                                               item->is_pub, false, item->span, item);
            sym->generic_params = item->enum_decl.generic_params;
            sym->generic_param_count = item->enum_decl.generic_param_count;
            WcSemType *ty = WC_ARENA_NEW(&ctx->arena, WcSemType);
            ty->kind = WC_TY_ENUM;
            ty->enm.def_id = sym->def_id;
            ty->enm.name = sym->name;
            ty->enm.is_copy = true;
            sym->type = ty;
            break;
        }
        case WC_ITEM_TRAIT: {
            WcSymbol *sym = wc_sema_add_symbol(ctx, mod, WC_SYM_TRAIT, item->trait_decl.name,
                                               item->is_pub, false, item->span, item);
            sym->generic_params = item->trait_decl.generic_params;
            sym->generic_param_count = item->trait_decl.generic_param_count;
            WcSemType *ty = WC_ARENA_NEW(&ctx->arena, WcSemType);
            ty->kind = WC_TY_TRAIT;
            ty->trait.def_id = sym->def_id;
            ty->trait.name = sym->name;
            sym->type = ty;
            break;
        }
        case WC_ITEM_TYPE_ALIAS: {
            WcSymbol *sym = wc_sema_add_symbol(ctx, mod, WC_SYM_TYPE_ALIAS, item->type_alias.name,
                                               item->is_pub, false, item->span, item);
            sym->generic_params = item->type_alias.generic_params;
            sym->generic_param_count = item->type_alias.generic_param_count;
            break;
        }
        case WC_ITEM_FN: {
            WcSymbol *sym = wc_sema_add_symbol(ctx, mod, WC_SYM_FN, item->fn_decl.name, item->is_pub,
                                               false, item->span, item);
            sym->generic_params = item->fn_decl.generic_params;
            sym->generic_param_count = item->fn_decl.generic_param_count;
            break;
        }
        case WC_ITEM_CONST: {
            wc_sema_add_symbol(ctx, mod, WC_SYM_CONST, item->const_decl.name, item->is_pub, false,
                               item->span, item);
            break;
        }
        default:
            break;
        }
    }

    // Step 3: Resolve type aliases, struct fields, enum variants, function signatures & impls.
    for (usize i = 0; i < mod->symbol_count; i++) {
        WcSymbol *sym = mod->symbols[i];
        if (sym->ast_item == nullptr) continue;
        const WcItem *item = sym->ast_item;
        WcTypeParamScope tparams = {.names = sym->generic_params, .count = sym->generic_param_count};

        if (sym->kind == WC_SYM_TYPE_ALIAS) {
            sym->type = wc_sema_resolve_type(ctx, mod, item->type_alias.target, tparams);
        }
    }

    for (usize i = 0; i < mod->symbol_count; i++) {
        WcSymbol *sym = mod->symbols[i];
        if (sym->ast_item == nullptr) continue;
        const WcItem *item = sym->ast_item;
        WcTypeParamScope tparams = {.names = sym->generic_params, .count = sym->generic_param_count};

        if (sym->kind == WC_SYM_STRUCT) {
            usize fc = item->struct_decl.field_count;
            WcSemField *fields = fc > 0 ? WC_ARENA_ARRAY(&ctx->arena, WcSemField, fc) : nullptr;
            bool all_copy = true;
            for (usize f = 0; f < fc; f++) {
                WcSemType *ft =
                    wc_sema_resolve_type(ctx, mod, item->struct_decl.fields[f].type, tparams);
                fields[f] = (WcSemField){
                    .name = item->struct_decl.fields[f].name,
                    .type = ft,
                    .is_pub = item->struct_decl.fields[f].is_pub,
                };
                if (!wc_ty_is_copy(ft)) {
                    all_copy = false;
                }
            }
            sym->type->strukt.fields = fields;
            sym->type->strukt.field_count = fc;
            sym->type->strukt.is_copy = all_copy;
        } else if (sym->kind == WC_SYM_ENUM) {
            usize vc = item->enum_decl.variant_count;
            WcSemVariant *vars = vc > 0 ? WC_ARENA_ARRAY(&ctx->arena, WcSemVariant, vc) : nullptr;
            bool all_copy = true;
            for (usize v = 0; v < vc; v++) {
                const WcEnumVariant *av = &item->enum_decl.variants[v];
                vars[v].name = av->name;
                if (av->tuple_count > 0) {
                    vars[v].tuple_count = av->tuple_count;
                    vars[v].tuple_types =
                        WC_ARENA_ARRAY(&ctx->arena, WcSemType *, av->tuple_count);
                    for (usize k = 0; k < av->tuple_count; k++) {
                        vars[v].tuple_types[k] =
                            wc_sema_resolve_type(ctx, mod, av->tuple_types[k], tparams);
                        if (!wc_ty_is_copy(vars[v].tuple_types[k])) {
                            all_copy = false;
                        }
                    }
                }
                if (av->struct_field_count > 0) {
                    vars[v].struct_field_count = av->struct_field_count;
                    vars[v].struct_fields =
                        WC_ARENA_ARRAY(&ctx->arena, WcSemField, av->struct_field_count);
                    for (usize k = 0; k < av->struct_field_count; k++) {
                        WcSemType *ft = wc_sema_resolve_type(
                            ctx, mod, av->struct_fields[k].type, tparams);
                        vars[v].struct_fields[k] = (WcSemField){
                            .name = av->struct_fields[k].name,
                            .type = ft,
                            .is_pub = true,
                        };
                        if (!wc_ty_is_copy(ft)) {
                            all_copy = false;
                        }
                    }
                }
            }
            sym->type->enm.variants = vars;
            sym->type->enm.variant_count = vc;
            sym->type->enm.is_copy = all_copy;
        }
    }

    // Recompute copy-ness once more to handle structs containing other user structs defined later.
    for (usize pass = 0; pass < 2; pass++) {
        for (usize i = 0; i < mod->symbol_count; i++) {
            WcSymbol *sym = mod->symbols[i];
            if (sym->kind == WC_SYM_STRUCT && sym->type != nullptr) {
                bool all_copy = true;
                for (usize f = 0; f < sym->type->strukt.field_count; f++) {
                    if (!wc_ty_is_copy(sym->type->strukt.fields[f].type)) {
                        all_copy = false;
                        break;
                    }
                }
                sym->type->strukt.is_copy = all_copy;
            }
        }
    }

    // Resolve function & const signatures
    for (usize i = 0; i < mod->symbol_count; i++) {
        WcSymbol *sym = mod->symbols[i];
        if (sym->ast_item == nullptr) continue;
        const WcItem *item = sym->ast_item;
        WcTypeParamScope tparams = {.names = sym->generic_params, .count = sym->generic_param_count};

        if (sym->kind == WC_SYM_FN) {
            sym->type =
                resolve_fn_signature(ctx, mod, item, nullptr, tparams, nullptr, nullptr, nullptr);
        } else if (sym->kind == WC_SYM_CONST) {
            WcSemType *declared = item->const_decl.type != nullptr
                                      ? wc_sema_resolve_type(ctx, mod, item->const_decl.type, tparams)
                                      : nullptr;
            WcSemType *inferred =
                wc_sema_check_const_expr(ctx, mod, item->const_decl.init, declared);
            sym->type = declared != nullptr ? declared : wc_ty_default_lit(&ctx->types, inferred);
        }
    }

    // Index `impl` block methods onto their target types
    for (usize i = 0; i < mod->ast->item_count; i++) {
        const WcItem *item = mod->ast->items[i];
        if (item->kind != WC_ITEM_IMPL) continue;

        WcTypeParamScope tparams = {
            .names = item->impl_decl.generic_params,
            .count = item->impl_decl.generic_param_count,
        };
        WcSemType *target_ty =
            wc_sema_resolve_type(ctx, mod, item->impl_decl.target_type, tparams);
        WcDefId target_def = WC_DEF_NONE;
        if (target_ty->kind == WC_TY_STRUCT) target_def = target_ty->strukt.def_id;
        else if (target_ty->kind == WC_TY_ENUM) target_def = target_ty->enm.def_id;

        WcSemType *trait_ty = nullptr;
        if (item->impl_decl.trait_type != nullptr) {
            trait_ty = wc_sema_resolve_type(ctx, mod, item->impl_decl.trait_type, tparams);
        }

        for (usize j = 0; j < item->impl_decl.item_count; j++) {
            const WcItem *member = item->impl_decl.items[j];
            if (member->kind != WC_ITEM_FN) continue;

            WcSymbol *msym = WC_ARENA_NEW(&ctx->arena, WcSymbol);
            if (ctx->def_count >= ctx->def_cap) {
                usize nc = ctx->def_cap * 2;
                ctx->defs = (WcSymbol **)realloc(ctx->defs, nc * sizeof(WcSymbol *));
                ctx->def_cap = nc;
            }
            msym->def_id = (WcDefId)ctx->def_count++;
            msym->kind = WC_SYM_FN;
            msym->name = member->fn_decl.name;
            msym->module_id = mod->id;
            msym->is_pub = member->is_pub || item->impl_decl.trait_type != nullptr;
            msym->span = member->span;
            msym->ast_item = member;
            msym->generic_params = item->impl_decl.generic_params;
            msym->generic_param_count = item->impl_decl.generic_param_count;
            ctx->defs[msym->def_id] = msym;

            bool has_self = false, self_ref = false, self_mut = false;
            msym->type = resolve_fn_signature(ctx, mod, member, target_ty, tparams, &has_self,
                                              &self_ref, &self_mut);
            if (target_def != WC_DEF_NONE) {
                wc_sema_add_method(ctx, target_def, msym, has_self, self_ref, self_mut);
            }
        }

        // Validate trait impl conformance (all required trait methods present with matching arity)
        if (trait_ty != nullptr && trait_ty->kind == WC_TY_TRAIT &&
            trait_ty->trait.def_id != WC_DEF_NONE && target_def != WC_DEF_NONE) {
            const WcSymbol *tsym = ctx->defs[trait_ty->trait.def_id];
            if (tsym != nullptr && tsym->ast_item != nullptr &&
                tsym->ast_item->kind == WC_ITEM_TRAIT) {
                const WcItem *titem = tsym->ast_item;
                for (usize m = 0; m < titem->trait_decl.method_count; m++) {
                    const WcItem *req = titem->trait_decl.methods[m];
                    if (req->kind != WC_ITEM_FN) continue;
                    WcMethodEntry *impl_m =
                        wc_sema_find_method(ctx, target_def, req->fn_decl.name);
                    if (impl_m == nullptr) {
                        wc_diag_emit(ctx->diags, WC_DIAG_ERROR, "W0217", item->span,
                                     "missing method `%.*s` required by trait `%.*s`",
                                     (int)req->fn_decl.name.len, req->fn_decl.name.data,
                                     (int)tsym->name.len, tsym->name.data);
                    } else if (impl_m->sym->type != nullptr &&
                               impl_m->sym->type->fn.param_count != req->fn_decl.param_count) {
                        wc_diag_emit(ctx->diags, WC_DIAG_ERROR, "W0217", impl_m->sym->span,
                                     "method `%.*s` has %zu parameter(s), but trait `%.*s` "
                                     "requires %zu",
                                     (int)req->fn_decl.name.len, req->fn_decl.name.data,
                                     impl_m->sym->type->fn.param_count, (int)tsym->name.len,
                                     tsym->name.data, req->fn_decl.param_count);
                    }
                }
            }
        }
    }
}

WcSemModule *wc_sema_check_module(WcSemaCtx *ctx, const WcModule *ast_mod) {
    const WcSourceFile *sf = wc_source_mgr_get(ctx->sources, ast_mod->file_id);
    WcStr mod_name = sf != nullptr ? module_name_from_path(&ctx->arena, sf->path) : WC_STR_LIT("main");
    WcStr dir = sf != nullptr ? dirname_of(&ctx->arena, sf->path) : WC_STR_LIT(".");

    WcSemModule *mod = wc_sema_new_module(ctx, mod_name, dir, ast_mod->file_id, ast_mod, false);
    index_module(ctx, mod);

    if (mod->checked) return mod;
    mod->checked = true;

    // Check all top-level function bodies, impl method bodies, and test blocks.
    for (usize i = 0; i < mod->ast->item_count; i++) {
        const WcItem *item = mod->ast->items[i];
        if (item->kind == WC_ITEM_FN && item->fn_decl.has_body) {
            WcSymbol *sym = wc_sema_find_in_module(mod, item->fn_decl.name);
            if (sym != nullptr && sym->type != nullptr) {
                WcTypeParamScope tp = {
                    .names = sym->generic_params,
                    .count = sym->generic_param_count,
                };
                wc_sema_check_fn_body(ctx, mod, item, sym->type, nullptr, tp, sym->qualified_name);
            }
        } else if (item->kind == WC_ITEM_IMPL) {
            WcTypeParamScope tp = {
                .names = item->impl_decl.generic_params,
                .count = item->impl_decl.generic_param_count,
            };
            WcSemType *target_ty = wc_sema_resolve_type(ctx, mod, item->impl_decl.target_type, tp);
            WcDefId target_def = WC_DEF_NONE;
            if (target_ty->kind == WC_TY_STRUCT) target_def = target_ty->strukt.def_id;
            else if (target_ty->kind == WC_TY_ENUM) target_def = target_ty->enm.def_id;

            for (usize j = 0; j < item->impl_decl.item_count; j++) {
                const WcItem *member = item->impl_decl.items[j];
                if (member->kind != WC_ITEM_FN || !member->fn_decl.has_body) continue;
                WcMethodEntry *m = wc_sema_find_method(ctx, target_def, member->fn_decl.name);
                WcSemType *ftype =
                    m != nullptr ? m->sym->type : resolve_fn_signature(ctx, mod, member, target_ty, tp, nullptr, nullptr, nullptr);
                wc_sema_check_fn_body(ctx, mod, member, ftype, target_ty, tp, member->fn_decl.name);
            }
        } else if (item->kind == WC_ITEM_TEST) {
            wc_sema_check_test_body(ctx, mod, item);
        }
    }

    return mod;
}

WcSemType *wc_sema_get_expr_type(const WcSemaCtx *ctx, const WcExpr *expr) {
    void *val = nullptr;
    if (wc_map_get(&ctx->expr_types, (u64)(uintptr_t)expr, &val)) {
        return (WcSemType *)val;
    }
    return nullptr;
}

WcSymbol *wc_sema_get_expr_sym(const WcSemaCtx *ctx, const WcExpr *expr) {
    void *val = nullptr;
    if (wc_map_get(&ctx->expr_defs, (u64)(uintptr_t)expr, &val)) {
        return (WcSymbol *)val;
    }
    return nullptr;
}

const WcMonoInstance *wc_sema_get_expr_mono(const WcSemaCtx *ctx, const WcExpr *expr) {
    void *val = nullptr;
    if (wc_map_get(&ctx->expr_monos, (u64)(uintptr_t)expr, &val)) {
        usize idx = (usize)(uintptr_t)val - 1;
        if (idx < ctx->mono_count) {
            return &ctx->monos[idx];
        }
    }
    return nullptr;
}
