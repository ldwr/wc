#ifndef WC_DIAG_DIAG_H
#define WC_DIAG_DIAG_H

#include "core/arena.h"
#include "core/common.h"

typedef struct WcSpan {
    u32 file_id;
    u32 start; // byte offset (inclusive)
    u32 end;   // byte offset (exclusive)
} WcSpan;

typedef struct WcLoc {
    u32 line; // 1-based
    u32 col;  // 1-based (byte column on line)
} WcLoc;

typedef struct WcSourceFile {
    u32 id;
    WcStr path;
    WcStr content;
    u32 *line_starts; // byte offset of each line start
    u32 line_count;
} WcSourceFile;

typedef struct WcSourceMgr {
    WcArena arena;
    WcSourceFile *files;
    u32 count;
    u32 cap;
} WcSourceMgr;

void wc_source_mgr_init(WcSourceMgr *mgr);
void wc_source_mgr_free(WcSourceMgr *mgr);

// Adds a copy of path & content into the source manager's arena and returns its file_id.
u32 wc_source_mgr_add(WcSourceMgr *mgr, WcStr path, WcStr content);
bool wc_source_mgr_load(WcSourceMgr *mgr, const char *path, u32 *out_file_id);
const WcSourceFile *wc_source_mgr_get(const WcSourceMgr *mgr, u32 file_id);
WcLoc wc_source_file_loc(const WcSourceFile *file, u32 offset);
WcStr wc_source_file_line(const WcSourceFile *file, u32 line_1based);

typedef enum WcDiagSeverity : u8 {
    WC_DIAG_ERROR = 0,
    WC_DIAG_WARNING = 1,
    WC_DIAG_NOTE = 2,
} WcDiagSeverity;

typedef struct WcDiagEdit {
    u32 file_id;
    u32 start;
    u32 end;
    WcStr replacement;
} WcDiagEdit;

typedef struct WcDiagFixit {
    WcStr title;
    WcStr confidence; // "high", "medium", "low"
    WcDiagEdit *edits;
    usize edit_count;
} WcDiagFixit;

typedef struct WcDiagRelated {
    WcSpan span;
    WcStr message;
} WcDiagRelated;

typedef struct WcDiag {
    WcDiagSeverity severity;
    WcStr code;    // e.g. "W0101"
    WcStr message; // human-readable summary
    WcStr symbol;  // enclosing DefId if known (optional)
    WcSpan span;
    WcDiagRelated *related;
    usize related_count;
    WcDiagFixit *fixits;
    usize fixit_count;
} WcDiag;

typedef struct WcDiagEngine {
    WcArena arena;
    const WcSourceMgr *sources;
    WcDiag *items;
    usize count;
    usize cap;
    usize error_count;
    usize warning_count;
} WcDiagEngine;

void wc_diag_init(WcDiagEngine *engine, const WcSourceMgr *sources);
void wc_diag_free(WcDiagEngine *engine);
void wc_diag_clear(WcDiagEngine *engine);

WcDiag *wc_diag_emit(WcDiagEngine *engine, WcDiagSeverity severity, const char *code, WcSpan span,
                     const char *fmt, ...);
void wc_diag_set_symbol(WcDiagEngine *engine, WcDiag *diag, WcStr symbol);
void wc_diag_add_fixit(WcDiagEngine *engine, WcDiag *diag, const char *title,
                       const char *confidence, WcDiagEdit edit);
void wc_diag_add_related(WcDiagEngine *engine, WcDiag *diag, WcSpan span, const char *message);

void wc_diag_render_human(const WcDiagEngine *engine, WcBuf *out);
void wc_diag_render_json(const WcDiagEngine *engine, WcBuf *out);

#endif // WC_DIAG_DIAG_H
