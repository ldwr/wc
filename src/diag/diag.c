#include "diag/diag.h"
#include "core/fs.h"

#include <stdarg.h>

void wc_source_mgr_init(WcSourceMgr *mgr) {
    wc_arena_init(&mgr->arena, 64 * 1024);
    mgr->files = nullptr;
    mgr->count = 0;
    mgr->cap = 0;
}

void wc_source_mgr_free(WcSourceMgr *mgr) {
    wc_arena_free(&mgr->arena);
    free(mgr->files);
    mgr->files = nullptr;
    mgr->count = 0;
    mgr->cap = 0;
}

u32 wc_source_mgr_add(WcSourceMgr *mgr, WcStr path, WcStr content) {
    if (mgr->count >= mgr->cap) {
        u32 new_cap = mgr->cap == 0 ? 8 : mgr->cap * 2;
        WcSourceFile *new_files =
            (WcSourceFile *)realloc(mgr->files, (usize)new_cap * sizeof(WcSourceFile));
        if (new_files == nullptr) {
            WC_PANIC("out of memory growing source manager");
        }
        mgr->files = new_files;
        mgr->cap = new_cap;
    }

    u32 id = mgr->count++;
    WcStr path_copy = wc_arena_str_copy(&mgr->arena, path);
    WcStr content_copy = wc_arena_str_copy(&mgr->arena, content);

    // Count lines using SIMD-accelerated memchr
    u32 line_count = 1;
    const char *scan = content_copy.data;
    const char *scan_end = scan + content_copy.len;
    while (scan < scan_end) {
        const char *nl = (const char *)memchr(scan, '\n', (usize)(scan_end - scan));
        if (nl == nullptr) {
            break;
        }
        line_count++;
        scan = nl + 1;
    }

    u32 *line_starts = WC_ARENA_ARRAY(&mgr->arena, u32, line_count);
    line_starts[0] = 0;
    u32 li = 1;
    scan = content_copy.data;
    while (scan < scan_end) {
        const char *nl = (const char *)memchr(scan, '\n', (usize)(scan_end - scan));
        if (nl == nullptr) {
            break;
        }
        line_starts[li++] = (u32)((nl - content_copy.data) + 1);
        scan = nl + 1;
    }

    mgr->files[id] = (WcSourceFile){
        .id = id,
        .path = path_copy,
        .content = content_copy,
        .line_starts = line_starts,
        .line_count = line_count,
    };
    return id;
}

bool wc_source_mgr_load(WcSourceMgr *mgr, const char *path, u32 *out_file_id) {
    char *data = nullptr;
    usize len = 0;
    if (!wc_read_file(path, &data, &len)) {
        return false;
    }
    u32 id = wc_source_mgr_add(mgr, wc_str_from_cstr(path), (WcStr){.data = data, .len = len});
    free(data);
    if (out_file_id != nullptr) {
        *out_file_id = id;
    }
    return true;
}

const WcSourceFile *wc_source_mgr_get(const WcSourceMgr *mgr, u32 file_id) {
    if (mgr == nullptr || file_id >= mgr->count) {
        return nullptr;
    }
    return &mgr->files[file_id];
}

WcLoc wc_source_file_loc(const WcSourceFile *file, u32 offset) {
    if (file == nullptr || file->line_count == 0) {
        return (WcLoc){.line = 1, .col = 1};
    }
    if (offset > file->content.len) {
        offset = (u32)file->content.len;
    }
    // Binary search for greatest line_starts[mid] <= offset
    u32 lo = 0;
    u32 hi = file->line_count;
    while (lo + 1 < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (file->line_starts[mid] <= offset) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return (WcLoc){
        .line = lo + 1,
        .col = (offset - file->line_starts[lo]) + 1,
    };
}

WcStr wc_source_file_line(const WcSourceFile *file, u32 line_1based) {
    if (file == nullptr || line_1based == 0 || line_1based > file->line_count) {
        return WC_STR_EMPTY;
    }
    u32 idx = line_1based - 1;
    u32 start = file->line_starts[idx];
    u32 end = (idx + 1 < file->line_count) ? file->line_starts[idx + 1] : (u32)file->content.len;
    while (end > start && (file->content.data[end - 1] == '\n' || file->content.data[end - 1] == '\r')) {
        end--;
    }
    return (WcStr){.data = file->content.data + start, .len = end - start};
}

void wc_diag_init(WcDiagEngine *engine, const WcSourceMgr *sources) {
    wc_arena_init(&engine->arena, 32 * 1024);
    engine->sources = sources;
    engine->items = nullptr;
    engine->count = 0;
    engine->cap = 0;
    engine->error_count = 0;
    engine->warning_count = 0;
}

void wc_diag_free(WcDiagEngine *engine) {
    wc_arena_free(&engine->arena);
    free(engine->items);
    engine->items = nullptr;
    engine->count = 0;
    engine->cap = 0;
    engine->error_count = 0;
    engine->warning_count = 0;
}

void wc_diag_clear(WcDiagEngine *engine) {
    wc_arena_reset(&engine->arena);
    engine->count = 0;
    engine->error_count = 0;
    engine->warning_count = 0;
}

WcDiag *wc_diag_emit(WcDiagEngine *engine, WcDiagSeverity severity, const char *code, WcSpan span,
                     const char *fmt, ...) {
    if (engine == nullptr) {
        return nullptr;
    }
    if (engine->count >= engine->cap) {
        usize new_cap = engine->cap == 0 ? 16 : engine->cap * 2;
        WcDiag *new_items = (WcDiag *)realloc(engine->items, new_cap * sizeof(WcDiag));
        if (new_items == nullptr) {
            WC_PANIC("out of memory growing diagnostics");
        }
        engine->items = new_items;
        engine->cap = new_cap;
    }

    char stack_buf[256];
    va_list args;
    va_start(args, fmt);
    va_list copy;
    va_copy(copy, args);
    int n = vsnprintf(stack_buf, sizeof(stack_buf), fmt, args);
    va_end(args);

    WcStr msg = WC_STR_EMPTY;
    if (n > 0) {
        if ((usize)n < sizeof(stack_buf)) {
            msg = wc_arena_str_copy(&engine->arena, (WcStr){.data = stack_buf, .len = (usize)n});
        } else {
            char *buf = (char *)wc_arena_alloc_aligned(&engine->arena, (usize)n + 1, 1);
            vsnprintf(buf, (usize)n + 1, fmt, copy);
            msg = (WcStr){.data = buf, .len = (usize)n};
        }
    }
    va_end(copy);

    if (severity == WC_DIAG_ERROR) {
        engine->error_count++;
    } else if (severity == WC_DIAG_WARNING) {
        engine->warning_count++;
    }

    WcDiag *d = &engine->items[engine->count++];
    *d = (WcDiag){
        .severity = severity,
        .code = wc_arena_str_copy(&engine->arena, wc_str_from_cstr(code)),
        .message = msg,
        .symbol = WC_STR_EMPTY,
        .span = span,
        .related = nullptr,
        .related_count = 0,
        .fixits = nullptr,
        .fixit_count = 0,
    };
    return d;
}

void wc_diag_set_symbol(WcDiagEngine *engine, WcDiag *diag, WcStr symbol) {
    if (engine != nullptr && diag != nullptr) {
        diag->symbol = wc_arena_str_copy(&engine->arena, symbol);
    }
}

void wc_diag_add_fixit(WcDiagEngine *engine, WcDiag *diag, const char *title,
                       const char *confidence, WcDiagEdit edit) {
    if (engine == nullptr || diag == nullptr) {
        return;
    }
    WcDiagEdit *edits = WC_ARENA_NEW(&engine->arena, WcDiagEdit);
    *edits = (WcDiagEdit){
        .file_id = edit.file_id,
        .start = edit.start,
        .end = edit.end,
        .replacement = wc_arena_str_copy(&engine->arena, edit.replacement),
    };

    usize n = diag->fixit_count;
    WcDiagFixit *arr = WC_ARENA_ARRAY(&engine->arena, WcDiagFixit, n + 1);
    if (n > 0) {
        memcpy(arr, diag->fixits, n * sizeof(WcDiagFixit));
    }
    arr[n] = (WcDiagFixit){
        .title = wc_arena_str_copy(&engine->arena, wc_str_from_cstr(title)),
        .confidence = wc_arena_str_copy(&engine->arena, wc_str_from_cstr(confidence)),
        .edits = edits,
        .edit_count = 1,
    };
    diag->fixits = arr;
    diag->fixit_count = n + 1;
}

void wc_diag_add_related(WcDiagEngine *engine, WcDiag *diag, WcSpan span, const char *message) {
    if (engine == nullptr || diag == nullptr) {
        return;
    }
    usize n = diag->related_count;
    WcDiagRelated *arr = WC_ARENA_ARRAY(&engine->arena, WcDiagRelated, n + 1);
    if (n > 0) {
        memcpy(arr, diag->related, n * sizeof(WcDiagRelated));
    }
    arr[n] = (WcDiagRelated){
        .span = span,
        .message = wc_arena_str_copy(&engine->arena, wc_str_from_cstr(message)),
    };
    diag->related = arr;
    diag->related_count = n + 1;
}

static const char *severity_str(WcDiagSeverity s) {
    switch (s) {
    case WC_DIAG_ERROR:
        return "error";
    case WC_DIAG_WARNING:
        return "warning";
    case WC_DIAG_NOTE:
        return "note";
    }
    return "error";
}

void wc_diag_render_human(const WcDiagEngine *engine, WcBuf *out) {
    if (engine == nullptr || out == nullptr) {
        return;
    }
    for (usize i = 0; i < engine->count; i++) {
        const WcDiag *d = &engine->items[i];
        const WcSourceFile *f = wc_source_mgr_get(engine->sources, d->span.file_id);
        WcLoc loc = wc_source_file_loc(f, d->span.start);

        wc_buf_printf(out, "%s[%.*s]: %.*s\n", severity_str(d->severity), (int)d->code.len,
                      d->code.data, (int)d->message.len, d->message.data);
        if (f != nullptr) {
            wc_buf_printf(out, "  --> %.*s:%u:%u\n", (int)f->path.len, f->path.data, loc.line,
                          loc.col);
            WcStr line = wc_source_file_line(f, loc.line);
            wc_buf_printf(out, "   |\n%4u | %.*s\n   | ", loc.line, (int)line.len, line.data);
            usize col0 = loc.col > 0 ? (usize)(loc.col - 1) : 0;
            usize caret_len =
                d->span.end > d->span.start ? (usize)(d->span.end - d->span.start) : 1;
            if (col0 >= line.len) {
                caret_len = 1;
            } else if (caret_len > line.len - col0) {
                caret_len = line.len - col0;
                if (caret_len == 0) {
                    caret_len = 1;
                }
            }
            wc_buf_reserve(out, col0 + caret_len + 1);
            if (col0 > 0) {
                memset(out->data + out->len, ' ', col0);
                out->len += col0;
            }
            memset(out->data + out->len, '^', caret_len);
            out->len += caret_len;
            out->data[out->len++] = '\n';
            out->data[out->len] = '\0';
        }
        for (usize j = 0; j < d->fixit_count; j++) {
            wc_buf_printf(out, "  help: %.*s\n", (int)d->fixits[j].title.len,
                          d->fixits[j].title.data);
        }
    }
}

static void render_span_json(const WcSourceMgr *sources, WcSpan span, WcBuf *out) {
    const WcSourceFile *f = wc_source_mgr_get(sources, span.file_id);
    WcLoc loc = wc_source_file_loc(f, span.start);
    wc_buf_push_bytes(out, "{\"file\":", 8);
    wc_buf_push_json_str(out, f != nullptr ? f->path : WC_STR_EMPTY);
    wc_buf_printf(out, ",\"start\":%u,\"end\":%u,\"line\":%u,\"col\":%u}", span.start, span.end,
                  loc.line, loc.col);
}

void wc_diag_render_json(const WcDiagEngine *engine, WcBuf *out) {
    if (engine == nullptr || out == nullptr) {
        return;
    }
    wc_buf_push_char(out, '[');
    for (usize i = 0; i < engine->count; i++) {
        if (i > 0) {
            wc_buf_push_char(out, ',');
        }
        const WcDiag *d = &engine->items[i];
        wc_buf_push_cstr(out, "{\"code\":");
        wc_buf_push_json_str(out, d->code);
        wc_buf_push_cstr(out, ",\"severity\":");
        wc_buf_push_json_str(out, wc_str_from_cstr(severity_str(d->severity)));
        wc_buf_push_cstr(out, ",\"message\":");
        wc_buf_push_json_str(out, d->message);
        if (d->symbol.len > 0) {
            wc_buf_push_cstr(out, ",\"symbol\":");
            wc_buf_push_json_str(out, d->symbol);
        }
        wc_buf_push_cstr(out, ",\"span\":");
        render_span_json(engine->sources, d->span, out);

        wc_buf_push_cstr(out, ",\"related\":[");
        for (usize r = 0; r < d->related_count; r++) {
            if (r > 0) {
                wc_buf_push_char(out, ',');
            }
            wc_buf_push_cstr(out, "{\"message\":");
            wc_buf_push_json_str(out, d->related[r].message);
            wc_buf_push_cstr(out, ",\"span\":");
            render_span_json(engine->sources, d->related[r].span, out);
            wc_buf_push_char(out, '}');
        }
        wc_buf_push_cstr(out, "],\"fixits\":[");
        for (usize f = 0; f < d->fixit_count; f++) {
            if (f > 0) {
                wc_buf_push_char(out, ',');
            }
            const WcDiagFixit *fx = &d->fixits[f];
            wc_buf_push_cstr(out, "{\"title\":");
            wc_buf_push_json_str(out, fx->title);
            wc_buf_push_cstr(out, ",\"confidence\":");
            wc_buf_push_json_str(out, fx->confidence);
            wc_buf_push_cstr(out, ",\"edits\":[");
            for (usize e = 0; e < fx->edit_count; e++) {
                if (e > 0) {
                    wc_buf_push_char(out, ',');
                }
                const WcSourceFile *sf = wc_source_mgr_get(engine->sources, fx->edits[e].file_id);
                wc_buf_push_cstr(out, "{\"file\":");
                wc_buf_push_json_str(out, sf != nullptr ? sf->path : WC_STR_EMPTY);
                wc_buf_printf(out, ",\"start\":%u,\"end\":%u,\"replacement\":", fx->edits[e].start,
                              fx->edits[e].end);
                wc_buf_push_json_str(out, fx->edits[e].replacement);
                wc_buf_push_char(out, '}');
            }
            wc_buf_push_cstr(out, "]}");
        }
        wc_buf_push_cstr(out, "]}");
    }
    wc_buf_push_char(out, ']');
}
