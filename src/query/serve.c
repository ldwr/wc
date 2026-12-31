#include "query/serve.h"
#include "core/arena.h"
#include "core/fs.h"
#include "diag/diag.h"
#include "parse/parser.h"
#include "query/db.h"
#include "sema/sema.h"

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

static bool unquote_json_str(WcStr raw, WcBuf *out) {
    wc_buf_clear(out);
    if (raw.len < 2 || raw.data[0] != '"' || raw.data[raw.len - 1] != '"') return false;
    for (usize i = 1; i + 1 < raw.len; i++) {
        if (raw.data[i] == '\\' && i + 2 < raw.len) {
            i++;
            switch (raw.data[i]) {
            case 'n': wc_buf_push_char(out, '\n'); break;
            case 'r': wc_buf_push_char(out, '\r'); break;
            case 't': wc_buf_push_char(out, '\t'); break;
            case '"': wc_buf_push_char(out, '"'); break;
            case '\\': wc_buf_push_char(out, '\\'); break;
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
            extract_json_str(td, "uri", &uri) && extract_json_str(params, "text", &text)) {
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
    } else if (strcmp(m, "wc/queryInspect") == 0 || strcmp(m, "textDocument/hover") == 0) {
        WcOpenDoc *doc = find_or_open_doc(st, wc_buf_cstr(&file_buf), nullptr, 0);
        if (doc == nullptr) {
            write_rpc_err(id_raw, -32001, "could not open file", out_response);
        } else {
            WcSourceMgr sources;
            wc_source_mgr_init(&sources);
            u32 fid = wc_source_mgr_add(&sources, wc_str_from_cstr(doc->uri),
                                        (WcStr){.data = doc->content, .len = doc->content_len});
            const WcSourceFile *sf = wc_source_mgr_get(&sources, fid);

            u32 offset = 0;
            if (!extract_json_u32(params, "offset", &offset)) {
                u32 line = 0, col = 0;
                WcStr pos_obj;
                if (extract_json_field_raw(params, "position", &pos_obj)) {
                    extract_json_u32(pos_obj, "line", &line);
                    extract_json_u32(pos_obj, "character", &col);
                    if (line < sf->line_count) offset = sf->line_starts[line] + col;
                } else if (extract_json_u32(params, "line", &line)) {
                    extract_json_u32(params, "col", &col);
                    if (line > 0 && line <= sf->line_count) {
                        offset = sf->line_starts[line - 1] + (col > 0 ? col - 1 : 0);
                    }
                }
            }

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
            wc_query_render_inspect_json(&sema, smod, &sources, offset, &res);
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

        if (strncmp(wc_buf_cstr(&line), "Content-Length:", 15) == 0) {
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
            usize got = fread(payload.data, 1, clen, stdin);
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
