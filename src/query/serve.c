#include "query/serve.h"
#include "core/arena.h"
#include "core/fs.h"
#include "diag/diag.h"
#include "parse/parser.h"
#include "query/db.h"
#include "sema/sema.h"
#include "sema/sema_internal.h"

typedef struct WcOpenDoc {
    char *uri; // file path (normalized without `file://`)
    char *content;
    usize content_len;
    WcQueryDb baseline_db;
    bool has_baseline;
} WcOpenDoc;

struct WcServeState {
    WcOpenDoc *docs;
    usize doc_count;
    usize doc_cap;
    bool shutdown_requested;
};

WcServeState *wc_serve_state_new(void) {
    return (WcServeState *)calloc(1, sizeof(WcServeState));
}

void wc_serve_state_free(WcServeState *st) {
    if (st == nullptr) return;
    for (usize i = 0; i < st->doc_count; i++) {
        free(st->docs[i].uri);
        free(st->docs[i].content);
        if (st->docs[i].has_baseline) {
            wc_query_db_free(&st->docs[i].baseline_db);
        }
    }
    free(st->docs);
    free(st);
}

// --- Lightweight JSON field extractors for JSON-RPC 2.0 ---

static const char *skip_ws_ptr(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

static const char *skip_json_value(const char *p, const char *end) {
    p = skip_ws_ptr(p, end);
    if (p >= end) return end;
    if (*p == '"') {
        p++;
        while (p < end && *p != '"') {
            if (*p == '\\' && p + 1 < end) p += 2;
            else p++;
        }
        if (p < end) p++;
        return p;
    }
    if (*p == '{' || *p == '[') {
        char open = *p;
        char close = (open == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (p < end && depth > 0) {
            if (*p == '"') {
                p = skip_json_value(p, end);
            } else if (*p == open) {
                depth++;
                p++;
            } else if (*p == close) {
                depth--;
                p++;
            } else {
                p++;
            }
        }
        return p;
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\n' && *p != '\r') {
        p++;
    }
    return p;
}

static bool extract_json_field_raw(WcStr obj, const char *field_name, WcStr *out_raw) {
    const char *p = skip_ws_ptr(obj.data, obj.data + obj.len);
    const char *end = obj.data + obj.len;
    if (p >= end || *p != '{') return false;
    p++;
    usize flen = strlen(field_name);

    while (p < end) {
        p = skip_ws_ptr(p, end);
        if (p >= end || *p == '}') return false;
        if (*p != '"') return false;
        const char *kstart = ++p;
        while (p < end && *p != '"') {
            if (*p == '\\' && p + 1 < end) p += 2;
            else p++;
        }
        usize klen = (usize)(p - kstart);
        if (p < end) p++;
        p = skip_ws_ptr(p, end);
        if (p >= end || *p != ':') return false;
        p = skip_ws_ptr(p + 1, end);
        const char *vstart = p;
        const char *vend = skip_json_value(p, end);
        if (klen == flen && memcmp(kstart, field_name, flen) == 0) {
            *out_raw = (WcStr){.data = vstart, .len = (usize)(vend - vstart)};
            return true;
        }
        p = skip_ws_ptr(vend, end);
        if (p < end && *p == ',') p++;
    }
    return false;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool unquote_json_str(WcStr raw, WcBuf *out) {
    wc_buf_clear(out);
    if (raw.len < 2 || raw.data[0] != '"' || raw.data[raw.len - 1] != '"') return false;
    wc_buf_reserve(out, raw.len - 2);
    for (usize i = 1; i + 1 < raw.len; i++) {
        if (raw.data[i] == '\\' && i + 2 < raw.len) {
            i++;
            switch (raw.data[i]) {
            case 'n': wc_buf_push_char(out, '\n'); break;
            case 'r': wc_buf_push_char(out, '\r'); break;
            case 't': wc_buf_push_char(out, '\t'); break;
            case 'b': wc_buf_push_char(out, '\b'); break;
            case 'f': wc_buf_push_char(out, '\f'); break;
            case '"': wc_buf_push_char(out, '"'); break;
            case '\\': wc_buf_push_char(out, '\\'); break;
            case '/': wc_buf_push_char(out, '/'); break;
            case 'u':
                if (i + 5 < raw.len) {
                    int h0 = hex_val(raw.data[i + 1]);
                    int h1 = hex_val(raw.data[i + 2]);
                    int h2 = hex_val(raw.data[i + 3]);
                    int h3 = hex_val(raw.data[i + 4]);
                    if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0) {
                        u32 cp = (u32)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                        if (cp < 0x80) {
                            wc_buf_push_char(out, (char)cp);
                        } else if (cp < 0x800) {
                            wc_buf_push_char(out, (char)(0xC0 | (cp >> 6)));
                            wc_buf_push_char(out, (char)(0x80 | (cp & 0x3F)));
                        } else {
                            wc_buf_push_char(out, (char)(0xE0 | (cp >> 12)));
                            wc_buf_push_char(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
                            wc_buf_push_char(out, (char)(0x80 | (cp & 0x3F)));
                        }
                        i += 4;
                        break;
                    }
                }
                wc_buf_push_char(out, 'u');
                break;
            default: wc_buf_push_char(out, raw.data[i]); break;
            }
        } else {
            wc_buf_push_char(out, raw.data[i]);
        }
    }
    return true;
}

static bool extract_json_str(WcStr obj, const char *field_name, WcBuf *out) {
    WcStr raw;
    if (!extract_json_field_raw(obj, field_name, &raw)) return false;
    return unquote_json_str(raw, out);
}

static bool extract_json_u32(WcStr obj, const char *field_name, u32 *out) {
    WcStr raw;
    if (!extract_json_field_raw(obj, field_name, &raw) || raw.len == 0) return false;
    if (raw.data[0] < '0' || raw.data[0] > '9') return false;
    u64 v = 0;
    for (usize i = 0; i < raw.len && raw.data[i] >= '0' && raw.data[i] <= '9'; i++) {
        v = v * 10 + (u64)(raw.data[i] - '0');
    }
    *out = (u32)v;
    return true;
}

// Supports both standard LSP `contentChanges: [{"text": "..."}]` and shorthand `"text": "..."`.
static bool extract_did_change_text(WcStr params, WcBuf *out_text) {
    WcStr changes_raw;
    if (extract_json_field_raw(params, "contentChanges", &changes_raw) && changes_raw.len >= 2 &&
        changes_raw.data[0] == '[') {
        const char *p = changes_raw.data + 1;
        const char *end = changes_raw.data + changes_raw.len;
        bool found = false;
        WcBuf tmp;
        wc_buf_init(&tmp);
        while (p < end) {
            p = skip_ws_ptr(p, end);
            if (p >= end || *p == ']') break;
            const char *estart = p;
            const char *eend = skip_json_value(p, end);
            WcStr elem = {.data = estart, .len = (usize)(eend - estart)};
            if (elem.len > 0 && elem.data[0] == '{' && extract_json_str(elem, "text", &tmp)) {
                wc_buf_clear(out_text);
                wc_buf_push_str(out_text, wc_buf_as_str(&tmp));
                found = true;
            }
            p = skip_ws_ptr(eend, end);
            if (p < end && *p == ',') p++;
        }
        wc_buf_free(&tmp);
        if (found) return true;
    }
    return extract_json_str(params, "text", out_text);
}

static u32 resolve_request_offset(WcStr params, const WcSourceFile *sf) {
    u32 offset = 0;
    if (extract_json_u32(params, "offset", &offset)) {
        if (sf != nullptr && offset > sf->content.len) offset = (u32)sf->content.len;
        return offset;
    }
    if (sf == nullptr) return 0;

    u32 line = 0;
    u32 col = 0;
    WcStr pos_obj;
    if (extract_json_field_raw(params, "position", &pos_obj)) {
        (void)extract_json_u32(pos_obj, "line", &line);
        (void)extract_json_u32(pos_obj, "character", &col);
        if (line < sf->line_count) {
            offset = sf->line_starts[line] + col;
        } else {
            offset = (u32)sf->content.len;
        }
    } else if (extract_json_u32(params, "line", &line)) {
        (void)extract_json_u32(params, "col", &col);
        if (line > 0 && line <= sf->line_count) {
            offset = sf->line_starts[line - 1] + (col > 0 ? col - 1 : 0);
        } else if (line > sf->line_count) {
            offset = (u32)sf->content.len;
        }
    }
    if (offset > sf->content.len) offset = (u32)sf->content.len;
    return offset;
}

static void format_file_uri(WcStr path, WcBuf *out) {
    wc_buf_clear(out);
    if (path.len >= 7 && memcmp(path.data, "file://", 7) == 0) {
        wc_buf_push_str(out, path);
        return;
    }
    if (path.len > 0 && path.data[0] == '/') {
        wc_buf_push_cstr(out, "file://");
    } else {
        wc_buf_push_cstr(out, "file:///");
    }
    for (usize i = 0; i < path.len; i++) {
        char ch = path.data[i];
        wc_buf_push_char(out, ch == '\\' ? '/' : ch);
    }
}

static void render_lsp_range(const WcSourceFile *sf, WcSpan span, WcBuf *out) {
    WcLoc start_loc = wc_source_file_loc(sf, span.start);
    u32 end_off = span.end >= span.start ? span.end : span.start;
    WcLoc end_loc = wc_source_file_loc(sf, end_off);
    u32 sl = start_loc.line > 0 ? start_loc.line - 1 : 0;
    u32 sc = start_loc.col > 0 ? start_loc.col - 1 : 0;
    u32 el = end_loc.line > 0 ? end_loc.line - 1 : 0;
    u32 ec = end_loc.col > 0 ? end_loc.col - 1 : 0;
    wc_buf_printf(out, "{\"start\":{\"line\":%u,\"character\":%u},\"end\":{\"line\":%u,\"character\":%u}}",
                  sl, sc, el, ec);
}

// --- LSP Cursor Query (for `textDocument/definition` & `textDocument/hover`) ---

typedef struct LocalBinding {
    WcStr name;
    WcSpan span;
} LocalBinding;

typedef struct CursorQuery {
    const WcSemaCtx *sema;
    const WcSemModule *mod;
    u32 offset;

    const WcSymbol *sym;
    WcSpan sym_use_span;
    bool has_local_def;
    WcSpan local_def_span;

    const WcExpr *best_expr;
    WcSpan best_span;
    WcSemType *best_type;
    WcStr enclosing_symbol;

    LocalBinding locals[128];
    usize local_count;
} CursorQuery;

static bool cq_contains(WcSpan s, u32 off) {
    return off >= s.start && off <= s.end;
}

static bool cq_is_narrower(bool has_cur, WcSpan cand, WcSpan cur) {
    if (!has_cur) return true;
    if (cand.end < cand.start || cur.end < cur.start) return false;
    return (cand.end - cand.start) <= (cur.end - cur.start);
}

static void cq_push_local(CursorQuery *cq, WcStr name, WcSpan span) {
    if (name.len > 0 && cq->local_count < 128) {
        cq->locals[cq->local_count++] = (LocalBinding){.name = name, .span = span};
    }
}

static bool cq_find_local(const CursorQuery *cq, WcStr name, WcSpan *out_span) {
    for (usize i = cq->local_count; i > 0; i--) {
        if (wc_str_eq(cq->locals[i - 1].name, name)) {
            *out_span = cq->locals[i - 1].span;
            return true;
        }
    }
    return false;
}

static void cq_set_sym(CursorQuery *cq, const WcSymbol *sym, WcSpan use_span) {
    if (sym == nullptr) return;
    if (cq_is_narrower(cq->sym != nullptr, use_span, cq->sym_use_span)) {
        cq->sym = sym;
        cq->sym_use_span = use_span;
        cq->has_local_def = false;
    }
}

static void cq_walk_type(CursorQuery *cq, const WcType *t);
static void cq_walk_expr(CursorQuery *cq, const WcExpr *e);
static void cq_walk_block(CursorQuery *cq, const WcBlock *b);

static void cq_walk_path(CursorQuery *cq, const WcPath *p, const WcSymbol *pre_resolved) {
    if (!cq_contains(p->span, cq->offset)) return;
    for (usize i = 0; i < p->generic_arg_count; i++) {
        if (p->generic_args[i] != nullptr && cq_contains(p->generic_args[i]->span, cq->offset)) {
            cq_walk_type(cq, p->generic_args[i]);
            return;
        }
    }
    if (pre_resolved != nullptr) {
        cq_set_sym(cq, pre_resolved, p->span);
        return;
    }
    WcSemType *enum_ty = nullptr;
    WcSemVariant *variant = nullptr;
    WcSymbol *sym = wc_sema_lookup_path((WcSemaCtx *)cq->sema, (WcSemModule *)cq->mod, p, &enum_ty,
                                        &variant);
    if (sym != nullptr) {
        cq_set_sym(cq, sym, p->span);
    } else if (enum_ty != nullptr && enum_ty->kind == WC_TY_ENUM &&
               enum_ty->enm.def_id < cq->sema->def_count) {
        cq_set_sym(cq, cq->sema->defs[enum_ty->enm.def_id], p->span);
    } else if (p->segment_count == 1) {
        WcSpan lspan;
        if (cq_find_local(cq, p->segments[0], &lspan)) {
            cq->sym = nullptr;
            cq->has_local_def = true;
            cq->local_def_span = lspan;
            cq->sym_use_span = p->span;
        }
    }
}

static void cq_walk_type(CursorQuery *cq, const WcType *t) {
    if (t == nullptr || !cq_contains(t->span, cq->offset)) return;
    switch (t->kind) {
    case WC_TYPE_PATH:
        cq_walk_path(cq, &t->path, nullptr);
        break;
    case WC_TYPE_REF: cq_walk_type(cq, t->ref.inner); break;
    case WC_TYPE_PTR: cq_walk_type(cq, t->ptr.inner); break;
    case WC_TYPE_SLICE: cq_walk_type(cq, t->slice.elem); break;
    case WC_TYPE_ARRAY:
        cq_walk_expr(cq, t->array.len_expr);
        cq_walk_type(cq, t->array.elem);
        break;
    case WC_TYPE_OPTION: cq_walk_type(cq, t->option.inner); break;
    case WC_TYPE_ERROR_UNION:
        cq_walk_type(cq, t->error_union.ok_type);
        cq_walk_type(cq, t->error_union.err_type);
        break;
    case WC_TYPE_FN:
        for (usize i = 0; i < t->fn_type.param_count; i++) cq_walk_type(cq, t->fn_type.params[i]);
        cq_walk_type(cq, t->fn_type.ret_type);
        break;
    default: break;
    }
}

static void cq_walk_pat(CursorQuery *cq, const WcPat *p) {
    if (p == nullptr || !cq_contains(p->span, cq->offset)) return;
    switch (p->kind) {
    case WC_PAT_LITERAL: cq_walk_expr(cq, p->literal.expr); break;
    case WC_PAT_PATH:
        for (usize i = 0; i < p->path.arg_count; i++) {
            if (p->path.args[i] != nullptr && cq_contains(p->path.args[i]->span, cq->offset)) {
                cq_walk_pat(cq, p->path.args[i]);
                return;
            }
        }
        cq_walk_path(cq, &p->path.path, nullptr);
        break;
    case WC_PAT_RANGE:
        cq_walk_expr(cq, p->range.start);
        cq_walk_expr(cq, p->range.end);
        break;
    case WC_PAT_OR:
        for (usize i = 0; i < p->or_pat.alt_count; i++) cq_walk_pat(cq, p->or_pat.alts[i]);
        break;
    default: break;
    }
}

static void cq_walk_expr(CursorQuery *cq, const WcExpr *e) {
    if (e == nullptr || !cq_contains(e->span, cq->offset)) return;

    WcSemType *ty = wc_sema_get_expr_type(cq->sema, e);
    if (cq_is_narrower(cq->best_expr != nullptr, e->span, cq->best_span)) {
        cq->best_expr = e;
        cq->best_span = e->span;
        if (ty != nullptr) cq->best_type = ty;
    }

    switch (e->kind) {
    case WC_EXPR_PATH:
        cq_walk_path(cq, &e->path, wc_sema_get_expr_sym(cq->sema, e));
        break;
    case WC_EXPR_CALL: {
        const WcExpr *callee = e->call.callee;
        if (callee != nullptr && cq_contains(callee->span, cq->offset)) {
            if (callee->kind == WC_EXPR_FIELD) {
                if (callee->field.object != nullptr &&
                    cq_contains(callee->field.object->span, cq->offset)) {
                    cq_walk_expr(cq, callee->field.object);
                } else {
                    // Cursor is on `.method_name`
                    const WcSymbol *msym = wc_sema_get_expr_sym(cq->sema, e);
                    cq_set_sym(cq, msym, callee->span);
                    cq->best_expr = callee;
                    cq->best_span = callee->span;
                    if (msym != nullptr && msym->type != nullptr) cq->best_type = msym->type;
                }
            } else if (callee->kind == WC_EXPR_PATH) {
                const WcSymbol *csym = wc_sema_get_expr_sym(cq->sema, callee);
                if (csym == nullptr) csym = wc_sema_get_expr_sym(cq->sema, e);
                cq_walk_path(cq, &callee->path, csym);
                cq->best_expr = callee;
                cq->best_span = callee->span;
                WcSemType *cty = wc_sema_get_expr_type(cq->sema, callee);
                if (cty != nullptr) cq->best_type = cty;
                else if (csym != nullptr && csym->type != nullptr) cq->best_type = csym->type;
            } else {
                cq_walk_expr(cq, callee);
            }
            return;
        }
        for (usize i = 0; i < e->call.arg_count; i++) {
            cq_walk_expr(cq, e->call.args[i]);
        }
        break;
    }
    case WC_EXPR_STRUCT_LIT:
        for (usize i = 0; i < e->struct_lit.field_count; i++) {
            if (e->struct_lit.fields[i].value != nullptr &&
                cq_contains(e->struct_lit.fields[i].value->span, cq->offset)) {
                cq_walk_expr(cq, e->struct_lit.fields[i].value);
                return;
            }
        }
        cq_walk_path(cq, &e->struct_lit.path, wc_sema_get_expr_sym(cq->sema, e));
        break;
    case WC_EXPR_FIELD:
        cq_walk_expr(cq, e->field.object);
        break;
    case WC_EXPR_INTERP_STR:
        for (usize i = 0; i < e->interp.expr_count; i++) cq_walk_expr(cq, e->interp.exprs[i]);
        break;
    case WC_EXPR_OK:
    case WC_EXPR_ERR:
    case WC_EXPR_RETURN:
    case WC_EXPR_BREAK:
        cq_walk_expr(cq, e->result_val.value);
        break;
    case WC_EXPR_UNARY: cq_walk_expr(cq, e->unary.operand); break;
    case WC_EXPR_BINARY:
        cq_walk_expr(cq, e->binary.lhs);
        cq_walk_expr(cq, e->binary.rhs);
        break;
    case WC_EXPR_INDEX:
        cq_walk_expr(cq, e->index.object);
        cq_walk_expr(cq, e->index.index);
        break;
    case WC_EXPR_TRY: cq_walk_expr(cq, e->try_expr.operand); break;
    case WC_EXPR_CAST:
        cq_walk_expr(cq, e->cast.expr);
        cq_walk_type(cq, e->cast.target);
        break;
    case WC_EXPR_CATCH:
        cq_walk_expr(cq, e->catch_expr.lhs);
        cq_walk_expr(cq, e->catch_expr.fallback);
        break;
    case WC_EXPR_ARRAY_LIT:
        for (usize i = 0; i < e->array_lit.elem_count; i++) cq_walk_expr(cq, e->array_lit.elems[i]);
        break;
    case WC_EXPR_GROUP: cq_walk_expr(cq, e->group.inner); break;
    case WC_EXPR_BLOCK:
    case WC_EXPR_UNSAFE_BLOCK:
        cq_walk_block(cq, &e->block);
        break;
    case WC_EXPR_IF:
        cq_walk_expr(cq, e->if_expr.cond);
        cq_walk_block(cq, &e->if_expr.then_block);
        cq_walk_expr(cq, e->if_expr.else_branch);
        break;
    case WC_EXPR_MATCH:
        cq_walk_expr(cq, e->match_expr.scrutinee);
        for (usize i = 0; i < e->match_expr.arm_count; i++) {
            cq_walk_pat(cq, e->match_expr.arms[i].pat);
            cq_walk_expr(cq, e->match_expr.arms[i].guard);
            cq_walk_expr(cq, e->match_expr.arms[i].body);
        }
        break;
    default: break;
    }
}

static void cq_walk_block(CursorQuery *cq, const WcBlock *b) {
    if (!cq_contains(b->span, cq->offset)) return;
    usize saved_locals = cq->local_count;
    for (usize i = 0; i < b->stmt_count; i++) {
        const WcStmt *s = b->stmts[i];
        if (cq_contains(s->span, cq->offset)) {
            switch (s->kind) {
            case WC_STMT_VAR:
                cq_walk_type(cq, s->var_decl.type);
                cq_walk_expr(cq, s->var_decl.init);
                break;
            case WC_STMT_CONST:
                cq_walk_type(cq, s->const_decl.type);
                cq_walk_expr(cq, s->const_decl.init);
                break;
            case WC_STMT_RETURN: cq_walk_expr(cq, s->ret.value); break;
            case WC_STMT_DEFER:
            case WC_STMT_ERRDEFER:
                cq_walk_expr(cq, s->defer_stmt.body);
                break;
            case WC_STMT_WHILE:
                cq_walk_expr(cq, s->while_stmt.cond);
                cq_walk_block(cq, &s->while_stmt.body);
                break;
            case WC_STMT_FOR:
                cq_walk_expr(cq, s->for_stmt.iter);
                if (s->for_stmt.pat != nullptr && s->for_stmt.pat->kind == WC_PAT_BINDING) {
                    cq_push_local(cq, s->for_stmt.pat->binding.name, s->for_stmt.pat->span);
                }
                cq_walk_block(cq, &s->for_stmt.body);
                break;
            case WC_STMT_LOOP: cq_walk_block(cq, &s->loop_stmt.body); break;
            case WC_STMT_BREAK: cq_walk_expr(cq, s->break_stmt.value); break;
            case WC_STMT_EXPR: cq_walk_expr(cq, s->expr_stmt.expr); break;
            default: break;
            }
            break;
        }
        if (s->span.start <= cq->offset) {
            if (s->kind == WC_STMT_VAR) {
                cq_push_local(cq, s->var_decl.name, s->span);
            } else if (s->kind == WC_STMT_CONST) {
                cq_push_local(cq, s->const_decl.name, s->span);
            }
        }
    }
    cq->local_count = saved_locals;
}

static void cq_walk_fn_item(CursorQuery *cq, const WcItem *item, const WcSymbol *own_sym) {
    cq->enclosing_symbol = item->fn_decl.name;
    usize saved_locals = cq->local_count;
    for (usize p = 0; p < item->fn_decl.param_count; p++) {
        const WcParam *param = &item->fn_decl.params[p];
        cq_walk_type(cq, param->type);
        if (!param->is_self) {
            cq_push_local(cq, param->name, param->span);
        }
    }
    cq_walk_type(cq, item->fn_decl.ret_type);
    if (item->fn_decl.has_body && cq_contains(item->fn_decl.body.span, cq->offset)) {
        cq_walk_block(cq, &item->fn_decl.body);
    } else if (cq->sym == nullptr && !cq->has_local_def && own_sym != nullptr) {
        cq_set_sym(cq, own_sym, item->span);
    }
    cq->local_count = saved_locals;
}

static void run_cursor_query(CursorQuery *cq) {
    if (cq->mod == nullptr || cq->mod->ast == nullptr) return;
    for (usize i = 0; i < cq->mod->ast->item_count; i++) {
        const WcItem *item = cq->mod->ast->items[i];
        if (!cq_contains(item->span, cq->offset)) continue;
        switch (item->kind) {
        case WC_ITEM_FN: {
            const WcSymbol *sym = wc_sema_find_in_module(cq->mod, item->fn_decl.name);
            cq_walk_fn_item(cq, item, sym);
            break;
        }
        case WC_ITEM_IMPL:
            cq_walk_type(cq, item->impl_decl.trait_type);
            cq_walk_type(cq, item->impl_decl.target_type);
            for (usize j = 0; j < item->impl_decl.item_count; j++) {
                const WcItem *m = item->impl_decl.items[j];
                if (m->kind == WC_ITEM_FN && cq_contains(m->span, cq->offset)) {
                    cq_walk_fn_item(cq, m, nullptr);
                }
            }
            break;
        case WC_ITEM_STRUCT:
            for (usize f = 0; f < item->struct_decl.field_count; f++) {
                cq_walk_type(cq, item->struct_decl.fields[f].type);
            }
            if (cq->sym == nullptr) {
                cq_set_sym(cq, wc_sema_find_in_module(cq->mod, item->struct_decl.name), item->span);
            }
            break;
        case WC_ITEM_ENUM:
            for (usize v = 0; v < item->enum_decl.variant_count; v++) {
                for (usize k = 0; k < item->enum_decl.variants[v].tuple_count; k++) {
                    cq_walk_type(cq, item->enum_decl.variants[v].tuple_types[k]);
                }
            }
            if (cq->sym == nullptr) {
                cq_set_sym(cq, wc_sema_find_in_module(cq->mod, item->enum_decl.name), item->span);
            }
            break;
        case WC_ITEM_TYPE_ALIAS:
            cq_walk_type(cq, item->type_alias.target);
            if (cq->sym == nullptr) {
                cq_set_sym(cq, wc_sema_find_in_module(cq->mod, item->type_alias.name), item->span);
            }
            break;
        case WC_ITEM_CONST:
            cq_walk_type(cq, item->const_decl.type);
            cq_walk_expr(cq, item->const_decl.init);
            if (cq->sym == nullptr) {
                cq_set_sym(cq, wc_sema_find_in_module(cq->mod, item->const_decl.name), item->span);
            }
            break;
        case WC_ITEM_TEST:
            cq->enclosing_symbol = item->test_decl.name;
            cq_walk_block(cq, &item->test_decl.body);
            break;
        default:
            break;
        }
    }
}

static const char *sym_kind_label(WcSymKind k) {
    switch (k) {
    case WC_SYM_FN: return "fn";
    case WC_SYM_STRUCT: return "struct";
    case WC_SYM_ENUM: return "enum";
    case WC_SYM_TRAIT: return "trait";
    case WC_SYM_TYPE_ALIAS: return "type";
    case WC_SYM_CONST: return "const";
    case WC_SYM_MODULE: return "module";
    }
    return "symbol";
}

static void render_lsp_hover(const CursorQuery *cq, const WcSourceFile *sf, WcBuf *out) {
    if (cq->sym == nullptr && (cq->best_expr == nullptr || cq->best_type == nullptr)) {
        wc_buf_push_cstr(out, "null");
        return;
    }

    WcBuf md;
    wc_buf_init(&md);
    wc_buf_push_cstr(&md, "```w\n");
    if (cq->sym != nullptr) {
        if (cq->sym->is_pub) wc_buf_push_cstr(&md, "pub ");
        wc_buf_push_cstr(&md, sym_kind_label(cq->sym->kind));
        wc_buf_push_char(&md, ' ');
        if (cq->sym->qualified_name.len > 0) {
            wc_buf_push_str(&md, cq->sym->qualified_name);
        } else {
            wc_buf_push_str(&md, cq->sym->name);
        }
        if (cq->sym->type != nullptr) {
            wc_buf_push_cstr(&md, ": ");
            wc_ty_format(cq->sym->type, &md);
        }
        wc_buf_push_cstr(&md, "\n```");
        if (cq->sym->ast_item != nullptr && cq->sym->ast_item->doc.len > 0) {
            wc_buf_push_cstr(&md, "\n\n");
            wc_buf_push_str(&md, cq->sym->ast_item->doc);
        }
    } else {
        wc_ty_format(cq->best_type, &md);
        wc_buf_push_cstr(&md, "\n```\n\n");
        wc_buf_push_cstr(&md, wc_ty_is_copy(cq->best_type) ? "*Copy type*" : "*Move type*");
    }

    wc_buf_push_cstr(out, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
    wc_buf_push_json_str(out, wc_buf_as_str(&md));
    wc_buf_push_char(out, '}');
    WcSpan rspan = cq->sym != nullptr ? cq->sym_use_span : cq->best_span;
    if (sf != nullptr && rspan.end >= rspan.start) {
        wc_buf_push_cstr(out, ",\"range\":");
        render_lsp_range(sf, rspan, out);
    }
    wc_buf_push_char(out, '}');
    wc_buf_free(&md);
}

static void render_lsp_definition(const CursorQuery *cq, const WcSourceMgr *sources,
                                  const WcSourceFile *fallback_sf, WcBuf *out) {
    WcSpan def_span = {0};
    const WcSourceFile *def_sf = nullptr;

    if (cq->sym != nullptr && !cq->sym->is_builtin) {
        def_span = cq->sym->span;
        def_sf = wc_source_mgr_get(sources, def_span.file_id);
    } else if (cq->has_local_def) {
        def_span = cq->local_def_span;
        def_sf = wc_source_mgr_get(sources, def_span.file_id);
        if (def_sf == nullptr) def_sf = fallback_sf;
    }

    if (def_sf == nullptr) {
        wc_buf_push_cstr(out, "null");
        return;
    }

    WcBuf uri;
    wc_buf_init(&uri);
    format_file_uri(def_sf->path, &uri);
    wc_buf_push_cstr(out, "{\"uri\":");
    wc_buf_push_json_str(out, wc_buf_as_str(&uri));
    wc_buf_push_cstr(out, ",\"range\":");
    render_lsp_range(def_sf, def_span, out);
    wc_buf_push_char(out, '}');
    wc_buf_free(&uri);
}

static const char *normalize_uri(const char *uri) {
    if (strncmp(uri, "file:///", 8) == 0) return uri + 8;
    if (strncmp(uri, "file://", 7) == 0) return uri + 7;
    return uri;
}

static WcOpenDoc *find_or_open_doc(WcServeState *st, const char *uri_raw, const char *new_text,
                                   usize new_len) {
    const char *path = normalize_uri(uri_raw);
    for (usize i = 0; i < st->doc_count; i++) {
        if (strcmp(st->docs[i].uri, path) == 0) {
            if (new_text != nullptr) {
                free(st->docs[i].content);
                st->docs[i].content = (char *)malloc(new_len + 1);
                memcpy(st->docs[i].content, new_text, new_len);
                st->docs[i].content[new_len] = '\0';
                st->docs[i].content_len = new_len;
            }
            return &st->docs[i];
        }
    }

    char *content = nullptr;
    usize clen = 0;
    if (new_text != nullptr) {
        content = (char *)malloc(new_len + 1);
        memcpy(content, new_text, new_len);
        content[new_len] = '\0';
        clen = new_len;
    } else if (!wc_read_file(path, &content, &clen)) {
        return nullptr;
    }

    if (st->doc_count >= st->doc_cap) {
        usize nc = st->doc_cap == 0 ? 8 : st->doc_cap * 2;
        st->docs = (WcOpenDoc *)realloc(st->docs, nc * sizeof(WcOpenDoc));
        st->doc_cap = nc;
    }
    usize plen = strlen(path);
    char *pcopy = (char *)malloc(plen + 1);
    memcpy(pcopy, path, plen + 1);

    WcOpenDoc *doc = &st->docs[st->doc_count++];
    *doc = (WcOpenDoc){
        .uri = pcopy,
        .content = content,
        .content_len = clen,
        .has_baseline = false,
    };
    return doc;
}

static void refresh_doc_baseline(WcOpenDoc *doc) {
    if (doc->has_baseline) {
        wc_query_db_free(&doc->baseline_db);
        doc->has_baseline = false;
    }
    WcSourceMgr sources;
    wc_source_mgr_init(&sources);
    u32 fid = wc_source_mgr_add(&sources, wc_str_from_cstr(doc->uri),
                                (WcStr){.data = doc->content, .len = doc->content_len});
    WcArena arena;
    wc_arena_init(&arena, 64 * 1024);
    WcDiagEngine diags;
    wc_diag_init(&diags, &sources);

    WcModule *ast = wc_parse_file(&arena, wc_source_mgr_get(&sources, fid), &diags);
    WcSemaCtx sema;
    wc_sema_init(&sema, &sources, &diags);
    (void)wc_sema_check_module(&sema, ast);

    wc_query_db_init(&doc->baseline_db);
    wc_query_db_build(&doc->baseline_db, &sema);
    doc->has_baseline = true;

    wc_sema_free(&sema);
    wc_diag_free(&diags);
    wc_arena_free(&arena);
    wc_source_mgr_free(&sources);
}

static void write_rpc_ok(WcStr id_raw, WcStr result_json, WcBuf *out) {
    wc_buf_push_cstr(out, "{\"jsonrpc\":\"2.0\",\"id\":");
    if (id_raw.len > 0) wc_buf_push_str(out, id_raw);
    else wc_buf_push_cstr(out, "null");
    wc_buf_push_cstr(out, ",\"result\":");
    wc_buf_push_str(out, result_json);
    wc_buf_push_char(out, '}');
}

static void write_rpc_err(WcStr id_raw, int code, const char *msg, WcBuf *out) {
    wc_buf_push_cstr(out, "{\"jsonrpc\":\"2.0\",\"id\":");
    if (id_raw.len > 0) wc_buf_push_str(out, id_raw);
    else wc_buf_push_cstr(out, "null");
    wc_buf_printf(out, ",\"error\":{\"code\":%d,\"message\":", code);
    wc_buf_push_json_str(out, wc_str_from_cstr(msg));
    wc_buf_push_cstr(out, "}}");
}

bool wc_serve_handle_request(WcServeState *st, WcStr request_json, WcBuf *out_response) {
    wc_buf_clear(out_response);

    WcStr id_raw = WC_STR_EMPTY;
    bool has_id = extract_json_field_raw(request_json, "id", &id_raw);

    WcBuf method;
    wc_buf_init(&method);
    if (!extract_json_str(request_json, "method", &method)) {
        if (has_id) write_rpc_err(id_raw, -32600, "invalid JSON-RPC request", out_response);
        wc_buf_free(&method);
        return true;
    }

    WcStr params = WC_STR_LIT("{}");
    (void)extract_json_field_raw(request_json, "params", &params);

    const char *m = wc_buf_cstr(&method);

    if (strcmp(m, "exit") == 0) {
        wc_buf_free(&method);
        return false;
    }

    if (strcmp(m, "shutdown") == 0) {
        st->shutdown_requested = true;
        if (has_id) write_rpc_ok(id_raw, WC_STR_LIT("null"), out_response);
        wc_buf_free(&method);
        return true;
    }

    if (strcmp(m, "initialize") == 0) {
        const char *caps =
            "{\"capabilities\":{\"textDocumentSync\":1,\"hoverProvider\":true,"
            "\"definitionProvider\":true,\"wcAgent\":[\"wc/check\",\"wc/querySymbol\","
            "\"wc/querySlice\",\"wc/queryInspect\",\"wc/queryImpact\"]},"
            "\"serverInfo\":{\"name\":\"wc\",\"version\":\"" WC_VERSION "\"}}";
        if (has_id) write_rpc_ok(id_raw, wc_str_from_cstr(caps), out_response);
        wc_buf_free(&method);
        return true;
    }

    if (strcmp(m, "initialized") == 0) {
        wc_buf_free(&method);
        return true; // notification: no response
    }

    if (strcmp(m, "textDocument/didOpen") == 0) {
        WcStr td;
        WcBuf uri, text;
        wc_buf_init(&uri);
        wc_buf_init(&text);
        if (extract_json_field_raw(params, "textDocument", &td) &&
            extract_json_str(td, "uri", &uri) && extract_json_str(td, "text", &text)) {
            WcOpenDoc *doc = find_or_open_doc(st, wc_buf_cstr(&uri), text.data, text.len);
            if (doc) refresh_doc_baseline(doc);
        }
        wc_buf_free(&uri);
        wc_buf_free(&text);
        wc_buf_free(&method);
        return true;
    }

    if (strcmp(m, "textDocument/didChange") == 0) {
        WcStr td;
        WcBuf uri, text;
        wc_buf_init(&uri);
        wc_buf_init(&text);
        if (extract_json_field_raw(params, "textDocument", &td) &&
            extract_json_str(td, "uri", &uri) && extract_did_change_text(params, &text)) {
            WcOpenDoc *doc = find_or_open_doc(st, wc_buf_cstr(&uri), text.data, text.len);
            if (doc) refresh_doc_baseline(doc);
        }
        wc_buf_free(&uri);
        wc_buf_free(&text);
        wc_buf_free(&method);
        return true;
    }

    // --- Extended `wc/agent` & LSP Semantic Queries ---
    WcBuf file_buf;
    wc_buf_init(&file_buf);
    if (!extract_json_str(params, "file", &file_buf)) {
        WcStr td;
        if (extract_json_field_raw(params, "textDocument", &td)) {
            (void)extract_json_str(td, "uri", &file_buf);
        }
    }

    if (strcmp(m, "wc/check") == 0) {
        WcBuf content_buf;
        wc_buf_init(&content_buf);
        bool has_content = extract_json_str(params, "content", &content_buf);
        WcOpenDoc *doc =
            find_or_open_doc(st, wc_buf_cstr(&file_buf), has_content ? content_buf.data : nullptr,
                             has_content ? content_buf.len : 0);
        if (doc == nullptr) {
            write_rpc_err(id_raw, -32001, "could not open file", out_response);
        } else {
            WcSourceMgr sources;
            wc_source_mgr_init(&sources);
            u32 fid = wc_source_mgr_add(&sources, wc_str_from_cstr(doc->uri),
                                        (WcStr){.data = doc->content, .len = doc->content_len});
            WcArena arena;
            wc_arena_init(&arena, 64 * 1024);
            WcDiagEngine diags;
            wc_diag_init(&diags, &sources);
            WcModule *ast = wc_parse_file(&arena, wc_source_mgr_get(&sources, fid), &diags);
            if (diags.error_count == 0) {
                WcSemaCtx sema;
                wc_sema_init(&sema, &sources, &diags);
                (void)wc_sema_check_module(&sema, ast);
                wc_sema_free(&sema);
            }
            WcBuf res;
            wc_buf_init(&res);
            wc_buf_printf(&res, "{\"ok\":%s,\"errors\":%zu,\"warnings\":%zu,\"diagnostics\":",
                          diags.error_count == 0 ? "true" : "false", diags.error_count,
                          diags.warning_count);
            wc_diag_render_json(&diags, &res);
            wc_buf_push_char(&res, '}');
            write_rpc_ok(id_raw, wc_buf_as_str(&res), out_response);
            wc_buf_free(&res);
            wc_diag_free(&diags);
            wc_arena_free(&arena);
            wc_source_mgr_free(&sources);
        }
        wc_buf_free(&content_buf);
    } else if (strcmp(m, "wc/querySymbol") == 0 || strcmp(m, "wc/querySlice") == 0) {
        WcBuf sym_buf;
        wc_buf_init(&sym_buf);
        (void)extract_json_str(params, "symbol", &sym_buf);
        WcOpenDoc *doc = find_or_open_doc(st, wc_buf_cstr(&file_buf), nullptr, 0);
        if (doc == nullptr) {
            write_rpc_err(id_raw, -32001, "could not open file", out_response);
        } else {
            WcSourceMgr sources;
            wc_source_mgr_init(&sources);
            u32 fid = wc_source_mgr_add(&sources, wc_str_from_cstr(doc->uri),
                                        (WcStr){.data = doc->content, .len = doc->content_len});
            WcArena arena;
            wc_arena_init(&arena, 64 * 1024);
            WcDiagEngine diags;
            wc_diag_init(&diags, &sources);
            WcModule *ast = wc_parse_file(&arena, wc_source_mgr_get(&sources, fid), &diags);
            WcSemaCtx sema;
            wc_sema_init(&sema, &sources, &diags);
            (void)wc_sema_check_module(&sema, ast);
            WcQueryDb db;
            wc_query_db_init(&db);
            wc_query_db_build(&db, &sema);

            WcBuf res;
            wc_buf_init(&res);
            if (strcmp(m, "wc/querySymbol") == 0) {
                wc_query_render_symbol_json(&db, wc_buf_as_str(&sym_buf), &res);
            } else {
                wc_query_render_slice_json(&db, &sources, wc_buf_as_str(&sym_buf), &res);
            }
            write_rpc_ok(id_raw, wc_buf_as_str(&res), out_response);

            wc_buf_free(&res);
            wc_query_db_free(&db);
            wc_sema_free(&sema);
            wc_diag_free(&diags);
            wc_arena_free(&arena);
            wc_source_mgr_free(&sources);
        }
        wc_buf_free(&sym_buf);
    } else if (strcmp(m, "wc/queryInspect") == 0 || strcmp(m, "textDocument/hover") == 0 ||
               strcmp(m, "textDocument/definition") == 0) {
        WcOpenDoc *doc = find_or_open_doc(st, wc_buf_cstr(&file_buf), nullptr, 0);
        if (doc == nullptr) {
            write_rpc_err(id_raw, -32001, "could not open file", out_response);
        } else {
            WcSourceMgr sources;
            wc_source_mgr_init(&sources);
            u32 fid = wc_source_mgr_add(&sources, wc_str_from_cstr(doc->uri),
                                        (WcStr){.data = doc->content, .len = doc->content_len});
            const WcSourceFile *sf = wc_source_mgr_get(&sources, fid);
            u32 offset = resolve_request_offset(params, sf);

            WcArena arena;
            wc_arena_init(&arena, 64 * 1024);
            WcDiagEngine diags;
            wc_diag_init(&diags, &sources);
            WcModule *ast = wc_parse_file(&arena, sf, &diags);
            WcSemaCtx sema;
            wc_sema_init(&sema, &sources, &diags);
            WcSemModule *smod = wc_sema_check_module(&sema, ast);

            WcBuf res;
            wc_buf_init(&res);
            if (strcmp(m, "wc/queryInspect") == 0) {
                wc_query_render_inspect_json(&sema, smod, &sources, offset, &res);
            } else {
                CursorQuery cq = {.sema = &sema, .mod = smod, .offset = offset};
                run_cursor_query(&cq);
                if (strcmp(m, "textDocument/hover") == 0) {
                    render_lsp_hover(&cq, sf, &res);
                } else {
                    render_lsp_definition(&cq, &sources, sf, &res);
                }
            }
            write_rpc_ok(id_raw, wc_buf_as_str(&res), out_response);

            wc_buf_free(&res);
            wc_sema_free(&sema);
            wc_diag_free(&diags);
            wc_arena_free(&arena);
            wc_source_mgr_free(&sources);
        }
    } else if (strcmp(m, "wc/queryImpact") == 0) {
        WcBuf proposed;
        wc_buf_init(&proposed);
        bool has_prop = extract_json_str(params, "proposed_content", &proposed);
        WcOpenDoc *doc = find_or_open_doc(st, wc_buf_cstr(&file_buf), nullptr, 0);
        if (doc == nullptr || !has_prop) {
            write_rpc_err(id_raw, -32602, "missing `file` or `proposed_content`", out_response);
        } else {
            if (!doc->has_baseline) {
                refresh_doc_baseline(doc);
            }
            WcBuf res;
            wc_buf_init(&res);
            wc_query_speculative_impact(&doc->baseline_db, doc->uri, wc_buf_as_str(&proposed),
                                        &res);
            write_rpc_ok(id_raw, wc_buf_as_str(&res), out_response);
            wc_buf_free(&res);
        }
        wc_buf_free(&proposed);
    } else {
        if (has_id) write_rpc_err(id_raw, -32601, "method not found", out_response);
    }

    wc_buf_free(&file_buf);
    wc_buf_free(&method);
    return true;
}

static bool starts_with_ci(const char *s, const char *prefix) {
    while (*prefix != '\0') {
        char a = *s++;
        char b = *prefix++;
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

int wc_serve_stdio(void) {
    WcServeState *st = wc_serve_state_new();
    WcBuf line, payload, resp;
    wc_buf_init(&line);
    wc_buf_init(&payload);
    wc_buf_init(&resp);

    for (;;) {
        wc_buf_clear(&line);
        int ch = fgetc(stdin);
        if (ch == EOF) break;
        while (ch != EOF && ch != '\n') {
            if (ch != '\r') wc_buf_push_char(&line, (char)ch);
            ch = fgetc(stdin);
        }
        if (line.len == 0) continue;

        bool lsp_framed = false;
        wc_buf_clear(&payload);

        if (starts_with_ci(wc_buf_cstr(&line), "Content-Length:")) {
            lsp_framed = true;
            usize clen = (usize)strtoull(wc_buf_cstr(&line) + 15, nullptr, 10);
            // Skip remaining headers until empty line
            for (;;) {
                wc_buf_clear(&line);
                ch = fgetc(stdin);
                if (ch == EOF) break;
                while (ch != EOF && ch != '\n') {
                    if (ch != '\r') wc_buf_push_char(&line, (char)ch);
                    ch = fgetc(stdin);
                }
                if (line.len == 0) break;
            }
            wc_buf_reserve(&payload, clen);
            usize got = 0;
            while (got < clen) {
                usize n = fread(payload.data + got, 1, clen - got, stdin);
                if (n == 0) break;
                got += n;
            }
            payload.len = got;
            payload.data[got] = '\0';
        } else {
            wc_buf_push_str(&payload, wc_buf_as_str(&line));
        }

        bool keep_going = wc_serve_handle_request(st, wc_buf_as_str(&payload), &resp);
        if (resp.len > 0) {
            if (lsp_framed) {
                fprintf(stdout, "Content-Length: %zu\r\n\r\n", resp.len);
                fwrite(resp.data, 1, resp.len, stdout);
            } else {
                fwrite(resp.data, 1, resp.len, stdout);
                fputc('\n', stdout);
            }
            fflush(stdout);
        }
        if (!keep_going) break;
    }

    wc_buf_free(&resp);
    wc_buf_free(&payload);
    wc_buf_free(&line);
    wc_serve_state_free(st);
    return 0;
}
