#include "ir/wir.h"

static bool check_val_ref(const WcWirFn *fn, WcWirVal v, const bool *defined, WcDiagEngine *diags,
                          const char *ctx_msg) {
    if (v == WC_WIR_VAL_NONE) return true;
    if (v >= fn->val_count) {
        if (diags) {
            wc_diag_emit(diags, WC_DIAG_ERROR, "W0901", (WcSpan){fn->file_id, 0, 0},
                         "WIR verifier: out-of-range SSA value %%%u in `%.*s` (%s)", v,
                         (int)fn->name.len, fn->name.data, ctx_msg);
        }
        return false;
    }
    if (!defined[v]) {
        if (diags) {
            wc_diag_emit(diags, WC_DIAG_ERROR, "W0902", (WcSpan){fn->file_id, 0, 0},
                         "WIR verifier: use of undefined SSA value %%%u in `%.*s` (%s)", v,
                         (int)fn->name.len, fn->name.data, ctx_msg);
        }
        return false;
    }
    if (fn->val_types[v] == nullptr) {
        if (diags) {
            wc_diag_emit(diags, WC_DIAG_ERROR, "W0903", (WcSpan){fn->file_id, 0, 0},
                         "WIR verifier: untyped SSA value %%%u in `%.*s`", v, (int)fn->name.len,
                         fn->name.data);
        }
        return false;
    }
    return true;
}

bool wc_wir_verify(const WcWirModule *mod, WcDiagEngine *diags) {
    bool ok = true;

    for (usize fi = 0; fi < mod->fn_count; fi++) {
        const WcWirFn *fn = mod->fns[fi];
        if (fn->is_extern) continue;

        if (fn->block_count == 0) {
            if (diags) {
                wc_diag_emit(diags, WC_DIAG_ERROR, "W0900", (WcSpan){fn->file_id, 0, 0},
                             "WIR verifier: function `%.*s` has no basic blocks", (int)fn->name.len,
                             fn->name.data);
            }
            ok = false;
            continue;
        }

        // First collect all defined SSA values (verify single definition!)
        bool *defined = fn->val_count > 0 ? (bool *)calloc(fn->val_count, sizeof(bool)) : nullptr;
        for (usize bi = 0; bi < fn->block_count; bi++) {
            const WcWirBlock *bb = &fn->blocks[bi];
            for (usize ii = 0; ii < bb->inst_count; ii++) {
                const WcWirInst *inst = &bb->insts[ii];
                if (inst->dst != WC_WIR_VAL_NONE) {
                    if (inst->dst >= fn->val_count) {
                        ok = false;
                    } else if (defined[inst->dst]) {
                        if (diags) {
                            wc_diag_emit(diags, WC_DIAG_ERROR, "W0904", (WcSpan){fn->file_id, 0, 0},
                                         "WIR verifier: duplicate SSA def %%%u in `%.*s`",
                                         inst->dst, (int)fn->name.len, fn->name.data);
                        }
                        ok = false;
                    } else {
                        defined[inst->dst] = true;
                    }
                }
            }
        }

        // Validate every instruction operand, slot index, and block terminator
        for (usize bi = 0; bi < fn->block_count; bi++) {
            const WcWirBlock *bb = &fn->blocks[bi];
            for (usize ii = 0; ii < bb->inst_count; ii++) {
                const WcWirInst *inst = &bb->insts[ii];
                switch (inst->op) {
                case WIR_SLOT_ADDR:
                    if (inst->slot >= fn->local_count) {
                        if (diags) {
                            wc_diag_emit(diags, WC_DIAG_ERROR, "W0905", (WcSpan){fn->file_id, 0, 0},
                                         "WIR verifier: invalid local slot $%u in `%.*s`",
                                         inst->slot, (int)fn->name.len, fn->name.data);
                        }
                        ok = false;
                    }
                    break;
                case WIR_LOAD:
                    ok &= check_val_ref(fn, inst->mem.ptr, defined, diags, "load");
                    break;
                case WIR_STORE:
                    ok &= check_val_ref(fn, inst->mem.ptr, defined, diags, "store ptr");
                    ok &= check_val_ref(fn, inst->mem.val, defined, diags, "store val");
                    break;
                case WIR_FIELD_ADDR:
                case WIR_FIELD_GET:
                    ok &= check_val_ref(fn, inst->field.base, defined, diags, "field");
                    break;
                case WIR_INDEX_ADDR:
                case WIR_INDEX_GET:
                    ok &= check_val_ref(fn, inst->idx.base, defined, diags, "index base");
                    ok &= check_val_ref(fn, inst->idx.index, defined, diags, "index idx");
                    break;
                case WIR_SLICE_LEN:
                case WIR_ENUM_TAG:
                case WIR_OPTION_SOME:
                case WIR_OPTION_IS_SOME:
                case WIR_OPTION_UNWRAP:
                case WIR_EU_OK:
                case WIR_EU_ERR:
                case WIR_EU_IS_ERR:
                case WIR_EU_UNWRAP_OK:
                case WIR_EU_UNWRAP_ERR:
                    ok &= check_val_ref(fn, inst->single.val, defined, diags, "single op");
                    break;
                case WIR_UNOP:
                    ok &= check_val_ref(fn, inst->unop.operand, defined, diags, "unop");
                    break;
                case WIR_BINOP:
                    ok &= check_val_ref(fn, inst->binop.lhs, defined, diags, "binop lhs");
                    ok &= check_val_ref(fn, inst->binop.rhs, defined, diags, "binop rhs");
                    break;
                case WIR_CAST:
                    ok &= check_val_ref(fn, inst->cast.src, defined, diags, "cast");
                    break;
                case WIR_STRUCT_INIT:
                    for (usize k = 0; k < inst->struct_init.field_count; k++) {
                        ok &= check_val_ref(fn, inst->struct_init.field_vals[k], defined, diags,
                                            "struct field");
                    }
                    break;
                case WIR_ARRAY_INIT:
                    for (usize k = 0; k < inst->array_init.elem_count; k++) {
                        ok &= check_val_ref(fn, inst->array_init.elems[k], defined, diags,
                                            "array elem");
                    }
                    break;
                case WIR_ENUM_INIT:
                    for (usize k = 0; k < inst->enum_init.arg_count; k++) {
                        ok &= check_val_ref(fn, inst->enum_init.args[k], defined, diags,
                                            "enum arg");
                    }
                    break;
                case WIR_ENUM_PAYLOAD:
                    ok &= check_val_ref(fn, inst->enum_acc.val, defined, diags, "enum payload");
                    break;
                case WIR_INTERP_FMT:
                    for (usize k = 0; k < inst->interp.val_count; k++) {
                        ok &= check_val_ref(fn, inst->interp.vals[k], defined, diags, "interp");
                    }
                    break;
                case WIR_CALL:
                case WIR_CALL_INDIRECT:
                    if (inst->op == WIR_CALL_INDIRECT) {
                        ok &= check_val_ref(fn, inst->call.callee_val, defined, diags, "callee");
                    }
                    for (usize k = 0; k < inst->call.arg_count; k++) {
                        ok &= check_val_ref(fn, inst->call.args[k], defined, diags, "call arg");
                    }
                    break;
                default:
                    break;
                }
            }

            // Terminator check
            switch (bb->term.kind) {
            case WIR_TERM_NONE:
                if (diags) {
                    wc_diag_emit(diags, WC_DIAG_ERROR, "W0906", (WcSpan){fn->file_id, 0, 0},
                                 "WIR verifier: block bb%u in `%.*s` has no terminator", bb->id,
                                 (int)fn->name.len, fn->name.data);
                }
                ok = false;
                break;
            case WIR_TERM_BR:
                if (bb->term.target >= fn->block_count) {
                    if (diags) {
                        wc_diag_emit(diags, WC_DIAG_ERROR, "W0907", (WcSpan){fn->file_id, 0, 0},
                                     "WIR verifier: branch target bb%u out of bounds in `%.*s`",
                                     bb->term.target, (int)fn->name.len, fn->name.data);
                    }
                    ok = false;
                }
                break;
            case WIR_TERM_CONDBR:
                ok &= check_val_ref(fn, bb->term.condbr.cond, defined, diags, "condbr");
                if (bb->term.condbr.then_bb >= fn->block_count ||
                    bb->term.condbr.else_bb >= fn->block_count) {
                    if (diags) {
                        wc_diag_emit(diags, WC_DIAG_ERROR, "W0907", (WcSpan){fn->file_id, 0, 0},
                                     "WIR verifier: condbr target out of bounds in `%.*s`",
                                     (int)fn->name.len, fn->name.data);
                    }
                    ok = false;
                }
                break;
            case WIR_TERM_RET:
                ok &= check_val_ref(fn, bb->term.ret.val, defined, diags, "ret");
                break;
            case WIR_TERM_UNREACHABLE:
                break;
            }
        }
        free(defined);
    }

    return ok;
}

void wc_wir_print(const WcWirModule *mod, WcBuf *out) {
    for (usize i = 0; i < mod->fn_count; i++) {
        const WcWirFn *fn = mod->fns[i];
        if (fn->is_extern) {
            wc_buf_printf(out, "extern \"%.*s\" ", (int)fn->extern_abi.len, fn->extern_abi.data);
        }
        wc_buf_printf(out, "fn @%.*s(", (int)fn->name.len, fn->name.data);
        for (usize p = 0; p < fn->param_count; p++) {
            if (p > 0) wc_buf_push_cstr(out, ", ");
            wc_buf_printf(out, "$%u(%.*s): ", fn->locals[p].id, (int)fn->locals[p].name.len,
                          fn->locals[p].name.data);
            wc_ty_format(fn->locals[p].type, out);
        }
        wc_buf_push_cstr(out, ") -> ");
        wc_ty_format(fn->ret_type, out);
        if (fn->is_extern) {
            wc_buf_push_char(out, '\n');
            continue;
        }
        wc_buf_push_cstr(out, " {\n");
        for (usize l = fn->param_count; l < fn->local_count; l++) {
            wc_buf_printf(out, "  slot $%u(%.*s): ", fn->locals[l].id, (int)fn->locals[l].name.len,
                          fn->locals[l].name.data);
            wc_ty_format(fn->locals[l].type, out);
            wc_buf_push_char(out, '\n');
        }
        for (usize bi = 0; bi < fn->block_count; bi++) {
            const WcWirBlock *bb = &fn->blocks[bi];
            wc_buf_printf(out, "bb%u", bb->id);
            if (bb->label.len > 0) {
                wc_buf_printf(out, " (%.*s)", (int)bb->label.len, bb->label.data);
            }
            wc_buf_push_cstr(out, ":\n");
            for (usize ii = 0; ii < bb->inst_count; ii++) {
                const WcWirInst *inst = &bb->insts[ii];
                wc_buf_push_cstr(out, "  ");
                if (inst->dst != WC_WIR_VAL_NONE) {
                    wc_buf_printf(out, "%%%u: ", inst->dst);
                    wc_ty_format(inst->type, out);
                    wc_buf_push_cstr(out, " = ");
                }
                switch (inst->op) {
                case WIR_CONST_INT:
                    wc_buf_printf(out, "const_int %lld", (long long)inst->int_val);
                    break;
                case WIR_CONST_FLOAT:
                    wc_buf_printf(out, "const_float %g", inst->float_val);
                    break;
                case WIR_CONST_BOOL:
                    wc_buf_printf(out, "const_bool %s", inst->bool_val ? "true" : "false");
                    break;
                case WIR_CONST_CHAR:
                    wc_buf_printf(out, "const_char %u", inst->char_val);
                    break;
                case WIR_CONST_STR:
                    wc_buf_push_cstr(out, "const_str ");
                    wc_buf_push_json_str(out, inst->str_val);
                    break;
                case WIR_CONST_NONE: wc_buf_push_cstr(out, "const_none"); break;
                case WIR_CONST_VOID: wc_buf_push_cstr(out, "const_void"); break;
                case WIR_UNINIT: wc_buf_push_cstr(out, "uninit"); break;
                case WIR_SLOT_ADDR: wc_buf_printf(out, "slot_addr $%u", inst->slot); break;
                case WIR_LOAD: wc_buf_printf(out, "load %%%u", inst->mem.ptr); break;
                case WIR_STORE:
                    wc_buf_printf(out, "store %%%u, %%%u", inst->mem.ptr, inst->mem.val);
                    break;
                case WIR_FIELD_ADDR:
                    wc_buf_printf(out, "field_addr %%%u.%.*s", inst->field.base,
                                  (int)inst->field.field.len, inst->field.field.data);
                    break;
                case WIR_FIELD_GET:
                    wc_buf_printf(out, "field_get %%%u.%.*s", inst->field.base,
                                  (int)inst->field.field.len, inst->field.field.data);
                    break;
                case WIR_INDEX_ADDR:
                    wc_buf_printf(out, "index_addr %%%u[%%%u]", inst->idx.base, inst->idx.index);
                    break;
                case WIR_INDEX_GET:
                    wc_buf_printf(out, "index_get %%%u[%%%u]", inst->idx.base, inst->idx.index);
                    break;
                case WIR_SLICE_LEN: wc_buf_printf(out, "slice_len %%%u", inst->single.val); break;
                case WIR_UNOP:
                    wc_buf_printf(out, "unop(%s) %%%u", wc_unop_str(inst->unop.op),
                                  inst->unop.operand);
                    break;
                case WIR_BINOP:
                    wc_buf_printf(out, "binop(%s) %%%u, %%%u", wc_binop_str(inst->binop.op),
                                  inst->binop.lhs, inst->binop.rhs);
                    break;
                case WIR_CAST:
                    wc_buf_printf(out, "cast %%%u as ", inst->cast.src);
                    wc_ty_format(inst->cast.target, out);
                    break;
                case WIR_STRUCT_INIT:
                    wc_buf_push_cstr(out, "struct_init { ");
                    for (usize k = 0; k < inst->struct_init.field_count; k++) {
                        if (k > 0) wc_buf_push_cstr(out, ", ");
                        wc_buf_printf(out, "%.*s: %%%u", (int)inst->struct_init.field_names[k].len,
                                      inst->struct_init.field_names[k].data,
                                      inst->struct_init.field_vals[k]);
                    }
                    wc_buf_push_cstr(out, " }");
                    break;
                case WIR_ARRAY_INIT:
                    wc_buf_push_cstr(out, "array_init [");
                    for (usize k = 0; k < inst->array_init.elem_count; k++) {
                        if (k > 0) wc_buf_push_cstr(out, ", ");
                        wc_buf_printf(out, "%%%u", inst->array_init.elems[k]);
                    }
                    wc_buf_push_char(out, ']');
                    break;
                case WIR_ENUM_INIT:
                    wc_buf_printf(out, "enum_init #%u(%.*s)(", inst->enum_init.variant_idx,
                                  (int)inst->enum_init.variant_name.len,
                                  inst->enum_init.variant_name.data);
                    for (usize k = 0; k < inst->enum_init.arg_count; k++) {
                        if (k > 0) wc_buf_push_cstr(out, ", ");
                        wc_buf_printf(out, "%%%u", inst->enum_init.args[k]);
                    }
                    wc_buf_push_char(out, ')');
                    break;
                case WIR_ENUM_TAG: wc_buf_printf(out, "enum_tag %%%u", inst->single.val); break;
                case WIR_ENUM_PAYLOAD:
                    wc_buf_printf(out, "enum_payload %%%u.#%u.%u", inst->enum_acc.val,
                                  inst->enum_acc.variant_idx, inst->enum_acc.field_idx);
                    break;
                case WIR_OPTION_SOME: wc_buf_printf(out, "some %%%u", inst->single.val); break;
                case WIR_OPTION_IS_SOME: wc_buf_printf(out, "is_some %%%u", inst->single.val); break;
                case WIR_OPTION_UNWRAP: wc_buf_printf(out, "unwrap_opt %%%u", inst->single.val); break;
                case WIR_EU_OK: wc_buf_printf(out, "ok %%%u", inst->single.val); break;
                case WIR_EU_ERR: wc_buf_printf(out, "err %%%u", inst->single.val); break;
                case WIR_EU_IS_ERR: wc_buf_printf(out, "is_err %%%u", inst->single.val); break;
                case WIR_EU_UNWRAP_OK: wc_buf_printf(out, "unwrap_ok %%%u", inst->single.val); break;
                case WIR_EU_UNWRAP_ERR: wc_buf_printf(out, "unwrap_err %%%u", inst->single.val); break;
                case WIR_INTERP_FMT:
                    wc_buf_printf(out, "interp_fmt(%zu parts, %zu vals)", inst->interp.part_count,
                                  inst->interp.val_count);
                    break;
                case WIR_CALL:
                    wc_buf_printf(out, "call @%.*s(", (int)inst->call.callee_name.len,
                                  inst->call.callee_name.data);
                    for (usize k = 0; k < inst->call.arg_count; k++) {
                        if (k > 0) wc_buf_push_cstr(out, ", ");
                        wc_buf_printf(out, "%%%u", inst->call.args[k]);
                    }
                    wc_buf_push_char(out, ')');
                    break;
                case WIR_CALL_INDIRECT:
                    wc_buf_printf(out, "call_indirect %%%u(", inst->call.callee_val);
                    for (usize k = 0; k < inst->call.arg_count; k++) {
                        if (k > 0) wc_buf_push_cstr(out, ", ");
                        wc_buf_printf(out, "%%%u", inst->call.args[k]);
                    }
                    wc_buf_push_char(out, ')');
                    break;
                }
                wc_buf_push_char(out, '\n');
            }
            wc_buf_push_cstr(out, "  ");
            switch (bb->term.kind) {
            case WIR_TERM_NONE: wc_buf_push_cstr(out, "<unterminated>\n"); break;
            case WIR_TERM_BR: wc_buf_printf(out, "br bb%u\n", bb->term.target); break;
            case WIR_TERM_CONDBR:
                wc_buf_printf(out, "condbr %%%u, bb%u, bb%u\n", bb->term.condbr.cond,
                              bb->term.condbr.then_bb, bb->term.condbr.else_bb);
                break;
            case WIR_TERM_RET:
                if (bb->term.ret.val == WC_WIR_VAL_NONE) wc_buf_push_cstr(out, "ret\n");
                else wc_buf_printf(out, "ret %%%u\n", bb->term.ret.val);
                break;
            case WIR_TERM_UNREACHABLE: wc_buf_push_cstr(out, "unreachable\n"); break;
            }
        }
        wc_buf_push_cstr(out, "}\n\n");
    }
}

// --- WIR Optimization Pass (Constant Folding + Unreachable Block Elimination) ---

typedef enum WcOptConstKind : u8 {
    OPT_CONST_NONE = 0,
    OPT_CONST_INT,
    OPT_CONST_BOOL,
} WcOptConstKind;

typedef struct WcOptConst {
    WcOptConstKind kind;
    i64 iv;
    bool bv;
} WcOptConst;

static bool opt_int_info(const WcSemType *t, bool *out_signed, u32 *out_bits) {
    if (t == nullptr) return false;
    switch (t->kind) {
    case WC_TY_I8: *out_signed = true; *out_bits = 8; return true;
    case WC_TY_I16: *out_signed = true; *out_bits = 16; return true;
    case WC_TY_I32: *out_signed = true; *out_bits = 32; return true;
    case WC_TY_I64:
    case WC_TY_INT_LIT: *out_signed = true; *out_bits = 64; return true;
    case WC_TY_ISIZE: *out_signed = true; *out_bits = (u32)(sizeof(isize) * 8); return true;
    case WC_TY_U8: *out_signed = false; *out_bits = 8; return true;
    case WC_TY_U16: *out_signed = false; *out_bits = 16; return true;
    case WC_TY_U32: *out_signed = false; *out_bits = 32; return true;
    case WC_TY_U64: *out_signed = false; *out_bits = 64; return true;
    case WC_TY_USIZE: *out_signed = false; *out_bits = (u32)(sizeof(usize) * 8); return true;
    default: return false;
    }
}

static u64 opt_bit_mask(u32 bits) {
    return bits >= 64 ? UINT64_MAX : ((1ULL << bits) - 1ULL);
}

static i64 opt_sign_extend(u64 v, u32 bits) {
    if (bits >= 64) return (i64)v;
    u64 mask = (1ULL << bits) - 1ULL;
    u64 sign_bit = 1ULL << (bits - 1U);
    v &= mask;
    if ((v & sign_bit) != 0) {
        v |= ~mask;
    }
    return (i64)v;
}

static i64 opt_signed_min(u32 bits) {
    if (bits >= 64) return INT64_MIN;
    return -(i64)(1ULL << (bits - 1U));
}

static i64 opt_signed_max(u32 bits) {
    if (bits >= 64) return INT64_MAX;
    return (i64)((1ULL << (bits - 1U)) - 1ULL);
}

static bool opt_signed_fits(i64 v, u32 bits) {
    return v >= opt_signed_min(bits) && v <= opt_signed_max(bits);
}

static bool opt_safe_mul_i64(i64 a, i64 b, i64 *out) {
    if (a == 0 || b == 0) {
        *out = 0;
        return true;
    }
    if ((a == INT64_MIN && b == -1) || (b == INT64_MIN && a == -1)) {
        return false;
    }
    bool neg = (a < 0) != (b < 0);
    u64 ua = a < 0 ? (u64)(-(a + 1)) + 1ULL : (u64)a;
    u64 ub = b < 0 ? (u64)(-(b + 1)) + 1ULL : (u64)b;
    u64 limit = neg ? ((u64)INT64_MAX + 1ULL) : (u64)INT64_MAX;
    if (ua > limit / ub) {
        return false;
    }
    u64 prod = ua * ub;
    if (neg) {
        *out = (prod == (u64)INT64_MAX + 1ULL) ? INT64_MIN : -(i64)prod;
    } else {
        *out = (i64)prod;
    }
    return true;
}

static bool opt_fold_unop(WcWirInst *inst, const WcOptConst *consts, usize val_count) {
    WcWirVal opv = inst->unop.operand;
    if (opv >= val_count) return false;
    WcOptConst c = consts[opv];

    if (inst->unop.op == WC_UNOP_NOT && c.kind == OPT_CONST_BOOL) {
        inst->op = WIR_CONST_BOOL;
        inst->bool_val = !c.bv;
        return true;
    }
    if (c.kind != OPT_CONST_INT) return false;

    bool is_signed = false;
    u32 bits = 0;
    if (!opt_int_info(inst->type, &is_signed, &bits)) return false;

    if (inst->unop.op == WC_UNOP_NEG) {
        if (!is_signed) return false;
        i64 sa = opt_sign_extend((u64)c.iv, bits);
        if (sa != c.iv || sa == opt_signed_min(bits)) return false;
        inst->op = WIR_CONST_INT;
        inst->int_val = -sa;
        return true;
    }
    if (inst->unop.op == WC_UNOP_BITNOT) {
        u64 mask = opt_bit_mask(bits);
        u64 ur = (~(u64)c.iv) & mask;
        inst->op = WIR_CONST_INT;
        inst->int_val = is_signed ? opt_sign_extend(ur, bits) : (i64)ur;
        return true;
    }
    return false;
}

static bool opt_fold_binop(WcWirFn *fn, WcWirInst *inst, const WcOptConst *consts) {
    WcWirVal lv = inst->binop.lhs;
    WcWirVal rv = inst->binop.rhs;
    if (lv >= fn->val_count || rv >= fn->val_count) return false;
    WcOptConst ca = consts[lv];
    WcOptConst cb = consts[rv];
    if (ca.kind == OPT_CONST_NONE || ca.kind != cb.kind) return false;

    WcBinOp op = inst->binop.op;

    if (ca.kind == OPT_CONST_BOOL) {
        bool res = false;
        switch (op) {
        case WC_BINOP_EQ: res = (ca.bv == cb.bv); break;
        case WC_BINOP_NEQ: res = (ca.bv != cb.bv); break;
        case WC_BINOP_AND: res = (ca.bv && cb.bv); break;
        case WC_BINOP_OR: res = (ca.bv || cb.bv); break;
        default: return false;
        }
        inst->op = WIR_CONST_BOOL;
        inst->bool_val = res;
        return true;
    }

    // Integer binary constant folding
    const WcSemType *lt = fn->val_types[lv];
    const WcSemType *rt = fn->val_types[rv];
    if (lt == nullptr || rt == nullptr || !wc_ty_eq(lt, rt)) return false;

    bool is_signed = false;
    u32 bits = 0;
    if (!opt_int_info(lt, &is_signed, &bits)) return false;

    u64 mask = opt_bit_mask(bits);
    u64 ua = (u64)ca.iv & mask;
    u64 ub = (u64)cb.iv & mask;
    i64 sa = opt_sign_extend(ua, bits);
    i64 sb = opt_sign_extend(ub, bits);

    // Ensure original constants already fit in their declared bit width
    if (is_signed) {
        if (sa != ca.iv || sb != cb.iv) return false;
    } else {
        if (ua != (u64)ca.iv || ub != (u64)cb.iv) return false;
    }

    // Comparisons -> bool (never overflow/trap)
    if (op >= WC_BINOP_EQ && op <= WC_BINOP_GTE) {
        bool res = false;
        if (is_signed) {
            switch (op) {
            case WC_BINOP_EQ: res = (sa == sb); break;
            case WC_BINOP_NEQ: res = (sa != sb); break;
            case WC_BINOP_LT: res = (sa < sb); break;
            case WC_BINOP_LTE: res = (sa <= sb); break;
            case WC_BINOP_GT: res = (sa > sb); break;
            case WC_BINOP_GTE: res = (sa >= sb); break;
            default: return false;
            }
        } else {
            switch (op) {
            case WC_BINOP_EQ: res = (ua == ub); break;
            case WC_BINOP_NEQ: res = (ua != ub); break;
            case WC_BINOP_LT: res = (ua < ub); break;
            case WC_BINOP_LTE: res = (ua <= ub); break;
            case WC_BINOP_GT: res = (ua > ub); break;
            case WC_BINOP_GTE: res = (ua >= ub); break;
            default: return false;
            }
        }
        inst->op = WIR_CONST_BOOL;
        inst->bool_val = res;
        return true;
    }

    // Safe (trap-preserving) arithmetic: only fold when guaranteed not to overflow!
    if (op == WC_BINOP_ADD || op == WC_BINOP_SUB || op == WC_BINOP_MUL) {
        if (is_signed) {
            i64 sr = 0;
            if (op == WC_BINOP_ADD) {
                if ((sb > 0 && sa > INT64_MAX - sb) || (sb < 0 && sa < INT64_MIN - sb)) {
                    return false;
                }
                sr = sa + sb;
            } else if (op == WC_BINOP_SUB) {
                if ((sb < 0 && sa > INT64_MAX + sb) || (sb > 0 && sa < INT64_MIN + sb)) {
                    return false;
                }
                sr = sa - sb;
            } else {
                if (!opt_safe_mul_i64(sa, sb, &sr)) return false;
            }
            if (!opt_signed_fits(sr, bits)) return false;
            inst->op = WIR_CONST_INT;
            inst->int_val = sr;
            return true;
        } else {
            u64 ur = 0;
            if (op == WC_BINOP_ADD) {
                if (ub > UINT64_MAX - ua) return false;
                ur = ua + ub;
            } else if (op == WC_BINOP_SUB) {
                if (ua < ub) return false;
                ur = ua - ub;
            } else {
                if (ua != 0 && ub > UINT64_MAX / ua) return false;
                ur = ua * ub;
            }
            if (ur > mask) return false;
            inst->op = WIR_CONST_INT;
            inst->int_val = (i64)ur;
            return true;
        }
    }

    // Explicit wrapping arithmetic (+%, -%, *%) always wraps cleanly
    if (op == WC_BINOP_WRAP_ADD || op == WC_BINOP_WRAP_SUB || op == WC_BINOP_WRAP_MUL) {
        u64 ur = 0;
        if (op == WC_BINOP_WRAP_ADD) ur = (ua + ub) & mask;
        else if (op == WC_BINOP_WRAP_SUB) ur = (ua - ub) & mask;
        else ur = (ua * ub) & mask;
        inst->op = WIR_CONST_INT;
        inst->int_val = is_signed ? opt_sign_extend(ur, bits) : (i64)ur;
        return true;
    }

    // Division & modulo (skip div-by-zero and MIN / -1 overflow)
    if (op == WC_BINOP_DIV || op == WC_BINOP_MOD) {
        if (is_signed) {
            if (sb == 0 || (sa == opt_signed_min(bits) && sb == -1)) return false;
            i64 sr = (op == WC_BINOP_DIV) ? (sa / sb) : (sa % sb);
            inst->op = WIR_CONST_INT;
            inst->int_val = sr;
            return true;
        } else {
            if (ub == 0) return false;
            u64 ur = (op == WC_BINOP_DIV) ? (ua / ub) : (ua % ub);
            inst->op = WIR_CONST_INT;
            inst->int_val = (i64)ur;
            return true;
        }
    }

    // Bitwise ops
    if (op == WC_BINOP_BITAND || op == WC_BINOP_BITXOR || op == WC_BINOP_BITOR) {
        u64 ur = 0;
        if (op == WC_BINOP_BITAND) ur = (ua & ub) & mask;
        else if (op == WC_BINOP_BITXOR) ur = (ua ^ ub) & mask;
        else ur = (ua | ub) & mask;
        inst->op = WIR_CONST_INT;
        inst->int_val = is_signed ? opt_sign_extend(ur, bits) : (i64)ur;
        return true;
    }

    // Safe shift folding
    if (op == WC_BINOP_SHL || op == WC_BINOP_SHR) {
        if (is_signed) {
            if (sb < 0 || (u64)sb >= (u64)bits || sa < 0) return false;
            u32 sh = (u32)sb;
            if (op == WC_BINOP_SHL) {
                if ((u64)sa > ((u64)opt_signed_max(bits) >> sh)) return false;
                inst->op = WIR_CONST_INT;
                inst->int_val = (i64)((u64)sa << sh);
                return true;
            }
            inst->op = WIR_CONST_INT;
            inst->int_val = (i64)((u64)sa >> sh);
            return true;
        } else {
            if (ub >= (u64)bits) return false;
            u32 sh = (u32)ub;
            u64 ur = (op == WC_BINOP_SHL) ? ((ua << sh) & mask) : (ua >> sh);
            inst->op = WIR_CONST_INT;
            inst->int_val = (i64)ur;
            return true;
        }
    }

    return false;
}

static void opt_fn_const_fold(WcWirFn *fn) {
    if (fn->val_count == 0) return;
    WcOptConst *consts = (WcOptConst *)calloc(fn->val_count, sizeof(WcOptConst));
    if (consts == nullptr) return;

    bool changed = true;
    for (u32 iter = 0; changed && iter < 8; iter++) {
        changed = false;
        for (usize bi = 0; bi < fn->block_count; bi++) {
            WcWirBlock *bb = &fn->blocks[bi];
            for (usize ii = 0; ii < bb->inst_count; ii++) {
                WcWirInst *inst = &bb->insts[ii];
                if (inst->dst == WC_WIR_VAL_NONE || inst->dst >= fn->val_count) continue;

                if (inst->op == WIR_CONST_INT) {
                    consts[inst->dst] = (WcOptConst){.kind = OPT_CONST_INT, .iv = inst->int_val};
                } else if (inst->op == WIR_CONST_BOOL) {
                    consts[inst->dst] = (WcOptConst){.kind = OPT_CONST_BOOL, .bv = inst->bool_val};
                } else if (inst->op == WIR_UNOP) {
                    if (opt_fold_unop(inst, consts, fn->val_count)) {
                        if (inst->op == WIR_CONST_INT) {
                            consts[inst->dst] =
                                (WcOptConst){.kind = OPT_CONST_INT, .iv = inst->int_val};
                        } else if (inst->op == WIR_CONST_BOOL) {
                            consts[inst->dst] =
                                (WcOptConst){.kind = OPT_CONST_BOOL, .bv = inst->bool_val};
                        }
                        changed = true;
                    }
                } else if (inst->op == WIR_BINOP) {
                    if (opt_fold_binop(fn, inst, consts)) {
                        if (inst->op == WIR_CONST_INT) {
                            consts[inst->dst] =
                                (WcOptConst){.kind = OPT_CONST_INT, .iv = inst->int_val};
                        } else if (inst->op == WIR_CONST_BOOL) {
                            consts[inst->dst] =
                                (WcOptConst){.kind = OPT_CONST_BOOL, .bv = inst->bool_val};
                        }
                        changed = true;
                    }
                }
            }

            // Fold `condbr` on constant bool into unconditional `br`
            if (bb->term.kind == WIR_TERM_CONDBR && bb->term.condbr.cond < fn->val_count) {
                WcOptConst c = consts[bb->term.condbr.cond];
                if (c.kind == OPT_CONST_BOOL) {
                    WcWirBlockId tgt = c.bv ? bb->term.condbr.then_bb : bb->term.condbr.else_bb;
                    bb->term.kind = WIR_TERM_BR;
                    bb->term.target = tgt;
                    changed = true;
                }
            }
        }
    }

    free(consts);
}

static void opt_fn_elim_dead_blocks(WcWirFn *fn) {
    if (fn->block_count <= 1) return;

    bool *reachable = (bool *)calloc(fn->block_count, sizeof(bool));
    WcWirBlockId *queue = (WcWirBlockId *)malloc(fn->block_count * sizeof(WcWirBlockId));
    WcWirBlockId *remap = (WcWirBlockId *)malloc(fn->block_count * sizeof(WcWirBlockId));
    if (reachable == nullptr || queue == nullptr || remap == nullptr) {
        free(reachable);
        free(queue);
        free(remap);
        return;
    }

    usize qhead = 0;
    usize qtail = 0;
    reachable[0] = true;
    queue[qtail++] = 0;

    while (qhead < qtail) {
        WcWirBlockId bid = queue[qhead++];
        const WcWirTerm *term = &fn->blocks[bid].term;
        if (term->kind == WIR_TERM_BR) {
            WcWirBlockId t = term->target;
            if (t < fn->block_count && !reachable[t]) {
                reachable[t] = true;
                queue[qtail++] = t;
            }
        } else if (term->kind == WIR_TERM_CONDBR) {
            WcWirBlockId t1 = term->condbr.then_bb;
            WcWirBlockId t2 = term->condbr.else_bb;
            if (t1 < fn->block_count && !reachable[t1]) {
                reachable[t1] = true;
                queue[qtail++] = t1;
            }
            if (t2 < fn->block_count && !reachable[t2]) {
                reachable[t2] = true;
                queue[qtail++] = t2;
            }
        }
    }

    if (qtail < fn->block_count) {
        usize new_count = 0;
        for (usize bi = 0; bi < fn->block_count; bi++) {
            if (reachable[bi]) {
                remap[bi] = (WcWirBlockId)new_count++;
            } else {
                remap[bi] = WC_WIR_BLOCK_NONE;
                free(fn->blocks[bi].insts);
                fn->blocks[bi].insts = nullptr;
                fn->blocks[bi].inst_count = 0;
                fn->blocks[bi].inst_cap = 0;
            }
        }

        for (usize bi = 0; bi < fn->block_count; bi++) {
            if (!reachable[bi]) continue;
            WcWirBlockId nid = remap[bi];
            if (nid != bi) {
                fn->blocks[nid] = fn->blocks[bi];
            }
            fn->blocks[nid].id = nid;
        }
        fn->block_count = new_count;

        for (usize bi = 0; bi < fn->block_count; bi++) {
            WcWirTerm *term = &fn->blocks[bi].term;
            if (term->kind == WIR_TERM_BR) {
                term->target = remap[term->target];
            } else if (term->kind == WIR_TERM_CONDBR) {
                term->condbr.then_bb = remap[term->condbr.then_bb];
                term->condbr.else_bb = remap[term->condbr.else_bb];
            }
        }
    }

    free(reachable);
    free(queue);
    free(remap);
}

void wc_wir_optimize(WcWirModule *mod) {
    if (mod == nullptr) return;
    for (usize fi = 0; fi < mod->fn_count; fi++) {
        WcWirFn *fn = mod->fns[fi];
        if (fn == nullptr || fn->is_extern || fn->block_count == 0) continue;
        opt_fn_const_fold(fn);
        opt_fn_elim_dead_blocks(fn);
    }
}
