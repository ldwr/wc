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
