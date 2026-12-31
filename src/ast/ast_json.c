#include "ast/ast.h"

#define PUSH_LIT(buf, lit) wc_buf_push_bytes((buf), (lit), sizeof(lit) - 1)

static void emit_span(WcSpan span, WcBuf *out) {
    wc_buf_printf(out, "{\"start\":%u,\"end\":%u}", span.start, span.end);
}

static void emit_type(const WcType *t, WcBuf *out);
static void emit_expr(const WcExpr *e, WcBuf *out);
static void emit_stmt(const WcStmt *s, WcBuf *out);
static void emit_pat(const WcPat *p, WcBuf *out);
static void emit_block(const WcBlock *b, WcBuf *out);
static void emit_item(const WcItem *item, WcBuf *out);

static void emit_path(const WcPath *path, WcBuf *out) {
    wc_buf_push_cstr(out, "{\"segments\":[");
    for (usize i = 0; i < path->segment_count; i++) {
        if (i > 0) wc_buf_push_char(out, ',');
        wc_buf_push_json_str(out, path->segments[i]);
    }
    wc_buf_push_cstr(out, "]");
    if (path->generic_arg_count > 0) {
        wc_buf_push_cstr(out, ",\"generic_args\":[");
        for (usize i = 0; i < path->generic_arg_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            emit_type(path->generic_args[i], out);
        }
        wc_buf_push_char(out, ']');
    }
    wc_buf_push_char(out, '}');
}

static void emit_type(const WcType *t, WcBuf *out) {
    if (t == nullptr) {
        wc_buf_push_cstr(out, "null");
        return;
    }
    wc_buf_push_char(out, '{');
    switch (t->kind) {
    case WC_TYPE_ERROR:
        wc_buf_push_cstr(out, "\"kind\":\"Error\"");
        break;
    case WC_TYPE_PATH:
        wc_buf_push_cstr(out, "\"kind\":\"Path\",\"path\":");
        emit_path(&t->path, out);
        break;
    case WC_TYPE_REF:
        if (t->ref.is_mut) {
            PUSH_LIT(out, "\"kind\":\"Ref\",\"mut\":true,\"inner\":");
        } else {
            PUSH_LIT(out, "\"kind\":\"Ref\",\"mut\":false,\"inner\":");
        }
        emit_type(t->ref.inner, out);
        break;
    case WC_TYPE_PTR:
        if (t->ptr.is_mut) {
            PUSH_LIT(out, "\"kind\":\"Ptr\",\"mut\":true,\"inner\":");
        } else {
            PUSH_LIT(out, "\"kind\":\"Ptr\",\"mut\":false,\"inner\":");
        }
        emit_type(t->ptr.inner, out);
        break;
    case WC_TYPE_SLICE:
        if (t->slice.is_mut) {
            PUSH_LIT(out, "\"kind\":\"Slice\",\"mut\":true,\"elem\":");
        } else {
            PUSH_LIT(out, "\"kind\":\"Slice\",\"mut\":false,\"elem\":");
        }
        emit_type(t->slice.elem, out);
        break;
    case WC_TYPE_ARRAY:
        wc_buf_push_cstr(out, "\"kind\":\"Array\",\"len\":");
        emit_expr(t->array.len_expr, out);
        wc_buf_push_cstr(out, ",\"elem\":");
        emit_type(t->array.elem, out);
        break;
    case WC_TYPE_OPTION:
        wc_buf_push_cstr(out, "\"kind\":\"Option\",\"inner\":");
        emit_type(t->option.inner, out);
        break;
    case WC_TYPE_ERROR_UNION:
        wc_buf_push_cstr(out, "\"kind\":\"ErrorUnion\",\"ok\":");
        emit_type(t->error_union.ok_type, out);
        wc_buf_push_cstr(out, ",\"err\":");
        emit_type(t->error_union.err_type, out);
        break;
    case WC_TYPE_FN:
        wc_buf_push_cstr(out, "\"kind\":\"Fn\",\"params\":[");
        for (usize i = 0; i < t->fn_type.param_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            emit_type(t->fn_type.params[i], out);
        }
        wc_buf_push_cstr(out, "],\"ret\":");
        emit_type(t->fn_type.ret_type, out);
        break;
    }
    wc_buf_push_cstr(out, ",\"span\":");
    emit_span(t->span, out);
    wc_buf_push_char(out, '}');
}

static void emit_pat(const WcPat *p, WcBuf *out) {
    if (p == nullptr) {
        wc_buf_push_cstr(out, "null");
        return;
    }
    wc_buf_push_char(out, '{');
    switch (p->kind) {
    case WC_PAT_ERROR:
        wc_buf_push_cstr(out, "\"kind\":\"Error\"");
        break;
    case WC_PAT_WILDCARD:
        wc_buf_push_cstr(out, "\"kind\":\"Wildcard\"");
        break;
    case WC_PAT_BINDING:
        if (p->binding.is_mut) {
            PUSH_LIT(out, "\"kind\":\"Binding\",\"mut\":true,\"name\":");
        } else {
            PUSH_LIT(out, "\"kind\":\"Binding\",\"mut\":false,\"name\":");
        }
        wc_buf_push_json_str(out, p->binding.name);
        break;
    case WC_PAT_LITERAL:
        wc_buf_push_cstr(out, "\"kind\":\"Literal\",\"expr\":");
        emit_expr(p->literal.expr, out);
        break;
    case WC_PAT_PATH:
        wc_buf_push_cstr(out, "\"kind\":\"Path\",\"path\":");
        emit_path(&p->path.path, out);
        if (p->path.has_parens) {
            wc_buf_push_cstr(out, ",\"args\":[");
            for (usize i = 0; i < p->path.arg_count; i++) {
                if (i > 0) wc_buf_push_char(out, ',');
                emit_pat(p->path.args[i], out);
            }
            wc_buf_push_char(out, ']');
        }
        break;
    case WC_PAT_RANGE:
        if (p->range.inclusive) {
            PUSH_LIT(out, "\"kind\":\"Range\",\"inclusive\":true,\"start\":");
        } else {
            PUSH_LIT(out, "\"kind\":\"Range\",\"inclusive\":false,\"start\":");
        }
        emit_expr(p->range.start, out);
        wc_buf_push_cstr(out, ",\"end\":");
        emit_expr(p->range.end, out);
        break;
    case WC_PAT_OR:
        wc_buf_push_cstr(out, "\"kind\":\"Or\",\"alts\":[");
        for (usize i = 0; i < p->or_pat.alt_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            emit_pat(p->or_pat.alts[i], out);
        }
        wc_buf_push_char(out, ']');
        break;
    }
    wc_buf_push_cstr(out, ",\"span\":");
    emit_span(p->span, out);
    wc_buf_push_char(out, '}');
}

static void emit_block(const WcBlock *b, WcBuf *out) {
    wc_buf_push_cstr(out, "{\"stmts\":[");
    for (usize i = 0; i < b->stmt_count; i++) {
        if (i > 0) wc_buf_push_char(out, ',');
        emit_stmt(b->stmts[i], out);
    }
    wc_buf_push_cstr(out, "],\"span\":");
    emit_span(b->span, out);
    wc_buf_push_char(out, '}');
}

static void emit_expr(const WcExpr *e, WcBuf *out) {
    if (e == nullptr) {
        wc_buf_push_cstr(out, "null");
        return;
    }
    wc_buf_push_char(out, '{');
    switch (e->kind) {
    case WC_EXPR_ERROR:
        wc_buf_push_cstr(out, "\"kind\":\"Error\"");
        break;
    case WC_EXPR_INT:
        wc_buf_push_cstr(out, "\"kind\":\"Int\",\"value\":");
        wc_buf_push_json_str(out, e->lit);
        break;
    case WC_EXPR_FLOAT:
        wc_buf_push_cstr(out, "\"kind\":\"Float\",\"value\":");
        wc_buf_push_json_str(out, e->lit);
        break;
    case WC_EXPR_CHAR:
        wc_buf_push_cstr(out, "\"kind\":\"Char\",\"value\":");
        wc_buf_push_json_str(out, e->lit);
        break;
    case WC_EXPR_STRING:
        wc_buf_push_cstr(out, "\"kind\":\"String\",\"value\":");
        wc_buf_push_json_str(out, e->lit);
        break;
    case WC_EXPR_RAW_STRING:
        wc_buf_push_cstr(out, "\"kind\":\"RawString\",\"value\":");
        wc_buf_push_json_str(out, e->lit);
        break;
    case WC_EXPR_INTERP_STR:
        wc_buf_push_cstr(out, "\"kind\":\"InterpString\",\"parts\":[");
        for (usize i = 0; i < e->interp.part_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            wc_buf_push_json_str(out, e->interp.parts[i]);
        }
        wc_buf_push_cstr(out, "],\"exprs\":[");
        for (usize i = 0; i < e->interp.expr_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            emit_expr(e->interp.exprs[i], out);
        }
        wc_buf_push_char(out, ']');
        break;
    case WC_EXPR_BOOL:
        if (e->bool_val) {
            PUSH_LIT(out, "\"kind\":\"Bool\",\"value\":true");
        } else {
            PUSH_LIT(out, "\"kind\":\"Bool\",\"value\":false");
        }
        break;
    case WC_EXPR_NONE:
        wc_buf_push_cstr(out, "\"kind\":\"None\"");
        break;
    case WC_EXPR_UNINIT:
        wc_buf_push_cstr(out, "\"kind\":\"Uninit\"");
        break;
    case WC_EXPR_SELF:
        wc_buf_push_cstr(out, "\"kind\":\"Self\"");
        break;
    case WC_EXPR_OK:
        wc_buf_push_cstr(out, "\"kind\":\"Ok\",\"value\":");
        emit_expr(e->result_val.value, out);
        break;
    case WC_EXPR_ERR:
        wc_buf_push_cstr(out, "\"kind\":\"Err\",\"value\":");
        emit_expr(e->result_val.value, out);
        break;
    case WC_EXPR_PATH:
        wc_buf_push_cstr(out, "\"kind\":\"Path\",\"path\":");
        emit_path(&e->path, out);
        break;
    case WC_EXPR_UNARY:
        wc_buf_push_cstr(out, "\"kind\":\"Unary\",\"op\":");
        wc_buf_push_json_str(out, wc_str_from_cstr(wc_unop_str(e->unary.op)));
        wc_buf_push_cstr(out, ",\"operand\":");
        emit_expr(e->unary.operand, out);
        break;
    case WC_EXPR_BINARY:
        wc_buf_push_cstr(out, "\"kind\":\"Binary\",\"op\":");
        wc_buf_push_json_str(out, wc_str_from_cstr(wc_binop_str(e->binary.op)));
        wc_buf_push_cstr(out, ",\"lhs\":");
        emit_expr(e->binary.lhs, out);
        wc_buf_push_cstr(out, ",\"rhs\":");
        emit_expr(e->binary.rhs, out);
        break;
    case WC_EXPR_CALL:
        wc_buf_push_cstr(out, "\"kind\":\"Call\",\"callee\":");
        emit_expr(e->call.callee, out);
        wc_buf_push_cstr(out, ",\"args\":[");
        for (usize i = 0; i < e->call.arg_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            emit_expr(e->call.args[i], out);
        }
        wc_buf_push_char(out, ']');
        break;
    case WC_EXPR_FIELD:
        wc_buf_push_cstr(out, "\"kind\":\"Field\",\"object\":");
        emit_expr(e->field.object, out);
        wc_buf_push_cstr(out, ",\"field\":");
        wc_buf_push_json_str(out, e->field.field);
        break;
    case WC_EXPR_INDEX:
        wc_buf_push_cstr(out, "\"kind\":\"Index\",\"object\":");
        emit_expr(e->index.object, out);
        wc_buf_push_cstr(out, ",\"index\":");
        emit_expr(e->index.index, out);
        break;
    case WC_EXPR_TRY:
        wc_buf_push_cstr(out, "\"kind\":\"Try\",\"operand\":");
        emit_expr(e->try_expr.operand, out);
        break;
    case WC_EXPR_CAST:
        wc_buf_push_cstr(out, "\"kind\":\"Cast\",\"expr\":");
        emit_expr(e->cast.expr, out);
        wc_buf_push_cstr(out, ",\"target\":");
        emit_type(e->cast.target, out);
        break;
    case WC_EXPR_CATCH:
        wc_buf_push_cstr(out, "\"kind\":\"Catch\",\"lhs\":");
        emit_expr(e->catch_expr.lhs, out);
        if (e->catch_expr.err_binding.len > 0) {
            wc_buf_push_cstr(out, ",\"binding\":");
            wc_buf_push_json_str(out, e->catch_expr.err_binding);
        }
        wc_buf_push_cstr(out, ",\"fallback\":");
        emit_expr(e->catch_expr.fallback, out);
        break;
    case WC_EXPR_STRUCT_LIT:
        wc_buf_push_cstr(out, "\"kind\":\"StructLit\",\"path\":");
        emit_path(&e->struct_lit.path, out);
        wc_buf_push_cstr(out, ",\"fields\":[");
        for (usize i = 0; i < e->struct_lit.field_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            wc_buf_push_cstr(out, "{\"name\":");
            wc_buf_push_json_str(out, e->struct_lit.fields[i].name);
            wc_buf_push_cstr(out, ",\"value\":");
            emit_expr(e->struct_lit.fields[i].value, out);
            wc_buf_push_char(out, '}');
        }
        wc_buf_push_char(out, ']');
        break;
    case WC_EXPR_ARRAY_LIT:
        wc_buf_push_cstr(out, "\"kind\":\"ArrayLit\",\"elems\":[");
        for (usize i = 0; i < e->array_lit.elem_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            emit_expr(e->array_lit.elems[i], out);
        }
        wc_buf_push_char(out, ']');
        break;
    case WC_EXPR_GROUP:
        wc_buf_push_cstr(out, "\"kind\":\"Group\",\"inner\":");
        emit_expr(e->group.inner, out);
        break;
    case WC_EXPR_BLOCK:
        wc_buf_push_cstr(out, "\"kind\":\"Block\",\"block\":");
        emit_block(&e->block, out);
        break;
    case WC_EXPR_UNSAFE_BLOCK:
        wc_buf_push_cstr(out, "\"kind\":\"UnsafeBlock\",\"block\":");
        emit_block(&e->block, out);
        break;
    case WC_EXPR_IF:
        wc_buf_push_cstr(out, "\"kind\":\"If\",\"cond\":");
        emit_expr(e->if_expr.cond, out);
        wc_buf_push_cstr(out, ",\"then\":");
        emit_block(&e->if_expr.then_block, out);
        wc_buf_push_cstr(out, ",\"else\":");
        emit_expr(e->if_expr.else_branch, out);
        break;
    case WC_EXPR_MATCH:
        wc_buf_push_cstr(out, "\"kind\":\"Match\",\"scrutinee\":");
        emit_expr(e->match_expr.scrutinee, out);
        wc_buf_push_cstr(out, ",\"arms\":[");
        for (usize i = 0; i < e->match_expr.arm_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            const WcMatchArm *a = &e->match_expr.arms[i];
            wc_buf_push_cstr(out, "{\"pat\":");
            emit_pat(a->pat, out);
            if (a->guard != nullptr) {
                wc_buf_push_cstr(out, ",\"guard\":");
                emit_expr(a->guard, out);
            }
            wc_buf_push_cstr(out, ",\"body\":");
            emit_expr(a->body, out);
            wc_buf_push_char(out, '}');
        }
        wc_buf_push_char(out, ']');
        break;
    case WC_EXPR_RETURN:
        wc_buf_push_cstr(out, "\"kind\":\"Return\",\"value\":");
        emit_expr(e->result_val.value, out);
        break;
    case WC_EXPR_BREAK:
        wc_buf_push_cstr(out, "\"kind\":\"Break\",\"value\":");
        emit_expr(e->result_val.value, out);
        break;
    case WC_EXPR_CONTINUE:
        wc_buf_push_cstr(out, "\"kind\":\"Continue\"");
        break;
    }
    wc_buf_push_cstr(out, ",\"span\":");
    emit_span(e->span, out);
    wc_buf_push_char(out, '}');
}

static void emit_stmt(const WcStmt *s, WcBuf *out) {
    if (s == nullptr) {
        wc_buf_push_cstr(out, "null");
        return;
    }
    wc_buf_push_char(out, '{');
    switch (s->kind) {
    case WC_STMT_ERROR:
        wc_buf_push_cstr(out, "\"kind\":\"Error\"");
        break;
    case WC_STMT_VAR:
        if (s->var_decl.is_mut) {
            PUSH_LIT(out, "\"kind\":\"Var\",\"mut\":true,\"name\":");
        } else {
            PUSH_LIT(out, "\"kind\":\"Var\",\"mut\":false,\"name\":");
        }
        wc_buf_push_json_str(out, s->var_decl.name);
        wc_buf_push_cstr(out, ",\"type\":");
        emit_type(s->var_decl.type, out);
        wc_buf_push_cstr(out, ",\"init\":");
        emit_expr(s->var_decl.init, out);
        break;
    case WC_STMT_CONST:
        wc_buf_push_cstr(out, "\"kind\":\"Const\",\"name\":");
        wc_buf_push_json_str(out, s->const_decl.name);
        wc_buf_push_cstr(out, ",\"type\":");
        emit_type(s->const_decl.type, out);
        wc_buf_push_cstr(out, ",\"init\":");
        emit_expr(s->const_decl.init, out);
        break;
    case WC_STMT_RETURN:
        wc_buf_push_cstr(out, "\"kind\":\"Return\",\"value\":");
        emit_expr(s->ret.value, out);
        break;
    case WC_STMT_DEFER:
        wc_buf_push_cstr(out, "\"kind\":\"Defer\",\"body\":");
        emit_expr(s->defer_stmt.body, out);
        break;
    case WC_STMT_ERRDEFER:
        wc_buf_push_cstr(out, "\"kind\":\"ErrDefer\",\"body\":");
        emit_expr(s->defer_stmt.body, out);
        break;
    case WC_STMT_WHILE:
        wc_buf_push_cstr(out, "\"kind\":\"While\",\"cond\":");
        emit_expr(s->while_stmt.cond, out);
        wc_buf_push_cstr(out, ",\"body\":");
        emit_block(&s->while_stmt.body, out);
        break;
    case WC_STMT_FOR:
        wc_buf_push_cstr(out, "\"kind\":\"For\",\"pat\":");
        emit_pat(s->for_stmt.pat, out);
        wc_buf_push_cstr(out, ",\"iter\":");
        emit_expr(s->for_stmt.iter, out);
        wc_buf_push_cstr(out, ",\"body\":");
        emit_block(&s->for_stmt.body, out);
        break;
    case WC_STMT_LOOP:
        wc_buf_push_cstr(out, "\"kind\":\"Loop\",\"body\":");
        emit_block(&s->loop_stmt.body, out);
        break;
    case WC_STMT_BREAK:
        wc_buf_push_cstr(out, "\"kind\":\"Break\",\"value\":");
        emit_expr(s->break_stmt.value, out);
        break;
    case WC_STMT_CONTINUE:
        wc_buf_push_cstr(out, "\"kind\":\"Continue\"");
        break;
    case WC_STMT_EXPR:
        wc_buf_push_cstr(out, "\"kind\":\"Expr\",\"expr\":");
        emit_expr(s->expr_stmt.expr, out);
        break;
    }
    wc_buf_push_cstr(out, ",\"span\":");
    emit_span(s->span, out);
    wc_buf_push_char(out, '}');
}

static void emit_str_array(const WcStr *arr, usize count, WcBuf *out) {
    wc_buf_push_char(out, '[');
    for (usize i = 0; i < count; i++) {
        if (i > 0) wc_buf_push_char(out, ',');
        wc_buf_push_json_str(out, arr[i]);
    }
    wc_buf_push_char(out, ']');
}

static void emit_item(const WcItem *item, WcBuf *out) {
    if (item == nullptr) {
        PUSH_LIT(out, "null");
        return;
    }
    wc_buf_push_char(out, '{');
    switch (item->kind) {
    case WC_ITEM_ERROR:
        wc_buf_push_cstr(out, "\"kind\":\"Error\"");
        break;
    case WC_ITEM_IMPORT:
        wc_buf_push_cstr(out, "\"kind\":\"Import\",\"segments\":");
        emit_str_array(item->import_decl.segments, item->import_decl.segment_count, out);
        if (item->import_decl.selective_count > 0) {
            wc_buf_push_cstr(out, ",\"selective\":");
            emit_str_array(item->import_decl.selective, item->import_decl.selective_count, out);
        }
        if (item->import_decl.alias.len > 0) {
            wc_buf_push_cstr(out, ",\"alias\":");
            wc_buf_push_json_str(out, item->import_decl.alias);
        }
        break;
    case WC_ITEM_FN:
        wc_buf_push_cstr(out, "\"kind\":\"Fn\",\"name\":");
        wc_buf_push_json_str(out, item->fn_decl.name);
        if (item->fn_decl.extern_abi.len > 0) {
            wc_buf_push_cstr(out, ",\"extern\":");
            wc_buf_push_json_str(out, item->fn_decl.extern_abi);
        }
        if (item->fn_decl.generic_param_count > 0) {
            wc_buf_push_cstr(out, ",\"generic_params\":");
            emit_str_array(item->fn_decl.generic_params, item->fn_decl.generic_param_count, out);
        }
        wc_buf_push_cstr(out, ",\"params\":[");
        for (usize i = 0; i < item->fn_decl.param_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            const WcParam *p = &item->fn_decl.params[i];
            wc_buf_push_cstr(out, "{\"name\":");
            wc_buf_push_json_str(out, p->name);
            if (p->is_mut || p->self_mut) {
                PUSH_LIT(out, ",\"mut\":true");
            } else {
                PUSH_LIT(out, ",\"mut\":false");
            }
            if (p->is_self) {
                PUSH_LIT(out, ",\"is_self\":true,\"type\":");
            } else {
                PUSH_LIT(out, ",\"is_self\":false,\"type\":");
            }
            emit_type(p->type, out);
            wc_buf_push_char(out, '}');
        }
        wc_buf_push_cstr(out, "],\"ret\":");
        emit_type(item->fn_decl.ret_type, out);
        if (item->fn_decl.has_body) {
            wc_buf_push_cstr(out, ",\"body\":");
            emit_block(&item->fn_decl.body, out);
        }
        break;
    case WC_ITEM_STRUCT:
        wc_buf_push_cstr(out, "\"kind\":\"Struct\",\"name\":");
        wc_buf_push_json_str(out, item->struct_decl.name);
        if (item->struct_decl.generic_param_count > 0) {
            wc_buf_push_cstr(out, ",\"generic_params\":");
            emit_str_array(item->struct_decl.generic_params,
                           item->struct_decl.generic_param_count, out);
        }
        wc_buf_push_cstr(out, ",\"fields\":[");
        for (usize i = 0; i < item->struct_decl.field_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            const WcStructField *f = &item->struct_decl.fields[i];
            if (f->is_pub) {
                PUSH_LIT(out, "{\"pub\":true,\"name\":");
            } else {
                PUSH_LIT(out, "{\"pub\":false,\"name\":");
            }
            wc_buf_push_json_str(out, f->name);
            wc_buf_push_cstr(out, ",\"type\":");
            emit_type(f->type, out);
            wc_buf_push_char(out, '}');
        }
        wc_buf_push_char(out, ']');
        break;
    case WC_ITEM_ENUM:
        wc_buf_push_cstr(out, "\"kind\":\"Enum\",\"name\":");
        wc_buf_push_json_str(out, item->enum_decl.name);
        if (item->enum_decl.generic_param_count > 0) {
            wc_buf_push_cstr(out, ",\"generic_params\":");
            emit_str_array(item->enum_decl.generic_params, item->enum_decl.generic_param_count,
                           out);
        }
        wc_buf_push_cstr(out, ",\"variants\":[");
        for (usize i = 0; i < item->enum_decl.variant_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            const WcEnumVariant *v = &item->enum_decl.variants[i];
            wc_buf_push_cstr(out, "{\"name\":");
            wc_buf_push_json_str(out, v->name);
            if (v->tuple_count > 0) {
                wc_buf_push_cstr(out, ",\"tuple_types\":[");
                for (usize j = 0; j < v->tuple_count; j++) {
                    if (j > 0) wc_buf_push_char(out, ',');
                    emit_type(v->tuple_types[j], out);
                }
                wc_buf_push_char(out, ']');
            }
            if (v->struct_field_count > 0) {
                wc_buf_push_cstr(out, ",\"fields\":[");
                for (usize j = 0; j < v->struct_field_count; j++) {
                    if (j > 0) wc_buf_push_char(out, ',');
                    wc_buf_push_cstr(out, "{\"name\":");
                    wc_buf_push_json_str(out, v->struct_fields[j].name);
                    wc_buf_push_cstr(out, ",\"type\":");
                    emit_type(v->struct_fields[j].type, out);
                    wc_buf_push_char(out, '}');
                }
                wc_buf_push_char(out, ']');
            }
            if (v->discriminant != nullptr) {
                wc_buf_push_cstr(out, ",\"discriminant\":");
                emit_expr(v->discriminant, out);
            }
            wc_buf_push_char(out, '}');
        }
        wc_buf_push_char(out, ']');
        break;
    case WC_ITEM_TRAIT:
        wc_buf_push_cstr(out, "\"kind\":\"Trait\",\"name\":");
        wc_buf_push_json_str(out, item->trait_decl.name);
        wc_buf_push_cstr(out, ",\"methods\":[");
        for (usize i = 0; i < item->trait_decl.method_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            emit_item(item->trait_decl.methods[i], out);
        }
        wc_buf_push_char(out, ']');
        break;
    case WC_ITEM_IMPL:
        wc_buf_push_cstr(out, "\"kind\":\"Impl\"");
        if (item->impl_decl.generic_param_count > 0) {
            wc_buf_push_cstr(out, ",\"generic_params\":");
            emit_str_array(item->impl_decl.generic_params, item->impl_decl.generic_param_count,
                           out);
        }
        if (item->impl_decl.trait_type != nullptr) {
            wc_buf_push_cstr(out, ",\"trait\":");
            emit_type(item->impl_decl.trait_type, out);
        }
        wc_buf_push_cstr(out, ",\"target\":");
        emit_type(item->impl_decl.target_type, out);
        wc_buf_push_cstr(out, ",\"items\":[");
        for (usize i = 0; i < item->impl_decl.item_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            emit_item(item->impl_decl.items[i], out);
        }
        wc_buf_push_char(out, ']');
        break;
    case WC_ITEM_TYPE_ALIAS:
        wc_buf_push_cstr(out, "\"kind\":\"TypeAlias\",\"name\":");
        wc_buf_push_json_str(out, item->type_alias.name);
        wc_buf_push_cstr(out, ",\"target\":");
        emit_type(item->type_alias.target, out);
        break;
    case WC_ITEM_CONST:
        wc_buf_push_cstr(out, "\"kind\":\"Const\",\"name\":");
        wc_buf_push_json_str(out, item->const_decl.name);
        wc_buf_push_cstr(out, ",\"type\":");
        emit_type(item->const_decl.type, out);
        wc_buf_push_cstr(out, ",\"init\":");
        emit_expr(item->const_decl.init, out);
        break;
    case WC_ITEM_TEST:
        wc_buf_push_cstr(out, "\"kind\":\"Test\",\"name\":");
        wc_buf_push_json_str(out, item->test_decl.name);
        wc_buf_push_cstr(out, ",\"body\":");
        emit_block(&item->test_decl.body, out);
        break;
    }

    if (item->is_pub) {
        wc_buf_push_cstr(out, ",\"pub\":true");
    }
    if (item->doc.len > 0) {
        wc_buf_push_cstr(out, ",\"doc\":");
        wc_buf_push_json_str(out, item->doc);
    }
    if (item->attr_count > 0) {
        wc_buf_push_cstr(out, ",\"attrs\":[");
        for (usize i = 0; i < item->attr_count; i++) {
            if (i > 0) wc_buf_push_char(out, ',');
            wc_buf_push_cstr(out, "{\"name\":");
            wc_buf_push_json_str(out, item->attrs[i].name);
            wc_buf_push_cstr(out, ",\"args\":");
            emit_str_array(item->attrs[i].args, item->attrs[i].arg_count, out);
            wc_buf_push_char(out, '}');
        }
        wc_buf_push_char(out, ']');
    }
    wc_buf_push_cstr(out, ",\"span\":");
    emit_span(item->span, out);
    wc_buf_push_char(out, '}');
}

void wc_ast_render_json(const WcModule *mod, const WcSourceMgr *sources, WcBuf *out) {
    if (mod == nullptr || out == nullptr) {
        return;
    }
    const WcSourceFile *f = wc_source_mgr_get(sources, mod->file_id);
    wc_buf_push_cstr(out, "{\"kind\":\"Module\",\"file\":");
    wc_buf_push_json_str(out, f != nullptr ? f->path : WC_STR_EMPTY);
    wc_buf_push_cstr(out, ",\"items\":[");
    for (usize i = 0; i < mod->item_count; i++) {
        if (i > 0) wc_buf_push_char(out, ',');
        emit_item(mod->items[i], out);
    }
    wc_buf_push_cstr(out, "]}");
}
