#include "ir/wir.h"
#include "core/vec.h"
#include "sema/sema_internal.h"

#include <ctype.h>

// --- Helper: Literal Parsing & Unescaping ---

static i64 parse_int_lit(WcStr s) {
    char buf[128];
    usize n = 0;
    for (usize i = 0; i < s.len && n + 1 < sizeof(buf); i++) {
        if (s.data[i] != '_') {
            buf[n++] = s.data[i];
        }
    }
    buf[n] = '\0';
    if (n >= 2 && buf[0] == '0' && (buf[1] == 'b' || buf[1] == 'B')) {
        u64 val = 0;
        for (usize i = 2; i < n; i++) {
            val = (val << 1) | (u64)(buf[i] - '0');
        }
        return (i64)val;
    }
    return (i64)strtoull(buf, nullptr, 0);
}

static f64 parse_float_lit(WcStr s) {
    char buf[128];
    usize n = 0;
    for (usize i = 0; i < s.len && n + 1 < sizeof(buf); i++) {
        if (s.data[i] != '_') {
            buf[n++] = s.data[i];
        }
    }
    buf[n] = '\0';
    return strtod(buf, nullptr);
}

static u32 parse_char_lit(WcStr s) {
    if (s.len < 3) return 0;
    const char *p = s.data + 1;
    usize len = s.len - 2;
    if (p[0] == '\\' && len >= 2) {
        switch (p[1]) {
        case 'n': return '\n';
        case 'r': return '\r';
        case 't': return '\t';
        case '\\': return '\\';
        case '\'': return '\'';
        case '0': return '\0';
        case 'x': {
            char hex[5] = {0};
            for (usize i = 2; i < len && i < 4; i++) hex[i - 2] = p[i];
            return (u32)strtoul(hex, nullptr, 16);
        }
        default: return (u8)p[1];
        }
    }
    return (u8)p[0];
}

static WcStr unescape_string(WcArena *arena, WcStr raw, bool strip_quotes) {
    const char *p = raw.data;
    usize len = raw.len;
    if (strip_quotes && len >= 2) {
        p += 1;
        len -= 2;
    }
    WcBuf buf;
    wc_buf_init(&buf);
    for (usize i = 0; i < len; i++) {
        if (p[i] == '\\' && i + 1 < len) {
            i++;
            switch (p[i]) {
            case 'n': wc_buf_push_char(&buf, '\n'); break;
            case 'r': wc_buf_push_char(&buf, '\r'); break;
            case 't': wc_buf_push_char(&buf, '\t'); break;
            case '\\': wc_buf_push_char(&buf, '\\'); break;
            case '"': wc_buf_push_char(&buf, '"'); break;
            case '0': wc_buf_push_char(&buf, '\0'); break;
            default: wc_buf_push_char(&buf, p[i]); break;
            }
        } else if (p[i] == '{' && i + 1 < len && p[i + 1] == '{') {
            wc_buf_push_char(&buf, '{');
            i++;
        } else if (p[i] == '}' && i + 1 < len && p[i + 1] == '}') {
            wc_buf_push_char(&buf, '}');
            i++;
        } else {
            wc_buf_push_char(&buf, p[i]);
        }
    }
    WcStr res = wc_arena_str_copy(arena, wc_buf_as_str(&buf));
    wc_buf_free(&buf);
    return res;
}

// --- Name Mangling ---

static void push_ident_sanitized(WcBuf *b, WcStr s) {
    for (usize i = 0; i < s.len; i++) {
        char c = s.data[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_') {
            wc_buf_push_char(b, c);
        } else {
            wc_buf_push_char(b, '_');
        }
    }
}

static WcStr mangle_builtin_sym(WcArena *arena, const WcSymbol *sym, const WcSemModule *mod) {
    if (mod != nullptr && wc_str_eq_cstr(mod->name, "std::io")) {
        WcBuf b;
        wc_buf_init(&b);
        wc_buf_push_cstr(&b, "w_io_");
        wc_buf_push_str(&b, sym->name);
        WcStr r = wc_arena_str_copy(arena, wc_buf_as_str(&b));
        wc_buf_free(&b);
        return r;
    }
    if (mod != nullptr && wc_str_eq_cstr(mod->name, "std::fs")) {
        WcBuf b;
        wc_buf_init(&b);
        wc_buf_push_cstr(&b, "w_fs_");
        wc_buf_push_str(&b, sym->name);
        WcStr r = wc_arena_str_copy(arena, wc_buf_as_str(&b));
        wc_buf_free(&b);
        return r;
    }
    if (mod != nullptr && wc_str_eq_cstr(mod->name, "std::math")) {
        WcBuf b;
        wc_buf_init(&b);
        wc_buf_push_cstr(&b, "w_math_");
        wc_buf_push_str(&b, sym->name);
        WcStr r = wc_arena_str_copy(arena, wc_buf_as_str(&b));
        wc_buf_free(&b);
        return r;
    }
    return sym->name;
}

static WcStr mangle_method_name(WcArena *arena, WcStr owner_name, WcStr method_name,
                                bool is_builtin) {
    WcBuf b;
    wc_buf_init(&b);
    wc_buf_push_cstr(&b, is_builtin ? "w_" : "w_m_");
    push_ident_sanitized(&b, owner_name);
    wc_buf_push_char(&b, '_');
    push_ident_sanitized(&b, method_name);
    WcStr r = wc_arena_str_copy(arena, wc_buf_as_str(&b));
    wc_buf_free(&b);
    return r;
}

static WcStr mangle_user_fn(WcArena *arena, const WcSemModule *mod, WcStr fn_name, bool is_root) {
    if (is_root && wc_str_eq_cstr(fn_name, "main")) {
        return WC_STR_LIT("w_main");
    }
    WcBuf b;
    wc_buf_init(&b);
    wc_buf_push_cstr(&b, "w_fn_");
    if (!is_root && mod != nullptr) {
        push_ident_sanitized(&b, mod->name);
        wc_buf_push_char(&b, '_');
    }
    push_ident_sanitized(&b, fn_name);
    WcStr r = wc_arena_str_copy(arena, wc_buf_as_str(&b));
    wc_buf_free(&b);
    return r;
}

// --- Lowering State ---

typedef struct WcLowerLocal {
    WcStr name;
    WcWirLocalId slot;
    WcSemType *type;
    u32 scope_depth;
} WcLowerLocal;

typedef struct WcDeferEntry {
    const WcExpr *body;
    u32 scope_depth;
    bool is_errdefer;
} WcDeferEntry;

typedef struct WcLoopTarget {
    WcWirBlockId break_bb;
    WcWirBlockId cont_bb;
    u32 scope_depth;
} WcLoopTarget;

static void push_type_mangled_suffix(WcBuf *b, const WcSemType *t) {
    if (t == nullptr) { wc_buf_push_cstr(b, "void"); return; }
    switch (t->kind) {
    case WC_TY_I8: wc_buf_push_cstr(b, "i8"); break;
    case WC_TY_I16: wc_buf_push_cstr(b, "i16"); break;
    case WC_TY_I32: wc_buf_push_cstr(b, "i32"); break;
    case WC_TY_I64:
    case WC_TY_INT_LIT: wc_buf_push_cstr(b, "i64"); break;
    case WC_TY_ISIZE: wc_buf_push_cstr(b, "isize"); break;
    case WC_TY_U8: wc_buf_push_cstr(b, "u8"); break;
    case WC_TY_U16: wc_buf_push_cstr(b, "u16"); break;
    case WC_TY_U32: wc_buf_push_cstr(b, "u32"); break;
    case WC_TY_U64: wc_buf_push_cstr(b, "u64"); break;
    case WC_TY_USIZE: wc_buf_push_cstr(b, "usize"); break;
    case WC_TY_F32: wc_buf_push_cstr(b, "f32"); break;
    case WC_TY_F64:
    case WC_TY_FLOAT_LIT: wc_buf_push_cstr(b, "f64"); break;
    case WC_TY_BOOL: wc_buf_push_cstr(b, "bool"); break;
    case WC_TY_CHAR: wc_buf_push_cstr(b, "char"); break;
    case WC_TY_STR: wc_buf_push_cstr(b, "str"); break;
    case WC_TY_STRUCT:
        push_ident_sanitized(b, t->strukt.name);
        for (usize i = 0; i < t->strukt.type_arg_count; i++) {
            wc_buf_push_cstr(b, "__");
            push_type_mangled_suffix(b, t->strukt.type_args[i]);
        }
        break;
    case WC_TY_ENUM:
        push_ident_sanitized(b, t->enm.name);
        break;
    case WC_TY_REF:
        wc_buf_push_cstr(b, t->ref.is_mut ? "rm_" : "r_");
        push_type_mangled_suffix(b, t->ref.inner);
        break;
    case WC_TY_PTR:
        wc_buf_push_cstr(b, t->ptr.is_mut ? "pm_" : "p_");
        push_type_mangled_suffix(b, t->ptr.inner);
        break;
    default:
        wc_buf_push_cstr(b, "t");
        break;
    }
}

static WcStr mangle_mono_fn(WcArena *arena, WcStr base_name, WcSemType *const *args,
                            usize arg_count) {
    WcBuf b;
    wc_buf_init(&b);
    wc_buf_push_str(&b, base_name);
    for (usize i = 0; i < arg_count; i++) {
        wc_buf_push_cstr(&b, "__");
        push_type_mangled_suffix(&b, args[i]);
    }
    WcStr r = wc_arena_str_copy(arena, wc_buf_as_str(&b));
    wc_buf_free(&b);
    return r;
}

typedef struct WcFnLowerer {
    WcSemaCtx *sema;
    WcWirModule *wir_mod;
    WcSemModule *sem_mod;
    WcSemModule *root_mod;
    WcWirFn *fn;
    WcWirBlockId cur_bb;
    const WcSourceFile *src_file;

    // Active generic type argument substitution (when lowering a monomorphized instance)
    WcSemType **type_args;
    usize type_arg_count;
    WcTypeParamScope tparams;

    WcLowerLocal *locals;
    usize local_count;
    usize local_cap;
    u32 scope_depth;

    WcDeferEntry *defers;
    usize defer_count;
    usize defer_cap;
    bool running_defers;

    WcLoopTarget loops[64];
    usize loop_count;
} WcFnLowerer;

static WcSemType *expr_ty_subst(const WcFnLowerer *lb, const WcExpr *e) {
    WcSemType *t = wc_sema_get_expr_type(lb->sema, e);
    if (t != nullptr && lb->type_arg_count > 0) {
        t = wc_ty_subst(&lb->sema->types, t, lb->type_args, lb->type_arg_count);
    }
    return t;
}

static u32 line_of(const WcFnLowerer *lb, WcSpan span) {
    if (lb->src_file == nullptr) return 1;
    return wc_source_file_loc(lb->src_file, span.start).line;
}

static WcWirBlockId new_block(WcFnLowerer *lb, const char *label) {
    WcWirFn *fn = lb->fn;
    if (fn->block_count >= fn->block_cap) {
        usize nc = fn->block_cap == 0 ? 8 : fn->block_cap * 2;
        fn->blocks = (WcWirBlock *)realloc(fn->blocks, nc * sizeof(WcWirBlock));
        fn->block_cap = nc;
    }
    WcWirBlockId id = (WcWirBlockId)fn->block_count++;
    fn->blocks[id] = (WcWirBlock){
        .id = id,
        .label = label ? wc_str_from_cstr(label) : WC_STR_EMPTY,
        .insts = nullptr,
        .inst_count = 0,
        .inst_cap = 0,
        .term = {.kind = WIR_TERM_NONE},
    };
    return id;
}

static bool block_is_terminated(const WcFnLowerer *lb, WcWirBlockId bb) {
    return lb->fn->blocks[bb].term.kind != WIR_TERM_NONE;
}

static WcWirVal alloc_val(WcFnLowerer *lb, WcSemType *type) {
    WcWirFn *fn = lb->fn;
    if (fn->val_count >= fn->val_cap) {
        usize nc = fn->val_cap == 0 ? 32 : fn->val_cap * 2;
        fn->val_types = (WcSemType **)realloc(fn->val_types, nc * sizeof(WcSemType *));
        fn->val_cap = nc;
    }
    WcWirVal id = (WcWirVal)fn->val_count++;
    fn->val_types[id] = type != nullptr ? type : lb->sema->types.t_void;
    return id;
}

static WcWirVal emit_inst(WcFnLowerer *lb, WcWirInst inst, bool has_result) {
    if (block_is_terminated(lb, lb->cur_bb)) {
        // Dead code after return/break — create an unreachable sink block so SSA stays valid.
        lb->cur_bb = new_block(lb, "dead");
    }
    if (has_result) {
        inst.dst = alloc_val(lb, inst.type);
    } else {
        inst.dst = WC_WIR_VAL_NONE;
    }
    WcWirBlock *bb = &lb->fn->blocks[lb->cur_bb];
    if (bb->inst_count >= bb->inst_cap) {
        usize nc = bb->inst_cap == 0 ? 16 : bb->inst_cap * 2;
        bb->insts = (WcWirInst *)realloc(bb->insts, nc * sizeof(WcWirInst));
        bb->inst_cap = nc;
    }
    bb->insts[bb->inst_count++] = inst;
    return inst.dst;
}

static void emit_br(WcFnLowerer *lb, WcWirBlockId target, u32 line) {
    if (block_is_terminated(lb, lb->cur_bb)) return;
    lb->fn->blocks[lb->cur_bb].term = (WcWirTerm){
        .kind = WIR_TERM_BR,
        .line = line,
        .target = target,
    };
}

static void emit_condbr(WcFnLowerer *lb, WcWirVal cond, WcWirBlockId then_bb, WcWirBlockId else_bb,
                        u32 line) {
    if (block_is_terminated(lb, lb->cur_bb)) return;
    lb->fn->blocks[lb->cur_bb].term = (WcWirTerm){
        .kind = WIR_TERM_CONDBR,
        .line = line,
        .condbr = {.cond = cond, .then_bb = then_bb, .else_bb = else_bb},
    };
}

static void emit_ret(WcFnLowerer *lb, WcWirVal val, u32 line) {
    if (block_is_terminated(lb, lb->cur_bb)) return;
    lb->fn->blocks[lb->cur_bb].term = (WcWirTerm){
        .kind = WIR_TERM_RET,
        .line = line,
        .ret = {.val = val},
    };
}

static WcWirLocalId add_slot(WcFnLowerer *lb, WcStr name, WcSemType *type, bool is_param,
                             bool is_mut_ref) {
    WcWirFn *fn = lb->fn;
    if (fn->local_count >= fn->local_cap) {
        usize nc = fn->local_cap == 0 ? 16 : fn->local_cap * 2;
        fn->locals = (WcWirLocal *)realloc(fn->locals, nc * sizeof(WcWirLocal));
        fn->local_cap = nc;
    }
    WcWirLocalId id = (WcWirLocalId)fn->local_count++;
    fn->locals[id] = (WcWirLocal){
        .id = id,
        .name = name,
        .type = type != nullptr ? type : lb->sema->types.t_i64,
        .is_param = is_param,
        .is_mut_ref = is_mut_ref,
    };
    return id;
}

static WcWirLocalId bind_local(WcFnLowerer *lb, WcStr name, WcSemType *type, bool is_param,
                               bool is_mut_ref) {
    WcWirLocalId slot = add_slot(lb, name, type, is_param, is_mut_ref);
    if (lb->local_count >= lb->local_cap) {
        usize nc = lb->local_cap == 0 ? 16 : lb->local_cap * 2;
        lb->locals = (WcLowerLocal *)realloc(lb->locals, nc * sizeof(WcLowerLocal));
        lb->local_cap = nc;
    }
    lb->locals[lb->local_count++] = (WcLowerLocal){
        .name = name,
        .slot = slot,
        .type = type,
        .scope_depth = lb->scope_depth,
    };
    return slot;
}

static const WcLowerLocal *find_local(const WcFnLowerer *lb, WcStr name) {
    for (isize i = (isize)lb->local_count - 1; i >= 0; i--) {
        if (wc_str_eq(lb->locals[i].name, name)) {
            return &lb->locals[i];
        }
    }
    return nullptr;
}

static WcWirVal lower_expr(WcFnLowerer *lb, const WcExpr *e, WcSemType *expected);
static WcWirVal lower_place_addr(WcFnLowerer *lb, const WcExpr *e);
static WcWirVal lower_block(WcFnLowerer *lb, const WcBlock *b, WcSemType *expected);
static void lower_stmt(WcFnLowerer *lb, const WcStmt *s);

static void run_defers(WcFnLowerer *lb, u32 min_scope_depth, bool include_errdefer) {
    if (lb->running_defers || lb->defer_count == 0) return;
    lb->running_defers = true;
    for (isize i = (isize)lb->defer_count - 1; i >= 0; i--) {
        if (lb->defers[i].scope_depth < min_scope_depth) break;
        if (lb->defers[i].is_errdefer && !include_errdefer) continue;
        (void)lower_expr(lb, lb->defers[i].body, nullptr);
    }
    lb->running_defers = false;
}

static void push_scope(WcFnLowerer *lb) {
    lb->scope_depth++;
}

static void pop_scope(WcFnLowerer *lb, bool emit_defers) {
    if (emit_defers && !block_is_terminated(lb, lb->cur_bb)) {
        run_defers(lb, lb->scope_depth, false);
    }
    while (lb->defer_count > 0 && lb->defers[lb->defer_count - 1].scope_depth == lb->scope_depth) {
        lb->defer_count--;
    }
    while (lb->local_count > 0 && lb->locals[lb->local_count - 1].scope_depth == lb->scope_depth) {
        lb->local_count--;
    }
    if (lb->scope_depth > 0) lb->scope_depth--;
}

static WcWirVal emit_slot_addr(WcFnLowerer *lb, WcWirLocalId slot, u32 line) {
    WcSemType *slot_ty = lb->fn->locals[slot].type;
    WcWirInst inst = {
        .op = WIR_SLOT_ADDR,
        .type = wc_ty_ref(&lb->sema->types, slot_ty, true),
        .line = line,
        .slot = slot,
    };
    return emit_inst(lb, inst, true);
}

static WcWirVal emit_load(WcFnLowerer *lb, WcWirVal ptr, WcSemType *val_ty, u32 line) {
    WcWirInst inst = {
        .op = WIR_LOAD,
        .type = val_ty,
        .line = line,
        .mem = {.ptr = ptr},
    };
    return emit_inst(lb, inst, true);
}

static void emit_store(WcFnLowerer *lb, WcWirVal ptr, WcWirVal val, u32 line) {
    WcWirInst inst = {
        .op = WIR_STORE,
        .type = lb->sema->types.t_void,
        .line = line,
        .mem = {.ptr = ptr, .val = val},
    };
    (void)emit_inst(lb, inst, false);
}

static WcWirVal lower_coerce(WcFnLowerer *lb, WcWirVal val, WcSemType *expected, u32 line) {
    if (expected == nullptr || val == WC_WIR_VAL_NONE) return val;
    WcSemType *actual = lb->fn->val_types[val];
    if (actual == nullptr || wc_ty_eq(expected, actual)) return val;

    // Wrap `T` into `?T`
    if (expected->kind == WC_TY_OPTION && actual->kind != WC_TY_OPTION) {
        if (actual->kind == WC_TY_NONE_LIT) {
            WcWirInst inst = {.op = WIR_CONST_NONE, .type = expected, .line = line};
            return emit_inst(lb, inst, true);
        }
        WcWirInst inst = {
            .op = WIR_OPTION_SOME,
            .type = expected,
            .line = line,
            .single = {.val = val},
        };
        return emit_inst(lb, inst, true);
    }

    // Wrap `T` into `T!E`
    if (expected->kind == WC_TY_ERROR_UNION && actual->kind != WC_TY_ERROR_UNION) {
        WcWirInst inst = {
            .op = WIR_EU_OK,
            .type = expected,
            .line = line,
            .single = {.val = val},
        };
        return emit_inst(lb, inst, true);
    }

    // Convert error union `T!E1` -> `T!std::Error`
    if (expected->kind == WC_TY_ERROR_UNION && actual->kind == WC_TY_ERROR_UNION) {
        if (!wc_ty_eq(expected, actual)) {
            WcWirInst inst = {
                .op = WIR_CAST,
                .type = expected,
                .line = line,
                .cast = {.src = val, .target = expected},
            };
            return emit_inst(lb, inst, true);
        }
    }

    return val;
}

static WcWirVal lower_place_addr(WcFnLowerer *lb, const WcExpr *e) {
    WcTypeCtx *tc = &lb->sema->types;
    u32 line = line_of(lb, e->span);

    if (e->kind == WC_EXPR_GROUP) {
        return lower_place_addr(lb, e->group.inner);
    }
    if (e->kind == WC_EXPR_PATH && e->path.segment_count == 1) {
        const WcLowerLocal *loc = find_local(lb, e->path.segments[0]);
        if (loc != nullptr) {
            return emit_slot_addr(lb, loc->slot, line);
        }
    }
    if (e->kind == WC_EXPR_SELF) {
        const WcLowerLocal *loc = find_local(lb, WC_STR_LIT("self"));
        if (loc != nullptr) {
            return emit_slot_addr(lb, loc->slot, line);
        }
    }
    if (e->kind == WC_EXPR_UNARY && e->unary.op == WC_UNOP_DEREF) {
        return lower_expr(lb, e->unary.operand, nullptr);
    }
    if (e->kind == WC_EXPR_FIELD) {
        WcSemType *obj_ty = wc_sema_get_expr_type(lb->sema, e->field.object);
        WcWirVal base_ptr;
        if (obj_ty != nullptr && (obj_ty->kind == WC_TY_REF || obj_ty->kind == WC_TY_PTR)) {
            base_ptr = lower_expr(lb, e->field.object, nullptr);
        } else {
            base_ptr = lower_place_addr(lb, e->field.object);
        }
        if (base_ptr == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        WcSemType *field_ty = wc_sema_get_expr_type(lb->sema, e);
        WcWirInst inst = {
            .op = WIR_FIELD_ADDR,
            .type = wc_ty_ref(tc, field_ty != nullptr ? field_ty : tc->t_i64, true),
            .line = line,
            .field = {.base = base_ptr, .field = e->field.field},
        };
        return emit_inst(lb, inst, true);
    }
    if (e->kind == WC_EXPR_INDEX) {
        WcSemType *obj_ty = wc_sema_get_expr_type(lb->sema, e->index.object);
        WcWirVal base_val;
        bool is_ptr = false;
        if (obj_ty != nullptr && (obj_ty->kind == WC_TY_SLICE || obj_ty->kind == WC_TY_PTR)) {
            base_val = lower_expr(lb, e->index.object, nullptr);
            is_ptr = (obj_ty->kind == WC_TY_PTR);
        } else {
            base_val = lower_place_addr(lb, e->index.object);
            is_ptr = true;
        }
        if (base_val == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        WcWirVal idx_val = lower_expr(lb, e->index.index, tc->t_usize);
        if (idx_val == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        WcSemType *elem_ty = wc_sema_get_expr_type(lb->sema, e);
        WcWirInst inst = {
            .op = WIR_INDEX_ADDR,
            .type = wc_ty_ref(tc, elem_ty != nullptr ? elem_ty : tc->t_u8, true),
            .line = line,
            .idx = {.base = base_val, .index = idx_val, .base_is_ptr = is_ptr},
        };
        return emit_inst(lb, inst, true);
    }

    // Fallback: materialize rvalue into a temporary stack slot and return its address!
    WcWirVal rv = lower_expr(lb, e, nullptr);
    if (rv == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
    WcSemType *rv_ty = lb->fn->val_types[rv];
    WcWirLocalId tmp = add_slot(lb, WC_STR_LIT("_tmp"), rv_ty, false, false);
    WcWirVal addr = emit_slot_addr(lb, tmp, line);
    emit_store(lb, addr, rv, line);
    return addr;
}

static WcWirVal lower_match_cond(WcFnLowerer *lb, const WcPat *pat, WcWirVal scrut_val,
                                 WcSemType *scrut_ty, u32 line) {
    WcTypeCtx *tc = &lb->sema->types;
    switch (pat->kind) {
    case WC_PAT_WILDCARD:
    case WC_PAT_ERROR: {
        WcWirInst t = {.op = WIR_CONST_BOOL, .type = tc->t_bool, .line = line, .bool_val = true};
        return emit_inst(lb, t, true);
    }
    case WC_PAT_BINDING: {
        if (scrut_ty != nullptr && scrut_ty->kind == WC_TY_OPTION) {
            WcWirInst is_s = {.op = WIR_OPTION_IS_SOME,
                              .type = tc->t_bool,
                              .line = line,
                              .single = {.val = scrut_val}};
            return emit_inst(lb, is_s, true);
        }
        WcWirInst t = {.op = WIR_CONST_BOOL, .type = tc->t_bool, .line = line, .bool_val = true};
        return emit_inst(lb, t, true);
    }
    case WC_PAT_LITERAL: {
        if (scrut_ty != nullptr && scrut_ty->kind == WC_TY_OPTION) {
            WcWirInst is_s = {.op = WIR_OPTION_IS_SOME,
                              .type = tc->t_bool,
                              .line = line,
                              .single = {.val = scrut_val}};
            WcWirVal s = emit_inst(lb, is_s, true);
            if (pat->literal.expr->kind == WC_EXPR_NONE) {
                WcWirInst neg = {.op = WIR_UNOP,
                                 .type = tc->t_bool,
                                 .line = line,
                                 .unop = {.op = WC_UNOP_NOT, .operand = s}};
                return emit_inst(lb, neg, true);
            }
            WcWirInst un = {.op = WIR_OPTION_UNWRAP,
                            .type = scrut_ty->option.inner,
                            .line = line,
                            .single = {.val = scrut_val}};
            WcWirVal uv = emit_inst(lb, un, true);
            WcWirVal lv = lower_expr(lb, pat->literal.expr, scrut_ty->option.inner);
            WcWirInst cmp = {
                .op = WIR_BINOP,
                .type = tc->t_bool,
                .line = line,
                .binop = {.op = WC_BINOP_EQ, .lhs = uv, .rhs = lv},
            };
            WcWirVal eq = emit_inst(lb, cmp, true);
            WcWirInst both = {
                .op = WIR_BINOP,
                .type = tc->t_bool,
                .line = line,
                .binop = {.op = WC_BINOP_AND, .lhs = s, .rhs = eq},
            };
            return emit_inst(lb, both, true);
        }
        WcWirVal lv = lower_expr(lb, pat->literal.expr, scrut_ty);
        WcWirInst cmp = {
            .op = WIR_BINOP,
            .type = tc->t_bool,
            .line = line,
            .binop = {.op = WC_BINOP_EQ, .lhs = scrut_val, .rhs = lv},
        };
        return emit_inst(lb, cmp, true);
    }
    case WC_PAT_RANGE: {
        WcWirVal lo = lower_expr(lb, pat->range.start, scrut_ty);
        WcWirVal hi = lower_expr(lb, pat->range.end, scrut_ty);
        WcWirInst c1 = {
            .op = WIR_BINOP,
            .type = tc->t_bool,
            .line = line,
            .binop = {.op = WC_BINOP_GTE, .lhs = scrut_val, .rhs = lo},
        };
        WcWirVal v1 = emit_inst(lb, c1, true);
        WcWirInst c2 = {
            .op = WIR_BINOP,
            .type = tc->t_bool,
            .line = line,
            .binop = {.op = pat->range.inclusive ? WC_BINOP_LTE : WC_BINOP_LT,
                      .lhs = scrut_val,
                      .rhs = hi},
        };
        WcWirVal v2 = emit_inst(lb, c2, true);
        WcWirInst both = {
            .op = WIR_BINOP,
            .type = tc->t_bool,
            .line = line,
            .binop = {.op = WC_BINOP_AND, .lhs = v1, .rhs = v2},
        };
        return emit_inst(lb, both, true);
    }
    case WC_PAT_OR: {
        WcWirVal acc = lower_match_cond(lb, pat->or_pat.alts[0], scrut_val, scrut_ty, line);
        for (usize i = 1; i < pat->or_pat.alt_count; i++) {
            WcWirVal nxt = lower_match_cond(lb, pat->or_pat.alts[i], scrut_val, scrut_ty, line);
            WcWirInst or_i = {
                .op = WIR_BINOP,
                .type = tc->t_bool,
                .line = line,
                .binop = {.op = WC_BINOP_OR, .lhs = acc, .rhs = nxt},
            };
            acc = emit_inst(lb, or_i, true);
        }
        return acc;
    }
    case WC_PAT_PATH: {
        if (pat->path.path.segment_count == 1 && scrut_ty != nullptr &&
            scrut_ty->kind == WC_TY_OPTION &&
            wc_str_eq_cstr(pat->path.path.segments[0], "some")) {
            WcWirInst is_s = {.op = WIR_OPTION_IS_SOME,
                              .type = tc->t_bool,
                              .line = line,
                              .single = {.val = scrut_val}};
            return emit_inst(lb, is_s, true);
        }
        if (pat->path.path.segment_count == 1 && scrut_ty->kind == WC_TY_ERROR_UNION) {
            WcWirInst is_e = {.op = WIR_EU_IS_ERR, .type = tc->t_bool, .line = line, .single = {.val = scrut_val}};
            WcWirVal ev = emit_inst(lb, is_e, true);
            if (wc_str_eq_cstr(pat->path.path.segments[0], "err")) {
                return ev;
            }
            WcWirInst neg = {.op = WIR_UNOP, .type = tc->t_bool, .line = line, .unop = {.op = WC_UNOP_NOT, .operand = ev}};
            return emit_inst(lb, neg, true);
        }
        if (scrut_ty->kind == WC_TY_ENUM) {
            WcStr vname = pat->path.path.segments[pat->path.path.segment_count - 1];
            u32 vidx = 0;
            for (usize i = 0; i < scrut_ty->enm.variant_count; i++) {
                if (wc_str_eq(scrut_ty->enm.variants[i].name, vname)) {
                    vidx = (u32)i;
                    break;
                }
            }
            WcWirInst tag_i = {.op = WIR_ENUM_TAG, .type = tc->t_i32, .line = line, .single = {.val = scrut_val}};
            WcWirVal tag_v = emit_inst(lb, tag_i, true);
            WcWirInst c_i = {.op = WIR_CONST_INT, .type = tc->t_i32, .line = line, .int_val = (i64)vidx};
            WcWirVal c_v = emit_inst(lb, c_i, true);
            WcWirInst eq_i = {
                .op = WIR_BINOP,
                .type = tc->t_bool,
                .line = line,
                .binop = {.op = WC_BINOP_EQ, .lhs = tag_v, .rhs = c_v},
            };
            return emit_inst(lb, eq_i, true);
        }
        WcWirInst t = {.op = WIR_CONST_BOOL, .type = tc->t_bool, .line = line, .bool_val = true};
        return emit_inst(lb, t, true);
    }
    }
    WcWirInst f = {.op = WIR_CONST_BOOL, .type = tc->t_bool, .line = line, .bool_val = false};
    return emit_inst(lb, f, true);
}

static void bind_match_pat(WcFnLowerer *lb, const WcPat *pat, WcWirVal scrut_val,
                           WcSemType *scrut_ty, u32 line, bool unwrap_option) {
    if (pat == nullptr) return;
    if (pat->kind == WC_PAT_BINDING) {
        WcSemType *bind_ty = scrut_ty;
        WcWirVal bind_val = scrut_val;
        if (unwrap_option && scrut_ty != nullptr && scrut_ty->kind == WC_TY_OPTION) {
            bind_ty = scrut_ty->option.inner;
            WcWirInst un = {
                .op = WIR_OPTION_UNWRAP,
                .type = bind_ty,
                .line = line,
                .single = {.val = scrut_val},
            };
            bind_val = emit_inst(lb, un, true);
        }
        WcWirLocalId slot = bind_local(lb, pat->binding.name, bind_ty, false, false);
        WcWirVal addr = emit_slot_addr(lb, slot, line);
        emit_store(lb, addr, bind_val, line);
    } else if (pat->kind == WC_PAT_PATH && pat->path.arg_count > 0) {
        if (pat->path.path.segment_count == 1 && scrut_ty != nullptr &&
            scrut_ty->kind == WC_TY_OPTION &&
            wc_str_eq_cstr(pat->path.path.segments[0], "some")) {
            WcSemType *pt = scrut_ty->option.inner;
            WcWirInst un = {
                .op = WIR_OPTION_UNWRAP,
                .type = pt,
                .line = line,
                .single = {.val = scrut_val},
            };
            WcWirVal v = emit_inst(lb, un, true);
            bind_match_pat(lb, pat->path.args[0], v, pt, line, false);
        } else if (pat->path.path.segment_count == 1 && scrut_ty->kind == WC_TY_ERROR_UNION) {
            bool is_err = wc_str_eq_cstr(pat->path.path.segments[0], "err");
            WcSemType *pt = is_err ? scrut_ty->error_union.err_type : scrut_ty->error_union.ok_type;
            WcWirInst un = {
                .op = is_err ? WIR_EU_UNWRAP_ERR : WIR_EU_UNWRAP_OK,
                .type = pt,
                .line = line,
                .single = {.val = scrut_val},
            };
            WcWirVal v = emit_inst(lb, un, true);
            bind_match_pat(lb, pat->path.args[0], v, pt, line, false);
        } else if (scrut_ty->kind == WC_TY_ENUM) {
            WcStr vname = pat->path.path.segments[pat->path.path.segment_count - 1];
            u32 vidx = 0;
            for (usize i = 0; i < scrut_ty->enm.variant_count; i++) {
                if (wc_str_eq(scrut_ty->enm.variants[i].name, vname)) {
                    vidx = (u32)i;
                    break;
                }
            }
            const WcSemVariant *sv = &scrut_ty->enm.variants[vidx];
            for (usize k = 0; k < pat->path.arg_count && k < sv->tuple_count; k++) {
                WcWirInst pl = {
                    .op = WIR_ENUM_PAYLOAD,
                    .type = sv->tuple_types[k],
                    .line = line,
                    .enum_acc = {.val = scrut_val, .variant_idx = vidx, .field_idx = (u32)k},
                };
                WcWirVal pv = emit_inst(lb, pl, true);
                bind_match_pat(lb, pat->path.args[k], pv, sv->tuple_types[k], line, false);
            }
        }
    }
}

static WcWirVal lower_call(WcFnLowerer *lb, const WcExpr *e) {
    WcTypeCtx *tc = &lb->sema->types;
    u32 line = line_of(lb, e->span);
    WcSemType *res_ty = wc_sema_get_expr_type(lb->sema, e);
    if (res_ty == nullptr) res_ty = tc->t_void;

    const WcExpr *callee = e->call.callee;

    // 1. Method call: `obj.method(args...)`
    if (callee->kind == WC_EXPR_FIELD) {
        WcSemType *obj_ty = wc_sema_get_expr_type(lb->sema, callee->field.object);
        WcSemType *deref_ty = (obj_ty != nullptr && obj_ty->kind == WC_TY_REF) ? obj_ty->ref.inner : obj_ty;
        WcStr mname = callee->field.field;

        // Builtin `str` / `String` methods (`chars`, `lines`, `contains`)
        if (deref_ty != nullptr &&
            (deref_ty->kind == WC_TY_STR ||
             (deref_ty->kind == WC_TY_STRUCT &&
              deref_ty->strukt.def_id == lb->sema->t_string->strukt.def_id))) {
            WcStr rt_name = WC_STR_EMPTY;
            bool pass_ptr = false;
            if (deref_ty->kind == WC_TY_STR) {
                if (wc_str_eq_cstr(mname, "chars")) rt_name = WC_STR_LIT("w_str_chars");
                else if (wc_str_eq_cstr(mname, "lines")) rt_name = WC_STR_LIT("w_str_lines");
                else if (wc_str_eq_cstr(mname, "contains")) rt_name = WC_STR_LIT("w_str_contains");
            } else {
                if (wc_str_eq_cstr(mname, "lines")) {
                    rt_name = WC_STR_LIT("w_String_lines");
                    pass_ptr = true;
                }
            }
            if (rt_name.len > 0) {
                usize total = e->call.arg_count + 1;
                WcWirVal *args = WC_ARENA_ARRAY(&lb->wir_mod->arena, WcWirVal, total);
                args[0] = pass_ptr ? lower_place_addr(lb, callee->field.object)
                                   : lower_expr(lb, callee->field.object, nullptr);
                for (usize i = 0; i < e->call.arg_count; i++) {
                    args[i + 1] = lower_expr(lb, e->call.args[i], nullptr);
                }
                WcWirInst ci = {
                    .op = WIR_CALL,
                    .type = res_ty,
                    .line = line,
                    .call = {.callee_name = rt_name, .args = args, .arg_count = total},
                };
                return emit_inst(lb, ci, true);
            }
        }

        WcSymbol *msym = wc_sema_get_expr_sym(lb->sema, e);
        WcStr owner_name = WC_STR_LIT("Unknown");
        WcDefId owner_def = WC_DEF_NONE;
        if (deref_ty != nullptr && deref_ty->kind == WC_TY_STRUCT) {
            owner_name = deref_ty->strukt.name;
            owner_def = deref_ty->strukt.def_id;
        } else if (deref_ty != nullptr && deref_ty->kind == WC_TY_ENUM) {
            owner_name = deref_ty->enm.name;
            owner_def = deref_ty->enm.def_id;
        }
        WcMethodEntry *me = wc_sema_find_method(lb->sema, owner_def, mname);
        bool is_bi = (msym != nullptr && msym->is_builtin);
        WcStr cname = mangle_method_name(&lb->wir_mod->arena, owner_name, mname, is_bi);

        usize total = e->call.arg_count + 1;
        WcWirVal *args = WC_ARENA_ARRAY(&lb->wir_mod->arena, WcWirVal, total);
        if (me != nullptr && me->self_is_ref) {
            if (obj_ty != nullptr && obj_ty->kind == WC_TY_REF) {
                args[0] = lower_expr(lb, callee->field.object, nullptr);
            } else {
                args[0] = lower_place_addr(lb, callee->field.object);
            }
        } else {
            args[0] = lower_expr(lb, callee->field.object, nullptr);
        }
        for (usize i = 0; i < e->call.arg_count; i++) {
            WcSemType *pt = (msym != nullptr && msym->type != nullptr &&
                             i + 1 < msym->type->fn.param_count)
                                ? msym->type->fn.params[i + 1]
                                : nullptr;
            args[i + 1] = lower_expr(lb, e->call.args[i], pt);
        }

        WcWirInst ci = {
            .op = WIR_CALL,
            .type = res_ty,
            .line = line,
            .call = {.callee_name = cname, .args = args, .arg_count = total},
        };
        return emit_inst(lb, ci, true);
    }

    // 2. Enum variant constructor call: `ParseError::InvalidDigit(ch)`
    if (callee->kind == WC_EXPR_PATH) {
        WcSemType *enum_ty = nullptr;
        WcSemVariant *variant = nullptr;
        WcSymbol *psym =
            wc_sema_lookup_path(lb->sema, lb->sem_mod, &callee->path, &enum_ty, &variant);
        if (variant != nullptr && enum_ty != nullptr) {
            u32 vidx = (u32)(variant - enum_ty->enm.variants);
            WcWirVal *args = e->call.arg_count > 0
                                 ? WC_ARENA_ARRAY(&lb->wir_mod->arena, WcWirVal, e->call.arg_count)
                                 : nullptr;
            for (usize i = 0; i < e->call.arg_count; i++) {
                WcSemType *pt = i < variant->tuple_count ? variant->tuple_types[i] : nullptr;
                args[i] = lower_expr(lb, e->call.args[i], pt);
            }
            WcWirInst ei = {
                .op = WIR_ENUM_INIT,
                .type = enum_ty,
                .line = line,
                .enum_init = {
                    .variant_idx = vidx,
                    .variant_name = variant->name,
                    .args = args,
                    .arg_count = e->call.arg_count,
                },
            };
            return emit_inst(lb, ei, true);
        }

        // Direct function or associated method (`Point::origin()`, `io::print(...)`, `foo(...)`)
        WcSymbol *fsym = wc_sema_get_expr_sym(lb->sema, e);
        if (fsym == nullptr) fsym = psym;
        if (fsym != nullptr && fsym->kind == WC_SYM_FN) {
            WcStr cname = fsym->name;
            if (fsym->type != nullptr && fsym->type->fn.is_extern) {
                cname = fsym->name;
            } else if (fsym->is_builtin) {
                WcSemModule *owner_mod = lb->sema->modules[fsym->module_id];
                // Check if associated method on builtin struct (`Arena::new`, `String::new`)
                if (callee->path.segment_count >= 2) {
                    WcStr parent = callee->path.segments[callee->path.segment_count - 2];
                    if (wc_str_eq_cstr(parent, "Arena") || wc_str_eq_cstr(parent, "String") ||
                        wc_str_eq_cstr(parent, "File") || wc_str_eq_cstr(parent, "Allocator")) {
                        cname = mangle_method_name(&lb->wir_mod->arena, parent, fsym->name, true);
                    } else {
                        cname = mangle_builtin_sym(&lb->wir_mod->arena, fsym, owner_mod);
                    }
                } else {
                    cname = mangle_builtin_sym(&lb->wir_mod->arena, fsym, owner_mod);
                }
            } else {
                // Check if associated method on user struct (`Point::origin`)
                bool is_assoc = false;
                if (callee->path.segment_count >= 2) {
                    WcStr parent = callee->path.segments[callee->path.segment_count - 2];
                    WcSymbol *owner = wc_sema_lookup_name(lb->sema, lb->sem_mod, parent, e->span);
                    if (owner != nullptr &&
                        (owner->kind == WC_SYM_STRUCT || owner->kind == WC_SYM_ENUM)) {
                        cname = mangle_method_name(&lb->wir_mod->arena, owner->name, fsym->name,
                                                   false);
                        is_assoc = true;
                    }
                }
                if (!is_assoc) {
                    WcSemModule *owner_mod = lb->sema->modules[fsym->module_id];
                    cname = mangle_user_fn(&lb->wir_mod->arena, owner_mod, fsym->name,
                                           owner_mod == lb->root_mod);
                }
            }

            // If this call targets a monomorphized generic function, append concrete type suffix!
            const WcMonoInstance *mono = wc_sema_get_expr_mono(lb->sema, e);
            if (mono != nullptr && mono->type_arg_count > 0) {
                cname = mangle_mono_fn(&lb->wir_mod->arena, cname, mono->type_args,
                                       mono->type_arg_count);
            }

            WcWirVal *args = e->call.arg_count > 0
                                 ? WC_ARENA_ARRAY(&lb->wir_mod->arena, WcWirVal, e->call.arg_count)
                                 : nullptr;
            const WcSemType *call_fn_ty =
                (mono != nullptr && mono->instantiated_type != nullptr) ? mono->instantiated_type
                                                                        : fsym->type;
            for (usize i = 0; i < e->call.arg_count; i++) {
                WcSemType *pt = (call_fn_ty != nullptr && i < call_fn_ty->fn.param_count)
                                    ? call_fn_ty->fn.params[i]
                                    : nullptr;
                args[i] = lower_expr(lb, e->call.args[i], pt);
            }
            WcWirInst ci = {
                .op = WIR_CALL,
                .type = res_ty,
                .line = line,
                .call = {.callee_name = cname, .args = args, .arg_count = e->call.arg_count},
            };
            return emit_inst(lb, ci, true);
        }
    }

    // 3. Indirect function pointer call
    WcWirVal fn_val = lower_expr(lb, callee, nullptr);
    WcWirVal *args = e->call.arg_count > 0
                         ? WC_ARENA_ARRAY(&lb->wir_mod->arena, WcWirVal, e->call.arg_count)
                         : nullptr;
    for (usize i = 0; i < e->call.arg_count; i++) {
        args[i] = lower_expr(lb, e->call.args[i], nullptr);
    }
    WcWirInst ci = {
        .op = WIR_CALL_INDIRECT,
        .type = res_ty,
        .line = line,
        .call = {.callee_val = fn_val, .args = args, .arg_count = e->call.arg_count},
    };
    return emit_inst(lb, ci, true);
}

static WcWirVal lower_expr(WcFnLowerer *lb, const WcExpr *e, WcSemType *expected) {
    WcTypeCtx *tc = &lb->sema->types;
    if (e == nullptr) {
        return emit_inst(lb, (WcWirInst){.op = WIR_CONST_VOID, .type = tc->t_void, .line = 1},
                         true);
    }
    u32 line = line_of(lb, e->span);
    WcSemType *ety = expr_ty_subst(lb, e);
    if (ety == nullptr) ety = expected != nullptr ? expected : tc->t_void;
    WcSemType *concrete_ty =
        (expected != nullptr && (ety->kind == WC_TY_INT_LIT || ety->kind == WC_TY_FLOAT_LIT))
            ? expected
            : wc_ty_default_lit(tc, ety);

    WcWirVal val = WC_WIR_VAL_NONE;

    switch (e->kind) {
    case WC_EXPR_ERROR:
        val = emit_inst(lb, (WcWirInst){.op = WIR_CONST_VOID, .type = tc->t_void, .line = line},
                        true);
        break;

    case WC_EXPR_INT:
        val = emit_inst(lb,
                        (WcWirInst){
                            .op = WIR_CONST_INT,
                            .type = wc_ty_is_int(concrete_ty) ? concrete_ty : tc->t_i64,
                            .line = line,
                            .int_val = parse_int_lit(e->lit),
                        },
                        true);
        break;

    case WC_EXPR_FLOAT:
        val = emit_inst(lb,
                        (WcWirInst){
                            .op = WIR_CONST_FLOAT,
                            .type = wc_ty_is_float(concrete_ty) ? concrete_ty : tc->t_f64,
                            .line = line,
                            .float_val = parse_float_lit(e->lit),
                        },
                        true);
        break;

    case WC_EXPR_CHAR:
        val = emit_inst(lb,
                        (WcWirInst){
                            .op = WIR_CONST_CHAR,
                            .type = tc->t_char,
                            .line = line,
                            .char_val = parse_char_lit(e->lit),
                        },
                        true);
        break;

    case WC_EXPR_STRING:
        val = emit_inst(lb,
                        (WcWirInst){
                            .op = WIR_CONST_STR,
                            .type = tc->t_str,
                            .line = line,
                            .str_val = unescape_string(&lb->wir_mod->arena, e->lit, true),
                        },
                        true);
        break;

    case WC_EXPR_RAW_STRING: {
        WcStr s = e->lit.len >= 2 ? (WcStr){.data = e->lit.data + 1, .len = e->lit.len - 2}
                                  : WC_STR_EMPTY;
        val = emit_inst(lb,
                        (WcWirInst){
                            .op = WIR_CONST_STR,
                            .type = tc->t_str,
                            .line = line,
                            .str_val = wc_arena_str_copy(&lb->wir_mod->arena, s),
                        },
                        true);
        break;
    }

    case WC_EXPR_INTERP_STR: {
        WcStr *parts = WC_ARENA_ARRAY(&lb->wir_mod->arena, WcStr, e->interp.part_count);
        for (usize i = 0; i < e->interp.part_count; i++) {
            parts[i] = unescape_string(&lb->wir_mod->arena, e->interp.parts[i], false);
        }
        WcWirVal *vals = e->interp.expr_count > 0
                             ? WC_ARENA_ARRAY(&lb->wir_mod->arena, WcWirVal, e->interp.expr_count)
                             : nullptr;
        for (usize i = 0; i < e->interp.expr_count; i++) {
            vals[i] = lower_expr(lb, e->interp.exprs[i], nullptr);
            if (vals[i] == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        }
        WcWirInst inst = {
            .op = WIR_INTERP_FMT,
            .type = tc->t_str,
            .line = line,
            .interp = {
                .parts = parts,
                .part_count = e->interp.part_count,
                .vals = vals,
                .val_count = e->interp.expr_count,
            },
        };
        val = emit_inst(lb, inst, true);
        break;
    }

    case WC_EXPR_BOOL:
        val = emit_inst(
            lb,
            (WcWirInst){.op = WIR_CONST_BOOL, .type = tc->t_bool, .line = line, .bool_val = e->bool_val},
            true);
        break;

    case WC_EXPR_NONE:
        val = emit_inst(
            lb,
            (WcWirInst){
                .op = WIR_CONST_NONE,
                .type = (expected != nullptr && expected->kind == WC_TY_OPTION) ? expected
                                                                                : concrete_ty,
                .line = line,
            },
            true);
        break;

    case WC_EXPR_UNINIT:
        val = emit_inst(lb, (WcWirInst){.op = WIR_UNINIT, .type = concrete_ty, .line = line}, true);
        break;

    case WC_EXPR_SELF: {
        const WcLowerLocal *loc = find_local(lb, WC_STR_LIT("self"));
        WcWirVal addr = emit_slot_addr(lb, loc->slot, line);
        val = emit_load(lb, addr, loc->type, line);
        break;
    }

    case WC_EXPR_OK: {
        WcSemType *eu_ty = (expected != nullptr && expected->kind == WC_TY_ERROR_UNION)
                               ? expected
                               : concrete_ty;
        WcWirVal inner = WC_WIR_VAL_NONE;
        if (e->result_val.value != nullptr) {
            inner = lower_expr(lb, e->result_val.value,
                               eu_ty->kind == WC_TY_ERROR_UNION ? eu_ty->error_union.ok_type
                                                                : nullptr);
            if (inner == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        } else {
            inner = emit_inst(lb, (WcWirInst){.op = WIR_CONST_VOID, .type = tc->t_void, .line = line},
                              true);
        }
        val = emit_inst(
            lb,
            (WcWirInst){.op = WIR_EU_OK, .type = eu_ty, .line = line, .single = {.val = inner}},
            true);
        break;
    }

    case WC_EXPR_ERR: {
        WcSemType *eu_ty = (expected != nullptr && expected->kind == WC_TY_ERROR_UNION)
                               ? expected
                               : concrete_ty;
        WcWirVal inner = lower_expr(lb, e->result_val.value,
                                    eu_ty->kind == WC_TY_ERROR_UNION ? eu_ty->error_union.err_type
                                                                     : nullptr);
        if (inner == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        val = emit_inst(
            lb,
            (WcWirInst){.op = WIR_EU_ERR, .type = eu_ty, .line = line, .single = {.val = inner}},
            true);
        break;
    }

    case WC_EXPR_PATH: {
        if (e->path.segment_count == 1) {
            const WcLowerLocal *loc = find_local(lb, e->path.segments[0]);
            if (loc != nullptr) {
                WcWirVal addr = emit_slot_addr(lb, loc->slot, line);
                val = emit_load(lb, addr, loc->type, line);
                break;
            }
        }
        // Unit enum variant `JsonToken::LBrace`
        WcSemType *enum_ty = nullptr;
        WcSemVariant *variant = nullptr;
        WcSymbol *sym = wc_sema_lookup_path(lb->sema, lb->sem_mod, &e->path, &enum_ty, &variant);
        if (variant != nullptr && enum_ty != nullptr) {
            u32 vidx = (u32)(variant - enum_ty->enm.variants);
            WcWirInst ei = {
                .op = WIR_ENUM_INIT,
                .type = enum_ty,
                .line = line,
                .enum_init = {.variant_idx = vidx, .variant_name = variant->name},
            };
            val = emit_inst(lb, ei, true);
            break;
        }
        // Module const
        if (sym != nullptr && sym->kind == WC_SYM_CONST && sym->ast_item != nullptr) {
            val = lower_expr(lb, sym->ast_item->const_decl.init, sym->type);
            break;
        }
        val = emit_inst(lb, (WcWirInst){.op = WIR_CONST_VOID, .type = concrete_ty, .line = line},
                        true);
        break;
    }

    case WC_EXPR_UNARY: {
        if (e->unary.op == WC_UNOP_REF || e->unary.op == WC_UNOP_REF_MUT) {
            val = lower_place_addr(lb, e->unary.operand);
            break;
        }
        if (e->unary.op == WC_UNOP_DEREF) {
            WcWirVal ptr = lower_expr(lb, e->unary.operand, nullptr);
            if (ptr == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
            val = emit_load(lb, ptr, concrete_ty, line);
            break;
        }
        WcWirVal opv = lower_expr(lb, e->unary.operand, concrete_ty);
        if (opv == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        val = emit_inst(lb,
                        (WcWirInst){
                            .op = WIR_UNOP,
                            .type = lb->fn->val_types[opv],
                            .line = line,
                            .unop = {.op = e->unary.op, .operand = opv},
                        },
                        true);
        break;
    }

    case WC_EXPR_BINARY: {
        WcBinOp op = e->binary.op;

        // Plain & compound assignments
        if (op >= WC_BINOP_ASSIGN && op <= WC_BINOP_SHR_ASSIGN) {
            WcWirVal addr = lower_place_addr(lb, e->binary.lhs);
            if (addr == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
            WcSemType *lhs_ty = wc_sema_get_expr_type(lb->sema, e->binary.lhs);
            if (lhs_ty == nullptr) lhs_ty = tc->t_i64;
            WcWirVal rhs = lower_expr(lb, e->binary.rhs, lhs_ty);
            if (rhs == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
            if (op == WC_BINOP_ASSIGN) {
                emit_store(lb, addr, rhs, line);
            } else {
                WcWirVal old_v = emit_load(lb, addr, lhs_ty, line);
                WcBinOp base_op = WC_BINOP_ADD;
                switch (op) {
                case WC_BINOP_ADD_ASSIGN: base_op = WC_BINOP_ADD; break;
                case WC_BINOP_SUB_ASSIGN: base_op = WC_BINOP_SUB; break;
                case WC_BINOP_MUL_ASSIGN: base_op = WC_BINOP_MUL; break;
                case WC_BINOP_DIV_ASSIGN: base_op = WC_BINOP_DIV; break;
                case WC_BINOP_MOD_ASSIGN: base_op = WC_BINOP_MOD; break;
                case WC_BINOP_AND_ASSIGN: base_op = WC_BINOP_BITAND; break;
                case WC_BINOP_OR_ASSIGN: base_op = WC_BINOP_BITOR; break;
                case WC_BINOP_XOR_ASSIGN: base_op = WC_BINOP_BITXOR; break;
                case WC_BINOP_SHL_ASSIGN: base_op = WC_BINOP_SHL; break;
                case WC_BINOP_SHR_ASSIGN: base_op = WC_BINOP_SHR; break;
                default: break;
                }
                WcWirVal nv = emit_inst(lb,
                                        (WcWirInst){
                                            .op = WIR_BINOP,
                                            .type = lhs_ty,
                                            .line = line,
                                            .binop = {.op = base_op, .lhs = old_v, .rhs = rhs},
                                        },
                                        true);
                emit_store(lb, addr, nv, line);
            }
            val = emit_inst(lb, (WcWirInst){.op = WIR_CONST_VOID, .type = tc->t_void, .line = line},
                            true);
            break;
        }

        // Short-circuit `&&` and `||`
        if (op == WC_BINOP_AND || op == WC_BINOP_OR) {
            WcWirLocalId res_slot = add_slot(lb, WC_STR_LIT("_sc"), tc->t_bool, false, false);
            WcWirVal res_addr = emit_slot_addr(lb, res_slot, line);
            WcWirVal lv = lower_expr(lb, e->binary.lhs, tc->t_bool);
            if (lv == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
            emit_store(lb, res_addr, lv, line);

            WcWirBlockId rhs_bb = new_block(lb, "sc_rhs");
            WcWirBlockId done_bb = new_block(lb, "sc_done");
            if (op == WC_BINOP_AND) {
                emit_condbr(lb, lv, rhs_bb, done_bb, line);
            } else {
                emit_condbr(lb, lv, done_bb, rhs_bb, line);
            }

            lb->cur_bb = rhs_bb;
            WcWirVal rv = lower_expr(lb, e->binary.rhs, tc->t_bool);
            if (rv != WC_WIR_VAL_NONE && !block_is_terminated(lb, lb->cur_bb)) {
                emit_store(lb, emit_slot_addr(lb, res_slot, line), rv, line);
                emit_br(lb, done_bb, line);
            }

            lb->cur_bb = done_bb;
            val = emit_load(lb, emit_slot_addr(lb, res_slot, line), tc->t_bool, line);
            break;
        }

        WcSemType *op_exp = (op >= WC_BINOP_EQ && op <= WC_BINOP_GTE) ? nullptr : concrete_ty;
        WcWirVal lv = lower_expr(lb, e->binary.lhs, op_exp);
        if (lv == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        WcWirVal rv = lower_expr(lb, e->binary.rhs, lb->fn->val_types[lv]);
        if (rv == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        val = emit_inst(lb,
                        (WcWirInst){
                            .op = WIR_BINOP,
                            .type = (op >= WC_BINOP_EQ && op <= WC_BINOP_GTE) ? tc->t_bool
                                                                              : lb->fn->val_types[lv],
                            .line = line,
                            .binop = {.op = op, .lhs = lv, .rhs = rv},
                        },
                        true);
        break;
    }

    case WC_EXPR_CALL:
        val = lower_call(lb, e);
        break;

    case WC_EXPR_FIELD: {
        WcSemType *obj_ty = wc_sema_get_expr_type(lb->sema, e->field.object);
        WcSemType *base = (obj_ty != nullptr && obj_ty->kind == WC_TY_REF) ? obj_ty->ref.inner : obj_ty;
        if (base != nullptr &&
            (base->kind == WC_TY_STR || base->kind == WC_TY_SLICE || base->kind == WC_TY_ARRAY) &&
            wc_str_eq_cstr(e->field.field, "len")) {
            WcWirVal ov = lower_expr(lb, e->field.object, nullptr);
            if (ov == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
            val = emit_inst(lb,
                            (WcWirInst){
                                .op = WIR_SLICE_LEN,
                                .type = tc->t_usize,
                                .line = line,
                                .single = {.val = ov},
                            },
                            true);
            break;
        }
        WcWirVal ov = lower_expr(lb, e->field.object, nullptr);
        if (ov == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        val = emit_inst(lb,
                        (WcWirInst){
                            .op = WIR_FIELD_GET,
                            .type = concrete_ty,
                            .line = line,
                            .field = {.base = ov, .field = e->field.field},
                        },
                        true);
        break;
    }

    case WC_EXPR_INDEX: {
        WcWirVal ov = lower_expr(lb, e->index.object, nullptr);
        if (ov == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        WcWirVal iv = lower_expr(lb, e->index.index, tc->t_usize);
        if (iv == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        val = emit_inst(lb,
                        (WcWirInst){
                            .op = WIR_INDEX_GET,
                            .type = concrete_ty,
                            .line = line,
                            .idx = {.base = ov, .index = iv},
                        },
                        true);
        break;
    }

    case WC_EXPR_TRY: {
        WcWirVal eu_val = lower_expr(lb, e->try_expr.operand, nullptr);
        if (eu_val == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        WcSemType *eu_ty = lb->fn->val_types[eu_val];
        WcSemType *ok_ty = eu_ty->kind == WC_TY_ERROR_UNION ? eu_ty->error_union.ok_type : concrete_ty;
        WcSemType *err_ty = eu_ty->kind == WC_TY_ERROR_UNION ? eu_ty->error_union.err_type : tc->t_std_error;

        WcWirVal is_e = emit_inst(
            lb,
            (WcWirInst){.op = WIR_EU_IS_ERR, .type = tc->t_bool, .line = line, .single = {.val = eu_val}},
            true);
        WcWirBlockId err_bb = new_block(lb, "try_err");
        WcWirBlockId ok_bb = new_block(lb, "try_ok");
        emit_condbr(lb, is_e, err_bb, ok_bb, line);

        // Error path: run LIFO `defer` AND `errdefer`, then return err!
        lb->cur_bb = err_bb;
        WcWirVal ev = emit_inst(
            lb,
            (WcWirInst){.op = WIR_EU_UNWRAP_ERR, .type = err_ty, .line = line, .single = {.val = eu_val}},
            true);
        run_defers(lb, 0, true);
        WcWirVal ret_eu = emit_inst(
            lb,
            (WcWirInst){.op = WIR_EU_ERR, .type = lb->fn->ret_type, .line = line, .single = {.val = ev}},
            true);
        emit_ret(lb, ret_eu, line);

        // Ok path: unwrap success value
        lb->cur_bb = ok_bb;
        if (ok_ty->kind == WC_TY_VOID) {
            val = emit_inst(lb, (WcWirInst){.op = WIR_CONST_VOID, .type = tc->t_void, .line = line},
                            true);
        } else {
            val = emit_inst(lb,
                            (WcWirInst){
                                .op = WIR_EU_UNWRAP_OK,
                                .type = ok_ty,
                                .line = line,
                                .single = {.val = eu_val},
                            },
                            true);
        }
        break;
    }

    case WC_EXPR_CAST: {
        WcWirVal sv = lower_expr(lb, e->cast.expr, nullptr);
        if (sv == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        val = emit_inst(lb,
                        (WcWirInst){
                            .op = WIR_CAST,
                            .type = concrete_ty,
                            .line = line,
                            .cast = {.src = sv, .target = concrete_ty},
                        },
                        true);
        break;
    }

    case WC_EXPR_CATCH: {
        WcWirVal eu_val = lower_expr(lb, e->catch_expr.lhs, nullptr);
        if (eu_val == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        WcSemType *eu_ty = lb->fn->val_types[eu_val];
        WcSemType *ok_ty = eu_ty->kind == WC_TY_ERROR_UNION ? eu_ty->error_union.ok_type : concrete_ty;
        WcSemType *err_ty = eu_ty->kind == WC_TY_ERROR_UNION ? eu_ty->error_union.err_type : tc->t_std_error;

        WcWirLocalId res_slot =
            ok_ty->kind != WC_TY_VOID ? add_slot(lb, WC_STR_LIT("_catch"), ok_ty, false, false) : 0;

        WcWirVal is_e = emit_inst(
            lb,
            (WcWirInst){.op = WIR_EU_IS_ERR, .type = tc->t_bool, .line = line, .single = {.val = eu_val}},
            true);
        WcWirBlockId err_bb = new_block(lb, "catch_err");
        WcWirBlockId ok_bb = new_block(lb, "catch_ok");
        WcWirBlockId merge_bb = new_block(lb, "catch_done");
        emit_condbr(lb, is_e, err_bb, ok_bb, line);

        // Ok branch
        lb->cur_bb = ok_bb;
        if (ok_ty->kind != WC_TY_VOID) {
            WcWirVal ov = emit_inst(
                lb,
                (WcWirInst){.op = WIR_EU_UNWRAP_OK, .type = ok_ty, .line = line, .single = {.val = eu_val}},
                true);
            emit_store(lb, emit_slot_addr(lb, res_slot, line), ov, line);
        }
        emit_br(lb, merge_bb, line);

        // Catch branch
        lb->cur_bb = err_bb;
        push_scope(lb);
        if (e->catch_expr.err_binding.len > 0) {
            WcWirVal ev = emit_inst(
                lb,
                (WcWirInst){.op = WIR_EU_UNWRAP_ERR, .type = err_ty, .line = line, .single = {.val = eu_val}},
                true);
            WcWirLocalId eslot = bind_local(lb, e->catch_expr.err_binding, err_ty, false, false);
            emit_store(lb, emit_slot_addr(lb, eslot, line), ev, line);
        }
        WcWirVal fb = lower_expr(lb, e->catch_expr.fallback, ok_ty);
        if (ok_ty->kind != WC_TY_VOID && fb != WC_WIR_VAL_NONE &&
            !block_is_terminated(lb, lb->cur_bb)) {
            emit_store(lb, emit_slot_addr(lb, res_slot, line), fb, line);
        }
        pop_scope(lb, true);
        emit_br(lb, merge_bb, line);

        lb->cur_bb = merge_bb;
        if (ok_ty->kind != WC_TY_VOID) {
            val = emit_load(lb, emit_slot_addr(lb, res_slot, line), ok_ty, line);
        } else {
            val = emit_inst(lb, (WcWirInst){.op = WIR_CONST_VOID, .type = tc->t_void, .line = line},
                            true);
        }
        break;
    }

    case WC_EXPR_STRUCT_LIT: {
        usize fc = e->struct_lit.field_count;
        WcStr *fnames = fc > 0 ? WC_ARENA_ARRAY(&lb->wir_mod->arena, WcStr, fc) : nullptr;
        WcWirVal *fvals = fc > 0 ? WC_ARENA_ARRAY(&lb->wir_mod->arena, WcWirVal, fc) : nullptr;
        for (usize i = 0; i < fc; i++) {
            fnames[i] = e->struct_lit.fields[i].name;
            WcSemType *ft = nullptr;
            if (concrete_ty->kind == WC_TY_STRUCT) {
                for (usize j = 0; j < concrete_ty->strukt.field_count; j++) {
                    if (wc_str_eq(concrete_ty->strukt.fields[j].name, fnames[i])) {
                        ft = concrete_ty->strukt.fields[j].type;
                        break;
                    }
                }
            }
            if (e->struct_lit.fields[i].value != nullptr) {
                fvals[i] = lower_expr(lb, e->struct_lit.fields[i].value, ft);
                if (fvals[i] == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
            } else {
                const WcLowerLocal *loc = find_local(lb, fnames[i]);
                fvals[i] = emit_load(lb, emit_slot_addr(lb, loc->slot, line), loc->type, line);
            }
        }
        WcWirInst si = {
            .op = WIR_STRUCT_INIT,
            .type = concrete_ty,
            .line = line,
            .struct_init = {.field_names = fnames, .field_vals = fvals, .field_count = fc},
        };
        val = emit_inst(lb, si, true);
        break;
    }

    case WC_EXPR_ARRAY_LIT: {
        usize ec = e->array_lit.elem_count;
        WcWirVal *elems = ec > 0 ? WC_ARENA_ARRAY(&lb->wir_mod->arena, WcWirVal, ec) : nullptr;
        WcSemType *elem_ty = concrete_ty->kind == WC_TY_ARRAY ? concrete_ty->array.elem : nullptr;
        for (usize i = 0; i < ec; i++) {
            elems[i] = lower_expr(lb, e->array_lit.elems[i], elem_ty);
            if (elems[i] == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        }
        WcWirInst ai = {
            .op = WIR_ARRAY_INIT,
            .type = concrete_ty,
            .line = line,
            .array_init = {.elems = elems, .elem_count = ec},
        };
        val = emit_inst(lb, ai, true);
        break;
    }

    case WC_EXPR_GROUP:
        val = lower_expr(lb, e->group.inner, expected);
        break;

    case WC_EXPR_BLOCK:
    case WC_EXPR_UNSAFE_BLOCK:
        val = lower_block(lb, &e->block, expected);
        break;

    case WC_EXPR_IF: {
        bool produces_val = (concrete_ty->kind != WC_TY_VOID && concrete_ty->kind != WC_TY_NEVER &&
                             e->if_expr.else_branch != nullptr);
        WcWirLocalId res_slot =
            produces_val ? add_slot(lb, WC_STR_LIT("_if"), concrete_ty, false, false) : 0;

        WcWirVal cond = lower_expr(lb, e->if_expr.cond, tc->t_bool);
        if (cond == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        WcWirBlockId then_bb = new_block(lb, "if_then");
        WcWirBlockId else_bb =
            e->if_expr.else_branch != nullptr ? new_block(lb, "if_else") : WC_WIR_BLOCK_NONE;
        WcWirBlockId merge_bb = new_block(lb, "if_end");
        emit_condbr(lb, cond, then_bb,
                    e->if_expr.else_branch != nullptr ? else_bb : merge_bb, line);

        lb->cur_bb = then_bb;
        WcWirVal tv = lower_block(lb, &e->if_expr.then_block, produces_val ? concrete_ty : nullptr);
        if (produces_val && tv != WC_WIR_VAL_NONE && !block_is_terminated(lb, lb->cur_bb)) {
            emit_store(lb, emit_slot_addr(lb, res_slot, line), tv, line);
        }
        emit_br(lb, merge_bb, line);

        if (e->if_expr.else_branch != nullptr) {
            lb->cur_bb = else_bb;
            WcWirVal ev =
                lower_expr(lb, e->if_expr.else_branch, produces_val ? concrete_ty : nullptr);
            if (produces_val && ev != WC_WIR_VAL_NONE && !block_is_terminated(lb, lb->cur_bb)) {
                emit_store(lb, emit_slot_addr(lb, res_slot, line), ev, line);
            }
            emit_br(lb, merge_bb, line);
        }

        lb->cur_bb = merge_bb;
        if (produces_val) {
            val = emit_load(lb, emit_slot_addr(lb, res_slot, line), concrete_ty, line);
        } else {
            val = emit_inst(lb, (WcWirInst){.op = WIR_CONST_VOID, .type = tc->t_void, .line = line},
                            true);
        }
        break;
    }

    case WC_EXPR_MATCH: {
        WcWirVal scrut_val = lower_expr(lb, e->match_expr.scrutinee, nullptr);
        if (scrut_val == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
        WcSemType *scrut_ty = lb->fn->val_types[scrut_val];
        bool produces_val = (concrete_ty->kind != WC_TY_VOID && concrete_ty->kind != WC_TY_NEVER);
        WcWirLocalId res_slot =
            produces_val ? add_slot(lb, WC_STR_LIT("_match"), concrete_ty, false, false) : 0;
        WcWirBlockId merge_bb = new_block(lb, "match_end");

        for (usize i = 0; i < e->match_expr.arm_count; i++) {
            const WcMatchArm *arm = &e->match_expr.arms[i];
            WcWirBlockId body_bb = new_block(lb, "match_arm");
            WcWirBlockId next_bb = new_block(lb, "match_next");

            WcWirVal cond = lower_match_cond(lb, arm->pat, scrut_val, scrut_ty, line);
            emit_condbr(lb, cond, body_bb, next_bb, line);

            lb->cur_bb = body_bb;
            push_scope(lb);
            bind_match_pat(lb, arm->pat, scrut_val, scrut_ty, line, true);
            if (arm->guard != nullptr) {
                WcWirVal gv = lower_expr(lb, arm->guard, tc->t_bool);
                if (gv != WC_WIR_VAL_NONE && !block_is_terminated(lb, lb->cur_bb)) {
                    WcWirBlockId guarded_bb = new_block(lb, "match_guard_ok");
                    emit_condbr(lb, gv, guarded_bb, next_bb, line);
                    lb->cur_bb = guarded_bb;
                }
            }
            if (!block_is_terminated(lb, lb->cur_bb)) {
                WcWirVal av = lower_expr(lb, arm->body, produces_val ? concrete_ty : nullptr);
                if (produces_val && av != WC_WIR_VAL_NONE && !block_is_terminated(lb, lb->cur_bb)) {
                    emit_store(lb, emit_slot_addr(lb, res_slot, line), av, line);
                }
            }
            pop_scope(lb, true);
            emit_br(lb, merge_bb, line);

            lb->cur_bb = next_bb;
        }
        // Fallback after last arm (unreachable if exhaustive)
        emit_br(lb, merge_bb, line);

        lb->cur_bb = merge_bb;
        if (produces_val) {
            val = emit_load(lb, emit_slot_addr(lb, res_slot, line), concrete_ty, line);
        } else {
            val = emit_inst(lb, (WcWirInst){.op = WIR_CONST_VOID, .type = tc->t_void, .line = line},
                            true);
        }
        break;
    }

    case WC_EXPR_RETURN: {
        bool is_err_ret = (e->result_val.value != nullptr && e->result_val.value->kind == WC_EXPR_ERR);
        WcWirVal rv = WC_WIR_VAL_NONE;
        if (e->result_val.value != nullptr) {
            rv = lower_expr(lb, e->result_val.value, lb->fn->ret_type);
            if (rv == WC_WIR_VAL_NONE) return WC_WIR_VAL_NONE;
            rv = lower_coerce(lb, rv, lb->fn->ret_type, line);
        }
        run_defers(lb, 0, is_err_ret);
        emit_ret(lb, rv, line);
        return WC_WIR_VAL_NONE;
    }

    case WC_EXPR_BREAK: {
        if (lb->loop_count > 0) {
            WcLoopTarget lt = lb->loops[lb->loop_count - 1];
            run_defers(lb, lt.scope_depth, false);
            emit_br(lb, lt.break_bb, line);
        }
        return WC_WIR_VAL_NONE;
    }

    case WC_EXPR_CONTINUE: {
        if (lb->loop_count > 0) {
            WcLoopTarget lt = lb->loops[lb->loop_count - 1];
            run_defers(lb, lt.scope_depth, false);
            emit_br(lb, lt.cont_bb, line);
        }
        return WC_WIR_VAL_NONE;
    }
    }

    return lower_coerce(lb, val, expected, line);
}

static void lower_stmt(WcFnLowerer *lb, const WcStmt *s) {
    WcTypeCtx *tc = &lb->sema->types;
    u32 line = line_of(lb, s->span);

    switch (s->kind) {
    case WC_STMT_ERROR:
        return;

    case WC_STMT_VAR: {
        WcSemType *ty = nullptr;
        if (s->var_decl.type != nullptr) {
            ty = wc_sema_resolve_type(lb->sema, lb->sem_mod, s->var_decl.type, lb->tparams);
            if (lb->type_arg_count > 0) {
                ty = wc_ty_subst(tc, ty, lb->type_args, lb->type_arg_count);
            }
        } else if (s->var_decl.init != nullptr) {
            ty = wc_ty_default_lit(tc, expr_ty_subst(lb, s->var_decl.init));
        }
        if (ty == nullptr) ty = tc->t_i64;
        WcWirLocalId slot = bind_local(lb, s->var_decl.name, ty, false, false);
        if (s->var_decl.init != nullptr) {
            WcWirVal iv = lower_expr(lb, s->var_decl.init, ty);
            if (iv != WC_WIR_VAL_NONE && !block_is_terminated(lb, lb->cur_bb)) {
                emit_store(lb, emit_slot_addr(lb, slot, line), iv, line);
            }
        }
        return;
    }

    case WC_STMT_CONST: {
        WcSemType *ty =
            s->const_decl.type != nullptr
                ? wc_sema_resolve_type(lb->sema, lb->sem_mod, s->const_decl.type,
                                       (WcTypeParamScope){0})
                : wc_ty_default_lit(tc, wc_sema_get_expr_type(lb->sema, s->const_decl.init));
        WcWirLocalId slot = bind_local(lb, s->const_decl.name, ty, false, false);
        WcWirVal iv = lower_expr(lb, s->const_decl.init, ty);
        if (iv != WC_WIR_VAL_NONE && !block_is_terminated(lb, lb->cur_bb)) {
            emit_store(lb, emit_slot_addr(lb, slot, line), iv, line);
        }
        return;
    }

    case WC_STMT_RETURN: {
        bool is_err_ret = (s->ret.value != nullptr && s->ret.value->kind == WC_EXPR_ERR);
        WcWirVal rv = WC_WIR_VAL_NONE;
        if (s->ret.value != nullptr) {
            rv = lower_expr(lb, s->ret.value, lb->fn->ret_type);
            if (rv == WC_WIR_VAL_NONE) return;
            rv = lower_coerce(lb, rv, lb->fn->ret_type, line);
        }
        run_defers(lb, 0, is_err_ret);
        emit_ret(lb, rv, line);
        return;
    }

    case WC_STMT_DEFER:
    case WC_STMT_ERRDEFER: {
        if (lb->defer_count >= lb->defer_cap) {
            usize nc = lb->defer_cap == 0 ? 8 : lb->defer_cap * 2;
            lb->defers = (WcDeferEntry *)realloc(lb->defers, nc * sizeof(WcDeferEntry));
            lb->defer_cap = nc;
        }
        lb->defers[lb->defer_count++] = (WcDeferEntry){
            .body = s->defer_stmt.body,
            .scope_depth = lb->scope_depth,
            .is_errdefer = (s->kind == WC_STMT_ERRDEFER),
        };
        return;
    }

    case WC_STMT_WHILE: {
        WcWirBlockId cond_bb = new_block(lb, "while_cond");
        WcWirBlockId body_bb = new_block(lb, "while_body");
        WcWirBlockId exit_bb = new_block(lb, "while_exit");
        emit_br(lb, cond_bb, line);

        lb->cur_bb = cond_bb;
        WcWirVal cond = lower_expr(lb, s->while_stmt.cond, tc->t_bool);
        emit_condbr(lb, cond, body_bb, exit_bb, line);

        lb->cur_bb = body_bb;
        lb->loops[lb->loop_count++] =
            (WcLoopTarget){.break_bb = exit_bb, .cont_bb = cond_bb, .scope_depth = lb->scope_depth + 1};
        (void)lower_block(lb, &s->while_stmt.body, nullptr);
        lb->loop_count--;
        emit_br(lb, cond_bb, line);

        lb->cur_bb = exit_bb;
        return;
    }

    case WC_STMT_LOOP: {
        WcWirBlockId body_bb = new_block(lb, "loop_body");
        WcWirBlockId exit_bb = new_block(lb, "loop_exit");
        emit_br(lb, body_bb, line);

        lb->cur_bb = body_bb;
        lb->loops[lb->loop_count++] =
            (WcLoopTarget){.break_bb = exit_bb, .cont_bb = body_bb, .scope_depth = lb->scope_depth + 1};
        (void)lower_block(lb, &s->loop_stmt.body, nullptr);
        lb->loop_count--;
        emit_br(lb, body_bb, line);

        lb->cur_bb = exit_bb;
        return;
    }

    case WC_STMT_FOR: {
        const WcExpr *iter = s->for_stmt.iter;
        // Case A: Range `a..b` or `a..=b`
        if (iter->kind == WC_EXPR_BINARY &&
            (iter->binary.op == WC_BINOP_RANGE || iter->binary.op == WC_BINOP_RANGE_EQ)) {
            bool incl = (iter->binary.op == WC_BINOP_RANGE_EQ);
            WcWirVal start_v = lower_expr(lb, iter->binary.lhs, tc->t_i64);
            WcSemType *idx_ty = lb->fn->val_types[start_v];
            WcWirVal end_v = lower_expr(lb, iter->binary.rhs, idx_ty);

            push_scope(lb);
            WcWirLocalId ivar = add_slot(lb, WC_STR_LIT("_rng"), idx_ty, false, false);
            emit_store(lb, emit_slot_addr(lb, ivar, line), start_v, line);

            WcWirBlockId cond_bb = new_block(lb, "for_cond");
            WcWirBlockId body_bb = new_block(lb, "for_body");
            WcWirBlockId step_bb = new_block(lb, "for_step");
            WcWirBlockId exit_bb = new_block(lb, "for_exit");
            emit_br(lb, cond_bb, line);

            lb->cur_bb = cond_bb;
            WcWirVal cur_v = emit_load(lb, emit_slot_addr(lb, ivar, line), idx_ty, line);
            WcWirVal cond = emit_inst(
                lb,
                (WcWirInst){
                    .op = WIR_BINOP,
                    .type = tc->t_bool,
                    .line = line,
                    .binop = {.op = incl ? WC_BINOP_LTE : WC_BINOP_LT, .lhs = cur_v, .rhs = end_v},
                },
                true);
            emit_condbr(lb, cond, body_bb, exit_bb, line);

            lb->cur_bb = body_bb;
            push_scope(lb);
            bind_match_pat(lb, s->for_stmt.pat, cur_v, idx_ty, line, false);
            lb->loops[lb->loop_count++] = (WcLoopTarget){
                .break_bb = exit_bb, .cont_bb = step_bb, .scope_depth = lb->scope_depth};
            (void)lower_block(lb, &s->for_stmt.body, nullptr);
            lb->loop_count--;
            pop_scope(lb, true);
            emit_br(lb, step_bb, line);

            lb->cur_bb = step_bb;
            WcWirVal cur2 = emit_load(lb, emit_slot_addr(lb, ivar, line), idx_ty, line);
            WcWirVal one = emit_inst(
                lb, (WcWirInst){.op = WIR_CONST_INT, .type = idx_ty, .line = line, .int_val = 1},
                true);
            WcWirVal next_v = emit_inst(
                lb,
                (WcWirInst){.op = WIR_BINOP, .type = idx_ty, .line = line, .binop = {.op = WC_BINOP_ADD, .lhs = cur2, .rhs = one}},
                true);
            emit_store(lb, emit_slot_addr(lb, ivar, line), next_v, line);
            emit_br(lb, cond_bb, line);

            lb->cur_bb = exit_bb;
            pop_scope(lb, true);
            return;
        }

        // Case B: `CharIter` (`str.chars()`) or `LineIter` (`str.lines()`)
        WcWirVal it_val = lower_expr(lb, iter, nullptr);
        WcSemType *it_ty = lb->fn->val_types[it_val];
        bool is_char_it = (it_ty->kind == WC_TY_STRUCT &&
                           it_ty->strukt.def_id == lb->sema->t_char_iter->strukt.def_id);
        bool is_line_it = (it_ty->kind == WC_TY_STRUCT &&
                           it_ty->strukt.def_id == lb->sema->t_line_iter->strukt.def_id);
        if (is_char_it || is_line_it) {
            WcSemType *elem_ty = is_char_it ? tc->t_char : tc->t_str;
            push_scope(lb);
            WcWirLocalId it_slot = add_slot(lb, WC_STR_LIT("_it"), it_ty, false, false);
            WcWirLocalId el_slot = add_slot(lb, WC_STR_LIT("_elem"), elem_ty, false, false);
            emit_store(lb, emit_slot_addr(lb, it_slot, line), it_val, line);

            WcWirBlockId cond_bb = new_block(lb, "for_it_cond");
            WcWirBlockId body_bb = new_block(lb, "for_it_body");
            WcWirBlockId exit_bb = new_block(lb, "for_it_exit");
            emit_br(lb, cond_bb, line);

            lb->cur_bb = cond_bb;
            WcWirVal *cargs = WC_ARENA_ARRAY(&lb->wir_mod->arena, WcWirVal, 2);
            cargs[0] = emit_slot_addr(lb, it_slot, line);
            cargs[1] = emit_slot_addr(lb, el_slot, line);
            WcWirVal has_next = emit_inst(
                lb,
                (WcWirInst){
                    .op = WIR_CALL,
                    .type = tc->t_bool,
                    .line = line,
                    .call = {
                        .callee_name = is_char_it ? WC_STR_LIT("w_CharIter_next")
                                                  : WC_STR_LIT("w_LineIter_next"),
                        .args = cargs,
                        .arg_count = 2,
                    },
                },
                true);
            emit_condbr(lb, has_next, body_bb, exit_bb, line);

            lb->cur_bb = body_bb;
            push_scope(lb);
            WcWirVal ev = emit_load(lb, emit_slot_addr(lb, el_slot, line), elem_ty, line);
            bind_match_pat(lb, s->for_stmt.pat, ev, elem_ty, line, false);
            lb->loops[lb->loop_count++] = (WcLoopTarget){
                .break_bb = exit_bb, .cont_bb = cond_bb, .scope_depth = lb->scope_depth};
            (void)lower_block(lb, &s->for_stmt.body, nullptr);
            lb->loop_count--;
            pop_scope(lb, true);
            emit_br(lb, cond_bb, line);

            lb->cur_bb = exit_bb;
            pop_scope(lb, true);
            return;
        }

        // Case C: Slice or Array
        WcSemType *elem_ty =
            it_ty->kind == WC_TY_SLICE ? it_ty->slice.elem
                                       : (it_ty->kind == WC_TY_ARRAY ? it_ty->array.elem : tc->t_u8);
        push_scope(lb);
        WcWirLocalId ivar = add_slot(lb, WC_STR_LIT("_idx"), tc->t_usize, false, false);
        WcWirVal zero = emit_inst(
            lb, (WcWirInst){.op = WIR_CONST_INT, .type = tc->t_usize, .line = line, .int_val = 0},
            true);
        emit_store(lb, emit_slot_addr(lb, ivar, line), zero, line);
        WcWirVal len_v = emit_inst(
            lb, (WcWirInst){.op = WIR_SLICE_LEN, .type = tc->t_usize, .line = line, .single = {.val = it_val}},
            true);

        WcWirBlockId cond_bb = new_block(lb, "for_sl_cond");
        WcWirBlockId body_bb = new_block(lb, "for_sl_body");
        WcWirBlockId step_bb = new_block(lb, "for_sl_step");
        WcWirBlockId exit_bb = new_block(lb, "for_sl_exit");
        emit_br(lb, cond_bb, line);

        lb->cur_bb = cond_bb;
        WcWirVal idx_v = emit_load(lb, emit_slot_addr(lb, ivar, line), tc->t_usize, line);
        WcWirVal cond = emit_inst(
            lb,
            (WcWirInst){.op = WIR_BINOP, .type = tc->t_bool, .line = line, .binop = {.op = WC_BINOP_LT, .lhs = idx_v, .rhs = len_v}},
            true);
        emit_condbr(lb, cond, body_bb, exit_bb, line);

        lb->cur_bb = body_bb;
        push_scope(lb);
        WcWirVal ev = emit_inst(
            lb,
            (WcWirInst){.op = WIR_INDEX_GET, .type = elem_ty, .line = line, .idx = {.base = it_val, .index = idx_v}},
            true);
        bind_match_pat(lb, s->for_stmt.pat, ev, elem_ty, line, false);
        lb->loops[lb->loop_count++] =
            (WcLoopTarget){.break_bb = exit_bb, .cont_bb = step_bb, .scope_depth = lb->scope_depth};
        (void)lower_block(lb, &s->for_stmt.body, nullptr);
        lb->loop_count--;
        pop_scope(lb, true);
        emit_br(lb, step_bb, line);

        lb->cur_bb = step_bb;
        WcWirVal cur_i = emit_load(lb, emit_slot_addr(lb, ivar, line), tc->t_usize, line);
        WcWirVal one = emit_inst(
            lb, (WcWirInst){.op = WIR_CONST_INT, .type = tc->t_usize, .line = line, .int_val = 1},
            true);
        WcWirVal nxt = emit_inst(
            lb,
            (WcWirInst){.op = WIR_BINOP, .type = tc->t_usize, .line = line, .binop = {.op = WC_BINOP_ADD, .lhs = cur_i, .rhs = one}},
            true);
        emit_store(lb, emit_slot_addr(lb, ivar, line), nxt, line);
        emit_br(lb, cond_bb, line);

        lb->cur_bb = exit_bb;
        pop_scope(lb, true);
        return;
    }

    case WC_STMT_BREAK: {
        if (lb->loop_count > 0) {
            WcLoopTarget lt = lb->loops[lb->loop_count - 1];
            run_defers(lb, lt.scope_depth, false);
            emit_br(lb, lt.break_bb, line);
        }
        return;
    }

    case WC_STMT_CONTINUE: {
        if (lb->loop_count > 0) {
            WcLoopTarget lt = lb->loops[lb->loop_count - 1];
            run_defers(lb, lt.scope_depth, false);
            emit_br(lb, lt.cont_bb, line);
        }
        return;
    }

    case WC_STMT_EXPR:
        (void)lower_expr(lb, s->expr_stmt.expr, nullptr);
        return;
    }
}

static WcWirVal lower_block(WcFnLowerer *lb, const WcBlock *b, WcSemType *expected) {
    WcTypeCtx *tc = &lb->sema->types;
    push_scope(lb);
    WcWirVal last = WC_WIR_VAL_NONE;
    for (usize i = 0; i < b->stmt_count; i++) {
        if (block_is_terminated(lb, lb->cur_bb)) {
            break;
        }
        bool is_last = (i + 1 == b->stmt_count);
        if (is_last && b->stmts[i]->kind == WC_STMT_EXPR && expected != nullptr &&
            expected->kind != WC_TY_VOID) {
            last = lower_expr(lb, b->stmts[i]->expr_stmt.expr, expected);
        } else {
            lower_stmt(lb, b->stmts[i]);
        }
    }
    pop_scope(lb, true);
    if (block_is_terminated(lb, lb->cur_bb)) {
        return WC_WIR_VAL_NONE;
    }
    if (last == WC_WIR_VAL_NONE) {
        u32 line = line_of(lb, b->span);
        last = emit_inst(lb, (WcWirInst){.op = WIR_CONST_VOID, .type = tc->t_void, .line = line},
                         true);
    }
    return last;
}

static void add_wir_fn(WcWirModule *wmod, WcWirFn *fn) {
    if (wmod->fn_count >= wmod->fn_cap) {
        usize nc = wmod->fn_cap == 0 ? 16 : wmod->fn_cap * 2;
        wmod->fns = (WcWirFn **)realloc(wmod->fns, nc * sizeof(WcWirFn *));
        wmod->fn_cap = nc;
    }
    wmod->fns[wmod->fn_count++] = fn;
    if (fn->is_main) {
        wmod->main_fn = fn;
    }
}

static void lower_fn_item_ex(WcSemaCtx *sema, WcWirModule *wmod, WcSemModule *sem_mod,
                             WcSemModule *root_mod, const WcItem *item, WcStr mangled_name,
                             WcSemType *fn_type, bool is_main, WcSemType **type_args,
                             usize type_arg_count) {
    // Skip uninstantiated generic templates (when no concrete type_args supplied)
    if (item->fn_decl.generic_param_count > 0 && type_arg_count == 0) {
        return;
    }

    WcWirFn *fn = WC_ARENA_NEW(&wmod->arena, WcWirFn);
    fn->name = mangled_name;
    fn->orig_name = item->fn_decl.name;
    fn->file_id = sem_mod->file_id;
    const WcSourceFile *sf = wc_source_mgr_get(sema->sources, sem_mod->file_id);
    fn->decl_line = sf != nullptr ? wc_source_file_loc(sf, item->span.start).line : 1;
    fn->is_main = is_main;
    fn->is_extern = (item->fn_decl.extern_abi.len > 0);
    fn->extern_abi = item->fn_decl.extern_abi;
    fn->ret_type = fn_type != nullptr ? fn_type->fn.ret_type : sema->types.t_void;

    WcFnLowerer lb = {
        .sema = sema,
        .wir_mod = wmod,
        .sem_mod = sem_mod,
        .root_mod = root_mod,
        .fn = fn,
        .src_file = sf,
        .type_args = type_args,
        .type_arg_count = type_arg_count,
        .tparams = {.names = item->fn_decl.generic_params,
                    .count = item->fn_decl.generic_param_count},
    };

    for (usize i = 0; i < item->fn_decl.param_count; i++) {
        const WcParam *p = &item->fn_decl.params[i];
        WcSemType *pt = (fn_type != nullptr && i < fn_type->fn.param_count) ? fn_type->fn.params[i]
                                                                            : sema->types.t_i64;
        bool is_mut_ref = (pt->kind == WC_TY_REF && pt->ref.is_mut);
        bind_local(&lb, p->name, pt, true, is_mut_ref);
    }
    fn->param_count = item->fn_decl.param_count;

    if (item->fn_decl.has_body && !fn->is_extern) {
        lb.cur_bb = new_block(&lb, "entry");
        (void)lower_block(&lb, &item->fn_decl.body, nullptr);
        if (!block_is_terminated(&lb, lb.cur_bb)) {
            u32 end_line = sf != nullptr ? wc_source_file_loc(sf, item->span.end).line : 1;
            run_defers(&lb, 0, false);
            if (fn->ret_type->kind == WC_TY_VOID) {
                emit_ret(&lb, WC_WIR_VAL_NONE, end_line);
            } else {
                // Unreachable fallthrough (e.g. function ends in exhaustive match returning in all arms)
                fn->blocks[lb.cur_bb].term = (WcWirTerm){.kind = WIR_TERM_UNREACHABLE, .line = end_line};
            }
        }
    }

    free(lb.locals);
    free(lb.defers);
    add_wir_fn(wmod, fn);
}

static void lower_fn_item(WcSemaCtx *sema, WcWirModule *wmod, WcSemModule *sem_mod,
                          WcSemModule *root_mod, const WcItem *item, WcStr mangled_name,
                          WcSemType *fn_type, bool is_main) {
    lower_fn_item_ex(sema, wmod, sem_mod, root_mod, item, mangled_name, fn_type, is_main, nullptr,
                     0);
}

static void lower_test_item(WcSemaCtx *sema, WcWirModule *wmod, WcSemModule *sem_mod,
                            WcSemModule *root_mod, const WcItem *item, usize test_idx) {
    WcBuf nbuf;
    wc_buf_init(&nbuf);
    wc_buf_printf(&nbuf, "w_test_%zu", test_idx);
    WcStr tfn_name = wc_arena_str_copy(&wmod->arena, wc_buf_as_str(&nbuf));
    wc_buf_free(&nbuf);

    WcWirFn *fn = WC_ARENA_NEW(&wmod->arena, WcWirFn);
    fn->name = tfn_name;
    fn->orig_name = item->test_decl.name;
    fn->file_id = sem_mod->file_id;
    const WcSourceFile *sf = wc_source_mgr_get(sema->sources, sem_mod->file_id);
    fn->decl_line = sf != nullptr ? wc_source_file_loc(sf, item->span.start).line : 1;
    fn->is_test = true;
    fn->test_name = item->test_decl.name;
    fn->ret_type = sema->types.t_void;

    WcFnLowerer lb = {
        .sema = sema,
        .wir_mod = wmod,
        .sem_mod = sem_mod,
        .root_mod = root_mod,
        .fn = fn,
        .src_file = sf,
    };

    lb.cur_bb = new_block(&lb, "entry");
    (void)lower_block(&lb, &item->test_decl.body, nullptr);
    if (!block_is_terminated(&lb, lb.cur_bb)) {
        u32 end_line = sf != nullptr ? wc_source_file_loc(sf, item->span.end).line : 1;
        run_defers(&lb, 0, false);
        emit_ret(&lb, WC_WIR_VAL_NONE, end_line);
    }

    free(lb.locals);
    free(lb.defers);
    add_wir_fn(wmod, fn);
}

static void register_user_types_from_mod(WcWirModule *wmod, const WcSemModule *mod) {
    for (usize i = 0; i < mod->symbol_count; i++) {
        const WcSymbol *sym = mod->symbols[i];
        if (sym->is_builtin || sym->generic_param_count > 0 || sym->type == nullptr) continue;
        if (sym->kind == WC_SYM_STRUCT) {
            if (wmod->struct_count >= wmod->struct_cap) {
                usize nc = wmod->struct_cap == 0 ? 8 : wmod->struct_cap * 2;
                wmod->user_structs =
                    (WcSemType **)realloc(wmod->user_structs, nc * sizeof(WcSemType *));
                wmod->struct_cap = nc;
            }
            wmod->user_structs[wmod->struct_count++] = sym->type;
        } else if (sym->kind == WC_SYM_ENUM) {
            if (wmod->enum_count >= wmod->enum_cap) {
                usize nc = wmod->enum_cap == 0 ? 8 : wmod->enum_cap * 2;
                wmod->user_enums = (WcSemType **)realloc(wmod->user_enums, nc * sizeof(WcSemType *));
                wmod->enum_cap = nc;
            }
            wmod->user_enums[wmod->enum_count++] = sym->type;
        }
    }
}

WcWirModule *wc_wir_lower(WcSemaCtx *sema, WcSemModule *root_mod) {
    WcWirModule *wmod = (WcWirModule *)calloc(1, sizeof(WcWirModule));
    wc_arena_init(&wmod->arena, 128 * 1024);
    wmod->sources = sema->sources;
    wmod->entry_file_id = root_mod->file_id;

    // Collect structs, enums, and functions across all non-builtin loaded modules
    for (usize mi = 0; mi < sema->module_count; mi++) {
        WcSemModule *m = sema->modules[mi];
        if (m->is_builtin || m->ast == nullptr) continue;
        register_user_types_from_mod(wmod, m);
    }

    usize test_counter = 0;
    for (usize mi = 0; mi < sema->module_count; mi++) {
        WcSemModule *m = sema->modules[mi];
        if (m->is_builtin || m->ast == nullptr) continue;
        bool is_root = (m == root_mod);

        for (usize i = 0; i < m->ast->item_count; i++) {
            const WcItem *item = m->ast->items[i];
            if (item->kind == WC_ITEM_FN) {
                WcSymbol *sym = wc_sema_find_in_module(m, item->fn_decl.name);
                if (sym == nullptr) continue;
                bool is_main = is_root && wc_str_eq_cstr(item->fn_decl.name, "main");
                WcStr mname = item->fn_decl.extern_abi.len > 0
                                  ? item->fn_decl.name
                                  : mangle_user_fn(&wmod->arena, m, item->fn_decl.name, is_root);
                lower_fn_item(sema, wmod, m, root_mod, item, mname, sym->type, is_main);
            } else if (item->kind == WC_ITEM_TEST && is_root) {
                lower_test_item(sema, wmod, m, root_mod, item, test_counter++);
            } else if (item->kind == WC_ITEM_IMPL && item->impl_decl.generic_param_count == 0) {
                WcSemType *target_ty = wc_sema_resolve_type(
                    sema, m, item->impl_decl.target_type, (WcTypeParamScope){0});
                WcDefId target_def = WC_DEF_NONE;
                WcStr target_name = WC_STR_EMPTY;
                if (target_ty->kind == WC_TY_STRUCT) {
                    target_def = target_ty->strukt.def_id;
                    target_name = target_ty->strukt.name;
                } else if (target_ty->kind == WC_TY_ENUM) {
                    target_def = target_ty->enm.def_id;
                    target_name = target_ty->enm.name;
                }
                for (usize j = 0; j < item->impl_decl.item_count; j++) {
                    const WcItem *member = item->impl_decl.items[j];
                    if (member->kind != WC_ITEM_FN) continue;
                    WcMethodEntry *me =
                        wc_sema_find_method(sema, target_def, member->fn_decl.name);
                    WcStr mname =
                        mangle_method_name(&wmod->arena, target_name, member->fn_decl.name, false);
                    lower_fn_item(sema, wmod, m, root_mod, member, mname,
                                  me != nullptr ? me->sym->type : nullptr, false);
                }
            }
        }
    }

    // Lower concrete monomorphized generic structs & generic functions from `sema->monos`!
    for (usize i = 0; i < sema->mono_count; i++) {
        const WcMonoInstance *mono = &sema->monos[i];
        if (mono->generic_def_id == WC_DEF_NONE || mono->generic_def_id >= sema->def_count) {
            continue;
        }
        const WcSymbol *gsym = sema->defs[mono->generic_def_id];
        if (gsym == nullptr || gsym->is_builtin || gsym->ast_item == nullptr) continue;

        if (gsym->kind == WC_SYM_STRUCT && mono->instantiated_type != nullptr) {
            if (wmod->struct_count >= wmod->struct_cap) {
                usize nc = wmod->struct_cap == 0 ? 8 : wmod->struct_cap * 2;
                wmod->user_structs =
                    (WcSemType **)realloc(wmod->user_structs, nc * sizeof(WcSemType *));
                wmod->struct_cap = nc;
            }
            wmod->user_structs[wmod->struct_count++] = mono->instantiated_type;
        } else if (gsym->kind == WC_SYM_FN && gsym->ast_item->kind == WC_ITEM_FN &&
                   gsym->ast_item->fn_decl.has_body) {
            WcSemModule *owner_mod = sema->modules[gsym->module_id];
            WcStr base = mangle_user_fn(&wmod->arena, owner_mod, gsym->name, owner_mod == root_mod);
            WcStr mono_name =
                mangle_mono_fn(&wmod->arena, base, mono->type_args, mono->type_arg_count);
            lower_fn_item_ex(sema, wmod, owner_mod, root_mod, gsym->ast_item, mono_name,
                             mono->instantiated_type, false, mono->type_args, mono->type_arg_count);
        }
    }

    wc_wir_optimize(wmod);
    return wmod;
}

void wc_wir_module_free(WcWirModule *mod) {
    if (mod == nullptr) return;
    for (usize i = 0; i < mod->fn_count; i++) {
        WcWirFn *fn = mod->fns[i];
        for (usize b = 0; b < fn->block_count; b++) {
            free(fn->blocks[b].insts);
        }
        free(fn->blocks);
        free(fn->locals);
        free(fn->val_types);
    }
    free(mod->fns);
    free(mod->user_structs);
    free(mod->user_enums);
    free(mod->consts);
    wc_arena_free(&mod->arena);
    free(mod);
}
