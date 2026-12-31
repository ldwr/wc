#include "gen/c23.h"
#include "core/fs.h"
#include "core/map.h"

typedef struct WcC23Emitter {
    const WcWirModule *mod;
    WcC23Options opts;
    WcBuf *out;

    // Deduplicated composite type names emitted into the header section (O(1) hash set)
    WcBuf decls;
    WcMap emitted_types;
} WcC23Emitter;

static bool type_already_emitted(const WcC23Emitter *em, WcStr name) {
    return wc_map_has(&em->emitted_types, wc_str_hash(name));
}

static void mark_type_emitted(WcC23Emitter *em, WcStr name) {
    wc_map_put(&em->emitted_types, wc_str_hash(name), (void *)(uintptr_t)1);
}

static void push_c_ident(WcBuf *b, WcStr s) {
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

static void push_c_str_escaped(WcBuf *b, WcStr s) {
    wc_buf_push_char(b, '"');
    for (usize i = 0; i < s.len; i++) {
        u8 c = (u8)s.data[i];
        switch (c) {
        case '"': wc_buf_push_cstr(b, "\\\""); break;
        case '\\': wc_buf_push_cstr(b, "\\\\"); break;
        case '\n': wc_buf_push_cstr(b, "\\n"); break;
        case '\r': wc_buf_push_cstr(b, "\\r"); break;
        case '\t': wc_buf_push_cstr(b, "\\t"); break;
        case '\0': wc_buf_push_cstr(b, "\\0"); break;
        default:
            if (c < 0x20 || c >= 0x7F) {
                wc_buf_printf(b, "\\x%02x", (unsigned)c);
            } else {
                wc_buf_push_char(b, (char)c);
            }
            break;
        }
    }
    wc_buf_push_char(b, '"');
}

static bool is_builtin_struct_name(WcStr name, const char **out_c_name) {
    if (wc_str_eq_cstr(name, "std::Error")) { *out_c_name = "w_Error"; return true; }
    if (wc_str_eq_cstr(name, "std::io::Error")) { *out_c_name = "w_io_Error"; return true; }
    if (wc_str_eq_cstr(name, "String")) { *out_c_name = "w_String"; return true; }
    if (wc_str_eq_cstr(name, "Arena")) { *out_c_name = "w_Arena"; return true; }
    if (wc_str_eq_cstr(name, "Allocator")) { *out_c_name = "w_Allocator"; return true; }
    if (wc_str_eq_cstr(name, "File")) { *out_c_name = "w_File"; return true; }
    if (wc_str_eq_cstr(name, "CharIter")) { *out_c_name = "w_CharIter"; return true; }
    if (wc_str_eq_cstr(name, "LineIter")) { *out_c_name = "w_LineIter"; return true; }
    return false;
}

// Forward declaration
static void c_type_mangled(const WcSemType *t, WcBuf *b);
static void ensure_type_decl(WcC23Emitter *em, const WcSemType *t);
static void emit_c_type(const WcSemType *t, WcBuf *b);

static bool is_std_err_type(const WcSemType *t) {
    if (t == nullptr || t->kind != WC_TY_STRUCT) return false;
    return wc_str_eq_cstr(t->strukt.name, "std::Error") ||
           wc_str_eq_cstr(t->strukt.name, "std::io::Error");
}

// Check if error union matches one of the pre-declared runtime structs in `w_runtime.h`!
static const char *builtin_eu_c_name(const WcSemType *t) {
    if (t == nullptr || t->kind != WC_TY_ERROR_UNION) return nullptr;
    if (!is_std_err_type(t->error_union.err_type)) return nullptr;
    const WcSemType *ok = t->error_union.ok_type;
    if (ok->kind == WC_TY_VOID) return "w_eu_void_err";
    if (ok->kind == WC_TY_USIZE) return "w_eu_usize_err";
    if (ok->kind == WC_TY_STR) return "w_eu_str_err";
    if (ok->kind == WC_TY_SLICE && ok->slice.elem->kind == WC_TY_U8) return "w_eu_slice_u8_err";
    if (ok->kind == WC_TY_STRUCT && wc_str_eq_cstr(ok->strukt.name, "String")) {
        return "w_eu_String_err";
    }
    if (ok->kind == WC_TY_STRUCT && wc_str_eq_cstr(ok->strukt.name, "File")) {
        return "w_eu_File_err";
    }
    return nullptr;
}

static void c_type_mangled(const WcSemType *t, WcBuf *b) {
    if (t == nullptr) { wc_buf_push_cstr(b, "void"); return; }
    switch (t->kind) {
    case WC_TY_ERROR:
    case WC_TY_VOID:
    case WC_TY_NEVER: wc_buf_push_cstr(b, "void"); break;
    case WC_TY_BOOL: wc_buf_push_cstr(b, "bool"); break;
    case WC_TY_CHAR: wc_buf_push_cstr(b, "char"); break;
    case WC_TY_STR: wc_buf_push_cstr(b, "str"); break;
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
    case WC_TY_NONE_LIT: wc_buf_push_cstr(b, "none"); break;
    case WC_TY_REF:
        wc_buf_push_cstr(b, t->ref.is_mut ? "rm_" : "r_");
        c_type_mangled(t->ref.inner, b);
        break;
    case WC_TY_PTR:
        wc_buf_push_cstr(b, t->ptr.is_mut ? "pm_" : "p_");
        c_type_mangled(t->ptr.inner, b);
        break;
    case WC_TY_SLICE:
        wc_buf_push_cstr(b, "sl_");
        c_type_mangled(t->slice.elem, b);
        break;
    case WC_TY_ARRAY:
        wc_buf_printf(b, "arr_%llu_", (unsigned long long)t->array.len);
        c_type_mangled(t->array.elem, b);
        break;
    case WC_TY_OPTION:
        wc_buf_push_cstr(b, "opt_");
        c_type_mangled(t->option.inner, b);
        break;
    case WC_TY_ERROR_UNION:
        wc_buf_push_cstr(b, "eu_");
        c_type_mangled(t->error_union.ok_type, b);
        wc_buf_push_char(b, '_');
        c_type_mangled(t->error_union.err_type, b);
        break;
    case WC_TY_STRUCT:
        push_c_ident(b, t->strukt.name);
        for (usize i = 0; i < t->strukt.type_arg_count; i++) {
            wc_buf_push_cstr(b, "__");
            c_type_mangled(t->strukt.type_args[i], b);
        }
        break;
    case WC_TY_ENUM:
        push_c_ident(b, t->enm.name);
        for (usize i = 0; i < t->enm.type_arg_count; i++) {
            wc_buf_push_cstr(b, "__");
            c_type_mangled(t->enm.type_args[i], b);
        }
        break;
    default:
        wc_buf_push_cstr(b, "any");
        break;
    }
}

static void emit_c_type(const WcSemType *t, WcBuf *b) {
    if (t == nullptr) { wc_buf_push_cstr(b, "void"); return; }
    switch (t->kind) {
    case WC_TY_ERROR:
    case WC_TY_VOID:
    case WC_TY_NEVER: wc_buf_push_cstr(b, "void"); break;
    case WC_TY_BOOL: wc_buf_push_cstr(b, "bool"); break;
    case WC_TY_CHAR: wc_buf_push_cstr(b, "w_char"); break;
    case WC_TY_STR: wc_buf_push_cstr(b, "w_str"); break;
    case WC_TY_I8: wc_buf_push_cstr(b, "w_i8"); break;
    case WC_TY_I16: wc_buf_push_cstr(b, "w_i16"); break;
    case WC_TY_I32: wc_buf_push_cstr(b, "w_i32"); break;
    case WC_TY_I64:
    case WC_TY_INT_LIT: wc_buf_push_cstr(b, "w_i64"); break;
    case WC_TY_ISIZE: wc_buf_push_cstr(b, "w_isize"); break;
    case WC_TY_U8: wc_buf_push_cstr(b, "w_u8"); break;
    case WC_TY_U16: wc_buf_push_cstr(b, "w_u16"); break;
    case WC_TY_U32: wc_buf_push_cstr(b, "w_u32"); break;
    case WC_TY_U64: wc_buf_push_cstr(b, "w_u64"); break;
    case WC_TY_USIZE: wc_buf_push_cstr(b, "w_usize"); break;
    case WC_TY_F32: wc_buf_push_cstr(b, "w_f32"); break;
    case WC_TY_F64:
    case WC_TY_FLOAT_LIT: wc_buf_push_cstr(b, "w_f64"); break;
    case WC_TY_REF:
        if (!t->ref.is_mut) wc_buf_push_cstr(b, "const ");
        emit_c_type(t->ref.inner, b);
        wc_buf_push_cstr(b, " *");
        break;
    case WC_TY_PTR:
        if (!t->ptr.is_mut) wc_buf_push_cstr(b, "const ");
        emit_c_type(t->ptr.inner, b);
        wc_buf_push_cstr(b, " *");
        break;
    case WC_TY_SLICE:
        if (t->slice.elem->kind == WC_TY_U8) {
            wc_buf_push_cstr(b, "w_slice_u8");
        } else {
            wc_buf_push_cstr(b, "w_slice_");
            c_type_mangled(t->slice.elem, b);
        }
        break;
    case WC_TY_ARRAY:
        wc_buf_printf(b, "w_arr_%llu_", (unsigned long long)t->array.len);
        c_type_mangled(t->array.elem, b);
        break;
    case WC_TY_OPTION:
        wc_buf_push_cstr(b, "w_opt_");
        c_type_mangled(t->option.inner, b);
        break;
    case WC_TY_ERROR_UNION: {
        const char *bi = builtin_eu_c_name(t);
        if (bi != nullptr) {
            wc_buf_push_cstr(b, bi);
        } else {
            wc_buf_push_cstr(b, "w_eu_");
            c_type_mangled(t->error_union.ok_type, b);
            wc_buf_push_char(b, '_');
            c_type_mangled(t->error_union.err_type, b);
        }
        break;
    }
    case WC_TY_STRUCT: {
        const char *bi = nullptr;
        if (is_builtin_struct_name(t->strukt.name, &bi)) {
            wc_buf_push_cstr(b, bi);
        } else {
            wc_buf_push_cstr(b, "w_s_");
            push_c_ident(b, t->strukt.name);
            for (usize i = 0; i < t->strukt.type_arg_count; i++) {
                wc_buf_push_cstr(b, "__");
                c_type_mangled(t->strukt.type_args[i], b);
            }
        }
        break;
    }
    case WC_TY_ENUM:
        wc_buf_push_cstr(b, "w_e_");
        push_c_ident(b, t->enm.name);
        for (usize i = 0; i < t->enm.type_arg_count; i++) {
            wc_buf_push_cstr(b, "__");
            c_type_mangled(t->enm.type_args[i], b);
        }
        break;
    default:
        wc_buf_push_cstr(b, "void *");
        break;
    }
}

static void ensure_type_decl(WcC23Emitter *em, const WcSemType *t) {
    if (t == nullptr) return;
    switch (t->kind) {
    case WC_TY_REF: ensure_type_decl(em, t->ref.inner); break;
    case WC_TY_PTR: ensure_type_decl(em, t->ptr.inner); break;
    case WC_TY_SLICE: {
        ensure_type_decl(em, t->slice.elem);
        if (t->slice.elem->kind == WC_TY_U8) return; // already in w_runtime.h
        WcBuf name;
        wc_buf_init(&name);
        emit_c_type(t, &name);
        WcStr ns = wc_buf_as_str(&name);
        if (!type_already_emitted(em, ns)) {
            mark_type_emitted(em, ns);
            wc_buf_printf(&em->decls, "typedef struct %s { ", wc_buf_cstr(&name));
            emit_c_type(t->slice.elem, &em->decls);
            wc_buf_printf(&em->decls, " *ptr; size_t len; } %s;\n", wc_buf_cstr(&name));
        }
        wc_buf_free(&name);
        break;
    }
    case WC_TY_ARRAY: {
        ensure_type_decl(em, t->array.elem);
        WcBuf name;
        wc_buf_init(&name);
        emit_c_type(t, &name);
        WcStr ns = wc_buf_as_str(&name);
        if (!type_already_emitted(em, ns)) {
            mark_type_emitted(em, ns);
            wc_buf_printf(&em->decls, "typedef struct %s { ", wc_buf_cstr(&name));
            emit_c_type(t->array.elem, &em->decls);
            wc_buf_printf(&em->decls, " data[%llu]; } %s;\n",
                          (unsigned long long)(t->array.len > 0 ? t->array.len : 1),
                          wc_buf_cstr(&name));
        }
        wc_buf_free(&name);
        break;
    }
    case WC_TY_OPTION: {
        ensure_type_decl(em, t->option.inner);
        WcBuf name;
        wc_buf_init(&name);
        emit_c_type(t, &name);
        WcStr ns = wc_buf_as_str(&name);
        if (!type_already_emitted(em, ns)) {
            mark_type_emitted(em, ns);
            wc_buf_printf(&em->decls, "typedef struct %s { bool is_some; ", wc_buf_cstr(&name));
            emit_c_type(t->option.inner, &em->decls);
            wc_buf_printf(&em->decls, " val; } %s;\n", wc_buf_cstr(&name));
        }
        wc_buf_free(&name);
        break;
    }
    case WC_TY_ERROR_UNION: {
        ensure_type_decl(em, t->error_union.ok_type);
        ensure_type_decl(em, t->error_union.err_type);
        if (builtin_eu_c_name(t) != nullptr) return;
        WcBuf name;
        wc_buf_init(&name);
        emit_c_type(t, &name);
        WcStr ns = wc_buf_as_str(&name);
        if (!type_already_emitted(em, ns)) {
            mark_type_emitted(em, ns);
            wc_buf_printf(&em->decls, "typedef struct %s { bool is_err; ", wc_buf_cstr(&name));
            if (t->error_union.ok_type->kind != WC_TY_VOID) {
                emit_c_type(t->error_union.ok_type, &em->decls);
                wc_buf_push_cstr(&em->decls, " ok; ");
            }
            emit_c_type(t->error_union.err_type, &em->decls);
            wc_buf_printf(&em->decls, " err; } %s;\n", wc_buf_cstr(&name));
        }
        wc_buf_free(&name);
        break;
    }
    case WC_TY_STRUCT: {
        const char *bi = nullptr;
        if (is_builtin_struct_name(t->strukt.name, &bi)) return;
        WcBuf name;
        wc_buf_init(&name);
        emit_c_type(t, &name);
        WcStr ns = wc_buf_as_str(&name);
        if (!type_already_emitted(em, ns)) {
            mark_type_emitted(em, ns);
            for (usize i = 0; i < t->strukt.field_count; i++) {
                ensure_type_decl(em, t->strukt.fields[i].type);
            }
            wc_buf_printf(&em->decls, "typedef struct %s {\n", wc_buf_cstr(&name));
            if (t->strukt.field_count == 0) {
                wc_buf_push_cstr(&em->decls, "    uint8_t _empty;\n");
            } else {
                for (usize i = 0; i < t->strukt.field_count; i++) {
                    wc_buf_push_cstr(&em->decls, "    ");
                    emit_c_type(t->strukt.fields[i].type, &em->decls);
                    wc_buf_printf(&em->decls, " %.*s;\n", (int)t->strukt.fields[i].name.len,
                                  t->strukt.fields[i].name.data);
                }
            }
            wc_buf_printf(&em->decls, "} %s;\n", wc_buf_cstr(&name));
        }
        wc_buf_free(&name);
        break;
    }
    case WC_TY_ENUM: {
        WcBuf name;
        wc_buf_init(&name);
        emit_c_type(t, &name);
        WcStr ns = wc_buf_as_str(&name);
        if (!type_already_emitted(em, ns)) {
            mark_type_emitted(em, ns);
            bool has_payload = false;
            for (usize v = 0; v < t->enm.variant_count; v++) {
                for (usize k = 0; k < t->enm.variants[v].tuple_count; k++) {
                    ensure_type_decl(em, t->enm.variants[v].tuple_types[k]);
                    has_payload = true;
                }
            }
            wc_buf_printf(&em->decls, "typedef struct %s {\n    int32_t tag;\n", wc_buf_cstr(&name));
            if (has_payload) {
                wc_buf_push_cstr(&em->decls, "    union {\n");
                for (usize v = 0; v < t->enm.variant_count; v++) {
                    if (t->enm.variants[v].tuple_count == 0) continue;
                    wc_buf_printf(&em->decls, "        struct { ");
                    for (usize k = 0; k < t->enm.variants[v].tuple_count; k++) {
                        emit_c_type(t->enm.variants[v].tuple_types[k], &em->decls);
                        wc_buf_printf(&em->decls, " f%zu; ", k);
                    }
                    wc_buf_printf(&em->decls, "} v%zu;\n", v);
                }
                wc_buf_push_cstr(&em->decls, "    } data;\n");
            }
            wc_buf_printf(&em->decls, "} %s;\n", wc_buf_cstr(&name));
        }
        wc_buf_free(&name);
        break;
    }
    default:
        break;
    }
}

static const char *int_suffix(const WcSemType *t) {
    if (t == nullptr) return "i64";
    switch (t->kind) {
    case WC_TY_I8: return "i8";
    case WC_TY_I16: return "i16";
    case WC_TY_I32: return "i32";
    case WC_TY_I64:
    case WC_TY_INT_LIT: return "i64";
    case WC_TY_ISIZE: return "isize";
    case WC_TY_U8: return "u8";
    case WC_TY_U16: return "u16";
    case WC_TY_U32: return "u32";
    case WC_TY_U64: return "u64";
    case WC_TY_USIZE: return "usize";
    default: return nullptr;
    }
}

static const char *unsigned_c_type_for(const WcSemType *t) {
    switch (t->kind) {
    case WC_TY_I8:
    case WC_TY_U8: return "uint8_t";
    case WC_TY_I16:
    case WC_TY_U16: return "uint16_t";
    case WC_TY_I32:
    case WC_TY_U32: return "uint32_t";
    default: return "uint64_t";
    }
}

static void emit_fn_sig(const WcWirFn *fn, WcBuf *out) {
    if (fn->is_extern) {
        wc_buf_push_cstr(out, "extern ");
    } else if (!fn->is_main) {
        wc_buf_push_cstr(out, "static ");
    }
    emit_c_type(fn->ret_type, out);
    wc_buf_printf(out, " %.*s(", (int)fn->name.len, fn->name.data);
    if (fn->param_count == 0) {
        wc_buf_push_cstr(out, "void");
    } else {
        for (usize p = 0; p < fn->param_count; p++) {
            if (p > 0) wc_buf_push_cstr(out, ", ");
            const WcWirLocal *param = &fn->locals[p];
            emit_c_type(param->type, out);
            if (param->is_mut_ref && !fn->is_extern) {
                wc_buf_printf(out, "restrict p%u", param->id);
            } else {
                wc_buf_printf(out, " p%u", param->id);
            }
        }
    }
    wc_buf_push_char(out, ')');
}

static void emit_line_dir(const WcC23Emitter *em, const WcSourceFile *sf, u32 line,
                          u32 *last_line) {
    if (!em->opts.emit_line_directives || sf == nullptr || line == 0 || line == *last_line) {
        return;
    }
    *last_line = line;
    wc_buf_printf(em->out, "#line %u ", line);
    push_c_str_escaped(em->out, sf->path);
    wc_buf_push_char(em->out, '\n');
}

static void emit_fmt_call(WcBuf *out, const char *fb_name, WcWirVal v, const WcSemType *ty) {
    if (ty == nullptr) return;
    switch (ty->kind) {
    case WC_TY_STR:
        wc_buf_printf(out, "    w_fmt_str(&%s, v%u);\n", fb_name, v);
        break;
    case WC_TY_BOOL:
        wc_buf_printf(out, "    w_fmt_bool(&%s, v%u);\n", fb_name, v);
        break;
    case WC_TY_CHAR:
        wc_buf_printf(out, "    w_fmt_char(&%s, v%u);\n", fb_name, v);
        break;
    case WC_TY_I8:
    case WC_TY_I16:
    case WC_TY_I32:
    case WC_TY_I64:
    case WC_TY_ISIZE:
    case WC_TY_INT_LIT:
        wc_buf_printf(out, "    w_fmt_i64(&%s, (int64_t)v%u);\n", fb_name, v);
        break;
    case WC_TY_U8:
    case WC_TY_U16:
    case WC_TY_U32:
    case WC_TY_U64:
    case WC_TY_USIZE:
        wc_buf_printf(out, "    w_fmt_u64(&%s, (uint64_t)v%u);\n", fb_name, v);
        break;
    case WC_TY_F32:
    case WC_TY_F64:
    case WC_TY_FLOAT_LIT:
        wc_buf_printf(out, "    w_fmt_f64(&%s, (double)v%u);\n", fb_name, v);
        break;
    case WC_TY_STRUCT:
        if (wc_str_eq_cstr(ty->strukt.name, "String")) {
            wc_buf_printf(out, "    w_fmt_String(&%s, v%u);\n", fb_name, v);
        } else if (is_std_err_type(ty)) {
            wc_buf_printf(out, "    w_fmt_err(&%s, v%u);\n", fb_name, v);
        } else {
            wc_buf_printf(out, "    w_fmt_push_bytes(&%s, \"<struct>\", 8);\n", fb_name);
        }
        break;
    case WC_TY_ENUM:
        wc_buf_printf(out, "    w_fmt_i64(&%s, (int64_t)v%u.tag);\n", fb_name, v);
        break;
    default:
        wc_buf_printf(out, "    w_fmt_push_bytes(&%s, \"<?>\", 3);\n", fb_name);
        break;
    }
}

static bool is_unsigned_int_type(const WcSemType *t) {
    if (t == nullptr) return false;
    switch (t->kind) {
    case WC_TY_U8:
    case WC_TY_U16:
    case WC_TY_U32:
    case WC_TY_U64:
    case WC_TY_USIZE:
        return true;
    default:
        return false;
    }
}

static bool slot_is_direct_agg(const WcWirFn *fn, WcWirLocalId slot) {
    if (slot >= fn->local_count) return false;
    const WcSemType *st = fn->locals[slot].type;
    return st != nullptr && st->kind != WC_TY_REF && st->kind != WC_TY_PTR;
}

static void mark_val_use(u32 *unfolded_uses, usize val_count, WcWirVal v) {
    if (v != WC_WIR_VAL_NONE && v < val_count) {
        unfolded_uses[v]++;
    }
}

static void emit_fn_body(WcC23Emitter *em, const WcWirFn *fn) {
    WcBuf *out = em->out;
    const WcSourceFile *sf = wc_source_mgr_get(em->mod->sources, fn->file_id);
    u32 last_line = 0;

    // Pre-scan for peephole local-slot & field-slot folding and live definitions/labels
    usize vc = fn->val_count;
    bool *is_defined = vc > 0 ? (bool *)calloc(vc, sizeof(bool)) : nullptr;
    bool *is_pure_const = vc > 0 ? (bool *)calloc(vc, sizeof(bool)) : nullptr;
    WcWirLocalId *slot_of = vc > 0 ? (WcWirLocalId *)malloc(vc * sizeof(WcWirLocalId)) : nullptr;
    WcWirLocalId *field_slot_of =
        vc > 0 ? (WcWirLocalId *)malloc(vc * sizeof(WcWirLocalId)) : nullptr;
    WcStr *field_name_of = vc > 0 ? (WcStr *)calloc(vc, sizeof(WcStr)) : nullptr;
    u32 *unfolded_uses = vc > 0 ? (u32 *)calloc(vc, sizeof(u32)) : nullptr;
    bool *is_branch_target =
        fn->block_count > 0 ? (bool *)calloc(fn->block_count, sizeof(bool)) : nullptr;

    for (usize i = 0; i < vc; i++) {
        slot_of[i] = UINT32_MAX;
        field_slot_of[i] = UINT32_MAX;
    }

    // Pass 1a: collect SSA definitions, WIR_SLOT_ADDR mappings, pure consts, and branch targets
    for (usize bi = 0; bi < fn->block_count; bi++) {
        const WcWirBlock *bb = &fn->blocks[bi];
        for (usize ii = 0; ii < bb->inst_count; ii++) {
            const WcWirInst *inst = &bb->insts[ii];
            if (inst->dst != WC_WIR_VAL_NONE && inst->dst < vc) {
                is_defined[inst->dst] = true;
                if (inst->op == WIR_SLOT_ADDR) {
                    slot_of[inst->dst] = inst->slot;
                } else if (inst->op == WIR_CONST_INT || inst->op == WIR_CONST_FLOAT ||
                           inst->op == WIR_CONST_BOOL || inst->op == WIR_CONST_CHAR ||
                           inst->op == WIR_CONST_STR || inst->op == WIR_CONST_NONE) {
                    is_pure_const[inst->dst] = true;
                }
            }
        }
        if (bb->term.kind == WIR_TERM_BR && bb->term.target < fn->block_count) {
            is_branch_target[bb->term.target] = true;
        } else if (bb->term.kind == WIR_TERM_CONDBR) {
            if (bb->term.condbr.then_bb < fn->block_count) {
                is_branch_target[bb->term.condbr.then_bb] = true;
            }
            if (bb->term.condbr.else_bb < fn->block_count) {
                is_branch_target[bb->term.condbr.else_bb] = true;
            }
        }
    }

    // Pass 1b: collect WIR_FIELD_ADDR of direct local slots (`&l0.field`)
    for (usize bi = 0; bi < fn->block_count; bi++) {
        const WcWirBlock *bb = &fn->blocks[bi];
        for (usize ii = 0; ii < bb->inst_count; ii++) {
            const WcWirInst *inst = &bb->insts[ii];
            if (inst->op == WIR_FIELD_ADDR && inst->dst != WC_WIR_VAL_NONE && inst->dst < vc) {
                WcWirVal b = inst->field.base;
                if (b < vc && slot_of[b] != UINT32_MAX && slot_is_direct_agg(fn, slot_of[b])) {
                    field_slot_of[inst->dst] = slot_of[b];
                    field_name_of[inst->dst] = inst->field.field;
                }
            }
        }
    }

    // Pass 2: count unfolded uses so dead `vN = &lM` and `vN = &lM.f` can be omitted cleanly
    for (usize bi = 0; bi < fn->block_count; bi++) {
        const WcWirBlock *bb = &fn->blocks[bi];
        for (usize ii = 0; ii < bb->inst_count; ii++) {
            const WcWirInst *inst = &bb->insts[ii];
            switch (inst->op) {
            case WIR_LOAD: {
                WcWirVal p = inst->mem.ptr;
                if (p < vc && slot_of[p] == UINT32_MAX && field_slot_of[p] == UINT32_MAX) {
                    mark_val_use(unfolded_uses, vc, p);
                }
                break;
            }
            case WIR_STORE: {
                WcWirVal p = inst->mem.ptr;
                if (p < vc && slot_of[p] == UINT32_MAX && field_slot_of[p] == UINT32_MAX) {
                    mark_val_use(unfolded_uses, vc, p);
                }
                mark_val_use(unfolded_uses, vc, inst->mem.val);
                break;
            }
            case WIR_FIELD_ADDR: {
                WcWirVal b = inst->field.base;
                if (!(b < vc && slot_of[b] != UINT32_MAX && slot_is_direct_agg(fn, slot_of[b]))) {
                    mark_val_use(unfolded_uses, vc, b);
                }
                break;
            }
            case WIR_FIELD_GET: {
                WcWirVal b = inst->field.base;
                if (!(b < vc && slot_of[b] != UINT32_MAX && slot_is_direct_agg(fn, slot_of[b]))) {
                    mark_val_use(unfolded_uses, vc, b);
                }
                break;
            }
            case WIR_INDEX_ADDR: {
                WcWirVal b = inst->idx.base;
                const WcSemType *bt = b < vc ? fn->val_types[b] : nullptr;
                bool folded = (b < vc && slot_of[b] != UINT32_MAX && bt != nullptr &&
                               bt->kind == WC_TY_REF && bt->ref.inner->kind == WC_TY_ARRAY);
                if (!folded) {
                    mark_val_use(unfolded_uses, vc, b);
                }
                mark_val_use(unfolded_uses, vc, inst->idx.index);
                break;
            }
            case WIR_INDEX_GET:
                mark_val_use(unfolded_uses, vc, inst->idx.base);
                mark_val_use(unfolded_uses, vc, inst->idx.index);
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
                mark_val_use(unfolded_uses, vc, inst->single.val);
                break;
            case WIR_UNOP:
                mark_val_use(unfolded_uses, vc, inst->unop.operand);
                break;
            case WIR_BINOP:
                mark_val_use(unfolded_uses, vc, inst->binop.lhs);
                mark_val_use(unfolded_uses, vc, inst->binop.rhs);
                break;
            case WIR_CAST:
                mark_val_use(unfolded_uses, vc, inst->cast.src);
                break;
            case WIR_STRUCT_INIT:
                for (usize k = 0; k < inst->struct_init.field_count; k++) {
                    mark_val_use(unfolded_uses, vc, inst->struct_init.field_vals[k]);
                }
                break;
            case WIR_ARRAY_INIT:
                for (usize k = 0; k < inst->array_init.elem_count; k++) {
                    mark_val_use(unfolded_uses, vc, inst->array_init.elems[k]);
                }
                break;
            case WIR_ENUM_INIT:
                for (usize k = 0; k < inst->enum_init.arg_count; k++) {
                    mark_val_use(unfolded_uses, vc, inst->enum_init.args[k]);
                }
                break;
            case WIR_ENUM_PAYLOAD:
                mark_val_use(unfolded_uses, vc, inst->enum_acc.val);
                break;
            case WIR_INTERP_FMT:
                for (usize k = 0; k < inst->interp.val_count; k++) {
                    mark_val_use(unfolded_uses, vc, inst->interp.vals[k]);
                }
                break;
            case WIR_CALL:
            case WIR_CALL_INDIRECT:
                if (inst->op == WIR_CALL_INDIRECT) {
                    mark_val_use(unfolded_uses, vc, inst->call.callee_val);
                }
                for (usize k = 0; k < inst->call.arg_count; k++) {
                    mark_val_use(unfolded_uses, vc, inst->call.args[k]);
                }
                break;
            default:
                break;
            }
        }
        if (bb->term.kind == WIR_TERM_CONDBR) {
            mark_val_use(unfolded_uses, vc, bb->term.condbr.cond);
        } else if (bb->term.kind == WIR_TERM_RET) {
            mark_val_use(unfolded_uses, vc, bb->term.ret.val);
        }
    }

    emit_fn_sig(fn, out);
    wc_buf_push_cstr(out, " {\n");

    // Bind parameter stack slots (p0..p{param_count-1} -> l0..l{param_count-1})
    for (usize p = 0; p < fn->param_count; p++) {
        const WcWirLocal *param = &fn->locals[p];
        if (param->type->kind == WC_TY_VOID || param->type->kind == WC_TY_NEVER) continue;
        wc_buf_push_cstr(out, "    ");
        emit_c_type(param->type, out);
        wc_buf_printf(out, " l%u = p%u;\n", param->id, param->id);
    }

    // Declare local stack slots
    for (usize l = fn->param_count; l < fn->local_count; l++) {
        const WcWirLocal *loc = &fn->locals[l];
        if (loc->type->kind == WC_TY_VOID || loc->type->kind == WC_TY_NEVER) continue;
        wc_buf_push_cstr(out, "    ");
        emit_c_type(loc->type, out);
        wc_buf_printf(out, " l%u = {0};\n", loc->id);
    }

    // Pre-declare live, non-folded non-void SSA values at function top
    for (usize v = 0; v < vc; v++) {
        if (!is_defined[v]) continue;
        if ((slot_of[v] != UINT32_MAX || field_slot_of[v] != UINT32_MAX || is_pure_const[v]) &&
            unfolded_uses[v] == 0) {
            continue;
        }
        const WcSemType *vt = fn->val_types[v];
        if (vt == nullptr || vt->kind == WC_TY_VOID || vt->kind == WC_TY_NEVER) continue;
        wc_buf_push_cstr(out, "    ");
        emit_c_type(vt, out);
        wc_buf_printf(out, " v%zu = {0};\n", v);
    }

    for (usize bi = 0; bi < fn->block_count; bi++) {
        const WcWirBlock *bb = &fn->blocks[bi];
        if (is_branch_target[bi]) {
            wc_buf_printf(out, "bb%u:;\n", bb->id);
        }

        for (usize ii = 0; ii < bb->inst_count; ii++) {
            const WcWirInst *inst = &bb->insts[ii];
            emit_line_dir(em, sf, inst->line, &last_line);
            bool has_dst = (inst->dst != WC_WIR_VAL_NONE && inst->type != nullptr &&
                            inst->type->kind != WC_TY_VOID && inst->type->kind != WC_TY_NEVER);

            switch (inst->op) {
            case WIR_CONST_VOID:
            case WIR_UNINIT:
                break;

            case WIR_CONST_INT:
                if (has_dst && unfolded_uses[inst->dst] > 0) {
                    wc_buf_printf(out, "    v%u = (", inst->dst);
                    emit_c_type(inst->type, out);
                    if (is_unsigned_int_type(inst->type)) {
                        wc_buf_printf(out, ")%lluULL;\n", (unsigned long long)(u64)inst->int_val);
                    } else if (inst->int_val == INT64_MIN) {
                        wc_buf_push_cstr(out, ")(-9223372036854775807LL - 1LL);\n");
                    } else {
                        wc_buf_printf(out, ")%lldLL;\n", (long long)inst->int_val);
                    }
                }
                break;

            case WIR_CONST_FLOAT:
                if (has_dst && unfolded_uses[inst->dst] > 0) {
                    wc_buf_printf(out, "    v%u = (", inst->dst);
                    emit_c_type(inst->type, out);
                    wc_buf_printf(out, ")%.17g;\n", inst->float_val);
                }
                break;

            case WIR_CONST_BOOL:
                if (has_dst && unfolded_uses[inst->dst] > 0) {
                    wc_buf_printf(out, "    v%u = %s;\n", inst->dst,
                                  inst->bool_val ? "true" : "false");
                }
                break;

            case WIR_CONST_CHAR:
                if (has_dst && unfolded_uses[inst->dst] > 0) {
                    wc_buf_printf(out, "    v%u = (w_char)%uU;\n", inst->dst, inst->char_val);
                }
                break;

            case WIR_CONST_STR:
                if (has_dst && unfolded_uses[inst->dst] > 0) {
                    wc_buf_printf(out, "    v%u = w_str_lit(", inst->dst);
                    push_c_str_escaped(out, inst->str_val);
                    wc_buf_printf(out, ", %zuU);\n", inst->str_val.len);
                }
                break;

            case WIR_CONST_NONE:
                if (has_dst && unfolded_uses[inst->dst] > 0) {
                    wc_buf_printf(out, "    v%u = (", inst->dst);
                    emit_c_type(inst->type, out);
                    wc_buf_push_cstr(out, "){.is_some = false};\n");
                }
                break;

            case WIR_SLOT_ADDR:
                if (has_dst && unfolded_uses[inst->dst] > 0) {
                    wc_buf_printf(out, "    v%u = &l%u;\n", inst->dst, inst->slot);
                }
                break;

            case WIR_LOAD:
                if (has_dst) {
                    WcWirVal p = inst->mem.ptr;
                    if (p < vc && slot_of[p] != UINT32_MAX) {
                        wc_buf_printf(out, "    v%u = l%u;\n", inst->dst, slot_of[p]);
                    } else if (p < vc && field_slot_of[p] != UINT32_MAX) {
                        wc_buf_printf(out, "    v%u = l%u.%.*s;\n", inst->dst, field_slot_of[p],
                                      (int)field_name_of[p].len, field_name_of[p].data);
                    } else {
                        wc_buf_printf(out, "    v%u = *v%u;\n", inst->dst, p);
                    }
                }
                break;

            case WIR_STORE: {
                const WcSemType *vt =
                    inst->mem.val < vc ? fn->val_types[inst->mem.val] : nullptr;
                if (vt != nullptr && vt->kind != WC_TY_VOID && vt->kind != WC_TY_NEVER) {
                    WcWirVal p = inst->mem.ptr;
                    if (p < vc && slot_of[p] != UINT32_MAX) {
                        wc_buf_printf(out, "    l%u = v%u;\n", slot_of[p], inst->mem.val);
                    } else if (p < vc && field_slot_of[p] != UINT32_MAX) {
                        wc_buf_printf(out, "    l%u.%.*s = v%u;\n", field_slot_of[p],
                                      (int)field_name_of[p].len, field_name_of[p].data,
                                      inst->mem.val);
                    } else {
                        wc_buf_printf(out, "    *v%u = v%u;\n", p, inst->mem.val);
                    }
                }
                break;
            }

            case WIR_FIELD_ADDR:
                if (has_dst) {
                    if (field_slot_of[inst->dst] != UINT32_MAX) {
                        if (unfolded_uses[inst->dst] > 0) {
                            wc_buf_printf(out, "    v%u = &l%u.%.*s;\n", inst->dst,
                                          field_slot_of[inst->dst], (int)inst->field.field.len,
                                          inst->field.field.data);
                        }
                    } else {
                        wc_buf_printf(out, "    v%u = &v%u->%.*s;\n", inst->dst, inst->field.base,
                                      (int)inst->field.field.len, inst->field.field.data);
                    }
                }
                break;

            case WIR_FIELD_GET:
                if (has_dst) {
                    WcWirVal b = inst->field.base;
                    if (b < vc && slot_of[b] != UINT32_MAX && slot_is_direct_agg(fn, slot_of[b])) {
                        wc_buf_printf(out, "    v%u = l%u.%.*s;\n", inst->dst, slot_of[b],
                                      (int)inst->field.field.len, inst->field.field.data);
                    } else {
                        const WcSemType *bt = fn->val_types[b];
                        const char *op =
                            (bt != nullptr && (bt->kind == WC_TY_REF || bt->kind == WC_TY_PTR))
                                ? "->"
                                : ".";
                        wc_buf_printf(out, "    v%u = v%u%s%.*s;\n", inst->dst, b, op,
                                      (int)inst->field.field.len, inst->field.field.data);
                    }
                }
                break;

            case WIR_INDEX_ADDR:
                if (has_dst) {
                    WcWirVal b = inst->idx.base;
                    const WcSemType *bt = fn->val_types[b];
                    if (bt != nullptr && bt->kind == WC_TY_PTR) {
                        wc_buf_printf(out, "    v%u = &v%u[v%u];\n", inst->dst, b,
                                      inst->idx.index);
                    } else if (bt != nullptr && bt->kind == WC_TY_SLICE) {
                        wc_buf_printf(out,
                                      "    v%u = &v%u.ptr[w_bounds_check((size_t)v%u, v%u.len)];\n",
                                      inst->dst, b, inst->idx.index, b);
                    } else if (bt != nullptr && bt->kind == WC_TY_REF &&
                               bt->ref.inner->kind == WC_TY_ARRAY) {
                        if (b < vc && slot_of[b] != UINT32_MAX) {
                            wc_buf_printf(
                                out,
                                "    v%u = &l%u.data[w_bounds_check((size_t)v%u, %lluU)];\n",
                                inst->dst, slot_of[b], inst->idx.index,
                                (unsigned long long)bt->ref.inner->array.len);
                        } else {
                            wc_buf_printf(
                                out,
                                "    v%u = &v%u->data[w_bounds_check((size_t)v%u, %lluU)];\n",
                                inst->dst, b, inst->idx.index,
                                (unsigned long long)bt->ref.inner->array.len);
                        }
                    } else {
                        wc_buf_printf(out, "    v%u = &v%u->ptr[v%u];\n", inst->dst, b,
                                      inst->idx.index);
                    }
                }
                break;

            case WIR_INDEX_GET:
                if (has_dst) {
                    const WcSemType *bt = fn->val_types[inst->idx.base];
                    if (bt != nullptr && bt->kind == WC_TY_PTR) {
                        wc_buf_printf(out, "    v%u = v%u[v%u];\n", inst->dst, inst->idx.base,
                                      inst->idx.index);
                    } else if (bt != nullptr && (bt->kind == WC_TY_SLICE || bt->kind == WC_TY_STR)) {
                        wc_buf_printf(out,
                                      "    v%u = v%u.ptr[w_bounds_check((size_t)v%u, v%u.len)];\n",
                                      inst->dst, inst->idx.base, inst->idx.index, inst->idx.base);
                    } else if (bt != nullptr && bt->kind == WC_TY_ARRAY) {
                        wc_buf_printf(out,
                                      "    v%u = v%u.data[w_bounds_check((size_t)v%u, %lluU)];\n",
                                      inst->dst, inst->idx.base, inst->idx.index,
                                      (unsigned long long)bt->array.len);
                    }
                }
                break;

            case WIR_SLICE_LEN:
                if (has_dst) {
                    const WcSemType *bt = fn->val_types[inst->single.val];
                    if (bt != nullptr && bt->kind == WC_TY_ARRAY) {
                        wc_buf_printf(out, "    v%u = %lluU;\n", inst->dst,
                                      (unsigned long long)bt->array.len);
                    } else if (bt != nullptr && bt->kind == WC_TY_REF) {
                        wc_buf_printf(out, "    v%u = v%u->len;\n", inst->dst, inst->single.val);
                    } else {
                        wc_buf_printf(out, "    v%u = v%u.len;\n", inst->dst, inst->single.val);
                    }
                }
                break;

            case WIR_UNOP:
                if (has_dst) {
                    const char *op = inst->unop.op == WC_UNOP_NEG
                                         ? "-"
                                         : (inst->unop.op == WC_UNOP_NOT ? "!" : "~");
                    wc_buf_printf(out, "    v%u = %sv%u;\n", inst->dst, op, inst->unop.operand);
                }
                break;

            case WIR_BINOP:
                if (has_dst) {
                    WcBinOp op = inst->binop.op;
                    const WcSemType *lt = fn->val_types[inst->binop.lhs];
                    const char *isuf = int_suffix(lt);

                    // String equality
                    if (lt != nullptr && lt->kind == WC_TY_STR &&
                        (op == WC_BINOP_EQ || op == WC_BINOP_NEQ)) {
                        wc_buf_printf(out, "    v%u = %sw_str_eq(v%u, v%u);\n", inst->dst,
                                      op == WC_BINOP_NEQ ? "!" : "", inst->binop.lhs,
                                      inst->binop.rhs);
                    }
                    // ReleaseSafe overflow-checked integer +, -, *
                    else if (isuf != nullptr &&
                             (op == WC_BINOP_ADD || op == WC_BINOP_SUB || op == WC_BINOP_MUL)) {
                        const char *fn_n =
                            op == WC_BINOP_ADD ? "w_add" : (op == WC_BINOP_SUB ? "w_sub" : "w_mul");
                        wc_buf_printf(out, "    v%u = %s_%s(v%u, v%u);\n", inst->dst, fn_n, isuf,
                                      inst->binop.lhs, inst->binop.rhs);
                    }
                    // Explicit wrapping +%, -%, *%
                    else if (op == WC_BINOP_WRAP_ADD || op == WC_BINOP_WRAP_SUB ||
                             op == WC_BINOP_WRAP_MUL) {
                        const char *ut = unsigned_c_type_for(lt);
                        const char *cop =
                            op == WC_BINOP_WRAP_ADD ? "+" : (op == WC_BINOP_WRAP_SUB ? "-" : "*");
                        wc_buf_printf(out, "    v%u = (", inst->dst);
                        emit_c_type(inst->type, out);
                        wc_buf_printf(out, ")((%s)v%u %s (%s)v%u);\n", ut, inst->binop.lhs, cop, ut,
                                      inst->binop.rhs);
                    } else {
                        wc_buf_printf(out, "    v%u = (v%u %s v%u);\n", inst->dst, inst->binop.lhs,
                                      wc_binop_str(op), inst->binop.rhs);
                    }
                }
                break;

            case WIR_CAST:
                if (has_dst) {
                    const WcSemType *st = fn->val_types[inst->cast.src];
                    if (inst->cast.target->kind == WC_TY_ERROR_UNION && st != nullptr &&
                        st->kind == WC_TY_ERROR_UNION) {
                        wc_buf_printf(out, "    v%u = (", inst->dst);
                        emit_c_type(inst->cast.target, out);
                        if (inst->cast.target->error_union.ok_type->kind != WC_TY_VOID) {
                            wc_buf_printf(out,
                                          "){.is_err = v%u.is_err, .ok = v%u.ok, .err = "
                                          "w_err_make(1, \"error\")};\n",
                                          inst->cast.src, inst->cast.src);
                        } else {
                            wc_buf_printf(out,
                                          "){.is_err = v%u.is_err, .err = w_err_make(1, "
                                          "\"error\")};\n",
                                          inst->cast.src);
                        }
                    } else {
                        wc_buf_printf(out, "    v%u = (", inst->dst);
                        emit_c_type(inst->cast.target, out);
                        wc_buf_printf(out, ")v%u;\n", inst->cast.src);
                    }
                }
                break;

            case WIR_STRUCT_INIT:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = (", inst->dst);
                    emit_c_type(inst->type, out);
                    wc_buf_push_cstr(out, "){");
                    for (usize k = 0; k < inst->struct_init.field_count; k++) {
                        if (k > 0) wc_buf_push_cstr(out, ", ");
                        wc_buf_printf(out, ".%.*s = v%u", (int)inst->struct_init.field_names[k].len,
                                      inst->struct_init.field_names[k].data,
                                      inst->struct_init.field_vals[k]);
                    }
                    wc_buf_push_cstr(out, "};\n");
                }
                break;

            case WIR_ARRAY_INIT:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = (", inst->dst);
                    emit_c_type(inst->type, out);
                    wc_buf_push_cstr(out, "){.data = {");
                    for (usize k = 0; k < inst->array_init.elem_count; k++) {
                        if (k > 0) wc_buf_push_cstr(out, ", ");
                        wc_buf_printf(out, "v%u", inst->array_init.elems[k]);
                    }
                    wc_buf_push_cstr(out, "}};\n");
                }
                break;

            case WIR_ENUM_INIT:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = (", inst->dst);
                    emit_c_type(inst->type, out);
                    wc_buf_printf(out, "){.tag = %u", inst->enum_init.variant_idx);
                    if (inst->enum_init.arg_count > 0) {
                        wc_buf_printf(out, ", .data = {.v%u = {", inst->enum_init.variant_idx);
                        for (usize k = 0; k < inst->enum_init.arg_count; k++) {
                            if (k > 0) wc_buf_push_cstr(out, ", ");
                            wc_buf_printf(out, ".f%zu = v%u", k, inst->enum_init.args[k]);
                        }
                        wc_buf_push_cstr(out, "}}");
                    }
                    wc_buf_push_cstr(out, "};\n");
                }
                break;

            case WIR_ENUM_TAG:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = v%u.tag;\n", inst->dst, inst->single.val);
                }
                break;

            case WIR_ENUM_PAYLOAD:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = v%u.data.v%u.f%u;\n", inst->dst,
                                  inst->enum_acc.val, inst->enum_acc.variant_idx,
                                  inst->enum_acc.field_idx);
                }
                break;

            case WIR_OPTION_SOME:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = (", inst->dst);
                    emit_c_type(inst->type, out);
                    wc_buf_printf(out, "){.is_some = true, .val = v%u};\n", inst->single.val);
                }
                break;

            case WIR_OPTION_IS_SOME:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = v%u.is_some;\n", inst->dst, inst->single.val);
                }
                break;

            case WIR_OPTION_UNWRAP:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = v%u.val;\n", inst->dst, inst->single.val);
                }
                break;

            case WIR_EU_OK:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = (", inst->dst);
                    emit_c_type(inst->type, out);
                    if (inst->type->error_union.ok_type->kind != WC_TY_VOID) {
                        wc_buf_printf(out, "){.is_err = false, .ok = v%u};\n", inst->single.val);
                    } else {
                        wc_buf_push_cstr(out, "){.is_err = false};\n");
                    }
                }
                break;

            case WIR_EU_ERR:
                if (has_dst) {
                    const WcSemType *ev_ty = fn->val_types[inst->single.val];
                    wc_buf_printf(out, "    v%u = (", inst->dst);
                    emit_c_type(inst->type, out);
                    if (is_std_err_type(inst->type->error_union.err_type) &&
                        !is_std_err_type(ev_ty)) {
                        wc_buf_push_cstr(out,
                                         "){.is_err = true, .err = w_err_make(1, \"error\")};\n");
                    } else {
                        wc_buf_printf(out, "){.is_err = true, .err = v%u};\n", inst->single.val);
                    }
                }
                break;

            case WIR_EU_IS_ERR:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = v%u.is_err;\n", inst->dst, inst->single.val);
                }
                break;

            case WIR_EU_UNWRAP_OK:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = v%u.ok;\n", inst->dst, inst->single.val);
                }
                break;

            case WIR_EU_UNWRAP_ERR:
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = v%u.err;\n", inst->dst, inst->single.val);
                }
                break;

            case WIR_INTERP_FMT: {
                char fb[32];
                snprintf(fb, sizeof(fb), "_fb_%u", inst->dst);
                wc_buf_printf(out, "    w_FmtBuf %s; w_fmt_init(&%s);\n", fb, fb);
                for (usize k = 0; k < inst->interp.val_count; k++) {
                    if (k < inst->interp.part_count && inst->interp.parts[k].len > 0) {
                        wc_buf_printf(out, "    w_fmt_push_bytes(&%s, ", fb);
                        push_c_str_escaped(out, inst->interp.parts[k]);
                        wc_buf_printf(out, ", %zuU);\n", inst->interp.parts[k].len);
                    }
                    WcWirVal iv = inst->interp.vals[k];
                    emit_fmt_call(out, fb, iv, fn->val_types[iv]);
                }
                if (inst->interp.part_count > inst->interp.val_count &&
                    inst->interp.parts[inst->interp.val_count].len > 0) {
                    WcStr tail = inst->interp.parts[inst->interp.val_count];
                    wc_buf_printf(out, "    w_fmt_push_bytes(&%s, ", fb);
                    push_c_str_escaped(out, tail);
                    wc_buf_printf(out, ", %zuU);\n", tail.len);
                }
                if (has_dst) {
                    wc_buf_printf(out, "    v%u = w_fmt_finish(&%s);\n", inst->dst, fb);
                }
                break;
            }

            case WIR_CALL:
                wc_buf_push_cstr(out, "    ");
                if (has_dst) {
                    wc_buf_printf(out, "v%u = ", inst->dst);
                }
                wc_buf_printf(out, "%.*s(", (int)inst->call.callee_name.len,
                              inst->call.callee_name.data);
                for (usize k = 0; k < inst->call.arg_count; k++) {
                    if (k > 0) wc_buf_push_cstr(out, ", ");
                    wc_buf_printf(out, "v%u", inst->call.args[k]);
                }
                wc_buf_push_cstr(out, ");\n");
                break;

            case WIR_CALL_INDIRECT:
                wc_buf_push_cstr(out, "    ");
                if (has_dst) {
                    wc_buf_printf(out, "v%u = ", inst->dst);
                }
                wc_buf_printf(out, "v%u(", inst->call.callee_val);
                for (usize k = 0; k < inst->call.arg_count; k++) {
                    if (k > 0) wc_buf_push_cstr(out, ", ");
                    wc_buf_printf(out, "v%u", inst->call.args[k]);
                }
                wc_buf_push_cstr(out, ");\n");
                break;
            }
        }

        // Terminator
        emit_line_dir(em, sf, bb->term.line, &last_line);
        switch (bb->term.kind) {
        case WIR_TERM_BR:
            wc_buf_printf(out, "    goto bb%u;\n", bb->term.target);
            break;
        case WIR_TERM_CONDBR:
            wc_buf_printf(out, "    if (v%u) goto bb%u; else goto bb%u;\n",
                          bb->term.condbr.cond, bb->term.condbr.then_bb, bb->term.condbr.else_bb);
            break;
        case WIR_TERM_RET:
            if (bb->term.ret.val == WC_WIR_VAL_NONE || fn->ret_type->kind == WC_TY_VOID) {
                wc_buf_push_cstr(out, "    return;\n");
            } else {
                wc_buf_printf(out, "    return v%u;\n", bb->term.ret.val);
            }
            break;
        case WIR_TERM_UNREACHABLE:
        case WIR_TERM_NONE:
            wc_buf_push_cstr(out, "    w_trap(\"unreachable\");\n");
            break;
        }
    }

    wc_buf_push_cstr(out, "}\n\n");

    free(is_defined);
    free(is_pure_const);
    free(slot_of);
    free(field_slot_of);
    free(field_name_of);
    free(unfolded_uses);
    free(is_branch_target);
}

void wc_c23_emit(const WcWirModule *mod, WcC23Options opts, WcBuf *out) {
    WcC23Emitter em = {.mod = mod, .opts = opts, .out = out};
    wc_buf_init(&em.decls);
    wc_map_init(&em.emitted_types);

    // 1. Collect all composite type declarations needed by the module
    for (usize i = 0; i < mod->struct_count; i++) {
        ensure_type_decl(&em, mod->user_structs[i]);
    }
    for (usize i = 0; i < mod->enum_count; i++) {
        ensure_type_decl(&em, mod->user_enums[i]);
    }
    for (usize i = 0; i < mod->fn_count; i++) {
        const WcWirFn *fn = mod->fns[i];
        ensure_type_decl(&em, fn->ret_type);
        for (usize l = 0; l < fn->local_count; l++) {
            ensure_type_decl(&em, fn->locals[l].type);
        }
        for (usize v = 0; v < fn->val_count; v++) {
            ensure_type_decl(&em, fn->val_types[v]);
        }
    }

    // 2. Emit preamble & synthesized type declarations
    wc_buf_push_cstr(out, "/* Generated by wc " WC_VERSION " (C23 backend) */\n");
    wc_buf_push_cstr(out, "#include \"w_runtime.h\"\n\n");
    if (em.decls.len > 0) {
        wc_buf_push_str(out, wc_buf_as_str(&em.decls));
        wc_buf_push_char(out, '\n');
    }

    // 3. Emit forward declarations for all non-extern functions (skip stdlib C externs already in headers)
    for (usize i = 0; i < mod->fn_count; i++) {
        const WcWirFn *fn = mod->fns[i];
        if (fn->is_extern) {
            if (wc_str_eq_cstr(fn->name, "malloc") || wc_str_eq_cstr(fn->name, "free") ||
                wc_str_eq_cstr(fn->name, "realloc") || wc_str_eq_cstr(fn->name, "calloc")) {
                continue; // Already declared cleanly by <stdlib.h> in w_runtime.h
            }
        }
        emit_fn_sig(fn, out);
        wc_buf_push_cstr(out, ";\n");
    }
    wc_buf_push_char(out, '\n');

    // 4. Emit function definitions
    for (usize i = 0; i < mod->fn_count; i++) {
        if (!mod->fns[i]->is_extern) {
            emit_fn_body(&em, mod->fns[i]);
        }
    }

    // 5. Emit C `main()` wrapper (either test runner or normal `w_main` entry point)
    if (opts.emit_test_runner) {
        wc_buf_push_cstr(out, "int main(void) {\n");
        usize tcount = 0;
        for (usize i = 0; i < mod->fn_count; i++) {
            if (!mod->fns[i]->is_test) continue;
            tcount++;
            wc_buf_printf(out, "    %.*s();\n", (int)mod->fns[i]->name.len,
                          mod->fns[i]->name.data);
            wc_buf_push_cstr(out, "    printf(\"  [PASS] %s\\n\", ");
            push_c_str_escaped(out, mod->fns[i]->test_name);
            wc_buf_push_cstr(out, ");\n");
        }
        wc_buf_printf(out, "    printf(\"Passed %zu/%zu test(s).\\n\");\n", tcount, tcount);
        wc_buf_push_cstr(out, "    return 0;\n");
        wc_buf_push_cstr(out, "}\n");
    } else if (mod->main_fn != nullptr) {
        const WcSemType *rt = mod->main_fn->ret_type;
        wc_buf_push_cstr(out, "int main(void) {\n");
        if (rt->kind == WC_TY_ERROR_UNION) {
            wc_buf_push_cstr(out, "    ");
            emit_c_type(rt, out);
            wc_buf_push_cstr(out, " _res = w_main();\n");
            wc_buf_push_cstr(out, "    if (_res.is_err) {\n");
            wc_buf_push_cstr(out, "        fprintf(stderr, \"error: \");\n");
            if (is_std_err_type(rt->error_union.err_type)) {
                wc_buf_push_cstr(out,
                                 "        if (_res.err.message.len > 0) fwrite(_res.err.message.ptr, "
                                 "1, _res.err.message.len, stderr);\n"
                                 "        else fprintf(stderr, \"code %d\", _res.err.code);\n");
            } else {
                wc_buf_push_cstr(out, "        fprintf(stderr, \"unhandled error\");\n");
            }
            wc_buf_push_cstr(out, "        fputc('\\n', stderr);\n");
            wc_buf_push_cstr(out, "        return 1;\n");
            wc_buf_push_cstr(out, "    }\n");
            wc_buf_push_cstr(out, "    return 0;\n");
        } else if (wc_ty_is_int(rt)) {
            wc_buf_push_cstr(out, "    return (int)w_main();\n");
        } else {
            wc_buf_push_cstr(out, "    w_main();\n");
            wc_buf_push_cstr(out, "    return 0;\n");
        }
        wc_buf_push_cstr(out, "}\n");
    }

    wc_map_free(&em.emitted_types);
    wc_buf_free(&em.decls);
}

bool wc_c23_compile_exe(const char *c_source_path, const char *exe_out_path,
                        const char *std_include_dir, int opt_level) {
    if (opt_level < 0) opt_level = 0;
    if (opt_level > 3) opt_level = 3;
    const char *cc = getenv("CC");
    if (cc == nullptr || cc[0] == '\0') {
        cc = "gcc";
    }
    WcBuf cmd;
    wc_buf_init(&cmd);
#ifdef _WIN32
    wc_buf_printf(&cmd, "\"\"%s\" -std=c23 -O%d -I\"%s\" \"%s\" -o \"%s\" -lm\"", cc, opt_level,
                  std_include_dir, c_source_path, exe_out_path);
#else
    wc_buf_printf(&cmd, "\"%s\" -std=c23 -O%d -I\"%s\" \"%s\" -o \"%s\" -lm", cc, opt_level,
                  std_include_dir, c_source_path, exe_out_path);
#endif
    int rc = system(wc_buf_cstr(&cmd));
    wc_buf_free(&cmd);
    return rc == 0;
}
