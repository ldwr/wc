#include "parse/parser.h"
#include "query/db.h"

#include <time.h>

static f64 now_ms(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (f64)ts.tv_sec * 1000.0 + (f64)ts.tv_nsec / 1e6;
}

static void render_str_list(const WcStr *arr, usize count, WcBuf *out) {
    wc_buf_push_char(out, '[');
    for (usize i = 0; i < count; i++) {
        if (i > 0) wc_buf_push_char(out, ',');
        wc_buf_push_json_str(out, arr[i]);
    }
    wc_buf_push_char(out, ']');
}

static void render_record_json(const WcItemRecord *r, WcBuf *out) {
    wc_buf_push_cstr(out, "{\"id\":");
    wc_buf_push_json_str(out, r->qualified_name);
    wc_buf_push_cstr(out, ",\"name\":");
    wc_buf_push_json_str(out, r->short_name);
    wc_buf_push_cstr(out, ",\"module\":");
    wc_buf_push_json_str(out, r->module_name);
    wc_buf_push_cstr(out, ",\"kind\":");
    wc_buf_push_json_str(out, r->kind_name);
    wc_buf_printf(out, ",\"pub\":%s", r->is_pub ? "true" : "false");
    wc_buf_push_cstr(out, ",\"file\":");
    wc_buf_push_json_str(out, r->file_path);
    wc_buf_printf(out, ",\"line\":%u,\"col\":%u,\"span\":{\"start\":%u,\"end\":%u}", r->line, r->col,
                  r->span.start, r->span.end);
    if (r->doc.len > 0) {
        wc_buf_push_cstr(out, ",\"doc\":");
        wc_buf_push_json_str(out, r->doc);
    }
    wc_buf_push_cstr(out, ",\"signature\":");
    wc_buf_push_json_str(out, r->signature);
    wc_buf_printf(out, ",\"sig_hash\":\"%s\",\"body_hash\":\"%s\"", r->sig_hash, r->body_hash);
    wc_buf_push_cstr(out, ",\"deps\":");
    render_str_list(r->deps, r->dep_count, out);
    wc_buf_push_cstr(out, ",\"rdeps\":");
    render_str_list(r->rdeps, r->rdep_count, out);
    wc_buf_push_char(out, '}');
}

void wc_query_render_index_json(const WcQueryDb *db, WcBuf *out) {
    wc_buf_reserve(out, db->item_count * 256 + 64);
    wc_buf_printf(out, "{\"version\":1,\"item_count\":%zu,\"items\":[", db->item_count);
    for (usize i = 0; i < db->item_count; i++) {
        if (i > 0) wc_buf_push_char(out, ',');
        render_record_json(&db->items[i], out);
    }
    wc_buf_push_cstr(out, "]}");
}

bool wc_query_render_symbol_json(const WcQueryDb *db, WcStr name, WcBuf *out) {
    const WcItemRecord *r = wc_query_db_find(db, name);
    if (r == nullptr) {
        wc_buf_push_cstr(out, "{\"found\":false,\"query\":");
        wc_buf_push_json_str(out, name);
        wc_buf_push_char(out, '}');
        return false;
    }

    wc_buf_reserve(out, 512);
    wc_buf_push_cstr(out, "{\"found\":true,\"symbol\":");
    render_record_json(r, out);

    // Include struct/enum layout summary if available from live semantic info
    if (r->sem_sym != nullptr && r->sem_sym->type != nullptr) {
        const WcSemType *ty = r->sem_sym->type;
        if (ty->kind == WC_TY_STRUCT) {
            wc_buf_printf(out, ",\"layout\":{\"is_copy\":%s,\"fields\":[",
                          ty->strukt.is_copy ? "true" : "false");
            WcBuf tb;
            wc_buf_init(&tb);
            for (usize i = 0; i < ty->strukt.field_count; i++) {
                if (i > 0) wc_buf_push_char(out, ',');
                wc_buf_clear(&tb);
                wc_ty_format(ty->strukt.fields[i].type, &tb);
                wc_buf_push_cstr(out, "{\"name\":");
                wc_buf_push_json_str(out, ty->strukt.fields[i].name);
                wc_buf_printf(out, ",\"pub\":%s,\"type\":",
                              ty->strukt.fields[i].is_pub ? "true" : "false");
                wc_buf_push_json_str(out, wc_buf_as_str(&tb));
                wc_buf_push_char(out, '}');
            }
            wc_buf_free(&tb);
            wc_buf_push_cstr(out, "]}");
        } else if (ty->kind == WC_TY_ENUM) {
            wc_buf_printf(out, ",\"layout\":{\"is_copy\":%s,\"variants\":[",
                          ty->enm.is_copy ? "true" : "false");
            for (usize i = 0; i < ty->enm.variant_count; i++) {
                if (i > 0) wc_buf_push_char(out, ',');
                wc_buf_push_json_str(out, ty->enm.variants[i].name);
            }
            wc_buf_push_cstr(out, "]}");
        }
    }

    wc_buf_push_char(out, '}');
    return true;
}

bool wc_query_render_slice_json(const WcQueryDb *db, const WcSourceMgr *sources, WcStr name,
                                WcBuf *out) {
    const WcItemRecord *r = wc_query_db_find(db, name);
    if (r == nullptr) {
        wc_buf_push_cstr(out, "{\"found\":false,\"query\":");
        wc_buf_push_json_str(out, name);
        wc_buf_push_char(out, '}');
        return false;
    }

    // Extract exact source text for target symbol
    WcStr src_slice = WC_STR_EMPTY;
    const WcSourceFile *sf = wc_source_mgr_get(sources, r->file_id);
    if (sf != nullptr && r->span.start <= r->span.end && r->span.end <= sf->content.len) {
        src_slice = wc_str_slice(sf->content.data, r->span.start, r->span.end);
    }

    wc_buf_reserve(out, 512 + src_slice.len + (r->dep_count + r->rdep_count) * 160);

    wc_buf_push_cstr(out, "{\"found\":true,\"target\":{\"id\":");
    wc_buf_push_json_str(out, r->qualified_name);
    wc_buf_push_cstr(out, ",\"kind\":");
    wc_buf_push_json_str(out, r->kind_name);
    wc_buf_push_cstr(out, ",\"file\":");
    wc_buf_push_json_str(out, r->file_path);
    wc_buf_printf(out, ",\"line\":%u,\"sig_hash\":\"%s\",\"body_hash\":\"%s\"", r->line,
                  r->sig_hash, r->body_hash);
    if (r->doc.len > 0) {
        wc_buf_push_cstr(out, ",\"doc\":");
        wc_buf_push_json_str(out, r->doc);
    }
    wc_buf_push_cstr(out, ",\"source\":");
    wc_buf_push_json_str(out, src_slice);

    // Direct dependencies: signatures ONLY (token-efficient for agents!)
    wc_buf_push_cstr(out, "},\"dependencies\":[");
    for (usize i = 0; i < r->dep_count; i++) {
        if (i > 0) wc_buf_push_char(out, ',');
        const WcItemRecord *dep = wc_query_db_find(db, r->deps[i]);
        wc_buf_push_cstr(out, "{\"id\":");
        wc_buf_push_json_str(out, r->deps[i]);
        if (dep != nullptr) {
            wc_buf_push_cstr(out, ",\"signature\":");
            wc_buf_push_json_str(out, dep->signature);
            wc_buf_push_cstr(out, ",\"file\":");
            wc_buf_push_json_str(out, dep->file_path);
            wc_buf_printf(out, ",\"line\":%u,\"sig_hash\":\"%s\"", dep->line, dep->sig_hash);
        }
        wc_buf_push_char(out, '}');
    }

    // Direct callers: signatures + locations (shows blast radius immediately!)
    wc_buf_push_cstr(out, "],\"callers\":[");
    for (usize i = 0; i < r->rdep_count; i++) {
        if (i > 0) wc_buf_push_char(out, ',');
        const WcItemRecord *caller = wc_query_db_find(db, r->rdeps[i]);
        wc_buf_push_cstr(out, "{\"id\":");
        wc_buf_push_json_str(out, r->rdeps[i]);
        if (caller != nullptr) {
            wc_buf_push_cstr(out, ",\"signature\":");
            wc_buf_push_json_str(out, caller->signature);
            wc_buf_push_cstr(out, ",\"file\":");
            wc_buf_push_json_str(out, caller->file_path);
            wc_buf_printf(out, ",\"line\":%u", caller->line);
        }
        wc_buf_push_char(out, '}');
    }
    wc_buf_push_cstr(out, "]}");
    return true;
}

// --- Live Offset Inspector (`query/inspect`) ---

typedef struct InspectCtx {
    const WcSemaCtx *sema;
    const WcSourceFile *sf;
    u32 offset;

    WcStr enclosing_symbol;
    const WcExpr *best_expr;
    const char *node_kind;
    WcSpan best_span;
    WcSemType *best_type;

    WcSpan active_defers[32];
    bool defer_is_err[32];
    usize defer_count;
} InspectCtx;

static bool span_contains(WcSpan s, u32 off) {
    return off >= s.start && off <= s.end;
}

static bool is_narrower(bool has_best, WcSpan cand, WcSpan cur) {
    if (!has_best) return true;
    if (cand.end < cand.start || cur.end < cur.start) return false;
    return (cand.end - cand.start) <= (cur.end - cur.start);
}

static const char *expr_kind_name(WcExprKind k) {
    switch (k) {
    case WC_EXPR_INT: return "Int";
    case WC_EXPR_FLOAT: return "Float";
    case WC_EXPR_CHAR: return "Char";
    case WC_EXPR_STRING: return "String";
    case WC_EXPR_RAW_STRING: return "RawString";
    case WC_EXPR_INTERP_STR: return "InterpString";
    case WC_EXPR_BOOL: return "Bool";
    case WC_EXPR_NONE: return "None";
    case WC_EXPR_SELF: return "Self";
    case WC_EXPR_OK: return "Ok";
    case WC_EXPR_ERR: return "Err";
    case WC_EXPR_PATH: return "Path";
    case WC_EXPR_UNARY: return "Unary";
    case WC_EXPR_BINARY: return "Binary";
    case WC_EXPR_CALL: return "Call";
    case WC_EXPR_FIELD: return "Field";
    case WC_EXPR_INDEX: return "Index";
    case WC_EXPR_TRY: return "Try";
    case WC_EXPR_CAST: return "Cast";
    case WC_EXPR_CATCH: return "Catch";
    case WC_EXPR_STRUCT_LIT: return "StructLit";
    case WC_EXPR_ARRAY_LIT: return "ArrayLit";
    case WC_EXPR_IF: return "If";
    case WC_EXPR_MATCH: return "Match";
    default: return "Expr";
    }
}

static void inspect_expr(InspectCtx *ic, const WcExpr *e);
static void inspect_block(InspectCtx *ic, const WcBlock *b);

static void inspect_expr(InspectCtx *ic, const WcExpr *e) {
    if (e == nullptr || !span_contains(e->span, ic->offset)) return;

    WcSemType *ty = wc_sema_get_expr_type(ic->sema, e);
    if (is_narrower(ic->best_expr != nullptr, e->span, ic->best_span)) {
        ic->best_expr = e;
        ic->best_span = e->span;
        ic->node_kind = expr_kind_name(e->kind);
        if (ty != nullptr) ic->best_type = ty;
    }

    switch (e->kind) {
    case WC_EXPR_INTERP_STR:
        for (usize i = 0; i < e->interp.expr_count; i++) inspect_expr(ic, e->interp.exprs[i]);
        break;
    case WC_EXPR_OK:
    case WC_EXPR_ERR:
    case WC_EXPR_RETURN:
    case WC_EXPR_BREAK:
        inspect_expr(ic, e->result_val.value);
        break;
    case WC_EXPR_UNARY: inspect_expr(ic, e->unary.operand); break;
    case WC_EXPR_BINARY:
        inspect_expr(ic, e->binary.lhs);
        inspect_expr(ic, e->binary.rhs);
        break;
    case WC_EXPR_CALL:
        inspect_expr(ic, e->call.callee);
        for (usize i = 0; i < e->call.arg_count; i++) inspect_expr(ic, e->call.args[i]);
        break;
    case WC_EXPR_FIELD: inspect_expr(ic, e->field.object); break;
    case WC_EXPR_INDEX:
        inspect_expr(ic, e->index.object);
        inspect_expr(ic, e->index.index);
        break;
    case WC_EXPR_TRY: inspect_expr(ic, e->try_expr.operand); break;
    case WC_EXPR_CAST: inspect_expr(ic, e->cast.expr); break;
    case WC_EXPR_CATCH:
        inspect_expr(ic, e->catch_expr.lhs);
        inspect_expr(ic, e->catch_expr.fallback);
        break;
    case WC_EXPR_STRUCT_LIT:
        for (usize i = 0; i < e->struct_lit.field_count; i++) {
            inspect_expr(ic, e->struct_lit.fields[i].value);
        }
        break;
    case WC_EXPR_ARRAY_LIT:
        for (usize i = 0; i < e->array_lit.elem_count; i++) inspect_expr(ic, e->array_lit.elems[i]);
        break;
    case WC_EXPR_GROUP: inspect_expr(ic, e->group.inner); break;
    case WC_EXPR_BLOCK:
    case WC_EXPR_UNSAFE_BLOCK:
        inspect_block(ic, &e->block);
        break;
    case WC_EXPR_IF:
        inspect_expr(ic, e->if_expr.cond);
        inspect_block(ic, &e->if_expr.then_block);
        inspect_expr(ic, e->if_expr.else_branch);
        break;
    case WC_EXPR_MATCH:
        inspect_expr(ic, e->match_expr.scrutinee);
        for (usize i = 0; i < e->match_expr.arm_count; i++) {
            inspect_expr(ic, e->match_expr.arms[i].guard);
            inspect_expr(ic, e->match_expr.arms[i].body);
        }
        break;
    default: break;
    }
}

static void inspect_block(InspectCtx *ic, const WcBlock *b) {
    if (!span_contains(b->span, ic->offset)) return;
    usize saved_defers = ic->defer_count;

    for (usize i = 0; i < b->stmt_count; i++) {
        const WcStmt *s = b->stmts[i];
        // Collect `defer` / `errdefer` registered BEFORE the cursor offset in this block!
        if ((s->kind == WC_STMT_DEFER || s->kind == WC_STMT_ERRDEFER) &&
            s->span.start <= ic->offset && ic->defer_count < 32) {
            ic->active_defers[ic->defer_count] = s->span;
            ic->defer_is_err[ic->defer_count] = (s->kind == WC_STMT_ERRDEFER);
            ic->defer_count++;
        }
        if (!span_contains(s->span, ic->offset)) continue;

        switch (s->kind) {
        case WC_STMT_VAR: inspect_expr(ic, s->var_decl.init); break;
        case WC_STMT_CONST: inspect_expr(ic, s->const_decl.init); break;
        case WC_STMT_RETURN: inspect_expr(ic, s->ret.value); break;
        case WC_STMT_DEFER:
        case WC_STMT_ERRDEFER:
            inspect_expr(ic, s->defer_stmt.body);
            break;
        case WC_STMT_WHILE:
            inspect_expr(ic, s->while_stmt.cond);
            inspect_block(ic, &s->while_stmt.body);
            break;
        case WC_STMT_FOR:
            inspect_expr(ic, s->for_stmt.iter);
            inspect_block(ic, &s->for_stmt.body);
            break;
        case WC_STMT_LOOP: inspect_block(ic, &s->loop_stmt.body); break;
        case WC_STMT_BREAK: inspect_expr(ic, s->break_stmt.value); break;
        case WC_STMT_EXPR: inspect_expr(ic, s->expr_stmt.expr); break;
        default: break;
        }
        return; // Keep active_defers accumulated up to the cursor!
    }
    ic->defer_count = saved_defers;
}

bool wc_query_render_inspect_json(const WcSemaCtx *sema, const WcSemModule *mod,
                                  const WcSourceMgr *sources, u32 byte_offset, WcBuf *out) {
    const WcSourceFile *sf = mod != nullptr ? wc_source_mgr_get(sources, mod->file_id) : nullptr;
    WcLoc loc = wc_source_file_loc(sf, byte_offset);

    InspectCtx ic = {.sema = sema, .sf = sf, .offset = byte_offset};
    if (mod != nullptr && mod->ast != nullptr) {
        for (usize i = 0; i < mod->ast->item_count; i++) {
            const WcItem *item = mod->ast->items[i];
            if (!span_contains(item->span, byte_offset)) continue;
            if (item->kind == WC_ITEM_FN) {
                ic.enclosing_symbol = item->fn_decl.name;
                if (item->fn_decl.has_body) inspect_block(&ic, &item->fn_decl.body);
            } else if (item->kind == WC_ITEM_IMPL) {
                for (usize j = 0; j < item->impl_decl.item_count; j++) {
                    const WcItem *m = item->impl_decl.items[j];
                    if (m->kind == WC_ITEM_FN && span_contains(m->span, byte_offset)) {
                        ic.enclosing_symbol = m->fn_decl.name;
                        if (m->fn_decl.has_body) inspect_block(&ic, &m->fn_decl.body);
                    }
                }
            } else if (item->kind == WC_ITEM_TEST) {
                ic.enclosing_symbol = item->test_decl.name;
                inspect_block(&ic, &item->test_decl.body);
            }
        }
    }

    wc_buf_reserve(out, 256);
    wc_buf_push_cstr(out, "{\"found\":");
    wc_buf_push_cstr(out, ic.best_expr != nullptr ? "true" : "false");
    wc_buf_printf(out, ",\"offset\":%u,\"line\":%u,\"col\":%u", byte_offset, loc.line, loc.col);
    if (ic.enclosing_symbol.len > 0) {
        wc_buf_push_cstr(out, ",\"enclosing_symbol\":");
        wc_buf_push_json_str(out, ic.enclosing_symbol);
    }
    if (ic.best_expr != nullptr) {
        wc_buf_push_cstr(out, ",\"node_kind\":");
        wc_buf_push_json_str(out, wc_str_from_cstr(ic.node_kind));
        wc_buf_printf(out, ",\"span\":{\"start\":%u,\"end\":%u}", ic.best_span.start,
                      ic.best_span.end);
        if (ic.best_type != nullptr) {
            WcBuf tb;
            wc_buf_init(&tb);
            wc_ty_format(ic.best_type, &tb);
            wc_buf_push_cstr(out, ",\"type\":");
            wc_buf_push_json_str(out, wc_buf_as_str(&tb));
            wc_buf_printf(out, ",\"is_copy\":%s", wc_ty_is_copy(ic.best_type) ? "true" : "false");
            wc_buf_free(&tb);
        }
    }
    wc_buf_push_cstr(out, ",\"active_defers\":[");
    for (usize i = 0; i < ic.defer_count; i++) {
        if (i > 0) wc_buf_push_char(out, ',');
        WcStr dtxt = WC_STR_EMPTY;
        if (sf != nullptr && ic.active_defers[i].start <= ic.active_defers[i].end &&
            ic.active_defers[i].end <= sf->content.len) {
            dtxt = wc_str_slice(sf->content.data, ic.active_defers[i].start,
                                ic.active_defers[i].end);
        }
        wc_buf_printf(out, "{\"kind\":\"%s\",\"text\":",
                      ic.defer_is_err[i] ? "errdefer" : "defer");
        wc_buf_push_json_str(out, dtxt);
        wc_buf_push_char(out, '}');
    }
    wc_buf_push_cstr(out, "]}");
    return ic.best_expr != nullptr;
}

static const char *change_kind_str(WcItemChangeKind k) {
    switch (k) {
    case WC_CHG_UNCHANGED: return "unchanged";
    case WC_CHG_BODY_ONLY: return "body_only";
    case WC_CHG_INTERFACE_CHANGED: return "interface_changed";
    case WC_CHG_ADDED: return "added";
    case WC_CHG_REMOVED: return "removed";
    }
    return "unknown";
}

void wc_query_render_impact_json(const WcImpactReport *report, const WcDiagEngine *diags,
                                 WcBuf *out) {
    bool ok = (diags == nullptr || diags->error_count == 0);
    wc_buf_reserve(out, 256 + report->change_count * 200 +
                            (report->blast_radius_count + report->requires_recheck_count) * 48);
    wc_buf_printf(out, "{\"ok\":%s,\"elapsed_ms\":%.3f,\"changed_items\":[",
                  ok ? "true" : "false", report->elapsed_ms);
    for (usize i = 0; i < report->change_count; i++) {
        if (i > 0) wc_buf_push_char(out, ',');
        const WcImpactChange *c = &report->changes[i];
        wc_buf_push_cstr(out, "{\"id\":");
        wc_buf_push_json_str(out, c->qualified_name);
        wc_buf_printf(out, ",\"change\":\"%s\"", change_kind_str(c->kind));
        if (c->old_sig_hash[0]) wc_buf_printf(out, ",\"old_sig_hash\":\"%s\"", c->old_sig_hash);
        if (c->new_sig_hash[0]) wc_buf_printf(out, ",\"new_sig_hash\":\"%s\"", c->new_sig_hash);
        if (c->old_body_hash[0]) wc_buf_printf(out, ",\"old_body_hash\":\"%s\"", c->old_body_hash);
        if (c->new_body_hash[0]) wc_buf_printf(out, ",\"new_body_hash\":\"%s\"", c->new_body_hash);
        wc_buf_push_char(out, '}');
    }
    wc_buf_push_cstr(out, "],\"blast_radius\":");
    render_str_list(report->blast_radius, report->blast_radius_count, out);
    wc_buf_push_cstr(out, ",\"requires_recheck\":");
    render_str_list(report->requires_recheck, report->requires_recheck_count, out);
    wc_buf_push_cstr(out, ",\"diagnostics\":");
    if (diags != nullptr) {
        wc_diag_render_json(diags, out);
    } else {
        wc_buf_push_cstr(out, "[]");
    }
    wc_buf_push_char(out, '}');
}

bool wc_query_speculative_impact(const WcQueryDb *baseline_db, const char *target_path,
                                 WcStr proposed_content, WcBuf *out) {
    f64 t0 = now_ms();

    WcSourceMgr sources;
    wc_source_mgr_init(&sources);
    u32 fid = wc_source_mgr_add(&sources, wc_str_from_cstr(target_path), proposed_content);

    WcArena ast_arena;
    wc_arena_init(&ast_arena, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &sources);

    WcModule *ast = wc_parse_file(&ast_arena, wc_source_mgr_get(&sources, fid), &diags);
    WcSemaCtx sema;
    wc_sema_init(&sema, &sources, &diags);
    (void)wc_sema_check_module(&sema, ast);

    WcQueryDb new_db;
    wc_query_db_init(&new_db);
    wc_query_db_build(&new_db, &sema);

    WcImpactReport report;
    wc_query_compute_impact(baseline_db, &new_db, &report);
    report.elapsed_ms = now_ms() - t0;

    wc_query_render_impact_json(&report, &diags, out);
    bool ok = (diags.error_count == 0);

    wc_impact_report_free(&report);
    wc_query_db_free(&new_db);
    wc_sema_free(&sema);
    wc_diag_free(&diags);
    wc_arena_free(&ast_arena);
    wc_source_mgr_free(&sources);
    return ok;
}
