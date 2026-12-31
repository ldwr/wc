#include "parse/parser.h"
#include "core/vec.h"

const char *wc_unop_str(WcUnaryOp op) {
    switch (op) {
    case WC_UNOP_NEG: return "-";
    case WC_UNOP_NOT: return "!";
    case WC_UNOP_BITNOT: return "~";
    case WC_UNOP_REF: return "&";
    case WC_UNOP_REF_MUT: return "&mut ";
    case WC_UNOP_DEREF: return "*";
    }
    return "?";
}

const char *wc_binop_str(WcBinOp op) {
    switch (op) {
    case WC_BINOP_ADD: return "+";
    case WC_BINOP_SUB: return "-";
    case WC_BINOP_MUL: return "*";
    case WC_BINOP_DIV: return "/";
    case WC_BINOP_MOD: return "%";
    case WC_BINOP_WRAP_ADD: return "+%";
    case WC_BINOP_WRAP_SUB: return "-%";
    case WC_BINOP_WRAP_MUL: return "*%";
    case WC_BINOP_SHL: return "<<";
    case WC_BINOP_SHR: return ">>";
    case WC_BINOP_BITAND: return "&";
    case WC_BINOP_BITXOR: return "^";
    case WC_BINOP_BITOR: return "|";
    case WC_BINOP_RANGE: return "..";
    case WC_BINOP_RANGE_EQ: return "..=";
    case WC_BINOP_EQ: return "==";
    case WC_BINOP_NEQ: return "!=";
    case WC_BINOP_LT: return "<";
    case WC_BINOP_LTE: return "<=";
    case WC_BINOP_GT: return ">";
    case WC_BINOP_GTE: return ">=";
    case WC_BINOP_AND: return "&&";
    case WC_BINOP_OR: return "||";
    case WC_BINOP_ASSIGN: return "=";
    case WC_BINOP_ADD_ASSIGN: return "+=";
    case WC_BINOP_SUB_ASSIGN: return "-=";
    case WC_BINOP_MUL_ASSIGN: return "*=";
    case WC_BINOP_DIV_ASSIGN: return "/=";
    case WC_BINOP_MOD_ASSIGN: return "%=";
    case WC_BINOP_AND_ASSIGN: return "&=";
    case WC_BINOP_OR_ASSIGN: return "|=";
    case WC_BINOP_XOR_ASSIGN: return "^=";
    case WC_BINOP_SHL_ASSIGN: return "<<=";
    case WC_BINOP_SHR_ASSIGN: return ">>=";
    }
    return "?";
}

// --- Parser Navigation Helpers ---

static inline const WcToken *peek(const WcParser *p, usize offset) {
    usize idx = p->pos + offset;
    if (idx >= p->token_count) {
        return &p->tokens[p->token_count - 1];
    }
    return &p->tokens[idx];
}

static inline const WcToken *cur(const WcParser *p) {
    return peek(p, 0);
}

static inline bool check(const WcParser *p, WcTokenKind kind) {
    return cur(p)->kind == kind;
}

static inline bool at_eof(const WcParser *p) {
    return cur(p)->kind == WC_TOK_EOF;
}

static inline const WcToken *advance(WcParser *p) {
    const WcToken *t = cur(p);
    if (p->pos + 1 < p->token_count) {
        p->pos++;
    }
    return t;
}

static inline bool match_tok(WcParser *p, WcTokenKind kind) {
    if (check(p, kind)) {
        advance(p);
        return true;
    }
    return false;
}

static inline WcSpan span_join(WcSpan a, WcSpan b) {
    return (WcSpan){
        .file_id = a.file_id,
        .start = WC_MIN(a.start, b.start),
        .end = WC_MAX(a.end, b.end),
    };
}

static inline WcSpan prev_span(const WcParser *p) {
    if (p->pos == 0) {
        return cur(p)->span;
    }
    return p->tokens[p->pos - 1].span;
}

static WcDiag *parse_error(WcParser *p, const char *code, WcSpan span, const char *msg) {
    WcDiag *d = wc_diag_emit(p->diags, WC_DIAG_ERROR, code, span, "%s", msg);
    if (p->current_symbol.len > 0) {
        wc_diag_set_symbol(p->diags, d, p->current_symbol);
    }
    return d;
}

static bool expect(WcParser *p, WcTokenKind kind, const char *err_code) {
    if (check(p, kind)) {
        advance(p);
        return true;
    }
    const WcToken *t = cur(p);
    WcDiag *d = wc_diag_emit(p->diags, WC_DIAG_ERROR, err_code, t->span,
                             "expected `%s`, found `%s`", wc_token_kind_name(kind),
                             wc_token_kind_name(t->kind));
    if (p->current_symbol.len > 0) {
        wc_diag_set_symbol(p->diags, d, p->current_symbol);
    }
    return false;
}

static bool expect_ident(WcParser *p, WcStr *out_name) {
    if (check(p, WC_TOK_IDENT)) {
        *out_name = advance(p)->text;
        return true;
    }
    const WcToken *t = cur(p);
    WcDiag *d = wc_diag_emit(p->diags, WC_DIAG_ERROR, "W0101", t->span,
                             "expected identifier, found `%s`", wc_token_kind_name(t->kind));
    if (p->current_symbol.len > 0) {
        wc_diag_set_symbol(p->diags, d, p->current_symbol);
    }
    *out_name = WC_STR_EMPTY;
    return false;
}

// Panic-mode recovery to next top-level item boundary.
static void sync_item(WcParser *p) {
    while (!at_eof(p)) {
        switch (cur(p)->kind) {
        case WC_TOK_KW_IMPORT:
        case WC_TOK_KW_PUB:
        case WC_TOK_KW_FN:
        case WC_TOK_KW_STRUCT:
        case WC_TOK_KW_ENUM:
        case WC_TOK_KW_TRAIT:
        case WC_TOK_KW_IMPL:
        case WC_TOK_KW_TYPE:
        case WC_TOK_KW_CONST:
        case WC_TOK_KW_EXTERN:
        case WC_TOK_KW_TEST:
        case WC_TOK_AT:
        case WC_TOK_DOC_COMMENT:
            return;
        default:
            advance(p);
            break;
        }
    }
}

// Panic-mode recovery inside a block.
static void sync_stmt(WcParser *p) {
    if (!at_eof(p) && !check(p, WC_TOK_RBRACE)) {
        advance(p);
    }
    while (!at_eof(p)) {
        if (check(p, WC_TOK_RBRACE)) {
            return;
        }
        if (check(p, WC_TOK_SEMI)) {
            advance(p);
            return;
        }
        if (cur(p)->newline_before) {
            return;
        }
        advance(p);
    }
}

// Forward declarations
static WcType *parse_type(WcParser *p);
static WcExpr *parse_expr(WcParser *p);
static WcExpr *parse_expr_no_struct(WcParser *p);
static WcStmt *parse_stmt(WcParser *p);
static WcBlock parse_block(WcParser *p);
static WcPat *parse_pat(WcParser *p);
static WcItem *parse_item(WcParser *p);

// --- Generic Parameter & Argument Lists ---

static void parse_generic_params(WcParser *p, WcStr **out_params, usize *out_count) {
    *out_params = nullptr;
    *out_count = 0;
    if (!match_tok(p, WC_TOK_LBRACKET)) {
        return;
    }
    WC_VEC(WcStr) params = WC_VEC_INIT;
    while (!at_eof(p) && !check(p, WC_TOK_RBRACKET)) {
        WcStr name;
        if (expect_ident(p, &name)) {
            WC_VEC_PUSH(&params, name);
        } else {
            break;
        }
        if (!match_tok(p, WC_TOK_COMMA)) {
            break;
        }
    }
    expect(p, WC_TOK_RBRACKET, "W0102");
    WC_VEC_TO_ARENA(p->arena, &params, WcStr, *out_params, *out_count);
}

static bool can_start_type(WcTokenKind k) {
    switch (k) {
    case WC_TOK_IDENT:
    case WC_TOK_AMP:
    case WC_TOK_STAR:
    case WC_TOK_LBRACKET:
    case WC_TOK_QUESTION:
    case WC_TOK_BANG:
    case WC_TOK_KW_FN:
        return true;
    default:
        return false;
    }
}

// --- Path Parsing ---

static WcPath parse_path(WcParser *p, bool allow_generics) {
    WcSpan start_span = cur(p)->span;
    WC_VEC(WcStr) segs = WC_VEC_INIT;
    WC_VEC(WcType *) gargs = WC_VEC_INIT;

    WcStr first;
    if (expect_ident(p, &first)) {
        WC_VEC_PUSH(&segs, first);
    }
    while (match_tok(p, WC_TOK_COLON2)) {
        WcStr next_seg;
        if (expect_ident(p, &next_seg)) {
            WC_VEC_PUSH(&segs, next_seg);
        } else {
            break;
        }
    }

    if (allow_generics && check(p, WC_TOK_LBRACKET) && !cur(p)->newline_before) {
        advance(p);
        while (!at_eof(p) && !check(p, WC_TOK_RBRACKET)) {
            WcType *t = parse_type(p);
            WC_VEC_PUSH(&gargs, t);
            if (!match_tok(p, WC_TOK_COMMA)) {
                break;
            }
        }
        expect(p, WC_TOK_RBRACKET, "W0102");
    }

    WcPath path = {.span = span_join(start_span, prev_span(p))};
    WC_VEC_TO_ARENA(p->arena, &segs, WcStr, path.segments, path.segment_count);
    WC_VEC_TO_ARENA(p->arena, &gargs, WcType *, path.generic_args, path.generic_arg_count);
    return path;
}

// --- Type Parsing ---

static WcType *parse_type_atom(WcParser *p) {
    WcSpan start = cur(p)->span;

    // `!` or `!E` (shorthand for void!std::Error or void!E)
    if (match_tok(p, WC_TOK_BANG)) {
        WcType *t = WC_ARENA_NEW(p->arena, WcType);
        t->kind = WC_TYPE_ERROR_UNION;
        t->error_union.ok_type = nullptr;
        if (!cur(p)->newline_before && can_start_type(cur(p)->kind)) {
            t->error_union.err_type = parse_type_atom(p);
        } else {
            t->error_union.err_type = nullptr;
        }
        t->span = span_join(start, prev_span(p));
        return t;
    }

    // `?T` (option type)
    if (match_tok(p, WC_TOK_QUESTION)) {
        WcType *t = WC_ARENA_NEW(p->arena, WcType);
        t->kind = WC_TYPE_OPTION;
        t->option.inner = parse_type_atom(p);
        t->span = span_join(start, prev_span(p));
        return t;
    }

    // `&T` or `&mut T`
    if (match_tok(p, WC_TOK_AMP)) {
        WcType *t = WC_ARENA_NEW(p->arena, WcType);
        t->kind = WC_TYPE_REF;
        t->ref.is_mut = match_tok(p, WC_TOK_KW_MUT);
        t->ref.inner = parse_type_atom(p);
        t->span = span_join(start, prev_span(p));
        return t;
    }

    // `*T` or `*mut T`
    if (match_tok(p, WC_TOK_STAR)) {
        WcType *t = WC_ARENA_NEW(p->arena, WcType);
        t->kind = WC_TYPE_PTR;
        t->ptr.is_mut = match_tok(p, WC_TOK_KW_MUT);
        t->ptr.inner = parse_type_atom(p);
        t->span = span_join(start, prev_span(p));
        return t;
    }

    // `[]T`, `[]mut T`, or `[N]T`
    if (match_tok(p, WC_TOK_LBRACKET)) {
        if (match_tok(p, WC_TOK_RBRACKET)) {
            WcType *t = WC_ARENA_NEW(p->arena, WcType);
            t->kind = WC_TYPE_SLICE;
            t->slice.is_mut = match_tok(p, WC_TOK_KW_MUT);
            t->slice.elem = parse_type_atom(p);
            t->span = span_join(start, prev_span(p));
            return t;
        }
        WcExpr *len_expr = parse_expr(p);
        expect(p, WC_TOK_RBRACKET, "W0102");
        WcType *t = WC_ARENA_NEW(p->arena, WcType);
        t->kind = WC_TYPE_ARRAY;
        t->array.len_expr = len_expr;
        t->array.elem = parse_type_atom(p);
        t->span = span_join(start, prev_span(p));
        return t;
    }

    // `fn(A, B) -> R`
    if (match_tok(p, WC_TOK_KW_FN)) {
        expect(p, WC_TOK_LPAREN, "W0103");
        WC_VEC(WcType *) params = WC_VEC_INIT;
        while (!at_eof(p) && !check(p, WC_TOK_RPAREN)) {
            WC_VEC_PUSH(&params, parse_type(p));
            if (!match_tok(p, WC_TOK_COMMA)) {
                break;
            }
        }
        expect(p, WC_TOK_RPAREN, "W0103");
        WcType *ret = nullptr;
        if (match_tok(p, WC_TOK_ARROW)) {
            ret = parse_type(p);
        }
        WcType *t = WC_ARENA_NEW(p->arena, WcType);
        t->kind = WC_TYPE_FN;
        WC_VEC_TO_ARENA(p->arena, &params, WcType *, t->fn_type.params, t->fn_type.param_count);
        t->fn_type.ret_type = ret;
        t->span = span_join(start, prev_span(p));
        return t;
    }

    // Path type (`i64`, `str`, `std::mem::Allocator`, `Vec[T]`)
    if (check(p, WC_TOK_IDENT)) {
        WcType *t = WC_ARENA_NEW(p->arena, WcType);
        t->kind = WC_TYPE_PATH;
        t->path = parse_path(p, true);
        t->span = t->path.span;
        return t;
    }

    parse_error(p, "W0104", cur(p)->span, "expected type");
    WcType *err_t = WC_ARENA_NEW(p->arena, WcType);
    err_t->kind = WC_TYPE_ERROR;
    err_t->span = cur(p)->span;
    return err_t;
}

static WcType *parse_type(WcParser *p) {
    WcType *base = parse_type_atom(p);
    // Infix/postfix error union `T!E` or `T!`
    if (!cur(p)->newline_before && match_tok(p, WC_TOK_BANG)) {
        WcType *eu = WC_ARENA_NEW(p->arena, WcType);
        eu->kind = WC_TYPE_ERROR_UNION;
        eu->error_union.ok_type = base;
        if (!cur(p)->newline_before && can_start_type(cur(p)->kind)) {
            eu->error_union.err_type = parse_type_atom(p);
        } else {
            eu->error_union.err_type = nullptr;
        }
        eu->span = span_join(base->span, prev_span(p));
        return eu;
    }
    return base;
}

// --- Pattern Parsing ---

static WcPat *parse_pat_single(WcParser *p) {
    WcSpan start = cur(p)->span;

    // Wildcard `_`
    if (check(p, WC_TOK_IDENT) && wc_str_eq_cstr(cur(p)->text, "_")) {
        advance(p);
        WcPat *pat = WC_ARENA_NEW(p->arena, WcPat);
        pat->kind = WC_PAT_WILDCARD;
        pat->span = start;
        return pat;
    }

    // `mut name`
    if (match_tok(p, WC_TOK_KW_MUT)) {
        WcStr name;
        expect_ident(p, &name);
        WcPat *pat = WC_ARENA_NEW(p->arena, WcPat);
        pat->kind = WC_PAT_BINDING;
        pat->binding.is_mut = true;
        pat->binding.name = name;
        pat->span = span_join(start, prev_span(p));
        return pat;
    }

    // `ok` / `ok(pat)` / `err(pat)`
    if (check(p, WC_TOK_KW_OK) || check(p, WC_TOK_KW_ERR)) {
        WcStr kw = advance(p)->text;
        WcPat *pat = WC_ARENA_NEW(p->arena, WcPat);
        pat->kind = WC_PAT_PATH;
        WcStr *seg = WC_ARENA_NEW(p->arena, WcStr);
        *seg = kw;
        pat->path.path = (WcPath){
            .span = start,
            .segments = seg,
            .segment_count = 1,
            .generic_args = nullptr,
            .generic_arg_count = 0,
        };
        if (match_tok(p, WC_TOK_LPAREN)) {
            pat->path.has_parens = true;
            WC_VEC(WcPat *) args = WC_VEC_INIT;
            while (!at_eof(p) && !check(p, WC_TOK_RPAREN)) {
                WC_VEC_PUSH(&args, parse_pat(p));
                if (!match_tok(p, WC_TOK_COMMA)) {
                    break;
                }
            }
            expect(p, WC_TOK_RPAREN, "W0103");
            WC_VEC_TO_ARENA(p->arena, &args, WcPat *, pat->path.args, pat->path.arg_count);
        }
        pat->span = span_join(start, prev_span(p));
        return pat;
    }

    // Literals & range patterns
    if (check(p, WC_TOK_INT) || check(p, WC_TOK_FLOAT) || check(p, WC_TOK_CHAR) ||
        check(p, WC_TOK_STRING) || check(p, WC_TOK_RAW_STRING) || check(p, WC_TOK_KW_TRUE) ||
        check(p, WC_TOK_KW_FALSE) || check(p, WC_TOK_KW_NONE) || check(p, WC_TOK_MINUS)) {
        WcExpr *lit_expr = WC_ARENA_NEW(p->arena, WcExpr);
        const WcToken *t = advance(p);
        if (t->kind == WC_TOK_MINUS && (check(p, WC_TOK_INT) || check(p, WC_TOK_FLOAT))) {
            const WcToken *num = advance(p);
            WcExpr *inner = WC_ARENA_NEW(p->arena, WcExpr);
            inner->kind = num->kind == WC_TOK_INT ? WC_EXPR_INT : WC_EXPR_FLOAT;
            inner->span = num->span;
            inner->lit = num->text;
            lit_expr->kind = WC_EXPR_UNARY;
            lit_expr->unary.op = WC_UNOP_NEG;
            lit_expr->unary.operand = inner;
            lit_expr->span = span_join(t->span, num->span);
        } else {
            lit_expr->span = t->span;
            switch (t->kind) {
            case WC_TOK_INT: lit_expr->kind = WC_EXPR_INT; lit_expr->lit = t->text; break;
            case WC_TOK_FLOAT: lit_expr->kind = WC_EXPR_FLOAT; lit_expr->lit = t->text; break;
            case WC_TOK_CHAR: lit_expr->kind = WC_EXPR_CHAR; lit_expr->lit = t->text; break;
            case WC_TOK_STRING: lit_expr->kind = WC_EXPR_STRING; lit_expr->lit = t->text; break;
            case WC_TOK_RAW_STRING: lit_expr->kind = WC_EXPR_RAW_STRING; lit_expr->lit = t->text; break;
            case WC_TOK_KW_TRUE: lit_expr->kind = WC_EXPR_BOOL; lit_expr->bool_val = true; break;
            case WC_TOK_KW_FALSE: lit_expr->kind = WC_EXPR_BOOL; lit_expr->bool_val = false; break;
            case WC_TOK_KW_NONE: lit_expr->kind = WC_EXPR_NONE; break;
            default: lit_expr->kind = WC_EXPR_ERROR; break;
            }
        }

        if (check(p, WC_TOK_DOT2) || check(p, WC_TOK_DOT2_EQ)) {
            bool incl = advance(p)->kind == WC_TOK_DOT2_EQ;
            const WcToken *end_tok = advance(p);
            WcExpr *end_expr = WC_ARENA_NEW(p->arena, WcExpr);
            end_expr->span = end_tok->span;
            end_expr->kind = end_tok->kind == WC_TOK_CHAR ? WC_EXPR_CHAR : WC_EXPR_INT;
            end_expr->lit = end_tok->text;
            WcPat *rpat = WC_ARENA_NEW(p->arena, WcPat);
            rpat->kind = WC_PAT_RANGE;
            rpat->range.start = lit_expr;
            rpat->range.end = end_expr;
            rpat->range.inclusive = incl;
            rpat->span = span_join(start, end_tok->span);
            return rpat;
        }

        WcPat *pat = WC_ARENA_NEW(p->arena, WcPat);
        pat->kind = WC_PAT_LITERAL;
        pat->literal.expr = lit_expr;
        pat->span = lit_expr->span;
        return pat;
    }

    // Identifier, path, or enum variant pattern `Enum::Variant(x)`
    if (check(p, WC_TOK_IDENT)) {
        if (peek(p, 1)->kind == WC_TOK_COLON2 || peek(p, 1)->kind == WC_TOK_LPAREN) {
            WcPath path = parse_path(p, false);
            WcPat *pat = WC_ARENA_NEW(p->arena, WcPat);
            pat->kind = WC_PAT_PATH;
            pat->path.path = path;
            if (match_tok(p, WC_TOK_LPAREN)) {
                pat->path.has_parens = true;
                WC_VEC(WcPat *) args = WC_VEC_INIT;
                while (!at_eof(p) && !check(p, WC_TOK_RPAREN)) {
                    WC_VEC_PUSH(&args, parse_pat(p));
                    if (!match_tok(p, WC_TOK_COMMA)) {
                        break;
                    }
                }
                expect(p, WC_TOK_RPAREN, "W0103");
                WC_VEC_TO_ARENA(p->arena, &args, WcPat *, pat->path.args, pat->path.arg_count);
            }
            pat->span = span_join(start, prev_span(p));
            return pat;
        }

        WcStr name = advance(p)->text;
        WcPat *pat = WC_ARENA_NEW(p->arena, WcPat);
        pat->kind = WC_PAT_BINDING;
        pat->binding.is_mut = false;
        pat->binding.name = name;
        pat->span = start;
        return pat;
    }

    parse_error(p, "W0105", cur(p)->span, "expected pattern");
    WcPat *err_p = WC_ARENA_NEW(p->arena, WcPat);
    err_p->kind = WC_PAT_ERROR;
    err_p->span = cur(p)->span;
    return err_p;
}

static WcPat *parse_pat(WcParser *p) {
    WcPat *first = parse_pat_single(p);
    if (!check(p, WC_TOK_PIPE)) {
        return first;
    }
    WC_VEC(WcPat *) alts = WC_VEC_INIT;
    WC_VEC_PUSH(&alts, first);
    while (match_tok(p, WC_TOK_PIPE)) {
        WC_VEC_PUSH(&alts, parse_pat_single(p));
    }
    WcPat *or_p = WC_ARENA_NEW(p->arena, WcPat);
    or_p->kind = WC_PAT_OR;
    WC_VEC_TO_ARENA(p->arena, &alts, WcPat *, or_p->or_pat.alts, or_p->or_pat.alt_count);
    or_p->span = span_join(first->span, prev_span(p));
    return or_p;
}

// --- Expression Parsing (Pratt) ---

static WcExpr *parse_expr_bp(WcParser *p, int min_bp);

static WcExpr *parse_if_expr(WcParser *p) {
    WcSpan start = advance(p)->span; // `if`
    WcExpr *cond = parse_expr_no_struct(p);
    WcBlock then_block = parse_block(p);
    WcExpr *else_branch = nullptr;
    if (match_tok(p, WC_TOK_KW_ELSE)) {
        if (check(p, WC_TOK_KW_IF)) {
            else_branch = parse_if_expr(p);
        } else {
            WcBlock eb = parse_block(p);
            else_branch = WC_ARENA_NEW(p->arena, WcExpr);
            else_branch->kind = WC_EXPR_BLOCK;
            else_branch->block = eb;
            else_branch->span = eb.span;
        }
    }
    WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
    e->kind = WC_EXPR_IF;
    e->if_expr.cond = cond;
    e->if_expr.then_block = then_block;
    e->if_expr.else_branch = else_branch;
    e->span = span_join(start, prev_span(p));
    return e;
}

static WcExpr *parse_match_expr(WcParser *p) {
    WcSpan start = advance(p)->span; // `match`
    WcExpr *scrutinee = parse_expr_no_struct(p);
    expect(p, WC_TOK_LBRACE, "W0106");

    WC_VEC(WcMatchArm) arms = WC_VEC_INIT;
    while (!at_eof(p) && !check(p, WC_TOK_RBRACE)) {
        usize before = p->pos;
        WcSpan arm_start = cur(p)->span;
        WcPat *pat = parse_pat(p);
        WcExpr *guard = nullptr;
        if (match_tok(p, WC_TOK_KW_IF)) {
            guard = parse_expr(p);
        }
        expect(p, WC_TOK_FAT_ARROW, "W0107");
        WcExpr *body = parse_expr(p);
        WcMatchArm arm = {
            .span = span_join(arm_start, prev_span(p)),
            .pat = pat,
            .guard = guard,
            .body = body,
        };
        WC_VEC_PUSH(&arms, arm);
        match_tok(p, WC_TOK_COMMA);
        if (p->pos == before) {
            sync_stmt(p);
            if (p->pos == before && !at_eof(p)) {
                advance(p);
            }
        }
    }
    expect(p, WC_TOK_RBRACE, "W0106");

    WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
    e->kind = WC_EXPR_MATCH;
    e->match_expr.scrutinee = scrutinee;
    WC_VEC_TO_ARENA(p->arena, &arms, WcMatchArm, e->match_expr.arms, e->match_expr.arm_count);
    e->span = span_join(start, prev_span(p));
    return e;
}

static WcExpr *parse_interp_str(WcParser *p) {
    const WcToken *start_tok = advance(p); // WC_TOK_STR_START: `"prefix {`
    WC_VEC(WcStr) parts = WC_VEC_INIT;
    WC_VEC(WcExpr *) exprs = WC_VEC_INIT;

    // Strip leading `"` and trailing `{`
    WcStr first_part = WC_STR_EMPTY;
    if (start_tok->text.len >= 2) {
        first_part = (WcStr){.data = start_tok->text.data + 1, .len = start_tok->text.len - 2};
    }
    WC_VEC_PUSH(&parts, first_part);

    for (;;) {
        usize before = p->pos;
        WcExpr *inner = parse_expr(p);
        WC_VEC_PUSH(&exprs, inner);

        if (check(p, WC_TOK_STR_MID)) {
            const WcToken *mid = advance(p); // `} middle {`
            WcStr mid_part = WC_STR_EMPTY;
            if (mid->text.len >= 2) {
                mid_part = (WcStr){.data = mid->text.data + 1, .len = mid->text.len - 2};
            }
            WC_VEC_PUSH(&parts, mid_part);
            if (p->pos == before && !at_eof(p)) {
                advance(p);
            }
            continue;
        }
        if (check(p, WC_TOK_STR_END)) {
            const WcToken *end = advance(p); // `} suffix"`
            WcStr end_part = WC_STR_EMPTY;
            if (end->text.len >= 2) {
                end_part = (WcStr){.data = end->text.data + 1, .len = end->text.len - 2};
            }
            WC_VEC_PUSH(&parts, end_part);
            break;
        }
        parse_error(p, "W0108", cur(p)->span, "expected closing `}` in interpolated string");
        break;
    }

    WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
    e->kind = WC_EXPR_INTERP_STR;
    WC_VEC_TO_ARENA(p->arena, &parts, WcStr, e->interp.parts, e->interp.part_count);
    WC_VEC_TO_ARENA(p->arena, &exprs, WcExpr *, e->interp.exprs, e->interp.expr_count);
    e->span = span_join(start_tok->span, prev_span(p));
    return e;
}

// Disambiguate `Vec[i64]::new()` (generic path) vs `arr[i]` (index expr).
static bool lookahead_is_generic_path(const WcParser *p) {
    if (!check(p, WC_TOK_LBRACKET) || cur(p)->newline_before) {
        return false;
    }
    // Scan balanced brackets to see if `]` is immediately followed by `::` or `{` (struct lit)
    usize depth = 0;
    usize i = 0;
    for (;;) {
        const WcToken *t = peek(p, i);
        if (t->kind == WC_TOK_EOF) {
            return false;
        }
        if (t->kind == WC_TOK_LBRACKET) {
            depth++;
        } else if (t->kind == WC_TOK_RBRACKET) {
            depth--;
            if (depth == 0) {
                WcTokenKind after = peek(p, i + 1)->kind;
                return after == WC_TOK_COLON2 || (p->allow_struct_lit && after == WC_TOK_LBRACE);
            }
        }
        i++;
    }
}

static WcExpr *parse_primary(WcParser *p) {
    const WcToken *t = cur(p);
    WcSpan start = t->span;

    switch (t->kind) {
    case WC_TOK_INT:
    case WC_TOK_FLOAT:
    case WC_TOK_CHAR:
    case WC_TOK_STRING:
    case WC_TOK_RAW_STRING: {
        advance(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->span = start;
        e->lit = t->text;
        if (t->kind == WC_TOK_INT) e->kind = WC_EXPR_INT;
        else if (t->kind == WC_TOK_FLOAT) e->kind = WC_EXPR_FLOAT;
        else if (t->kind == WC_TOK_CHAR) e->kind = WC_EXPR_CHAR;
        else if (t->kind == WC_TOK_STRING) e->kind = WC_EXPR_STRING;
        else e->kind = WC_EXPR_RAW_STRING;
        return e;
    }

    case WC_TOK_STR_START:
        return parse_interp_str(p);

    case WC_TOK_KW_TRUE:
    case WC_TOK_KW_FALSE: {
        advance(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_BOOL;
        e->bool_val = (t->kind == WC_TOK_KW_TRUE);
        e->span = start;
        return e;
    }

    case WC_TOK_KW_NONE: {
        advance(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_NONE;
        e->span = start;
        return e;
    }

    case WC_TOK_KW_UNINIT: {
        advance(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_UNINIT;
        e->span = start;
        return e;
    }

    case WC_TOK_KW_SELF: {
        advance(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_SELF;
        e->span = start;
        return e;
    }

    case WC_TOK_KW_OK: {
        advance(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_OK;
        if (!cur(p)->newline_before && match_tok(p, WC_TOK_LPAREN)) {
            if (!check(p, WC_TOK_RPAREN)) {
                e->result_val.value = parse_expr(p);
            }
            expect(p, WC_TOK_RPAREN, "W0103");
        }
        e->span = span_join(start, prev_span(p));
        return e;
    }

    case WC_TOK_KW_ERR: {
        advance(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_ERR;
        expect(p, WC_TOK_LPAREN, "W0103");
        e->result_val.value = parse_expr(p);
        expect(p, WC_TOK_RPAREN, "W0103");
        e->span = span_join(start, prev_span(p));
        return e;
    }

    case WC_TOK_IDENT: {
        WC_VEC(WcStr) segs = WC_VEC_INIT;
        WC_VEC(WcType *) gargs = WC_VEC_INIT;
        WC_VEC_PUSH(&segs, advance(p)->text);

        while (match_tok(p, WC_TOK_COLON2)) {
            WcStr seg;
            if (expect_ident(p, &seg)) {
                WC_VEC_PUSH(&segs, seg);
            } else {
                break;
            }
        }

        // Handle `Vec[i64]::new` or `Box[i64] { val: 1 }`
        if (lookahead_is_generic_path(p)) {
            advance(p); // `[`
            while (!at_eof(p) && !check(p, WC_TOK_RBRACKET)) {
                WC_VEC_PUSH(&gargs, parse_type(p));
                if (!match_tok(p, WC_TOK_COMMA)) {
                    break;
                }
            }
            expect(p, WC_TOK_RBRACKET, "W0102");
            while (match_tok(p, WC_TOK_COLON2)) {
                WcStr seg;
                if (expect_ident(p, &seg)) {
                    WC_VEC_PUSH(&segs, seg);
                } else {
                    break;
                }
            }
        }

        WcPath path = {.span = span_join(start, prev_span(p))};
        WC_VEC_TO_ARENA(p->arena, &segs, WcStr, path.segments, path.segment_count);
        WC_VEC_TO_ARENA(p->arena, &gargs, WcType *, path.generic_args, path.generic_arg_count);

        // Struct literal: `Point { x: 1.0, y: 2.0 }`
        if (p->allow_struct_lit && check(p, WC_TOK_LBRACE) && !cur(p)->newline_before) {
            advance(p); // `{`
            WC_VEC(WcStructLitField) fields = WC_VEC_INIT;
            while (!at_eof(p) && !check(p, WC_TOK_RBRACE)) {
                WcSpan fstart = cur(p)->span;
                WcStr fname;
                if (!expect_ident(p, &fname)) {
                    sync_stmt(p);
                    break;
                }
                WcExpr *fval = nullptr;
                if (match_tok(p, WC_TOK_COLON)) {
                    fval = parse_expr(p);
                }
                WcStructLitField f = {
                    .span = span_join(fstart, prev_span(p)),
                    .name = fname,
                    .value = fval,
                };
                WC_VEC_PUSH(&fields, f);
                if (!match_tok(p, WC_TOK_COMMA)) {
                    break;
                }
            }
            expect(p, WC_TOK_RBRACE, "W0106");
            WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
            e->kind = WC_EXPR_STRUCT_LIT;
            e->struct_lit.path = path;
            WC_VEC_TO_ARENA(p->arena, &fields, WcStructLitField, e->struct_lit.fields,
                            e->struct_lit.field_count);
            e->span = span_join(start, prev_span(p));
            return e;
        }

        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_PATH;
        e->path = path;
        e->span = path.span;
        return e;
    }

    case WC_TOK_LPAREN: {
        advance(p);
        WcExpr *inner = parse_expr(p);
        expect(p, WC_TOK_RPAREN, "W0103");
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_GROUP;
        e->group.inner = inner;
        e->span = span_join(start, prev_span(p));
        return e;
    }

    case WC_TOK_LBRACKET: {
        advance(p);
        WC_VEC(WcExpr *) elems = WC_VEC_INIT;
        while (!at_eof(p) && !check(p, WC_TOK_RBRACKET)) {
            WC_VEC_PUSH(&elems, parse_expr(p));
            if (!match_tok(p, WC_TOK_COMMA)) {
                break;
            }
        }
        expect(p, WC_TOK_RBRACKET, "W0102");
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_ARRAY_LIT;
        WC_VEC_TO_ARENA(p->arena, &elems, WcExpr *, e->array_lit.elems, e->array_lit.elem_count);
        e->span = span_join(start, prev_span(p));
        return e;
    }

    case WC_TOK_LBRACE: {
        WcBlock b = parse_block(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_BLOCK;
        e->block = b;
        e->span = b.span;
        return e;
    }

    case WC_TOK_KW_UNSAFE: {
        advance(p);
        WcBlock b = parse_block(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_UNSAFE_BLOCK;
        e->block = b;
        e->span = span_join(start, b.span);
        return e;
    }

    case WC_TOK_KW_IF:
        return parse_if_expr(p);

    case WC_TOK_KW_MATCH:
        return parse_match_expr(p);

    case WC_TOK_KW_RETURN: {
        advance(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_RETURN;
        if (!at_eof(p) && !check(p, WC_TOK_RBRACE) && !check(p, WC_TOK_COMMA) &&
            !check(p, WC_TOK_SEMI) && !cur(p)->newline_before) {
            e->result_val.value = parse_expr(p);
        }
        e->span = span_join(start, prev_span(p));
        return e;
    }

    case WC_TOK_KW_BREAK: {
        advance(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_BREAK;
        if (!at_eof(p) && !check(p, WC_TOK_RBRACE) && !check(p, WC_TOK_COMMA) &&
            !check(p, WC_TOK_SEMI) && !cur(p)->newline_before) {
            e->result_val.value = parse_expr(p);
        }
        e->span = span_join(start, prev_span(p));
        return e;
    }

    case WC_TOK_KW_CONTINUE: {
        advance(p);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_CONTINUE;
        e->span = start;
        return e;
    }

    // Prefix unary operators
    case WC_TOK_MINUS:
    case WC_TOK_BANG:
    case WC_TOK_TILDE:
    case WC_TOK_AMP:
    case WC_TOK_STAR: {
        WcTokenKind op_tok = advance(p)->kind;
        WcUnaryOp op = WC_UNOP_NEG;
        if (op_tok == WC_TOK_MINUS) op = WC_UNOP_NEG;
        else if (op_tok == WC_TOK_BANG) op = WC_UNOP_NOT;
        else if (op_tok == WC_TOK_TILDE) op = WC_UNOP_BITNOT;
        else if (op_tok == WC_TOK_STAR) op = WC_UNOP_DEREF;
        else if (op_tok == WC_TOK_AMP) {
            op = match_tok(p, WC_TOK_KW_MUT) ? WC_UNOP_REF_MUT : WC_UNOP_REF;
        }
        WcExpr *operand = parse_expr_bp(p, 25);
        WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
        e->kind = WC_EXPR_UNARY;
        e->unary.op = op;
        e->unary.operand = operand;
        e->span = span_join(start, operand->span);
        return e;
    }

    default: {
        WcDiag *d = wc_diag_emit(p->diags, WC_DIAG_ERROR, "W0109", t->span,
                                 "expected expression, found `%s`", wc_token_kind_name(t->kind));
        if (p->current_symbol.len > 0) {
            wc_diag_set_symbol(p->diags, d, p->current_symbol);
        }
        if (!at_eof(p) && !check(p, WC_TOK_RBRACE) && !check(p, WC_TOK_RPAREN) &&
            !check(p, WC_TOK_RBRACKET)) {
            advance(p);
        }
        WcExpr *err_e = WC_ARENA_NEW(p->arena, WcExpr);
        err_e->kind = WC_EXPR_ERROR;
        err_e->span = start;
        return err_e;
    }
    }
}

static bool token_to_binop(WcTokenKind k, WcBinOp *out_op, int *out_lbp, int *out_rbp) {
    switch (k) {
    // Assignments (right-associative, lowest precedence)
    case WC_TOK_EQ:         *out_op = WC_BINOP_ASSIGN;     *out_lbp = 2; *out_rbp = 1; return true;
    case WC_TOK_PLUS_EQ:    *out_op = WC_BINOP_ADD_ASSIGN; *out_lbp = 2; *out_rbp = 1; return true;
    case WC_TOK_MINUS_EQ:   *out_op = WC_BINOP_SUB_ASSIGN; *out_lbp = 2; *out_rbp = 1; return true;
    case WC_TOK_STAR_EQ:    *out_op = WC_BINOP_MUL_ASSIGN; *out_lbp = 2; *out_rbp = 1; return true;
    case WC_TOK_SLASH_EQ:   *out_op = WC_BINOP_DIV_ASSIGN; *out_lbp = 2; *out_rbp = 1; return true;
    case WC_TOK_PERCENT_EQ: *out_op = WC_BINOP_MOD_ASSIGN; *out_lbp = 2; *out_rbp = 1; return true;
    case WC_TOK_AMP_EQ:     *out_op = WC_BINOP_AND_ASSIGN; *out_lbp = 2; *out_rbp = 1; return true;
    case WC_TOK_PIPE_EQ:    *out_op = WC_BINOP_OR_ASSIGN;  *out_lbp = 2; *out_rbp = 1; return true;
    case WC_TOK_CARET_EQ:   *out_op = WC_BINOP_XOR_ASSIGN; *out_lbp = 2; *out_rbp = 1; return true;
    case WC_TOK_SHL_EQ:     *out_op = WC_BINOP_SHL_ASSIGN; *out_lbp = 2; *out_rbp = 1; return true;
    case WC_TOK_SHR_EQ:     *out_op = WC_BINOP_SHR_ASSIGN; *out_lbp = 2; *out_rbp = 1; return true;

    // Logical OR / AND
    case WC_TOK_PIPE2: *out_op = WC_BINOP_OR;  *out_lbp = 5; *out_rbp = 6; return true;
    case WC_TOK_AMP2:  *out_op = WC_BINOP_AND; *out_lbp = 7; *out_rbp = 8; return true;

    // Comparisons
    case WC_TOK_EQ2:     *out_op = WC_BINOP_EQ;  *out_lbp = 9; *out_rbp = 10; return true;
    case WC_TOK_BANG_EQ: *out_op = WC_BINOP_NEQ; *out_lbp = 9; *out_rbp = 10; return true;
    case WC_TOK_LT:      *out_op = WC_BINOP_LT;  *out_lbp = 9; *out_rbp = 10; return true;
    case WC_TOK_LT_EQ:   *out_op = WC_BINOP_LTE; *out_lbp = 9; *out_rbp = 10; return true;
    case WC_TOK_GT:      *out_op = WC_BINOP_GT;  *out_lbp = 9; *out_rbp = 10; return true;
    case WC_TOK_GT_EQ:   *out_op = WC_BINOP_GTE; *out_lbp = 9; *out_rbp = 10; return true;

    // Ranges
    case WC_TOK_DOT2:    *out_op = WC_BINOP_RANGE;    *out_lbp = 11; *out_rbp = 12; return true;
    case WC_TOK_DOT2_EQ: *out_op = WC_BINOP_RANGE_EQ; *out_lbp = 11; *out_rbp = 12; return true;

    // Bitwise
    case WC_TOK_PIPE:  *out_op = WC_BINOP_BITOR;  *out_lbp = 13; *out_rbp = 14; return true;
    case WC_TOK_CARET: *out_op = WC_BINOP_BITXOR; *out_lbp = 15; *out_rbp = 16; return true;
    case WC_TOK_AMP:   *out_op = WC_BINOP_BITAND; *out_lbp = 17; *out_rbp = 18; return true;

    // Shifts
    case WC_TOK_SHL: *out_op = WC_BINOP_SHL; *out_lbp = 19; *out_rbp = 20; return true;
    case WC_TOK_SHR: *out_op = WC_BINOP_SHR; *out_lbp = 19; *out_rbp = 20; return true;

    // Additive & wrapping additive
    case WC_TOK_PLUS:      *out_op = WC_BINOP_ADD;      *out_lbp = 21; *out_rbp = 22; return true;
    case WC_TOK_MINUS:     *out_op = WC_BINOP_SUB;      *out_lbp = 21; *out_rbp = 22; return true;
    case WC_TOK_PLUS_PCT:  *out_op = WC_BINOP_WRAP_ADD; *out_lbp = 21; *out_rbp = 22; return true;
    case WC_TOK_MINUS_PCT: *out_op = WC_BINOP_WRAP_SUB; *out_lbp = 21; *out_rbp = 22; return true;

    // Multiplicative & wrapping multiplicative
    case WC_TOK_STAR:     *out_op = WC_BINOP_MUL;      *out_lbp = 23; *out_rbp = 24; return true;
    case WC_TOK_SLASH:    *out_op = WC_BINOP_DIV;      *out_lbp = 23; *out_rbp = 24; return true;
    case WC_TOK_PERCENT:  *out_op = WC_BINOP_MOD;      *out_lbp = 23; *out_rbp = 24; return true;
    case WC_TOK_STAR_PCT: *out_op = WC_BINOP_WRAP_MUL; *out_lbp = 23; *out_rbp = 24; return true;

    default:
        return false;
    }
}

static WcExpr *parse_expr_bp(WcParser *p, int min_bp) {
    WcExpr *lhs = parse_primary(p);

    for (;;) {
        const WcToken *t = cur(p);

        // Postfix: call `(...)` (must be on same line)
        if (t->kind == WC_TOK_LPAREN && !t->newline_before && 29 >= min_bp) {
            advance(p);
            WC_VEC(WcExpr *) args = WC_VEC_INIT;
            while (!at_eof(p) && !check(p, WC_TOK_RPAREN)) {
                WC_VEC_PUSH(&args, parse_expr(p));
                if (!match_tok(p, WC_TOK_COMMA)) {
                    break;
                }
            }
            expect(p, WC_TOK_RPAREN, "W0103");
            WcExpr *call = WC_ARENA_NEW(p->arena, WcExpr);
            call->kind = WC_EXPR_CALL;
            call->call.callee = lhs;
            WC_VEC_TO_ARENA(p->arena, &args, WcExpr *, call->call.args, call->call.arg_count);
            call->span = span_join(lhs->span, prev_span(p));
            lhs = call;
            continue;
        }

        // Postfix: index `[...]` (must be on same line)
        if (t->kind == WC_TOK_LBRACKET && !t->newline_before && 29 >= min_bp) {
            advance(p);
            WcExpr *idx = parse_expr(p);
            expect(p, WC_TOK_RBRACKET, "W0102");
            WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
            e->kind = WC_EXPR_INDEX;
            e->index.object = lhs;
            e->index.index = idx;
            e->span = span_join(lhs->span, prev_span(p));
            lhs = e;
            continue;
        }

        // Postfix: field / method access `.name`
        if (t->kind == WC_TOK_DOT && 29 >= min_bp) {
            advance(p);
            WcStr fname;
            if (check(p, WC_TOK_INT)) {
                fname = advance(p)->text;
            } else {
                expect_ident(p, &fname);
            }
            WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
            e->kind = WC_EXPR_FIELD;
            e->field.object = lhs;
            e->field.field = fname;
            e->span = span_join(lhs->span, prev_span(p));
            lhs = e;
            continue;
        }

        // Postfix: error propagation `?` (must be on same line)
        if (t->kind == WC_TOK_QUESTION && !t->newline_before && 29 >= min_bp) {
            advance(p);
            WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
            e->kind = WC_EXPR_TRY;
            e->try_expr.operand = lhs;
            e->span = span_join(lhs->span, t->span);
            lhs = e;
            continue;
        }

        // Postfix: cast `as Type`
        if (t->kind == WC_TOK_KW_AS && !t->newline_before && 27 >= min_bp) {
            advance(p);
            WcType *target = parse_type(p);
            WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
            e->kind = WC_EXPR_CAST;
            e->cast.expr = lhs;
            e->cast.target = target;
            e->span = span_join(lhs->span, target->span);
            lhs = e;
            continue;
        }

        // Infix: `catch [|e|] fallback`
        if (t->kind == WC_TOK_KW_CATCH && 4 >= min_bp) {
            advance(p);
            WcStr err_bind = WC_STR_EMPTY;
            if (match_tok(p, WC_TOK_PIPE)) {
                expect_ident(p, &err_bind);
                expect(p, WC_TOK_PIPE, "W0110");
            }
            WcExpr *fallback = parse_expr_bp(p, 3);
            WcExpr *e = WC_ARENA_NEW(p->arena, WcExpr);
            e->kind = WC_EXPR_CATCH;
            e->catch_expr.lhs = lhs;
            e->catch_expr.err_binding = err_bind;
            e->catch_expr.fallback = fallback;
            e->span = span_join(lhs->span, fallback->span);
            lhs = e;
            continue;
        }

        // Do not let unary-capable tokens (`-`, `&`, `*`) on a NEW line steal the previous expr!
        if (t->newline_before &&
            (t->kind == WC_TOK_MINUS || t->kind == WC_TOK_AMP || t->kind == WC_TOK_STAR)) {
            break;
        }

        WcBinOp binop;
        int lbp = 0;
        int rbp = 0;
        if (!token_to_binop(t->kind, &binop, &lbp, &rbp) || lbp < min_bp) {
            break;
        }

        advance(p);
        WcExpr *rhs = parse_expr_bp(p, rbp);
        WcExpr *bin = WC_ARENA_NEW(p->arena, WcExpr);
        bin->kind = WC_EXPR_BINARY;
        bin->binary.op = binop;
        bin->binary.lhs = lhs;
        bin->binary.rhs = rhs;
        bin->span = span_join(lhs->span, rhs->span);
        lhs = bin;
    }

    return lhs;
}

static WcExpr *parse_expr(WcParser *p) {
    bool saved = p->allow_struct_lit;
    p->allow_struct_lit = true;
    WcExpr *e = parse_expr_bp(p, 1);
    p->allow_struct_lit = saved;
    return e;
}

static WcExpr *parse_expr_no_struct(WcParser *p) {
    bool saved = p->allow_struct_lit;
    p->allow_struct_lit = false;
    WcExpr *e = parse_expr_bp(p, 1);
    p->allow_struct_lit = saved;
    return e;
}

// --- Statement & Block Parsing ---

static WcStmt *parse_stmt(WcParser *p) {
    WcSpan start = cur(p)->span;

    if (match_tok(p, WC_TOK_KW_VAR)) {
        bool is_mut = match_tok(p, WC_TOK_KW_MUT);
        WcStr name;
        expect_ident(p, &name);
        WcType *type = nullptr;
        if (match_tok(p, WC_TOK_COLON)) {
            type = parse_type(p);
        }
        WcExpr *init = nullptr;
        if (match_tok(p, WC_TOK_EQ)) {
            init = parse_expr(p);
        }
        WcStmt *s = WC_ARENA_NEW(p->arena, WcStmt);
        s->kind = WC_STMT_VAR;
        s->var_decl.is_mut = is_mut;
        s->var_decl.name = name;
        s->var_decl.type = type;
        s->var_decl.init = init;
        s->span = span_join(start, prev_span(p));
        return s;
    }

    if (match_tok(p, WC_TOK_KW_CONST)) {
        WcStr name;
        expect_ident(p, &name);
        WcType *type = nullptr;
        if (match_tok(p, WC_TOK_COLON)) {
            type = parse_type(p);
        }
        expect(p, WC_TOK_EQ, "W0111");
        WcExpr *init = parse_expr(p);
        WcStmt *s = WC_ARENA_NEW(p->arena, WcStmt);
        s->kind = WC_STMT_CONST;
        s->const_decl.name = name;
        s->const_decl.type = type;
        s->const_decl.init = init;
        s->span = span_join(start, prev_span(p));
        return s;
    }

    if (match_tok(p, WC_TOK_KW_RETURN)) {
        WcExpr *val = nullptr;
        if (!at_eof(p) && !check(p, WC_TOK_RBRACE) && !check(p, WC_TOK_SEMI) &&
            !cur(p)->newline_before) {
            val = parse_expr(p);
        }
        WcStmt *s = WC_ARENA_NEW(p->arena, WcStmt);
        s->kind = WC_STMT_RETURN;
        s->ret.value = val;
        s->span = span_join(start, prev_span(p));
        return s;
    }

    if (check(p, WC_TOK_KW_DEFER) || check(p, WC_TOK_KW_ERRDEFER)) {
        bool is_err = advance(p)->kind == WC_TOK_KW_ERRDEFER;
        WcExpr *body = parse_expr(p);
        WcStmt *s = WC_ARENA_NEW(p->arena, WcStmt);
        s->kind = is_err ? WC_STMT_ERRDEFER : WC_STMT_DEFER;
        s->defer_stmt.body = body;
        s->span = span_join(start, prev_span(p));
        return s;
    }

    if (match_tok(p, WC_TOK_KW_WHILE)) {
        WcExpr *cond = parse_expr_no_struct(p);
        WcBlock body = parse_block(p);
        WcStmt *s = WC_ARENA_NEW(p->arena, WcStmt);
        s->kind = WC_STMT_WHILE;
        s->while_stmt.cond = cond;
        s->while_stmt.body = body;
        s->span = span_join(start, body.span);
        return s;
    }

    if (match_tok(p, WC_TOK_KW_FOR)) {
        WcPat *pat = parse_pat(p);
        expect(p, WC_TOK_KW_IN, "W0112");
        WcExpr *iter = parse_expr_no_struct(p);
        WcBlock body = parse_block(p);
        WcStmt *s = WC_ARENA_NEW(p->arena, WcStmt);
        s->kind = WC_STMT_FOR;
        s->for_stmt.pat = pat;
        s->for_stmt.iter = iter;
        s->for_stmt.body = body;
        s->span = span_join(start, body.span);
        return s;
    }

    if (match_tok(p, WC_TOK_KW_LOOP)) {
        WcBlock body = parse_block(p);
        WcStmt *s = WC_ARENA_NEW(p->arena, WcStmt);
        s->kind = WC_STMT_LOOP;
        s->loop_stmt.body = body;
        s->span = span_join(start, body.span);
        return s;
    }

    if (match_tok(p, WC_TOK_KW_BREAK)) {
        WcExpr *val = nullptr;
        if (!at_eof(p) && !check(p, WC_TOK_RBRACE) && !check(p, WC_TOK_SEMI) &&
            !cur(p)->newline_before) {
            val = parse_expr(p);
        }
        WcStmt *s = WC_ARENA_NEW(p->arena, WcStmt);
        s->kind = WC_STMT_BREAK;
        s->break_stmt.value = val;
        s->span = span_join(start, prev_span(p));
        return s;
    }

    if (match_tok(p, WC_TOK_KW_CONTINUE)) {
        WcStmt *s = WC_ARENA_NEW(p->arena, WcStmt);
        s->kind = WC_STMT_CONTINUE;
        s->span = start;
        return s;
    }

    WcExpr *e = parse_expr(p);
    WcStmt *s = WC_ARENA_NEW(p->arena, WcStmt);
    s->kind = WC_STMT_EXPR;
    s->expr_stmt.expr = e;
    s->span = e->span;
    return s;
}

static WcBlock parse_block(WcParser *p) {
    WcSpan start = cur(p)->span;
    expect(p, WC_TOK_LBRACE, "W0106");
    WC_VEC(WcStmt *) stmts = WC_VEC_INIT;

    while (!at_eof(p) && !check(p, WC_TOK_RBRACE)) {
        if (match_tok(p, WC_TOK_SEMI)) {
            continue;
        }
        usize before = p->pos;
        WcStmt *stmt = parse_stmt(p);
        WC_VEC_PUSH(&stmts, stmt);
        match_tok(p, WC_TOK_SEMI);
        if (p->pos == before) {
            sync_stmt(p);
            if (p->pos == before && !at_eof(p)) {
                advance(p);
            }
        }
    }

    expect(p, WC_TOK_RBRACE, "W0106");
    WcBlock b = {.span = span_join(start, prev_span(p))};
    WC_VEC_TO_ARENA(p->arena, &stmts, WcStmt *, b.stmts, b.stmt_count);
    return b;
}

// --- Top-Level Item Parsing ---

static WcStr collect_doc_comments(WcParser *p) {
    if (!check(p, WC_TOK_DOC_COMMENT)) {
        return WC_STR_EMPTY;
    }
    WcBuf buf;
    wc_buf_init(&buf);
    bool first = true;
    while (check(p, WC_TOK_DOC_COMMENT)) {
        WcStr raw = advance(p)->text;
        // Strip leading `///` and optional single space
        if (raw.len >= 3) {
            raw.data += 3;
            raw.len -= 3;
            if (raw.len > 0 && raw.data[0] == ' ') {
                raw.data += 1;
                raw.len -= 1;
            }
        }
        if (!first) {
            wc_buf_push_char(&buf, '\n');
        }
        first = false;
        wc_buf_push_str(&buf, raw);
    }
    WcStr result = wc_arena_str_copy(p->arena, wc_buf_as_str(&buf));
    wc_buf_free(&buf);
    return result;
}

static void parse_attrs(WcParser *p, WcAttr **out_attrs, usize *out_count) {
    *out_attrs = nullptr;
    *out_count = 0;
    if (!check(p, WC_TOK_AT)) {
        return;
    }
    WC_VEC(WcAttr) attrs = WC_VEC_INIT;
    while (check(p, WC_TOK_AT)) {
        WcSpan start = advance(p)->span;
        WcStr name;
        expect_ident(p, &name);
        WC_VEC(WcStr) args = WC_VEC_INIT;
        if (!cur(p)->newline_before && match_tok(p, WC_TOK_LPAREN)) {
            while (!at_eof(p) && !check(p, WC_TOK_RPAREN)) {
                WC_VEC_PUSH(&args, advance(p)->text);
                if (!match_tok(p, WC_TOK_COMMA)) {
                    break;
                }
            }
            expect(p, WC_TOK_RPAREN, "W0103");
        }
        WcAttr attr = {.span = span_join(start, prev_span(p)), .name = name};
        WC_VEC_TO_ARENA(p->arena, &args, WcStr, attr.args, attr.arg_count);
        WC_VEC_PUSH(&attrs, attr);
    }
    WC_VEC_TO_ARENA(p->arena, &attrs, WcAttr, *out_attrs, *out_count);
}

static WcItem *parse_fn_item(WcParser *p, WcSpan start, bool is_pub, WcStr doc, WcAttr *attrs,
                             usize attr_count, WcStr extern_abi) {
    advance(p); // `fn`
    WcStr name;
    expect_ident(p, &name);

    WcStr saved_sym = p->current_symbol;
    p->current_symbol = name;

    WcStr *gparams = nullptr;
    usize gparam_count = 0;
    parse_generic_params(p, &gparams, &gparam_count);

    expect(p, WC_TOK_LPAREN, "W0103");
    WC_VEC(WcParam) params = WC_VEC_INIT;
    while (!at_eof(p) && !check(p, WC_TOK_RPAREN)) {
        WcSpan pstart = cur(p)->span;
        WcParam param = {0};

        // Shorthand `&self` or `&mut self`
        if (check(p, WC_TOK_AMP) &&
            (peek(p, 1)->kind == WC_TOK_KW_SELF ||
             (peek(p, 1)->kind == WC_TOK_KW_MUT && peek(p, 2)->kind == WC_TOK_KW_SELF))) {
            advance(p); // `&`
            param.is_self = true;
            param.self_ref = true;
            param.self_mut = match_tok(p, WC_TOK_KW_MUT);
            advance(p); // `self`
            param.name = WC_STR_LIT("self");
            param.span = span_join(pstart, prev_span(p));
        } else if (check(p, WC_TOK_KW_SELF)) {
            advance(p);
            param.is_self = true;
            param.name = WC_STR_LIT("self");
            if (match_tok(p, WC_TOK_COLON)) {
                param.type = parse_type(p);
            }
            param.span = span_join(pstart, prev_span(p));
        } else {
            param.is_mut = match_tok(p, WC_TOK_KW_MUT);
            expect_ident(p, &param.name);
            expect(p, WC_TOK_COLON, "W0113");
            param.type = parse_type(p);
            param.span = span_join(pstart, prev_span(p));
        }

        WC_VEC_PUSH(&params, param);
        if (!match_tok(p, WC_TOK_COMMA)) {
            break;
        }
    }
    expect(p, WC_TOK_RPAREN, "W0103");

    WcType *ret_type = nullptr;
    if (match_tok(p, WC_TOK_ARROW)) {
        ret_type = parse_type(p);
    }

    bool has_body = false;
    WcBlock body = {0};
    if (check(p, WC_TOK_LBRACE)) {
        has_body = true;
        body = parse_block(p);
    } else {
        match_tok(p, WC_TOK_SEMI);
    }

    p->current_symbol = saved_sym;

    WcItem *item = WC_ARENA_NEW(p->arena, WcItem);
    item->kind = WC_ITEM_FN;
    item->is_pub = is_pub;
    item->doc = doc;
    item->attrs = attrs;
    item->attr_count = attr_count;
    item->fn_decl.name = name;
    item->fn_decl.extern_abi = extern_abi;
    item->fn_decl.generic_params = gparams;
    item->fn_decl.generic_param_count = gparam_count;
    WC_VEC_TO_ARENA(p->arena, &params, WcParam, item->fn_decl.params, item->fn_decl.param_count);
    item->fn_decl.ret_type = ret_type;
    item->fn_decl.has_body = has_body;
    item->fn_decl.body = body;
    item->span = span_join(start, prev_span(p));
    return item;
}

static WcItem *parse_import_item(WcParser *p, WcSpan start, bool is_pub, WcStr doc, WcAttr *attrs,
                                 usize attr_count) {
    advance(p); // `import`
    WC_VEC(WcStr) segs = WC_VEC_INIT;
    WC_VEC(WcStr) selective = WC_VEC_INIT;
    WcStr alias = WC_STR_EMPTY;

    WcStr first;
    if (expect_ident(p, &first)) {
        WC_VEC_PUSH(&segs, first);
    }
    while (match_tok(p, WC_TOK_COLON2)) {
        if (match_tok(p, WC_TOK_LBRACE)) {
            while (!at_eof(p) && !check(p, WC_TOK_RBRACE)) {
                WcStr sym;
                if (expect_ident(p, &sym)) {
                    WC_VEC_PUSH(&selective, sym);
                } else {
                    break;
                }
                if (!match_tok(p, WC_TOK_COMMA)) {
                    break;
                }
            }
            expect(p, WC_TOK_RBRACE, "W0106");
            break;
        }
        WcStr seg;
        if (expect_ident(p, &seg)) {
            WC_VEC_PUSH(&segs, seg);
        } else {
            break;
        }
    }
    if (match_tok(p, WC_TOK_KW_AS)) {
        expect_ident(p, &alias);
    }
    match_tok(p, WC_TOK_SEMI);

    WcItem *item = WC_ARENA_NEW(p->arena, WcItem);
    item->kind = WC_ITEM_IMPORT;
    item->is_pub = is_pub;
    item->doc = doc;
    item->attrs = attrs;
    item->attr_count = attr_count;
    WC_VEC_TO_ARENA(p->arena, &segs, WcStr, item->import_decl.segments,
                    item->import_decl.segment_count);
    WC_VEC_TO_ARENA(p->arena, &selective, WcStr, item->import_decl.selective,
                    item->import_decl.selective_count);
    item->import_decl.alias = alias;
    item->span = span_join(start, prev_span(p));
    return item;
}

static WcItem *parse_struct_item(WcParser *p, WcSpan start, bool is_pub, WcStr doc, WcAttr *attrs,
                                 usize attr_count) {
    advance(p); // `struct`
    WcStr name;
    expect_ident(p, &name);

    WcStr *gparams = nullptr;
    usize gparam_count = 0;
    parse_generic_params(p, &gparams, &gparam_count);

    expect(p, WC_TOK_LBRACE, "W0106");
    WC_VEC(WcStructField) fields = WC_VEC_INIT;
    while (!at_eof(p) && !check(p, WC_TOK_RBRACE)) {
        usize before = p->pos;
        WcStr fdoc = collect_doc_comments(p);
        if (check(p, WC_TOK_RBRACE)) {
            break;
        }
        WcSpan fstart = cur(p)->span;
        bool fpub = match_tok(p, WC_TOK_KW_PUB);
        WcStr fname;
        if (!expect_ident(p, &fname)) {
            sync_stmt(p);
            if (p->pos == before && !at_eof(p)) {
                advance(p);
            }
            continue;
        }
        expect(p, WC_TOK_COLON, "W0113");
        WcType *ftype = parse_type(p);
        WcStructField f = {
            .span = span_join(fstart, prev_span(p)),
            .is_pub = fpub,
            .doc = fdoc,
            .name = fname,
            .type = ftype,
        };
        WC_VEC_PUSH(&fields, f);
        match_tok(p, WC_TOK_COMMA);
        if (p->pos == before && !at_eof(p)) {
            advance(p);
        }
    }
    expect(p, WC_TOK_RBRACE, "W0106");

    WcItem *item = WC_ARENA_NEW(p->arena, WcItem);
    item->kind = WC_ITEM_STRUCT;
    item->is_pub = is_pub;
    item->doc = doc;
    item->attrs = attrs;
    item->attr_count = attr_count;
    item->struct_decl.name = name;
    item->struct_decl.generic_params = gparams;
    item->struct_decl.generic_param_count = gparam_count;
    WC_VEC_TO_ARENA(p->arena, &fields, WcStructField, item->struct_decl.fields,
                    item->struct_decl.field_count);
    item->span = span_join(start, prev_span(p));
    return item;
}

static WcItem *parse_enum_item(WcParser *p, WcSpan start, bool is_pub, WcStr doc, WcAttr *attrs,
                               usize attr_count) {
    advance(p); // `enum`
    WcStr name;
    expect_ident(p, &name);

    WcStr *gparams = nullptr;
    usize gparam_count = 0;
    parse_generic_params(p, &gparams, &gparam_count);

    expect(p, WC_TOK_LBRACE, "W0106");
    WC_VEC(WcEnumVariant) variants = WC_VEC_INIT;
    while (!at_eof(p) && !check(p, WC_TOK_RBRACE)) {
        usize before = p->pos;
        WcStr vdoc = collect_doc_comments(p);
        if (check(p, WC_TOK_RBRACE)) {
            break;
        }
        WcSpan vstart = cur(p)->span;
        WcStr vname;
        if (!expect_ident(p, &vname)) {
            sync_stmt(p);
            if (p->pos == before && !at_eof(p)) {
                advance(p);
            }
            continue;
        }
        WcEnumVariant v = {.doc = vdoc, .name = vname};

        if (!cur(p)->newline_before && match_tok(p, WC_TOK_LPAREN)) {
            WC_VEC(WcType *) ttypes = WC_VEC_INIT;
            while (!at_eof(p) && !check(p, WC_TOK_RPAREN)) {
                WC_VEC_PUSH(&ttypes, parse_type(p));
                if (!match_tok(p, WC_TOK_COMMA)) {
                    break;
                }
            }
            expect(p, WC_TOK_RPAREN, "W0103");
            WC_VEC_TO_ARENA(p->arena, &ttypes, WcType *, v.tuple_types, v.tuple_count);
        } else if (!cur(p)->newline_before && match_tok(p, WC_TOK_LBRACE)) {
            WC_VEC(WcStructField) sfields = WC_VEC_INIT;
            while (!at_eof(p) && !check(p, WC_TOK_RBRACE)) {
                usize fbefore = p->pos;
                WcSpan fs = cur(p)->span;
                WcStr fn_name;
                if (!expect_ident(p, &fn_name)) {
                    sync_stmt(p);
                    if (p->pos == fbefore && !at_eof(p)) {
                        advance(p);
                    }
                    continue;
                }
                expect(p, WC_TOK_COLON, "W0113");
                WcType *ft = parse_type(p);
                WC_VEC_PUSH(&sfields, ((WcStructField){
                                          .span = span_join(fs, prev_span(p)),
                                          .is_pub = false,
                                          .doc = WC_STR_EMPTY,
                                          .name = fn_name,
                                          .type = ft,
                                      }));
                match_tok(p, WC_TOK_COMMA);
                if (p->pos == fbefore && !at_eof(p)) {
                    advance(p);
                }
            }
            expect(p, WC_TOK_RBRACE, "W0106");
            WC_VEC_TO_ARENA(p->arena, &sfields, WcStructField, v.struct_fields,
                            v.struct_field_count);
        } else if (match_tok(p, WC_TOK_EQ)) {
            v.discriminant = parse_expr(p);
        }

        v.span = span_join(vstart, prev_span(p));
        WC_VEC_PUSH(&variants, v);
        match_tok(p, WC_TOK_COMMA);
        if (p->pos == before && !at_eof(p)) {
            advance(p);
        }
    }
    expect(p, WC_TOK_RBRACE, "W0106");

    WcItem *item = WC_ARENA_NEW(p->arena, WcItem);
    item->kind = WC_ITEM_ENUM;
    item->is_pub = is_pub;
    item->doc = doc;
    item->attrs = attrs;
    item->attr_count = attr_count;
    item->enum_decl.name = name;
    item->enum_decl.generic_params = gparams;
    item->enum_decl.generic_param_count = gparam_count;
    WC_VEC_TO_ARENA(p->arena, &variants, WcEnumVariant, item->enum_decl.variants,
                    item->enum_decl.variant_count);
    item->span = span_join(start, prev_span(p));
    return item;
}

static WcItem *parse_trait_item(WcParser *p, WcSpan start, bool is_pub, WcStr doc, WcAttr *attrs,
                                usize attr_count) {
    advance(p); // `trait`
    WcStr name;
    expect_ident(p, &name);

    WcStr *gparams = nullptr;
    usize gparam_count = 0;
    parse_generic_params(p, &gparams, &gparam_count);

    expect(p, WC_TOK_LBRACE, "W0106");
    WC_VEC(WcItem *) methods = WC_VEC_INIT;
    while (!at_eof(p) && !check(p, WC_TOK_RBRACE)) {
        usize before = p->pos;
        WcStr mdoc = collect_doc_comments(p);
        WcAttr *mattrs = nullptr;
        usize mattr_count = 0;
        parse_attrs(p, &mattrs, &mattr_count);
        if (check(p, WC_TOK_RBRACE)) {
            break;
        }
        WcSpan mstart = cur(p)->span;
        bool mpub = match_tok(p, WC_TOK_KW_PUB);
        if (check(p, WC_TOK_KW_FN)) {
            WC_VEC_PUSH(&methods, parse_fn_item(p, mstart, mpub, mdoc, mattrs, mattr_count,
                                                WC_STR_EMPTY));
        } else {
            parse_error(p, "W0114", cur(p)->span, "expected `fn` inside trait block");
            sync_stmt(p);
        }
        if (p->pos == before && !at_eof(p)) {
            advance(p);
        }
    }
    expect(p, WC_TOK_RBRACE, "W0106");

    WcItem *item = WC_ARENA_NEW(p->arena, WcItem);
    item->kind = WC_ITEM_TRAIT;
    item->is_pub = is_pub;
    item->doc = doc;
    item->attrs = attrs;
    item->attr_count = attr_count;
    item->trait_decl.name = name;
    item->trait_decl.generic_params = gparams;
    item->trait_decl.generic_param_count = gparam_count;
    WC_VEC_TO_ARENA(p->arena, &methods, WcItem *, item->trait_decl.methods,
                    item->trait_decl.method_count);
    item->span = span_join(start, prev_span(p));
    return item;
}

static WcItem *parse_impl_item(WcParser *p, WcSpan start, WcStr doc, WcAttr *attrs,
                               usize attr_count) {
    advance(p); // `impl`
    WcStr *gparams = nullptr;
    usize gparam_count = 0;
    parse_generic_params(p, &gparams, &gparam_count);

    WcType *first_type = parse_type(p);
    WcType *trait_type = nullptr;
    WcType *target_type = first_type;
    if (match_tok(p, WC_TOK_KW_FOR)) {
        trait_type = first_type;
        target_type = parse_type(p);
    }

    expect(p, WC_TOK_LBRACE, "W0106");
    WC_VEC(WcItem *) items = WC_VEC_INIT;
    while (!at_eof(p) && !check(p, WC_TOK_RBRACE)) {
        usize before = p->pos;
        WcStr mdoc = collect_doc_comments(p);
        WcAttr *mattrs = nullptr;
        usize mattr_count = 0;
        parse_attrs(p, &mattrs, &mattr_count);
        if (check(p, WC_TOK_RBRACE)) {
            break;
        }
        WcSpan mstart = cur(p)->span;
        bool mpub = match_tok(p, WC_TOK_KW_PUB);
        if (check(p, WC_TOK_KW_FN)) {
            WC_VEC_PUSH(&items, parse_fn_item(p, mstart, mpub, mdoc, mattrs, mattr_count,
                                              WC_STR_EMPTY));
        } else if (check(p, WC_TOK_KW_CONST)) {
            advance(p);
            WcStr cname;
            expect_ident(p, &cname);
            WcType *ctype = nullptr;
            if (match_tok(p, WC_TOK_COLON)) {
                ctype = parse_type(p);
            }
            expect(p, WC_TOK_EQ, "W0111");
            WcExpr *cinit = parse_expr(p);
            match_tok(p, WC_TOK_SEMI);
            WcItem *ci = WC_ARENA_NEW(p->arena, WcItem);
            ci->kind = WC_ITEM_CONST;
            ci->is_pub = mpub;
            ci->doc = mdoc;
            ci->attrs = mattrs;
            ci->attr_count = mattr_count;
            ci->const_decl.name = cname;
            ci->const_decl.type = ctype;
            ci->const_decl.init = cinit;
            ci->span = span_join(mstart, prev_span(p));
            WC_VEC_PUSH(&items, ci);
        } else {
            parse_error(p, "W0115", cur(p)->span, "expected `fn` or `const` inside impl block");
            sync_stmt(p);
        }
        if (p->pos == before && !at_eof(p)) {
            advance(p);
        }
    }
    expect(p, WC_TOK_RBRACE, "W0106");

    WcItem *item = WC_ARENA_NEW(p->arena, WcItem);
    item->kind = WC_ITEM_IMPL;
    item->doc = doc;
    item->attrs = attrs;
    item->attr_count = attr_count;
    item->impl_decl.generic_params = gparams;
    item->impl_decl.generic_param_count = gparam_count;
    item->impl_decl.trait_type = trait_type;
    item->impl_decl.target_type = target_type;
    WC_VEC_TO_ARENA(p->arena, &items, WcItem *, item->impl_decl.items, item->impl_decl.item_count);
    item->span = span_join(start, prev_span(p));
    return item;
}

static WcItem *parse_item(WcParser *p) {
    WcSpan start = cur(p)->span;
    WcStr doc = collect_doc_comments(p);
    WcAttr *attrs = nullptr;
    usize attr_count = 0;
    parse_attrs(p, &attrs, &attr_count);

    if (at_eof(p)) {
        return nullptr;
    }

    bool is_pub = match_tok(p, WC_TOK_KW_PUB);

    if (check(p, WC_TOK_KW_IMPORT)) {
        return parse_import_item(p, start, is_pub, doc, attrs, attr_count);
    }

    if (check(p, WC_TOK_KW_EXTERN)) {
        advance(p);
        WcStr abi = WC_STR_LIT("C");
        if (check(p, WC_TOK_STRING)) {
            WcStr raw = advance(p)->text;
            if (raw.len >= 2) {
                abi = (WcStr){.data = raw.data + 1, .len = raw.len - 2};
            }
        }
        if (check(p, WC_TOK_KW_FN)) {
            return parse_fn_item(p, start, is_pub, doc, attrs, attr_count, abi);
        }
        parse_error(p, "W0116", cur(p)->span, "expected `fn` after `extern`");
        sync_item(p);
        return nullptr;
    }

    if (check(p, WC_TOK_KW_FN)) {
        return parse_fn_item(p, start, is_pub, doc, attrs, attr_count, WC_STR_EMPTY);
    }

    if (check(p, WC_TOK_KW_STRUCT)) {
        return parse_struct_item(p, start, is_pub, doc, attrs, attr_count);
    }

    if (check(p, WC_TOK_KW_ENUM)) {
        return parse_enum_item(p, start, is_pub, doc, attrs, attr_count);
    }

    if (check(p, WC_TOK_KW_TRAIT)) {
        return parse_trait_item(p, start, is_pub, doc, attrs, attr_count);
    }

    if (check(p, WC_TOK_KW_IMPL)) {
        return parse_impl_item(p, start, doc, attrs, attr_count);
    }

    if (match_tok(p, WC_TOK_KW_TYPE)) {
        WcStr name;
        expect_ident(p, &name);
        WcStr *gparams = nullptr;
        usize gparam_count = 0;
        parse_generic_params(p, &gparams, &gparam_count);
        expect(p, WC_TOK_EQ, "W0111");
        WcType *target = parse_type(p);
        match_tok(p, WC_TOK_SEMI);
        WcItem *item = WC_ARENA_NEW(p->arena, WcItem);
        item->kind = WC_ITEM_TYPE_ALIAS;
        item->is_pub = is_pub;
        item->doc = doc;
        item->attrs = attrs;
        item->attr_count = attr_count;
        item->type_alias.name = name;
        item->type_alias.generic_params = gparams;
        item->type_alias.generic_param_count = gparam_count;
        item->type_alias.target = target;
        item->span = span_join(start, prev_span(p));
        return item;
    }

    if (match_tok(p, WC_TOK_KW_CONST)) {
        WcStr name;
        expect_ident(p, &name);
        WcType *type = nullptr;
        if (match_tok(p, WC_TOK_COLON)) {
            type = parse_type(p);
        }
        expect(p, WC_TOK_EQ, "W0111");
        WcExpr *init = parse_expr(p);
        match_tok(p, WC_TOK_SEMI);
        WcItem *item = WC_ARENA_NEW(p->arena, WcItem);
        item->kind = WC_ITEM_CONST;
        item->is_pub = is_pub;
        item->doc = doc;
        item->attrs = attrs;
        item->attr_count = attr_count;
        item->const_decl.name = name;
        item->const_decl.type = type;
        item->const_decl.init = init;
        item->span = span_join(start, prev_span(p));
        return item;
    }

    if (match_tok(p, WC_TOK_KW_TEST)) {
        WcStr tname = WC_STR_EMPTY;
        if (check(p, WC_TOK_STRING)) {
            WcStr raw = advance(p)->text;
            if (raw.len >= 2) {
                tname = (WcStr){.data = raw.data + 1, .len = raw.len - 2};
            }
        } else {
            parse_error(p, "W0117", cur(p)->span, "expected test name string literal");
        }
        WcBlock body = parse_block(p);
        WcItem *item = WC_ARENA_NEW(p->arena, WcItem);
        item->kind = WC_ITEM_TEST;
        item->doc = doc;
        item->attrs = attrs;
        item->attr_count = attr_count;
        item->test_decl.name = tname;
        item->test_decl.body = body;
        item->span = span_join(start, body.span);
        return item;
    }

    const WcToken *bad = cur(p);
    wc_diag_emit(p->diags, WC_DIAG_ERROR, "W0100", bad->span,
                 "unexpected token `%s` at top level", wc_token_kind_name(bad->kind));
    advance(p);
    sync_item(p);

    WcItem *err_item = WC_ARENA_NEW(p->arena, WcItem);
    err_item->kind = WC_ITEM_ERROR;
    err_item->span = bad->span;
    return err_item;
}

WcModule *wc_parse_file(WcArena *arena, const WcSourceFile *file, WcDiagEngine *diags) {
    WcTokenList tokens = wc_lexer_tokenize_all(file, diags);

    WcParser parser = {
        .arena = arena,
        .diags = diags,
        .tokens = tokens.data,
        .token_count = tokens.len,
        .pos = 0,
        .file_id = file->id,
        .allow_struct_lit = true,
        .current_symbol = WC_STR_EMPTY,
    };

    WC_VEC(WcItem *) items = WC_VEC_INIT;
    while (!at_eof(&parser)) {
        usize before = parser.pos;
        WcItem *item = parse_item(&parser);
        if (item != nullptr) {
            WC_VEC_PUSH(&items, item);
        }
        if (parser.pos == before && !at_eof(&parser)) {
            advance(&parser);
        }
    }

    WcModule *mod = WC_ARENA_NEW(arena, WcModule);
    mod->file_id = file->id;
    mod->span = (WcSpan){.file_id = file->id, .start = 0, .end = (u32)file->content.len};
    WC_VEC_TO_ARENA(arena, &items, WcItem *, mod->items, mod->item_count);

    wc_token_list_free(&tokens);
    return mod;
}
