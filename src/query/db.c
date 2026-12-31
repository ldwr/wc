#include "query/db.h"
#include "core/fs.h"
#include "fmt/fmt.h"
#include "sema/sema_internal.h"

void wc_query_db_init(WcQueryDb *db) {
    memset(db, 0, sizeof(*db));
    wc_arena_init(&db->arena, 64 * 1024);
    wc_map_init(&db->name_to_idx);
}

void wc_query_db_free(WcQueryDb *db) {
    for (usize i = 0; i < db->item_count; i++) {
        free(db->items[i].deps);
        free(db->items[i].rdeps);
    }
    free(db->items);
    wc_map_free(&db->name_to_idx);
    wc_arena_free(&db->arena);
    memset(db, 0, sizeof(*db));
}

static void db_reserve_items(WcQueryDb *db, usize min_cap) {
    if (min_cap <= db->item_cap) return;
    usize nc = db->item_cap == 0 ? 32 : db->item_cap;
    while (nc < min_cap) nc *= 2;
    db->items = (WcItemRecord *)realloc(db->items, nc * sizeof(WcItemRecord));
    db->item_cap = nc;
}

static WcItemRecord *db_add_record(WcQueryDb *db, WcItemRecord rec) {
    if (db->item_count >= db->item_cap) {
        db_reserve_items(db, db->item_count + 1);
    }
    usize idx = db->item_count++;
    db->items[idx] = rec;
    wc_map_put(&db->name_to_idx, wc_str_hash(rec.qualified_name), (void *)(uintptr_t)(idx + 1));
    return &db->items[idx];
}

static const WcItemRecord *db_find_exact(const WcQueryDb *db, WcStr qname) {
    void *hit = nullptr;
    if (!wc_map_get(&db->name_to_idx, wc_str_hash(qname), &hit)) {
        return nullptr;
    }
    usize idx = (usize)(uintptr_t)hit - 1;
    if (idx < db->item_count && wc_str_eq(db->items[idx].qualified_name, qname)) {
        return &db->items[idx];
    }
    // Hash-collision fallback
    for (usize i = 0; i < db->item_count; i++) {
        if (wc_str_eq(db->items[i].qualified_name, qname)) {
            return &db->items[i];
        }
    }
    return nullptr;
}

static WcItemRecord *db_find_mut(WcQueryDb *db, WcStr qname) {
    void *hit = nullptr;
    if (!wc_map_get(&db->name_to_idx, wc_str_hash(qname), &hit)) {
        return nullptr;
    }
    usize idx = (usize)(uintptr_t)hit - 1;
    if (idx < db->item_count && wc_str_eq(db->items[idx].qualified_name, qname)) {
        return &db->items[idx];
    }
    for (usize i = 0; i < db->item_count; i++) {
        if (wc_str_eq(db->items[i].qualified_name, qname)) {
            return &db->items[i];
        }
    }
    return nullptr;
}

const WcItemRecord *wc_query_db_find(const WcQueryDb *db, WcStr query_name) {
    const WcItemRecord *exact = db_find_exact(db, query_name);
    if (exact != nullptr) {
        return exact;
    }
    // Fallback: match by short name
    for (usize i = 0; i < db->item_count; i++) {
        if (wc_str_eq(db->items[i].short_name, query_name)) {
            return &db->items[i];
        }
    }
    return nullptr;
}

static void add_unique_str(WcStr **arr, usize *count, usize *cap, WcStr val) {
    for (usize i = 0; i < *count; i++) {
        if (wc_str_eq((*arr)[i], val)) return;
    }
    if (*count >= *cap) {
        usize nc = *cap == 0 ? 8 : *cap * 2;
        *arr = (WcStr *)realloc(*arr, nc * sizeof(WcStr));
        *cap = nc;
    }
    (*arr)[(*count)++] = val;
}

static bool add_unique_str_set(WcStr **arr, usize *count, usize *cap, WcMap *seen_set, WcStr val) {
    u64 h = wc_str_hash(val);
    void *hit = nullptr;
    if (wc_map_get(seen_set, h, &hit)) {
        usize idx = (usize)(uintptr_t)hit - 1;
        if (idx < *count && wc_str_eq((*arr)[idx], val)) {
            return false;
        }
        for (usize i = 0; i < *count; i++) {
            if (wc_str_eq((*arr)[i], val)) return false;
        }
    }
    if (*count >= *cap) {
        usize nc = *cap == 0 ? 8 : *cap * 2;
        *arr = (WcStr *)realloc(*arr, nc * sizeof(WcStr));
        *cap = nc;
    }
    usize new_idx = (*count)++;
    (*arr)[new_idx] = val;
    if (hit == nullptr) {
        wc_map_put(seen_set, h, (void *)(uintptr_t)(new_idx + 1));
    }
    return true;
}

// --- Canonical Signature Formatting & AST Dependency Walking ---

static void format_ast_type(const WcType *t, WcBuf *out);

static void format_ast_path(const WcPath *p, WcBuf *out) {
    for (usize i = 0; i < p->segment_count; i++) {
        if (i > 0) wc_buf_push_cstr(out, "::");
        wc_buf_push_str(out, p->segments[i]);
    }
    if (p->generic_arg_count > 0) {
        wc_buf_push_char(out, '[');
        for (usize i = 0; i < p->generic_arg_count; i++) {
            if (i > 0) wc_buf_push_cstr(out, ", ");
            format_ast_type(p->generic_args[i], out);
        }
        wc_buf_push_char(out, ']');
    }
}

static void format_ast_type(const WcType *t, WcBuf *out) {
    if (t == nullptr) { wc_buf_push_cstr(out, "void"); return; }
    switch (t->kind) {
    case WC_TYPE_PATH: format_ast_path(&t->path, out); break;
    case WC_TYPE_REF:
        wc_buf_push_cstr(out, t->ref.is_mut ? "&mut " : "&");
        format_ast_type(t->ref.inner, out);
        break;
    case WC_TYPE_PTR:
        wc_buf_push_cstr(out, t->ptr.is_mut ? "*mut " : "*");
        format_ast_type(t->ptr.inner, out);
        break;
    case WC_TYPE_SLICE:
        wc_buf_push_cstr(out, t->slice.is_mut ? "[]mut " : "[]");
        format_ast_type(t->slice.elem, out);
        break;
    case WC_TYPE_ARRAY:
        wc_buf_push_cstr(out, "[N]");
        format_ast_type(t->array.elem, out);
        break;
    case WC_TYPE_OPTION:
        wc_buf_push_char(out, '?');
        format_ast_type(t->option.inner, out);
        break;
    case WC_TYPE_ERROR_UNION:
        if (t->error_union.ok_type) format_ast_type(t->error_union.ok_type, out);
        wc_buf_push_char(out, '!');
        if (t->error_union.err_type) format_ast_type(t->error_union.err_type, out);
        break;
    case WC_TYPE_FN:
        wc_buf_push_cstr(out, "fn(");
        for (usize i = 0; i < t->fn_type.param_count; i++) {
            if (i > 0) wc_buf_push_cstr(out, ", ");
            format_ast_type(t->fn_type.params[i], out);
        }
        wc_buf_push_char(out, ')');
        if (t->fn_type.ret_type) {
            wc_buf_push_cstr(out, " -> ");
            format_ast_type(t->fn_type.ret_type, out);
        }
        break;
    default:
        wc_buf_push_cstr(out, "<err>");
        break;
    }
}

static void build_item_signature(const WcItem *item, WcStr owner_prefix, WcBuf *out) {
    if (item->is_pub) wc_buf_push_cstr(out, "pub ");
    switch (item->kind) {
    case WC_ITEM_FN:
        if (item->fn_decl.extern_abi.len > 0) {
            wc_buf_printf(out, "extern \"%.*s\" ", (int)item->fn_decl.extern_abi.len,
                          item->fn_decl.extern_abi.data);
        }
        wc_buf_push_cstr(out, "fn ");
        if (owner_prefix.len > 0) {
            wc_buf_push_str(out, owner_prefix);
            wc_buf_push_cstr(out, "::");
        }
        wc_buf_push_str(out, item->fn_decl.name);
        if (item->fn_decl.generic_param_count > 0) {
            wc_buf_push_char(out, '[');
            for (usize i = 0; i < item->fn_decl.generic_param_count; i++) {
                if (i > 0) wc_buf_push_cstr(out, ", ");
                wc_buf_push_str(out, item->fn_decl.generic_params[i]);
            }
            wc_buf_push_char(out, ']');
        }
        wc_buf_push_char(out, '(');
        for (usize i = 0; i < item->fn_decl.param_count; i++) {
            if (i > 0) wc_buf_push_cstr(out, ", ");
            const WcParam *p = &item->fn_decl.params[i];
            if (p->is_self) {
                if (p->self_ref) wc_buf_push_cstr(out, p->self_mut ? "&mut self" : "&self");
                else if (p->type) { wc_buf_push_cstr(out, "self: "); format_ast_type(p->type, out); }
                else wc_buf_push_cstr(out, "self");
            } else {
                if (p->is_mut) wc_buf_push_cstr(out, "mut ");
                wc_buf_push_str(out, p->name);
                wc_buf_push_cstr(out, ": ");
                format_ast_type(p->type, out);
            }
        }
        wc_buf_push_char(out, ')');
        if (item->fn_decl.ret_type != nullptr) {
            wc_buf_push_cstr(out, " -> ");
            format_ast_type(item->fn_decl.ret_type, out);
        }
        break;
    case WC_ITEM_STRUCT:
        wc_buf_printf(out, "struct %.*s { ", (int)item->struct_decl.name.len,
                      item->struct_decl.name.data);
        for (usize i = 0; i < item->struct_decl.field_count; i++) {
            if (i > 0) wc_buf_push_cstr(out, ", ");
            if (item->struct_decl.fields[i].is_pub) wc_buf_push_cstr(out, "pub ");
            wc_buf_push_str(out, item->struct_decl.fields[i].name);
            wc_buf_push_cstr(out, ": ");
            format_ast_type(item->struct_decl.fields[i].type, out);
        }
        wc_buf_push_cstr(out, " }");
        break;
    case WC_ITEM_ENUM:
        wc_buf_printf(out, "enum %.*s { ", (int)item->enum_decl.name.len,
                      item->enum_decl.name.data);
        for (usize i = 0; i < item->enum_decl.variant_count; i++) {
            if (i > 0) wc_buf_push_cstr(out, ", ");
            const WcEnumVariant *v = &item->enum_decl.variants[i];
            wc_buf_push_str(out, v->name);
            if (v->tuple_count > 0) {
                wc_buf_push_char(out, '(');
                for (usize k = 0; k < v->tuple_count; k++) {
                    if (k > 0) wc_buf_push_cstr(out, ", ");
                    format_ast_type(v->tuple_types[k], out);
                }
                wc_buf_push_char(out, ')');
            }
        }
        wc_buf_push_cstr(out, " }");
        break;
    case WC_ITEM_TRAIT:
        wc_buf_printf(out, "trait %.*s { ", (int)item->trait_decl.name.len,
                      item->trait_decl.name.data);
        for (usize i = 0; i < item->trait_decl.method_count; i++) {
            if (i > 0) wc_buf_push_cstr(out, "; ");
            build_item_signature(item->trait_decl.methods[i], WC_STR_EMPTY, out);
        }
        wc_buf_push_cstr(out, " }");
        break;
    case WC_ITEM_TYPE_ALIAS:
        wc_buf_printf(out, "type %.*s = ", (int)item->type_alias.name.len,
                      item->type_alias.name.data);
        format_ast_type(item->type_alias.target, out);
        break;
    case WC_ITEM_CONST:
        wc_buf_printf(out, "const %.*s", (int)item->const_decl.name.len,
                      item->const_decl.name.data);
        if (item->const_decl.type) {
            wc_buf_push_cstr(out, ": ");
            format_ast_type(item->const_decl.type, out);
        }
        break;
    default:
        break;
    }
}

// Walk AST nodes to collect direct symbol dependencies & compute normalized body hash!
typedef struct DepWalker {
    WcQueryDb *db;
    const WcSemaCtx *sema;
    const WcSemModule *mod;
    WcItemRecord *rec;
    WcBlake3Hasher *body_hasher;
    WcMap *dep_set;
} DepWalker;

static void hash_str(WcBlake3Hasher *h, WcStr s) {
    u64 len = (u64)s.len;
    wc_blake3_update(h, &len, sizeof(len));
    if (s.len > 0) wc_blake3_update(h, s.data, s.len);
}

static void record_dep_sym(DepWalker *w, const WcSymbol *sym) {
    if (sym == nullptr || sym->is_builtin || sym->kind == WC_SYM_MODULE) return;
    if (sym->qualified_name.len == 0) return;
    if (wc_str_eq(sym->qualified_name, w->rec->qualified_name)) return; // ignore self-recursion

    u64 h = wc_str_hash(sym->qualified_name);
    void *hit = nullptr;
    if (wc_map_get(w->dep_set, h, &hit)) {
        usize idx = (usize)(uintptr_t)hit - 1;
        if (idx < w->rec->dep_count && wc_str_eq(w->rec->deps[idx], sym->qualified_name)) {
            return;
        }
        for (usize i = 0; i < w->rec->dep_count; i++) {
            if (wc_str_eq(w->rec->deps[i], sym->qualified_name)) return;
        }
    }

    WcStr qcopy = wc_arena_str_copy(&w->db->arena, sym->qualified_name);
    if (w->rec->dep_count >= w->rec->dep_cap) {
        usize nc = w->rec->dep_cap == 0 ? 8 : w->rec->dep_cap * 2;
        w->rec->deps = (WcStr *)realloc(w->rec->deps, nc * sizeof(WcStr));
        w->rec->dep_cap = nc;
    }
    usize new_idx = w->rec->dep_count++;
    w->rec->deps[new_idx] = qcopy;
    if (hit == nullptr) {
        wc_map_put(w->dep_set, h, (void *)(uintptr_t)(new_idx + 1));
    }
}

static void walk_type(DepWalker *w, const WcType *t);
static void walk_expr(DepWalker *w, const WcExpr *e);
static void walk_stmt(DepWalker *w, const WcStmt *s);
static void walk_block(DepWalker *w, const WcBlock *b);

static void walk_path_dep(DepWalker *w, const WcPath *p, bool resolve_path) {
    for (usize i = 0; i < p->segment_count; i++) {
        hash_str(w->body_hasher, p->segments[i]);
    }
    for (usize i = 0; i < p->generic_arg_count; i++) {
        walk_type(w, p->generic_args[i]);
    }
    if (resolve_path) {
        // Resolve path against sema (non-const cast safe: lookup is read-only when already indexed)
        WcSymbol *sym = wc_sema_lookup_path((WcSemaCtx *)w->sema, (WcSemModule *)w->mod, p, nullptr,
                                            nullptr);
        record_dep_sym(w, sym);
    }
}

static void walk_type(DepWalker *w, const WcType *t) {
    if (t == nullptr) return;
    u8 k = (u8)t->kind;
    wc_blake3_update(w->body_hasher, &k, 1);
    switch (t->kind) {
    case WC_TYPE_PATH: walk_path_dep(w, &t->path, true); break;
    case WC_TYPE_REF:
        wc_blake3_update(w->body_hasher, &t->ref.is_mut, 1);
        walk_type(w, t->ref.inner);
        break;
    case WC_TYPE_PTR:
        wc_blake3_update(w->body_hasher, &t->ptr.is_mut, 1);
        walk_type(w, t->ptr.inner);
        break;
    case WC_TYPE_SLICE:
        wc_blake3_update(w->body_hasher, &t->slice.is_mut, 1);
        walk_type(w, t->slice.elem);
        break;
    case WC_TYPE_ARRAY:
        walk_expr(w, t->array.len_expr);
        walk_type(w, t->array.elem);
        break;
    case WC_TYPE_OPTION: walk_type(w, t->option.inner); break;
    case WC_TYPE_ERROR_UNION:
        walk_type(w, t->error_union.ok_type);
        walk_type(w, t->error_union.err_type);
        break;
    case WC_TYPE_FN:
        for (usize i = 0; i < t->fn_type.param_count; i++) walk_type(w, t->fn_type.params[i]);
        walk_type(w, t->fn_type.ret_type);
        break;
    default: break;
    }
}

static void walk_pat(DepWalker *w, const WcPat *p) {
    if (p == nullptr) return;
    u8 k = (u8)p->kind;
    wc_blake3_update(w->body_hasher, &k, 1);
    switch (p->kind) {
    case WC_PAT_BINDING: hash_str(w->body_hasher, p->binding.name); break;
    case WC_PAT_LITERAL: walk_expr(w, p->literal.expr); break;
    case WC_PAT_PATH:
        walk_path_dep(w, &p->path.path, true);
        for (usize i = 0; i < p->path.arg_count; i++) walk_pat(w, p->path.args[i]);
        break;
    case WC_PAT_RANGE:
        walk_expr(w, p->range.start);
        walk_expr(w, p->range.end);
        break;
    case WC_PAT_OR:
        for (usize i = 0; i < p->or_pat.alt_count; i++) walk_pat(w, p->or_pat.alts[i]);
        break;
    default: break;
    }
}

static void walk_expr(DepWalker *w, const WcExpr *e) {
    if (e == nullptr) return;
    u8 k = (u8)e->kind;
    wc_blake3_update(w->body_hasher, &k, 1);

    // Also pull resolved symbol directly from sema side-table (catches method calls & functions!)
    const WcSymbol *resolved = wc_sema_get_expr_sym(w->sema, e);
    if (resolved != nullptr) {
        record_dep_sym(w, resolved);
    }

    switch (e->kind) {
    case WC_EXPR_INT:
    case WC_EXPR_FLOAT:
    case WC_EXPR_CHAR:
    case WC_EXPR_STRING:
    case WC_EXPR_RAW_STRING:
        hash_str(w->body_hasher, e->lit);
        break;
    case WC_EXPR_INTERP_STR:
        for (usize i = 0; i < e->interp.part_count; i++) hash_str(w->body_hasher, e->interp.parts[i]);
        for (usize i = 0; i < e->interp.expr_count; i++) walk_expr(w, e->interp.exprs[i]);
        break;
    case WC_EXPR_BOOL: wc_blake3_update(w->body_hasher, &e->bool_val, 1); break;
    case WC_EXPR_OK:
    case WC_EXPR_ERR:
    case WC_EXPR_RETURN:
    case WC_EXPR_BREAK:
        walk_expr(w, e->result_val.value);
        break;
    case WC_EXPR_PATH:
        walk_path_dep(w, &e->path, resolved == nullptr);
        break;
    case WC_EXPR_UNARY:
        wc_blake3_update(w->body_hasher, &e->unary.op, 1);
        walk_expr(w, e->unary.operand);
        break;
    case WC_EXPR_BINARY:
        wc_blake3_update(w->body_hasher, &e->binary.op, 1);
        walk_expr(w, e->binary.lhs);
        walk_expr(w, e->binary.rhs);
        break;
    case WC_EXPR_CALL:
        walk_expr(w, e->call.callee);
        for (usize i = 0; i < e->call.arg_count; i++) walk_expr(w, e->call.args[i]);
        break;
    case WC_EXPR_FIELD:
        walk_expr(w, e->field.object);
        hash_str(w->body_hasher, e->field.field);
        break;
    case WC_EXPR_INDEX:
        walk_expr(w, e->index.object);
        walk_expr(w, e->index.index);
        break;
    case WC_EXPR_TRY: walk_expr(w, e->try_expr.operand); break;
    case WC_EXPR_CAST:
        walk_expr(w, e->cast.expr);
        walk_type(w, e->cast.target);
        break;
    case WC_EXPR_CATCH:
        walk_expr(w, e->catch_expr.lhs);
        hash_str(w->body_hasher, e->catch_expr.err_binding);
        walk_expr(w, e->catch_expr.fallback);
        break;
    case WC_EXPR_STRUCT_LIT:
        walk_path_dep(w, &e->struct_lit.path, resolved == nullptr);
        for (usize i = 0; i < e->struct_lit.field_count; i++) {
            hash_str(w->body_hasher, e->struct_lit.fields[i].name);
            walk_expr(w, e->struct_lit.fields[i].value);
        }
        break;
    case WC_EXPR_ARRAY_LIT:
        for (usize i = 0; i < e->array_lit.elem_count; i++) walk_expr(w, e->array_lit.elems[i]);
        break;
    case WC_EXPR_GROUP: walk_expr(w, e->group.inner); break;
    case WC_EXPR_BLOCK:
    case WC_EXPR_UNSAFE_BLOCK:
        walk_block(w, &e->block);
        break;
    case WC_EXPR_IF:
        walk_expr(w, e->if_expr.cond);
        walk_block(w, &e->if_expr.then_block);
        walk_expr(w, e->if_expr.else_branch);
        break;
    case WC_EXPR_MATCH:
        walk_expr(w, e->match_expr.scrutinee);
        for (usize i = 0; i < e->match_expr.arm_count; i++) {
            walk_pat(w, e->match_expr.arms[i].pat);
            walk_expr(w, e->match_expr.arms[i].guard);
            walk_expr(w, e->match_expr.arms[i].body);
        }
        break;
    default: break;
    }
}

static void walk_stmt(DepWalker *w, const WcStmt *s) {
    if (s == nullptr) return;
    u8 k = (u8)s->kind;
    wc_blake3_update(w->body_hasher, &k, 1);
    switch (s->kind) {
    case WC_STMT_VAR:
        wc_blake3_update(w->body_hasher, &s->var_decl.is_mut, 1);
        hash_str(w->body_hasher, s->var_decl.name);
        walk_type(w, s->var_decl.type);
        walk_expr(w, s->var_decl.init);
        break;
    case WC_STMT_CONST:
        hash_str(w->body_hasher, s->const_decl.name);
        walk_type(w, s->const_decl.type);
        walk_expr(w, s->const_decl.init);
        break;
    case WC_STMT_RETURN: walk_expr(w, s->ret.value); break;
    case WC_STMT_DEFER:
    case WC_STMT_ERRDEFER:
        walk_expr(w, s->defer_stmt.body);
        break;
    case WC_STMT_WHILE:
        walk_expr(w, s->while_stmt.cond);
        walk_block(w, &s->while_stmt.body);
        break;
    case WC_STMT_FOR:
        walk_pat(w, s->for_stmt.pat);
        walk_expr(w, s->for_stmt.iter);
        walk_block(w, &s->for_stmt.body);
        break;
    case WC_STMT_LOOP: walk_block(w, &s->loop_stmt.body); break;
    case WC_STMT_BREAK: walk_expr(w, s->break_stmt.value); break;
    case WC_STMT_EXPR: walk_expr(w, s->expr_stmt.expr); break;
    default: break;
    }
}

static void walk_block(DepWalker *w, const WcBlock *b) {
    u64 n = (u64)b->stmt_count;
    wc_blake3_update(w->body_hasher, &n, sizeof(n));
    for (usize i = 0; i < b->stmt_count; i++) {
        walk_stmt(w, b->stmts[i]);
    }
}

static void index_single_item(WcQueryDb *db, const WcSemaCtx *sema, const WcSemModule *mod,
                              const WcItem *item, WcStr owner_prefix, const WcSymbol *sem_sym,
                              WcBuf *qbuf, WcBuf *sig_buf, WcMap *dep_set) {
    const WcSourceFile *sf = wc_source_mgr_get(sema->sources, mod->file_id);
    WcLoc loc = wc_source_file_loc(sf, item->span.start);

    WcStr short_name = WC_STR_EMPTY;
    WcStr kind_name = WC_STR_EMPTY;
    switch (item->kind) {
    case WC_ITEM_FN:
        short_name = item->fn_decl.name;
        kind_name = owner_prefix.len > 0 ? WC_STR_LIT("method") : WC_STR_LIT("fn");
        break;
    case WC_ITEM_STRUCT: short_name = item->struct_decl.name; kind_name = WC_STR_LIT("struct"); break;
    case WC_ITEM_ENUM: short_name = item->enum_decl.name; kind_name = WC_STR_LIT("enum"); break;
    case WC_ITEM_TRAIT: short_name = item->trait_decl.name; kind_name = WC_STR_LIT("trait"); break;
    case WC_ITEM_TYPE_ALIAS: short_name = item->type_alias.name; kind_name = WC_STR_LIT("type"); break;
    case WC_ITEM_CONST: short_name = item->const_decl.name; kind_name = WC_STR_LIT("const"); break;
    default: return;
    }

    wc_buf_clear(qbuf);
    wc_buf_push_str(qbuf, mod->name);
    wc_buf_push_cstr(qbuf, "::");
    if (owner_prefix.len > 0) {
        wc_buf_push_str(qbuf, owner_prefix);
        wc_buf_push_cstr(qbuf, "::");
    }
    wc_buf_push_str(qbuf, short_name);

    wc_buf_clear(sig_buf);
    build_item_signature(item, owner_prefix, sig_buf);

    WcHash256 sh = wc_blake3_hash(sig_buf->data, sig_buf->len);

    WcItemRecord rec = {
        .qualified_name = wc_arena_str_copy(&db->arena, wc_buf_as_str(qbuf)),
        .short_name = wc_arena_str_copy(&db->arena, short_name),
        .module_name = wc_arena_str_copy(&db->arena, mod->name),
        .kind_name = kind_name,
        .file_path = sf ? wc_arena_str_copy(&db->arena, sf->path) : WC_STR_EMPTY,
        .doc = wc_arena_str_copy(&db->arena, item->doc),
        .signature = wc_arena_str_copy(&db->arena, wc_buf_as_str(sig_buf)),
        .span = item->span,
        .line = loc.line,
        .col = loc.col,
        .is_pub = item->is_pub,
        .ast_item = item,
        .sem_sym = sem_sym,
        .file_id = mod->file_id,
    };
    wc_hash256_to_hex(sh, rec.sig_hash);

    WcItemRecord *stored = db_add_record(db, rec);

    // Hash body + collect forward dependencies
    WcBlake3Hasher bh;
    wc_blake3_init(&bh);
    wc_blake3_update(&bh, sh.bytes, WC_BLAKE3_OUT_LEN);

    wc_map_clear(dep_set);
    DepWalker walker = {
        .db = db,
        .sema = sema,
        .mod = mod,
        .rec = stored,
        .body_hasher = &bh,
        .dep_set = dep_set,
    };
    switch (item->kind) {
    case WC_ITEM_FN:
        for (usize p = 0; p < item->fn_decl.param_count; p++) {
            walk_type(&walker, item->fn_decl.params[p].type);
        }
        walk_type(&walker, item->fn_decl.ret_type);
        if (item->fn_decl.has_body) {
            walk_block(&walker, &item->fn_decl.body);
        }
        break;
    case WC_ITEM_STRUCT:
        for (usize f = 0; f < item->struct_decl.field_count; f++) {
            walk_type(&walker, item->struct_decl.fields[f].type);
        }
        break;
    case WC_ITEM_ENUM:
        for (usize v = 0; v < item->enum_decl.variant_count; v++) {
            for (usize k = 0; k < item->enum_decl.variants[v].tuple_count; k++) {
                walk_type(&walker, item->enum_decl.variants[v].tuple_types[k]);
            }
        }
        break;
    case WC_ITEM_TYPE_ALIAS:
        walk_type(&walker, item->type_alias.target);
        break;
    case WC_ITEM_CONST:
        walk_type(&walker, item->const_decl.type);
        walk_expr(&walker, item->const_decl.init);
        break;
    default:
        break;
    }

    WcHash256 bhash;
    wc_blake3_final(&bh, bhash.bytes);
    wc_hash256_to_hex(bhash, stored->body_hash);
}

void wc_query_db_build(WcQueryDb *db, const WcSemaCtx *sema) {
    // 0. Pre-size `db->items` based on total AST items across user modules to avoid realloc churn
    usize estimated_items = 0;
    for (usize mi = 0; mi < sema->module_count; mi++) {
        const WcSemModule *mod = sema->modules[mi];
        if (mod->is_builtin || mod->ast == nullptr) continue;
        for (usize i = 0; i < mod->ast->item_count; i++) {
            const WcItem *item = mod->ast->items[i];
            if (item->kind == WC_ITEM_IMPL) {
                for (usize j = 0; j < item->impl_decl.item_count; j++) {
                    if (item->impl_decl.items[j]->kind == WC_ITEM_FN) estimated_items++;
                }
            } else if (item->kind == WC_ITEM_FN || item->kind == WC_ITEM_STRUCT ||
                       item->kind == WC_ITEM_ENUM || item->kind == WC_ITEM_TRAIT ||
                       item->kind == WC_ITEM_TYPE_ALIAS || item->kind == WC_ITEM_CONST) {
                estimated_items++;
            }
        }
    }
    if (estimated_items > 0) {
        db_reserve_items(db, db->item_count + estimated_items);
    }

    WcBuf qbuf, sig_buf, owner_buf;
    wc_buf_init(&qbuf);
    wc_buf_init(&sig_buf);
    wc_buf_init(&owner_buf);
    WcMap dep_set;
    wc_map_init(&dep_set);

    // 1. Index every top-level definition and `impl` method across all user modules
    for (usize mi = 0; mi < sema->module_count; mi++) {
        const WcSemModule *mod = sema->modules[mi];
        if (mod->is_builtin || mod->ast == nullptr) continue;

        for (usize i = 0; i < mod->ast->item_count; i++) {
            const WcItem *item = mod->ast->items[i];
            if (item->kind == WC_ITEM_IMPL) {
                wc_buf_clear(&owner_buf);
                format_ast_type(item->impl_decl.target_type, &owner_buf);
                WcStr owner_str = wc_arena_str_copy(&db->arena, wc_buf_as_str(&owner_buf));

                for (usize j = 0; j < item->impl_decl.item_count; j++) {
                    const WcItem *member = item->impl_decl.items[j];
                    if (member->kind == WC_ITEM_FN) {
                        index_single_item(db, sema, mod, member, owner_str, nullptr, &qbuf,
                                          &sig_buf, &dep_set);
                    }
                }
            } else if (item->kind == WC_ITEM_FN || item->kind == WC_ITEM_STRUCT ||
                       item->kind == WC_ITEM_ENUM || item->kind == WC_ITEM_TRAIT ||
                       item->kind == WC_ITEM_TYPE_ALIAS || item->kind == WC_ITEM_CONST) {
                WcStr name = WC_STR_EMPTY;
                if (item->kind == WC_ITEM_FN) name = item->fn_decl.name;
                else if (item->kind == WC_ITEM_STRUCT) name = item->struct_decl.name;
                else if (item->kind == WC_ITEM_ENUM) name = item->enum_decl.name;
                else if (item->kind == WC_ITEM_TRAIT) name = item->trait_decl.name;
                else if (item->kind == WC_ITEM_TYPE_ALIAS) name = item->type_alias.name;
                else if (item->kind == WC_ITEM_CONST) name = item->const_decl.name;
                const WcSymbol *sym = wc_sema_find_in_module(mod, name);
                index_single_item(db, sema, mod, item, WC_STR_EMPTY, sym, &qbuf, &sig_buf,
                                  &dep_set);
            }
        }
    }

    wc_map_free(&dep_set);
    wc_buf_free(&owner_buf);
    wc_buf_free(&sig_buf);
    wc_buf_free(&qbuf);

    // 2. Build reverse dependency edges (`target.rdeps += caller`) in O(V + E)
    usize *last_caller =
        db->item_count > 0 ? (usize *)calloc(db->item_count, sizeof(usize)) : nullptr;
    for (usize i = 0; i < db->item_count; i++) {
        WcStr caller = db->items[i].qualified_name;
        bool unique_caller = (db_find_exact(db, caller) == &db->items[i]);
        for (usize d = 0; d < db->items[i].dep_count; d++) {
            WcItemRecord *target = db_find_mut(db, db->items[i].deps[d]);
            if (target == nullptr) continue;
            if (unique_caller && last_caller != nullptr) {
                usize tidx = (usize)(target - db->items);
                if (last_caller[tidx] == i + 1) continue;
                last_caller[tidx] = i + 1;
                if (target->rdep_count >= target->rdep_cap) {
                    usize nc = target->rdep_cap == 0 ? 8 : target->rdep_cap * 2;
                    target->rdeps = (WcStr *)realloc(target->rdeps, nc * sizeof(WcStr));
                    target->rdep_cap = nc;
                }
                target->rdeps[target->rdep_count++] = caller;
            } else {
                add_unique_str(&target->rdeps, &target->rdep_count, &target->rdep_cap, caller);
            }
        }
    }
    free(last_caller);
}

// --- Persistent `.wc-cache/index.json` Save & Load ---

bool wc_query_db_save_cache(const WcQueryDb *db, const char *cache_file_path) {
    WcBuf buf;
    wc_buf_init(&buf);
    wc_query_render_index_json(db, &buf);
    bool ok = wc_write_file(cache_file_path, buf.data, buf.len);
    wc_buf_free(&buf);
    return ok;
}

// Minimal JSON cursor parser dedicated to loading our own `.wc-cache/index.json` deterministically.
typedef struct JsonCur {
    const char *s;
    usize len;
    usize pos;
} JsonCur;

static void j_skip_ws(JsonCur *c) {
    while (c->pos < c->len && (c->s[c->pos] == ' ' || c->s[c->pos] == '\t' ||
                               c->s[c->pos] == '\n' || c->s[c->pos] == '\r')) {
        c->pos++;
    }
}

static bool j_eat(JsonCur *c, char ch) {
    j_skip_ws(c);
    if (c->pos < c->len && c->s[c->pos] == ch) {
        c->pos++;
        return true;
    }
    return false;
}

static bool j_parse_str_scratch(JsonCur *c, WcBuf *scratch, WcStr *out) {
    j_skip_ws(c);
    if (c->pos >= c->len || c->s[c->pos] != '"') return false;
    c->pos++;
    usize start = c->pos;
    // Fast path: scan unescaped prefix in one pass (avoids buffer copy for 99% of strings)
    while (c->pos < c->len && c->s[c->pos] != '"' && c->s[c->pos] != '\\') {
        c->pos++;
    }
    if (c->pos < c->len && c->s[c->pos] == '"') {
        *out = (WcStr){.data = c->s + start, .len = c->pos - start};
        c->pos++;
        return true;
    }

    wc_buf_clear(scratch);
    if (c->pos > start) {
        wc_buf_push_bytes(scratch, c->s + start, c->pos - start);
    }
    while (c->pos < c->len && c->s[c->pos] != '"') {
        if (c->s[c->pos] == '\\' && c->pos + 1 < c->len) {
            c->pos++;
            switch (c->s[c->pos]) {
            case 'n': wc_buf_push_char(scratch, '\n'); break;
            case 'r': wc_buf_push_char(scratch, '\r'); break;
            case 't': wc_buf_push_char(scratch, '\t'); break;
            case 'b': wc_buf_push_char(scratch, '\b'); break;
            case 'f': wc_buf_push_char(scratch, '\f'); break;
            case '"': wc_buf_push_char(scratch, '"'); break;
            case '\\': wc_buf_push_char(scratch, '\\'); break;
            case '/': wc_buf_push_char(scratch, '/'); break;
            default: wc_buf_push_char(scratch, c->s[c->pos]); break;
            }
            c->pos++;
        } else {
            usize chunk = c->pos;
            while (c->pos < c->len && c->s[c->pos] != '"' && c->s[c->pos] != '\\') {
                c->pos++;
            }
            wc_buf_push_bytes(scratch, c->s + chunk, c->pos - chunk);
        }
    }
    if (c->pos < c->len && c->s[c->pos] == '"') c->pos++;
    *out = wc_buf_as_str(scratch);
    return true;
}

static bool j_parse_str_arena(JsonCur *c, WcBuf *scratch, WcArena *arena, WcStr *out) {
    WcStr tmp;
    if (!j_parse_str_scratch(c, scratch, &tmp)) return false;
    *out = wc_arena_str_copy(arena, tmp);
    return true;
}

static bool j_parse_u32(JsonCur *c, u32 *out) {
    j_skip_ws(c);
    if (c->pos >= c->len || c->s[c->pos] < '0' || c->s[c->pos] > '9') return false;
    u64 v = 0;
    while (c->pos < c->len && c->s[c->pos] >= '0' && c->s[c->pos] <= '9') {
        v = v * 10 + (u64)(c->s[c->pos++] - '0');
    }
    *out = (u32)v;
    return true;
}

static bool j_parse_bool(JsonCur *c, bool *out) {
    j_skip_ws(c);
    if (c->pos + 4 <= c->len && memcmp(c->s + c->pos, "true", 4) == 0) {
        c->pos += 4;
        *out = true;
        return true;
    }
    if (c->pos + 5 <= c->len && memcmp(c->s + c->pos, "false", 5) == 0) {
        c->pos += 5;
        *out = false;
        return true;
    }
    return false;
}

static void j_skip_val(JsonCur *c) {
    j_skip_ws(c);
    if (c->pos >= c->len) return;
    char ch = c->s[c->pos];
    if (ch == '"') {
        c->pos++;
        while (c->pos < c->len && c->s[c->pos] != '"') {
            if (c->s[c->pos] == '\\') c->pos++;
            if (c->pos < c->len) c->pos++;
        }
        if (c->pos < c->len) c->pos++;
    } else if (ch == '{' || ch == '[') {
        char close = (ch == '{') ? '}' : ']';
        int depth = 1;
        c->pos++;
        while (c->pos < c->len && depth > 0) {
            if (c->s[c->pos] == '"') {
                j_skip_val(c);
            } else if (c->s[c->pos] == ch) {
                depth++;
                c->pos++;
            } else if (c->s[c->pos] == close) {
                depth--;
                c->pos++;
            } else {
                c->pos++;
            }
        }
    } else {
        while (c->pos < c->len && c->s[c->pos] != ',' && c->s[c->pos] != '}' &&
               c->s[c->pos] != ']' && c->s[c->pos] != ' ' && c->s[c->pos] != '\n') {
            c->pos++;
        }
    }
}

bool wc_query_db_load_cache(WcQueryDb *db, const char *cache_file_path) {
    char *raw = nullptr;
    usize len = 0;
    if (!wc_read_file(cache_file_path, &raw, &len)) {
        return false;
    }

    JsonCur c = {.s = raw, .len = len, .pos = 0};
    if (!j_eat(&c, '{')) { free(raw); return false; }

    WcBuf scratch;
    wc_buf_init(&scratch);
    WcMap list_set;
    wc_map_init(&list_set);

    while (c.pos < c.len && !j_eat(&c, '}')) {
        WcStr key;
        if (!j_parse_str_scratch(&c, &scratch, &key) || !j_eat(&c, ':')) break;
        if (wc_str_eq_cstr(key, "item_count")) {
            u32 expected_count = 0;
            if (j_parse_u32(&c, &expected_count) && expected_count > 0) {
                db_reserve_items(db, db->item_count + (usize)expected_count);
            }
        } else if (wc_str_eq_cstr(key, "items") && j_eat(&c, '[')) {
            while (c.pos < c.len && !j_eat(&c, ']')) {
                if (!j_eat(&c, '{')) break;
                WcItemRecord rec = {0};
                while (c.pos < c.len && !j_eat(&c, '}')) {
                    WcStr fk;
                    if (!j_parse_str_scratch(&c, &scratch, &fk) || !j_eat(&c, ':')) break;
                    if (wc_str_eq_cstr(fk, "id")) {
                        j_parse_str_arena(&c, &scratch, &db->arena, &rec.qualified_name);
                    } else if (wc_str_eq_cstr(fk, "name")) {
                        j_parse_str_arena(&c, &scratch, &db->arena, &rec.short_name);
                    } else if (wc_str_eq_cstr(fk, "module")) {
                        j_parse_str_arena(&c, &scratch, &db->arena, &rec.module_name);
                    } else if (wc_str_eq_cstr(fk, "kind")) {
                        j_parse_str_arena(&c, &scratch, &db->arena, &rec.kind_name);
                    } else if (wc_str_eq_cstr(fk, "file")) {
                        j_parse_str_arena(&c, &scratch, &db->arena, &rec.file_path);
                    } else if (wc_str_eq_cstr(fk, "doc")) {
                        j_parse_str_arena(&c, &scratch, &db->arena, &rec.doc);
                    } else if (wc_str_eq_cstr(fk, "signature")) {
                        j_parse_str_arena(&c, &scratch, &db->arena, &rec.signature);
                    } else if (wc_str_eq_cstr(fk, "pub")) {
                        if (!j_parse_bool(&c, &rec.is_pub)) j_skip_val(&c);
                    } else if (wc_str_eq_cstr(fk, "sig_hash")) {
                        WcStr h;
                        if (j_parse_str_scratch(&c, &scratch, &h) && h.len <= 64) {
                            memcpy(rec.sig_hash, h.data, h.len);
                            rec.sig_hash[h.len] = '\0';
                        }
                    } else if (wc_str_eq_cstr(fk, "body_hash")) {
                        WcStr h;
                        if (j_parse_str_scratch(&c, &scratch, &h) && h.len <= 64) {
                            memcpy(rec.body_hash, h.data, h.len);
                            rec.body_hash[h.len] = '\0';
                        }
                    } else if (wc_str_eq_cstr(fk, "line")) {
                        j_parse_u32(&c, &rec.line);
                    } else if (wc_str_eq_cstr(fk, "col")) {
                        j_parse_u32(&c, &rec.col);
                    } else if (wc_str_eq_cstr(fk, "span") && j_eat(&c, '{')) {
                        while (c.pos < c.len && !j_eat(&c, '}')) {
                            WcStr sk;
                            if (!j_parse_str_scratch(&c, &scratch, &sk) || !j_eat(&c, ':')) break;
                            if (wc_str_eq_cstr(sk, "start")) j_parse_u32(&c, &rec.span.start);
                            else if (wc_str_eq_cstr(sk, "end")) j_parse_u32(&c, &rec.span.end);
                            else j_skip_val(&c);
                            j_eat(&c, ',');
                        }
                    } else if (wc_str_eq_cstr(fk, "deps") && j_eat(&c, '[')) {
                        wc_map_clear(&list_set);
                        while (c.pos < c.len && !j_eat(&c, ']')) {
                            WcStr dv;
                            if (j_parse_str_arena(&c, &scratch, &db->arena, &dv)) {
                                add_unique_str_set(&rec.deps, &rec.dep_count, &rec.dep_cap,
                                                   &list_set, dv);
                            }
                            j_eat(&c, ',');
                        }
                    } else if (wc_str_eq_cstr(fk, "rdeps") && j_eat(&c, '[')) {
                        wc_map_clear(&list_set);
                        while (c.pos < c.len && !j_eat(&c, ']')) {
                            WcStr rv;
                            if (j_parse_str_arena(&c, &scratch, &db->arena, &rv)) {
                                add_unique_str_set(&rec.rdeps, &rec.rdep_count, &rec.rdep_cap,
                                                   &list_set, rv);
                            }
                            j_eat(&c, ',');
                        }
                    } else {
                        j_skip_val(&c);
                    }
                    j_eat(&c, ',');
                }
                if (rec.qualified_name.len > 0) {
                    db_add_record(db, rec);
                } else {
                    free(rec.deps);
                    free(rec.rdeps);
                }
                j_eat(&c, ',');
            }
        } else {
            j_skip_val(&c);
        }
        j_eat(&c, ',');
    }

    wc_map_free(&list_set);
    wc_buf_free(&scratch);
    free(raw);
    return true;
}

// --- Blood-Inspired Impact & Blast-Radius Computation ---

static void collect_blast_bfs(const WcQueryDb *db, WcStr root_name, WcMap *visited_idx,
                              WcMap *blast_set, WcStr **blast, usize *count, usize *cap) {
    // O(V + E) BFS over reverse dependency graph using O(1) hash sets
    const WcItemRecord *root_rec = db_find_exact(db, root_name);
    if (root_rec == nullptr) return;
    usize root_idx = (usize)(root_rec - db->items);
    if (wc_map_has(visited_idx, (u64)root_idx)) return;
    wc_map_put(visited_idx, (u64)root_idx, (void *)1);

    usize q_head = 0;
    usize q_tail = 0;
    usize q_cap = 32;
    usize *queue = (usize *)malloc(q_cap * sizeof(usize));
    queue[q_tail++] = root_idx;

    while (q_head < q_tail) {
        const WcItemRecord *rec = &db->items[queue[q_head++]];
        for (usize i = 0; i < rec->rdep_count; i++) {
            WcStr dep = rec->rdeps[i];
            (void)add_unique_str_set(blast, count, cap, blast_set, dep);
            const WcItemRecord *dep_rec = db_find_exact(db, dep);
            if (dep_rec != nullptr) {
                usize dep_idx = (usize)(dep_rec - db->items);
                if (!wc_map_has(visited_idx, (u64)dep_idx)) {
                    wc_map_put(visited_idx, (u64)dep_idx, (void *)1);
                    if (q_tail >= q_cap) {
                        q_cap *= 2;
                        queue = (usize *)realloc(queue, q_cap * sizeof(usize));
                    }
                    queue[q_tail++] = dep_idx;
                }
            }
        }
    }
    free(queue);
}

void wc_query_compute_impact(const WcQueryDb *old_db, const WcQueryDb *new_db,
                             WcImpactReport *out_report) {
    memset(out_report, 0, sizeof(*out_report));

    usize chg_cap = 0;
    usize blast_cap = 0;
    usize recheck_cap = 0;

    WcMap blast_set;
    WcMap recheck_set;
    WcMap visited_old;
    WcMap visited_new;
    wc_map_init(&blast_set);
    wc_map_init(&recheck_set);
    wc_map_init(&visited_old);
    wc_map_init(&visited_new);

    // 1. Compare items in `new_db` against `old_db`
    for (usize i = 0; i < new_db->item_count; i++) {
        const WcItemRecord *nr = &new_db->items[i];
        const WcItemRecord *or_ = db_find_exact(old_db, nr->qualified_name);

        WcItemChangeKind ck = WC_CHG_UNCHANGED;
        if (or_ == nullptr) {
            ck = WC_CHG_ADDED;
        } else if (strcmp(or_->sig_hash, nr->sig_hash) != 0) {
            ck = WC_CHG_INTERFACE_CHANGED;
        } else if (strcmp(or_->body_hash, nr->body_hash) != 0) {
            ck = WC_CHG_BODY_ONLY;
        }

        if (ck != WC_CHG_UNCHANGED) {
            if (out_report->change_count >= chg_cap) {
                chg_cap = chg_cap == 0 ? 16 : chg_cap * 2;
                out_report->changes =
                    (WcImpactChange *)realloc(out_report->changes, chg_cap * sizeof(WcImpactChange));
            }
            WcImpactChange chg = {.qualified_name = nr->qualified_name, .kind = ck};
            if (or_ != nullptr) {
                memcpy(chg.old_sig_hash, or_->sig_hash, 65);
                memcpy(chg.old_body_hash, or_->body_hash, 65);
            }
            memcpy(chg.new_sig_hash, nr->sig_hash, 65);
            memcpy(chg.new_body_hash, nr->body_hash, 65);
            out_report->changes[out_report->change_count++] = chg;

            (void)add_unique_str_set(&out_report->requires_recheck,
                                     &out_report->requires_recheck_count, &recheck_cap,
                                     &recheck_set, nr->qualified_name);

            // ONLY interface changes propagate into the downstream blast radius!
            // Body-only changes stay strictly isolated to the edited item!
            if (ck == WC_CHG_INTERFACE_CHANGED) {
                collect_blast_bfs(old_db, nr->qualified_name, &visited_old, &blast_set,
                                  &out_report->blast_radius, &out_report->blast_radius_count,
                                  &blast_cap);
                collect_blast_bfs(new_db, nr->qualified_name, &visited_new, &blast_set,
                                  &out_report->blast_radius, &out_report->blast_radius_count,
                                  &blast_cap);
            }
        }
    }

    // 2. Detect removed items (they invalidate all their old reverse dependents!)
    for (usize i = 0; i < old_db->item_count; i++) {
        const WcItemRecord *or_ = &old_db->items[i];
        if (db_find_exact(new_db, or_->qualified_name) == nullptr) {
            if (out_report->change_count >= chg_cap) {
                chg_cap = chg_cap == 0 ? 16 : chg_cap * 2;
                out_report->changes =
                    (WcImpactChange *)realloc(out_report->changes, chg_cap * sizeof(WcImpactChange));
            }
            WcImpactChange chg = {.qualified_name = or_->qualified_name, .kind = WC_CHG_REMOVED};
            memcpy(chg.old_sig_hash, or_->sig_hash, 65);
            memcpy(chg.old_body_hash, or_->body_hash, 65);
            out_report->changes[out_report->change_count++] = chg;

            collect_blast_bfs(old_db, or_->qualified_name, &visited_old, &blast_set,
                              &out_report->blast_radius, &out_report->blast_radius_count,
                              &blast_cap);
        }
    }

    // Everything in blast_radius must also be re-checked
    for (usize i = 0; i < out_report->blast_radius_count; i++) {
        (void)add_unique_str_set(&out_report->requires_recheck, &out_report->requires_recheck_count,
                                 &recheck_cap, &recheck_set, out_report->blast_radius[i]);
    }

    wc_map_free(&visited_new);
    wc_map_free(&visited_old);
    wc_map_free(&recheck_set);
    wc_map_free(&blast_set);
}

void wc_impact_report_free(WcImpactReport *report) {
    free(report->changes);
    free(report->blast_radius);
    free(report->requires_recheck);
    memset(report, 0, sizeof(*report));
}
