#include "fmt/fmt.h"

typedef struct WcFormatter {
    WcBuf *out;
    u32 indent;
} WcFormatter;

static void write_indent(WcFormatter *f) {
    static const char SPACES[] =
        "                                                                ";
    usize remaining = (usize)f->indent * 4;
    while (remaining > 0) {
        usize chunk = remaining < (sizeof(SPACES) - 1) ? remaining : (sizeof(SPACES) - 1);
        wc_buf_push_bytes(f->out, SPACES, chunk);
        remaining -= chunk;
    }
}

static void fmt_doc(WcFormatter *f, WcStr doc) {
    if (doc.len == 0) {
        return;
    }
    usize i = 0;
    while (i <= doc.len) {
        usize start = i;
        while (i < doc.len && doc.data[i] != '\n') {
            i++;
        }
        write_indent(f);
        if (i > start) {
            wc_buf_push_cstr(f->out, "/// ");
            wc_buf_push_bytes(f->out, doc.data + start, i - start);
        } else {
            wc_buf_push_cstr(f->out, "///");
        }
        wc_buf_push_char(f->out, '\n');
        if (i == doc.len) {
            break;
        }
        i++;
    }
}

static void fmt_attrs(WcFormatter *f, const WcAttr *attrs, usize count) {
    for (usize i = 0; i < count; i++) {
        write_indent(f);
        wc_buf_push_char(f->out, '@');
        wc_buf_push_str(f->out, attrs[i].name);
        if (attrs[i].arg_count > 0) {
            wc_buf_push_char(f->out, '(');
            for (usize j = 0; j < attrs[i].arg_count; j++) {
                if (j > 0) wc_buf_push_cstr(f->out, ", ");
                wc_buf_push_str(f->out, attrs[i].args[j]);
            }
            wc_buf_push_char(f->out, ')');
        }
        wc_buf_push_char(f->out, '\n');
    }
}

static void fmt_generic_params(WcFormatter *f, const WcStr *params, usize count) {
    if (count == 0) return;
    wc_buf_push_char(f->out, '[');
    for (usize i = 0; i < count; i++) {
        if (i > 0) wc_buf_push_cstr(f->out, ", ");
        wc_buf_push_str(f->out, params[i]);
    }
    wc_buf_push_char(f->out, ']');
}

static void fmt_type(WcFormatter *f, const WcType *t);
static void fmt_expr(WcFormatter *f, const WcExpr *e);
static void fmt_stmt(WcFormatter *f, const WcStmt *s);
static void fmt_pat(WcFormatter *f, const WcPat *p);
static void fmt_block(WcFormatter *f, const WcBlock *b);
static void fmt_item(WcFormatter *f, const WcItem *item);

static void fmt_path(WcFormatter *f, const WcPath *path) {
    for (usize i = 0; i < path->segment_count; i++) {
        if (i > 0) wc_buf_push_cstr(f->out, "::");
        wc_buf_push_str(f->out, path->segments[i]);
    }
    if (path->generic_arg_count > 0) {
        wc_buf_push_char(f->out, '[');
        for (usize i = 0; i < path->generic_arg_count; i++) {
            if (i > 0) wc_buf_push_cstr(f->out, ", ");
            fmt_type(f, path->generic_args[i]);
        }
        wc_buf_push_char(f->out, ']');
    }
}

static void fmt_type(WcFormatter *f, const WcType *t) {
    if (t == nullptr) return;
    switch (t->kind) {
    case WC_TYPE_ERROR:
        wc_buf_push_cstr(f->out, "<error>");
        break;
    case WC_TYPE_PATH:
        fmt_path(f, &t->path);
        break;
    case WC_TYPE_REF:
        wc_buf_push_cstr(f->out, t->ref.is_mut ? "&mut " : "&");
        fmt_type(f, t->ref.inner);
        break;
    case WC_TYPE_PTR:
        wc_buf_push_cstr(f->out, t->ptr.is_mut ? "*mut " : "*");
        fmt_type(f, t->ptr.inner);
        break;
    case WC_TYPE_SLICE:
        wc_buf_push_cstr(f->out, t->slice.is_mut ? "[]mut " : "[]");
        fmt_type(f, t->slice.elem);
        break;
    case WC_TYPE_ARRAY:
        wc_buf_push_char(f->out, '[');
        fmt_expr(f, t->array.len_expr);
        wc_buf_push_char(f->out, ']');
        fmt_type(f, t->array.elem);
        break;
    case WC_TYPE_OPTION:
        wc_buf_push_char(f->out, '?');
        fmt_type(f, t->option.inner);
        break;
    case WC_TYPE_ERROR_UNION:
        if (t->error_union.ok_type != nullptr) {
            fmt_type(f, t->error_union.ok_type);
        }
        wc_buf_push_char(f->out, '!');
        if (t->error_union.err_type != nullptr) {
            fmt_type(f, t->error_union.err_type);
        }
        break;
    case WC_TYPE_FN:
        wc_buf_push_cstr(f->out, "fn(");
        for (usize i = 0; i < t->fn_type.param_count; i++) {
            if (i > 0) wc_buf_push_cstr(f->out, ", ");
            fmt_type(f, t->fn_type.params[i]);
        }
        wc_buf_push_char(f->out, ')');
        if (t->fn_type.ret_type != nullptr) {
            wc_buf_push_cstr(f->out, " -> ");
            fmt_type(f, t->fn_type.ret_type);
        }
        break;
    }
}

static void fmt_pat(WcFormatter *f, const WcPat *p) {
    if (p == nullptr) return;
    switch (p->kind) {
    case WC_PAT_ERROR:
        wc_buf_push_cstr(f->out, "<error>");
        break;
    case WC_PAT_WILDCARD:
        wc_buf_push_char(f->out, '_');
        break;
    case WC_PAT_BINDING:
        if (p->binding.is_mut) wc_buf_push_cstr(f->out, "mut ");
        wc_buf_push_str(f->out, p->binding.name);
        break;
    case WC_PAT_LITERAL:
        fmt_expr(f, p->literal.expr);
        break;
    case WC_PAT_PATH:
        fmt_path(f, &p->path.path);
        if (p->path.has_parens) {
            wc_buf_push_char(f->out, '(');
            for (usize i = 0; i < p->path.arg_count; i++) {
                if (i > 0) wc_buf_push_cstr(f->out, ", ");
                fmt_pat(f, p->path.args[i]);
            }
            wc_buf_push_char(f->out, ')');
        }
        break;
    case WC_PAT_RANGE:
        fmt_expr(f, p->range.start);
        wc_buf_push_cstr(f->out, p->range.inclusive ? "..=" : "..");
        fmt_expr(f, p->range.end);
        break;
    case WC_PAT_OR:
        for (usize i = 0; i < p->or_pat.alt_count; i++) {
            if (i > 0) wc_buf_push_cstr(f->out, " | ");
            fmt_pat(f, p->or_pat.alts[i]);
        }
        break;
    }
}

static void fmt_block(WcFormatter *f, const WcBlock *b) {
    if (b->stmt_count == 0) {
        wc_buf_push_cstr(f->out, "{}");
        return;
    }
    wc_buf_push_cstr(f->out, "{\n");
    f->indent++;
    for (usize i = 0; i < b->stmt_count; i++) {
        write_indent(f);
        fmt_stmt(f, b->stmts[i]);
        wc_buf_push_char(f->out, '\n');
    }
    f->indent--;
    write_indent(f);
    wc_buf_push_char(f->out, '}');
}

static void fmt_expr(WcFormatter *f, const WcExpr *e) {
    if (e == nullptr) return;
    switch (e->kind) {
    case WC_EXPR_ERROR:
        wc_buf_push_cstr(f->out, "<error>");
        break;
    case WC_EXPR_INT:
    case WC_EXPR_FLOAT:
    case WC_EXPR_CHAR:
    case WC_EXPR_STRING:
    case WC_EXPR_RAW_STRING:
        wc_buf_push_str(f->out, e->lit);
        break;
    case WC_EXPR_INTERP_STR:
        wc_buf_push_char(f->out, '"');
        for (usize i = 0; i < e->interp.expr_count; i++) {
            if (i < e->interp.part_count) {
                wc_buf_push_str(f->out, e->interp.parts[i]);
            }
            wc_buf_push_char(f->out, '{');
            fmt_expr(f, e->interp.exprs[i]);
            wc_buf_push_char(f->out, '}');
        }
        if (e->interp.part_count > e->interp.expr_count) {
            wc_buf_push_str(f->out, e->interp.parts[e->interp.expr_count]);
        }
        wc_buf_push_char(f->out, '"');
        break;
    case WC_EXPR_BOOL:
        wc_buf_push_cstr(f->out, e->bool_val ? "true" : "false");
        break;
    case WC_EXPR_NONE:
        wc_buf_push_cstr(f->out, "none");
        break;
    case WC_EXPR_UNINIT:
        wc_buf_push_cstr(f->out, "uninit");
        break;
    case WC_EXPR_SELF:
        wc_buf_push_cstr(f->out, "self");
        break;
    case WC_EXPR_OK:
        if (e->result_val.value != nullptr) {
            wc_buf_push_cstr(f->out, "ok(");
            fmt_expr(f, e->result_val.value);
            wc_buf_push_char(f->out, ')');
        } else {
            wc_buf_push_cstr(f->out, "ok");
        }
        break;
    case WC_EXPR_ERR:
        wc_buf_push_cstr(f->out, "err(");
        fmt_expr(f, e->result_val.value);
        wc_buf_push_char(f->out, ')');
        break;
    case WC_EXPR_PATH:
        fmt_path(f, &e->path);
        break;
    case WC_EXPR_UNARY:
        wc_buf_push_cstr(f->out, wc_unop_str(e->unary.op));
        fmt_expr(f, e->unary.operand);
        break;
    case WC_EXPR_BINARY:
        fmt_expr(f, e->binary.lhs);
        if (e->binary.op == WC_BINOP_RANGE || e->binary.op == WC_BINOP_RANGE_EQ) {
            wc_buf_push_cstr(f->out, wc_binop_str(e->binary.op));
        } else {
            wc_buf_push_char(f->out, ' ');
            wc_buf_push_cstr(f->out, wc_binop_str(e->binary.op));
            wc_buf_push_char(f->out, ' ');
        }
        fmt_expr(f, e->binary.rhs);
        break;
    case WC_EXPR_CALL:
        fmt_expr(f, e->call.callee);
        wc_buf_push_char(f->out, '(');
        for (usize i = 0; i < e->call.arg_count; i++) {
            if (i > 0) wc_buf_push_cstr(f->out, ", ");
            fmt_expr(f, e->call.args[i]);
        }
        wc_buf_push_char(f->out, ')');
        break;
    case WC_EXPR_FIELD:
        fmt_expr(f, e->field.object);
        wc_buf_push_char(f->out, '.');
        wc_buf_push_str(f->out, e->field.field);
        break;
    case WC_EXPR_INDEX:
        fmt_expr(f, e->index.object);
        wc_buf_push_char(f->out, '[');
        fmt_expr(f, e->index.index);
        wc_buf_push_char(f->out, ']');
        break;
    case WC_EXPR_TRY:
        fmt_expr(f, e->try_expr.operand);
        wc_buf_push_char(f->out, '?');
        break;
    case WC_EXPR_CAST:
        fmt_expr(f, e->cast.expr);
        wc_buf_push_cstr(f->out, " as ");
        fmt_type(f, e->cast.target);
        break;
    case WC_EXPR_CATCH:
        fmt_expr(f, e->catch_expr.lhs);
        wc_buf_push_cstr(f->out, " catch ");
        if (e->catch_expr.err_binding.len > 0) {
            wc_buf_push_char(f->out, '|');
            wc_buf_push_str(f->out, e->catch_expr.err_binding);
            wc_buf_push_cstr(f->out, "| ");
        }
        fmt_expr(f, e->catch_expr.fallback);
        break;
    case WC_EXPR_STRUCT_LIT:
        fmt_path(f, &e->struct_lit.path);
        if (e->struct_lit.field_count == 0) {
            wc_buf_push_cstr(f->out, " {}");
        } else {
            wc_buf_push_cstr(f->out, " { ");
            for (usize i = 0; i < e->struct_lit.field_count; i++) {
                if (i > 0) wc_buf_push_cstr(f->out, ", ");
                wc_buf_push_str(f->out, e->struct_lit.fields[i].name);
                if (e->struct_lit.fields[i].value != nullptr) {
                    wc_buf_push_cstr(f->out, ": ");
                    fmt_expr(f, e->struct_lit.fields[i].value);
                }
            }
            wc_buf_push_cstr(f->out, " }");
        }
        break;
    case WC_EXPR_ARRAY_LIT:
        wc_buf_push_char(f->out, '[');
        for (usize i = 0; i < e->array_lit.elem_count; i++) {
            if (i > 0) wc_buf_push_cstr(f->out, ", ");
            fmt_expr(f, e->array_lit.elems[i]);
        }
        wc_buf_push_char(f->out, ']');
        break;
    case WC_EXPR_GROUP:
        wc_buf_push_char(f->out, '(');
        fmt_expr(f, e->group.inner);
        wc_buf_push_char(f->out, ')');
        break;
    case WC_EXPR_BLOCK:
        fmt_block(f, &e->block);
        break;
    case WC_EXPR_UNSAFE_BLOCK:
        wc_buf_push_cstr(f->out, "unsafe ");
        fmt_block(f, &e->block);
        break;
    case WC_EXPR_IF:
        wc_buf_push_cstr(f->out, "if ");
        fmt_expr(f, e->if_expr.cond);
        wc_buf_push_char(f->out, ' ');
        fmt_block(f, &e->if_expr.then_block);
        if (e->if_expr.else_branch != nullptr) {
            wc_buf_push_cstr(f->out, " else ");
            fmt_expr(f, e->if_expr.else_branch);
        }
        break;
    case WC_EXPR_MATCH:
        wc_buf_push_cstr(f->out, "match ");
        fmt_expr(f, e->match_expr.scrutinee);
        wc_buf_push_cstr(f->out, " {\n");
        f->indent++;
        for (usize i = 0; i < e->match_expr.arm_count; i++) {
            const WcMatchArm *a = &e->match_expr.arms[i];
            write_indent(f);
            fmt_pat(f, a->pat);
            if (a->guard != nullptr) {
                wc_buf_push_cstr(f->out, " if ");
                fmt_expr(f, a->guard);
            }
            wc_buf_push_cstr(f->out, " => ");
            fmt_expr(f, a->body);
            wc_buf_push_cstr(f->out, ",\n");
        }
        f->indent--;
        write_indent(f);
        wc_buf_push_char(f->out, '}');
        break;
    case WC_EXPR_RETURN:
        wc_buf_push_cstr(f->out, "return");
        if (e->result_val.value != nullptr) {
            wc_buf_push_char(f->out, ' ');
            fmt_expr(f, e->result_val.value);
        }
        break;
    case WC_EXPR_BREAK:
        wc_buf_push_cstr(f->out, "break");
        if (e->result_val.value != nullptr) {
            wc_buf_push_char(f->out, ' ');
            fmt_expr(f, e->result_val.value);
        }
        break;
    case WC_EXPR_CONTINUE:
        wc_buf_push_cstr(f->out, "continue");
        break;
    }
}

static void fmt_stmt(WcFormatter *f, const WcStmt *s) {
    if (s == nullptr) return;
    switch (s->kind) {
    case WC_STMT_ERROR:
        wc_buf_push_cstr(f->out, "<error>");
        break;
    case WC_STMT_VAR:
        wc_buf_push_cstr(f->out, s->var_decl.is_mut ? "var mut " : "var ");
        wc_buf_push_str(f->out, s->var_decl.name);
        if (s->var_decl.type != nullptr) {
            wc_buf_push_cstr(f->out, ": ");
            fmt_type(f, s->var_decl.type);
        }
        if (s->var_decl.init != nullptr) {
            wc_buf_push_cstr(f->out, " = ");
            fmt_expr(f, s->var_decl.init);
        }
        break;
    case WC_STMT_CONST:
        wc_buf_push_cstr(f->out, "const ");
        wc_buf_push_str(f->out, s->const_decl.name);
        if (s->const_decl.type != nullptr) {
            wc_buf_push_cstr(f->out, ": ");
            fmt_type(f, s->const_decl.type);
        }
        wc_buf_push_cstr(f->out, " = ");
        fmt_expr(f, s->const_decl.init);
        break;
    case WC_STMT_RETURN:
        wc_buf_push_cstr(f->out, "return");
        if (s->ret.value != nullptr) {
            wc_buf_push_char(f->out, ' ');
            fmt_expr(f, s->ret.value);
        }
        break;
    case WC_STMT_DEFER:
        wc_buf_push_cstr(f->out, "defer ");
        fmt_expr(f, s->defer_stmt.body);
        break;
    case WC_STMT_ERRDEFER:
        wc_buf_push_cstr(f->out, "errdefer ");
        fmt_expr(f, s->defer_stmt.body);
        break;
    case WC_STMT_WHILE:
        wc_buf_push_cstr(f->out, "while ");
        fmt_expr(f, s->while_stmt.cond);
        wc_buf_push_char(f->out, ' ');
        fmt_block(f, &s->while_stmt.body);
        break;
    case WC_STMT_FOR:
        wc_buf_push_cstr(f->out, "for ");
        fmt_pat(f, s->for_stmt.pat);
        wc_buf_push_cstr(f->out, " in ");
        fmt_expr(f, s->for_stmt.iter);
        wc_buf_push_char(f->out, ' ');
        fmt_block(f, &s->for_stmt.body);
        break;
    case WC_STMT_LOOP:
        wc_buf_push_cstr(f->out, "loop ");
        fmt_block(f, &s->loop_stmt.body);
        break;
    case WC_STMT_BREAK:
        wc_buf_push_cstr(f->out, "break");
        if (s->break_stmt.value != nullptr) {
            wc_buf_push_char(f->out, ' ');
            fmt_expr(f, s->break_stmt.value);
        }
        break;
    case WC_STMT_CONTINUE:
        wc_buf_push_cstr(f->out, "continue");
        break;
    case WC_STMT_EXPR:
        fmt_expr(f, s->expr_stmt.expr);
        break;
    }
}

static void fmt_item(WcFormatter *f, const WcItem *item) {
    if (item == nullptr) return;
    fmt_doc(f, item->doc);
    fmt_attrs(f, item->attrs, item->attr_count);
    write_indent(f);

    if (item->is_pub) {
        wc_buf_push_cstr(f->out, "pub ");
    }

    switch (item->kind) {
    case WC_ITEM_ERROR:
        wc_buf_push_cstr(f->out, "<error>\n");
        break;

    case WC_ITEM_IMPORT:
        wc_buf_push_cstr(f->out, "import ");
        for (usize i = 0; i < item->import_decl.segment_count; i++) {
            if (i > 0) wc_buf_push_cstr(f->out, "::");
            wc_buf_push_str(f->out, item->import_decl.segments[i]);
        }
        if (item->import_decl.selective_count > 0) {
            wc_buf_push_cstr(f->out, "::{");
            for (usize i = 0; i < item->import_decl.selective_count; i++) {
                if (i > 0) wc_buf_push_cstr(f->out, ", ");
                wc_buf_push_str(f->out, item->import_decl.selective[i]);
            }
            wc_buf_push_char(f->out, '}');
        }
        if (item->import_decl.alias.len > 0) {
            wc_buf_push_cstr(f->out, " as ");
            wc_buf_push_str(f->out, item->import_decl.alias);
        }
        wc_buf_push_char(f->out, '\n');
        break;

    case WC_ITEM_FN:
        if (item->fn_decl.extern_abi.len > 0) {
            wc_buf_push_cstr(f->out, "extern \"");
            wc_buf_push_str(f->out, item->fn_decl.extern_abi);
            wc_buf_push_cstr(f->out, "\" ");
        }
        wc_buf_push_cstr(f->out, "fn ");
        wc_buf_push_str(f->out, item->fn_decl.name);
        fmt_generic_params(f, item->fn_decl.generic_params, item->fn_decl.generic_param_count);
        wc_buf_push_char(f->out, '(');
        for (usize i = 0; i < item->fn_decl.param_count; i++) {
            if (i > 0) wc_buf_push_cstr(f->out, ", ");
            const WcParam *p = &item->fn_decl.params[i];
            if (p->is_self) {
                if (p->self_ref) {
                    wc_buf_push_cstr(f->out, p->self_mut ? "&mut self" : "&self");
                } else if (p->type != nullptr) {
                    wc_buf_push_cstr(f->out, "self: ");
                    fmt_type(f, p->type);
                } else {
                    wc_buf_push_cstr(f->out, "self");
                }
            } else {
                if (p->is_mut) wc_buf_push_cstr(f->out, "mut ");
                wc_buf_push_str(f->out, p->name);
                wc_buf_push_cstr(f->out, ": ");
                fmt_type(f, p->type);
            }
        }
        wc_buf_push_char(f->out, ')');
        if (item->fn_decl.ret_type != nullptr) {
            wc_buf_push_cstr(f->out, " -> ");
            fmt_type(f, item->fn_decl.ret_type);
        }
        if (item->fn_decl.has_body) {
            wc_buf_push_char(f->out, ' ');
            fmt_block(f, &item->fn_decl.body);
        }
        wc_buf_push_char(f->out, '\n');
        break;

    case WC_ITEM_STRUCT:
        wc_buf_push_cstr(f->out, "struct ");
        wc_buf_push_str(f->out, item->struct_decl.name);
        fmt_generic_params(f, item->struct_decl.generic_params,
                           item->struct_decl.generic_param_count);
        if (item->struct_decl.field_count == 0) {
            wc_buf_push_cstr(f->out, " {}\n");
            break;
        }
        wc_buf_push_cstr(f->out, " {\n");
        f->indent++;
        for (usize i = 0; i < item->struct_decl.field_count; i++) {
            const WcStructField *fld = &item->struct_decl.fields[i];
            fmt_doc(f, fld->doc);
            write_indent(f);
            if (fld->is_pub) wc_buf_push_cstr(f->out, "pub ");
            wc_buf_push_str(f->out, fld->name);
            wc_buf_push_cstr(f->out, ": ");
            fmt_type(f, fld->type);
            wc_buf_push_cstr(f->out, ",\n");
        }
        f->indent--;
        write_indent(f);
        wc_buf_push_cstr(f->out, "}\n");
        break;

    case WC_ITEM_ENUM:
        wc_buf_push_cstr(f->out, "enum ");
        wc_buf_push_str(f->out, item->enum_decl.name);
        fmt_generic_params(f, item->enum_decl.generic_params,
                           item->enum_decl.generic_param_count);
        if (item->enum_decl.variant_count == 0) {
            wc_buf_push_cstr(f->out, " {}\n");
            break;
        }
        wc_buf_push_cstr(f->out, " {\n");
        f->indent++;
        for (usize i = 0; i < item->enum_decl.variant_count; i++) {
            const WcEnumVariant *v = &item->enum_decl.variants[i];
            fmt_doc(f, v->doc);
            write_indent(f);
            wc_buf_push_str(f->out, v->name);
            if (v->tuple_count > 0) {
                wc_buf_push_char(f->out, '(');
                for (usize j = 0; j < v->tuple_count; j++) {
                    if (j > 0) wc_buf_push_cstr(f->out, ", ");
                    fmt_type(f, v->tuple_types[j]);
                }
                wc_buf_push_char(f->out, ')');
            } else if (v->struct_field_count > 0) {
                wc_buf_push_cstr(f->out, " { ");
                for (usize j = 0; j < v->struct_field_count; j++) {
                    if (j > 0) wc_buf_push_cstr(f->out, ", ");
                    wc_buf_push_str(f->out, v->struct_fields[j].name);
                    wc_buf_push_cstr(f->out, ": ");
                    fmt_type(f, v->struct_fields[j].type);
                }
                wc_buf_push_cstr(f->out, " }");
            } else if (v->discriminant != nullptr) {
                wc_buf_push_cstr(f->out, " = ");
                fmt_expr(f, v->discriminant);
            }
            wc_buf_push_cstr(f->out, ",\n");
        }
        f->indent--;
        write_indent(f);
        wc_buf_push_cstr(f->out, "}\n");
        break;

    case WC_ITEM_TRAIT:
        wc_buf_push_cstr(f->out, "trait ");
        wc_buf_push_str(f->out, item->trait_decl.name);
        fmt_generic_params(f, item->trait_decl.generic_params,
                           item->trait_decl.generic_param_count);
        wc_buf_push_cstr(f->out, " {\n");
        f->indent++;
        for (usize i = 0; i < item->trait_decl.method_count; i++) {
            if (i > 0) wc_buf_push_char(f->out, '\n');
            fmt_item(f, item->trait_decl.methods[i]);
        }
        f->indent--;
        write_indent(f);
        wc_buf_push_cstr(f->out, "}\n");
        break;

    case WC_ITEM_IMPL:
        wc_buf_push_cstr(f->out, "impl");
        fmt_generic_params(f, item->impl_decl.generic_params,
                           item->impl_decl.generic_param_count);
        wc_buf_push_char(f->out, ' ');
        if (item->impl_decl.trait_type != nullptr) {
            fmt_type(f, item->impl_decl.trait_type);
            wc_buf_push_cstr(f->out, " for ");
        }
        fmt_type(f, item->impl_decl.target_type);
        wc_buf_push_cstr(f->out, " {\n");
        f->indent++;
        for (usize i = 0; i < item->impl_decl.item_count; i++) {
            if (i > 0) wc_buf_push_char(f->out, '\n');
            fmt_item(f, item->impl_decl.items[i]);
        }
        f->indent--;
        write_indent(f);
        wc_buf_push_cstr(f->out, "}\n");
        break;

    case WC_ITEM_TYPE_ALIAS:
        wc_buf_push_cstr(f->out, "type ");
        wc_buf_push_str(f->out, item->type_alias.name);
        fmt_generic_params(f, item->type_alias.generic_params,
                           item->type_alias.generic_param_count);
        wc_buf_push_cstr(f->out, " = ");
        fmt_type(f, item->type_alias.target);
        wc_buf_push_char(f->out, '\n');
        break;

    case WC_ITEM_CONST:
        wc_buf_push_cstr(f->out, "const ");
        wc_buf_push_str(f->out, item->const_decl.name);
        if (item->const_decl.type != nullptr) {
            wc_buf_push_cstr(f->out, ": ");
            fmt_type(f, item->const_decl.type);
        }
        wc_buf_push_cstr(f->out, " = ");
        fmt_expr(f, item->const_decl.init);
        wc_buf_push_char(f->out, '\n');
        break;

    case WC_ITEM_TEST:
        wc_buf_push_cstr(f->out, "test \"");
        wc_buf_push_str(f->out, item->test_decl.name);
        wc_buf_push_cstr(f->out, "\" ");
        fmt_block(f, &item->test_decl.body);
        wc_buf_push_char(f->out, '\n');
        break;
    }
}

void wc_fmt_module(const WcModule *mod, WcBuf *out) {
    if (mod == nullptr || out == nullptr) return;
    WcFormatter f = {.out = out, .indent = 0};
    for (usize i = 0; i < mod->item_count; i++) {
        if (i > 0) {
            // Keep consecutive imports grouped without blank lines between them.
            bool both_imports = mod->items[i - 1] != nullptr && mod->items[i] != nullptr &&
                                mod->items[i - 1]->kind == WC_ITEM_IMPORT &&
                                mod->items[i]->kind == WC_ITEM_IMPORT;
            if (!both_imports) {
                wc_buf_push_char(out, '\n');
            }
        }
        fmt_item(&f, mod->items[i]);
    }
}
